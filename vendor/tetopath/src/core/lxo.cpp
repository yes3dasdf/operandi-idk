// tetopath — Host LXOB (`.lxo`) document geometry intake.
//
// `meshio` dispatches `.lxo` here so a `MeshRef.meshFile` can point at the
// source scene directly, without the Python `tools/import_lxo.py` sidecar OBJ.
// Only the document-level geometry block is read: the `LAYR` layer headers and
// the `PNTS` / `POLS` / `VMAP` / `VMAD` records between `CHNM` and the first
// `ITEM` (docs/design/15-lxo-node-import.md §2.2). Node graphs, cameras and
// materials stay the full importer's job; this loader returns geometry only.
//
// The records are big-endian. Each non-empty layer becomes one mesh (or one
// control cage), mirroring the OBJ loader's `o`/`g` split. UVs follow the same
// convention as OBJ intake: LXOB stores a bottom-left origin, so `v` is
// flipped to the renderer's top-left space. `VMAD` per-corner overrides keep
// seams (the wrapped-cube fixture has seven).
#include "tetopath/meshio.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace tetopath {
namespace {

constexpr size_t kChunkHeader = 8;  // IFF tag + u32 BE size

uint16_t be16(const unsigned char* p) {
  return uint16_t((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}

uint32_t be32(const unsigned char* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
         (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

float be_float(const unsigned char* p) {
  const uint32_t bits = be32(p);
  float value = 0.0f;
  std::memcpy(&value, &bits, sizeof value);
  return value;
}

bool tagged(const unsigned char* p, const char* tag) {
  return std::memcmp(p, tag, 4) == 0;
}

bool fail(std::string* err, const std::string& message) {
  if (err) *err = message;
  return false;
}

bool read_file(const std::string& path, std::vector<unsigned char>* out,
               std::string* err) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return fail(err, "cannot open " + path);
  std::fseek(f, 0, SEEK_END);
  const long size = std::ftell(f);
  if (size < 0) {
    std::fclose(f);
    return fail(err, "cannot size " + path);
  }
  std::rewind(f);
  out->resize(size_t(size));
  const size_t read = out->empty() ? 0 : std::fread(out->data(), 1, out->size(), f);
  std::fclose(f);
  if (read != out->size()) return fail(err, "cannot read " + path);
  return true;
}

// NUL-terminated Latin-1 string at `at`; advances `at` past the terminator.
bool read_cstr(const unsigned char* data, size_t end, size_t* at,
               std::string* out) {
  if (*at > end) return false;
  size_t stop = *at;
  while (stop < end && data[stop] != 0) ++stop;
  if (stop >= end) return false;
  out->assign(reinterpret_cast<const char*>(data + *at), stop - *at);
  *at = stop + 1;
  return true;
}

size_t even(size_t value) { return value + (value & 1); }

// LWO/LXOB variable-length index: u16 below 0xFF00, otherwise a 24-bit value
// whose high 8 bits are the low byte of the u16.
bool read_vx(const unsigned char* data, size_t end, size_t* at, int* out) {
  if (*at + 2 > end) return false;
  const uint16_t head = be16(data + *at);
  if (head < 0xFF00) {
    *out = int(head);
    *at += 2;
    return true;
  }
  if (*at + 6 > end) return false;
  *out = int(((head & 0xFFu) << 16) | be32(data + *at + 2));
  *at += 6;
  return true;
}

// One document layer's geometry, in source (bottom-left) UV space.
struct Layer {
  std::string name;
  std::vector<Vec3> points;
  std::vector<std::vector<int>> polygons;
  std::string poly_type;
  std::map<int, Vec2> point_uv;                  // VMAP point -> UV
  std::map<std::pair<int, int>, Vec2> corner_uv;  // VMAD (point, polygon) -> UV
};

bool parse_pnts(const unsigned char* data, size_t off, size_t end, Layer* layer,
                std::string* err) {
  if ((end - off) % 12 != 0)
    return fail(err, "malformed PNTS record in LXOB layer '" + layer->name + "'");
  for (size_t p = off; p + 12 <= end; p += 12) {
    layer->points.push_back(
        Vec3{be_float(data + p), be_float(data + p + 4), be_float(data + p + 8)});
  }
  return true;
}

bool parse_pols(const unsigned char* data, size_t off, size_t end, Layer* layer,
                std::string* err) {
  if (end - off < 4) return true;  // empty record: no polygons
  layer->poly_type.assign(reinterpret_cast<const char*>(data + off), 4);
  // Only polygon surfaces are geometry `meshio` can bake. Curves, patches and
  // text layers are left empty so a document with a geometry layer still loads.
  const bool surface = layer->poly_type == "FACE" || layer->poly_type == "PSUB" ||
                       layer->poly_type == "SUBD";
  if (!surface) return true;
  size_t p = off + 4;
  while (p + 2 <= end) {
    const uint16_t raw = be16(data + p);
    p += 2;
    const int count = int(raw & 0x3FF);  // high bits are corner flags
    if (count < 3) break;                // trailing terminator record
    std::vector<int> corners;
    corners.reserve(size_t(count));
    for (int i = 0; i < count; ++i) {
      int index = 0;
      if (!read_vx(data, end, &p, &index))
        return fail(err, "truncated POLS corner in LXOB layer '" + layer->name +
                             "'");
      corners.push_back(index);
    }
    layer->polygons.push_back(std::move(corners));
  }
  return true;
}

bool parse_vmap(const unsigned char* data, size_t off, size_t end, Layer* layer,
                std::string* err) {
  if (end - off < 6) return true;
  const uint16_t dim = be16(data + off + 4);
  if (dim != 2) return true;  // only 2D texture maps feed PolyMesh/Mesh UVs
  size_t at = off + 6;
  std::string name;
  if (!read_cstr(data, end, &at, &name)) return true;  // ignore odd record
  at = even(at);
  const size_t record = 2 + 4 * size_t(dim);
  while (at + record <= end) {
    const int point = int(be16(data + at));
    layer->point_uv[point] =
        Vec2{be_float(data + at + 2), be_float(data + at + 6)};
    at += record;
  }
  if (at != end)
    return fail(err, "malformed VMAP record in LXOB layer '" + layer->name + "'");
  return true;
}

bool parse_vmad(const unsigned char* data, size_t off, size_t end, Layer* layer,
                std::string* err) {
  if (end - off < 8) return true;
  const uint16_t dim = be16(data + off + 4);
  if (dim != 2) return true;
  size_t at = off + 6;
  std::string name;
  if (!read_cstr(data, end, &at, &name)) return true;
  at = even(at);
  while (at < end) {
    int point = 0;
    int polygon = 0;
    if (!read_vx(data, end, &at, &point)) break;
    if (!read_vx(data, end, &at, &polygon)) break;
    if (at + 8 > end) break;
    layer->corner_uv[{point, polygon}] =
        Vec2{be_float(data + at), be_float(data + at + 4)};
    at += 8;
  }
  if (at != end)
    return fail(err, "malformed VMAD record in LXOB layer '" + layer->name + "'");
  return true;
}

// Locate the geometry layers and their records in an LXOB FORM body.
bool parse_layers(const std::vector<unsigned char>& file,
                  std::vector<Layer>* layers, std::string* err,
                  const std::string& path) {
  const unsigned char* data = file.data();
  const size_t size = file.size();
  if (size < 12 || !tagged(data, "FORM") || !tagged(data + 8, "LXOB"))
    return fail(err, "not an LXOB file: " + path);
  const uint64_t declared = 8ull + be32(data + 4);
  if (declared > size)
    return fail(err, "truncated LXOB FORM in " + path);
  const size_t end = size_t(declared);

  Layer* layer = nullptr;
  size_t off = 12;
  while (off + kChunkHeader <= end) {
    const unsigned char* record = data + off;
    const uint32_t payload_size = be32(record + 4);
    const size_t payload = off + kChunkHeader;
    const uint64_t next = uint64_t(payload) + payload_size;
    if (next > end)
      return fail(err, "truncated LXOB record at byte " +
                           std::to_string(off) + " in " + path);

    if (tagged(record, "LAYR")) {
      layers->emplace_back();
      layer = &layers->back();
      // LAYR: u16 index, u16 flags, f32[3] pivot, then the layer name.
      if (payload_size > 16) {
        size_t at = payload + 16;
        read_cstr(data, size_t(next), &at, &layer->name);
      }
    } else if (layer && tagged(record, "PNTS")) {
      if (!parse_pnts(data, payload, size_t(next), layer, err)) return false;
    } else if (layer && tagged(record, "POLS")) {
      if (!parse_pols(data, payload, size_t(next), layer, err)) return false;
    } else if (layer && tagged(record, "VMAP")) {
      if (!parse_vmap(data, payload, size_t(next), layer, err)) return false;
    } else if (layer && tagged(record, "VMAD")) {
      if (!parse_vmad(data, payload, size_t(next), layer, err)) return false;
    }
    // CHNM, ITEM (node graph), PTAG, BBOX, PSUB and unknown records are not
    // geometry input for this loader.
    off = even(size_t(next));
  }
  return true;
}

Vec2 top_left(Vec2 uv) { return Vec2{uv.x, 1.0 - uv.y}; }

bool corner_uv(const Layer& layer, int point, int polygon, Vec2* out) {
  const auto override_uv = layer.corner_uv.find({point, polygon});
  if (override_uv != layer.corner_uv.end()) {
    *out = top_left(override_uv->second);
    return true;
  }
  const auto point_uv = layer.point_uv.find(point);
  if (point_uv != layer.point_uv.end()) {
    *out = top_left(point_uv->second);
    return true;
  }
  return false;
}

bool validate_layer(const Layer& layer, std::string* err,
                    const std::string& path) {
  for (const std::vector<int>& polygon : layer.polygons) {
    for (int corner : polygon) {
      if (corner < 0 || size_t(corner) >= layer.points.size())
        return fail(err, "LXOB polygon corner " + std::to_string(corner) +
                             " is outside layer '" + layer.name + "' in " + path);
    }
    std::vector<int> sorted = polygon;
    std::sort(sorted.begin(), sorted.end());
    if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end())
      return fail(err, "degenerate polygon in LXOB layer '" + layer.name +
                           "' in " + path);
  }
  return true;
}

void build_cage(const Layer& layer, PolyMesh* cage) {
  cage->points = layer.points;

  bool complete_uvs = true;
  for (size_t polygon = 0; polygon < layer.polygons.size() && complete_uvs;
       ++polygon) {
    for (int point : layer.polygons[polygon]) {
      Vec2 uv;
      if (!corner_uv(layer, point, int(polygon), &uv)) {
        complete_uvs = false;
        break;
      }
    }
  }

  std::map<std::pair<float, float>, int> uv_lookup;
  auto uv_index = [&](Vec2 uv) {
    const std::pair<float, float> key{uv.x, uv.y};
    auto found = uv_lookup.find(key);
    if (found != uv_lookup.end()) return found->second;
    const int index = int(cage->uvs.size());
    cage->uvs.push_back(uv);
    uv_lookup.emplace(key, index);
    return index;
  };

  // Keep the per-point map first so the paddle order is stable and matches the
  // sidecar OBJ writer, then the VMAD seam corners.
  if (complete_uvs) {
    for (const auto& entry : layer.point_uv) {
      if (entry.first >= 0 && size_t(entry.first) < layer.points.size())
        uv_index(top_left(entry.second));
    }
  }

  for (size_t polygon = 0; polygon < layer.polygons.size(); ++polygon) {
    PolyFace face;
    face.points = layer.polygons[polygon];
    if (complete_uvs) {
      face.uvs.reserve(face.points.size());
      for (int point : face.points) {
        Vec2 uv;
        corner_uv(layer, point, int(polygon), &uv);
        face.uvs.push_back(uv_index(uv));
      }
    }
    // Node-graph material links drive the scene material; PTAG parts do not
    // select a material here (docs/design/15 §1).
    face.material = -1;
    face.smooth_group = 0;
    cage->faces.push_back(std::move(face));
  }
}

bool build_mesh(const Layer& layer, Mesh* mesh) {
  for (size_t polygon = 0; polygon < layer.polygons.size(); ++polygon) {
    const std::vector<int>& corners = layer.polygons[polygon];
    for (size_t i = 1; i + 1 < corners.size(); ++i) {
      const int corner[3] = {corners[0], corners[int(i)], corners[int(i + 1)]};
      Tri tri;
      tri.v0 = layer.points[size_t(corner[0])];
      tri.v1 = layer.points[size_t(corner[1])];
      tri.v2 = layer.points[size_t(corner[2])];
      Vec3 normal = cross(tri.v1 - tri.v0, tri.v2 - tri.v0);
      const double length = normal.len();
      tri.n = length > 0 ? normal * (1.0 / length) : Vec3{0, 1, 0};
      Vec2 uvs[3];
      for (int c = 0; c < 3; ++c)
        corner_uv(layer, corner[c], int(polygon), &uvs[c]);
      tri.uv0 = uvs[0];
      tri.uv1 = uvs[1];
      tri.uv2 = uvs[2];
      tri.mat = 0;
      mesh->tris.push_back(tri);
      mesh->tri_smooth_group.push_back(0);
      mesh->tri_material.push_back(-1);
      for (int c = 0; c < 3; ++c)
        mesh->corner_normals.push_back(Vec3{0, 0, 0});
    }
  }
  if (!mesh->tris.empty()) mesh->build_bvh();
  return !mesh->tris.empty();
}

}  // namespace

bool load_lxo(const std::string& path, std::vector<Mesh>* out,
              std::string* err) {
  std::vector<unsigned char> file;
  if (!read_file(path, &file, err)) return false;
  std::vector<Layer> layers;
  if (!parse_layers(file, &layers, err, path)) return false;

  for (const Layer& layer : layers) {
    if (layer.polygons.empty()) continue;
    if (!validate_layer(layer, err, path)) return false;
    Mesh mesh;
    if (build_mesh(layer, &mesh)) out->push_back(std::move(mesh));
  }
  if (out->empty()) return fail(err, "no polygons in " + path);
  if (err) err->clear();
  return true;
}

bool load_lxo_cage(const std::string& path, std::vector<PolyMesh>* out,
                   std::string* err) {
  std::vector<unsigned char> file;
  if (!read_file(path, &file, err)) return false;
  std::vector<Layer> layers;
  if (!parse_layers(file, &layers, err, path)) return false;

  for (const Layer& layer : layers) {
    if (layer.polygons.empty()) continue;
    if (!validate_layer(layer, err, path)) return false;
    PolyMesh cage;
    build_cage(layer, &cage);
    out->push_back(std::move(cage));
  }
  if (out->empty()) return fail(err, "no polygons in " + path);
  if (err) err->clear();
  return true;
}

}  // namespace tetopath
