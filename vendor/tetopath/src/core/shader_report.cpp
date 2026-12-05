#include "tetopath/shader_report.h"

#include "tetopath/json.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace tetopath {

namespace {

bool ends_with(const std::string& text, const std::string& suffix) {
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool read_text_file(const std::filesystem::path& path, std::string* text) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    return false;
  }
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return false;
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  *text = buffer.str();
  return true;
}

int int_value(const json::Value& object, const char* key) {
  const json::ValuePtr value = object.at(key);
  return (value != nullptr && value->kind == json::Value::kNumber)
             ? static_cast<int>(value->num)
             : 0;
}

std::vector<std::string> string_array(const json::ValuePtr& value) {
  std::vector<std::string> strings;
  if (value == nullptr || value->kind != json::Value::kArray) {
    return strings;
  }
  for (const json::ValuePtr& entry : value->arr) {
    if (entry != nullptr && entry->kind == json::Value::kString) {
      strings.push_back(entry->str);
    }
  }
  return strings;
}

void parse_counts(const json::ValuePtr& object, std::map<std::string, int>* counts) {
  if (object == nullptr || object->kind != json::Value::kObject) {
    return;
  }
  for (const auto& entry : object->obj) {
    if (entry.second != nullptr && entry.second->kind == json::Value::kNumber) {
      (*counts)[entry.first] = static_cast<int>(entry.second->num);
    }
  }
}

bool parse_mapping(const json::ValuePtr& value, ShaderMapping* mapping) {
  if (value == nullptr || value->kind != json::Value::kObject) {
    return false;
  }
  mapping->source = value->s("source");
  if (mapping->source.empty()) {
    mapping->source = value->s("sourceType");
  }
  mapping->target = value->s("target");
  if (mapping->target.empty()) {
    mapping->target = value->s("targetType");
  }
  mapping->status = value->s("status");
  mapping->slice = value->s("slice");
  mapping->evidence = string_array(value->at("evidence"));
  mapping->notes = value->s("notes");
  mapping->simplification = value->s("simplification");
  return !mapping->source.empty();
}

void parse_report_root(const json::Value& root, ShaderReport* report) {
  if (const json::ValuePtr summary = root.at("summary");
      summary != nullptr && summary->kind == json::Value::kObject) {
    report->items_total = int_value(*summary, "itemsTotal");
    report->translated_items = int_value(*summary, "translatedItems");
    report->native_items = int_value(*summary, "nativeItems");
    report->placeholder_items = int_value(*summary, "placeholderItems");
    report->native_links = int_value(*summary, "nativeLinks");
    report->simplification_count = int_value(*summary, "simplifications");
  }

  if (const json::ValuePtr source_tree = root.at("sourceTree");
      source_tree != nullptr && source_tree->kind == json::Value::kObject) {
    report->source_file = source_tree->s("file");
    report->source_format = source_tree->s("format");
    parse_counts(source_tree->at("byRole"), &report->by_role);
    parse_counts(source_tree->at("byScope"), &report->by_scope);
    parse_counts(source_tree->at("byStatus"), &report->by_status);
  }

  if (const json::ValuePtr mapping = root.at("mapping");
      mapping != nullptr && mapping->kind == json::Value::kArray) {
    for (const json::ValuePtr& entry : mapping->arr) {
      ShaderMapping parsed;
      if (parse_mapping(entry, &parsed)) {
        report->mapping.push_back(std::move(parsed));
      }
    }
  }

  const std::vector<std::string> report_warnings =
      string_array(root.at("warnings"));
  report->warnings.insert(report->warnings.end(), report_warnings.begin(),
                          report_warnings.end());
}

void parse_tree_root(const json::Value& root, ShaderReport* report) {
  report->tree_format = root.s("format");
  report->tree_version = int_value(root, "version");
  report->roots = string_array(root.at("roots"));
  if (const json::ValuePtr source = root.at("source");
      source != nullptr && source->kind == json::Value::kObject) {
    if (report->source_file.empty()) {
      report->source_file = source->s("file");
    }
    if (report->source_format.empty()) {
      report->source_format = source->s("format");
    }
  }
  const std::vector<std::string> tree_warnings = string_array(root.at("warnings"));
  report->warnings.insert(report->warnings.end(), tree_warnings.begin(),
                          tree_warnings.end());

  const json::ValuePtr nodes = root.at("nodes");
  if (nodes == nullptr || nodes->kind != json::Value::kArray) {
    return;
  }
  for (const json::ValuePtr& value : nodes->arr) {
    if (value == nullptr || value->kind != json::Value::kObject) {
      continue;
    }
    ShaderSourceNode node;
    node.id = value->s("id");
    node.parent = value->s("parent");
    node.name = value->s("name");
    node.type = value->s("type");
    node.role = value->s("role");
    node.scope = value->s("scope");
    node.ordinal = int_value(*value, "ordinal");
    node.order = int_value(*value, "order");
    node.children = string_array(value->at("children"));
    node.links = string_array(value->at("links"));
    if (const json::ValuePtr channels = value->at("channels");
        channels != nullptr && channels->kind == json::Value::kObject) {
      node.channel_count = channels->obj.size();
    }
    if (!node.id.empty()) {
      report->nodes.push_back(std::move(node));
    }
  }
  std::sort(report->nodes.begin(), report->nodes.end(),
            [](const ShaderSourceNode& a, const ShaderSourceNode& b) {
              if (a.ordinal != b.ordinal) return a.ordinal < b.ordinal;
              return a.id < b.id;
            });
}

std::filesystem::path report_sibling(const std::filesystem::path& path,
                                     const char* suffix) {
  std::string name = path.filename().string();
  if (ends_with(name, ".import.json")) {
    name.resize(name.size() - std::string(".import.json").size());
  } else if (ends_with(name, ".tree.json")) {
    name.resize(name.size() - std::string(".tree.json").size());
  } else {
    name = path.stem().string();
  }
  return path.parent_path() / (name + suffix);
}

// Returns false when the file cannot be read, and sets `error`. A parsed file
// is classified into either the report or the tree half so the caller can
// pass whichever artefact the user opened.
bool load_sidecar(const std::filesystem::path& path,
                  bool is_tree,
                  ShaderReport* report,
                  std::string* error) {
  std::string text;
  if (!read_text_file(path, &text)) {
    return false;
  }
  std::string parse_error;
  const json::ValuePtr root = json::parse(text, &parse_error);
  if (root == nullptr || root->kind != json::Value::kObject) {
    if (error != nullptr) {
      *error = "cannot parse '" + path.string() + "': " +
               (parse_error.empty() ? "expected a JSON object" : parse_error);
    }
    return false;
  }
  if (is_tree) {
    parse_tree_root(*root, report);
  } else {
    parse_report_root(*root, report);
  }
  return true;
}

}  // namespace

auto ShaderCatalog::find(const std::string& source_type) const
    -> const ShaderMapping* {
  for (const ShaderMapping& entry : entries) {
    if (entry.source == source_type) {
      return &entry;
    }
  }
  return nullptr;
}

auto ShaderReport::find_node(const std::string& id) const
    -> const ShaderSourceNode* {
  for (const ShaderSourceNode& node : nodes) {
    if (node.id == id) {
      return &node;
    }
  }
  return nullptr;
}

auto ShaderReport::find_mapping(const std::string& source_type) const
    -> const ShaderMapping* {
  for (const ShaderMapping& entry : mapping) {
    if (entry.source == source_type) {
      return &entry;
    }
  }
  return nullptr;
}

auto ShaderReport::nodes_for_mapping(const ShaderMapping& mapping) const
    -> std::vector<const ShaderSourceNode*> {
  std::vector<const ShaderSourceNode*> matches;
  for (const ShaderSourceNode& node : nodes) {
    if (node.type == mapping.source) {
      matches.push_back(&node);
    }
  }
  return matches;
}

bool load_shader_catalog(const std::string& path,
                         ShaderCatalog* catalog,
                         std::string* error) {
  if (catalog == nullptr) {
    return false;
  }
  *catalog = ShaderCatalog{};
  catalog->path = path;

  std::string text;
  if (!read_text_file(path, &text)) {
    catalog->error = "cannot read shader-tree catalog '" + path + "'";
    if (error != nullptr) *error = catalog->error;
    return false;
  }
  std::string parse_error;
  const json::ValuePtr root = json::parse(text, &parse_error);
  if (root == nullptr || root->kind != json::Value::kObject) {
    catalog->error = "cannot parse shader-tree catalog '" + path + "': " +
                     (parse_error.empty() ? "expected a JSON object" : parse_error);
    if (error != nullptr) *error = catalog->error;
    return false;
  }
  catalog->format = root->s("format");
  catalog->version = int_value(*root, "version");
  catalog->description = root->s("description");
  if (catalog->format != "tetopath-host-shader-map") {
    catalog->error = "unexpected catalog format '" + catalog->format +
                     "' (expected tetopath-host-shader-map)";
    if (error != nullptr) *error = catalog->error;
    return false;
  }
  if (catalog->version != 1) {
    catalog->error = "unsupported catalog version " +
                     std::to_string(catalog->version) + " (expected 1)";
    if (error != nullptr) *error = catalog->error;
    return false;
  }
  const json::ValuePtr entries = root->at("entries");
  if (entries == nullptr || entries->kind != json::Value::kArray) {
    catalog->error = "shader-tree catalog has no 'entries' array";
    if (error != nullptr) *error = catalog->error;
    return false;
  }
  for (const json::ValuePtr& value : entries->arr) {
    ShaderMapping entry;
    if (!parse_mapping(value, &entry)) {
      continue;
    }
    if (entry.status.empty()) {
      entry.status = "unverified";
    }
    catalog->entries.push_back(std::move(entry));
  }
  catalog->loaded = true;
  return true;
}

bool load_shader_report(const std::string& path,
                        ShaderReport* report,
                        std::string* error) {
  if (report == nullptr) {
    return false;
  }
  *report = ShaderReport{};
  report->path = path;
  if (path.empty()) {
    report->error = "no report path";
    if (error != nullptr) *error = report->error;
    return false;
  }

  const std::filesystem::path given{path};
  std::string given_text;
  if (!read_text_file(given, &given_text)) {
    report->error = "cannot read report '" + path + "'";
    if (error != nullptr) *error = report->error;
    return false;
  }
  std::string parse_error;
  const json::ValuePtr given_root = json::parse(given_text, &parse_error);
  if (given_root == nullptr || given_root->kind != json::Value::kObject) {
    report->error = "cannot parse report '" + path + "': " +
                    (parse_error.empty() ? "expected a JSON object"
                                         : parse_error);
    if (error != nullptr) *error = report->error;
    return false;
  }

  const bool given_is_tree = given_root->has("nodes") &&
                             !given_root->has("summary") &&
                             !given_root->has("mapping");
  if (given_is_tree) {
    parse_tree_root(*given_root, report);
    report->tree_path = path;
  } else {
    parse_report_root(*given_root, report);
    report->report_path = path;
  }

  const std::filesystem::path report_path =
      given_is_tree ? report_sibling(given, ".import.json") : given;
  const std::filesystem::path tree_path =
      given_is_tree ? given : report_sibling(given, ".tree.json");

  if (!given_is_tree) {
    std::string sidecar_error;
    if (load_sidecar(tree_path, true, report, &sidecar_error)) {
      report->tree_path = tree_path.string();
    } else {
      report->warnings.push_back(
          "no source tree beside the report ('" + tree_path.string() + "')");
    }
  } else {
    std::string sidecar_error;
    if (load_sidecar(report_path, false, report, &sidecar_error)) {
      report->report_path = report_path.string();
    } else {
      report->warnings.push_back(
          "no import report beside the source tree ('" + report_path.string() +
          "')");
    }
  }

  if (report->report_path.empty() && report->tree_path.empty()) {
    report->error = "no import report or source tree found for '" + path + "'";
    if (error != nullptr) *error = report->error;
    return false;
  }
  if (!report->report_path.empty()) {
    report->path = report->report_path;
  } else {
    report->path = report->tree_path;
  }
  report->loaded = true;
  return true;
}

}  // namespace tetopath
