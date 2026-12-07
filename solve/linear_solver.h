#pragma once

/* The linear-solver interface the strategies factor through, and its strict
 * implementations: over SupernodalLdlt (Solver's default) and over Ldlt. A
 * Relaxed backend (Eigen's vectorized LDLᵀ, which UberTopo's plan defers)
 * would be another LinearSolver. */

#include "csr.h"
#include "ldlt.h"
#include "supernodal.h"

#include "../util/span.h"

namespace litestl::solve {

class LinearSolver {
public:
  virtual ~LinearSolver() = default;
  virtual const char *name() const = 0;
  /** The symbolic analysis of a pattern; once per pattern. */
  virtual Status analyze(const CsrView &a) = 0;
  /** Factors A + shift_rel · max|a_ii| · I (the regularization and damping
   * hook). Needs a successful analyze of A's pattern. */
  virtual Status factorize(const CsrView &a, double shift_rel) = 0;
  /** Solves with the last factorization; x is zeroed on failure. */
  virtual Status solve(util::span<const double> b, util::span<double> x) const = 0;
};

/** W9a's simplicial LDLᵀ with AMD, serial. Pass it as
 * SolveOptions::linear_solver; Solver's default is SupernodalSolver. */
class LdltSolver final : public LinearSolver {
public:
  explicit LdltSolver(const LdltOptions &options = {}) : ldlt_(options) {}

  const char *name() const override
  {
    return "ldlt";
  }
  Status analyze(const CsrView &a) override
  {
    return ldlt_.analyze(a);
  }
  Status factorize(const CsrView &a, double shift_rel) override
  {
    return ldlt_.factorize(a, shift_rel);
  }
  Status solve(util::span<const double> b, util::span<double> x) const override
  {
    return ldlt_.solve(b, x, 1);
  }
  const Ldlt &ldlt() const
  {
    return ldlt_;
  }

private:
  Ldlt ldlt_;
};

/** The supernodal multifrontal LDLᵀ (supernodal.h), Solver's default: the
 * same statuses as LdltSolver, and bits that don't depend on the thread count
 * or the kernel. */
class SupernodalSolver final : public LinearSolver {
public:
  explicit SupernodalSolver(const SupernodalOptions &options = {}) : ldlt_(options) {}

  const char *name() const override
  {
    return "supernodal";
  }
  Status analyze(const CsrView &a) override
  {
    return ldlt_.analyze(a);
  }
  Status factorize(const CsrView &a, double shift_rel) override
  {
    return ldlt_.factorize(a, shift_rel);
  }
  Status solve(util::span<const double> b, util::span<double> x) const override
  {
    return ldlt_.solve(b, x, 1);
  }
  const SupernodalLdlt &ldlt() const
  {
    return ldlt_;
  }

private:
  SupernodalLdlt ldlt_;
};

} // namespace litestl::solve
