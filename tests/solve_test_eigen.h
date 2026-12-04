#pragma once

/* Eigen as the oracle for solve/ (tests and bench_ldlt only; never in the
 * library). */

#include "../extern/eigen/include/eigen5/Eigen/OrderingMethods"
#include "../extern/eigen/include/eigen5/Eigen/SparseCholesky"
#include "../extern/eigen/include/eigen5/Eigen/SparseCore"

#include "solve_test_matrices.h"

namespace litestl::test {

using EigenSparse = Eigen::SparseMatrix<double, Eigen::ColMajor, int>;
using EigenPerm = Eigen::PermutationMatrix<Eigen::Dynamic, Eigen::Dynamic, int>;

/* A Full-storage matrix as Eigen's (CSR of a symmetric matrix is its CSC). */
inline EigenSparse to_eigen(const Csr &a)
{
  Eigen::Map<const Eigen::SparseMatrix<double, Eigen::RowMajor, int>> m(
      a.n, a.n, a.row_ptr[a.n], a.row_ptr.data(), a.cols.data(), a.vals.data());
  return EigenSparse(m);
}

/* An Eigen ordering that returns a given permutation (ours), so Eigen and
 * solve::Ldlt can be compared on the same ordering. Eigen stores the ordering
 * as P⁻¹, whose indices()[k] is the row eliminated k-th: our convention. */
struct GivenOrdering {
  using PermutationType = EigenPerm;
  static inline const int32_t *perm = nullptr;
  static inline int32_t n = 0;

  template <typename MatrixType> void operator()(const MatrixType &, PermutationType &p)
  {
    p.resize(n);
    for (int32_t i = 0; i < n; i++) {
      p.indices()[i] = perm[i];
    }
  }
};

using EigenLdltAmd = Eigen::SimplicialLDLT<EigenSparse, Eigen::Lower, Eigen::AMDOrdering<int>>;
using EigenLdltGiven = Eigen::SimplicialLDLT<EigenSparse, Eigen::Lower, GivenOrdering>;

/* Eigen's AMD ordering of a, in our convention (perm[k] = row eliminated k-th). */
inline util::Vector<int32_t> eigen_amd_perm(const EigenSparse &a)
{
  EigenSparse full = a; /* already both triangles */
  EigenPerm pinv;
  Eigen::AMDOrdering<int> amd;
  amd(full, pinv);
  util::Vector<int32_t> perm;
  perm.resize(size_t(a.rows()));
  for (int32_t i = 0; i < int32_t(a.rows()); i++) {
    perm[i] = pinv.indices()[i];
  }
  return perm;
}

template <typename Ldlt> int64_t eigen_nnz_l(const Ldlt &ldlt)
{
  return int64_t(ldlt.matrixL().nestedExpression().nonZeros());
}

} // namespace litestl::test
