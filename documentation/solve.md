# Sparse symmetric solvers (`solve/`)

The `solve` target factors sparse symmetric positive definite (SPD) matrices. It
is deterministic: for the same input it gives the same bits on any machine and
any thread count. That is the strict mode of UberTopo's UV solvers; Eigen's
sparse solvers are vectorized and can't make that promise, so they are used only
as the test oracle and the benchmark baseline.

| Header | What |
|---|---|
| `solve/csr.h` | `CsrView` (a CSR matrix that doesn't own its arrays), `check_pattern`, `multiply`, `norm_inf` |
| `solve/amd.h` | `amd_order`: the approximate minimum degree fill-reducing ordering |
| `solve/ldlt.h` | `Ldlt`: a simplicial LDLᵀ factorization with statuses, regularization and solves |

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
  - `analyze` orders the matrix (AMD by default, `Ordering::Natural`, or a caller's
    permutation via `analyze(a, perm)`), then computes the elimination tree and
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
| `Singular` | a pivot with \|d\| ≤ `pivot_rel` × max\|a_ii + shift\| | `pivot` (step), `pivot_row` (row of A), `pivot_value` |
| `Indefinite` | a pivot d < −threshold | as above |
| `NotFinite` | a NaN or infinite value in A or b, a non-finite pivot, or an overflowing result | the pivot, if one |
| `InvalidInput` | a bad pattern or permutation, a pattern other than the analyzed one, wrong sizes, a call out of order | `pattern_error` |

- **Factorization stops** at the first bad pivot. `solve` then returns that status
  until the next successful `factorize`.
- **`pivot_rel`** is an option (`LdltOptions::pivot_rel`, default 2⁻⁴⁰), not a
  constant. litestl knows nothing of UVs; UberTopo passes `kPivotRel` from its
  `uv/param/defaults.h`.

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

## Determinism and threading

- **Serial by design.** Ordering, analysis, factorization and solves run on the
  calling thread. A simplicial factorization is a chain of dependent column
  updates, and the only parallelism that would be free of reduction-order effects
  (independent subtrees of the elimination tree) isn't needed for the targets
  below. So the results can't depend on the thread count.
- **Strict FP.** The arithmetic lives in the `.cc` files, compiled with
  `-ffp-contract=off -fno-fast-math` (`/fp:precise` and `/clang:-ffp-contract=off`
  under MSVC-style drivers) as `PRIVATE` flags, so a consumer's flags don't
  matter. Only + − × ÷ are used, and IEEE rounds each of them correctly, so the
  bits are the same on every platform.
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
  supernodal or vertex-blocked factorization, W9b).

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
- `bench_ldlt` (not a ctest): the table above; `--xl` adds 10⁶ triangles, and
  `--fill` reports only the fill against Eigen's AMD.
