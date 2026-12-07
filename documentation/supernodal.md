# Nested dissection and the supernodal LDLᵀ (`solve/`)

This is the work of `documentation/plans/2026-12-05-supernodal-ldlt.md`, done one
step at a time. So far it covers step 1, `nd_order` (a deterministic
nested-dissection ordering, and the orderings `NestedDissection` and `Auto` for
`Ldlt`), step 2, the supernodal symbolic analysis, step 3, `SupernodalLdlt`,
the multifrontal factorization and solve, step 4, parallelism in the
factorization and in `nd_order`, step 5, the SIMD kernels, and step 7,
`SupernodalSolver` as `Solver`'s default. `documentation/solve.md` covers `Ldlt`,
`amd_order` and the rest of `solve/`.

## `nd_order` (`solve/nd.h`)

```cpp
util::Vector<int32_t> perm;
solve::NdInfo info;
solve::nd_order(a, perm, {}, &info); // perm[k] = the row of A eliminated k-th
```

Its contract is `amd_order`'s:
- `perm[k]` is the row of A eliminated k-th;
- only the pattern is read, and the diagonal is ignored;
- a bad pattern returns its `PatternError` and leaves `perm` empty;
- the result is a pure function of the pattern and the `NdOptions`.

`detail::nd_order_traced` also records every bisection, as ranges of `perm`.

### The algorithm

It is written from the papers: George (1973) for nested dissection;
Hendrickson and Leland (1995) and Karypis and Kumar (1998) for multilevel
bisection; Ashcraft and Liu (1998), after Fiduccia and Mattheyses, for
vertex-separator refinement. No code or structure comes from METIS or CHOLMOD.

1. **The graph.** The pattern without its diagonal, made symmetric for
   `Storage::Upper`.
   - **Dense rows** are left out and ordered last, in index order, as
     `amd_order` does. A row is dense when it has more than
     max(16, `dense_alpha`·√n) off-diagonal entries.
2. **Compression.** Rows with identical closed neighbourhoods merge into one
   weighted vertex. This merges LSCM's u and v. Candidates share the degree and
   the sum of the closed neighbourhood, and are then compared exactly.
3. **Dissection.** Each part (a set of compressed vertices) is handled as
   follows:
   - **Leaves:** a part of at most `leaf_size` vertices is ordered by AMD, on the
     induced subgraph of its rows.
   - **Components:** a disconnected part is split into its connected components.
     They are ordered one after another, in order of their smallest vertex, with
     no separator.
   - **Otherwise it is bisected.** The two halves come first, then the
     separator's rows. The halves are dissected in turn. If a bisection leaves a
     half empty (a clique, say), the part is ordered as a leaf.
4. **Multilevel bisection** of a connected part:
   - **Coarsening:** heavy-edge matching, then contraction. Edge weights add up,
     and a coarse vertex's weight is capped at 1.5·W/`coarsen_to`. Vertices are
     visited by increasing degree, with ties by index; in a trial t ≥ 1, ties go
     by a fixed hash of (index, t). Coarsening stops at `coarsen_to` vertices, or
     when a level shrinks by less than 10% (a star).
   - **Initial separators,** on the coarsest graph. Roots are taken at
     `initial_tries` evenly spaced indices, plus one pseudo-peripheral vertex.
     Three candidates come from each root's level structure:
     - the best single level;
     - the boundary of the half grown in BFS order;
     - a two-level band of the distance difference d(r, ·) − d(f, ·), where f is
       the far end of r's level structure. This band cuts across the r–f axis,
       which plain level sets don't do.

     The four best candidates by unrefined cost are refined, and the best one is
     kept.
   - **Uncoarsening:** the separator is projected level by level and refined at
     each one.
   - **Trials.** Coarsening is shared down to the first level with at most
     1/`trial_div` of the part's vertices. Below that level, `trials` independent
     coarsenings (matching orders t = 0, 1, 2) are each refined back up to it. The
     best separator at that level wins and is refined up to the part. Choosing at
     an intermediate level matters: choosing at the coarsest level predicts the
     final separator poorly.
5. **The cost of a bisection,** compared lexicographically:
   - first, by how much the heavier half exceeds (1 − `min_balance`) of the part's
     weight;
   - then the separator's weight;
   - then the difference between the halves.
6. **Refinement** is Fiduccia–Mattheyses for vertex separators.
   - Moving a separator vertex to one side pulls its neighbours on the other side
     into the separator. Its gain is its weight minus theirs.
   - Two max-heaps hold the moves, one per side. Each pass moves every vertex at
     most once and keeps the best prefix of its moves.
   - A pass ends after max(16, min(2·|S|, 400)) moves without improvement. At
     most `refine_passes` passes run, stopping at one that gains nothing.
   - **Two tie rules matter.** Measured against METIS, each changed the work by
     10–20%:
     - **The heaps are LIFO among equal gains** (Hagen, Huang and Kahng, 1997):
       the last vertex pushed comes first.
     - **Equal gains on both sides go to the side of the previous move.** A
       projected separator is two layers thick, and this thins it one layer at a
       time. The alternative, the lighter side, thins it into a zigzag that FM
       can't straighten.

### Determinism

- Every decision is made in integers. The one floating-point formula,
  (1 − `min_balance`)·W, uses only IEEE operations.
- Every sort has unique keys, or sorts distinct integers. The heap keys pack
  (gain, push count), so the order of pops depends only on the pushes, whatever
  the standard library's heap does.
- No `Map` or `Set` is iterated.
- Parts may be dissected in parallel (step 4, "Parallelism" below); each part's
  ordering is computed from its own vertices, so the result is the serial one.
- `test_solve_nd`'s digest is the same under gcc 13 (Debug and Release) and
  clang 18 (Debug).

### `NdOptions`

The defaults define the ordering, and `test_solve_nd`'s golden covers them,
along with leaf 128 and 3 trials (step 1's defaults). "Speed tuning" below
says how they were chosen.

| Option | Default | |
|---|---|---|
| `leaf_size` | 512 | parts of at most this many compressed vertices are ordered by AMD |
| `min_balance` | 0.4 | each half's minimum share of the part's weight (a soft bound) |
| `refine_passes` | 8 | FM passes per level, at most |
| `coarsen_to` | 96 | the coarsest graph's size |
| `initial_tries` | 16 | roots for initial separators |
| `trials` | 1 | independent coarsenings below the trial level |
| `trial_div` | 8 | the trial level: at most 1/`trial_div` of the part's vertices |
| `dense_alpha` | 10 | the dense-row rule; negative turns it off |
| `amd` | | the leaves' `AmdOptions` |

`NdInfo` reports the compressed size, the dense rows, the number of separators
and their total rows, the leaves, and the depth.

## Orderings in `Ldlt`

- `LdltOptions::ordering` takes `Amd` (the default, unchanged), `Natural`,
  `NestedDissection`, or `Auto`.
- `Auto` uses AMD when A's upper triangle, diagonal included, holds fewer than
  `auto_nd_min_nnz` entries (2.5·10⁶), and nested dissection otherwise. Either
  storage gives the same count.
  - The threshold is on nnz(A), not n. A 2-unknown-per-vertex system such as
    LSCM's has about 7.4 upper entries per row; the scalar `tuttesym` has
    about 4. On n alone, no threshold separates them in the measurements below.
  - Step 5 measures it again with the supernodal factor.
- `LdltOptions::nd` holds the `NdOptions`. `LdltInfo::nd` reports them, and
  `factorize` keeps it, as it keeps `amd`.
- `same_ldlt_options` (`strategy.cc`) compares every new option.

## Test matrices (`tests/solve_test_matrices.h`)

The plan's matrices (its §4.2), for tests and `bench_ldlt`:
- **`make_grid(nx, ny, …)`:** the grid, as before. At 10⁵ triangles use
  `make_grid(224, 224, …)`, and at 10⁶ `make_grid(707, 707, …)`, not
  `grid_side_for`.
- **`make_sphere(b, r)`:** b bands and 2b segments, radius r, cut along one
  meridian.
  - It has 2 + (b − 1)(2b + 1) vertices and 4b(b − 1) triangles. b = 158 gives
    10⁵ triangles and b = 500 gives 10⁶.
  - The poles are the pins. Both sit at x = y = 0, so LSCM's right-hand side is
    zero.
  - Trig comes from `math/detmath.h`, so users link `detmath`.
- **`relabel_vertices(g, seed)`:** the same mesh with its vertices renumbered
  by a seeded shuffle. Triangles keep their order, so u and v stay interleaved
  per vertex and every value is the same up to the relabelling.
- **`Mesh`** (formerly `GridMesh`) carries its two pins: (0, nx) on the grid,
  the poles on the sphere.
- **The systems:**
  - `lscm_system`;
  - `arap_system`: the cotangent Laplacian ⊗ I₂ on LSCM's pattern, with explicit
    u–v zeros and `pin_a` fixed;
  - `sdhess_system`: LSCM's pattern minus a 3-unknown gauge. Triangle energies
    are scaled by 2⁰…2³⁷, so the diagonal spans about 10¹¹;
  - `tuttesym_system`: the scalar Laplacian on interior vertices;
  - helpers: `boundary_vertices`, `drop_unknowns`, `cotan_system`,
    `lscm_assemble`.

## Measurements (step 1)

The figures in this section use step 1's defaults: leaf 128 and 3 trials.
"Speed tuning" below gives the current defaults' quality and time.

**Machine and protocol.** An Intel Xeon at 2.1 GHz (4 cores, 15 GB), running
Linux, with gcc 13.3 `-O2` (the `release` preset). Single-threaded runs are
pinned with `taskset`. Each figure is the best of 3, with the candidates
interleaved; at 10⁶ it is one run.

**The commands:**
- `bench_ldlt --fill [--xl]`: nnz(L), the work Σ c² and the ordering times;
- `bench_ldlt --orderings --sizes …`: `Ldlt`'s analyze and factorize under each
  ordering;
- `--shuffle SEED` with either: the same meshes with their vertices relabelled
  at random (`relabel_vertices`).

The METIS columns come from a throwaway benchmark outside the repository. It ran
`METIS_NodeND` 5.1 (Ubuntu's `libmetis-dev`, default options) on the same
generated matrices. METIS is not a dependency of litestl in any form.

### Quality: the work Σ c², nested dissection against METIS

Owner decision 6 set step 1's bars:
- the sphere at 10⁶: each matrix ≤ 1.10;
- the sphere at 10⁵: a geometric mean ≤ 1.10;
- the grid: each matrix ≤ 1.05.

After the speed tuning, the owner amended them for `NdOptions`' defaults
(2026-12-06; the plan's §2, decision 6), on both numberings:
- at 10⁶: each grid and sphere matrix ≤ 1.10;
- at 10⁵: each grid and sphere matrix ≤ 1.15.

"Speed tuning" below checks the defaults against these.

| Matrix | n | 10⁵: ND / METIS | 10⁶: ND / METIS |
|---|---|---|---|
| grid lscm | 101 246 / 1 002 524 | 1.001 | 1.029 |
| grid arap | 101 248 / 1 002 526 | 1.007 | 1.002 |
| grid sdhess | 101 247 / 1 002 525 | **1.0504** | 0.999 |
| grid tuttesym | 49 729 / 498 436 | 1.023 | 1.033 |
| sphere lscm | 99 538 / 998 998 | 1.046 | 1.060 |
| sphere arap | 99 540 / 999 000 | 1.025 | **1.105** |
| sphere sdhess | 99 539 / 998 999 | 1.017 | 1.056 |
| sphere tuttesym | 49 455 / 498 501 | 1.010 | 1.031 |
| sphere, geometric mean | | 1.025 | 1.063 |

- **Every bar is met except two.** The sphere's `arap` at 10⁶ is 0.5% over,
  and the grid's `sdhess` at 10⁵ is 0.04% over (1.772e9 against 1.687e9).
- METIS's own work varies by several percent between near-identical patterns. At
  10⁵ on the grid, `lscm` and `arap` differ by 4.5%.
- With 4 trials, sphere `arap` at 10⁶ stays at 1.105.

**Work at 10⁶, AMD against ND.** ND roughly halves the factorization's work on
the LSCM-pattern matrices:

| Matrix | AMD | ND | METIS |
|---|---|---|---|
| grid lscm | 1.23e11 | 5.53e10 | 5.37e10 |
| grid tuttesym | 8.08e9 | 6.83e9 | 6.62e9 |
| sphere lscm | 5.60e10 | 5.41e10 | 5.10e10 |

- **These matrices differ from the reference ones** in the plan's §4.2 table. At
  10⁵, our AMD is already within 1–10% of METIS: grid `lscm` 1.69e9 against
  1.70e9. The research note had AMD 1.9× worse than METIS there.
- **The cause is the vertex numbering.** The generators number vertices row by
  row, which suits AMD's tie-breaking. With the vertices relabelled at random,
  AMD does 1.6–1.9× METIS's work at 10⁵, as in the research note. See "Vertex
  numbering" below.

### Time

| | `amd_order` | `nd_order` | ND / AMD | METIS |
|---|---|---|---|---|
| 10⁵ (LSCM-pattern) | 0.024–0.028 s | 0.36–0.40 s | 14–15× | 0.35 s |
| 10⁵ (tuttesym) | 0.009 s | 0.31 s | 34× | 0.21 s |
| 10⁶ (LSCM-pattern) | 0.30–0.32 s | 3.9–4.8 s | 12–15× | 4.8–5.5 s |
| 10⁶ (tuttesym) | 0.10–0.11 s | 3.6–3.8 s | 35× | 2.7–3.0 s |

- **The plan's time targets are not met.** It asked for ≤ 2.5× `amd_order`'s
  time at 10⁵ and ≤ 1.5× at 10⁶.
- On this machine METIS is itself 12–35× `amd_order`, and `nd_order` runs at
  about METIS's speed. METIS-level quality appears to cost METIS-level time.
- The plan's prototype ND took 6–7× AMD's time at 27–47% worse quality. Most of
  the time goes to FM refinement, about 40%. Coarsening and the initial BFS
  searches take about 10% each, and the leaves' AMD 6%.

### `Auto`'s threshold (with `Ldlt`)

`Ldlt`'s `analyze` plus `factorize` under each ordering. The figures are
ND / AMD, so below 1 nested dissection wins:

| Matrix | 1.6·10⁴ | 10⁵ | 4·10⁵ | 10⁶ |
|---|---|---|---|---|
| grid lscm | 1.81 | 1.42 | 0.64 | 0.40 |
| sphere lscm | 2.09 | 1.59 | 1.09 | 1.17 |
| grid tuttesym | 5.7 | 3.5 | 2.7 | 1.83 |
| sphere tuttesym | 7.6 | 3.9 | 1.9 | 1.75 |

(The columns give n for the LSCM systems; `tuttesym` has half as many rows. The
upper triangle holds about 3.0·10⁶ entries for LSCM at 4·10⁵ and 2.0·10⁶ for
`tuttesym` at 10⁶.)

- **At 10⁶ on the grid,** AMD's factorization takes 84 s and ND's 29 s; the
  orderings take 0.8 s and 5.2 s.
- **On the sphere,** AMD's fill is already close to METIS's, so the simplicial
  factor gains nothing from ND, and ND's ordering time is a loss of 9–17%.
- **`tuttesym` loses at every size measured.** Its factorization is cheap
  (4 s at 5·10⁵ rows), so ND's ordering time dominates.
- **So the threshold, 2.5·10⁶,** sits between LSCM at 10⁵ (0.74·10⁶ entries,
  where ND loses) and LSCM at 4·10⁵ (3.0·10⁶). It picks AMD for every
  `tuttesym` measured. It costs the sphere's LSCM 9–17% and gains 1.6–2.5× on
  the grid's.

### Vertex numbering (`--shuffle`)

The generators number vertices row by row (the sphere band by band). A chart
from a real mesh numbers them in its own order. So every measurement above was
repeated with the vertices relabelled at random (`--shuffle 1`; at 10⁵ also
seed 2). The figures are the work Σ c² over METIS's on the same numbering:

| Matrix | 10⁵ AMD | 10⁵ ND | 10⁵ AMD, shuffled | 10⁵ ND, shuffled (seed 1 / 2) | 10⁶ AMD | 10⁶ ND | 10⁶ AMD, shuffled | 10⁶ ND, shuffled |
|---|---|---|---|---|---|---|---|---|
| grid lscm | 0.99 | 1.001 | 1.80 | 1.052 / 0.998 | 2.29 | 1.029 | 2.65 | 1.041 |
| grid arap | 1.03 | 1.007 | 1.83 | 1.053 / 1.044 | 2.33 | 1.002 | 2.60 | 1.050 |
| grid sdhess | 1.00 | 1.050 | 1.83 | 1.050 / 0.990 | 2.32 | 0.999 | 2.65 | 1.059 |
| grid tuttesym | 1.14 | 1.023 | 1.87 | 1.003 / 0.987 | 1.22 | 1.033 | 2.64 | 0.993 |
| sphere lscm | 0.93 | 1.046 | 1.64 | 1.013 / 0.993 | 1.10 | 1.060 | 2.69 | 1.013 |
| sphere arap | 0.94 | 1.025 | 1.61 | 1.027 / 1.024 | 0.95 | 1.105 | 2.49 | 0.978 |
| sphere sdhess | 0.94 | 1.017 | 1.67 | 1.023 / 1.005 | 0.90 | 1.056 | 2.64 | 0.994 |
| sphere tuttesym | 1.01 | 1.010 | 1.66 | 0.977 / 1.036 | 1.33 | 1.031 | 2.68 | 1.032 |
| sphere, geometric mean | | 1.025 | | 1.010 / 1.014 | | 1.063 | | 1.004 |

- **AMD depends on the numbering; ND barely does.** Shuffled, AMD does 1.6–1.9×
  METIS's work at 10⁵ and 2.5–2.7× at 10⁶. ND's own work changes by −11% to
  +6%: it falls on the sphere at 10⁶ (`arap` 5.50e10 → 4.89e10) and rises a
  little on the grid (`arap` 5.29e10 → 5.58e10).
- **METIS varies too.** On the grid's `lscm` at 10⁵, its work is 1.70e9
  ordered, 1.60e9 under seed 1 and 1.70e9 under seed 2. A 5% bar is within
  that spread.
- **Against the bars, shuffled:**
  - the sphere's `arap` at 10⁶ passes (0.978);
  - the grid's ratios at 10⁵ land between 0.99 and 1.053, depending on the
    seed;
  - the grid's `sdhess` at 10⁶ is 1.059.

**`Auto`'s threshold, shuffled** (ND / AMD of `Ldlt`'s analyze plus
factorize):

| Matrix | 1.6·10⁴ | 10⁵ | 4·10⁵ | 10⁶ |
|---|---|---|---|---|
| grid lscm | 1.66 | 0.93 | 0.66 | 0.46 |
| sphere lscm | 1.80 | 1.04 | 0.67 | 0.38 |
| grid tuttesym | 5.3 | 3.0 | 1.59 | 0.98 |
| sphere tuttesym | 5.7 | 3.2 | 1.46 | 1.08 |

- **The crossover moves down.** Shuffled, it lies between about 0.75·10⁶ upper
  entries (LSCM at 10⁵, where the two are even) and 2·10⁶ (`tuttesym` at 10⁶,
  even again).
- **`auto_nd_min_nnz` stays 2.5·10⁶.**
  - Shuffled, it picks ND everywhere ND wins by more than 10%, and loses at
    most 7% where it picks AMD (LSCM at 10⁵).
  - Row by row, ND loses below about 3·10⁶ entries (by 42–59% on LSCM at
    10⁵), and on the sphere's LSCM at every size. A lower threshold would
    cost more there than it gains shuffled.
- **Step 5's re-measurement should use `--shuffle`,** since real charts aren't
  numbered row by row.

## Speed tuning

The owner asked for the fastest setting within 1.10–1.15× METIS's work,
aiming at about 2 s at 10⁶ rows, measured on both numberings. The defaults
became `leaf_size` 512 and `trials` 1, from 128 and 3.

**Protocol.** The machine and the METIS figures are as in "Measurements
(step 1)". The eight matrices are the grid and the sphere, each with `lscm`,
`arap`, `sdhess` and `tuttesym`, in row-major order and shuffled (seed 1).
- Quality is the work Σ c² over METIS's on the same numbering: the geometric
  mean over the eight matrices, and the worst of all sixteen.
- Time is `nd_order`'s mean per matrix, including `check_pattern`. Two runs
  share the machine, pinned to separate cores.
- At 10⁵ each time is the best of 3; at 10⁶ it is one run, with about ±10%
  noise between runs.

| Setting | 10⁵ row-major | 10⁵ shuffled | 10⁵ worst | 10⁵ time (row / shuffled) | 10⁶ row-major | 10⁶ shuffled | 10⁶ worst | 10⁶ time (row / shuffled) |
|---|---|---|---|---|---|---|---|---|
| leaf 128, 3 trials (step 1) | 1.022 | 1.024 | 1.053 | 0.29 / 0.47 s | 1.039 | 1.020 | 1.104 | 3.69 / 6.61 s |
| leaf 256 | 1.037 | 1.047 | 1.075 | 0.24 / 0.39 s | 1.044 | 1.026 | 1.110 | 2.89 / 5.69 s |
| 1 trial | 1.054 | 1.026 | 1.093 | 0.23 / 0.37 s | 1.061 | 1.044 | 1.081 | 2.66 / 5.69 s |
| leaf 256, 2 trials | 1.037 | 1.039 | 1.078 | 0.20 / 0.33 s | 1.046 | 1.037 | 1.112 | 2.48 / 5.30 s |
| leaf 256, 1 trial | 1.069 | 1.047 | 1.109 | 0.18 / 0.32 s | 1.066 | 1.051 | 1.086 | 2.33 / 4.98 s |
| leaf 384, 1 trial | | | | | 1.072 | 1.057 | 1.092 | 2.10 / 4.93 s |
| leaf 512, 2 trials | 1.074 | 1.077 | 1.113 | 0.16 / 0.30 s | 1.058 | 1.050 | 1.124 | 2.18 / 4.90 s |
| **leaf 512, 1 trial (default)** | 1.104 | 1.084 | 1.146 | 0.12 / 0.26 s | 1.079 | 1.064 | 1.100 | 1.93 / 4.62 s |
| leaf 512, 1 trial, 4 passes | 1.101 | 1.083 | 1.156 | 0.14 / 0.27 s | 1.080 | 1.048 | 1.102 | 1.97 / 4.65 s |

- **The default** is the fastest setting that meets the amended bars:
  every matrix within 1.15× of METIS at 10⁵ and 1.10× at 10⁶, on both
  numberings. The margins are thin. The worst matrices are 1.1462 at 10⁵
  (sphere `sdhess`) and 1.0995 at 10⁶ (sphere `tuttesym`), both row-major. A
  change to the ordering must be checked against the bars again.
- **Knobs that didn't pay:**
  - 4 refinement passes are as fast as 8 at 10⁶ and cross 1.15 at 10⁵;
  - 4 or 8 initial tries instead of 16 save no measurable time;
  - 2 refined candidates instead of 4 lose quality (10⁶ worst 1.135) for no
    time;
  - 1 or 2 refinement passes cost 4–6% at 10⁵.
- **Shuffled input is still 2.4× slower than row-major at 10⁶,** for two
  reasons:
  - **Memory locality.** `nd_order` keeps each part's vertices in input
    order, so a random numbering makes every level's access random.
  - **Irregular matchings.** A random numbering makes the matching's visiting
    order and tie-breaks irregular. Those matchings give better separators
    (shuffled quality beats row-major's above) and cost time downstream.
- **A breadth-first relabelling was tried and rejected.** It relabelled the
  compressed graph breadth-first, with hashed matching tie-breaks and a strided
  visiting order to keep some irregularity:
  - at leaf 512 with 1 trial, shuffled time fell to 3.49 s at 10⁶;
  - row-major time rose to 3.01 s;
  - shuffled quality fell to 1.110 (10⁶) and 1.122 (10⁵), with worst cases
    of 1.153 and 1.169;
  - with plain index tie-breaks, the 10⁶ geometric mean was 1.10.
- **Two exact speedups came with the tuning:**
  - `check_pattern`'s symmetry check is O(nnz): 0.44 s → 0.14 s at 10⁶
    shuffled;
  - `nd_order`'s compression keys are grouped by hash bucket instead of
    fully sorted.

  Neither changes an ordering.
- **Below 2 s shuffled needs parallelism.** Step 4 may order the two halves of
  each bisection in parallel.
- **`Auto`'s threshold** was measured with step 1's defaults. Step 5
  re-measures it with these, on shuffled numbering.

## The symbolic analysis (`solve/supernodal.h`)

```cpp
solve::SupernodalSymbolic s;
solve::analyze_supernodal(a, perm, {}, s); // perm: any ordering, e.g. amd_order's
```

`analyze_supernodal` computes everything the multifrontal factorization needs, so
that `factorize` never searches.
- **Input:** a pattern that passes `check_pattern`, in either storage, and an
  ordering (`perm[k]` = the row eliminated k-th).
- **Bad input:** a bad pattern, a bad permutation, or `drop_zeros` without values
  returns `InvalidInput` and leaves the result empty.
- **What it reads:** only the pattern, plus the values under `drop_zeros`.
- **Determinism:** every decision is made in integers, and every tie is broken by
  index, so the result is a pure function of the pattern, the ordering and the
  options.

### What it computes

- **`perm`** is the final elimination order: the caller's ordering composed with a
  postorder of the elimination tree, then with the relaxed supernodes' column
  order. Both are topological orders of the tree, so L's structure is the same
  column for column. `iperm` is its inverse.
- **`col_count[k]`:** the true entries below the diagonal in column k, by final
  position. They equal `Ldlt`'s for the same permutation, and
  `nnz_l_structural` is their sum, `Ldlt::nnz_l()`.
- **Supernodes.** Supernode s owns the columns `[sn_first[s], sn_first[s + 1])`
  (width w). Below them sit the rows `sn_rows[sn_row_ptr[s] ..]` (r of them,
  ascending).
  - Its front has m = w + r rows: its own columns, then those rows.
  - Its block of L is the front's first w columns, m × w column-major at
    `l_offset[s]`, with the unit diagonal implicit.
  - Its update matrix is the r × r trailing part's lower triangle, packed by
    columns (`packed_index`).
  - `sn_parent`, and `sn_child_ptr`/`sn_child` with the children ascending.
- **`nnz_l`** counts the stored entries below the diagonal, relaxation's zeros
  included.
- **The assembly map:** `a.vals[asm_src[q]]` goes to `L[asm_dst[q]]`, a global
  offset, for q in `[asm_ptr[s], asm_ptr[s + 1])`.
  - Every entry read (the upper triangle, diagonal included) appears exactly
    once, except the dropped ones. A missing diagonal is simply absent.
  - Grouped by supernode, so a task assembles only its own fronts.
- **The extend-add map:** `ea_map` is parallel to `sn_rows`, and gives each of a
  supernode's rows its index in the parent's front.
- **`sn_work`:** each front's operation count, Σ over its columns of (entries
  below the diagonal)². It is used for the schedule only.
- **The schedule** and **the arena:** see below.

### The algorithm

- **The elimination tree:** Liu's algorithm with path compression, on the
  pattern permuted by `perm`.
- **The postorder:** roots ascending, children ascending.
- **Column counts:** after Gilbert, Ng and Peyton (1994), from the paper.
  - Column j's count is the number of row subtrees that contain j.
  - Each row subtree is encoded as +1 at each of its leaves, −1 at the least
    common ancestor of each two leaves consecutive in postorder, and −1 at the
    row's parent. Summing over each subtree gives the counts.
  - j is a leaf of row i's subtree when no earlier column of row i lies in j's
    subtree. The least common ancestors come from a disjoint-set forest of the
    finished nodes.
  - This is O(nnz(A)·α), with no walk over L's rows.
- **Fundamental supernodes:** j joins j − 1's supernode when j is j − 1's parent,
  j − 1 is its only child, and j's count is one less.
- **Relaxed supernodes** (Ashcraft and Grimes, 1989):
  - Bottom up, each child joins its parent's group, in increasing order, while
    `kRelaxRules` allow it.
  - A group's structure is its top supernode's rows, and its members' columns
    are padded with zeros to it.
  - A merge is allowed when the merged width is within a rule's `max_width`, and
    at most `zeros_num / zeros_den` of the stored entries are zeros. The first
    rule whose width admits the merge decides.
  - The rules:

    | Merged width | Zeros allowed |
    |---|---|
    | ≤ 4 | any |
    | ≤ 16 | 30% |
    | any | 5% |

  - The rules fix the factor's layout and so its bits. Step 5 tunes them; changing
    one changes the supernodal factor's golden.
  - Merging siblings changes the column order. The final order is a postorder of
    the groups, each group's columns after its children's subtrees.
- **Row structures:** a supernode's rows are those of its entries below its
  columns, together with its children's rows below them. They are sorted with
  `std::sort` on unique keys.
- **`drop_zeros`** (owner decision 3, plan §5.5):
  - The off-diagonal entries that are exactly ±0 are left out of the pattern;
    the upper triangle's value decides for both (i, j) and (j, i).
  - The ordering must be computed on the dropped pattern: `drop_zero_entries`
    gives it, in A's storage.
  - `dropped` lists the positions left out, for `factorize` to check (step 3).
  - Use it only where zeros are structural, as in ARAP's u–v blocks. A Newton
    iteration's values change, so its zeros are not structural.

### The schedule

- **Tasks are whole subtrees:**
  - Starting from the roots, the heaviest subtree (ties: the smaller root) is
    split into its children while its work exceeds total / 48. The split-off
    root becomes a top front.
  - Below 2²⁴ in total work, nothing is split.
  - Consecutive subtrees then share a task while their work stays under the
    limit.
- **The lists:** `sched[task_ptr[t] .. task_ptr[t + 1])` lists task t's supernodes,
  and `sched[task_ptr[ntasks] ..]` the top fronts. Each list ascends, which is a
  postorder.
- **`sn_task[s]`** is s's task, or −1 for a top front.
- The schedule changes no bit; step 4 runs the tasks in parallel.

### The arena

Each update matrix lives in the arena, in doubles. Supernode s builds its update
matrix at `u_work[s]`, then moves it to `u_offset[s]` once its children's are
consumed. The two are equal when it has no children on its stack.
- **The stacks:** each one works the same way. A front's update matrix goes on
  top, above its children's. Once those are consumed, it moves down to where the
  first of them began.
- **The top arena (`top_arena`)** holds, first, a slot for each task's roots
  (whose parents are top fronts), where they are built and stay until a top front
  consumes them; then the top fronts' stack.
- **Every other supernode of a task** uses a scratch stack of `task_arena`
  doubles, with offsets relative to the scratch's start (`in_scratch[s]`). A task
  leaves its scratch empty, so one scratch per worker serves every task it runs.
- **Serially** the arena is `top_arena + task_arena` (`arena_size`).

## Tests of the symbolic analysis

`test_solve_sn_symbolic` (about 7 s in a gcc Debug build):
- **Matrices:**
  - edge cases: empty, one row, a diagonal, a path in natural and AMD order, a
    dense block, two components with an isolated row and a star, missing
    diagonals;
  - random diagonally dominant and Gram matrices, grid LSCM and Laplacian
    systems under AMD, LSCM in natural order;
  - a 90 × 90 LSCM grid, which splits into 20 tasks.
- **Against `Ldlt` on the final permutation:**
  - the column counts, column by column, and `nnz_l_structural`;
  - every true entry of a column lies in its supernode's structure.
- **Fundamental supernodes** (relaxation off):
  - they partition the columns;
  - each is a chain in the elimination tree, with exact, nested structures;
  - no two neighbours could be one.
- **The maps, decoded:**
  - each value read lands at its own (row, column) of P A Pᵀ, once, and a
    dropped one nowhere;
  - each extend-add index names the same row in the parent's front.
- **A reference multifrontal LDLᵀ:**
  - It runs through the maps and the arena in the schedule's order, on one
    worker.
  - Every update matrix is allocated where nothing live is, each task leaves its
    scratch empty, and the highest ends reached equal `top_arena` and
    `task_arena`.
  - L and D agree with `Ldlt`'s to 2⁻³⁰, and relaxation's zeros stay exactly
    zero.
- **Upper and Full storage** give the same analysis, except for the positions
  read.
- **`drop_zeros`** on LSCM with ARAP-like u–v zeros:
  - the dropped list is exactly the zero positions read;
  - the analysis equals that of the dropped matrix;
  - the reference factorization of the full matrix matches `Ldlt`'s;
  - with Upper storage, the same entries are dropped;
  - for `drop_zero_entries`, a zero in the upper triangle drops both entries,
    and a zero only below the diagonal drops neither.
- **Invalid input:** a short, repeated or out-of-range permutation, `drop_zeros`
  without values, and a bad pattern.
- **A determinism golden** over every array, for three matrices. It is the same
  under gcc and clang.

## Measurements (step 2)

`bench_ldlt --symbolic` compares `analyze_supernodal` with `Ldlt`'s symbolic
analysis, both given one AMD ordering, on the grid's LSCM and Laplacian systems.
- **Machine:** an Intel Xeon at 2.1 GHz, gcc 13.3 `-O2`, pinned to one core.
- **Repeats:** best of 3; at 10⁶, one run.

| | n | `Ldlt` | supernodal | Supernodes (fundamental) | Stored / true entries | L | Arena (top + scratch) | Tasks | Top fronts' work | Largest front |
|---|---|---|---|---|---|---|---|---|---|---|
| LSCM | 100 348 | 0.041 s | 0.045 s | 15 483 (25 349) | +4.1% | 76 MB | 20 + 1 MB | 22 | 68% | 986 |
| Laplacian | 50 174 | 0.009 s | 0.012 s | 10 245 (25 349) | +10.1% | 20 MB | 5 + 0 MB | 22 | 66% | 493 |
| LSCM | 1 002 524 | 0.60 s | 0.63 s | 155 983 (251 437) | +2.5% | 1165 MB | 291 + 16 MB | 20 | 69% | 3 646 |
| Laplacian | 501 262 | 0.14 s | 0.19 s | 101 997 (251 437) | +6.3% | 304 MB | 73 + 4 MB | 20 | 69% | 1 823 |

- **Analysis time** is about `Ldlt`'s symbolic analysis: 0.94–1.36×.
- **L's blocks** include the upper triangle of each diagonal block, so they hold
  somewhat more than the stored entries.
- **The arena:**
  - Packed update matrices halve it against square ones. One serial stack would
    peak at 112 MB at 10⁶.
  - With tasks, the task roots' slots dominate the top arena: 30 roots and 179 MB
    at 10⁶. All of them are live when the top fronts start.
  - A stack per task, with square update matrices, needed 815 MB at 10⁶. One
    scratch per worker needs 16 MB.
  - Step 4 may start top fronts as soon as their children are done, and reuse
    the slots.
- **Under AMD,** the top fronts hold about 69% of the work, as in the research
  note's prototype (about 60%).

## The numeric factorization (`SupernodalLdlt`, step 3)

`SupernodalLdlt` (`solve/supernodal.h`, `solve/supernodal_factor.cc`) has
`Ldlt`'s interface: `analyze`, `factorize(a, shift_rel)`, `compute`,
`solve(b, x, nrhs)`, `inverse_norm1_estimate`, `info()` and the same statuses.
`SupernodalSolver` wraps it as a `LinearSolver` named `"supernodal"`.

### `SupernodalOptions`

| Option | Default | Meaning |
|---|---|---|
| `pivot_rel`, `pivot_floor_rel` | 2⁻⁴⁰, 2⁻⁶⁰ | The pivot rule, as `LdltOptions'` |
| `ordering`, `auto_nd_min_nnz` | `Auto`, 4·10⁶ | As `LdltOptions'`; the threshold is higher (step 5) |
| `amd`, `nd` | | The orderings' options |
| `drop_zeros` | false | Leave exact ±0 off-diagonal entries out of the pattern |
| `kernel` | `Auto` | The dense kernels (step 5); changes no bit |

### Differences from `Ldlt`

- **`permutation()`** is the ordering composed with the supernodes' postorder.
  `info().pivot` indexes it; `info().pivot_row` is the row of A, so compare
  `pivot_row` across the two classes, not `pivot`.
- **`permutation()` is not a fixed point.** Passed back to `analyze(a, perm)`,
  it gives a different postorder, so a different (equally valid) factor. To
  factor two classes on one order, give both the same `amd_order` result.
- **`nnz_l()`** counts the stored entries: whole supernode blocks, including
  relaxation's zeros. `nnz_l_structural()` is the true count, as `Ldlt`'s.
- **`l_values()`** is the column-major blocks, not CSC.

### A front

Supernode s with w columns and m rows (w pivots, then the r = m − w rows below)
has a front:
- **The L block** in `lx`, m × w, column-major. It is the front's left columns,
  and becomes L's columns of s once factored.
- **The update matrix,** r × r, lower triangle packed by columns, in the arena at
  `u_work[s]`.

`factorize` handles the supernodes in `sched` order (a postorder). For each one:
1. Zero the block and the update matrix.
2. Add A's entries (`asm_dst`/`asm_src`), then the shift on the diagonal.
3. Extend-add the children's update matrices, in increasing child order.
4. Factor the w pivots (below).
5. Move the update matrix down to `u_offset[s]` (memmove).

### The panel kernel (the summation order)

The w pivots are factored right-looking, in panels of `kPanelWidth` = 64
columns:
- **Inside a panel,** column k checks its pivot dₖ, keeps the unscaled column
  (W = L D) in `wcol`, divides by dₖ, then subtracts its products from the
  panel's later columns one at a time.
- **Below and right of the panel,** C −= L Wᵀ, in 8 × 4 tiles. Each entry's sum
  starts at +0.0, adds the products over the panel in column order, and is
  subtracted once. The tiles read packed copies (`lpack`, `wpack`); packing
  changes no bit.
- W is not rounded through D: each product is L(i, k) · W(j, k), with W(j, k)
  the value before the division.

This order is the definition of the bits. Step 5's SIMD kernels reproduce it
("Kernels" below).

### Pivots and statuses

Column k's threshold is max(`pivot_rel` · |aₖₖ + shift|, `pivot_floor_rel` ·
maxᵢ |aᵢᵢ + shift|). A pivot is NotFinite, Singular (|dₖ| ≤ threshold) or
Indefinite (dₖ < 0), checked in that order.

A front stops at its first bad pivot. Later supernodes whose first column
comes after it are skipped; the others still run. So `info()` reports the bad
pivot with the smallest elimination index, the one a column-by-column
factorization would find.

### The solve

`y = P b`, then:
1. **Forward,** column by column of L, scattering each column's products into
   the rows below.
2. **Divide** by D.
3. **Backward,** columns in reverse, each one summing its rows in increasing
   order.

Several right-hand sides are interleaved (`y[k * nrhs + c]`). nrhs 1, 2 and 3
have their own instantiations; others take a generic path. Each column's
result has the bits it would have if solved alone.

Since step 5, both passes gather each supernode's rows below its block into a
contiguous buffer, run dense loops over the block, and (forward) scatter them
back. Each entry gets the same operations in the same order as before.

### `drop_zeros`

With `drop_zeros`, `analyze` needs the values and orders the pattern without
the exact ±0 off-diagonal entries (`drop_zero_entries`). `factorize` checks the
dropped positions still hold ±0; if not, it fails with InvalidInput and
`PatternError::DroppedNonzero`. The factor differs from that of the full
pattern only in where zeros are stored; the tests check this to a tolerance,
not bit for bit.

### Determinism

- Only + − × ÷ and comparisons, under the library's strict FP flags (no FMA,
  `FLT_EVAL_METHOD == 0`, asserted).
- Since step 4, the factorization, the solve and the estimate run in the
  default FP environment whatever the caller's (`platform::ScopedDefaultFpEnv`,
  "Parallelism" below).
- `test_solve_supernodal`'s golden hashes L and D, the solutions, and
  `inverse_norm1_estimate`, for five matrices under AMD, including a front of
  at least 256 rows (full panels and edge tiles). The digests are the same
  under gcc and clang, in Debug and Release.

## Tests of the numeric factorization

`test_solve_ldlt`'s shared suite runs over both `Ldlt` and `SupernodalLdlt`
(a template over the factor type):
- backward error ≤ 2⁻⁴⁰ and agreement with Eigen's `SimplicialLDLT`;
- the statuses and the first bad pivot (by `pivot_row`), the shift, and
  invalid input;
- several right-hand sides bit-identical to one at a time;
- the given ordering, against `analyze(a, amd_order(a))`.

`test_solve_supernodal` (about 5 s in a gcc Debug build):
- **Against `Ldlt` on the same permutation:** L and D to 2⁻³⁰, relaxation's
  padding exactly zero. The matrices: a diagonally dominant one, LSCM, a
  Laplacian, Tutte on a sphere, and dense 300, 64 and 65 (one front, full and
  edge panels).
- **The first bad pivot:** 40 LSCM grids with one to four diagonals set to 0 or
  −10³. The status, step and row match `Ldlt`'s on the same permutation.
- **`drop_zeros`:** on LSCM with ARAP-like u–v zeros:
  - fewer stored entries, and the solution of the full pattern to 2⁻³⁰;
  - the same permutation and D as given `amd_order` of the dropped pattern;
  - `DroppedNonzero` when a dropped value becomes nonzero, but not for −0;
  - InvalidInput without values.
- **`SupernodalSolver`** through `LinearSolver`.
- **The golden** (above).

## Measurements (step 3)

`SupernodalLdlt` against `Ldlt` given the same permutation, on the grid's LSCM
and Laplacian systems, row-major and with the vertices shuffled
(`relabel_vertices`).
- **Machine:** an Intel Xeon at 2.1 GHz, gcc 13.3 `-O3`, pinned to one core.
- **Repeats:** best of 3; at 10⁶, one run (about ±10%).
- **Ordering:** `Auto`, so AMD at 10⁵ and nested dissection at 10⁶ (#39's
  defaults: leaf 512, 1 trial).
- **Solve:** one right-hand side, and three at once.

| | n | Analyze | Factor: `Ldlt` | Factor: supernodal | Speed-up | Solve: `Ldlt` | Solve: supernodal | Solve: 3 at once | Stored L |
|---|---|---|---|---|---|---|---|---|---|
| LSCM | 101 246 | 0.09 s | 0.88 s | 0.24 s | 3.7× | 26 ms | 28 ms | 35 ms | 58 MB |
| LSCM, shuffled | 101 246 | 0.24 s | 1.47 s | 0.36 s | 4.1× | 31 ms | 32 ms | 42 ms | 72 MB |
| Laplacian | 50 623 | 0.03 s | 0.10 s | 0.04 s | 2.6× | 6 ms | 7 ms | 7 ms | 15 MB |
| Laplacian, shuffled | 50 623 | 0.07 s | 0.18 s | 0.06 s | 3.0× | 8 ms | 9 ms | 11 ms | 19 MB |
| LSCM | 1 005 358 | 3.3 s | 37.4 s | 7.7 s | 4.9× | 0.40 s | 0.40 s | 0.56 s | 855 MB |
| LSCM, shuffled | 1 005 358 | 6.4 s | 40.4 s | 7.7 s | 5.3× | 0.36 s | 0.38 s | 0.51 s | 834 MB |

- **The factorization** is 2.6–5.3× faster than `Ldlt`'s, serially and with
  plain C++ kernels. Steps 4 and 5 add threads and wider kernels.
- **The solve** runs at about `Ldlt`'s speed: it reads L once per right-hand
  side either way. Three right-hand sides at once cost 1.2–1.5× one.
- **At 10⁶,** the analysis is mostly the ordering. Under step 1's ND defaults
  (leaf 128, 3 trials), the row-major analysis took 5.5 s and the factor 8.1 s
  (829 MB): the tuned ordering costs 3% more fill and saves 2.2 s.

## Parallelism (step 4)

Threads change no bit: the factor, the solutions and `nd_order`'s permutation
are the serial ones at any thread count. Parallelism partitions outputs; it
never splits a sum, and no atomic touches a value.

### Threads

- **The pool:** `util/task.h`'s worker pool, through `parallel_for_dynamic`.
  Workers take the next unclaimed item, so items of uneven size balance. Which
  worker runs an item only picks its scratch space.
- **`max_threads`** (`SupernodalOptions`, `NdOptions`): 0 uses the pool's
  workers (the machine's cores, at most `LITESTL_WORKERS_COUNT`). For the
  ordering, `SupernodalOptions::max_threads` also caps `nd`'s.
- **Inside a pool task,** everything runs serially, as `parallel_for_chunks`
  does, so callers may factor from pool tasks.
- **The FP environment:** `factorize`, `solve`, `inverse_norm1_estimate` and
  `nd_order` run in the default environment (round to nearest, no FTZ or DAZ)
  whatever the caller's, on the calling thread and in every pool item
  (`platform::ScopedDefaultFpEnv`). Pool threads keep the environment of the
  thread that started the pool, so each item sets its own.

### `nd_order`

- **Rounds.** While there are fewer than 4 parts per worker, each round
  bisects every part once. After that, or for a part under 1/(4 · workers) of
  the graph, a worker orders the part to the end.
- **Why the result is the serial one.** Every part owns a range of the
  compressed vertices and a range of output positions, set by its parent. Its
  ordering reads only its own vertices. The workers share the graphs read-only
  and keep their own scratch (`loc_` and `oloc_` became per worker). `NdInfo`'s
  counts are summed and the depth is the maximum. The trace is sorted by
  position in every path.
- **`parallel_min`** (20 000 compressed vertices): smaller graphs are ordered
  serially. Tests set 0.

### The factorization

1. **The tasks** (the schedule's subtrees) run on any worker, largest first.
   Each worker has its own scratch stack of `task_arena` doubles and its own
   panel buffers, and a task's roots write their own slots in the top arena.
   The arena is `top_arena + workers · task_arena`.
2. **The top fronts** run in order on the calling thread, with each large front
   split across the workers:
   - **the rows below each panel** in chunks of 2 · `chunk_columns` rows. Each
     chunk works on a private copy and writes it back once, so chunks share no
     cache line but at their ends; each entry gets the same operations in the
     same order as column by column;
   - **the trailing update** in chunks of `chunk_columns` columns;
   - **the extend-add** of a large child in chunks of its columns. The
     children still go in order, and each child column adds to one front
     column.
3. **With one task** (a matrix under `task_min_work`, or one heavy front), the
   task's own large fronts are split the same way.

**The first bad pivot.** A task stops at its first bad pivot; its later
supernodes come later in elimination order. The smallest over the tasks then
skips the top fronts after it, as serially. So the status and pivot are the
serial ones, while the contents of a failed factor differ.

### Test-only overrides

None of these changes a bit; tests lower them so that small matrices run the
parallel paths.

| Option | Default | Meaning |
|---|---|---|
| `SupernodalOptions::task_min_work` | 2²⁴ | Below this total work the schedule is one task |
| `SupernodalOptions::chunk_min_work` | 2²¹ | Trailing updates of at least this many multiply-adds are split |
| `SupernodalOptions::chunk_columns` | 64 | Columns per trailing-update chunk; rows per panel chunk are twice this |
| `NdOptions::parallel_min` | 20 000 | Graphs of fewer compressed vertices are ordered serially |

## Tests of parallelism

- **`test_solve_supernodal`'s golden** gives the same three digests:
  - serially;
  - at 1, 2 and 8 threads with every override at its smallest (each matrix
    split into many tasks, every trailing update in 4-column chunks);
  - with one task and chunked fronts;
  - from inside a pool task;
  - with the caller's rounding mode upward, and on x86 FTZ and DAZ set.
- **Subnormal values:** a matrix scaled into the subnormal range factors to
  the same bits with the caller's FTZ and DAZ set (x86).
- **The first bad pivot** in parallel matches the serial status, step, row and
  value on the 40 planted cases.
- **`test_solve_nd`:** the permutation, info and trace at 1, 2, 3 and 8 threads
  with `parallel_min` 0 equal the serial ones; the same from inside a pool
  task; the golden (unchanged) at 1, 2 and 8 threads.
- **ThreadSanitizer** (gcc, `-fsanitize=thread`, not in CI) reports nothing on
  either test.

## Measurements (step 4)

`SupernodalLdlt` on the grid's LSCM systems at 1, 2 and 4 threads (`max_threads`),
row-major and shuffled; the factor's bits were identical at every thread count.
- **Machine:** the 4-core Xeon VM at 2.1 GHz, gcc 13.3 `-O3`. It has no 8
  cores; "On the owner's machine" below gives the 8-thread figures.
- **Repeats:** best of 5 at 10⁵, of 2 at 10⁶. Between runs the times vary by
  up to ±30% at 10⁵ and ±10% at 10⁶.
- **Analyze** includes the ordering: AMD at 10⁵, nested dissection at 10⁶.

| | n | Threads | Analyze | Factor | Factor speed-up |
|---|---|---|---|---|---|
| LSCM | 101 246 | 1 | 0.09 s | 0.35 s | |
| | | 2 | 0.09 s | 0.17 s | 2.1× |
| | | 4 | 0.06 s | 0.12 s | 2.9× |
| LSCM, shuffled | 101 246 | 1 | 0.18 s | 0.39 s | |
| | | 2 | 0.17 s | 0.22 s | 1.8× |
| | | 4 | 0.12 s | 0.14 s | 2.8× |
| LSCM | 1 005 358 | 1 | 3.24 s | 7.70 s | |
| | | 2 | 2.24 s | 4.76 s | 1.6× |
| | | 4 | 1.80 s | 2.73 s | 2.8× |
| LSCM, shuffled | 1 005 358 | 1 | 6.53 s | 7.16 s | |
| | | 2 | 4.45 s | 3.87 s | 1.9× |
| | | 4 | 3.61 s | 2.36 s | 3.0× |

`nd_order` alone at 10⁶ (one run each): 2.55 s at 1 thread, 1.73 s at 2 and
1.12 s at 4 row-major; 5.36, 3.48 and 2.50 s shuffled.

- **At 10⁶,** 4 threads factor 2.8–3.0× faster than 1 (an earlier run gave
  3.1×). The top fronts hold about 62–69% of the work and run with their
  panels, trailing updates and extend-adds split.
- **At 10⁵,** each top front is small (the largest has 726 rows), so each
  parallel call holds a few dozen items of 50–200 µs, and waking the pool
  costs about 50 µs per call. In that root front, timed alone, 4 threads sped
  the trailing updates up 1.8× and the panels' rows 1.1×; each row chunk ran
  about 1.7× slower than serially. The rest of the front (diagonal blocks,
  zeroing, assembly) is serial. Step 5's kernels change these costs.
- **The ordering** runs its first bisection serially, as well as the
  compression and the pattern check: about 2.3× at 4 threads.

### On the owner's machine

UberTopo measured the same factorization on the owner's machine: 16 physical
cores, Windows, clang-cl Release. The harness was a throwaway one, outside the
repository.
- **Matrix:** the 707 × 707 grid's `lscm_system`, seed 2026 (n = 1 002 524),
  and the same at 224 × 224.
- **Repeats:** best of 3 `factorize` calls at each `max_threads`.
- **Bits:** a hash of the solve was the same at every thread count.

| | 1 | 2 | 4 | 8 | 12 | 16 threads |
|---|---|---|---|---|---|---|
| LSCM 10⁶, factor | 4.30 s | 2.22 s | 1.50 s | 0.94 s | 0.68 s | 0.70 s |
| Speed-up | | 1.9× | 2.9× | 4.6× | 6.3× | 6.1× |
| LSCM 10⁶ shuffled, factor | 4.61 s | 2.32 s | 1.31 s | 0.85 s | 0.77 s | 0.84 s |
| Speed-up | | 2.0× | 3.5× | 5.4× | 6.0× | 5.5× |

- **G4's thread target is met:** 8 threads factor 4.6× (row-major) and 5.4×
  (shuffled) faster than 1, against 3×. Beyond 12 threads the speed-up stops.
- **Analyze** (with the ordering) takes 1.78 s at 1 thread and 1.24 s at 8
  row-major, and 3.29 s and 1.74 s shuffled. One 16-thread shuffled run took
  3.42 s, an outlier.
- **At 10⁵** the factor takes 0.150 s at 1 thread and 0.054 s at 8 (2.8×),
  and gains nothing beyond 8.

## Kernels (step 5)

`SupernodalOptions::kernel` picks the factorization's dense kernels. `Auto`,
the default, takes the widest the CPU has. Every kernel gives the same bits.

| Kernel | Runs on | Trailing update (8 × 4 tiles) | Rows below a panel |
|---|---|---|---|
| `Portable` | everything; the only kernel off x86-64 | plain C++; the compiler may vectorize it | column by column |
| `Sse2` | x86-64 | two passes of 4 × 4, eight 2-wide accumulators | blocks of 8 rows |
| `Avx2` | x86-64 with AVX2 (`platform::cpu_has_avx2`) | eight 4-wide accumulators | blocks of 16 rows |

- **Why the bits agree.** SIMD runs only across entries, so a lane computes
  what the portable code computes for that entry. There is no FMA: no
  `-mfma`, no FMA intrinsic, and `solve/`'s `-ffp-contract=off` still applies.
- **The rows below a panel.** The portable kernel updates them column by
  column, as in step 3. The SIMD kernels take each panel column in turn over
  a block of rows held in registers: entry (i, j) subtracts x(i, k) · w(j, k)
  for k = 0, …, j − 1 in order, is copied to W, and is divided by dⱼ. Those
  are the same operations in the same order.
- **Compilation.** The AVX2 kernels carry `__attribute__((target("avx2")))`
  on gcc and clang, not a flag for the file, so no shared inline function
  gets an AVX2 copy. MSVC compiles AVX intrinsics without a flag; the kernels
  call `_mm256_zeroupper` before calling SSE code.
- **A kernel the build or CPU lacks** falls back to the widest below it
  (`SupernodalLdlt::kernel_for`): `Avx2` becomes `Sse2` without AVX2, and
  every kernel becomes `Portable` off x86-64. AArch64 has no NEON kernel; it
  runs the portable one.
- **Packing** for the trailing update copies whole blocks of 8 or 4 rows.

## Tests of the kernels

- **`test_solve_supernodal`'s golden** gives the same three digests under each
  kernel this build and CPU have: serially, and at 2 threads with every
  trailing update in 4-column chunks (8-row panel chunks, so the SIMD kernels'
  short row blocks run too). CI's x86-64 machines have AVX2, so every CI job
  runs all three kernels. It also checks that `Auto` resolves as `Avx2` does.
- **MSVC:** no build passes `/arch:AVX2`, so only the AVX2 kernels' own
  intrinsics use AVX. The windows-msvc job (Debug) checks every kernel's
  digests; an optimized Windows build is checked by the owner's `vs-clang`
  Release run of the golden (G3).

## Measurements (step 5)

- **Machine:** the 4-core Xeon VM at 2.1 GHz, gcc 13.3 `-O3`, one thread
  pinned to one core unless stated.
- **Protocol (§7 of the plan):** one binary, candidates interleaved, best of
  3. Between runs the times vary by up to ±30%.
- **Matrices:** the plan's meshes (`bench_ldlt`'s grid and sphere), row-major
  and shuffled (`--shuffle 1`).

### G4: one thread against `Ldlt` with AMD

`factorize` alone on the 707 × 707 grid's LSCM system (n = 1 002 524).
`SupernodalLdlt` orders by nested dissection (`Auto`); `Ldlt` by AMD. The
three kernels' factors were identical.

| | `Ldlt` + AMD | Portable | SSE2 | AVX2 |
|---|---|---|---|---|
| Row-major | 92.5 s | 7.49 s (12.3×) | 6.71 s (13.8×) | 3.63 s (25.5×) |
| Shuffled | 104.7 s | 7.08 s (14.8×) | 6.09 s (17.2×) | 3.94 s (26.6×) |

- **G4's 8× is met** with the SSE2 kernel: 13.8× row-major, 17.2× shuffled.
- **The trailing update** does 2.96·10¹⁰ multiply-adds here: 4.4·10⁹ per
  second for the whole SSE2 factor, 8.2·10⁹ for AVX2. Without FMA, SSE2 does
  at most two per cycle and AVX2 four, so both are bound by the clock. The
  portable kernel, which gcc vectorizes with SSE2, is 10–15% slower than the
  explicit SSE2 one.
- **Before step 5,** the same factor took 8.6–8.8 s (one run each).
- **`Ldlt`'s time depends on the grid's size:** AMD's fill is 1.23·10⁸ on the
  707² grid but 1.03·10⁸ on the 708² one, where `Ldlt` took 47 s.

### The solve

At 10⁶ (shuffled grid LSCM, one right-hand side) the gathered solve takes
0.35–0.36 s, against 0.42–0.43 s before step 5, with the same bits. The
backward pass is still a chain of dependent subtractions per column. Taking
each supernode's rows below its block first, for several columns at once,
measured 12% faster at 2·10⁵, but it changes the solutions' bits; the owner
chose to keep them (2026-12-06).

### Small systems (owner decision 1)

`bench_ldlt --supernodal` at 10² to 10⁴ triangles: `SupernodalLdlt` and `Ldlt`
both with AMD, the AVX2 kernel, one thread. Operations under 20 ms are
repeated and averaged. The table gives `Ldlt`'s time over the supernodal
one's for analyze plus factorize, row-major / shuffled; above 1 the supernodal
factor is faster.

| Matrix (n at each size) | 10² | 3·10² | 10³ | 3·10³ | 10⁴ |
|---|---|---|---|---|---|
| grid lscm (124 … 10 078) | 0.57 / 0.55 | 0.63 / 0.61 | 1.06 / 1.01 | 1.62 / 1.26 | 2.46 / 2.16 |
| sphere lscm (88 … 9 898) | 0.52 / 0.51 | 0.70 / 0.54 | 0.92 / 1.31 | 1.43 / 1.30 | 2.11 / 1.98 |
| grid tuttesym (36 … 4 761) | 0.40 / 0.41 | 0.51 / 0.48 | 0.49 / 0.60 | 0.87 / 0.67 | 1.30 / 1.15 |
| sphere tuttesym (36 … 4 851) | 0.42 / 0.40 | 0.54 / 0.49 | 0.47 / 0.62 | 0.87 / 0.83 | 1.16 / 1.08 |

- **The crossover** is near 10⁴ entries in A's upper triangle: n ≈ 1 000 for
  LSCM, 3 000–5 000 for `tuttesym`. Below it the supernodal factor is up to
  2.5× slower.
- **In absolute terms** the loss is small: 71 µs against 40 µs for the
  124-unknown grid LSCM, 2.0 ms against 1.4 ms for the 1 369-unknown
  shuffled `tuttesym`.
- **Where:** `analyze`. The supernodal analysis (postorder, column counts,
  supernodes, row structures, maps, schedule) costs about twice `Ldlt`'s
  symbolic analysis at these sizes, spread over many small passes and
  allocations. `factorize` is already faster than `Ldlt`'s from about 300
  unknowns.
- **The owner's decision (2026-12-06):** the supernodal factor stays the
  default at every size, with no threshold.
- **The solve** is 0.45–0.77× `Ldlt`'s speed below 500 unknowns, about even
  at 10⁴ for LSCM and 0.75–0.9× for `tuttesym`.

### `Auto`'s threshold with the supernodal factor

`bench_ldlt --supernodal --shuffle 1`: `SupernodalLdlt`'s analyze plus
factorize under nested dissection over the same under AMD, so below 1 nested
dissection wins. Shuffled numbering, as a real chart would number its
vertices; one thread unless stated, AVX2 kernel.

| Upper-triangle entries (LSCM n) | 7.6·10⁵ (10⁵) | 1.5·10⁶ (2·10⁵) | 3.0·10⁶ (4·10⁵) | 4.1·10⁶ (5.5·10⁵) | 5.2·10⁶ (7·10⁵) | 7.5·10⁶ (10⁶) |
|---|---|---|---|---|---|---|
| grid lscm | 1.99 | 1.36 | 1.33 | 1.00 | 0.89 | 0.84 |
| sphere lscm | 1.61 | 1.47 | 1.29 | 1.13 | 1.03 | 0.88 |
| grid lscm, 4 threads | | | 1.20 | | 0.88 | 0.82 |
| sphere lscm, 4 threads | | | 1.05 | | 0.96 | 0.77 |

- **`tuttesym` loses at every size measured** (2.2–3.5× at one thread, 1.5–2.0×
  at 4, up to 2.0·10⁶ entries): its factor is cheap, so the ordering's time
  dominates.
- **The crossover** is near 4–5·10⁶ entries at one thread and 3.5–4·10⁶ at 4.
  The supernodal factor is 4–8× faster than `Ldlt`'s, so the ordering's cost
  weighs more than it did in step 1, where `Ldlt` crossed near 2.5·10⁶.
- **So `SupernodalOptions::auto_nd_min_nnz` is 4·10⁶** (the owner's decision,
  2026-12-06); `LdltOptions` keeps 2.5·10⁶. At 2.5·10⁶ nested dissection cost
  1.3× at one thread at 3·10⁶ entries, and up to 1.2× at 4 threads.
- **Row-major numbering** (one thread) favours AMD more: at 7.5·10⁶ entries
  nested dissection wins on the grid (0.69) but loses on the sphere (1.36).
- **The ordering didn't change** in this step, so the quality bars of step 1
  ("Speed tuning") were not measured again.

## `Solver`'s default (step 7)

`Solver` factors through `SupernodalSolver` unless `SolveOptions::linear_solver`
names another `LinearSolver`.

- **`SolveOptions::supernodal`** (`SupernodalOptions`) replaces
  `SolveOptions::ldlt`. Changing any of its fields between solves rebuilds the
  built-in solver, so the next factorization analyzes again, as a changed
  `ldlt` did.
- **The simplicial factorization** is still available: pass an `LdltSolver` as
  `SolveOptions::linear_solver`. `Ldlt`, `LdltOptions` and `LdltSolver` are
  unchanged.
- **What else changes.** The default orders by `Auto` (nested dissection from
  `auto_nd_min_nnz` = 4·10⁶ upper-triangle entries, else AMD), and with
  `max_threads` 0 it may use the task pool's threads. Its bits don't depend on
  either the thread count or the kernel. Its statuses follow `Ldlt`'s
  per-column pivot rule, so damping retries for the same reasons; a different
  ordering can still change which column a near-singular matrix fails at.
- **Only the strategies that factor change bits:** `Direct`, `LocalGlobal` and
  `Newton` without a constraint set. `Lbfgs` and `GradientDescent` never factor.
  With a `ConstraintSet`, `Newton` steps through the set (`newton_sqp`), which
  owns its own solver, and `Direct` and `LocalGlobal` don't apply, so a
  constrained solve never uses the built-in solver.
- **The golden.** `test_solve_assembly`'s determinism digest was re-pinned for
  this change: its Newton and local/global runs factor through the new default.
  Its assembly and its comparisons against dense solves are unchanged, and the
  new digest is the same at 1, 2 and 8 threads.
