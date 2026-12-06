/* solve::nd_order: permutations, separators that separate, edge cases, the
 * orderings in Ldlt, and a golden of the permutations. Quality against METIS
 * is measured offline (documentation/supernodal.md). */

#include "../solve/ldlt.h"
#include "../solve/nd.h"
#include "../util/hash128.h"
#include "../util/task.h"

#include "solve_test_matrices.h"
#include "test_harness.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>

test_init;

using namespace litestl;
using solve::Status;
using test::Csr;

namespace {

bool is_permutation(const util::Vector<int32_t> &p, int32_t n)
{
  if (int32_t(p.size()) != n) {
    return false;
  }
  util::Vector<uint8_t> seen;
  seen.resize(size_t(n));
  for (int32_t i = 0; i < n; i++) {
    seen[i] = 0;
  }
  for (int32_t i : p) {
    if (i < 0 || i >= n || seen[i]) {
      return false;
    }
    seen[i] = 1;
  }
  return true;
}

/* Small leaves and several trials: deeper dissections, and the trial
 * machinery the defaults skip. */
solve::NdOptions deep()
{
  solve::NdOptions o;
  o.leaf_size = 128;
  o.trials = 3;
  return o;
}

/* Orders a and checks the permutation and every bisection: the halves are
 * nonempty, and no entry of A joins a row of one half to a row of the other. */
util::Vector<int32_t> check_nd(const Csr &a,
                               const solve::NdOptions &opt = {},
                               solve::NdInfo *info_out = nullptr)
{
  util::Vector<int32_t> perm;
  util::Vector<solve::detail::NdBisectionTrace> trace;
  solve::NdInfo info;
  test_assert(solve::detail::nd_order_traced(a.view(), perm, opt, &info, &trace) ==
              solve::PatternError::None);
  test_assert(is_permutation(perm, a.n));
  test_assert(int32_t(trace.size()) == info.separators);
  util::Vector<int32_t> pos, side;
  pos.resize(size_t(a.n));
  side.resize(size_t(a.n));
  for (int32_t k = 0; k < a.n; k++) {
    pos[perm[k]] = k;
  }
  test::FailureLog log("separator");
  for (const auto &t : trace) {
    log.count_case();
    test_assert(t.a_begin < t.b_begin && t.b_begin < t.s_begin && t.s_begin <= t.s_end);
    for (int32_t k = t.a_begin; k < t.s_end; k++) {
      side[perm[k]] = k < t.b_begin ? 0 : (k < t.s_begin ? 1 : 2);
    }
    for (int32_t k = t.a_begin; k < t.s_begin; k++) {
      const int32_t i = perm[k];
      for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
        const int32_t j = a.cols[p];
        const int32_t pj = pos[j];
        const bool inside = pj >= t.a_begin && pj < t.s_end;
        /* An edge may leave the part only to a separator numbered later. */
        if (!inside) {
          log.check(pj >= t.s_end, [&] {
            fprintf(stderr, "edge %d-%d leaves its part to an earlier row", i, j);
          });
          continue;
        }
        log.check(side[i] == 2 || side[j] == 2 || side[i] == side[j],
                  [&] { fprintf(stderr, "edge %d-%d crosses a separator", i, j); });
      }
    }
  }
  log.finish();
  if (info_out) {
    *info_out = info;
  }
  return perm;
}

/* Σ c² over the columns of L, c the column's count below the diagonal. */
double work(const Csr &a, const util::Vector<int32_t> &perm)
{
  solve::Ldlt l;
  test_assert(l.analyze(a.view(), {perm.data(), perm.size()}) == Status::Ok);
  const util::span<const int64_t> cp = l.l_col_ptr();
  double w = 0.0;
  for (int32_t k = 0; k < a.n; k++) {
    const double c = double(cp[k + 1] - cp[k]);
    w += c * c;
  }
  return w;
}

Csr path(int32_t n)
{
  util::Vector<test::Triplet> t;
  for (int32_t i = 0; i < n; i++) {
    t.append({i, i, 2.0});
    if (i + 1 < n) {
      t.append({i, i + 1, -1.0});
      t.append({i + 1, i, -1.0});
    }
  }
  return test::csr_from_triplets(n, t);
}

/* Block-diagonal: a, then b. */
Csr disjoint(const Csr &a, const Csr &b)
{
  util::Vector<test::Triplet> t;
  for (const Csr *m : {&a, &b}) {
    const int32_t off = m == &a ? 0 : a.n;
    for (int32_t i = 0; i < m->n; i++) {
      for (int32_t p = m->row_ptr[i]; p < m->row_ptr[i + 1]; p++) {
        t.append({i + off, m->cols[p] + off, m->vals[p]});
      }
    }
  }
  return test::csr_from_triplets(a.n + b.n, t);
}

/* a with `extra` rows joined to every row (and each other). */
Csr with_dense_rows(const Csr &a, int32_t extra)
{
  util::Vector<test::Triplet> t;
  for (int32_t i = 0; i < a.n; i++) {
    for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
      t.append({i, a.cols[p], a.vals[p]});
    }
  }
  const int32_t n = a.n + extra;
  for (int32_t d = a.n; d < n; d++) {
    for (int32_t j = 0; j < n; j++) {
      t.append({d, j, d == j ? double(n) : 1.0});
      if (j < a.n) {
        t.append({j, d, 1.0});
      }
    }
  }
  return test::csr_from_triplets(n, t);
}

Csr star(int32_t n)
{
  util::Vector<test::Triplet> t;
  for (int32_t i = 0; i < n; i++) {
    t.append({i, i, i == 0 ? double(n) : 2.0});
    if (i > 0) {
      t.append({0, i, 1.0});
      t.append({i, 0, 1.0});
    }
  }
  return test::csr_from_triplets(n, t);
}

void test_edge_cases()
{
  /* n = 0 and 1. */
  {
    util::Vector<test::Triplet> t;
    const Csr empty = test::csr_from_triplets(0, t);
    util::Vector<int32_t> perm;
    test_assert(solve::nd_order(empty.view(), perm) == solve::PatternError::None &&
                perm.size() == 0);
    t.append({0, 0, 1.0});
    const Csr one = test::csr_from_triplets(1, t);
    test_assert(solve::nd_order(one.view(), perm) == solve::PatternError::None);
    test_assert(perm.size() == 1 && perm[0] == 0);
  }
  /* A path: each separator is one row. */
  {
    solve::NdInfo info;
    check_nd(path(5000), deep(), &info);
    test_assert(info.separators > 8 && info.separator_rows == info.separators);
  }
  /* Disconnected parts are ordered one after the other, without a separator
   * between them. */
  {
    const Csr a = test::laplacian_system(test::make_grid(30, 30, 0.3, 0.4, 1)).a;
    const Csr b = test::laplacian_system(test::make_grid(20, 40, 0.3, 0.4, 2)).a;
    const Csr ab = disjoint(a, b);
    const util::Vector<int32_t> perm = check_nd(ab);
    /* The part of a (the smaller rows) comes first, whole. */
    for (int32_t k = 0; k < a.n; k++) {
      test_assert(perm[k] < a.n);
    }
    check_nd(disjoint(path(300), path(300)));
  }
  /* Isolated rows. */
  {
    util::Vector<test::Triplet> t;
    for (int32_t i = 0; i < 1000; i++) {
      t.append({i, i, 1.0});
    }
    const util::Vector<int32_t> perm = check_nd(test::csr_from_triplets(1000, t));
    for (int32_t k = 0; k < 1000; k++) {
      test_assert(perm[k] == k);
    }
  }
  /* A star: its centre is dense and ordered last; with the dense-row rule
   * off, the centre is the separator. */
  {
    const Csr s = star(3000);
    util::Vector<int32_t> perm = check_nd(s);
    test_assert(perm[2999] == 0);
    solve::NdOptions keep;
    keep.dense_alpha = -1.0;
    solve::NdInfo info;
    perm = check_nd(s, keep, &info);
    test_assert(info.dense_rows == 0 && perm[2999] == 0);
  }
  /* Dense rows on a grid are ordered last, in index order. */
  {
    const Csr a = test::laplacian_system(test::make_grid(40, 40, 0.3, 0.4, 3)).a;
    const Csr d = with_dense_rows(a, 3);
    solve::NdInfo info;
    const util::Vector<int32_t> perm = check_nd(d, {}, &info);
    test_assert(info.dense_rows == 3);
    for (int32_t k = 0; k < 3; k++) {
      test_assert(perm[a.n + k] == a.n + k);
    }
  }
  /* 2 × 2 blocks: LSCM's u and v merge into one vertex each. */
  {
    const Csr a = test::lscm_system(test::make_grid(30, 25, 0.3, 0.5, 4)).a;
    solve::NdInfo info;
    check_nd(a, {}, &info);
    test_assert(info.compressed_n * 2 == a.n);
  }
  /* A clique is a single leaf. */
  {
    util::Vector<test::Triplet> t;
    for (int32_t i = 0; i < 300; i++) {
      for (int32_t j = 0; j < 300; j++) {
        t.append({i, j, i == j ? 300.0 : 1.0});
      }
    }
    solve::NdOptions keep;
    keep.dense_alpha = -1.0;
    solve::NdInfo info;
    check_nd(test::csr_from_triplets(300, t), keep, &info);
    test_assert(info.compressed_n == 1 && info.separators == 0);
  }
  /* A bad pattern is reported, perm left empty. */
  {
    Csr bad = path(10);
    std::swap(bad.cols[bad.row_ptr[3]], bad.cols[bad.row_ptr[3] + 1]);
    util::Vector<int32_t> perm;
    perm.append(1);
    test_assert(solve::nd_order(bad.view(), perm) ==
                solve::PatternError::UnsortedOrDuplicate);
    test_assert(perm.size() == 0);
  }
}

void test_meshes()
{
  const test::Mesh grid = test::make_grid(60, 50, 0.3, 0.5, 5);
  const test::Mesh sphere = test::make_sphere(30, 64.0);
  for (const test::Mesh *g : {&grid, &sphere}) {
    const Csr lscm = test::lscm_system(*g).a;
    const Csr arap = test::arap_system(*g).a;
    const Csr sd = test::sdhess_system(*g).a;
    const Csr tutte = test::tuttesym_system(*g).a;
    for (const Csr *a : {&lscm, &arap, &sd, &tutte}) {
      solve::NdInfo info;
      const util::Vector<int32_t> perm = check_nd(*a, deep(), &info);
      test_assert(info.separators > 4 && info.depth >= 3);
      check_nd(*a);
      /* Upper storage gives the same ordering. */
      const Csr up = test::upper_of(*a);
      util::Vector<int32_t> p2;
      test_assert(solve::nd_order(up.view(), p2, deep()) == solve::PatternError::None);
      test_assert(p2.size() == perm.size() &&
                  memcmp(p2.data(), perm.data(), perm.size() * 4) == 0);
      /* At these sizes AMD does better (up to 1.6× less work here); ND's
       * gain shows from about 10⁵ rows (documentation/supernodal.md). This
       * only catches a broken dissection. */
      util::Vector<int32_t> amd;
      solve::amd_order(a->view(), amd);
      test_assert(work(*a, perm) < 2.0 * work(*a, amd));
    }
  }
}

void test_sphere_sizes()
{
  /* make_sphere's counts (documentation/plans): 2 + (b − 1)(2b + 1) vertices,
   * 4b(b − 1) triangles, a boundary of 2(b − 1) + 2. */
  for (int32_t b : {2, 3, 10, 158}) {
    const test::Mesh g = test::make_sphere(b, 64.0);
    test_assert(g.verts() == 2 + (b - 1) * (2 * b + 1));
    test_assert(g.ntris() == 4 * b * (b - 1));
    test_assert(int32_t(test::boundary_vertices(g).size()) == 2 * (b - 1) + 2);
  }
  const test::Mesh g = test::make_sphere(158, 64.0);
  test_assert(test::lscm_system(g).a.n == 99538);
  test_assert(test::arap_system(g).a.n == 99540);
  test_assert(test::sdhess_system(g).a.n == 99539);
  test_assert(test::tuttesym_system(g).a.n == 49455);
  test_assert(test::lscm_system(test::make_grid(224, 224, 0.3, 0.5, 6)).a.n == 101246);
  test_assert(test::tuttesym_system(test::make_grid(224, 224, 0.3, 0.5, 6)).a.n ==
              223 * 223);
}

double backward_error(const Csr &a, const double *x, const double *b)
{
  util::Vector<double> r;
  r.resize(size_t(a.n));
  solve::multiply(a.view(), x, r.data());
  double rn = 0, xn = 0, bn = 0;
  for (int32_t i = 0; i < a.n; i++) {
    rn = std::fmax(rn, std::fabs(r[i] - b[i]));
    xn = std::fmax(xn, std::fabs(x[i]));
    bn = std::fmax(bn, std::fabs(b[i]));
  }
  return rn / (solve::norm_inf(a.view()) * xn + bn);
}

void test_ldlt_orderings()
{
  const test::Mesh g = test::make_sphere(24, 64.0);
  const test::System sys = test::lscm_system(g);
  const Csr &a = sys.a;
  util::Vector<int32_t> nd;
  solve::nd_order(a.view(), nd);
  util::Vector<double> x;
  x.resize(sys.b.size());

  solve::LdltOptions o;
  o.ordering = solve::Ordering::NestedDissection;
  solve::Ldlt ldlt(o);
  test_assert(ldlt.compute(a.view()) == Status::Ok);
  test_assert(memcmp(ldlt.permutation().data(), nd.data(), nd.size() * 4) == 0);
  test_assert(ldlt.info().nd.compressed_n * 2 == a.n);
  /* The poles, LSCM's pins, both sit at x = y = 0, so sys.b is zero. */
  test::SplitMix64 rng(9);
  util::Vector<double> b;
  for (int32_t i = 0; i < a.n; i++) {
    b.append(2.0 * rng.unit() - 1.0);
  }
  test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}) == Status::Ok);
  test_assert(backward_error(a, x.data(), b.data()) <= 0x1p-40);
  /* factorize keeps the ordering's info. */
  test_assert(ldlt.factorize(a.view()) == Status::Ok &&
              ldlt.info().nd.compressed_n * 2 == a.n);

  /* Auto: AMD below the threshold, ND from it. */
  util::Vector<int32_t> amd;
  solve::amd_order(a.view(), amd);
  /* The threshold counts the upper triangle, so both storages agree. */
  const Csr up = test::upper_of(a);
  const int64_t upper = up.view().nnz();
  o.ordering = solve::Ordering::Auto;
  o.auto_nd_min_nnz = upper + 1;
  solve::Ldlt below(o);
  test_assert(below.analyze(a.view()) == Status::Ok);
  test_assert(memcmp(below.permutation().data(), amd.data(), amd.size() * 4) == 0);
  o.auto_nd_min_nnz = upper;
  solve::Ldlt above(o);
  test_assert(above.analyze(a.view()) == Status::Ok);
  test_assert(memcmp(above.permutation().data(), nd.data(), nd.size() * 4) == 0);
  test_assert(above.analyze(up.view()) == Status::Ok);
  test_assert(memcmp(above.permutation().data(), nd.data(), nd.size() * 4) == 0);
}

/* Parts are dissected in parallel: the permutation, the info and the trace
 * are the serial ones at any thread count, and from inside a pool task. */
void test_threads()
{
  const test::Mesh grid = test::make_grid(70, 64, 0.3, 0.5, 11);
  const test::Mesh sphere = test::make_sphere(30, 64.0);
  const Csr cases[] = {test::lscm_system(grid).a,
                       test::sdhess_system(sphere).a,
                       test::random_spd_dominant(3000, 8, 12)};
  test::FailureLog log("threads");
  for (const Csr &a : cases) {
    for (int32_t deep_opt = 0; deep_opt < 2; deep_opt++) {
      solve::NdOptions opt = deep_opt ? deep() : solve::NdOptions{};
      opt.parallel_min = 0;
      opt.max_threads = 1;
      util::Vector<int32_t> p1, pt;
      util::Vector<solve::detail::NdBisectionTrace> t1, tt;
      solve::NdInfo i1, it;
      test_assert(solve::detail::nd_order_traced(a.view(), p1, opt, &i1, &t1) ==
                  solve::PatternError::None);
      for (const int32_t threads : {2, 3, 8}) {
        opt.max_threads = threads;
        test_assert(solve::detail::nd_order_traced(a.view(), pt, opt, &it, &tt) ==
                    solve::PatternError::None);
        log.count_case();
        log.check(pt.size() == p1.size() &&
                      memcmp(pt.data(), p1.data(), sizeof(int32_t) * p1.size()) == 0 &&
                      tt.size() == t1.size() &&
                      memcmp(tt.data(), t1.data(), sizeof(t1[0]) * t1.size()) == 0 &&
                      memcmp(&it, &i1, sizeof(it)) == 0,
                  [&] { fprintf(stderr, "n %d, %d threads", a.n, threads); });
      }
    }
  }
  log.finish();

  /* From inside a pool task, nd_order runs serially. */
  const Csr &a = cases[0];
  solve::NdOptions opt;
  opt.parallel_min = 0;
  util::Vector<int32_t> expect;
  test_assert(solve::nd_order(a.view(), expect, opt) == solve::PatternError::None);
  util::Vector<int32_t> got[2];
  bool in_worker[2] = {false, false};
  task::parallel_for_dynamic(2, 2, [&](int, int i) {
    in_worker[i] = task::in_pool_worker();
    test_assert(solve::nd_order(a.view(), got[i], opt) == solve::PatternError::None);
  });
  test_assert(in_worker[0] || in_worker[1] || task::pool_worker_count() < 2);
  for (int i = 0; i < 2; i++) {
    test_assert(got[i].size() == expect.size() &&
                memcmp(got[i].data(), expect.data(), sizeof(int32_t) * expect.size()) == 0);
  }
}

void test_golden_at(int32_t threads);

/* The golden, also at 1, 2 and 8 threads with every graph dissected in
 * parallel. */
void test_golden()
{
  for (const int32_t threads : {0, 1, 2, 8}) {
    test_golden_at(threads);
  }
}

void test_golden_at(int32_t threads)
{
  const hash::Hash128 expected = {0x79c7ddaa57553cf7ull, 0x548621a5a5cd7f63ull};
  hash::Hasher128 h(hash::DomainTag::Test);
  const test::Mesh grid = test::make_grid(70, 64, 0.3, 0.5, 7);
  const test::Mesh sphere = test::make_sphere(40, 64.0);
  const Csr cases[] = {test::lscm_system(grid).a,
                       test::tuttesym_system(grid).a,
                       test::sdhess_system(sphere).a,
                       test::arap_system(sphere).a,
                       test::random_spd_dominant(4000, 8, 8)};
  for (int32_t k = 0; k < 2 * int32_t(sizeof(cases) / sizeof(cases[0])); k++) {
    const Csr &a = cases[k / 2];
    util::Vector<int32_t> perm;
    solve::NdInfo info;
    solve::NdOptions opt = k % 2 ? deep() : solve::NdOptions{};
    if (threads > 0) {
      opt.max_threads = threads;
      opt.parallel_min = 0;
    }
    test_assert(solve::nd_order(a.view(), perm, opt, &info) == solve::PatternError::None);
    for (int32_t i : perm) {
      h.i32(i);
    }
    h.i32(info.compressed_n)
        .i32(info.separators)
        .i32(info.separator_rows)
        .i32(info.leaves)
        .i32(info.depth);
  }
  const hash::Hash128 value = h.finish();
  if (getenv("LITESTL_PRINT_GOLDENS")) {
    printf(
        "nd digest = {0x%016" PRIx64 "ull, 0x%016" PRIx64 "ull}\n", value.lo, value.hi);
    fflush(stdout);
  }
  if (value != expected) {
    fprintf(stderr, "nd digest changed (threads %d): %s\n", threads, value.hex().c_str());
  }
  test_assert(value == expected);
}

} // namespace

int main()
{
  printf("edge cases\n");
  test_edge_cases();
  printf("meshes\n");
  test_meshes();
  test_sphere_sizes();
  printf("Ldlt orderings\n");
  test_ldlt_orderings();
  printf("threads\n");
  test_threads();
  printf("golden\n");
  test_golden();
  return test_end();
}
