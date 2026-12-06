#pragma once

/* Supernodal multifrontal LDLᵀ: the symbolic analysis (step 2 of
 * documentation/plans/2026-12-05-supernodal-ldlt.md). Written from Liu, "The
 * multifrontal method for sparse matrix solution" (SIAM Review 34(1), 1992),
 * Gilbert, Ng and Peyton, "An efficient algorithm to compute row and column
 * counts for sparse Cholesky factorization" (SIAM J. Matrix Anal. Appl.
 * 15(4), 1994), and Ashcraft and Grimes, "The influence of relaxed supernode
 * partitions on the multifrontal method" (ACM TOMS 15(4), 1989). See
 * documentation/supernodal.md. */

#include "csr.h"
#include "ldlt.h"

#include "../util/span.h"
#include "../util/vector.h"

#include <cstdint>

namespace litestl::solve {

/** The relaxation rules: a child supernode merges into its parent when the
 * merged supernode is at most `max_width` columns wide and at most
 * zeros_num / zeros_den of its stored entries are zeros. The first rule whose
 * width admits the merge decides. They define the factor's layout, and so its
 * bits: changing one changes the supernodal factor's golden. */
struct RelaxRule {
  int32_t max_width;
  int32_t zeros_num, zeros_den;
};
inline constexpr RelaxRule kRelaxRules[] = {
    {4, 1, 1},
    {16, 3, 10},
    {INT32_MAX, 1, 20},
};

/**
 * The symbolic analysis of P A Pᵀ for a multifrontal LDLᵀ: everything the
 * numeric factorization needs, so that it never searches.
 *
 * Supernode s owns the columns [sn_first[s], sn_first[s + 1]) of the final
 * order (width w), and below them the rows sn_rows[sn_row_ptr[s] ..
 * sn_row_ptr[s + 1]) (r of them, ascending). Its front has m = w + r rows:
 * its own columns, then those rows. Its block of L is the front's first w
 * columns, m × w column-major at l_offset[s]. Its update matrix is the r × r
 * trailing part's lower triangle, packed by columns (packed_index), in the
 * arena.
 */
struct SupernodalSymbolic {
  int32_t n = 0;
  int32_t nsuper = 0;
  /** perm[k] = the row of A eliminated k-th: the caller's ordering composed
   * with the postorder and the relaxed supernodes' column order. */
  util::Vector<int32_t> perm, iperm;
  /** The true entries below the diagonal in each column of L, by final
   * position (relaxation's zeros not counted). Equal to Ldlt's counts for the
   * same permutation. */
  util::Vector<int32_t> col_count;

  util::Vector<int32_t> sn_first;  /* nsuper + 1 */
  util::Vector<int32_t> sn_parent; /* -1 for a root */
  /** Children of each supernode, ascending. */
  util::Vector<int32_t> sn_child_ptr, sn_child;
  util::Vector<int64_t> sn_row_ptr; /* nsuper + 1 */
  util::Vector<int32_t> sn_rows;
  /** Parallel to sn_rows: the row's index in the parent supernode's front. */
  util::Vector<int32_t> ea_map;
  util::Vector<int64_t> l_offset; /* nsuper + 1 */

  /** The assembly map, by supernode: a.vals[asm_src[q]] goes to
   * L[asm_dst[q]] (a global offset), for q in [asm_ptr[s], asm_ptr[s + 1]).
   * Every entry of A read (the upper triangle, diagonal included) appears
   * once, except the dropped ones. */
  util::Vector<int32_t> asm_ptr, asm_src;
  util::Vector<int64_t> asm_dst;
  /** With drop_zeros: the positions in a.vals dropped from the pattern. */
  util::Vector<int32_t> dropped;

  /** The front's operation count, about Σ over its columns of the entries
   * below the diagonal squared. For the schedule only. */
  util::Vector<int64_t> sn_work;

  /** The schedule: tasks of whole subtrees, then the top fronts. Each task's
   * supernodes are sched[task_ptr[t] .. task_ptr[t + 1]), and the top fronts
   * sched[task_ptr[ntasks] .. nsuper); each list ascends (a postorder). The
   * schedule changes no bits. */
  int32_t ntasks = 0;
  util::Vector<int32_t> task_ptr, sched;

  /** The task each supernode belongs to, or -1 for a top front. */
  util::Vector<int32_t> sn_task;

  /**
   * The update arena, in doubles: supernode s builds its update matrix at
   * u_work[s] and moves it to u_offset[s] once its children's are consumed
   * (the two are equal when it has none to consume).
   *
   * - The top arena (top_arena doubles) holds a slot for each task's roots,
   *   where they are built and stay until the top fronts consume them, then
   *   the top fronts' stack.
   * - Every other supernode of a task uses a scratch stack of task_arena
   *   doubles; its offsets are relative to the scratch's start. A task leaves
   *   its scratch empty, so one scratch per worker serves every task it runs.
   * - in_scratch[s] says which of the two s's offsets refer to.
   *
   * Serially the arena is top_arena + task_arena (arena_size).
   */
  util::Vector<int64_t> u_work, u_offset;
  util::Vector<uint8_t> in_scratch;
  int64_t top_arena = 0, task_arena = 0, arena_size = 0;

  /** L's stored entries below the diagonal (relaxation's zeros included),
   * and its true ones (Ldlt::nnz_l() for the same permutation). */
  int64_t nnz_l = 0;
  int64_t nnz_l_structural = 0;

  /** Entry (i, j), i >= j, of an r × r lower triangle packed by columns. */
  static int64_t packed_index(int64_t r, int64_t i, int64_t j)
  {
    return j * r - j * (j - 1) / 2 + (i - j);
  }
  static int64_t packed_size(int64_t r)
  {
    return r * (r + 1) / 2;
  }

  int32_t width(int32_t s) const
  {
    return sn_first[s + 1] - sn_first[s];
  }
  int32_t rows_below(int32_t s) const
  {
    return int32_t(sn_row_ptr[s + 1] - sn_row_ptr[s]);
  }
};

struct SupernodalAnalyzeOptions {
  /** Leave out of the pattern the off-diagonal entries that are exactly ±0
   * (vals is then required). The ordering must be computed on the dropped
   * pattern (drop_zero_entries). */
  bool drop_zeros = false;
  /** Merge supernodes by kRelaxRules. Off gives the fundamental supernodes
   * (for tests). */
  bool relax = true;
};

/**
 * The symbolic analysis of A under the ordering perm (perm[k] = the row
 * eliminated k-th). A must pass check_pattern. Reads only the pattern, and
 * with drop_zeros the values.
 *
 * Deterministic: every decision is made in integers, and every tie broken by
 * index.
 *
 * Returns InvalidInput, leaving `out` empty, for a bad pattern or
 * permutation, or drop_zeros without values.
 */
Status analyze_supernodal(const CsrView &a,
                          util::span<const int32_t> perm,
                          const SupernodalAnalyzeOptions &options,
                          SupernodalSymbolic &out);

/** A's pattern without its off-diagonal entries that are exactly ±0 (as read:
 * the upper triangle's value decides for both (i, j) and (j, i)), in A's
 * storage, for the ordering under drop_zeros. The view points into row_ptr
 * and cols; its vals are null. */
CsrView drop_zero_entries(const CsrView &a,
                          util::Vector<int32_t> &row_ptr,
                          util::Vector<int32_t> &cols);

} // namespace litestl::solve
