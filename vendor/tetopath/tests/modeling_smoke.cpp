// tetopath — modeling tools gate (docs/design/31-modeling-tools.md).
//
// Headless checks for strict surface focus, pivot/camera separation, component
// selection and geometric centres, frame vs focus, move/rotate/scale math,
// snapping that drives the actual transform, cancellation, and history.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#include "tetopath/modeling.h"
#include "tetopath/plan.h"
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

void write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
}

// A 2x2 quad grid in the z=0 plane: 9 welded vertices, 8 triangles, 16 edges.
void write_grid_obj() {
  write_text("build/modeling_grid.obj",
             "v 0 0 0\n"
             "v 1 0 0\n"
             "v 2 0 0\n"
             "v 0 1 0\n"
             "v 1 1 0\n"
             "v 2 1 0\n"
             "v 0 2 0\n"
             "v 1 2 0\n"
             "v 2 2 0\n"
             "f 1 2 5 4\n"
             "f 2 3 6 5\n"
             "f 4 5 8 7\n"
             "f 5 6 9 8\n");
}

Scene make_scene(bool with_sphere) {
  Scene s;
  Item& kernel = s.add(1, "KernelSettings", "kernelSettings");
  kernel.channel("mode") = cstr("PathTracer");
  kernel.channel("resolution") = cstr("0x0");
  Item& cam = s.add(2, "Camera", "camera");
  cam.channel("position") = cvec({1, 1, 5});
  cam.channel("target") = cvec({1, 1, 0});
  cam.channel("up") = cvec({0, 1, 0});
  cam.channel("fov") = cnum(90.0);
  cam.channel("fStop") = cnum(0.0);
  Item& mesh = s.add(10, "MeshRef", "grid");
  mesh.channel("meshFile") = cstr("build/modeling_grid.obj");
  if (with_sphere) {
    Item& sphere = s.add(5, "Sphere", "ball");
    sphere.channel("center") = cvec({5, 2, 3});
    sphere.channel("radius") = cnum(1.0);
  }
  s.rebuild_index();
  return s;
}

ViewportSession make_session(const Scene& s) {
  ViewportSession v;
  v.set_viewport(800, 600, 4.0 / 3.0);
  v.set_settings(NavigationSettings::defaults());
  v.refresh(s, "", true);
  v.reset_view(s);
  return v;
}

void project(const ViewCamera& cam, double aspect, const Vec3& p, double* u,
             double* v) {
  ok(cam.project(p, aspect, u, v), "world point projects into the viewport");
}

Vec3 item_position(const Scene& s, uint64_t id) {
  ObjectTransform t;
  if (!read_object_transform(s, id, &t)) return Vec3{1e30, 1e30, 1e30};
  return t.position;
}
Vec3 item_rotation(const Scene& s, uint64_t id) {
  ObjectTransform t;
  if (!read_object_transform(s, id, &t)) return Vec3{1e30, 1e30, 1e30};
  return t.rotation_deg;
}
Vec3 item_scale(const Scene& s, uint64_t id) {
  ObjectTransform t;
  if (!read_object_transform(s, id, &t)) return Vec3{1e30, 1e30, 1e30};
  return t.scale;
}

}  // namespace

int main() {
  write_grid_obj();

  // ── catalog + preference persistence ──────────────────────────────────
  {
    ok(transform_mode_from_id("move") == TransformMode::kMove &&
           std::string(transform_mode_id(TransformMode::kScale)) == "scale",
       "transform mode ids round-trip");
    ok(transform_axis_from_id("xz") == TransformAxis::kXZ &&
           std::string(transform_axis_label(TransformAxis::kXZ)) == "XZ",
       "transform axis ids round-trip");
    ok(std::string(selection_mode_label(SelectionMode::kFace)) == "Face",
       "selection mode labels");

    ModelingSettings s = ModelingSettings::defaults();
    s.selection_mode = SelectionMode::kEdge;
    s.snap_enabled = true;
    s.snap_targets = kSnapVertex | kSnapSurface;
    s.grid_size = 0.125;
    s.angle_increment_deg = 5.0;
    s.scale_increment = 0.25;
    s.focus_distance = 2.5;
    s.min_focus_distance = 0.2;
    s.snap_align_normal = true;
    s.show_pivot_marker = false;
    s.move_key = "W";
    const std::string text = serialize_modeling_settings(s);
    ModelingSettings parsed;
    std::string err;
    ok(parse_modeling_settings(text, &parsed, &err),
       "modeling preferences parse");
    ok(parsed.selection_mode == SelectionMode::kEdge &&
           parsed.snap_targets == (kSnapVertex | kSnapSurface) &&
           near(parsed.grid_size, 0.125) &&
           near(parsed.angle_increment_deg, 5.0) &&
           near(parsed.scale_increment, 0.25) &&
           near(parsed.focus_distance, 2.5) && parsed.snap_align_normal &&
           !parsed.show_pivot_marker && parsed.move_key == "w",
       "modeling preferences survive a round trip");
  }

  // ── surface focus, strict miss, camera/pivot separation ───────────────
  {
    const Scene scene = make_scene(false);
    ViewportSession v = make_session(scene);
    const ViewCamera before = v.camera();
    const Vec3 mesh_position = item_position(scene, 10);

    const Vec3 surface_point{0.2, 0.6, 0.0};
    double u = 0, vv = 0;
    project(before, v.aspect(), surface_point, &u, &vv);
    ViewportPick hit;
    ok(v.set_pivot_from_surface(u, vv, &hit),
       "surface focus hits the mesh under the cursor");
    ok(near_vec(hit.point, surface_point, 1e-6),
       "surface focus reports the precise world hit point");
    ok(near(hit.normal.z, 1.0, 1e-6), "surface focus reports a geometric normal");
    ok(near_vec(v.pivot(), surface_point, 1e-6),
       "the surface hit becomes the navigation pivot");
    ok(v.has_explicit_pivot(), "the pivot is explicit after a surface focus");
    ok(near_vec(v.camera().position, before.position) &&
           near_vec(v.camera().target, before.target) &&
           near_vec(v.camera().up, before.up) && near(v.camera().fov, before.fov),
       "changing the pivot does not move or rotate the camera");
    ok(near_vec(item_position(scene, 10), mesh_position),
       "changing the pivot does not move the mesh");

    // A miss keeps the pivot and the camera exactly as they were.
    const ViewCamera kept_camera = v.camera();
    const Vec3 kept_pivot = v.pivot();
    ViewportPick miss;
    ok(!v.set_pivot_from_surface(0.01, 0.99, &miss),
       "a sky click does not move the pivot");
    ok(near_vec(v.pivot(), kept_pivot), "the old pivot survives a miss");
    ok(near_vec(v.camera().position, kept_camera.position),
       "a missed focus click leaves the camera alone");

    // The existing trackball now orbits the new pivot.
    const double dist_before = (v.camera().position - v.pivot()).len();
    const ViewCamera orbit_before = v.camera();
    ok(v.begin_navigation(NavAction::kTrackball, u, vv),
       "trackball navigation starts over the new pivot");
    ok(v.drag_navigation(u + 0.18, vv + 0.05, 0.016),
       "trackball drag rotates the view");
    v.end_navigation();
    ok(near((v.camera().position - v.pivot()).len(), dist_before, 1e-6),
       "the trackball keeps the distance to the new pivot");
    ok(!near_vec(v.camera().position, orbit_before.position),
       "the camera actually orbited the new pivot");
  }

  // ── approach / explicit align commands ────────────────────────────────
  {
    const Scene scene = make_scene(false);
    ViewportSession v = make_session(scene);
    double u = 0, vv = 0;
    project(v.camera(), v.aspect(), Vec3{0.5, 0.5, 0}, &u, &vv);
    ok(v.set_pivot_from_surface(u, vv), "approach starts from a surface pivot");
    const Vec3 target = v.pivot();
    ok(v.approach_pivot(0.8, 0.2), "the optional move-closer command runs");
    ok(near((v.camera().position - target).len(), 0.8, 1e-6),
       "move-closer uses the configured focus distance");
    ok(near_vec(v.camera().target, target, 1e-6),
       "move-closer keeps the focus point as the target");
    ok(v.approach_pivot(0.001, 0.2), "move-closer clamps to the safe minimum");
    ok(near((v.camera().position - target).len(), 0.2, 1e-6),
       "the safe minimum prevents crossing the surface");

    ViewportSession a = make_session(scene);
    project(a.camera(), a.aspect(), Vec3{1.1, 0.9, 0}, &u, &vv);
    ok(a.align_view_to_surface(u, vv, 1.2, 0.05),
       "Align View to Surface is an explicit command");
    const Vec3 look = (a.camera().target - a.camera().position).normalize();
    ok(look.dot(Vec3{0, 0, 1}) < -0.99,
       "aligning to the surface faces the geometric normal");
    ok(near((a.camera().position - a.pivot()).len(), 1.2, 1e-6),
       "aligning to the surface respects the focus distance");
  }

  // ── focus selection vs frame selection ────────────────────────────────
  {
    const Scene scene = make_scene(false);
    ViewportSession v = make_session(scene);
    v.set_selection({10});
    double u = 0, vv = 0;
    project(v.camera(), v.aspect(), Vec3{0.1, 0.2, 0}, &u, &vv);
    ok(v.set_pivot_from_surface(u, vv), "off-centre pivot before focus");
    const ViewCamera before = v.camera();
    ok(v.focus_selection(), "focus selection sets a pivot");
    ok(near_vec(v.pivot(), Vec3{1, 1, 0}, 1e-6),
       "object focus uses the world-space bounds centre");
    ok(near_vec(v.camera().position, before.position) &&
           near_vec(v.camera().target, before.target),
       "focus selection does not move the camera");

    Vec3 center;
    double radius = 0;
    ok(v.geometry().bounds_for({10}, &center, &radius), "selection has bounds");
    ViewportSession f = make_session(scene);
    f.set_selection({10});
    const ViewCamera pre_frame = f.camera();
    ok(f.frame_selected(), "frame selection changes the camera");
    ok(near_vec(f.camera().target, center, 1e-6),
       "frame selection centres the camera on the selection");
    ok(!near_vec(f.camera().position, pre_frame.position),
       "frame selection moves the eye to fit the selection");
    ok(near_vec(f.pivot(), center, 1e-6), "frame selection also sets the pivot");

    ViewportSession all = make_session(scene);
    ok(all.frame_all(), "frame all frames every renderable item");
  }

  // ── component selection: vertex / edge / face ─────────────────────────
  {
    const Scene scene = make_scene(false);
    ViewportSession v = make_session(scene);

    v.set_selection_mode(SelectionMode::kVertex);
    ok(v.selection_mode() == SelectionMode::kVertex, "vertex mode is active");
    double u = 0, vv = 0;
    // Slightly inside the top-right quad, nearest the shared centre vertex.
    project(v.camera(), v.aspect(), Vec3{1.05, 1.05, 0}, &u, &vv);
    ok(v.select_component_at(u, vv, false), "a click selects a vertex");
    ok(v.component_selection().size() == 1 &&
           v.component_selection()[0].mode == SelectionMode::kVertex,
       "the vertex selection is recorded");
    Vec3 c;
    ok(v.component_center(&c), "the vertex has a geometric centre");
    ok(near_vec(c, Vec3{1, 1, 0}, 1e-6), "the centre is the clicked vertex");
    const ViewCamera before_focus = v.camera();
    ok(v.focus_selection(), "component focus sets the pivot");
    ok(near_vec(v.pivot(), c, 1e-6) &&
           near_vec(v.camera().position, before_focus.position),
       "component focus uses the component centre and leaves the camera");

    v.set_selection_mode(SelectionMode::kEdge);
    project(v.camera(), v.aspect(), Vec3{0.5, 0.15, 0}, &u, &vv);
    ok(v.select_component_at(u, vv, false), "a click selects an edge");
    ok(v.component_center(&c) && near_vec(c, Vec3{0.5, 0, 0}, 1e-6),
       "edge focus uses the edge midpoint");

    v.set_selection_mode(SelectionMode::kFace);
    project(v.camera(), v.aspect(), Vec3{0.5, 0.2, 0}, &u, &vv);
    ok(v.select_component_at(u, vv, false), "a click selects a face");
    ok(v.component_center(&c) &&
           near_vec(c, Vec3{2.0 / 3.0, 1.0 / 3.0, 0}, 1e-6),
       "face focus uses the triangle centroid");

    v.set_selection_mode(SelectionMode::kObject);
    ok(v.component_selection().empty(), "switching to object mode clears components");
  }

  // ── move: free, cancel, confirm, history, snapping ────────────────────
  {
    Scene scene = make_scene(false);
    ViewportSession v = make_session(scene);
    const ViewCamera cam = v.camera();
    ModelingSettings ms = ModelingSettings::defaults();
    ms.snap_enabled = false;

    TransformSession t;
    ok(t.begin(&scene, v.geometry(), {10}, TransformMode::kMove,
               TransformAxis::kNone, cam, v.aspect(), 0.5, 0.5, ms),
       "a free move starts");
    ok(t.update(&scene, v.geometry(), cam, v.aspect(), 0.75, 0.5, false,
                cam.target),
       "a free move updates the scene");
    const double expected = (0.75 * 2.0 - 1.0) * 1.0 * (4.0 / 3.0) * 5.0;
    ok(near(item_position(scene, 10).x, expected, 1e-6),
       "free movement follows the view plane");
    ok(near(item_position(scene, 10).y, 0.0, 1e-6) &&
           near(item_position(scene, 10).z, 0.0, 1e-6),
       "free movement stays in the view plane");
    ok(near(t.readout().delta.x, expected, 1e-6),
       "the numeric readout reports the translation");
    ok(t.cancel(&scene), "cancel restores the pre-gesture state");
    ok(near_vec(item_position(scene, 10), Vec3{0, 0, 0}),
       "cancel restores the original transform");
    ok(!t.active(), "cancel ends the gesture");

    const Scene saved = clone_scene(scene);
    ModelingHistory history(&scene);
    ok(t.begin(&scene, v.geometry(), {10}, TransformMode::kMove,
               TransformAxis::kNone, cam, v.aspect(), 0.5, 0.5, ms),
       "second move starts");
    ok(t.update(&scene, v.geometry(), cam, v.aspect(), 0.7, 0.5, false,
                cam.target),
       "second move applies");
    ok(t.confirm(&scene), "confirm keeps the preview and ends the gesture");
    ok(history.record(scene), "the confirmed transform becomes one undo step");
    ok(history.can_undo(), "the modeling history has an undo step");
    ok(history.undo(&scene), "modeling undo runs");
    ok(near_vec(item_position(scene, 10), Vec3{0, 0, 0}),
       "undo restores the original object transform");
    ok(history.redo(&scene), "modeling redo runs");
    ok(near(item_position(scene, 10).x, (0.7 * 2.0 - 1.0) * (4.0 / 3.0) * 5.0,
             1e-6),
       "redo reapplies the confirmed transform");
  }

  // ── axis-constrained move + grid snap drives the real value ───────────
  {
    Scene scene = make_scene(false);
    ViewportSession v = make_session(scene);
    const ViewCamera cam = v.camera();
    ModelingSettings ms = ModelingSettings::defaults();
    ms.snap_enabled = true;
    ms.snap_targets = kSnapGrid;
    ms.grid_size = 0.5;

    TransformSession t;
    ok(t.begin(&scene, v.geometry(), {10}, TransformMode::kMove,
               TransformAxis::kNone, cam, v.aspect(), 0.5, 0.5, ms),
       "snapped move starts");
    ok(t.update(&scene, v.geometry(), cam, v.aspect(), 0.53, 0.5, false,
                cam.target),
       "snapped move updates");
    ok(near(item_position(scene, 10).x, 0.5, 1e-9),
       "grid snapping changes the transform value, not just the readout");
    ok(t.readout().snapped, "the readout reports that the value snapped");
    ok(t.snap().visible && t.snap().label == "grid",
       "a snap indicator is exposed at the grid target");
  }

  // ── vertex / edge / surface snapping moves the object onto the hit ────
  {
    Scene scene = make_scene(true);
    ViewportSession v = make_session(scene);
    const ViewCamera cam = v.camera();
    ModelingSettings ms = ModelingSettings::defaults();
    ms.snap_enabled = true;

    double u = 0, vv = 0;
    project(cam, v.aspect(), Vec3{1.05, 1.05, 0}, &u, &vv);
    ms.snap_targets = kSnapVertex;
    TransformSession t;
    ok(t.begin(&scene, v.geometry(), {5}, TransformMode::kMove,
               TransformAxis::kNone, cam, v.aspect(), u, vv, ms),
       "vertex-snap move starts");
    ok(t.update(&scene, v.geometry(), cam, v.aspect(), u, vv, false,
                cam.target),
       "vertex-snap move updates");
    ok(near_vec(item_position(scene, 5), Vec3{1, 1, 0}, 1e-6),
       "vertex snapping places the object origin on the vertex");
    ok(t.snap().label == "vertex", "the snap indicator names the vertex");

    Scene scene2 = make_scene(true);
    ViewportSession v2 = make_session(scene2);
    project(cam, v2.aspect(), Vec3{0.5, 0.15, 0}, &u, &vv);
    ms.snap_targets = kSnapEdge;
    TransformSession e;
    ok(e.begin(&scene2, v2.geometry(), {5}, TransformMode::kMove,
               TransformAxis::kNone, cam, v2.aspect(), u, vv, ms),
       "edge-snap move starts");
    ok(e.update(&scene2, v2.geometry(), cam, v2.aspect(), u, vv, false,
                cam.target),
       "edge-snap move updates");
    ok(near_vec(item_position(scene2, 5), Vec3{0.5, 0, 0}, 1e-6),
       "edge snapping places the object origin on the edge");
    ok(e.snap().label == "edge", "the snap indicator names the edge");

    Scene scene3 = make_scene(true);
    ViewportSession v3 = make_session(scene3);
    project(cam, v3.aspect(), Vec3{0.3, 0.4, 0}, &u, &vv);
    ms.snap_targets = kSnapSurface;
    TransformSession s;
    ok(s.begin(&scene3, v3.geometry(), {5}, TransformMode::kMove,
               TransformAxis::kNone, cam, v3.aspect(), u, vv, ms),
       "surface-snap move starts");
    ok(s.update(&scene3, v3.geometry(), cam, v3.aspect(), u, vv, false,
                cam.target),
       "surface-snap move updates");
    ok(near_vec(item_position(scene3, 5), Vec3{0.3, 0.4, 0}, 1e-5),
       "surface snapping aligns the object with the surface hit");
    ok(s.snap().label == "surface", "the snap indicator names the surface");
    ok(near(s.snap().normal.z, 1.0, 1e-6),
       "surface snapping exposes the target normal");
  }

  // ── rotate: axis math and angular snapping ────────────────────────────
  {
    Scene scene = make_scene(false);
    ViewportSession v = make_session(scene);
    const ViewCamera cam = v.camera();
    ModelingSettings ms = ModelingSettings::defaults();
    ms.snap_enabled = true;
    ms.angle_increment_deg = 15.0;

    TransformSession t;
    ok(t.begin(&scene, v.geometry(), {10}, TransformMode::kRotate,
               TransformAxis::kZ, cam, v.aspect(), 0.35, 0.5, ms),
       "a Z rotation starts");
    ok(t.update(&scene, v.geometry(), cam, v.aspect(), 0.02, 0.5, false,
                cam.target),
       "the rotation updates");
    const Vec3 rot = item_rotation(scene, 10);
    ok(std::fabs(rot.z - std::round(rot.z / 15.0) * 15.0) < 1e-6,
       "rotation snapping lands on a 15 degree multiple");
    ok(std::fabs(rot.z) > 1e-6, "the rotation actually changed the object");
    ok(near(rot.x, 0.0) && near(rot.y, 0.0),
       "a Z rotation leaves the other Euler angles alone");
    ok(near_vec(t.readout().rotation_deg, Vec3{0, 0, rot.z}, 1e-9),
       "the rotation readout reports the Z angle");
    ok(t.snap().label == "angle", "the snap indicator names the angle");

    // Without snapping the gesture is free and cancel restores everything.
    ModelingSettings free = ModelingSettings::defaults();
    TransformSession c;
    Scene reset = make_scene(false);
    ok(c.begin(&reset, v.geometry(), {10}, TransformMode::kRotate,
               TransformAxis::kZ, cam, v.aspect(), 0.35, 0.5, free),
       "a free rotation starts");
    ok(c.update(&reset, v.geometry(), cam, v.aspect(), 0.9, 0.2, false,
                cam.target),
       "the free rotation updates");
    ok(c.cancel(&reset) && near_vec(item_rotation(reset, 10), Vec3{0, 0, 0}),
       "cancelling a rotation restores the original Euler angles");
  }

  // ── scale: uniform + increment snapping + cancellation ────────────────
  {
    Scene scene = make_scene(false);
    ViewportSession v = make_session(scene);
    const ViewCamera cam = v.camera();
    ModelingSettings ms = ModelingSettings::defaults();
    ms.snap_enabled = true;
    ms.scale_increment = 0.1;

    TransformSession t;
    ok(t.begin(&scene, v.geometry(), {10}, TransformMode::kScale,
               TransformAxis::kNone, cam, v.aspect(), 0.5, 0.5, ms),
       "a uniform scale starts");
    ok(t.update(&scene, v.geometry(), cam, v.aspect(), 0.7, 0.5, false,
                cam.target),
       "the scale updates");
    const Vec3 scale = item_scale(scene, 10);
    ok(near(scale.x, scale.y) && near(scale.y, scale.z),
       "unconstrained scaling stays uniform");
    ok(std::fabs(scale.x - std::round(scale.x / 0.1) * 0.1) < 1e-6,
       "scale snapping lands on a 0.1 increment");
    ok(scale.x > 1.0, "the scale actually changed the object");
    ok(t.snap().label == "scale", "the snap indicator names the scale");
    ok(t.cancel(&scene) && near_vec(item_scale(scene, 10), Vec3{1, 1, 1}),
       "cancelling a scale restores the original scale");

    TransformSession axis;
    ok(axis.begin(&scene, v.geometry(), {10}, TransformMode::kScale,
                  TransformAxis::kX, cam, v.aspect(), 0.5, 0.5, ms),
       "an X-constrained scale starts");
    ok(axis.update(&scene, v.geometry(), cam, v.aspect(), 0.7, 0.5, false,
                   cam.target),
       "the axis scale updates");
    const Vec3 axis_scale = item_scale(scene, 10);
    ok(near(axis_scale.y, 1.0) && near(axis_scale.z, 1.0),
       "axis-constrained scaling leaves the other axes alone");
    ok(!near(axis_scale.x, 1.0), "the constrained axis did change");
  }

  // ── history is independent of the live scene and clones safely ────────
  {
    Scene scene = make_scene(false);
    ModelingHistory h(&scene);
    ok(!h.can_undo() && !h.can_redo(), "a fresh history has no steps");
    Item* mesh = scene.get(10);
    ok(mesh != nullptr, "the mesh item is present");
    mesh->channel("position").type = Channel::kColor;
    mesh->channel("position").v = {4, 5, 6};
    ok(h.record(scene), "a document edit records");
    ok(h.can_undo() && !h.can_redo(), "one step: undo only");
    ok(h.undo(&scene) && near_vec(item_position(scene, 10), Vec3{0, 0, 0}),
       "undo returns to the recorded baseline");
    ok(h.can_redo(), "redo is available after undo");
    ok(h.redo(&scene) && near_vec(item_position(scene, 10), Vec3{4, 5, 6}),
       "redo restores the edit");
    h.reset(scene);
    ok(!h.can_undo() && !h.can_redo(), "reset drops the history");
  }

  std::printf("modeling_smoke: %d checks passed\n", checks);
  return 0;
}
