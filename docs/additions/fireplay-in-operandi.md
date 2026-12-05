# Using Fireplay output in an Operandi scene

Status: **parked** (2026-12-03). Deferred to last: an idea, no work queued.
A short feasibility answer, not a plan.

**Verdict.** Yes for *surfaces*, no for *volumes*. Operandi can hold a piece
of Fireplay today as a meshed isosurface (a static smoke or flame shell) or
as a rendered still on a card. It cannot hold the simulation itself: there is
no volume item, no VDB/OpenVDB reader, and the Cycles bridge has no volume
grid (its only volume shaders are a light's beam and a glass part's interior
scatter, both attached to meshes). A true fire volume belongs in tetopath,
which already has a dense `Volume` item; that is the route worth building.

## What Fireplay produces

Fireplay (`/Users/a/fireplay`) is a Swift/Metal Eulerian fire solver with a
clean CLI (`./.build/out/Products/Release/fireplay-cli`):

| Output | Contents | Useful here |
|---|---|---|
| `export-openvdb --out f.vdb` | sparse native OpenVDB, one `FloatGrid` per channel (`density`, `temperature`, `fuel`, `flames`, velocity) | meshing to a surface |
| `.fpv` run frames | dense `FPV1`: 36-byte header + `float16` RGBA (smoke, temperature, fuel, flames) | direct conversion to tetopath `.tpvol` (no OpenVDB needed) |
| `run --render-every N` | preview PNGs | plates, backdrops |
| `export-aov --out DIR` | PNG passes: final, emissive, scattering, ambient, key, smoke, temperature, flames, alpha, depth | mattes and glow plates |
| `export-bridge --run DIR` | `frame.json` + `.tvox` RGBA32F + majorant, for a volume path tracer | tetopath's `texture3d`/live path |

The grid is `[0,1]³`, Z-up, voxel size `1/res`. Operandi scenes are Y-up
metres, so a Fireplay point `(x, y, z)` becomes `(x, z, -y)` and one grid unit
is one metre (the candle's plume is about 45 cm tall).

## Route A — mesh the density isosurface (works today)

This is the only path that puts Fireplay *geometry* in Operandi with no new
code. It is a static surface, not a volume, but as a smoke sculpture or set
dressing it is perfectly usable.

### Steps

```sh
cd /Users/a/fireplay

# 1. simulate and write a native OpenVDB (192³, 200 steps: 20 s, 89 MB)
./.build/out/Products/Release/fireplay-cli export-openvdb \
  --out /tmp/candle.vdb --scene candle --res 192 --frames 200

# 2. mesh one channel to OBJ (the 30-line tool below; brew install openvdb tbb)
vdb2obj /tmp/candle.vdb density /tmp/candle_smoke.obj 0.01 0.5
vdb2obj /tmp/candle.vdb temperature /tmp/candle_heat.obj 0.08 0.5
```

```cpp
// vdb2obj.cpp — one OpenVDB FloatGrid to one OBJ shell for Operandi.
// usage: vdb2obj FILE GRID OUT.obj [iso=0.01] [adaptivity=0.5]
#include <openvdb/openvdb.h>
#include <openvdb/tools/VolumeToMesh.h>
#include <cstdio>
#include <cstdlib>
#include <vector>
int main(int argc, char** argv) {
  if (argc < 4) return 2;
  float iso = argc > 4 ? float(atof(argv[4])) : 0.01f;
  float adapt = argc > 5 ? float(atof(argv[5])) : 0.5f;
  openvdb::initialize();
  openvdb::io::File file(argv[1]); file.open();
  auto grid = openvdb::gridPtrCast<openvdb::FloatGrid>(file.readGrid(argv[2]));
  file.close();
  if (!grid) { fprintf(stderr, "no grid\n"); return 1; }
  std::vector<openvdb::Vec3s> P; std::vector<openvdb::Vec3I> T;
  std::vector<openvdb::Vec4I> Q;
  openvdb::tools::volumeToMesh(*grid, P, T, Q, iso, adapt, true);
  FILE* f = fopen(argv[3], "w");
  // Fireplay is Z-up; Operandi is Y-up: (x, y, z) -> (x, z, -y).
  for (auto& p : P) fprintf(f, "v %g %g %g\n", p.x(), p.z(), -p.y());
  for (auto& t : T) fprintf(f, "f %d %d %d\n", t[0]+1, t[1]+1, t[2]+1);
  for (auto& q : Q) fprintf(f, "f %d %d %d %d\n", q[0]+1, q[1]+1, q[2]+1, q[3]+1);
  fclose(f);
  return 0;
}
```

```sh
clang++ -std=c++17 -O2 \
  -I"$(brew --prefix openvdb)/include" -I"$(brew --prefix tbb)/include" \
  vdb2obj.cpp -L"$(brew --prefix openvdb)/lib" -L"$(brew --prefix tbb)/lib" \
  -lopenvdb -ltbb -o vdb2obj
```

```sh
# 3. import: File > Import, or the command/MCP path
#    scene.importReference {filename: "/tmp/candle_smoke.obj"}
#    (MCP: scene_import {"path": "/tmp/candle_smoke.obj"})
```

### What I measured

| Probe | Time | File | Shell at iso 0.01 |
|---|---|---|---|
| 64³, 60 steps | <1 s | 4.3 MB | 384 quads |
| 128³, 120 steps | 3.7 s | 27 MB | 2,508 quads |
| 192³, 200 steps | 20 s | 89 MB | 10,576 quads, 535 KB OBJ |
| 192³, adaptivity 0.5 | — | — | 2,877 vertices / 3,359 faces, 147 KB |
| 192³, adaptivity 1.0 | — | — | 2,021 vertices / 2,362 faces, 102 KB |

The import was tested through `operandi_core::interchange::import`: one mesh
item, 10,578 points, 10,576 quads (quads preserved), no import notes, bounds
`(0.422, -0.002, -0.572)` to `(0.578, 0.448, -0.415)` metres, 0.11 s. It is
one undo step, as `scene.importReference` promises.

### How to use it

- **Two shells, two materials.** Mesh `density` for the sooty body and
  `temperature` (higher iso) for the glowing core, then give the core an
  emissive node material (Emission → Material Output) and the body a dark,
  rough OpenPBR surface. The look is a lit sculpture, not gas.
- **No UVs.** `volumeToMesh` gives bare quads. Shade with 3D procedurals or
  world position, or run `uv.unwrap` / a planar projection if you need images.
- **Resolution matters.** At 64³ the shell is visibly faceted, thin wisps
  disappear and holes close. 192³ is the sweet spot for a hero prop; 256³ is
  heavier, but the cost is mostly file size and meshing (the solver took 20 s
  for 192³), not the simulation.
- **Isovalue shapes the result.** 0.01 is the outer smoke; 0.05–0.1 shrinks
  and thickens it, sometimes into separate blobs (fine — they import as one
  mesh).
- **Adaptivity trades detail for size.** 0.5 cut the 192³ mesh from 535 KB to
  147 KB in the probe. That was measured, not judged visually; check one
  render before using it for a hero asset.

### Limits

- It is a surface. There is no scattering, no shadowing inside the plume, no
  light shafts, no soft edges: smoke looks like painted stone and fire looks
  like a glowing shell.
- One frame. Operandi has no mesh-sequence or point-cache item, so an
  animated plume would be one OBJ per frame with no built-in playback.
- Every channel is a separate shell; they can interpenetrate and z-fight where
  they nearly coincide.
- The simulation is a 1 m cube, so scale it up (item transform or
  `scale.absolute`) and place it; there is no ground plane in the export.

## Route B — stills as plates (works today)

Fireplay's preview/AOV PNGs go straight into Operandi:

- **Backdrop item** (Add Item ▸ Backdrop Item, then its Image in Properties;
  MCP: `item.create {type: "backdrop"}` then `backdrop_set {image: "..."}`):
  a viewport reference picture, per view, not rendered. Good for matching a
  shot or rotoscoping a plume.
- **Emissive card.** Put the PNG on a plane with an Image Texture into an
  Emission node (or an OpenPBR material with high emission) and render it as
  a background glow or a fire matte. The alpha pass composites well.
- **AOVs for comp.** `alpha`, `depth`, `smoke`, `flames` and `emissive` are
  separate layers, so a still can be comped in an image editor and brought in
  as one card.

Limits: still images only. Scene images are single files; there is no image
sequence or movie texture, so a moving fire is out.

## Route C — a real volume (new work)

Neither side supports this pairing today:

- **Operandi** has no `Volume` item. `AddItemKind` covers mesh, camera,
  backdrop, lights, group locator and the SDF programs; there is no volume
  kind, and `interchange` reads OBJ/STL/glTF/GEO/PLY/FBX/Alembic/3MF/USD but
  not VDB.
- **Cycles bridge** (`operandi-cycles`) renders `RenderMesh` and `RenderSdf`
  lists. The only volume nodes it builds are a light's visible beam and a
  glass part's interior scatter (`Volume Scatter`/`Volume Absorption` on a
  mesh); there is no volume grid primitive and no volume shader input in
  `crates/operandi-cycles/cycles/operandi_cycles.h`.
- **Operandi → tetopath** (`crates/operandi-tetopath/src/packet.rs`) reports
  `material ...: volume beams are not supported` and has no volume payload.
- **tetopath** has the pieces: scene format v3 `Volume` item with `payload`,
  `densityField`, `temperatureField`, `flameField`, extinction, albedo,
  anisotropy, blackbody emission and `%04d` frame templates; `.tpvol` is a
  dense named-field container. It does not read OpenVDB (V1 is dense only).

The smallest honest slice, if Operandi should own scene assembly for
tetopath:

1. **Converter first, no Operandi change.** Read Fireplay `.fpv` (float16
   RGBA, axes in the volume's Z-up order — confirm the payload order in
   `FireplayVolume`/the reader) and write `.tpvol` fields `density`,
   `temperature`, `fuel`, `flames` with `voxelSize 1/res`, center sampling and
   `origin` at the centre of cell 0, `(0.5/res, 0.5/res, 0.5/res)`. About the
   size of tetopath's `tools/import_tetosim_volume.py`; it makes Fireplay
   volumes renderable in tetopath today.
2. **Volume item in core.** Item kind, saved fields (payload, field names,
   multipliers, emission), Add Item entry, Properties rows, MCP channels,
   validation, undo/save/reopen and command-contract tests. The tetopath
   `Volume` channel table is a good shape to copy.
3. **Cycles bridge.** A grid primitive plus a volume shader in the C ABI
   (an `OC_ABI_VERSION` bump), `scene_volumes` beside `scene_sdfs`, and a
   `--features cycles` test. Cycles CPU volumetrics are solid; the GPU path
   is a separate problem.
4. **Operandi → tetopath packet.** A `Volume` item and a `.tpvol` payload
   path, one volume per scene to start (tetopath's V1 rule), with the
   payload copied into the packet directory and cached by content hash.
5. **Viewport and animation.** Draw the bounds box, a low-res point/voxel
   proxy, or nothing but the box at first; then frame-number substitution and
   a payload cache for playback.

That is a feature slice of its own (new item class, file format, renderer
primitive, C ABI, packet, UI, tests), not a Fireplay adapter. It only makes
sense if Operandi is meant to be the scene front end for volumetric renders;
right now its renderer is a surface renderer.

## Where Fireplay really fits

Fireplay is the partner of **tetopath**, not Operandi. Its own Phase 08 plan
already targets a tetopath live link (`set_volume`, not `load_scene` per
frame) and a generated `.mrx`; that plan still describes the older `.tvox` +
`frame.json` bridge, while tetopath's landed `Volume` item now takes `.tpvol`.
Aligning the two (a `.fpv`→`.tpvol` writer, then per-frame payload updates)
is the short path to seeing Fireplay's fire in a path tracer.

Operandi's role around Fireplay is set dressing: an isosurface sculpture for
the smoke, a plate for the backdrop, and geometry that the fire lights.

How the apps should hand work to each other — asset-first versus
scene-first, and why the scene stays in Operandi — is in
[fireplay-operandi-tetopath-workflow.md](fireplay-operandi-tetopath-workflow.md).

## Recommendation

1. For a scene this week: use Route A — mesh `density` and `temperature` at
   128–192³, import both quads, put an emissive core material on the heat
   shell. Treat the result as a smoke sculpture, not a simulation.
2. Do not start a volume item in Operandi just to show Fireplay. The tetopath
   converter is a fraction of the work and gives the real look.
3. If Operandi is to become the assembly tool for tetopath volumes, scope it
   as the five-step slice above and build it behind the existing SDF-item
   pattern (item kind, channels, packet, tests, Properties tab).

The scene model for a Volume item and for flame emitters (renderer-side and
baked in Fireplay) is sketched in
[volume-and-flame-emitter.md](volume-and-flame-emitter.md).

## Files checked

- `crates/operandi-core/src/item_list.rs` — the Add Item kinds (no volume).
- `crates/operandi-core/src/interchange/mod.rs` — import formats (no VDB).
- `crates/operandi-cycles/src/lib.rs` — `RenderMesh`, `RenderSdf`,
  `light_volumes`; no grid primitive.
- `crates/operandi-tetopath/src/packet.rs` — volume beams refused.
- `development/tetopath/src/include/tetopath/volume.h` and
  `docs/design/69-tetosim-volume-overhaul.md` — `.tpvol` and the `Volume`
  item.
- `/Users/a/fireplay/docs/VDB.md`, `docs/BRIDGE.md`,
  `docs/plans/PHASE_08_TETOPATH_LIVE.md`, `Sources/FireplayCore/
  FireplayVolume.swift` — Fireplay's exports and layouts.
