#include "amd.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

/* The quotient graph (Davis 2006, §7.1). Every node is a variable (not yet
 * eliminated), an element (an eliminated pivot standing for the clique of its
 * remaining neighbours), or absorbed (a variable merged into a supervariable,
 * or an element absorbed into a newer element).
 *
 * Node i's adjacency list is iw[pe[i] .. pe[i] + len[i]): first elen[i]
 * elements, then variables. A variable's list may name variables that have
 * since been absorbed (nv == 0); they are skipped and pruned lazily.
 *
 * Arrays, per node:
 *   nv      supervariable size; 0 once absorbed; negated while in the new
 *           element Lk.
 *   elen    elements in the list for a variable; -2 for an element; -1 for an
 *           absorbed variable.
 *   pe      list start, or flip(j) where j absorbed this node, or -1.
 *   degree  a variable's approximate external degree; an element's size when
 *           it was formed.
 *   w       an element's |Le \ Lk| during a step (offset by `mark`); 0 for a
 *           dead element.
 *   head/next/last   doubly linked degree lists (next/last are reused for the
 *           hash buckets of supervariable detection).
 */

namespace litestl::solve {

namespace {

constexpr int32_t flip32(int32_t i)
{
  return -i - 2;
}
constexpr int64_t flip64(int64_t i)
{
  return -i - 2;
}

[[noreturn]] void amd_fail(const char *what)
{
  fprintf(stderr, "solve::amd_order: internal error: %s\n", what);
  fflush(stderr);
  abort();
}

class AmdState {
public:
  int32_t n;
  util::Vector<int32_t> iw;
  util::Vector<int64_t> pe;
  util::Vector<int32_t> len, nv, elen, degree, w, head, next, last, hhead;
  int64_t cnz = 0;
  int64_t nzmax = 0;
  int32_t mark = 0;
  AmdInfo info;

  explicit AmdState(int32_t n_) : n(n_)
  {
    const size_t m = size_t(n) + 1;
    pe.resize(m);
    for (util::Vector<int32_t> *v : {&len, &nv, &elen, &degree, &w, &head, &next, &last, &hhead})
    {
      v->resize(m);
    }
  }

  void build(const CsrView &a)
  {
    /* Off-diagonal degrees, counting each upper entry (r, c), c > r, for both
     * endpoints. Full storage is symmetric, so its upper entries say it all. */
    for (int32_t r = 0; r < n; r++) {
      for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
        const int32_t c = a.cols[p];
        if (c > r) {
          len[r]++;
          len[c]++;
        }
      }
    }
    int64_t total = 0;
    for (int32_t i = 0; i < n; i++) {
      pe[i] = total;
      total += len[i];
    }
    /* Elbow room for new elements between garbage collections. */
    nzmax = total + total / 5 + 2 * int64_t(n) + 1;
    iw.reserve_exact(size_t(nzmax));
    iw.resize<false>(size_t(nzmax));
    cnz = total;
    /* Rows ascend, so each list comes out sorted: lower neighbours first,
     * then the row's own upper neighbours. */
    util::Vector<int64_t> fill;
    fill.resize(size_t(n));
    for (int32_t i = 0; i < n; i++) {
      fill[i] = pe[i];
    }
    for (int32_t r = 0; r < n; r++) {
      for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
        const int32_t c = a.cols[p];
        if (c > r) {
          iw[size_t(fill[r]++)] = c;
          iw[size_t(fill[c]++)] = r;
        }
      }
    }
  }

  /* Returns a mark such that mark + lemax doesn't overflow, resetting every
   * live w to 1 when it would. */
  int32_t clear_w(int64_t new_mark, int32_t lemax)
  {
    if (new_mark < 2 || new_mark + int64_t(lemax) >= int64_t(INT32_MAX) - 1) {
      for (int32_t i = 0; i < n; i++) {
        if (w[i] != 0) {
          w[i] = 1;
        }
      }
      return 2;
    }
    return int32_t(new_mark);
  }

  void degree_list_remove(int32_t i)
  {
    const int32_t inext = next[i];
    const int32_t ilast = last[i];
    if (inext != -1) {
      last[inext] = ilast;
    }
    if (ilast != -1) {
      next[ilast] = inext;
    }
    else {
      head[degree[i]] = inext;
    }
  }

  void degree_list_insert(int32_t i, int32_t d)
  {
    const int32_t inext = head[d];
    if (inext != -1) {
      last[inext] = i;
    }
    next[i] = inext;
    last[i] = -1;
    head[d] = i;
  }

  /* Compacts every live list to the front of iw. The first slot of each list
   * temporarily holds its owner (flipped), so a linear scan can find it. */
  void garbage_collect()
  {
    info.garbage_collections++;
    for (int32_t j = 0; j < n; j++) {
      const int64_t p = pe[j];
      if (p >= 0) {
        pe[j] = iw[size_t(p)];
        iw[size_t(p)] = flip32(j);
      }
    }
    int64_t q = 0;
    for (int64_t p = 0; p < cnz;) {
      const int32_t j = flip32(iw[size_t(p++)]);
      if (j >= 0) {
        iw[size_t(q)] = int32_t(pe[j]);
        pe[j] = q++;
        for (int32_t t = 0; t < len[j] - 1; t++) {
          iw[size_t(q++)] = iw[size_t(p++)];
        }
      }
    }
    cnz = q;
  }

  void order(const AmdOptions &options, util::Vector<int32_t> &perm)
  {
    for (int32_t i = 0; i <= n; i++) {
      head[i] = -1;
      next[i] = -1;
      last[i] = -1;
      hhead[i] = -1;
      nv[i] = 1;
      w[i] = 1;
      elen[i] = 0;
      degree[i] = len[i];
    }
    /* Node n is a placeholder element that collects the dense rows. */
    nv[n] = 0;
    elen[n] = -2;
    pe[n] = -1;
    w[n] = 0;
    len[n] = 0;
    mark = clear_w(0, 0);

    int32_t dense = n;
    if (options.dense_alpha >= 0.0) {
      const double t = options.dense_alpha * std::sqrt(double(n));
      dense = t < 16.0 ? 16 : (t > double(n) ? n : int32_t(t));
      dense = dense < n - 2 ? dense : n - 2;
    }

    int32_t nel = 0;
    /* Descending, so each initial degree list starts at its smallest index. */
    for (int32_t i = n - 1; i >= 0; i--) {
      const int32_t d = degree[i];
      if (d == 0) {
        elen[i] = -2;
        nel++;
        pe[i] = -1;
        w[i] = 0;
      }
      else if (d > dense) {
        info.dense_rows++;
        nv[i] = 0;
        elen[i] = -1;
        nel++;
        pe[i] = flip64(n);
        nv[n]++;
      }
      else {
        degree_list_insert(i, d);
      }
    }

    int32_t mindeg = 0;
    int32_t lemax = 0;
    while (nel < n) {
      /* --- Select the pivot: a variable of minimum approximate degree. */
      int32_t k = -1;
      for (; mindeg < n && (k = head[mindeg]) == -1; mindeg++) {
      }
      if (k < 0) {
        amd_fail("no pivot left");
      }
      if (next[k] != -1) {
        last[next[k]] = -1;
      }
      head[mindeg] = next[k];
      const int32_t elenk = elen[k];
      int32_t nvk = nv[k];
      nel += nvk;

      /* Lk has at most degree[k] entries: make room for it at the end. */
      if (elenk > 0 && cnz + mindeg >= nzmax) {
        garbage_collect();
      }

      /* --- Form the new element Lk: k's variables and the variables of every
       * element adjacent to k, which Lk absorbs. */
      int32_t dk = 0;
      nv[k] = -nvk;
      int64_t p = pe[k];
      const int64_t pk1 = elenk == 0 ? p : cnz;
      int64_t pk2 = pk1;
      for (int32_t k1 = 1; k1 <= elenk + 1; k1++) {
        int32_t e;
        int64_t pj;
        int32_t ln;
        if (k1 > elenk) {
          e = k;
          pj = p;
          ln = len[k] - elenk;
        }
        else {
          e = iw[size_t(p++)];
          pj = pe[e];
          ln = len[e];
        }
        for (int32_t k2 = 1; k2 <= ln; k2++) {
          const int32_t i = iw[size_t(pj++)];
          const int32_t nvi = nv[i];
          if (nvi <= 0) {
            continue;
          }
          if (pk2 >= nzmax) {
            amd_fail("new element overflows the workspace");
          }
          dk += nvi;
          nv[i] = -nvi;
          iw[size_t(pk2++)] = i;
          degree_list_remove(i);
        }
        if (e != k) {
          pe[e] = flip64(k);
          w[e] = 0;
        }
      }
      if (elenk != 0) {
        cnz = pk2;
      }
      degree[k] = dk;
      pe[k] = pk1;
      len[k] = int32_t(pk2 - pk1);
      elen[k] = -2;

      /* --- |Le \ Lk| for every element e adjacent to a variable of Lk:
       * afterwards w[e] - mark is that size, or w[e] < mark if untouched. */
      mark = clear_w(mark, lemax);
      for (int64_t pk = pk1; pk < pk2; pk++) {
        const int32_t i = iw[size_t(pk)];
        const int32_t eln = elen[i];
        if (eln <= 0) {
          continue;
        }
        const int32_t nvi = -nv[i];
        const int32_t wnvi = mark - nvi;
        for (int64_t q = pe[i]; q < pe[i] + eln; q++) {
          const int32_t e = iw[size_t(q)];
          if (w[e] >= mark) {
            w[e] -= nvi;
          }
          else if (w[e] != 0) {
            w[e] = degree[e] + wnvi;
          }
        }
      }

      /* --- Update the degree of each variable of Lk, pruning its list.
       * Elements with Le a subset of Lk are absorbed (aggressive
       * absorption); a variable with nothing outside Lk is eliminated with k
       * (mass elimination). */
      for (int64_t pk = pk1; pk < pk2; pk++) {
        const int32_t i = iw[size_t(pk)];
        const int64_t p1 = pe[i];
        const int64_t p2 = p1 + elen[i] - 1;
        int64_t pn = p1;
        uint64_t h = 0;
        int32_t d = 0;
        for (int64_t q = p1; q <= p2; q++) {
          const int32_t e = iw[size_t(q)];
          if (w[e] != 0) {
            const int32_t dext = w[e] - mark;
            if (dext > 0) {
              d += dext;
              iw[size_t(pn++)] = e;
              h += uint64_t(e);
            }
            else {
              pe[e] = flip64(k);
              w[e] = 0;
            }
          }
        }
        elen[i] = int32_t(pn - p1 + 1);
        const int64_t p3 = pn;
        const int64_t p4 = p1 + len[i];
        for (int64_t q = p2 + 1; q < p4; q++) {
          const int32_t j = iw[size_t(q)];
          const int32_t nvj = nv[j];
          if (nvj <= 0) {
            continue;
          }
          d += nvj;
          iw[size_t(pn++)] = j;
          h += uint64_t(j);
        }
        if (d == 0) {
          pe[i] = flip64(k);
          const int32_t nvi = -nv[i];
          dk -= nvi;
          nvk += nvi;
          nel += nvi;
          nv[i] = 0;
          elen[i] = -1;
          info.mass_eliminated++;
        }
        else {
          degree[i] = degree[i] < d ? degree[i] : d;
          /* Put k first: move the first variable to the end and the first
           * element to where that variable was. */
          iw[size_t(pn)] = iw[size_t(p3)];
          iw[size_t(p3)] = iw[size_t(p1)];
          iw[size_t(p1)] = k;
          len[i] = int32_t(pn - p1 + 1);
          const int32_t bucket = int32_t(h % uint64_t(n));
          next[i] = hhead[bucket];
          hhead[bucket] = i;
          last[i] = bucket;
        }
      }
      degree[k] = dk;
      lemax = lemax > dk ? lemax : dk;
      mark = clear_w(int64_t(mark) + lemax, lemax);

      /* --- Supervariable detection: variables of Lk with equal hashes are
       * compared list by list; identical ones merge into the first. */
      for (int64_t pk = pk1; pk < pk2; pk++) {
        int32_t i = iw[size_t(pk)];
        if (nv[i] >= 0) {
          continue;
        }
        const int32_t bucket = last[i];
        i = hhead[bucket];
        hhead[bucket] = -1;
        for (; i != -1 && next[i] != -1; i = next[i]) {
          const int32_t ln = len[i];
          const int32_t eln = elen[i];
          for (int64_t q = pe[i] + 1; q < pe[i] + ln; q++) {
            w[iw[size_t(q)]] = mark;
          }
          int32_t jlast = i;
          for (int32_t j = next[i]; j != -1;) {
            bool same = len[j] == ln && elen[j] == eln;
            for (int64_t q = pe[j] + 1; same && q < pe[j] + ln; q++) {
              if (w[iw[size_t(q)]] != mark) {
                same = false;
              }
            }
            if (same) {
              pe[j] = flip64(i);
              nv[i] += nv[j]; /* both negative: still flagged as in Lk */
              nv[j] = 0;
              elen[j] = -1;
              info.merged++;
              j = next[j];
              next[jlast] = j;
            }
            else {
              jlast = j;
              j = next[j];
            }
          }
          mark++;
        }
      }

      /* --- Finalize: restore nv, set the new degrees, rebuild the degree
       * lists, and compact Lk to its live variables. */
      int64_t pw = pk1;
      for (int64_t pk = pk1; pk < pk2; pk++) {
        const int32_t i = iw[size_t(pk)];
        const int32_t nvi = -nv[i];
        if (nvi <= 0) {
          continue;
        }
        nv[i] = nvi;
        int32_t d = degree[i] + dk - nvi;
        const int32_t dmax = n - nel - nvi;
        d = d < dmax ? d : dmax;
        degree_list_insert(i, d);
        mindeg = mindeg < d ? mindeg : d;
        degree[i] = d;
        iw[size_t(pw++)] = i;
      }
      nv[k] = nvk;
      len[k] = int32_t(pw - pk1);
      if (len[k] == 0) {
        pe[k] = -1;
        w[k] = 0;
      }
      if (elenk != 0) {
        cnz = pw;
      }
    }

    postorder(perm);
  }

  /* Numbers the assembly tree in postorder: an element comes after its child
   * elements (in increasing index) and then the variables absorbed into it.
   * The dense rows, children of node n, come last. */
  void postorder(util::Vector<int32_t> &perm)
  {
    for (int32_t i = 0; i <= n; i++) {
      if (pe[i] >= 0) {
        amd_fail("a live list survived the elimination");
      }
      pe[i] = flip64(pe[i]); /* now the parent, or -1 */
    }
    /* Each absorbed variable hangs off the element its chain leads to. */
    for (int32_t i = 0; i < n; i++) {
      if (nv[i] != 0) {
        continue;
      }
      int64_t j = pe[i];
      if (j < 0) {
        amd_fail("an absorbed variable has no parent");
      }
      while (nv[j] == 0) {
        j = pe[j];
      }
      const int64_t e = j;
      j = i;
      while (nv[j] == 0) {
        const int64_t jnext = pe[j];
        pe[j] = e;
        j = jnext;
      }
    }
    /* Child lists: absorbed variables first in the list build, then elements
     * pushed in front of them, so each list holds element children (in
     * increasing index) before variable children (in increasing index). */
    for (int32_t i = 0; i <= n; i++) {
      head[i] = -1;
    }
    for (int32_t j = n; j >= 0; j--) {
      if (nv[j] > 0 || pe[j] < 0) {
        continue;
      }
      next[j] = head[pe[j]];
      head[pe[j]] = j;
    }
    for (int32_t e = n; e >= 0; e--) {
      if (nv[e] <= 0 || pe[e] < 0) {
        continue;
      }
      next[e] = head[pe[e]];
      head[pe[e]] = e;
    }
    /* Iterative DFS from each root in increasing index (node n, holding the
     * dense rows, is the last root). `w` is the stack. */
    perm.clear();
    perm.ensure_capacity(size_t(n));
    for (int32_t r = 0; r <= n; r++) {
      if (pe[r] != -1) {
        continue;
      }
      int32_t top = 0;
      w[0] = r;
      while (top >= 0) {
        const int32_t node = w[top];
        const int32_t child = head[node];
        if (child != -1) {
          head[node] = next[child];
          w[++top] = child;
        }
        else {
          top--;
          if (node != n) {
            perm.append(node);
          }
        }
      }
    }
    if (int32_t(perm.size()) != n) {
      amd_fail("the postorder missed a node");
    }
  }
};

} // namespace

namespace detail {
void amd_order_checked(const CsrView &a,
                       util::Vector<int32_t> &perm,
                       const AmdOptions &options,
                       AmdInfo *info)
{
  perm.clear();
  if (a.n == 0) {
    if (info) {
      *info = AmdInfo{};
    }
    return;
  }
  AmdState s(a.n);
  s.build(a);
  s.order(options, perm);
  if (info) {
    *info = s.info;
  }
}
} // namespace detail

PatternError amd_order(const CsrView &a,
                       util::Vector<int32_t> &perm,
                       const AmdOptions &options,
                       AmdInfo *info)
{
  const PatternError err = check_pattern(a);
  if (err != PatternError::None) {
    perm.clear();
    return err;
  }
  detail::amd_order_checked(a, perm, options, info);
  return PatternError::None;
}

} // namespace litestl::solve
