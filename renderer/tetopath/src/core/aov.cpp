// tetopath — Phase 4b AOV / render-pass plan.
//
// This file owns the closed pass vocabulary, the plan validation gates, and the
// host resolve rules. The transport backends write raw accumulation buffers;
// nothing here touches post/display state.
#include "tetopath/aov.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <set>
#include <string>
#include <vector>

namespace tetopath {
namespace {

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

bool ends_with_ci(const std::string& s, const std::string& suffix) {
  if (s.size() < suffix.size()) return false;
  return lower(s.substr(s.size() - suffix.size())) == lower(suffix);
}

std::string basename_of(const std::string& path) {
  const size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string dirname_of(const std::string& path) {
  const size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string stem_of(const std::string& path) {
  const std::string base = basename_of(path);
  const size_t dot = base.find_last_of('.');
  return dot == std::string::npos ? base : base.substr(0, dot);
}

std::string join_path(const std::string& dir, const std::string& file) {
  if (dir.empty()) return file;
  if (dir.back() == '/' || dir.back() == '\\') return dir + file;
  return dir + "/" + file;
}

bool is_tga(const std::string& path) { return ends_with_ci(path, ".tga"); }
bool is_exr(const std::string& path) { return ends_with_ci(path, ".exr"); }

struct RequestedPass {
  int channel = kAovBeauty;
  std::string path;
};

}  // namespace

const char* aov_channel_name(int channel) {
  switch (channel) {
    case kAovBeauty: return "beauty";
    case kAovNormal: return "normal";
    case kAovDepth: return "depth";
    case kAovMaterial: return "material";
    case kAovAlbedo: return "albedo";
    case kAovNoise: return "noise";
    case kAovVolumeDepth: return "volumeDepth";
    case kAovDensity: return "density";
    case kAovTemperature: return "temperature";
    case kAovFlame: return "flame";
    case kAovMotion: return "motion";
    case kAovPosition: return "position";
    default: return nullptr;
  }
}

int aov_channel_from_name(const std::string& name) {
  const std::string n = lower(trim(name));
  if (n == "beauty") return kAovBeauty;
  if (n == "normal") return kAovNormal;
  if (n == "depth") return kAovDepth;
  if (n == "material") return kAovMaterial;
  if (n == "albedo") return kAovAlbedo;
  if (n == "noise") return kAovNoise;
  if (n == "volumedepth") return kAovVolumeDepth;
  if (n == "density") return kAovDensity;
  if (n == "temperature") return kAovTemperature;
  if (n == "flame") return kAovFlame;
  if (n == "motion") return kAovMotion;
  if (n == "position") return kAovPosition;
  return -1;
}

void init_aov_buffers(AovBuffers* buffers, int width, int height, unsigned mask) {
  if (!buffers) return;
  buffers->clear();
  buffers->width = width;
  buffers->height = height;
  buffers->mask = mask & kAovBitAllKnown;
  const size_t pixels = size_t(width) * size_t(height);
  if (buffers->mask & kAovBitNormal) buffers->normal.assign(pixels * 3, 0.0f);
  if (buffers->mask & kAovBitDepth) buffers->depth.assign(pixels, 0.0f);
  if (buffers->mask & kAovBitMaterial) buffers->material.assign(pixels, -1.0f);
  if (buffers->mask & kAovBitAlbedo) buffers->albedo.assign(pixels * 3, 0.0f);
  // Noise is host-derived from the adaptive state, not accumulated by the
  // transport. It starts at 0 (gate off) and the render fills it when active.
  if (buffers->mask & kAovBitNoise) buffers->noise.assign(pixels, 0.0f);
  if (buffers->mask & kAovBitVolumeDepth)
    buffers->volume_depth.assign(pixels, 0.0f);
  if (buffers->mask & kAovBitDensity) buffers->density.assign(pixels, 0.0f);
  if (buffers->mask & kAovBitTemperature)
    buffers->temperature.assign(pixels, 0.0f);
  if (buffers->mask & kAovBitFlame) buffers->flame.assign(pixels, 0.0f);
  if (buffers->mask & kAovBitMotion) buffers->motion.assign(pixels * 2, 0.0f);
  if (buffers->mask & kAovBitPosition)
    buffers->position.assign(pixels * 3, 0.0f);
}

bool build_aov_plan(const Scene& scene, const std::string& beauty_out,
                    const std::string& cli_aovs, const std::string& aov_dir,
                    AovPlan* plan, std::string* err) {
  if (!plan) {
    if (err) *err = "build_aov_plan: null plan";
    return false;
  }
  *plan = AovPlan{};
  auto fail = [&](const std::string& msg) {
    if (err) *err = msg;
    return false;
  };

  // Phase 4b deliberately supports one output object. Multiple outputs would
  // need independent sample budgets / post stacks and are not implemented.
  if (scene.outputs.size() > 1) {
    return fail("outputs: Phase 4b supports at most one output");
  }
  const Output* output = scene.outputs.empty() ? nullptr : &scene.outputs[0];
  if (output && output->has_passes && output->passes.empty()) {
    return fail(
        "outputs[0].passes: empty pass list (omit `passes` for beauty-only "
        "output)");
  }

  // Beauty path precedence: explicit CLI -o > output.filePath > beauty pass
  // filePath > the historical default.
  std::string beauty = beauty_out;
  if (beauty.empty() && output) beauty = output->file_path;
  if (beauty.empty() && output) {
    for (const auto& p : output->passes) {
      if (aov_channel_from_name(p.channel) == kAovBeauty && !p.file_path.empty()) {
        beauty = p.file_path;
        break;
      }
    }
  }
  if (beauty.empty()) beauty = "beauty.tga";
  plan->beauty_path = beauty;

  // Scene pass entries are also the source of explicit per-pass paths when the
  // CLI selects the same channel.
  auto scene_pass_path = [&](int channel) -> std::string {
    if (!output) return {};
    for (const auto& p : output->passes) {
      if (aov_channel_from_name(p.channel) == channel && !p.file_path.empty())
        return p.file_path;
    }
    return {};
  };
  auto scene_pass_samples = [&](int channel) -> int {
    if (!output) return 0;
    for (const auto& p : output->passes) {
      if (aov_channel_from_name(p.channel) == channel) return p.samples;
    }
    return 0;
  };

  std::vector<RequestedPass> requested;
  const std::string cli = trim(cli_aovs);
  if (!cli.empty()) {
    size_t start = 0;
    while (start <= cli.size()) {
      const size_t comma = cli.find(',', start);
      const std::string token =
          trim(comma == std::string::npos ? cli.substr(start) : cli.substr(start, comma - start));
      if (token.empty()) return fail("--aovs: empty pass name");
      const int channel = aov_channel_from_name(token);
      if (channel < 0) return fail("--aovs: unknown pass '" + token + "'");
      if (scene_pass_samples(channel) != 0) {
        return fail("--aovs: pass '" + token +
                    "' has a non-zero sample budget; per-pass sample budgets "
                    "need the info-channel kernel");
      }
      requested.push_back({channel, channel == kAovBeauty ? std::string() : scene_pass_path(channel)});
      if (comma == std::string::npos) break;
      start = comma + 1;
    }
  } else if (output && output->has_passes) {
    for (const auto& p : output->passes) {
      const int channel = aov_channel_from_name(p.channel);
      if (channel < 0)
        return fail("outputs[0].passes: unknown pass '" + p.channel + "'");
      if (p.samples != 0) {
        return fail(
            "outputs[0].passes['" + p.channel +
            "'].samples: per-pass sample budgets need the info-channel kernel");
      }
      requested.push_back({channel, p.file_path});
    }
  } else {
    requested.push_back({kAovBeauty, {}});
  }

  const std::string beauty_dir = dirname_of(beauty);
  const std::string beauty_stem = stem_of(beauty);
  std::set<int> seen;
  for (const auto& r : requested) {
    if (!seen.insert(r.channel).second) {
      const char* name = aov_channel_name(r.channel);
      return fail(std::string("pass list: duplicate channel '") +
                  (name ? name : "?") + "'");
    }
    if (r.channel == kAovBeauty) {
      plan->passes.push_back({kAovBeauty, beauty});
      continue;
    }

    std::string path = r.path;
    if (path.empty()) {
      const char* name = aov_channel_name(r.channel);
      const std::string file = beauty_stem + "_" + (name ? name : "pass") + ".exr";
      path = aov_dir.empty() ? join_path(beauty_dir, file) : join_path(aov_dir, file);
    }
    if (is_tga(path)) {
      return fail(std::string("data pass '") + aov_channel_name(r.channel) +
                  "' cannot use a TGA path ('" + path +
                  "'); data passes are linear float EXR");
    }
    if (!is_exr(path)) {
      return fail(std::string("data pass '") + aov_channel_name(r.channel) +
                  "' requires a .exr path ('" + path + "')");
    }
    plan->mask |= 1u << (r.channel - 1);
    plan->passes.push_back({r.channel, path});
  }

  // Beauty is always produced. Keep it first in the plan's output order even
  // when the scene/CLI only names data passes.
  if (!seen.count(kAovBeauty)) {
    plan->passes.insert(plan->passes.begin(), AovPass{kAovBeauty, beauty});
  }
  return true;
}

void resolve_aovs(AovBuffers* buffers, int samples,
                  const int* per_pixel_counts) {
  if (!buffers || samples <= 0) return;

  auto pixel_inv = [&](size_t pixel) -> double {
    if (!per_pixel_counts) return 1.0 / double(samples);
    const int n = per_pixel_counts[pixel];
    return n > 0 ? 1.0 / double(n) : 0.0;
  };

  if (!buffers->normal.empty()) {
    for (size_t i = 0; i + 2 < buffers->normal.size(); i += 3) {
      const double inv = pixel_inv(i / 3);
      const double x = double(buffers->normal[i + 0]) * inv;
      const double y = double(buffers->normal[i + 1]) * inv;
      const double z = double(buffers->normal[i + 2]) * inv;
      const double len = std::sqrt(x * x + y * y + z * z);
      if (len > 1e-8) {
        buffers->normal[i + 0] = float(x / len);
        buffers->normal[i + 1] = float(y / len);
        buffers->normal[i + 2] = float(z / len);
      } else {
        buffers->normal[i + 0] = 0.0f;
        buffers->normal[i + 1] = 0.0f;
        buffers->normal[i + 2] = 0.0f;
      }
    }
  }
  if (!buffers->depth.empty()) {
    for (size_t i = 0; i < buffers->depth.size(); ++i)
      buffers->depth[i] = float(double(buffers->depth[i]) * pixel_inv(i));
  }
  if (!buffers->volume_depth.empty()) {
    for (size_t i = 0; i < buffers->volume_depth.size(); ++i)
      buffers->volume_depth[i] =
          float(double(buffers->volume_depth[i]) * pixel_inv(i));
  }
  if (!buffers->density.empty()) {
    for (size_t i = 0; i < buffers->density.size(); ++i)
      buffers->density[i] = float(double(buffers->density[i]) * pixel_inv(i));
  }
  if (!buffers->temperature.empty()) {
    for (size_t i = 0; i < buffers->temperature.size(); ++i)
      buffers->temperature[i] =
          float(double(buffers->temperature[i]) * pixel_inv(i));
  }
  if (!buffers->flame.empty()) {
    for (size_t i = 0; i < buffers->flame.size(); ++i)
      buffers->flame[i] = float(double(buffers->flame[i]) * pixel_inv(i));
  }
  if (!buffers->albedo.empty()) {
    for (size_t i = 0; i + 2 < buffers->albedo.size(); i += 3) {
      const double inv = pixel_inv(i / 3);
      buffers->albedo[i + 0] = float(double(buffers->albedo[i + 0]) * inv);
      buffers->albedo[i + 1] = float(double(buffers->albedo[i + 1]) * inv);
      buffers->albedo[i + 2] = float(double(buffers->albedo[i + 2]) * inv);
    }
  }
  // material is categorical: the first sample's value is already stored.
}

namespace {

// Project a world point into top-left UV space. Mirrors TetoRender's
// `projectUV` but uses the renderer's explicit basis instead of an implicit
// -Z camera. A point behind the camera (or a degenerate basis) returns NaN in
// both components and is skipped by the caller.
Vec2 project_to_uv(const AovCamera& camera, const Vec3& point) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const Vec3 d = point - camera.position;
  if (camera.orthographic) {
    if (std::fabs(camera.ortho_half_w) < 1e-12 ||
        std::fabs(camera.ortho_half_h) < 1e-12)
      return {nan, nan};
    const double ndc_x = d.dot(camera.right) / camera.ortho_half_w;
    const double ndc_y = d.dot(camera.up) / camera.ortho_half_h;
    return {0.5 + 0.5 * ndc_x, 0.5 - 0.5 * ndc_y};
  }
  const double z = d.dot(camera.forward);
  if (z <= 1e-6) return {nan, nan};
  const double denom_x = z * camera.film_aspect * camera.half_h;
  const double denom_y = z * camera.half_h;
  if (std::fabs(denom_x) < 1e-12 || std::fabs(denom_y) < 1e-12)
    return {nan, nan};
  const double ndc_x = d.dot(camera.right) / denom_x;
  const double ndc_y = d.dot(camera.up) / denom_y;
  return {0.5 + 0.5 * ndc_x, 0.5 - 0.5 * ndc_y};
}

// Reconstruct the un-jittered pixel-centre primary hit at `depth` for the
// normalized film coordinates `u`/`v`. The caller guarantees `depth > 0`.
// Radial lens warp and depth of field are not folded in; a camera with neither
// keeps the guide exact.
Vec3 primary_hit_point(const AovCamera& camera, double u, double v,
                       double depth) {
  Vec3 origin = camera.position;
  Vec3 dir;
  if (camera.orthographic) {
    origin = camera.position + camera.right * (u * camera.ortho_half_w) +
             camera.up * (v * camera.ortho_half_h);
    dir = camera.forward;
  } else {
    dir = (camera.forward +
           camera.right * (u * camera.film_aspect * camera.half_h) +
           camera.up * (v * camera.half_h))
              .normalize();
  }
  return origin + dir * depth;
}

}  // namespace

void resolve_position_aov(int width, int height, const std::vector<float>& depth,
                          const AovCamera& camera,
                          std::vector<float>* position) {
  if (!position) return;
  if (width <= 0 || height <= 0 ||
      depth.size() < size_t(width) * size_t(height)) {
    position->assign(size_t(width > 0 ? width : 0) *
                         size_t(height > 0 ? height : 0) * 3,
                     0.0f);
    return;
  }
  position->assign(size_t(width) * size_t(height) * 3, 0.0f);

  const double inv_w = 1.0 / double(width);
  const double inv_h = 1.0 / double(height);
  for (int y = 0; y < height; ++y) {
    const double v =
        1.0 - (double(y) + 0.5) * inv_h * 2.0 + camera.shift_y;
    for (int x = 0; x < width; ++x) {
      const size_t idx = size_t(y) * size_t(width) + size_t(x);
      const double z = double(depth[idx]);
      if (!(z > 0.0) || !std::isfinite(z)) continue;
      const double u = (double(x) + 0.5) * inv_w * 2.0 - 1.0 + camera.shift_x;
      const Vec3 hit = primary_hit_point(camera, u, v, z);
      if (!std::isfinite(hit.x) || !std::isfinite(hit.y) ||
          !std::isfinite(hit.z))
        continue;
      (*position)[idx * 3 + 0] = float(hit.x);
      (*position)[idx * 3 + 1] = float(hit.y);
      (*position)[idx * 3 + 2] = float(hit.z);
    }
  }
}

void resolve_motion_aov(int width, int height, const std::vector<float>& depth,
                        const AovCamera& camera,
                        const Vec3& previous_camera_position,
                        std::vector<float>* motion) {
  if (!motion) return;
  if (width <= 0 || height <= 0 ||
      depth.size() < size_t(width) * size_t(height)) {
    motion->assign(size_t(width > 0 ? width : 0) *
                       size_t(height > 0 ? height : 0) * 2,
                   0.0f);
    return;
  }
  motion->assign(size_t(width) * size_t(height) * 2, 0.0f);

  AovCamera previous = camera;
  previous.position = previous_camera_position;

  const double inv_w = 1.0 / double(width);
  const double inv_h = 1.0 / double(height);
  for (int y = 0; y < height; ++y) {
    const double v =
        1.0 - (double(y) + 0.5) * inv_h * 2.0 + camera.shift_y;
    for (int x = 0; x < width; ++x) {
      const size_t idx = size_t(y) * size_t(width) + size_t(x);
      const double z = double(depth[idx]);
      if (!(z > 0.0) || !std::isfinite(z)) continue;
      const double u = (double(x) + 0.5) * inv_w * 2.0 - 1.0 + camera.shift_x;
      const Vec3 hit = primary_hit_point(camera, u, v, z);
      const Vec2 now = project_to_uv(camera, hit);
      const Vec2 before = project_to_uv(previous, hit);
      if (!std::isfinite(now.x) || !std::isfinite(before.x)) continue;
      (*motion)[idx * 2 + 0] = float((before.x - now.x) * double(width));
      (*motion)[idx * 2 + 1] = float((before.y - now.y) * double(height));
    }
  }
}

bool downsample_aovs(const AovBuffers& src, AovBuffers* dst) {
  if (!dst) return false;
  if (src.width <= 0 || src.height <= 0 || dst->width <= 0 ||
      dst->height <= 0) {
    return false;
  }
  if (src.width % dst->width != 0 || src.height % dst->height != 0) {
    return false;
  }
  const int sx = src.width / dst->width;
  const int sy = src.height / dst->height;
  if (sx <= 0 || sy <= 0) return false;
  const unsigned mask = src.mask & dst->mask & kAovBitAllKnown;
  if (mask == 0) return true;
  const double inv = 1.0 / double(sx * sy);
  const size_t out_pixels = size_t(dst->width) * size_t(dst->height);

  auto sample_index = [&](size_t out, int ox, int oy) -> size_t {
    const int x = int(out % size_t(dst->width)) * sx + ox;
    const int y = int(out / size_t(dst->width)) * sy + oy;
    return size_t(y) * size_t(src.width) + size_t(x);
  };

  if ((mask & kAovBitNormal) && src.normal.size() >=
                                     size_t(src.width) * src.height * 3 &&
      dst->normal.size() >= out_pixels * 3) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double r = 0, g = 0, b = 0;
      for (int oy = 0; oy < sy; ++oy) {
        for (int ox = 0; ox < sx; ++ox) {
          const size_t i = sample_index(p, ox, oy) * 3;
          r += double(src.normal[i + 0]);
          g += double(src.normal[i + 1]);
          b += double(src.normal[i + 2]);
        }
      }
      r *= inv;
      g *= inv;
      b *= inv;
      const double len = std::sqrt(r * r + g * g + b * b);
      dst->normal[p * 3 + 0] = float(len > 1e-8 ? r / len : 0.0);
      dst->normal[p * 3 + 1] = float(len > 1e-8 ? g / len : 0.0);
      dst->normal[p * 3 + 2] = float(len > 1e-8 ? b / len : 0.0);
    }
  }
  if ((mask & kAovBitDepth) && src.depth.size() >=
                                    size_t(src.width) * src.height &&
      dst->depth.size() >= out_pixels) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double sum = 0.0;
      for (int oy = 0; oy < sy; ++oy)
        for (int ox = 0; ox < sx; ++ox)
          sum += double(src.depth[sample_index(p, ox, oy)]);
      dst->depth[p] = float(sum * inv);
    }
  }
  if ((mask & kAovBitVolumeDepth) && src.volume_depth.size() >=
                                         size_t(src.width) * src.height &&
      dst->volume_depth.size() >= out_pixels) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double sum = 0.0;
      for (int oy = 0; oy < sy; ++oy)
        for (int ox = 0; ox < sx; ++ox)
          sum += double(src.volume_depth[sample_index(p, ox, oy)]);
      dst->volume_depth[p] = float(sum * inv);
    }
  }
  if ((mask & kAovBitDensity) && src.density.size() >=
                                     size_t(src.width) * src.height &&
      dst->density.size() >= out_pixels) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double sum = 0.0;
      for (int oy = 0; oy < sy; ++oy)
        for (int ox = 0; ox < sx; ++ox)
          sum += double(src.density[sample_index(p, ox, oy)]);
      dst->density[p] = float(sum * inv);
    }
  }
  if ((mask & kAovBitTemperature) && src.temperature.size() >=
                                         size_t(src.width) * src.height &&
      dst->temperature.size() >= out_pixels) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double sum = 0.0;
      for (int oy = 0; oy < sy; ++oy)
        for (int ox = 0; ox < sx; ++ox)
          sum += double(src.temperature[sample_index(p, ox, oy)]);
      dst->temperature[p] = float(sum * inv);
    }
  }
  if ((mask & kAovBitFlame) && src.flame.size() >=
                                   size_t(src.width) * src.height &&
      dst->flame.size() >= out_pixels) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double sum = 0.0;
      for (int oy = 0; oy < sy; ++oy)
        for (int ox = 0; ox < sx; ++ox)
          sum += double(src.flame[sample_index(p, ox, oy)]);
      dst->flame[p] = float(sum * inv);
    }
  }
  if ((mask & kAovBitAlbedo) && src.albedo.size() >=
                                     size_t(src.width) * src.height * 3 &&
      dst->albedo.size() >= out_pixels * 3) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double r = 0, g = 0, b = 0;
      for (int oy = 0; oy < sy; ++oy) {
        for (int ox = 0; ox < sx; ++ox) {
          const size_t i = sample_index(p, ox, oy) * 3;
          r += double(src.albedo[i + 0]);
          g += double(src.albedo[i + 1]);
          b += double(src.albedo[i + 2]);
        }
      }
      dst->albedo[p * 3 + 0] = float(r * inv);
      dst->albedo[p * 3 + 1] = float(g * inv);
      dst->albedo[p * 3 + 2] = float(b * inv);
    }
  }
  if ((mask & kAovBitMaterial) && src.material.size() >=
                                      size_t(src.width) * src.height &&
      dst->material.size() >= out_pixels) {
    for (size_t p = 0; p < out_pixels; ++p)
      dst->material[p] = src.material[sample_index(p, 0, 0)];
  }
  if ((mask & kAovBitNoise) && src.noise.size() >=
                                   size_t(src.width) * src.height &&
      dst->noise.size() >= out_pixels) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double sum = 0.0;
      for (int oy = 0; oy < sy; ++oy)
        for (int ox = 0; ox < sx; ++ox)
          sum += double(src.noise[sample_index(p, ox, oy)]);
      dst->noise[p] = float(sum * inv);
    }
  }
  if ((mask & kAovBitMotion) && src.motion.size() >=
                                    size_t(src.width) * src.height * 2 &&
      dst->motion.size() >= out_pixels * 2) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double mx = 0.0, my = 0.0;
      for (int oy = 0; oy < sy; ++oy) {
        for (int ox = 0; ox < sx; ++ox) {
          const size_t i = sample_index(p, ox, oy) * 2;
          mx += double(src.motion[i + 0]);
          my += double(src.motion[i + 1]);
        }
      }
      dst->motion[p * 2 + 0] = float(mx * inv);
      dst->motion[p * 2 + 1] = float(my * inv);
    }
  }
  if ((mask & kAovBitPosition) && src.position.size() >=
                                       size_t(src.width) * src.height * 3 &&
      dst->position.size() >= out_pixels * 3) {
    for (size_t p = 0; p < out_pixels; ++p) {
      double x = 0.0, y = 0.0, z = 0.0;
      for (int oy = 0; oy < sy; ++oy) {
        for (int ox = 0; ox < sx; ++ox) {
          const size_t i = sample_index(p, ox, oy) * 3;
          x += double(src.position[i + 0]);
          y += double(src.position[i + 1]);
          z += double(src.position[i + 2]);
        }
      }
      dst->position[p * 3 + 0] = float(x * inv);
      dst->position[p * 3 + 1] = float(y * inv);
      dst->position[p * 3 + 2] = float(z * inv);
    }
  }
  return true;
}

}  // namespace tetopath
