/* FlipGuard2d's margin (solve/terms.h):
 *  - with every margin 0, max_step is bit for bit the plain guard's (a copy of
 *    it is kept here as the reference), on random rows, valid and not, in
 *    both orientations;
 *  - a row with a margin m is limited by the smallest positive root of
 *    det(x + t·dx) − m: checked exactly (BigInt) on random rows. No root lies
 *    before the line search's first trial, and where det is well above its
 *    own rounding the limit is accurate;
 *  - at the margin (0 < det <= m) a step that shrinks det is blocked (limit
 *    0) and one that grows it is allowed, up to det's own root;
 *  - cap_margins and det;
 *  - the failure the margin fixes: a soft pin with no barrier at zero area
 *    pulls a triangle toward a flip, and each line search goes 0.8 of the way
 *    to the guard's limit, so det shrinks until it rounds to 0. Without a
 *    margin the guard then lifts the row's limit and the next step crosses;
 *    with one, no evaluated point ever has det <= 0. */

#include "../solve/strategy.h"
#include "../util/task.h"

#include "bigint_oracle.h"
#include "solve_test_kinds.h"
#include "splitmix64.h"
#include "test_harness.h"

#include <cmath>
#include <cstdio>
#include <cstring>

test_init;

using namespace litestl;
using solve::StrategyKind;
using test::BigInt;
using test::options_with;
using test::SplitMix64;

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

/* FlipGuard2d::row_max_step as it was before margins. */
double plain_row_max_step(double orientation, const double *xs, const double *dxs, bool &invalid)
{
  const double e1x = xs[2] - xs[0], e1y = xs[3] - xs[1];
  const double e2x = xs[4] - xs[0], e2y = xs[5] - xs[1];
  const double f1x = dxs[2] - dxs[0], f1y = dxs[3] - dxs[1];
  const double f2x = dxs[4] - dxs[0], f2y = dxs[5] - dxs[1];
  const double c = orientation * (e1x * e2y - e1y * e2x);
  const double b = orientation * ((e1x * f2y - e1y * f2x) + (f1x * e2y - f1y * e2x));
  const double a = orientation * (f1x * f2y - f1y * f2x);
  if (!(c > 0.0)) {
    invalid = true;
    return kInf;
  }
  return solve::smallest_positive_root(a, b, c);
}

bool same_bits(double a, double b)
{
  return std::memcmp(&a, &b, sizeof(double)) == 0;
}

/* A random triangle and step: coordinates in [-1, 1) times a power of two,
 * so dets near 0 and huge steps both occur. */
void random_row(SplitMix64 &rng, double xs[6], double dxs[6])
{
  const double sx = std::ldexp(1.0, int(rng.range(-6, 6)));
  const double sd = std::ldexp(1.0, int(rng.range(-8, 8)));
  for (int k = 0; k < 6; k++) {
    xs[k] = (rng.unit() * 2.0 - 1.0) * sx;
    dxs[k] = (rng.unit() * 2.0 - 1.0) * sd;
  }
  if (rng.below(8) == 0) {
    /* nearly degenerate: p2 close to the line p0 p1 */
    const double s = rng.unit();
    xs[4] = xs[0] + s * (xs[2] - xs[0]) + std::ldexp(rng.unit() - 0.5, -40) * sx;
    xs[5] = xs[1] + s * (xs[3] - xs[1]);
  }
}

void test_margin_zero_unchanged()
{
  printf("margin 0 is the plain guard\n");
  test::FailureLog log("margin_zero");
  SplitMix64 rng(0x6d617267696e30ULL);
  for (const double orientation : {1.0, -1.0}) {
    solve::FlipGuard2d g(orientation), gz(orientation);
    g.add(0, 1, 2);
    gz.add(0, 1, 2, 0.0);
    test_assert(g.margin(0) == 0.0 && gz.margin(0) == 0.0);
    for (int64_t i = 0; i < test::cases(20000); i++) {
      double xs[6], dxs[6];
      random_row(rng, xs, dxs);
      bool inv_ref = false;
      const double t_ref = plain_row_max_step(orientation, xs, dxs, inv_ref);
      for (const solve::FlipGuard2d *guard : {&g, &gz}) {
        bool inv = false;
        const double t = guard->row_max_step(0, xs, dxs, inv);
        const solve::StepLimit lim = guard->max_step(util::IndexRange(1), xs, dxs);
        log.check(inv == inv_ref && same_bits(t, t_ref) && lim.invalid == (inv_ref ? 1 : 0) &&
                      (inv_ref ? std::isinf(lim.t) : same_bits(lim.t, t_ref)),
                  [&] { printf("case %d: t %a vs %a, invalid %d vs %d", int(i), t, t_ref, int(inv), int(inv_ref)); });
      }
      log.count_case();
    }
  }
  log.finish();
}

/* ---- the exact root, as test_uv_flip_guard in UberTopo checks it ---- */

struct Quad {
  BigInt a, b, c; /* det(x + t dx) − m = a t² + b t + c, times 2^(2k) */
};

int unit_exp(double v)
{
  return v == 0.0 ? 100000 : BigInt::unit_exponent(v);
}

/* sign of p(t), for t a double >= 0 */
int sign_at(const Quad &q, double t)
{
  if (t == 0.0) {
    return q.c.sign();
  }
  const int m = std::max(0, -BigInt::unit_exponent(t));
  const BigInt T = BigInt::from_double_scaled(t, m);
  return (q.a * T * T + (q.b * T).shl(m) + q.c.shl(2 * m)).sign();
}

/* a root of p in (0, t], given p(0) > 0 */
bool root_in(const Quad &q, double t)
{
  if (sign_at(q, t) <= 0) {
    return true;
  }
  /* p(t) > 0: two roots in (0, t) need a > 0, b < 0, b² >= 4ac and the
   * vertex −b / 2a below t */
  if (q.a.sign() <= 0 || q.b.sign() >= 0) {
    return false;
  }
  if ((q.b * q.b - (q.a * q.c).shl(2)).sign() < 0) {
    return false;
  }
  const int m = std::max(0, -BigInt::unit_exponent(t));
  const BigInt T = BigInt::from_double_scaled(t, m);
  return ((-q.b).shl(m) - (q.a * T).shl(1)).sign() < 0;
}

bool any_positive_root(const Quad &q)
{
  const int sa = q.a.sign(), sb = q.b.sign();
  if (sa < 0) {
    return true;
  }
  if (sa == 0) {
    return sb < 0;
  }
  if (sb >= 0) {
    return false;
  }
  return (q.b * q.b - (q.a * q.c).shl(2)).sign() >= 0;
}

Quad exact_quad(const double *xs, const double *ds, double margin)
{
  int ks = (-std::min(unit_exp(margin), 0) + 1) / 2;
  for (int j = 0; j < 6; j++) {
    ks = std::max(ks, -std::min(unit_exp(xs[j]), 0));
    ks = std::max(ks, -std::min(unit_exp(ds[j]), 0));
  }
  BigInt X[6], D[6];
  for (int j = 0; j < 6; j++) {
    X[j] = BigInt::from_double_scaled(xs[j], ks);
    D[j] = BigInt::from_double_scaled(ds[j], ks);
  }
  const BigInt e1x = X[2] - X[0], e1y = X[3] - X[1], e2x = X[4] - X[0], e2y = X[5] - X[1];
  const BigInt f1x = D[2] - D[0], f1y = D[3] - D[1], f2x = D[4] - D[0], f2y = D[5] - D[1];
  Quad q;
  q.c = (e1x * e2y - e1y * e2x) - BigInt::from_double_scaled(margin, 2 * ks);
  q.b = (e1x * f2y - e1y * f2x) + (f1x * e2y - f1y * e2x);
  q.a = f1x * f2y - f1y * f2x;
  return q;
}

void test_margin_root()
{
  printf("a margin row's limit is the root of det - margin\n");
  /* a pinned case: det = 1 − t, margin 1/4 */
  {
    solve::FlipGuard2d g;
    g.add(0, 1, 2, 0.25);
    const double x[6] = {0.0, 0.0, 1.0, 0.0, 0.0, 1.0};
    const double dx[6] = {0.0, 0.0, 0.0, 0.0, 0.0, -1.0};
    const solve::StepLimit lim = g.max_step(util::IndexRange(1), x, dx);
    test_assert(lim.invalid == 0 && lim.t == 0.75);
  }
  test::FailureLog log("margin_root");
  SplitMix64 rng(0x6d617267696e31ULL);
  int64_t limited = 0, unlimited = 0, accurate = 0;
  double worst = 0.0;
  for (int64_t i = 0; i < test::cases(4000); i++) {
    double xs[6], ds[6];
    random_row(rng, xs, ds);
    solve::FlipGuard2d g;
    g.add(0, 1, 2);
    const double det = g.det(0, xs);
    if (!(det > 0.0)) {
      continue;
    }
    /* margins from det / 2 down to det · 2⁻⁴⁰, rounded to a few bits so
     * the BigInt scale stays small */
    int ex = 0;
    const double f = std::frexp(det, &ex);
    const double m = std::ldexp(std::floor(std::ldexp(f, 8)), ex - 9 - int(rng.below(40)));
    if (!(m > 0.0) || !(det - m > 0.0)) {
      continue;
    }
    g.set_margin(0, m);
    bool inv = false;
    const double t = g.row_max_step(0, xs, ds, inv);
    const Quad q = exact_quad(xs, ds, m);
    if (q.c.sign() <= 0) {
      continue; /* above the margin in double, not exactly */
    }
    log.count_case();
    if (!log.check(!inv, [&] { printf("case %d: counted invalid", int(i)); })) {
      continue;
    }
    if (std::isinf(t)) {
      unlimited++;
      log.check(!any_positive_root(q), [&] { printf("case %d: no limit, but det - m has a positive root", int(i)); });
      continue;
    }
    limited++;
    if (!log.check(!root_in(q, 0.8 * t), [&] { printf("case %d: a root before 0.8 t = %a", int(i), 0.8 * t); })) {
      continue;
    }
    /* bisect the exact smallest root */
    double lo = 0.8 * t, hi = t;
    while (!root_in(q, hi) && std::isfinite(hi)) {
      hi *= 2.0;
    }
    for (int it = 0; it < 80; it++) {
      const double mid = 0.5 * (lo + hi);
      if (mid <= lo || mid >= hi) {
        break;
      }
      (root_in(q, mid) ? hi : lo) = mid;
    }
    /* accuracy only where det isn't mostly rounding: the near-degenerate
     * rows are checked for safety alone */
    const double l1 = std::hypot(xs[2] - xs[0], xs[3] - xs[1]), l2 = std::hypot(xs[4] - xs[0], xs[5] - xs[1]);
    if (det < 0x1p-10 * l1 * l2) {
      continue;
    }
    const double e = std::fabs(t - hi) / hi;
    worst = std::fmax(worst, e);
    accurate++;
    log.check(e <= 0x1p-30, [&] { printf("case %d: t %a, exact root %a", int(i), t, hi); });
  }
  printf("  %d limited (%d well-conditioned, worst relative error %.2e), %d unlimited\n",
         int(limited),
         int(accurate),
         worst,
         int(unlimited));
  test_assert(limited > test::cases(4000) / 8);
  test_assert(accurate > test::cases(4000) / 16);
  log.finish();
}

void test_at_margin()
{
  printf("at the margin\n");
  solve::FlipGuard2d g;
  g.add(0, 1, 2, 1.0);
  /* det = 1 = m: on the margin */
  const double x[6] = {0.0, 0.0, 1.0, 0.0, 0.0, 1.0};
  struct Case {
    double dx[6];
    double t; /* expected limit */
  };
  const Case cases[] = {
      {{0.0, 0.0, 0.0, 0.0, 0.0, -0.5}, 0.0},        /* b < 0: blocked */
      {{0.0, 0.0, 0.0, 0.0, 0.0, 0.5}, kInf},        /* b > 0, a = 0: grows for ever */
      {{0.0, 0.0, 0.0, 0.0, 0.0, 0.0}, kInf},        /* no step */
      {{0.0, 0.0, 0.0, 1.0, 1.0, 0.0}, 0.0},         /* b = 0, a = −1 < 0: blocked */
      {{0.0, 0.0, 0.0, -1.0, 1.0, 0.0}, kInf},       /* b = 0, a = 1 > 0: grows */
      {{0.0, 0.0, -0.5, 0.0, 0.0, 2.0}, 2.0},        /* det(t) = (1 − t/2)(1 + 2t): b > 0, root at t = 2 */
  };
  for (const Case &c : cases) {
    const solve::StepLimit lim = g.max_step(util::IndexRange(1), x, c.dx);
    test_assert(lim.invalid == 0);
    test_assert(lim.t == c.t);
  }
  /* below the margin, still valid: the same rule */
  g.set_margin(0, 4.0);
  const double shrink[6] = {0.0, 0.0, 0.0, 0.0, 0.0, -0.5};
  const double grow[6] = {0.0, 0.0, -0.5, 0.0, 0.0, 2.0};
  test_assert(g.max_step(util::IndexRange(1), x, shrink).t == 0.0);
  test_assert(g.max_step(util::IndexRange(1), x, grow).t == 2.0);
  /* det <= 0 is still invalid, whatever the margin */
  const double flipped[6] = {0.0, 0.0, 1.0, 0.0, 0.0, -1.0};
  const solve::StepLimit lim = g.max_step(util::IndexRange(1), flipped, grow);
  test_assert(lim.invalid == 1 && std::isinf(lim.t));
  /* clockwise rows: the margin is on the oriented det */
  solve::FlipGuard2d cw(-1.0);
  cw.add(0, 2, 1, 1.0);
  test_assert(cw.det(0, x) == 1.0);
  test_assert(cw.max_step(util::IndexRange(1), x, shrink).t == 0.0);
  test_assert(cw.max_step(util::IndexRange(1), x, grow).t == 2.0);
}

void test_cap_margins()
{
  printf("cap_margins\n");
  solve::FlipGuard2d g;
  g.add(0, 1, 2, 0.25); /* det 1 > m: kept */
  g.add(0, 1, 3, 0.5);  /* det 0.5 = m: halved det */
  g.add(0, 1, 4, 1.0);  /* det 0.125 < m: halved det */
  g.add(0, 1, 5, 1.0);  /* det −1: flipped, kept */
  g.add(0, 1, 2);       /* margin 0: kept */
  const double x[12] = {0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.3, 0.5, 0.7, 0.125, 0.2, -1.0};
  test_assert(g.det(0, x) == 1.0 && g.det(1, x) == 0.5 && g.det(2, x) == 0.125 && g.det(3, x) == -1.0);
  g.cap_margins(x);
  test_assert(g.margin(0) == 0.25);
  test_assert(g.margin(1) == 0.25);
  test_assert(g.margin(2) == 0.0625);
  test_assert(g.margin(3) == 1.0);
  test_assert(g.margin(4) == 0.0);
}

/* No energy; records the smallest det of its row at every point the solver
 * evaluates (iterates and line-search trials). */
class Witness : public solve::HessianKind<Witness, 3, 2> {
public:
  static constexpr bool kConstantHessian = true;
  mutable double min_det = kInf;

  const char *name() const override
  {
    return "witness";
  }
  void add(int32_t a, int32_t b, int32_t c)
  {
    const int32_t blocks[3] = {a, b, c};
    append_row(blocks, 1.0);
  }
  double row_energy(int32_t, const double *xs) const
  {
    const double det = (xs[2] - xs[0]) * (xs[5] - xs[1]) - (xs[3] - xs[1]) * (xs[4] - xs[0]);
    min_det = det < min_det ? det : min_det;
    return 0.0;
  }
  double row_gradient(int32_t row, const double *xs, double *g) const
  {
    for (int i = 0; i < 6; i++) {
      g[i] = 0.0;
    }
    return row_energy(row, xs);
  }
  void row_hessian(int32_t, const double *, bool, double *h) const
  {
    for (int i = 0; i < 36; i++) {
      h[i] = 0.0;
    }
  }
};

void test_rounding_floor()
{
  printf("a line search driving det to its rounding floor\n");
  /* The base sits at y = 1, so the apex's y and det = y − 1 are quantized at
   * 2⁻⁵²: det shrinks by 0.2 a step until y rounds to 1. */
  constexpr double kMargin = 0x1p-20;
  int crossed_without = 0;
  for (const StrategyKind kind : {StrategyKind::Newton, StrategyKind::Lbfgs, StrategyKind::GradientDescent}) {
    for (const bool with_margin : {false, true}) {
      task::ScopedBandCount one(1);
      test::SoftPinKind<2> pin;
      const double target[2] = {0.6, 0.0};
      pin.add(2, target);
      solve::FlipGuard2d guard;
      guard.add(0, 1, 2, with_margin ? kMargin : 0.0);
      Witness witness;
      witness.add(0, 1, 2);
      solve::Problem problem(3, 2);
      problem.add_kind(&pin);
      problem.add_kind(&guard);
      problem.add_kind(&witness);
      problem.fix_block(0);
      problem.fix_block(1);
      solve::Solver solver;
      test_assert(solver.prepare(problem) == solve::ProblemError::None);
      double x[6] = {0.0, 1.0, 1.0, 1.0, 0.3, 2.0};
      const solve::SolveReport r = solver.solve({x, 6}, options_with({{kind, {200, 2000}}}));
      const double det_end = guard.det(0, x);
      printf("  %-16s margin %-7s %3d iterations, %3d capped, min det seen %.3g, det at the end %.3g\n",
             solve::strategy_name(kind),
             with_margin ? "2^-20" : "0",
             r.iterations,
             r.strategies[0].steps_capped,
             witness.min_det,
             det_end);
      if (with_margin) {
        test_assert(witness.min_det > 0.0);
        test_assert(det_end > 0.0);
        test_assert(r.strategies[0].invalid_guard_rows == 0);
        test_assert(r.strategies[0].steps_capped > 0);
      }
      else if (!(witness.min_det > 0.0)) {
        crossed_without++;
      }
    }
  }
  /* the test has teeth: without a margin, every strategy flips the triangle */
  test_assert(crossed_without == 3);
}

} // namespace

int main()
{
  test_margin_zero_unchanged();
  test_margin_root();
  test_at_margin();
  test_cap_margins();
  test_rounding_floor();
  return test_end();
}
