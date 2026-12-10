// tetopath - shader-tree report/catalog gate (docs/design/46 section 8).
//
// The Source and Coverage views are only honest if the C++ reader agrees with
// the Python importer. This test runs the real importer on the committed
// example1.lxo fixture, loads the produced `.import.json` and `.tree.json`
// through the core reader, and pins the counts/statuses the CLI reports.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "tetopath/nodegraph.h"
#include "tetopath/scene.h"
#include "tetopath/shader_report.h"

using namespace tetopath;

namespace {

int checks = 0;

void ok(const bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

}  // namespace

int main() {
  namespace fs = std::filesystem;

  std::error_code ec;
  fs::create_directories("build", ec);
  const std::string fixture = "library/scene-mesh/imports/example1.lxo";
  ok(fs::is_regular_file(fixture), "example1.lxo fixture is present");

  const std::string stem = "build/shader_report_smoke";
  const std::string command =
      "python3 tools/import_lxo.py '" + fixture + "' '" + stem +
      ".mrx' > build/shader_report_smoke.log 2>&1";
  ok(std::system(command.c_str()) == 0, "importer runs on example1.lxo");

  const std::string report_path = stem + ".import.json";
  const std::string tree_path = stem + ".tree.json";
  ok(fs::is_regular_file(report_path), "importer writes the import report");
  ok(fs::is_regular_file(tree_path), "importer writes the source tree");

  ShaderReport report;
  std::string error;
  ok(load_shader_report(report_path, &report, &error),
     "import report loads through the core reader");
  ok(report.loaded, "loaded report is marked loaded");
  ok(report.error.empty(), "loaded report has no error");
  ok(report.report_path == report_path, "report path recorded");
  ok(report.tree_path == tree_path, "sibling source tree discovered");
  ok(report.source_file == fixture, "source file recorded");
  ok(report.source_format == "lxob", "source format recorded");
  ok(report.tree_format == "tetopath-source-tree", "tree format recorded");
  ok(report.tree_version == 1, "tree version recorded");

  ok(report.items_total == 66, "summary itemsTotal matches the CLI");
  ok(report.translated_items == 24, "summary translatedItems matches");
  ok(report.native_items == 27, "summary nativeItems matches");
  ok(report.placeholder_items == 2, "summary placeholderItems matches");
  ok(report.native_links == 18, "summary nativeLinks matches");
  // The importer records a simplification for the native TexScratches field
  // and for roundEdges' non-shading source mode, so the fixture has seven.
  ok(report.simplification_count == 7, "summary simplifications matches");

  ok(report.nodes.size() == 66, "tree node count matches");
  ok(report.roots.size() == 57, "tree root count matches");
  ok(report.by_role.at("material") == 7, "material role count matches");
  ok(report.by_role.at("texture") == 19, "texture role count matches");
  ok(report.by_scope.at("scene") == 64, "scene scope count matches");
  ok(report.by_scope.at("local") == 2, "local scope count matches");
  ok(report.by_status.at("native") == 14, "native status count matches");
  ok(report.by_status.at("folded") == 5, "folded status count matches");
  ok(report.by_status.at("inert") == 7, "inert status count matches");
  ok(report.by_status.at("unsupported") == 2, "unsupported status count matches");
  ok(report.by_status.at("unverified") == 0, "unverified status count matches");

  ok(report.mapping.size() == 28, "mapping row count matches");
  const ShaderMapping* const scene_mapping = report.find_mapping("scene");
  ok(scene_mapping != nullptr, "scene mapping is present");
  ok(scene_mapping->status == "inert", "scene maps inert");
  ok(scene_mapping->slice == "P5", "scene records its unblocking slice");
  ok(!scene_mapping->evidence.empty(), "scene mapping cites evidence");
  const ShaderMapping* const standard =
      report.find_mapping("cmOctaneMatStandardSurface");
  ok(standard != nullptr, "standard-surface mapping is present");
  ok(standard->status == "native", "standard-surface maps native");
  ok(standard->target == "Material", "standard-surface target is Material");

  const ShaderSourceNode* const root = report.find_node("n0");
  ok(root != nullptr, "root node is findable by id");
  ok(root->name == "fdhf Nodes", "root node name parsed");
  ok(root->role == "group", "root node role parsed");
  ok(root->scope == "scene", "root node scope parsed");
  const ShaderSourceNode* const mesh = report.find_node("n1");
  ok(mesh != nullptr, "mesh node is findable by id");
  ok(mesh->type == "mesh", "mesh node type parsed");
  ok(mesh->channel_count > 0, "source channels counted");

  const std::vector<const ShaderSourceNode*> scene_nodes =
      report.nodes_for_mapping(*scene_mapping);
  ok(scene_nodes.size() == 1, "scene mapping resolves to one source node");

  ok(report.warnings.empty(), "complete sibling pair has no warning");

  // Opening the source tree instead of the report must produce the same view.
  ShaderReport from_tree;
  ok(load_shader_report(tree_path, &from_tree, &error),
     "source tree path loads through the same reader");
  ok(from_tree.nodes.size() == report.nodes.size(),
     "tree-first load has the same node count");
  ok(from_tree.mapping.size() == report.mapping.size(),
     "tree-first load discovers the sibling mapping");
  ok(from_tree.report_path == report_path, "tree-first load finds the report");

  // The strict catalog is the shared status source for the badges.
  const char* catalog_candidates[] = {
      "library/host/shader_tree_map.json",
      "../library/host/shader_tree_map.json",
      "../../library/host/shader_tree_map.json",
      "shader_tree_map.json",
      "Resources/shader_tree_map.json",
  };
  ShaderCatalog catalog;
  bool catalog_loaded = false;
  for (const char* path : catalog_candidates) {
    if (load_shader_catalog(path, &catalog, &error)) {
      catalog_loaded = true;
      break;
    }
  }
  ok(catalog_loaded, "committed shader-tree catalog loads");
  ok(catalog.loaded, "catalog is marked loaded");
  ok(catalog.format == "tetopath-host-shader-map", "catalog format");
  ok(catalog.version == 1, "catalog version");
  ok(catalog.entries.size() == 53, "catalog entry count");
  ok(catalog.find("scene") != nullptr, "catalog finds scene");
  ok(catalog.find("scene")->status == "inert", "catalog scene status");
  ok(!catalog.find("scene")->notes.empty(), "catalog keeps reviewer notes");
  ok(catalog.find("cmOctaneMatStandardSurface") != nullptr,
     "catalog finds standard surface");
  ok(catalog.find("no-such-source") == nullptr, "unknown source is not found");

  ShaderCatalog bad;
  ok(!load_shader_catalog("build/no-such-shader-map.json", &bad, &error),
     "missing catalog is refused");
  ok(!bad.error.empty(), "missing catalog names the gap");

  ShaderReport missing;
  ok(!load_shader_report("build/no-such-report.import.json", &missing, &error),
     "missing report is refused");
  ok(!missing.error.empty(), "missing report names the gap");

  // Source -> Graph join: the importer writes `sourceOrdinal` on every inert
  // placeholder, and layout_graph carries it so the Source inspector can
  // reveal the exact node instead of guessing by name (design 46 section 17).
  Scene scene;
  Item& placeholder = scene.add(41, "SourceNode", "Area Light");
  placeholder.channel("sourceType").type = Channel::kString;
  placeholder.channel("sourceType").s = "areaLight";
  placeholder.channel("sourceOrdinal").type = Channel::kInt;
  placeholder.channel("sourceOrdinal").i = 43;
  Item& native = scene.add(42, "Material", "Base Metal");
  (void)native;
  const NodeGraphLayout layout = layout_graph(scene);
  const GraphNode* joined = nullptr;
  const GraphNode* not_source = nullptr;
  for (const GraphNode& node : layout.nodes) {
    if (node.id == 41) joined = &node;
    if (node.id == 42) not_source = &node;
  }
  ok(joined != nullptr, "placeholder has a graph node");
  ok(joined->source_ordinal == 43, "graph node carries the importer ordinal");
  ok(joined->type == "areaLight", "placeholder keeps the source type label");
  ok(not_source != nullptr && not_source->source_ordinal == -1,
     "native nodes do not claim a source ordinal");
  const ShaderSourceNode* const area_light = report.find_node("n43");
  ok(area_light != nullptr && area_light->ordinal == joined->source_ordinal,
     "report ordinal joins the graph placeholder");

  std::printf("shader_report_smoke: %d checks\n", checks);
  return 0;
}
