# LXOB node import + pane render controls

Status: landed 2026-10-27; Catmull-Clark subdivision and VMAD UV seams
landed 2026-10-28, followed by the Standard Surface/RGB node slice (§3.2.1).
Owner: `tools/import_lxo.py` (translation) and `src/app/shell.mm` (the
settings pane's resolution row).
Fixture: `example1.lxo` — 66 LXOB items, a Catmull-Clark cube with a
displacement node graph.

> **Successor pipeline (2026-10-30):** this page records the landed
> fixture translation. The proposed source-IR + mapping-catalog + Tree/Source/
> Coverage path is `46-host-shader-tree-integration.md`.

> **Native graph in the app (2026-11-02):** the C++ LXO importer in
> `src/core/scene_io.cpp` now ports this page's translation into
> `core::Material::shader_graph` (items and links plus the same channel
> mapping), and `src/render/scene_bridge.cpp` emits it into the engine document.
> The MaterialX document stays the editor copy; a graph-driven Material does
> not forward `materialxDocument`, so connected values such as
> `TexScratches → Displacement.texture → Material.displacement` drive the
> plan-time displacement bake. `tests/lxo_graph_smoke.cpp` gates the fixture's
> resolved amount (0.281), zero (0.5), LOD (4096), Gaussian radius (12), UV set
> (1) and 192 baked triangles.

> **Direct geometry intake (2026-11-12):** `meshio` now reads the document's
> `LAYR`/`PNTS`/`POLS`/`VMAP`/`VMAD` block from `.lxo` directly (`load_lxo`,
> `load_lxo_cage`; design 12 §2b), so a `MeshRef.meshFile` may name the source
> scene instead of the sidecar OBJ. The full importer is still required for the
> node graph, cameras, environment, materials and the import report; this page's
> translation contract is unchanged.

## 1. Scope and honesty

The first compatibility slice translates the **renderer-relevant node graph**
from a Host `.lxo` (LXOB) document into a native tetopath `.mrx` scene. It is
deliberately narrow: a feature either has a native consumer in this slice or
is written to an import report and left untouched.

What lands:

- `cmOctaneUniversalmat` → `Material` (the material selected by the renderer
  wrapper and linked to the mesh)
- `cmOctaneMatStandardSurface` → `Material` (the free-standing Standard
  Surface graph; `baseColor → albedo`, other color inputs folded to inline
  values and preserved as inert pins — §3.2.1)
- `cmOctaneRgbSpectrum` → `TexConstant`; `cmOctaneFloat` → `FloatValue` for
  every item in the source graph, including constants not routed into a
  material channel
- `cmOctaneTransformValue` → `TransformValue`; `cmOctaneUvwProj` → `UvwProj`
- `cmOctaneTexScratches` → `TexScratches`; `cmOctaneDisplacement` →
  `Displacement`; `cmOctaneRoundEdges` → `RoundEdges` (shading-only mode;
  see §2.3 and `architecture/12`)
- supported texture → material links (`RGB.output → Material.albedo`,
  `StandardSurface.baseColor → Material.albedo`,
  `Scratches.output → Displacement.texture`,
  `Displacement.output → Material.displacement`, …)
- `camera` + its `translation` / `rotation` / `scale` items → `Camera`
- `environment` → `SkyLight`
- the document-level geometry block (`PNTS`/`POLS`/`VMAP`/`VMAD`) → a sidecar
  Wavefront `.obj` control cage beside the `.mrx` + one native `MeshRef`;
  a `PSUB` layer carries its `LAYR` refinement as
  `MeshRef.subdivisionLevel`, and `VMAD` per-corner UV overrides become
  distinct `vt` entries so seams survive subdivision (§2.2)

  The geometry layer is bound to its mesh item by `translate.match_geometry_item`
  in this order: item name == `LAYR` name, then the Spectral `oc_layerId`
  channel, then — when the scene has exactly one mesh item — that item adopts
  an **unnamed** layer. The last rule matters for scenes imported from OBJ:
  Host saves their geometry in a blank `LAYR` while the mesh item keeps its
  name (`Mesh`), so before 2026-11-25 the mesh went inert and the frame was
  sky-only. Two facts observed on both `shaderBall` saves: `oc_layerId` is
  1-based while the `LAYR` array index is 0-based, and Host does not copy the
  item name into the layer when a layer is moved between items. Several mesh
  items with a blank layer name still bind nothing — the importer translates
  one layer by contract, and guessing would be worse than reporting.
- a default `KernelSettings`
- one inert `SourceNode` placeholder per untranslated graph node, edges
  preserved (§3.5)

What does **not** land, and is reported instead of approximated:

- Catmull-Clark crease/edge-weight maps (`VMED`/`SUBV`): the standard
  Catmull-Clark boundary rule is used. The native evaluator accepts crease
  tables, but this intake path does not decode them yet. The fixture has no
  creases.
- `SUBD` polygon layers: only `PSUB` is treated as a subdivision surface; a
  `SUBD` layer stays level 0 and records a warning.
- thin film, area lights, and every node family outside the list above.
- vendor-exact texture displacement/round-edge/scratches algorithms: the
  native consumers are listed in `architecture/12`. Where the imported node is
  a documented simplification (Spectral's `Accurate` round-edges mode, the
  scratches pattern, displacement LOD/filter settings), the report records it
  under `simplifications`; it is never a silent approximation.

These untranslated nodes still appear in the graph: each becomes an inert
`SourceNode` placeholder (§3.5 below, `PortKind::kSource`/`kInert`) with its
real source edges preserved, and the editor treats placeholder inputs and
inert channels as read-only. Nothing is approximated; nothing is dropped
silently.

Consequence: the translated scene contains the material/camera/light graph,
the placeholder graph, and one renderable `MeshRef` for the fixture's cube.
The plan evaluates the six `PSUB` quads at level 2, so the cube renders with
its rounded subdivision silhouette (192 triangles) on CPU and Metal. The
fixture's scratches→displacement chain is native too, so the plan bakes the
displaced surface before tracing; round edges use the shading-only mode. Run
artifacts live under `runtime/`, which is gitignored; regenerate them with the
command in §5.

## 2. LXOB evidence

Probe-verified layout of `example1.lxo` (all offsets big-endian):

```
FORM <u32 size> LXOB
  CHNM   u32 count, then count NUL-terminated names; each name padded to an
         even record length (count = 1210 in the fixture)
  ITEM   type cstring
         header: human name cstring + padding + u16 item ordinal
         chunk run: 4-byte tag + u16 payload size + payload + even padding
```

Chunk payloads used by the translation:

| Tag | Payload |
|---|---|
| `CHAN` | `u16` CHNM index, `u16` type, value. Type `0x21` int, `0x22`/`0x02` float, `0x23`/`0x03` string, `0x00` unnamed compound (u8 subtype + u16 count + tagged records). |
| `CHNV` | name cstring, even padding, `u16` type, `u16` count, then `count` records of `u8 tag`, pad, `f32`. RGB records use tags `0x52/0x47/0x42`, XYZ uses `0x58/0x59/0x5a`. |
| `LINK` | name cstring, even padding, `u32` target item ordinal, `u32` extra. |
| `CLNK` | name cstring, padding, source cstring, padding, `u32` target ordinal, target-channel cstring. `chanLinks` + source `output` is a renderer edge. |
| `PAKG` | package cstring (`octaneMesh`, `octaneCamera`, …). |
| `VNAM` | human item name. |
| `UNIQ`, `UIDX`, `LAYR`, `GRAD`, `BBOX`, `SCHN`, `CHNS`, `ITAG` | identity/UI/legacy chunks retained for the census. |

The important correction over the previous importer is the item header and
chunk walk. The header is not five cstrings plus a `u16`; the chunk stream
starts at the first offset whose tagged chunk chain ends exactly at the item
end. Once that is fixed, all 66 items expose their channels and graph edges.

### 2.1 Document-level geometry block (outside `ITEM`)

The fixture's geometry is not in an `ITEM` chunk run; it is a run of top-level
IFF records between `CHNM` and the first `ITEM` (headers 18958–19702, payloads
18966–19702). Probe decode:

```
LAYR ×2     layer records; the second carries the name "Cube" and a
            refinement level of 2.0 (offset 24, after the parent index)
PNTS        8 × vec3 (a ±0.5 cube)
POLS        b"PSUB", then 6 × (u16 cornerCount=4 + 4 × u16 point index)
VMPA/VMAP   b"BSPL" (no data) and b"TXUV" name "Texture", 8 ×
            (u16 pointIndex, f32 u, f32 v)
VMAD        b"TXUV" "Texture" + 7 per-corner UV assignments, decoded as
            (u16 pointIndex, u16 polygonIndex, f32 u, f32 v)
PTAG        b"MATR" material tag and b"PART" part tag tables (polygon-indexed)
BBOX        min/max (-0.5..0.5)
```

So the cube is fully recoverable from the container, and intake now emits it as
a sidecar OBJ + `MeshRef`:

- `v` from `PNTS`, `vt` from the TXUV `VMAP` per-point records plus the
  `VMAD` per-corner overrides (a corner whose override differs from the
  per-point UV gets its own `vt`, preserving the seam), and `f` as
  `point/vt` pairs from the `POLS` polygons;
- `MeshRef.subdivisionLevel` from the layer's refinement level (`2` here);
  `smoothShading` defaults to true when the level is non-zero. An explicit
  `smoothShading` channel in the source still wins;
- the mesh item whose name matches the layer (`Cube`) becomes the `MeshRef`;
  the second Spectral mesh wrapper resolves to the same layer and stays inert
  so the renderer does not draw a coincident duplicate;
- `Material.output → MeshRef.material` comes from the graph, not from `PTAG`;
- `position`/`rotation`/`scale` come from the item's transform items. LXOB
  stores radians and an Euler order (`zxy` in the fixture); the native
  `MeshRef` takes degrees and its fixed order. The fixture transform is
  identity, so this is exact here and recorded for non-identity placements.

Recorded simplifications: crease/edge-weight maps (`VMED`/`SUBV`) are not
decoded, so the standard Catmull-Clark boundary rule applies even though the
native evaluator now accepts crease tables; the native plan fan-triangulates
the subdivided quads for the BVH; and `PTAG` material/part assignment is
ignored (the graph link supplies the material).
Texture displacement now runs after subdivision and decides the final surface
(§2.3, `architecture/12` §1); it is baked at plan time, so the control-cage
resolution sets the displaced silhouette.

### 2.2 Subdivision evaluation

`POLS` names the polygon type once (`PSUB` in the fixture); `SUBD` and `FACE`
are distinct values. `LAYR` carries the layer's refinement level, which is what
the source's subdivision modifier would evaluate:

- the importer reads the level from `LAYR` (fixture: `2.0`) and writes
  `MeshRef.subdivisionLevel` (integer, `0..8`); `POLS` type `PSUB` selects
  Catmull-Clark, `FACE` stays level 0, and `SUBD` stays level 0 with a
  recorded warning (Loop subdivision is not implemented);
- the sidecar OBJ keeps the n-gon cage and per-corner UVs. `load_obj_cage`
  returns a `PolyMesh`; `catmull_clark(cage, level)` replaces each level-0
  n-gon with n quads, uses the standard `(F + 2R + (n-3)P)/n` interior
  vertex and four-point interior edge rules, the `(6P + P1 + P2)/8` boundary
  rule, fixed corners, and a midpoint fallback for non-manifold edges. UVs are
  subdivided in their own topology so a seam vertex keeps one UV per side;
- the baked `Mesh` is what `build_engine_plan` hands to the existing CPU and
  Metal paths — one mesh contract, no backend-specific subdivision. The
  quads are fan-triangulated for the BVH, so the fixture's 6 quads become 192
  triangles at level 2;
- `subdivisionLevel` is validated (`0..8`) and requires a Wavefront `.obj`
  control cage; a glTF/GLB mesh with a non-zero level fails the plan with
  `only Wavefront .obj control cages can be subdivided`. Level 0 keeps the
  pre-subdivision intake path exactly;
- when the mesh item sets `oc_octaneSubd` (fixture: `0`), the importer also
  writes `MeshRef.renderSubdivision = true`. The plan then bakes at
  `max(subdivisionLevel, KernelSettings.maxSubdivisionLevel)`, which translates
  the source's render-time refinement. It is uniform Catmull-Clark, bounded by
  the native evaluator's eight levels, and the report keeps a
  `subdivision.renderTime` simplification because the reference refines
  adaptively. A missing ceiling or a ceiling above 8 fails the plan by name.

`example1.lxo` graph (ordinals):

```
57 RGB (0.2204, 0.6560, 0.00009) --albedo--> 61 Universal Material
62 Round Edges -----------------roundEdges--> 61
65 Texture Displacement --------displacement--> 61
63 Scratches --texture--> 65; 45/46 Floats --frequency/steps--> 63
58 RGB --texture--> 63; 59 Transform --transform--> 60 UVW --projection--> 63
44 renderer wrapper ('fdhf') --oc_materialnode--> 61
```

The whole chain is translated: every node above has a native consumer, and the
material resolves the displacement plus round edges. The free-standing
Standard Surface item and its ten RGB nodes are native too (§3.2.1), so the
only remaining placeholders are the coincident mesh wrapper and the area light.

### 2.3 CSV evidence for the Phase H nodes

The CSV evidence comes from
`the analysis workspace/analysis/reference-renderer-symbols.csv` (Spectral attribute strings) and
`the analysis workspace/analysis/xrefs_lx.csv` (Host bridge channel names). The importer's
mapping is:

| Source (fixture channel) | Native node/channel | Evidence and rule |
|---|---|---|
| `cmOctaneRgbSpectrum.color` | `TexConstant.value` | albedo and scratch-color links |
| `cmOctaneFloat.float` | `FloatValue.value` | first component; feeds scalar inputs |
| `cmOctaneTransformValue.rotation/rotationOrder/scale/translation` | `TransformValue` same names | Spectral exposes rotation/scale/translation; the fixture is identity with order `YXZ` |
| `cmOctaneUvwProj.uvSet` | `UvwProj.uvSet` | "Mesh UV projection"; only set 1 is native |
| `cmOctaneTexScratches.layerCount` | `TexScratches.layers` | "Layer count … scratches layered on top of each other" |
| `curvature` | `curvature` | "Curl … curvature of the scratches" |
| `rotation` | `patternRotation` | "Adjusts the scratch rotation" (degrees) |
| `steps` | `steps` | "stepwise frequency increase from one layer to the next" |
| `texture` (linked RGB) | `texture` / scratch color | "Scratch color … color of the scratches" |
| `randomSeed` | `seed` | "Random number seed" |
| `frequency` | `frequency` | horizontal/vertical frequency |
| `cmOctaneDisplacement.amount` | `Displacement.amount` | `Height` is in meters |
| `black_level` | `Displacement.zero` | "Mid level" — height that does not move |
| `displacementDirection` | `Displacement.direction` | `FollowVertexNormals`, `FollowGeometricNormal`, `FollowSmoothedNormal` accepted case-insensitively; the fixture's `Followvertexnormal` maps to the first |
| `filterType`, `filtersize`, `levelOfDetail`, `quality`, `clamp` | — | native bake samples cage vertices; recorded under `simplifications` |
| `cmOctaneRoundEdges.roundEdgesRadius` | `RoundEdges.radius` | "Edge rounding radius" |
| `roundEdgesCurvatureRoundness` | `RoundEdges.roundness` | 1 round, 0 chamfer |
| `roundEdgesMode` | `RoundEdges.mode = Shading`, `sourceMode` | source `Accurate` has no native equivalent; recorded simplification |
| `roundEdgesSampleCount`, `roundEdgesConsiderOtherObjects` | — | not implemented; not claimed |
| `cmOctaneMatStandardSurface.baseColor` (linked RGB) | `Material.albedo` | "Color of the base layer"; the one Standard Surface input with a native texture consumer |
| `specularColor` (linked RGB) | inert `specularColor` | "Specular reflection channel…"; the native `specular` scalar is not a texture input |
| `transmissionColor` (linked RGB) | inline `transmissionColor`, inert `sourceTransmissionColor` | "Transmission color tint for refraction"; folded to the inline value, edge preserved |
| `sheenColor`, `coatingColor` (linked RGB) | inline `sheenColor` / `coatDarkening`, inert `sourceSheenColor` / `coatingColor` | coating color is "tint color for light from all layers below", mapped to `coatDarkening = 1 - luminance` |
| `scattering`, `subsurfaceColor`, `radius`, `emissionColor` (linked RGB) | inert same-name pins | native Material has no subsurface/emission consumer |
| `base` (weight) | — | "Contribution of the base layer"; not applied (no native weight channel), recorded simplification |
| `dispersionMode` (`Abbenumber`) | `dispersionMode = Off` | the fixture has no Abbe/Cauchy value; recorded simplification |

Mesh and kernel subdivision are item channels, not graph nodes
(`xrefs_lx.csv:2896/2898`, `3172/3173`); there is no `cmOctane*Subdiv*` node:

| Source (fixture channel) | Native | Evidence and rule |
|---|---|---|
| `mesh.oc_loadCage` | `MeshRef.subdivisionLevel = 0` | the item asks for the control cage, so the plan loads the sidecar OBJ unsubdivided; `levelSource` records `oc_loadCage` |
| `mesh.oc_octaneSubd` | `MeshRef.renderSubdivision = true` | Spectral render-time refinement; the plan bakes at `max(LAYR level, KernelSettings.maxSubdivisionLevel)` uniformly (native cap 8) and records the adaptive-vs-uniform simplification |
| `polyRender.oc_MaxsubdLevel` | `KernelSettings.maxSubdivisionLevel` | Spectral `P_MAX_SUBD_LEVEL`; the ceiling consumed by `renderSubdivision` (accepted `0..16`, native bake bounded by 8) |

`report.geometry.subdivision` records `level`, `levelSource`, `renderSubdivision`,
`loadCage`, `renderTimeSubdivision`, and `renderSubdivision` so a fixture's two
signals are never silently collapsed into one number.

## 3. Translation tables

### 3.1 Item families

| LXOB type | Native | Notes |
|---|---|---|
| `cmOctaneUniversalmat` | `Material` | renderer-selected material; see §3.2 |
| `cmOctaneMatStandardSurface` | `Material` | free-standing material graph; see §3.2.1 |
| `cmOctaneRgbSpectrum` | `TexConstant` | every graph item, linked or not |
| `cmOctaneFloat` | `FloatValue` | every graph item; scalar texture/displacement input |
| `cmOctaneTransformValue` | `TransformValue` | scale/translation/rotation/order; identity in the fixture |
| `cmOctaneUvwProj` | `UvwProj` | `uvSet` 1 only |
| `cmOctaneTexScratches` | `TexScratches` | layered scratch field; see `architecture/12` §2 |
| `cmOctaneDisplacement` | `Displacement` | amount/zero/direction + texture; baked at plan time |
| `cmOctaneRoundEdges` | `RoundEdges` | shading-only; `Accurate` mapped and recorded |
| `camera` | `Camera` | position/rotation from its transform items |
| `environment` | `SkyLight` | environment texture/model is simplified to the native sky lobe |
| `mesh` | `MeshRef` | document-level layer geometry → sidecar OBJ control cage; the layer-named item wins, a coincident wrapper stays inert; `PSUB` layers carry native subdivision |
| `areaLight` | — | no native area light |
| `schmNode`, `shaderFolder`, `advancedMaterial`, `renderOutput`, `polyRender`, `lightMaterial`, `envMaterial`, `material.octaneRenderer`, `defaultShader`, `mask` | — | schematic/UI wrappers; no direct renderer meaning |
| `translation`, `rotation`, `scale` | — | consumed through `xfrmCore` or owned by an unsupported object |

### 3.2 Universal Material channels

| LXOB channel | Native channel | Rule |
|---|---|---|
| `metallic` / `transmission` | `model` | `Metal` when metallic ≥ 0.5; else `Specular` when transmission ≥ 0.5; else `Diffuse` |
| `albedo` (linked) | `albedo` | `RGB.output → Material.albedo`; the RGB value is also the inline fallback |
| `roughness` | `roughness` | inline |
| `specular` | `specular` | inline |
| `ior` | `ior` | inline |
| `transmission` | `transmission` | inline |
| `transmissionColor` | `transmissionColor` | inline color |
| `transmissionDepth` | `transmissionDepth` | inline scalar |
| `fake_shadows` | `fakeShadows` | inline bool |
| `diffuse` (`OrenNayarenergypreserving`) | `diffuseModel` | `OrenNayar` when the source contains `oren`, else `Lambert` |
| `dispersionMode` | `dispersionMode` | forced `Off` in this slice (no dispersion evidence in the fixture) |
| `sheen` | `sheen` | inline |
| `sheenColor` | `sheenColor` | inline color |
| `sheenRoughness` | `sheenRoughness` | inline |
| `coating` | `coat` | inline |
| `coatingRoughness` | `coatRoughness` | inline |
| `coatingIor` | `coatIor` | inline |
| — | `coatDarkening` | `0.0` (no source channel) |
| `roundEdges` (linked) | `roundEdges` | `RoundEdges.output → Material.roundEdges`; see §2.3 |
| `displacement` (linked) | `displacement` | `Displacement.output → Material.displacement`; see §2.3 |
| `bump` (linked) | `bump` | texture link; UV-tangent height map (B3) |
| `bumpHeight` | `bumpHeight` | inline signed height scale (B3) |
| `normal` (linked) | `normal` | texture link; tangent-space map (B3) |
| `coatingBump` (linked) | `coatingBump` | texture link; coat height map (B3) |
| `coatingNormal` (linked) | `coatingNormal` | texture link; coat tangent-space map (B3) |
| `filmwidth`, `filmIor`, `coatingColor` | — | reported unsupported; no native consumer |
| `transmissionType`, `metallicMode`, `sheenBrdf` | — | enums have no exact native counterpart; their scalar effects are carried by the mapped channels |

### 3.2.1 Standard Surface material

The fixture also carries `cmOctaneMatStandardSurface` (item 64). It is not
wired to the renderer's `fdhf` wrapper, so it does not replace the mesh
material; it is translated as a second native `Material` so the ten RGB nodes
of its graph become native instead of placeholders (nine are wired to the
material; item 48 has no `chanLink`). The CSV attribute descriptions in
`reference-renderer-symbols.csv` supply the channel meanings (base/baseColor,
specular/specularColor, transmission*, coating*, sheen*, emission*, and
subsurface*).

| LXOB channel | Native channel | Rule |
|---|---|---|
| `baseColor` (linked) | `albedo` | base colour input; linked RGB wins over the inline fallback |
| `base` | — | base-layer weight; the native Material has no weight channel, so it is not applied and the report records it |
| `metallic` / `transmission` | `model` | `Metal` when metallic ≥ 0.5; else `Specular` when transmission ≥ 0.5; else `Diffuse` |
| `roughness` | `roughness` | inline |
| `specular` | `specular` | inline weight |
| `ior` | `ior` | inline |
| `transmission`, `transmissionDepth`, `fake_shadows` | same native names | inline |
| `transmissionColor` (linked) | `transmissionColor` + inert `sourceTransmissionColor` | linked color folded to the inline value; edge preserved |
| `diffuseBrdf` | `diffuseModel` | `OrenNayar` when the source contains `oren`, else `Lambert` |
| `sheen`, `sheenRoughness` | `sheen`, `sheenRoughness` | inline |
| `sheenColor` (linked) | `sheenColor` + inert `sourceSheenColor` | linked color folded to the inline value; edge preserved |
| `coating`, `coatingRoughness`, `coatingIor` | `coat`, `coatRoughness`, `coatIor` | inline |
| `coatingColor` (linked) | `coatDarkening` + inert `coatingColor` | `coatDarkening = 1 - luminance(coatingColor)`; edge preserved |
| `specularColor` (linked) | inert `specularColor` | no native color texture input |
| `scattering`, `subsurfaceColor`, `radius`, `emissionColor` (linked) | inert same-name pins | no native subsurface/emission consumer |
| `bump`, `normal` (linked) | `bump`, `normal` | texture links; UV-tangent detail maps (B3) |
| `bumpHeight` | `bumpHeight` | inline signed height scale (B3) |
| `coatingBump`, `coatingNormal` (linked) | `coatingBump`, `coatingNormal` | independent coat detail slots (B3) |
| `dispersionMode` (`Abbenumber`) | `dispersionMode = Off` | no Abbe/Cauchy value in the fixture; recorded simplification |
| `thinWall`, `opacity`, `filmwidth`, `filmIor`, `emission`, `subsurface`, media/anisotropy scalars | — | no native consumer; named in the `standardSurface.inputs` simplification reason |

Inert pins are visible in the editor and read-only; the plan ignores them. The
material is not linked to a shape, so it never affects the fixture render.
The channels still without a native consumer and their proposed slices are
listed in `19-proposed-integrations.md`.

### 3.3 Camera

- `position` = the `pos` vector of the `translation` item whose `xfrmCore`
  link targets the camera.
- `target` = `position + forward * max(focusDist, 0.001)`, where `forward`
  is the camera local `-Z` after applying the `rotation` item's Euler angles
  in its recorded order (`zxy` in the fixture).
- `fov` = vertical FOV from `2 * atan(apertureY / (2 * focalLen))`, in
  degrees. `focalLength` and `filmWidth` are metres × 1000.
- `fStop` and `focusDistance` come from the camera item; `dof = 0` forces
  `fStop = 0`.

### 3.4 Environment and kernel

- `environment` → `SkyLight`: `skyColor` ← `oc_sky_color`, `groundColor` ←
  `oc_groundColor`, `intensity` ← `radiance`. The Spectral
  `TextureEnvironment/New` model is a recorded simplification to the native
  sky lobe.
- A `KernelSettings` is synthesized with `mode = PathTracer`,
  `resolution = 0x0`, `maxDepth = 2`, `spp = 0`, `giClamp = false`. LXOB has
  no kernel package in this fixture.

### 3.5 Inert SourceNode placeholders

Every untranslated node that participates in the source graph becomes a
`SourceNode` item (§1: preserved, not approximated):

- channels: `sourceType` (the LXOB family, shown as the editor label),
  `sourceRole` (`geometry` / `light` / `texture` — drives the graph column),
  `sourceOrdinal`, `active` = false, plus the source values the census keeps
  (e.g. the scratches knobs) so a future native consumer can translate them
  without re-parsing the `.lxo`.
- its document links are preserved as real edges into the placeholder's
  projected inputs, and links from a native node into an imported-only channel
  (e.g. `…RGB Color → Material.specularColor`) are preserved on inert ports
  (`PortKind::kInert`).
- the plan never evaluates `SourceNode`; `can_link`/`unlink_input` refuse
  writes into placeholder inputs and inert channels
  (`NodeLinkResult::kReadOnly`), and the node editor draws those edges
  dashed with an "import-only edge (read-only)" hint.

## 4. Import report

Every run writes `<output-basename>.import.json` beside the `.mrx`:

```json
{
  "translated": [
    {"lxoOrdinal": 61, "lxoType": "cmOctaneUniversalmat",
     "name": "Spectral Universal Material", "tetopathType": "Material",
     "channels": ["albedo", "coat", "model", "..."]}
  ],
  "consumed": [
    {"lxoOrdinal": 6, "lxoType": "translation",
     "name": "Position (Camera)", "into": "Camera"}
  ],
  "unsupported": [
    {"lxoOrdinal": 1, "lxoType": "mesh", "name": "Mesh",
     "reason": "second Spectral mesh wrapper for document layer \"Cube\"; geometry is emitted once on \"Cube\""},
    {"lxoOrdinal": 43, "lxoType": "areaLight", "name": "Area Light",
     "reason": "area lights are not implemented"}
  ],
  "warnings": [],
  "simplifications": [
    {"lxoOrdinal": 64, "feature": "standardSurface.inputs",
     "reason": "the native Material has no texture inputs for the non-albedo Standard Surface color channels; their linked RGB values are folded to inline values and the source edges are preserved as inert pins; source channels with no native consumer: coatingAnisotropy, coatingRotation, emission, filmIor, filmwidth, opacity, scatteringAnisotropy, sheenBrdf, subsurface, subsurfaceAnisotropy, thinWall"},
    {"lxoOrdinal": 64, "feature": "standardSurface.dispersion",
     "reason": "source dispersion mode 'Abbenumber' has no coefficient in the fixture; native dispersion stays off"},
    {"lxoOrdinal": 65, "feature": "displacement.sampling",
     "reason": "source filter/level-of-detail/quality attributes are not used; the native bake samples the procedural texture at the control-cage vertices"},
    {"lxoOrdinal": 63, "feature": "scratches",
     "reason": "TexScratches is tetopath's own layered-groove field; it maps the source layer count, curl, rotation, frequency, steps, seed, and scratch color, but it is not a pixel-exact transcription of the Spectral pattern"},
    {"lxoOrdinal": 62, "feature": "roundEdges.mode",
     "reason": "source mode 'Accurate' is approximated by tetopath's shading-only edge rounding; positions and silhouettes are unchanged"}
  ],
  "geometry": {
    "layer": "Cube", "layerIndex": 1, "points": 8, "polygons": 6,
    "polygonType": "PSUB", "refineLevel": 2.0, "subdivisionLevel": 2,
    "uvMap": "Texture", "vmadOverrides": 7, "obj": "imported1.obj",
    "bbox": [-0.5, -0.5, -0.5, 0.5, 0.5, 0.5],
    "subdivision": {"algorithm": "Catmull-Clark", "level": 2,
                    "levelSource": "LAYR refinement 2"},
    "simplifications": [
      "the native plan fan-triangulates the subdivided quads for the BVH",
      "crease/edge-weight maps (VMED/SUBV) are not decoded; the standard Catmull-Clark boundary rule is used",
      "PTAG material/part assignment is ignored; the graph material link supplies the material"
    ]
  },
  "summary": {
    "itemsTotal": 66, "translatedItems": 24, "consumedItems": 6,
    "nativeItems": 27, "nativeLinks": 19, "placeholderItems": 2,
    "unsupportedItems": 2, "warnings": 0, "simplifications": 5
  }
}
```

Rules:

- One entry per source ordinal; a node first reported through an unsupported
  material link is not repeated by the census.
- UI wrappers and transform plumbing are omitted from `unsupported`; their
  story is carried by the object or feature they belong to.
- `warnings` is for supported channels whose texture link has no native
  consumer (inline value used), or an accepted-but-rejected transform order —
  not for unsupported features.
- `simplifications` records a translated feature whose native implementation is
  intentionally narrower than the source. It is the explicit alternative to a
  silent approximation; the fixture has five entries: round-edges mode,
  scratches pattern, displacement sampling, and two Standard Surface mappings
  (non-albedo color inputs and dispersion).

## 5. CLI usage and expected output

```sh
python3 tools/import_lxo.py example1.lxo runtime/imported1.mrx
./build/tetopath inspect runtime/imported1.mrx
```

Expected census (two inert `SourceNode` placeholders preserved with their
edges; the translated graph plus the synthesized kernel is native):

```
runtime/imported1.mrx: 27 items, 19 links
  #1 Material 'Spectral Universal Material' (18 channels)
  #2 TexConstant 'Spectral RGB Color (12)' (1 channels)
  #3 Material 'Spectral Standard Surface Material' (26 channels)
  #4 TexConstant 'Spectral RGB Color' (1 channels)
  #5 TexConstant 'Spectral RGB Color (8)' (1 channels)
  #6 TexConstant 'Spectral RGB Color (10)' (1 channels)
  #7 TexConstant 'Spectral RGB Color (7)' (1 channels)
  #8 TexConstant 'Spectral RGB Color (5)' (1 channels)
  #9 TexConstant 'Spectral RGB Color (9)' (1 channels)
  #10 TexConstant 'Spectral RGB Color (3)' (1 channels)
  #11 TexConstant 'Spectral RGB Color (6)' (1 channels)
  #12 TexConstant 'Spectral RGB Color (4)' (1 channels)
  #13 FloatValue 'Spectral Float Value (2)' (1 channels)
  #14 FloatValue 'Spectral Float Value' (1 channels)
  #15 TexConstant 'Spectral RGB Color (2)' (1 channels)
  #16 TexConstant 'Spectral RGB Color (11)' (1 channels)
  #17 Displacement 'Spectral Texture Displacement' (3 channels)
  #18 TexScratches 'Spectral Scratches' (6 channels)
  #19 TransformValue 'Spectral Transform Value' (4 channels)
  #20 UvwProj 'Spectral Mesh UV Projection' (1 channels)
  #21 RoundEdges 'Spectral Round Edges' (4 channels)
  #22 Camera 'Camera' (7 channels)
  #23 SkyLight 'Environment' (3 channels)
  #24 MeshRef 'Cube' (6 channels)
  #25 KernelSettings 'kernelSettings' (5 channels)
  #26 SourceNode 'Mesh' (6 channels) [inert]
  #27 SourceNode 'Area Light' (6 channels) [inert]
  link Spectral RGB Color (12).output -> Spectral Universal Material.albedo
  link Spectral RGB Color.output -> Spectral Standard Surface Material.albedo
  link Spectral Float Value (2).output -> Spectral Scratches.frequency
  link Spectral Float Value.output -> Spectral Scratches.steps
  link Spectral RGB Color (11).output -> Spectral Scratches.texture
  link Spectral Transform Value.output -> Spectral Scratches.transform
  link Spectral Mesh UV Projection.output -> Spectral Scratches.projection
  link Spectral Round Edges.output -> Spectral Universal Material.roundEdges
  link Spectral Scratches.output -> Spectral Texture Displacement.texture
  link Spectral Texture Displacement.output -> Spectral Universal Material.displacement
  link Spectral Universal Material.output -> Cube.material
  link Spectral RGB Color (3).output -> Spectral Standard Surface Material.specularColor
  link Spectral RGB Color (4).output -> Spectral Standard Surface Material.sourceTransmissionColor
  link Spectral RGB Color (5).output -> Spectral Standard Surface Material.scattering
  link Spectral RGB Color (6).output -> Spectral Standard Surface Material.subsurfaceColor
  link Spectral RGB Color (7).output -> Spectral Standard Surface Material.radius
  link Spectral RGB Color (8).output -> Spectral Standard Surface Material.coatingColor
  link Spectral RGB Color (9).output -> Spectral Standard Surface Material.sourceSheenColor
  link Spectral RGB Color (10).output -> Spectral Standard Surface Material.emissionColor
```

The same run writes `runtime/imported1.obj` (8 `v`, 14 `vt`, 6 `f` — the
per-point UVs plus the 7 VMAD seam overrides); the `MeshRef.meshFile` is that
basename and `subdivisionLevel` is `2`. `inspect` is a real census verb in the
CLI (type, name, channel count, inert flags, and links), not a placeholder.

```sh
./build/tetopath render runtime/imported1.mrx --res 320x240 -o runtime/imported1.tga
```

renders the subdivided cube with the imported camera, material, and
environment. `--res` is required because the source declares no kernel
resolution. `MeshRef.meshFile` resolves as-given first, then relative to the
scene's directory, so rendering from any cwd finds the sidecar. Run artifacts
live under `runtime/` (gitignored); regenerate them with the command above.

## 6. GUI integration

### 6.1 File → Import/Export (landed 2026-10-27)

The app now installs the first real menubar: the App, **File**, and **Edit**
menus. Only implemented actions appear (`docs/design/17` records the earlier
draft removal).

- **File → Import Scene…** (`⌘O`) accepts `.lxo`, `.orbx`, or `.mrx`.
  - `.lxo` / `.orbx` run the bundled `Resources/import_lxo.py` /
    `Resources/import_orbx.py` (`build.sh` copies them from `tools/`) with
    `/usr/bin/env python3` in a child process on a background queue. The
    script path falls back to the repository's `tools/` when the app is run
    from `build/` before the Resources copy exists.
  - Output stages under
    `~/Library/Application Support/tetopath/imports/<stem>.mrx`; the `.lxo`
    report lands beside it as `<stem>.import.json`, and any document-level
    geometry lands as `<stem>.obj`. This resolves the GUI report-location
    question without writing into a possibly read-only source directory.
  - Success parses the staged `.mrx`, swaps the document
    (`parse_from_text → rebuild_index → LiveWatch::reset → pane sync → canvas
    reload → start_render("import <file>")`), and shows the report summary in
    a sheet. A scene with no `Sphere`/`Plane`/`MeshRef` item says so in the
    sheet; the supervisor still reports `scene has no renderable shapes`.
    `SupervisorConfig.base_dir` is set from the staged document, so the
    `MeshRef` finds its sidecar OBJ and the imported cube renders.
  - `.mrx` opens directly through the same document-swap path. Translation
    failures surface the Python stderr in an alert; no `.mrx` is invented.
  - **Viewport file drop** (2026-10-28, `docs/design/32` §4): dropping one
    `.mrx`/`.lxo`/`.orbx` on the render view calls the same `importURL:` path,
    so the staging, report, replace policy, and alert are identical. Multiple
    files and mesh-only files are refused with status text; the view does not
    invent a scene wrapper.
- **File → Import Shader Library…** (`⌘⇧L`) accepts `.orbx` or a library
  `.json`. The `.orbx` path runs the bundled `import_shader_library.py` with
  `-o ~/Library/Application Support/tetopath/libraries/<stem>.library.json
  --assets constant`, then loads that catalog into the Library tab. The
  contract is `26-material-library.md`; entries become scene items only when
  the user presses Add.
- **File → Export Scene…** (`⌘S`) writes the current document with
  `Scene::dump_to_text()` as a native `.mrx`, defaulting to the imported
  document's stem (or `scene.mrx`). Relative `MeshRef` sidecars that exist
  beside the source document are copied to the export directory, so a scene
  exported elsewhere still resolves its geometry. The node-pane status line
  reports the written path.

`Scene::by_id` holds raw pointers into `items`, so the swap rebuilds the
index; `start_render` bumps the display token, which drops queued callbacks
from the previous generation.

### 6.2 Render controls

- The settings pane keeps the **Render** row's resolution override. The
  earlier Play/Pause/Resume button and Auto/Metal/CPU popup were removed at
  the user's request (doc 01 §6).
- Rendering starts from the live/scene-change path and on import/export; the
  space bar still pauses and restarts. `start_render` uses
  `SupervisorBackend::kMetal` with `allow_cpu_fallback = false`, so a missing
  device or transport failure is shown as an error rather than a silent CPU
  render (docs/design/29 §0.3).

## 7. Failure modes

| Case | Behavior |
|---|---|
| Python 3 missing or script not found | The CLI import exits non-zero with the launch error; the app shows "Importer missing" (script) or the child's stderr (python). |
| LXOB parse/translation error | The CLI import exits non-zero with the importer's stderr; no `.mrx` is written. The app shows the same stderr in an alert and leaves the current document untouched. |
| Geometry sidecar cannot be written | The importer exits non-zero before writing the `.mrx`; no scene is left pointing at a missing OBJ. |
| `MeshRef` sidecar missing at render | The plan fails with the loader's reason (`mesh load: …`); there is no silent placeholder mesh. |
| Imported scene has no shapes | The supervisor reports `kFailed` with `scene has no renderable shapes`; the window title shows the failure. |
| Unsupported node/feature | Kept inert, or translated with an explicit `simplifications` entry; never silently approximated. |
| Explicit `Metal` backend without a device | Supervisor failure (no fallback), as designed in `docs/design/10-supervisor.md`. |

## 8. Gates

- `python3 tools/import_lxo.py example1.lxo runtime/imported1.mrx` reports 66
  items, 24 translated, 27 native items (2 inert placeholders), 19 links, and
  a 2-entry unsupported list with 0 warnings and 5 simplifications; it writes
  `runtime/imported1.obj` with 8 points, 14 UVs (7 of them VMAD seam
  overrides), 6 polygons, and `MeshRef.subdivisionLevel = 2`.
- `./build/tetopath inspect runtime/imported1.mrx` prints the 27-item census
  (the `MeshRef` has 6 channels) and the 19 links shown in §5.
- `./build/tetopath render runtime/imported1.mrx --res 320x240 -o …` bakes the
  cage to 192 triangles, displaces it through the native scratches field, and
  renders it on both CPU and Metal with the imported camera/light/material;
  `gpu_parity` (583 checks) stays green, including the new
  `displaced-round-edges` case (identical CPU/GPU bake and crease shading).
  Smooth shading samples the diffuse
  bounce around the interpolated normal (`architecture/10` §3), so the level-2
  cage displays without tessellation bands.
- `meshio_smoke` (136 checks) covers `load_obj_cage`, level counts
  (12/48/192 triangles), smooth normals, symmetric bounds, UV-chart
  subdivision, degenerate-face rejection, plan integration, the
  `0..8`/OBJ-only guards, and the importer end to end (native displacement
  chain, material resolution, 192-triangle bake, recorded simplification).
- `nodegraph_smoke` (248 checks) covers the placeholder/inert port rules, the
  five-input `Material` port table, the new scalar/transform/projection/
  displacement/round-edges kinds, the Standard Surface inert pins, and
  `Material.output → MeshRef.material`.
- `sh build.sh` remains green; the rest of the smoke suite is unchanged.
- Manual GUI gate: the resolution override row and the pause/restart
  shortcuts behave as doc 01 §6 describes. The Play button and backend popup
  are gone (doc 01 §6); the supervisor starts Metal-only with no CPU fallback
  (docs/design/29 §0.3).
- Manual GUI gate (2026-10-27, verified via System Events): File → Import
  Scene… on `example1.lxo` stages
  `~/Library/Application Support/tetopath/imports/example1.mrx` +
  `example1.obj` + `example1.import.json`, shows "66 source items · 24
  translated · 27 native items (2 inert placeholders) · 19 links · 0
  warnings", swaps the document, and restarts the render. File → Export Scene…
  to another directory
  writes a parseable `.mrx`, copies `example1.obj` beside it, and that export
  renders through `./build/tetopath render … --res 160x120 --cpu`.

## Open questions

- Catmull-Clark creases (`VMED`/`SUBV`): the standard boundary rule is used
  today because this intake path does not decode crease maps. The evaluator
  already supports edge/vertex creases and limit-surface projection, so a
  creased source would render rounded only until `VMED`/`SUBV` decoding lands.
- Displacement quality: the native bake is one sample per control-cage vertex.
  Adaptive tessellation would be needed before comparing fine displacement to
  the vendor renderer (doc 17 §5.7).
- `SUBD` (Loop) surfaces are detected and reported, not evaluated; a
  triangle-only source would stay at its control cage.
- UV origin: the sidecar writes source UVs unchanged and the OBJ loader
  converts bottom-left to top-left. This assumes Host's UV origin is
  bottom-left; verify against an image texture. (VMAD per-corner seams are
  now decoded, so this is the remaining UV question.)
- Area-light and environment-model parity (the native sky lobe is a
  simplification of the Spectral TextureEnvironment).
- Round edges are shading-only; accurate ray-traced rounding, convex/concave
  selection, sample count, and "consider other objects" remain open
  (`architecture/12` §3).
- Scratches are tetopath's own pattern, not a pixel-exact Spectral
  transcription; the source parameters map but the mask differs.
- Thin film, and texture transforms on families other than `TexScratches`
  (the `TransformValue` node exists, but only the scratches resolver consumes
  it today).
- ~~Where a persistent import report should live for GUI imports~~ — resolved
  2026-10-27: `~/Library/Application Support/tetopath/imports/<stem>.import.json`
  beside the staged `.mrx`; the CLI keeps writing beside its output.
