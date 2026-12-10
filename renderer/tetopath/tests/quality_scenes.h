// tetopath — shared deterministic scenes for the quality harness.
//
// docs/design/22 §3.5 requires the pre-denoise quality test to reuse the same
// scene builders as gpu_parity rather than inventing a second scene dialect.
// The analytic/materials scenes live in tetopath::demo; the mesh/BVH cube
// fixture and its scene are defined here so both tests consume one copy.
#pragma once

#include <cstdio>
#include <string>

#include "tetopath/demo.h"
#include "tetopath/lighting.h"
#include "tetopath/scene.h"
#include "tetopath/vec.h"

namespace quality_scenes {

using namespace tetopath;

namespace detail {

inline Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

inline Channel ccolor(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}

inline Channel cstr(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}

inline Channel cint(long long v) {
  Channel c;
  c.type = Channel::kInt;
  c.i = v;
  return c;
}

}  // namespace detail

// Deterministic cube fixture for the mesh/BVH cases. Writes the glTF and its
// sidecar buffer under build/, so the scene is self-contained and identical
// across gpu_parity and the quality harness.
inline bool write_cube_fixture(std::string* err) {
  static const float pos[8][3] = {
      {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
      {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1},
  };
  static const unsigned idx[36] = {
      4, 5, 6, 4, 6, 7,  // +z
      1, 0, 3, 1, 3, 2,  // -z
      5, 1, 2, 5, 2, 6,  // +x
      0, 4, 7, 0, 7, 3,  // -x
      3, 7, 6, 3, 6, 2,  // +y
      0, 1, 5, 0, 5, 4,  // -y
  };
  static const float uv[8][2] = {
      {0, 0}, {1, 0}, {1, 1}, {0, 1},
      {0, 0}, {1, 0}, {1, 1}, {0, 1},
  };
  FILE* f = std::fopen("build/parity_cube.bin", "wb");
  if (!f) {
    if (err) *err = "cannot write build/parity_cube.bin";
    return false;
  }
  std::fwrite(pos, 1, sizeof(pos), f);
  std::fwrite(idx, 1, sizeof(idx), f);
  std::fwrite(uv, 1, sizeof(uv), f);
  std::fclose(f);

  f = std::fopen("build/parity_cube.gltf", "wb");
  if (!f) {
    if (err) *err = "cannot write build/parity_cube.gltf";
    return false;
  }
  std::fputs(
      "{\"asset\":{\"version\":\"2.0\"},"
      "\"buffers\":[{\"byteLength\":304,\"uri\":\"parity_cube.bin\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":96},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":144},"
      "{\"buffer\":0,\"byteOffset\":240,\"byteLength\":64}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":8,"
      "\"type\":\"VEC3\"},{\"bufferView\":1,\"componentType\":5125,"
      "\"count\":36,\"type\":\"SCALAR\"},{\"bufferView\":2,"
      "\"componentType\":5126,\"count\":8,\"type\":\"VEC2\"}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"TEXCOORD_0\":2},\"indices\":1}]}]}\n",
      f);
  std::fclose(f);
  return true;
}

// Cube + plane + sun/sky: mesh intake, flattened BVH, and floor shading.
inline Scene cube_scene() {
  using namespace detail;
  Scene s;
  auto& cam = s.add(1, "Camera", "camera");
  cam.channel("position") = ccolor({0, 1.4, 5.0});
  cam.channel("target") = ccolor({0, 0.0, 0});
  cam.channel("fov") = cflt(39.0);

  auto& sun = s.add(2, "SunLight", "sun");
  sun.channel("direction") = ccolor({-0.35, -1.0, 0.55});
  sun.channel("color") = ccolor({1.0, 0.96, 0.9});
  sun.channel("intensity") = cflt(2.6);

  auto& sky = s.add(3, "SkyLight", "sky");
  sky.channel("skyColor") = ccolor({0.22, 0.32, 0.5});
  sky.channel("groundColor") = ccolor({0.03, 0.03, 0.035});
  sky.channel("intensity") = cflt(1.0);

  auto& mesh = s.add(4, "MeshRef", "cube");
  mesh.channel("meshFile") = cstr("build/parity_cube.gltf");
  mesh.channel("color") = ccolor({0.75, 0.55, 0.3});
  mesh.channel("roughness") = cflt(0.6);

  auto& floor = s.add(5, "Plane", "floor");
  floor.channel("y") = cflt(-1.25);
  floor.channel("color") = ccolor({0.55, 0.55, 0.58});
  floor.channel("roughness") = cflt(0.5);

  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
  return s;
}

// OV3.5 caustic lab (docs/design/36 §8): a glass sphere over a Lambert floor
// lit by a single area light above and behind it. `abbe` > 0 enables Abbe-mode
// dispersion on the glass. `with_glass` false is the de-duplication control:
// the photon map has no delta event and therefore nothing to deposit.
inline Scene caustic_lab_scene(bool with_glass = true, double abbe = 0.0,
                               bool with_floor = true) {
  using namespace detail;
  Scene s;
  auto& cam = s.add(1, "Camera", "camera");
  cam.channel("position") = ccolor({0.0, 1.8, 4.6});
  cam.channel("target") = ccolor({0.0, 0.35, 0.0});
  cam.channel("fov") = cflt(40.0);

  std::string err;
  Item* key = add_scene_light(&s, "AreaLight", "key", &err);
  if (key) {
    key->channel("position") = ccolor({-0.6, 3.2, -1.0});
    key->channel("direction") = ccolor({0.15, -1.0, 0.2});
    key->channel("softboxWidth") = cflt(1.6);
    key->channel("softboxHeight") = cflt(1.6);
    key->channel("sizeX") = cflt(1.6);
    key->channel("sizeY") = cflt(1.6);
    key->channel("color") = ccolor({1.0, 0.97, 0.9});
    key->channel("intensity") = cflt(6.0);
  }

  if (with_glass) {
    auto& sphere = s.add(4, "Sphere", "orb");
    sphere.channel("center") = ccolor({0.0, 1.0, 0.0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("glass");

    auto& mat = s.add(5, "Material", "glass");
    mat.channel("model") = cstr("Specular");
    mat.channel("albedo") = ccolor({0.02, 0.02, 0.02});
    mat.channel("roughness") = cflt(0.02);
    mat.channel("ior") = cflt(1.5);
    mat.channel("transmission") = cflt(1.0);
    mat.channel("transmissionColor") = ccolor({0.97, 0.99, 1.0});
    mat.channel("transmissionDepth") = cflt(2.0);
    if (abbe > 0.0) {
      mat.channel("dispersionMode") = cstr("Abbe");
      mat.channel("dispersion") = cflt(abbe);
    }
  }

  if (with_floor) {
    auto& floor_mat = s.add(7, "Material", "floorMat");
    floor_mat.channel("model") = cstr("Diffuse");
    floor_mat.channel("albedo") = ccolor({0.55, 0.55, 0.58});
    floor_mat.channel("roughness") = cflt(0.0);

    auto& floor = s.add(6, "Plane", "floor");
    floor.channel("y") = cflt(0.0);
    floor.channel("material") = cstr("floorMat");
  }

  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
  return s;
}

// OV3.5b white furnace (docs/design/36 §9). The environment is the only
// emitter and is uniform over the sphere (`skyColor == groundColor`), the glass
// is non-dispersive and transmits without absorption, and the floor is a white
// Lambert receiver. In expectation every pixel is the environment radiance
// (0.5), whether or not the caustic map runs: the map may only replace the
// environment transport it suppressed, never add to it.
inline Scene caustic_furnace_scene(bool with_glass = true) {
  using namespace detail;
  Scene s;
  // The glass sphere needs several delta bounces before the path reaches the
  // environment; the default maxDepth of 2 would leave the sphere black and
  // make the white-furnace gate measure a truncated path, not lost energy.
  auto& kernel = s.add(3, "KernelSettings", "kernelSettings");
  kernel.channel("maxDepth") = cint(8);

  auto& cam = s.add(1, "Camera", "camera");
  cam.channel("position") = ccolor({0.0, 1.8, 4.6});
  cam.channel("target") = ccolor({0.0, 0.35, 0.0});
  cam.channel("fov") = cflt(40.0);

  auto& sky = s.add(2, "SkyLight", "sky");
  sky.channel("skyColor") = ccolor({0.5, 0.5, 0.5});
  sky.channel("groundColor") = ccolor({0.5, 0.5, 0.5});
  sky.channel("intensity") = cflt(1.0);

  if (with_glass) {
    auto& sphere = s.add(4, "Sphere", "orb");
    sphere.channel("center") = ccolor({0.0, 1.0, 0.0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("glass");

    auto& mat = s.add(5, "Material", "glass");
    mat.channel("model") = cstr("Specular");
    mat.channel("albedo") = ccolor({0.0, 0.0, 0.0});
    mat.channel("roughness") = cflt(0.0);
    mat.channel("ior") = cflt(1.5);
    mat.channel("transmission") = cflt(1.0);
    mat.channel("transmissionColor") = ccolor({1.0, 1.0, 1.0});
    mat.channel("transmissionDepth") = cflt(1000.0);
  }

  auto& floor_mat = s.add(7, "Material", "floorMat");
  floor_mat.channel("model") = cstr("Diffuse");
  floor_mat.channel("albedo") = ccolor({1.0, 1.0, 1.0});
  floor_mat.channel("roughness") = cflt(0.0);

  auto& floor = s.add(6, "Plane", "floor");
  floor.channel("y") = cflt(0.0);
  floor.channel("material") = cstr("floorMat");

  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
  return s;
}

// OV3.5b direct-only control: the caustic lab with the environment turned off,
// so the analytic area light is the only emitter. The map must run without
// environment photons and the beauty pass must keep its environment gather
// live (there is nothing to suppress, and a later diffuse -> glass -> sky path
// would lose light if `has_environment` were guessed from the plan).
inline Scene caustic_direct_scene(bool with_glass = true) {
  using namespace detail;
  Scene s = caustic_lab_scene(with_glass);
  auto& sky = s.add(8, "SkyLight", "blackSky");
  sky.channel("skyColor") = ccolor({0.0, 0.0, 0.0});
  sky.channel("groundColor") = ccolor({0.0, 0.0, 0.0});
  sky.channel("intensity") = cflt(1.0);
  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
  return s;
}

// Fixed-spp convergence measures the stream at a known budget, so the
// adaptive gate must be off. The demo builder opts in (it is the app showcase),
// and leaving it on would make every checkpoint stop at roughly the same
// count, turning the curve into a difference between two early-stopped images
// (docs/design/22 §3.6 keeps adaptive on a separate gate).
inline Scene fixed_sampling(Scene scene) {
  if (Item* kernel = scene.find_first("KernelSettings")) {
    if (Channel* adaptive = const_cast<Channel*>(kernel->find("adaptive")))
      adaptive->b = false;
  }
  return scene;
}

// Analytic sphere + plane + sun/sky. Fastest curve; catches gross sampling
// errors before the more expensive scenes.
inline Scene demo_scene() { return fixed_sampling(make_demo_scene()); }

// Metal sphere + textured floor: BSDF tails and texture evaluation, and the
// noisiest of the three CI scenes.
inline Scene material_scene() { return make_material_scene(); }

}  // namespace quality_scenes
