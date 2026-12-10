// tetopath — Phase 4 post-stack smoke: kernel settings parsing, ACES anchors,
// layer identity gates, and the fixed stack order's observable effects.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/post.h"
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
Channel cbool(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}
Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}
Channel cint(long long v) {
  Channel c;
  c.type = Channel::kInt;
  c.i = v;
  return c;
}
Channel cvec3(double x, double y, double z) {
  Channel c;
  c.type = Channel::kVec3;
  c.v = {x, y, z};
  return c;
}

double sum(const std::vector<float>& img) {
  double s = 0;
  for (float v : img) s += v;
  return s;
}

double variance(const std::vector<float>& img) {
  if (img.empty()) return 0;
  double m = sum(img) / double(img.size());
  double v = 0;
  for (float x : img) v += (double(x) - m) * (double(x) - m);
  return v / double(img.size());
}

std::vector<float> constant_image(int w, int h, float v) {
  return std::vector<float>(size_t(w) * h * 3, v);
}

// Scene::add appends but does not refresh the id index (the loader does that
// once after parsing); tests that look items up by id rebuild it explicitly.
void reindex(Scene& s) {
  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
}

}  // namespace

int main() {
  // 1 — ACES anchor and range/monotonicity.
  {
    ok(aces_tonemap(0.0) == 0.0, "ACES maps black to black");
    ok(near(aces_tonemap(0.18), 0.2669, 0.005), "ACES 0.18 anchor");
    ok(aces_tonemap(1000.0) <= 1.0 && aces_tonemap(1000.0) >= 0.0,
       "ACES stays in range");
    double prev = -1;
    bool monotonic = true;
    for (double x = 0; x <= 10.0; x += 0.1) {
      const double y = aces_tonemap(x);
      if (y + 1e-12 < prev) monotonic = false;
      prev = y;
    }
    ok(monotonic, "ACES is monotonic over the test range");
  }

  // 2 — defaults: sRGB display, no layers, unit exposure.
  {
    Scene s;
    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "empty scene post defaults build");
    ok(p.exposure == 1.0 && p.display == "sRGB", "default exposure/display");
    ok(!p.denoise && !p.hot_pixels && !p.clamp && !p.bloom && !p.glare &&
           !p.chroma_aberration && !p.vignette && !p.lens_flare && !p.dither &&
           !p.blur && !p.sharpen,
       "all post layers default off");
    ok(p.flare_extent == kFlareDefaultExtent && p.flare_aperture_blades == 0 &&
           p.flare_aperture_aspect == 1.0,
       "PF4: flare extent and aperture defaults");
  }

  // 3 — kernel settings + every layer item parse.
  {
    Scene s;
    auto& ks = s.add(1, "KernelSettings", "kernel");
    ks.channel("exposure") = cflt(2.0);
    ks.channel("display") = cstr("aces");
    ks.channel("dither") = cbool(true);
    ks.channel("ditherStrength") = cflt(0.25);

    auto& dn = s.add(2, "Denoise", "denoise");
    dn.channel("strength") = cflt(0.4);
    auto& hp = s.add(3, "HotPixels", "hot");
    hp.channel("threshold") = cflt(5.0);
    auto& cl = s.add(4, "Clamp", "clamp");
    cl.channel("max") = cflt(4.0);
    auto& ca = s.add(5, "ChromaAberration", "ca");
    ca.channel("amount") = cflt(0.5);
    ca.channel("mask") = cflt(0.25);
    auto& lf = s.add(6, "LensFlare", "flare");
    lf.channel("strength") = cflt(0.3);
    lf.channel("extent") = cflt(2.5);
    lf.channel("minBrightness") = cflt(1.5);
    auto& cam = s.add(8, "Camera", "camera");
    cam.channel("apertureAspect") = cflt(1.5);
    cam.channel("apertureBlades") = cint(6);
    cam.channel("apertureRotation") = cflt(30.0);
    cam.channel("apertureRoundedness") = cflt(0.25);
    auto& di = s.add(7, "Dither", "dither");
    di.channel("strength") = cflt(0.5);
    reindex(s);

    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "full post settings build");
    ok(p.exposure == 2.0 && p.display == "ACES", "kernel exposure/display parse");
    ok(p.dither && p.dither_strength == 0.5, "dither layer overrides the kernel gate");
    ok(p.denoise && p.denoise_strength == 0.4, "denoise parse");
    ok(p.hot_pixels && p.hot_pixel_threshold == 5.0, "hot-pixel parse");
    ok(p.clamp && p.clamp_max == 4.0, "clamp parse");
    ok(p.chroma_aberration && p.chroma_amount == 0.5, "chroma parse");
    ok(p.chroma_mask == 0.25, "PF5: inline chroma mask parse");
    ok(p.lens_flare && p.flare_strength == 0.3 && p.flare_min_brightness == 1.5 &&
           p.flare_extent == 2.5,
       "flare parse");
    ok(near(p.flare_aperture_aspect, 1.5, 1e-12) &&
           p.flare_aperture_blades == 6 &&
           near(p.flare_aperture_rotation, 30.0, 1e-12) &&
           near(p.flare_aperture_roundedness, 0.25, 1e-12),
       "PF4: camera aperture reaches the flare settings");

    // A disabled layer is absent from the stack.
    s.get(4)->channel("enabled") = cbool(false);
    PostSettings p2;
    ok(build_post_settings(s, &p2, &err), "disabled clamp builds");
    ok(!p2.clamp, "disabled clamp is skipped");

    // The honesty gates.
    Scene bad = s;
    reindex(bad);
    bad.get(1)->channel("display") = cstr("Filmic");
    PostSettings ignored;
    ok(!build_post_settings(bad, &ignored, &err), "unknown display fails");
    Scene dup = s;
    reindex(dup);
    dup.add(8, "LensFlare", "flare2");
    ok(!build_post_settings(dup, &ignored, &err), "duplicate layer fails");
    Scene range = s;
    reindex(range);
    range.get(2)->channel("strength") = cflt(2.0);
    ok(!build_post_settings(range, &ignored, &err), "out-of-range strength fails");
    Scene ca_range = s;
    reindex(ca_range);
    ca_range.get(5)->channel("amount") = cflt(2.0);
    ok(!build_post_settings(ca_range, &ignored, &err),
       "PF1: raw-pixel CA amounts are rejected");
  }

  // 3b — PF2 Bloom item parse, defaults, and honesty gates.
  {
    Scene s;
    auto& b = s.add(1, "Bloom", "bloom");
    b.channel("power") = cflt(0.6);
    b.channel("spreadStart") = cflt(0.001);
    b.channel("spreadEnd") = cflt(0.5);
    b.channel("spectralIntensity") = cflt(0.4);
    b.channel("spectralShift") = cflt(2.0);
    b.channel("minBrightness") = cflt(3.0);
    b.channel("scaleWithFilmSize") = cbool(false);
    reindex(s);
    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "PF2: bloom settings build");
    ok(p.bloom && near(p.bloom_power, 0.6, 1e-9), "PF2: bloom power parse");
    ok(near(p.bloom_spread_start, 0.001, 1e-12) &&
           near(p.bloom_spread_end, 0.5, 1e-12),
       "PF2: bloom spread parse");
    ok(near(p.bloom_spectral_intensity, 0.4, 1e-9) &&
           near(p.bloom_spectral_shift, 2.0, 1e-9),
       "PF2: bloom spectral parse");
    ok(near(p.bloom_min_brightness, 3.0, 1e-9) &&
           !p.bloom_scale_with_film_size,
       "PF2: bloom gate and film-size flag parse");

    // Defaults anchored to the recorded spread pair.
    Scene d;
    d.add(1, "Bloom", "bloom");
    reindex(d);
    PostSettings def;
    ok(build_post_settings(d, &def, &err), "PF2: default bloom builds");
    ok(def.bloom && def.bloom_power == 0.0, "PF2: bloom defaults to power 0");
    ok(near(def.bloom_spread_end / def.bloom_spread_start, 1024.0, 1e-6),
       "PF2: default spread pair spans 1024× (11 levels)");
    ok(def.bloom_scale_with_film_size, "PF2: film-size scaling defaults on");

    Scene dup = s;
    reindex(dup);
    dup.add(2, "Bloom", "bloom2");
    PostSettings ignored;
    ok(!build_post_settings(dup, &ignored, &err), "PF2: duplicate bloom fails");
    Scene bad_power = s;
    reindex(bad_power);
    bad_power.get(1)->channel("power") = cflt(1.5);
    ok(!build_post_settings(bad_power, &ignored, &err),
       "PF2: out-of-range bloom power fails");
    Scene bad_spread = s;
    reindex(bad_spread);
    bad_spread.get(1)->channel("spreadEnd") = cflt(0.0005);
    ok(!build_post_settings(bad_spread, &ignored, &err),
       "PF2: spreadEnd must exceed spreadStart");

    // Spread mapping: on scales with the film length, off is fixed.
    const double on_small =
        bloom_spread_px(kBloomDefaultSpreadStart, 160, 90, true);
    const double on_large =
        bloom_spread_px(kBloomDefaultSpreadStart, 320, 180, true);
    ok(near(on_large, 2.0 * on_small, 1e-12),
       "PF2: spread scales with film size when enabled");
    const double off_small =
        bloom_spread_px(kBloomDefaultSpreadStart, 160, 90, false);
    const double off_large =
        bloom_spread_px(kBloomDefaultSpreadStart, 320, 180, false);
    ok(near(off_small, off_large, 1e-12),
       "PF2: spread is fixed when film-size scaling is off");
    ok(bloom_level_count(kBloomDefaultSpreadStart, kBloomDefaultSpreadEnd, 64) ==
           11,
       "PF2: default spread pair is an 11-level chain");
    ok(bloom_mip_capacity(16, 16) == 3,
       "PF2: mip capacity counts the quarter-res halving chain");
  }

  // 3c — PF3 Glare item parse, defaults, and ray/fan contracts.
  {
    Scene s;
    auto& g = s.add(1, "Glare", "glare");
    g.channel("power") = cflt(0.7);
    g.channel("rayAmount") = cint(7);
    g.channel("angle") = cflt(15.0);
    g.channel("angleBlur") = cflt(20.0);
    g.channel("spreadStart") = cflt(0.002);
    g.channel("spreadEnd") = cflt(0.25);
    g.channel("spectralIntensity") = cflt(0.3);
    g.channel("spectralShift") = cflt(1.5);
    g.channel("minBrightness") = cflt(2.0);
    g.channel("scaleWithFilmSize") = cbool(false);
    reindex(s);
    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "PF3: glare settings build");
    ok(p.glare && near(p.glare_power, 0.7, 1e-9), "PF3: glare power parse");
    ok(p.glare_ray_amount == 7, "PF3: glare rayAmount parse");
    ok(near(p.glare_angle, 15.0, 1e-9) &&
           near(p.glare_angle_blur, 20.0, 1e-9),
       "PF3: glare angle/fan parse");
    ok(near(p.glare_spread_start, 0.002, 1e-12) &&
           near(p.glare_spread_end, 0.25, 1e-12),
       "PF3: glare spread parse");
    ok(near(p.glare_spectral_intensity, 0.3, 1e-9) &&
           near(p.glare_spectral_shift, 1.5, 1e-9),
       "PF3: glare spectral parse");
    ok(near(p.glare_min_brightness, 2.0, 1e-9) &&
           !p.glare_scale_with_film_size,
       "PF3: glare gate and film-size flag parse");

    Scene d;
    d.add(1, "Glare", "glare");
    reindex(d);
    PostSettings def;
    ok(build_post_settings(d, &def, &err), "PF3: default glare builds");
    ok(def.glare && def.glare_power == 0.0,
       "PF3: glare defaults to power 0");
    ok(def.glare_ray_amount == kGlareDefaultRayAmount &&
           def.glare_ray_amount == 5,
       "PF3: glare defaults to five rays");
    ok(near(def.glare_spread_end / def.glare_spread_start, 1024.0, 1e-6),
       "PF3: glare shares the recorded spread pair");
    ok(def.glare_scale_with_film_size, "PF3: glare film-size default");

    Scene dup = s;
    reindex(dup);
    dup.add(2, "Glare", "glare2");
    PostSettings ignored;
    ok(!build_post_settings(dup, &ignored, &err), "PF3: duplicate glare fails");
    Scene bad_rays = s;
    reindex(bad_rays);
    bad_rays.get(1)->channel("rayAmount") = cint(0);
    ok(!build_post_settings(bad_rays, &ignored, &err),
       "PF3: glare rayAmount must be positive");
    Scene bad_fan = s;
    reindex(bad_fan);
    bad_fan.get(1)->channel("angleBlur") = cflt(181.0);
    ok(!build_post_settings(bad_fan, &ignored, &err),
       "PF3: glare fan width is capped at 180 degrees");

    // Even half-circle spacing: angle + 180*k/N, wrapped to one turn.
    ok(near(glare_ray_angle_deg(0.0, 0, 1), 0.0, 1e-12),
       "PF3: one ray keeps the base angle");
    for (int k = 0; k < 5; ++k) {
      ok(near(glare_ray_angle_deg(0.0, k, 5), 36.0 * k, 1e-9),
         "PF3: five rays are evenly spaced over the half circle");
    }
    ok(near(glare_ray_angle_deg(0.0, 10, 11), 180.0 * 10.0 / 11.0, 1e-9),
       "PF3: eleven rays use 180/11 spacing");
    ok(near(glare_ray_angle_deg(350.0, 1, 2), 80.0, 1e-9),
       "PF3: ray angles wrap through one turn");

    ok(glare_fan_sample_count(0.0) == 1, "PF3: zero fan width is one line");
    ok(glare_fan_sample_count(4.0) == 3, "PF3: nonzero fan gets sub-rays");
    ok(glare_fan_sample_count(60.0) > glare_fan_sample_count(10.0),
       "PF3: fan sample count grows with width");
  }

  // 4 — default pipeline is exactly the legacy sRGB encode.
  {
    const int w = 8, h = 6;
    std::vector<float> linear(size_t(w) * h * 3);
    for (size_t i = 0; i < linear.size(); ++i) linear[i] = float((i % 17) / 16.0);
    PostSettings s;
    std::vector<unsigned char> got(linear.size());
    apply_post(linear.data(), w, h, s, got.data());
    std::vector<unsigned char> legacy(linear.size());
    linear_to_srgb8(linear.data(), legacy.size(), legacy.data());
    ok(got == legacy, "default post matches the legacy sRGB encode");
  }

  // 5 — exposure and display modes.
  {
    const int w = 2, h = 1;
    std::vector<float> linear = {0.25f, 0.5f, 1.0f, 0.25f, 0.5f, 1.0f};
    PostSettings s;
    s.display = "Linear";
    s.exposure = 2.0;
    std::vector<float> out(linear.size());
    apply_post_float(linear.data(), w, h, s, out.data());
    ok(near(out[0], 0.5, 1e-6) && near(out[1], 1.0, 1e-6) &&
           near(out[2], 2.0, 1e-6),
       "linear display applies exposure only");

    s.exposure = 1.0;
    s.display = "ACES";
    apply_post_float(linear.data(), w, h, s, out.data());
    ok(near(out[0], aces_tonemap(0.25), 1e-6), "ACES display path");
    s.display = "sRGB";
    apply_post_float(linear.data(), w, h, s, out.data());
    ok(near(out[0], std::pow(0.25, 1.0 / 2.2), 1e-6), "sRGB display path");

    // Q0 post-off identity: Linear display, unit exposure, no layers must be
    // an exact pass-through of the raw non-negative film.
    s.display = "Linear";
    s.exposure = 1.0;
    std::vector<float> film = {0.0f, 0.125f, 0.5f, 1.0f, 3.25f, 17.0f};
    std::vector<float> pass(film.size());
    apply_post_float(film.data(), 2, 1, s, pass.data());
    ok(std::memcmp(film.data(), pass.data(), film.size() * sizeof(float)) == 0,
       "post-off identity leaves the raw film unchanged");
  }

  // 6 — clamp.
  {
    const int w = 2, h = 1;
    std::vector<float> linear = {0.5f, 1.0f, 4.0f, 2.0f, 3.0f, 8.0f};
    PostSettings s;
    s.display = "Linear";
    s.clamp = true;
    s.clamp_max = 1.5;
    std::vector<float> out(linear.size());
    apply_post_float(linear.data(), w, h, s, out.data());
    ok(out[2] == 1.5f && out[5] == 1.5f && out[0] == 0.5f, "clamp bounds HDR");
  }

  // 7 — dither changes quantization but not the mean much.
  {
    const int w = 16, h = 16;
    std::vector<float> linear = constant_image(w, h, float(0.5));
    PostSettings s;
    s.display = "Linear";
    std::vector<unsigned char> plain(size_t(w) * h * 3);
    apply_post(linear.data(), w, h, s, plain.data());
    bool uniform = true;
    for (unsigned char v : plain) uniform = uniform && v == plain[0];
    ok(uniform, "undithered constant stays uniform");

    s.dither = true;
    s.dither_strength = 1.0;
    std::vector<unsigned char> dithered(size_t(w) * h * 3);
    apply_post(linear.data(), w, h, s, dithered.data());
    bool varied = false;
    double mean = 0;
    for (size_t i = 0; i < dithered.size(); ++i) {
      varied = varied || dithered[i] != plain[i];
      mean += dithered[i];
    }
    mean /= double(dithered.size());
    ok(varied, "dither breaks up a flat field");
    ok(std::fabs(mean - 127.5) < 1.0, "dither preserves the mean");
  }

  // 8 — chroma aberration: identity at 0, channel separation at >0.
  {
    const int w = 16, h = 8;
    std::vector<float> linear(size_t(w) * h * 3, 0.0f);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const float v = float(x) / float(w - 1);
        for (int c = 0; c < 3; ++c) linear[(size_t(y) * w + x) * 3 + c] = v;
      }

    PostSettings s;
    s.display = "Linear";
    std::vector<float> ident(linear.size());
    apply_post_float(linear.data(), w, h, s, ident.data());
    ok(ident == linear, "chroma identity at amount 0");

    s.chroma_aberration = true;
    s.chroma_amount = 0.5;
    std::vector<float> shifted(linear.size());
    apply_post_float(linear.data(), w, h, s, shifted.data());
    bool separated = false;
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        if (shifted[i] != shifted[i + 2]) separated = true;
      }
    ok(separated, "chroma shifts R and B apart");
  }

  // 8b — PF0 chain order: CA runs after the energy family. With a Linear
  // display and unit exposure the stack is a pure composition, so the
  // flare-then-CA reference is built from two single-layer passes and must
  // match the combined run exactly. The old CA-then-flare order is also
  // evaluated to prove the reorder is observable on this fixture.
  {
    const int w = 24, h = 16;
    std::vector<float> linear(size_t(w) * h * 3, 0.0f);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        linear[i] = 0.05f + 0.4f * float(x) / float(w - 1);
        linear[i + 1] = 0.03f + 0.2f * float(y) / float(h - 1);
        linear[i + 2] = 0.02f;
      }
    }
    const size_t hot = (size_t(6) * w + 18) * 3;
    linear[hot] = linear[hot + 1] = linear[hot + 2] = 20.0f;

    PostSettings flare_only;
    flare_only.display = "Linear";
    flare_only.lens_flare = true;
    flare_only.flare_strength = 0.5;
    flare_only.flare_min_brightness = 1.0;

    PostSettings ca_only;
    ca_only.display = "Linear";
    ca_only.chroma_aberration = true;
    ca_only.chroma_amount = 0.5;

    PostSettings both = flare_only;
    both.chroma_aberration = true;
    both.chroma_amount = ca_only.chroma_amount;

    std::vector<float> flared(linear.size());
    apply_post_float(linear.data(), w, h, flare_only, flared.data());
    std::vector<float> expected(linear.size());
    apply_post_float(flared.data(), w, h, ca_only, expected.data());
    std::vector<float> got(linear.size());
    apply_post_float(linear.data(), w, h, both, got.data());
    ok(got == expected, "PF0: CA applies after the energy family");

    std::vector<float> shifted(linear.size());
    apply_post_float(linear.data(), w, h, ca_only, shifted.data());
    std::vector<float> old_order(linear.size());
    apply_post_float(shifted.data(), w, h, flare_only, old_order.data());
    ok(got != old_order, "PF0: the chain reorder is observable when both run");
  }

  // 8c — PF1: the normalized CA split grows monotonically and 1.0 is the
  // frame-corner reach (the mapping is `amount × corner_distance`).
  {
    const int w = 32, h = 32;
    std::vector<float> linear(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const float v = float(x) / float(w - 1);
        for (int c = 0; c < 3; ++c) linear[(size_t(y) * w + x) * 3 + c] = v;
      }

    auto red_delta = [&](double amount) {
      PostSettings s;
      s.display = "Linear";
      s.chroma_aberration = true;
      s.chroma_amount = amount;
      std::vector<float> out(linear.size());
      apply_post_float(linear.data(), w, h, s, out.data());
      double delta = 0;
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
          const size_t i = (size_t(y) * w + x) * 3;
          delta += std::fabs(double(out[i]) - double(linear[i]));
        }
      return delta;
    };

    const double quarter = red_delta(0.25);
    const double half = red_delta(0.5);
    const double full = red_delta(1.0);
    ok(quarter > 0.0 && half > quarter && full > half,
       "PF1: normalized CA amount increases the radial split");

    const double corner = std::sqrt(15.5 * 15.5 + 15.5 * 15.5);
    ok(near(chroma_shift_px(1.0, 32, 32), corner, 1e-9),
       "PF1: CA amount 1.0 reaches the frame corner");
    ok(near(chroma_shift_px(0.5, 32, 32), corner * 0.5, 1e-9),
       "PF1: CA amount 0.5 maps to half the corner distance");
    ok(near(chroma_shift_px(4.0, 32, 32), corner, 1e-9),
       "PF1: CA mapping clamps above 1.0");
  }

  // 8e — PF5: the chroma mask input. The inline `mask` channel is a uniform
  // fallback; a graph link into `mask` samples a procedural texture in screen
  // UV. 1.0 (or a white texture) must be bit-identical to no mask, and an
  // image mask is a loud build error rather than a silent black mask.
  {
    const int w = 32, h = 32;
    std::vector<float> linear(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const double u = double(x) / double(w - 1);
        const double v = double(y) / double(h - 1);
        const size_t i = (size_t(y) * w + x) * 3;
        linear[i] = float(u);
        linear[i + 1] = float(0.5 * (u + v));
        linear[i + 2] = float(v);
      }

    PostSettings plain;
    plain.display = "Linear";
    std::vector<float> plain_out(linear.size());
    apply_post_float(linear.data(), w, h, plain, plain_out.data());

    PostSettings ca;
    ca.display = "Linear";
    ca.chroma_aberration = true;
    ca.chroma_amount = 0.5;
    std::vector<float> ca_out(linear.size());
    apply_post_float(linear.data(), w, h, ca, ca_out.data());
    ok(ca_out != plain_out, "PF5: CA at amount 0.5 changes the frame");

    PostSettings masked = ca;
    masked.chroma_mask = 1.0;
    std::vector<float> masked_out(linear.size());
    apply_post_float(linear.data(), w, h, masked, masked_out.data());
    ok(masked_out == ca_out, "PF5: uniform mask 1.0 is bit-identical");

    masked.chroma_mask = 0.0;
    apply_post_float(linear.data(), w, h, masked, masked_out.data());
    ok(masked_out == plain_out, "PF5: uniform mask 0.0 disables the split");

    masked.chroma_mask = 0.5;
    apply_post_float(linear.data(), w, h, masked, masked_out.data());
    ok(masked_out != ca_out && masked_out != plain_out,
       "PF5: a fractional uniform mask scales the split");

    // Graph texture pin: a white TexConstant is the identity mask.
    auto build_with_mask = [&](const std::string& type, bool checker,
                               PostSettings* out) {
      Scene s;
      auto& item = s.add(1, "ChromaAberration", "ca");
      item.channel("amount") = cflt(0.5);
      auto& tex = s.add(2, type, "mask");
      if (checker) {
        tex.channel("colorA") = cflt(1.0);
        tex.channel("colorB") = cflt(0.0);
        tex.channel("scale") = cvec3(8.0, 8.0, 1.0);
      } else {
        tex.channel("value") = cflt(1.0);
      }
      s.links.push_back({{2, "output"}, {1, "mask"}});
      reindex(s);
      std::string err;
      return build_post_settings(s, out, &err);
    };

    PostSettings tex_mask;
    ok(build_with_mask("TexConstant", false, &tex_mask),
       "PF5: constant mask texture resolves");
    tex_mask.display = "Linear";
    ok(tex_mask.chroma_mask_texture.kind == kTextureConstant,
       "PF5: constant mask keeps the texture kind");
    apply_post_float(linear.data(), w, h, tex_mask, masked_out.data());
    ok(masked_out == ca_out, "PF5: white texture mask is bit-identical");

    // A black constant mask collapses to the no-CA frame.
    PostSettings black;
    {
      Scene s;
      auto& item = s.add(1, "ChromaAberration", "ca");
      item.channel("amount") = cflt(0.5);
      auto& tex = s.add(2, "TexConstant", "mask");
      tex.channel("value") = cflt(0.0);
      s.links.push_back({{2, "output"}, {1, "mask"}});
      reindex(s);
      std::string err;
      ok(build_post_settings(s, &black, &err),
         "PF5: black constant mask resolves");
    }
    black.display = "Linear";
    apply_post_float(linear.data(), w, h, black, masked_out.data());
    ok(masked_out == plain_out, "PF5: black texture mask disables the split");

    // A checker mask varies the split spatially: some pixels differ from the
    // uniform run, the result is finite, and the range stays bounded.
    PostSettings checker;
    ok(build_with_mask("TexChecker", true, &checker),
       "PF5: checker mask texture resolves");
    checker.display = "Linear";
    std::vector<float> checker_out(linear.size());
    apply_post_float(linear.data(), w, h, checker, checker_out.data());
    bool differs = false, finite = true;
    for (size_t i = 0; i < checker_out.size(); ++i) {
      if (checker_out[i] != ca_out[i]) differs = true;
      if (!std::isfinite(checker_out[i])) finite = false;
    }
    ok(differs && finite, "PF5: checker mask varies the split spatially");

    // Image masks are deferred, not silently ignored.
    {
      Scene s;
      s.add(1, "ChromaAberration", "ca");
      auto& tex = s.add(2, "TexImage", "mask");
      tex.channel("file") = cstr("mask.png");
      s.links.push_back({{2, "output"}, {1, "mask"}});
      reindex(s);
      PostSettings rejected;
      std::string err;
      ok(!build_post_settings(s, &rejected, &err) &&
             err.find("image masks") != std::string::npos,
         "PF5: image mask is a loud error");
    }
  }

  // 8d — PF2 Bloom: off identity, bounded energy from a single bright source,
  // and deterministic rainbow colorize.
  {
    const int w = 64, h = 64;
    std::vector<float> linear(size_t(w) * h * 3, 0.01f);
    const size_t hot = (size_t(h / 2) * w + w / 2) * 3;
    linear[hot] = linear[hot + 1] = linear[hot + 2] = 1000.0f;

    PostSettings off;
    off.display = "Linear";
    std::vector<float> plain(linear.size());
    apply_post_float(linear.data(), w, h, off, plain.data());

    // A present item with power 0 is the same identity as an absent item.
    PostSettings zero = off;
    zero.bloom = true;
    zero.bloom_power = 0.0;
    std::vector<float> zeroed(linear.size());
    apply_post_float(linear.data(), w, h, zero, zeroed.data());
    ok(zeroed == plain, "PF2: bloom power 0 is the identity");

    PostSettings bloom = off;
    bloom.bloom = true;
    bloom.bloom_power = 0.5;
    bloom.bloom_min_brightness = 1.0;
    std::vector<float> lit(linear.size());
    apply_post_float(linear.data(), w, h, bloom, lit.data());

    double added = 0.0;
    for (size_t i = 0; i < lit.size(); ++i)
      added += double(lit[i]) - double(plain[i]);
    // The quarter-res seed is upsampled back across its 4×4 footprint, so each
    // mip level recovers roughly the source energy; `weight_i = power/levels`
    // therefore bounds the chain at `power × source energy`.
    const double source_energy = 3.0 * 1000.0;
    ok(added > 0.0, "PF2: bloom adds energy from a bright source");
    ok(added <= bloom.bloom_power * source_energy * 1.05,
       "PF2: bloom stays within power × source energy");
    ok(lit[hot] > plain[hot], "PF2: bloom leaves the source at least as bright");

    // Rainbow colorize is deterministic and actually tints when enabled.
    PostSettings spectral = bloom;
    spectral.bloom_spectral_intensity = 0.8;
    spectral.bloom_spectral_shift = 0.0;
    std::vector<float> tinted(linear.size());
    std::vector<float> tinted_again(linear.size());
    apply_post_float(linear.data(), w, h, spectral, tinted.data());
    apply_post_float(linear.data(), w, h, spectral, tinted_again.data());
    ok(tinted == tinted_again, "PF2: spectral bloom is deterministic");
    ok(tinted != lit, "PF2: spectral intensity changes the accumulation");

    // Scale-with-film-size parity at 2×: same proportion, double the radius.
    ok(near(bloom_spread_px(kBloomDefaultSpreadStart, 320, 180, true),
             2.0 * bloom_spread_px(kBloomDefaultSpreadStart, 160, 90, true),
             1e-12),
       "PF2: film-size bloom doubles its radius at 2× extent");
  }

  // 8e — PF3 Glare: off identity, directional ray, fan width, determinism,
  // and the shared power-normalized energy bound.
  {
    const int w = 64, h = 64;
    std::vector<float> linear(size_t(w) * h * 3, 0.01f);
    const size_t hot = (size_t(h / 2) * w + w / 2) * 3;
    linear[hot] = linear[hot + 1] = linear[hot + 2] = 1000.0f;

    PostSettings off;
    off.display = "Linear";
    std::vector<float> plain(linear.size());
    apply_post_float(linear.data(), w, h, off, plain.data());

    PostSettings zero = off;
    zero.glare = true;
    zero.glare_power = 0.0;
    std::vector<float> zeroed(linear.size());
    apply_post_float(linear.data(), w, h, zero, zeroed.data());
    ok(zeroed == plain, "PF3: glare power 0 is the identity");

    PostSettings ray = off;
    ray.glare = true;
    ray.glare_power = 0.5;
    ray.glare_min_brightness = 1.0;
    ray.glare_ray_amount = 1;
    ray.glare_angle = 0.0;
    ray.glare_angle_blur = 0.0;
    std::vector<float> along_x(linear.size());
    apply_post_float(linear.data(), w, h, ray, along_x.data());
    std::vector<float> along_x_again(linear.size());
    apply_post_float(linear.data(), w, h, ray, along_x_again.data());
    ok(along_x == along_x_again, "PF3: glare is deterministic (no RNG)");

    auto added_moments = [&](const std::vector<float>& lit, double* sum_out,
                             double* x_var, double* y_var) {
      const double cx = (w - 1) * 0.5, cy = (h - 1) * 0.5;
      double s = 0, sx = 0, sy = 0;
      for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
          const size_t i = (size_t(y) * w + x) * 3;
          const double a = (double(lit[i]) - double(plain[i])) +
                           (double(lit[i + 1]) - double(plain[i + 1])) +
                           (double(lit[i + 2]) - double(plain[i + 2]));
          s += a;
          sx += a * (x - cx) * (x - cx);
          sy += a * (y - cy) * (y - cy);
        }
      }
      *sum_out = s;
      *x_var = s > 0 ? sx / s : 0.0;
      *y_var = s > 0 ? sy / s : 0.0;
    };

    double total = 0, x_var = 0, y_var = 0;
    added_moments(along_x, &total, &x_var, &y_var);
    const double source_energy = 3.0 * 1000.0;
    ok(total > 0.0, "PF3: glare adds energy from a bright source");
    ok(total <= ray.glare_power * source_energy * 1.10,
       "PF3: glare stays within power × source energy");
    ok(x_var > y_var * 2.0,
       "PF3: a 0-degree single ray streaks horizontally");

    PostSettings vertical = ray;
    vertical.glare_angle = 90.0;
    std::vector<float> along_y(linear.size());
    apply_post_float(linear.data(), w, h, vertical, along_y.data());
    double total_y = 0, x_var_y = 0, y_var_y = 0;
    added_moments(along_y, &total_y, &x_var_y, &y_var_y);
    ok(y_var_y > x_var_y * 2.0,
       "PF3: a 90-degree single ray streaks vertically");

    // A fan widens each ray: the vertical spread grows when angleBlur opens.
    PostSettings fan = ray;
    fan.glare_angle_blur = 90.0;
    std::vector<float> fanned(linear.size());
    apply_post_float(linear.data(), w, h, fan, fanned.data());
    double total_fan = 0, x_var_fan = 0, y_var_fan = 0;
    added_moments(fanned, &total_fan, &x_var_fan, &y_var_fan);
    ok(y_var_fan > y_var * 1.5,
       "PF3: angle blur fans a ray into a wider angular range");

    // Same power, more rays: the total stays within the same bound.
    PostSettings many = fan;
    many.glare_ray_amount = 11;
    std::vector<float> eleven(linear.size());
    apply_post_float(linear.data(), w, h, many, eleven.data());
    double total_many = 0, x_var_many = 0, y_var_many = 0;
    added_moments(eleven, &total_many, &x_var_many, &y_var_many);
    ok(total_many <= many.glare_power * source_energy * 1.10,
       "PF3: shared power bounds every ray count");
    ok(near(total_many, total_fan, total_fan * 0.25),
       "PF3: ray count redistributes energy, it does not multiply it");

    // Film-size parity uses the same spread mapping as bloom.
    ok(near(bloom_spread_px(kBloomDefaultSpreadStart, 320, 180, true),
             2.0 * bloom_spread_px(kBloomDefaultSpreadStart, 160, 90, true),
             1e-12),
       "PF3: glare shares the film-size spread contract");
  }

  // 8f — PF4 LensFlare: blade silhouette contract, source-energy bound,
  // extent monotonicity, and aperture-driven primary shape.
  {
    // Circle: isotropic, soft rim, outside is zero.
    ok(flare_aperture_weight(0.5, 0.0, 1.0, 0, 0.0, 0.0) == 1.0,
       "PF4: circle aperture is filled at half radius");
    ok(flare_aperture_weight(0.45, 0.0, 1.0, 0, 0.0, 0.0) ==
           flare_aperture_weight(0.0, 0.45, 1.0, 0, 0.0, 0.0),
       "PF4: circle aperture is isotropic");
    ok(flare_aperture_weight(1.2, 0.0, 1.0, 0, 0.0, 0.0) == 0.0,
       "PF4: circle aperture is empty outside the radius");
    // Square (blades = 4, rotation 0): diamond with corners on the axes.
    ok(flare_aperture_weight(0.9, 0.0, 1.0, 4, 0.0, 0.0) > 0.5,
       "PF4: four-blade aperture reaches the axis");
    ok(flare_aperture_weight(0.6, 0.6, 1.0, 4, 0.0, 0.0) == 0.0,
       "PF4: four-blade aperture clips the diagonal corner");
    // Rotation 45° turns the diamond into a square.
    ok(flare_aperture_weight(0.6, 0.6, 1.0, 4, 45.0, 0.0) > 0.5,
       "PF4: aperture rotation turns the blade polygon");
    ok(flare_aperture_weight(0.9, 0.0, 1.0, 4, 45.0, 0.0) == 0.0,
       "PF4: rotated aperture clips the axis");
    ok(flare_aperture_weight(0.6, 0.6, 1.0, 4, 0.0, 1.0) ==
           flare_aperture_weight(0.6, 0.6, 1.0, 0, 0.0, 0.0),
       "PF4: full roundedness is the circle silhouette");
    // Aspect stretches X only.
    ok(flare_aperture_weight(1.5, 0.0, 2.0, 0, 0.0, 0.0) > 0.5,
       "PF4: aperture aspect stretches the X radius");
    ok(flare_aperture_weight(0.0, 1.5, 2.0, 0, 0.0, 0.0) == 0.0,
       "PF4: aperture aspect keeps the Y radius");

    const int w = 64, h = 64;
    std::vector<float> linear(size_t(w) * h * 3, 0.01f);
    for (int y = 30; y < 34; ++y)
      for (int x = 30; x < 34; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        linear[i] = linear[i + 1] = linear[i + 2] = 1000.0f;
      }
    const double source_energy = 3.0 * 1000.0 * 16.0;  // full-res 4×4 block

    auto added_moments = [&](double strength, double extent, int blades,
                             double* sum_out, double* spread_out,
                             std::vector<float>* out) {
      PostSettings s;
      s.display = "Linear";
      s.lens_flare = true;
      s.flare_strength = strength;
      s.flare_extent = extent;
      s.flare_min_brightness = 1.0;
      s.flare_aperture_blades = blades;
      out->assign(linear.size(), 0.0f);
      apply_post_float(linear.data(), w, h, s, out->data());
      const double cx = (w - 1) * 0.5, cy = (h - 1) * 0.5;
      double total = 0, second = 0;
      for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
          const size_t i = (size_t(y) * w + x) * 3;
          const double a = (double((*out)[i]) - double(linear[i])) +
                           (double((*out)[i + 1]) - double(linear[i + 1])) +
                           (double((*out)[i + 2]) - double(linear[i + 2]));
          total += a;
          second += a * ((x - cx) * (x - cx) + (y - cy) * (y - cy));
        }
      }
      *sum_out = total;
      *spread_out = total > 0.0 ? second / total : 0.0;
    };

    std::vector<float> render;
    double sum_zero = 0, spread_zero = 0;
    added_moments(0.0, 1.0, 0, &sum_zero, &spread_zero, &render);
    ok(sum_zero == 0.0, "PF4: strength 0 is the identity");
    for (double strength : {0.5, 1.0}) {
      double added = 0, spread = 0;
      added_moments(strength, 1.0, 0, &added, &spread, &render);
      ok(added <= strength * source_energy * 1.10,
         "PF4: ghosts plus primary stay within strength x source energy");
    }

    double spread_half = 0, spread_one = 0, spread_two = 0;
    double sum_half = 0, sum_one = 0, sum_two = 0;
    added_moments(0.5, 0.5, 0, &sum_half, &spread_half, &render);
    added_moments(0.5, 1.0, 0, &sum_one, &spread_one, &render);
    added_moments(0.5, 2.0, 0, &sum_two, &spread_two, &render);
    ok(spread_two > spread_one && spread_one > spread_half,
       "PF4: extent lengthens the flare axis monotonically");

    std::vector<float> round_flare, blade_flare;
    double sum_round = 0, spread_round = 0;
    double sum_blade = 0, spread_blade = 0;
    added_moments(0.5, 1.0, 0, &sum_round, &spread_round, &round_flare);
    added_moments(0.5, 1.0, 4, &sum_blade, &spread_blade, &blade_flare);
    ok(round_flare != blade_flare,
       "PF4: the camera aperture changes the primary silhouette");
    ok(sum_blade <= sum_round * 1.10,
       "PF4: the blade silhouette keeps the same energy bound");
  }

  // 8g — PF7 completion extras: film-size spectral compensation and the
  // Vignette layer's strength/floor contract.
  {
    // The recorded stability formula adds log2(image_length) to the hue phase
    // in mip units. The reference length is normalized to 1000 px, so a 2×
    // film adds exactly one mip step and the off switch leaves it absolute.
    ok(near(spectral_phase_mips(0.25, 1000, 1000, true), 0.25, 1e-12),
       "PF7: film-size spectral phase is zero at the reference length");
    ok(near(spectral_phase_mips(0.25, 2000, 1000, true), 1.25, 1e-12),
       "PF7: a 2x film adds log2(2) mip units to the phase");
    ok(near(spectral_phase_mips(0.25, 2000, 1000, false), 0.25, 1e-12),
       "PF7: fixed-reference spectral phase is uncompensated");
    const double small_phase = spectral_phase_mips(0.4, 1000, 1000, true);
    const double large_phase = spectral_phase_mips(0.4, 2000, 1000, true);
    // Level i at 2× must carry the hue of level i+1 at 1×.
    ok(near((large_phase + 3.0) / 6.0, (small_phase + 4.0) / 6.0, 1e-12),
       "PF7: 2x A/B keeps the hue of the matching physical mip");

    // Vignette falloff: zero at the centre, one at the corners, symmetric.
    ok(vignette_falloff(0.0, 0.0) == 0.0, "PF7: vignette centre has no falloff");
    ok(near(vignette_falloff(1.0, 1.0), 1.0, 1e-12),
       "PF7: vignette corner reaches full falloff");
    ok(vignette_falloff(0.5, 0.0) < vignette_falloff(1.0, 1.0),
       "PF7: vignette falloff grows toward the corner");
    ok(vignette_falloff(-1.0, 1.0) == vignette_falloff(1.0, 1.0),
       "PF7: vignette falloff is symmetric");
    ok(vignette_gain(0.0, 1.0, 1.0) == 1.0,
       "PF7: vignette strength 0 is the identity");
    ok(vignette_gain(1.0, 0.0, 0.0) == 1.0,
       "PF7: vignette gain is 1 at the centre");
    ok(vignette_gain(1.0, 1.0, 1.0) >= kPostDisplayFloor,
       "PF7: strength 1 never falls below the display floor");
    ok(vignette_gain(2.0, 1.0, 1.0) >= kPostDisplayFloor,
       "PF7: falloff above 1 still respects the display floor");
    ok(vignette_gain(1.0, 1.0, 1.0) < vignette_gain(0.5, 1.0, 1.0),
       "PF7: stronger vignette darkens the corner more");

    // Item parse: 0 default is the identity, duplicate and range are loud.
    Scene s;
    auto& v = s.add(1, "Vignette", "vignette");
    v.channel("strength") = cflt(0.7);
    reindex(s);
    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "PF7: vignette settings build");
    ok(p.vignette && near(p.vignette_strength, 0.7, 1e-9),
       "PF7: vignette strength parses");
    Scene d;
    d.add(1, "Vignette", "vignette");
    reindex(d);
    PostSettings def;
    ok(build_post_settings(d, &def, &err) && def.vignette &&
           def.vignette_strength == 0.0,
       "PF7: vignette defaults to the identity strength");
    Scene dup = s;
    reindex(dup);
    dup.add(2, "Vignette", "vignette2");
    PostSettings ignored;
    ok(!build_post_settings(dup, &ignored, &err),
       "PF7: duplicate vignette fails");
    Scene range = s;
    reindex(range);
    range.get(1)->channel("strength") = cflt(1.5);
    ok(!build_post_settings(range, &ignored, &err),
       "PF7: out-of-range vignette strength fails");

    // Pixel identity, floor, and symmetry on a mid-grey frame.
    const int w = 33, h = 33;
    std::vector<float> linear = constant_image(w, h, 0.5f);
    PostSettings off;
    off.display = "Linear";
    std::vector<float> plain(linear.size());
    apply_post_float(linear.data(), w, h, off, plain.data());
    PostSettings vg = off;
    vg.vignette = true;
    vg.vignette_strength = 1.0;
    std::vector<float> shaded(linear.size());
    apply_post_float(linear.data(), w, h, vg, shaded.data());
    const size_t center = (size_t(h / 2) * w + w / 2) * 3;
    const size_t corner = 0;
    ok(shaded[center] == plain[center] &&
           shaded[center + 1] == plain[center + 1] &&
           shaded[center + 2] == plain[center + 2],
       "PF7: vignette leaves the centre unchanged");
    ok(shaded[corner] < plain[corner] && shaded[corner] > 0.0f,
       "PF7: vignette darkens the corner but not to black");

    std::vector<unsigned char> bytes(linear.size());
    apply_post(linear.data(), w, h, vg, bytes.data());
    ok(bytes[corner] >= 1 && bytes[corner] < bytes[center],
       "PF7: quantized vignette keeps at least one display level");
  }

  // 8h — PC1 imager spatial filters: Blur before the energy family and
  // Sharpen after Vignette (design/14 §5). Both are identity at their zero
  // effect knob; the Gaussian and threshold semantics are ours.
  {
    ok(blur_radius_px(0.0, 0) == 0, "PC1: blur sigma 0 has no support");
    ok(blur_radius_px(1.0, 0) == 3, "PC1: blur radius is ceil(3*sigma)");
    ok(blur_radius_px(4.0, 0) == 12, "PC1: blur radius grows with sigma");
    ok(blur_radius_px(4.0, 5) == 5, "PC1: maxRadius truncates the kernel");
    ok(blur_radius_px(100.0, 0) == kBlurMaxRadius,
       "PC1: blur radius is capped");
    ok(sharpen_value(1.0, 1.0, 0.5, 0.0) == 1.0,
       "PC1: sharpen leaves a flat neighbourhood unchanged");
    ok(near(sharpen_value(1.0, 0.5, 0.5, 0.0), 1.25, 1e-12),
       "PC1: sharpen adds amount * detail");
    ok(sharpen_value(1.0, 0.9, 0.5, 0.2) == 1.0,
       "PC1: threshold suppresses small detail");
    ok(sharpen_value(0.1, 0.2, 1.0, 0.0) == 0.0,
       "PC1: sharpen clamps to non-negative radiance");

    Scene s;
    auto& b = s.add(1, "Blur", "blur");
    b.channel("sigma") = cflt(2.5);
    b.channel("maxRadius") = cint(7);
    auto& sh = s.add(2, "Sharpen", "sharpen");
    sh.channel("amount") = cflt(0.4);
    sh.channel("sigma") = cflt(1.5);
    sh.channel("threshold") = cflt(0.05);
    reindex(s);
    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "PC1: spatial filter settings build");
    ok(p.blur && near(p.blur_sigma, 2.5, 1e-12) && p.blur_max_radius == 7,
       "PC1: blur knobs parse");
    ok(p.sharpen && near(p.sharpen_amount, 0.4, 1e-12) &&
           near(p.sharpen_sigma, 1.5, 1e-12) &&
           near(p.sharpen_threshold, 0.05, 1e-12),
       "PC1: sharpen knobs parse");

    Scene defaults;
    defaults.add(1, "Blur", "blur");
    defaults.add(2, "Sharpen", "sharpen");
    reindex(defaults);
    PostSettings d;
    ok(build_post_settings(defaults, &d, &err) && d.blur && d.sharpen &&
           d.blur_sigma == 0.0 && d.blur_max_radius == 0 &&
           d.sharpen_amount == 0.0 && near(d.sharpen_sigma, 1.0, 1e-12) &&
           d.sharpen_threshold == 0.0,
       "PC1: spatial filters default to the identity");

    Scene dup;
    dup.add(1, "Blur", "blur");
    dup.add(2, "Blur", "blur2");
    reindex(dup);
    ok(!build_post_settings(dup, &d, &err), "PC1: duplicate Blur fails");
    Scene bad_sigma;
    auto& bs = bad_sigma.add(1, "Blur", "blur");
    bs.channel("sigma") = cflt(100.0);
    reindex(bad_sigma);
    ok(!build_post_settings(bad_sigma, &d, &err),
       "PC1: out-of-range blur sigma fails");
    Scene bad_radius;
    auto& br = bad_radius.add(1, "Blur", "blur");
    br.channel("maxRadius") = cint(200);
    reindex(bad_radius);
    ok(!build_post_settings(bad_radius, &d, &err),
       "PC1: out-of-range blur maxRadius fails");
    Scene bad_amount;
    auto& ba = bad_amount.add(1, "Sharpen", "sharpen");
    ba.channel("amount") = cflt(2.0);
    reindex(bad_amount);
    ok(!build_post_settings(bad_amount, &d, &err),
       "PC1: out-of-range sharpen amount fails");

    // A constant frame is unchanged by a normalized Gaussian (the blur layer
    // is energy preserving at the edges too, because coordinates clamp).
    const int w = 17, h = 17;
    std::vector<float> flat = constant_image(w, h, 0.5f);
    PostSettings blur = p;
    blur.sharpen = false;
    blur.display = "Linear";
    std::vector<float> blurred(flat.size());
    apply_post_float(flat.data(), w, h, blur, blurred.data());
    bool flat_ok = true;
    for (float v : blurred) flat_ok = flat_ok && near(v, 0.5, 1e-6);
    ok(flat_ok, "PC1: blur preserves a constant frame");

    // An impulse spreads symmetrically and keeps its energy.
    std::vector<float> impulse(size_t(w) * h * 3, 0.0f);
    const size_t center = (size_t(h / 2) * w + w / 2) * 3;
    impulse[center] = impulse[center + 1] = impulse[center + 2] = 1.0f;
    PostSettings soft;
    soft.display = "Linear";
    soft.blur = true;
    soft.blur_sigma = 2.0;
    std::vector<float> spread(impulse.size());
    apply_post_float(impulse.data(), w, h, soft, spread.data());
    const size_t left = (size_t(h / 2) * w + (w / 2 - 1)) * 3;
    const size_t right = (size_t(h / 2) * w + (w / 2 + 1)) * 3;
    const size_t up = (size_t(h / 2 - 1) * w + w / 2) * 3;
    const size_t down = (size_t(h / 2 + 1) * w + w / 2) * 3;
    ok(spread[center] < 1.0f && spread[left] > 0.0f && spread[right] > 0.0f &&
           spread[up] > 0.0f && spread[down] > 0.0f,
       "PC1: blur spreads an impulse to its neighbours");
    ok(near(spread[left], spread[right], 1e-7) &&
           near(spread[up], spread[down], 1e-7) &&
           near(spread[left], spread[up], 1e-7),
       "PC1: blur is symmetric");
    ok(near(sum(spread), sum(impulse), 1e-4),
       "PC1: blur preserves total energy");

    // Larger sigma is softer; a small maxRadius truncates the spread.
    PostSettings wider = soft;
    wider.blur_sigma = 4.0;
    std::vector<float> wider_out(impulse.size());
    apply_post_float(impulse.data(), w, h, wider, wider_out.data());
    ok(wider_out[center] < spread[center],
       "PC1: larger sigma lowers the impulse peak");
    PostSettings truncated = soft;
    truncated.blur_max_radius = 1;
    std::vector<float> truncated_out(impulse.size());
    apply_post_float(impulse.data(), w, h, truncated, truncated_out.data());
    const size_t far = (size_t(h / 2) * w + (w / 2 + 3)) * 3;
    ok(truncated_out[far] == 0.0f && spread[far] > 0.0f,
       "PC1: maxRadius truncates the Gaussian support");

    // Sharpen raises contrast at a step edge; amount 0 is the identity.
    std::vector<float> step(size_t(w) * h * 3, 0.1f);
    for (int y = 0; y < h; ++y)
      for (int x = w / 2; x < w; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        step[i] = step[i + 1] = step[i + 2] = 0.9f;
      }
    PostSettings sharp;
    sharp.display = "Linear";
    sharp.sharpen = true;
    sharp.sharpen_amount = 1.0;
    sharp.sharpen_sigma = 1.5;
    std::vector<float> sharpened(step.size());
    apply_post_float(step.data(), w, h, sharp, sharpened.data());
    const size_t dark_edge = (size_t(h / 2) * w + (w / 2 - 1)) * 3;
    const size_t bright_edge = (size_t(h / 2) * w + w / 2) * 3;
    ok(sharpened[bright_edge] > step[bright_edge] &&
           sharpened[dark_edge] < step[dark_edge],
       "PC1: sharpen raises contrast at a step edge");
    PostSettings sharp_zero = sharp;
    sharp_zero.sharpen_amount = 0.0;
    std::vector<float> unchanged(step.size());
    apply_post_float(step.data(), w, h, sharp_zero, unchanged.data());
    ok(unchanged == step, "PC1: sharpen amount 0 is the identity");

    // Threshold gates the detail term: a low-contrast step is untouched when
    // the difference sits below the threshold.
    std::vector<float> low = step;
    for (float& v : low) v = v == 0.9f ? 0.51f : 0.5f;
    PostSettings gated = sharp;
    gated.sharpen_threshold = 0.1;
    std::vector<float> gated_out(low.size());
    apply_post_float(low.data(), w, h, gated, gated_out.data());
    ok(gated_out == low, "PC1: threshold suppresses low-contrast sharpening");
  }

  // 8i — PC2 grading: WhiteBalance maps the chosen white point to (1,1,1), and
  // Curve runs exposure → contrast → saturation → per-channel power. Both are
  // host-only and exact identities at their defaults (design/14 §5).
  {
    const Vec3 gain = white_balance_gain(Vec3{0.5, 1.0, 2.0});
    ok(near(gain.x, 2.0, 1e-12) && near(gain.y, 1.0, 1e-12) &&
           near(gain.z, 0.5, 1e-12),
       "PC2: white-balance gain is the white-point reciprocal");
    const Vec3 neutral = white_balance_gain(Vec3{1.0, 1.0, 1.0});
    ok(neutral.x == 1.0 && neutral.y == 1.0 && neutral.z == 1.0,
       "PC2: a white white point is the identity");
    ok(near(curve_grade(0.5, 1.0, 0.0), 1.0, 1e-12),
       "PC2: +1 stop doubles the value");
    ok(near(curve_grade(0.5, 0.0, 0.0), 0.5, 1e-12),
       "PC2: curve grade defaults to the identity");
    ok(near(curve_grade(kCurvePivot, 0.0, 1.0), kCurvePivot, 1e-12),
       "PC2: contrast pivots around middle grey");
    ok(curve_grade(0.9, 0.0, 1.0) > 0.9 &&
           curve_grade(0.05, 0.0, 1.0) < 0.05,
       "PC2: contrast expands around the pivot");
    ok(curve_grade(0.0, 0.0, 1.0) == 0.0,
       "PC2: contrast clamps to non-negative radiance");
    ok(near(curve_gamma(0.5, 1.0), 0.5, 1e-12),
       "PC2: gamma 1 is the curve identity");
    ok(near(curve_gamma(0.5, 2.0), 0.25, 1e-12),
       "PC2: gamma 2 squares the value");
    ok(near(curve_gamma(0.25, 0.5), 0.5, 1e-12),
       "PC2: gamma 0.5 brightens");

    Scene s;
    auto& wb = s.add(1, "WhiteBalance", "white");
    wb.channel("color") = cvec3(0.5, 1.0, 2.0);
    auto& cv = s.add(2, "Curve", "curve");
    cv.channel("exposure") = cflt(1.0);
    cv.channel("contrast") = cflt(0.2);
    cv.channel("saturation") = cflt(0.5);
    cv.channel("rgbCurve") = cvec3(2.0, 1.0, 0.5);
    reindex(s);
    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "PC2: grading settings build");
    ok(p.white_balance && near(p.white_balance_color.x, 0.5, 1e-12) &&
           near(p.white_balance_color.y, 1.0, 1e-12) &&
           near(p.white_balance_color.z, 2.0, 1e-12),
       "PC2: white-balance color parses");
    ok(p.curve && near(p.curve_exposure, 1.0, 1e-12) &&
           near(p.curve_contrast, 0.2, 1e-12) &&
           near(p.curve_saturation, 0.5, 1e-12),
       "PC2: curve scalar knobs parse");
    ok(near(p.curve_rgb.x, 2.0, 1e-12) && near(p.curve_rgb.y, 1.0, 1e-12) &&
           near(p.curve_rgb.z, 0.5, 1e-12),
       "PC2: curve RGB knobs parse");

    Scene defaults;
    defaults.add(1, "WhiteBalance", "white");
    defaults.add(2, "Curve", "curve");
    reindex(defaults);
    PostSettings d;
    ok(build_post_settings(defaults, &d, &err) && d.white_balance && d.curve &&
           d.white_balance_color.x == 1.0 && d.white_balance_color.y == 1.0 &&
           d.white_balance_color.z == 1.0 && d.curve_exposure == 0.0 &&
           d.curve_contrast == 0.0 && d.curve_saturation == 1.0 &&
           d.curve_rgb.x == 1.0 && d.curve_rgb.y == 1.0 && d.curve_rgb.z == 1.0,
       "PC2: grading layers default to the identity");

    Scene dup_wb;
    dup_wb.add(1, "WhiteBalance", "white");
    dup_wb.add(2, "WhiteBalance", "white2");
    reindex(dup_wb);
    ok(!build_post_settings(dup_wb, &d, &err),
       "PC2: duplicate WhiteBalance fails");
    Scene dup_cv;
    dup_cv.add(1, "Curve", "curve");
    dup_cv.add(2, "Curve", "curve2");
    reindex(dup_cv);
    ok(!build_post_settings(dup_cv, &d, &err), "PC2: duplicate Curve fails");
    Scene bad_white;
    auto& bw = bad_white.add(1, "WhiteBalance", "white");
    bw.channel("color") = cvec3(0.0, 1.0, 1.0);
    reindex(bad_white);
    ok(!build_post_settings(bad_white, &d, &err),
       "PC2: a non-positive white point fails");
    Scene bad_exposure;
    auto& be = bad_exposure.add(1, "Curve", "curve");
    be.channel("exposure") = cflt(9.0);
    reindex(bad_exposure);
    ok(!build_post_settings(bad_exposure, &d, &err),
       "PC2: out-of-range curve exposure fails");
    Scene bad_gamma;
    auto& bg = bad_gamma.add(1, "Curve", "curve");
    bg.channel("rgbCurve") = cvec3(20.0, 1.0, 1.0);
    reindex(bad_gamma);
    ok(!build_post_settings(bad_gamma, &d, &err),
       "PC2: out-of-range curve gamma fails");

    // Defaults are a bit-exact identity, including when the items are present.
    const int w = 9, h = 9;
    std::vector<float> flat = constant_image(w, h, 0.5f);
    PostSettings off;
    off.display = "Linear";
    std::vector<float> plain(flat.size());
    apply_post_float(flat.data(), w, h, off, plain.data());
    PostSettings identity = off;
    identity.white_balance = true;
    identity.curve = true;
    std::vector<float> same(flat.size());
    apply_post_float(flat.data(), w, h, identity, same.data());
    ok(same == plain, "PC2: grading defaults are bit-identical");

    // The chosen white point maps exactly to white.
    std::vector<float> tinted(size_t(w) * h * 3);
    for (size_t i = 0; i + 2 < tinted.size(); i += 3) {
      tinted[i] = 0.5f;
      tinted[i + 1] = 1.0f;
      tinted[i + 2] = 2.0f;
    }
    PostSettings wb_on = off;
    wb_on.white_balance = true;
    wb_on.white_balance_color = Vec3{0.5, 1.0, 2.0};
    std::vector<float> neutralized(tinted.size());
    apply_post_float(tinted.data(), w, h, wb_on, neutralized.data());
    bool white_ok = true;
    for (size_t i = 0; i + 2 < neutralized.size(); i += 3) {
      white_ok = white_ok && near(neutralized[i], 1.0, 1e-6) &&
                 near(neutralized[i + 1], 1.0, 1e-6) &&
                 near(neutralized[i + 2], 1.0, 1e-6);
    }
    ok(white_ok, "PC2: the white point becomes white");

    // Exposure, saturation, and the per-channel curve on pixels.
    PostSettings exposed = off;
    exposed.curve = true;
    exposed.curve_exposure = 1.0;
    std::vector<float> brighter(flat.size());
    apply_post_float(flat.data(), w, h, exposed, brighter.data());
    ok(near(brighter[0], 1.0, 1e-6),
       "PC2: +1 stop exposure doubles a 0.5 pixel");

    PostSettings gray = off;
    gray.curve = true;
    gray.curve_saturation = 0.0;
    std::vector<float> desaturated(tinted.size());
    apply_post_float(tinted.data(), w, h, gray, desaturated.data());
    const double luma = 0.2126 * 0.5 + 0.7152 * 1.0 + 0.0722 * 2.0;
    ok(near(desaturated[0], luma, 1e-6) &&
           near(desaturated[1], luma, 1e-6) &&
           near(desaturated[2], luma, 1e-6),
       "PC2: saturation 0 collapses to luminance");

    std::vector<float> step(size_t(w) * h * 3, 0.05f);
    for (int y = 0; y < h; ++y)
      for (int x = w / 2; x < w; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        step[i] = step[i + 1] = step[i + 2] = 0.9f;
      }
    PostSettings contrast = off;
    contrast.curve = true;
    contrast.curve_contrast = 1.0;
    std::vector<float> expanded(step.size());
    apply_post_float(step.data(), w, h, contrast, expanded.data());
    const size_t lo = 0;
    const size_t hi = (size_t(h / 2) * w + w / 2) * 3;
    ok(expanded[lo] < step[lo] && expanded[hi] > step[hi],
       "PC2: contrast expands a step around the pivot");

    PostSettings squared = off;
    squared.curve = true;
    squared.curve_rgb = Vec3{2.0, 2.0, 2.0};
    std::vector<float> gammaed(flat.size());
    apply_post_float(flat.data(), w, h, squared, gammaed.data());
    ok(near(gammaed[0], 0.25, 1e-6),
       "PC2: gamma 2 squares the pixel value");
  }

  // 8j — PC3 `.cube` LUT: text reader, 1D/3D interpolation, domain mapping,
  // amount identity, and the plan gates. The reader accepts the Resolve/Iridas
  // form and the layer runs after Curve with `amount = 0` as the identity.
  {
    std::string err;
    LutTable one_d;
    const char* one_d_text =
        "TITLE \"ramp\"\n"
        "LUT_1D_SIZE 2\n"
        "0 0 0\n"
        "2 2 2\n";
    ok(parse_cube_lut(one_d_text, &one_d, &err) && !one_d.is_3d &&
           one_d.size == 2,
       "PC3: 1D .cube parses with title and size");
    const Vec3 mid = sample_lut(one_d, Vec3{0.5, 0.5, 0.5});
    ok(near(mid.x, 1.0, 1e-12) && near(mid.y, 1.0, 1e-12) &&
           near(mid.z, 1.0, 1e-12),
       "PC3: 1D linear interpolation reaches the midpoint");
    const Vec3 low = sample_lut(one_d, Vec3{-1.0, 0.0, 0.0});
    const Vec3 high = sample_lut(one_d, Vec3{1.0, 1.0, 2.0});
    ok(near(low.x, 0.0, 1e-12) && near(high.x, 2.0, 1e-12),
       "PC3: values clamp to the table edge");

    // A 1D `.cube` triple holds one curve per channel; each input component
    // indexes its own output channel.
    LutTable per_channel;
    const char* per_channel_text =
        "LUT_1D_SIZE 2\n"
        "0 0 0\n"
        "2 4 8\n";
    ok(parse_cube_lut(per_channel_text, &per_channel, &err),
       "PC3: per-channel 1D table parses");
    const Vec3 split =
        sample_lut(per_channel, Vec3{0.5, 0.25, 1.0});
    ok(near(split.x, 1.0, 1e-12) && near(split.y, 1.0, 1e-12) &&
           near(split.z, 8.0, 1e-12),
       "PC3: 1D sampling maps each channel through its own curve");

    LutTable domain;
    const char* domain_text =
        "LUT_1D_SIZE 2\n"
        "DOMAIN_MIN 0 0 0\n"
        "DOMAIN_MAX 2 2 2\n"
        "0 0 0\n"
        "2 2 2\n";
    ok(parse_cube_lut(domain_text, &domain, &err),
       "PC3: DOMAIN_MIN/MAX parse");
    const Vec3 mapped = sample_lut(domain, Vec3{1.0, 1.0, 1.0});
    ok(near(mapped.x, 1.0, 1e-12) && near(mapped.y, 1.0, 1e-12) &&
           near(mapped.z, 1.0, 1e-12),
       "PC3: the declared domain maps to the table");

    LutTable three_d;
    const char* three_d_text =
        "LUT_3D_SIZE 2\n"
        "0 0 0\n1 0 0\n0 1 0\n1 1 0\n"
        "0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
    ok(parse_cube_lut(three_d_text, &three_d, &err) && three_d.is_3d &&
           three_d.size == 2 && three_d.entries.size() == 8,
       "PC3: 3D .cube parses red-fastest");
    const Vec3 corner = sample_lut(three_d, Vec3{1.0, 0.0, 0.0});
    ok(near(corner.x, 1.0, 1e-12) && near(corner.y, 0.0, 1e-12) &&
           near(corner.z, 0.0, 1e-12),
       "PC3: 3D red-fastest indexing is exact at a corner");
    const Vec3 center = sample_lut(three_d, Vec3{0.5, 0.5, 0.5});
    ok(near(center.x, 0.5, 1e-12) && near(center.y, 0.5, 1e-12) &&
           near(center.z, 0.5, 1e-12),
       "PC3: 3D trilinear interpolation is exact for the identity cube");

    LutTable reject;
    ok(!parse_cube_lut("LUT_1D_SIZE 2\n0 0 0\n", &reject, &err),
       "PC3: a short table fails");
    ok(!parse_cube_lut("0 0 0\n1 1 1\n", &reject, &err),
       "PC3: a missing size fails");
    ok(!parse_cube_lut("LUT_1D_SIZE 2\n0 0 x\n1 1 1\n", &reject, &err),
       "PC3: a non-finite entry fails");
    ok(!parse_cube_lut("LUT_3D_SIZE 129\n", &reject, &err),
       "PC3: an oversized cube fails");

    const std::string path = "build/pc3_lut_smoke.cube";
    {
      std::ofstream file(path, std::ios::binary);
      file << one_d_text;
    }
    Scene s;
    auto& lut = s.add(1, "Lut", "look");
    lut.channel("file") = cstr(path);
    lut.channel("amount") = cflt(0.5);
    reindex(s);
    PostSettings p;
    ok(build_post_settings(s, &p, &err), "PC3: LUT settings build");
    ok(p.lut && near(p.lut_amount, 0.5, 1e-12) && p.lut_table &&
           p.lut_table->size == 2,
       "PC3: LUT file and amount parse");

    Scene defaults;
    defaults.add(1, "Lut", "look");
    reindex(defaults);
    PostSettings d;
    ok(!build_post_settings(defaults, &d, &err),
       "PC3: a LUT without a file fails");

    Scene missing;
    auto& m = missing.add(1, "Lut", "look");
    m.channel("file") = cstr("build/does-not-exist.cube");
    reindex(missing);
    ok(!build_post_settings(missing, &d, &err),
       "PC3: a missing LUT file fails");

    Scene dup;
    auto& d1 = dup.add(1, "Lut", "a");
    d1.channel("file") = cstr(path);
    auto& d2 = dup.add(2, "Lut", "b");
    d2.channel("file") = cstr(path);
    reindex(dup);
    ok(!build_post_settings(dup, &d, &err), "PC3: duplicate Lut fails");

    Scene range;
    auto& r = range.add(1, "Lut", "look");
    r.channel("file") = cstr(path);
    r.channel("amount") = cflt(1.5);
    reindex(range);
    ok(!build_post_settings(range, &d, &err),
       "PC3: an out-of-range LUT amount fails");

    // Amount 0 is bit-identical; amount 1 maps the table exactly.
    const int w = 9, h = 9;
    std::vector<float> flat = constant_image(w, h, 0.5f);
    PostSettings off;
    off.display = "Linear";
    std::vector<float> plain(flat.size());
    apply_post_float(flat.data(), w, h, off, plain.data());
    PostSettings identity = off;
    identity.lut = true;
    identity.lut_amount = 0.0;
    auto identity_table = std::make_shared<LutTable>();
    ok(parse_cube_lut(one_d_text, identity_table.get(), &err), "PC3: identity table");
    identity.lut_table = identity_table;
    std::vector<float> same(flat.size());
    apply_post_float(flat.data(), w, h, identity, same.data());
    ok(same == plain, "PC3: LUT amount 0 is bit-identical");

    PostSettings full = off;
    full.lut = true;
    full.lut_amount = 1.0;
    full.lut_table = identity_table;
    std::vector<float> luted(flat.size());
    apply_post_float(flat.data(), w, h, full, luted.data());
    ok(near(luted[0], 1.0, 1e-6),
       "PC3: a 0/2 ramp maps a 0.5 pixel to 1.0");
    std::remove(path.c_str());
  }

  // 9 — lens flare adds energy only when enabled.
  {
    const int w = 24, h = 16;
    std::vector<float> linear(size_t(w) * h * 3, 0.0f);
    const size_t hot = (size_t(4) * w + 4) * 3;
    linear[hot] = linear[hot + 1] = linear[hot + 2] = 20.0f;

    PostSettings s;
    s.display = "Linear";
    std::vector<float> plain(linear.size());
    apply_post_float(linear.data(), w, h, s, plain.data());
    const double base = sum(plain);

    s.lens_flare = true;
    s.flare_strength = 0.5;
    s.flare_min_brightness = 1.0;
    std::vector<float> flare(linear.size());
    apply_post_float(linear.data(), w, h, s, flare.data());
    ok(sum(flare) > base, "lens flare adds energy");

    // PF1: minBrightness is a post-exposure floor. A 200.0 source averages
    // to 12.5 at quarter resolution, clearing 10.0 at exposure 1 but failing
    // at exposure 0.25 (3.125).
    std::vector<float> strong = linear;
    strong[hot] = strong[hot + 1] = strong[hot + 2] = 200.0f;
    PostSettings gate = s;
    gate.exposure = 1.0;
    gate.flare_min_brightness = 10.0;
    std::vector<float> lit(strong.size());
    apply_post_float(strong.data(), w, h, gate, lit.data());
    PostSettings dark_gate = gate;
    dark_gate.exposure = 0.25;
    std::vector<float> dark(strong.size());
    apply_post_float(strong.data(), w, h, dark_gate, dark.data());
    PostSettings dark_plain = dark_gate;
    dark_plain.lens_flare = false;
    std::vector<float> plain_dark(strong.size());
    apply_post_float(strong.data(), w, h, dark_plain, plain_dark.data());
    PostSettings lit_plain = gate;
    lit_plain.lens_flare = false;
    std::vector<float> reference_lit(strong.size());
    apply_post_float(strong.data(), w, h, lit_plain, reference_lit.data());
    ok(sum(lit) > sum(reference_lit),
       "PF1: minBrightness passes a source above the post-exposure floor");
    ok(dark == plain_dark,
       "PF1: minBrightness rejects the same source below the floor");
  }

  // 10 — denoise reduces variance, hot-pixel removal kills a spike.
  {
    const int w = 16, h = 16;
    std::vector<float> linear(size_t(w) * h * 3);
    for (size_t i = 0; i < linear.size(); ++i) {
      const int step = int((i * 37) % 11) - 5;
      linear[i] = float(0.5 + step * 0.01);
    }

    PostSettings s;
    s.display = "Linear";
    std::vector<float> plain(linear.size());
    apply_post_float(linear.data(), w, h, s, plain.data());
    s.denoise = true;
    s.denoise_strength = 1.0;
    std::vector<float> denoised(linear.size());
    apply_post_float(linear.data(), w, h, s, denoised.data());
    ok(variance(denoised) < variance(plain), "denoise reduces variance");

    std::vector<float> spike = constant_image(w, h, 0.2f);
    const size_t center = (size_t(h / 2) * w + w / 2) * 3;
    spike[center] = spike[center + 1] = spike[center + 2] = 10.0f;
    PostSettings hp;
    hp.display = "Linear";
    hp.hot_pixels = true;
    hp.hot_pixel_threshold = 4.0;
    std::vector<float> cleaned(spike.size());
    apply_post_float(spike.data(), w, h, hp, cleaned.data());
    ok(cleaned[center] < 0.3f, "hot-pixel removal replaces a bright spike");
  }

  // 11 — integration: the demo scene builds post settings and renders bytes.
  {
    Scene scene = make_demo_scene();
    PostSettings p;
    std::string err;
    ok(build_post_settings(scene, &p, &err), "demo post settings build");
    RenderOptions opt;
    opt.spp = 1;
    opt.resolution_over = "32x24";
    std::vector<float> img;
    RenderStats st;
    ok(render_core(scene, opt, &img, &st, &err), "demo HDR render for post");
    std::vector<unsigned char> bytes(size_t(st.width) * st.height * 3);
    apply_post(img.data(), st.width, st.height, p, bytes.data());
    bool non_black = false;
    for (unsigned char v : bytes) non_black = non_black || v != 0;
    ok(non_black, "post output contains image data");
  }

  // 12 — P3 post workspace: identical bytes with or without reuse, and no
  // storage growth after the first frame (docs/design/23 §3.3).
  {
    const int w = 24, h = 16;
    std::vector<float> linear(size_t(w) * h * 3);
    for (size_t i = 0; i < linear.size(); ++i)
      linear[i] = float(0.25 + double(i % 13) / 8.0);

    PostSettings s;
    s.display = "sRGB";
    s.dither = true;
    s.denoise = true;
    s.hot_pixels = true;
    s.clamp = true;
    s.blur = true;
    s.blur_sigma = 2.0;
    s.sharpen = true;
    s.sharpen_amount = 0.5;
    s.bloom = true;
    s.bloom_power = 0.5;
    s.glare = true;
    s.glare_power = 0.5;
    s.glare_min_brightness = 1.0;
    s.chroma_aberration = true;
    s.vignette = true;
    s.vignette_strength = 0.5;
    s.lens_flare = true;

    std::vector<unsigned char> expected(size_t(w) * h * 3);
    apply_post(linear.data(), w, h, s, expected.data());

    PostWorkspace ws;
    ok(!ws.sized_for(w, h), "post workspace starts unsized");
    std::vector<unsigned char> got(expected.size());
    apply_post(linear.data(), w, h, s, got.data(), &ws);
    ok(got == expected, "workspace post matches the one-shot overload");
    ok(ws.sized_for(w, h), "post workspace sizes on the first frame");
    const size_t capacity = ws.capacity_floats();

    std::vector<unsigned char> again(expected.size());
    apply_post(linear.data(), w, h, s, again.data(), &ws);
    ok(again == expected, "reused workspace produces identical bytes");
    ok(ws.capacity_floats() == capacity,
       "reused workspace allocates no new storage");

    std::vector<unsigned char> small(size_t(w / 2) * (h / 2) * 3);
    apply_post(linear.data(), w / 2, h / 2, s, small.data(), &ws);
    ok(ws.capacity_floats() == capacity,
       "smaller frame reuses the existing workspace capacity");

    PostSettings off;
    off.display = "Linear";
    std::vector<unsigned char> off_bytes(size_t(w) * h * 3);
    apply_post(linear.data(), w, h, off, off_bytes.data(), &ws);
    std::vector<unsigned char> off_expected(size_t(w) * h * 3);
    apply_post(linear.data(), w, h, off, off_expected.data());
    ok(off_bytes == off_expected, "post-off workspace path matches one-shot");
  }

  std::printf("post_smoke: PASS (%d checks)\n", g_checks);
  return 0;
}
