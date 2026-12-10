// tetopath — mesh + BVH (Phase 2 geometry contract, docs/architecture/05).
// CPU build; the flat arrays double as GPU buffers so Metal and CPU walk the
// exact same structure.
#pragma once
#include <string>
#include <vector>

#include "tetopath/vec.h"

namespace tetopath {

struct Tri {
  Vec3 v0, v1, v2, n;   // precomputed geometric (unit) normal
  Vec3 sn0, sn1, sn2;   // per-corner smooth shading normals (angle-weighted
                        // vertex normals; equal to n until build_smooth_normals)
  Vec2 uv0, uv1, uv2;   // per-vertex texture coordinates (top-left origin)
  int mat = 0;          // material slot -> scene material index
  // Phase H round edges (docs/architecture/12 §3): one record per edge,
  // indexed by the opposite corner. `rn` is the unit bisector of this face
  // and the adjacent face when the shared edge is a crease (zero otherwise);
  // `alt` is the altitude from the opposite corner, so barycentric[c] * alt
  // is the hit's distance to that edge.
  struct Edge {
    Vec3 rn;          // rounded edge normal (zero = no crease / boundary)
    double alt = 0;   // altitude from the opposite corner
  };
  Edge edge[3];
};

// Closest-hit accumulator independent of the engine's Hit (phase-1 shapes
// find/render-side struct) — mutated across the traversal.
struct MeshHit {
  double t = 1e30;
  Vec3 n;               // geometric (face) normal
  Vec3 sn;              // interpolated smooth shading normal (docs/architecture/10 §2)
  Vec2 uv;              // barycentrically interpolated texture coordinate
  Vec3 rn;              // nearest crease-edge rounded normal (zero when none)
  double rd = 1e30;     // distance to that crease edge
  int mat = -1;
  int tri_idx = -1;
};


struct BvhNode {
  float lo[3], hi[3];
  int left = -1;      // internal: left child index (right = left+1)
  int tri_start = 0;  // leaf: index into tri_order
  int tri_count = 0;  // leaf: >0
};

struct Mesh;

// Structural BVH audit (OV0, docs/design/34 §4 OV0). Mirrors the benchmark
// lab's `--check-bvh`: child indices, parent/child bounds, leaf ranges,
// duplicate and escaped triangles, and leaf-bounds containment. A clean mesh
// has every counter at zero; a gate that cannot fail is not a gate, so the test
// also corrupts a copy and expects a nonzero counter.
struct BvhAudit {
  int nodes = 0;
  int leaves = 0;
  long long leaf_triangles = 0;
  int max_leaf = 0;
  int max_depth = 0;
  int missing = 0;
  int duplicate = 0;
  int bad_child = 0;
  int bad_bounds = 0;
  int bad_range = 0;
  int escaped = 0;
  bool ok() const {
    return missing == 0 && duplicate == 0 && bad_child == 0 &&
           bad_bounds == 0 && bad_range == 0 && escaped == 0;
  }
};

BvhAudit audit_bvh(const Mesh& mesh);

struct Mesh {
  std::vector<Tri> tris;
  std::vector<BvhNode> nodes;  // node 0 = root
  std::vector<int> tri_order;  // leaf ordering

  // Wavefront OBJ shading accents, kept parallel to `tris` so `Tri` stays
  // GPU-friendly (its 48-byte layout is shared with the Metal/bench paths):
  //   tri_smooth_group  — `s` id per triangle; -1 is `s off` (hard shaded).
  //                       Empty means "one smooth group" (the legacy rule).
  //   corner_normals    — explicit `vn` per corner, 3 per triangle; a zero
  //                       vector means the corner was not supplied.
  //   tri_material      — `usemtl` slot per triangle (-1 = no material).
  //   material_names    — slot names, indexed by tri_material.
  std::vector<int> tri_smooth_group;
  std::vector<Vec3> corner_normals;
  std::vector<int> tri_material;
  std::vector<std::string> material_names;

  void build_bvh();            // centroid median split, leaf<=8
  // Per-corner smooth shading normals (docs/architecture/10 §2, and Spectral's
  // A_NORMALS / A_SMOOTH_GROUPS rules in the external reference archive (spectral-mesh-model.md)).
  // Explicit `vn` corners are preserved. Otherwise welded corners accumulate
  // incident face normals weighted by the corner angle. `break_angle_degrees`
  // limits accumulation to faces within the angle (0 = flat, 180 = smooth all,
  // the default keeps the historical tetopath behaviour). Negative smooth
  // groups and faces in different groups never average across each other.
  // Called at the end of build_bvh() so baked transforms re-derive normals.
  void build_smooth_normals(double break_angle_degrees = 180.0);
  // ray hit against best-so-far (mutates best.t/p/n/color... via caller fn)
};

bool ray_tri(const Ray& r, const Vec3& v0, const Vec3& v1, const Vec3& v2,
             double* t_out, Vec3* n_out, double* u_out = nullptr,
             double* v_out = nullptr);

// Traversal: mutates *hit when a closer triangle is found.
bool ray_mesh(const Ray& r, const Mesh& m, MeshHit* hit);

// Any-hit traversal for shadow rays: returns true on the first triangle hit
// within `max_t`, without computing normals/UVs. Early-exits the BVH.
bool ray_mesh_any(const Ray& r, const Mesh& m, double max_t);

// Bakes an affine transform into a copy of the mesh: positions are
// transformed, geometric normals recomputed from the transformed winding
// (flipped when the transform mirrors), UVs carried through, and the BVH
// rebuilt. The source mesh is left untouched.
Mesh transform_mesh(const Mesh& mesh, const Mat3x4& xform);

}  // namespace tetopath
