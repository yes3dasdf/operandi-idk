// tetopath — MaterialX import gate: surface-family mapping, constant folding,
// textures/UV transforms, emission/bump detail channels, report honesty,
// strict-catalog validation, and plan resolution.
// Contract: docs/design/33-materialx-import.md
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "tetopath/library.h"
#include "tetopath/material.h"
#include "tetopath/materialx.h"
#include "tetopath/scene.h"

using namespace tetopath;

namespace {

int checks = 0;
void ok(bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

const Item* item(const LibraryEntry& entry, const std::string& type) {
  for (const Item& candidate : entry.items)
    if (candidate.type == type) return &candidate;
  return nullptr;
}

const Link* link_into(const LibraryEntry& entry, uint64_t id,
                      const std::string& channel) {
  for (const Link& link : entry.links)
    if (link.to.id == id && link.to.ch == channel) return &link;
  return nullptr;
}

double float_channel(const Item& item, const std::string& name, double def) {
  const Channel* channel = item.find(name);
  if (!channel || channel->type != Channel::kFloat) return def;
  return channel->f;
}

Vec3 color_channel(const Item& item, const std::string& name, const Vec3& def) {
  const Channel* channel = item.find(name);
  if (!channel || channel->type != Channel::kColor) return def;
  return channel->v;
}

std::string string_channel(const Item& item, const std::string& name,
                           const std::string& def) {
  const Channel* channel = item.find(name);
  if (!channel || channel->type != Channel::kString) return def;
  return channel->s;
}

bool report_has(const std::vector<LibraryNote>& notes, const std::string& feature) {
  for (const LibraryNote& note : notes)
    if (note.feature.find(feature) != std::string::npos) return true;
  return false;
}

}  // namespace

int main() {
  MaterialLibrary library;
  std::string err;
  ok(import_materialx_file("tests/fixtures/materialx_import.mtlx", &library, &err),
     "the MaterialX fixture imports");
  ok(library.entries.size() == 4, "every material node becomes one entry");
  ok(library.sources.size() == 1 &&
         library.sources[0].importer == kMaterialXImporter,
     "the importer records its source identity");

  const LibraryEntry* steel = library.find("materialx_import/Steel");
  ok(steel != nullptr, "Steel entry has a stable id");
  if (steel) {
    ok(!steel->icon.empty() &&
           steel->icon.find("tests/fixtures/icons/steel.png") !=
               std::string::npos,
       "a document icon resolves against the .mtlx directory");
    const Item* material = item(*steel, "Material");
    ok(material != nullptr, "Steel has a Material root");
    if (material) {
      ok(string_channel(*material, "model", "") == "Metal",
         "metalness 1 selects the Metal model");
      const Vec3 albedo = color_channel(*material, "albedo", {});
      ok(std::fabs(albedo.x - 0.62) < 1e-9 &&
             std::fabs(albedo.y - 0.64) < 1e-9 &&
             std::fabs(albedo.z - 0.68) < 1e-9,
         "base_color maps to albedo");
      ok(std::fabs(float_channel(*material, "roughness", -1.0) - 0.25) < 1e-9,
         "specular_roughness maps to roughness");
      ok(std::fabs(float_channel(*material, "specular", -1.0) - 0.04) < 1e-9,
         "specular weight becomes dielectric F0 at IOR 1.5");
      ok(std::fabs(float_channel(*material, "ior", -1.0) - 1.5) < 1e-9,
         "specular_IOR maps to ior");
    }
  }

  const LibraryEntry* painted = library.find("materialx_import/Painted");
  ok(painted != nullptr, "Painted entry imports");
  if (painted) {
    const Item* material = item(*painted, "Material");
    ok(material != nullptr, "Painted has a Material root");
    const Link* base_link =
        material ? link_into(*painted, material->id, "albedo") : nullptr;
    ok(base_link != nullptr, "base_color image links to albedo");
    const Item* base_tex =
        base_link ? [&]() -> const Item* {
          for (const Item& candidate : painted->items)
            if (candidate.id == base_link->from.id) return &candidate;
          return nullptr;
        }()
                  : nullptr;
    ok(base_tex && base_tex->type == "TexImage",
       "the linked base texture is a TexImage");
    if (base_tex) {
      const std::string file = string_channel(*base_tex, "file", "");
      ok(file.find("tests/fixtures/textures/paint_base.png") != std::string::npos,
         "relative image paths resolve against the .mtlx document");
      ok(string_channel(*base_tex, "colorSpace", "") == "sRGB",
         "colour image keeps its srgb_texture colorspace");
    }
    const Link* rough_link =
        material ? link_into(*painted, material->id, "roughness") : nullptr;
    ok(rough_link != nullptr, "roughness image links to roughness");
    const Link* normal_link =
        material ? link_into(*painted, material->id, "normal") : nullptr;
    ok(normal_link != nullptr, "normalmap image links to normal");
    if (material) {
      ok(std::fabs(float_channel(*material, "normalScale", 0.0) - 0.75) < 1e-9,
         "normalmap scale maps to normalScale");
    }
    if (material) {
      ok(std::fabs(float_channel(*material, "emissionWeight", -1.0) - 0.4) <
             1e-9,
         "constant standard-surface emission maps to emissionWeight");
      const Vec3 emission = color_channel(*material, "emissionColor", {});
      ok(std::fabs(emission.x - 1.0) < 1e-9 &&
             std::fabs(emission.y - 1.0) < 1e-9 &&
             std::fabs(emission.z - 1.0) < 1e-9,
         "the default emission colour maps to white");
    }
    ok(!report_has(painted->unsupported, "emission"),
       "a folded emission graph is not reported as unsupported");
    ok(!painted->unresolved_assets.empty(),
       "missing texture files are recorded as unresolved assets");
  }

  const LibraryEntry* glass = library.find("materialx_import/Glass");
  ok(glass != nullptr, "Glass entry imports");
  if (glass) {
    const Item* material = item(*glass, "Material");
    ok(material != nullptr, "Glass has a Material root");
    if (material) {
      ok(string_channel(*material, "model", "") == "Specular",
         "transmission selects the Specular model");
      ok(std::fabs(float_channel(*material, "transmission", -1.0) - 0.9) < 1e-9,
         "transmission passes through");
      ok(std::fabs(float_channel(*material, "transmissionDepth", -1.0) - 2.5) <
             1e-9,
         "transmission_depth passes through");
      const Vec3 tint = color_channel(*material, "transmissionColor", {});
      ok(std::fabs(tint.x - 0.8) < 1e-9 && std::fabs(tint.y - 0.95) < 1e-9,
         "transmission_color becomes the Beer target");
      ok(std::fabs(float_channel(*material, "roughness", -1.0) - 0.05) < 1e-9,
         "glass keeps its low roughness");
    }
  }

  const LibraryEntry* unknown = library.find("materialx_import/UnknownShader");
  ok(unknown != nullptr, "unsupported surface shaders are not dropped");
  if (unknown) {
    ok(unknown->icon.empty(),
       "a missing icon leaves the entry on the rendered-preview fallback");
    bool icon_reported = false;
    for (const LibraryNote& note : unknown->unresolved_assets)
      if (note.reason.find("icons/missing.png") != std::string::npos)
        icon_reported = true;
    ok(icon_reported, "a missing icon is reported as an unresolved asset");
    const Item* material = item(*unknown, "Material");
    ok(material && string_channel(*material, "model", "") == "Diffuse",
       "unsupported shader receives a neutral diffuse fallback");
    ok(report_has(unknown->unsupported, "surfaceshader"),
       "unsupported shader is named in the report");
  }

  MaterialLibrary surfaces;
  ok(import_materialx_file("tests/fixtures/materialx_surfaces.mtlx", &surfaces,
                           &err),
     "the surface-family fixture imports");
  ok(surfaces.entries.size() == 12,
     "every surface-family fixture material becomes one entry");

  const LibraryEntry* folded = surfaces.find("materialx_surfaces/Folded");
  ok(folded != nullptr, "constant graphs fold into an entry");
  if (folded) {
    const Item* material = item(*folded, "Material");
    if (material) {
      const Vec3 albedo = color_channel(*material, "albedo", {});
      ok(std::fabs(albedo.x - 0.8) < 1e-9 &&
             std::fabs(albedo.y - 0.4) < 1e-9 &&
             std::fabs(albedo.z - 0.2) < 1e-9,
         "constant colour arithmetic folds through nodegraph outputs");
      ok(std::fabs(float_channel(*material, "roughness", -1.0) - 0.2) < 1e-9,
         "constant scalar arithmetic folds through nodegraph outputs");
      ok(string_channel(*material, "model", "") == "Metal",
         "folded metalness selects the Metal model");
      ok(string_channel(*material, "diffuseModel", "") == "OrenNayar",
         "diffuse_roughness selects the OrenNayar model");
      ok(std::fabs(float_channel(*material, "diffuseRoughness", -1.0) - 0.35) <
             1e-9,
         "diffuse_roughness carries its magnitude, not just the model");
    }
  }

  const LibraryEntry* unfolded = surfaces.find("materialx_surfaces/Unfolded");
  ok(unfolded != nullptr, "a scalar channel connected to an image still imports");
  if (unfolded) {
    const Item* material = item(*unfolded, "Material");
    ok(material && string_channel(*material, "model", "") == "Diffuse",
       "an unsupported scalar texture leaves the channel default");
    ok(report_has(unfolded->unsupported, "standard_surface.metalness"),
       "an unrepresentable scalar connection is reported");
  }

  const LibraryEntry* picked = surfaces.find("materialx_surfaces/Picked");
  ok(picked != nullptr, "a constant mix keeps its image texture");
  if (picked) {
    const Item* material = item(*picked, "Material");
    const Link* albedo_link =
        material ? link_into(*picked, material->id, "albedo") : nullptr;
    ok(albedo_link != nullptr,
       "the image selected by a constant mix links to albedo");
    if (albedo_link) {
      const Item* texture = nullptr;
      for (const Item& candidate : picked->items)
        if (candidate.id == albedo_link->from.id) texture = &candidate;
      ok(texture && string_channel(*texture, "file", "").find(
                         "tests/fixtures/textures/a.png") != std::string::npos,
         "mix factor 1 selects the fg image");
    }
  }

  const LibraryEntry* tiled = surfaces.find("materialx_surfaces/Tiled");
  ok(tiled != nullptr, "tiledimage imports as a texture");
  if (tiled) {
    const Item* material = item(*tiled, "Material");
    const Link* albedo_link =
        material ? link_into(*tiled, material->id, "albedo") : nullptr;
    ok(albedo_link != nullptr, "tiledimage links to albedo");
    if (albedo_link) {
      const Item* texture = nullptr;
      for (const Item& candidate : tiled->items)
        if (candidate.id == albedo_link->from.id) texture = &candidate;
      ok(texture && string_channel(*texture, "file", "").find(
                           "tests/fixtures/assets/textures/tiled.png") !=
                           std::string::npos,
         "tiledimage resolves its file and fileprefix");
      if (texture) {
        const Vec3 scale = color_channel(*texture, "scale", {});
        const Vec3 offset = color_channel(*texture, "offset", {});
        ok(std::fabs(scale.x - 2.0) < 1e-9 &&
               std::fabs(scale.y - 3.0) < 1e-9,
           "uvtiling maps to texture scale");
        ok(std::fabs(offset.x + 0.1) < 1e-9 &&
               std::fabs(offset.y + 0.2) < 1e-9,
           "uvoffset maps to a negative texture offset");
      }
    }
  }

  auto linked_texture = [](const LibraryEntry& entry,
                           const char* channel) -> const Item* {
    const Item* material = item(entry, "Material");
    const Link* link = material ? link_into(entry, material->id, channel) : nullptr;
    if (!link) return nullptr;
    for (const Item& candidate : entry.items)
      if (candidate.id == link->from.id) return &candidate;
    return nullptr;
  };

  const LibraryEntry* rotated = surfaces.find("materialx_surfaces/Rotated");
  ok(rotated != nullptr, "a rotate2d UV chain imports");
  if (const Item* texture = rotated ? linked_texture(*rotated, "albedo") : nullptr) {
    const Vec3 rotation = color_channel(*texture, "rotation", {});
    ok(std::fabs(rotation.z + 90.0) < 1e-9,
       "rotate2d maps to the inverse native texture rotation");
  }

  const LibraryEntry* placed = surfaces.find("materialx_surfaces/Placed");
  ok(placed != nullptr, "a pivot-free place2d UV chain imports");
  if (const Item* texture = placed ? linked_texture(*placed, "albedo") : nullptr) {
    const Vec3 scale = color_channel(*texture, "scale", {});
    const Vec3 offset = color_channel(*texture, "offset", {});
    const Vec3 rotation = color_channel(*texture, "rotation", {});
    ok(std::fabs(scale.x - 0.5) < 1e-9 &&
           std::fabs(scale.y - 0.25) < 1e-9,
       "place2d scale becomes the reciprocal native texture scale");
    ok(std::fabs(rotation.z + 30.0) < 1e-9,
       "place2d rotation maps to the inverse native texture rotation");
    ok(std::fabs(offset.x + 0.1) < 1e-9 &&
           std::fabs(offset.y + 0.2) < 1e-9,
       "place2d offset maps to a negative native texture offset");
  }

  const LibraryEntry* offset = surfaces.find("materialx_surfaces/Offset");
  ok(offset != nullptr, "a UV scale and add chain imports");
  if (const Item* texture = offset ? linked_texture(*offset, "albedo") : nullptr) {
    const Vec3 scale = color_channel(*texture, "scale", {});
    const Vec3 offset_value = color_channel(*texture, "offset", {});
    ok(std::fabs(scale.x - 2.0) < 1e-9 &&
           std::fabs(scale.y - 3.0) < 1e-9,
       "a constant UV multiply maps to texture scale");
    ok(std::fabs(offset_value.x - 0.1) < 1e-9 &&
           std::fabs(offset_value.y - 0.2) < 1e-9,
       "a constant UV add maps to texture offset");
  }

  const LibraryEntry* pivot =
      surfaces.find("materialx_surfaces/PivotPlace2d");
  ok(pivot != nullptr, "a pivoted place2d still imports its texture");
  if (const Item* texture = pivot ? linked_texture(*pivot, "albedo") : nullptr) {
    ok(!texture->find("scale") && !texture->find("rotation") &&
           !texture->find("offset"),
       "an unrepresentable place2d keeps the UV0 transform");
    ok(report_has(pivot->approximations, "image.uv"),
       "an unrepresentable place2d is reported");
  }

  const LibraryEntry* open = surfaces.find("materialx_surfaces/OpenPbrGlass");
  ok(open != nullptr, "open_pbr_surface imports");
  if (open) {
    const Item* material = item(*open, "Material");
    if (material) {
      ok(string_channel(*material, "model", "") == "Specular",
         "OpenPBR transmission selects Specular");
      ok(std::fabs(float_channel(*material, "transmission", -1.0) - 0.9) < 1e-9,
         "OpenPBR transmission_weight maps to transmission");
      ok(std::fabs(float_channel(*material, "ior", -1.0) - 1.6) < 1e-9,
         "OpenPBR specular_ior maps to ior");
      ok(std::fabs(float_channel(*material, "roughness", -1.0) - 0.3) < 1e-9,
         "OpenPBR specular_roughness maps to roughness");
      ok(std::fabs(float_channel(*material, "coat", -1.0) - 1.0) < 1e-9 &&
             std::fabs(float_channel(*material, "coatRoughness", -1.0) - 0.02) <
                 1e-9,
         "OpenPBR coat channels map");
      ok(string_channel(*material, "dispersionMode", "") == "Abbe" &&
             std::fabs(float_channel(*material, "dispersion", -1.0) - 45.0) <
                 1e-9 &&
             std::fabs(float_channel(*material, "dispersionScale", -1.0) -
                       0.5) < 1e-9,
         "OpenPBR Abbe dispersion maps to the native dispersion channels");
    }
  }

  const LibraryEntry* gltf =
      surfaces.find("materialx_surfaces/GltfCarPaint");
  ok(gltf != nullptr, "gltf_pbr imports");
  if (gltf) {
    const Item* material = item(*gltf, "Material");
    if (material) {
      ok(string_channel(*material, "model", "") == "Diffuse",
         "glTF without specular/transmission selects Diffuse");
      ok(std::fabs(float_channel(*material, "roughness", -1.0) - 0.4) < 1e-9,
         "glTF roughness maps");
      ok(std::fabs(float_channel(*material, "coat", -1.0) - 1.0) < 1e-9 &&
             std::fabs(float_channel(*material, "coatRoughness", -1.0) - 0.2) <
                 1e-9,
         "glTF clearcoat maps to coat");
      ok(std::fabs(float_channel(*material, "sheen", -1.0) - 0.7) < 1e-9,
         "glTF sheen weight is derived from sheen_color");
      const Vec3 sheen = color_channel(*material, "sheenColor", {});
      ok(std::fabs(sheen.x - 0.5) < 1e-9 &&
             std::fabs(sheen.y - 0.6) < 1e-9 &&
             std::fabs(sheen.z - 0.7) < 1e-9,
         "glTF sheen_color maps to sheenColor");
    }
  }

  const LibraryEntry* disney = surfaces.find("materialx_surfaces/DisneyGlass");
  ok(disney != nullptr, "disney_principled imports");
  if (disney) {
    const Item* material = item(*disney, "Material");
    if (material) {
      ok(string_channel(*material, "model", "") == "Specular",
         "Disney specTrans selects Specular");
      ok(std::fabs(float_channel(*material, "transmission", -1.0) - 1.0) < 1e-9,
         "Disney specTrans maps to transmission");
      ok(std::fabs(float_channel(*material, "ior", -1.0) - 1.52) < 1e-9,
         "Disney ior maps");
      ok(std::fabs(float_channel(*material, "sheen", -1.0) - 0.2) < 1e-9,
         "Disney sheen maps");
      ok(std::fabs(float_channel(*material, "coat", -1.0) - 1.0) < 1e-9 &&
             std::fabs(float_channel(*material, "coatRoughness", -1.0) - 0.1) <
                 1e-9,
         "Disney clearcoatGloss maps to 1 - coatRoughness");
    }
  }

  const LibraryEntry* usd = surfaces.find("materialx_surfaces/UsdPlastic");
  ok(usd != nullptr, "usd_preview_surface imports");
  if (usd) {
    const Item* material = item(*usd, "Material");
    if (material) {
      ok(string_channel(*material, "model", "") == "Specular",
         "UsdPreviewSurface specular workflow selects Specular");
      ok(std::fabs(float_channel(*material, "specular", -1.0) - 0.04) < 1e-9,
         "specularColor becomes dielectric F0 in the specular workflow");
      ok(std::fabs(float_channel(*material, "roughness", -1.0) - 0.3) < 1e-9,
         "UsdPreviewSurface roughness maps");
      ok(std::fabs(float_channel(*material, "coat", -1.0) - 0.5) < 1e-9 &&
             std::fabs(float_channel(*material, "coatRoughness", -1.0) - 0.15) <
                 1e-9,
         "UsdPreviewSurface clearcoat maps");
    }
  }

  MaterialLibrary details;
  ok(import_materialx_file("tests/fixtures/materialx_details.mtlx", &details,
                           &err),
     "the detail-channel fixture imports");
  ok(details.entries.size() == 9,
     "every detail-channel fixture material becomes one entry");

  const LibraryEntry* emissive = details.find("materialx_details/Emissive");
  ok(emissive != nullptr, "emission maps into an entry");
  if (emissive) {
    const Item* material = item(*emissive, "Material");
    if (material) {
      ok(std::fabs(float_channel(*material, "emissionWeight", -1.0) - 2.5) <
             1e-9,
         "standard-surface emission maps to emissionWeight");
      const Vec3 emission = color_channel(*material, "emissionColor", {});
      ok(std::fabs(emission.x - 1.0) < 1e-9 &&
             std::fabs(emission.y - 0.4) < 1e-9 &&
             std::fabs(emission.z - 0.1) < 1e-9,
         "standard-surface emission_color maps to emissionColor");
    }
    Scene scene;
    LibraryInstance instance;
    ok(instantiate_library_entry(&scene, *emissive, &instance, &err),
       "the emissive entry instantiates");
    const Item* root = scene.get(instance.root);
    PlanMaterial plan;
    ok(root && resolve_material(scene, *root, &plan, &err),
       "the emissive material resolves through the plan");
    ok(std::fabs(plan.emission_weight - 2.5) < 1e-9 &&
           std::fabs(plan.emission_color.y - 0.4) < 1e-9,
       "the plan retains the imported emission channels");
  }

  const LibraryEntry* bumped = details.find("materialx_details/Bumped");
  ok(bumped != nullptr, "a MaterialX bump graph imports");
  if (bumped) {
    const Item* material = item(*bumped, "Material");
    const Link* bump_link =
        material ? link_into(*bumped, material->id, "bump") : nullptr;
    ok(bump_link != nullptr, "the bump height image links to the bump channel");
    ok(material && !link_into(*bumped, material->id, "normal"),
       "a bump graph does not claim the tangent-space normal slot");
    if (material) {
      ok(std::fabs(float_channel(*material, "bumpHeight", -1.0) - 0.35) < 1e-9,
         "the MaterialX bump scale maps to bumpHeight");
    }
    if (bump_link) {
      const Item* texture = nullptr;
      for (const Item& candidate : bumped->items)
        if (candidate.id == bump_link->from.id) texture = &candidate;
      ok(texture && string_channel(*texture, "file", "").find(
                         "tests/fixtures/textures/height.png") !=
                         std::string::npos,
         "the bump height texture resolves against the document");
    }
  }

  const LibraryEntry* h2n = details.find("materialx_details/HeightToNormal");
  ok(h2n != nullptr, "a heighttonormal graph imports");
  if (h2n) {
    const Item* material = item(*h2n, "Material");
    const Link* bump_link =
        material ? link_into(*h2n, material->id, "bump") : nullptr;
    ok(bump_link != nullptr,
       "heighttonormal height links to the native bump channel");
    ok(material &&
           std::fabs(float_channel(*material, "bumpHeight", -1.0) - 0.5) < 1e-9,
       "heighttonormal scale maps to bumpHeight");
  }

  const LibraryEntry* emissive_texture =
      details.find("materialx_details/EmissiveTexture");
  ok(emissive_texture != nullptr, "texture emission still imports an entry");
  if (emissive_texture) {
    const Item* material = item(*emissive_texture, "Material");
    ok(material && !material->find("emissionWeight"),
       "texture emission keeps the native default instead of a white fallback");
    ok(report_has(emissive_texture->unsupported,
                  "standard_surface.emission_color"),
       "texture emission is reported as unsupported");
  }

  const LibraryEntry* open_emissive =
      details.find("materialx_details/OpenPbrEmissive");
  ok(open_emissive != nullptr, "OpenPBR emission imports");
  if (open_emissive) {
    const Item* material = item(*open_emissive, "Material");
    if (material) {
      ok(std::fabs(float_channel(*material, "emissionWeight", -1.0) - 4.0) <
             1e-9,
         "OpenPBR emission_luminance maps to emissionWeight");
      const Vec3 emission = color_channel(*material, "emissionColor", {});
      ok(std::fabs(emission.y - 0.8) < 1e-9,
         "OpenPBR emission_color maps to emissionColor");
    }
  }

  const LibraryEntry* gltf_emissive =
      details.find("materialx_details/GltfEmissive");
  ok(gltf_emissive != nullptr, "glTF emission imports");
  if (gltf_emissive) {
    const Item* material = item(*gltf_emissive, "Material");
    if (material) {
      ok(std::fabs(float_channel(*material, "emissionWeight", -1.0) - 3.0) <
             1e-9,
         "glTF emissive_strength maps to emissionWeight");
      const Vec3 emission = color_channel(*material, "emissionColor", {});
      ok(std::fabs(emission.x - 0.25) < 1e-9 &&
             std::fabs(emission.z - 0.75) < 1e-9,
         "glTF emissive maps to emissionColor");
    }
  }

  const LibraryEntry* usd_emissive =
      details.find("materialx_details/UsdEmissive");
  ok(usd_emissive != nullptr, "UsdPreviewSurface emission imports");
  if (usd_emissive) {
    const Item* material = item(*usd_emissive, "Material");
    if (material) {
      ok(std::fabs(float_channel(*material, "emissionWeight", -1.0) - 1.0) <
             1e-9,
         "a non-black UsdPreviewSurface emissiveColor emits at unit weight");
      const Vec3 emission = color_channel(*material, "emissionColor", {});
      ok(std::fabs(emission.x - 0.1) < 1e-9 &&
             std::fabs(emission.z - 0.3) < 1e-9,
         "UsdPreviewSurface emissiveColor maps to emissionColor");
    }
  }

  const LibraryEntry* displaced = details.find("materialx_details/Displaced");
  ok(displaced != nullptr, "a material displacement shader still imports");
  if (displaced) {
    const Item* material = item(*displaced, "Material");
    ok(material != nullptr &&
           std::fabs(color_channel(*material, "albedo", {}).y - 0.6) < 1e-9,
       "the displaced material keeps its surface channels");
    ok(material && !link_into(*displaced, material->id, "displacement"),
       "no native displacement link is invented for an image height field");
    ok(report_has(displaced->unsupported, "material.displacementshader"),
       "the material displacement slot is reported");
  }

  const LibraryEntry* back_surface =
      details.find("materialx_details/BackSurface");
  ok(back_surface != nullptr, "a back-surface shader still imports");
  if (back_surface) {
    const Item* material = item(*back_surface, "Material");
    ok(material != nullptr &&
           std::fabs(color_channel(*material, "albedo", {}).x - 0.4) < 1e-9,
       "the front surface of a two-sided material is imported");
    ok(report_has(back_surface->unsupported, "material.backsurfaceshader"),
       "the back-surface slot is reported instead of dropped");
  }

  // The importer validates through the strict catalog reader, so a direct
  // instantiation must work for a texture-free entry.
  if (glass) {
    Scene scene;
    LibraryInstance instance;
    ok(instantiate_library_entry(&scene, *glass, &instance, &err),
       "the imported Glass entry instantiates");
    const Item* root = scene.get(instance.root);
    ok(root != nullptr, "instancing produces a live Material");
    PlanMaterial plan;
    ok(root && resolve_material(scene, *root, &plan, &err),
       "the instantiated Glass material resolves through the plan");
    ok(std::fabs(plan.transmission - 0.9) < 1e-9 &&
           std::fabs(plan.ior - 1.45) < 1e-9,
       "plan channels retain the MaterialX values");
  }

  MaterialLibrary again;
  ok(again.parse_from_text(library.dump_to_text(), &err),
     "the imported catalog round-trips through the strict reader");
  ok(again.entries.size() == library.entries.size(),
     "round-trip keeps every entry");
  const LibraryEntry* again_steel = again.find("materialx_import/Steel");
  ok(again_steel && again_steel->icon == steel->icon,
     "round-trip keeps the imported icon path");

  MaterialLibrary untouched;
  untouched.sources.push_back({"keep", "keep", "keep"});
  std::string bad_error;
  ok(!import_materialx_text("<materialx version=\"1.39\"><broken>",
                            "broken.mtlx", &untouched, &bad_error),
     "malformed XML is rejected");
  ok(untouched.sources.size() == 1 && untouched.entries.empty(),
     "a failed import leaves the output catalog untouched");

  // The pinned MaterialX source tree ships the example library the app mirrors
  // under library/matx. The importer must accept every document, emit at least
  // one entry for each, and every entry must instantiate and resolve through
  // the plan. This is the real-library counterpart to the fixtures above.
  const std::filesystem::path examples_root =
      "third_party/MaterialX/resources/Materials/Examples";
  ok(std::filesystem::is_directory(examples_root),
     "the pinned MaterialX example library is present");

  std::vector<std::filesystem::path> example_documents;
  if (std::filesystem::is_directory(examples_root)) {
    std::error_code walk_error;
    for (std::filesystem::recursive_directory_iterator
             it{examples_root, walk_error},
         end;
         !walk_error && it != end; it.increment(walk_error)) {
      if (it->is_regular_file(walk_error) &&
          it->path().extension() == ".mtlx") {
        example_documents.push_back(it->path());
      }
    }
  }
  std::sort(example_documents.begin(), example_documents.end());
  ok(example_documents.size() >= 40,
     "the example sweep finds the shipped MaterialX documents");

  std::set<std::string> sweep_families;
  size_t sweep_entries = 0;
  for (const std::filesystem::path& document : example_documents) {
    MaterialLibrary examples;
    std::string example_error;
    ok(import_materialx_file(document.string(), &examples, &example_error),
       ("example document imports: " + document.string()).c_str());
    ok(!examples.entries.empty(),
       ("example document emits entries: " + document.string()).c_str());
    for (const LibraryEntry& entry : examples.entries) {
      ++sweep_entries;
      sweep_families.insert(entry.source_root_type);
      Scene scene;
      LibraryInstance instance;
      PlanMaterial plan;
      const bool instantiated =
          instantiate_library_entry(&scene, entry, &instance, &example_error);
      const Item* root = instantiated ? scene.get(instance.root) : nullptr;
      const bool resolved =
          root != nullptr &&
          resolve_material(scene, *root, &plan, &example_error);
      ok(instantiated && resolved,
         ("example entry instantiates and resolves: " + entry.id).c_str());
    }
  }
  ok(sweep_entries >= example_documents.size(),
     "the example sweep imports at least one material per document");
  for (const char* family :
       {"standard_surface", "open_pbr_surface", "gltf_pbr",
        "disney_principled", "UsdPreviewSurface"}) {
    ok(sweep_families.count(family) == 1,
       (std::string("the example sweep covers ") + family).c_str());
  }

  // The source tree's displacement example exercises the material-level slot on
  // a real document; the details fixture covers the same rule synthetically.
  MaterialLibrary displaced_library;
  std::string displaced_error;
  const std::string displaced_document =
      "third_party/MaterialX/resources/Materials/TestSuite/pbrlib/displacement/"
      "displaced_material.mtlx";
  ok(import_materialx_file(displaced_document, &displaced_library,
                           &displaced_error),
     "the pinned MaterialX displacement example imports");
  for (const LibraryEntry& entry : displaced_library.entries) {
    ok(report_has(entry.unsupported, "material.displacementshader"),
       ("the displacement example reports the material slot: " + entry.id)
           .c_str());
  }

  std::printf("materialx_smoke: %d checks\n", checks);
  return 0;
}
