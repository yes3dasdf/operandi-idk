// tetopath — 3D viewport navigation (docs/design/27-viewport-navigation.md).
//
// This is the portable half of the navigation system: camera math, virtual
// trackball, pivot/framing, picking, the configurable input map, and the
// persisted preference model. Cocoa only converts NSEvents into these values;
// every binding decision and every camera change happens here.
//
// The view camera is transient view state. It rides to the renderer through
// CameraOverride and never writes the document unless the user explicitly asks
// to apply the view to the production render camera.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "tetopath/camera_override.h"
#include "tetopath/plan.h"
#include "tetopath/scene.h"

namespace tetopath {

enum class NavAction {
  kNone = 0,
  kTrackball,       // free virtual-trackball rotation
  kPan,             // image-plane pan
  kZoomDrag,        // cursor-centred dolly drag
  kRoll,            // bank around the viewing axis
  kInertialRotate,  // trackball with release momentum
  kWheelZoom,       // wheel / pinch zoom
  kFrameAll,
  kFrameSelected,
  kCenterCursor,    // centre view on the point under the cursor
  kZoomIn,
  kZoomOut,
  kRestoreHorizon,
  kToggleSpin,
  kToggleProjection,
  kResetView,
  kApplyView,
};

enum class NavInputKind { kMouseDrag, kWheel, kPreciseScroll, kKey };
enum class NavMouseButton { kNone = 0, kLeft, kMiddle, kRight };

enum NavModifierBits : unsigned {
  kNavShift = 1u << 0,
  kNavOption = 1u << 1,
  kNavControl = 1u << 2,
  kNavCommand = 1u << 3,
};

struct NavBinding {
  NavAction action = NavAction::kNone;
  NavInputKind kind = NavInputKind::kKey;
  NavMouseButton button = NavMouseButton::kNone;
  unsigned modifiers = 0;
  std::string key;  // canonical lowercase character for kKey
};

// All navigation preferences, persisted as JSON under Application Support by
// the AppKit seam. Speed values are multipliers around 1.0.
struct NavigationSettings {
  double pan_speed = 1.0;
  double zoom_speed = 1.0;
  double trackball_sensitivity = 1.0;
  double inertia = 0.35;       // 0 = no continuation, 1 = full release velocity
  double damping = 6.0;        // exponential decay per second
  double spin_speed = 0.55;    // radians/second for continuous spin
  double min_distance = 0.05;
  double max_distance = 10000.0;
  bool inverted_zoom = false;
  bool cursor_centered_zoom = true;
  bool horizon_lock = false;       // optional; trackball itself never forces it
  bool orbit_around_selection = true;
  bool trackball_inertia = false;  // Option+RMB always uses inertia
  bool spin_enabled = false;
  std::vector<NavBinding> bindings;

  static NavigationSettings defaults();
};

std::string serialize_navigation_settings(const NavigationSettings& settings);
bool parse_navigation_settings(const std::string& text,
                               NavigationSettings* out, std::string* err);

const char* nav_action_id(NavAction action);
const char* nav_action_label(NavAction action);
NavAction nav_action_from_id(const std::string& id);
const char* nav_input_kind_id(NavInputKind kind);
NavInputKind nav_input_kind_from_id(const std::string& id);
const char* nav_button_id(NavMouseButton button);
NavMouseButton nav_button_from_id(const std::string& id);

std::string nav_modifiers_text(unsigned modifiers);
bool nav_modifiers_parse(const std::string& text, unsigned* out);

// The dedicated input-mapping layer. Bindings match modifiers exactly, so
// Option+RMB (inertia) and Option+Shift+RMB (roll alternative) cannot collide.
class NavInputMap {
 public:
  explicit NavInputMap(const NavigationSettings& settings) : settings_(&settings) {}
  void set_settings(const NavigationSettings& settings) { settings_ = &settings; }

  NavAction mouse_action(NavMouseButton button, unsigned modifiers) const;
  NavAction wheel_action(unsigned modifiers, bool precise) const;
  NavAction key_action(const std::string& key, unsigned modifiers) const;
  const NavBinding* binding_for(NavAction action, NavInputKind kind) const;

 private:
  const NavigationSettings* settings_ = nullptr;
};

struct ViewCamera {
  Vec3 position{0, 1.2, 4.5};
  Vec3 target{0, 0.5, 0};
  Vec3 up{0, 1, 0};
  bool ortho = false;
  double fov = 39.0;          // vertical degrees
  double ortho_width = 5.0;   // world units across the image width

  bool basis(Vec3* fwd, Vec3* right, Vec3* up_out) const;
  double half_height_tangent() const;
  CameraOverride override() const;

  // u/v are [0,1] with v increasing upward (image convention).
  Ray ray(double u, double v, double aspect) const;
  bool project(const Vec3& point, double aspect, double* u, double* v,
               double* depth = nullptr) const;

  // Reads the selected document Camera (focal length converted with `aspect`).
  bool set_from_scene(const Scene& scene, double aspect);
  // Writes position/target/up/projection/orthoWidth through CameraForm.
  bool apply_to_scene(Scene* scene, std::string* err) const;
};

struct ViewObject {
  uint64_t id = 0;
  std::string name;
  std::string type;
  bool bounded = false;
  Vec3 lo, hi;
  Vec3 center;
  Vec3 origin;  // object placement pivot (mesh translation, sphere centre)
  double radius = 0.0;
};

struct ViewportPick {
  bool hit = false;
  Vec3 point;
  Vec3 normal{0, 1, 0};
  uint64_t item_id = 0;
  double distance = 0.0;
  std::string item_type;
  std::string item_name;
  int mesh_index = -1;  // index into ViewportGeometry::meshes
  int tri_index = -1;   // triangle inside that mesh
};

// ── component selection (docs/design/31-modeling-tools.md) ─────────────────
//
// The mesh contract is triangles, so the viewport exposes welded vertices,
// triangle edges, and triangle faces. "Polygon" selection is face selection on
// the baked triangles; the imported n-gon cage is not present after baking, so
// no separate polygon mode is invented.
enum class SelectionMode : int {
  kObject = 0,
  kVertex = 1,
  kEdge = 2,
  kFace = 3,
};

const char* selection_mode_id(SelectionMode mode);
const char* selection_mode_label(SelectionMode mode);
SelectionMode selection_mode_from_id(const std::string& id);

struct ComponentSelection {
  SelectionMode mode = SelectionMode::kObject;
  uint64_t item_id = 0;
  int component = -1;
};

struct MeshComponentEdge {
  int a = 0;
  int b = 0;
};

struct MeshComponentFace {
  int a = 0;
  int b = 0;
  int c = 0;
  int tri = 0;
};

struct MeshComponents {
  uint64_t item_id = 0;
  std::string name;
  std::vector<Vec3> vertices;             // welded by exact baked position
  std::vector<MeshComponentEdge> edges;   // unique undirected edge
  std::vector<MeshComponentFace> faces;   // one per baked triangle
  std::vector<int> tri_vertices;          // 3 welded vertex ids per triangle
  std::vector<int> tri_edges;             // 3 edge ids per triangle
};

struct ComponentPick {
  bool hit = false;
  SelectionMode mode = SelectionMode::kObject;
  uint64_t item_id = 0;
  int mesh_index = -1;
  int component = -1;
  Vec3 point;
  Vec3 normal{0, 1, 0};
  double distance = 0.0;
};

// A renderer-faithful geometry snapshot: built from the same EnginePlan the
// CPU and Metal paths consume, so picks and framing include subdivision,
// displacement, and baked mesh transforms.
struct ViewportGeometry {
  std::vector<ViewObject> objects;
  PlanSphere sphere;
  bool has_sphere = false;
  std::vector<PlanPlane> planes;
  std::vector<PlanMesh> meshes;

  bool build(const Scene& scene, const std::string& base_dir,
             std::string* err = nullptr,
             const CameraOverride* view = nullptr);
  bool pick(const Ray& ray, ViewportPick* out) const;

  // Component topology is derived lazily from the baked world-space triangles:
  // vertices are welded by position and edges are shared between adjacent
  // triangles. This is built once per geometry snapshot, never per mouse move.
  const std::vector<MeshComponents>& component_meshes() const;
  bool pick_component(const Ray& ray, SelectionMode mode,
                      ComponentPick* out) const;
  bool component_center(const std::vector<ComponentSelection>& selection,
                        Vec3* center) const;
  bool component_bounds(const std::vector<ComponentSelection>& selection,
                        Vec3* center, double* radius) const;

  bool bounds_for(const std::vector<uint64_t>& ids, Vec3* center,
                  double* radius) const;
  bool bounds_all(Vec3* center, double* radius) const;
  const ViewObject* object(uint64_t id) const;
  bool empty() const { return objects.empty(); }

 private:
  mutable std::vector<MeshComponents> components_;
  mutable bool components_built_ = false;
};

enum class StandardView {
  kFront,
  kBack,
  kLeft,
  kRight,
  kTop,
  kBottom,
  kIsometric,
};

// Stateful viewport session. One instance can serve every 3D view because all
// math is driven by the aspect and the current render-camera snapshot.
class ViewportSession {
 public:
  ViewportSession();

  NavigationSettings& settings() { return settings_; }
  const NavigationSettings& settings() const { return settings_; }
  void set_settings(const NavigationSettings& settings);

  const ViewCamera& camera() const { return camera_; }
  // Explicit replacement, used by tests and by the AppKit seam when a
  // preference or external edit needs to reseed the transient view.
  void set_camera(const ViewCamera& camera) {
    camera_ = camera;
    free_view_ = true;
  }
  bool free_view() const { return free_view_; }
  bool navigating() const { return drag_.active; }
  NavAction active_action() const { return drag_.action; }
  bool drag_moved() const { return drag_.moved; }
  bool spin_enabled() const { return settings_.spin_enabled; }

  void set_viewport(double width, double height, double aspect);
  double aspect() const { return aspect_; }

  // Syncs the locked view camera from the document and refreshes the geometry
  // snapshot when geometry items change. Cheap when nothing changed.
  void refresh(const Scene& scene, const std::string& base_dir, bool force = false);
  const ViewportGeometry& geometry() const { return geometry_; }

  // Render-camera <-> view camera.
  bool reset_view(const Scene& scene);  // lock to the document camera
  bool apply_view(Scene* scene, std::string* err) const;

  // Selection / pivot.
  const std::vector<uint64_t>& selection() const { return selection_; }
  void set_selection(std::vector<uint64_t> ids);
  bool is_selected(uint64_t id) const;
  bool pick_at(double u, double v, ViewportPick* out) const;
  bool select_at(double u, double v, bool toggle);
  bool set_pivot_at(double u, double v);

  // Component modes. The object id remains selected while components are
  // picked so focus/frame can still resolve the owning mesh.
  SelectionMode selection_mode() const { return selection_mode_; }
  void set_selection_mode(SelectionMode mode);
  const std::vector<ComponentSelection>& component_selection() const {
    return components_;
  }
  void set_component_selection(std::vector<ComponentSelection> selection);
  void clear_component_selection();
  bool pick_component_at(double u, double v, ComponentPick* out) const;
  bool select_component_at(double u, double v, bool toggle);
  bool has_component_selection() const { return !components_.empty(); }
  bool component_center(Vec3* center) const;
  bool selection_center(Vec3* center) const;

  void clear_pivot();
  bool has_explicit_pivot() const { return explicit_pivot_.has_value; }
  Vec3 pivot() const;
  Vec3 active_pivot() const { return drag_.pivot; }

  // Surface focus. `surface_at` is a strict ray/mesh query: it never falls back
  // to the view-plane point, so a miss leaves the pivot untouched.
  bool surface_at(double u, double v, ViewportPick* out) const;
  bool set_pivot_from_surface(double u, double v, ViewportPick* out = nullptr);
  // Moves the pivot to the current component selection (or object bounds), but
  // leaves the camera exactly where it is.
  bool focus_selection();
  // Moves the eye to `distance` along the current view direction while keeping
  // the orientation and target. This is the optional "move closer" command.
  bool approach_pivot(double distance, double min_distance);
  bool align_view_to_surface(double u, double v, double distance,
                             double min_distance);

  // Drag lifecycle. Coordinates are normalised viewport u/v.
  bool begin_navigation(NavAction action, double u, double v);
  bool drag_navigation(double u, double v, double dt);
  void end_navigation();
  bool advance(double dt);

  // Wheel / trackpad.
  bool wheel_zoom(double delta, double u, double v);
  bool pan_by(double dx_pixels, double dy_pixels);
  bool zoom_by_steps(double steps, double u, double v);

  // Commands.
  bool frame_all();
  bool frame_selected();
  bool center_under_cursor(double u, double v);
  bool restore_horizon();
  bool set_standard_view(StandardView view);
  bool toggle_projection();
  bool toggle_spin();
  bool zoom_step(int direction);  // +1 = in, -1 = out

 private:
  struct Drag {
    bool active = false;
    bool moved = false;
    NavAction action = NavAction::kNone;
    double down_u = 0, down_v = 0;
    double last_u = 0, last_v = 0;
    Vec3 pivot{0, 0, 0};
    Vec3 last_sphere{0, 0, 1};
    Vec3 angular_axis{0, 1, 0};
    double angular_speed = 0.0;  // radians/second at release
    bool force_inertia = false;
  };

  bool begin_drag(NavAction action, double u, double v);
  Vec3 sphere_point(double u, double v) const;
  Vec3 screen_axis_to_world(const Vec3& axis) const;
  bool rotate_around(const Vec3& pivot, const Vec3& axis, double angle);
  bool rotate_view(const Vec3& pivot, const Vec3& axis, double angle);
  bool dolly(double factor, const Vec3& pivot);
  bool fit_bounds(const Vec3& center, double radius);
  Vec3 pivot_for_navigation(double u, double v) const;
  bool cursor_point(double u, double v, Vec3* point) const;
  bool selection_bounds(Vec3* center, double* radius) const;
  void filter_selection();
  uint64_t geometry_signature() const { return geometry_signature_; }

  NavigationSettings settings_;
  ViewCamera camera_;
  ViewportGeometry geometry_;
  uint64_t geometry_signature_ = 0;
  std::vector<uint64_t> selection_;
  SelectionMode selection_mode_ = SelectionMode::kObject;
  std::vector<ComponentSelection> components_;
  struct OptionalPoint {
    bool has_value = false;
    Vec3 value;
  } explicit_pivot_;
  double width_ = 800.0;
  double height_ = 600.0;
  double aspect_ = 4.0 / 3.0;
  bool free_view_ = false;
  Drag drag_;

  // Release / command momentum.
  bool inertia_active_ = false;
  Vec3 inertia_axis_{0, 1, 0};
  double inertia_speed_ = 0.0;
  Vec3 inertia_pivot_{0, 0, 0};
  double zoom_pending_log_ = 0.0;
  Vec3 zoom_pending_pivot_{0, 0, 0};
};

}  // namespace tetopath
