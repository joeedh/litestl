# Plan: nested dissection and a supernodal LDLᵀ in `solve/`

- **Status:** accepted by the owner, 2026-12-05. Revised after a fresh-context review
  (§10). Not started.
- **Why:** UberTopo's UV parameterization (its plan W9b, open item OI-UV-10) factors
  sparse SPD systems of up to about 10⁶ unknowns. With today's simplicial `Ldlt` and
  AMD, one factorization at that size takes 40–65 s, and some stages factor once per
  Newton iteration. A deterministic prototype of this plan's design measured about 13×
  faster on one thread, with identical bits at every thread count.
- **Source of the numbers:** UberTopo `docs/research/uv-xl-factorization.md` (repo
  joeedh/UberTopo, commit 94f504f or later). This plan repeats what a session needs, so
  it can run without that repo.
- **Who runs it:** a session working in litestl alone, possibly a cloud session on
  Linux. UberTopo's hookup is done in UberTopo afterwards (§6, step 7).

## 1. Goals

- **G1. `nd_order`:** a deterministic nested-dissection ordering beside `amd_order`,
  usable by today's `Ldlt` (`Ordering::NestedDissection`).
- **G2. `SupernodalLdlt`:** a multifrontal supernodal LDLᵀ with `Ldlt`'s interface and
  statuses, and `SupernodalSolver : LinearSolver`.
- **G3. Determinism:** L, D and the solutions are bit-identical for any thread count and
  any of the scalar, SSE2 and AVX2 kernels.
  - **Checked by CI:** linux-gcc, linux-clang and windows-msvc (Debug today; step 3
    proposes a Release job, §3.3).
  - **Checked by the owner before merging:** the golden under Windows clang-cl Release
    (`vs-clang` preset), which is UberTopo's build.
  - **wasm is out of scope:** litestl's tests are not built for wasm, and its 1 GB memory
    cap rules out large matrices. The scalar kernel must still compile there.
- **G4. Speed:** measured by the protocol of §7, on the grid `lscm` matrix at 10⁶
  (§4.2):
  - one thread, portable (SSE2) kernel: `SupernodalLdlt::factorize` at least 8× faster
    than `Ldlt::factorize` with AMD, on the same machine and binary (prototype: 12.9×);
  - 8 threads: at least 3× faster than one thread, on a machine with at least 8 physical
    cores. With fewer cores, record the measurement and leave the verdict to the owner.
- **G5. A per-column pivot test** in `Ldlt`, and the same rule in `SupernodalLdlt`. It
  fixes a false `Singular` found at 10⁶ (§4.3).

Non-goals: a Relaxed (non-deterministic or FMA) factorization; LU or indefinite
pivoting; GPU; wasm; any third-party dependency in litestl (§3.4).

## 2. Owner decisions (2026-12-05)

The owner accepted the research note's seven recommendations ("ok recommendations look
good"). Paraphrased:

1. **The supernodal solver becomes the default at every size,** with `Ldlt` kept as a
   test oracle. A size threshold applies only if small systems measure slower than with
   `Ldlt` (measured in step 5).
2. **Nested dissection above a size threshold, AMD below it,** with the threshold set by
   measurement (steps 1 and 5).
3. **The analysis may drop exact zeros from the pattern** (contract in §5.5). UberTopo
   will assemble ARAP's scalar Laplacian itself.
4. **The pivot test becomes per-column,** soon, as its own small PR (step 0).
5. **UberTopo's XL targets are accepted:** LSCM 10 s, ARAP 15 s (5 s with a scalar
   Laplacian), ABF++ 60 s and Tutte+SD 180 s, single-threaded on the owner's machine.
   G4 is litestl's share of them.
6. **The ordering's quality bar** is within 10 % of METIS's work (Σ c², §4.1) on the
   sphere matrices (§6, step 1's acceptance).
   - **Amended 2026-12-06, after #39's speed tuning.** The owner chose "Tune for speed"
     (the fastest setting within 1.10–1.15× of METIS's work, aiming for about 2 s at
     10⁶), then accepted these bars for `NdOptions`' defaults ("Yes lets go with your
     recommendation for 2"):
     - **10⁶:** every grid and sphere matrix ≤ 1.10× METIS's work, on both numberings
       (unchanged for the sphere).
     - **10⁵:** every grid and sphere matrix ≤ 1.15×, on both numberings. This replaces
       step 1's 1.05× per grid matrix and 1.10× sphere geometric mean.
   - **Why 10⁵ may be looser:** `Auto` orders a 10⁵ system with AMD (LSCM at 10⁵ has
     about 0.75 M upper entries, under `auto_nd_min_nnz` = 2.5 M), so ND's quality at
     that size reaches UberTopo only through an explicit `Ordering::NestedDissection`.
   - #39's defaults (leaf 512, 1 trial) meet both: worst 1.100 at 10⁶, 1.146 at 10⁵.
7. **No Relaxed mode.**

**Third-party code.** The owner's rule: SuiteSparse (CHOLMOD, METIS) and OpenBLAS may be
used **to test algorithms quickly, offline only**. litestl must not depend on them in any
build or CI job, because of the build and CI cost sculptcore pays to keep such
dependencies current. The owner named sculptcore's prebuilt deps, and confirmed
(2026-12-05, "both choices sound good") that a session may also install METIS
(`libmetis-dev`) in its own sandbox, for an offline benchmark outside the repo.

## 3. Constraints

### 3.1 litestl conventions

- Read `CLAUDE.md`, `documentation/solve.md` and `documentation/numerics.md` first.
- Use `util::Vector` and friends, allocate through `litestl::alloc`, use `.h`/`.cc`
  files, and use the test harness in `tests/`.
- `solve/` is built with strict FP flags (`-ffp-contract=off`, no fast-math). Keep
  them.
- `documentation/solve.md` is already over 40 KB. Put the new material in a new
  `documentation/supernodal.md`, link it from `solve.md` and `CLAUDE.md`, and add each
  new test to `CLAUDE.md`'s test list.

### 3.2 Determinism (the hard requirement)

- **Arithmetic.**
  - The arithmetic of every entry of L and D is fixed by the pattern, the ordering and
    named constants (the panel width and the relaxation rules). It never depends on
    the thread count, the tile shape, the vector width or the schedule.
  - Parallelism partitions **outputs**; it never splits a sum. No atomics in arithmetic.
  - A front adds the original entries first, then its children's update matrices in
    increasing child order.
  - The solve's summation order is part of the definition, fixed in step 3 (§5.3).
- **SIMD and compilers.**
  - No FMA. SIMD runs only across independent entries, so a vector lane computes
    exactly what the scalar code does.
  - AVX2 code goes in its own translation unit, or uses `__attribute__((target("avx2")))`
    on gcc and clang. Use no FMA intrinsics, and share no inline templates with
    non-AVX2 code: an ODR merge can put AVX2 instructions on a CPU without AVX2.
  - On MSVC, check that `/arch:AVX2` with `/fp:precise` doesn't contract, by comparing
    the hash against the scalar kernel's in that build.
  - Add `static_assert(FLT_EVAL_METHOD == 0)`; x87 is unsupported.
- **Floating-point environment.**
  - Every task runs in the default environment: round to nearest, no FTZ and no DAZ.
  - Pool threads may not inherit the caller's FP environment. Either set it in each
    task, or document that a caller who changes it gets undefined bits.
  - A test changes FTZ on the calling thread and checks that `factorize` still gives
    the golden, or reports the documented error.
- **Ordering and analysis.**
  - Every decision is made in integers, or with an explicit total-order tie-break.
  - `util::Vector::sort` is `std::ranges::sort`, which is unstable, and ties come out
    in a different order under each standard library (`numerics.md`). Use comparators
    that break every tie (for example on the index), or a stable sort.
  - Never depend on `Map` or `Set` iteration order.
- **Statuses.** A failed factorization reports the bad pivot with the smallest
  elimination index, which is what a serial run reports. The contents of a failed
  factor are undefined.
- **Goldens.**
  - Goldens must hold on Linux gcc and clang as well as on Windows.
  - Never feed a golden from the platform's `std::exp`/`sin`/`log`/`pow`; use
    `math/detmath.h`. litestl PR #34 failed CI on Linux for exactly this. `sqrt` and
    + − × ÷ are fine.

### 3.3 CI and test sizes

- **The CI jobs** are linux-gcc, linux-clang, windows-msvc and bindings-wasm-napi, plus
  a review bot.
  - All are Debug builds. They run every ctest, the `long` label included
    (`ci.yml`: `ctest … --parallel 4 --timeout 1800`).
  - The wasm job builds only the bindings fixture.
  - Every PR must pass all of them.
- **The 10⁶ matrices must not run in CI.**
  - Register tests that use them only when a new CMake option `LITESTL_XL_TESTS` is on
    (default off), with ctest label `xl`. Run them in Release only.
  - At 10⁶ they need about 6 GB free: `Ldlt` 1.7 GB, the supernodal factor about
    1 GB, and Eigen's factor.
- **CI time limit.** A test under `test_long` (which CI runs) must take under about 2
  minutes in a Debug build. Measure it; if it's slower, it goes under `xl` too. In
  practice CI's sizes are at most about 10⁴–10⁵.
- **Release coverage.** Auto-vectorization appears only in optimized builds, and CI
  builds none. Step 3 adds a Release job that runs the `solve` tests only (linux-clang,
  `-R solve`), as a separate commit the owner can drop. Until it merges, each PR
  description records a local Release run of the `solve` tests.
- **AVX2 dispatch.** CI machines always dispatch to AVX2. So one build must be able to
  hash every kernel: a run-time override (an environment variable or a test hook)
  selects scalar, SSE2 or AVX2.

### 3.4 Licences and sources

- **Write it fresh from published algorithms:**
  - George, nested dissection (1973); George & Liu, *Computer Solution of Large Sparse
    Positive Definite Systems* (1981);
  - Ashcraft & Liu, vertex-separator refinement (1998), after Fiduccia–Mattheyses;
  - multilevel graph partitioning: Hendrickson & Leland (1995), Karypis & Kumar (1998),
    from the papers;
  - Liu, "The multifrontal method for sparse matrix solution" (SIAM Review 34(1), 1992);
  - Ashcraft & Grimes, relaxed supernodes (1989);
  - Gilbert, Ng & Peyton, column counts (1994), **from the paper**;
  - Davis, *Direct Methods for Sparse Linear Systems* (2006), for the text only.
- **What not to copy:**
  - Never copy code or structure from CHOLMOD or METIS. CHOLMOD's Supernodal module is
    GPL.
  - The book's code listings are CSparse, which is LGPL: don't transcribe `cs_counts`
    or other routines.
  - Running these libraries as an offline benchmark is fine (§2).

## 4. What was measured (UberTopo research note, abbreviated)

The machine was an Intel Core Ultra 9 386H (16 hybrid cores) running Windows 11, with
clang-cl `/O2`. Single-thread runs were pinned to a P-core. **Compare ratios on your own
machine, not absolute times.** The work counts (Σ c²) are exact and don't depend on the
machine.

### 4.1 Measures

- nnz(L) and the **work Σ c²**, where c is the number of off-diagonal entries in a
  column of L (the multiply-subtracts).
- Analyse, factorize and solve times, and the backward error
  |Ax − b|∞ / (|A|·|x| + |b|).
- A hash of L and D.

### 4.2 The matrices

UberTopo's Z1 case, in double. Each pattern depends only on the mesh and the fixed
vertices. The session generates them in `tests/solve_test_matrices.h` (step 1).

- **grid:** `make_grid(224, 224, …)` at 10⁵ triangles and `make_grid(707, 707, …)` at
  10⁶. That is 225² and 708² vertices; each quad is split along one fixed diagonal.
  - Use these sizes explicitly. `grid_side_for(1e5)` gives 223, which is a different
    matrix.
- **sphere:** b bands and 2b segments (b = 158 at 10⁵ triangles, b = 500 at 10⁶),
  radius 64, cut along one meridian from pole to pole. It has:
  - one vertex at each pole, with triangle fans next to the poles;
  - b − 1 rings of 2b vertices, with quads between rings split along one fixed
    diagonal;
  - the meridian's b − 1 interior vertices duplicated (a left and a right copy), so the
    chart is a disk;
  - 2 + (b − 1)(2b + 1) vertices in all (49 771 at b = 158; 499 501 at b = 500), and a
    boundary of 2(b − 1) + 2 vertices.
- **The systems on each mesh** (unknowns as in the table below):
  - `lscm`: 2 unknowns per vertex (u, v), a full 2 × 2 block between every two
    vertices that share a triangle, and two boundary vertices far apart fixed (their
    unknowns removed).
    - Interior u–v couplings cancel: exactly on the grid, to rounding on the sphere.
      Only the boundary couples u and v.
    - Values: `lscm_system` (it exists for the grid); make the sphere's the same way.
  - `arap`: the cotangent Laplacian ⊗ I₂, with every u–v coupling stored as an
    explicit zero, and one vertex fixed.
  - `sdhess`: the same pattern as `lscm`, with 3 unknowns removed (a gauge).
    - Values: any SPD matrix whose diagonal spans about 11 orders of magnitude. The
      reference's spans 7 to 1.8·10¹² at 10⁶ on the grid.
  - `tuttesym`: the scalar cotangent Laplacian on interior vertices only (1 unknown
    each; boundary removed). That's 223² unknowns at 10⁵ on the grid. It needs a new
    interior-only generator.
- **The reference patterns aren't reproducible exactly:** the diagonal direction and
  the fixed vertices are unknown. So the generated matrices will differ slightly in
  nnz, and the table is a **sanity check, not the bar**. The bar is METIS run on the
  identical generated matrix (§6, step 1).

| Matrix | n | nnz(A) | work AMD | work METIS | work prototype ND |
|---|---|---|---|---|---|
| grid 10⁵ lscm | 101 246 | 0.8 M | 3.00e9 | 1.61e9 | 1.69e9 |
| sphere 10⁵ lscm | 99 538 | 0.7 M | 2.03e9 | 1.21e9 | 1.67e9 |
| sphere 10⁵ arap | 99 540 | 0.7 M | 2.16e9 | 1.36e9 | 1.68e9 |
| sphere 10⁵ sdhess | 99 539 | 0.7 M | 2.04e9 | 1.16e9 | 1.67e9 |
| sphere 10⁵ tuttesym | 49 455 | 0.2 M | 2.57e8 | 1.44e8 | 2.07e8 |
| grid 10⁶ lscm | 1 002 524 | 7.5 M | 1.40e11 | 5.36e10 | 5.55e10 |
| sphere 10⁶ lscm | 998 998 | 7.5 M | 1.01e11 | 4.26e10 | 5.85e10 |
| sphere 10⁶ sdhess | 998 999 | 7.5 M | 1.05e11 | 3.98e10 | 5.85e10 |
| grid 10⁶ tuttesym | 498 436 | 2.0 M | 1.84e10 | 6.52e9 | 6.85e9 |
| sphere 10⁶ tuttesym | 498 501 | 2.0 M | 1.33e10 | 5.61e9 | 7.15e9 |

- **METIS's own work varies by up to 17 %** between near-identical patterns (sphere
  10⁵: 1.21, 1.36 and 1.16·10⁹). CHOLMOD's NESDIS misses METIS by 16 % on the sphere's
  `tuttesym` at 10⁵.
- **The prototype ND** was within 5 % of METIS on the grid, but 27–47 % worse on the
  sphere, because it had no separator refinement.

### 4.3 Timings (seconds, one thread unless stated)

| Matrix | `Ldlt`+AMD | `Ldlt`+ND | MF+AMD | MF+ND (SSE2) | MF+METIS (AVX2) | MF+ND 16 threads | CHOLMOD+METIS+OpenBLAS |
|---|---|---|---|---|---|---|---|
| grid 10⁵ lscm | 0.95 | 0.47 | 0.36 | 0.22 | 0.15 | 0.08 | 0.09 |
| grid 10⁶ lscm | 65.2 | 23.7 | 12.1 | 5.07 | 3.81 | 1.24 | 2.11 |
| sphere 10⁶ lscm | 40.2 | 22.3 | 8.7 | 5.45 | 2.69 | 1.25 | 1.66 |
| grid 10⁶ tuttesym | 6.79 | 2.34 | 1.70 | 0.74 | 0.54 | 0.24 | 0.46 |

- **The prototype and the kernel rates.** MF is the multifrontal prototype. Kernel rates
  at 10⁶, in multiply-subtracts per second:
  - simplicial `Ldlt`: 2.1–2.8·10⁹;
  - MF: 10–11.5·10⁹ (SSE2) and 13–16·10⁹ (AVX2);
  - CHOLMOD + OpenBLAS: 24–26·10⁹. It uses FMA and packing, so its bits depend on the
    machine.
- **Timing noise:** `Ldlt` at 10⁶ varies by up to ±30 % between runs. The same machine
  measured 65 s here and 94 s in `solve.md`'s table. Hence §7's protocol.
- **MF's determinism:** its factor hash was identical at 1, 2, 4, 8 and 16 threads, and
  in the SSE2 and AVX2 builds.
- **Ordering cost:**

  | Ordering | 10⁵ | 10⁶ |
  |---|---|---|
  | AMD | 0.035–0.055 s | 0.6–0.8 s |
  | prototype ND (90 % of it bisecting) | 0.2–0.5 s | 4–5.4 s |
- **The ordering's cost decides the choice at 10⁵:** MF + AMD took 0.40 s in all,
  against 0.52 s for MF + ND.
- **Exact zeros:** dropping the stored zeros from the pattern cut `arap`'s work 4–7× and
  the grid `lscm`'s 2.6–4×. It gained nothing on the sphere `lscm`, whose u–v entries
  are rounding noise, not zeros.
- **The false `Singular`.** `LdltOptions::pivot_rel` (2⁻⁴⁰) is relative to max |a_ii|.
  - On the grid `sdhess` at 10⁶ that makes the threshold 1.64.
  - Under ND, `Ldlt` and MF both reject a pivot of 1.57 on a row whose a_kk is 8.95.
  - AMD passes with 17 % to spare.

### 4.4 The prototypes' design (to re-implement, not copy)

- **ND prototype (about 500 lines):**
  - compresses vertices with identical closed neighbourhoods, which merges each
    vertex's u and v;
  - bisects with level structures from a pseudo-peripheral vertex. It tries six root
    sets and distance-difference bisectors, and takes the most balanced threshold
    separator with balance ≥ 0.4;
  - has no refinement;
  - stops at 128 compressed vertices and orders the leaves with `amd_order`;
  - numbers each separator after both of its halves.
- **MF prototype (about 900 lines):**
  - elimination tree, postorder, column counts, fundamental supernodes, and relaxed
    amalgamation by the usual size and zero-fraction rules;
  - a dense right-looking partial LDLᵀ per front, in panels of 64, with an 8 × 4
    micro-kernel. Each entry's products are summed in index order;
  - for threads: about 40 subtree tasks of similar work, then the top fronts (about
    60 % of the work) in postorder. A front of 256 rows or more splits its trailing
    update into chunks of 32 columns.
- **The scaling limit:** with subtree parallelism alone, the speedup caps near 4×.
  Splitting the large fronts lifts the bound to 130–160× at 10⁶, so memory bandwidth
  binds first.

## 5. Design

### 5.1 API

- **`solve/nd.h`:**
  - `PatternError nd_order(const CsrView &a, util::Vector<int32_t> &perm, const NdOptions & = {}, NdInfo * = nullptr)`.
    It has `amd_order`'s contract: `perm[k]` is the row eliminated k-th, and the result
    is a pure function of the pattern.
  - `NdOptions` holds the leaf size, the minimum balance, the refinement passes and the
    coarsening limit. They define the ordering: changing a default changes the bits, so
    they are named constants covered by a golden.
- **`LdltOptions` and `LdltInfo`:**
  - Add `Ordering::NestedDissection`, and `Ordering::Auto`: AMD below a threshold, ND
    above it.
    - Say whether the threshold is on n or on nnz(A).
    - Set it in step 1, and re-measure it with the supernodal factor in step 5.
  - **`LdltOptions::ordering`'s default stays `Amd`,** so `Ldlt`'s goldens don't change.
  - `Ldlt::analyze` switches over every `Ordering`. Today anything other than `Amd`
    means `Natural` (`ldlt.cc:41`).
  - `LdltInfo` gains an `nd` member (`NdInfo`), which `factorize` preserves the way it
    preserves `amd`.
  - `same_ldlt_options` (`strategy.cc`) compares every new option.
- **`solve/supernodal.h`:** `SupernodalLdlt`, with `Ldlt`'s interface:
  - `analyze(a)`, `analyze(a, perm)`, `factorize(a, shift_rel)`, `compute`,
    `solve(b, x, nrhs)`, `inverse_norm1_estimate()`, `status()`, `info()`,
    `permutation()`, `nnz_l()`;
  - the same `Status` values and `LdltInfo`;
  - **`permutation()`** is the final elimination order: the ordering (or the caller's
    `perm`) composed with the postorder. `info().pivot` is an index into it, and
    `info().pivot_row` is the row of A;
  - **`nnz_l()`** counts the stored entries, relaxation zeros included. A separate
    `nnz_l_structural()` counts L's true structure, which equals `Ldlt::nnz_l()`;
  - `SupernodalOptions`:
    - `pivot_rel`, `pivot_floor_rel` (§5.4);
    - `ordering`, default `Auto`;
    - `amd`, `nd`;
    - `drop_zeros`, default off (§5.5);
    - `max_threads` (0 means the pool's), which never changes a bit.
- **`SupernodalSolver final : LinearSolver`,** like `LdltSolver`.
  - `SolveOptions` gains its options.
  - `Solver`'s default changes in step 7, not before.

### 5.2 Data structures (struct of arrays)

- **Symbolic (`analyze`):**
  - `perm`, `iperm`, and the postordered elimination tree;
  - supernodes: `sn_first`, `sn_parent`, children as CSR, row structures with int64
    offsets, and L's block offsets;
  - the assembly map, from positions in `a.vals` to front offsets, so `factorize`
    never searches. `factorize` checks the pattern against `analyze`'s, as `Ldlt`
    does;
  - the extend-add maps;
  - the schedule (subtree tasks and top fronts), and the update arena's peak size.
- **Numeric:**
  - `lx`: each supernode's m × w block, column-major, with the unit diagonal implicit;
  - `d`;
  - one arena for the update matrices, sized in `analyze`.
- **Column counts** by Gilbert–Ng–Peyton, in O(nnz(A)·α). Not a row-subtree walk, which
  cost 0.3–0.4 s at 10⁶ in the prototype.

### 5.3 Kernels and the solve

- **The dense partial LDLᵀ of each front:** right-looking, with a fixed panel width of
  64. The trailing update is C −= L·Wᵀ, on the lower triangle.
- **The micro-kernel** is 8 × 4. Each entry sums its products over the panel in index
  order, then subtracts the sum once. Edge tiles use the same order.
- **Packing** panels and tiles, as BLAS does, changes no bits. AVX2 is dispatched at run
  time, with the override of §3.3.
- **The solve's summation order is fixed in step 3:** column by column within each
  supernode, in a defined order. Step 5's dense-block solve must reproduce that order.
  If it can't, step 5 adds a separate solve digest that it may change; it never
  touches the factor digest.

### 5.4 The pivot rule (G5, step 0)

- **Pivot k is bad when** |d_k| ≤ max(`pivot_rel`·|a_kk + σ|, `pivot_floor_rel`·max_i
  |a_ii + σ|).
  - σ is the shift.
  - `pivot_rel` = 2⁻⁴⁰ (unchanged); `pivot_floor_rel` = 2⁻⁶⁰ (new; the owner confirmed
    it, 2026-12-05).
  - The floor keeps a meaning for columns with a zero or missing diagonal, and bounds
    how ill-conditioned a matrix can be and still be accepted.
  - A bad pivot with d_k > 0, or |d_k| below the threshold, is `Singular`. A negative
    d_k above the threshold is `Indefinite`, as today.
- **`info().threshold`:**
  - on a failure, the failing column's threshold;
  - on `Ok`, the floor term.
  - Update the comment, and `test_solve_ldlt`'s assertion
    `|pivot_value| <= info().threshold`, to match.
- **What changes:**
  - The new threshold is never above the old one, so every factorization that succeeds
    today succeeds with the same bits.
  - Some `Singular` results change: to `Ok`, to `Indefinite`, or to a later pivot.
- **Callers that react to `Singular`:**
  - the Newton damping loop (`strategy_iterative.cc`);
  - `test_solve_core`'s retry;
  - in UberTopo, ABF++'s retry.

  Their trails may change where a `Singular` used to fire.

### 5.5 `drop_zeros` (owner decision 3)

- **Off by default.** When on:
  - `analyze` needs `vals`; null `vals` is `InvalidInput`;
  - the pattern used is A's minus the entries that are exactly ±0;
  - **the ordering is computed on the dropped pattern.**
- **`factorize`:**
  - checks that every dropped position is still ±0;
  - if one isn't, returns `InvalidInput` with a documented `info()` detail (a new
    `PatternError` value). The caller must analyse again.
- **"No bit change" means:** against the same ordering and the same pattern without
  dropping, L and D agree except for the sign of exact zeros.
- **Use it only for values whose zeros are structural** (ARAP), not for Newton
  iterations whose values change. Document this.

### 5.6 Threads

- **Build on litestl's pool** (`util/task.h`).
  - Use `parallel_for_chunks`, which runs serially when called from inside a pool
    worker. UberTopo may factor charts from inside pool tasks.
  - `max_threads` maps to `ScopedBandCount`. The pool has at most
    `LITESTL_WORKERS_COUNT` (12) workers.
- **A test calls `factorize` from inside a pool task** and checks the golden.
- **If static bands can't reach G4's 3×,** step 4 may add a task-group primitive to
  `util/task.h`, as its own commit.

## 6. Steps

### 6.1 Process

- **One PR per step, in order.** Each is green on every CI job, on a branch
  `ubertopo/<topic>`, and its description ends with the session link.
- **The session doesn't merge.** When the next step needs an unmerged PR, ask the owner
  whether to stack on that PR's branch or to wait. Don't decide this alone.
- **Each PR description records** its local Release run of the `solve` tests, and every
  golden it changes.

### 6.2 The steps

| Step | What | Size | Bits |
|---|---|---|---|
| 0 | The per-column pivot test in `Ldlt` (§5.4) | 0.5 day | statuses only |
| 1 | `nd_order`; `Ordering::NestedDissection` and `Auto` for `Ldlt`; the sphere and interior-Laplacian generators; `bench_ldlt` work counts | 1 000–1 500 lines, 4–6 days | opt-in |
| 2 | Supernodal symbolic analysis | about 500 lines, 2 days | none |
| 3 | Serial multifrontal numeric factorization and solve; the Release CI job | about 700 lines, 3 days | new golden |
| 4 | Deterministic parallelism | about 300 lines, 2 days | same bits |
| 5 | Kernel tuning; small-size and `Auto` measurements | about 300 lines, 2 days | same factor bits |
| 7 | `Solver`'s default, after UberTopo's hookup | 0.5 day | `test_solve_assembly`'s digest |

UberTopo's step 6 sits between 5 and 7: pass `SupernodalSolver`, assemble ARAP as a
scalar Laplacian, regenerate the UV goldens and run the XL benchmarks. It isn't done
here.

**Step 0: the per-column pivot test.**
- **Work:** §5.4, plus a regression test: a matrix whose diagonal spans 10¹¹, with a
  healthy small pivot that the old rule rejects.
- **Acceptance:**
  - every litestl golden is unchanged (`test_solve_ldlt`, `test_solve_assembly`,
    `test_solve_gmres`, the convergence tests);
  - every `Singular` test still passes, its expected pivot updated only where the
    PR's description explains why;
  - the PR description tells UberTopo, at its submodule bump, to re-run its UV goldens
    and update `defaults.h`'s comment on `pivot_rel`.

**Step 1: nested dissection.**
- **Work:**
  - compression;
  - multilevel bisection: coarsen by heavy-edge matching, bisect the coarsest graph
    (level structures), then refine the vertex separator by FM at each level on the
    way back up. FM alone can't move a long level-structure separator;
  - AMD on the leaves;
  - `Ordering::NestedDissection` and `Auto` for `Ldlt`;
  - in `tests/solve_test_matrices.h`, the generators of §4.2: the sphere, the
    interior-only Laplacian, `sdhess`-like values, and explicit grid sizes;
  - `bench_ldlt --fill` prints the work Σ c² as well as nnz(L), for AMD and ND.
- **Acceptance:**
  - **Quality.** Run METIS (`METIS_NodeND`, installed in the sandbox, §2) offline on the
    same generated matrices.
    - **Sphere** (`lscm`, `arap`, `sdhess`, `tuttesym`) at 10⁶: each ≤ 1.10× METIS's
      work.
    - **Sphere at 10⁵:** the geometric mean of the four ≤ 1.10×.
    - **Grid:** each ≤ 1.05×.
    - These were step 1's bars, met with leaf 128 and 3 trials. The defaults since #39
      answer to owner decision 6 as amended (§2): ≤ 1.10× at 10⁶ and ≤ 1.15× at 10⁵,
      every matrix.
    - Record the table, and check it against §4.2's reference figures.
    - If METIS can't be installed, use §4.2's METIS column. Say so in the PR.
  - **Time,** best of 3 by §7:
    - ≤ 2.5× `amd_order`'s time at 10⁵, and ≤ 1.5× at 10⁶;
    - on the reference machine that is about 0.1 s and 1 s.
  - **Correctness:**
    - every separator separates (no edge between its two parts);
    - a golden hash of the permutation for each of the grid and the sphere;
    - edge cases: n = 0 and 1, disconnected graphs, a path, a star, dense rows, and 2 × 2
      blocks.
  - **`Auto`'s threshold:** measured with `Ldlt` (ordering plus factorization), and
    recorded.
- **Risk:** if 1.10× on the sphere is out of reach within the budget, report the gap to
  the owner rather than lowering the bar.

**Step 2: supernodal symbolic analysis.**
- **Work:**
  - postorder;
  - Gilbert–Ng–Peyton column counts;
  - fundamental and relaxed supernodes;
  - row structures;
  - the assembly and extend-add maps;
  - the schedule and the arena's size;
  - `drop_zeros` (§5.5).
- **Acceptance:**
  - with the same permutation, each column's count equals `Ldlt`'s, column by column;
  - the fundamental supernodes partition the columns, and each is a chain in the
    elimination tree with nested structures;
  - each relaxed supernode's structure contains its members' structures (it never drops
    an entry);
  - the assembly and extend-add maps match a dense reference assembly on small
    matrices;
  - the arena's peak, as computed, matches a simulated run.

**Step 3: serial numeric factorization.**
- **Work:**
  - the serial multifrontal numeric factorization with the portable kernel;
  - the solves, with the order fixed (§5.3);
  - the statuses, the shift, and `inverse_norm1_estimate`;
  - a golden;
  - the Release CI job (§3.3), as its own commit.
- **Tests:** template `test_solve_ldlt`'s suite over the factor type. For
  `SupernodalLdlt`:
  - compare `pivot_row`, not `pivot`;
  - replace the internals checks (`l_col_ptr`, `etree`, `same_factor`) with the
    symbolic checks of step 2;
  - keep these checks:
    - backward error ≤ 2⁻⁴⁰;
    - agreement with Eigen's `SimplicialLDLT`, as a test-only oracle;
    - statuses and the first bad pivot;
    - the shift;
    - several right-hand sides bit-identical to one at a time.
- **The golden** includes a 10⁴-unknown grid, so that fronts of 256 rows or more, full
  panels and edge tiles all occur. It hashes the factor (L and D), the solutions and
  `inverse_norm1_estimate`, as separate digests.

**Step 4: deterministic parallelism.**
- **Work:**
  - subtree tasks;
  - column-chunked trailing updates of the large fronts;
  - the update arena shared across threads;
  - `max_threads`, and calling it from inside a pool task (§5.6).
- **Test-only overrides** of the large-front threshold and the chunk size, so small
  matrices exercise the parallel paths. By design they don't change bits.
- **Acceptance:**
  - the factor digest is identical at 1, 2 and 8 threads, with the overrides at
    their smallest settings, in every CI job;
  - G4's thread target is met (or recorded, §1).

**Step 5: kernel tuning and measurements.**
- **Work:**
  - packing;
  - AVX2 dispatch, with the run-time override (§3.3);
  - the dense-block supernodal solve.
- **Acceptance:**
  - the scalar, SSE2 and AVX2 kernels give the same factor digest in one build;
  - G4's 8× is met.
- **Measure:**
  - `SupernodalLdlt` against `Ldlt` at n = 10² to 10⁴, for owner decision 1;
  - `Auto`'s threshold again, now with the supernodal factor, on shuffled numbering;
  - ND's quality with its defaults, against owner decision 6 as amended (§2), if
    anything in steps 4–5 changes the ordering.
  - Record them in `documentation/supernodal.md`.

**Step 7: the default (after UberTopo's step 6).**
- **Work:**
  - `Solver`'s default becomes `SupernodalSolver`;
  - re-pin `test_solve_assembly`'s digest;
  - document it.

## 7. Measuring

- **Build Release** (the `gcc` or `clang` presets on Linux, `vs-clang` on Windows).
  Time `factorize()` alone, and `nd_order()`/`amd_order()` alone.
- **Protocol:**
  - one binary;
  - candidates interleaved, best of 3;
  - pinned to one core (`taskset -c N` on Linux) for single-thread runs;
  - no other heavy work on the machine;
  - report the machine (CPU, cores, memory).
- **Ratios.** Compare against `Ldlt` + AMD and `amd_order` measured the same way, on
  the same machine.
- **External references.** For METIS or CHOLMOD figures, build a throwaway benchmark
  outside the repo (§2). Never add them to a CMakeLists, a CI job or a commit.
  - On the owner's Windows machine, prebuilt SuiteSparse 7.12 and OpenBLAS are in
    `sculptcore/extern/sculptcore-deps/windows/clang-22-x64/relwithdebinfo`.

## 8. Risks

- **ND quality on irregular graphs:** see step 1. Multilevel refinement is the remedy.
- **Debug CI time:** measure every new test in Debug; move slow ones to `xl` (§3.3).
- **Memory at 10⁶:** about 6 GB with the oracle; size the update arena in `analyze`.
- **Golden drift across compilers:** see §3.2. Run the kernel override in every CI job.
- **The pool inside a pool:** see §5.6.

## 9. Out of scope here (UberTopo)

- Passing `SupernodalSolver` from UberTopo's UV stages, and assembling ARAP as a scalar
  Laplacian with two right-hand sides.
- Regenerating the UV goldens, and the XL benchmarks against owner decision 5's
  targets.

## 10. Review (2026-12-05)

A fresh-context agent reviewed the first draft against litestl's code and CI and the
research note. It found 5 Must-fix, 14 Should-fix and 5 Nit items. All were taken; the
changes are in the text above.

- **Must-fix:**
  1. CI runs the `long` label in Debug, so the 10⁶ tests would have run there. They
     now sit behind `LITESTL_XL_TESTS` and the `xl` label (§3.3).
  2. G3 claimed clang-cl, wasm and Release coverage that CI never runs. G3 now says
     what CI checks and what the owner checks; step 3 adds a Release job; wasm is out
     of scope.
  3. `drop_zeros` had no contract (values at analysis time, Newton refactorizations,
     what "no bit change" means). See §5.5.
  4. The pivot rule was left optional, and step 0's acceptance ignored the goldens and
     the trails it can change. See §5.4 and step 0.
  5. The sphere couldn't be rebuilt, and METIS varies by 17 % between near-identical
     patterns. §4.2 now gives the construction, and the bar is METIS on the same
     generated matrix, with a stated aggregation.
- **Should-fix:**
  - deterministic sorting and tie-breaks (§3.2);
  - the pool's nesting and thread cap (§5.6);
  - a measurement protocol, stated ratios, and the case of fewer than 8 cores (§1, §7);
  - the `Ldlt` tests can't run unchanged on the supernodal factor (step 3);
  - API gaps: `NdInfo`, `Ordering` dispatch, `same_ldlt_options` (§5.1);
  - the solve's summation order against step 5 (§5.3);
  - the golden's size, the test overrides and the kernel override (§3.3, steps 3–4);
  - AVX2 compilation and the FP environment (§3.2);
  - `Auto`'s threshold and the defaults (§5.1);
  - owner decision 1's small-size measurement, and the litestl side of the default
    (steps 5 and 7);
  - multilevel coarsening in step 1, re-sized;
  - the grid sizes (`make_grid(224)`, not `grid_side_for`);
  - step 2's acceptance;
  - the PR flow (§6.1).
- **Nits:**
  - §2 is labelled as paraphrase, and gives the XL targets;
  - `nnz_l()` is defined;
  - CSparse is LGPL;
  - `bench_ldlt` reports the work;
  - the new material goes in `documentation/supernodal.md`.
