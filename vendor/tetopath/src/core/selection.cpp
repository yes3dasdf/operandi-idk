// tetopath — selection algebra over baked mesh components (docs/design/48).
#include "tetopath/selection.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <utility>

#include "tetopath/json.h"

namespace tetopath {
namespace {

int mode_count(const MeshComponents& mesh, SelectionMode mode) {
  switch (mode) {
    case SelectionMode::kVertex: return int(mesh.vertices.size());
    case SelectionMode::kEdge: return int(mesh.edges.size());
    case SelectionMode::kFace: return int(mesh.faces.size());
    case SelectionMode::kObject: return mesh.item_id != 0 ? 1 : 0;
  }
  return 0;
}

void add_unique(std::vector<int>* list, int value) {
  if (std::find(list->begin(), list->end(), value) == list->end())
    list->push_back(value);
}

struct Topology {
  std::vector<std::vector<int>> vertex_adj;
  std::vector<std::vector<int>> edge_adj;
  std::vector<std::vector<int>> face_adj;
  std::vector<std::vector<int>> face_edges;
  std::vector<std::vector<int>> edge_faces;
  std::vector<std::vector<int>> vertex_edges;
  std::vector<std::vector<int>> vertex_faces;
};

Topology build_topology(const MeshComponents& mesh) {
  Topology t;
  t.vertex_adj.resize(mesh.vertices.size());
  t.edge_adj.resize(mesh.edges.size());
  t.vertex_edges.resize(mesh.vertices.size());
  t.face_adj.resize(mesh.faces.size());
  t.face_edges.resize(mesh.faces.size());
  t.edge_faces.resize(mesh.edges.size());
  t.vertex_faces.resize(mesh.vertices.size());

  for (size_t e = 0; e < mesh.edges.size(); ++e) {
    const int a = mesh.edges[e].a;
    const int b = mesh.edges[e].b;
    if (a < 0 || b < 0 || size_t(a) >= mesh.vertices.size() ||
        size_t(b) >= mesh.vertices.size())
      continue;
    add_unique(&t.vertex_adj[size_t(a)], b);
    add_unique(&t.vertex_adj[size_t(b)], a);
    add_unique(&t.vertex_edges[size_t(a)], int(e));
    add_unique(&t.vertex_edges[size_t(b)], int(e));
  }
  // Edge adjacency through shared vertices.
  for (size_t v = 0; v < t.vertex_edges.size(); ++v) {
    const auto& incident = t.vertex_edges[v];
    for (size_t i = 0; i < incident.size(); ++i)
      for (size_t j = i + 1; j < incident.size(); ++j) {
        add_unique(&t.edge_adj[size_t(incident[i])], incident[j]);
        add_unique(&t.edge_adj[size_t(incident[j])], incident[i]);
      }
  }

  for (size_t f = 0; f < mesh.faces.size(); ++f) {
    const MeshComponentFace& face = mesh.faces[f];
    const int verts[3] = {face.a, face.b, face.c};
    for (int v : verts)
      if (v >= 0 && size_t(v) < t.vertex_faces.size())
        add_unique(&t.vertex_faces[size_t(v)], int(f));
    if (f * 3 + 2 >= mesh.tri_edges.size()) continue;
    for (int c = 0; c < 3; ++c) {
      const int e = mesh.tri_edges[f * 3 + size_t(c)];
      if (e < 0 || size_t(e) >= mesh.edges.size()) continue;
      add_unique(&t.face_edges[f], e);
      add_unique(&t.edge_faces[size_t(e)], int(f));
    }
  }
  for (size_t e = 0; e < t.edge_faces.size(); ++e) {
    const auto& faces = t.edge_faces[e];
    for (size_t i = 0; i < faces.size(); ++i)
      for (size_t j = i + 1; j < faces.size(); ++j) {
        add_unique(&t.face_adj[size_t(faces[i])], faces[j]);
        add_unique(&t.face_adj[size_t(faces[j])], faces[i]);
      }
  }
  return t;
}

const std::vector<std::vector<int>>& adjacency(const Topology& t,
                                               SelectionMode mode) {
  switch (mode) {
    case SelectionMode::kVertex: return t.vertex_adj;
    case SelectionMode::kEdge: return t.edge_adj;
    case SelectionMode::kFace: return t.face_adj;
    case SelectionMode::kObject: break;
  }
  static const std::vector<std::vector<int>> empty;
  return empty;
}

Vec3 face_normal(const MeshComponents& mesh, int face_index) {
  if (face_index < 0 || size_t(face_index) >= mesh.faces.size()) return Vec3{};
  const MeshComponentFace& face = mesh.faces[size_t(face_index)];
  if (face.a < 0 || face.b < 0 || face.c < 0 ||
      size_t(face.a) >= mesh.vertices.size() ||
      size_t(face.b) >= mesh.vertices.size() ||
      size_t(face.c) >= mesh.vertices.size())
    return Vec3{};
  const Vec3 a = mesh.vertices[size_t(face.a)];
  const Vec3 b = mesh.vertices[size_t(face.b)];
  const Vec3 c = mesh.vertices[size_t(face.c)];
  return cross(b - a, c - a).normalize();
}

Vec3 component_centroid(const MeshComponents& mesh, SelectionMode mode,
                        int index) {
  if (mode == SelectionMode::kVertex) {
    if (index < 0 || size_t(index) >= mesh.vertices.size()) return Vec3{};
    return mesh.vertices[size_t(index)];
  }
  if (mode == SelectionMode::kEdge) {
    if (index < 0 || size_t(index) >= mesh.edges.size()) return Vec3{};
    const MeshComponentEdge& edge = mesh.edges[size_t(index)];
    if (edge.a < 0 || edge.b < 0 ||
        size_t(edge.a) >= mesh.vertices.size() ||
        size_t(edge.b) >= mesh.vertices.size())
      return Vec3{};
    return (mesh.vertices[size_t(edge.a)] + mesh.vertices[size_t(edge.b)]) * 0.5;
  }
  if (mode == SelectionMode::kFace) {
    if (index < 0 || size_t(index) >= mesh.faces.size()) return Vec3{};
    const MeshComponentFace& face = mesh.faces[size_t(index)];
    if (face.a < 0 || face.b < 0 || face.c < 0 ||
        size_t(face.a) >= mesh.vertices.size() ||
        size_t(face.b) >= mesh.vertices.size() ||
        size_t(face.c) >= mesh.vertices.size())
      return Vec3{};
    return (mesh.vertices[size_t(face.a)] + mesh.vertices[size_t(face.b)] +
            mesh.vertices[size_t(face.c)]) * (1.0 / 3.0);
  }
  return Vec3{};
}

json::ValuePtr jstr(const std::string& value) {
  auto out = std::make_shared<json::Value>();
  out->kind = json::Value::kString;
  out->str = value;
  return out;
}

json::ValuePtr jnum(double value) {
  auto out = std::make_shared<json::Value>();
  out->kind = json::Value::kNumber;
  out->num = value;
  return out;
}

json::ValuePtr jobj() {
  auto out = std::make_shared<json::Value>();
  out->kind = json::Value::kObject;
  return out;
}

json::ValuePtr jarr() {
  auto out = std::make_shared<json::Value>();
  out->kind = json::Value::kArray;
  return out;
}

void put(json::Value* object, const std::string& key, json::ValuePtr value) {
  object->obj.emplace_back(key, std::move(value));
}

}  // namespace

const char* select_mode_id(SelectMode mode) {
  switch (mode) {
    case SelectMode::kReplace: return "replace";
    case SelectMode::kAdd: return "add";
    case SelectMode::kSubtract: return "subtract";
    case SelectMode::kToggle: return "toggle";
  }
  return "replace";
}

SelectMode select_mode_from_id(const std::string& id) {
  if (id == "add") return SelectMode::kAdd;
  if (id == "subtract") return SelectMode::kSubtract;
  if (id == "toggle") return SelectMode::kToggle;
  return SelectMode::kReplace;
}

const char* select_op_id(SelectOp op) {
  switch (op) {
    case SelectOp::kNone: return "none";
    case SelectOp::kInvert: return "invert";
    case SelectOp::kExpand: return "expand";
    case SelectOp::kContract: return "contract";
    case SelectOp::kBand: return "band";
    case SelectOp::kCoplanar: return "coplanar";
    case SelectOp::kByNormal: return "normal";
    case SelectOp::kBetween: return "between";
    case SelectOp::kByTag: return "byTag";
    case SelectOp::kConnect: return "connect";
    case SelectOp::kDeconnect: return "deconnect";
    case SelectOp::kShortestPath: return "shortestPath";
    case SelectOp::kBorder: return "border";
    case SelectOp::kGrow: return "grow";
    case SelectOp::kShrink: return "shrink";
  }
  return "none";
}

SelectOp select_op_from_id(const std::string& id) {
  if (id == "invert") return SelectOp::kInvert;
  if (id == "expand" || id == "grow") return SelectOp::kExpand;
  if (id == "contract" || id == "shrink") return SelectOp::kContract;
  if (id == "band") return SelectOp::kBand;
  if (id == "coplanar") return SelectOp::kCoplanar;
  if (id == "normal") return SelectOp::kByNormal;
  if (id == "between") return SelectOp::kBetween;
  if (id == "byTag") return SelectOp::kByTag;
  if (id == "connect") return SelectOp::kConnect;
  if (id == "deconnect") return SelectOp::kDeconnect;
  if (id == "shortestPath") return SelectOp::kShortestPath;
  if (id == "border") return SelectOp::kBorder;
  if (id == "growshrink") return SelectOp::kGrow;
  return SelectOp::kNone;
}

bool SelectionMask::test(int index) const {
  if (index < 0 || size_t(index) >= bits.size()) return false;
  return bits[size_t(index)] != 0;
}

void SelectionMask::set(int index, bool selected) {
  if (index < 0 || size_t(index) >= bits.size()) return;
  bits[size_t(index)] = selected ? 1 : 0;
}

size_t SelectionMask::count() const {
  size_t out = 0;
  for (uint8_t bit : bits)
    if (bit) ++out;
  return out;
}

std::vector<int> SelectionMask::indices() const {
  std::vector<int> out;
  for (size_t i = 0; i < bits.size(); ++i)
    if (bits[i]) out.push_back(int(i));
  return out;
}

size_t component_count(const MeshComponents& mesh, SelectionMode mode) {
  return size_t(mode_count(mesh, mode));
}

SelectionMask empty_selection(const MeshComponents& mesh, SelectionMode mode) {
  SelectionMask mask;
  mask.item_id = mesh.item_id;
  mask.mode = mode;
  mask.bits.assign(component_count(mesh, mode), 0);
  return mask;
}

SelectionMask all_selection(const MeshComponents& mesh, SelectionMode mode) {
  SelectionMask mask = empty_selection(mesh, mode);
  std::fill(mask.bits.begin(), mask.bits.end(), 1);
  return mask;
}

void selection_apply(SelectionMask* mask, int index, SelectMode mode) {
  if (!mask || index < 0 || size_t(index) >= mask->bits.size()) return;
  switch (mode) {
    case SelectMode::kReplace:
      std::fill(mask->bits.begin(), mask->bits.end(), 0);
      mask->bits[size_t(index)] = 1;
      break;
    case SelectMode::kAdd: mask->bits[size_t(index)] = 1; break;
    case SelectMode::kSubtract: mask->bits[size_t(index)] = 0; break;
    case SelectMode::kToggle:
      mask->bits[size_t(index)] = mask->bits[size_t(index)] ? 0 : 1;
      break;
  }
}

void selection_merge(SelectionMask* target, const SelectionMask& source,
                     SelectMode mode) {
  if (!target) return;
  if (target->bits.size() != source.bits.size()) return;
  if (mode == SelectMode::kReplace) {
    target->bits = source.bits;
    return;
  }
  for (size_t i = 0; i < target->bits.size(); ++i) {
    switch (mode) {
      case SelectMode::kAdd:
        if (source.bits[i]) target->bits[i] = 1;
        break;
      case SelectMode::kSubtract:
        if (source.bits[i]) target->bits[i] = 0;
        break;
      case SelectMode::kToggle:
        if (source.bits[i]) target->bits[i] = target->bits[i] ? 0 : 1;
        break;
      case SelectMode::kReplace: break;
    }
  }
}

SelectionMask selection_expand(const MeshComponents& mesh,
                               const SelectionMask& input, int rings) {
  SelectionMask out = input;
  if (out.bits.size() != component_count(mesh, input.mode)) return out;
  const Topology topology = build_topology(mesh);
  const auto& adj = adjacency(topology, input.mode);
  if (adj.empty()) return out;
  for (int ring = 0; ring < std::max(1, rings); ++ring) {
    SelectionMask next = out;
    for (size_t i = 0; i < out.bits.size(); ++i) {
      if (!out.bits[i]) continue;
      if (i >= adj.size()) continue;
      for (int neighbor : adj[i]) next.set(neighbor, true);
    }
    out = std::move(next);
  }
  return out;
}

SelectionMask selection_contract(const MeshComponents& mesh,
                                 const SelectionMask& input, int rings) {
  SelectionMask out = input;
  if (out.bits.size() != component_count(mesh, input.mode)) return out;
  const Topology topology = build_topology(mesh);
  const auto& adj = adjacency(topology, input.mode);
  for (int ring = 0; ring < std::max(1, rings); ++ring) {
    SelectionMask next = out;
    for (size_t i = 0; i < out.bits.size(); ++i) {
      if (!out.bits[i]) continue;
      if (i >= adj.size()) continue;
      for (int neighbor : adj[i]) {
        if (size_t(neighbor) >= out.bits.size() || !out.bits[size_t(neighbor)]) {
          next.bits[i] = 0;
          break;
        }
      }
    }
    if (next.bits == out.bits) break;
    out = std::move(next);
  }
  return out;
}

SelectionMask selection_invert(const SelectionMask& input) {
  SelectionMask out = input;
  for (uint8_t& bit : out.bits) bit = bit ? 0 : 1;
  return out;
}

SelectionMask selection_connected(const MeshComponents& mesh,
                                  const SelectionMask& input,
                                  int max_steps) {
  SelectionMask out = empty_selection(mesh, input.mode);
  if (out.bits.size() != input.bits.size()) return out;
  const Topology topology = build_topology(mesh);
  const auto& adj = adjacency(topology, input.mode);
  std::deque<int> queue;
  std::vector<int> distance(input.bits.size(), -1);
  for (size_t i = 0; i < input.bits.size(); ++i) {
    if (!input.bits[i]) continue;
    distance[i] = 0;
    queue.push_back(int(i));
    out.bits[i] = 1;
  }
  while (!queue.empty()) {
    const int index = queue.front();
    queue.pop_front();
    if (size_t(index) >= adj.size()) continue;
    if (max_steps > 0 && distance[size_t(index)] >= max_steps) continue;
    for (int neighbor : adj[size_t(index)]) {
      if (neighbor < 0 || size_t(neighbor) >= distance.size()) continue;
      if (distance[size_t(neighbor)] >= 0) continue;
      distance[size_t(neighbor)] = distance[size_t(index)] + 1;
      out.bits[size_t(neighbor)] = 1;
      queue.push_back(neighbor);
    }
  }
  return out;
}

SelectionMask selection_border(const MeshComponents& mesh,
                               SelectionMode mode) {
  SelectionMask out = empty_selection(mesh, mode);
  const Topology topology = build_topology(mesh);
  if (mode == SelectionMode::kEdge) {
    for (size_t e = 0; e < topology.edge_faces.size(); ++e)
      if (topology.edge_faces[e].size() == 1) out.bits[e] = 1;
    return out;
  }
  if (mode == SelectionMode::kVertex) {
    for (size_t v = 0; v < topology.vertex_edges.size(); ++v) {
      for (int e : topology.vertex_edges[v]) {
        if (size_t(e) < topology.edge_faces.size() &&
            topology.edge_faces[size_t(e)].size() == 1) {
          out.bits[v] = 1;
          break;
        }
      }
    }
    return out;
  }
  if (mode == SelectionMode::kFace) {
    for (size_t f = 0; f < topology.face_edges.size(); ++f) {
      for (int e : topology.face_edges[f]) {
        if (size_t(e) < topology.edge_faces.size() &&
            topology.edge_faces[size_t(e)].size() == 1) {
          out.bits[f] = 1;
          break;
        }
      }
    }
  }
  return out;
}

SelectionMask selection_coplanar(const MeshComponents& mesh,
                                 const SelectionMask& input,
                                 double angle_deg) {
  SelectionMask out = empty_selection(mesh, SelectionMode::kFace);
  if (input.mode != SelectionMode::kFace || out.bits.size() != input.bits.size())
    return out;
  const double limit = std::cos(std::max(0.0, std::min(180.0, angle_deg)) *
                                3.14159265358979323846 / 180.0);
  const Topology topology = build_topology(mesh);
  std::vector<Vec3> normals(mesh.faces.size());
  for (size_t f = 0; f < mesh.faces.size(); ++f)
    normals[f] = face_normal(mesh, int(f));
  std::deque<int> queue;
  for (size_t f = 0; f < input.bits.size(); ++f) {
    if (input.bits[f]) {
      out.bits[f] = 1;
      queue.push_back(int(f));
    }
  }
  while (!queue.empty()) {
    const int f = queue.front();
    queue.pop_front();
    if (size_t(f) >= topology.face_adj.size()) continue;
    for (int neighbor : topology.face_adj[size_t(f)]) {
      if (neighbor < 0 || size_t(neighbor) >= out.bits.size()) continue;
      if (out.bits[size_t(neighbor)]) continue;
      if (normals[size_t(f)].dot(normals[size_t(neighbor)]) < limit) continue;
      out.bits[size_t(neighbor)] = 1;
      queue.push_back(neighbor);
    }
  }
  return out;
}

SelectionMask selection_by_normal(const MeshComponents& mesh,
                                  const Vec3& direction, double angle_deg) {
  SelectionMask out = empty_selection(mesh, SelectionMode::kFace);
  const Vec3 dir = direction.normalize();
  if (dir.len() == 0.0) return out;
  const double limit = std::cos(std::max(0.0, std::min(180.0, angle_deg)) *
                                3.14159265358979323846 / 180.0);
  for (size_t f = 0; f < mesh.faces.size(); ++f)
    if (face_normal(mesh, int(f)).dot(dir) >= limit) out.bits[f] = 1;
  return out;
}

SelectionMask selection_path(const MeshComponents& mesh, SelectionMode mode,
                             int start, int end) {
  SelectionMask out = empty_selection(mesh, mode);
  const int count = mode_count(mesh, mode);
  if (start < 0 || end < 0 || start >= count || end >= count) return out;
  const Topology topology = build_topology(mesh);
  const auto& adj = adjacency(topology, mode);
  std::vector<int> parent(size_t(count), -2);
  std::deque<int> queue;
  parent[size_t(start)] = -1;
  queue.push_back(start);
  while (!queue.empty() && parent[size_t(end)] == -2) {
    const int index = queue.front();
    queue.pop_front();
    if (size_t(index) >= adj.size()) continue;
    for (int neighbor : adj[size_t(index)]) {
      if (neighbor < 0 || neighbor >= count) continue;
      if (parent[size_t(neighbor)] != -2) continue;
      parent[size_t(neighbor)] = index;
      queue.push_back(neighbor);
    }
  }
  if (parent[size_t(end)] == -2) return out;
  int cursor = end;
  while (cursor >= 0) {
    out.bits[size_t(cursor)] = 1;
    if (cursor == start) break;
    cursor = parent[size_t(cursor)];
  }
  return out;
}

SelectionMask selection_boundary(const MeshComponents& mesh,
                                 SelectionMode mode) {
  return selection_border(mesh, mode);
}

bool selection_by_tag(const MeshComponents& mesh, const SelectionMask& input,
                      const std::string& tag, SelectionMask* out,
                      std::string* err) {
  (void)mesh;
  (void)input;
  if (out) *out = input;
  if (err) {
    *err = tag.empty()
        ? "select.polygonByTag needs a tag, and the baked triangle mesh does "
          "not preserve source tags"
        : "tag '" + tag + "' is not present on the baked triangle mesh; "
          "tags are a source-cage feature (design 48 section 6)";
  }
  return false;
}

SelectionMask selection_paint(const MeshComponents& mesh, SelectionMode mode,
                              const std::vector<Vec3>& stroke_points,
                              double radius, bool through) {
  (void)through;
  SelectionMask out = empty_selection(mesh, mode);
  if (!(radius > 0.0) || stroke_points.empty()) return out;
  const double radius2 = radius * radius;
  for (int i = 0; i < mode_count(mesh, mode); ++i) {
    const Vec3 centroid = component_centroid(mesh, mode, i);
    for (const Vec3& point : stroke_points) {
      if ((centroid - point).dot(centroid - point) <= radius2) {
        out.bits[size_t(i)] = 1;
        break;
      }
    }
  }
  return out;
}

void SelectionHistory::set_limit(size_t limit) {
  limit_ = std::max<size_t>(1, limit);
  while (stack_.size() > limit_) {
    stack_.erase(stack_.begin());
    if (cursor_ > 0) --cursor_;
  }
}

bool SelectionHistory::push(const SelectionMask& mask) {
  if (!stack_.empty() && cursor_ + 1 < stack_.size())
    stack_.resize(cursor_ + 1);
  stack_.push_back(mask);
  cursor_ = stack_.size() - 1;
  while (stack_.size() > limit_) {
    stack_.erase(stack_.begin());
    if (cursor_ > 0) --cursor_;
  }
  return true;
}

bool SelectionHistory::undo(SelectionMask* out) {
  if (!can_undo()) return false;
  --cursor_;
  if (out) *out = stack_[cursor_];
  return true;
}

bool SelectionHistory::redo(SelectionMask* out) {
  if (!can_redo()) return false;
  ++cursor_;
  if (out) *out = stack_[cursor_];
  return true;
}

void SelectionHistory::clear() {
  stack_.clear();
  cursor_ = 0;
}

bool SelectionSets::set(const std::string& name, const SelectionMask& mask) {
  if (name.empty()) return false;
  sets_[name] = mask;
  return true;
}

const SelectionMask* SelectionSets::get(const std::string& name) const {
  auto it = sets_.find(name);
  return it == sets_.end() ? nullptr : &it->second;
}

bool SelectionSets::remove(const std::string& name) {
  return sets_.erase(name) > 0;
}

std::vector<std::string> SelectionSets::names() const {
  std::vector<std::string> out;
  for (const auto& entry : sets_) out.push_back(entry.first);
  return out;
}

std::string SelectionSets::serialize() const {
  auto root = jobj();
  put(root.get(), "format", jstr("tetopath-selection-sets"));
  put(root.get(), "version", jnum(1));
  auto sets = jarr();
  for (const auto& entry : sets_) {
    auto item = jobj();
    put(item.get(), "name", jstr(entry.first));
    put(item.get(), "item", jnum(double(entry.second.item_id)));
    std::string mode = "face";
    if (entry.second.mode == SelectionMode::kVertex) mode = "vertex";
    else if (entry.second.mode == SelectionMode::kEdge) mode = "edge";
    else if (entry.second.mode == SelectionMode::kObject) mode = "object";
    put(item.get(), "mode", jstr(mode));
    std::string bits;
    bits.reserve(entry.second.bits.size());
    for (uint8_t bit : entry.second.bits) bits.push_back(bit ? '1' : '0');
    put(item.get(), "bits", jstr(bits));
    sets->arr.push_back(item);
  }
  put(root.get(), "sets", sets);
  return json::dump(*root) + "\n";
}

bool SelectionSets::parse(const std::string& text, std::string* err) {
  auto root = json::parse(text, err);
  if (!root || root->kind != json::Value::kObject) {
    if (err && err->empty()) *err = "selection sets JSON is not an object";
    return false;
  }
  if (root->s("format") != "tetopath-selection-sets") {
    if (err) *err = "not a tetopath-selection-sets document";
    return false;
  }
  auto version = root->at("version");
  if (!version || version->kind != json::Value::kNumber ||
      int(version->num) != 1) {
    if (err) *err = "unsupported selection-sets version";
    return false;
  }
  std::map<std::string, SelectionMask> parsed;
  auto sets = root->at("sets");
  if (sets && sets->kind == json::Value::kArray) {
    for (const auto& item : sets->arr) {
      if (!item || item->kind != json::Value::kObject) {
        if (err) *err = "invalid selection set";
        return false;
      }
      const std::string name = item->s("name");
      if (name.empty() || parsed.count(name)) {
        if (err) *err = "selection set name is empty or duplicated";
        return false;
      }
      SelectionMask mask;
      auto id = item->at("item");
      if (!id || id->kind != json::Value::kNumber) {
        if (err) *err = "selection set item id is invalid";
        return false;
      }
      mask.item_id = uint64_t(std::max(0.0, id->num));
      const std::string mode = item->s("mode");
      if (mode == "vertex") mask.mode = SelectionMode::kVertex;
      else if (mode == "edge") mask.mode = SelectionMode::kEdge;
      else if (mode == "object") mask.mode = SelectionMode::kObject;
      else mask.mode = SelectionMode::kFace;
      const std::string bits = item->s("bits");
      mask.bits.reserve(bits.size());
      for (char bit : bits) {
        if (bit != '0' && bit != '1') {
          if (err) *err = "selection set bits must be 0/1";
          return false;
        }
        mask.bits.push_back(bit == '1' ? 1 : 0);
      }
      parsed.emplace(name, std::move(mask));
    }
  }
  sets_ = std::move(parsed);
  return true;
}

}  // namespace tetopath
