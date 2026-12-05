// tetopath — OSL source to native node graph seed (docs/design/67).
//
// The gate pins the honest "OSL source -> node representation" slice: numeric
// scalar parameters become Value nodes, straight-line locals become named
// Value/math/Relay nodes, and a body using mix/min/max and + - * / lowers to
// the existing F8a node families. Pass-through outputs use the Relay family, not a
// fake math node. Everything outside the slice is a located refusal, never a
// partial graph.
//
// The external reference is the MIT-licensed appleseed `as_float_mix.osl` from
// <shader-library> (see docs/design/67); the inline sources below are
// authored for this gate and exercise the same shapes without copying it.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "osl/frontend/frontend.h"
#include "tetopath/material.h"
#include "tetopath/nodegraph.h"
#include "tetopath/osl_source_graph.h"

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

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

Item* by_name(Scene& scene, const std::string& name) {
  for (Item& item : scene.items) {
    if (item.name == name) return &item;
  }
  return nullptr;
}

const Item* link_source(const Scene& scene, uint64_t to, const std::string& ch) {
  const Link* link = scene.link_into({to, ch});
  return link ? scene.get(link->from.id) : nullptr;
}

std::string build(const std::string& source, const std::string& path,
                  Scene* scene, OslSourceGraphInfo* info) {
  std::string err;
  if (!build_osl_source_graph(source, path, scene, info, &err)) return err;
  return {};
}

void expect_refusal(const std::string& source, const std::string& path,
                    const std::string& needle, const std::string& what) {
  Scene scene;
  OslSourceGraphInfo info;
  const std::string err = build(source, path, &scene, &info);
  ok(!err.empty(), what + ": source is refused");
  ok(err.find(needle) != std::string::npos,
     what + ": refusal mentions '" + needle + "' (got '" + err + "')");
  ok(scene.items.empty(), what + ": a refusal leaves no partial graph");
}

void test_mix() {
  const std::string source = R"OSL(
shader test_mix(
    float A = 0.0,
    float B = 10.0,
    float Factor = 0.25,
    output float Result = 0.0)
{
    Result = mix(A, B, Factor);
}
)OSL";
  Scene scene;
  OslSourceGraphInfo info;
  const std::string err = build(source, "test_mix.osl", &scene, &info);
  ok(err.empty(), "mix shader builds: " + err);
  ok(info.shader_name == "test_mix", "source shader name is reflected");
  ok(info.role == "pattern", "the seed builds a pattern graph");
  ok(info.frontend_version == osl::frontend::kFrontendVersion,
     "the front-end version is recorded for cache identity");

  ok(scene.items.size() == 4, "three Value nodes and one Mix node");
  Item* a = by_name(scene, "A");
  Item* b = by_name(scene, "B");
  Item* factor = by_name(scene, "Factor");
  Item* result = by_name(scene, "Result");
  ok(a && a->type == "Value", "A is a Value node");
  ok(b && b->type == "Value", "B is a Value node");
  ok(factor && factor->type == "Value", "Factor is a Value node");
  ok(result && result->type == "Mix", "Result is the Mix node");
  ok(a && near(a->find("value")->f, 0.0), "A keeps its default");
  ok(b && near(b->find("value")->f, 10.0), "B keeps its default");
  ok(factor && near(factor->find("value")->f, 0.25),
     "Factor keeps its default");

  ok(scene.links.size() == 3, "the Mix node has three parameter links");
  ok(link_source(scene, result->id, "a") == a, "A feeds Mix.a");
  ok(link_source(scene, result->id, "b") == b, "B feeds Mix.b");
  ok(link_source(scene, result->id, "factor") == factor,
     "Factor feeds Mix.factor");

  NodeGraphLayout layout = layout_graph(scene);
  ok(layout.nodes.size() == 4, "the graph layout projects all four nodes");
  const NodePort* out = layout.output(result->id, "output");
  ok(out != nullptr, "the Mix node exposes output");
  PortKind kind = PortKind::kTexture;
  ok(output_port_kind("Mix", &kind) && kind == PortKind::kScalar,
     "the Mix output is a scalar port");
  ok(input_port_kind("Mix", "factor", &kind) && kind == PortKind::kScalar,
     "Mix exposes its factor input");

  // The generated graph is not decorative: wire it into a real plan channel.
  // Adding items can reallocate `items`, so keep ids, not pointers.
  const uint64_t result_id = result->id;
  Item& material = scene.add(100, "Material", "test material");
  Item& edges = scene.add(101, "RoundEdges", "test edges");
  scene.rebuild_index();
  scene.links.push_back(Link{{edges.id, "output"}, {material.id, "roundEdges"}});
  scene.links.push_back(Link{{result_id, "output"}, {edges.id, "radius"}});
  PlanMaterial plan;
  std::string plan_error;
  ok(resolve_material(scene, material, &plan, &plan_error),
     "the generated graph resolves as a plan: " + plan_error);
  ok(near(plan.round_edges, 2.5),
     "Mix(A=0, B=10, Factor=0.25) folds to 2.5");

  // The scene is the persistence format, so a dump/parse round-trip must keep
  // the nodes and links intact.
  Scene round_trip;
  std::string parse_error;
  ok(round_trip.parse_from_text(scene.dump_to_text(), &parse_error),
     "the generated graph round-trips through the scene format: " + parse_error);
  ok(round_trip.items.size() == scene.items.size(),
     "round-trip keeps the item count");
  ok(round_trip.links.size() == scene.links.size(),
     "round-trip keeps the link count");
}

void test_arithmetic() {
  {
    const std::string source = R"OSL(
shader test_add(float X = 1.5, float Y = 2.0, output float Sum = 0.0) {
    Sum = X + Y;
}
)OSL";
    Scene scene;
    OslSourceGraphInfo info;
    const std::string err = build(source, "test_add.osl", &scene, &info);
    ok(err.empty(), "add shader builds: " + err);
    ok(scene.items.size() == 3, "add is two Value nodes and one Add node");
    Item* sum = by_name(scene, "Sum");
    ok(sum && sum->type == "Add", "Sum is an Add node");
    ok(sum && link_source(scene, sum->id, "a") == by_name(scene, "X"),
       "X feeds Add.a");
    ok(sum && link_source(scene, sum->id, "b") == by_name(scene, "Y"),
       "Y feeds Add.b");
  }

  {
    const std::string source = R"OSL(
shader test_nested(float A = 2.0, float B = 3.0, float C = 4.0,
                   output float Result = 0.0) {
    Result = (A + B) * C;
}
)OSL";
    Scene scene;
    OslSourceGraphInfo info;
    const std::string err = build(source, "test_nested.osl", &scene, &info);
    ok(err.empty(), "nested shader builds: " + err);
    ok(scene.items.size() == 5, "nested expression creates Add then Multiply");
    Item* result = by_name(scene, "Result");
    ok(result && result->type == "Multiply", "Result is the outer Multiply");
    const Item* inner = result ? link_source(scene, result->id, "a") : nullptr;
    ok(inner && inner->type == "Add", "Multiply.a comes from the inner Add");
    ok(inner && link_source(scene, inner->id, "a") == by_name(scene, "A"),
       "inner Add.a is A");
    ok(inner && link_source(scene, inner->id, "b") == by_name(scene, "B"),
       "inner Add.b is B");
    ok(result && link_source(scene, result->id, "b") == by_name(scene, "C"),
       "Multiply.b is C");
  }

  {
    const std::string source = R"OSL(
shader test_extreme(float A = 3.0, float B = 7.0,
                    output float Lo = 0.0, output float Hi = 0.0) {
    Lo = min(A, B);
    Hi = max(A, B);
}
)OSL";
    Scene scene;
    OslSourceGraphInfo info;
    const std::string err = build(source, "test_extreme.osl", &scene, &info);
    ok(err.empty(), "min/max shader builds: " + err);
    Item* lo = by_name(scene, "Lo");
    Item* hi = by_name(scene, "Hi");
    ok(lo && lo->type == "Minimum", "min() becomes Minimum");
    ok(hi && hi->type == "Maximum", "max() becomes Maximum");

    // Resolve each output through a real plan channel. Swap the one scalar
    // link rather than adding a second link into the same input. Adding items
    // can reallocate `items`, so keep ids, not pointers.
    const uint64_t lo_id = lo->id;
    const uint64_t hi_id = hi->id;
    Item& material = scene.add(100, "Material", "extreme material");
    Item& edges = scene.add(101, "RoundEdges", "extreme edges");
    scene.rebuild_index();
    scene.links.push_back(
        Link{{edges.id, "output"}, {material.id, "roundEdges"}});
    scene.links.push_back(Link{{lo_id, "output"}, {edges.id, "radius"}});
    PlanMaterial plan;
    std::string plan_error;
    ok(resolve_material(scene, material, &plan, &plan_error),
       "Minimum output resolves: " + plan_error);
    ok(near(plan.round_edges, 3.0),
       "Minimum(A=3, B=7) folds to 3");
    scene.links.back().from.id = hi_id;
    ok(resolve_material(scene, material, &plan, &plan_error),
       "Maximum output resolves: " + plan_error);
    ok(near(plan.round_edges, 7.0),
       "Maximum(A=3, B=7) folds to 7");
  }
}

void test_divide() {
  const std::string source = R"OSL(
shader test_divide(float A = 8.0, float B = 2.0, output float Quotient = 0.0) {
    Quotient = A / B;
}
)OSL";
  Scene scene;
  OslSourceGraphInfo info;
  const std::string err = build(source, "test_divide.osl", &scene, &info);
  ok(err.empty(), "divide shader builds: " + err);
  Item* quotient = by_name(scene, "Quotient");
  ok(quotient && quotient->type == "Divide", "Quotient is a Divide node");
  ok(quotient && link_source(scene, quotient->id, "a") == by_name(scene, "A"),
     "A feeds Divide.a");
  ok(quotient && link_source(scene, quotient->id, "b") == by_name(scene, "B"),
     "B feeds Divide.b");

  const uint64_t quotient_id = quotient->id;
  const uint64_t material_id = scene.add(100, "Material", "divide material").id;
  const uint64_t edges_id = scene.add(101, "RoundEdges", "divide edges").id;
  scene.rebuild_index();
  scene.links.push_back(
      Link{{edges_id, "output"}, {material_id, "roundEdges"}});
  scene.links.push_back(Link{{quotient_id, "output"}, {edges_id, "radius"}});
  PlanMaterial plan;
  std::string plan_error;
  ok(resolve_material(scene, *scene.get(material_id), &plan, &plan_error),
     "the Divide graph resolves as a plan: " + plan_error);
  ok(near(plan.round_edges, 4.0), "Divide(A=8, B=2) folds to 4");
}

void test_locals() {
  {
    const std::string source = R"OSL(
shader test_local_expr(float A = 1.0, float B = 2.0,
                       output float Out = 0.0) {
    float x = A + B;
    Out = x;
}
)OSL";
    Scene scene;
    OslSourceGraphInfo info;
    const std::string err = build(source, "test_local_expr.osl", &scene, &info);
    ok(err.empty(), "local expression builds: " + err);
    Item* local = by_name(scene, "x");
    Item* out = by_name(scene, "Out");
    ok(local && local->type == "Add", "the local takes over its created Add");
    ok(out && out->type == "Relay", "Out is a Relay pass-through");
    ok(out && link_source(scene, out->id, "input") == local,
       "Out relays the local node");

    const uint64_t out_id = out->id;
    const uint64_t material_id =
        scene.add(100, "Material", "local material").id;
    const uint64_t edges_id = scene.add(101, "RoundEdges", "local edges").id;
    scene.rebuild_index();
    scene.links.push_back(
        Link{{edges_id, "output"}, {material_id, "roundEdges"}});
    scene.links.push_back(Link{{out_id, "output"}, {edges_id, "radius"}});
    PlanMaterial plan;
    std::string plan_error;
    ok(resolve_material(scene, *scene.get(material_id), &plan, &plan_error),
       "the local graph resolves as a plan: " + plan_error);
    ok(near(plan.round_edges, 3.0), "local x = A + B folds to 3");
  }

  {
    const std::string source = R"OSL(
shader test_local_alias(float A = 5.0, float B = 7.0,
                        output float Out = 0.0) {
    float x = A;
    x = B;
    Out = x;
}
)OSL";
    Scene scene;
    OslSourceGraphInfo info;
    const std::string err = build(source, "test_local_alias.osl", &scene, &info);
    ok(err.empty(), "local reassignment builds: " + err);
    Item* out = by_name(scene, "Out");
    ok(out && out->type == "Relay", "Out relays the reassigned local");
    const Item* local = out ? link_source(scene, out->id, "input") : nullptr;
    ok(local && local->type == "Relay", "the reassigned local is a Relay");
    ok(local && link_source(scene, local->id, "input") == by_name(scene, "B"),
       "the reassigned local reads B");

    const uint64_t out_id = out->id;
    const uint64_t material_id =
        scene.add(100, "Material", "alias material").id;
    const uint64_t edges_id = scene.add(101, "RoundEdges", "alias edges").id;
    scene.rebuild_index();
    scene.links.push_back(
        Link{{edges_id, "output"}, {material_id, "roundEdges"}});
    scene.links.push_back(Link{{out_id, "output"}, {edges_id, "radius"}});
    PlanMaterial plan;
    std::string plan_error;
    ok(resolve_material(scene, *scene.get(material_id), &plan, &plan_error),
       "the reassigned local resolves as a plan: " + plan_error);
    ok(near(plan.round_edges, 7.0), "the last local assignment wins");
  }
}

void test_passthrough() {
  const std::string source = R"OSL(
shader test_passthrough(float In = 1.0, output float Out = 0.0) {
    Out = In;
}
)OSL";
  Scene scene;
  OslSourceGraphInfo info;
  const std::string err = build(source, "test_passthrough.osl", &scene, &info);
  ok(err.empty(), "pass-through output builds: " + err);
  Item* out = by_name(scene, "Out");
  ok(out && out->type == "Relay", "a pass-through output becomes a Relay");
  ok(out && link_source(scene, out->id, "input") == by_name(scene, "In"),
     "the Relay is fed by the input parameter");
}

void test_literal_and_default_outputs() {
  {
    const std::string source = R"OSL(
shader test_literal(output float Out = 0.0) {
    Out = -1.25;
}
)OSL";
    Scene scene;
    OslSourceGraphInfo info;
    const std::string err = build(source, "test_literal.osl", &scene, &info);
    ok(err.empty(), "literal output builds: " + err);
    Item* out = by_name(scene, "Out");
    ok(out && out->type == "Value", "a literal output becomes a Value");
    ok(out && near(out->find("value")->f, -1.25), "the literal is preserved");
  }

  {
    const std::string source = R"OSL(
shader test_default_output(float In = 2.0, output float Out = 1.25) {
}
)OSL";
    Scene scene;
    OslSourceGraphInfo info;
    const std::string err =
        build(source, "test_default_output.osl", &scene, &info);
    ok(err.empty(), "unassigned output builds: " + err);
    Item* out = by_name(scene, "Out");
    ok(out && out->type == "Value", "an unassigned output gets a Value");
    ok(out && near(out->find("value")->f, 1.25),
       "the unassigned output keeps its declared default");
  }
}

void test_refusals() {
  expect_refusal(
      "shader test_local_uninit(float A = 1.0, output float Out = 0.0) "
      "{ float x; Out = x; }",
      "test_local_uninit.osl", "has no initializer",
      "uninitialised local");
  expect_refusal(
      "shader test_local_vector(output float Out = 0.0) "
      "{ vector x = 0; Out = x[0]; }",
      "test_local_vector.osl", "local 'x'", "vector local");
  expect_refusal(
      "shader test_local_shadow(float A = 1.0, output float Out = 0.0) "
      "{ float A = 2.0; Out = A; }",
      "test_local_shadow.osl", "shadows a parameter", "shadowing local");
  expect_refusal(
      "shader test_compound(float A = 1.0, output float Out = 0.0) "
      "{ float x = A; x += 2.0; Out = x; }",
      "test_compound.osl", "compound assignment", "compound assignment");
  expect_refusal(
      "shader test_if(int Flag = 1, output float Out = 0.0) "
      "{ if (Flag) { Out = 1.0; } }",
      "test_if.osl", "control flow", "control flow");
  expect_refusal(
      "shader test_string(string Mode = \"x\", output float Out = 0.0) "
      "{ Out = 1.0; }",
      "test_string.osl", "input parameter 'Mode'", "string input parameter");
  expect_refusal(
      "shader test_call(float A = 1.0, output float Out = 0.0) "
      "{ Out = sin(A); }",
      "test_call.osl", "call 'sin'", "unsupported call");
  expect_refusal(
      "shader test_vector(output vector V = 0.0) { }",
      "test_vector.osl", "output parameter 'V'", "vector output parameter");
  expect_refusal(
      "float helper(float x) { return x; }",
      "test_no_shader.osl", "no shader declaration", "helper-only file");
  expect_refusal(
      "shader first(output float A = 0.0) { A = 1.0; }\n"
      "shader second(output float B = 0.0) { B = 2.0; }",
      "test_two.osl", "more than one shader", "two shader declarations");
  expect_refusal(
      "volume test_volume(output float Out = 0.0) { }", "test_volume.osl",
      "volume shaders", "volume shader");
  expect_refusal(
      "shader test_array(float A[2] = {0.0, 1.0}, output float Out = 0.0) "
      "{ Out = 1.0; }",
      "test_array.osl", "input parameter 'A'", "array input parameter");
  expect_refusal(
      "shader test_alias(float A = 1.0) { A = 2.0; }", "test_alias.osl",
      "'A' is not an output parameter", "assignment to a non-output");
  expect_refusal(
      "shader test_default(float A = P, output float Out = 0.0) { Out = A; }",
      "test_default.osl", "must be a numeric literal",
      "non-literal parameter default");
  expect_refusal(
      "shader test_tern(float A = 1.0, output float Out = 0.0) "
      "{ Out = A > 0.0 ? 1.0 : 0.0; }",
      "test_tern.osl", "expression form", "ternary expression");
  expect_refusal(
      "shader test_nodefault(float A, output float Out = 0.0) { Out = A; }",
      "test_nodefault.osl", "has no default", "input without a default");
  expect_refusal(
      "shader test_out_nodefault(float A = 1.0, output float Out) { }",
      "test_out_nodefault.osl", "unassigned output 'Out' has no default",
      "unassigned output without a default");
}

}  // namespace

int main(int argc, char** argv) {
  test_mix();
  test_arithmetic();
  test_divide();
  test_locals();
  test_passthrough();
  test_literal_and_default_outputs();
  test_refusals();

  // Optional external probe: `osl_source_graph_smoke FILE.osl` is how the
  // reference shader from <shader-library> is exercised without making
  // the gate depend on that volume.
  if (argc > 1) {
    Scene scene;
    OslSourceGraphInfo info;
    std::string err;
    if (!build_osl_source_graph_file(argv[1], &scene, &info, &err)) {
      std::printf("FAIL external: %s\n", err.c_str());
      return 1;
    }
    std::printf("external: %s -> shader %s (%zu nodes, %zu links)\n", argv[1],
                info.shader_name.c_str(), scene.items.size(),
                scene.links.size());
  }

  std::printf("osl_source_graph_smoke: %d checks\n", checks);
  return 0;
}
