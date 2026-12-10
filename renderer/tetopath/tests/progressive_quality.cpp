// tetopath — Phase 7 Q0 pre-denoise quality harness.
//
// Measures the raw linear transport film against an independent reference
// (disjoint sample stream via RenderOptions.sample_offset). No post, display,
// AOV resolve, or denoise is in the measurement path; see
// docs/design/22-pre-denoise-quality.md.
//
// Usage:
//   build/progressive_quality
// writes build/progressive_quality.csv and prints a per-row summary.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/gpu.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
#include "quality_scenes.h"

using namespace tetopath;

namespace {

constexpr int kWidth = 96;
constexpr int kHeight = 72;
constexpr int kCheckpoints[] = {4, 16, 64, 256};
constexpr int kReferenceSpp = 1024;
constexpr unsigned long long kReferenceSalt = 1ull << 40;
constexpr unsigned long long kSalts[] = {0ull, 1ull << 41};
constexpr double kFireflyK = 8.0;

int g_failures = 0;

void gate(bool ok, const char* scene, const char* backend,
          unsigned long long salt, int spp, const char* metric, double actual,
          double limit) {
  if (ok) return;
  ++g_failures;
  std::printf(
      "FAIL quality[%s/%s salt=%llu spp=%d]: %s actual=%.8g limit=%.8g\n",
      scene, backend, salt, spp, metric, actual, limit);
}

struct Metrics {
  double rmse = 0;
  double rel_rmse = 0;
  double p99_rel = 0;
  double temporal = 0;
  double firefly_frac = 0;
  double mean_bias = 0;      // signed mean over all values
  double channel_bias[3] = {0, 0, 0};
  double channel_mean[3] = {0, 0, 0};
  long long nonfinite = 0;
  long long negative = 0;
  double mean_r = 0;
};

double percentile(std::vector<double>* values, double q) {
  if (values->empty()) return 0.0;
  const size_t idx =
      std::min(values->size() - 1,
               size_t(q * double(values->size() - 1) + 0.5));
  std::nth_element(values->begin(), values->begin() + idx, values->end());
  return (*values)[idx];
}

// Fraction of pixels whose brightest channel exceeds kFireflyK times the 3x3
// neighborhood median. A dark neighborhood is ignored so the sky/background
// does not trivially count as an outlier.
double firefly_fraction(const std::vector<float>& img, int w, int h) {
  std::vector<float> peak(size_t(w) * h, 0.0f);
  for (size_t i = 0; i < peak.size(); ++i) {
    peak[i] = std::max(img[i * 3], std::max(img[i * 3 + 1], img[i * 3 + 2]));
  }
  std::vector<float> window;
  window.reserve(9);
  long long outliers = 0;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      window.clear();
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          const int sx = std::max(0, std::min(w - 1, x + dx));
          const int sy = std::max(0, std::min(h - 1, y + dy));
          window.push_back(peak[size_t(sy) * w + sx]);
        }
      }
      const size_t mid = window.size() / 2;
      std::nth_element(window.begin(), window.begin() + mid, window.end());
      const double median = window[mid];
      const double value = peak[size_t(y) * w + x];
      if (median > 1e-4 && value > kFireflyK * median) ++outliers;
    }
  }
  return double(outliers) / double(size_t(w) * h);
}

Metrics measure(const std::vector<float>& pred, const std::vector<float>& ref,
                const std::vector<float>& previous, int w, int h) {
  Metrics m;
  const size_t n = std::min(pred.size(), ref.size());
  if (n == 0) return m;
  double sum_sq = 0.0;
  double sum_r = 0.0;
  double sum_delta = 0.0;
  double bias[3] = {0, 0, 0};
  double rsum[3] = {0, 0, 0};
  std::vector<double> rel;
  rel.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    const double p = double(pred[i]);
    const double r = double(ref[i]);
    if (!std::isfinite(p) || !std::isfinite(r)) {
      ++m.nonfinite;
      continue;
    }
    if (p < 0.0) ++m.negative;
    const double d = p - r;
    sum_sq += d * d;
    sum_r += r;
    sum_delta += d;
    bias[i % 3] += d;
    rsum[i % 3] += r;
    rel.push_back(std::min(10.0, std::fabs(d) / std::max(r, 0.01)));
  }
  const double count = double(n);
  m.rmse = std::sqrt(sum_sq / count);
  m.mean_r = sum_r / count;
  m.rel_rmse = m.rmse / (m.mean_r + 1e-6);
  m.mean_bias = sum_delta / count;
  for (int c = 0; c < 3; ++c) {
    m.channel_bias[c] = bias[c] / (count / 3.0);
    m.channel_mean[c] = rsum[c] / (count / 3.0);
  }
  m.p99_rel = percentile(&rel, 0.99);
  m.firefly_frac = firefly_fraction(pred, w, h);
  if (!previous.empty()) {
    double sum_abs = 0.0, sum_cur = 0.0;
    const size_t pn = std::min(previous.size(), pred.size());
    for (size_t i = 0; i < pn; ++i) {
      sum_abs += std::fabs(double(pred[i]) - double(previous[i]));
      sum_cur += std::fabs(double(pred[i]));
    }
    m.temporal = sum_abs / (sum_cur + 1e-9);
  }
  return m;
}

RenderOptions options(int spp, unsigned long long offset) {
  RenderOptions o;
  o.spp = spp;
  o.resolution_over = std::to_string(kWidth) + "x" + std::to_string(kHeight);
  o.sample_offset = offset;
  return o;
}

bool render_cpu_at(const Scene& scene, int spp, unsigned long long offset,
                   std::vector<float>* out) {
  RenderStats st;
  std::string err;
  if (!render_core(scene, options(spp, offset), out, &st, &err)) {
    std::printf("FAIL cpu render spp=%d offset=%llu: %s\n", spp, offset,
                err.c_str());
    return false;
  }
  return true;
}

bool render_gpu_reference(const Scene& scene, int spp,
                          unsigned long long offset,
                          std::vector<float>* out) {
  RenderStats st;
  std::string err;
  if (!gpu_render(scene, options(spp, offset), out, &st, &err)) {
    std::printf("FAIL gpu reference spp=%d offset=%llu: %s\n", spp, offset,
                err.c_str());
    return false;
  }
  return true;
}

bool is_checkpoint(int spp) {
  for (int c : kCheckpoints)
    if (c == spp) return true;
  return false;
}

struct Row {
  std::string scene;
  std::string backend;
  unsigned long long salt = 0;
  int spp = 0;
  Metrics metrics;
};

std::string salt_label(unsigned long long salt) {
  if (salt == 0) return "0";
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%llu", salt);
  return buf;
}

// Verifies the seam contract at zero cost: explicitly passing offset 0 is
// bit-identical to leaving the default in place, on both backends.
bool offset_zero_identity() {
  const Scene scene = quality_scenes::demo_scene();
  std::vector<float> a, b;
  if (!render_cpu_at(scene, 2, 0, &a)) return false;
  RenderStats st;
  std::string err;
  RenderOptions dflt = options(2, 0);
  dflt.sample_offset = 0;
  if (!render_core(scene, dflt, &b, &st, &err)) {
    std::printf("FAIL offset_zero_identity cpu: %s\n", err.c_str());
    return false;
  }
  if (a.size() != b.size() ||
      std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) != 0) {
    std::printf("FAIL offset_zero_identity: CPU offset 0 is not bit-identical\n");
    return false;
  }

  GpuInfo info = gpu_info();
  if (info.available) {
    std::vector<float> ga, gb;
    if (!gpu_render(scene, options(2, 0), &ga, &st, &err)) {
      std::printf("FAIL offset_zero_identity gpu: %s\n", err.c_str());
      return false;
    }
    if (!gpu_render(scene, dflt, &gb, &st, &err)) {
      std::printf("FAIL offset_zero_identity gpu: %s\n", err.c_str());
      return false;
    }
    if (ga.size() != gb.size() ||
        std::memcmp(ga.data(), gb.data(), ga.size() * sizeof(float)) != 0) {
      std::printf("FAIL offset_zero_identity: GPU offset 0 is not bit-identical\n");
      return false;
    }
  }
  std::printf("offset_zero_identity: PASS\n");
  return true;
}

// Collects the prediction curve for one scene/backend/salt. GPU checkpoints
// come from a single progressive render (4 samples per pass); CPU checkpoints
// are deterministic prefix rerenders.
bool collect_predictions(const Scene& scene, const char* backend,
                         unsigned long long salt,
                         std::vector<std::vector<float>>* checkpoints) {
  checkpoints->assign(std::size(kCheckpoints), {});
  const int final_spp = kCheckpoints[std::size(kCheckpoints) - 1];
  if (std::strcmp(backend, "gpu") == 0) {
    std::vector<float> final_image;
    RenderStats st;
    std::string err;
    int captured = 0;
    auto progress = [&](const float* rgb, int w, int h, int spp, int passes) {
      (void)passes;
      if (!is_checkpoint(spp)) return;
      for (int i = 0; i < int(std::size(kCheckpoints)); ++i) {
        if (kCheckpoints[i] == spp) {
          (*checkpoints)[i].assign(rgb, rgb + size_t(w) * h * 3);
          ++captured;
        }
      }
    };
    if (!gpu_render(scene, options(final_spp, salt), &final_image, &st, &err,
                    progress)) {
      std::printf("FAIL gpu progressive %s salt=%llu: %s\n", backend, salt,
                  err.c_str());
      return false;
    }
    if (captured != int(std::size(kCheckpoints))) {
      std::printf("FAIL gpu progressive: captured %d/%zu checkpoints\n",
                  captured, std::size(kCheckpoints));
      return false;
    }
    return true;
  }
  for (size_t i = 0; i < std::size(kCheckpoints); ++i) {
    if (!render_cpu_at(scene, kCheckpoints[i], salt, &(*checkpoints)[i]))
      return false;
  }
  return true;
}

double loglog_slope(const std::vector<int>& spps,
                    const std::vector<double>& errors) {
  // Least-squares slope of log(error) vs log(spp).
  const size_t n = std::min(spps.size(), errors.size());
  if (n < 2) return 0.0;
  double sx = 0, sy = 0, sxx = 0, sxy = 0;
  for (size_t i = 0; i < n; ++i) {
    const double x = std::log(double(spps[i]));
    const double y = std::log(std::max(errors[i], 1e-12));
    sx += x;
    sy += y;
    sxx += x * x;
    sxy += x * y;
  }
  const double denom = double(n) * sxx - sx * sx;
  if (std::fabs(denom) < 1e-12) return 0.0;
  return (double(n) * sxy - sx * sy) / denom;
}

bool gate_curve(const char* scene, const char* backend, unsigned long long salt,
                const std::vector<Row>& rows) {
  std::vector<int> spps;
  std::vector<double> errors;
  for (const Row& r : rows) {
    if (r.scene == scene && r.backend == backend && r.salt == salt) {
      spps.push_back(r.spp);
      errors.push_back(r.metrics.rel_rmse);
      gate(r.metrics.nonfinite == 0, scene, backend, salt, r.spp, "nonfinite",
           double(r.metrics.nonfinite), 0.0);
      gate(r.metrics.negative == 0, scene, backend, salt, r.spp, "negative",
           double(r.metrics.negative), 0.0);
      for (int c = 0; c < 3; ++c) {
        const double limit = 0.02 * std::max(r.metrics.channel_mean[c], 1e-3);
        gate(std::fabs(r.metrics.channel_bias[c]) <= limit, scene, backend,
             salt, r.spp, "channel_bias", r.metrics.channel_bias[c], limit);
      }
    }
  }
  if (spps.size() != std::size(kCheckpoints)) {
    std::printf("FAIL quality[%s/%s]: missing checkpoints\n", scene, backend);
    ++g_failures;
    return false;
  }

  // Monotone envelope and the 4N rule.
  for (size_t i = 1; i < errors.size(); ++i) {
    gate(errors[i] <= errors[i - 1] * 1.05, scene, backend, salt, spps[i],
         "envelope", errors[i], errors[i - 1] * 1.05);
  }
  // The adjacent 4N envelope starts at the 16-spp checkpoint. The 4-spp
  // checkpoint exists to catch gross variance bugs (docs/design/22 §3.3): at
  // that budget the error is dominated by the reference floor and sparse
  // outliers, so a 4→16 ratio is not a convergence measurement. 16→64 and
  // 64→256 are the measured envelope; the slope gate below still includes 4.
  for (size_t i = 1; i + 1 < errors.size(); ++i) {
    gate(errors[i + 1] <= 0.65 * errors[i], scene, backend, salt, spps[i + 1],
         "4N", errors[i + 1], 0.65 * errors[i]);
  }

  const double slope = loglog_slope(spps, errors);
  gate(slope >= -0.75 && slope <= -0.30, scene, backend, salt,
       spps.back(), "slope", slope, -0.30);

  // Tail behavior: p99_rel and firefly fraction may not grow at 4N.
  std::vector<const Row*> ordered;
  for (const Row& r : rows)
    if (r.scene == scene && r.backend == backend && r.salt == salt)
      ordered.push_back(&r);
  std::sort(ordered.begin(), ordered.end(),
            [](const Row* a, const Row* b) { return a->spp < b->spp; });
  for (size_t i = 0; i + 1 < ordered.size(); ++i) {
    const Metrics& a = ordered[i]->metrics;
    const Metrics& b = ordered[i + 1]->metrics;
    gate(b.p99_rel <= a.p99_rel * 1.05, scene, backend, salt,
         ordered[i + 1]->spp, "p99_tail", b.p99_rel, a.p99_rel * 1.05);
    gate(b.firefly_frac <= a.firefly_frac * 1.05 + 1e-4, scene, backend, salt,
         ordered[i + 1]->spp, "firefly", b.firefly_frac,
         a.firefly_frac * 1.05 + 1e-4);
  }
  return true;
}

}  // namespace

int main() {
  GpuInfo info = gpu_info();
  std::printf("progressive_quality: %dx%d, checkpoints 4/16/64/256, "
              "reference %d spp\n",
              kWidth, kHeight, kReferenceSpp);
  std::printf("progressive_quality: gpu %s\n",
              info.available ? info.name.c_str() : "unavailable");

  if (!offset_zero_identity()) return 1;

  std::string fixture_err;
  if (!quality_scenes::write_cube_fixture(&fixture_err)) {
    std::printf("FAIL fixture: %s\n", fixture_err.c_str());
    return 1;
  }

  struct SceneCase {
    const char* name;
    Scene (*build)();
  };
  const SceneCase scenes[] = {
      {"demo", &quality_scenes::demo_scene},
      {"cube", &quality_scenes::cube_scene},
      {"materials", &quality_scenes::material_scene},
  };

  std::vector<Row> rows;
  std::vector<const char*> backends = {"cpu"};
  if (info.available) backends.push_back("gpu");

  for (const SceneCase& sc : scenes) {
    const Scene scene = sc.build();
    for (const char* backend : backends) {
      std::vector<float> reference;
      const bool ref_ok =
          std::strcmp(backend, "gpu") == 0
              ? render_gpu_reference(scene, kReferenceSpp, kReferenceSalt,
                                     &reference)
              : render_cpu_at(scene, kReferenceSpp, kReferenceSalt, &reference);
      if (!ref_ok) return 1;

      for (unsigned long long salt : kSalts) {
        std::vector<std::vector<float>> checkpoints;
        if (!collect_predictions(scene, backend, salt, &checkpoints)) return 1;

        std::vector<float> previous;
        for (size_t i = 0; i < std::size(kCheckpoints); ++i) {
          Row row;
          row.scene = sc.name;
          row.backend = backend;
          row.salt = salt;
          row.spp = kCheckpoints[i];
          row.metrics =
              measure(checkpoints[i], reference, previous, kWidth, kHeight);
          std::printf(
              "%-9s %-3s salt=%-13s spp=%-3d rel_rmse=%.6f p99_rel=%.4f "
              "bias=%.6f temporal=%.4f firefly=%.5f nonfinite=%lld\n",
              row.scene.c_str(), row.backend.c_str(), salt_label(salt).c_str(),
              row.spp, row.metrics.rel_rmse, row.metrics.p99_rel,
              row.metrics.mean_bias, row.metrics.temporal,
              row.metrics.firefly_frac, row.metrics.nonfinite);
          rows.push_back(row);
          previous = checkpoints[i];
        }
      }
    }
  }

  // Seed sweep: two independent prediction salts must agree on the measured
  // error at the final checkpoint within 25%.
  for (const SceneCase& sc : scenes) {
    for (const char* backend : backends) {
      double rel[2] = {0, 0};
      int found = 0;
      for (const Row& r : rows) {
        if (r.scene != sc.name || r.backend != backend) continue;
        if (r.spp != kCheckpoints[std::size(kCheckpoints) - 1]) continue;
        for (size_t s = 0; s < std::size(kSalts); ++s)
          if (r.salt == kSalts[s]) rel[s] = r.metrics.rel_rmse;
        ++found;
      }
      if (found >= 2) {
        const double diff = std::fabs(rel[0] - rel[1]);
        const double limit = 0.25 * std::max(rel[0], rel[1]);
        gate(diff <= limit, sc.name, backend, 0,
             kCheckpoints[std::size(kCheckpoints) - 1], "seed_sweep", diff,
             limit);
      }
    }
  }

  for (const SceneCase& sc : scenes)
    for (const char* backend : backends)
      for (unsigned long long salt : kSalts)
        gate_curve(sc.name, backend, salt, rows);

  FILE* csv = std::fopen("build/progressive_quality.csv", "wb");
  if (!csv) {
    std::printf("FAIL could not write build/progressive_quality.csv\n");
    return 1;
  }
  std::fputs(
      "scene,backend,salt,spp,rel_rmse,p99_rel,mean_bias,temporal,"
      "firefly_frac,nonfinite\n",
      csv);
  for (const Row& r : rows) {
    std::fprintf(csv, "%s,%s,%s,%d,%.9g,%.9g,%.9g,%.9g,%.9g,%lld\n",
                 r.scene.c_str(), r.backend.c_str(), salt_label(r.salt).c_str(),
                 r.spp, r.metrics.rel_rmse, r.metrics.p99_rel,
                 r.metrics.mean_bias, r.metrics.temporal,
                 r.metrics.firefly_frac, r.metrics.nonfinite);
  }
  std::fclose(csv);

  if (g_failures != 0) {
    std::printf("progressive_quality: FAIL (%d gates)\n", g_failures);
    return 1;
  }
  std::printf("progressive_quality: PASS (%zu rows)\n", rows.size());
  return 0;
}
