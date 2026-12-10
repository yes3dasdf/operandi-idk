// tetopath — F3 internal film-resolution gate (docs/design/34 §4.0i).
//
// The output/display extent is the contract: a 2×2 or 4×4 internal film must
// resolve to the same W×H image, report its internal extent, and leave scale 1
// bit-identical. This is the CPU-oracle half; gpu_parity carries the Metal
// parity case.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/demo.h"
#include "tetopath/render.h"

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

double mean_abs(const std::vector<float>& a, const std::vector<float>& b) {
  if (a.size() != b.size() || a.empty()) return 1e9;
  double sum = 0.0;
  for (size_t i = 0; i < a.size(); ++i)
    sum += std::fabs(double(a[i]) - double(b[i]));
  return sum / double(a.size());
}

bool render_scale(const Scene& scene, int w, int h, int spp, int scale,
                  std::vector<float>* image, RenderStats* stats,
                  std::string* err, AovBuffers* aovs = nullptr) {
  RenderOptions opt;
  opt.spp = spp;
  opt.resolution_over = std::to_string(w) + "x" + std::to_string(h);
  opt.film_scale = scale;
  if (aovs) opt.aov_mask = kAovBitAll;
  return render_core(scene, opt, image, stats, err, aovs);
}

}  // namespace

int main() {
  const Scene scene = make_demo_scene();
  const int W = 48, H = 32, SPP = 8;
  std::string err;

  std::vector<float> base, s2, s4;
  RenderStats st_base, st2, st4;
  ok(render_scale(scene, W, H, SPP, 1, &base, &st_base, &err), "scale 1 render");
  ok(err.empty(), "scale 1 error empty");
  ok(render_scale(scene, W, H, SPP, 2, &s2, &st2, &err), "scale 2 render");
  ok(err.empty(), "scale 2 error empty");
  ok(render_scale(scene, W, H, SPP, 4, &s4, &st4, &err), "scale 4 render");
  ok(err.empty(), "scale 4 error empty");

  // Default (film_scale omitted) is the historical path and must stay
  // bit-identical.
  {
    RenderOptions opt;
    opt.spp = SPP;
    opt.resolution_over = std::to_string(W) + "x" + std::to_string(H);
    std::vector<float> again;
    RenderStats st;
    ok(render_core(scene, opt, &again, &st, &err), "default render");
    ok(again.size() == base.size(), "default size matches scale 1");
    ok(std::memcmp(again.data(), base.data(),
                   base.size() * sizeof(float)) == 0,
       "scale 1 is bit-identical to the historical default");
    ok(st.film_scale == 1 && st.internal_width == W && st.internal_height == H,
       "default stats report the output extent");
  }

  // Output extent and stats contract.
  ok(base.size() == size_t(W) * H * 3, "scale 1 output extent");
  ok(s2.size() == size_t(W) * H * 3, "scale 2 resolves to output extent");
  ok(s4.size() == size_t(W) * H * 3, "scale 4 resolves to output extent");
  ok(st2.width == W && st2.height == H, "scale 2 stats keep output extent");
  ok(st2.internal_width == W * 2 && st2.internal_height == H * 2,
     "scale 2 stats report internal extent");
  ok(st4.internal_width == W * 4 && st4.internal_height == H * 4,
     "scale 4 stats report internal extent");
  ok(st2.film_scale == 2 && st4.film_scale == 4, "stats report film_scale");
  // F6: the film/output split is one named accessor, not ad-hoc math at every
  // caller. It also covers a default/empty stats object by falling back to the
  // output extent instead of reporting 0x0.
  {
    const FilmExtent e1 = st_base.internalFilmResolution();
    const FilmExtent e2 = st2.internalFilmResolution();
    const FilmExtent e4 = st4.internalFilmResolution();
    ok(e1.width == W && e1.height == H, "F6 accessor reports scale-1 film");
    ok(e2.width == W * 2 && e2.height == H * 2,
       "F6 accessor reports scale-2 film");
    ok(e4.width == W * 4 && e4.height == H * 4,
       "F6 accessor reports scale-4 film");
    const FilmExtent empty = RenderStats{}.internalFilmResolution();
    ok(empty.width == 0 && empty.height == 0,
       "F6 accessor falls back to the empty output extent");
  }
  ok(st2.samples == st_base.samples * 4,
     "scale 2 traces four internal paths per output pixel");
  ok(st4.samples == st_base.samples * 16,
     "scale 4 traces sixteen internal paths per output pixel");
  ok(st2.completed_samples == SPP && st4.completed_samples == SPP,
     "spp remains the per-internal-pixel budget");
  ok(st2.sample_counts.empty() && st4.sample_counts.empty(),
     "fixed renders leave sample_counts empty");

  // The scene is the same; only the sampling grid changes. A box-resolved 2×2
  // film is the same image modulo AA, not a different exposure or framing.
  const double d2 = mean_abs(base, s2);
  const double d4 = mean_abs(base, s4);
  std::printf("film-scale: scale2 mean-abs=%.6f scale4 mean-abs=%.6f\n", d2,
              d4);
  ok(d2 < 0.06, "scale 2 resolves to the same image modulo AA");
  ok(d4 < 0.08, "scale 4 resolves to the same image modulo AA");

  // AOVs are resolved at the internal extent and box-downsampled to the output
  // extent. The caller's buffers must stay W×H.
  {
    std::vector<float> image;
    RenderStats st;
    AovBuffers aovs;
    ok(render_scale(scene, W, H, SPP, 2, &image, &st, &err, &aovs),
       "scale 2 AOV render");
    ok(err.empty(), "scale 2 AOV error empty");
    ok(aovs.width == W && aovs.height == H, "AOVs keep the output extent");
    ok(aovs.mask == kAovBitAll, "AOV mask recorded");
    ok(aovs.normal.size() == size_t(W) * H * 3, "normal AOV extent");
    ok(aovs.depth.size() == size_t(W) * H, "depth AOV extent");
    ok(aovs.material.size() == size_t(W) * H, "material AOV extent");
    ok(aovs.albedo.size() == size_t(W) * H * 3, "albedo AOV extent");
    ok(aovs.noise.size() == size_t(W) * H, "noise AOV extent");
    bool finite = true, unit_normal = true, nonnegative_noise = true;
    for (size_t i = 0; i < aovs.normal.size(); i += 3) {
      const double x = aovs.normal[i + 0];
      const double y = aovs.normal[i + 1];
      const double z = aovs.normal[i + 2];
      if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        finite = false;
      const double len = std::sqrt(x * x + y * y + z * z);
      if (len > 1e-6 && std::fabs(len - 1.0) > 1e-3) unit_normal = false;
    }
    for (float n : aovs.noise) {
      if (!std::isfinite(n) || n < 0.0f) nonnegative_noise = false;
    }
    ok(finite, "downsampled AOVs are finite");
    ok(unit_normal, "downsampled normals stay unit length");
    ok(nonnegative_noise, "downsampled noise stays non-negative");
  }

  // Invalid multipliers are named errors, never a silent fallback.
  for (int bad : {0, 3, 5}) {
    std::vector<float> image;
    RenderStats st;
    std::string bad_err;
    ok(!render_scale(scene, W, H, SPP, bad, &image, &st, &bad_err),
       "invalid film_scale is rejected");
    ok(bad_err.find("film_scale") != std::string::npos,
       "invalid film_scale names the knob");
  }

  // Canonical F3 gate (opt-in because it is the full 640×360/16 spp target).
  // The default smoke case above is the fast proxy; this is the exact row the
  // design page names and is what the bench artifact records.
  if (std::getenv("TETOPATH_FILM_SCALE_BASELINE")) {
    const int BW = 640, BH = 360, BSPP = 16;
    std::vector<float> b1, b2;
    RenderStats bst1, bst2;
    ok(render_scale(scene, BW, BH, BSPP, 1, &b1, &bst1, &err),
       "baseline scale 1 render");
    ok(render_scale(scene, BW, BH, BSPP, 2, &b2, &bst2, &err),
       "baseline scale 2 render");
    ok(b1.size() == size_t(BW) * BH * 3 && b2.size() == b1.size(),
       "baseline output extent");
    const double d = mean_abs(b1, b2);
    std::printf("film-scale-baseline: 640x360/16 scale2 mean-abs=%.6f\n", d);
    ok(d < 0.06, "baseline 2x2 resolves to the same image modulo AA");
  }

  // Direct helper check: a 2×2 internal block averages to one output pixel and
  // material stays categorical.
  {
    AovBuffers src, dst;
    init_aov_buffers(&src, 2, 2, kAovBitNormal | kAovBitDepth | kAovBitMaterial |
                                      kAovBitAlbedo | kAovBitNoise);
    init_aov_buffers(&dst, 1, 1, src.mask);
    for (size_t i = 0; i < 4; ++i) {
      src.depth[i] = float(i + 1);
      src.material[i] = float(10 + i);
      src.noise[i] = float(i) * 0.1f;
      src.normal[i * 3 + 0] = 0.0f;
      src.normal[i * 3 + 1] = 0.0f;
      src.normal[i * 3 + 2] = 1.0f;
      src.albedo[i * 3 + 0] = float(i);
      src.albedo[i * 3 + 1] = 1.0f;
      src.albedo[i * 3 + 2] = 2.0f;
    }
    ok(downsample_aovs(src, &dst), "downsample helper accepts 2×2 -> 1×1");
    ok(std::fabs(dst.depth[0] - 2.5f) < 1e-6f, "depth is averaged");
    ok(dst.material[0] == 10.0f, "material takes the top-left categorical");
    ok(std::fabs(dst.normal[2] - 1.0f) < 1e-6f, "normal is renormalized");
    ok(std::fabs(dst.albedo[0] - 1.5f) < 1e-6f, "albedo is averaged");
    ok(std::fabs(dst.noise[0] - 0.15f) < 1e-6f, "noise is averaged");
  }

  std::printf("film_scale_smoke: PASS (%d checks)\n", checks);
  return 0;
}
