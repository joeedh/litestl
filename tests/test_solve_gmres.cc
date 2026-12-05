/* solve::gmres: a known solution, restarts, preconditioning, the
 * componentwise backward-error stop on a badly row-scaled system, b = 0,
 * preconditioner failures, refused and non-finite input, and a determinism
 * golden. */

#include "../math/detmath.h"
#include "../solve/gmres.h"
#include "../util/hash128.h"

#include "solve_test_matrices.h"
#include "test_harness.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

test_init;

using namespace litestl;
using solve::GmresResult;
using solve::GmresStatus;
using solve::Status;

namespace {

/* A nonsymmetric matrix; rows are built in any column order. */
struct Gen {
  int32_t n = 0;
  util::Vector<int32_t> row_ptr, cols;
  util::Vector<double> vals;

  solve::GeneralCsrView view() const
  {
    return {n, row_ptr.data(), cols.data(), vals.data()};
  }
};

util::Vector<double> random_vector(int32_t n, uint64_t seed)
{
  test::SplitMix64 rng(seed);
  util::Vector<double> v;
  for (int32_t i = 0; i < n; i++) {
    v.append(2.0 * rng.unit() - 1.0);
  }
  return v;
}

util::Vector<double> times(const Gen &a, const util::Vector<double> &x)
{
  util::Vector<double> y;
  y.resize(a.n);
  solve::multiply(a.view(), x.data(), y.data());
  return y;
}

/* The componentwise backward error, computed apart from gmres (same order). */
double omega_of(const Gen &a, const util::Vector<double> &b, const util::Vector<double> &x)
{
  const util::Vector<double> ax = times(a, x);
  double worst = 0.0;
  for (int32_t i = 0; i < a.n; i++) {
    double s = std::fabs(b[i]);
    for (int32_t k = a.row_ptr[i]; k < a.row_ptr[i + 1]; k++) {
      s += std::fabs(a.vals[k] * x[a.cols[k]]);
    }
    const double r = b[i] - ax[i];
    const double e = s > 0.0 ? std::fabs(r) / s : (r == 0.0 ? 0.0 : INFINITY);
    worst = e > worst || e != e ? e : worst;
  }
  return worst;
}

double max_abs_diff(const util::Vector<double> &a, const util::Vector<double> &b)
{
  double m = 0.0;
  for (int i = 0; i < a.size(); i++) {
    m = std::fmax(m, std::fabs(a[i] - b[i]));
  }
  return m;
}

/* About `deg` off-diagonal entries per row in [-1, 1], placed at random with
 * no relation between (i, j) and (j, i), the diagonal at a random position in
 * its row, with the row's absolute sum times `dominance` plus [0.5, 1.5). */
Gen random_nonsymmetric(int32_t n, int32_t deg, double dominance, uint64_t seed)
{
  test::SplitMix64 rng(seed);
  Gen a;
  a.n = n;
  a.row_ptr.append(0);
  util::Vector<int32_t> mark;
  mark.resize(n);
  for (int32_t i = 0; i < n; i++) {
    mark[i] = -1;
  }
  for (int32_t i = 0; i < n; i++) {
    const int32_t start = a.cols.size();
    mark[i] = i;
    double sum = 0.0;
    for (int32_t k = 0; k < deg; k++) {
      const int32_t j = int32_t(rng.below(uint64_t(n)));
      if (mark[j] == i) {
        continue;
      }
      mark[j] = i;
      const double v = 2.0 * rng.unit() - 1.0;
      a.cols.append(j);
      a.vals.append(v);
      sum += std::fabs(v);
    }
    const int32_t at = start + int32_t(rng.below(uint64_t(a.cols.size() - start + 1)));
    a.cols.append(i);
    a.vals.append(dominance * sum + 0.5 + rng.unit());
    for (int32_t p = int32_t(a.cols.size()) - 1; p > at; p--) {
      std::swap(a.cols[p], a.cols[p - 1]);
      std::swap(a.vals[p], a.vals[p - 1]);
    }
    a.row_ptr.append(a.cols.size());
  }
  return a;
}

/* A Tutte-like system on a k × k grid: the boundary fixed and moved to the
 * right, every interior row Σ_q w_pq (x_p − x_q) = 0 with directed weights
 * w_pq ≠ w_qp, diagonal first. An edge's base weight is exp(spread · u), times
 * hot_scale inside a 5 × 5 block of interior vertices at the centre (G6's
 * very short edges). exp and sin are detmath's: the golden below hashes the
 * solution, and the platform's libm differs in the last bit between Windows
 * and glibc. `sym` is the symmetrized system, weights
 * (w_pq + w_qp) / 2: an SPD Laplacian with the boundary fixed. */
struct GridSystem {
  Gen a;
  test::Csr sym;
  util::Vector<double> b;
};

GridSystem grid_system(int32_t k, double asym, double spread, double hot_scale, uint64_t seed)
{
  test::SplitMix64 rng(seed);
  const int32_t nv = k * k;
  auto boundary = [&](int32_t v) {
    const int32_t i = v / k, j = v % k;
    return i == 0 || j == 0 || i == k - 1 || j == k - 1;
  };
  auto hot = [&](int32_t v) {
    const int32_t i = v / k, j = v % k, c = k / 2;
    return i >= c - 2 && i <= c + 2 && j >= c - 2 && j <= c + 2;
  };
  util::Vector<int32_t> red;
  red.resize(nv);
  int32_t nf = 0;
  for (int32_t v = 0; v < nv; v++) {
    red[v] = boundary(v) ? -1 : nf++;
  }
  /* directed weights: wt[4 v + d] from v to its neighbour in direction d
   * (−k, −1, +1, +k) */
  const int32_t step[4] = {-k, -1, 1, k};
  util::Vector<double> wt;
  wt.resize(4 * nv);
  for (int32_t v = 0; v < nv; v++) {
    for (int d = 2; d < 4; d++) {
      const int32_t q = v + step[d];
      if ((d == 2 && v % k == k - 1) || (d == 3 && q >= nv)) {
        continue;
      }
      double s = math::detmath::exp(spread * rng.unit());
      if (hot(v) && hot(q)) {
        s *= hot_scale;
      }
      wt[4 * v + d] = s * (1.0 + asym * (2.0 * rng.unit() - 1.0));
      wt[4 * q + (3 - d)] = s * (1.0 + asym * (2.0 * rng.unit() - 1.0));
    }
  }
  auto g = [&](int32_t v) {
    const double i = double(v / k), j = double(v % k);
    return math::detmath::sin(0.7 * i) + 0.5 * j;
  };
  GridSystem s;
  s.a.n = nf;
  s.a.row_ptr.append(0);
  util::Vector<test::Triplet> sym;
  for (int32_t v = 0; v < nv; v++) {
    if (red[v] < 0) {
      continue;
    }
    const int32_t r = red[v];
    const int32_t d_at = s.a.cols.size();
    s.a.cols.append(r);
    s.a.vals.append(0.0);
    double diag = 0.0, rhs = 0.0, sdiag = 0.0;
    for (int d = 0; d < 4; d++) {
      const int32_t q = v + step[d];
      const double w = wt[4 * v + d];
      if (w == 0.0) {
        continue;
      }
      const double ws = 0.5 * (w + wt[4 * q + (3 - d)]);
      diag += w;
      sdiag += ws;
      if (red[q] >= 0) {
        s.a.cols.append(red[q]);
        s.a.vals.append(-w);
        sym.append({r, red[q], -ws});
      }
      else {
        rhs += w * g(q);
      }
    }
    s.a.vals[d_at] = diag;
    sym.append({r, r, sdiag});
    s.b.append(rhs);
    s.a.row_ptr.append(s.a.cols.size());
  }
  s.sym = test::csr_from_triplets(nf, sym);
  return s;
}

void print_result(const char *name, const GmresResult &r)
{
  printf("  %s: %s, %d iterations, %d restarts, residual %.3g, backward error %.3g\n",
         name,
         solve::gmres_status_name(r.status),
         r.iterations,
         r.restarts,
         r.residual_rel,
         r.backward_error);
}

GmresResult run(const Gen &a,
                const util::Vector<double> &b,
                util::Vector<double> &x,
                const solve::GmresOptions &opt,
                const solve::Preconditioner *m = nullptr)
{
  return solve::gmres(a.view(), {b.data(), b.size()}, {x.data(), x.size()}, opt, m);
}

void test_known_solution()
{
  printf("known solution\n");
  for (const int32_t n : {1, 7, 300}) {
    const Gen a = random_nonsymmetric(n, 6, 1.05, 10 + n);
    const util::Vector<double> xstar = random_vector(n, 20 + n);
    const util::Vector<double> b = times(a, xstar);
    util::Vector<double> x;
    x.resize(n);
    solve::GmresOptions opt;
    opt.tol_rel = 0x1p-45;
    const GmresResult r = run(a, b, x, opt);
    print_result(n == 300 ? "n 300" : (n == 7 ? "n 7" : "n 1"), r);
    test_assert(r.converged());
    test_assert(r.backward_error <= opt.tol_rel || r.residual_rel <= opt.tol_rel);
    test_assert(r.backward_error == omega_of(a, b, x));
    test_assert(max_abs_diff(x, xstar) < 1e-9);
    if (n == 1) {
      test_assert(r.iterations == 1);
    }
  }
}

void test_restarts()
{
  printf("restarts\n");
  /* unpreconditioned, so it takes many iterations */
  const GridSystem s = grid_system(14, 0.4, 2.0, 1.0, 31);
  const Gen &a = s.a;
  const int32_t n = a.n;
  const util::Vector<double> &b = s.b;
  util::Vector<double> x1, x2;
  x1.resize(n);
  x2.resize(n);
  solve::GmresOptions opt;
  opt.max_iterations = 5000;
  opt.restart = n;
  const GmresResult one = run(a, b, x1, opt);
  print_result("restart n", one);
  opt.restart = 8;
  const GmresResult several = run(a, b, x2, opt);
  print_result("restart 8", several);
  test_assert(one.converged() && several.converged());
  test_assert(one.restarts == 1);
  test_assert(several.restarts > 1);
  test_assert(several.iterations > one.iterations);
  test_assert(several.restarts >= (several.iterations + 7) / 8);
  test_assert(several.decreasing);
  test_assert(max_abs_diff(x1, x2) < 1e-6);

  /* restart 0 is taken as 1 */
  util::Vector<double> x3;
  x3.resize(n);
  opt.restart = 0;
  opt.max_iterations = 50;
  const GmresResult r1 = run(a, b, x3, opt);
  print_result("restart 0", r1);
  test_assert(r1.restarts == r1.iterations && r1.iterations > 0);

  /* the iteration cap: a run cut short reports it and whether it was still
   * making progress */
  util::Vector<double> x4;
  x4.resize(n);
  opt.restart = 3;
  opt.max_iterations = 7;
  const GmresResult capped = run(a, b, x4, opt);
  print_result("capped at 7", capped);
  test_assert(capped.status == GmresStatus::IterationLimit);
  test_assert(capped.iterations == 7 && capped.restarts == 3 && capped.decreasing);
  test_assert(capped.backward_error == omega_of(a, b, x4));
}

void test_preconditioning()
{
  printf("preconditioning\n");
  const GridSystem s = grid_system(24, 0.4, 4.0, 1.0, 41);
  test_assert(s.sym.view().storage == solve::Storage::Full);
  solve::Ldlt ldlt;
  test_assert(ldlt.compute(s.sym.view()) == Status::Ok);
  const solve::LdltPreconditioner m(ldlt);
  solve::GmresOptions opt;
  opt.max_iterations = 5000;
  opt.restart = 30;
  util::Vector<double> xp, xu;
  xp.resize(s.a.n);
  xu.resize(s.a.n);
  const GmresResult pre = run(s.a, s.b, xp, opt, &m);
  print_result("preconditioned", pre);
  const GmresResult un = run(s.a, s.b, xu, opt);
  print_result("unpreconditioned", un);
  test_assert(pre.converged() && un.converged());
  test_assert(pre.iterations * 4 < un.iterations);
  test_assert(pre.backward_error == omega_of(s.a, s.b, xp));
  test_assert(max_abs_diff(xp, xu) < 1e-6);

  /* a symmetric system preconditioned by its own factor: one iteration from
   * 0, none from the preconditioner's solution (Tutte's uniform weights) */
  const GridSystem u = grid_system(16, 0.0, 2.0, 1.0, 42);
  solve::Ldlt exact;
  test_assert(exact.compute(u.sym.view()) == Status::Ok);
  const solve::LdltPreconditioner me(exact);
  util::Vector<double> x0;
  x0.resize(u.a.n);
  const GmresResult r0 = run(u.a, u.b, x0, {}, &me);
  print_result("exact, from 0", r0);
  test_assert(r0.converged() && r0.iterations == 1);
  util::Vector<double> xs;
  xs.resize(u.a.n);
  test_assert(exact.solve({u.b.data(), u.b.size()}, {xs.data(), xs.size()}) == Status::Ok);
  const util::Vector<double> start = xs;
  const GmresResult rs = run(u.a, u.b, xs, {}, &me);
  print_result("exact, from M⁻¹b", rs);
  test_assert(rs.converged() && rs.iterations == 0 && rs.restarts == 0);
  test_assert(max_abs_diff(xs, start) == 0.0);
}

/* G6 (UberTopo's Tutte): rows that differ in scale by 10¹⁰ put the rounding
 * floor of ‖r‖ / ‖b‖ far above the tolerance, while the componentwise backward
 * error reaches it. */
void test_row_scaling()
{
  printf("badly row-scaled\n");
  const GridSystem s = grid_system(20, 0.3, 1.0, 1e10, 51);
  solve::Ldlt ldlt;
  test_assert(ldlt.compute(s.sym.view()) == Status::Ok);
  const solve::LdltPreconditioner m(ldlt);
  util::Vector<double> x;
  x.resize(s.a.n);
  solve::GmresOptions opt;
  const GmresResult r = run(s.a, s.b, x, opt, &m);
  print_result("2^-32", r);
  test_assert(r.converged());
  test_assert(r.residual_rel > 100.0 * opt.tol_rel);
  test_assert(r.backward_error <= opt.tol_rel);
  test_assert(r.backward_error == omega_of(s.a, s.b, x));
  test_assert(r.iterations < 40);

  /* the relative residual stalls: no number of iterations brings it near the
   * tolerance */
  util::Vector<double> x2;
  x2.resize(s.a.n);
  opt.tol_rel = 0x1p-70;
  opt.max_iterations = 400;
  const GmresResult stall = run(s.a, s.b, x2, opt, &m);
  print_result("2^-70", stall);
  test_assert(stall.status == GmresStatus::Stagnated || stall.status == GmresStatus::IterationLimit);
  test_assert(stall.residual_rel > 100.0 * 0x1p-32);
}

void test_zero_rhs()
{
  printf("b = 0\n");
  const Gen a = random_nonsymmetric(50, 5, 1.1, 61);
  util::Vector<double> b, x = random_vector(50, 62);
  b.resize(50);
  const GmresResult r = run(a, b, x, {});
  print_result("b = 0", r);
  test_assert(r.converged() && r.iterations == 0 && r.restarts == 0);
  test_assert(r.residual_rel == 0.0 && r.backward_error == 0.0);
  for (double v : x) {
    test_assert(v == 0.0);
  }
  /* the empty system */
  const Gen e = random_nonsymmetric(0, 0, 1.0, 63);
  util::Vector<double> eb, ex;
  test_assert(run(e, eb, ex, {}).converged());
}

/* Copies v to z, and fails (or writes NaN) on call fail_at. */
class StubPreconditioner final : public solve::Preconditioner {
public:
  StubPreconditioner(int32_t fail_at, Status status, bool nan = false)
      : fail_at_(fail_at), status_(status), nan_(nan)
  {
  }
  Status apply(util::span<const double> v, util::span<double> z) const override
  {
    const bool fail = calls_++ == fail_at_;
    for (size_t i = 0; i < v.size(); i++) {
      z[i] = fail && nan_ ? NAN : v[i];
    }
    return fail && !nan_ ? status_ : Status::Ok;
  }

private:
  int32_t fail_at_;
  Status status_;
  bool nan_;
  mutable int32_t calls_ = 0;
};

void test_preconditioner_failure()
{
  printf("preconditioner failure\n");
  const Gen a = random_nonsymmetric(60, 5, 1.05, 71);
  const util::Vector<double> b = random_vector(60, 72);
  const util::Vector<double> start = random_vector(60, 73);
  solve::GmresOptions opt;
  opt.restart = 4;
  /* call 0: the first Arnoldi step; call 2: inside the first restart; call
   * 4: the first restart's correction; call 7: inside the second restart */
  for (const int32_t at : {0, 2, 4, 7}) {
    StubPreconditioner m(at, Status::Singular);
    util::Vector<double> x = start;
    const GmresResult r = run(a, b, x, opt, &m);
    printf("  fail at call %d: %s, %d iterations\n", at, solve::gmres_status_name(r.status), r.iterations);
    test_assert(r.status == GmresStatus::PreconditionerFailed);
    test_assert(r.preconditioner_status == Status::Singular);
    test_assert(r.iterations == (at <= 4 ? (at < 4 ? at : 4) : at - 1));
    if (at <= 4) {
      test_assert(max_abs_diff(x, start) == 0.0);
    }
    else {
      test_assert(max_abs_diff(x, start) > 0.0);
    }
    test_assert(r.backward_error == omega_of(a, b, x));
  }
  /* an Ldlt that was never factored */
  solve::Ldlt unfactored;
  const solve::LdltPreconditioner m(unfactored);
  util::Vector<double> x = start;
  const GmresResult r = run(a, b, x, opt, &m);
  test_assert(r.status == GmresStatus::PreconditionerFailed);
  test_assert(r.preconditioner_status == Status::InvalidInput);
  test_assert(max_abs_diff(x, start) == 0.0);
}

void test_refused_and_non_finite()
{
  printf("refused and non-finite input\n");
  const Gen a = random_nonsymmetric(40, 4, 1.1, 81);
  const util::Vector<double> b = random_vector(40, 82);
  const util::Vector<double> start = random_vector(40, 83);
  auto unchanged = [&](const util::Vector<double> &x) { return max_abs_diff(x, start) == 0.0; };
  auto expect = [&](const Gen &aa, const util::Vector<double> &bb, const util::Vector<double> &xx,
                    const solve::GmresOptions &opt, GmresStatus want) {
    util::Vector<double> x = xx;
    const GmresResult r = run(aa, bb, x, opt);
    test_assert(r.status == want);
    test_assert(r.iterations == 0);
    test_assert(std::isnan(r.backward_error) && std::isnan(r.residual_rel));
    for (int i = 0; i < x.size(); i++) {
      test_assert(x[i] == xx[i] || (x[i] != x[i] && xx[i] != xx[i]));
    }
  };
  {
    util::Vector<double> bb = b;
    bb[17] = NAN;
    expect(a, bb, start, {}, GmresStatus::NotFinite);
    bb[17] = INFINITY;
    expect(a, bb, start, {}, GmresStatus::NotFinite);
  }
  {
    Gen aa = a;
    aa.vals[33] = -INFINITY;
    expect(aa, b, start, {}, GmresStatus::NotFinite);
  }
  {
    util::Vector<double> xx = start;
    xx[0] = NAN;
    expect(a, b, xx, {}, GmresStatus::NotFinite);
  }
  {
    util::Vector<double> bb = b;
    bb.pop_back();
    expect(a, bb, start, {}, GmresStatus::InvalidInput);
    Gen aa = a;
    aa.cols[5] = 40;
    expect(aa, b, start, {}, GmresStatus::InvalidInput);
    aa = a;
    aa.row_ptr[3] = aa.row_ptr[4] + 1;
    expect(aa, b, start, {}, GmresStatus::InvalidInput);
    solve::GmresOptions opt;
    opt.tol_rel = NAN;
    expect(a, b, start, opt, GmresStatus::InvalidInput);
    opt.tol_rel = -1.0;
    expect(a, b, start, opt, GmresStatus::InvalidInput);
  }
  /* a non-finite value made inside the solve: x keeps its last finite value */
  StubPreconditioner nan_m(1, Status::Ok, true);
  util::Vector<double> x = start;
  const GmresResult r = run(a, b, x, {}, &nan_m);
  print_result("NaN from the preconditioner", r);
  test_assert(r.status == GmresStatus::NotFinite);
  test_assert(unchanged(x));
}

/* Pinned: the iterates' bytes and counts of fixed solves. GMRES is serial with
 * a fixed order, so the golden catches any change of arithmetic, order or
 * compiler behaviour. Change it only deliberately, in the commit that needs
 * it. */
void test_determinism_golden()
{
  const hash::Hash128 expected = {0xc616a405d490ccafull, 0x1f75d277c06d4133ull};
  hash::Hasher128 h(hash::DomainTag::Test);
  auto add = [&](const GmresResult &r, const util::Vector<double> &x) {
    h.i32(int32_t(r.status)).i32(r.iterations).i32(r.restarts);
    h.f64_bits(r.residual_rel);
    h.f64_bits(r.backward_error);
    for (double v : x) {
      h.f64_bits(v);
    }
  };
  {
    const GridSystem s = grid_system(20, 0.3, 1.0, 1e10, 91);
    solve::Ldlt ldlt;
    test_assert(ldlt.compute(s.sym.view()) == Status::Ok);
    const solve::LdltPreconditioner m(ldlt);
    util::Vector<double> x;
    x.resize(s.a.n);
    add(run(s.a, s.b, x, {}, &m), x);
  }
  {
    const Gen a = random_nonsymmetric(300, 7, 1.02, 92);
    const util::Vector<double> b = random_vector(300, 93);
    util::Vector<double> x;
    x.resize(300);
    solve::GmresOptions opt;
    opt.restart = 5;
    opt.max_iterations = 1000;
    add(run(a, b, x, opt), x);
  }
  const hash::Hash128 value = h.finish();
  if (getenv("LITESTL_PRINT_GOLDENS")) {
    printf("gmres digest = {0x%016" PRIx64 "ull, 0x%016" PRIx64 "ull}\n", value.lo, value.hi);
    fflush(stdout);
  }
  if (value != expected) {
    fprintf(stderr, "gmres digest changed: %s\n", value.hex().c_str());
  }
  test_assert(value == expected);
}

} // namespace

int main()
{
  test_known_solution();
  test_restarts();
  test_preconditioning();
  test_row_scaling();
  test_zero_rhs();
  test_preconditioner_failure();
  test_refused_and_non_finite();
  test_determinism_golden();
  return test_end();
}
