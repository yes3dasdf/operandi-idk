// tetopath -- node catalog: the nested "Add Node" menu and its chain templates.
//
// The catalog is authoring data, not document data (docs/design/45). It is a
// small, strict XML file: groups nest arbitrarily, and a group holds entries
// or chains. An entry instantiates one item; a chain instantiates several
// items and the links between them (a "subchain" in the UI).
//
// The reader never guesses. Wrong element names, duplicate ids, dangling link
// endpoints, malformed channel values, or a bad format/version fail with the
// line number, exactly like the scene and library readers. Entries the
// renderer cannot evaluate are marked `enabled="false"` with a `reason`; the
// UI shows them disabled instead of pretending they do something.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tetopath/scene.h"

namespace tetopath {

inline constexpr const char* kNodeCatalogFormat = "tetopath-node-catalog";
inline constexpr int kNodeCatalogVersion = 1;

// One channel a template writes when the node is instantiated.
struct NodeTemplateChannel {
  std::string name;
  Channel value;
};

// One item a catalog entry/chain creates. `local_id` is only meaningful
// inside the chain; it is remapped to a fresh scene id on instantiation.
struct NodeTemplate {
  std::string local_id;
  std::string type;
  std::string name;
  bool enabled = true;
  std::string reason;
  std::vector<NodeTemplateChannel> channels;
};

// One link between two templates, by local id.
struct NodeLinkTemplate {
  std::string from;
  std::string from_channel{"output"};
  std::string to;
  std::string to_channel;
};

// A leaf in the Add Node menu: either one node (nodes.size() == 1, no links)
// or a subchain (several nodes + links). `command` lets the app route an entry
// to a specialised action instead of plain instantiation, e.g. "import-mesh"
// opens the mesh path field and then calls the meshio intake path.
struct NodeCatalogEntry {
  std::string id;
  std::string label;
  bool enabled = true;
  std::string reason;
  std::string command;
  std::string accept;    // command-specific extensions, e.g. ".obj,.gltf,.glb"
  std::string source;    // provenance note shown in the tooltip
  // Mesh-IO defaults: used by command="import-mesh". 0 keeps the plan default.
  int subdivision_level = 0;
  bool smooth_shading = true;
  std::vector<NodeTemplate> nodes;
  std::vector<NodeLinkTemplate> links;

  [[nodiscard]] bool is_chain() const { return nodes.size() > 1 || !links.empty(); }
};

// A group of groups/entries. The root group has an empty id and the catalog's
// display label; children render as nested ImGui menus.
struct NodeCatalogGroup {
  std::string id;
  std::string label;
  std::vector<NodeCatalogGroup> groups;
  std::vector<NodeCatalogEntry> entries;
};

struct NodeCatalog {
  std::string format;
  int version = 0;
  NodeCatalogGroup root;

  // Strict reader for the XML catalog. Returns false and leaves `this`
  // untouched on the first error; *err carries the line number.
  bool parse_from_text(const std::string& text, std::string* err);
  std::string dump_to_text() const;  // deterministic, for tests/export

  [[nodiscard]] const NodeCatalogEntry* find(const std::string& id) const;
  [[nodiscard]] size_t entry_count() const;
};

// Reads a catalog file (the parser above owns validation).
bool load_node_catalog_file(const std::string& path, NodeCatalog* out,
                            std::string* err);

}  // namespace tetopath
