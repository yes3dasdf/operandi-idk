// tetopath — Phase 5e file-stage gate: beauty TGA/EXR policy, data-pass writing,
// buffer validation, and honest failure before/after partial output.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/demo.h"
#include "tetopath/exr.h"
#include "tetopath/outstage.h"
#include "tetopath/post.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"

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

bool file_exists(const char* path) {
  std::FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  std::fclose(f);
  return true;
}

std::vector<unsigned char> read_file(const char* path) {
  std::vector<unsigned char> out;
  std::FILE* f = std::fopen(path, "rb");
  if (!f) return out;
  unsigned char buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
  std::fclose(f);
  return out;
}

bool has_bytes(const std::vector<unsigned char>& blob, const std::string& needle) {
  if (needle.empty() || blob.size() < needle.size()) return false;
  for (size_t i = 0; i + needle.size() <= blob.size(); ++i) {
    if (std::memcmp(blob.data() + i, needle.data(), needle.size()) == 0) return true;
  }
  return false;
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

Channel cvec3(double x, double y, double z) {
  Channel c;
  c.type = Channel::kVec3;
  c.v = {x, y, z};
  return c;
}

const unsigned char kExrMagic[4] = {0x76, 0x2f, 0x31, 0x01};

AovPlan plan_for(const Scene& scene, const std::string& beauty,
                 const std::string& passes, const std::string& dir) {
  AovPlan plan;
  std::string err;
  if (!build_aov_plan(scene, beauty, passes, dir, &plan, &err)) {
    std::printf("FAIL: plan: %s\n", err.c_str());
    std::exit(1);
  }
  return plan;
}

void fill_frame(std::vector<float>* linear, int w, int h) {
  linear->assign(size_t(w) * h * 3, 0.0f);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t(y) * w + x) * 3;
      (*linear)[i + 0] = float(x + 1) * 0.25f;
      (*linear)[i + 1] = float(y + 1) * 0.125f;
      (*linear)[i + 2] = 2.5f;
    }
  }
}

AovBuffers make_aovs(int w, int h, unsigned mask) {
  AovBuffers a;
  init_aov_buffers(&a, w, h, mask);
  for (size_t i = 0; i < a.normal.size(); i += 3) {
    a.normal[i + 0] = 0.0f;
    a.normal[i + 1] = 1.0f;
    a.normal[i + 2] = 0.0f;
  }
  for (size_t i = 0; i < a.depth.size(); ++i) a.depth[i] = float(i + 1) * 0.5f;
  for (size_t i = 0; i < a.material.size(); ++i) a.material[i] = float(i % 3);
  for (size_t i = 0; i < a.albedo.size(); ++i) a.albedo[i] = float(i % 7) * 0.1f;
  for (size_t i = 0; i < a.noise.size(); ++i) a.noise[i] = float(i % 5) * 0.05f;
  return a;
}

}  // namespace

int main() {
  const Scene scene = make_demo_scene();
  const int w = 8, h = 6;
  std::vector<float> linear;
  fill_frame(&linear, w, h);

  // 1 — empty/invalid frames are refused before any file is written.
  {
    const AovPlan plan = plan_for(scene, "build/outstage_empty.tga", "", "build");
    std::string display, err = "stale";
    RenderFrame empty;
    ok(!write_render_files(scene, plan, empty, &display, &err),
       "null frame refused");
    ok(!err.empty(), "null frame has an error");
    ok(!file_exists("build/outstage_empty.tga"), "no file for a null frame");

    RenderFrame bad;
    bad.linear = linear.data();
    bad.width = 0;
    bad.height = h;
    err.clear();
    ok(!write_render_files(scene, plan, bad, &display, &err),
       "zero-width frame refused");
    ok(!file_exists("build/outstage_empty.tga"), "no file for a zero-width frame");
  }

  // 2 — TGA beauty is display-referred, 24-bit, top-left origin.
  {
    const AovPlan plan = plan_for(scene, "build/outstage_beauty.tga", "", "build");
    std::string display, err;
    RenderFrame frame{linear.data(), w, h, nullptr};
    ok(write_render_files(scene, plan, frame, &display, &err), "write tga beauty");
    ok(err.empty(), "tga success has no error");
    ok(display == "display sRGB", "tga display note");

    const std::vector<unsigned char> blob = read_file("build/outstage_beauty.tga");
    ok(blob.size() == 18 + size_t(w) * h * 3, "tga payload size");
    ok(blob[2] == 2, "tga uncompressed RGB");
    ok(blob[16] == 24, "tga 24-bit");
    ok(blob[17] == 0x20, "tga top-left descriptor");
    ok(blob[12] == (w & 0xFF) && blob[13] == 0 && blob[14] == (h & 0xFF) &&
           blob[15] == 0,
       "tga dimensions");

    // Bytes are exactly the post output, stored BGR.
    PostSettings post;
    std::string post_err;
    ok(build_post_settings(scene, &post, &post_err), "post settings resolve");
    std::vector<unsigned char> expected(size_t(w) * h * 3);
    apply_post(linear.data(), w, h, post, expected.data());
    bool pixels_ok = true;
    for (size_t i = 0; i < size_t(w) * h; ++i) {
      if (blob[18 + i * 3 + 0] != expected[i * 3 + 2] ||
          blob[18 + i * 3 + 1] != expected[i * 3 + 1] ||
          blob[18 + i * 3 + 2] != expected[i * 3 + 0])
        pixels_ok = false;
    }
    ok(pixels_ok, "tga pixels are display bytes in BGR order");
  }

  // 2b — PC4 fog: the TGA stage consumes the depth pass and names its absence.
  {
    Scene fog_scene = make_demo_scene();
    auto& fog = fog_scene.add(9001, "Fog", "fog");
    fog.channel("color") = cvec3(1.0, 0.0, 0.0);
    fog.channel("density") = cflt(0.2);
    fog_scene.rebuild_index();
    const AovPlan plan = plan_for(fog_scene, "build/outstage_fog.tga", "", "build");

    std::string display, err;
    std::remove("build/outstage_fog.tga");  // a prior gate run may have left it
    RenderFrame no_depth{linear.data(), w, h, nullptr};
    ok(!write_render_files(fog_scene, plan, no_depth, &display, &err),
       "PC4: fog refuses a frame without depth");
    ok(err.find("depth pass") != std::string::npos,
       "PC4: the refusal names the depth pass");
    ok(!file_exists("build/outstage_fog.tga"), "no fogged file without depth");

    AovBuffers aovs = make_aovs(w, h, kAovBitDepth);
    RenderFrame with_depth{linear.data(), w, h, &aovs};
    ok(write_render_files(fog_scene, plan, with_depth, &display, &err),
       "PC4: fog writes with the depth pass");

    PostSettings post;
    std::string post_err;
    ok(build_post_settings(fog_scene, &post, &post_err), "PC4: fog post builds");
    AtrousGuides guides;
    guides.depth = aovs.depth.data();
    guides.width = w;
    guides.height = h;
    std::vector<unsigned char> expected(size_t(w) * h * 3);
    apply_post(linear.data(), w, h, post, &guides, expected.data());
    const std::vector<unsigned char> blob = read_file("build/outstage_fog.tga");
    bool pixels_ok = blob.size() == 18 + size_t(w) * h * 3;
    for (size_t i = 0; pixels_ok && i < size_t(w) * h; ++i) {
      if (blob[18 + i * 3 + 0] != expected[i * 3 + 2] ||
          blob[18 + i * 3 + 1] != expected[i * 3 + 1] ||
          blob[18 + i * 3 + 2] != expected[i * 3 + 0])
        pixels_ok = false;
    }
    ok(pixels_ok, "PC4: the TGA carries the fogged pixels");

    std::vector<unsigned char> unfogged(size_t(w) * h * 3);
    PostSettings plain = post;
    plain.fog = false;
    apply_post(linear.data(), w, h, plain, unfogged.data());
    ok(unfogged != expected, "PC4: the depth pass changes the output");
  }

  // 2c — PC7 height falloff: the TGA stage also requires the world-position
  // guide and names its absence.
  {
    Scene fog_scene = make_demo_scene();
    auto& fog = fog_scene.add(9002, "Fog", "fog");
    fog.channel("color") = cvec3(0.5, 0.6, 0.8);
    fog.channel("density") = cflt(0.2);
    fog.channel("height") = cflt(0.0);
    fog.channel("heightFalloff") = cflt(5.0);
    fog_scene.rebuild_index();
    const AovPlan plan =
        plan_for(fog_scene, "build/outstage_fog_height.tga", "", "build");

    std::string display, err;
    std::remove("build/outstage_fog_height.tga");
    AovBuffers depth_only = make_aovs(w, h, kAovBitDepth);
    RenderFrame depth_frame{linear.data(), w, h, &depth_only};
    ok(!write_render_files(fog_scene, plan, depth_frame, &display, &err),
       "PC7: height fog refuses a frame without position");
    ok(err.find("world-position") != std::string::npos,
       "PC7: the refusal names the world-position pass");

    AovBuffers both = make_aovs(w, h, kAovBitDepth | kAovBitPosition);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
      both.position[i * 3 + 0] = float(i % w) * 0.25f;
      both.position[i * 3 + 1] = float(i / w) * 0.5f;
      both.position[i * 3 + 2] = 0.0f;
    }
    RenderFrame both_frame{linear.data(), w, h, &both};
    ok(write_render_files(fog_scene, plan, both_frame, &display, &err),
       "PC7: height fog writes with depth and position");
    ok(file_exists("build/outstage_fog_height.tga"),
       "PC7: the height-fogged TGA exists");
  }

  // 3 — EXR beauty is the raw linear frame (post is not applied).
  {
    const AovPlan plan = plan_for(scene, "build/outstage_beauty.exr", "", "build");
    std::string display, err;
    RenderFrame frame{linear.data(), w, h, nullptr};
    ok(write_render_files(scene, plan, frame, &display, &err), "write exr beauty");
    ok(display == "linear EXR", "exr display note");

    const std::vector<unsigned char> blob = read_file("build/outstage_beauty.exr");
    ok(blob.size() > 4 && std::memcmp(blob.data(), kExrMagic, 4) == 0,
       "exr beauty magic");

    ok(write_exr_rgb("build/outstage_beauty_ref.exr", w, h, linear, &err),
       "reference exr");
    ok(blob == read_file("build/outstage_beauty_ref.exr"),
       "exr beauty is byte-identical to raw linear");
  }

  // 4 — data passes follow the plan, use linear EXR, and channel names Z /
  // material for the scalar passes.
  {
    const AovPlan plan = plan_for(scene, "build/outstage_data.tga",
                                  "beauty,normal,depth,material,albedo,noise",
                                  "build");
    // Beauty has no mask bit; the five requested data channels are the closed
    // set this fixture writes. kAovBitAll also carries the later TV1/TV3
    // volume passes, which this fixture does not request.
    const unsigned want = kAovBitNormal | kAovBitDepth | kAovBitMaterial |
                          kAovBitAlbedo | kAovBitNoise;
    ok(plan.mask == want, "plan requests all requested data passes");
    AovBuffers aovs = make_aovs(w, h, plan.mask);
    std::string display, err;
    RenderFrame frame{linear.data(), w, h, &aovs};
    ok(write_render_files(scene, plan, frame, &display, &err), "write data passes");

    ok(file_exists("build/outstage_data_normal.exr"), "normal exr written");
    ok(file_exists("build/outstage_data_depth.exr"), "depth exr written");
    ok(file_exists("build/outstage_data_material.exr"), "material exr written");
    ok(file_exists("build/outstage_data_albedo.exr"), "albedo exr written");
    ok(file_exists("build/outstage_data_noise.exr"), "noise exr written");

    const std::vector<unsigned char> depth = read_file("build/outstage_data_depth.exr");
    ok(has_bytes(depth, std::string("Z\0", 2)), "depth channel is Z");
    const std::vector<unsigned char> material =
        read_file("build/outstage_data_material.exr");
    ok(has_bytes(material, std::string("material\0", 9)),
       "material channel is material");

    ok(write_exr_rgb("build/outstage_ref_normal.exr", w, h, aovs.normal, &err) &&
           write_exr_scalar("build/outstage_ref_depth.exr", w, h, aovs.depth, "Z",
                            &err) &&
           write_exr_scalar("build/outstage_ref_material.exr", w, h,
                            aovs.material, "material", &err) &&
           write_exr_rgb("build/outstage_ref_albedo.exr", w, h, aovs.albedo, &err) &&
           write_exr_scalar("build/outstage_ref_noise.exr", w, h, aovs.noise,
                            "noise", &err),
       "data-pass references");
    ok(read_file("build/outstage_data_normal.exr") ==
           read_file("build/outstage_ref_normal.exr"),
       "normal pass bytes");
    ok(depth == read_file("build/outstage_ref_depth.exr"), "depth pass bytes");
    ok(material == read_file("build/outstage_ref_material.exr"),
       "material pass bytes");
    ok(read_file("build/outstage_data_albedo.exr") ==
           read_file("build/outstage_ref_albedo.exr"),
       "albedo pass bytes");
    const std::vector<unsigned char> noise =
        read_file("build/outstage_data_noise.exr");
    ok(has_bytes(noise, std::string("noise\0", 6)), "noise channel is noise");
    ok(noise == read_file("build/outstage_ref_noise.exr"), "noise pass bytes");
  }

  // 5 — AOV buffer contract: missing, wrong size, and missing mask bit fail.
  {
    const AovPlan plan = plan_for(scene, "build/outstage_guard.tga",
                                  "beauty,normal,depth", "build");
    AovBuffers aovs = make_aovs(w, h, plan.mask);
    std::string display, err;
    RenderFrame frame{linear.data(), w, h, nullptr};
    ok(!write_render_files(scene, plan, frame, &display, &err),
       "missing aov buffers refused");
    ok(err.find("normal") != std::string::npos, "missing buffer names the pass");

    // Beauty is already written; mismatches are still reported honestly.
    frame.aovs = &aovs;
    aovs.width = w + 1;
    err.clear();
    ok(!write_render_files(scene, plan, frame, &display, &err),
       "mismatched aov dimensions refused");
    ok(err.find("AOV buffers are") != std::string::npos, "dimension error text");

    aovs.width = w;
    aovs.mask = kAovBitNormal;  // depth bit missing
    err.clear();
    ok(!write_render_files(scene, plan, frame, &display, &err),
       "missing aov mask bit refused");
    ok(err.find("depth") != std::string::npos &&
           err.find("mask") != std::string::npos,
       "mask error names the pass");
  }

  // 6 — an unknown channel in a hand-built plan is refused, not shifted.
  {
    AovPlan plan;
    plan.beauty_path = "build/outstage_unknown.tga";
    plan.passes.push_back({kAovBeauty, plan.beauty_path});
    plan.passes.push_back({99, "build/outstage_unknown.exr"});
    std::string display, err;
    RenderFrame frame{linear.data(), w, h, nullptr};
    ok(!write_render_files(scene, plan, frame, &display, &err),
       "unknown channel refused");
    ok(err.find("unknown AOV channel") != std::string::npos,
       "unknown channel error text");
  }

  // 7 — a bad display name fails at post resolution (TGA branch only).
  {
    Scene bad = make_demo_scene();
    bad.find_first("KernelSettings")->channel("display") = cstr("Bogus");
    const AovPlan plan = plan_for(bad, "build/outstage_bad_display.tga", "", "build");
    std::string display, err;
    RenderFrame frame{linear.data(), w, h, nullptr};
    ok(!write_render_files(bad, plan, frame, &display, &err),
       "bad display refused");
    ok(err.find("display") != std::string::npos, "display error text");
    ok(!file_exists("build/outstage_bad_display.tga"),
       "no beauty file when post resolution fails");

    // The EXR branch never resolves post, so the same scene still writes.
    const AovPlan exr_plan =
        plan_for(bad, "build/outstage_bad_display.exr", "", "build");
    err.clear();
    ok(write_render_files(bad, exr_plan, frame, &display, &err),
       "linear exr ignores the display name");
  }

  std::printf("outstage_smoke: PASS (%d checks)\n", checks);
  return 0;
}
