/* solve::SupernodalLdlt beyond the suite it shares with Ldlt
 * (test_solve_ldlt): L and D against Ldlt's on the same permutation, with
 * relaxation's padding exactly zero; the first bad pivot across subtrees;
 * drop_zeros; and the golden (factor, solutions and condition estimate as
 * separate digests). */

#include "../solve/ldlt.h"
#include "../solve/linear_solver.h"
#include "../solve/supernodal.h"
#include "../platform/cpu.h"
#include "../util/hash128.h"
#include "../util/task.h"

#include "solve_test_matrices.h"
#include "test_harness.h"

#include <cfenv>
#include <cinttypes>
#include <cmath>
#include <cstring>

test_init;

using namespace litestl;
using solve::Status;
using solve::SupernodalLdlt;
using solve::SupernodalSymbolic;
using test::Csr;

namespace {

solve::SupernodalOptions amd_options()
{
  solve::SupernodalOptions o;
  o.ordering = solve::Ordering::Amd;
  return o;
}

util::Vector<double> random_vector(int32_t n, uint64_t seed)
{
  test::SplitMix64 rng(seed);
  util::Vector<double> v;
  v.resize(size_t(n));
  for (int32_t i = 0; i < n; i++) {
    v[i] = 2.0 * rng.unit() - 1.0;
  }
  return v;
}

/* A dense SPD matrix: one front, full panels and an edge panel. */
Csr dense_spd(int32_t n, uint64_t seed)
{
  test::SplitMix64 rng(seed);
  util::Vector<test::Triplet> t;
  util::Vector<double> m;
  m.resize(size_t(n) * size_t(n));
  for (int32_t i = 0; i < n; i++) {
    for (int32_t j = 0; j <= i; j++) {
      const double v = i == j ? double(n) + rng.unit() : rng.unit() - 0.5;
      m[size_t(i) * n + j] = m[size_t(j) * n + i] = v;
    }
  }
  for (int32_t i = 0; i < n; i++) {
    for (int32_t j = 0; j < n; j++) {
      t.append({i, j, m[size_t(i) * n + j]});
    }
  }
  return test::csr_from_triplets(n, t);
}

/* L and D against Ldlt's on the same permutation: every true entry within
 * tolerance, every padded entry exactly zero. */
void check_against_ldlt(const char *name, const Csr &a, test::FailureLog &log)
{
  log.count_case();
  SupernodalLdlt f;
  test_assert(f.compute(a.view()) == Status::Ok);
  const SupernodalSymbolic &s = f.symbolic();
  solve::Ldlt l;
  test_assert(l.analyze(a.view(), f.permutation()) == Status::Ok);
  test_assert(l.factorize(a.view()) == Status::Ok);
  test_assert(f.nnz_l_structural() == l.nnz_l());
  const auto lp = l.l_col_ptr();
  const auto li = l.l_rows();
  const auto lv = l.l_values();
  int64_t bad = 0, padded = 0;
  for (int32_t k = 0; k < s.n; k++) {
    const double dl = l.d()[k], ds = f.d()[k];
    bad += !(std::fabs(dl - ds) <= 0x1p-30 * std::fabs(dl));
  }
  for (int32_t sn = 0; sn < s.nsuper; sn++) {
    const int32_t f0 = s.sn_first[sn], w = s.width(sn);
    const int64_t m = int64_t(w) + s.rows_below(sn);
    const double *bl = f.l_values().data() + s.l_offset[sn];
    const int32_t *rows = s.sn_rows.data() + s.sn_row_ptr[sn];
    for (int32_t j = 0; j < w; j++) {
      const int32_t k = f0 + j;
      int64_t p = lp[k];
      for (int64_t i = j + 1; i < m; i++) {
        const int32_t row = i < w ? f0 + int32_t(i) : rows[i - w];
        const double v = bl[i + int64_t(j) * m];
        if (p < lp[k + 1] && li[p] == row) {
          bad += !(std::fabs(v - lv[p]) <= 0x1p-30 * (std::fabs(lv[p]) + 1.0));
          p++;
        }
        else {
          padded++;
          bad += v != 0.0;
        }
      }
      bad += p != lp[k + 1];
    }
  }
  printf("  %-14s n %6d  supernodes %5d  stored %8" PRId64 "  padded %7" PRId64 "\n",
         name,
         a.n,
         s.nsuper,
         f.nnz_l(),
         padded);
  log.check(bad == 0, [&] { fprintf(stderr, "%s: %" PRId64 " mismatches", name, bad); });
}

void test_factor_vs_ldlt()
{
  test::FailureLog log("L and D against Ldlt, padding zero");
  check_against_ldlt("dominant-2000", test::random_spd_dominant(2000, 8, 2), log);
  check_against_ldlt("lscm-40x40", test::lscm_system(test::make_grid(40, 40, 0.3, 0.5, 6)).a, log);
  check_against_ldlt(
      "laplacian-60x50", test::laplacian_system(test::make_grid(60, 50, 0.3, 0.4, 7)).a, log);
  check_against_ldlt("tutte-sphere", test::tuttesym_system(test::make_sphere(30, 64.0)).a, log);
  check_against_ldlt("dense-300", dense_spd(300, 3), log);
  check_against_ldlt("dense-64", dense_spd(64, 4), log);
  check_against_ldlt("dense-65", dense_spd(65, 5), log);
  log.finish();
}

/* Several bad pivots in different subtrees: the one with the smallest
 * elimination index is reported, as Ldlt reports it on the same
 * permutation. */
/* Every override at its smallest: as many tasks as the schedule makes, and
 * every trailing update in 4-column chunks. */
solve::SupernodalOptions parallel_options(int32_t threads)
{
  solve::SupernodalOptions o = amd_options();
  o.max_threads = threads;
  o.task_min_work = 0;
  o.chunk_min_work = 0;
  o.chunk_columns = 4;
  return o;
}

void test_first_bad_pivot()
{
  test::FailureLog log("first bad pivot");
  for (uint64_t seed = 0; seed < 40; seed++) {
    Csr a = test::lscm_system(test::make_grid(20, 18, 0.3, 0.5, 80 + seed)).a;
    test::SplitMix64 rng(seed);
    const int32_t nbad = 1 + int32_t(rng.below(4));
    for (int32_t b = 0; b < nbad; b++) {
      const int32_t r = int32_t(rng.below(uint64_t(a.n)));
      a.vals[a.find(r, r)] = seed % 2 ? -1e3 : 0.0;
    }
    SupernodalLdlt f;
    const Status st = f.compute(a.view());
    /* In parallel, every task stops at its own first bad pivot. */
    SupernodalLdlt fp(parallel_options(3));
    const Status sp = fp.compute(a.view());
    log.check(sp == st && fp.info().pivot == f.info().pivot &&
                  fp.info().pivot_row == f.info().pivot_row &&
                  memcmp(&fp.info().pivot_value, &f.info().pivot_value, sizeof(double)) == 0 &&
                  fp.symbolic().ntasks > 1,
              [&] { fprintf(stderr, "seed %d: parallel %s at %d", int(seed), solve::status_name(sp), fp.info().pivot); });
    solve::Ldlt l;
    test_assert(l.analyze(a.view(), f.permutation()) == Status::Ok);
    const Status sl = l.factorize(a.view());
    log.count_case();
    log.check(st != Status::Ok && st == sl && f.info().pivot == l.info().pivot &&
                  f.info().pivot_row == l.info().pivot_row &&
                  f.permutation()[f.info().pivot] == f.info().pivot_row,
              [&] {
                fprintf(stderr,
                        "seed %d: %s at %d, Ldlt %s at %d",
                        int(seed),
                        solve::status_name(st),
                        f.info().pivot,
                        solve::status_name(sl),
                        l.info().pivot);
              });
  }
  log.finish();
}

/* ARAP-like: LSCM's pattern with every u–v coupling an explicit zero. */
Csr zero_couplings(const Csr &lscm)
{
  Csr a = lscm;
  for (int32_t r = 0; r < a.n; r++) {
    for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
      if ((a.cols[p] & 1) != (r & 1)) {
        a.vals[p] = 0.0;
      }
    }
  }
  return a;
}

void test_drop_zeros()
{
  const Csr a = zero_couplings(test::lscm_system(test::make_grid(30, 28, 0.3, 0.5, 90)).a);
  solve::SupernodalOptions drop = amd_options();
  drop.drop_zeros = true;
  SupernodalLdlt dropped(drop), kept(amd_options());
  test_assert(dropped.compute(a.view()) == Status::Ok);
  test_assert(kept.compute(a.view()) == Status::Ok);
  test_assert(dropped.symbolic().dropped.size() > 0);
  test_assert(dropped.nnz_l() < kept.nnz_l());
  printf("  drop_zeros: stored L %" PRId64 " against %" PRId64 "\n", dropped.nnz_l(), kept.nnz_l());

  /* The same solution, to rounding. */
  const util::Vector<double> b = random_vector(a.n, 91);
  util::Vector<double> x1, x2;
  x1.resize(b.size());
  x2.resize(b.size());
  test_assert(dropped.solve({b.data(), b.size()}, {x1.data(), x1.size()}) == Status::Ok);
  test_assert(kept.solve({b.data(), b.size()}, {x2.data(), x2.size()}) == Status::Ok);
  double diff = 0.0, xn = 0.0;
  for (int32_t i = 0; i < a.n; i++) {
    diff = std::fmax(diff, std::fabs(x1[i] - x2[i]));
    xn = std::fmax(xn, std::fabs(x2[i]));
  }
  test_assert(diff <= 0x1p-30 * xn);

  /* The analysis equals the dropped matrix's, with the ordering given. */
  util::Vector<int32_t> drow, dcol, perm;
  const solve::CsrView pat = solve::drop_zero_entries(a.view(), drow, dcol);
  test_assert(solve::amd_order(pat, perm) == solve::PatternError::None);
  SupernodalLdlt given(drop);
  test_assert(given.analyze(a.view(), {perm.data(), perm.size()}) == Status::Ok);
  test_assert(given.factorize(a.view()) == Status::Ok);
  test_assert(memcmp(given.permutation().data(),
                     dropped.permutation().data(),
                     sizeof(int32_t) * size_t(a.n)) == 0);
  test_assert(memcmp(given.d().data(), dropped.d().data(), sizeof(double) * size_t(a.n)) == 0);

  /* A dropped position that is no longer zero. */
  Csr changed = a;
  changed.vals[dropped.symbolic().dropped[3]] = 1e-3;
  test_assert(dropped.factorize(changed.view()) == Status::InvalidInput);
  test_assert(dropped.info().pattern_error == solve::PatternError::DroppedNonzero);
  /* −0 is still zero. */
  changed.vals[dropped.symbolic().dropped[3]] = -0.0;
  test_assert(dropped.factorize(changed.view()) == Status::Ok);
  /* drop_zeros needs the values. */
  solve::CsrView novals = a.view();
  novals.vals = nullptr;
  test_assert(dropped.analyze(novals) == Status::InvalidInput);
}

/* SupernodalSolver is SupernodalLdlt behind LinearSolver. */
void test_linear_solver()
{
  const Csr a = test::lscm_system(test::make_grid(25, 20, 0.3, 0.5, 95)).a;
  solve::SupernodalSolver lin;
  solve::LinearSolver &ls = lin;
  test_assert(strcmp(ls.name(), "supernodal") == 0);
  test_assert(ls.analyze(a.view()) == Status::Ok);
  test_assert(ls.factorize(a.view(), 0x1p-40) == Status::Ok);
  SupernodalLdlt f;
  test_assert(f.compute(a.view(), 0x1p-40) == Status::Ok);
  const util::Vector<double> b = random_vector(a.n, 96);
  util::Vector<double> x1, x2;
  x1.resize(b.size());
  x2.resize(b.size());
  test_assert(ls.solve({b.data(), b.size()}, {x1.data(), x1.size()}) == Status::Ok);
  test_assert(f.solve({b.data(), b.size()}, {x2.data(), x2.size()}) == Status::Ok);
  test_assert(memcmp(x1.data(), x2.data(), sizeof(double) * x1.size()) == 0);
}

void hash_doubles(hash::Hasher128 &h, util::span<const double> v)
{
  for (double x : v) {
    h.f64_bits(x);
  }
}

struct Digests {
  hash::Hash128 h[3];
  int32_t max_front = 0, max_tasks = 0;
};

/* The factor, the solutions (one and three right-hand sides) and the
 * condition estimate, as separate digests, on AMD orderings. */
Digests golden_digests(util::span<const Csr> cases,
                       const util::Vector<double> *rhs,
                       const solve::SupernodalOptions &opt)
{
  hash::Hasher128 hf(hash::DomainTag::Test), hs(hash::DomainTag::Test),
      he(hash::DomainTag::Test);
  Digests out;
  for (size_t k = 0; k < cases.size(); k++) {
    const Csr &a = cases[k];
    SupernodalLdlt f(opt);
    test_assert(f.compute(a.view(), 0x1p-50) == Status::Ok);
    const SupernodalSymbolic &s = f.symbolic();
    for (int32_t sn = 0; sn < s.nsuper; sn++) {
      out.max_front = std::max(out.max_front, s.width(sn) + s.rows_below(sn));
    }
    out.max_tasks = std::max(out.max_tasks, s.ntasks);
    hf.i32(a.n).i64(f.nnz_l());
    for (int32_t v : f.permutation()) {
      hf.i32(v);
    }
    hash_doubles(hf, f.d());
    hash_doubles(hf, f.l_values());

    const util::Vector<double> &b = rhs[k];
    util::Vector<double> x;
    x.resize(b.size());
    test_assert(f.solve({b.data(), size_t(a.n)}, {x.data(), size_t(a.n)}) == Status::Ok);
    hash_doubles(hs, {x.data(), size_t(a.n)});
    test_assert(f.solve({b.data(), b.size()}, {x.data(), x.size()}, 3) == Status::Ok);
    hash_doubles(hs, {x.data(), x.size()});
    he.f64_bits(f.inverse_norm1_estimate());
  }
  out.h[0] = hf.finish();
  out.h[1] = hs.finish();
  out.h[2] = he.finish();
  return out;
}

bool check_digests(const Digests &got, const char *config)
{
  const hash::Hash128 expected[3] = {
      {0x769be4139dd94afdull, 0x7c6bf9e58bfae967ull},
      {0x3039799704216d8full, 0x6eddac3befc26d7aull},
      {0x2dabad0241af1cf4ull, 0x15147a9d39ccf547ull},
  };
  const char *names[3] = {"factor", "solve", "estimate"};
  bool ok = true;
  for (int i = 0; i < 3; i++) {
    if (getenv("LITESTL_PRINT_GOLDENS")) {
      printf("supernodal %s digest (%s) = {0x%016" PRIx64 "ull, 0x%016" PRIx64 "ull}\n",
             names[i],
             config,
             got.h[i].lo,
             got.h[i].hi);
      fflush(stdout);
    }
    if (got.h[i] != expected[i]) {
      fprintf(stderr,
              "supernodal %s digest changed (%s): %s\n",
              names[i],
              config,
              got.h[i].hex().c_str());
      ok = false;
    }
  }
  return ok;
}

/* The golden, serially and in parallel: the grid has fronts of 256 rows and
 * more, full panels and edge tiles. The digests are the same at 1, 2 and 8
 * threads with every override at its smallest, with one task and chunked
 * fronts, from inside a pool task, and when the caller changes the
 * floating-point environment. */
void test_golden()
{
  const Csr cases[] = {test::lscm_system(test::make_grid(90, 90, 0.3, 0.5, 8)).a,
                       test::sdhess_system(test::make_sphere(24, 64.0)).a,
                       test::tuttesym_system(test::make_grid(40, 40, 0.3, 0.5, 9)).a,
                       dense_spd(150, 10),
                       test::random_spd_dominant(3000, 8, 11)};
  constexpr size_t ncases = sizeof(cases) / sizeof(cases[0]);
  const util::span<const Csr> cs(cases, ncases);
  util::Vector<double> rhs[ncases];
  for (size_t k = 0; k < ncases; k++) {
    rhs[k] = random_vector(cases[k].n * 3, uint64_t(cases[k].n));
  }

  const Digests serial = golden_digests(cs, rhs, amd_options());
  test_assert(serial.max_front >= 256);
  test_assert(check_digests(serial, "default"));

  /* Every kernel this build and CPU have, serially and split into small
   * chunks (the below-panel kernels' short row blocks). */
  using solve::SupernodalKernel;
  test_assert(SupernodalLdlt::kernel_for(SupernodalKernel::Auto) ==
              SupernodalLdlt::kernel_for(SupernodalKernel::Avx2));
  const char *const kernel_names[] = {"auto", "portable", "sse2", "avx2"};
  for (const SupernodalKernel k :
       {SupernodalKernel::Portable, SupernodalKernel::Sse2, SupernodalKernel::Avx2})
  {
    if (SupernodalLdlt::kernel_for(k) != k) {
      printf("  kernel %s: not in this build or CPU\n", kernel_names[int(k)]);
      continue;
    }
    printf("  kernel %s\n", kernel_names[int(k)]);
    for (const int32_t threads : {1, 2}) {
      solve::SupernodalOptions o = threads > 1 ? parallel_options(threads) : amd_options();
      o.max_threads = threads;
      o.kernel = k;
      const Digests d = golden_digests(cs, rhs, o);
      char name[48];
      snprintf(name, sizeof(name), "kernel %s, %d threads", kernel_names[int(k)], int(threads));
      test_assert(check_digests(d, name));
    }
  }

  for (const int32_t threads : {1, 2, 8}) {
    const Digests d = golden_digests(cs, rhs, parallel_options(threads));
    test_assert(d.max_tasks > 8);
    char name[32];
    snprintf(name, sizeof(name), "%d threads", int(threads));
    test_assert(check_digests(d, name));
  }
  {
    solve::SupernodalOptions o = parallel_options(3);
    o.task_min_work = int64_t(1) << 40;
    const Digests d = golden_digests(cs, rhs, o);
    test_assert(d.max_tasks == 1);
    test_assert(check_digests(d, "one task, chunked"));
  }

  /* From inside a pool task, everything runs serially. */
  Digests in_task[2];
  task::parallel_for_dynamic(2, 2, [&](int, int i) {
    in_task[i] = golden_digests(cs, rhs, parallel_options(4));
  });
  test_assert(check_digests(in_task[0], "in a pool task") &&
              check_digests(in_task[1], "in a pool task"));

  /* The caller's rounding mode, and on x86 flush-to-zero and
   * denormals-are-zero, don't reach the factorization. */
  {
    const int round = std::fegetround();
    std::fesetround(FE_UPWARD);
#if defined(LITESTL_FPENV_MXCSR)
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040u);
#endif
    const Digests d = golden_digests(cs, rhs, parallel_options(2));
#if defined(LITESTL_FPENV_MXCSR)
    _mm_setcsr(csr);
#endif
    std::fesetround(round);
    test_assert(check_digests(d, "caller's FP environment changed"));
  }
}

/* Subnormal values: the caller's FTZ and DAZ would flush them. */
void test_subnormal()
{
  Csr a = dense_spd(40, 12);
  int32_t subnormal = 0;
  for (double &v : a.vals) {
    v = std::ldexp(v, -1030);
    subnormal += v != 0.0 && std::fabs(v) < 0x1p-1022;
  }
  test_assert(subnormal > 0);
  SupernodalLdlt f(parallel_options(2));
  test_assert(f.compute(a.view()) == Status::Ok);
  util::Vector<double> d0, l0;
  for (double v : f.d()) {
    d0.append(v);
  }
  for (double v : f.l_values()) {
    l0.append(v);
  }
#if defined(LITESTL_FPENV_MXCSR)
  const unsigned csr = _mm_getcsr();
  _mm_setcsr(csr | 0x8040u);
  const Status st = f.factorize(a.view());
  _mm_setcsr(csr);
  test_assert(st == Status::Ok);
  test_assert(memcmp(f.d().data(), d0.data(), sizeof(double) * d0.size()) == 0);
  test_assert(memcmp(f.l_values().data(), l0.data(), sizeof(double) * l0.size()) == 0);
#endif
}

} // namespace

int main()
{
  printf("factor against Ldlt\n");
  test_factor_vs_ldlt();
  test_first_bad_pivot();
  printf("drop_zeros\n");
  test_drop_zeros();
  test_linear_solver();
  printf("golden\n");
  test_golden();
  printf("subnormal\n");
  test_subnormal();
  return test_end();
}
