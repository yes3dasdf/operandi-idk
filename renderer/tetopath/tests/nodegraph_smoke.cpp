// tetopath — Phase 5d node-editor gate: layout determinism, the closed port table,
// link validation/replacement, unlink, fingerprint integration, and plan
// resolution of edits.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/live.h"
#include "tetopath/material.h"
#include "tetopath/nodegraph.h"
#include "tetopath/plan.h"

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

bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

const GraphNode* node(const NodeGraphLayout& layout, uint64_t id) {
  const GraphNode* n = layout.find(id);
  if (!n) {
    std::printf("FAIL: node %llu is absent\n", (unsigned long long)id);
    std::exit(1);
  }
  return n;
}

const Link* link_into_channel(const Scene& scene, uint64_t id,
                              const std::string& channel) {
  return scene.link_into(OutRef{id, channel});
}

size_t link_count_into(const Scene& scene, uint64_t id,
                       const std::string& channel) {
  size_t count = 0;
  for (const Link& link : scene.links)
    if (link.to.id == id && link.to.ch == channel) ++count;
  return count;
}

bool plan_ok(Scene& scene) {
  EnginePlan plan;
  std::string err;
  build_engine_plan(scene, "", &plan, &err);
  if (!plan.error.empty()) {
    std::printf("plan failed: %s\n", plan.error.c_str());
    return false;
  }
  return true;
}

Channel make_color(double r, double g, double b) {
  Channel c;
  c.type = Channel::kColor;
  c.v = Vec3{r, g, b};
  return c;
}

}  // namespace

int main() {
  // 1 — port table is closed to what the plan consumes.
  PortKind kind;
  ok(output_port_kind("Material", &kind) && kind == PortKind::kMaterial,
     "Material has a material output");
  ok(output_port_kind("TexChecker", &kind) && kind == PortKind::kTexture,
     "textures have a texture output");
  ok(!output_port_kind("Sphere", &kind), "shapes have no output");
  ok(!output_port_kind("KernelSettings", &kind),
     "kernel settings have no output");
  ok(input_port_kind("Material", "albedo", &kind) &&
         kind == PortKind::kTexture,
     "Material.albedo is a texture input");
  ok(input_port_kind("Material", "roughness", &kind) &&
         kind == PortKind::kTexture,
     "Material.roughness is a texture input");
  ok(input_port_kind("Material", "bump", &kind) &&
         kind == PortKind::kTexture,
     "Material.bump is a texture input");
  ok(input_port_kind("Material", "normal", &kind) &&
         kind == PortKind::kTexture,
     "Material.normal is a texture input");
  ok(input_port_kind("Material", "coatingBump", &kind) &&
         kind == PortKind::kTexture,
     "Material.coatingBump is a texture input");
  ok(input_port_kind("Material", "coatingNormal", &kind) &&
         kind == PortKind::kTexture,
     "Material.coatingNormal is a texture input");
  ok(input_port_kind("Material", "sourceTransmissionColor", &kind) &&
         kind == PortKind::kInert,
     "Standard Surface transmission color is an inert import pin");
  ok(input_port_kind("Material", "specularColor", &kind) &&
         kind == PortKind::kInert,
     "Standard Surface specular color is an inert import pin");
  ok(input_port_kind("Material", "emissionColor", &kind) &&
         kind == PortKind::kInert,
     "Standard Surface emission color is an inert import pin");
  ok(input_port_kind("Sphere", "material", &kind) &&
         kind == PortKind::kMaterial,
     "Sphere.material is a material input");
  ok(input_port_kind("Plane", "material", &kind), "Plane.material is an input");
  ok(input_port_kind("MeshRef", "material", &kind), "MeshRef.material is an input");
  ok(!input_port_kind("Material", "model", &kind),
     "Material.model is not a linkable input");
  ok(!input_port_kind("KernelSettings", "mode", &kind),
     "kernel channels are not graph inputs");
  ok(input_port_kind("TexScratches", "frequency", &kind) &&
         kind == PortKind::kScalar,
     "Scratches.frequency is a scalar input");
  ok(input_port_kind("TexScratches", "transform", &kind) &&
         kind == PortKind::kTransform,
     "Scratches.transform is a transform input");
  ok(input_port_kind("TexScratches", "projection", &kind) &&
         kind == PortKind::kProjection,
     "Scratches.projection is a projection input");
  ok(input_port_kind("Displacement", "amount", &kind) &&
         kind == PortKind::kScalar,
     "Displacement.amount is a scalar input");
  ok(output_port_kind("Displacement", &kind) &&
         kind == PortKind::kDisplacement,
     "Displacement has a displacement output");
  ok(output_port_kind("RoundEdges", &kind) &&
         kind == PortKind::kRoundEdges,
     "RoundEdges has a round-edges output");
  ok(std::string(port_kind_name(PortKind::kMaterial)) == "material",
     "port kind names are stable");
  ok(std::string(family_name("TexNoise")) == "texture", "texture family");
  ok(std::string(family_name("Material")) == "material", "material family");
  ok(std::string(family_name("MeshRef")) == "shape", "shape family");
  ok(std::string(family_name("Camera")) == "scene", "scene family");
  ok(output_port_kind("ShaderTreeRoot", &kind) &&
         kind == PortKind::kMaterial,
     "the layer root compiles to a material output");
  ok(output_port_kind("ShaderTreeGroup", &kind) && kind == PortKind::kLayer,
     "groups expose a layer output");
  ok(output_port_kind("ShaderTreeLayer", &kind) && kind == PortKind::kLayer,
     "layers expose a layer output");
  ok(input_port_kind("ShaderTreeRoot", "root", &kind) &&
         kind == PortKind::kLayer,
     "the root accepts a top-level layer");
  ok(input_port_kind("ShaderTreeGroup", "parent", &kind) &&
         kind == PortKind::kLayer,
     "groups accept a layer parent");
  ok(input_port_kind("ShaderTreeGroup", "mask", &kind) &&
         kind == PortKind::kTexture,
     "groups accept a texture mask");
  ok(input_port_kind("ShaderTreeLayer", "texture", &kind) &&
         kind == PortKind::kTexture,
     "layers accept a value texture");
  ok(input_port_kind("ShaderTreeLayer", "mask", &kind) &&
         kind == PortKind::kTexture,
     "layers accept a texture mask");
  ok(input_port_kind("ChromaAberration", "mask", &kind) &&
         kind == PortKind::kTexture,
     "PF5: chroma aberration accepts the mask texture pin");
  ok(!input_port_kind("ChromaAberration", "amount", &kind),
     "PF5: the chroma amount stays an inline channel");
  ok(std::string(port_kind_name(PortKind::kLayer)) == "layer",
     "layer port kind name is stable");
  ok(std::string(family_name("ShaderTreeRoot")) == "layer", "layer family");
  ok(std::string(family_name("ShaderTreeLayer")) == "layer",
     "layer item family");

  // 2 — layout of the material showcase.
  Scene scene = make_material_scene();
  NodeGraphLayout layout = layout_graph(scene);
  ok(layout.nodes.size() == scene.items.size(), "one node per item");
  ok(layout.width == 2 * nodegraph::kMargin +
                          nodegraph::kColumns * nodegraph::kNodeWidth +
                          (nodegraph::kColumns - 1) * nodegraph::kColumnGap,
     "layout width covers the four columns");
  ok(layout.height > 0.0f, "layout has a height");

  std::set<uint64_t> ids;
  for (const GraphNode& n : layout.nodes) {
    ok(ids.insert(n.id).second, "node ids are unique");
    ok(n.x >= 0.0f && n.y >= 0.0f, "nodes start inside the canvas");
    ok(n.x + n.w <= layout.width + 1e-4f, "node fits the layout width");
    ok(n.y + n.h <= layout.height + 1e-4f, "node fits the layout height");
  }
  for (const Item& item : scene.items)
    ok(layout.find(item.id) != nullptr, "every item has a node");

  ok(node(layout, 1)->column == 0, "kernel settings are in the scene column");
  ok(node(layout, 2)->column == 0, "camera is in the scene column");
  ok(node(layout, 9)->column == 1, "checker is in the texture column");
  ok(node(layout, 10)->column == 1, "noise is in the texture column");
  ok(node(layout, 7)->column == 2, "gold is in the material column");
  ok(node(layout, 8)->column == 2, "tiles is in the material column");
  ok(node(layout, 5)->column == 3, "sphere is in the shape column");
  ok(node(layout, 6)->column == 3, "floor is in the shape column");

  // 3 — pin tables.
  const GraphNode* gold = node(layout, 7);
  ok(gold->inputs.size() == 9, "Material has nine inputs");
  ok(gold->outputs.size() == 1, "Material has one output");
  ok(gold->outputs[0].channel == "output" &&
         gold->outputs[0].kind == PortKind::kMaterial,
     "Material.output is a material pin");
  ok(gold->inputs[0].channel == "albedo" &&
         gold->inputs[1].channel == "roughness" &&
         gold->inputs[2].channel == "specular" &&
         gold->inputs[3].channel == "bump" &&
         gold->inputs[4].channel == "normal" &&
         gold->inputs[5].channel == "coatingBump" &&
         gold->inputs[6].channel == "coatingNormal" &&
         gold->inputs[7].channel == "displacement" &&
         gold->inputs[8].channel == "roundEdges",
     "Material inputs are ordered albedo/roughness/specular/detail/displacement/roundEdges");
  ok(gold->inputs[7].kind == PortKind::kDisplacement,
     "Material.displacement has the displacement kind");
  ok(gold->inputs[8].kind == PortKind::kRoundEdges,
     "Material.roundEdges has the round-edges kind");
  ok(gold->inputs[1].connected, "gold.roughness is connected");
  ok(!gold->inputs[0].connected && !gold->inputs[2].connected,
     "gold albedo/specular are unlinked");
  ok(gold->outputs[0].connected, "gold.output feeds a shape");

  const GraphNode* checker = node(layout, 9);
  ok(checker->inputs.empty(), "textures have no inputs");
  ok(checker->outputs.size() == 1, "textures have one output");
  ok(checker->outputs[0].kind == PortKind::kTexture,
     "texture output has the texture kind");
  ok(checker->outputs[0].connected, "checker feeds a material");
  ok(node(layout, 10)->outputs[0].connected, "noise feeds a material");

  const GraphNode* sphere = node(layout, 5);
  ok(sphere->inputs.size() == 1 &&
         sphere->inputs[0].channel == "material" &&
         sphere->inputs[0].kind == PortKind::kMaterial,
     "Sphere has one material input");
  ok(sphere->inputs[0].connected, "sphere.material is connected");
  ok(sphere->outputs.empty(), "shapes have no outputs");
  ok(node(layout, 1)->inputs.empty() && node(layout, 1)->outputs.empty(),
     "kernel settings have no pins");

  const GraphNode* tiles = node(layout, 8);
  ok(tiles->inputs[0].connected && tiles->inputs[1].connected,
     "tiles albedo and roughness are connected");
  ok(!tiles->inputs[2].connected, "tiles specular is unlinked");

  // 4 — edges mirror document links; geometry encloses the pins.
  ok(layout.edges.size() == scene.links.size(), "one edge per document link");
  for (const GraphEdge& edge : layout.edges) {
    ok(layout.output(edge.from, edge.from_channel) != nullptr,
       "edge source is a real output pin");
    ok(layout.input(edge.to, edge.to_channel) != nullptr,
       "edge target is a real input pin");
  }
  bool saw_checker_to_tiles = false;
  for (const GraphEdge& edge : layout.edges) {
    if (edge.from == 9 && edge.from_channel == "output" && edge.to == 8 &&
        edge.to_channel == "albedo")
      saw_checker_to_tiles = true;
  }
  ok(saw_checker_to_tiles, "checker -> tiles.albedo is drawn");
  for (const GraphNode& n : layout.nodes) {
    for (const NodePort& pin : n.inputs) {
      ok(pin.x == n.x, "input pins sit on the left edge");
      ok(pin.y > n.y && pin.y < n.y + n.h, "input pins sit inside the node");
    }
    for (const NodePort& pin : n.outputs) {
      ok(pin.x == n.x + n.w, "output pins sit on the right edge");
      ok(pin.y > n.y && pin.y < n.y + n.h, "output pins sit inside the node");
    }
  }

  // 5 — no overlap within a column, and geometry is deterministic.
  for (int column = 0; column < nodegraph::kColumns; ++column) {
    std::vector<const GraphNode*> column_nodes;
    for (const GraphNode& n : layout.nodes)
      if (n.column == column) column_nodes.push_back(&n);
    for (size_t i = 1; i < column_nodes.size(); ++i) {
      const GraphNode* previous = column_nodes[i - 1];
      const GraphNode* current = column_nodes[i];
      ok(previous->y + previous->h <= current->y + 1e-4f,
         "column nodes do not overlap");
    }
  }
  NodeGraphLayout again = layout_graph(scene);
  ok(again.nodes.size() == layout.nodes.size(), "layout is stable in count");
  for (size_t i = 0; i < layout.nodes.size(); ++i) {
    ok(near(again.nodes[i].x, layout.nodes[i].x) &&
           near(again.nodes[i].y, layout.nodes[i].y) &&
           near(again.nodes[i].w, layout.nodes[i].w) &&
           near(again.nodes[i].h, layout.nodes[i].h),
       "layout geometry is deterministic");
  }

  // 6 — clone safety (the render worker's detached copy).
  Scene cloned = clone_scene(scene);
  NodeGraphLayout cloned_layout = layout_graph(cloned);
  ok(cloned_layout.nodes.size() == layout.nodes.size(),
     "clone lays out the same node count");
  ok(cloned_layout.edges.size() == layout.edges.size(),
     "clone lays out the same edge count");

  // 7 — the untouched showcase still builds; edits below assume a valid plan.
  ok(plan_ok(scene), "the material showcase builds an engine plan");

  // 8 — a valid texture link, replacement, and plan resolution.
  Scene edited = clone_scene(scene);
  Item& red = edited.add(12, "TexConstant", "red");
  red.channel("value") = make_color(0.9, 0.1, 0.05);
  edited.rebuild_index();

  OutRef red_out{12, "output"};
  OutRef gold_albedo{7, "albedo"};
  ok(can_link(edited, red_out, gold_albedo, nullptr) == NodeLinkResult::kOk,
     "texture -> material.albedo is allowed");
  bool replaced = true;
  ok(link_nodes(&edited, red_out, gold_albedo, &replaced, nullptr) ==
         NodeLinkResult::kOk,
     "texture link succeeds");
  ok(!replaced, "a fresh input is not reported as replaced");
  ok(link_count_into(edited, 7, "albedo") == 1, "one link into gold.albedo");
  ok(link_into_channel(edited, 7, "albedo") &&
         link_into_channel(edited, 7, "albedo")->from.id == 12,
     "gold.albedo now comes from the constant");

  const Item* gold_item = edited.find_first("Material");
  PlanMaterial material;
  std::string err;
  ok(resolve_material(edited, *gold_item, &material, &err),
     "edited material resolves through the plan");
  ok(material.texture.kind == kTextureConstant,
     "linked constant texture reaches the plan");
  ok(near(float(material.texture.color_a.x), 0.9f),
     "linked texture color reaches the plan");

  // The B3 detail pins are real link targets, not decorative slots.
  OutRef gold_bump{7, "bump"};
  ok(can_link(edited, red_out, gold_bump, nullptr) == NodeLinkResult::kOk,
     "texture -> material.bump is allowed");
  ok(link_nodes(&edited, red_out, gold_bump, nullptr, nullptr) ==
         NodeLinkResult::kOk,
     "texture -> material.bump link succeeds");
  ok(resolve_material(edited, *gold_item, &material, &err) &&
         material.bump_texture.kind == kTextureConstant,
     "linked bump texture reaches the plan");
  ok(plan_ok(edited), "edited scene still builds an engine plan");

  // 9 — replacement keeps exactly one link and the old source is gone.
  const size_t links_before_replace = edited.links.size();
  OutRef checker_out{9, "output"};
  ok(link_nodes(&edited, checker_out, gold_albedo, &replaced, nullptr) ==
         NodeLinkResult::kOk,
     "linking a connected input succeeds");
  ok(replaced, "replacement is reported");
  ok(edited.links.size() == links_before_replace,
     "replacement does not add a second link");
  ok(link_count_into(edited, 7, "albedo") == 1,
     "replacement leaves exactly one link");
  ok(link_into_channel(edited, 7, "albedo")->from.id == 9,
     "replacement changes the source");
  ok(plan_ok(edited), "replacement still builds an engine plan");

  // 10 — refusals.
  OutRef gold_out{7, "output"};
  OutRef tiles_albedo{8, "albedo"};
  OutRef floor_material{6, "material"};
  OutRef sphere_roughness{5, "roughness"};
  OutRef sphere_material{5, "material"};
  OutRef empty{999, "output"};
  OutRef missing_target{999, "material"};
  const uint64_t before_refusal = fingerprint_scene(edited).hash;
  const size_t links_before_refusal = edited.links.size();
  ok(can_link(edited, gold_out, tiles_albedo, nullptr) ==
         NodeLinkResult::kTypeMismatch,
     "material -> material.albedo is a type mismatch");
  ok(link_nodes(&edited, gold_out, tiles_albedo, nullptr, nullptr) ==
         NodeLinkResult::kTypeMismatch,
     "mismatched link is refused");
  ok(can_link(edited, checker_out, floor_material, nullptr) ==
         NodeLinkResult::kTypeMismatch,
     "texture -> shape.material is a type mismatch");
  ok(can_link(edited, gold_out, gold_albedo, nullptr) ==
         NodeLinkResult::kSameNode,
     "an item cannot link to itself");
  OutRef checker_color{9, "colorA"};
  ok(can_link(edited, checker_color, tiles_albedo, nullptr) ==
         NodeLinkResult::kNotAnOutput,
     "non-output source channels are refused");
  ok(can_link(edited, gold_out, sphere_roughness, nullptr) ==
         NodeLinkResult::kNotAnInput,
     "non-input target channels are refused");
  ok(can_link(edited, empty, sphere_material, nullptr) ==
         NodeLinkResult::kUnknownSource,
     "unknown source is refused");
  ok(can_link(edited, gold_out, missing_target, nullptr) ==
         NodeLinkResult::kUnknownTarget,
     "unknown target is refused");
  ok(fingerprint_scene(edited).hash == before_refusal &&
         edited.links.size() == links_before_refusal,
     "refused edits leave the document untouched");

  // 11 — nested texture inputs stay refused (the plan's rule).
  Scene nested = clone_scene(scene);
  Link manual;
  manual.from = {9, "output"};
  manual.to = {10, "colorA"};
  nested.links.push_back(manual);
  ok(can_link(nested, {10, "output"}, gold_albedo, nullptr) ==
         NodeLinkResult::kNestedTexture,
     "a texture with an incoming link cannot feed a material");
  const size_t nested_links = nested.links.size();
  ok(link_nodes(&nested, {10, "output"}, gold_albedo, nullptr, nullptr) ==
         NodeLinkResult::kNestedTexture,
     "nested texture edits are refused");
  ok(nested.links.size() == nested_links,
     "nested refusal leaves links untouched");

  // 12 — material -> shape links and replacement of a shape assignment.
  Scene shapes = clone_scene(scene);
  OutRef tiles_out{8, "output"};
  ok(can_link(shapes, tiles_out, floor_material, nullptr) ==
         NodeLinkResult::kOk,
     "Material.output -> Plane.material is allowed");
  bool replaced_shape = false;
  ok(link_nodes(&shapes, tiles_out, floor_material, &replaced_shape, nullptr) ==
         NodeLinkResult::kOk,
     "material assignment links succeed");
  ok(replaced_shape, "the existing floor assignment is replaced");
  ok(link_count_into(shapes, 6, "material") == 1,
     "a shape keeps one material link");
  ok(link_into_channel(shapes, 6, "material")->from.id == 8,
     "the shape assignment points at the new material");
  ok(link_nodes(&shapes, gold_out, floor_material, &replaced_shape, nullptr) ==
         NodeLinkResult::kOk,
     "a shape assignment can be replaced");
  ok(link_into_channel(shapes, 6, "material")->from.id == 7,
     "the replacement changes the material");
  ok(plan_ok(shapes), "shape assignment edits still build an engine plan");

  // 13 — unlink, relink, and fingerprint round-trip.
  Scene unlinked = clone_scene(scene);
  const uint64_t start_hash = fingerprint_scene(unlinked).hash;
  ok(unlink_input(&unlinked, tiles_albedo, nullptr) == NodeLinkResult::kOk,
     "unlinking a connected input succeeds");
  ok(link_count_into(unlinked, 8, "albedo") == 0,
     "unlink removes the incoming link");
  ok(fingerprint_scene(unlinked).hash != start_hash,
     "unlink changes the fingerprint");
  ok(plan_ok(unlinked), "unlinked scene still builds an engine plan");
  ok(unlink_input(&unlinked, tiles_albedo, nullptr) ==
         NodeLinkResult::kNoLink,
     "unlinking an unconnected input reports kNoLink");
  OutRef tiles_model{8, "model"};
  ok(unlink_input(&unlinked, tiles_model, nullptr) ==
         NodeLinkResult::kNotAnInput,
     "unlinking a non-input is refused");
  ok(unlink_input(&unlinked, missing_target, nullptr) ==
         NodeLinkResult::kUnknownTarget,
     "unlinking an unknown target is refused");
  ok(link_nodes(&unlinked, checker_out, tiles_albedo, nullptr, nullptr) ==
         NodeLinkResult::kOk,
     "the unlinked input can be linked again");
  ok(link_count_into(unlinked, 8, "albedo") == 1 &&
         link_into_channel(unlinked, 8, "albedo")->from.id == 9,
     "relinking restores exactly one incoming link");

  // 14 — the Mesh IO source link the Add Node library subchains author.
  Scene mesh_io;
  Item& mesh_file = mesh_io.add(1, "MeshFile", "teapot.obj");
  mesh_file.channel("output").type = Channel::kString;
  mesh_file.channel("output").s = "tests/utah_teapot.obj";
  Item& mesh_ref = mesh_io.add(2, "MeshRef", "teapot");
  mesh_ref.channel("meshFile").type = Channel::kString;
  mesh_ref.channel("meshFile").s = "tests/utah_teapot.obj";
  mesh_io.rebuild_index();
  ok(output_port_kind("MeshFile", &kind) && kind == PortKind::kMeshFile,
     "MeshFile has a mesh-file output");
  ok(input_port_kind("MeshRef", "meshFile", &kind) &&
         kind == PortKind::kMeshFile,
     "MeshRef.meshFile is a mesh-file input");
  ok(can_link(mesh_io, {1, "output"}, {2, "meshFile"}, nullptr) ==
         NodeLinkResult::kOk,
     "MeshFile -> MeshRef.meshFile is allowed");
  ok(can_link(mesh_io, {2, "meshFile"}, {1, "output"}, nullptr) !=
         NodeLinkResult::kOk,
     "the mesh-file link is one-way");

  // 15 — empty scene.
  Scene bare;
  NodeGraphLayout bare_layout = layout_graph(bare);
  ok(bare_layout.nodes.empty(), "an empty scene has no nodes");
  ok(near(bare_layout.height, 2.0f * nodegraph::kMargin),
     "an empty scene keeps margin height");

  std::printf("nodegraph_smoke: %d checks\n", checks);
  return 0;
}
