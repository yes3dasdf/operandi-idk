#include "tetopath/meshio.h"

#include <cctype>

#include "tetopath/gltf.h"

namespace tetopath {
namespace {

std::string lower_suffix(const std::string& path) {
  const size_t dot = path.rfind('.');
  if (dot == std::string::npos) return "";
  std::string s = path.substr(dot);
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

}  // namespace

bool load_mesh(const std::string& path, std::vector<Mesh>* out, std::string* err) {
  const std::string ext = lower_suffix(path);
  if (ext == ".obj") return load_obj(path, out, err);
  if (ext == ".gltf" || ext == ".glb") return load_gltf(path, out, err);
  if (ext == ".lxo") return load_lxo(path, out, err);
  if (err)
    *err = "unsupported mesh format: " + path +
           " (expects .obj, .gltf, .glb, or .lxo)";
  return false;
}

bool load_mesh_cage(const std::string& path, std::vector<PolyMesh>* out,
                    std::string* err) {
  const std::string ext = lower_suffix(path);
  if (ext == ".obj") return load_obj_cage(path, out, err);
  if (ext == ".lxo") return load_lxo_cage(path, out, err);
  if (err)
    *err = "unsupported control cage format: " + path +
           " (expects .obj or .lxo)";
  return false;
}

}  // namespace tetopath
