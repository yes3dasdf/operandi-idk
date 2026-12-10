// tetopath — MetalFX temporal denoise through the supervisor.
//
// The Denoise post layer accepts `method = "metalfx"`: the supervisor runs
// the temporal denoiser on the raw film at publish time (history resets on
// a generation boundary) instead of the OIDN/atrous/bilateral display-stage
// filter. This gate holds the end-to-end contract:
//
//   1. the Denoise item with method "metalfx" parses and runs;
//   2. the published frame reports denoise = "metalfx";
//   3. the film that leaves the supervisor (the one Operandi polls) is the
//      denoised one — the baseline scene rendered without the layer is the
//      same noise realization, so the variance drop is attributable;
//   4. the frame mean is preserved within a small tolerance.
//
// Requires macOS 26 + Apple silicon with MetalFX (gpu_denoiser_available(1));
// otherwise the gate reports SKIP and exits 0.
//
// Usage:
//   build/denoise_metalfx_toggle_smoke
//
// Environment knobs:
//   DENOISE_METALFX_SPP=8
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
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

Channel cstr(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}

struct Capture {
  std::mutex mu;
  std::vector<unsigned char> display;
  int dw = 0, dh = 0;
  SupervisorStatus last_status;
  std::vector<float> linear;
  int lw = 0, lh = 0;
  bool got_result = false;

  void on_frame(const unsigned char* rgb, int w, int h,
                const SupervisorStatus& st) {
    std::lock_guard<std::mutex> lock(mu);
    display.assign(rgb, rgb + size_t(w) * size_t(h) * 3);
    dw = w;
    dh = h;
    last_status = st;
  }

  void on_status(const SupervisorStatus& st) {
    std::lock_guard<std::mutex> lock(mu);
    last_status = st;
  }

  void on_result(const RenderResult& r) {
    std::lock_guard<std::mutex> lock(mu);
    lw = r.width;
    lh = r.height;
    linear.assign(r.linear, r.linear + size_t(lw) * size_t(lh) * 3);
    got_result = true;
  }
};

Scene with_denoise(Scene scene, const std::string& method) {
  auto& dn = scene.add(20, "Denoise", "denoise");
  dn.channel("method") = cstr(method);
  scene.rebuild_index();
  return scene;
}

bool run(const Scene& scene, SupervisorConfig config, Capture* capture,
         std::string* err) {
  RenderSupervisor supervisor(
      [capture](const unsigned char* rgb, int w, int h,
                SupervisorStatus st) { capture->on_frame(rgb, w, h, st); },
      [capture](SupervisorStatus st) { capture->on_status(st); },
      [capture](const RenderResult& r) { capture->on_result(r); });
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
  if (!capture->got_result || !capture->dw || !capture->dh) {
    *err = "no frame/result was published";
    return false;
  }
  return true;
}

struct Stats {
  double mean = 0.0;
  double variance = 0.0;
};

Stats stats_of(const std::vector<float>& rgb) {
  Stats s;
  if (rgb.empty()) return s;
  double sum = 0.0, sum2 = 0.0;
  for (float v : rgb) {
    sum += v;
    sum2 += double(v) * v;
  }
  const double n = double(rgb.size());
  s.mean = sum / n;
  s.variance = std::max(0.0, sum2 / n - s.mean * s.mean);
  return s;
}

// Variance of the residual after a 3x3 box blur: the part of the picture that
// is high frequency, where Monte Carlo noise lives. The cube scene's total
// variance is mostly real structure (the floor gradient and the cube's
// edges), so a temporal denoiser can barely move it.
Stats highpass_stats(const std::vector<float>& rgb, int w, int h) {
  Stats s;
  if (w <= 0 || h <= 0 || rgb.size() != size_t(w) * size_t(h) * 3) return s;
  double sum = 0.0, sum2 = 0.0;
  size_t n = 0;
  auto at = [&](int x, int y) { return size_t(y) * size_t(w) * 3 + size_t(x) * 3; };
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      for (int c = 0; c < 3; ++c) {
        double acc = 0.0;
        int count = 0;
        for (int dy = -1; dy <= 1; ++dy) {
          const int yy = std::min(h - 1, std::max(0, y + dy));
          for (int dx = -1; dx <= 1; ++dx) {
            const int xx = std::min(w - 1, std::max(0, x + dx));
            acc += rgb[at(xx, yy) + size_t(c)];
            ++count;
          }
        }
        const double residual = double(rgb[at(x, y) + size_t(c)]) - acc / count;
        sum += residual;
        sum2 += residual * residual;
        ++n;
      }
    }
  }
  s.mean = sum / double(n);
  s.variance = std::max(0.0, sum2 / double(n) - s.mean * s.mean);
  return s;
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

}  // namespace

int main() {
  std::string why;
  if (!gpu_denoiser_available(1, &why)) {
    std::printf("denoise_metalfx_toggle_smoke: SKIP (%s)\n", why.c_str());
    return 0;
  }
  if (!gpu_info().available) {
    std::printf("denoise_metalfx_toggle_smoke: SKIP (no Metal device)\n");
    return 0;
  }

  std::string fixture_err;
  if (!quality_scenes::write_cube_fixture(&fixture_err)) {
    std::printf("FAIL denoise_metalfx_toggle_smoke: %s\n", fixture_err.c_str());
    return 1;
  }

  const int spp = std::max(1, env_int("DENOISE_METALFX_SPP", 8));
  Check check;
  SupervisorConfig config;
  config.spp = spp;
  config.resolution = "128x96";
  config.backend = SupervisorBackend::kMetal;
  config.publish_interval_ms = 0;
  config.label = "metalfx toggle";

  // A: the baseline — same scene, same seed, no Denoise layer.
  Capture baseline;
  std::string err;
  if (!run(quality_scenes::cube_scene(), config, &baseline, &err)) {
    std::printf("FAIL denoise_metalfx_toggle_smoke: baseline: %s\n",
                err.c_str());
    return 1;
  }
  // B: the same render with the MetalFX denoise.
  Capture denoised;
  const Scene with_denoise_item =
      with_denoise(quality_scenes::cube_scene(), "metalfx");
  if (!run(with_denoise_item, config, &denoised, &err)) {
    std::printf("FAIL denoise_metalfx_toggle_smoke: metalfx: %s\n",
                err.c_str());
    return 1;
  }

  const SupervisorStatus st = denoised.last_status;
  std::printf("denoise_metalfx_toggle_smoke: spp %d, denoise status \"%s\"\n",
              spp, st.denoise.c_str());
  check.ok(st.denoise == "metalfx",
           "the MetalFX denoiser ran (status names it)");
  check.ok(denoised.linear.size() == baseline.linear.size() &&
               !denoised.linear.empty(),
           "the denoised film came back at the film extent");
  bool finite = true;
  for (float v : denoised.linear) {
    if (!std::isfinite(v)) {
      finite = false;
      break;
    }
  }
  check.ok(finite, "the denoised film is finite");

  const Stats raw = stats_of(baseline.linear);
  const Stats filtered = stats_of(denoised.linear);
  const Stats raw_hp = highpass_stats(baseline.linear, baseline.lw, baseline.lh);
  const Stats filtered_hp =
      highpass_stats(denoised.linear, denoised.lw, denoised.lh);
  std::printf("  mean %.6f -> %.6f, variance %.3e -> %.3e\n", raw.mean,
              filtered.mean, raw.variance, filtered.variance);
  std::printf("  highpass variance %.3e -> %.3e\n", raw_hp.variance,
              filtered_hp.variance);
  // Total variance is mostly structure here, so check the high-frequency
  // residual the denoiser is meant to remove.
  check.ok(filtered_hp.variance < raw_hp.variance * 0.7,
           "denoise lowers the film's high-frequency variance");
  check.ok(std::fabs(filtered.mean - raw.mean) <
               std::max(0.02, 0.05 * raw.mean),
           "denoise keeps the mean");

  std::printf("denoise_metalfx_toggle_smoke: %d checks passed\n", check.count);
  return 0;
}
