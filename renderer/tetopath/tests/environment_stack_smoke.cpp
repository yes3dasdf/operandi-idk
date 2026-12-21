// tetopath — stacked-environment gate (docs/design/62).
//
// One enabled layer claiming all four aspects must stay byte-identical to the
// historical single SkyLight. Two layers must split camera from lighting, and
// the scatter-site ray class must route reflection/refraction misses to their
// own layers. The CPU oracle is the reference; gpu_parity carries the Metal
// mirror for the same plan shape.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/environment.h"
#include "tetopath/light_table.h"
#include "tetopath/lighting.h"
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

Channel cbool(bool v) { Channel c; c.type = Channel::kBool; c.b = v; return c; }
Channel cfloat(double v) { Channel c; c.type = Channel::kFloat; c.f = v; return c; }
Channel cstring(std::string v) { Channel c; c.type = Channel::kString; c.s = std::move(v); return c; }
Channel cint(long long v) { Channel c; c.type = Channel::kInt; c.i = v; return c; }
Channel ccolor(Vec3 v) { Channel c; c.type = Channel::kColor; c.v = v; return c; }

constexpr unsigned kCamera = 1u << 0;
constexpr unsigned kIndirect = 1u << 1;
constexpr unsigned kReflection = 1u << 2;
constexpr unsigned kRefraction = 1u << 3;
constexpr unsigned kAll = 0xFu;

void set_sky(Item* sky, Vec3 color, unsigned aspects, bool enabled = true) {
  sky->channel("skyColor") = ccolor(color);
  sky->channel("groundColor") = ccolor(color);
  sky->channel("intensity") = cfloat(1.0);
  sky->channel("aspects") = cint(static_cast<long long>(aspects));
  sky->channel("enabled") = cbool(enabled);
}

Item& add_sky(Scene* scene, std::uint64_t id, const char* name, Vec3 color,
              unsigned aspects, bool enabled = true) {
  Item& sky = scene->add(id, "SkyLight", name);
  set_sky(&sky, color, aspects, enabled);
  scene->rebuild_index();
  return sky;
}

// The demo geometry with the direct sun off; every radiance difference below
// is caused by the environment stack.
void darken(Scene* scene) {
  Item* sun = find_sun_light(scene);
  ok(sun != nullptr, "demo has a sun");
  set_light_enabled(scene, sun->id, false);
  Item* kernel = scene->find_first("KernelSettings");
  ok(kernel != nullptr, "demo has kernel settings");
  kernel->channel("adaptive") = cbool(false);
}

bool render_image(const Scene& scene, std::vector<float>* image,
                  std::string* err) {
  RenderOptions opt;
  opt.spp = 16;
  opt.resolution_over = "48x36";
  RenderStats stats;
  return render_core(scene, opt, image, &stats, err);
}

bool render_caustic_image(const Scene& scene, std::vector<float>* image,
                          RenderStats* stats, std::string* err) {
  RenderOptions opt;
  opt.spp = 4;
  opt.resolution_over = "48x36";
  opt.caustics = 1;
  opt.caustic_photons = 4096;
  return render_core(scene, opt, image, stats, err);
}

EnginePlan plan_of(const Scene& scene) {
  EnginePlan plan;
  std::string err;
  build_engine_plan(scene, "", &plan, &err);
  ok(plan.error.empty(), "plan builds without an error");
  ok(err.empty(), "plan error string is empty");
  return plan;
}

Vec3 pixel(const std::vector<float>& image, int x, int y, int w) {
  const size_t i = (size_t(y) * size_t(w) + size_t(x)) * 3;
  return Vec3{image[i], image[i + 1], image[i + 2]};
}

double mean_abs(const std::vector<float>& a, const std::vector<float>& b) {
  if (a.size() != b.size() || a.empty()) return 1e9;
  double sum = 0.0;
  for (size_t i = 0; i < a.size(); ++i)
    sum += std::fabs(double(a[i]) - double(b[i]));
  return sum / double(a.size());
}

double mean_red(const std::vector<float>& image) {
  double sum = 0.0;
  size_t n = 0;
  for (size_t i = 0; i + 2 < image.size(); i += 3) {
    sum += image[i];
    ++n;
  }
  return n ? sum / double(n) : 0.0;
}

double mean_blue(const std::vector<float>& image) {
  double sum = 0.0;
  size_t n = 0;
  for (size_t i = 2; i < image.size(); i += 3) {
    sum += image[i];
    ++n;
  }
  return n ? sum / double(n) : 0.0;
}

bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

}  // namespace

int main() {
  std::string err;
  const int W = 48, H = 36;

  // ── 1. Default identity ────────────────────────────────────────────────
  std::vector<float> baseline;
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    ok(render_image(scene, &baseline, &err), "baseline render");
    ok(err.empty(), "baseline error empty");
  }
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* sky = find_sky_light(&scene);
    ok(sky != nullptr, "demo has an environment");
    sky->channel("aspects") = cint(static_cast<long long>(kAll));
    sky->channel("enabled") = cbool(true);
    std::vector<float> image;
    ok(render_image(scene, &image, &err), "explicit all-aspect render");
    ok(image.size() == baseline.size(), "identity image extent");
    ok(std::memcmp(image.data(), baseline.data(),
                   baseline.size() * sizeof(float)) == 0,
       "one layer/all aspects is bit-identical to the historical sky");
  }

  // ── 2. Plan flattening ──────────────────────────────────────────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{1.0, 0.0, 0.0}, kCamera);
    add_sky(&scene, 20, "light", Vec3{0.0, 0.0, 1.0},
            kIndirect | kReflection | kRefraction);
    const EnginePlan plan = plan_of(scene);
    ok(plan.environments.aspect[0].selected, "camera slot selected");
    ok(plan.environments.aspect[1].selected, "indirect slot selected");
    ok(plan.environments.aspect[2].selected, "reflection slot selected");
    ok(plan.environments.aspect[3].selected, "refraction slot selected");
    ok(near(plan.environments.aspect[0].sky.x, 1.0, 1e-9),
       "camera slot takes the top layer");
    ok(near(plan.environments.aspect[1].sky.z, 1.0, 1e-9),
       "indirect slot falls through to the lower layer");
    ok(plan.environments.selected_mask == kAll,
       "selected mask covers all aspects");
    ok(plan.environments.emit_mask == kAll, "emit mask covers all aspects");
  }

  // ── 3. Camera/indirect image split ──────────────────────────────────────
  std::vector<float> split;
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{1.0, 0.0, 0.0}, kCamera);
    add_sky(&scene, 20, "light", Vec3{0.0, 0.0, 1.0},
            kIndirect | kReflection | kRefraction);
    ok(render_image(scene, &split, &err), "split render");
    ok(err.empty(), "split error empty");
    const Vec3 corner = pixel(split, 1, 1, W);
    ok(corner.x > 0.2 && corner.z < 0.05,
       "camera aspect owns the background");
    const Vec3 floor = pixel(split, W / 2, H - 4, W);
    ok(floor.z > floor.x, "indirect transport uses the lighting layer");
  }

  // ── 4. Order is structure ───────────────────────────────────────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{1.0, 0.0, 0.0}, kAll);
    add_sky(&scene, 20, "lower", Vec3{0.0, 0.0, 1.0}, kAll);
    const EnginePlan plan = plan_of(scene);
    ok(near(plan.environments.aspect[0].sky.x, 1.0, 1e-9) &&
           near(plan.environments.aspect[1].sky.x, 1.0, 1e-9),
       "top layer wins every aspect it claims");

    std::vector<float> image;
    ok(render_image(scene, &image, &err), "order A render");
    ok(mean_abs(image, split) > 1e-3, "order reversal changes the image");
  }
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{0.0, 0.0, 1.0}, kAll);
    add_sky(&scene, 20, "lower", Vec3{1.0, 0.0, 0.0}, kAll);
    std::vector<float> image;
    ok(render_image(scene, &image, &err), "order B render");
    ok(mean_blue(image) > mean_red(image), "reversed order shows the blue top");
  }

  // ── 5. Disabled vs enabled-black masking ────────────────────────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{1.0, 0.0, 0.0}, kAll, false);
    add_sky(&scene, 20, "lower", Vec3{0.0, 0.0, 1.0}, kAll);
    const EnginePlan plan = plan_of(scene);
    ok(near(plan.environments.aspect[0].sky.z, 1.0, 1e-9),
       "disabled layer masks nothing");
    std::vector<float> image;
    ok(render_image(scene, &image, &err), "disabled-layer render");
    ok(mean_blue(image) > mean_red(image), "disabled layer falls through");
  }
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{0.0, 0.0, 0.0}, kAll);
    add_sky(&scene, 20, "lower", Vec3{0.0, 0.0, 1.0}, kAll);
    const EnginePlan plan = plan_of(scene);
    ok(plan.environments.aspect[0].selected, "black layer still claims camera");
    ok(!plan.environments.aspect[0].emits, "black layer does not emit");
    ok(plan.environments.aspect[1].selected &&
           !plan.environments.aspect[1].emits,
       "black layer claims indirect without emitting");
    std::vector<float> image;
    ok(render_image(scene, &image, &err), "black-mask render");
    ok(mean_red(image) < 1e-6 && mean_blue(image) < 1e-6,
       "an enabled black layer masks the layer below");
  }

  // ── 6. Unclaimed aspect is black, not a bottom fall-through ─────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{1.0, 0.0, 0.0}, kCamera);
    const EnginePlan plan = plan_of(scene);
    ok(!plan.environments.aspect[1].selected,
       "unclaimed indirect aspect stays unselected");
    std::vector<float> image;
    ok(render_image(scene, &image, &err), "unclaimed-aspect render");
    const Vec3 floor = pixel(image, W / 2, H - 4, W);
    ok(floor.len() < 1e-6, "unclaimed indirect aspect is black");
    const Vec3 corner = pixel(image, 1, 1, W);
    ok(corner.x > 0.2, "claimed camera aspect still shows its layer");
  }

  // ── 7. Camera background override ──────────────────────────────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{1.0, 0.0, 0.0}, kCamera);
    top->channel("backgroundVisible") = cbool(false);
    top->channel("backgroundColor") = ccolor(Vec3{0.0, 1.0, 0.0});
    top->channel("backgroundIntensity") = cfloat(0.5);
    std::vector<float> image;
    ok(render_image(scene, &image, &err), "background override render");
    const Vec3 corner = pixel(image, 1, 1, W);
    ok(corner.y > 0.2 && corner.x < 0.05 && corner.z < 0.05,
       "backgroundVisible=false uses the camera background color");
    ok(near(corner.y, 0.5, 0.05), "backgroundIntensity scales the override");
  }

  // ── 8. Reflection ray class (metal sphere) ─────────────────────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* sphere = scene.find_first("Sphere");
    ok(sphere != nullptr, "demo has a sphere");
    sphere->channel("metal") = cbool(true);
    sphere->channel("roughness") = cfloat(0.05);
    sphere->channel("color") = ccolor(Vec3{0.9, 0.9, 0.9});
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{0.0, 0.0, 0.0}, kCamera | kIndirect | kRefraction);
    add_sky(&scene, 20, "reflection", Vec3{1.0, 0.0, 0.0}, kReflection);
    const EnginePlan plan = plan_of(scene);
    ok(plan.environments.aspect[2].selected &&
           near(plan.environments.aspect[2].sky.x, 1.0, 1e-9),
       "reflection slot takes the reflection layer");
    std::vector<float> image;
    ok(render_image(scene, &image, &err), "metal reflection render");
    const Vec3 center = pixel(image, W / 2, H / 2, W);
    ok(center.x > 0.01 && center.x > center.z,
       "a metal sphere reads the reflection layer");
  }

  // ── 9. Refraction ray class (glass sphere) ─────────────────────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* sphere = scene.find_first("Sphere");
    ok(sphere != nullptr, "demo has a sphere");
    const std::uint64_t sphere_id = sphere->id;
    sphere->channel("roughness") = cfloat(0.0);
    // A transmissive chain needs one depth tier per segment (enter, exit,
    // miss): the demo's default maxDepth 2 ends the path inside the sphere
    // before the exit scatter can select the refraction aspect.
    Item* kernel = scene.find_first("KernelSettings");
    ok(kernel != nullptr, "demo has kernel settings");
    kernel->channel("maxDepth") = cint(4);
    Item& glass = scene.add(30, "Material", "glass");
    glass.channel("model") = cstring("Specular");
    glass.channel("albedo") = ccolor(Vec3{1.0, 1.0, 1.0});
    glass.channel("roughness") = cfloat(0.0);
    glass.channel("transmission") = cfloat(1.0);
    glass.channel("ior") = cfloat(1.5);
    Link to_glass;
    to_glass.from = {30, "output"};
    to_glass.to = {sphere_id, "material"};
    scene.links.push_back(to_glass);
    scene.rebuild_index();

    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{0.0, 0.0, 0.0},
            kCamera | kIndirect | kReflection);
    add_sky(&scene, 20, "refraction", Vec3{0.0, 0.0, 1.0}, kRefraction);
    const EnginePlan plan = plan_of(scene);
    ok(plan.environments.aspect[3].selected &&
           near(plan.environments.aspect[3].sky.z, 1.0, 1e-9),
       "refraction slot takes the refraction layer");
    std::vector<float> image;
    ok(render_image(scene, &image, &err), "glass refraction render");
    const Vec3 center = pixel(image, W / 2, H / 2, W);
    if (!(center.z > 0.005 && center.z > center.x)) {
      std::fprintf(stderr,
                   "  center = (%.6f, %.6f, %.6f), want z > 0.005 and "
                   "z > x\n",
                   center.x, center.y, center.z);
    }
    ok(center.z > 0.005 && center.z > center.x,
       "a glass sphere reads the refraction layer through its Snell path");
  }

  // ── 10. Caustic-map environment ownership ──────────────────────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    // Camera and reflection radiance, black indirect: the map must emit no
    // environment photons even though another aspect is bright.
    set_sky(top, Vec3{1.0, 0.0, 0.0}, kCamera | kReflection);
    const EnginePlan plan = plan_of(scene);
    ok(!plan.environments.aspect[1].selected,
       "indirect aspect unselected for the caustic case");
    ok(plan_environment_has_radiance(plan.environment),
       "legacy mirror still sees the top layer");
    std::vector<float> image;
    RenderStats stats;
    ok(render_caustic_image(scene, &image, &stats, &err),
       "black-indirect caustic render");
    ok(stats.caustic_environment_photons == 0,
       "camera/reflection radiance puts no photons in the caustic map");
  }
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* top = find_sky_light(&scene);
    set_sky(top, Vec3{0.0, 0.0, 1.0}, kIndirect);
    const EnginePlan plan = plan_of(scene);
    ok(plan.environments.aspect[1].selected &&
           plan.environments.aspect[1].emits,
       "emitting indirect layer owns the caustic map");
    std::vector<float> image;
    RenderStats stats;
    ok(render_caustic_image(scene, &image, &stats, &err),
       "emitting-indirect caustic render");
    ok(stats.caustic_environment_photons > 0,
       "the indirect layer is the one the photon map samples");
  }

  // ── 11. Environment importance sampling CDF (docs/design/66 §6.2) ──────
  {
    constexpr double kPi = 3.14159265358979323846;

    // Constant-radiance furnace: the discrete density must integrate to one
    // over the sphere. A missing sine weight or a wrong Jacobian shows up here
    // as a pole bias, long before any rendered image is compared.
    EnvironmentCdf cdf;
    PlanEnvironment env;
    env.present = true;
    env.selected = true;
    env.emits = true;
    env.advanced = true;
    env.procedural = true;
    env.sky = Vec3{0.4, 0.4, 0.4};
    env.ground = Vec3{0.4, 0.4, 0.4};
    env.intensity = 1.0;
    ok(build_environment_cdf(env, {}, &cdf), "constant environment CDF builds");
    ok(cdf.valid(), "constant environment CDF is valid");
    {
      Rng rng(0x9e3779b97f4a7c15ull);
      const int n = 20000;
      double integral = 0.0;
      for (int i = 0; i < n; ++i) {
        const double z = rng.unit() * 2.0 - 1.0;
        const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
        const double phi = rng.unit() * 2.0 * kPi;
        const Vec3 d{r * std::cos(phi), z, r * std::sin(phi)};
        // Uniform-sphere integration of the CDF density: ∫p dω = 1.
        integral += cdf.pdf(d) * (4.0 * kPi / double(n));
      }
      if (std::fabs(integral - 1.0) > 0.03) {
        std::fprintf(stderr, "  constant CDF integral = %.4f\n", integral);
      }
      ok(std::fabs(integral - 1.0) <= 0.03,
         "constant environment CDF is a normalized density");

      // The importance estimator of ∫L dω must recover 4*pi*L.
      double mean = 0.0, m2 = 0.0;
      for (int i = 0; i < n; ++i) {
        double p = 0.0;
        const Vec3 d = cdf.sample(rng.unit(), rng.unit(), &p);
        const Vec3 rad = environment_radiance(env, d, {});
        const double v = light_luminance(rad) / p;
        const double delta = v - mean;
        mean += delta / double(i + 1);
        m2 += delta * (v - mean);
      }
      const double expect = 4.0 * kPi * 0.4;
      ok(std::fabs(mean - expect) < 0.03 * expect,
         "constant environment importance estimate is unbiased");
      ok(m2 / double(n - 1) < 1e-8,
         "constant environment importance estimate has zero variance");
    }

    // A small bright HDRI spot: importance sampling must concentrate there,
    // and its estimator variance must beat uniform-sphere sampling at equal
    // sample count.
    {
      PlanImage img;
      img.width = 64;
      img.height = 32;
      img.rgba.assign(size_t(img.width) * size_t(img.height) * 4, 0.0f);
      const double spot_u = 0.5;
      const double spot_v = 0.25;  // upper hemisphere
      for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
          const double u = (double(x) + 0.5) / double(img.width);
          const double v = (double(y) + 0.5) / double(img.height);
          const double du = std::min(std::fabs(u - spot_u),
                                     1.0 - std::fabs(u - spot_u));
          const double dv = std::fabs(v - spot_v);
          if (du * du + dv * dv < 0.0025) {
            const size_t i = (size_t(y) * img.width + size_t(x)) * 4;
            img.rgba[i + 0] = 100.0f;
            img.rgba[i + 1] = 100.0f;
            img.rgba[i + 2] = 100.0f;
            img.rgba[i + 3] = 1.0f;
          }
        }
      }
      PlanEnvironment hdri;
      hdri.present = true;
      hdri.selected = true;
      hdri.emits = true;
      hdri.advanced = true;
      hdri.hdri = true;
      hdri.image = 0;
      hdri.intensity = 1.0;
      EnvironmentCdf hdri_cdf;
      ok(build_environment_cdf(hdri, {img}, &hdri_cdf),
         "HDRI spot CDF builds");
      ok(hdri_cdf.valid(), "HDRI spot CDF is valid");

      const double theta = spot_v * kPi;
      const double phi = spot_u * 2.0 * kPi - kPi;
      const Vec3 spot_dir{std::sin(theta) * std::cos(phi), std::cos(theta),
                          std::sin(theta) * std::sin(phi)};
      Rng rng(0x123456789abcdefull);
      const int n = 20000;
      int in_spot = 0;
      double is_mean = 0.0, is_m2 = 0.0;
      double uni_mean = 0.0, uni_m2 = 0.0;
      for (int i = 0; i < n; ++i) {
        double p = 0.0;
        const Vec3 d = hdri_cdf.sample(rng.unit(), rng.unit(), &p);
        // The source spot spans roughly 0.22 rad, so use a cap that brackets
        // it rather than only its center.
        if (d.dot(spot_dir) > std::cos(0.30)) ++in_spot;
        const double is_v =
            light_luminance(environment_radiance(hdri, d, {img})) / p;
        double delta = is_v - is_mean;
        is_mean += delta / double(i + 1);
        is_m2 += delta * (is_v - is_mean);

        // Uniform-sphere estimator: value = 4*pi*L (p = 1/(4*pi)).
        const double z = rng.unit() * 2.0 - 1.0;
        const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
        const double ph = rng.unit() * 2.0 * kPi;
        const Vec3 ud{r * std::cos(ph), z, r * std::sin(ph)};
        const double uni_v =
            4.0 * kPi * light_luminance(environment_radiance(hdri, ud, {img}));
        delta = uni_v - uni_mean;
        uni_mean += delta / double(i + 1);
        uni_m2 += delta * (uni_v - uni_mean);
      }
      if (!(in_spot > n / 2)) {
        std::fprintf(stderr, "  HDRI spot hits: %d / %d\n", in_spot, n);
      }
      ok(in_spot > n / 2,
         "HDRI luminance CDF concentrates samples on the bright spot");
      ok(std::fabs(is_mean - uni_mean) < 0.15 * std::max(uni_mean, 1e-9),
         "HDRI importance and uniform means agree");
      const double is_var = is_m2 / double(n - 1);
      const double uni_var = uni_m2 / double(n - 1);
      if (!(is_var < uni_var)) {
        std::fprintf(stderr, "  HDRI variance: importance %.6g uniform %.6g\n",
                     is_var, uni_var);
      }
      ok(is_var < uni_var,
         "HDRI luminance CDF lowers estimator variance at equal samples");
    }
  }

  // ── 12. 4 Color Gradient (ENV §4) ──────────────────────────────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    ok(!inspect_lighting(scene, true).environment_advanced,
       "legacy two-lobe sky is not marked advanced");
    Item* sky = find_sky_light(&scene);
    ok(sky != nullptr, "4-color scene has an environment");
    const Vec3 zenith{0.95, 0.90, 1.00};
    const Vec3 sky_colour{0.25, 0.50, 0.90};
    const Vec3 ground_colour{0.80, 0.35, 0.10};
    const Vec3 nadir{0.02, 0.03, 0.04};
    const double sky_exp = 2.5, ground_exp = 1.5, intensity = 2.0;
    sky->channel("skyColor") = ccolor(sky_colour);
    sky->channel("groundColor") = ccolor(ground_colour);
    sky->channel("zenithColor") = ccolor(zenith);
    sky->channel("nadirColor") = ccolor(nadir);
    sky->channel("skyExponent") = cfloat(sky_exp);
    sky->channel("groundExponent") = cfloat(ground_exp);
    sky->channel("intensity") = cfloat(intensity);
    sky->channel("aspects") = cint(static_cast<long long>(kAll));
    sky->channel("enabled") = cbool(true);
    ok(inspect_lighting(scene, true).environment_advanced,
       "4-color sky is marked advanced");

    const EnginePlan plan = plan_of(scene);
    const PlanEnvironment& env = plan.environments.aspect[0];
    ok(env.selected && env.emits && env.advanced && env.four_color,
       "4-color sky reaches the flattened plan");
    ok(near(env.zenith.x, zenith.x, 1e-9) &&
           near(env.nadir.z, nadir.z, 1e-9) &&
           near(env.sky_exponent, sky_exp, 1e-9) &&
           near(env.ground_exponent, ground_exp, 1e-9),
       "4-color channels reach the plan");

    auto expect = [&](double s) {
      if (s >= 0.0) {
        const double t = std::pow(1.0 - s, sky_exp);
        return (zenith * (1.0 - t) + sky_colour * t) * intensity;
      }
      const double t = std::pow(1.0 + s, ground_exp);
      return (nadir * (1.0 - t) + ground_colour * t) * intensity;
    };
    for (double s : {-1.0, -0.75, -0.25, 0.0, 0.25, 0.75, 1.0}) {
      const double r = std::sqrt(std::max(0.0, 1.0 - s * s));
      const Vec3 d{r, s, 0.0};
      const Vec3 got = environment_radiance(env, d, {});
      const Vec3 want = expect(s);
      ok(near(got.x, want.x, 1e-9) && near(got.y, want.y, 1e-9) &&
             near(got.z, want.z, 1e-9),
         "4-color radiance follows the two hemisphere exponents");
    }
    // The horizon is hard when sky and ground differ.
    const Vec3 above = environment_radiance(env, Vec3{1.0, 1e-9, 0.0}, {});
    const Vec3 below = environment_radiance(env, Vec3{1.0, -1e-9, 0.0}, {});
    ok(near(above.y, sky_colour.y * intensity, 1e-6) &&
           near(below.y, ground_colour.y * intensity, 1e-6),
       "4-color horizon keeps a hard split between sky and ground");

    EnvironmentCdf cdf;
    ok(build_environment_cdf(env, {}, &cdf),
       "4-color environment CDF builds");
    ok(cdf.valid(), "4-color environment CDF is valid");
  }

  // ── 13. Overcast encoded as the 4 Color Gradient ───────────────────────
  {
    Scene scene = make_demo_scene();
    darken(&scene);
    Item* sky = find_sky_light(&scene);
    ok(sky != nullptr, "overcast scene has an environment");
    const Vec3 zenith{0.9, 0.6, 0.3};
    const Vec3 nadir{0.05, 0.1, 0.15};
    // What packet.rs sends for Overcast: exponent 1, horizon sky zenith/3
    // and the nadir as both the ground corner and the lower pole.
    sky->channel("zenithColor") = ccolor(zenith);
    sky->channel("skyColor") = ccolor(zenith * (1.0 / 3.0));
    sky->channel("groundColor") = ccolor(nadir);
    sky->channel("nadirColor") = ccolor(nadir);
    sky->channel("skyExponent") = cfloat(1.0);
    sky->channel("groundExponent") = cfloat(1.0);
    sky->channel("intensity") = cfloat(1.0);
    sky->channel("aspects") = cint(static_cast<long long>(kAll));
    sky->channel("enabled") = cbool(true);
    const EnginePlan plan = plan_of(scene);
    const PlanEnvironment& env = plan.environments.aspect[0];
    ok(env.selected && env.emits && env.advanced && env.four_color,
       "overcast gradient reaches the flattened plan");
    for (double s : {-1.0, -0.5, -1e-9, 0.0, 0.25, 0.5, 0.75, 1.0}) {
      const double r = std::sqrt(std::max(0.0, 1.0 - s * s));
      const Vec3 got = environment_radiance(env, Vec3{r, s, 0.0}, {});
      const Vec3 want = s >= 0.0 ? zenith * ((1.0 + 2.0 * s) / 3.0) : nadir;
      ok(near(got.x, want.x, 1e-9) && near(got.y, want.y, 1e-9) &&
             near(got.z, want.z, 1e-9),
         "overcast gradient matches (1 + 2s)/3 above and nadir below");
    }
  }

  std::printf("environment_stack_smoke: PASS (%d checks)\n", checks);
  return 0;
}
