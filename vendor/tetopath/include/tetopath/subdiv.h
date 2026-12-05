// tetopath — Catmull-Clark subdivision for polygon control cages
// (docs/design/12-mesh-intake.md §4, docs/design/14-quality-roadmap.md §10,
// docs/design/18-subdivision-backend.md).
//
// The mesh contract stays triangle-only: a `MeshRef` whose source is a
// subdivision surface keeps its n-gon cage (and per-corner UVs) through the
// file intake, then the plan evaluates Catmull-Clark at the authored level and
// hands the baked triangles to the existing CPU/Metal paths.
#pragma once
#include <string>
#include <vector>

#include "tetopath/mesh.h"

namespace tetopath {

// One cage face. `uvs` is parallel to `points`; an empty vector means the face
// has no texture coordinates. UV indices refer to `PolyMesh::uvs` (already in
// the renderer's top-left convention).
struct PolyFace {
  std::vector<int> points;  // indices into PolyMesh::points
  std::vector<int> uvs;     // indices into PolyMesh::uvs, or empty
  // Source polygon tags retained for the editing layer. Subdivision itself
  // ignores them; the renderer's per-face material path consumes `material`
  // when it is present. `smooth_group` follows the OBJ `s` convention:
  // negative means hard/off, 0 is the implicit group.
  int smooth_group = 0;
  int material = -1;  // index into PolyMesh::materials
};

// A sharp edge feature. `sharpness` follows the OpenSubdiv convention:
// 0 = smooth, values in (0, 1) are semi-sharp and lose one unit of sharpness
// per subdivision level, and values >= 10 are treated as infinitely sharp.
// A value of exactly 1 is fully sharp on the next level and then decays.
// Both evaluators store and decay the value as `float`, matching OpenSubdiv;
// extra precision in this `double` is not retained across levels.
struct EdgeCrease {
  int a = 0;
  int b = 0;
  double sharpness = 0.0;
};

// A sharp vertex feature (a corner). Semantics match `EdgeCrease::sharpness`,
// but the weight applies to the vertex itself: it fades from corner toward the
// smooth rule as the value decays. Host's `BSPL`/`SUBV` vertex weights map
// here after inversion (weight 1 = smooth, weight 0 = corner).
struct VertexCrease {
  int vertex = 0;
  double sharpness = 0.0;
};

struct PolyMesh {
  std::vector<Vec3> points;
  std::vector<Vec2> uvs;
  std::vector<PolyFace> faces;
  // `usemtl` names in first-seen order; PolyFace::material indexes this list.
  std::vector<std::string> materials;
  // Optional crease features. They are evaluated for positions only; UV
  // charts keep their own edge-only topology and do not inherit creases.
  std::vector<EdgeCrease> edge_creases;
  std::vector<VertexCrease> vertex_creases;
};

struct SubdivisionOptions {
  enum VertexBoundary {
    kBoundaryNone = 0,
    kBoundaryEdgeOnly = 1,
    kBoundaryEdgeAndCorner = 2,
  };

  // Host exposes all three OpenSubdiv vertex-boundary rules. The renderer's
  // default is edge-only: boundary edges are sharp, and a boundary vertex with
  // exactly two boundary edges follows the crease rule.
  VertexBoundary boundary = kBoundaryEdgeOnly;

  // Project the refined cage vertices onto the Catmull-Clark limit surface.
  // Host's Northstar/Tahoe renderers refine uniformly and then call
  // `PrimvarRefiner::Limit`; doing the same here makes a low subdivision level
  // read as the limit silhouette instead of the polygonal level-`N` cage.
  // Level 0 is always the cage itself.
  bool limit_surface = true;

  // Refine only positions whose sharpness is still active. This is the native
  // equivalent of OpenSubdiv's uniform crease decay (CREASE_UNIFORM).
  bool creases = true;
};

// Catmull-Clark subdivision (the `PSUB` / Pixar subdivision surface variant).
// The runtime implementation is Pixar OpenSubdiv (`SCHEME_CATMARK`) when
// available; build with `TETOPATH_SUBDIV=native` to use the in-tree evaluator.
//
// `level` 0 fan-triangulates the cage unchanged; each level replaces every
// n-gon with n quads. Interior vertices use the standard
// (F + 2R + (n-3)P) / n rule and interior edges the four-point average.
// Boundary edges use their midpoint and boundary vertices the
// (6P + P1 + P2) / 8 rule; corner vertices stay put. Semi-sharp edge and
// vertex creases are supported (see `EdgeCrease`/`VertexCrease`), and by
// default the final vertices are projected to the limit surface.
//
// UVs are subdivided in their own topology: a UV-seam vertex has distinct
// indices per side, so the seam becomes a UV boundary and the charts keep
// their shape. The chart uses the edge-only boundary rule and ignores
// position creases, matching the independent UV refiner in the runtime path.
// If any cage face lacks complete UVs, UV subdivision is skipped for the whole
// cage (the triangles carry (0,0)).
Mesh catmull_clark(const PolyMesh& cage, int level);
Mesh catmull_clark(const PolyMesh& cage, int level,
                   const SubdivisionOptions& options);

// The in-tree evaluator, kept as the parity oracle for
// tests/meshio_smoke.cpp and as the `TETOPATH_SUBDIV=native` runtime path. It
// implements the same rules as the OpenSubdiv backend, including crease decay
// and limit-surface projection. OpenSubdiv-rejected (non-manifold) cages are
// reported on stderr and evaluated here.
Mesh catmull_clark_native(const PolyMesh& cage, int level);
Mesh catmull_clark_native(const PolyMesh& cage, int level,
                          const SubdivisionOptions& options);

}  // namespace tetopath
