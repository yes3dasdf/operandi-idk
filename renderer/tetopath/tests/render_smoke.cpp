// tetopath — Phase 1 smoke: round-trip demo scene through the v1 format, render
// the demo scene headless to TGA, validate the TGA header + sane pixels.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/render.h"

using namespace tetopath;

namespace {

Channel cstr(std::string v) {
  Channel c;
  c.type = Channel::kString;
  c.s = std::move(v);
  return c;
}

Channel ccolor(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}

Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

// N2 emission gate: one emissive sphere, no other lights, so the center pixel
// is either emitted radiance or black. The control keeps the same surface and
// sets the weight to zero.
Scene make_emission_scene(double weight) {
  Scene s;
  auto& kern = s.add(1, "KernelSettings", "kernelSettings");
  kern.channel("mode") = cstr("PathTracer");
  kern.channel("resolution") = cstr("0x0");

  auto& cam = s.add(2, "Camera", "camera");
  cam.channel("position") = ccolor({0.0, 0.0, 4.0});
  cam.channel("target") = ccolor({0.0, 0.0, 0.0});
  cam.channel("fov") = cflt(40.0);
  cam.channel("fStop") = cflt(0.0);

  auto& sphere = s.add(3, "Sphere", "sphere");
  sphere.channel("center") = ccolor({0.0, 0.0, 0.0});
  sphere.channel("radius") = cflt(1.0);
  sphere.channel("material") = cstr("emit");

  auto& mat = s.add(4, "Material", "emit");
  mat.channel("model") = cstr("Diffuse");
  mat.channel("albedo") = ccolor({0.0, 0.0, 0.0});
  mat.channel("roughness") = cflt(1.0);
  mat.channel("emissionColor") = ccolor({1.0, 0.8, 0.6});
  mat.channel("emissionWeight") = cflt(weight);

  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
  return s;
}

// N3 opacity v1: the emissive sphere is visible above the cutoff and culled
// below it, where the camera sees the intentionally black sky instead.
Scene make_opacity_scene(double opacity) {
  Scene s = make_emission_scene(5.0);
  auto& sky = s.add(5, "SkyLight", "sky");
  sky.channel("skyColor") = ccolor({0.0, 0.0, 0.0});
  sky.channel("groundColor") = ccolor({0.0, 0.0, 0.0});
  sky.channel("intensity") = cflt(1.0);
  Item* mat = s.find_first("Material");
  mat->channel("opacity") = cflt(opacity);
  mat->channel("opacityThreshold") = cflt(0.5);
  s.rebuild_index();
  return s;
}

double center_sum(const std::vector<float>& img, const RenderStats& st) {
  const size_t i = (size_t(st.height / 2) * size_t(st.width) +
                    size_t(st.width / 2)) * 3;
  return double(img[i] + img[i + 1] + img[i + 2]);
}

double center_luminance(const std::vector<float>& img, const RenderStats& st) {
  const size_t i = (size_t(st.height / 2) * size_t(st.width) +
                    size_t(st.width / 2)) * 3;
  return 0.2126 * double(img[i]) + 0.7152 * double(img[i + 1]) +
         0.0722 * double(img[i + 2]);
}

// PC6: the emissive sphere is a single completed radiance sample, so a firefly
// threshold scales the visible pixel without any other light contribution.
Scene make_firefly_scene(double threshold) {
  Scene s = make_emission_scene(5.0);
  Item* kern = s.find_first("KernelSettings");
  kern->channel("clampFirefly") = cflt(threshold);
  s.rebuild_index();
  return s;
}

}  // namespace

int main() {
  int checks = 0;
  auto ok = [&](bool c) { ++checks; if (!c) { std::printf("FAIL %d\n", checks - 1); std::exit(1); } };

  // 1 — round-trip determinism: dump → parse → dump is byte-identical.
  Scene s = make_demo_scene();
  std::string a = s.dump_to_text();
  Scene s2;
  std::string err;
  ok(s2.parse_from_text(a, &err));
  std::string b = s2.dump_to_text();
  ok(a == b);

  // 2 — linked-wins: constant node wired into the sphere color wins.
  Scene s3;
  s3.parse_from_text(a, &err);
  auto& node = s3.add(100, "TexConstant", "red");
  node.channel("value") = [&]{ Channel c; c.type = Channel::kColor; c.v = Vec3{0, 1, 0}; return c; }();
  s3.by_id.clear();
  for (auto& it : s3.items) s3.by_id[it.id] = &it;
  Item* sph = s3.find_first("Sphere");
  Link l;
  l.from = {100, "value"};
  l.to = {sph->id, "color"};
  s3.links.push_back(l);
  ok(s3.eval_vec3(*sph, "color").y == 1.0);
  ok(s3.eval_vec3(*sph, "color").x == 0.0);

  // 3 — headless render of the demo scene: valid TGA, sane range.
  std::system("./build/tetopath demo -o build/demo_smoke.tga --spp 2 --res 96x72 > build/demo.log 2>&1");

  // Render direct (in-process, deterministic variant).
  std::vector<float> img;
  RenderStats st;
  err.clear();
  RenderOptions opt; opt.spp = 2; opt.resolution_over = "96x72";
  ok(render_core(s3, opt, &img, &st, &err));
  ok(err.empty());
  ok(st.width == 96 && st.height == 72);
  double lo = 1e9, hi = -1e9;
  for (float v : img) { lo = std::min(lo, double(v)); hi = std::max(hi, double(v)); }
  ok(lo >= 0.0);
  ok(hi > 0.5);          // sun-lit pixels exist
  ok(hi < 20.0);         // hitting giClamp-clamped range

  // TGA file exists + has a valid header.
  std::FILE* f = std::fopen("build/demo_smoke.tga", "rb");
  ok(f != nullptr);
  int dummy = 0;
  (void)dummy;
  if (f) {
    unsigned char hdr[18];
    (void)std::fread(hdr, 1, 18, f);
    ok(hdr[2] == 2 && hdr[16] == 24);
    ok(hdr[17] == 0x20);  // top-left origin (rows are written top-down)
    std::fclose(f);
  }
  // 4 — N2 emission: the camera sees emitted radiance on the first hit, while
  // the same surface with zero weight stays black (the scene has no lights).
  {
    RenderOptions eopt;
    eopt.spp = 1;
    eopt.resolution_over = "32x24";
    std::vector<float> eimg;
    std::vector<float> cimg;
    RenderStats est;
    RenderStats cst;
    err.clear();
    ok(render_core(make_emission_scene(5.0), eopt, &eimg, &est, &err));
    ok(render_core(make_emission_scene(0.0), eopt, &cimg, &cst, &err));
    ok(center_sum(eimg, est) > 1.0);   // emissive first hit is non-black
    ok(center_sum(cimg, cst) == 0.0);  // non-emissive control stays black
  }

  // 5 — N3 opacity v1: the same emissive sphere above the cutoff still lights
  // the center pixel; below it the plan culls the sphere and the black sky is
  // what remains. This proves the feature activates instead of being inert.
  {
    RenderOptions oopt;
    oopt.spp = 1;
    oopt.resolution_over = "32x24";
    std::vector<float> vimg;
    std::vector<float> himg;
    RenderStats vst;
    RenderStats hst;
    err.clear();
    ok(render_core(make_opacity_scene(0.75), oopt, &vimg, &vst, &err));
    ok(err.empty());
    ok(render_core(make_opacity_scene(0.25), oopt, &himg, &hst, &err));
    ok(err.empty());
    ok(center_sum(vimg, vst) > 1.0);   // above the cutoff stays emissive
    ok(center_sum(himg, hst) == 0.0);  // below it the geometry is gone
  }

  // 6 — PC6 firefly clamp: an absolute Rec.709 luminance ceiling on the
  // completed sample. 0 is bit-identical; a tight threshold scales the
  // emissive pixel to exactly that luminance (hue preserved).
  {
    RenderOptions fopt;
    fopt.spp = 1;
    fopt.resolution_over = "32x24";
    std::vector<float> base, off, clamped;
    RenderStats bst, ost, cst;
    err.clear();
    ok(render_core(make_emission_scene(5.0), fopt, &base, &bst, &err));
    ok(render_core(make_firefly_scene(0.0), fopt, &off, &ost, &err));
    ok(render_core(make_firefly_scene(0.5), fopt, &clamped, &cst, &err));
    ok(err.empty());
    ok(base == off);  // clampFirefly = 0 is the exact identity
    ok(center_luminance(base, bst) > 4.0);  // unclamped sample is a firefly
    const double lum = center_luminance(clamped, cst);
    ok(lum <= 0.5 + 1e-6 && lum > 0.49);
    ok(center_sum(clamped, cst) < center_sum(base, bst));
  }

  std::printf("render_smoke: PASS (%d checks)\n", checks);
  return 0;
}
