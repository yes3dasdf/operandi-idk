// tetopath — in-tree Catmull-Clark evaluator (reference / parity path).
//
// This is the original evaluator described in docs/design/18-subdivision-
// backend.md. The runtime path is Pixar OpenSubdiv (src/core/subdiv.cpp) when
// it is available; this implementation stays because it is the independent
// oracle the parity test compares against and because
// `TETOPATH_SUBDIV=native` uses it as the runtime path.
//
// It implements the same shape as OpenSubdiv's Catmark scheme:
//   - smooth Catmull-Clark refinement (including non-manifold edge masks),
//   - VTX boundary handling (edge-only / edge-and-corner),
//   - semi-sharp edge and vertex creases with uniform (Catmark) decay,
//   - corner -> crease -> smooth transitions at fractional sharpness,
//   - limit-surface projection with smooth/crease/corner masks.
//
// The formulas and the parent/child rule blending are the ones in OpenSubdiv
// 3.3.1 `sdc/catmarkScheme.h`, `sdc/scheme.h`, and `sdc/crease.cpp`; the same
// version Host's Northstar/Tahoe renderers statically link.
#include "tetopath/subdiv.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

#include "subdiv_internal.h"

namespace tetopath {

namespace {

constexpr float kInfiniteSharpness = 10.0f;

struct EdgeInfo {
  int a = 0;
  int b = 0;
  std::vector<int> faces;  // faces that use this undirected edge
  float sharpness = 0.0f;  // explicit crease sharpness (0 = smooth)
};

struct Topology {
  std::vector<std::vector<int>> vertex_edges;
  std::vector<std::vector<int>> vertex_faces;
  std::vector<EdgeInfo> edges;
  std::map<std::pair<int, int>, int> edge_index;
  std::vector<float> vertex_sharpness;
};

using BoundaryRule = SubdivisionOptions::VertexBoundary;

// UV charts have their own boundary rule. The runtime path subdivides them
// with a separate edge-only TopologyRefiner and no creases, so a UV seam
// follows the edge-only rule regardless of the position boundary mode. The
// native oracle must use the same rule or an edge-and-corner position setting
// would also pin UV seam vertices and break parity.
constexpr BoundaryRule kFaceVaryingBoundary =
    SubdivisionOptions::kBoundaryEdgeOnly;

void add_unique(std::vector<int>* list, int value) {
  if (std::find(list->begin(), list->end(), value) == list->end())
    list->push_back(value);
}

// OpenSubdiv stores and decays crease sharpness as `float`, even when the
// PrimvarRefiner uses double weights. Keeping the same precision here matters:
// otherwise semi-sharp values such as 1.3 follow a slightly different decay
// path (1.3f - 1.0f is not the same as 1.3 - 1.0) and the parity gate sees
// differences above its 1e-9 tolerance.
using Sharpness = float;
using SharpnessList = std::vector<Sharpness>;

// OpenSubdiv's uniform crease decay: semi-sharp values lose one unit per
// level, values in [0, 1] become smooth, and infinite values stay infinite.
Sharpness decrement_sharpness(Sharpness sharpness) {
  if (sharpness <= 0.0f) return 0.0f;
  if (sharpness >= kInfiniteSharpness) return kInfiniteSharpness;
  if (sharpness > 1.0f) return sharpness - 1.0f;
  return 0.0f;
}

bool is_sharp(Sharpness sharpness) { return sharpness > 0.0f; }

Sharpness effective_edge_sharpness(const EdgeInfo& edge) {
  // A boundary edge is always infinitely sharp, matching OpenSubdiv's
  // SharpenBoundaryEdge() (which applies even with VTX_BOUNDARY_NONE).
  return edge.faces.size() == 1 ? kInfiniteSharpness : edge.sharpness;
}

Sharpness effective_vertex_sharpness(const Topology& t, int vertex,
                                     BoundaryRule boundary) {
  Sharpness sharpness = t.vertex_sharpness[size_t(vertex)];
  if (boundary == SubdivisionOptions::kBoundaryEdgeAndCorner) {
    for (int e : t.vertex_edges[size_t(vertex)]) {
      if (t.edges[size_t(e)].faces.size() == 1) return kInfiniteSharpness;
    }
  }
  return sharpness;
}

Topology build_topology(int vertex_count,
                        const std::vector<std::vector<int>>& face_vertices,
                        const std::vector<EdgeCrease>& edge_creases,
                        const std::vector<VertexCrease>& vertex_creases) {
  Topology t;
  t.vertex_edges.resize(size_t(vertex_count));
  t.vertex_faces.resize(size_t(vertex_count));
  t.vertex_sharpness.assign(size_t(vertex_count), 0.0);

  std::map<std::pair<int, int>, Sharpness> crease_lookup;
  for (const EdgeCrease& crease : edge_creases) {
    if (crease.a < 0 || crease.b < 0 || crease.a == crease.b ||
        size_t(crease.a) >= size_t(vertex_count) ||
        size_t(crease.b) >= size_t(vertex_count)) {
      continue;
    }
    if (!subdiv_detail::active_crease(crease.sharpness)) continue;
    const auto key = std::minmax(crease.a, crease.b);
    const Sharpness sharpness = Sharpness(crease.sharpness);
    auto it = crease_lookup.find(key);
    if (it == crease_lookup.end())
      crease_lookup.emplace(key, sharpness);
    else
      it->second = std::max(it->second, sharpness);
  }
  for (const VertexCrease& crease : vertex_creases) {
    if (crease.vertex < 0 || size_t(crease.vertex) >= size_t(vertex_count) ||
        !subdiv_detail::active_crease(crease.sharpness)) {
      continue;
    }
    Sharpness& slot = t.vertex_sharpness[size_t(crease.vertex)];
    slot = std::max(slot, Sharpness(crease.sharpness));
  }

  for (size_t f = 0; f < face_vertices.size(); ++f) {
    const std::vector<int>& fv = face_vertices[f];
    const size_t n = fv.size();
    for (size_t i = 0; i < n; ++i) {
      const int a = fv[i];
      const int b = fv[(i + 1) % n];
      const auto key = std::minmax(a, b);
      auto it = t.edge_index.find(key);
      int e;
      if (it == t.edge_index.end()) {
        e = int(t.edges.size());
        EdgeInfo info{a, b, {}, 0.0};
        const auto found = crease_lookup.find(key);
        if (found != crease_lookup.end()) info.sharpness = found->second;
        t.edges.push_back(std::move(info));
        t.edge_index.emplace(key, e);
      } else {
        e = it->second;
      }
      add_unique(&t.edges[size_t(e)].faces, int(f));
      add_unique(&t.vertex_edges[size_t(a)], e);
      add_unique(&t.vertex_edges[size_t(b)], e);
      add_unique(&t.vertex_faces[size_t(a)], int(f));
    }
  }
  return t;
}

template <typename T>
T average_values(const std::vector<T>& values) {
  T sum{};
  if (values.empty()) return sum;
  for (const T& value : values) sum = sum + value;
  return sum * (1.0 / double(values.size()));
}

enum class VertexRule { kSmooth, kDart, kCrease, kCorner };

// OpenSubdiv's Crease::DetermineVertexVertexRule(): a sharp vertex is a
// corner; otherwise 0/1/2/3+ sharp incident edges select smooth/dart/crease/
// corner. A dart uses the smooth mask.
VertexRule vertex_rule(Sharpness vertex_sharpness,
                       const SharpnessList& edge_sharpness) {
  if (is_sharp(vertex_sharpness)) return VertexRule::kCorner;
  int sharp_count = 0;
  for (Sharpness s : edge_sharpness)
    if (is_sharp(s)) ++sharp_count;
  if (sharp_count > 2) return VertexRule::kCorner;
  if (sharp_count == 2) return VertexRule::kCrease;
  if (sharp_count == 1) return VertexRule::kDart;
  return VertexRule::kSmooth;
}

// A vertex mask in the layout OpenSubdiv uses: one vertex weight, one weight
// per incident edge applied to the vertex at the other end of that edge, and
// one weight per incident face applied to that face's point.
struct VertexMask {
  double vertex = 1.0;
  std::vector<std::pair<int, double>> edges;  // (edge index, weight)
  std::vector<std::pair<int, double>> faces;  // (face index, weight)
};

VertexMask make_vertex_mask(const Topology& t, int vertex, VertexRule rule,
                            const SharpnessList& edge_sharpness) {
  VertexMask mask;
  const std::vector<int>& incident_edges = t.vertex_edges[size_t(vertex)];
  const std::vector<int>& incident_faces = t.vertex_faces[size_t(vertex)];

  if (rule == VertexRule::kSmooth || rule == VertexRule::kDart) {
    const double n = double(incident_edges.size());
    // Non-manifold vertices have no smooth mask; keep them fixed.
    if (n < 2.0 || incident_faces.size() != incident_edges.size()) {
      mask.vertex = 1.0;
      return mask;
    }
    const double edge_weight = 1.0 / (n * n);
    mask.vertex = (n - 2.0) / n;
    mask.edges.reserve(incident_edges.size());
    for (int e : incident_edges) mask.edges.emplace_back(e, edge_weight);
    mask.faces.reserve(incident_faces.size());
    for (int f : incident_faces) mask.faces.emplace_back(f, edge_weight);
    return mask;
  }

  if (rule == VertexRule::kCrease) {
    int first = -1;
    int last = -1;
    for (size_t i = 0; i < edge_sharpness.size(); ++i) {
      if (is_sharp(edge_sharpness[i])) {
        if (first < 0) first = int(i);
        last = int(i);
      }
    }
    if (first < 0 || last < 0 || first == last) {
      mask.vertex = 1.0;
      return mask;
    }
    mask.vertex = 0.75;
    mask.edges.emplace_back(incident_edges[size_t(first)], 0.125);
    mask.edges.emplace_back(incident_edges[size_t(last)], 0.125);
    return mask;
  }

  mask.vertex = 1.0;  // corner
  return mask;
}

template <typename T>
T apply_vertex_mask(const Topology& t, int vertex, const VertexMask& mask,
                    const std::vector<T>& old_vertices,
                    const std::vector<T>& face_points) {
  T value = old_vertices[size_t(vertex)] * mask.vertex;
  for (const auto& entry : mask.edges) {
    const EdgeInfo& edge = t.edges[size_t(entry.first)];
    const int other = edge.a == vertex ? edge.b : edge.a;
    value = value + old_vertices[size_t(other)] * entry.second;
  }
  for (const auto& entry : mask.faces) {
    value = value + face_points[size_t(entry.first)] * entry.second;
  }
  return value;
}

// OpenSubdiv's Crease::ComputeFractionalWeightAtVertex() for the uniform
// (Catmark) creasing method: average the parent sharpness values that decay
// all the way to zero at the child.
Sharpness fractional_weight(Sharpness parent_vertex_sharpness,
                            Sharpness child_vertex_sharpness,
                            const SharpnessList& parent_edge_sharpness,
                            const SharpnessList& child_edge_sharpness) {
  int count = 0;
  Sharpness sum = 0.0f;
  if (is_sharp(parent_vertex_sharpness) &&
      !is_sharp(child_vertex_sharpness)) {
    count = 1;
    sum = parent_vertex_sharpness;
  }
  for (size_t i = 0; i < parent_edge_sharpness.size(); ++i) {
    if (is_sharp(parent_edge_sharpness[i]) &&
        !is_sharp(child_edge_sharpness[i])) {
      sum += parent_edge_sharpness[i];
      ++count;
    }
  }
  if (count == 0) return 0.0f;
  const Sharpness weight = sum / Sharpness(count);
  return weight > 1.0f ? 1.0f : weight;
}

template <typename T>
struct LevelValues {
  std::vector<T> vertex_points;
  std::vector<T> edge_points;
  std::vector<T> face_points;
};

template <typename T>
LevelValues<T> subdivide_values(const Topology& t,
                                const std::vector<std::vector<int>>& face_vertices,
                                const std::vector<T>& old_vertices,
                                BoundaryRule boundary) {
  LevelValues<T> out;
  out.vertex_points.resize(old_vertices.size());
  out.edge_points.resize(t.edges.size());
  out.face_points.resize(face_vertices.size());

  // Face points: the average of each face's corners.
  for (size_t f = 0; f < face_vertices.size(); ++f) {
    std::vector<T> corners;
    corners.reserve(face_vertices[f].size());
    for (int key : face_vertices[f])
      if (key >= 0 && size_t(key) < old_vertices.size())
        corners.push_back(old_vertices[size_t(key)]);
    out.face_points[f] = average_values(corners);
  }

  // Edge points: the smooth four-point mask, blended toward the midpoint for
  // semi-sharp creases and used directly for infinitely sharp edges.
  for (size_t e = 0; e < t.edges.size(); ++e) {
    const EdgeInfo& edge = t.edges[e];
    if (edge.a < 0 || edge.b < 0 || size_t(edge.a) >= old_vertices.size() ||
        size_t(edge.b) >= old_vertices.size()) {
      continue;
    }
    const T& pa = old_vertices[size_t(edge.a)];
    const T& pb = old_vertices[size_t(edge.b)];
    const T midpoint = (pa + pb) * 0.5;

    T smooth;
    if (edge.faces.size() == 2) {
      smooth = (pa + pb + out.face_points[size_t(edge.faces[0])] +
                out.face_points[size_t(edge.faces[1])]) *
               0.25;
    } else {
      // OpenSubdiv's smooth mask for non-manifold edges: half the endpoints
      // and half the average of the incident face points.
      std::vector<T> faces;
      faces.reserve(edge.faces.size());
      for (int f : edge.faces) faces.push_back(out.face_points[size_t(f)]);
      smooth = (pa + pb) * 0.25 + average_values(faces) * 0.5;
    }

    const Sharpness sharpness = effective_edge_sharpness(edge);
    if (sharpness <= 0.0) {
      out.edge_points[e] = smooth;
    } else if (sharpness >= 1.0) {
      out.edge_points[e] = midpoint;
    } else {
      out.edge_points[e] = smooth * (1.0 - sharpness) + midpoint * sharpness;
    }
  }

  // Vertex points: evaluate the parent and child rules and blend them when a
  // semi-sharp value transitions to smooth.
  for (size_t v = 0; v < old_vertices.size(); ++v) {
    const std::vector<int>& incident_edges = t.vertex_edges[v];
    SharpnessList parent_edge_sharpness;
    SharpnessList child_edge_sharpness;
    parent_edge_sharpness.reserve(incident_edges.size());
    child_edge_sharpness.reserve(incident_edges.size());
    for (int e : incident_edges) {
      const Sharpness sharpness = effective_edge_sharpness(t.edges[size_t(e)]);
      parent_edge_sharpness.push_back(sharpness);
      child_edge_sharpness.push_back(decrement_sharpness(sharpness));
    }
    const Sharpness parent_vertex_sharpness =
        effective_vertex_sharpness(t, int(v), boundary);
    const Sharpness child_vertex_sharpness =
        decrement_sharpness(parent_vertex_sharpness);

    const VertexRule parent_rule =
        vertex_rule(parent_vertex_sharpness, parent_edge_sharpness);
    const VertexMask parent_mask =
        make_vertex_mask(t, int(v), parent_rule, parent_edge_sharpness);
    T parent_value = apply_vertex_mask(t, int(v), parent_mask, old_vertices,
                                       out.face_points);

    const VertexRule child_rule =
        vertex_rule(child_vertex_sharpness, child_edge_sharpness);
    if (child_rule == parent_rule) {
      out.vertex_points[v] = parent_value;
      continue;
    }
    const VertexMask child_mask =
        make_vertex_mask(t, int(v), child_rule, child_edge_sharpness);
    const T child_value = apply_vertex_mask(t, int(v), child_mask,
                                            old_vertices, out.face_points);
    const double pw = double(fractional_weight(
        parent_vertex_sharpness, child_vertex_sharpness,
        parent_edge_sharpness, child_edge_sharpness));
    out.vertex_points[v] = parent_value * pw + child_value * (1.0 - pw);
  }
  return out;
}

PolyMesh subdivide_once(const PolyMesh& cage, bool has_uvs,
                        const SubdivisionOptions& options) {
  std::vector<std::vector<int>> point_faces(cage.faces.size());
  for (size_t f = 0; f < cage.faces.size(); ++f)
    point_faces[f] = cage.faces[f].points;
  const Topology point_topo = build_topology(
      int(cage.points.size()), point_faces,
      options.creases ? cage.edge_creases : std::vector<EdgeCrease>{},
      options.creases ? cage.vertex_creases : std::vector<VertexCrease>{});
  const LevelValues<Vec3> points =
      subdivide_values(point_topo, point_faces, cage.points, options.boundary);

  std::vector<std::vector<int>> uv_faces;
  Topology uv_topo;
  LevelValues<Vec2> uvs;
  if (has_uvs) {
    uv_faces.resize(cage.faces.size());
    for (size_t f = 0; f < cage.faces.size(); ++f)
      uv_faces[f] = cage.faces[f].uvs;
    uv_topo = build_topology(int(cage.uvs.size()), uv_faces, {}, {});
    uvs = subdivide_values(uv_topo, uv_faces, cage.uvs, kFaceVaryingBoundary);
  }

  PolyMesh out;
  out.materials = cage.materials;
  const size_t point_base[3] = {points.vertex_points.size(),
                                points.vertex_points.size() +
                                    points.edge_points.size(),
                                points.vertex_points.size() +
                                    points.edge_points.size() +
                                    points.face_points.size()};
  out.points.reserve(point_base[2]);
  out.points.insert(out.points.end(), points.vertex_points.begin(),
                    points.vertex_points.end());
  out.points.insert(out.points.end(), points.edge_points.begin(),
                    points.edge_points.end());
  out.points.insert(out.points.end(), points.face_points.begin(),
                    points.face_points.end());

  size_t uv_base[3] = {0, 0, 0};
  if (has_uvs) {
    uv_base[0] = uvs.vertex_points.size();
    uv_base[1] = uv_base[0] + uvs.edge_points.size();
    uv_base[2] = uv_base[1] + uvs.face_points.size();
    out.uvs.reserve(uv_base[2]);
    out.uvs.insert(out.uvs.end(), uvs.vertex_points.begin(),
                   uvs.vertex_points.end());
    out.uvs.insert(out.uvs.end(), uvs.edge_points.begin(),
                   uvs.edge_points.end());
    out.uvs.insert(out.uvs.end(), uvs.face_points.begin(),
                   uvs.face_points.end());
  }

  size_t quad_count = 0;
  for (const PolyFace& face : cage.faces) quad_count += face.points.size();
  out.faces.reserve(quad_count);
  for (size_t f = 0; f < cage.faces.size(); ++f) {
    const PolyFace& face = cage.faces[f];
    const size_t n = face.points.size();
    for (size_t i = 0; i < n; ++i) {
      const int prev = face.points[(i + n - 1) % n];
      const int cur = face.points[i];
      const int next = face.points[(i + 1) % n];
      const int e_next = point_topo.edge_index.at(std::minmax(cur, next));
      const int e_prev = point_topo.edge_index.at(std::minmax(prev, cur));

      PolyFace quad;
      quad.points = {cur, int(point_base[0]) + e_next,
                     int(point_base[1]) + int(f),
                     int(point_base[0]) + e_prev};
      quad.material = face.material;
      quad.smooth_group = face.smooth_group;
      if (has_uvs) {
        const int uv_prev = face.uvs[(i + n - 1) % n];
        const int uv_cur = face.uvs[i];
        const int uv_next = face.uvs[(i + 1) % n];
        const int ue_next = uv_topo.edge_index.at(std::minmax(uv_cur, uv_next));
        const int ue_prev = uv_topo.edge_index.at(std::minmax(uv_prev, uv_cur));
        quad.uvs = {uv_cur, int(uv_base[0]) + ue_next,
                    int(uv_base[1]) + int(f),
                    int(uv_base[0]) + ue_prev};
      }
      out.faces.push_back(std::move(quad));
    }
  }

  // Carry the sharp features to the child cage. Only the two halves of an old
  // sharp edge inherit sharpness; edges from a face or edge point are smooth.
  if (options.creases) {
    for (size_t e = 0; e < point_topo.edges.size(); ++e) {
      const EdgeInfo& edge = point_topo.edges[e];
      if (edge.sharpness <= 0.0) continue;
      const Sharpness child_sharpness = decrement_sharpness(edge.sharpness);
      if (child_sharpness <= 0.0) continue;
      const int edge_point = int(point_base[0]) + int(e);
      out.edge_creases.push_back({edge.a, edge_point, child_sharpness});
      out.edge_creases.push_back({edge.b, edge_point, child_sharpness});
    }
    for (size_t v = 0; v < point_topo.vertex_sharpness.size(); ++v) {
      const Sharpness child_sharpness =
          decrement_sharpness(point_topo.vertex_sharpness[v]);
      if (child_sharpness > 0.0)
        out.vertex_creases.push_back({int(v), child_sharpness});
    }
  }
  return out;
}

// Project every vertex of a refined cage onto the Catmull-Clark limit surface.
// Smooth, crease, and corner masks follow OpenSubdiv's `assign*LimitMask`.
template <typename T>
void project_domain(const Topology& t,
                    const std::vector<std::vector<int>>& face_vertices,
                    const std::vector<T>& values, BoundaryRule boundary,
                    std::vector<T>* out) {
  out->resize(values.size());
  for (size_t v = 0; v < values.size(); ++v) {
    const std::vector<int>& incident_edges = t.vertex_edges[v];
    SharpnessList edge_sharpness;
    edge_sharpness.reserve(incident_edges.size());
    for (int e : incident_edges)
      edge_sharpness.push_back(effective_edge_sharpness(t.edges[size_t(e)]));

    const Sharpness vertex_sharpness =
        effective_vertex_sharpness(t, int(v), boundary);
    const VertexRule rule = vertex_rule(vertex_sharpness, edge_sharpness);

    if (rule == VertexRule::kCorner) {
      (*out)[v] = values[v];
      continue;
    }
    if (rule == VertexRule::kCrease) {
      int first = -1;
      int last = -1;
      for (size_t i = 0; i < edge_sharpness.size(); ++i) {
        if (is_sharp(edge_sharpness[i])) {
          if (first < 0) first = int(i);
          last = int(i);
        }
      }
      if (first >= 0 && last >= 0 && first != last) {
        const EdgeInfo& e0 = t.edges[size_t(incident_edges[size_t(first)])];
        const EdgeInfo& e1 = t.edges[size_t(incident_edges[size_t(last)])];
        const int v0 = e0.a == int(v) ? e0.b : e0.a;
        const int v1 = e1.a == int(v) ? e1.b : e1.a;
        (*out)[v] = values[v] * (2.0 / 3.0) +
                    (values[size_t(v0)] + values[size_t(v1)]) * (1.0 / 6.0);
      } else {
        (*out)[v] = values[v];
      }
      continue;
    }

    const size_t n = t.vertex_faces[v].size();
    if (n < 3 || incident_edges.size() != n) {
      (*out)[v] = values[v];
      continue;
    }
    T edge_sum{};
    for (int e : incident_edges) {
      const EdgeInfo& edge = t.edges[size_t(e)];
      const int other = edge.a == int(v) ? edge.b : edge.a;
      edge_sum = edge_sum + values[size_t(other)];
    }
    T face_sum{};
    bool complete = true;
    for (int f : t.vertex_faces[v]) {
      const std::vector<int>& face = face_vertices[size_t(f)];
      int local = -1;
      for (size_t i = 0; i < face.size(); ++i) {
        if (face[i] == int(v)) {
          local = int(i);
          break;
        }
      }
      if (local < 0) {
        complete = false;
        break;
      }
      face_sum =
          face_sum + values[size_t(face[size_t((local + 2) % face.size())])];
    }
    if (!complete) {
      (*out)[v] = values[v];
      continue;
    }
    const double denom = double(n) * double(n + 5);
    (*out)[v] = values[v] * (double(n) / double(n + 5)) +
                edge_sum * (4.0 / denom) + face_sum * (1.0 / denom);
  }
}

void project_to_limit(PolyMesh* cage, bool has_uvs,
                      const SubdivisionOptions& options) {
  std::vector<std::vector<int>> point_faces(cage->faces.size());
  for (size_t f = 0; f < cage->faces.size(); ++f)
    point_faces[f] = cage->faces[f].points;
  const Topology point_topo = build_topology(
      int(cage->points.size()), point_faces,
      options.creases ? cage->edge_creases : std::vector<EdgeCrease>{},
      options.creases ? cage->vertex_creases : std::vector<VertexCrease>{});
  std::vector<Vec3> points;
  project_domain(point_topo, point_faces, cage->points, options.boundary,
                 &points);

  std::vector<Vec2> uvs;
  if (has_uvs) {
    std::vector<std::vector<int>> uv_faces(cage->faces.size());
    for (size_t f = 0; f < cage->faces.size(); ++f)
      uv_faces[f] = cage->faces[f].uvs;
    const Topology uv_topo =
        build_topology(int(cage->uvs.size()), uv_faces, {}, {});
    project_domain(uv_topo, uv_faces, cage->uvs, kFaceVaryingBoundary, &uvs);
  }

  cage->points.swap(points);
  if (has_uvs) cage->uvs.swap(uvs);
}

}  // namespace

Mesh catmull_clark_native(const PolyMesh& input, int level) {
  return catmull_clark_native(input, level, SubdivisionOptions{});
}

Mesh catmull_clark_native(const PolyMesh& input, int level,
                          const SubdivisionOptions& options) {
  PolyMesh cage = subdiv_detail::sanitized(input);
  if (cage.faces.empty()) return Mesh{};
  const bool has_uvs = subdiv_detail::cage_has_uvs(cage);
  if (!has_uvs) cage.uvs.clear();
  if (level < 0) level = 0;
  for (int i = 0; i < level; ++i) cage = subdivide_once(cage, has_uvs, options);
  if (level > 0 && options.limit_surface)
    project_to_limit(&cage, has_uvs, options);
  return subdiv_detail::triangulate(cage, has_uvs);
}

}  // namespace tetopath
