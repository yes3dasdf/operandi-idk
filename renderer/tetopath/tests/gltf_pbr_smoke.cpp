// tetopath — glTF metallic/roughness material mapping gate (merge slice P6,
// docs/design/90-tetorender-merge.md M7, phase.md P6).
//
// Pins two things: the loader reads `materials[].pbrMetallicRoughness` with the
// glTF 2.0 defaults and names per-face slots, and the mapping onto
// PlanMaterial is the shared integrator's fields (dielectric F0 0.04, metalness
// blend, sRGB UV base-colour texture, constant alpha test). It never renders
// and never touches Metal.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/gltf.h"
#include "tetopath/material.h"

using namespace tetopath;

namespace {

int checks = 0;
void ok(bool condition, const std::string& what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what.c_str());
    std::exit(1);
  }
}

bool near(double a, double b, double eps = 1e-12) {
  return std::fabs(a - b) <= eps;
}

void write_text(const std::string& path, const std::string& text) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    std::printf("FAIL: cannot write %s\n", path.c_str());
    std::exit(1);
  }
  std::fwrite(text.data(), 1, text.size(), f);
  std::fclose(f);
}

void write_binary(const std::string& path, const void* data, size_t size) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    std::printf("FAIL: cannot write %s\n", path.c_str());
    std::exit(1);
  }
  std::fwrite(data, 1, size, f);
  std::fclose(f);
}

bool contains(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

// One triangle (3 float positions + 3 uint16 indices) shared by both
// primitives. The file exercises every intake default:
//   0 BrushedMetal — metal, texture, doubleSided
//   1 MaskedPlastic — dielectric, alphaMode MASK
//   2 (unnamed)     — no pbrMetallicRoughness block at all
//   3 BlendedGlass  — alphaMode BLEND (refused by the mapping)
//   4 MaskedTex     — alphaMode MASK + texture (refused by the mapping)
void write_fixture() {
  const float positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  const unsigned short indices[3] = {0, 1, 2};
  std::vector<unsigned char> bin;
  const auto append = [&](const void* data, size_t size) {
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    bin.insert(bin.end(), bytes, bytes + size);
  };
  append(positions, sizeof positions);
  append(indices, sizeof indices);
  write_binary("build/gltf_pbr.bin", bin.data(), bin.size());

  write_text(
      "build/gltf_pbr.gltf",
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"buffers\":[{\"uri\":\"gltf_pbr.bin\",\"byteLength\":42}],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":6}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,"
      "\"type\":\"VEC3\"},"
      "{\"bufferView\":1,\"componentType\":5123,\"count\":3,"
      "\"type\":\"SCALAR\"}],"
      "\"images\":[{\"uri\":\"textures/base.png\"}],"
      "\"textures\":[{\"source\":0}],"
      "\"materials\":["
      "{\"name\":\"BrushedMetal\",\"doubleSided\":true,"
      "\"pbrMetallicRoughness\":{"
      "\"baseColorFactor\":[0.9,0.2,0.1,1.0],"
      "\"metallicFactor\":1.0,\"roughnessFactor\":0.25,"
      "\"baseColorTexture\":{\"index\":0}}},"
      "{\"name\":\"MaskedPlastic\",\"alphaMode\":\"MASK\","
      "\"alphaCutoff\":0.4,"
      "\"pbrMetallicRoughness\":{"
      "\"baseColorFactor\":[0.2,0.4,0.8,0.75],"
      "\"metallicFactor\":0.0,\"roughnessFactor\":0.6}},"
      "{\"pbrMetallicRoughness\":{}},"
      "{\"name\":\"BlendedGlass\",\"alphaMode\":\"BLEND\","
      "\"pbrMetallicRoughness\":{\"metallicFactor\":0.0}},"
      "{\"name\":\"MaskedTex\",\"alphaMode\":\"MASK\","
      "\"pbrMetallicRoughness\":{"
      "\"baseColorTexture\":{\"index\":0}}}"
      "],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0},\"indices\":1,\"material\":0},"
      "{\"attributes\":{\"POSITION\":0},\"indices\":1,\"material\":1}"
      "]}]\n}");
}

void check_intake() {
  std::vector<Mesh> meshes;
  std::vector<GltfPbrMaterial> materials;
  std::string err;
  ok(load_gltf("build/gltf_pbr.gltf", &meshes, &materials, &err),
     "glTF with materials loads: " + err);
  ok(materials.size() == 5, "five material rows in index order");
  ok(meshes.size() == 2 && meshes[0].tris.size() == 1 &&
         meshes[1].tris.size() == 1,
     "two single-triangle primitives");

  ok(materials[0].name == "BrushedMetal", "authored material keeps its name");
  ok(materials[2].name == "gltf_material_2",
     "an unnamed material gets an index name");
  ok(near(materials[0].base_color_factor.x, 0.9) &&
         near(materials[0].base_color_factor.y, 0.2) &&
         near(materials[0].base_color_factor.z, 0.1),
     "baseColorFactor is read as linear RGB");
  ok(near(materials[0].alpha, 1.0), "baseColorFactor alpha is read");
  ok(near(materials[1].alpha, 0.75), "factor alpha survives for MASK");
  ok(near(materials[0].metallic, 1.0) && near(materials[0].roughness, 0.25),
     "metallic/roughness factors are read");
  ok(near(materials[1].metallic, 0.0) && near(materials[1].roughness, 0.6),
     "dielectric factors are read");
  ok(materials[0].base_color_texture == "build/textures/base.png",
     "baseColorTexture resolves against the glTF directory (got '" +
         materials[0].base_color_texture + "')");
  ok(materials[2].base_color_texture.empty(), "no texture stays empty");
  ok(materials[1].alpha_mode == "MASK" && near(materials[1].alpha_cutoff, 0.4),
     "alphaMode MASK and alphaCutoff are read");
  ok(materials[0].double_sided, "doubleSided is recorded");
  ok(!materials[2].double_sided, "doubleSided defaults to false");

  // glTF defaults for a material with an empty pbrMetallicRoughness block.
  ok(materials[2].base_color_factor.x == 1.0 &&
         materials[2].base_color_factor.y == 1.0 &&
         materials[2].base_color_factor.z == 1.0,
     "base colour defaults to white");
  ok(materials[2].metallic == 1.0 && materials[2].roughness == 1.0,
     "metallic/roughness default to 1");
  ok(materials[2].alpha_mode == "OPAQUE" && near(materials[2].alpha_cutoff, 0.5),
     "alphaMode defaults to OPAQUE with cutoff 0.5");

  // The per-face name table mirrors glTF material order so the existing
  // name -> scene slot resolution in the plan can bind the slots.
  for (const Mesh& mesh : meshes) {
    ok(mesh.material_names.size() == materials.size(),
       "every mesh carries the full name table");
    ok(mesh.material_names[0] == "BrushedMetal" &&
           mesh.material_names[4] == "MaskedTex",
       "name table matches glTF index order");
  }
  ok(meshes[0].tri_material.size() == 1 && meshes[0].tri_material[0] == 0,
     "first primitive faces select material 0");
  ok(meshes[1].tri_material.size() == 1 && meshes[1].tri_material[0] == 1,
     "second primitive faces select material 1");

  // The geometry-only overload discards the values but keeps the names, so a
  // caller that only wanted meshes is not forced onto the extended form.
  std::vector<Mesh> geometry_only;
  std::string geo_err;
  ok(load_gltf("build/gltf_pbr.gltf", &geometry_only, &geo_err),
     "geometry-only overload still loads");
  ok(geometry_only.size() == 2 && !geometry_only[0].material_names.empty(),
     "geometry-only overload keeps the per-face names");
}

void check_mapping() {
  std::vector<Mesh> meshes;
  std::vector<GltfPbrMaterial> materials;
  std::string err;
  ok(load_gltf("build/gltf_pbr.gltf", &meshes, &materials, &err),
     "fixture loads for mapping");

  // Metal with a base-colour texture.
  PlanMaterial metal;
  ok(plan_material_from_gltf_pbr(materials[0], &metal, &err),
     "metallic material maps: " + err);
  ok(metal.model == kMaterialSpecular,
     "glTF metallic/roughness uses the specular model");
  ok(near(metal.specular, 0.04), "dielectric F0 is glTF's 0.04");
  ok(near(metal.albedo.x, 0.9) && near(metal.albedo.y, 0.2) &&
         near(metal.albedo.z, 0.1),
     "base colour maps to albedo");
  ok(near(metal.metalness, 1.0), "metallicFactor maps to metalness");
  ok(near(metal.roughness, 0.25), "roughnessFactor maps to roughness");
  ok(metal.texture.kind == kTextureImage &&
         metal.texture.image_path == "build/textures/base.png" &&
         metal.texture.projection == kProjectionUV && metal.texture.uv_set == 1 &&
         metal.texture.color_space == kColorSpaceSRGB,
     "base colour texture maps to an sRGB UV image");
  ok(near(metal.opacity, 1.0) && near(metal.opacity_threshold, 0.5),
     "OPAQUE ignores factor alpha");
  ok(near(metal.sheen, 0.0) && near(metal.emission_weight, 0.0),
     "unowned plan fields stay at their defaults");

  // Masked dielectric without a texture: constant alpha test.
  PlanMaterial masked;
  ok(plan_material_from_gltf_pbr(materials[1], &masked, &err),
     "masked material maps: " + err);
  ok(near(masked.metalness, 0.0) && near(masked.roughness, 0.6),
     "dielectric factors map");
  ok(masked.texture.kind == kTextureNone, "no texture stays untextured");
  ok(near(masked.opacity, 0.75), "MASK factor alpha becomes coverage");
  ok(near(masked.opacity_threshold, 0.4), "alphaCutoff becomes the threshold");

  // Empty pbr block: glTF defaults survive the mapping.
  PlanMaterial plain;
  ok(plan_material_from_gltf_pbr(materials[2], &plain, &err),
     "default material maps");
  ok(near(plain.albedo.x, 1.0) && near(plain.albedo.y, 1.0) &&
         near(plain.albedo.z, 1.0),
     "default base colour is white");
  ok(near(plain.metalness, 1.0) && near(plain.roughness, 1.0),
     "default metallic/roughness are 1");

  // Named refusals, with no partial write.
  PlanMaterial untouched;
  err.clear();
  ok(!plan_material_from_gltf_pbr(materials[3], &untouched, &err),
     "alphaMode BLEND is refused");
  ok(contains(err, "BLEND"), "BLEND refusal names the mode (got '" + err + "')");
  ok(near(untouched.albedo.x, 0.8) && untouched.model == kMaterialDiffuse &&
         near(untouched.metalness, 0.0),
     "a refusal leaves the destination untouched");

  err.clear();
  ok(!plan_material_from_gltf_pbr(materials[4], &untouched, &err),
     "MASK with a texture is refused");
  ok(contains(err, "per-texel alpha"),
     "MASK+texture refusal names the gap (got '" + err + "')");

  GltfPbrMaterial embedded;
  embedded.name = "Embedded";
  embedded.base_color_texture = "data:image/png;base64,AAAA";
  err.clear();
  ok(!plan_material_from_gltf_pbr(embedded, &untouched, &err),
     "a data: URI image is refused");
  ok(contains(err, "data: URI"), "data: refusal names the reason");

  GltfPbrMaterial unknown_mode;
  unknown_mode.name = "Spin";
  unknown_mode.alpha_mode = "SPIN";
  err.clear();
  ok(!plan_material_from_gltf_pbr(unknown_mode, &untouched, &err),
     "an unknown alphaMode is refused");
  ok(contains(err, "SPIN"), "unknown-mode refusal echoes the value");

  ok(!plan_material_from_gltf_pbr(materials[0], nullptr, &err),
     "a null destination is refused");

  // glTF factors are clamped, not trusted.
  GltfPbrMaterial wild;
  wild.metallic = 2.5;
  wild.roughness = -1.0;
  wild.base_color_factor = Vec3{2.0, -0.5, 0.5};
  PlanMaterial clamped;
  ok(plan_material_from_gltf_pbr(wild, &clamped, &err), "wild factors map");
  ok(near(clamped.metalness, 1.0) && near(clamped.roughness, 0.0),
     "metallic/roughness are clamped to [0, 1]");
  ok(near(clamped.albedo.x, 1.0) && near(clamped.albedo.y, 0.0) &&
         near(clamped.albedo.z, 0.5),
     "base colour is clamped to [0, 1]");
}

}  // namespace

int main() {
  write_fixture();
  check_intake();
  check_mapping();
  std::printf("gltf_pbr_smoke: %d checks\n", checks);
  return 0;
}
