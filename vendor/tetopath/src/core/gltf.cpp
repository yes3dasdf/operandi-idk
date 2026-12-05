#include "tetopath/gltf.h"

#include <cstring>
#include <unordered_map>

#include "tetopath/json.h"

namespace tetopath {

bool base64_decode(const std::string& in, std::vector<unsigned char>* out);

namespace {

size_t comp_bytes(int ctype) {
  switch (ctype) {
    case 5120:  // BYTE
    case 5121:  // UNSIGNED_BYTE
      return 1;
    case 5122:  // SHORT
    case 5123:  // UNSIGNED_SHORT
      return 2;
    case 5125:  // UNSIGNED_INT
    case 5126:  // FLOAT
      return 4;
    default:
      return 0;
  }
}

size_t type_count(const std::string& t) {
  if (t == "SCALAR") return 1;
  if (t == "VEC2") return 2;
  if (t == "VEC3") return 3;
  if (t == "VEC4") return 4;
  return 0;
}

struct Buffers {
  std::vector<std::vector<unsigned char>> data;
};

bool read_uri_buffer(const std::string& dir, const std::string& uri,
                     std::vector<unsigned char>** out) {  static Buffers* cache = nullptr;
  if (!cache) cache = new Buffers();
  cache->data.emplace_back();
  std::vector<unsigned char>& raw = cache->data.back();
  const std::string kPrefix = "data:application/octet-stream;base64,";
  if (uri.compare(0, kPrefix.size(), kPrefix) == 0) {
    base64_decode(uri.substr(kPrefix.size()), &raw);
    *out = &raw;
    return !raw.empty();
  }
  std::string path = dir + "/" + uri;
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  char buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) raw.insert(raw.end(), buf, buf + n);
  std::fclose(f);
  *out = &raw;
  return !raw.empty();
}

struct Accessor {
  const unsigned char* base = nullptr;
  size_t stride = 0;
  size_t count = 0;
  size_t comp = 0;      // components per element
  size_t cbytes = 4;    // bytes per component
  int ctype = 5126;
  bool normalized = false;
};

bool read_accessor(const json::Value& root, Buffers* bfrs, int idx, Accessor* a) {
  auto accs = root.at("accessors");
  if (!accs || idx < 0 || size_t(idx) >= accs->arr.size()) return false;
  auto acc = accs->arr[size_t(idx)];
  auto view = root.at("bufferViews")->arr[size_t(size_t(acc->d("bufferView")))];
  int bi = int(view->d("buffer"));
  if (size_t(bi) >= bfrs->data.size()) return false;
  const std::vector<unsigned char>& buf = bfrs->data[size_t(bi)];
  size_t off = size_t(view->d("byteOffset"));
  long long abo = acc->has("byteOffset") ? (long long)acc->d("byteOffset") : 0;
  int cty = int(acc->d("componentType"));
  if (cty < 5120 || cty > 5126) return false;
  if (cty == 5120) return false;  // signed byte has no glTF vertex use
  size_t cbytes = comp_bytes(cty);
  if (cbytes == 0) return false;
  size_t comps = type_count(acc->s("type"));
  if (comps == 0) return false;
  a->count = size_t(acc->d("count"));
  a->stride = acc->has("byteStride") ? size_t(acc->d("byteStride")) : comps * cbytes;
  a->base = buf.data() + off + size_t(abo);
  a->comp = comps;
  a->cbytes = cbytes;
  a->ctype = cty;
  a->normalized = acc->boolean_of("normalized");
  return a->base && a->base + a->count * a->stride <= buf.data() + buf.size();
}

double read_comp(const Accessor& a, size_t el, size_t c) {  const unsigned char* p = a.base + el * a.stride + c * a.cbytes;
  if (a.ctype == 5126) {
    float f;
    std::memcpy(&f, p, 4);
    return double(f);
  }
  if (a.ctype == 5121) {
    unsigned char v;
    std::memcpy(&v, p, 1);
    return a.normalized ? double(v) / 255.0 : double(v);
  }
  if (a.ctype == 5122) {
    int16_t v;
    std::memcpy(&v, p, 2);
    return a.normalized ? double(v) / 32767.0 : double(v);
  }
  if (a.ctype == 5123) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    return a.normalized ? double(v) / 65535.0 : double(v);
  }
  return 0.0;
}

// glTF colour factors and alpha are already linear; the mapping clamps them.
Vec3 read_color3(const json::ValuePtr& value, const Vec3& fallback) {
  if (!value || value->arr.size() < 3) return fallback;
  return Vec3{value->arr[0]->num, value->arr[1]->num, value->arr[2]->num};
}

double read_alpha(const json::ValuePtr& value, double fallback) {
  if (!value || value->arr.size() < 4) return fallback;
  return value->arr[3]->num;
}

// Resolve one texture reference (`baseColorTexture`, ...) to an image file
// path. A `bufferView`-only image has no path and returns empty; a `data:` URI
// is returned as authored so the plan mapping can name the refusal.
std::string gltf_texture_path(const json::Value& root, const std::string& dir,
                              const json::ValuePtr& owner,
                              const char* texture_key) {
  if (!owner) return "";
  const json::ValuePtr reference = owner->at(texture_key);
  if (!reference || !reference->has("index")) return "";
  const json::ValuePtr textures = root.at("textures");
  if (!textures) return "";
  const int texture_index = int(reference->d("index"));
  if (texture_index < 0 ||
      size_t(texture_index) >= textures->arr.size()) {
    return "";
  }
  const json::ValuePtr source = textures->arr[size_t(texture_index)]->at("source");
  if (!source) return "";
  const json::ValuePtr images = root.at("images");
  if (!images) return "";
  const int image_index = int(source->num);
  if (image_index < 0 || size_t(image_index) >= images->arr.size()) return "";
  const std::string uri = images->arr[size_t(image_index)]->s("uri");
  if (uri.empty()) return "";  // bufferView image: no file path
  if (uri.rfind("data:", 0) == 0) return uri;
  if (uri[0] == '/' || (uri.size() > 1 && uri[1] == ':')) return uri;
  return dir.empty() ? uri : dir + "/" + uri;
}

// Read `materials[]` in index order. Every field falls back to its glTF 2.0
// default, and the returned row count always matches `materials[].size()`, so
// a primitive's `material` index stays meaningful.
std::vector<GltfPbrMaterial> read_materials(const json::Value& root,
                                            const std::string& dir) {
  std::vector<GltfPbrMaterial> out;
  const json::ValuePtr materials = root.at("materials");
  if (!materials) return out;
  out.reserve(materials->arr.size());
  for (size_t index = 0; index < materials->arr.size(); ++index) {
    const json::ValuePtr& material = materials->arr[index];
    GltfPbrMaterial row;
    row.name = material->s("name");
    if (row.name.empty()) row.name = "gltf_material_" + std::to_string(index);
    if (const json::ValuePtr pbr = material->at("pbrMetallicRoughness")) {
      row.base_color_factor =
          read_color3(pbr->at("baseColorFactor"), Vec3{1, 1, 1});
      row.alpha = read_alpha(pbr->at("baseColorFactor"), 1.0);
      row.metallic =
          pbr->has("metallicFactor") ? pbr->d("metallicFactor") : 1.0;
      row.roughness =
          pbr->has("roughnessFactor") ? pbr->d("roughnessFactor") : 1.0;
      row.base_color_texture =
          gltf_texture_path(root, dir, pbr, "baseColorTexture");
    }
    const std::string alpha_mode = material->s("alphaMode");
    if (!alpha_mode.empty()) row.alpha_mode = alpha_mode;
    row.alpha_cutoff =
        material->has("alphaCutoff") ? material->d("alphaCutoff") : 0.5;
    row.double_sided = material->boolean_of("doubleSided");
    out.push_back(std::move(row));
  }
  return out;
}

}  // namespace

bool base64_decode(const std::string& in, std::vector<unsigned char>* out) {
  static const char* kTab = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  int val = 0, valb = -8;
  out->clear();
  for (char c : in) {
    const char* f = std::strchr(kTab, c);
    if (!f || c == '=') continue;
    val = (val << 6) + int(f - kTab);
    valb += 6;
    if (valb >= 0) {
      out->push_back(char((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return true;
}

bool load_gltf(const std::string& path, std::vector<Mesh>* meshes,
               std::vector<GltfPbrMaterial>* materials, std::string* err) {
  if (err) *err = "";
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) {
    if (err) *err = "cannot open " + path;
    return false;
  }
  std::string text;
  char rb[65536];
  size_t n;
  while ((n = std::fread(rb, 1, sizeof rb, f)) > 0) text.append(rb, n);
  std::fclose(f);

  const bool glb = text.compare(0, 4, "glTF") == 0;
  std::string json_text = text;
  std::vector<unsigned char> bin;
  if (glb) {
    // GLB: u32 magic + u32 version Len + 'glTF' | u32 jsonLen 'JSON' | json
    uint32_t jl;
    std::memcpy(&jl, text.data() + 12, 4);
    json_text = text.substr(20, jl);
    size_t bin_off = 20 + jl;
    bin_off += (4 - bin_off % 4) % 4;
    if (bin_off + 8 <= text.size() && text.compare(bin_off + 4, 4, "BIN") == 0) {
      uint32_t bl2;
      std::memcpy(&bl2, text.data() + bin_off + 4, 4);
      bin.assign(text.begin() + long(bin_off + 8), text.begin() + long(bin_off + 8 + bl2));
    }
  }

  Buffers* bfrs = new Buffers();
  auto root = json::parse(json_text, err);
  if (!root) return false;
  const std::string dir = path.substr(0, path.rfind('/') == std::string::npos
                                             ? 0
                                             : path.rfind('/'));
  for (auto& b : root->at("buffers")->arr) {
    std::string uri = b->s("uri");
    if (uri.empty()) {  // GLB fallback: single buffer = the BIN chunk
      bfrs->data.push_back(bin);
      continue;
    }
    std::vector<unsigned char>* raw = nullptr;
    if (!read_uri_buffer(dir.empty() ? "." : dir, uri, &raw)) {
      if (err) *err = "missing buffer " + uri;
      return false;
    }
    bfrs->data.push_back(*raw);
  }

  // P6: the material table is read from the same parse. Geometry does not need
  // it, so a file without `materials` stays byte-for-byte the old path.
  const std::vector<GltfPbrMaterial> gltf_materials = read_materials(*root, dir);
  if (materials) *materials = gltf_materials;



  for (auto& mesh_v : root->at("meshes")->arr) {
    for (auto& prim : mesh_v->at("primitives")->arr) {
      auto attrs = prim->at("attributes");
      Accessor pa, na, ta;
      bool has_n = false, has_uv = false;
      if (!read_accessor(*root, bfrs, int(attrs->d("POSITION")), &pa)) {
        if (err) *err = "POSITION accessor missing/unsupported";
        return false;
      }
      if (attrs->has("NORMAL") && read_accessor(*root, bfrs, int(attrs->d("NORMAL")), &na)) has_n = true;
      if (attrs->has("TEXCOORD_0") &&
          read_accessor(*root, bfrs, int(attrs->d("TEXCOORD_0")), &ta) &&
          ta.comp >= 2)
        has_uv = true;
      Accessor ia;
      bool has_idx = prim->has("indices") && read_accessor(*root, bfrs, int(prim->d("indices")), &ia);
      if (!has_idx) {
        if (err) *err = "indexed primitives only (honesty contract)";
        return false;
      }
      Mesh m;
      size_t ic = ia.count;
      auto idx_at = [&](size_t i) -> uint32_t {
        if (ia.stride == 2) {
          uint16_t v;
          std::memcpy(&v, ia.base + i * 2, 2);
          return v;
        }
        uint32_t v;
        std::memcpy(&v, ia.base + i * 4, 4);
        return v;
      };
      const bool has_material = prim->has("material");
      const int material_index = has_material ? int(prim->d("material")) : -1;
      // Tri::mat keeps its existing spelling (0 when the primitive names no
      // material); the name-slot table below uses -1 for "no material".
      const int mat_slot = material_index >= 0 ? material_index : 0;
      for (size_t i = 0; i + 2 < ic; i += 3) {
        uint32_t a0 = idx_at(i), a1 = idx_at(i + 1), a2 = idx_at(i + 2);
        Vec3 v0{read_comp(pa, a0, 0), read_comp(pa, a0, 1), read_comp(pa, a0, 2)};
        Vec3 v1{read_comp(pa, a1, 0), read_comp(pa, a1, 1), read_comp(pa, a1, 2)};
        Vec3 v2{read_comp(pa, a2, 0), read_comp(pa, a2, 1), read_comp(pa, a2, 2)};
        Vec3 ng = cross(v1 - v0, v2 - v0);
        double l = ng.len();
        ng = l > 0 ? ng * (1.0 / l) : Vec3{0, 1, 0};
        Tri tr;
        tr.v0 = v0; tr.v1 = v1; tr.v2 = v2; tr.n = ng;
        if (has_uv) {
          // glTF TEXCOORD_0 already uses the top-left origin this renderer
          // samples with, so no v flip is needed.
          tr.uv0 = Vec2{read_comp(ta, a0, 0), read_comp(ta, a0, 1)};
          tr.uv1 = Vec2{read_comp(ta, a1, 0), read_comp(ta, a1, 1)};
          tr.uv2 = Vec2{read_comp(ta, a2, 0), read_comp(ta, a2, 1)};
        }
        if (has_n) {
          // glTF NORMAL is a per-corner shading normal and follows the same
          // contract as OBJ `vn`: keep it as an explicit corner normal so
          // build_smooth_normals() prefers it over the baked face average.
          // Degenerate/missing vectors stay zero and fall back to baking.
          auto shading_normal = [&](uint32_t corner) {
            Vec3 n{read_comp(na, corner, 0), read_comp(na, corner, 1),
                   read_comp(na, corner, 2)};
            return n.len() > 1e-12 ? n.normalize() : Vec3{0, 0, 0};
          };
          m.corner_normals.push_back(shading_normal(a0));
          m.corner_normals.push_back(shading_normal(a1));
          m.corner_normals.push_back(shading_normal(a2));
        }
        tr.mat = mat_slot;
        m.tris.push_back(tr);
        if (!gltf_materials.empty()) {
          m.tri_material.push_back(
              material_index >= 0 &&
                      size_t(material_index) < gltf_materials.size()
                  ? material_index
                  : -1);
        }
      }
      if (!gltf_materials.empty()) {
        for (const GltfPbrMaterial& material : gltf_materials) {
          m.material_names.push_back(material.name);
        }
      }
      m.build_bvh();
      meshes->push_back(m);
    }
  }
  if (err) *err = "";
  return true;
}

bool load_gltf(const std::string& path, std::vector<Mesh>* meshes,
               std::string* err) {
  return load_gltf(path, meshes, nullptr, err);
}

}  // namespace tetopath
