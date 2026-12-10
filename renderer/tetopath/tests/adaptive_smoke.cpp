// tetopath — adaptive-sampling smoke gate (Phase 4c).
//
// CPU/plan/CLI side of docs/design/08-adaptive-sampling.md. The CPU/GPU
// sample-count parity gate lives in tests/gpu_parity.cpp.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/demo.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"

using namespace tetopath;

namespace {

int g_checks = 0;
void check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::printf("FAIL %d: %s\n", g_checks, what);
    std::exit(1);
  }
}

Channel cbool(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}

Channel cint(long long v) {
  Channel c;
  c.type = Channel::kInt;
  c.i = v;
  return c;
}

Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

void set_knob(Scene* s, const char* name, const Channel& value) {
  Item* ks = s->find_first("KernelSettings");
  ks->channel(name) = value;
}

void erase_knob(Scene* s, const char* name) {
  Item* ks = s->find_first("KernelSettings");
  ks->channels.erase(
      std::remove_if(ks->channels.begin(), ks->channels.end(),
                     [&](const std::pair<std::string, Channel>& e) {
                       return e.first == name;
                     }),
      ks->channels.end());
}

bool plan_ok(const Scene& s, EnginePlan* plan) {
  std::string err;
  build_engine_plan(s, "", plan, &err);
  return plan->error.empty();
}

RenderOptions opts(int spp, int w, int h) {
  RenderOptions o;
  o.spp = spp;
  o.resolution_over = std::to_string(w) + "x" + std::to_string(h);
  return o;
}

struct CountSummary {
  long long total = 0;
  int lo = 0;
  int hi = 0;
  int below = 0;
  bool range_ok = true;
};

CountSummary summarize(const RenderStats& st, int spp, int min_samples) {
  CountSummary r;
  r.lo = spp;
  r.hi = 0;
  for (int n : st.sample_counts) {
    r.total += n;
    r.lo = std::min(r.lo, n);
    r.hi = std::max(r.hi, n);
    if (n < spp) ++r.below;
    if (n < min_samples || n > spp) r.range_ok = false;
  }
  return r;
}

}  // namespace

int main() {
  const int W = 64, H = 48;

  // 1 — plan defaults and validation.
  {
    Scene s = make_demo_scene();
    EnginePlan plan;
    check(plan_ok(s, &plan), "demo plan builds");
    check(plan.adaptive, "demo opts into the adaptive gate");
    check(std::fabs(plan.adaptive_strength - 0.33) < 1e-12,
          "adaptiveStrength default");
    check(plan.adaptive_min_samples == 16, "adaptiveMinSamples default");

    erase_knob(&s, "adaptive");
    erase_knob(&s, "adaptiveStrength");
    erase_knob(&s, "adaptiveMinSamples");
    check(plan_ok(s, &plan), "plan without adaptive channels builds");
    check(!plan.adaptive, "adaptive defaults off");
    check(std::fabs(plan.adaptive_strength - 0.33) < 1e-12,
          "adaptiveStrength fallback");
    check(plan.adaptive_min_samples == 16, "adaptiveMinSamples fallback");

    Scene bad = make_demo_scene();
    set_knob(&bad, "adaptiveStrength", cflt(0.0));
    check(!plan_ok(bad, &plan), "zero adaptive strength is rejected");
    set_knob(&bad, "adaptiveStrength", cflt(1.5));
    check(!plan_ok(bad, &plan), "strength above one is rejected");
    set_knob(&bad, "adaptiveStrength", cflt(1.0));
    check(plan_ok(bad, &plan), "strength one is accepted");

    set_knob(&bad, "adaptiveMinSamples", cint(0));
    check(!plan_ok(bad, &plan), "zero minimum is rejected");
    set_knob(&bad, "adaptiveMinSamples", cint(1));
    check(!plan_ok(bad, &plan), "one sample is rejected (no variance estimate)");
    set_knob(&bad, "adaptiveMinSamples", cint(2));
    check(plan_ok(bad, &plan), "two samples is the minimum");
  }

  // 2 — gate off: every pixel gets the full budget.
  {
    Scene s = make_demo_scene();
    set_knob(&s, "adaptive", cbool(false));
    std::vector<float> img;
    RenderStats st;
    std::string err;
    check(render_core(s, opts(8, W, H), &img, &st, &err), "fixed cpu render");
    check(st.sample_counts.empty(), "fixed render has no count map");
    check(st.spp == 8 && st.min_samples == 8 && st.max_samples == 8,
          "fixed stats report the uniform budget");
    check(st.samples == (long long)W * H * 8, "fixed total samples");
  }

  // 3 — gate on: counts stay in range and actually save work.
  Scene adaptive = make_demo_scene();
  set_knob(&adaptive, "adaptive", cbool(true));
  set_knob(&adaptive, "adaptiveStrength", cflt(0.2));
  set_knob(&adaptive, "adaptiveMinSamples", cint(4));

  std::vector<float> adaptive_img;
  RenderStats ast;
  std::string err;
  check(render_core(adaptive, opts(32, W, H), &adaptive_img, &ast, &err),
        "adaptive cpu render");
  check(ast.sample_counts.size() == size_t(W) * H, "adaptive count map size");
  check(ast.spp == 32, "adaptive stats keep the requested cap");
  const CountSummary as = summarize(ast, 32, 4);
  check(as.range_ok, "adaptive counts stay in [min, spp]");
  check(as.total == ast.samples, "adaptive total matches the count map");
  check(as.lo == ast.min_samples && as.hi == ast.max_samples,
        "adaptive min/max match the count map");
  check(as.below > 0, "adaptive gate stops some pixels early");
  check(ast.samples < (long long)W * H * 32, "adaptive saves samples");

  // 4 — strength and minimum are real knobs, not decoration.
  {
    Scene tight = adaptive;
    set_knob(&tight, "adaptiveStrength", cflt(0.05));
    std::vector<float> img;
    RenderStats st;
    check(render_core(tight, opts(32, W, H), &img, &st, &err),
          "tight-strength adaptive render");
    const CountSummary ts = summarize(st, 32, 4);
    check(ts.total >= as.total, "tighter strength does not reduce work");

    Scene floor = adaptive;
    set_knob(&floor, "adaptiveMinSamples", cint(8));
    check(render_core(floor, opts(32, W, H), &img, &st, &err),
          "higher-minimum adaptive render");
    const CountSummary fs = summarize(st, 32, 8);
    check(fs.lo >= 8, "minimum is a hard floor");
    check(fs.total >= as.total, "higher minimum does not reduce work");
  }

  // 5 — a budget below the minimum makes the gate inert.
  {
    Scene inert = adaptive;
    set_knob(&inert, "adaptiveMinSamples", cint(16));
    std::vector<float> img;
    RenderStats st;
    check(render_core(inert, opts(8, W, H), &img, &st, &err),
          "inert adaptive render");
    check(st.sample_counts.empty(), "inert gate has no count map");
    check(st.min_samples == 8 && st.max_samples == 8,
          "inert gate uses the uniform budget");
    check(st.samples == (long long)W * H * 8, "inert gate total samples");
  }

  // 6 — per-pixel AOV resolve.
  {
    AovBuffers b;
    init_aov_buffers(&b, 2, 1, kAovBitAll);
    b.normal = {2, 0, 0, 0, 4, 0};
    b.depth = {6, 8};
    b.albedo = {2, 4, 6, 8, 12, 16};
    const int counts[2] = {2, 4};
    resolve_aovs(&b, 4, counts);
    check(std::fabs(b.normal[0] - 1.0f) < 1e-6f &&
              std::fabs(b.normal[4] - 1.0f) < 1e-6f,
          "AOV normal divides by per-pixel counts");
    check(std::fabs(b.depth[0] - 3.0f) < 1e-6f &&
              std::fabs(b.depth[1] - 2.0f) < 1e-6f,
          "AOV depth divides by per-pixel counts");
    check(std::fabs(b.albedo[0] - 1.0f) < 1e-6f &&
              std::fabs(b.albedo[1] - 2.0f) < 1e-6f &&
              std::fabs(b.albedo[3] - 2.0f) < 1e-6f &&
              std::fabs(b.albedo[4] - 3.0f) < 1e-6f,
          "AOV albedo divides by per-pixel counts");
  }

  // 7 — AOVs do not perturb the adaptive transport.
  {
    std::vector<float> plain, with_aov;
    AovBuffers aovs;
    RenderStats plain_st, aov_st;
    check(render_core(adaptive, opts(16, W, H), &plain, &plain_st, &err),
          "adaptive plain render");
    RenderOptions o = opts(16, W, H);
    o.aov_mask = kAovBitAll;
    check(render_core(adaptive, o, &with_aov, &aov_st, &err, &aovs),
          "adaptive aov render");
    check(plain_st.sample_counts == aov_st.sample_counts,
          "AOV request does not change adaptive counts");
    double delta = 0.0;
    for (size_t i = 0; i < plain.size(); ++i)
      delta += std::fabs(double(plain[i]) - double(with_aov[i]));
    check(delta == 0.0, "AOV request does not change adaptive beauty");
    check(aovs.width == W && aovs.height == H, "adaptive AOV dimensions");
    int hits = 0, background = 0;
    for (size_t i = 0; i < aovs.depth.size(); ++i) {
      if (!std::isfinite(aovs.depth[i]) || aovs.depth[i] < 0.0) {
        check(false, "adaptive AOV depth finite");
      }
      if (aovs.depth[i] > 0.0) {
        ++hits;
      } else {
        ++background;
        if (aovs.material[i] != -1.0f) check(false, "AOV background material");
      }
    }
    check(hits > 0 && background > 0, "adaptive AOV has hits and background");
  }

  // 8 — CLI surface and loud validation.
  {
    const int rc = std::system(
        "./build/tetopath demo --res 64x48 --spp 16 --adaptive --adaptive-min 4 "
        "--adaptive-strength 0.2 -o build/adaptive_smoke.tga "
        "> build/adaptive_smoke.log 2>&1");
    check(rc == 0, "CLI adaptive render succeeds");
    FILE* f = std::fopen("build/adaptive_smoke.tga", "rb");
    check(f != nullptr, "CLI adaptive TGA exists");
    if (f) {
      unsigned char hdr[18] = {0};
      (void)std::fread(hdr, 1, sizeof(hdr), f);
      std::fclose(f);
      check(hdr[2] == 2 && hdr[16] == 24, "CLI adaptive TGA header");
    }
    std::ifstream log("build/adaptive_smoke.log");
    std::string text((std::istreambuf_iterator<char>(log)),
                     std::istreambuf_iterator<char>());
    check(text.find("adaptive") != std::string::npos,
          "CLI reports the adaptive sample range");

    const int bad_strength = std::system(
        "./build/tetopath demo --res 32x24 --spp 8 --adaptive-strength 0 "
        "-o build/adaptive_bad.tga > /dev/null 2>&1");
    check(bad_strength != 0, "CLI rejects zero adaptive strength");
    const int bad_min = std::system(
        "./build/tetopath demo --res 32x24 --spp 8 --adaptive-min 1 "
        "-o build/adaptive_bad.tga > /dev/null 2>&1");
    check(bad_min != 0, "CLI rejects a one-sample adaptive minimum");
  }

  std::printf("adaptive_smoke: PASS (%d checks)\n", g_checks);
  return 0;
}
