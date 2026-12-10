#include "tetopath/demo.h"

namespace tetopath {

namespace {
Channel cbool(bool v) { Channel c; c.type = Channel::kBool; c.b = v; return c; }
Channel cint(long long v) { Channel c; c.type = Channel::kInt; c.i = v; return c; }
Channel cflt(double v, Channel::Type t = Channel::kFloat) { Channel c; c.type = t; c.f = v; return c; }
Channel cstr(std::string v) { Channel c; c.type = Channel::kString; c.s = std::move(v); return c; }
Channel ccolor(Vec3 v) { Channel c; c.type = Channel::kColor; c.v = v; return c; }
}  // namespace

Scene make_demo_scene() {
  Scene s;
  // 1 — kernel settings (the two-stack rule: dither/hot-pixels are post
  // layers in Phase 4, not knobs).
  auto& kern = s.add(1, "KernelSettings", "kernelSettings");
  kern.channel("mode") = cstr("PathTracer");
  kern.channel("adaptive") = cbool(true);
  kern.channel("adaptiveStrength") = cflt(0.33, Channel::kPercent);
  kern.channel("adaptiveMinSamples") = cint(16);
  kern.channel("giClamp") = cbool(true);
  kern.channel("resolution") = cstr("0x0");  // 0x0 = CLI default (640x480)

  // 2 — camera (thin lens; host gates default on by design decision).
  auto& cam = s.add(2, "Camera", "camera");
  cam.channel("position") = ccolor({0.0, 1.2, 4.5});
  cam.channel("target") = ccolor({0.0, 0.5, 0.0});
  cam.channel("fov") = cflt(39.0, Channel::kFloat);
  cam.channel("focalLength") = cflt(35.0, Channel::kFloat);   // mm
  cam.channel("filmWidth") = cflt(36.0, Channel::kFloat);     // mm
  cam.channel("fStop") = cflt(0.0, Channel::kFloat);          // 0 = pinhole
  cam.channel("focusDistance") = cflt(4.5, Channel::kFloat);

  // 3 — sun light (directional; `direction` is the light-travel vector) + sky
  // ambient color (Phase 1 lighting contract).
  auto& sun = s.add(3, "SunLight", "sun");
  sun.channel("direction") = ccolor({-0.35, -1.0, -0.55});
  sun.channel("color") = ccolor({1.0, 0.96, 0.9});
  sun.channel("intensity") = cflt(2.6);

  auto& sky = s.add(4, "SkyLight", "sky");
  sky.channel("groundColor") = ccolor({0.03, 0.03, 0.035});
  sky.channel("skyColor") = ccolor({0.22, 0.32, 0.5});
  sky.channel("intensity") = cflt(1.0);

  // 4 — analytic sphere with Lambert material + a floor plane w/ GGX.
  auto& sph = s.add(5, "Sphere", "sphere");
  sph.channel("center") = ccolor({0.0, 1.0, 0.0});
  sph.channel("radius") = cflt(1.0);
  sph.channel("color") = ccolor({0.8, 0.2, 0.1});
  sph.channel("roughness") = cflt(1.0);
  sph.channel("metal") = cbool(false);

  auto& plane = s.add(6, "Plane", "floor");
  plane.channel("y") = cflt(0.0);
  plane.channel("color") = ccolor({0.6, 0.6, 0.62});
  plane.channel("roughness") = cflt(0.35);
  plane.channel("metal") = cbool(false);

  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
  return s;
}

Scene make_material_scene() {
  Scene s;
  auto& kern = s.add(1, "KernelSettings", "kernelSettings");
  kern.channel("mode") = cstr("PathTracer");
  kern.channel("resolution") = cstr("0x0");

  auto& cam = s.add(2, "Camera", "camera");
  cam.channel("position") = ccolor({2.8, 2.2, 5.0});
  cam.channel("target") = ccolor({0.0, 0.8, 0.0});
  cam.channel("fov") = cflt(36.0);
  cam.channel("fStop") = cflt(0.0);

  auto& sun = s.add(3, "SunLight", "sun");
  sun.channel("direction") = ccolor({-0.45, -1.0, -0.35});
  sun.channel("color") = ccolor({1.0, 0.96, 0.9});
  sun.channel("intensity") = cflt(3.0);

  auto& sky = s.add(4, "SkyLight", "sky");
  sky.channel("skyColor") = ccolor({0.18, 0.28, 0.45});
  sky.channel("groundColor") = ccolor({0.02, 0.02, 0.03});
  sky.channel("intensity") = cflt(0.6);

  auto& sphere = s.add(5, "Sphere", "sphere");
  sphere.channel("center") = ccolor({0.0, 1.0, 0.0});
  sphere.channel("radius") = cflt(1.0);

  auto& floor = s.add(6, "Plane", "floor");
  floor.channel("y") = cflt(0.0);

  auto& gold = s.add(7, "Material", "gold");
  gold.channel("model") = cstr("Metal");
  gold.channel("albedo") = ccolor({0.95, 0.65, 0.25});
  gold.channel("roughness") = cflt(0.28);

  auto& tiles = s.add(8, "Material", "tiles");
  tiles.channel("model") = cstr("Diffuse");
  tiles.channel("albedo") = ccolor({0.8, 0.8, 0.8});  // linked-wins fallback
  tiles.channel("roughness") = cflt(0.8);

  auto& checker = s.add(9, "TexChecker", "checker");
  checker.channel("colorA") = ccolor({0.85, 0.85, 0.8});
  checker.channel("colorB") = ccolor({0.12, 0.28, 0.5});
  checker.channel("scale") = ccolor({2.0, 2.0, 2.0});
  checker.channel("rotation") = ccolor({0.0, 0.35, 0.0});  // ~20° around Y
  checker.channel("projection") = cstr("Object");

  Link checker_to_albedo;
  checker_to_albedo.from = {9, "output"};
  checker_to_albedo.to = {8, "albedo"};
  s.links.push_back(checker_to_albedo);

  // Phase 3 scalar evaluator: noise-driven metal roughness and a checker
  // roughness on the floor. Both go through the same texture table as albedo.
  auto& grain = s.add(10, "TexNoise", "grain");
  grain.channel("noiseType") = cstr("Value");
  grain.channel("colorA") = cflt(0.15);
  grain.channel("colorB") = cflt(0.45);
  grain.channel("scale") = ccolor({3.0, 3.0, 3.0});
  grain.channel("octaves") = cint(4);
  grain.channel("seed") = cint(7);
  grain.channel("projection") = cstr("Object");

  auto& rough_tiles = s.add(11, "TexChecker", "roughTiles");
  rough_tiles.channel("colorA") = cflt(0.35);
  rough_tiles.channel("colorB") = cflt(0.9);
  rough_tiles.channel("scale") = ccolor({2.0, 2.0, 2.0});
  rough_tiles.channel("projection") = cstr("Object");

  Link grain_to_roughness;
  grain_to_roughness.from = {10, "output"};
  grain_to_roughness.to = {7, "roughness"};
  s.links.push_back(grain_to_roughness);

  Link rough_to_tiles;
  rough_to_tiles.from = {11, "output"};
  rough_to_tiles.to = {8, "roughness"};
  s.links.push_back(rough_to_tiles);

  Link gold_to_sphere;
  gold_to_sphere.from = {7, "output"};
  gold_to_sphere.to = {5, "material"};
  s.links.push_back(gold_to_sphere);

  Link tiles_to_floor;
  tiles_to_floor.from = {8, "output"};
  tiles_to_floor.to = {6, "material"};
  s.links.push_back(tiles_to_floor);

  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
  return s;
}

}  // namespace tetopath
