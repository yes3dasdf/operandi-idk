#include "tetopath/meshio.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace tetopath {
namespace {

bool parse_int(const char*& p, long long* out) {
  char* end = nullptr;
  const long long v = std::strtoll(p, &end, 10);
  if (end == p) return false;
  *out = v;
  p = end;
  return true;
}

bool parse_double(const char*& p, double* out) {
  char* end = nullptr;
  const double v = std::strtod(p, &end);
  if (end == p) return false;
  *out = v;
  p = end;
  return true;
}

void skip_space(const char*& p) { while (*p == ' ' || *p == '\t' || *p == '\r') ++p; }

bool keyword(const char* p, const char* word) {
  const size_t n = std::strlen(word);
  return std::strncmp(p, word, n) == 0 &&
         (p[n] == ' ' || p[n] == '\t' || p[n] == '\r');
}

std::string trim_right(const char* p) {
  std::string text(p);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' ||
                           text.back() == '\r'))
    text.pop_back();
  return text;
}

// Resolve one OBJ index (1-based, negative = relative to the end) into a
// zero-based index. Returns false when the value is zero or out of range.
bool resolve_index(long long raw, size_t count, int* out) {
  if (raw == 0) return false;
  const long long n = static_cast<long long>(count);
  const long long idx = raw > 0 ? raw - 1 : n + raw;
  if (idx < 0 || idx >= n) return false;
  *out = static_cast<int>(idx);
  return true;
}

struct FaceVert {
  int pos = -1;
  int uv = -1;
  int normal = -1;
};

// A face token is v, v/vt, v//vn, or v/vt/vn. Position, texture-coordinate and
// normal indices are all retained (Spectral's OBJ contract: A_POLY_VERTEX_INDICES
// plus optional A_NORMALS / A_POLY_NORMAL_INDICES).
bool face_vert(const char* token, size_t vertex_count, size_t uv_count,
               size_t normal_count, FaceVert* out) {
  const char* p = token;
  long long raw = 0;
  if (!parse_int(p, &raw) || !resolve_index(raw, vertex_count, &out->pos))
    return false;
  out->uv = -1;
  out->normal = -1;
  if (*p != '/') return true;
  ++p;
  if (*p != '/') {
    if (!parse_int(p, &raw) || !resolve_index(raw, uv_count, &out->uv))
      return false;
    if (*p != '/') return true;
    ++p;
  } else {
    ++p;
  }
  if (*p == '\0') return true;
  if (!parse_int(p, &raw) || !resolve_index(raw, normal_count, &out->normal))
    return false;
  return true;
}

struct ObjFace {
  std::vector<FaceVert> corners;
  int smooth_group = 0;  // `s`; negative = off / hard shaded
  int material = -1;     // index into ObjDoc::materials
};

struct ObjGroup {
  std::vector<ObjFace> faces;
};

// One parsed OBJ document. `o`/`g` lines start a new face group; positions,
// texture coordinates, normals, smooth groups and material assignments are
// global state that persists until changed, as the format requires.
struct ObjDoc {
  std::vector<Vec3> verts;
  std::vector<Vec2> uvs;
  std::vector<Vec3> normals;
  std::vector<std::string> materials;
  int smooth_group = 0;
  std::string material;
  std::vector<ObjGroup> groups;
};

bool parse_obj(const std::string& path, ObjDoc* doc, std::string* err) {
  if (err) *err = "";
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) {
    if (err) *err = "cannot open " + path;
    return false;
  }
  std::string text;
  char buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, buf + n);
  std::fclose(f);

  doc->groups.emplace_back();
  size_t pos = 0;
  int line_no = 0;
  while (pos < text.size()) {
    size_t end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(pos, end - pos);
    pos = end + 1;
    ++line_no;

    const char* p = line.c_str();
    skip_space(p);
    if (*p == '#' || *p == '\0') continue;

    if (keyword(p, "v")) {
      p += 1;
      double x = 0, y = 0, z = 0;
      if (!parse_double(p, &x) || !parse_double(p, &y) || !parse_double(p, &z)) {
        if (err) *err = "line " + std::to_string(line_no) + ": malformed vertex";
        return false;
      }
      doc->verts.push_back(Vec3{x, y, z});
      continue;
    }

    if (keyword(p, "vt")) {
      p += 2;
      double u = 0, v = 0;
      if (!parse_double(p, &u) || !parse_double(p, &v)) {
        if (err)
          *err = "line " + std::to_string(line_no) +
                 ": malformed texture coordinate";
        return false;
      }
      doc->uvs.push_back(Vec2{u, v});
      continue;
    }

    if (keyword(p, "vn")) {
      p += 2;
      double x = 0, y = 0, z = 0;
      if (!parse_double(p, &x) || !parse_double(p, &y) || !parse_double(p, &z)) {
        if (err)
          *err = "line " + std::to_string(line_no) +
                 ": malformed face normal";
        return false;
      }
      doc->normals.push_back(Vec3{x, y, z});
      continue;
    }

    if (keyword(p, "o") || keyword(p, "g")) {
      doc->groups.emplace_back();
      continue;
    }

    if (keyword(p, "s")) {
      p += 1;
      skip_space(p);
      const std::string value = trim_right(p);
      if (value.empty()) {
        if (err)
          *err = "line " + std::to_string(line_no) +
                 ": malformed smoothing group";
        return false;
      }
      if (value == "off" || value == "OFF" || value == "Off" || value == "0") {
        doc->smooth_group = -1;
      } else {
        char* end = nullptr;
        const long group = std::strtol(value.c_str(), &end, 10);
        if (end == value.c_str()) {
          if (err)
            *err = "line " + std::to_string(line_no) +
                   ": malformed smoothing group";
          return false;
        }
        doc->smooth_group = int(group);
      }
      continue;
    }

    if (keyword(p, "usemtl")) {
      p += 6;
      skip_space(p);
      doc->material = trim_right(p);
      if (!doc->material.empty() &&
          std::find(doc->materials.begin(), doc->materials.end(),
                    doc->material) == doc->materials.end()) {
        doc->materials.push_back(doc->material);
      }
      continue;
    }

    if (keyword(p, "f")) {
      p += 1;
      ObjFace face;
      face.smooth_group = doc->smooth_group;
      if (!doc->material.empty()) {
        const auto found = std::find(doc->materials.begin(),
                                     doc->materials.end(), doc->material);
        if (found != doc->materials.end())
          face.material = int(found - doc->materials.begin());
      }
      face.corners.reserve(8);
      while (true) {
        skip_space(p);
        if (*p == '\0') break;
        size_t token_len = 0;
        while (p[token_len] && p[token_len] != ' ' && p[token_len] != '\t' &&
               p[token_len] != '\r')
          ++token_len;
        const std::string token(p, token_len);
        FaceVert fv;
        if (!face_vert(token.c_str(), doc->verts.size(), doc->uvs.size(),
                       doc->normals.size(), &fv)) {
          if (err)
            *err = "line " + std::to_string(line_no) + ": invalid face index '" +
                   token + "'";
          return false;
        }
        face.corners.push_back(fv);
        p += token_len;
      }
      if (face.corners.size() < 3) {
        if (err)
          *err = "line " + std::to_string(line_no) + ": face needs 3+ vertices";
        return false;
      }
      doc->groups.back().faces.push_back(std::move(face));
      continue;
    }

    // mtllib / #MRGB / comments / other primitives are accepted and ignored.
  }

  if (doc->verts.empty()) {
    if (err) *err = "no vertices in " + path;
    return false;
  }
  size_t face_count = 0;
  for (const ObjGroup& group : doc->groups) face_count += group.faces.size();
  if (face_count == 0) {
    if (err) *err = "no faces in " + path;
    return false;
  }
  return true;
}

void add_tri(Mesh* mesh, const std::vector<Vec3>& verts,
             const std::vector<Vec2>& uvs, const std::vector<Vec3>& normals,
             const FaceVert& a, const FaceVert& b, const FaceVert& c,
             int smooth_group, int material) {
  const Vec3& v0 = verts[size_t(a.pos)];
  const Vec3& v1 = verts[size_t(b.pos)];
  const Vec3& v2 = verts[size_t(c.pos)];
  Vec3 n = cross(v1 - v0, v2 - v0);
  const double len = n.len();
  n = len > 0 ? n * (1.0 / len) : Vec3{0, 1, 0};
  Tri tr;
  tr.v0 = v0;
  tr.v1 = v1;
  tr.v2 = v2;
  tr.n = n;
  // OBJ vt uses a bottom-left origin; the renderer samples with (0,0) at the
  // top-left, so flip v on intake (docs/design/12-mesh-intake.md).
  auto uv_at = [&](int idx) {
    if (idx < 0) return Vec2{};
    const Vec2& uv = uvs[size_t(idx)];
    return Vec2{uv.x, 1.0 - uv.y};
  };
  tr.uv0 = uv_at(a.uv);
  tr.uv1 = uv_at(b.uv);
  tr.uv2 = uv_at(c.uv);
  tr.mat = 0;
  mesh->tris.push_back(tr);
  mesh->tri_smooth_group.push_back(smooth_group);
  mesh->tri_material.push_back(material);
  auto normal_at = [&](int idx) {
    return idx < 0 ? Vec3{0, 0, 0} : normals[size_t(idx)];
  };
  mesh->corner_normals.push_back(normal_at(a.normal));
  mesh->corner_normals.push_back(normal_at(b.normal));
  mesh->corner_normals.push_back(normal_at(c.normal));
}

void finish_mesh(Mesh* mesh, std::vector<Mesh>* out) {
  if (mesh->tris.empty()) return;
  mesh->build_bvh();
  out->push_back(std::move(*mesh));
  *mesh = Mesh{};
}

}  // namespace

bool load_obj(const std::string& path, std::vector<Mesh>* out, std::string* err) {
  ObjDoc doc;
  if (!parse_obj(path, &doc, err)) return false;
  for (const ObjGroup& group : doc.groups) {
    Mesh current;
    current.material_names = doc.materials;
    for (const ObjFace& face : group.faces) {
      for (size_t i = 1; i + 1 < face.corners.size(); ++i)
        add_tri(&current, doc.verts, doc.uvs, doc.normals, face.corners[0],
                face.corners[i], face.corners[i + 1], face.smooth_group,
                face.material);
    }
    finish_mesh(&current, out);
  }
  if (out->empty()) {
    if (err) *err = "no faces in " + path;
    return false;
  }
  return true;
}

bool load_obj_cage(const std::string& path, std::vector<PolyMesh>* out,
                   std::string* err) {
  ObjDoc doc;
  if (!parse_obj(path, &doc, err)) return false;
  for (const ObjGroup& group : doc.groups) {
    if (group.faces.empty()) continue;

    // A cage is subdivided as one UV domain. If any corner lacks a vt, keep
    // geometry only rather than inventing a partial UV map.
    bool all_uv = true;
    for (const ObjFace& face : group.faces)
      for (const FaceVert& corner : face.corners)
        if (corner.uv < 0) all_uv = false;

    PolyMesh cage;
    cage.materials = doc.materials;
    std::map<int, int> point_map;
    std::map<int, int> uv_map;
    auto point_index = [&](int source) {
      auto it = point_map.find(source);
      if (it != point_map.end()) return it->second;
      const int idx = int(cage.points.size());
      cage.points.push_back(doc.verts[size_t(source)]);
      point_map.emplace(source, idx);
      return idx;
    };
    auto uv_index = [&](int source) {
      auto it = uv_map.find(source);
      if (it != uv_map.end()) return it->second;
      const int idx = int(cage.uvs.size());
      const Vec2& uv = doc.uvs[size_t(source)];
      cage.uvs.push_back(Vec2{uv.x, 1.0 - uv.y});
      uv_map.emplace(source, idx);
      return idx;
    };

    for (const ObjFace& face : group.faces) {
      std::vector<int> points;
      points.reserve(face.corners.size());
      for (const FaceVert& corner : face.corners)
        points.push_back(point_index(corner.pos));
      std::vector<int> sorted = points;
      std::sort(sorted.begin(), sorted.end());
      if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) {
        if (err) *err = "degenerate cage face in " + path;
        return false;
      }
      PolyFace poly;
      poly.points = std::move(points);
      if (all_uv) {
        poly.uvs.reserve(face.corners.size());
        for (const FaceVert& corner : face.corners)
          poly.uvs.push_back(uv_index(corner.uv));
      }
      poly.smooth_group = face.smooth_group;
      poly.material = face.material;
      cage.faces.push_back(std::move(poly));
    }
    out->push_back(std::move(cage));
  }
  if (out->empty()) {
    if (err) *err = "no faces in " + path;
    return false;
  }
  if (err) *err = "";
  return true;
}

}  // namespace tetopath
