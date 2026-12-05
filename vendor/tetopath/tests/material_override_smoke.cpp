// tetopath — MaterialOverride gate: node-level shader-tree overrides resolve
// through the material chain, replace only authored channels, inherit the rest,
// pass through when disabled, and stay wired through the closed port table.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "tetopath/material.h"
#include "tetopath/nodegraph.h"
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

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }
bool near3(const Vec3& a, const Vec3& b) {
  return near(a.x, b.x) && near(a.y, b.y) && near(a.z, b.z);
}

Channel cstr(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}
Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}
Channel ccolor(const Vec3& v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}
Channel cbool_v(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}

Item& add(Scene& scene, uint64_t id, const char* type, const char* name) {
  Item& item = scene.add(id, type, name);
  scene.rebuild_index();
  return item;
}

void link(Scene& scene, uint64_t from, const char* from_ch, uint64_t to,
          const char* to_ch) {
  Link l;
  l.from = {from, from_ch};
  l.to = {to, to_ch};
  scene.links.push_back(l);
}

struct Fixture {
  Scene scene;
  uint64_t shape = 1;
  uint64_t base = 2;
  uint64_t override = 3;

  Fixture() {
    add(scene, shape, "Sphere", "Ball");
    Item& material = add(scene, base, "Material", "Base Metal");
    material.channel("model") = cstr("Metal");
    material.channel("albedo") = ccolor({0.9, 0.6, 0.2});
    material.channel("roughness") = cflt(0.35);
    material.channel("emissionColor") = ccolor({1.0, 0.5, 0.25});
    material.channel("emissionWeight") = cflt(2.0);

    Item& over = add(scene, override, "MaterialOverride", "Roughness Cog");
    // No native channels authored: an override with only a base link must be
    // an exact pass-through.
    over.channel("enabled") = cbool_v(true);

    link(scene, base, "output", override, "material");
    link(scene, override, "output", shape, "material");
  }

  Item& item(uint64_t id) { return *scene.get(id); }
};

}  // namespace

int main() {
  // 1 — a bare override is a pass-through of the upstream material.
  {
    Fixture f;
    PlanMaterial plan;
    std::string err;
    ok(resolve_shape_material(f.scene, f.item(f.shape), {0.5, 0.5, 0.5},
                              &plan, &err),
       "shape -> override -> material resolves");
    ok(plan.model == kMaterialMetal, "base model is inherited");
    ok(near3(plan.albedo, {0.9, 0.6, 0.2}), "base albedo is inherited");
    ok(near(plan.roughness, 0.35), "base roughness is inherited");
    ok(near(plan.emission_weight, 2.0), "base emission is inherited");
  }

  // 2 — an authored scalar replaces only its own channel.
  {
    Fixture f;
    f.item(f.override).channel("roughness") = cflt(0.08);
    PlanMaterial plan;
    std::string err;
    ok(resolve_material_node(f.scene, f.item(f.override), &plan, &err),
       "override resolves directly");
    ok(near(plan.roughness, 0.08), "override roughness replaces the base");
    ok(near3(plan.albedo, {0.9, 0.6, 0.2}), "un-authored albedo is inherited");
    ok(near(plan.emission_weight, 2.0), "un-authored emission is inherited");
  }

  // 3 — an authored inline albedo removes an inherited albedo texture.
  {
    Fixture f;
    Item& checker = add(f.scene, 4, "TexChecker", "Tiles");
    checker.channel("colorA") = ccolor({1.0, 0.0, 0.0});
    checker.channel("colorB") = ccolor({0.0, 0.0, 1.0});
    link(f.scene, 4, "output", f.base, "albedo");
    f.item(f.override).channel("albedo") = ccolor({0.1, 0.8, 0.3});
    PlanMaterial plan;
    std::string err;
    ok(resolve_material_node(f.scene, f.item(f.override), &plan, &err),
       "inline albedo override resolves");
    ok(plan.texture.kind == kTextureNone,
       "inline albedo replaces the inherited texture");
    ok(near3(plan.albedo, {0.1, 0.8, 0.3}), "override albedo wins");
  }

  // 4 — an authored texture link replaces the inherited texture.
  {
    Fixture f;
    Item& checker = add(f.scene, 4, "TexChecker", "Cog Tiles");
    checker.channel("colorA") = ccolor({0.2, 0.4, 0.6});
    checker.channel("colorB") = ccolor({0.6, 0.4, 0.2});
    link(f.scene, 4, "output", f.override, "albedo");
    PlanMaterial plan;
    std::string err;
    ok(resolve_material_node(f.scene, f.item(f.override), &plan, &err),
       "texture-linked albedo override resolves");
    ok(plan.texture.kind == kTextureChecker,
       "override texture replaces the inherited texture");
    ok(near3(plan.texture.color_a, {0.2, 0.4, 0.6}),
       "override texture parameters are authored by the cog");
  }

  // 5 — disabled is an exact pass-through, even with authored channels.
  {
    Fixture f;
    f.item(f.override).channel("roughness") = cflt(0.01);
    f.item(f.override).channel("albedo") = ccolor({1, 0, 1});
    f.item(f.override).channel("enabled") = cbool_v(false);
    PlanMaterial plan;
    std::string err;
    ok(resolve_material_node(f.scene, f.item(f.override), &plan, &err),
       "disabled override still resolves its base");
    ok(near(plan.roughness, 0.35), "disabled override does not replace roughness");
    ok(near3(plan.albedo, {0.9, 0.6, 0.2}),
       "disabled override does not replace albedo");
  }

  // 6 — a missing base link is a loud plan error.
  {
    Fixture f;
    f.scene.links.clear();
    link(f.scene, f.override, "output", f.shape, "material");
    PlanMaterial plan;
    std::string err;
    ok(!resolve_shape_material(f.scene, f.item(f.shape), {0.5, 0.5, 0.5},
                               &plan, &err),
       "override without a base link fails");
    ok(err.find("base Material") != std::string::npos,
       "the missing-base error names the required link");
  }

  // 7 — a chain of overrides folds in order; the nearest override wins.
  {
    Fixture f;
    Item& second = add(f.scene, 4, "MaterialOverride", "Emission Cog");
    second.channel("roughness") = cflt(0.6);
    second.channel("emissionWeight") = cflt(4.0);
    f.scene.links.clear();
    link(f.scene, f.base, "output", f.override, "material");
    link(f.scene, f.override, "output", 4, "material");
    link(f.scene, 4, "output", f.shape, "material");
    f.item(f.override).channel("roughness") = cflt(0.08);
    PlanMaterial plan;
    std::string err;
    ok(resolve_shape_material(f.scene, f.item(f.shape), {0.5, 0.5, 0.5},
                              &plan, &err),
       "two-level override chain resolves");
    ok(near(plan.roughness, 0.6), "nearest override wins");
    ok(near(plan.emission_weight, 4.0), "later override replaces emission");
    ok(near3(plan.albedo, {0.9, 0.6, 0.2}), "base albedo still inherited");
  }

  // 8 — transmission and fake shadows are part of the override set.
  {
    Fixture f;
    f.item(f.override).channel("ior") = cflt(1.33);
    f.item(f.override).channel("transmission") = cflt(0.75);
    f.item(f.override).channel("fakeShadows") = cbool_v(true);
    PlanMaterial plan;
    std::string err;
    ok(resolve_material_node(f.scene, f.item(f.override), &plan, &err),
       "transmission override resolves");
    ok(near(plan.ior, 1.33), "override IOR wins");
    ok(near(plan.transmission, 0.75), "override transmission wins");
    ok(plan.fake_shadows, "override fake shadows wins");
  }

  // 9 — a self-referential override is caught by the chain guard instead of
  // recursing forever.
  {
    Fixture f;
    f.scene.links.clear();
    link(f.scene, f.override, "output", f.override, "material");
    link(f.scene, f.override, "output", f.shape, "material");
    PlanMaterial plan;
    std::string err;
    ok(!resolve_shape_material(f.scene, f.item(f.shape), {0.5, 0.5, 0.5},
                               &plan, &err),
       "cyclic override chain fails");
    ok(err.find("deeper than 32") != std::string::npos,
       "the cycle guard reports the depth limit");
  }

  // 10 — the node graph exposes the cog on the material column with its base
  // link and the three texture inputs, and accepts the material chain.
  {
    Fixture f;
    const NodeGraphLayout layout = layout_graph(f.scene);
    const GraphNode* const cog = layout.find(f.override);
    ok(cog != nullptr, "override is a graph node");
    ok(cog->family == std::string("material"), "override uses the material family");
    ok(cog->column == 2, "override sits in the material column");
    ok(cog->outputs.size() == 1 && cog->outputs[0].kind == PortKind::kMaterial,
       "override output is a material pin");
    ok(layout.input(f.override, "material") != nullptr,
       "override has the required material input");
    ok(layout.input(f.override, "albedo") != nullptr,
       "override has an albedo texture input");
    ok(layout.input(f.override, "roughness") != nullptr,
       "override has a roughness texture input");
    ok(layout.input(f.override, "specular") != nullptr,
       "override has a specular texture input");
    ok(layout.input(f.override, "roundEdges") != nullptr,
       "override has a round-edges input");

    std::string err;
    ok(can_link(f.scene, {f.base, "output"}, {f.override, "material"}, &err) ==
           NodeLinkResult::kOk,
       "Material.output -> override.material is allowed");
    Item& checker = add(f.scene, 5, "TexChecker", "Cog Checker");
    checker.channel("colorA") = ccolor({1, 1, 1});
    ok(can_link(f.scene, {5, "output"}, {f.override, "roughness"}, &err) ==
           NodeLinkResult::kOk,
       "TexChecker.output -> override.roughness is allowed");
    ok(can_link(f.scene, {f.override, "output"}, {f.shape, "material"}, &err) ==
           NodeLinkResult::kOk,
       "override.output -> shape.material is allowed");
  }

  std::printf("%d material-override checks\n", checks);
  return 0;
}
