#pragma once

/* Deterministic evaluation and assembly for the solver core: energies by
 * fixed-chunk reductions, gradients and Hessians by gathers over fixed
 * contribution lists, step limits, local steps, and the vector reductions the
 * strategies use. See documentation/solve.md, "Deterministic assembly". */

#include "pattern.h"
#include "problem.h"
#include "terms.h"

#include "../util/span.h"
#include "../util/vector.h"

#include <cstdint>

namespace litestl::solve {

/** The default chunk of rows, nonzeros or vector entries a task handles. It is
 * part of what fixes the bits of a reduction: change it and sums regroup. */
inline constexpr int32_t kDefaultChunk = 4096;

/** A kind and a row of it; kind -1 when there is none. */
struct RowRef {
  int32_t kind = -1;
  int32_t row = -1;
};

/**
 * Evaluates a prepared problem. Every result is bit-identical for any thread
 * count, because:
 * - rows are split into chunks of `chunk` rows, a constant, never derived from
 *   the hardware; each chunk sums its rows in row order, and the chunks' sums
 *   are combined in chunk order on the calling thread (task::parallel_reduce);
 * - kinds are combined in the order they were added;
 * - gradients and Hessians go through per-row slots and then the Pattern's
 *   fixed gather lists, so no sum depends on which thread wrote what.
 */
class Assembler {
public:
  ProblemError prepare(Problem &problem);

  Problem &problem() const
  {
    return *problem_;
  }
  const VariableMap &map() const
  {
    return map_;
  }
  const Pattern &pattern() const
  {
    return pattern_;
  }
  /** The reduced size. */
  int32_t size() const
  {
    return map_.size();
  }

  /** The energy at the full variables x. */
  double energy(const double *x, int32_t chunk) const;
  /** The energy, and the reduced gradient into g (size()). */
  double energy_gradient(const double *x, double *g, int32_t chunk);
  /**
   * Assembles the reduced Hessian at x into values() (Pattern's upper
   * triangle): each kind's local Hessians (projected when `project` and the
   * kind supports it), then the gathers. Returns false if a value isn't
   * finite.
   */
  bool hessian(const double *x, bool project, int32_t chunk);
  util::span<const double> values() const
  {
    return {values_.data(), values_.size()};
  }
  CsrView matrix() const
  {
    return pattern_.view(values_.data());
  }

  /** The smallest step limit of every kind's rows along the full step dx. */
  StepLimit max_step(const double *x, const double *dx, int32_t chunk) const;
  /** Every kind's local step at x. */
  void local_step(const double *x, int32_t chunk);

  /** The first row (kind order, then row order) whose energy or gradient at x
   * isn't finite. Serial; for reports. */
  RowRef locate_nonfinite(const double *x) const;
  /** The first row whose local Hessian, from the last hessian(), isn't finite. */
  RowRef locate_nonfinite_hessian() const;

private:
  Problem *problem_ = nullptr;
  VariableMap map_;
  Pattern pattern_;
  util::Vector<double> gbuf_, hbuf_, values_;
};

/** Σ a[i] · b[i] by fixed chunks, combined in chunk order. */
double dot(const double *a, const double *b, int32_t n, int32_t chunk);
/** max |a[i]|, or +∞ if any entry isn't finite. */
double max_abs(const double *a, int32_t n, int32_t chunk);

} // namespace litestl::solve
