/* solve::Ldlt, solve::SupernodalLdlt and solve::amd_order: backward error,
 * agreement with Eigen's SimplicialLDLT, statuses, multiple right-hand sides,
 * refactorization, AMD's permutations, and a determinism golden. The larger
 * matrices are in test_solve_ldlt_large (label `long`). */

#include "../solve/ldlt.h"
#include "../solve/supernodal.h"
#include "../util/hash128.h"
#include "../util/task.h"

#include "solve_test_eigen.h"
#include "test_harness.h"

#include <cinttypes>
#include <cmath>
#include <cstring>
#include <utility>

test_init;

using namespace litestl;
using solve::Status;
using test::Csr;

namespace {

constexpr double kEps = 0x1p-52;
constexpr double kBackwardBound = 0x1p-40;
/* Agreement with Eigen: |x − x_eigen| / |x| <= kAgreeC · κ̂ · ε. */
constexpr double kAgreeC = 16.0;

struct Named {
  const char *name;
  Csr a;
};

util::Vector<Named> suite()
{
  util::Vector<Named> s;
  s.append({"dominant-50", test::random_spd_dominant(50, 6, 1)});
  s.append({"dominant-2000", test::random_spd_dominant(2000, 8, 2)});
  s.append({"gram-400", test::random_spd_gram(400, 1e-6, 3)});
  s.append({"gram-3000", test::random_spd_gram(3000, 1e-3, 4)});
  s.append({"lscm-flat-12x9", test::lscm_system(test::make_grid(12, 9, 0.3, 0.0, 5)).a});
  s.append({"lscm-40x40", test::lscm_system(test::make_grid(40, 40, 0.3, 0.5, 6)).a});
  s.append({"laplacian-60x50", test::laplacian_system(test::make_grid(60, 50, 0.3, 0.4, 7)).a});
  return s;
}

util::Vector<double> random_vector(int32_t n, uint64_t seed)
{
  test::SplitMix64 rng(seed);
  util::Vector<double> v;
  v.resize(size_t(n));
  for (int32_t i = 0; i < n; i++) {
    v[i] = 2.0 * rng.unit() - 1.0;
  }
  return v;
}

double max_abs(const double *v, int32_t n)
{
  double m = 0.0;
  for (int32_t i = 0; i < n; i++) {
    m = std::fabs(v[i]) > m ? std::fabs(v[i]) : m;
  }
  return m;
}

/* ‖Ax − b‖∞ / (‖A‖∞‖x‖∞ + ‖b‖∞) */
double backward_error(const Csr &a, const double *x, const double *b)
{
  util::Vector<double> r;
  r.resize(size_t(a.n));
  solve::multiply(a.view(), x, r.data());
  for (int32_t i = 0; i < a.n; i++) {
    r[i] -= b[i];
  }
  return max_abs(r.data(), a.n) /
         (solve::norm_inf(a.view()) * max_abs(x, a.n) + max_abs(b, a.n));
}

bool is_permutation(util::span<const int32_t> p, int32_t n)
{
  if (int32_t(p.size()) != n) {
    return false;
  }
  util::Vector<uint8_t> seen;
  seen.resize(size_t(n));
  for (int32_t i : p) {
    if (i < 0 || i >= n || seen[i]) {
      return false;
    }
    seen[i] = 1;
  }
  return true;
}

bool all_zero(const util::Vector<double> &v)
{
  for (double x : v) {
    if (x != 0.0) {
      return false;
    }
  }
  return true;
}

template <typename T> bool same_bits(util::span<const T> a, util::span<const T> b)
{
  return a.size() == b.size() && (a.empty() || memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

bool same_factor(const solve::Ldlt &x, const solve::Ldlt &y)
{
  return same_bits(x.permutation(), y.permutation()) && same_bits(x.etree(), y.etree()) &&
         same_bits(x.l_col_ptr(), y.l_col_ptr()) && same_bits(x.l_rows(), y.l_rows()) &&
         same_bits(x.l_values(), y.l_values()) && same_bits(x.d(), y.d());
}

void hash_factor(hash::Hasher128 &h, const solve::Ldlt &f)
{
  h.i32(f.size());
  h.i64(f.nnz_l());
  for (int32_t v : f.permutation()) {
    h.i32(v);
  }
  for (int32_t v : f.etree()) {
    h.i32(v);
  }
  for (int64_t v : f.l_col_ptr()) {
    h.i64(v);
  }
  for (int32_t v : f.l_rows()) {
    h.i32(v);
  }
  for (double v : f.l_values()) {
    h.f64_bits(v);
  }
  for (double v : f.d()) {
    h.f64_bits(v);
  }
}

bool same_factor(const solve::SupernodalLdlt &x, const solve::SupernodalLdlt &y)
{
  return same_bits(x.permutation(), y.permutation()) && same_bits(x.l_values(), y.l_values()) &&
         same_bits(x.d(), y.d());
}

/* L's true entries below the diagonal. */
int64_t true_nnz_l(const solve::Ldlt &f)
{
  return f.nnz_l();
}
int64_t true_nnz_l(const solve::SupernodalLdlt &f)
{
  return f.nnz_l_structural();
}

/* The failing pivot is row r of A, at its place in permutation(). */
template <typename F> bool pivot_is_row(const F &f, int32_t r)
{
  const int32_t k = f.info().pivot;
  return f.info().pivot_row == r && k >= 0 && k < f.size() && f.permutation()[k] == r;
}

/* d for row r of A. */
template <typename F> double d_of_row(const F &f, int32_t r)
{
  for (int32_t k = 0; k < f.size(); k++) {
    if (f.permutation()[k] == r) {
      return f.d()[k];
    }
  }
  return NAN;
}

template <typename F> void test_backward_error()
{
  test::FailureLog log("backward error <= 2^-40");
  double worst = 0.0;
  for (const Named &m : suite()) {
    const Csr upper = test::upper_of(m.a);
    const Csr *variants[2] = {&m.a, nullptr};
    for (const Csr *a : variants) {
      const Csr &mat = a ? *a : upper;
      F ldlt;
      log.count_case();
      const Status s = ldlt.compute(mat.view());
      if (!log.check(s == Status::Ok, [&] { fprintf(stderr, "%s: %s", m.name, solve::status_name(s)); })) {
        continue;
      }
      const util::Vector<double> b = random_vector(mat.n, 11);
      util::Vector<double> x;
      x.resize(size_t(mat.n));
      test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}) == Status::Ok);
      const double be = backward_error(m.a, x.data(), b.data());
      worst = be > worst ? be : worst;
      log.check(be <= kBackwardBound, [&] {
        fprintf(stderr, "%s (%s): backward error %g", m.name, a ? "full" : "upper", be);
      });
    }
  }
  printf("  worst backward error %.3g (2^%.1f)\n", worst, std::log2(worst));
  log.finish();
}

template <typename F> void test_upper_matches_full()
{
  for (const Named &m : suite()) {
    F full, upper;
    const Csr u = test::upper_of(m.a);
    test_assert(full.compute(m.a.view()) == Status::Ok);
    test_assert(upper.compute(u.view()) == Status::Ok);
    test_assert(same_factor(full, upper));
  }
}

template <typename F> void test_vs_eigen()
{
  test::FailureLog log("agreement with Eigen SimplicialLDLT within c κ̂ ε");
  double worst_ratio = 0.0;
  for (const Named &m : suite()) {
    log.count_case();
    F ldlt;
    test_assert(ldlt.compute(m.a.view()) == Status::Ok);
    const util::Vector<double> b = random_vector(m.a.n, 12);
    util::Vector<double> x;
    x.resize(size_t(m.a.n));
    test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}) == Status::Ok);

    const test::EigenSparse ea = test::to_eigen(m.a);
    test::EigenLdltAmd eldlt(ea);
    test_assert(eldlt.info() == Eigen::Success);
    Eigen::VectorXd eb(m.a.n);
    for (int32_t i = 0; i < m.a.n; i++) {
      eb[i] = b[i];
    }
    const Eigen::VectorXd ex = eldlt.solve(eb);

    const double kappa = solve::norm_inf(m.a.view()) * ldlt.inverse_norm1_estimate();
    double diff = 0.0;
    for (int32_t i = 0; i < m.a.n; i++) {
      diff = std::fabs(x[i] - ex[i]) > diff ? std::fabs(x[i] - ex[i]) : diff;
    }
    const double rel = diff / max_abs(x.data(), m.a.n);
    const double ratio = rel / (kappa * kEps);
    worst_ratio = ratio > worst_ratio ? ratio : worst_ratio;
    printf("  %-16s n %6d  nnz(L) %8" PRId64 " (Eigen %8" PRId64 ", %.3f)  κ̂ %.3g  rel diff %.3g  "
           "= %.3g κ̂ε\n",
           m.name,
           m.a.n,
           ldlt.nnz_l(),
           test::eigen_nnz_l(eldlt),
           double(ldlt.nnz_l()) / double(test::eigen_nnz_l(eldlt)),
           kappa,
           rel,
           ratio);
    log.check(ratio <= kAgreeC, [&] { fprintf(stderr, "%s: %g κ̂ε", m.name, ratio); });

    /* Given Eigen's ordering, the symbolic analysis must match Eigen's. */
    const util::Vector<int32_t> eperm = test::eigen_amd_perm(ea);
    F same_order;
    test_assert(same_order.analyze(m.a.view(), {eperm.data(), eperm.size()}) == Status::Ok);
    test_assert(true_nnz_l(same_order) == test::eigen_nnz_l(eldlt));
  }
  printf("  worst agreement %.3g κ̂ε (bound %g)\n", worst_ratio, kAgreeC);
  log.finish();
}

/* The estimate is a lower bound on ‖A⁻¹‖₁, and within a factor 3 here. */
template <typename F> void test_condition_estimate()
{
  for (uint64_t seed = 0; seed < 6; seed++) {
    const Csr a = seed < 3 ? test::random_spd_dominant(60, 6, 100 + seed) :
                             test::random_spd_gram(60, 1e-4, 100 + seed);
    F ldlt;
    test_assert(ldlt.compute(a.view()) == Status::Ok);
    util::Vector<double> e, col;
    e.resize(size_t(a.n));
    col.resize(size_t(a.n));
    double exact = 0.0;
    for (int32_t j = 0; j < a.n; j++) {
      e[j] = 1.0;
      test_assert(ldlt.solve({e.data(), e.size()}, {col.data(), col.size()}) == Status::Ok);
      e[j] = 0.0;
      double s = 0.0;
      for (int32_t i = 0; i < a.n; i++) {
        s += std::fabs(col[i]);
      }
      exact = s > exact ? s : exact;
    }
    const double est = ldlt.inverse_norm1_estimate();
    if (!(est <= exact * (1.0 + 1e-12) && est >= exact / 3.0)) {
      fprintf(stderr, "estimate %g, exact %g\n", est, exact);
    }
    test_assert(est <= exact * (1.0 + 1e-12) && est >= exact / 3.0);
  }
}

/* On a flat grid the conformal map is the identity, and LSCM must find it. */
template <typename F> void test_flat_lscm_is_identity()
{
  const test::Mesh g = test::make_grid(20, 15, 0.3, 0.0, 9);
  const test::System sys = test::lscm_system(g);
  const test::Pinned pins = test::pin_vertices(g, {0, g.nx});
  F ldlt;
  test_assert(ldlt.compute(sys.a.view()) == Status::Ok);
  util::Vector<double> x;
  x.resize(size_t(sys.a.n));
  test_assert(ldlt.solve({sys.b.data(), sys.b.size()}, {x.data(), x.size()}) == Status::Ok);
  const double kappa = solve::norm_inf(sys.a.view()) * ldlt.inverse_norm1_estimate();
  double err = 0.0;
  for (int32_t v = 0; v < g.verts(); v++) {
    const int32_t f = pins.free_index[v];
    if (f < 0) {
      continue;
    }
    for (int c = 0; c < 2; c++) {
      const double d = std::fabs(x[2 * f + c] - g.pos[3 * v + c]);
      err = d > err ? d : err;
    }
  }
  const double bound = kAgreeC * kappa * kEps * 21.0;
  if (err > bound) {
    fprintf(stderr, "flat LSCM: error %g, bound %g\n", err, bound);
  }
  test_assert(err <= bound);
}

Csr from_dense(int32_t n, const double *m)
{
  util::Vector<test::Triplet> t;
  for (int32_t i = 0; i < n; i++) {
    for (int32_t j = 0; j < n; j++) {
      if (m[i * n + j] != 0.0 || i == j) {
        t.append({i, j, m[i * n + j]});
      }
    }
  }
  return test::csr_from_triplets(n, t);
}

template <typename F> void expect_zero_solution(const F &ldlt, int32_t n, Status expect)
{
  util::Vector<double> b, x;
  b.resize(size_t(n));
  x.resize(size_t(n));
  for (int32_t i = 0; i < n; i++) {
    b[i] = 1.0;
    x[i] = std::nan("");
  }
  test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}) == expect);
  test_assert(all_zero(x));
}

template <typename F> void test_statuses()
{
  typename F::Options natural;
  natural.ordering = solve::Ordering::Natural;

  /* A zero pivot. */
  {
    const double m[] = {1, 0, 0, 0, 0, 0, 0, 0, 1};
    const Csr a = from_dense(3, m);
    F ldlt(natural);
    test_assert(ldlt.compute(a.view()) == Status::Singular);
    test_assert(pivot_is_row(ldlt, 1));
    expect_zero_solution(ldlt, 3, Status::Singular);
  }
  /* A pivot that is 0 only up to rounding: an unpinned Laplacian. Then the
   * regularization hook makes it factorizable. */
  {
    const test::System sys = test::laplacian_system(test::make_grid(9, 8, 0.3, 0.4, 21), false);
    F ldlt;
    test_assert(ldlt.compute(sys.a.view()) == Status::Singular);
    test_assert(std::fabs(ldlt.info().pivot_value) <= ldlt.info().threshold);
    expect_zero_solution(ldlt, sys.a.n, Status::Singular);
    test_assert(ldlt.factorize(sys.a.view(), 0x1p-30) == Status::Ok);
    test_assert(ldlt.info().shift == 0x1p-30 * ldlt.info().max_diag);
    util::Vector<double> b = random_vector(sys.a.n, 5), x;
    x.resize(b.size());
    test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}) == Status::Ok);
    /* The solve is of A + shift·I. */
    Csr shifted = sys.a;
    for (int32_t i = 0; i < shifted.n; i++) {
      shifted.vals[shifted.find(i, i)] += ldlt.info().shift;
    }
    test_assert(backward_error(shifted, x.data(), b.data()) <= kBackwardBound);
  }
  /* The zero matrix. */
  {
    const double m[] = {0, 0, 0, 0};
    const Csr a = from_dense(2, m);
    F ldlt;
    test_assert(ldlt.compute(a.view()) == Status::Singular);
  }
  /* Indefinite: a negative pivot, directly and after elimination. */
  {
    const double m[] = {2, 0, 0, -1};
    const Csr a = from_dense(2, m);
    F ldlt(natural);
    test_assert(ldlt.compute(a.view()) == Status::Indefinite);
    test_assert(ldlt.info().pivot_row == 1 && ldlt.info().pivot_value == -1.0);
    expect_zero_solution(ldlt, 2, Status::Indefinite);
    const double m2[] = {1, 2, 2, 1}; /* eigenvalues 3, −1; pivots 1, −3 */
    const Csr a2 = from_dense(2, m2);
    test_assert(ldlt.compute(a2.view()) == Status::Indefinite);
    test_assert(ldlt.info().pivot_value == -3.0);
  }
  {
    Csr a = test::random_spd_dominant(300, 6, 22);
    a.vals[a.find(77, 77)] = -50.0;
    F ldlt;
    test_assert(ldlt.compute(a.view()) == Status::Indefinite);
  }
  /* NotFinite: NaN or infinity in the matrix or the right-hand side. */
  {
    Csr a = test::random_spd_dominant(200, 6, 23);
    F ldlt;
    test_assert(ldlt.compute(a.view()) == Status::Ok);
    const int32_t off = a.row_ptr[10] + (a.cols[a.row_ptr[10]] == 10 ? 1 : 0);
    const double keep = a.vals[off];
    a.vals[off] = std::nan("");
    test_assert(ldlt.factorize(a.view()) == Status::NotFinite);
    expect_zero_solution(ldlt, a.n, Status::NotFinite);
    a.vals[off] = keep;
    a.vals[a.find(5, 5)] = INFINITY;
    test_assert(ldlt.factorize(a.view()) == Status::NotFinite);
    a.vals[a.find(5, 5)] = 20.0;
    test_assert(ldlt.factorize(a.view()) == Status::Ok);
    util::Vector<double> b = random_vector(a.n, 1), x;
    x.resize(b.size());
    b[17] = std::nan("");
    test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}) == Status::NotFinite);
    test_assert(all_zero(x));
    /* Overflow in the result. */
    b[17] = 1e308;
    for (int32_t i = 0; i < a.n; i++) {
      b[i] = 1e308;
    }
    const Status s = ldlt.solve({b.data(), b.size()}, {x.data(), x.size()});
    test_assert(s == Status::Ok || (s == Status::NotFinite && all_zero(x)));
    for (double v : x) {
      test_assert(std::isfinite(v));
    }
  }
  /* InvalidInput. */
  {
    const Csr a = test::random_spd_dominant(40, 6, 24);
    F ldlt;
    expect_zero_solution(ldlt, a.n, Status::InvalidInput); /* nothing factored */
    test_assert(ldlt.factorize(a.view()) == Status::InvalidInput); /* not analyzed */

    Csr bad = a;
    std::swap(bad.cols[bad.row_ptr[3]], bad.cols[bad.row_ptr[3] + 1]);
    test_assert(ldlt.analyze(bad.view()) == Status::InvalidInput);
    test_assert(ldlt.info().pattern_error == solve::PatternError::UnsortedOrDuplicate);

    bad = a;
    bad.cols[bad.row_ptr[4]] = 1000;
    test_assert(ldlt.analyze(bad.view()) == Status::InvalidInput);
    test_assert(ldlt.info().pattern_error == solve::PatternError::ColumnOutOfRange);

    const double asym[] = {1, 1, 0, 0, 1, 0, 0, 0, 1};
    const Csr as = from_dense(3, asym);
    test_assert(ldlt.analyze(as.view()) == Status::InvalidInput);
    test_assert(ldlt.info().pattern_error == solve::PatternError::NotSymmetric);
    const double low[] = {1, 0, 0, 1, 1, 0, 0, 0, 1};
    Csr lower = from_dense(3, low);
    lower.storage = solve::Storage::Upper;
    test_assert(ldlt.analyze(lower.view()) == Status::InvalidInput);
    test_assert(ldlt.info().pattern_error == solve::PatternError::LowerEntry);

    /* check_pattern's symmetry check against a dense one, on random
     * patterns with an entry or two dropped or added. */
    {
      test::SplitMix64 rng(0x5eed);
      test::FailureLog log("check_pattern");
      for (int32_t c = 0; c < 2000; c++) {
        const int32_t n = int32_t(rng.range(1, 9));
        util::Vector<uint8_t> d;
        d.resize(size_t(n * n));
        for (int32_t i = 0; i < n; i++) {
          for (int32_t j = 0; j <= i; j++) {
            const uint8_t e = i == j || rng.below(3) == 0;
            d[i * n + j] = d[j * n + i] = e;
          }
        }
        const int32_t flips = int32_t(rng.range(0, 2));
        for (int32_t f = 0; f < flips; f++) {
          const size_t k = rng.below(uint64_t(n * n));
          d[k] ^= 1;
        }
        bool sym = true;
        Csr m;
        m.n = n;
        m.row_ptr.append(0);
        for (int32_t i = 0; i < n; i++) {
          for (int32_t j = 0; j < n; j++) {
            sym &= d[i * n + j] == d[j * n + i];
            if (d[i * n + j]) {
              m.cols.append(j);
              m.vals.append(1.0);
            }
          }
          m.row_ptr.append(int32_t(m.cols.size()));
        }
        const solve::PatternError want =
            sym ? solve::PatternError::None : solve::PatternError::NotSymmetric;
        log.count_case();
        log.check(solve::check_pattern(m.view()) == want,
                  [&] { fprintf(stderr, "case %d, n %d", c, n); });
      }
      log.finish();
    }

    util::Vector<int32_t> perm;
    for (int32_t i = 0; i < a.n; i++) {
      perm.append(i);
    }
    perm[5] = 6;
    test_assert(ldlt.analyze(a.view(), {perm.data(), perm.size()}) == Status::InvalidInput);
    test_assert(ldlt.analyze(a.view(), {perm.data(), perm.size() - 1}) == Status::InvalidInput);

    /* A pattern other than the analyzed one. */
    test_assert(ldlt.analyze(a.view()) == Status::Ok);
    const Csr other = test::random_spd_dominant(40, 6, 25);
    test_assert(ldlt.factorize(other.view()) == Status::InvalidInput);
    test_assert(ldlt.factorize(a.view(), -1.0) == Status::InvalidInput);
    test_assert(ldlt.factorize(a.view(), std::nan("")) == Status::InvalidInput);
    test_assert(ldlt.factorize(a.view()) == Status::Ok);
    util::Vector<double> b = random_vector(a.n, 2), x;
    x.resize(b.size());
    test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}, 0) == Status::InvalidInput);
    test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}, 2) == Status::InvalidInput);
    test_assert(all_zero(x));
  }
  /* Sizes 0 and 1. */
  {
    const Csr empty = from_dense(0, nullptr);
    F ldlt;
    test_assert(ldlt.compute(empty.view()) == Status::Ok);
    test_assert(ldlt.solve({}, {}) == Status::Ok);
    const double one[] = {4.0};
    const Csr a = from_dense(1, one);
    test_assert(ldlt.compute(a.view()) == Status::Ok);
    double b = 2.0, x = 0.0;
    test_assert(ldlt.solve({&b, 1}, {&x, 1}) == Status::Ok && x == 0.5);
  }
}

/* The pivot rule is per column (LdltOptions::pivot_rel): a healthy small pivot
 * on a matrix whose diagonal spans many orders of magnitude is accepted, where
 * a threshold relative to max_i |a_ii| alone rejected it. pivot_floor_rel =
 * pivot_rel gives that older rule back. */
template <typename F> void test_pivot_rule()
{
  typename F::Options natural;
  natural.ordering = solve::Ordering::Natural;
  typename F::Options old_rule = natural;
  old_rule.pivot_floor_rel = old_rule.pivot_rel;

  /* Pivots 1.8e12, 4 and 4 − 3.2²/4 = 1.44, below 2⁻⁴⁰ · 1.8e12 ≈ 1.64. */
  {
    const double m[] = {1.8e12, 0, 0, 0, 4, 3.2, 0, 3.2, 4};
    const Csr a = from_dense(3, m);
    F ldlt(natural);
    test_assert(ldlt.compute(a.view()) == Status::Ok);
    test_assert(d_of_row(ldlt, 2) <= 0x1p-40 * 1.8e12);
    test_assert(ldlt.info().threshold == 0x1p-60 * 1.8e12);
    const double b[] = {1.8e12, 7.2, 7.2};
    double x[3];
    test_assert(ldlt.solve({b, 3}, {x, 3}) == Status::Ok);
    test_assert(backward_error(a, x, b) <= kBackwardBound);

    F old(old_rule);
    test_assert(old.compute(a.view()) == Status::Singular);
    test_assert(pivot_is_row(old, 2) && old.info().threshold == 0x1p-40 * 1.8e12);
  }
  /* A pinned Laplacian scaled S L S, with S = 2^e and e rising from 0 to 21
   * across the grid: the diagonal spans over 10¹², and each pivot is S_kk²
   * times L's. */
  {
    const test::Mesh g = test::make_grid(30, 24, 0.3, 0.4, 31);
    test::System sys = test::laplacian_system(g);
    const test::Pinned pins = test::pin_vertices(g, {0, g.nx});
    util::Vector<int32_t> e;
    e.resize(size_t(sys.a.n));
    for (int32_t v = 0; v < g.verts(); v++) {
      if (pins.free_index[v] >= 0) {
        e[pins.free_index[v]] = (21 * (v % (g.nx + 1))) / g.nx;
      }
    }
    Csr &a = sys.a;
    double lo = INFINITY, hi = 0.0;
    for (int32_t i = 0; i < a.n; i++) {
      for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
        a.vals[p] = std::ldexp(a.vals[p], e[i] + e[a.cols[p]]);
      }
      const double d = a.vals[a.find(i, i)];
      lo = d < lo ? d : lo;
      hi = d > hi ? d : hi;
    }
    test_assert(hi / lo > 1e12);

    F ldlt;
    test_assert(ldlt.compute(a.view()) == Status::Ok);
    double min_d = INFINITY;
    for (double d : ldlt.d()) {
      min_d = d < min_d ? d : min_d;
    }
    test_assert(min_d <= 0x1p-40 * ldlt.info().max_diag);
    util::Vector<double> b = random_vector(a.n, 32), x;
    x.resize(b.size());
    test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}) == Status::Ok);
    test_assert(backward_error(a, x.data(), b.data()) <= kBackwardBound);

    typename F::Options amd_old;
    amd_old.pivot_floor_rel = amd_old.pivot_rel;
    F old(amd_old);
    test_assert(old.compute(a.view()) == Status::Singular);
  }
  /* The per-column term: d_1 = 2⁻⁵², below 2⁻⁴⁰ · a_11 but far above the
   * floor 2⁻⁶⁰ · max_i |a_ii|. */
  {
    const double c = 0x1p-5, a11 = 0x1p-10 + 0x1p-52;
    const double m[] = {1, c, c, a11};
    const Csr a = from_dense(2, m);
    F ldlt(natural);
    test_assert(ldlt.compute(a.view()) == Status::Singular);
    test_assert(pivot_is_row(ldlt, 1) && ldlt.info().pivot_value == 0x1p-52);
    test_assert(ldlt.info().threshold == 0x1p-40 * a11);
  }
  /* No stored a_kk: the floor alone decides. d_1 = 0 − 1 is Indefinite. */
  {
    util::Vector<test::Triplet> t;
    t.append({0, 0, 1.0});
    t.append({0, 1, 1.0});
    t.append({1, 0, 1.0});
    const Csr a = test::csr_from_triplets(2, t);
    F ldlt(natural);
    test_assert(ldlt.compute(a.view()) == Status::Indefinite);
    test_assert(pivot_is_row(ldlt, 1) && ldlt.info().threshold == 0x1p-60);
  }
}

template <typename F> void test_multi_rhs()
{
  const test::System sys = test::laplacian_system(test::make_grid(30, 25, 0.3, 0.4, 31));
  const int32_t n = sys.a.n;
  F ldlt;
  test_assert(ldlt.compute(sys.a.view()) == Status::Ok);
  for (int32_t nrhs : {2, 3, 5}) {
    const util::Vector<double> b = random_vector(n * nrhs, 40 + nrhs);
    util::Vector<double> x, one;
    x.resize(b.size());
    one.resize(size_t(n));
    test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}, nrhs) == Status::Ok);
    for (int32_t c = 0; c < nrhs; c++) {
      test_assert(ldlt.solve({b.data() + c * n, size_t(n)}, {one.data(), one.size()}) == Status::Ok);
      test_assert(memcmp(one.data(), x.data() + c * n, sizeof(double) * n) == 0);
    }
    /* In place. */
    util::Vector<double> inplace = b;
    test_assert(ldlt.solve({inplace.data(), inplace.size()}, {inplace.data(), inplace.size()}, nrhs) ==
                Status::Ok);
    test_assert(memcmp(inplace.data(), x.data(), sizeof(double) * x.size()) == 0);
  }
}

/* New values on the analyzed pattern give the same bits as a fresh compute,
 * also after a failed factorization. */
template <typename F> void test_refactor()
{
  Csr a = test::random_spd_dominant(500, 8, 50);
  F reused;
  test_assert(reused.compute(a.view()) == Status::Ok);
  for (int round = 0; round < 4; round++) {
    test::SplitMix64 rng(60 + round);
    for (double &v : a.vals) {
      v *= 0.5 + rng.unit();
    }
    for (int32_t i = 0; i < a.n; i++) {
      double s = 0.0;
      for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
        s += a.cols[p] != i ? std::fabs(a.vals[p]) : 0.0;
      }
      a.vals[a.find(i, i)] = s + 1.0;
    }
    if (round == 2) {
      const double keep = a.vals[a.find(9, 9)];
      a.vals[a.find(9, 9)] = -1.0;
      test_assert(reused.factorize(a.view()) == Status::Indefinite);
      a.vals[a.find(9, 9)] = keep;
    }
    test_assert(reused.factorize(a.view()) == Status::Ok);
    F fresh;
    test_assert(fresh.compute(a.view()) == Status::Ok);
    test_assert(same_factor(reused, fresh));
  }
}

/* An ordering passed in gives the same factor as the same ordering computed.
 * (SupernodalLdlt's permutation() is not a fixed point: passed back, it gives
 * another valid factor, since the relaxed supernodes reorder it again.) */
template <typename F> void test_given_ordering()
{
  const Csr a = test::lscm_system(test::make_grid(15, 12, 0.3, 0.5, 70)).a;
  typename F::Options opt;
  opt.ordering = solve::Ordering::Amd;
  F amd(opt);
  test_assert(amd.compute(a.view()) == Status::Ok);
  util::Vector<int32_t> perm;
  test_assert(solve::amd_order(a.view(), perm) == solve::PatternError::None);
  F given;
  test_assert(given.analyze(a.view(), {perm.data(), perm.size()}) == Status::Ok);
  test_assert(given.factorize(a.view()) == Status::Ok);
  test_assert(same_factor(amd, given));
}

Csr pattern_from_edges(int32_t n, const util::Vector<int32_t> &edges)
{
  util::Vector<test::Triplet> t;
  for (int32_t i = 0; i < n; i++) {
    t.append({i, i, 1.0});
  }
  for (size_t e = 0; e + 1 < edges.size(); e += 2) {
    if (edges[e] != edges[e + 1]) {
      t.append({edges[e], edges[e + 1], 1.0});
      t.append({edges[e + 1], edges[e], 1.0});
    }
  }
  Csr m = test::csr_from_triplets(n, t);
  /* Diagonally dominant, so any ordering factors. */
  for (int32_t i = 0; i < n; i++) {
    for (int32_t p = m.row_ptr[i]; p < m.row_ptr[i + 1]; p++) {
      m.vals[p] = m.cols[p] == i ? 2.0 * double(m.row_ptr[i + 1] - m.row_ptr[i]) : -1.0;
    }
  }
  return m;
}

void test_amd()
{
  /* Edge cases. */
  util::Vector<int32_t> perm;
  {
    const Csr empty = from_dense(0, nullptr);
    test_assert(solve::amd_order(empty.view(), perm) == solve::PatternError::None && perm.size() == 0);
    for (int32_t n : {1, 2, 3, 17}) {
      const Csr diag = pattern_from_edges(n, {});
      test_assert(solve::amd_order(diag.view(), perm) == solve::PatternError::None);
      test_assert(is_permutation({perm.data(), perm.size()}, n));
    }
  }
  /* A path has a zero-fill ordering; AMD must find one. */
  {
    util::Vector<int32_t> edges;
    for (int32_t i = 0; i + 1 < 500; i++) {
      edges.append(i);
      edges.append(i + 1);
    }
    const Csr path = pattern_from_edges(500, edges);
    solve::Ldlt ldlt;
    test_assert(ldlt.compute(path.view()) == Status::Ok);
    test_assert(ldlt.nnz_l() == 499);
  }
  /* A star's centre is a dense row: it goes last. */
  {
    util::Vector<int32_t> edges;
    for (int32_t i = 1; i < 300; i++) {
      edges.append(0);
      edges.append(i);
    }
    const Csr star = pattern_from_edges(300, edges);
    solve::AmdInfo info;
    test_assert(solve::amd_order(star.view(), perm, {}, &info) == solve::PatternError::None);
    test_assert(info.dense_rows == 1 && perm[299] == 0);
    solve::AmdOptions no_dense;
    no_dense.dense_alpha = -1.0;
    test_assert(solve::amd_order(star.view(), perm, no_dense, &info) == solve::PatternError::None);
    test_assert(info.dense_rows == 0 && is_permutation({perm.data(), perm.size()}, 300));
    solve::Ldlt ldlt;
    test_assert(ldlt.compute(star.view()) == Status::Ok && ldlt.nnz_l() == 299);
  }
  /* Pattern only (no values), and an invalid pattern. */
  {
    Csr a = test::random_spd_dominant(100, 6, 80);
    solve::CsrView v = a.view();
    v.vals = nullptr;
    test_assert(solve::amd_order(v, perm) == solve::PatternError::None);
    a.cols[a.row_ptr[2]] = -1;
    test_assert(solve::amd_order(a.view(), perm) == solve::PatternError::ColumnOutOfRange);
    test_assert(perm.size() == 0);
  }
  /* Random graphs: a permutation, deterministic, the same from either storage,
   * and a valid factorization. Some graphs need a garbage collection. */
  test::FailureLog log("amd random graphs");
  test::SplitMix64 rng(81);
  int32_t gcs = 0, merged = 0, mass = 0;
  const int64_t ncases = test::cases(300);
  for (int64_t c = 0; c < ncases; c++) {
    /* The first third of the cases are small graphs, as before at 300 cases (c < 100). A fixed
     * "c < 100" left no large case at all when LITESTL_TEST_SCALE_DIV=4 (the sanitizer presets) cut
     * the run to 75, so there was no garbage collection and the assertion below failed. */
    const int32_t n = int32_t(1 + rng.below(c < ncases / 3 ? 30 : 600));
    const int32_t m = int32_t(rng.below(uint64_t(n) * (1 + rng.below(8))));
    util::Vector<int32_t> edges;
    for (int32_t e = 0; e < m; e++) {
      const int32_t u = int32_t(rng.below(uint64_t(n)));
      /* Mostly local edges, like a mesh, plus a few long ones. */
      const int32_t span = rng.below(10) == 0 ? n : 1 + int32_t(rng.below(8));
      const int32_t v = int32_t((u + rng.below(uint64_t(span))) % uint64_t(n));
      edges.append(u);
      edges.append(v);
    }
    const Csr a = pattern_from_edges(n, edges);
    util::Vector<int32_t> p1, p2, p3;
    solve::AmdInfo info;
    solve::amd_order(a.view(), p1, {}, &info);
    solve::amd_order(a.view(), p2);
    solve::amd_order(test::upper_of(a).view(), p3);
    gcs += info.garbage_collections;
    merged += info.merged;
    mass += info.mass_eliminated;
    log.count_case();
    log.check(is_permutation({p1.data(), p1.size()}, n), [&] { fprintf(stderr, "case %d: not a permutation", int(c)); });
    log.check(same_bits<int32_t>({p1.data(), p1.size()}, {p2.data(), p2.size()}) &&
                  same_bits<int32_t>({p1.data(), p1.size()}, {p3.data(), p3.size()}),
              [&] { fprintf(stderr, "case %d: not deterministic", int(c)); });
    solve::Ldlt ldlt;
    const Status s = ldlt.compute(a.view());
    log.check(s == Status::Ok, [&] { fprintf(stderr, "case %d: %s", int(c), solve::status_name(s)); });
  }
  printf("  random graphs: %d garbage collections, %d merges, %d mass eliminations\n", gcs, merged, mass);
  test_assert(gcs > 0 && merged > 0 && mass > 0);
  log.finish();
}

/* Pinned: the factors' bytes of a fixed workload, at 1, 2 and 8 threads.
 * The factorization is serial, so the thread count can't matter; the golden
 * catches any change of ordering, arithmetic or compiler behaviour. Change it
 * only deliberately, in the commit that needs it. */
void test_determinism_golden()
{
  const hash::Hash128 expected = {0x94567b9cad065f8aull, 0xb338ae91bfd1d33dull};
  hash::Hash128 first{};
  for (int bands : {1, 2, 8}) {
    task::ScopedBandCount scope(bands);
    hash::Hasher128 h(hash::DomainTag::Test);
    const Csr lscm = test::lscm_system(test::make_grid(30, 24, 0.3, 0.5, 90)).a;
    const Csr lap = test::laplacian_system(test::make_grid(40, 33, 0.3, 0.4, 91)).a;
    const Csr gram = test::random_spd_gram(700, 1e-4, 92);
    for (const Csr *a : {&lscm, &lap, &gram}) {
      solve::Ldlt ldlt;
      test_assert(ldlt.compute(a->view()) == Status::Ok);
      hash_factor(h, ldlt);
      const util::Vector<double> b = random_vector(a->n * 2, 93);
      util::Vector<double> x;
      x.resize(b.size());
      test_assert(ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}, 2) == Status::Ok);
      for (double v : x) {
        h.f64_bits(v);
      }
      h.f64_bits(ldlt.inverse_norm1_estimate());
    }
    const hash::Hash128 value = h.finish();
    if (bands == 1) {
      first = value;
      if (getenv("LITESTL_PRINT_GOLDENS")) {
        printf("ldlt digest = {0x%016" PRIx64 "ull, 0x%016" PRIx64 "ull}\n", value.lo, value.hi);
        fflush(stdout);
      }
    }
    test_assert(value == first);
  }
  if (first != expected) {
    fprintf(stderr, "ldlt digest changed: %s\n", first.hex().c_str());
  }
  test_assert(first == expected);
}

/* The tests both factorizations share (documentation/supernodal.md). */
template <typename F> void shared_tests()
{
  printf("backward error\n");
  test_backward_error<F>();
  test_upper_matches_full<F>();
  printf("vs Eigen\n");
  test_vs_eigen<F>();
  test_condition_estimate<F>();
  test_flat_lscm_is_identity<F>();
  test_statuses<F>();
  test_pivot_rule<F>();
  test_multi_rhs<F>();
  test_refactor<F>();
  test_given_ordering<F>();
}

} // namespace

int main()
{
  printf("Ldlt\n");
  shared_tests<solve::Ldlt>();
  printf("SupernodalLdlt\n");
  shared_tests<solve::SupernodalLdlt>();
  printf("amd\n");
  test_amd();
  test_determinism_golden();
  return test_end();
}
