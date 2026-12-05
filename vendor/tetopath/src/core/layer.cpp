// tetopath — native Shader Tree layer compiler (docs/design/46 §9).
#include "tetopath/layer.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace tetopath {

namespace {

constexpr int kMaxLayerDepth = 64;

bool near_one(double value) { return value >= 1.0 - 1e-9; }

double clamp01(double value) {
  return std::max(0.0, std::min(1.0, value));
}

double effect_default_scalar(LayerEffect effect) {
  switch (effect) {
    case LayerEffect::kRoughness: return 0.5;
    case LayerEffect::kSpecular: return 0.05;
    case LayerEffect::kTransmission: return 0.0;
    case LayerEffect::kRoundEdges: return 0.0;
    case LayerEffect::kBump: return 0.0;
    case LayerEffect::kDisplacement: return 0.0;
    case LayerEffect::kNormal: return 0.0;
    case LayerEffect::kDiffuseColor: return 0.0;
    case LayerEffect::kEmission: return 1.0;
  }
  return 0.0;
}

Vec3 effect_default_color(LayerEffect effect) {
  switch (effect) {
    case LayerEffect::kEmission: return {1, 1, 1};
    case LayerEffect::kNormal: return {0, 0, 1};
    default: return {0.8, 0.8, 0.8};
  }
}

bool effect_is_color(LayerEffect effect) {
  return effect == LayerEffect::kDiffuseColor ||
         effect == LayerEffect::kEmission;
}

bool effect_is_texture_value(LayerEffect effect) {
  return effect == LayerEffect::kBump || effect == LayerEffect::kNormal ||
         effect == LayerEffect::kDisplacement;
}

bool parse_scope(const std::string& name, LayerScope* out) {
  if (!out) return false;
  if (name.empty() || name == "scene") {
    *out = LayerScope::kScene;
    return true;
  }
  if (name == "item") {
    *out = LayerScope::kItem;
    return true;
  }
  if (name == "local") {
    *out = LayerScope::kLocal;
    return true;
  }
  return false;
}

const Item* item_by_id(const Scene& scene, uint64_t id) {
  for (const Item& item : scene.items)
    if (item.id == id) return &item;
  return nullptr;
}

double blend_scalar(double base, double value, LayerBlend blend, double cov) {
  switch (blend) {
    case LayerBlend::kNormal: return base * (1.0 - cov) + value * cov;
    case LayerBlend::kMultiply: return base * (1.0 + (value - 1.0) * cov);
    case LayerBlend::kAdd: return base + value * cov;
    case LayerBlend::kScreen:
      return 1.0 - (1.0 - base) * (1.0 - value * cov);
  }
  return base;
}

Vec3 blend_color(const Vec3& base, const Vec3& value, LayerBlend blend,
                 double cov) {
  switch (blend) {
    case LayerBlend::kNormal:
      return base * (1.0 - cov) + value * cov;
    case LayerBlend::kMultiply:
      return {base.x * (1.0 + (value.x - 1.0) * cov),
              base.y * (1.0 + (value.y - 1.0) * cov),
              base.z * (1.0 + (value.z - 1.0) * cov)};
    case LayerBlend::kAdd:
      return {base.x + value.x * cov, base.y + value.y * cov,
              base.z + value.z * cov};
    case LayerBlend::kScreen:
      return {1.0 - (1.0 - base.x) * (1.0 - value.x * cov),
              1.0 - (1.0 - base.y) * (1.0 - value.y * cov),
              1.0 - (1.0 - base.z) * (1.0 - value.z * cov)};
  }
  return base;
}

double neutral_scalar(LayerBlend blend, double base) {
  switch (blend) {
    case LayerBlend::kMultiply: return 1.0;
    case LayerBlend::kAdd:
    case LayerBlend::kScreen: return 0.0;
    case LayerBlend::kNormal: return base;
  }
  return base;
}

Vec3 neutral_color(LayerBlend blend, const Vec3& base) {
  switch (blend) {
    case LayerBlend::kMultiply: return {1, 1, 1};
    case LayerBlend::kAdd:
    case LayerBlend::kScreen: return {0, 0, 0};
    case LayerBlend::kNormal: return base;
  }
  return base;
}

// ── plan-time flatten ──────────────────────────────────────────────────────

struct FlatEffect {
  Vec3 color{0, 0, 0};
  double scalar = 0.0;
  PlanTexture texture;
  bool resolved = false;
};

void flat_store_color(PlanMaterial* material, LayerEffect effect,
                      const Vec3& value) {
  if (effect == LayerEffect::kDiffuseColor) {
    material->albedo = value;
  } else if (effect == LayerEffect::kEmission) {
    material->emission_color = value;
    material->emission_weight = 1.0;
  }
}

void flat_store_scalar(PlanMaterial* material, LayerEffect effect,
                       double value) {
  const double v = clamp01(value);
  switch (effect) {
    case LayerEffect::kRoughness: material->roughness = v; break;
    case LayerEffect::kSpecular: material->specular = v; break;
    case LayerEffect::kTransmission: material->transmission = v; break;
    case LayerEffect::kRoundEdges: material->round_edges = v; break;
    default: break;
  }
}

void flat_store_texture(PlanMaterial* material, LayerEffect effect,
                        const PlanTexture& texture, double strength) {
  switch (effect) {
    case LayerEffect::kBump:
      material->bump_texture = texture;
      material->bump_strength = strength;
      break;
    case LayerEffect::kNormal:
      material->normal_texture = texture;
      material->normal_scale = strength;
      break;
    case LayerEffect::kDisplacement:
      material->displacement_texture = texture;
      material->displacement_amount = strength;
      break;
    default: break;
  }
}

bool flatten_effect(const std::vector<LayerNode>& nodes, LayerEffect effect,
                    double inherited, bool masked_ancestor, PlanMaterial* out,
                    FlatEffect* flat, std::string* err) {
  for (const LayerNode& node : nodes) {
    const double cov = inherited * clamp01(node.opacity);
    const bool masked = masked_ancestor || node.has_mask;

    if (node.group) {
      // A non-normal group evaluates its children from the blend's neutral
      // value, then composes that group result with the outer value. This
      // mirrors the per-hit evaluator; texture effects stay normal-only.
      const bool composes_group =
          node.blend != LayerBlend::kNormal && !effect_is_texture_value(effect);
      FlatEffect saved;
      if (composes_group) {
        saved = *flat;
        if (effect_is_color(effect))
          flat->color = neutral_color(node.blend, saved.color);
        else
          flat->scalar = neutral_scalar(node.blend, saved.scalar);
        flat->resolved = false;
      }
      if (!flatten_effect(node.children, effect, composes_group ? 1.0 : cov,
                          masked, out, flat, err)) {
        return false;
      }
      if (composes_group) {
        if (effect_is_color(effect)) {
          flat->color = blend_color(saved.color, flat->color, node.blend, cov);
          flat_store_color(out, effect, flat->color);
        } else {
          flat->scalar =
              blend_scalar(saved.scalar, flat->scalar, node.blend, cov);
          flat_store_scalar(out, effect, flat->scalar);
        }
        flat->texture = saved.texture;
        flat->resolved = saved.resolved;
      }
      if (!node.has_effect || node.effect != effect) continue;
      const std::string owner = "ShaderTreeGroup '" + node.name + "'";
      if (!layer_effect_per_hit(effect) && masked) {
        if (err) {
          *err = owner + ": mask on effect '" + layer_effect_name(effect) +
                 "' is not supported until the per-hit layer path covers it";
        }
        return false;
      }
      if (node.has_texture || effect_is_texture_value(effect)) {
        if (err) {
          *err = owner + ": group effects take an inline color/value";
        }
        return false;
      }
      if (effect_is_color(effect)) {
        flat->color = blend_color(flat->color, node.color, node.blend, cov);
        flat_store_color(out, effect, flat->color);
      } else {
        flat->scalar = blend_scalar(flat->scalar, node.value, node.blend, cov);
        flat_store_scalar(out, effect, flat->scalar);
      }
      if (node.blend == LayerBlend::kNormal && near_one(cov))
        flat->resolved = true;
      continue;
    }

    if (!node.has_effect || node.effect != effect) continue;
    if (flat->resolved) continue;

    const std::string owner = "ShaderTreeLayer '" + node.name + "'";
    if (!layer_effect_per_hit(effect) && masked) {
      if (err) {
        *err = owner + ": mask on effect '" + layer_effect_name(effect) +
               "' is not supported until the per-hit layer path covers it";
      }
      return false;
    }

    if (effect_is_texture_value(effect)) {
      if (node.blend != LayerBlend::kNormal) {
        if (err) {
          *err = owner +
                 ": texture effects support only the normal blend in this "
                 "slice";
        }
        return false;
      }
      if (!node.has_texture) {
        if (err) {
          *err = owner + ": effect '" + layer_effect_name(effect) +
                 "' requires a texture link";
        }
        return false;
      }
      flat_store_texture(out, effect, node.texture,
                         node.has_value ? node.value : 1.0);
      if (near_one(cov)) flat->resolved = true;
      continue;
    }

    if (effect_is_color(effect)) {
      if (node.has_texture && !layer_effect_per_hit(effect)) {
        if (err) {
          *err = owner + ": effect '" + layer_effect_name(effect) +
                 "' takes an inline color, not a texture link";
        }
        return false;
      }
      if (node.has_texture && node.blend != LayerBlend::kNormal) {
        // The flattened copy cannot compose two textures. The CPU still
        // evaluates the live diffuseColor program; the fallback keeps the
        // previous value and is documented as an approximation.
        continue;
      }
      if (node.has_texture) {
        flat->texture = node.texture;
        if (effect == LayerEffect::kDiffuseColor) out->texture = node.texture;
      } else {
        flat->color = blend_color(flat->color, node.color, node.blend, cov);
        flat_store_color(out, effect, flat->color);
        // A full-coverage normal color replaces any fallback texture; partial
        // coverage over a texture stays an approximation on the flattened path.
        if (effect == LayerEffect::kDiffuseColor &&
            node.blend == LayerBlend::kNormal && near_one(cov)) {
          flat->texture = PlanTexture{};
          out->texture = PlanTexture{};
        }
      }
      if (node.blend == LayerBlend::kNormal && near_one(cov))
        flat->resolved = true;
      continue;
    }

    // Scalar effects.
    if (node.has_texture && !layer_effect_per_hit(effect)) {
      if (err) {
        *err = owner + ": effect '" + layer_effect_name(effect) +
               "' takes an inline value, not a texture link";
      }
      return false;
    }
    if (node.has_texture && node.blend != LayerBlend::kNormal) continue;
    const double value = node.has_texture ? node.value
                                          : (node.has_value
                                                 ? node.value
                                                 : effect_default_scalar(effect));
    if (node.has_texture) {
      // The CPU evaluates texture-valued live scalars per hit. The fallback
      // records the constant default so the flattened material stays finite.
      flat->scalar = value;
    } else {
      flat->scalar = blend_scalar(flat->scalar, value, node.blend, cov);
      flat_store_scalar(out, effect, flat->scalar);
    }
    if (node.blend == LayerBlend::kNormal && near_one(cov))
      flat->resolved = true;
  }
  return true;
}

}  // namespace

bool is_layer_item(const std::string& type) {
  return type == kShaderTreeRootType || type == kShaderTreeGroupType ||
         type == kShaderTreeLayerType;
}

bool parse_layer_effect(const std::string& name, LayerEffect* out) {
  if (!out) return false;
  if (name == "diffuseColor") *out = LayerEffect::kDiffuseColor;
  else if (name == "roughness") *out = LayerEffect::kRoughness;
  else if (name == "specular") *out = LayerEffect::kSpecular;
  else if (name == "transmission") *out = LayerEffect::kTransmission;
  else if (name == "emission") *out = LayerEffect::kEmission;
  else if (name == "bump") *out = LayerEffect::kBump;
  else if (name == "normal") *out = LayerEffect::kNormal;
  else if (name == "displacement") *out = LayerEffect::kDisplacement;
  else if (name == "roundEdges") *out = LayerEffect::kRoundEdges;
  else return false;
  return true;
}

bool parse_layer_blend(const std::string& name, LayerBlend* out) {
  if (!out) return false;
  if (name.empty() || name == "normal") *out = LayerBlend::kNormal;
  else if (name == "multiply") *out = LayerBlend::kMultiply;
  else if (name == "add") *out = LayerBlend::kAdd;
  else if (name == "screen") *out = LayerBlend::kScreen;
  else return false;
  return true;
}

const char* layer_effect_name(LayerEffect effect) {
  switch (effect) {
    case LayerEffect::kDiffuseColor: return "diffuseColor";
    case LayerEffect::kRoughness: return "roughness";
    case LayerEffect::kSpecular: return "specular";
    case LayerEffect::kTransmission: return "transmission";
    case LayerEffect::kEmission: return "emission";
    case LayerEffect::kBump: return "bump";
    case LayerEffect::kNormal: return "normal";
    case LayerEffect::kDisplacement: return "displacement";
    case LayerEffect::kRoundEdges: return "roundEdges";
  }
  return "diffuseColor";
}

const char* layer_blend_name(LayerBlend blend) {
  switch (blend) {
    case LayerBlend::kNormal: return "normal";
    case LayerBlend::kMultiply: return "multiply";
    case LayerBlend::kAdd: return "add";
    case LayerBlend::kScreen: return "screen";
  }
  return "normal";
}

bool layer_effect_per_hit(LayerEffect effect) {
  return effect == LayerEffect::kDiffuseColor ||
         effect == LayerEffect::kRoughness ||
         effect == LayerEffect::kSpecular;
}

const char* layer_scope_name(LayerScope scope) {
  switch (scope) {
    case LayerScope::kScene: return "scene";
    case LayerScope::kItem: return "item";
    case LayerScope::kLocal: return "local";
  }
  return "scene";
}

bool parse_layer_item(const Scene& scene, const Item& item, LayerNode* out,
                      std::string* err) {
  if (!out) return false;
  if (item.type != kShaderTreeGroupType &&
      item.type != kShaderTreeLayerType) {
    if (err) {
      *err = "item '" + item.name +
             "' is not a ShaderTreeGroup or ShaderTreeLayer";
    }
    return false;
  }
  LayerNode node;
  node.id = item.id;
  node.name = item.name;
  node.group = item.type == kShaderTreeGroupType;
  node.opacity = clamp01(scene.eval_float(item, "opacity", 1.0));
  node.order = scene.eval_float(item, "order", 0.0);

  const std::string kind =
      node.group ? "ShaderTreeGroup '" : "ShaderTreeLayer '";
  const std::string scope_value = scene.eval_string(item, "scope", "scene");
  if (!parse_scope(scope_value, &node.scope)) {
    if (err) {
      *err = kind + item.name + "'.scope: expected scene, item, or local, got '" +
             scope_value + "'";
    }
    return false;
  }

  const std::string blend_value = scene.eval_string(item, "blend", "normal");
  if (!parse_layer_blend(blend_value, &node.blend)) {
    if (err) {
      *err = kind + item.name +
             "'.blend: expected normal, multiply, add, or screen, got '" +
             blend_value + "'";
    }
    return false;
  }

  const std::string effect_value = scene.eval_string(item, "effect", "");
  if (!effect_value.empty()) {
    if (!parse_layer_effect(effect_value, &node.effect)) {
      if (err) {
        *err = kind + item.name + "'.effect: unknown effect '" + effect_value +
               "'";
      }
      return false;
    }
    node.has_effect = true;
  } else if (!node.group) {
    if (err) {
      *err = "ShaderTreeLayer '" + item.name +
             "'.effect: a layer requires an effect";
    }
    return false;
  }

  if (const Link* mask = scene.link_into({item.id, "mask"})) {
    if (!resolve_layer_texture_link(scene, item, *mask, "mask", &node.mask,
                                    err)) {
      return false;
    }
    node.has_mask = node.mask.kind != kTextureNone;
  } else if (item.find("mask")) {
    if (err) {
      *err = kind + item.name +
             "'.mask: a mask must be a texture link";
    }
    return false;
  }

  if (const Link* texture = scene.link_into({item.id, "texture"})) {
    if (node.group) {
      if (err) {
        *err = "ShaderTreeGroup '" + item.name +
               "'.texture: groups take an inline color/value; put the texture "
               "on a ShaderTreeLayer";
      }
      return false;
    }
    if (!resolve_layer_texture_link(scene, item, *texture, "texture",
                                    &node.texture, err)) {
      return false;
    }
    node.has_texture = node.texture.kind != kTextureNone;
  } else if (item.find("texture")) {
    if (err) {
      *err = kind + item.name +
             "'.texture: a texture must be a texture link";
    }
    return false;
  }

  node.color = scene.eval_vec3(item, "color",
                               effect_default_color(node.effect));
  node.value = scene.eval_float(item, "value",
                                effect_default_scalar(node.effect));
  node.has_value = item.find("value") != nullptr;
  *out = std::move(node);
  return true;
}

namespace {

bool compile_children(
    const Scene& scene,
    const std::map<uint64_t, std::vector<const Item*>>& children,
    uint64_t parent_id, int depth, std::vector<LayerNode>* out,
    std::string* err) {
  if (depth > kMaxLayerDepth) {
    if (err) {
      *err = "ShaderTree layer tree is deeper than " +
             std::to_string(kMaxLayerDepth) + " levels (or contains a cycle)";
    }
    return false;
  }
  const auto it = children.find(parent_id);
  if (it == children.end()) return true;
  std::vector<const Item*> ordered = it->second;
  std::sort(ordered.begin(), ordered.end(), [&](const Item* a, const Item* b) {
    const double ao = scene.eval_float(*a, "order", 0.0);
    const double bo = scene.eval_float(*b, "order", 0.0);
    if (ao != bo) return ao < bo;
    return a->id < b->id;
  });
  for (const Item* child : ordered) {
    LayerNode node;
    if (!parse_layer_item(scene, *child, &node, err)) return false;
    if (node.group &&
        !compile_children(scene, children, node.id, depth + 1, &node.children,
                          err)) {
      return false;
    }
    out->push_back(std::move(node));
  }
  return true;
}

size_t count_nodes(const std::vector<LayerNode>& nodes) {
  size_t count = 0;
  for (const LayerNode& node : nodes) {
    ++count;
    count += count_nodes(node.children);
  }
  return count;
}

bool collect_parents(const Scene& scene,
                     const std::map<uint64_t, const Item*>& items,
                     std::map<uint64_t, std::vector<const Item*>>* children,
                     std::string* err) {
  for (const auto& entry : items) {
    const Item* item = entry.second;
    const Link* parent = scene.link_into({item->id, "parent"});
    if (!parent) {
      // Parentless nodes are the root's children. `children[0]` is the
      // synthetic root slot used by compile_children.
      (*children)[0].push_back(item);
      continue;
    }
    if (parent->from.ch != "output") {
      if (err) {
        *err = item->type + " '" + item->name +
               "'.parent: link must come from 'output'";
      }
      return false;
    }
    const auto found = items.find(parent->from.id);
    if (found == items.end()) {
      const Item* source = item_by_id(scene, parent->from.id);
      if (err) {
        *err = item->type + " '" + item->name +
               "'.parent: source must be a ShaderTreeGroup, got '" +
               (source ? source->type : std::string("missing item")) + "'";
      }
      return false;
    }
    if (found->second->type != kShaderTreeGroupType) {
      if (err) {
        *err = item->type + " '" + item->name +
               "'.parent: source must be a ShaderTreeGroup, got '" +
               found->second->type + "'";
      }
      return false;
    }
    (*children)[parent->from.id].push_back(item);
  }
  return true;
}

bool same_node(const LayerNode& a, const LayerNode& b) {
  if (a.id != b.id || a.name != b.name || a.group != b.group ||
      a.scope != b.scope ||
      a.has_effect != b.has_effect || a.effect != b.effect ||
      a.blend != b.blend || a.opacity != b.opacity || a.order != b.order ||
      a.has_mask != b.has_mask || a.has_texture != b.has_texture ||
      a.color.x != b.color.x || a.color.y != b.color.y ||
      a.color.z != b.color.z || a.value != b.value ||
      a.has_value != b.has_value) {
    return false;
  }
  if (a.has_mask && !same_texture(a.mask, b.mask)) return false;
  if (a.has_texture && !same_texture(a.texture, b.texture)) return false;
  if (a.children.size() != b.children.size()) return false;
  for (size_t i = 0; i < a.children.size(); ++i) {
    if (!same_node(a.children[i], b.children[i])) return false;
  }
  return true;
}

bool affects(const std::vector<LayerNode>& nodes, LayerEffect effect) {
  for (const LayerNode& node : nodes) {
    if (node.has_effect && node.effect == effect) return true;
    if (affects(node.children, effect)) return true;
  }
  return false;
}

double mask_coverage(const LayerNode& node, const Vec3& object_p, const Vec2& uv,
                     const std::vector<PlanImage>* images) {
  if (!node.has_mask) return 1.0;
  return clamp01(eval_texture_scalar(node.mask, object_p, uv, images));
}

Vec3 value_color(const LayerNode& node, const Vec3& object_p, const Vec2& uv,
                 const std::vector<PlanImage>* images) {
  if (node.has_texture)
    return eval_texture_color(node.texture, object_p, uv, images);
  return node.color;
}

double value_scalar(const LayerNode& node, LayerEffect effect,
                    const Vec3& object_p, const Vec2& uv,
                    const std::vector<PlanImage>* images) {
  if (node.has_texture)
    return eval_texture_scalar(node.texture, object_p, uv, images);
  return node.has_value ? node.value : effect_default_scalar(effect);
}

}  // namespace

bool compile_layer_tree(const Scene& scene, const Item& root, PlanMaterial* out,
                        std::string* err) {
  if (!out) return false;
  if (root.type != kShaderTreeRootType) {
    if (err) *err = "item '" + root.name + "' is not a ShaderTreeRoot";
    return false;
  }

  PlanMaterial base;
  if (const Link* material = scene.link_into({root.id, "material"})) {
    if (material->from.ch != "output") {
      if (err) {
        *err = "ShaderTreeRoot '" + root.name +
               "'.material: link must come from 'output'";
      }
      return false;
    }
    const Item* source = scene.get(material->from.id);
    if (!source ||
        (source->type != "Material" && source->type != "MaterialOverride")) {
      if (err) {
        *err = "ShaderTreeRoot '" + root.name +
               "'.material: source must be a Material or MaterialOverride";
      }
      return false;
    }
    if (!resolve_material_node(scene, *source, &base, err)) return false;
  }

  std::map<uint64_t, const Item*> layer_items;
  for (const Item& item : scene.items) {
    if (item.type == kShaderTreeGroupType || item.type == kShaderTreeLayerType)
      layer_items[item.id] = &item;
  }

  std::map<uint64_t, std::vector<const Item*>> children;
  if (!collect_parents(scene, layer_items, &children, err)) return false;

  if (const Link* root_link = scene.link_into({root.id, "root"})) {
    if (root_link->from.ch != "output") {
      if (err) {
        *err = "ShaderTreeRoot '" + root.name +
               "'.root: link must come from 'output'";
      }
      return false;
    }
    const auto found = layer_items.find(root_link->from.id);
    if (found == layer_items.end()) {
      if (err) {
        *err = "ShaderTreeRoot '" + root.name +
               "'.root: source must be a ShaderTreeGroup or ShaderTreeLayer";
      }
      return false;
    }
    if (scene.link_into({found->second->id, "parent"})) {
      if (err) {
        *err = "ShaderTreeRoot '" + root.name +
               "'.root: the linked node already has a parent";
      }
      return false;
    }
  }

  std::vector<LayerNode> nodes;
  if (!compile_children(scene, children, 0, 0, &nodes, err)) return false;
  if (count_nodes(nodes) != layer_items.size()) {
    if (err) {
      *err = "ShaderTree layer tree contains a cycle or an unreachable node";
    }
    return false;
  }

  if (nodes.empty()) {
    *out = base;
    return true;
  }

  LayerProgram program;
  program.nodes = std::move(nodes);
  program.flattened = base;
  program.flattened.layers.reset();

  for (int e = 0; e <= int(LayerEffect::kRoundEdges); ++e) {
    const LayerEffect effect = LayerEffect(e);
    FlatEffect flat;
    flat.color = effect_default_color(effect);
    flat.scalar = effect_default_scalar(effect);
    switch (effect) {
      case LayerEffect::kDiffuseColor:
        flat.color = program.flattened.albedo;
        flat.texture = program.flattened.texture;
        break;
      case LayerEffect::kRoughness:
        flat.scalar = program.flattened.roughness;
        break;
      case LayerEffect::kSpecular:
        flat.scalar = program.flattened.specular;
        break;
      case LayerEffect::kTransmission:
        flat.scalar = program.flattened.transmission;
        break;
      case LayerEffect::kEmission:
        flat.color = program.flattened.emission_color *
                     program.flattened.emission_weight;
        break;
      case LayerEffect::kBump:
        flat.texture = program.flattened.bump_texture;
        flat.scalar = program.flattened.bump_strength;
        break;
      case LayerEffect::kNormal:
        flat.texture = program.flattened.normal_texture;
        flat.scalar = program.flattened.normal_scale;
        break;
      case LayerEffect::kDisplacement:
        flat.texture = program.flattened.displacement_texture;
        flat.scalar = program.flattened.displacement_amount;
        break;
      case LayerEffect::kRoundEdges:
        flat.scalar = program.flattened.round_edges;
        break;
    }
    if (!flatten_effect(program.nodes, effect, 1.0, false,
                        &program.flattened, &flat, err)) {
      return false;
    }
  }

  *out = base;
  out->transmission = program.flattened.transmission;
  out->emission_color = program.flattened.emission_color;
  out->emission_weight = program.flattened.emission_weight;
  out->bump_texture = program.flattened.bump_texture;
  out->bump_strength = program.flattened.bump_strength;
  out->normal_texture = program.flattened.normal_texture;
  out->normal_scale = program.flattened.normal_scale;
  out->displacement_texture = program.flattened.displacement_texture;
  out->displacement_amount = program.flattened.displacement_amount;
  out->round_edges = program.flattened.round_edges;
  out->layers = std::make_shared<const LayerProgram>(std::move(program));
  return true;
}

bool layer_program_equal(const LayerProgram& a, const LayerProgram& b) {
  if (a.nodes.size() != b.nodes.size()) return false;
  for (size_t i = 0; i < a.nodes.size(); ++i) {
    if (!same_node(a.nodes[i], b.nodes[i])) return false;
  }
  return true;
}

bool layer_program_affects(const LayerProgram& program, LayerEffect effect) {
  return affects(program.nodes, effect);
}

Vec3 eval_layer_color(const LayerProgram& program, LayerEffect effect,
                      const Vec3& base, const Vec3& object_p, const Vec2& uv,
                      const std::vector<PlanImage>* images) {
  Vec3 value = base;
  bool resolved = false;
  // Recursive walk: groups apply their opacity/mask to child coverage. A
  // non-normal group evaluates its children from the blend's neutral value and
  // then composes the group result with the group blend.
  std::function<void(const std::vector<LayerNode>&, double)> walk;
  walk = [&](const std::vector<LayerNode>& nodes, double inherited) {
    for (const LayerNode& node : nodes) {
      if (resolved) return;
      const double cov = inherited * clamp01(node.opacity) *
                         mask_coverage(node, object_p, uv, images);
      if (cov <= 0.0) continue;
      if (node.group) {
        if (node.blend == LayerBlend::kNormal) {
          walk(node.children, cov);
        } else {
          const Vec3 saved = value;
          value = neutral_color(node.blend, saved);
          const bool outer = resolved;
          resolved = false;
          walk(node.children, 1.0);
          resolved = outer;
          value = blend_color(saved, value, node.blend, cov);
        }
        if (node.has_effect && node.effect == effect) {
          const Vec3 leaf = value_color(node, object_p, uv, images);
          value = blend_color(value, leaf, node.blend, cov);
          if (node.blend == LayerBlend::kNormal && near_one(cov))
            resolved = true;
        }
        continue;
      }
      if (!node.has_effect || node.effect != effect) continue;
      const Vec3 leaf = value_color(node, object_p, uv, images);
      value = blend_color(value, leaf, node.blend, cov);
      if (node.blend == LayerBlend::kNormal && near_one(cov)) resolved = true;
    }
  };
  walk(program.nodes, 1.0);
  value.x = clamp01(value.x);
  value.y = clamp01(value.y);
  value.z = clamp01(value.z);
  return value;
}

double eval_layer_scalar(const LayerProgram& program, LayerEffect effect,
                         double base, const Vec3& object_p, const Vec2& uv,
                         const std::vector<PlanImage>* images) {
  double value = base;
  bool resolved = false;
  std::function<void(const std::vector<LayerNode>&, double)> walk;
  walk = [&](const std::vector<LayerNode>& nodes, double inherited) {
    for (const LayerNode& node : nodes) {
      if (resolved) return;
      const double cov = inherited * clamp01(node.opacity) *
                         mask_coverage(node, object_p, uv, images);
      if (cov <= 0.0) continue;
      if (node.group) {
        if (node.blend == LayerBlend::kNormal) {
          walk(node.children, cov);
        } else {
          const double saved = value;
          value = neutral_scalar(node.blend, saved);
          const bool outer = resolved;
          resolved = false;
          walk(node.children, 1.0);
          resolved = outer;
          value = blend_scalar(saved, value, node.blend, cov);
        }
        if (node.has_effect && node.effect == effect) {
          const double leaf = value_scalar(node, effect, object_p, uv, images);
          value = blend_scalar(value, leaf, node.blend, cov);
          if (node.blend == LayerBlend::kNormal && near_one(cov))
            resolved = true;
        }
        continue;
      }
      if (!node.has_effect || node.effect != effect) continue;
      const double leaf = value_scalar(node, effect, object_p, uv, images);
      value = blend_scalar(value, leaf, node.blend, cov);
      if (node.blend == LayerBlend::kNormal && near_one(cov)) resolved = true;
    }
  };
  walk(program.nodes, 1.0);
  return clamp01(value);
}

}  // namespace tetopath
