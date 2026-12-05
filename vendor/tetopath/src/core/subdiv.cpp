// tetopath — Catmull-Clark subdivision backend (Pixar OpenSubdiv).
//
// The cage contract and the output triangles are unchanged: see
// include/tetopath/subdiv.h and docs/design/18-subdivision-backend.md. The
// in-tree evaluator still exists as `catmull_clark_native` (subdiv_native.cpp)
// and is the parity oracle for tests/meshio_smoke.cpp. Build with
// TETOPATH_SUBDIV=native to make it the runtime path and drop the dependency.
//
// Scheme mapping (deliberate, not defaults):
//   SCHEME_CATMARK                     native's Catmull-Clark
//   VTX_BOUNDARY_EDGE_ONLY             boundary edge midpoint + (6P+P1+P2)/8
//   UV charts                          their own TopologyRefiner, always
//                                      VTX_BOUNDARY_EDGE_ONLY and no creases
//   CREASE_UNIFORM                     Host's default crease method
//
// UVs are not carried as an FVarChannel. An FVar channel whose value topology
// matches the position topology takes its vertex/edge rules from the position
// cage, so position creases and the position boundary mode would leak into the
// chart. A separate refiner keeps the chart independent and lets the native
// oracle use the same edge-only rule.
//
// Host's renderer (Northstar/Tahoe) refines uniformly with
// `fullTopologyInLastLevel = true` and then projects vertices with
// `PrimvarRefiner::Limit`; this backend does the same when
// `SubdivisionOptions::limit_surface` is set.
#include "tetopath/subdiv.h"

#ifdef TETOPATH_SUBDIV_NATIVE

namespace tetopath {
Mesh catmull_clark(const PolyMesh& cage, int level) {
  return catmull_clark_native(cage, level);
}
Mesh catmull_clark(const PolyMesh& cage, int level,
                   const SubdivisionOptions& options) {
  return catmull_clark_native(cage, level, options);
}
}  // namespace tetopath

#else

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include <opensubdiv/far/primvarRefiner.h>
#include <opensubdiv/far/topologyDescriptor.h>
#include <opensubdiv/far/topologyRefiner.h>
#include <opensubdiv/sdc/options.h>

#include "subdiv_internal.h"

namespace tetopath {
namespace {

using namespace OpenSubdiv;

// OpenSubdiv's primvar interpolation calls Clear()/AddWithWeight() on the
// value type. These adaptors keep the library arithmetic in double, matching
// the native evaluator's precision (the default PrimvarRefiner uses float).
struct Point3 {
  double x = 0, y = 0, z = 0;
  void Clear() { x = y = z = 0; }
  void AddWithWeight(const Point3& src, double weight) {
    x += weight * src.x;
    y += weight * src.y;
    z += weight * src.z;
  }
};

struct Uv2 {
  double u = 0, v = 0;
  void Clear() { u = v = 0; }
  void AddWithWeight(const Uv2& src, double weight) {
    u += weight * src.u;
    v += weight * src.v;
  }
};

Sdc::Options::VtxBoundaryInterpolation map_boundary(
    SubdivisionOptions::VertexBoundary boundary) {
  switch (boundary) {
    case SubdivisionOptions::kBoundaryNone:
      return Sdc::Options::VTX_BOUNDARY_NONE;
    case SubdivisionOptions::kBoundaryEdgeAndCorner:
      return Sdc::Options::VTX_BOUNDARY_EDGE_AND_CORNER;
    case SubdivisionOptions::kBoundaryEdgeOnly:
    default:
      return Sdc::Options::VTX_BOUNDARY_EDGE_ONLY;
  }
}

// Returns false when OpenSubdiv rejects the topology (non-manifold cages it
// cannot validate). The caller reports and falls back to the native evaluator;
// it is never a silent switch.
bool refine_opensubdiv(const PolyMesh& cage, bool has_uvs, int level,
                       const SubdivisionOptions& subdiv_options,
                       PolyMesh* out) {
  std::vector<int> verts_per_face;
  std::vector<Far::Index> face_verts;
  std::set<std::pair<int, int>> cage_edges;
  verts_per_face.reserve(cage.faces.size());
  size_t corner_count = 0;
  for (const PolyFace& face : cage.faces) corner_count += face.points.size();
  face_verts.reserve(corner_count);
  for (const PolyFace& face : cage.faces) {
    verts_per_face.push_back(int(face.points.size()));
    for (int p : face.points) face_verts.push_back(Far::Index(p));
    for (size_t i = 0; i < face.points.size(); ++i) {
      const int a = face.points[i];
      const int b = face.points[(i + 1) % face.points.size()];
      cage_edges.emplace(std::min(a, b), std::max(a, b));
    }
  }

  // Crease/corner tables. OpenSubdiv wants undirected vertex-index pairs for
  // edges and a single vertex index for corners, with float sharpness.
  //
  // Both backends use the same policy: duplicate features collapse to the
  // strongest sharpness, features on an edge that does not exist in the cage
  // are ignored (OpenSubdiv otherwise warns on stderr for each one), and NaN
  // or non-positive values are dropped. The native evaluator applies the same
  // rules while building its topology.
  std::vector<int> crease_pairs;
  std::vector<float> crease_weights;
  std::vector<int> corner_indices;
  std::vector<float> corner_weights;
  if (subdiv_options.creases) {
    std::map<std::pair<int, int>, double> edge_weights;
    for (const EdgeCrease& crease : cage.edge_creases) {
      if (crease.a < 0 || crease.b < 0 || crease.a == crease.b ||
          size_t(crease.a) >= cage.points.size() ||
          size_t(crease.b) >= cage.points.size() ||
          !subdiv_detail::active_crease(crease.sharpness)) {
        continue;
      }
      const auto key = std::minmax(crease.a, crease.b);
      auto it = edge_weights.find(key);
      if (it == edge_weights.end())
        edge_weights.emplace(key, crease.sharpness);
      else
        it->second = std::max(it->second, crease.sharpness);
    }
    crease_pairs.reserve(edge_weights.size() * 2);
    crease_weights.reserve(edge_weights.size());
    for (const auto& entry : edge_weights) {
      if (cage_edges.find(entry.first) == cage_edges.end()) continue;
      crease_pairs.push_back(entry.first.first);
      crease_pairs.push_back(entry.first.second);
      crease_weights.push_back(float(entry.second));
    }

    std::map<int, double> vertex_weights;
    for (const VertexCrease& crease : cage.vertex_creases) {
      if (crease.vertex < 0 || size_t(crease.vertex) >= cage.points.size() ||
          !subdiv_detail::active_crease(crease.sharpness)) {
        continue;
      }
      auto it = vertex_weights.find(crease.vertex);
      if (it == vertex_weights.end())
        vertex_weights.emplace(crease.vertex, crease.sharpness);
      else
        it->second = std::max(it->second, crease.sharpness);
    }
    corner_indices.reserve(vertex_weights.size());
    corner_weights.reserve(vertex_weights.size());
    for (const auto& entry : vertex_weights) {
      corner_indices.push_back(entry.first);
      corner_weights.push_back(float(entry.second));
    }
  }

  Far::TopologyDescriptor desc;
  desc.numVertices = int(cage.points.size());
  desc.numFaces = int(cage.faces.size());
  desc.numVertsPerFace = verts_per_face.data();
  desc.vertIndicesPerFace = face_verts.data();
  if (!crease_pairs.empty()) {
    desc.numCreases = int(crease_weights.size());
    desc.creaseVertexIndexPairs = crease_pairs.data();
    desc.creaseWeights = crease_weights.data();
  }
  if (!corner_indices.empty()) {
    desc.numCorners = int(corner_weights.size());
    desc.cornerVertexIndices = corner_indices.data();
    desc.cornerWeights = corner_weights.data();
  }

  Sdc::Options sdc_options;
  sdc_options.SetVtxBoundaryInterpolation(
      map_boundary(subdiv_options.boundary));
  sdc_options.SetCreasingMethod(Sdc::Options::CREASE_UNIFORM);

  using Factory = Far::TopologyRefinerFactory<Far::TopologyDescriptor>;
  Factory::Options options(Sdc::SCHEME_CATMARK, sdc_options);
  std::unique_ptr<Far::TopologyRefiner> refiner(
      Factory::Create(desc, options));
  if (!refiner) return false;

  // Full topology in the last level is required by PrimvarRefiner::Limit().
  Far::TopologyRefiner::UniformOptions uniform(level);
  uniform.fullTopologyInLastLevel = true;
  refiner->RefineUniform(uniform);

  // UV charts get their own topology refiner instead of an FVarChannel. An
  // FVar channel whose value topology matches the position topology takes its
  // vertex/edge rules from the position cage, so position creases and the
  // position boundary mode would leak into UVs. Host treats a UV chart as an
  // independent surface; the native oracle's `kFaceVaryingBoundary` is the
  // edge-only rule, so both backends use that rule here and no creases.
  std::unique_ptr<Far::TopologyRefiner> uv_refiner;
  if (has_uvs) {
    std::vector<Far::Index> uv_face_verts;
    uv_face_verts.reserve(corner_count);
    for (const PolyFace& face : cage.faces)
      for (int uv : face.uvs) uv_face_verts.push_back(Far::Index(uv));

    Far::TopologyDescriptor uv_desc;
    uv_desc.numVertices = int(cage.uvs.size());
    uv_desc.numFaces = int(cage.faces.size());
    uv_desc.numVertsPerFace = verts_per_face.data();
    uv_desc.vertIndicesPerFace = uv_face_verts.data();

    Sdc::Options uv_sdc;
    uv_sdc.SetVtxBoundaryInterpolation(Sdc::Options::VTX_BOUNDARY_EDGE_ONLY);
    uv_sdc.SetCreasingMethod(Sdc::Options::CREASE_UNIFORM);
    uv_refiner.reset(Factory::Create(
        uv_desc, Factory::Options(Sdc::SCHEME_CATMARK, uv_sdc)));
    if (!uv_refiner) return false;
    uv_refiner->RefineUniform(uniform);
  }

  Far::PrimvarRefinerReal<double> primvar(*refiner);

  std::vector<Point3> points(cage.points.size());
  for (size_t i = 0; i < cage.points.size(); ++i)
    points[i] = Point3{cage.points[i].x, cage.points[i].y, cage.points[i].z};
  for (int l = 1; l <= level; ++l) {
    std::vector<Point3> next(size_t(refiner->GetLevel(l).GetNumVertices()));
    primvar.Interpolate(l, points, next);
    points.swap(next);
  }
  if (subdiv_options.limit_surface && level > 0) {
    std::vector<Point3> limit(points.size());
    primvar.Limit(points, limit);
    points.swap(limit);
  }

  std::vector<Uv2> uvs;
  if (has_uvs) {
    Far::PrimvarRefinerReal<double> uv_primvar(*uv_refiner);
    uvs.resize(cage.uvs.size());
    for (size_t i = 0; i < cage.uvs.size(); ++i)
      uvs[i] = Uv2{cage.uvs[i].x, cage.uvs[i].y};
    for (int l = 1; l <= level; ++l) {
      std::vector<Uv2> next(
          size_t(uv_refiner->GetLevel(l).GetNumVertices()));
      uv_primvar.Interpolate(l, uvs, next);
      uvs.swap(next);
    }
    if (subdiv_options.limit_surface && level > 0) {
      std::vector<Uv2> limit(uvs.size());
      uv_primvar.Limit(uvs, limit);
      uvs.swap(limit);
    }
  }

  const Far::TopologyLevel& refined = refiner->GetLevel(level);
  const Far::TopologyLevel* refined_uv =
      has_uvs ? &uv_refiner->GetLevel(level) : nullptr;
  if (refined_uv && refined_uv->GetNumFaces() != refined.GetNumFaces())
    return false;
  out->points.resize(points.size());
  for (size_t i = 0; i < points.size(); ++i)
    out->points[i] = Vec3(points[i].x, points[i].y, points[i].z);
  out->uvs.resize(uvs.size());
  for (size_t i = 0; i < uvs.size(); ++i)
    out->uvs[i] = Vec2(uvs[i].u, uvs[i].v);

  // Per-face material/smoothing tags follow the same parent chain as the
  // topology. OpenSubdiv only exposes the immediate parent per level, so walk
  // level 1..level once instead of trying to jump a child directly to the cage.
  out->materials = cage.materials;
  std::vector<int> face_materials(cage.faces.size());
  std::vector<int> face_smooth_groups(cage.faces.size());
  for (size_t f = 0; f < cage.faces.size(); ++f) {
    face_materials[f] = cage.faces[f].material;
    face_smooth_groups[f] = cage.faces[f].smooth_group;
  }
  for (int l = 1; l <= level; ++l) {
    const Far::TopologyLevel& parent_level = refiner->GetLevel(l);
    std::vector<int> next_materials(size_t(parent_level.GetNumFaces()));
    std::vector<int> next_smooth_groups(size_t(parent_level.GetNumFaces()));
    for (int f = 0; f < parent_level.GetNumFaces(); ++f) {
      const int parent = int(parent_level.GetFaceParentFace(f));
      next_materials[size_t(f)] = face_materials[size_t(parent)];
      next_smooth_groups[size_t(f)] = face_smooth_groups[size_t(parent)];
    }
    face_materials.swap(next_materials);
    face_smooth_groups.swap(next_smooth_groups);
  }

  out->faces.clear();
  out->faces.reserve(size_t(refined.GetNumFaces()));
  for (int f = 0; f < refined.GetNumFaces(); ++f) {
    Far::ConstIndexArray fv = refined.GetFaceVertices(f);
    PolyFace face;
    face.points.reserve(size_t(fv.size()));
    for (int i = 0; i < fv.size(); ++i) face.points.push_back(int(fv[i]));
    face.material = face_materials[size_t(f)];
    face.smooth_group = face_smooth_groups[size_t(f)];
    if (refined_uv) {
      Far::ConstIndexArray fuv = refined_uv->GetFaceVertices(f);
      if (fuv.size() != fv.size()) return false;
      face.uvs.reserve(size_t(fuv.size()));
      for (int i = 0; i < fuv.size(); ++i) face.uvs.push_back(int(fuv[i]));
    }
    out->faces.push_back(std::move(face));
  }
  return true;
}

}  // namespace

Mesh catmull_clark(const PolyMesh& input, int level) {
  return catmull_clark(input, level, SubdivisionOptions{});
}

Mesh catmull_clark(const PolyMesh& input, int level,
                   const SubdivisionOptions& options) {
  PolyMesh cage = subdiv_detail::sanitized(input);
  if (cage.faces.empty()) return Mesh{};
  const bool has_uvs = subdiv_detail::cage_has_uvs(cage);
  if (!has_uvs) cage.uvs.clear();
  if (level < 0) level = 0;
  if (level == 0) return subdiv_detail::triangulate(cage, has_uvs);

  PolyMesh refined;
  if (!refine_opensubdiv(cage, has_uvs, level, options, &refined)) {
    std::fprintf(stderr,
                 "tetopath: OpenSubdiv rejected the subdivision cage; using "
                 "the native evaluator\n");
    return catmull_clark_native(cage, level, options);
  }
  return subdiv_detail::triangulate(refined, has_uvs);
}

}  // namespace tetopath

#endif  // TETOPATH_SUBDIV_NATIVE
