#include "pattern.h"
#include "terms.h"

#include <algorithm>
#include <climits>

namespace litestl::solve {

namespace {

template <typename T> void resize_exact(util::Vector<T> &v, size_t n)
{
  v.clear();
  v.reserve_exact(n);
  v.resize(n);
}

/* The scalars a row reads, block by block. */
void row_scalars(const TermKind &kind, int32_t row, int32_t dim, int32_t *s)
{
  const int32_t *b = kind.row_blocks(row);
  const int32_t n = kind.local_size();
  for (int32_t a = 0; a < n; a++) {
    s[a] = b[a / dim] * dim + a % dim;
  }
}

} // namespace

ProblemError Pattern::build(const Problem &problem, const VariableMap &map)
{
  n_ = map.size();
  const util::span<TermKind *const> kinds = problem.kinds();
  const int32_t nk = int32_t(kinds.size());
  const int32_t dim = problem.block_dim();
  const bool unit = map.unit_coefficients();

  resize_exact(g_offset_, size_t(nk));
  resize_exact(h_offset_, size_t(nk));
  int64_t gs = 0, hs = 0;
  for (int32_t k = 0; k < nk; k++) {
    const TermKind &kind = *kinds[k];
    const int64_t rows = kind.rows();
    const int32_t n = kind.local_size();
    if (n > 16) {
      return ProblemError::TooLarge;
    }
    g_offset_[k] = -1;
    h_offset_[k] = -1;
    if (!kind.has_energy()) {
      continue;
    }
    g_offset_[k] = int32_t(gs);
    gs += rows * n;
    if (kind.second_order() != SecondOrder::None) {
      h_offset_[k] = int32_t(hs);
      hs += rows * packed_size(n);
    }
    if (gs > INT32_MAX || hs > INT32_MAX) {
      return ProblemError::TooLarge;
    }
  }
  g_slots_ = int32_t(gs);
  h_slots_ = int32_t(hs);

  /* ---- Gradient gathers: a counting sort of the contributions by reduced
   * index, stable, so each list keeps the generation order. ---- */
  auto for_each_g = [&](auto &&fn) {
    int32_t s[16];
    for (int32_t k = 0; k < nk; k++) {
      if (g_offset_[k] < 0) {
        continue;
      }
      const TermKind &kind = *kinds[k];
      const int32_t n = kind.local_size();
      const int32_t rows = kind.rows();
      for (int32_t i = 0; i < rows; i++) {
        row_scalars(kind, i, dim, s);
        for (int32_t a = 0; a < n; a++) {
          const util::span<const int32_t> idx = map.expansion_index(s[a]);
          const util::span<const double> co = map.expansion_coef(s[a]);
          for (size_t e = 0; e < idx.size(); e++) {
            fn(idx[e], g_offset_[k] + i * n + a, co[e]);
          }
        }
      }
    }
  };
  resize_exact(g_ptr_, size_t(n_) + 1);
  int64_t g_total = 0;
  for_each_g([&](int32_t r, int32_t, double) {
    g_ptr_[r + 1]++;
    g_total++;
  });
  if (g_total > INT32_MAX) {
    return ProblemError::TooLarge;
  }
  for (int32_t r = 0; r < n_; r++) {
    g_ptr_[r + 1] += g_ptr_[r];
  }
  resize_exact(g_slot_, size_t(g_total));
  g_coef_.clear();
  if (!unit) {
    resize_exact(g_coef_, size_t(g_total));
  }
  {
    util::Vector<int32_t> cursor;
    resize_exact(cursor, size_t(n_));
    for (int32_t r = 0; r < n_; r++) {
      cursor[r] = g_ptr_[r];
    }
    for_each_g([&](int32_t r, int32_t slot, double c) {
      const int32_t at = cursor[r]++;
      g_slot_[at] = slot;
      if (!unit) {
        g_coef_[at] = c;
      }
    });
  }

  /* ---- Hessian contributions, in generation order. ---- */
  util::Vector<int32_t> e_ra, e_rb, e_slot;
  util::Vector<double> e_coef;
  {
    int64_t total = 0;
    for (int32_t k = 0; k < nk; k++) {
      if (h_offset_[k] >= 0) {
        total += int64_t(kinds[k]->rows()) * kinds[k]->local_size() * kinds[k]->local_size();
      }
    }
    /* An upper bound when every scalar is free (each pair, either order). */
    if (unit && total <= INT32_MAX) {
      e_ra.reserve_exact(size_t(total));
      e_rb.reserve_exact(size_t(total));
      e_slot.reserve_exact(size_t(total));
    }
  }
  int64_t emits = 0;
  {
    int32_t s[16];
    for (int32_t k = 0; k < nk; k++) {
      if (h_offset_[k] < 0) {
        continue;
      }
      const TermKind &kind = *kinds[k];
      const int32_t n = kind.local_size();
      const int32_t p = packed_size(n);
      const int32_t rows = kind.rows();
      for (int32_t i = 0; i < rows; i++) {
        row_scalars(kind, i, dim, s);
        for (int32_t a = 0; a < n; a++) {
          const util::span<const int32_t> ia = map.expansion_index(s[a]);
          const util::span<const double> ca = map.expansion_coef(s[a]);
          for (int32_t b = 0; b < n; b++) {
            const util::span<const int32_t> ib = map.expansion_index(s[b]);
            const util::span<const double> cb = map.expansion_coef(s[b]);
            const int32_t slot = h_offset_[k] + i * p +
                                 (a <= b ? packed_index(n, a, b) : packed_index(n, b, a));
            for (size_t x = 0; x < ia.size(); x++) {
              for (size_t y = 0; y < ib.size(); y++) {
                if (ia[x] > ib[y]) {
                  continue;
                }
                e_ra.append(ia[x]);
                e_rb.append(ib[y]);
                e_slot.append(slot);
                if (!unit) {
                  e_coef.append(ca[x] * cb[y]);
                }
                if (++emits > INT32_MAX) {
                  return ProblemError::TooLarge;
                }
              }
            }
          }
        }
      }
    }
  }

  /* ---- The pattern: per reduced row, its sorted distinct columns >= the row,
   * the diagonal always included. ---- */
  {
    util::Vector<int32_t> bptr, bucket;
    resize_exact(bptr, size_t(n_) + 1);
    for (int32_t r = 0; r < n_; r++) {
      bptr[r + 1] = 1;
    }
    for (int64_t e = 0; e < emits; e++) {
      bptr[e_ra[e] + 1]++;
    }
    for (int32_t r = 0; r < n_; r++) {
      bptr[r + 1] += bptr[r];
    }
    resize_exact(bucket, size_t(bptr[n_]));
    util::Vector<int32_t> cursor;
    resize_exact(cursor, size_t(n_));
    for (int32_t r = 0; r < n_; r++) {
      bucket[bptr[r]] = r;
      cursor[r] = bptr[r] + 1;
    }
    for (int64_t e = 0; e < emits; e++) {
      bucket[cursor[e_ra[e]]++] = e_rb[e];
    }
    resize_exact(row_ptr_, size_t(n_) + 1);
    int32_t out = 0;
    for (int32_t r = 0; r < n_; r++) {
      int32_t *first = bucket.data() + bptr[r];
      int32_t *last = bucket.data() + bptr[r + 1];
      std::sort(first, last);
      last = std::unique(first, last);
      for (int32_t *c = first; c != last; c++) {
        bucket[out++] = *c;
      }
      row_ptr_[r + 1] = out;
    }
    resize_exact(cols_, size_t(out));
    for (int32_t i = 0; i < out; i++) {
      cols_[i] = bucket[i];
    }
  }

  /* ---- Hessian gathers: each contribution's nonzero, then a stable counting
   * sort by nonzero. ---- */
  const int32_t nnz = int32_t(cols_.size());
  resize_exact(h_ptr_, size_t(nnz) + 1);
  util::Vector<int32_t> e_nz;
  resize_exact(e_nz, size_t(emits));
  for (int64_t e = 0; e < emits; e++) {
    const int32_t *first = cols_.data() + row_ptr_[e_ra[e]];
    const int32_t *last = cols_.data() + row_ptr_[e_ra[e] + 1];
    const int32_t nz = int32_t(std::lower_bound(first, last, e_rb[e]) - cols_.data());
    e_nz[e] = nz;
    h_ptr_[nz + 1]++;
  }
  for (int32_t k = 0; k < nnz; k++) {
    h_ptr_[k + 1] += h_ptr_[k];
  }
  resize_exact(h_slot_, size_t(emits));
  h_coef_.clear();
  if (!unit) {
    resize_exact(h_coef_, size_t(emits));
  }
  {
    util::Vector<int32_t> cursor;
    resize_exact(cursor, size_t(nnz));
    for (int32_t k = 0; k < nnz; k++) {
      cursor[k] = h_ptr_[k];
    }
    for (int64_t e = 0; e < emits; e++) {
      const int32_t at = cursor[e_nz[e]]++;
      h_slot_[at] = e_slot[e];
      if (!unit) {
        h_coef_[at] = e_coef[e];
      }
    }
  }
  return ProblemError::None;
}

} // namespace litestl::solve
