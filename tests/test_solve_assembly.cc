/* The solver core's assembly (solve/pattern.h, solve/assemble.h): the reduced
 * Hessian and gradient against a dense TᵀHT and Tᵀg on random problems with
 * fixed and eliminated variables, bit-identical assembly and solves at 1, 2
 * and 8 threads, and a determinism golden. */

#include "../solve/strategy.h"
#include "../util/hash128.h"
#include "../util/task.h"

#include "solve_test_kinds.h"
#include "test_harness.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>

test_init;

using namespace litestl;
using solve::StrategyKind;
using test::options_with;

namespace {

/* ---- Against a dense reference ---- */

struct Equality {
  int32_t dep;
  util::Vector<solve::LinearTerm> terms;
  double constant;
};

/* T maps the reduced variables to the full ones: x = T z + (constants). */
void dense_t(int32_t ns,
             const util::Vector<uint8_t> &fixed,
             const util::Vector<Equality> &eqs,
             util::Vector<int32_t> &reduced,
             util::Vector<double> &T,
             int32_t &n)
{
  util::Vector<int32_t> dep_of;
  dep_of.resize(size_t(ns));
  for (int32_t s = 0; s < ns; s++) {
    dep_of[s] = -1;
  }
  for (int32_t e = 0; e < int32_t(eqs.size()); e++) {
    dep_of[eqs[e].dep] = e;
  }
  reduced.resize(size_t(ns));
  n = 0;
  for (int32_t s = 0; s < ns; s++) {
    reduced[s] = (!fixed[s] && dep_of[s] < 0) ? n++ : -1;
  }
  T.resize(size_t(ns) * n);
  for (double &v : T) {
    v = 0.0;
  }
  for (int32_t s = 0; s < ns; s++) {
    if (reduced[s] >= 0) {
      T[size_t(s) * n + reduced[s]] = 1.0;
    }
    else if (dep_of[s] >= 0) {
      for (const solve::LinearTerm &t : eqs[dep_of[s]].terms) {
        if (reduced[t.scalar] >= 0) {
          T[size_t(s) * n + reduced[t.scalar]] += t.coef;
        }
      }
    }
  }
}

/* Scatters a kind's packed local Hessians and local gradients into dense
 * full-size H and g. */
void scatter_kind(const solve::TermKind &kind,
                  int32_t dim,
                  int32_t ns,
                  const double *x,
                  util::Vector<double> &H,
                  util::Vector<double> &g)
{
  const int32_t rows = kind.rows();
  const int32_t nl = kind.local_size();
  const int32_t p = solve::packed_size(nl);
  util::Vector<double> gl, hl;
  gl.resize(size_t(rows) * nl);
  kind.energy_gradient(util::IndexRange(rows), x, gl.data());
  const bool second = kind.second_order() != solve::SecondOrder::None;
  if (second) {
    hl.resize(size_t(rows) * p);
    kind.hessian(util::IndexRange(rows), x, true, hl.data());
  }
  for (int32_t r = 0; r < rows; r++) {
    const int32_t *b = kind.row_blocks(r);
    int32_t s[16];
    for (int32_t a = 0; a < nl; a++) {
      s[a] = b[a / dim] * dim + a % dim;
      g[s[a]] += gl[size_t(r) * nl + a];
    }
    if (!second) {
      continue;
    }
    for (int32_t a = 0; a < nl; a++) {
      for (int32_t c = 0; c < nl; c++) {
        const int32_t k = a <= c ? solve::packed_index(nl, a, c) : solve::packed_index(nl, c, a);
        H[size_t(s[a]) * ns + s[c]] += hl[size_t(r) * p + k];
      }
    }
  }
}

void test_against_dense()
{
  printf("assembly against dense TᵀHT\n");
  test::FailureLog log("dense");
  const int64_t ncases = test::cases(60);
  for (int64_t trial = 0; trial < ncases; trial++) {
    test::SplitMix64 rng(uint64_t(1000 + trial));
    const int32_t blocks = 4 + int32_t(rng.below(6));
    const int32_t ns = blocks * 2;

    test::SpringKind<2> springs;
    test::LinkKind<2> links;
    test::SoftPinKind<2> pins;
    test::QuadraticKind quads;
    const int32_t nsp = 2 + int32_t(rng.below(8));
    for (int32_t i = 0; i < nsp; i++) {
      const int32_t a = int32_t(rng.below(blocks));
      int32_t b = int32_t(rng.below(blocks));
      b = b == a ? (a + 1) % blocks : b;
      springs.add(a, b, 0.5 + rng.unit(), 0.5 + rng.unit());
    }
    for (int32_t i = 0; i < 3; i++) {
      links.add(int32_t(rng.below(blocks)), int32_t(rng.below(blocks)), rng.unit());
    }
    for (int32_t i = 0; i < 2; i++) {
      const double t[2] = {rng.unit(), rng.unit()};
      pins.add(int32_t(rng.below(blocks)), t, 1.0 + rng.unit());
    }
    {
      double A[16], c[4];
      for (int i = 0; i < 16; i++) {
        A[i] = 0.0;
      }
      for (int i = 0; i < 4; i++) {
        for (int j = i; j < 4; j++) {
          A[i * 4 + j] = A[j * 4 + i] = rng.unit() - 0.5;
        }
        A[i * 4 + i] += 3.0;
        c[i] = rng.unit();
      }
      /* A row whose two blocks are the same block. */
      const int32_t a = int32_t(rng.below(blocks));
      quads.add(a, rng.coin() ? a : int32_t(rng.below(blocks)), A, c);
    }

    solve::Problem problem(blocks, 2);
    problem.add_kind(&springs);
    problem.add_kind(&links);
    problem.add_kind(&pins);
    problem.add_kind(&quads);
    util::Vector<uint8_t> fixed;
    fixed.resize(size_t(ns));
    for (int32_t s = 0; s < ns; s++) {
      if (rng.below(5) == 0) {
        fixed[s] = 1;
        problem.fix(s);
      }
    }
    util::Vector<Equality> eqs;
    util::Vector<uint8_t> is_dep;
    is_dep.resize(size_t(ns));
    const int32_t neq = int32_t(rng.below(3));
    for (int32_t e = 0; e < neq; e++) {
      const int32_t d = int32_t(rng.below(ns));
      if (fixed[d] || is_dep[d]) {
        continue;
      }
      Equality eq;
      eq.dep = d;
      eq.constant = rng.unit();
      for (int32_t k = 0; k < 3; k++) {
        const int32_t s = int32_t(rng.below(ns));
        if (s == d || is_dep[s]) {
          continue;
        }
        bool used_as_rhs = false;
        for (const Equality &o : eqs) {
          for (const solve::LinearTerm &t : o.terms) {
            used_as_rhs = used_as_rhs || t.scalar == d;
          }
        }
        if (used_as_rhs) {
          continue;
        }
        eq.terms.append({s, 2.0 * rng.unit() - 1.0});
      }
      is_dep[d] = 1;
      problem.add_equality(d, {eq.terms.data(), eq.terms.size()}, eq.constant);
      eqs.append(std::move(eq));
    }
    /* An earlier equality may name this dependent on its right: skip such
     * problems (ChainedDependent is tested elsewhere). */
    bool chained = false;
    for (const Equality &e : eqs) {
      for (const solve::LinearTerm &t : e.terms) {
        chained = chained || is_dep[t.scalar];
      }
    }
    if (chained) {
      continue;
    }

    solve::Solver solver;
    if (!log.check(solver.prepare(problem) == solve::ProblemError::None, [&] {
          printf("trial %d: prepare failed", int(trial));
        }))
    {
      continue;
    }
    log.count_case();
    solve::Assembler &as = solver.assembler();

    util::Vector<double> x;
    for (int32_t s = 0; s < ns; s++) {
      x.append(4.0 * rng.unit() - 2.0);
    }
    as.map().recompute_dependents(x.data());

    util::Vector<int32_t> reduced;
    util::Vector<double> T;
    int32_t n = 0;
    dense_t(ns, fixed, eqs, reduced, T, n);
    log.check(n == as.size(), [&] { printf("trial %d: n %d vs %d", int(trial), n, as.size()); });
    if (n != as.size()) {
      continue;
    }

    util::Vector<double> H, gf, g;
    H.resize(size_t(ns) * ns);
    gf.resize(size_t(ns));
    for (const solve::TermKind *kind : problem.kinds()) {
      scatter_kind(*kind, 2, ns, x.data(), H, gf);
    }
    g.resize(size_t(n));
    const double e = as.energy_gradient(x.data(), g.data(), 7);
    test_assert(as.hessian(x.data(), true, 5));
    double e_ref = 0.0;
    for (const solve::TermKind *kind : problem.kinds()) {
      e_ref += kind->energy(util::IndexRange(kind->rows()), x.data());
    }
    log.check(std::fabs(e - e_ref) <= 1e-13 * (1.0 + std::fabs(e_ref)),
              [&] { printf("trial %d: energy %.17g vs %.17g", int(trial), e, e_ref); });

    /* g_red = Tᵀ g, H_red = Tᵀ H T */
    double scale = 1.0;
    for (const double v : H) {
      scale = std::fmax(scale, std::fabs(v));
    }
    for (int32_t r = 0; r < n; r++) {
      double ref = 0.0;
      for (int32_t s = 0; s < ns; s++) {
        ref += T[size_t(s) * n + r] * gf[s];
      }
      log.check(std::fabs(g[r] - ref) <= 1e-12 * scale,
                [&] { printf("trial %d: g[%d] %.17g vs %.17g", int(trial), r, g[r], ref); });
    }
    util::Vector<double> HT, Hred;
    HT.resize(size_t(ns) * n);
    for (int32_t s = 0; s < ns; s++) {
      for (int32_t j = 0; j < n; j++) {
        double v = 0.0;
        for (int32_t t = 0; t < ns; t++) {
          v += H[size_t(s) * ns + t] * T[size_t(t) * n + j];
        }
        HT[size_t(s) * n + j] = v;
      }
    }
    Hred.resize(size_t(n) * n);
    for (int32_t i = 0; i < n; i++) {
      for (int32_t j = 0; j < n; j++) {
        double v = 0.0;
        for (int32_t s = 0; s < ns; s++) {
          v += T[size_t(s) * n + i] * HT[size_t(s) * n + j];
        }
        Hred[size_t(i) * n + j] = v;
      }
    }
    const solve::CsrView m = as.matrix();
    test_assert(solve::check_pattern(m) == solve::PatternError::None);
    util::Vector<double> seen;
    seen.resize(size_t(n) * n);
    for (int32_t i = 0; i < n; i++) {
      test_assert(m.cols[m.row_ptr[i]] == i); /* the diagonal is always present */
      for (int32_t k = m.row_ptr[i]; k < m.row_ptr[i + 1]; k++) {
        const int32_t j = m.cols[k];
        seen[size_t(i) * n + j] = 1.0;
        log.check(std::fabs(m.vals[k] - Hred[size_t(i) * n + j]) <= 1e-12 * scale, [&] {
          printf("trial %d: H(%d,%d) %.17g vs %.17g", int(trial), i, j, m.vals[k], Hred[size_t(i) * n + j]);
        });
      }
    }
    for (int32_t i = 0; i < n; i++) {
      for (int32_t j = i; j < n; j++) {
        log.check(seen[size_t(i) * n + j] != 0.0 || Hred[size_t(i) * n + j] == 0.0, [&] {
          printf("trial %d: H(%d,%d) = %.3g is missing from the pattern", int(trial), i, j, Hred[size_t(i) * n + j]);
        });
      }
    }
  }
  log.finish();
}

/* ---- Thread-count invariance and the golden ---- */

struct GridProblem {
  test::SpringNet net;
  test::SpringKind<2> springs;
  test::ArapSpringKind arap;
  solve::FlipGuard2d guard;

  GridProblem(int32_t nx, int32_t ny, uint64_t seed) : net(test::spring_grid(nx, ny, 0.2, 0.15, seed))
  {
    const int32_t ne = int32_t(net.rest.size());
    for (int32_t e = 0; e < ne; e++) {
      springs.add(net.edges[2 * e], net.edges[2 * e + 1], net.rest[e]);
      arap.add(net.edges[2 * e], net.edges[2 * e + 1], net.rest[e], 0.0, 0.0);
    }
    for (int32_t j = 0; j < ny; j++) {
      for (int32_t i = 0; i < nx; i++) {
        const int32_t v = j * (nx + 1) + i;
        guard.add(v, v + 1, v + nx + 2);
        guard.add(v, v + nx + 2, v + nx + 1);
      }
    }
  }
};

void hash_report(hash::Hasher128 &h, const solve::SolveReport &r)
{
  h.u32(uint32_t(r.outcome));
  h.u32(uint32_t(r.converged_by));
  h.i32(r.iterations);
  h.i32(r.evaluations);
  h.f64_bits(r.energy);
  h.f64_bits(r.residual);
  for (const solve::StrategyReport &s : r.strategies) {
    h.u32(uint32_t(s.outcome));
    h.i32(s.iterations);
    h.i32(s.evaluations);
    h.i32(s.factorizations);
    h.i32(s.backtracks);
    h.i32(s.steps_capped);
    h.f64_bits(s.damping);
    for (const double e : s.energy_trace) {
      h.f64_bits(e);
    }
  }
}

/* Assembly and four solves of a spring grid with 4 880 springs, so rows,
 * nonzeros and vectors span several chunks at the default chunk and many at
 * chunk 61. */
hash::Hash128 grid_digest(int32_t chunk, bool print)
{
  hash::Hasher128 h(hash::DomainTag::Test);
  GridProblem gp(40, 40, 77);
  const int32_t nv = gp.net.verts;

  /* Newton, L-BFGS and gradient descent on the springs, with the flip guard. */
  {
    solve::Problem problem(nv, 2);
    problem.add_kind(&gp.springs);
    problem.add_kind(&gp.guard);
    problem.fix_block(0);
    problem.fix(1 * 2 + 1); /* vertex 1's y: no rigid rotation left */
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    solve::Assembler &as = solver.assembler();
    const int32_t n = as.size();

    /* Assembly at the start. */
    util::Vector<double> g;
    g.resize(size_t(n));
    h.f64_bits(as.energy_gradient(gp.net.x.data(), g.data(), chunk));
    test_assert(as.hessian(gp.net.x.data(), true, chunk));
    for (const double v : g) {
      h.f64_bits(v);
    }
    const solve::CsrView m = as.matrix();
    h.i32(m.n);
    h.i32(m.nnz());
    for (int32_t i = 0; i <= m.n; i++) {
      h.i32(m.row_ptr[i]);
    }
    for (int32_t k = 0; k < m.nnz(); k++) {
      h.i32(m.cols[k]);
      h.f64_bits(m.vals[k]);
    }
    if (print) {
      printf("  grid: %d unknowns, %d nonzeros, %d springs\n", n, m.nnz(), gp.springs.rows());
    }

    const struct {
      StrategyKind kind;
      solve::Budget budget;
    } runs[] = {
        {StrategyKind::Newton, {6, 24}},
        {StrategyKind::Lbfgs, {40, 80}},
        {StrategyKind::GradientDescent, {20, 60}},
    };
    for (const auto &run : runs) {
      util::Vector<double> x = gp.net.x;
      solve::SolveOptions opt = options_with({{run.kind, run.budget}});
      opt.chunk = chunk;
      const solve::SolveReport r = solver.solve({x.data(), x.size()}, opt);
      if (print) {
        printf("  %s: %s, E %.6g -> %.6g, %d iterations\n",
               solve::strategy_name(run.kind),
               solve::outcome_name(r.outcome),
               r.energy_first,
               r.energy,
               r.iterations);
      }
      test_assert(r.energy < r.energy_first);
      hash_report(h, r);
      for (const double v : x) {
        h.f64_bits(v);
      }
    }
  }
  /* Local/global on ARAP's springs. */
  {
    GridProblem fresh(40, 40, 77);
    solve::Problem problem(nv, 2);
    problem.add_kind(&fresh.arap);
    problem.fix_block(0);
    solve::Solver solver;
    test_assert(solver.prepare(problem) == solve::ProblemError::None);
    util::Vector<double> x = fresh.net.x;
    solve::SolveOptions opt = options_with({{StrategyKind::LocalGlobal, {10, 11}}});
    opt.chunk = chunk;
    const solve::SolveReport r = solver.solve({x.data(), x.size()}, opt);
    if (print) {
      printf("  LocalGlobal: %s, E %.6g -> %.6g, %d iterations\n",
             solve::outcome_name(r.outcome),
             r.energy_first,
             r.energy,
             r.iterations);
    }
    hash_report(h, r);
    for (const double v : x) {
      h.f64_bits(v);
    }
  }
  return h.finish();
}

/* Pinned: the digest of grid_digest at the default chunk and at chunk 61, the
 * same at 1, 2 and 8 threads. Change it only deliberately, in the commit that
 * needs it. */
void test_determinism_golden()
{
  printf("determinism\n");
  const hash::Hash128 expected = {0x2de639aa9771455cull, 0xd3e6a2f523362fdeull};
  hash::Hash128 first{};
  for (const int bands : {1, 2, 8}) {
    task::ScopedBandCount scope(bands);
    hash::Hasher128 h(hash::DomainTag::Test);
    h.h128(grid_digest(solve::kDefaultChunk, bands == 1));
    h.h128(grid_digest(61, false));
    const hash::Hash128 value = h.finish();
    printf("  %d threads: %s\n", bands, value.hex().c_str());
    if (bands == 1) {
      first = value;
      if (getenv("LITESTL_PRINT_GOLDENS")) {
        printf("solve core digest = {0x%016" PRIx64 "ull, 0x%016" PRIx64 "ull}\n", value.lo, value.hi);
        fflush(stdout);
      }
    }
    test_assert(value == first);
  }
  if (first != expected) {
    fprintf(stderr, "solve core digest changed: %s\n", first.hex().c_str());
  }
  test_assert(first == expected);
}

} // namespace

int main()
{
  test_against_dense();
  test_determinism_golden();
  return test_end();
}
