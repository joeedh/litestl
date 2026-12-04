#pragma once

/* Term kinds for the solver core's tests (test_solve_core, test_solve_assembly,
 * test_solve_core_large): small synthetic energies with known minima, and
 * kinds that misbehave on purpose to trigger each escalation. */

#include "../solve/problem.h"
#include "../solve/strategy.h"
#include "../solve/terms.h"
#include "../util/vector.h"

#include "splitmix64.h"

#include <cmath>
#include <limits>

namespace litestl::test {

/** E = ½ (x − c)ᵀ A (x − c) over two blocks of dimension 2, A SPD per row. */
class QuadraticKind : public solve::HessianKind<QuadraticKind, 2, 2> {
public:
  static constexpr bool kConstantHessian = true;

  const char *name() const override
  {
    return "quadratic";
  }
  /** A: 4 × 4 row-major, c: 4. */
  void add(int32_t a, int32_t b, const double *A, const double *c, double w = 1.0)
  {
    const int32_t blocks[2] = {a, b};
    append_row(blocks, w);
    for (int i = 0; i < 16; i++) {
      a_.append(A[i]);
    }
    for (int i = 0; i < 4; i++) {
      c_.append(c[i]);
    }
  }
  double row_energy(int32_t row, const double *xs) const
  {
    double g[4];
    return row_gradient(row, xs, g);
  }
  double row_gradient(int32_t row, const double *xs, double *g) const
  {
    const double *A = a_.data() + size_t(row) * 16;
    const double *c = c_.data() + size_t(row) * 4;
    double d[4];
    for (int i = 0; i < 4; i++) {
      d[i] = xs[i] - c[i];
    }
    double e = 0.0;
    for (int i = 0; i < 4; i++) {
      double s = 0.0;
      for (int j = 0; j < 4; j++) {
        s += A[i * 4 + j] * d[j];
      }
      g[i] = s;
      e += d[i] * s;
    }
    return 0.5 * e;
  }
  void row_hessian(int32_t row, const double *, bool, double *h) const
  {
    const double *A = a_.data() + size_t(row) * 16;
    for (int i = 0; i < 16; i++) {
      h[i] = A[i];
    }
  }

private:
  util::Vector<double> a_, c_;
};

/** Rosenbrock's function as two residuals of one 2-D block:
 * r = (10 (y − x²), 1 − x); minimum 0 at (1, 1). */
class RosenbrockKind : public solve::ResidualKind<RosenbrockKind, 1, 2, 2> {
public:
  const char *name() const override
  {
    return "rosenbrock";
  }
  void add(int32_t b)
  {
    append_row(&b, 1.0);
  }
  void row_residual(int32_t, const double *xs, double *r, double *J) const
  {
    r[0] = 10.0 * (xs[1] - xs[0] * xs[0]);
    r[1] = 1.0 - xs[0];
    if (J) {
      J[0] = -20.0 * xs[0];
      J[1] = 10.0;
      J[2] = -1.0;
      J[3] = 0.0;
    }
  }
};

/** A spring between two blocks of dimension D: E = ½ (|xj − xi| − L)². The
 * projected Hessian clamps the transverse eigenvalue 1 − L/|d| at 0. */
template <int D> class SpringKind : public solve::HessianKind<SpringKind<D>, 2, D> {
public:
  static constexpr int kN = 2 * D;

  const char *name() const override
  {
    return "spring";
  }
  int32_t add(int32_t i, int32_t j, double rest, double w = 1.0)
  {
    const int32_t blocks[2] = {i, j};
    rest_.append(rest);
    return this->append_row(blocks, w);
  }
  double row_energy(int32_t row, const double *xs) const
  {
    double d[D];
    const double len = length(xs, d);
    const double s = len - rest_[row];
    return 0.5 * s * s;
  }
  double row_gradient(int32_t row, const double *xs, double *g) const
  {
    double d[D];
    const double len = length(xs, d);
    const double s = len - rest_[row];
    for (int c = 0; c < D; c++) {
      const double gc = s * d[c] / len;
      g[c] = -gc;
      g[D + c] = gc;
    }
    return 0.5 * s * s;
  }
  void row_hessian(int32_t row, const double *xs, bool project, double *h) const
  {
    double d[D];
    const double len = length(xs, d);
    double t = 1.0 - rest_[row] / len;
    if (project && t < 0.0) {
      t = 0.0;
    }
    double k[D * D];
    for (int a = 0; a < D; a++) {
      for (int b = 0; b < D; b++) {
        const double nn = d[a] * d[b] / (len * len);
        k[a * D + b] = nn + t * ((a == b ? 1.0 : 0.0) - nn);
      }
    }
    for (int a = 0; a < D; a++) {
      for (int b = 0; b < D; b++) {
        const double v = k[a * D + b];
        h[a * kN + b] = v;
        h[(D + a) * kN + (D + b)] = v;
        h[a * kN + (D + b)] = -v;
        h[(D + a) * kN + b] = -v;
      }
    }
  }
  double rest(int32_t row) const
  {
    return rest_[row];
  }

private:
  static double length(const double *xs, double *d)
  {
    double s = 0.0;
    for (int c = 0; c < D; c++) {
      d[c] = xs[D + c] - xs[c];
      s += d[c] * d[c];
    }
    return std::sqrt(s);
  }
  util::Vector<double> rest_;
};

/** ARAP's form of a 2-D spring: r = (xj − xi) − t, linear in x, with the
 * target t refitted by the local step to the rest length along the current
 * direction. Its Hessian (a graph Laplacian) is constant. */
class ArapSpringKind : public solve::ResidualKind<ArapSpringKind, 2, 2, 2> {
public:
  static constexpr bool kLinear = true;

  const char *name() const override
  {
    return "arap_spring";
  }
  void add(int32_t i, int32_t j, double rest, double tx, double ty)
  {
    const int32_t blocks[2] = {i, j};
    append_row(blocks, 1.0);
    rest_.append(rest);
    t_.append(tx);
    t_.append(ty);
  }
  void row_residual(int32_t row, const double *xs, double *r, double *J) const
  {
    r[0] = (xs[2] - xs[0]) - t_[2 * row];
    r[1] = (xs[3] - xs[1]) - t_[2 * row + 1];
    if (J) {
      const double j[8] = {-1, 0, 1, 0, 0, -1, 0, 1};
      for (int i = 0; i < 8; i++) {
        J[i] = j[i];
      }
    }
  }
  void row_local_step(int32_t row, const double *xs)
  {
    const double dx = xs[2] - xs[0], dy = xs[3] - xs[1];
    const double len = std::sqrt(dx * dx + dy * dy);
    if (len > 0.0) {
      t_[2 * row] = rest_[row] * dx / len;
      t_[2 * row + 1] = rest_[row] * dy / len;
    }
  }

private:
  util::Vector<double> rest_, t_;
};

/** A soft pin: r = x − target on one block of dimension D (linear). */
template <int D> class SoftPinKind : public solve::ResidualKind<SoftPinKind<D>, 1, D, D> {
public:
  static constexpr bool kLinear = true;

  const char *name() const override
  {
    return "soft_pin";
  }
  void add(int32_t b, const double *target, double w = 1.0)
  {
    this->append_row(&b, w);
    for (int c = 0; c < D; c++) {
      target_.append(target[c]);
    }
  }
  void row_residual(int32_t row, const double *xs, double *r, double *J) const
  {
    for (int c = 0; c < D; c++) {
      r[c] = xs[c] - target_[size_t(row) * D + c];
    }
    if (J) {
      for (int i = 0; i < D * D; i++) {
        J[i] = (i / D == i % D) ? 1.0 : 0.0;
      }
    }
  }

private:
  util::Vector<double> target_;
};

/** A zero-rest-length spring of dimension D: r = xj − xi (linear). */
template <int D> class LinkKind : public solve::ResidualKind<LinkKind<D>, 2, D, D> {
public:
  static constexpr bool kLinear = true;

  const char *name() const override
  {
    return "link";
  }
  void add(int32_t i, int32_t j, double w = 1.0)
  {
    const int32_t blocks[2] = {i, j};
    this->append_row(blocks, w);
  }
  void row_residual(int32_t, const double *xs, double *r, double *J) const
  {
    for (int c = 0; c < D; c++) {
      r[c] = xs[D + c] - xs[c];
    }
    if (J) {
      for (int i = 0; i < D; i++) {
        for (int a = 0; a < 2 * D; a++) {
          J[i * 2 * D + a] = a == i ? -1.0 : (a == D + i ? 1.0 : 0.0);
        }
      }
    }
  }
};

/** Misbehaving on purpose. E = ½ |x − c|² on one 2-D block, with:
 * - NanHessian: a NaN Hessian (Newton must escalate, L-BFGS can finish);
 * - LyingGradient: the gradient's sign reversed (no step decreases E);
 * - Flat: E = 1 everywhere, gradient (1, 1) (nothing can decrease E). */
class TrickKind : public solve::HessianKind<TrickKind, 1, 2> {
public:
  enum class Mode { NanHessian, LyingGradient, Flat };

  explicit TrickKind(Mode mode) : mode_(mode) {}
  const char *name() const override
  {
    return "trick";
  }
  void add(int32_t b, double cx, double cy)
  {
    append_row(&b, 1.0);
    c_.append(cx);
    c_.append(cy);
  }
  double row_energy(int32_t row, const double *xs) const
  {
    double g[2];
    return row_gradient(row, xs, g);
  }
  double row_gradient(int32_t row, const double *xs, double *g) const
  {
    if (mode_ == Mode::Flat) {
      g[0] = g[1] = 1.0;
      return 1.0;
    }
    const double dx = xs[0] - c_[2 * row], dy = xs[1] - c_[2 * row + 1];
    const double sign = mode_ == Mode::LyingGradient ? -1.0 : 1.0;
    g[0] = sign * dx;
    g[1] = sign * dy;
    return 0.5 * (dx * dx + dy * dy);
  }
  void row_hessian(int32_t, const double *, bool, double *h) const
  {
    const double v = mode_ == Mode::NanHessian ? std::numeric_limits<double>::quiet_NaN() : 1.0;
    h[0] = v;
    h[1] = 0.0;
    h[2] = 0.0;
    h[3] = v;
  }

private:
  Mode mode_;
  util::Vector<double> c_;
};

/* ---- Problems ---- */

/** A spring chain or grid in 2-D: positions and the springs' rest lengths. */
struct SpringNet {
  int32_t verts = 0;
  util::Vector<double> x;     /* the start */
  util::Vector<int32_t> edges;
  util::Vector<double> rest;
};

/** An nx × ny grid of springs (edges and one diagonal per quad), rest lengths
 * from a jittered grid, the start a randomly perturbed copy. */
inline SpringNet spring_grid(int32_t nx, int32_t ny, double jitter, double perturb, uint64_t seed)
{
  SplitMix64 rng(seed);
  SpringNet net;
  net.verts = (nx + 1) * (ny + 1);
  util::Vector<double> rest_pos;
  for (int32_t j = 0; j <= ny; j++) {
    for (int32_t i = 0; i <= nx; i++) {
      const double px = double(i) + (2.0 * rng.unit() - 1.0) * jitter;
      const double py = double(j) + (2.0 * rng.unit() - 1.0) * jitter;
      rest_pos.append(px);
      rest_pos.append(py);
      net.x.append(px + (2.0 * rng.unit() - 1.0) * perturb);
      net.x.append(py + (2.0 * rng.unit() - 1.0) * perturb);
    }
  }
  auto edge = [&](int32_t a, int32_t b) {
    net.edges.append(a);
    net.edges.append(b);
    const double dx = rest_pos[2 * b] - rest_pos[2 * a];
    const double dy = rest_pos[2 * b + 1] - rest_pos[2 * a + 1];
    net.rest.append(std::sqrt(dx * dx + dy * dy));
  };
  for (int32_t j = 0; j <= ny; j++) {
    for (int32_t i = 0; i <= nx; i++) {
      const int32_t v = j * (nx + 1) + i;
      if (i < nx) {
        edge(v, v + 1);
      }
      if (j < ny) {
        edge(v, v + nx + 1);
      }
      if (i < nx && j < ny) {
        edge(v, v + nx + 2);
      }
    }
  }
  return net;
}

inline solve::SolveOptions options_with(std::initializer_list<solve::StrategySpec> specs)
{
  solve::SolveOptions o;
  for (const solve::StrategySpec &s : specs) {
    o.strategies.append(s);
  }
  return o;
}

} // namespace litestl::test
