#include "assemble.h"

#include "../util/task.h"

#include <cmath>
#include <limits>

namespace litestl::solve {

using util::IndexRange;

namespace {

template <typename T> void resize_exact(util::Vector<T> &v, size_t n)
{
  v.clear();
  v.reserve_exact(n);
  v.resize(n);
}

double add(double a, double b)
{
  return a + b;
}

} // namespace

ProblemError Assembler::prepare(Problem &problem)
{
  problem_ = &problem;
  ProblemError e = map_.build(problem);
  if (e != ProblemError::None) {
    return e;
  }
  e = pattern_.build(problem, map_);
  if (e != ProblemError::None) {
    return e;
  }
  resize_exact(gbuf_, size_t(pattern_.gradient_slots()));
  resize_exact(hbuf_, size_t(pattern_.hessian_slots()));
  resize_exact(values_, size_t(pattern_.nnz()));
  return ProblemError::None;
}

double Assembler::energy(const double *x, int32_t chunk) const
{
  double total = 0.0;
  for (const TermKind *kind : problem_->kinds()) {
    if (!kind->has_energy()) {
      continue;
    }
    total += task::parallel_reduce(
        IndexRange(kind->rows()),
        chunk,
        0.0,
        [&](IndexRange r) { return kind->energy(r, x); },
        add);
  }
  return total;
}

double Assembler::energy_gradient(const double *x, double *g, int32_t chunk)
{
  const util::span<TermKind *const> kinds = problem_->kinds();
  double total = 0.0;
  for (size_t k = 0; k < kinds.size(); k++) {
    const TermKind *kind = kinds[k];
    if (!kind->has_energy()) {
      continue;
    }
    double *out = gbuf_.data() + pattern_.gradient_offset(int32_t(k));
    total += task::parallel_reduce(
        IndexRange(kind->rows()),
        chunk,
        0.0,
        [&](IndexRange r) { return kind->energy_gradient(r, x, out); },
        add);
  }
  const int32_t *ptr = pattern_.g_ptr();
  const int32_t *slot = pattern_.g_slot();
  const double *coef = pattern_.g_coef();
  const double *buf = gbuf_.data();
  task::parallel_for_chunks(IndexRange(size()), chunk, [&](int, IndexRange r) {
    for (const int32_t i : r) {
      double v = 0.0;
      if (coef) {
        for (int32_t c = ptr[i]; c < ptr[i + 1]; c++) {
          v += coef[c] * buf[slot[c]];
        }
      }
      else {
        for (int32_t c = ptr[i]; c < ptr[i + 1]; c++) {
          v += buf[slot[c]];
        }
      }
      g[i] = v;
    }
  });
  return total;
}

bool Assembler::hessian(const double *x, bool project, int32_t chunk)
{
  const util::span<TermKind *const> kinds = problem_->kinds();
  for (size_t k = 0; k < kinds.size(); k++) {
    const TermKind *kind = kinds[k];
    const int32_t off = pattern_.hessian_offset(int32_t(k));
    if (off < 0) {
      continue;
    }
    double *out = hbuf_.data() + off;
    task::parallel_for_chunks(IndexRange(kind->rows()), chunk, [&](int, IndexRange r) {
      kind->hessian(r, x, project, out);
    });
  }
  const int32_t *ptr = pattern_.h_ptr();
  const int32_t *slot = pattern_.h_slot();
  const double *coef = pattern_.h_coef();
  const double *buf = hbuf_.data();
  double *vals = values_.data();
  const int32_t bad = task::parallel_reduce(
      IndexRange(pattern_.nnz()),
      chunk,
      int32_t(0),
      [&](IndexRange r) {
        int32_t nonfinite = 0;
        for (const int32_t k : r) {
          double v = 0.0;
          if (coef) {
            for (int32_t c = ptr[k]; c < ptr[k + 1]; c++) {
              v += coef[c] * buf[slot[c]];
            }
          }
          else {
            for (int32_t c = ptr[k]; c < ptr[k + 1]; c++) {
              v += buf[slot[c]];
            }
          }
          vals[k] = v;
          nonfinite += std::isfinite(v) ? 0 : 1;
        }
        return nonfinite;
      },
      [](int32_t a, int32_t b) { return a + b; });
  return bad == 0;
}

StepLimit Assembler::max_step(const double *x, const double *dx, int32_t chunk) const
{
  StepLimit lim;
  for (const TermKind *kind : problem_->kinds()) {
    const StepLimit k = task::parallel_reduce(
        IndexRange(kind->rows()),
        chunk,
        StepLimit{},
        [&](IndexRange r) { return kind->max_step(r, x, dx); },
        [](StepLimit a, StepLimit b) {
          return StepLimit{b.t < a.t ? b.t : a.t, a.invalid + b.invalid};
        });
    lim.t = k.t < lim.t ? k.t : lim.t;
    lim.invalid += k.invalid;
  }
  return lim;
}

void Assembler::local_step(const double *x, int32_t chunk)
{
  for (TermKind *kind : problem_->kinds()) {
    if (!kind->has_local_step()) {
      continue;
    }
    task::parallel_for_chunks(IndexRange(kind->rows()), chunk, [&](int, IndexRange r) {
      kind->local_step(r, x);
    });
  }
}

RowRef Assembler::locate_nonfinite(const double *x) const
{
  const util::span<TermKind *const> kinds = problem_->kinds();
  for (size_t k = 0; k < kinds.size(); k++) {
    if (!kinds[k]->has_energy()) {
      continue;
    }
    const int32_t row = kinds[k]->first_nonfinite(IndexRange(kinds[k]->rows()), x);
    if (row >= 0) {
      return {int32_t(k), row};
    }
  }
  return {};
}

RowRef Assembler::locate_nonfinite_hessian() const
{
  const util::span<TermKind *const> kinds = problem_->kinds();
  for (size_t k = 0; k < kinds.size(); k++) {
    const int32_t off = pattern_.hessian_offset(int32_t(k));
    if (off < 0) {
      continue;
    }
    const int32_t p = packed_size(kinds[k]->local_size());
    const int32_t rows = kinds[k]->rows();
    for (int32_t row = 0; row < rows; row++) {
      const double *h = hbuf_.data() + off + size_t(row) * p;
      for (int32_t i = 0; i < p; i++) {
        if (!std::isfinite(h[i])) {
          return {int32_t(k), row};
        }
      }
    }
  }
  return {};
}

double dot(const double *a, const double *b, int32_t n, int32_t chunk)
{
  return task::parallel_reduce(
      IndexRange(n),
      chunk,
      0.0,
      [&](IndexRange r) {
        double s = 0.0;
        for (const int32_t i : r) {
          s += a[i] * b[i];
        }
        return s;
      },
      add);
}

double max_abs(const double *a, int32_t n, int32_t chunk)
{
  constexpr double kInf = std::numeric_limits<double>::infinity();
  return task::parallel_reduce(
      IndexRange(n),
      chunk,
      0.0,
      [&](IndexRange r) {
        double m = 0.0;
        for (const int32_t i : r) {
          const double v = std::fabs(a[i]);
          if (!(v <= m)) {
            m = std::isnan(v) ? kInf : v;
          }
        }
        return m;
      },
      [](double x, double y) { return y > x ? y : x; });
}

} // namespace litestl::solve
