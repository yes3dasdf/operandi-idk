// tetopath — F5 AOV-shaped denoise film channels gate (docs/design/37 §6).
//
// Pins the channel table the display-stage denoiser uploads: beauty is the one
// filtered plane, the AOV slots are guides in film order, offsets are the fp32
// `ChannelsOffset` values in the packed film, and the compact report token is
// verbatim. Also pins the guide policy parser ("auto"/"on"/"off", unknown is an
// error) that makes the feature-AOV vs color-only A/B selectable.
#include "tetopath/denoise_film.h"

#include "tetopath/aov.h"
#include "tetopath/denoise.h"
#include "tetopath/film_layout.h"
#include "tetopath/post.h"
#include "tetopath/scene.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int checks = 0;

void check(bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

void check_summary(const tetopath::DenoiseFilmPlan& plan, const char* want) {
  const std::string got = tetopath::summarize_denoise_film_plan(plan);
  check(got == want, "summary token");
  if (got != want) {
    std::fprintf(stderr, "  got  %s\n  want %s\n", got.c_str(), want);
  }
}

tetopath::Channel cstr(const std::string& value) {
  tetopath::Channel channel;
  channel.type = tetopath::Channel::kString;
  channel.s = value;
  return channel;
}

tetopath::Channel cflt(double value) {
  tetopath::Channel channel;
  channel.type = tetopath::Channel::kFloat;
  channel.f = value;
  return channel;
}

void reindex(tetopath::Scene& scene) {
  scene.by_id.clear();
  for (auto& item : scene.items) scene.by_id[item.id] = &item;
}

bool has(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

}  // namespace

int main() {
  using namespace tetopath;

  const int W = 640;
  const int H = 360;
  const long long px = static_cast<long long>(W) * H;

  // Case 1: beauty only. The historical default is one filtered channel at
  // offset 0; there is nothing to sequence, which is why R3's neutral pacing
  // ("interval 0") reduces to the every-publish path.
  {
    const DenoiseFilmPlan plan = compute_denoise_film_plan(
        compute_film_layout(W, H, 0));
    check(plan.count == 1, "beauty-only plan has one channel");
    check(plan.width == W && plan.height == H, "plan carries the film extent");
    check(plan.filtered_count() == 1, "beauty is the one filtered channel");
    check(plan.guide_count() == 0, "beauty-only plan has no guides");
    check(plan.present_floats == px * 3, "present floats = beauty RGB");
    check(plan.channels[0].offset == 0, "beauty starts at offset 0");
    check(plan.channels[0].components == 3, "beauty is three components");
    check(plan.channels[0].role == DenoiseChannelRole::kBeauty,
          "beauty role");
    check(plan.channels[0].filtered, "beauty is filtered");
    check_summary(plan, "beauty@0:3f");
  }

  // Case 2: every AOV bit. Offsets are contiguous in the F1 film order and the
  // component counts match AovBuffers (normal/albedo 3, depth/material 1).
  {
    const DenoiseFilmPlan plan =
        compute_denoise_film_plan(compute_film_layout(W, H, kAovBitAll));
    check(plan.count == 5, "all-AOV plan has five channels");
    check(plan.filtered_count() == 1, "only beauty is filtered");
    check(plan.guide_count() == 4, "four AOV guides");
    check(plan.present_floats == px * (3 + 3 + 1 + 1 + 3),
          "present floats = every present channel");

    const DenoiseFilmChannel* normal = plan.find("aov:normal");
    const DenoiseFilmChannel* depth = plan.find("aov:depth");
    const DenoiseFilmChannel* material = plan.find("aov:material");
    const DenoiseFilmChannel* albedo = plan.find("aov:albedo");
    check(normal && depth && material && albedo, "every AOV slot is present");
    check(normal->offset == 3 * px && normal->components == 3,
          "normal follows beauty");
    check(depth->offset == 6 * px && depth->components == 1,
          "depth follows normal");
    check(material->offset == 7 * px && material->components == 1,
          "material follows depth");
    check(albedo->offset == 8 * px && albedo->components == 3,
          "albedo follows material");
    check(normal->role == DenoiseChannelRole::kFeatureGuide &&
              albedo->role == DenoiseChannelRole::kFeatureGuide,
          "normal/albedo are OIDN feature guides");
    check(depth->role == DenoiseChannelRole::kEdgeGuide &&
              material->role == DenoiseChannelRole::kEdgeGuide,
          "depth/material are edge guides");
    check(!normal->filtered && !albedo->filtered,
          "guides are never filtered as beauties");
    check_summary(plan,
                  "beauty@0:3f aov:normal@691200:3 aov:depth@1382400:1 "
                  "aov:material@1612800:1 aov:albedo@1843200:3");
  }

  // Case 3: a subset. Absent slots do not reserve an offset.
  {
    const DenoiseFilmPlan plan = compute_denoise_film_plan(
        compute_film_layout(W, H, kAovBitNormal | kAovBitDepth));
    check(plan.count == 3, "subset plan has beauty + two guides");
    check(plan.find("aov:material") == nullptr, "absent slot is not a channel");
    check(plan.find("aov:albedo") == nullptr, "absent slot is not a channel");
    check(plan.find("no_such_slot") == nullptr, "unknown lookup is null");
    check_summary(plan,
                  "beauty@0:3f aov:normal@691200:3 aov:depth@1382400:1");
  }

  // Case 4: an empty film has no upload table.
  {
    const DenoiseFilmPlan plan = compute_denoise_film_plan(
        compute_film_layout(0, 0, kAovBitAll));
    check(plan.count == 0 && plan.present_floats == 0,
          "empty film has no channels");
    check(plan.filtered_count() == 0 && plan.guide_count() == 0,
          "empty film has no filtered/guide channels");
    check(summarize_denoise_film_plan(plan).empty(), "empty summary");
  }

  // Case 5: the guide policy is part of the Denoise post-layer contract.
  // Default "auto" is the historical behavior; "off" is the color-only A/B.
  {
    Scene scene;
    auto& denoise = scene.add(1, "Denoise", "denoise");
    denoise.channel("strength") = cflt(0.5);
    reindex(scene);

    PostSettings post;
    std::string err;
    check(build_post_settings(scene, &post, &err), "default Denoise parses");
    check(post.denoise_guides == "auto", "guides default to auto");

    scene.get(1)->channel("guides") = cstr("off");
    check(build_post_settings(scene, &post, &err), "guides=off parses");
    check(post.denoise_guides == "off", "guides=off selects color-only");

    scene.get(1)->channel("guides") = cstr("on");
    check(build_post_settings(scene, &post, &err), "guides=on parses");
    check(post.denoise_guides == "on", "guides=on is explicit");

    scene.get(1)->channel("guides") = cstr("sometimes");
    PostSettings rejected;
    check(!build_post_settings(scene, &rejected, &err),
          "unknown guide policy is an error");
    check(err.find("guides") != std::string::npos,
          "the error names the guides channel");
  }

  // Case 6: the A/B arms are distinguishable at the post boundary. This is a
  // label/shape check, not a quality gate: the denoiser never decides whether
  // the transport is correct. A missing or failed OIDN device keeps the
  // bilateral fallback, so the block is skipped there.
  if (denoise_available()) {
    const int w = 48, h = 32;
    const size_t n = size_t(w) * size_t(h) * 3;
    std::vector<float> beauty(n), albedo(n), normal(n);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        const float base = 0.2f + 0.5f * float(x) / float(w - 1);
        for (int c = 0; c < 3; ++c) {
          const float speckle = float((x * 13 + y * 7 + c * 5) % 11) / 44.0f;
          beauty[i + c] = base + speckle;
          albedo[i + c] = base;
          normal[i + c] = c == 1 ? 1.0f : 0.0f;
        }
      }
    }
    AtrousGuides guides;
    guides.width = w;
    guides.height = h;
    guides.albedo = albedo.data();
    guides.normal = normal.data();

    PostSettings post;
    post.denoise = true;
    post.denoise_strength = 1.0;
    post.denoise_method = "oidn";
    // "auto" lets a Metal-only OIDN package pick its device; the test skips
    // the labels when the runtime has no usable denoiser device.
    post.denoise_device = "auto";
    post.denoise_quality = "fast";
    PostWorkspace workspace;
    std::vector<float> out(n);

    post.denoise_guides = "on";
    apply_post_float(beauty.data(), w, h, post, &guides, out.data(), &workspace);
    if (has(workspace.denoise_status, "oidn ")) {
      check(has(workspace.denoise_status, "+guides"),
            "guides=on records the feature-guided arm");

      post.denoise_guides = "off";
      apply_post_float(beauty.data(), w, h, post, &guides, out.data(),
                       &workspace);
      check(has(workspace.denoise_status, "color-only") &&
                !has(workspace.denoise_status, "+guides"),
            "guides=off records the color-only arm");

      post.denoise_guides = "auto";
      apply_post_float(beauty.data(), w, h, post, nullptr, out.data(),
                       &workspace);
      check(!has(workspace.denoise_status, "+guides") &&
                !has(workspace.denoise_status, "color-only"),
            "auto with no guides keeps the historical bare label");
      bool finite = true;
      for (float value : out) finite = finite && std::isfinite(value);
      check(finite, "both arms produce a finite display frame");
    } else {
      std::printf("denoise_film_smoke: OIDN unavailable at runtime; "
                  "A/B labels skipped\n");
    }
  } else {
    std::printf("denoise_film_smoke: OIDN not compiled in; "
                "A/B labels skipped\n");
  }

  std::printf("denoise_film_smoke: PASS (%d checks)\n", checks);
  return 0;
}
