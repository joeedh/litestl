#pragma once

/* Restarted GMRES for square nonsymmetric sparse systems, right-preconditioned,
 * stopping on the componentwise backward error. See documentation/solve.md.
 *
 *   solve::Ldlt ldlt;                           // e.g. of the symmetric part
 *   ldlt.compute(sym);
 *   solve::LdltPreconditioner m(ldlt);
 *   solve::GmresResult r = solve::gmres(a, b, x, {}, &m);   // x: start and result
 *
 * Deterministic: serial, a fixed order of operations, and only + − × ÷ and
 * sqrt, so with the library's strict FP flags the bits are the same on every
 * platform and thread count (given a preconditioner that is too). */

#include "csr.h"
#include "ldlt.h"

#include "../util/span.h"

#include <cstdint>

namespace litestl::solve {

/** z = M⁻¹ v for a preconditioner M ≈ A. GMRES applies it on the right. */
class Preconditioner {
public:
  virtual ~Preconditioner() = default;
  /** v and z have n entries and don't alias. Anything but Ok ends the solve. */
  virtual Status apply(util::span<const double> v, util::span<double> z) const = 0;
};

/** A factored Ldlt as a preconditioner, for example of the symmetric part
 * (A + Aᵀ) / 2 when that is positive definite. Doesn't own the Ldlt. */
class LdltPreconditioner final : public Preconditioner {
public:
  explicit LdltPreconditioner(const Ldlt &ldlt) : ldlt_(ldlt) {}

  Status apply(util::span<const double> v, util::span<double> z) const override
  {
    return ldlt_.solve(v, z, 1);
  }

private:
  const Ldlt &ldlt_;
};

struct GmresOptions {
  /** Converged when ‖b − Ax‖₂ ≤ tol_rel ‖b‖₂, or when the componentwise backward
   * error ω (GmresResult::backward_error) is at most tol_rel. */
  double tol_rel = 0x1p-32;
  /** Inner iterations (one preconditioner apply and one product each), over
   * all restarts. */
  int32_t max_iterations = 200;
  /** The Krylov basis kept between restarts (at least 1). */
  int32_t restart = 16;
};

enum class GmresStatus : uint8_t {
  /** By the relative residual or the backward error (GmresOptions::tol_rel). */
  Converged,
  /** max_iterations ran out; `decreasing` says whether the last restart helped. */
  IterationLimit,
  /** A restart ended without lowering ‖b − Ax‖₂: no further restart can help. */
  Stagnated,
  /** The preconditioner's apply failed (GmresResult::preconditioner_status). */
  PreconditionerFailed,
  /** A value of A, b or the start x, or a residual, isn't finite. */
  NotFinite,
  /** A bad pattern, wrong sizes, or a tolerance that is negative or NaN. */
  InvalidInput,
};

const char *gmres_status_name(GmresStatus s);

struct GmresResult {
  GmresStatus status = GmresStatus::InvalidInput;
  /** Inner iterations, over all restarts. */
  int32_t iterations = 0;
  /** Restart cycles begun (0 when the start already met the tolerance). */
  int32_t restarts = 0;
  /** The last completed restart lowered ‖b − Ax‖₂. */
  bool decreasing = false;
  /** At the returned x: ‖b − Ax‖₂ / ‖b‖₂ (0 for b = 0), and the componentwise
   * (Oettli–Prager) backward error max_i |r_i| / ((|A| |x|)_i + |b_i|). NaN when
   * the input was refused. */
  double residual_rel = 0.0;
  double backward_error = 0.0;
  /** For PreconditionerFailed: what apply returned. */
  Status preconditioner_status = Status::Ok;

  bool converged() const
  {
    return status == GmresStatus::Converged;
  }
};

/**
 * Solves A x = b by restarted GMRES(restart) with modified Gram–Schmidt,
 * preconditioned on the right by m (none when null). x holds the start and
 * the result; b = 0 gives x = 0.
 *
 * It stops on the componentwise backward error, not only on ‖r‖ / ‖b‖: that
 * has a rounding floor near ε ‖|A| |x|‖ / ‖b‖, which a system whose rows
 * differ in scale by orders of magnitude puts above any fixed tolerance; and a
 * normwise backward error is dominated by the large rows and lets the small
 * ones go unsolved. Both tests use the true residual, at the start and after
 * each restart. Within a restart the Arnoldi estimate of ‖r‖ is driven to
 * 2⁻⁸ tol_rel ‖b‖, because on an ill-conditioned system it drifts from the
 * true residual, and stopping a restart on it ends restarts early without
 * progress.
 *
 * x is never left non-finite. On InvalidInput and a non-finite input it is
 * unchanged; on PreconditionerFailed and Stagnated it is the last iterate.
 */
GmresResult gmres(const GeneralCsrView &a,
                  util::span<const double> b,
                  util::span<double> x,
                  const GmresOptions &options = {},
                  const Preconditioner *m = nullptr);

} // namespace litestl::solve
