// tetopath — P5 native layer stack gate (docs/design/46 §9).
//
// Pins the layer-item model, the closed effect/blend sets, explicit ordering,
// mask/opacity coverage, group opacity, plan-time flattening, scene format v2,
// the closed graph ports, and the default-empty identity.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "tetopath/layer.h"
#include "tetopath/material.h"
#include "tetopath/nodegraph.h"
#include "tetopath/scene.h"

using namespace tetopath;

namespace {

int checks = 0;

void check(bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

bool near(double a, double b, double tolerance = 1e-9) {
  return std::fabs(a - b) <= tolerance;
}

bool near(const Vec3& a, const Vec3& b, double tolerance = 1e-9) {
  return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) &&
         near(a.z, b.z, tolerance);
}

Channel cstr(const std::string& value) {
  Channel channel;
  channel.type = Channel::kString;
  channel.s = value;
  return channel;
}

Channel cflt(double value) {
  Channel channel;
  channel.type = Channel::kFloat;
  channel.f = value;
  return channel;
}

Channel ccolor(const Vec3& value) {
  Channel channel;
  channel.type = Channel::kColor;
  channel.v = value;
  return channel;
}

void link(Scene& scene, uint64_t from, const std::string& from_ch,
          uint64_t to, const std::string& to_ch) {
  Link l;
  l.from.id = from;
  l.from.ch = from_ch;
  l.to.id = to;
  l.to.ch = to_ch;
  scene.links.push_back(l);
}

uint64_t add_material(Scene& scene, uint64_t id, const Vec3& albedo,
                      double roughness = 0.5) {
  auto& item = scene.add(id, "Material", "base");
  item.channel("albedo") = ccolor(albedo);
  item.channel("roughness") = cflt(roughness);
  return id;
}

uint64_t add_root(Scene& scene, uint64_t id, uint64_t base_id) {
  auto& root = scene.add(id, kShaderTreeRootType, "tree");
  (void)root;
  link(scene, base_id, "output", id, "material");
  return id;
}

uint64_t add_layer(Scene& scene, uint64_t id, uint64_t parent,
                   const std::string& name, const std::string& effect,
                   double order, const Vec3& color, double opacity = 1.0,
                   const std::string& blend = "normal") {
  auto& layer = scene.add(id, kShaderTreeLayerType, name);
  layer.channel("effect") = cstr(effect);
  layer.channel("order") = cflt(order);
  layer.channel("opacity") = cflt(opacity);
  layer.channel("blend") = cstr(blend);
  layer.channel("color") = ccolor(color);
  if (parent) link(scene, parent, "output", id, "parent");
  return id;
}

uint64_t add_scalar_layer(Scene& scene, uint64_t id, uint64_t parent,
                          const std::string& name, const std::string& effect,
                          double order, double value, double opacity = 1.0,
                          const std::string& blend = "normal") {
  auto& layer = scene.add(id, kShaderTreeLayerType, name);
  layer.channel("effect") = cstr(effect);
  layer.channel("order") = cflt(order);
  layer.channel("opacity") = cflt(opacity);
  layer.channel("blend") = cstr(blend);
  layer.channel("value") = cflt(value);
  if (parent) link(scene, parent, "output", id, "parent");
  return id;
}

uint64_t add_constant(Scene& scene, uint64_t id, double value) {
  auto& tex = scene.add(id, "TexConstant", "mask");
  tex.channel("value") = ccolor({value, value, value});
  return id;
}

uint64_t add_constant_texture(Scene& scene, uint64_t id, const Vec3& value) {
  auto& tex = scene.add(id, "TexConstant", "texture");
  tex.channel("value") = ccolor(value);
  return id;
}

PlanMaterial compile(const Scene& scene, uint64_t root_id) {
  const Item* root = scene.get(root_id);
  PlanMaterial out;
  std::string err;
  check(root != nullptr, "root exists");
  check(compile_layer_tree(scene, *root, &out, &err), err.c_str());
  return out;
}

void test_enums() {
  LayerEffect effect;
  LayerBlend blend;
  check(parse_layer_effect("diffuseColor", &effect) &&
            effect == LayerEffect::kDiffuseColor,
        "diffuseColor parses");
  check(parse_layer_effect("roundEdges", &effect) &&
            effect == LayerEffect::kRoundEdges,
        "roundEdges parses");
  check(!parse_layer_effect("specularColor", &effect),
        "unknown effect is rejected");
  check(parse_layer_blend("normal", &blend) && blend == LayerBlend::kNormal,
        "normal blend parses");
  check(parse_layer_blend("multiply", &blend) &&
            blend == LayerBlend::kMultiply,
        "multiply blend parses");
  check(parse_layer_blend("add", &blend) && blend == LayerBlend::kAdd,
        "add blend parses");
  check(parse_layer_blend("screen", &blend) && blend == LayerBlend::kScreen,
        "screen blend parses");
  check(!parse_layer_blend("overlay", &blend), "unknown blend is rejected");
  check(std::string(layer_effect_name(LayerEffect::kDisplacement)) ==
            "displacement",
        "effect names are stable");
  check(std::string(layer_blend_name(LayerBlend::kScreen)) == "screen",
        "blend names are stable");
  check(layer_effect_per_hit(LayerEffect::kDiffuseColor) &&
            layer_effect_per_hit(LayerEffect::kRoughness) &&
            layer_effect_per_hit(LayerEffect::kSpecular),
        "the core material channels are per-hit");
  check(!layer_effect_per_hit(LayerEffect::kEmission),
        "emission is plan-time in this slice");
  check(std::string(layer_scope_name(LayerScope::kLocal)) == "local",
        "scope names are stable");
}

void test_scene_version() {
  Scene plain;
  add_material(plain, 1, {0.2, 0.2, 0.2});
  plain.rebuild_index();
  const std::string plain_text = plain.dump_to_text();
  check(plain_text.find("\"version\": 1") != std::string::npos,
        "a flat scene still writes version 1");

  Scene layered;
  add_material(layered, 1, {0.2, 0.2, 0.2});
  add_root(layered, 2, 1);
  add_layer(layered, 3, 0, "top", "diffuseColor", 0.0, {1, 0, 0});
  layered.rebuild_index();
  const std::string layered_text = layered.dump_to_text();
  check(layered_text.find("\"version\": 2") != std::string::npos,
        "a layer scene writes version 2");

  Scene round;
  std::string err;
  check(round.parse_from_text(layered_text, &err), "v2 document parses");
  check(round.version == 2, "v2 document keeps its version");
  check(round.get(3) != nullptr, "layer item survives the round-trip");

  const std::string v1_layers =
      "{\"format\":\"tetopath-scene\",\"version\":1,\"items\":["
      "{\"id\":1,\"name\":\"l\",\"type\":\"ShaderTreeLayer\","
      "\"channels\":{\"effect\":{\"v\":\"diffuseColor\",\"type\":\"string\"}}}]}";
  Scene rejected;
  check(!rejected.parse_from_text(v1_layers, &err),
        "v1 cannot silently contain layer items");
  check(err.find("version-2") != std::string::npos,
        "the v1 rejection names the v2 requirement");

  // v3 is the volume format; the first version this reader must reject is v4.
  const std::string future =
      "{\"format\":\"tetopath-scene\",\"version\":4,\"items\":[]}";
  check(!rejected.parse_from_text(future, &err),
        "a newer scene version is rejected");
  check(err.find("newer") != std::string::npos,
        "the future-version error is explicit");
}

void test_empty_identity() {
  Scene scene;
  add_material(scene, 1, {0.3, 0.4, 0.5}, 0.7);
  add_root(scene, 2, 1);
  scene.rebuild_index();

  PlanMaterial base;
  std::string err;
  check(resolve_material(scene, *scene.get(1), &base, &err), err.c_str());
  PlanMaterial out = compile(scene, 2);
  check(!out.layers, "an empty tree attaches no program");
  check(same_material(base, out), "an empty tree is the exact base material");
}

void test_order_and_normal() {
  Scene scene;
  add_material(scene, 1, {0.2, 0.2, 0.2});
  add_root(scene, 2, 1);
  // The lower id is the bottom layer, the higher id is the top layer: explicit
  // order, not document order, decides.
  add_layer(scene, 3, 0, "bottom", "diffuseColor", 2.0, {0, 1, 0});
  add_layer(scene, 4, 0, "top", "diffuseColor", 1.0, {1, 0, 0});
  scene.rebuild_index();

  PlanMaterial out = compile(scene, 2);
  const Vec3 color = eval_material_albedo(out, {0, 0, 0});
  check(near(color, {1, 0, 0}), "the lowest explicit order wins normal mode");
  check(out.layers && out.layers->nodes.size() == 2,
        "both layers are in the compiled program");
  check(near(out.layers->nodes[0].color, {1, 0, 0}),
        "compiled children are sorted by explicit order");
  check(near(out.layers->flattened.albedo, {1, 0, 0}),
        "the flattened fallback carries the winning color");
  check(out.layers->flattened.texture.kind == kTextureNone,
        "a full color layer clears the flattened texture fallback");
}

void test_blends() {
  struct Case {
    const char* blend;
    double expected;
  };
  const Case cases[] = {{"multiply", 0.25}, {"add", 1.0}, {"screen", 0.75}};
  for (const Case& c : cases) {
    Scene scene;
    add_material(scene, 1, {0.5, 0.5, 0.5});
    add_root(scene, 2, 1);
    add_layer(scene, 3, 0, "layer", "diffuseColor", 0.0, {0.5, 0.5, 0.5},
              1.0, c.blend);
    scene.rebuild_index();
    PlanMaterial out = compile(scene, 2);
    const Vec3 color = eval_material_albedo(out, {0, 0, 0});
    check(near(color.x, c.expected),
          (std::string("blend math for ") + c.blend).c_str());
  }

  // Scalar blend: multiply roughness 0.8 with 0.5 -> 0.4.
  Scene scene;
  add_material(scene, 1, {0.5, 0.5, 0.5}, 0.8);
  add_root(scene, 2, 1);
  add_scalar_layer(scene, 3, 0, "rough", "roughness", 0.0, 0.5, 1.0,
                   "multiply");
  scene.rebuild_index();
  PlanMaterial out = compile(scene, 2);
  check(near(eval_material_roughness(out, {0, 0, 0}), 0.4),
        "scalar multiply blend");
}

void test_opacity_and_mask() {
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    add_layer(scene, 3, 0, "half", "diffuseColor", 0.0, {1, 1, 1}, 0.5);
    scene.rebuild_index();
    PlanMaterial out = compile(scene, 2);
    check(near(eval_material_albedo(out, {0, 0, 0}).x, 0.6),
          "layer opacity mixes coverage");
  }
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    add_layer(scene, 3, 0, "masked", "diffuseColor", 0.0, {1, 1, 1});
    add_constant(scene, 4, 0.25);
    link(scene, 4, "output", 3, "mask");
    scene.rebuild_index();
    PlanMaterial out = compile(scene, 2);
    check(near(eval_material_albedo(out, {0, 0, 0}).x, 0.4),
          "a 0.25 scalar mask mixes 25% coverage");
  }
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    add_layer(scene, 3, 0, "hidden", "diffuseColor", 0.0, {1, 1, 1});
    add_constant(scene, 4, 0.0);
    link(scene, 4, "output", 3, "mask");
    scene.rebuild_index();
    PlanMaterial out = compile(scene, 2);
    check(near(eval_material_albedo(out, {0, 0, 0}).x, 0.2),
          "mask 0 removes the layer");
  }
}

void test_group_opacity() {
  Scene scene;
  add_material(scene, 1, {0.2, 0.2, 0.2});
  add_root(scene, 2, 1);
  auto& group = scene.add(3, kShaderTreeGroupType, "group");
  group.channel("opacity") = cflt(0.5);
  group.channel("order") = cflt(0.0);
  link(scene, 2, "output", 3, "root");
  add_layer(scene, 4, 3, "child", "diffuseColor", 0.0, {1, 1, 1});
  scene.rebuild_index();

  PlanMaterial out = compile(scene, 2);
  check(near(eval_material_albedo(out, {0, 0, 0}).x, 0.6),
        "group opacity multiplies child coverage");
}

void test_plan_time_effects() {
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    add_scalar_layer(scene, 3, 0, "glass", "transmission", 0.0, 0.7);
    scene.rebuild_index();
    PlanMaterial out = compile(scene, 2);
    check(near(out.transmission, 0.7),
          "transmission is flattened into the plan");
  }
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    add_layer(scene, 3, 0, "emit", "emission", 0.0, {2, 0, 0});
    scene.rebuild_index();
    PlanMaterial out = compile(scene, 2);
    check(near(out.emission_color, {2, 0, 0}) && near(out.emission_weight, 1.0),
          "emission is flattened into color x weight");
  }
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    auto& bump = scene.add(3, kShaderTreeLayerType, "bump");
    bump.channel("effect") = cstr("bump");
    bump.channel("order") = cflt(0.0);
    bump.channel("value") = cflt(0.4);
    add_constant_texture(scene, 4, {0.5, 0.5, 0.5});
    link(scene, 4, "output", 3, "texture");
    scene.rebuild_index();
    PlanMaterial out = compile(scene, 2);
    check(out.bump_texture.kind == kTextureConstant,
          "a bump texture reaches the plan");
    check(near(out.bump_strength, 0.4), "bump strength reaches the plan");
  }
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    add_scalar_layer(scene, 3, 0, "glass", "transmission", 0.0, 0.7);
    add_constant(scene, 4, 0.5);
    link(scene, 4, "output", 3, "mask");
    scene.rebuild_index();
    PlanMaterial out;
    std::string err;
    check(!compile_layer_tree(scene, *scene.get(2), &out, &err),
          "a masked plan-time effect is a loud error");
    check(err.find("mask") != std::string::npos,
          "the plan-time mask error names the mask");
  }
}

void test_unknown_values() {
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    auto& layer = scene.add(3, kShaderTreeLayerType, "bad");
    layer.channel("effect") = cstr("sparkle");
    scene.rebuild_index();
    PlanMaterial out;
    std::string err;
    check(!compile_layer_tree(scene, *scene.get(2), &out, &err),
          "unknown effect is a plan error");
    check(err.find("unknown effect") != std::string::npos,
          "the effect error names the value");
  }
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    auto& layer = scene.add(3, kShaderTreeLayerType, "bad");
    layer.channel("effect") = cstr("diffuseColor");
    layer.channel("blend") = cstr("overlay");
    scene.rebuild_index();
    PlanMaterial out;
    std::string err;
    check(!compile_layer_tree(scene, *scene.get(2), &out, &err),
          "unknown blend is a plan error");
    check(err.find("blend") != std::string::npos,
          "the blend error names the channel");
  }
}

void test_nodegraph() {
  PortKind kind;
  check(output_port_kind(kShaderTreeRootType, &kind) &&
            kind == PortKind::kMaterial,
        "ShaderTreeRoot has a material output");
  check(output_port_kind(kShaderTreeGroupType, &kind) &&
            kind == PortKind::kLayer,
        "ShaderTreeGroup has a layer output");
  check(output_port_kind(kShaderTreeLayerType, &kind) &&
            kind == PortKind::kLayer,
        "ShaderTreeLayer has a layer output");
  check(input_port_kind(kShaderTreeRootType, "root", &kind) &&
            kind == PortKind::kLayer,
        "root accepts a top-level layer");
  check(input_port_kind(kShaderTreeGroupType, "parent", &kind) &&
            kind == PortKind::kLayer,
        "group has a parent input");
  check(input_port_kind(kShaderTreeGroupType, "mask", &kind) &&
            kind == PortKind::kTexture,
        "group has a mask texture input");
  check(input_port_kind(kShaderTreeLayerType, "texture", &kind) &&
            kind == PortKind::kTexture,
        "layer has a texture input");
  check(input_port_kind(kShaderTreeLayerType, "mask", &kind) &&
            kind == PortKind::kTexture,
        "layer has a mask input");
  check(std::string(port_kind_name(PortKind::kLayer)) == "layer",
        "layer port kind name is stable");

  Scene scene;
  add_material(scene, 1, {0.2, 0.2, 0.2});
  add_root(scene, 2, 1);
  auto& group = scene.add(3, kShaderTreeGroupType, "group");
  (void)group;
  add_layer(scene, 4, 3, "layer", "diffuseColor", 0.0, {1, 0, 0});
  add_layer(scene, 7, 0, "free", "diffuseColor", 1.0, {0, 1, 0});
  auto& sphere = scene.add(5, "Sphere", "ball");
  (void)sphere;
  link(scene, 2, "output", 5, "material");
  scene.rebuild_index();

  std::string err;
  check(can_link(scene, {7, "output"}, {3, "parent"}, &err) ==
            NodeLinkResult::kOk,
        "layer.output can drive group.parent");
  check(can_link(scene, {4, "output"}, {3, "parent"}, &err) ==
            NodeLinkResult::kCycle,
        "a child cannot become its own group's parent");
  check(can_link(scene, {3, "output"}, {2, "root"}, &err) ==
            NodeLinkResult::kOk,
        "group.output can drive root.root");
  check(can_link(scene, {2, "output"}, {5, "material"}, &err) ==
            NodeLinkResult::kOk,
        "root.output can drive shape.material");
  add_constant(scene, 6, 1.0);
  scene.rebuild_index();
  check(can_link(scene, {6, "output"}, {4, "mask"}, &err) ==
            NodeLinkResult::kOk,
        "a texture can drive layer.mask");
  check(can_link(scene, {6, "output"}, {4, "parent"}, &err) ==
            NodeLinkResult::kTypeMismatch,
        "a texture cannot drive a layer parent");

  const NodeGraphLayout layout = layout_graph(scene);
  check(layout.find(2) && layout.find(3) && layout.find(4),
        "layer items are in the graph layout");
  check(std::string(layout.find(3)->family) == "layer",
        "layer items use the layer family");
  check(layout.input(4, "parent") && layout.input(4, "mask") &&
            layout.input(4, "texture"),
        "layer pins are projected");
}

void test_shape_resolution() {
  Scene scene;
  add_material(scene, 1, {0.2, 0.2, 0.2});
  add_root(scene, 2, 1);
  add_layer(scene, 3, 0, "top", "diffuseColor", 0.0, {0.1, 0.9, 0.2});
  auto& sphere = scene.add(4, "Sphere", "ball");
  (void)sphere;
  link(scene, 2, "output", 4, "material");
  scene.rebuild_index();

  PlanMaterial out;
  std::string err;
  check(resolve_shape_material(scene, *scene.get(4), {1, 1, 1}, &out, &err),
        err.c_str());
  check(near(eval_material_albedo(out, {0, 0, 0}), {0.1, 0.9, 0.2}),
        "a shape resolves the tree through the root link");
}

void test_group_blend() {
  Scene scene;
  add_material(scene, 1, {0.5, 0.5, 0.5});
  add_root(scene, 2, 1);
  auto& group = scene.add(3, kShaderTreeGroupType, "group");
  group.channel("order") = cflt(0.0);
  group.channel("blend") = cstr("multiply");
  group.channel("opacity") = cflt(1.0);
  link(scene, 2, "output", 3, "root");
  add_layer(scene, 4, 3, "mult", "diffuseColor", 0.0, {0.5, 0.5, 0.5});
  scene.rebuild_index();

  PlanMaterial out = compile(scene, 2);
  check(near(eval_material_albedo(out, {0, 0, 0}).x, 0.25),
        "a multiply group composes its child result");

  // Plan-time effects use the same group composition in the flattened copy.
  Scene plan;
  add_material(plan, 1, {0.5, 0.5, 0.5});
  plan.items.back().channel("transmission") = cflt(0.8);
  add_root(plan, 2, 1);
  auto& pg = plan.add(3, kShaderTreeGroupType, "glassgroup");
  pg.channel("order") = cflt(0.0);
  pg.channel("blend") = cstr("multiply");
  pg.channel("opacity") = cflt(1.0);
  link(plan, 2, "output", 3, "root");
  add_scalar_layer(plan, 4, 3, "half", "transmission", 0.0, 0.5);
  plan.rebuild_index();

  PlanMaterial plan_out = compile(plan, 2);
  check(near(plan_out.transmission, 0.4),
        "a multiply group composes a plan-time effect");
}

void test_texture_layers() {
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    auto& layer = scene.add(3, kShaderTreeLayerType, "paint");
    layer.channel("effect") = cstr("diffuseColor");
    layer.channel("order") = cflt(0.0);
    add_constant_texture(scene, 4, {0.5, 0.5, 0.5});
    link(scene, 4, "output", 3, "texture");
    scene.rebuild_index();

    PlanMaterial out = compile(scene, 2);
    check(near(eval_material_albedo(out, {0, 0, 0}), {0.5, 0.5, 0.5}),
          "a texture diffuseColor layer is evaluated per hit");
    check(out.layers->flattened.texture.kind == kTextureConstant,
          "the flattened fallback carries the top texture");
  }
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2}, 0.5);
    add_root(scene, 2, 1);
    auto& layer = scene.add(3, kShaderTreeLayerType, "rough");
    layer.channel("effect") = cstr("roughness");
    layer.channel("order") = cflt(0.0);
    add_constant_texture(scene, 4, {0.8, 0.8, 0.8});
    link(scene, 4, "output", 3, "texture");
    scene.rebuild_index();

    PlanMaterial out = compile(scene, 2);
    check(near(eval_material_roughness(out, {0, 0, 0}), 0.8),
          "a texture roughness layer is evaluated per hit");
  }
  {
    Scene scene;
    add_material(scene, 1, {0.2, 0.2, 0.2});
    add_root(scene, 2, 1);
    auto& layer = scene.add(3, kShaderTreeLayerType, "paint");
    layer.channel("effect") = cstr("diffuseColor");
    layer.channel("order") = cflt(0.0);
    add_constant_texture(scene, 4, {1, 1, 1});
    add_constant(scene, 5, 0.5);
    link(scene, 4, "output", 3, "texture");
    link(scene, 5, "output", 3, "mask");
    scene.rebuild_index();

    PlanMaterial out = compile(scene, 2);
    check(near(eval_material_albedo(out, {0, 0, 0}).x, 0.6),
          "a mask scales a texture layer's coverage");
  }
}

void test_cycles() {
  Scene scene;
  add_material(scene, 1, {0.2, 0.2, 0.2});
  add_root(scene, 2, 1);
  scene.add(3, kShaderTreeGroupType, "a");
  scene.add(4, kShaderTreeGroupType, "b");
  link(scene, 3, "output", 4, "parent");
  link(scene, 4, "output", 3, "parent");
  scene.rebuild_index();

  PlanMaterial out;
  std::string err;
  check(!compile_layer_tree(scene, *scene.get(2), &out, &err),
        "a parent cycle is a plan error");
  check(err.find("cycle") != std::string::npos,
        "the cycle error names the cause");
}

}  // namespace

int main() {
  test_enums();
  test_scene_version();
  test_empty_identity();
  test_order_and_normal();
  test_blends();
  test_opacity_and_mask();
  test_group_opacity();
  test_plan_time_effects();
  test_unknown_values();
  test_nodegraph();
  test_shape_resolution();
  test_group_blend();
  test_texture_layers();
  test_cycles();

  std::printf("layer_smoke: PASS (%d checks)\n", checks);
  return 0;
}
