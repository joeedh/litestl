/* SupernodalLdlt: ordering, numeric factorization and solve, on top of
 * analyze_supernodal (supernodal.cc). See documentation/supernodal.md. */

#include "supernodal.h"
#include "supernodal_kernel.h"

#include "../platform/cpu.h"
#include "../util/task.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace litestl::solve {

static_assert(FLT_EVAL_METHOD == 0, "x87 extended precision is unsupported");

namespace {

using util::Vector;

using detail::Front;
using detail::kMr;
using detail::kNr;

struct BadPivot {
  Status status = Status::Ok;
  int32_t column = -1; /* in the front */
  double value = 0.0, threshold = 0.0;
};

/* How factor_front runs trailing updates: the kernel, and the split across
 * threads. */
struct Chunking {
  detail::Kernels kernels{};
  int32_t workers = 1;
  int64_t min_work = 0;
  int32_t blocks = 1; /* kNr-column blocks per chunk */
  int32_t rows = kMr;  /* rows per chunk of a panel, a multiple of kMr */
  /* Each parallel worker's row buffer (2 * rows * kPanelWidth doubles). */
  double *rowbufs = nullptr;
  size_t rowbuf_size = 0;
};

/* Per-worker panel buffers. */
struct PanelBuffers {
  double *wcol, *lpack, *wpack, *rowbuf;
};

/* The partial LDLᵀ of a front's first w columns, in panels. diag_ref[k] is
 * |a_kk + shift| for the pivot test. Stops at the first bad pivot. */
BadPivot factor_front(const Front &f,
                      double *d,
                      const double *diag_ref,
                      double pivot_rel,
                      double floor,
                      const PanelBuffers &buf,
                      const Chunking &chunking)
{
  const int64_t m = f.m;
  double *bl = f.bl;
  for (int32_t k0 = 0; k0 < f.w; k0 += SupernodalLdlt::kPanelWidth) {
    const int32_t k1 = k0 + SupernodalLdlt::kPanelWidth < f.w
                           ? k0 + SupernodalLdlt::kPanelWidth
                           : f.w;
    const int32_t nb = k1 - k0;
    /* The panel's diagonal block, column by column. wcol keeps each column's
     * unscaled entries (W = L D). */
    for (int32_t k = k0; k < k1; k++) {
      double *lk = bl + k * m;
      const double dk = lk[k];
      d[k] = dk;
      const double col = pivot_rel * diag_ref[k];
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
        return {bad, k, dk, threshold};
      }
      double *wk = buf.wcol + int64_t(k - k0) * m;
      for (int64_t i = k + 1; i < k1; i++) {
        wk[i] = lk[i];
        lk[i] = lk[i] / dk;
      }
      for (int32_t j = k + 1; j < k1; j++) {
        const double wj = wk[j];
        double *lj = bl + int64_t(j) * m;
        for (int64_t i = j; i < k1; i++) {
          lj[i] -= lk[i] * wj;
        }
      }
    }
    const int64_t t_rows = m - k1;
    if (t_rows == 0) {
      continue;
    }
    /* The panel's rows below it, in row blocks: each entry gets the same
     * operations in the same order as column by column. Then they are packed
     * for the trailing update (padded with zeros to whole tiles). */
    const int64_t nib = (t_rows + kMr - 1) / kMr, njb = (t_rows + kNr - 1) / kNr;
    double *lp = buf.lpack, *wp = buf.wpack;
    /* Rows [k1 + t0, k1 + t1) of the panel, in a private copy (x: L, y: W,
     * column-major with leading dimension chunking.rows) so that blocks
     * written in parallel share no cache line but at their ends. */
    auto below = [&](int64_t t0, int64_t t1, double *x) {
      const int64_t ld = chunking.rows;
      double *y = x + ld * nb;
      const int64_t rr = std::max<int64_t>(0, std::min(t1, t_rows) - t0);
      const int64_t rp = (rr + 3) / 4 * 4;
      for (int32_t kk = 0; kk < nb; kk++) {
        double *xk = x + kk * ld;
        memcpy(xk, bl + k1 + t0 + int64_t(k0 + kk) * m, sizeof(double) * size_t(rr));
        for (int64_t i = rr; i < rp; i++) {
          xk[i] = 0.0;
        }
      }
      chunking.kernels.below(x, y, ld, rp, nb, buf.wcol + k0, m, d + k0);
      for (int32_t kk = 0; kk < nb; kk++) {
        memcpy(bl + k1 + t0 + int64_t(k0 + kk) * m, x + kk * ld, sizeof(double) * size_t(rr));
      }
      /* t0 and t1 are whole kMr blocks. */
      auto pack = [&](const double *src, double *dst, int32_t width, int64_t end) {
        for (int64_t tb = t0; tb < end; tb += width) {
          double *blk = dst + tb * nb;
          const int64_t valid = std::clamp<int64_t>(t_rows - tb, 0, width);
          for (int32_t kk = 0; kk < nb; kk++) {
            const double *from = src + kk * ld + (tb - t0);
            double *to = blk + kk * width;
            for (int64_t a = 0; a < valid; a++) {
              to[a] = from[a];
            }
            for (int64_t a = valid; a < width; a++) {
              to[a] = 0.0;
            }
          }
        }
      };
      pack(x, lp, kMr, t1);
      pack(y, wp, kNr, std::min(t1, njb * kNr));
    };
    const bool split = chunking.workers > 1 && t_rows * t_rows / 2 * nb >= chunking.min_work;
    const int64_t nrc = (nib * kMr + chunking.rows - 1) / chunking.rows;
    if (split) {
      task::parallel_for_dynamic(int(nrc), chunking.workers, [&](int w, int c) {
        platform::ScopedDefaultFpEnv fp;
        const int64_t t0 = int64_t(c) * chunking.rows;
        below(t0, std::min(nib * kMr, t0 + chunking.rows), chunking.rowbufs + chunking.rowbuf_size * size_t(w));
      });
    }
    else {
      for (int64_t c = 0; c < nrc; c++) {
        const int64_t t0 = c * chunking.rows;
        below(t0, std::min(nib * kMr, t0 + chunking.rows), buf.rowbuf);
      }
    }
    if (split) {
      const int64_t nchunks = (njb + chunking.blocks - 1) / chunking.blocks;
      task::parallel_for_dynamic(int(nchunks), chunking.workers, [&](int, int c) {
        platform::ScopedDefaultFpEnv fp;
        const int64_t jb0 = int64_t(c) * chunking.blocks;
        chunking.kernels.update(f, k1, nb, lp, wp, jb0, std::min(njb, jb0 + chunking.blocks));
      });
    }
    else {
      chunking.kernels.update(f, k1, nb, lp, wp, 0, njb);
    }
  }
  return {};
}

} // namespace

Status SupernodalLdlt::fail(Status s, PatternError pe)
{
  info_.status = s;
  info_.pattern_error = pe;
  return s;
}

Status SupernodalLdlt::analyze(const CsrView &a)
{
  analyzed_ = false;
  factor_status_ = Status::InvalidInput;
  info_ = LdltInfo{};
  const PatternError pe = check_pattern(a);
  if (pe != PatternError::None) {
    return fail(Status::InvalidInput, pe);
  }
  if (options_.drop_zeros && a.nnz() > 0 && !a.vals) {
    return fail(Status::InvalidInput);
  }
  Vector<int32_t> drow, dcol;
  const CsrView pat = options_.drop_zeros ? drop_zero_entries(a, drow, dcol) : a;
  Ordering ordering = options_.ordering;
  if (ordering == Ordering::Auto) {
    int64_t upper = 0;
    for (int32_t r = 0; r < pat.n; r++) {
      for (int32_t p = pat.row_ptr[r]; p < pat.row_ptr[r + 1]; p++) {
        upper += pat.cols[p] >= r;
      }
    }
    ordering =
        upper >= options_.auto_nd_min_nnz ? Ordering::NestedDissection : Ordering::Amd;
  }
  Vector<int32_t> perm;
  switch (ordering) {
    case Ordering::Amd:
    case Ordering::Auto:
      detail::amd_order_checked(pat, perm, options_.amd, &info_.amd);
      break;
    case Ordering::NestedDissection: {
      NdOptions nd = options_.nd;
      if (options_.max_threads > 0 && (nd.max_threads <= 0 || nd.max_threads > options_.max_threads)) {
        nd.max_threads = options_.max_threads;
      }
      detail::nd_order_checked(pat, perm, nd, &info_.nd);
      break;
    }
    case Ordering::Natural:
      perm.resize(size_t(a.n));
      for (int32_t i = 0; i < a.n; i++) {
        perm[i] = i;
      }
      break;
  }
  return analyze_ordered(a, {perm.data(), perm.size()});
}

Status SupernodalLdlt::analyze(const CsrView &a, util::span<const int32_t> perm)
{
  analyzed_ = false;
  factor_status_ = Status::InvalidInput;
  info_ = LdltInfo{};
  const PatternError pe = check_pattern(a);
  if (pe != PatternError::None) {
    return fail(Status::InvalidInput, pe);
  }
  return analyze_ordered(a, perm);
}

Status SupernodalLdlt::analyze_ordered(const CsrView &a, util::span<const int32_t> perm)
{
  SupernodalAnalyzeOptions ao;
  ao.drop_zeros = options_.drop_zeros;
  ao.task_min_work = options_.task_min_work;
  /* The factor dominates memory: release the old one first. */
  lx_.clear_and_contract();
  arena_.clear_and_contract();
  if (analyze_supernodal(a, perm, ao, sym_) != Status::Ok) {
    return fail(Status::InvalidInput);
  }
  const int32_t n = a.n;
  const int32_t nnz = a.nnz();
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
  for (int32_t r = 0; r < n; r++) {
    a_diag_[r] = -1;
    for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
      if (a.cols[p] == r) {
        a_diag_[r] = p;
      }
    }
  }
  max_front_ = 0;
  for (int32_t s = 0; s < sym_.nsuper; s++) {
    const int32_t m = sym_.width(s) + sym_.rows_below(s);
    max_front_ = m > max_front_ ? m : max_front_;
  }
  const size_t nl = size_t(sym_.nsuper > 0 ? sym_.l_offset[sym_.nsuper] : 0);
  lx_.reserve_exact(nl);
  lx_.resize<false>(nl);
  arena_.reserve_exact(size_t(sym_.arena_size));
  arena_.resize<false>(size_t(sym_.arena_size));
  /* Tasks by decreasing work (ties: index), for balance. */
  task_order_.resize(size_t(sym_.ntasks));
  Vector<int64_t> task_work;
  task_work.resize(size_t(sym_.ntasks));
  for (int32_t t = 0; t < sym_.ntasks; t++) {
    task_order_[t] = t;
    task_work[t] = 0;
    for (int32_t q = sym_.task_ptr[t]; q < sym_.task_ptr[t + 1]; q++) {
      task_work[t] += sym_.sn_work[sym_.sched[q]];
    }
  }
  std::sort(task_order_.data(), task_order_.data() + task_order_.size(), [&](int32_t x, int32_t y) {
    return task_work[x] != task_work[y] ? task_work[x] > task_work[y] : x < y;
  });
  d_.resize<false>(size_t(n));
  const size_t nb = size_t(kPanelWidth);
  const size_t rows = size_t(max_front_);
  wcol_.resize<false>(nb * rows);
  lpack_.resize<false>(nb * (rows + kMr));
  wpack_.resize<false>(nb * (rows + kNr));
  analyzed_ = true;
  info_.status = Status::Ok;
  return Status::Ok;
}

bool SupernodalLdlt::same_pattern(const CsrView &a) const
{
  const int32_t n = sym_.n;
  if (a.n != n || a.storage != storage_ || (n > 0 && (!a.row_ptr || !a.cols))) {
    return false;
  }
  if (n == 0) {
    return true;
  }
  if (memcmp(a.row_ptr, a_row_ptr_.data(), sizeof(int32_t) * (size_t(n) + 1)) != 0) {
    return false;
  }
  return memcmp(a.cols, a_cols_.data(), sizeof(int32_t) * size_t(a.nnz())) == 0;
}

Status SupernodalLdlt::factorize(const CsrView &a, double shift_rel)
{
  platform::ScopedDefaultFpEnv fp;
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
  const SupernodalSymbolic &s = sym_;
  const int32_t n = s.n;
  const double *vals = a.vals;
  for (int32_t p = 0; p < a.nnz(); p++) {
    if (!std::isfinite(vals[p])) {
      factor_status_ = Status::NotFinite;
      return fail(Status::NotFinite);
    }
  }
  for (const int32_t p : s.dropped) {
    if (vals[p] != 0.0) {
      return fail(Status::InvalidInput, PatternError::DroppedNonzero);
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

  /* |a_kk + shift| in elimination order, for the pivot test. */
  Vector<double> diag_ref;
  diag_ref.resize<false>(size_t(n));
  for (int32_t k = 0; k < n; k++) {
    const int32_t p = a_diag_[s.perm[k]];
    diag_ref[k] = std::fabs((p >= 0 ? vals[p] : 0.0) + shift);
  }

  /* Workers, their task scratch (after the top arena) and panel buffers. */
  const int32_t threads = task::parallel_worker_count(options_.max_threads);
  const int32_t task_workers = std::max(1, std::min(threads, s.ntasks));
  const int64_t arena_need = s.top_arena + int64_t(task_workers) * s.task_arena;
  if (int64_t(arena_.size()) < arena_need) {
    arena_.clear_and_contract();
    arena_.reserve_exact(size_t(arena_need));
    arena_.resize<false>(size_t(arena_need));
  }
  const size_t nb = size_t(kPanelWidth), rows = size_t(max_front_);
  const size_t wsize = nb * rows, lsize = nb * (rows + kMr), psize = nb * (rows + kNr);
  const size_t nbuf = size_t(std::max(task_workers, 1));
  if (wcol_.size() < wsize * nbuf) {
    wcol_.resize<false>(wsize * nbuf);
    lpack_.resize<false>(lsize * nbuf);
    wpack_.resize<false>(psize * nbuf);
  }
  Chunking chunked;
  chunked.kernels = detail::kernels(detail::resolve_kernel(options_.kernel));
  chunked.workers = threads;
  chunked.min_work = options_.chunk_min_work;
  chunked.blocks = std::max(1, (options_.chunk_columns + kNr - 1) / kNr);
  chunked.rows = std::max(kMr, (2 * options_.chunk_columns + kMr - 1) / kMr * kMr);
  chunked.rowbuf_size = 2 * size_t(chunked.rows) * nb;
  if (rowbuf_.size() < chunked.rowbuf_size * size_t(threads)) {
    rowbuf_.resize<false>(chunked.rowbuf_size * size_t(threads));
  }
  chunked.rowbufs = rowbuf_.data();
  Chunking serial = chunked;
  serial.workers = 1;
  auto buffers = [&](int32_t w) {
    return PanelBuffers{wcol_.data() + wsize * size_t(w),
                        lpack_.data() + lsize * size_t(w),
                        wpack_.data() + psize * size_t(w),
                        rowbuf_.data() + chunked.rowbuf_size * size_t(w)};
  };

  double *lx = lx_.data();
  double *arena = arena_.data();
  /* Assembles and factors supernode sn, whose task's scratch (if any) is at
   * scratch. */
  auto factor_supernode = [&](int32_t sn,
                              double *scratch,
                              const PanelBuffers &buf,
                              const Chunking &chunking) -> BadPivot {
    const int32_t f0 = s.sn_first[sn];
    const int32_t w = s.width(sn), r = s.rows_below(sn);
    const int64_t m = int64_t(w) + r;
    double *base = s.in_scratch[sn] ? scratch : arena;
    Front fr{lx + s.l_offset[sn], base + s.u_work[sn], m, w, r};
    const int64_t usize = SupernodalSymbolic::packed_size(r);
    memset(fr.bl, 0, sizeof(double) * size_t(m * w));
    memset(fr.u, 0, sizeof(double) * size_t(usize));
    /* The original entries and the shift, then the children's updates. */
    for (int32_t p = s.asm_ptr[sn]; p < s.asm_ptr[sn + 1]; p++) {
      lx[s.asm_dst[p]] = vals[s.asm_src[p]];
    }
    for (int64_t k = 0; k < w; k++) {
      fr.bl[k + k * m] += shift;
    }
    /* Children in order; within a child, each column adds to its own
     * column of the front, so large children are split by columns. */
    for (int32_t c = s.sn_child_ptr[sn]; c < s.sn_child_ptr[sn + 1]; c++) {
      const int32_t ch = s.sn_child[c];
      const int64_t rc = s.rows_below(ch);
      const double *uc = (s.in_scratch[ch] ? scratch : arena) + s.u_offset[ch];
      const int32_t *map = s.ea_map.data() + s.sn_row_ptr[ch];
      auto extend_add = [&](int64_t y0, int64_t y1) {
        for (int64_t y = y0; y < y1; y++) {
          const int64_t py = map[y];
          double *cy = fr.col(py);
          const double *src = uc + SupernodalSymbolic::packed_index(rc, y, y);
          for (int64_t x = y; x < rc; x++) {
            cy[map[x] - py] += src[x - y];
          }
        }
      };
      if (chunking.workers > 1 &&
          SupernodalSymbolic::packed_size(rc) * 16 >= chunking.min_work)
      {
        const int64_t cols = int64_t(chunking.blocks) * kNr;
        task::parallel_for_dynamic(int((rc + cols - 1) / cols), chunking.workers, [&](int, int q) {
          platform::ScopedDefaultFpEnv fp;
          extend_add(q * cols, std::min(rc, (q + 1) * cols));
        });
      }
      else {
        extend_add(0, rc);
      }
    }
    BadPivot bad = factor_front(
        fr, d_.data() + f0, diag_ref.data() + f0, pivot_rel, floor, buf, chunking);
    if (bad.status != Status::Ok) {
      bad.column += f0;
      return bad;
    }
    /* Down over the consumed children. */
    const double *from = fr.u;
    double *to = base + s.u_offset[sn];
    if (to != from && usize > 0) {
      memmove(to, from, sizeof(double) * size_t(usize));
    }
    return bad;
  };

  /* The tasks, on any worker. A task stops at its first bad pivot: its later
   * supernodes come later in elimination order. */
  Vector<BadPivot> task_bad;
  task_bad.resize(size_t(s.ntasks));
  task::parallel_for_dynamic(s.ntasks, task_workers, [&](int wk, int i) {
    platform::ScopedDefaultFpEnv fp;
    const int32_t t = task_order_[i];
    double *scratch = arena + s.top_arena + int64_t(wk) * s.task_arena;
    const PanelBuffers buf = buffers(wk);
    task_bad[t] = BadPivot{};
    for (int32_t q = s.task_ptr[t]; q < s.task_ptr[t + 1]; q++) {
      const BadPivot bad =
          factor_supernode(s.sched[q], scratch, buf, s.ntasks == 1 ? chunked : serial);
      if (bad.status != Status::Ok) {
        task_bad[t] = bad;
        break;
      }
    }
  });
  /* The first bad pivot by elimination index. Top fronts after it are
   * skipped; those before it don't depend on it (their descendants all come
   * earlier still), so the result is a column-by-column factorization's. */
  BadPivot first;
  int32_t first_k = INT32_MAX;
  for (const BadPivot &bad : task_bad) {
    if (bad.status != Status::Ok && bad.column < first_k) {
      first_k = bad.column;
      first = bad;
    }
  }
  const PanelBuffers buf0 = buffers(0);
  for (int32_t q = s.ntasks > 0 ? s.task_ptr[s.ntasks] : 0; q < s.nsuper; q++) {
    const int32_t sn = s.sched[q];
    if (s.sn_first[sn] > first_k) {
      continue;
    }
    const BadPivot bad = factor_supernode(sn, nullptr, buf0, chunked);
    if (bad.status != Status::Ok && bad.column < first_k) {
      first_k = bad.column;
      first = bad;
    }
  }
  if (first.status != Status::Ok) {
    info_.pivot = first_k;
    info_.pivot_row = s.perm[first_k];
    info_.pivot_value = first.value;
    info_.threshold = first.threshold;
    factor_status_ = first.status;
    return fail(first.status);
  }
  factor_status_ = Status::Ok;
  info_.status = Status::Ok;
  return Status::Ok;
}

SupernodalKernel SupernodalLdlt::kernel_for(SupernodalKernel k)
{
  return detail::resolve_kernel(k);
}

Status SupernodalLdlt::compute(const CsrView &a, double shift_rel)
{
  const Status st = analyze(a);
  return st == Status::Ok ? factorize(a, shift_rel) : st;
}

/* y holds the right-hand sides interleaved, y[k * nrhs + c], in elimination
 * order. kFixed > 0 fixes nrhs at compile time; 0 handles any nrhs one
 * right-hand side at a time, in the same order. g holds max_front_ ·
 * min(nrhs, 3) values: a supernode's rows below its block, gathered. */
template <int kFixed>
void SupernodalLdlt::solve_kernel(double *y, int32_t nrhs, double *g) const
{
  const SupernodalSymbolic &s = sym_;
  const int32_t ns = s.nsuper;
  const double *lx = lx_.data();
  const double *dd = d_.data();
  const int64_t nm = kFixed > 0 ? kFixed : nrhs;
  const int64_t c_end = kFixed > 0 ? 1 : nrhs;
  /* With kFixed, the kFixed right-hand sides travel together; otherwise
   * column c alone. */
  constexpr int32_t kWidth = kFixed > 0 ? kFixed : 1;
  for (int64_t c = 0; c < c_end; c++) {
    double *yc = y + (kFixed > 0 ? 0 : c);
    auto gather = [&](const int32_t *rows, int64_t r) {
      for (int64_t t = 0; t < r; t++) {
        for (int32_t q = 0; q < kWidth; q++) {
          g[t * kWidth + q] = yc[int64_t(rows[t]) * nm + q];
        }
      }
    };
    /* Forward: each row of y subtracts its products in column order. The
     * block's own rows first, then the rows below it, gathered. */
    for (int32_t sn = 0; sn < ns; sn++) {
      const int32_t f0 = s.sn_first[sn], w = s.width(sn), r = s.rows_below(sn);
      const int64_t m = int64_t(w) + r;
      const double *bl = lx + s.l_offset[sn];
      double *yf = yc + int64_t(f0) * nm;
      for (int32_t j = 0; j < w; j++) {
        const double *lj = bl + int64_t(j) * m;
        double v[kWidth];
        for (int32_t q = 0; q < kWidth; q++) {
          v[q] = yf[int64_t(j) * nm + q];
        }
        for (int64_t i = j + 1; i < w; i++) {
          for (int32_t q = 0; q < kWidth; q++) {
            yf[i * nm + q] -= lj[i] * v[q];
          }
        }
      }
      if (r == 0) {
        continue;
      }
      const int32_t *rows = s.sn_rows.data() + s.sn_row_ptr[sn];
      gather(rows, r);
      for (int32_t j = 0; j < w; j++) {
        double v[kWidth];
        for (int32_t q = 0; q < kWidth; q++) {
          v[q] = yf[int64_t(j) * nm + q];
        }
        const double *lj = bl + int64_t(j) * m + w;
        for (int64_t t = 0; t < r; t++) {
          for (int32_t q = 0; q < kWidth; q++) {
            g[t * kWidth + q] -= lj[t] * v[q];
          }
        }
      }
      for (int64_t t = 0; t < r; t++) {
        for (int32_t q = 0; q < kWidth; q++) {
          yc[int64_t(rows[t]) * nm + q] = g[t * kWidth + q];
        }
      }
    }
    for (int64_t k = 0; k < s.n; k++) {
      for (int32_t q = 0; q < kWidth; q++) {
        yc[k * nm + q] /= dd[k];
      }
    }
    /* Backward: columns in reverse, each subtracting its products in
     * ascending row order. */
    for (int32_t sn = ns - 1; sn >= 0; sn--) {
      const int32_t f0 = s.sn_first[sn], w = s.width(sn), r = s.rows_below(sn);
      const int64_t m = int64_t(w) + r;
      const double *bl = lx + s.l_offset[sn];
      double *yf = yc + int64_t(f0) * nm;
      gather(s.sn_rows.data() + s.sn_row_ptr[sn], r);
      for (int32_t j = w - 1; j >= 0; j--) {
        double v[kWidth];
        for (int32_t q = 0; q < kWidth; q++) {
          v[q] = yf[int64_t(j) * nm + q];
        }
        const double *lj = bl + int64_t(j) * m;
        for (int64_t i = j + 1; i < w; i++) {
          for (int32_t q = 0; q < kWidth; q++) {
            v[q] -= lj[i] * yf[i * nm + q];
          }
        }
        for (int64_t t = 0; t < r; t++) {
          for (int32_t q = 0; q < kWidth; q++) {
            v[q] -= lj[w + t] * g[t * kWidth + q];
          }
        }
        for (int32_t q = 0; q < kWidth; q++) {
          yf[int64_t(j) * nm + q] = v[q];
        }
      }
    }
  }
}

Status SupernodalLdlt::solve(util::span<const double> b,
                             util::span<double> x,
                             int32_t nrhs) const
{
  platform::ScopedDefaultFpEnv fp;
  const int32_t n = sym_.n;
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
  const int32_t *perm = sym_.perm.data();
  Vector<double> y;
  y.resize<false>(total);
  for (int32_t c = 0; c < nrhs; c++) {
    const double *bc = b.data() + size_t(c) * size_t(n);
    for (int32_t k = 0; k < n; k++) {
      y[size_t(k) * size_t(nrhs) + size_t(c)] = bc[perm[k]];
    }
  }
  Vector<double> g;
  g.resize<false>(size_t(max_front_) * size_t(std::min(nrhs, 3)));
  switch (nrhs) {
    case 1:
      solve_kernel<1>(y.data(), 1, g.data());
      break;
    case 2:
      solve_kernel<2>(y.data(), 2, g.data());
      break;
    case 3:
      solve_kernel<3>(y.data(), 3, g.data());
      break;
    default:
      solve_kernel<0>(y.data(), nrhs, g.data());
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
      xc[perm[k]] = y[size_t(k) * size_t(nrhs) + size_t(c)];
    }
  }
  return Status::Ok;
}

double SupernodalLdlt::inverse_norm1_estimate() const
{
  platform::ScopedDefaultFpEnv fp;
  if (factor_status_ != Status::Ok) {
    return -1.0;
  }
  const size_t n = size_t(sym_.n);
  return detail::inverse_norm1_estimate(sym_.n, [&](const double *in, double *out) {
    return solve({in, n}, {out, n}) == Status::Ok;
  });
}

} // namespace litestl::solve
