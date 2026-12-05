// tetopath — neural radiance cache smoke gate (docs/design/43 §5).
//
// The cache is an accelerator, never a quality gate: these checks cover the
// buffer/MLP contract and the knob hand-off, not image quality. The render
// check uses the CPU oracle, which is the backend that implements the cache in
// this slice; the Metal backend must reject an enabled cache loudly.
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/nrc.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"

using namespace tetopath;

namespace {

int g_checks = 0;
void ok(bool condition, const char* what) {
  ++g_checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", g_checks, what);
    std::exit(1);
  }
}

Channel cbool(bool v) { Channel c; c.type = Channel::kBool; c.b = v; return c; }
Channel cint(long long v) { Channel c; c.type = Channel::kInt; c.i = v; return c; }
Channel cstring(std::string v) { Channel c; c.type = Channel::kString; c.s = std::move(v); return c; }

NrcFeatures probe_at(double x, double y, double z) {
  NrcFeatures f;
  f.position = Vec3{x, y, z};
  f.normal = Vec3{0, 1, 0};
  f.direction = Vec3{0, 1, 0};
  f.roughness = 0.5;
  return f;
}

}  // namespace

int main() {
  // 1 — a default cache is inert and returns zero, not uninitialised memory.
  {
    NrcCache off;
    ok(!off.ready(), "a default cache is inert");
    const Vec3 value = off.eval(probe_at(0.0, 0.0, 0.0));
    ok(value.x == 0.0 && value.y == 0.0 && value.z == 0.0,
       "an inert cache returns zero radiance");
  }

  // 2 — the MLP is deterministic for a given seed and returns finite,
  // non-negative radiance before any training.
  {
    NrcCache a(Vec3{0, 1, 0}, 4.0, 64, 1234);
    NrcCache b(Vec3{0, 1, 0}, 4.0, 64, 1234);
    const Vec3 va = a.eval(probe_at(0.5, 1.2, -0.3));
    const Vec3 vb = b.eval(probe_at(0.5, 1.2, -0.3));
    ok(a.ready() && b.ready(), "a constructed cache is ready");
    ok(va.x == vb.x && va.y == vb.y && va.z == vb.z,
       "the same seed produces the same initial cache");
    ok(std::isfinite(va.x) && std::isfinite(va.y) && std::isfinite(va.z),
       "initial cache output is finite");
    ok(va.x >= 0.0 && va.y >= 0.0 && va.z >= 0.0,
       "initial cache output is non-negative");
  }

  // 3 — one optimizer step runs when a batch fills, and repeated observations
  // move the estimate toward the target. This is the training contract, not a
  // quality claim.
  {
    NrcCache cache(Vec3{0, 1, 0}, 4.0, 64, 99);
    const NrcFeatures f = probe_at(0.25, 1.5, 0.0);
    const Vec3 target{1.0, 0.5, 0.25};
    bool stepped = false;
    for (int i = 0; i < 32; ++i) {
      stepped = cache.observe(f, target) || stepped;
    }
    ok(cache.samples_seen() == 32, "32 observations are counted");
    ok(stepped, "a full batch runs one optimizer step");
    ok(cache.training_steps() == 1, "the batch reports one training step");

    for (int batch = 0; batch < 200; ++batch) {
      for (int i = 0; i < 32; ++i) cache.observe(f, target);
    }
    const Vec3 estimate = cache.eval(f);
    ok(cache.training_steps() > 1, "further batches keep training");
    ok(std::fabs(estimate.x - target.x) < 0.2,
       "the cache learns the red target");
    ok(std::fabs(estimate.y - target.y) < 0.2,
       "the cache learns the green target");
    ok(std::fabs(estimate.z - target.z) < 0.2,
       "the cache learns the blue target");
  }

  // 4 — non-finite targets are rejected before they poison the weights.
  {
    NrcCache cache(Vec3{0, 1, 0}, 4.0, 32, 7);
    const NrcFeatures f = probe_at(0.0, 1.0, 0.0);
    const double nan = std::nan("");
    ok(!cache.observe(f, Vec3{nan, 1.0, 1.0}), "NaN targets are ignored");
    ok(cache.samples_seen() == 0, "ignored targets are not counted");
    ok(std::isfinite(cache.eval(f).x), "ignored targets leave the cache finite");
  }

  // 5 — the scene knob hand-off. Off is the default and must not touch pixels;
  // enabled + warm-up trains, then queries on the next sample.
  {
    Scene scene = make_demo_scene();
    Item* kernel = scene.find_first("KernelSettings");
    ok(kernel != nullptr, "the demo scene has KernelSettings");
    kernel->channel("resolution") = cstring("32x24");
    kernel->channel("spp") = cint(2);

    RenderOptions opt;
    opt.spp = 2;
    std::vector<float> rgb_off;
    RenderStats stats_off;
    std::string err_off;
    ok(render_core(scene, opt, &rgb_off, &stats_off, &err_off), err_off.c_str());
    ok(stats_off.nrc == "off", "the default stats name the cache off");

    kernel->channel("nrc.enabled") = cbool(true);
    kernel->channel("nrc.warmup_spp") = cint(1);
    std::vector<float> rgb;
    RenderStats stats;
    std::string err;
    ok(render_core(scene, opt, &rgb, &stats, &err), err.c_str());
    ok(stats.nrc == "warmup", "the stats name the warm-up cache mode");
    ok(stats.nrc_training_samples > 0, "warm-up produced training samples");
    ok(stats.nrc_queries > 0, "the post-warm-up sample queried the cache");
    ok(!rgb.empty(), "the cache render produced pixels");
    for (float v : rgb) {
      if (!std::isfinite(v)) {
        ok(false, "cache render produced a non-finite pixel");
        break;
      }
    }
    bool differs = rgb.size() != rgb_off.size();
    for (std::size_t i = 0; !differs && i < rgb.size(); ++i) {
      differs = std::fabs(double(rgb[i]) - double(rgb_off[i])) > 1e-9;
    }
    ok(differs, "enabling the cache changes the rendered image");
  }

  // 6 — online training requires the cache to be enabled; the plan must fail
  // loudly instead of silently ignoring the flag.
  {
    Scene scene = make_demo_scene();
    Item* kernel = scene.find_first("KernelSettings");
    kernel->channel("resolution") = cstring("16x12");
    kernel->channel("nrc.online_training") = cbool(true);

    RenderOptions opt;
    opt.spp = 1;
    std::vector<float> rgb;
    RenderStats stats;
    std::string err;
    ok(!render_core(scene, opt, &rgb, &stats, &err),
       "online training without an enabled cache is rejected");
    ok(err.find("requires nrc.enabled") != std::string::npos,
       "the rejection names the missing enable knob");
  }

  // 7 — global warm-up. A 1x1 diffuse probe traces one warm-up sample, flushes
  // the partial batch into an optimizer step, then the second sample queries
  // the cache. The old per-pixel warm-up left the first pixels untrained and
  // would report zero queries here.
  {
    Scene scene = make_demo_scene();
    Item* kernel = scene.find_first("KernelSettings");
    kernel->channel("resolution") = cstring("4x4");
    kernel->channel("nrc.enabled") = cbool(true);
    kernel->channel("nrc.warmup_spp") = cint(1);

    RenderOptions opt;
    opt.spp = 2;
    std::vector<float> rgb;
    RenderStats stats;
    std::string err;
    ok(render_core(scene, opt, &rgb, &stats, &err), err.c_str());
    ok(stats.nrc_training_samples > 0, "the warm-up traced diffuse probes");
    ok(stats.nrc_training_steps == 1,
       "a partial warm-up batch is flushed into a step");
    ok(stats.nrc_queries > 0,
       "a post-warm-up probe queries the trained cache");
  }

  std::printf("nrc_smoke: %d checks passed\n", g_checks);
  return 0;
}
