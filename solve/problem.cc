#include "problem.h"
#include "terms.h"

#include <climits>

namespace litestl::solve {

const char *problem_error_name(ProblemError e)
{
  switch (e) {
    case ProblemError::None:
      return "None";
    case ProblemError::BadSize:
      return "BadSize";
    case ProblemError::OutOfRange:
      return "OutOfRange";
    case ProblemError::FixedDependent:
      return "FixedDependent";
    case ProblemError::DuplicateDependent:
      return "DuplicateDependent";
    case ProblemError::ChainedDependent:
      return "ChainedDependent";
    case ProblemError::KindDimMismatch:
      return "KindDimMismatch";
    case ProblemError::TooLarge:
      return "TooLarge";
  }
  return "?";
}

Problem::Problem(int32_t blocks, int32_t block_dim)
{
  if (blocks < 0 || block_dim < 1 || int64_t(blocks) * block_dim > INT32_MAX) {
    bad_size_ = true;
    return;
  }
  blocks_ = blocks;
  dim_ = block_dim;
  fixed_.resize(size_t(blocks) * size_t(block_dim));
}

void Problem::fix(int32_t scalar)
{
  if (scalar < 0 || int64_t(scalar) >= scalars()) {
    fixed_out_of_range_ = true;
    return;
  }
  fixed_[scalar] = 1;
}

void Problem::fix_block(int32_t block)
{
  if (block < 0 || block >= blocks_) {
    fixed_out_of_range_ = true;
    return;
  }
  for (int32_t c = 0; c < dim_; c++) {
    fixed_[block * dim_ + c] = 1;
  }
}

bool Problem::is_fixed(int32_t scalar) const
{
  return scalar >= 0 && int64_t(scalar) < scalars() && fixed_[scalar];
}

void Problem::add_equality(int32_t dependent, util::span<const LinearTerm> terms, double constant)
{
  if (eq_ptr_.size() == 0) {
    eq_ptr_.append(0);
  }
  eq_dependent_.append(dependent);
  for (const LinearTerm &t : terms) {
    eq_terms_.append(t);
  }
  eq_ptr_.append(int32_t(eq_terms_.size()));
  eq_constant_.append(constant);
}

void Problem::add_kind(TermKind *kind)
{
  kinds_.append(kind);
}

ProblemError VariableMap::build(const Problem &p)
{
  role_.clear();
  free_.clear();
  exp_ptr_.clear();
  exp_index_.clear();
  exp_coef_.clear();
  unit_ = true;
  if (p.bad_size_) {
    return ProblemError::BadSize;
  }
  if (p.fixed_out_of_range_) {
    return ProblemError::OutOfRange;
  }
  const int32_t ns = int32_t(p.scalars());
  role_.resize(size_t(ns));
  for (int32_t s = 0; s < ns; s++) {
    role_[s] = p.fixed_[s] ? kFixed : 0;
  }
  const int32_t neq = p.equalities();
  for (int32_t e = 0; e < neq; e++) {
    const int32_t d = p.eq_dependent_[e];
    if (d < 0 || d >= ns) {
      return ProblemError::OutOfRange;
    }
    if (role_[d] == kFixed) {
      return ProblemError::FixedDependent;
    }
    if (role_[d] <= -2) {
      return ProblemError::DuplicateDependent;
    }
    role_[d] = -2 - e;
  }
  for (int32_t e = 0; e < neq; e++) {
    for (int32_t k = p.eq_ptr_[e]; k < p.eq_ptr_[e + 1]; k++) {
      const int32_t s = p.eq_terms_[k].scalar;
      if (s < 0 || s >= ns) {
        return ProblemError::OutOfRange;
      }
      if (role_[s] <= -2) {
        return ProblemError::ChainedDependent;
      }
    }
  }
  for (int32_t s = 0; s < ns; s++) {
    if (role_[s] == 0) {
      role_[s] = int32_t(free_.size());
      free_.append(s);
    }
  }

  exp_ptr_.resize(size_t(ns) + 1);
  exp_ptr_[0] = 0;
  for (int32_t s = 0; s < ns; s++) {
    const int32_t r = role_[s];
    if (r >= 0) {
      exp_index_.append(r);
      exp_coef_.append(1.0);
    }
    else if (r <= -2) {
      const int32_t e = -2 - r;
      for (int32_t k = p.eq_ptr_[e]; k < p.eq_ptr_[e + 1]; k++) {
        const int32_t rs = role_[p.eq_terms_[k].scalar];
        if (rs >= 0) {
          exp_index_.append(rs);
          exp_coef_.append(p.eq_terms_[k].coef);
          unit_ = false;
        }
      }
    }
    exp_ptr_[s + 1] = int32_t(exp_index_.size());
  }

  eq_dependent_ = p.eq_dependent_;
  eq_ptr_ = p.eq_ptr_;
  eq_terms_ = p.eq_terms_;
  eq_constant_ = p.eq_constant_;

  for (TermKind *kind : p.kinds_) {
    if (kind->dim() != p.dim_) {
      return ProblemError::KindDimMismatch;
    }
    for (const int32_t b : kind->blocks()) {
      if (b < 0 || b >= p.blocks_) {
        return ProblemError::OutOfRange;
      }
    }
  }
  return ProblemError::None;
}

void VariableMap::gather(const double *x, double *z) const
{
  const int32_t n = size();
  for (int32_t r = 0; r < n; r++) {
    z[r] = x[free_[r]];
  }
}

void VariableMap::recompute_dependents(double *x) const
{
  const int32_t neq = int32_t(eq_dependent_.size());
  for (int32_t e = 0; e < neq; e++) {
    double v = eq_constant_[e];
    for (int32_t k = eq_ptr_[e]; k < eq_ptr_[e + 1]; k++) {
      v += eq_terms_[k].coef * x[eq_terms_[k].scalar];
    }
    x[eq_dependent_[e]] = v;
  }
}

void VariableMap::apply(const double *x, const double *p, double t, double *out) const
{
  const int64_t ns = scalars();
  if (out != x) {
    for (int64_t s = 0; s < ns; s++) {
      out[s] = x[s];
    }
  }
  const int32_t n = size();
  for (int32_t r = 0; r < n; r++) {
    out[free_[r]] = x[free_[r]] + t * p[r];
  }
  recompute_dependents(out);
}

void VariableMap::expand(const double *p, double *dx) const
{
  const int32_t ns = int32_t(scalars());
  for (int32_t s = 0; s < ns; s++) {
    double v = 0.0;
    for (int32_t k = exp_ptr_[s]; k < exp_ptr_[s + 1]; k++) {
      v += exp_coef_[k] * p[exp_index_[k]];
    }
    dx[s] = v;
  }
}

} // namespace litestl::solve
