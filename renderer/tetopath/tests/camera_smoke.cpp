// tetopath — render-camera gate (docs/design/25-render-camera.md §9).
//
// Headless CPU checks for selection, basis errors, focal-length projection,
// framing/ortho/aperture channels, DOF validation, and the camera form.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

#include "tetopath/camera.h"
#include "tetopath/live.h"
#include "tetopath/plan.h"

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

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

Channel flt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

Channel integer(long long v) {
  Channel c;
  c.type = Channel::kInt;
  c.i = v;
  return c;
}

Channel str(std::string v) {
  Channel c;
  c.type = Channel::kString;
  c.s = std::move(v);
  return c;
}

Channel boolean(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}

Channel vec(double x, double y, double z) {
  Channel c;
  c.type = Channel::kColor;
  c.v = {x, y, z};
  return c;
}

Item& add_camera(Scene& s, uint64_t id, const std::string& name,
                 const char* pos = "0 1.2 4.5") {
  (void)pos;
  Item& cam = s.add(id, "Camera", name);
  cam.channel("position") = vec(0.0, 1.2, 4.5);
  cam.channel("target") = vec(0.0, 0.5, 0.0);
  cam.channel("up") = vec(0.0, 1.0, 0.0);
  return cam;
}

Item& add_kernel(Scene& s) {
  Item& ks = s.add(1, "KernelSettings", "kernelSettings");
  ks.channel("mode") = str("PathTracer");
  ks.channel("resolution") = str("0x0");
  return ks;
}

// `build_engine_plan` refuses a scene with nothing to render; camera tests
// still need one shape so the camera contract, not the shape gate, is tested.
void add_shape(Scene& s) {
  Item& sphere = s.add(90, "Sphere", "shape");
  sphere.channel("radius") = flt(0.5);
}

bool plan_ok(const Scene& s, EnginePlan* out) {
  std::string err;
  build_engine_plan(s, "", out, &err);
  return out->error.empty() && err.empty();
}

bool plan_fails(const Scene& s, const char* needle) {
  EnginePlan p;
  std::string err;
  build_engine_plan(s, "", &p, &err);
  return p.error.find(needle) != std::string::npos;
}

}  // namespace

int main() {
  // ── selection ──────────────────────────────────────────────────────────
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    add_camera(s, 2, "A");
    add_camera(s, 3, "B");
    EnginePlan p;
    ok(plan_ok(s, &p), "empty selector is accepted");
    ok(p.cam_name == "A", "empty selector picks the first Camera");

    s.find_first("KernelSettings")->channel("camera") = str("B");
    ok(plan_ok(s, &p), "named selector is accepted");
    ok(p.cam_name == "B", "named selector picks that Camera");

    s.find_first("KernelSettings")->channel("camera") = str("missing");
    ok(plan_fails(s, "no Camera item named 'missing'"),
       "missing camera name fails loudly");

    add_camera(s, 4, "B");
    s.find_first("KernelSettings")->channel("camera") = str("B");
    ok(plan_fails(s, "ambiguous"), "duplicate names fail loudly");
  }

  // ── default camera when no Camera item exists ──────────────────────────
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    EnginePlan p;
    ok(plan_ok(s, &p), "no Camera item uses the built-in default");
    ok(p.cam_name.empty(), "default camera has no name");
    ok(near(p.cam_pos.x, 0.0) && near(p.cam_pos.y, 1.2) &&
           near(p.cam_pos.z, 4.5),
       "default eye matches EnginePlan defaults");
  }

  // ── basis ──────────────────────────────────────────────────────────────
  {
    EnginePlan p;
    p.cam_pos = {0, 0, 5};
    p.cam_target = {0, 0, 0};
    p.cam_up = {0, 1, 0};
    Vec3 f, r, u;
    std::string err;
    ok(camera_basis(p, &f, &r, &u, &err), "standard camera basis");
    ok(near(f.z, -1.0), "forward points at the target");
    ok(near(r.x, 1.0), "right = fwd x up");
    ok(near(u.y, 1.0), "up = right x fwd");

    p.cam_up = {0, 1, 1};  // not perpendicular: still a valid hint
    ok(camera_basis(p, &f, &r, &u, &err), "non-orthogonal up hint works");

    p.cam_target = {0, 0, 0};
    p.cam_up = {0, 0, 1};
    ok(!camera_basis(p, &f, &r, &u, &err), "parallel up hint fails");
    ok(err.find("parallel") != std::string::npos, "parallel error names the cause");

    p.cam_target = p.cam_pos;
    ok(!camera_basis(p, &f, &r, &u, &err), "coincident target fails");
  }

  // ── focal length canonical vs legacy fov fallback ──────────────────────
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("focalLength") = flt(35.0);
    cam.channel("filmWidth") = flt(36.0);
    EnginePlan p;
    ok(plan_ok(s, &p), "lens camera builds");
    ok(p.focal_canonical, "focalLength channel makes focal canonical");
    const double aspect = 4.0 / 3.0;
    const double want = (36.0 / (2.0 * 35.0)) / aspect;
    ok(near(camera_half_height_tangent(p, aspect), want),
       "focal + film width drive the vertical half-tangent");
    ok(p.film_w_mm == 36.0, "film width is stored");

    Scene legacy;
    add_kernel(legacy);
    add_shape(legacy);
    Item& lc = add_camera(legacy, 2, "L");
    lc.channel("fov") = flt(40.0);
    EnginePlan lp;
    ok(plan_ok(legacy, &lp), "legacy camera builds");
    ok(!lp.focal_canonical, "absent focalLength keeps the legacy path");
    ok(near(camera_half_height_tangent(lp, 1.5), std::tan(20.0 * M_PI / 180.0)),
       "legacy vertical fov is used");
  }

  // ── framing, ortho, and aperture channels ─────────────────────────────
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("lensShiftX") = flt(0.25);
    cam.channel("lensShiftY") = flt(-0.5);
    cam.channel("lensDistortion") = flt(0.35);
    cam.channel("nearClipDepth") = flt(0.25);
    cam.channel("farClipDepth") = flt(80.0);
    cam.channel("projection") = str("Orthographic");
    cam.channel("orthoWidth") = flt(8.0);
    cam.channel("apertureAspect") = flt(2.0);
    cam.channel("apertureBlades") = integer(6);
    cam.channel("apertureRotation") = flt(15.0);
    cam.channel("apertureRoundedness") = flt(0.5);
    EnginePlan p;
    ok(plan_ok(s, &p), "shaped camera builds");
    ok(p.ortho, "orthographic projection is read");
    ok(near(p.ortho_width, 8.0), "ortho width is read");
    ok(near(p.lens_shift_x, 0.25) && near(p.lens_shift_y, -0.5),
       "lens shift is read");
    ok(near(p.lens_distortion, 0.35), "lens distortion is read");
    ok(near(p.near_clip, 0.25) && near(p.far_clip, 80.0),
       "near/far clip is read");
    ok(p.optical_vignette_distance == 0.0 && p.optical_vignette_scale == 1.0,
       "optical vignette defaults to the unbounded lens");
    ok(!p.seidel_aberrations && p.spherical_aberration == 0.0 &&
           p.coma == 0.0 && p.astigmatism == 0.0 &&
           p.field_curvature == 0.0,
       "Seidel aberrations default to the historical thin lens");
    ok(near(p.aperture_aspect, 2.0) && p.aperture_blades == 6 &&
           near(p.aperture_rotation_deg, 15.0) &&
           near(p.aperture_roundedness, 0.5),
       "aperture shape is read");
  }

  // ── C3f aperture edge + central obstruction ───────────────────────────
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    EnginePlan p;
    ok(plan_ok(s, &p), "default bokeh shaping builds");
    ok(p.aperture_edge == 0.0 && p.central_obstruction == 0.0,
       "edge softness and central obstruction default off");

    cam.channel("apertureEdge") = flt(0.6);
    cam.channel("centralObstruction") = flt(0.4);
    ok(plan_ok(s, &p) && near(p.aperture_edge, 0.6) &&
           near(p.central_obstruction, 0.4),
       "edge softness and central obstruction are read");

    cam.channel("apertureBlades") = integer(6);
    ok(plan_fails(s, "centralObstruction"),
       "central obstruction on a polygonal aperture fails loudly");

    cam.channel("apertureBlades") = integer(0);
    cam.channel("apertureEdge") = flt(1.5);
    ok(plan_fails(s, "apertureEdge"), "edge softness above 1 fails loudly");
    cam.channel("apertureEdge") = flt(-0.1);
    ok(plan_fails(s, "apertureEdge"), "negative edge softness fails loudly");
    cam.channel("apertureEdge") = flt(std::nan(""));
    ok(plan_fails(s, "apertureEdge"),
       "non-finite edge softness fails loudly");

    cam.channel("apertureEdge") = flt(0.5);
    cam.channel("centralObstruction") = flt(1.0);
    ok(plan_fails(s, "centralObstruction"),
       "central obstruction at or above 1 fails loudly");
    cam.channel("centralObstruction") = flt(-0.1);
    ok(plan_fails(s, "centralObstruction"),
       "negative central obstruction fails loudly");
    cam.channel("centralObstruction") = flt(std::nan(""));
    ok(plan_fails(s, "centralObstruction"),
       "non-finite central obstruction fails loudly");
  }

  // ── pixel aspect + perspective correction ──────────────────────────────
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    EnginePlan p;
    ok(plan_ok(s, &p), "default square-pixel camera builds");
    ok(near(p.pixel_aspect, 1.0), "pixel aspect defaults to square");
    ok(!p.perspective_correction && near(p.perspective_shift_y, 0.0),
       "perspective correction defaults off");

    cam.channel("pixelAspectRatio") = flt(2.0);
    cam.channel("perspectiveCorrection") = boolean(true);
    ok(plan_ok(s, &p) && near(p.pixel_aspect, 2.0) && p.perspective_correction,
       "pixel aspect and perspective correction are read");

    cam.channel("pixelAspectRatio") = flt(0.0);
    ok(plan_fails(s, "pixelAspectRatio"), "zero pixel aspect fails loudly");
    cam.channel("pixelAspectRatio") = flt(-1.0);
    ok(plan_fails(s, "pixelAspectRatio"), "negative pixel aspect fails loudly");
    cam.channel("pixelAspectRatio") = flt(std::nan(""));
    ok(plan_fails(s, "pixelAspectRatio"),
       "non-finite pixel aspect fails loudly");

    // Leveling keeps verticals parallel: the corrected forward has no
    // component along a vertical up hint, while the disabled camera keeps the
    // original downward aim.
    EnginePlan level;
    level.cam_pos = {0.0, 3.0, 5.0};
    level.cam_target = {0.0, 1.0, 0.0};
    level.cam_up = {0.0, 1.0, 0.0};
    level.perspective_correction = true;
    Vec3 f, r, u;
    std::string err;
    ok(camera_basis(level, &f, &r, &u, &err),
       "perspective-corrected basis builds");
    ok(near(f.y, 0.0), "correction levels the forward axis");
    ok(near(u.y, 1.0) && near(r.y, 0.0),
       "correction keeps the up hint vertical");

    // Auto shift puts the document target back at the image center: the
    // target's tangent coordinate equals the applied film shift.
    const double half_h = 0.5;
    const double shift = camera_perspective_shift_y(level, f, u, half_h);
    const Vec3 aim = level.cam_target - level.cam_pos;
    const double target_v = (aim.dot(u) / aim.dot(f)) / half_h;
    ok(near(target_v, shift), "auto shift centers the target");
    ok(shift < 0.0, "a downward target shifts the film down");

    level.perspective_correction = false;
    ok(camera_perspective_shift_y(level, f, u, half_h) == 0.0,
       "disabled correction applies no shift");

    // Orthographic projection ignores the correction entirely.
    EnginePlan ortho = level;
    ortho.ortho = true;
    ortho.perspective_correction = true;
    ok(camera_basis(ortho, &f, &r, &u, &err),
       "orthographic basis ignores correction");
    ok(std::fabs(f.y) > 1e-6, "orthographic projection keeps the aim");
    ok(camera_perspective_shift_y(ortho, f, u, half_h) == 0.0,
       "orthographic projection applies no shift");

    // Navigation override resets correction like the other document lens
    // channels, matching camera_view_plan in device.mm.
    Scene view_scene;
    add_kernel(view_scene);
    add_shape(view_scene);
    Item& vc = add_camera(view_scene, 2, "A");
    vc.channel("perspectiveCorrection") = boolean(true);
    vc.channel("pixelAspectRatio") = flt(2.0);
    CameraOverride view;
    view.enabled = true;
    view.position = {2.5, 1.5, 5.0};
    view.target = {0.0, 0.5, 0.0};
    view.up = {0.0, 1.0, 0.0};
    view.fov = 39.0;
    EnginePlan overridden;
    build_engine_plan(view_scene, "", &overridden, &err, &view);
    ok(overridden.error.empty() && err.empty(),
       "corrected camera with a view override builds");
    ok(!overridden.perspective_correction &&
           near(overridden.pixel_aspect, 1.0),
       "view override disables correction and restores square pixels");
  }

  // ── lens distortion: film-plane warp and validation ────────────────────
  {
    const double aspect = 16.0 / 9.0;
    double u = 0.0, v = 0.0;
    camera_lens_warp(0.37, -0.42, aspect, 0.0, &u, &v);
    ok(u == 0.37 && v == -0.42, "zero distortion is an exact identity");

    camera_lens_warp(0.0, 0.0, aspect, 0.8, &u, &v);
    ok(u == 0.0 && v == 0.0, "distortion pins the image center");

    camera_lens_warp(1.0, 1.0, aspect, 1.0, &u, &v);
    ok(near(u, 2.0) && near(v, 2.0),
       "k=1 doubles the image-corner radius");

    camera_lens_warp(1.0, 1.0, aspect, -0.5, &u, &v);
    ok(near(u, 0.5) && near(v, 0.5),
       "negative k pulls the corner toward the center");

    double prev = 0.0;
    for (int i = 1; i <= 10; ++i) {
      camera_lens_warp(double(i) / 10.0, 0.0, aspect, 0.5, &u, &v);
      ok(u > prev, "barrel distortion is monotonic along the horizontal");
      ok(v == 0.0, "horizontal film points stay on the horizontal axis");
      prev = u;
    }

    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");

    cam.channel("lensDistortion") = flt(1.5);
    ok(plan_fails(s, "lensDistortion"), "distortion above 1 fails loudly");
    cam.channel("lensDistortion") = flt(-1.5);
    ok(plan_fails(s, "lensDistortion"), "distortion below -1 fails loudly");
    cam.channel("lensDistortion") = flt(std::nan(""));
    ok(plan_fails(s, "lensDistortion"), "non-finite distortion fails loudly");
    cam.channel("lensDistortion") = flt(1.0);
    cam.channel("nearClipDepth") = flt(1.0);
    cam.channel("farClipDepth") = flt(100.0);
    cam.channel("fStop") = flt(2.8);
    cam.channel("opticalVignetteDistance") = flt(0.02);
    cam.channel("opticalVignetteScale") = flt(0.8);
    EnginePlan p;
    ok(plan_ok(s, &p) && near(p.lens_distortion, 1.0),
       "the valid distortion range is accepted");
    ok(near(p.optical_vignette_distance, 0.02) &&
           near(p.optical_vignette_scale, 0.8),
       "optical vignette channels are read");

    // Navigation view state stays rectilinear and unclipped, matching
    // camera_view_plan in device.mm (DOF and lens shift are disabled the same
    // way).
    CameraOverride view;
    view.enabled = true;
    view.position = {2.5, 1.5, 5.0};
    view.target = {0.0, 0.5, 0.0};
    view.up = {0.0, 1.0, 0.0};
    view.fov = 39.0;
    EnginePlan overridden;
    std::string err;
    build_engine_plan(s, "", &overridden, &err, &view);
    ok(overridden.error.empty() && err.empty(),
       "distorted camera with a view override builds");
    ok(overridden.lens_distortion == 0.0,
       "view override disables lens distortion");
    ok(overridden.near_clip == 0.0 && overridden.far_clip == 0.0,
       "view override disables near/far clip");
    ok(overridden.optical_vignette_distance == 0.0 &&
           overridden.optical_vignette_scale == 1.0,
       "view override disables optical vignette");
  }

  // ── near/far clip: interval math and validation ────────────────────────
  {
    double nt = -1.0, ft = -1.0;
    camera_clip_interval(1.0, 0.0, 0.0, &nt, &ft);
    ok(nt == 0.0 && ft == 1e30, "disabled clip keeps the unbounded ray");

    camera_clip_interval(0.5, 2.0, 10.0, &nt, &ft);
    ok(near(nt, 4.0) && near(ft, 16.0),
       "clip depths divide by the view cosine and subtract the near offset");

    camera_clip_interval(1.0, 0.5, 0.0, &nt, &ft);
    ok(near(nt, 0.5) && ft == 1e30, "near only offsets the origin");

    camera_clip_interval(1.0, 0.0, 3.0, &nt, &ft);
    ok(nt == 0.0 && near(ft, 3.0), "far only caps the hit search");

    camera_clip_interval(0.0, 1.0, 2.0, &nt, &ft);
    ok(nt == 0.0 && ft == 1e30, "a perpendicular ray is not clipped");

    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");

    cam.channel("nearClipDepth") = flt(-0.1);
    ok(plan_fails(s, "nearClipDepth"), "negative near clip fails loudly");
    cam.channel("nearClipDepth") = flt(std::nan(""));
    ok(plan_fails(s, "nearClipDepth"), "non-finite near clip fails loudly");

    cam.channel("nearClipDepth") = flt(0.0);
    cam.channel("farClipDepth") = flt(-1.0);
    ok(plan_fails(s, "farClipDepth"), "negative far clip fails loudly");
    cam.channel("farClipDepth") = flt(std::numeric_limits<double>::infinity());
    ok(plan_fails(s, "farClipDepth"), "infinite far clip fails loudly");

    cam.channel("farClipDepth") = flt(0.5);
    cam.channel("nearClipDepth") = flt(0.5);
    ok(plan_fails(s, "farClipDepth"), "far must be beyond near");

    cam.channel("nearClipDepth") = flt(0.5);
    cam.channel("farClipDepth") = flt(0.25);
    ok(plan_fails(s, "farClipDepth"), "far before near fails loudly");

    cam.channel("nearClipDepth") = flt(0.5);
    cam.channel("farClipDepth") = flt(0.0);
    EnginePlan p;
    ok(plan_ok(s, &p) && near(p.near_clip, 0.5) && p.far_clip == 0.0,
       "near with far disabled is accepted");

    cam.channel("nearClipDepth") = flt(0.0);
    cam.channel("farClipDepth") = flt(0.5);
    ok(plan_ok(s, &p) && p.near_clip == 0.0 && near(p.far_clip, 0.5),
       "far with near disabled is accepted");
  }

  // ── optical vignette: barrel math and validation ───────────────────────
  {
    const double rr = 0.00625;  // 35 mm / (2 * 2.8) in metres
    ok(!camera_barrel_clip(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, rr, 1.0),
       "vignette defaults leave the lens unbounded");
    ok(!camera_barrel_clip(0.0, 0.0, 0.0, 0.0, 1.0, 0.02, rr, 1.0),
       "an on-axis barrel sample passes");
    ok(camera_barrel_clip(1.0, 0.0, 0.1, 0.0, 1.0, 0.02, rr, 1.0),
       "an outward rim sample misses the barrel opening");
    ok(!camera_barrel_clip(1.0, 0.0, 0.1, 0.0, 1.0, 0.02, rr, 2.0),
       "a wider barrel keeps the same sample");
    ok(!camera_barrel_clip(1.0, 0.0, 0.0, 0.0, 0.0, 1.0, rr, 0.5),
       "a perpendicular ray is not tested");

    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("fStop") = flt(2.8);

    cam.channel("opticalVignetteDistance") = flt(-0.1);
    ok(plan_fails(s, "opticalVignetteDistance"),
       "negative vignette distance fails loudly");
    cam.channel("opticalVignetteDistance") = flt(std::nan(""));
    ok(plan_fails(s, "opticalVignetteDistance"),
       "non-finite vignette distance fails loudly");

    cam.channel("opticalVignetteDistance") = flt(0.0);
    cam.channel("opticalVignetteScale") = flt(-1.0);
    ok(plan_fails(s, "opticalVignetteScale"),
       "negative vignette scale fails loudly");
    cam.channel("opticalVignetteScale") = flt(std::nan(""));
    ok(plan_fails(s, "opticalVignetteScale"),
       "non-finite vignette scale fails loudly");

    cam.channel("opticalVignetteScale") = flt(1.0);
    EnginePlan p;
    ok(plan_ok(s, &p) && p.optical_vignette_distance == 0.0 &&
           p.optical_vignette_scale == 1.0,
       "disabled vignette is accepted");

    cam.channel("opticalVignetteDistance") = flt(0.02);
    ok(plan_ok(s, &p) && near(p.optical_vignette_distance, 0.02),
       "vignette distance is accepted with depth of field");
    cam.channel("opticalVignetteScale") = flt(0.5);
    ok(plan_ok(s, &p) && near(p.optical_vignette_scale, 0.5),
       "a narrower barrel opening is accepted");

    cam.channel("fStop") = flt(0.0);
    cam.channel("opticalVignetteDistance") = flt(0.02);
    cam.channel("opticalVignetteScale") = flt(1.0);
    ok(plan_fails(s, "optical vignette"),
       "an active vignette without depth of field fails loudly");

    cam.channel("projection") = str("Orthographic");
    cam.channel("orthoWidth") = flt(5.0);
    ok(plan_fails(s, "optical vignette"),
       "orthographic projection rejects optical vignette");
  }

  // ── Seidel aberration set: transverse math and validation ──────────────
  {
    const double aspect = 1.0;
    double du = -1.0, dv = -1.0;
    camera_seidel_offset(0.5, 0.25, 0.5, -0.5, aspect, 0.0, 0.0, 0.0, &du,
                         &dv);
    ok(du == 0.0 && dv == 0.0,
       "Seidel offset is exactly zero when all coefficients are zero");
    ok(near(camera_seidel_field_q2(1.0, 1.0, 1.0), 1.0),
       "the image corner has unit normalized field radius");

    // Spherical is the only on-axis term: it grows as rho^2 along the
    // aperture direction, while coma and astigmatism need field.
    camera_seidel_offset(0.0, 0.0, 1.0, 0.0, aspect, 0.5, 0.5, 0.5, &du,
                         &dv);
    ok(near(du, 0.5) && near(dv, 0.0),
       "on-axis spherical offset follows rho^2 along the aperture");
    camera_seidel_offset(0.0, 0.0, 0.5, 0.5, aspect, 0.0, 1.0, 2.0, &du,
                         &dv);
    ok(du == 0.0 && dv == 0.0,
       "coma and astigmatism vanish on the optical axis");

    // Coma at a horizontal field: the tangential rim (ap = +x) is three
    // times the sagittal rim (ap = +y), which is the comet signature.
    double coma_t = 0.0, coma_s = 0.0;
    camera_seidel_offset(0.5, 0.0, 1.0, 0.0, aspect, 0.0, 1.0, 0.0, &du, &dv);
    coma_t = du;
    camera_seidel_offset(0.5, 0.0, 0.0, 1.0, aspect, 0.0, 1.0, 0.0, &du, &dv);
    coma_s = du;
    ok(coma_t > 0.0 && near(coma_s, coma_t / 3.0),
       "coma makes a field-asymmetric comet (3:1 rim offset)");
    ok(near(dv, 0.0), "coma stays along the field direction for these rims");

    // Astigmatism scales the tangential and sagittal aperture axes in
    // opposite directions, producing an elliptical blur.
    double astig_t = 0.0, astig_s = 0.0;
    camera_seidel_offset(1.0, 0.0, 1.0, 0.0, aspect, 0.0, 0.0, 1.0, &du, &dv);
    astig_t = du;
    camera_seidel_offset(1.0, 0.0, 0.0, 1.0, aspect, 0.0, 0.0, 1.0, &du, &dv);
    astig_s = dv;
    ok(astig_t > 0.0 && astig_s < 0.0 &&
           near(astig_t, -astig_s),
       "astigmatism stretches tangential and sagittal axes oppositely");

    // Field curvature is axial-invariant and pulls the corner focus closer.
    ok(near(camera_field_curvature_focus(4.0, 0.0, 0.0, aspect, 1.0), 4.0),
       "field curvature leaves the axial focus unchanged");
    ok(near(camera_field_curvature_focus(4.0, 1.0, 1.0, aspect, 1.0), 2.0),
       "+1 field curvature pulls the corner to half the axial focus");

    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("fStop") = flt(2.8);
    cam.channel("seidelAberrations") = boolean(true);
    cam.channel("sphericalAberration") = flt(0.2);
    cam.channel("coma") = flt(-0.3);
    cam.channel("astigmatism") = flt(0.4);
    cam.channel("fieldCurvature") = flt(0.5);
    EnginePlan p;
    ok(plan_ok(s, &p), "a Seidel camera with depth of field builds");
    ok(p.seidel_aberrations && near(p.spherical_aberration, 0.2) &&
           near(p.coma, -0.3) && near(p.astigmatism, 0.4) &&
           near(p.field_curvature, 0.5),
       "the Seidel flag and coefficients are read");

    // The flag is the gate: coefficients alone stay inert.
    cam.channel("seidelAberrations") = boolean(false);
    ok(plan_ok(s, &p) && !p.seidel_aberrations &&
           near(p.spherical_aberration, 0.2),
       "coefficients without the flag are accepted but inert");
    cam.channel("seidelAberrations") = boolean(true);

    cam.channel("sphericalAberration") = flt(1.5);
    ok(plan_fails(s, "sphericalAberration"),
       "spherical aberration above 1 fails loudly");
    cam.channel("sphericalAberration") = flt(std::nan(""));
    ok(plan_fails(s, "sphericalAberration"),
       "non-finite spherical aberration fails loudly");
    cam.channel("sphericalAberration") = flt(0.2);

    cam.channel("coma") = flt(-1.5);
    ok(plan_fails(s, "coma"), "coma below -1 fails loudly");
    cam.channel("coma") = flt(-0.3);

    cam.channel("astigmatism") = flt(1.5);
    ok(plan_fails(s, "astigmatism"),
       "astigmatism above 1 fails loudly");
    cam.channel("astigmatism") = flt(0.4);

    cam.channel("fieldCurvature") = flt(-1.5);
    ok(plan_fails(s, "fieldCurvature"),
       "field curvature below -1 fails loudly");
    cam.channel("fieldCurvature") = flt(0.5);

    cam.channel("fStop") = flt(0.0);
    ok(plan_fails(s, "Seidel aberrations"),
       "an active Seidel set without depth of field fails loudly");

    cam.channel("projection") = str("Orthographic");
    cam.channel("orthoWidth") = flt(5.0);
    ok(plan_fails(s, "Seidel aberrations"),
       "orthographic projection rejects Seidel aberrations");

    // Views stay on the historical thin lens. Restore a valid document camera
    // first: the view override replaces the lens channels, but the document
    // camera is still validated before it is applied.
    cam.channel("projection") = str("Perspective");
    cam.channel("fStop") = flt(2.8);
    CameraOverride view;
    view.enabled = true;
    view.position = {2.5, 1.5, 5.0};
    view.target = {0.0, 0.5, 0.0};
    view.up = {0.0, 1.0, 0.0};
    view.fov = 39.0;
    EnginePlan overridden;
    std::string err;
    build_engine_plan(s, "", &overridden, &err, &view);
    ok(overridden.error.empty() && err.empty(),
       "an aberrated camera with a view override builds");
    ok(!overridden.seidel_aberrations &&
           overridden.spherical_aberration == 0.0 && overridden.coma == 0.0 &&
           overridden.astigmatism == 0.0 &&
           overridden.field_curvature == 0.0,
       "view override disables the Seidel set");
  }

  // ── DOF validation ─────────────────────────────────────────────────────
  {
    Scene s;
    add_kernel(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("focalLength") = flt(50.0);
    cam.channel("filmWidth") = flt(36.0);
    cam.channel("fStop") = flt(2.8);
    cam.channel("focusDistance") = flt(0.0);
    ok(plan_fails(s, "focusDistance"), "zero focus distance fails with DOF on");

    cam.channel("focusDistance") = flt(4.0);
    cam.channel("focalLength") = flt(0.0);
    ok(plan_fails(s, "focalLength"), "zero focal length fails with DOF on");

    cam.channel("focalLength") = flt(50.0);
    cam.channel("projection") = str("Orthographic");
    cam.channel("orthoWidth") = flt(5.0);
    ok(plan_fails(s, "orthographic"), "ortho + DOF fails loudly");
  }

  // ── form: read/write/clamp/select/reset/link refusal ───────────────────
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    add_camera(s, 2, "A");
    add_camera(s, 3, "B");
    CameraForm form(&s);
    ok(form.bound(), "form binds to the first camera");

    Channel v;
    ok(form.read("focalLength", &v) && near(v.f, 35.0),
       "focal length default is read");
    ok(form.write_number("focalLength", 50.0) == KnobEdit::kOk,
       "focal length writes");
    ok(form.read("focalLength", &v) && near(v.f, 50.0), "focal length reads back");
    ok(form.write_number("focalLength", 5000.0) == KnobEdit::kOk &&
           form.read("focalLength", &v) && near(v.f, 2000.0),
       "focal length clamps to the form range");
    ok(form.write_number("focalLength", -1.0) == KnobEdit::kOk &&
           form.read("focalLength", &v) && near(v.f, 1.0),
       "focal length clamps up to the minimum");

    ok(form.write_number("lensDistortion", 0.5) == KnobEdit::kOk &&
           form.read("lensDistortion", &v) && near(v.f, 0.5),
       "lens distortion writes and reads back");
    ok(form.write_number("lensDistortion", 3.0) == KnobEdit::kOk &&
           form.read("lensDistortion", &v) && near(v.f, 1.0),
       "lens distortion clamps to the barrel limit");
    ok(form.write_number("lensDistortion", -3.0) == KnobEdit::kOk &&
           form.read("lensDistortion", &v) && near(v.f, -1.0),
       "lens distortion clamps to the pincushion limit");

    ok(form.write_number("nearClipDepth", 0.5) == KnobEdit::kOk &&
           form.read("nearClipDepth", &v) && near(v.f, 0.5),
       "near clip writes and reads back");
    ok(form.write_number("nearClipDepth", -1.0) == KnobEdit::kOk &&
           form.read("nearClipDepth", &v) && near(v.f, 0.0),
       "near clip clamps up to disabled");
    ok(form.write_number("farClipDepth", 250.0) == KnobEdit::kOk &&
           form.read("farClipDepth", &v) && near(v.f, 250.0),
       "far clip writes and reads back");
    ok(form.write_number("farClipDepth", -1.0) == KnobEdit::kOk &&
           form.read("farClipDepth", &v) && near(v.f, 0.0),
       "far clip clamps up to disabled");

    ok(form.read("opticalVignetteDistance", &v) && near(v.f, 0.0),
       "optical vignette distance defaults to disabled");
    ok(form.write_number("opticalVignetteDistance", 0.25) == KnobEdit::kOk &&
           form.read("opticalVignetteDistance", &v) && near(v.f, 0.25),
       "optical vignette distance writes and reads back");
    ok(form.write_number("opticalVignetteDistance", -1.0) == KnobEdit::kOk &&
           form.read("opticalVignetteDistance", &v) && near(v.f, 0.0),
       "optical vignette distance clamps up to disabled");
    ok(form.read("opticalVignetteScale", &v) && near(v.f, 1.0),
       "optical vignette scale defaults to the aperture size");
    ok(form.write_number("opticalVignetteScale", 2.5) == KnobEdit::kOk &&
           form.read("opticalVignetteScale", &v) && near(v.f, 2.5),
       "optical vignette scale writes and reads back");
    ok(form.write_number("opticalVignetteScale", -1.0) == KnobEdit::kOk &&
           form.read("opticalVignetteScale", &v) && near(v.f, 0.0),
       "optical vignette scale clamps up to closed");

    ok(form.read("seidelAberrations", &v) && v.type == Channel::kBool &&
           !v.b,
       "Seidel aberrations default to off");
    ok(form.write_bool("seidelAberrations", true) == KnobEdit::kOk &&
           form.read("seidelAberrations", &v) && v.b,
       "Seidel flag writes and reads back");
    ok(form.read("sphericalAberration", &v) && near(v.f, 0.0),
       "spherical aberration defaults to neutral");
    ok(form.write_number("sphericalAberration", 0.25) == KnobEdit::kOk &&
           form.read("sphericalAberration", &v) && near(v.f, 0.25),
       "spherical aberration writes and reads back");
    ok(form.write_number("sphericalAberration", 3.0) == KnobEdit::kOk &&
           form.read("sphericalAberration", &v) && near(v.f, 1.0),
       "spherical aberration clamps to the form limit");
    ok(form.write_number("coma", -3.0) == KnobEdit::kOk &&
           form.read("coma", &v) && near(v.f, -1.0),
       "coma clamps to the form limit");
    ok(form.write_number("astigmatism", 0.5) == KnobEdit::kOk &&
           form.read("astigmatism", &v) && near(v.f, 0.5),
       "astigmatism writes and reads back");
    ok(form.write_number("fieldCurvature", -0.5) == KnobEdit::kOk &&
           form.read("fieldCurvature", &v) && near(v.f, -0.5),
       "field curvature writes and reads back");

    ok(form.write_vec3("position", {1, 2, 3}) == KnobEdit::kOk,
       "position writes");
    ok(form.read("position", &v) && near(v.v.x, 1) && near(v.v.y, 2) &&
           near(v.v.z, 3),
       "position reads back");
    ok(form.write_number("projection", 0.0) == KnobEdit::kOutOfRange,
       "unknown projection is rejected");
    ok(form.write_string("projection", "orthographic") == KnobEdit::kOk,
       "projection spellings are canonicalized");

    const uint64_t before = fingerprint_scene(s).hash;
    ok(form.select("B") == KnobEdit::kOk, "selector writes by name");
    ok(form.camera() && form.camera()->name == "B", "form follows the selector");
    ok(fingerprint_scene(s).hash != before, "selector changes the fingerprint");
    ok(form.select("missing") == KnobEdit::kOutOfRange,
       "selecting a missing camera fails");

    // Link refusal: a node linked into position blocks the form.
    Item& node = s.add(9, "Float", "f");
    node.channel("output") = flt(1.0);
    s.links.push_back({{9, "output"}, {form.camera()->id, "position"}});
    ok(form.linked("position"), "linked position is reported");
    ok(form.write_vec3("position", {4, 5, 6}) == KnobEdit::kLinked,
       "writing a linked channel is refused");

    ok(form.reset_all() > 0, "reset writes the catalog");
    ok(form.read("focalLength", &v) && near(v.f, 35.0),
       "reset restores the focal default");
    ok(form.read("seidelAberrations", &v) && !v.b,
       "reset restores the Seidel flag to off");
    ok(form.read("sphericalAberration", &v) && near(v.f, 0.0),
       "reset restores the aberration coefficients to neutral");
    ok(form.read("realisticLens", &v) && !v.b,
       "reset restores the realistic-lens switch to off");
    ok(form.read("lensPreset", &v) && v.s == "Petzval 100mm",
       "reset restores the Petzval preset default");
    ok(form.write_string("lensPreset", "petzval 85mm") == KnobEdit::kOk &&
           form.read("lensPreset", &v) && v.s == "Petzval 85mm",
       "lens preset spellings are canonicalized");
    ok(form.write_string("lensPreset", "NoSuchGlass") == KnobEdit::kOutOfRange,
       "the form rejects an unknown lens preset");
  }

  // ── selector round-trips through the document ─────────────────────────
  {
    Scene s;
    add_kernel(s);
    add_camera(s, 2, "A");
    CameraForm form(&s);
    ok(form.select("A") == KnobEdit::kOk, "selector writes a camera name");
    const std::string text = s.dump_to_text();
    Scene parsed;
    std::string err;
    ok(parsed.parse_from_text(text, &err), "camera document round-trips");
    const Item* ks = parsed.find_first("KernelSettings");
    ok(ks && parsed.eval_string(*ks, "camera", "") == "A",
       "selector survives a text round-trip");
  }

  // ── realistic lens (design 25 §6g) ─────────────────────────────────────
  {
    LensPrescription lens, off, p85;
    std::string err;
    ok(lens_preset("Petzval 100mm", &lens, &err) && lens.surfaces.size() == 9,
       "Petzval 100mm resolves its nine surfaces");
    ok(std::fabs(lens.efl_mm - 100.1011) < 0.01, "Petzval 100mm EFL ≈ 100.1");
    ok(lens.stop_index == 3, "Petzval 100mm stop index");
    ok(lens_preset("Off", &off, &err) && off.surfaces.empty(),
       "Off is the inert preset");
    ok(lens_preset("Petzval 85mm", &p85, &err) &&
           std::fabs(p85.efl_mm - 85.086) < 0.05,
       "Petzval 85mm scales the prescription");
    ok(!lens_preset("NoSuchGlass", &off, &err), "unknown preset fails loudly");
    ok(err.find("unknown lens preset") != std::string::npos,
       "unknown preset names the channel");

    LensSetup setup;
    ok(lens_setup(lens, 2.4, 4.5, &setup, &err) && setup.active,
       "Petzval 100mm focuses at 4.5 m");
    ok(std::fabs(setup.film_from_front_mm - 165.2645) < 0.02,
       "focus extension matches the paraxial solve");
    ok(setup.k_chief < 0.0 && setup.k_pupil > 0.0,
       "pupil map signs follow the inverted film trace");
    ok(std::fabs(setup.stop_radius_m - 0.016631) < 1e-9,
       "the f/2.4 stop radius is the prescription stop");
    LensSetup bad_setup;
    ok(!lens_setup(lens, 2.4, 0.3, &bad_setup, &err),
       "a request inside the minimum focus fails loudly");

    // The fixed-Jacobian solve drives an iris sample onto the stop.
    double sx = 0.0, sy = 0.0;
    ok(lens_stop_point(lens, 165.2645, Vec3{-0.015, 0.0, 0.0},
                       setup.k_chief * -0.015, 0.0, &sx, &sy),
       "stop-plane trace reaches the stop");
    double ux = setup.k_chief * -0.015;
    for (int it = 0; it < 3; ++it) {
      if (!lens_stop_point(lens, 165.2645, Vec3{-0.015, 0.0, 0.0}, ux, 0.0,
                           &sx, &sy))
        break;
      ux -= sx * setup.k_pupil;
    }
    ok(std::fabs(sx) < 1e-5, "fixed-Jacobian solve lands on the stop axis");

    LensTrace center = lens_trace(lens, setup.film_from_front_mm, Vec3{0, 0, 0},
                                  0.0, 0.0, setup.stop_radius_m, false);
    ok(center.valid && std::fabs(center.dir.x) < 1e-9 &&
           std::fabs(center.dir.y) < 1e-9 && center.dir.z > 0.999999,
       "the optical-axis ray leaves along +z");
    LensTrace edge = lens_trace(lens, setup.film_from_front_mm, Vec3{0, 0, 0},
                                setup.k_pupil * setup.stop_radius_m, 0.0,
                                setup.stop_radius_m, false);
    ok(edge.valid && std::fabs(edge.dir.x) > 1e-3,
       "a stop-edge sample tilts the exit ray");
    LensTrace corner = lens_trace(lens, setup.film_from_front_mm,
                                  Vec3{-0.015, 0.0, 0.0}, ux, 0.0,
                                  setup.stop_radius_m, true);
    ok(corner.valid && corner.dir.x > 0.01,
       "film +x exits toward world +x");
  }

  // ── realistic lens plan contract ───────────────────────────────────────
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("realisticLens") = boolean(true);
    EnginePlan p;
    ok(plan_ok(s, &p), "realistic lens plans with defaults");
    ok(p.realistic_lens && p.lens_name == "Petzval 100mm",
       "the plan carries the resolved preset");
    ok(p.lens_stop_radius_m > 0.0 && p.lens_pinhole,
       "fStop 0 is a pinhole through the prescription stop");
  }
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("realisticLens") = boolean(true);
    cam.channel("projection") = str("Orthographic");
    ok(plan_fails(s, "orthographic projection does not support a realistic lens"),
       "realistic lens rejects orthographic projection");
  }
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("realisticLens") = boolean(true);
    cam.channel("lensDistortion") = flt(0.2);
    ok(plan_fails(s, "must be 0 with a realistic lens"),
       "realistic lens rejects synthetic distortion");
  }
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("realisticLens") = boolean(true);
    cam.channel("fStop") = flt(2.8);
    cam.channel("seidelAberrations") = boolean(true);
    cam.channel("sphericalAberration") = flt(0.2);
    ok(plan_fails(s, "Seidel aberrations must be disabled"),
       "realistic lens rejects the Seidel set");
  }
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("realisticLens") = boolean(true);
    cam.channel("fStop") = flt(2.8);
    cam.channel("opticalVignetteDistance") = flt(0.1);
    ok(plan_fails(s, "optical vignette must be disabled"),
       "realistic lens rejects the optical vignette");
  }
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("realisticLens") = boolean(true);
    cam.channel("focusDistance") = flt(0.3);
    ok(plan_fails(s, "cannot focus that close"),
       "realistic lens rejects a too-close focus");
  }
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("realisticLens") = boolean(true);
    cam.channel("lensPreset") = str("Off");
    ok(plan_fails(s, "requires a lens preset other than Off"),
       "realistic lens rejects the Off preset");
  }
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("realisticLens") = boolean(true);
    cam.channel("lensPreset") = str("NoSuchGlass");
    ok(plan_fails(s, "unknown lens preset"),
       "realistic lens reports an unknown preset");
  }
  {
    Scene s;
    add_kernel(s);
    add_shape(s);
    Item& cam = add_camera(s, 2, "A");
    cam.channel("realisticLens") = boolean(false);
    cam.channel("lensDistortion") = flt(0.2);
    EnginePlan p;
    std::string err;
    build_engine_plan(s, "", &p, &err);
    ok(p.error.empty() && !p.realistic_lens,
       "realisticLens off keeps the thin-lens path");
  }

  std::printf("camera_smoke: PASS (%d checks)\n", checks);
  return 0;
}
