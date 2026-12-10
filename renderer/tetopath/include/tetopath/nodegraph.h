// tetopath — node editor model (Phase 5d).
//
// The scene document is the graph store (docs/architecture/02 §2). This module
// projects it into a deterministic, read-only layout and offers the two link
// edits the Phase 3 plan consumes:
//
//   Material.output -> shape.material
//   Tex*.output     -> Material.albedo | roughness | specular
//
// Offering arbitrary channels would let the editor author links the plan
// refuses; the port table stays closed until the engine grows a family.
// Layout is UI state (computed), never document state.
//
// Contract: docs/design/02-node-editor.md.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "tetopath/scene.h"

namespace tetopath {

enum class PortKind {
  kMaterial,
  kLayer,       // ShaderTreeRoot/Group/Layer tree edge
  kTexture,
  kScalar,      // FloatValue -> numeric parameter
  kTransform,   // TransformValue -> texture transform
  kProjection,  // UvwProj -> texture projection
  kDisplacement,// Displacement -> Material.displacement
  kRoundEdges,  // RoundEdges -> Material.roundEdges
  kMeshFile,    // MeshFile -> MeshRef.meshFile (meshio intake path)
  kSource,  // imported SourceNode output; inert, read-only
  kInert,   // imported-only channel on a native item; inert, read-only
};

enum class NodeLinkResult {
  kOk,
  kUnknownSource,
  kUnknownTarget,
  kNotAnOutput,     // source type has no synthetic `output` port
  kNotAnInput,      // target type/channel is not a declared input
  kSameNode,
  kTypeMismatch,    // material vs texture etc.
  kNestedTexture,   // unsupported nested texture/value input
  kCycle,           // the link would close a cycle
  kNoLink,          // unlink: the input has no incoming link
  kReadOnly,        // imported placeholder edge; not editable by the UI
};

struct NodePort {
  std::string channel;
  PortKind kind = PortKind::kTexture;
  bool connected = false;
  float x = 0.0f, y = 0.0f;  // pin center in layout space
};

struct GraphNode {
  uint64_t id = 0;
  // Ordinal recorded by an importer `SourceNode`; -1 for native items. It is
  // the stable join key back to `<stem>.tree.json` (design 46 section 8).
  int source_ordinal = -1;
  std::string type;
  std::string name;
  std::string family;  // "scene", "texture", "material", "shape"
  int column = 0;
  int row = 0;
  float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
  std::vector<NodePort> inputs;
  std::vector<NodePort> outputs;
};

struct GraphEdge {
  uint64_t from = 0;
  uint64_t to = 0;
  std::string from_channel;
  std::string to_channel;
};

struct NodeGraphLayout {
  std::vector<GraphNode> nodes;
  std::vector<GraphEdge> edges;
  float width = 0.0f;
  float height = 0.0f;

  const GraphNode* find(uint64_t id) const;
  const NodePort* input(uint64_t id, const std::string& channel) const;
  const NodePort* output(uint64_t id, const std::string& channel) const;
};

namespace nodegraph {
inline constexpr float kNodeWidth = 156.0f;
inline constexpr float kHeaderHeight = 26.0f;
inline constexpr float kPinRow = 18.0f;
inline constexpr float kNodePad = 9.0f;
inline constexpr float kMargin = 18.0f;
inline constexpr float kColumnGap = 48.0f;
inline constexpr float kRowGap = 26.0f;
inline constexpr int kColumns = 4;
}  // namespace nodegraph

// Deterministic layout: column by family, row by document order. Linking never
// moves a node, so the view stays stable while the graph is edited.
NodeGraphLayout layout_graph(const Scene& scene);

// The closed port table, shared by the layout, the UI, and the gate.
bool output_port_kind(const std::string& type, PortKind* kind);
bool input_port_kind(const std::string& type, const std::string& channel,
                     PortKind* kind);
const char* port_kind_name(PortKind kind);
const char* family_name(const std::string& type);

// F8a graph vocabulary (docs/design/65 section F8a). A row exists for every
// node kind the reference noodle graphs use. `refusal` is non-null while the
// kind has no plan semantics; a null refusal means the kind is implemented and
// carries real ports in the closed table below. An unimplemented kind is never
// wireable, so the editor can name it and refuse it honestly instead of
// offering a decorative pin. Each refusal names the phase that unlocks it.
struct GraphVocabularyEntry {
  const char* type;
  const char* group;   // Coordinates, Values, Math, Ramp, Bump, BSDF, Combine
  const char* family;  // layout family, see family_name()
  const char* refusal;
};

const GraphVocabularyEntry* graph_vocabulary(size_t* count);
bool is_graph_vocabulary(const std::string& type);
// nullptr when the type is not vocabulary; never nullptr for a vocabulary row.
const char* graph_vocabulary_refusal(const std::string& type);

// `SourceNode` is the inert placeholder the LXOB importer emits for a node
// family with no native consumer (docs/design/15-lxo-node-import.md §3.5).
// It is a real graph node with real edges, but the plan never evaluates it and
// the editor never rewires it.
bool is_source_node(const std::string& type);
bool is_inert_import_channel(const std::string& type,
                             const std::string& channel);

// Validation only; never mutates.
NodeLinkResult can_link(const Scene& scene, const OutRef& from,
                        const OutRef& to, std::string* err);

// Adds the link, replacing any existing link into `to`. A refused edit leaves
// the document untouched.
NodeLinkResult link_nodes(Scene* scene, const OutRef& from, const OutRef& to,
                          bool* replaced, std::string* err);

// Removes the incoming link into `to`, if present.
NodeLinkResult unlink_input(Scene* scene, const OutRef& to, std::string* err);

}  // namespace tetopath
