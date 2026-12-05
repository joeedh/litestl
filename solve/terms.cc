#include "terms.h"

#include <cmath>

namespace litestl::solve {

double smallest_positive_root(double a, double b, double c)
{
  constexpr double kInf = std::numeric_limits<double>::infinity();
  if (!(c > 0.0)) {
    return 0.0;
  }
  if (a == 0.0) {
    return b < 0.0 ? -c / b : kInf;
  }
  const double disc = b * b - 4.0 * a * c;
  if (!(disc >= 0.0)) {
    /* No real root (a > 0 here): the quadratic keeps c's sign. A NaN
     * discriminant (non-finite input) also lands here; the caller's finite
     * checks catch it. */
    return kInf;
  }
  const double sq = std::sqrt(disc);
  const double q = -0.5 * (b >= 0.0 ? b + sq : b - sq);
  if (q == 0.0) {
    return kInf;
  }
  double t = kInf;
  const double r1 = q / a;
  const double r2 = c / q;
  if (r1 > 0.0) {
    t = r1;
  }
  if (r2 > 0.0 && r2 < t) {
    t = r2;
  }
  return t;
}

double FlipGuard2d::det(int32_t row, const double *x) const
{
  const int32_t *b = row_blocks(row);
  const double *p0 = x + size_t(b[0]) * 2, *p1 = x + size_t(b[1]) * 2, *p2 = x + size_t(b[2]) * 2;
  const double e1x = p1[0] - p0[0], e1y = p1[1] - p0[1];
  const double e2x = p2[0] - p0[0], e2y = p2[1] - p0[1];
  return orientation_ * (e1x * e2y - e1y * e2x);
}

void FlipGuard2d::cap_margins(const double *x)
{
  for (int32_t r = 0; r < rows(); r++) {
    const double d = det(r, x);
    if (d > 0.0 && !(d > margin_[r])) {
      margin_[r] = 0.5 * d;
    }
  }
}

double FlipGuard2d::row_max_step(int32_t row,
                                 const double *xs,
                                 const double *dxs,
                                 bool &invalid) const
{
  const double e1x = xs[2] - xs[0], e1y = xs[3] - xs[1];
  const double e2x = xs[4] - xs[0], e2y = xs[5] - xs[1];
  const double f1x = dxs[2] - dxs[0], f1y = dxs[3] - dxs[1];
  const double f2x = dxs[4] - dxs[0], f2y = dxs[5] - dxs[1];
  const double det = orientation_ * (e1x * e2y - e1y * e2x);
  const double b = orientation_ * ((e1x * f2y - e1y * f2x) + (f1x * e2y - f1y * e2x));
  const double a = orientation_ * (f1x * f2y - f1y * f2x);
  if (!(det > 0.0)) {
    invalid = true;
    return std::numeric_limits<double>::infinity();
  }
  /* With margin 0, c is det bit for bit. */
  const double c = det - margin_[row];
  if (c > 0.0) {
    return smallest_positive_root(a, b, c);
  }
  /* At the margin, within rounding. Counting the row invalid would lift its
   * limit and let the next step cross 0: block a step that shrinks det, and
   * let one that grows it go as far as det's own root. */
  if (b < 0.0 || (b == 0.0 && a < 0.0)) {
    return 0.0;
  }
  return smallest_positive_root(a, b, det);
}

void eigen_sym2(double a, double b, double d, double &l0, double &l1, double &c, double &s)
{
  const double m = 0.5 * (a + d);
  const double diff = 0.5 * (a - d);
  const double r = std::sqrt(diff * diff + b * b);
  l0 = m + r;
  l1 = m - r;
  if (r == 0.0) {
    c = 1.0;
    s = 0.0;
    return;
  }
  /* (A − l0 I) v = 0; pick the form without cancellation. */
  double vx, vy;
  if (diff >= 0.0) {
    vx = diff + r;
    vy = b;
  }
  else {
    vx = b;
    vy = r - diff;
  }
  const double n = std::sqrt(vx * vx + vy * vy);
  c = vx / n;
  s = vy / n;
}

void project_psd(double *h, int32_t n, double floor)
{
  constexpr int kMax = 16;
  constexpr int kMaxSweeps = 64;
  /* An off-diagonal entry this small against its diagonal pair is dropped. */
  constexpr double kNegligible = 0x1p-54;
  if (n < 1 || n > kMax) {
    return;
  }
  /* Leave a non-finite matrix as it is, so the caller's finite check sees it. */
  for (int32_t i = 0; i < n * n; i++) {
    if (!std::isfinite(h[i])) {
      return;
    }
  }
  double a[kMax * kMax], v[kMax * kMax];
  for (int32_t i = 0; i < n * n; i++) {
    a[i] = h[i];
    v[i] = 0.0;
  }
  for (int32_t i = 0; i < n; i++) {
    v[i * n + i] = 1.0;
  }
  for (int sweep = 0; sweep < kMaxSweeps; sweep++) {
    bool rotated = false;
    for (int32_t p = 0; p < n; p++) {
      for (int32_t q = p + 1; q < n; q++) {
        const double apq = a[p * n + q];
        if (apq == 0.0) {
          continue;
        }
        const double app = a[p * n + p], aqq = a[q * n + q];
        if (std::fabs(apq) <= kNegligible * (std::fabs(app) + std::fabs(aqq))) {
          a[p * n + q] = a[q * n + p] = 0.0;
          continue;
        }
        rotated = true;
        const double theta = (aqq - app) / (2.0 * apq);
        const double t = (theta >= 0.0 ? 1.0 : -1.0) /
                         (std::fabs(theta) + std::sqrt(theta * theta + 1.0));
        const double c = 1.0 / std::sqrt(t * t + 1.0);
        const double s = t * c;
        a[p * n + p] = app - t * apq;
        a[q * n + q] = aqq + t * apq;
        a[p * n + q] = a[q * n + p] = 0.0;
        for (int32_t r = 0; r < n; r++) {
          if (r != p && r != q) {
            const double arp = a[r * n + p], arq = a[r * n + q];
            const double np = c * arp - s * arq;
            const double nq = s * arp + c * arq;
            a[r * n + p] = a[p * n + r] = np;
            a[r * n + q] = a[q * n + r] = nq;
          }
          const double vrp = v[r * n + p], vrq = v[r * n + q];
          v[r * n + p] = c * vrp - s * vrq;
          v[r * n + q] = s * vrp + c * vrq;
        }
      }
    }
    if (!rotated) {
      break;
    }
  }
  double lambda[kMax];
  bool clamped = false;
  for (int32_t i = 0; i < n; i++) {
    lambda[i] = a[i * n + i];
    if (!(lambda[i] >= floor)) {
      lambda[i] = floor;
      clamped = true;
    }
  }
  /* A matrix that needs no clamp keeps its bits. */
  if (!clamped) {
    return;
  }
  for (int32_t i = 0; i < n; i++) {
    for (int32_t j = i; j < n; j++) {
      double s = 0.0;
      for (int32_t k = 0; k < n; k++) {
        s += v[i * n + k] * lambda[k] * v[j * n + k];
      }
      h[i * n + j] = h[j * n + i] = s;
    }
  }
}

} // namespace litestl::solve
