// tetopath — minimal glTF 2.0 pass-through geometry loader (positions, normals,
// triangle indices). Embedded data-URI buffers and sibling .bin files only —
// that is the pass-through contract (no texture/animation skel decode).
//
// P6 (docs/design/90-tetorender-merge.md M7, phase.md P6) adds the material
// *intake*: the same parse that names per-face slots also reads
// `materials[].pbrMetallicRoughness`, and `plan_material_from_gltf_pbr` maps
// that record onto the plan material the shared GGX integrator already
// consumes. No second integrator, BRDF table or shader is ported.
#pragma once
#include <string>
#include <vector>

#include "tetopath/mesh.h"
#include "tetopath/vec.h"

namespace tetopath {

struct PlanMaterial;

// One glTF 2.0 metallic/roughness material. Fields use the glTF defaults when
// the material omits them: base colour white, metallic 1, roughness 1,
// alphaMode OPAQUE, alphaCutoff 0.5. `base_color_texture` is a file path
// resolved against the glTF's directory; a `bufferView`-only image is left
// empty and a `data:` URI is carried as authored, so the plan mapping can
// refuse it by name instead of silently dropping the texture.
struct GltfPbrMaterial {
  std::string name;                 // authored name, or "gltf_material_<i>"
  Vec3 base_color_factor{1, 1, 1};  // linear RGB from baseColorFactor
  double alpha = 1.0;               // baseColorFactor alpha (0..1)
  double metallic = 1.0;            // metallicFactor
  double roughness = 1.0;           // roughnessFactor
  std::string base_color_texture;   // file path, empty when absent
  std::string alpha_mode = "OPAQUE";  // OPAQUE | MASK | BLEND
  double alpha_cutoff = 0.5;        // alphaCutoff (MASK only)
  bool double_sided = false;        // recorded; PlanMaterial has no cull field
};

// Load a .gltf or .glb into meshes. Returns false on unsupported content with
// an honest reason in *err (honesty contract — no silent shape materializing).
// The three-argument form keeps the geometry-only contract; it still names
// per-face slots when the file declares materials, but discards their values.
bool load_gltf(const std::string& path, std::vector<Mesh>* out, std::string* err);

// Extended form: also returns the file's metallic/roughness material table, in
// glTF index order. Meshes keep `material_names` so the existing per-face
// name -> scene material slot resolution can bind them; the values travel in
// `materials` and are consumed by `plan_material_from_gltf_pbr`.
bool load_gltf(const std::string& path, std::vector<Mesh>* out,
               std::vector<GltfPbrMaterial>* materials, std::string* err);

// Map a glTF metallic/roughness record onto a PlanMaterial. This is a value
// mapping, not an integrator: it writes `model = kMaterialSpecular`,
// `metalness`, `roughness`, `specular = 0.04` (glTF's dielectric F0), `albedo`,
// the base-colour image texture and the constant-alpha test, and leaves every
// other field at the caller's default (pass a default-constructed
// PlanMaterial).
//
// Refused by name, because the opaque/alpha-tested plan cannot represent them:
//   - alphaMode BLEND (no blended transparency in the shared BRDF);
//   - alphaMode MASK combined with a base-colour texture (per-texel alpha is
//     not carried by the constant `opacity`/`opacity_threshold` slice);
//   - a `data:` URI base-colour image (there is no file path to load);
//   - an unknown alphaMode.
// `double_sided` is recorded on the record but has no PlanMaterial field; the
// mapping does not invent one.
bool plan_material_from_gltf_pbr(const GltfPbrMaterial& source,
                                 PlanMaterial* out, std::string* err);

}  // namespace tetopath
