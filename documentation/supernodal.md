# Nested dissection and the supernodal LDLᵀ (`solve/`)

This is the work of `documentation/plans/2026-12-05-supernodal-ldlt.md`, done one
step at a time. This branch covers step 2: the supernodal symbolic analysis. Step 1
(`nd_order`, litestl PR #37) adds its own sections to this file; the numeric
factorization (steps 3–5) is still to come. `documentation/solve.md` covers `Ldlt`,
`amd_order` and the rest of `solve/`.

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

## Tests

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
