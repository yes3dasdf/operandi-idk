// tetopath — imported material library reader and instancer.
// Contract: docs/design/26-material-library.md
#include "tetopath/library.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>

#include "tetopath/json.h"

namespace tetopath {

namespace {

using json::Value;
using json::ValuePtr;

ValuePtr make_object() {
  auto v = std::make_shared<Value>();
  v->kind = Value::kObject;
  return v;
}

ValuePtr make_array() {
  auto v = std::make_shared<Value>();
  v->kind = Value::kArray;
  return v;
}

ValuePtr make_string(const std::string& text) {
  auto v = std::make_shared<Value>();
  v->kind = Value::kString;
  v->str = text;
  return v;
}

ValuePtr make_number(double number) {
  auto v = std::make_shared<Value>();
  v->kind = Value::kNumber;
  v->num = number;
  return v;
}

ValuePtr make_bool(bool value) {
  auto v = std::make_shared<Value>();
  v->kind = Value::kBool;
  v->b = value;
  return v;
}

bool fail(std::string* err, const std::string& message) {
  if (err) *err = message;
  return false;
}

bool read_id(const Value& value, uint64_t* out) {
  if (value.kind != Value::kNumber) return false;
  if (!(value.num >= 1.0)) return false;
  if (value.num != std::floor(value.num)) return false;
  if (value.num > 1.0e18) return false;
  *out = static_cast<uint64_t>(value.num);
  return true;
}

std::string value_text(const ValuePtr& value) {
  if (!value) return "";
  if (value->kind == Value::kString) return value->str;
  if (value->kind == Value::kNumber) {
    std::string out;
    json::write_number(value->num, &out);
    return out;
  }
  return "";
}

bool parse_channel(const Value& value, Channel* out, std::string* err,
                   const std::string& where) {
  if (value.kind != Value::kObject)
    return fail(err, where + ": channel is not an object");
  const ValuePtr& type = value.at("type");
  const ValuePtr& v = value.at("v");
  if (!type || type->kind != Value::kString)
    return fail(err, where + ": channel has no string 'type'");
  if (!v) return fail(err, where + ": channel has no 'v'");
  const std::string& kind = type->str;
  if (kind == "bool") {
    if (v->kind != Value::kBool)
      return fail(err, where + ": bool channel needs a boolean 'v'");
    out->type = Channel::kBool;
    out->b = v->b;
  } else if (kind == "int") {
    if (v->kind != Value::kNumber || v->num != std::floor(v->num) ||
        std::fabs(v->num) > 1.0e15)
      return fail(err, where + ": int channel needs an integer 'v'");
    out->type = Channel::kInt;
    out->i = static_cast<long long>(v->num);
  } else if (kind == "float" || kind == "percent") {
    if (v->kind != Value::kNumber)
      return fail(err, where + ": numeric channel needs a number 'v'");
    out->type = kind == "float" ? Channel::kFloat : Channel::kPercent;
    out->f = v->num;
  } else if (kind == "string") {
    if (v->kind != Value::kString)
      return fail(err, where + ": string channel needs a string 'v'");
    out->type = Channel::kString;
    out->s = v->str;
  } else if (kind == "color" || kind == "vec3") {
    if (v->kind != Value::kArray || v->arr.size() != 3)
      return fail(err, where + ": " + kind + " channel needs three numbers");
    for (const ValuePtr& component : v->arr)
      if (!component || component->kind != Value::kNumber)
        return fail(err, where + ": " + kind + " channel needs three numbers");
    out->type = kind == "color" ? Channel::kColor : Channel::kVec3;
    out->v = {v->arr[0]->num, v->arr[1]->num, v->arr[2]->num};
  } else {
    return fail(err, where + ": unknown channel type '" + kind + "'");
  }
  return true;
}

bool parse_note(const Value& value, LibraryNote* out) {
  if (value.kind != Value::kObject) return false;
  out->name = value.s("name");
  out->feature = value.s("feature");
  out->reason = value.s("reason");
  return true;
}

bool parse_notes(const ValuePtr& array, std::vector<LibraryNote>* out) {
  if (!array) return true;
  if (array->kind != Value::kArray) return false;
  for (const ValuePtr& row : array->arr) {
    LibraryNote note;
    if (parse_note(*row, &note)) out->push_back(std::move(note));
  }
  return true;
}

bool parse_source(const Value& value, LibrarySource* out) {
  if (value.kind != Value::kObject) return false;
  out->file = value.s("file");
  out->importer = value.s("importer");
  out->asset_mode = value.s("assetMode");
  return true;
}

bool parse_item(const Value& value, Item* out, std::string* err,
                const std::string& where) {
  if (value.kind != Value::kObject)
    return fail(err, where + ": item is not an object");
  if (!value.at("id") || !read_id(*value.at("id"), &out->id))
    return fail(err, where + ": item 'id' must be a positive integer");
  out->type = value.s("type");
  if (out->type.empty())
    return fail(err, where + ": item has no 'type'");
  out->name = value.s("name");
  if (out->name.empty()) out->name = out->type;
  const ValuePtr& channels = value.at("channels");
  if (!channels) return true;
  if (channels->kind != Value::kObject)
    return fail(err, where + ": 'channels' is not an object");
  for (const auto& [name, record] : channels->obj) {
    Channel channel;
    const std::string at = where + "." + name;
    if (!parse_channel(*record, &channel, err, at)) return false;
    out->channels.emplace_back(name, channel);
  }
  return true;
}

bool parse_entry(const Value& value, LibraryEntry* out, std::string* err,
                 size_t index) {
  const std::string where = "entry " + std::to_string(index);
  if (value.kind != Value::kObject)
    return fail(err, where + ": not an object");
  out->id = value.s("id");
  out->name = value.s("name");
  if (out->id.empty()) return fail(err, where + ": missing 'id'");
  if (out->name.empty()) return fail(err, where + ": missing 'name'");
  if (!value.at("root") || !read_id(*value.at("root"), &out->root))
    return fail(err, out->id + ": 'root' must be a positive item id");

  out->icon = value.s("icon");

  const ValuePtr& source = value.at("source");
  if (source && source->kind == Value::kObject) {
    out->source_file = source->s("file");
    out->source_graph = value_text(source->at("graph"));
    out->source_graph_name = source->s("graphName");
    out->source_root_type = source->s("rootType");
  }

  const ValuePtr& items = value.at("items");
  if (!items || items->kind != Value::kArray || items->arr.empty())
    return fail(err, out->id + ": 'items' must be a non-empty array");
  std::set<uint64_t> local_ids;
  for (const ValuePtr& record : items->arr) {
    Item item;
    if (!parse_item(*record, &item, err, out->id + " item"))
      return false;
    if (!local_ids.insert(item.id).second)
      return fail(err, out->id + ": duplicate item id " +
                           std::to_string(item.id));
    out->items.push_back(std::move(item));
  }

  const Item* root_item = nullptr;
  for (const Item& item : out->items)
    if (item.id == out->root) root_item = &item;
  if (!root_item)
    return fail(err, out->id + ": root item " + std::to_string(out->root) +
                         " does not exist");
  if (root_item->type != "Material")
    return fail(err, out->id + ": root item '" + root_item->name +
                         "' is " + root_item->type + ", not Material");

  if (const ValuePtr& links = value.at("links")) {
    if (links->kind != Value::kArray)
      return fail(err, out->id + ": 'links' is not an array");
    for (const ValuePtr& record : links->arr) {
      if (!record || record->kind != Value::kObject)
        return fail(err, out->id + ": link is not an object");
      const ValuePtr& from = record->at("from");
      const ValuePtr& to = record->at("to");
      if (!from || !to)
        return fail(err, out->id + ": link needs 'from' and 'to'");
      Link link;
      const ValuePtr& from_id = from->at("node");
      const ValuePtr& to_id = to->at("item");
      if (!from_id || !read_id(*from_id, &link.from.id) ||
          link.from.id == 0)
        return fail(err, out->id + ": link source node id is invalid");
      link.from.ch = from->s("channel");
      if (!to_id || !read_id(*to_id, &link.to.id) || link.to.id == 0)
        return fail(err, out->id + ": link target item id is invalid");
      link.to.ch = to->s("channel");
      if (link.from.ch.empty() || link.to.ch.empty())
        return fail(err, out->id + ": link channel is empty");
      if (!local_ids.count(link.from.id))
        return fail(err, out->id + ": link source " +
                             std::to_string(link.from.id) + " does not exist");
      if (!local_ids.count(link.to.id))
        return fail(err, out->id + ": link target " +
                             std::to_string(link.to.id) + " does not exist");
      out->links.push_back(link);
    }
  }

  if (const ValuePtr& report = value.at("report");
      report && report->kind == Value::kObject) {
    if (!parse_notes(report->at("approximations"), &out->approximations))
      return fail(err, out->id + ": 'approximations' is not an array");
    if (!parse_notes(report->at("unsupported"), &out->unsupported))
      return fail(err, out->id + ": 'unsupported' is not an array");
    if (const ValuePtr& assets = report->at("unresolvedAssets")) {
      if (assets->kind != Value::kArray)
        return fail(err, out->id + ": 'unresolvedAssets' is not an array");
      for (const ValuePtr& row : assets->arr) {
        LibraryNote note;
        note.name = row->s("name");
        note.feature = "asset";
        note.reason = row->s("path");
        out->unresolved_assets.push_back(std::move(note));
      }
    }
  }
  return true;
}

std::string unique_material_name(const Scene& scene, const std::string& base) {
  auto taken = [&scene](const std::string& name) {
    for (const Item& item : scene.items)
      if (item.type == "Material" && item.name == name) return true;
    return false;
  };
  if (!taken(base)) return base;
  for (int suffix = 2;; ++suffix) {
    const std::string candidate = base + " " + std::to_string(suffix);
    if (!taken(candidate)) return candidate;
  }
}

void write_channel(const Channel& channel, Value* out) {
  auto record = make_object();
  auto type = [&channel]() {
    switch (channel.type) {
      case Channel::kBool: return "bool";
      case Channel::kInt: return "int";
      case Channel::kFloat: return "float";
      case Channel::kPercent: return "percent";
      case Channel::kString: return "string";
      case Channel::kColor: return "color";
      case Channel::kVec3: return "vec3";
      case Channel::kNull: return "null";
    }
    return "null";
  }();
  record->obj.emplace_back("type", make_string(type));
  if (channel.type == Channel::kBool) {
    record->obj.emplace_back("v", make_bool(channel.b));
  } else if (channel.type == Channel::kString) {
    record->obj.emplace_back("v", make_string(channel.s));
  } else if (channel.type == Channel::kColor || channel.type == Channel::kVec3) {
    auto values = make_array();
    values->arr = {make_number(channel.v.x), make_number(channel.v.y),
                   make_number(channel.v.z)};
    record->obj.emplace_back("v", values);
  } else if (channel.type != Channel::kNull) {
    record->obj.emplace_back(
        "v", make_number(channel.type == Channel::kInt ? double(channel.i)
                                                        : channel.f));
  }
  *out = std::move(*record);
}

}  // namespace

const Item* LibraryEntry::root_item() const {
  for (const Item& item : items)
    if (item.id == root) return &item;
  return nullptr;
}

bool MaterialLibrary::parse_from_text(const std::string& text,
                                      std::string* err) {
  sources.clear();
  entries.clear();
  auto root = json::parse(text, err);
  if (!root || root->kind != Value::kObject) {
    if (err && err->empty()) *err = "not a JSON object";
    return false;
  }
  if (root->s("format") != kLibraryFormat)
    return fail(err, "wrong format tag (expected '" +
                         std::string(kLibraryFormat) + "')");
  if (root->d("version") != double(kLibraryVersion))
    return fail(err, "unsupported library version " +
                         std::to_string(int(root->d("version"))) + " (expected " +
                         std::to_string(kLibraryVersion) + ")");

  if (const ValuePtr& single = root->at("source")) {
    LibrarySource source;
    if (!parse_source(*single, &source))
      return fail(err, "'source' is not an object");
    sources.push_back(std::move(source));
  }
  if (const ValuePtr& list = root->at("sources")) {
    if (list->kind != Value::kArray)
      return fail(err, "'sources' is not an array");
    for (const ValuePtr& record : list->arr) {
      LibrarySource source;
      if (!parse_source(*record, &source))
        return fail(err, "'sources' contains a non-object");
      sources.push_back(std::move(source));
    }
  }
  std::set<std::pair<std::string, std::string>> seen_sources;
  std::vector<LibrarySource> unique_sources;
  for (const LibrarySource& source : sources)
    if (seen_sources.insert({source.file, source.asset_mode}).second)
      unique_sources.push_back(source);
  sources = std::move(unique_sources);

  const ValuePtr& list = root->at("entries");
  if (!list || list->kind != Value::kArray)
    return fail(err, "'entries' must be an array");
  std::set<std::string> ids;
  for (size_t i = 0; i < list->arr.size(); ++i) {
    LibraryEntry entry;
    if (!parse_entry(*list->arr[i], &entry, err, i)) return false;
    if (!ids.insert(entry.id).second)
      return fail(err, "duplicate entry id '" + entry.id + "'");
    entries.push_back(std::move(entry));
  }
  return true;
}

std::string MaterialLibrary::dump_to_text() const {
  Value root;
  root.kind = Value::kObject;
  root.obj.emplace_back("format", make_string(kLibraryFormat));
  root.obj.emplace_back("version", make_number(double(kLibraryVersion)));

  auto write_source = [](const LibrarySource& source) {
    auto object = make_object();
    object->obj.emplace_back("file", make_string(source.file));
    object->obj.emplace_back("importer", make_string(source.importer));
    object->obj.emplace_back("assetMode", make_string(source.asset_mode));
    return object;
  };
  auto source_list = make_array();
  for (const LibrarySource& source : sources)
    source_list->arr.push_back(write_source(source));
  if (!sources.empty()) {
    if (sources.size() == 1) root.obj.emplace_back("source", write_source(sources[0]));
    root.obj.emplace_back("sources", source_list);
  }

  auto entries_list = make_array();
  for (const LibraryEntry& entry : entries) {
    auto object = make_object();
    object->obj.emplace_back("id", make_string(entry.id));
    object->obj.emplace_back("name", make_string(entry.name));
    object->obj.emplace_back("root", make_number(double(entry.root)));
    if (!entry.icon.empty())
      object->obj.emplace_back("icon", make_string(entry.icon));
    auto source = make_object();
    source->obj.emplace_back("file", make_string(entry.source_file));
    source->obj.emplace_back("graph", make_string(entry.source_graph));
    source->obj.emplace_back("graphName", make_string(entry.source_graph_name));
    source->obj.emplace_back("rootType", make_string(entry.source_root_type));
    object->obj.emplace_back("source", source);

    auto items = make_array();
    for (const Item& item : entry.items) {
      auto record = make_object();
      record->obj.emplace_back("id", make_number(double(item.id)));
      record->obj.emplace_back("name", make_string(item.name));
      record->obj.emplace_back("type", make_string(item.type));
      auto channels = make_object();
      for (const auto& [name, channel] : item.channels) {
        Value value;
        write_channel(channel, &value);
        channels->obj.emplace_back(name,
                                   std::make_shared<Value>(std::move(value)));
      }
      record->obj.emplace_back("channels", channels);
      items->arr.push_back(record);
    }
    object->obj.emplace_back("items", items);

    auto links = make_array();
    for (const Link& link : entry.links) {
      auto record = make_object();
      auto from = make_object();
      from->obj.emplace_back("node", make_number(double(link.from.id)));
      from->obj.emplace_back("channel", make_string(link.from.ch));
      auto to = make_object();
      to->obj.emplace_back("item", make_number(double(link.to.id)));
      to->obj.emplace_back("channel", make_string(link.to.ch));
      record->obj.emplace_back("from", from);
      record->obj.emplace_back("to", to);
      links->arr.push_back(record);
    }
    object->obj.emplace_back("links", links);

    auto report = make_object();
    auto write_notes = [](const std::vector<LibraryNote>& notes) {
      auto list = make_array();
      for (const LibraryNote& note : notes) {
        auto record = make_object();
        record->obj.emplace_back("name", make_string(note.name));
        record->obj.emplace_back("feature", make_string(note.feature));
        record->obj.emplace_back("reason", make_string(note.reason));
        list->arr.push_back(record);
      }
      return list;
    };
    report->obj.emplace_back("approximations",
                             write_notes(entry.approximations));
    report->obj.emplace_back("unsupported", write_notes(entry.unsupported));
    auto assets = make_array();
    for (const LibraryNote& note : entry.unresolved_assets) {
      auto record = make_object();
      record->obj.emplace_back("name", make_string(note.name));
      record->obj.emplace_back("path", make_string(note.reason));
      assets->arr.push_back(record);
    }
    report->obj.emplace_back("unresolvedAssets", assets);
    object->obj.emplace_back("report", report);
    entries_list->arr.push_back(object);
  }
  root.obj.emplace_back("entries", entries_list);
  return json::dump(root, 2) + "\n";
}

const LibraryEntry* MaterialLibrary::find(const std::string& id) const {
  for (const LibraryEntry& entry : entries)
    if (entry.id == id) return &entry;
  return nullptr;
}

size_t MaterialLibrary::approximation_count() const {
  size_t count = 0;
  for (const LibraryEntry& entry : entries)
    count += entry.approximations.size();
  return count;
}

size_t MaterialLibrary::unsupported_count() const {
  size_t count = 0;
  for (const LibraryEntry& entry : entries)
    count += entry.unsupported.size();
  return count;
}

size_t MaterialLibrary::unresolved_asset_count() const {
  size_t count = 0;
  for (const LibraryEntry& entry : entries)
    count += entry.unresolved_assets.size();
  return count;
}

bool load_library_file(const std::string& path, MaterialLibrary* out,
                       std::string* err) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return fail(err, "cannot open library '" + path + "'");
  std::string text((std::istreambuf_iterator<char>(input)),
                   std::istreambuf_iterator<char>());
  if (!input.good() && !input.eof())
    return fail(err, "cannot read library '" + path + "'");
  return out->parse_from_text(text, err);
}

void merge_library(MaterialLibrary* dst, const MaterialLibrary& incoming) {
  if (!dst) return;
  for (const LibraryEntry& entry : incoming.entries) {
    auto existing = std::find_if(
        dst->entries.begin(), dst->entries.end(),
        [&entry](const LibraryEntry& candidate) { return candidate.id == entry.id; });
    if (existing != dst->entries.end())
      *existing = entry;
    else
      dst->entries.push_back(entry);
  }
  for (const LibrarySource& source : incoming.sources) {
    const bool present = std::any_of(
        dst->sources.begin(), dst->sources.end(),
        [&source](const LibrarySource& candidate) {
          return candidate.file == source.file &&
                 candidate.asset_mode == source.asset_mode;
        });
    if (!present) dst->sources.push_back(source);
  }
}

bool instantiate_library_entry(Scene* scene, const LibraryEntry& entry,
                               LibraryInstance* out, std::string* err) {
  if (!scene) return fail(err, "no scene");
  const Item* root_item = entry.root_item();
  if (!root_item)
    return fail(err, entry.id + ": root item " + std::to_string(entry.root) +
                         " does not exist");
  if (root_item->type != "Material")
    return fail(err, entry.id + ": root item is not a Material");

  std::map<uint64_t, uint64_t> ids;
  std::set<uint64_t> local_ids;
  for (const Item& item : entry.items)
    if (!local_ids.insert(item.id).second)
      return fail(err, entry.id + ": duplicate item id " +
                           std::to_string(item.id));
  for (const Link& link : entry.links) {
    if (!local_ids.count(link.from.id) || !local_ids.count(link.to.id))
      return fail(err, entry.id + ": link references an item outside the entry");
    if (link.from.ch.empty() || link.to.ch.empty())
      return fail(err, entry.id + ": link channel is empty");
  }

  uint64_t next_id = 1;
  for (const Item& item : scene->items)
    next_id = std::max(next_id, item.id + 1);

  // Validate everything before touching the document so a failure leaves the
  // live scene and its fingerprint untouched.
  const std::string material_name = unique_material_name(*scene, entry.name);
  for (const Item& item : entry.items) {
    if (item.type.empty())
      return fail(err, entry.id + ": item " + std::to_string(item.id) +
                           " has no type");
    ids[item.id] = next_id++;
  }

  for (const Item& item : entry.items) {
    Item copy = item;
    copy.id = ids[item.id];
    if (item.id == entry.root) copy.name = material_name;
    copy.channels.erase(
        std::remove_if(copy.channels.begin(), copy.channels.end(),
                       [](const std::pair<std::string, Channel>& channel) {
                         return channel.first == "libraryEntry" ||
                                channel.first == "librarySource";
                       }),
        copy.channels.end());
    if (item.id == entry.root) {
      Channel entry_channel;
      entry_channel.type = Channel::kString;
      entry_channel.s = entry.id;
      copy.channels.emplace_back("libraryEntry", entry_channel);
      Channel source_channel;
      source_channel.type = Channel::kString;
      source_channel.s = entry.source_file;
      copy.channels.emplace_back("librarySource", source_channel);
    }
    scene->items.push_back(std::move(copy));
  }
  for (const Link& link : entry.links) {
    Link copy;
    copy.from.id = ids[link.from.id];
    copy.from.ch = link.from.ch;
    copy.to.id = ids[link.to.id];
    copy.to.ch = link.to.ch;
    scene->links.push_back(copy);
  }
  scene->rebuild_index();

  if (out) {
    out->ids = ids;
    out->root = ids[entry.root];
  }
  return true;
}

bool library_entry_present(const Scene& scene, const std::string& entry_id) {
  for (const Item& item : scene.items) {
    const Channel* channel = item.find("libraryEntry");
    if (channel && channel->type == Channel::kString &&
        channel->s == entry_id)
      return true;
  }
  return false;
}

uint64_t library_root_for_entry(const Scene& scene, const std::string& entry_id) {
  for (const Item& item : scene.items) {
    if (item.type != "Material") continue;
    const Channel* channel = item.find("libraryEntry");
    if (channel && channel->type == Channel::kString &&
        channel->s == entry_id)
      return item.id;
  }
  return 0;
}

namespace {

bool is_shape_type(const std::string& type) {
  return type == "Sphere" || type == "Plane" || type == "MeshRef" ||
         type == "OslSdf";
}

}  // namespace

bool assign_library_entry_to_shape(Scene* scene, const MaterialLibrary& library,
                                   const std::string& entry_id,
                                   uint64_t shape_id, LibraryAssignment* out,
                                   std::string* err) {
  if (!scene) return fail(err, "no scene");
  const LibraryEntry* entry = library.find(entry_id);
  if (!entry) return fail(err, "library has no entry '" + entry_id + "'");

  const Item* shape = scene->get(shape_id);
  if (!shape)
    return fail(err, "shape " + std::to_string(shape_id) + " does not exist");
  if (!is_shape_type(shape->type))
    return fail(err, "drop target '" + shape->name + "' is a " + shape->type +
                         ", not a shape");

  // Validate the click before editing: instantiate_library_entry is atomic, but
  // reuse of an existing root must also be checked here.
  uint64_t root = library_root_for_entry(*scene, entry_id);
  bool instantiated = false;
  if (root == 0) {
    LibraryInstance instance;
    if (!instantiate_library_entry(scene, *entry, &instance, err)) return false;
    root = instance.root;
    instantiated = true;
  }
  const Item* material = scene->get(root);
  if (!material || material->type != "Material")
    return fail(err, "entry '" + entry_id + "' has no live Material root");

  // One material input per shape: the drop replaces the previous assignment
  // instead of stacking links the plan would have to disambiguate.
  bool replaced = false;
  for (auto it = scene->links.begin(); it != scene->links.end();) {
    if (it->to.id == shape_id && it->to.ch == "material") {
      it = scene->links.erase(it);
      replaced = true;
    } else {
      ++it;
    }
  }
  Link link;
  link.from.id = root;
  link.from.ch = "output";
  link.to.id = shape_id;
  link.to.ch = "material";
  scene->links.push_back(link);

  if (out) {
    out->root = root;
    out->shape = shape_id;
    out->instantiated = instantiated;
    out->replaced = replaced;
  }
  return true;
}

namespace {

Channel preview_float(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

Channel preview_color(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}

Channel preview_string(std::string v) {
  Channel c;
  c.type = Channel::kString;
  c.s = std::move(v);
  return c;
}

}  // namespace

bool build_library_preview_scene(const LibraryEntry& entry, Scene* out,
                                 std::string* err) {
  if (!out) return fail(err, "no output scene");

  // The ball is framed by a fixed studio camera; the entry only supplies the
  // shading graph. No floor: the sky gradient reads as the backdrop and the
  // sphere silhouette stays the whole thumbnail.
  Scene s;
  auto& kern = s.add(1, "KernelSettings", "previewKernel");
  kern.channel("mode") = preview_string("PathTracer");
  kern.channel("resolution") = preview_string("128x128");

  auto& cam = s.add(2, "Camera", "previewCamera");
  cam.channel("position") = preview_color({0.0, 0.28, 3.55});
  cam.channel("target") = preview_color({0.0, 0.0, 0.0});
  cam.channel("fov") = preview_float(32.0);
  cam.channel("fStop") = preview_float(0.0);

  auto& sun = s.add(3, "SunLight", "previewKey");
  sun.channel("direction") = preview_color({-0.45, -1.0, -0.55});
  sun.channel("color") = preview_color({1.0, 0.97, 0.92});
  sun.channel("intensity") = preview_float(3.2);

  auto& sky = s.add(4, "SkyLight", "previewSky");
  sky.channel("skyColor") = preview_color({0.16, 0.24, 0.38});
  sky.channel("groundColor") = preview_color({0.03, 0.03, 0.04});
  sky.channel("intensity") = preview_float(0.8);

  auto& ball = s.add(5, "Sphere", "materialBall");
  ball.channel("center") = preview_color({0.0, 0.0, 0.0});
  ball.channel("radius") = preview_float(1.0);

  LibraryInstance instance;
  if (!instantiate_library_entry(&s, entry, &instance, err)) return false;

  Link link;
  link.from = {instance.root, "output"};
  link.to = {5, "material"};
  s.links.push_back(link);
  s.rebuild_index();

  *out = std::move(s);
  return true;
}

}  // namespace tetopath
