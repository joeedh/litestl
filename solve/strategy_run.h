#pragma once

/* Internal to solve/strategy*.cc: the state one solve shares among its
 * strategies, and the steps they have in common. Not part of the API. */

#include "strategy.h"

#include "../util/vector.h"

#include <cstdint>

namespace litestl::solve::detail {

class Run {
public:
  Run(Assembler &as, const SolveOptions &opt, LinearSolver &lin, bool &analyzed);

  /* ---- State ---- */
  Assembler &as;
  const VariableMap &map;
  const SolveOptions &opt;
  LinearSolver &lin;
  ConstraintSet *cs;
  int32_t n;
  int32_t ns;
  int32_t chunk;

  /* The current iterate (full) and its energy and reduced gradient; the trial
   * the line search evaluates. */
  double *x = nullptr;
  double *xt = nullptr;
  double *g = nullptr;
  double *gt = nullptr;
  double E = 0.0, gnorm = 0.0;
  double Et = 0.0, gtnorm = 0.0;
  /* With a constraint set: ‖C‖₁ and ‖C‖∞ at x and at the trial. */
  double l1 = 0.0, linf = 0.0;
  double l1t = 0.0, linft = 0.0;
  /* The solve's first iterate: E₀, ‖g₀‖∞ (or, with a constraint set, the
   * first merit and KKT residual, set by the first SQP step). */
  double E0 = 0.0, g0 = 0.0;
  bool sqp_reference_set = false;
  double merit0 = 0.0;
  /* The residual reported at the end (‖g‖∞, or the KKT residual). */
  double residual = 0.0;

  /* Reduced step and right-hand side, full step. */
  util::Vector<double> p, rhs, dx;

  /** Energy and reduced gradient at xf into gout; false if either isn't finite. */
  bool evaluate(const double *xf, double *gout, double &e, double &gn);
  /** Makes the trial the current iterate. */
  void accept();

  /** Floor and gradient tests (2 and 3) at the current iterate. */
  ConvergedBy converged_at_start() const;
  /** Tests 2–4 after an accepted iteration that went from e_prev to E. */
  ConvergedBy converged_after(double e_prev, double small_rel, bool need_grad) const;

  /** Analyzes the matrix on the first call, then factors with the shift. */
  Status factor(double shift_rel);
  /** p = −H⁻¹ rhs_source, through the last factorization. */
  Status solve_neg(const double *b);

  /** The step limit along p, the line search, and the report's counters.
   * phi evaluates energy + gradient (+ violation · nu) at x + t p. */
  LineSearchResult search(StrategyReport &rep, double phi0, double slope, double t_natural, double nu);

  /** Ends an iteration: records the trace, the stall count and the
   * convergence tests. Returns true when the strategy ends (rep.outcome set). */
  bool finish_iteration(StrategyReport &rep,
                        bool accepted,
                        double e_prev,
                        int32_t &stalls_in_row,
                        double small_rel,
                        bool need_grad);

  /* The strategies. Each sets rep.outcome and leaves x at its last finite
   * iterate. */
  void direct(StrategyReport &rep);
  void local_global(StrategyReport &rep);
  void newton(StrategyReport &rep);
  void newton_sqp(StrategyReport &rep);
  void lbfgs(StrategyReport &rep);
  void gradient_descent(StrategyReport &rep);

private:
  bool &analyzed_;
  util::Vector<double> xa_, xb_, ga_, gb_;
};

Outcome outcome_of(Status s);
/** Convergence tests 2 and 3, relative and absolute. */
bool below_energy_floor(const ConvergenceOptions &c, double e, double e0);
bool below_grad_floor(const ConvergenceOptions &c, double g, double g0);

} // namespace litestl::solve::detail
