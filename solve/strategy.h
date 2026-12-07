#pragma once

/* The solver core's strategies, their options and their report, and Solver,
 * which runs them in order with escalation. See documentation/solve.md,
 * "The solver core".
 *
 *   solve::Problem problem(blocks, 2);
 *   problem.add_kind(&my_kind);  problem.fix_block(pin);
 *   solve::Solver solver;
 *   solver.prepare(problem);                    // pattern, once
 *   solve::SolveOptions opt;
 *   opt.strategies = {{StrategyKind::Newton, {100, 400}},
 *                     {StrategyKind::Lbfgs, {500, 1000}}};
 *   solve::SolveReport report = solver.solve(x, opt);
 */

#include "assemble.h"
#include "line_search.h"
#include "linear_solver.h"
#include "problem.h"
#include "supernodal.h"

#include "../util/span.h"
#include "../util/vector.h"

#include <cstdint>

namespace litestl::solve {

enum class StrategyKind : uint8_t {
  /** One factorization and solve, for energies quadratic in x. */
  Direct,
  /** Kinds fit their local variables, then one solve with a constant matrix. */
  LocalGlobal,
  /** Newton or Gauss–Newton (whichever form each kind has), with
   * Levenberg–Marquardt damping; SQP through the constraint set if any. */
  Newton,
  Lbfgs,
  GradientDescent,
};

const char *strategy_name(StrategyKind k);

/** Iterations and evaluations; never time. An evaluation is one energy and
 * gradient evaluation at a point, and each line-search trial is one. The
 * point a strategy starts from was evaluated before it (by the solve, or by
 * the strategy before it) and isn't charged to it. */
struct Budget {
  int32_t iterations = 0;
  int32_t evaluations = 0;
};

struct StrategySpec {
  StrategyKind kind = StrategyKind::Newton;
  Budget budget;
};

enum class Outcome : uint8_t {
  Converged,
  /** stall_iterations iterations in a row without an energy decrease. */
  Stalled,
  /** An iteration or evaluation budget ran out. */
  BudgetExhausted,
  /** A value (energy, gradient, Hessian, step) isn't finite. */
  NotFinite,
  /** The linear solver failed (singular or indefinite after any damping). */
  FactorizationFailed,
  /** The strategy doesn't apply to the problem (see Solver::solve). */
  NotApplicable,
  /** Bad options or a problem that failed to prepare. */
  InvalidInput,
  /** Not reached: an earlier strategy converged, or no strategy ran. */
  NotRun,
};

const char *outcome_name(Outcome o);

enum class ConvergedBy : uint8_t {
  None,
  /** The direct strategy's solve. */
  Direct,
  /** E <= energy_floor_rel · E₀ (exact problems reach 0), or E <=
   * energy_floor_abs. */
  EnergyFloor,
  /** ‖g‖∞ <= grad_rel · ‖g₀‖∞, or ‖g‖∞ <= grad_floor_abs. */
  Gradient,
  /** A decrease of at most energy_rel of the previous |E|, with
   * ‖g‖∞ <= grad_stall_rel · ‖g₀‖∞ (local/global: at most
   * local_global_energy_rel, with no gradient condition). */
  SmallDecrease,
};

const char *converged_by_name(ConvergedBy c);

/** Strict: bit-identical on every platform and thread count. Relaxed is not
 * built (UberTopo's plan §15 item 24); asking for it is InvalidInput. */
enum class Determinism : uint8_t {
  Strict,
  Relaxed,
};

/** The convergence tests, checked after each iteration in this order:
 *  1. a value that isn't finite ends the strategy (NotFinite);
 *  2. E <= energy_floor_rel · E₀, or E <= energy_floor_abs;
 *  3. ‖g‖∞ <= grad_rel · ‖g₀‖∞, or ‖g‖∞ <= grad_floor_abs;
 *  4. E decreased, by at most energy_rel times the previous |E|, and
 *     ‖g‖∞ <= grad_stall_rel · ‖g₀‖∞;
 *  5. an iteration without a decrease is a stall, never convergence;
 *     stall_iterations of them in a row end the strategy (Stalled).
 * E₀ and g₀ are the solve's first iterate's. Tests 2 and 3 also run when a
 * strategy starts, so a solve that starts at its minimum takes no iteration. */
struct ConvergenceOptions {
  double energy_floor_rel = 0x1p-80;
  double grad_rel = 0x1p-30;
  /** Absolute floors, off at 0 (the default). The relative tests can't pass
   * when the start is exact apart from rounding: E₀ and g₀ are then rounding
   * noise themselves, which no iteration reduces by 2⁻⁸⁰ or 2⁻³⁰, and the
   * strategy would end Stalled. A caller that knows its energy's scale sets
   * these to the noise level, so such a start converges. With a constraint
   * set they apply to the merit and to max(stationarity, ‖C‖∞). */
  double energy_floor_abs = 0.0;
  double grad_floor_abs = 0.0;
  double energy_rel = 0x1p-40;
  double grad_stall_rel = 0x1p-15;
  /** Local/global's test 4: a decrease of at most this times the previous E. */
  double local_global_energy_rel = 0x1p-20;
  int32_t stall_iterations = 3;
};

/** Levenberg–Marquardt damping of the Newton strategy: it factors
 * H + μ · max|h_ii| · I. μ starts at 0; a failed factorization or a step
 * without a decrease raises it (to `first`, then × `factor`), a decrease
 * lowers it (÷ `factor`, to 0 below `first`). A factorization still failing
 * above `max` ends the strategy (FactorizationFailed). */
struct DampingOptions {
  double first = 0x1p-30;
  double factor = 0x1p5;
  double max = 0x1p10;
};

struct SolveOptions {
  /** Tried in order; a strategy that doesn't converge escalates to the next. */
  util::Vector<StrategySpec, 5> strategies;
  ConvergenceOptions convergence;
  LineSearchOptions line_search;
  DampingOptions damping;
  /** L-BFGS's (s, y) pairs. */
  int32_t lbfgs_history = 8;
  /** Newton asks Hessian kinds for projected (PSD) local Hessians. */
  bool project_hessian = true;
  /** For the built-in SupernodalSolver, used when linear_solver is null. */
  SupernodalOptions supernodal;
  /** A caller's linear solver (not owned), or null for the built-in
   * SupernodalSolver. Pass an LdltSolver for the simplicial factorization. */
  LinearSolver *linear_solver = nullptr;
  Determinism determinism = Determinism::Strict;
  /** Rows, nonzeros and vector entries per task; fixes reductions' bits. */
  int32_t chunk = kDefaultChunk;
};

/** One strategy's trail. */
struct StrategyReport {
  StrategyKind kind = StrategyKind::Newton;
  Budget budget;
  Outcome outcome = Outcome::NotRun;
  ConvergedBy converged_by = ConvergedBy::None;
  int32_t iterations = 0;
  int32_t evaluations = 0;
  int32_t factorizations = 0;
  /** Line-search trials beyond the first, and first steps cut by max_step. */
  int32_t backtracks = 0;
  int32_t steps_capped = 0;
  /** Iterations without a decrease (in all, not in a row). */
  int32_t stalls = 0;
  /** Line-search trials rejected for a non-finite value. */
  int32_t nonfinite_trials = 0;
  /** The last iteration decreased the energy: with BudgetExhausted, the
   * strategy was still making progress when its budget ran out. */
  bool decreasing = false;
  /** The energy (the merit, with a constraint set) at the start, then after
   * each iteration. */
  util::Vector<double> energy_trace;
  double energy_start = 0.0;
  double energy_end = 0.0;
  /** ‖g‖∞ of the reduced gradient at the end (with a constraint set,
   * max(stationarity, ‖C‖∞)). */
  double residual = 0.0;
  /** ‖C‖∞ at the end, with a constraint set. */
  double violation = 0.0;
  /** The damping μ at the end (Newton). */
  double damping = 0.0;
  /** The last linear solver status. */
  Status linear_status = Status::Ok;
  /** Where a non-finite value was found (NotFinite). */
  RowRef nonfinite;
  /** Guard rows already invalid where a step limit was computed (the most seen). */
  int32_t invalid_guard_rows = 0;
  /** Wall time; reported only, it never changes a decision. */
  double seconds = 0.0;
};

struct SolveReport {
  Outcome outcome = Outcome::NotRun;
  ConvergedBy converged_by = ConvergedBy::None;
  ProblemError problem_error = ProblemError::None;
  /** The strategy that ended the solve (its index in the options), or -1. */
  int32_t strategy = -1;
  util::Vector<StrategyReport, 5> strategies;
  /** Totals: the first evaluation plus every strategy's. */
  int32_t iterations = 0;
  int32_t evaluations = 0;
  /** At the solve's first iterate, and at the end. */
  double energy_first = 0.0;
  double residual_first = 0.0;
  double energy = 0.0;
  double residual = 0.0;
  double violation = 0.0;
  /** Where the first iterate's energy or gradient isn't finite (NotFinite
   * before any strategy ran). */
  RowRef nonfinite;
  double seconds = 0.0;

  bool converged() const
  {
    return outcome == Outcome::Converged;
  }
  /** Converged, or ended by its iteration budget while still decreasing. */
  bool converged_or_decreasing() const
  {
    return converged() || (outcome == Outcome::BudgetExhausted && strategy >= 0 &&
                           strategies[strategy].decreasing);
  }
};

/**
 * Runs the strategies of SolveOptions in order on a prepared problem.
 *
 * - **The solve's first iterate** is x with its eliminated scalars recomputed.
 *   Its energy and gradient are evaluated once (E₀, g₀). If they aren't
 *   finite the solve ends NotFinite before any strategy.
 * - **Escalation.** A strategy that ends Stalled, BudgetExhausted, NotFinite,
 *   FactorizationFailed or NotApplicable hands its last finite iterate to the
 *   next. The solve's outcome is the last strategy's; x holds the last finite
 *   iterate. A line search accepts only a decrease, so that is the lowest
 *   energy seen, except after a local/global round that didn't decrease it
 *   (local/global accepts every round, and counts such a round as a stall).
 * - **Applicability.** Direct needs every kind's Hessian constant; local/global
 *   also needs a kind with a local step; Newton needs a second-order form in
 *   every kind with an energy. A problem with a constraint set takes Newton
 *   only (as SQP).
 */
class Solver {
public:
  Solver() = default;
  Solver(const Solver &) = delete;
  Solver &operator=(const Solver &) = delete;

  /** Builds the variable map, the pattern and the buffers. The problem's
   * kinds may change their values (weights, targets, enabled flags) between
   * solves, but not their rows or blocks, without a new prepare. */
  ProblemError prepare(Problem &problem);

  /** Solves in place; x holds every scalar (Problem::scalars()). */
  SolveReport solve(util::span<double> x, const SolveOptions &options);

  Assembler &assembler()
  {
    return assembler_;
  }
  const Assembler &assembler() const
  {
    return assembler_;
  }

private:
  Assembler assembler_;
  ProblemError prepared_ = ProblemError::BadSize;
  SupernodalSolver builtin_;
  bool builtin_analyzed_ = false;
};

} // namespace litestl::solve
