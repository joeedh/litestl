#include "ldlt.h"

#include <cmath>
#include <cstring>

namespace litestl::solve {

const char *status_name(Status s)
{
  switch (s) {
    case Status::Ok:
      return "Ok";
    case Status::Singular:
      return "Singular";
    case Status::Indefinite:
      return "Indefinite";
    case Status::NotFinite:
      return "NotFinite";
    case Status::InvalidInput:
      return "InvalidInput";
  }
  return "?";
}

Status Ldlt::fail(Status s, PatternError pe)
{
  info_.status = s;
  info_.pattern_error = pe;
  return s;
}

Status Ldlt::analyze(const CsrView &a)
{
  analyzed_ = false;
  factor_status_ = Status::InvalidInput;
  info_ = LdltInfo{};
  const PatternError pe = check_pattern(a);
  if (pe != PatternError::None) {
    return fail(Status::InvalidInput, pe);
  }
  Ordering ordering = options_.ordering;
  if (ordering == Ordering::Auto) {
    int64_t upper = 0;
    for (int32_t r = 0; r < a.n; r++) {
      for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
        upper += a.cols[p] >= r;
      }
    }
    ordering =
        upper >= options_.auto_nd_min_nnz ? Ordering::NestedDissection : Ordering::Amd;
  }
  switch (ordering) {
  case Ordering::Amd:
  case Ordering::Auto:
    detail::amd_order_checked(a, perm_, options_.amd, &info_.amd);
    break;
  case Ordering::NestedDissection:
    detail::nd_order_checked(a, perm_, options_.nd, &info_.nd);
    break;
  case Ordering::Natural:
    perm_.resize(size_t(a.n));
    for (int32_t i = 0; i < a.n; i++) {
      perm_[i] = i;
    }
    break;
  }
  return analyze_ordered(a);
}

Status Ldlt::analyze(const CsrView &a, util::span<const int32_t> perm)
{
  analyzed_ = false;
  factor_status_ = Status::InvalidInput;
  info_ = LdltInfo{};
  const PatternError pe = check_pattern(a);
  if (pe != PatternError::None) {
    return fail(Status::InvalidInput, pe);
  }
  if (perm.size() != size_t(a.n)) {
    return fail(Status::InvalidInput);
  }
  util::Vector<uint8_t> seen;
  seen.resize(size_t(a.n));
  for (const int32_t i : perm) {
    if (i < 0 || i >= a.n || seen[i]) {
      return fail(Status::InvalidInput);
    }
    seen[i] = 1;
  }
  perm_.resize(size_t(a.n));
  for (int32_t k = 0; k < a.n; k++) {
    perm_[k] = perm[k];
  }
  return analyze_ordered(a);
}

Status Ldlt::analyze_ordered(const CsrView &a)
{
  const int32_t n = a.n;
  const int32_t nnz = a.nnz();
  n_ = n;
  storage_ = a.storage;
  a_row_ptr_.resize(size_t(n) + 1);
  a_cols_.resize<false>(size_t(nnz));
  a_diag_.resize<false>(size_t(n));
  if (n > 0) {
    memcpy(a_row_ptr_.data(), a.row_ptr, sizeof(int32_t) * (size_t(n) + 1));
  }
  if (nnz > 0) {
    memcpy(a_cols_.data(), a.cols, sizeof(int32_t) * size_t(nnz));
  }

  util::Vector<int32_t> pinv;
  pinv.resize<false>(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    pinv[perm_[k]] = k;
  }

  /* C = the upper triangle of P A Pᵀ by columns, read from A's upper
   * triangle: entry (r, c), c >= r, lands in column max(pinv r, pinv c). */
  c_ptr_.resize(size_t(n) + 1);
  for (int32_t i = 0; i <= n; i++) {
    c_ptr_[i] = 0;
  }
  for (int32_t r = 0; r < n; r++) {
    a_diag_[r] = -1;
    for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
      const int32_t c = a.cols[p];
      if (c < r) {
        continue;
      }
      if (c == r) {
        a_diag_[r] = p;
      }
      const int32_t kr = pinv[r], kc = pinv[c];
      c_ptr_[(kr > kc ? kr : kc) + 1]++;
    }
  }
  for (int32_t k = 0; k < n; k++) {
    c_ptr_[k + 1] += c_ptr_[k];
  }
  const int32_t cnnz = n > 0 ? c_ptr_[n] : 0;
  c_rows_.resize<false>(size_t(cnnz));
  c_src_.resize<false>(size_t(cnnz));
  {
    util::Vector<int32_t> fill;
    fill.resize<false>(size_t(n));
    for (int32_t k = 0; k < n; k++) {
      fill[k] = c_ptr_[k];
    }
    for (int32_t r = 0; r < n; r++) {
      for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
        const int32_t c = a.cols[p];
        if (c < r) {
          continue;
        }
        const int32_t kr = pinv[r], kc = pinv[c];
        const int32_t col = kr > kc ? kr : kc;
        const int32_t q = fill[col]++;
        c_rows_[q] = kr < kc ? kr : kc;
        c_src_[q] = p;
      }
    }
  }

  /* Elimination tree and column counts (LDL's symbolic phase): row k of L
   * is the set of nodes reached by walking up the tree from each i < k in
   * column k of C, stopping at nodes already flagged for k. */
  parent_.resize<false>(size_t(n));
  flag_.resize<false>(size_t(n));
  lnz_.resize<false>(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    parent_[k] = -1;
    flag_[k] = k;
    lnz_[k] = 0;
    for (int32_t p = c_ptr_[k]; p < c_ptr_[k + 1]; p++) {
      for (int32_t i = c_rows_[p]; flag_[i] != k; i = parent_[i]) {
        if (parent_[i] == -1) {
          parent_[i] = k;
        }
        lnz_[i]++;
        flag_[i] = k;
      }
    }
  }
  lp_.resize<false>(size_t(n) + 1);
  lp_[0] = 0;
  for (int32_t k = 0; k < n; k++) {
    lp_[k + 1] = lp_[k] + lnz_[k];
  }
  /* The factor dominates memory: release the old one first, and allocate
   * exactly (a plain resize would round up by half). */
  li_.clear_and_contract();
  lx_.clear_and_contract();
  li_.reserve_exact(size_t(nnz_l()));
  lx_.reserve_exact(size_t(nnz_l()));
  li_.resize<false>(size_t(nnz_l()));
  lx_.resize<false>(size_t(nnz_l()));
  d_.resize<false>(size_t(n));
  y_.resize(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    y_[k] = 0.0;
  }
  stack_.resize<false>(size_t(n));

  analyzed_ = true;
  info_.status = Status::Ok;
  return Status::Ok;
}

bool Ldlt::same_pattern(const CsrView &a) const
{
  if (a.n != n_ || a.storage != storage_ || (n_ > 0 && (!a.row_ptr || !a.cols))) {
    return false;
  }
  if (n_ == 0) {
    return true;
  }
  if (memcmp(a.row_ptr, a_row_ptr_.data(), sizeof(int32_t) * (size_t(n_) + 1)) != 0) {
    return false;
  }
  return memcmp(a.cols, a_cols_.data(), sizeof(int32_t) * size_t(a.nnz())) == 0;
}

Status Ldlt::factorize(const CsrView &a, double shift_rel)
{
  factor_status_ = Status::InvalidInput;
  const AmdInfo amd = info_.amd;
  const NdInfo nd = info_.nd;
  info_ = LdltInfo{};
  info_.amd = amd;
  info_.nd = nd;
  if (!analyzed_ || !same_pattern(a) || (a.nnz() > 0 && !a.vals) || !std::isfinite(shift_rel) ||
      shift_rel < 0.0)
  {
    return fail(Status::InvalidInput);
  }
  const int32_t n = n_;
  const int32_t nnz = a.nnz();
  const double *vals = a.vals;
  for (int32_t p = 0; p < nnz; p++) {
    if (!std::isfinite(vals[p])) {
      factor_status_ = Status::NotFinite;
      return fail(Status::NotFinite);
    }
  }
  double max_diag = 0.0;
  for (int32_t i = 0; i < n; i++) {
    if (a_diag_[i] >= 0) {
      const double v = std::fabs(vals[a_diag_[i]]);
      max_diag = v > max_diag ? v : max_diag;
    }
  }
  const double shift = shift_rel * max_diag;
  double max_shifted = 0.0;
  for (int32_t i = 0; i < n; i++) {
    const double v = std::fabs((a_diag_[i] >= 0 ? vals[a_diag_[i]] : 0.0) + shift);
    max_shifted = v > max_shifted ? v : max_shifted;
  }
  const double pivot_rel = options_.pivot_rel;
  const double floor = options_.pivot_floor_rel * max_shifted;
  info_.max_diag = max_diag;
  info_.shift = shift;
  info_.threshold = floor;
  if (!std::isfinite(shift) || !std::isfinite(floor) ||
      !std::isfinite(pivot_rel * max_shifted))
  {
    factor_status_ = Status::NotFinite;
    return fail(Status::NotFinite);
  }

  const int32_t *c_ptr = c_ptr_.data();
  const int32_t *c_rows = c_rows_.data();
  const int32_t *c_src = c_src_.data();
  const int32_t *parent = parent_.data();
  const int64_t *lp = lp_.data();
  int32_t *li = li_.data();
  double *lx = lx_.data();
  double *dd = d_.data();
  double *y = y_.data();
  int32_t *flag = flag_.data();
  int32_t *lnz = lnz_.data();
  int32_t *pattern = stack_.data();

  /* Flags from an earlier call would read as visited. */
  for (int32_t k = 0; k < n; k++) {
    flag[k] = -1;
  }

  for (int32_t k = 0; k < n; k++) {
    /* Scatter column k of C into y and find row k's pattern in L, in
     * topological order, at pattern[top .. n). */
    int32_t top = n;
    flag[k] = k;
    lnz[k] = 0;
    for (int32_t p = c_ptr[k]; p < c_ptr[k + 1]; p++) {
      int32_t i = c_rows[p];
      y[i] += vals[c_src[p]];
      int32_t len = 0;
      for (; flag[i] != k; i = parent[i]) {
        pattern[len++] = i;
        flag[i] = k;
      }
      while (len > 0) {
        pattern[--top] = pattern[--len];
      }
    }
    double dk = y[k] + shift;
    y[k] = 0.0;
    for (; top < n; top++) {
      const int32_t i = pattern[top];
      const double yi = y[i];
      y[i] = 0.0;
      const int64_t p2 = lp[i] + lnz[i];
      for (int64_t p = lp[i]; p < p2; p++) {
        y[li[p]] -= lx[p] * yi;
      }
      const double l_ki = yi / dd[i];
      dk -= l_ki * yi;
      li[p2] = k;
      lx[p2] = l_ki;
      lnz[i]++;
    }
    dd[k] = dk;
    const int32_t diag = a_diag_[perm_[k]];
    const double col = pivot_rel * std::fabs((diag >= 0 ? vals[diag] : 0.0) + shift);
    const double threshold = col > floor ? col : floor;
    Status bad = Status::Ok;
    if (!std::isfinite(dk)) {
      bad = Status::NotFinite;
    }
    else if (std::fabs(dk) <= threshold) {
      bad = Status::Singular;
    }
    else if (dk < 0.0) {
      bad = Status::Indefinite;
    }
    if (bad != Status::Ok) {
      info_.pivot = k;
      info_.pivot_row = perm_[k];
      info_.pivot_value = dk;
      info_.threshold = threshold;
      factor_status_ = bad;
      return fail(bad);
    }
  }
  factor_status_ = Status::Ok;
  info_.status = Status::Ok;
  return Status::Ok;
}

Status Ldlt::compute(const CsrView &a, double shift_rel)
{
  const Status s = analyze(a);
  return s == Status::Ok ? factorize(a, shift_rel) : s;
}

/* y holds the right-hand sides interleaved, y[k * nrhs + c], in elimination
 * order. Each right-hand side sees the same operations in the same order as
 * when solved alone. L is strictly lower (li[p] > j), so row j's values can
 * live in registers while the rows below are updated. kFixed > 0 fixes nrhs
 * at compile time; 0 handles any nrhs one right-hand side at a time. */
template <int kFixed> void Ldlt::solve_kernel(double *y, int32_t nrhs) const
{
  const int32_t n = n_;
  const int64_t *lp = lp_.data();
  const int32_t *li = li_.data();
  const double *lx = lx_.data();
  const double *dd = d_.data();
  if constexpr (kFixed > 0) {
    constexpr int32_t m = kFixed;
    for (int32_t j = 0; j < n; j++) {
      double v[m];
      for (int32_t c = 0; c < m; c++) {
        v[c] = y[int64_t(j) * m + c];
      }
      for (int64_t p = lp[j]; p < lp[j + 1]; p++) {
        const double l = lx[p];
        double *yr = y + int64_t(li[p]) * m;
        for (int32_t c = 0; c < m; c++) {
          yr[c] -= l * v[c];
        }
      }
    }
    for (int64_t i = 0; i < int64_t(n) * m; i++) {
      y[i] /= dd[i / m];
    }
    for (int32_t j = n - 1; j >= 0; j--) {
      double v[m];
      for (int32_t c = 0; c < m; c++) {
        v[c] = y[int64_t(j) * m + c];
      }
      for (int64_t p = lp[j]; p < lp[j + 1]; p++) {
        const double l = lx[p];
        const double *yr = y + int64_t(li[p]) * m;
        for (int32_t c = 0; c < m; c++) {
          v[c] -= l * yr[c];
        }
      }
      for (int32_t c = 0; c < m; c++) {
        y[int64_t(j) * m + c] = v[c];
      }
    }
  }
  else {
    const int64_t m = nrhs;
    for (int64_t c = 0; c < m; c++) {
      for (int32_t j = 0; j < n; j++) {
        const double v = y[j * m + c];
        for (int64_t p = lp[j]; p < lp[j + 1]; p++) {
          y[li[p] * m + c] -= lx[p] * v;
        }
      }
      for (int32_t j = 0; j < n; j++) {
        y[j * m + c] /= dd[j];
      }
      for (int32_t j = n - 1; j >= 0; j--) {
        double v = y[j * m + c];
        for (int64_t p = lp[j]; p < lp[j + 1]; p++) {
          v -= lx[p] * y[li[p] * m + c];
        }
        y[j * m + c] = v;
      }
    }
  }
}

Status Ldlt::solve(util::span<const double> b, util::span<double> x, int32_t nrhs) const
{
  const int32_t n = n_;
  const size_t total = size_t(n) * size_t(nrhs > 0 ? nrhs : 0);
  auto zero_x = [&]() {
    for (double &v : x) {
      v = 0.0;
    }
  };
  if (nrhs < 1 || b.size() < total || x.size() < total) {
    zero_x();
    return Status::InvalidInput;
  }
  if (factor_status_ != Status::Ok) {
    zero_x();
    return factor_status_;
  }
  for (size_t i = 0; i < total; i++) {
    if (!std::isfinite(b[i])) {
      zero_x();
      return Status::NotFinite;
    }
  }
  util::Vector<double> y;
  y.resize<false>(total);
  for (int32_t c = 0; c < nrhs; c++) {
    const double *bc = b.data() + size_t(c) * size_t(n);
    for (int32_t k = 0; k < n; k++) {
      y[size_t(k) * size_t(nrhs) + size_t(c)] = bc[perm_[k]];
    }
  }
  switch (nrhs) {
    case 1:
      solve_kernel<1>(y.data(), 1);
      break;
    case 2:
      solve_kernel<2>(y.data(), 2);
      break;
    case 3:
      solve_kernel<3>(y.data(), 3);
      break;
    default:
      solve_kernel<0>(y.data(), nrhs);
      break;
  }
  for (size_t i = 0; i < total; i++) {
    if (!std::isfinite(y[i])) {
      zero_x();
      return Status::NotFinite;
    }
  }
  for (int32_t c = 0; c < nrhs; c++) {
    double *xc = x.data() + size_t(c) * size_t(n);
    for (int32_t k = 0; k < n; k++) {
      xc[perm_[k]] = y[size_t(k) * size_t(nrhs) + size_t(c)];
    }
  }
  return Status::Ok;
}

double Ldlt::inverse_norm1_estimate() const
{
  if (factor_status_ != Status::Ok) {
    return -1.0;
  }
  const int32_t n = n_;
  if (n == 0) {
    return 0.0;
  }
  util::Vector<double> x, y, z;
  x.resize(size_t(n));
  y.resize(size_t(n));
  z.resize(size_t(n));
  auto norm1 = [&](const util::Vector<double> &v) {
    double s = 0.0;
    for (int32_t i = 0; i < n; i++) {
      s += std::fabs(v[i]);
    }
    return s;
  };
  auto apply = [&](util::Vector<double> &in, util::Vector<double> &out) {
    return solve({in.data(), size_t(n)}, {out.data(), size_t(n)}) == Status::Ok;
  };

  double est = 0.0;
  for (int32_t i = 0; i < n; i++) {
    x[i] = 1.0 / double(n);
  }
  for (int iter = 0; iter < 5; iter++) {
    if (!apply(x, y)) {
      return -1.0;
    }
    const double e = norm1(y);
    if (iter > 0 && e <= est) {
      break;
    }
    est = e;
    for (int32_t i = 0; i < n; i++) {
      z[i] = y[i] < 0.0 ? -1.0 : 1.0;
    }
    /* A is symmetric, so A⁻ᵀ ξ = A⁻¹ ξ. */
    if (!apply(z, z)) {
      return -1.0;
    }
    int32_t j = 0;
    double zmax = -1.0;
    double ztx = 0.0;
    for (int32_t i = 0; i < n; i++) {
      const double az = std::fabs(z[i]);
      if (az > zmax) {
        zmax = az;
        j = i;
      }
      ztx += z[i] * x[i];
    }
    /* Hager's test: no unit vector improves on the current x. */
    if (iter > 0 && zmax <= ztx) {
      break;
    }
    for (int32_t i = 0; i < n; i++) {
      x[i] = i == j ? 1.0 : 0.0;
    }
  }
  /* Higham's alternative vector guards against the estimator's bad cases. */
  for (int32_t i = 0; i < n; i++) {
    const double mag = n > 1 ? 1.0 + double(i) / double(n - 1) : 1.0;
    x[i] = (i & 1) ? -mag : mag;
  }
  if (!apply(x, y)) {
    return -1.0;
  }
  const double alt = 2.0 * norm1(y) / (3.0 * double(n));
  return alt > est ? alt : est;
}

} // namespace litestl::solve
