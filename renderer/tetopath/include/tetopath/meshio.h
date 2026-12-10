// tetopath — mesh file intake (Phase 2 mesh contract, extended for test geometry).
//
// One dispatch for `MeshRef.meshFile`: Wavefront OBJ, glTF 2.0, and Host LXOB
// document geometry (`.lxo`). The loaders produce the same baked `Mesh`
// (triangles + shading normals + BVH) the CPU and Metal paths already consume,
// so no renderer code is format-aware.
#pragma once
#include <string>
#include <vector>

#include "tetopath/mesh.h"
#include "tetopath/subdiv.h"

namespace tetopath {

// Load a mesh file by extension: `.obj` (Wavefront), `.gltf`/`.glb` (glTF 2.0),
// or `.lxo` (Host LXOB document geometry). Unsupported extensions and malformed
// content fail honestly in *err.
bool load_mesh(const std::string& path, std::vector<Mesh>* out, std::string* err);

// Load a control cage for subdivided MeshRefs by extension: `.obj` or `.lxo`.
// glTF files reach the renderer already triangulated and are rejected here with
// a reason.
bool load_mesh_cage(const std::string& path, std::vector<PolyMesh>* out,
                    std::string* err);

// Host LXOB: the document-level LAYR/PNTS/POLS/VMAP/VMAD geometry becomes one
// mesh per non-empty layer, fan-triangulated with per-corner UVs (VMAD seam
// overrides win over the per-point VMAP map). Source V is bottom-left; it is
// flipped to the renderer's top-left convention, matching OBJ intake. Node
// graphs, cameras and materials belong to the full `tools/import_lxo.py`
// scene importer, not this geometry loader.
bool load_lxo(const std::string& path, std::vector<Mesh>* out, std::string* err);

// Host LXOB control cage: the same layers with their n-gon faces and per-corner
// UV indices, ready for Catmull-Clark evaluation at `MeshRef.subdivisionLevel`.
bool load_lxo_cage(const std::string& path, std::vector<PolyMesh>* out,
                   std::string* err);

// Wavefront OBJ: `v` positions, `vt` UVs, `vn` normals, `s` smooth groups,
// `usemtl` assignments and polygon `f` faces (fan-triangulated). `o`/`g` split
// the file into separate meshes. Supplied normals and smooth groups feed
// `Mesh::build_smooth_normals`; material names stay on the mesh (the scene's
// material slot remains the renderer input), matching Spectral's OBJ contract.
bool load_obj(const std::string& path, std::vector<Mesh>* out, std::string* err);

// Wavefront OBJ control cage: positions, per-corner UVs, and n-gon faces with
// `o`/`g` splitting. Unlike `load_obj`, this does not triangulate, so a
// `MeshRef.subdivisionLevel` can evaluate Catmull-Clark at plan time. OBJ and
// LXOB are cage formats; glTF reaches the renderer already triangulated.
bool load_obj_cage(const std::string& path, std::vector<PolyMesh>* out,
                   std::string* err);

}  // namespace tetopath
