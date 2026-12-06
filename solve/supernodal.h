#pragma once

/* Supernodal multifrontal LDLᵀ: the symbolic analysis and SupernodalLdlt,
 * the numeric factorization and solve. Written from Liu, "The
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
  /** Below this total work the schedule is one task. Changes no bit; tests
   * lower it to split small matrices into tasks. */
  int64_t task_min_work = int64_t(1) << 24;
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

/** The factorization's dense kernels (SupernodalOptions::kernel). They give
 * the same bits; they differ in how many entries they compute at once. */
enum class SupernodalKernel : uint8_t {
  /** The widest this CPU has. */
  Auto,
  /** Plain C++, the only kernel off x86-64. The compiler may vectorize it. */
  Portable,
  /** x86-64 only, like Avx2. */
  Sse2,
  Avx2,
};

struct SupernodalOptions {
  /** The pivot rule, as LdltOptions'. */
  double pivot_rel = 0x1p-40;
  double pivot_floor_rel = 0x1p-60;
  Ordering ordering = Ordering::Auto;
  /** Ordering::Auto's threshold, as LdltOptions', but higher: this factor is
   * so much faster than Ldlt's that the ordering's time weighs more
   * (documentation/supernodal.md, step 5). */
  int64_t auto_nd_min_nnz = 4000000;
  AmdOptions amd;
  NdOptions nd;
  /**
   * Leave the off-diagonal entries that are exactly ±0 out of the pattern
   * (documentation/supernodal.md). analyze then needs the values, and orders
   * the dropped pattern; factorize checks that the dropped positions are
   * still ±0 (else InvalidInput, PatternError::DroppedNonzero). For values
   * whose zeros are structural (ARAP's u–v couplings), not for values that
   * change between factorizations.
   */
  bool drop_zeros = false;

  /** Threads to factor on, and at most to order on (0: the pool's). Changes
   * no bit. */
  int32_t max_threads = 0;
  /** SupernodalAnalyzeOptions::task_min_work. */
  int64_t task_min_work = int64_t(1) << 24;
  /** Trailing updates of at least this many multiply-adds are split into
   * chunks of chunk_columns columns across threads: in the top fronts, and
   * in every front when the schedule is one task. Neither changes a bit;
   * tests lower them to run small fronts in chunks. */
  int64_t chunk_min_work = int64_t(1) << 21;
  int32_t chunk_columns = 64;
  /** A kernel this build or CPU lacks falls back to the widest below it
   * (SupernodalLdlt::kernel_for). Changes no bit; for tests and
   * benchmarks. */
  SupernodalKernel kernel = SupernodalKernel::Auto;
};

/**
 * Supernodal multifrontal LDLᵀ = P A Pᵀ, with Ldlt's interface and statuses.
 *
 * Each front is factored by a right-looking partial LDLᵀ in panels of
 * kPanelWidth columns. Within a panel, each entry is updated one product at
 * a time, in column order. Below and right of the panel, each entry
 * subtracts once the sum of its products over the panel, taken in column
 * order. A front adds the original entries (and the shift) first, then its
 * children's update matrices in increasing child order.
 *
 * Deterministic: only + − × ÷ under the library's strict FP flags, in the
 * default floating-point environment whatever the caller's, so the bits are
 * the same on every platform and at any thread count. Threads split subtrees
 * and the columns of large fronts, never a sum.
 *
 * permutation() is the final elimination order: the ordering composed with
 * the supernodes' postorder. info().pivot indexes it; info().pivot_row is the
 * row of A. A failed factorize reports the bad pivot with the smallest
 * elimination index, as a column-by-column factorization would.
 */
class SupernodalLdlt {
public:
  using Options = SupernodalOptions;
  static constexpr int32_t kPanelWidth = 64;

  SupernodalLdlt() = default;
  explicit SupernodalLdlt(const SupernodalOptions &options) : options_(options) {}

  /** The kernel factorize runs when options().kernel is k, in this build on
   * this CPU. */
  static SupernodalKernel kernel_for(SupernodalKernel k);

  /** Orders A (options().ordering) and runs the symbolic analysis. Reads only
   * the pattern, and with drop_zeros the values. */
  Status analyze(const CsrView &a);
  /** As analyze, with the caller's ordering: perm[k] is the row of A
   * eliminated k-th (permutation() may then differ, by the postorder). */
  Status analyze(const CsrView &a, util::span<const int32_t> perm);
  /** As Ldlt::factorize. */
  Status factorize(const CsrView &a, double shift_rel = 0.0);
  Status compute(const CsrView &a, double shift_rel = 0.0);
  /** As Ldlt::solve: x may alias b, and each right-hand side gets the same
   * bits as when solved alone. The order is fixed: forward by columns in
   * elimination order, each scattering its products; backward in reverse,
   * each column summing its products in ascending row order. */
  Status solve(util::span<const double> b, util::span<double> x, int32_t nrhs = 1) const;
  /** As Ldlt::inverse_norm1_estimate. */
  double inverse_norm1_estimate() const;

  const SupernodalOptions &options() const
  {
    return options_;
  }
  const LdltInfo &info() const
  {
    return info_;
  }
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
    return sym_.n;
  }
  /** L's stored entries below the diagonal, relaxation's zeros included. */
  int64_t nnz_l() const
  {
    return sym_.nnz_l;
  }
  /** L's true entries below the diagonal (Ldlt::nnz_l() for permutation()). */
  int64_t nnz_l_structural() const
  {
    return sym_.nnz_l_structural;
  }
  util::span<const int32_t> permutation() const
  {
    return {sym_.perm.data(), size_t(sym_.n)};
  }
  const SupernodalSymbolic &symbolic() const
  {
    return sym_;
  }
  /** D in elimination order, and L's blocks (SupernodalSymbolic: supernode s
   * at l_offset[s], m × w column-major, its diagonal block's upper part and
   * diagonal unused). Valid after a successful factorize. */
  util::span<const double> d() const
  {
    return {d_.data(), size_t(sym_.n)};
  }
  util::span<const double> l_values() const
  {
    return {lx_.data(), lx_.size()};
  }

private:
  Status fail(Status s, PatternError pe = PatternError::None);
  Status analyze_ordered(const CsrView &a, util::span<const int32_t> perm);
  bool same_pattern(const CsrView &a) const;
  template <int kFixed> void solve_kernel(double *y, int32_t nrhs, double *g) const;

  SupernodalOptions options_;
  LdltInfo info_;
  Status factor_status_ = Status::InvalidInput;
  bool analyzed_ = false;

  Storage storage_ = Storage::Full;
  util::Vector<int32_t> a_row_ptr_, a_cols_;
  util::Vector<int32_t> a_diag_; /* position of a_ii in vals, or -1 */

  SupernodalSymbolic sym_;
  int32_t max_front_ = 0;
  util::Vector<double> lx_, d_, arena_;
  /* factorize's panel workspace, per worker. */
  util::Vector<double> wcol_, lpack_, wpack_, rowbuf_;
  /* The tasks by decreasing work. */
  util::Vector<int32_t> task_order_;
};

} // namespace litestl::solve
