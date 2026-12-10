// tetopath — OV3.5b caustic radius sweep (docs/design/36 §8).
//
// A caustic claim is a quality claim with a cost. This harness fixes the
// caustic-lab fixture, renders one high-photon/high-spp reference, then sweeps
// the gather radius at a smaller budget and reports the bias and noise of the
// caustic band. It writes build/caustic_quality.csv and prints a summary.
//
// The reference uses a disjoint sample offset so its photons are independent
// of the sweep rows; the camera stream and the photon seed both follow
// RenderOptions.sample_offset. The raw linear film is measured (no post or
// display transform).
//
// Usage:
//   build/caustic_quality
//
// Environment knobs (measurement only, defaults are the recorded artifact):
//   CAUSTIC_SWEEP_RES=96x72
//   CAUSTIC_SWEEP_SPP=16
//   CAUSTIC_SWEEP_PHOTONS=1048576
//   CAUSTIC_SWEEP_RADII=0.001,0.002,0.004,0.008
//   CAUSTIC_SWEEP_REF_SPP=64
//   CAUSTIC_SWEEP_REF_PHOTONS=4194304
//   CAUSTIC_SWEEP_REF_RADIUS=0.004

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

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

RenderOptions sweep_options(int spp, int photons, double radius,
                            unsigned long long offset, const std::string& res) {
  RenderOptions o;
  o.spp = spp;
  o.resolution_over = res;
  o.sample_offset = offset;
  o.caustics = 1;
  o.caustic_photons = photons;
  o.caustic_radius_scale = radius;
  o.caustic_max_bounces = 8;
  return o;
}

bool render(const Scene& scene, const RenderOptions& o, int w, int h,
            std::vector<float>* img, RenderStats* stats) {
  std::string err;
  if (!render_core(scene, o, img, stats, &err)) {
    std::printf("FAIL caustic_quality: %s\n", err.c_str());
    return false;
  }
  if (stats->width != w || stats->height != h) {
    std::printf("FAIL caustic_quality: got %dx%d, expected %dx%d\n",
                stats->width, stats->height, w, h);
    return false;
  }
  return true;
}

struct Band {
  double mean = 0.0;
  int count = 0;
};

Band band_mean(const std::vector<float>& img, int w) {
  Band b;
  for (int y = kBandY0; y < kBandY1; ++y) {
    for (int x = kBandX0; x < kBandX1; ++x) {
      const size_t i = (size_t(y) * size_t(w) + size_t(x)) * 3;
      if (i + 2 >= img.size()) continue;
      b.mean += (double(img[i]) + double(img[i + 1]) + double(img[i + 2])) / 3.0;
      ++b.count;
    }
  }
  if (b.count > 0) b.mean /= double(b.count);
  return b;
}

struct Error {
  double bias = 0.0;
  double rmse = 0.0;
  double rel_rmse = 0.0;
  double noise = 0.0;
  long long nonfinite = 0;
};

Error compare_band(const std::vector<float>& pred,
                   const std::vector<float>& ref, int w, int h) {
  Error e;
  long long n = 0;
  double sum_d = 0.0;
  double sum_d2 = 0.0;
  for (int y = kBandY0; y < kBandY1 && y < h; ++y) {
    for (int x = kBandX0; x < kBandX1 && x < w; ++x) {
      const size_t i = (size_t(y) * size_t(w) + size_t(x)) * 3;
      if (i + 2 >= pred.size() || i + 2 >= ref.size()) continue;
      for (int c = 0; c < 3; ++c) {
        const double p = double(pred[i + size_t(c)]);
        const double r = double(ref[i + size_t(c)]);
        if (!std::isfinite(p) || !std::isfinite(r)) {
          ++e.nonfinite;
          continue;
        }
        const double d = p - r;
        sum_d += d;
        sum_d2 += d * d;
        ++n;
      }
    }
  }
  if (n > 0) {
    e.bias = sum_d / double(n);
    e.rmse = std::sqrt(sum_d2 / double(n));
    // Bias-corrected spread: how much of the error is noise rather than a
    // systematic offset.
    e.noise = std::sqrt(std::max(0.0, sum_d2 / double(n) - e.bias * e.bias));
  }
  const Band r = band_mean(ref, w);
  e.rel_rmse = e.rmse / std::max(1e-9, r.mean);
  return e;
}

}  // namespace

int main() {
  const std::string res = env_string("CAUSTIC_SWEEP_RES", "96x72");
  const int sw = std::max(1, std::atoi(res.substr(0, res.find('x')).c_str()));
  const int sh = std::max(
      1, std::atoi(res.substr(res.find('x') + 1).c_str()));
  const int spp = std::max(1, env_int("CAUSTIC_SWEEP_SPP", 16));
  const int photons = std::max(1024, env_int("CAUSTIC_SWEEP_PHOTONS", 1048576));
  const int ref_spp = std::max(1, env_int("CAUSTIC_SWEEP_REF_SPP", 64));
  const int ref_photons =
      std::max(1024, env_int("CAUSTIC_SWEEP_REF_PHOTONS", 4194304));
  const double ref_radius = env_double("CAUSTIC_SWEEP_REF_RADIUS", 0.004);

  std::vector<double> radii;
  {
    const std::string list =
        env_string("CAUSTIC_SWEEP_RADII", "0.001,0.002,0.004,0.008");
    size_t start = 0;
    while (start <= list.size()) {
      const size_t comma = list.find(',', start);
      const std::string token =
          list.substr(start, comma == std::string::npos ? std::string::npos
                                                        : comma - start);
      if (!token.empty()) radii.push_back(std::atof(token.c_str()));
      if (comma == std::string::npos) break;
      start = comma + 1;
    }
  }
  if (radii.empty()) radii.push_back(0.004);

  const Scene scene = quality_scenes::caustic_lab_scene(true, 0.0);
  const unsigned long long ref_offset = 1ull << 40;

  std::vector<float> ref;
  RenderStats ref_st;
  std::printf("caustic_quality: reference %dx%d %dspp %d photons r=%.4f\n", sw,
              sh, ref_spp, ref_photons, ref_radius);
  if (!render(scene,
              sweep_options(ref_spp, ref_photons, ref_radius, ref_offset, res),
              sw, sh, &ref, &ref_st)) {
    return 1;
  }
  const Band ref_band = band_mean(ref, sw);
  std::printf("  reference band mean %.6f, %lld deposits, build %.2f ms\n",
              ref_band.mean, ref_st.caustic_deposited, ref_st.caustic_build_ms);

  const std::string csv_path = "build/caustic_quality.csv";
  FILE* csv = std::fopen(csv_path.c_str(), "w");
  if (!csv) {
    std::printf("FAIL caustic_quality: cannot write %s\n", csv_path.c_str());
    return 1;
  }
  std::fprintf(csv,
               "radius_scale,photons,spp,band_mean,ref_mean,bias,rmse,"
               "rel_rmse,noise,deposited,build_ms,nonfinite\n");

  int failures = 0;
  for (double radius : radii) {
    std::vector<float> img;
    RenderStats st;
    std::printf("  radius %.4f: ", radius);
    if (!render(scene, sweep_options(spp, photons, radius, 0, res), sw, sh,
                &img, &st)) {
      std::fclose(csv);
      return 1;
    }
    const Band band = band_mean(img, sw);
    const Error e = compare_band(img, ref, sw, sh);
    std::printf("band=%.6f bias=%+.6f rmse=%.6f rel=%.4f noise=%.6f\n",
                band.mean, e.bias, e.rmse, e.rel_rmse, e.noise);
    std::fprintf(csv,
                 "%.4f,%d,%d,%.8f,%.8f,%+.8f,%.8f,%.8f,%.8f,%lld,%.3f,%lld\n",
                 radius, photons, spp, band.mean, ref_band.mean, e.bias, e.rmse,
                 e.rel_rmse, e.noise, st.caustic_deposited,
                 st.caustic_build_ms, e.nonfinite);
    if (e.nonfinite != 0) ++failures;
  }
  std::fclose(csv);
  std::printf("caustic_quality: %s (nonfinite rows %d)\n", csv_path.c_str(),
              failures);
  return failures == 0 ? 0 : 1;
}
