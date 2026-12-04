#pragma once

/* The reduced system's sparsity pattern and its fixed gather lists, built once
 * per problem. See documentation/solve.md, "Deterministic assembly". */

#include "csr.h"
#include "problem.h"

#include "../util/span.h"
#include "../util/vector.h"

#include <cstdint>

namespace litestl::solve {

/**
 * Kinds write their rows' local gradients and Hessians into flat slot buffers
 * (one slot a scalar; per kind, rows at a fixed stride). The Pattern says,
 * for each reduced gradient entry and each nonzero of the reduced Hessian's
 * upper triangle, which slots it sums and with which coefficients:
 *
 *   H_red(i, j) = Σ c · h[slot]  over the nonzero's contributions, in order,
 *   g_red(i)    = Σ c · g[slot].
 *
 * The lists are ordered by (kind, row, local entry, expansion), the order the
 * rows were added in. Assembly gathers each sum serially in that order, so
 * its bits don't depend on how nonzeros are split among threads: there is no
 * scatter and no atomic. With no linear equalities every coefficient is 1 and
 * the coefficient arrays are empty.
 */
class Pattern {
public:
  ProblemError build(const Problem &problem, const VariableMap &map);

  /** The reduced size. */
  int32_t size() const
  {
    return n_;
  }
  int32_t nnz() const
  {
    return int32_t(cols_.size());
  }
  /** The reduced Hessian's upper triangle (Storage::Upper), every diagonal
   * entry present. */
  CsrView view(const double *vals) const
  {
    CsrView v;
    v.n = n_;
    v.row_ptr = row_ptr_.data();
    v.cols = cols_.data();
    v.vals = vals;
    v.storage = Storage::Upper;
    return v;
  }

  /** Per kind: its first gradient slot, or -1 for a kind without an energy. */
  int32_t gradient_offset(int32_t kind) const
  {
    return g_offset_[kind];
  }
  /** Per kind: its first Hessian slot, or -1 for a kind without a second-order form. */
  int32_t hessian_offset(int32_t kind) const
  {
    return h_offset_[kind];
  }
  int32_t gradient_slots() const
  {
    return g_slots_;
  }
  int32_t hessian_slots() const
  {
    return h_slots_;
  }

  /** The reduced gradient entry r sums g_slot[g_ptr[r] .. g_ptr[r + 1]). */
  const int32_t *g_ptr() const
  {
    return g_ptr_.data();
  }
  const int32_t *g_slot() const
  {
    return g_slot_.data();
  }
  /** Null when every coefficient is 1. */
  const double *g_coef() const
  {
    return g_coef_.size() ? g_coef_.data() : nullptr;
  }
  /** Nonzero k sums h_slot[h_ptr[k] .. h_ptr[k + 1]). */
  const int32_t *h_ptr() const
  {
    return h_ptr_.data();
  }
  const int32_t *h_slot() const
  {
    return h_slot_.data();
  }
  const double *h_coef() const
  {
    return h_coef_.size() ? h_coef_.data() : nullptr;
  }

private:
  int32_t n_ = 0;
  util::Vector<int32_t> row_ptr_, cols_;
  util::Vector<int32_t> g_offset_, h_offset_;
  int32_t g_slots_ = 0, h_slots_ = 0;
  util::Vector<int32_t> g_ptr_, g_slot_;
  util::Vector<double> g_coef_;
  util::Vector<int32_t> h_ptr_, h_slot_;
  util::Vector<double> h_coef_;
};

} // namespace litestl::solve
