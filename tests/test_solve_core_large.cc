/* The solver core on larger problems (label `long`): Newton and local/global on
 * spring grids of 10⁴–10⁵ unknowns, solved to convergence, with results
 * bit-identical at 1, 2 and 8 threads. */

#include "../solve/strategy.h"
#include "../util/task.h"

#include "solve_test_kinds.h"
#include "test_harness.h"

#include <cmath>
#include <cstdio>
#include <cstring>

test_init;

using namespace litestl;
using solve::StrategyKind;
using test::options_with;

namespace {

void print_report(const char *name, const solve::SolveReport &r)
{
  printf("  %s: %s (%s), E %.3g -> %.3g, residual %.3g, %d iterations, %d evaluations, %.3f s\n",
         name,
         solve::outcome_name(r.outcome),
         solve::converged_by_name(r.converged_by),
         r.energy_first,
         r.energy,
         r.residual,
         r.iterations,
         r.evaluations,
         r.seconds);
}

double max_length_error(const test::SpringNet &net, const util::Vector<double> &x)
{
  double m = 0.0;
  for (int32_t e = 0; e < int32_t(net.rest.size()); e++) {
    const int32_t a = net.edges[2 * e], b = net.edges[2 * e + 1];
    const double len = std::hypot(x[2 * b] - x[2 * a], x[2 * b + 1] - x[2 * a + 1]);
    m = std::fmax(m, std::fabs(len - net.rest[e]));
  }
  return m;
}

void test_newton_grid()
{
  printf("newton on a spring grid\n");
  const int32_t side = int32_t(100 * std::sqrt(double(test::scale())));
  util::Vector<double> first;
  for (const int bands : {1, 2, 8}) {
    task::ScopedBandCount scope(bands);
    test::SpringNet net = test::spring_grid(side, side, 0.2, 0.1, 5);
    test::SpringKind<2> springs;
    for (int32_t e = 0; e < int32_t(net.rest.size()); e++) {
      springs.add(net.edges[2 * e], net.edges[2 * e + 1], net.rest[e]);
    }
    solve::FlipGuard2d guard;
    for (int32_t j = 0; j < side; j++) {
      for (int32_t i = 0; i < side; i++) {
        const int32_t v = j * (side + 1) + i;
        guard.add(v, v + 1, v + side + 2);
        guard.add(v, v + side + 2, v + side + 1);
      }
    }
    solve::Problem problem(net.verts, 2);
    problem.add_kind(&springs);
    problem.add_kind(&guard);
    problem.fix_block(0);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    util::Vector<double> x = net.x;
    const solve::SolveReport r = solver.solve(
        {x.data(), x.size()},
        options_with({{StrategyKind::Newton, {100, 400}}, {StrategyKind::Lbfgs, {500, 1000}}}));
    char name[64];
    snprintf(name, sizeof(name), "%d threads, %d unknowns", bands, solver.assembler().size());
    print_report(name, r);
    test_assert(r.converged() && r.strategy == 0);
    test_assert(max_length_error(net, x) < 1e-8);
    if (bands == 1) {
      first = x;
    }
    test_assert(memcmp(first.data(), x.data(), sizeof(double) * x.size()) == 0);
  }
}

void test_local_global_grid()
{
  printf("local/global on a spring grid\n");
  const int32_t side = int32_t(70 * std::sqrt(double(test::scale())));
  util::Vector<double> first;
  for (const int bands : {1, 2, 8}) {
    task::ScopedBandCount scope(bands);
    test::SpringNet net = test::spring_grid(side, side, 0.2, 0.1, 6);
    test::ArapSpringKind springs;
    for (int32_t e = 0; e < int32_t(net.rest.size()); e++) {
      springs.add(net.edges[2 * e], net.edges[2 * e + 1], net.rest[e], 0.0, 0.0);
    }
    solve::Problem problem(net.verts, 2);
    problem.add_kind(&springs);
    problem.fix_block(0);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    util::Vector<double> x = net.x;
    solve::SolveOptions opt = options_with({{StrategyKind::LocalGlobal, {500, 501}}});
    const solve::SolveReport r = solver.solve({x.data(), x.size()}, opt);
    char name[64];
    snprintf(name, sizeof(name), "%d threads, %d unknowns", bands, solver.assembler().size());
    print_report(name, r);
    test_assert(r.converged());
    test_assert(r.strategies[0].factorizations == 1);
    test_assert(max_length_error(net, x) < 1e-3);
    if (bands == 1) {
      first = x;
    }
    test_assert(memcmp(first.data(), x.data(), sizeof(double) * x.size()) == 0);
  }
}

} // namespace

int main()
{
  test_newton_grid();
  test_local_global_grid();
  return test_end();
}
