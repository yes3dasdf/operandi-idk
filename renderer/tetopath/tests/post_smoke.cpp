// tetopath — Phase 4 post-stack smoke: kernel settings parsing, ACES anchors,
// layer identity gates, and the fixed stack order's observable effects.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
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
           !p.blur && !p.sharpen && !p.fog,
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
    bad.get(1)->channel("display") = cstr("Bogus");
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

  // 5b — PC5 display variants: canonical parse, published anchors, and the
  // per-pixel dispatch (AgX is RGB-coupled, unlike the scalar transforms).
  {
    for (const auto& spell : {"srgb709", "SRGB709", "filmic", "AgX", "agx"}) {
      Scene s;
      auto& ks = s.add(1, "KernelSettings", "kernel");
      ks.channel("display") = cstr(spell);
      reindex(s);
      PostSettings p;
      std::string err;
      ok(build_post_settings(s, &p, &err),
         "PC5: display spelling parses");
      const std::string want = std::string(spell) == "srgb709" ||
                                       std::string(spell) == "SRGB709"
                                   ? "sRGB709"
                               : std::string(spell) == "filmic" ? "Filmic"
                                                                : "AgX";
      ok(p.display == want, "PC5: display canonicalizes");
    }

    ok(srgb709_encode(0.0) == 0.0 && near(srgb709_encode(0.0031308), 0.04045, 1e-4) &&
           near(srgb709_encode(0.18), 0.461356, 1e-4) &&
           near(srgb709_encode(1.0), 1.0, 1e-6),
       "PC5: piecewise IEC sRGB709 anchors");
    ok(std::pow(0.18, 1.0 / 2.2) < srgb709_encode(0.18),
       "PC5: sRGB709 is distinct from the legacy 1/2.2 power");
    ok(filmic_encode(0.0) == 0.0 && near(filmic_encode(0.18), 0.067110, 1e-4) &&
           near(filmic_encode(1.0), 0.304301, 1e-4) &&
           near(filmic_encode(11.2), 1.0, 1e-6),
       "PC5: Hable filmic fit anchors");
    const Vec3 agx_mid = agx_encode_rgb({0.18, 0.18, 0.18});
    const Vec3 agx_one = agx_encode_rgb({1.0, 1.0, 1.0});
    ok(near(agx_mid.x, 0.4592, 0.005) && near(agx_mid.y, 0.4591, 0.005) &&
           near(agx_mid.z, 0.4591, 0.005),
       "PC5: AgX middle-grey anchor");
    ok(near(agx_one.x, 0.8374, 0.005) && near(agx_one.y, 0.8373, 0.005) &&
           near(agx_one.z, 0.8372, 0.005),
       "PC5: AgX white anchor");
    ok(agx_encode_rgb({0.0, 0.0, 0.0}).x == 0.0,
       "PC5: AgX maps black to black");

    for (const char* name : {"sRGB709", "Filmic"}) {
      double prev = -1.0;
      bool monotonic = true;
      for (double x = 0.0; x <= 10.0; x += 0.25) {
        const double y = std::string(name) == "sRGB709" ? srgb709_encode(x)
                                                         : filmic_encode(x);
        if (y + 1e-9 < prev) monotonic = false;
        prev = y;
      }
      ok(monotonic, "PC5: scalar display transform is monotonic");
    }
    // AgX is channel-coupled and clamps to the display gamut; beyond white it
    // deliberately rolls highlights off, so only the display range is
    // monotonic. It must still stay inside [0, 1] for over-range input.
    {
      double prev = -1.0;
      bool monotonic = true, bounded = true;
      for (double x = 0.0; x <= 10.0; x += 0.25) {
        const Vec3 v = agx_encode_rgb({x, x, x});
        const double y = 0.2126 * v.x + 0.7152 * v.y + 0.0722 * v.z;
        if (x <= 1.0 && y + 1e-9 < prev) monotonic = false;
        if (v.x < 0.0 || v.x > 1.0 || v.y < 0.0 || v.y > 1.0 ||
            v.z < 0.0 || v.z > 1.0)
          bounded = false;
        prev = y;
      }
      ok(monotonic && bounded, "PC5: AgX is bounded with highlight roll-off");
    }

    const int w = 2, h = 1;
    const std::vector<float> film = {0.18f, 0.18f, 0.18f, 1.0f, 1.0f, 1.0f};
    for (const auto& pair : {std::pair<const char*, double>{"sRGB709", 0.461356},
                             {"Filmic", 0.067110},
                             {"AgX", 0.4592}}) {
      PostSettings p;
      p.display = pair.first;
      std::vector<float> out(film.size());
      apply_post_float(film.data(), w, h, p, out.data());
      ok(near(out[0], pair.second, 0.005),
         "PC5: the post pipeline dispatches the named display");
    }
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

  // 8l — PC8 imager authoring: WhiteBalance auto (grey-world, strength,
  // picker core) and Curve control-point/hue curves. Defaults stay exact
  // identities; malformed point lists and modes fail by name (design/14 §5).
  {
    // Grey-world gains on a constant (0.5, 1, 2) film preserve luma 0.9659.
    const double luma = 0.2126 * 0.5 + 0.7152 * 1.0 + 0.0722 * 2.0;
    std::vector<float> tinted(27);
    for (size_t i = 0; i + 2 < tinted.size(); i += 3) {
      tinted[i] = 0.5f;
      tinted[i + 1] = 1.0f;
      tinted[i + 2] = 2.0f;
    }
    const Vec3 gain = auto_white_balance_gain(tinted.data(), 9, 1.0);
    ok(near(gain.x, luma / 0.5, 1e-9) && near(gain.y, luma / 1.0, 1e-9) &&
           near(gain.z, luma / 2.0, 1e-9),
       "PC8: auto gains map channel means to their luma");
    const Vec3 half = auto_white_balance_gain(tinted.data(), 9, 0.5);
    ok(near(half.x, std::sqrt(luma / 0.5), 1e-9) &&
           near(half.y, std::sqrt(luma), 1e-9) &&
           near(half.z, std::sqrt(luma / 2.0), 1e-9),
       "PC8: auto strength raises the gains toward 1");
    const Vec3 none = auto_white_balance_gain(tinted.data(), 9, 0.0);
    ok(none.x == 1.0 && none.y == 1.0 && none.z == 1.0,
       "PC8: auto strength 0 is the identity gain");
    const std::vector<float> zeros(27, 0.0f);
    const Vec3 zero_gain = auto_white_balance_gain(zeros.data(), 9, 1.0);
    ok(zero_gain.x == 1.0 && zero_gain.y == 1.0 && zero_gain.z == 1.0,
       "PC8: a zero frame has no auto estimate");
    const std::vector<float> grey = constant_image(3, 3, 0.4f);
    const Vec3 grey_gain = auto_white_balance_gain(grey.data(), 9, 1.0);
    ok(grey_gain.x == 1.0 && grey_gain.y == 1.0 && grey_gain.z == 1.0,
       "PC8: a neutral frame is already balanced");

    // Picker core: neighbourhood average, frame-edge clipping, degenerate.
    const int pw = 5, ph = 5;
    std::vector<float> ramp(size_t(pw) * ph * 3);
    for (int y = 0; y < ph; ++y)
      for (int x = 0; x < pw; ++x) {
        const size_t i = (size_t(y) * pw + x) * 3;
        ramp[i] = float(x);
        ramp[i + 1] = float(y);
        ramp[i + 2] = 1.0f;
      }
    const Vec3 picked = pick_white_point(ramp.data(), pw, ph, 2, 2, 1);
    ok(near(picked.x, 2.0, 1e-9) && near(picked.y, 2.0, 1e-9) &&
           near(picked.z, 1.0, 1e-9),
       "PC8: the picker averages its neighbourhood");
    const Vec3 corner = pick_white_point(ramp.data(), pw, ph, 0, 0, 2);
    ok(near(corner.x, 1.0, 1e-9) && near(corner.y, 1.0, 1e-9),
       "PC8: the picker clips to the frame edge");
    const Vec3 outside = pick_white_point(ramp.data(), pw, ph, -10, -10, 1);
    ok(outside.x == 1.0 && outside.y == 1.0 && outside.z == 1.0,
       "PC8: an out-of-frame pick is the identity");
    const Vec3 black_pick = pick_white_point(zeros.data(), 3, 3, 1, 1, 1);
    ok(black_pick.x == 1.0 && black_pick.y == 1.0 && black_pick.z == 1.0,
       "PC8: a black pick is the identity");

    // Manual mode still defaults; auto mode and its strength parse and gate.
    Scene auto_wb;
    auto& aw = auto_wb.add(1, "WhiteBalance", "white");
    aw.channel("mode") = cstr("auto");
    aw.channel("strength") = cflt(0.25);
    reindex(auto_wb);
    PostSettings ap;
    std::string err;
    ok(build_post_settings(auto_wb, &ap, &err) && ap.white_balance &&
           ap.white_balance_mode == "auto" &&
           near(ap.white_balance_strength, 0.25, 1e-12),
       "PC8: auto mode and strength parse");
    Scene bad_mode;
    bad_mode.add(1, "WhiteBalance", "white").channel("mode") = cstr("eyeball");
    reindex(bad_mode);
    PostSettings bd;
    ok(!build_post_settings(bad_mode, &bd, &err), "PC8: an unknown mode fails");
    Scene bad_strength;
    bad_strength.add(1, "WhiteBalance", "white").channel("strength") =
        cflt(1.5);
    reindex(bad_strength);
    ok(!build_post_settings(bad_strength, &bd, &err),
       "PC8: strength above 1 fails");

    const int w = 9, h = 9;
    PostSettings off;
    off.display = "Linear";
    // Auto pixel: the tinted constant neutralises to its own luma.
    PostSettings auto_on = off;
    auto_on.white_balance = true;
    auto_on.white_balance_mode = "auto";
    PostWorkspace ws;
    std::vector<float> neutralized(tinted.size());
    apply_post_float(tinted.data(), 3, 3, auto_on, neutralized.data(), &ws);
    ok(ws.white_balance_status == "auto", "PC8: auto status names the run");
    bool neutral_ok = true;
    for (size_t i = 0; i + 2 < neutralized.size(); i += 3) {
      neutral_ok = neutral_ok && near(neutralized[i], luma, 1e-6) &&
                   near(neutralized[i + 1], luma, 1e-6) &&
                   near(neutralized[i + 2], luma, 1e-6);
    }
    ok(neutral_ok, "PC8: auto maps the film mean to neutral luma");
    // Strength 0 and a zero frame are exact identities with named status.
    PostSettings auto_off = auto_on;
    auto_off.white_balance_strength = 0.0;
    std::vector<float> plain_tinted(tinted.size());
    PostSettings plain_settings = off;
    plain_settings.display = "Linear";
    apply_post_float(tinted.data(), 3, 3, plain_settings,
                     plain_tinted.data());
    std::vector<float> unchanged(tinted.size());
    apply_post_float(tinted.data(), 3, 3, auto_off, unchanged.data(), &ws);
    ok(unchanged == plain_tinted && ws.white_balance_status ==
                                        "identity (strength 0)",
       "PC8: auto strength 0 is bit-identical and named");
    std::vector<float> zero_out(zeros.size());
    apply_post_float(zeros.data(), 3, 3, auto_on, zero_out.data(), &ws);
    ok(zero_out == zeros &&
           ws.white_balance_status == "identity (neutral or zero frame)",
       "PC8: auto on a zero frame is a named identity");

    // Point-list parsing: valid, empty, malformed, non-monotonic, cap.
    std::vector<CurvePoint> pts;
    ok(parse_curve_points("", &pts, &err) && pts.empty(),
       "PC8: an empty point list parses empty");
    ok(parse_curve_points("0,0 0.5,0.8 1,1", &pts, &err) && pts.size() == 3 &&
           near(pts[1].x, 0.5, 1e-12) && near(pts[1].y, 0.8, 1e-12),
       "PC8: point pairs parse");
    ok(!parse_curve_points("0,0 0.5", &pts, &err),
       "PC8: a token without a comma fails");
    ok(!parse_curve_points("0,0 0,1", &pts, &err),
       "PC8: non-increasing x fails");
    ok(!parse_curve_points("a,b", &pts, &err), "PC8: non-numeric points fail");
    std::string many;
    for (int i = 0; i <= kCurveMaxPoints; ++i) {
      many += std::to_string(i) + "," + std::to_string(i) + " ";
    }
    ok(!parse_curve_points(many, &pts, &err), "PC8: the point cap fails");

    // Evaluation: identity when empty, linear between, flat past the ends.
    const std::vector<CurvePoint> ramp_pts{{0.0, 0.0}, {1.0, 2.0}};
    pts.clear();
    ok(near(eval_curve_points(pts, 0.3), 0.3, 1e-12),
       "PC8: an empty curve is the identity");
    ok(near(eval_curve_points(ramp_pts, 0.5), 1.0, 1e-12),
       "PC8: the curve interpolates linearly");
    ok(near(eval_curve_points(ramp_pts, 2.0), 2.0, 1e-12) &&
           near(eval_curve_points(ramp_pts, -1.0), 0.0, 1e-12),
       "PC8: the curve is flat past its ends");
    const std::vector<CurvePoint> offset_pts{{0.5, 2.0}, {1.0, 3.0}};
    ok(near(eval_curve_points(offset_pts, 0.0), 2.0, 1e-12),
       "PC8: the left end holds its y value");

    // Hue rotation: primaries cycle, achromatic and HDR scale are preserved.
    const Vec3 red{1.0, 0.0, 0.0};
    const Vec3 green = hue_shift_rgb(red, 120.0);
    ok(near(green.x, 0.0, 1e-9) && near(green.y, 1.0, 1e-9) &&
           near(green.z, 0.0, 1e-9),
       "PC8: +120 degrees sends red to green");
    const Vec3 blue = hue_shift_rgb(red, -120.0);
    ok(near(blue.x, 0.0, 1e-9) && near(blue.y, 0.0, 1e-9) &&
           near(blue.z, 1.0, 1e-9),
       "PC8: -120 degrees sends red to blue");
    const Vec3 grey_px = hue_shift_rgb({0.5, 0.5, 0.5}, 120.0);
    ok(grey_px.x == 0.5 && grey_px.y == 0.5 && grey_px.z == 0.5,
       "PC8: achromatic pixels do not shift");
    const Vec3 hdr = hue_shift_rgb({2.0, 0.0, 0.0}, 120.0);
    ok(near(hdr.x, 0.0, 1e-9) && near(hdr.y, 2.0, 1e-9),
       "PC8: hue shifts preserve HDR scale");
    const Vec3 mixed{0.8, 0.2, 0.1};
    const Vec3 round_trip = hue_shift_rgb(hue_shift_rgb(mixed, 90.0), -90.0);
    ok(near(round_trip.x, mixed.x, 1e-6) && near(round_trip.y, mixed.y, 1e-6) &&
           near(round_trip.z, mixed.z, 1e-6),
       "PC8: hue shifts round-trip");
    ok(hue_shift_rgb(red, 0.0).x == 1.0, "PC8: a zero hue shift is exact");

    // Curve settings: point channels parse; ranges and syntax gate by name.
    Scene curve_scene;
    auto& cv = curve_scene.add(1, "Curve", "curve");
    cv.channel("points") = cstr("0,0 1,2");
    cv.channel("redPoints") = cstr("0,0 1,3");
    cv.channel("huePoints") = cstr("0,120 360,120");
    reindex(curve_scene);
    PostSettings cp;
    ok(build_post_settings(curve_scene, &cp, &err) && cp.curve &&
           cp.curve_points.size() == 2 &&
           near(cp.curve_points[1].y, 2.0, 1e-12) &&
           cp.curve_red.size() == 2 && near(cp.curve_red[1].y, 3.0, 1e-12) &&
           cp.curve_hue.size() == 2 && near(cp.curve_hue[0].y, 120.0, 1e-12),
       "PC8: control-point channels parse");
    Scene curve_defaults;
    curve_defaults.add(1, "Curve", "curve");
    reindex(curve_defaults);
    PostSettings cd;
    ok(build_post_settings(curve_defaults, &cd, &err) && cd.curve_points.empty() &&
           cd.curve_red.empty() && cd.curve_green.empty() &&
           cd.curve_blue.empty() && cd.curve_hue.empty(),
       "PC8: point lists default to empty");
    const auto bad_curve = [&err](const char* channel, const char* value) {
      Scene bad;
      bad.add(1, "Curve", "curve").channel(channel) = cstr(value);
      reindex(bad);
      PostSettings out;
      return !build_post_settings(bad, &out, &err);
    };
    ok(bad_curve("huePoints", "400,10"), "PC8: hue x above 360 fails");
    ok(bad_curve("huePoints", "0,999"), "PC8: hue shift above 360 fails");
    ok(bad_curve("points", "0,-1"), "PC8: a negative master y fails");
    ok(bad_curve("points", "0,0 0,1"), "PC8: non-monotonic build points fail");

    // Pixels: master curve, per-channel curve, hue curve, and defaults.
    const std::vector<float> flat = constant_image(w, h, 0.5f);
    std::vector<float> plain(flat.size());
    apply_post_float(flat.data(), w, h, off, plain.data());
    PostSettings default_curve = off;
    default_curve.curve = true;
    std::vector<float> same(flat.size());
    apply_post_float(flat.data(), w, h, default_curve, same.data());
    ok(same == plain, "PC8: curve defaults are bit-identical");

    PostSettings master = off;
    master.curve = true;
    master.curve_points = ramp_pts;
    std::vector<float> mastered(flat.size());
    apply_post_float(flat.data(), w, h, master, mastered.data());
    ok(near(mastered[0], 1.0, 1e-6) && near(mastered[1], 1.0, 1e-6),
       "PC8: the master curve maps 0.5 to 1.0");

    PostSettings per_channel = off;
    per_channel.curve = true;
    per_channel.curve_red = ramp_pts;
    std::vector<float> tinted_out(tinted.size());
    apply_post_float(tinted.data(), 3, 3, per_channel, tinted_out.data());
    ok(near(tinted_out[0], 1.0, 1e-6) && near(tinted_out[1], 1.0, 1e-6) &&
           near(tinted_out[2], 2.0, 1e-6),
       "PC8: a red curve leaves green and blue alone");

    PostSettings hue_on = off;
    hue_on.curve = true;
    hue_on.curve_hue = {{0.0, 120.0}, {360.0, 120.0}};
    const std::vector<float> red_img = constant_image(3, 3, 0.0f);
    std::vector<float> red_copy = red_img;
    for (size_t i = 0; i + 2 < red_copy.size(); i += 3) red_copy[i] = 1.0f;
    std::vector<float> greened(red_copy.size());
    apply_post_float(red_copy.data(), 3, 3, hue_on, greened.data());
    ok(near(greened[0], 0.0, 1e-6) && near(greened[1], 1.0, 1e-6) &&
           near(greened[2], 0.0, 1e-6),
       "PC8: the hue curve rotates red to green");
    PostSettings hue_identity = off;
    hue_identity.curve = true;
    hue_identity.curve_hue = {{0.0, 0.0}, {360.0, 0.0}};
    std::vector<float> unshifted(red_copy.size());
    apply_post_float(red_copy.data(), 3, 3, hue_identity, unshifted.data());
    ok(unshifted == red_copy, "PC8: a zero hue curve is bit-identical");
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

  // 8k — PC4 depth-aware fog: parse gates, the depth-0 background rule,
  // density/start monotonicity, the linear in-scatter blend, and the named
  // identity when no depth plane is supplied.
  {
    Scene s;
    auto& f = s.add(1, "Fog", "fog");
    f.channel("color") = cvec3(1.0, 0.0, 0.0);
    f.channel("density") = cflt(0.2);
    f.channel("start") = cflt(0.5);
    reindex(s);
    PostSettings p;
    std::string err;
    ok(build_post_settings(s, &p, &err), "PC4: fog settings build");
    ok(p.fog && near(p.fog_color.x, 1.0, 1e-12) &&
           near(p.fog_color.y, 0.0, 1e-12) &&
           near(p.fog_density, 0.2, 1e-12) && near(p.fog_start, 0.5, 1e-12),
       "PC4: fog color/density/start parse");
    ok(post_requires_depth(p), "PC4: a non-zero density requires depth");

    Scene defaults;
    defaults.add(1, "Fog", "fog");
    reindex(defaults);
    PostSettings d;
    ok(build_post_settings(defaults, &d, &err) && d.fog &&
           d.fog_density == 0.0 && d.fog_start == 0.0 &&
           d.fog_height == 0.0 && d.fog_height_falloff == 0.0,
       "PC4: fog defaults to the identity");
    ok(!post_requires_depth(d), "PC4: density 0 does not require depth");
    ok(!post_requires_position(d),
       "PC7: height falloff is off by default");

    Scene height_scene;
    auto& hf = height_scene.add(1, "Fog", "fog");
    hf.channel("density") = cflt(0.1);
    hf.channel("height") = cflt(2.5);
    hf.channel("heightFalloff") = cflt(3.0);
    reindex(height_scene);
    PostSettings hp;
    ok(build_post_settings(height_scene, &hp, &err) &&
           near(hp.fog_height, 2.5, 1e-12) &&
           near(hp.fog_height_falloff, 3.0, 1e-12),
       "PC7: fog height/heightFalloff parse");
    ok(post_requires_position(hp),
       "PC7: a positive height falloff requires the position guide");

    Scene dup;
    dup.add(1, "Fog", "a");
    dup.add(2, "Fog", "b");
    reindex(dup);
    ok(!build_post_settings(dup, &d, &err), "PC4: duplicate Fog fails");
    Scene bad_density;
    bad_density.add(1, "Fog", "fog").channel("density") = cflt(-1.0);
    reindex(bad_density);
    ok(!build_post_settings(bad_density, &d, &err),
       "PC4: negative density fails");
    Scene bad_start;
    bad_start.add(1, "Fog", "fog").channel("start") = cflt(-1.0);
    reindex(bad_start);
    ok(!build_post_settings(bad_start, &d, &err), "PC4: negative start fails");
    Scene bad_color;
    bad_color.add(1, "Fog", "fog").channel("color") = cvec3(-0.1, 1.0, 1.0);
    reindex(bad_color);
    ok(!build_post_settings(bad_color, &d, &err),
       "PC4: negative fog color fails");
    Scene bad_height_falloff;
    bad_height_falloff.add(1, "Fog", "fog").channel("heightFalloff") =
        cflt(-1.0);
    reindex(bad_height_falloff);
    ok(!build_post_settings(bad_height_falloff, &d, &err),
       "PC7: negative heightFalloff fails");
    Scene bad_height;
    bad_height.add(1, "Fog", "fog").channel("height") = cflt(2.0e6);
    reindex(bad_height);
    ok(!build_post_settings(bad_height, &d, &err),
       "PC7: height outside the accepted range fails");

    const int w = 3, h = 1;
    std::vector<float> film(9, 0.25f);
    PostSettings fog;
    fog.display = "Linear";
    fog.fog = true;
    fog.fog_color = Vec3{1.0, 0.0, 0.0};
    fog.fog_density = 0.2;
    std::vector<float> depth = {0.0f, 2.0f, 5.0f};
    AtrousGuides guides;
    guides.depth = depth.data();
    guides.width = w;
    guides.height = h;
    PostWorkspace ws;
    std::vector<float> out(film.size());
    apply_post_float(film.data(), w, h, fog, &guides, out.data(), &ws);
    const double t2 = std::exp(-0.2 * 2.0);
    const double t5 = std::exp(-0.2 * 5.0);
    ok(out[0] == 0.25f, "PC4: depth 0 stays unfogged");
    ok(near(out[3], 0.25 * t2 + 1.0 * (1.0 - t2), 1e-6),
       "PC4: the fogged pixel blends toward the in-scatter color");
    ok(near(out[6], 0.25 * t5 + 1.0 * (1.0 - t5), 1e-6),
       "PC4: farther depth has lower transmittance");
    ok(out[6] > out[3],
       "PC4: the fog load grows with distance");
    ok(ws.fog_status == "depth", "PC4: the status names the depth path");

    PostSettings zero = fog;
    zero.fog_density = 0.0;
    std::vector<float> ident(film.size());
    apply_post_float(film.data(), w, h, zero, &guides, ident.data());
    ok(ident == film, "PC4: density 0 is bit-identical");

    PostSettings gated = fog;
    gated.fog_start = 10.0;
    std::vector<float> gated_out(film.size());
    apply_post_float(film.data(), w, h, gated, &guides, gated_out.data());
    ok(gated_out == film, "PC4: start beyond the depth is the identity");

    PostWorkspace plain_ws;
    std::vector<float> no_guides(film.size());
    apply_post_float(film.data(), w, h, fog, no_guides.data(), &plain_ws);
    ok(no_guides == film, "PC4: a missing depth plane is the identity");
    ok(plain_ws.fog_status.find("depth guide unavailable") != std::string::npos,
       "PC4: a missing depth plane is named in the status");

    AtrousGuides mismatched;
    mismatched.depth = depth.data();
    mismatched.width = w + 1;
    mismatched.height = h;
    PostWorkspace mismatch_ws;
    std::vector<float> mismatch(film.size());
    apply_post_float(film.data(), w, h, fog, &mismatched, mismatch.data(),
                     &mismatch_ws);
    ok(mismatch == film && mismatch_ws.fog_status.find("unavailable") !=
                               std::string::npos,
       "PC4: a mismatched guide stays identity and names it");

    // PC7 height falloff: same depth, higher hit height -> less fog. The
    // position plane supplies world Y; a missing plane stays a named identity.
    PostSettings hfog = fog;
    hfog.fog_height = 0.0;
    hfog.fog_height_falloff = 5.0;
    std::vector<float> hdepth = {2.0f, 2.0f, 5.0f};
    std::vector<float> hposition = {0.0f, 0.0f, 0.0f,    // base height
                                    0.0f, 10.0f, 0.0f,  // high hit
                                    0.0f, 0.0f, 0.0f};
    AtrousGuides height_guides;
    height_guides.depth = hdepth.data();
    height_guides.position = hposition.data();
    height_guides.width = w;
    height_guides.height = h;
    PostWorkspace height_ws;
    std::vector<float> height_out(film.size());
    apply_post_float(film.data(), w, h, hfog, &height_guides, height_out.data(),
                     &height_ws);
    ok(near(height_out[0], 1.0 - 0.75 * std::exp(-0.2 * 2.0), 1e-6),
       "PC7: the base height matches the distance fog");
    ok(height_ws.fog_status == "depth+height",
       "PC7: the status names the height path");

    // The same depth at base height vs 10 world units up: the higher pixel is
    // closer to the unfogged film (0.25) than the base pixel.
    ok(height_out[3] < height_out[0],
       "PC7: a higher hit transmits more light at equal depth");

    PostSettings no_height = hfog;
    no_height.fog_height_falloff = 0.0;
    PostWorkspace no_height_ws;
    std::vector<float> no_height_out(film.size());
    apply_post_float(film.data(), w, h, no_height, &guides, no_height_out.data(),
                     &no_height_ws);
    ok(no_height_out == out,
       "PC7: heightFalloff 0 is the exact PC4 identity");

    AtrousGuides missing_position;
    missing_position.depth = hdepth.data();
    missing_position.width = w;
    missing_position.height = h;
    PostWorkspace missing_position_ws;
    std::vector<float> missing_position_out(film.size());
    apply_post_float(film.data(), w, h, hfog, &missing_position,
                     missing_position_out.data(), &missing_position_ws);
    ok(missing_position_out == film,
       "PC7: a missing position plane is the identity");
    ok(missing_position_ws.fog_status.find("position guide unavailable") !=
           std::string::npos,
       "PC7: a missing position plane is named in the status");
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

  // 10b — PFX-3 provisional Warp RGB: helper contract, item parse gates,
  // identity at off / amount 0 / all weights 0, single-channel separation,
  // rotation, smoothing, wrap edges, determinism and workspace reuse.
  {
    // Helpers: wrap parsing and coordinate mapping.
    WarpWrap wrap = WarpWrap::Clamp;
    ok(parse_warp_wrap("clamp", &wrap) && wrap == WarpWrap::Clamp,
       "PFX-3: clamp wrap parses");
    ok(parse_warp_wrap("REPEAT", &wrap) && wrap == WarpWrap::Repeat,
       "PFX-3: repeat wrap parses case-insensitively");
    ok(parse_warp_wrap("Reflect", &wrap) && wrap == WarpWrap::Reflect,
       "PFX-3: reflect wrap parses");
    ok(!parse_warp_wrap("mirror", &wrap), "PFX-3: unknown wrap is rejected");
    ok(!parse_warp_wrap("clamp", nullptr), "PFX-3: null wrap out is safe");

    ok(warp_wrap_coordinate(-2.0, 5, WarpWrap::Clamp) == 0.0,
       "PFX-3: clamp maps below-range to 0");
    ok(warp_wrap_coordinate(10.0, 5, WarpWrap::Clamp) == 4.0,
       "PFX-3: clamp maps above-range to span");
    ok(near(warp_wrap_coordinate(5.0, 5, WarpWrap::Repeat), 0.0, 1e-12),
       "PFX-3: repeat wraps past the last pixel centre into the next tile");
    ok(near(warp_wrap_coordinate(-1.0, 5, WarpWrap::Repeat), 4.0, 1e-12),
       "PFX-3: repeat wraps negative coordinates to the last pixel centre");
    ok(near(warp_wrap_coordinate(4.0, 5, WarpWrap::Repeat), 4.0, 1e-12),
       "PFX-3: repeat leaves the last pixel centre in place");
    ok(near(warp_wrap_coordinate(2.0, 5, WarpWrap::Repeat), 2.0, 1e-12),
       "PFX-3: repeat leaves an interior pixel centre in place");
    ok(near(warp_wrap_coordinate(5.0, 5, WarpWrap::Reflect), 3.0, 1e-12),
       "PFX-3: reflect mirrors past the span");
    ok(near(warp_wrap_coordinate(-1.0, 5, WarpWrap::Reflect), 1.0, 1e-12),
       "PFX-3: reflect mirrors negative coordinates");
    ok(warp_wrap_coordinate(1.5, 1, WarpWrap::Repeat) == 0.0,
       "PFX-3: a one-pixel span has no wrap");
    ok(warp_wrap_coordinate(std::nan(""), 5, WarpWrap::Repeat) == 0.0,
       "PFX-3: non-finite coordinates land at 0");

    // Offsets: direction rotates the gradient push, weights scale it, caps
    // hold, and the displacement is film-relative (extent = the film's long
    // side): a soft gradient whose per-pixel slope is tiny still moves
    // channels by a visible share of the frame, the same share at any film
    // size. The per-pixel form this replaced moved ~0.05 px on a smooth
    // Preview gradient at 100% amount, so Warp RGB did nothing there.
    double dx = -1.0, dy = -1.0;
    warp_rgb_offset(1.0, 0.0, 1.0, 1.0, 0.0, 100.0, &dx, &dy);
    ok(near(dx, 100.0 * kWarpMaxDisplacementFrac, 1e-12) && near(dy, 0.0, 1e-12),
       "PFX-3: a +x gradient pushes toward +x");
    warp_rgb_offset(1.0, 0.0, 1.0, 0.5, 0.0, 100.0, &dx, &dy);
    ok(near(dx, 50.0 * kWarpMaxDisplacementFrac, 1e-12) && near(dy, 0.0, 1e-12),
       "PFX-3: channel weight scales displacement");
    warp_rgb_offset(1.0, 0.0, 1.0, 1.0, 90.0, 100.0, &dx, &dy);
    ok(near(dx, 0.0, 1e-9) && near(dy, 100.0 * kWarpMaxDisplacementFrac, 1e-9),
       "PFX-3: a 90 degree direction turns the push toward +y");
    warp_rgb_offset(1.0, 0.0, 1.0, 1.0, -90.0, 100.0, &dx, &dy);
    ok(near(dx, 0.0, 1e-9) && near(dy, -100.0 * kWarpMaxDisplacementFrac, 1e-9),
       "PFX-3: a -90 degree direction turns the push toward -y");
    warp_rgb_offset(1.0, 0.0, 1.0, 1.0, 180.0, 100.0, &dx, &dy);
    ok(near(dx, -100.0 * kWarpMaxDisplacementFrac, 1e-9) && near(dy, 0.0, 1e-9),
       "PFX-3: a 180 degree direction reverses the push");
    warp_rgb_offset(1.0, 0.0, 1.0, 1.0, 360.0, 100.0, &dx, &dy);
    ok(near(dx, 100.0 * kWarpMaxDisplacementFrac, 1e-9) && near(dy, 0.0, 1e-9),
       "PFX-3: a 360 degree direction matches 0 degrees");
    warp_rgb_offset(1.0, 0.0, 1.0, 1.0, -360.0, 100.0, &dx, &dy);
    ok(near(dx, 100.0 * kWarpMaxDisplacementFrac, 1e-9) && near(dy, 0.0, 1e-9),
       "PFX-3: a -360 degree direction matches 0 degrees");
    warp_rgb_offset(100.0, 0.0, 1.0, 1.0, 0.0, 1000.0, &dx, &dy);
    ok(near(dx, 1000.0 * kWarpMaxDisplacementFrac, 1e-12) && near(dy, 0.0, 1e-12),
       "PFX-3: gradient displacement caps at kWarpMaxDisplacementFrac of the film");
    // Soft-gradient regression: grad 1e-4/px over a 1000 px film is a 0.1
    // luminance change across the frame; 0.08 * 0.1 of the extent is 8 px.
    warp_rgb_offset(0.0001, 0.0, 1.0, 1.0, 0.0, 1000.0, &dx, &dy);
    ok(near(dx, 8.0, 1e-9) && near(dy, 0.0, 1e-12),
       "PFX-3: a soft full-frame gradient still displaces visibly");
    // The same picture at a tenth the film size (10x the per-pixel slope)
    // displaces the same share of the frame.
    warp_rgb_offset(0.001, 0.0, 1.0, 1.0, 0.0, 100.0, &dx, &dy);
    ok(near(dx, 0.8, 1e-9),
       "PFX-3: displacement share is resolution-independent");
    warp_rgb_offset(1.0, 0.0, 5.0, 1.0, 0.0, 100.0, &dx, &dy);
    ok(near(dx, 100.0 * kWarpMaxDisplacementFrac, 1e-12),
       "PFX-3: amount caps at kWarpMaxAmount");
    warp_rgb_offset(0.0001, 0.0, 1.0, 9.0, 0.0, 1000.0, &dx, &dy);
    ok(near(dx, 8.0 * kWarpMaxChannelWeight, 1e-9),
       "PFX-3: channel weight caps at kWarpMaxChannelWeight");
    warp_rgb_offset(0.0, 0.0, 1.0, 1.0, 0.0, 100.0, &dx, &dy);
    ok(dx == 0.0 && dy == 0.0, "PFX-3: zero gradient gives zero offset");
    warp_rgb_offset(1.0, 0.0, 1.0, 0.0, 0.0, 100.0, &dx, &dy);
    ok(dx == 0.0 && dy == 0.0, "PFX-3: zero weight gives zero offset");
    warp_rgb_offset(std::nan(""), 0.0, 1.0, 1.0, 0.0, 100.0, &dx, &dy);
    ok(dx == 0.0 && dy == 0.0, "PFX-3: malformed gradient gives zero offset");
    warp_rgb_offset(1.0, 0.0, 1.0, 1.0, 0.0, 0.0, &dx, &dy);
    ok(dx == 0.0 && dy == 0.0, "PFX-3: a zero extent gives zero offset");
    warp_rgb_offset(1.0, 0.0, 1.0, 1.0, 0.0, std::nan(""), &dx, &dy);
    ok(dx == 0.0 && dy == 0.0, "PFX-3: a malformed extent gives zero offset");

    // Extra displacement modifiers: channel spread/phase fixed mapping and
    // the radial ripple factor (bounded [0, 1], film-relative period,
    // exponential falloff, malformed inputs identity).
    ok(near(warp_rgb_channel_spread_deg(0, 120.0), -120.0, 1e-12) &&
           warp_rgb_channel_spread_deg(1, 120.0) == 0.0 &&
           near(warp_rgb_channel_spread_deg(2, 120.0), 120.0, 1e-12),
       "PFX-3: channel spread rotates red -s, green 0, blue +s");
    ok(near(warp_rgb_channel_spread_deg(0, -30.0), 30.0, 1e-12) &&
           near(warp_rgb_channel_spread_deg(2, 999.0), 180.0, 1e-12) &&
           near(warp_rgb_channel_spread_deg(0, std::nan("")), 0.0, 1e-12) &&
           warp_rgb_channel_spread_deg(3, 90.0) == 0.0,
       "PFX-3: channel spread clamps and malformed input is neutral");
    ok(near(warp_rgb_channel_phase_deg(0, 0.25), -90.0, 1e-12) &&
           warp_rgb_channel_phase_deg(1, 0.25) == 0.0 &&
           near(warp_rgb_channel_phase_deg(2, 0.25), 90.0, 1e-12),
       "PFX-3: channel phase offsets red -p, green 0, blue +p turns");
    ok(near(warp_rgb_channel_phase_deg(2, 9.0), 360.0, 1e-12) &&
           warp_rgb_channel_phase_deg(0, std::nan("")) == 0.0,
       "PFX-3: channel phase clamps and malformed input is neutral");
    ok(warp_rgb_ripple_factor(0.0, 0.0, 0.08, 0.0, 0.0) == 1.0,
       "PFX-3: ripple 0 is the exact identity factor");
    ok(near(warp_rgb_ripple_factor(0.0, 1.0, 0.08, 0.0, 0.0), 0.5, 1e-12) &&
           near(warp_rgb_ripple_factor(0.0, 1.0, 0.08, 90.0, 0.0), 0.0,
                1e-12) &&
           near(warp_rgb_ripple_factor(0.0, 1.0, 0.08, 270.0, 0.0), 1.0,
                1e-12),
       "PFX-3: ripple factor follows the periodic wave");
    ok(near(warp_rgb_ripple_factor(0.5, 1.0, 0.5, 0.0, 1.0),
            1.0 - 0.5 * std::exp(-0.5), 1e-12),
       "PFX-3: ripple falloff decays radially");
    ok(near(warp_rgb_ripple_factor(0.25, 1.0, 0.08, 0.0, 0.0),
            warp_rgb_ripple_factor(0.25, 1.0, 0.08, 360.0, 0.0), 1e-12) &&
           near(warp_rgb_ripple_factor(0.25, 1.0, 0.08, 0.0, 0.0),
                warp_rgb_ripple_factor(0.33, 1.0, 0.08, 0.0, 0.0), 1e-12) &&
           near(warp_rgb_ripple_factor(0.25, 1.0, 0.08, 0.0, 0.0),
                warp_rgb_ripple_factor(0.5, 1.0, 0.16, 0.0, 0.0), 1e-12),
       "PFX-3: ripple phase is periodic over a turn and period is film-relative");
    double min_factor = 1.0, max_factor = 0.0;
    for (double r = 0.0; r <= 1.2; r += 0.03) {
      for (double p = 0.0; p <= 360.0; p += 30.0) {
        const double f = warp_rgb_ripple_factor(r, 0.75, 0.08, p, 0.5);
        min_factor = std::min(min_factor, f);
        max_factor = std::max(max_factor, f);
      }
    }
    ok(min_factor >= 0.0 && max_factor <= 1.0,
       "PFX-3: ripple factor stays in [0, 1] and never flips direction");
    ok(warp_rgb_ripple_factor(std::nan(""), 1.0, 0.08, 0.0, 0.0) == 1.0 &&
           warp_rgb_ripple_factor(0.2, 1.0, 0.0, 0.0, 0.0) == 1.0 &&
           warp_rgb_ripple_factor(0.2, 1.0, 0.08, 0.0, std::nan("")) == 1.0,
       "PFX-3: malformed ripple inputs return the identity factor");

    // Sampling: bilinear interpolation, channel separation and wrap choices.
    const float strip[9] = {1.0f, 2.0f, 3.0f, 3.0f, 4.0f, 5.0f,
                            5.0f, 6.0f, 7.0f};
    ok(near(warp_sample_channel(strip, 3, 1, 0.5, 0.0, 0, WarpWrap::Clamp),
            2.0, 1e-12),
       "PFX-3: bilinear sampling interpolates between pixels");
    ok(near(warp_sample_channel(strip, 3, 1, 0.5, 0.0, 2, WarpWrap::Clamp),
            4.0, 1e-12),
       "PFX-3: bilinear sampling reads the requested channel");
    ok(near(warp_sample_channel(strip, 3, 1, 3.0, 0.0, 0, WarpWrap::Clamp),
            5.0, 1e-12),
       "PFX-3: clamp sampling stops at the last pixel");
    ok(near(warp_sample_channel(strip, 3, 1, 3.0, 0.0, 0, WarpWrap::Repeat),
            1.0, 1e-12),
       "PFX-3: repeat sampling wraps a right overshoot to the first pixel");
    ok(near(warp_sample_channel(strip, 3, 1, -1.0, 0.0, 0, WarpWrap::Repeat),
            5.0, 1e-12),
       "PFX-3: repeat sampling wraps a left undershoot to the last pixel");
    ok(near(warp_sample_channel(strip, 3, 1, 2.0, 0.0, 0, WarpWrap::Repeat),
            5.0, 1e-12),
       "PFX-3: repeat sampling at the last pixel centre returns that pixel");
    ok(near(warp_sample_channel(strip, 3, 1, 2.5, 0.0, 0, WarpWrap::Repeat),
            3.0, 1e-12),
       "PFX-3: repeat sampling blends the last pixel with the first at the seam");
    ok(near(warp_sample_channel(strip, 3, 1, 2.0, 0.0, 0, WarpWrap::Reflect),
            5.0, 1e-12),
       "PFX-3: reflect sampling at the last pixel centre returns that pixel");
    ok(near(warp_sample_channel(strip, 3, 1, 3.0, 0.0, 0, WarpWrap::Reflect),
            3.0, 1e-12),
       "PFX-3: reflect sampling mirrors a right overshoot");
    ok(near(warp_sample_channel(strip, 3, 1, -1.0, 0.0, 0, WarpWrap::Reflect),
            3.0, 1e-12),
       "PFX-3: reflect sampling mirrors a left undershoot");
    const float quad[12] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                            2.0f, 0.0f, 0.0f, 3.0f, 0.0f, 0.0f};
    ok(near(warp_sample_channel(quad, 2, 2, 0.5, 0.5, 0, WarpWrap::Clamp),
            1.5, 1e-12),
       "PFX-3: bilinear sampling interpolates in both axes");

    // Item parse: every channel, defaults, disabled skip and honesty gates.
    Scene s;
    auto& wr = s.add(1, "WarpRgb", "warp");
    wr.channel("amount") = cflt(0.4);
    wr.channel("warpRed") = cflt(0.5);
    wr.channel("warpGreen") = cflt(1.5);
    wr.channel("warpBlue") = cflt(2.0);
    wr.channel("direction") = cflt(-45.0);
    wr.channel("smoothing") = cflt(3.0);
    wr.channel("wrap") = cstr("reflect");
    wr.channel("channelSpread") = cflt(120.0);
    wr.channel("channelPhase") = cflt(0.25);
    wr.channel("ripple") = cflt(0.8);
    wr.channel("ripplePeriod") = cflt(0.12);
    wr.channel("ripplePhase") = cflt(45.0);
    wr.channel("rippleFalloff") = cflt(1.5);
    reindex(s);
    PostSettings wp;
    std::string err;
    ok(build_post_settings(s, &wp, &err), "PFX-3: warp settings build");
    ok(wp.warp_rgb && near(wp.warp_amount, 0.4, 1e-12) &&
           near(wp.warp_red, 0.5, 1e-12) &&
           near(wp.warp_green, 1.5, 1e-12) &&
           near(wp.warp_blue, 2.0, 1e-12) &&
           near(wp.warp_direction, -45.0, 1e-12) &&
           near(wp.warp_smoothing, 3.0, 1e-12) &&
           wp.warp_wrap == WarpWrap::Reflect &&
           near(wp.warp_channel_spread, 120.0, 1e-12) &&
           near(wp.warp_channel_phase, 0.25, 1e-12) &&
           near(wp.warp_ripple, 0.8, 1e-12) &&
           near(wp.warp_ripple_period, 0.12, 1e-12) &&
           near(wp.warp_ripple_phase, 45.0, 1e-12) &&
           near(wp.warp_ripple_falloff, 1.5, 1e-12),
       "PFX-3: all warp channels parse");

    Scene defaults;
    defaults.add(1, "WarpRgb", "warp");
    reindex(defaults);
    PostSettings dp;
    ok(build_post_settings(defaults, &dp, &err) && dp.warp_rgb &&
           near(dp.warp_amount, kWarpDefaultAmount, 1e-12) &&
           near(dp.warp_red, kWarpDefaultRed, 1e-12) &&
           near(dp.warp_green, kWarpDefaultGreen, 1e-12) &&
           near(dp.warp_blue, kWarpDefaultBlue, 1e-12) &&
           dp.warp_direction == 0.0 && near(dp.warp_smoothing, 1.0, 1e-12) &&
           dp.warp_wrap == WarpWrap::Clamp &&
           dp.warp_channel_spread == 0.0 && dp.warp_channel_phase == 0.0 &&
           dp.warp_ripple == 0.0 &&
           near(dp.warp_ripple_period, kWarpDefaultRipplePeriod, 1e-12) &&
           dp.warp_ripple_phase == 0.0 && dp.warp_ripple_falloff == 0.0,
       "PFX-3: warp defaults match the contract");

    for (double boundary : {360.0, -360.0}) {
      Scene edge_dir = s;
      reindex(edge_dir);
      edge_dir.get(1)->channel("direction") = cflt(boundary);
      PostSettings at_edge;
      ok(build_post_settings(edge_dir, &at_edge, &err) &&
             near(at_edge.warp_direction, boundary, 1e-12),
         "PFX-3: a +/-360 degree direction parses at the boundary");
    }

    Scene disabled = s;
    reindex(disabled);
    disabled.get(1)->channel("enabled") = cbool(false);
    PostSettings skip;
    ok(build_post_settings(disabled, &skip, &err) && !skip.warp_rgb,
       "PFX-3: a disabled warp layer is skipped");

    const char* bad_keys[] = {"amount", "warpRed", "direction", "smoothing",
                              "wrap", "channelSpread", "channelPhase",
                              "ripple", "ripplePeriod", "ripplePhase",
                              "rippleFalloff"};
    for (const char* key : bad_keys) {
      Scene bad = s;
      reindex(bad);
      if (std::strcmp(key, "wrap") == 0)
        bad.get(1)->channel(key) = cstr("mirror");
      else if (std::strcmp(key, "amount") == 0)
        bad.get(1)->channel(key) = cflt(1.5);
      else if (std::strcmp(key, "warpRed") == 0)
        bad.get(1)->channel(key) = cflt(5.0);
      else if (std::strcmp(key, "direction") == 0)
        bad.get(1)->channel(key) = cflt(400.0);
      else if (std::strcmp(key, "channelSpread") == 0)
        bad.get(1)->channel(key) = cflt(181.0);
      else if (std::strcmp(key, "channelPhase") == 0)
        bad.get(1)->channel(key) = cflt(1.1);
      else if (std::strcmp(key, "ripple") == 0)
        bad.get(1)->channel(key) = cflt(1.1);
      else if (std::strcmp(key, "ripplePeriod") == 0)
        bad.get(1)->channel(key) = cflt(0.6);
      else if (std::strcmp(key, "ripplePhase") == 0)
        bad.get(1)->channel(key) = cflt(361.0);
      else if (std::strcmp(key, "rippleFalloff") == 0)
        bad.get(1)->channel(key) = cflt(-0.1);
      else
        bad.get(1)->channel(key) = cflt(-1.0);
      PostSettings ignored;
      ok(!build_post_settings(bad, &ignored, &err),
         "PFX-3: out-of-contract warp channels fail");
    }
    Scene dup = s;
    reindex(dup);
    dup.add(2, "WarpRgb", "warp2");
    PostSettings ignored;
    ok(!build_post_settings(dup, &ignored, &err),
       "PFX-3: duplicate WarpRgb fails");

    // Pixels: identity, channel separation, rotation, smoothing, wrap.
    const int w = 12, h = 10;
    std::vector<float> linear(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        const double base = 0.15 + 0.06 * x + 0.03 * y;
        linear[i] = float(base);
        linear[i + 1] = float(base * 0.8 + 0.05);
        linear[i + 2] = float(base * 0.6 + 0.1);
      }
    }
    PostSettings off;
    off.display = "Linear";
    std::vector<float> plain(linear.size());
    apply_post_float(linear.data(), w, h, off, plain.data());

    // The preset a scene starts with when Warp RGB is switched on: a
    // nonzero amount and distinct channel weights, so enabling it is
    // visible and gives the channels different displacements.
    PostSettings preset = off;
    preset.warp_rgb = true;
    std::vector<float> preset_out(linear.size());
    apply_post_float(linear.data(), w, h, preset, preset_out.data());
    ok(preset_out != plain,
       "PFX-3: the default preset changes the picture when enabled");
    bool preset_changes_each_channel = true;
    for (int y = 2; y < h - 2; ++y) {
      for (int x = 2; x < w - 2; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        preset_changes_each_channel =
            preset_changes_each_channel && preset_out[i] != plain[i] &&
            preset_out[i + 1] != plain[i + 1] &&
            preset_out[i + 2] != plain[i + 2];
      }
    }
    ok(preset_changes_each_channel,
       "PFX-3: the default preset moves all three channels");
    ok(preset.warp_red != preset.warp_blue,
       "PFX-3: the default preset gives red and blue different weights");

    PostSettings warped = off;
    warped.warp_rgb = true;
    warped.warp_amount = 0.6;
    warped.warp_red = 1.0;
    warped.warp_green = 0.5;
    warped.warp_blue = 2.0;
    warped.warp_direction = 0.0;
    warped.warp_smoothing = 1.0;
    warped.warp_wrap = WarpWrap::Clamp;
    std::vector<float> out(linear.size());
    std::vector<float> out_again(linear.size());
    apply_post_float(linear.data(), w, h, warped, out.data());
    apply_post_float(linear.data(), w, h, warped, out_again.data());
    ok(out == out_again, "PFX-3: warp is deterministic");

    PostSettings zero_amount = warped;
    zero_amount.warp_amount = 0.0;
    std::vector<float> zeroed(linear.size());
    apply_post_float(linear.data(), w, h, zero_amount, zeroed.data());
    ok(zeroed == plain, "PFX-3: amount 0 is the exact identity");
    PostSettings zero_weights = warped;
    zero_weights.warp_red = zero_weights.warp_green =
        zero_weights.warp_blue = 0.0;
    apply_post_float(linear.data(), w, h, zero_weights, zeroed.data());
    ok(zeroed == plain, "PFX-3: all channel weights 0 is the exact identity");
    PostSettings off_flag = warped;
    off_flag.warp_rgb = false;
    apply_post_float(linear.data(), w, h, off_flag, zeroed.data());
    ok(zeroed == plain, "PFX-3: disabled warp is the exact identity");

    PostSettings red_only = warped;
    red_only.warp_amount = 1.0;
    red_only.warp_red = 1.0;
    red_only.warp_green = 0.0;
    red_only.warp_blue = 0.0;
    std::vector<float> red(linear.size());
    apply_post_float(linear.data(), w, h, red_only, red.data());
    bool red_changed = false, other_channels_same = true;
    for (size_t i = 0; i < red.size(); i += 3) {
      red_changed = red_changed || red[i] != plain[i];
      other_channels_same = other_channels_same &&
                            red[i + 1] == plain[i + 1] &&
                            red[i + 2] == plain[i + 2];
    }
    ok(red_changed, "PFX-3: a red-only weight moves the red channel");
    ok(other_channels_same,
       "PFX-3: zero-weighted channels are left bit-identical");

    PostSettings turned = warped;
    turned.warp_direction = 90.0;
    std::vector<float> turned_out(linear.size());
    apply_post_float(linear.data(), w, h, turned, turned_out.data());
    ok(turned_out != out, "PFX-3: direction rotates the displacement");

    // Extra modifiers: the neutral values keep the old warp path
    // bit-identical; period, phase and falloff are inert while ripple is 0;
    // spread, ripple, channel phase and malformed values behave as specified.
    PostSettings inert = warped;
    inert.warp_channel_phase = 0.4;
    inert.warp_ripple_period = 0.2;
    inert.warp_ripple_phase = 77.0;
    inert.warp_ripple_falloff = 2.0;
    std::vector<float> inert_out(linear.size());
    apply_post_float(linear.data(), w, h, inert, inert_out.data());
    ok(inert_out == out,
       "PFX-3: inert modifiers keep the old warp pixels bit-identical");
    PostSettings malformed = warped;
    malformed.warp_channel_spread = std::nan("");
    malformed.warp_channel_phase = std::nan("");
    malformed.warp_ripple = std::nan("");
    malformed.warp_ripple_period = std::nan("");
    malformed.warp_ripple_phase = std::nan("");
    malformed.warp_ripple_falloff = std::nan("");
    std::vector<float> malformed_out(linear.size());
    apply_post_float(linear.data(), w, h, malformed, malformed_out.data());
    ok(malformed_out == out,
       "PFX-3: malformed modifiers fall back to neutral");

    PostSettings flat = warped;
    flat.warp_red = flat.warp_green = flat.warp_blue = 1.0;
    std::vector<float> flat_out(linear.size());
    apply_post_float(linear.data(), w, h, flat, flat_out.data());
    PostSettings spread = flat;
    spread.warp_channel_spread = 120.0;
    std::vector<float> spread_out(linear.size());
    apply_post_float(linear.data(), w, h, spread, spread_out.data());
    ok(spread_out != flat_out,
       "PFX-3: channel spread rotates the channel directions apart");
    PostSettings rippled = flat;
    rippled.warp_ripple = 0.8;
    std::vector<float> ripple_out(linear.size());
    apply_post_float(linear.data(), w, h, rippled, ripple_out.data());
    ok(ripple_out != flat_out, "PFX-3: ripple modulates displacement length");
    std::vector<float> ripple_again(linear.size());
    apply_post_float(linear.data(), w, h, rippled, ripple_again.data());
    ok(ripple_again == ripple_out, "PFX-3: ripple warp is deterministic");
    PostSettings ripple_phase = rippled;
    ripple_phase.warp_ripple_phase = 90.0;
    std::vector<float> ripple_phase_out(linear.size());
    apply_post_float(linear.data(), w, h, ripple_phase, ripple_phase_out.data());
    ok(ripple_phase_out != ripple_out, "PFX-3: ripple phase moves the rings");
    PostSettings ripple_period = rippled;
    ripple_period.warp_ripple_period = 0.2;
    std::vector<float> ripple_period_out(linear.size());
    apply_post_float(linear.data(), w, h, ripple_period,
                     ripple_period_out.data());
    ok(ripple_period_out != ripple_out, "PFX-3: ripple period changes ring spacing");
    PostSettings ripple_falloff = rippled;
    ripple_falloff.warp_ripple_falloff = 2.0;
    std::vector<float> ripple_falloff_out(linear.size());
    apply_post_float(linear.data(), w, h, ripple_falloff,
                     ripple_falloff_out.data());
    ok(ripple_falloff_out != ripple_out, "PFX-3: ripple falloff changes outer rings");
    PostSettings channel_phase = rippled;
    channel_phase.warp_channel_phase = 0.33;
    std::vector<float> channel_phase_out(linear.size());
    apply_post_float(linear.data(), w, h, channel_phase,
                     channel_phase_out.data());
    ok(channel_phase_out != ripple_out,
       "PFX-3: channel phase shifts red and blue ripple rings");

    PostSettings smooth = warped;
    smooth.warp_smoothing = 0.0;
    std::vector<float> raw_smooth(linear.size()), box_smooth(linear.size());
    apply_post_float(linear.data(), w, h, smooth, raw_smooth.data());
    smooth.warp_smoothing = 4.0;
    apply_post_float(linear.data(), w, h, smooth, box_smooth.data());
    ok(raw_smooth != box_smooth,
       "PFX-3: smoothing changes the luminance field");
    // A positive sub-pixel smoothing rounds to the 1 px radius, so it
    // renders exactly like smoothing 1 (the `warped` settings above).
    PostSettings sub_pixel = warped;
    sub_pixel.warp_smoothing = 0.4;
    std::vector<float> sub_out(linear.size());
    apply_post_float(linear.data(), w, h, sub_pixel, sub_out.data());
    ok(sub_out == out,
       "PFX-3: sub-pixel smoothing rounds to the 1 px radius");

    const int ew = 8, eh = 4;
    std::vector<float> ramp(size_t(ew) * eh * 3);
    for (int y = 0; y < eh; ++y) {
      for (int x = 0; x < ew; ++x) {
        const size_t i = (size_t(y) * ew + x) * 3;
        const float v = float(0.05 + 0.2 * x);
        ramp[i] = ramp[i + 1] = ramp[i + 2] = v;
      }
    }
    PostSettings edge;
    edge.display = "Linear";
    edge.warp_rgb = true;
    edge.warp_amount = 1.0;
    edge.warp_red = edge.warp_green = edge.warp_blue = 1.0;
    edge.warp_smoothing = 0.0;
    edge.warp_wrap = WarpWrap::Clamp;
    std::vector<float> clamped(size_t(ew) * eh * 3);
    apply_post_float(ramp.data(), ew, eh, edge, clamped.data());
    edge.warp_wrap = WarpWrap::Repeat;
    std::vector<float> repeated(ramp.size());
    apply_post_float(ramp.data(), ew, eh, edge, repeated.data());
    edge.warp_wrap = WarpWrap::Reflect;
    std::vector<float> reflected(ramp.size());
    apply_post_float(ramp.data(), ew, eh, edge, reflected.data());
    ok(repeated != clamped, "PFX-3: repeat wrap differs from clamp at an edge");
    ok(reflected != clamped,
       "PFX-3: reflect wrap differs from clamp at an edge");

    // Soft-gradient regression (2026-12-21): a smooth full-frame gradient at
    // a real Preview size must tint visibly at Amount 100% with Blue pushed
    // harder than Red, by about the same amount at a quarter the resolution.
    // The per-pixel gradient scaling this replaced gave a mean B - R under
    // 1e-4 here, so Warp RGB appeared to do nothing in the Preview.
    auto mean_blue_minus_red = [](const std::vector<float>& img, int w, int h) {
      double sum = 0.0;
      int n = 0;
      for (int y = h / 4; y < 3 * h / 4; ++y) {
        for (int x = w / 4; x < 3 * w / 4; ++x) {
          const size_t i = (size_t(y) * w + x) * 3;
          sum += double(img[i + 2]) - double(img[i]);
          ++n;
        }
      }
      return sum / std::max(1, n);
    };
    auto gradient_film = [](int w, int h) {
      std::vector<float> img(size_t(w) * h * 3);
      for (int y = 0; y < h; ++y) {
        const float v = float(0.30 - 0.20 * double(y) / double(h - 1));
        for (int x = 0; x < w; ++x) {
          const size_t i = (size_t(y) * w + x) * 3;
          img[i] = img[i + 1] = img[i + 2] = v;
        }
      }
      return img;
    };
    PostSettings soft = off;
    soft.warp_rgb = true;
    soft.warp_amount = 1.0;
    soft.warp_red = 1.0;
    soft.warp_green = 1.0;
    soft.warp_blue = 4.0;
    soft.warp_smoothing = 0.0;
    const std::vector<float> big_in = gradient_film(400, 300);
    std::vector<float> big_out(big_in.size());
    apply_post_float(big_in.data(), 400, 300, soft, big_out.data());
    const double big_tint = mean_blue_minus_red(big_out, 400, 300);
    const std::vector<float> small_in = gradient_film(100, 75);
    std::vector<float> small_out(small_in.size());
    apply_post_float(small_in.data(), 100, 75, soft, small_out.data());
    const double small_tint = mean_blue_minus_red(small_out, 100, 75);
    ok(big_tint > 0.008,
       "PFX-3: a smooth gradient tints at 100% amount on a Preview-sized film");
    ok(small_tint > 0.008 && small_tint < 2.0 * big_tint &&
           big_tint < 2.0 * small_tint,
       "PFX-3: the soft-gradient tint is resolution-independent");

    // Bit-identity for a 1x1 film (WarpRgb needs a gradient) and reuse.
    const float pixel[3] = {0.2f, 0.4f, 0.6f};
    std::vector<float> one(3), one_plain(3);
    apply_post_float(pixel, 1, 1, off, one_plain.data());
    apply_post_float(pixel, 1, 1, warped, one.data());
    ok(one == one_plain, "PFX-3: a 1x1 film is unchanged");

    PostWorkspace ws;
    std::vector<float> via_ws(linear.size());
    apply_post_float(linear.data(), w, h, warped, via_ws.data(), &ws);
    ok(via_ws == out, "PFX-3: workspace path matches the one-shot overload");
    const size_t capacity = ws.capacity_floats();
    apply_post_float(linear.data(), w, h, warped, via_ws.data(), &ws);
    ok(via_ws == out && ws.capacity_floats() == capacity,
       "PFX-3: reused warp workspace stays identical and allocation-free");

    // PFX-6: Bloom and Glare tint is a real per-channel multiplier on the
    // glow/streaks; white is neutral and a zero channel suppresses it.
    const int bw = 64, bh = 64;
    std::vector<float> glow_in = constant_image(bw, bh, 0.01f);
    const size_t hot = (size_t(bh / 2) * bw + bw / 2) * 3;
    glow_in[hot] = glow_in[hot + 1] = glow_in[hot + 2] = 1000.0f;
    std::vector<float> glow_plain(glow_in.size());
    apply_post_float(glow_in.data(), bw, bh, off, glow_plain.data());
    PostSettings bloom = off;
    bloom.bloom = true;
    bloom.bloom_power = 0.5;
    bloom.bloom_min_brightness = 1.0;
    std::vector<float> bloom_white(glow_in.size());
    apply_post_float(glow_in.data(), bw, bh, bloom, bloom_white.data());
    bloom.bloom_tint = Vec3{1.0, 0.0, 0.0};
    std::vector<float> bloom_red(glow_in.size());
    apply_post_float(glow_in.data(), bw, bh, bloom, bloom_red.data());
    bool bloom_green_suppressed = true, bloom_red_added = false;
    for (size_t i = 0; i < bloom_red.size(); i += 3) {
      bloom_green_suppressed = bloom_green_suppressed &&
                               bloom_red[i + 1] == glow_plain[i + 1] &&
                               bloom_red[i + 2] == glow_plain[i + 2];
      bloom_red_added = bloom_red_added || bloom_red[i] > glow_plain[i];
    }
    ok(bloom_white != bloom_red, "PFX-6: bloom tint changes the glow");
    ok(bloom_green_suppressed,
       "PFX-6: bloom tint zero suppresses the other channels");
    ok(bloom_red_added, "PFX-6: bloom tint keeps the tinted channel");

    PostSettings glare = off;
    glare.glare = true;
    glare.glare_power = 0.5;
    glare.glare_min_brightness = 1.0;
    glare.glare_ray_amount = 1;
    glare.glare_angle = 0.0;
    glare.glare_angle_blur = 0.0;
    std::vector<float> glare_white(glow_in.size());
    apply_post_float(glow_in.data(), bw, bh, glare, glare_white.data());
    glare.glare_tint = Vec3{0.0, 0.0, 1.0};
    std::vector<float> glare_blue(glow_in.size());
    apply_post_float(glow_in.data(), bw, bh, glare, glare_blue.data());
    bool glare_rg_suppressed = true, glare_blue_added = false;
    for (size_t i = 0; i < glare_blue.size(); i += 3) {
      glare_rg_suppressed = glare_rg_suppressed &&
                            glare_blue[i] == glow_plain[i] &&
                            glare_blue[i + 1] == glow_plain[i + 1];
      glare_blue_added = glare_blue_added || glare_blue[i + 2] > glow_plain[i + 2];
    }
    ok(glare_white != glare_blue, "PFX-6: glare tint changes the streaks");
    ok(glare_rg_suppressed,
       "PFX-6: glare tint zero suppresses the other channels");
    ok(glare_blue_added, "PFX-6: glare tint keeps the tinted channel");

    // Tint item channels parse (both the energy family and their ranges).
    Scene ts;
    auto& bi = ts.add(1, "Bloom", "bloom");
    bi.channel("power") = cflt(0.5);
    bi.channel("tint") = cvec3(0.5, 0.25, 0.75);
    bi.channel("spreadStart") = cflt(0.002);
    bi.channel("spreadEnd") = cflt(0.4);
    bi.channel("spectralIntensity") = cflt(0.3);
    bi.channel("spectralShift") = cflt(1.5);
    bi.channel("scaleWithFilmSize") = cbool(false);
    auto& gi = ts.add(2, "Glare", "glare");
    gi.channel("power") = cflt(0.4);
    gi.channel("tint") = cvec3(1.0, 0.5, 0.0);
    gi.channel("angleBlur") = cflt(9.0);
    gi.channel("spectralIntensity") = cflt(0.2);
    gi.channel("spreadStart") = cflt(0.004);
    gi.channel("spreadEnd") = cflt(0.8);
    reindex(ts);
    PostSettings tp;
    ok(build_post_settings(ts, &tp, &err), "PFX-6: tinted bloom/glare build");
    ok(near(tp.bloom_tint.x, 0.5, 1e-12) &&
           near(tp.bloom_tint.y, 0.25, 1e-12) &&
           near(tp.bloom_tint.z, 0.75, 1e-12) &&
           near(tp.bloom_spread_start, 0.002, 1e-12) &&
           near(tp.bloom_spread_end, 0.4, 1e-12) &&
           near(tp.bloom_spectral_intensity, 0.3, 1e-12) &&
           near(tp.bloom_spectral_shift, 1.5, 1e-12) &&
           !tp.bloom_scale_with_film_size,
       "PFX-6: bloom tint and extras parse");
    ok(near(tp.glare_tint.x, 1.0, 1e-12) &&
           near(tp.glare_tint.y, 0.5, 1e-12) &&
           near(tp.glare_tint.z, 0.0, 1e-12) &&
           near(tp.glare_angle_blur, 9.0, 1e-12) &&
           near(tp.glare_spectral_intensity, 0.2, 1e-12) &&
           near(tp.glare_spread_start, 0.004, 1e-12) &&
           near(tp.glare_spread_end, 0.8, 1e-12),
       "PFX-6: glare tint and extras parse");

    Scene bad_tint;
    auto& bt = bad_tint.add(1, "Bloom", "bloom");
    bt.channel("power") = cflt(0.5);
    bt.channel("tint") = cvec3(-1.0, 1.0, 1.0);
    reindex(bad_tint);
    PostSettings ignored_t;
    ok(!build_post_settings(bad_tint, &ignored_t, &err),
       "PFX-6: a negative tint component is rejected");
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
    s.warp_rgb = true;
    s.warp_amount = 0.4;
    s.warp_red = 1.0;
    s.warp_green = 0.5;
    s.warp_blue = 2.0;
    s.warp_smoothing = 2.0;
    s.warp_wrap = WarpWrap::Reflect;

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
