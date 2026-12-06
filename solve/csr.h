#pragma once

/* Read-only views of sparse matrices in CSR form: symmetric ones (CsrView),
 * shared by the ordering (amd.h) and the factorization (ldlt.h), and general
 * ones (GeneralCsrView), for GMRES (gmres.h). See documentation/solve.md. */

#include <cstdint>

namespace litestl::solve {

/** Which entries of a symmetric matrix a CsrView stores. */
enum class Storage : uint8_t {
  /** Both triangles. The pattern must be symmetric; values are read from the
   * upper triangle (column >= row) only. */
  Full,
  /** The upper triangle only, diagonal included (column >= row). */
  Upper,
};

/**
 * A square sparse matrix in compressed sparse row form. The view doesn't own
 * its arrays.
 *
 * - `row_ptr` has n + 1 entries, starting at 0 and non-decreasing.
 * - Each row's columns are strictly increasing (sorted, no duplicates).
 * - `vals` may be null where only the pattern is read (ordering, analysis).
 * - n and the entry count are limited to INT32_MAX.
 */
struct CsrView {
  int32_t n = 0;
  const int32_t *row_ptr = nullptr;
  const int32_t *cols = nullptr;
  const double *vals = nullptr;
  Storage storage = Storage::Full;

  int32_t nnz() const
  {
    return n > 0 ? row_ptr[n] : 0;
  }
};

enum class PatternError : uint8_t {
  None,
  /** n < 0, a missing array, row_ptr[0] != 0, or row_ptr decreasing. */
  BadRowPtr,
  ColumnOutOfRange,
  /** A row's columns are not strictly increasing. */
  UnsortedOrDuplicate,
  /** Storage::Full: some (i, j) is stored without (j, i). */
  NotSymmetric,
  /** Storage::Upper: an entry below the diagonal. */
  LowerEntry,
  /** SupernodalLdlt with drop_zeros: a position dropped by analyze holds a
   * nonzero in factorize's values. Analyze again. */
  DroppedNonzero,
};

const char *pattern_error_name(PatternError e);

/** Checks the structural requirements above. O(nnz log(row length)). */
PatternError check_pattern(const CsrView &a);

/** y = A x for the symmetric matrix A (either storage). Serial, so the
 * result doesn't depend on the thread count. x and y must not alias. */
void multiply(const CsrView &a, const double *x, double *y);

/** The infinity norm of the symmetric matrix A (equal to its 1-norm). */
double norm_inf(const CsrView &a);

/**
 * A square sparse matrix in CSR form with no symmetry: every entry is stored.
 * A separate type from CsrView, so a nonsymmetric matrix can't reach the
 * factorization. The view doesn't own its arrays.
 *
 * - `row_ptr` has n + 1 entries, starting at 0 and non-decreasing.
 * - A row's columns may be in any order, and a repeated column is summed. The
 *   products sum each row in storage order, so their bits depend on it.
 * - n and the entry count are limited to INT32_MAX.
 */
struct GeneralCsrView {
  int32_t n = 0;
  const int32_t *row_ptr = nullptr;
  const int32_t *cols = nullptr;
  const double *vals = nullptr;

  int32_t nnz() const
  {
    return n > 0 ? row_ptr[n] : 0;
  }
};

/** BadRowPtr (also for a missing array) or ColumnOutOfRange; O(nnz). */
PatternError check_pattern(const GeneralCsrView &a);

/** y = A x, each row summed in storage order. Serial. x and y must not alias. */
void multiply(const GeneralCsrView &a, const double *x, double *y);

} // namespace litestl::solve
