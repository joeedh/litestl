#pragma once

/* Armijo backtracking for the solver core's strategies. See
 * documentation/solve.md, "Line search". */

#include "../util/function.h"

#include <cstdint>

namespace litestl::solve {

struct LineSearchOptions {
  /** Sufficient decrease: φ(t) <= φ(0) + armijo · t · φ'(0). */
  double armijo = 0x1p-13;
  /** The step's factor per backtrack. */
  double backtrack = 0.5;
  /** Backtracks after the first trial, so at most max_backtracks + 1 trials. */
  int32_t max_backtracks = 30;
  /** The first step is at most this times the smallest row max_step. */
  double first_step_of_max_step = 0.8;
};

struct LineSearchResult {
  bool accepted = false;
  /** The accepted step, and φ there. */
  double t = 0.0;
  double value = 0.0;
  /** The first trial step, and whether the step limit cut it. */
  double first_t = 0.0;
  bool capped = false;
  /** Trials evaluated; each is one evaluation of the budget. */
  int32_t evaluations = 0;
  /** Trials whose value wasn't finite (rejected, like any other failure). */
  int32_t nonfinite = 0;
  /** The evaluation budget ran out before a step was accepted. */
  bool out_of_budget = false;
};

/**
 * Backtracks from min(t_natural, first_step_of_max_step · t_limit) until a
 * trial both decreases φ (strictly) and meets Armijo's condition, halving the
 * step up to max_backtracks times. `phi(t)` evaluates the trial and returns
 * its value; a non-finite value rejects the trial. The last call to phi is at
 * the accepted step, so a caller can keep what phi computed there.
 *
 * Nothing is tried when slope >= 0 (no descent) or the first step isn't
 * positive. Every trial stays below the step limit, so a guard row never
 * becomes invalid along an accepted step.
 */
LineSearchResult armijo_backtrack(double phi0,
                                  double slope,
                                  double t_natural,
                                  double t_limit,
                                  int32_t max_evaluations,
                                  const LineSearchOptions &options,
                                  util::function_ref<double(double)> phi);

} // namespace litestl::solve
