/* solve::analyze_supernodal, the supernodal symbolic analysis: column counts
 * against Ldlt's, the fundamental and relaxed supernodes, the row structures,
 * the assembly and extend-add maps (decoded, and driven by a reference
 * multifrontal factorization compared with Ldlt's), the schedule, the arena
 * (a simulated run), drop_zeros, and a determinism golden. */

#include "../solve/amd.h"
#include "../solve/supernodal.h"
#include "../util/hash128.h"

#include "solve_test_matrices.h"
#include "test_harness.h"

#include <cinttypes>
#include <cmath>
#include <cstring>

test_init;

using namespace litestl;
using solve::Status;
using solve::SupernodalSymbolic;
using test::Csr;

namespace {

util::Vector<int32_t> amd_perm(const Csr &a)
{
  util::Vector<int32_t> p;
  solve::amd_order(a.view(), p);
  return p;
}

util::Vector<int32_t> natural(int32_t n)
{
  util::Vector<int32_t> p;
  for (int32_t i = 0; i < n; i++) {
    p.append(i);
  }
  return p;
}

/* The global row of a supernode's front index. */
int32_t front_row(const SupernodalSymbolic &s, int32_t sn, int64_t local)
{
  const int32_t w = s.width(sn);
  return local < w ? s.sn_first[sn] + int32_t(local)
                   : s.sn_rows.data()[s.sn_row_ptr[sn] + local - w];
}

/* The front index of global row i in supernode sn, or -1. */
int64_t front_index(const SupernodalSymbolic &s, int32_t sn, int32_t i)
{
  if (i >= s.sn_first[sn] && i < s.sn_first[sn + 1]) {
    return i - s.sn_first[sn];
  }
  const int32_t *b = s.sn_rows.data() + s.sn_row_ptr[sn],
                *e = s.sn_rows.data() + s.sn_row_ptr[sn + 1];
  const int32_t *p = std::lower_bound(b, e, i);
  return p < e && *p == i ? s.width(sn) + (p - b) : -1;
}

void check_tree_and_schedule(const SupernodalSymbolic &s, test::FailureLog &log)
{
  const int32_t ns = s.nsuper;
  if (s.sn_first[0] != 0 || s.sn_first[ns] != s.n) {
    log.fail([&] { fprintf(stderr, "sn_first ends\n"); });
  }
  for (int32_t k = 0; k < ns; k++) {
    if (s.sn_first[k + 1] <= s.sn_first[k] ||
        (s.sn_parent[k] != -1 && s.sn_parent[k] <= k))
    {
      log.fail([&] { fprintf(stderr, "supernode %d\n", k); });
    }
    for (int32_t p = s.sn_child_ptr[k]; p < s.sn_child_ptr[k + 1]; p++) {
      if (s.sn_parent[s.sn_child[p]] != k ||
          (p > s.sn_child_ptr[k] && s.sn_child[p] <= s.sn_child[p - 1]))
      {
        log.fail([&] { fprintf(stderr, "children of %d\n", k); });
      }
    }
    /* Rows ascend, all below the supernode's columns, and lie in the
     * parent's front. */
    for (int64_t q = s.sn_row_ptr[k]; q < s.sn_row_ptr[k + 1]; q++) {
      const int32_t i = s.sn_rows.data()[q];
      if (i < s.sn_first[k + 1] ||
          (q > s.sn_row_ptr[k] && i <= s.sn_rows.data()[q - 1]) || s.sn_parent[k] == -1 ||
          front_index(s, s.sn_parent[k], i) < 0)
      {
        log.fail([&] { fprintf(stderr, "row %d of supernode %d\n", i, k); });
      }
    }
  }
  /* The schedule: sched is a permutation of the supernodes; each task is
   * closed under children; each list ascends. */
  util::Vector<int32_t> region;
  region.resize(size_t(ns));
  for (int32_t k = 0; k < ns; k++) {
    region[k] = -2;
  }
  if (int32_t(s.sched.size()) != ns || int32_t(s.task_ptr.size()) != s.ntasks + 1 ||
      s.task_ptr[0] != 0)
  {
    log.fail([&] { fprintf(stderr, "schedule sizes\n"); });
    return;
  }
  for (int32_t t = 0; t <= s.ntasks; t++) {
    const int32_t b = s.task_ptr[t], e = t < s.ntasks ? s.task_ptr[t + 1] : ns;
    for (int32_t p = b; p < e; p++) {
      if (region[s.sched[p]] != -2 || (p > b && s.sched[p] <= s.sched[p - 1])) {
        log.fail([&] { fprintf(stderr, "sched %d\n", p); });
      }
      region[s.sched[p]] = t;
      if (s.sn_task[s.sched[p]] != (t < s.ntasks ? t : -1)) {
        log.fail([&] { fprintf(stderr, "sn_task of %d\n", s.sched[p]); });
      }
    }
  }
  for (int32_t k = 0; k < ns; k++) {
    for (int32_t p = s.sn_child_ptr[k]; p < s.sn_child_ptr[k + 1]; p++) {
      const int32_t c = s.sn_child[p];
      if (region[k] < s.ntasks && region[c] != region[k]) {
        log.fail([&] { fprintf(stderr, "task %d not closed at %d\n", region[k], c); });
      }
    }
  }
}

/* Against Ldlt on the final permutation: the counts column by column, and
 * every true entry of a column inside its supernode's structure. With
 * fundamental supernodes the structures are exact and each supernode is a
 * maximal chain. */
void check_structure(const Csr &a,
                     const SupernodalSymbolic &s,
                     bool fundamental,
                     test::FailureLog &log)
{
  solve::Ldlt ldlt;
  test_assert(ldlt.analyze(a.view(), {s.perm.data(), s.perm.size()}) == Status::Ok);
  test_assert(ldlt.factorize(a.view()) == Status::Ok);
  test_assert(ldlt.nnz_l() == s.nnz_l_structural);
  const auto lp = ldlt.l_col_ptr();
  const auto li = ldlt.l_rows();
  const auto et = ldlt.etree();
  for (int32_t sn = 0; sn < s.nsuper; sn++) {
    const int32_t first = s.sn_first[sn], last = s.sn_first[sn + 1] - 1;
    for (int32_t j = first; j <= last; j++) {
      if (lp[j + 1] - lp[j] != s.col_count[j]) {
        log.fail([&] {
          fprintf(stderr,
                  "column %d: %d against Ldlt's %d\n",
                  j,
                  s.col_count[j],
                  int32_t(lp[j + 1] - lp[j]));
        });
      }
      for (int64_t p = lp[j]; p < lp[j + 1]; p++) {
        if (front_index(s, sn, li[p]) < 0) {
          log.fail(
              [&] { fprintf(stderr, "L(%d, %d) outside supernode %d\n", li[p], j, sn); });
        }
      }
      if (fundamental) {
        if (s.col_count[j] != last - j + s.rows_below(sn) || (j < last && et[j] != j + 1))
        {
          log.fail([&] {
            fprintf(stderr, "supernode %d is not a chain with nested structures\n", sn);
          });
        }
      }
    }
    if (fundamental && sn + 1 < s.nsuper && et[last] == last + 1) {
      int32_t children = 0;
      for (int32_t j = 0; j < s.n; j++) {
        children += et[j] == last + 1;
      }
      if (children == 1 && s.col_count[last] == s.col_count[last + 1] + 1) {
        log.fail(
            [&] { fprintf(stderr, "supernodes %d and %d should be one\n", sn, sn + 1); });
      }
    }
  }
  int64_t stored = 0;
  for (int32_t sn = 0; sn < s.nsuper; sn++) {
    const int64_t w = s.width(sn);
    stored += w * (w - 1) / 2 + w * s.rows_below(sn);
  }
  test_assert(stored == s.nnz_l && s.nnz_l >= s.nnz_l_structural);
  if (fundamental) {
    test_assert(s.nnz_l == s.nnz_l_structural);
  }
}

/* The assembly map, decoded: each value read lands at its own (row, column)
 * of P A Pᵀ, once; the dropped ones nowhere. The extend-add map: each of a
 * child's rows is the same row in the parent's front. */
void check_maps(const Csr &a, const SupernodalSymbolic &s, test::FailureLog &log)
{
  util::Vector<int32_t> row_of, seen;
  for (int32_t r = 0; r < a.n; r++) {
    for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
      row_of.append(r);
      seen.append(0);
    }
  }
  for (int32_t sn = 0; sn < s.nsuper; sn++) {
    const int64_t m = s.width(sn) + s.rows_below(sn);
    for (int32_t q = s.asm_ptr[sn]; q < s.asm_ptr[sn + 1]; q++) {
      const int32_t p = s.asm_src[q];
      const int64_t off = s.asm_dst[q] - s.l_offset[sn];
      const int32_t i = s.iperm[row_of[p]], j = s.iperm[a.cols[p]];
      const int32_t lo = i < j ? i : j, hi = i < j ? j : i;
      seen[p]++;
      if (off < 0 || off >= m * s.width(sn) || s.sn_first[sn] + off / m != lo ||
          front_row(s, sn, off % m) != hi)
      {
        log.fail([&] { fprintf(stderr, "entry %d of supernode %d\n", p, sn); });
      }
    }
    for (int32_t c = s.sn_child_ptr[sn]; c < s.sn_child_ptr[sn + 1]; c++) {
      const int32_t ch = s.sn_child[c];
      for (int64_t q = s.sn_row_ptr[ch]; q < s.sn_row_ptr[ch + 1]; q++) {
        if (front_row(s, sn, s.ea_map.data()[q]) != s.sn_rows.data()[q]) {
          log.fail([&] { fprintf(stderr, "extend-add %d -> %d\n", ch, sn); });
        }
      }
    }
  }
  for (const int32_t p : s.dropped) {
    seen[p] += 2;
  }
  for (int32_t p = 0; p < a.row_ptr[a.n]; p++) {
    const bool read = a.cols[p] >= row_of[p];
    if (seen[p] != (read ? (s.dropped.contains(p) ? 2 : 1) : 0)) {
      log.fail([&] { fprintf(stderr, "position %d seen %d times\n", p, seen[p]); });
    }
  }
}

struct Interval {
  int64_t begin, end;
  int32_t sn;
};

/**
 * A reference multifrontal LDLᵀ through the maps, in the schedule's order,
 * on one worker (the top arena, then the task scratch), with the arena
 * checked as it runs: every update matrix is allocated where nothing live is,
 * each task leaves the scratch empty, and the highest ends reached are the
 * two arenas' sizes. L and D are compared with Ldlt's on the same
 * permutation; relaxation's zeros stay exactly zero.
 */
void check_numeric(const Csr &a, const SupernodalSymbolic &s, test::FailureLog &log)
{
  const int32_t ns = s.nsuper;
  util::Vector<double> lx, arena, d;
  lx.resize(size_t(s.l_offset[ns]));
  for (int64_t q = 0; q < s.l_offset[ns]; q++) {
    lx.data()[q] = 0.0;
  }
  arena.resize(size_t(s.arena_size));
  for (int64_t q = 0; q < s.arena_size; q++) {
    arena.data()[q] = NAN;
  }
  d.resize(size_t(s.n));
  util::Vector<Interval> live;
  int64_t reached_top = 0, reached_scratch = 0;
  auto base = [&](int32_t sn) { return s.in_scratch[sn] ? s.top_arena : int64_t(0); };
  auto overlaps = [&](int64_t b, int64_t e, int32_t except) {
    for (const Interval &x : live) {
      if (x.sn != except && b < x.end && x.begin < e && b < e) {
        return true;
      }
    }
    return false;
  };
  for (int32_t p = 0; p < ns; p++) {
    const int32_t sn = s.sched[p];
    const int32_t w = s.width(sn), r = s.rows_below(sn);
    const int64_t m = int64_t(w) + r;
    double *bl = lx.data() + s.l_offset[sn];
    const int64_t work = base(sn) + s.u_work[sn], dest = base(sn) + s.u_offset[sn];
    double *u = arena.data() + work;
    const int64_t usize = SupernodalSymbolic::packed_size(r);
    const int64_t limit = s.in_scratch[sn] ? s.arena_size : s.top_arena;
    if (s.u_work[sn] < 0 || work + usize > limit || overlaps(work, work + usize, -1)) {
      log.fail([&] { fprintf(stderr, "update matrix of %d overlaps\n", sn); });
      return;
    }
    int64_t &reached = s.in_scratch[sn] ? reached_scratch : reached_top;
    reached = std::max(reached, work + usize - base(sn));
    live.append({work, work + usize, sn});
    for (int64_t q = 0; q < usize; q++) {
      u[q] = 0.0;
    }
    auto at = [&](int64_t i, int64_t j) -> double & {
      return j < w ? bl[i + j * m] : u[SupernodalSymbolic::packed_index(r, i - w, j - w)];
    };
    for (int32_t q = s.asm_ptr[sn]; q < s.asm_ptr[sn + 1]; q++) {
      lx.data()[s.asm_dst[q]] = a.vals[s.asm_src[q]];
    }
    for (int32_t c = s.sn_child_ptr[sn]; c < s.sn_child_ptr[sn + 1]; c++) {
      const int32_t ch = s.sn_child[c];
      const int32_t rc = s.rows_below(ch);
      const double *uc = arena.data() + base(ch) + s.u_offset[ch];
      const int32_t *map = s.ea_map.data() + s.sn_row_ptr[ch];
      for (int32_t y = 0; y < rc; y++) {
        for (int32_t x = y; x < rc; x++) {
          at(map[x], map[y]) += uc[SupernodalSymbolic::packed_index(rc, x, y)];
        }
      }
      for (size_t k = 0; k < live.size(); k++) {
        if (live[int(k)].sn == ch) {
          live.remove_at(int(k));
          break;
        }
      }
    }
    for (int64_t k = 0; k < w; k++) {
      const double dk = bl[k + k * m];
      d[s.sn_first[sn] + int32_t(k)] = dk;
      for (int64_t j = k + 1; j < m; j++) {
        const double ljk = bl[j + k * m] / dk;
        for (int64_t i = j; i < m; i++) {
          at(i, j) -= bl[i + k * m] / dk * dk * ljk;
        }
      }
      for (int64_t i = k + 1; i < m; i++) {
        bl[i + k * m] /= dk;
      }
    }
    /* Move the update matrix down, over the consumed children. */
    live.last().sn = -1;
    if (overlaps(dest, dest + usize, -1)) {
      log.fail(
          [&] { fprintf(stderr, "update matrix of %d moves onto a live one\n", sn); });
      return;
    }
    memmove(arena.data() + dest, u, sizeof(double) * size_t(usize));
    live.last() = {dest, dest + usize, sn};
    /* A task's end leaves its scratch empty. */
    const bool task_ends = s.sn_task[sn] != -1 &&
                           (p + 1 == ns || s.sn_task[s.sched[p + 1]] != s.sn_task[sn]);
    for (const Interval &x : live) {
      if (task_ends && x.begin >= s.top_arena && x.end > x.begin) {
        log.fail([&] {
          fprintf(stderr, "task %d leaves %d in the scratch\n", s.sn_task[sn], x.sn);
        });
      }
    }
  }
  test_assert(reached_top == s.top_arena && reached_scratch == s.task_arena);
  test_assert(s.arena_size == s.top_arena + s.task_arena);

  solve::Ldlt ldlt;
  test_assert(ldlt.analyze(a.view(), {s.perm.data(), s.perm.size()}) == Status::Ok);
  test_assert(ldlt.factorize(a.view()) == Status::Ok);
  double dmax = 0.0;
  for (int32_t k = 0; k < s.n; k++) {
    dmax = std::max(dmax, std::fabs(ldlt.d()[k]));
  }
  const auto lp = ldlt.l_col_ptr();
  for (int32_t sn = 0; sn < ns; sn++) {
    const int64_t w = s.width(sn), m = w + s.rows_below(sn);
    const double *bl = lx.data() + s.l_offset[sn];
    for (int32_t j = s.sn_first[sn]; j < s.sn_first[sn + 1]; j++) {
      const int64_t col = j - s.sn_first[sn];
      if (std::fabs(d[j] - ldlt.d()[j]) > 0x1p-30 * dmax) {
        log.fail([&] { fprintf(stderr, "D[%d] %g against %g\n", j, d[j], ldlt.d()[j]); });
      }
      util::Vector<uint8_t> structural;
      for (int64_t i = 0; i < m; i++) {
        structural.append(0);
      }
      for (int64_t p = lp[j]; p < lp[j + 1]; p++) {
        const int64_t i = front_index(s, sn, ldlt.l_rows()[p]);
        if (i < 0) {
          /* Under drop_zeros, Ldlt's structure keeps the dropped zeros; its
           * entries there are exactly zero. */
          if (ldlt.l_values()[p] != 0.0) {
            log.fail([&] {
              fprintf(stderr, "L(%d, %d) outside the structure\n", ldlt.l_rows()[p], j);
            });
          }
          continue;
        }
        structural[int(i)] = 1;
        if (std::fabs(bl[i + col * m] - ldlt.l_values()[p]) >
            0x1p-30 * (1.0 + std::fabs(ldlt.l_values()[p])))
        {
          log.fail([&] { fprintf(stderr, "L(%d, %d)\n", ldlt.l_rows()[p], j); });
        }
      }
      for (int64_t i = col + 1; i < m; i++) {
        if (!structural[int(i)] && bl[i + col * m] != 0.0) {
          log.fail([&] {
            fprintf(stderr,
                    "padding L(%d, %d) = %g\n",
                    front_row(s, sn, i),
                    j,
                    bl[i + col * m]);
          });
        }
      }
    }
  }
}

SupernodalSymbolic analyze(const Csr &a,
                           const util::Vector<int32_t> &perm,
                           bool relax = true,
                           bool drop = false)
{
  SupernodalSymbolic s;
  solve::SupernodalAnalyzeOptions o;
  o.relax = relax;
  o.drop_zeros = drop;
  test_assert(solve::analyze_supernodal(a.view(), {perm.data(), perm.size()}, o, s) ==
              Status::Ok);
  return s;
}

/* All the checks, for fundamental and relaxed supernodes. */
void check_all(const char *name,
               const Csr &a,
               const util::Vector<int32_t> &perm,
               bool numeric = true)
{
  test::FailureLog log(name);
  for (const bool relax : {false, true}) {
    const SupernodalSymbolic s = analyze(a, perm, relax);
    test_assert(s.n == a.n);
    test_assert(s.perm.size() == size_t(a.n));
    for (int32_t k = 0; k < a.n; k++) {
      test_assert(s.iperm[s.perm[k]] == k);
    }
    check_tree_and_schedule(s, log);
    check_structure(a, s, !relax, log);
    check_maps(a, s, log);
    if (numeric) {
      check_numeric(a, s, log);
    }
  }
  /* Upper storage gives the same analysis, but for the positions read. */
  const Csr up = test::upper_of(a);
  const SupernodalSymbolic s = analyze(a, perm), u = analyze(up, perm);
  auto same = [](const auto &x, const auto &y) {
    return x.size() == y.size() &&
           (x.size() == 0 || memcmp(x.data(), y.data(), x.size() * sizeof(x[0])) == 0);
  };
  test_assert(same(s.perm, u.perm) && same(s.sn_first, u.sn_first) &&
              same(s.sn_rows, u.sn_rows) && same(s.ea_map, u.ea_map) &&
              same(s.asm_dst, u.asm_dst) && same(s.u_offset, u.u_offset) &&
              s.arena_size == u.arena_size && same(s.sched, u.sched));
  check_maps(up, u, log);
  test_assert(log.finish());
  printf("  %-16s n %6d  supernodes %5d (fundamental %5d)  nnz(L) %8" PRId64
         " stored %8" PRId64 "  tasks %2d  arena %" PRId64 " + %" PRId64 "\n",
         name,
         a.n,
         s.nsuper,
         analyze(a, perm, false).nsuper,
         s.nnz_l_structural,
         s.nnz_l,
         s.ntasks,
         s.top_arena,
         s.task_arena);
}

Csr pattern_from_edges(int32_t n,
                       const util::Vector<int32_t> &edges,
                       bool diagonal = true)
{
  util::Vector<test::Triplet> t;
  for (int32_t i = 0; i < n && diagonal; i++) {
    t.append({i, i, 1.0});
  }
  for (size_t e = 0; e + 1 < edges.size(); e += 2) {
    t.append({edges[e], edges[e + 1], 1.0});
    t.append({edges[e + 1], edges[e], 1.0});
  }
  Csr m = test::csr_from_triplets(n, t);
  for (int32_t i = 0; i < n; i++) {
    for (int32_t p = m.row_ptr[i]; p < m.row_ptr[i + 1]; p++) {
      m.vals[p] = m.cols[p] == i ? 2.0 * double(m.row_ptr[i + 1] - m.row_ptr[i]) : -1.0;
    }
  }
  return m;
}

void test_edge_cases()
{
  Csr empty;
  empty.row_ptr.append(0);
  {
    const SupernodalSymbolic s = analyze(empty, {});
    test_assert(s.nsuper == 0 && s.arena_size == 0 && s.nnz_l == 0 && s.ntasks == 0);
  }
  check_all("one", pattern_from_edges(1, {}), natural(1));
  check_all("diagonal", pattern_from_edges(40, {}), natural(40));
  {
    util::Vector<int32_t> e;
    for (int32_t i = 0; i + 1 < 30; i++) {
      e.append(i);
      e.append(i + 1);
    }
    const Csr path = pattern_from_edges(30, e);
    check_all("path", path, natural(30));
    check_all("path-amd", path, amd_perm(path));
    /* A path in natural order: every column but the last two has one entry
     * below the diagonal, so only those two share a fundamental supernode;
     * relaxation merges the rest. */
    test_assert(analyze(path, natural(30), false).nsuper == 29);
    test_assert(analyze(path, natural(30)).nsuper < 30);
  }
  {
    util::Vector<int32_t> e;
    for (int32_t i = 0; i < 12; i++) {
      for (int32_t j = i + 1; j < 12; j++) {
        e.append(i);
        e.append(j);
      }
    }
    const Csr dense = pattern_from_edges(12, e);
    check_all("dense", dense, natural(12));
    test_assert(analyze(dense, natural(12), false).nsuper == 1);
  }
  {
    /* Two components, an isolated row and a star. */
    util::Vector<int32_t> e = {0, 1, 1, 2, 2, 0, 4, 5, 5, 6};
    for (int32_t i = 8; i < 30; i++) {
      e.append(7);
      e.append(i);
    }
    const Csr g = pattern_from_edges(30, e);
    check_all("components", g, amd_perm(g));
    check_all("star-first", g, natural(30));
  }
  {
    /* Missing diagonal entries: the pattern needs none. */
    const Csr g = pattern_from_edges(6, {0, 1, 1, 2, 2, 3, 3, 4, 4, 5}, false);
    const SupernodalSymbolic s = analyze(g, natural(6));
    test::FailureLog log("no-diagonal");
    check_tree_and_schedule(s, log);
    check_maps(g, s, log);
    test_assert(log.finish());
    test_assert(s.nnz_l_structural == 5);
  }
}

void test_invalid()
{
  const Csr a = pattern_from_edges(5, {0, 1, 1, 2});
  SupernodalSymbolic s;
  solve::SupernodalAnalyzeOptions o;
  const int32_t short_perm[] = {0, 1, 2, 3};
  const int32_t repeat[] = {0, 1, 2, 3, 3};
  const int32_t range[] = {0, 1, 2, 3, 5};
  test_assert(solve::analyze_supernodal(a.view(), {short_perm, 4}, o, s) ==
              Status::InvalidInput);
  test_assert(solve::analyze_supernodal(a.view(), {repeat, 5}, o, s) ==
              Status::InvalidInput);
  test_assert(solve::analyze_supernodal(a.view(), {range, 5}, o, s) ==
                  Status::InvalidInput &&
              s.nsuper == 0);
  solve::CsrView v = a.view();
  v.vals = nullptr;
  o.drop_zeros = true;
  const util::Vector<int32_t> p = natural(5);
  test_assert(solve::analyze_supernodal(v, {p.data(), p.size()}, o, s) ==
              Status::InvalidInput);
  Csr bad = a;
  bad.cols[1] = 9;
  o.drop_zeros = false;
  test_assert(solve::analyze_supernodal(bad.view(), {p.data(), p.size()}, o, s) ==
              Status::InvalidInput);
}

void test_matrices()
{
  struct M {
    const char *name;
    Csr a;
  };
  util::Vector<M> ms;
  ms.append({"dominant-50", test::random_spd_dominant(50, 6, 1)});
  ms.append({"dominant-2000", test::random_spd_dominant(2000, 8, 2)});
  ms.append({"gram-400", test::random_spd_gram(400, 1e-3, 3)});
  ms.append({"lscm-40x40", test::lscm_system(test::make_grid(40, 40, 0.3, 0.5, 6)).a});
  ms.append({"laplacian-60x50",
             test::laplacian_system(test::make_grid(60, 50, 0.3, 0.4, 7)).a});
  for (const M &m : ms) {
    check_all(m.name, m.a, amd_perm(m.a));
  }
  check_all("lscm-natural", ms[3].a, natural(ms[3].a.n));
  /* Large enough to split into tasks. */
  const Csr big = test::lscm_system(test::make_grid(90, 90, 0.3, 0.5, 8)).a;
  const SupernodalSymbolic s = analyze(big, amd_perm(big));
  test_assert(s.ntasks > 1 && s.task_ptr[s.ntasks] < s.nsuper);
  check_all("lscm-90x90", big, amd_perm(big));
}

/* drop_zeros: the dropped positions are the zero off-diagonal values read;
 * the analysis is that of the matrix without them, and factors the full
 * matrix to the same L and D. */
void test_drop_zeros()
{
  Csr a = test::lscm_system(test::make_grid(24, 20, 0.3, 0.5, 11)).a;
  /* Zero the u–v couplings between different vertices, as ARAP's are. */
  util::Vector<int32_t> zeros;
  for (int32_t r = 0; r < a.n; r++) {
    for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
      const int32_t c = a.cols[p];
      if (r / 2 != c / 2 && (r & 1) != (c & 1)) {
        a.vals[p] = 0.0;
      }
      /* LSCM has exact zeros of its own too. */
      if (c > r && a.vals[p] == 0.0) {
        zeros.append(p);
      }
    }
  }
  util::Vector<int32_t> rp, cols;
  const solve::CsrView dv = solve::drop_zero_entries(a.view(), rp, cols);
  test_assert(solve::check_pattern(dv) == solve::PatternError::None);
  test_assert(dv.nnz() == a.row_ptr[a.n] - 2 * int32_t(zeros.size()));
  /* The dropped matrix, with its values. */
  Csr dropped;
  dropped.n = a.n;
  dropped.row_ptr = rp;
  dropped.cols = cols;
  for (int32_t r = 0; r < a.n; r++) {
    for (int32_t p = rp[r]; p < rp[r + 1]; p++) {
      dropped.vals.append(a.vals[a.find(r, cols[p])]);
    }
  }
  util::Vector<int32_t> perm;
  solve::amd_order(dv, perm);
  const SupernodalSymbolic s = analyze(a, perm, true, true);
  const SupernodalSymbolic ref = analyze(dropped, perm);
  test_assert(s.dropped.size() == zeros.size() &&
              memcmp(s.dropped.data(), zeros.data(), zeros.size() * sizeof(int32_t)) ==
                  0);
  test_assert(s.nsuper == ref.nsuper && s.sn_rows.size() == ref.sn_rows.size() &&
              s.nnz_l == ref.nnz_l &&
              memcmp(s.perm.data(), ref.perm.data(), s.perm.size() * 4) == 0);
  test_assert(s.nnz_l_structural < analyze(a, perm).nnz_l_structural);
  test::FailureLog log("drop-zeros");
  check_tree_and_schedule(s, log);
  check_structure(dropped, s, false, log);
  check_maps(a, s, log);
  check_numeric(a, s, log);
  test_assert(log.finish());

  /* Upper storage drops the same positions' entries. */
  const Csr up = test::upper_of(a);
  const SupernodalSymbolic su = analyze(up, perm, true, true);
  test_assert(su.dropped.size() == zeros.size() && su.nnz_l == s.nnz_l);
  /* The upper triangle's value decides for both entries: a zero there drops
   * both, a zero below the diagonal drops neither. */
  Csr skew = test::lscm_system(test::make_grid(6, 5, 0.3, 0.5, 12)).a;
  util::Vector<int32_t> nonzero_upper;
  for (int32_t r = 0; r < skew.n; r++) {
    for (int32_t p = skew.row_ptr[r]; p < skew.row_ptr[r + 1]; p++) {
      if (skew.cols[p] > r && skew.vals[p] != 0.0) {
        nonzero_upper.append(p);
      }
    }
  }
  test_assert(nonzero_upper.size() >= 2);
  /* Zero the first one's upper entry, and the second one's mirror. */
  skew.vals[nonzero_upper[0]] = 0.0;
  {
    const int32_t p = nonzero_upper[1];
    int32_t r = 0;
    while (skew.row_ptr[r + 1] <= p) {
      r++;
    }
    skew.vals[skew.find(skew.cols[p], r)] = 0.0;
  }
  util::Vector<int32_t> rp2, cols2;
  const solve::CsrView sv = solve::drop_zero_entries(skew.view(), rp2, cols2);
  test_assert(solve::check_pattern(sv) == solve::PatternError::None);
  int32_t upper_zeros = 0;
  for (int32_t r = 0; r < skew.n; r++) {
    for (int32_t p = skew.row_ptr[r]; p < skew.row_ptr[r + 1]; p++) {
      upper_zeros += skew.cols[p] > r && skew.vals[p] == 0.0;
    }
  }
  test_assert(sv.nnz() == skew.row_ptr[skew.n] - 2 * upper_zeros);
}

void test_golden()
{
  const hash::Hash128 expected = {0xdc61eb0c5e419686ull, 0xbf759726a7e5e917ull};
  hash::Hasher128 h(hash::DomainTag::Test);
  const Csr lscm = test::lscm_system(test::make_grid(70, 64, 0.3, 0.5, 21)).a;
  const Csr lap = test::laplacian_system(test::make_grid(50, 41, 0.3, 0.4, 22)).a;
  const Csr dom = test::random_spd_dominant(1500, 8, 23);
  for (const Csr *a : {&lscm, &lap, &dom}) {
    const SupernodalSymbolic s = analyze(*a, amd_perm(*a));
    h.i32(s.nsuper);
    h.i32(s.ntasks);
    h.i64(s.arena_size);
    h.i64(s.nnz_l);
    for (int32_t v : s.perm) {
      h.i32(v);
    }
    for (int32_t v : s.sn_first) {
      h.i32(v);
    }
    for (int32_t v : s.sn_rows) {
      h.i32(v);
    }
    for (int32_t v : s.ea_map) {
      h.i32(v);
    }
    for (int32_t v : s.asm_src) {
      h.i32(v);
    }
    for (int64_t v : s.asm_dst) {
      h.i64(v);
    }
    for (int32_t v : s.sched) {
      h.i32(v);
    }
    for (int32_t v : s.task_ptr) {
      h.i32(v);
    }
    for (int64_t v : s.u_work) {
      h.i64(v);
    }
    for (int64_t v : s.u_offset) {
      h.i64(v);
    }
    for (uint8_t v : s.in_scratch) {
      h.u8(v);
    }
  }
  const hash::Hash128 value = h.finish();
  if (getenv("LITESTL_PRINT_GOLDENS")) {
    printf("supernodal symbolic digest = {0x%016" PRIx64 "ull, 0x%016" PRIx64 "ull}\n",
           value.lo,
           value.hi);
  }
  if (value != expected) {
    fprintf(stderr, "supernodal symbolic digest changed: %s\n", value.hex().c_str());
  }
  test_assert(value == expected);
}

} // namespace

int main()
{
  printf("edge cases\n");
  test_edge_cases();
  test_invalid();
  printf("matrices\n");
  test_matrices();
  printf("drop_zeros\n");
  test_drop_zeros();
  printf("golden\n");
  test_golden();
  return test_end();
}
