#pragma once

/* The solver core's problem: variables in blocks, fixed variables, linear
 * equalities that eliminate variables, term kinds and an optional constraint
 * set. VariableMap maps the full variables to the reduced (free) ones that the
 * strategies solve for. See documentation/solve.md, "The solver core". */

#include "csr.h"
#include "ldlt.h"

#include "../util/span.h"
#include "../util/vector.h"

#include <cstdint>

namespace litestl::solve {

class TermKind;
class ConstraintSet;
class VariableMap;

/** coef · x[scalar], one term of a linear equality's right-hand side. */
struct LinearTerm {
  int32_t scalar = 0;
  double coef = 0.0;
};

enum class ProblemError : uint8_t {
  None,
  /** blocks < 0, block_dim < 1, or blocks · block_dim > INT32_MAX. */
  BadSize,
  /** A fixed scalar, an equality's scalar or a row's block out of range. */
  OutOfRange,
  /** An equality's dependent scalar is fixed. */
  FixedDependent,
  /** Two equalities eliminate the same scalar. */
  DuplicateDependent,
  /** An equality's right-hand side names a scalar another equality eliminates. */
  ChainedDependent,
  /** A kind's block dimension isn't the problem's. */
  KindDimMismatch,
  /** The pattern or the per-row buffers would exceed INT32_MAX entries. */
  TooLarge,
};

const char *problem_error_name(ProblemError e);

/**
 * The variables are a vector x of `blocks` blocks of `block_dim` scalars
 * (scalar s = block · block_dim + component), and the energy is the sum of the
 * term kinds' rows.
 *
 * - **Fixed** scalars keep the value x holds when the solve starts (pins).
 * - **Linear equalities** x[dependent] = constant + Σ coef · x[scalar] are
 *   eliminated, not solved through a KKT system, so the reduced systems stay
 *   symmetric positive definite. The caller picks the dependent scalar. The
 *   right-hand side may name free and fixed scalars, but not eliminated ones.
 * - **Kinds** and the constraint set are not owned and must outlive every
 *   Solver prepared from this problem. Kinds are evaluated in the order they
 *   were added, which is part of what fixes the result's bits.
 *
 * Errors are reported by Solver::prepare (ProblemError), not here.
 */
class Problem {
public:
  Problem(int32_t blocks, int32_t block_dim);

  int32_t blocks() const
  {
    return blocks_;
  }
  int32_t block_dim() const
  {
    return dim_;
  }
  int64_t scalars() const
  {
    return int64_t(blocks_) * dim_;
  }

  void fix(int32_t scalar);
  void fix_block(int32_t block);
  bool is_fixed(int32_t scalar) const;

  void add_equality(int32_t dependent, util::span<const LinearTerm> terms, double constant);
  int32_t equalities() const
  {
    return int32_t(eq_dependent_.size());
  }

  void add_kind(TermKind *kind);
  util::span<TermKind *const> kinds() const
  {
    return {kinds_.data(), kinds_.size()};
  }

  /** Nonlinear equalities, solved by the Newton strategy through the set's own
   * linear solver (ABF++'s elimination). Other strategies don't apply to a
   * problem that has one. */
  void set_constraints(ConstraintSet *set)
  {
    constraints_ = set;
  }
  ConstraintSet *constraints() const
  {
    return constraints_;
  }

private:
  friend class VariableMap;

  int32_t blocks_ = 0;
  int32_t dim_ = 1;
  bool bad_size_ = false;
  util::Vector<uint8_t> fixed_;
  /* Fixed scalars out of range, recorded for prepare to report. */
  bool fixed_out_of_range_ = false;

  util::Vector<int32_t> eq_dependent_;
  util::Vector<int32_t> eq_ptr_;
  util::Vector<LinearTerm> eq_terms_;
  util::Vector<double> eq_constant_;

  util::Vector<TermKind *> kinds_;
  ConstraintSet *constraints_ = nullptr;
};

/**
 * The reduced variables: the free scalars, numbered in scalar order. Fixed
 * scalars have no reduced index, and an eliminated scalar expands into the
 * reduced indices of its equality's free scalars.
 */
class VariableMap {
public:
  ProblemError build(const Problem &problem);

  int64_t scalars() const
  {
    return int64_t(role_.size());
  }
  /** The reduced size n. */
  int32_t size() const
  {
    return int32_t(free_.size());
  }
  /** The scalar of reduced variable r. */
  int32_t free_scalar(int32_t r) const
  {
    return free_[r];
  }
  /** r >= 0 for a free scalar, kFixed, or kDependent. */
  int32_t role(int32_t scalar) const
  {
    return role_[scalar] >= 0 ? role_[scalar] : (role_[scalar] == kFixed ? kFixed : kDependent);
  }
  static constexpr int32_t kFixed = -1;
  static constexpr int32_t kDependent = -2;

  /** The reduced indices and coefficients scalar s expands into: one entry of
   * coefficient 1 for a free scalar, none for a fixed one. */
  util::span<const int32_t> expansion_index(int32_t s) const
  {
    return {exp_index_.data() + exp_ptr_[s], size_t(exp_ptr_[s + 1] - exp_ptr_[s])};
  }
  util::span<const double> expansion_coef(int32_t s) const
  {
    return {exp_coef_.data() + exp_ptr_[s], size_t(exp_ptr_[s + 1] - exp_ptr_[s])};
  }
  /** True when every expansion coefficient is 1 (no equalities). */
  bool unit_coefficients() const
  {
    return unit_;
  }

  /** z[r] = x[free_scalar(r)]. */
  void gather(const double *x, double *z) const;
  /** out = x + t · p on the free scalars, x's values on the fixed ones, and
   * each eliminated scalar recomputed from its equality. out may alias x. */
  void apply(const double *x, const double *p, double t, double *out) const;
  /** Recomputes the eliminated scalars of x from their equalities. */
  void recompute_dependents(double *x) const;
  /** The full step dx of a reduced step p: p on the free scalars, 0 on the
   * fixed ones, Σ coef · p on the eliminated ones. */
  void expand(const double *p, double *dx) const;

private:
  /* role_: r >= 0 free, -1 fixed, -2 - e eliminated by equality e. */
  util::Vector<int32_t> role_;
  util::Vector<int32_t> free_;
  util::Vector<int32_t> exp_ptr_;
  util::Vector<int32_t> exp_index_;
  util::Vector<double> exp_coef_;
  bool unit_ = true;

  /* The equalities, in the order added. */
  util::Vector<int32_t> eq_dependent_;
  util::Vector<int32_t> eq_ptr_;
  util::Vector<LinearTerm> eq_terms_;
  util::Vector<double> eq_constant_;
};

/** What the Newton strategy gives a constraint set at each iteration. */
struct ConstraintStepInput {
  /** The full variables. */
  const double *x = nullptr;
  const VariableMap *map = nullptr;
  /** The energy's Hessian (projected or Gauss–Newton), reduced, Upper storage. */
  CsrView hessian;
  /** The energy's reduced gradient. */
  const double *gradient = nullptr;
};

struct ConstraintStepResult {
  /** Ok, or the status of the set's linear solver (escalates the strategy). */
  Status status = Status::Ok;
  /** ‖λ‖∞ of the new multiplier estimate; the merit's penalty follows it. */
  double multiplier_max = 0.0;
  /** ‖g + Jᵀλ‖∞ over the reduced variables, at x with the new multipliers. */
  double stationarity = 0.0;
  int32_t factorizations = 0;
  /** Retries with a regularized matrix (the Ldlt shift hook). */
  int32_t regularizations = 0;
};

/**
 * Nonlinear equalities C(x) = 0, linearized at each Newton step. The set owns
 * its multipliers and its linear solver: step() computes the SQP step p that
 * minimizes ½ pᵀHp + gᵀp subject to C(x) + J(x) p = 0, by whatever
 * elimination suits it (ABF++'s, for UV angles). A singular reduced matrix is
 * the set's to regularize, through Ldlt::factorize's shift.
 *
 * The strategy runs an Armijo line search on the ℓ1 merit
 * φ(x) = E(x) + ν ‖C(x)‖₁, with ν ≥ 2 ‖λ‖∞ and never decreasing within a
 * strategy, and judges convergence on φ and on max(stationarity, ‖C‖∞).
 *
 * Both calls must be deterministic: the same bits for the same input.
 */
class ConstraintSet {
public:
  virtual ~ConstraintSet() = default;
  virtual const char *name() const = 0;
  virtual int32_t count() const = 0;
  /** ‖C(x)‖₁ and ‖C(x)‖∞ at the full variables x. */
  virtual void violation(const double *x, double &l1, double &linf) const = 0;
  /** The step, into p (the reduced size). On a failed status p is ignored. */
  virtual ConstraintStepResult step(const ConstraintStepInput &in, util::span<double> p) = 0;
};

} // namespace litestl::solve
