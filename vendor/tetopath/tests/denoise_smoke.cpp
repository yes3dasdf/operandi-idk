// tetopath — OIDN denoise smoke (docs/design/37).
//
// The backend is optional, so this test always exercises the post-stack
// contract and only runs the image-quality checks when OIDN was compiled in.
// OIDN must reduce synthetic speckle without moving the image mean; the blend
// weight (denoise_strength) is a raw/denoised mix, not a filter sigma.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/denoise.h"
#include "tetopath/post.h"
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

// Deterministic speckle over a smooth ramp: enough high-frequency energy that
// any real denoiser has something to remove.
std::vector<float> noisy_image(int w, int h) {
  std::vector<float> img(size_t(w) * h * 3);
  unsigned state = 0x9e3779b9u;
  const auto next = [&state]() {
    state = state * 1664525u + 1013904223u;
    return float((state >> 8) & 0xffffu) / 65535.0f;  // 0..1
  };
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const float base =
          0.08f + 0.55f * float(x) / float(w - 1) + 0.10f * float(y) / float(h - 1);
      const size_t i = (size_t(y) * w + x) * 3;
      for (int c = 0; c < 3; ++c) {
        img[i + c] = std::max(0.0f, base + (next() - 0.5f) * 0.9f);
      }
    }
  }
  return img;
}

double mean_of(const std::vector<float>& img) {
  double sum = 0;
  for (float v : img) sum += v;
  return img.empty() ? 0.0 : sum / double(img.size());
}

double variance_of(const std::vector<float>& img) {
  const double m = mean_of(img);
  double v = 0;
  for (float x : img) v += (double(x) - m) * (double(x) - m);
  return img.empty() ? 0.0 : v / double(img.size());
}

bool all_finite(const std::vector<float>& img) {
  for (float v : img) {
    if (!std::isfinite(v)) return false;
  }
  return true;
}

// Scene::add appends but does not refresh the id index; lookups by id need it.
void reindex(Scene& s) {
  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
}

}  // namespace

int main() {
  std::printf("denoise_smoke: OIDN %s\n",
              denoise_available() ? "compiled in" : "not compiled in");

  const int w = 96;
  const int h = 72;
  const std::vector<float> raw = noisy_image(w, h);
  const double raw_mean = mean_of(raw);
  const double raw_variance = variance_of(raw);

  // 1 — layer parsing: the new knobs are part of the scene contract and
  // unknown values are errors, not silent fallbacks.
  {
    Scene s;
    auto& dn = s.add(1, "Denoise", "denoise");
    dn.channel("strength") = cflt(0.75);
    dn.channel("quality") = cstr("balanced");
    dn.channel("device") = cstr("cpu");
    reindex(s);

    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "denoise layer parses");
    ok(p.denoise && p.denoise_strength == 0.75, "blend weight parses");
    ok(p.denoise_quality == "balanced" && p.denoise_device == "cpu",
       "quality/device parse");

    s.get(1)->channel("quality") = cstr("ultra");
    PostSettings ignored;
    ok(!build_post_settings(s, &ignored, &err), "unknown quality fails");
    s.get(1)->channel("quality") = cstr("fast");
    s.get(1)->channel("device") = cstr("gpu");
    ok(!build_post_settings(s, &ignored, &err), "unknown device fails");
  }

  // 2 — strength 0 is the identity: no backend call, no bytes changed. This
  // is what keeps default-off frames byte-identical.
  {
    Scene off_scene;
    Scene zero_scene;
    auto& dn = zero_scene.add(1, "Denoise", "denoise");
    dn.channel("strength") = cflt(0.0);

    PostSettings off;
    PostSettings zero;
    std::string err;
    ok(build_post_settings(off_scene, &off, &err), "off post builds");
    ok(build_post_settings(zero_scene, &zero, &err), "strength-0 post builds");

    std::vector<float> off_out(raw.size());
    std::vector<float> zero_out(raw.size());
    PostWorkspace off_ws;
    PostWorkspace zero_ws;
    apply_post_float(raw.data(), w, h, off, off_out.data(), &off_ws);
    apply_post_float(raw.data(), w, h, zero, zero_out.data(), &zero_ws);
    ok(off_out == zero_out, "strength 0 matches the off path byte-for-byte");
    ok(off_ws.denoise_status == "off", "off status is named");
    ok(zero_ws.denoise_status == "off (strength 0)", "zero status is named");
  }

  // 3 — backend quality checks. OIDN is optional; without it the bilateral
  // fallback still has to denoise, which the post stack covers below.
  if (!denoise_available()) {
    DenoiseSettings settings;
    std::vector<float> out(raw.size());
    std::string status;
    std::string err;
    ok(!denoise_apply(raw.data(), w, h, nullptr, nullptr, settings, out.data(),
                      &status, &err),
       "denoise_apply reports a missing backend");
    ok(err.find("not compiled") != std::string::npos, "missing-backend error is named");
  } else {
    const char* devices[] = {"auto", "cpu", "metal"};
    for (const char* device : devices) {
      DenoiseSettings settings;
      settings.quality = "fast";
      settings.device = device;
      std::vector<float> out(raw.size());
      std::string status;
      std::string err;
      if (!denoise_apply(raw.data(), w, h, nullptr, nullptr, settings,
                         out.data(), &status, &err)) {
        // Device availability is a build/runtime property: the official macOS
        // ARM64 OIDN package is Metal-only and reports the CPU type as
        // unsupported. A named lack of a device family is a skip; any other
        // failure is real.
        if (std::string(device) == "metal" ||
            err.find("unsupported device type") != std::string::npos) {
          std::printf("  skip %s: %s\n", device, err.c_str());
          continue;
        }
        std::printf("FAIL denoise_apply(%s): %s\n", device, err.c_str());
        return 1;
      }
      ok(all_finite(out), "denoised image is finite");
      const double out_mean = mean_of(out);
      const double out_variance = variance_of(out);
      ok(out_variance < raw_variance * 0.75,
         "denoise removes most synthetic speckle");
      ok(std::fabs(out_mean - raw_mean) < 0.02 + 0.02 * std::fabs(raw_mean),
         "denoise preserves the mean");
      ok(status.find("fast") != std::string::npos, "status names the quality");
      ok(status.find("ms") != std::string::npos, "status carries the timing");
      std::printf("  %s: variance %.6f -> %.6f, mean %.6f -> %.6f (%s)\n",
                  device, raw_variance, out_variance, raw_mean, out_mean,
                  status.c_str());
    }
  }

  // 4 — post stack: strength 1 actually applies a backend and reports which
  // one ran; the fallback is named when OIDN is absent.
  {
    Scene s;
    auto& dn = s.add(1, "Denoise", "denoise");
    dn.channel("strength") = cflt(1.0);
    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "strength-1 post builds");

    std::vector<float> out(raw.size());
    std::vector<float> baseline(raw.size());
    PostSettings plain;
    PostWorkspace ws;
    PostWorkspace plain_ws;
    apply_post_float(raw.data(), w, h, plain, baseline.data(), &plain_ws);
    apply_post_float(raw.data(), w, h, p, out.data(), &ws);
    ok(!ws.denoise_status.empty(), "denoise status is set");
    if (denoise_available()) {
      ok(ws.denoise_status.rfind("oidn ", 0) == 0, "OIDN ran on the post path");
    } else {
      ok(ws.denoise_status.rfind("bilateral fallback:", 0) == 0,
         "bilateral fallback ran without OIDN");
    }
    ok(variance_of(out) < variance_of(baseline) * 0.75,
       "post path reduces variance");

    // Guided post path: the supervisor requests the clean albedo/normal pair
    // for a guided backend, and the OIDN RT filter must consume it. The status
    // names the guides so a silent fall back to color-only cannot pass. A
    // bilateral fallback is a device problem, already covered above.
    std::vector<float> albedo(size_t(w) * h * 3, 0.5f);
    std::vector<float> normal(size_t(w) * h * 3, 0.0f);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        albedo[i + 0] = 0.2f + 0.6f * float(x) / float(w - 1);
        albedo[i + 1] = 0.2f + 0.6f * float(y) / float(h - 1);
        albedo[i + 2] = 0.4f;
        normal[i + 2] = 1.0f;
      }
    }
    AtrousGuides guides;
    guides.width = w;
    guides.height = h;
    guides.albedo = albedo.data();
    guides.normal = normal.data();
    std::vector<float> guided(raw.size());
    PostWorkspace guided_ws;
    apply_post_float(raw.data(), w, h, p, &guides, guided.data(), &guided_ws);
    ok(all_finite(guided), "guided post output is finite");
    ok(variance_of(guided) < variance_of(baseline) * 0.75,
       "guided post path reduces variance");
    if (denoise_available() &&
        ws.denoise_status.rfind("bilateral fallback:", 0) != 0) {
      ok(guided_ws.denoise_status.find(" +guides") != std::string::npos,
         "guided post status names the albedo/normal input");
    }
    // A mismatched guide extent must not be read: the filter falls back to
    // color-only rather than reading past the plane.
    AtrousGuides wrong = guides;
    wrong.width = w + 1;
    std::vector<float> wrong_out(raw.size());
    PostWorkspace wrong_ws;
    apply_post_float(raw.data(), w, h, p, &wrong, wrong_out.data(), &wrong_ws);
    if (denoise_available() &&
        ws.denoise_status.rfind("bilateral fallback:", 0) != 0) {
      ok(wrong_ws.denoise_status.find(" +guides") == std::string::npos,
         "mismatched guide extent stays color-only");
    }
  }

  std::printf("denoise_smoke: %d checks passed\n", g_checks);
  return 0;
}
