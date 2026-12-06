# Nested dissection and the supernodal LDLᵀ (`solve/`)

This is the work of `documentation/plans/2026-12-05-supernodal-ldlt.md`, done one
step at a time. So far it covers step 1: `nd_order`, a deterministic
nested-dissection ordering, and the orderings `NestedDissection` and `Auto` for
`Ldlt`. The supernodal factorization (steps 2–5) is still to come.
`documentation/solve.md` covers `Ldlt`, `amd_order` and the rest of `solve/`.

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
- No `Map` or `Set` is iterated. Everything runs serially.
- `test_solve_nd`'s digest is the same under gcc 13 (Debug and Release) and
  clang 18 (Debug).

### `NdOptions`

The defaults define the ordering, and `test_solve_nd`'s golden covers them.

| Option | Default | |
|---|---|---|
| `leaf_size` | 128 | parts of at most this many compressed vertices are ordered by AMD |
| `min_balance` | 0.4 | each half's minimum share of the part's weight (a soft bound) |
| `refine_passes` | 8 | FM passes per level, at most |
| `coarsen_to` | 96 | the coarsest graph's size |
| `initial_tries` | 16 | roots for initial separators |
| `trials` | 3 | independent coarsenings below the trial level |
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

## Measurements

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

Owner decision 6 sets the bars:
- the sphere at 10⁶: each matrix ≤ 1.10;
- the sphere at 10⁵: a geometric mean ≤ 1.10;
- the grid: each matrix ≤ 1.05.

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
