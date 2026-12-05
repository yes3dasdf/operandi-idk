// tetopath — denoise vs structured caustic noise (docs/design/36 §8, 37).
//
// Photon-map caustics are a better denoise test than plain Monte Carlo grain:
// the signal is spatially structured, so a filter that merely smears the image
// can lower variance while destroying the caustic. This harness renders a
// low-budget caustic frame plus a high-budget reference, then gates OIDN on
// both error (RMSE vs reference) and bias (band mean), not variance alone.
//
// Usage:
//   build/denoise_caustic_smoke
//
// Environment knobs (measurement only):
//   DENOISE_CAUSTIC_SPP=8          DENOISE_CAUSTIC_PHOTONS=262144
//   DENOISE_CAUSTIC_REF_SPP=64     DENOISE_CAUSTIC_REF_PHOTONS=1048576
//   DENOISE_CAUSTIC_RADIUS=0.004   DENOISE_CAUSTIC_DEVICE=auto
//   DENOISE_CAUSTIC_QUALITY=fast
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "tetopath/denoise.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
#include "quality_scenes.h"

using namespace tetopath;

namespace {

constexpr int kWidth = 96;
constexpr int kHeight = 72;
// The 96x72 caustic-lab band used by gpu_parity's existence gate.
constexpr int kBandX0 = 30;
constexpr int kBandX1 = 66;
constexpr int kBandY0 = 48;
constexpr int kBandY1 = 70;

int env_int(const char* name, int fallback) {
  const char* v = std::getenv(name);
  if (!v || !*v) return fallback;
  return std::atoi(v);
}

double env_double(const char* name, double fallback) {
  const char* v = std::getenv(name);
  if (!v || !*v) return fallback;
  return std::atof(v);
}

std::string env_string(const char* name, const std::string& fallback) {
  const char* v = std::getenv(name);
  return (v && *v) ? std::string(v) : fallback;
}

RenderOptions options(int spp, int photons, double radius,
                      unsigned long long offset) {
  RenderOptions o;
  o.spp = spp;
  o.resolution_over = "96x72";
  o.sample_offset = offset;
  o.caustics = 1;
  o.caustic_photons = photons;
  o.caustic_radius_scale = radius;
  o.caustic_max_bounces = 8;
  return o;
}

struct BandStats {
  double mean = 0.0;
  double variance = 0.0;
  int count = 0;
};

BandStats band_stats(const std::vector<float>& img) {
  BandStats b;
  double sum = 0.0;
  double sum2 = 0.0;
  for (int y = kBandY0; y < kBandY1; ++y) {
    for (int x = kBandX0; x < kBandX1; ++x) {
      const size_t i = (size_t(y) * kWidth + size_t(x)) * 3;
      for (int c = 0; c < 3; ++c) {
        const double v = double(img[i + size_t(c)]);
        sum += v;
        sum2 += v * v;
        ++b.count;
      }
    }
  }
  if (b.count > 0) {
    b.mean = sum / double(b.count);
    b.variance = std::max(0.0, sum2 / double(b.count) - b.mean * b.mean);
  }
  return b;
}

double band_rmse(const std::vector<float>& pred, const std::vector<float>& ref) {
  double sum2 = 0.0;
  long long n = 0;
  for (int y = kBandY0; y < kBandY1; ++y) {
    for (int x = kBandX0; x < kBandX1; ++x) {
      const size_t i = (size_t(y) * kWidth + size_t(x)) * 3;
      for (int c = 0; c < 3; ++c) {
        const double d = double(pred[i + size_t(c)]) - double(ref[i + size_t(c)]);
        sum2 += d * d;
        ++n;
      }
    }
  }
  return n > 0 ? std::sqrt(sum2 / double(n)) : 0.0;
}

bool all_finite(const std::vector<float>& img) {
  for (float v : img) {
    if (!std::isfinite(v)) return false;
  }
  return true;
}

}  // namespace

int main() {
  if (!denoise_available()) {
    std::printf("denoise_caustic_smoke: SKIP (OIDN not compiled in)\n");
    return 0;
  }

  const int spp = std::max(1, env_int("DENOISE_CAUSTIC_SPP", 8));
  const int photons = std::max(1024, env_int("DENOISE_CAUSTIC_PHOTONS", 262144));
  const int ref_spp = std::max(1, env_int("DENOISE_CAUSTIC_REF_SPP", 64));
  const int ref_photons =
      std::max(1024, env_int("DENOISE_CAUSTIC_REF_PHOTONS", 1048576));
  const double radius = env_double("DENOISE_CAUSTIC_RADIUS", 0.004);

  const Scene scene = quality_scenes::caustic_lab_scene(true, 0.0);
  std::vector<float> raw;
  std::vector<float> ref;
  RenderStats raw_stats;
  RenderStats ref_stats;
  std::string err;

  std::printf("denoise_caustic_smoke: raw %dspp/%d photons, reference %dspp/%d\n",
              spp, photons, ref_spp, ref_photons);
  if (!render_core(scene, options(spp, photons, radius, 1), &raw, &raw_stats,
                   &err)) {
    std::printf("FAIL denoise_caustic_smoke: %s\n", err.c_str());
    return 1;
  }
  if (!render_core(scene, options(ref_spp, ref_photons, radius, 1ull << 40),
                   &ref, &ref_stats, &err)) {
    std::printf("FAIL denoise_caustic_smoke: %s\n", err.c_str());
    return 1;
  }
  if (raw.size() != ref.size() || raw.empty()) {
    std::printf("FAIL denoise_caustic_smoke: mismatched renders\n");
    return 1;
  }

  DenoiseSettings settings;
  settings.quality = env_string("DENOISE_CAUSTIC_QUALITY", "fast");
  settings.device = env_string("DENOISE_CAUSTIC_DEVICE", "auto");
  std::vector<float> filtered(raw.size());
  std::string status;
  if (!denoise_apply(raw.data(), kWidth, kHeight, nullptr, nullptr, settings,
                     filtered.data(), &status, &err)) {
    std::printf("FAIL denoise_caustic_smoke: %s\n", err.c_str());
    return 1;
  }

  const BandStats rb = band_stats(raw);
  const BandStats db = band_stats(filtered);
  const BandStats fb = band_stats(ref);
  const double rmse_raw = band_rmse(raw, ref);
  const double rmse_denoised = band_rmse(filtered, ref);
  const double bias = std::fabs(db.mean - rb.mean);
  const double ref_bias = std::fabs(db.mean - fb.mean);

  int checks = 0;
  const auto ok = [&](bool condition, const char* what) {
    ++checks;
    if (!condition) {
      std::printf("FAIL %d: %s\n", checks, what);
      std::exit(1);
    }
  };

  ok(all_finite(filtered), "denoised caustic image is finite");
  ok(db.mean > 0.0, "denoise does not erase the caustic band");
  ok(db.variance < rb.variance * 0.9, "caustic-band variance drops");
  ok(rmse_denoised <= rmse_raw * 1.05,
     "denoise does not increase error against the reference");
  // Structured detail may soften slightly; the band mean must not drift. These
  // bounds are deliberately looser than the variance gate because OIDN is a
  // learned filter, not an unbiased estimator.
  ok(bias <= std::max(0.002, 0.15 * std::fabs(rb.mean)),
     "denoise keeps the caustic-band mean");
  ok(ref_bias <= std::max(0.004, 0.25 * std::fabs(fb.mean)),
     "denoised band mean stays near the reference");

  std::printf(
      "  %s | band mean raw %.6f ref %.6f denoised %.6f\n"
      "  band variance raw %.3e denoised %.3e | RMSE raw %.3e denoised %.3e\n",
      status.c_str(), rb.mean, fb.mean, db.mean, rb.variance, db.variance,
      rmse_raw, rmse_denoised);
  std::printf("denoise_caustic_smoke: %d checks passed\n", checks);
  return 0;
}
