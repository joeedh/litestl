/* SupernodalLdlt's dense kernels: the trailing update, and a panel's rows
 * below its diagonal block. Each computes every entry as the portable one
 * does; SIMD runs only across entries, and no kernel uses FMA. */

#include "supernodal_kernel.h"

#include "../platform/cpu.h"

#if defined(__x86_64__) || defined(_M_X64)
#define LITESTL_SN_X86 1
#include <immintrin.h>
/* Only the AVX2 kernels are compiled for AVX2 (and not FMA), by attribute,
 * not by a flag for the file: so no shared inline function gets an AVX2
 * copy. MSVC compiles AVX intrinsics without a target, and may not clear the
 * upper halves before SSE code by itself, hence the _mm256_zeroupper calls. */
#if defined(__GNUC__) || defined(__clang__)
#define LITESTL_SN_AVX2 __attribute__((target("avx2")))
#else
#define LITESTL_SN_AVX2
#endif
#endif

namespace litestl::solve::detail {

namespace {

/* Subtracts a tile's sums (acc[b][a]: row i0 + a, column j0 + b) from the
 * entries on and below the diagonal and inside the front. */
void write_back(double *const cols[kNr],
                int64_t j0,
                int64_t i0,
                int64_t t_rows,
                const double (&acc)[kNr][kMr])
{
  for (int32_t b = 0; b < kNr; b++) {
    const int64_t j = j0 + b;
    if (j >= t_rows) {
      break;
    }
    const int64_t a0 = j > i0 ? j - i0 : 0;
    const int64_t a1 = t_rows - i0 < kMr ? t_rows - i0 : kMr;
    double *c = cols[b] + (i0 + a0 - j);
    for (int64_t a = a0; a < a1; a++) {
      c[a - a0] -= acc[b][a];
    }
  }
}

void set_cols(const Front &f, int64_t k1, int64_t j0, int64_t t_rows, double *cols[kNr])
{
  for (int32_t b = 0; b < kNr; b++) {
    cols[b] = j0 + b < t_rows ? f.col(k1 + j0 + b) : nullptr;
  }
}

void update_portable(const Front &f,
                     int64_t k1,
                     int32_t nb,
                     const double *lpack,
                     const double *wpack,
                     int64_t jb0,
                     int64_t jb1)
{
  const int64_t t_rows = f.m - k1;
  const int64_t nib = (t_rows + kMr - 1) / kMr;
  for (int64_t jb = jb0; jb < jb1; jb++) {
    const int64_t j0 = jb * kNr;
    const double *wp = wpack + jb * nb * kNr;
    double *cols[kNr];
    set_cols(f, k1, j0, t_rows, cols);
    for (int64_t ib = j0 / kMr; ib < nib; ib++) {
      const double *lp = lpack + ib * nb * kMr;
      double acc[kNr][kMr] = {};
      for (int32_t kk = 0; kk < nb; kk++) {
        const double *l = lp + kk * kMr;
        const double *wv = wp + kk * kNr;
        for (int32_t b = 0; b < kNr; b++) {
          const double x = wv[b];
          for (int32_t a = 0; a < kMr; a++) {
            acc[b][a] += l[a] * x;
          }
        }
      }
      write_back(cols, j0, ib * kMr, t_rows, acc);
    }
  }
}

void below_portable(double *x,
                    double *y,
                    int64_t ld,
                    int64_t rows,
                    int32_t nb,
                    const double *w,
                    int64_t wld,
                    const double *d)
{
  for (int32_t k = 0; k < nb; k++) {
    double *xk = x + k * ld, *yk = y + k * ld;
    const double dk = d[k];
    for (int64_t i = 0; i < rows; i++) {
      yk[i] = xk[i];
      xk[i] = xk[i] / dk;
    }
    const double *wk = w + k * wld;
    for (int32_t j = k + 1; j < nb; j++) {
      const double wj = wk[j];
      double *xj = x + j * ld;
      for (int64_t i = 0; i < rows; i++) {
        xj[i] -= xk[i] * wj;
      }
    }
  }
}

#if defined(LITESTL_SN_X86)

/* The SIMD below kernels take each column in turn over a block of rows (a
 * row's products still come in k order), so the block stays in registers. */

void below_sse2(double *x,
                double *y,
                int64_t ld,
                int64_t rows,
                int32_t nb,
                const double *w,
                int64_t wld,
                const double *d)
{
  int64_t i = 0;
  for (; i + 8 <= rows; i += 8) {
    for (int32_t j = 0; j < nb; j++) {
      double *xj = x + j * ld + i;
      __m128d a0 = _mm_loadu_pd(xj), a1 = _mm_loadu_pd(xj + 2);
      __m128d a2 = _mm_loadu_pd(xj + 4), a3 = _mm_loadu_pd(xj + 6);
      const double *xk = x + i, *wk = w + j;
      for (int32_t k = 0; k < j; k++, xk += ld, wk += wld) {
        const __m128d c = _mm_load1_pd(wk);
        a0 = _mm_sub_pd(a0, _mm_mul_pd(_mm_loadu_pd(xk), c));
        a1 = _mm_sub_pd(a1, _mm_mul_pd(_mm_loadu_pd(xk + 2), c));
        a2 = _mm_sub_pd(a2, _mm_mul_pd(_mm_loadu_pd(xk + 4), c));
        a3 = _mm_sub_pd(a3, _mm_mul_pd(_mm_loadu_pd(xk + 6), c));
      }
      double *yj = y + j * ld + i;
      _mm_storeu_pd(yj, a0);
      _mm_storeu_pd(yj + 2, a1);
      _mm_storeu_pd(yj + 4, a2);
      _mm_storeu_pd(yj + 6, a3);
      const __m128d dj = _mm_load1_pd(d + j);
      _mm_storeu_pd(xj, _mm_div_pd(a0, dj));
      _mm_storeu_pd(xj + 2, _mm_div_pd(a1, dj));
      _mm_storeu_pd(xj + 4, _mm_div_pd(a2, dj));
      _mm_storeu_pd(xj + 6, _mm_div_pd(a3, dj));
    }
  }
  for (; i < rows; i += 4) {
    for (int32_t j = 0; j < nb; j++) {
      double *xj = x + j * ld + i;
      __m128d a0 = _mm_loadu_pd(xj), a1 = _mm_loadu_pd(xj + 2);
      const double *xk = x + i, *wk = w + j;
      for (int32_t k = 0; k < j; k++, xk += ld, wk += wld) {
        const __m128d c = _mm_load1_pd(wk);
        a0 = _mm_sub_pd(a0, _mm_mul_pd(_mm_loadu_pd(xk), c));
        a1 = _mm_sub_pd(a1, _mm_mul_pd(_mm_loadu_pd(xk + 2), c));
      }
      double *yj = y + j * ld + i;
      _mm_storeu_pd(yj, a0);
      _mm_storeu_pd(yj + 2, a1);
      const __m128d dj = _mm_load1_pd(d + j);
      _mm_storeu_pd(xj, _mm_div_pd(a0, dj));
      _mm_storeu_pd(xj + 2, _mm_div_pd(a1, dj));
    }
  }
}

LITESTL_SN_AVX2 void below_avx2(double *x,
                                double *y,
                                int64_t ld,
                                int64_t rows,
                                int32_t nb,
                                const double *w,
                                int64_t wld,
                                const double *d)
{
  int64_t i = 0;
  for (; i + 16 <= rows; i += 16) {
    for (int32_t j = 0; j < nb; j++) {
      double *xj = x + j * ld + i;
      __m256d a0 = _mm256_loadu_pd(xj), a1 = _mm256_loadu_pd(xj + 4);
      __m256d a2 = _mm256_loadu_pd(xj + 8), a3 = _mm256_loadu_pd(xj + 12);
      const double *xk = x + i, *wk = w + j;
      for (int32_t k = 0; k < j; k++, xk += ld, wk += wld) {
        const __m256d c = _mm256_broadcast_sd(wk);
        a0 = _mm256_sub_pd(a0, _mm256_mul_pd(_mm256_loadu_pd(xk), c));
        a1 = _mm256_sub_pd(a1, _mm256_mul_pd(_mm256_loadu_pd(xk + 4), c));
        a2 = _mm256_sub_pd(a2, _mm256_mul_pd(_mm256_loadu_pd(xk + 8), c));
        a3 = _mm256_sub_pd(a3, _mm256_mul_pd(_mm256_loadu_pd(xk + 12), c));
      }
      double *yj = y + j * ld + i;
      _mm256_storeu_pd(yj, a0);
      _mm256_storeu_pd(yj + 4, a1);
      _mm256_storeu_pd(yj + 8, a2);
      _mm256_storeu_pd(yj + 12, a3);
      const __m256d dj = _mm256_broadcast_sd(d + j);
      _mm256_storeu_pd(xj, _mm256_div_pd(a0, dj));
      _mm256_storeu_pd(xj + 4, _mm256_div_pd(a1, dj));
      _mm256_storeu_pd(xj + 8, _mm256_div_pd(a2, dj));
      _mm256_storeu_pd(xj + 12, _mm256_div_pd(a3, dj));
    }
  }
  for (; i < rows; i += 4) {
    for (int32_t j = 0; j < nb; j++) {
      double *xj = x + j * ld + i;
      __m256d a0 = _mm256_loadu_pd(xj);
      const double *xk = x + i, *wk = w + j;
      for (int32_t k = 0; k < j; k++, xk += ld, wk += wld) {
        a0 = _mm256_sub_pd(a0, _mm256_mul_pd(_mm256_loadu_pd(xk), _mm256_broadcast_sd(wk)));
      }
      _mm256_storeu_pd(y + j * ld + i, a0);
      _mm256_storeu_pd(xj, _mm256_div_pd(a0, _mm256_broadcast_sd(d + j)));
    }
  }
  _mm256_zeroupper();
}

/* Two passes of 4 rows × 4 columns: eight accumulators fit SSE2's 16
 * registers. */
void update_sse2(const Front &f,
                 int64_t k1,
                 int32_t nb,
                 const double *lpack,
                 const double *wpack,
                 int64_t jb0,
                 int64_t jb1)
{
  const int64_t t_rows = f.m - k1;
  const int64_t nib = (t_rows + kMr - 1) / kMr;
  for (int64_t jb = jb0; jb < jb1; jb++) {
    const int64_t j0 = jb * kNr;
    const double *wp = wpack + jb * nb * kNr;
    double *cols[kNr];
    set_cols(f, k1, j0, t_rows, cols);
    for (int64_t ib = j0 / kMr; ib < nib; ib++) {
      const double *lp = lpack + ib * nb * kMr;
      const int64_t i0 = ib * kMr;
      const bool whole = i0 >= j0 + kNr - 1 && i0 + kMr <= t_rows;
      alignas(16) double acc[kNr][kMr];
      for (int32_t h = 0; h < kMr; h += 4) {
        __m128d c00 = _mm_setzero_pd(), c01 = _mm_setzero_pd();
        __m128d c10 = _mm_setzero_pd(), c11 = _mm_setzero_pd();
        __m128d c20 = _mm_setzero_pd(), c21 = _mm_setzero_pd();
        __m128d c30 = _mm_setzero_pd(), c31 = _mm_setzero_pd();
        const double *l = lp + h;
        const double *wv = wp;
        for (int32_t kk = 0; kk < nb; kk++, l += kMr, wv += kNr) {
          const __m128d l0 = _mm_loadu_pd(l), l1 = _mm_loadu_pd(l + 2);
          __m128d x = _mm_load1_pd(wv);
          c00 = _mm_add_pd(c00, _mm_mul_pd(l0, x));
          c01 = _mm_add_pd(c01, _mm_mul_pd(l1, x));
          x = _mm_load1_pd(wv + 1);
          c10 = _mm_add_pd(c10, _mm_mul_pd(l0, x));
          c11 = _mm_add_pd(c11, _mm_mul_pd(l1, x));
          x = _mm_load1_pd(wv + 2);
          c20 = _mm_add_pd(c20, _mm_mul_pd(l0, x));
          c21 = _mm_add_pd(c21, _mm_mul_pd(l1, x));
          x = _mm_load1_pd(wv + 3);
          c30 = _mm_add_pd(c30, _mm_mul_pd(l0, x));
          c31 = _mm_add_pd(c31, _mm_mul_pd(l1, x));
        }
        if (whole) {
          const __m128d s[kNr][2] = {{c00, c01}, {c10, c11}, {c20, c21}, {c30, c31}};
          for (int32_t b = 0; b < kNr; b++) {
            double *c = cols[b] + (i0 + h - j0 - b);
            _mm_storeu_pd(c, _mm_sub_pd(_mm_loadu_pd(c), s[b][0]));
            _mm_storeu_pd(c + 2, _mm_sub_pd(_mm_loadu_pd(c + 2), s[b][1]));
          }
        }
        else {
          _mm_store_pd(&acc[0][h], c00);
          _mm_store_pd(&acc[0][h + 2], c01);
          _mm_store_pd(&acc[1][h], c10);
          _mm_store_pd(&acc[1][h + 2], c11);
          _mm_store_pd(&acc[2][h], c20);
          _mm_store_pd(&acc[2][h + 2], c21);
          _mm_store_pd(&acc[3][h], c30);
          _mm_store_pd(&acc[3][h + 2], c31);
        }
      }
      if (!whole) {
        write_back(cols, j0, i0, t_rows, acc);
      }
    }
  }
}

/* One pass of 8 rows × 4 columns in eight 4-wide accumulators. */
LITESTL_SN_AVX2 void update_avx2(const Front &f,
                                 int64_t k1,
                                 int32_t nb,
                                 const double *lpack,
                                 const double *wpack,
                                 int64_t jb0,
                                 int64_t jb1)
{
  const int64_t t_rows = f.m - k1;
  const int64_t nib = (t_rows + kMr - 1) / kMr;
  for (int64_t jb = jb0; jb < jb1; jb++) {
    const int64_t j0 = jb * kNr;
    const double *wp = wpack + jb * nb * kNr;
    double *cols[kNr];
    _mm256_zeroupper();
    set_cols(f, k1, j0, t_rows, cols);
    for (int64_t ib = j0 / kMr; ib < nib; ib++) {
      const double *l = lpack + ib * nb * kMr;
      const double *wv = wp;
      __m256d c00 = _mm256_setzero_pd(), c01 = _mm256_setzero_pd();
      __m256d c10 = _mm256_setzero_pd(), c11 = _mm256_setzero_pd();
      __m256d c20 = _mm256_setzero_pd(), c21 = _mm256_setzero_pd();
      __m256d c30 = _mm256_setzero_pd(), c31 = _mm256_setzero_pd();
      for (int32_t kk = 0; kk < nb; kk++, l += kMr, wv += kNr) {
        const __m256d l0 = _mm256_loadu_pd(l), l1 = _mm256_loadu_pd(l + 4);
        __m256d x = _mm256_broadcast_sd(wv);
        c00 = _mm256_add_pd(c00, _mm256_mul_pd(l0, x));
        c01 = _mm256_add_pd(c01, _mm256_mul_pd(l1, x));
        x = _mm256_broadcast_sd(wv + 1);
        c10 = _mm256_add_pd(c10, _mm256_mul_pd(l0, x));
        c11 = _mm256_add_pd(c11, _mm256_mul_pd(l1, x));
        x = _mm256_broadcast_sd(wv + 2);
        c20 = _mm256_add_pd(c20, _mm256_mul_pd(l0, x));
        c21 = _mm256_add_pd(c21, _mm256_mul_pd(l1, x));
        x = _mm256_broadcast_sd(wv + 3);
        c30 = _mm256_add_pd(c30, _mm256_mul_pd(l0, x));
        c31 = _mm256_add_pd(c31, _mm256_mul_pd(l1, x));
      }
      const int64_t i0 = ib * kMr;
      if (i0 >= j0 + kNr - 1 && i0 + kMr <= t_rows) {
        const __m256d s[kNr][2] = {{c00, c01}, {c10, c11}, {c20, c21}, {c30, c31}};
        for (int32_t b = 0; b < kNr; b++) {
          double *c = cols[b] + (i0 - j0 - b);
          _mm256_storeu_pd(c, _mm256_sub_pd(_mm256_loadu_pd(c), s[b][0]));
          _mm256_storeu_pd(c + 4, _mm256_sub_pd(_mm256_loadu_pd(c + 4), s[b][1]));
        }
      }
      else {
        alignas(32) double acc[kNr][kMr];
        _mm256_store_pd(&acc[0][0], c00);
        _mm256_store_pd(&acc[0][4], c01);
        _mm256_store_pd(&acc[1][0], c10);
        _mm256_store_pd(&acc[1][4], c11);
        _mm256_store_pd(&acc[2][0], c20);
        _mm256_store_pd(&acc[2][4], c21);
        _mm256_store_pd(&acc[3][0], c30);
        _mm256_store_pd(&acc[3][4], c31);
        _mm256_zeroupper();
        write_back(cols, j0, i0, t_rows, acc);
      }
    }
  }
  _mm256_zeroupper();
}

#endif

} // namespace

SupernodalKernel resolve_kernel(SupernodalKernel requested)
{
#if defined(LITESTL_SN_X86)
  if (requested == SupernodalKernel::Auto || requested == SupernodalKernel::Avx2) {
    return platform::cpu_has_avx2() ? SupernodalKernel::Avx2 : SupernodalKernel::Sse2;
  }
  return requested;
#else
  (void)requested;
  return SupernodalKernel::Portable;
#endif
}

Kernels kernels(SupernodalKernel resolved)
{
  switch (resolved) {
#if defined(LITESTL_SN_X86)
    case SupernodalKernel::Sse2:
      return {update_sse2, below_sse2};
    case SupernodalKernel::Avx2:
      return {update_avx2, below_avx2};
#endif
    default:
      return {update_portable, below_portable};
  }
}

} // namespace litestl::solve::detail
