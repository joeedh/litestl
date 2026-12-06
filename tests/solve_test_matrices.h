#pragma once

/* Test and benchmark matrices for solve/: random SPD matrices, and UV-style
 * systems (LSCM, ARAP, Tutte, an SD-like Hessian) on two meshes: a grid (a
 * heightfield over a jittered square grid, two triangles per quad, one diagonal
 * direction) and a UV sphere cut along a meridian. litestl knows nothing of
 * UVs; these are just realistic sparse SPD systems.
 *
 * Everything here uses only + − × ÷, sqrt, exact scaling and detmath's trig
 * (make_sphere, which needs the `detmath` library), and draws its randomness
 * from SplitMix64, so the matrices are bit-identical on every platform. */

#include "../math/detmath.h"
#include "../solve/csr.h"
#include "../util/span.h"
#include "../util/vector.h"
#include "splitmix64.h"

#include <cmath>
#include <cstdint>
#include <initializer_list>

namespace litestl::test {

struct Csr {
  int32_t n = 0;
  util::Vector<int32_t> row_ptr, cols;
  util::Vector<double> vals;
  solve::Storage storage = solve::Storage::Full;

  solve::CsrView view() const
  {
    return {n, row_ptr.data(), cols.data(), vals.data(), storage};
  }

  /* Position of (r, c), or -1. */
  int32_t find(int32_t r, int32_t c) const
  {
    int32_t lo = row_ptr[r], hi = row_ptr[r + 1];
    while (lo < hi) {
      const int32_t mid = lo + (hi - lo) / 2;
      if (cols[mid] < c) {
        lo = mid + 1;
      }
      else {
        hi = mid;
      }
    }
    return lo < row_ptr[r + 1] && cols[lo] == c ? lo : -1;
  }
};

/* The upper triangle of a Full matrix, as Storage::Upper. */
inline Csr upper_of(const Csr &a)
{
  Csr u;
  u.n = a.n;
  u.storage = solve::Storage::Upper;
  u.row_ptr.resize(size_t(a.n) + 1);
  for (int32_t r = 0; r < a.n; r++) {
    for (int32_t p = a.row_ptr[r]; p < a.row_ptr[r + 1]; p++) {
      if (a.cols[p] >= r) {
        u.cols.append(a.cols[p]);
        u.vals.append(a.vals[p]);
      }
    }
    u.row_ptr[r + 1] = int32_t(u.cols.size());
  }
  return u;
}

struct Triplet {
  int32_t r, c;
  double v;
};

/* Sums duplicates in input order, so the values don't depend on the sort. */
inline Csr csr_from_triplets(int32_t n, const util::Vector<Triplet> &t)
{
  struct Key {
    int64_t key;
    int32_t idx;
  };
  util::Vector<Key> keys;
  keys.resize(t.size());
  for (int32_t i = 0; i < int32_t(t.size()); i++) {
    keys[i] = {int64_t(t[i].r) * n + t[i].c, i};
  }
  keys.sort([](const Key &a, const Key &b) {
    if (a.key != b.key) {
      return a.key < b.key ? -1 : 1;
    }
    return a.idx < b.idx ? -1 : (a.idx > b.idx ? 1 : 0);
  });
  Csr m;
  m.n = n;
  m.row_ptr.resize(size_t(n) + 1);
  for (int32_t i = 0; i < int32_t(keys.size()); i++) {
    const Triplet &e = t[keys[i].idx];
    if (i > 0 && keys[i].key == keys[i - 1].key) {
      m.vals.last() += e.v;
      continue;
    }
    m.cols.append(e.c);
    m.vals.append(e.v);
    m.row_ptr[e.r + 1]++;
  }
  for (int32_t r = 0; r < n; r++) {
    m.row_ptr[r + 1] += m.row_ptr[r];
  }
  return m;
}

/* Strictly diagonally dominant: about `deg` random off-diagonal entries per row
 * in [-1, 1], and a diagonal of the row's absolute sum plus [0.5, 1.5). */
inline Csr random_spd_dominant(int32_t n, int32_t deg, uint64_t seed)
{
  SplitMix64 rng(seed);
  util::Vector<Triplet> t;
  for (int32_t i = 0; i < n; i++) {
    t.append({i, i, 0.0});
    for (int32_t k = 0; k < deg / 2 && n > 1; k++) {
      int32_t j = int32_t(rng.below(uint64_t(n)));
      if (j == i) {
        j = (i + 1) % n;
      }
      const double v = 2.0 * rng.unit() - 1.0;
      t.append({i, j, v});
      t.append({j, i, v});
    }
  }
  Csr m = csr_from_triplets(n, t);
  for (int32_t i = 0; i < n; i++) {
    double s = 0.0;
    for (int32_t p = m.row_ptr[i]; p < m.row_ptr[i + 1]; p++) {
      if (m.cols[p] != i) {
        s += std::fabs(m.vals[p]);
      }
    }
    m.vals[m.find(i, i)] = s + 0.5 + rng.unit();
  }
  return m;
}

/* GᵀG + delta·I for a random sparse G with 3 entries per row and 1.5 n rows:
 * SPD, but far from diagonally dominant and much worse conditioned. */
inline Csr random_spd_gram(int32_t n, double delta, uint64_t seed)
{
  SplitMix64 rng(seed);
  util::Vector<Triplet> t;
  for (int32_t i = 0; i < n; i++) {
    t.append({i, i, delta});
  }
  const int32_t rows = n + n / 2;
  for (int32_t r = 0; r < rows; r++) {
    int32_t c[3];
    double v[3];
    for (int k = 0; k < 3; k++) {
      c[k] = int32_t(rng.below(uint64_t(n)));
      v[k] = 2.0 * rng.unit() - 1.0;
    }
    for (int a = 0; a < 3; a++) {
      for (int b = 0; b < 3; b++) {
        t.append({c[a], c[b], v[a] * v[b]});
      }
    }
  }
  return csr_from_triplets(n, t);
}

/* A triangle mesh. nx and ny are the grid's quad counts (0 for other meshes);
 * pin_a and pin_b are two boundary vertices far apart, which the systems below
 * hold fixed. */
struct Mesh {
  int32_t nx = 0, ny = 0;
  util::Vector<double> pos; /* xyz per vertex */
  util::Vector<int32_t> tris;
  int32_t pin_a = 0, pin_b = 0;

  int32_t verts() const
  {
    return int32_t(pos.size() / 3);
  }
  int32_t ntris() const
  {
    return int32_t(tris.size() / 3);
  }
};

/* g with its vertices renumbered by a seeded random permutation: the same mesh
 * in another order, as a chart from a real mesh would number it. Triangles
 * keep their order, so every system's values are the same up to the
 * relabelling (u and v stay interleaved per vertex). */
inline Mesh relabel_vertices(const Mesh &g, uint64_t seed)
{
  const int32_t nv = g.verts();
  util::Vector<int32_t> to;
  to.resize(size_t(nv));
  for (int32_t v = 0; v < nv; v++) {
    to[v] = v;
  }
  SplitMix64 rng(seed);
  for (int32_t i = nv - 1; i > 0; i--) {
    const int32_t j = int32_t(rng.below(uint64_t(i) + 1));
    const int32_t t = to[i];
    to[i] = to[j];
    to[j] = t;
  }
  Mesh r;
  r.nx = g.nx;
  r.ny = g.ny;
  r.pos.resize(g.pos.size());
  for (int32_t v = 0; v < nv; v++) {
    for (int c = 0; c < 3; c++) {
      r.pos[3 * to[v] + c] = g.pos[3 * v + c];
    }
  }
  r.tris.resize(g.tris.size());
  for (size_t i = 0; i < g.tris.size(); i++) {
    r.tris[i] = to[g.tris[i]];
  }
  r.pin_a = to[g.pin_a];
  r.pin_b = to[g.pin_b];
  return r;
}

/* A (nx × ny)-quad grid of spacing 1, each vertex moved by up to `jitter` in x
 * and y and lifted by up to `height` in z. */
inline Mesh make_grid(int32_t nx, int32_t ny, double jitter, double height, uint64_t seed)
{
  SplitMix64 rng(seed);
  Mesh g;
  g.nx = nx;
  g.ny = ny;
  g.pin_b = nx;
  for (int32_t j = 0; j <= ny; j++) {
    for (int32_t i = 0; i <= nx; i++) {
      const double dx = (2.0 * rng.unit() - 1.0) * jitter;
      const double dy = (2.0 * rng.unit() - 1.0) * jitter;
      const double dz = (2.0 * rng.unit() - 1.0) * height;
      g.pos.append(double(i) + dx);
      g.pos.append(double(j) + dy);
      g.pos.append(dz);
    }
  }
  for (int32_t j = 0; j < ny; j++) {
    for (int32_t i = 0; i < nx; i++) {
      const int32_t v00 = j * (nx + 1) + i, v10 = v00 + 1;
      const int32_t v01 = v00 + nx + 1, v11 = v01 + 1;
      for (int32_t v : {v00, v10, v11, v00, v11, v01}) {
        g.tris.append(v);
      }
    }
  }
  return g;
}

/* A UV sphere of radius r with `bands` bands (bands >= 2) and 2·bands
 * segments, cut along the meridian at segment 0 so the chart is a disk: one
 * vertex at each pole, bands − 1 rings of 2·bands + 1 vertices (the last
 * duplicating the first, the meridian's right copy), triangle fans at the
 * poles, and quads between rings split along one diagonal. The poles are the
 * pins; both sit at x = y = 0, so lscm_system's b is zero (pass your own).
 * Trig from detmath, so the positions are the same on every platform. */
inline Mesh make_sphere(int32_t bands, double r)
{
  const int32_t b = bands, seg = 2 * bands, ring = seg + 1;
  util::Vector<double> c, sn;
  for (int32_t k = 0; k <= seg; k++) {
    const double a = 0x1.921fb54442d18p+1 * double(k) / double(b); /* π · k / b */
    c.append(math::detmath::cos(a));
    sn.append(math::detmath::sin(a));
  }
  Mesh g;
  auto vert = [&](double x, double y, double z) {
    g.pos.append(x);
    g.pos.append(y);
    g.pos.append(z);
  };
  vert(0.0, 0.0, r);
  for (int32_t i = 1; i < b; i++) {
    for (int32_t s = 0; s < ring; s++) {
      const int32_t k = s % seg;
      vert(r * sn[i] * c[k], r * sn[i] * sn[k], r * c[i]);
    }
  }
  vert(0.0, 0.0, -r);
  const int32_t south = 1 + (b - 1) * ring;
  auto at = [&](int32_t i, int32_t s) { return 1 + (i - 1) * ring + s; };
  auto tri = [&](int32_t x, int32_t y, int32_t z) {
    g.tris.append(x);
    g.tris.append(y);
    g.tris.append(z);
  };
  for (int32_t s = 0; s < seg; s++) {
    tri(0, at(1, s), at(1, s + 1));
  }
  for (int32_t i = 1; i + 1 < b; i++) {
    for (int32_t s = 0; s < seg; s++) {
      const int32_t v00 = at(i, s), v10 = at(i, s + 1), v01 = at(i + 1, s),
                    v11 = at(i + 1, s + 1);
      tri(v00, v10, v11);
      tri(v00, v11, v01);
    }
  }
  for (int32_t s = 0; s < seg; s++) {
    tri(at(b - 1, s + 1), at(b - 1, s), south);
  }
  g.pin_a = 0;
  g.pin_b = south;
  return g;
}

/* The pattern of a system with `block` unknowns per free vertex: rows of
 * vertex i couple to every unknown of each free neighbour of i (and i). */
inline Csr mesh_pattern(const Mesh &g,
                        const util::Vector<int32_t> &free_index,
                        int32_t nfree,
                        int32_t block)
{
  const int64_t nv = g.verts();
  util::Vector<int64_t> pairs;
  for (int64_t v = 0; v < nv; v++) {
    pairs.append(v * nv + v);
  }
  for (int32_t t = 0; t < g.ntris(); t++) {
    for (int a = 0; a < 3; a++) {
      for (int b = 0; b < 3; b++) {
        if (a != b) {
          pairs.append(int64_t(g.tris[3 * t + a]) * nv + g.tris[3 * t + b]);
        }
      }
    }
  }
  pairs.sort();
  Csr m;
  m.n = nfree * block;
  m.row_ptr.resize(size_t(m.n) + 1);
  int64_t prev = -1;
  util::Vector<int32_t> nbrs;
  auto flush_vertex = [&](int64_t v) {
    if (v < 0 || free_index[v] < 0) {
      return;
    }
    for (int32_t a = 0; a < block; a++) {
      const int32_t row = free_index[v] * block + a;
      for (int32_t j : nbrs) {
        for (int32_t b = 0; b < block; b++) {
          m.cols.append(j * block + b);
        }
      }
      m.row_ptr[row + 1] = int32_t(m.cols.size());
    }
  };
  int64_t cur = -1;
  for (int64_t key : pairs) {
    if (key == prev) {
      continue;
    }
    prev = key;
    const int64_t v = key / nv, w = key % nv;
    if (v != cur) {
      flush_vertex(cur);
      nbrs.clear();
      cur = v;
    }
    if (free_index[w] >= 0) {
      nbrs.append(free_index[w]);
    }
  }
  flush_vertex(cur);
  m.vals.resize(m.cols.size());
  return m;
}

struct Pinned {
  util::Vector<int32_t> free_index; /* -1 for a pinned vertex */
  int32_t nfree = 0;
};

inline Pinned pin_vertices(const Mesh &g, util::span<const int32_t> pins)
{
  Pinned p;
  p.free_index.resize(size_t(g.verts()));
  for (int32_t v = 0; v < g.verts(); v++) {
    p.free_index[v] = 0;
  }
  for (int32_t v : pins) {
    p.free_index[v] = -1;
  }
  for (int32_t v = 0; v < g.verts(); v++) {
    if (p.free_index[v] == 0) {
      p.free_index[v] = p.nfree++;
    }
  }
  return p;
}

inline Pinned pin_vertices(const Mesh &g, std::initializer_list<int32_t> pins)
{
  return pin_vertices(g, util::span<const int32_t>(pins.begin(), pins.size()));
}

struct System {
  Csr a;
  util::Vector<double> b;
};

/* The least-squares conformal map's normal equations over the free vertices,
 * pinned ones held at their x, y. Triangle t's energy is scaled by
 * 2^tri_exp(t) when tri_exp is given. */
template <typename TriExp>
System lscm_assemble(const Mesh &g, const Pinned &pins, TriExp tri_exp)
{
  System s;
  s.a = mesh_pattern(g, pins.free_index, pins.nfree, 2);
  s.b.resize(size_t(s.a.n));
  for (int32_t t = 0; t < g.ntris(); t++) {
    const int32_t *tv = &g.tris[3 * t];
    double p[3][3];
    for (int a = 0; a < 3; a++) {
      for (int c = 0; c < 3; c++) {
        p[a][c] = g.pos[3 * tv[a] + c];
      }
    }
    /* The triangle in its own plane: q0 = 0, q1 on the x axis. */
    const double e1[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]};
    const double e2[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
    const double l1 = std::sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
    const double nrm[3] = {e1[1] * e2[2] - e1[2] * e2[1],
                           e1[2] * e2[0] - e1[0] * e2[2],
                           e1[0] * e2[1] - e1[1] * e2[0]};
    const double two_area = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
    const double x2 = (e2[0] * e1[0] + e2[1] * e1[1] + e2[2] * e1[2]) / l1;
    const double y2 = two_area / l1;
    const double q[3][2] = {{0.0, 0.0}, {l1, 0.0}, {x2, y2}};
    /* ∇φ_j = perp(q_{j+2} − q_{j+1}) / 2A, perp(x, y) = (−y, x). */
    double gx[3], gy[3];
    for (int j = 0; j < 3; j++) {
      const int j1 = (j + 1) % 3, j2 = (j + 2) % 3;
      gx[j] = -(q[j2][1] - q[j1][1]) / two_area;
      gy[j] = (q[j2][0] - q[j1][0]) / two_area;
    }
    /* Cauchy–Riemann residuals over the local unknowns (u0 u1 u2 v0 v1 v2):
     * u_x − v_y and u_y + v_x. Energy: area × |r|². */
    const double r1[6] = {gx[0], gx[1], gx[2], -gy[0], -gy[1], -gy[2]};
    const double r2[6] = {gy[0], gy[1], gy[2], gx[0], gx[1], gx[2]};
    const double area = std::ldexp(0.5 * two_area, tri_exp(t));
    int32_t dof[6];
    double pinval[6];
    for (int a = 0; a < 3; a++) {
      const int32_t fi = pins.free_index[tv[a]];
      dof[a] = fi >= 0 ? 2 * fi : -1;
      dof[a + 3] = fi >= 0 ? 2 * fi + 1 : -1;
      pinval[a] = g.pos[3 * tv[a] + 0];
      pinval[a + 3] = g.pos[3 * tv[a] + 1];
    }
    for (int a = 0; a < 6; a++) {
      if (dof[a] < 0) {
        continue;
      }
      for (int b = 0; b < 6; b++) {
        const double k = area * (r1[a] * r1[b] + r2[a] * r2[b]);
        if (dof[b] >= 0) {
          s.a.vals[s.a.find(dof[a], dof[b])] += k;
        }
        else {
          s.b[dof[a]] -= k * pinval[b];
        }
      }
    }
  }
  return s;
}

/* LSCM, unknowns (u, v) interleaved per free vertex, with the mesh's two pins
 * held at their x, y positions, so on a flat grid (height 0) the solution is
 * the vertices' own x, y. */
inline System lscm_system(const Mesh &g)
{
  return lscm_assemble(g, pin_vertices(g, {g.pin_a, g.pin_b}), [](int32_t) { return 0; });
}

/* The cotangent Laplacian over the free vertices, `block` unknowns per vertex
 * with each component's own copy (couplings between components stored as
 * explicit zeros). b is left zero. */
inline System cotan_system(const Mesh &g, const Pinned &pins, int32_t block)
{
  System s;
  s.a = mesh_pattern(g, pins.free_index, pins.nfree, block);
  s.b.resize(size_t(s.a.n));
  for (int32_t t = 0; t < g.ntris(); t++) {
    const int32_t *tv = &g.tris[3 * t];
    for (int c = 0; c < 3; c++) {
      const int32_t va = tv[(c + 1) % 3], vb = tv[(c + 2) % 3], vc = tv[c];
      double ea[3], eb[3];
      for (int k = 0; k < 3; k++) {
        ea[k] = g.pos[3 * va + k] - g.pos[3 * vc + k];
        eb[k] = g.pos[3 * vb + k] - g.pos[3 * vc + k];
      }
      const double dot = ea[0] * eb[0] + ea[1] * eb[1] + ea[2] * eb[2];
      const double cx = ea[1] * eb[2] - ea[2] * eb[1];
      const double cy = ea[2] * eb[0] - ea[0] * eb[2];
      const double cz = ea[0] * eb[1] - ea[1] * eb[0];
      const double w = 0.5 * dot / std::sqrt(cx * cx + cy * cy + cz * cz);
      for (int32_t k = 0; k < block; k++) {
        const int32_t fa = pins.free_index[va], fb = pins.free_index[vb];
        const int32_t ra = fa * block + k, rb = fb * block + k;
        if (fa >= 0) {
          s.a.vals[s.a.find(ra, ra)] += w;
        }
        if (fb >= 0) {
          s.a.vals[s.a.find(rb, rb)] += w;
        }
        if (fa >= 0 && fb >= 0) {
          s.a.vals[s.a.find(ra, rb)] -= w;
          s.a.vals[s.a.find(rb, ra)] -= w;
        }
      }
    }
  }
  return s;
}

/* The cotangent Laplacian (ARAP's global matrix) with the mesh's two pins, one
 * unknown per free vertex. b is left zero for the caller to fill. Unpinned,
 * the matrix is singular (constants are in its null space). */
inline System laplacian_system(const Mesh &g, bool pinned = true)
{
  return cotan_system(
      g, pinned ? pin_vertices(g, {g.pin_a, g.pin_b}) : pin_vertices(g, {}), 1);
}

/* ARAP's global matrix for (u, v) together: the cotangent Laplacian ⊗ I₂ on
 * LSCM's pattern, so every u–v coupling is stored as an explicit zero, with
 * pin_a fixed. */
inline System arap_system(const Mesh &g)
{
  return cotan_system(g, pin_vertices(g, {g.pin_a}), 2);
}

/* The vertices on boundary edges (edges of one triangle), ascending. */
inline util::Vector<int32_t> boundary_vertices(const Mesh &g)
{
  const int64_t nv = g.verts();
  util::Vector<int64_t> edges;
  for (int32_t t = 0; t < g.ntris(); t++) {
    for (int c = 0; c < 3; c++) {
      const int64_t a = g.tris[3 * t + c], b = g.tris[3 * t + (c + 1) % 3];
      edges.append(a < b ? a * nv + b : b * nv + a);
    }
  }
  edges.sort();
  util::Vector<uint8_t> on;
  on.resize(size_t(nv));
  for (int64_t v = 0; v < nv; v++) {
    on[v] = 0;
  }
  for (size_t i = 0; i < edges.size();) {
    size_t j = i;
    while (j < edges.size() && edges[j] == edges[i]) {
      j++;
    }
    if (j - i == 1) {
      on[edges[i] / nv] = 1;
      on[edges[i] % nv] = 1;
    }
    i = j;
  }
  util::Vector<int32_t> out;
  for (int64_t v = 0; v < nv; v++) {
    if (on[v]) {
      out.append(int32_t(v));
    }
  }
  return out;
}

/* Tutte's symmetric system: the scalar cotangent Laplacian on the interior
 * vertices, the boundary removed. */
inline System tuttesym_system(const Mesh &g)
{
  const util::Vector<int32_t> bnd = boundary_vertices(g);
  return cotan_system(g, pin_vertices(g, {bnd.data(), bnd.size()}), 1);
}

/* Removes the unknowns in `drop` (ascending) from the symmetric matrix and
 * the right-hand side. */
inline System drop_unknowns(const System &in, util::span<const int32_t> drop)
{
  const Csr &a = in.a;
  util::Vector<int32_t> idx;
  idx.resize(size_t(a.n));
  int32_t n = 0;
  for (int32_t i = 0, d = 0; i < a.n; i++) {
    const bool gone = d < int32_t(drop.size()) && drop[d] == i;
    d += gone ? 1 : 0;
    idx[i] = gone ? -1 : n++;
  }
  System s;
  s.a.n = n;
  s.a.storage = a.storage;
  s.a.row_ptr.append(0);
  for (int32_t i = 0; i < a.n; i++) {
    if (idx[i] < 0) {
      continue;
    }
    s.b.append(in.b[i]);
    for (int32_t p = a.row_ptr[i]; p < a.row_ptr[i + 1]; p++) {
      if (idx[a.cols[p]] >= 0) {
        s.a.cols.append(idx[a.cols[p]]);
        s.a.vals.append(a.vals[p]);
      }
    }
    s.a.row_ptr.append(int32_t(s.a.cols.size()));
  }
  return s;
}

/* A stand-in for a Newton Hessian (UberTopo's SD energy): LSCM's pattern with a
 * 3-unknown gauge removed (pin_a's u and v, and pin_b's u), and triangle
 * energies scaled by 2^0 .. 2^37 in bands across the triangles, so the
 * diagonal spans about 11 orders of magnitude. Each a_ii is raised by
 * 2⁻²⁰ a_ii to remove the rest of the similarity null space. */
inline System sdhess_system(const Mesh &g)
{
  const int32_t nt = g.ntris();
  System full = lscm_assemble(g, pin_vertices(g, {g.pin_a}), [nt](int32_t t) {
    return int32_t((int64_t(38) * t) / (nt > 0 ? nt : 1));
  });
  for (int32_t i = 0; i < full.a.n; i++) {
    const int32_t p = full.a.find(i, i);
    full.a.vals[p] += std::ldexp(full.a.vals[p], -20);
  }
  int32_t fb = 0;
  for (int32_t v = 0; v < g.pin_b; v++) {
    fb += v == g.pin_a ? 0 : 1;
  }
  const int32_t drop[1] = {2 * fb};
  return drop_unknowns(full, {drop, 1});
}

/* The quad count per side giving about `tris` triangles. */
inline int32_t grid_side_for(int64_t tris)
{
  int32_t s = int32_t(std::sqrt(double(tris) / 2.0));
  return s < 1 ? 1 : s;
}

} // namespace litestl::test
