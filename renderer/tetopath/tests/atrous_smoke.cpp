// tetopath — à-trous denoiser oracle smoke (docs/design/37 §9, arm E1).
//
// Synthetic deterministic scenes only: no Metal, no OIDN, no renderer. The
// gates here are the filter-level gates of design/37 §9 a CPU oracle can
// satisfy without the render harness (the sweep and reference-scene gates
// stay with the renderer-side slices):
//
//   identity      strength 0 leaves the post output untouched
//   variance      flat speckle loses >= 50% of its luminance variance, with
//                 and without the variance guide
//   edges         a step edge keeps most of its gap while flat regions
//                 denoise; background pixels byte-equal the raw film
//   blend         post-level blend is monotone between the endpoints
//   determinism   two runs are byte-identical
//   named errors  prefilter_guides and non-finite input fail with the
//                 documented messages
//   status        the variance label says rel-stderr with the guide, local
//                 without it
//
// Usage:
//   build/atrous_smoke
//
// Environment knob (rescales the speckle; gates are proportional):
//   ATROUS_SMOKE_AMPLITUDE=0.06
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "tetopath/atrous.h"
#include "tetopath/post.h"

using namespace tetopath;

namespace {

constexpr int kWidth = 96;
constexpr int kHeight = 72;

uint32_t g_lcg = 7;

double rnd() {
  g_lcg = g_lcg * 1664525u + 1013904223u;
  return double(g_lcg >> 8) / double(1u << 24);
}

// Cheap pseudo-gaussian from three uniforms; deterministic per seed.
double noise3() { return (rnd() + rnd() + rnd()) - 1.5; }

struct Image {
  int w = 0;
  int h = 0;
  std::vector<float> rgb;  // w*h*3

  void alloc(int width, int height, float r, float g, float b) {
    w = width;
    h = height;
    rgb.assign(size_t(width) * size_t(height) * 3, 0.0f);
    for (size_t i = 0; i < rgb.size(); i += 3) {
      rgb[i + 0] = r;
      rgb[i + 1] = g;
      rgb[i + 2] = b;
    }
  }
  size_t count() const { return size_t(w) * size_t(h); }
};

bool all_finite(const std::vector<float>& v) {
  for (float x : v) {
    if (!std::isfinite(x)) return false;
  }
  return true;
}

double lum(const std::vector<float>& rgb, size_t i3) {
  return 0.25 * double(rgb[i3]) + 0.5 * double(rgb[i3 + 1]) +
         0.25 * double(rgb[i3 + 2]);
}

double variance_of(const std::vector<float>& rgb) {
  double mean = 0.0;
  const size_t n = rgb.size() / 3;
  for (size_t i = 0; i < rgb.size(); i += 3) mean += lum(rgb, i);
  mean /= double(n);
  double v = 0.0;
  for (size_t i = 0; i < rgb.size(); i += 3) {
    const double d = lum(rgb, i) - mean;
    v += d * d;
  }
  return v / double(n);
}

// A flat target colour plus deterministic speckle. With the guides path, a
// variance guide of constant relative standard error feeds the rel-stderr
// label path.
Image flat_speckle(double amplitude, bool with_guides, AtrousGuides* guides,
                   std::vector<float>* variance_storage) {
  Image img;
  img.alloc(kWidth, kHeight, 0.5f, 0.4f, 0.35f);
  for (size_t p = 0; p < img.count(); ++p) {
    const double n = amplitude * noise3();
    for (int c = 0; c < 3; ++c) {
      img.rgb[p * 3 + c] = float(std::max(0.0, double(img.rgb[p * 3 + c]) + n));
    }
  }
  if (with_guides) {
    variance_storage->assign(img.count(), 0.4f);
    guides->variance = variance_storage->data();
  }
  guides->width = kWidth;
  guides->height = kHeight;
  return img;
}

}  // namespace

int main() {
  const int amplitude = [] {
    const char* e = std::getenv("ATROUS_SMOKE_AMPLITUDE");
    return e ? int(std::atoi(e)) : 6;  // amplitude in 1/100 units
  }();
  const double amp = double(amplitude) / 100.0;

  int checks = 0;
  const auto ok = [&](bool condition, const char* what) {
    ++checks;
    if (!condition) {
      std::printf("FAIL %d: %s\n", checks, what);
      std::exit(1);
    }
  };

  // ── variance: flat speckle, with and without the variance guide ──────────
  AtrousSettings settings;  // design/37 §8 defaults: 5 scales
  double raw_var[2];
  double den_var[2];
  std::string variance_label[2];
  Image raws[2];
  Image dens[2];
  std::vector<float> variance_storage;
  for (int pass = 0; pass < 2; ++pass) {
    g_lcg = 7u + uint32_t(pass) * 7919u;  // different speckle per pass
    AtrousGuides guides;
    raws[pass] = flat_speckle(amp, pass == 1, &guides, &variance_storage);
    dens[pass].alloc(kWidth, kHeight, 0.0f, 0.0f, 0.0f);
    AtrousWorkspace ws;
    AtrousStatus st;
    std::string err;
    ok(atrous_apply(raws[pass].rgb.data(), guides, settings,
                    dens[pass].rgb.data(), &ws, &st, &err),
       pass == 0 ? "filter runs without guides"
                 : "filter runs with the variance guide");
    ok(all_finite(dens[pass].rgb), "denoised flat speckle is finite");
    ok(st.scales == 5, "status reports the five scales");
    raw_var[pass] = variance_of(raws[pass].rgb);
    den_var[pass] = variance_of(dens[pass].rgb);
    variance_label[pass] = st.variance;
  }
  ok(raw_var[0] > 0.0, "flat speckle has nonzero raw variance");
  ok(den_var[0] <= 0.5 * raw_var[0],
     "flat speckle variance drops >= 50% (local noise estimate)");
  ok(den_var[1] <= 0.5 * raw_var[1],
     "flat speckle variance drops >= 50% (rel-stderr guide)");
  ok(variance_label[0] == "local", "no guide status says local");
  ok(variance_label[1] == "rel-stderr",
     "variance guide status says rel-stderr");
  const double ratio_local = den_var[0] / raw_var[0];
  const double ratio_guide = den_var[1] / raw_var[1];

  // ── edges + background ───────────────────────────────────────────────────
  // Vertical step edge at x = w/2 (dim left, bright right), albedo + depth +
  // material guides following the split, top-right quadrant background
  // (depth 0). Background pixels must byte-equal the raw film.
  Image edge_raw;
  edge_raw.alloc(kWidth, kHeight, 0.0f, 0.0f, 0.0f);
  std::vector<float> albedo(edge_raw.count() * 3);
  std::vector<float> depth(edge_raw.count(), 1.0f);
  std::vector<float> material(edge_raw.count(), 0.0f);
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const size_t p = size_t(y) * kWidth + size_t(x);
      const bool left = x < kWidth / 2;
      const bool bg = x >= kWidth / 2 && y < kHeight / 4;
      const double base = left ? 0.20 : 0.65;  // flat per side; variance is
                                               // all speckle, not texture
      if (bg) {
        depth[p] = 0.0f;
        material[p] = -1.0f;
        for (int c = 0; c < 3; ++c) albedo[p * 3 + c] = 0.0f;
      } else {
        for (int c = 0; c < 3; ++c) {
          albedo[p * 3 + c] = float(base * (0.8 + 0.15 * c));
          edge_raw.rgb[p * 3 + c] =
              float(std::max(0.0, base * (0.8 + 0.15 * c) + amp * noise3()));
        }
      }
    }
  }
  Image edge_den;
  edge_den.alloc(kWidth, kHeight, 0.0f, 0.0f, 0.0f);
  int background_reported = 0;
  {
    AtrousGuides guides;
    guides.width = kWidth;
    guides.height = kHeight;
    guides.depth = depth.data();
    guides.material = material.data();
    guides.albedo = albedo.data();
    AtrousWorkspace ws;
    AtrousStatus st;
    std::string err;
    ok(atrous_apply(edge_raw.rgb.data(), guides, settings, edge_den.rgb.data(),
                    &ws, &st, &err),
       "filter runs on the edge scene");
    background_reported = st.background;
  }
  ok(background_reported == (kWidth / 2) * (kHeight / 4),
     "status counts the background pixels");
  bool bg_equal = true;
  for (int y = 0; y < kHeight / 4; ++y) {
    for (int x = kWidth / 2; x < kWidth; ++x) {
      const size_t i3 = (size_t(y) * kWidth + size_t(x)) * 3;
      if (edge_den.rgb[i3] != edge_raw.rgb[i3] ||
          edge_den.rgb[i3 + 1] != edge_raw.rgb[i3 + 1] ||
          edge_den.rgb[i3 + 2] != edge_raw.rgb[i3 + 2]) {
        bg_equal = false;
      }
    }
  }
  ok(bg_equal, "background pixels byte-equal the raw film");
  // Edge-side variance drops while the step gap mostly survives. Sides are
  // measured excluding the edge-adjacent columns and the background rows.
  const auto side_mean = [&](const Image& img, bool left_side) {
    double sum = 0.0;
    int n = 0;
    for (int y = kHeight / 4; y < kHeight; ++y) {
      for (int x = left_side ? kWidth / 4 : kWidth / 2 + 2;
           x < (left_side ? kWidth / 2 - 2 : kWidth - kWidth / 4); ++x) {
        sum += lum(img.rgb, (size_t(y) * kWidth + size_t(x)) * 3);
        ++n;
      }
    }
    return sum / double(n ? n : 1);
  };
  const auto side_var = [&](const Image& img, bool left_side) {
    std::vector<double> v;
    for (int y = kHeight / 4; y < kHeight; ++y) {
      for (int x = left_side ? kWidth / 4 : kWidth / 2 + 2;
           x < (left_side ? kWidth / 2 - 2 : kWidth - kWidth / 4); ++x) {
        v.push_back(lum(img.rgb, (size_t(y) * kWidth + size_t(x)) * 3));
      }
    }
    double mean = 0.0;
    for (double x : v) mean += x;
    mean /= double(v.size());
    double var = 0.0;
    for (double x : v) var += (x - mean) * (x - mean);
    return var / double(v.size());
  };
  const double gap_raw = side_mean(edge_raw, false) - side_mean(edge_raw, true);
  const double gap_den = side_mean(edge_den, false) - side_mean(edge_den, true);
  ok(gap_den >= 0.8 * gap_raw, "step-edge gap survives the filter");
  ok(side_var(edge_den, true) <= 0.5 * side_var(edge_raw, true),
     "left-of-edge variance drops");
  ok(side_var(edge_den, false) <= 0.5 * side_var(edge_raw, false),
     "right-of-edge variance drops");

  // ── determinism ──────────────────────────────────────────────────────────
  Image again;
  again.alloc(kWidth, kHeight, 0.0f, 0.0f, 0.0f);
  {
    AtrousGuides guides;
    guides.width = kWidth;
    guides.height = kHeight;
    guides.depth = depth.data();
    guides.material = material.data();
    guides.albedo = albedo.data();
    AtrousWorkspace ws;
    AtrousStatus st;
    std::string err;
    ok(atrous_apply(edge_raw.rgb.data(), guides, settings, again.rgb.data(),
                    &ws, &st, &err),
       "second run completes");
  }
  ok(again.rgb == edge_den.rgb, "two runs are byte-identical");

  // ── named errors ─────────────────────────────────────────────────────────
  AtrousGuides plain_guides;
  plain_guides.width = kWidth;
  plain_guides.height = kHeight;
  {
    AtrousSettings bad = settings;
    bad.prefilter_guides = true;
    AtrousWorkspace ws;
    AtrousStatus st;
    std::vector<float> out_buf(kWidth * kHeight * 3);
    std::string err;
    ok(!atrous_apply(edge_raw.rgb.data(), plain_guides, bad, out_buf.data(),
                     &ws, &st, &err),
       "prefilter_guides is rejected");
    ok(err == "atrous: guide prefilter is not implemented in v1",
       "prefilter error is the documented message");
  }
  {
    Image bad_raw = raws[0];
    bad_raw.rgb[137 * 3 + 1] = std::nanf("");
    AtrousWorkspace ws;
    AtrousStatus st;
    std::vector<float> out_buf(kWidth * kHeight * 3);
    std::string err;
    ok(!atrous_apply(bad_raw.rgb.data(), plain_guides, settings,
                     out_buf.data(), &ws, &st, &err),
       "non-finite input is rejected");
    ok(err == "atrous: non-finite or negative input",
       "non-finite error is the documented message");
  }

  // ── post routing: method=atrous, blend endpoints and monotonicity ───────
  PostSettings post_off;
  PostSettings post_atrous_off = post_off;
  post_atrous_off.denoise = true;
  post_atrous_off.denoise_method = "atrous";
  post_atrous_off.denoise_strength = 0.0;
  PostSettings post_atrous_half = post_atrous_off;
  post_atrous_half.denoise_strength = 0.5;
  PostSettings post_atrous_full = post_atrous_off;
  post_atrous_full.denoise_strength = 1.0;

  std::vector<float> out_base(kWidth * kHeight * 3);
  std::vector<float> out_zero(kWidth * kHeight * 3);
  std::vector<float> out_half(kWidth * kHeight * 3);
  std::vector<float> out_full(kWidth * kHeight * 3);
  PostWorkspace ws;
  apply_post_float(raws[0].rgb.data(), kWidth, kHeight, post_off,
                   out_base.data(), &ws);
  apply_post_float(raws[0].rgb.data(), kWidth, kHeight, post_atrous_off,
                   out_zero.data(), &ws);
  apply_post_float(raws[0].rgb.data(), kWidth, kHeight, post_atrous_half,
                   out_half.data(), &ws);
  apply_post_float(raws[0].rgb.data(), kWidth, kHeight, post_atrous_full,
                   out_full.data(), &ws);
  ok(out_zero == out_base,
     "atrous at strength 0 is byte-identical to denoise off");
  ok(ws.denoise_status.rfind("atrous cpu (", 0) == 0,
     "atrous status line uses the documented format");
  // Guided post call (docs/design/37 §4.2/§4.3): same-extent guide planes
  // must be consumed by the display filter and named in the status line. A
  // mismatched set stays luminance-only instead of scaling the guides.
  {
    std::vector<float> depth_storage(size_t(kWidth) * size_t(kHeight), 1.0f);
    AtrousGuides post_guides;
    post_guides.width = kWidth;
    post_guides.height = kHeight;
    post_guides.depth = depth_storage.data();
    std::vector<float> out_guided(kWidth * kHeight * 3);
    PostWorkspace guided_ws;
    apply_post_float(raws[0].rgb.data(), kWidth, kHeight, post_atrous_full,
                     &post_guides, out_guided.data(), &guided_ws);
    ok(guided_ws.denoise_status.find("guided") != std::string::npos,
       "guided post call reports guided status for matching guides");

    PostWorkspace plain_ws;
    std::vector<float> out_plain(kWidth * kHeight * 3);
    apply_post_float(raws[0].rgb.data(), kWidth, kHeight, post_atrous_full,
                     out_plain.data(), &plain_ws);
    ok(plain_ws.denoise_status.find("guided") == std::string::npos,
       "unguided post call keeps the luminance-only status");

    PostWorkspace mismatch_ws;
    AtrousGuides wrong_extent = post_guides;
    wrong_extent.width = kWidth - 1;
    std::vector<float> out_mismatch(kWidth * kHeight * 3);
    apply_post_float(raws[0].rgb.data(), kWidth, kHeight, post_atrous_full,
                     &wrong_extent, out_mismatch.data(), &mismatch_ws);
    ok(mismatch_ws.denoise_status.find("guided") == std::string::npos,
       "mismatched guide extent stays luminance-only");
  }
  // Monotone blend: per channel, half strength sits between the endpoints.
  bool monotone = true;
  for (size_t i = 0; i < out_half.size(); ++i) {
    const double lo = std::min(double(out_zero[i]), double(out_full[i]));
    const double hi = std::max(double(out_zero[i]), double(out_full[i]));
    if (double(out_half[i]) < lo - 1e-6 || double(out_half[i]) > hi + 1e-6) {
      monotone = false;
      break;
    }
  }
  ok(monotone, "blend is monotone between the endpoints");

  std::printf(
      "atrous_smoke: %d checks passed\n"
      "  variance ratio local %.4f rel-stderr %.4f\n"
      "  edge gap raw %.4f denoised %.4f | status: %s\n",
      checks, ratio_local, ratio_guide, gap_raw, gap_den,
      ws.denoise_status.c_str());
  return 0;
}
