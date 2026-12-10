# Displacement, scratches, and round edges

Status: landed 2026-10-28 (Phase H); render-time subdivision translation
added 2026-10-28. Source evidence: the Spectral attribute strings in
`the analysis workspace/analysis/reference-renderer-symbols.csv` and the Host bridge channels in
`the analysis workspace/analysis/xrefs_lx.csv`, both catalogued in
`docs/design/15-lxo-node-import.md` §2.3.

This doc records the native surface features the LXO importer now maps onto:

- `Displacement` — texture displacement baked into a `MeshRef` at plan time.
- `TexScratches` — tetopath's own layered scratch field, used as the fixture's
  displacement texture.
- `RoundEdges` — a shading-only edge-normal rounding.
- `TransformValue` / `UvwProj` / `FloatValue` — parameter nodes consumed by the
  texture and displacement resolvers.

They are deliberately small, closed node families. The plan rejects an unknown
mode, an out-of-range parameter, or a link into a channel the node does not
implement; nothing is silently clamped away.

## 1. Texture displacement

Source evidence (`reference-renderer-symbols.csv`, Spectral texture-displacement node):

| Source label | Meaning |
|---|---|
| `Displacement texture.` | height texture input |
| `Mid level` | height that does not move; normalized to `[0, 1]` (`zero`) |
| `Height` | displacement height in meters |
| `Displacement direction` | `Follow geometric normal`, `Follow vertex normal`, `Follow smoothed normal` |
| `Level of detail` | sampling resolution of the source texture |
| `Filter type` / `Filter radius` | `Gaussian` sampling filter |

The importer reads `amount` (height), `black_level` (mid level),
`displacementDirection`, and the linked texture. It also translates the source
sampling fields (`levelOfDetail`, `filterType`, `filtersize`, `quality`,
`clamp`) and the chain's UV set (`UvwProj.uvSet`) onto the native
`Displacement` node. The bake still samples the procedural texture directly at
the final corner UV; it does not build the source's internal displacement map.
`lod` is a detail bound, and a Gaussian filter is approximated by a 3×3
weighted tap pattern in UV space with radius `filterRadius / lod`, so the
report records that the map reconstruction is approximated rather than claiming
a 4096-square map was built.

Native plan contract:

- `Material.displacement` accepts a `Displacement` node
  (`amount`, `zero`, `direction`, `texture`) or a texture with
  `Material.displacementAmount` / `displacementZero` inline.
- `direction` accepts the three source spellings case-insensitively:
  `FollowVertexNormals`, `FollowGeometricNormal`, `FollowSmoothedNormal`. The
  fixture's `Followvertexnormal` lowercases to the first. An unknown token is
  a plan error that names all three.
- `displace_mesh` samples the height at **every triangle corner with that
  corner's own UV**, then averages the heights per welded vertex. Averaging
  UVs before sampling (the pre-2026-10-28 behaviour) sampled a coordinate that
  exists on neither side of a UV seam; averaging heights keeps the seam
  watertight and matches the source's per-hit evaluation more closely.
- Direction selects the offset normal:
  - `vertex` — the loader's angle-weighted, crease-aware shading normals
    (`Tri::sn*`), welded by position;
  - `geometric` — each triangle's face normal, deliberately **not** welded
    across faces, so one corner cannot be forced onto a normal that belongs to
    several faces;
  - `smoothed` — the unweighted average of the incident face normals, welded
    by position.
- Sampling fields (`docs/design/38` §D2–D3, §D8):
  - `uvSet` on the `Displacement` node and `UvwProj.uvSet` on the chain must
    both be `1`; any other set is a plan error, never a fallback to set 1.
  - `lod` is the source's internal-map resolution bound. It accepts
    `256, 512, 1024, 2048, 4096, 8192, 16384` or `0` (direct sampling); any
    other value is a plan error. It never changes the triangle count.
  - `filter` accepts `None`/`Off` or `Gaussian`; `filterRadius` is a
    non-negative pixel radius at `lod`. A Gaussian filter is approximated by a
    3×3 separable tap pattern over the sampled height field.
  - `system` accepts `High` only. The source's legacy `Normal` system is
    image-only and is a loud plan error.
  - `mapType` accepts `Height` only; `Vector` and tangent-space maps are loud
    plan errors.
  - `clamp` clamps the sampled UV to `[0, 1]` at the map edges.
  - `Material.displacement` accepts exactly one link. Two chains are a plan
    error because displacement mixing is not implemented.
- Displacement is a `MeshRef`-only feature (analytic shapes have no baked
  vertices) and image displacement is rejected because plan images load after
  mesh construction. Both are loud plan errors, not silent no-ops.
- The displacement texture is sampled in object space before the placement
  transform, so CPU and Metal trace the same displaced triangles.
- `KernelSettings.maxSubdivisionLevel` is the source render kernel's
  `oc_MaxsubdLevel` (Spectral `P_MAX_SUBD_LEVEL`). A `MeshRef` whose source item
  asks for Spectral render-time subdivision carries `renderSubdivision = true`.
  That is the native translation of the bridge's "hand the frozen surface to
  the renderer and subdivide again there" switch. The switch has two paths:
  - **Undisplaced** — evaluate Catmull-Clark uniformly at
    `max(subdivisionLevel, maxSubdivisionLevel)`. The authored LAYR level stays
    the floor, and a ceiling above the native evaluator's limit of 8 is a loud
    plan error.
  - **Displaced** — keep Catmull-Clark at the authored level and spend the
    remaining ceiling (`maxSubdivisionLevel - subdivisionLevel`) on adaptive
    displacement split passes. This is the same split the reference makes:
    the cage keeps its authored limit surface, and the renderer adds detail
    only where the displacement map needs it.
- Adaptive displacement tessellation (`displace_mesh` +
  `DisplacementTessellation`):
  - For each triangle edge, the pass evaluates the displaced field at the
    edge midpoint and compares it with the midpoint of the two displaced
    endpoints. The edge is marked when the deviation exceeds `tolerance`.
  - Marks are keyed by the unordered pair of *base positions*, so both
    triangles touching an edge agree on the split (and a UV seam or crease
    cannot produce a T-junction). The mesh is split into 2/3/4 triangles for
    1/2/3 marked edges, preserving the parent winding.
  - `max_depth` bounds the number of passes, and `triangle_budget` rejects a
    pass whole when it would cross the ceiling, so a budget stop never leaves
    a partially refined surface. `DisplacementStats` records the before/after
    counts, the passes applied, and whether the budget or the depth cap
    stopped the refinement; `PlanMesh` carries those counters for tests and
    diagnostics.
  - The criterion is displacement-specific: it is not feature-adaptive
    Catmull-Clark (no crease isolation, no per-face level tags). Flat regions
    still keep their cage triangles, and the tolerance is in object-space
    units. The plan derives it as
    `max(0.01 * |displacement_amount|, 1e-4 * mesh_diagonal)` and caps a bake
    at 200,000 triangles, so the same scene is reproducible on both backends.
- `renderSubdivision` without an authored ceiling (`maxSubdivisionLevel = 0`)
  is a loud plan error. `KernelSettings` accepts `0..16` so an imported
  document keeps the authored value. A ceiling above 8 is an error for an
  undisplaced mesh; a displaced mesh may use it as adaptive depth because the
  passes are edge splits, not Catmull-Clark levels.
- Spectral's `P_DISPLACEMENT_MAP_TYPE` and `P_DISPLACE_REST_POSITION` are C-API
  parameters with no LXOB channel spelling in the collected evidence, so the
  importer does not invent native channels for them. The bake implements the
  heightfield map, which is the fixture's only mode.

**Why subdivision is not a node.** The source exposes subdivision as item
channels (`oc_loadCage`, `oc_octaneSubd`, `oc_MaxsubdLevel`), not as a
`cmOctane*` node, and tetopath keeps that split: the graph carries the shading
chain (texture → displacement → material), while the geometry stage is authored
on `MeshRef` (`subdivisionLevel`, `renderSubdivision`, `smoothShading`) and
`KernelSettings` (`maxSubdivisionLevel`). Putting Catmull-Clark in the shader
graph would imply it runs per shading point, which it does not — it decides
the triangles both backends trace.

## 2. TexScratches

Source evidence (`reference-renderer-symbols.csv`):

| Source label | Native field | Semantics |
|---|---|---|
| `Layer count` | `layers` | number of layered scratches, clamped `1..8` |
| `Curl` | `curvature` | curvature of each row, clamped `[0, 1]` |
| rotation attribute | `patternRotation` | orientation in degrees (scene files) |
| `Steps` | `steps` | stepwise frequency increase from one layer to the next |
| `Scratch color` | `color_a` | scratch color; the field is scratch color over black |
| `Random seed` | `seed` | pattern variation |
| `Frequency` | `frequency` | horizontal/vertical frequency of the effect |

`TexScratches` is tetopath's own field: each layer is a set of jittered,
slightly curved rows in texture space, with segment breaks along the groove
direction. The output is `scratch color * mask`, the convention the fixture's
displacement chain expects. It is not a pixel-exact transcription of the
Spectral pattern; the import report records that simplification.

Parameter inputs (`texture`, `frequency`, `steps`, `transform`, `projection`)
are real graph inputs. `texture` currently accepts a constant color
(`TexConstant`); scalar inputs accept `FloatValue` or a constant texture. A
link into any other nested texture input is a plan error.

## 3. Round edges

Source evidence (`reference-renderer-symbols.csv`):

- "Round edges" — "Smooth sharp edges during render time."
- `Rounded edges radius` is deprecated and was "rendered as shading effect".
- The modern node exposes `Edge rounding radius`, `Roundness` ("1 completely
  round and 0 a chamfer"), `Samples`, `Consider other objects`, and a mode
  (`Fast`, `Accurate`, `Accurate convex only`, `Accurate concave only`).

tetopath implements one shading-only mode. At a hit, the mesh carries the
nearest crease edge and the distance to it; inside the radius the shading
normal is blended toward the two-face bisector with a smoothstep weighted by
roundness. Positions, silhouettes, shadows, and the geometric-normal AOV do not
change.

The plan accepts only `mode = Shading` on a `RoundEdges` node. The importer maps
the fixture's `Accurate` source mode to `Shading`, preserves the source value in
`sourceMode`, and records an explicit `roundEdges.mode` simplification. The
convex/concave selection, sample count, and "consider other objects" settings
are not implemented and are not claimed.

## 4. TransformValue, UvwProj, FloatValue

- `TransformValue` carries `scale`, `translation`, `rotation` (degrees), and
  `order`. The resolver accepts XYZ only; a non-identity rotation in another
  order is a plan error. The importer records a warning so the failure is
  visible before render.
- `UvwProj` carries `uvSet`; tetopath meshes have one UV set, so only `uvSet = 1`
  is accepted.
- `FloatValue` carries `value` and feeds scalar texture/displacement inputs.
  `TexConstant` may also feed a scalar input (its red component).

All three are host-resolved into the flat `PlanTexture`/`PlanMaterial` tables;
they are not mirrored in MSL.

## 5. Limits

- Round edges are shading-only: no silhouette bevel, no accurate ray-traced
  edge sampling, no convex/concave masking.
- Displacement is still baked at plan time, not evaluated per ray hit. The
  reference (`metalIntersectDisplacement`, `_TriDisplacementData`) can resolve
  detail between baked vertices; tetopath cannot. Adaptive tessellation shrinks
  that gap but does not close it: detail below the final triangle spacing is
  lost.
- Adaptive refinement is displacement-specific. It does not isolate creases,
  assign per-face levels, or adapt to curvature without displacement; it only
  splits edges whose displaced midpoint deviates. A flat displaced region keeps
  its cage triangles. "Level of detail" is a sampling bound and the Gaussian
  filter is a post-sampling approximation, not the source's internal-map
  reconstruction; neither changes the triangle count.
- The adaptive pass is bounded by `max_depth` and a triangle budget
  (`kDisplacementTriangleBudget`, 200,000 by default in the plan). When either
  stops a pass, the result is reported as an approximation
  (`displacement_depth_limited` / `displacement_budget_limited`) rather than
  claimed as tolerance-converged.
- Uniform render-time subdivision of an undisplaced mesh cannot exceed the
  native Catmull-Clark evaluator's eight levels; raising the source ceiling
  above 8 there is a plan error. A displaced mesh may use a higher ceiling as
  adaptive depth because those passes are edge splits.
- Scratches are tetopath's pattern, not Spectral's. The report says so; the
  fixture's parameters drive it but a pixel comparison is not a gate.
- Creases, feature-adaptive Catmull-Clark, and Loop/SUBD surfaces remain
  outside this slice (`docs/design/18-subdivision-backend.md`).

## 6. Translation ledger

The source surface decomposes into geometry-stage switches, a displacement
node, and shading nodes. This is the full mapping from the collected evidence;
anything not listed is not claimed.

| Source feature (evidence) | Native translation | Fidelity |
|---|---|---|
| `LAYR` refinement / `PSUB` layer (`design/15` §2.2) | `MeshRef.subdivisionLevel` (0–8) | exact algorithm for the fixture cage |
| `oc_loadCage` (send the cage) | `MeshRef.subdivisionLevel = 0` | exact |
| `oc_octaneSubd` (subdivide again in the renderer) | `MeshRef.renderSubdivision` | level number exact; undisplaced meshes refine uniformly, displaced meshes refine adaptively against the height field |
| `oc_MaxsubdLevel` / `P_MAX_SUBD_LEVEL` | `KernelSettings.maxSubdivisionLevel`, consumed as the render-time ceiling | uniform Catmull-Clark up to level 8; displaced surfaces may spend a higher ceiling on adaptive edge splits |
| Texture displacement: `Height`, `Mid level`, `Displacement direction` | `Displacement.amount`, `.zero`, `.direction`, baked at plan time | height-field formula in object space; per-vertex rather than per-hit |
| Displacement `Level of detail`, `Filter type`, `Filter radius`, `Quality`, `Clamp` | `Displacement.lod`, `.filter`, `.filterRadius`, `.system`, `.clamp`; `PlanMesh` reports the resolved values | LOD is a bound, not a built map; Gaussian is a post-sampling approximation; `High` only, legacy `Normal` refused |
| Vertex displacement + mixer, geometry-SDF displacement | not translated; the nodes stay inert placeholders | not claimed (`design/14` Phase H later) |
| Round edges: `radius`, `Roundness` | `RoundEdges.radius`, `.roundness` | shading-only normal blend |
| Round edges: mode `Accurate`, samples, other-objects | source value preserved; one shading mode | silhouette and ray-traced rounding not claimed |
| Scratches: layer count, curl, rotation, steps, colour, seed, frequency | `TexScratches` same fields | tetopath's own field, not a pixel transcription |

The practical consequence for the node graph: the material chain
(texture → `Displacement` → `Material.displacement`) is authored as nodes,
while subdivision stays on `MeshRef`/`KernelSettings` because it decides the
traced triangles. The render-time switch now changes the bake; it does not
introduce a shader node.

The nine independent levels behind that ledger row — cage, authored refinement,
render ceiling, per-material override, adaptive flag, sampling LOD, auto bump,
mixer, rest position — are separated in
`../design/38-nested-displacement-levels.md`; the evidence is in
`the external reference archive (spectral-subdivision-displacement)/`.
