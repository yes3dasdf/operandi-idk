// tetopath — multiresolution sculpt layers (docs/design/47).
#include "tetopath/multires.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <tuple>
#include <utility>

#include "tetopath/json.h"

namespace tetopath {
namespace {

constexpr const char* kFormat = "tetopath-multires";
constexpr int kVersion = 1;
constexpr int kMaxLevel = 8;

void set_error(std::string* err, const std::string& message) {
  if (err) *err = message;
}

bool finite(double v) { return std::isfinite(v); }
bool finite_vec(const Vec3& v) {
  return finite(v.x) && finite(v.y) && finite(v.z);
}

bool same_cage(const PolyMesh& a, const PolyMesh& b) {
  if (a.points.size() != b.points.size() || a.uvs.size() != b.uvs.size() ||
      a.faces.size() != b.faces.size() ||
      a.edge_creases.size() != b.edge_creases.size() ||
      a.vertex_creases.size() != b.vertex_creases.size())
    return false;
  for (size_t i = 0; i < a.points.size(); ++i) {
    if (a.points[i].x != b.points[i].x || a.points[i].y != b.points[i].y ||
        a.points[i].z != b.points[i].z)
      return false;
  }
  for (size_t i = 0; i < a.uvs.size(); ++i) {
    if (a.uvs[i].x != b.uvs[i].x || a.uvs[i].y != b.uvs[i].y) return false;
  }
  for (size_t i = 0; i < a.faces.size(); ++i) {
    if (a.faces[i].points != b.faces[i].points ||
        a.faces[i].uvs != b.faces[i].uvs)
      return false;
  }
  for (size_t i = 0; i < a.edge_creases.size(); ++i) {
    const EdgeCrease& x = a.edge_creases[i];
    const EdgeCrease& y = b.edge_creases[i];
    if (x.a != y.a || x.b != y.b || x.sharpness != y.sharpness) return false;
  }
  for (size_t i = 0; i < a.vertex_creases.size(); ++i) {
    const VertexCrease& x = a.vertex_creases[i];
    const VertexCrease& y = b.vertex_creases[i];
    if (x.vertex != y.vertex || x.sharpness != y.sharpness) return false;
  }
  return true;
}

json::ValuePtr jnum(double v) {
  auto out = std::make_shared<json::Value>();
  out->kind = json::Value::kNumber;
  out->num = v;
  return out;
}

json::ValuePtr jbool(bool v) {
  auto out = std::make_shared<json::Value>();
  out->kind = json::Value::kBool;
  out->b = v;
  return out;
}

json::ValuePtr jstr(const std::string& v) {
  auto out = std::make_shared<json::Value>();
  out->kind = json::Value::kString;
  out->str = v;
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

json::ValuePtr vec3_json(const Vec3& v) {
  auto out = jarr();
  out->arr.push_back(jnum(v.x));
  out->arr.push_back(jnum(v.y));
  out->arr.push_back(jnum(v.z));
  return out;
}

bool read_vec3(const json::Value* value, Vec3* out) {
  if (!value || value->kind != json::Value::kArray ||
      value->arr.size() != 3)
    return false;
  for (const auto& item : value->arr)
    if (!item || item->kind != json::Value::kNumber) return false;
  *out = Vec3{value->arr[0]->num, value->arr[1]->num, value->arr[2]->num};
  return finite_vec(*out);
}

json::ValuePtr int_array(const std::vector<int>& values) {
  auto out = jarr();
  for (int v : values) out->arr.push_back(jnum(v));
  return out;
}

// JSON has no representation for infinity. OpenSubdiv treats every sharpness
// at or above 10 as infinitely sharp, so serialize non-finite values in that
// canonical form; the evaluator cannot distinguish them afterwards.
double json_sharpness(double sharpness) {
  if (std::isnan(sharpness)) return 0.0;
  if (std::isinf(sharpness)) return sharpness > 0.0 ? 10.0 : 0.0;
  return sharpness;
}

bool read_int_array(const json::Value* value, std::vector<int>* out,
                    size_t limit, std::string* err) {
  if (!value || value->kind != json::Value::kArray) {
    set_error(err, "array expected");
    return false;
  }
  out->clear();
  out->reserve(value->arr.size());
  for (const auto& item : value->arr) {
    if (!item || item->kind != json::Value::kNumber) {
      set_error(err, "integer expected in array");
      return false;
    }
    const double raw = item->num;
    const int index = int(std::llround(raw));
    if (std::fabs(raw - double(index)) > 1e-9 || index < 0 ||
        size_t(index) >= limit) {
      set_error(err, "index out of range");
      return false;
    }
    out->push_back(index);
  }
  return true;
}

}  // namespace

const MultiResLayer* MultiResMesh::layer(int index) const {
  if (index < 0 || size_t(index) >= layers_.size()) return nullptr;
  return &layers_[size_t(index)];
}

bool MultiResMesh::require_layer(int index, std::string* err) const {
  if (index < 0 || size_t(index) >= layers_.size()) {
    set_error(err, "multires layer index is out of range");
    return false;
  }
  return true;
}

void MultiResMesh::ensure_baked() {
  if (baked_.size() != rest_points_.size())
    baked_.assign(rest_points_.size(), Vec3{});
}

bool MultiResMesh::rebuild(std::string* err) {
  baseline_ = catmull_clark(cage_, level_);
  rest_points_.clear();
  corner_vertex_.clear();
  if (baseline_.tris.empty()) {
    set_error(err, "multires cage evaluates to no triangles");
    return false;
  }

  // Weld the evaluated triangle corners into one entry per limit-surface
  // vertex. Catmull-Clark emits the same position per shared corner, so exact
  // equality is enough (the smooth-normal pass uses the same rule).
  std::map<std::tuple<double, double, double>, int> weld;
  corner_vertex_.reserve(baseline_.tris.size() * 3);
  for (const Tri& tri : baseline_.tris) {
    for (const Vec3* p : {&tri.v0, &tri.v1, &tri.v2}) {
      auto key = std::make_tuple(p->x, p->y, p->z);
      auto it = weld.find(key);
      if (it == weld.end()) {
        const int index = int(rest_points_.size());
        weld.emplace(key, index);
        rest_points_.push_back(*p);
        corner_vertex_.push_back(index);
      } else {
        corner_vertex_.push_back(it->second);
      }
    }
  }
  return true;
}

bool MultiResMesh::set_base(const PolyMesh& cage, int level,
                            std::string* err) {
  if (err) err->clear();
  if (level < 0 || level > kMaxLevel) {
    set_error(err, "multires level must be in 0..8");
    return false;
  }
  const bool geometry_changes = !same_cage(cage_, cage);
  if (!layers_.empty() && (geometry_changes || level != level_)) {
    set_error(err, "multires layers exist; clear them before changing the "
                   "base or level (no silent resampling)");
    return false;
  }
  if (!baked_.empty() && (geometry_changes || level != level_)) {
    set_error(err, "baked multires displacement exists; clear it before "
                   "changing the base or level");
    return false;
  }

  cage_ = cage;
  level_ = level;
  layers_.clear();
  baked_.clear();
  active_ = -1;
  return rebuild(err);
}

bool MultiResMesh::set_level(int level, std::string* err) {
  if (err) err->clear();
  if (level < 0 || level > kMaxLevel) {
    set_error(err, "multires level must be in 0..8");
    return false;
  }
  if (level == level_) return true;
  if (!layers_.empty() || !baked_.empty()) {
    set_error(err, "multires layers exist; clear them before changing the "
                   "level (no silent resampling)");
    return false;
  }
  level_ = level;
  return rebuild(err);
}

void MultiResMesh::clear_layers() {
  layers_.clear();
  baked_.clear();
  active_ = -1;
}

std::string MultiResMesh::unique_name(const std::string& base) const {
  std::string candidate = base;
  int suffix = 1;
  auto taken = [this](const std::string& name) {
    for (const auto& layer : layers_)
      if (layer.name == name) return true;
    return false;
  };
  while (taken(candidate)) {
    candidate = base + "." + std::to_string(suffix++);
  }
  return candidate;
}

int MultiResMesh::add_layer(const std::string& name, std::string* err) {
  if (rest_points_.empty()) {
    set_error(err, "set the multires base before adding a layer");
    return -1;
  }
  MultiResLayer layer;
  const std::string base = name.empty()
      ? "Layer " + std::to_string(layers_.size() + 1)
      : name;
  layer.name = unique_name(base);
  layer.delta.assign(rest_points_.size(), Vec3{});
  layers_.push_back(std::move(layer));
  active_ = int(layers_.size()) - 1;
  return active_;
}

bool MultiResMesh::set_active_layer(int index, std::string* err) {
  if (index == -1) {
    active_ = -1;
    return true;
  }
  if (!require_layer(index, err)) return false;
  active_ = index;
  return true;
}

bool MultiResMesh::remove_layer(int index, std::string* err) {
  if (!require_layer(index, err)) return false;
  layers_.erase(layers_.begin() + index);
  if (active_ == index) {
    active_ = -1;
  } else if (active_ > index) {
    --active_;
  }
  return true;
}

bool MultiResMesh::clear_layer(int index, std::string* err) {
  if (!require_layer(index, err)) return false;
  std::fill(layers_[size_t(index)].delta.begin(),
            layers_[size_t(index)].delta.end(), Vec3{});
  return true;
}

int MultiResMesh::duplicate_layer(int index, std::string* err) {
  if (!require_layer(index, err)) return -1;
  MultiResLayer copy = layers_[size_t(index)];
  copy.name = unique_name(copy.name + " Copy");
  layers_.insert(layers_.begin() + index + 1, std::move(copy));
  active_ = index + 1;
  return active_;
}

bool MultiResMesh::rename_layer(int index, const std::string& name,
                                std::string* err) {
  if (!require_layer(index, err)) return false;
  if (name.empty()) {
    set_error(err, "layer name must not be empty");
    return false;
  }
  for (size_t i = 0; i < layers_.size(); ++i) {
    if (int(i) != index && layers_[i].name == name) {
      set_error(err, "layer name is already used");
      return false;
    }
  }
  layers_[size_t(index)].name = name;
  return true;
}

bool MultiResMesh::set_opacity(int index, double opacity, std::string* err) {
  if (!require_layer(index, err)) return false;
  if (!finite(opacity)) {
    set_error(err, "layer opacity must be finite");
    return false;
  }
  layers_[size_t(index)].opacity = std::max(0.0, std::min(1.0, opacity));
  return true;
}

bool MultiResMesh::set_enabled(int index, bool enabled, std::string* err) {
  if (!require_layer(index, err)) return false;
  layers_[size_t(index)].enabled = enabled;
  return true;
}

bool MultiResMesh::set_delta(int index, int vertex, const Vec3& delta,
                             std::string* err) {
  if (!require_layer(index, err)) return false;
  if (vertex < 0 || size_t(vertex) >= rest_points_.size()) {
    set_error(err, "multires vertex index is out of range");
    return false;
  }
  if (!finite_vec(delta)) {
    set_error(err, "multires delta must be finite");
    return false;
  }
  layers_[size_t(index)].delta[size_t(vertex)] = delta;
  return true;
}

bool MultiResMesh::add_delta(int index, int vertex, const Vec3& delta,
                             std::string* err) {
  if (!require_layer(index, err)) return false;
  if (vertex < 0 || size_t(vertex) >= rest_points_.size()) {
    set_error(err, "multires vertex index is out of range");
    return false;
  }
  if (!finite_vec(delta)) {
    set_error(err, "multires delta must be finite");
    return false;
  }
  layers_[size_t(index)].delta[size_t(vertex)] =
      layers_[size_t(index)].delta[size_t(vertex)] + delta;
  return true;
}

bool MultiResMesh::capture_delta(int index,
                                 const std::vector<Vec3>& positions,
                                 std::string* err) {
  if (!require_layer(index, err)) return false;
  if (positions.size() != rest_points_.size()) {
    set_error(err, "capture needs one position per evaluation vertex");
    return false;
  }
  for (size_t i = 0; i < positions.size(); ++i) {
    if (!finite_vec(positions[i])) {
      set_error(err, "captured positions must be finite");
      return false;
    }
    layers_[size_t(index)].delta[i] = positions[i] - rest_points_[i];
  }
  return true;
}

int MultiResMesh::add_brush_delta(int index, const Vec3& center, double radius,
                                  double strength, const Vec3& direction,
                                  std::string* err) {
  if (!require_layer(index, err)) return -1;
  if (!(radius > 0.0) || !finite(radius) || !finite(strength) ||
      !finite_vec(center) || !finite_vec(direction)) {
    set_error(err, "brush radius/strength/center/direction must be finite");
    return -1;
  }
  const Vec3 dir = direction.normalize();
  int touched = 0;
  for (size_t i = 0; i < rest_points_.size(); ++i) {
    const double distance = (rest_points_[i] - center).len();
    if (distance >= radius) continue;
    const double t = 1.0 - distance / radius;
    const double falloff = t * t * (3.0 - 2.0 * t);
    const Vec3 contribution = dir * (strength * falloff);
    if (contribution.len() == 0.0) continue;
    layers_[size_t(index)].delta[i] =
        layers_[size_t(index)].delta[i] + contribution;
    ++touched;
  }
  return touched;
}

bool MultiResMesh::apply_layer(int index, std::string* err) {
  if (!require_layer(index, err)) return false;
  ensure_baked();
  const MultiResLayer& source = layers_[size_t(index)];
  for (size_t i = 0; i < baked_.size(); ++i)
    baked_[i] = baked_[i] + source.delta[i] * source.opacity;
  layers_.erase(layers_.begin() + index);
  if (active_ == index) {
    active_ = -1;
  } else if (active_ > index) {
    --active_;
  }
  return true;
}

bool MultiResMesh::merge_layers(int target, int source, std::string* err) {
  if (!require_layer(target, err) || !require_layer(source, err)) return false;
  if (target == source) {
    set_error(err, "cannot merge a layer into itself");
    return false;
  }
  const double weight = layers_[size_t(source)].opacity;
  for (size_t i = 0; i < rest_points_.size(); ++i) {
    layers_[size_t(target)].delta[i] =
        layers_[size_t(target)].delta[i] +
        layers_[size_t(source)].delta[i] * weight;
  }
  layers_.erase(layers_.begin() + source);
  if (active_ == source) {
    active_ = -1;
  } else if (active_ > source) {
    --active_;
  }
  if (active_ == target && source < target) {
    // The target shifted down with the erase; keep it selected.
    active_ = target - 1;
  }
  return true;
}

Vec3 MultiResMesh::displacement_at(int vertex) const {
  if (vertex < 0 || size_t(vertex) >= rest_points_.size()) return Vec3{};
  Vec3 out;
  if (size_t(vertex) < baked_.size()) out = baked_[size_t(vertex)];
  for (const auto& layer : layers_) {
    if (!layer.enabled || layer.opacity == 0.0) continue;
    out = out + layer.delta[size_t(vertex)] * layer.opacity;
  }
  return out;
}

Mesh MultiResMesh::evaluate(std::string* err) const {
  if (err) err->clear();
  Mesh out = baseline_;
  if (out.tris.empty()) {
    set_error(err, "multires mesh has no baseline triangles");
    return out;
  }
  std::vector<Vec3> displacement(rest_points_.size());
  for (size_t i = 0; i < rest_points_.size(); ++i)
    displacement[i] = displacement_at(int(i));

  for (size_t t = 0; t < out.tris.size(); ++t) {
    Tri& tri = out.tris[t];
    Vec3* corners[3] = {&tri.v0, &tri.v1, &tri.v2};
    for (int c = 0; c < 3; ++c) {
      const int v = corner_vertex_[t * 3 + size_t(c)];
      *corners[c] = rest_points_[size_t(v)] + displacement[size_t(v)];
    }
    Vec3 n = cross(tri.v1 - tri.v0, tri.v2 - tri.v0);
    const double len = n.len();
    tri.n = len > 0 ? n * (1.0 / len) : Vec3{0, 1, 0};
  }
  out.build_smooth_normals();
  out.build_bvh();
  return out;
}

MultiResStats MultiResMesh::stats() const {
  MultiResStats out;
  out.level = level_;
  out.cage_points = int(cage_.points.size());
  out.cage_faces = int(cage_.faces.size());
  out.eval_vertices = int(rest_points_.size());
  out.eval_triangles = int(baseline_.tris.size());
  out.layers = int(layers_.size());
  out.active_layer = active_;
  long long bytes = 0;
  bytes += 24LL * out.cage_points + 16LL * int(cage_.uvs.size());
  for (const auto& face : cage_.faces)
    bytes += 4LL * int(face.points.size() + face.uvs.size());
  bytes += 16LL * int(cage_.edge_creases.size()) +
           12LL * int(cage_.vertex_creases.size());
  bytes += 24LL * out.eval_vertices;
  bytes += 24LL * int(baked_.size());
  for (const auto& layer : layers_)
    bytes += 24LL * int(layer.delta.size());
  out.bytes = bytes;
  return out;
}

std::string MultiResMesh::serialize() const {
  auto root = jobj();
  put(root.get(), "format", jstr(kFormat));
  put(root.get(), "version", jnum(kVersion));
  put(root.get(), "level", jnum(level_));

  auto cage = jobj();
  auto points = jarr();
  for (const Vec3& point : cage_.points) points->arr.push_back(vec3_json(point));
  put(cage.get(), "points", points);
  auto uvs = jarr();
  for (const Vec2& uv : cage_.uvs) {
    auto value = jarr();
    value->arr.push_back(jnum(uv.x));
    value->arr.push_back(jnum(uv.y));
    uvs->arr.push_back(value);
  }
  put(cage.get(), "uvs", uvs);
  auto faces = jarr();
  for (const PolyFace& face : cage_.faces) {
    auto value = jobj();
    put(value.get(), "points", int_array(face.points));
    put(value.get(), "uvs", int_array(face.uvs));
    faces->arr.push_back(value);
  }
  put(cage.get(), "faces", faces);
  auto edge_creases = jarr();
  for (const EdgeCrease& crease : cage_.edge_creases) {
    auto value = jobj();
    put(value.get(), "a", jnum(crease.a));
    put(value.get(), "b", jnum(crease.b));
    put(value.get(), "sharpness", jnum(json_sharpness(crease.sharpness)));
    edge_creases->arr.push_back(value);
  }
  put(cage.get(), "edgeCreases", edge_creases);
  auto vertex_creases = jarr();
  for (const VertexCrease& crease : cage_.vertex_creases) {
    auto value = jobj();
    put(value.get(), "vertex", jnum(crease.vertex));
    put(value.get(), "sharpness", jnum(json_sharpness(crease.sharpness)));
    vertex_creases->arr.push_back(value);
  }
  put(cage.get(), "vertexCreases", vertex_creases);
  put(root.get(), "cage", cage);

  auto layers = jarr();
  for (const auto& layer : layers_) {
    auto value = jobj();
    put(value.get(), "name", jstr(layer.name));
    put(value.get(), "opacity", jnum(layer.opacity));
    put(value.get(), "enabled", jbool(layer.enabled));
    auto delta = jarr();
    for (const Vec3& item : layer.delta) delta->arr.push_back(vec3_json(item));
    put(value.get(), "delta", delta);
    layers->arr.push_back(value);
  }
  put(root.get(), "layers", layers);

  auto baked = jarr();
  for (const Vec3& item : baked_) baked->arr.push_back(vec3_json(item));
  put(root.get(), "baked", baked);
  put(root.get(), "activeLayer", jnum(active_));

  return json::dump(*root) + "\n";
}

bool MultiResMesh::deserialize(const std::string& text, std::string* err) {
  if (err) err->clear();
  auto root = json::parse(text, err);
  if (!root || root->kind != json::Value::kObject) {
    set_error(err, err && !err->empty() ? *err : "multires JSON is not an object");
    return false;
  }
  if (root->s("format") != kFormat) {
    set_error(err, "not a tetopath-multires document");
    return false;
  }
  auto version = root->at("version");
  if (!version || version->kind != json::Value::kNumber ||
      int(version->num) != kVersion) {
    set_error(err, "unsupported multires format version");
    return false;
  }
  auto level = root->at("level");
  if (!level || level->kind != json::Value::kNumber) {
    set_error(err, "multires level is missing");
    return false;
  }
  const int parsed_level = int(std::llround(level->num));
  if (std::fabs(level->num - double(parsed_level)) > 1e-9 ||
      parsed_level < 0 || parsed_level > kMaxLevel) {
    set_error(err, "multires level must be an integer in 0..8");
    return false;
  }

  auto cage = root->at("cage");
  if (!cage || cage->kind != json::Value::kObject) {
    set_error(err, "multires cage is missing");
    return false;
  }
  PolyMesh parsed_cage;
  auto points = cage->at("points");
  auto uvs = cage->at("uvs");
  auto faces = cage->at("faces");
  if (!points || points->kind != json::Value::kArray || !uvs ||
      uvs->kind != json::Value::kArray || !faces ||
      faces->kind != json::Value::kArray) {
    set_error(err, "multires cage arrays are missing");
    return false;
  }
  for (const auto& item : points->arr) {
    Vec3 point;
    if (!read_vec3(item.get(), &point)) {
      set_error(err, "invalid cage point");
      return false;
    }
    parsed_cage.points.push_back(point);
  }
  for (const auto& item : uvs->arr) {
    if (!item || item->kind != json::Value::kArray || item->arr.size() != 2 ||
        !item->arr[0] || !item->arr[1] ||
        item->arr[0]->kind != json::Value::kNumber ||
        item->arr[1]->kind != json::Value::kNumber ||
        !finite(item->arr[0]->num) || !finite(item->arr[1]->num)) {
      set_error(err, "invalid cage uv");
      return false;
    }
    parsed_cage.uvs.push_back(Vec2{item->arr[0]->num, item->arr[1]->num});
  }
  for (const auto& item : faces->arr) {
    if (!item || item->kind != json::Value::kObject) {
      set_error(err, "invalid cage face");
      return false;
    }
    PolyFace face;
    if (!read_int_array(item->at("points").get(), &face.points,
                        parsed_cage.points.size(), err))
      return false;
    if (face.points.size() < 3) {
      set_error(err, "cage face needs at least three points");
      return false;
    }
    if (item->has("uvs")) {
      if (!read_int_array(item->at("uvs").get(), &face.uvs, parsed_cage.uvs.size(),
                          err))
        return false;
      if (!face.uvs.empty() && face.uvs.size() != face.points.size()) {
        set_error(err, "cage face uv count must match its point count");
        return false;
      }
    }
    parsed_cage.faces.push_back(std::move(face));
  }

  auto read_crease_number = [&](const json::Value* value, double* out) {
    if (!value || value->kind != json::Value::kNumber ||
        !finite(value->num)) {
      set_error(err, "invalid cage crease sharpness");
      return false;
    }
    *out = value->num;
    return true;
  };
  if (cage->has("edgeCreases")) {
    auto creases = cage->at("edgeCreases");
    if (!creases || creases->kind != json::Value::kArray) {
      set_error(err, "invalid cage edge creases");
      return false;
    }
    for (const auto& item : creases->arr) {
      if (!item || item->kind != json::Value::kObject) {
        set_error(err, "invalid cage edge crease");
        return false;
      }
      auto a = item->at("a");
      auto b = item->at("b");
      if (!a || a->kind != json::Value::kNumber || !b ||
          b->kind != json::Value::kNumber) {
        set_error(err, "invalid cage edge crease vertices");
        return false;
      }
      const int ai = int(std::llround(a->num));
      const int bi = int(std::llround(b->num));
      if (std::fabs(a->num - double(ai)) > 1e-9 ||
          std::fabs(b->num - double(bi)) > 1e-9 || ai < 0 || bi < 0 ||
          size_t(ai) >= parsed_cage.points.size() ||
          size_t(bi) >= parsed_cage.points.size()) {
        set_error(err, "cage edge crease index is out of range");
        return false;
      }
      EdgeCrease crease;
      crease.a = ai;
      crease.b = bi;
      if (!read_crease_number(item->at("sharpness").get(),
                              &crease.sharpness))
        return false;
      parsed_cage.edge_creases.push_back(crease);
    }
  }
  if (cage->has("vertexCreases")) {
    auto creases = cage->at("vertexCreases");
    if (!creases || creases->kind != json::Value::kArray) {
      set_error(err, "invalid cage vertex creases");
      return false;
    }
    for (const auto& item : creases->arr) {
      if (!item || item->kind != json::Value::kObject) {
        set_error(err, "invalid cage vertex crease");
        return false;
      }
      auto vertex = item->at("vertex");
      if (!vertex || vertex->kind != json::Value::kNumber) {
        set_error(err, "invalid cage vertex crease vertex");
        return false;
      }
      const int index = int(std::llround(vertex->num));
      if (std::fabs(vertex->num - double(index)) > 1e-9 || index < 0 ||
          size_t(index) >= parsed_cage.points.size()) {
        set_error(err, "cage vertex crease index is out of range");
        return false;
      }
      VertexCrease crease;
      crease.vertex = index;
      if (!read_crease_number(item->at("sharpness").get(),
                              &crease.sharpness))
        return false;
      parsed_cage.vertex_creases.push_back(crease);
    }
  }

  MultiResMesh parsed;
  if (!parsed.set_base(parsed_cage, parsed_level, err)) return false;

  auto layers = root->at("layers");
  if (layers && layers->kind == json::Value::kArray) {
    for (const auto& item : layers->arr) {
      if (!item || item->kind != json::Value::kObject) {
        set_error(err, "invalid multires layer");
        return false;
      }
      const int index = parsed.add_layer(item->s("name"), err);
      if (index < 0) return false;
      MultiResLayer& layer = parsed.layers_[size_t(index)];
      if (item->has("opacity")) {
        auto opacity = item->at("opacity");
        if (opacity->kind != json::Value::kNumber ||
            !finite(opacity->num)) {
          set_error(err, "invalid layer opacity");
          return false;
        }
        layer.opacity = std::max(0.0, std::min(1.0, opacity->num));
      }
      if (item->has("enabled")) layer.enabled = item->boolean_of("enabled");
      auto delta = item->at("delta");
      if (!delta || delta->kind != json::Value::kArray ||
          delta->arr.size() != parsed.vertex_count()) {
        set_error(err, "layer delta size does not match the evaluation mesh");
        return false;
      }
      for (size_t i = 0; i < delta->arr.size(); ++i) {
        Vec3 value;
        if (!read_vec3(delta->arr[i].get(), &value)) {
          set_error(err, "invalid layer delta");
          return false;
        }
        layer.delta[i] = value;
      }
    }
  }

  auto baked = root->at("baked");
  if (baked && baked->kind == json::Value::kArray && !baked->arr.empty()) {
    if (baked->arr.size() != parsed.vertex_count()) {
      set_error(err, "baked displacement size does not match the mesh");
      return false;
    }
    for (size_t i = 0; i < baked->arr.size(); ++i) {
      Vec3 value;
      if (!read_vec3(baked->arr[i].get(), &value)) {
        set_error(err, "invalid baked displacement");
        return false;
      }
      parsed.baked_[i] = value;
    }
  }

  if (root->has("activeLayer")) {
    auto active = root->at("activeLayer");
    if (active->kind != json::Value::kNumber) {
      set_error(err, "invalid active layer index");
      return false;
    }
    parsed.active_ = int(active->num);
    if (parsed.active_ < -1 ||
        size_t(parsed.active_) >= parsed.layers_.size())
      parsed.active_ = -1;
  }

  *this = std::move(parsed);
  return true;
}

}  // namespace tetopath
