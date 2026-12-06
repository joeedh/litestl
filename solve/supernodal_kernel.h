#pragma once

/* SupernodalLdlt's dense kernels (internal to solve/). */

#include "supernodal.h"

#include <cstdint>

namespace litestl::solve::detail {

/* The trailing update's tile: kMr rows by kNr columns. Each entry's sum runs
 * over the panel in column order whatever the tile, so the tile changes no
 * bits. */
constexpr int32_t kMr = 8;
constexpr int32_t kNr = 4;
/* Row chunks of kMr rows are also whole kNr blocks. */
static_assert(kMr % kNr == 0);

/* A front: its own w columns are L's block (m × w, column-major), the rest
 * the packed r × r update matrix. */
struct Front {
  double *bl;
  double *u;
  int64_t m;
  int32_t w, r;

  /* &F(j, j); F(i, j) for i >= j is at col(j)[i - j]. */
  double *col(int64_t j) const
  {
    if (j < w) {
      return bl + j + j * m;
    }
    const int64_t c = j - w;
    return u + (c * r - c * (c - 1) / 2);
  }
};

/* C −= L Wᵀ on the lower triangle of the front's rows and columns from k1,
 * for the panel's nb columns, in the kNr-column blocks [jb0, jb1): lpack
 * holds L's rows from k1 in kMr-row blocks, wpack W's (= L D, unrounded) in
 * kNr-row blocks, both interleaved by panel column and padded with zeros to
 * whole blocks. Each block writes only its own columns. Every entry's sum
 * starts at +0, adds l · w over the panel in column order, and is subtracted
 * once: the kernels differ only in how many entries they compute at once. */
using UpdateKernel = void (*)(const Front &f,
                              int64_t k1,
                              int32_t nb,
                              const double *lpack,
                              const double *wpack,
                              int64_t jb0,
                              int64_t jb1);

/* A panel's rows below its diagonal block. x holds rows × nb entries,
 * column-major with leading dimension ld, rows a multiple of 4 (pad with
 * zeros). For each column j in order, every entry subtracts x(i, k) · w(j, k)
 * for k < j one product at a time, is copied to y(i, j) (W = L D), and x(i, j)
 * is divided by d[j]. w(j, k) is w[k * wld + j]. */
using BelowKernel = void (*)(double *x,
                             double *y,
                             int64_t ld,
                             int64_t rows,
                             int32_t nb,
                             const double *w,
                             int64_t wld,
                             const double *d);

struct Kernels {
  UpdateKernel update;
  BelowKernel below;
};

/* The kernel factorize runs for a request: the request if this build and CPU
 * have it, else the widest one below it. */
SupernodalKernel resolve_kernel(SupernodalKernel requested);
Kernels kernels(SupernodalKernel resolved);

} // namespace litestl::solve::detail
