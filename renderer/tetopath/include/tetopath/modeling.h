// tetopath — object modeling tools: transform modes, snapping, and history.
// (docs/design/31-modeling-tools.md)
//
// This is the portable half of the modeling interaction layer. The AppKit seam
// converts mouse positions into viewport u/v and draws the gizmos; all
// transform math, snapping, component pivots, and undo snapshots live here so
// the CLI/tests can exercise them without Cocoa.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "tetopath/scene.h"
#include "tetopath/viewport.h"

namespace tetopath {

enum class TransformMode : int {
  kNone = 0,
  kMove = 1,
  kRotate = 2,
  kScale = 3,
};

enum class TransformAxis : int {
  kNone = 0,
  kX = 1,
  kY = 2,
  kZ = 3,
  kXY = 4,
  kYZ = 5,
  kXZ = 6,
  kView = 7,
};

enum SnapTargetBits : unsigned {
  kSnapGrid = 1u << 0,
  kSnapVertex = 1u << 1,
  kSnapEdge = 1u << 2,
  kSnapSurface = 1u << 3,
  kSnapOrigin = 1u << 4,
  kSnapPivot = 1u << 5,
};

const char* transform_mode_id(TransformMode mode);
const char* transform_mode_label(TransformMode mode);
TransformMode transform_mode_from_id(const std::string& id);
const char* transform_axis_id(TransformAxis axis);
const char* transform_axis_label(TransformAxis axis);
TransformAxis transform_axis_from_id(const std::string& id);

// Persisted modeling preferences (Application Support/tetopath/modeling.json).
struct ModelingSettings {
  SelectionMode selection_mode = SelectionMode::kObject;
  bool snap_enabled = false;
  unsigned snap_targets =
      kSnapGrid | kSnapVertex | kSnapEdge | kSnapSurface;
  double grid_size = 0.25;
  double angle_increment_deg = 15.0;
  double scale_increment = 0.1;
  double focus_distance = 1.5;
  double min_focus_distance = 0.05;
  bool align_surface_normal = false;
  bool snap_align_normal = false;
  bool show_pivot_marker = true;
  bool pivot_persist = true;
  // Configurable plain-key shortcuts. Empty disables the shortcut.
  std::string move_key = "w";
  std::string rotate_key = "e";
  std::string scale_key = "r";

  static ModelingSettings defaults();
};

std::string serialize_modeling_settings(const ModelingSettings& settings);
bool parse_modeling_settings(const std::string& text, ModelingSettings* out,
                             std::string* err);

// Object placement channels. MeshRef uses position/rotation/scale; Sphere
// exposes only its centre and Plane only its height. Unsupported axes return
// an empty value rather than inventing a document channel.
struct ObjectTransform {
  std::string type;
  bool movable = false;
  bool rotatable = false;
  bool scalable = false;
  Vec3 position;
  Vec3 rotation_deg;
  Vec3 scale{1, 1, 1};
};

bool read_object_transform(const Scene& scene, uint64_t id,
                           ObjectTransform* out);
bool write_object_transform(Scene* scene, uint64_t id,
                            const ObjectTransform& transform);

// A single snap candidate found under the pointer during a transform.
struct SnapIndicator {
  bool visible = false;
  Vec3 point;
  Vec3 normal{0, 1, 0};
  std::string label;
};

struct TransformReadout {
  TransformMode mode = TransformMode::kNone;
  TransformAxis axis = TransformAxis::kNone;
  Vec3 delta;
  Vec3 translation;
  Vec3 rotation_deg;
  Vec3 scale{1, 1, 1};
  double angle_deg = 0.0;
  double scale_factor = 1.0;
  bool snapped = false;
};

// One object being transformed. `original` is captured at gesture start.
struct TransformTargetState {
  uint64_t id = 0;
  ObjectTransform original;
};

// Stateful object transform gesture. The session holds the pre-drag document
// values for cancellation and applies edits directly to the scene channels.
class TransformSession {
 public:
  bool begin(Scene* scene, const ViewportGeometry& geometry,
             const std::vector<uint64_t>& selection, TransformMode mode,
             TransformAxis axis, const ViewCamera& camera, double aspect,
             double u, double v, const ModelingSettings& settings);

  bool update(Scene* scene, const ViewportGeometry& geometry,
              const ViewCamera& camera, double aspect, double u, double v,
              bool snap_modifier, const Vec3& navigation_pivot);

  // Restores the pre-gesture channels. Returns true when a gesture was active.
  bool cancel(Scene* scene);
  // Ends a gesture. The scene already carries the preview; the caller records
  // the document history. Returns true when the transform changed anything.
  bool confirm(Scene* scene);

  bool active() const { return active_; }
  bool moved() const { return moved_; }
  TransformMode mode() const { return mode_; }
  TransformAxis axis() const { return axis_; }
  Vec3 pivot() const { return pivot_; }
  Vec3 axis_world() const { return axis_world_; }
  const std::vector<TransformTargetState>& targets() const { return targets_; }
  const TransformReadout& readout() const { return readout_; }
  const SnapIndicator& snap() const { return snap_; }

 private:
  bool compute_axis_frame(const ViewCamera& camera, double aspect);
  bool apply(Scene* scene, const Vec3& delta, double angle,
             double scale_factor, bool snapped);
  bool find_snap(const ViewportGeometry& geometry, const ViewCamera& camera,
                 double aspect, double u, double v, unsigned targets,
                 const Vec3& pivot, TransformAxis axis, Vec3* point,
                 Vec3* normal, std::string* label) const;

  bool active_ = false;
  bool moved_ = false;
  TransformMode mode_ = TransformMode::kNone;
  TransformAxis axis_ = TransformAxis::kNone;
  ModelingSettings settings_;
  ViewCamera camera_;
  double aspect_ = 1.0;
  double down_u_ = 0.5, down_v_ = 0.5;
  double last_u_ = 0.5, last_v_ = 0.5;
  Vec3 pivot_;
  Vec3 axis_world_{1, 0, 0};
  Vec3 plane_normal_{0, 1, 0};
  Vec3 drag_start_point_;
  double drag_start_angle_ = 0.0;
  double drag_start_distance_ = 1.0;
  double drag_start_scale_coord_ = 0.0;
  double drag_angle_accum_ = 0.0;
  double drag_last_raw_angle_ = 0.0;
  Vec3 drag_scale_screen_{1, 0, 0};
  double pivot_u_ = 0.5, pivot_v_ = 0.5;
  std::vector<TransformTargetState> targets_;
  TransformReadout readout_;
  SnapIndicator snap_;
};

// Snapshot history for modeling edits. Kept separate from the lighting
// history so the shell can route Undo/Redo to the most recent edit family
// without entangling the two feature areas.
class ModelingHistory {
 public:
  explicit ModelingHistory(const Scene* scene = nullptr);
  void reset(const Scene& scene);
  bool record(const Scene& scene);
  bool undo(Scene* scene);
  bool redo(Scene* scene);
  bool can_undo() const { return index_ > 0; }
  bool can_redo() const { return !stack_.empty() && index_ + 1 < stack_.size(); }
  size_t undo_depth() const { return index_; }
  size_t redo_depth() const {
    return stack_.empty() ? 0 : stack_.size() - index_ - 1;
  }
  size_t limit() const { return limit_; }
  void set_limit(size_t limit);

 private:
  std::vector<Scene> stack_;
  size_t index_ = 0;
  size_t limit_ = 64;
};

}  // namespace tetopath
