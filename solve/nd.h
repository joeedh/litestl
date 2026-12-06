#pragma once

/* Nested dissection ordering (George, "Nested dissection of a regular finite
 * element mesh", SIAM J. Numer. Anal. 10(2), 1973), with multilevel bisection
 * (Hendrickson and Leland 1995; Karypis and Kumar 1998) and vertex-separator
 * refinement after Fiduccia and Mattheyses (Ashcraft and Liu 1998), written
 * from the papers. See documentation/supernodal.md. */

#include "amd.h"
#include "csr.h"

#include "../util/vector.h"

#include <cstdint>

namespace litestl::solve {

/** The options define the ordering: changing one changes the permutation,
 * except max_threads and parallel_min. */
struct NdOptions {
  /** A connected part of at most this many (compressed) vertices is not
   * dissected further; AMD orders it. The defaults trade a few percent of
   * fill for speed (documentation/supernodal.md, "Speed tuning"). */
  int32_t leaf_size = 512;
  /** Each half of a bisection holds at least min_balance of the part's
   * weight not in the separator, when the graph allows it. */
  double min_balance = 0.4;
  /** Separator refinement passes per level. */
  int32_t refine_passes = 8;
  /** Coarsening stops at this many vertices. */
  int32_t coarsen_to = 96;
  /** Roots tried for initial separators on the coarsest graph. */
  int32_t initial_tries = 16;
  /** Independent coarsenings (different matching orders) tried below the
   * level with at most 1/trial_div of a part's vertices; the best separator
   * there is refined up to the part. */
  int32_t trials = 1;
  int32_t trial_div = 8;
  /** A row with more than max(16, dense_alpha * sqrt(n)) off-diagonal entries
   * is left out of the dissection and ordered last, as amd_order does. A
   * negative value turns this off. */
  double dense_alpha = 10.0;
  /** For the leaves. */
  AmdOptions amd;

  /** Threads to dissect parts on (0: the pool's). Changes no bit: each part's
   * ordering is computed alone and written to its own positions. */
  int32_t max_threads = 0;
  /** Graphs of fewer compressed vertices are dissected serially. Changes no
   * bit; tests lower it to run small graphs in parallel. */
  int32_t parallel_min = 20000;
};

struct NdInfo {
  /** Vertices after merging rows with identical closed neighbourhoods. */
  int32_t compressed_n = 0;
  int32_t dense_rows = 0;
  int32_t separators = 0;
  /** Rows in separators, all levels together. */
  int32_t separator_rows = 0;
  int32_t leaves = 0;
  /** The deepest dissection level (0 for a graph not dissected). */
  int32_t depth = 0;
};

/**
 * Orders the symmetric matrix A for a sparse Cholesky or LDLᵀ factorization
 * by nested dissection: each separator is numbered after both of its halves,
 * and the leaves are ordered by AMD. `perm[k]` is the row of A eliminated
 * k-th. Only the pattern is read; the diagonal is ignored.
 *
 * The result is a pure function of the pattern and the options: the
 * algorithm is serial, uses integer arithmetic for every decision, and breaks
 * every tie by index.
 *
 * Returns the pattern's error, leaving `perm` empty, if check_pattern fails.
 */
PatternError nd_order(const CsrView &a,
                      util::Vector<int32_t> &perm,
                      const NdOptions &options = {},
                      NdInfo *info = nullptr);

namespace detail {
/** One bisection, as ranges of the permutation: the halves [a_begin, b_begin)
 * and [b_begin, s_begin), and the separator [s_begin, s_end). */
struct NdBisectionTrace {
  int32_t a_begin, b_begin, s_begin, s_end;
};
/** nd_order without the pattern check, for callers that already checked. */
void nd_order_checked(const CsrView &a,
                      util::Vector<int32_t> &perm,
                      const NdOptions &options,
                      NdInfo *info,
                      util::Vector<NdBisectionTrace> *trace = nullptr);
/** nd_order, also recording every bisection (for tests), by position. */
PatternError nd_order_traced(const CsrView &a,
                             util::Vector<int32_t> &perm,
                             const NdOptions &options,
                             NdInfo *info,
                             util::Vector<NdBisectionTrace> *trace);
} // namespace detail

} // namespace litestl::solve
