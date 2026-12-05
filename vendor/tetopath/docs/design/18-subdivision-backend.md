# 18 — Subdivision backend: Pixar OpenSubdiv

**Status:** adopted 2026-10-28; creases, crease sanitation, independent UV
charts, and limit-surface projection shipped 2026-11-02. OpenSubdiv 3.8 is
the runtime Catmull-Clark evaluator; the in-tree
evaluator is kept as the parity oracle and as the `TETOPATH_SUBDIV=native`
opt-out, and implements the same crease/limit behavior.
**Context:** `12-mesh-intake.md` §4 (Catmull-Clark control cages),
`15-lxo-node-import.md` §2.2, `17-lxo-node-integration.md` §5.4.
**Question:** should tetopath adopt Pixar's OpenSubdiv in place of the in-tree
Catmull-Clark evaluator?

## 1. Short answer

Yes — adopted. The original assessment (§2–§6 below, kept as the decision
record) ranked "no dependency" above library fidelity. Two things changed the
balance: the renderer is now Metal-only and OpenSubdiv is a static archive, so
there is no cross-backend parity surface to protect, and the next subdivision
requirements (creases, limit surfaces, adaptive refinement) are exactly the
rows the native evaluator does not implement. Uniform Catmull-Clark was never
the hard part; owning the scheme forever was.

What was traded away: the build now requires `brew install opensubdiv`
(loud error otherwise), and one more body of third-party code is linked into
the app. What was kept: the native evaluator as an independent oracle, and an
explicit opt-out that removes the dependency entirely.

### 1.1 What actually shipped

| Piece | Path |
|---|---|
| Runtime evaluator | `src/core/subdiv.cpp` — `Far::TopologyRefiner` + `Far::PrimvarRefinerReal<double>` |
| In-tree reference | `src/core/subdiv_native.cpp` — `catmull_clark_native()` (creases + limit too) |
| Shared cage helpers | `src/core/subdiv_internal.h` — sanitize, UV validity, canonical fan triangulation |
| Scheme mapping | `SCHEME_CATMARK`, `VTX_BOUNDARY_EDGE_ONLY` (selectable for positions), independent UV `TopologyRefiner` (always edge-only, no creases), `CREASE_UNIFORM`, `Limit()` |
| Dependency | OpenSubdiv 3.8, static `libosdCPU.a` (Apache-2.0) |
| Opt-out | `TETOPATH_SUBDIV=native ./build.sh` |
| Parity gate | `tests/meshio_smoke.cpp`: cube levels 1–2, UV quad and seams, crease sanitation, limit surface, boundary modes, OpenSubdiv vs native |

UVs are deliberately not an `FVarChannel`. The library's face-varying
interpolation reuses the position vertex and edge rules whenever the value
topology matches the cage, so position creases and the position boundary mode
would leak into the chart. A second `TopologyRefiner` over the UV connectivity
keeps charts independent; it uses the edge-only boundary rule and no creases,
which is also what the native oracle's seam rule assumes.

The canonical fan triangulation (`subdiv_internal.h`) rotates each face to
start at its lexicographically smallest corner before fanning. Coordinates are
bucketed at `1e-9` first so two evaluators that agree to `~1e-16` but disagree
about the sign of a coordinate that is mathematically zero still choose the
same start corner. Without this, the two evaluators produce the same quad with
a different starting corner, hence the same surface but a different diagonal,
and a triangle-by-triangle parity check cannot match. The rotation preserves
winding and does not change the surface of planar faces.

## 2. The in-tree reference evaluator

`include/tetopath/subdiv.h` + `src/core/subdiv_native.cpp` implement uniform
Catmull-Clark for polygon control cages. This is now the parity oracle (and
the opt-out), not the runtime path:

- face points = average of the face's corners;
- interior edge points = four-point average of the endpoints and the two
  adjacent face points;
- interior vertex points = `(F + 2R + (n-3)P) / n`;
- boundary edges use the midpoint and boundary vertices the
  `(6P + P1 + P2) / 8` rule; corners stay put;
- non-manifold edges fall back to the midpoint and keep their vertices;
- UVs are subdivided in their own seam-split topology (edge-only boundary,
  no position creases), so charts keep their shape across a seam;
- each level turns every n-gon into n quads; the result is fan-triangulated
  into the existing `Mesh`/`Tri`/BVH contract.

`MeshRef.subdivisionLevel` (0–8) selects the level at plan time, so both
backends consume the same baked triangles. `smoothShading` defaults on above
level 0.

### Validation (2026-10-28)

The fixture cage (8 points, 6 `PSUB` quads) was re-derived with an independent
Python implementation of the standard rules. The table records the
**unprojected** level-N cage (`limit_surface = false`); the default limit
projection lowers these radii further. The results are identical:

| Level | Triangles | Max vertex radius | `+x` face-center radius |
|---|---|---|---|
| 0 | 12 | 0.866025 | — |
| 1 | 48 | 0.530330 | 0.500000 |
| 2 | 192 | 0.454832 | 0.439236 |
| 3 | 768 | 0.436916 | 0.424588 |
| 4 | 3072 | 0.433475 | 0.420959 |

The limit surface of a cube is only ~3% away from a sphere at the corners, so
the rounded silhouette at level 2 is correct Catmull-Clark, not a bug.
OpenSubdiv implements the same uniform Catmull-Clark scheme and now produces
the runtime result; the gate below compares it against this reference.

### 2.1 OpenSubdiv parity (2026-10-28)

`tests/meshio_smoke.cpp` builds the cube cage (levels 1 and 2) and the
per-corner UV quad with both evaluators and compares every triangle as an
unordered set of `(position, uv)` corners at `1e-9`. Both evaluators run the refinement in double precision
(`Far::PrimvarRefinerReal<double>`, not the float default), and the strongest
observed corner disagreement on the cube is `~1e-16`. Triangle counts are
identical by construction (each n-gon becomes n quads at every level).

### 2.2 Creases and limit surface (2026-11-02)

The upgrade completed the two rows that motivated the library adoption:

- **Creases.** `PolyMesh::edge_creases` / `vertex_creases` take
  OpenSubdiv-style sharpness: `0` smooth, `(0, 1)` semi-sharp with one unit
  lost per level, `>= 10` infinitely sharp. The runtime path fills
  `TopologyDescriptor::creaseVertexIndexPairs` / `creaseWeights` and
  `cornerVertexIndices` / `cornerWeights`, and selects
  `Sdc::Options::CREASE_UNIFORM` (Host's uniform decay). The native oracle
  carries the same tables through `subdivide_once()` and implements the
  corner -> crease -> dart -> smooth rule blending from OpenSubdiv's
  `Catmark` scheme. Before either backend sees the tables, `subdiv.cpp` and
  `subdiv_native.cpp` apply the same sanitation: edges are undirected,
  duplicate edge/vertex entries collapse to the strongest sharpness, an edge
  entry whose endpoints are not adjacent in the cage is ignored (OpenSubdiv
  otherwise prints a warning per entry), and NaN/zero/negative values are
  inactive while `+infinity` remains infinitely sharp. Sharpness is then
  stored and decayed as `float`, matching OpenSubdiv's tables even though the
  primvar stencils stay in `double`; a `double` decay would diverge from the
  library by more than the parity tolerance for values such as `1.3`.
- **UV charts are independent.** UVs are *not* an OpenSubdiv `FVarChannel`.
  An FVar channel whose value topology matches the position topology draws
  its vertex and edge rules from the position cage, so a position vertex
  crease pins the matching UV corner and `VTX_BOUNDARY_EDGE_AND_CORNER`
  changes chart boundaries. The runtime path therefore builds a second
  `TopologyRefiner` from the UV connectivity, always with
  `VTX_BOUNDARY_EDGE_ONLY`, no creases, and the same `UniformOptions`. The
  native oracle's `kFaceVaryingBoundary` is the same rule. A crease affects
  positions only; a UV seam is a boundary of the chart's own topology.
- **Limit surface.** `SubdivisionOptions::limit_surface` defaults to `true`.
  After uniform refinement, the runtime path calls
  `Far::PrimvarRefiner::Limit()` for positions and for the independent UV
  refiner; the native oracle applies the matching smooth/crease/corner limit
  masks. Using `Limit()` on the UV refiner (instead of
  `LimitFaceVarying()`) also keeps the double-precision stencils throughout;
  the face-varying path contains float literals that showed up as a `~1e-8`
  seam-limit difference. Level 0 remains the cage, and
  `limit_surface = false` exposes the level-N polygonal cage for callers that
  need it.
- **Boundary modes.** `SubdivisionOptions::boundary` maps every
  `Sdc::Options::VtxBoundaryInterpolation` value (`NONE`, `EDGE_ONLY`,
  `EDGE_AND_CORNER`); the default stays `EDGE_ONLY`.
- **Canonical diagonals.** The shared fan triangulation now buckets corner
  coordinates at `1e-9` before choosing its start corner. Without that, a
  limit value at `+2.7e-18` on one backend and `0` on the other could rotate
  the same quad differently and select the other diagonal, which makes a
  triangle-by-triangle parity check meaningless even though the surface is
  identical.

`tests/meshio_smoke.cpp` now gates: unprojected and limit-surface parity on
the cube and UV quad, an infinitely sharp edge (edge point stays at the
midpoint), an infinitely sharp vertex (stays at the cage corner), a
semi-sharp crease at level 2, non-exact edge/vertex sharpness (`0.7`–`5.9`)
across three levels (the float decay path), duplicate edge/vertex creases
collapsing to the strongest value, inert (`NaN`/zero/negative/non-existent)
crease entries, the `creases = false` opt-out, UV seams in all three boundary
modes with and without limit projection, a position crease meeting a UV seam
and a shared UV chart with both a vertex crease and edge-and-corner boundaries
(the chart corner must stay unpinned), and both edge-only and edge-and-corner
boundary modes. All comparisons are at `1e-9`.

## 3. What OpenSubdiv brings

OpenSubdiv 3.8 (Homebrew `opensubdiv`, Apache-2.0, depends on `glfw`) exposes
`Far::TopologyRefiner` and `Far::PrimvarRefiner`. It brings:

| Feature | Native evaluator | OpenSubdiv |
|---|---|---|
| Uniform Catmull-Clark | yes | yes |
| Boundary interpolation modes | all three (`NONE` / `EDGE_ONLY` / `EDGE_AND_CORNER`) | all three |
| Creases (`VMED`/`SUBV`) | yes, once the cage supplies the tables | crease indices/weights/sharpness |
| Limit-surface projection | yes, matching smooth/crease/corner masks | yes |
| Adaptive Catmull-Clark | no (displacement-only edge splits) | yes (isolation + adaptive levels) |
| Limit-surface *normals* | no (we smooth-shade baked triangles) | yes |
| Loop / triangle subdivision | no (`SUBD` reported, not evaluated) | yes |
| UV seams | own topology | separate topology refiner, edge-only chart rule |
| Dependencies | none | static `libosdCPU.a` (no runtime dylib) |

For the current fixture the crease/limit rows do not change the imported
result: the `example1.lxo` geometry block has no `VMED`/`SUBV` records, and
the layer type is `PSUB`. The evaluator accepts crease tables today, but the
LXOB importer still does not decode them, so an imported creased source would
fall back to the smooth/boundary rules until that intake slice lands. The
`Round Edges` and displacement nodes are native
(`docs/architecture/12-displacement-round-edges.md`); their remaining limit is
that displacement is a plan-time vertex bake, so its detail follows the baked
triangle spacing rather than a per-hit evaluation. Adaptive displacement
splits (below) narrow that spacing where the height field needs it, but do not
remove the limit.

### Render-time refinement (translated 2026-10-28)

The source can ask the renderer to refine further than the authored layer:
the mesh item's `oc_octaneSubd` switch sends the frozen surface with a
render-time subdivision request, bounded by the render kernel's
`oc_MaxsubdLevel` (`P_MAX_SUBD_LEVEL`). The native translation is
`MeshRef.renderSubdivision` + `KernelSettings.maxSubdivisionLevel`, with two
paths:

- an **undisplaced** mesh bakes Catmull-Clark uniformly at
  `max(subdivisionLevel, maxSubdivisionLevel)`;
- a **displaced** mesh keeps Catmull-Clark at the authored level and spends
  the remaining ceiling on adaptive displacement split passes
  (`DisplacementTessellation` in `material.h`).

That closes the "carried but not consumed" gap and gives displacement the
adaptive refinement the reference applies. The split criterion is the height
field, not curvature or creases:

| Aspect | Native behaviour | Fidelity |
|---|---|---|
| Requested level | undisplaced: `max(authored, ceiling)`; displaced: authored base + `ceiling - authored` adaptive passes | level number exact for the uniform path; adaptive depth for the displaced path |
| Split criterion | edge split when the displaced midpoint deviates from the displaced endpoints by more than `tolerance` | displacement-specific, not feature-adaptive Catmull-Clark |
| T-junctions | split marks keyed by welded base positions, shared by both faces | watertight for a closed mesh |
| Stop conditions | `max_depth` and a 200,000-triangle budget; a budget-crossing pass is skipped whole | reported through `DisplacementStats` / `PlanMesh` |
| Ceiling above 8 | undisplaced: loud plan error; displaced: allowed as adaptive depth | the adaptive passes are edge splits, not Catmull-Clark levels |
| Per-hit displacement | none | still a plan-time bake; detail never goes below the final triangle spacing |

Feature-adaptive Catmull-Clark (crease isolation, per-face levels) is still the
reason a future OpenSubdiv (or a native isolation pass) could matter, so the
revisit trigger in §5 stays.

### Probe (2026-10-28)

```text
$ brew info opensubdiv
opensubdiv: stable 3.8.0 (bottled)   License: Apache-2.0
Required (1): glfw                   Not installed
$ brew --prefix opensubdiv
/opt/homebrew/opt/opensubdiv
```

The library was not installed at the start of this assessment; the native bake
was validated against the standard rules (above) before adoption. It is now a
build requirement (OpenSubdiv 3.8, `libosdCPU.a`), and the same native bake is
the parity oracle behind `TETOPATH_SUBDIV=native`.

## 4. Cost accepted

1. **Build contract.** `build.sh` no longer says "no third-party
   dependencies"; it says no third-party *runtime* dependencies. OpenSubdiv is
   a build-time static link, detected via `brew --prefix opensubdiv` (or
   `TETOPATH_OPENSUBDIV_PREFIX`), with a loud error and install instructions.
2. **App bundle.** `libosdCPU.a` is linked into the app, so there is no dylib
   to bundle or `@rpath` to fix. The `.app` still launches on a machine
   without Homebrew.
3. **Parity.** CPU and Metal still share baked triangles, so rendering is
   unaffected. The bake is a library call; the parity gate in §2.1 pins it to
   the in-tree evaluator within `1e-9`, and `gpu_parity` stays green.
4. **Importer work stays.** OpenSubdiv does not parse LXOB. `VMED`/`SUBV`
   decoding, crease topology assembly, and the report entries are ours either
   way; the library only evaluates the topology once it exists.
5. **License/notice.** Apache-2.0 is compatible. The app bundle should carry
   the license text when distribution packaging lands; that is an open item,
   not a blocker for the local build.

## 5. Decision

- **Runtime:** `catmull_clark()` is the OpenSubdiv path. `SCHEME_CATMARK`,
  `VTX_BOUNDARY_EDGE_ONLY` by default (all three modes are selectable for
  positions), an independent UV `TopologyRefiner` (always edge-only, no
  creases), `CREASE_UNIFORM`, and `Limit()` after uniform refinement when
  `limit_surface` is set.
- **Oracle:** `catmull_clark_native()` is always compiled and always gated in
  `tests/meshio_smoke.cpp`, including creases and limit-surface projection. It
  is also the `TETOPATH_SUBDIV=native` runtime.
- **Rejection path:** a cage OpenSubdiv rejects (non-manifold topology it
  cannot validate) is reported on stderr and evaluated by the native
  evaluator. That is a named fallback, not a silent one; the native rules are
  the documented non-manifold behavior.
- **Revisit when** the importer decodes `VMED`/`SUBV` crease weights (the
  evaluator already accepts the tables) or Loop surfaces become a supported
  layer type. Both are now plumbing, not a new dependency decision.

## 6. Implementation (shipped)

```cpp
// src/core/subdiv.cpp (abridged)
Far::TopologyDescriptor desc;          // position cage only
desc.numVertices = int(cage.points.size());
desc.numFaces = int(cage.faces.size());
desc.numVertsPerFace = verts_per_face.data();
desc.vertIndicesPerFace = face_verts.data();
// crease/corner tables: creaseVertexIndexPairs + creaseWeights,
//                       cornerVertexIndices + cornerWeights

Sdc::Options sdc;
sdc.SetVtxBoundaryInterpolation(Sdc::Options::VTX_BOUNDARY_EDGE_ONLY);
sdc.SetCreasingMethod(Sdc::Options::CREASE_UNIFORM);
auto* refiner = Far::TopologyRefinerFactory<Far::TopologyDescriptor>::Create(
    desc, {Sdc::SCHEME_CATMARK, sdc});
Far::TopologyRefiner::UniformOptions uniform(level);
uniform.fullTopologyInLastLevel = true;  // required by Limit()
refiner->RefineUniform(uniform);

Far::PrimvarRefinerReal<double> primvar(*refiner);  // double, not float
// Interpolate positions. When limit_surface is set, primvar.Limit() projects
// the final level.

// UVs: a second descriptor uses the UV connectivity (numVertices = uvs.size(),
// vertIndicesPerFace = face.uvs) and always VTX_BOUNDARY_EDGE_ONLY with no
// creases. Refine it with the same uniform options and interpolate/limit the
// UV values through its own PrimvarRefinerReal<double>. Faces come from the
// position refiner; face UV indices come from the parallel UV refiner.
// Emit both into PolyMesh, then the shared canonical fan triangulation builds
// Mesh/Tri/BVH.
```

Acceptance (met): the native and OpenSubdiv bakes agree on the cube and
UV-seam fixtures within the recorded tolerance, the app links statically, and
`gpu_parity` stays green on both backends.

## 7. Related open items

- Crease maps are not decoded from LXOB (`15-lxo-node-import.md` §2.2); the
  evaluator accepts `EdgeCrease`/`VertexCrease` tables today, so this is
  intake work, not a backend decision.
- `SUBD` layers are reported, not evaluated (Loop remains unsupported).
- Adaptive Catmull-Clark (feature isolation/per-face levels) and
  limit-surface *normals* are still unused; the baked triangles keep
  smooth-shaded normals.
- The per-material subdivision level, displacement LOD/filter, mixer, auto
  bump, and rest-position target are all outside this page's scope; the
  contract that keeps them separate from the cage/ceiling is
  `38-nested-displacement-levels.md`
  (`the external reference archive (spectral-subdivision-displacement)/`).
- The low-level display facets were a **shading** issue, not an evaluator
  issue: the diffuse bounce frame used geometric normals. That landed on
  2026-10-28 (`architecture/10-smooth-shading-diffuse.md` §3); OpenSubdiv was
  not needed for it. What remains is the polygonal *silhouette* at low
  subdivision levels: that is geometry, so a higher level or limit-surface
  tessellation is the next lever.
