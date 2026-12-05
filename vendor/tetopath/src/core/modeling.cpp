// tetopath — portable modeling tools: transforms, snapping, history.
// See include/tetopath/modeling.h and docs/design/31-modeling-tools.md.
#include "tetopath/modeling.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "tetopath/json.h"

namespace tetopath {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

double clampd(double v, double lo, double hi) {
  return std::max(lo, std::min(hi, v));
}

bool finite_vec(const Vec3& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

Vec3 degrees(Vec3 radians) {
  return radians * (180.0 / kPi);
}
Vec3 radians(Vec3 degrees_in) {
  return degrees_in * (kDeg);
}

Mat3x4 rotation_matrix(const Vec3& axis, double angle) {
  const Vec3 a = axis.normalize();
  const double c = std::cos(angle), s = std::sin(angle);
  const double t = 1.0 - c;
  const double x = a.x, y = a.y, z = a.z;
  Mat3x4 out;
  out.m[0] = t * x * x + c;
  out.m[1] = t * x * y - s * z;
  out.m[2] = t * x * z + s * y;
  out.m[4] = t * x * y + s * z;
  out.m[5] = t * y * y + c;
  out.m[6] = t * y * z - s * x;
  out.m[8] = t * x * z - s * y;
  out.m[9] = t * y * z + s * x;
  out.m[10] = t * z * z + c;
  return out;
}

Mat3x4 rotation_only(const Vec3& euler_rad) {
  return Mat3x4::from_trs({0, 0, 0}, euler_rad, {1, 1, 1});
}

Mat3x4 mul_rotation(const Mat3x4& a, const Mat3x4& b) {
  Mat3x4 out;
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      out.m[r * 4 + c] = a.m[r * 4 + 0] * b.m[0 * 4 + c] +
                         a.m[r * 4 + 1] * b.m[1 * 4 + c] +
                         a.m[r * 4 + 2] * b.m[2 * 4 + c];
    }
  }
  return out;
}

// Inverse of Mat3x4::from_trs for a pure rotation matrix (Rz * Ry * Rx).
Vec3 euler_from_rotation(const Mat3x4& m) {
  const double r20 = clampd(m.m[8], -1.0, 1.0);
  const double y = std::asin(-r20);
  double x = 0.0, z = 0.0;
  if (std::fabs(r20) < 0.999999) {
    x = std::atan2(m.m[9], m.m[10]);
    z = std::atan2(m.m[4], m.m[0]);
  } else {
    x = std::atan2(-m.m[6], m.m[5]);
    z = 0.0;
  }
  return Vec3{x, y, z};
}

bool ray_plane(const Ray& ray, const Vec3& point, const Vec3& normal,
               Vec3* out) {
  const double denom = ray.d.dot(normal);
  if (std::fabs(denom) < 1e-9) return false;
  const double t = (point - ray.o).dot(normal) / denom;
  if (!std::isfinite(t)) return false;
  if (out) *out = ray.o + ray.d * t;
  return true;
}

// Closest parameter on the line origin + t*axis to the ray.
bool ray_axis_closest(const Ray& ray, const Vec3& origin, const Vec3& axis,
                      double* t_out) {
  const Vec3 w0 = origin - ray.o;
  const double a = axis.dot(axis);
  const double b = axis.dot(ray.d);
  const double c = ray.d.dot(ray.d);
  const double d = axis.dot(w0);
  const double e = ray.d.dot(w0);
  const double denom = a * c - b * b;
  if (std::fabs(denom) < 1e-9) return false;
  const double t = (b * e - c * d) / denom;
  if (!std::isfinite(t)) return false;
  if (t_out) *t_out = t;
  return true;
}

Vec3 snap_value(const Vec3& v, double grid) {
  if (!(grid > 0.0)) return v;
  return {std::round(v.x / grid) * grid, std::round(v.y / grid) * grid,
          std::round(v.z / grid) * grid};
}

std::string lower_ascii(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  return s;
}

// ── JSON helpers (same shape as the navigation preferences) ────────────────
json::ValuePtr jnum(double v) {
  auto x = std::make_shared<json::Value>();
  x->kind = json::Value::kNumber;
  x->num = v;
  return x;
}
json::ValuePtr jbool(bool v) {
  auto x = std::make_shared<json::Value>();
  x->kind = json::Value::kBool;
  x->b = v;
  return x;
}
json::ValuePtr jstr(const std::string& v) {
  auto x = std::make_shared<json::Value>();
  x->kind = json::Value::kString;
  x->str = v;
  return x;
}
json::ValuePtr jobj() {
  auto x = std::make_shared<json::Value>();
  x->kind = json::Value::kObject;
  return x;
}
void put(json::Value* o, const std::string& key, json::ValuePtr v) {
  o->obj.emplace_back(key, std::move(v));
}
double num_or(const json::Value& o, const std::string& key, double def) {
  const auto v = o.at(key);
  return v && v->kind == json::Value::kNumber ? v->num : def;
}
bool bool_or(const json::Value& o, const std::string& key, bool def) {
  const auto v = o.at(key);
  return v && v->kind == json::Value::kBool ? v->b : def;
}
std::string str_or(const json::Value& o, const std::string& key,
                   const std::string& def) {
  const auto v = o.at(key);
  return v && v->kind == json::Value::kString ? v->str : def;
}

}  // namespace

// ── catalog ids ────────────────────────────────────────────────────────────

const char* transform_mode_id(TransformMode mode) {
  switch (mode) {
    case TransformMode::kMove: return "move";
    case TransformMode::kRotate: return "rotate";
    case TransformMode::kScale: return "scale";
    default: return "none";
  }
}
const char* transform_mode_label(TransformMode mode) {
  switch (mode) {
    case TransformMode::kMove: return "Move";
    case TransformMode::kRotate: return "Rotate";
    case TransformMode::kScale: return "Scale";
    default: return "Select";
  }
}
TransformMode transform_mode_from_id(const std::string& id) {
  if (id == "move") return TransformMode::kMove;
  if (id == "rotate") return TransformMode::kRotate;
  if (id == "scale") return TransformMode::kScale;
  return TransformMode::kNone;
}
const char* transform_axis_id(TransformAxis axis) {
  switch (axis) {
    case TransformAxis::kX: return "x";
    case TransformAxis::kY: return "y";
    case TransformAxis::kZ: return "z";
    case TransformAxis::kXY: return "xy";
    case TransformAxis::kYZ: return "yz";
    case TransformAxis::kXZ: return "xz";
    case TransformAxis::kView: return "view";
    default: return "none";
  }
}
const char* transform_axis_label(TransformAxis axis) {
  switch (axis) {
    case TransformAxis::kX: return "X";
    case TransformAxis::kY: return "Y";
    case TransformAxis::kZ: return "Z";
    case TransformAxis::kXY: return "XY";
    case TransformAxis::kYZ: return "YZ";
    case TransformAxis::kXZ: return "XZ";
    case TransformAxis::kView: return "View";
    default: return "Free";
  }
}
TransformAxis transform_axis_from_id(const std::string& id) {
  if (id == "x") return TransformAxis::kX;
  if (id == "y") return TransformAxis::kY;
  if (id == "z") return TransformAxis::kZ;
  if (id == "xy") return TransformAxis::kXY;
  if (id == "yz") return TransformAxis::kYZ;
  if (id == "xz") return TransformAxis::kXZ;
  if (id == "view") return TransformAxis::kView;
  return TransformAxis::kNone;
}

// ── settings persistence ───────────────────────────────────────────────────

ModelingSettings ModelingSettings::defaults() { return ModelingSettings{}; }

std::string serialize_modeling_settings(const ModelingSettings& s) {
  auto root = jobj();
  put(root.get(), "version", jnum(1));
  put(root.get(), "selection_mode", jstr(selection_mode_id(s.selection_mode)));
  put(root.get(), "snap_enabled", jbool(s.snap_enabled));
  put(root.get(), "snap_targets", jnum(double(s.snap_targets)));
  put(root.get(), "grid_size", jnum(s.grid_size));
  put(root.get(), "angle_increment_deg", jnum(s.angle_increment_deg));
  put(root.get(), "scale_increment", jnum(s.scale_increment));
  put(root.get(), "focus_distance", jnum(s.focus_distance));
  put(root.get(), "min_focus_distance", jnum(s.min_focus_distance));
  put(root.get(), "align_surface_normal", jbool(s.align_surface_normal));
  put(root.get(), "snap_align_normal", jbool(s.snap_align_normal));
  put(root.get(), "show_pivot_marker", jbool(s.show_pivot_marker));
  put(root.get(), "pivot_persist", jbool(s.pivot_persist));
  put(root.get(), "move_key", jstr(s.move_key));
  put(root.get(), "rotate_key", jstr(s.rotate_key));
  put(root.get(), "scale_key", jstr(s.scale_key));
  return json::dump(*root, 2);
}

bool parse_modeling_settings(const std::string& text, ModelingSettings* out,
                             std::string* err) {
  if (!out) return false;
  std::string parse_err;
  json::ValuePtr root = json::parse(text, &parse_err);
  if (!root || root->kind != json::Value::kObject) {
    if (err) *err = parse_err.empty() ? "modeling preferences are not an object"
                                      : parse_err;
    return false;
  }
  ModelingSettings s = ModelingSettings::defaults();
  s.selection_mode =
      selection_mode_from_id(str_or(*root, "selection_mode", "object"));
  s.snap_enabled = bool_or(*root, "snap_enabled", s.snap_enabled);
  s.snap_targets =
      unsigned(std::max(0.0, num_or(*root, "snap_targets", s.snap_targets)));
  s.grid_size = clampd(num_or(*root, "grid_size", s.grid_size), 1e-4, 1000.0);
  s.angle_increment_deg = clampd(
      num_or(*root, "angle_increment_deg", s.angle_increment_deg), 0.1, 180.0);
  s.scale_increment =
      clampd(num_or(*root, "scale_increment", s.scale_increment), 1e-4, 100.0);
  s.focus_distance =
      clampd(num_or(*root, "focus_distance", s.focus_distance), 0.0, 1e6);
  s.min_focus_distance = clampd(
      num_or(*root, "min_focus_distance", s.min_focus_distance), 1e-4, 1e6);
  if (s.focus_distance > 0.0 && s.focus_distance < s.min_focus_distance)
    s.focus_distance = s.min_focus_distance;
  s.align_surface_normal =
      bool_or(*root, "align_surface_normal", s.align_surface_normal);
  s.snap_align_normal =
      bool_or(*root, "snap_align_normal", s.snap_align_normal);
  s.show_pivot_marker =
      bool_or(*root, "show_pivot_marker", s.show_pivot_marker);
  s.pivot_persist = bool_or(*root, "pivot_persist", s.pivot_persist);
  s.move_key = lower_ascii(str_or(*root, "move_key", s.move_key));
  s.rotate_key = lower_ascii(str_or(*root, "rotate_key", s.rotate_key));
  s.scale_key = lower_ascii(str_or(*root, "scale_key", s.scale_key));
  *out = s;
  return true;
}

// ── object transform channels ──────────────────────────────────────────────

bool read_object_transform(const Scene& scene, uint64_t id,
                           ObjectTransform* out) {
  if (!out) return false;
  const Item* item = scene.get(id);
  if (!item) return false;
  ObjectTransform t;
  t.type = item->type;
  if (item->type == "MeshRef") {
    t.movable = t.rotatable = t.scalable = true;
    t.position = scene.eval_vec3(*item, "position", {0, 0, 0});
    t.scale = scene.eval_vec3(*item, "scale", {1, 1, 1});
    const Link* rot_link = scene.link_into({item->id, "rotation"});
    if (!rot_link) {
      if (const Channel* c = item->find("rotation")) {
        if (c->type == Channel::kVec3) t.rotation_deg = c->v;
        else if (c->type == Channel::kFloat || c->type == Channel::kPercent)
          t.rotation_deg = {0, c->f, 0};
      }
    } else {
      // A linked rotation is still readable but not writable; the transform
      // session checks the link before accepting the target.
      t.rotation_deg = scene.eval_vec3(*item, "rotation", {0, 0, 0});
      t.rotatable = false;
    }
  } else if (item->type == "Sphere") {
    t.movable = true;
    t.position = scene.eval_vec3(*item, "center", {0, 1, 0});
  } else if (item->type == "Plane") {
    t.movable = true;
    t.position = {0, scene.eval_float(*item, "y", 0.0), 0};
  } else {
    return false;
  }
  *out = t;
  return true;
}

bool write_object_transform(Scene* scene, uint64_t id,
                            const ObjectTransform& t) {
  if (!scene) return false;
  Item* item = scene->get(id);
  if (!item) return false;
  if (item->type == "MeshRef") {
    if (scene->link_into({item->id, "rotation"})) return false;
    Channel& position = item->channel("position");
    position.type = Channel::kVec3;
    position.v = t.position;
    Channel& rotation = item->channel("rotation");
    rotation.type = Channel::kVec3;
    rotation.v = t.rotation_deg;
    Channel& scale = item->channel("scale");
    scale.type = Channel::kVec3;
    scale.v = t.scale;
    return true;
  }
  if (item->type == "Sphere") {
    Channel& center = item->channel("center");
    center.type = Channel::kVec3;
    center.v = t.position;
    return true;
  }
  if (item->type == "Plane") {
    Channel& y = item->channel("y");
    y.type = Channel::kFloat;
    y.f = t.position.y;
    return true;
  }
  return false;
}

// ── transform session ──────────────────────────────────────────────────────

bool TransformSession::compute_axis_frame(const ViewCamera& camera,
                                          double aspect) {
  (void)aspect;
  switch (axis_) {
    case TransformAxis::kX: axis_world_ = {1, 0, 0}; plane_normal_ = {1, 0, 0}; break;
    case TransformAxis::kY: axis_world_ = {0, 1, 0}; plane_normal_ = {0, 1, 0}; break;
    case TransformAxis::kZ: axis_world_ = {0, 0, 1}; plane_normal_ = {0, 0, 1}; break;
    case TransformAxis::kXY: axis_world_ = {0, 0, 1}; plane_normal_ = {0, 0, 1}; break;
    case TransformAxis::kYZ: axis_world_ = {1, 0, 0}; plane_normal_ = {1, 0, 0}; break;
    case TransformAxis::kXZ: axis_world_ = {0, 1, 0}; plane_normal_ = {0, 1, 0}; break;
    case TransformAxis::kView:
    case TransformAxis::kNone:
    default: {
      Vec3 fwd;
      if (!camera.basis(&fwd, nullptr, nullptr)) return false;
      axis_world_ = fwd;
      plane_normal_ = fwd;
      break;
    }
  }
  return true;
}

bool TransformSession::begin(Scene* scene, const ViewportGeometry& geometry,
                             const std::vector<uint64_t>& selection,
                             TransformMode mode, TransformAxis axis,
                             const ViewCamera& camera, double aspect, double u,
                             double v, const ModelingSettings& settings) {
  if (!scene || mode == TransformMode::kNone) return false;
  active_ = false;
  moved_ = false;
  mode_ = mode;
  axis_ = axis;
  settings_ = settings;
  camera_ = camera;
  aspect_ = aspect > 0.0 ? aspect : 1.0;
  down_u_ = last_u_ = u;
  down_v_ = last_v_ = v;
  targets_.clear();
  readout_ = TransformReadout{};
  readout_.mode = mode;
  readout_.axis = axis;
  snap_ = SnapIndicator{};
  drag_angle_accum_ = 0.0;
  drag_last_raw_angle_ = 0.0;

  for (uint64_t id : selection) {
    ObjectTransform t;
    if (!read_object_transform(*scene, id, &t)) continue;
    if (mode == TransformMode::kMove && !t.movable) continue;
    if (mode == TransformMode::kRotate && !t.rotatable) continue;
    if (mode == TransformMode::kScale && !t.scalable) continue;
    TransformTargetState state;
    state.id = id;
    state.original = t;
    targets_.push_back(state);
  }
  if (targets_.empty()) return false;

  if (targets_.size() == 1) {
    pivot_ = targets_.front().original.position;
  } else if (!geometry.bounds_for(selection, &pivot_, nullptr)) {
    Vec3 sum;
    for (const TransformTargetState& t : targets_) sum = sum + t.original.position;
    pivot_ = sum * (1.0 / double(targets_.size()));
  }
  if (!finite_vec(pivot_)) return false;
  if (!compute_axis_frame(camera, aspect_)) return false;

  const Ray ray = camera.ray(u, v, aspect_);
  switch (mode_) {
    case TransformMode::kMove: {
      if (axis_ == TransformAxis::kX || axis_ == TransformAxis::kY ||
          axis_ == TransformAxis::kZ) {
        double t = 0.0;
        if (!ray_axis_closest(ray, pivot_, axis_world_, &t)) return false;
        drag_start_point_ = pivot_ + axis_world_ * t;
      } else {
        if (!ray_plane(ray, pivot_, plane_normal_, &drag_start_point_))
          return false;
      }
      break;
    }
    case TransformMode::kRotate: {
      // The rotation angle is the cursor's angle around the pivot's screen
      // position, not the pivot's direction from the camera (which does not
      // change while the pointer moves).
      if (!camera.project(pivot_, aspect_, &pivot_u_, &pivot_v_)) return false;
      drag_start_angle_ =
          std::atan2(v - pivot_v_, (u - pivot_u_) * aspect_);
      drag_last_raw_angle_ = drag_start_angle_;
      break;
    }
    case TransformMode::kScale: {
      Vec3 fwd, right, up;
      if (!camera.basis(&fwd, &right, &up)) return false;
      if (!camera.project(pivot_, aspect_, &pivot_u_, &pivot_v_)) return false;
      drag_start_distance_ = std::max(
          0.02, std::hypot((u - pivot_u_) * aspect_, v - pivot_v_));
      if (axis_ == TransformAxis::kX || axis_ == TransformAxis::kY ||
          axis_ == TransformAxis::kZ) {
        const Vec3 dir = axis_world_;
        const Vec3 p0 = pivot_;
        const Vec3 p1 = pivot_ + dir;
        double u0 = 0, v0 = 0, u1 = 0, v1 = 0;
        if (camera.project(p0, aspect_, &u0, &v0) &&
            camera.project(p1, aspect_, &u1, &v1)) {
          drag_scale_screen_ = Vec3{(u1 - u0) * aspect_, v1 - v0, 0};
          const double len = std::hypot(drag_scale_screen_.x,
                                        drag_scale_screen_.y);
          if (len > 1e-4)
            drag_scale_screen_ = drag_scale_screen_ * (1.0 / len);
          drag_start_scale_coord_ =
              (u - u0) * aspect_ * drag_scale_screen_.x +
              (v - v0) * drag_scale_screen_.y;
        }
      }
      (void)fwd;
      (void)right;
      (void)up;
      break;
    }
    default:
      return false;
  }
  active_ = true;
  return true;
}

bool TransformSession::find_snap(const ViewportGeometry& geometry,
                                 const ViewCamera& camera, double aspect,
                                 double u, double v, unsigned targets,
                                 const Vec3& pivot, TransformAxis axis,
                                 Vec3* point, Vec3* normal,
                                 std::string* label) const {
  const Ray ray = camera.ray(u, v, aspect);
  if (targets & kSnapVertex) {
    ComponentPick cp;
    if (geometry.pick_component(ray, SelectionMode::kVertex, &cp)) {
      if (point) *point = cp.point;
      if (normal) *normal = cp.normal;
      if (label) *label = "vertex";
      return true;
    }
  }
  if (targets & kSnapEdge) {
    ComponentPick cp;
    if (geometry.pick_component(ray, SelectionMode::kEdge, &cp)) {
      if (point) *point = cp.point;
      if (normal) *normal = cp.normal;
      if (label) *label = "edge";
      return true;
    }
  }
  if (targets & kSnapSurface) {
    ViewportPick hit;
    if (geometry.pick(ray, &hit) &&
        (hit.item_type == "MeshRef" || hit.item_type == "Sphere" ||
         hit.item_type == "Plane")) {
      if (point) *point = hit.point;
      if (normal) *normal = hit.normal;
      if (label) *label = "surface";
      return true;
    }
  }
  // Origin and pivot snapping are screen-proximity queries against a small
  // list (one entry per object), not a scene ray walk.
  auto screen_distance = [&](const Vec3& p, double* out) {
    double pu = 0.0, pv = 0.0;
    if (!camera.project(p, aspect, &pu, &pv)) return false;
    const double dx = (pu - u) * aspect;
    const double dy = pv - v;
    if (out) *out = std::hypot(dx, dy);
    return true;
  };
  if (targets & kSnapOrigin) {
    const ViewObject* best = nullptr;
    double best_d = 0.025;
    for (const ViewObject& o : geometry.objects) {
      double d = 0.0;
      if (!screen_distance(o.origin, &d)) continue;
      if (d < best_d) {
        best_d = d;
        best = &o;
      }
    }
    if (best) {
      if (point) *point = best->origin;
      if (normal) *normal = {0, 1, 0};
      if (label) *label = "origin";
      return true;
    }
  }
  if (targets & kSnapPivot) {
    double d = 0.0;
    if (screen_distance(pivot, &d) && d < 0.03) {
      if (point) *point = pivot;
      if (normal) *normal = {0, 1, 0};
      if (label) *label = "pivot";
      return true;
    }
  }
  (void)axis;
  return false;
}

bool TransformSession::apply(Scene* scene, const Vec3& delta, double angle,
                             double scale_factor, bool snapped) {
  if (!scene) return false;
  const Mat3x4 rot = rotation_matrix(axis_world_, angle);
  const Vec3 scale_axis =
      axis_ == TransformAxis::kX ? Vec3{scale_factor, 1, 1}
      : axis_ == TransformAxis::kY ? Vec3{1, scale_factor, 1}
      : axis_ == TransformAxis::kZ ? Vec3{1, 1, scale_factor}
                                   : Vec3{scale_factor, scale_factor,
                                          scale_factor};
  bool changed = false;
  for (const TransformTargetState& target : targets_) {
    ObjectTransform next = target.original;
    if (mode_ == TransformMode::kMove) {
      next.position = target.original.position + delta;
      if (target.original.type == "Plane") next.position.x = 0.0;
      if (target.original.type == "Plane") next.position.z = 0.0;
    } else if (mode_ == TransformMode::kRotate) {
      const Vec3 local = target.original.position - pivot_;
      next.position = pivot_ + rot.vector(local);
      if (target.original.rotatable) {
        const Mat3x4 old = rotation_only(radians(target.original.rotation_deg));
        next.rotation_deg = degrees(euler_from_rotation(mul_rotation(rot, old)));
      }
    } else if (mode_ == TransformMode::kScale) {
      next.position = pivot_ + (target.original.position - pivot_) * scale_axis;
      next.scale = target.original.scale * scale_axis;
    }
    if (!write_object_transform(scene, target.id, next)) continue;
    changed = true;
  }
  readout_.snapped = snapped;
  if (mode_ == TransformMode::kMove) readout_.delta = delta;
  if (mode_ == TransformMode::kRotate) {
    readout_.angle_deg = angle / kDeg;
    if (axis_ == TransformAxis::kX)
      readout_.rotation_deg = Vec3{angle / kDeg, 0, 0};
    else if (axis_ == TransformAxis::kY)
      readout_.rotation_deg = Vec3{0, angle / kDeg, 0};
    else if (axis_ == TransformAxis::kZ)
      readout_.rotation_deg = Vec3{0, 0, angle / kDeg};
    else
      readout_.rotation_deg = Vec3{0, angle / kDeg, 0};
  }
  if (mode_ == TransformMode::kScale) {
    readout_.scale_factor = scale_factor;
    readout_.scale = scale_axis;
  }
  return changed;
}

bool TransformSession::update(Scene* scene, const ViewportGeometry& geometry,
                              const ViewCamera& camera, double aspect, double u,
                              double v, bool snap_modifier,
                              const Vec3& navigation_pivot) {
  if (!active_ || !scene) return false;
  camera_ = camera;
  aspect_ = aspect > 0.0 ? aspect : 1.0;
  last_u_ = u;
  last_v_ = v;
  const bool snapping = settings_.snap_enabled || snap_modifier;
  const unsigned snap_targets = settings_.snap_targets;
  const Ray ray = camera.ray(u, v, aspect_);
  snap_ = SnapIndicator{};
  bool changed = false;

  if (mode_ == TransformMode::kMove) {
    Vec3 delta;
    bool geometry_snap = false;
    Vec3 snap_point, snap_normal;
    std::string snap_label;
    if (snapping &&
        find_snap(geometry, camera, aspect_, u, v, snap_targets, navigation_pivot,
                  axis_, &snap_point, &snap_normal, &snap_label)) {
      geometry_snap = true;
      Vec3 target_delta = snap_point - pivot_;
      if (axis_ == TransformAxis::kX || axis_ == TransformAxis::kY ||
          axis_ == TransformAxis::kZ) {
        target_delta = axis_world_ * target_delta.dot(axis_world_);
      } else if (axis_ != TransformAxis::kView && axis_ != TransformAxis::kNone) {
        target_delta = target_delta - plane_normal_ * target_delta.dot(plane_normal_);
      }
      delta = target_delta;
      snap_.visible = true;
      snap_.point = snap_point;
      snap_.normal = snap_normal;
      snap_.label = snap_label;
    } else if (axis_ == TransformAxis::kX || axis_ == TransformAxis::kY ||
               axis_ == TransformAxis::kZ) {
      double t = 0.0;
      if (ray_axis_closest(ray, pivot_, axis_world_, &t)) {
        delta = axis_world_ * (t - (drag_start_point_ - pivot_).dot(axis_world_));
      }
      if (snapping && (snap_targets & kSnapGrid) && settings_.grid_size > 0.0) {
        const Vec3 snapped = snap_value(pivot_ + delta, settings_.grid_size);
        delta = snapped - pivot_;
        snap_.visible = true;
        snap_.point = pivot_ + delta;
        snap_.normal = axis_world_;
        snap_.label = "grid";
      }
    } else {
      Vec3 current;
      if (!ray_plane(ray, pivot_, plane_normal_, &current)) return false;
      delta = current - drag_start_point_;
      if (snapping && (snap_targets & kSnapGrid) && settings_.grid_size > 0.0) {
        Vec3 snapped = snap_value(pivot_ + delta, settings_.grid_size);
        delta = snapped - pivot_;
        snap_.visible = true;
        snap_.point = pivot_ + delta;
        snap_.normal = plane_normal_;
        snap_.label = "grid";
      }
    }
    if (!finite_vec(delta)) return false;
    changed = apply(scene, delta, 0.0, 1.0, snap_.visible);
    readout_.translation = pivot_ + delta;
    // Optional surface-normal alignment for a single object.
    if (geometry_snap && settings_.snap_align_normal && targets_.size() == 1 &&
        targets_.front().original.type == "MeshRef") {
      ObjectTransform current;
      if (read_object_transform(*scene, targets_.front().id, &current)) {
        const Vec3 from{0, 1, 0};
        const Vec3 to = snap_.normal.normalize();
        const double c = clampd(from.dot(to), -1.0, 1.0);
        if (c < 0.999999) {
          Vec3 axis = cross(from, to);
          if (axis.len() < 1e-9) axis = {1, 0, 0};
          Mat3x4 align = rotation_matrix(axis, std::acos(c));
          const Mat3x4 old = rotation_only(radians(current.rotation_deg));
          current.rotation_deg = degrees(euler_from_rotation(mul_rotation(align, old)));
          write_object_transform(scene, targets_.front().id, current);
        }
      }
    }
  } else if (mode_ == TransformMode::kRotate) {
    double pu = 0.5, pv = 0.5;
    if (!camera.project(pivot_, aspect_, &pu, &pv)) return false;
    const double raw = std::atan2(v - pv, (u - pu) * aspect_);
    const double delta_angle =
        std::remainder(raw - drag_last_raw_angle_, 2.0 * kPi);
    drag_angle_accum_ += delta_angle;
    drag_last_raw_angle_ = raw;
    double angle = drag_angle_accum_;
    if (snapping && settings_.angle_increment_deg > 0.0) {
      const double inc = settings_.angle_increment_deg * kDeg;
      angle = std::round(angle / inc) * inc;
      snap_.visible = true;
      snap_.point = pivot_;
      snap_.normal = axis_world_;
      snap_.label = "angle";
      readout_.snapped = true;
    }
    changed = apply(scene, {0, 0, 0}, angle, 1.0, snap_.visible);
  } else if (mode_ == TransformMode::kScale) {
    double factor = 1.0;
    if (axis_ == TransformAxis::kX || axis_ == TransformAxis::kY ||
        axis_ == TransformAxis::kZ) {
      double u0 = 0, v0 = 0;
      if (camera.project(pivot_, aspect_, &u0, &v0)) {
        const double coord = (u - u0) * aspect_ * drag_scale_screen_.x +
                             (v - v0) * drag_scale_screen_.y;
        factor = 1.0 + (coord - drag_start_scale_coord_) * 2.5;
      }
    } else {
      const double dist =
          std::hypot((u - pivot_u_) * aspect_, v - pivot_v_);
      factor = dist / std::max(0.02, drag_start_distance_);
    }
    factor = std::max(0.001, std::min(1000.0, factor));
    if (snapping && settings_.scale_increment > 0.0) {
      const double inc = settings_.scale_increment;
      factor = std::max(inc, std::round(factor / inc) * inc);
      snap_.visible = true;
      snap_.point = pivot_;
      snap_.normal = {1, 0, 0};
      snap_.label = "scale";
      readout_.snapped = true;
    }
    changed = apply(scene, {0, 0, 0}, 0.0, factor, snap_.visible);
  }

  if (changed) moved_ = true;
  readout_.mode = mode_;
  readout_.axis = axis_;
  return changed;
}

bool TransformSession::cancel(Scene* scene) {
  if (!active_) return false;
  bool restored = false;
  for (const TransformTargetState& target : targets_)
    restored |= write_object_transform(scene, target.id, target.original);
  active_ = false;
  snap_ = SnapIndicator{};
  return restored;
}

bool TransformSession::confirm(Scene* scene) {
  (void)scene;
  if (!active_) return false;
  active_ = false;
  snap_ = SnapIndicator{};
  return moved_;
}

// ── modeling history ───────────────────────────────────────────────────────

ModelingHistory::ModelingHistory(const Scene* scene) {
  if (scene) reset(*scene);
}

void ModelingHistory::reset(const Scene& scene) {
  stack_.clear();
  stack_.push_back(clone_scene(scene));
  index_ = 0;
}

void ModelingHistory::set_limit(size_t limit) {
  limit_ = std::max<size_t>(2, limit);
  while (stack_.size() > limit_) {
    stack_.erase(stack_.begin());
    if (index_ > 0) --index_;
  }
}

bool ModelingHistory::record(const Scene& scene) {
  if (stack_.empty()) {
    reset(scene);
    return true;
  }
  const std::string text = scene.dump_to_text();
  if (index_ < stack_.size() && stack_[index_].dump_to_text() == text)
    return false;
  stack_.erase(stack_.begin() + std::ptrdiff_t(index_ + 1), stack_.end());
  stack_.push_back(clone_scene(scene));
  index_ = stack_.size() - 1;
  if (stack_.size() > limit_) {
    stack_.erase(stack_.begin());
    --index_;
  }
  return true;
}

bool ModelingHistory::undo(Scene* scene) {
  if (!scene || stack_.empty()) return false;
  const std::string now = scene->dump_to_text();
  if (stack_[index_].dump_to_text() != now) {
    stack_.erase(stack_.begin() + std::ptrdiff_t(index_ + 1), stack_.end());
    stack_.push_back(clone_scene(*scene));
    if (stack_.size() > limit_) stack_.erase(stack_.begin());
    index_ = stack_.size() - 1;
  }
  if (index_ == 0) return false;
  *scene = clone_scene(stack_[index_ - 1]);
  --index_;
  return true;
}

bool ModelingHistory::redo(Scene* scene) {
  if (!scene || stack_.empty() || index_ + 1 >= stack_.size()) return false;
  *scene = clone_scene(stack_[index_ + 1]);
  ++index_;
  return true;
}

}  // namespace tetopath
