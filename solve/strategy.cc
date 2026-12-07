/* Solver: the solve's driver and escalation, the steps the strategies share,
 * and the direct and local/global strategies. Newton, L-BFGS and gradient
 * descent are in strategy_iterative.cc. */

#include "strategy.h"
#include "strategy_run.h"

#include <chrono>
#include <cmath>
#include <limits>

namespace litestl::solve {

const char *strategy_name(StrategyKind k)
{
  switch (k) {
    case StrategyKind::Direct:
      return "Direct";
    case StrategyKind::LocalGlobal:
      return "LocalGlobal";
    case StrategyKind::Newton:
      return "Newton";
    case StrategyKind::Lbfgs:
      return "Lbfgs";
    case StrategyKind::GradientDescent:
      return "GradientDescent";
  }
  return "?";
}

const char *outcome_name(Outcome o)
{
  switch (o) {
    case Outcome::Converged:
      return "Converged";
    case Outcome::Stalled:
      return "Stalled";
    case Outcome::BudgetExhausted:
      return "BudgetExhausted";
    case Outcome::NotFinite:
      return "NotFinite";
    case Outcome::FactorizationFailed:
      return "FactorizationFailed";
    case Outcome::NotApplicable:
      return "NotApplicable";
    case Outcome::InvalidInput:
      return "InvalidInput";
    case Outcome::NotRun:
      return "NotRun";
  }
  return "?";
}

const char *converged_by_name(ConvergedBy c)
{
  switch (c) {
    case ConvergedBy::None:
      return "None";
    case ConvergedBy::Direct:
      return "Direct";
    case ConvergedBy::EnergyFloor:
      return "EnergyFloor";
    case ConvergedBy::Gradient:
      return "Gradient";
    case ConvergedBy::SmallDecrease:
      return "SmallDecrease";
  }
  return "?";
}

namespace detail {

namespace {

template <typename T> void resize_exact(util::Vector<T> &v, size_t n)
{
  v.clear();
  v.reserve_exact(n);
  v.resize(n);
}

} // namespace

bool below_energy_floor(const ConvergenceOptions &c, double e, double e0)
{
  return (e0 >= 0.0 && e <= c.energy_floor_rel * e0) ||
         (c.energy_floor_abs > 0.0 && e <= c.energy_floor_abs);
}

bool below_grad_floor(const ConvergenceOptions &c, double g, double g0)
{
  return g <= c.grad_rel * g0 || (c.grad_floor_abs > 0.0 && g <= c.grad_floor_abs);
}

Outcome outcome_of(Status s)
{
  return s == Status::NotFinite ? Outcome::NotFinite : Outcome::FactorizationFailed;
}

Run::Run(Assembler &as_, const SolveOptions &opt_, LinearSolver &lin_, bool &analyzed)
    : as(as_),
      map(as_.map()),
      opt(opt_),
      lin(lin_),
      cs(as_.problem().constraints()),
      n(as_.size()),
      ns(int32_t(as_.map().scalars())),
      chunk(opt_.chunk),
      analyzed_(analyzed)
{
  resize_exact(xa_, size_t(ns));
  resize_exact(xb_, size_t(ns));
  resize_exact(ga_, size_t(n));
  resize_exact(gb_, size_t(n));
  resize_exact(p, size_t(n));
  resize_exact(rhs, size_t(n));
  resize_exact(dx, size_t(ns));
  x = xa_.data();
  xt = xb_.data();
  g = ga_.data();
  gt = gb_.data();
}

bool Run::evaluate(const double *xf, double *gout, double &e, double &gn)
{
  e = as.energy_gradient(xf, gout, chunk);
  gn = max_abs(gout, n, chunk);
  return std::isfinite(e) && std::isfinite(gn);
}

void Run::accept()
{
  double *t = x;
  x = xt;
  xt = t;
  t = g;
  g = gt;
  gt = t;
  E = Et;
  gnorm = gtnorm;
  l1 = l1t;
  linf = linft;
  residual = gnorm;
}

ConvergedBy Run::converged_at_start() const
{
  const ConvergenceOptions &c = opt.convergence;
  if (below_energy_floor(c, E, E0)) {
    return ConvergedBy::EnergyFloor;
  }
  if (below_grad_floor(c, gnorm, g0)) {
    return ConvergedBy::Gradient;
  }
  return ConvergedBy::None;
}

ConvergedBy Run::converged_after(double e_prev, double small_rel, bool need_grad) const
{
  const ConvergenceOptions &c = opt.convergence;
  if (below_energy_floor(c, E, E0)) {
    return ConvergedBy::EnergyFloor;
  }
  if (below_grad_floor(c, gnorm, g0)) {
    return ConvergedBy::Gradient;
  }
  if (E < e_prev && e_prev - E <= small_rel * std::fabs(e_prev) &&
      (!need_grad || gnorm <= c.grad_stall_rel * g0))
  {
    return ConvergedBy::SmallDecrease;
  }
  return ConvergedBy::None;
}

Status Run::factor(double shift_rel)
{
  const CsrView a = as.matrix();
  if (!analyzed_) {
    const Status s = lin.analyze(a);
    if (s != Status::Ok) {
      return s;
    }
    analyzed_ = true;
  }
  return lin.factorize(a, shift_rel);
}

Status Run::solve_neg(const double *b)
{
  for (int32_t i = 0; i < n; i++) {
    rhs[i] = -b[i];
  }
  return lin.solve({rhs.data(), size_t(n)}, {p.data(), size_t(n)});
}

LineSearchResult Run::search(
    StrategyReport &rep, double phi0, double slope, double t_natural, double nu)
{
  map.expand(p.data(), dx.data());
  const StepLimit lim = as.max_step(x, dx.data(), chunk);
  if (lim.invalid > rep.invalid_guard_rows) {
    rep.invalid_guard_rows = lim.invalid;
  }
  auto phi = [&](double t) -> double {
    map.apply(x, p.data(), t, xt);
    if (!evaluate(xt, gt, Et, gtnorm)) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    if (cs) {
      cs->violation(xt, l1t, linft);
      if (!std::isfinite(l1t)) {
        return std::numeric_limits<double>::quiet_NaN();
      }
      return Et + nu * l1t;
    }
    return Et;
  };
  const int32_t left = rep.budget.evaluations - rep.evaluations;
  const LineSearchResult r = armijo_backtrack(
      phi0, slope, t_natural, lim.t, left > 0 ? left : 0, opt.line_search, phi);
  rep.evaluations += r.evaluations;
  rep.backtracks += r.evaluations > 1 ? r.evaluations - 1 : 0;
  rep.steps_capped += r.capped ? 1 : 0;
  rep.nonfinite_trials += r.nonfinite;
  return r;
}

bool Run::finish_iteration(StrategyReport &rep,
                           bool accepted,
                           double e_prev,
                           int32_t &stalls_in_row,
                           double small_rel,
                           bool need_grad)
{
  rep.energy_trace.append(E);
  rep.decreasing = accepted && E < e_prev;
  if (!rep.decreasing) {
    rep.stalls++;
    if (++stalls_in_row >= opt.convergence.stall_iterations) {
      rep.outcome = Outcome::Stalled;
      return true;
    }
    return false;
  }
  stalls_in_row = 0;
  const ConvergedBy c = converged_after(e_prev, small_rel, need_grad);
  if (c != ConvergedBy::None) {
    rep.outcome = Outcome::Converged;
    rep.converged_by = c;
    return true;
  }
  return false;
}

void Run::direct(StrategyReport &rep)
{
  if (cs) {
    rep.outcome = Outcome::NotApplicable;
    return;
  }
  for (const TermKind *kind : as.problem().kinds()) {
    if (kind->has_energy() &&
        (kind->second_order() == SecondOrder::None || !kind->constant_hessian()))
    {
      rep.outcome = Outcome::NotApplicable;
      return;
    }
  }
  if (rep.budget.iterations < 1 || rep.budget.evaluations < 1) {
    rep.outcome = Outcome::BudgetExhausted;
    return;
  }
  if (!as.hessian(x, false, chunk)) {
    rep.outcome = Outcome::NotFinite;
    rep.nonfinite = as.locate_nonfinite_hessian();
    return;
  }
  Status s = factor(0.0);
  rep.factorizations++;
  if (s == Status::Ok) {
    s = solve_neg(g);
  }
  rep.linear_status = s;
  if (s != Status::Ok) {
    rep.outcome = outcome_of(s);
    return;
  }
  rep.iterations = 1;
  map.apply(x, p.data(), 1.0, xt);
  rep.evaluations = 1;
  if (!evaluate(xt, gt, Et, gtnorm)) {
    rep.outcome = Outcome::NotFinite;
    rep.nonfinite = as.locate_nonfinite(xt);
    return;
  }
  const double e_prev = E;
  accept();
  rep.energy_trace.append(E);
  rep.decreasing = E < e_prev;
  rep.outcome = Outcome::Converged;
  rep.converged_by = ConvergedBy::Direct;
}

void Run::local_global(StrategyReport &rep)
{
  if (cs) {
    rep.outcome = Outcome::NotApplicable;
    return;
  }
  bool any_local = false;
  for (const TermKind *kind : as.problem().kinds()) {
    if (!kind->has_energy()) {
      continue;
    }
    if (kind->second_order() == SecondOrder::None || !kind->constant_hessian()) {
      rep.outcome = Outcome::NotApplicable;
      return;
    }
    any_local = any_local || kind->has_local_step();
  }
  if (!any_local) {
    rep.outcome = Outcome::NotApplicable;
    return;
  }
  if (rep.budget.evaluations < 1) {
    rep.outcome = Outcome::BudgetExhausted;
    return;
  }
  /* The global matrix is constant: assembled and factored once. */
  if (!as.hessian(x, false, chunk)) {
    rep.outcome = Outcome::NotFinite;
    rep.nonfinite = as.locate_nonfinite_hessian();
    return;
  }
  Status s = factor(0.0);
  rep.factorizations++;
  rep.linear_status = s;
  if (s != Status::Ok) {
    rep.outcome = outcome_of(s);
    return;
  }
  const double small_rel = opt.convergence.local_global_energy_rel;
  int32_t stalls_in_row = 0;

  /* The local step changes the energy at x itself, so x is evaluated again
   * after it (the first of the budget's evaluations). */
  as.local_step(x, chunk);
  rep.evaluations++;
  double e_prev = E;
  if (!evaluate(x, g, E, gnorm)) {
    rep.outcome = Outcome::NotFinite;
    rep.nonfinite = as.locate_nonfinite(x);
    return;
  }
  residual = gnorm;
  if (finish_iteration(rep, true, e_prev, stalls_in_row, small_rel, false)) {
    return;
  }
  for (;;) {
    if (rep.iterations >= rep.budget.iterations || rep.evaluations >= rep.budget.evaluations) {
      rep.outcome = Outcome::BudgetExhausted;
      return;
    }
    s = solve_neg(g);
    rep.linear_status = s;
    if (s != Status::Ok) {
      rep.outcome = outcome_of(s);
      return;
    }
    rep.iterations++;
    map.apply(x, p.data(), 1.0, xt);
    as.local_step(xt, chunk);
    rep.evaluations++;
    if (!evaluate(xt, gt, Et, gtnorm)) {
      rep.outcome = Outcome::NotFinite;
      rep.nonfinite = as.locate_nonfinite(xt);
      /* Refit the local variables to the iterate that stays. */
      as.local_step(x, chunk);
      return;
    }
    e_prev = E;
    accept();
    if (finish_iteration(rep, true, e_prev, stalls_in_row, small_rel, false)) {
      return;
    }
  }
}

} // namespace detail

ProblemError Solver::prepare(Problem &problem)
{
  builtin_analyzed_ = false;
  prepared_ = assembler_.prepare(problem);
  return prepared_;
}

namespace {

/* Every option, those that change no bit included: a changed one must still
 * take effect. */
bool same_supernodal_options(const SupernodalOptions &a, const SupernodalOptions &b)
{
  const NdOptions &x = a.nd, &y = b.nd;
  return a.pivot_rel == b.pivot_rel && a.pivot_floor_rel == b.pivot_floor_rel &&
         a.ordering == b.ordering && a.auto_nd_min_nnz == b.auto_nd_min_nnz &&
         a.amd.dense_alpha == b.amd.dense_alpha && a.drop_zeros == b.drop_zeros &&
         a.max_threads == b.max_threads && a.task_min_work == b.task_min_work &&
         a.chunk_min_work == b.chunk_min_work && a.chunk_columns == b.chunk_columns &&
         a.kernel == b.kernel && x.leaf_size == y.leaf_size &&
         x.min_balance == y.min_balance && x.refine_passes == y.refine_passes &&
         x.coarsen_to == y.coarsen_to && x.initial_tries == y.initial_tries &&
         x.trials == y.trials && x.trial_div == y.trial_div &&
         x.dense_alpha == y.dense_alpha && x.amd.dense_alpha == y.amd.dense_alpha &&
         x.max_threads == y.max_threads && x.parallel_min == y.parallel_min;
}

} // namespace

SolveReport Solver::solve(util::span<double> x, const SolveOptions &options)
{
  using Clock = std::chrono::steady_clock;
  const Clock::time_point t_solve = Clock::now();
  auto seconds_since = [](Clock::time_point t0) {
    return std::chrono::duration<double>(Clock::now() - t0).count();
  };

  SolveReport report;
  report.problem_error = prepared_;
  if (prepared_ != ProblemError::None || int64_t(x.size()) != assembler_.map().scalars() ||
      options.determinism != Determinism::Strict || options.chunk < 1)
  {
    report.outcome = Outcome::InvalidInput;
    return report;
  }

  LinearSolver *lin = options.linear_solver;
  bool external_analyzed = false;
  bool *analyzed = &external_analyzed;
  if (!lin) {
    if (!same_supernodal_options(builtin_.ldlt().options(), options.supernodal)) {
      builtin_ = SupernodalSolver(options.supernodal);
      builtin_analyzed_ = false;
    }
    lin = &builtin_;
    analyzed = &builtin_analyzed_;
  }

  detail::Run run(assembler_, options, *lin, *analyzed);
  const int32_t ns = run.ns;
  for (int32_t s = 0; s < ns; s++) {
    run.x[s] = x[s];
  }
  run.map.recompute_dependents(run.x);
  auto write_back = [&]() {
    for (int32_t s = 0; s < ns; s++) {
      x[s] = run.x[s];
    }
  };

  report.evaluations = 1;
  const bool finite = run.evaluate(run.x, run.g, run.E, run.gnorm);
  if (run.cs) {
    run.cs->violation(run.x, run.l1, run.linf);
  }
  run.E0 = run.E;
  run.g0 = run.gnorm;
  run.residual = run.gnorm;
  report.energy_first = run.E;
  report.residual_first = run.gnorm;
  if (!finite || (run.cs && !std::isfinite(run.l1))) {
    report.outcome = Outcome::NotFinite;
    report.nonfinite = assembler_.locate_nonfinite(run.x);
    report.energy = run.E;
    report.residual = run.gnorm;
    StrategyReport rep;
    rep.outcome = Outcome::NotRun;
    for (const StrategySpec &spec : options.strategies) {
      rep.kind = spec.kind;
      rep.budget = spec.budget;
      report.strategies.append(rep);
    }
    write_back();
    report.seconds = seconds_since(t_solve);
    return report;
  }

  bool done = false;
  for (int32_t i = 0; i < int32_t(options.strategies.size()); i++) {
    const StrategySpec &spec = options.strategies[i];
    StrategyReport rep;
    rep.kind = spec.kind;
    rep.budget = spec.budget;
    if (done) {
      report.strategies.append(rep);
      continue;
    }
    const Clock::time_point t0 = Clock::now();
    rep.energy_start = run.E;
    rep.energy_trace.append(run.E);
    /* With a constraint set the SQP step judges convergence itself (it needs
     * the multipliers); without one, a start that already passes the floor or
     * gradient test converges with no iteration. */
    const ConvergedBy at_start = run.cs ? ConvergedBy::None : run.converged_at_start();
    if (at_start != ConvergedBy::None) {
      rep.outcome = Outcome::Converged;
      rep.converged_by = at_start;
    }
    else {
      switch (spec.kind) {
        case StrategyKind::Direct:
          run.direct(rep);
          break;
        case StrategyKind::LocalGlobal:
          run.local_global(rep);
          break;
        case StrategyKind::Newton:
          if (run.cs) {
            run.newton_sqp(rep);
          }
          else {
            run.newton(rep);
          }
          break;
        case StrategyKind::Lbfgs:
          run.lbfgs(rep);
          break;
        case StrategyKind::GradientDescent:
          run.gradient_descent(rep);
          break;
      }
    }
    rep.energy_end = run.E;
    rep.residual = run.residual;
    rep.violation = run.linf;
    rep.seconds = seconds_since(t0);
    report.iterations += rep.iterations;
    report.evaluations += rep.evaluations;
    report.strategy = i;
    report.outcome = rep.outcome;
    report.converged_by = rep.converged_by;
    done = rep.outcome == Outcome::Converged || rep.outcome == Outcome::InvalidInput;
    report.strategies.append(rep);
  }
  if (run.cs) {
    report.residual_first = run.g0;
  }
  report.energy = run.E;
  report.residual = run.residual;
  report.violation = run.linf;
  write_back();
  report.seconds = seconds_since(t_solve);
  return report;
}

} // namespace litestl::solve
