/* The solver core's absolute convergence floors (ConvergenceOptions::
 * energy_floor_abs, grad_floor_abs): a start that is exact apart from rounding
 * stalls under the relative tests alone, and converges once a floor is set. */

#include "../solve/strategy.h"

#include "solve_test_kinds.h"
#include "test_harness.h"

#include <cmath>
#include <cstdio>

test_init;

using namespace litestl;
using solve::Outcome;
using solve::StrategyKind;
using test::options_with;

namespace {

constexpr double kPi = 3.14159265358979323846;

void print_report(const char *name, const solve::SolveReport &r)
{
  printf("  %s: %s (%s), E %.3g -> %.3g, residual %.3g -> %.3g, %d iterations\n",
         name,
         solve::outcome_name(r.outcome),
         solve::converged_by_name(r.converged_by),
         r.energy_first,
         r.energy,
         r.residual_first,
         r.residual,
         r.iterations);
}

/* r = A x − b on single 2-D blocks, A random and well conditioned: the
 * minimum, x* = A⁻¹ b, isn't representable, so E can't reach 0 in double.
 * Started 3e-9 from x*, E₀ is about 1e-16 and Newton's first step leaves only
 * rounding noise, which no later step reduces. */
class AffineKind : public solve::ResidualKind<AffineKind, 1, 2, 2> {
public:
  static constexpr bool kLinear = true;

  const char *name() const override
  {
    return "affine";
  }
  void add(int32_t block, const double *a, const double *b)
  {
    append_row(&block, 1.0);
    for (int i = 0; i < 4; i++) {
      a_.append(a[i]);
    }
    b_.append(b[0]);
    b_.append(b[1]);
  }
  void row_residual(int32_t row, const double *xs, double *r, double *J) const
  {
    const double *a = a_.data() + 4 * size_t(row);
    r[0] = a[0] * xs[0] + a[1] * xs[1] - b_[2 * row];
    r[1] = a[2] * xs[0] + a[3] * xs[1] - b_[2 * row + 1];
    if (J) {
      for (int i = 0; i < 4; i++) {
        J[i] = a[i];
      }
    }
  }

private:
  util::Vector<double> a_, b_;
};

void test_affine_near_exact()
{
  printf("affine residuals, near-exact start\n");
  const int32_t blocks = 12;
  test::SplitMix64 rng(71);
  AffineKind kind;
  util::Vector<double> xstar;
  for (int32_t blk = 0; blk < blocks; blk++) {
    const double a[4] = {2.0 + rng.unit(), rng.unit() - 0.5, rng.unit() - 0.5, 2.0 + rng.unit()};
    const double b[2] = {4.0 * rng.unit() - 2.0, 4.0 * rng.unit() - 2.0};
    kind.add(blk, a, b);
    const double det = a[0] * a[3] - a[1] * a[2];
    xstar.append((a[3] * b[0] - a[1] * b[1]) / det);
    xstar.append((a[0] * b[1] - a[2] * b[0]) / det);
  }
  solve::Problem problem(blocks, 2);
  problem.add_kind(&kind);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);
  util::Vector<double> x0;
  for (int32_t i = 0; i < blocks * 2; i++) {
    x0.append(xstar[i] + 3e-9 * (2.0 * rng.unit() - 1.0));
  }

  /* 0: relative tests only; 1: an absolute energy floor; 2: an absolute
   * gradient floor. */
  for (const int variant : {0, 1, 2}) {
    util::Vector<double> x = x0;
    solve::SolveOptions opt = options_with({{StrategyKind::Newton, {30, 120}}});
    if (variant == 1) {
      opt.convergence.energy_floor_abs = 1e-24;
    }
    if (variant == 2) {
      opt.convergence.grad_floor_abs = 1e-12;
    }
    const solve::SolveReport r = solver.solve({x.data(), x.size()}, opt);
    print_report(variant == 0 ? "relative only" : (variant == 1 ? "energy floor" : "gradient floor"), r);
    test_assert(r.energy_first > 1e-18 && r.energy_first < 1e-14);
    if (variant == 0) {
      test_assert(r.outcome == Outcome::Stalled);
    }
    else {
      test_assert(r.converged());
      test_assert(r.converged_by == (variant == 1 ? solve::ConvergedBy::EnergyFloor
                                                  : solve::ConvergedBy::Gradient));
    }
  }
}

/* ABF's shape near its exact solution: angles whose targets sum to π apart
 * from rounding, so E₀ = 0 but ‖C‖ is about 1e-16. The constraint set
 * eliminates each triangle's sum in closed form (H is diagonal). */
class AngleSums : public solve::ConstraintSet {
public:
  explicit AngleSums(int32_t triangles) : ntri_(triangles) {}

  const char *name() const override
  {
    return "angle_sums";
  }
  int32_t count() const override
  {
    return ntri_;
  }
  void violation(const double *x, double &l1, double &linf) const override
  {
    l1 = linf = 0.0;
    for (int32_t t = 0; t < ntri_; t++) {
      const double c = std::fabs(x[3 * t] + x[3 * t + 1] + x[3 * t + 2] - kPi);
      l1 += c;
      linf = std::fmax(linf, c);
    }
  }
  solve::ConstraintStepResult step(const solve::ConstraintStepInput &in, util::span<double> p) override
  {
    solve::ConstraintStepResult res;
    const double *g = in.gradient;
    for (int32_t t = 0; t < ntri_; t++) {
      const double c = in.x[3 * t] + in.x[3 * t + 1] + in.x[3 * t + 2] - kPi;
      double hinv[3], sg = 0.0, sh = 0.0;
      for (int k = 0; k < 3; k++) {
        const int32_t i = 3 * t + k;
        hinv[k] = 1.0 / in.hessian.vals[in.hessian.row_ptr[i]];
        sg += g[i] * hinv[k];
        sh += hinv[k];
      }
      const double lambda = (c - sg) / sh;
      for (int k = 0; k < 3; k++) {
        const int32_t i = 3 * t + k;
        p[i] = -(g[i] + lambda) * hinv[k];
        res.stationarity = std::fmax(res.stationarity, std::fabs(g[i] + lambda));
      }
      res.multiplier_max = std::fmax(res.multiplier_max, std::fabs(lambda));
    }
    return res;
  }

private:
  int32_t ntri_;
};

void test_sqp_near_exact()
{
  printf("angle sums, near-exact start\n");
  const int32_t ntri = 8;
  test::SplitMix64 rng(72);
  util::Vector<double> beta;
  for (int32_t t = 0; t < ntri; t++) {
    /* Sums to π in exact arithmetic of the rounded values only by chance;
     * keep triangles whose rounded sum misses π. */
    for (;;) {
      const double a = 0.3 + rng.unit(), b = 0.3 + rng.unit();
      const double c = kPi - a - b;
      if (a + b + c - kPi != 0.0) {
        beta.append(a);
        beta.append(b);
        beta.append(c);
        break;
      }
    }
  }
  test::SoftPinKind<1> pins;
  for (int32_t i = 0; i < 3 * ntri; i++) {
    pins.add(i, &beta[i], 1.0 + rng.unit());
  }
  AngleSums sums(ntri);
  solve::Problem problem(3 * ntri, 1);
  problem.add_kind(&pins);
  problem.set_constraints(&sums);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);

  for (const int variant : {0, 1, 2}) {
    util::Vector<double> x = beta;
    solve::SolveOptions opt = options_with({{StrategyKind::Newton, {30, 120}}});
    if (variant == 1) {
      opt.convergence.energy_floor_abs = 1e-24;
    }
    if (variant == 2) {
      opt.convergence.grad_floor_abs = 1e-12;
    }
    const solve::SolveReport r = solver.solve({x.data(), x.size()}, opt);
    print_report(variant == 0 ? "relative only" : (variant == 1 ? "energy floor" : "residual floor"), r);
    test_assert(r.energy_first == 0.0 && r.residual_first > 0.0);
    if (variant == 0) {
      test_assert(r.outcome == Outcome::Stalled);
    }
    else {
      test_assert(r.converged());
      test_assert(r.converged_by == (variant == 1 ? solve::ConvergedBy::EnergyFloor
                                                  : solve::ConvergedBy::Gradient));
      test_assert(r.violation < 1e-14);
    }
  }
}

} // namespace

int main()
{
  test_affine_near_exact();
  test_sqp_near_exact();
  return test_end();
}
