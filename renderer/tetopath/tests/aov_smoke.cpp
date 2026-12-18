// tetopath — Phase 4b AOV smoke: pass-plan gates, resolve invariants, CPU AOV
// output, mode validation, EXR writer, and CLI pass files.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/demo.h"
#include "tetopath/exr.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"

using namespace tetopath;

namespace {

int g_checks = 0;
void ok(bool condition, const char* what) {
  ++g_checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", g_checks, what);
    std::exit(1);
  }
}

bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

Channel cstr(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}

OutputPass pass(const std::string& channel, const std::string& path = {}) {
  OutputPass p;
  p.channel = channel;
  p.file_path = path;
  return p;
}

Scene make_output_scene(const Output& output) {
  Scene s = make_demo_scene();
  s.outputs.push_back(output);
  return s;
}

bool has_pass(const AovPlan& plan, int channel, const std::string& path) {
  for (const auto& p : plan.passes) {
    if (p.channel == channel && p.path == path) return true;
  }
  return false;
}

bool file_magic(const char* path, const unsigned char expected[4]) {
  std::FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  unsigned char got[4] = {0};
  const size_t n = std::fread(got, 1, sizeof(got), f);
  std::fclose(f);
  return n == 4 && std::memcmp(got, expected, 4) == 0;
}

bool file_exists(const char* path) {
  std::FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  std::fclose(f);
  return true;
}

}  // namespace

int main() {
  // 1 — closed vocabulary.
  ok(std::strcmp(aov_channel_name(kAovBeauty), "beauty") == 0, "beauty name");
  ok(std::strcmp(aov_channel_name(kAovNormal), "normal") == 0, "normal name");
  ok(std::strcmp(aov_channel_name(kAovNoise), "noise") == 0, "noise name");
  ok(aov_channel_name(kAovCount) == nullptr, "unknown name is null");
  ok(aov_channel_from_name("NORMAL") == kAovNormal, "case-insensitive name");
  ok(aov_channel_from_name(" material ") == kAovMaterial, "trimmed name");
  ok(aov_channel_from_name("noise") == kAovNoise, "noise channel name");
  ok(std::strcmp(aov_channel_name(kAovVolumeDepth), "volumeDepth") == 0,
     "volumeDepth name");
  ok(std::strcmp(aov_channel_name(kAovDensity), "density") == 0, "density name");
  ok(aov_channel_from_name("volumeDepth") == kAovVolumeDepth,
     "volumeDepth channel name");
  ok(aov_channel_from_name("density") == kAovDensity, "density channel name");
  ok(std::strcmp(aov_channel_name(kAovTemperature), "temperature") == 0,
     "temperature name");
  ok(std::strcmp(aov_channel_name(kAovFlame), "flame") == 0, "flame name");
  ok(aov_channel_from_name("TEMPERATURE") == kAovTemperature,
     "temperature channel name");
  ok(aov_channel_from_name("flame") == kAovFlame, "flame channel name");
  ok(aov_channel_from_name("beauty") == kAovBeauty, "beauty is channel 0");
  ok(std::strcmp(aov_channel_name(kAovMotion), "motion") == 0, "motion name");
  ok(aov_channel_from_name("MOTION") == kAovMotion, "motion channel name");
  ok(std::strcmp(aov_channel_name(kAovPosition), "position") == 0,
     "position name");
  ok(aov_channel_from_name("POSITION") == kAovPosition,
     "position channel name");
  ok(aov_channel_from_name("velocity") == -1, "unknown channel rejected");

  std::string err;
  AovPlan plan;

  // 2 — legacy beauty-only plan.
  {
    Scene s = make_demo_scene();
    ok(build_aov_plan(s, "build/beauty.tga", "", "", &plan, &err), "legacy plan");
    ok(err.empty(), "legacy plan error empty");
    ok(plan.mask == 0, "legacy plan mask is zero");
    ok(plan.beauty_path == "build/beauty.tga", "legacy beauty path");
    ok(plan.passes.size() == 1 && plan.passes[0].channel == kAovBeauty,
       "legacy plan has beauty only");
  }

  // 3 — CLI channel list, deterministic naming.
  {
    Scene s = make_demo_scene();
    ok(build_aov_plan(s, "build/beauty.tga", "normal,depth", "", &plan, &err),
       "cli plan");
    ok(plan.mask == (kAovBitNormal | kAovBitDepth), "cli plan mask");
    ok(plan.passes.size() == 3, "cli plan includes implicit beauty");
    ok(has_pass(plan, kAovBeauty, "build/beauty.tga"), "cli beauty pass");
    ok(has_pass(plan, kAovNormal, "build/beauty_normal.exr"), "cli normal path");
    ok(has_pass(plan, kAovDepth, "build/beauty_depth.exr"), "cli depth path");

    ok(build_aov_plan(s, "build/beauty.tga", "motion", "", &plan, &err),
       "motion plan");
    ok(plan.mask == kAovBitMotion, "motion plan mask");
    ok(has_pass(plan, kAovMotion, "build/beauty_motion.exr"),
       "motion default path");

    ok(build_aov_plan(s, "build/beauty.tga", "position", "", &plan, &err),
       "position plan");
    ok(plan.mask == kAovBitPosition, "position plan mask");
    ok(has_pass(plan, kAovPosition, "build/beauty_position.exr"),
       "position default path");
  }

  // 4 — --aov-dir changes the default directory, not the stem.
  {
    Scene s = make_demo_scene();
    ok(build_aov_plan(s, "build/beauty.exr", "normal,albedo", "build/aov", &plan,
                      &err),
       "aov-dir plan");
    ok(has_pass(plan, kAovNormal, "build/aov/beauty_normal.exr"), "aov-dir normal");
    ok(has_pass(plan, kAovAlbedo, "build/aov/beauty_albedo.exr"), "aov-dir albedo");
  }

  // 5 — scene passes, explicit paths, and the output filePath as beauty.
  {
    Output out;
    out.name = "main";
    out.file_path = "build/shot.exr";
    out.has_passes = true;
    out.passes = {pass("beauty"), pass("normal", "build/normal.exr"),
                  pass("depth")};
    Scene s = make_output_scene(out);
    ok(build_aov_plan(s, "", "", "", &plan, &err), "scene plan");
    ok(plan.beauty_path == "build/shot.exr", "scene beauty path");
    ok(plan.mask == (kAovBitNormal | kAovBitDepth), "scene mask");
    ok(has_pass(plan, kAovNormal, "build/normal.exr"), "explicit pass path wins");
    ok(has_pass(plan, kAovDepth, "build/shot_depth.exr"), "derived depth path");
  }

  // 6 — absent passes is legacy beauty-only even with a filePath.
  {
    Output out;
    out.file_path = "build/legacy.exr";
    out.has_passes = false;
    Scene s = make_output_scene(out);
    ok(build_aov_plan(s, "", "", "", &plan, &err), "legacy output plan");
    ok(plan.mask == 0, "legacy output mask");
    ok(plan.passes.size() == 1 && plan.passes[0].channel == kAovBeauty,
       "legacy output beauty");
    ok(plan.beauty_path == "build/legacy.exr", "legacy output path");
  }

  // 7 — loud plan errors.
  {
    Scene s = make_demo_scene();
    ok(!build_aov_plan(s, "build/beauty.tga", "normal,normal", "", &plan, &err),
       "duplicate pass fails");
    ok(err.find("duplicate") != std::string::npos, "duplicate error text");

    err.clear();
    ok(!build_aov_plan(s, "build/beauty.tga", "velocity", "", &plan, &err),
       "unknown pass fails");
    ok(err.find("unknown") != std::string::npos, "unknown error text");

    Output empty;
    empty.has_passes = true;
    Scene se = make_output_scene(empty);
    err.clear();
    ok(!build_aov_plan(se, "", "", "", &plan, &err), "empty passes fails");
    ok(err.find("empty") != std::string::npos, "empty passes error text");

    Output sampled;
    sampled.has_passes = true;
    sampled.passes = {pass("normal")};
    sampled.passes[0].samples = 16;
    Scene ss = make_output_scene(sampled);
    err.clear();
    ok(!build_aov_plan(ss, "", "", "", &plan, &err), "per-pass samples fails");
    ok(err.find("info-channel") != std::string::npos, "samples error text");

    Output tga;
    tga.has_passes = true;
    tga.passes = {pass("normal", "build/normal.tga")};
    Scene st = make_output_scene(tga);
    err.clear();
    ok(!build_aov_plan(st, "", "", "", &plan, &err), "tga data pass fails");
    ok(err.find("TGA") != std::string::npos, "tga data pass error text");

    Output png;
    png.has_passes = true;
    png.passes = {pass("albedo", "build/albedo.png")};
    Scene sp = make_output_scene(png);
    err.clear();
    ok(!build_aov_plan(sp, "", "", "", &plan, &err), "non-exr data pass fails");
    ok(err.find(".exr") != std::string::npos, "non-exr error text");

    Output a, b;
    a.has_passes = false;
    b.has_passes = false;
    Scene sm = make_demo_scene();
    sm.outputs = {a, b};
    err.clear();
    ok(!build_aov_plan(sm, "", "", "", &plan, &err), "multiple outputs fail");
    ok(err.find("at most one") != std::string::npos, "multiple outputs error text");
  }

  // 8 — resolve invariants: divide, normalize, categorical material.
  {
    AovBuffers b;
    init_aov_buffers(&b, 2, 1, kAovBitAll);
    ok(b.normal.size() == 6 && b.depth.size() == 2 && b.material.size() == 2 &&
           b.albedo.size() == 6 && b.noise.size() == 2,
       "resolve buffers sized");
    b.normal = {2, 0, 0, 0, 3, 4};
    b.depth = {4, 0};
    b.albedo = {1, 2, 3, 0, 0, 0};
    b.material = {3, -1};
    b.noise = {0.25f, 0.5f};
    resolve_aovs(&b, 2);
    ok(near(b.normal[0], 1, 1e-6) && near(b.normal[1], 0, 1e-6) &&
           near(b.normal[2], 0, 1e-6),
       "normal first pixel");
    ok(near(b.normal[3], 0, 1e-6) && near(b.normal[4], 0.6, 1e-6) &&
           near(b.normal[5], 0.8, 1e-6),
       "normal second pixel normalized");
    ok(near(b.depth[0], 2, 1e-6) && near(b.depth[1], 0, 1e-6), "depth divided");
    ok(near(b.albedo[0], 0.5, 1e-6) && near(b.albedo[1], 1, 1e-6) &&
           near(b.albedo[2], 1.5, 1e-6),
       "albedo divided");
    ok(b.material[0] == 3 && b.material[1] == -1, "material categorical");
    ok(b.noise[0] == 0.25f && b.noise[1] == 0.5f,
       "noise is host-filled, not resolved");
  }

  // 8b — motion guide resolve: translation-only reprojection from depth.
  {
    AovCamera cam;
    cam.position = Vec3{0, 0, 0};
    cam.forward = Vec3{0, 0, -1};
    cam.right = Vec3{1, 0, 0};
    cam.up = Vec3{0, 1, 0};
    cam.half_h = 0.5;
    cam.film_aspect = 1.0;
    const int mw = 100, mh = 100;
    std::vector<float> depth(size_t(mw) * mh, 10.0f);
    std::vector<float> motion;
    // No previous camera: exactly zero.
    resolve_motion_aov(mw, mh, depth, cam, cam.position, &motion);
    ok(motion.size() == size_t(mw) * mh * 2, "motion plane sized");
    bool zero = true;
    for (float v : motion)
      if (v != 0.0f) zero = false;
    ok(zero, "motion is zero with no previous camera");
    // Previous camera translated +X: a point on the -Z axis moves -X in UV.
    resolve_motion_aov(mw, mh, depth, cam, Vec3{1, 0, 0}, &motion);
    const size_t centre = (size_t(49) * mw + 49) * 2;
    ok(near(motion[centre + 0], -10.0, 1e-3),
       "motion x for +X camera translation");
    ok(near(motion[centre + 1], 0.0, 1e-3),
       "motion y is zero for +X translation");
    // Background depth stays zero.
    depth[0] = 0.0f;
    resolve_motion_aov(mw, mh, depth, cam, Vec3{1, 0, 0}, &motion);
    ok(motion[0] == 0.0f && motion[1] == 0.0f, "background motion is zero");
  }

  // 8c — position guide resolve: world-space primary hit from depth.
  {
    AovCamera cam;
    cam.position = Vec3{0, 0, 0};
    cam.forward = Vec3{0, 0, -1};
    cam.right = Vec3{1, 0, 0};
    cam.up = Vec3{0, 1, 0};
    cam.half_h = 0.5;
    cam.film_aspect = 1.0;
    const int pw = 101, ph = 101;
    std::vector<float> depth(size_t(pw) * ph, 10.0f);
    std::vector<float> position;
    resolve_position_aov(pw, ph, depth, cam, &position);
    ok(position.size() == size_t(pw) * ph * 3, "position plane sized");
    const size_t centre = (size_t(50) * pw + 50) * 3;
    ok(near(position[centre + 0], 0.0, 1e-5) &&
           near(position[centre + 1], 0.0, 1e-5) &&
           near(position[centre + 2], -10.0, 1e-5),
       "position centre hit on the camera axis");
    // A point off-centre has the pixel-centre film offset * depth.
    const size_t right_px = (size_t(50) * pw + 80) * 3;
    const double u = (80.0 + 0.5) / double(pw) * 2.0 - 1.0;
    const double sx = u * cam.film_aspect * cam.half_h;
    const double norm = std::sqrt(1.0 + sx * sx);
    ok(near(position[right_px + 0], (sx / norm) * 10.0, 1e-4) &&
           near(position[right_px + 2], (-1.0 / norm) * 10.0, 1e-4),
       "position x follows the camera basis");
    depth[0] = 0.0f;
    resolve_position_aov(pw, ph, depth, cam, &position);
    ok(position[0] == 0.0f && position[1] == 0.0f && position[2] == 0.0f,
       "background position is zero");
  }

  // 9 — CPU AOV render and beauty identity.
  AovBuffers aovs;
  {
    Scene s = make_demo_scene();
    RenderOptions plain;
    plain.spp = 2;
    plain.resolution_over = "64x48";
    std::vector<float> beauty_plain, beauty_aov;
    RenderStats st_plain, st_aov;
    ok(render_core(s, plain, &beauty_plain, &st_plain, &err), "plain cpu render");
    ok(err.empty(), "plain cpu error empty");

    RenderOptions with_aov = plain;
    with_aov.aov_mask = kAovBitAll;
    ok(render_core(s, with_aov, &beauty_aov, &st_aov, &err, &aovs),
       "aov cpu render");
    ok(err.empty(), "aov cpu error empty");
    ok(st_aov.spp == 2, "aov stats spp");
    ok(st_aov.aov_mask == kAovBitAll, "aov stats mask");
    ok(beauty_aov == beauty_plain, "aov render leaves beauty identical");
    ok(aovs.width == 64 && aovs.height == 48, "aov dimensions");
    ok(aovs.normal.size() == size_t(64) * 48 * 3, "aov normal size");
    ok(aovs.depth.size() == size_t(64) * 48, "aov depth size");
    ok(aovs.material.size() == size_t(64) * 48, "aov material size");
    ok(aovs.albedo.size() == size_t(64) * 48 * 3, "aov albedo size");
    ok(aovs.noise.size() == size_t(64) * 48, "aov noise size");

    bool noise_zero = true;
    for (float v : aovs.noise)
      if (v != 0.0f) noise_zero = false;
    ok(noise_zero, "noise is zero when the adaptive gate is off");

    int hits = 0, background = 0;
    bool depth_ok = true, normal_ok = true, material_ok = true;
    bool albedo_ok = true, background_ok = true, noise_ok = true;
    for (size_t i = 0; i < aovs.depth.size(); ++i) {
      const double d = aovs.depth[i];
      if (!std::isfinite(d) || d < 0.0) depth_ok = false;
      if (!std::isfinite(aovs.noise[i]) || aovs.noise[i] < 0.0) noise_ok = false;

      const double n0 = aovs.normal[i * 3 + 0];
      const double n1 = aovs.normal[i * 3 + 1];
      const double n2 = aovs.normal[i * 3 + 2];
      const double len = std::sqrt(n0 * n0 + n1 * n1 + n2 * n2);
      if (!std::isfinite(n0) || !std::isfinite(n1) || !std::isfinite(n2) ||
          len > 1.0001)
        normal_ok = false;

      const double m = aovs.material[i];
      if (!std::isfinite(m) || !near(m, std::floor(m), 1e-6))
        material_ok = false;

      for (int c = 0; c < 3; ++c) {
        const double a = aovs.albedo[i * 3 + c];
        if (!std::isfinite(a) || a < 0.0) albedo_ok = false;
      }

      if (d > 0.0) {
        ++hits;
        if (len > 1e-6 && !near(len, 1.0, 1e-3)) normal_ok = false;
        if (m < -1.0) material_ok = false;
      } else {
        ++background;
        if (!near(len, 0.0, 1e-6) || m != -1.0) background_ok = false;
        if (aovs.albedo[i * 3 + 0] != 0.0f || aovs.albedo[i * 3 + 1] != 0.0f ||
            aovs.albedo[i * 3 + 2] != 0.0f)
          background_ok = false;
      }
    }
    ok(depth_ok, "depth finite and non-negative");
    ok(normal_ok, "normals finite and unit after resolve");
    ok(material_ok, "material ids finite, integral, and valid");
    ok(albedo_ok, "albedo finite and non-negative");
    ok(noise_ok, "noise finite and non-negative");
    ok(background_ok, "background encoding is zero/-1");
    ok(hits > 0 && background > 0, "scene has hits and background");
  }

  // 9b — CPU motion guide: zero without a previous camera, non-zero with one.
  {
    Scene s = make_demo_scene();
    EnginePlan ep;
    err.clear();
    build_engine_plan(s, "", &ep, &err);
    ok(err.empty() && ep.error.empty(), "motion engine plan");
    RenderOptions opt;
    opt.spp = 1;
    opt.resolution_over = "32x24";
    opt.aov_mask = kAovBitMotion;
    AovBuffers motion_aovs;
    std::vector<float> img;
    RenderStats st;
    ok(render_core(s, opt, &img, &st, &err, &motion_aovs),
       "motion cpu render");
    ok(motion_aovs.motion.size() == size_t(32) * 24 * 2, "motion cpu size");
    bool zero = true;
    for (float v : motion_aovs.motion)
      if (v != 0.0f) zero = false;
    ok(zero, "motion zero without a previous camera");

    opt.previous_camera = ep.cam_pos + Vec3{0.5, 0, 0};
    opt.has_previous_camera = true;
    AovBuffers moved;
    ok(render_core(s, opt, &img, &st, &err, &moved), "motion moved render");
    bool any = false, finite = true;
    for (float v : moved.motion) {
      if (!std::isfinite(v)) finite = false;
      if (v != 0.0f) any = true;
    }
    ok(finite, "motion finite");
    ok(any, "motion non-zero with a translated previous camera");
  }

  // 9c — CPU position guide: host-resolved from depth, exact at the centre.
  {
    Scene s = make_demo_scene();
    EnginePlan ep;
    err.clear();
    build_engine_plan(s, "", &ep, &err);
    ok(err.empty() && ep.error.empty(), "position engine plan");
    RenderOptions opt;
    opt.spp = 1;
    opt.resolution_over = "32x24";
    opt.aov_mask = kAovBitPosition;
    AovBuffers position_aovs;
    std::vector<float> img;
    RenderStats st;
    ok(render_core(s, opt, &img, &st, &err, &position_aovs),
       "position cpu render");
    ok(position_aovs.position.size() == size_t(32) * 24 * 3,
       "position cpu size");
    // Requesting only position must still write the depth plane internally;
    // the guide has hits and background zeros.
    bool finite = true, any = false, has_zero = false;
    for (size_t i = 0; i + 2 < position_aovs.position.size(); i += 3) {
      const float x = position_aovs.position[i + 0];
      const float y = position_aovs.position[i + 1];
      const float z = position_aovs.position[i + 2];
      if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        finite = false;
      if (x != 0.0f || y != 0.0f || z != 0.0f) any = true;
      if (x == 0.0f && y == 0.0f && z == 0.0f) has_zero = true;
    }
    ok(finite, "position finite");
    ok(any, "position has primary hits");
    ok(has_zero, "position background encoding is zero");
  }

  // 10 — data passes are immune to display/post knobs.
  {
    Scene tuned = make_demo_scene();
    Item* ks = tuned.find_first("KernelSettings");
    ks->channel("exposure") = [] {
      Channel c;
      c.type = Channel::kFloat;
      c.f = 3.0;
      return c;
    }();
    ks->channel("display") = cstr("ACES");
    ks->channel("dither") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = true;
      return c;
    }();

    RenderOptions opt;
    opt.spp = 2;
    opt.resolution_over = "64x48";
    opt.aov_mask = kAovBitAll;
    AovBuffers tuned_aovs;
    std::vector<float> img;
    RenderStats st;
    ok(render_core(tuned, opt, &img, &st, &err, &tuned_aovs), "tuned aov render");
    ok(tuned_aovs.normal == aovs.normal, "normal ignores post knobs");
    ok(tuned_aovs.depth == aovs.depth, "depth ignores post knobs");
    ok(tuned_aovs.material == aovs.material, "material ignores post knobs");
    ok(tuned_aovs.albedo == aovs.albedo, "albedo ignores post knobs");
    ok(tuned_aovs.noise == aovs.noise, "noise ignores post knobs");
  }

  // 10b — the noise AOV reports the adaptive estimator's relative standard
  // error when the gate is active, and stays finite/non-negative.
  {
    Scene adaptive = make_demo_scene();
    Item* ks = adaptive.find_first("KernelSettings");
    ks->channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = true;
      return c;
    }();
    ks->channel("adaptiveMinSamples") = [] {
      Channel c;
      c.type = Channel::kInt;
      c.i = 4;
      return c;
    }();
    RenderOptions opt;
    opt.spp = 8;
    opt.resolution_over = "48x36";
    opt.aov_mask = kAovBitNoise;
    AovBuffers adaptive_aovs;
    std::vector<float> img;
    RenderStats st;
    ok(render_core(adaptive, opt, &img, &st, &err, &adaptive_aovs),
       "adaptive noise aov render");
    ok(adaptive_aovs.noise.size() == size_t(48) * 36, "adaptive noise size");
    ok(st.sample_counts.size() == size_t(48) * 36,
       "adaptive noise render reports counts");
    bool finite_nonneg = true, any_positive = false;
    for (size_t i = 0; i < adaptive_aovs.noise.size(); ++i) {
      const double v = adaptive_aovs.noise[i];
      if (!std::isfinite(v) || v < 0.0) finite_nonneg = false;
      if (v > 0.0) any_positive = true;
    }
    ok(finite_nonneg, "adaptive noise is finite and non-negative");
    ok(any_positive, "adaptive noise is non-zero on integrating pixels");
  }

  // 11 — missing AOV buffers fail loudly; bad mask bits fail.
  {
    Scene s = make_demo_scene();
    RenderOptions opt;
    opt.spp = 1;
    opt.resolution_over = "16x16";
    opt.aov_mask = kAovBitNormal;
    std::vector<float> img;
    RenderStats st;
    err.clear();
    ok(!render_core(s, opt, &img, &st, &err), "mask without buffers fails");
    ok(err.find("without output") != std::string::npos, "missing buffer error text");
    opt.aov_mask = 0x8000u;
    AovBuffers b;
    err.clear();
    ok(!render_core(s, opt, &img, &st, &err, &b), "unknown mask bit fails");
  }

  // 12 — KernelSettings.mode: path-tracing spellings pass, reserved modes fail.
  {
    Scene s = make_demo_scene();
    Item* ks = s.find_first("KernelSettings");
    EnginePlan plan_out;
    err.clear();
    ks->channel("mode") = cstr("PathTracing");
    build_engine_plan(s, "", &plan_out, &err);
    ok(plan_out.error.empty(), "PathTracing accepted");
    ks->channel("mode") = cstr("Path Tracing");
    build_engine_plan(s, "", &plan_out, &err);
    ok(plan_out.error.empty(), "Path Tracing accepted");
    ks->channel("mode") = cstr("PathTracer");
    build_engine_plan(s, "", &plan_out, &err);
    ok(plan_out.error.empty(), "PathTracer accepted");

    ks->channel("mode") = cstr("DirectLighting");
    build_engine_plan(s, "", &plan_out, &err);
    ok(!plan_out.error.empty(), "DirectLighting rejected");
    ok(plan_out.error.find("DirectLighting") != std::string::npos,
       "DirectLighting error text");
    ks->channel("mode") = cstr("InfoChannel");
    build_engine_plan(s, "", &plan_out, &err);
    ok(!plan_out.error.empty(), "InfoChannel rejected");
    ok(plan_out.error.find("InfoChannel") != std::string::npos,
       "InfoChannel error text");
    ks->channel("mode") = cstr("PMC");
    build_engine_plan(s, "", &plan_out, &err);
    ok(!plan_out.error.empty(), "unknown mode rejected");
    ok(plan_out.error.find("unknown") != std::string::npos,
       "unknown mode error text");
  }

  // 13 — float EXR writer emits a valid scanline EXR.
  {
    const unsigned char exr_magic[4] = {0x76, 0x2f, 0x31, 0x01};
    std::vector<float> rgb = {0.1f, 0.2f, 0.3f, 1.0f, 2.0f, 3.0f};
    ok(write_exr_rgb("build/aov_rgb.exr", 2, 1, rgb, &err), "write rgb exr");
    ok(file_magic("build/aov_rgb.exr", exr_magic), "rgb exr magic");
    std::vector<float> depth = {0.5f, 2.0f};
    ok(write_exr_scalar("build/aov_depth.exr", 2, 1, depth, "Z", &err),
       "write scalar exr");
    ok(file_magic("build/aov_depth.exr", exr_magic), "scalar exr magic");
    std::vector<float> too_small = {0.0f};
    ok(!write_exr_rgb("build/aov_bad.exr", 2, 1, too_small, &err),
       "short rgb plane rejected");
    ok(!write_exr_scalar("build/aov_bad.exr", 2, 1, too_small, "Z", &err),
       "short scalar plane rejected");
  }

  // 14 — CLI smoke: beauty TGA + data EXR, and raw-linear EXR beauty.
  if (file_exists("build/tetopath")) {
    const int rc = std::system(
        "./build/tetopath demo --res 32x24 --spp 1 --aovs "
        "beauty,normal,depth,material,albedo,noise -o build/aov_cli.tga --aov-dir build "
        "> build/aov_cli.log 2>&1");
    ok(rc == 0, "cli aov render exits zero");
    ok(file_exists("build/aov_cli.tga"), "cli beauty tga exists");
    ok(file_exists("build/aov_cli_normal.exr"), "cli normal exr exists");
    ok(file_exists("build/aov_cli_depth.exr"), "cli depth exr exists");
    ok(file_exists("build/aov_cli_material.exr"), "cli material exr exists");
    ok(file_exists("build/aov_cli_albedo.exr"), "cli albedo exr exists");
    ok(file_exists("build/aov_cli_noise.exr"), "cli noise exr exists");

    const unsigned char exr_magic[4] = {0x76, 0x2f, 0x31, 0x01};
    const int rc2 = std::system(
        "./build/tetopath demo --res 16x12 --spp 1 -o build/aov_cli_beauty.exr "
        "--aovs beauty,albedo --aov-dir build > build/aov_cli_exr.log 2>&1");
    ok(rc2 == 0, "cli exr beauty exits zero");
    ok(file_magic("build/aov_cli_beauty.exr", exr_magic), "cli beauty exr magic");
    ok(file_exists("build/aov_cli_beauty_albedo.exr"), "cli derived albedo exr");
  }

  std::printf("aov_smoke: PASS (%d checks)\n", g_checks);
  return 0;
}
