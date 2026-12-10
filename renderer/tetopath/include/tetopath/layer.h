// tetopath — native Shader Tree layer model and compiler (docs/design/46 §9).
//
// A layer stack is a small, explicit document tree:
//
//   ShaderTreeRoot  -> material (base) + root (top group/layer)
//   ShaderTreeGroup -> parent + ordered children
//   ShaderTreeLayer -> parent + one effect
//
// The compiler validates the closed effect/blend sets, orders children by the
// explicit `order` channel (never document order), and produces a PlanMaterial
// whose `layers` program is evaluated per hit on the CPU for the core color and
// scalar effects.
//
// P5. Live per-hit effects: diffuseColor, roughness, specular.
// Transmission/emission/bump/normal/displacement/roundEdges are flattened at
// plan time; a mask on those effects is a loud error rather than a silent
// approximation. The CPU and Metal transport both evaluate the per-hit nodes
// (Metal packs them into the LayerOp buffer); the GL viewport still consumes
// the flattened fallback.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "tetopath/material.h"
#include "tetopath/scene.h"

namespace tetopath {

inline constexpr const char* kShaderTreeRootType = "ShaderTreeRoot";
inline constexpr const char* kShaderTreeGroupType = "ShaderTreeGroup";
inline constexpr const char* kShaderTreeLayerType = "ShaderTreeLayer";

bool is_layer_item(const std::string& type);

enum class LayerEffect : int {
  kDiffuseColor = 0,
  kRoughness = 1,
  kSpecular = 2,
  kTransmission = 3,
  kEmission = 4,
  kBump = 5,
  kNormal = 6,
  kDisplacement = 7,
  kRoundEdges = 8,
};

enum class LayerBlend : int {
  kNormal = 0,
  kMultiply = 1,
  kAdd = 2,
  kScreen = 3,
};

bool parse_layer_effect(const std::string& name, LayerEffect* out);
bool parse_layer_blend(const std::string& name, LayerBlend* out);
const char* layer_effect_name(LayerEffect effect);
const char* layer_blend_name(LayerBlend blend);

// True for effects the CPU evaluates per hit. The rest are plan-time fields.
bool layer_effect_per_hit(LayerEffect effect);

enum class LayerScope : int {
  kScene = 0,
  kItem = 1,
  kLocal = 2,
};
const char* layer_scope_name(LayerScope scope);

struct LayerNode {
  uint64_t id = 0;
  std::string name;
  bool group = false;
  // `visible`/`locked` are editor state (docs/design/46 §12): they live in the
  // scene document but are deliberately absent from the compiled program.
  LayerScope scope = LayerScope::kScene;
  bool has_effect = false;
  LayerEffect effect = LayerEffect::kDiffuseColor;
  LayerBlend blend = LayerBlend::kNormal;
  double opacity = 1.0;
  double order = 0.0;
  PlanTexture mask;
  bool has_mask = false;
  PlanTexture texture;
  bool has_texture = false;
  Vec3 color{0.8, 0.8, 0.8};
  double value = 0.0;
  bool has_value = false;
  std::vector<LayerNode> children;
};

// A compiled tree. `flattened` is the plan-time result and the backend fallback
// (the Metal host consumes it); the CPU applies the nodes per hit for
// `layer_effect_per_hit` effects.
struct LayerProgram {
  std::vector<LayerNode> nodes;
  PlanMaterial flattened;
};

// Parse one item, including its links. Validation only; does not build the
// parent/order tree. Unknown effects/blends, bad channel types, or a non-link
// `mask` are loud errors.
bool parse_layer_item(const Scene& scene, const Item& item, LayerNode* out,
                      std::string* err);

// Compile a ShaderTreeRoot item. The optional `material` link is the base
// PlanMaterial; an empty tree is an exact pass-through (no `layers` attached),
// so default scenes stay byte-identical.
bool compile_layer_tree(const Scene& scene, const Item& root, PlanMaterial* out,
                        std::string* err);

// Structural equality, used by `same_material` deduplication.
bool layer_program_equal(const LayerProgram& a, const LayerProgram& b);

bool layer_program_affects(const LayerProgram& program, LayerEffect effect);

// Per-hit evaluation for the live effects. `base` is the base material value;
// masks, opacity, blends, and group coverage are applied top-down.
Vec3 eval_layer_color(const LayerProgram& program, LayerEffect effect,
                      const Vec3& base, const Vec3& object_p, const Vec2& uv,
                      const std::vector<PlanImage>* images);
double eval_layer_scalar(const LayerProgram& program, LayerEffect effect,
                         double base, const Vec3& object_p, const Vec2& uv,
                         const std::vector<PlanImage>* images);

}  // namespace tetopath
