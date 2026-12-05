// tetopath — scene document: items, typed channels, and linked-wins evaluation.
// Format spec: docs/design/00-format.md
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "tetopath/json.h"
#include "tetopath/vec.h"

namespace tetopath {

struct Channel {
  enum Type { kNull, kBool, kInt, kFloat, kPercent, kString, kColor, kVec3 } type = kNull;
  bool b = false;
  long long i = 0;
  double f = 0;
  std::string s;
  Vec3 v;
};

struct OutRef {       // address of a channel / output value
  uint64_t id = 0;    // item id (0 = none)
  std::string ch;     // channel name
  bool valid() const { return id != 0; }
};

struct Link {
  OutRef from;  // node + channel
  OutRef to;    // consumer item + channel
};

// Additive v1 output extension (docs/design/00-format.md §3 rule 12). A pass
// entry names one channel in the closed AOV set; `samples` is reserved.
struct OutputPass {
  std::string channel;
  std::string file_path;
  int samples = 0;
};

struct Output {
  std::string name;
  std::string file_path;
  bool has_passes = false;  // distinguishes absent from an empty `passes` list
  std::vector<OutputPass> passes;
};

struct Item {
  uint64_t id = 0;
  std::string name;
  std::string type;  // registry family name, e.g. "KernelSettings", "TexConstant"
  std::vector<std::pair<std::string, Channel>> channels;

  const Channel* find(const std::string& name) const {
    for (auto& e : channels) if (e.first == name) return &e.second;
    return nullptr;
  }
  Channel& channel(const std::string& name) {
    if (const Channel* c = find(name)) return *const_cast<Channel*>(c);
    channels.emplace_back(name, Channel{});
    return channels.back().second;
  }
};

struct Scene {
  // v1 is the historical document; v2 adds native ShaderTree layer items
  // (docs/design/46 §9.4); v3 adds the `Volume` render item (docs/design/69
  // §4.1). A reader rejects anything newer than this constant and rejects a
  // feature item inside a document written before its version, rather than
  // silently ignoring it.
  static constexpr int kFormatVersion = 3;
  static constexpr int kLayerFormatVersion = 2;
  static constexpr int kVolumeFormatVersion = 3;
  int version = 1;
  std::vector<Item> items;
  std::vector<Link> links;
  std::vector<Output> outputs;
  std::unordered_map<uint64_t, Item*> by_id;

  Item& add(uint64_t id, const std::string& type, const std::string& name);
  Item* get(uint64_t id);
  const Item* get(uint64_t id) const;
  Item* find_first(const std::string& type);
  const Item* find_first(const std::string& type) const;
  const Link* link_into(const OutRef& to) const;

  // Rebuild the id → item index after items change. `by_id` holds raw
  // pointers into `items`, so a plain struct copy is not a valid scene; use
  // `clone_scene` when a detached copy is needed.
  void rebuild_index();

  // Linked-wins evaluation: a channel wired to a node channel resolves from
  // that node; otherwise the inline value stands. Loop-guarded depth.
  bool eval_bool(const Item& it, const std::string& ch, bool def = false) const;
  long long eval_int(const Item& it, const std::string& ch, long long def = 0) const;
  double eval_float(const Item& it, const std::string& ch, double def = 0) const;
  std::string eval_string(const Item& it, const std::string& ch, const std::string& def = "") const;
  Vec3 eval_vec3(const Item& it, const std::string& ch, Vec3 def = {}) const;

  bool parse_from_text(const std::string& text, std::string* err);
  std::string dump_to_text() const;
};

// Deep copy with a valid id index. `by_id` in `Scene` points into `items`, so
// this is the only safe way to hand a scene to another thread or keep a
// snapshot. (An implicit copy keeps the source's pointers.)
Scene clone_scene(const Scene& scene);

}  // namespace tetopath
