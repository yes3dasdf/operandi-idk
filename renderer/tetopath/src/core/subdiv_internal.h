// tetopath — shared Catmull-Clark cage helpers (internal).
//
// Both evaluators (Pixar OpenSubdiv in subdiv.cpp and the in-tree reference in
// subdiv_native.cpp) must accept, reject, and triangulate cages identically:
// parity is only meaningful if the only difference is the refinement rule
// implementation. Keep this file free of backend headers.
#pragma once
#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "tetopath/mesh.h"
#include "tetopath/subdiv.h"

namespace tetopath {
namespace subdiv_detail {

// A crease value that both evaluators can act on. NaN, zero, and negative
// values are ignored rather than reaching the topology tables; +infinity is
// kept because it means "infinitely sharp" (the same as any value >= 10).
inline bool active_crease(double sharpness) {
  return !std::isnan(sharpness) && sharpness > 0.0;
}

inline bool cage_has_uvs(const PolyMesh& cage) {
  if (cage.uvs.empty()) return false;
  for (const PolyFace& face : cage.faces) {
    if (face.uvs.size() != face.points.size()) return false;
    for (int uv : face.uvs)
      if (uv < 0 || size_t(uv) >= cage.uvs.size()) return false;
  }
  return true;
}

// Remove faces the subdivision rules cannot express (fewer than three corners
// or a repeated point index) instead of fabricating topology.
inline PolyMesh sanitized(const PolyMesh& cage) {
  PolyMesh out = cage;
  out.faces.clear();
  for (const PolyFace& face : cage.faces) {
    if (face.points.size() < 3) continue;
    if (face.uvs.size() != 0 && face.uvs.size() != face.points.size()) continue;
    std::vector<int> sorted = face.points;
    std::sort(sorted.begin(), sorted.end());
    if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end())
      continue;
    bool valid = true;
    for (int p : face.points)
      if (p < 0 || size_t(p) >= cage.points.size()) valid = false;
    for (int uv : face.uvs)
      if (uv < 0 || size_t(uv) >= cage.uvs.size()) valid = false;
    if (valid) out.faces.push_back(face);
  }
  if (out.faces.empty()) out.uvs.clear();
  return out;
}

// Quantize a coordinate before the fan-root comparison. OpenSubdiv and the
// in-tree evaluator agree to roughly 1e-16, but a limit-surface projection can
// leave a value at +2.7e-18 on one path and exactly 0 on the other. An exact
// lexicographic comparison would then pick a different starting corner (and
// therefore a different diagonal) for the same face. Snapping to the same
// 1e-9 grid as the parity gate makes the root independent of that numerical
// noise. Faces whose corners all land in one bucket are effectively degenerate
// at the gate's tolerance, so the first corner is as good as any.
inline long long fan_bucket(double value) {
  constexpr double kBucket = 1e-9;
  return static_cast<long long>(std::llround(value / kBucket));
}

// Rotate a face so its fan starts at its lexicographically smallest corner.
// Without this, two correct evaluators that emit the same quad with a
// different starting corner triangulate it along different diagonals: the
// surface is the same but no triangle matches, which makes the backend parity
// gate meaningless. Rotation preserves winding.
inline size_t fan_root(const PolyMesh& cage, const PolyFace& face) {
  size_t best = 0;
  for (size_t i = 1; i < face.points.size(); ++i) {
    const Vec3& a = cage.points[size_t(face.points[i])];
    const Vec3& b = cage.points[size_t(face.points[best])];
    const long long ax = fan_bucket(a.x);
    const long long bx = fan_bucket(b.x);
    if (ax != bx) {
      if (ax < bx) best = i;
      continue;
    }
    const long long ay = fan_bucket(a.y);
    const long long by = fan_bucket(b.y);
    if (ay != by) {
      if (ay < by) best = i;
      continue;
    }
    if (fan_bucket(a.z) < fan_bucket(b.z)) best = i;
  }
  return best;
}

// Fan-triangulate every face. Shared so both evaluators produce the same
// triangle set for the same refined cage (see fan_root above).
inline Mesh triangulate(const PolyMesh& cage, bool has_uvs) {
  Mesh mesh;
  mesh.material_names = cage.materials;
  size_t tri_count = 0;
  for (const PolyFace& face : cage.faces)
    if (face.points.size() >= 3) tri_count += face.points.size() - 2;
  mesh.tris.reserve(tri_count);
  mesh.tri_material.reserve(tri_count);
  mesh.tri_smooth_group.reserve(tri_count);
  for (const PolyFace& face : cage.faces) {
    const size_t n = face.points.size();
    if (n < 3) continue;
    const size_t root = n > 3 ? fan_root(cage, face) : 0;
    for (size_t k = 1; k + 1 < n; ++k) {
      const size_t i = (root + k) % n;
      const size_t j = (root + k + 1) % n;
      Tri tr;
      tr.v0 = cage.points[size_t(face.points[root])];
      tr.v1 = cage.points[size_t(face.points[i])];
      tr.v2 = cage.points[size_t(face.points[j])];
      Vec3 nrm = cross(tr.v1 - tr.v0, tr.v2 - tr.v0);
      const double len = nrm.len();
      tr.n = len > 0 ? nrm * (1.0 / len) : Vec3{0, 1, 0};
      if (has_uvs) {
        tr.uv0 = cage.uvs[size_t(face.uvs[root])];
        tr.uv1 = cage.uvs[size_t(face.uvs[i])];
        tr.uv2 = cage.uvs[size_t(face.uvs[j])];
      }
      // Every child triangle of a cage face inherits that face's material and
      // smoothing group; the refinement step carries both through each level.
      tr.mat = face.material;
      mesh.tris.push_back(tr);
      mesh.tri_material.push_back(face.material);
      mesh.tri_smooth_group.push_back(face.smooth_group);
    }
  }
  mesh.build_bvh();
  return mesh;
}

}  // namespace subdiv_detail
}  // namespace tetopath
