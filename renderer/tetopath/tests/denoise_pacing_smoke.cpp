// tetopath — denoiser pacing through RenderSupervisor (docs/design/58,
// the reference's oc_minDenoiserSamples family).
//
// The denoise layer is the most expensive post pass, and denoising every
// progressive publish at low spp both burns wall clock and alternates raw and
// filtered output on screen. The supervisor gates the layer with three knobs:
//
//   denoise_min_samples    publishes below this sample count carry the raw
//                          film through the remaining layers
//                          ("deferred (raw below N spp)");
//   denoise_max_interval   at most one denoise per wall-clock interval
//                          ("deferred (denoise interval)");
//   denoise_once           a single denoise per generation, on the terminal
//                          publish ("deferred to the terminal publish").
//
// The terminal publish always denoises, so a finished film is filtered and
// the pacing only shapes integration frames. With every knob neutral the
// behavior is the historical every-publish denoise.
//
// Usage:
//   build/denoise_pacing_smoke
//
// Environment knobs:
//   DENOISE_PACING_SPP=24            DENOISE_PACING_RESOLUTION=96x72
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "tetopath/gpu.h"
#include "tetopath/post.h"
#include "tetopath/scene.h"
#include "tetopath/supervisor.h"
#include "quality_scenes.h"

using namespace tetopath;

namespace {

int env_int(const char* name, int fallback) {
  const char* v = std::getenv(name);
  if (!v || !*v) return fallback;
  return std::atoi(v);
}

Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}
Channel cstr(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}

Scene with_denoise(Scene scene, const std::string& quality,
                   const std::string& device,
                   const std::string& method = "auto") {
  auto& dn = scene.add(20, "Denoise", "denoise");
  dn.channel("strength") = cflt(1.0);
  dn.channel("method") = cstr(method);
  dn.channel("quality") = cstr(quality);
  dn.channel("device") = cstr(device);
  scene.by_id.clear();
  for (auto& it : scene.items) scene.by_id[it.id] = &it;
  return scene;
}

// One entry per display publish: the supervisor pass counter (the sample count
// the publish represents) and the denoise label shipped with that frame.
struct Publish {
  int samples = 0;
  std::string denoise;
};

struct Capture {
  std::vector<Publish> publishes;
  SupervisorStatus final_status;
  bool got_result = false;
};

bool run(const Scene& scene, SupervisorConfig config, Capture* capture,
         std::string* err) {
  RenderSupervisor supervisor(
      [capture](const unsigned char*, int, int, SupervisorStatus st) {
        capture->publishes.push_back(Publish{st.pass, st.denoise});
      },
      [capture](SupervisorStatus st) { capture->final_status = st; },
      [capture](const RenderResult&) { capture->got_result = true; });
  const unsigned generation = supervisor.start(scene, config);
  if (generation == 0) {
    *err = "supervisor refused to start";
    return false;
  }
  supervisor.wait();
  const SupervisorStatus st = supervisor.status();
  if (st.state != SupervisorState::kDone) {
    *err = st.error.empty() ? "render did not finish" : st.error;
    return false;
  }
  // The frame path must have shipped every publish; a CPU run publishes once.
  if (capture->publishes.empty()) {
    *err = "no display publish was captured";
    return false;
  }
  if (config.backend == SupervisorBackend::kMetal && !capture->got_result) {
    *err = "no final result was delivered";
    return false;
  }
  return true;
}

struct Check {
  int count = 0;
  void ok(bool condition, const char* what) {
    ++count;
    if (!condition) {
      std::printf("FAIL %d: %s\n", count, what);
      std::exit(1);
    }
  }
};

// A deferred publish shows the raw film: the denoise label names the reason.
bool deferred(const std::string& label) {
  return label.rfind("deferred", 0) == 0;
}

void dump(const char* tag, const Capture& c) {
  for (const Publish& p : c.publishes) {
    std::printf("  %-8s %3d spp | %s\n", tag, p.samples, p.denoise.c_str());
  }
}

}  // namespace

int main() {
  if (!gpu_info().available) {
    std::printf("denoise_pacing_smoke: SKIP (no Metal device)\n");
    return 0;
  }

  const int spp = std::max(8, env_int("DENOISE_PACING_SPP", 24));
  std::string resolution = "96x72";
  if (const char* r = std::getenv("DENOISE_PACING_RESOLUTION")) {
    if (*r) resolution = r;
  }

  // Fixed sampling keeps the pass ladder deterministic: the progressive Metal
  // path runs ceil(spp/4) batches, so every run below sees the same sample
  // counts in its publish stream.
  const Scene base =
      quality_scenes::fixed_sampling(quality_scenes::caustic_lab_scene());
  Scene denoised = with_denoise(base, "fast", "cpu");

  Check check;
  SupervisorConfig config;
  config.spp = spp;
  config.resolution = resolution;
  config.backend = SupervisorBackend::kMetal;
  config.publish_interval_ms = 0;  // every pass publishes
  config.label = "denoise pacing";
  config.caustics = 0;

  // ── Sample floor: publishes below the budget stay raw and name the floor.
  {
    Capture capture;
    std::string err;
    config.denoise_min_samples = 12;
    config.denoise_max_interval = 0.0;
    config.denoise_once = false;
    if (!run(denoised, config, &capture, &err)) {
      std::printf("FAIL denoise_pacing_smoke (floor): %s\n", err.c_str());
      return 1;
    }
    dump("floor", capture);
    int below = 0;
    int above = 0;
    for (const Publish& p : capture.publishes) {
      if (p.samples < 12) {
        check.ok(p.denoise == "deferred (raw below 12 spp)",
                 "floor: a below-budget publish shows the raw film");
        ++below;
      } else {
        check.ok(!deferred(p.denoise),
                 "floor: an at-budget publish is denoised (interval 0)");
        ++above;
      }
    }
    check.ok(below >= 2, "floor: the floor actually deferred publishes");
    check.ok(above >= 1, "floor: the floor reached the denoise path");
    check.ok(!deferred(capture.final_status.denoise) ||
                 capture.publishes.empty(),
             "floor: the finished generation's status is denoised");
  }

  // ── Wall-clock interval: the first at-or-above-floor publish denoises, the
  // subsequent in-flight publishes defer until the generation's terminal one.
  {
    Capture capture;
    std::string err;
    config.denoise_min_samples = 0;
    config.denoise_max_interval = 10.0;  // larger than the whole generation
    config.denoise_once = false;
    if (!run(denoised, config, &capture, &err)) {
      std::printf("FAIL denoise_pacing_smoke (interval): %s\n", err.c_str());
      return 1;
    }
    dump("interval", capture);
    // The generation is faster than the interval, so after the first denoise
    // every in-flight publish defers; the terminal publish always denoises.
    check.ok(!deferred(capture.publishes.front().denoise),
             "interval: the first publish denoises");
    int in_flight = 0;
    for (size_t i = 0; i + 1 < capture.publishes.size(); ++i) {
      const Publish& p = capture.publishes[i];
      const bool terminal = i + 1 == capture.publishes.size();
      (void)terminal;
      if (deferred(p.denoise)) {
        check.ok(p.denoise == "deferred (denoise interval)",
                 "interval: deferrals are named as interval holds");
        ++in_flight;
      }
    }
    check.ok(in_flight >= 1,
             "interval: in-flight publishes deferred within the interval");
    check.ok(!deferred(capture.publishes.back().denoise),
             "interval: the terminal publish denoises");
    check.ok(!deferred(capture.final_status.denoise),
             "interval: the finished generation's status is denoised");
  }

  // ── Once per generation: everything but the terminal publish stays raw.
  {
    Capture capture;
    std::string err;
    config.denoise_min_samples = 0;
    config.denoise_max_interval = 0.0;
    config.denoise_once = true;
    if (!run(denoised, config, &capture, &err)) {
      std::printf("FAIL denoise_pacing_smoke (once): %s\n", err.c_str());
      return 1;
    }
    dump("once", capture);
    int deferred_count = 0;
    for (size_t i = 0; i < capture.publishes.size(); ++i) {
      if (i + 1 == capture.publishes.size()) {
        check.ok(!deferred(capture.publishes[i].denoise),
                 "once: the terminal publish denoises");
      } else if (deferred(capture.publishes[i].denoise)) {
        check.ok(capture.publishes[i].denoise ==
                     "deferred to the terminal publish",
                 "once: deferrals are named as terminal holds");
        ++deferred_count;
      }
    }
    check.ok(deferred_count >= 1, "once: in-flight publishes were deferred");
  }

  // ── Neutral knobs: the historical every-publish denoise must come back.
  {
    Capture capture;
    std::string err;
    config.denoise_min_samples = 0;
    config.denoise_max_interval = 0.0;
    config.denoise_once = false;
    if (!run(denoised, config, &capture, &err)) {
      std::printf("FAIL denoise_pacing_smoke (neutral): %s\n", err.c_str());
      return 1;
    }
    dump("neutral", capture);
    for (const Publish& p : capture.publishes) {
      check.ok(!deferred(p.denoise),
               "neutral: every publish denoises (historical behavior)");
    }
  }

  // ── À-trous: every progressive publish asks for guide AOVs internally and
  // hands same-extent planes to the display filter. This is the compare path
  // against OIDN; the status line proves the guides were present.
  {
    Scene atrous_scene = with_denoise(base, "fast", "cpu", "atrous");
    Capture capture;
    std::string err;
    config.backend = SupervisorBackend::kMetal;
    config.denoise_min_samples = 0;
    config.denoise_max_interval = 0.0;
    config.denoise_once = false;
    if (!run(atrous_scene, config, &capture, &err)) {
      std::printf("FAIL denoise_pacing_smoke (atrous): %s\n", err.c_str());
      return 1;
    }
    dump("atrous", capture);
    check.ok(capture.publishes.size() >= 2,
             "atrous: Metal published more than once");
    int guided = 0;
    for (const Publish& p : capture.publishes) {
      check.ok(p.denoise.rfind("atrous cpu (", 0) == 0,
               "atrous: a progressive publish runs the à-trous layer");
      if (p.denoise.find("guided") != std::string::npos) ++guided;
    }
    check.ok(guided == int(capture.publishes.size()),
             "atrous: every progressive publish received guide planes");
  }

  // ── The CPU oracle publishes only the terminal frame, and even a floor
  // above the budget cannot leave a finished film unfiltered.
  {
    Capture capture;
    std::string err;
    config.backend = SupervisorBackend::kCpu;
    config.denoise_min_samples = spp * 4;  // unreachable
    config.denoise_max_interval = 10.0;
    config.denoise_once = false;
    if (!run(denoised, config, &capture, &err)) {
      std::printf("FAIL denoise_pacing_smoke (cpu terminal): %s\n",
                  err.c_str());
      return 1;
    }
    dump("cpu", capture);
    check.ok(capture.publishes.size() == 1,
             "cpu: the oracle publishes only the terminal frame");
    check.ok(!deferred(capture.publishes.front().denoise),
             "cpu: the terminal publish denoises at any floor");
  }

  std::printf("denoise_pacing_smoke: %d checks passed\n", check.count);
  return 0;
}
