# 12 — Mesh intake (OBJ + glTF + LXOB geometry)

**Status:** implemented 2026-10-27 (Phase 2 addendum); extended with mesh
transforms and UVs for image textures (`13-image-textures.md`); Catmull-Clark
control-cage evaluation landed 2026-10-28; direct Host `.lxo` geometry intake
landed 2026-11-12.
**Sources:** `03-kernelplan.md` §meshes (flat tri/node buffers, per-mesh BVH);
`../architecture/05-render-core.md` (CPU-owned BVH reused by Metal); the
existing glTF loader in `src/core/gltf.cpp`; the Utah teapot fixture supplied
for real-geometry testing.

The renderer consumed only glTF/GLB payloads, so any other geometry had to be
converted first. This slice adds a second intake format — Wavefront OBJ — behind
one dispatch point, and proves it with a 35,634-triangle fixture that exercises
the BVH, the data passes, and the Phase 5e CLI/file stage end to end. The
follow-up adds `MeshRef` placement and per-vertex UVs so `Object` and `UV`
texture projection have real inputs; image sampling itself lives in
`13-image-textures.md`.

## 1. Dispatch

`include/tetopath/meshio.h`:

```cpp
bool load_mesh(const std::string& path, std::vector<Mesh>* out, std::string* err);
bool load_obj (const std::string& path, std::vector<Mesh>* out, std::string* err);
bool load_obj_cage(const std::string& path, std::vector<PolyMesh>* out,
                   std::string* err);
```

`load_mesh` chooses by lower-cased extension:

| Extension | Loader |
|---|---|
| `.obj` | `load_obj` (baked triangles) or `load_obj_cage` (n-gons + per-corner UVs, when subdividing) |
| `.gltf`, `.glb` | `load_gltf` (existing pass-through) |
| `.lxo` | `load_lxo` (Host LXOB document geometry) or `load_lxo_cage` (the same layers as n-gon control cages) |
| anything else | honest failure: `unsupported mesh format: …` |

`load_mesh_cage` is the subdivision-side twin: it accepts `.obj` and `.lxo`
cages and rejects already-triangulated glTF with
`unsupported control cage format: …`.

`build_engine_plan` calls `load_mesh` for `MeshRef.meshFile`; the CPU reference
and Metal device are unchanged because both already consume baked `Mesh` data.
Missing files, unsupported extensions, and malformed records fail with a
reason; there is no silent fallback to a placeholder shape.

## 2. OBJ rules

Supported and consumed:

- `v x y z` positions (an optional `w` is ignored);
- `vt u [v]` texture coordinates, stored as `(u, 1 - v)` to convert OBJ's
  bottom-left origin to tetopath's top-left UV convention (`v` defaults to 0);
- `vn x y z` per-corner shading normals, retained in `Mesh::corner_normals`
  and preferred over derived normals;
- `s <id>` smooth groups, retained per triangle in `Mesh::tri_smooth_group`
  (`s off` / `s 0` stores `-1`, a hard-shaded polygon);
- `usemtl <name>` assignments, retained as a per-triangle slot plus the unique
  `Mesh::material_names` table (the scene's resolved material still drives
  `Tri::mat`, so a MeshRef keeps one scene material);
- `f` faces with three or more vertices, fan-triangulated in file order;
- positive 1-based and negative relative position, `vt` and `vn` indices;
- the `v`, `v/vt`, `v//vn`, and `v/vt/vn` token spellings;
- `o` / `g` split the file into separate `Mesh` values; every mesh builds its
  own BVH. A `MeshRef` emits all of them with the scene's resolved material.

`mtllib`, `#MRGB`, and free-form records are accepted and ignored. Material
libraries are not parsed here; the scene graph owns materials. `vn`/`s` feed
`Mesh::build_smooth_normals`, which applies Spectral's rules: supplied normals
win, different group ids never average across an edge, and negative groups
stay hard.

Refused loudly, with the line number where applicable:

- a position, `vt` or `vn` index that is zero or outside the current range;
- a face with fewer than three vertices;
- a malformed `s` group;
- a file with no vertices or no faces;
- a position, texture-coordinate or normal record that cannot be parsed.

## 2b. LXOB document geometry (`.lxo`)

A `MeshRef.meshFile` may point at a Host `.lxo` directly; `meshio` reads the
document-level geometry block instead of requiring the Python importer's
sidecar OBJ. Node graphs, cameras, lights and materials still belong to
`tools/import_lxo.py` (`15-lxo-node-import.md`), which remains the full-scene
path.

Supported and consumed:

- the `FORM`/`LXOB` IFF container: big-endian u32 record sizes, even padding;
- `LAYR` layer headers and the `PNTS`, `POLS`, `VMAP` and `VMAD` records that
  follow them, up to the first `ITEM`;
- `FACE`, `PSUB` and `SUBD` polygon surfaces with 16/32-bit variable-length
  corner indices; the high six bits of the corner count are flags;
- `VMAP` 2D texture coordinates per point and `VMAD` per-corner overrides, so
  UV seams survive. The source's bottom-left V is flipped to the renderer's
  top-left convention, exactly like OBJ intake;
- each non-empty layer becomes one `Mesh` (fan-triangulated) or one `PolyMesh`
  cage, mirroring OBJ `o`/`g` splitting.

Accepted and ignored: `CHNM`, `ITEM` records (the node graph), `PTAG` parts,
`BBOX`, `PSUB` layer metadata and unknown records. `PTAG` material tags do not
choose a material: the scene graph's resolved material still shades the mesh.

Refused loudly:

- a payload that is not `FORM`/`LXOB`, or one that declares more bytes than the
  file holds;
- a truncated record, `PNTS` payload that is not a multiple of 12 bytes, or a
  malformed `VMAP`/`VMAD` record;
- a polygon corner outside the layer's point range, or a degenerate face;
- a document with no polygon geometry.

Cages keep n-gons and per-corner UV indices, so `MeshRef.subdivisionLevel`
evaluates `PSUB` layers through the same Catmull-Clark path as the importer's
OBJ. `load_lxo_cage` drops the UV map when any corner is missing a coordinate,
matching `load_obj_cage`.

## 3. Placement transforms

`MeshRef` reads `position`, `rotation` (degrees, scalar = Y), and `scale`
(defaults `0 0 0`, `0 0 0`, `1 1 1`). The transform is `Rz * Ry * Rx`, then
non-uniform scale, then translation — the same order as the texture transform.
A zero determinant (non-invertible scale) is a plan error.

`build_engine_plan` bakes the transform into a copy of each loaded sub-mesh
with `transform_mesh`:

- positions are transformed;
- geometric normals are recomputed from the transformed winding (the sign is
  flipped for a mirroring transform);
- UVs and material slots are carried through;
- the BVH is rebuilt.

`PlanMesh::world_to_object` stores the inverse so `Object` projection can
evaluate a world-space hit in the mesh's own space. An identity placement
keeps the original mesh path, which preserves existing parity output exactly.

glTF UVs come from `TEXCOORD_0` and are used as authored (glTF already uses a
top-left image origin). Float and normalized integer UV accessors are decoded;
missing UVs are `(0,0)`.

### 3.1 glTF material intake (P6)

`load_gltf` also reads `materials[].pbrMetallicRoughness` into
`GltfPbrMaterial` rows, in glTF index order; an unnamed row becomes
`gltf_material_<i>`. Fields use the glTF 2.0 defaults (base colour white,
metallic 1, roughness 1, `OPAQUE`, cutoff 0.5) and a `baseColorTexture` URI is
resolved against the glTF directory. The three-argument overload keeps the old
geometry-only contract and discards the values; the four-argument overload
returns the rows as well.

When a file declares `materials`, every loaded `Mesh` carries the full
`material_names` table and a per-triangle `tri_material` index. That lets the
existing per-face name → scene `Material` resolution bind a glTF material by
name; a file without `materials` leaves both tables empty, so the default image
is unchanged. `plan_material_from_gltf_pbr` (`src/core/gltf_material.cpp`) maps
one row onto the shared plan material: `model = Specular`, `specular = 0.04`,
albedo from `baseColorFactor`, `metalness`/`roughness`, an sRGB UV base-colour
image, and the constant alpha test (`MASK` → `opacity`/`opacity_threshold`;
`OPAQUE` ignores factor alpha). `BLEND`, `MASK` + base-colour texture,
`data:` images and an unknown `alphaMode` are named refusals; a refusal writes
nothing.

This is intake plus a library seam, not a glTF scene importer: loading a
`.gltf` only as geometry does not invent a scene `Material`, so it cannot move
a default render. Auto-creating scene materials from glTF stays separate work.

## 4. Subdivision control cages

`MeshRef.subdivisionLevel` (0–8, default 0) selects Catmull-Clark evaluation
at plan time:

- level 0 leaves intake unchanged;
- a non-zero level requires a Wavefront `.obj` or a Host `.lxo` control cage and
  fails the plan otherwise (`unsupported control cage format: …`);
- `smoothShading` defaults to true when the level is non-zero; an explicit
  channel still wins;
- `renderSubdivision` (default false) translates the source's render-time
  refinement switch. With it set, the bake level becomes
  `max(subdivisionLevel, KernelSettings.maxSubdivisionLevel)`; a missing
  ceiling or one above the evaluator's eight levels is a loud plan error.
  Refinement is uniform, not adaptive (`../architecture/12` §1);
- the sidecar OBJ keeps its n-gons and per-corner `vt` references.
  `load_obj_cage` shares the OBJ tokenizer with `load_obj` but returns
  `PolyMesh` / `PolyFace` (points, UVs, faces with parallel point/UV index
  lists) instead of fan-triangulating;
- `catmull_clark(cage, level)` evaluates the cage with Pixar OpenSubdiv
  (`SCHEME_CATMARK`; the in-tree evaluator is the parity oracle and the
  `TETOPATH_SUBDIV=native` path). Each level turns every n-gon into n quads;
  the result is fan-triangulated for the existing `Mesh`/`Tri`/BVH contract.
  By default the refined vertices are projected to the Catmull-Clark limit
  surface; `SubdivisionOptions::limit_surface = false` keeps the polygonal
  level-N cage. Boundary interpolation defaults to edge-only, and all three
  OpenSubdiv vertex-boundary modes are selectable;
- `PolyMesh` accepts optional edge and vertex crease tables
  (OpenSubdiv-style sharpness, including semi-sharp decay). The evaluator
  applies them to positions. UV charts are subdivided by an independent
  edge-only refiner, so a position crease does not pin or crease a UV value.
  The LXOB importer does not decode `VMED`/`SUBV` yet, so imported cages use
  the smooth/boundary rules until that intake slice lands;
- UVs are subdivided in their own topology. A seam vertex carries one UV index
  per side, so charts keep their shape across the seam. If any cage face lacks
  complete UVs, UV subdivision is skipped for the whole cage;

The baked triangles are what both backends consume, so subdivision adds no
Metal/CPU branch and no second mesh path. The LXOB importer uses this path for
`PSUB` layers (`15-lxo-node-import.md` §2.2); `FACE` stays level 0 and `SUBD`
is reported without evaluation. `smoothShading` defaults on above level 0, and
the smooth display uses the interpolated normal for both the BRDF and the
diffuse bounce frame (`../architecture/10-smooth-shading-diffuse.md` §3), so
the baked facets do not reappear as shading bands.

## 5. Fixture

`tests/utah_teapot.obj` is Cem Yuksel's 16-resolution triangle teapot
(17,834 vertices, 35,634 triangles after fan triangulation). It is kept in the
repository as the real-geometry gate: a mesh large enough that a broken BVH,
flattened-buffer offset, or data-pass resolve is visible, but small enough for
the CPU suites.

Bounds used by the gate: x ∈ [-3.0, 3.444643], y ∈ [0, 3.15], z ∈ [-2.0, 2.0].

## 6. Gate

`tests/meshio_smoke.cpp` (**136 checks**, CPU-only):

- extension dispatch: missing `.obj` and unsupported `.stl` fail with the
  documented reasons;
- a synthetic OBJ exercises quads → two triangles, negative indices,
  `v/vt/vn` tokens, and `o`/`g` splitting into two meshes with BVHs;
- OBJ UVs keep the v flip, and an out-of-range `vt` index fails;
- affine baking places/scales/rotates the triangle, the inverse round-trips a
  world point, and a transformed `MeshRef` plan carries the inverse; zero
  scale is refused;
- malformed faces and vertex-only files are refused;
- the teapot loads as one 35,634-triangle mesh with the expected bounds, a
  plausible BVH, a center-ray hit with a unit normal, and an in-range distance;
- a 48×36 CPU render with normal/depth passes has finite data, real hits, and
  background;
- the saved `build/teapot.mrx` renders through `build/tetopath` (supervisor + file
  stage) with a beauty TGA and a depth EXR;
- a cube cage exercises `load_obj_cage` (6 quads, per-corner UVs), Catmull-Clark
  counts (12/48/192 triangles at levels 0/1/2), smooth corner normals,
  symmetric bounds, UV-chart subdivision, and degenerate-face rejection;
- `subdivisionLevel` integrates with `build_engine_plan`; invalid levels and
  non-OBJ cages are refused with their documented reasons;
- the LXOB importer end to end: `example1.lxo` → `MeshRef` with level 2 and
  `smoothShading`, 6-quad cage with 14 UVs, 192-triangle bake, and a rendered
  beauty.

`gpu_parity` adds a `teapot-obj` case (beauty + all data passes) through the
same flattened BVH contract. On the 96×72, 8-spp fixture the beauty, normal,
albedo, and material outputs match exactly; depth shows the recorded
silhouette-flip residual (`mean 0.0019`, within the `0.03` limit). The
textured/transformed cube cases in `13-image-textures.md` exercise UV intake
and the inverse matrix through the same flattened buffers.

## 7. Gaps and open questions

- **No OBJ material libraries.** `usemtl` and MTL libraries are ignored;
  material assignment stays in the graph. glTF `pbrMetallicRoughness` is read
  into `GltfPbrMaterial` and can bind by name, but it does not auto-create a
  scene `Material` (§3.1).
- **Subdivision is cage-only.** glTF/GLB meshes cannot be subdivided, crease
  maps are not decoded, and `SUBD`/Loop surfaces are reported without
  evaluation.
- **One affine per `MeshRef`.** Pivots, parent hierarchies, and animated
  transforms are not modeled; the transform is a static scene channel.
- **glTF node transforms are not read.** Only the `MeshRef` placement applies;
  node hierarchy/TRS from the glTF document is still flattened away.
- **Fan triangulation only.** Concave n-gons may triangulate poorly; the
  documented contract is positions + faces, not a general polygon kernel.
- **glTF `NORMAL` feeds shading normals.** It follows the OBJ `vn` contract:
  the accessor is kept per corner as an explicit normal and wins over the
  geometric bake; a zero/degenerate vector falls back to baking. glTF node
  transforms and animations are still pass-through gaps; materials are read
  (§3.1) but do not create scene items.
- **Materials do not split a Mesh.** `usemtl` names and per-triangle slots are
  retained, but a MeshRef still resolves to one scene material.
