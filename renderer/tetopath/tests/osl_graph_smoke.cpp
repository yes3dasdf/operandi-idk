// tetopath — F8a graph vocabulary and scalar plan-lowering gate
// (docs/design/65 §F8a).
//
// Two properties are pinned here:
//   1. every kind the reference noodles use is named, grouped and either
//      implemented (real ports) or refused with the phase that unlocks it;
//   2. the implemented slice really lowers: Value/Density and the math nodes
//      fold to a number in the plan, and a pattern-valued input is a loud
//      refusal rather than a silent fallback.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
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

// Resolve failures carry the plan's diagnostic; show it before the FAIL line.
void ok_resolved(bool condition, const std::string& err, const char* what) {
  if (!condition) std::printf("plan error: %s\n", err.c_str());
  ok(condition, what);
}

// The groups named by the design table, in order.
const char* const kGroups[] = {"Coordinates", "Values", "Math",
                               "Ramp",        "Bump",   "BSDF",
                               "Combine"};

bool known_group(const std::string& group) {
  for (const char* g : kGroups) {
    if (group == g) return true;
  }
  return false;
}

void set_float(Item& item, const char* channel, double value) {
  Channel& c = item.channel(channel);
  c.type = Channel::kFloat;
  c.f = value;
}

void link(Scene& scene, uint64_t from, const char* from_ch, uint64_t to,
          const char* to_ch) {
  scene.links.push_back(Link{{from, from_ch}, {to, to_ch}});
}

}  // namespace

int main() {
  size_t count = 0;
  const GraphVocabularyEntry* vocab = graph_vocabulary(&count);

  // 1 — the table is the F8a table plus the Divide/Relay follow-ups: 20
  //     kinds, all distinct.
  ok(vocab != nullptr, "the vocabulary table exists");
  ok(count == 20, "the vocabulary has the 20 kinds from design 65 F8a/67");

  std::set<std::string> types;
  for (size_t i = 0; i < count; ++i) {
    ok(vocab[i].type != nullptr && vocab[i].type[0] != '\0',
       "every row has a type");
    ok(types.insert(vocab[i].type).second, "vocabulary types are unique");
  }

  // 2 — every row is honest: grouped, family-assigned, and either implemented
  //     with a scalar port or refused with an F8 phase.
  size_t implemented = 0;
  size_t refused = 0;
  for (size_t i = 0; i < count; ++i) {
    const GraphVocabularyEntry& row = vocab[i];
    ok(known_group(row.group), "the group is one of the F8a groups");
    ok(row.family != nullptr && row.family[0] != '\0',
       "every kind has a layout family");
    ok(std::string(family_name(row.type)) == row.family,
       "family_name agrees with the row");
    ok(is_graph_vocabulary(row.type), "the kind is recognised");

    PortKind kind = PortKind::kTexture;
    if (row.refusal == nullptr) {
      ++implemented;
      ok(graph_vocabulary_refusal(row.type) == nullptr,
         "an implemented kind has no refusal");
      ok(output_port_kind(row.type, &kind),
         "an implemented kind has an output port");
      ok(kind == PortKind::kScalar, "the F8a slice is scalar");
      if (row.type == std::string("Value") ||
          row.type == std::string("Density")) {
        ok(!input_port_kind(row.type, "a", &kind),
           "a scalar source has no value input");
      } else if (row.type == std::string("Relay")) {
        ok(input_port_kind(row.type, "input", &kind) &&
               kind == PortKind::kScalar,
           "Relay exposes its scalar input");
        ok(!input_port_kind(row.type, "a", &kind),
           "Relay is not a math node");
      } else {
        ok(input_port_kind(row.type, "a", &kind) &&
               kind == PortKind::kScalar,
           "math exposes input a");
        ok(input_port_kind(row.type, "b", &kind) &&
               kind == PortKind::kScalar,
           "math exposes input b");
        const bool is_mix = row.type == std::string("Mix");
        ok(input_port_kind(row.type, "factor", &kind) == is_mix,
           "only Mix exposes a factor input");
      }
    } else {
      ++refused;
      ok(row.refusal[0] != '\0', "a refused kind states a reason");
      ok(std::string(row.refusal).rfind("F8", 0) == 0,
         "the refusal names the phase that unlocks it");
      ok(graph_vocabulary_refusal(row.type) == row.refusal,
         "the refusal lookup returns the row's reason");
      ok(!output_port_kind(row.type, &kind),
         "a refused kind has no output port");
      ok(!input_port_kind(row.type, "a", &kind),
         "a refused kind has no input port");
    }
  }
  ok(implemented == 10, "the Values and Math slice is 10 kinds");
  ok(refused == 10, "the remaining F8a vocabulary is still refused");

  // 3 — no vocabulary kind shadows an implemented node family.
  for (const char* built_in :
       {"Material", "MaterialOverride", "TexConstant", "TexChecker", "TexNoise",
        "TexImage", "TexScratches", "FloatValue", "TransformValue", "UvwProj",
        "Displacement", "RoundEdges", "MeshFile", "MeshRef", "Sphere", "Plane",
        "OslSdf", "SourceNode"}) {
    ok(!is_graph_vocabulary(built_in), "a built-in node kind is not vocabulary");
  }

  // 4 — unknown types are not vocabulary and have no reason.
  ok(!is_graph_vocabulary("NotANode"), "an unknown kind is not vocabulary");
  ok(graph_vocabulary_refusal("NotANode") == nullptr,
     "an unknown kind has no refusal reason");
  ok(std::string(family_name("NotANode")) == "scene",
     "an unknown kind keeps the scene family");

  // 5 — plan lowering: Multiply(Value 2, Density 4) -> RoundEdges.radius.
  {
    Scene scene;
    scene.add(1, "Material", "m");
    scene.add(2, "RoundEdges", "edges");
    scene.add(3, "Multiply", "mul");
    scene.add(4, "Value", "two");
    scene.add(5, "Density", "four");
    scene.rebuild_index();
    set_float(*scene.get(4), "value", 2.0);
    set_float(*scene.get(5), "value", 4.0);
    link(scene, 2, "output", 1, "roundEdges");
    link(scene, 3, "output", 2, "radius");
    link(scene, 4, "output", 3, "a");
    link(scene, 5, "output", 3, "b");

    PlanMaterial plan;
    std::string err;
    ok_resolved(resolve_material(scene, *scene.get(1), &plan, &err), err,
                "a scalar math chain resolves");
    ok(near(plan.round_edges, 8.0),
       "Multiply folds Value 2 x Density 4 into the radius");
  }

  // 6 — Mix folds with its factor channel.
  {
    Scene scene;
    scene.add(1, "Material", "m");
    scene.add(2, "RoundEdges", "edges");
    scene.add(3, "Mix", "mix");
    scene.add(4, "Value", "a");
    scene.add(5, "Value", "b");
    scene.rebuild_index();
    set_float(*scene.get(4), "value", 0.0);
    set_float(*scene.get(5), "value", 10.0);
    set_float(*scene.get(3), "factor", 0.25);
    link(scene, 2, "output", 1, "roundEdges");
    link(scene, 3, "output", 2, "radius");
    link(scene, 4, "output", 3, "a");
    link(scene, 5, "output", 3, "b");

    PlanMaterial plan;
    std::string err;
    ok_resolved(resolve_material(scene, *scene.get(1), &plan, &err), err,
                "a Mix chain resolves");
    ok(near(plan.round_edges, 2.5), "Mix folds a=0, b=10, factor=0.25 to 2.5");
  }

  // 7 — Divide folds with the same a/b ports.
  {
    Scene scene;
    scene.add(1, "Material", "m");
    scene.add(2, "RoundEdges", "edges");
    scene.add(3, "Divide", "div");
    scene.add(4, "Value", "a");
    scene.add(5, "Value", "b");
    scene.rebuild_index();
    set_float(*scene.get(4), "value", 8.0);
    set_float(*scene.get(5), "value", 2.0);
    link(scene, 2, "output", 1, "roundEdges");
    link(scene, 3, "output", 2, "radius");
    link(scene, 4, "output", 3, "a");
    link(scene, 5, "output", 3, "b");

    PlanMaterial plan;
    std::string err;
    ok_resolved(resolve_material(scene, *scene.get(1), &plan, &err), err,
                "a Divide chain resolves");
    ok(near(plan.round_edges, 4.0), "Divide folds a=8, b=2 to 4");
  }

  // 8 — Relay passes its input through without changing the value.
  {
    Scene scene;
    scene.add(1, "Material", "m");
    scene.add(2, "RoundEdges", "edges");
    scene.add(3, "Relay", "alias");
    scene.add(4, "Value", "source");
    scene.rebuild_index();
    set_float(*scene.get(4), "value", 6.0);
    link(scene, 2, "output", 1, "roundEdges");
    link(scene, 3, "output", 2, "radius");
    link(scene, 4, "output", 3, "input");

    PlanMaterial plan;
    std::string err;
    ok_resolved(resolve_material(scene, *scene.get(1), &plan, &err), err,
                "a Relay chain resolves");
    ok(near(plan.round_edges, 6.0), "Relay passes Value 6 through");
  }

  // 9 — a pattern-valued input is refused, not silently defaulted.
  {
    Scene scene;
    scene.add(1, "Material", "m");
    scene.add(2, "RoundEdges", "edges");
    scene.add(3, "Multiply", "mul");
    scene.add(4, "TextureCoordinate", "uv");
    scene.add(5, "Value", "b");
    scene.rebuild_index();
    set_float(*scene.get(5), "value", 4.0);
    link(scene, 2, "output", 1, "roundEdges");
    link(scene, 3, "output", 2, "radius");
    link(scene, 4, "output", 3, "a");
    link(scene, 5, "output", 3, "b");

    PlanMaterial plan;
    std::string err;
    ok_resolved(!resolve_material(scene, *scene.get(1), &plan, &err), err,
                "a pattern-valued scalar input is refused");
    ok(err.find("scalar links accept") != std::string::npos,
       "the refusal names the accepted scalar sources");
  }

  std::printf("osl_graph_smoke: %d checks\n", checks);
  return 0;
}
