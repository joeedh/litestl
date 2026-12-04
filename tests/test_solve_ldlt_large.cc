/* solve::Ldlt on larger grid systems (label `long`): the LSCM and cotangent
 * Laplacian matrices of grids up to 10^5 triangles. Backward error, agreement
 * with Eigen's SimplicialLDLT, and AMD's fill against Eigen's AMD. */

#include "../solve/ldlt.h"

#include "solve_test_eigen.h"
#include "test_harness.h"

#include <cinttypes>
#include <cmath>
#include <cstring>

test_init;

using namespace litestl;
using solve::Status;
using test::Csr;

namespace {

constexpr double kEps = 0x1p-52;
constexpr double kBackwardBound = 0x1p-40;
constexpr double kAgreeC = 16.0;
/* Our AMD's fill may exceed Eigen's AMD's by at most this factor. */
constexpr double kFillRatio = 1.05;

double max_abs(const double *v, int32_t n)
{
  double m = 0.0;
  for (int32_t i = 0; i < n; i++) {
    m = std::fabs(v[i]) > m ? std::fabs(v[i]) : m;
  }
  return m;
}

void check(const char *name, const Csr &a, const util::Vector<double> &b, test::FailureLog &log)
{
  log.count_case();
  solve::Ldlt ldlt;
  const Status s = ldlt.compute(a.view());
  if (!log.check(s == Status::Ok, [&] { fprintf(stderr, "%s: %s", name, solve::status_name(s)); })) {
    return;
  }
  util::Vector<double> x, r;
  x.resize(size_t(a.n));
  r.resize(size_t(a.n));
  test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}) == Status::Ok);

  solve::multiply(a.view(), x.data(), r.data());
  for (int32_t i = 0; i < a.n; i++) {
    r[i] -= b[i];
  }
  const double anorm = solve::norm_inf(a.view());
  const double be = max_abs(r.data(), a.n) / (anorm * max_abs(x.data(), a.n) + max_abs(b.data(), a.n));

  const test::EigenSparse ea = test::to_eigen(a);
  test::EigenLdltAmd eldlt(ea);
  test_assert(eldlt.info() == Eigen::Success);
  Eigen::VectorXd eb(a.n);
  for (int32_t i = 0; i < a.n; i++) {
    eb[i] = b[i];
  }
  const Eigen::VectorXd ex = eldlt.solve(eb);
  double diff = 0.0;
  for (int32_t i = 0; i < a.n; i++) {
    diff = std::fabs(x[i] - ex[i]) > diff ? std::fabs(x[i] - ex[i]) : diff;
  }
  const double kappa = anorm * ldlt.inverse_norm1_estimate();
  const double ratio = diff / max_abs(x.data(), a.n) / (kappa * kEps);
  const double fill = double(ldlt.nnz_l()) / double(test::eigen_nnz_l(eldlt));
  printf("  %-22s n %7d  nnz(L) %9" PRId64 " (%.3f of Eigen's)  backward 2^%.1f  κ̂ %.3g  diff %.3g κ̂ε\n",
         name,
         a.n,
         ldlt.nnz_l(),
         fill,
         std::log2(be),
         kappa,
         ratio);
  fflush(stdout);
  log.check(be <= kBackwardBound, [&] { fprintf(stderr, "%s: backward error %g", name, be); });
  log.check(ratio <= kAgreeC, [&] { fprintf(stderr, "%s: %g κ̂ε from Eigen", name, ratio); });
  log.check(fill <= kFillRatio, [&] { fprintf(stderr, "%s: fill %.3f of Eigen's", name, fill); });

  /* The ordering is a pure function of the pattern. */
  util::Vector<int32_t> again;
  solve::amd_order(a.view(), again);
  log.check(memcmp(again.data(), ldlt.permutation().data(), sizeof(int32_t) * size_t(a.n)) == 0,
            [&] { fprintf(stderr, "%s: AMD not deterministic", name); });
}

} // namespace

int main()
{
  test::FailureLog log("ldlt on grid systems");
  for (int64_t tris : {20000, 100000}) {
    const int32_t side = test::grid_side_for(tris);
    const test::GridMesh g = test::make_grid(side, side, 0.3, 0.5, uint64_t(tris));
    const test::System lscm = test::lscm_system(g);
    char name[64];
    snprintf(name, sizeof(name), "lscm %d tris", g.ntris());
    check(name, lscm.a, lscm.b, log);

    test::System lap = test::laplacian_system(g);
    test::SplitMix64 rng(uint64_t(tris) + 1);
    for (double &v : lap.b) {
      v = 2.0 * rng.unit() - 1.0;
    }
    snprintf(name, sizeof(name), "laplacian %d tris", g.ntris());
    check(name, lap.a, lap.b, log);
  }
  log.finish();
  return test_end();
}
