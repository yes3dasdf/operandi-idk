// tetopath — node editor model (Phase 5d). See docs/design/02-node-editor.md.
#include "tetopath/nodegraph.h"

#include "tetopath/layer.h"

#include <algorithm>
#include <utility>

namespace tetopath {

namespace {

const Item* item_by_id(const Scene& scene, uint64_t id) {
  for (const Item& item : scene.items)
    if (item.id == id) return &item;
  return nullptr;
}

Item* item_by_id(Scene& scene, uint64_t id) {
  for (Item& item : scene.items)
    if (item.id == id) return &item;
  return nullptr;
}

bool is_texture(const std::string& type) {
  return type == "TexConstant" || type == "TexChecker" || type == "TexNoise" ||
         type == "TexImage" || type == "TexScratches";
}

// F8a scalar stage: Value/Density are scalar sources, Relay is a pass-through,
// and the math nodes fold to a number at plan time (src/core/material.cpp), so
// they are wireable. The rest of the vocabulary stays out of the port table
// until its phase lands.
bool is_scalar_math_node(const std::string& type) {
  return type == "Add" || type == "Subtract" || type == "Multiply" ||
         type == "Divide" || type == "Maximum" || type == "Minimum" ||
         type == "Mix";
}

bool is_aux(const std::string& type) {
  return type == "FloatValue" || type == "TransformValue" ||
         type == "UvwProj" || type == "Displacement" || type == "RoundEdges";
}

bool is_shape(const std::string& type) {
  return type == "Sphere" || type == "Plane" || type == "MeshRef" ||
         type == "OslSdf";
}

// Mesh IO source nodes. MeshFile is an authoring node: its `output` string is
// the path meshio intake reads. The plan resolves `MeshRef.meshFile` through
// the link, so the node is a real source, not a decorative file label.
bool is_mesh_source(const std::string& type) { return type == "MeshFile"; }

// Placeholder nodes are grouped by the role the source item played, so the
// graph keeps its left-to-right flow: geometry/light sources in the scene
// column, shading nodes in the texture column.
std::string source_role(const Item& item) {
  if (const Channel* c = item.find("sourceRole"))
    if (c->type == Channel::kString) return c->s;
  return "texture";
}

// The canvas labels a placeholder with the source family it stands in for
// (cmOctaneTexScratches, mesh, ...), not the generic SourceNode type.
std::string source_type_label(const Item& item) {
  if (const Channel* c = item.find("sourceType"))
    if (c->type == Channel::kString && !c->s.empty()) return c->s;
  return item.type;
}

int column_for(const Item& item) {
  if (item.type == "Material" || item.type == "MaterialOverride" ||
      is_layer_item(item.type))
    return 2;
  if (is_graph_vocabulary(item.type)) return 1;
  if (is_texture(item.type) || is_aux(item.type) || is_mesh_source(item.type)) return 1;
  if (is_shape(item.type)) return 3;
  if (is_source_node(item.type)) {
    const std::string role = source_role(item);
    return (role == "geometry" || role == "light") ? 0 : 1;
  }
  return 0;
}

std::string label(const Item& item) {
  return item.type + " '" + item.name + "'";
}

struct InputSpec {
  const char* channel;
  PortKind kind;
};

// The authoring port table (mirrors input_port_kind). Order is the pin order
// on the canvas.
const InputSpec* declared_inputs(const std::string& type, size_t* count) {
  static const InputSpec kMaterial[] = {
      {"albedo", PortKind::kTexture},
      {"roughness", PortKind::kTexture},
      {"specular", PortKind::kTexture},
      {"bump", PortKind::kTexture},
      {"normal", PortKind::kTexture},
      {"coatingBump", PortKind::kTexture},
      {"coatingNormal", PortKind::kTexture},
      {"displacement", PortKind::kDisplacement},
      {"roundEdges", PortKind::kRoundEdges},
  };
  static const InputSpec kScratches[] = {
      {"texture", PortKind::kTexture},
      {"frequency", PortKind::kScalar},
      {"steps", PortKind::kScalar},
      {"transform", PortKind::kTransform},
      {"projection", PortKind::kProjection},
  };
  static const InputSpec kDisplacement[] = {
      {"texture", PortKind::kTexture},
      {"amount", PortKind::kScalar},
      {"zero", PortKind::kScalar},
  };
  static const InputSpec kRoundEdges[] = {
      {"radius", PortKind::kScalar},
      {"roundness", PortKind::kScalar},
  };
  // A MaterialOverride sits on the material chain and authors only the
  // channels it replaces. `material` is the required base link.
  static const InputSpec kMaterialOverride[] = {
      {"material", PortKind::kMaterial},
      {"albedo", PortKind::kTexture},
      {"roughness", PortKind::kTexture},
      {"specular", PortKind::kTexture},
      {"roundEdges", PortKind::kRoundEdges},
  };
  static const InputSpec kMeshRef[] = {
      {"meshFile", PortKind::kMeshFile},
      {"material", PortKind::kMaterial},
  };
  // Native layer stack (docs/design/46 §9.3). The root compiles to a
  // material; groups and layers are tree edges.
  static const InputSpec kShaderTreeRoot[] = {
      {"material", PortKind::kMaterial},
      {"root", PortKind::kLayer},
  };
  static const InputSpec kShaderTreeGroup[] = {
      {"parent", PortKind::kLayer},
      {"mask", PortKind::kTexture},
  };
  static const InputSpec kShaderTreeLayer[] = {
      {"parent", PortKind::kLayer},
      {"mask", PortKind::kTexture},
      {"texture", PortKind::kTexture},
  };
  static const InputSpec kShape[] = {{"material", PortKind::kMaterial}};
  // PF5 post-layer pin: ChromaAberration takes the observed optional mask
  // texture. The CPU stack samples procedural textures in screen UV; an
  // image mask is rejected by the post build (loud, not silent).
  static const InputSpec kChromaAberration[] = {
      {"mask", PortKind::kTexture},
  };
  auto use = [&](const InputSpec* specs, size_t n) {
    *count = n;
    return specs;
  };
  if (type == "Material") return use(kMaterial, 9);
  if (type == "MaterialOverride") return use(kMaterialOverride, 5);
  if (type == "TexScratches") return use(kScratches, 5);
  if (type == "Displacement") return use(kDisplacement, 3);
  if (type == "RoundEdges") return use(kRoundEdges, 2);
  if (type == "MeshRef") return use(kMeshRef, 2);
  if (type == kShaderTreeRootType) return use(kShaderTreeRoot, 2);
  if (type == kShaderTreeGroupType) return use(kShaderTreeGroup, 2);
  if (type == kShaderTreeLayerType) return use(kShaderTreeLayer, 3);
  if (type == "ChromaAberration") return use(kChromaAberration, 1);
  if (is_shape(type)) return use(kShape, 1);
  *count = 0;
  return nullptr;
}

// A source node may only carry links into channels the plan actually reads.
// Anything else would be silently ignored, so the editor refuses to feed it.
bool has_undeclared_input(const Scene& scene, const Item& item) {
  for (const Link& link : scene.links) {
    if (link.to.id != item.id) continue;
    PortKind kind;
    if (!is_inert_import_channel(item.type, link.to.ch) &&
        !input_port_kind(item.type, link.to.ch, &kind)) {
      return true;
    }
  }
  return false;
}

bool reaches(const Scene& scene, uint64_t from, uint64_t target,
             std::vector<uint64_t>* seen) {
  if (from == target) return true;
  if (std::find(seen->begin(), seen->end(), from) != seen->end()) return false;
  seen->push_back(from);
  for (const Link& link : scene.links) {
    if (link.from.id == from && reaches(scene, link.to.id, target, seen))
      return true;
  }
  return false;
}

std::string link_label(const Item* src, const std::string& from_ch,
                       const Item* dst, const std::string& to_ch) {
  return (src ? label(*src) : std::string("item?")) + "." + from_ch + " -> " +
         (dst ? label(*dst) : std::string("item?")) + "." + to_ch;
}

}  // namespace

bool is_source_node(const std::string& type) { return type == "SourceNode"; }

// Channels an LXOB import can preserve on a native Material even though the
// renderer has no consumer for them yet. They exist so the source edge stays
// in the document and is visible in the editor; the port kind is inert and
// the editor refuses to create new links into it.
bool is_inert_import_channel(const std::string& type,
                             const std::string& channel) {
  if (type != "Material") return false;
  for (const char* ch :
       {"filmwidth",
        "filmIor", "coatingColor", "transmissionType", "metallicMode",
        "sheenBrdf",
        // Standard Surface inputs with no native texture port: the importer
        // folds their linked RGB values to inline channels and preserves the
        // source edge here (docs/design/15 §3.2).
        "specularColor", "emissionColor", "emissionWeight", "scattering",
        "subsurfaceColor", "radius", "sourceTransmissionColor",
        "sourceSheenColor"}) {
    if (channel == ch) return true;
  }
  return false;
}

bool output_port_kind(const std::string& type, PortKind* kind) {
  if (!kind) return false;
  if (type == "Material" || type == "MaterialOverride") {
    *kind = PortKind::kMaterial;
    return true;
  }
  if (type == kShaderTreeRootType) {
    *kind = PortKind::kMaterial;
    return true;
  }
  if (type == kShaderTreeGroupType || type == kShaderTreeLayerType) {
    *kind = PortKind::kLayer;
    return true;
  }
  if (is_texture(type)) {
    *kind = PortKind::kTexture;
    return true;
  }
  if (type == "FloatValue") {
    *kind = PortKind::kScalar;
    return true;
  }
  if (type == "Value" || type == "Density" || type == "Relay" ||
      is_scalar_math_node(type)) {
    *kind = PortKind::kScalar;
    return true;
  }
  if (type == "TransformValue") {
    *kind = PortKind::kTransform;
    return true;
  }
  if (type == "UvwProj") {
    *kind = PortKind::kProjection;
    return true;
  }
  if (type == "Displacement") {
    *kind = PortKind::kDisplacement;
    return true;
  }
  if (type == "RoundEdges") {
    *kind = PortKind::kRoundEdges;
    return true;
  }
  if (is_mesh_source(type)) {
    *kind = PortKind::kMeshFile;
    return true;
  }
  if (is_source_node(type)) {
    *kind = PortKind::kSource;
    return true;
  }
  return false;
}

bool input_port_kind(const std::string& type, const std::string& channel,
                     PortKind* kind) {
  if (!kind) return false;
  if (type == "Relay") {
    if (channel == "input") {
      *kind = PortKind::kScalar;
      return true;
    }
    return false;
  }
  if (is_scalar_math_node(type)) {
    if (channel == "a" || channel == "b") {
      *kind = PortKind::kScalar;
      return true;
    }
    if (type == "Mix" && channel == "factor") {
      *kind = PortKind::kScalar;
      return true;
    }
    return false;
  }
  if (type == "Material") {
    if (channel == "albedo" || channel == "roughness" || channel == "specular" ||
        channel == "bump" || channel == "normal" ||
        channel == "coatingBump" || channel == "coatingNormal") {
      *kind = PortKind::kTexture;
      return true;
    }
    if (channel == "displacement") {
      *kind = PortKind::kDisplacement;
      return true;
    }
    if (channel == "roundEdges") {
      *kind = PortKind::kRoundEdges;
      return true;
    }
    if (is_inert_import_channel(type, channel)) {
      *kind = PortKind::kInert;
      return true;
    }
    return false;
  }
  if (type == "MaterialOverride") {
    if (channel == "material") {
      *kind = PortKind::kMaterial;
      return true;
    }
    if (channel == "albedo" || channel == "roughness" ||
        channel == "specular") {
      *kind = PortKind::kTexture;
      return true;
    }
    if (channel == "roundEdges") {
      *kind = PortKind::kRoundEdges;
      return true;
    }
    return false;
  }
  if (type == "TexScratches") {
    if (channel == "texture") {
      *kind = PortKind::kTexture;
      return true;
    }
    if (channel == "frequency" || channel == "steps") {
      *kind = PortKind::kScalar;
      return true;
    }
    if (channel == "transform") {
      *kind = PortKind::kTransform;
      return true;
    }
    if (channel == "projection") {
      *kind = PortKind::kProjection;
      return true;
    }
    return false;
  }
  if (type == "Displacement") {
    if (channel == "texture") {
      *kind = PortKind::kTexture;
      return true;
    }
    if (channel == "amount" || channel == "zero") {
      *kind = PortKind::kScalar;
      return true;
    }
    return false;
  }
  if (type == "RoundEdges") {
    if (channel == "radius" || channel == "roundness") {
      *kind = PortKind::kScalar;
      return true;
    }
    return false;
  }
  if (type == "MeshRef") {
    if (channel == "meshFile") {
      *kind = PortKind::kMeshFile;
      return true;
    }
    if (channel == "material") {
      *kind = PortKind::kMaterial;
      return true;
    }
    return false;
  }
  if (type == kShaderTreeRootType) {
    if (channel == "material") {
      *kind = PortKind::kMaterial;
      return true;
    }
    if (channel == "root") {
      *kind = PortKind::kLayer;
      return true;
    }
    return false;
  }
  if (type == kShaderTreeGroupType) {
    if (channel == "parent") {
      *kind = PortKind::kLayer;
      return true;
    }
    if (channel == "mask") {
      *kind = PortKind::kTexture;
      return true;
    }
    return false;
  }
  if (type == kShaderTreeLayerType) {
    if (channel == "parent") {
      *kind = PortKind::kLayer;
      return true;
    }
    if (channel == "mask" || channel == "texture") {
      *kind = PortKind::kTexture;
      return true;
    }
    return false;
  }
  if (type == "ChromaAberration") {
    if (channel == "mask") {
      *kind = PortKind::kTexture;
      return true;
    }
    return false;
  }
  if (is_shape(type) && channel == "material") {
    *kind = PortKind::kMaterial;
    return true;
  }
  // SourceNode inputs are projected from document links by layout_graph and
  // are intentionally absent from the authoring table.
  return false;
}

const char* port_kind_name(PortKind kind) {
  switch (kind) {
    case PortKind::kMaterial: return "material";
    case PortKind::kLayer: return "layer";
    case PortKind::kTexture: return "texture";
    case PortKind::kScalar: return "scalar";
    case PortKind::kTransform: return "transform";
    case PortKind::kProjection: return "projection";
    case PortKind::kDisplacement: return "displacement";
    case PortKind::kRoundEdges: return "round-edges";
    case PortKind::kMeshFile: return "mesh-file";
    case PortKind::kSource: return "import-only";
    case PortKind::kInert: return "inert";
  }
  return "texture";
}

// ── F8a graph vocabulary (docs/design/65 §F8a) ─────────────────────────────
// Every kind the reference noodle graphs use is named here, grouped as the
// design table groups them. Naming them is not implementing them: the port
// table below stays closed, and each row carries the refusal the UI shows and
// the phase that will replace that refusal with real ports and plan semantics.
const GraphVocabularyEntry kGraphVocabulary[] = {
    // Coordinates
    {"TextureCoordinate", "Coordinates", "pattern",
     "F8b: coordinate outputs are not reflected onto material ports yet"},
    {"Mapping", "Coordinates", "pattern",
     "F8b: mapping needs the pattern transport table"},
    {"DirectionInput", "Coordinates", "pattern",
     "F8b: direction output needs the pattern transport table"},
    // Values — scalar sources; plan lowering landed with F8a.
    {"Density", "Values", "pattern", nullptr},
    {"Value", "Values", "pattern", nullptr},
    // Relay is a typed pass-through, so aliases and source pass-through
    // outputs stay real ports instead of becoming a fake math node.
    {"Relay", "Values", "pattern", nullptr},
    // Math — constant folding at plan time (F8a).
    {"Add", "Math", "pattern", nullptr},
    {"Subtract", "Math", "pattern", nullptr},
    {"Multiply", "Math", "pattern", nullptr},
    {"Divide", "Math", "pattern", nullptr},
    {"Maximum", "Math", "pattern", nullptr},
    {"Minimum", "Math", "pattern", nullptr},
    {"Mix", "Math", "pattern", nullptr},
    // Ramp
    {"ColorRamp", "Ramp", "pattern",
     "F8a: ramp evaluation lands with the pattern plan"},
    // Bump
    {"Bump", "Bump", "pattern",
     "F8c: bump evaluates from the OslHit differential lanes on Metal"},
    // BSDF
    {"DiffuseBSDF", "BSDF", "bsdf",
     "F8c: BSDF nodes feed the closure packet after F8b"},
    {"VelvetBSDF", "BSDF", "bsdf",
     "F8c: BSDF nodes feed the closure packet after F8b"},
    {"GlossyBSDF", "BSDF", "bsdf",
     "F8c: BSDF nodes feed the closure packet after F8b"},
    // Combine
    {"MixShader", "Combine", "combine",
     "F8b: shader groups and closure mixtures land with graph lowering"},
    {"MaterialOutput", "Combine", "combine",
     "F8b: graph output binding lands with shader groups"},
};

constexpr size_t kGraphVocabularyCount =
    sizeof(kGraphVocabulary) / sizeof(kGraphVocabulary[0]);

const GraphVocabularyEntry* vocab_find(const std::string& type) {
  for (size_t i = 0; i < kGraphVocabularyCount; ++i) {
    if (type == kGraphVocabulary[i].type) return &kGraphVocabulary[i];
  }
  return nullptr;
}

const GraphVocabularyEntry* graph_vocabulary(size_t* count) {
  if (count) *count = kGraphVocabularyCount;
  return kGraphVocabulary;
}

bool is_graph_vocabulary(const std::string& type) {
  return vocab_find(type) != nullptr;
}

const char* graph_vocabulary_refusal(const std::string& type) {
  const GraphVocabularyEntry* row = vocab_find(type);
  return row ? row->refusal : nullptr;
}

const char* family_name(const std::string& type) {
  if (const GraphVocabularyEntry* row = vocab_find(type)) return row->family;
  if (type == "Material" || type == "MaterialOverride") return "material";
  if (is_layer_item(type)) return "layer";
  if (is_texture(type) || is_aux(type)) return "texture";
  if (is_mesh_source(type)) return "mesh";
  if (is_shape(type)) return "shape";
  if (is_source_node(type)) return "source";
  return "scene";
}

const GraphNode* NodeGraphLayout::find(uint64_t id) const {
  for (const GraphNode& node : nodes)
    if (node.id == id) return &node;
  return nullptr;
}

const NodePort* NodeGraphLayout::input(uint64_t id,
                                       const std::string& channel) const {
  const GraphNode* node = find(id);
  if (!node) return nullptr;
  for (const NodePort& port : node->inputs)
    if (port.channel == channel) return &port;
  return nullptr;
}

const NodePort* NodeGraphLayout::output(uint64_t id,
                                        const std::string& channel) const {
  const GraphNode* node = find(id);
  if (!node) return nullptr;
  for (const NodePort& port : node->outputs)
    if (port.channel == channel) return &port;
  return nullptr;
}

NodeGraphLayout layout_graph(const Scene& scene) {
  using namespace nodegraph;

  NodeGraphLayout layout;
  float column_y[kColumns];
  int column_rows[kColumns] = {0};
  for (float& y : column_y) y = kMargin;

  for (const Item& item : scene.items) {
    GraphNode node;
    node.id = item.id;
    if (is_source_node(item.type)) {
      if (const Channel* c = item.find("sourceOrdinal"))
        if (c->type == Channel::kInt) node.source_ordinal = static_cast<int>(c->i);
    }
    node.type = is_source_node(item.type) ? source_type_label(item) : item.type;
    node.name = item.name;
    node.family = family_name(item.type);
    node.column = column_for(item);
    node.row = column_rows[node.column]++;
    node.w = kNodeWidth;

    PortKind kind;
    if (output_port_kind(item.type, &kind)) {
      NodePort port;
      port.channel = "output";
      port.kind = kind;
      node.outputs.push_back(std::move(port));
    }
    if (item.type == "Material") {
      size_t spec_count = 0;
      const InputSpec* specs = declared_inputs(item.type, &spec_count);
      for (size_t i = 0; i < spec_count; ++i) {
        NodePort port;
        port.channel = specs[i].channel;
        port.kind = specs[i].kind;
        node.inputs.push_back(std::move(port));
      }
      // Imported links into channels the plan does not evaluate yet still get
      // a pin so the source edge is visible (and read-only).
      for (const Link& link : scene.links) {
        if (link.to.id != item.id) continue;
        if (!is_inert_import_channel(item.type, link.to.ch)) continue;
        NodePort port;
        port.channel = link.to.ch;
        port.kind = PortKind::kInert;
        node.inputs.push_back(std::move(port));
      }
    } else if (is_source_node(item.type)) {
      // Placeholder inputs are whatever the document links into it. They are
      // projected from links, never authored through the port table.
      for (const Link& link : scene.links) {
        if (link.to.id != item.id) continue;
        bool present = false;
        for (const NodePort& existing : node.inputs)
          if (existing.channel == link.to.ch) present = true;
        if (present) continue;
        NodePort port;
        port.channel = link.to.ch;
        port.kind = PortKind::kSource;
        node.inputs.push_back(std::move(port));
      }
    } else {
      size_t spec_count = 0;
      const InputSpec* specs = declared_inputs(item.type, &spec_count);
      for (size_t i = 0; i < spec_count; ++i) {
        NodePort port;
        port.channel = specs[i].channel;
        port.kind = specs[i].kind;
        node.inputs.push_back(std::move(port));
      }
    }

    const size_t rows = std::max(node.inputs.size(), node.outputs.size());
    node.h = std::max(44.0f, kHeaderHeight + float(rows) * kPinRow + kNodePad);
    node.x = kMargin + float(node.column) * (kNodeWidth + kColumnGap);
    node.y = column_y[node.column];

    for (size_t i = 0; i < node.inputs.size(); ++i) {
      node.inputs[i].x = node.x;
      node.inputs[i].y = node.y + kHeaderHeight + (float(i) + 0.5f) * kPinRow;
      node.inputs[i].connected =
          scene.link_into(OutRef{node.id, node.inputs[i].channel}) != nullptr;
    }
    for (size_t i = 0; i < node.outputs.size(); ++i) {
      node.outputs[i].x = node.x + node.w;
      node.outputs[i].y = node.y + kHeaderHeight + (float(i) + 0.5f) * kPinRow;
      for (const Link& link : scene.links) {
        if (link.from.id == node.id && link.from.ch == node.outputs[i].channel) {
          node.outputs[i].connected = true;
          break;
        }
      }
    }

    column_y[node.column] += node.h + kRowGap;
    layout.nodes.push_back(std::move(node));
  }

  layout.width = 2.0f * kMargin + float(kColumns) * kNodeWidth +
                 float(kColumns - 1) * kColumnGap;
  layout.height = 0.0f;
  for (int c = 0; c < kColumns; ++c) {
    if (column_rows[c] == 0) continue;
    layout.height = std::max(layout.height, column_y[c] - kRowGap);
  }
  layout.height += kMargin;
  if (layout.nodes.empty()) layout.height = 2.0f * kMargin;

  for (const Link& link : scene.links) {
    const NodePort* from = layout.output(link.from.id, link.from.ch);
    const NodePort* to = layout.input(link.to.id, link.to.ch);
    if (!from || !to) continue;  // unsupported/malformed edge: not drawable
    GraphEdge edge;
    edge.from = link.from.id;
    edge.to = link.to.id;
    edge.from_channel = link.from.ch;
    edge.to_channel = link.to.ch;
    layout.edges.push_back(std::move(edge));
  }
  return layout;
}

NodeLinkResult can_link(const Scene& scene, const OutRef& from,
                        const OutRef& to, std::string* err) {
  const Item* src = item_by_id(scene, from.id);
  const Item* dst = item_by_id(scene, to.id);
  if (!src) {
    if (err) *err = "link source item " + std::to_string(from.id) + " does not exist";
    return NodeLinkResult::kUnknownSource;
  }
  if (!dst) {
    if (err) *err = "link target item " + std::to_string(to.id) + " does not exist";
    return NodeLinkResult::kUnknownTarget;
  }
  if (from.id == to.id) {
    if (err) *err = "cannot link " + label(*src) + " to itself";
    return NodeLinkResult::kSameNode;
  }

  PortKind out_kind;
  if (from.ch != "output" || !output_port_kind(src->type, &out_kind)) {
    if (err) *err = link_label(src, from.ch, dst, to.ch) + ": source has no 'output' port";
    return NodeLinkResult::kNotAnOutput;
  }

  if (is_source_node(dst->type)) {
    if (err) *err = link_label(src, from.ch, dst, to.ch) +
                    ": imported placeholder inputs are read-only";
    return NodeLinkResult::kReadOnly;
  }

  PortKind in_kind;
  if (!input_port_kind(dst->type, to.ch, &in_kind)) {
    if (err) *err = link_label(src, from.ch, dst, to.ch) + ": target has no such input";
    return NodeLinkResult::kNotAnInput;
  }

  if (out_kind == PortKind::kSource || in_kind == PortKind::kSource ||
      in_kind == PortKind::kInert) {
    if (err) *err = link_label(src, from.ch, dst, to.ch) +
                    ": imported/inert edges are read-only";
    return NodeLinkResult::kReadOnly;
  }

  if (out_kind != in_kind) {
    if (err) {
      *err = link_label(src, from.ch, dst, to.ch) + ": " +
             port_kind_name(out_kind) + " cannot drive " +
             port_kind_name(in_kind);
    }
    return NodeLinkResult::kTypeMismatch;
  }

  // Nested-parameter honesty: the source node may only carry links into
  // channels the plan reads (declared inputs). An undeclared link would be
  // silently ignored at shading time (honesty contract).
  if (src->type != "Material" && has_undeclared_input(scene, *src)) {
    if (err) {
      *err = link_label(src, from.ch, dst, to.ch) +
             ": the source carries a nested input this node does not declare";
    }
    return NodeLinkResult::kNestedTexture;
  }

  std::vector<uint64_t> seen;
  if (reaches(scene, to.id, from.id, &seen)) {
    if (err) {
      *err = link_label(src, from.ch, dst, to.ch) +
             ": the link would close a cycle";
    }
    return NodeLinkResult::kCycle;
  }
  return NodeLinkResult::kOk;
}

NodeLinkResult link_nodes(Scene* scene, const OutRef& from, const OutRef& to,
                          bool* replaced, std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return NodeLinkResult::kUnknownSource;
  }
  const NodeLinkResult check = can_link(*scene, from, to, err);
  if (check != NodeLinkResult::kOk) return check;

  const bool had = scene->link_into(to) != nullptr;
  if (had) {
    scene->links.erase(
        std::remove_if(scene->links.begin(), scene->links.end(),
                       [&](const Link& link) {
                         return link.to.id == to.id && link.to.ch == to.ch;
                       }),
        scene->links.end());
  }
  Link link;
  link.from = from;
  link.to = to;
  scene->links.push_back(link);
  if (replaced) *replaced = had;
  return NodeLinkResult::kOk;
}

NodeLinkResult unlink_input(Scene* scene, const OutRef& to, std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return NodeLinkResult::kUnknownTarget;
  }
  const Item* dst = item_by_id(*scene, to.id);
  if (!dst) {
    if (err) *err = "link target item " + std::to_string(to.id) + " does not exist";
    return NodeLinkResult::kUnknownTarget;
  }
  if (is_source_node(dst->type)) {
    if (err) *err = label(*dst) + "." + to.ch +
                    " is an imported placeholder input (read-only)";
    return NodeLinkResult::kReadOnly;
  }
  PortKind kind;
  if (!input_port_kind(dst->type, to.ch, &kind)) {
    if (err) *err = label(*dst) + "." + to.ch + " is not an input";
    return NodeLinkResult::kNotAnInput;
  }
  if (kind == PortKind::kInert) {
    if (err) *err = label(*dst) + "." + to.ch +
                    " is an imported inert channel (read-only)";
    return NodeLinkResult::kReadOnly;
  }
  for (auto it = scene->links.begin(); it != scene->links.end(); ++it) {
    if (it->to.id == to.id && it->to.ch == to.ch) {
      scene->links.erase(it);
      return NodeLinkResult::kOk;
    }
  }
  if (err) *err = label(*dst) + "." + to.ch + " has no incoming link";
  return NodeLinkResult::kNoLink;
}

}  // namespace tetopath
