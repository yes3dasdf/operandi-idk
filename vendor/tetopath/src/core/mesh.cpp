#include "tetopath/mesh.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>

namespace tetopath {

BvhAudit audit_bvh(const Mesh& m) {
  BvhAudit a;
  a.nodes = int(m.nodes.size());
  if (m.tris.empty()) {
    // An empty mesh must not claim a tree; a stray node is a build bug.
    if (!m.nodes.empty()) a.bad_child = int(m.nodes.size());
    return a;
  }
  if (m.nodes.empty()) {
    a.bad_child = 1;
    return a;
  }

  std::vector<int> refs(m.tris.size(), 0);
  std::vector<unsigned char> seen(m.nodes.size(), 0);
  // Float node bounds are wider than the double triangle positions; a small
  // absolute slack absorbs the cast without hiding a misplaced triangle.
  const double eps = 1e-4;

  struct Entry {
    int node;
    int depth;
  };
  std::vector<Entry> stack;
  stack.push_back({0, 0});
  while (!stack.empty()) {
    const Entry e = stack.back();
    stack.pop_back();
    if (e.node < 0 || e.node >= a.nodes) {
      ++a.bad_child;
      continue;
    }
    if (seen[size_t(e.node)]) {
      ++a.bad_child;  // shared/cyclic child: not a tree
      continue;
    }
    seen[size_t(e.node)] = 1;
    if (e.depth > a.max_depth) a.max_depth = e.depth;

    const BvhNode& nd = m.nodes[size_t(e.node)];
    bool finite = true;
    for (int d = 0; d < 3; ++d) {
      if (!std::isfinite(nd.lo[d]) || !std::isfinite(nd.hi[d]) ||
          nd.lo[d] > nd.hi[d])
        finite = false;
    }
    if (!finite) ++a.bad_bounds;

    if (nd.tri_count > 0) {
      ++a.leaves;
      a.leaf_triangles += nd.tri_count;
      if (nd.tri_count > a.max_leaf) a.max_leaf = nd.tri_count;
      if (nd.tri_start < 0 ||
          size_t(nd.tri_start) + size_t(nd.tri_count) > m.tri_order.size()) {
        ++a.bad_range;
        continue;
      }
      for (int i = 0; i < nd.tri_count; ++i) {
        const int idx = m.tri_order[size_t(nd.tri_start) + size_t(i)];
        if (idx < 0 || size_t(idx) >= m.tris.size()) {
          ++a.escaped;
          continue;
        }
        ++refs[size_t(idx)];
        const Tri& t = m.tris[size_t(idx)];
        const Vec3 corners[3] = {t.v0, t.v1, t.v2};
        for (const Vec3& v : corners) {
          if (v.x < nd.lo[0] - eps || v.x > nd.hi[0] + eps ||
              v.y < nd.lo[1] - eps || v.y > nd.hi[1] + eps ||
              v.z < nd.lo[2] - eps || v.z > nd.hi[2] + eps) {
            ++a.bad_bounds;
            break;
          }
        }
      }
    } else {
      if (nd.left < 0 || nd.left + 1 >= a.nodes) {
        ++a.bad_child;
        continue;
      }
      const BvhNode& l = m.nodes[size_t(nd.left)];
      const BvhNode& r = m.nodes[size_t(nd.left) + 1];
      for (int d = 0; d < 3; ++d) {
        if (l.lo[d] < nd.lo[d] - eps || l.hi[d] > nd.hi[d] + eps ||
            r.lo[d] < nd.lo[d] - eps || r.hi[d] > nd.hi[d] + eps) {
          ++a.bad_bounds;
          break;
        }
      }
      stack.push_back({nd.left, e.depth + 1});
      stack.push_back({nd.left + 1, e.depth + 1});
    }
  }

  if (m.tri_order.size() != m.tris.size()) ++a.bad_range;
  for (size_t i = 0; i < refs.size(); ++i) {
    if (refs[i] == 0)
      ++a.missing;
    else if (refs[i] > 1)
      ++a.duplicate;
  }
  return a;
}

bool ray_tri(const Ray& r, const Vec3& v0, const Vec3& v1, const Vec3& v2,
             double* t_out, Vec3* n_out, double* u_out, double* v_out) {
  Vec3 e1 = v1 - v0, e2 = v2 - v0;
  Vec3 pv = cross(r.d, e2);
  double det = e1.dot(pv);
  if (std::fabs(det) < 1e-12) return false;
  double inv = 1.0 / det;
  Vec3 tv = r.o - v0;
  double u = tv.dot(pv) * inv;
  if (u < 0 || u > 1) return false;
  Vec3 qv = cross(tv, e1);
  double v = r.d.dot(qv) * inv;
  if (v < 0 || u + v > 1) return false;
  double t = e2.dot(qv) * inv;
  if (t <= 1e-6) return false;
  *t_out = t;
  if (n_out) *n_out = (cross(e1, e2)).normalize();
  if (u_out) *u_out = u;
  if (v_out) *v_out = v;
  return true;
}

Mesh transform_mesh(const Mesh& mesh, const Mat3x4& xform) {
  Mesh out;
  const bool mirrored = xform.determinant3() < 0.0;
  const Mat3x4 inverse = xform.inverse();
  const bool have_normals = mesh.corner_normals.size() == mesh.tris.size() * 3;
  out.tris.reserve(mesh.tris.size());
  out.tri_smooth_group = mesh.tri_smooth_group;
  out.tri_material = mesh.tri_material;
  out.material_names = mesh.material_names;
  if (have_normals) out.corner_normals.resize(mesh.corner_normals.size());
  for (size_t i = 0; i < mesh.tris.size(); ++i) {
    const Tri& src = mesh.tris[i];
    Tri tr;
    tr.v0 = xform.point(src.v0);
    tr.v1 = xform.point(src.v1);
    tr.v2 = xform.point(src.v2);
    Vec3 n = cross(tr.v1 - tr.v0, tr.v2 - tr.v0);
    const double len = n.len();
    n = len > 0 ? n * (1.0 / len) : Vec3{0, 1, 0};
    tr.n = mirrored ? n * -1.0 : n;
    tr.uv0 = src.uv0;
    tr.uv1 = src.uv1;
    tr.uv2 = src.uv2;
    tr.mat = src.mat;
    out.tris.push_back(tr);
    if (!have_normals) continue;
    for (int c = 0; c < 3; ++c) {
      const Vec3& sn = mesh.corner_normals[i * 3 + size_t(c)];
      if (sn.len() <= 1e-12) continue;
      // Normal matrix = inverse-transpose of the affine 3×3, with the sign
      // matched to the flipped winding of a mirroring transform.
      Vec3 transformed{
          inverse.m[0] * sn.x + inverse.m[4] * sn.y + inverse.m[8] * sn.z,
          inverse.m[1] * sn.x + inverse.m[5] * sn.y + inverse.m[9] * sn.z,
          inverse.m[2] * sn.x + inverse.m[6] * sn.y + inverse.m[10] * sn.z};
      if (mirrored) transformed = transformed * -1.0;
      out.corner_normals[i * 3 + size_t(c)] = transformed.normalize();
    }
  }
  out.build_bvh();
  return out;
}

void Mesh::build_bvh() {
  const size_t n = tris.size();
  nodes.clear();
  tri_order.resize(n);
  for (size_t i = 0; i < n; ++i) tri_order[i] = int(i);
  if (n == 0) return;

  struct Cen {
    Vec3 lo, hi;
  };
  std::vector<Cen> cen(n);
  for (size_t i = 0; i < n; ++i) {
    Vec3 lo = tris[i].v0, hi = tris[i].v0;
    for (Vec3* v : {&tris[i].v1, &tris[i].v2}) {
      lo.x = std::min(lo.x, v->x); lo.y = std::min(lo.y, v->y); lo.z = std::min(lo.z, v->z);
      hi.x = std::max(hi.x, v->x); hi.y = std::max(hi.y, v->y); hi.z = std::max(hi.z, v->z);
    }
    cen[i] = {lo, hi};
  }

  // Recursive build with an explicit stack: (node_idx, begin, end, depth)
  struct B { int node, begin, end; };
  B stack[128];
  int sp = 0;
  stack[sp++] = {0, 0, int(n)};
  nodes.resize(1);
  while (sp > 0) {
    B b = stack[--sp];
    Vec3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
    for (int i = b.begin; i < b.end; ++i) {
      lo.x = std::min(lo.x, cen[tri_order[i]].lo.x); lo.y = std::min(lo.y, cen[tri_order[i]].lo.y); lo.z = std::min(lo.z, cen[tri_order[i]].lo.z);
      hi.x = std::max(hi.x, cen[tri_order[i]].hi.x); hi.y = std::max(hi.y, cen[tri_order[i]].hi.y); hi.z = std::max(hi.z, cen[tri_order[i]].hi.z);
    }
    for (int d = 0; d < 3; ++d) {
      nodes[b.node].lo[d] = float(d == 0 ? lo.x : d == 1 ? lo.y : lo.z);
      nodes[b.node].hi[d] = float(d == 0 ? hi.x : d == 1 ? hi.y : hi.z);
    }
    int count = b.end - b.begin;
    if (count <= 8) {
      nodes[b.node].tri_start = b.begin;
      nodes[b.node].tri_count = count;
      nodes[b.node].left = -1;
      continue;
    }
    // centroid median split on the widest axis
    double cl[3] = {0, 0, 0};
    for (int i = b.begin; i < b.end; ++i) {
      Vec3 c = (cen[tri_order[i]].lo + cen[tri_order[i]].hi) * 0.5;
      cl[0] += c.x; cl[1] += c.y; cl[2] += c.z;
    }
    for (int d = 0; d < 3; ++d) cl[d] /= count;
    // axis = widest of bounds
    int axis = 0;
    double w = hi.x - lo.x;
    if (hi.y - lo.y > w) { w = hi.y - lo.y; axis = 1; }
    if (hi.z - lo.z > w) { axis = 2; }
    auto key = [&](int ti) {
      Vec3 c = (cen[ti].lo + cen[ti].hi) * 0.5;
      return axis == 0 ? c.x : axis == 1 ? c.y : c.z;
    };
    std::sort(tri_order.begin() + b.begin, tri_order.begin() + b.end,
              [&](int a, int b2) { return key(a) < key(b2); });
    int mid = b.begin + count / 2;
    // Children are allocated contiguously at the end of the array. The old
    // order (resize, then take nodes.size() as the left child) made the left
    // and right subtrees collide whenever the second subtree was built first,
    // producing a DAG with orphan/shared nodes. The BVH audit (OV0) catches it;
    // this build is the fix.
    const int left = int(nodes.size());
    nodes.resize(nodes.size() + 2);
    nodes[b.node].left = left;
    stack[sp++] = {left, b.begin, mid};
    stack[sp++] = {left + 1, mid, b.end};
  }
  build_smooth_normals();
}

// Per-corner smooth shading normals (docs/architecture/10 §2). Vertices are
// welded by exact position and split by smooth group; each corner accumulates
// the face normals of incident triangles weighted by that triangle's angle at
// the corner. Explicit `vn` normals win; `s off` negative groups stay hard;
// `break_angle_degrees` (0 = flat, 180 = fully smooth) limits which adjacent
// faces contribute. Degenerate accumulations keep the face normal.
void Mesh::build_smooth_normals(double break_angle_degrees) {
  if (tris.empty()) return;
  const size_t tri_count = tris.size();
  const bool have_groups = tri_smooth_group.size() == tri_count;
  const bool have_explicit = corner_normals.size() == tri_count * 3;
  auto group_of = [&](size_t t) {
    return have_groups ? tri_smooth_group[t] : 0;
  };

  // Weld: exact position -> unique vertex index.
  std::vector<int> welded(tri_count * 3, -1);
  std::map<std::tuple<double, double, double>, int> weld;
  int weld_count = 0;
  {
    auto weld_idx = [&](const Vec3& p) {
      auto key = std::make_tuple(p.x, p.y, p.z);
      auto it = weld.find(key);
      if (it != weld.end()) return it->second;
      const int idx = weld_count++;
      weld.emplace(key, idx);
      return idx;
    };
    for (size_t t = 0; t < tri_count; ++t) {
      const Vec3* p[3] = {&tris[t].v0, &tris[t].v1, &tris[t].v2};
      for (int c = 0; c < 3; ++c)
        welded[t * 3 + size_t(c)] = weld_idx(*p[c]);
    }
  }

  // Corner angle weights and the incident-corner lists per welded vertex.
  std::vector<double> weight(tri_count * 3, 0.0);
  std::vector<std::vector<int>> incident;
  incident.resize(size_t(weld_count));
  for (size_t t = 0; t < tri_count; ++t) {
    const Tri& tr = tris[t];
    const Vec3* p[3] = {&tr.v0, &tr.v1, &tr.v2};
    for (int c = 0; c < 3; ++c) {
      const int corner = int(t * 3 + size_t(c));
      incident[size_t(welded[size_t(corner)])].push_back(corner);
      const Vec3& a = *p[c];
      const Vec3& b = *p[(c + 1) % 3];
      const Vec3& d = *p[(c + 2) % 3];
      const Vec3 e1 = (b - a).normalize();
      const Vec3 e2 = (d - a).normalize();
      const double cosv = std::max(-1.0, std::min(1.0, e1.dot(e2)));
      const double angle = std::acos(cosv);
      if (angle > 1e-12) weight[size_t(corner)] = angle;
    }
  }

  const double clamped = std::max(0.0, std::min(180.0, break_angle_degrees));
  const double cos_limit = std::cos(clamped * 3.14159265358979323846 / 180.0);
  for (size_t t = 0; t < tri_count; ++t) {
    Tri& tr = tris[t];
    Vec3* sn[3] = {&tr.sn0, &tr.sn1, &tr.sn2};
    const int group = group_of(t);
    for (int c = 0; c < 3; ++c) {
      const size_t corner = t * 3 + size_t(c);
      if (have_explicit && corner_normals[corner].len() > 1e-12) {
        *sn[c] = corner_normals[corner].normalize();
        continue;
      }
      if (group < 0) {
        *sn[c] = tr.n;
        continue;
      }
      Vec3 sum{0, 0, 0};
      double weight_sum = 0.0;
      for (const int other : incident[size_t(welded[corner])]) {
        const size_t other_tri = size_t(other) / 3;
        if (group_of(other_tri) != group) continue;
        const Vec3& n = tris[other_tri].n;
        if (n.dot(tr.n) + 1e-12 < cos_limit) continue;
        const double w = weight[size_t(other)];
        if (w <= 0.0) continue;
        sum = sum + n * w;
        weight_sum += w;
      }
      const Vec3 averaged =
          weight_sum > 1e-12 ? sum * (1.0 / weight_sum) : tr.n;
      *sn[c] = averaged.len() > 1e-12 ? averaged.normalize() : tr.n;
    }
  }

  // Round-edge adjacency (docs/architecture/12 §3). A shared edge is a crease
  // when the two face normals differ by more than 60 degrees; the stored
  // normal is their bisector. Smooth subdivided surfaces therefore keep their
  // interpolated normals untouched, while a sharp cage gets a rounding target.
  struct EdgeRef {
    int tri;
    int corner;
  };
  std::map<std::pair<int, int>, std::vector<EdgeRef>> shared;
  for (size_t t = 0; t < tri_count; ++t) {
    for (int c = 0; c < 3; ++c) {
      const size_t ca = t * 3 + size_t((c + 1) % 3);
      const size_t cb = t * 3 + size_t((c + 2) % 3);
      const int a = welded[ca];
      const int b = welded[cb];
      const std::pair<int, int> key =
          a < b ? std::make_pair(a, b) : std::make_pair(b, a);
      shared[key].push_back({int(t), c});
      tris[t].edge[c].rn = Vec3{0, 0, 0};
    }
  }
  constexpr double kCreaseCos = 0.5;  // 60 degrees
  for (const auto& entry : shared) {
    if (entry.second.size() != 2) continue;
    const EdgeRef a = entry.second[0];
    const EdgeRef b = entry.second[1];
    const Vec3& na = tris[size_t(a.tri)].n;
    const Vec3& nb = tris[size_t(b.tri)].n;
    if (na.dot(nb) >= kCreaseCos) continue;
    Vec3 rn = (na + nb).normalize();
    if (rn.len() < 1e-12) rn = na;
    tris[size_t(a.tri)].edge[a.corner].rn = rn;
    tris[size_t(b.tri)].edge[b.corner].rn = rn;
  }
  // Distance-to-edge helper: altitude from corner c to the opposite edge.
  for (Tri& tr : tris) {
    const Vec3 e1 = tr.v1 - tr.v0;
    const Vec3 e2 = tr.v2 - tr.v0;
    const double area2 = cross(e1, e2).len();
    const Vec3* p[3] = {&tr.v0, &tr.v1, &tr.v2};
    for (int c = 0; c < 3; ++c) {
      const double opposite =
          (*p[(c + 1) % 3] - *p[(c + 2) % 3]).len();
      tr.edge[c].alt = opposite > 1e-12 ? area2 / opposite : 0.0;
    }
  }
}

bool ray_mesh(const Ray& r, const Mesh& m, MeshHit* hit) {
  if (m.tris.empty()) return false;
  bool found = false;
  int stack[64];
  int sp = 0;
  stack[sp++] = 0;
  while (sp > 0) {
    int ni = stack[--sp];
    const BvhNode& nd = m.nodes[ni];
    // slab test
    double t0 = -1e30, t1 = 1e30;
    for (int d = 0; d < 3; ++d) {
      const double o = d == 0 ? r.o.x : d == 1 ? r.o.y : r.o.z;
      const double dd = d == 0 ? r.d.x : d == 1 ? r.d.y : r.d.z;
      double lo = (nd.lo[d] - o) / (dd != 0 ? dd : 1e-30);
      double hi = (nd.hi[d] - o) / (dd != 0 ? dd : 1e-30);
      if (lo > hi) std::swap(lo, hi);
      t0 = std::max(t0, lo);
      t1 = std::min(t1, hi);
      if (t0 > t1) break;
    }
    if (t0 > t1 || t0 > hit->t) continue;
    if (nd.tri_count > 0) {
      for (int i = nd.tri_start; i < nd.tri_start + nd.tri_count; ++i) {
        int ti = m.tri_order[i];
        const Tri& tr = m.tris[ti];
        double t, u = 0, v = 0;
        Vec3 n;
        if (ray_tri(r, tr.v0, tr.v1, tr.v2, &t, &n, &u, &v) && t < hit->t &&
            t > 1e-4) {
          hit->t = t;
          hit->n = n;
          const double w = 1.0 - u - v;
          hit->uv = tr.uv0 * w + tr.uv1 * u + tr.uv2 * v;
          // Interpolated smooth shading normal (docs/architecture/10 §2),
          // degenerate to the face normal when the weld accumulation did.
          const Vec3 smooth = (tr.sn0 * w + tr.sn1 * u + tr.sn2 * v).normalize();
          hit->sn = smooth.len() > 0.9 ? smooth : n;
          hit->rn = Vec3{0, 0, 0};
          hit->rd = 1e30;
          const double bary[3] = {w, u, v};
          for (int c = 0; c < 3; ++c) {
            const Tri::Edge& e = tr.edge[c];
            if (e.alt <= 0.0 || e.rn.len() < 0.5) continue;
            const double d = bary[c] * e.alt;
            if (d < hit->rd) {
              hit->rd = d;
              hit->rn = e.rn;
            }
          }
          hit->mat = tr.mat;
          hit->tri_idx = ti;
          found = true;
        }
      }
    } else {
      stack[sp++] = nd.left + 1;
      stack[sp++] = nd.left;
    }
  }
  return found;
}

bool ray_mesh_any(const Ray& r, const Mesh& m, double max_t) {
  if (m.tris.empty()) return false;
  int stack[64];
  int sp = 0;
  stack[sp++] = 0;
  while (sp > 0) {
    int ni = stack[--sp];
    const BvhNode& nd = m.nodes[ni];
    double t0 = -1e30, t1 = 1e30;
    for (int d = 0; d < 3; ++d) {
      const double o = d == 0 ? r.o.x : d == 1 ? r.o.y : r.o.z;
      const double dd = d == 0 ? r.d.x : d == 1 ? r.d.y : r.d.z;
      const double inv = 1.0 / (dd != 0 ? dd : 1e-30);
      double lo = (nd.lo[d] - o) * inv;
      double hi = (nd.hi[d] - o) * inv;
      if (lo > hi) std::swap(lo, hi);
      t0 = std::max(t0, lo);
      t1 = std::min(t1, hi);
      if (t0 > t1) break;
    }
    if (t0 > t1 || t0 > max_t) continue;
    if (nd.tri_count > 0) {
      for (int i = nd.tri_start; i < nd.tri_start + nd.tri_count; ++i) {
        const Tri& tr = m.tris[m.tri_order[i]];
        double t;
        if (ray_tri(r, tr.v0, tr.v1, tr.v2, &t, nullptr) && t > 1e-4 &&
            t < max_t) {
          return true;
        }
      }
    } else {
      stack[sp++] = nd.left + 1;
      stack[sp++] = nd.left;
    }
  }
  return false;
}

}  // namespace tetopath
