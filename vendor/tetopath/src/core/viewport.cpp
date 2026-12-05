// tetopath — portable 3D viewport navigation core.
// See docs/design/27-viewport-navigation.md.
#include "tetopath/viewport.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "tetopath/camera.h"
#include "tetopath/json.h"
#include "tetopath/mesh.h"

namespace tetopath {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
constexpr double kDragThresholdPx = 3.0;

double clampd(double v, double lo, double hi) {
  return std::max(lo, std::min(hi, v));
}

std::string lower_ascii(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  return s;
}

struct Quat {
  double w = 1, x = 0, y = 0, z = 0;
};

Quat quat_axis_angle(const Vec3& axis, double angle) {
  const Vec3 a = axis.normalize();
  const double h = angle * 0.5;
  const double s = std::sin(h);
  Quat q;
  q.w = std::cos(h);
  q.x = a.x * s;
  q.y = a.y * s;
  q.z = a.z * s;
  return q;
}

Vec3 quat_rotate(const Quat& q, const Vec3& v) {
  // v' = v + 2w(q×v) + 2 q×(q×v)
  const Vec3 u{q.x, q.y, q.z};
  const Vec3 uv = cross(u, v);
  const Vec3 uuv = cross(u, uv);
  return v + uv * (2.0 * q.w) + uuv * 2.0;
}

Quat quat_between(const Vec3& a, const Vec3& b) {
  const Vec3 aa = a.normalize();
  const Vec3 bb = b.normalize();
  const double c = clampd(aa.dot(bb), -1.0, 1.0);
  if (c > 0.9999999) return Quat{};
  Vec3 axis = cross(aa, bb);
  if (axis.len() < 1e-12) {
    // Opposite vectors: choose a stable perpendicular axis so the rotation
    // stays continuous and never produces a NaN camera basis.
    Vec3 helper{0, 1, 0};
    if (std::fabs(aa.y) > 0.9) helper = Vec3{1, 0, 0};
    axis = cross(aa, helper);
  }
  return quat_axis_angle(axis, std::acos(c));
}

bool finite_vec(const Vec3& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool basis_from(const ViewCamera& c, Vec3* fwd, Vec3* right, Vec3* up) {
  const Vec3 aim = c.target - c.position;
  if (aim.len() < 1e-9) return false;
  const Vec3 f = aim.normalize();
  Vec3 hint = c.up;
  if (hint.len() < 1e-9) hint = {0, 1, 0};
  if (std::fabs(cross(f, hint).len()) < 1e-9) {
    hint = std::fabs(f.y) > 0.9 ? Vec3{0, 0, -1} : Vec3{0, 1, 0};
    if (std::fabs(cross(f, hint).len()) < 1e-9) hint = Vec3{1, 0, 0};
  }
  const Vec3 r = cross(f, hint).normalize();
  if (fwd) *fwd = f;
  if (right) *right = r;
  if (up) *up = cross(r, f).normalize();
  return true;
}

Vec3 view_forward(const ViewCamera& c) {
  Vec3 f, r, u;
  if (basis_from(c, &f, &r, &u)) return f;
  return {0, 0, -1};
}

double distance_of(const ViewCamera& c) { return (c.target - c.position).len(); }

struct Bounds {
  bool any = false;
  Vec3 lo{0, 0, 0}, hi{0, 0, 0};
  void add(const Vec3& p) {
    if (!any) {
      lo = hi = p;
      any = true;
      return;
    }
    lo.x = std::min(lo.x, p.x);
    lo.y = std::min(lo.y, p.y);
    lo.z = std::min(lo.z, p.z);
    hi.x = std::max(hi.x, p.x);
    hi.y = std::max(hi.y, p.y);
    hi.z = std::max(hi.z, p.z);
  }
  void add_box(const Vec3& a, const Vec3& b) {
    add(a);
    add(b);
  }
  Vec3 center() const { return (lo + hi) * 0.5; }
  double radius() const { return std::max(1e-6, (hi - lo).len() * 0.5); }
};

std::vector<NavBinding> default_bindings() {
  std::vector<NavBinding> b;
  auto mouse = [&](NavAction a, NavMouseButton button, unsigned mods) {
    NavBinding n;
    n.action = a;
    n.kind = NavInputKind::kMouseDrag;
    n.button = button;
    n.modifiers = mods;
    b.push_back(n);
  };
  auto key = [&](NavAction a, const char* key_text, unsigned mods) {
    NavBinding n;
    n.action = a;
    n.kind = NavInputKind::kKey;
    n.modifiers = mods;
    n.key = key_text;
    b.push_back(n);
  };

  // The exact required macOS mapping. Option is used, never Command.
  mouse(NavAction::kTrackball, NavMouseButton::kLeft, kNavOption);
  mouse(NavAction::kPan, NavMouseButton::kLeft, kNavShift | kNavOption);
  mouse(NavAction::kZoomDrag, NavMouseButton::kLeft,
        kNavControl | kNavOption);
  mouse(NavAction::kRoll, NavMouseButton::kMiddle, kNavOption);
  // Configurable alternative for devices without a middle button.
  mouse(NavAction::kRoll, NavMouseButton::kRight,
        kNavShift | kNavOption);
  mouse(NavAction::kInertialRotate, NavMouseButton::kRight, kNavOption);

  NavBinding wheel;
  wheel.action = NavAction::kWheelZoom;
  wheel.kind = NavInputKind::kWheel;
  b.push_back(wheel);

  NavBinding precise;
  precise.action = NavAction::kPan;
  precise.kind = NavInputKind::kPreciseScroll;
  b.push_back(precise);

  key(NavAction::kFrameAll, "a", 0);
  key(NavAction::kFrameSelected, "a", kNavShift);
  key(NavAction::kCenterCursor, "g", 0);
  key(NavAction::kZoomIn, ".", 0);
  key(NavAction::kZoomOut, ",", 0);
  key(NavAction::kRestoreHorizon, "/", kNavShift);
  key(NavAction::kToggleSpin, "/", 0);
  key(NavAction::kToggleProjection, "p", 0);
  key(NavAction::kResetView, "0", 0);
  return b;
}

const char* const kActionIds[] = {
    "none",
    "trackball",
    "pan",
    "zoom_drag",
    "roll",
    "inertial_rotate",
    "wheel_zoom",
    "frame_all",
    "frame_selected",
    "center_cursor",
    "zoom_in",
    "zoom_out",
    "restore_horizon",
    "toggle_spin",
    "toggle_projection",
    "reset_view",
    "apply_view",
};

const char* const kActionLabels[] = {
    "None",
    "Free trackball (drag)",
    "Pan (drag)",
    "Zoom toward cursor (drag)",
    "Roll / bank (drag)",
    "Inertial rotate (drag)",
    "Mouse wheel zoom",
    "Frame all",
    "Frame selected",
    "Center on cursor",
    "Zoom in",
    "Zoom out",
    "Restore horizon",
    "Toggle continuous spin",
    "Toggle perspective / ortho",
    "Reset view to render camera",
    "Apply view to render camera",
};

const char* const kKindIds[] = {"mouse_drag", "wheel", "precise_scroll", "key"};
const char* const kButtonIds[] = {"none", "left", "middle", "right"};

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

uint64_t hash_mix(uint64_t h, uint64_t v) {
  h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
  return h;
}
uint64_t hash_str(uint64_t h, const std::string& s) {
  for (unsigned char c : s) h = hash_mix(h, c);
  return hash_mix(h, 0x51u);
}
uint64_t hash_double(uint64_t h, double d) {
  uint64_t bits = 0;
  static_assert(sizeof(bits) == sizeof(d), "double is 8 bytes");
  std::memcpy(&bits, &d, sizeof(bits));
  return hash_mix(h, bits);
}

// Geometry-only signature: camera/lighting edits must not reload meshes.
uint64_t scene_geometry_signature(const Scene& scene) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (const Item& item : scene.items) {
    if (item.type != "Sphere" && item.type != "Plane" &&
        item.type != "MeshRef" && item.type != "OslSdf")
      continue;
    h = hash_mix(h, item.id);
    h = hash_str(h, item.type);
    h = hash_str(h, item.name);
    for (const auto& ch : item.channels) {
      h = hash_str(h, ch.first);
      h = hash_mix(h, uint64_t(ch.second.type));
      switch (ch.second.type) {
        case Channel::kBool: h = hash_mix(h, ch.second.b ? 1 : 0); break;
        case Channel::kInt: h = hash_mix(h, uint64_t(ch.second.i)); break;
        case Channel::kFloat:
        case Channel::kPercent: h = hash_double(h, ch.second.f); break;
        case Channel::kString: h = hash_str(h, ch.second.s); break;
        case Channel::kColor:
        case Channel::kVec3:
          h = hash_double(h, ch.second.v.x);
          h = hash_double(h, ch.second.v.y);
          h = hash_double(h, ch.second.v.z);
          break;
        case Channel::kNull: break;
      }
    }
    for (const Link& link : scene.links) {
      if (link.to.id != item.id) continue;
      h = hash_mix(h, link.from.id);
      h = hash_str(h, link.from.ch);
      h = hash_str(h, link.to.ch);
    }
  }
  return h;
}

bool mesh_bounds(const Mesh& mesh, Bounds* b) {
  for (const Tri& tri : mesh.tris) {
    b->add(tri.v0);
    b->add(tri.v1);
    b->add(tri.v2);
  }
  return b->any;
}

}  // namespace

// ── settings ───────────────────────────────────────────────────────────────

NavigationSettings NavigationSettings::defaults() {
  NavigationSettings s;
  s.bindings = default_bindings();
  return s;
}

const char* nav_action_id(NavAction action) {
  const size_t i = static_cast<size_t>(action);
  return i < sizeof(kActionIds) / sizeof(kActionIds[0]) ? kActionIds[i]
                                                        : "none";
}
const char* nav_action_label(NavAction action) {
  const size_t i = static_cast<size_t>(action);
  return i < sizeof(kActionLabels) / sizeof(kActionLabels[0])
             ? kActionLabels[i]
             : "None";
}
NavAction nav_action_from_id(const std::string& id) {
  for (size_t i = 0; i < sizeof(kActionIds) / sizeof(kActionIds[0]); ++i)
    if (id == kActionIds[i]) return static_cast<NavAction>(i);
  return NavAction::kNone;
}
const char* nav_input_kind_id(NavInputKind kind) {
  const size_t i = static_cast<size_t>(kind);
  return i < 4 ? kKindIds[i] : "key";
}
NavInputKind nav_input_kind_from_id(const std::string& id) {
  for (size_t i = 0; i < 4; ++i)
    if (id == kKindIds[i]) return static_cast<NavInputKind>(i);
  return NavInputKind::kKey;
}
const char* nav_button_id(NavMouseButton button) {
  const size_t i = static_cast<size_t>(button);
  return i < 4 ? kButtonIds[i] : "none";
}
NavMouseButton nav_button_from_id(const std::string& id) {
  for (size_t i = 0; i < 4; ++i)
    if (id == kButtonIds[i]) return static_cast<NavMouseButton>(i);
  return NavMouseButton::kNone;
}

const char* selection_mode_id(SelectionMode mode) {
  switch (mode) {
    case SelectionMode::kVertex: return "vertex";
    case SelectionMode::kEdge: return "edge";
    case SelectionMode::kFace: return "face";
    default: return "object";
  }
}
const char* selection_mode_label(SelectionMode mode) {
  switch (mode) {
    case SelectionMode::kVertex: return "Vertex";
    case SelectionMode::kEdge: return "Edge";
    case SelectionMode::kFace: return "Face";
    default: return "Object";
  }
}
SelectionMode selection_mode_from_id(const std::string& id) {
  if (id == "vertex") return SelectionMode::kVertex;
  if (id == "edge") return SelectionMode::kEdge;
  if (id == "face") return SelectionMode::kFace;
  return SelectionMode::kObject;
}

std::string nav_modifiers_text(unsigned modifiers) {
  std::string out;
  auto add = [&](const char* text) {
    if (!out.empty()) out += "+";
    out += text;
  };
  if (modifiers & kNavShift) add("Shift");
  if (modifiers & kNavOption) add("Option");
  if (modifiers & kNavControl) add("Control");
  if (modifiers & kNavCommand) add("Command");
  return out.empty() ? "None" : out;
}

bool nav_modifiers_parse(const std::string& text, unsigned* out) {
  if (!out) return false;
  const std::string lower = lower_ascii(text);
  if (lower.empty() || lower == "none" || lower == "-") {
    *out = 0;
    return true;
  }
  unsigned mods = 0;
  std::string token;
  auto apply = [&](const std::string& raw) {
    std::string t = lower_ascii(raw);
    while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.erase(0, 1);
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
    if (t.empty()) return true;
    if (t == "shift" || t == "\xe2\x87\xa7") mods |= kNavShift;
    else if (t == "option" || t == "alt" || t == "\xe2\x8c\xa5") mods |= kNavOption;
    else if (t == "control" || t == "ctrl" || t == "\xe2\x8c\x83") mods |= kNavControl;
    else if (t == "command" || t == "cmd" || t == "\xe2\x8c\x98") mods |= kNavCommand;
    else return false;
    return true;
  };
  for (char c : text) {
    if (c == '+' || c == ',' || c == ' ' || c == '\t') {
      if (!apply(token)) return false;
      token.clear();
    } else {
      token.push_back(c);
    }
  }
  if (!apply(token)) return false;
  *out = mods;
  return true;
}

std::string serialize_navigation_settings(const NavigationSettings& s) {
  auto root = jobj();
  put(root.get(), "version", jnum(1));
  put(root.get(), "pan_speed", jnum(s.pan_speed));
  put(root.get(), "zoom_speed", jnum(s.zoom_speed));
  put(root.get(), "trackball_sensitivity", jnum(s.trackball_sensitivity));
  put(root.get(), "inertia", jnum(s.inertia));
  put(root.get(), "damping", jnum(s.damping));
  put(root.get(), "spin_speed", jnum(s.spin_speed));
  put(root.get(), "min_distance", jnum(s.min_distance));
  put(root.get(), "max_distance", jnum(s.max_distance));
  put(root.get(), "inverted_zoom", jbool(s.inverted_zoom));
  put(root.get(), "cursor_centered_zoom", jbool(s.cursor_centered_zoom));
  put(root.get(), "horizon_lock", jbool(s.horizon_lock));
  put(root.get(), "orbit_around_selection", jbool(s.orbit_around_selection));
  put(root.get(), "trackball_inertia", jbool(s.trackball_inertia));
  put(root.get(), "spin_enabled", jbool(s.spin_enabled));

  auto binds = std::make_shared<json::Value>();
  binds->kind = json::Value::kArray;
  for (const NavBinding& b : s.bindings) {
    auto node = jobj();
    put(node.get(), "action", jstr(nav_action_id(b.action)));
    put(node.get(), "kind", jstr(nav_input_kind_id(b.kind)));
    put(node.get(), "button", jstr(nav_button_id(b.button)));
    put(node.get(), "modifiers", jstr(nav_modifiers_text(b.modifiers)));
    put(node.get(), "key", jstr(b.key));
    binds->arr.push_back(node);
  }
  put(root.get(), "bindings", binds);
  return json::dump(*root, 2);
}

bool parse_navigation_settings(const std::string& text,
                               NavigationSettings* out, std::string* err) {
  if (!out) return false;
  std::string parse_err;
  json::ValuePtr root = json::parse(text, &parse_err);
  if (!root || root->kind != json::Value::kObject) {
    if (err) *err = parse_err.empty() ? "navigation preferences are not an object"
                                      : parse_err;
    return false;
  }
  NavigationSettings s = NavigationSettings::defaults();
  if (root->has("pan_speed"))
    s.pan_speed = clampd(num_or(*root, "pan_speed", s.pan_speed), 0.05, 50.0);
  if (root->has("zoom_speed"))
    s.zoom_speed = clampd(num_or(*root, "zoom_speed", s.zoom_speed), 0.05, 50.0);
  if (root->has("trackball_sensitivity"))
    s.trackball_sensitivity = clampd(
        num_or(*root, "trackball_sensitivity", s.trackball_sensitivity), 0.05,
        10.0);
  if (root->has("inertia"))
    s.inertia = clampd(num_or(*root, "inertia", s.inertia), 0.0, 1.0);
  if (root->has("damping"))
    s.damping = clampd(num_or(*root, "damping", s.damping), 0.1, 60.0);
  if (root->has("spin_speed"))
    s.spin_speed = clampd(num_or(*root, "spin_speed", s.spin_speed), 0.01, 10.0);
  if (root->has("min_distance"))
    s.min_distance =
        clampd(num_or(*root, "min_distance", s.min_distance), 1e-4, 1e9);
  if (root->has("max_distance"))
    s.max_distance =
        clampd(num_or(*root, "max_distance", s.max_distance), 1e-3, 1e12);
  if (s.max_distance < s.min_distance)
    std::swap(s.max_distance, s.min_distance);  // never author an empty range
  s.inverted_zoom = bool_or(*root, "inverted_zoom", s.inverted_zoom);
  s.cursor_centered_zoom =
      bool_or(*root, "cursor_centered_zoom", s.cursor_centered_zoom);
  s.horizon_lock = bool_or(*root, "horizon_lock", s.horizon_lock);
  s.orbit_around_selection =
      bool_or(*root, "orbit_around_selection", s.orbit_around_selection);
  s.trackball_inertia =
      bool_or(*root, "trackball_inertia", s.trackball_inertia);
  s.spin_enabled = bool_or(*root, "spin_enabled", s.spin_enabled);

  const auto binds = root->at("bindings");
  if (binds && binds->kind == json::Value::kArray && !binds->arr.empty()) {
    std::vector<NavBinding> parsed;
    for (const auto& node : binds->arr) {
      if (!node || node->kind != json::Value::kObject) continue;
      NavBinding b;
      b.action = nav_action_from_id(str_or(*node, "action", "none"));
      if (b.action == NavAction::kNone) continue;
      b.kind = nav_input_kind_from_id(str_or(*node, "kind", "key"));
      b.button = nav_button_from_id(str_or(*node, "button", "none"));
      b.key = lower_ascii(str_or(*node, "key", ""));
      if (!nav_modifiers_parse(str_or(*node, "modifiers", "None"),
                               &b.modifiers))
        b.modifiers = 0;
      if (b.kind == NavInputKind::kKey && b.key.empty()) continue;
      if (b.kind == NavInputKind::kMouseDrag &&
          b.button == NavMouseButton::kNone)
        continue;
      parsed.push_back(std::move(b));
    }
    if (!parsed.empty()) s.bindings = std::move(parsed);
  }
  *out = std::move(s);
  return true;
}

// ── input map ──────────────────────────────────────────────────────────────

NavAction NavInputMap::mouse_action(NavMouseButton button,
                                    unsigned modifiers) const {
  if (!settings_) return NavAction::kNone;
  for (const NavBinding& b : settings_->bindings) {
    if (b.kind != NavInputKind::kMouseDrag || b.button != button) continue;
    if (b.modifiers == modifiers) return b.action;
  }
  return NavAction::kNone;
}

NavAction NavInputMap::wheel_action(unsigned modifiers, bool precise) const {
  if (!settings_) return NavAction::kNone;
  const NavInputKind kind =
      precise ? NavInputKind::kPreciseScroll : NavInputKind::kWheel;
  for (const NavBinding& b : settings_->bindings)
    if (b.kind == kind && b.modifiers == modifiers) return b.action;
  // A modified precise scroll falls back to the mouse-wheel binding so
  // Option+two-finger scroll zooms even on a trackpad. The plain precise
  // binding above still wins, so two-finger pan keeps working.
  if (precise) {
    for (const NavBinding& b : settings_->bindings)
      if (b.kind == NavInputKind::kWheel && b.modifiers == modifiers)
        return b.action;
    for (const NavBinding& b : settings_->bindings)
      if (b.kind == NavInputKind::kWheel && b.modifiers == 0) return b.action;
  }
  return NavAction::kNone;
}

NavAction NavInputMap::key_action(const std::string& key,
                                  unsigned modifiers) const {
  if (!settings_) return NavAction::kNone;
  const std::string k = lower_ascii(key);
  for (const NavBinding& b : settings_->bindings) {
    if (b.kind != NavInputKind::kKey) continue;
    if (b.modifiers != modifiers) continue;
    if (lower_ascii(b.key) == k) return b.action;
  }
  // Shift+/ arrives as "?" on macOS; fall back to the shifted slash binding.
  if (k == "?" && (modifiers & kNavShift)) {
    for (const NavBinding& b : settings_->bindings) {
      if (b.kind != NavInputKind::kKey) continue;
      if (b.modifiers != modifiers) continue;
      if (b.key == "/") return b.action;
    }
  }
  return NavAction::kNone;
}

const NavBinding* NavInputMap::binding_for(NavAction action,
                                           NavInputKind kind) const {
  if (!settings_) return nullptr;
  for (const NavBinding& b : settings_->bindings)
    if (b.action == action && b.kind == kind) return &b;
  return nullptr;
}

// ── view camera ────────────────────────────────────────────────────────────

bool ViewCamera::basis(Vec3* fwd, Vec3* right, Vec3* up_out) const {
  return basis_from(*this, fwd, right, up_out);
}

double ViewCamera::half_height_tangent() const {
  return std::tan(clampd(fov, 0.01, 178.9) * kDeg * 0.5);
}

CameraOverride ViewCamera::override() const {
  CameraOverride o;
  o.enabled = true;
  o.position = position;
  o.target = target;
  o.up = up;
  o.ortho = ortho;
  o.fov = fov;
  o.ortho_width = ortho_width;
  return o;
}

Ray ViewCamera::ray(double u, double v, double aspect) const {
  Vec3 f, r, up;
  if (!basis_from(*this, &f, &r, &up)) {
    f = {0, 0, -1};
    r = {1, 0, 0};
    up = {0, 1, 0};
  }
  if (aspect <= 0.0) aspect = 1.0;
  const double x = u * 2.0 - 1.0;
  const double y = v * 2.0 - 1.0;
  if (ortho) {
    const double half_w = std::max(1e-6, ortho_width) * 0.5;
    const double half_h = half_w / aspect;
    Ray out;
    out.o = position + r * (x * half_w) + up * (y * half_h);
    out.d = f;
    return out;
  }
  const double t = half_height_tangent();
  Ray out;
  out.o = position;
  out.d = (f + r * (x * t * aspect) + up * (y * t)).normalize();
  return out;
}

bool ViewCamera::project(const Vec3& point, double aspect, double* u, double* v,
                         double* depth) const {
  Vec3 f, r, up;
  if (!basis_from(*this, &f, &r, &up)) return false;
  if (aspect <= 0.0) aspect = 1.0;
  const Vec3 d = point - position;
  double x = 0, y = 0, z = 0;
  if (ortho) {
    const double half_w = std::max(1e-6, ortho_width) * 0.5;
    const double half_h = half_w / aspect;
    x = d.dot(r) / half_w;
    y = d.dot(up) / half_h;
    z = d.dot(f);
  } else {
    z = d.dot(f);
    if (z <= 1e-9) return false;
    const double t = half_height_tangent();
    x = d.dot(r) / (z * t * aspect);
    y = d.dot(up) / (z * t);
  }
  if (u) *u = (x + 1.0) * 0.5;
  if (v) *v = (y + 1.0) * 0.5;
  if (depth) *depth = z;
  return true;
}

bool ViewCamera::set_from_scene(const Scene& scene, double aspect) {
  if (aspect <= 0.0) aspect = 1.0;
  const Item* kernel = scene.find_first("KernelSettings");
  const std::string selected =
      kernel ? scene.eval_string(*kernel, "camera", "") : "";
  const Item* cam = nullptr;
  if (selected.empty()) {
    cam = scene.find_first("Camera");
  } else {
    for (const Item& it : scene.items)
      if (it.type == "Camera" && it.name == selected) {
        cam = &it;
        break;
      }
  }
  if (!cam) {
    // Built-in render-camera defaults (EnginePlan).
    position = {0, 1.2, 4.5};
    target = {0, 0.5, 0};
    up = {0, 1, 0};
    ortho = false;
    fov = 39.0;
    ortho_width = 5.0;
    return true;
  }
  position = scene.eval_vec3(*cam, "position", {0, 1.2, 4.5});
  target = scene.eval_vec3(*cam, "target", {0, 0.5, 0});
  up = scene.eval_vec3(*cam, "up", {0, 1, 0});
  ortho = lower_ascii(scene.eval_string(*cam, "projection", "Perspective")) ==
          "orthographic";
  ortho_width = scene.eval_float(*cam, "orthoWidth", 5.0);
  const double focal = scene.eval_float(*cam, "focalLength", 0.0);
  const double film = scene.eval_float(*cam, "filmWidth", 36.0);
  if (cam->find("focalLength") && focal > 0.0 && film > 0.0) {
    // Match camera_half_height_tangent: (film / (2 focal)) / aspect.
    fov = 2.0 * std::atan((film / (2.0 * focal)) / aspect) / kDeg;
  } else {
    fov = scene.eval_float(*cam, "fov", 39.0);
  }
  fov = clampd(fov, 0.01, 178.9);
  if (!(ortho_width > 0.0)) ortho_width = 5.0;
  return true;
}

bool ViewCamera::apply_to_scene(Scene* scene, std::string* err) const {
  if (!scene) {
    if (err) *err = "no scene";
    return false;
  }
  CameraForm form(scene);
  if (!form.bound()) {
    if (err) *err = "the scene has no Camera item to apply the view to";
    return false;
  }
  auto fail = [&](const char* what, KnobEdit edit) {
    if (!err) return false;
    switch (edit) {
      case KnobEdit::kLinked: *err = std::string(what) + " is linked"; break;
      case KnobEdit::kNoScene: *err = "no Camera item"; break;
      case KnobEdit::kUnknownChannel: *err = std::string(what) + " is unsupported"; break;
      case KnobEdit::kReadOnly: *err = std::string(what) + " is read-only"; break;
      case KnobEdit::kLocked: *err = std::string(what) + " is locked"; break;
      case KnobEdit::kOutOfRange: *err = std::string(what) + " is out of range"; break;
      default: *err = std::string(what) + " could not be written"; break;
    }
    return false;
  };
  KnobEdit e = form.write_vec3("position", position);
  if (e != KnobEdit::kOk) return fail("Camera.position", e);
  e = form.write_vec3("target", target);
  if (e != KnobEdit::kOk) return fail("Camera.target", e);
  e = form.write_vec3("up", up);
  if (e != KnobEdit::kOk) return fail("Camera.up", e);
  e = form.write_string("projection", ortho ? "Orthographic" : "Perspective");
  if (e != KnobEdit::kOk) return fail("Camera.projection", e);
  if (ortho) {
    e = form.write_number("orthoWidth", ortho_width);
    if (e != KnobEdit::kOk) return fail("Camera.orthoWidth", e);
  }
  return true;
}

// ── geometry snapshot ──────────────────────────────────────────────────────

bool ViewportGeometry::build(const Scene& scene, const std::string& base_dir,
                             std::string* err, const CameraOverride* view) {
  EnginePlan plan;
  std::string plan_err;
  CameraOverride fallback;
  if (!view) {
    fallback.enabled = true;
    view = &fallback;
  }
  build_engine_plan(scene, base_dir, &plan, &plan_err, view);
  if (!plan.error.empty() || !plan_err.empty()) {
    if (err) *err = plan.error.empty() ? plan_err : plan.error;
    return false;
  }
  objects.clear();
  has_sphere = plan.has_sphere;
  sphere = plan.sphere;
  planes = plan.planes;
  meshes = plan.meshes;

  if (has_sphere) {
    ViewObject o;
    o.id = sphere.item_id;
    o.name = sphere.name;
    o.type = "Sphere";
    o.bounded = true;
    o.lo = sphere.c - Vec3{sphere.r, sphere.r, sphere.r};
    o.hi = sphere.c + Vec3{sphere.r, sphere.r, sphere.r};
    o.center = sphere.c;
    o.origin = sphere.c;
    o.radius = std::fabs(sphere.r);
    objects.push_back(std::move(o));
  }
  for (const PlanPlane& p : planes) {
    ViewObject o;
    o.id = p.item_id;
    o.name = p.name;
    o.type = "Plane";
    o.bounded = false;
    o.origin = {0, p.y, 0};
    objects.push_back(std::move(o));
  }
  for (const PlanMesh& m : meshes) {
    Bounds b;
    if (m.mesh) mesh_bounds(*m.mesh, &b);
    ViewObject o;
    o.id = m.item_id;
    o.name = m.name;
    o.type = "MeshRef";
    o.bounded = b.any;
    // The plan carries the inverse placement; its inverse is the object's
    // local-to-world matrix, so its translation is the actual placement pivot
    // (not the bounding-box centre).
    if (m.world_to_object.invertible())
      o.origin = m.world_to_object.inverse().point({0, 0, 0});
    if (b.any) {
      o.lo = b.lo;
      o.hi = b.hi;
      o.center = b.center();
      o.radius = b.radius();
    }
    objects.push_back(std::move(o));
  }
  // Any transform/geometry change invalidates the lazily built components.
  components_.clear();
  components_built_ = false;
  return true;
}

bool ViewportGeometry::pick(const Ray& ray, ViewportPick* out) const {
  if (!out) return false;
  ViewportPick best;
  double best_t = 1e30;

  if (has_sphere && sphere.r > 0.0) {
    const Vec3 oc = ray.o - sphere.c;
    const double b = oc.dot(ray.d);
    const double c = oc.dot(oc) - sphere.r * sphere.r;
    const double disc = b * b - c;
    if (disc >= 0.0) {
      const double sq = std::sqrt(disc);
      double t = -b - sq;
      if (t < 1e-5) t = -b + sq;
      if (t > 1e-5 && t < best_t) {
        best_t = t;
        best.hit = true;
        best.point = ray.o + ray.d * t;
        best.normal = (best.point - sphere.c).normalize();
        best.item_id = sphere.item_id;
        best.distance = t;
        best.item_type = "Sphere";
        best.item_name = sphere.name;
      }
    }
  }
  for (const PlanPlane& p : planes) {
    if (std::fabs(ray.d.y) < 1e-9) continue;
    const double t = (p.y - ray.o.y) / ray.d.y;
    if (t > 1e-5 && t < best_t) {
      best_t = t;
      best.hit = true;
      best.point = ray.o + ray.d * t;
      best.normal = {0, 1, 0};
      best.item_id = p.item_id;
      best.distance = t;
      best.item_type = "Plane";
      best.item_name = p.name;
    }
  }
  for (size_t mi = 0; mi < meshes.size(); ++mi) {
    const PlanMesh& m = meshes[mi];
    if (!m.mesh) continue;
    MeshHit hit;
    hit.t = best_t;
    if (!ray_mesh(ray, *m.mesh, &hit)) continue;
    if (hit.t < 1e-5 || hit.t >= best_t) continue;
    best_t = hit.t;
    best.hit = true;
    best.point = ray.o + ray.d * hit.t;
    best.normal = hit.n;
    best.item_id = m.item_id;
    best.distance = hit.t;
    best.item_type = "MeshRef";
    best.item_name = m.name;
    best.mesh_index = int(mi);
    best.tri_index = hit.tri_idx;
  }
  *out = best;
  return best.hit;
}

const std::vector<MeshComponents>& ViewportGeometry::component_meshes() const {
  if (components_built_) return components_;
  components_.clear();
  components_.resize(meshes.size());
  for (size_t mi = 0; mi < meshes.size(); ++mi) {
    const PlanMesh& plan = meshes[mi];
    MeshComponents& out = components_[mi];
    out.item_id = plan.item_id;
    out.name = plan.name;
    if (!plan.mesh) continue;
    const Mesh& mesh = *plan.mesh;
    out.tri_vertices.assign(mesh.tris.size() * 3, -1);
    out.tri_edges.assign(mesh.tris.size() * 3, -1);
    out.faces.reserve(mesh.tris.size());

    // Weld exact baked positions. A 1e-9 quantisation keeps mirrored/near
    // coincident vertices separate while sharing the seams that subdivision
    // and transform_mesh actually produce.
    constexpr double kWeld = 1e-9;
    auto quantize = [](double v) {
      return static_cast<long long>(std::llround(v / kWeld));
    };
    std::map<std::array<long long, 3>, int> vertex_ids;
    std::map<std::pair<int, int>, int> edge_ids;
    auto vertex_id = [&](const Vec3& p) {
      const std::array<long long, 3> key{quantize(p.x), quantize(p.y),
                                         quantize(p.z)};
      auto it = vertex_ids.find(key);
      if (it != vertex_ids.end()) return it->second;
      const int id = int(out.vertices.size());
      out.vertices.push_back(p);
      vertex_ids.emplace(key, id);
      return id;
    };
    auto edge_id = [&](int a, int b) {
      const auto key = std::minmax(a, b);
      auto it = edge_ids.find(key);
      if (it != edge_ids.end()) return it->second;
      const int id = int(out.edges.size());
      out.edges.push_back(MeshComponentEdge{key.first, key.second});
      edge_ids.emplace(key, id);
      return id;
    };
    for (size_t t = 0; t < mesh.tris.size(); ++t) {
      const Tri& tri = mesh.tris[t];
      const int a = vertex_id(tri.v0);
      const int b = vertex_id(tri.v1);
      const int c = vertex_id(tri.v2);
      out.tri_vertices[t * 3 + 0] = a;
      out.tri_vertices[t * 3 + 1] = b;
      out.tri_vertices[t * 3 + 2] = c;
      out.tri_edges[t * 3 + 0] = edge_id(a, b);
      out.tri_edges[t * 3 + 1] = edge_id(b, c);
      out.tri_edges[t * 3 + 2] = edge_id(c, a);
      out.faces.push_back(MeshComponentFace{a, b, c, int(t)});
    }
  }
  components_built_ = true;
  return components_;
}

namespace {
double segment_distance(const Vec3& p, const Vec3& a, const Vec3& b,
                        Vec3* closest) {
  const Vec3 ab = b - a;
  const double len2 = ab.dot(ab);
  double t = len2 > 1e-20 ? (p - a).dot(ab) / len2 : 0.0;
  t = std::max(0.0, std::min(1.0, t));
  const Vec3 q = a + ab * t;
  if (closest) *closest = q;
  return (p - q).len();
}
}  // namespace

bool ViewportGeometry::pick_component(const Ray& ray, SelectionMode mode,
                                      ComponentPick* out) const {
  if (!out) return false;
  *out = ComponentPick{};
  if (mode == SelectionMode::kObject) return false;
  ViewportPick hit;
  if (!pick(ray, &hit) || hit.mesh_index < 0 || hit.tri_index < 0) return false;
  const std::vector<MeshComponents>& comps = component_meshes();
  if (size_t(hit.mesh_index) >= comps.size()) return false;
  const MeshComponents& mesh = comps[size_t(hit.mesh_index)];
  const size_t tri = size_t(hit.tri_index);
  if (tri * 3 + 2 >= mesh.tri_vertices.size()) return false;

  out->hit = true;
  out->mode = mode;
  out->item_id = hit.item_id;
  out->mesh_index = hit.mesh_index;
  out->normal = hit.normal;
  out->distance = hit.distance;
  out->point = hit.point;

  if (mode == SelectionMode::kFace) {
    out->component = hit.tri_index;
    return true;
  }
  if (mode == SelectionMode::kVertex) {
    int best = -1;
    double best_d = 1e30;
    for (int c = 0; c < 3; ++c) {
      const int v = mesh.tri_vertices[tri * 3 + size_t(c)];
      const double d = (mesh.vertices[size_t(v)] - hit.point).len();
      if (d < best_d) {
        best_d = d;
        best = v;
      }
    }
    out->component = best;
    if (best >= 0) out->point = mesh.vertices[size_t(best)];
    return best >= 0;
  }
  // Edge: choose the closest of the triangle's three edges to the hit point.
  int best_edge = -1;
  double best_d = 1e30;
  Vec3 best_point;
  for (int c = 0; c < 3; ++c) {
    const int e = mesh.tri_edges[tri * 3 + size_t(c)];
    if (e < 0) continue;
    const MeshComponentEdge& edge = mesh.edges[size_t(e)];
    Vec3 q;
    const double d = segment_distance(hit.point, mesh.vertices[size_t(edge.a)],
                                      mesh.vertices[size_t(edge.b)], &q);
    if (d < best_d) {
      best_d = d;
      best_edge = e;
      best_point = q;
    }
  }
  out->component = best_edge;
  if (best_edge >= 0) out->point = best_point;
  return best_edge >= 0;
}

const ViewObject* ViewportGeometry::object(uint64_t id) const {
  for (const ViewObject& o : objects)
    if (o.id == id) return &o;
  return nullptr;
}

bool ViewportGeometry::bounds_for(const std::vector<uint64_t>& ids, Vec3* center,
                                  double* radius) const {
  if (ids.empty()) return false;
  Bounds b;
  for (const ViewObject& o : objects) {
    if (!o.bounded) continue;
    if (std::find(ids.begin(), ids.end(), o.id) == ids.end()) continue;
    b.add_box(o.lo, o.hi);
  }
  if (!b.any) return false;
  if (center) *center = b.center();
  if (radius) *radius = b.radius();
  return true;
}

bool ViewportGeometry::bounds_all(Vec3* center, double* radius) const {
  Bounds b;
  for (const ViewObject& o : objects) {
    if (!o.bounded) continue;
    b.add_box(o.lo, o.hi);
  }
  if (!b.any) return false;
  if (center) *center = b.center();
  if (radius) *radius = b.radius();
  return true;
}

bool ViewportGeometry::component_center(
    const std::vector<ComponentSelection>& selection, Vec3* center) const {
  if (selection.empty()) return false;
  const std::vector<MeshComponents>& comps = component_meshes();
  Vec3 sum;
  int count = 0;
  for (const ComponentSelection& sel : selection) {
    const MeshComponents* mesh = nullptr;
    for (const MeshComponents& m : comps)
      if (m.item_id == sel.item_id) {
        mesh = &m;
        break;
      }
    if (!mesh) continue;
    if (sel.mode == SelectionMode::kVertex &&
        sel.component >= 0 &&
        size_t(sel.component) < mesh->vertices.size()) {
      sum = sum + mesh->vertices[size_t(sel.component)];
      ++count;
    } else if (sel.mode == SelectionMode::kEdge &&
               sel.component >= 0 &&
               size_t(sel.component) < mesh->edges.size()) {
      const MeshComponentEdge& e = mesh->edges[size_t(sel.component)];
      sum = sum + (mesh->vertices[size_t(e.a)] + mesh->vertices[size_t(e.b)]) *
                      0.5;
      ++count;
    } else if (sel.mode == SelectionMode::kFace &&
               sel.component >= 0 &&
               size_t(sel.component) < mesh->faces.size()) {
      const MeshComponentFace& f = mesh->faces[size_t(sel.component)];
      sum = sum + (mesh->vertices[size_t(f.a)] + mesh->vertices[size_t(f.b)] +
                   mesh->vertices[size_t(f.c)]) *
                      (1.0 / 3.0);
      ++count;
    }
  }
  if (!count) return false;
  if (center) *center = sum * (1.0 / double(count));
  return true;
}

bool ViewportGeometry::component_bounds(
    const std::vector<ComponentSelection>& selection, Vec3* center,
    double* radius) const {
  if (selection.empty()) return false;
  const std::vector<MeshComponents>& comps = component_meshes();
  Bounds b;
  for (const ComponentSelection& sel : selection) {
    const MeshComponents* mesh = nullptr;
    for (const MeshComponents& m : comps)
      if (m.item_id == sel.item_id) {
        mesh = &m;
        break;
      }
    if (!mesh) continue;
    if (sel.mode == SelectionMode::kVertex && sel.component >= 0 &&
        size_t(sel.component) < mesh->vertices.size()) {
      b.add(mesh->vertices[size_t(sel.component)]);
    } else if (sel.mode == SelectionMode::kEdge && sel.component >= 0 &&
               size_t(sel.component) < mesh->edges.size()) {
      const MeshComponentEdge& e = mesh->edges[size_t(sel.component)];
      b.add(mesh->vertices[size_t(e.a)]);
      b.add(mesh->vertices[size_t(e.b)]);
    } else if (sel.mode == SelectionMode::kFace && sel.component >= 0 &&
               size_t(sel.component) < mesh->faces.size()) {
      const MeshComponentFace& f = mesh->faces[size_t(sel.component)];
      b.add(mesh->vertices[size_t(f.a)]);
      b.add(mesh->vertices[size_t(f.b)]);
      b.add(mesh->vertices[size_t(f.c)]);
    }
  }
  if (!b.any) return false;
  if (center) *center = b.center();
  if (radius) *radius = b.radius();
  return true;
}

// ── viewport session ───────────────────────────────────────────────────────

ViewportSession::ViewportSession() { settings_ = NavigationSettings::defaults(); }

void ViewportSession::set_settings(const NavigationSettings& settings) {
  settings_ = settings;
  if (settings_.min_distance <= 0) settings_.min_distance = 1e-4;
  if (settings_.max_distance <= settings_.min_distance)
    settings_.max_distance = settings_.min_distance * 1000.0;
  if (settings_.pan_speed <= 0) settings_.pan_speed = 1.0;
  if (settings_.zoom_speed <= 0) settings_.zoom_speed = 1.0;
  if (settings_.trackball_sensitivity <= 0)
    settings_.trackball_sensitivity = 1.0;
  settings_.inertia = clampd(settings_.inertia, 0.0, 1.0);
  settings_.damping = std::max(0.01, settings_.damping);
}

void ViewportSession::set_viewport(double width, double height, double aspect) {
  width_ = std::max(1.0, width);
  height_ = std::max(1.0, height);
  aspect_ = aspect > 0.0 ? aspect : width_ / height_;
}

void ViewportSession::refresh(const Scene& scene, const std::string& base_dir,
                              bool force) {
  if (!free_view_) camera_.set_from_scene(scene, aspect_);
  const uint64_t sig = scene_geometry_signature(scene);
  if (force || sig != geometry_signature_ || geometry_.empty()) {
    CameraOverride view = camera_.override();
    std::string err;
    ViewportGeometry next;
    if (next.build(scene, base_dir, &err, &view)) {
      geometry_ = std::move(next);
      geometry_signature_ = sig;
    } else {
      // Keep an older snapshot so navigation still has a pivot; selection is
      // filtered against whatever geometry is currently known.
      geometry_signature_ = sig;
    }
    filter_selection();
  }
}

void ViewportSession::filter_selection() {
  if (geometry_.empty()) return;
  std::vector<uint64_t> kept;
  for (uint64_t id : selection_)
    if (geometry_.object(id)) kept.push_back(id);
  selection_ = std::move(kept);
  std::vector<ComponentSelection> comps;
  for (const ComponentSelection& sel : components_)
    if (geometry_.object(sel.item_id)) comps.push_back(sel);
  components_ = std::move(comps);
}

bool ViewportSession::reset_view(const Scene& scene) {
  free_view_ = false;
  explicit_pivot_.has_value = false;
  inertia_active_ = false;
  zoom_pending_log_ = 0.0;
  settings_.spin_enabled = false;
  const bool ok = camera_.set_from_scene(scene, aspect_);
  return ok;
}

bool ViewportSession::apply_view(Scene* scene, std::string* err) const {
  return camera_.apply_to_scene(scene, err);
}

void ViewportSession::set_selection(std::vector<uint64_t> ids) {
  selection_ = std::move(ids);
  filter_selection();
  if (!settings_.orbit_around_selection) components_.clear();
}

bool ViewportSession::is_selected(uint64_t id) const {
  return std::find(selection_.begin(), selection_.end(), id) != selection_.end();
}

void ViewportSession::set_selection_mode(SelectionMode mode) {
  if (selection_mode_ == mode) return;
  selection_mode_ = mode;
  components_.clear();
  if (mode == SelectionMode::kObject) return;
  // Keep the selected object but drop any object-mode multi-selection: a
  // component belongs to exactly one mesh.
  if (selection_.size() > 1) selection_.resize(1);
}

void ViewportSession::set_component_selection(
    std::vector<ComponentSelection> selection) {
  components_ = std::move(selection);
  uint64_t owner = 0;
  for (const ComponentSelection& s : components_)
    if (owner == 0) owner = s.item_id;
  if (owner) {
    selection_.assign(1, owner);
  }
}

void ViewportSession::clear_component_selection() { components_.clear(); }

bool ViewportSession::pick_at(double u, double v, ViewportPick* out) const {
  const Ray r = camera_.ray(u, v, aspect_);
  return geometry_.pick(r, out);
}

bool ViewportSession::pick_component_at(double u, double v,
                                        ComponentPick* out) const {
  const Ray r = camera_.ray(u, v, aspect_);
  return geometry_.pick_component(r, selection_mode_, out);
}

bool ViewportSession::select_at(double u, double v, bool toggle) {
  if (selection_mode_ != SelectionMode::kObject)
    return select_component_at(u, v, toggle);
  ViewportPick hit;
  const bool found = pick_at(u, v, &hit);
  if (!found) {
    if (!toggle) selection_.clear();
    return false;
  }
  if (toggle) {
    auto it = std::find(selection_.begin(), selection_.end(), hit.item_id);
    if (it != selection_.end())
      selection_.erase(it);
    else
      selection_.push_back(hit.item_id);
  } else {
    selection_.assign(1, hit.item_id);
  }
  components_.clear();
  return true;
}

bool ViewportSession::select_component_at(double u, double v, bool toggle) {
  ComponentPick hit;
  const bool found = pick_component_at(u, v, &hit);
  if (!found) {
    if (!toggle) {
      components_.clear();
      selection_.clear();
    }
    return false;
  }
  if (!toggle) {
    components_.clear();
    ComponentSelection sel;
    sel.mode = hit.mode;
    sel.item_id = hit.item_id;
    sel.component = hit.component;
    components_.push_back(sel);
    selection_.assign(1, hit.item_id);
    return true;
  }
  auto same = [&](const ComponentSelection& sel) {
    return sel.mode == hit.mode && sel.item_id == hit.item_id &&
           sel.component == hit.component;
  };
  auto it = std::find_if(components_.begin(), components_.end(), same);
  if (it != components_.end()) {
    components_.erase(it);
    if (components_.empty()) selection_.clear();
    else if (components_.front().item_id != selection_.front())
      selection_.assign(1, components_.front().item_id);
  } else {
    ComponentSelection sel;
    sel.mode = hit.mode;
    sel.item_id = hit.item_id;
    sel.component = hit.component;
    // A multi-component selection stays on one mesh; clicking another mesh
    // starts a new component selection there instead of mixing topologies.
    if (!components_.empty() && components_.front().item_id != hit.item_id)
      components_.clear();
    components_.push_back(sel);
    selection_.assign(1, hit.item_id);
  }
  return true;
}

bool ViewportSession::component_center(Vec3* center) const {
  return geometry_.component_center(components_, center);
}

bool ViewportSession::selection_center(Vec3* center) const {
  if (components_.empty()) return false;
  return geometry_.component_center(components_, center);
}

bool ViewportSession::selection_bounds(Vec3* center, double* radius) const {
  if (!components_.empty())
    return geometry_.component_bounds(components_, center, radius);
  if (selection_.empty()) return false;
  return geometry_.bounds_for(selection_, center, radius);
}

bool ViewportSession::surface_at(double u, double v, ViewportPick* out) const {
  ViewportPick hit;
  if (!pick_at(u, v, &hit)) return false;
  if (hit.item_type != "MeshRef" && hit.item_type != "Sphere" &&
      hit.item_type != "Plane")
    return false;
  if (out) *out = hit;
  return true;
}

bool ViewportSession::set_pivot_at(double u, double v) {
  // Surface-only: a miss must not move the pivot to an arbitrary sky point.
  ViewportPick hit;
  if (!surface_at(u, v, &hit)) return false;
  explicit_pivot_.has_value = true;
  explicit_pivot_.value = hit.point;
  return true;
}

bool ViewportSession::set_pivot_from_surface(double u, double v,
                                             ViewportPick* out) {
  ViewportPick hit;
  if (!surface_at(u, v, &hit)) return false;
  explicit_pivot_.has_value = true;
  explicit_pivot_.value = hit.point;
  if (out) *out = hit;
  return true;
}

void ViewportSession::clear_pivot() { explicit_pivot_.has_value = false; }

Vec3 ViewportSession::pivot() const {
  if (explicit_pivot_.has_value) return explicit_pivot_.value;
  Vec3 center;
  if (settings_.orbit_around_selection && selection_bounds(&center, nullptr))
    return center;
  return camera_.target;
}

Vec3 ViewportSession::sphere_point(double u, double v) const {
  // A 0.9-radius virtual sphere measured in half-viewport-height units, so the
  // ball is circular in screen pixels even on a wide viewport. This is a true
  // arcball mapping rather than a yaw/pitch orbit, so rotation includes roll.
  const double x = (u * 2.0 - 1.0) * std::max(aspect_, 1e-4);
  const double y = v * 2.0 - 1.0;
  const double radius = 0.9;
  const double r2 = x * x + y * y;
  if (r2 >= radius * radius) {
    const double inv = radius / std::sqrt(std::max(r2, 1e-12));
    return Vec3{x * inv, y * inv, 0.0};
  }
  return Vec3{x, y, std::sqrt(radius * radius - r2)};
}

// Arcball vectors live in screen space (x right, y up, z toward the viewer).
// Rotate the camera about the equivalent *world* axis so the motion follows
// the cursor from any viewing direction; treating a screen axis as a world axis
// would silently turn the trackball into a world-yaw/world-pitch orbit.
Vec3 ViewportSession::screen_axis_to_world(const Vec3& axis) const {
  Vec3 f, r, u;
  if (!camera_.basis(&f, &r, &u)) return axis;
  return (r * axis.x + u * axis.y - f * axis.z).normalize();
}

bool ViewportSession::rotate_view(const Vec3& pivot_point, const Vec3& axis,
                                  double angle) {
  if (std::fabs(angle) < 1e-12) return false;
  Quat q = quat_axis_angle(axis, angle);
  const double dist = distance_of(camera_);
  const Vec3 fwd = view_forward(camera_);
  const Vec3 new_fwd = quat_rotate(q, fwd);
  const Vec3 new_pos = pivot_point + quat_rotate(q, camera_.position - pivot_point);
  const Vec3 new_up = quat_rotate(q, camera_.up);
  if (!finite_vec(new_pos) || !finite_vec(new_fwd) || !finite_vec(new_up))
    return false;
  camera_.position = new_pos;
  camera_.target = new_pos + new_fwd * dist;
  camera_.up = new_up;
  return true;
}

bool ViewportSession::rotate_around(const Vec3& pivot_point, const Vec3& axis,
                                    double angle) {
  return rotate_view(pivot_point, axis, angle);
}

bool ViewportSession::dolly(double factor, const Vec3& pivot_point) {
  if (!(factor > 0.0) || !std::isfinite(factor)) return false;
  if (camera_.ortho) {
    const double w = clampd(camera_.ortho_width * factor, 1e-4, 1e9);
    if (std::fabs(w - camera_.ortho_width) < 1e-12) return false;
    camera_.ortho_width = w;
    return true;
  }
  const double old_dist = distance_of(camera_);
  if (old_dist < 1e-9) return false;
  const double wanted = clampd(old_dist * factor, settings_.min_distance,
                               settings_.max_distance);
  const double f = wanted / old_dist;
  if (std::fabs(f - 1.0) < 1e-12) return false;
  const Vec3 p = pivot_point;
  camera_.position = p + (camera_.position - p) * f;
  camera_.target = p + (camera_.target - p) * f;
  return true;
}

bool ViewportSession::cursor_point(double u, double v, Vec3* point) const {
  ViewportPick hit;
  if (pick_at(u, v, &hit)) {
    if (point) *point = hit.point;
    return true;
  }
  // Sky: use the plane through the current target perpendicular to the view.
  Vec3 fwd;
  if (!camera_.basis(&fwd, nullptr, nullptr)) return false;
  const Ray r = camera_.ray(u, v, aspect_);
  const double denom = r.d.dot(fwd);
  if (std::fabs(denom) < 1e-9) return false;
  const double t = (camera_.target - camera_.position).dot(fwd) / denom;
  if (t <= 1e-6) return false;
  if (point) *point = r.o + r.d * t;
  return true;
}

Vec3 ViewportSession::pivot_for_navigation(double u, double v) const {
  (void)u;
  (void)v;
  if (explicit_pivot_.has_value) return explicit_pivot_.value;
  Vec3 c;
  if (settings_.orbit_around_selection && selection_bounds(&c, nullptr))
    return c;
  // No selection: orbit around the stable look-at target rather than the
  // surface point under the cursor, so a drag cannot jump when it starts over
  // an object edge. Cursor hits remain the pivot for cursor-centred zoom and
  // the explicit "centre on cursor" command.
  return camera_.target;
}

bool ViewportSession::begin_drag(NavAction action, double u, double v) {
  if (action == NavAction::kNone) return false;
  drag_ = Drag{};
  drag_.active = true;
  drag_.action = action;
  drag_.down_u = drag_.last_u = u;
  drag_.down_v = drag_.last_v = v;
  drag_.last_sphere = sphere_point(u, v);
  drag_.force_inertia = action == NavAction::kInertialRotate;
  free_view_ = true;
  inertia_active_ = false;
  zoom_pending_log_ = 0.0;

  if (action == NavAction::kTrackball || action == NavAction::kInertialRotate) {
    drag_.pivot = pivot_for_navigation(u, v);
  } else if (action == NavAction::kZoomDrag) {
    Vec3 p;
    if (settings_.cursor_centered_zoom && cursor_point(u, v, &p))
      drag_.pivot = p;
    else
      drag_.pivot = camera_.target;
  } else {
    drag_.pivot = camera_.target;
  }
  return true;
}

bool ViewportSession::begin_navigation(NavAction action, double u, double v) {
  return begin_drag(action, u, v);
}

bool ViewportSession::drag_navigation(double u, double v, double dt) {
  if (!drag_.active) return false;
  const double du = u - drag_.last_u;
  const double dv = v - drag_.last_v;
  const double dx_px = du * width_;
  const double dy_px = dv * height_;
  const double down_dx = (u - drag_.down_u) * width_;
  const double down_dy = (v - drag_.down_v) * height_;
  if (std::sqrt(down_dx * down_dx + down_dy * down_dy) >= kDragThresholdPx)
    drag_.moved = true;
  if (dt <= 0.0) dt = 1.0 / 60.0;

  bool changed = false;
  switch (drag_.action) {
    case NavAction::kTrackball:
    case NavAction::kInertialRotate: {
      const Vec3 v0 = drag_.last_sphere;
      const Vec3 v1 = sphere_point(u, v);
      const double c = clampd(v0.dot(v1), -1.0, 1.0);
      const Vec3 axis = cross(v0, v1);
      const double s = axis.len();
      if (s > 1e-9) {
        const double angle = std::atan2(s, c);
        // The arcball vector is in viewport units; the sensitivity is a pure
        // scalar so the motion stays proportional and direction-preserving.
        const double applied = angle * settings_.trackball_sensitivity;
        // The arcball axis is in screen space: a horizontal drag produces a
        // screen-y axis and a vertical drag a screen-x axis. Flip the
        // horizontal (screen-y) component so a right drag moves the model
        // with the cursor; leave screen-x alone so drag-up keeps the
        // established camera-up orbit. Negating the axis rather than the
        // angle keeps the released speed positive for inertia, and leaving z
        // alone preserves the roll component.
        const Vec3 screen_axis{axis.x, -axis.y, axis.z};
        const Vec3 camera_axis = screen_axis_to_world(screen_axis);
        changed |= rotate_view(drag_.pivot, camera_axis, applied);
        drag_.angular_axis = camera_axis;
        drag_.angular_speed = applied / dt;
        drag_.last_sphere = v1;
      } else if (std::atan2(0.0, c) > 0.5) {
        // Opposite vectors on the virtual sphere: choose a stable axis.
        Vec3 helper{0, 1, 0};
        if (std::fabs(v0.y) > 0.9) helper = Vec3{1, 0, 0};
        const Vec3 opposite = cross(v0, helper).normalize();
        const Vec3 stable =
            screen_axis_to_world(Vec3{opposite.x, -opposite.y, opposite.z});
        const double applied = kPi * settings_.trackball_sensitivity;
        changed |= rotate_view(drag_.pivot, stable, applied);
        drag_.angular_axis = stable;
        drag_.angular_speed = applied / dt;
        drag_.last_sphere = v1;
      }
      break;
    }
    case NavAction::kPan:
      changed |= pan_by(dx_px, dy_px);
      break;
    case NavAction::kZoomDrag: {
      double steps = -dy_px * 0.01 * settings_.zoom_speed;
      if (settings_.inverted_zoom) steps = -steps;
      changed |= dolly(std::exp(steps), drag_.pivot);
      break;
    }
    case NavAction::kRoll: {
      const double angle = dx_px * 0.0045;
      Vec3 fwd;
      if (camera_.basis(&fwd, nullptr, nullptr) && std::fabs(angle) > 1e-9) {
        Quat q = quat_axis_angle(fwd, angle);
        const Vec3 new_up = quat_rotate(q, camera_.up);
        if (finite_vec(new_up)) {
          camera_.up = new_up;
          changed = true;
        }
      }
      break;
    }
    default:
      break;
  }
  drag_.last_u = u;
  drag_.last_v = v;
  return changed;
}

void ViewportSession::end_navigation() {
  if (!drag_.active) return;
  const bool was_moved = drag_.moved;
  const NavAction action = drag_.action;
  const double speed = drag_.angular_speed;
  const Vec3 axis = drag_.angular_axis;
  const Vec3 pivot_point = drag_.pivot;
  drag_.active = false;

  if (was_moved && speed > 0.01 &&
      (action == NavAction::kInertialRotate ||
       (action == NavAction::kTrackball && settings_.trackball_inertia))) {
    inertia_active_ = true;
    inertia_axis_ = axis;
    inertia_pivot_ = pivot_point;
    const double scale =
        action == NavAction::kInertialRotate
            ? std::max(0.35, settings_.inertia)
            : settings_.inertia;
    inertia_speed_ = speed * scale;
  }
  if (settings_.horizon_lock && was_moved &&
      (action == NavAction::kTrackball ||
       action == NavAction::kInertialRotate || action == NavAction::kRoll)) {
    // The lock is a preference, not part of the trackball: it engages only
    // after the drag ends. With the lock off, trackball roll is preserved.
    restore_horizon();
  }
}

bool ViewportSession::advance(double dt) {
  if (dt <= 0.0) dt = 1.0 / 60.0;
  if (dt > 0.25) dt = 0.25;
  bool changed = false;

  if (!drag_.active) {
    bool rotated = false;
    if (inertia_active_) {
      const double angle = inertia_speed_ * dt;
      if (std::fabs(angle) > 1e-7)
        rotated |= rotate_view(inertia_pivot_, inertia_axis_, angle);
      inertia_speed_ *= std::exp(-settings_.damping * dt);
      if (std::fabs(inertia_speed_) < 0.02) {
        inertia_speed_ = 0.0;
        inertia_active_ = false;
      }
    }
    if (settings_.spin_enabled) {
      const Vec3 p = pivot();
      rotated |= rotate_view(p, {0, 1, 0}, settings_.spin_speed * dt);
    }
    if (rotated) {
      changed = true;
      // Optional horizon lock also covers release momentum and spin. The
      // trackball itself is never constrained while the pointer is down.
      if (settings_.horizon_lock) restore_horizon();
    }
  }

  if (std::fabs(zoom_pending_log_) > 1e-5) {
    const double alpha = 1.0 - std::exp(-14.0 * dt);
    const double part = zoom_pending_log_ * alpha;
    changed |= dolly(std::exp(part), zoom_pending_pivot_);
    zoom_pending_log_ -= part;
    if (std::fabs(zoom_pending_log_) < 1e-5) zoom_pending_log_ = 0.0;
  }
  return changed;
}

bool ViewportSession::pan_by(double dx_pixels, double dy_pixels) {
  Vec3 fwd, right, up;
  if (!camera_.basis(&fwd, &right, &up)) return false;
  const double dist = distance_of(camera_);
  double units_per_px = 0.0;
  if (camera_.ortho) {
    units_per_px = camera_.ortho_width / std::max(1.0, width_);
  } else {
    units_per_px = 2.0 * std::max(dist, 1e-6) * camera_.half_height_tangent() /
                   std::max(1.0, height_);
  }
  const double s = units_per_px * settings_.pan_speed;
  const Vec3 delta = right * (-dx_pixels * s) + up * (-dy_pixels * s);
  camera_.position = camera_.position + delta;
  camera_.target = camera_.target + delta;
  free_view_ = true;
  return true;
}

bool ViewportSession::wheel_zoom(double delta, double u, double v) {
  if (std::fabs(delta) < 1e-9) return false;
  double steps = -delta * 0.08 * settings_.zoom_speed;
  if (settings_.inverted_zoom) steps = -steps;
  Vec3 pivot_point = camera_.target;
  if (settings_.cursor_centered_zoom) cursor_point(u, v, &pivot_point);
  // Apply most of the step immediately for responsiveness; the remainder
  // settles over the next few ticks so wheel motion is smooth, not steppy.
  const bool changed = dolly(std::exp(steps * 0.7), pivot_point);
  zoom_pending_log_ += steps * 0.3;
  zoom_pending_pivot_ = pivot_point;
  free_view_ = true;
  return changed;
}

bool ViewportSession::zoom_by_steps(double steps, double u, double v) {
  double s = -steps * 0.15 * settings_.zoom_speed;
  if (settings_.inverted_zoom) s = -s;
  Vec3 pivot_point = camera_.target;
  if (settings_.cursor_centered_zoom) cursor_point(u, v, &pivot_point);
  const bool changed = dolly(std::exp(s), pivot_point);
  free_view_ = true;
  return changed;
}

bool ViewportSession::zoom_step(int direction) {
  return zoom_by_steps(direction > 0 ? 1.0 : -1.0, 0.5, 0.5);
}

bool ViewportSession::fit_bounds(const Vec3& center, double radius) {
  const Vec3 fwd = view_forward(camera_);
  const double r = std::max(radius, 1e-4);
  if (camera_.ortho) {
    camera_.ortho_width =
        std::max(1e-4, 2.0 * r * 1.18 * std::max(1.0, aspect_));
    camera_.target = center;
    // Keep the current viewing direction; the ortho eye distance is a
    // depth-axis placement, not a framing parameter.
    camera_.position = center - fwd * std::max(distance_of(camera_), 1.0);
  } else {
    const double v_half = clampd(camera_.fov, 0.01, 178.9) * kDeg * 0.5;
    const double h_half =
        std::atan(std::tan(v_half) * std::max(aspect_, 1e-4));
    const double half = std::max(1e-4, std::min(v_half, h_half));
    const double dist = clampd(r / std::sin(half) * 1.18,
                               settings_.min_distance, settings_.max_distance);
    camera_.position = center - fwd * dist;
    camera_.target = center;
  }
  explicit_pivot_.has_value = true;
  explicit_pivot_.value = center;
  free_view_ = true;
  inertia_active_ = false;
  zoom_pending_log_ = 0.0;
  return true;
}

bool ViewportSession::frame_all() {
  Vec3 center;
  double radius = 0;
  if (!geometry_.bounds_all(&center, &radius)) return false;
  return fit_bounds(center, radius);
}

bool ViewportSession::frame_selected() {
  Vec3 center;
  double radius = 0;
  if (!selection_bounds(&center, &radius)) return false;
  return fit_bounds(center, radius);
}

bool ViewportSession::focus_selection() {
  Vec3 center;
  if (!selection_center(&center) && !selection_bounds(&center, nullptr))
    return false;
  // Pivot-only: the camera keeps its position, orientation, and distance.
  explicit_pivot_.has_value = true;
  explicit_pivot_.value = center;
  return true;
}

bool ViewportSession::approach_pivot(double distance, double min_distance) {
  if (!explicit_pivot_.has_value) return false;
  Vec3 fwd;
  if (!camera_.basis(&fwd, nullptr, nullptr)) return false;
  const double safe = std::max(1e-4, min_distance);
  const double d = std::max(safe, distance);
  const Vec3 pivot_point = explicit_pivot_.value;
  camera_.position = pivot_point - fwd * d;
  camera_.target = pivot_point;
  free_view_ = true;
  inertia_active_ = false;
  zoom_pending_log_ = 0.0;
  return true;
}

bool ViewportSession::align_view_to_surface(double u, double v, double distance,
                                            double min_distance) {
  ViewportPick hit;
  if (!surface_at(u, v, &hit)) return false;
  const Vec3 fwd = hit.normal.normalize() * -1.0;
  if (fwd.len() < 1e-9) return false;
  Vec3 hint{0, 1, 0};
  if (std::fabs(fwd.dot(hint)) > 0.98) hint = {0, 0, 1};
  Vec3 up = hint - fwd * hint.dot(fwd);
  if (up.len() < 1e-9) up = Vec3{1, 0, 0} - fwd * fwd.x;
  if (up.len() < 1e-9) return false;
  const double safe = std::max(1e-4, min_distance);
  const double d = std::max(safe, distance);
  explicit_pivot_.has_value = true;
  explicit_pivot_.value = hit.point;
  camera_.position = hit.point - fwd * d;
  camera_.target = hit.point;
  camera_.up = up.normalize();
  free_view_ = true;
  inertia_active_ = false;
  zoom_pending_log_ = 0.0;
  return true;
}

bool ViewportSession::center_under_cursor(double u, double v) {
  Vec3 point;
  if (!cursor_point(u, v, &point)) return false;
  const Vec3 fwd = view_forward(camera_);
  const double dist = std::max(distance_of(camera_), settings_.min_distance);
  camera_.target = point;
  camera_.position = point - fwd * dist;
  explicit_pivot_.has_value = true;
  explicit_pivot_.value = point;
  free_view_ = true;
  inertia_active_ = false;
  zoom_pending_log_ = 0.0;
  return true;
}

bool ViewportSession::restore_horizon() {
  Vec3 fwd;
  if (!camera_.basis(&fwd, nullptr, nullptr)) return false;
  Vec3 world_up{0, 1, 0};
  Vec3 up = world_up - fwd * world_up.dot(fwd);
  if (up.len() < 1e-6) {
    // Looking straight up/down: use -Z as the screen-up convention, matching
    // the Top/Bottom standard views instead of picking a random roll.
    const Vec3 z{0, 0, 1};
    up = z - fwd * z.dot(fwd);
    if (up.len() < 1e-6) {
      const Vec3 x{1, 0, 0};
      up = x - fwd * x.dot(fwd);
    }
  }
  if (up.len() < 1e-9) return false;
  camera_.up = up.normalize();
  free_view_ = true;
  return true;
}

bool ViewportSession::set_standard_view(StandardView view) {
  const double dist = clampd(distance_of(camera_), settings_.min_distance,
                             settings_.max_distance);
  Vec3 fwd{0, 0, -1};
  Vec3 up{0, 1, 0};
  switch (view) {
    case StandardView::kFront: fwd = {0, 0, -1}; up = {0, 1, 0}; break;
    case StandardView::kBack: fwd = {0, 0, 1}; up = {0, 1, 0}; break;
    case StandardView::kLeft: fwd = {1, 0, 0}; up = {0, 1, 0}; break;
    case StandardView::kRight: fwd = {-1, 0, 0}; up = {0, 1, 0}; break;
    case StandardView::kTop: fwd = {0, -1, 0}; up = {0, 0, -1}; break;
    case StandardView::kBottom: fwd = {0, 1, 0}; up = {0, 0, 1}; break;
    case StandardView::kIsometric:
      fwd = Vec3{-1, -1, -1}.normalize();
      up = {0, 1, 0};
      break;
  }
  const Vec3 target = camera_.target;
  camera_.position = target - fwd * std::max(dist, settings_.min_distance);
  camera_.target = target;
  camera_.up = up;
  free_view_ = true;
  inertia_active_ = false;
  zoom_pending_log_ = 0.0;
  return true;
}

bool ViewportSession::toggle_projection() {
  if (camera_.ortho) {
    camera_.ortho = false;
  } else {
    // Match the current apparent size when entering ortho: width covers the
    // horizontal extent at the target distance.
    const double dist = std::max(distance_of(camera_), settings_.min_distance);
    camera_.ortho_width = std::max(
        1e-4, 2.0 * dist * camera_.half_height_tangent() *
                  std::max(aspect_, 1e-4));
    camera_.ortho = true;
  }
  free_view_ = true;
  return camera_.ortho;
}

bool ViewportSession::toggle_spin() {
  settings_.spin_enabled = !settings_.spin_enabled;
  if (settings_.spin_enabled) free_view_ = true;
  return settings_.spin_enabled;
}

}  // namespace tetopath
