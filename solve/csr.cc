#include "csr.h"

#include "../util/vector.h"

#include <cmath>

namespace litestl::solve {

const char *pattern_error_name(PatternError e)
{
  switch (e) {
    case PatternError::None:
      return "None";
    case PatternError::BadRowPtr:
      return "BadRowPtr";
    case PatternError::ColumnOutOfRange:
      return "ColumnOutOfRange";
    case PatternError::UnsortedOrDuplicate:
      return "UnsortedOrDuplicate";
    case PatternError::NotSymmetric:
      return "NotSymmetric";
    case PatternError::LowerEntry:
      return "LowerEntry";
    case PatternError::DroppedNonzero:
      return "DroppedNonzero";
  }
  return "?";
}

PatternError check_pattern(const CsrView &a)
{
  if (a.n < 0) {
    return PatternError::BadRowPtr;
  }
  if (a.n == 0) {
    return PatternError::None;
  }
  if (!a.row_ptr || a.row_ptr[0] != 0) {
    return PatternError::BadRowPtr;
  }
  for (int32_t i = 0; i < a.n; i++) {
    if (a.row_ptr[i + 1] < a.row_ptr[i]) {
      return PatternError::BadRowPtr;
    }
  }
  if (a.row_ptr[a.n] > 0 && !a.cols) {
    return PatternError::BadRowPtr;
  }
  for (int32_t i = 0; i < a.n; i++) {
    for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
      const int32_t j = a.cols[p];
      if (j < 0 || j >= a.n) {
        return PatternError::ColumnOutOfRange;
      }
      if (p > a.row_ptr[i] && a.cols[p - 1] >= j) {
        return PatternError::UnsortedOrDuplicate;
      }
    }
  }
  if (a.storage == Storage::Upper) {
    for (int32_t i = 0; i < a.n; i++) {
      if (a.row_ptr[i + 1] > a.row_ptr[i] && a.cols[a.row_ptr[i]] < i) {
        return PatternError::LowerEntry;
      }
    }
    return PatternError::None;
  }
  /* Rows in order: the entries (i, j), j > i, meet row j's entries below
   * the diagonal in ascending order, so one cursor per row matches them all
   * in O(nnz). */
  util::Vector<int32_t> next;
  next.resize(size_t(a.n));
  for (int32_t i = 0; i < a.n; i++) {
    next[i] = a.row_ptr[i];
  }
  for (int32_t i = 0; i < a.n; i++) {
    for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
      const int32_t j = a.cols[p];
      if (j < i) {
        if (p >= next[i]) {
          return PatternError::NotSymmetric;
        }
      }
      else if (j > i) {
        const int32_t q = next[j];
        if (q >= a.row_ptr[j + 1] || a.cols[q] != i) {
          return PatternError::NotSymmetric;
        }
        next[j] = q + 1;
      }
    }
  }
  return PatternError::None;
}

void multiply(const CsrView &a, const double *x, double *y)
{
  if (a.storage == Storage::Full) {
    for (int32_t i = 0; i < a.n; i++) {
      double s = 0.0;
      for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
        s += a.vals[p] * x[a.cols[p]];
      }
      y[i] = s;
    }
    return;
  }
  for (int32_t i = 0; i < a.n; i++) {
    y[i] = 0.0;
  }
  for (int32_t i = 0; i < a.n; i++) {
    for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
      const int32_t j = a.cols[p];
      y[i] += a.vals[p] * x[j];
      if (j != i) {
        y[j] += a.vals[p] * x[i];
      }
    }
  }
}

PatternError check_pattern(const GeneralCsrView &a)
{
  if (a.n < 0) {
    return PatternError::BadRowPtr;
  }
  if (a.n == 0) {
    return PatternError::None;
  }
  if (!a.row_ptr || a.row_ptr[0] != 0) {
    return PatternError::BadRowPtr;
  }
  for (int32_t i = 0; i < a.n; i++) {
    if (a.row_ptr[i + 1] < a.row_ptr[i]) {
      return PatternError::BadRowPtr;
    }
  }
  if (a.row_ptr[a.n] > 0 && (!a.cols || !a.vals)) {
    return PatternError::BadRowPtr;
  }
  for (int32_t p = 0; p < a.row_ptr[a.n]; p++) {
    if (a.cols[p] < 0 || a.cols[p] >= a.n) {
      return PatternError::ColumnOutOfRange;
    }
  }
  return PatternError::None;
}

void multiply(const GeneralCsrView &a, const double *x, double *y)
{
  for (int32_t i = 0; i < a.n; i++) {
    double s = 0.0;
    for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
      s += a.vals[p] * x[a.cols[p]];
    }
    y[i] = s;
  }
}

double norm_inf(const CsrView &a)
{
  util::Vector<double> rows;
  rows.resize(size_t(a.n));
  for (int32_t i = 0; i < a.n; i++) {
    for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
      const int32_t j = a.cols[p];
      rows[i] += std::fabs(a.vals[p]);
      if (a.storage == Storage::Upper && j != i) {
        rows[j] += std::fabs(a.vals[p]);
      }
    }
  }
  double m = 0.0;
  for (int32_t i = 0; i < a.n; i++) {
    m = rows[i] > m ? rows[i] : m;
  }
  return m;
}

} // namespace litestl::solve
