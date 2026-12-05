// tetopath — glTF metallic/roughness -> PlanMaterial mapping (merge slice P6,
// docs/design/90-tetorender-merge.md M7).
//
// The superseded reference renderer carried its own `PBRMaterial`,
// `pbrEvaluate` and Metal integrator. tetopath already has the richer shared
// GGX dielectric/metal BRDF (`sun_brdf`), so this slice ports only the value
// mapping: glTF's `pbrMetallicRoughness` record becomes the plan fields the
// existing integrator reads. No second BRDF, material table or shader is
// added, and every channel the plan cannot represent is a named refusal.
#include "tetopath/gltf.h"

#include <algorithm>
#include <string>

#include "tetopath/material.h"

namespace tetopath {
namespace {

double clamp01(double value) {
  return std::max(0.0, std::min(1.0, value));
}

bool refuse(std::string* err, const std::string& material,
            const std::string& reason) {
  if (err) *err = "glTF material '" + material + "': " + reason;
  return false;
}

}  // namespace

bool plan_material_from_gltf_pbr(const GltfPbrMaterial& source,
                                 PlanMaterial* out, std::string* err) {
  if (out == nullptr) {
    if (err) *err = "glTF material mapping needs a destination PlanMaterial";
    return false;
  }
  const std::string name = source.name.empty() ? "<unnamed>" : source.name;

  // Validate every unrepresentable channel before writing, so a refusal never
  // leaves a half-mapped material behind.
  if (source.alpha_mode == "BLEND") {
    return refuse(err, name,
                  "alphaMode BLEND has no equivalent in the opaque/"
                  "alpha-tested plan");
  }
  if (source.alpha_mode != "OPAQUE" && source.alpha_mode != "MASK") {
    return refuse(err, name, "unknown alphaMode '" + source.alpha_mode + "'");
  }
  if (source.alpha_mode == "MASK" && !source.base_color_texture.empty()) {
    return refuse(err, name,
                  "alphaMode MASK with a base-colour texture needs per-texel "
                  "alpha, which the constant opacity slice does not carry");
  }
  if (!source.base_color_texture.empty() &&
      source.base_color_texture.rfind("data:", 0) == 0) {
    return refuse(err, name,
                  "base-colour image is a data: URI with no file path");
  }

  // glTF's metallic/roughness model is exactly the blend the shared BRDF
  // already evaluates: dielectric F0 = 0.04 mixed toward the albedo by
  // `metalness`, with the diffuse lobe scaled by (1 - metalness).
  out->model = kMaterialSpecular;
  out->specular = 0.04;
  out->albedo = Vec3{clamp01(source.base_color_factor.x),
                     clamp01(source.base_color_factor.y),
                     clamp01(source.base_color_factor.z)};
  out->metalness = clamp01(source.metallic);
  out->roughness = clamp01(source.roughness);

  if (!source.base_color_texture.empty()) {
    // glTF base colour is sRGB-encoded and sampled with the mesh's UV set 0,
    // which is tetopath's UV set 1.
    out->texture.kind = kTextureImage;
    out->texture.image_path = source.base_color_texture;
    out->texture.projection = kProjectionUV;
    out->texture.uv_set = 1;
    out->texture.color_space = kColorSpaceSRGB;
  }

  // OPAQUE ignores the factor alpha (glTF 2.0). MASK is a constant-alpha test
  // here: the plan drops geometry whose coverage falls below the cutoff.
  // `double_sided` has no PlanMaterial field and is not invented.
  out->opacity = source.alpha_mode == "MASK" ? clamp01(source.alpha) : 1.0;
  out->opacity_threshold =
      source.alpha_mode == "MASK" ? clamp01(source.alpha_cutoff) : 0.5;
  return true;
}

}  // namespace tetopath
