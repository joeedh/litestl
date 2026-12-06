#pragma once

/* Simplicial sparse LDLᵀ for symmetric positive definite matrices, with an
 * AMD fill-reducing ordering. See documentation/solve.md.
 *
 *   solve::Ldlt ldlt;
 *   ldlt.analyze(a);           // ordering and symbolic analysis, once per pattern
 *   ldlt.factorize(a);         // numeric factorization, per set of values
 *   ldlt.solve(b, x);          // any number of times
 *
 * Every call returns a Status. A failed call never leaves NaN in an output. */

#include "amd.h"
#include "csr.h"
#include "nd.h"

#include "../util/span.h"
#include "../util/vector.h"

#include <cmath>
#include <cstdint>

namespace litestl::solve {

enum class Status : uint8_t {
  Ok,
  /** A pivot with |d| at or below its column's threshold (LdltOptions). */
  Singular,
  /** A pivot d < -threshold: the matrix is not positive definite. */
  Indefinite,
  /** A value, a right-hand side, a pivot or a result is NaN or infinite. */
  NotFinite,
  /** A bad pattern or permutation, a pattern that differs from the analyzed
   * one, wrong sizes, or a call out of order (LdltInfo says which). */
  InvalidInput,
};

const char *status_name(Status s);

enum class Ordering : uint8_t {
  Amd,
  /** The identity: rows are eliminated in index order. */
  Natural,
  NestedDissection,
  /** AMD when A's upper triangle (diagonal included) holds fewer than
   * LdltOptions::auto_nd_min_nnz entries, nested dissection from there. */
  Auto,
};

struct LdltOptions {
  /** Pivot k is bad when |d_k| <= max(pivot_rel * |a_kk + shift|,
   * pivot_floor_rel * max_i |a_ii + shift|): Singular, or Indefinite when
   * d_k < 0 and |d_k| is above that threshold. The per-column term keeps a
   * healthy small pivot on a matrix whose diagonal spans many orders of
   * magnitude; the floor covers a zero or missing a_kk and bounds how
   * ill-conditioned an accepted matrix can be. */
  double pivot_rel = 0x1p-40;
  double pivot_floor_rel = 0x1p-60;
  Ordering ordering = Ordering::Amd;
  /** Ordering::Auto's threshold, on the entries of A's upper triangle with the
   * diagonal, whichever the storage. Measured with this factorization; see
   * documentation/supernodal.md. */
  int64_t auto_nd_min_nnz = 2500000;
  AmdOptions amd;
  NdOptions nd;
};

/** What the last call found. */
struct LdltInfo {
  Status status = Status::InvalidInput;
  PatternError pattern_error = PatternError::None;
  /** For Singular, Indefinite and NotFinite pivots: the elimination step k,
   * the row of A it eliminates (permutation()[k]) and the pivot's value. */
  int32_t pivot = -1;
  int32_t pivot_row = -1;
  double pivot_value = 0.0;
  /** max_i |a_ii| before the shift, and the shift added to each a_ii.
   * threshold is the failing column's pivot threshold on a bad pivot, and the
   * floor pivot_floor_rel * max_i |a_ii + shift| otherwise. */
  double max_diag = 0.0;
  double shift = 0.0;
  double threshold = 0.0;
  AmdInfo amd;
  NdInfo nd;
};

/**
 * Simplicial (column-by-column) LDLᵀ = P A Pᵀ, up-looking, after Davis's LDL
 * ("Algorithm 849", ACM TOMS 31(4), 2005).
 *
 * Deterministic: analysis, factorization and solves are serial, so their
 * results are bit-identical for any thread count, and they use only + − × ÷,
 * so with the library's strict FP flags they are the same on every platform.
 */
class Ldlt {
public:
  using Options = LdltOptions;

  Ldlt() = default;
  explicit Ldlt(const LdltOptions &options) : options_(options) {}

  /** Orders A (options().ordering) and computes the elimination tree and the
   * factor's column counts. Reads only the pattern. */
  Status analyze(const CsrView &a);
  /** As analyze, with the caller's ordering: perm[k] is the row of A
   * eliminated k-th. */
  Status analyze(const CsrView &a, util::span<const int32_t> perm);

  /**
   * Factors A + shift·I, where shift = shift_rel * max_i |a_ii|. A must have
   * the analyzed pattern (checked). Stops at the first bad pivot and reports
   * it; the factor is then unusable until the next successful factorize.
   *
   * shift_rel is the regularization hook: a caller whose matrix is Singular
   * retries with a small shift_rel > 0 (ABF++'s reduced system does).
   */
  Status factorize(const CsrView &a, double shift_rel = 0.0);

  /** analyze + factorize. */
  Status compute(const CsrView &a, double shift_rel = 0.0);

  /**
   * Solves A x = b for nrhs right-hand sides, stored column by column
   * (b[c * n + i]). x may alias b. Needs a successful factorize; otherwise
   * returns its status. On any failure all of x is zeroed.
   *
   * Each right-hand side gets the same bits as when solved alone.
   */
  Status solve(util::span<const double> b, util::span<double> x, int32_t nrhs = 1) const;

  /** A lower bound on ‖A⁻¹‖₁ (Hager and Higham's estimator, LAPACK's xLACON
   * scheme), usually within a factor of 3. κ̂₁ = norm_inf(A) * this. Needs a
   * successful factorize; returns -1 otherwise. */
  double inverse_norm1_estimate() const;

  const LdltOptions &options() const
  {
    return options_;
  }
  const LdltInfo &info() const
  {
    return info_;
  }
  /** The status of the last factorize (InvalidInput before one succeeds). */
  Status status() const
  {
    return factor_status_;
  }
  bool analyzed() const
  {
    return analyzed_;
  }
  int32_t size() const
  {
    return n_;
  }
  /** Entries of L below the diagonal. */
  int64_t nnz_l() const
  {
    return n_ > 0 ? lp_[n_] : 0;
  }

  /** perm[k] = the row of A eliminated k-th. */
  util::span<const int32_t> permutation() const
  {
    return {perm_.data(), size_t(n_)};
  }
  /** The elimination tree, in elimination order (-1 for a root). */
  util::span<const int32_t> etree() const
  {
    return {parent_.data(), size_t(n_)};
  }
  /** D, and L's strictly lower part by columns (CSC), in elimination order.
   * Row indices within a column ascend. Valid after a successful factorize. */
  util::span<const double> d() const
  {
    return {d_.data(), size_t(n_)};
  }
  util::span<const int64_t> l_col_ptr() const
  {
    return {lp_.data(), size_t(n_ > 0 ? n_ + 1 : 0)};
  }
  util::span<const int32_t> l_rows() const
  {
    return {li_.data(), size_t(nnz_l())};
  }
  util::span<const double> l_values() const
  {
    return {lx_.data(), size_t(nnz_l())};
  }

private:
  Status fail(Status s, PatternError pe = PatternError::None);
  Status analyze_ordered(const CsrView &a);
  bool same_pattern(const CsrView &a) const;
  template <int kFixed> void solve_kernel(double *y, int32_t nrhs) const;

  LdltOptions options_;
  LdltInfo info_;
  Status factor_status_ = Status::InvalidInput;
  bool analyzed_ = false;
  int32_t n_ = 0;

  /* The analyzed pattern (to check factorize's input against). */
  Storage storage_ = Storage::Full;
  util::Vector<int32_t> a_row_ptr_, a_cols_;
  util::Vector<int32_t> a_diag_; /* position of a_ii in vals, or -1 */

  util::Vector<int32_t> perm_;
  /* Upper triangle of P A Pᵀ by columns: rows c_rows_, values vals[c_src_]. */
  util::Vector<int32_t> c_ptr_, c_rows_, c_src_;
  util::Vector<int32_t> parent_;
  util::Vector<int64_t> lp_;
  util::Vector<int32_t> li_;
  util::Vector<double> lx_, d_;

  /* factorize's workspace, kept between calls. */
  util::Vector<double> y_;
  util::Vector<int32_t> flag_, stack_, lnz_;
};

namespace detail {

/** Hager and Higham's lower bound on ‖A⁻¹‖₁ for a symmetric A, given
 * solve(in, out), which solves A out = in for n-vectors (in and out may
 * alias) and returns false on failure. Returns -1 if a solve fails. */
template <typename Solve> double inverse_norm1_estimate(int32_t n, Solve &&solve)
{
  if (n == 0) {
    return 0.0;
  }
  util::Vector<double> x, y, z;
  x.resize(size_t(n));
  y.resize(size_t(n));
  z.resize(size_t(n));
  auto norm1 = [&](const util::Vector<double> &v) {
    double s = 0.0;
    for (int32_t i = 0; i < n; i++) {
      s += std::fabs(v[i]);
    }
    return s;
  };

  double est = 0.0;
  for (int32_t i = 0; i < n; i++) {
    x[i] = 1.0 / double(n);
  }
  for (int iter = 0; iter < 5; iter++) {
    if (!solve(x.data(), y.data())) {
      return -1.0;
    }
    const double e = norm1(y);
    if (iter > 0 && e <= est) {
      break;
    }
    est = e;
    for (int32_t i = 0; i < n; i++) {
      z[i] = y[i] < 0.0 ? -1.0 : 1.0;
    }
    /* A is symmetric, so A⁻ᵀ ξ = A⁻¹ ξ. */
    if (!solve(z.data(), z.data())) {
      return -1.0;
    }
    int32_t j = 0;
    double zmax = -1.0;
    double ztx = 0.0;
    for (int32_t i = 0; i < n; i++) {
      const double az = std::fabs(z[i]);
      if (az > zmax) {
        zmax = az;
        j = i;
      }
      ztx += z[i] * x[i];
    }
    /* Hager's test: no unit vector improves on the current x. */
    if (iter > 0 && zmax <= ztx) {
      break;
    }
    for (int32_t i = 0; i < n; i++) {
      x[i] = i == j ? 1.0 : 0.0;
    }
  }
  /* Higham's alternative vector guards against the estimator's bad cases. */
  for (int32_t i = 0; i < n; i++) {
    const double mag = n > 1 ? 1.0 + double(i) / double(n - 1) : 1.0;
    x[i] = (i & 1) ? -mag : mag;
  }
  if (!solve(x.data(), y.data())) {
    return -1.0;
  }
  const double alt = 2.0 * norm1(y) / (3.0 * double(n));
  return alt > est ? alt : est;
}

} // namespace detail

} // namespace litestl::solve
