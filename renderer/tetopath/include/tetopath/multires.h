// tetopath — multiresolution sculpt layers (docs/design/47).
//
// The renderer's mesh contract is triangles, so the multires backend keeps the
// authored Catmull-Clark cage and a layer stack of per-vertex object-space
// deltas at one display level. Evaluation is deterministic:
//
//   mesh = catmull_clark(cage, level) + baked + sum(enabled layer * opacity)
//
// A layer is *not* a second document. It is a portable backend model that the
// scene/app can own once P5 of design 46 lands; this module is deliberately
// independent of `Scene`, `Material`, and the Metal device so the CPU oracle
// and the tests can exercise it headlessly.
//
// Honest limits (design 47 section 6):
//   * all layers live at the mesh's current level; changing level with layers
//     present is refused, never silently resampled;
//   * `apply_layer` bakes a layer into the multires state at this level (the
//     `baked` accumulator); inverse subdivision into the cage is not claimed;
//   * `.mul`/MRES import is not implemented. `serialize`/`deserialize` use the
//     native `tetopath-multires` JSON envelope with no vendor magic.
#pragma once
#include <cstddef>
#include <string>
#include <vector>

#include "tetopath/mesh.h"
#include "tetopath/subdiv.h"

namespace tetopath {

struct MultiResLayer {
  std::string name;
  double opacity = 1.0;
  bool enabled = true;
  // One object-space delta per evaluation vertex. Size equals
  // MultiResMesh::vertex_count() for the mesh's current level.
  std::vector<Vec3> delta;
};

struct MultiResStats {
  int level = 0;
  int cage_points = 0;
  int cage_faces = 0;
  int eval_vertices = 0;
  int eval_triangles = 0;
  int layers = 0;
  int active_layer = -1;
  long long bytes = 0;
};

class MultiResMesh {
 public:
  // Replaces the cage and level. Fails when the mesh already owns layers and
  // the request would change the evaluation size; callers must clear the
  // layers first (no silent resampling).
  bool set_base(const PolyMesh& cage, int level, std::string* err = nullptr);
  // Level-only change. Same refusal rule as set_base.
  bool set_level(int level, std::string* err = nullptr);
  void clear_layers();

  const PolyMesh& cage() const { return cage_; }
  int level() const { return level_; }
  size_t vertex_count() const { return rest_points_.size(); }
  const std::vector<Vec3>& rest_points() const { return rest_points_; }
  const Mesh& baseline() const { return baseline_; }

  int layer_count() const { return int(layers_.size()); }
  const MultiResLayer* layer(int index) const;
  int active_layer() const { return active_; }
  bool set_active_layer(int index, std::string* err = nullptr);

  // Layer management (the `mesh.multires*` command family, design 47 §3).
  // `add_layer` returns the new index or -1. An empty name becomes "Layer N";
  // names are made unique with a `.N` suffix.
  int add_layer(const std::string& name = std::string(),
                std::string* err = nullptr);
  bool remove_layer(int index, std::string* err = nullptr);
  bool clear_layer(int index, std::string* err = nullptr);
  int duplicate_layer(int index, std::string* err = nullptr);
  bool rename_layer(int index, const std::string& name,
                    std::string* err = nullptr);
  bool set_opacity(int index, double opacity, std::string* err = nullptr);
  bool set_enabled(int index, bool enabled, std::string* err = nullptr);

  // Sculpt edits. `vertex` indexes rest_points().
  bool set_delta(int index, int vertex, const Vec3& delta,
                 std::string* err = nullptr);
  bool add_delta(int index, int vertex, const Vec3& delta,
                 std::string* err = nullptr);
  // Converts absolute target positions into a layer delta. The target vector
  // must be one position per evaluation vertex; other layers are not
  // subtracted, so this is a direct capture, not a re-projection.
  bool capture_delta(int index, const std::vector<Vec3>& positions,
                     std::string* err = nullptr);
  // Brush seam: smoothstep falloff over `radius` in object space, along
  // `direction` (usually the vertex normal). Returns the number of vertices
  // that received a nonzero contribution.
  int add_brush_delta(int index, const Vec3& center, double radius,
                      double strength, const Vec3& direction,
                      std::string* err = nullptr);

  // Bake a layer into the level-local `baked` accumulator, then remove it.
  bool apply_layer(int index, std::string* err = nullptr);
  // Add `source` (weighted by its opacity) into `target`, then remove source.
  bool merge_layers(int target, int source, std::string* err = nullptr);

  Vec3 displacement_at(int vertex) const;

  // Baseline triangles displaced by the stack. Builds fresh normals and a BVH;
  // the returned mesh is independent of this object.
  Mesh evaluate(std::string* err = nullptr) const;

  MultiResStats stats() const;

  // Native persistent envelope (`tetopath-multires`, version 1). Deterministic
  // JSON through the shared writer. The cage's UVs and edge/vertex crease
  // tables are part of the authored base and are carried across a round-trip.
  std::string serialize() const;
  bool deserialize(const std::string& text, std::string* err = nullptr);

 private:
  bool rebuild(std::string* err);
  bool require_layer(int index, std::string* err) const;
  std::string unique_name(const std::string& base) const;
  void ensure_baked();

  PolyMesh cage_;
  int level_ = 0;
  Mesh baseline_;
  std::vector<Vec3> rest_points_;
  std::vector<int> corner_vertex_;  // 3 per baseline triangle
  std::vector<MultiResLayer> layers_;
  std::vector<Vec3> baked_;
  int active_ = -1;
};

}  // namespace tetopath
