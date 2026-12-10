// tetopath — viewport navigation gate (docs/design/27-viewport-navigation.md).
//
// Headless checks for the required macOS bindings, arcball math, pivot rules,
// pan/zoom contracts, framing, standard views, projection toggles, selection,
// inertia, camera override propagation, and preference persistence.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/viewport.h"

using namespace tetopath;

namespace {

int checks = 0;
void ok(bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

bool near(double a, double b, double eps = 1e-7) {
  return std::fabs(a - b) <= eps;
}
bool near_vec(const Vec3& a, const Vec3& b, double eps = 1e-7) {
  return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}

Channel cstr(std::string v) {
  Channel c;
  c.type = Channel::kString;
  c.s = std::move(v);
  return c;
}
Channel cnum(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}
Channel cvec(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}
Channel cbool(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}

Scene make_scene() {
  Scene s;
  Item& kernel = s.add(1, "KernelSettings", "kernelSettings");
  kernel.channel("mode") = cstr("PathTracer");
  kernel.channel("resolution") = cstr("0x0");
  Item& cam = s.add(2, "Camera", "camera");
  cam.channel("position") = cvec({0, 0, 10});
  cam.channel("target") = cvec({0, 0, 0});
  cam.channel("up") = cvec({0, 1, 0});
  cam.channel("fov") = cnum(50.0);
  cam.channel("fStop") = cnum(0.0);
  Item& sphere = s.add(5, "Sphere", "ball");
  sphere.channel("center") = cvec({1, 2, 3});
  sphere.channel("radius") = cnum(1.0);
  Item& floor = s.add(6, "Plane", "floor");
  floor.channel("y") = cnum(0.0);
  s.rebuild_index();
  return s;
}

Scene make_view_scene() {
  Scene s;
  Item& kernel = s.add(1, "KernelSettings", "kernelSettings");
  kernel.channel("mode") = cstr("PathTracer");
  kernel.channel("resolution") = cstr("0x0");
  Item& cam = s.add(2, "Camera", "camera");
  cam.channel("position") = cvec({0, 0, 5});
  cam.channel("target") = cvec({0, 0, 0});
  cam.channel("up") = cvec({0, 1, 0});
  cam.channel("fov") = cnum(90.0);
  Item& sphere = s.add(5, "Sphere", "ball");
  sphere.channel("center") = cvec({0, 0, 0});
  sphere.channel("radius") = cnum(1.0);
  s.rebuild_index();
  return s;
}

ViewCamera oriented_camera() {
  ViewCamera c;
  c.position = {0, 0, 5};
  c.target = {0, 0, 0};
  c.up = {0, 1, 0};
  c.fov = 90.0;
  c.ortho = false;
  c.ortho_width = 4.0;
  return c;
}

ViewportSession make_session(const Scene& s) {
  ViewportSession v;
  v.set_viewport(800, 600, 4.0 / 3.0);
  v.set_settings(NavigationSettings::defaults());
  v.refresh(s, "", true);
  v.reset_view(s);
  return v;
}

}  // namespace

int main() {
  // ── required macOS bindings ───────────────────────────────────────────
  {
    NavigationSettings d = NavigationSettings::defaults();
    NavInputMap map(d);
    ok(map.mouse_action(NavMouseButton::kLeft, kNavOption) ==
           NavAction::kTrackball,
       "Option+LMB is free trackball");
    ok(map.mouse_action(NavMouseButton::kLeft, kNavShift | kNavOption) ==
           NavAction::kPan,
       "Shift+Option+LMB is pan");
    ok(map.mouse_action(NavMouseButton::kLeft, kNavControl | kNavOption) ==
           NavAction::kZoomDrag,
       "Control+Option+LMB is cursor zoom");
    ok(map.mouse_action(NavMouseButton::kMiddle, kNavOption) ==
           NavAction::kRoll,
       "Option+MMB is roll");
    ok(map.mouse_action(NavMouseButton::kRight, kNavOption) ==
           NavAction::kInertialRotate,
       "Option+RMB is inertial rotation");
    ok(map.mouse_action(NavMouseButton::kRight, kNavShift | kNavOption) ==
           NavAction::kRoll,
       "Option+Shift+RMB is the configurable no-middle-button roll");
    ok(map.mouse_action(NavMouseButton::kLeft, 0) == NavAction::kNone,
       "plain LMB is not a navigation binding");
    ok(map.mouse_action(NavMouseButton::kLeft, kNavCommand | kNavOption) ==
           NavAction::kNone,
       "Command is never substituted for Option");

    NavigationSettings remapped = NavigationSettings::defaults();
    remapped.bindings[0].action = NavAction::kPan;
    NavInputMap custom(remapped);
    ok(custom.mouse_action(NavMouseButton::kLeft, kNavOption) ==
           NavAction::kPan,
       "the binding map is data: Option+LMB can be remapped");

    ok(map.wheel_action(0, false) == NavAction::kWheelZoom,
       "mouse wheel zooms");
    ok(map.wheel_action(0, true) == NavAction::kPan,
       "precise trackpad scroll pans");
    ok(map.wheel_action(kNavOption, true) == NavAction::kWheelZoom,
       "Option+trackpad scroll falls back to zoom");

    ok(map.key_action("a", 0) == NavAction::kFrameAll, "A frames all");
    ok(map.key_action("a", kNavShift) == NavAction::kFrameSelected,
       "Shift+A frames selected");
    ok(map.key_action("g", 0) == NavAction::kCenterCursor,
       "G centres on the cursor");
    ok(map.key_action(".", 0) == NavAction::kZoomIn, "period zooms in");
    ok(map.key_action(",", 0) == NavAction::kZoomOut, "comma zooms out");
    ok(map.key_action("/", 0) == NavAction::kToggleSpin,
       "slash toggles spin");
    ok(map.key_action("?", kNavShift) == NavAction::kRestoreHorizon,
       "Shift+/ restores horizon");
    ok(map.key_action("p", 0) == NavAction::kToggleProjection,
       "P toggles projection");
    ok(map.key_action("0", 0) == NavAction::kResetView,
       "0 resets the view to the render camera");
    ok(map.key_action("a", kNavCommand) == NavAction::kNone,
       "Command+A is not stolen from the Edit menu");
  }

  // ── modifier text and preference persistence ──────────────────────────
  {
    unsigned mods = 0;
    ok(nav_modifiers_parse("Shift+Option", &mods) && mods ==
           (kNavShift | kNavOption),
       "modifier text parses");
    ok(nav_modifiers_text(mods) == "Shift+Option", "modifier text is canonical");
    ok(nav_modifiers_parse("⌥", &mods) && mods == kNavOption,
       "the macOS Option glyph parses");
    ok(!nav_modifiers_parse("Hyper", &mods), "unknown modifiers are refused");

    NavigationSettings s = NavigationSettings::defaults();
    s.pan_speed = 1.7;
    s.inverted_zoom = true;
    s.bindings[0].modifiers = kNavOption | kNavControl;
    const std::string text = serialize_navigation_settings(s);
    NavigationSettings parsed;
    std::string err;
    ok(parse_navigation_settings(text, &parsed, &err),
       "navigation preferences parse");
    ok(near(parsed.pan_speed, 1.7), "pan speed survives persistence");
    ok(parsed.inverted_zoom, "inverted zoom survives persistence");
    ok(parsed.bindings.size() == s.bindings.size(),
       "every binding survives persistence");
    ok(parsed.bindings[0].action == NavAction::kTrackball &&
           parsed.bindings[0].modifiers == (kNavOption | kNavControl),
       "a reconfigured binding survives persistence");
    std::string bad;
    ok(!parse_navigation_settings("{", &parsed, &bad),
       "malformed preferences fail loudly");
  }

  // ── camera projection / ray / override ────────────────────────────────
  {
    ViewCamera c = oriented_camera();
    Vec3 f, r, u;
    ok(c.basis(&f, &r, &u), "view camera basis is stable");
    ok(near_vec(f, {0, 0, -1}) && near_vec(r, {1, 0, 0}),
       "look-at basis matches the render camera");

    const Ray center = c.ray(0.5, 0.5, 4.0 / 3.0);
    ok(near_vec(center.d, {0, 0, -1}), "center ray is the view direction");
    double pu = 0, pv = 0;
    ok(c.project({0, 0, 0}, 4.0 / 3.0, &pu, &pv) && near(pu, 0.5) &&
           near(pv, 0.5),
       "the target projects to the image centre");

    c.ortho = true;
    c.ortho_width = 4.0;
    const Ray edge = c.ray(1.0, 0.5, 2.0);
    ok(near(edge.o.x, 2.0), "ortho ray origin covers the ortho width");
    ok(near_vec(edge.d, {0, 0, -1}), "ortho rays stay parallel");

    Scene s = make_scene();
    CameraOverride ov;
    ov.enabled = true;
    ov.position = {7, 8, 9};
    ov.target = {1, 1, 1};
    ov.up = {0, 1, 0};
    ov.ortho = true;
    ov.fov = 30.0;
    ov.ortho_width = 12.0;
    EnginePlan plan;
    std::string err;
    build_engine_plan(s, "", &plan, &err, &ov);
    ok(plan.error.empty(), "camera override builds a valid plan");
    ok(near_vec(plan.cam_pos, ov.position) && near_vec(plan.cam_target, ov.target),
       "the plan uses the transient view camera");
    ok(plan.ortho && near(plan.ortho_width, 12.0) && near(plan.fov, 30.0),
       "projection fields come from the override");
    ok(near(plan.fstop, 0.0), "the navigation view disables DOF");
  }

  // ── pan: parallel to the image plane, orientation unchanged ───────────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    Vec3 f0, r0, u0;
    ok(v.camera().basis(&f0, &r0, &u0), "pan camera basis");
    const Vec3 p0 = v.camera().position;
    const Vec3 t0 = v.camera().target;
    const double d0 = (t0 - p0).len();
    ok(v.pan_by(60, -35), "pan moves the camera");
    Vec3 f1, r1, u1;
    ok(v.camera().basis(&f1, &r1, &u1), "pan keeps a valid basis");
    ok(near_vec(f0, f1) && near_vec(u0, u1),
       "pan never changes orientation");
    ok(near((v.camera().target - v.camera().position).len(), d0),
       "pan preserves the target distance");
    const Vec3 delta = v.camera().position - p0;
    ok(std::fabs(delta.dot(f0)) < 1e-9,
       "pan translation stays parallel to the image plane");
    ok(v.free_view(), "panning switches to the free view camera");
  }

  // ── trackball: true arcball, pivot stability, roll, no flips ──────────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    const Vec3 pivot{0, 0, 0};
    const double d0 = (v.camera().position - pivot).len();
    ok(v.begin_navigation(NavAction::kTrackball, 0.5, 0.5),
       "trackball drag begins");
    ok(near_vec(v.active_pivot(), pivot, 1e-6),
       "the stable view target is the default navigation pivot");
    ok(v.drag_navigation(0.70, 0.68, 1.0 / 60.0),
       "trackball rotation changes the camera");
    const Vec3 p1 = v.camera().position;
    ok(near((p1 - pivot).len(), d0, 1e-6),
       "trackball rotation keeps the pivot distance");
    Vec3 f, r, u;
    ok(v.camera().basis(&f, &r, &u), "trackball keeps a valid basis");
    ok(!near_vec(v.camera().up, {0, 1, 0}),
       "trackball rotation can roll; the horizon is not forced upright");
    ok(std::isfinite(p1.x) && std::isfinite(p1.y) && std::isfinite(p1.z),
       "trackball never produces a NaN camera");
    v.end_navigation();
    ok(!v.navigating(), "trackball drag ends cleanly");
    const Vec3 released = v.camera().position;
    (void)released;
  }

  // ── trackball direction: the model follows the cursor (docs/design/32 §2) ─
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    ViewCamera cam;
    cam.position = {0, 0, 5};
    cam.target = {0, 0, 0};
    cam.up = {0, 1, 0};
    v.set_camera(cam);
    ok(v.begin_navigation(NavAction::kTrackball, 0.5, 0.5),
       "direction drag begins");
    ok(v.drag_navigation(0.68, 0.5, 1.0 / 60.0),
       "right drag rotates the camera");
    ok(v.camera().position.x < -1e-6,
       "drag right orbits the camera left so the model follows the cursor");
    v.end_navigation();

    v.set_camera(cam);
    ok(v.begin_navigation(NavAction::kTrackball, 0.5, 0.5),
       "vertical direction drag begins");
    ok(v.drag_navigation(0.5, 0.68, 1.0 / 60.0),
       "up drag rotates the camera");
    ok(v.camera().position.y > 1e-6,
       "drag up lifts the camera over the pivot");
    v.end_navigation();
  }

  // ── explicit pivot and stable pivot through a drag ────────────────────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    ok(v.set_pivot_at(0.5, 0.5), "Option-click can set an explicit pivot");
    ok(v.has_explicit_pivot(), "the pivot is reported");
    const Vec3 explicit_pivot = v.pivot();
    ok(v.begin_navigation(NavAction::kTrackball, 0.5, 0.5),
       "drag with an explicit pivot begins");
    ok(near_vec(v.active_pivot(), explicit_pivot, 1e-9),
       "the explicit pivot is kept for the whole drag");
    v.drag_navigation(0.6, 0.55, 1.0 / 60.0);
    ok(near_vec(v.active_pivot(), explicit_pivot, 1e-9),
       "the active pivot is stable across drag events");
    v.end_navigation();
  }

  // ── zoom: dolly not lens, cursor target, inversion, limits ────────────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    v.clear_pivot();
    const double fov0 = v.camera().fov;
    const double d0 = (v.camera().target - v.camera().position).len();
    ok(v.zoom_by_steps(1.0, 0.5, 0.5), "zoom in moves the camera");
    const double d1 = (v.camera().target - v.camera().position).len();
    ok(d1 < d0, "zoom in reduces the target distance");
    ok(near(v.camera().fov, fov0), "zoom never changes the field of view");
    ok(v.zoom_by_steps(-1.0, 0.5, 0.5), "zoom out moves the camera back");

    for (int i = 0; i < 200; ++i) v.zoom_by_steps(1.0, 0.5, 0.5);
    const double dmin = (v.camera().target - v.camera().position).len();
    ok(dmin >= v.settings().min_distance - 1e-6,
       "zoom respects the minimum distance");
    for (int i = 0; i < 400; ++i) v.zoom_by_steps(-1.0, 0.5, 0.5);
    const double dmax = (v.camera().target - v.camera().position).len();
    ok(dmax <= v.settings().max_distance + 1e-6,
       "zoom respects the maximum distance");

    v.set_camera(oriented_camera());  // back off the distance clamp
    NavigationSettings inv = v.settings();
    inv.inverted_zoom = true;
    v.set_settings(inv);
    const double before = (v.camera().target - v.camera().position).len();
    v.zoom_by_steps(1.0, 0.5, 0.5);
    const double after = (v.camera().target - v.camera().position).len();
    ok(after > before, "inverted zoom reverses the dolly direction");
  }

  // ── wheel smoothing and trackpad pan ──────────────────────────────────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    const double d0 = (v.camera().target - v.camera().position).len();
    ok(v.wheel_zoom(3.0, 0.5, 0.5), "wheel zoom moves immediately");
    const double d1 = (v.camera().target - v.camera().position).len();
    ok(d1 < d0, "wheel up zooms in");
    ok(v.advance(1.0 / 60.0), "wheel momentum settles over the next ticks");
    ok(v.pan_by(20, 10), "trackpad pan is accepted");
  }

  // ── cursor-centred wheel zoom keeps the point under the pointer ───────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    const double aspect = v.aspect();
    const double u = 0.72, w = 0.61;
    const Ray ray = v.camera().ray(u, w, aspect);
    Vec3 fwd;
    ok(v.camera().basis(&fwd, nullptr, nullptr), "cursor zoom basis");
    const double denom = ray.d.dot(fwd);
    ok(std::fabs(denom) > 1e-6, "cursor ray crosses the target plane");
    const double t =
        (v.camera().target - v.camera().position).dot(fwd) / denom;
    const Vec3 target_point = ray.o + ray.d * t;
    double before_u = 0, before_v = 0;
    ok(v.camera().project(target_point, aspect, &before_u, &before_v),
       "cursor target projects before zoom");
    ok(v.wheel_zoom(4.0, u, w), "cursor wheel zoom applies");
    double after_u = 0, after_v = 0;
    ok(v.camera().project(target_point, aspect, &after_u, &after_v),
       "cursor target projects after zoom");
    ok(near(after_u, before_u, 1e-6) && near(after_v, before_v, 1e-6),
       "cursor-centred zoom leaves the pointer point fixed");
  }

  // ── drag actions: pan, zoom, roll ─────────────────────────────────────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    Vec3 f0, r0, u0;
    ok(v.camera().basis(&f0, &r0, &u0), "drag pan basis");
    const Vec3 p0 = v.camera().position;
    const double d0 = (v.camera().target - v.camera().position).len();
    ok(v.begin_navigation(NavAction::kPan, 0.5, 0.5), "pan drag begins");
    ok(v.drag_navigation(0.72, 0.44, 1.0 / 60.0), "pan drag moves the view");
    v.end_navigation();
    Vec3 f1, r1, u1;
    ok(v.camera().basis(&f1, &r1, &u1), "pan drag keeps a basis");
    ok(near_vec(f0, f1) && near_vec(u0, u1),
       "Shift+Option pan drag never changes orientation");
    ok(near((v.camera().target - v.camera().position).len(), d0, 1e-6),
       "pan drag preserves distance");
    ok(!near_vec(v.camera().position, p0), "pan drag translates the eye");

    const double z0 = (v.camera().target - v.camera().position).len();
    const double fov0 = v.camera().fov;
    ok(v.begin_navigation(NavAction::kZoomDrag, 0.5, 0.5),
       "cursor zoom drag begins");
    ok(v.drag_navigation(0.5, 0.70, 1.0 / 60.0),
       "upward cursor zoom drag changes the camera");
    v.end_navigation();
    ok((v.camera().target - v.camera().position).len() < z0,
       "upward cursor zoom drag dollies toward the pivot");
    ok(near(v.camera().fov, fov0), "cursor zoom drag never changes the lens");

    Vec3 f_before, u_before;
    ok(v.camera().basis(&f_before, nullptr, &u_before), "roll drag basis");
    ok(v.begin_navigation(NavAction::kRoll, 0.5, 0.5), "roll drag begins");
    ok(v.drag_navigation(0.72, 0.5, 1.0 / 60.0), "roll drag banks the view");
    v.end_navigation();
    Vec3 f_after, u_after;
    ok(v.camera().basis(&f_after, nullptr, &u_after), "roll drag keeps a basis");
    ok(near_vec(f_before, f_after, 1e-9), "roll keeps the viewing direction");
    ok(!near_vec(u_before, u_after), "roll changes the up vector");
  }

  // ── pivot follows selection; sensitivity and speeds are adjustable ─────
  {
    Scene s = make_scene();
    ViewportSession v = make_session(s);
    v.set_selection({5});
    ok(near_vec(v.pivot(), {1, 2, 3}, 1e-6),
       "the selected bounding-box centre is the default pivot");
    ok(v.begin_navigation(NavAction::kTrackball, 0.5, 0.5),
       "selection-pivot drag begins");
    ok(near_vec(v.active_pivot(), {1, 2, 3}, 1e-6),
       "the selection pivot is pinned for the drag");
    v.end_navigation();
  }

  {
    Scene s = make_view_scene();
    ViewportSession slow = make_session(s);
    ViewportSession fast = make_session(s);
    NavigationSettings fs = fast.settings();
    fs.pan_speed = 2.0;
    fast.set_settings(fs);
    const Vec3 slow0 = slow.camera().position;
    const Vec3 fast0 = fast.camera().position;
    slow.pan_by(40, 0);
    fast.pan_by(40, 0);
    const double slow_move = (slow.camera().position - slow0).len();
    const double fast_move = (fast.camera().position - fast0).len();
    ok(fast_move > slow_move * 1.9 && fast_move < slow_move * 2.1,
       "pan speed scales the image-plane translation");

    ViewportSession a = make_session(s);
    ViewportSession b = make_session(s);
    NavigationSettings bs = b.settings();
    bs.trackball_sensitivity = 2.0;
    b.set_settings(bs);
    a.begin_navigation(NavAction::kTrackball, 0.5, 0.5);
    b.begin_navigation(NavAction::kTrackball, 0.5, 0.5);
    a.drag_navigation(0.62, 0.56, 1.0 / 60.0);
    b.drag_navigation(0.62, 0.56, 1.0 / 60.0);
    Vec3 fa, fb;
    ok(a.camera().basis(&fa, nullptr, nullptr), "base sensitivity basis");
    ok(b.camera().basis(&fb, nullptr, nullptr), "double sensitivity basis");
    ok(fa.dot(fb) < 0.99999, "trackball sensitivity changes the rotation");
  }

  // ── optional horizon lock never constrains the live trackball ──────────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    NavigationSettings st = v.settings();
    st.horizon_lock = true;
    v.set_settings(st);
    ok(v.begin_navigation(NavAction::kTrackball, 0.5, 0.5),
       "horizon-locked trackball begins");
    v.drag_navigation(0.70, 0.68, 1.0 / 60.0);
    Vec3 f_drag, u_drag;
    ok(v.camera().basis(&f_drag, nullptr, &u_drag), "locked drag basis");
    ok(std::fabs(u_drag.dot(f_drag)) < 1e-9,
       "horizon lock does not corrupt the basis mid-drag");
    v.end_navigation();
    Vec3 f, r, u;
    ok(v.camera().basis(&f, &r, &u), "locked release basis");
    ok(std::fabs(u.dot(f)) < 1e-9 && std::fabs(u.dot({0, 1, 0})) > 0.5,
       "optional horizon lock levels the release pose");
  }

  // ── framing, selection, standard views, reset, projection ─────────────
  {
    Scene s = make_scene();
    ViewportSession v = make_session(s);
    Vec3 c;
    double r = 0;
    ok(v.geometry().bounds_all(&c, &r), "geometry bounds are available");
    ok(near_vec(c, {1, 2, 3}, 1e-6), "bounds centre is the object centre");
    ok(r > 1.0, "bounds radius covers the sphere");

    ok(v.frame_all(), "frame all works");
    ok(near_vec(v.camera().target, {1, 2, 3}, 1e-6),
       "frame all aims at the scene bounds");
    ok((v.camera().target - v.camera().position).len() > r,
       "frame all backs the camera off the bounds");

    ok(!v.frame_selected(), "frame selected is refused with no selection");
    ViewportPick pick;
    ok(v.pick_at(0.5, 0.5, &pick) && pick.item_id == 5,
       "the centre pick hits the sphere");
    ok(v.select_at(0.5, 0.5, false), "a click selects the hit object");
    ok(v.selection().size() == 1 && v.is_selected(5),
       "selection carries the document item id");
    ok(v.frame_selected(), "frame selected works");
    ok(near_vec(v.camera().target, {1, 2, 3}, 1e-6),
       "frame selected uses the selected bounding-box centre");

    ok(v.set_standard_view(StandardView::kTop), "top view applies");
    Vec3 f;
    ok(v.camera().basis(&f, nullptr, nullptr) && near_vec(f, {0, -1, 0}),
       "top view looks down");
    ok(v.set_standard_view(StandardView::kFront), "front view applies");
    ok(v.camera().basis(&f, nullptr, nullptr) && near_vec(f, {0, 0, -1}),
       "front view looks along -Z");
    ok(v.set_standard_view(StandardView::kIsometric), "isometric view applies");
    ok(v.camera().basis(&f, nullptr, nullptr) && f.y < 0 && f.z < 0,
       "isometric view is a three-quarter view");

    ok(!v.camera().ortho, "the camera starts perspective");
    ok(v.toggle_projection(), "projection toggles to orthographic");
    ok(v.camera().ortho && v.camera().ortho_width > 0,
       "ortho has a positive width");
    ok(!v.toggle_projection(), "projection toggles back");

    ViewCamera tilted = v.camera();
    tilted.up = {0.8, 0.6, 0};
    v.set_camera(tilted);
    ok(v.restore_horizon(), "restore horizon works");
    Vec3 f2, r2, u2;
    ok(v.camera().basis(&f2, &r2, &u2), "horizon restore keeps a valid basis");
    ok(std::fabs(u2.dot({0, 1, 0})) > 0.5 && std::fabs(u2.dot(f2)) < 1e-9,
       "the restored up vector is upright and perpendicular");

    ok(v.reset_view(s), "reset view re-locks to the render camera");
    ok(!v.free_view(), "reset view leaves the free camera");
    ok(near_vec(v.camera().position, {0, 0, 10}), "reset restores the eye");
  }

  // ── inertia and continuous spin ───────────────────────────────────────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    NavigationSettings st = v.settings();
    st.inertia = 0.8;
    st.damping = 2.0;
    v.set_settings(st);
    ok(v.begin_navigation(NavAction::kInertialRotate, 0.5, 0.5),
       "inertial drag begins");
    v.drag_navigation(0.75, 0.5, 0.05);
    v.end_navigation();
    const Vec3 p0 = v.camera().position;
    ok(v.advance(1.0 / 60.0), "inertia continues after release");
    ok(!near_vec(v.camera().position, p0), "inertia moves the camera");
    int ticks = 0;
    while (v.advance(1.0 / 60.0) && ticks < 2000) ++ticks;
    ok(ticks < 2000, "inertial motion damps to a stop");

    ok(v.toggle_spin(), "continuous spin toggles on");
    const Vec3 p1 = v.camera().position;
    ok(v.advance(1.0 / 30.0), "spin advances the view");
    ok(!near_vec(v.camera().position, p1), "spin rotates around the pivot");
    ok(!v.toggle_spin(), "continuous spin toggles off");
  }

  // ── apply view is an explicit document edit ───────────────────────────
  {
    Scene s = make_view_scene();
    ViewportSession v = make_session(s);
    ViewCamera applied = v.camera();
    applied.position = {4, 5, 6};
    applied.target = {1, 2, 3};
    applied.up = {0, 1, 0};
    v.set_camera(applied);
    std::string err;
    ok(v.apply_view(&s, &err), "apply view writes the render camera");
    ok(near_vec(s.eval_vec3(*s.find_first("Camera"), "position", {}),
                {4, 5, 6}),
       "applied eye position lands in the document");
    ok(near_vec(s.eval_vec3(*s.find_first("Camera"), "target", {}),
                {1, 2, 3}),
       "applied target lands in the document");

    // Navigating alone never edits the document.
    const std::string before = s.dump_to_text();
    v.begin_navigation(NavAction::kTrackball, 0.5, 0.5);
    v.drag_navigation(0.6, 0.6, 1.0 / 60.0);
    v.end_navigation();
    ok(s.dump_to_text() == before,
       "navigation never modifies scene geometry or camera channels");
  }

  std::printf("viewport_smoke: PASS (%d checks)\n", checks);
  return 0;
}
