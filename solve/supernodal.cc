#include "supernodal.h"

#include <algorithm>
#include <cstring>

namespace litestl::solve {

namespace {

using util::Vector;

template <typename T> void assign(Vector<T> &v, size_t n, T x)
{
  v.resize(n);
  T *p = v.data();
  for (size_t i = 0; i < n; i++) {
    p[i] = x;
  }
}

/* Subtrees of at least total / kTaskCount work are split into their children,
 * the root becoming a top front; below kParallelWork the whole tree is one
 * task. Neither changes a bit. */
constexpr int32_t kTaskCount = 48;
constexpr int64_t kParallelWork = int64_t(1) << 24;

/* Children lists, ascending, from a parent array. */
void children_of(int32_t n,
                 const Vector<int32_t> &parent,
                 Vector<int32_t> &ptr,
                 Vector<int32_t> &child)
{
  assign(ptr, size_t(n) + 1, 0);
  for (int32_t j = 0; j < n; j++) {
    if (parent[j] != -1) {
      ptr[parent[j] + 1]++;
    }
  }
  for (int32_t j = 0; j < n; j++) {
    ptr[j + 1] += ptr[j];
  }
  child.resize(size_t(ptr[n]));
  Vector<int32_t> fill;
  fill.resize(size_t(n));
  for (int32_t j = 0; j < n; j++) {
    fill[j] = ptr[j];
  }
  for (int32_t j = 0; j < n; j++) {
    if (parent[j] != -1) {
      child[fill[parent[j]]++] = j;
    }
  }
}

/* The elimination tree (Liu, 1986): for each column k, the rows i < k of its
 * upper triangle climb to their current roots, which become children of k.
 * The ancestor links are compressed to k along the way. */
void elimination_tree(int32_t n,
                      const Vector<int32_t> &cptr,
                      const Vector<int32_t> &crow,
                      Vector<int32_t> &parent)
{
  Vector<int32_t> anc;
  anc.resize(size_t(n));
  parent.resize(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    parent[k] = -1;
    anc[k] = -1;
    for (int32_t p = cptr[k]; p < cptr[k + 1]; p++) {
      for (int32_t i = crow[p]; i != -1 && i < k;) {
        const int32_t next = anc[i];
        anc[i] = k;
        if (next == -1) {
          parent[i] = k;
        }
        i = next;
      }
    }
  }
}

/* A postorder of the forest: roots ascending, children ascending.
 * post[k] = the node numbered k. */
void postorder(int32_t n, const Vector<int32_t> &parent, Vector<int32_t> &post)
{
  Vector<int32_t> ptr, child, next, stack;
  children_of(n, parent, ptr, child);
  next.resize(size_t(n));
  for (int32_t j = 0; j < n; j++) {
    next[j] = ptr[j];
  }
  post.resize(size_t(n));
  int32_t k = 0;
  for (int32_t r = 0; r < n; r++) {
    if (parent[r] != -1) {
      continue;
    }
    stack.append(r);
    while (stack.size() > 0) {
      const int32_t top = stack.last();
      if (next[top] == ptr[top + 1]) {
        stack.pop_back();
        post[k++] = top;
      } else {
        stack.append(child[next[top]++]);
      }
    }
  }
}

int32_t find_root(Vector<int32_t> &anc, int32_t i)
{
  int32_t r = i;
  while (anc[r] != r) {
    r = anc[r];
  }
  while (anc[i] != r) {
    const int32_t next = anc[i];
    anc[i] = r;
    i = next;
  }
  return r;
}

/* Column counts of L, diagonal included, after Gilbert, Ng and Peyton (1994),
 * for a postordered tree (parent[j] > j). lower: for each column j, the rows
 * i > j of A's lower triangle.
 *
 * Column j's count is the number of row subtrees containing j. Each row
 * subtree is the union of the tree paths from its leaves up to its row, so
 * its indicator is +1 at each leaf, -1 at the least common ancestor of each
 * two leaves consecutive in postorder, and -1 at the row's parent; summing
 * over each subtree gives the counts. j is a leaf of row i's subtree when no
 * earlier column of row i lies in j's subtree, [first[j], j]; the least
 * common ancestors come from a disjoint-set forest of the finished nodes. */
void column_counts(int32_t n,
                   const Vector<int32_t> &parent,
                   const Vector<int32_t> &lptr,
                   const Vector<int32_t> &lrow,
                   Vector<int32_t> &count)
{
  Vector<int32_t> first, prev_nbr, prev_leaf, anc;
  assign(first, size_t(n), int32_t(-1));
  for (int32_t k = 0; k < n; k++) {
    for (int32_t j = k; j != -1 && first[j] == -1; j = parent[j]) {
      first[j] = k;
    }
  }
  count.resize(size_t(n));
  prev_nbr.resize(size_t(n));
  prev_leaf.resize(size_t(n));
  anc.resize(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    count[k] = first[k] == k ? 1 : 0;
    prev_nbr[k] = -1;
    prev_leaf[k] = -1;
    anc[k] = k;
  }
  for (int32_t j = 0; j < n; j++) {
    if (parent[j] != -1) {
      count[parent[j]]--;
    }
    for (int32_t p = lptr[j]; p < lptr[j + 1]; p++) {
      const int32_t i = lrow[p];
      if (first[j] > prev_nbr[i]) {
        count[j]++;
        if (prev_leaf[i] != -1) {
          count[find_root(anc, prev_leaf[i])]--;
        }
        prev_leaf[i] = j;
      }
      prev_nbr[i] = j;
    }
    if (parent[j] != -1) {
      anc[j] = parent[j];
    }
  }
  for (int32_t j = 0; j < n; j++) {
    if (parent[j] != -1) {
      count[parent[j]] += count[j];
    }
  }
}

bool relax_merge(int64_t width, int64_t below, int64_t true_entries)
{
  const int64_t stored = width * (width - 1) / 2 + width * below;
  const int64_t zeros = stored - true_entries;
  for (const RelaxRule &rule : kRelaxRules) {
    if (width <= rule.max_width) {
      return zeros * rule.zeros_den <= int64_t(rule.zeros_num) * stored;
    }
  }
  return false;
}

/* A's entries as read (the upper triangle, diagonal included), in elimination
 * positions, without the dropped ones. */
struct Entries {
  Vector<int32_t> lo, hi, src;
};

} // namespace

CsrView drop_zero_entries(const CsrView &a,
                          util::Vector<int32_t> &row_ptr,
                          util::Vector<int32_t> &cols)
{
  row_ptr.resize(size_t(a.n) + 1);
  cols.clear();
  row_ptr[0] = 0;
  for (int32_t r = 0; r < a.n; r++) {
    for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
      const int32_t c = a.cols[p];
      bool keep = true;
      if (c != r && a.vals) {
        int32_t q = p;
        if (c < r) {
          const int32_t *b = a.cols + a.row_ptr[c], *e = a.cols + a.row_ptr[c + 1];
          q = int32_t(std::lower_bound(b, e, r) - a.cols);
        }
        keep = a.vals[q] != 0.0;
      }
      if (keep) {
        cols.append(c);
      }
    }
    row_ptr[r + 1] = int32_t(cols.size());
  }
  return {a.n, row_ptr.data(), cols.data(), nullptr, a.storage};
}

Status analyze_supernodal(const CsrView &a,
                          util::span<const int32_t> perm,
                          const SupernodalAnalyzeOptions &options,
                          SupernodalSymbolic &out)
{
  out = SupernodalSymbolic{};
  if (check_pattern(a) != PatternError::None || perm.size() != size_t(a.n) ||
      (options.drop_zeros && a.nnz() > 0 && !a.vals))
  {
    return Status::InvalidInput;
  }
  const int32_t n = a.n;
  {
    Vector<uint8_t> seen;
    assign(seen, size_t(n), uint8_t(0));
    for (const int32_t i : perm) {
      if (i < 0 || i >= n || seen[i]) {
        return Status::InvalidInput;
      }
      seen[i] = 1;
    }
  }
  out.n = n;

  Vector<int32_t> pinv;
  pinv.resize(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    pinv[perm[k]] = k;
  }

  /* The entries read, in the caller's elimination positions. */
  Entries e;
  for (int32_t r = 0; r < n; r++) {
    for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
      const int32_t c = a.cols[p];
      if (c < r) {
        continue;
      }
      if (options.drop_zeros && c != r && a.vals[p] == 0.0) {
        out.dropped.append(p);
        continue;
      }
      const int32_t kr = pinv[r], kc = pinv[c];
      e.lo.append(kr < kc ? kr : kc);
      e.hi.append(kr < kc ? kc : kr);
      e.src.append(p);
    }
  }
  const int32_t ne = int32_t(e.src.size());

  /* The elimination tree, from the upper triangle by columns. */
  Vector<int32_t> parent0;
  {
    Vector<int32_t> cptr, crow;
    assign(cptr, size_t(n) + 1, 0);
    for (int32_t q = 0; q < ne; q++) {
      if (e.lo[q] != e.hi[q]) {
        cptr[e.hi[q] + 1]++;
      }
    }
    for (int32_t k = 0; k < n; k++) {
      cptr[k + 1] += cptr[k];
    }
    crow.resize(size_t(cptr[n]));
    Vector<int32_t> fill;
    fill.resize(size_t(n));
    for (int32_t k = 0; k < n; k++) {
      fill[k] = cptr[k];
    }
    for (int32_t q = 0; q < ne; q++) {
      if (e.lo[q] != e.hi[q]) {
        crow[fill[e.hi[q]]++] = e.lo[q];
      }
    }
    elimination_tree(n, cptr, crow, parent0);
  }

  /* Postorder: post_of[k] = the position, in the caller's order, numbered k
   * in postorder; ipost its inverse. Every entry (lo, hi) has hi an ancestor
   * of lo, so the postorder keeps lo < hi. */
  Vector<int32_t> post_of, ipost, parent;
  postorder(n, parent0, post_of);
  ipost.resize(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    ipost[post_of[k]] = k;
  }
  parent.resize(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    const int32_t p = parent0[post_of[k]];
    parent[k] = p == -1 ? -1 : ipost[p];
  }
  for (int32_t q = 0; q < ne; q++) {
    e.lo[q] = ipost[e.lo[q]];
    e.hi[q] = ipost[e.hi[q]];
  }

  Vector<int32_t> count;
  {
    Vector<int32_t> lptr, lrow;
    assign(lptr, size_t(n) + 1, 0);
    for (int32_t q = 0; q < ne; q++) {
      if (e.lo[q] != e.hi[q]) {
        lptr[e.lo[q] + 1]++;
      }
    }
    for (int32_t k = 0; k < n; k++) {
      lptr[k + 1] += lptr[k];
    }
    lrow.resize(size_t(lptr[n]));
    Vector<int32_t> fill;
    fill.resize(size_t(n));
    for (int32_t k = 0; k < n; k++) {
      fill[k] = lptr[k];
    }
    for (int32_t q = 0; q < ne; q++) {
      if (e.lo[q] != e.hi[q]) {
        lrow[fill[e.lo[q]]++] = e.hi[q];
      }
    }
    column_counts(n, parent, lptr, lrow, count);
  }

  /* Fundamental supernodes: j joins j - 1's when j is j - 1's parent, its
   * only child, and its column is j - 1's minus the diagonal. */
  Vector<int32_t> nchild, sn0_first, sn0_parent, sn_of;
  assign(nchild, size_t(n), 0);
  for (int32_t j = 0; j < n; j++) {
    if (parent[j] != -1) {
      nchild[parent[j]]++;
    }
  }
  sn_of.resize(size_t(n));
  for (int32_t j = 0; j < n; j++) {
    if (j == 0 || !(parent[j - 1] == j && nchild[j] == 1 && count[j - 1] == count[j] + 1))
    {
      sn0_first.append(j);
    }
    sn_of[j] = int32_t(sn0_first.size()) - 1;
  }
  const int32_t ns0 = int32_t(sn0_first.size());
  sn0_first.append(n);
  sn0_parent.resize(size_t(ns0));
  for (int32_t s = 0; s < ns0; s++) {
    const int32_t p = parent[sn0_first[s + 1] - 1];
    sn0_parent[s] = p == -1 ? -1 : sn_of[p];
  }

  /* Relaxed supernodes (Ashcraft and Grimes): bottom up, each child joins its
   * parent's group, in increasing order, while kRelaxRules allow. A group is
   * its top supernode's columns and below them the top's rows; its members'
   * columns are padded with zeros to that structure. */
  Vector<int32_t> c0ptr, c0, merged_into, gtop;
  children_of(ns0, sn0_parent, c0ptr, c0);
  Vector<int64_t> gwidth, gtrue;
  gwidth.resize(size_t(ns0));
  gtrue.resize(size_t(ns0));
  assign(merged_into, size_t(ns0), int32_t(-1));
  for (int32_t s = 0; s < ns0; s++) {
    gwidth[s] = sn0_first[s + 1] - sn0_first[s];
    gtrue[s] = 0;
    for (int32_t j = sn0_first[s]; j < sn0_first[s + 1]; j++) {
      gtrue[s] += count[j] - 1;
    }
    if (!options.relax) {
      continue;
    }
    const int64_t below = count[sn0_first[s + 1] - 1] - 1;
    for (int32_t p = c0ptr[s]; p < c0ptr[s + 1]; p++) {
      const int32_t c = c0[p];
      if (relax_merge(gwidth[s] + gwidth[c], below, gtrue[s] + gtrue[c])) {
        merged_into[c] = s;
        gwidth[s] += gwidth[c];
        gtrue[s] += gtrue[c];
      }
    }
  }
  gtop.resize(size_t(ns0));
  for (int32_t s = ns0 - 1; s >= 0; s--) {
    gtop[s] = merged_into[s] == -1 ? s : gtop[merged_into[s]];
  }

  /* The final order: a postorder of the groups (roots and children by their
   * top, ascending), each group's columns after its children's subtrees, in
   * their postorder. That is a topological order of the elimination tree, so
   * L's structure is the same, column for column. */
  Vector<int32_t> order;  /* order[k] = the postorder column at final position k */
  Vector<int32_t> new_of; /* group top -> final supernode */
  {
    Vector<int32_t> gparent, gptr, gchild, mptr, members, next, stack;
    assign(gparent, size_t(ns0), int32_t(-1));
    for (int32_t s = 0; s < ns0; s++) {
      if (gtop[s] == s && sn0_parent[s] != -1) {
        gparent[s] = gtop[sn0_parent[s]];
      }
    }
    children_of(ns0, gparent, gptr, gchild);
    Vector<int32_t> mtop;
    mtop.resize(size_t(ns0));
    for (int32_t s = 0; s < ns0; s++) {
      mtop[s] = gtop[s] == s ? -1 : gtop[s];
    }
    children_of(ns0, mtop, mptr, members);
    assign(new_of, size_t(ns0), int32_t(-1));
    next.resize(size_t(ns0));
    for (int32_t s = 0; s < ns0; s++) {
      next[s] = gptr[s];
    }
    order.reserve_exact(size_t(n));
    for (int32_t r = 0; r < ns0; r++) {
      if (gtop[r] != r || gparent[r] != -1) {
        continue;
      }
      stack.append(r);
      while (stack.size() > 0) {
        const int32_t g = stack.last();
        if (next[g] < gptr[g + 1]) {
          stack.append(gchild[next[g]++]);
          continue;
        }
        stack.pop_back();
        new_of[g] = int32_t(out.sn_first.size());
        out.sn_first.append(int32_t(order.size()));
        /* The members ascend and end with the top itself. */
        for (int32_t p = mptr[g]; p <= mptr[g + 1]; p++) {
          const int32_t s = p < mptr[g + 1] ? members[p] : g;
          for (int32_t j = sn0_first[s]; j < sn0_first[s + 1]; j++) {
            order.append(j);
          }
        }
      }
    }
    out.nsuper = int32_t(out.sn_first.size());
    out.sn_first.append(n);
    out.sn_parent.resize(size_t(out.nsuper));
    for (int32_t g = 0; g < ns0; g++) {
      if (new_of[g] != -1) {
        out.sn_parent[new_of[g]] = gparent[g] == -1 ? -1 : new_of[gparent[g]];
      }
    }
  }
  const int32_t ns = out.nsuper;
  children_of(ns, out.sn_parent, out.sn_child_ptr, out.sn_child);

  Vector<int32_t> fpos; /* postorder column -> final position */
  fpos.resize(size_t(n));
  out.perm.resize(size_t(n));
  out.iperm.resize(size_t(n));
  out.col_count.resize(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    fpos[order[k]] = k;
    out.perm[k] = perm[post_of[order[k]]];
    out.iperm[out.perm[k]] = k;
    out.col_count[k] = count[order[k]] - 1;
    out.nnz_l_structural += out.col_count[k];
  }
  Vector<int32_t> snf; /* final position -> supernode */
  snf.resize(size_t(n));
  for (int32_t s = 0; s < ns; s++) {
    for (int32_t j = out.sn_first[s]; j < out.sn_first[s + 1]; j++) {
      snf[j] = s;
    }
  }

  /* The entries by supernode (of their column), ascending by position in
   * vals within each. */
  assign(out.asm_ptr, size_t(ns) + 1, 0);
  for (int32_t q = 0; q < ne; q++) {
    e.lo[q] = fpos[e.lo[q]];
    e.hi[q] = fpos[e.hi[q]];
    out.asm_ptr[snf[e.lo[q]] + 1]++;
  }
  for (int32_t s = 0; s < ns; s++) {
    out.asm_ptr[s + 1] += out.asm_ptr[s];
  }
  Vector<int32_t> by_sn; /* entry indices, bucketed */
  by_sn.resize(size_t(ne));
  {
    Vector<int32_t> fill;
    fill.resize(size_t(ns));
    for (int32_t s = 0; s < ns; s++) {
      fill[s] = out.asm_ptr[s];
    }
    for (int32_t q = 0; q < ne; q++) {
      by_sn[fill[snf[e.lo[q]]]++] = q;
    }
  }

  /* Row structures: a supernode's rows below its columns are those of its
   * entries and of its children's structures. */
  Vector<int32_t> mark;
  assign(mark, size_t(n), int32_t(-1));
  out.sn_row_ptr.resize(size_t(ns) + 1);
  out.sn_row_ptr[0] = 0;
  for (int32_t s = 0; s < ns; s++) {
    const int32_t last = out.sn_first[s + 1] - 1;
    const int64_t begin = int64_t(out.sn_rows.size());
    for (int32_t p = out.asm_ptr[s]; p < out.asm_ptr[s + 1]; p++) {
      const int32_t i = e.hi[by_sn[p]];
      if (i > last && mark[i] != s) {
        mark[i] = s;
        out.sn_rows.append(i);
      }
    }
    for (int32_t p = out.sn_child_ptr[s]; p < out.sn_child_ptr[s + 1]; p++) {
      const int32_t c = out.sn_child[p];
      for (int64_t q = out.sn_row_ptr[c]; q < out.sn_row_ptr[c + 1]; q++) {
        const int32_t i = out.sn_rows.data()[q];
        if (i > last && mark[i] != s) {
          mark[i] = s;
          out.sn_rows.append(i);
        }
      }
    }
    std::sort(out.sn_rows.data() + begin, out.sn_rows.data() + out.sn_rows.size());
    out.sn_row_ptr[s + 1] = int64_t(out.sn_rows.size());
  }

  /* L's blocks, the assembly map and the extend-add map. relpos[i] = row i's
   * index in the current supernode's front. */
  out.l_offset.resize(size_t(ns) + 1);
  out.l_offset[0] = 0;
  out.sn_work.resize(size_t(ns));
  for (int32_t s = 0; s < ns; s++) {
    const int64_t w = out.width(s), m = w + out.rows_below(s);
    out.l_offset[s + 1] = out.l_offset[s] + m * w;
    out.nnz_l += w * (w - 1) / 2 + w * (m - w);
    int64_t work = 0;
    for (int64_t t = 0; t < w; t++) {
      work += (m - t - 1) * (m - t - 1);
    }
    out.sn_work[s] = work;
  }
  out.asm_src.resize(size_t(ne));
  out.asm_dst.resize(size_t(ne));
  out.ea_map.resize(out.sn_rows.size());
  Vector<int32_t> relpos;
  relpos.resize(size_t(n));
  for (int32_t s = 0; s < ns; s++) {
    const int32_t first = out.sn_first[s], last = out.sn_first[s + 1] - 1,
                  w = out.width(s);
    const int64_t m = int64_t(w) + out.rows_below(s);
    const int32_t *rows = out.sn_rows.data() + out.sn_row_ptr[s];
    for (int32_t t = 0; t < out.rows_below(s); t++) {
      relpos[rows[t]] = w + t;
    }
    for (int32_t p = out.asm_ptr[s]; p < out.asm_ptr[s + 1]; p++) {
      const int32_t q = by_sn[p];
      const int32_t i = e.hi[q], j = e.lo[q];
      const int64_t row = i <= last ? i - first : relpos[i];
      out.asm_src[p] = e.src[q];
      out.asm_dst[p] = out.l_offset[s] + int64_t(j - first) * m + row;
    }
    for (int32_t p = out.sn_child_ptr[s]; p < out.sn_child_ptr[s + 1]; p++) {
      const int32_t c = out.sn_child[p];
      for (int64_t q = out.sn_row_ptr[c]; q < out.sn_row_ptr[c + 1]; q++) {
        const int32_t i = out.sn_rows.data()[q];
        out.ea_map.data()[q] = i <= last ? i - first : relpos[i];
      }
    }
  }

  /* The schedule. Subtree work, and each supernode's first descendant. */
  Vector<int64_t> sub_work;
  Vector<int32_t> desc_first, task_of;
  sub_work.resize(size_t(ns));
  assign(desc_first, size_t(ns), int32_t(-1));
  int64_t total = 0;
  for (int32_t s = 0; s < ns; s++) {
    sub_work[s] = out.sn_work[s];
    total += out.sn_work[s];
    for (int32_t x = s; x != -1 && desc_first[x] == -1; x = out.sn_parent[x]) {
      desc_first[x] = s;
    }
  }
  for (int32_t s = 0; s < ns; s++) {
    if (out.sn_parent[s] != -1) {
      sub_work[out.sn_parent[s]] += sub_work[s];
    }
  }
  /* Split the heaviest subtree (ties: the smaller root) until every subtree
   * is under the limit or a leaf. */
  const bool parallel = total >= kParallelWork;
  const int64_t limit = parallel ? total / kTaskCount : INT64_MAX;
  Vector<int32_t> roots;
  {
    Vector<int32_t> heap;
    auto lighter = [&](int32_t x, int32_t y) {
      return sub_work[x] != sub_work[y] ? sub_work[x] < sub_work[y] : x > y;
    };
    for (int32_t s = 0; s < ns; s++) {
      if (out.sn_parent[s] == -1) {
        heap.append(s);
      }
    }
    if (parallel) {
      std::make_heap(heap.data(), heap.data() + heap.size(), lighter);
      while (heap.size() > 0) {
        std::pop_heap(heap.data(), heap.data() + heap.size(), lighter);
        const int32_t s = heap.pop_back();
        const bool leaf = out.sn_child_ptr[s] == out.sn_child_ptr[s + 1];
        if (sub_work[s] <= limit || leaf) {
          roots.append(s);
          continue;
        }
        for (int32_t p = out.sn_child_ptr[s]; p < out.sn_child_ptr[s + 1]; p++) {
          heap.append(out.sn_child[p]);
          std::push_heap(heap.data(), heap.data() + heap.size(), lighter);
        }
      }
    } else {
      for (const int32_t s : heap) {
        roots.append(s);
      }
    }
    std::sort(roots.data(), roots.data() + roots.size());
  }
  /* Consecutive subtrees share a task while their work stays under the
   * limit. */
  assign(task_of, size_t(ns), int32_t(-1));
  out.task_ptr.append(0);
  {
    int64_t work = 0;
    for (const int32_t r : roots) {
      if (out.ntasks > 0 && work + sub_work[r] <= limit) {
        work += sub_work[r];
      } else {
        if (out.ntasks > 0) {
          out.task_ptr.append(int32_t(out.sched.size()));
        }
        out.ntasks++;
        work = sub_work[r];
      }
      for (int32_t s = desc_first[r]; s <= r; s++) {
        task_of[s] = out.ntasks - 1;
        out.sched.append(s);
      }
    }
    if (out.ntasks > 0) {
      out.task_ptr.append(int32_t(out.sched.size()));
    }
    for (int32_t s = 0; s < ns; s++) {
      if (task_of[s] == -1) {
        task_of[s] = out.ntasks;
        out.sched.append(s);
      }
    }
  }

  /* The arena. Each stack works the same way: a front's update matrix goes
   * on top, above its children's; once they are consumed it moves down to
   * where the first of them began. A task's roots (whose parents are top
   * fronts) are built in slots of their own at the bottom of the top arena
   * instead. */
  out.sn_task.resize(size_t(ns));
  out.u_work.resize(size_t(ns));
  out.u_offset.resize(size_t(ns));
  out.in_scratch.resize(size_t(ns));
  int64_t slots = 0;
  for (int32_t s = 0; s < ns; s++) {
    out.sn_task[s] = task_of[s] < out.ntasks ? task_of[s] : -1;
    const int32_t p = out.sn_parent[s];
    const bool root = out.sn_task[s] != -1 && (p == -1 || task_of[p] != task_of[s]);
    out.in_scratch[s] = out.sn_task[s] != -1 && !root;
    if (root) {
      out.u_work[s] = out.u_offset[s] = slots;
      slots += SupernodalSymbolic::packed_size(out.rows_below(s));
    }
  }
  auto stack = [&](int32_t begin, int32_t end, int64_t base) {
    int64_t top = base, peak = base;
    for (int32_t p = begin; p < end; p++) {
      const int32_t s = out.sched[p];
      const int64_t size = SupernodalSymbolic::packed_size(out.rows_below(s));
      int64_t low = -1;
      for (int32_t q = out.sn_child_ptr[s]; q < out.sn_child_ptr[s + 1]; q++) {
        const int32_t c = out.sn_child[q];
        /* In a task, the children are in its scratch; above the tasks,
         * only top fronts are on the stack. */
        if (out.sn_task[s] != -1 ? out.in_scratch[c] != 0 : out.sn_task[c] == -1) {
          low = out.u_offset[c];
          break;
        }
      }
      if (out.sn_task[s] != -1 && !out.in_scratch[s]) {
        /* A task's root: built in its slot; its children leave the stack. */
        if (low != -1) {
          top = low;
        }
        continue;
      }
      out.u_work[s] = top;
      top += size;
      peak = std::max(peak, top);
      if (low != -1) {
        top = low + size;
        out.u_offset[s] = low;
      } else {
        out.u_offset[s] = out.u_work[s];
      }
    }
    return peak;
  };
  for (int32_t t = 0; t < out.ntasks; t++) {
    out.task_arena =
        std::max(out.task_arena, stack(out.task_ptr[t], out.task_ptr[t + 1], 0));
  }
  out.top_arena = stack(out.task_ptr[out.ntasks], ns, slots);
  out.arena_size = out.top_arena + out.task_arena;
  return Status::Ok;
}

} // namespace litestl::solve
