#include "nd.h"

#include "../platform/cpu.h"
#include "../util/sort.h"
#include "../util/task.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>

namespace litestl::solve {

namespace {

/* A vertex- and edge-weighted graph in CSR form, without self loops; each
 * row lists a neighbour once. */
struct Graph {
  int32_t n = 0;
  util::Vector<int32_t> xadj, adj, ew, vw;
  int64_t total = 0;

  void reset(int32_t n_)
  {
    n = n_;
    xadj.resize(size_t(n) + 1);
    vw.resize(size_t(n));
    adj.clear();
    ew.clear();
    xadj[0] = 0;
    total = 0;
  }
};

enum : uint8_t { kA = 0, kB = 1, kS = 2 };

/* Initial separators refined on the coarsest graph (the best by unrefined
 * cost). */
constexpr int32_t kRefinedCandidates = 4;

struct Level {
  Graph g;
  util::Vector<int32_t> cmap; /* vertex -> its vertex in the next coarser level */
  util::Vector<uint8_t> lab;
};

/* A bisection's cost, compared lexicographically: the weight by which the
 * heavier half exceeds the balance bound, the separator's weight, then the
 * halves' difference. */
struct Cost {
  int64_t viol, sep, diff;
};

bool operator<(const Cost &x, const Cost &y)
{
  if (x.viol != y.viol) {
    return x.viol < y.viol;
  }
  if (x.sep != y.sep) {
    return x.sep < y.sep;
  }
  return x.diff < y.diff;
}

Cost cost_of(const int64_t pw[3], int64_t max_side)
{
  const int64_t big = pw[kA] > pw[kB] ? pw[kA] : pw[kB];
  return {big > max_side ? big - max_side : 0,
          pw[kS],
          pw[kA] > pw[kB] ? pw[kA] - pw[kB] : pw[kB] - pw[kA]};
}

/* A max-heap of separator vertices by gain; among equal gains the last pushed
 * comes first (LIFO, which suits FM better than any fixed order: Hagen, Huang
 * and Kahng, "On implementation choices for iterative improvement
 * partitioning algorithms", 1997). The key packs the gain (|gain| < 2³¹, the
 * part's weight) above a push counter, so the pops are a function of the
 * pushes alone. Stale entries are left in and skipped by the caller. */
struct Entry {
  uint64_t key;
  int32_t v;

  int64_t gain() const
  {
    return int64_t(key >> 32) - (int64_t(1) << 31);
  }
};

struct Heap {
  util::Vector<Entry> e;
  uint32_t seq = 0;

  static bool less(const Entry &a, const Entry &b)
  {
    return a.key < b.key;
  }
  void clear()
  {
    e.clear();
    seq = 0;
  }
  bool empty() const
  {
    return e.size() == 0;
  }
  /* Appends without restoring the heap; heapify() follows. */
  void add(int64_t gain, int32_t v)
  {
    e.append({(uint64_t(gain + (int64_t(1) << 31)) << 32) | seq++, v});
  }
  void heapify()
  {
    std::make_heap(e.data(), e.data() + e.size(), less);
  }
  void push(int64_t gain, int32_t v)
  {
    add(gain, v);
    std::push_heap(e.data(), e.data() + e.size(), less);
  }
  const Entry &top() const
  {
    return e[0];
  }
  void pop()
  {
    std::pop_heap(e.data(), e.data() + e.size(), less);
    e.pop_back();
  }
};

struct Moved {
  int32_t v;
  uint8_t old;
};

/* What the workers share: the graphs (read only once built), the order of
 * the compressed vertices (each item owns a range) and the permutation (each
 * item owns a range of positions). */
struct Shared {
  util::Vector<int32_t> oxadj, oadj;
  util::Vector<int32_t> dense;
  Graph gc;
  util::Vector<int32_t> mptr, members;
  util::Vector<int32_t> order;
  util::Vector<int32_t> *perm = nullptr;
};

class Dissector {
public:
  Dissector(const NdOptions &opt, NdInfo &info, Shared &sh)
      : opt_(opt), info_(info), sh_(sh), oxadj_(sh.oxadj), oadj_(sh.oadj), dense_(sh.dense),
        gc_(sh.gc), mptr_(sh.mptr), members_(sh.members), order_(sh.order), perm_(sh.perm)
  {
  }

  void run(const CsrView &a, util::Vector<int32_t> &perm);

private:
  struct Item {
    int32_t begin, end, pos, depth;
  };

  void run_parallel(int32_t workers);

  void build_graphs(const CsrView &a);
  void dissect(const Item &it);
  void leaf(int32_t begin, int32_t end, int32_t pos);
  bool bisect(); /* levels_[0].g -> levels_[0].lab; false if one half is empty */
  int32_t coarsen_from(int32_t from, int32_t variant, int32_t stop_n);
  void uncoarsen(int32_t from, int32_t to);
  void coarsen(const Graph &f, util::Vector<int32_t> &cmap, Graph &c, int32_t variant);
  void initial(const Graph &g, util::Vector<uint8_t> &lab);
  void root_levels(const Graph &g, int32_t r);
  Cost candidate(const Graph &g, int32_t kind, util::Vector<uint8_t> &lab);
  int32_t bfs(const Graph &g, int32_t root);
  int32_t pseudo_peripheral(const Graph &g, int32_t seed);
  Cost refine(const Graph &g, util::Vector<uint8_t> &lab);
  void gains(const Graph &g, const util::Vector<uint8_t> &lab, int32_t v);
  int64_t max_side(const Graph &g) const;

  const NdOptions &opt_;
  NdInfo &info_;
  Shared &sh_;
  int32_t n_ = 0;

  /* The graph without its dense rows, and its compression. */
  util::Vector<int32_t> &oxadj_, &oadj_;
  util::Vector<int32_t> &dense_;
  Graph &gc_;
  util::Vector<int32_t> &mptr_, &members_;

  util::Vector<int32_t> &order_; /* compressed vertices, partitioned by the items */
  util::Vector<Item> stack_;
  util::Vector<int32_t> *&perm_;

  /* Workspace. */
  util::Vector<int32_t> loc_, oloc_, comp_, queue_, dist_, marker_, match_, tmp_;
  util::Vector<int64_t> levw_;
  util::Vector<int32_t> droot_, qroot_;
  int32_t reached_ = 0, depth_ = 0;
  util::Vector<Level> levels_;
  util::Vector<uint8_t> cand_, best_lab_;
  util::Vector<int64_t> ga_, gb_;
  util::Vector<int32_t> locked_, seen_;
  int32_t stamp_ = 0, seen_stamp_ = 0;
  Heap ha_, hb_;
  util::Vector<Moved> log_;
  util::Vector<int32_t> touched_, sep_;
  util::Vector<int32_t> lrow_, lcol_, lperm_;

public:
  util::Vector<detail::NdBisectionTrace> *trace = nullptr;
};

void fill(util::Vector<int32_t> &v, size_t n, int32_t x)
{
  v.resize(n);
  for (size_t i = 0; i < n; i++) {
    v[i] = x;
  }
}

/* The symmetric adjacency (no diagonal) of A, rows ascending, without dense
 * rows; then rows with identical closed neighbourhoods merged. */
void Dissector::build_graphs(const CsrView &a)
{
  const int32_t n = a.n;
  util::Vector<int32_t> deg;
  fill(deg, size_t(n), 0);
  for (int32_t i = 0; i < n; i++) {
    for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
      const int32_t j = a.cols[p];
      if (j == i) {
        continue;
      }
      if (a.storage == Storage::Full) {
        deg[i]++;
      } else {
        deg[i]++;
        deg[j]++;
      }
    }
  }
  util::Vector<uint8_t> dense;
  dense.resize(size_t(n));
  const double limit = opt_.dense_alpha < 0.0
                           ? double(n)
                           : std::max(16.0, opt_.dense_alpha * std::sqrt(double(n)));
  for (int32_t i = 0; i < n; i++) {
    dense[i] = double(deg[i]) > limit ? 1 : 0;
    if (dense[i]) {
      dense_.append(i);
    }
  }
  info_.dense_rows = int32_t(dense_.size());

  /* Rows ascend: Full rows are sorted; for Upper, row j receives the lower
   * entries i < j (ascending i) before its own upper ones. */
  fill(oxadj_, size_t(n) + 1, 0);
  for (int32_t i = 0; i < n; i++) {
    oxadj_[i + 1] = oxadj_[i] + (dense[i] ? 0 : deg[i]);
  }
  oadj_.resize(size_t(oxadj_[n]));
  util::Vector<int32_t> fillp;
  fillp.resize(size_t(n));
  for (int32_t i = 0; i < n; i++) {
    fillp[i] = oxadj_[i];
  }
  for (int32_t i = 0; i < n; i++) {
    for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
      const int32_t j = a.cols[p];
      if (j == i || dense[i] || dense[j]) {
        continue;
      }
      oadj_[fillp[i]++] = j;
      if (a.storage == Storage::Upper) {
        oadj_[fillp[j]++] = i;
      }
    }
  }
  /* Rows lost their dense neighbours: compact. */
  {
    int32_t w = 0;
    int32_t start = 0;
    for (int32_t i = 0; i < n; i++) {
      const int32_t end = fillp[i];
      for (int32_t p = start; p < end; p++) {
        oadj_[w++] = oadj_[p];
      }
      start = oxadj_[i + 1];
      oxadj_[i + 1] = w;
    }
    oadj_.resize(size_t(w));
  }

  /* Indistinguishable rows: equal closed neighbourhoods. Candidates share the
   * degree and the sum of the closed neighbourhood; the key includes the row,
   * so the sort has no ties. */
  struct Key {
    int32_t deg;
    uint64_t sum;
    int32_t v;
  };
  util::Vector<Key> keys;
  for (int32_t v = 0; v < n; v++) {
    if (dense[v]) {
      continue;
    }
    uint64_t s = uint64_t(v);
    for (int32_t p = oxadj_[v]; p < oxadj_[v + 1]; p++) {
      s += uint64_t(oadj_[p]);
    }
    keys.append({oxadj_[v + 1] - oxadj_[v], s, v});
  }
  /* Equal keys must be adjacent, ascending in v; the order between keys
   * doesn't matter. A counting sort by a hash of the key, then each (small)
   * bucket sorted, avoids sorting all n keys. */
  {
    const size_t nk = keys.size();
    auto bucket_of = [nk](const Key &k) {
      uint64_t z = k.sum + uint64_t(k.deg) * 0x9e3779b97f4a7c15ull;
      z = (z ^ (z >> 31)) * 0xbf58476d1ce4e5b9ull;
      return size_t((z ^ (z >> 29)) % nk);
    };
    util::Vector<int32_t> start;
    fill(start, nk + 1, 0);
    for (size_t i = 0; i < nk; i++) {
      start[bucket_of(keys[i]) + 1]++;
    }
    for (size_t b = 0; b < nk; b++) {
      start[b + 1] += start[b];
    }
    util::Vector<Key> sorted;
    sorted.resize(nk);
    for (size_t i = 0; i < nk; i++) {
      sorted[start[bucket_of(keys[i])]++] = keys[i];
    }
    /* start[b] is now bucket b's end. */
    size_t b0 = 0;
    for (size_t b = 0; b < nk; b++) {
      const size_t b1 = size_t(start[b]);
      if (b1 - b0 > 1) {
        util::sort_unique_keys(util::span<Key>(sorted.data() + b0, b1 - b0),
                               [](const Key &x, const Key &y) {
                                 if (x.deg != y.deg) {
                                   return x.deg < y.deg;
                                 }
                                 if (x.sum != y.sum) {
                                   return x.sum < y.sum;
                                 }
                                 return x.v < y.v;
                               });
      }
      b0 = b1;
    }
    keys = std::move(sorted);
  }
  /* rep[v]: the smallest row of v's class. */
  util::Vector<int32_t> rep;
  fill(rep, size_t(n), -1);
  auto closed_equal = [&](int32_t u, int32_t v) {
    /* Walk N(u) ∪ {u} and N(v) ∪ {v} in ascending order. */
    int32_t pu = oxadj_[u], pv = oxadj_[v];
    const int32_t eu = oxadj_[u + 1], ev = oxadj_[v + 1];
    bool su = false, sv = false;
    while (true) {
      const int32_t nu = pu < eu ? oadj_[pu] : INT32_MAX;
      const int32_t nv = pv < ev ? oadj_[pv] : INT32_MAX;
      const int32_t xu = (!su && u < nu) ? u : nu;
      const int32_t xv = (!sv && v < nv) ? v : nv;
      if (xu != xv) {
        return false;
      }
      if (xu == INT32_MAX) {
        return true;
      }
      if (!su && xu == u) {
        su = true;
      } else {
        pu++;
      }
      if (!sv && xv == v) {
        sv = true;
      } else {
        pv++;
      }
    }
  };
  for (size_t i = 0; i < keys.size();) {
    size_t j = i;
    while (j < keys.size() && keys[j].deg == keys[i].deg && keys[j].sum == keys[i].sum) {
      j++;
    }
    for (size_t x = i; x < j; x++) {
      const int32_t u = keys[x].v;
      if (rep[u] >= 0) {
        continue;
      }
      rep[u] = u;
      for (size_t y = x + 1; y < j; y++) {
        const int32_t v = keys[y].v;
        if (rep[v] < 0 && closed_equal(u, v)) {
          rep[v] = u;
        }
      }
    }
    i = j;
  }

  /* Compressed vertices in order of their representative. */
  util::Vector<int32_t> id;
  fill(id, size_t(n), -1);
  int32_t nc = 0;
  for (int32_t v = 0; v < n; v++) {
    if (!dense[v] && rep[v] == v) {
      id[v] = nc++;
    }
  }
  fill(mptr_, size_t(nc) + 1, 0);
  for (int32_t v = 0; v < n; v++) {
    if (!dense[v]) {
      mptr_[id[rep[v]] + 1]++;
    }
  }
  for (int32_t c = 0; c < nc; c++) {
    mptr_[c + 1] += mptr_[c];
  }
  members_.resize(size_t(mptr_[nc]));
  util::Vector<int32_t> mfill;
  mfill.resize(size_t(nc));
  for (int32_t c = 0; c < nc; c++) {
    mfill[c] = mptr_[c];
  }
  for (int32_t v = 0; v < n; v++) {
    if (!dense[v]) {
      members_[mfill[id[rep[v]]]++] = v;
    }
  }
  info_.compressed_n = nc;

  gc_.reset(nc);
  fill(marker_, size_t(nc), -1);
  for (int32_t c = 0; c < nc; c++) {
    const int32_t v = members_[mptr_[c]];
    const int32_t start = int32_t(gc_.adj.size());
    for (int32_t p = oxadj_[v]; p < oxadj_[v + 1]; p++) {
      const int32_t d = id[rep[oadj_[p]]];
      if (d == c || marker_[d] >= start) {
        continue;
      }
      marker_[d] = int32_t(gc_.adj.size());
      gc_.adj.append(d);
      gc_.ew.append(1);
    }
    gc_.xadj[c + 1] = int32_t(gc_.adj.size());
    gc_.vw[c] = mptr_[c + 1] - mptr_[c];
    gc_.total += gc_.vw[c];
  }
}

void Dissector::run(const CsrView &a, util::Vector<int32_t> &perm)
{
  n_ = a.n;
  build_graphs(a);
  perm.resize(size_t(n_));
  perm_ = &perm;
  const int32_t nc = gc_.n;
  order_.resize(size_t(nc));
  for (int32_t c = 0; c < nc; c++) {
    order_[c] = c;
  }
  fill(loc_, size_t(nc), -1);
  fill(oloc_, size_t(n_), -1);
  const int32_t ndense = int32_t(dense_.size());
  for (int32_t k = 0; k < ndense; k++) {
    perm[n_ - ndense + k] = dense_[k];
  }
  if (nc > 0) {
    stack_.append({0, nc, 0, 0});
  }
  const int32_t workers =
      nc >= opt_.parallel_min && nc > opt_.leaf_size ? task::parallel_worker_count(opt_.max_threads) : 1;
  if (workers > 1) {
    run_parallel(workers);
    return;
  }
  while (stack_.size() > 0) {
    const Item it = stack_[stack_.size() - 1];
    stack_.pop_back();
    dissect(it);
  }
}

/* Parts are dissected in rounds. While there are few parts, each round
 * bisects every part once; once there are enough, or a part is small, a
 * worker orders it to the end. Every part's ordering is computed from its own
 * vertices alone and written to its own positions, so the result is the
 * serial one whatever the worker or round. */
void Dissector::run_parallel(int32_t workers)
{
  constexpr int32_t kItemsPerWorker = 4;
  const int32_t nc = gc_.n;
  util::Vector<NdInfo> infos;
  util::Vector<util::Vector<detail::NdBisectionTrace>> traces;
  util::Vector<Dissector *> ws;
  infos.resize(size_t(workers));
  traces.resize(size_t(workers));
  ws.resize(size_t(workers));
  for (int32_t w = 0; w < workers; w++) {
    ws[w] = alloc::New<Dissector>("nd worker", std::cref(opt_), std::ref(infos[w]), std::ref(sh_));
    ws[w]->n_ = n_;
    ws[w]->trace = trace ? &traces[w] : nullptr;
    fill(ws[w]->loc_, size_t(nc), -1);
    fill(ws[w]->oloc_, size_t(n_), -1);
  }
  util::Vector<Item> frontier;
  for (const Item &it : stack_) {
    frontier.append(it);
  }
  stack_.clear();
  const int64_t small = std::max<int64_t>(int64_t(nc) / (int64_t(kItemsPerWorker) * workers), 1);
  while (frontier.size() > 0) {
    const bool finish = int64_t(frontier.size()) >= int64_t(kItemsPerWorker) * workers;
    /* Largest first, for balance. */
    std::sort(frontier.data(), frontier.data() + frontier.size(), [](const Item &x, const Item &y) {
      const int32_t mx = x.end - x.begin, my = y.end - y.begin;
      return mx != my ? mx > my : x.begin < y.begin;
    });
    task::parallel_for_dynamic(int(frontier.size()), workers, [&](int w, int i) {
      platform::ScopedDefaultFpEnv fp;
      Dissector &d = *ws[w];
      const Item &it = frontier[i];
      const size_t base = d.stack_.size();
      d.stack_.append(it);
      if (!finish && it.end - it.begin > small) {
        const Item top = d.stack_.pop_back();
        d.dissect(top);
        return;
      }
      while (d.stack_.size() > base) {
        const Item top = d.stack_.pop_back();
        d.dissect(top);
      }
    });
    frontier.clear();
    for (Dissector *d : ws) {
      for (const Item &it : d->stack_) {
        frontier.append(it);
      }
      d->stack_.clear();
    }
  }
  for (int32_t w = 0; w < workers; w++) {
    const NdInfo &x = infos[w];
    info_.separators += x.separators;
    info_.separator_rows += x.separator_rows;
    info_.leaves += x.leaves;
    info_.depth = std::max(info_.depth, x.depth);
    if (trace) {
      for (const detail::NdBisectionTrace &t : traces[w]) {
        trace->append(t);
      }
    }
    alloc::Delete(ws[w]);
  }
}

/* Orders the compressed vertices order_[begin, end) (ascending) into
 * perm[pos, ...). */
void Dissector::dissect(const Item &it)
{
  const int32_t m = it.end - it.begin;
  if (m <= opt_.leaf_size) {
    leaf(it.begin, it.end, it.pos);
    return;
  }
  /* The induced subgraph, as level 0. */
  if (levels_.size() == 0) {
    levels_.resize(1);
  }
  Graph &g = levels_[0].g;
  g.reset(m);
  for (int32_t i = 0; i < m; i++) {
    loc_[order_[it.begin + i]] = i;
  }
  for (int32_t i = 0; i < m; i++) {
    const int32_t v = order_[it.begin + i];
    for (int32_t p = gc_.xadj[v]; p < gc_.xadj[v + 1]; p++) {
      const int32_t u = loc_[gc_.adj[p]];
      if (u >= 0) {
        g.adj.append(u);
        g.ew.append(gc_.ew[p]);
      }
    }
    g.xadj[i + 1] = int32_t(g.adj.size());
    g.vw[i] = gc_.vw[v];
    g.total += g.vw[i];
  }
  for (int32_t i = 0; i < m; i++) {
    loc_[order_[it.begin + i]] = -1;
  }

  /* Connected components, numbered in order of their smallest vertex. */
  fill(comp_, size_t(m), -1);
  queue_.resize(size_t(m));
  int32_t ncomp = 0;
  for (int32_t s = 0; s < m; s++) {
    if (comp_[s] >= 0) {
      continue;
    }
    int32_t qh = 0, qt = 0;
    queue_[qt++] = s;
    comp_[s] = ncomp;
    while (qh < qt) {
      const int32_t v = queue_[qh++];
      for (int32_t p = g.xadj[v]; p < g.xadj[v + 1]; p++) {
        const int32_t u = g.adj[p];
        if (comp_[u] < 0) {
          comp_[u] = ncomp;
          queue_[qt++] = u;
        }
      }
    }
    ncomp++;
  }
  if (ncomp > 1) {
    /* Stable partition by component; positions follow the components. */
    util::Vector<int64_t> cw;
    util::Vector<int32_t> cstart;
    cw.resize(size_t(ncomp));
    cstart.resize(size_t(ncomp) + 1);
    for (int32_t c = 0; c <= ncomp; c++) {
      cstart[c] = 0;
    }
    for (int32_t c = 0; c < ncomp; c++) {
      cw[c] = 0;
    }
    for (int32_t i = 0; i < m; i++) {
      cstart[comp_[i] + 1]++;
      cw[comp_[i]] += g.vw[i];
    }
    for (int32_t c = 0; c < ncomp; c++) {
      cstart[c + 1] += cstart[c];
    }
    tmp_.resize(size_t(m));
    for (int32_t i = 0; i < m; i++) {
      tmp_[cstart[comp_[i]]++] = order_[it.begin + i];
    }
    for (int32_t i = 0; i < m; i++) {
      order_[it.begin + i] = tmp_[i];
    }
    int32_t b = it.begin;
    int32_t pos = it.pos;
    for (int32_t c = 0; c < ncomp; c++) {
      const int32_t e = it.begin + cstart[c];
      stack_.append({b, e, pos, it.depth});
      b = e;
      pos += int32_t(cw[c]);
    }
    return;
  }

  if (!bisect()) {
    leaf(it.begin, it.end, it.pos);
    return;
  }
  /* bisect() may grow levels_, so g is fetched again. */
  const Graph &g0 = levels_[0].g;
  const util::Vector<uint8_t> &lab = levels_[0].lab;
  int64_t pw[3] = {0, 0, 0};
  int32_t cnt[3] = {0, 0, 0};
  for (int32_t i = 0; i < m; i++) {
    pw[lab[i]] += g0.vw[i];
    cnt[lab[i]]++;
  }
  /* Stable partition into A | B | S. */
  tmp_.resize(size_t(m));
  int32_t at[3] = {0, cnt[kA], cnt[kA] + cnt[kB]};
  for (int32_t i = 0; i < m; i++) {
    tmp_[at[lab[i]]++] = order_[it.begin + i];
  }
  for (int32_t i = 0; i < m; i++) {
    order_[it.begin + i] = tmp_[i];
  }
  /* The separator's rows, numbered after both halves. */
  int32_t pos = it.pos + int32_t(pw[kA] + pw[kB]);
  for (int32_t i = cnt[kA] + cnt[kB]; i < m; i++) {
    const int32_t c = order_[it.begin + i];
    for (int32_t p = mptr_[c]; p < mptr_[c + 1]; p++) {
      (*perm_)[pos++] = members_[p];
    }
  }
  if (trace) {
    trace->append({it.pos,
                   it.pos + int32_t(pw[kA]),
                   it.pos + int32_t(pw[kA] + pw[kB]),
                   it.pos + int32_t(pw[kA] + pw[kB] + pw[kS])});
  }
  info_.separators++;
  info_.separator_rows += int32_t(pw[kS]);
  info_.depth = std::max(info_.depth, it.depth + 1);
  stack_.append({it.begin + cnt[kA],
                 it.begin + cnt[kA] + cnt[kB],
                 it.pos + int32_t(pw[kA]),
                 it.depth + 1});
  stack_.append({it.begin, it.begin + cnt[kA], it.pos, it.depth + 1});
}

/* AMD on the rows of order_[begin, end)'s compressed vertices. */
void Dissector::leaf(int32_t begin, int32_t end, int32_t pos)
{
  tmp_.clear();
  for (int32_t i = begin; i < end; i++) {
    const int32_t c = order_[i];
    for (int32_t p = mptr_[c]; p < mptr_[c + 1]; p++) {
      tmp_.append(members_[p]);
    }
  }
  const int32_t m = int32_t(tmp_.size());
  if (m == 0) {
    return;
  }
  info_.leaves++;
  std::sort(tmp_.data(), tmp_.data() + m);
  if (m == 1) {
    (*perm_)[pos] = tmp_[0];
    return;
  }
  for (int32_t i = 0; i < m; i++) {
    oloc_[tmp_[i]] = i;
  }
  lrow_.resize(size_t(m) + 1);
  lcol_.clear();
  lrow_[0] = 0;
  for (int32_t i = 0; i < m; i++) {
    const int32_t v = tmp_[i];
    for (int32_t p = oxadj_[v]; p < oxadj_[v + 1]; p++) {
      const int32_t u = oloc_[oadj_[p]];
      if (u >= 0) {
        lcol_.append(u);
      }
    }
    /* oadj_ rows ascend and oloc_ is increasing on them, so lcol_ does too. */
    lrow_[i + 1] = int32_t(lcol_.size());
  }
  for (int32_t i = 0; i < m; i++) {
    oloc_[tmp_[i]] = -1;
  }
  CsrView sub;
  sub.n = m;
  sub.row_ptr = lrow_.data();
  sub.cols = lcol_.data();
  sub.storage = Storage::Full;
  detail::amd_order_checked(sub, lperm_, opt_.amd, nullptr);
  for (int32_t k = 0; k < m; k++) {
    (*perm_)[pos + k] = tmp_[lperm_[k]];
  }
}

int64_t Dissector::max_side(const Graph &g) const
{
  return int64_t(double(g.total) * (1.0 - opt_.min_balance));
}

/* Heavy-edge matching, visiting vertices by increasing degree (ties by
 * index), then contraction. */
void Dissector::coarsen(const Graph &f,
                        util::Vector<int32_t> &cmap,
                        Graph &c,
                        int32_t variant)
{
  const int32_t n = f.n;
  int32_t maxdeg = 0;
  for (int32_t v = 0; v < n; v++) {
    maxdeg = std::max(maxdeg, f.xadj[v + 1] - f.xadj[v]);
  }
  /* Counting sort by degree (stable). */
  util::Vector<int32_t> &bucket = dist_;
  fill(bucket, size_t(maxdeg) + 2, 0);
  for (int32_t v = 0; v < n; v++) {
    bucket[f.xadj[v + 1] - f.xadj[v] + 1]++;
  }
  for (int32_t d = 0; d <= maxdeg; d++) {
    bucket[d + 1] += bucket[d];
  }
  queue_.resize(size_t(n));
  if (variant > 0) {
    /* A fixed pseudo-random visiting order (a hash of the index), by degree. */
    struct K {
      int32_t deg;
      uint32_t h;
      int32_t v;
    };
    util::Vector<K> ks;
    ks.resize(size_t(n));
    for (int32_t v = 0; v < n; v++) {
      uint64_t z = uint64_t(v) + uint64_t(variant) * 0x9e3779b97f4a7c15ull;
      z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
      z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
      z ^= z >> 31;
      ks[v] = {f.xadj[v + 1] - f.xadj[v], uint32_t(z), v};
    }
    std::sort(ks.data(), ks.data() + n, [](const K &a, const K &b) {
      return a.deg != b.deg ? a.deg < b.deg : (a.h != b.h ? a.h < b.h : a.v < b.v);
    });
    for (int32_t k = 0; k < n; k++) {
      queue_[k] = ks[k].v;
    }
  } else {
    for (int32_t v = 0; v < n; v++) {
      queue_[bucket[f.xadj[v + 1] - f.xadj[v]]++] = v;
    }
  }
  const int64_t maxvw =
      std::max<int64_t>(1, (3 * f.total) / (2 * std::max(opt_.coarsen_to, 1)));
  fill(match_, size_t(n), -1);
  for (int32_t k = 0; k < n; k++) {
    const int32_t v = queue_[k];
    if (match_[v] >= 0) {
      continue;
    }
    int32_t best = -1, bw = -1;
    for (int32_t p = f.xadj[v]; p < f.xadj[v + 1]; p++) {
      const int32_t u = f.adj[p];
      if (match_[u] >= 0 || int64_t(f.vw[v]) + f.vw[u] > maxvw) {
        continue;
      }
      const int32_t w = f.ew[p];
      if (best < 0 || w > bw ||
          (w == bw && (f.vw[u] < f.vw[best] || (f.vw[u] == f.vw[best] && u < best))))
      {
        best = u;
        bw = w;
      }
    }
    if (best >= 0) {
      match_[v] = best;
      match_[best] = v;
    } else {
      match_[v] = v;
    }
  }
  cmap.resize(size_t(n));
  int32_t nc = 0;
  for (int32_t v = 0; v < n; v++) {
    if (match_[v] >= v) {
      cmap[v] = nc;
      cmap[match_[v]] = nc;
      nc++;
    }
  }
  c.reset(nc);
  fill(marker_, size_t(nc), -1);
  int32_t k = 0;
  for (int32_t v = 0; v < n; v++) {
    if (match_[v] < v) {
      continue;
    }
    const int32_t start = int32_t(c.adj.size());
    const int32_t pair[2] = {v, match_[v]};
    for (int32_t s = 0; s < (pair[1] == v ? 1 : 2); s++) {
      const int32_t x = pair[s];
      for (int32_t p = f.xadj[x]; p < f.xadj[x + 1]; p++) {
        const int32_t cu = cmap[f.adj[p]];
        if (cu == k) {
          continue;
        }
        if (marker_[cu] >= start) {
          c.ew[marker_[cu]] += f.ew[p];
        } else {
          marker_[cu] = int32_t(c.adj.size());
          c.adj.append(cu);
          c.ew.append(f.ew[p]);
        }
      }
    }
    c.vw[k] = f.vw[v] + (pair[1] == v ? 0 : f.vw[pair[1]]);
    c.total += c.vw[k];
    c.xadj[k + 1] = int32_t(c.adj.size());
    k++;
  }
}

/* BFS from root into dist_ (-1 unreached) and queue_ (visit order); returns
 * the number reached. */
int32_t Dissector::bfs(const Graph &g, int32_t root)
{
  fill(dist_, size_t(g.n), -1);
  queue_.resize(size_t(g.n));
  int32_t qh = 0, qt = 0;
  queue_[qt++] = root;
  dist_[root] = 0;
  while (qh < qt) {
    const int32_t v = queue_[qh++];
    for (int32_t p = g.xadj[v]; p < g.xadj[v + 1]; p++) {
      const int32_t u = g.adj[p];
      if (dist_[u] < 0) {
        dist_[u] = dist_[v] + 1;
        queue_[qt++] = u;
      }
    }
  }
  return qt;
}

int32_t Dissector::pseudo_peripheral(const Graph &g, int32_t seed)
{
  int32_t r = seed;
  int32_t ecc = -1;
  for (int32_t iter = 0; iter < 8; iter++) {
    const int32_t reached = bfs(g, r);
    const int32_t e = dist_[queue_[reached - 1]];
    if (e <= ecc) {
      break;
    }
    ecc = e;
    /* The last level's vertex of least degree (ties: smallest index). */
    int32_t best = -1;
    for (int32_t k = reached - 1; k >= 0 && dist_[queue_[k]] == e; k--) {
      const int32_t v = queue_[k];
      const int32_t d = g.xadj[v + 1] - g.xadj[v];
      const int32_t bd = best < 0 ? INT32_MAX : g.xadj[best + 1] - g.xadj[best];
      if (best < 0 || d < bd || (d == bd && v < best)) {
        best = v;
      }
    }
    if (best == r) {
      break;
    }
    r = best;
  }
  return r;
}

/* The level structure of root r (into droot_ and qroot_) and, when it is
 * deep enough, the distances from its far end f (into dist_): f is the last
 * level's vertex of least degree (ties: smallest index). */
void Dissector::root_levels(const Graph &g, int32_t r)
{
  const int32_t n = g.n;
  reached_ = bfs(g, r);
  depth_ = dist_[queue_[reached_ - 1]];
  int32_t f = -1;
  for (int32_t k = reached_ - 1; k >= 0 && dist_[queue_[k]] == depth_; k--) {
    const int32_t v = queue_[k];
    const int32_t d = g.xadj[v + 1] - g.xadj[v];
    if (f < 0 || d < g.xadj[f + 1] - g.xadj[f] ||
        (d == g.xadj[f + 1] - g.xadj[f] && v < f))
    {
      f = v;
    }
  }
  droot_.resize(size_t(n));
  qroot_.resize(size_t(n));
  for (int32_t v = 0; v < n; v++) {
    droot_[v] = dist_[v];
    qroot_[v] = queue_[v];
  }
  if (depth_ >= 3) {
    bfs(g, f);
  }
}

/* An initial separator from the root of the last root_levels() into lab,
 * with its cost before refinement: kind 0 is the best level of the level
 * structure, kind 1 the boundary of the half grown in BFS order, kind 2 a band
 * of the distance difference d(r, v) − d(f, v), which cuts across the r–f
 * axis (George and Liu's level structures). */
Cost Dissector::candidate(const Graph &g, int32_t kind, util::Vector<uint8_t> &lab)
{
  const int32_t n = g.n;
  const int64_t ms = max_side(g);
  const Cost none = {INT64_MAX, INT64_MAX, INT64_MAX};
  const int32_t depth = depth_;
  lab.resize(size_t(n));
  if (kind == 0) {
    if (depth < 2) {
      return none;
    }
    levw_.resize(size_t(depth) + 1);
    for (int32_t d = 0; d <= depth; d++) {
      levw_[d] = 0;
    }
    for (int32_t v = 0; v < n; v++) {
      levw_[droot_[v]] += g.vw[v];
    }
    int64_t below = levw_[0];
    int32_t bl = -1;
    Cost bc = none;
    for (int32_t l = 1; l < depth; l++) {
      const int64_t pw[3] = {below, g.total - below - levw_[l], levw_[l]};
      const Cost c = cost_of(pw, ms);
      if (c < bc) {
        bc = c;
        bl = l;
      }
      below += levw_[l];
    }
    for (int32_t v = 0; v < n; v++) {
      lab[v] = droot_[v] < bl ? kA : (droot_[v] == bl ? kS : kB);
    }
    return bc;
  }
  if (kind == 1) {
    int64_t w = 0;
    for (int32_t v = 0; v < n; v++) {
      lab[v] = kB;
    }
    for (int32_t k = 0; k < reached_ && 2 * w < g.total; k++) {
      lab[qroot_[k]] = kA;
      w += g.vw[qroot_[k]];
    }
    int64_t pw[3] = {0, 0, 0};
    for (int32_t v = 0; v < n; v++) {
      if (lab[v] == kA) {
        for (int32_t p = g.xadj[v]; p < g.xadj[v + 1]; p++) {
          if (lab[g.adj[p]] == kB) {
            lab[g.adj[p]] = kS;
          }
        }
      }
    }
    for (int32_t v = 0; v < n; v++) {
      pw[lab[v]] += g.vw[v];
    }
    return cost_of(pw, ms);
  }
  if (depth < 3) {
    return none;
  }
  /* δ = d_r − d_f + depth in [0, 2 depth]. Neighbours differ by at most 2 in
   * δ, so the band {t, t + 1} separates {δ < t} from {δ > t + 1}. */
  const int32_t span = 2 * depth + 1;
  levw_.resize(size_t(span));
  for (int32_t d = 0; d < span; d++) {
    levw_[d] = 0;
  }
  for (int32_t v = 0; v < n; v++) {
    levw_[droot_[v] - dist_[v] + depth] += g.vw[v];
  }
  int64_t below = 0;
  int32_t bt = -1;
  Cost bc = none;
  for (int32_t t = 0; t + 1 < span; t++) {
    const int64_t band = levw_[t] + levw_[t + 1];
    const int64_t pw[3] = {below, g.total - below - band, band};
    const Cost c = cost_of(pw, ms);
    if (below > 0 && pw[1] > 0 && c < bc) {
      bc = c;
      bt = t;
    }
    below += levw_[t];
  }
  if (bt < 0) {
    return none;
  }
  for (int32_t v = 0; v < n; v++) {
    const int32_t d = droot_[v] - dist_[v] + depth;
    lab[v] = d < bt ? kA : (d <= bt + 1 ? kS : kB);
  }
  return bc;
}

/* Initial separators on the (coarsest) connected graph g: candidates from
 * several roots, the best few refined, the best of those kept. */
void Dissector::initial(const Graph &g, util::Vector<uint8_t> &lab)
{
  const int32_t n = g.n;
  lab.resize(size_t(n));
  const int32_t tries = std::max(1, std::min(n, opt_.initial_tries));
  struct Cand {
    Cost c;
    int32_t root, kind;
  };
  util::Vector<Cand> cands;
  for (int32_t t = 0; t <= tries; t++) {
    /* The seeds spread over the index range, and a pseudo-peripheral vertex. */
    const int32_t r =
        t < tries ? int32_t((int64_t(t) * n) / tries) : pseudo_peripheral(g, 0);
    root_levels(g, r);
    for (int32_t kind = 0; kind < 3; kind++) {
      const Cost c = candidate(g, kind, cand_);
      if (c.viol != INT64_MAX) {
        cands.append({c, r, kind});
      }
    }
  }
  if (cands.size() == 0) {
    root_levels(g, 0);
    candidate(g, 1, lab);
    refine(g, lab);
    return;
  }
  util::sort_unique_keys(util::span<Cand>(cands.data(), cands.size()),
                         [](const Cand &x, const Cand &y) {
                           if (x.c < y.c || y.c < x.c) {
                             return x.c < y.c;
                           }
                           return x.root != y.root ? x.root < y.root : x.kind < y.kind;
                         });
  Cost best = {INT64_MAX, INT64_MAX, INT64_MAX};
  const int32_t k = std::min(int32_t(cands.size()), kRefinedCandidates);
  int32_t last_root = -1;
  for (int32_t i = 0; i < k; i++) {
    if (cands[i].root != last_root) {
      root_levels(g, cands[i].root);
      last_root = cands[i].root;
    }
    candidate(g, cands[i].kind, cand_);
    const Cost c = refine(g, cand_);
    if (c < best) {
      best = c;
      for (int32_t v = 0; v < n; v++) {
        lab[v] = cand_[v];
      }
    }
  }
}

void Dissector::gains(const Graph &g, const util::Vector<uint8_t> &lab, int32_t v)
{
  int64_t a = g.vw[v], b = g.vw[v];
  for (int32_t p = g.xadj[v]; p < g.xadj[v + 1]; p++) {
    const int32_t u = g.adj[p];
    if (lab[u] == kB) {
      a -= g.vw[u];
    } else if (lab[u] == kA) {
      b -= g.vw[u];
    }
  }
  ga_[v] = a;
  gb_[v] = b;
}

/* Vertex-separator refinement in the manner of Fiduccia and Mattheyses:
 * moving a separator vertex to one side pulls its neighbours on the other
 * side into the separator. Each pass moves every vertex at most once, takes
 * the best prefix of moves, and stops early after a run of moves without
 * improvement. */
Cost Dissector::refine(const Graph &g, util::Vector<uint8_t> &lab)
{
  const int32_t n = g.n;
  const int64_t ms = max_side(g);
  ga_.resize(size_t(n));
  gb_.resize(size_t(n));
  if (int32_t(locked_.size()) < n) {
    const size_t old = locked_.size();
    locked_.resize(size_t(n));
    seen_.resize(size_t(n));
    for (size_t i = old; i < size_t(n); i++) {
      locked_[i] = 0;
      seen_[i] = 0;
    }
  }
  int64_t pw[3] = {0, 0, 0};
  sep_.clear();
  for (int32_t v = 0; v < n; v++) {
    pw[lab[v]] += g.vw[v];
    if (lab[v] == kS) {
      sep_.append(v);
    }
  }
  /* A pass gives up after this many moves without a better bisection. */
  const int32_t limit = std::max(16, std::min(2 * int32_t(sep_.size()), 400));
  for (int32_t pass = 0; pass < opt_.refine_passes; pass++) {
    if (++stamp_ == INT32_MAX) {
      for (size_t i = 0; i < locked_.size(); i++) {
        locked_[i] = 0;
      }
      stamp_ = 1;
    }
    ha_.clear();
    hb_.clear();
    log_.clear();
    for (int32_t v : sep_) {
      gains(g, lab, v);
      ha_.add(ga_[v], v);
      hb_.add(gb_[v], v);
    }
    ha_.heapify();
    hb_.heapify();
    const Cost start = cost_of(pw, ms);
    Cost best = start;
    size_t bestlen = 0;
    int32_t bad = 0;
    uint8_t last_to = 0xff;
    while (true) {
      auto valid = [&](Heap &h, const util::Vector<int64_t> &gv) {
        while (!h.empty()) {
          const Entry &e = h.top();
          if (lab[e.v] == kS && locked_[e.v] != stamp_ && gv[e.v] == e.gain()) {
            return true;
          }
          h.pop();
        }
        return false;
      };
      const bool va = valid(ha_, ga_), vb = valid(hb_, gb_);
      if (!va && !vb) {
        break;
      }
      /* The weight pulled into the separator by each candidate move. */
      const Cost cur = cost_of(pw, ms);
      auto after = [&](int32_t v, uint8_t to, int64_t gain) {
        int64_t q[3] = {pw[0], pw[1], pw[2]};
        const int64_t pulled = g.vw[v] - gain;
        q[to] += g.vw[v];
        q[to ^ 1] -= pulled;
        q[kS] += pulled - g.vw[v];
        return cost_of(q, ms);
      };
      int32_t mv = -1;
      uint8_t to = kA;
      bool ok_a = false, ok_b = false;
      Cost ca{}, cb{};
      if (va) {
        ca = after(ha_.top().v, kA, ha_.top().gain());
        ok_a = ca.viol <= cur.viol || ca.viol == 0;
      }
      if (vb) {
        cb = after(hb_.top().v, kB, hb_.top().gain());
        ok_b = cb.viol <= cur.viol || cb.viol == 0;
      }
      if (ok_a && ok_b) {
        const int64_t gA = ha_.top().gain(), gB = hb_.top().gain();
        if (gA != gB) {
          to = gA > gB ? kA : kB;
        } else if (last_to != 0xff) {
          /* Equal gains keep to the last move's side, so a band two layers
           * thick is thinned layer by layer, not into a zigzag. */
          to = last_to;
        } else {
          to = pw[kA] <= pw[kB] ? kA : kB;
        }
      } else if (ok_a) {
        to = kA;
      } else if (ok_b) {
        to = kB;
      } else {
        if (va) {
          ha_.pop();
        }
        if (vb) {
          hb_.pop();
        }
        continue;
      }
      mv = to == kA ? ha_.top().v : hb_.top().v;
      last_to = to;
      const uint8_t other = to ^ 1;
      lab[mv] = to;
      locked_[mv] = stamp_;
      log_.append({mv, kS});
      pw[kS] -= g.vw[mv];
      pw[to] += g.vw[mv];
      touched_.clear();
      for (int32_t p = g.xadj[mv]; p < g.xadj[mv + 1]; p++) {
        const int32_t u = g.adj[p];
        if (lab[u] == other) {
          lab[u] = kS;
          log_.append({u, other});
          pw[other] -= g.vw[u];
          pw[kS] += g.vw[u];
          touched_.append(u);
        }
      }
      /* New gains for the separator vertices next to anything that moved. */
      if (++seen_stamp_ == INT32_MAX) {
        for (size_t i = 0; i < seen_.size(); i++) {
          seen_[i] = 0;
        }
        seen_stamp_ = 1;
      }
      auto update = [&](int32_t w) {
        if (lab[w] != kS || locked_[w] == stamp_ || seen_[w] == seen_stamp_) {
          return;
        }
        seen_[w] = seen_stamp_;
        const int64_t oa = ga_[w], ob = gb_[w];
        gains(g, lab, w);
        if (ga_[w] != oa) {
          ha_.push(ga_[w], w);
        }
        if (gb_[w] != ob) {
          hb_.push(gb_[w], w);
        }
      };
      for (int32_t u : touched_) {
        /* u's stored gains are stale (it was not in the separator). */
        seen_[u] = seen_stamp_;
        gains(g, lab, u);
        ha_.push(ga_[u], u);
        hb_.push(gb_[u], u);
      }
      for (int32_t p = g.xadj[mv]; p < g.xadj[mv + 1]; p++) {
        update(g.adj[p]);
      }
      for (int32_t u : touched_) {
        for (int32_t p = g.xadj[u]; p < g.xadj[u + 1]; p++) {
          update(g.adj[p]);
        }
      }
      const Cost c = cost_of(pw, ms);
      if (c < best) {
        best = c;
        bestlen = log_.size();
        bad = 0;
      } else if (++bad > limit) {
        break;
      }
    }
    for (size_t i = log_.size(); i > bestlen; i--) {
      const Moved &m = log_[i - 1];
      pw[lab[m.v]] -= g.vw[m.v];
      lab[m.v] = m.old;
      pw[m.old] += g.vw[m.v];
    }
    if (bestlen == 0) {
      break;
    }
    /* The separator after the kept moves, ascending. */
    if (++seen_stamp_ == INT32_MAX) {
      for (size_t i = 0; i < seen_.size(); i++) {
        seen_[i] = 0;
      }
      seen_stamp_ = 1;
    }
    size_t w = 0;
    for (size_t i = 0; i < sep_.size(); i++) {
      const int32_t v = sep_[i];
      seen_[v] = seen_stamp_;
      if (lab[v] == kS) {
        sep_[w++] = v;
      }
    }
    sep_.resize(w);
    for (size_t i = 0; i < bestlen; i++) {
      const int32_t v = log_[i].v;
      if (lab[v] == kS && seen_[v] != seen_stamp_) {
        seen_[v] = seen_stamp_;
        sep_.append(v);
      }
    }
    std::sort(sep_.data(), sep_.data() + sep_.size());
  }
  return cost_of(pw, ms);
}

/* Coarsens levels_[from] down to the coarsest; returns its level. */
int32_t Dissector::coarsen_from(int32_t from, int32_t variant, int32_t stop_n)
{
  int32_t l = from;
  while (levels_[l].g.n > stop_n) {
    if (int32_t(levels_.size()) < l + 2) {
      levels_.resize(size_t(l) + 2);
    }
    coarsen(levels_[l].g, levels_[l].cmap, levels_[l + 1].g, variant);
    const int32_t nf = levels_[l].g.n, nc = levels_[l + 1].g.n;
    l++;
    /* Stop when matching no longer shrinks the graph much (a star). */
    if (int64_t(nc) * 10 > int64_t(nf) * 9) {
      return -l - 1;
    }
  }
  return l;
}

void Dissector::uncoarsen(int32_t from, int32_t to)
{
  for (int32_t k = from - 1; k >= to; k--) {
    Level &f = levels_[k];
    const util::Vector<uint8_t> &cl = levels_[k + 1].lab;
    f.lab.resize(size_t(f.g.n));
    for (int32_t v = 0; v < f.g.n; v++) {
      f.lab[v] = cl[f.cmap[v]];
    }
    refine(f.g, f.lab);
  }
}

/* Multilevel bisection. The finer levels are coarsened once; below the trial
 * level (the first with at most 1/trial_div of the vertices), `trials`
 * independent coarsenings (different matching orders), each with its initial
 * separator refined back up to the trial level, compete, and the best one
 * there is refined up to level 0. */
bool Dissector::bisect()
{
  const int32_t n0 = levels_[0].g.n;
  int32_t mid = 0;
  {
    const int32_t stop = std::max(opt_.coarsen_to, n0 / std::max(opt_.trial_div, 1));
    const int32_t r = coarsen_from(0, 0, stop);
    mid = r < 0 ? -r - 1 : r;
  }
  const int32_t trials =
      levels_[mid].g.n > opt_.coarsen_to ? std::max(opt_.trials, 1) : 1;
  Cost best = {INT64_MAX, INT64_MAX, INT64_MAX};
  for (int32_t t = 0; t < trials; t++) {
    const int32_t r = coarsen_from(mid, t, opt_.coarsen_to);
    const int32_t l = r < 0 ? -r - 1 : r;
    initial(levels_[l].g, levels_[l].lab);
    uncoarsen(l, mid);
    if (trials > 1) {
      const Level &m = levels_[mid];
      int64_t pw[3] = {0, 0, 0};
      for (int32_t v = 0; v < m.g.n; v++) {
        pw[m.lab[v]] += m.g.vw[v];
      }
      const Cost c = cost_of(pw, max_side(m.g));
      if (c < best) {
        best = c;
        best_lab_.resize(m.lab.size());
        for (size_t v = 0; v < m.lab.size(); v++) {
          best_lab_[v] = m.lab[v];
        }
      }
    }
  }
  if (trials > 1) {
    Level &m = levels_[mid];
    for (size_t v = 0; v < m.lab.size(); v++) {
      m.lab[v] = best_lab_[v];
    }
  }
  uncoarsen(mid, 0);
  const Level &top = levels_[0];
  bool has_a = false, has_b = false;
  for (int32_t v = 0; v < top.g.n; v++) {
    has_a |= top.lab[v] == kA;
    has_b |= top.lab[v] == kB;
  }
  return has_a && has_b;
}

} // namespace

PatternError nd_order(const CsrView &a,
                      util::Vector<int32_t> &perm,
                      const NdOptions &options,
                      NdInfo *info)
{
  return detail::nd_order_traced(a, perm, options, info, nullptr);
}

namespace detail {

void nd_order_checked(const CsrView &a,
                      util::Vector<int32_t> &perm,
                      const NdOptions &options,
                      NdInfo *info,
                      util::Vector<NdBisectionTrace> *trace)
{
  platform::ScopedDefaultFpEnv fp;
  perm.clear();
  NdInfo local;
  NdInfo &out = info ? *info : local;
  out = NdInfo{};
  if (trace) {
    trace->clear();
  }
  Shared sh;
  Dissector d(options, out, sh);
  d.trace = trace;
  d.run(a, perm);
  if (trace) {
    /* By position, the enclosing part first, whatever the order parts ran in. */
    std::sort(trace->data(),
              trace->data() + trace->size(),
              [](const NdBisectionTrace &x, const NdBisectionTrace &y) {
                return x.a_begin != y.a_begin ? x.a_begin < y.a_begin : x.s_end > y.s_end;
              });
  }
}

PatternError nd_order_traced(const CsrView &a,
                             util::Vector<int32_t> &perm,
                             const NdOptions &options,
                             NdInfo *info,
                             util::Vector<NdBisectionTrace> *trace)
{
  perm.clear();
  if (info) {
    *info = NdInfo{};
  }
  const PatternError pe = check_pattern(a);
  if (pe != PatternError::None) {
    return pe;
  }
  nd_order_checked(a, perm, options, info, trace);
  return PatternError::None;
}

} // namespace detail

} // namespace litestl::solve
