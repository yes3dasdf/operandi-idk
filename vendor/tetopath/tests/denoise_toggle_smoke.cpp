// tetopath — denoise through the caustic toggle (docs/design/36, 37).
//
// The app exposes the OV3.5 caustic photon map as a path-tracing toggle. It
// feeds the same post stack, so the map must reach the denoise layer. This
// harness runs the toggle through RenderSupervisor with a Denoise item, then
// checks the published frame against the same raw linear film post-processed
// without denoise. That proves the toggle-to-config wiring, the post seam, and
// that OIDN does not erase the structured caustic band.
//
// Usage:
//   build/denoise_toggle_smoke
//
// Environment knobs:
//   DENOISE_TOGGLE_SPP=8            DENOISE_TOGGLE_PHOTONS=65536
//   DENOISE_TOGGLE_QUALITY=fast     DENOISE_TOGGLE_DEVICE=auto
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include "tetopath/denoise.h"
#include "tetopath/gpu.h"
#include "tetopath/post.h"
#include "tetopath/scene.h"
#include "tetopath/supervisor.h"
#include "quality_scenes.h"

using namespace tetopath;

namespace {

constexpr int kWidth = 96;
constexpr int kHeight = 72;
constexpr int kBandX0 = 30;
constexpr int kBandX1 = 66;
constexpr int kBandY0 = 48;
constexpr int kBandY1 = 70;

int env_int(const char* name, int fallback) {
  const char* v = std::getenv(name);
  if (!v || !*v) return fallback;
  return std::atoi(v);
}

std::string env_string(const char* name, const std::string& fallback) {
  const char* v = std::getenv(name);
  return (v && *v) ? std::string(v) : fallback;
}

Channel cstr(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}
Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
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
  std::string result_backend;
  RenderStats stats;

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
    result_backend = r.backend;
    stats = r.stats;
    got_result = true;
  }
};

struct Band {
  double mean = 0.0;
  double variance = 0.0;
};

Band band_of(const std::vector<unsigned char>& img, int w) {
  Band b;
  double sum = 0, sum2 = 0;
  int n = 0;
  for (int y = kBandY0; y < kBandY1; ++y) {
    for (int x = kBandX0; x < kBandX1; ++x) {
      const size_t i = (size_t(y) * size_t(w) + size_t(x)) * 3;
      for (int c = 0; c < 3; ++c) {
        const double v = double(img[i + size_t(c)]) / 255.0;
        sum += v;
        sum2 += v * v;
        ++n;
      }
    }
  }
  if (n > 0) {
    b.mean = sum / n;
    b.variance = std::max(0.0, sum2 / n - b.mean * b.mean);
  }
  return b;
}

Scene with_denoise(Scene scene, const std::string& quality,
                   const std::string& device) {
  auto& dn = scene.add(20, "Denoise", "denoise");
  dn.channel("strength") = cflt(1.0);
  dn.channel("quality") = cstr(quality);
  dn.channel("device") = cstr(device);
  scene.by_id.clear();
  for (auto& it : scene.items) scene.by_id[it.id] = &it;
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
  if (!denoise_available()) {
    std::printf("denoise_toggle_smoke: SKIP (OIDN not compiled in)\n");
    return 0;
  }
  if (!gpu_info().available) {
    std::printf("denoise_toggle_smoke: SKIP (no Metal device)\n");
    return 0;
  }

  const int spp = std::max(1, env_int("DENOISE_TOGGLE_SPP", 8));
  const int photons = std::max(1024, env_int("DENOISE_TOGGLE_PHOTONS", 65536));
  const std::string quality = env_string("DENOISE_TOGGLE_QUALITY", "fast");
  const std::string device = env_string("DENOISE_TOGGLE_DEVICE", "auto");

  const Scene base = quality_scenes::caustic_lab_scene(true, 0.0);
  const Scene denoised = with_denoise(base, quality, device);

  // The off post settings describe the same film without the Denoise item, so
  // applying them to the captured linear frame isolates the denoise effect.
  PostSettings post_off;
  std::string post_err;
  if (!build_post_settings(base, &post_off, &post_err)) {
    std::printf("FAIL denoise_toggle_smoke: %s\n", post_err.c_str());
    return 1;
  }

  Check check;
  SupervisorConfig config;
  config.spp = spp;
  config.resolution = "96x72";
  config.backend = SupervisorBackend::kMetal;
  config.publish_interval_ms = 0;
  config.label = "path toggle";
  config.caustics = 1;
  config.caustic_photons = photons;
  config.caustic_radius_scale = 0.004;
  config.caustic_max_bounces = 8;

  Capture capture;
  std::string err;
  std::printf("denoise_toggle_smoke: caustic toggle, %dspp\n", spp);
  if (!run(denoised, config, &capture, &err)) {
    std::printf("FAIL denoise_toggle_smoke: %s\n", err.c_str());
    return 1;
  }

  check.ok(capture.last_status.backend == "metal",
           "caustic toggle selected the Metal path tracer");
  const std::string& status = capture.last_status.denoise;
  check.ok(status.rfind("oidn ", 0) == 0,
           "the caustic toggle runs the OIDN denoise layer");
  check.ok(status.find(" +guides") != std::string::npos,
           "the supervisor delivers albedo/normal guides to OIDN");
  check.ok(capture.display.size() ==
               size_t(capture.dw) * size_t(capture.dh) * 3,
           "published display frame is complete");

  std::vector<unsigned char> baseline(capture.linear.size());
  apply_post(capture.linear.data(), capture.lw, capture.lh, post_off,
             baseline.data());
  const Band on = band_of(capture.display, capture.dw);
  const Band off = band_of(baseline, capture.dw);
  std::printf(
      "  path: backend %s | %s | band mean %.4f -> %.4f, variance %.3e -> "
      "%.3e\n",
      capture.result_backend.c_str(), status.c_str(), off.mean, on.mean,
      off.variance, on.variance);

  check.ok(on.mean > 0.0, "caustic band is not empty after denoise");
  check.ok(on.variance < off.variance * 0.9,
           "denoise lowers caustic-band variance");
  // Display encoding is non-linear, so a small mean shift in 8-bit output is
  // expected even when the linear filter preserves the mean.
  check.ok(std::fabs(on.mean - off.mean) < std::max(0.02, 0.05 * off.mean),
           "denoise keeps the caustic-band mean");

  std::printf("denoise_toggle_smoke: %d checks passed\n", check.count);
  return 0;
}
