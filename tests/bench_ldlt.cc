/* bench_ldlt: solve::Ldlt against Eigen's SimplicialLDLT on the LSCM and
 * cotangent-Laplacian systems of grid meshes (tests/solve_test_matrices.h).
 * Not a ctest; run a Release build by hand, single-threaded.
 *
 *   bench_ldlt [--xl] [--reps N] [--sizes 1e4,1e5]
 *              [--fill | --orderings | --symbolic | --supernodal] [--shuffle SEED]
 *              [--kernel portable|sse2|avx2] [--threads N]
 *
 * --fill prints, for the grid and the sphere (documentation/supernodal.md) and
 * their lscm, arap, sdhess and tuttesym systems, nnz(L) and the work Σ c²
 * under our AMD, our nested dissection and Eigen's AMD (no factorization), and
 * the two orderings' times. --orderings times Ldlt's analyze and factorize
 * with AMD and with nested dissection (Ordering::Auto's threshold).
 * --shuffle relabels those meshes' vertices at random first, as a real chart
 * would number them; the generators number them row by row.
 * --symbolic times analyze_supernodal against Ldlt's symbolic analysis on one
 * AMD ordering, and prints the supernodes, the stored entries and the arena.
 * --supernodal times SupernodalLdlt under AMD and under nested dissection
 * against Ldlt with AMD (analyze, factorize, one solve), on --threads threads
 * (default 1) with --kernel (default the widest).
 *
 * Per matrix it reports analysis (ordering + symbolic), factorization and solve
 * times and the factor's nonzeros for:
 *   ours        solve::Ldlt with its AMD
 *   eigen       SimplicialLDLT with Eigen's AMD
 *   ours/eamd   solve::Ldlt given Eigen's AMD ordering
 *   eigen/ours  SimplicialLDLT given our AMD ordering
 * so the two factorizations can be compared on one ordering. The Laplacian
 * solve has two right-hand sides (ARAP's u and v); "20 it" is the factor plus
 * 20 such solves. Factor and solve times are the best of N repetitions. */

#include "../platform/time.h"
#include "../solve/ldlt.h"
#include "../solve/supernodal.h"
#include "../util/alloc.h"

#include "solve_test_eigen.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace litestl;
using solve::Status;
using test::Csr;

namespace {

double seconds_since(uint64_t t0)
{
  return double(time::now_ns() - t0) * 1e-9;
}

struct Row {
  double analyze = 0, factor = 1e300, solve = 1e300;
  int64_t nnz_l = 0;
  double backward = 0;
};

double backward_error(const Csr &a, const double *x, const double *b, int32_t nrhs)
{
  util::Vector<double> r;
  r.resize(size_t(a.n));
  double worst = 0.0;
  const double anorm = solve::norm_inf(a.view());
  for (int32_t c = 0; c < nrhs; c++) {
    const double *xc = x + size_t(c) * a.n;
    const double *bc = b + size_t(c) * a.n;
    solve::multiply(a.view(), xc, r.data());
    double rn = 0, xn = 0, bn = 0;
    for (int32_t i = 0; i < a.n; i++) {
      rn = std::fmax(rn, std::fabs(r[i] - bc[i]));
      xn = std::fmax(xn, std::fabs(xc[i]));
      bn = std::fmax(bn, std::fabs(bc[i]));
    }
    worst = std::fmax(worst, rn / (anorm * xn + bn));
  }
  return worst;
}

/* One factorization under test. Analysis runs once; factorize and solve are
 * timed by the caller, interleaved with the other variants. */
struct Variant {
  virtual ~Variant() = default;
  virtual void factor() = 0;
  virtual void solve(const util::Vector<double> &b, util::Vector<double> &x, int32_t nrhs) = 0;
  virtual int64_t nnz_l() const = 0;
  Row row;
};

struct Ours : Variant {
  const Csr &a;
  solve::Ldlt ldlt;
  Ours(const Csr *a_, const util::Vector<int32_t> *perm) : a(*a_)
  {
    const uint64_t t0 = time::now_ns();
    const Status s = perm ? ldlt.analyze(a.view(), {perm->data(), perm->size()}) : ldlt.analyze(a.view());
    row.analyze = seconds_since(t0);
    if (s != Status::Ok) {
      fprintf(stderr, "analyze: %s\n", solve::status_name(s));
      exit(1);
    }
  }
  void factor() override
  {
    const Status s = ldlt.factorize(a.view());
    if (s != Status::Ok) {
      fprintf(stderr, "factorize: %s\n", solve::status_name(s));
      exit(1);
    }
  }
  void solve(const util::Vector<double> &b, util::Vector<double> &x, int32_t nrhs) override
  {
    ldlt.solve({b.data(), b.size()}, {x.data(), x.size()}, nrhs);
  }
  int64_t nnz_l() const override
  {
    return ldlt.nnz_l();
  }
};

template <typename EigenLdlt> struct OfEigen : Variant {
  const test::EigenSparse &ea;
  EigenLdlt ldlt;
  explicit OfEigen(const test::EigenSparse *ea_) : ea(*ea_)
  {
    const uint64_t t0 = time::now_ns();
    ldlt.analyzePattern(ea);
    row.analyze = seconds_since(t0);
  }
  void factor() override
  {
    ldlt.factorize(ea);
    if (ldlt.info() != Eigen::Success) {
      fprintf(stderr, "Eigen factorize failed\n");
      exit(1);
    }
  }
  void solve(const util::Vector<double> &b, util::Vector<double> &x, int32_t nrhs) override
  {
    const int32_t n = int32_t(ea.rows());
    Eigen::Map<const Eigen::MatrixXd> eb(b.data(), n, nrhs);
    Eigen::Map<Eigen::MatrixXd> ex(x.data(), n, nrhs);
    ex = ldlt.solve(eb);
  }
  int64_t nnz_l() const override
  {
    return test::eigen_nnz_l(ldlt);
  }
};

void print_row(const char *name, const Row &r, int64_t eigen_nnz, double eigen_factor, int32_t nrhs)
{
  const double iter20 = r.factor + 20.0 * r.solve;
  printf("  %-11s analyze %8.4f  factor %8.4f (%5.2fx)  solve(%d) %8.4f  a+f+s %8.4f  20 it %8.4f  "
         "nnz(L) %11" PRId64 " (%5.3fx)  bwd 2^%.1f\n",
         name,
         r.analyze,
         r.factor,
         r.factor / eigen_factor,
         nrhs,
         r.solve,
         r.analyze + r.factor + r.solve,
         iter20,
         r.nnz_l,
         double(r.nnz_l) / double(eigen_nnz),
         std::log2(r.backward));
  fflush(stdout);
}

void bench(const char *kind, int64_t tris, int reps)
{
  const int32_t side = test::grid_side_for(tris);
  const test::Mesh g = test::make_grid(side, side, 0.3, 0.5, 2026);
  const bool lscm = strcmp(kind, "lscm") == 0;
  test::System sys = lscm ? test::lscm_system(g) : test::laplacian_system(g);
  const int32_t nrhs = lscm ? 1 : 2;
  util::Vector<double> b;
  if (lscm) {
    b = sys.b;
  }
  else {
    test::SplitMix64 rng(7);
    b.resize(size_t(sys.a.n) * 2);
    for (double &v : b) {
      v = 2.0 * rng.unit() - 1.0;
    }
  }
  printf("%s, %d triangles: n %d, nnz(A) %d\n", kind, g.ntris(), sys.a.n, sys.a.view().nnz());
  fflush(stdout);

  const test::EigenSparse ea = test::to_eigen(sys.a);
  const util::Vector<int32_t> eperm = test::eigen_amd_perm(ea);
  util::Vector<int32_t> our_perm;
  {
    const uint64_t t0 = time::now_ns();
    solve::amd_order(sys.a.view(), our_perm);
    printf("  our AMD alone %.4f s\n", seconds_since(t0));
  }
  test::GivenOrdering::perm = our_perm.data();
  test::GivenOrdering::n = int32_t(our_perm.size());

  /* At XL only the two main variants fit comfortably in memory and time. */
  const bool cross = tris < 1000000;
  const char *names[4] = {"ours", "eigen", "ours/eamd", "eigen/ours"};
  Variant *v[4] = {};
  const util::Vector<int32_t> *no_perm = nullptr;
  v[0] = alloc::New<Ours>("bench_ldlt", &sys.a, no_perm);
  v[1] = alloc::New<OfEigen<test::EigenLdltAmd>>("bench_ldlt", &ea);
  if (cross) {
    v[2] = alloc::New<Ours>("bench_ldlt", &sys.a, &eperm);
    v[3] = alloc::New<OfEigen<test::EigenLdltGiven>>("bench_ldlt", &ea);
  }
  util::Vector<double> x;
  x.resize(b.size());
  /* Repetitions interleave the variants, so they share the machine's load. */
  for (int r = 0; r < reps; r++) {
    for (Variant *var : v) {
      if (!var) {
        continue;
      }
      const uint64_t t1 = time::now_ns();
      var->factor();
      var->row.factor = std::fmin(var->row.factor, seconds_since(t1));
      const uint64_t t2 = time::now_ns();
      var->solve(b, x, nrhs);
      var->row.solve = std::fmin(var->row.solve, seconds_since(t2));
      var->row.backward = backward_error(sys.a, x.data(), b.data(), nrhs);
      var->row.nnz_l = var->nnz_l();
    }
  }
  for (int i = 0; i < 4; i++) {
    if (v[i]) {
      print_row(names[i], v[i]->row, v[1]->row.nnz_l, v[1]->row.factor, nrhs);
    }
  }
  if (cross) {
    printf("  same-ordering factor ratio (ours / Eigen): %.2fx on Eigen's AMD, %.2fx on ours\n",
           v[2]->row.factor / v[1]->row.factor,
           v[0]->row.factor / v[3]->row.factor);
  }
  printf("\n");
  fflush(stdout);
  for (Variant *var : v) {
    if (var) {
      alloc::Delete(var);
    }
  }
}

/* Σ c² over L's columns (c: the column's entries below the diagonal), the
 * multiply-subtracts of a factorization. */
double work_of(const solve::Ldlt &l)
{
  const util::span<const int64_t> cp = l.l_col_ptr();
  double w = 0.0;
  for (int32_t k = 0; k + 1 < int32_t(cp.size()); k++) {
    const double c = double(cp[k + 1] - cp[k]);
    w += c * c;
  }
  return w;
}

/* The plan's meshes: at 10⁵ and 10⁶ triangles the grid is 224² or 707² quads
 * and the sphere has 158 or 500 bands; other sizes are scaled to match. */
/* --shuffle SEED: the plan's meshes with their vertices relabelled at random
 * (0 keeps the generators' row-by-row numbering). */
uint64_t g_shuffle = 0;

test::Mesh plan_mesh_ordered(bool sphere, int64_t tris)
{
  if (sphere) {
    const int32_t b = tris == 100000    ? 158
                      : tris == 1000000 ? 500
                                        : int32_t(std::sqrt(double(tris) / 4.0) + 0.5);
    return test::make_sphere(b < 2 ? 2 : b, 64.0);
  }
  const int32_t side = tris == 100000    ? 224
                       : tris == 1000000 ? 707
                                         : test::grid_side_for(tris);
  return test::make_grid(side, side, 0.3, 0.5, 2026);
}

test::Mesh plan_mesh(bool sphere, int64_t tris)
{
  const test::Mesh g = plan_mesh_ordered(sphere, tris);
  return g_shuffle ? test::relabel_vertices(g, g_shuffle) : g;
}

const char *const kKinds[4] = {"lscm", "arap", "sdhess", "tuttesym"};

test::System plan_system(const test::Mesh &g, int kind)
{
  switch (kind) {
  case 0:
    return test::lscm_system(g);
  case 1:
    return test::arap_system(g);
  case 2:
    return test::sdhess_system(g);
  default:
    return test::tuttesym_system(g);
  }
}

/* Fill only: nnz(L) and the work Σ c² under our AMD, our nested dissection
 * and Eigen's AMD, from the symbolic analysis alone, with the orderings'
 * times (best of reps, interleaved). */
void fill_only(int64_t tris, int reps)
{
  for (int mesh = 0; mesh < 2; mesh++) {
    const test::Mesh g = plan_mesh(mesh == 1, tris);
    for (int kind = 0; kind < 4; kind++) {
      const test::System sys = plan_system(g, kind);
      const solve::CsrView a = sys.a.view();
      util::Vector<int32_t> amd, nd;
      double t_amd = 1e300, t_nd = 1e300;
      for (int r = 0; r < reps; r++) {
        uint64_t t0 = time::now_ns();
        solve::amd_order(a, amd);
        t_amd = std::fmin(t_amd, seconds_since(t0));
        t0 = time::now_ns();
        solve::nd_order(a, nd);
        t_nd = std::fmin(t_nd, seconds_since(t0));
      }
      const test::EigenSparse ea = test::to_eigen(sys.a);
      const util::Vector<int32_t> eperm = test::eigen_amd_perm(ea);
      solve::Ldlt la, ln, le;
      la.analyze(a, {amd.data(), amd.size()});
      ln.analyze(a, {nd.data(), nd.size()});
      le.analyze(a, {eperm.data(), eperm.size()});
      printf(
          "%-6s %-8s %8d tris  n %8d  nnz(A) %9d | nnz(L) AMD %.4e ND %.4e Eigen %.4e | "
          "work AMD %.4e ND %.4e Eigen %.4e | ND/AMD %.3f | order AMD %.4f s ND %.4f s "
          "(%.2fx)\n",
          mesh ? "sphere" : "grid",
          kKinds[kind],
          g.ntris(),
          a.n,
          a.nnz(),
          double(la.nnz_l()),
          double(ln.nnz_l()),
          double(le.nnz_l()),
          work_of(la),
          work_of(ln),
          work_of(le),
          work_of(ln) / work_of(la),
          t_amd,
          t_nd,
          t_nd / t_amd);
      fflush(stdout);
    }
  }
}

/* Ordering plus factorization with AMD and with nested dissection, for
 * Ordering::Auto's threshold: Ldlt's analyze (ordering and symbolic) and
 * factorize, best of reps, interleaved. */
void orderings(int64_t tris, int reps)
{
  for (int mesh = 0; mesh < 2; mesh++) {
    const test::Mesh g = plan_mesh(mesh == 1, tris);
    for (int kind : {0, 3}) {
      const test::System sys = plan_system(g, kind);
      const solve::CsrView a = sys.a.view();
      double best[2][2] = {{1e300, 1e300}, {1e300, 1e300}};
      for (int r = 0; r < reps; r++) {
        for (int o = 0; o < 2; o++) {
          solve::LdltOptions opt;
          opt.ordering = o ? solve::Ordering::NestedDissection : solve::Ordering::Amd;
          solve::Ldlt l(opt);
          uint64_t t0 = time::now_ns();
          l.analyze(a);
          best[o][0] = std::fmin(best[o][0], seconds_since(t0));
          t0 = time::now_ns();
          if (l.factorize(a) != Status::Ok) {
            fprintf(stderr, "factorize failed\n");
            exit(1);
          }
          best[o][1] = std::fmin(best[o][1], seconds_since(t0));
        }
      }
      int64_t upper = 0;
      for (int32_t r = 0; r < a.n; r++) {
        for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
          upper += a.cols[p] >= r;
        }
      }
      printf("%-6s %-8s n %8d nnz(upper) %9lld | AMD analyze %.4f factor %.4f total %.4f "
             "| ND analyze %.4f factor %.4f total "
             "%.4f | ND/AMD total %.3f\n",
             mesh ? "sphere" : "grid",
             kKinds[kind],
             a.n,
             (long long)upper,
             best[0][0],
             best[0][1],
             best[0][0] + best[0][1],
             best[1][0],
             best[1][1],
             best[1][0] + best[1][1],
             (best[1][0] + best[1][1]) / (best[0][0] + best[0][1]));
      fflush(stdout);
    }
  }
}

solve::SupernodalKernel g_kernel = solve::SupernodalKernel::Auto;
int32_t g_threads = 1;

/* f's time; under 20 ms, the mean of enough calls to fill 20 ms. */
template <typename F> double timed(F &&f)
{
  uint64_t t0 = time::now_ns();
  f();
  const double once = seconds_since(t0);
  if (once >= 0.02) {
    return once;
  }
  const int calls = int(0.02 / std::fmax(once, 1e-7)) + 1;
  t0 = time::now_ns();
  for (int i = 0; i < calls; i++) {
    f();
  }
  return seconds_since(t0) / calls;
}

/* Ldlt with AMD, and SupernodalLdlt with AMD and with nested dissection:
 * analyze, factorize and one solve, each the best of reps, interleaved. */
void supernodal(int64_t tris, int reps)
{
  for (int mesh = 0; mesh < 2; mesh++) {
    const test::Mesh g = plan_mesh(mesh == 1, tris);
    for (int kind : {0, 3}) {
      const test::System sys = plan_system(g, kind);
      const solve::CsrView a = sys.a.view();
      const size_t n = size_t(a.n);
      util::Vector<double> b, x;
      b.resize(n);
      x.resize(n);
      for (size_t i = 0; i < n; i++) {
        b[i] = double(int64_t(i * 37 % 101) - 50);
      }
      double best[3][3];
      for (auto &v : best) {
        v[0] = v[1] = v[2] = 1e300;
      }
      auto check = [](Status st) {
        if (st != Status::Ok) {
          fprintf(stderr, "failed: status %d\n", int(st));
          exit(1);
        }
      };
      auto record = [&](int v, auto &f) {
        best[v][0] = std::fmin(best[v][0], timed([&]() { check(f.analyze(a)); }));
        best[v][1] = std::fmin(best[v][1], timed([&]() { check(f.factorize(a)); }));
        best[v][2] = std::fmin(best[v][2], timed([&]() {
                                 check(f.solve({b.data(), n}, {x.data(), n}));
                               }));
      };
      for (int r = 0; r < reps; r++) {
        solve::Ldlt l;
        record(0, l);
        for (int o = 0; o < 2; o++) {
          solve::SupernodalOptions opt;
          opt.ordering = o ? solve::Ordering::NestedDissection : solve::Ordering::Amd;
          opt.max_threads = g_threads;
          opt.kernel = g_kernel;
          solve::SupernodalLdlt f(opt);
          record(1 + o, f);
        }
      }
      int64_t upper = 0;
      for (int32_t r = 0; r < a.n; r++) {
        for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
          upper += a.cols[p] >= r;
        }
      }
      auto total = [&](int v) { return best[v][0] + best[v][1]; };
      printf("%-6s %-8s n %8d nnz(upper) %9lld", mesh ? "sphere" : "grid", kKinds[kind], a.n,
             (long long)upper);
      for (int v = 0; v < 3; v++) {
        printf(" | %s %.3g %.3g %.3g", v == 0 ? "ldlt" : v == 1 ? "sn-amd" : "sn-nd",
               best[v][0], best[v][1], best[v][2]);
      }
      printf(" | ldlt/sn-amd: total %.2f solve %.2f | sn nd/amd total %.3f\n",
             total(0) / total(1), best[0][2] / best[1][2], total(2) / total(1));
      fflush(stdout);
    }
  }
}

/* The supernodal symbolic analysis against Ldlt's, on the same AMD ordering
 * (best of reps, interleaved). */
void symbolic(int64_t tris, int reps)
{
  const int32_t side = test::grid_side_for(tris);
  const test::Mesh g = test::make_grid(side, side, 0.3, 0.5, 2026);
  for (int kind = 0; kind < 2; kind++) {
    const test::System sys = kind == 0 ? test::lscm_system(g) : test::laplacian_system(g);
    const solve::CsrView a = sys.a.view();
    util::Vector<int32_t> perm;
    solve::amd_order(a, perm);
    double t_ldlt = 1e300, t_sn = 1e300;
    solve::SupernodalSymbolic s;
    for (int r = 0; r < reps; r++) {
      solve::Ldlt l;
      uint64_t t0 = time::now_ns();
      l.analyze(a, {perm.data(), perm.size()});
      t_ldlt = std::fmin(t_ldlt, seconds_since(t0));
      t0 = time::now_ns();
      solve::analyze_supernodal(a, {perm.data(), perm.size()}, {}, s);
      t_sn = std::fmin(t_sn, seconds_since(t0));
    }
    solve::SupernodalSymbolic f;
    solve::SupernodalAnalyzeOptions fo;
    fo.relax = false;
    solve::analyze_supernodal(a, {perm.data(), perm.size()}, fo, f);
    int64_t top = 0, total = 0, mmax = 0;
    for (int32_t k = 0; k < s.nsuper; k++) {
      total += s.sn_work[k];
      mmax = std::max(mmax, int64_t(s.width(k)) + s.rows_below(k));
    }
    for (int32_t p = s.task_ptr[s.ntasks]; p < s.nsuper; p++) {
      top += s.sn_work[s.sched[p]];
    }
    printf("%-9s n %8d | analyze Ldlt %.4f s supernodal %.4f s (%.2fx) | supernodes %7d "
           "(fundamental %7d) | "
           "nnz(L) %.4e stored %.4e (+%.1f%%) | L %.0f MB arena %.0f + %.0f MB (top + "
           "one task scratch) | tasks %d top work %.0f%% | "
           "largest front %" PRId64 "\n",
           kind == 0 ? "lscm" : "laplacian",
           a.n,
           t_ldlt,
           t_sn,
           t_sn / t_ldlt,
           s.nsuper,
           f.nsuper,
           double(s.nnz_l_structural),
           double(s.nnz_l),
           100.0 * double(s.nnz_l - s.nnz_l_structural) / double(s.nnz_l_structural),
           double(s.l_offset[s.nsuper]) * 8e-6,
           double(s.top_arena) * 8e-6,
           double(s.task_arena) * 8e-6,
           s.ntasks,
           100.0 * double(top) / double(total),
           mmax);
    fflush(stdout);
  }
}

} // namespace

int main(int argc, char **argv)
{
  int reps = 3;
  bool xl = false;
  bool fill = false;
  bool orders = false;
  bool sym = false;
  bool sn = false;
  util::Vector<int64_t> sizes;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--xl") == 0) {
      xl = true;
    }
    else if (strcmp(argv[i], "--reps") == 0 && i + 1 < argc) {
      reps = atoi(argv[++i]);
    }
    else if (strcmp(argv[i], "--fill") == 0) {
      fill = true;
    } else if (strcmp(argv[i], "--orderings") == 0) {
      orders = true;
    } else if (strcmp(argv[i], "--shuffle") == 0 && i + 1 < argc) {
      g_shuffle = strtoull(argv[++i], nullptr, 10);
    } else if (strcmp(argv[i], "--symbolic") == 0) {
      sym = true;
    } else if (strcmp(argv[i], "--supernodal") == 0) {
      sn = true;
    } else if (strcmp(argv[i], "--threads") == 0 && i + 1 < argc) {
      g_threads = atoi(argv[++i]);
    } else if (strcmp(argv[i], "--kernel") == 0 && i + 1 < argc) {
      const char *k = argv[++i];
      g_kernel = strcmp(k, "portable") == 0 ? solve::SupernodalKernel::Portable
                 : strcmp(k, "sse2") == 0   ? solve::SupernodalKernel::Sse2
                                            : solve::SupernodalKernel::Avx2;
      if (solve::SupernodalLdlt::kernel_for(g_kernel) != g_kernel) {
        fprintf(stderr, "kernel %s is not available here\n", k);
        return 1;
      }
    } else if (strcmp(argv[i], "--sizes") == 0 && i + 1 < argc) {
      for (const char *s = argv[++i]; *s;) {
        char *end = nullptr;
        sizes.append(int64_t(strtod(s, &end)));
        s = *end == ',' ? end + 1 : end;
      }
    }
  }
  if (sizes.size() == 0) {
    sizes.append(10000);
    sizes.append(100000);
    if (xl) {
      sizes.append(1000000);
    }
  }
  if (fill) {
    for (int64_t t : sizes) {
      fill_only(t, t >= 1000000 ? 1 : reps);
    }
    return 0;
  }
  if (orders) {
    for (int64_t t : sizes) {
      orderings(t, t >= 1000000 ? 1 : reps);
    }
    return 0;
  }
  if (sym) {
    for (int64_t t : sizes) {
      symbolic(t, t >= 1000000 ? 1 : reps);
    }
    return 0;
  }
  if (sn) {
    for (int64_t t : sizes) {
      supernodal(t, t >= 1000000 ? 1 : reps);
    }
    return 0;
  }
  for (int64_t t : sizes) {
    const int r = t >= 1000000 ? 1 : reps;
    bench("lscm", t, r);
    bench("laplacian", t, r);
  }
  return 0;
}
