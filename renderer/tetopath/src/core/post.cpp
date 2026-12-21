// tetopath — Phase 4 post stack: HDR linear → layers → display → quantize.
//
// The stack order is a recorded decision (docs/design/05-kernel-post.md):
// Denoise → HotPixels → Clamp → Blur → Bloom → LensFlare → Glare
// → ChromaAberration → Vignette → Sharpen → WhiteBalance → Curve → Lut → Fog
// → tonemap → Dither. PF0 (design/64) moved CA after the energy family to
// match the decomp-verified device chain; PF7 puts Vignette in the CA-adjacent
// slot. PC1 (design/14 §5) adds the imager's spatial filters; PC2 adds the
// grading layers, PC3 the `.cube` LUT, and PC4 the depth-aware fog. Each layer
// is identity when its item is absent or disabled, so the default pipeline is
// exactly exposure + display + quantize.
#include "tetopath/post.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

#include "tetopath/denoise.h"

namespace tetopath {

namespace {

bool read_range(const Scene& scene, const Item& item, const std::string& channel,
                double def, double lo, double hi, double* out, std::string* err) {
  const double v = scene.eval_float(item, channel, def);
  if (!(v >= lo && v <= hi)) {
    if (err) {
      *err = "post layer '" + item.name + "." + channel + "': expected " +
             std::to_string(lo) + ".." + std::to_string(hi);
    }
    return false;
  }
  *out = v;
  return true;
}

bool read_positive(const Scene& scene, const Item& item, const std::string& channel,
                   double def, double* out, std::string* err) {
  const double v = scene.eval_float(item, channel, def);
  if (!(v > 0.0)) {
    if (err) *err = "post layer '" + item.name + "." + channel + "': expected a positive value";
    return false;
  }
  *out = v;
  return true;
}

std::string canonical_display(const std::string& name) {
  std::string lower;
  lower.reserve(name.size());
  for (char c : name) lower.push_back(char(std::tolower(static_cast<unsigned char>(c))));
  if (lower == "linear") return "Linear";
  if (lower == "srgb") return "sRGB";
  if (lower == "aces") return "ACES";
  if (lower == "srgb709") return "sRGB709";
  if (lower == "filmic") return "Filmic";
  if (lower == "agx") return "AgX";
  return {};
}

double luminance(double r, double g, double b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; }

// PC8 HSL walk for the hue curve (textbook formulas, ours). The layer
// works on linear HDR, so the pixel is normalised by its channel maximum
// first: hue and saturation are scale-free, the shift preserves both and
// the maximum, and the result scales back. Achromatic pixels (chroma 0)
// report hue 0 and round-trip unchanged at any shift.
struct Hsl {
  double h = 0.0;  // degrees [0, 360)
  double s = 0.0;  // [0, 1]
  double l = 0.0;  // [0, 1] of the normalised pixel
};

Hsl rgb_to_hsl(double r, double g, double b) {
  const double mx = std::max(r, std::max(g, b));
  const double mn = std::min(r, std::min(g, b));
  Hsl out;
  if (!(mx > 0.0)) return out;
  const double rn = r / mx, gn = g / mx, bn = b / mx;
  const double mxn = 1.0, mnn = mn / mx;
  out.l = (mxn + mnn) * 0.5;
  const double chroma = mxn - mnn;
  if (!(chroma > 0.0)) return out;
  const double denom = 1.0 - std::fabs(2.0 * out.l - 1.0);
  out.s = denom > 0.0 ? chroma / denom : 0.0;
  if (mxn == rn) {
    out.h = 60.0 * std::fmod((gn - bn) / chroma, 6.0);
  } else if (mxn == gn) {
    out.h = 60.0 * ((bn - rn) / chroma + 2.0);
  } else {
    out.h = 60.0 * ((rn - gn) / chroma + 4.0);
  }
  if (out.h < 0.0) out.h += 360.0;
  return out;
}

Vec3 hsl_to_rgb(const Hsl& hsl) {
  const double chroma = (1.0 - std::fabs(2.0 * hsl.l - 1.0)) * hsl.s;
  const double x = chroma * (1.0 - std::fabs(std::fmod(hsl.h / 60.0, 2.0) - 1.0));
  const double m = hsl.l - chroma * 0.5;
  double r = 0.0, g = 0.0, b = 0.0;
  if (hsl.h < 60.0) {
    r = chroma; g = x;
  } else if (hsl.h < 120.0) {
    r = x; g = chroma;
  } else if (hsl.h < 180.0) {
    g = chroma; b = x;
  } else if (hsl.h < 240.0) {
    g = x; b = chroma;
  } else if (hsl.h < 300.0) {
    r = x; b = chroma;
  } else {
    r = chroma; b = x;
  }
  return {r + m, g + m, b + m};
}

double hue_degrees(double r, double g, double b) {
  return rgb_to_hsl(r, g, b).h;
}

// PF2 hue step: one sixth of the hue wheel per mip level (ours; design/63 §7
// leaves the per-mip step to teto).
constexpr double kBloomHueStep = 1.0 / 6.0;

// PF3 streak radius in level pixels. The mip halving supplies the ×2 growth,
// so a constant radius keeps the full-res streak length growing with the
// chain; 4 level pixels makes the ray visibly longer than the symmetric mip
// footprint (ours, design/64 PF3).
constexpr int kGlareStreakRadiusLevelPx = 8;

// Simple HSV hue -> RGB (public formula) used for the rainbow colorize pass.
void hue_rgb(double hue, double* rgb) {
  hue -= std::floor(hue);
  const double h = hue * 6.0;
  const int sector = int(std::floor(h)) % 6;
  const double f = h - std::floor(h);
  const double q = 1.0 - f;
  const double t = f;
  switch (sector) {
    case 0: rgb[0] = 1; rgb[1] = t; rgb[2] = 0; break;
    case 1: rgb[0] = q; rgb[1] = 1; rgb[2] = 0; break;
    case 2: rgb[0] = 0; rgb[1] = 1; rgb[2] = t; break;
    case 3: rgb[0] = 0; rgb[1] = q; rgb[2] = 1; break;
    case 4: rgb[0] = t; rgb[1] = 0; rgb[2] = 1; break;
    default: rgb[0] = 1; rgb[1] = 0; rgb[2] = q; break;
  }
}

double bilinear(const std::vector<float>& img, int w, int h, double x, double y, int c) {
  x = std::max(0.0, std::min(double(w - 1), x));
  y = std::max(0.0, std::min(double(h - 1), y));
  const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
  const int x1 = std::min(w - 1, x0 + 1), y1 = std::min(h - 1, y0 + 1);
  const double fx = x - x0, fy = y - y0;
  const double a = img[(size_t(y0) * w + x0) * 3 + c];
  const double b = img[(size_t(y0) * w + x1) * 3 + c];
  const double d = img[(size_t(y1) * w + x0) * 3 + c];
  const double e = img[(size_t(y1) * w + x1) * 3 + c];
  return (a + (b - a) * fx) + ((d + (e - d) * fx) - (a + (b - a) * fx)) * fy;
}

void bilateral_layer(const std::vector<float>& src, std::vector<float>* dst,
                     int w, int h, double strength) {
  const double sigma = 0.02 + 0.35 * strength;
  dst->resize(src.size());
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t(y) * w + x) * 3;
      const double center_lum = luminance(src[i], src[i + 1], src[i + 2]);
      for (int c = 0; c < 3; ++c) {
        double sum = 0, weight_sum = 0;
        for (int dy = -1; dy <= 1; ++dy) {
          const int yy = std::max(0, std::min(h - 1, y + dy));
          for (int dx = -1; dx <= 1; ++dx) {
            const int xx = std::max(0, std::min(w - 1, x + dx));
            const size_t j = (size_t(yy) * w + xx) * 3;
            const double neighbor_lum = luminance(src[j], src[j + 1], src[j + 2]);
            const double d = (neighbor_lum - center_lum) / sigma;
            const double weight = 1.0 / (1.0 + d * d);
            sum += src[j + c] * weight;
            weight_sum += weight;
          }
        }
        (*dst)[i + c] = weight_sum > 0 ? float(sum / weight_sum) : src[i + c];
      }
    }
  }
}

void denoise_layer(PostWorkspace* ws, int w, int h, const PostSettings& s,
                   const AtrousGuides* guide_planes) {
  std::vector<float>& img = ws->work;
  if (!s.denoise) {
    ws->denoise_status = "off";
    return;
  }
  if (s.denoise_method == "metalfx") {
    // The MetalFX temporal denoiser runs on the raw film in the supervisor
    // (it owns the history and the guide planes); by the time the film gets
    // here it is already denoised. Nothing left to blend; `blend` would mix
    // the denoised film with itself.
    ws->denoise_status = "metalfx";
    return;
  }
  const double blend = std::max(0.0, std::min(1.0, s.denoise_strength));
  if (blend <= 0.0) {
    ws->denoise_status = "off (strength 0)";
    return;
  }

  ws->scratch.assign(img.begin(), img.end());
  const std::vector<float>& raw = ws->scratch;
  ws->denoise_out.resize(img.size());

  // F5 guide policy: "off" forces the color-only A/B arm even when the
  // supervisor resolved guide planes. "auto" keeps the historical behavior.
  const bool want_guides = s.denoise_guides != "off";
  if (s.denoise_method == "atrous") {
    // Clean-room guided à-trous CPU oracle (design/37 §5, arm E1). The
    // supervisor supplies same-extent guide planes when this publish has a
    // resolved AOV set; a null/mismatched set keeps the luminance-only path.
    // Guides are edge signals only, never a divisor (design/37 §4.2).
    AtrousGuides guides;
    guides.width = w;
    guides.height = h;
    bool guided = false;
    if (want_guides && guide_planes && guide_planes->width == w &&
        guide_planes->height == h) {
      guides = *guide_planes;
      guides.width = w;
      guides.height = h;
      guided = guides.normal || guides.depth || guides.material ||
               guides.albedo || guides.variance;
    }
    AtrousSettings atrous_settings;  // design/37 §8 defaults
    AtrousStatus atrous_status;
    std::string atrous_error;
    const bool filtered = atrous_apply(
        raw.data(), guides, atrous_settings, ws->denoise_out.data(),
        &ws->atrous, &atrous_status, &atrous_error);
    if (!filtered) {
      bilateral_layer(raw, &ws->denoise_out, w, h, blend);
      ws->denoise_status = "atrous failed: " + atrous_error;
    } else {
      char ms_buf[32];
      std::snprintf(ms_buf, sizeof(ms_buf), "%.1f ms", atrous_status.ms);
      // "auto" with missing guides keeps the historical bare label; only an
      // explicit policy choice names the color-only / unavailable arm.
      const char* guide_label =
          guided ? "guided, "
                 : (s.denoise_guides == "off"
                        ? "color-only, "
                        : (s.denoise_guides == "on" ? "guides unavailable, "
                                                    : ""));
      ws->denoise_status = std::string("atrous cpu (") + guide_label +
                           atrous_status.variance + ") " + ms_buf;
    }
  } else {
    DenoiseSettings settings;
    settings.quality = s.denoise_quality;
    settings.device = s.denoise_device;
    // OIDN's RT filter takes the clean albedo/normal pair as feature inputs.
    // The supervisor requests those AOVs and resolves them per publish when a
    // guided backend is active; a null or differently sized set falls back to
    // the color-only filter. Both sides are passed together because
    // denoise_apply ignores a lone guide.
    const bool guide_extent =
        want_guides && guide_planes && guide_planes->width == w &&
        guide_planes->height == h;
    const float* albedo = guide_extent ? guide_planes->albedo : nullptr;
    const float* normal = guide_extent ? guide_planes->normal : nullptr;
    std::string status;
    std::string error;
    const bool filtered = denoise_apply(
        raw.data(), w, h, albedo, normal, settings, ws->denoise_out.data(),
        &status, &error);
    if (!filtered) {
      bilateral_layer(raw, &ws->denoise_out, w, h, blend);
      ws->denoise_status = "bilateral fallback: " + error;
    } else {
      // `denoise_apply` appends "+guides" only when it actually consumed the
      // feature pair. An explicit policy still names the other arm; "auto"
      // stays byte-identical to the historical label.
      if (s.denoise_guides == "off" &&
          status.find("+guides") == std::string::npos) {
        status += " color-only";
      } else if (s.denoise_guides == "on" &&
                 status.find("+guides") == std::string::npos) {
        status += " (guides unavailable)";
      }
      ws->denoise_status = "oidn " + status;
    }
  }

  const double keep = 1.0 - blend;
  for (size_t i = 0; i < img.size(); ++i) {
    img[i] = float(double(raw[i]) * keep + double(ws->denoise_out[i]) * blend);
  }
}

void hot_pixel_layer(std::vector<float>* img, std::vector<float>* scratch, int w,
                     int h, double threshold) {
  if (threshold <= 0.0) return;
  scratch->resize(img->size());
  std::copy(img->begin(), img->end(), scratch->begin());
  const std::vector<float>& src = *scratch;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t(y) * w + x) * 3;
      for (int c = 0; c < 3; ++c) {
        float vals[8];
        int n = 0;
        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            if (!dx && !dy) continue;
            const int xx = std::max(0, std::min(w - 1, x + dx));
            const int yy = std::max(0, std::min(h - 1, y + dy));
            vals[n++] = src[(size_t(yy) * w + xx) * 3 + c];
          }
        }
        std::sort(vals, vals + n);
        const double median = 0.5 * (double(vals[3]) + double(vals[4]));
        if (double(src[i + c]) > median * threshold) (*img)[i + c] = float(median);
      }
    }
  }
}

void clamp_layer(std::vector<float>* img, double max_value) {
  if (max_value <= 0.0) return;
  for (float& v : *img) v = float(std::max(0.0, std::min(max_value, double(v))));
}

// Shared per-pixel part of the Warp RGB offset: the gradient direction
// (unit vector) and the distance a channel with weight 1 moves. The layer
// computes this once per pixel and scales it by each channel's weight, so
// the three channels do not repeat sqrt/atan2/cos/sin.
bool warp_rgb_base_offset(double grad_x, double grad_y, double amount,
                          double direction_deg, double extent_px,
                          double* ux, double* uy, double* dist) {
  if (!ux || !uy || !dist) return false;
  *ux = 0.0;
  *uy = 0.0;
  *dist = 0.0;
  if (!std::isfinite(grad_x) || !std::isfinite(grad_y) ||
      !std::isfinite(amount) || !std::isfinite(direction_deg) ||
      !std::isfinite(extent_px) || !(extent_px > 0.0)) {
    return false;
  }
  const double clamped_amount = std::max(0.0, std::min(1.0, amount));
  if (!(clamped_amount > 0.0)) return false;
  const double magnitude = std::sqrt(grad_x * grad_x + grad_y * grad_y);
  if (!(magnitude > 0.0)) return false;
  // Film-relative displacement (see post.h): magnitude * extent is the
  // luminance change across the whole film, so the same picture warps the
  // same fraction of the frame at any resolution.
  const double across = magnitude * extent_px;
  const double d = extent_px *
                   std::min(kWarpMaxDisplacementFrac,
                            kWarpGradientScaleFrac * across) *
                   clamped_amount;
  if (!(d > 0.0)) return false;
  const double pi = 3.14159265358979323846;
  const double angle = std::atan2(grad_y, grad_x) + direction_deg * pi / 180.0;
  *ux = std::cos(angle);
  *uy = std::sin(angle);
  *dist = d;
  return true;
}

double warp_rgb_clamped_weight(double weight) {
  if (!std::isfinite(weight)) return 0.0;
  return std::max(0.0, std::min(kWarpMaxChannelWeight, weight));
}

double warp_rgb_clamped_parameter(double value, double lo, double hi,
                                  double fallback) {
  if (!std::isfinite(value)) return fallback;
  return std::max(lo, std::min(hi, value));
}

// PFX-3 provisional Warp RGB. The displacement field is derived from the
// luminance gradient of the current linear film; `warp_luma` holds the
// (optionally box-smoothed) luminance plane. `scratch` becomes the unmodified
// RGB source, `spatial_tmp` supplies the two temporary luma planes, and the
// workspace reserves every buffer before this runs, so a steady-state publish
// allocates nothing here.
void warp_rgb_layer(std::vector<float>* img, PostWorkspace* ws, int w, int h,
                    const PostSettings& s) {
  if (!s.warp_rgb || !(s.warp_amount > 0.0) || w < 2 || h < 2) return;
  const double weights[3] = {warp_rgb_clamped_weight(s.warp_red),
                             warp_rgb_clamped_weight(s.warp_green),
                             warp_rgb_clamped_weight(s.warp_blue)};
  if (!(weights[0] > 0.0 || weights[1] > 0.0 || weights[2] > 0.0)) return;
  const size_t count = size_t(w) * size_t(h) * 3;
  const size_t pixels = size_t(w) * size_t(h);
  ws->scratch.resize(count);
  std::copy(img->begin(), img->begin() + std::ptrdiff_t(count), ws->scratch.begin());
  const std::vector<float>& src = ws->scratch;
  if (ws->warp_luma.size() != pixels) ws->warp_luma.resize(pixels);
  std::vector<float>& luma = ws->warp_luma;
  const int radius = s.warp_smoothing > 0.0
                         ? std::max(1, std::min(int(kWarpMaxSmoothingPx),
                                                int(std::lround(s.warp_smoothing))))
                         : 0;
  if (radius <= 0) {
    for (size_t p = 0; p < pixels; ++p) {
      luma[p] = float(luminance(double(src[p * 3]), double(src[p * 3 + 1]),
                                double(src[p * 3 + 2])));
    }
  } else {
    // raw luminance -> spatial_tmp[0..pixels), horizontal box ->
    // spatial_tmp[pixels..2*pixels), vertical box -> warp_luma.
    ws->spatial_tmp.resize(count);
    float* raw = ws->spatial_tmp.data();
    float* horiz = ws->spatial_tmp.data() + pixels;
    for (size_t p = 0; p < pixels; ++p) {
      raw[p] = float(luminance(double(src[p * 3]), double(src[p * 3 + 1]),
                               double(src[p * 3 + 2])));
    }
    const double taps = double(2 * radius + 1);
    for (int y = 0; y < h; ++y) {
      double sum = 0.0;
      for (int d = -radius; d <= radius; ++d) {
        const int xx = std::max(0, std::min(w - 1, d));
        sum += double(raw[size_t(y) * w + xx]);
      }
      for (int x = 0; x < w; ++x) {
        horiz[size_t(y) * w + x] = float(sum / taps);
        const int drop = std::max(0, std::min(w - 1, x - radius));
        const int add = std::max(0, std::min(w - 1, x + radius + 1));
        sum -= double(raw[size_t(y) * w + drop]);
        sum += double(raw[size_t(y) * w + add]);
      }
    }
    for (int x = 0; x < w; ++x) {
      double sum = 0.0;
      for (int d = -radius; d <= radius; ++d) {
        const int yy = std::max(0, std::min(h - 1, d));
        sum += double(horiz[size_t(yy) * w + x]);
      }
      for (int y = 0; y < h; ++y) {
        luma[size_t(y) * w + x] = float(sum / taps);
        const int drop = std::max(0, std::min(h - 1, y - radius));
        const int add = std::max(0, std::min(h - 1, y + radius + 1));
        sum -= double(horiz[size_t(drop) * w + x]);
        sum += double(horiz[size_t(add) * w + x]);
      }
    }
  }
  const WarpWrap wrap = s.warp_wrap;
  // Extra modifiers: malformed values fall back to neutral (no spread, no
  // ripple), so a hostile or non-finite setting cannot corrupt the field.
  const double channel_spread = warp_rgb_clamped_parameter(
      s.warp_channel_spread, -kWarpMaxChannelSpreadDegrees,
      kWarpMaxChannelSpreadDegrees, 0.0);
  const double channel_phase = warp_rgb_clamped_parameter(
      s.warp_channel_phase, 0.0, kWarpMaxChannelPhase, 0.0);
  const double ripple = warp_rgb_clamped_parameter(
      s.warp_ripple, 0.0, kWarpMaxRipple, 0.0);
  const double ripple_period = warp_rgb_clamped_parameter(
      s.warp_ripple_period, kWarpMinRipplePeriod, kWarpMaxRipplePeriod,
      kWarpDefaultRipplePeriod);
  const double ripple_phase = warp_rgb_clamped_parameter(
      s.warp_ripple_phase, 0.0, kWarpMaxRipplePhaseDegrees, 0.0);
  const double ripple_falloff = warp_rgb_clamped_parameter(
      s.warp_ripple_falloff, 0.0, kWarpMaxRippleFalloff, 0.0);
  const bool ripple_on = ripple > 0.0;
  const bool spread_on = channel_spread != 0.0;
  const double pi = 3.14159265358979323846;
  // The film's long side: the gradient reaches the offset helper in
  // film-relative units, so the warp does not fade as the film grows.
  const double extent_px = double(std::max(w, h));
  const double centre_x = (double(w) - 1.0) * 0.5;
  const double centre_y = (double(h) - 1.0) * 0.5;
  for (int y = 0; y < h; ++y) {
    const int ym = std::max(0, y - 1);
    const int yp = std::min(h - 1, y + 1);
    for (int x = 0; x < w; ++x) {
      const int xm = std::max(0, x - 1);
      const int xp = std::min(w - 1, x + 1);
      const double gx =
          0.5 * (double(luma[size_t(y) * w + xp]) -
                 double(luma[size_t(y) * w + xm]));
      const double gy =
          0.5 * (double(luma[size_t(yp) * w + x]) -
                 double(luma[size_t(ym) * w + x]));
      const size_t i = (size_t(y) * w + x) * 3;
      double ux = 0.0, uy = 0.0, base = 0.0;
      const bool has_field =
          warp_rgb_base_offset(gx, gy, s.warp_amount, s.warp_direction,
                               extent_px, &ux, &uy, &base);
      double ripple_factors[3] = {1.0, 1.0, 1.0};
      if (ripple_on && has_field) {
        const double rx = double(x) - centre_x;
        const double ry = double(y) - centre_y;
        const double radius_frac = std::sqrt(rx * rx + ry * ry) / extent_px;
        for (int c = 0; c < 3; ++c) {
          const double phase =
              ripple_phase + warp_rgb_channel_phase_deg(c, channel_phase);
          ripple_factors[c] = warp_rgb_ripple_factor(
              radius_frac, ripple, ripple_period, phase, ripple_falloff);
        }
      }
      for (int c = 0; c < 3; ++c) {
        if (!has_field || !(weights[c] > 0.0)) {
          (*img)[i + c] = src[i + c];
          continue;
        }
        double channel_ux = ux;
        double channel_uy = uy;
        if (spread_on) {
          const double radians =
              warp_rgb_channel_spread_deg(c, channel_spread) * pi / 180.0;
          const double cs = std::cos(radians);
          const double sn = std::sin(radians);
          channel_ux = ux * cs - uy * sn;
          channel_uy = ux * sn + uy * cs;
        }
        double distance = base;
        if (ripple_on) distance *= ripple_factors[c];
        const double dx = channel_ux * distance * weights[c];
        const double dy = channel_uy * distance * weights[c];
        if (dx == 0.0 && dy == 0.0) {
          (*img)[i + c] = src[i + c];
        } else {
          (*img)[i + c] = float(warp_sample_channel(
              src.data(), w, h, double(x) + dx, double(y) + dy, c, wrap));
        }
      }
    }
  }
}

// PC1 spatial filters (docs/design/14 §5). The Gaussian kernel is ours: the
// imager list records only "Gaussian sigma, max radius", so the truncation,
// edge handling (clamped), and threshold semantics are labelled ours.
std::vector<double> gaussian_kernel(double sigma, int radius) {
  std::vector<double> kernel(size_t(2 * radius + 1));
  double total = 0.0;
  for (int d = -radius; d <= radius; ++d) {
    const double x = double(d) / sigma;
    const double w = std::exp(-0.5 * x * x);
    kernel[size_t(d + radius)] = w;
    total += w;
  }
  if (total > 0.0) {
    for (double& w : kernel) w /= total;
  }
  return kernel;
}

void gaussian_horizontal(const std::vector<float>& src, std::vector<float>* dst,
                         int w, int h, const std::vector<double>& kernel,
                         int radius) {
  dst->resize(src.size());
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      for (int c = 0; c < 3; ++c) {
        double sum = 0.0;
        for (int d = -radius; d <= radius; ++d) {
          const int xx = std::max(0, std::min(w - 1, x + d));
          sum += kernel[size_t(d + radius)] *
                 double(src[(size_t(y) * w + xx) * 3 + c]);
        }
        (*dst)[(size_t(y) * w + x) * 3 + c] = float(sum);
      }
    }
  }
}

void gaussian_vertical(const std::vector<float>& src, std::vector<float>* dst,
                       int w, int h, const std::vector<double>& kernel,
                       int radius) {
  dst->resize(src.size());
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      for (int c = 0; c < 3; ++c) {
        double sum = 0.0;
        for (int d = -radius; d <= radius; ++d) {
          const int yy = std::max(0, std::min(h - 1, y + d));
          sum += kernel[size_t(d + radius)] *
                 double(src[(size_t(yy) * w + x) * 3 + c]);
        }
        (*dst)[(size_t(y) * w + x) * 3 + c] = float(sum);
      }
    }
  }
}

// Blur runs before the energy family, on linear light. The horizontal result
// goes through `spatial_tmp`; the vertical pass writes back to the image.
void blur_layer(std::vector<float>* img, PostWorkspace* ws, int w, int h,
                double sigma, int max_radius) {
  const int radius = blur_radius_px(sigma, max_radius);
  if (radius <= 0 || w < 2 || h < 2) return;
  const std::vector<double> kernel = gaussian_kernel(sigma, radius);
  gaussian_horizontal(*img, &ws->spatial_tmp, w, h, kernel, radius);
  gaussian_vertical(ws->spatial_tmp, img, w, h, kernel, radius);
}

// Sharpen is an unsharp mask after Vignette, still on linear light. The detail
// term is gated by the absolute channel difference; the result is clamped to
// non-negative radiance. `amount = 0` or `sigma <= 0` is the identity.
void sharpen_layer(std::vector<float>* img, PostWorkspace* ws, int w, int h,
                   double amount, double sigma, double threshold,
                   int max_radius) {
  const int radius = blur_radius_px(sigma, max_radius);
  if (!(amount > 0.0) || radius <= 0 || w < 2 || h < 2) return;
  const std::vector<double> kernel = gaussian_kernel(sigma, radius);
  ws->scratch.resize(img->size());
  std::copy(img->begin(), img->end(), ws->scratch.begin());
  gaussian_horizontal(ws->scratch, &ws->spatial_tmp, w, h, kernel, radius);
  gaussian_vertical(ws->spatial_tmp, &ws->scratch, w, h, kernel, radius);
  for (size_t i = 0; i < img->size(); ++i) {
    (*img)[i] = float(sharpen_value(double((*img)[i]),
                                    double(ws->scratch[i]), amount,
                                    threshold));
  }
}

// PC2 grading layers (docs/design/14 §5). The reference imager records white
// balance, an exposure/contrast/saturation grading op, and an RGB curve; the
// exact math is ours. White balance is a manual per-channel reciprocal (the
// chosen color becomes white), and the curve runs exposure -> contrast ->
// saturation -> per-channel power in that order. PC8 adds the authoring
// surface: auto (grey-world) white balance, and control-point curves
// (master, per-channel, hue) between saturation and the power curve.
void white_balance_layer(std::vector<float>* img, Vec3 white,
                         const std::string& mode, double strength,
                         std::string* status) {
  Vec3 gain{1.0, 1.0, 1.0};
  if (mode == "auto") {
    if (!(strength > 0.0)) {
      if (status) *status = "identity (strength 0)";
      return;
    }
    gain = auto_white_balance_gain(img->data(), img->size() / 3, strength);
    if (gain.x == 1.0 && gain.y == 1.0 && gain.z == 1.0) {
      if (status) *status = "identity (neutral or zero frame)";
      return;
    }
    if (status) *status = "auto";
  } else {
    if (white.x == 1.0 && white.y == 1.0 && white.z == 1.0) {
      if (status) *status = "identity (white point)";
      return;
    }
    gain = white_balance_gain(white);
    if (status) *status = "manual";
  }
  for (size_t i = 0; i + 2 < img->size(); i += 3) {
    (*img)[i] = float(double((*img)[i]) * gain.x);
    (*img)[i + 1] = float(double((*img)[i + 1]) * gain.y);
    (*img)[i + 2] = float(double((*img)[i + 2]) * gain.z);
  }
}

void curve_layer(std::vector<float>* img, double exposure, double contrast,
                 double saturation, Vec3 rgb,
                 const std::vector<CurvePoint>& master,
                 const std::vector<CurvePoint>& red,
                 const std::vector<CurvePoint>& green,
                 const std::vector<CurvePoint>& blue,
                 const std::vector<CurvePoint>& hue) {
  const bool grade = exposure != 0.0 || contrast != 0.0;
  const bool saturate = saturation != 1.0;
  const bool gamma = rgb.x != 1.0 || rgb.y != 1.0 || rgb.z != 1.0;
  const bool points = !master.empty() || !red.empty() || !green.empty() ||
                      !blue.empty();
  const bool hue_shift = !hue.empty();
  if (!grade && !saturate && !gamma && !points && !hue_shift) return;
  for (size_t i = 0; i + 2 < img->size(); i += 3) {
    double r = curve_grade(double((*img)[i]), exposure, contrast);
    double g = curve_grade(double((*img)[i + 1]), exposure, contrast);
    double b = curve_grade(double((*img)[i + 2]), exposure, contrast);
    if (saturate) {
      const double y = luminance(r, g, b);
      r = std::max(0.0, y + (r - y) * saturation);
      g = std::max(0.0, y + (g - y) * saturation);
      b = std::max(0.0, y + (b - y) * saturation);
    }
    if (!master.empty()) {
      r = eval_curve_points(master, r);
      g = eval_curve_points(master, g);
      b = eval_curve_points(master, b);
    }
    if (!red.empty()) r = eval_curve_points(red, r);
    if (!green.empty()) g = eval_curve_points(green, g);
    if (!blue.empty()) b = eval_curve_points(blue, b);
    if (hue_shift) {
      const double shift = eval_curve_points(hue, hue_degrees(r, g, b));
      if (shift != 0.0) {
        const Vec3 shifted = hue_shift_rgb({r, g, b}, shift);
        r = shifted.x;
        g = shifted.y;
        b = shifted.z;
      }
    }
    if (gamma) {
      r = curve_gamma(r, rgb.x);
      g = curve_gamma(g, rgb.y);
      b = curve_gamma(b, rgb.z);
    }
    (*img)[i] = float(r);
    (*img)[i + 1] = float(g);
    (*img)[i + 2] = float(b);
  }
}

// PC3 LUT: blend the table result with the source by `amount`. `amount <= 0`
// or a null table is the exact identity, so the default pipeline stays
// bit-identical.
void lut_layer(std::vector<float>* img, double amount, const LutTable* table) {
  if (!(amount > 0.0) || !table || table->size <= 0) return;
  for (size_t i = 0; i + 2 < img->size(); i += 3) {
    const Vec3 src{(*img)[i], (*img)[i + 1], (*img)[i + 2]};
    const Vec3 luted = sample_lut(*table, src);
    const double r = std::max(0.0, src.x + amount * (luted.x - src.x));
    const double g = std::max(0.0, src.y + amount * (luted.y - src.y));
    const double b = std::max(0.0, src.z + amount * (luted.z - src.z));
    (*img)[i] = float(r);
    (*img)[i + 1] = float(g);
    (*img)[i + 2] = float(b);
  }
}

// PC4 depth-aware fog: blend the film toward the linear in-scatter color with
// transmittance from the depth guide. Background (depth 0), density 0, and a
// missing/mismatched guide are exact no-ops; the status names which.
void fog_layer(std::vector<float>* img, int w, int h, const PostSettings& s,
               const AtrousGuides* guides, PostWorkspace* ws) {
  if (!s.fog) {
    ws->fog_status = "off";
    return;
  }
  if (!(s.fog_density > 0.0)) {
    ws->fog_status = "identity (density 0)";
    return;
  }
  if (!guides || !guides->depth || guides->width != w || guides->height != h) {
    ws->fog_status = "identity (depth guide unavailable)";
    return;
  }
  const bool use_height = s.fog_height_falloff > 0.0;
  if (use_height &&
      (!guides->position || guides->width != w || guides->height != h)) {
    ws->fog_status = "identity (position guide unavailable)";
    return;
  }
  bool applied = false;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t p = (size_t(y) * size_t(w) + size_t(x));
      const double depth = double(guides->depth[p]);
      if (!(depth > 0.0)) continue;  // background stays unfogged
      const double height = use_height ? double(guides->position[p * 3 + 1]) : 0.0;
      const double t =
          fog_transmittance(depth, s.fog_density, s.fog_start, height,
                            s.fog_height, s.fog_height_falloff);
      if (!(t < 1.0)) continue;
      applied = true;
      const size_t i = p * 3;
      const double keep = t;
      const double add = 1.0 - t;
      (*img)[i] = float(double((*img)[i]) * keep + s.fog_color.x * add);
      (*img)[i + 1] = float(double((*img)[i + 1]) * keep + s.fog_color.y * add);
      (*img)[i + 2] = float(double((*img)[i + 2]) * keep + s.fog_color.z * add);
    }
  }
  ws->fog_status = applied ? (use_height ? "depth+height" : "depth")
                           : "identity (no covered pixels)";
}

void chroma_layer(std::vector<float>* img, std::vector<float>* scratch, int w,
                  int h, double amount, double mask_value,
                  const PlanTexture* mask_texture) {
  if (amount <= 0.0 || w < 2 || h < 2) return;
  scratch->resize(img->size());
  std::copy(img->begin(), img->end(), scratch->begin());
  const std::vector<float>& src = *scratch;
  const double cx = (w - 1) * 0.5, cy = (h - 1) * 0.5;
  const double max_r = std::sqrt(cx * cx + cy * cy);
  if (max_r <= 0.0) return;
  // PF1 normalized split (design/05 §3): amount 1.0 reaches the frame corner.
  const double shift_px = chroma_shift_px(amount, w, h);
  const bool textured =
      mask_texture && mask_texture->kind != kTextureNone;
  // PF5: the mask scales the split per pixel. The uniform channel is the
  // fallback; screen UV (0..1 across the frame) is the texture coordinate
  // (ours; the observed pin records only that a mask exists).
  const double inv_w = 1.0 / double(w - 1), inv_h = 1.0 / double(h - 1);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t(y) * w + x) * 3;
      double mask = mask_value;
      if (textured) {
        const double u = double(x) * inv_w, v = double(y) * inv_h;
        mask = eval_texture_scalar(*mask_texture, Vec3{u, v, 0.0},
                                   Vec2{u, v}, nullptr);
      }
      mask = std::max(0.0, std::min(1.0, mask));
      const double local_shift = shift_px * mask;
      const double nx = (x - cx) / max_r;
      const double ny = (y - cy) / max_r;
      (*img)[i + 0] = float(
          bilinear(src, w, h, x + nx * local_shift, y + ny * local_shift, 0));
      (*img)[i + 1] = src[i + 1];
      (*img)[i + 2] = float(
          bilinear(src, w, h, x - nx * local_shift, y - ny * local_shift, 2));
    }
  }
}

// PF7 vignette: a radial gain applied after CA and before exposure/tonemap.
// Phase C scopes the item to `strength`; the closed sentence is "strength 1
// darkens the frame corner toward, but never below, the display floor"
// (design/14 §5, upgradesplan R2). The falloff shape is ours.
void vignette_layer(std::vector<float>* img, int w, int h, double strength) {
  if (strength <= 0.0 || w < 2 || h < 2) return;
  const double cx = (w - 1) * 0.5, cy = (h - 1) * 0.5;
  for (int y = 0; y < h; ++y) {
    const double ny = cy > 0.0 ? (y - cy) / cy : 0.0;
    for (int x = 0; x < w; ++x) {
      const double nx = cx > 0.0 ? (x - cx) / cx : 0.0;
      const double gain = vignette_gain(strength, nx, ny);
      const size_t i = (size_t(y) * w + x) * 3;
      (*img)[i + 0] = float(double((*img)[i + 0]) * gain);
      (*img)[i + 1] = float(double((*img)[i + 1]) * gain);
      (*img)[i + 2] = float(double((*img)[i + 2]) * gain);
    }
  }
}

// PF4 lens flare: a quarter-res post-exposure bright pass, a capped bright
// source list, extent-driven ghost warps, and a blade-shaped primary from the
// render camera's aperture. The reference records the strength/extent semantics
// and the aperture input; the exact ghost/spread mapping is ours (design/63
// §4.1, design/64 PF4).
//
// Energy contract (ours): ghosts share 40% of `strength × bright energy` and
// primaries the other 60%, so `Σ ghosts + primary ≤ strength × source energy`
// for any frame. The ghost warp divides by `m²` because it magnifies the bright
// field by `m` on each axis; the primary normalizes its silhouette weights.
constexpr int kFlareGhostCount = 4;
constexpr int kFlareMaxSources = 8;
constexpr double kFlareGhostShare = 0.4;
constexpr double kFlarePrimaryShare = 0.6;
// Primary radius in quarter-res cells: base plus extent growth (ours).
constexpr double kFlarePrimaryBaseRadiusQ = 1.5;
constexpr double kFlarePrimaryExtentRadiusQ = 1.5;
// A quarter-res cell covers 4×4 full-res pixels; primary energy is stored in
// quarter-res units, so this converts it back to full-res energy.
constexpr double kFlareQuarterFootprint = 16.0;

void flare_layer(std::vector<float>* img, PostWorkspace* ws, int w, int h,
                 const PostSettings& s) {
  const double strength = s.lens_flare ? s.flare_strength : 0.0;
  if (strength <= 0.0) return;
  const int fw = std::max(1, w / 4), fh = std::max(1, h / 4);
  ws->flare_low.resize(size_t(fw) * fh * 3);
  std::vector<float>& low = ws->flare_low;
  std::fill(low.begin(), low.end(), 0.0f);

  // Bright pass: the PF1 post-exposure gate, unchanged.
  for (int y = 0; y < fh; ++y) {
    for (int x = 0; x < fw; ++x) {
      double r = 0, g = 0, b = 0;
      int n = 0;
      for (int yy = y * 4; yy < std::min(h, y * 4 + 4); ++yy) {
        for (int xx = x * 4; xx < std::min(w, x * 4 + 4); ++xx) {
          const size_t i = (size_t(yy) * w + xx) * 3;
          r += (*img)[i];
          g += (*img)[i + 1];
          b += (*img)[i + 2];
          ++n;
        }
      }
      if (!n) continue;
      r /= n;
      g /= n;
      b /= n;
      const double lit = luminance(r, g, b) * s.exposure;
      if (!(lit > s.flare_min_brightness)) continue;
      const double scale = (lit - s.flare_min_brightness) / std::max(lit, 1e-6);
      const size_t i = (size_t(y) * fw + x) * 3;
      low[i] = float(r * scale);
      low[i + 1] = float(g * scale);
      low[i + 2] = float(b * scale);
    }
  }

  // Bright-source list: aggregate the quarter-res bright pass into 4×4 blocks
  // (1/16 of the mip0 area per block) and keep the eight strongest. The list
  // feeds the primary highlight; ghosts warp the whole bright field.
  const int sw = std::max(1, (fw + 3) / 4), sh = std::max(1, (fh + 3) / 4);
  std::vector<float>& sources = ws->flare_sources;
  sources.assign(size_t(kFlareMaxSources) * 5, 0.0f);
  int source_count = 0;
  for (int by = 0; by < sh; ++by) {
    for (int bx = 0; bx < sw; ++bx) {
      double sr = 0, sg = 0, sb = 0, swt = 0, sx = 0, sy = 0;
      for (int y = by * 4; y < std::min(fh, by * 4 + 4); ++y) {
        for (int x = bx * 4; x < std::min(fw, bx * 4 + 4); ++x) {
          const size_t i = (size_t(y) * fw + x) * 3;
          const double r = low[i], g = low[i + 1], b = low[i + 2];
          const double weight = r + g + b;
          if (!(weight > 0.0)) continue;
          sr += r;
          sg += g;
          sb += b;
          swt += weight;
          sx += weight * (x + 0.5);
          sy += weight * (y + 0.5);
        }
      }
      if (!(swt > 0.0)) continue;
      const double energy = sr + sg + sb;
      int slot = -1;
      if (source_count < kFlareMaxSources) {
        slot = source_count++;
      } else {
        int weakest = 0;
        double weakest_energy = sources[0 * 5 + 2] + sources[0 * 5 + 3] +
                                sources[0 * 5 + 4];
        for (int i = 1; i < kFlareMaxSources; ++i) {
          const double e =
              sources[size_t(i) * 5 + 2] + sources[size_t(i) * 5 + 3] +
              sources[size_t(i) * 5 + 4];
          if (e < weakest_energy) {
            weakest_energy = e;
            weakest = i;
          }
        }
        if (energy <= weakest_energy) continue;
        slot = weakest;
      }
      sources[size_t(slot) * 5 + 0] = float(sx / swt);
      sources[size_t(slot) * 5 + 1] = float(sy / swt);
      sources[size_t(slot) * 5 + 2] = float(sr);
      sources[size_t(slot) * 5 + 3] = float(sg);
      sources[size_t(slot) * 5 + 4] = float(sb);
    }
  }

  // Two 3×3 box blurs keep the ghost field soft, as the pre-PF4 layer did.
  auto blur = [&]() {
    ws->flare_scratch.resize(low.size());
    std::copy(low.begin(), low.end(), ws->flare_scratch.begin());
    const std::vector<float>& src = ws->flare_scratch;
    for (int y = 0; y < fh; ++y) {
      for (int x = 0; x < fw; ++x) {
        for (int c = 0; c < 3; ++c) {
          double sum = 0;
          int n = 0;
          for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
              const int xx = std::max(0, std::min(fw - 1, x + dx));
              const int yy = std::max(0, std::min(fh - 1, y + dy));
              sum += src[(size_t(yy) * fw + xx) * 3 + c];
              ++n;
            }
          }
          low[(size_t(y) * fw + x) * 3 + c] = float(sum / n);
        }
      }
    }
  };
  blur();
  blur();

  auto sample_low = [&](double u, double v, int c) {
    if (u < 0.0 || v < 0.0 || u > double(fw - 1) || v > double(fh - 1))
      return 0.0;
    const int x0 = std::max(0, std::min(fw - 1, int(u)));
    const int y0 = std::max(0, std::min(fh - 1, int(v)));
    const int x1 = std::min(fw - 1, x0 + 1), y1 = std::min(fh - 1, y0 + 1);
    const double fx = u - x0, fy = v - y0;
    const double a = low[(size_t(y0) * fw + x0) * 3 + c];
    const double b = low[(size_t(y0) * fw + x1) * 3 + c];
    const double d = low[(size_t(y1) * fw + x0) * 3 + c];
    const double e = low[(size_t(y1) * fw + x1) * 3 + c];
    const double ab = a + (b - a) * fx;
    const double de = d + (e - d) * fx;
    return ab + (de - ab) * fy;
  };

  // Ghosts: signed multiplicative offsets along the source-to-centre axis.
  // Larger extent lengthens the axis and the gaps; alternating signs put the
  // highlights on both sides of the centre like a real lens train. The `1/m²`
  // amplitude keeps the warped field's energy independent of extent.
  const double cxq = (fw - 1) * 0.5, cyq = (fh - 1) * 0.5;
  const double extent = s.flare_extent;
  for (int k = 1; k <= kFlareGhostCount; ++k) {
    const double step = double(k) / double(kFlareGhostCount + 1);
    const double m = (k & 1 ? -1.0 : 1.0) * extent * step;
    if (std::fabs(m) < 0.05) continue;
    double tint[3];
    hue_rgb(0.08 + 0.21 * double(k), tint);
    const double weight =
        strength * kFlareGhostShare / double(kFlareGhostCount) / (m * m);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const double px = (x + 0.5) / 4.0 - 0.5;
        const double py = (y + 0.5) / 4.0 - 0.5;
        const double u = cxq + (px - cxq) / m;
        const double v = cyq + (py - cyq) / m;
        const size_t i = (size_t(y) * w + x) * 3;
        for (int c = 0; c < 3; ++c) {
          (*img)[i + c] += float(weight * tint[c] * sample_low(u, v, c));
        }
      }
    }
  }

  // Primary highlight: one blade-shaped blob per listed source. The silhouette
  // weights are normalized over the clipped footprint, so each source adds
  // exactly its full-res share of `strength × source energy`.
  const double radius_px = (kFlarePrimaryBaseRadiusQ +
                            kFlarePrimaryExtentRadiusQ * extent) *
                           4.0;
  const double aspect = s.flare_aperture_aspect;
  const double half_x = radius_px * std::max(1.0, aspect);
  const double half_y = radius_px;
  const double scale_energy =
      strength * kFlarePrimaryShare * kFlareQuarterFootprint;
  for (int source = 0; source < source_count; ++source) {
    const double sxq = sources[size_t(source) * 5 + 0];
    const double syq = sources[size_t(source) * 5 + 1];
    const double sr = sources[size_t(source) * 5 + 2];
    const double sg = sources[size_t(source) * 5 + 3];
    const double sb = sources[size_t(source) * 5 + 4];
    const double cx = (sxq + 0.5) * 4.0;
    const double cy = (syq + 0.5) * 4.0;
    const int x0 = std::max(0, int(std::floor(cx - half_x)));
    const int x1 = std::min(w - 1, int(std::ceil(cx + half_x)));
    const int y0 = std::max(0, int(std::floor(cy - half_y)));
    const int y1 = std::min(h - 1, int(std::ceil(cy + half_y)));
    double weight_sum = 0.0;
    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        const double nx = (x + 0.5 - cx) / radius_px;
        const double ny = (y + 0.5 - cy) / radius_px;
        weight_sum += flare_aperture_weight(nx, ny, aspect,
                                            s.flare_aperture_blades,
                                            s.flare_aperture_rotation,
                                            s.flare_aperture_roundedness);
      }
    }
    if (!(weight_sum > 0.0)) continue;
    const double scale = scale_energy / weight_sum;
    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        const double nx = (x + 0.5 - cx) / radius_px;
        const double ny = (y + 0.5 - cy) / radius_px;
        const double shape = flare_aperture_weight(
            nx, ny, aspect, s.flare_aperture_blades,
            s.flare_aperture_rotation, s.flare_aperture_roundedness);
        if (!(shape > 0.0)) continue;
        const size_t i = (size_t(y) * w + x) * 3;
        (*img)[i + 0] += float(scale * shape * sr);
        (*img)[i + 1] += float(scale * shape * sg);
        (*img)[i + 2] += float(scale * shape * sb);
      }
    }
  }
}

// PF2 mip-pyramid bloom: quarter-res post-exposure bright pass, a halving mip
// chain with a per-level box blur, power-normalized accumulation, and an
// optional rainbow tint. The pass shape follows the observed
// prepare/blurBloom/blurGlare/accumulate/finish split (design/63 §3); the math
// is ours. PF3 reuses the same ladder for glare (see `glare_layer`).
//
// Energy contract (ours): `weight_i = power / levels`. The quarter-res seed is
// upsampled back across its footprint, so each level carries roughly the
// bright-source energy and the chain adds at most `power ×` that source. Thus
// `power = 1` means "as much as the source", matching the tooltip wording.
void bloom_layer(std::vector<float>* img, PostWorkspace* ws, int w, int h,
                 const PostSettings& s) {
  if (!s.bloom || s.bloom_power <= 0.0) return;
  if (w < 2 || h < 2) return;
  const int base_w = std::max(1, w / 4), base_h = std::max(1, h / 4);
  const int capacity = bloom_mip_capacity(w, h);
  const int levels =
      bloom_level_count(s.bloom_spread_start, s.bloom_spread_end, capacity);
  if (levels < 1) return;

  std::vector<int> lw(levels), lh(levels);
  std::vector<size_t> offset(levels);
  size_t total = 0;
  for (int i = 0; i < levels; ++i) {
    const int shift = std::min(i, 30);
    lw[i] = std::max(1, base_w >> shift);
    lh[i] = std::max(1, base_h >> shift);
    offset[i] = total;
    total += size_t(lw[i]) * size_t(lh[i]) * 3;
  }
  ws->bloom_mips.resize(total);
  float* mips = ws->bloom_mips.data();

  // prepare: quarter-res bright pass gated on post-exposure luminance.
  float* level0 = mips + offset[0];
  std::fill(level0, level0 + size_t(lw[0]) * lh[0] * 3, 0.0f);
  for (int y = 0; y < lh[0]; ++y) {
    for (int x = 0; x < lw[0]; ++x) {
      double r = 0, g = 0, b = 0;
      int n = 0;
      for (int yy = y * 4; yy < std::min(h, y * 4 + 4); ++yy) {
        for (int xx = x * 4; xx < std::min(w, x * 4 + 4); ++xx) {
          const size_t i = (size_t(yy) * w + xx) * 3;
          r += (*img)[i];
          g += (*img)[i + 1];
          b += (*img)[i + 2];
          ++n;
        }
      }
      if (!n) continue;
      r /= n;
      g /= n;
      b /= n;
      const double lit = luminance(r, g, b) * s.exposure;
      if (!(lit > s.bloom_min_brightness)) continue;
      const double scale =
          (lit - s.bloom_min_brightness) / std::max(lit, 1e-6);
      const size_t i = (size_t(y) * lw[0] + x) * 3;
      level0[i] = float(r * scale);
      level0[i + 1] = float(g * scale);
      level0[i + 2] = float(b * scale);
    }
  }

  // Per-level blur radius in level pixels. The mip halving supplies the ×2
  // growth, so this stays constant across levels; the recorded r(i) therefore
  // grows in full-res pixels as spreadStart·2^i.
  const double spread_px =
      bloom_spread_px(s.bloom_spread_start, w, h, s.bloom_scale_with_film_size);
  const int blur_radius = std::max(1, int(std::lround(spread_px / 4.0)));

  auto blur_level = [&](float* buf, int bw, int bh) {
    if (blur_radius <= 0) return;
    const int taps = blur_radius * 2 + 1;
    ws->bloom_scratch.resize(size_t(bw) * size_t(bh) * 3);
    std::vector<float>& tmp = ws->bloom_scratch;
    for (int y = 0; y < bh; ++y) {
      for (int x = 0; x < bw; ++x) {
        for (int c = 0; c < 3; ++c) {
          double sum = 0;
          for (int dx = -blur_radius; dx <= blur_radius; ++dx) {
            const int xx = std::max(0, std::min(bw - 1, x + dx));
            sum += buf[(size_t(y) * bw + xx) * 3 + c];
          }
          tmp[(size_t(y) * bw + x) * 3 + c] = float(sum / taps);
        }
      }
    }
    for (int y = 0; y < bh; ++y) {
      for (int x = 0; x < bw; ++x) {
        for (int c = 0; c < 3; ++c) {
          double sum = 0;
          for (int dy = -blur_radius; dy <= blur_radius; ++dy) {
            const int yy = std::max(0, std::min(bh - 1, y + dy));
            sum += tmp[(size_t(yy) * bw + x) * 3 + c];
          }
          buf[(size_t(y) * bw + x) * 3 + c] = float(sum / taps);
        }
      }
    }
  };

  blur_level(level0, lw[0], lh[0]);

  // blurBloom: halve the previous (blurred) level and blur the new one.
  for (int i = 1; i < levels; ++i) {
    const float* prev = mips + offset[i - 1];
    float* cur = mips + offset[i];
    for (int y = 0; y < lh[i]; ++y) {
      for (int x = 0; x < lw[i]; ++x) {
        const int y0 = std::min(lh[i - 1] - 1, y * 2);
        const int y1 = std::min(lh[i - 1] - 1, y * 2 + 1);
        const int x0 = std::min(lw[i - 1] - 1, x * 2);
        const int x1 = std::min(lw[i - 1] - 1, x * 2 + 1);
        for (int c = 0; c < 3; ++c) {
          const double sum =
              double(prev[(size_t(y0) * lw[i - 1] + x0) * 3 + c]) +
              double(prev[(size_t(y0) * lw[i - 1] + x1) * 3 + c]) +
              double(prev[(size_t(y1) * lw[i - 1] + x0) * 3 + c]) +
              double(prev[(size_t(y1) * lw[i - 1] + x1) * 3 + c]);
          cur[(size_t(y) * lw[i] + x) * 3 + c] = float(sum * 0.25);
        }
      }
    }
    blur_level(cur, lw[i], lh[i]);
  }

  // accumulate: power-normalized, optionally rainbow-tinted mip sum. PF7 puts
  // the spectral phase in mip units and adds the film-size compensation.
  const double weight = s.bloom_power / double(levels);
  const double phase =
      spectral_phase_mips(s.bloom_spectral_shift, w, h,
                          s.bloom_scale_with_film_size);
  std::vector<double> tint(size_t(levels) * 3);
  for (int i = 0; i < levels; ++i) {
    double rainbow[3];
    hue_rgb((phase + double(i)) * kBloomHueStep, rainbow);
    const double base_tint[3] = {s.bloom_tint.x, s.bloom_tint.y,
                                 s.bloom_tint.z};
    for (int c = 0; c < 3; ++c) {
      tint[size_t(i) * 3 + c] =
          (1.0 + (rainbow[c] - 1.0) * s.bloom_spectral_intensity) *
          base_tint[c];
    }
  }

  auto sample_level = [](const float* buf, int bw, int bh, double u, double v,
                         int c) {
    u = std::max(0.0, std::min(double(bw - 1), u));
    v = std::max(0.0, std::min(double(bh - 1), v));
    const int x0 = int(std::floor(u)), y0 = int(std::floor(v));
    const int x1 = std::min(bw - 1, x0 + 1), y1 = std::min(bh - 1, y0 + 1);
    const double fx = u - x0, fy = v - y0;
    const double a = buf[(size_t(y0) * bw + x0) * 3 + c];
    const double b = buf[(size_t(y0) * bw + x1) * 3 + c];
    const double d = buf[(size_t(y1) * bw + x0) * 3 + c];
    const double e = buf[(size_t(y1) * bw + x1) * 3 + c];
    const double ab = a + (b - a) * fx;
    const double de = d + (e - d) * fx;
    return ab + (de - ab) * fy;
  };

  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t(y) * w + x) * 3;
      double acc[3] = {0.0, 0.0, 0.0};
      for (int level = 0; level < levels; ++level) {
        const double u = ((x + 0.5) * lw[level] / w) - 0.5;
        const double v = ((y + 0.5) * lh[level] / h) - 0.5;
        const float* buf = mips + offset[level];
        for (int c = 0; c < 3; ++c) {
          acc[c] += weight * tint[size_t(level) * 3 + c] *
                    sample_level(buf, lw[level], lh[level], u, v, c);
        }
      }
      for (int c = 0; c < 3; ++c) (*img)[i + c] += float(acc[c]);
    }
  }
}

// PF3 glare: the same quarter-res bright seed and mip-depth ladder as bloom,
// but each level is elongated into streaks instead of spread symmetrically.
// The observed shape is a streak kernel run `rayAmount` times with evenly
// spaced rotations plus a per-ray fan width (design/63 §4/G3); the per-pixel
// math is ours.
//
// Energy contract (ours): every level/ray contribution carries
// `power / (levels * ray_amount)`, and the fan averages its sub-rays, so the
// streak set adds at most `power ×` the bright-source energy regardless of ray
// or sub-ray count — the same sentence as bloom.
void glare_layer(std::vector<float>* img, PostWorkspace* ws, int w, int h,
                 const PostSettings& s) {
  if (!s.glare || s.glare_power <= 0.0) return;
  if (w < 2 || h < 2) return;
  const int base_w = std::max(1, w / 4), base_h = std::max(1, h / 4);
  const size_t base_count = size_t(base_w) * size_t(base_h) * 3;
  const int capacity = bloom_mip_capacity(w, h);
  const int levels =
      bloom_level_count(s.glare_spread_start, s.glare_spread_end, capacity);
  if (levels < 1) return;

  std::vector<int> lw(levels), lh(levels);
  std::vector<size_t> offset(levels);
  size_t total = 0;
  for (int i = 0; i < levels; ++i) {
    const int shift = std::min(i, 30);
    lw[i] = std::max(1, base_w >> shift);
    lh[i] = std::max(1, base_h >> shift);
    offset[i] = total;
    total += size_t(lw[i]) * size_t(lh[i]) * 3;
  }
  ws->bloom_mips.resize(total);
  float* mips = ws->bloom_mips.data();

  // prepare: the bright seed is built once and copied into level 0 for every
  // ray. This is the same post-exposure gate as bloom, with the glare knobs.
  ws->glare_scratch.resize(base_count);
  std::vector<float>& seed = ws->glare_scratch;
  std::fill(seed.begin(), seed.end(), 0.0f);
  for (int y = 0; y < base_h; ++y) {
    for (int x = 0; x < base_w; ++x) {
      double r = 0, g = 0, b = 0;
      int n = 0;
      for (int yy = y * 4; yy < std::min(h, y * 4 + 4); ++yy) {
        for (int xx = x * 4; xx < std::min(w, x * 4 + 4); ++xx) {
          const size_t i = (size_t(yy) * w + xx) * 3;
          r += (*img)[i];
          g += (*img)[i + 1];
          b += (*img)[i + 2];
          ++n;
        }
      }
      if (!n) continue;
      r /= n;
      g /= n;
      b /= n;
      const double lit = luminance(r, g, b) * s.exposure;
      if (!(lit > s.glare_min_brightness)) continue;
      const double scale = (lit - s.glare_min_brightness) / std::max(lit, 1e-6);
      const size_t i = (size_t(y) * base_w + x) * 3;
      seed[i] = float(r * scale);
      seed[i + 1] = float(g * scale);
      seed[i + 2] = float(b * scale);
    }
  }

  const double phase =
      spectral_phase_mips(s.glare_spectral_shift, w, h,
                          s.glare_scale_with_film_size);
  std::vector<double> tint(size_t(levels) * 3);
  for (int i = 0; i < levels; ++i) {
    double rainbow[3];
    hue_rgb((phase + double(i)) * kBloomHueStep, rainbow);
    const double base_tint[3] = {s.glare_tint.x, s.glare_tint.y,
                                 s.glare_tint.z};
    for (int c = 0; c < 3; ++c) {
      tint[size_t(i) * 3 + c] =
          (1.0 + (rainbow[c] - 1.0) * s.glare_spectral_intensity) *
          base_tint[c];
    }
  }

  auto sample_rgb = [](const float* buf, int bw, int bh, double u, double v,
                       int c) {
    u = std::max(0.0, std::min(double(bw - 1), u));
    v = std::max(0.0, std::min(double(bh - 1), v));
    const int x0 = int(std::floor(u)), y0 = int(std::floor(v));
    const int x1 = std::min(bw - 1, x0 + 1), y1 = std::min(bh - 1, y0 + 1);
    const double fx = u - x0, fy = v - y0;
    const double a = buf[(size_t(y0) * bw + x0) * 3 + c];
    const double b = buf[(size_t(y0) * bw + x1) * 3 + c];
    const double d = buf[(size_t(y1) * bw + x0) * 3 + c];
    const double e = buf[(size_t(y1) * bw + x1) * 3 + c];
    const double ab = a + (b - a) * fx;
    const double de = d + (e - d) * fx;
    return ab + (de - ab) * fy;
  };

  // One anamorphic streak: a box line blur along the ray direction. The mip
  // ladder supplies the long radii (spreadStart·2^i in full-res pixels), so
  // this stays a constant small radius in level pixels.
  const int radius = kGlareStreakRadiusLevelPx;
  const int taps = radius * 2 + 1;
  auto streak = [&](const float* src, float* dst, int bw, int bh,
                    double angle_rad) {
    const double dx = std::cos(angle_rad), dy = std::sin(angle_rad);
    for (int y = 0; y < bh; ++y) {
      for (int x = 0; x < bw; ++x) {
        for (int c = 0; c < 3; ++c) {
          double sum = 0.0;
          for (int t = -radius; t <= radius; ++t) {
            sum += sample_rgb(src, bw, bh, x + t * dx, y + t * dy, c);
          }
          dst[(size_t(y) * bw + x) * 3 + c] += float(sum / double(taps));
        }
      }
    }
  };

  ws->glare_low.resize(base_count);
  std::vector<float>& acc = ws->glare_low;
  std::fill(acc.begin(), acc.end(), 0.0f);

  const int ray_amount = std::max(1, s.glare_ray_amount);
  const int fan = glare_fan_sample_count(s.glare_angle_blur);
  const double weight = s.glare_power / double(levels * ray_amount);
  const double pi = 3.14159265358979323846;
  const double blur_deg = s.glare_angle_blur;

  for (int ray = 0; ray < ray_amount; ++ray) {
    const double ray_deg = glare_ray_angle_deg(s.glare_angle, ray, ray_amount);
    // level 0 starts from the clean bright seed for every ray.
    std::copy(seed.begin(), seed.end(), mips + offset[0]);
    for (int level = 0; level < levels; ++level) {
      float* cur = mips + offset[level];
      if (level > 0) {
        const float* prev = mips + offset[level - 1];
        for (int y = 0; y < lh[level]; ++y) {
          for (int x = 0; x < lw[level]; ++x) {
            const int y0 = std::min(lh[level - 1] - 1, y * 2);
            const int y1 = std::min(lh[level - 1] - 1, y * 2 + 1);
            const int x0 = std::min(lw[level - 1] - 1, x * 2);
            const int x1 = std::min(lw[level - 1] - 1, x * 2 + 1);
            for (int c = 0; c < 3; ++c) {
              const double sum =
                  double(prev[(size_t(y0) * lw[level - 1] + x0) * 3 + c]) +
                  double(prev[(size_t(y0) * lw[level - 1] + x1) * 3 + c]) +
                  double(prev[(size_t(y1) * lw[level - 1] + x0) * 3 + c]) +
                  double(prev[(size_t(y1) * lw[level - 1] + x1) * 3 + c]);
              cur[(size_t(y) * lw[level] + x) * 3 + c] = float(sum * 0.25);
            }
          }
        }
      }

      // The fan is a set of line blurs averaged into the level, so the next
      // level inherits both the lengthening ray and its angular width.
      ws->bloom_scratch.resize(size_t(lw[level]) * size_t(lh[level]) * 3);
      std::vector<float>& tmp = ws->bloom_scratch;
      std::fill(tmp.begin(), tmp.end(), 0.0f);
      for (int sample = 0; sample < fan; ++sample) {
        const double fan_offset =
            fan == 1 ? 0.0
                     : -blur_deg * 0.5 +
                           blur_deg * double(sample) / double(fan - 1);
        const double angle_rad = (ray_deg + fan_offset) * pi / 180.0;
        streak(cur, tmp.data(), lw[level], lh[level], angle_rad);
      }
      for (float& v : tmp) v = float(double(v) / double(fan));

      for (int y = 0; y < base_h; ++y) {
        for (int x = 0; x < base_w; ++x) {
          const double u = ((x + 0.5) * lw[level] / base_w) - 0.5;
          const double v = ((y + 0.5) * lh[level] / base_h) - 0.5;
          const size_t i = (size_t(y) * base_w + x) * 3;
          for (int c = 0; c < 3; ++c) {
            const double tinted = tint[size_t(level) * 3 + c];
            acc[i + c] += float(weight * tinted *
                                sample_rgb(tmp.data(), lw[level], lh[level],
                                           u, v, c));
          }
        }
      }

      // Feed the streaked level into the next halving step.
      std::copy(tmp.begin(), tmp.end(), cur);
    }
  }

  // finish: upsample the quarter-res streak accumulation onto the film.
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const double u = ((x + 0.5) * base_w / w) - 0.5;
      const double v = ((y + 0.5) * base_h / h) - 0.5;
      const size_t i = (size_t(y) * w + x) * 3;
      for (int c = 0; c < 3; ++c) {
        (*img)[i + c] += sample_rgb(acc.data(), base_w, base_h, u, v, c);
      }
    }
  }
}

double display_encode(double x, const std::string& display) {
  x = std::max(0.0, x);
  if (display == "Linear") return x;
  if (display == "ACES") return aces_tonemap(x);
  if (display == "sRGB709") return srgb709_encode(x);
  if (display == "Filmic") return filmic_encode(x);
  // Legacy sRGB and any direct PostSettings assignment keep the historic
  // 1/2.2 power; there is no silent fallback to a different named transform.
  return std::pow(x, 1.0 / 2.2);
}

Vec3 display_encode_rgb(Vec3 linear, const std::string& display) {
  // AgX is channel-coupled (Rec.2020 inset/outset), so it needs all three
  // channels at once; every other transform stays a per-channel encode.
  if (display == "AgX") return agx_encode_rgb(linear);
  return {display_encode(linear.x, display), display_encode(linear.y, display),
          display_encode(linear.z, display)};
}

void apply_layers(PostWorkspace* ws, int w, int h, const PostSettings& s,
                  const AtrousGuides* guides) {
  denoise_layer(ws, w, h, s, guides);
  hot_pixel_layer(&ws->work, &ws->scratch, w, h,
                  s.hot_pixels ? s.hot_pixel_threshold : 0.0);
  clamp_layer(&ws->work, s.clamp ? s.clamp_max : 0.0);
  // PFX-3: provisional Warp RGB after Clamp and before Blur, on linear light.
  warp_rgb_layer(&ws->work, ws, w, h, s);
  // PC1: Blur precedes the energy family, on linear light (design/14 §5).
  blur_layer(&ws->work, ws, w, h, s.blur ? s.blur_sigma : 0.0,
             s.blur ? s.blur_max_radius : 0);
  // PF0 order (design/64 §4): the energy family precedes chromatic
  // aberration. PF2 fills the Bloom slot and PF3 fills Glare.
  bloom_layer(&ws->work, ws, w, h, s);
  flare_layer(&ws->work, ws, w, h, s);
  glare_layer(&ws->work, ws, w, h, s);
  chroma_layer(&ws->work, &ws->scratch, w, h,
               s.chroma_aberration ? s.chroma_amount : 0.0, s.chroma_mask,
               s.chroma_aberration ? &s.chroma_mask_texture : nullptr);
  // PF7: Vignette is CA-adjacent, still on linear light before tonemap.
  vignette_layer(&ws->work, w, h, s.vignette ? s.vignette_strength : 0.0);
  // PC1: Sharpen closes the linear imager chain before exposure/tonemap.
  sharpen_layer(&ws->work, ws, w, h, s.sharpen ? s.sharpen_amount : 0.0,
                s.sharpen_sigma, s.sharpen ? s.sharpen_threshold : 0.0, 0);
  // PC2: WhiteBalance and the grading curve are the last linear-light layers.
  // PC8: auto white balance reads the film at this slot; the curve's
  // control-point and hue curves run between saturation and the power curve.
  if (s.white_balance) {
    white_balance_layer(&ws->work, s.white_balance_color,
                        s.white_balance_mode, s.white_balance_strength,
                        &ws->white_balance_status);
  } else {
    ws->white_balance_status = "off";
  }
  if (s.curve) {
    curve_layer(&ws->work, s.curve_exposure, s.curve_contrast,
                s.curve_saturation, s.curve_rgb, s.curve_points, s.curve_red,
                s.curve_green, s.curve_blue, s.curve_hue);
  }
  // PC3: the LUT closes the linear imager chain before exposure/tonemap.
  if (s.lut) lut_layer(&ws->work, s.lut_amount, s.lut_table.get());
  // PC4: depth-aware distance fog is the last linear-light layer.
  fog_layer(&ws->work, w, h, s, guides, ws);
}

void apply_display(std::vector<float>* work, const PostSettings& s) {
  if (s.display == "AgX") {
    for (size_t i = 0; i + 2 < work->size(); i += 3) {
      const Vec3 encoded =
          agx_encode_rgb({double((*work)[i]) * s.exposure,
                          double((*work)[i + 1]) * s.exposure,
                          double((*work)[i + 2]) * s.exposure});
      (*work)[i] = float(encoded.x);
      (*work)[i + 1] = float(encoded.y);
      (*work)[i + 2] = float(encoded.z);
    }
    return;
  }
  for (float& v : *work)
    v = float(display_encode(double(v) * s.exposure, s.display));
}

const int kBayer8[64] = {
     0, 32,  8, 40,  2, 34, 10, 42,
    48, 16, 56, 24, 50, 18, 58, 26,
    12, 44,  4, 36, 14, 46,  6, 38,
    60, 28, 52, 20, 62, 30, 54, 22,
     3, 35, 11, 43,  1, 33,  9, 41,
    51, 19, 59, 27, 49, 17, 57, 25,
    15, 47,  7, 39, 13, 45,  5, 37,
    63, 31, 55, 23, 61, 29, 53, 21,
};

}  // namespace

bool parse_warp_wrap(const std::string& text, WarpWrap* out) {
  if (!out) return false;
  std::string lower;
  lower.reserve(text.size());
  for (char c : text)
    lower.push_back(char(std::tolower(static_cast<unsigned char>(c))));
  if (lower == "clamp") {
    *out = WarpWrap::Clamp;
    return true;
  }
  if (lower == "repeat") {
    *out = WarpWrap::Repeat;
    return true;
  }
  if (lower == "reflect") {
    *out = WarpWrap::Reflect;
    return true;
  }
  return false;
}

double warp_wrap_coordinate(double v, int limit, WarpWrap wrap) {
  if (limit <= 1) return 0.0;
  const double span = double(limit - 1);
  if (!std::isfinite(v)) return 0.0;
  if (wrap == WarpWrap::Clamp) return std::max(0.0, std::min(span, v));
  if (wrap == WarpWrap::Repeat) {
    // Pixel centres tile with period `limit`: centre `limit - 1` is the
    // last pixel of a tile (sampling it must return that pixel), and the
    // seam sits half a pixel past it. The span period mapped the last
    // centre onto the first pixel.
    const double period = double(limit);
    double r = std::fmod(v, period);
    if (r < 0.0) r += period;
    return r;
  }
  const double period = 2.0 * span;
  double p = std::fmod(v, period);
  if (p < 0.0) p += period;
  if (p > span) p = period - p;
  return p;
}

void warp_rgb_offset(double grad_x, double grad_y, double amount,
                     double channel_weight, double direction_deg,
                     double extent_px, double* dx, double* dy) {
  if (!dx || !dy) return;
  *dx = 0.0;
  *dy = 0.0;
  const double weight = warp_rgb_clamped_weight(channel_weight);
  if (!(weight > 0.0)) return;
  double ux = 0.0, uy = 0.0, base = 0.0;
  if (!warp_rgb_base_offset(grad_x, grad_y, amount, direction_deg, extent_px,
                            &ux, &uy, &base)) {
    return;
  }
  *dx = ux * base * weight;
  *dy = uy * base * weight;
}

double warp_rgb_channel_spread_deg(int channel, double spread_deg) {
  if (channel < 0 || channel > 2 || !std::isfinite(spread_deg)) return 0.0;
  const double spread = std::max(-kWarpMaxChannelSpreadDegrees,
                                 std::min(kWarpMaxChannelSpreadDegrees,
                                          spread_deg));
  if (channel == 0) return -spread;
  if (channel == 2) return spread;
  return 0.0;
}

double warp_rgb_channel_phase_deg(int channel, double channel_phase) {
  if (channel < 0 || channel > 2 || !std::isfinite(channel_phase)) return 0.0;
  const double phase =
      std::max(0.0, std::min(kWarpMaxChannelPhase, channel_phase));
  if (channel == 0) return -phase * 360.0;
  if (channel == 2) return phase * 360.0;
  return 0.0;
}

double warp_rgb_ripple_factor(double radius_frac, double ripple,
                              double period_frac, double phase_deg,
                              double falloff) {
  if (!std::isfinite(radius_frac) || !std::isfinite(ripple) ||
      !std::isfinite(period_frac) || !std::isfinite(phase_deg) ||
      !std::isfinite(falloff)) {
    return 1.0;
  }
  if (!(period_frac > 0.0)) return 1.0;
  const double depth_scale = std::max(0.0, std::min(kWarpMaxRipple, ripple));
  if (!(depth_scale > 0.0)) return 1.0;
  const double r = std::max(0.0, radius_frac);
  const double period = std::max(kWarpMinRipplePeriod,
                                 std::min(kWarpMaxRipplePeriod, period_frac));
  const double decay = std::max(0.0, std::min(kWarpMaxRippleFalloff, falloff));
  const double pi = 3.14159265358979323846;
  const double wave =
      std::sin(2.0 * pi * r / period + phase_deg * pi / 180.0);
  const double depth = depth_scale * std::exp(-decay * r);
  const double factor = 1.0 - depth * 0.5 * (1.0 + wave);
  return std::max(0.0, std::min(1.0, factor));
}

double warp_sample_channel(const float* src, int w, int h, double x, double y,
                           int channel, WarpWrap wrap) {
  if (!src || w <= 0 || h <= 0 || channel < 0 || channel > 2) return 0.0;
  const double cx = warp_wrap_coordinate(x, w, wrap);
  const double cy = warp_wrap_coordinate(y, h, wrap);
  const int x0 = std::max(0, std::min(w - 1, int(std::floor(cx))));
  const int y0 = std::max(0, std::min(h - 1, int(std::floor(cy))));
  // Under repeat the bilinear cell crossing a tile seam blends the last
  // pixel with the first; clamp and reflect already fold the coordinate
  // into the frame, so their clamped neighbour is the mirror/cap itself.
  const int x1 = wrap == WarpWrap::Repeat ? (x0 + 1) % w : std::min(w - 1, x0 + 1);
  const int y1 = wrap == WarpWrap::Repeat ? (y0 + 1) % h : std::min(h - 1, y0 + 1);
  const double fx = cx - double(x0);
  const double fy = cy - double(y0);
  const double a = src[(size_t(y0) * w + x0) * 3 + channel];
  const double b = src[(size_t(y0) * w + x1) * 3 + channel];
  const double d = src[(size_t(y1) * w + x0) * 3 + channel];
  const double e = src[(size_t(y1) * w + x1) * 3 + channel];
  const double ab = a + (b - a) * fx;
  const double de = d + (e - d) * fx;
  return ab + (de - ab) * fy;
}

void resize_bilinear_rgb(const float* src, int sw, int sh, float* dst, int dw,
                         int dh) {
  if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
  for (int y = 0; y < dh; ++y) {
    double sy = (double(y) + 0.5) * double(sh) / double(dh) - 0.5;
    sy = std::max(0.0, std::min(double(sh - 1), sy));
    const int y0 = int(std::floor(sy));
    const int y1 = std::min(sh - 1, y0 + 1);
    const double fy = sy - y0;
    for (int x = 0; x < dw; ++x) {
      double sx = (double(x) + 0.5) * double(sw) / double(dw) - 0.5;
      sx = std::max(0.0, std::min(double(sw - 1), sx));
      const int x0 = int(std::floor(sx));
      const int x1 = std::min(sw - 1, x0 + 1);
      const double fx = sx - x0;
      for (int c = 0; c < 3; ++c) {
        const double a = src[(size_t(y0) * sw + x0) * 3 + c];
        const double b = src[(size_t(y0) * sw + x1) * 3 + c];
        const double d = src[(size_t(y1) * sw + x0) * 3 + c];
        const double e = src[(size_t(y1) * sw + x1) * 3 + c];
        const double ab = a + (b - a) * fx;
        const double de = d + (e - d) * fx;
        dst[(size_t(y) * dw + x) * 3 + c] = float(ab + (de - ab) * fy);
      }
    }
  }
}

double chroma_shift_px(double amount, int w, int h) {
  if (w < 2 || h < 2) return 0.0;
  const double cx = (w - 1) * 0.5, cy = (h - 1) * 0.5;
  const double max_r = std::sqrt(cx * cx + cy * cy);
  return std::max(0.0, std::min(1.0, amount)) * max_r;
}

double spectral_phase_mips(double spectral_shift, int w, int h,
                           bool scale_with_film_size) {
  if (!scale_with_film_size) return spectral_shift;
  const double length =
      std::max(1.0, double(std::max(w, h))) / kBloomReferenceLength;
  return spectral_shift + std::log2(length);
}

double vignette_falloff(double nx, double ny) {
  // Normalized radius reaches 1.0 at a corner; smoothstep softens the edge.
  const double r = std::sqrt((nx * nx + ny * ny) * 0.5);
  const double t = std::max(0.0, std::min(1.0, r));
  return t * t * (3.0 - 2.0 * t);
}

double vignette_gain(double strength, double nx, double ny) {
  if (!(strength > 0.0)) return 1.0;
  const double gain = 1.0 - strength * vignette_falloff(nx, ny);
  return std::max(kPostDisplayFloor, std::min(1.0, gain));
}

int blur_radius_px(double sigma, int max_radius) {
  if (!(sigma > 0.0)) return 0;
  int radius = int(std::ceil(3.0 * sigma));
  if (max_radius > 0) radius = std::min(radius, max_radius);
  radius = std::max(1, std::min(radius, kBlurMaxRadius));
  return radius;
}

double sharpen_value(double source, double blurred, double amount,
                     double threshold) {
  if (!(amount > 0.0)) return source;
  const double detail = source - blurred;
  if (std::fabs(detail) <= std::max(0.0, threshold)) return source;
  return std::max(0.0, source + amount * detail);
}

Vec3 white_balance_gain(Vec3 white) {
  return {1.0 / white.x, 1.0 / white.y, 1.0 / white.z};
}

double curve_grade(double value, double exposure, double contrast) {
  double v = value;
  if (exposure != 0.0) v *= std::pow(2.0, exposure);
  if (contrast != 0.0) {
    v = std::max(0.0, kCurvePivot + (v - kCurvePivot) * (1.0 + contrast));
  }
  return std::max(0.0, v);
}

double curve_gamma(double value, double gamma) {
  if (gamma == 1.0) return std::max(0.0, value);
  return std::pow(std::max(0.0, value), gamma);
}

Vec3 auto_white_balance_gain(const float* rgb, size_t pixel_count,
                             double strength) {
  const Vec3 identity{1.0, 1.0, 1.0};
  if (!rgb || pixel_count == 0 || !(strength > 0.0)) return identity;
  const double s = std::max(0.0, std::min(1.0, strength));
  double sum[3] = {0.0, 0.0, 0.0};
  size_t count[3] = {0, 0, 0};
  for (size_t p = 0; p < pixel_count; ++p) {
    for (int c = 0; c < 3; ++c) {
      const double v = double(rgb[p * 3 + size_t(c)]);
      if (!std::isfinite(v)) continue;
      sum[c] += std::max(0.0, v);
      ++count[c];
    }
  }
  double mean[3];
  for (int c = 0; c < 3; ++c) {
    if (count[c] == 0) return identity;
    mean[c] = sum[c] / double(count[c]);
    if (!(mean[c] > 0.0)) return identity;
  }
  const double luma = luminance(mean[0], mean[1], mean[2]);
  if (!(luma > 0.0)) return identity;
  const auto raised = [s](double gain) { return std::pow(gain, s); };
  return {raised(luma / mean[0]), raised(luma / mean[1]),
          raised(luma / mean[2])};
}

Vec3 pick_white_point(const float* rgb, int w, int h, int x, int y,
                      int radius) {
  const Vec3 identity{1.0, 1.0, 1.0};
  if (!rgb || w <= 0 || h <= 0) return identity;
  const int r = std::max(0, radius);
  const int x0 = std::max(0, x - r), x1 = std::min(w - 1, x + r);
  const int y0 = std::max(0, y - r), y1 = std::min(h - 1, y + r);
  if (x1 < x0 || y1 < y0) return identity;
  double sum[3] = {0.0, 0.0, 0.0};
  size_t count[3] = {0, 0, 0};
  for (int yy = y0; yy <= y1; ++yy) {
    for (int xx = x0; xx <= x1; ++xx) {
      const size_t base = (size_t(yy) * size_t(w) + size_t(xx)) * 3;
      for (int c = 0; c < 3; ++c) {
        const double v = double(rgb[base + size_t(c)]);
        if (!std::isfinite(v)) continue;
        sum[c] += std::max(0.0, v);
        ++count[c];
      }
    }
  }
  Vec3 out;
  double* comps[3] = {&out.x, &out.y, &out.z};
  for (int c = 0; c < 3; ++c) {
    if (count[c] == 0) return identity;
    *comps[c] = sum[c] / double(count[c]);
    if (!(*comps[c] > 0.0)) return identity;
  }
  return out;
}

bool parse_curve_points(const std::string& text,
                        std::vector<CurvePoint>* out, std::string* err) {
  if (!out) return false;
  out->clear();
  std::istringstream input(text);
  std::string token;
  while (input >> token) {
    const size_t comma = token.find(',');
    if (comma == std::string::npos || comma == 0 ||
        comma + 1 >= token.size() ||
        token.find(',', comma + 1) != std::string::npos) {
      if (err) *err = "expected 'x,y' point pairs, got '" + token + "'";
      return false;
    }
    const auto parse_one = [](const std::string& part, double* value) {
      if (!value) return false;
      std::istringstream stream(part);
      double v = 0.0;
      if (!(stream >> v) || !std::isfinite(v)) return false;
      stream >> std::ws;
      if (!stream.eof()) return false;
      *value = v;
      return true;
    };
    CurvePoint point;
    if (!parse_one(token.substr(0, comma), &point.x) ||
        !parse_one(token.substr(comma + 1), &point.y)) {
      if (err) *err = "expected finite numbers in point '" + token + "'";
      return false;
    }
    if (!out->empty() && !(point.x > out->back().x)) {
      if (err) *err = "point x values must strictly increase";
      return false;
    }
    out->push_back(point);
    if (int(out->size()) > kCurveMaxPoints) {
      if (err) {
        *err = "too many points (cap " + std::to_string(kCurveMaxPoints) + ")";
      }
      return false;
    }
  }
  return true;
}

double eval_curve_points(const std::vector<CurvePoint>& points, double x) {
  if (points.empty()) return std::max(0.0, x);
  if (x <= points.front().x) return points.front().y;
  if (x >= points.back().x) return points.back().y;
  for (size_t i = 1; i < points.size(); ++i) {
    if (x <= points[i].x) {
      const CurvePoint& a = points[i - 1];
      const CurvePoint& b = points[i];
      const double t = (x - a.x) / (b.x - a.x);
      return a.y + (b.y - a.y) * t;
    }
  }
  return points.back().y;
}

Vec3 hue_shift_rgb(Vec3 rgb, double shift_degrees) {
  const double r = std::max(0.0, rgb.x), g = std::max(0.0, rgb.y),
               b = std::max(0.0, rgb.z);
  if (!(shift_degrees != 0.0)) return {r, g, b};
  Hsl hsl = rgb_to_hsl(r, g, b);
  if (!(hsl.s > 0.0)) return {r, g, b};
  const double mx = std::max(r, std::max(g, b));
  hsl.h = std::fmod(hsl.h + shift_degrees, 360.0);
  if (hsl.h < 0.0) hsl.h += 360.0;
  const Vec3 shifted = hsl_to_rgb(hsl);
  return {std::max(0.0, shifted.x * mx), std::max(0.0, shifted.y * mx),
          std::max(0.0, shifted.z * mx)};
}

namespace {

std::string trim_lut_line(const std::string& line) {
  size_t begin = 0, end = line.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(line[begin])))
    ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(line[end - 1])))
    --end;
  return line.substr(begin, end - begin);
}

bool parse_lut_header(const std::string& line, bool* is_3d, int* size,
                      Vec3* domain_min, Vec3* domain_max, std::string* err,
                      int line_no) {
  const std::string trimmed = trim_lut_line(line);
  if (trimmed.empty() || trimmed[0] == '#') return true;
  std::istringstream stream(trimmed);
  std::string key;
  stream >> key;
  if (key == "TITLE") return true;
  if (key == "LUT_1D_SIZE" || key == "LUT_3D_SIZE") {
    if (*size > 0) {
      if (err) *err = "line " + std::to_string(line_no) + ": duplicate LUT size";
      return false;
    }
    long long value = 0;
    if (!(stream >> value) || value < 2) {
      if (err) *err = "line " + std::to_string(line_no) + ": expected a size >= 2";
      return false;
    }
    const bool is_3d_entry = key == "LUT_3D_SIZE";
    const long long cap = is_3d_entry ? kLutMax3dSize : kLutMax1dSize;
    if (value > cap) {
      if (err) {
        *err = "line " + std::to_string(line_no) + ": size " +
               std::to_string(value) + " exceeds the " + std::to_string(cap) +
               " cap";
      }
      return false;
    }
    *is_3d = is_3d_entry;
    *size = int(value);
    return true;
  }
  if (key == "DOMAIN_MIN" || key == "DOMAIN_MAX") {
    Vec3 v;
    if (!(stream >> v.x >> v.y >> v.z) || !std::isfinite(v.x) ||
        !std::isfinite(v.y) || !std::isfinite(v.z)) {
      if (err) *err = "line " + std::to_string(line_no) + ": expected three finite numbers";
      return false;
    }
    if (key == "DOMAIN_MIN") *domain_min = v;
    else *domain_max = v;
    return true;
  }
  return false;  // a numeric entry, handled by the caller
}

}  // namespace

bool parse_cube_lut(const std::string& text, LutTable* out, std::string* err) {
  if (!out) return false;
  std::string body = text;
  if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
      static_cast<unsigned char>(body[1]) == 0xBB &&
      static_cast<unsigned char>(body[2]) == 0xBF) {
    body.erase(0, 3);
  }
  LutTable table;
  bool is_3d = false;
  int size = 0;
  Vec3 domain_min{0.0, 0.0, 0.0};
  Vec3 domain_max{1.0, 1.0, 1.0};
  std::istringstream input(body);
  std::string line;
  int line_no = 0;
  while (std::getline(input, line)) {
    ++line_no;
    const std::string trimmed = trim_lut_line(line);
    if (trimmed.empty() || trimmed[0] == '#') continue;
    std::istringstream probe(trimmed);
    std::string key;
    probe >> key;
    if (key == "TITLE" || key == "LUT_1D_SIZE" || key == "LUT_3D_SIZE" ||
        key == "DOMAIN_MIN" || key == "DOMAIN_MAX") {
      if (!parse_lut_header(trimmed, &is_3d, &size, &domain_min, &domain_max,
                            err, line_no)) {
        return false;
      }
      continue;
    }
    std::istringstream row(trimmed);
    Vec3 entry;
    if (!(row >> entry.x >> entry.y >> entry.z) || !std::isfinite(entry.x) ||
        !std::isfinite(entry.y) || !std::isfinite(entry.z)) {
      if (err) {
        *err = "line " + std::to_string(line_no) +
               ": expected a known header or three finite numbers";
      }
      return false;
    }
    table.entries.push_back(entry);
  }
  if (size <= 0) {
    if (err) *err = "no LUT_1D_SIZE or LUT_3D_SIZE declaration";
    return false;
  }
  if (!(domain_max.x > domain_min.x) || !(domain_max.y > domain_min.y) ||
      !(domain_max.z > domain_min.z)) {
    if (err) *err = "DOMAIN_MAX must be greater than DOMAIN_MIN on every axis";
    return false;
  }
  const size_t expected =
      is_3d ? size_t(size) * size_t(size) * size_t(size) : size_t(size);
  if (table.entries.size() != expected) {
    if (err) {
      *err = "expected " + std::to_string(expected) + " entries, got " +
             std::to_string(table.entries.size());
    }
    return false;
  }
  table.is_3d = is_3d;
  table.size = size;
  table.domain_min = domain_min;
  table.domain_max = domain_max;
  *out = std::move(table);
  return true;
}

bool load_cube_lut(const std::string& path, LutTable* out, std::string* err) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    if (err) *err = "cannot open '" + path + "'";
    return false;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  if (!file.good() && !file.eof()) {
    if (err) *err = "cannot read '" + path + "'";
    return false;
  }
  std::string parse_error;
  if (!parse_cube_lut(buffer.str(), out, &parse_error)) {
    if (err) *err = "'" + path + "': " + parse_error;
    return false;
  }
  return true;
}

Vec3 sample_lut(const LutTable& table, Vec3 value) {
  if (table.size <= 0 || table.entries.empty()) return value;
  const double span_x = table.domain_max.x - table.domain_min.x;
  const double span_y = table.domain_max.y - table.domain_min.y;
  const double span_z = table.domain_max.z - table.domain_min.z;
  if (!(span_x > 0.0) || !(span_y > 0.0) || !(span_z > 0.0)) return value;
  const double tx = std::clamp((value.x - table.domain_min.x) / span_x, 0.0, 1.0);
  const double ty = std::clamp((value.y - table.domain_min.y) / span_y, 0.0, 1.0);
  const double tz = std::clamp((value.z - table.domain_min.z) / span_z, 0.0, 1.0);
  const double edge = double(table.size - 1);
  const auto lerp = [](const Vec3& a, const Vec3& b, double f) {
    return a + (b - a) * f;
  };
  if (!table.is_3d) {
    // A 1D `.cube` stores one triple per input step; each output channel is
    // its own curve, so sample R by the red input, G by green, B by blue.
    const auto sample_channel = [&](double t, int channel) {
      const double p = t * edge;
      const int i0 = int(std::floor(p));
      const int i1 = std::min(i0 + 1, table.size - 1);
      const double f = p - double(i0);
      const Vec3& a = table.entries[size_t(i0)];
      const Vec3& b = table.entries[size_t(i1)];
      const double av = channel == 0 ? a.x : channel == 1 ? a.y : a.z;
      const double bv = channel == 0 ? b.x : channel == 1 ? b.y : b.z;
      return av + (bv - av) * f;
    };
    return Vec3{sample_channel(tx, 0), sample_channel(ty, 1),
                sample_channel(tz, 2)};
  }
  const int n = table.size;
  const double x = tx * edge;
  const double y = ty * edge;
  const double z = tz * edge;
  const int x0 = int(std::floor(x)), y0 = int(std::floor(y)),
            z0 = int(std::floor(z));
  const int x1 = std::min(x0 + 1, n - 1), y1 = std::min(y0 + 1, n - 1),
            z1 = std::min(z0 + 1, n - 1);
  const auto index = [n](int xi, int yi, int zi) {
    return size_t(xi) + size_t(yi) * size_t(n) + size_t(zi) * size_t(n) * size_t(n);
  };
  const double fx = x - double(x0), fy = y - double(y0), fz = z - double(z0);
  const Vec3 c00 = lerp(table.entries[index(x0, y0, z0)],
                        table.entries[index(x1, y0, z0)], fx);
  const Vec3 c10 = lerp(table.entries[index(x0, y1, z0)],
                        table.entries[index(x1, y1, z0)], fx);
  const Vec3 c01 = lerp(table.entries[index(x0, y0, z1)],
                        table.entries[index(x1, y0, z1)], fx);
  const Vec3 c11 = lerp(table.entries[index(x0, y1, z1)],
                        table.entries[index(x1, y1, z1)], fx);
  const Vec3 c0 = lerp(c00, c10, fy);
  const Vec3 c1 = lerp(c01, c11, fy);
  return lerp(c0, c1, fz);
}

double bloom_spread_px(double spread, int w, int h, bool scale_with_film_size) {
  const double reference =
      scale_with_film_size ? double(std::max(w, h)) : kBloomReferenceLength;
  return std::max(0.0, spread) * reference;
}

int bloom_level_count(double spread_start, double spread_end, int max_levels) {
  if (max_levels < 1) return 0;
  if (!(spread_start > 0.0) || !(spread_end > spread_start)) return 1;
  const double ratio = spread_end / spread_start;
  int levels = int(std::ceil(std::log2(ratio))) + 1;
  if (levels < 1) levels = 1;
  if (levels > max_levels) levels = max_levels;
  return levels;
}

int bloom_mip_capacity(int w, int h) {
  int lw = std::max(1, w / 4), lh = std::max(1, h / 4);
  int levels = 1;
  while (levels < 12 && (lw > 1 || lh > 1)) {
    lw = std::max(1, lw / 2);
    lh = std::max(1, lh / 2);
    ++levels;
  }
  return levels;
}

double glare_ray_angle_deg(double angle_deg, int ray, int ray_amount) {
  if (ray_amount <= 0) return angle_deg;
  double angle = angle_deg + 180.0 * double(ray) / double(ray_amount);
  angle = std::fmod(angle, 360.0);
  if (angle < 0.0) angle += 360.0;
  return angle;
}

int glare_fan_sample_count(double angle_blur_deg) {
  if (!(angle_blur_deg > 0.0)) return 1;
  // Roughly one sub-ray per 5° of fan width, with a 3-sample floor for any
  // nonzero width and a 17-sample ceiling. The step is ours (design/63 §7).
  const int steps = int(std::ceil(angle_blur_deg / 5.0));
  return std::max(3, std::min(17, steps + 1));
}

double flare_aperture_weight(double nx, double ny, double aspect, int blades,
                             double rotation_deg, double roundedness) {
  if (!(aspect > 0.0)) aspect = 1.0;
  roundedness = std::max(0.0, std::min(1.0, roundedness));
  const double x = nx / aspect, y = ny;
  const double r = std::sqrt(x * x + y * y);
  if (!(r > 0.0)) return 1.0;
  double boundary = 1.0;
  if (blades >= 3) {
    const double pi = 3.14159265358979323846;
    const double sector = 2.0 * pi / double(blades);
    const double rotation = rotation_deg * pi / 180.0;
    double local = std::fmod(std::atan2(y, x) - rotation, sector);
    if (local < 0.0) local += sector;
    // Regular polygon with inradius 1, then blend toward the circle.
    const double polygon = std::cos(pi / double(blades)) /
                           std::cos(local - pi / double(blades));
    boundary = polygon * (1.0 - roundedness) + roundedness;
  }
  const double t = r / std::max(boundary, 1e-6);
  // One soft rim; the 0.9..1.0 band is ours (design/64 PF4).
  constexpr double kRim = 0.9;
  if (t <= kRim) return 1.0;
  if (t >= 1.0) return 0.0;
  const double s = (t - kRim) / (1.0 - kRim);
  return 1.0 - s * s * (3.0 - 2.0 * s);
}

double aces_tonemap(double x) {
  x = std::max(0.0, x);
  const double num = x * (2.51 * x + 0.03);
  const double den = x * (2.43 * x + 0.59) + 0.14;
  return std::max(0.0, std::min(1.0, num / den));
}

double srgb709_encode(double x) {
  x = std::max(0.0, x);
  const double linear_cut = 0.0031308;
  if (x <= linear_cut) return 12.92 * x;
  return 1.055 * std::pow(x, 1.0 / 2.4) - 0.055;
}

double filmic_encode(double x) {
  x = std::max(0.0, x);
  // Hable's published filmic fit, normalized so W = 11.2 maps to white.
  constexpr double A = 0.15, B = 0.50, C = 0.10, D = 0.20, E = 0.02, F = 0.30;
  constexpr double W = 11.2;
  const auto curve = [](double v) {
    return (v * (A * v + C * B) + D * E) / (v * (A * v + B) + D * F) - E / F;
  };
  return std::max(0.0, std::min(1.0, curve(x) / curve(W)));
}

static Vec3 mul3(const double (&m)[3][3], const Vec3& v) {
  return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
          m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
          m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
}

Vec3 agx_encode_rgb(Vec3 linear) {
  // The published AgX transform (Blender/Filament, Rec.2020 primaries):
  // sRGB→Rec.2020 → inset → log2 range → default contrast polynomial →
  // outset → 2.2 gamma → Rec.2020→sRGB → display clamp. Matrices are
  // row-major transcriptions of the published column-major constants.
  constexpr double kSrgbTo2020[3][3] = {
      {0.6274, 0.3293, 0.0433},
      {0.0691, 0.9195, 0.0113},
      {0.0164, 0.0880, 0.8956}};
  constexpr double kInset[3][3] = {
      {0.856627153315983, 0.0951212405381588, 0.0482516061458583},
      {0.137318972929847, 0.761241990602591, 0.101439036467562},
      {0.11189821299995, 0.0767994186031903, 0.811302368396859}};
  constexpr double kOutset[3][3] = {
      {1.1271005818144368, -0.11060664309660323, -0.016493938717834573},
      {-0.1413297634984383, 1.157823702216272, -0.016493938717834257},
      {-0.14132976349843826, -0.11060664309660294, 1.2519364065950405}};
  constexpr double k2020ToSrgb[3][3] = {
      {1.6605, -0.5876, -0.0728},
      {-0.1246, 1.1329, -0.0083},
      {-0.0182, -0.1006, 1.1187}};
  constexpr double kMinEv = -12.47393, kMaxEv = 4.026069;
  Vec3 v = mul3(kInset, mul3(kSrgbTo2020, linear));
  // The log range is -10..6.5 stops around 0.18 middle grey.
  v = {std::log2(std::max(1.0e-10, v.x)), std::log2(std::max(1.0e-10, v.y)),
       std::log2(std::max(1.0e-10, v.z))};
  const auto norm = [](double x) {
    return std::max(0.0, std::min(1.0, (x - kMinEv) / (kMaxEv - kMinEv)));
  };
  const auto contrast = [](double x) {
    return 15.5 * std::pow(x, 5) - 40.14 * std::pow(x, 4) +
           31.96 * std::pow(x, 3) - 6.868 * x * x + 0.4298 * x - 0.00232;
  };
  v = {contrast(norm(v.x)), contrast(norm(v.y)), contrast(norm(v.z))};
  v = mul3(kOutset, v);
  v = {std::pow(std::max(0.0, v.x), 2.2), std::pow(std::max(0.0, v.y), 2.2),
       std::pow(std::max(0.0, v.z), 2.2)};
  v = mul3(k2020ToSrgb, v);
  return {std::max(0.0, std::min(1.0, v.x)), std::max(0.0, std::min(1.0, v.y)),
          std::max(0.0, std::min(1.0, v.z))};
}

bool build_post_settings(const Scene& scene, PostSettings* out, std::string* err) {
  *out = PostSettings{};
  if (const Item* ks = scene.find_first("KernelSettings")) {
    const double exposure = scene.eval_float(*ks, "exposure", 1.0);
    if (exposure < 0.0) {
      if (err) *err = "KernelSettings.exposure: expected a non-negative value";
      return false;
    }
    out->exposure = exposure;

    const std::string display = scene.eval_string(*ks, "display", "sRGB");
    const std::string canonical = canonical_display(display);
    if (canonical.empty()) {
      if (err) *err = "KernelSettings.display: '" + display +
                      "' is unsupported (supported: Linear, sRGB, ACES, "
                      "sRGB709, Filmic, AgX)";
      return false;
    }
    out->display = canonical;
    out->dither = scene.eval_bool(*ks, "dither", false);
    if (!read_range(scene, *ks, "ditherStrength", 1.0, 0.0, 1.0,
                    &out->dither_strength, err))
      return false;
  }

  // PF4: copy the render camera's aperture so the primary highlight uses the
  // same blade shape as DOF. Selection follows CameraForm: an empty
  // KernelSettings.camera means the first Camera item.
  const Item* camera = nullptr;
  if (const Item* ks = scene.find_first("KernelSettings")) {
    const std::string selected = scene.eval_string(*ks, "camera", "");
    if (selected.empty()) {
      camera = scene.find_first("Camera");
    } else {
      for (const Item& it : scene.items) {
        if (it.type == "Camera" && it.name == selected) {
          camera = &it;
          break;
        }
      }
    }
  } else {
    camera = scene.find_first("Camera");
  }
  if (camera) {
    const double aspect = scene.eval_float(*camera, "apertureAspect", 1.0);
    if (!(aspect > 0.0)) {
      if (err) {
        *err = "Camera '" + camera->name +
               "'.apertureAspect: expected a positive ratio";
      }
      return false;
    }
    out->flare_aperture_aspect = aspect;
    const long long blades = scene.eval_int(*camera, "apertureBlades", 0);
    if (blades != 0 && (blades < 3 || blades > 64)) {
      if (err) {
        *err = "Camera '" + camera->name +
               "'.apertureBlades: expected 0 or 3..64";
      }
      return false;
    }
    out->flare_aperture_blades = int(blades);
    out->flare_aperture_rotation =
        scene.eval_float(*camera, "apertureRotation", 0.0);
    const double rounded =
        scene.eval_float(*camera, "apertureRoundedness", 0.0);
    if (!(rounded >= 0.0 && rounded <= 1.0)) {
      if (err) {
        *err = "Camera '" + camera->name +
               "'.apertureRoundedness: expected 0..1";
      }
      return false;
    }
    out->flare_aperture_roundedness = rounded;
  }

  int denoise = 0, hot = 0, clamp = 0, warp = 0, blur = 0, bloom = 0,
      glare = 0, ca = 0, vignette = 0, sharpen = 0, white_balance = 0,
      curve = 0, lut = 0, fog = 0, flare = 0, dither = 0;
  for (const Item& item : scene.items) {
    const bool enabled = scene.eval_bool(item, "enabled", true);
    if (item.type == "Denoise") {
      if (!enabled) continue;
      if (++denoise > 1) {
        if (err) *err = "duplicate Denoise post layer";
        return false;
      }
      out->denoise = true;
      if (!read_range(scene, item, "strength", 0.5, 0.0, 1.0,
                      &out->denoise_strength, err))
        return false;
      const std::string method = scene.eval_string(item, "method", "auto");
      if (method != "auto" && method != "oidn" && method != "atrous" &&
          method != "metalfx") {
        if (err) {
          *err = "post layer '" + item.name +
                 ".method': expected auto, oidn, atrous, or metalfx";
        }
        return false;
      }
      out->denoise_method = method;
      const std::string quality = scene.eval_string(item, "quality", "fast");
      if (quality != "fast" && quality != "balanced" && quality != "high") {
        if (err) {
          *err = "post layer '" + item.name +
                 ".quality': expected fast, balanced, or high";
        }
        return false;
      }
      out->denoise_quality = quality;
      const std::string device = scene.eval_string(item, "device", "auto");
      if (device != "auto" && device != "cpu" && device != "metal") {
        if (err) {
          *err = "post layer '" + item.name +
                 ".device': expected auto, cpu, or metal";
        }
        return false;
      }
      out->denoise_device = device;
      // F5 guide policy. "auto" is the historical behavior; "off" forces the
      // color-only A/B arm and "on" makes the guide request explicit.
      const std::string guides = scene.eval_string(item, "guides", "auto");
      if (guides != "auto" && guides != "on" && guides != "off") {
        if (err) {
          *err = "post layer '" + item.name +
                 ".guides': expected auto, on, or off";
        }
        return false;
      }
      out->denoise_guides = guides;
    } else if (item.type == "HotPixels") {
      if (!enabled) continue;
      if (++hot > 1) {
        if (err) *err = "duplicate HotPixels post layer";
        return false;
      }
      out->hot_pixels = true;
      if (!read_positive(scene, item, "threshold", 4.0, &out->hot_pixel_threshold, err))
        return false;
    } else if (item.type == "Clamp") {
      if (!enabled) continue;
      if (++clamp > 1) {
        if (err) *err = "duplicate Clamp post layer";
        return false;
      }
      out->clamp = true;
      if (!read_positive(scene, item, "max", 8.0, &out->clamp_max, err)) return false;
    } else if (item.type == "WarpRgb") {
      if (!enabled) continue;
      if (++warp > 1) {
        if (err) *err = "duplicate WarpRgb post layer";
        return false;
      }
      out->warp_rgb = true;
      if (!read_range(scene, item, "amount", kWarpDefaultAmount, 0.0,
                      kWarpMaxAmount, &out->warp_amount, err))
        return false;
      if (!read_range(scene, item, "warpRed", kWarpDefaultRed, 0.0,
                      kWarpMaxChannelWeight, &out->warp_red, err))
        return false;
      if (!read_range(scene, item, "warpGreen", kWarpDefaultGreen, 0.0,
                      kWarpMaxChannelWeight, &out->warp_green, err))
        return false;
      if (!read_range(scene, item, "warpBlue", kWarpDefaultBlue, 0.0,
                      kWarpMaxChannelWeight, &out->warp_blue, err))
        return false;
      if (!read_range(scene, item, "direction", 0.0,
                      -kWarpMaxDirectionDegrees, kWarpMaxDirectionDegrees,
                      &out->warp_direction, err))
        return false;
      if (!read_range(scene, item, "smoothing", 1.0, 0.0,
                      kWarpMaxSmoothingPx, &out->warp_smoothing, err))
        return false;
      const std::string wrap = scene.eval_string(item, "wrap", "clamp");
      if (!parse_warp_wrap(wrap, &out->warp_wrap)) {
        if (err) {
          *err = "post layer '" + item.name +
                 ".wrap': expected clamp, repeat, or reflect";
        }
        return false;
      }
      if (!read_range(scene, item, "channelSpread", 0.0,
                      -kWarpMaxChannelSpreadDegrees,
                      kWarpMaxChannelSpreadDegrees, &out->warp_channel_spread,
                      err))
        return false;
      if (!read_range(scene, item, "channelPhase", 0.0, 0.0,
                      kWarpMaxChannelPhase, &out->warp_channel_phase, err))
        return false;
      if (!read_range(scene, item, "ripple", 0.0, 0.0, kWarpMaxRipple,
                      &out->warp_ripple, err))
        return false;
      if (!read_range(scene, item, "ripplePeriod", kWarpDefaultRipplePeriod,
                      kWarpMinRipplePeriod, kWarpMaxRipplePeriod,
                      &out->warp_ripple_period, err))
        return false;
      if (!read_range(scene, item, "ripplePhase", 0.0, 0.0,
                      kWarpMaxRipplePhaseDegrees, &out->warp_ripple_phase,
                      err))
        return false;
      if (!read_range(scene, item, "rippleFalloff", 0.0, 0.0,
                      kWarpMaxRippleFalloff, &out->warp_ripple_falloff, err))
        return false;
    } else if (item.type == "Blur") {
      if (!enabled) continue;
      if (++blur > 1) {
        if (err) *err = "duplicate Blur post layer";
        return false;
      }
      out->blur = true;
      // PC1: pixel-space Gaussian; sigma 0 is the identity, and maxRadius 0
      // selects the automatic ceil(3·sigma) truncation.
      if (!read_range(scene, item, "sigma", 0.0, 0.0, kBlurMaxSigma,
                      &out->blur_sigma, err))
        return false;
      const long long radius = scene.eval_int(item, "maxRadius", 0);
      if (radius < 0 || radius > kBlurMaxRadius) {
        if (err) {
          *err = "post layer '" + item.name +
                 ".maxRadius': expected 0.." +
                 std::to_string(kBlurMaxRadius);
        }
        return false;
      }
      out->blur_max_radius = int(radius);
    } else if (item.type == "Bloom") {
      if (!enabled) continue;
      if (++bloom > 1) {
        if (err) *err = "duplicate Bloom post layer";
        return false;
      }
      out->bloom = true;
      // PF2: normalized power plus the recorded spread pair. `power = 0` is the
      // layer's identity gate.
      if (!read_range(scene, item, "power", 0.0, 0.0, 1.0,
                      &out->bloom_power, err))
        return false;
      if (!read_positive(scene, item, "spreadStart", kBloomDefaultSpreadStart,
                         &out->bloom_spread_start, err))
        return false;
      if (!read_positive(scene, item, "spreadEnd", kBloomDefaultSpreadEnd,
                         &out->bloom_spread_end, err))
        return false;
      if (!(out->bloom_spread_end > out->bloom_spread_start)) {
        if (err) {
          *err = "post layer '" + item.name +
                 ".spreadEnd': expected a value greater than spreadStart";
        }
        return false;
      }
      if (!read_range(scene, item, "spectralIntensity", 0.0, 0.0, 1.0,
                      &out->bloom_spectral_intensity, err))
        return false;
      if (!read_range(scene, item, "spectralShift", 0.0, -1.0e6, 1.0e6,
                      &out->bloom_spectral_shift, err))
        return false;
      if (!read_range(scene, item, "minBrightness", 1.0, 0.0, 1.0e6,
                      &out->bloom_min_brightness, err))
        return false;
      out->bloom_scale_with_film_size =
          scene.eval_bool(item, "scaleWithFilmSize", true);
      const Vec3 tint = scene.eval_vec3(item, "tint", Vec3{1.0, 1.0, 1.0});
      const double tint_c[3] = {tint.x, tint.y, tint.z};
      for (double c : tint_c) {
        if (!(std::isfinite(c) && c >= 0.0 && c <= 1.0e6)) {
          if (err) {
            *err = "post layer '" + item.name +
                   ".tint': expected each component in 0..1e6";
          }
          return false;
        }
      }
      out->bloom_tint = tint;
    } else if (item.type == "Glare") {
      if (!enabled) continue;
      if (++glare > 1) {
        if (err) *err = "duplicate Glare post layer";
        return false;
      }
      out->glare = true;
      if (!read_range(scene, item, "power", 0.0, 0.0, 1.0,
                      &out->glare_power, err))
        return false;
      const long long rays = scene.eval_int(item, "rayAmount",
                                            kGlareDefaultRayAmount);
      if (rays < 1 || rays > 64) {
        if (err) {
          *err = "post layer '" + item.name +
                 ".rayAmount': expected 1..64";
        }
        return false;
      }
      out->glare_ray_amount = int(rays);
      if (!read_range(scene, item, "angle", kGlareDefaultAngleDegrees,
                      -1.0e6, 1.0e6, &out->glare_angle, err))
        return false;
      if (!read_range(scene, item, "angleBlur",
                      kGlareDefaultAngleBlurDegrees, 0.0, 180.0,
                      &out->glare_angle_blur, err))
        return false;
      if (!read_positive(scene, item, "spreadStart", kBloomDefaultSpreadStart,
                         &out->glare_spread_start, err))
        return false;
      if (!read_positive(scene, item, "spreadEnd", kBloomDefaultSpreadEnd,
                         &out->glare_spread_end, err))
        return false;
      if (!(out->glare_spread_end > out->glare_spread_start)) {
        if (err) {
          *err = "post layer '" + item.name +
                 ".spreadEnd': expected a value greater than spreadStart";
        }
        return false;
      }
      if (!read_range(scene, item, "spectralIntensity", 0.0, 0.0, 1.0,
                      &out->glare_spectral_intensity, err))
        return false;
      if (!read_range(scene, item, "spectralShift", 0.0, -1.0e6, 1.0e6,
                      &out->glare_spectral_shift, err))
        return false;
      if (!read_range(scene, item, "minBrightness", 1.0, 0.0, 1.0e6,
                      &out->glare_min_brightness, err))
        return false;
      out->glare_scale_with_film_size =
          scene.eval_bool(item, "scaleWithFilmSize", true);
      const Vec3 tint = scene.eval_vec3(item, "tint", Vec3{1.0, 1.0, 1.0});
      const double tint_c[3] = {tint.x, tint.y, tint.z};
      for (double c : tint_c) {
        if (!(std::isfinite(c) && c >= 0.0 && c <= 1.0e6)) {
          if (err) {
            *err = "post layer '" + item.name +
                   ".tint': expected each component in 0..1e6";
          }
          return false;
        }
      }
      out->glare_tint = tint;
    } else if (item.type == "ChromaAberration") {
      if (!enabled) continue;
      if (++ca > 1) {
        if (err) *err = "duplicate ChromaAberration post layer";
        return false;
      }
      out->chroma_aberration = true;
      // PF1: normalized split, 1.0 reaches the frame corner.
      if (!read_range(scene, item, "amount", 0.10, 0.0, 1.0,
                      &out->chroma_amount, err))
        return false;
      // PF5: the inline uniform mask is the fallback; a graph link into
      // `mask` takes precedence and samples a procedural texture per pixel.
      if (!read_range(scene, item, "mask", 1.0, 0.0, 1.0, &out->chroma_mask,
                      err))
        return false;
      if (const Link* mask = scene.link_into({item.id, "mask"})) {
        PlanTexture tex;
        if (!resolve_post_texture_link(scene, item, *mask, "mask", &tex, err))
          return false;
        if (tex.kind == kTextureImage) {
          if (err) {
            *err = "post layer '" + item.name +
                   ".mask': image masks are not supported yet; use a "
                   "procedural texture (TexConstant/TexChecker/TexNoise) or "
                   "the inline mask channel";
          }
          return false;
        }
        out->chroma_mask_texture = tex;
      }
    } else if (item.type == "Vignette") {
      if (!enabled) continue;
      if (++vignette > 1) {
        if (err) *err = "duplicate Vignette post layer";
        return false;
      }
      out->vignette = true;
      // PF7: normalized strength; 0 is the identity and 1 reaches the display
      // floor at the frame corner.
      if (!read_range(scene, item, "strength", 0.0, 0.0, 1.0,
                      &out->vignette_strength, err))
        return false;
    } else if (item.type == "Sharpen") {
      if (!enabled) continue;
      if (++sharpen > 1) {
        if (err) *err = "duplicate Sharpen post layer";
        return false;
      }
      out->sharpen = true;
      // PC1: unsharp amount 0 is the identity; sigma and threshold are ours.
      if (!read_range(scene, item, "amount", 0.0, 0.0, 1.0,
                      &out->sharpen_amount, err))
        return false;
      if (!read_range(scene, item, "sigma", 1.0, 0.01, kBlurMaxSigma,
                      &out->sharpen_sigma, err))
        return false;
      if (!read_range(scene, item, "threshold", 0.0, 0.0, 1.0e6,
                      &out->sharpen_threshold, err))
        return false;
    } else if (item.type == "WhiteBalance") {
      if (!enabled) continue;
      if (++white_balance > 1) {
        if (err) *err = "duplicate WhiteBalance post layer";
        return false;
      }
      out->white_balance = true;
      // PC8 mode: "manual" (default, PC2) or "auto" (grey-world, strength
      // 0..1). The manual color is range checked in both modes so an
      // authored invalid value never passes silently; auto ignores it.
      const std::string mode =
          scene.eval_string(item, "mode", "manual");
      if (mode != "manual" && mode != "auto") {
        if (err) {
          *err = "post layer '" + item.name +
                 ".mode': expected 'manual' or 'auto'";
        }
        return false;
      }
      out->white_balance_mode = mode;
      if (!read_range(scene, item, "strength", 1.0, 0.0, 1.0,
                      &out->white_balance_strength, err))
        return false;
      // PC2 manual white point: the linear-light color that becomes white.
      // Each component must be positive.
      const Vec3 white = scene.eval_vec3(item, "color", Vec3{1.0, 1.0, 1.0});
      const double comps[3] = {white.x, white.y, white.z};
      for (double c : comps) {
        if (!(c >= 0.001 && c <= 1000.0)) {
          if (err) {
            *err = "post layer '" + item.name +
                   ".color': expected each component in 0.001..1000";
          }
          return false;
        }
      }
      out->white_balance_color = white;
    } else if (item.type == "Curve") {
      if (!enabled) continue;
      if (++curve > 1) {
        if (err) *err = "duplicate Curve post layer";
        return false;
      }
      out->curve = true;
      // PC2 grading curve; every knob defaults to the identity.
      if (!read_range(scene, item, "exposure", 0.0, -kCurveMaxExposureStops,
                      kCurveMaxExposureStops, &out->curve_exposure, err))
        return false;
      if (!read_range(scene, item, "contrast", 0.0, -1.0, 1.0,
                      &out->curve_contrast, err))
        return false;
      if (!read_range(scene, item, "saturation", 1.0, 0.0, 2.0,
                      &out->curve_saturation, err))
        return false;
      const Vec3 rgb = scene.eval_vec3(item, "rgbCurve", Vec3{1.0, 1.0, 1.0});
      const double comps[3] = {rgb.x, rgb.y, rgb.z};
      for (double c : comps) {
        if (!(c >= kCurveMinGamma && c <= kCurveMaxGamma)) {
          if (err) {
            *err = "post layer '" + item.name +
                   ".rgbCurve': expected each component in 0.1..10";
          }
          return false;
        }
      }
      out->curve_rgb = rgb;
      // PC8 control-point curves: string channels of `"x,y x,y ..."` pairs.
      // Absent/empty is the identity. Master and per-channel curves read
      // linear-light values; the hue curve reads degrees and shifts degrees.
      const auto read_points = [&](const char* channel,
                                   std::vector<CurvePoint>* out_points,
                                   double x_lo, double x_hi, double y_lo,
                                   double y_hi) {
        const std::string text = scene.eval_string(item, channel, "");
        std::string parse_error;
        if (!parse_curve_points(text, out_points, &parse_error)) {
          if (err) {
            *err = "post layer '" + item.name + "." + channel + "': " +
                   parse_error;
          }
          return false;
        }
        for (const CurvePoint& point : *out_points) {
          if (!(point.x >= x_lo && point.x <= x_hi) ||
              !(point.y >= y_lo && point.y <= y_hi)) {
            if (err) {
              *err = "post layer '" + item.name + "." + channel +
                     "': expected x in " + std::to_string(x_lo) + ".." +
                     std::to_string(x_hi) + " and y in " +
                     std::to_string(y_lo) + ".." + std::to_string(y_hi);
            }
            return false;
          }
        }
        return true;
      };
      if (!read_points("points", &out->curve_points, 0.0,
                       kCurveMaxCoordinate, 0.0, kCurveMaxCoordinate))
        return false;
      if (!read_points("redPoints", &out->curve_red, 0.0, kCurveMaxCoordinate,
                       0.0, kCurveMaxCoordinate))
        return false;
      if (!read_points("greenPoints", &out->curve_green, 0.0,
                       kCurveMaxCoordinate, 0.0, kCurveMaxCoordinate))
        return false;
      if (!read_points("bluePoints", &out->curve_blue, 0.0,
                       kCurveMaxCoordinate, 0.0, kCurveMaxCoordinate))
        return false;
      if (!read_points("huePoints", &out->curve_hue, 0.0, 360.0, -360.0,
                       360.0))
        return false;
    } else if (item.type == "Lut") {
      if (!enabled) continue;
      if (++lut > 1) {
        if (err) *err = "duplicate Lut post layer";
        return false;
      }
      out->lut = true;
      if (!read_range(scene, item, "amount", 1.0, 0.0, 1.0,
                      &out->lut_amount, err))
        return false;
      const std::string path = scene.eval_string(item, "file", "");
      if (path.empty()) {
        if (err) *err = "post layer '" + item.name + ".file': expected a .cube path";
        return false;
      }
      auto table = std::make_shared<LutTable>();
      std::string load_error;
      if (!load_cube_lut(path, table.get(), &load_error)) {
        if (err) *err = "post layer '" + item.name + ".file': " + load_error;
        return false;
      }
      out->lut_table = std::move(table);
    } else if (item.type == "Fog") {
      if (!enabled) continue;
      if (++fog > 1) {
        if (err) *err = "duplicate Fog post layer";
        return false;
      }
      out->fog = true;
      // PC4: linear in-scatter color; each component is non-negative and
      // may exceed 1 (HDR fog is a legitimate authored value).
      const Vec3 color = scene.eval_vec3(item, "color", Vec3{0.5, 0.5, 0.5});
      const double comps[3] = {color.x, color.y, color.z};
      for (double c : comps) {
        if (!(c >= 0.0 && c <= 1.0e6)) {
          if (err) {
            *err = "post layer '" + item.name +
                   ".color': expected each component in 0..1e6";
          }
          return false;
        }
      }
      out->fog_color = color;
      if (!read_range(scene, item, "density", 0.0, 0.0, kFogMaxDensity,
                      &out->fog_density, err))
        return false;
      if (!read_range(scene, item, "start", 0.0, 0.0, kFogMaxStart,
                      &out->fog_start, err))
        return false;
      // PC7: exponential height falloff from the world-position guide. Both
      // channels default to identity (0 falloff means no height term).
      if (!read_range(scene, item, "height", 0.0, -kFogMaxHeight,
                      kFogMaxHeight, &out->fog_height, err))
        return false;
      if (!read_range(scene, item, "heightFalloff", 0.0, 0.0,
                      kFogMaxHeightFalloff, &out->fog_height_falloff, err))
        return false;
    } else if (item.type == "LensFlare") {
      if (!enabled) continue;
      if (++flare > 1) {
        if (err) *err = "duplicate LensFlare post layer";
        return false;
      }
      out->lens_flare = true;
      // PF1: normalized strength; PF4 enforces the source-energy bound.
      if (!read_range(scene, item, "strength", 0.2, 0.0, 1.0,
                      &out->flare_strength, err))
        return false;
      // PF4: one scalar for the flare axis length and ghost spacing.
      if (!read_range(scene, item, "extent", kFlareDefaultExtent, 0.25, 4.0,
                      &out->flare_extent, err))
        return false;
      // PF1: post-exposure luminance floor.
      if (!read_range(scene, item, "minBrightness", 1.0, 0.0, 1e6,
                      &out->flare_min_brightness, err))
        return false;
    } else if (item.type == "Dither") {
      if (!enabled) continue;
      if (++dither > 1) {
        if (err) *err = "duplicate Dither post layer";
        return false;
      }
      out->dither = true;
      if (!read_range(scene, item, "strength", 1.0, 0.0, 1.0,
                      &out->dither_strength, err))
        return false;
    }
  }
  return true;
}

namespace {

// Total floats in a full bloom mip chain: quarter-res base plus every halved
// level until the smaller extent reaches 1.
size_t bloom_chain_floats(int w, int h) {
  int lw = std::max(1, w / 4), lh = std::max(1, h / 4);
  size_t total = size_t(lw) * size_t(lh) * 3;
  int levels = 1;
  while (levels < 12 && (lw > 1 || lh > 1)) {
    lw = std::max(1, lw / 2);
    lh = std::max(1, lh / 2);
    total += size_t(lw) * size_t(lh) * 3;
    ++levels;
  }
  return total;
}

}  // namespace

bool PostWorkspace::reserve(int w, int h) {
  if (w <= 0 || h <= 0) return false;
  const size_t count = size_t(w) * size_t(h) * 3;
  const size_t low = size_t(std::max(1, w / 4)) * size_t(std::max(1, h / 4)) * 3;
  const size_t mips = bloom_chain_floats(w, h);
  const size_t sources = size_t(kFlareMaxSources) * 5;
  const size_t luma = size_t(w) * size_t(h);
  const bool fits = sized_for(w, h);
  if (work.size() != count) work.resize(count);
  if (scratch.size() != count) scratch.resize(count);
  if (spatial_tmp.size() != count) spatial_tmp.resize(count);
  if (denoise_out.size() != count) denoise_out.resize(count);
  if (keep_post_linear && post_linear.size() != count) post_linear.resize(count);
  if (flare_low.size() != low) flare_low.resize(low);
  if (flare_scratch.size() != low) flare_scratch.resize(low);
  if (flare_sources.size() != sources) flare_sources.resize(sources);
  if (bloom_mips.size() != mips) bloom_mips.resize(mips);
  if (bloom_scratch.size() != low) bloom_scratch.resize(low);
  // PF3 glare uses a quarter-res seed (glare_scratch), a quarter-res streak
  // accumulator (glare_low), and the shared mip chain in bloom_mips.
  if (glare_low.size() != low) glare_low.resize(low);
  if (glare_scratch.size() != low) glare_scratch.resize(low);
  if (warp_luma.size() != luma) warp_luma.resize(luma);
  atrous.reserve(w, h);
  return fits;
}

bool PostWorkspace::sized_for(int w, int h) const {
  if (w <= 0 || h <= 0) return false;
  const size_t count = size_t(w) * size_t(h) * 3;
  const size_t low = size_t(std::max(1, w / 4)) * size_t(std::max(1, h / 4)) * 3;
  const size_t mips = bloom_chain_floats(w, h);
  const size_t sources = size_t(kFlareMaxSources) * 5;
  const size_t luma = size_t(w) * size_t(h);
  return work.capacity() >= count && scratch.capacity() >= count &&
         spatial_tmp.capacity() >= count && denoise_out.capacity() >= count &&
         flare_low.capacity() >= low && flare_scratch.capacity() >= low &&
         bloom_mips.capacity() >= mips && bloom_scratch.capacity() >= low &&
         glare_low.capacity() >= low && glare_scratch.capacity() >= low &&
         warp_luma.capacity() >= luma &&
         flare_sources.capacity() >= sources &&
         (!keep_post_linear || post_linear.capacity() >= count) &&
         atrous.noise.capacity() >= size_t(w) * size_t(h);
}

size_t PostWorkspace::capacity_floats() const {
  return work.capacity() + scratch.capacity() + spatial_tmp.capacity() +
         denoise_out.capacity() + post_linear.capacity() + flare_low.capacity() +
         flare_scratch.capacity() + bloom_mips.capacity() +
         bloom_scratch.capacity() + glare_low.capacity() +
         glare_scratch.capacity() + warp_luma.capacity() +
         flare_sources.capacity();
}

void apply_post_float(const float* linear_rgb, int w, int h,
                      const PostSettings& settings, float* out,
                      PostWorkspace* workspace) {
  apply_post_float(linear_rgb, w, h, settings, nullptr, out, workspace);
}

void apply_post_float(const float* linear_rgb, int w, int h,
                      const PostSettings& settings, const AtrousGuides* guides,
                      float* out, PostWorkspace* workspace) {
  PostWorkspace local;
  if (!workspace) workspace = &local;
  workspace->reserve(w, h);
  std::vector<float>& work = workspace->work;
  std::copy(linear_rgb, linear_rgb + work.size(), work.begin());
  apply_layers(workspace, w, h, settings, guides);
  if (workspace->keep_post_linear)
    workspace->post_linear.assign(work.begin(), work.end());
  apply_display(&work, settings);
  std::copy(work.begin(), work.end(), out);
}

void apply_post(const float* linear_rgb, int w, int h, const PostSettings& settings,
                unsigned char* out, PostWorkspace* workspace) {
  apply_post(linear_rgb, w, h, settings, nullptr, out, workspace);
}

void apply_post(const float* linear_rgb, int w, int h, const PostSettings& settings,
                const AtrousGuides* guides, unsigned char* out,
                PostWorkspace* workspace) {
  PostWorkspace local;
  if (!workspace) workspace = &local;
  workspace->reserve(w, h);
  std::vector<float>& work = workspace->work;
  std::copy(linear_rgb, linear_rgb + work.size(), work.begin());
  apply_layers(workspace, w, h, settings, guides);
  if (workspace->keep_post_linear)
    workspace->post_linear.assign(work.begin(), work.end());
  apply_display(&work, settings);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t(y) * w + x) * 3;
      const double bayer = (kBayer8[(y & 7) * 8 + (x & 7)] + 0.5) / 64.0;
      const double jitter = settings.dither
                                ? (bayer - 0.5) * (1.0 / 255.0) * settings.dither_strength
                                : 0.0;
      for (int c = 0; c < 3; ++c) {
        const double v = std::max(0.0, std::min(1.0, double(work[i + c]) + jitter));
        out[i + c] = static_cast<unsigned char>(v * 255.0 + 0.5);
      }
    }
  }
}

}  // namespace tetopath
