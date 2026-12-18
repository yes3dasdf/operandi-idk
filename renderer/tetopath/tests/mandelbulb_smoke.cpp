// tetopath — M0 procedural SDF gate (docs/design/29 §6, docs/design/29-osl-gpu-compiler.md
// O0a). Checks the plan contract, the shared CPU distance/march/normal/shadow
// math, deterministic animation uniforms, and a low-resolution transport image.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

#include "tetopath/osl_sdf.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"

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
void ok(bool condition, const std::string& what);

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

Channel vec(double x, double y, double z) {
  Channel c;
  c.type = Channel::kColor;
  c.v = {x, y, z};
  return c;
}

Channel truth(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}

void index(Scene* s) {
  s->by_id.clear();
  for (auto& it : s->items) s->by_id[it.id] = &it;
}

Scene make_scene(double power = 8.0,
                 int program = kSdfMandelbulbProgram,
                 int iterations = 10) {
  Scene s;
  auto& kern = s.add(1, "KernelSettings", "kernelSettings");
  kern.channel("mode") = str("PathTracer");
  kern.channel("resolution") = str("0x0");

  auto& cam = s.add(2, "Camera", "camera");
  cam.channel("position") = vec(0.0, 0.0, 4.0);
  cam.channel("target") = vec(0.0, 0.0, 0.0);
  cam.channel("up") = vec(0.0, 1.0, 0.0);
  cam.channel("fov") = flt(40.0);
  cam.channel("fStop") = flt(0.0);

  // Only the sun contributes; a black environment makes the shape/background
  // separation unambiguous in the image check.
  auto& sun = s.add(3, "SunLight", "sun");
  sun.channel("direction") = vec(-0.4, -1.0, -0.5);
  sun.channel("color") = vec(1.0, 0.96, 0.9);
  sun.channel("intensity") = flt(3.0);

  auto& sky = s.add(4, "SkyLight", "sky");
  sky.channel("skyColor") = vec(0.0, 0.0, 0.0);
  sky.channel("groundColor") = vec(0.0, 0.0, 0.0);
  sky.channel("intensity") = flt(0.0);

  auto& sdf = s.add(5, "OslSdf", "procedural");
  sdf.channel("program") = integer(program);
  sdf.channel("boundsMin") = vec(-1.5, -1.5, -1.5);
  sdf.channel("boundsMax") = vec(1.5, 1.5, 1.5);
  sdf.channel("epsilon") = flt(1e-3);
  sdf.channel("maxSteps") = integer(256);
  sdf.channel("maxDistance") = flt(20.0);
  sdf.channel("power") = flt(power);
  sdf.channel("iterations") = integer(iterations);
  sdf.channel("center") = vec(0.0, 0.0, 0.0);
  sdf.channel("scale") = flt(1.0);
  sdf.channel("bailout") = flt(2.0);
  sdf.channel("color") = vec(0.55, 0.6, 0.72);
  sdf.channel("roughness") = flt(0.7);
  index(&s);
  return s;
}

// A Mandelbulb whose world-space field values (bounds, stop distance, reach
// and camera) are scaled together, so its picture matches the scale-1 scene.
Scene make_scaled_scene(double factor) {
  Scene s = make_scene();
  auto* item = s.find_first("OslSdf");
  item->channel("boundsMin") = vec(-1.5 * factor, -1.5 * factor, -1.5 * factor);
  item->channel("boundsMax") = vec(1.5 * factor, 1.5 * factor, 1.5 * factor);
  item->channel("epsilon") = flt(1e-3 * factor);
  item->channel("maxDistance") = flt(20.0 * factor);
  item->channel("scale") = flt(factor);
  s.find_first("Camera")->channel("position") = vec(0.0, 0.0, 4.0 * factor);
  return s;
}

bool build(const Scene& s, EnginePlan* p, std::string* err) {
  build_engine_plan(s, "", p, err);
  return p->error.empty() && err->empty();
}

// Each quaternion step variant (programs 2 and 4) must build, reach the plan,
// and change the distance estimate; an out-of-range variant is refused.
void check_quat_variants(const Scene& base, const char* name) {
  const std::string label(name);
  auto distance = [](int program, const PlanSdf& s, const Vec3& p) {
    return program == kSdfQuaternionProgram
               ? quaternion_mandelbrot_distance(s, p)
               : quaternion_julia_distance(s, p);
  };
  EnginePlan plain_plan;
  std::string plain_err;
  ok(build(base, &plain_plan, &plain_err), label + ": builds a plan");
  const PlanSdf& plain = plain_plan.sdfs[0];
  ok(plain.variant == kSdfQuatStandard,
     label + ": the standard step is the default");
  // Outside both sets: a point inside the quaternion Mandelbrot set gives
  // DE 0 for every variant, so nothing would distinguish them.
  const Vec3 probe{1.0767, -0.0757, 0.4450};
  const double standard = distance(plain.program, plain, probe);
  ok(standard >= 0.0 && std::isfinite(standard),
     label + ": the standard DE is finite");
  for (int v = kSdfQuatConjugate; v < kSdfQuatVariantCount; ++v) {
    Scene varied = base;
    varied.find_first("OslSdf")->channel("variant") = integer(v);
    EnginePlan plan;
    std::string err;
    ok(build(varied, &plan, &err), label + ": a variant builds a plan");
    const PlanSdf& sdf = plan.sdfs[0];
    ok(sdf.variant == v, label + ": the variant reaches the plan");
    const double d = distance(sdf.program, sdf, probe);
    ok(d >= 0.0 && std::isfinite(d), label + ": the variant DE is finite");
    ok(std::fabs(d - standard) > 1e-12,
       label + ": the variant changes the DE");
  }
  Scene bad = base;
  bad.find_first("OslSdf")->channel("variant") = integer(kSdfQuatVariantCount);
  EnginePlan bad_plan;
  std::string bad_err;
  build_engine_plan(bad, "", &bad_plan, &bad_err);
  ok(bad_plan.error.find("variant") != std::string::npos,
     label + ": an out-of-range variant fails loudly");
}

// The warp stack: each kind must reach the plan and change the shared DE
// where it is not a symmetry, and a bad or oversized stack must be refused
// with a named error. A warped scene also has to render an image.

double pixel_sum(const std::vector<float>& img, int w, int h, int x, int y) {
  const size_t i = (size_t(y) * size_t(w) + size_t(x)) * 3;
  return double(img[i] + img[i + 1] + img[i + 2]);
}

void check_image(const Scene& scene, const char* what) {
  RenderOptions opt;
  opt.spp = 2;
  opt.resolution_over = "48x36";
  std::vector<float> img;
  RenderStats stats;
  std::string err;
  ok(render_core(scene, opt, &img, &stats, &err), what);
  double maxpix = 0.0;
  int nonzero = 0;
  for (int y = 0; y < 36; ++y)
    for (int x = 0; x < 48; ++x) {
      const double v = pixel_sum(img, 48, 36, x, y);
      if (v > maxpix) maxpix = v;
      if (v > 1e-6) ++nonzero;
    }
  ok(maxpix > 0.1, "image has a lit pixel");
  ok(nonzero > 100, "image covers a plausible area");
  for (float v : img) ok(std::isfinite(v), "image values are finite");
}

void check_warps() {
  Scene base = make_scene(8.0, kSdfMandelbulbProgram, 10);
  EnginePlan plain_plan;
  std::string plain_err;
  ok(build(base, &plain_plan, &plain_err), "warp base builds a plan");
  const PlanSdf& plain = plain_plan.sdfs[0];
  ok(plain.warps.empty(), "no warp stack by default");
  const Vec3 probes[] = {
      {0.9, 0.4, 0.3}, {1.2, -0.3, 0.2}, {-0.5, 0.9, 0.4}};

  struct Case {
    const char* stack;
    const char* label;
    bool changes_distance;
  };
  const Case cases[] = {
      {"v1;mirror:xy", "mirror", false},
      {"v1;rotate:z:30", "rotate", true},
      {"v1;scale:0.8", "scale", true},
      {"v1;box:0.8", "box fold", true},
      // The fixed radius must exceed the probe radii (~1.03..1.26) or the
      // fold is the identity there and the DE cannot change.
      {"v1;sphere:0.5:1.5", "sphere fold", true},
      {"v1;twist:y:30", "twist", true},
      {"v1;bend:x:2.0", "bend", true},
      {"v1;repeat:xyz:1.0", "repeat", true},
  };
  for (const Case& c : cases) {
    Scene scene = base;
    scene.find_first("OslSdf")->channel("warps") = str(c.stack);
    EnginePlan plan;
    std::string err;
    const std::string label(c.label);
    ok(build(scene, &plan, &err), label + ": builds a plan");
    const PlanSdf& sdf = plan.sdfs[0];
    ok(sdf.warps.size() == 1, label + ": one warp reaches the plan");
    ok(std::isfinite(sdf_shape_distance(sdf, probes[0])),
       label + ": the warped DE is finite");
    bool changed = false;
    for (const Vec3& p : probes) {
      const double base_de = sdf_program_distance(plain, p);
      const double warped = sdf_shape_distance(sdf, p);
      changed = changed || std::fabs(warped - base_de) > 1e-12;
    }
    if (c.changes_distance) {
      ok(changed, label + ": the warp changes the DE");
    }
  }

  Scene warped = base;
  warped.find_first("OslSdf")->channel("warps") = str("v1;twist:y:20;box:1.0");
  check_image(warped, "CPU warped Mandelbulb transport renders");

  // A cautious march must not find holes the default march misses. The two
  // hit masks are compared with a small silhouette tolerance: a thin fractal
  // edge can flicker at 48x36, but a broken warp blacks out whole regions.
  auto hit_mask = [](const Scene& scene, double step, std::vector<bool>* mask) {
    Scene copy = scene;
    copy.find_first("OslSdf")->channel("stepScale") = flt(step);
    RenderOptions opt;
    opt.spp = 2;
    opt.resolution_over = "48x36";
    std::vector<float> img;
    RenderStats stats;
    std::string e;
    if (!render_core(copy, opt, &img, &stats, &e)) return false;
    mask->assign(size_t(48 * 36), false);
    for (int y = 0; y < 36; ++y)
      for (int x = 0; x < 48; ++x)
        (*mask)[size_t(y * 48 + x)] = pixel_sum(img, 48, 36, x, y) > 1e-6;
    return true;
  };
  std::vector<bool> default_mask, cautious_mask;
  ok(hit_mask(warped, 0.9, &default_mask),
     "the warped scene renders at the default step scale");
  ok(hit_mask(warped, 0.5, &cautious_mask),
     "the warped scene renders at a cautious step scale");
  int differing = 0;
  int hit_pixels = 0;
  for (size_t i = 0; i < default_mask.size(); ++i) {
    if (default_mask[i] != cautious_mask[i]) ++differing;
    if (cautious_mask[i]) ++hit_pixels;
  }
  ok(hit_pixels > 100, "the warped scene covers a plausible image area");
  ok(differing * 100 <= 48 * 36 * 3,
     "a cautious march does not punch holes in the warped field");

  struct Bad {
    const char* stack;
    const char* wants;
  };
  const Bad bad[] = {
      {"v2;mirror:x", "v1"},
      {"v1;mirror:q", "axis"},
      {"v1;spin:x:1", "kind"},
      {"v1;scale:0", "factor"},
      {"v1;sphere:1:0.5", "radii"},
      {"v1;rotate:z:nan", "amount"},
  };
  for (const Bad& b : bad) {
    Scene scene = base;
    scene.find_first("OslSdf")->channel("warps") = str(b.stack);
    EnginePlan plan;
    std::string err;
    build_engine_plan(scene, "", &plan, &err);
    ok(plan.error.find(b.wants) != std::string::npos,
       std::string("a bad warp stack fails loudly: ") + b.stack);
  }

  std::string too_many = "v1";
  for (int i = 0; i < kSdfMaxWarps + 1; ++i) too_many += ";mirror:x";
  Scene oversized = base;
  oversized.find_first("OslSdf")->channel("warps") = str(too_many);
  EnginePlan plan;
  std::string err;
  build_engine_plan(oversized, "", &plan, &err);
  ok(plan.error.find("at most") != std::string::npos,
     "more than 16 warps fails loudly");
}

void ok(bool condition, const std::string& what) { ok(condition, what.c_str()); }

// Shared plan/march/normal/shadow/image gate for the escape-time families
// that reuse the triplex or bicomplex uniforms. `julia_w` is the fixed slice
// for the bicomplex program (0 elsewhere).
void check_escape_program(int program, const char* name, double power,
                          int iterations, double bounds, double julia_w) {
  Scene scene = make_scene(power, program, iterations);
  auto* item = scene.find_first("OslSdf");
  item->channel("boundsMin") = vec(-bounds, -bounds, -bounds);
  item->channel("boundsMax") = vec(bounds, bounds, bounds);
  item->channel("juliaW") = flt(julia_w);
  EnginePlan plan;
  std::string err;
  ok(build(scene, &plan, &err), std::string(name) + ": scene builds a plan");
  ok(plan.sdfs.size() == 1, std::string(name) + ": plan carries one SDF");
  const PlanSdf& sdf = plan.sdfs[0];
  ok(sdf.program == program, std::string(name) + ": program reaches the plan");
  ok(sdf.iterations == iterations,
     std::string(name) + ": iterations reach the plan");

  const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
  double t = 0.0;
  ok(sdf_march(sdf, ray, 1e-3, 1e30, &t),
     std::string(name) + ": center ray hits the shape");
  ok(t > 0.2 && t < 4.0, std::string(name) + ": hit is in front of the camera");
  const Vec3 p = ray.o + ray.d * t;
  const Vec3 n = sdf_normal(sdf, p);
  ok(std::fabs(n.len() - 1.0) < 1e-9,
     std::string(name) + ": normal is unit length");
  ok(n.dot(ray.d) < 0.0, std::string(name) + ": normal faces the camera ray");
  ok(sdf_occluded(sdf, Ray{p + n * 0.1, n * -1.0}, 10.0),
     std::string(name) + ": shadow ray toward the shape is blocked");
  ok(!sdf_march(sdf, Ray{{0.0, 0.0, 4.0}, {0.0, 0.0, 1.0}}, 1e-3, 1e30, &t),
     std::string(name) + ": a ray marching away misses");
  ok(!sdf_march(sdf, Ray{{bounds + 1.0, 0.0, 4.0}, {0.0, 0.0, -1.0}}, 1e-3,
                1e30, &t),
     std::string(name) + ": a ray outside the bounds misses");
  const std::string image_what = std::string(name) + ": CPU transport renders";
  check_image(scene, image_what.c_str());
}

}  // namespace

int main() {
  // ── plan contract ──────────────────────────────────────────────────────
  Scene scene = make_scene();
  EnginePlan plan;
  std::string err;
  ok(build(scene, &plan, &err), "OslSdf scene builds a plan");
  ok(plan.sdfs.size() == 1, "plan carries one procedural SDF");
  const PlanSdf& sdf = plan.sdfs[0];
  ok(sdf.program == kSdfMandelbulbProgram, "built-in Mandelbulb program");
  ok(sdf.material >= 0, "SDF resolves a material slot");
  ok(sdf.epsilon == 1e-3 && sdf.max_steps == 256, "march contract fields");
  ok(sdf.step_scale == 0.9, "march step scale defaults to 0.9");

  {
    Scene bad = make_scene();
    bad.find_first("OslSdf")->channel("program") =
        integer(kSdfPlanarReliefProgram + 1);
    EnginePlan p;
    std::string e;
    build_engine_plan(bad, "", &p, &e);
    ok(p.error.find("not available") != std::string::npos,
       "unknown SDF program fails loudly");
  }
  {
    Scene bad = make_scene();
    bad.find_first("OslSdf")->channel("boundsMin") = vec(2.0, -1.5, -1.5);
    EnginePlan p;
    std::string e;
    build_engine_plan(bad, "", &p, &e);
    ok(p.error.find("boundsMin") != std::string::npos,
       "inverted SDF bounds fail loudly");
  }
  {
    Scene scaled = make_scene();
    scaled.find_first("OslSdf")->channel("stepScale") = flt(0.5);
    EnginePlan p;
    std::string e;
    ok(build(scaled, &p, &e), "a custom step scale builds a plan");
    ok(p.sdfs.size() == 1 && p.sdfs[0].step_scale == 0.5,
       "step scale reaches the plan");
  }
  for (double bad_step : {0.05, 1.5}) {
    Scene bad = make_scene();
    bad.find_first("OslSdf")->channel("stepScale") = flt(bad_step);
    EnginePlan p;
    std::string e;
    build_engine_plan(bad, "", &p, &e);
    ok(p.error.find("stepScale") != std::string::npos,
       "out-of-range step scale fails loudly");
  }
  {
    // A hand-built packet cannot smuggle NaN/inf or non-positive scale,
    // bounds, epsilon or reach past the parser.
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    struct BadField {
      const char* name;
      Channel value;
      const char* error;
    };
    const BadField bad_fields[] = {
        {"scale", flt(inf), "scale"},
        {"scale", flt(0.0), "scale"},
        {"epsilon", flt(inf), "epsilon"},
        {"maxDistance", flt(inf), "maxDistance"},
        {"center", vec(nan, 0.0, 0.0), "center"},
        {"boundsMax", vec(1.5, inf, 1.5), "boundsMax"},
        {"power", flt(inf), "power"},
        {"bailout", flt(inf), "bailout"},
        {"foldScale", flt(nan), "foldScale"},
    };
    for (const BadField& bad_field : bad_fields) {
      Scene bad = make_scene();
      bad.find_first("OslSdf")->channel(bad_field.name) = bad_field.value;
      EnginePlan p;
      std::string e;
      build_engine_plan(bad, "", &p, &e);
      ok(p.error.find(bad_field.error) != std::string::npos,
         std::string("invalid SDF field fails loudly: ") + bad_field.name);
    }
  }
  // SDF-SC-1: changing a field's world scale updates its bounds, epsilon,
  // reach and march hit together, not only the DE scale.
  {
    Scene unscaled = make_scene();
    Scene scaled = make_scaled_scene(2.0);
    EnginePlan plain_plan, scaled_plan;
    std::string plain_err, scaled_err;
    ok(build(unscaled, &plain_plan, &plain_err), "scale 1 builds a plan");
    ok(build(scaled, &scaled_plan, &scaled_err), "scale 2 builds a plan");
    const PlanSdf& a = plain_plan.sdfs[0];
    const PlanSdf& b = scaled_plan.sdfs[0];
    ok(b.scale == 2.0, "scaled plan carries the effective field scale");
    ok(b.bounds_min.x == -3.0 && b.bounds_max.x == 3.0,
       "scaled plan carries world-scaled bounds");
    ok(b.epsilon == 0.002 && b.max_distance == 40.0,
       "scaled plan carries world-scaled stop distance and reach");
    const Ray ray1{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    const Ray ray2{{0.0, 0.0, 8.0}, {0.0, 0.0, -1.0}};
    double t1 = 0.0, t2 = 0.0;
    ok(sdf_march(a, ray1, 1e-3, 1e30, &t1), "scale 1 ray hits");
    ok(sdf_march(b, ray2, 1e-3, 1e30, &t2), "scale 2 ray hits");
    ok(std::fabs(t2 - 2.0 * t1) < 0.05,
       "a 2x field is twice as far from the 2x camera");
    RenderOptions opt;
    opt.spp = 2;
    opt.resolution_over = "48x36";
    std::vector<float> img1, img2;
    RenderStats st1, st2;
    std::string e1, e2;
    ok(render_core(unscaled, opt, &img1, &st1, &e1), "scale 1 renders");
    ok(render_core(scaled, opt, &img2, &st2, &e2), "scale 2 renders");
    ok(img1.size() == img2.size(), "both scales have the same extent");
    double sum = 0.0, hi = 0.0;
    for (size_t i = 0; i < img1.size() && i < img2.size(); ++i) {
      const double d = std::fabs(double(img1[i]) - double(img2[i]));
      sum += d;
      hi = std::max(hi, d);
    }
    const double mean = img1.empty() ? 0.0 : sum / double(img1.size());
    // The march stop threshold includes `max(1, t)`, so a uniformly scaled
    // field stops a little earlier at the larger world distance. Compare
    // silhouette overlap and framing rather than exact pixels; a broken
    // scale would move or clip the shape far beyond this edge tolerance.
    int hit1 = 0, hit2 = 0, both = 0;
    double cx1 = 0.0, cy1 = 0.0, cx2 = 0.0, cy2 = 0.0;
    for (int y = 0; y < 36; ++y) {
      for (int x = 0; x < 48; ++x) {
        const bool a = pixel_sum(img1, 48, 36, x, y) > 1e-6;
        const bool b = pixel_sum(img2, 48, 36, x, y) > 1e-6;
        if (a) {
          ++hit1;
          cx1 += x;
          cy1 += y;
        }
        if (b) {
          ++hit2;
          cx2 += x;
          cy2 += y;
        }
        if (a && b) ++both;
      }
    }
    const double iou =
        (hit1 + hit2 - both) > 0 ? double(both) / double(hit1 + hit2 - both)
                                 : 0.0;
    const double area_ratio =
        hit1 > 0 ? double(hit2) / double(hit1) : 0.0;
    const double centre_shift =
        hit1 > 0 && hit2 > 0
            ? std::hypot(cx1 / hit1 - cx2 / hit2, cy1 / hit1 - cy2 / hit2)
            : 99.0;
    std::printf("scaled SDF: mean=%.6f max=%.6f iou=%.4f area=%.4f shift=%.3f\n",
                mean, hi, iou, area_ratio, centre_shift);
    ok(mean < 0.06, "scaling the field and camera preserves overall shading");
    ok(iou > 0.8, "scaled silhouette overlaps the unscaled silhouette");
    ok(area_ratio > 0.8 && area_ratio < 1.2,
       "scaled shape covers about the same image area");
    ok(centre_shift < 0.5, "scaled shape stays framed in the same place");
  }

  // ── shared CPU math ────────────────────────────────────────────────────
  {
    const Ray miss{{10.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(!sdf_march(sdf, miss, 1e-3, 1e30, &t),
       "ray outside the bound box misses");

    const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    ok(sdf_march(sdf, ray, 1e-3, 1e30, &t), "center ray hits the Mandelbulb");
    ok(t > 1.0 && t < 4.0, "hit distance is inside the bound box");

    const Vec3 p = ray.o + ray.d * t;
    const Vec3 n = sdf_normal(sdf, p);
    ok(std::fabs(n.len() - 1.0) < 1e-9, "tetrahedron normal is unit length");
    ok(n.dot(ray.d) < 0.0, "normal faces the camera ray");

    const Ray into{{p + n * 0.1}, {n * -1.0}};
    const Ray away{{p + n * 0.1}, {n}};
    ok(sdf_occluded(sdf, into, 10.0), "shadow ray toward the shape is blocked");
    ok(!sdf_occluded(sdf, away, 10.0), "shadow ray away from the shape passes");

    double t2 = 0.0;
    ok(sdf_march(sdf, ray, 1e-3, 1e30, &t2) && t2 == t,
       "same frame and sample are deterministic");

    PlanSdf cautious = sdf;
    cautious.step_scale = 0.5;
    double t_slow = 0.0;
    ok(sdf_march(cautious, ray, 1e-3, 1e30, &t_slow),
       "a lower step scale still hits the surface");
    ok(std::fabs(t_slow - t) < 0.01,
       "a lower step scale lands on the same surface");

    PlanSdf animated = sdf;
    animated.power = 4.0;
    double t3 = 0.0;
    ok(sdf_march(animated, ray, 1e-3, 1e30, &t3) && t3 != t,
       "power is an animated uniform, not a recompile");
  }

  // ── Menger sponge program ──────────────────────────────────────────────
  {
    Scene sponge_scene = make_scene(8.0, kSdfMengerProgram, 1);
    EnginePlan sponge_plan;
    std::string sponge_err;
    ok(build(sponge_scene, &sponge_plan, &sponge_err),
       "Menger sponge scene builds a plan");
    ok(sponge_plan.sdfs.size() == 1, "Menger plan carries one SDF");
    const PlanSdf& sponge = sponge_plan.sdfs[0];
    ok(sponge.program == kSdfMengerProgram, "built-in Menger sponge program");
    ok(sponge.julia_c[0] == 2.0,
       "Menger: the classic fold offset is the default");

    // Level 1 keeps the (+,+,+) corner cube: a ray at (0.8, 0.8) down z
    // meets the front face at z = 1.
    const Ray ray{{0.8, 0.8, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(sponge, ray, 1e-3, 1e30, &t),
       "corner ray hits the Menger sponge");
    ok(t > 2.5 && t < 3.5, "Menger hit is near the front face");

    const Vec3 p = ray.o + ray.d * t;
    const Vec3 n = sdf_normal(sponge, p);
    ok(std::fabs(n.len() - 1.0) < 1e-9, "Menger normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Menger normal faces the camera ray");
    ok(sdf_occluded(sponge, Ray{p + n * 0.1, n * -1.0}, 10.0),
       "Menger shadow ray toward the shape is blocked");

    // The sponge's central tunnel is a through-hole, so the axis ray must
    // not stop on a surface.
    const Ray centre{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double through = 0.0;
    ok(!sdf_march(sponge, centre, 1e-3, 1e30, &through),
       "the Menger centre tunnel passes through");

    RenderOptions opt;
    opt.spp = 2;
    opt.resolution_over = "48x36";
    std::vector<float> img;
    RenderStats stats;
    sponge_err.clear();
    ok(render_core(make_scene(8.0, kSdfMengerProgram, 5), opt, &img, &stats,
                   &sponge_err),
       "CPU Menger transport renders");
    double maxpix = 0.0;
    int nonzero = 0;
    for (int y = 0; y < 36; ++y)
      for (int x = 0; x < 48; ++x) {
        const double v = pixel_sum(img, 48, 36, x, y);
        if (v > maxpix) maxpix = v;
        if (v > 1e-6) ++nonzero;
      }
    ok(maxpix > 0.1, "camera sees the lit Menger sponge");
    ok(nonzero > 100, "the Menger sponge covers a plausible image area");
    for (float v : img) ok(std::isfinite(v), "Menger image values are finite");

    // The fold period (the catalogue's "fold offset") widens or narrows the
    // tunnels without changing the recursion. 1.8 keeps the sponge but moves
    // the field; the cautious march must not find holes the default step
    // misses.
    Scene folded = make_scene(8.0, kSdfMengerProgram, 5);
    folded.find_first("OslSdf")->channel("foldOffset") = flt(1.8);
    EnginePlan folded_plan;
    std::string folded_err;
    ok(build(folded, &folded_plan, &folded_err),
       "Menger: a changed fold offset builds a plan");
    const PlanSdf& folded_sdf = folded_plan.sdfs[0];
    ok(folded_sdf.julia_c[0] == 1.8,
       "Menger: the fold offset reaches the plan");
    const Vec3 probe{0.2, 0.2, 0.0};
    ok(std::fabs(menger_sponge_distance(folded_sdf, probe) -
                 menger_sponge_distance(sponge, probe)) > 1e-6,
       "Menger: the fold offset changes the DE");
    PlanSdf cautious = folded_sdf;
    cautious.step_scale = 0.05;
    cautious.max_steps = 4000;
    int checked = 0;
    int mismatches = 0;
    for (int axis = 0; axis < 6; ++axis) {
      const Vec3 o = axis == 0   ? Vec3{0, 0, 4}
                     : axis == 1 ? Vec3{0, 0, -4}
                     : axis == 2 ? Vec3{4, 0, 0}
                     : axis == 3 ? Vec3{-4, 0, 0}
                     : axis == 4 ? Vec3{0, 4, 0}
                                 : Vec3{0, -4, 0};
      const Vec3 d = o * -0.25;
      const Vec3 up = std::fabs(d.y) > 0.9 ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
      const Vec3 right = cross(up, d).normalize();
      const Vec3 u = cross(d, right).normalize();
      for (int i = -20; i <= 20; ++i)
        for (int j = -20; j <= 20; ++j) {
          const Ray probe_ray{o + right * (0.09 * i) + u * (0.09 * j), d};
          double coarse_t = 0.0;
          double fine_t = 0.0;
          const bool coarse = sdf_march(folded_sdf, probe_ray, 1e-3, 100.0,
                                        &coarse_t);
          const bool cautious_hit =
              sdf_march(cautious, probe_ray, 1e-3, 100.0, &fine_t);
          ++checked;
          if (coarse != cautious_hit) ++mismatches;
        }
    }
    ok(mismatches * 100 <= checked,
       "Menger: the fold offset leaves no holes at the default step");
    Scene bad = folded;
    bad.find_first("OslSdf")->channel("foldOffset") = flt(1.5);
    EnginePlan bad_plan;
    std::string bad_err;
    ok(!build(bad, &bad_plan, &bad_err),
       "Menger: a fold offset below 1.6 is refused");
    bad.find_first("OslSdf")->channel("foldOffset") = flt(2.5);
    bad_err.clear();
    ok(!build(bad, &bad_plan, &bad_err),
       "Menger: a fold offset above 2.4 is refused");
  }

  // ── quaternion Julia program ───────────────────────────────────────────
  {
    Scene julia_scene = make_scene(2.0, kSdfJuliaProgram, 8);
    auto* js = julia_scene.find_first("OslSdf");
    js->channel("power") = flt(2.0);
    js->channel("juliaC") = vec(-0.2, 0.6, 0.2);
    js->channel("juliaW") = flt(0.2);
    EnginePlan julia_plan;
    std::string julia_err;
    ok(build(julia_scene, &julia_plan, &julia_err),
       "Julia scene builds a plan");
    const PlanSdf& julia = julia_plan.sdfs[0];
    ok(julia.program == kSdfJuliaProgram, "built-in Julia program");
    ok(std::fabs(julia.julia_c[0] + 0.2) < 1e-12 &&
           std::fabs(julia.julia_c[3] - 0.2) < 1e-12,
       "the Julia constant reaches the plan");
    check_quat_variants(julia_scene, "Julia");

    const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(julia, ray, 1e-3, 1e30, &t), "ray hits the Julia set");
    const Vec3 p = ray.o + ray.d * t;
    const Vec3 n = sdf_normal(julia, p);
    ok(std::fabs(n.len() - 1.0) < 1e-9, "Julia normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Julia normal faces the camera ray");
    ok(sdf_occluded(julia, Ray{p + n * 0.1, n * -1.0}, 10.0),
       "Julia shadow ray toward the shape is blocked");
    ok(!sdf_march(julia, Ray{{0.0, 0.0, 10.0}, {0.0, 0.0, 1.0}}, 1e-3, 1e30, &t),
       "a Julia ray marching away misses");
    check_image(julia_scene, "CPU Julia transport renders");

    Scene bad = julia_scene;
    bad.find_first("OslSdf")->channel("power") = flt(2.5);
    EnginePlan p2;
    std::string e2;
    build_engine_plan(bad, "", &p2, &e2);
    ok(p2.error.find("integer 2..8") != std::string::npos,
       "a non-integer Julia power fails loudly");
  }

  // ── Mandelbox program ──────────────────────────────────────────────────
  {
    Scene box_scene = make_scene(2.0, kSdfMandelboxProgram, 10);
    auto* bs = box_scene.find_first("OslSdf");
    bs->channel("foldScale") = flt(-1.5);
    bs->channel("minRadius") = flt(0.5);
    bs->channel("fixedRadius") = flt(1.0);
    bs->channel("boxLimit") = flt(0.8);
    bs->channel("boxRotation") = vec(0.0, 0.0, 1.0);
    bs->channel("boxRotationAngle") = flt(30.0);
    bs->channel("boxRotationOn") = truth(true);
    bs->channel("boundsMin") = vec(-3.0, -3.0, -3.0);
    bs->channel("boundsMax") = vec(3.0, 3.0, 3.0);
    EnginePlan box_plan;
    std::string box_err;
    ok(build(box_scene, &box_plan, &box_err), "Mandelbox scene builds a plan");
    const PlanSdf& box = box_plan.sdfs[0];
    ok(box.program == kSdfMandelboxProgram, "built-in Mandelbox program");
    ok(box.fold_scale == -1.5 && box.min_radius == 0.5 &&
           box.fixed_radius == 1.0,
       "the Mandelbox folds reach the plan");
    ok(box.box_limit == 0.8, "the Mandelbox box limit reaches the plan");
    ok(box.rotate, "the Mandelbox rotation reaches the plan");
    ok(std::fabs(box.julia_c[3] - M_PI / 6.0) < 1e-12,
       "the Mandelbox rotation angle is radians in the plan");
    PlanSdf plain = box;
    plain.box_limit = 1.0;
    plain.rotate = false;
    const Vec3 box_probe{0.2, 0.1, 0.15};
    ok(std::fabs(mandelbox_distance(box, box_probe) -
                 mandelbox_distance(plain, box_probe)) > 1e-12,
       "the Mandelbox box limit and rotation change the DE");

    const Ray ray{{0.0, 0.0, 6.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(box, ray, 1e-3, 1e30, &t), "ray hits the Mandelbox");
    const Vec3 p = ray.o + ray.d * t;
    const Vec3 n = sdf_normal(box, p);
    ok(std::fabs(n.len() - 1.0) < 1e-9, "Mandelbox normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Mandelbox normal faces the camera ray");
    ok(sdf_occluded(box, Ray{p + n * 0.1, n * -1.0}, 10.0),
       "Mandelbox shadow ray toward the shape is blocked");
    ok(!sdf_march(box, Ray{{0.0, 0.0, 10.0}, {0.0, 0.0, 1.0}}, 1e-3, 1e30, &t),
       "a Mandelbox ray marching away misses");
    check_image(box_scene, "CPU Mandelbox transport renders");

    Scene bad = box_scene;
    bad.find_first("OslSdf")->channel("minRadius") = flt(2.0);
    EnginePlan p2;
    std::string e2;
    build_engine_plan(bad, "", &p2, &e2);
    ok(p2.error.find("fixedRadius") != std::string::npos,
       "an inverted Mandelbox sphere fold fails loudly");

    Scene flat = box_scene;
    flat.find_first("OslSdf")->channel("boxLimit") = flt(0.0);
    EnginePlan p3;
    std::string e3;
    build_engine_plan(flat, "", &p3, &e3);
    ok(p3.error.find("boxLimit") != std::string::npos,
       "a non-positive Mandelbox box limit fails loudly");
  }

  // ── quaternion Mandelbrot program ──────────────────────────────────────
  {
    check_warps();

    Scene quat_scene = make_scene(2.0, kSdfQuaternionProgram, 10);
    auto* qs = quat_scene.find_first("OslSdf");
    qs->channel("juliaW") = flt(0.0);
    EnginePlan quat_plan;
    std::string quat_err;
    ok(build(quat_scene, &quat_plan, &quat_err),
       "Quaternion scene builds a plan");
    const PlanSdf& quat = quat_plan.sdfs[0];
    ok(quat.program == kSdfQuaternionProgram,
       "built-in Quaternion program");
    ok(quat.julia_c[3] == 0.0, "the Quaternion slice reaches the plan");
    check_quat_variants(quat_scene, "Quaternion");

    const Ray ray{{0.2, 0.1, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(quat, ray, 1e-3, 1e30, &t),
       "ray hits the quaternion Mandelbrot");
    const Vec3 p = ray.o + ray.d * t;
    const Vec3 n = sdf_normal(quat, p);
    ok(std::fabs(n.len() - 1.0) < 1e-9, "Quaternion normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Quaternion normal faces the camera ray");
    ok(sdf_occluded(quat, Ray{p + n * 0.1, n * -1.0}, 10.0),
       "Quaternion shadow ray toward the shape is blocked");
    ok(!sdf_march(quat, Ray{{0.0, 0.0, 10.0}, {0.0, 0.0, 1.0}}, 1e-3, 1e30,
                  &t),
       "a Quaternion ray marching away misses");
    check_image(quat_scene, "CPU Quaternion transport renders");

    Scene bad = quat_scene;
    bad.find_first("OslSdf")->channel("power") = flt(2.5);
    EnginePlan p2;
    std::string e2;
    build_engine_plan(bad, "", &p2, &e2);
    ok(p2.error.find("integer 2..8") != std::string::npos,
       "a non-integer Quaternion power fails loudly");
  }

  // ── Sierpinski tetrahedron program ─────────────────────────────────────
  {
    Scene tet_scene = make_scene(8.0, kSdfSierpinskiProgram, 12);
    auto* ts = tet_scene.find_first("OslSdf");
    ts->channel("boundsMin") = vec(-2.0, -2.0, -2.0);
    ts->channel("boundsMax") = vec(2.0, 2.0, 2.0);
    EnginePlan tet_plan;
    std::string tet_err;
    ok(build(tet_scene, &tet_plan, &tet_err),
       "Sierpinski scene builds a plan");
    ok(tet_plan.sdfs.size() == 1, "Sierpinski plan carries one SDF");
    const PlanSdf& tet = tet_plan.sdfs[0];
    ok(tet.program == kSdfSierpinskiProgram,
       "built-in Sierpinski tetrahedron program");
    ok(tet.iterations == 12, "the Sierpinski depth reaches the plan");

    const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(tet, ray, 1e-3, 1e30, &t),
       "center ray hits the Sierpinski tetrahedron");
    ok(t > 2.5 && t < 3.5, "Sierpinski hit is near the front face");

    const Vec3 p = ray.o + ray.d * t;
    const Vec3 n = sdf_normal(tet, p);
    ok(std::fabs(n.len() - 1.0) < 1e-9, "Sierpinski normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Sierpinski normal faces the camera ray");
    ok(sdf_occluded(tet, Ray{p + n * 0.1, n * -1.0}, 10.0),
       "Sierpinski shadow ray toward the shape is blocked");
    ok(!sdf_march(tet, Ray{{0.0, 0.0, 4.0}, {0.0, 0.0, 1.0}}, 1e-3, 1e30,
                  &t),
       "a Sierpinski ray marching away misses");
    ok(!sdf_march(tet, Ray{{3.0, 0.0, 4.0}, {0.0, 0.0, -1.0}}, 1e-3, 1e30,
                  &t),
       "a Sierpinski ray outside the bounds misses");
    check_image(tet_scene, "CPU Sierpinski transport renders");
  }

  // ── the escape-time families (programs 6..10) ──────────────────────────
  check_escape_program(kSdfBulbJuliaProgram, "Mandelbulb Julia", 8.0, 10, 1.5,
                       0.0);
  check_escape_program(kSdfBurningShipProgram, "Burning Ship", 2.0, 12, 2.0,
                       0.0);
  check_escape_program(kSdfMandelbarProgram, "Mandelbar", 2.0, 12, 2.0, 0.0);
  check_escape_program(kSdfCelticProgram, "Celtic", 2.0, 12, 2.0, 0.0);
  check_escape_program(kSdfBicomplexProgram, "Bicomplex", 2.0, 12, 2.0, 0.1);

  // ── the Kleinian limit set (program 11) ────────────────────────────────
  {
    Scene klein = make_scene(8.0, kSdfKleinianProgram, 12);
    auto* item = klein.find_first("OslSdf");
    item->channel("boundsMin") = vec(-1.5, -1.5, -1.5);
    item->channel("boundsMax") = vec(1.5, 1.5, 1.5);
    item->channel("juliaC") = vec(0.5, 0.5, 0.5);
    item->channel("minRadius") = flt(0.01);
    EnginePlan p;
    std::string e;
    ok(build(klein, &p, &e), "Kleinian: scene builds a plan");
    ok(p.sdfs.size() == 1, "Kleinian: plan carries one SDF");
    const PlanSdf& s = p.sdfs[0];
    ok(s.program == kSdfKleinianProgram, "Kleinian: program reaches the plan");
    ok(s.inversion_radius == 1.0 && s.similarity_scale == 2.0,
       "Kleinian: inversion and similarity defaults reach the plan");
    ok(s.min_radius == 0.01, "Kleinian: clamp radius reaches the plan");
    const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(s, ray, 1e-3, 1e30, &t),
       "Kleinian: center ray hits the shape");
    ok(t > 0.2 && t < 4.0, "Kleinian: hit is in front of the camera");
    const Vec3 pt = ray.o + ray.d * t;
    const Vec3 n = sdf_normal(s, pt);
    ok(std::fabs(n.len() - 1.0) < 1e-6, "Kleinian: normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Kleinian: normal faces the camera ray");
    check_image(klein, "CPU Kleinian transport renders");
    // The rows are validated as a set.
    for (const char* channel : {"inversionRadius", "similarityScale"}) {
      Scene bad = klein;
      bad.find_first("OslSdf")->channel(channel) = flt(0.0);
      EnginePlan bp;
      std::string be;
      build_engine_plan(bad, "", &bp, &be);
      ok(bp.error.find(channel) != std::string::npos,
         "Kleinian: an out-of-range row fails loudly");
    }
  }

  // ── the Apollonian gasket (program 12) ─────────────────────────────────
  {
    Scene apollo = make_scene(8.0, kSdfApollonianProgram, 12);
    auto* item = apollo.find_first("OslSdf");
    item->channel("boundsMin") = vec(-2.0, -2.0, -2.0);
    item->channel("boundsMax") = vec(2.0, 2.0, 2.0);
    item->channel("juliaC") = vec(1.0, 1.0, 1.0);
    item->channel("minRadius") = flt(0.01);
    EnginePlan p;
    std::string e;
    ok(build(apollo, &p, &e), "Apollonian: scene builds a plan");
    ok(p.sdfs.size() == 1, "Apollonian: plan carries one SDF");
    const PlanSdf& s = p.sdfs[0];
    ok(s.program == kSdfApollonianProgram,
       "Apollonian: program reaches the plan");
    ok(s.inversion_radius == 1.0 && s.similarity_scale == 2.0,
       "Apollonian: inversion and similarity defaults reach the plan");
    ok(s.min_radius == 0.01, "Apollonian: clamp radius reaches the plan");
    // The tetrahedral fold must not be the Kleinian abs fold.
    const Vec3 fold_probe{1.0, -1.0, 0.0};
    ok(std::fabs(apollonian_distance(s, fold_probe) -
                 kleinian_distance(s, fold_probe)) > 1e-9,
       "Apollonian: the tetrahedral fold differs from the Kleinian fold");
    // The centre line runs through a tunnel; this ray enters a chamber.
    const Ray ray{{0.2, 0.1, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(s, ray, 1e-3, 1e30, &t),
       "Apollonian: a chamber ray hits the shape");
    ok(t > 2.5 && t < 3.5, "Apollonian: hit is near the front face");
    const Vec3 pt = ray.o + ray.d * t;
    const Vec3 n = sdf_normal(s, pt);
    ok(std::fabs(n.len() - 1.0) < 1e-6, "Apollonian: normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Apollonian: normal faces the camera ray");
    check_image(apollo, "CPU Apollonian transport renders");
    // The rows are validated as a set.
    for (const char* channel : {"inversionRadius", "similarityScale"}) {
      Scene bad = apollo;
      bad.find_first("OslSdf")->channel(channel) = flt(0.0);
      EnginePlan bp;
      std::string be;
      build_engine_plan(bad, "", &bp, &be);
      ok(bp.error.find(channel) != std::string::npos,
         "Apollonian: an out-of-range row fails loudly");
    }
  }

  // ── the Koch snowflake prism (program 13) ─────────────────────────────
  {
    Scene koch = make_scene(8.0, kSdfKochProgram, 12);
    auto* item = koch.find_first("OslSdf");
    item->channel("boundsMin") = vec(-1.5, -1.5, -1.5);
    item->channel("boundsMax") = vec(1.5, 1.5, 1.5);
    // Scale up so the snowflake covers a plausible part of the test frame.
    item->channel("scale") = flt(3.0);
    item->channel("halfThickness") = flt(0.25);
    EnginePlan p;
    std::string e;
    ok(build(koch, &p, &e), "Koch: scene builds a plan");
    ok(p.sdfs.size() == 1, "Koch: plan carries one SDF");
    const PlanSdf& s = p.sdfs[0];
    ok(s.program == kSdfKochProgram, "Koch: program reaches the plan");
    ok(s.julia_c[0] == 0.25, "Koch: half-thickness reaches the plan");
    // The cross-section is negative at the centre and positive outside; the
    // slab rejects points beyond the prism's faces.
    ok(koch_prism_distance(s, Vec3{0, 0, 0}) < 0.0,
       "Koch: the centre is inside the snowflake");
    ok(koch_prism_distance(s, Vec3{0, 0, 100}) > 0.0,
       "Koch: points beyond the slab are outside");
    const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(s, ray, 1e-3, 1e30, &t),
       "Koch: center ray hits the prism");
    ok(t > 2.5 && t < 4.0, "Koch: hit is in front of the camera");
    const Vec3 pt = ray.o + ray.d * t;
    const Vec3 n = sdf_normal(s, pt);
    ok(std::fabs(n.len() - 1.0) < 1e-6, "Koch: normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Koch: normal faces the camera ray");
    // The slab edges are sharp; an off-axis ray inside the cross-section must
    // still land at the default (0.9) step rather than fall through a hole.
    const Ray edge{{0.4, 0.4, 4.0}, {0.0, 0.0, -1.0}};
    double te = 0.0;
    ok(sdf_march(s, edge, 1e-3, 1e30, &te),
       "Koch: an off-axis ray inside the snowflake hits");
    check_image(koch, "CPU Koch transport renders");
    // The slab half-thickness is validated.
    Scene bad = koch;
    bad.find_first("OslSdf")->channel("halfThickness") = flt(0.0);
    EnginePlan bp;
    std::string be;
    build_engine_plan(bad, "", &bp, &be);
    ok(bp.error.find("halfThickness") != std::string::npos,
       "Koch: a non-positive half-thickness fails loudly");
  }

  // ── the polyhedral KIFS (program 14) ───────────────────────────────────
  {
    struct Mode {
      int number;
      Vec3 offset;
      const char* name;
    } modes[] = {
        {kSdfPolyhedronTetrahedron, {-1.8, -0.9, 0.0}, "tetrahedron"},
        {kSdfPolyhedronOctahedron, {0.5, 1.0, 1.0}, "octahedron"},
        {kSdfPolyhedronDodecahedron, {2.2, -1.1, 0.0}, "dodecahedron"},
        {kSdfPolyhedronIcosahedron, {1.6, -0.8, -0.8}, "icosahedron"},
    };
    for (const Mode& mode : modes) {
      Scene scene = make_scene(8.0, kSdfPolyhedralProgram, 10);
      auto* item = scene.find_first("OslSdf");
      item->channel("boundsMin") = vec(-2.0, -2.0, -2.0);
      item->channel("boundsMax") = vec(2.0, 2.0, 2.0);
      item->channel("foldScale") = flt(2.0);
      item->channel("juliaC") =
          vec(mode.offset.x, mode.offset.y, mode.offset.z);
      item->channel("polyhedron") = integer(mode.number);
      EnginePlan p;
      std::string e;
      ok(build(scene, &p, &e),
         "Polyhedral: scene builds a plan (" + std::string(mode.name) + ")");
      ok(p.sdfs.size() == 1, "Polyhedral: plan carries one SDF");
      const PlanSdf& s = p.sdfs[0];
      ok(s.program == kSdfPolyhedralProgram, "Polyhedral: program reaches the plan");
      ok(s.polyhedron == mode.number, "Polyhedral: solid reaches the plan");
      ok(s.fold_scale == 2.0, "Polyhedral: fold scale reaches the plan");
      // A camera ray bundle must find the fractal: the attractor is spiky, so
      // one center ray is not reliable for every solid.
      int hits = 0;
      for (int i = -4; i <= 4; ++i)
        for (int j = -4; j <= 4; ++j) {
          const Ray r{{0.22 * i, 0.22 * j, 4.0}, {0.0, 0.0, -1.0}};
          double t = 0.0;
          if (sdf_march(s, r, 1e-3, 1e30, &t)) ++hits;
        }
      ok(hits > 0,
         "Polyhedral: camera rays hit the " + std::string(mode.name));
      // The fold is only approximately conservative at chamber edges. At the
      // default step it must find the same surface a cautious march does:
      // compare hit masks over six axis views, allowing a small silhouette
      // tolerance (the coarse-vs-fine probes measured under 0.2%).
      PlanSdf fine = s;
      fine.step_scale = 0.05;
      fine.max_steps = 4000;
      int checked = 0;
      int mismatches = 0;
      for (int axis = 0; axis < 6; ++axis) {
        const Vec3 o = axis == 0   ? Vec3{0, 0, 5}
                       : axis == 1 ? Vec3{0, 0, -5}
                       : axis == 2 ? Vec3{5, 0, 0}
                       : axis == 3 ? Vec3{-5, 0, 0}
                       : axis == 4 ? Vec3{0, 5, 0}
                                   : Vec3{0, -5, 0};
        const Vec3 d = o * -0.2;
        const Vec3 up = std::fabs(d.y) > 0.9 ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
        const Vec3 right = cross(up, d).normalize();
        const Vec3 u = cross(d, right).normalize();
        for (int i = -20; i <= 20; ++i)
          for (int j = -20; j <= 20; ++j) {
            const Ray ray{o + right * (0.13 * i) + u * (0.13 * j), d};
            double coarse_t = 0.0;
            double fine_t = 0.0;
            const bool coarse = sdf_march(s, ray, 1e-3, 100.0, &coarse_t);
            const bool cautious = sdf_march(fine, ray, 1e-3, 100.0, &fine_t);
            ++checked;
            if (coarse != cautious) ++mismatches;
          }
      }
      ok(mismatches * 100 <= checked,
         "Polyhedral: the default step finds no holes (" +
             std::string(mode.name) + ")");
      // The surface normal at a hit is unit length and faces the camera.
      for (int i = -4; i <= 4 && hits > 0; ++i) {
        const Ray r{{0.22 * i, 0.0, 4.0}, {0.0, 0.0, -1.0}};
        double t = 0.0;
        if (!sdf_march(s, r, 1e-3, 1e30, &t)) continue;
        const Vec3 n = sdf_normal(s, r.o + r.d * t);
        ok(std::fabs(n.len() - 1.0) < 1e-6,
           "Polyhedral: normal is unit length");
        ok(n.dot(r.d) < 0.0, "Polyhedral: normal faces the camera ray");
        break;
      }
    }
    // The fold scale must exceed 1 and stay within the catalogue's cap.
    {
      Scene bad = make_scene(8.0, kSdfPolyhedralProgram, 10);
      bad.find_first("OslSdf")->channel("foldScale") = flt(1.0);
      EnginePlan p;
      std::string e;
      build_engine_plan(bad, "", &p, &e);
      ok(p.error.find("foldScale") != std::string::npos,
         "Polyhedral: a scale of 1 fails loudly");
    }
    // An unknown solid is refused, not silently folded as a tetrahedron.
    {
      Scene bad = make_scene(8.0, kSdfPolyhedralProgram, 10);
      bad.find_first("OslSdf")->channel("polyhedron") =
          integer(kSdfPolyhedronCount);
      EnginePlan p;
      std::string e;
      build_engine_plan(bad, "", &p, &e);
      ok(p.error.find("polyhedron") != std::string::npos,
         "Polyhedral: an unknown solid fails loudly");
    }
    Scene icon = make_scene(8.0, kSdfPolyhedralProgram, 10);
    auto* icon_sdf = icon.find_first("OslSdf");
    icon_sdf->channel("boundsMin") = vec(-2.0, -2.0, -2.0);
    icon_sdf->channel("boundsMax") = vec(2.0, 2.0, 2.0);
    icon_sdf->channel("foldScale") = flt(2.0);
    icon_sdf->channel("juliaC") = vec(1.6, -0.8, -0.8);
    icon_sdf->channel("polyhedron") = integer(kSdfPolyhedronIcosahedron);
    check_image(icon, "CPU polyhedral KIFS transport renders");
  }

  // ── the true 3D Koch surface (program 15) ─────────────────────────────
  {
    Scene surface = make_scene(8.0, kSdfKochSurfaceProgram, 12);
    auto* item = surface.find_first("OslSdf");
    item->channel("boundsMin") = vec(-0.9, -0.9, -0.9);
    item->channel("boundsMax") = vec(0.9, 0.9, 0.9);
    item->channel("halfThickness") = flt(0.05);
    EnginePlan p;
    std::string e;
    ok(build(surface, &p, &e), "Koch surface: scene builds a plan");
    ok(p.sdfs.size() == 1, "Koch surface: plan carries one SDF");
    const PlanSdf& s = p.sdfs[0];
    ok(s.program == kSdfKochSurfaceProgram,
       "Koch surface: program reaches the plan");
    ok(s.julia_c[0] == 0.05, "Koch surface: half-thickness reaches the plan");
    // A vertex of the base triangle belongs to the attractor: the shell's
    // signed distance is negative there, positive well away from the surface.
    const double inv_sqrt3 = 1.0 / std::sqrt(3.0);
    ok(koch_surface_distance(s, Vec3{inv_sqrt3, 0.0, 0.0}) < 0.0,
       "Koch surface: a point on the attractor is inside the shell");
    ok(koch_surface_distance(s, Vec3{0.0, 0.0, 10.0}) > 0.0,
       "Koch surface: a distant point is outside the shell");
    // Thickness is a real channel: it moves the shell's zero set without
    // touching the glossy or any other program field.
    Scene thick = surface;
    thick.find_first("OslSdf")->channel("halfThickness") = flt(0.2);
    EnginePlan tp;
    std::string te;
    ok(build(thick, &tp, &te), "Koch surface: thicker scene builds a plan");
    const Vec3 probe{0.2, 0.2, 0.2};
    ok(std::fabs(koch_surface_distance(tp.sdfs[0], probe) -
                 koch_surface_distance(s, probe)) > 0.1,
       "Koch surface: the shell's half-thickness changes the DE");
    const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(s, ray, 1e-3, 1e30, &t), "Koch surface: center ray hits");
    ok(t > 3.0 && t < 4.0, "Koch surface: hit is in front of the camera");
    const Vec3 n = sdf_normal(s, ray.o + ray.d * t);
    ok(std::fabs(n.len() - 1.0) < 1e-6,
       "Koch surface: normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Koch surface: normal faces the camera ray");
    // The estimate is conservative: the default 0.9 step must find the same
    // surface a cautious march does, from the front and from the side.
    PlanSdf fine = s;
    fine.step_scale = 0.1;
    fine.max_steps = 2000;
    int checked = 0;
    int mismatches = 0;
    for (int axis = 0; axis < 2; ++axis) {
      const Vec3 o = axis == 0 ? Vec3{0, 0, 4} : Vec3{4, 0, 0};
      const Vec3 d = o * -0.25;
      const Vec3 right = cross(Vec3{0, 1, 0}, d).normalize();
      const Vec3 u = cross(d, right).normalize();
      for (int i = -10; i <= 10; ++i)
        for (int j = -10; j <= 10; ++j) {
          const Ray r{o + right * (0.09 * i) + u * (0.09 * j), d};
          double tc = 0.0;
          double tf = 0.0;
          const bool coarse = sdf_march(s, r, 1e-3, 10.0, &tc);
          const bool cautious = sdf_march(fine, r, 1e-3, 10.0, &tf);
          ++checked;
          if (coarse != cautious) ++mismatches;
        }
    }
    ok(mismatches * 100 <= checked,
       "Koch surface: the default step finds no holes");
    check_image(surface, "CPU Koch surface transport renders");
    // A non-positive thickness is refused by name, like the prism's slab.
    Scene bad = surface;
    bad.find_first("OslSdf")->channel("halfThickness") = flt(0.0);
    EnginePlan bp;
    std::string be;
    build_engine_plan(bad, "", &bp, &be);
    ok(bp.error.find("halfThickness") != std::string::npos,
       "Koch surface: a non-positive half-thickness fails loudly");
    Scene unknown = surface;
    unknown.find_first("OslSdf")->channel("program") =
        integer(kSdfPlanarReliefProgram + 1);
    EnginePlan up;
    std::string ue;
    build_engine_plan(unknown, "", &up, &ue);
    ok(up.error.find("not available") != std::string::npos,
       "Koch surface: an unknown program fails loudly");
  }

  // ── the bicomplex Julia set (program 16) ───────────────────────────────
  {
    Scene julia = make_scene(2.0, kSdfBicomplexJuliaProgram, 12);
    auto* item = julia.find_first("OslSdf");
    item->channel("boundsMin") = vec(-2.0, -2.0, -2.0);
    item->channel("boundsMax") = vec(2.0, 2.0, 2.0);
    // c = 0.4i; the whole four-part constant, with the slice in fixedRadius.
    item->channel("juliaC") = vec(0.0, 0.4, 0.0);
    item->channel("juliaW") = flt(0.0);
    item->channel("fixedRadius") = flt(0.1);
    item->channel("stepScale") = flt(0.6);
    EnginePlan p;
    std::string e;
    ok(build(julia, &p, &e),
       "Bicomplex Julia: scene builds a plan");
    ok(p.sdfs.size() == 1, "Bicomplex Julia: plan carries one SDF");
    const PlanSdf& s = p.sdfs[0];
    ok(s.program == kSdfBicomplexJuliaProgram,
       "Bicomplex Julia: program reaches the plan");
    ok(s.julia_c[0] == 0.0 && s.julia_c[1] == 0.4 &&
           s.julia_c[2] == 0.0 && s.julia_c[3] == 0.0,
       "Bicomplex Julia: all four constant parts reach the plan");
    ok(s.fixed_radius == 0.1,
       "Bicomplex Julia: the slice reaches the plan");
    ok(s.step_scale == 0.6, "Bicomplex Julia: step scale reaches the plan");
    // The origin's orbit is bounded: it is inside the set, while a distant
    // point is clearly outside.
    ok(bicomplex_julia_distance(s, Vec3{0.0, 0.0, 0.0}) < 0.05,
       "Bicomplex Julia: the origin is inside the set");
    ok(bicomplex_julia_distance(s, Vec3{0.0, 0.0, 10.0}) > 1.0,
       "Bicomplex Julia: a distant point is outside");
    // The slice is real geometry: moving it changes the estimate.
    PlanSdf other_slice = s;
    other_slice.fixed_radius = 0.4;
    const Vec3 probe{0.7, 0.3, 0.2};
    ok(std::fabs(bicomplex_julia_distance(other_slice, probe) -
                 bicomplex_julia_distance(s, probe)) > 0.1,
       "Bicomplex Julia: the slice changes the DE");
    const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(s, ray, 1e-3, 1e30, &t),
       "Bicomplex Julia: center ray hits");
    ok(t > 0.0 && t < 4.0,
       "Bicomplex Julia: hit is in front of the camera");
    const Vec3 n = sdf_normal(s, ray.o + ray.d * t);
    ok(std::fabs(n.len() - 1.0) < 1e-6,
       "Bicomplex Julia: normal is unit length");
    ok(n.dot(ray.d) < 0.0,
       "Bicomplex Julia: normal faces the camera ray");
    ok(sdf_occluded(s, Ray{ray.o + ray.d * t + n * 0.1, n * -1.0}, 10.0),
       "Bicomplex Julia: shadow ray toward the shape is blocked");
    ok(!sdf_march(s, Ray{{0.0, 0.0, 4.0}, {0.0, 0.0, 1.0}}, 1e-3, 1e30, &t),
       "Bicomplex Julia: a ray marching away misses");
    ok(!sdf_march(s, Ray{{3.0, 0.0, 4.0}, {0.0, 0.0, -1.0}}, 1e-3, 1e30, &t),
       "Bicomplex Julia: a ray outside the bounds misses");
    // The estimate is conservative: the default 0.6 step must find the same
    // surface a cautious march does.
    PlanSdf fine = s;
    fine.step_scale = 0.1;
    fine.max_steps = 2000;
    int checked = 0;
    int mismatches = 0;
    for (int axis = 0; axis < 2; ++axis) {
      const Vec3 o = axis == 0 ? Vec3{0, 0, 4} : Vec3{4, 0, 0};
      const Vec3 d = o * -0.25;
      const Vec3 right = cross(Vec3{0, 1, 0}, d).normalize();
      const Vec3 u = cross(d, right).normalize();
      for (int i = -10; i <= 10; ++i)
        for (int j = -10; j <= 10; ++j) {
          const Ray r{o + right * (0.09 * i) + u * (0.09 * j), d};
          double tc = 0.0;
          double tf = 0.0;
          const bool coarse = sdf_march(s, r, 1e-3, 10.0, &tc);
          const bool cautious = sdf_march(fine, r, 1e-3, 10.0, &tf);
          ++checked;
          if (coarse != cautious) ++mismatches;
        }
    }
    ok(mismatches * 100 <= checked,
       "Bicomplex Julia: the default step finds no holes");
    check_image(julia, "CPU Bicomplex Julia transport renders");
    // A non-finite slice is refused by name.
    Scene bad = julia;
    bad.find_first("OslSdf")->channel("fixedRadius") = flt(std::nan(""));
    EnginePlan bp;
    std::string be;
    build_engine_plan(bad, "", &bp, &be);
    ok(bp.error.find("fixedRadius") != std::string::npos,
       "Bicomplex Julia: a non-finite slice fails loudly");
    Scene unknown = julia;
    unknown.find_first("OslSdf")->channel("program") =
        integer(kSdfPlanarReliefProgram + 1);
    EnginePlan up;
    std::string ue;
    build_engine_plan(unknown, "", &up, &ue);
    ok(up.error.find("not available") != std::string::npos,
       "Bicomplex Julia: an unknown program fails loudly");
  }

  // ── the periodic surfaces (program 17) ─────────────────────────────────
  {
    Scene surface = make_scene(2.0, kSdfPeriodicSurfaceProgram, 10);
    auto* item = surface.find_first("OslSdf");
    item->channel("boundsMin") = vec(-3.2, -3.2, -3.2);
    item->channel("boundsMax") = vec(3.2, 3.2, 3.2);
    item->channel("power") = flt(2.0);  // frequency
    item->channel("halfThickness") = flt(0.1);
    item->channel("stepScale") = flt(0.5);
    EnginePlan p;
    std::string e;
    ok(build(surface, &p, &e), "Periodic surface: scene builds a plan");
    ok(p.sdfs.size() == 1, "Periodic surface: plan carries one SDF");
    const PlanSdf& s = p.sdfs[0];
    ok(s.program == kSdfPeriodicSurfaceProgram,
       "Periodic surface: program reaches the plan");
    ok(s.variant == kSdfPeriodicGyroid,
       "Periodic surface: the gyroid kind reaches the plan");
    ok(s.power == 2.0, "Periodic surface: frequency reaches the plan");
    ok(s.julia_c[0] == 0.1,
       "Periodic surface: shell half-thickness reaches the plan");
    // The gyroid passes through the origin; the shell's half-thickness makes
    // it inside there, while a point far outside is clearly outside.
    ok(periodic_surface_distance(s, Vec3{0.0, 0.0, 0.0}) < 0.0,
       "Periodic surface: a point on the field is inside the shell");
    ok(periodic_surface_distance(s, Vec3{0.0, 0.0, 10.0}) > 0.0,
       "Periodic surface: a distant point is outside");
    // The surface kind, frequency and thickness are all real channels.
    PlanSdf schwarz = s;
    schwarz.variant = kSdfPeriodicSchwarzP;
    PlanSdf schwarz_d = s;
    schwarz_d.variant = kSdfPeriodicSchwarzD;
    PlanSdf faster = s;
    faster.power = 4.0;
    PlanSdf thicker = s;
    thicker.julia_c[0] = 0.3;
    const Vec3 probe{0.4, 0.3, 0.2};
    ok(std::fabs(periodic_surface_distance(schwarz, probe) -
                 periodic_surface_distance(s, probe)) > 0.02,
       "Periodic surface: Schwarz P changes the DE");
    ok(std::fabs(periodic_surface_distance(schwarz_d, probe) -
                 periodic_surface_distance(s, probe)) > 0.02,
       "Periodic surface: Schwarz D changes the DE");
    ok(std::fabs(periodic_surface_distance(faster, probe) -
                 periodic_surface_distance(s, probe)) > 0.02,
       "Periodic surface: frequency changes the DE");
    ok(std::fabs(periodic_surface_distance(thicker, probe) -
                 periodic_surface_distance(s, probe)) > 0.1,
       "Periodic surface: shell half-thickness changes the DE");
    const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(s, ray, 1e-3, 1e30, &t), "Periodic surface: center ray hits");
    ok(t > 0.0 && t < 4.0,
       "Periodic surface: hit is in front of the camera");
    const Vec3 n = sdf_normal(s, ray.o + ray.d * t);
    ok(std::fabs(n.len() - 1.0) < 1e-6,
       "Periodic surface: normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Periodic surface: normal faces the camera ray");
    // The estimate is only locally a bound. A plan asking for a full step is
    // capped at half, and the capped march must find the same surface a
    // cautious march does.
    PlanSdf full = s;
    full.step_scale = 1.0;
    PlanSdf fine = s;
    fine.step_scale = 0.1;
    fine.max_steps = 2000;
    int checked = 0;
    int mismatches = 0;
    for (int axis = 0; axis < 2; ++axis) {
      const Vec3 o = axis == 0 ? Vec3{0, 0, 5} : Vec3{5, 0, 0};
      const Vec3 d = o * -0.2;
      const Vec3 right = cross(Vec3{0, 1, 0}, d).normalize();
      const Vec3 u = cross(d, right).normalize();
      for (int i = -10; i <= 10; ++i)
        for (int j = -10; j <= 10; ++j) {
          const Ray r{o + right * (0.12 * i) + u * (0.12 * j), d};
          double tc = 0.0;
          double tf = 0.0;
          const bool coarse = sdf_march(full, r, 1e-3, 12.0, &tc);
          const bool cautious = sdf_march(fine, r, 1e-3, 12.0, &tf);
          ++checked;
          if (coarse != cautious) ++mismatches;
        }
    }
    ok(mismatches * 100 <= checked,
       "Periodic surface: the capped step finds no holes");
    check_image(surface, "CPU periodic-surface transport renders");
    // A bad kind, frequency or thickness is refused by name.
    Scene bad_kind = surface;
    bad_kind.find_first("OslSdf")->channel("surfaceKind") = integer(3);
    EnginePlan bk;
    std::string bke;
    build_engine_plan(bad_kind, "", &bk, &bke);
    ok(bk.error.find("surfaceKind") != std::string::npos,
       "Periodic surface: an unknown kind fails loudly");
    Scene slow = surface;
    slow.find_first("OslSdf")->channel("power") = flt(0.1);
    EnginePlan sp;
    std::string spe;
    build_engine_plan(slow, "", &sp, &spe);
    ok(sp.error.find("frequency") != std::string::npos,
       "Periodic surface: a frequency below the range fails loudly");
    Scene thin = surface;
    thin.find_first("OslSdf")->channel("halfThickness") = flt(0.0);
    EnginePlan tp;
    std::string tpe;
    build_engine_plan(thin, "", &tp, &tpe);
    ok(tp.error.find("halfThickness") != std::string::npos,
       "Periodic surface: a non-positive half-thickness fails loudly");
    Scene unknown = surface;
    unknown.find_first("OslSdf")->channel("program") = integer(kSdfPlanarReliefProgram + 1);
    EnginePlan up;
    std::string ue;
    build_engine_plan(unknown, "", &up, &ue);
    ok(up.error.find("not available") != std::string::npos,
       "Periodic surface: an unknown program fails loudly");
  }

  // ── the planar escape-time reliefs (program 18) ────────────────────────
  {
    Scene planar = make_scene(2.0, kSdfPlanarReliefProgram, 32);
    auto* item = planar.find_first("OslSdf");
    item->channel("boundsMin") = vec(-2.5, -2.0, -0.3);
    item->channel("boundsMax") = vec(1.5, 1.5, 0.3);
    item->channel("halfThickness") = flt(0.15);
    item->channel("stepScale") = flt(0.5);
    EnginePlan p;
    std::string e;
    ok(build(planar, &p, &e), "Planar relief: scene builds a plan");
    ok(p.sdfs.size() == 1, "Planar relief: plan carries one SDF");
    const PlanSdf& s = p.sdfs[0];
    ok(s.program == kSdfPlanarReliefProgram,
       "Planar relief: program reaches the plan");
    ok(s.variant == kSdfPlanarMandelbrot,
       "Planar relief: the Mandelbrot kind reaches the plan");
    ok(s.julia_c[0] == 0.15,
       "Planar relief: slab half-thickness reaches the plan");
    // The origin is inside the Mandelbrot set and the slab is around z = 0,
    // so it is inside; far above the slab it is clearly outside.
    ok(planar_relief_distance(s, Vec3{0.0, 0.0, 0.0}) < 0.0,
       "Planar relief: the origin is inside the set and slab");
    ok(planar_relief_distance(s, Vec3{0.0, 0.0, 10.0}) > 0.0,
       "Planar relief: a distant point is outside");
    // Every published set, the slab and the iteration cap are real channels.
    PlanSdf ship = s;
    ship.variant = kSdfPlanarBurningShip;
    PlanSdf tricorn = s;
    tricorn.variant = kSdfPlanarTricorn;
    PlanSdf celtic = s;
    celtic.variant = kSdfPlanarCeltic;
    PlanSdf buffalo = s;
    buffalo.variant = kSdfPlanarBuffalo;
    PlanSdf thicker = s;
    thicker.julia_c[0] = 0.3;
    PlanSdf fewer = s;
    fewer.iterations = 4;
    // A point inside the slab where every set's own estimate differs from
    // the Mandelbrot's.
    const Vec3 probe{-0.975, -1.25, 0.0};
    ok(std::fabs(planar_relief_distance(ship, probe) -
                 planar_relief_distance(s, probe)) > 0.02,
       "Planar relief: Burning Ship changes the DE");
    ok(std::fabs(planar_relief_distance(tricorn, probe) -
                 planar_relief_distance(s, probe)) > 0.02,
       "Planar relief: Tricorn changes the DE");
    ok(std::fabs(planar_relief_distance(celtic, probe) -
                 planar_relief_distance(s, probe)) > 0.02,
       "Planar relief: Celtic changes the DE");
    ok(std::fabs(planar_relief_distance(buffalo, probe) -
                 planar_relief_distance(s, probe)) > 0.02,
       "Planar relief: Buffalo changes the DE");
    // Just above the default slab, still inside the set: the thick slab
    // reaches it, so the estimate drops by the extra thickness.
    const Vec3 above{0.0, 0.0, 0.35};
    ok(std::fabs(planar_relief_distance(thicker, above) -
                 planar_relief_distance(s, above)) > 0.1,
       "Planar relief: slab half-thickness changes the DE");
    // Near the boundary the 4-iteration estimate and the 32-iteration one
    // land on different sides of the interior floor.
    const Vec3 boundary{-1.76, 0.0, 0.0};
    ok(std::fabs(planar_relief_distance(fewer, boundary) -
                 planar_relief_distance(s, boundary)) > 0.02,
       "Planar relief: iterations change the DE");
    const Ray ray{{0.0, 0.0, 4.0}, {0.0, 0.0, -1.0}};
    double t = 0.0;
    ok(sdf_march(s, ray, 1e-3, 1e30, &t), "Planar relief: center ray hits");
    ok(t > 0.0 && t < 4.0,
       "Planar relief: hit is in front of the camera");
    const Vec3 n = sdf_normal(s, ray.o + ray.d * t);
    ok(std::fabs(n.len() - 1.0) < 1e-6,
       "Planar relief: normal is unit length");
    ok(n.dot(ray.d) < 0.0, "Planar relief: normal faces the camera ray");
    // The interior sign is heuristic; a plan asking for a full step is
    // capped at half, and the capped march must find the same surface a
    // cautious march does.
    PlanSdf full = s;
    full.step_scale = 1.0;
    PlanSdf fine = s;
    fine.step_scale = 0.1;
    fine.max_steps = 2000;
    int checked = 0;
    int mismatches = 0;
    for (int axis = 0; axis < 2; ++axis) {
      const Vec3 o = axis == 0 ? Vec3{0, 0, 5} : Vec3{5, 0, 0};
      const Vec3 d = o * -0.2;
      const Vec3 right = cross(Vec3{0, 1, 0}, d).normalize();
      const Vec3 u = cross(d, right).normalize();
      for (int i = -10; i <= 10; ++i)
        for (int j = -10; j <= 10; ++j) {
          const Ray r{o + right * (0.12 * i) + u * (0.12 * j), d};
          double tc = 0.0;
          double tf = 0.0;
          const bool coarse = sdf_march(full, r, 1e-3, 12.0, &tc);
          const bool cautious = sdf_march(fine, r, 1e-3, 12.0, &tf);
          ++checked;
          if (coarse != cautious) ++mismatches;
        }
    }
    ok(mismatches * 100 <= checked,
       "Planar relief: the capped step finds no holes");
    check_image(planar, "CPU planar-relief transport renders");
    // A bad kind, a non-positive thickness or an unknown program is
    // refused by name.
    Scene bad_kind = planar;
    bad_kind.find_first("OslSdf")->channel("planarKind") = integer(5);
    EnginePlan bk;
    std::string bke;
    build_engine_plan(bad_kind, "", &bk, &bke);
    ok(bk.error.find("planarKind") != std::string::npos,
       "Planar relief: an unknown kind fails loudly");
    Scene thin = planar;
    thin.find_first("OslSdf")->channel("halfThickness") = flt(0.0);
    EnginePlan tp;
    std::string tpe;
    build_engine_plan(thin, "", &tp, &tpe);
    ok(tp.error.find("halfThickness") != std::string::npos,
       "Planar relief: a non-positive half-thickness fails loudly");
    Scene unknown = planar;
    unknown.find_first("OslSdf")->channel("program") = integer(kSdfPlanarReliefProgram + 1);
    EnginePlan up;
    std::string ue;
    build_engine_plan(unknown, "", &up, &ue);
    ok(up.error.find("not available") != std::string::npos,
       "Planar relief: an unknown program fails loudly");
  }

  // ── transport image ────────────────────────────────────────────────────
  {
    RenderOptions opt;
    opt.spp = 2;
    opt.resolution_over = "48x36";
    std::vector<float> img;
    RenderStats stats;
    err.clear();
    ok(render_core(scene, opt, &img, &stats, &err), "CPU SDF transport renders");
    ok(stats.width == 48 && stats.height == 36, "image extent");
    const double corner = pixel_sum(img, 48, 36, 0, 0);
    // The Mandelbulb is a fractal: the exact image center can fall through a
    // sub-pixel hole, so gate the lit area and peak radiance instead of one
    // sample. A missing SDF binding leaves the whole frame black.
    double maxpix = 0.0;
    int nonzero = 0;
    for (int y = 0; y < 36; ++y)
      for (int x = 0; x < 48; ++x) {
        const double v = pixel_sum(img, 48, 36, x, y);
        if (v > maxpix) maxpix = v;
        if (v > 1e-6) ++nonzero;
      }
    ok(maxpix > 0.1, "camera sees the lit Mandelbulb");
    ok(nonzero > 100, "the Mandelbulb covers a plausible image area");
    ok(corner < 1e-6, "black environment stays black");
    for (float v : img) ok(std::isfinite(v), "image values are finite");

    std::vector<float> animated_img;
    RenderStats animated_stats;
    ok(render_core(make_scene(4.0), opt, &animated_img, &animated_stats, &err),
       "animated SDF transport renders");
    double delta = 0.0;
    for (size_t i = 0; i < img.size() && i < animated_img.size(); ++i)
      delta += std::fabs(double(img[i]) - double(animated_img[i]));
    ok(delta > 1e-3, "changing power changes the image");
  }

  std::printf("mandelbulb_smoke: PASS (%d checks)\n", checks);
  return 0;
}
