# Sparse solvers (`solve/`)

The `solve` target factors sparse symmetric positive definite (SPD) matrices,
solves nonsymmetric ones by preconditioned GMRES, and on top of the
factorization runs a generic nonlinear solver core: energies built from term
kinds, minimized by a ladder of strategies. It is deterministic: for the same
input it gives the same bits on any machine and any thread count. That is the
strict mode of UberTopo's UV solvers; Eigen's sparse solvers are vectorized and
can't make that promise, so they are used only as the test oracle and the
benchmark baseline.

| Header | What |
|---|---|
| `solve/csr.h` | `CsrView` (a symmetric CSR matrix that doesn't own its arrays), `GeneralCsrView` (a nonsymmetric one), `check_pattern`, `multiply`, `norm_inf` |
| `solve/amd.h` | `amd_order`: the approximate minimum degree fill-reducing ordering |
| `solve/nd.h` | `nd_order`: the nested dissection ordering (see `supernodal.md`) |
| `solve/ldlt.h` | `Ldlt`: a simplicial LDLᵀ factorization with statuses, regularization and solves |
| `solve/supernodal.h` | `analyze_supernodal`, the supernodal symbolic analysis, and `SupernodalLdlt`, the multifrontal factorization with `Ldlt`'s interface (see `supernodal.md`) |
| `solve/gmres.h` | `gmres`: restarted, right-preconditioned GMRES for nonsymmetric systems; `Preconditioner`, `LdltPreconditioner` |
| `solve/problem.h` | `Problem` (variable blocks, fixed variables, linear equalities, kinds), `VariableMap`, `ConstraintSet` |
| `solve/terms.h` | `TermKind` and the CRTP bases `HessianKind`, `ResidualKind`, `GuardKind`; `FlipGuard2d` (with per-row margins); `smallest_positive_root`, `eigen_sym2`, `project_psd` |
| `solve/pattern.h` | `Pattern`: the reduced Hessian's sparsity and the fixed gather lists |
| `solve/assemble.h` | `Assembler`: deterministic energies, gradients, Hessians and step limits; `dot`, `max_abs` |
| `solve/line_search.h` | `armijo_backtrack` |
| `solve/linear_solver.h` | `LinearSolver`, the interface strategies factor through, `LdltSolver` and `SupernodalSolver` |
| `solve/strategy.h` | `Solver`, `SolveOptions`, `StrategyKind`, `Budget`, `SolveReport` |

GMRES is in [GMRES: nonsymmetric systems](#gmres-nonsymmetric-systems). The
solver core's sections start at [The solver core](#the-solver-core).

## Input: `CsrView`

- **Shape.** A square matrix in compressed sparse row form: `row_ptr` (n + 1
  entries, from 0, non-decreasing), `cols`, `vals`.
- **Rows** have strictly increasing columns (sorted, no duplicates).
- **Storage:**
  - `Storage::Full` stores both triangles. The pattern must be symmetric. Values
    are read from the upper triangle (column ≥ row) only, so a matrix whose two
    triangles differ by rounding still gives one well-defined factor.
  - `Storage::Upper` stores the upper triangle with the diagonal. It halves
    assembly; the factor is bit-identical to the Full one.
- **Limits.** n and the entry count are at most `INT32_MAX`. The factor's column
  pointers are 64-bit, so L may hold more entries than that.
- **Checks.** `check_pattern` returns a `PatternError` (`BadRowPtr`,
  `ColumnOutOfRange`, `UnsortedOrDuplicate`, `NotSymmetric`, `LowerEntry`).
  `amd_order` and `Ldlt::analyze` run it.

## `Ldlt`

```cpp
solve::Ldlt ldlt;                   // or Ldlt(LdltOptions{...})
ldlt.analyze(a);                    // ordering + symbolic analysis, once per pattern
ldlt.factorize(a);                  // numeric factorization, per set of values
ldlt.solve(b, x);                   // one right-hand side
ldlt.solve(b, x, nrhs);             // nrhs right-hand sides, b[c * n + i]
```

- **Phases.**
  - `analyze` orders the matrix (AMD by default, `Ordering::Natural`,
    `Ordering::NestedDissection`, `Ordering::Auto`, or a caller's permutation via
    `analyze(a, perm)`), then computes the elimination tree and
    the column counts of L. It allocates the factor. It reads only the pattern.
  - `factorize` computes L and D for new values on the analyzed pattern. It checks
    that the pattern is the analyzed one (`memcmp` of `row_ptr` and `cols`). A
    matrix that never changes (ARAP's global step) is factored once.
  - `solve` may be called any number of times. `x` may alias `b`.
  - `compute` is `analyze` + `factorize`.
- **Algorithm.** Up-looking simplicial LDLᵀ = P A Pᵀ, after Davis's LDL
  (ACM TOMS 31(4), 2005): row k of L is the reach of column k of the permuted upper
  triangle in the elimination tree. `analyze` precomputes that permuted upper
  triangle as a list of positions in `vals`, so `factorize` gathers values
  without permuting the matrix.
- **Accessors.** `permutation()` (perm[k] is the row of A eliminated k-th),
  `etree()`, `d()`, and L's strictly lower part by columns (`l_col_ptr()`,
  `l_rows()`, `l_values()`), all in elimination order. `nnz_l()` is L's entry
  count below the diagonal.

### Statuses

Every call returns a `Status`; `info()` says more. A failed call never leaves NaN
in an output: `solve` zeroes all of `x` whenever it fails.

| Status | When | `info()` |
|---|---|---|
| `Ok` | | `max_diag`, `shift`, `threshold` |
| `Singular` | a pivot with \|d_k\| ≤ its column's threshold (below) | `pivot` (step), `pivot_row` (row of A), `pivot_value`, `threshold` |
| `Indefinite` | a pivot d < −threshold | as above |
| `NotFinite` | a NaN or infinite value in A or b, a non-finite pivot, or an overflowing result | the pivot, if one |
| `InvalidInput` | a bad pattern or permutation, a pattern other than the analyzed one, wrong sizes, a call out of order | `pattern_error` |

- **Factorization stops** at the first bad pivot. `solve` then returns that status
  until the next successful `factorize`.
- **The pivot threshold is per column:** pivot k is bad when
  \|d_k\| ≤ max(`pivot_rel` × \|a_kk + shift\|, `pivot_floor_rel` × max_i \|a_ii + shift\|).
  - `pivot_rel` (default 2⁻⁴⁰) and `pivot_floor_rel` (default 2⁻⁶⁰) are options
    (`LdltOptions`), not constants. litestl knows nothing of UVs; UberTopo passes
    `kPivotRel` from its `uv/param/defaults.h`.
  - A threshold relative to max\|a_ii\| alone rejected healthy pivots: on a matrix
    whose diagonal spans 10¹¹ it was 1.64, above a pivot of 1.57 on a row whose
    a_kk is 8.95. The floor keeps a meaning for a zero or missing a_kk, and bounds
    how ill-conditioned an accepted matrix can be.
  - The threshold is never above the older rule's (`pivot_floor_rel` =
    `pivot_rel`), so a factorization that succeeded under it succeeds with the
    same bits.
  - `info().threshold` is the failing column's threshold on a bad pivot, and the
    floor term otherwise.

### The regularization hook

`factorize(a, shift_rel)` factors A + σI with σ = `shift_rel` × max\|a_ii\|,
without copying A. ABF++'s reduced matrix uses it: on `Singular`, the caller
retries with a small `shift_rel` (UberTopo's `kRegularize`, ×2¹⁰ per retry). The
pivot threshold then refers to the shifted matrix.

### Condition estimate

`inverse_norm1_estimate()` is Hager and Higham's estimator of ‖A⁻¹‖₁ (LAPACK's
xLACON scheme, plus Higham's alternative vector): a lower bound, usually within a
factor of 3, at the cost of about ten solves. `norm_inf(A)` times it is a
condition estimate κ̂₁. The tests use it to bound the forward error.

## `amd_order`

AMD (Amestoy, Davis and Duff, SIAM J. Matrix Anal. Appl. 17(4), 1996), written
from the paper and from Davis, *Direct Methods for Sparse Linear Systems* (SIAM
2006), chapter 7. It is the full algorithm, not a simplified minimum degree:

- **Quotient graph.** Eliminated pivots become elements standing for the clique
  of their neighbours, so the graph never grows beyond A's pattern plus elbow
  room. When the elbow room runs out it is compacted in place (garbage
  collection).
- **Approximate degrees.** Each step updates the degrees of the new element's
  variables with the bound of the paper: min(remaining, old + |Lk|,
  |A_i| + |Lk| + Σ|Le \ Lk|).
- **Absorption.** Elements adjacent to the pivot are absorbed into the new
  element, and so is any element whose variables all lie in it (aggressive
  absorption). A variable with nothing outside the new element is eliminated with
  the pivot (mass elimination).
- **Supervariables.** Variables with identical adjacency are detected by a hash
  and merged, and are ordered together.
- **Dense rows.** A row with more than max(16, `dense_alpha` · √n) off-diagonal
  entries (`AmdOptions::dense_alpha`, default 10, negative to disable) is left out
  and ordered last.
- **Postorder.** The assembly tree is numbered in postorder, each element after
  its child elements and then the variables merged into it.

**Determinism.** The result is a pure function of the pattern. The algorithm is
serial, the hash is integer arithmetic, and every tie is broken by index:
- initially, among equal degrees, the smallest index goes first;
- later, the variable whose degree was updated most recently goes first;
- in the postorder, children are visited in increasing index order.

Only the upper triangle of the pattern is read, so Full and Upper storage give
the same permutation.

**Fill against Eigen's AMD** (Eigen's `AMDOrdering`, a port of the same
algorithm), nnz(L) as a multiple of Eigen's. Given Eigen's permutation, `analyze`
reproduces Eigen's nnz(L) exactly, so the differences come from the orderings.

| Matrices | Ours / Eigen's |
|---|---|
| test_solve_ldlt's random and grid matrices | 0.96–1.03 |
| grid LSCM and Laplacian, 10⁴ and 2·10⁴ triangles | 0.96–0.99 |
| the same at 10⁵ | 1.003 |
| the same at 3·10⁵ | 1.025 |
| the same at 10⁶ | 1.07 |

- **Ties decide the fill on regular grids,** where many variables share a degree.
  The other initial tie order (largest index first, as in Eigen's port) gives
  0.975 at 10⁴ but 1.07 at 10⁵ and 1.06 at 10⁶, so neither rule is better
  across sizes. `bench_ldlt --fill` measures this cheaply (symbolic analysis
  only).

## Determinism and threading (LDLᵀ)

- **Serial by design.** Ordering, analysis, factorization and solves run on the
  calling thread. A simplicial factorization is a chain of dependent column
  updates, and the only parallelism that would be free of reduction-order effects
  (independent subtrees of the elimination tree) isn't needed for the targets
  below. So the results can't depend on the thread count.
- **Strict FP.** The arithmetic lives in the `.cc` files, compiled with
  `-ffp-contract=off -fno-fast-math` (`/clang:-ffp-contract=off` under clang-cl,
  `/fp:precise` under MSVC). The flags are `PUBLIC`, because the solver core's
  term kinds are compiled in the consumer (below). Only + − × ÷ are used, and
  IEEE rounds each of them correctly, so the bits are the same on every
  platform.
- **Several right-hand sides** get the same bits as when solved one at a time.
- **Golden.** `test_solve_ldlt` hashes the factors (permutation, tree, L, D) and
  solutions of three matrices at 1, 2 and 8 bands, and compares them against a
  pinned digest. Change it only deliberately, in the commit that needs it.
  clang-cl, gcc 14, clang and clang `-march=x86-64-v3` (FMA available) all
  produce it.

## Performance

Single-threaded, clang-cl `/O2`, on the LSCM normal equations (two pins, two
unknowns per vertex) and the cotangent Laplacian (two pins, two right-hand sides,
as in ARAP) of square heightfield grids (`tests/solve_test_matrices.h`).
`bench_ldlt` measures; the times are the best of 5 runs, interleaved with Eigen's
so both see the same machine load.

| Matrix | Triangles | n | Analyze | Factor | ×Eigen | Solve | Total | Target |
|---|---|---|---|---|---|---|---|---|
| LSCM | 9 800 | 10 078 | 0.003 s | 0.011 s | 1.03 | 0.001 s | 0.014 s | 0.05 s |
| LSCM | 99 458 | 100 348 | 0.036 s | 0.52 s | 1.10 | 0.013 s | 0.57 s | 0.8 s |
| Laplacian, factor + 20 solves | 9 800 | 5 039 | 0.001 s | 0.0015 s | 0.96 | 0.0001 s | 0.004 s | 0.1 s |
| Laplacian, factor + 20 solves | 99 458 | 50 174 | 0.029 s | 0.17 s | 1.06 | 0.0065 s | 0.30 s | 1 s |
| LSCM | 999 698 | 1 002 524 | 0.66 s | 94 s | 1.42 | 0.39 s | 95 s | none (W9b) |
| Laplacian, factor + 20 solves | 999 698 | 501 262 | 0.46 s | 11.2 s | 1.43 | 0.11 s | 13.5 s | none (W9b) |

- **Total** is analyze + factor + one solve for LSCM, and factor + 20 solves for
  the Laplacian. The 10⁶ rows are one run each, and Eigen's factor took 67 s and
  7.8 s there.

- **On the same ordering** the two factorizations take the same time: ours is
  0.90–1.12× Eigen's, on either library's AMD ordering.
- **Solves.** Eigen's forward substitution skips zero entries, which halves its
  work on LSCM's right-hand side (nonzero only next to the pins). With dense
  right-hand sides (the Laplacian's) ours is about twice as fast, because it
  solves both right-hand sides in one pass over L.
- **XL.** At 10⁶ triangles our AMD's 7 % more fill makes the factor 1.4×
  Eigen's. Neither is usable there: a simplicial factorization takes 70–95 s
  for LSCM. That is UberTopo's OI-UV-10 (a nested-dissection ordering with a
  supernodal or vertex-blocked factorization, W9b). `nd_order` is the first
  half: it brings LSCM at 10⁶ on the grid from 84 s to 29 s with this
  factorization (`supernodal.md`).

## GMRES: nonsymmetric systems

```cpp
solve::GeneralCsrView a{n, row_ptr, cols, vals};    // every entry, rows in any order
solve::Ldlt ldlt;
ldlt.compute(sym);                                  // e.g. the symmetrized system
solve::LdltPreconditioner m(ldlt);
solve::GmresOptions opt;                            // tol_rel 2⁻³², 200 iterations, restart 16
solve::GmresResult r = solve::gmres(a, b, x, opt, &m);  // x: the start and the result
```

It came from UberTopo's Tutte embedding: with mean-value weights w_ij ≠ w_ji, so
the system isn't symmetric and LDLᵀ can't solve it. It is general-purpose.

- **Input.** `GeneralCsrView` stores every entry, with no symmetry. A row's
  columns may be in any order, and a repeated column is summed. It is a separate
  type from `CsrView`, so a nonsymmetric matrix can't reach the factorization.
  `check_pattern` checks only the row pointers and the column range.
- **Algorithm.** Restarted GMRES(m) (Saad and Schultz 1986), preconditioned on
  the right: it solves A M⁻¹ u = b and returns x = M⁻¹ u, so the residual it
  minimizes is the true one, b − A x.
  - Arnoldi with modified Gram–Schmidt, and Givens rotations on the Hessenberg
    matrix.
  - The basis takes (restart + 1) · n doubles. `restart` below 1 is taken as 1.
  - `max_iterations` counts inner iterations (one preconditioner apply and one
    product each) over all restarts. It may cut a restart short.
  - The start x is the caller's. Starting from the preconditioner's solution
    M⁻¹ b costs nothing when M = A: the solve then takes no iterations.
- **The stopping rule.** It uses the true residual r = b − A x, computed at the
  start and after every restart. The solve has converged when either test passes:
  - ‖r‖₂ ≤ `tol_rel` · ‖b‖₂;
  - the componentwise (Oettli–Prager) backward error is at most `tol_rel`:
    ω = maxᵢ |rᵢ| / ((|A| |x|)ᵢ + |bᵢ|). A row with a zero denominator counts 0
    when rᵢ = 0, and ∞ otherwise.
- **Why the second test.** Where rows differ in scale by orders of magnitude,
  the relative residual has a rounding floor near ε ‖|A| |x|‖ / ‖b‖, which can
  sit above any fixed tolerance. UberTopo's G6 chart has very short edges, and so
  huge mean-value weights. Its relative residual stalled at 4·10⁻⁹, while ω
  reached 3·10⁻¹². A normwise backward error, ‖r‖ / (‖A‖ ‖x‖ + ‖b‖), is no
  substitute: the large rows dominate ‖A‖, so it stops while the small rows are
  still unsolved (it stopped G6 at a relative residual of 10⁻³).
- **Inside a restart** the Arnoldi estimate of ‖r‖ is driven to 2⁻⁸ ·
  `tol_rel` · ‖b‖₂, or until the Krylov space stops growing (a breakdown). On an
  ill-conditioned system the estimate drifts from the true residual. Stopping a
  restart when the estimate meets the tolerance itself ends restarts early, and
  they make no progress. The factor 2⁻⁸ is fixed, not an option.
- **Stagnation.** A restart that doesn't lower ‖r‖₂ ends the solve: Converged if
  a test passes there, otherwise Stagnated. Either way x keeps that restart's
  correction.
- **b = 0** gives x = 0, Converged, in no iterations.

| `GmresStatus` | When | x |
|---|---|---|
| `Converged` | either test passed | the solution |
| `IterationLimit` | `max_iterations` ran out; `decreasing` says whether the last restart still lowered ‖r‖₂ | the last iterate |
| `Stagnated` | a restart didn't lower ‖r‖₂, and neither test passed | the last iterate |
| `PreconditionerFailed` | `apply` returned anything but Ok (`preconditioner_status`) | the last iterate |
| `NotFinite` | a value of A, b or the start isn't finite; or a correction or residual isn't | unchanged, or the last finite iterate |
| `InvalidInput` | a bad pattern, `b` or `x` not n long, `tol_rel` negative or NaN | unchanged |

- **The result** also has `iterations`, `restarts` (cycles begun), and the
  relative residual and ω at the returned x. They are NaN when the input was
  refused. A caller may accept a solve that ran out of iterations while still
  decreasing; UberTopo's Tutte does.
- **Preconditioners.** `Preconditioner::apply(v, z)` computes z = M⁻¹ v. A
  null preconditioner is the identity. `LdltPreconditioner` wraps a factored
  `Ldlt` without owning it. For a matrix whose symmetrized part
  (A + Aᵀ) / 2 is SPD, as a Laplacian with nonsymmetric weights is, the LDLᵀ of
  that part is a good preconditioner: on a 22 × 22 grid of such weights it
  takes 18 iterations instead of 390.
- **Determinism.** As for `Ldlt`: serial, a fixed order of operations, and only
  + − × ÷ and sqrt. A row's products are summed in storage order, so the bits
  depend on that order. `test_solve_gmres` pins a digest.
- **Not a `LinearSolver`.** That interface is the strategies' factor-then-solve
  contract on SPD Hessians: `analyze` and `factorize` take a symmetric
  `CsrView`, `factorize` takes the damping shift, and `solve` is exact up to
  rounding. GMRES has no symbolic or numeric phase, it can't take a symmetric
  view, and its result is approximate, with a status and counts that the
  interface has nowhere to report. No strategy produces a nonsymmetric system.
  So GMRES is a standalone function, and it uses an `Ldlt` through the
  `Preconditioner` interface instead.

## The solver core

A generic minimizer for energies that are sums of small terms over blocks of
variables. It knows nothing of UVs: UberTopo's UV recipes (LSCM, Tutte, ABF++,
ARAP, symmetric Dirichlet) define their term kinds and pass their budgets and
tolerances as options.

```cpp
solve::Problem problem(blocks, 2);       // blocks of dimension 2
problem.add_kind(&springs);              // kinds are not owned
problem.add_kind(&guard);                // a guard-only kind: step limits only
problem.fix_block(pin);                  // fixed variables are eliminated
solve::Solver solver;
solver.prepare(problem);                 // variable map, pattern, buffers: once
solve::SolveOptions opt;
opt.strategies = {{solve::StrategyKind::Newton, {100, 400}},
                  {solve::StrategyKind::Lbfgs, {500, 1000}},
                  {solve::StrategyKind::GradientDescent, {1000, 2000}}};
solve::SolveReport r = solver.solve(x, opt);   // x: every scalar, in and out
```

### Problems

- **Variables** are `blocks` blocks of `block_dim` scalars; scalar
  s = block · block_dim + component. `blocks · block_dim` is at most `INT32_MAX`.
- **Fixed scalars** (`fix`, `fix_block`) keep the value x holds when the solve
  starts.
- **Linear equalities** x[dependent] = constant + Σ coef · x[scalar] are
  eliminated: the strategies solve for the remaining free scalars (the reduced
  variables), so reduced systems stay SPD and LDLᵀ needs no pivoting. The caller
  picks the dependent. Its right-hand side may name free and fixed scalars but
  no eliminated one. A general a·x = b is put in this form by choosing a scalar
  with a nonzero coefficient.
- **`VariableMap`** numbers the free scalars in scalar order. An eliminated
  scalar expands into its free scalars' reduced indices with the equality's
  coefficients, so the full step of a reduced step p is dx = T p, the reduced
  Hessian is Tᵀ H T and the reduced gradient Tᵀ g. Eliminated scalars are
  recomputed from their equalities after every step.
- **`Solver::prepare`** reports a `ProblemError`: `BadSize`, `OutOfRange`,
  `FixedDependent`, `DuplicateDependent`, `ChainedDependent`, `KindDimMismatch`,
  `TooLarge` (more than `INT32_MAX` slots, contributions or nonzeros).
- **Kinds are evaluated in the order they were added.** That order is part of
  what fixes the result's bits.

### Term kinds

- **A kind** is a class over its own rows, stored struct-of-arrays. The base
  `TermKind` holds each row's blocks, weight and enabled flag; a kind adds its
  own columns (rest frames, targets, local rotations).
- **Dispatch is once per kind and chunk of rows.** The core calls a kind's
  virtual range method (`energy`, `energy_gradient`, `hessian`, `max_step`,
  `local_step`, `first_nonfinite`) for a chunk, and the kind loops over the rows
  on its typed arrays. There is no central switch over kinds.
- **The CRTP bases** write those loops. Derived classes supply per-row functions
  of the row's gathered variables `xs` (arity · dim scalars, block by block),
  unweighted; the base applies the weight, zeroes disabled rows and writes each
  row's output at its fixed slot:

  | Base | Derived supplies | Second-order form |
  |---|---|---|
  | `HessianKind<D, Arity, Dim>` | `row_energy`, `row_gradient` (returns the energy too), `row_hessian(row, xs, project, h)` | the local Hessian, projected to PSD when asked |
  | `ResidualKind<D, Arity, Dim, M>` | `row_residual(row, xs, r, J)` (J may be null) | Gauss–Newton: energy ½ w rᵀr, gradient w Jᵀr, Hessian w JᵀJ |
  | `GuardKind<D, Arity, Dim>` | `row_max_step` | none: no energy, only a step limit |

  Optional members, found by `requires`: `row_max_step(row, xs, dxs, invalid)`,
  `row_local_step(row, xs)` (local/global's local fit), and
  `static constexpr bool kConstantHessian` (`HessianKind`) or `kLinear`
  (`ResidualKind`) for a Hessian that doesn't depend on x. A row reads at most
  16 scalars.
- **Threading.** Calls for disjoint row ranges run concurrently, so a kind writes
  only its rows' outputs and, in `local_step`, its rows' state.
- **Projection to PSD.** A kind projects its own Hessian when `project` is set.
  `eigen_sym2` gives the closed-form eigensystem of a symmetric 2 × 2 block;
  `project_psd(h, n, floor)` raises a dense matrix's eigenvalues below `floor` by
  cyclic Jacobi rotations in a fixed order (deterministic), and leaves a matrix
  that needs no clamp, or holds a non-finite value, bit for bit as it was.
- **Step limits.** `max_step(x, dx)` is the largest t keeping every row valid.
  `smallest_positive_root(a, b, c)` is the smallest t > 0 of a t² + b t + c, for
  a quantity c > 0 now, in the cancellation-free form. `FlipGuard2d` is the
  ready-made guard: rows of three 2-D blocks, valid while det = orientation ·
  det[p1 − p0, p2 − p0] > 0. A row that is invalid already sets no limit and is
  counted (`StepLimit::invalid`): a guard keeps a map valid, it can't repair one.
- **Flip guard margins.** Each `FlipGuard2d` row has a margin m ≥ 0, in units of
  det: 0 by default, set by `add(a, b, c, m)` or `set_margin(row, m)`.
  - A row with det > m is limited by the smallest positive root of det − m.
  - A row at its margin (0 < det ≤ m) gets the limit 0 for a step that shrinks
    det (b < 0, or b = 0 and a < 0, for det(t) = a t² + b t + det), and det's
    own root for one that grows it.
  - Only det ≤ 0 is invalid.
  - Why: under an energy with no barrier at zero area (ARAP, say) that keeps
    pulling a triangle toward a flip, every line search goes
    `first_step_of_max_step` of the way to the root, so det shrinks
    geometrically until it rounds to 0. A margin-0 guard then counts the row
    invalid, lifts its limit, and the next step crosses. A margin far above the
    rounding of det (about 2⁻⁵² |e1| |e2|) prevents that, and the blocking rule
    covers the approach to the margin itself. UberTopo's UV solves use 2⁻²⁰
    times each triangle's rest 2A.
  - `cap_margins(x)` lowers a row's margin to half its det at x wherever
    0 < det ≤ m, so every row valid at a solve's start begins above its margin.
    `det(row, x)` is a row's oriented det at the full vector x.
  - With every margin 0 the band 0 < det ≤ m is empty, and the limits are bit
    for bit those of the plain guard (`test_solve_guard` checks it).
- **FP flags are PUBLIC.** Kinds' row code is compiled in the consumer's
  translation units, so `solve` passes `-ffp-contract=off -fno-fast-math` (and
  the MSVC-driver equivalents) to its consumers, and `terms.h` refuses
  `-ffast-math`.

### Deterministic assembly

- **Slots.** Each kind writes per-row local gradients (arity · dim doubles) and
  local Hessians (the packed upper triangle) into flat slot buffers at fixed
  strides. Chunks never share a slot.
- **The pattern is built once** (`Pattern::build`, in `prepare`): the reduced
  Hessian's upper triangle (`Storage::Upper`), every diagonal entry present, plus
  for each reduced gradient entry and each nonzero the list of (slot,
  coefficient) contributions. Lists are in generation order — kind, row, local
  entry, expansion — via stable counting sorts. With no equalities every
  coefficient is 1 and the coefficient arrays are empty.
- **Assembly gathers.** Each nonzero and each gradient entry sums its list
  serially, in that fixed order. Nonzeros are split among threads, but no sum
  depends on the split: there is no scatter and no atomic.
- **Reductions use fixed chunks.** Energies, `dot`, `max_abs` and step limits go
  through `task::parallel_reduce` with `SolveOptions::chunk` (default
  `kDefaultChunk` = 4096) rows or entries a chunk, combined in chunk order on
  the calling thread; kinds are combined in the order they were added. The chunk
  is a constant, never derived from the hardware; changing it regroups sums and
  changes bits.
- **The matrix is factored by `LinearSolver`**, `SupernodalSolver` by default
  (with `SolveOptions::supernodal`; see `supernodal.md`), or the caller's
  `SolveOptions::linear_solver`, such as an `LdltSolver`: the symbolic analysis
  on the first factorization of a `Solver`'s pattern, then a numeric
  factorization per iteration (once in all for local/global). The default's bits
  don't depend on the thread count or the kernel.

### Strategies

`SolveOptions::strategies` lists the strategies to try, in order, each with a
`Budget` of iterations and evaluations. An evaluation is one energy and gradient
evaluation at a point; each line-search trial is one. The point a strategy
starts from was evaluated before it (by the solve, or by the strategy before
it) and isn't charged to it. Budgets never count time.

| Strategy | Applies when | One iteration |
|---|---|---|
| `Direct` | every kind with an energy has a constant Hessian; no constraint set | factor H, x ← x − H⁻¹g, evaluate once; converged |
| `LocalGlobal` | as Direct, plus a kind with a local step | kinds fit their local variables; x ← x − H⁻¹g with H factored once; evaluate |
| `Newton` | every kind with an energy has a second-order form | factor H + μ·max\|h_ii\|·I (damping below), line search on −H⁻¹g from t = 1 |
| `Lbfgs` | no constraint set | two-loop recursion over the last `lbfgs_history` pairs, line search from t = 1 |
| `GradientDescent` | no constraint set | line search on −g from t = 1/‖g‖∞, then twice the last accepted step |

- **Newton or Gauss–Newton.** Each kind gives the form it has, so one Newton
  strategy covers both. `project_hessian` (default on) asks Hessian kinds to
  project theirs.
- **Levenberg–Marquardt damping** (`DampingOptions`). μ starts at 0. A failed
  factorization (Singular or Indefinite) raises μ to `first` (2⁻³⁰), then ×
  `factor` (2⁵) per retry; above `max` (2¹⁰) the strategy ends
  FactorizationFailed. A step without a decrease raises μ for the next
  iteration; an accepted step lowers it (÷ `factor`, to 0 below `first`). The
  shift is the Ldlt regularization hook.
- **Local/global.** The local step refits each row's local variables (ARAP's
  rotations); with them fixed the energy is quadratic in x, with a constant
  matrix, so the global step is one solve. The first evaluation follows the
  first local step, so n rounds cost n + 1 evaluations (UberTopo's ARAP budget
  is {50, 51}). Every round is accepted; one that doesn't decrease the energy is
  a stall.
- **L-BFGS** keeps only pairs with sᵀy > 0. With no pairs it takes a
  steepest-descent step of max-norm 1. A failed line search clears the history.
- **Escalation.** A strategy that ends Stalled, BudgetExhausted, NotFinite,
  FactorizationFailed or NotApplicable hands its last finite iterate to the
  next. The solve's outcome is the last strategy's.

### Convergence

Checked after each iteration, in this order (`ConvergenceOptions`; E₀ and g₀ are
the solve's first iterate's energy and reduced gradient max-norm):

1. a value that isn't finite ends the strategy, NotFinite;
2. converged if E ≤ `energy_floor_rel` · E₀ (2⁻⁸⁰; exact problems reach 0, where
   a relative decrease is 0/0; skipped for E₀ < 0), or if E ≤
   `energy_floor_abs` (off by default);
3. converged if ‖g‖∞ ≤ `grad_rel` · ‖g₀‖∞ (2⁻³⁰), or if ‖g‖∞ ≤
   `grad_floor_abs` (off by default);
4. converged if E decreased, by at most `energy_rel` (2⁻⁴⁰) of the previous
   |E|, and ‖g‖∞ ≤ `grad_stall_rel` · ‖g₀‖∞ (2⁻¹⁵). Local/global uses
   `local_global_energy_rel` (2⁻²⁰) and no gradient condition;
5. an iteration without a decrease is a stall, never convergence;
   `stall_iterations` (3) in a row end the strategy, Stalled.

- **At the start** of a strategy, tests 2 and 3 run on the current point, so a
  solve that starts at its minimum converges with no iteration.
- **Absolute floors.** `energy_floor_abs` and `grad_floor_abs` default to 0,
  which turns them off. They exist for a start that is exact apart from
  rounding. There E₀ and g₀ are rounding noise themselves; no iteration can
  reduce noise by 2⁻⁸⁰ or 2⁻³⁰, so the relative tests never pass and the
  strategy ends Stalled. A caller that knows the scale of its energy sets the
  floors at its noise level, and such a start then converges, usually with no
  iteration. Each floor reports the same `converged_by` as its relative test
  (`EnergyFloor`, `Gradient`).
- **A small decrease is not a small energy.** Tests 2–4 are relative: an energy
  with a large constant part (a fixed soft pin, say) passes test 4 sooner than
  its free part alone would.
- **Accepting a stalled budget.** `SolveReport::converged_or_decreasing()` is true
  when the solve converged, or its last strategy ran out of its budget while its
  last iteration still decreased the energy (UberTopo's acceptance rule).

### Line search

`armijo_backtrack` (`LineSearchOptions`):

- The first trial is min(t_natural, `first_step_of_max_step` (0.8) · the
  smallest row `max_step` along the step). Every trial is below the step limit,
  so a guard row never becomes invalid at an accepted point or at a trial.
- A trial is accepted when its value is finite, strictly below φ(0), and at most
  φ(0) + `armijo` (2⁻¹³) · t · φ'(0). Otherwise t × `backtrack` (½), up to
  `max_backtracks` (30) times.
- A non-finite trial is rejected like any other, so a barrier energy that is
  infinite past a boundary is simply backtracked from.
- No step is tried when φ'(0) ≥ 0. A search that accepts nothing makes the
  iteration a stall; one that runs out of evaluations ends the strategy,
  BudgetExhausted, not decreasing.

### Constraint sets (SQP)

Nonlinear equalities C(x) = 0 (ABF++'s angle constraints) go through a
`ConstraintSet` on the problem. Only `Newton` applies to such a problem; it
becomes SQP.

- **The set solves the step.** `step(in, p)` gets x, the energy's reduced
  Hessian H (Upper CSR) and gradient g, and returns the p that minimizes
  ½ pᵀHp + gᵀp subject to C(x) + J p = 0, by its own elimination and its own
  linear solver. It owns the multipliers λ and reports ‖λ‖∞ and the
  stationarity ‖g + Jᵀλ‖∞.
- **What the set adds itself.** The constraints' curvature Σ λᵢ ∇²Cᵢ belongs in
  the Lagrangian's Hessian; a set that wants Newton's quadratic rate adds it
  (ABF++ drops it). A singular reduced matrix is the set's to regularize, through
  `Ldlt::factorize`'s shift; a regularized solve is then accurate only to about
  the shift, and a step or two of iterative refinement against the unshifted
  matrix restores full accuracy. `test_solve_core`'s `DenseConstraints` does
  all three.
- **Merit.** The line search runs on φ = E + ν ‖C‖₁ with ν = max over the
  iterations so far of 2 ‖λ‖∞, and slope gᵀp − ν ‖C‖₁.
- **Convergence** is judged at the top of each iteration, after the step is
  solved: test 2 on φ against the first φ, test 3 on max(stationarity, ‖C‖∞)
  against its first value, test 4 on the last accepted step's decrease of φ.
  The absolute floors apply to φ and to max(stationarity, ‖C‖∞).

### The report

`SolveReport`: the outcome and `converged_by` (`Direct`, `EnergyFloor`,
`Gradient`, `SmallDecrease`), the index of the strategy that ended the solve,
totals of iterations and evaluations (the first evaluation included), the first
and final energy and residual, the final constraint violation, and wall time.
`ProblemError` if prepare failed, and `nonfinite` (kind and row) if the first
iterate wasn't finite.

Each `StrategyReport` holds the strategy's budget, outcome, iterations,
evaluations, factorizations, backtracks, first steps cut by `max_step`, stalls,
non-finite trials, whether its last iteration decreased the energy, its energy
trace (the start, then after each iteration; the merit with a constraint set),
its final residual (‖g‖∞, or the KKT residual), violation and damping, the last
linear-solver status, the kind and row of a non-finite value, the most guard rows
seen invalid, and its wall time. Time is reported only; it never changes a
decision.

### Strict and Relaxed

- **Strict only.** `SolveOptions::determinism` is `Strict`; `Relaxed` (UberTopo's
  plan P1: Eigen's vectorized factorization, free chunking, time budgets) isn't
  built, and asking for it is `InvalidInput`.
- **Room for it.** A Relaxed backend is another `LinearSolver` (the option takes
  a caller's), and a time budget would be a field the strict path refuses.
- **Not built either:** preconditioned CG (UberTopo's measurements rule it out for
  large charts; plan §8.3). GMRES (above) is a standalone solver, not a strategy.

### Determinism of the core

- Every result — the pattern, the assembled H and g, energies, steps, the
  iterates, every report counter and trace — is bit-identical at any thread
  count, by the gather and fixed-chunk rules above. Strategies run their scalar
  logic on the calling thread.
- **Golden.** `test_solve_assembly` hashes a spring grid's pattern and assembly
  and its Newton, L-BFGS, gradient-descent and local/global trails, at the
  default chunk and at chunk 61, at 1, 2 and 8 bands, against a pinned digest.
  gcc 14, clang and clang `-march=x86-64-v3` (FMA available) produce it, in
  Debug and Release; it was re-pinned when `SupernodalSolver` became the
  default (`supernodal.md`), and the owner checks it under clang-cl. Change it only deliberately, in the commit that needs it.

## Tests

- `test_solve_ldlt`:
  - backward error ‖Ax − b‖ / (‖A‖‖x‖ + ‖b‖) ≤ 2⁻⁴⁰ on random diagonally dominant
    and Gram (GᵀG + δI) SPD matrices and grid LSCM and Laplacian systems, in both
    storages (measured: 2⁻⁵⁰);
  - agreement with Eigen's `SimplicialLDLT` within 16 κ̂ ε (measured: at most
    1 κ̂ ε);
  - the condition estimate against the exact ‖A⁻¹‖₁;
  - on a flat grid, LSCM's solution is the identity map;
  - every status, with zeroed output; the regularization hook;
  - several right-hand sides, in place; refactorization after a failure;
  - a given ordering; AMD on edge cases (empty, diagonal, a path, a star with a
    dense row) and 300 random graphs (a permutation, deterministic, the same from
    either storage; garbage collection, supervariables and mass elimination all
    exercised);
  - the determinism golden.
- `test_solve_ldlt_large` (label `long`): LSCM and Laplacian at 2·10⁴ and 10⁵
  triangles; backward error, agreement with Eigen, and fill at most 1.05× Eigen's.
- `test_solve_nd`: `nd_order` on edge cases and the plan's meshes. Every
  recorded separator separates its halves; Upper and Full storage give the same
  ordering; `Ldlt` under `NestedDissection` and `Auto`; the same ordering at 1,
  2, 3 and 8 threads; a determinism golden.
  See `supernodal.md`.
- `test_solve_sn_symbolic`: the supernodal symbolic analysis against `Ldlt`'s
  column counts and structures, its maps and arena through a reference
  multifrontal factorization, and a determinism golden. See `supernodal.md`.
- `test_solve_supernodal`: `SupernodalLdlt` against `Ldlt` on the same
  permutation (L, D and the first bad pivot), `drop_zeros`, `SupernodalSolver`,
  and digests of the factor, solutions and `inverse_norm1_estimate`, the same
  serially, at 1, 2 and 8 threads, under each kernel (portable, SSE2, AVX2),
  inside a pool task and under the caller's FTZ or rounding mode.
  `test_solve_ldlt`'s shared suite also runs over `SupernodalLdlt`. See
  `supernodal.md`.
- `bench_ldlt` (not a ctest): the table above; `--xl` adds 10⁶ triangles;
  `--fill` reports the fill and the work Σc² for AMD, ND and Eigen's AMD;
  `--orderings` times `Ldlt` under AMD and ND (`Auto`'s threshold); `--symbolic`
  times the supernodal symbolic analysis; `--supernodal` times `SupernodalLdlt`
  under AMD and ND against `Ldlt` (with `--threads`, `--kernel`); `--shuffle SEED`
  relabels the meshes' vertices at random first.
- `test_solve_gmres`:
  - a known solution of random nonsymmetric matrices, with each diagonal at a
    random position in its row (n = 1, 7, 300), to 2⁻⁴⁵;
  - one restart cycle against several (restart n: 72 iterations in one cycle;
    restart 8: 152 in 19), restart 0 taken as 1, and the iteration cap;
  - preconditioned against unpreconditioned on a Tutte-like grid (18 iterations
    against 390). A symmetric system preconditioned by its own factor takes one
    iteration from 0, and none from M⁻¹ b;
  - G6's lesson: a grid whose central block has weights 10¹⁰ times the rest
    converges by ω (4.6·10⁻¹³) while ‖r‖ / ‖b‖ is 2·10⁻⁶. With a tolerance of
    2⁻⁷⁰ the relative residual stagnates at 1.6·10⁻⁶;
  - b = 0, and the empty system;
  - a preconditioner that fails on its first apply, inside a restart, on a
    restart's correction, and in the second restart; and an unfactored `Ldlt`;
  - refused input (sizes, columns, row pointers, the tolerance), non-finite A, b
    and start, and a NaN made inside the solve. x is left finite every time;
  - the reported ω against an independent computation, and a determinism
    golden.
- `test_solve_core` (kinds in `tests/solve_test_kinds.h`):
  - known minima: a quadratic (direct, Newton, L-BFGS, gradient descent), the
    Rosenbrock function (Gauss–Newton, L-BFGS), a spring chain (Newton on the
    projected Hessian; local/global on ARAP's form, factored once), a fixed-variable
    problem, a linear-equality problem (with a fixed scalar on the right), and a
    problem whose minimum energy is 0 (converged by the floor, in one step);
  - each escalation trigger: a non-finite Hessian (Newton → L-BFGS), a failed
    factorization (a singular Laplacian, direct → L-BFGS; an indefinite Hessian,
    recovered by damping or, without it, escalated), stalled energy (a flat
    energy), a stalled line search (a gradient of the wrong sign: every strategy
    stalls, none converges), and budgets (iterations and evaluations);
  - `max_step`: a soft pin pulling a triangle across its base never flips it, at
    an iterate or at a trial, under Newton, L-BFGS and gradient descent;
  - SQP: angle sums (ABF's shape) against the closed form, with the constraints
    doubled (a singular reduced matrix, regularized), and exact (no iteration);
    the closest point of a circle (a curved constraint);
  - the helpers (`smallest_positive_root`, `eigen_sym2`, `project_psd`), refused
    problems and options.
- `test_solve_guard`: `FlipGuard2d`'s margins.
  - With every margin 0, the limits and invalid counts are bit for bit those of
    the plain guard (a copy kept in the test), on random rows in both
    orientations.
  - A row's limit is the smallest positive root of det − m, checked exactly
    (BigInt): no root before the line search's first trial, and accurate to
    2⁻³⁰.
  - At the margin, shrinking steps are blocked and growing ones allowed;
    `cap_margins` and `det`.
  - The rounding floor: a soft pin pulls a triangle whose base sits at y = 1
    toward a flip, so det = y − 1 shrinks until it rounds to 0. With no margin
    the guard lifts its limit and the triangle crosses; with a margin of 2⁻²⁰,
    no point the solver evaluates has det ≤ 0.
- `test_solve_assembly`: the reduced H and g against a dense TᵀHT and Tᵀg on 60
  random problems with fixed and eliminated scalars and repeated blocks; and the
  determinism golden above.
- `test_solve_convergence`: the absolute floors. An affine least-squares
  problem whose minimum isn't representable, started 3·10⁻⁹ from it (E₀ about
  10⁻¹⁶), and an ABF-like set of angle sums whose targets miss π by rounding
  (E₀ = 0, ‖C‖∞ about 4·10⁻¹⁶, under SQP). Each ends Stalled with the
  relative tests alone, and converges by `EnergyFloor` or `Gradient` when the
  matching absolute floor is set.
- `test_solve_core_large` (label `long`): Newton on a 100 × 100 spring grid
  (2·10⁴ unknowns) and local/global on a 70 × 70 one, to convergence, with the
  same bits at 1, 2 and 8 threads.
