/* The solver core (solve/strategy.h): synthetic problems with known minima,
 * every escalation trigger, the stall rule, the flip guard's step limit, and
 * SQP through a constraint set. Assembly and determinism are in
 * test_solve_assembly; larger problems in test_solve_core_large (long). */

#include "../solve/strategy.h"
#include "../util/task.h"

#include "solve_test_kinds.h"
#include "test_harness.h"

#include <cmath>
#include <cstdio>
#include <cstring>

test_init;

using namespace litestl;
using solve::Outcome;
using solve::StrategyKind;
using test::options_with;

namespace {

constexpr double kPi = 3.14159265358979323846;

void print_report(const char *name, const solve::SolveReport &r)
{
  printf("  %s: %s", name, solve::outcome_name(r.outcome));
  if (r.converged()) {
    printf(" (%s)", solve::converged_by_name(r.converged_by));
  }
  printf(", E %.3g -> %.3g, residual %.3g, %d iterations, %d evaluations\n",
         r.energy_first,
         r.energy,
         r.residual,
         r.iterations,
         r.evaluations);
  for (const solve::StrategyReport &s : r.strategies) {
    printf("    %-15s %-19s it %3d ev %4d fact %3d bt %3d cap %3d stalls %d\n",
           solve::strategy_name(s.kind),
           solve::outcome_name(s.outcome),
           s.iterations,
           s.evaluations,
           s.factorizations,
           s.backtracks,
           s.steps_capped,
           s.stalls);
  }
}

double max_diff(const double *a, const double *b, int32_t n)
{
  double m = 0.0;
  for (int32_t i = 0; i < n; i++) {
    m = std::fmax(m, std::fabs(a[i] - b[i]));
  }
  return m;
}

/* ---- Helpers of terms.h ---- */

void test_helpers()
{
  /* smallest_positive_root */
  test_assert(std::isinf(solve::smallest_positive_root(0.0, 1.0, 1.0)));
  test_assert(solve::smallest_positive_root(0.0, -2.0, 1.0) == 0.5);
  test_assert(solve::smallest_positive_root(1.0, -3.0, 2.0) == 1.0); /* roots 1, 2 */
  test_assert(std::isinf(solve::smallest_positive_root(1.0, 0.0, 1.0)));
  test_assert(solve::smallest_positive_root(-1.0, 0.0, 4.0) == 2.0); /* roots ±2 */
  test_assert(solve::smallest_positive_root(1.0, 1.0, 0.0) == 0.0);  /* c = 0: no step */

  /* eigen_sym2 */
  {
    double l0, l1, c, s;
    solve::eigen_sym2(2.0, 1.0, 2.0, l0, l1, c, s);
    test_assert(std::fabs(l0 - 3.0) < 1e-15 && std::fabs(l1 - 1.0) < 1e-15);
    test_assert(std::fabs(c - s) < 1e-15);
    solve::eigen_sym2(1.0, 0.0, 5.0, l0, l1, c, s);
    test_assert(l0 == 5.0 && l1 == 1.0 && std::fabs(s) == 1.0);
  }

  /* project_psd: a PSD matrix keeps its bits; an indefinite one becomes PSD
   * with its positive part unchanged. */
  test::SplitMix64 rng(11);
  for (int trial = 0; trial < 50; trial++) {
    const int32_t n = 2 + trial % 7;
    double g[64], h[64], orig[64];
    for (int32_t i = 0; i < n * n; i++) {
      g[i] = 2.0 * rng.unit() - 1.0;
    }
    for (int32_t i = 0; i < n; i++) {
      for (int32_t j = 0; j < n; j++) {
        double s = i == j ? 0.1 : 0.0;
        for (int32_t k = 0; k < n; k++) {
          s += g[i * n + k] * g[j * n + k];
        }
        h[i * n + j] = s;
      }
    }
    for (int32_t i = 0; i < n * n; i++) {
      orig[i] = h[i];
    }
    solve::project_psd(h, n);
    test_assert(memcmp(h, orig, sizeof(double) * n * n) == 0);
    /* Make it indefinite: subtract 3 v vᵀ. */
    double v[8];
    for (int32_t i = 0; i < n; i++) {
      v[i] = 2.0 * rng.unit() - 1.0;
    }
    for (int32_t i = 0; i < n; i++) {
      for (int32_t j = 0; j < n; j++) {
        h[i * n + j] -= 3.0 * v[i] * v[j] * n;
      }
    }
    solve::project_psd(h, n);
    for (int k = 0; k < 20; k++) {
      double y[8], q = 0.0, yy = 0.0;
      for (int32_t i = 0; i < n; i++) {
        y[i] = 2.0 * rng.unit() - 1.0;
        yy += y[i] * y[i];
      }
      for (int32_t i = 0; i < n; i++) {
        for (int32_t j = 0; j < n; j++) {
          q += y[i] * h[i * n + j] * y[j];
        }
      }
      test_assert(q >= -1e-12 * yy * n);
    }
    for (int32_t i = 0; i < n; i++) {
      for (int32_t j = 0; j < n; j++) {
        test_assert(h[i * n + j] == h[j * n + i]);
      }
    }
  }
}

/* ---- Known minima ---- */

/* E = Σ ½ (x − x*)ᵀ A (x − x*) over a chain of 2-D blocks: minimum 0 at x*. */
struct QuadraticProblem {
  int32_t blocks = 12;
  test::QuadraticKind kind;
  util::Vector<double> xstar;

  explicit QuadraticProblem(uint64_t seed)
  {
    test::SplitMix64 rng(seed);
    for (int32_t i = 0; i < blocks * 2; i++) {
      xstar.append(4.0 * rng.unit() - 2.0);
    }
    for (int32_t b = 0; b + 1 < blocks; b++) {
      double G[16], A[16];
      for (int i = 0; i < 16; i++) {
        G[i] = 0.5 * (2.0 * rng.unit() - 1.0);
      }
      for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
          double s = i == j ? 1.0 : 0.0;
          for (int k = 0; k < 4; k++) {
            s += G[i * 4 + k] * G[j * 4 + k];
          }
          A[i * 4 + j] = s;
        }
      }
      kind.add(b, b + 1, A, xstar.data() + 2 * b);
    }
  }
};

void test_quadratic()
{
  printf("quadratic\n");
  const struct {
    StrategyKind kind;
    solve::Budget budget;
    double tol;
  } cases[] = {
      {StrategyKind::Direct, {1, 1}, 1e-13},
      {StrategyKind::Newton, {30, 120}, 1e-13},
      {StrategyKind::Lbfgs, {500, 1000}, 1e-7},
      {StrategyKind::GradientDescent, {1000, 2000}, 1e-6},
  };
  for (const auto &c : cases) {
    QuadraticProblem q(21);
    solve::Problem problem(q.blocks, 2);
    problem.add_kind(&q.kind);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    util::Vector<double> x;
    x.resize(size_t(q.blocks) * 2);
    const solve::SolveReport r = solver.solve({x.data(), x.size()}, options_with({{c.kind, c.budget}}));
    print_report(solve::strategy_name(c.kind), r);
    test_assert(r.converged());
    test_assert(max_diff(x.data(), q.xstar.data(), q.blocks * 2) <= c.tol);
    if (c.kind == StrategyKind::Direct) {
      test_assert(r.converged_by == solve::ConvergedBy::Direct);
      test_assert(r.iterations == 1 && r.evaluations == 2);
    }
  }
}

void test_rosenbrock()
{
  printf("rosenbrock\n");
  for (const StrategyKind kind : {StrategyKind::Newton, StrategyKind::Lbfgs}) {
    test::RosenbrockKind rb;
    rb.add(0);
    solve::Problem problem(1, 2);
    problem.add_kind(&rb);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    double x[2] = {-1.2, 1.0};
    const solve::Budget budget = kind == StrategyKind::Newton ? solve::Budget{100, 400}
                                                              : solve::Budget{500, 1000};
    const solve::SolveReport r = solver.solve({x, 2}, options_with({{kind, budget}}));
    print_report(solve::strategy_name(kind), r);
    test_assert(r.converged());
    test_assert(std::fabs(x[0] - 1.0) < 1e-8 && std::fabs(x[1] - 1.0) < 1e-8);
    test_assert(r.energy < 1e-20);
  }
}

void test_spring_chain()
{
  printf("spring chain\n");
  const int32_t nv = 10;
  test::SplitMix64 rng(31);
  util::Vector<double> rest, x0;
  for (int32_t i = 0; i < nv; i++) {
    x0.append(double(i) * 1.1 + 0.3 * rng.unit());
    x0.append(0.4 * (2.0 * rng.unit() - 1.0));
  }
  for (int32_t i = 0; i + 1 < nv; i++) {
    rest.append(0.5 + rng.unit());
  }

  /* Newton on the projected Hessian. */
  {
    test::SpringKind<2> springs;
    for (int32_t i = 0; i + 1 < nv; i++) {
      springs.add(i, i + 1, rest[i]);
    }
    solve::Problem problem(nv, 2);
    problem.add_kind(&springs);
    problem.fix_block(0);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    util::Vector<double> x = x0;
    const solve::SolveReport r =
        solver.solve({x.data(), x.size()}, options_with({{StrategyKind::Newton, {100, 400}}}));
    print_report("newton", r);
    test_assert(r.converged());
    for (int32_t i = 0; i + 1 < nv; i++) {
      const double len = std::hypot(x[2 * i + 2] - x[2 * i], x[2 * i + 3] - x[2 * i + 1]);
      test_assert(std::fabs(len - rest[i]) < 1e-9);
    }
    test_assert(x[0] == x0[0] && x[1] == x0[1]);
  }

  /* Local/global on ARAP's form of the same springs. */
  {
    test::ArapSpringKind springs;
    for (int32_t i = 0; i + 1 < nv; i++) {
      springs.add(i, i + 1, rest[i], 0.0, 0.0);
    }
    solve::Problem problem(nv, 2);
    problem.add_kind(&springs);
    problem.fix_block(0);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    util::Vector<double> x = x0;
    const solve::SolveReport r =
        solver.solve({x.data(), x.size()}, options_with({{StrategyKind::LocalGlobal, {50, 51}}}));
    print_report("local/global", r);
    test_assert(r.converged());
    test_assert(r.strategies[0].factorizations == 1); /* the constant matrix, once */
    for (int32_t i = 0; i + 1 < nv; i++) {
      const double len = std::hypot(x[2 * i + 2] - x[2 * i], x[2 * i + 3] - x[2 * i + 1]);
      test_assert(std::fabs(len - rest[i]) < 1e-6);
    }
  }
}

/* Zero-rest-length links along a line with both ends fixed: the interior is
 * spaced evenly. */
void test_fixed_variables()
{
  printf("fixed variables\n");
  const int32_t n = 9;
  test::LinkKind<1> links;
  for (int32_t i = 0; i < n; i++) {
    links.add(i, i + 1);
  }
  solve::Problem problem(n + 1, 1);
  problem.add_kind(&links);
  problem.fix(0);
  problem.fix(n);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);
  test_assert(solver.assembler().size() == n - 1);
  util::Vector<double> x;
  x.resize(size_t(n) + 1);
  x[0] = -1.0;
  x[n] = 2.0;
  for (const StrategyKind kind : {StrategyKind::Direct, StrategyKind::Newton}) {
    for (int32_t i = 1; i < n; i++) {
      x[i] = 0.0;
    }
    const solve::SolveReport r = solver.solve({x.data(), x.size()}, options_with({{kind, {30, 120}}}));
    print_report(solve::strategy_name(kind), r);
    test_assert(r.converged());
    test_assert(x[0] == -1.0 && x[n] == 2.0);
    for (int32_t i = 1; i < n; i++) {
      test_assert(std::fabs(x[i] - (-1.0 + 3.0 * i / n)) < 1e-14);
    }
  }
}

/* min Σ ½ (x_i − a_i)² subject to x0 = 0.5 + 2 x1 − x3 + 0.25 x4, with x4
 * fixed at 3: the projection of a onto the plane x0 − 2 x1 + x3 = 1.25. */
void test_linear_equality()
{
  printf("linear equality\n");
  const double a[5] = {0.7, -0.4, 1.3, 2.2, -5.0};
  test::SoftPinKind<1> pins;
  for (int32_t i = 0; i < 5; i++) {
    pins.add(i, &a[i]);
  }
  solve::Problem problem(5, 1);
  problem.add_kind(&pins);
  problem.fix(4);
  const solve::LinearTerm terms[3] = {{1, 2.0}, {3, -1.0}, {4, 0.25}};
  problem.add_equality(0, terms, 0.5);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);
  test_assert(solver.assembler().size() == 3); /* x1, x2, x3 */

  const double nrm[4] = {1.0, -2.0, 0.0, 1.0};
  const double b = 1.25;
  double na = 0.0, nn = 0.0;
  for (int i = 0; i < 4; i++) {
    na += nrm[i] * a[i];
    nn += nrm[i] * nrm[i];
  }
  double expect[4];
  for (int i = 0; i < 4; i++) {
    expect[i] = a[i] - nrm[i] * (na - b) / nn;
  }
  for (const StrategyKind kind : {StrategyKind::Direct, StrategyKind::Newton, StrategyKind::Lbfgs}) {
    double x[5] = {0.0, 0.0, 0.0, 0.0, 3.0};
    const solve::SolveReport r = solver.solve({x, 5}, options_with({{kind, {500, 1000}}}));
    print_report(solve::strategy_name(kind), r);
    test_assert(r.converged());
    test_assert(x[4] == 3.0);
    test_assert(x[0] == 0.5 + 2.0 * x[1] + -1.0 * x[3] + 0.25 * x[4]);
    test_assert(max_diff(x, expect, 4) < (kind == StrategyKind::Lbfgs ? 1e-6 : 1e-14));
  }

  /* Bad problems are refused. */
  {
    solve::Problem small(3, 1);
    small.add_kind(&pins); /* reads blocks up to 4 */
    solve::Solver s;
    test_assert(s.prepare(small) == solve::ProblemError::OutOfRange);
  }
  {
    test::SoftPinKind<1> p3;
    for (int32_t i = 0; i < 3; i++) {
      p3.add(i, &a[i]);
    }
    const solve::LinearTerm t1[1] = {{1, 1.0}};
    const solve::LinearTerm t2[1] = {{2, 1.0}};
    solve::Problem chained(3, 1);
    chained.add_kind(&p3);
    chained.add_equality(0, t1, 0.0);
    chained.add_equality(1, t2, 0.0);
    solve::Solver s;
    test_assert(s.prepare(chained) == solve::ProblemError::ChainedDependent);
    solve::Problem dup(3, 1);
    dup.add_kind(&p3);
    dup.add_equality(0, t1, 0.0);
    dup.add_equality(0, t2, 0.0);
    test_assert(s.prepare(dup) == solve::ProblemError::DuplicateDependent);
    solve::Problem fixed(3, 1);
    fixed.add_kind(&p3);
    fixed.fix(0);
    fixed.add_equality(0, t1, 0.0);
    test_assert(s.prepare(fixed) == solve::ProblemError::FixedDependent);
    double x[3] = {};
    test_assert(s.solve({x, 3}, options_with({{StrategyKind::Direct, {1, 1}}})).outcome ==
                Outcome::InvalidInput);
  }
}

/* An exact problem reaches energy 0, where a relative decrease would be 0/0:
 * the energy floor converges it. */
void test_zero_minimum()
{
  printf("zero minimum\n");
  const double t[6] = {0.3, -0.7, 1.9, 0.1, -2.5, 4.0};
  test::SoftPinKind<2> pins;
  for (int32_t b = 0; b < 3; b++) {
    pins.add(b, t + 2 * b);
  }
  solve::Problem problem(3, 2);
  problem.add_kind(&pins);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);
  double x[6] = {};
  solve::SolveReport r = solver.solve({x, 6}, options_with({{StrategyKind::Newton, {30, 120}}}));
  print_report("newton", r);
  test_assert(r.converged() && r.converged_by == solve::ConvergedBy::EnergyFloor);
  test_assert(r.energy == 0.0 && r.iterations == 1);
  test_assert(memcmp(x, t, sizeof(x)) == 0);

  /* Starting at the minimum converges with no iteration. */
  r = solver.solve({x, 6}, options_with({{StrategyKind::Newton, {30, 120}}}));
  test_assert(r.converged() && r.iterations == 0 && r.evaluations == 1);
}

/* ---- Escalation triggers ---- */

void test_nonfinite_escalates()
{
  printf("non-finite value\n");
  test::TrickKind trick(test::TrickKind::Mode::NanHessian);
  trick.add(0, 1.5, -2.0);
  solve::Problem problem(1, 2);
  problem.add_kind(&trick);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);
  double x[2] = {0.0, 0.0};
  const solve::SolveReport r = solver.solve(
      {x, 2}, options_with({{StrategyKind::Newton, {30, 120}}, {StrategyKind::Lbfgs, {500, 1000}}}));
  print_report("nan hessian", r);
  test_assert(r.strategies[0].outcome == Outcome::NotFinite);
  test_assert(r.strategies[0].nonfinite.kind == 0 && r.strategies[0].nonfinite.row == 0);
  test_assert(r.strategies[1].outcome == Outcome::Converged);
  test_assert(r.strategy == 1 && r.converged());
  test_assert(std::fabs(x[0] - 1.5) < 1e-8 && std::fabs(x[1] + 2.0) < 1e-8);

  /* A non-finite first iterate ends the solve before any strategy. */
  double bad[2] = {std::nan(""), 0.0};
  const solve::SolveReport r2 = solver.solve({bad, 2}, options_with({{StrategyKind::Lbfgs, {5, 5}}}));
  test_assert(r2.outcome == Outcome::NotFinite && r2.strategies[0].outcome == Outcome::NotRun);
  test_assert(r2.nonfinite.kind == 0 && r2.nonfinite.row == 0);
}

void test_failed_factorization_escalates()
{
  printf("failed factorization\n");
  /* Links with nothing fixed: a singular Laplacian. */
  {
    test::LinkKind<2> links;
    for (int32_t i = 0; i < 5; i++) {
      links.add(i, i + 1);
    }
    solve::Problem problem(6, 2);
    problem.add_kind(&links);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    double x[12];
    for (int i = 0; i < 12; i++) {
      x[i] = double(i * i % 7);
    }
    const solve::SolveReport r = solver.solve(
        {x, 12}, options_with({{StrategyKind::Direct, {1, 1}}, {StrategyKind::Lbfgs, {500, 1000}}}));
    print_report("singular", r);
    test_assert(r.strategies[0].outcome == Outcome::FactorizationFailed);
    test_assert(r.strategies[0].linear_status == solve::Status::Singular);
    test_assert(r.strategies[1].outcome == Outcome::Converged);
    test_assert(r.energy < 1e-12);
  }
  /* Compressed springs without projection: an indefinite Hessian. Damping
   * recovers it; with damping capped below its first value, Newton fails its
   * factorization and escalates. */
  for (const bool damping : {true, false}) {
    test::SpringKind<2> springs;
    springs.add(0, 1, 2.0);
    springs.add(1, 2, 2.0);
    springs.add(0, 2, 2.0);
    solve::Problem problem(3, 2);
    problem.add_kind(&springs);
    problem.fix_block(0);
    problem.fix(2);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    double x[6] = {0.0, 0.0, 0.5, 0.2, 0.9, -0.1};
    solve::SolveOptions opt =
        options_with({{StrategyKind::Newton, {100, 400}}, {StrategyKind::Lbfgs, {500, 1000}}});
    opt.project_hessian = false;
    if (!damping) {
      opt.damping.max = opt.damping.first * 0.5;
    }
    const solve::SolveReport r = solver.solve({x, 6}, opt);
    print_report(damping ? "indefinite, damped" : "indefinite, undamped", r);
    if (damping) {
      test_assert(r.strategies[0].outcome == Outcome::Converged);
      test_assert(r.strategies[0].factorizations > r.strategies[0].iterations);
    }
    else {
      test_assert(r.strategies[0].outcome == Outcome::FactorizationFailed);
      test_assert(r.strategies[0].linear_status == solve::Status::Indefinite);
      test_assert(r.strategies[1].outcome == Outcome::Converged);
    }
    test_assert(r.converged() && r.energy < 1e-12);
  }
}

/* E = 1 everywhere with a nonzero gradient: no iteration decreases E. Each is
 * a stall, never "a small decrease", and the strategy escalates. */
void test_stalled_energy_escalates()
{
  printf("stalled energy\n");
  test::TrickKind flat(test::TrickKind::Mode::Flat);
  flat.add(0, 0.0, 0.0);
  solve::Problem problem(1, 2);
  problem.add_kind(&flat);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);
  double x[2] = {0.25, 0.5};
  const solve::SolveReport r = solver.solve(
      {x, 2},
      options_with({{StrategyKind::GradientDescent, {1000, 2000}}, {StrategyKind::Lbfgs, {500, 1000}}}));
  print_report("flat", r);
  for (const solve::StrategyReport &s : r.strategies) {
    test_assert(s.outcome == Outcome::Stalled);
    test_assert(s.iterations == 3 && s.stalls == 3 && !s.decreasing);
    for (const double e : s.energy_trace) {
      test_assert(e == 1.0);
    }
  }
  test_assert(r.outcome == Outcome::Stalled && !r.converged_or_decreasing());
  test_assert(x[0] == 0.25 && x[1] == 0.5);
}

/* A gradient of the wrong sign: every line search fails. The strategy stalls
 * and escalates; it never reports convergence. */
void test_stalled_line_search_escalates()
{
  printf("stalled line search\n");
  test::TrickKind liar(test::TrickKind::Mode::LyingGradient);
  liar.add(0, 3.0, 1.0);
  solve::Problem problem(1, 2);
  problem.add_kind(&liar);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);
  double x[2] = {0.0, 0.0};
  const solve::SolveReport r = solver.solve({x, 2},
                                            options_with({{StrategyKind::Newton, {30, 120}},
                                                          {StrategyKind::Lbfgs, {500, 1000}},
                                                          {StrategyKind::GradientDescent, {1000, 2000}}}));
  print_report("lying gradient", r);
  for (const solve::StrategyReport &s : r.strategies) {
    test_assert(s.outcome == Outcome::Stalled);
    test_assert(s.iterations == 3 && s.backtracks > 0);
  }
  test_assert(r.strategy == 2 && r.outcome == Outcome::Stalled);
  test_assert(x[0] == 0.0 && x[1] == 0.0);
}

void test_budget_escalates()
{
  printf("budget\n");
  test::RosenbrockKind rb;
  rb.add(0);
  solve::Problem problem(1, 2);
  problem.add_kind(&rb);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);

  double x[2] = {-1.2, 1.0};
  solve::SolveReport r = solver.solve(
      {x, 2}, options_with({{StrategyKind::Newton, {2, 100}}, {StrategyKind::Lbfgs, {500, 1000}}}));
  print_report("iterations", r);
  test_assert(r.strategies[0].outcome == Outcome::BudgetExhausted);
  test_assert(r.strategies[0].iterations == 2 && r.strategies[0].decreasing);
  test_assert(r.strategies[1].outcome == Outcome::Converged);

  /* Alone, a budget that ran out while still decreasing is reported so. */
  x[0] = -1.2;
  x[1] = 1.0;
  r = solver.solve({x, 2}, options_with({{StrategyKind::Newton, {2, 100}}}));
  print_report("alone", r);
  test_assert(r.outcome == Outcome::BudgetExhausted && !r.converged() &&
              r.converged_or_decreasing());

  /* The evaluation budget binds too. */
  x[0] = -1.2;
  x[1] = 1.0;
  r = solver.solve({x, 2}, options_with({{StrategyKind::GradientDescent, {1000, 5}}}));
  test_assert(r.outcome == Outcome::BudgetExhausted && r.strategies[0].evaluations <= 5);
  test_assert(r.evaluations == 1 + r.strategies[0].evaluations);
}

/* Records the orientation of a triangle at every point the solve evaluates. */
class OrientationProbe : public solve::HessianKind<OrientationProbe, 3, 2> {
public:
  static constexpr bool kConstantHessian = true;
  mutable double min_det = 1e300;
  mutable int32_t calls = 0;

  const char *name() const override
  {
    return "orientation_probe";
  }
  void add(int32_t a, int32_t b, int32_t c)
  {
    const int32_t blocks[3] = {a, b, c};
    append_row(blocks, 1.0);
  }
  double row_energy(int32_t, const double *xs) const
  {
    record(xs);
    return 0.0;
  }
  double row_gradient(int32_t, const double *xs, double *g) const
  {
    record(xs);
    for (int i = 0; i < 6; i++) {
      g[i] = 0.0;
    }
    return 0.0;
  }
  void row_hessian(int32_t, const double *, bool, double *h) const
  {
    for (int i = 0; i < 36; i++) {
      h[i] = 0.0;
    }
  }

private:
  void record(const double *xs) const
  {
    const double det = (xs[2] - xs[0]) * (xs[5] - xs[1]) - (xs[3] - xs[1]) * (xs[4] - xs[0]);
    min_det = det < min_det ? det : min_det;
    calls++;
  }
};

/* A soft pin pulls a triangle's apex across its fixed base. The guard caps
 * every first step at 0.8 of the distance to the flip, so the triangle never
 * flips: not at an iterate, not at a trial. */
void test_max_step_honoured()
{
  printf("max_step\n");
  for (const StrategyKind kind : {StrategyKind::Newton, StrategyKind::Lbfgs, StrategyKind::GradientDescent}) {
    task::ScopedBandCount one(1);
    test::SoftPinKind<2> pin;
    const double target[2] = {0.6, -1.0};
    pin.add(2, target);
    solve::FlipGuard2d guard;
    guard.add(0, 1, 2);
    OrientationProbe probe;
    probe.add(0, 1, 2);
    solve::Problem problem(3, 2);
    problem.add_kind(&pin);
    problem.add_kind(&guard);
    problem.add_kind(&probe);
    problem.fix_block(0);
    problem.fix_block(1);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    double x[6] = {0.0, 0.0, 1.0, 0.0, 0.3, 1.0};
    const solve::SolveReport r = solver.solve({x, 6}, options_with({{kind, {40, 400}}}));
    print_report(solve::strategy_name(kind), r);
    test_assert(probe.calls > 0 && probe.min_det > 0.0);
    test_assert(r.strategies[0].steps_capped > 0);
    test_assert(x[5] > 0.0 && x[5] < 1.0);
    test_assert(!r.converged());
    test_assert(r.strategies[0].invalid_guard_rows == 0);
  }
  /* A row that is invalid already sets no limit and is counted. */
  {
    solve::FlipGuard2d guard;
    guard.add(0, 1, 2);
    const double x[6] = {0.0, 0.0, 1.0, 0.0, 0.3, -1.0};
    const double dx[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 1.0};
    const solve::StepLimit lim = guard.max_step(util::IndexRange(1), x, dx);
    test_assert(lim.invalid == 1 && std::isinf(lim.t));
    const double y[6] = {0.0, 0.0, 1.0, 0.0, 0.3, 1.0};
    const double dy[6] = {0.0, 0.0, 0.0, 0.0, 0.0, -0.5};
    const solve::StepLimit lim2 = guard.max_step(util::IndexRange(1), y, dy);
    test_assert(lim2.invalid == 0 && lim2.t == 2.0);
  }
}

/* ---- Constraint sets (SQP) ---- */

/**
 * Equalities C(x) = 0 given by a callback that fills C and a dense Jacobian
 * over the reduced variables. The step eliminates as ABF++ does: with
 * H's LDLᵀ, S = J H⁻¹ Jᵀ, λ = S⁻¹ (C − J H⁻¹ g), p = −H⁻¹ (g + Jᵀ λ).
 * S is regularized through the Ldlt shift hook when it is singular
 * (2⁻³⁰ × max|diag|, × 2¹⁰ per retry, 3 retries).
 */
class DenseConstraints : public solve::ConstraintSet {
public:
  using Fn = void (*)(const DenseConstraints &, const double *x, double *c, double *J);

  DenseConstraints(int32_t m, int32_t n, Fn fn) : m_(m), n_(n), fn_(fn) {}

  const char *name() const override
  {
    return "dense";
  }
  int32_t count() const override
  {
    return m_;
  }
  void violation(const double *x, double &l1, double &linf) const override
  {
    util::Vector<double> c, J;
    c.resize(size_t(m_));
    J.resize(size_t(m_) * n_);
    fn_(*this, x, c.data(), J.data());
    l1 = linf = 0.0;
    for (int32_t i = 0; i < m_; i++) {
      l1 += std::fabs(c[i]);
      linf = std::fmax(linf, std::fabs(c[i]));
    }
  }
  solve::ConstraintStepResult step(const solve::ConstraintStepInput &in, util::span<double> p) override
  {
    solve::ConstraintStepResult res;
    util::Vector<double> c, J, hg, hj, s_vals, rhs, lambda;
    c.resize(size_t(m_));
    J.resize(size_t(m_) * n_);
    fn_(*this, in.x, c.data(), J.data());

    /* The Lagrangian's Hessian: the energy's plus Σ λ_i ∇²C_i, with the last
     * multipliers (∇²C_i = c2 · I here). Without it SQP converges only
     * linearly on curved constraints; ABF++ drops it. */
    util::Vector<double> hvals;
    solve::CsrView hv = in.hessian;
    if (c2 != 0.0) {
      double lsum = 0.0;
      for (int32_t i = 0; i < m_; i++) {
        lsum += lambda_prev.size() ? lambda_prev[i] : 0.0;
      }
      for (int32_t k = 0; k < hv.nnz(); k++) {
        hvals.append(hv.vals[k]);
      }
      for (int32_t i = 0; i < n_; i++) {
        hvals[hv.row_ptr[i]] += c2 * lsum; /* Upper storage: the diagonal comes first */
      }
      hv.vals = hvals.data();
    }
    solve::Ldlt h;
    res.status = h.compute(hv);
    res.factorizations++;
    if (res.status != solve::Status::Ok) {
      return res;
    }
    hg.resize(size_t(n_));
    h.solve({in.gradient, size_t(n_)}, {hg.data(), hg.size()});
    hj.resize(size_t(m_) * n_); /* H⁻¹ Jᵀ, column by column */
    h.solve({J.data(), J.size()}, {hj.data(), hj.size()}, m_);

    /* S, dense, as a Full CSR. */
    util::Vector<int32_t> row_ptr, cols;
    for (int32_t i = 0; i <= m_; i++) {
      row_ptr.append(i * m_);
    }
    for (int32_t i = 0; i < m_; i++) {
      for (int32_t j = 0; j < m_; j++) {
        cols.append(j);
        double v = 0.0;
        for (int32_t k = 0; k < n_; k++) {
          v += J[size_t(i) * n_ + k] * hj[size_t(j) * n_ + k];
        }
        s_vals.append(v);
      }
    }
    rhs.resize(size_t(m_));
    for (int32_t i = 0; i < m_; i++) {
      double v = c[i];
      for (int32_t k = 0; k < n_; k++) {
        v -= J[size_t(i) * n_ + k] * hg[k];
      }
      rhs[i] = v;
    }
    solve::CsrView sv;
    sv.n = m_;
    sv.row_ptr = row_ptr.data();
    sv.cols = cols.data();
    sv.vals = s_vals.data();
    solve::Ldlt s;
    res.status = s.analyze(sv);
    double shift = 0.0;
    for (int retry = 0;; retry++) {
      res.status = s.factorize(sv, shift);
      res.factorizations++;
      if (res.status != solve::Status::Singular || retry == 3) {
        break;
      }
      shift = shift == 0.0 ? 0x1p-30 : shift * 0x1p10;
      res.regularizations++;
    }
    if (res.status != solve::Status::Ok) {
      return res;
    }
    lambda.resize(size_t(m_));
    s.solve({rhs.data(), rhs.size()}, {lambda.data(), lambda.size()});
    /* A regularized solve is accurate to about the shift; iterative refinement
     * against the unshifted S recovers the rest when rhs is in S's range. */
    for (int step = 0; shift > 0.0 && step < 2; step++) {
      util::Vector<double> r, d;
      r.resize(size_t(m_));
      d.resize(size_t(m_));
      for (int32_t i = 0; i < m_; i++) {
        double v = rhs[i];
        for (int32_t j = 0; j < m_; j++) {
          v -= s_vals[size_t(i) * m_ + j] * lambda[j];
        }
        r[i] = v;
      }
      s.solve({r.data(), r.size()}, {d.data(), d.size()});
      for (int32_t i = 0; i < m_; i++) {
        lambda[i] += d[i];
      }
    }
    lambda_prev = lambda;
    double stat = 0.0;
    for (int32_t k = 0; k < n_; k++) {
      double v = -hg[k];
      double gl = in.gradient[k];
      for (int32_t i = 0; i < m_; i++) {
        v -= hj[size_t(i) * n_ + k] * lambda[i];
        gl += J[size_t(i) * n_ + k] * lambda[i];
      }
      p[k] = v;
      stat = std::fmax(stat, std::fabs(gl));
    }
    res.stationarity = stat;
    for (int32_t i = 0; i < m_; i++) {
      res.multiplier_max = std::fmax(res.multiplier_max, std::fabs(lambda[i]));
    }
    last_regularizations += res.regularizations;
    return res;
  }

  int32_t m_, n_;
  Fn fn_;
  /* For the angle-sum test: each constraint's three angle scalars. */
  util::Vector<int32_t> tri;
  int32_t last_regularizations = 0;
  /* Each constraint's Hessian is c2 · I. */
  double c2 = 0.0;
  util::Vector<double> lambda_prev;
};

/* ABF's shape: angles (blocks of dimension 1) near targets β with weights w,
 * each triangle's three summing to π. The minimum is
 * α_i = β_i + (π − Σβ) (1/w_i) / Σ_j (1/w_j). */
void test_constraint_set()
{
  printf("constraint set (SQP)\n");
  for (const int variant : {0, 1, 2}) {
    /* 0: plain; 1: each triangle's constraint twice (a singular reduced
     * matrix, regularized); 2: targets already consistent (energy 0). */
    const int32_t ntri = 6;
    test::SplitMix64 rng(51 + variant);
    util::Vector<double> beta, w;
    for (int32_t t = 0; t < ntri; t++) {
      for (int k = 0; k < 3; k++) {
        beta.append(0.3 + rng.unit());
        w.append(0.5 + rng.unit());
      }
      /* Exact: the three sum to π in double, so C = 0 and E = 0 exactly. */
      while (variant == 2 && beta[3 * t] + beta[3 * t + 1] + beta[3 * t + 2] - kPi != 0.0) {
        beta[3 * t] = 0.3 + rng.unit();
        beta[3 * t + 1] = 0.3 + rng.unit();
        beta[3 * t + 2] = kPi - beta[3 * t] - beta[3 * t + 1];
      }
    }
    test::SoftPinKind<1> pins;
    for (int32_t i = 0; i < 3 * ntri; i++) {
      pins.add(i, &beta[i], 1.0 / (w[i] * w[i]));
    }
    const int32_t copies = variant == 1 ? 2 : 1;
    DenseConstraints set(ntri * copies, 3 * ntri, [](const DenseConstraints &self, const double *x, double *c, double *J) {
      for (int32_t i = 0; i < self.m_ * self.n_; i++) {
        J[i] = 0.0;
      }
      for (int32_t i = 0; i < self.m_; i++) {
        const int32_t t = i % (self.n_ / 3);
        c[i] = x[3 * t] + x[3 * t + 1] + x[3 * t + 2] - kPi;
        for (int k = 0; k < 3; k++) {
          J[size_t(i) * self.n_ + 3 * t + k] = 1.0;
        }
      }
    });
    solve::Problem problem(3 * ntri, 1);
    problem.add_kind(&pins);
    problem.set_constraints(&set);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    util::Vector<double> x = beta;
    const solve::SolveReport r = solver.solve(
        {x.data(), x.size()},
        options_with({{StrategyKind::Newton, {30, 120}}, {StrategyKind::Lbfgs, {500, 1000}}}));
    print_report(variant == 0 ? "angle sums" : (variant == 1 ? "angle sums, doubled" : "angle sums, exact"), r);
    test_assert(r.converged() && r.strategy == 0);
    if (variant == 1) {
      test_assert(set.last_regularizations > 0);
    }
    if (variant == 2) {
      test_assert(r.iterations == 0 && r.converged_by == solve::ConvergedBy::EnergyFloor);
    }
    for (int32_t t = 0; t < ntri; t++) {
      double sum = 0.0, inv = 0.0;
      for (int k = 0; k < 3; k++) {
        sum += beta[3 * t + k];
        inv += w[3 * t + k] * w[3 * t + k];
      }
      for (int k = 0; k < 3; k++) {
        const double expect = beta[3 * t + k] + (kPi - sum) * w[3 * t + k] * w[3 * t + k] / inv;
        test_assert(std::fabs(x[3 * t + k] - expect) < 1e-9);
      }
    }
    /* The other strategies don't apply to a constrained problem. */
    const solve::SolveReport r2 =
        solver.solve({x.data(), x.size()}, options_with({{StrategyKind::Lbfgs, {5, 5}}}));
    test_assert(r2.outcome == Outcome::NotApplicable);
  }

  /* A nonlinear equality: the closest point of the unit circle to a. */
  {
    const double a[2] = {2.0, -1.5};
    test::SoftPinKind<2> pin;
    pin.add(0, a);
    DenseConstraints circle(1, 2, [](const DenseConstraints &, const double *x, double *c, double *J) {
      c[0] = x[0] * x[0] + x[1] * x[1] - 1.0;
      J[0] = 2.0 * x[0];
      J[1] = 2.0 * x[1];
    });
    solve::Problem problem(1, 2);
    problem.add_kind(&pin);
    circle.c2 = 2.0;
    problem.set_constraints(&circle);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    double x[2] = {1.0, 0.2};
    const solve::SolveReport r = solver.solve({x, 2}, options_with({{StrategyKind::Newton, {30, 120}}}));
    print_report("circle", r);
    test_assert(r.converged());
    const double len = std::hypot(a[0], a[1]);
    test_assert(std::fabs(x[0] - a[0] / len) < 1e-10 && std::fabs(x[1] - a[1] / len) < 1e-10);
    test_assert(r.violation < 1e-12);
  }
}

void test_options()
{
  printf("options\n");
  test::SoftPinKind<2> pin;
  const double t[2] = {1.0, 2.0};
  pin.add(0, t);
  solve::Problem problem(1, 2);
  problem.add_kind(&pin);
  solve::Solver solver;
  test_assert(solver.prepare(problem) == solve::ProblemError::None);
  double x[2] = {};
  solve::SolveOptions opt = options_with({{StrategyKind::Direct, {1, 1}}});
  opt.determinism = solve::Determinism::Relaxed; /* not built */
  test_assert(solver.solve({x, 2}, opt).outcome == Outcome::InvalidInput);
  opt.determinism = solve::Determinism::Strict;
  test_assert(solver.solve({x, 1}, opt).outcome == Outcome::InvalidInput);
  /* Direct and local/global don't apply to a nonlinear energy. */
  test::RosenbrockKind rb;
  rb.add(0);
  solve::Problem nl(1, 2);
  nl.add_kind(&rb);
  test_assert(solver.prepare(nl) == solve::ProblemError::None);
  x[0] = -1.2;
  x[1] = 1.0;
  const solve::SolveReport r = solver.solve({x, 2},
                                            options_with({{StrategyKind::Direct, {1, 1}},
                                                          {StrategyKind::LocalGlobal, {50, 51}},
                                                          {StrategyKind::Newton, {100, 400}},
                                                          {StrategyKind::Lbfgs, {500, 1000}}}));
  print_report("nonlinear", r);
  test_assert(r.strategies[0].outcome == Outcome::NotApplicable);
  test_assert(r.strategies[1].outcome == Outcome::NotApplicable);
  test_assert(r.strategies[2].outcome == Outcome::Converged);
  test_assert(r.strategies[3].outcome == Outcome::NotRun);
}

} // namespace

int main()
{
  test_helpers();
  test_quadratic();
  test_rosenbrock();
  test_spring_chain();
  test_fixed_variables();
  test_linear_equality();
  test_zero_minimum();
  test_nonfinite_escalates();
  test_failed_factorization_escalates();
  test_stalled_energy_escalates();
  test_stalled_line_search_escalates();
  test_budget_escalates();
  test_max_step_honoured();
  test_constraint_set();
  test_options();
  return test_end();
}
