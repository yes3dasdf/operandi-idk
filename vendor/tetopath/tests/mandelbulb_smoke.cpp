// tetopath — M0 procedural SDF gate (docs/design/29 §6, docs/design/29-osl-gpu-compiler.md
// O0a). Checks the plan contract, the shared CPU distance/march/normal/shadow
// math, deterministic animation uniforms, and a low-resolution transport image.
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

bool build(const Scene& s, EnginePlan* p, std::string* err) {
  build_engine_plan(s, "", p, err);
  return p->error.empty() && err->empty();
}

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

  {
    Scene bad = make_scene();
    bad.find_first("OslSdf")->channel("program") = integer(11);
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
  }

  // ── quaternion Mandelbrot program ──────────────────────────────────────
  {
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
