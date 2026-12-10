// tetopath — modeling tool and operator backend gate (docs/design/50).
//
// Pins the observed catalogs (43 named tools + primitives/UV/paint, 40 mesh
// operators, 12 tool operators, selection families), the ordered operator
// stack, the tool protocol tokens, and the action center/axis/falloff sets.
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "tetopath/model_tools.h"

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

}  // namespace

int main() {
  // ── tool registry ────────────────────────────────────────────────────────
  ok(kObservedModelingToolRegistryCount == 237,
     "the observed registry count is 237");
  const std::vector<ModelToolInfo>& tools = modeling_tools();
  ok(tools.size() == 63, "63 observed tools are cataloged");
  std::set<std::string> tool_ids;
  std::set<std::string> tool_labels;
  for (const ModelToolInfo& tool : tools) {
    ok(tool.id && *tool.id, "tool id is non-empty");
    ok(tool.label && *tool.label, "tool label is non-empty");
    ok(tool.group && *tool.group, "tool group is non-empty");
    ok(tool.description && *tool.description, "tool description is non-empty");
    ok(tool_ids.insert(tool.id).second, "tool id is unique");
    ok(tool_labels.insert(tool.label).second, "tool label is unique");
    ok(find_modeling_tool(tool.id) == &tool, "tool id finds its row");
    const ModelToolKind kind = tool.kind;
    ModelToolKind parsed = ModelToolKind::kUtility;
    ok(model_tool_kind_from_id(model_tool_kind_id(kind), &parsed),
       "tool kind id parses");
    ok(parsed == kind, "tool kind round-trips");
    ok(model_tool_kind_label(kind) != nullptr, "tool kind has a label");
  }
  ok(find_modeling_tool("tool.polygon_bevel") != nullptr,
     "polygon bevel resolves");
  ok(find_modeling_tool("tool.polygon_bevel")->kind == ModelToolKind::kPolygon,
     "polygon bevel is a polygon tool");
  ok(find_modeling_tool("tool.move")->kind == ModelToolKind::kTransform,
     "move is a transform tool");
  ok(find_modeling_tool("tool.uv_unwrap")->kind == ModelToolKind::kUv,
     "UV unwrap is a UV tool");
  ok(find_modeling_tool("tool.paintbrush")->kind ==
         ModelToolKind::kSculptPaint,
     "paintbrush is a paint tool");
  ok(find_modeling_tool("tool.missing") == nullptr,
     "unknown tool returns null");

  const ModelToolKind kinds[] = {
      ModelToolKind::kPolygon,   ModelToolKind::kEdge,
      ModelToolKind::kVertex,    ModelToolKind::kTransform,
      ModelToolKind::kPrimitive, ModelToolKind::kUv,
      ModelToolKind::kSculptPaint, ModelToolKind::kTopology,
      ModelToolKind::kSolid,     ModelToolKind::kUtility};
  for (ModelToolKind kind : kinds) {
    bool used = false;
    for (const ModelToolInfo& tool : tools) {
      if (tool.kind == kind) {
        used = true;
        break;
      }
    }
    ok(used, "every tool kind has at least one catalog entry");
  }
  ModelToolKind bad_kind = ModelToolKind::kUtility;
  ok(!model_tool_kind_from_id("sculpt", &bad_kind),
     "unknown tool kind rejected");

  // ── operator catalog ─────────────────────────────────────────────────────
  const std::vector<MeshOperatorInfo>& ops = mesh_operator_catalog();
  ok(ops.size() == 57, "57 observed operators are cataloged");
  std::set<std::string> op_ids;
  for (const MeshOperatorInfo& op : ops) {
    ok(op.id && *op.id, "operator id is non-empty");
    ok(op.label && *op.label, "operator label is non-empty");
    ok(op.description && *op.description,
       "operator description is non-empty");
    ok(op_ids.insert(op.id).second, "operator id is unique");
    ok(find_mesh_operator(op.id) == &op, "operator id finds its row");
    MeshOperatorKind parsed = MeshOperatorKind::kMesh;
    ok(mesh_operator_kind_from_id(mesh_operator_kind_id(op.kind), &parsed),
       "operator kind id parses");
    ok(parsed == op.kind, "operator kind round-trips");
    ok(mesh_operator_kind_label(op.kind) != nullptr,
       "operator kind has a label");
  }
  ok(mesh_operators_of_kind(MeshOperatorKind::kMesh).size() == 40,
     "40 mesh operators");
  ok(mesh_operators_of_kind(MeshOperatorKind::kTool).size() == 12,
     "12 tool operators");
  ok(mesh_operators_of_kind(MeshOperatorKind::kSelection).size() == 5,
     "5 selection operators");
  ok(find_mesh_operator("meshop.boolean")->kind == MeshOperatorKind::kMesh,
     "boolean is a mesh operator");
  ok(find_mesh_operator("toolop.edge_relax")->kind ==
         MeshOperatorKind::kTool,
     "edge relax is a tool operator");
  ok(find_mesh_operator("selop.border")->kind ==
         MeshOperatorKind::kSelection,
     "border is a selection operator");
  ok(find_mesh_operator("meshop.unknown") == nullptr,
     "unknown operator returns null");
  MeshOperatorKind bad_op_kind = MeshOperatorKind::kMesh;
  ok(!mesh_operator_kind_from_id("modifier", &bad_op_kind),
     "unknown operator kind rejected");

  // ── falloff / action protocol sets ───────────────────────────────────────
  const ToolFalloff falloffs[] = {
      ToolFalloff::kLinear,       ToolFalloff::kRadial,
      ToolFalloff::kCylinder,     ToolFalloff::kAirbrush,
      ToolFalloff::kElement,      ToolFalloff::kNoise,
      ToolFalloff::kCurvature,    ToolFalloff::kScreen,
      ToolFalloff::kVertexMap,    ToolFalloff::kLasso,
      ToolFalloff::kPath,         ToolFalloff::kSoftSelection,
      ToolFalloff::kCoplanar,     ToolFalloff::kImage,
      ToolFalloff::kInvert,       ToolFalloff::kSelection};
  ok(sizeof(falloffs) / sizeof(falloffs[0]) == 16, "16 falloff types");
  for (ToolFalloff falloff : falloffs) {
    ToolFalloff parsed = ToolFalloff::kLinear;
    ok(tool_falloff_from_id(tool_falloff_id(falloff), &parsed),
       "falloff id parses");
    ok(parsed == falloff, "falloff round-trips");
    ok(tool_falloff_label(falloff) != nullptr, "falloff has a label");
  }
  ok(std::string(tool_falloff_id(ToolFalloff::kVertexMap)) == "vertex_map",
     "vertex map falloff id is stable");
  ok(std::string(tool_falloff_id(ToolFalloff::kSoftSelection)) ==
         "soft_selection",
     "soft selection falloff id is stable");
  ToolFalloff bad_falloff = ToolFalloff::kLinear;
  ok(!tool_falloff_from_id("magnet", &bad_falloff), "unknown falloff rejected");

  const ActionCenter centers[] = {
      ActionCenter::kAuto,     ActionCenter::kSelection,
      ActionCenter::kPivot,    ActionCenter::kParent,
      ActionCenter::kOrigin,   ActionCenter::kScreen,
      ActionCenter::kElement,  ActionCenter::kLocal,
      ActionCenter::kBorder};
  ok(sizeof(centers) / sizeof(centers[0]) == 9, "9 action centers");
  for (ActionCenter center : centers) {
    ActionCenter parsed = ActionCenter::kAuto;
    ok(action_center_from_id(action_center_id(center), &parsed),
       "action center id parses");
    ok(parsed == center, "action center round-trips");
    ok(action_center_label(center) != nullptr, "action center has a label");
  }

  const ActionAxis axes[] = {
      ActionAxis::kAuto,    ActionAxis::kSelection, ActionAxis::kElement,
      ActionAxis::kLocal,   ActionAxis::kOrigin,    ActionAxis::kPivot,
      ActionAxis::kParent,  ActionAxis::kScreen};
  ok(sizeof(axes) / sizeof(axes[0]) == 8, "8 action axes");
  for (ActionAxis axis : axes) {
    ActionAxis parsed = ActionAxis::kAuto;
    ok(action_axis_from_id(action_axis_id(axis), &parsed),
       "action axis id parses");
    ok(parsed == axis, "action axis round-trips");
    ok(action_axis_label(axis) != nullptr, "action axis has a label");
  }

  // ── tool protocol strings ────────────────────────────────────────────────
  const ToolProtocol protocols[] = {
      ToolProtocol::kSet, ToolProtocol::kAttribute, ToolProtocol::kReset,
      ToolProtocol::kAttributeNotification};
  for (ToolProtocol protocol : protocols) {
    ToolProtocol parsed = ToolProtocol::kSet;
    ok(tool_protocol_from_id(tool_protocol_id(protocol), &parsed),
       "protocol token parses");
    ok(parsed == protocol, "protocol token round-trips");
  }
  ok(std::string(tool_protocol_id(ToolProtocol::kAttribute)) == "tool.attr",
     "attribute protocol keeps tool.attr");
  ok(std::string(tool_protocol_id(ToolProtocol::kAttributeNotification)) ==
         "notifier.tool.attr",
     "notification keeps notifier.tool.attr");
  ok(tool_set_command("tool.move") == "tool.set tool.move",
     "tool.set command format");
  ok(tool_attr_command("amount", "0.5") == "tool.attr amount 0.5",
     "tool.attr command format");
  ok(tool_reset_command() == "tool.reset", "tool.reset command format");
  ok(tool_attr_notification("amount") == "notifier.tool.attr amount",
     "attribute notification format");

  // ── tool state ───────────────────────────────────────────────────────────
  ToolState tool_state;
  ok(!tool_state.active(), "no tool starts active");
  ok(tool_state.active_tool() == nullptr, "no active tool row");
  std::string err;
  ok(!tool_state.set_attribute("amount", "1", &err),
     "attribute without an active tool is refused");
  ok(!err.empty(), "refused attribute has a reason");
  ok(!tool_state.reset(&err), "reset without an active tool is refused");

  ok(!tool_state.activate("tool.missing", &err),
     "unknown tool activation is refused");
  ok(err.find("unknown") != std::string::npos, "activation error names the id");
  ok(!tool_state.active(), "failed activation leaves no active tool");

  const uint64_t before_activation = tool_state.revision();
  ok(tool_state.activate("tool.move", &err), "move activates");
  ok(tool_state.active(), "move is active");
  ok(tool_state.revision() > before_activation, "activation bumps revision");
  ok(tool_state.active_tool() != nullptr, "active tool resolves");
  ok(std::string(tool_state.active_tool()->id) == "tool.move",
     "active tool is move");

  ok(tool_state.set_attribute("amount", "0.5", &err), "attribute is set");
  ok(tool_state.attribute("amount") == "0.5", "attribute reads back");
  ok(tool_state.attributes().size() == 1, "one attribute is stored");
  const uint64_t before_same = tool_state.revision();
  ok(tool_state.activate("tool.move", &err), "re-activating the same tool works");
  ok(tool_state.revision() > before_same, "re-activation bumps revision");
  ok(tool_state.attribute("amount") == "0.5",
     "re-activating the same tool keeps attributes");
  ok(tool_state.activate("tool.scale", &err), "a different tool activates");
  ok(tool_state.attribute("amount").empty(),
     "switching tools starts at defaults");
  ok(tool_state.erase_attribute("amount") == false,
     "missing attribute erase reports false");

  ok(tool_state.set_attribute("factor", "2", &err), "factor is set");
  ok(!tool_state.set_attribute("", "2", &err),
     "empty attribute name is refused");
  ok(tool_state.reset(&err), "reset clears the active tool");
  ok(tool_state.attributes().empty(), "reset clears attributes");
  ok(tool_state.active(), "reset keeps the tool active");
  ok(std::string(tool_state.active_id()) == "tool.scale",
     "reset keeps the same tool");

  ok(tool_state.set_action_center(ActionCenter::kPivot),
     "action center is set");
  ok(tool_state.action_center() == ActionCenter::kPivot,
     "action center reads back");
  ok(!tool_state.set_action_center(static_cast<ActionCenter>(-1)),
     "invalid action center is refused");
  ok(tool_state.action_center() == ActionCenter::kPivot,
     "invalid action center does not mutate");
  ok(tool_state.set_action_axis(ActionAxis::kLocal), "action axis is set");
  ok(tool_state.action_axis() == ActionAxis::kLocal,
     "action axis reads back");
  ok(!tool_state.set_action_axis(static_cast<ActionAxis>(99)),
     "invalid action axis is refused");
  ok(tool_state.set_falloff(ToolFalloff::kRadial), "falloff is set");
  ok(tool_state.falloff() == ToolFalloff::kRadial, "falloff reads back");
  ok(!tool_state.set_falloff(static_cast<ToolFalloff>(99)),
     "invalid falloff is refused");

  // ── operator stack ───────────────────────────────────────────────────────
  MeshOperatorStack stack;
  ok(stack.empty(), "a new stack is empty");
  uint64_t bad_id = stack.add(MeshOperatorKind::kMesh, "meshop.unknown", &err);
  ok(bad_id == 0, "unknown operator type is refused");
  ok(err.find("unknown") != std::string::npos, "unknown type has a reason");
  bad_id = stack.add(MeshOperatorKind::kTool, "meshop.boolean", &err);
  ok(bad_id == 0, "kind mismatch is refused");
  ok(err.find("Tool Operation") != std::string::npos,
     "kind mismatch names the expected family");
  ok(stack.empty(), "refused adds do not mutate the stack");

  const uint64_t boolean_id =
      stack.add(MeshOperatorKind::kMesh, "meshop.boolean", &err);
  const uint64_t relax_id =
      stack.add(MeshOperatorKind::kTool, "toolop.edge_relax", &err);
  const uint64_t border_id =
      stack.add(MeshOperatorKind::kSelection, "selop.border", &err);
  ok(boolean_id != 0 && relax_id != 0 && border_id != 0,
     "three operators are added");
  ok(stack.size() == 3, "stack holds three operators");
  ok(stack.find(boolean_id) != nullptr, "operator id finds its row");
  ok(stack.find(9999) == nullptr, "missing operator id returns null");
  ok(stack.operators()[0].type == "meshop.boolean",
     "insertion keeps order");

  MeshEvaluationPlan plan = stack.evaluate();
  ok(plan.ok(), "a valid stack evaluates");
  ok(plan.steps.size() == 3, "three evaluation steps");
  ok(plan.steps[0].type == "meshop.boolean", "first step is boolean");
  ok(plan.steps[1].type == "toolop.edge_relax", "second step is edge relax");
  ok(plan.steps[2].type == "selop.border", "third step is border");
  ok(!plan.steps[0].selection_source, "mesh ops are not selection sources");
  ok(plan.steps[2].selection_source, "selection ops are sources");
  ok(plan.revision == stack.revision(), "plan records the stack revision");

  ok(stack.set_enabled(boolean_id, false), "boolean can be disabled");
  MeshEvaluationPlan disabled = stack.evaluate();
  ok(disabled.steps.size() == 2, "disabled operator is skipped");
  ok(disabled.steps[0].type == "toolop.edge_relax",
     "disabled operator keeps its slot");
  ok(stack.set_enabled(boolean_id, true), "boolean can be re-enabled");

  const uint64_t before_move = stack.revision();
  ok(stack.move(border_id, 0), "border moves to the front");
  ok(stack.revision() > before_move, "move bumps revision");
  ok(stack.operators()[0].id == border_id, "border is first after move");
  ok(!stack.move(border_id, 99), "an out-of-range move is refused");
  ok(!stack.move(9999, 0), "moving a missing id is refused");

  ok(stack.set_attribute(boolean_id, "operation", "union"),
     "operator attribute is set");
  const MeshOperator* boolean_op = stack.find(boolean_id);
  ok(boolean_op != nullptr, "boolean operator still resolves");
  ok(boolean_op->attribute("operation") != nullptr,
     "operator attribute reads back");
  ok(*boolean_op->attribute("operation") == "union",
     "operator attribute value is stable");
  ok(stack.erase_attribute(boolean_id, "operation"),
     "operator attribute erases");
  ok(!stack.erase_attribute(boolean_id, "operation"),
     "erasing a missing attribute reports false");
  ok(!stack.set_attribute(9999, "x", "y"), "missing operator refuses attr");

  ok(stack.remove(relax_id), "operator removes");
  ok(stack.find(relax_id) == nullptr, "removed operator is gone");
  ok(!stack.remove(relax_id), "removing twice reports false");
  ok(stack.size() == 2, "stack holds two operators");

  MeshEvaluationPlan after_remove = stack.evaluate();
  ok(after_remove.steps.size() == 2, "evaluation follows removal");
  ok(after_remove.steps[0].type == "selop.border", "border stays first");

  ok(stack.set_enabled(boolean_id, false), "boolean disables before bake");
  const uint64_t before_bake = stack.revision();
  std::vector<MeshOperator> baked = stack.bake();
  ok(baked.size() == 1, "bake keeps enabled operators only");
  ok(baked[0].type == "selop.border", "bake keeps the enabled selection op");
  ok(stack.empty(), "bake clears the live stack");
  ok(stack.revision() > before_bake, "bake bumps revision");
  MeshEvaluationPlan empty = stack.evaluate();
  ok(empty.ok(), "an empty stack evaluates cleanly");
  ok(empty.empty(), "an empty stack has no steps");

  std::printf("model_tools_smoke: PASS (%d checks)\n", checks);
  return 0;
}
