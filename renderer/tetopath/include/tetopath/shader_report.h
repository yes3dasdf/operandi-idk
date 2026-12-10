// tetopath — read-only views over the Host shader-tree import artefacts.
//
// `tools/import_lxo.py` writes two files beside an imported scene:
//
//   <stem>.tree.json    the SourceTree IR (nodes, roles, scopes, roots)
//   <stem>.import.json  the translation report (summary, mapping, evidence)
//
// `library/host/shader_tree_map.json` is the strict source-type catalog. Both
// the report and the catalog are data, not a second scene: this module only
// parses them for the Teto Source/Coverage views (docs/design/46 section 8).
// It never edits a document and never feeds the renderer.
#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace tetopath {

// One catalog/report mapping row. The catalog carries notes and a
// simplification; the report carries only the fields it translated.
struct ShaderMapping {
  std::string source;   // source record type (cmOctane..., scene, mesh, ...)
  std::string target;   // native item type, empty when nothing consumes it
  std::string status;   // native | folded | inert | unsupported | unverified
  std::string slice;    // landed | P5 | defer | ...
  std::vector<std::string> evidence;  // inventory rows, e.g. "Texture layers"
  std::string notes;           // catalog reviewer note
  std::string simplification;  // catalog simplification text
};

// The source-type catalog (`library/host/shader_tree_map.json`).
struct ShaderCatalog {
  std::string path;
  std::string format;
  int version{0};
  std::string description;
  std::vector<ShaderMapping> entries;
  bool loaded{false};
  std::string error;

  [[nodiscard]] auto find(const std::string& source_type) const
      -> const ShaderMapping*;
};

// One node of the SourceTree IR (`<stem>.tree.json`).
struct ShaderSourceNode {
  std::string id;
  std::string parent;
  std::string name;
  std::string type;
  std::string role;   // geometry | material | texture | camera | light | ...
  std::string scope;  // scene | local
  int ordinal{0};
  int order{0};
  std::vector<std::string> children;
  std::vector<std::string> links;
  std::size_t channel_count{0};
};

// The combined import report. Either sibling file may be absent; the struct
// records which paths were found so the UI can name the gap instead of
// pretending the view is complete.
struct ShaderReport {
  std::string path;         // the path the user loaded
  std::string report_path;  // <stem>.import.json when found
  std::string tree_path;    // <stem>.tree.json when found
  std::string source_file;  // source .lxo path recorded by the importer
  std::string source_format;
  std::string tree_format;
  int tree_version{0};
  bool loaded{false};
  std::string error;
  std::vector<std::string> warnings;

  std::vector<ShaderSourceNode> nodes;
  std::vector<std::string> roots;
  std::vector<ShaderMapping> mapping;

  // Report summary fields the CLI prints. Zero means "not present".
  int items_total{0};
  int translated_items{0};
  int native_items{0};
  int placeholder_items{0};
  int native_links{0};
  int simplification_count{0};
  std::map<std::string, int> by_role;
  std::map<std::string, int> by_scope;
  std::map<std::string, int> by_status;

  [[nodiscard]] auto find_node(const std::string& id) const
      -> const ShaderSourceNode*;
  [[nodiscard]] auto find_mapping(const std::string& source_type) const
      -> const ShaderMapping*;
  // Nodes whose source type has the same mapping; used by the inspector.
  [[nodiscard]] auto nodes_for_mapping(const ShaderMapping& mapping) const
      -> std::vector<const ShaderSourceNode*>;
};

bool load_shader_catalog(const std::string& path,
                         ShaderCatalog* catalog,
                         std::string* error);

// Loads a `.import.json`, `.tree.json`, or `.mrx` path. The sibling file is
// derived from the same stem, so either artefact can be opened.
bool load_shader_report(const std::string& path,
                        ShaderReport* report,
                        std::string* error);

}  // namespace tetopath
