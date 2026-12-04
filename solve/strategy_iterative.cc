/* The iterative strategies: Newton / Gauss–Newton with Levenberg–Marquardt
 * damping, its SQP form for a constraint set, L-BFGS and gradient descent. */

#include "strategy_run.h"

#include <cmath>

namespace litestl::solve::detail {

namespace {

bool needs_second_order(const Problem &problem)
{
  for (const TermKind *kind : problem.kinds()) {
    if (kind->has_energy() && kind->second_order() == SecondOrder::None) {
      return false;
    }
  }
  return true;
}

bool out_of_budget(const StrategyReport &rep)
{
  return rep.iterations >= rep.budget.iterations || rep.evaluations >= rep.budget.evaluations;
}

} // namespace

void Run::newton(StrategyReport &rep)
{
  if (!needs_second_order(as.problem())) {
    rep.outcome = Outcome::NotApplicable;
    return;
  }
  const DampingOptions &d = opt.damping;
  auto raise = [&](double mu) { return mu == 0.0 ? d.first : mu * d.factor; };
  double mu = 0.0;
  int32_t stalls_in_row = 0;
  for (;;) {
    if (out_of_budget(rep)) {
      rep.outcome = Outcome::BudgetExhausted;
      return;
    }
    if (!as.hessian(x, opt.project_hessian, chunk)) {
      rep.outcome = Outcome::NotFinite;
      rep.nonfinite = as.locate_nonfinite_hessian();
      return;
    }
    Status s;
    for (;;) {
      s = factor(mu);
      rep.factorizations++;
      if (s == Status::Ok || s == Status::NotFinite || s == Status::InvalidInput) {
        break;
      }
      const double next = raise(mu);
      if (next > d.max) {
        break;
      }
      mu = next;
    }
    if (s == Status::Ok) {
      s = solve_neg(g);
    }
    rep.linear_status = s;
    rep.damping = mu;
    if (s != Status::Ok) {
      rep.outcome = outcome_of(s);
      return;
    }
    rep.iterations++;
    const double slope = dot(g, p.data(), n, chunk);
    const double e_prev = E;
    LineSearchResult r;
    if (slope < 0.0) {
      r = search(rep, E, slope, 1.0, 0.0);
    }
    if (r.out_of_budget) {
      rep.energy_trace.append(E);
      rep.decreasing = false;
      rep.outcome = Outcome::BudgetExhausted;
      return;
    }
    if (r.accepted) {
      accept();
      mu = mu / d.factor < d.first ? 0.0 : mu / d.factor;
    }
    else {
      mu = raise(mu) < d.max ? raise(mu) : d.max;
    }
    rep.damping = mu;
    if (finish_iteration(rep, r.accepted, e_prev, stalls_in_row, opt.convergence.energy_rel, true)) {
      return;
    }
  }
}

void Run::newton_sqp(StrategyReport &rep)
{
  if (!needs_second_order(as.problem())) {
    rep.outcome = Outcome::NotApplicable;
    return;
  }
  const ConvergenceOptions &c = opt.convergence;
  double nu = 0.0;
  int32_t stalls_in_row = 0;
  bool last_decreased = false;
  double last_prev = 0.0, last_drop = 0.0;
  for (;;) {
    if (!as.hessian(x, opt.project_hessian, chunk)) {
      rep.outcome = Outcome::NotFinite;
      rep.nonfinite = as.locate_nonfinite_hessian();
      return;
    }
    ConstraintStepInput in;
    in.x = x;
    in.map = &map;
    in.hessian = as.matrix();
    in.gradient = g;
    const ConstraintStepResult res = cs->step(in, {p.data(), size_t(n)});
    rep.factorizations += res.factorizations;
    rep.linear_status = res.status;
    if (res.status != Status::Ok) {
      rep.outcome = outcome_of(res.status);
      return;
    }
    const double resid = res.stationarity > linf ? res.stationarity : linf;
    if (!std::isfinite(max_abs(p.data(), n, chunk)) || !std::isfinite(resid) ||
        !std::isfinite(res.multiplier_max))
    {
      rep.outcome = Outcome::NotFinite;
      return;
    }
    residual = resid;
    if (2.0 * res.multiplier_max > nu) {
      nu = 2.0 * res.multiplier_max;
    }
    const double phi = E + nu * l1;
    if (!sqp_reference_set) {
      sqp_reference_set = true;
      g0 = resid;
      merit0 = phi;
    }
    /* The tests at x, in order: the floor, the KKT residual, then the last
     * step's decrease. */
    if (merit0 >= 0.0 && phi <= c.energy_floor_rel * merit0) {
      rep.outcome = Outcome::Converged;
      rep.converged_by = ConvergedBy::EnergyFloor;
      return;
    }
    if (resid <= c.grad_rel * g0) {
      rep.outcome = Outcome::Converged;
      rep.converged_by = ConvergedBy::Gradient;
      return;
    }
    if (last_decreased && last_drop <= c.energy_rel * std::fabs(last_prev) &&
        resid <= c.grad_stall_rel * g0)
    {
      rep.outcome = Outcome::Converged;
      rep.converged_by = ConvergedBy::SmallDecrease;
      return;
    }
    if (out_of_budget(rep)) {
      rep.outcome = Outcome::BudgetExhausted;
      return;
    }
    rep.iterations++;
    const double slope = dot(g, p.data(), n, chunk) - nu * l1;
    LineSearchResult r;
    if (slope < 0.0) {
      r = search(rep, phi, slope, 1.0, nu);
    }
    if (r.out_of_budget) {
      rep.energy_trace.append(phi);
      rep.decreasing = false;
      rep.outcome = Outcome::BudgetExhausted;
      return;
    }
    if (r.accepted) {
      accept();
      residual = resid;
      last_decreased = true;
      last_prev = phi;
      last_drop = phi - r.value;
      stalls_in_row = 0;
      rep.decreasing = true;
      rep.energy_trace.append(r.value);
      continue;
    }
    last_decreased = false;
    rep.decreasing = false;
    rep.energy_trace.append(phi);
    rep.stalls++;
    if (++stalls_in_row >= c.stall_iterations) {
      rep.outcome = Outcome::Stalled;
      return;
    }
  }
}

void Run::lbfgs(StrategyReport &rep)
{
  if (cs) {
    rep.outcome = Outcome::NotApplicable;
    return;
  }
  const int32_t m = opt.lbfgs_history > 0 ? opt.lbfgs_history : 0;
  util::Vector<double> S, Y, rho, alpha, s_new, y_new;
  S.reserve_exact(size_t(m) * n);
  S.resize(size_t(m) * n);
  Y.reserve_exact(size_t(m) * n);
  Y.resize(size_t(m) * n);
  rho.resize(size_t(m));
  alpha.resize(size_t(m));
  s_new.reserve_exact(size_t(n));
  s_new.resize(size_t(n));
  y_new.reserve_exact(size_t(n));
  y_new.resize(size_t(n));
  int32_t count = 0, head = 0;
  double gamma = 1.0;
  int32_t stalls_in_row = 0;
  auto slot = [&](int32_t age) { return ((head - 1 - age) % m + m) % m; };

  for (;;) {
    if (out_of_budget(rep)) {
      rep.outcome = Outcome::BudgetExhausted;
      return;
    }
    /* The two-loop recursion; without pairs, a steepest-descent step of
     * max-norm 1. */
    if (count == 0) {
      const double inv = 1.0 / gnorm;
      for (int32_t i = 0; i < n; i++) {
        p[i] = -g[i] * inv;
      }
    }
    else {
      for (int32_t i = 0; i < n; i++) {
        p[i] = g[i];
      }
      for (int32_t age = 0; age < count; age++) {
        const int32_t k = slot(age);
        const double *s = S.data() + size_t(k) * n;
        const double *y = Y.data() + size_t(k) * n;
        alpha[k] = rho[k] * dot(s, p.data(), n, chunk);
        for (int32_t i = 0; i < n; i++) {
          p[i] -= alpha[k] * y[i];
        }
      }
      for (int32_t i = 0; i < n; i++) {
        p[i] *= gamma;
      }
      for (int32_t age = count - 1; age >= 0; age--) {
        const int32_t k = slot(age);
        const double *s = S.data() + size_t(k) * n;
        const double *y = Y.data() + size_t(k) * n;
        const double beta = rho[k] * dot(y, p.data(), n, chunk);
        for (int32_t i = 0; i < n; i++) {
          p[i] += (alpha[k] - beta) * s[i];
        }
      }
      for (int32_t i = 0; i < n; i++) {
        p[i] = -p[i];
      }
    }
    rep.iterations++;
    const double slope = dot(g, p.data(), n, chunk);
    const double e_prev = E;
    LineSearchResult r;
    if (slope < 0.0) {
      r = search(rep, E, slope, 1.0, 0.0);
    }
    if (r.out_of_budget) {
      rep.energy_trace.append(E);
      rep.decreasing = false;
      rep.outcome = Outcome::BudgetExhausted;
      return;
    }
    if (r.accepted) {
      if (m > 0) {
        for (int32_t i = 0; i < n; i++) {
          const int32_t s = map.free_scalar(i);
          s_new[i] = xt[s] - x[s];
          y_new[i] = gt[i] - g[i];
        }
        const double sy = dot(s_new.data(), y_new.data(), n, chunk);
        const double yy = dot(y_new.data(), y_new.data(), n, chunk);
        /* Only pairs of positive curvature keep the inverse Hessian positive
         * definite. */
        if (sy > 0.0 && yy > 0.0 && std::isfinite(sy) && std::isfinite(yy)) {
          double *s = S.data() + size_t(head) * n;
          double *y = Y.data() + size_t(head) * n;
          for (int32_t i = 0; i < n; i++) {
            s[i] = s_new[i];
            y[i] = y_new[i];
          }
          rho[head] = 1.0 / sy;
          gamma = sy / yy;
          head = (head + 1) % m;
          count = count < m ? count + 1 : m;
        }
      }
      accept();
    }
    else {
      count = 0;
    }
    if (finish_iteration(rep, r.accepted, e_prev, stalls_in_row, opt.convergence.energy_rel, true)) {
      return;
    }
  }
}

void Run::gradient_descent(StrategyReport &rep)
{
  if (cs) {
    rep.outcome = Outcome::NotApplicable;
    return;
  }
  double t_last = 0.0;
  int32_t stalls_in_row = 0;
  for (;;) {
    if (out_of_budget(rep)) {
      rep.outcome = Outcome::BudgetExhausted;
      return;
    }
    for (int32_t i = 0; i < n; i++) {
      p[i] = -g[i];
    }
    rep.iterations++;
    const double slope = dot(g, p.data(), n, chunk);
    /* The first step moves no variable by more than 1; later ones start at
     * twice the last accepted step. */
    const double t_natural = t_last > 0.0 ? 2.0 * t_last : 1.0 / gnorm;
    const double e_prev = E;
    LineSearchResult r;
    if (slope < 0.0) {
      r = search(rep, E, slope, t_natural, 0.0);
    }
    if (r.out_of_budget) {
      rep.energy_trace.append(E);
      rep.decreasing = false;
      rep.outcome = Outcome::BudgetExhausted;
      return;
    }
    if (r.accepted) {
      t_last = r.t;
      accept();
    }
    else {
      /* The next search continues below the steps this one tried. */
      double t = r.first_t;
      for (int32_t i = 0; i <= opt.line_search.max_backtracks; i++) {
        t *= opt.line_search.backtrack;
      }
      t_last = 0.5 * t;
    }
    if (finish_iteration(rep, r.accepted, e_prev, stalls_in_row, opt.convergence.energy_rel, true)) {
      return;
    }
  }
}

} // namespace litestl::solve::detail
