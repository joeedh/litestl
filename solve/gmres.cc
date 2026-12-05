#include "gmres.h"

#include "../util/vector.h"

#include <cmath>

namespace litestl::solve {

const char *gmres_status_name(GmresStatus s)
{
  switch (s) {
    case GmresStatus::Converged:
      return "Converged";
    case GmresStatus::IterationLimit:
      return "IterationLimit";
    case GmresStatus::Stagnated:
      return "Stagnated";
    case GmresStatus::PreconditionerFailed:
      return "PreconditionerFailed";
    case GmresStatus::NotFinite:
      return "NotFinite";
    case GmresStatus::InvalidInput:
      return "InvalidInput";
  }
  return "?";
}

namespace {

double dot(const double *a, const double *b, int32_t n)
{
  double s = 0.0;
  for (int32_t i = 0; i < n; i++) {
    s += a[i] * b[i];
  }
  return s;
}

} // namespace

/* The order of every sum below is part of the result's bits; UberTopo's Tutte
 * embedding depends on them. */
GmresResult gmres(const GeneralCsrView &a,
                  util::span<const double> b,
                  util::span<double> x,
                  const GmresOptions &options,
                  const Preconditioner *m)
{
  GmresResult res;
  res.residual_rel = NAN;
  res.backward_error = NAN;
  const int32_t n = a.n;
  const double tol_rel = options.tol_rel;
  if (check_pattern(a) != PatternError::None || b.size() != size_t(n) || x.size() != size_t(n) ||
      !(tol_rel >= 0.0))
  {
    res.status = GmresStatus::InvalidInput;
    return res;
  }
  for (int32_t p = 0; p < a.nnz(); p++) {
    if (!std::isfinite(a.vals[p])) {
      res.status = GmresStatus::NotFinite;
      return res;
    }
  }
  for (int32_t i = 0; i < n; i++) {
    if (!std::isfinite(b[i]) || !std::isfinite(x[i])) {
      res.status = GmresStatus::NotFinite;
      return res;
    }
  }
  const int32_t max_iter = options.max_iterations;

  const double bnorm = std::sqrt(dot(b.data(), b.data(), n));
  if (!(bnorm > 0.0)) {
    for (int32_t i = 0; i < n; i++) {
      x[i] = 0.0;
    }
    res.status = GmresStatus::Converged;
    res.residual_rel = 0.0;
    res.backward_error = 0.0;
    return res;
  }

  util::Vector<double> r, w, z, t;
  r.resize(n);
  w.resize(n);
  z.resize(n);
  t.resize(n);
  /* r = b − A x; returns ‖r‖₂ */
  auto residual = [&]() {
    multiply(a, x.data(), r.data());
    for (int32_t i = 0; i < n; i++) {
      r[i] = b[i] - r[i];
    }
    return std::sqrt(dot(r.data(), r.data(), n));
  };
  /* ω at x; r must hold x's residual */
  auto omega = [&]() {
    double worst = 0.0;
    for (int32_t i = 0; i < n; i++) {
      double s = std::fabs(b[i]);
      for (int32_t k = a.row_ptr[i]; k < a.row_ptr[i + 1]; k++) {
        s += std::fabs(a.vals[k] * x[a.cols[k]]);
      }
      const double e = s > 0.0 ? std::fabs(r[i]) / s : (r[i] == 0.0 ? 0.0 : INFINITY);
      worst = e > worst || e != e ? e : worst;
    }
    return worst;
  };
  auto precondition = [&](const double *v, double *out) {
    if (!m) {
      for (int32_t i = 0; i < n; i++) {
        out[i] = v[i];
      }
      return Status::Ok;
    }
    return m->apply(util::span<const double>(v, size_t(n)), util::span<double>(out, size_t(n)));
  };

  const double tol = tol_rel * bnorm;
  double beta = residual();
  /* ω is computed only when the relative residual hasn't met the tolerance,
   * and kept until r changes */
  double om = 0.0;
  bool om_valid = false;
  auto met = [&](double rnorm) {
    if (rnorm <= tol) {
      return true;
    }
    om = omega();
    om_valid = true;
    return om <= tol_rel;
  };
  auto finish = [&](GmresStatus s, double rnorm) {
    res.status = s;
    res.residual_rel = rnorm / bnorm;
    res.backward_error = om_valid ? om : omega();
    return res;
  };

  const int32_t m1 = options.restart > 1 ? options.restart : 1;
  util::Vector<double> V;
  V.resize(size_t(m1 + 1) * size_t(n));
  util::Vector<double> H, cs, sn, g, y;
  H.resize((m1 + 1) * m1);
  cs.resize(m1);
  sn.resize(m1);
  g.resize(m1 + 1);
  y.resize(m1);
  while (true) {
    if (!std::isfinite(beta)) {
      return finish(GmresStatus::NotFinite, beta);
    }
    if (met(beta)) {
      return finish(GmresStatus::Converged, beta);
    }
    if (res.iterations >= max_iter) {
      return finish(GmresStatus::IterationLimit, beta);
    }
    res.restarts++;
    for (int32_t i = 0; i < n; i++) {
      V[i] = r[i] / beta;
    }
    for (int32_t i = 0; i <= m1; i++) {
      g[i] = 0.0;
    }
    g[0] = beta;
    int32_t k = 0;
    for (int32_t j = 0; j < m1 && res.iterations < max_iter; j++) {
      double *vj = V.data() + size_t(j) * n;
      const Status ps = precondition(vj, z.data());
      if (ps != Status::Ok) {
        res.preconditioner_status = ps;
        return finish(GmresStatus::PreconditionerFailed, beta);
      }
      multiply(a, z.data(), w.data());
      res.iterations++;
      /* modified Gram–Schmidt */
      for (int32_t i = 0; i <= j; i++) {
        const double *vi = V.data() + size_t(i) * n;
        const double h = dot(w.data(), vi, n);
        H[i * m1 + j] = h;
        for (int32_t q = 0; q < n; q++) {
          w[q] -= h * vi[q];
        }
      }
      const double hn = std::sqrt(dot(w.data(), w.data(), n));
      H[(j + 1) * m1 + j] = hn;
      /* the earlier Givens rotations, then a new one zeroing H[j + 1][j] */
      for (int32_t i = 0; i < j; i++) {
        const double h0 = H[i * m1 + j], h1 = H[(i + 1) * m1 + j];
        H[i * m1 + j] = cs[i] * h0 + sn[i] * h1;
        H[(i + 1) * m1 + j] = -sn[i] * h0 + cs[i] * h1;
      }
      const double hjj = H[j * m1 + j], hj1 = H[(j + 1) * m1 + j];
      const double rho = std::sqrt(hjj * hjj + hj1 * hj1);
      if (rho > 0.0) {
        cs[j] = hjj / rho;
        sn[j] = hj1 / rho;
      }
      else {
        cs[j] = 1.0;
        sn[j] = 0.0;
      }
      H[j * m1 + j] = rho;
      H[(j + 1) * m1 + j] = 0.0;
      g[j + 1] = -sn[j] * g[j];
      g[j] = cs[j] * g[j];
      k = j + 1;
      if (hn > 0.0) {
        double *vn = V.data() + size_t(j + 1) * n;
        for (int32_t q = 0; q < n; q++) {
          vn[q] = w[q] / hn;
        }
      }
      /* |g[j + 1]| is the Arnoldi estimate of ‖r‖ */
      if (std::fabs(g[j + 1]) <= 0x1p-8 * tol || !(hn > 0.0)) {
        break;
      }
    }
    /* y = H⁻¹ g, H upper triangular */
    for (int32_t i = k - 1; i >= 0; i--) {
      double s = g[i];
      for (int32_t q = i + 1; q < k; q++) {
        s -= H[i * m1 + q] * y[q];
      }
      y[i] = H[i * m1 + i] != 0.0 ? s / H[i * m1 + i] : 0.0;
    }
    for (int32_t q = 0; q < n; q++) {
      double s = 0.0;
      for (int32_t i = 0; i < k; i++) {
        s += y[i] * V[size_t(i) * n + q];
      }
      t[q] = s;
    }
    const Status ps = precondition(t.data(), z.data());
    if (ps != Status::Ok) {
      res.preconditioner_status = ps;
      return finish(GmresStatus::PreconditionerFailed, beta);
    }
    for (int32_t q = 0; q < n; q++) {
      if (!std::isfinite(x[q] + z[q])) {
        return finish(GmresStatus::NotFinite, beta);
      }
    }
    for (int32_t q = 0; q < n; q++) {
      x[q] += z[q];
    }
    om_valid = false;
    const double nb = residual();
    if (!std::isfinite(nb)) {
      return finish(GmresStatus::NotFinite, nb);
    }
    res.decreasing = nb < beta;
    if (!res.decreasing) {
      return finish(met(nb) ? GmresStatus::Converged : GmresStatus::Stagnated, nb);
    }
    beta = nb;
  }
}

} // namespace litestl::solve
