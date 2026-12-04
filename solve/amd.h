#pragma once

/* Approximate minimum degree ordering (Amestoy, Davis and Duff, "An approximate
 * minimum degree ordering algorithm", SIAM J. Matrix Anal. Appl. 17(4), 1996),
 * re-implemented from the paper and from Davis, "Direct Methods for Sparse
 * Linear Systems" (SIAM 2006), chapter 7. See documentation/solve.md. */

#include "csr.h"

#include "../util/vector.h"

#include <cstdint>

namespace litestl::solve {

struct AmdOptions {
  /** A row with more than max(16, dense_alpha * sqrt(n)) off-diagonal entries
   * is "dense": it is left out of the elimination and ordered last. A negative
   * value turns this off. */
  double dense_alpha = 10.0;
};

struct AmdInfo {
  int32_t dense_rows = 0;
  int32_t garbage_collections = 0;
  /** Supervariables found (merges of indistinguishable variables) and
   * variables eliminated by mass elimination. */
  int32_t merged = 0;
  int32_t mass_eliminated = 0;
};

/**
 * Orders the symmetric matrix A for a sparse Cholesky or LDLᵀ factorization.
 * `perm[k]` is the row of A eliminated k-th. Only the pattern is read; the
 * diagonal is ignored.
 *
 * The result is a pure function of the pattern: the algorithm is serial and
 * every tie is broken by index (equal degrees pick the most recently updated
 * variable, and initially the smallest index; the assembly tree is postordered
 * with children in increasing index order).
 *
 * Returns the pattern's error, leaving `perm` empty, if check_pattern fails.
 */
PatternError amd_order(const CsrView &a,
                       util::Vector<int32_t> &perm,
                       const AmdOptions &options = {},
                       AmdInfo *info = nullptr);

namespace detail {
/** amd_order without the pattern check, for callers that already checked. */
void amd_order_checked(const CsrView &a,
                       util::Vector<int32_t> &perm,
                       const AmdOptions &options,
                       AmdInfo *info);
} // namespace detail

} // namespace litestl::solve
