#pragma once

/* Term kinds for the solver core: the TermKind interface, the CRTP bases a
 * kind derives from (HessianKind, ResidualKind, GuardKind), a ready-made 2-D
 * flip guard, and the small dense helpers kinds use (quadratic step limits,
 * eigen-projection to positive semi-definite). See documentation/solve.md. */

#include "../util/index_range.h"
#include "../util/span.h"
#include "../util/vector.h"

#include <cmath>
#include <concepts>
#include <cstdint>
#include <limits>

/* Kinds' row code is compiled here, in the consumer's translation unit, so the
 * consumer's flags decide its bits; the solve target adds the strict ones
 * PUBLIC (solve/CMakeLists.txt). */
#if defined(__FAST_MATH__)
#error "solve/terms.h must not be compiled with -ffast-math"
#endif

namespace litestl::solve {

/** The second-order form a kind supplies for Newton and local/global. */
enum class SecondOrder : uint8_t {
  /** None: only L-BFGS and gradient descent apply (or a guard-only kind). */
  None,
  /** A local Hessian, returned as is or projected to positive semi-definite. */
  Hessian,
  /** Residuals r and their Jacobian J: energy ½ w rᵀr, Hessian w JᵀJ. */
  GaussNewton,
};

/** The largest step t along dx that keeps rows valid, and the rows that were
 * invalid already at t = 0 (they set no limit; a guard can't repair a row). */
struct StepLimit {
  double t = std::numeric_limits<double>::infinity();
  int32_t invalid = 0;
};

/** Entries of a packed symmetric n × n matrix (its upper triangle, by rows). */
constexpr int32_t packed_size(int32_t n)
{
  return n * (n + 1) / 2;
}
/** Position of (a, b), a <= b, in the packed upper triangle. */
constexpr int32_t packed_index(int32_t n, int32_t a, int32_t b)
{
  return a * n - a * (a - 1) / 2 + (b - a);
}

/**
 * A kind of term: rows that each read `arity` variable blocks of `dim`
 * scalars and carry a weight. Rows are stored struct-of-arrays: the base
 * holds the block indices, weights and enabled flags, and each kind adds its
 * own columns. The core calls a kind once per chunk of rows (dispatch per
 * kind, never per row), and the kind loops over the chunk on its typed arrays.
 *
 * A kind's outputs are per row, at a fixed stride, so chunks never write the
 * same memory: gradients `arity · dim` doubles a row, Hessians the packed upper
 * triangle of the `arity · dim` square. Weighted and disabled rows are the
 * kind's to handle; the CRTP bases below do it (a disabled row is all zeros
 * and sets no step limit).
 *
 * Calls for disjoint row ranges may run concurrently, so a kind must not
 * write shared state outside its rows (local_step writes its rows' state).
 *
 * Derive from HessianKind, ResidualKind or GuardKind rather than from
 * TermKind directly.
 */
class TermKind {
public:
  virtual ~TermKind() = default;

  virtual const char *name() const = 0;
  virtual SecondOrder second_order() const = 0;
  /** False for guard-only kinds, which contribute only max_step. */
  virtual bool has_energy() const
  {
    return true;
  }
  /** True when the Hessian doesn't depend on x (a linear residual, a
   * quadratic energy): the direct and local/global strategies need it. */
  virtual bool constant_hessian() const
  {
    return false;
  }
  /** True when the kind has per-row local variables that local_step fits
   * (ARAP's rotations); the local/global strategy needs one such kind. */
  virtual bool has_local_step() const
  {
    return false;
  }

  /** Σ over the rows of their weighted energies, added in row order. */
  virtual double energy(util::IndexRange rows, const double *x) const = 0;
  /** As energy(), and writes each row's weighted gradient at g + row · arity · dim. */
  virtual double energy_gradient(util::IndexRange rows, const double *x, double *g) const = 0;
  /** Writes each row's weighted local Hessian, packed upper, at
   * h + row · packed_size(arity · dim). */
  virtual void hessian(util::IndexRange rows, const double *x, bool project, double *h) const = 0;
  /** The step limit along the full step dx over the rows; min of the rows'. */
  virtual StepLimit max_step(util::IndexRange rows, const double *x, const double *dx) const
  {
    (void)rows;
    (void)x;
    (void)dx;
    return {};
  }
  /** Fits the rows' local variables to x (local/global's local step). */
  virtual void local_step(util::IndexRange rows, const double *x)
  {
    (void)rows;
    (void)x;
  }
  /** The first row whose energy or gradient isn't finite, or -1. */
  virtual int32_t first_nonfinite(util::IndexRange rows, const double *x) const = 0;

  int32_t arity() const
  {
    return arity_;
  }
  int32_t dim() const
  {
    return dim_;
  }
  /** arity · dim, the size of a row's local vector. */
  int32_t local_size() const
  {
    return arity_ * dim_;
  }
  int32_t rows() const
  {
    return int32_t(weight_.size());
  }
  util::span<const int32_t> blocks() const
  {
    return {blocks_.data(), blocks_.size()};
  }
  const int32_t *row_blocks(int32_t row) const
  {
    return blocks_.data() + size_t(row) * size_t(arity_);
  }
  double weight(int32_t row) const
  {
    return weight_[row];
  }
  bool enabled(int32_t row) const
  {
    return enabled_[row] != 0;
  }
  void set_weight(int32_t row, double w)
  {
    weight_[row] = w;
  }
  void set_enabled(int32_t row, bool on)
  {
    enabled_[row] = on ? 1 : 0;
  }

protected:
  TermKind(int32_t arity, int32_t dim) : arity_(arity), dim_(dim) {}

  /** Appends a row's blocks and weight; returns the row index. A kind's own
   * add method calls this and appends its own columns. */
  int32_t append_row(const int32_t *blocks, double weight)
  {
    for (int32_t i = 0; i < arity_; i++) {
      blocks_.append(blocks[i]);
    }
    weight_.append(weight);
    enabled_.append(1);
    return int32_t(weight_.size()) - 1;
  }

  util::Vector<int32_t> blocks_;
  util::Vector<double> weight_;
  util::Vector<uint8_t> enabled_;

private:
  int32_t arity_;
  int32_t dim_;
};

namespace detail {

template <int N> inline bool all_finite(const double *v)
{
  for (int i = 0; i < N; i++) {
    if (!std::isfinite(v[i])) {
      return false;
    }
  }
  return true;
}

/* The CRTP base shared by the three kind bases: gathers a row's variables. */
template <typename Derived, int Arity, int Dim> class KindCommon : public TermKind {
public:
  static constexpr int kArity = Arity;
  static constexpr int kDim = Dim;
  static constexpr int kN = Arity * Dim;
  static constexpr int kPacked = kN * (kN + 1) / 2;
  static_assert(Arity >= 1 && Dim >= 1 && kN <= 16, "a row reads at most 16 scalars");

  StepLimit max_step(util::IndexRange rows, const double *x, const double *dx) const override
  {
    StepLimit lim;
    if constexpr (requires(const Derived &d, const double *p, bool &inv) {
                    { d.row_max_step(int32_t(0), p, p, inv) } -> std::convertible_to<double>;
                  })
    {
      double xs[kN], ds[kN];
      for (const int32_t row : rows) {
        if (!this->enabled(row)) {
          continue;
        }
        gather(row, x, xs);
        gather(row, dx, ds);
        bool invalid = false;
        const double t = self().row_max_step(row, xs, ds, invalid);
        if (invalid) {
          lim.invalid++;
        }
        else if (t < lim.t) {
          lim.t = t;
        }
      }
    }
    else {
      (void)rows;
      (void)x;
      (void)dx;
    }
    return lim;
  }

  bool has_local_step() const override
  {
    return requires(Derived &d, const double *p) { d.row_local_step(int32_t(0), p); };
  }

  void local_step(util::IndexRange rows, const double *x) override
  {
    if constexpr (requires(Derived &d, const double *p) { d.row_local_step(int32_t(0), p); }) {
      double xs[kN];
      for (const int32_t row : rows) {
        if (!this->enabled(row)) {
          continue;
        }
        gather(row, x, xs);
        static_cast<Derived &>(*this).row_local_step(row, xs);
      }
    }
    else {
      (void)rows;
      (void)x;
    }
  }

protected:
  KindCommon() : TermKind(Arity, Dim) {}

  const Derived &self() const
  {
    return static_cast<const Derived &>(*this);
  }

  void gather(int32_t row, const double *x, double *xs) const
  {
    const int32_t *b = this->row_blocks(row);
    for (int i = 0; i < Arity; i++) {
      const double *src = x + size_t(b[i]) * Dim;
      for (int c = 0; c < Dim; c++) {
        xs[i * Dim + c] = src[c];
      }
    }
  }

  static void pack(const double *h, double w, double *out)
  {
    int k = 0;
    for (int a = 0; a < kN; a++) {
      for (int b = a; b < kN; b++) {
        out[k++] = w * h[a * kN + b];
      }
    }
  }
};

} // namespace detail

/**
 * A kind with an energy, a gradient and a local Hessian. Derived supplies,
 * for one row and its gathered variables xs (Arity · Dim scalars, block by
 * block), all unweighted:
 *
 *   double row_energy(int32_t row, const double *xs) const;
 *   // writes the gradient, returns the energy (the same bits as row_energy)
 *   double row_gradient(int32_t row, const double *xs, double *g) const;
 *   // the full kN × kN Hessian, row-major; projected to PSD when asked
 *   void row_hessian(int32_t row, const double *xs, bool project, double *h) const;
 *
 * and optionally
 *
 *   double row_max_step(int32_t row, const double *xs, const double *dxs, bool &invalid) const;
 *   void row_local_step(int32_t row, const double *xs);
 *   static constexpr bool kConstantHessian = true;
 *
 * The base applies the row's weight and skips disabled rows.
 */
template <typename Derived, int Arity, int Dim>
class HessianKind : public detail::KindCommon<Derived, Arity, Dim> {
  using Base = detail::KindCommon<Derived, Arity, Dim>;

public:
  using Base::kN;
  using Base::kPacked;

  SecondOrder second_order() const override
  {
    return SecondOrder::Hessian;
  }

  bool constant_hessian() const override
  {
    if constexpr (requires { Derived::kConstantHessian; }) {
      return Derived::kConstantHessian;
    }
    else {
      return false;
    }
  }

  double energy(util::IndexRange rows, const double *x) const override
  {
    double acc = 0.0;
    double xs[kN];
    for (const int32_t row : rows) {
      if (!this->enabled(row)) {
        continue;
      }
      this->gather(row, x, xs);
      acc += this->weight(row) * this->self().row_energy(row, xs);
    }
    return acc;
  }

  double energy_gradient(util::IndexRange rows, const double *x, double *g) const override
  {
    double acc = 0.0;
    double xs[kN], gl[kN];
    for (const int32_t row : rows) {
      double *out = g + size_t(row) * kN;
      if (!this->enabled(row)) {
        for (int a = 0; a < kN; a++) {
          out[a] = 0.0;
        }
        continue;
      }
      this->gather(row, x, xs);
      const double w = this->weight(row);
      const double e = this->self().row_gradient(row, xs, gl);
      for (int a = 0; a < kN; a++) {
        out[a] = w * gl[a];
      }
      acc += w * e;
    }
    return acc;
  }

  void hessian(util::IndexRange rows, const double *x, bool project, double *h) const override
  {
    double xs[kN], hl[kN * kN];
    for (const int32_t row : rows) {
      double *out = h + size_t(row) * kPacked;
      if (!this->enabled(row)) {
        for (int k = 0; k < kPacked; k++) {
          out[k] = 0.0;
        }
        continue;
      }
      this->gather(row, x, xs);
      this->self().row_hessian(row, xs, project, hl);
      this->pack(hl, this->weight(row), out);
    }
  }

  int32_t first_nonfinite(util::IndexRange rows, const double *x) const override
  {
    double xs[kN], gl[kN];
    for (const int32_t row : rows) {
      if (!this->enabled(row)) {
        continue;
      }
      this->gather(row, x, xs);
      const double e = this->self().row_gradient(row, xs, gl);
      if (!std::isfinite(e) || !detail::all_finite<kN>(gl)) {
        return row;
      }
    }
    return -1;
  }
};

/**
 * A kind of M residuals per row: energy ½ w Σ rᵢ², gradient w Jᵀr, and the
 * Gauss–Newton Hessian w JᵀJ (positive semi-definite, so never projected).
 * Derived supplies, unweighted,
 *
 *   // r: M residuals; J: M × kN row-major, or null when only r is wanted
 *   void row_residual(int32_t row, const double *xs, double *r, double *J) const;
 *
 * and optionally row_max_step, row_local_step (which refits targets that r
 * reads) and `static constexpr bool kLinear = true` for residuals linear in x
 * (a constant Jacobian, so a constant Hessian).
 */
template <typename Derived, int Arity, int Dim, int M>
class ResidualKind : public detail::KindCommon<Derived, Arity, Dim> {
  using Base = detail::KindCommon<Derived, Arity, Dim>;
  static_assert(M >= 1 && M <= 16, "at most 16 residuals a row");

public:
  using Base::kN;
  using Base::kPacked;
  static constexpr int kM = M;

  SecondOrder second_order() const override
  {
    return SecondOrder::GaussNewton;
  }

  bool constant_hessian() const override
  {
    if constexpr (requires { Derived::kLinear; }) {
      return Derived::kLinear;
    }
    else {
      return false;
    }
  }

  double energy(util::IndexRange rows, const double *x) const override
  {
    double acc = 0.0;
    double xs[kN], r[M];
    for (const int32_t row : rows) {
      if (!this->enabled(row)) {
        continue;
      }
      this->gather(row, x, xs);
      this->self().row_residual(row, xs, r, nullptr);
      acc += this->weight(row) * half_norm2(r);
    }
    return acc;
  }

  double energy_gradient(util::IndexRange rows, const double *x, double *g) const override
  {
    double acc = 0.0;
    double xs[kN], r[M], J[M * kN];
    for (const int32_t row : rows) {
      double *out = g + size_t(row) * kN;
      if (!this->enabled(row)) {
        for (int a = 0; a < kN; a++) {
          out[a] = 0.0;
        }
        continue;
      }
      this->gather(row, x, xs);
      this->self().row_residual(row, xs, r, J);
      const double w = this->weight(row);
      for (int a = 0; a < kN; a++) {
        double s = 0.0;
        for (int i = 0; i < M; i++) {
          s += J[i * kN + a] * r[i];
        }
        out[a] = w * s;
      }
      acc += w * half_norm2(r);
    }
    return acc;
  }

  void hessian(util::IndexRange rows, const double *x, bool project, double *h) const override
  {
    (void)project;
    double xs[kN], r[M], J[M * kN];
    for (const int32_t row : rows) {
      double *out = h + size_t(row) * kPacked;
      if (!this->enabled(row)) {
        for (int k = 0; k < kPacked; k++) {
          out[k] = 0.0;
        }
        continue;
      }
      this->gather(row, x, xs);
      this->self().row_residual(row, xs, r, J);
      const double w = this->weight(row);
      int k = 0;
      for (int a = 0; a < kN; a++) {
        for (int b = a; b < kN; b++) {
          double s = 0.0;
          for (int i = 0; i < M; i++) {
            s += J[i * kN + a] * J[i * kN + b];
          }
          out[k++] = w * s;
        }
      }
    }
  }

  int32_t first_nonfinite(util::IndexRange rows, const double *x) const override
  {
    double xs[kN], r[M], J[M * kN];
    for (const int32_t row : rows) {
      if (!this->enabled(row)) {
        continue;
      }
      this->gather(row, x, xs);
      this->self().row_residual(row, xs, r, J);
      if (!detail::all_finite<M>(r) || !detail::all_finite<M * kN>(J)) {
        return row;
      }
    }
    return -1;
  }

private:
  static double half_norm2(const double *r)
  {
    double s = 0.0;
    for (int i = 0; i < M; i++) {
      s += r[i] * r[i];
    }
    return 0.5 * s;
  }
};

/**
 * A guard-only kind: no energy, only a step limit. Derived supplies
 *
 *   double row_max_step(int32_t row, const double *xs, const double *dxs, bool &invalid) const;
 */
template <typename Derived, int Arity, int Dim>
class GuardKind : public detail::KindCommon<Derived, Arity, Dim> {
public:
  SecondOrder second_order() const override
  {
    return SecondOrder::None;
  }
  bool has_energy() const override
  {
    return false;
  }
  double energy(util::IndexRange, const double *) const override
  {
    return 0.0;
  }
  double energy_gradient(util::IndexRange, const double *, double *) const override
  {
    return 0.0;
  }
  void hessian(util::IndexRange, const double *, bool, double *) const override {}
  int32_t first_nonfinite(util::IndexRange, const double *) const override
  {
    return -1;
  }
};

/**
 * The smallest t > 0 with a t² + b t + c = 0, for c > 0 (a quantity that is
 * positive now), or +∞ when it stays positive for every t > 0. Uses the
 * cancellation-free form of the roots; only + − × ÷ and sqrt, so its bits are
 * the same everywhere.
 */
double smallest_positive_root(double a, double b, double c);

/**
 * Keeps 2-D triangles from flipping: each row is a triangle (three blocks of
 * dimension 2), valid while its det = orientation · det[p1 − p0, p2 − p0] is
 * above 0. det(x + t·dx) is a quadratic in t, and max_step is the smallest
 * positive root of det − m, where m >= 0 is the row's margin (0 unless set).
 *
 *  - det <= 0: the row is invalid already. It sets no limit and is counted
 *    (a guard keeps a map valid; it can't repair one).
 *  - 0 < det <= m, at its margin: a step that shrinks det (b < 0, or b == 0
 *    and a < 0) gets the limit 0; one that grows det is limited by det's own
 *    root.
 *
 * Why a margin: under an energy with no barrier at zero area (ARAP, say) that
 * keeps pulling a triangle toward a flip, each line search goes
 * first_step_of_max_step of the way to the root, so det shrinks geometrically
 * until it rounds to 0. From then on the row counts as invalid, its limit is
 * lifted, and the next step crosses. A margin well above the rounding of det
 * (about 2⁻⁵² |e1| |e2|) keeps it away from 0, and the blocking rule covers
 * the approach to the margin itself, where det − m rounds to 0 the same way.
 * With every margin 0 the band 0 < det <= m is empty, and the guard is the
 * plain one.
 */
class FlipGuard2d : public GuardKind<FlipGuard2d, 3, 2> {
public:
  /** orientation +1 keeps counter-clockwise triangles, -1 clockwise ones. */
  explicit FlipGuard2d(double orientation = 1.0) : orientation_(orientation) {}

  const char *name() const override
  {
    return "flip_guard_2d";
  }
  /** Adds a row with margin @p margin >= 0, in units of det. */
  int32_t add(int32_t a, int32_t b, int32_t c, double margin = 0.0)
  {
    const int32_t blocks[3] = {a, b, c};
    margin_.append(margin);
    return append_row(blocks, 1.0);
  }
  double margin(int32_t row) const
  {
    return margin_[row];
  }
  void set_margin(int32_t row, double m)
  {
    margin_[row] = m;
  }
  /** Row @p row's det (orientation applied) at @p x, the full vector. */
  double det(int32_t row, const double *x) const;
  /**
   * Lowers each row's margin to half its det at @p x where 0 < det <= margin,
   * so every row that is valid at x starts above its margin. Call it on a
   * solve's start.
   */
  void cap_margins(const double *x);
  double row_max_step(int32_t row, const double *xs, const double *dxs, bool &invalid) const;

private:
  double orientation_;
  util::Vector<double> margin_;
};

/**
 * The eigen-decomposition of the symmetric 2 × 2 matrix [[a, b], [b, d]]:
 * eigenvalues l0 >= l1 and the unit eigenvector (c, s) of l0 (the other is
 * (−s, c)). Closed form; deterministic.
 */
void eigen_sym2(double a, double b, double d, double &l0, double &l1, double &c, double &s);

/**
 * Projects the symmetric n × n matrix h (row-major, full) to positive
 * semi-definite: eigenvalues below `floor` are raised to it. The eigensystem
 * comes from cyclic Jacobi rotations in a fixed order, so the bits don't
 * depend on the platform. n <= 16. For the 2 × 2 blocks a kind can project
 * analytically, eigen_sym2 is cheaper.
 */
void project_psd(double *h, int32_t n, double floor = 0.0);

} // namespace litestl::solve
