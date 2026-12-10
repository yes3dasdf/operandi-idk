// tetopath — portable modeling tool and operator backend (docs/design/50).
//
// Clean-room model of the Host 17.1 modeling system observed in the research
// CSVs: the interactive tool registry, the three operator families (mesh,
// tool, selection), the ordered per-mesh operator stack, and the tool action
// protocol (action center, action axis, falloff).
//
// The catalog vocabulary is observed data. The stable command ids, the order
// of evaluation, and the refusal rules are Teto decisions, recorded in
// docs/design/50 and pinned by tests/model_tools_smoke.cpp. Nothing here
// evaluates geometry: `MeshOperatorStack::evaluate()` returns an ordered plan
// for the modeling backend, and `bake()` finalizes the live list. A shell must
// not infer an evaluation policy of its own.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace tetopath {

// cmdhelptools.cfg registers 237 interactive Tool definitions. The catalog
// below lists only the tools named in the observations; the registry count is
// kept separately so a shell can report coverage without inventing entries.
constexpr int kObservedModelingToolRegistryCount = 237;

enum class ModelToolKind : int {
  kPolygon = 0,
  kEdge,
  kVertex,
  kTransform,
  kPrimitive,
  kUv,
  kSculptPaint,
  kTopology,
  kSolid,
  kUtility,
};

const char* model_tool_kind_id(ModelToolKind kind);
const char* model_tool_kind_label(ModelToolKind kind);
bool model_tool_kind_from_id(std::string_view id, ModelToolKind* out);

// The observed tool-group prefixes: xfrm, poly, prim, falloff, paint, gen,
// actr, edge, vertMap, axis, uv, effector, brush, util, snap, hair, ink, vert,
// const, workPlane, viewport. The catalog keeps only the groups its tools use.
struct ModelToolInfo {
  const char* id;  // stable `tool.<slug>` id (Teto-owned)
  const char* label;
  const char* group;
  ModelToolKind kind;
  const char* description;
};

const std::vector<ModelToolInfo>& modeling_tools();
const ModelToolInfo* find_modeling_tool(std::string_view id);

// The operator families form one ordered list per mesh. `kMesh` items are
// non-destructive mesh operators, `kTool` items are tool results recorded by
// an interactive tool, and `kSelection` items produce selections for
// downstream operators (selection ops are themselves stackable).
enum class MeshOperatorKind : int {
  kMesh = 0,
  kTool,
  kSelection,
};

const char* mesh_operator_kind_id(MeshOperatorKind kind);
const char* mesh_operator_kind_label(MeshOperatorKind kind);
bool mesh_operator_kind_from_id(std::string_view id, MeshOperatorKind* out);

struct MeshOperatorInfo {
  const char* id;  // `meshop.*`, `toolop.*`, or `selop.*` (Teto-owned)
  const char* label;
  MeshOperatorKind kind;
  const char* description;
};

// 40 mesh operators + 12 tool operators + the 5 observed selection families.
const std::vector<MeshOperatorInfo>& mesh_operator_catalog();
const MeshOperatorInfo* find_mesh_operator(std::string_view id);
std::vector<const MeshOperatorInfo*> mesh_operators_of_kind(
    MeshOperatorKind kind);

// One live operator. Attributes are string-keyed so the stack can round-trip
// through the document layer without a second variant type.
struct MeshOperator {
  uint64_t id = 0;
  MeshOperatorKind kind = MeshOperatorKind::kMesh;
  std::string type;
  bool enabled = true;
  std::map<std::string, std::string> attributes;

  const std::string* attribute(std::string_view name) const;
};

struct MeshEvaluationStep {
  uint64_t operator_id = 0;
  MeshOperatorKind kind = MeshOperatorKind::kMesh;
  std::string type;
  bool selection_source = false;
};

struct MeshEvaluationPlan {
  std::vector<MeshEvaluationStep> steps;
  uint64_t revision = 0;
  std::string error;

  bool ok() const { return error.empty(); }
  bool empty() const { return steps.empty(); }
};

// Ordered top-to-bottom. Disabled operators stay in the list but are skipped
// by evaluation. `add` validates the type against the catalog and refuses a
// kind mismatch, so a stack cannot contain a mesh op in the tool family.
class MeshOperatorStack {
 public:
  // Returns the new operator id, or 0 and sets `err`.
  uint64_t add(MeshOperatorKind kind, std::string_view type,
               std::string* err = nullptr);
  bool remove(uint64_t id);
  bool move(uint64_t id, std::size_t new_index);
  bool set_enabled(uint64_t id, bool enabled);
  bool set_attribute(uint64_t id, std::string_view name,
                     std::string_view value);
  bool erase_attribute(uint64_t id, std::string_view name);
  void clear();

  const MeshOperator* find(uint64_t id) const;
  const std::vector<MeshOperator>& operators() const { return operators_; }
  std::size_t size() const { return operators_.size(); }
  bool empty() const { return operators_.empty(); }
  uint64_t revision() const { return revision_; }

  // Validates the enabled list and returns the ordered evaluation steps. An
  // empty, valid stack is an ok, empty plan (nothing to evaluate).
  MeshEvaluationPlan evaluate() const;

  // Freezes the enabled operators into a detached list and clears the live
  // stack. Geometry evaluation belongs to the modeling backend; this only
  // finalizes the operator list (the `Freeze` operator's bookkeeping).
  std::vector<MeshOperator> bake();

 private:
  std::vector<MeshOperator> operators_;
  uint64_t next_id_ = 1;
  uint64_t revision_ = 0;
};

// Falloffs weight every modeling/sculpt tool. The order is the observed list;
// ids and labels keep the observed spelling except where a stable snake_case
// id is needed for commands.
enum class ToolFalloff : int {
  kLinear = 0,
  kRadial,
  kCylinder,
  kAirbrush,
  kElement,
  kNoise,
  kCurvature,
  kScreen,
  kVertexMap,
  kLasso,
  kPath,
  kSoftSelection,
  kCoplanar,
  kImage,
  kInvert,
  kSelection,
};

const char* tool_falloff_id(ToolFalloff falloff);
const char* tool_falloff_label(ToolFalloff falloff);
bool tool_falloff_from_id(std::string_view id, ToolFalloff* out);

enum class ActionCenter : int {
  kAuto = 0,
  kSelection,
  kPivot,
  kParent,
  kOrigin,
  kScreen,
  kElement,
  kLocal,
  kBorder,
};

const char* action_center_id(ActionCenter center);
const char* action_center_label(ActionCenter center);
bool action_center_from_id(std::string_view id, ActionCenter* out);

enum class ActionAxis : int {
  kAuto = 0,
  kSelection,
  kElement,
  kLocal,
  kOrigin,
  kPivot,
  kParent,
  kScreen,
};

const char* action_axis_id(ActionAxis axis);
const char* action_axis_label(ActionAxis axis);
bool action_axis_from_id(std::string_view id, ActionAxis* out);

// Tool protocol vocabulary: `tool.set`, `tool.attr`, `tool.reset`, and the
// `notifier.tool.attr` broadcast. The command string format is Teto-owned;
// only the four tokens are observed.
enum class ToolProtocol : int {
  kSet = 0,
  kAttribute,
  kReset,
  kAttributeNotification,
};

const char* tool_protocol_id(ToolProtocol protocol);
bool tool_protocol_from_id(std::string_view id, ToolProtocol* out);
std::string tool_set_command(std::string_view tool_id);
std::string tool_attr_command(std::string_view name, std::string_view value);
std::string tool_reset_command();
std::string tool_attr_notification(std::string_view name);

// Active-tool state. `activate` starts a different tool at its defaults and
// keeps attributes when the same tool is re-activated; `reset` returns the
// active tool to its defaults. Both behaviours are Teto policy.
class ToolState {
 public:
  bool activate(std::string_view tool_id, std::string* err = nullptr);
  bool set_attribute(std::string_view name, std::string_view value,
                     std::string* err = nullptr);
  bool erase_attribute(std::string_view name);
  bool reset(std::string* err = nullptr);

  const std::string& active_id() const { return active_id_; }
  const ModelToolInfo* active_tool() const;
  bool active() const { return !active_id_.empty(); }
  const std::map<std::string, std::string>& attributes() const {
    return attributes_;
  }
  std::string attribute(std::string_view name) const;
  uint64_t revision() const { return revision_; }

  ActionCenter action_center() const { return action_center_; }
  ActionAxis action_axis() const { return action_axis_; }
  ToolFalloff falloff() const { return falloff_; }
  bool set_action_center(ActionCenter center);
  bool set_action_axis(ActionAxis axis);
  bool set_falloff(ToolFalloff falloff);

 private:
  std::string active_id_;
  std::map<std::string, std::string> attributes_;
  ActionCenter action_center_ = ActionCenter::kAuto;
  ActionAxis action_axis_ = ActionAxis::kAuto;
  ToolFalloff falloff_ = ToolFalloff::kLinear;
  uint64_t revision_ = 0;
};

}  // namespace tetopath
