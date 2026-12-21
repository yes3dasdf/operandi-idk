# tetopath — project plan

Status: active
Updated: 2026-11-01
Repository: local (no remote yet)

## North star

Build **tetopath**: a standalone macOS renderer `.app` — clean-room reimplementation
of an Spectral-style render engine — in **C++ with Metal compute**, mirroring the
*architecture, accuracy, and refinement* of the commercial product rather than its code.

> tetopath renders a scene progressively on the GPU through a node graph
> (materials, cameras, textures, post), exposes Spectral-grade kernel controls,
> and writes frames/AOVs — as its own standalone application, no host
> plugin required.

Everything above the line is ours. Below the line, the prior workspace
(``) is a *spec source*: its `docs/spectral-map/` blueprint
documents how the reference product's architecture works (item packages, API
bridge, kernel slots, post/lens stack, node surface, texture evaluators). We
translate that blueprint into a standalone app of our own design. We do not
copy its code, carved kernels, decompiled text, or shipped assets.

## Goals

| # | Goal | Success looks like |
|---:|---|---|
| G1 | Standalone app shell | `tetopath.app` launches, opens a scene file, shows a window |
| G2 | Architecture parity | Each `docs/architecture/` section maps 1:1 to an implemented subsystem |
| G3 | Metal render core | Progressive path-traced render on Metal compute, CPU reference fallback |
| G4 | Node graph | Material/camera/texture/post graph with serialized scene format |
| G5 | Kernel controls | Kernel settings surface (sampling, depth, GI, post) mirrors the documented knob ledger |
| G6 | AOVs + output | Multi-pass output, EXR/PNG writing, post stack (NR/CA/flare/tonemap) |
| G7 | Clean-room audit trail | Every behavioral claim cites its observation source |
| G8 | Reproducible docs | One command rebuilds the doc set; facts are versioned |

## Non-goals

- A Host/Blender/bake-the-fly edition — the interface is a command-line
  renderer with an optional graphical window.
- Cross-platform GPU for v1 (Metal first; abstraction seam reserved).
- Reconstructing the vendor's UI artwork or icon set.

## Clean-room policy

1. **Spec before code.** A subsystem can only be greenlit once its
   `docs/architecture/NN-*.md` exists.
2. **Facts cite sources.** External observation notes record behavior with the
   version and place it was observed; implementation code never embeds
   recovered data.
3. **Translation, not transcription.** We read the guide docs, then design
   from them in our own vocabulary (`tetopath` namespaces, `m_` file prefixes);
   no `oc_`/`chimera`/`chi_*` identifiers ship in our code.
4. **No carved assets.** `the reference kernel archive` kernels, API files, and vendor resource
   files stay outside this repo.
5. **Public interfaces only at runtime.** tetopath talks to user scenes, not to
   the vendor's libraries.
6. **Static analysis is structural evidence only.** Reports and CSVs from
   `<analysis-workspace>/decomp` may be cited for counts, roles, and vocabulary.
   Decompiled bodies, disassembly, kernel bytes, archive hashes, and vendor
   identifier tables never enter `src/` or `docs/`.

## Phases

### Phase 0 — Docs foundation

**State:** in progress (2026-10-27).

- [x] Repo + README + PROJECT.md
- [x] Docs tree (`docs/architecture/`, `docs/design/`)
- [x] Decision log table (this file)
- [x] `docs/architecture/01-standalone-shell.md` — app model (AppKit seam,
      render supervisor, live fingerprint pass, progressive view) from the
      spectral-map live-render/viewport decode (doc 14)
- [x] `docs/architecture/02-scene-and-graph.md` — scene model + node graph:
      "every feature is an item", linked-wins evaluation, synthetic output,
      string-enum subtypes (docs 01/02/12)
- [x] `docs/architecture/03-kernel-controls.md` — two-stack rule: kernel
      knobs vs post layers; tetopath channel table (from doc 08)
- [x] `docs/architecture/04-post-lens.md` — post layer stack, display
      transform enum, thin-lens gates, dispersion modes (docs 04/06/07/09/15)
- [x] `docs/architecture/05-render-core.md` — family/slot lesson, contract-
      first GPU work, CPU reference path, light-transport loop (docs 03/05)
- [x] `docs/architecture/06-texture-evals.md` — integer kind dispatch, PCG
      hash parity core, honesty contract (doc 17)
- [x] `docs/design/00-format.md` — tetopath native scene v1 (deterministic
      `.mrx` container + scene.json + hashed payloads)
- [x] Observation provenance index (`the external observation archive (00-provenance.md)`): subject
      identity + subsystem→guide-doc map

Exit criterion: a newcomer can read the architecture docs and build the first
subsystem without opening the guide workspace again.

### Phase 1 — App shell + scene intake

**State:** landed 2026-10-27 (demo-costate scope; mesh pipeline is Phase 2).

- [x] Build: `build.sh` (clang++ no deps) → `build/tetopath` CLI + `build/tetopath.app`
- [x] App shell: AppKit seam (`src/app/shell.mm` — window, RenderView blit,
      background render → main-thread blit), launched and live-verified via
      System Events (window "tetopath" 900×560)
- [x] Headless CLI: `tetopath render <scene.mrx> -o out.tga [--spp N] [--res WxH]`,
      `tetopath demo`
- [x] Native format v1 reader/writer (`src/core/scene.cpp`): typed channels,
      links, deterministic dump; `tests/roundtrip_smoke` (10 checks)
- [x] Self-contained JSON parser/writer (`src/core/json.cpp`) — shortest-form
      emitter for reproducible scenes
- [x] Reference importers (`tools/import_lxo.py`, `tools/import_orbx.py`):
  - `example1.lxo` — LXOB chunk walk verified (CHNM/LAYR/PNTS/POLS/BBOX/
    VMAP/VMAD/PTAG/ITEM/ENVL/ACTN/AANI), 66 items read; CHNM name table
    decoded, so every item exposes its channels and links. The renderer graph
    plus the free-standing Standard Surface graph translate to 24 native
    items; only the duplicate mesh wrapper and the area light stay inert
    placeholders (doc 15 §3.2.1, doc 17 §5.8).
  - `example2.orbx` — OCS2 XML carved from the 36 MB container (contiguous
    plain text near file end), full graph translated: 1,270 nodes → 299
    translated nodes / 279 pin links (pin>child>attr nesting; attr types
    1 int / 2 float / 3 string / 8 vec3); binary geometry pass-through
- [x] Demo scene renderer (exit criterion): analytic sphere + plane,
      thin-lens camera (pinhole fStop=0), sun Lambert + GGX lobe, sky
      ambient, PCG-of-3-hash jitter, TGA writer; `tests/render_smoke` 13
      checks; `build/beauty.tga` pixel sweep verified live
- [x] Importer → renderer bridge (mesh payload → triangle buffers + BVH) landed
      in Phase 2 for glTF/GLB and OBJ; object transforms + UVs remain
      (`docs/design/12-mesh-intake.md`)

### Phase 2 — Metal render core

**State:** landed 2026-10-27 (analytic + mesh/BVH parity; progressive app view).

- [x] Metal device/queue harness + CPU reference path for parity gates
- [x] Camera rays (thin-lens: focal length, focus distance, f-stop)
- [x] Path trace: diffuse/GGX BSDF up to documented depth budget (2 bounces,
      matching the Phase 1 reference)
- [x] Mesh/BVH GPU path: per-mesh CPU BVH flattened into global
      `TriGeom`/`TriShade`/node buffers in leaf order (OV1), with a retained
      primitive acceleration structure for hardware traversal and the software
      BVH as the oracle
- [x] Progressive accumulation (one sample per pass, host callback per pass)
- [x] CPU/GPU parity smoke test (hash-thresholded): `tests/gpu_parity.cpp`,
      demo + cube/BVH + shadow-cast scenes, progressive-vs-one-shot
- [x] Mesh intake dispatch (glTF/GLB + Wavefront OBJ) behind one loader, with
      the Utah teapot real-geometry fixture through intake, CPU/CLI, and a
      Metal/CPU parity case (`docs/design/12-mesh-intake.md`,
      `tests/meshio_smoke` 111 checks; `tests/gpu_parity` now 564 checks)
- [x] CLI backend selection: Metal-only; `--cpu` is the hidden test oracle
      (`tetopath gpu`; `--gpu` is rejected). Superseded the 2026-10-27
      Metal-default-with-fallback rule on 2026-10-28
- [x] App view: worker-thread progressive Metal render, per-pass publish
- [x] Full-visibility sun shadows across spheres/planes/meshes, with the
      light-travel convention documented and shadow gates for sphere + mesh
- [x] TGA rows marked top-left (the writer emits top-down) and the Phase 1
      sun-intensity fudge factor removed, so `intensity` is a linear multiplier
- [x] Film exposure controls (landed in Phase 4 with the kernel settings
      surface: exposure/display/dither + host post stack)
- [x] Adaptive sampling / variance gate (landed in Phase 4c; see Phase 4)

Exit criterion: progressive interactive render of a test scene in-window.

### Phase 3 — Node graph + materials

**State:** landed 2026-10-27 (material slots + texture evaluator seam;
constant/checker/noise textures and scalar channels; image/UV textures deferred
to the importer).

- [x] Graph model (nodes, pins, links) implemented from our own design doc:
      items are nodes, channels are pins, `output` links are linked-wins
- [x] Material nodes: diffuse/metal/specular spectrum set (`Material.model`)
- [x] Texture nodes incl. projections/transforms and the evaluator seam:
      `TexConstant`, `TexChecker`, `TexNoise` (value/fBm), object-space
      transform + honesty gate
- [x] Node-linked wins-over-channel override machine (doc 12 pattern):
      `Material.output → shape.material`, `TexChecker.output → Material.albedo`
- [x] Scalar texture channels: `roughness` and `specular` accept any supported
      texture; evaluated per hit on both backends
- [x] Material + deduped texture tables on the Metal kernel + CPU mirror
      (`Material` binding 8, `Texture` binding 9), parity-gated
- [x] Image/UV textures landed with `TexImage`, mesh UVs, and baked mesh
      transforms (`docs/design/13-image-textures.md`); they ride the same
      evaluator seam as the procedural textures

### Phase 4 — Kernel controls + AOVs + post

**State:** landed 2026-10-27 (Phase 4c) — kernel settings, post stack, ACES
display, the `KernelSettings.mode` gate, the Phase 4b AOV slice, and adaptive
sampling landed. AOV and adaptive contracts/parity gates are recorded in
`docs/design/06-aov-pass-plan.md`, `docs/design/08-adaptive-sampling.md`, and
`docs/design/07-parity-roadmap.md`; per-pass sample budgets remain reserved.

- [x] Kernel settings surface (sampling/depth/GI clamp/exposure/display)
- [x] `KernelSettings.mode` channel (`PathTracing` spellings accepted; reserved
      modes fail loudly)
- [x] Kernel archive + render-pass observation notes
      (`the external observation archive (01-kernel-archive.md)`,
      `02-render-passes.md`, `03-kernel-contract.md`) and AOV design
      (`docs/architecture/07-render-passes.md`,
      `docs/design/06-aov-pass-plan.md`)
- [x] AOV system (beauty/normal/depth/material ID/albedo), fused into
      `render_sample`, CPU/GPU parity-gated
- [x] Float output (minimal scanline EXR) + CLI `--aovs`/`--aov-dir`; `.tga`
      beauty stays display-referred, `.exr` beauty is raw linear HDR
- [ ] Per-pass sample budgets / `render_info` split (reserved until measured)
- [x] Adaptive sampling / variance gate: per-pixel luminance standard-error
      stop rule, shared CPU/GPU count map, per-pixel AOV resolve
      (`docs/design/08-adaptive-sampling.md`)
- [x] Post stack order NR → CA → flare → tonemap → dither (fixed stack;
      hot-pixel and clamp layers included)
- [x] ACES-family tonemap as our own math (Narkowicz public fit)

### Phase 5 — Live view + editor UI

**State:** Phase 5a live pass, 5b supervisor, 5c kernel-settings form, 5d node
editor, 5e CLI-on-supervisor, 5f LXOB node import + pane render controls, 5g
File → Import/Export, 5h LXOB geometry intake, and the displacement/scratches/
round-edges, Standard Surface node slices, the B3 bump/normal material slice,
and the imported material library landed 2026-10-28. The full draft menubar
stays out: the File menu carries only implemented actions (Import Scene…,
Import Shader Library…, Export Scene…), and the pane keeps the resolution row
but no Play/backend controls (the supervisor always starts Metal-only; the CPU
transport is the hidden oracle). Next: general node creation/undo and the
remaining imported-channel
slices (emission is next) —
`docs/design/19-proposed-integrations.md`; `docs/design/17-lxo-node-
integration.md` tracks the translation.

- [x] Live fingerprint pass (scene diff → restart), per doc 14 pattern:
      deterministic document fold + diff (`src/core/live.cpp`), 100 ms app
      timer, cooperative cancel + generation guard, keyboard demo surface
      (`docs/design/09-live-pass.md`, `tests/live_smoke` 50 checks)
- [x] Render supervisor extraction (`src/core/supervisor.cpp`): portable
      start/restart/pause/resume/stop, backend selection, post publishing, and
      status callbacks moved out of `shell.mm`; shared `RenderControl`
      checkpoint gate in both transports
      (`docs/design/10-supervisor.md`, `tests/supervisor_smoke` now 67 checks
      with the Phase 5e result handoff)
- [x] Kernel-settings form (`src/core/settings.cpp` + the 280 pt AppKit pane):
      compiled knob catalog, portable `KernelForm` read/write/clamp/link/reset
      model, Transport/Sampling/GI/Film rows, checkbox/stepper/slider/field/
      pop-up controls, read-only mode, live-fingerprint restart, one-pass
      reset (`docs/design/01-ui.md`, `tests/settings_smoke` 164 checks;
      app pane verified live via the accessibility tree)
- [x] Node-editor pane (`src/core/nodegraph.cpp` + the AppKit canvas):
      deterministic family-column layout over the document, closed port table
      (texture → material channels, material → shape), link/replace/unlink with
      validation before mutation, status line, Esc/Delete/Option-click, live
      restart from the same fingerprint path
      (`docs/design/02-node-editor.md`, `tests/nodegraph_smoke` 206 checks;
      canvas verified live via accessibility tree + coordinate clicks)
- [x] CLI on the supervisor + portable file stage (`src/core/outstage.cpp`):
      final linear frame + requested AOV buffers through a result callback,
      display/EXR beauty policy and data-pass writing in one module, fallback
      warning in the status, synchronous file writes on the worker
      (`docs/design/11-cli-output.md`; `tests/supervisor_smoke` 67 checks,
      `tests/outstage_smoke` 45 checks; CLI output byte-identical to the
      pre-slice binary on CPU TGA/EXR + all data passes)
- [x] LXOB node import + pane render controls (`docs/design/15-lxo-node-import.md`):
      corrected LXOB item/header/CHNM/chunk parsing (66 items), Universal
      Material → `Material`, RGB/Float → `TexConstant`, albedo link, camera
      from its transform items, environment → `SkyLight`, and an
      `.import.json` report for every unsupported node; the headless import
      path (`python3 tools/import_lxo.py`, `tetopath inspect` census) and the
      scene-resolution override in the settings pane. The Play/Pause/Resume
      button and Auto/Metal/CPU popup were removed on 2026-10-28 (the
      supervisor always starts Metal-only; the CPU transport is the oracle).
- [x] LXOB geometry intake (`docs/design/15-lxo-node-import.md` §2.1):
      document-level `LAYR`/`PNTS`/`POLS`/`VMAP`/`VMAD`/`PTAG`/`BBOX` parsed
      outside the `ITEM` records, emitted as a sidecar Wavefront OBJ control
      cage + native `MeshRef` with `Material.output → MeshRef.material`; the
      layer-named mesh item wins and a coincident wrapper stays inert.
      `example1.lxo` first imported as 27 native items / 19 links (5
      translated, 21 inert placeholders, 0 warnings) and renders the cube on
      CPU and Metal; the later node slices take that to 24 translated / 2
      inert (doc 17 §5.8).
      `SupervisorConfig.base_dir` resolves the sidecar from any cwd; Export
      Scene… copies relative mesh sidecars. Recorded simplifications: graph
      material instead of `PTAG`; no crease maps.
- [x] Catmull-Clark subdivision (`docs/design/12-mesh-intake.md` §4,
      `docs/design/15-lxo-node-import.md` §2.2): `PSUB` layers carry the
      `LAYR` refinement as `MeshRef.subdivisionLevel` (0–8), and the plan
      bakes the cage to the shared triangle/BVH path. `load_obj_cage` keeps
      n-gons and `VMAD` per-corner UV seams; `smoothShading` defaults on above
      level 0. Fixture: 6 quads → 192 triangles at level 2; the imported
      subdivided cube is bit-identical on CPU and Metal. Non-OBJ cages and
      levels outside 0–8 are refused; `SUBD` is reported without evaluation.
      Render-time refinement is translated too: `oc_octaneSubd` emits
      `MeshRef.renderSubdivision`, and the plan bakes at
      `max(subdivisionLevel, KernelSettings.maxSubdivisionLevel)` (uniform,
      native limit 8). A missing ceiling or one above 8 is a loud plan error.
      The evaluator is Pixar OpenSubdiv 3.8 since 2026-10-28: `subdiv.cpp` is
      the runtime path, `subdiv_native.cpp` is the parity oracle and the
      `TETOPATH_SUBDIV=native` opt-out, and `meshio_smoke` pins the two to
      `1e-9` on the cube (levels 1–2) and the UV quad. The 2026-11-02 upgrade
      added edge/vertex creases (uniform semi-sharp decay), crease-table
      sanitation (duplicates collapse to the strongest value, non-existent
      edges and non-finite/inactive values are ignored), all three
      vertex-boundary modes, and limit-surface projection by default. UV
      charts now refine on their own edge-only topology, so position creases
      and the position boundary mode do not pin or crease chart corners; the
      parity gate covers both the projected and unprojected paths
      (`docs/design/18-subdivision-backend.md` §2.2).
- [x] File menu import/export (`docs/design/15-lxo-node-import.md` §6.1):
      Import Scene… (`⌘O`) runs the bundled `tools/import_lxo.py` /
      `import_orbx.py` from `Resources/` in a background `NSTask`, stages under
      `~/Library/Application Support/tetopath/imports/`, parses/swaps the
      document (`parse_from_text → rebuild_index → LiveWatch::reset → pane
      sync → canvas reload → start_render`), and shows the `.import.json`
      summary; `.mrx` opens directly. Export Scene… (`⌘S`) writes the current
      document with `Scene::dump_to_text()` and copies relative mesh sidecars.
      App/File/Edit menus install at launch; only implemented actions appear.
      Verified live via System Events against `example1.lxo` (import +
      Metal render) and an export to another directory (parseable `.mrx` +
      copied sidecar OBJ that renders).

### Phase B2a — smooth shading + Oren-Nayar diffuse

**State:** landed 2026-10-27 (on top of the B1a transmission and B1b
dispersion transports).

- [x] `docs/architecture/10-smooth-shading-diffuse.md` gates the slice
- [x] Per-corner smooth shading normals: angle-weighted welded vertex
      normals inside `build_bvh()` (baked transforms re-derive for free);
      interpolated at hit time (`MeshHit`/`Hit` shading-normal field)
- [x] Terminator policy: shading normal for BRDF evaluation; ray
      construction and the visibility gate stay geometric; the diffuse bounce
      hemisphere follows the shading normal on smooth meshes (2026-10-28), so
      sky/indirect shading follows the limit surface instead of the facets
- [x] `Material.diffuseModel` enum (Lambert | OrenNayar, inline-only) +
      `MeshRef.smoothShading` bool; LSL `Material.media.w` enum
- [x] Buffers: `Tri` +3 corner normals (MSL 96 -> 144 bytes), `MeshRef.pad0`
      = flag; parity-gated on Metal + CPU
- [x] Gates: `material_smoke` (parse/unknown fails/dedupe/roughness-0
      bit-identity/delta), `meshio_smoke` (unit + welded + mirrored corner
      checks), `gpu_parity` (`cube-smooth` + `oren-nayar` cases, now 564
      checks, including a sun-off sky/indirect smooth delta)

### Phase B2b — sheen + coat layers

**State:** landed 2026-10-27 (on top of B1a/B1b/B2a).

- [x] `docs/architecture/11-sheen-coat.md` gates the slice
- [x] Inline-only `Material` channels: `sheen`/`sheenColor`/
      `sheenRoughness`, `coat`/`coatRoughness`/`coatIor`/`coatDarkening`;
      links into any of them fail the plan
- [x] One tetopath-own bounded grazing sheen lobe (roughness moves the exponent
      `5..1`); the observed separate fuzz layer is a recorded simplification
- [x] Dielectric GGX coat lobe with its own roughness/IOR and a linear
      `coatDarkening` attenuation of every layer under it
- [x] Both lobes are direct-sun terms like the existing GGX lobe; no new RNG
      draw, no bounce-direction change, defaults (`sheen = coat = 0`) stay
      bit-identical
- [x] Buffers: `Material` +2 `float4` (sheen, coat), sheen roughness packs
      into `dispersion.w`; layout 96 -> 128 bytes, parity-gated
- [x] Gates: `material_smoke` 174 checks (parse/clamp/refusal/dedupe/
      identity/deltas), `gpu_parity` 564 checks (`sheen`, `coat`,
      `coat-darkening` cases plus per-layer deltas)

### Phase B3 — bump/normal maps

**State:** landed 2026-10-28 (on top of B1a/B1b/B2a/B2b).

- [x] `docs/architecture/13-bump-normal-maps.md` gates the slice
- [x] `PlanMaterial` detail slots: `bump`/`bumpHeight`, `normal`/`normalScale`,
      `coatingBump`/`coatingBumpHeight`, `coatingNormal`/`coatingNormalScale`
- [x] UV tangent frame from the hit triangle's derivatives; analytic shapes
      and UV-less meshes keep the geometric normal; non-constant maps must use
      UV projection and detail textures sample linearly
- [x] Central-difference height gradient, tangent-space normal decode, and the
      flat/absent-map early-out that stays bit-identical to pre-B3 output
- [x] Coat maps perturb relative to the base normal and drive their own GGX
      terms; an unperturbed coat keeps the shared half-vector path
- [x] Buffers: `Material` +1 `float4` (`detail`) + four texture indices
      (144 -> 176 bytes); contract header, MSL assert, and `entries.json`
      agree
- [x] Importer: `bump`/`normal`/`coatingBump`/`coatingNormal` are native links
      on Universal and Standard Surface materials; `bumpHeight` is inline
- [x] Gates: `material_smoke` 226 checks, `nodegraph_smoke` 248,
      `gpu_parity` 672 (`detail-maps`, `detail-maps-base-only`),
      `meshio_smoke` 136

### Phase L1 — Imported material library

**State:** landed 2026-10-28 (on top of B1–B3).

- [x] `tools/import_shader_library.py` extracts every standalone graph that
      owns a `Material out` node and translates it to tetopath items, colours,
      noise/turbulence, gradients, multiply/mix/invert, bump/normal links, and
      the material root (`docs/design/26-material-library.md`)
- [x] `library/example2.json`: 22 entries, 91 approximations, 1 unsupported
      channel, 21 unresolved embedded-image paths, asset mode `constant`
- [x] Strict library reader and deterministic writer
      (`include/tetopath/library.h`, `src/core/library.cpp`): format/version,
      unique ids, a `Material` root, typed channels, internal links, report
      preservation, and a merge keyed by entry id
- [x] Atomic scene instancing with fresh ids, unique material names, and
      `libraryEntry`/`librarySource` provenance channels
- [x] File → Import Shader Library… (`⌘⇧L`) translates an `.orbx` through the
      bundled Python script (or opens a library `.json`) and selects the
      Library tab; rows show model/item/report counts and Add / Added
- [x] `tetopath library <file.json>` census and
      `--add <scene.mrx> -o <out.mrx>` batch append
- [x] Importer detail maps default to UV and fold an explicit XYZ/object
      projection to UV with a report row (B3 has no object-space detail path)
- [x] Gates: `library_smoke` 348 checks; `build.sh --test` runs it with the
      shader gates. The app tab is a manual gate.

### Phase V1 — 3D viewport navigation

**State:** landed 2026-10-28 (on top of the render camera and live view).

- [x] Portable input map + camera session (`include/tetopath/viewport.h`,
      `src/core/viewport.cpp`): exact ⌥-based macOS bindings, click-vs-drag,
      configurable and persisted preferences (`docs/design/27`)
- [x] True virtual trackball (arcball) with quaternion rotation, roll, fixed
      pivot, sensitivity, optional trackball inertia, ⌥RMB release momentum,
      and optional post-drag horizon lock; no forced upright horizon during a
      trackball drag
- [x] Pivot rules (explicit → selection bounds → stable target), G centre,
      selection-centred framing, cursor-centred dolly, pan parallel to the
      image plane, min/max distance, inverted zoom, perspective/ortho toggle,
      standard views, continuous spin
- [x] Renderer handoff through `CameraOverride` with preview/refine restarts;
      navigation never edits the document, Apply view is the only write path
- [x] AppKit seam: live XYZ gizmo, pivot ring, clickable Orbit/Pan/Zoom tool
      palette plus frame/selection/projection/reset/apply/spin/standard views,
      Navigation Preferences window, trackpad pan + pinch zoom
- [x] Gates: `viewport_smoke` 154 checks; `shell.mm` compiles in the normal
      `build.sh` app target

### Phase M1 — Modeling tools

**State:** landed 2026-10-28 (on top of viewport navigation; navigation
bindings unchanged).

- [x] Strict surface focus and a pivot stored separately from object transforms
      (`include/tetopath/viewport.h`, `src/core/viewport.cpp`); a miss leaves
      the pivot and camera untouched
- [x] Separate Set Pivot, Focus Selection, Frame Selection, Frame All, Move
      Closer, Align View to Surface, and Reset Pivot commands
- [x] Component selection over the baked contract: welded vertices, unique
      shared triangle edges, baked triangle faces; no fake polygon mode
- [x] W/E/R move/rotate/scale with visible XYZ gizmos, numeric HUD, Escape
      cancel, Return/release confirm, and configurable snap targets
- [x] Shift is transient snapping during transforms; snapped values drive the
      channel writes (15° and 0.1 defaults)
- [x] Modeling snapshot history routed through Edit ▸ Undo/Redo beside the
      lighting history; cancel restores the original transform
- [x] Modeling toolbar strip, menu, preferences window, and
      `Application Support/tetopath/modeling.json` persistence
- [x] Gates: `modeling_smoke` 124 checks; `viewport_smoke` still 154;
      `build.sh --test` runs both (`docs/design/31-modeling-tools.md`)

### Phase ST1 — Host Shader Tree integration (proposed)

**State:** proposed 2026-10-30; P0 (evidence inventory) written. Path and
gates live in `docs/design/46-host-shader-tree-integration.md`; the distilled
evidence is in `the external host shader-tree inventory/`.

The source tree is a layer stack (groups, layers, masks, blend/opacity, effect
assignment, shared-vs-local scope) while tetopath is a flat item/link graph.
The path keeps the native scene as the single document and adds a source IR, a
data-driven mapping catalog, and synchronized Tree/Graph/Source/Coverage views.

- [x] P0 — evidence: role/support/slice inventory of the 57-row Host 17.1
      Shader Tree writeup; no decompiled body or raw address table enters the
      repo
- [x] P1 — SourceTree IR extraction: `tools/host/lxob.py`, `shader_tree.py`,
      `translate.py`, and `report.py`; `import_lxo.py` is the CLI wrapper and
      emits `<stem>.tree.json`; the fixture `.mrx` stays byte-identical
- [x] P2 — mapping catalog (`library/host/shader_tree_map.json`) with
      `native`/`folded`/`inert`/`unsupported`/`unverified` status and evidence,
      plus report provenance and the bundled package/catalog copy
- [x] P3 — CLI `shader-tree inspect|translate|diff|catalog`; `shader_tree_smoke`
      also runs the bundled layout (`docs/design/46` section 15)
- [x] P4 — read-only Tree/Source/Coverage views in Teto with status badges and
      a "why inert?" inspector; the Source and Coverage tabs read
      `<stem>.tree.json` + `<stem>.import.json`, prefer report status over the
      catalog, and join inert placeholders to the graph by importer ordinal
      (`docs/design/46` section 17)
- [x] Node-level overrides (2026-10-30): `MaterialOverride` cog items on the
      material chain, partial channel replacement with base inheritance,
      Shader Tree cog rows through the chain, and an Overrides tab that lists
      node-backed overrides (`docs/design/46` section 16)
- [x] P5 — native `ShaderTreeRoot`/`Group`/`Layer` items compiled to
      `PlanMaterial`; masks, blend, opacity; scene format v2 (first slice
      landed 2026-11-04: per-hit `diffuseColor`/`roughness`/`specular`, plan-time
      flatten for the rest; layer editor, Metal per-hit buffer, `gpu_parity`,
      and layered goldens remain)
- [ ] P6 — scope/localize, render outputs, light groups
- [ ] P7 — parity/quality against layered fixtures and reference images

### Phase L2 — Lighting lab

**State:** landed 2026-10-28 (analytic transport, environment, linking, rigs,
viewport gizmos).

- [x] Portable lighting model (`include/tetopath/lighting.h`,
      `src/core/lighting.cpp`): catalog for point/spot/directional/area lights,
      emissive helpers, sun/sky, groups, blockers, and the environment
      (`docs/design/28-lighting-lab.md`)
- [x] Lights stay ordinary document items; `LightForm`/`EnvironmentForm` write
      catalog channels and the standing fingerprint restarts the supervisor, so
      there is no bake or manual refresh path
- [x] Light Explorer + properties panel with search, multi-select/multi-edit,
      enable/solo/lock, parent, role, group, include/exclude, and per-light
      lock distinct from workspace freeze
- [x] Environment/HDRI controls (load/swap, rotation, intensity, tint,
      background independence, procedural sky, sun direction/intensity,
      ground/horizon) and honest unsupported states
- [x] Shadow controls per light (enable, softness, samples, bias) with
      path-tracer limits stated in-panel; no fake shadow-map resolution or
      contact shadows
- [x] Rig library (one JSON per rig under Application Support), import/export,
      save/rename/duplicate, plus three-point, cinematic, product, portrait,
      golden hour, overcast, night, interior, neon, rim, high-key, and low-key
      presets that remain editable after apply
- [x] Linking by item/collection, role ratios, groups, negative-fill blockers,
      solo selected, before/after, reset, and lighting-only undo/redo
- [x] RenderView gizmos: selection/move/aim/rotate/scale, spot cones, area
      shapes, range rings, direction arrows, shadow hints, overexposure mask,
      unlit/excluded banners
- [x] Debug section and persisted overlay prefs; direct/indirect and normal
      views stay on the AOV surface rather than claiming per-light attribution
- [x] Metal honesty gates: light linking/blockers and scenes over 16 analytic
      lights are refused by the Metal transport with named errors; with the
      Metal-only default there is no automatic CPU fallback. The CPU oracle is
      reachable only through the hidden `--cpu` test switch
- [x] Gates: `lighting_smoke` 10,640 checks; the panel and viewport gizmos are
      manual gates in the normal `build.sh` app target

### Phase MX0 — MaterialX document import

**State:** landed 2026-10-28 (on top of the imported material library).

- [x] Pinned MaterialX 1.39.5 as a fetched source tree; static Core + Format build
      (`docs/design/33-materialx-import.md`)
- [x] `.mtlx` → material catalog for the supported `standard_surface` slice:
      textures become `TexImage` nodes, constant channels become inline
      `Material` channels, and every approximation or unsupported feature is a
      report row; an unsupported surface shader becomes a reported Diffuse
      fallback rather than a dropped entry
- [x] Optional document icon (`icon`/`thumbnail` attribute or `icon` filename
      input) resolves against the `.mtlx` directory, survives the catalog
      round-trip, and replaces the rendered preview; a missing icon is reported
      as an unresolved asset and falls back to the rendered material ball
- [x] **File → Import Shader Library…** accepts `.mtlx`; the importer is also
      the `import_materialx_file`/`_text` library entry point
- [x] Gates: `materialx_smoke` 43 checks; the Library tab is a manual gate

### Phase MX1 — MaterialX surface families + reducible graphs

**State:** landed 2026-10-31 (still the same one-way bridge; no runtime
MaterialX evaluation).

- [x] `open_pbr_surface`, `gltf_pbr`, `disney_principled`, and
      `usd_preview_surface` map onto the existing `Material` channels through
      one shared schema; OpenPBR Abbe dispersion maps to the native
      `dispersionMode`/`dispersion`/`dispersionScale` channels
- [x] Constant scalar/colour graph folding (`constant`, arithmetic, `mix`,
      `clamp`, `invert`, `combine3`, `convert`/`normalize`) across node-graph
      outputs; texture preservation through reducible wrappers; two competing
      textures remain a reported fallback
- [x] `tiledimage` maps to `TexImage` with `uvtiling`/`uvoffset` as
      `scale`/`offset`; constant UV multiply chains map to `scale`; `place2d`
      and other chains are reported and sampled as UV0
- [x] `fileprefix`/filename resolvers are flattened before asset resolution
      (absolute search paths, no double prefix), and the real USD node
      category `UsdPreviewSurface` is accepted alongside the lower-case id
- [x] The Teto Shader Tree scan reads `library/matx` recursively (skipping
      `TestSuite`, `Lights`, and `_`-prefixed files), including
      `Materials/Examples`
- [x] Gates: `materialx_smoke` 84 checks; the Library tab remains a manual
      gate

### Phase MX2 — MaterialX detail channels + UV composition

**State:** landed 2026-10-31 (same one-way bridge; no runtime MaterialX
evaluation).

- [x] Constant emission maps to the native N2 `emissionWeight`/`emissionColor`
      for `standard_surface`, `open_pbr_surface`, `gltf_pbr`, and
      `usd_preview_surface`; a texture or non-constant emission graph keeps the
      native default and reports the input instead of emitting a white fallback
- [x] `bump` and `heighttonormal` chains keep their height texture and scale as
      the native N1 `bump`/`bumpHeight`; the same rule covers the coating slots
- [x] Constant `multiply`/`divide`/`add`/`subtract`, `rotate2d`, and pivot-free
      SRT `place2d` UV chains compose into `TexImage.scale`/`rotation`/`offset`;
      `tiledimage` `uvoffset` is negated to match MaterialX's subtract order
- [x] Gates: `materialx_smoke` 126 checks over
      `materialx_import.mtlx`, `materialx_surfaces.mtlx`, and
      `materialx_details.mtlx`; the Library tab remains a manual gate
- [x] Detail: `docs/design/33-materialx-import.md` §4–§6, §8;
      `docs/design/19-proposed-integrations.md` §3–§4

### Phase MX3 — MaterialX material slots + shipped-example sweep

**State:** landed 2026-10-31 (same one-way bridge; no runtime MaterialX
evaluation).

- [x] Material-level `displacementshader` and `backsurfaceshader` report
      `material.displacementshader`/`material.backsurfaceshader` instead of
      vanishing from the surfaceshader-only mapping; the surface channels still
      import. Image displacement is not invented because the native plan rejects
      image height fields
- [x] `materialx_smoke` sweeps the pinned source tree's
      `resources/Materials/Examples` library: every document imports, emits at
      least one entry, and every entry instantiates and resolves through
      `PlanMaterial`; the sweep covers all five surface families
- [x] (tetogui fork, removed 2026-11-01) Shader Tree presets showing the
      importer report in the expanded entry moved to the standalone Teto app;
      the tetopath node editor pane still shows importer report rows
- [x] Gates: `materialx_smoke` 310 checks over the three fixtures and the
      real example library; the Library tab remains a manual gate
- [x] Detail: `docs/design/33-materialx-import.md` §6, §8–§9;
      `docs/design/46-host-shader-tree-integration.md` §8.1

### Phase 6 — Formats + compatibility mode

- [ ] Native format v2: real graph + resources, deterministic writer
- [ ] ORBX/OCS2-style *reader* (compat mode) built only from docs, not code,
      and with the observation notes as provenance
- [x] LXOB embedded geometry intake: `example1.lxo` carries a document-level
      `PNTS` (8 points) / `POLS` (6 `PSUB` quads) / `VMAP`+`VMAD` (UVs) /
      `PTAG` block outside its `ITEM` records (doc 15 §2.1); the importer now
      emits a sidecar OBJ control cage + `MeshRef` and the imported cube
      renders. `LAYR`'s refinement level drives Catmull-Clark and `VMAD` UV
      seams are decoded. Remaining: the displacement chain and crease maps.
- [x] Phase 6a — kernel shader load: build-time contract manifest, shader key,
      lazy PSO registry, and load gates
      (`docs/design/21-kernel-shader-load.md`)
  - [x] Native-MSL shader family: both entries (`render_sample`,
        `resolve_film`) authored in `src/gpu/kernels.metal`, one metallib,
        manifest and contract header checked at init, film dispatched after
        transport (`src/gpu/entries.json`, `tools/gen_metal_manifest.py`,
        `tests/shader_contract.cpp`). The GLSL/SPIR-V seam is archived under
        `archive/spv/` with a restore recipe.
  - [x] Per-entry PSO registry; film PSO lazy
  - [x] Shader key validated before the registry, async default-key prewarm,
        `--shader-stats` / `TETOPATH_SHADER_STATS=1` load instrumentation
  - [x] Binary-archive cache (K3) rejected, no measured need: cold init +
        first dispatch measured 0.45–0.9 ms on M4. Function-constant
        specialization (K4) landed 2026-10-29 as OV4a: five feature bits,
        per-key PSOs, per-entry variant cap, compile-ms stats, per-PSO
        threadgroups (doc 21 §4.6, doc 34 §4.0c).

### Phase 7 — Pre-denoise image quality (proposed)

**State:** Q0 harness landed 2026-10-28; Q1 baselines in progress. Post and
denoise are out of scope; the post stack stays a toggleable identity
placeholder.

- [x] Quality harness: independent-sample reference, 4/16/64/256 checkpoints,
      error/bias/tail metrics, CSV artifacts (`docs/design/22-pre-denoise-quality.md`)
- [ ] Baseline every scene, then ratchet thresholds; no default image changes
      without a recorded curve (first curves recorded in doc 22 §Q1)
- [ ] Sampling and adaptive levers land only after a measured before/after
- [x] Post/denoise placeholder specified, not implemented; no quality gate may
      depend on smoothing or a display transform (superseded by the PF/PC/S*
      imager stack and the display-only denoise toggle; the raw film remains the
      only quality gate — `docs/design/37` §9)

### Phase 8 — Render-core overhaul (OV0–OV4 + OV3.5/OV3.5b + OV6/R1 landed; OV5 last)

**State:** OV0–OV4 landed 2026-10-28/29; OV3.5 landed in v1 2026-10-30 and was
completed by OV3.5b on 2026-11-02 (environment/sky photons, the furnace energy
gate, direct-only de-dup, radius sweep). OV6/R1 landed 2026-11-03: the
`KernelSettings` display tail runs in the shell command buffer from a device
snapshot, while host post layers, region blends, and AOV resolve stay on the
host. OV5 (OSL) is deliberately deferred to last. Plan and gates live in
`docs/design/34-overhaul-phase-plan.md`; this section only records the order.

The `bench/` path-tracer lab measured the scheduling question on Apple silicon:
a fused megakernel over hardware ray tracing with inline shadow rays wins every
scene, while wavefront and split-shadow designs lose to dispatch/barrier
ovtetoad. tetopath already has the fused loop; it is missing hardware traversal,
compact per-hit geometry, and a light model that scales past 16 lights. The
overhaul is staged:

- [x] **OV0 — Baseline harness + correctness gates** (2026-10-28): repeatable
      benchmark JSONL (`bench/tetopath_results/2026-10-28-ov1/`), golden
      software hashes + determinism repeat, CLI negative tests, BVH audit. The
      audit found and fixed a pre-existing `Mesh::build_bvh()` child-index
      collision.
- [x] **OV1 — Hardware traversal + compact geometry** (2026-10-28): retained
      primitive acceleration structure, `TriGeom` 48 B / `TriShade` 128 B split,
      32 B node, `order[]` removed by leaf-order emission; software BVH is the
      test oracle, not the production path. HW-vs-SW and AS-reuse gates in
      `gpu_parity` (672 checks).
- [x] **OV2 — Fused-loop state and scheduling** (2026-10-28): `Hit` 112 → 80 B,
      no large bounce-struct copies, and a 90-row interleaved threadgroup /
      `spp_per_pass` sweep. No new dispatch default was adopted because the
      sweep spread did not separate the configurations; images and hashes are
      unchanged.
- [x] **OV3 — Light buffer + MIS** (2026-10-29): `Frame` 2432 → 384 B and no
      16-light array; a host-built CDF table of analytic and emissive-triangle
      lights (144 B records, bindings 16/17) feeds inline NEE/MIS for analytic,
      area, emissive, and environment light; the final bounce is gather-only.
      `direct_mode` 0/1/2 selects BSDF-only/NEE-only/MIS, and `gpu_parity` grew
      to 811 checks with equal-power light counts 1–32. MIS is the new default,
      so the golden software hashes were deliberately reset; the pre-OV3
      baseline is recorded in `docs/design/34` §4.0b. No timing claim yet.
- [x] **OV3.5 — Dispersion and Fresnel refractive-index caustics**
      (2026-10-30, v1): an opt-in caustic photon map reuses the Abbe 8-band
      glass/Fresnel state machine, emits from the OV3 light table, deposits on
      Lambert receivers after at least one delta event, and gathers on CPU and
      Metal (`trace_caustic_photons`). Explicit de-dup suppresses only the
      emitter/environment gathers the map owns. CLI/app knobs and stats are in.
      `gpu_parity` is 908 checks (existence ratio 2.007, parity mean 1e-6 at
      4096 photons, Abbe delta, determinism); default-off goldens unchanged.
      Environment/sky photons and the white-furnace energy gate are deferred to
      OV3.5b. Detail: `docs/design/36` §0, `docs/design/34` §4.0e.
- [x] **OV3.5b — Environment photons + energy gate** (2026-11-02): emission
      extends to the sky/HDRI at the fixed 0.25 share (the whole budget when the
      environment is the only emitter), the environment gather is suppressed
      only when the map emitted that transport, and
      `caustic_environment_photons` is reported. `gpu_parity` is 945 checks:
      white-furnace energy (CPU and Metal), direct-only de-dup, and the v1
      cases. Radius sweep: `bench/tetopath_results/2026-11-02-ov35b/`; the
      `0.004` default is unchanged. Detail: `docs/design/36` §0.1,
      `docs/design/34` §4.0f.
- [x] **OV4a — Specialization**: function-constant variants per validated
      `ShaderKey`, per-key PSOs, per-entry variant cap and compile stats, and
      per-PSO threadgroup size (landed 2026-10-29; `docs/design/34` §4.0c).
- [x] **OV4b — Hardware textures** (2026-10-29): mipmapped `RGBA32Float`
      `MTLTexture`s behind a tier-1 `ImageTextures` argument buffer (transport
      14 / caustic 11, cap 64), with the CPU manual bilinear path kept as the
      oracle. The filtering delta is a bounded parity case, and the
      decoded-pixel hash retains the chain; `image_upload_ms` / `image_bytes` /
      `images_reused` are reported. Bench:
      `bench/tetopath_results/2026-10-29-ov4b/`. Detail: `docs/design/34`
      §4.0d, `docs/design/13` §6–§7.
- [x] **OV6 — Publish handoff**: landed 2026-11-03 as `display_film` (OV6/R1,
      `docs/design/34` §4.0h) with the GPU post layers (PF6/PF8); remaining:
      region rendering and GPU AOV resolve.
- [ ] **OV5 — OSL runtime** (deferred to last, after OV6): source generation to
      linked MSL, closure packets, fused Stage A; wavefront only for a measured
      `trace()` case. No interpreter/opcode VM.

## Decisions

| Date | Decision | Why |
|---|---|---|
| 2026-12-21 | Adopted **design 71 — the NVIDIA port plan** (no code yet): restart the archived GLSL→SPIR-V seam (`archive/spv/`) as the required, portable Vulkan 1.3 path for non-Apple GPUs (phases N0–N7, machine bring-up first), with **CUDA 12.9.2 pinned** as an optional, removable acceleration layer only — NRC tensor-core training (N6b) and OIDN's CUDA denoise device (N6a) — never a render path. Metal stays primary on macOS; the full parity suite must pass with the CUDA layer compiled out; OptiX and a CUDA render path are out of scope | An NVIDIA development machine arrives soon, invoking doc 03's "reopen only with a real second backend" clause. A portable SPIR-V base plus a versioned, opt-in CUDA pin is the smallest shape that serves NVIDIA without forking the renderer: the `entries.json` set/binding contract already carries the descriptor layout, the archive carries the restore recipe, and pinning the final 12.x (driver ≥ 525, OIDN's 12.8 build floor) keeps the support window wide (`docs/design/71-nvidia-cuda-spirv-port.md`) |
| 2026-12-09 | Landed **PC8 — imager authoring surface** (`docs/design/14` §5, `docs/design/05` §2/§3): `WhiteBalance` gains `mode = manual\|auto` (manual stays the default and exact PC2 behaviour) and `strength` 0..1; auto is a luminance-preserving grey-world estimate over the film at that slot (channel means → their Rec.709 luma, gains raised to `strength`), with neutral/zero frames and strength 0 as named identities in `white_balance_status`. `pick_white_point` lands the picker core (clipped neighbourhood average returning the manual white point); no app control ships it yet, so the no-placebo rule holds and viewport wiring stays open. `Curve` gains `points`/`redPoints`/`greenPoints`/`bluePoints`/`huePoints` string channels (`"x,y x,y ..."`), piecewise-linear with flat extrapolation, ≤32 strictly-increasing points, running after saturation and before the `rgbCurve` power; the hue curve shifts HSL hue via a scale-free walk (normalise by channel max, rotate, scale back), preserving HDR scale and achromatic pixels. `post_smoke` pins auto gains/strength/status, picker clipping and degenerates, point parse/range/monotonicity/cap gates, curve evaluation, hue rotation and round-trip, and bit-identical defaults | Grey-world is the smallest honest auto estimate: it is the manual white-point reciprocal applied to the film's own channel means, with luma normalisation so auto cannot silently change exposure the way the raw reciprocal would. Raising gains to `strength` (instead of a linear gain blend) keeps every gain positive and makes 0 exactly the identity. Control points reuse the string-channel form the LUT `file` channel already established, so no scene-format change is needed; piecewise-linear with flat ends is the cheapest curve whose identity (empty list) and HDR behaviour (authored range, no hidden 0..1 clamp) are both exact. Both layers were already host-only, so no device-chain or contract change rides along |
| 2026-12-08 | Landed **PC7 — fog height falloff** (`docs/design/14` §5, `docs/design/05` §1/§2, `docs/design/06` §1): Fog gains `height` / `heightFalloff`, scaling the distance optical depth by `exp(-(hitY - height) / H)` from the primary hit's world Y. The height comes from a new host-resolved `position` AOV: like `motion`, it is reconstructed on the host from the accumulated primary-ray depth plane and the camera basis (`origin + direction * depth`), so no transport pass, Metal kernel change, film slot, or contract-version bump is needed. `heightFalloff = 0` is the exact PC4 distance identity; a missing position plane is a named identity. The supervisor requests position with depth whenever falloff is on, `outstage` refuses a height-fogged frame without it, and `gpu_display_eligible` still rejects Fog so the device chain stays byte-identical when absent. `post_smoke` pins parse/range/default, equal-depth height monotonicity, falloff-0 identity and the missing-plane status; `aov_smoke` pins the world-space reconstruction; `gpu_parity` pins CPU/Metal plane parity | The post stack already carries one optional guide view, so extending it with a host-resolved world-position plane keeps the "one guide view, one AOV contract" rule and avoids duplicating camera math in post settings. Deriving position from depth exactly mirrors the landed P4 `motion` pattern and costs no kernel registers or Frame lanes. A hit-height density scale is an honest post-volume approximation; it uses real world Y, not screen Y, and the exact PC4 formula remains when the feature is off. The named missing-plane identity keeps the no-placebo rule |
| 2026-12-08 | Landed **PC6 — transport firefly clamp** (`docs/design/14` §5, `docs/design/05` §1, `docs/design/22`): `KernelSettings.clampFirefly` is an absolute Rec.709 luminance ceiling applied once per completed path sample, after the volume composite and before the non-finite guard; RGB is scaled by the same factor so hue is preserved. It is distinct from `giClamp` (which bounds indirect per-channel contributions), rides the reserved `Frame.transport.w` lane (no Frame growth or contract-version bump), and `0` is a bit-identical default. `settings_smoke` pins the catalog default/range/reset; `gpu_parity` pins the off identity, CPU/Metal parity, the threshold-bound frame mean, and mean monotonicity in the threshold | Fireflies are per-sample outliers, so a completed-sample luminance bound is the smallest change that removes them without a post filter's spatial bias. Reusing the reserved lane keeps the four-file Frame contract frozen and lets both transports share one formula; scaling RGB instead of clamping channels preserves hue. The knob stays opt-in because the doc-22 measurement (quality vs bias at equal time) is still open, and default-off keeps every golden image unchanged |
| 2026-12-08 | Landed **PC5 — display variants** (`docs/design/14` §5, `docs/design/05` §4): `sRGB709` (exact IEC 61966-2-1 piecewise transfer), `Filmic` (published Hable fit normalized to W = 11.2), and `AgX` (published transform: Rec.2020 inset, log2 range, default contrast polynomial, outset, 2.2 gamma, Rec.2020 outset) join `Linear`/`sRGB`/`ACES`. All three are host-only; `gpu_display_eligible` refuses the `display_film` handoff for them, the CLI/settings enum/app display cycle accept all six names, and `post_smoke`/`settings_smoke`/`supervisor_smoke` pin anchors, parsing and the handoff gate | The recorded open question is answered without moving legacy pixels: `sRGB` stays `pow(x, 1/2.2)`, and the exact curve gets a distinct name. AgX is channel-coupled, so the host tail encodes whole RGB pixels instead of faking a scalar curve. The device tail only has transform indices 0/1/2, so an explicit eligibility gate is required to avoid silently substituting sRGB for a host-only transform; device mirroring stays a separate contract-versioned slice |
| 2026-12-08 | Landed **PC4 — depth-aware `Fog` v1** (`docs/design/14` §5, `docs/design/05` §2/§3): a host-only post layer after `Lut` reading the display stage's existing optional depth guide. `T = exp(-density · max(0, depth - start))`; the film blends toward the linear in-scatter `color`, depth-0 background pixels keep `T = 1`, and disabled / `density = 0` / missing-or-mismatched depth is the exact identity (the last is named in the post status). The supervisor requests the depth AOV when Fog is on, and `gpu_display_eligible` rejects Fog so the PF8 device chain is byte-identical when it is absent. Height falloff is deferred to the info-channel/world-position split instead of being faked from screen Y | The post stack already receives an optional `AtrousGuides` view for guided denoise, so reusing its depth plane adds no second depth path and keeps one AOV contract. Distance-only fog is the honest subset of the reference's post-volume analog: height needs world position, which post does not have. Making the no-depth case an exact identity plus a named status avoids a silent placebo, and keeping Fog off the device chain preserves the byte-identical PF8 path until the device tail can mirror the math |
| 2026-11-15 | Landed the OSL source front-end F3b output-formal follow-up: `output` formals on inlined user functions (`void f(output float x)`) bind the callee name to the caller's writable lvalue, so there is no formal local and no copy back. Writes, two formals aliased to one lvalue, a read before the first write, and nested output calls all follow OSL reference semantics. Scalar, int, triple, and fixed-size array output formals lower; the argument must be a writable simple identifier with exactly the formal's type (`lower/output-argument-not-lvalue`, `sema/assignment-to-readonly`, `sema/type-mismatch`). Struct, closure, and string output formals stay located refusals. `ChPatterns.osl` now gets past its output formals and refuses at its string local (`sema/unsupported-type` `108:22`), so the library matrix stays 9/11 but the refusal moved forward; `design/68` is 134 tags. Front-end version `0.18.0-f5`; `osl_frontend_smoke`: 1036 checks | OSL passes `output` parameters by reference and production shaders (including `ChPatterns`) read then write them, so a copy-in/copy-out temp would change the observable result and add a second aliasing model. Binding to the existing value index reuses the scope map and the emitter's `kInline` body unchanged, and requiring an exact writable identifier keeps the alias honest instead of inventing conversion temps or writable globals (`docs/design/65` §F3) |
| 2026-11-15 | Landed OSL source front-end F7 hardening: the 11-shader `library/osl` matrix is a closed classification (9 lower with the pattern role and MSL, `ChPatterns` refuses at `lower/output-formal-not-in-f3b` `105:37`, `LGVeinedMarble` at `lower/closure-default-not-in-f5` `51:37`); `osl_frontend_fuzz` covers whole/truncated/mutated sources, malformed snippets, and six 4096-deep nesting shapes with compile-or-located-code and deterministic replay; `osl_frontend_bench --check` reports cold front-end/MSL timings and 9/9 stable, collision-free F6 cache tokens; `design/68` catalogues all 133 tags. The first fuzz run fixed two real defects: truncated-input EOF diagnostics had no file location (the preprocessor used the restored invalid current file), and unbounded parser recursion overflowed the stack. The parser now refuses at 512 expression/statement levels (`parse/expression-depth`, `parse/statement-depth`), include/macro depth errors are located, and the F6 token computation moved to `frontend::source_cache_token()` so the plan and the report share one implementation. `library/osl/README.md` carries the matrix | A parse-only library claim and a happy-path smoke gate do not establish a total front end: the matrix needed one pinned outcome per shader, the recursive-descent grammar needed a stack budget, and every refusal needed a real location even at EOF. Keeping the benchmark's cache report on the same token function as the plan avoids a second identity implementation that could drift. The remaining full-pipeline default switch is still ahead; F7's hardening deliverables are not a claim that every OSL feature landed (`docs/design/65` §F7, `docs/design/68`) |
| 2026-11-15 | Landed the OSL-source graph follow-ups from `docs/design/67`: a `Divide` scalar family (`a`, `b`; vocabulary + plan folding) and a `Relay` pass-through family (`input`), so the source builder now lowers `/`, `out = in`/alias outputs, and straight-line numeric locals (`float x = expr;`, simple `x = expr;` reassignment). Locals take over their created top node; aliases and pass-throughs become `Relay` rather than renaming a shared node. Control flow, uninitialised/shadowing locals, compound assignment, non-numeric locals, and input-parameter writes remain located refusals. `osl_source_graph_smoke`: 122 checks; `osl_graph_smoke`: 260 checks | The F8a plan already folds scalar math, so the missing seams were a division node family and a genuinely typed pass-through. A `Relay` keeps aliases visible as ports without inventing a fake math op or silently changing another consumer, and refusing undefined locals/reassignment forms preserves the located-refusal rule instead of guessing OSL's undefined value or scoping (`docs/design/67` §5) |
| 2026-11-15 | Landed OSL source front-end F5: `closure color` parameters (one 400-byte packet), locals, the `Ci` global, and the empty `0` closure; the Stage B packet constructors (`diffuse`, `oren_nayar_diffuse_bsdf`, `sheen_bsdf`, `dielectric_bsdf`, `reflection`, `refraction`, `transparent`, `emission`/`background`/`uniform_edf`, `holdout`, `microfacet`/`microfacet_ggx`); closure `+`/`*`/`/` with scalar and colour weights; and interface role inference (any closure value or `Ci` → closure, a closed Stage A slot set → surface, otherwise pattern) with authored-role agreement. Closure arrays, non-`closure color` types, expression closure defaults, unsupported families (`microfacet_beckmann`, `phong`, `ward`, `ashikhmin_shirley`, `subsurface`, `bssrdf`), non-`ggx` distributions, and non-zero dielectric transmission tints are located refusals. `MAWoodGrain.osl` (already in the supported subset) now infers the pattern role and its MSL compiles with Metal; `ChPatterns.osl` refuses by name at output formals and `LGVeinedMarble.osl` at its closure default, so the library matrix is 9/11. Front-end version `0.17.0-f5`; `osl_frontend_smoke`: 976 checks | The emitter and Stage B packet already own the closure ABI, so the source seam is constructor signature checking and packet lowering rather than a second closure model. Inferring the role from the interface (and refusing an authored role that disagrees) keeps one dispatch contract; refusing closure arrays/defaults and families the packet cannot transport preserves the located-refusal rule instead of approximating them (`docs/design/65` §F5) |
| 2026-11-15 | Landed the OSL source front-end texture slice and completed F4c: `texture`, `texture3d`, and `environment` with compile-time filenames or scalar string input parameters, context-selected color/float results, and the closed `wrap`/`colorspace`/`alpha` options; `gettextureinfo` in both plain and s/t forms for `resolution`, `channels`, `exists`, `subimages`, `miplevels`, `datawindow`, and `displaywindow`. Scalar string input parameters now lower as plan-time filename keys. Dynamic names, explicit derivatives, the point-coordinate `texture` form, per-axis or fill-policy wrap modes, unsupported color spaces/options/datanames, and non-writable or mismatched destinations are located refusals. `string_param_texture.osl` and `texture3d_surface_a.osl` lower from source and their MSL compiles with Metal. Front-end version `0.16.0-f4c`; `osl_frontend_smoke`: 841 checks | The emitter already owns the sampler calls, image-binding table, and plan-time metadata resolver; the missing seam was source-side filename/option folding, result-overload selection, and destination typing for metadata arrays. Refusing derivatives and unsupported option policies preserves the documented approximation boundary instead of sampling without derivatives or inventing fill behavior (`docs/design/65` §F4) |
| 2026-11-15 | Landed the OSL source front-end ray-type slice: `raytype(name)` with a compile-time string name lowers to the emitter's two-operand op, which tests the hit payload's ray-type mask. Only `camera` is transported, so `raytype("camera")` works and every other OSL ray type (`shadow`, `reflection`, `refraction`, `diffuse`, `glossy`, `subsurface`, `displacement`) is a located refusal rather than a false secondary-ray answer; unknown and dynamic names and wrong arity are also located refusals. The emitted MSL compiles with Metal. Front-end version `0.15.0-f4c`; `osl_frontend_smoke`: 764 checks | The emitter already implements the bit test and `osl_closure_smoke` pins it through the committed `.oso` fixture; the missing seam was source-side name folding. Refusing untransported ray types preserves the honesty contract instead of approximating them from the camera bit (`docs/design/65` §F4) |
| 2026-11-15 | Landed the OSL source front-end attribute-service slice: `getattribute(name, data)` with a compile-time name and a simple writable local/output destination, `isconnected(parameter)` with the parameter operand preserved, and `isconstant(expr)` with no source-level constant propagation. The emitter keeps its existing found/miss protocol for `s`/`t`, `osl:version`, type-mismatched destinations, and absent renderer names; shader groups remain F8, so `isconnected` is zero. Object/array-index `getattribute`, dynamic names, non-lvalue or array destinations, and `isconnected` on a local are named refusals. `attribute_probe.osl` now lowers from source and its MSL compiles with Metal. Front-end version `0.14.0-f4c`; `osl_frontend_smoke`: 750 checks | The emitter, `osl_surface_smoke`, and the committed `.oso` attribute fixture already implement the closed service set, so the missing seam was source-side storage typing and operand folding. Keeping the attribute name a compile-time operand and requiring a writable lvalue preserves the emitter contract, and refusing object/index/dynamic forms avoids inventing renderer state the hit payload cannot answer (`docs/design/65` §F4) |
| 2026-11-14 | Landed the OSL source front-end transform slice: `transform`/`transformv`/`transformn` in both the matrix form and the one-/two-string named-space form. `transform` selects the point/vector/normal helper from its value type, spaces fold to compile-time string operands, and the front end emits the emitter's existing three- or four-operand op. `object`, `world`, `camera`, `common`, and the empty name are transported; `screen`/`raster`/NDC/`shader` and dynamic spaces are named refusals, as is `transform` on a colour. The slice also admits matrix locals with sixteen-component literals and the `matrix(f)` diagonal constructor; matrix arrays, struct fields, formals/returns, and wrong-arity construction refuse by name. `transform_probe.osl` and `space_transform_probe.osl` now lower from source and their MSL compiles with Metal. Front-end version `0.13.0-f4c`; `osl_frontend_smoke`: 712 checks | The emitter, `osl_surface_smoke`, and both committed `.oso` projection fixtures already implement the matrix and named-space contract, so the missing seam was source-side overload selection, space folding, and matrix construction. Reusing the existing helpers keeps one projection path for source and `.oso`, and refusing unimplemented spaces (notably `shader`) preserves the located-refusal rule instead of silently treating them as object space (`docs/design/65` §F4) |
| 2026-11-14 | Landed the OSL source front-end spline slice: `spline`/`splineinverse` over fixed-size float/color/point/vector/normal knot arrays. The basis and count fold to compile-time operands, the result type follows the knot-array element type, and the front end emits the existing five-operand `spline` op `[dst, basis, x, count, knots]`. Dynamic basis/count, unsupported bases, counts below 4, short/non-array/int/constant knots, and triple knots on `splineinverse` are named refusals. `spline_probe.osl` now lowers from source (all six bases, float and color knots, both inverse branches) and its MSL compiles with Metal. Front-end version `0.12.0-f4c`; `osl_frontend_smoke`: 679 checks | The emitter and `osl_surface_smoke` already implement the .oso spline contract and the independent reference, so the missing seam was source-side constant folding and array typing. Folding the basis/count keeps one emitter contract for both inputs, and refusing dynamic or mismatched forms preserves the located-refusal rule rather than silently substituting linear interpolation (`docs/design/65` §F4) |
| 2026-11-14 | Landed OSL source front-end F4c (colour constructor): `color("hsv", h, s, v)` lowers to the emitter's five-operand `color` op with the space kept as a compile-time string, so the existing `osl_hsv_to_rgb` runtime spells the conversion. Other colour spaces, a space on a non-`color` constructor, bad arity, and triple components are named refusals. `TDcell_noise.osl` now lowers end to end and its MSL compiles with Metal; the library matrix is 9/11. Front-end version `0.11.0-f4c`; `osl_frontend_smoke`: 642 checks | `TDcell_noise` was the closest library shader to completion: cell noise and `smoothstep` were already in place, so the string-selected colour constructor was the only missing seam and the emitter already implemented it. Keeping the space string as an operand avoids a second colour path, and refusing non-HSV spaces preserves the located-refusal rule instead of silently treating them as RGB (`docs/design/65` §F4) |
| 2026-11-14 | Landed OSL source front-end F4b: string-selected `noise`/`pnoise` kinds (`"cell"`, `"hash"`, `"perlin"`, `"snoise"`, `"uperlin"`, and the OSL aliases) plus gabor's coordinate shapes and `anisotropic`/`direction`/`bandwidth`/`impulses`/`do_filter` option grammar. `MAGaborNoise.osl` now lowers end to end to `osl_gabor_f`. Unknown kinds, a kind string on `snoise` and friends, unknown gabor options, bad option types, and malformed pairs are located refusals. Front-end version `0.10.0-f4b`; `osl_frontend_smoke`: 625 checks | The emitter and `osl_noise_smoke` already implement the string-selected/gabor runtime contract, so the missing seam was grammar and typing, not a new noise algorithm. Keeping the compile-time kind string as an operand reuses the `.oso` path, and validating gabor options at the source span preserves the "no unsupported construct without a located refusal" rule (`docs/design/65` §F4) |
| 2026-11-14 | Landed OSL source front-end F4a: non-string `noise`/`snoise`/`cellnoise`/`hashnoise` plus the periodic forms in 1D–4D, context-selected scalar/triple results, and scalar-to-triple replication. Simplex/generic and string-selected noise stay named refusals; F4b owns gabor and the remaining renderer services. The gate also fixed nested-struct flattening and struct-parameter registration in the F3c path | The emitter and `osl_noise_smoke` already implement this exact runtime contract; the missing seam was front-end typing, not a new noise algorithm. Context selection is what lets one authored call serve both `float` and `vector` destinations, and keeping gabor/string noise closed preserves a located refusal until the option grammar lands (`docs/design/65` §F4) |
| 2026-11-14 | Added the first OSL-source-to-native-graph seed: `build_osl_source_graph` parses a `.osl` file with the F1 front end and lowers a straight-line numeric scalar body to existing `Value`/`Add`/`Subtract`/`Multiply`/`Maximum`/`Minimum`/`Mix` items, exposed as `tetopath osl-graph` and gated by `osl_source_graph_smoke`. The reference is appleseed's MIT `as_float_mix.osl` from `<shader-library>` | The F8a scalar vocabulary already evaluates in the plan, so the shortest honest test of "OSL source to node representation" is a parsed shader whose body is exactly one existing node family. Keeping the slice closed and every other construct a located refusal avoids inventing a second OSL semantics layer in the UI; F8b still owns pattern outputs and the transport table (`docs/design/67`) |
| 2026-10-27 | Product name is **tetopath**; target is a standalone `.app` | Standalone renderer, not a host plugin |
| 2026-10-27 | Spectral-style architecture mirror (clean-room behavioral) | Prior workspace's spectral-map docs give a rigorous blueprint |
| 2026-10-27 | Language/stack: C++ core, Metal compute, arm64-first | Native macOS, matches team expertise and the guide's kernel model |
| 2026-10-27 | Guide workspaces are read-only spec sources; their code/assets never ship here | Clean-room policy |
| 2026-10-27 | Docs-first: architecture doc gates each subsystem's implementation | Keeps the audit trail and prevents coding from memory |
| 2026-10-27 | Fresh identifiers: `tetopath`/`m_` naming only | No transcription of recovered names |
| 2026-10-27 | Own native scene format first; compat reading later | Unblocks the render core with something we fully control |
| 2026-10-27 | GPU path mirrors the CPU loop 1:1 (same seeds, same transport order) | Parity is a gate, not an aspiration; float/double is the only intended delta |
| 2026-10-27 | Flatten meshes + per-mesh BVHs into global GPU buffers | Reuses the CPU-owned structure; MPS stays an option for larger scenes |
| 2026-10-27 | Shaders compile at build time to `tetopath.metallib` | Shader errors fail the build; no runtime shader text to ship or find |
| 2026-10-28 | Native-MSL shader family (supersedes the same-day SPIR-V seam): both entries are hand-written MSL in `src/gpu/kernels.metal`, the manifest comes from `src/gpu/entries.json` via `tools/gen_metal_manifest.py`, and the GLSL/SPIR-V sources, generator, and generated artifacts are archived under `archive/spv/` | The renderer is Metal-only, so the Vulkan hop cost three tools plus a reflection step for a 25-line kernel; the observable contract is unchanged (entry names, manifest shape, binding indices, workgroup, 32-byte film frame), and contract schema/version moved to 2 only because the film frame is now `FilmFrame` with no `reflection` block |
| 2026-10-28 | Feature bits are runtime gates, not per-feature PSO variants; unknown/reserved keys fail before the registry. **Superseded 2026-10-29 by OV4a** | Prevents an unmeasured variant matrix; leaves K4 specialization behind the same `ShaderKey` if measurements justify it |
| 2026-10-29 | OV4a specializes the five validated feature bits as function constants, keys the PSO registry by `ShaderKey::hash()`, caps variants at 32 per entry, and makes threadgroups per-PSO; a bit the entry does not consume is rejected | The key space was already closed, so specializing it removes branches without widening the API; the cap and compile-ms stats make the variant cost explicit, and unconsumed bits cannot silently multiply PSOs |
| 2026-11-03 | Replace the Metal-side `ShaderProgram` interpreter with source generation. `emit_shader_program_msl()` lowers the compiled node graph to straight-line MSL; OSL and node-graph programs share content-addressed names (`osl_<role>_<hash>`, `tp_<role>_<hash>`) and only then compile | The interpreter was dead code: the transport never bound an opcode buffer, and a stack machine in the kernel contradicts the source-generation model used by OSL and the phase-0 evidence. Content hashes make identical graphs dedupe while document/material names stay diagnostic |
| 2026-11-03 | Landed the in-process compile + dispatch probe for generated node-graph programs: `gpu_shader_program_eval()` compiles the emitted `tp_surface_<hash>` artifact with `newLibraryWithSource:`, self-links the `[[visible]]` entry via `MTLLinkedFunctions`, and evaluates it on the live device against the CPU oracle (`tests/shader_gpu_smoke`). The 2026.11.03 carve (`the external observation archive (10)`) confirmed the model — every vendor program ships precompiled and dispatches by stable name/hash. Also landed `docs/upgradesplan.md` (rendering-experience queue from the 2026.11.03 examine set) and external observation 10 | Design 29 §2.4's "only then compile" had no runtime seam; now the full emit → compile → link → dispatch → oracle-parity chain runs in `build.sh --test`, cached by content hash, and the transport-linked M2 dispatch is the only remaining compiler slice. The carve data is structural evidence only: no vendor bytes enter the repository |
| 2026-11-03 | Full `build.sh --test` for the first time since the shader-slice work: one failure — `golden_smoke` `runtime/imported1.mrx` hash. Attribution probes rebuilt the engine with identical fixture bytes in three code states (`8e188eb`, the golden's own registration commit; `52201c3` HEAD; the uncommitted 2026-11-03 tree): all three render `0x018095201c7befc4` while `demo`/`materials` match their registered hashes, so the estimator is unchanged and the cause is the untracked `runtime/imported1.mrx` fixture itself, re-imported from `example1.lxo` with the current decode. Golden reset `0x523e18ba984c03ad` → `0x018095201c7befc4`, pre-change baseline kept in design 34 §4. Also landed: the app Render options now routes a `Samples` edit through `set_scene` (LM4 film continuation / covered re-target, no restart — the "spp makes the live render flicker" report), the footer hides the finished-state progress bar, and the missing `library/scene-mesh/Geometry/cube.obj` the bridge names was materialized from the core baked unit cube | A golden reset must be deliberate and attributable; the probe isolates fixture data from estimator code rather than re-baselining on faith. The spp edit is a cheap live re-target — the reference re-targets `FinishedSpp`/`SamplesToDo` on the same film, and teto's LM4 path already implements exactly that behavior; the app was simply not using it. `pathtracer_smoke` gained a final-budget continuation pin (`4 → 8` spp, `restart_scope=continue`), and the covered re-target label split (`spp` vs `post`) keeps the LM2 vocabulary honest |
| 2026-10-29 | OV4b replaces the flattened `float4` image stream with one mipmapped `MTLTexture` per image in a tier-1 `ImageTextures` argument buffer (transport 14 / caustic 11, cap 64), sampled with MSL `constexpr sampler`s at explicit `level(0)`. The CPU manual bilinear path remains the oracle and the filtering delta is a bounded parity case. OSL (OV5) moves after the OV6 publish handoff | Hardware filtering is the point of the slice, but a different image must be measured, not assumed: the bounded delta keeps the oracle gate meaningful. Host samplers were rejected because tier-1 argument-buffer sampler indices are flat/offset by the texture count on this device, and explicit LOD is required in a divergent kernel. OSL is the largest new runtime surface and must not compete with the remaining measured publish path |
| 2026-10-28 | The generated manifest is the binding truth; `shader_contract.h` is the compile-time truth; both are checked at init and in smoke tests | Reflection alone cannot prove C++ layout, and hand-copied bindings drift; the pair makes drift a build/init failure |
| 2026-10-28 | Binary-archive cache rejected; shipped cold start is 0.45–0.9 ms | A serialized cache would add versioning/flush failure modes to optimize work that is already invisible in a launch |
| 2026-10-27 | Metal is the CLI default with CPU fallback; `--cpu`/`--gpu` override | The app is a GPU renderer, but headless/CI paths stay honest and runnable. Superseded 2026-10-28 by the Metal-only decision (CPU is the hidden oracle) |
| 2026-10-27 | Progressive view dispatches one sample per pass initially; the Metal path now batches four samples per dispatch (2026-10-28) | Immediate visual feedback; batching cuts command buffers without changing the sample stream (doc 01) |
| 2026-10-27 | `SunLight.direction` = light-travel direction; invert once to to-light | Matches common directional-light assets (downward vectors = sun above); one conversion point |
| 2026-10-27 | Shadows test all renderable shapes; bias `1e-3` | Direct sun must respect meshes/planes, not just the analytic sphere |
| 2026-10-27 | Sun intensity is a linear multiplier (drop Phase 1 `×4`) | The knob should mean what it says; demo retuned to match |
| 2026-10-27 | TGA descriptor marks top-left origin | The writer emits rows top-down; viewers were showing flipped images |
| 2026-10-27 | One `Material` item with a `model` string enum | Matches the architecture's "one item type, many behaviors" pattern |
| 2026-10-27 | Shapes carry a material slot index; plan dedupes by value | Kernel never walks the graph; CPU/GPU share one resolved table |
| 2026-10-27 | Unsupported texture/model/projection/noise family = plan error | Honesty contract: no silent constant fallback |
| 2026-10-27 | Checker uses scene-space transform; plane hits pin the plane axis | Stable parity at y=0 without faking UVs |
| 2026-10-27 | Deduped `Texture` table with integer kind dispatch, separate from `Material` | Keeps material slots small and makes image/noise families additive |
| 2026-10-27 | Scalar texture channels read the evaluated texture's red component | One evaluator for color and scalar; scalar channels fill all components |
| 2026-10-27 | Noise is tetopath's own PCG value/fBm family | Clean-room math, bit-identical CPU/GPU hashing; no Procedural-equivalence claim |
| 2026-10-27 | Post runs on the host over linear HDR; no tonemap in the transport kernel | One implementation, CPU/GPU post identity, and the display stage stays replaceable |
| 2026-10-27 | Post effects are scene items; only exposure/display/dither-gate live on `KernelSettings` | Keeps the kernel-knob vs layer-stack rule from the architecture docs |
| 2026-10-27 | Phase 4 stack order is fixed (NR → hot pixels → clamp → CA → flare → display → dither) | Deterministic output now; user-arrangeable order is an open question, not a silent guess |
| 2026-10-27 | `sRGB` display keeps the legacy `pow(x, 1/2.2)` encode | Preserves Phase 1–3 images; switching to the piecewise curve is a separate, visible change |
| 2026-10-27 | ACES display uses tetopath's implementation of the public Narkowicz fit | Clean-room math with published anchors, not a vendor LUT |
| 2026-10-27 | `the analysis workspace` kernel-archive counts (10,851 metallibs / 52,867 entries / 317 names / 50 variants per kernel-program name) supersede the older 7,248/207 guide inventory | The full container walk is authoritative; mixing counts is a docs error |
| 2026-10-27 | Kernel-family and launch evidence is used structurally only | `the analysis workspace` contains vendor binaries and pseudo-C; tetopath records roles/counts, never IDs, bytes, or decompiled bodies |
| 2026-10-27 | AOV set is `beauty`, `normal`, `depth`, `material`, `albedo`; the set is closed | The current transport can produce these honestly without UV/object/motion inputs |
| 2026-10-27 | Post/display applies to beauty only; data passes are raw linear float | Matches the observed raw-pass vs output-AOV-layer split and prevents tonemapped data |
| 2026-10-27 | AOV storage is an additive `outputs[].passes` extension, with fusion into `render_sample` first and an info-channel kernel as the split trigger | Keeps v1 compatible and parity simple; the reference's separate info mode is the future seam, not a prerequisite |
| 2026-10-27 | `KernelSettings.mode` starts with `PathTracing`; `DirectLighting`/`InfoChannel` are reserved and fail loudly | A mode is a transport program; no silent fallback to path tracing |
| 2026-10-27 | Float data passes require a float writer; 8-bit TGA is not an AOV | Depth/normal/material data would be dishonest at 8 bits |
| 2026-10-27 | `.tga` beauty is display-referred post output; `.exr` beauty is raw linear HDR | A linear plate must not bake in exposure/display; the look stays available as TGA |
| 2026-10-27 | Parity is per-slice and per-buffer, recorded in `docs/design/07-parity-roadmap.md` | A new mode/pass changes the launch contract; it needs its own gate, not inherited beauty confidence |
| 2026-10-27 | Adaptive sampling is a luminance relative-standard-error gate, opt-in (`adaptive=false` default) | Preserves every pre-4c image; the demo opts in, and the reference's default-on is recorded rather than silently inherited |
| 2026-10-27 | Adaptive parity is the exact per-pixel sample-count map, not an image tolerance | The count is categorical; the same seeds and stop rule must choose the same pixels on CPU and GPU |
| 2026-10-27 | AOV resolve divides by each pixel's actual count | Data passes must not be scaled by a budget some pixels never used |
| 2026-10-27 | Live updates use a whole-document fingerprint (numbers, strings, links, outputs, order) and a restart, not per-channel listeners | One code path for every mutation; strings close the observed reference gap; over-restart is safe, a missed change is not |
| 2026-10-27 | A live restart cancels cooperatively and joins before starting the next generation; every publish rechecks the generation | No stale frame may overwrite a newer one, and the scene may be edited while a render is in flight |
| 2026-10-27 | The render worker owns a `clone_scene` copy, not a reference to the app scene | `Scene.by_id` holds raw item pointers, so a plain copy is unsafe across threads |
| 2026-10-27 | Lifecycle state lives in the portable `RenderSupervisor`; the AppKit seam only marshals callbacks | Makes start/restart/pause/resume/testable headlessly and gives the CLI one lifecycle to reuse |
| 2026-10-27 | Pause/resume use a shared `RenderControl` checkpoint, not a transport-specific flag | CPU and Metal obey the same cancel/pause contract; cancellation stays terminal and pause stays reversible |
| 2026-10-27 | Supervisor callbacks pass status **by value** and report frames in display space | An embedder may enqueue the status into a block/task; the app never re-applies post |
| 2026-10-27 | A display token (not just the generation) guards queued app callbacks | A joined worker can still have blocks in flight; the token makes late UI updates impossible |
| 2026-10-27 | The settings form is a portable knob catalog + `KernelForm`; AppKit only renders the table | Panels stay data-shaped and headless-testable until the declarative file lands |
| 2026-10-27 | Form ranges are subsets of the plan's accepted ranges; every producible value must render | The plan stays the sole validator; the UI cannot author a scene that fails loudly |
| 2026-10-27 | Linked kernel channels are read-only in the form | Linked-wins is the graph contract; editing an overridden channel would restart without changing the render |
| 2026-10-27 | `mode` is read-only in the form | Only `PathTracing` is implemented; reserved modes stay loud failures instead of menu items |
| 2026-10-27 | A form edit writes the document only; the live fingerprint/restart path renders it | One update path shared by keys, form, and the node editor |
| 2026-10-27 | Form reset uses the documented plan defaults, not the authored scene values | "Reset" means back to the documented default, and the change is visible as one restart |
| 2026-10-27 | The node editor is a view/editor over the same scene document, not a second graph store | Programming a parallel graph would let the two disagree; the live fold already handles restarts |
| 2026-10-27 | The editor exposes a closed port table, not every channel | The plan consumes only material→shape and texture→material links; offering more would author refusals |
| 2026-10-27 | Node layout is computed (family columns, document-order rows), never stored | The native format has no layout fields; layout must not change the document or its fingerprint |
| 2026-10-27 | Linking a connected input replaces its incoming link, after validation | One incoming link per channel is the document contract; replacement is predictable and visible |
| 2026-10-27 | The editor has no cycle check because the port table is a DAG by construction | A check no public edit can reach is dead code; nested-texture rejection is still required by the plan |
| 2026-10-27 | The app opens the material showcase; `tetopath demo` keeps the analytic demo | The graph pane needs links to show, and the demo scene has none |
| 2026-10-27 | The graph keeps a fixed 320 pt height at the bottom of the left column | Resizing grows the image; deterministic graph geometry should not jump with the window |
| 2026-10-27 | Core validation messages are ASCII (`->`); the AppKit seam converts UTF-8 strings | `%s` in NSString formatting uses the system encoding, and the core stays portable/terminal-safe |
| 2026-10-27 | The CLI starts a supervisor generation; one portable file stage owns output policy | One lifecycle for app and CLI; backend/render/post/file selection cannot drift into two copies |
| 2026-10-27 | The supervisor hands the final linear frame + requested AOVs through an optional result callback, after the last display frame and before `kDone` | File output needs raw HDR; the app keeps its display-only callback and compiles unchanged |
| 2026-10-27 | Auto-fallback is reported in `SupervisorStatus.warning`, not as a failed generation | The render succeeded on CPU; the CLI prints the reason, the app ignores it, and `kMetal` failures stay loud |
| 2026-10-27 | EXR beauty never resolves post; only the TGA branch builds post settings | A linear plate must not fail on display knobs it does not use, and must not bake them in |
| 2026-10-27 | Mesh intake dispatches by extension (`.obj` / `.gltf` / `.glb`), and OBJ uses fan triangulation + geometric normals while ignoring file materials/UVs | One baked `Mesh` contract for both backends; no silent format guessing; transforms/UVs stay an explicit future change |
| 2026-10-27 | The Utah teapot is a repository test fixture | A 35k-triangle real mesh catches BVH/flattening/data-pass regressions without a vendor asset |
| 2026-10-27 | LXOB import translates only node families with a native consumer (Material, TexConstant, Camera, SkyLight, MeshRef) and writes the rest to an `.import.json` report | Honesty contract: unsupported subdivision/displacement/round-edges/scratches/UVW/transform stay visible, never silently approximated; geometry itself now lands as a real `MeshRef` |
| 2026-10-27 | The `.lxo` path is one bundled `tools/import_lxo.py`, called by the CLI and the app File menu | One translation implementation, testable headlessly; the app adds document staging and lifecycle, not a second parser |
| 2026-10-27 | Play/Pause and Auto/Metal/CPU live in the settings pane as supervisor-config controls, not scene channels and not menu items | The render lifecycle already owns pause/resume/backend; duplicating it in the document would create a second source of truth, and the menu sketch shipped half-wired actions |
| 2026-10-28 | Remove the Play button and backend popup from the app; `start_render` uses `kMetal` with no CPU fallback, and the space bar keeps pause/restart | The controls only mirrored the supervisor and the user asked for them gone; the Metal-only start makes a missing device an honest error instead of a silent CPU render (demoted 2026-10-28, doc 29 §0.3) |
| 2026-10-28 | Translate `cmOctaneMatStandardSurface` as a second native `Material`; only `baseColor` has a native texture input, so other linked colors fold to inline values with inert source pins | CSV attribute meanings make the scalar/color mapping defensible, and inert pins keep the source edges visible instead of silently dropping them; the material is not linked to a shape, so fixture rendering is unchanged |
| 2026-10-27 | B1a transmission is a weight-blend: `transmission` picks the glass lobe (Fresnel reflect / Snell refract) vs the legacy bounce, so the weight keeps a continuous meaning from 0 (legacy, bit-identical) to 1 (pure glass) | Preserves every pre-B1 image at the default and makes partial weights honest instead of a hidden switch |
| 2026-10-27 | B1a glass is perfect-specular; Beer's law uses the observed zero rule (`depth = 0` ⇒ constant tint); single-level medium tracking, no nested dielectrics | Smallest mirrorable formula set for CPU/GPU parity; rough refraction and IOR tracking are later slices with their own gates |
| 2026-10-27 | `fakeShadows` is a binary pass-through for shadow rays (bounded 4-step re-trace); transmissive channels are inline-only in B1a (links fail the plan) | Matches the observed "ignoring refraction" semantics without tinted shadows; the honesty contract rejects what the slice does not evaluate |
| 2026-10-27 | B1b dispersion adopts the observed shape (mode enum + one coefficient + scale) with tetopath's own wavelength policy: 8 fixed bands, per-band RGB gains normalized to average white, Cauchy pair derived from (n_d, V) at plan time | One formula in both backends, `ior` keeps its n_d meaning in both modes, and white light stays white on average; the reference's separate B input is a recorded simplification |
| 2026-10-27 | A hit on any surface other than the tracked medium's boundary ends the medium (with its wavelength band) | Implements the documented single-level simplification; leaving the state stale would apply Beer absorption to segments outside the glass |
| 2026-10-27 | Terminator policy separates concerns: BRDF evaluation may use the smooth shading normal, while ray construction, the light-visibility gate, and the refraction side tests stay geometric | Shadows rays are only traced for sun-facing points and never offset along `sn`, so the smooth terminator cannot self-intersect by construction |
| 2026-10-27 | Oren-Nayar adopts the published A+B simplification with tetopath's own `sigma = roughness * pi/2` mapping; the energy-preserving variant is not adopted | Smallest mirrorable formula set, `roughness = 0` stays bit-identical to Lambert, and the crisp control lives in the recorded simplification |
| 2026-10-27 | Smooth shading normals are angle-weighted welded vertex normals computed at BVH build time; no break-angle threshold and file normals stay ignored | Computing inside `build_bvh()` means baked transforms re-derive consistent normals for free, and mesh intake keeps one baked contract |
| 2026-10-27 | The `normal` AOV stays geometric even under smooth shading | Data passes describe geometry; the shading normal is a look decision, not data |
| 2026-10-27 | Sheen is one tetopath-own bounded grazing lobe; the observed separate fuzz layer is not adopted as a second lobe | Same weight/color/roughness shape; one roughness-controlled lobe covers the role until a measured need for two layers appears |
| 2026-10-27 | Sheen and coat evaluate against the direct sun only, like the existing GGX lobe; coat darkening also scales the legacy bounce throughput | Matches the transport's existing lobe scope, adds no RNG draw, and keeps default output bit-identical |
| 2026-10-27 | `coatDarkening` is tetopath's own linear attenuation `1 - coat * coatDarkening` over every layer under the coat | The observation names the knob but not its falloff; an explicit linear rule is mirrorable and testable instead of guessed vendor semantics |
| 2026-10-27 | B2b layer channels are inline-only; texture links fail the plan | Keeps the slice's parity surface small; the coat's bump/normal *inputs* landed separately with B3, while textured sheen/coat colour/roughness remains a later slice |
| 2026-10-27 | File → Import Scene… runs the bundled `tools/*.py` translators from `Resources/` in a child process | One translation implementation for app and CLI; a malformed source or a Python failure cannot take the renderer down |
| 2026-10-27 | GUI imports stage under `~/Library/Application Support/tetopath/imports/` and reuse the CLI/dump swap path | Source directories may be read-only; the `.import.json` report lands beside the staged `.mrx`, and the document swap keeps one live-fingerprint restart path |
| 2026-10-27 | The File menu carries only Import Scene…/Export Scene…; no Render menu | The earlier Render sketch had selectors with no implementations; supervisor actions already live on the pane's Render row |
| 2026-10-27 | LXOB geometry is recovered as a sidecar OBJ control cage + `MeshRef`, not a new inline scene geometry format | Reuses the existing OBJ/UV intake and keeps one mesh path; the cage keeps its quads for Catmull-Clark, and displacement remains an explicit later slice |
| 2026-10-28 | Catmull-Clark is evaluated at plan time from the OBJ control cage; `MeshRef.subdivisionLevel` (0–8) comes from the source layer's refinement | One baked triangle path shared by CPU and Metal, with no backend-specific subdivision; n-gons and per-corner UV seams survive intake, and unsupported `SUBD`/creases stay reported |
| 2026-10-28 | Pixar OpenSubdiv 3.8 is the Catmull-Clark runtime (`SCHEME_CATMARK`, `VTX_BOUNDARY_EDGE_ONLY`, `FVAR_LINEAR_NONE`); the in-tree evaluator stays as the parity oracle and as the `TETOPATH_SUBDIV=native` opt-out, and a non-manifold rejection is reported before falling back to it | The next subdivision requirements (creases, limit surfaces, adaptive refinement, Loop) are exactly what the native evaluator does not implement; owning the scheme forever was the real cost. `libosdCPU.a` is static, so the app bundle has no dylib and no `@rpath`, and the double-precision primvar refiner keeps the parity gate at `1e-9` |
| 2026-10-28 | The diffuse bounce hemisphere follows the interpolated shading normal on smooth meshes; the shadow gate stays geometric and the terminator band fades through `ndl_sn` | Subdivision surfaces were still shaded by tessellation facets because sky/indirect sampled around the geometric normal; this makes the limit surface display smoothly without changing RNG draws or the normal AOV |
| 2026-10-28 | VMAD per-corner UV overrides are written as extra `vt` entries in the sidecar OBJ | Seam corners keep distinct UVs through intake and subdivision without adding a second mesh format |
| 2026-10-28 | The source's render-time subdivision switch is translated as `MeshRef.renderSubdivision` consuming `KernelSettings.maxSubdivisionLevel`; the bake uses `max(authored, ceiling)` uniformly and refuses a ceiling above 8 | The bridge switch means "refine the frozen surface again in the renderer", so the ceiling becomes a real bake level instead of a diagnostic; adaptive refinement stays reported as a simplification, and an unusable ceiling fails loudly rather than silently under-tessellating |
| 2026-10-28 | A displaced `MeshRef` spends the render-time ceiling on adaptive edge splits instead of uniform Catmull-Clark: an edge splits when its displaced midpoint deviates from the midpoint of the displaced endpoints by more than the tolerance, marks are shared across the welded edge, and a depth cap plus a 200,000-triangle budget stop the pass whole | This is the displacement-specific part of the reference's adaptive refinement: detail lands where the height field needs it, the closed mesh stays watertight with no T-junctions, and the budget/depth limits are reported instead of being claimed as convergence; feature-adaptive Catmull-Clark and per-hit displacement remain out of scope |
| 2026-10-29 | The `Displacement` node carries UV-set identity, LOD, filter/radius, system, map type, and clamp; the plan rejects a second UV set, duplicate displacement links, unknown LOD/filter values, the legacy `Normal` system, and vector maps; `PlanMesh` reports the resolved sampling fields; the LXOB importer translates `levelOfDetail`/`filterType`/`filtersize`/`quality`/`clamp` and the chain's `UvwProj.uvSet` | `design/38` separates the nine levels instead of inventing a container node: LOD is a detail bound (not a built map), Gaussian is a post-sampling approximation, and the fixture's nested UV→scratches→displacement→material chain now lands with its sampling contract explicit |
| 2026-10-27 | `SupervisorConfig.base_dir` carries the document directory to `RenderOptions`; the CLI derives it from the scene path and the app from the open document | `MeshRef.meshFile` stays a portable relative basename, yet the staged/app and CLI renders find the sidecar from any cwd; an empty `base_dir` preserves every existing cwd-relative scene |
| 2026-10-27 | Export Scene… copies relative `MeshRef` sidecars that exist beside the source document | A scene exported to another directory must still load its geometry; absolute paths would break portability, and a document-only export would silently lose the mesh |
| 2026-10-28 | The project, C++ namespace, headers, binaries, app bundle, and docs are named `tetopath`; the scene format string is `tetopath-scene` | The rename is repository-wide and mechanical; the format string moves with the CLI/importer that write it, and the version stays 1 |
| 2026-10-28 | Sun visibility is a per-shape any-hit query: fake-shadow transmissive shapes are skipped and opaque meshes use a boolean BVH walk, replacing four full closest-hit scene passes | The documented binary `fakeShadows` semantics are unchanged; the rewrite removes four scene walks per shadow ray and avoids shade-time normal/UV work on shadow hits |
| 2026-10-28 | Constant shading work moves out of the per-sample loop: sun/sky intensity is folded on the host, the specular and coat lobes share one half vector, Lambert-only hits take a fast path, `x^5` replaces `pow`, and the Metal frame carries `1/resolution` | CPU and Metal keep the same formulas; `gpu_parity` (564 checks) and the image gates show no regression, and the Metal progressive path batches four samples per dispatch |
| 2026-10-28 | The primary-ray `CameraBasis`/simd specialization is retired with its `matrix_smoke` gate and design doc 16; the sample loop keeps one scalar path with the half-FOV tangent pre-scaled into the basis | One arithmetic path keeps the CPU/GPU mirror explicit and removes a platform branch; the direction is still two muladds plus normalize, and the camera contract is unchanged |
| 2026-10-28 | B3 detail maps are tangent-space only: a non-constant `bump`/`normal`/`coatingBump`/`coatingNormal` must use UV projection, and detail textures sample linearly | The mesh contract has UVs but no object/world normal spaces; rejecting the mismatch is honest, and a gamma-decoded height or tangent normal would be corrupted |
| 2026-10-28 | The tangent frame is rebuilt per hit from the triangle's UV derivatives and orthonormalized against the shading normal; analytic shapes and UV-less meshes keep the geometric normal | One frame shared by CPU and Metal with no extra mesh attribute; the piecewise-constant-frame seam trade-off is recorded in `docs/architecture/13-bump-normal-maps.md` |
| 2026-10-28 | `bumpHeight` is a signed surface-height scale (negative inverts) and the `coatingBumpHeight` default is the base `bumpHeight` | The source treats height as a signed quantity; the fixture has no separate coating-height attribute, so the shared default is explicit rather than invented |
| 2026-10-28 | Bump is applied before the normal map; a flat `(0.5, 0.5, 1.0)` normal map returns the current normal bit-for-bit; an unperturbed coat keeps the pre-B3 shared half-vector path | Default and flat-map scenes stay bit-identical to pre-B3 output, so the B2b parity images and the sample stream are untouched |
| 2026-10-28 | The Metal `Material` slot grows to 176 bytes (one `detail` float4 + four texture indices); detail strength/scale channels are inline-only | The four values pack without changing existing offsets, and the contract header, MSL `static_assert`, and `entries.json` all move together |
| 2026-10-28 | Display publishing is wall-clock gated: `SupervisorConfig.publish_interval_ms` (app 30 ms; `0` = every batch for the CLI/gates), first and last frames always publish, and an unchanged `(generation, samples)` key is suppressed | Publishers should scale with time, not pass count; the reference's viewport interval is a user-visible cadence, and keeping `0` as the structural default preserves every existing callback count and parity gate (`23-progressive-publish.md`) |
| 2026-10-28 | The progressive transport encodes batches without a host wait, resolves the film only at publish boundaries, and caps un-waited command buffers at 8; `publish_interval_ms = 0` still resolves and waits per batch | The per-pass `waitUntilCompleted` + film copy dominated Metal wall time; boundaries keep adaptive counts and pixels exact while letting the host encode ahead (~3.6× at 640×360, doc 23) |
| 2026-10-28 | A shader library is a catalog of scene-shaped subgraphs, not a second document; adding an entry copies items/links into the live scene with fresh ids and a `libraryEntry` marker | The scene stays the one graph store, the live fingerprint restarts through the normal edit path, and the catalog can be loaded/merged without touching document semantics |
| 2026-10-28 | The importer folds detail-map projections to UV and records the fold; an explicit XYZ/object projection is not a hidden pass-through | B3 detail maps are tangent-space only; a UV-less bump/normal would fail the plan after the library looks successfully imported, and the report keeps the loss visible |
| 2026-10-28 | Library entries are never auto-assigned to a selected shape; Add appends material/texture nodes and the user links `Material.output` | Assignment is a graph edit with a visible port contract, and guessing a target would create a second, implicit link path |
| 2026-10-28 | The library catalog lives in app state for the session and is not serialized into `.mrx` | A document should carry the materials it uses, not a vendor catalog; persistence needs its own resource/versioning contract |

| 2026-10-28 | The publish path owns a per-generation `PostWorkspace` and display staging buffer, sized once; no file I/O, path building, or scene evaluation runs per frame | Steady-state publish must not allocate or touch the filesystem; the display sink stays a copy-only seam (doc 23 P3) |
| 2026-10-28 | The render camera lives in a right-pane `Camera` tab beside `Kernel`; the bottom bar selects the tab instead of opening a popover | The camera is document state like kernel settings, so both forms share one surface, one sync path, and no transient window |
| 2026-10-28 | Numeric form fields accept ↑/↓ nudges by the catalog `step`, with ⇧ = 10× and ⌥ = 0.1×; int fields stay whole-numbered | Sliders span the whole range and feel coarse on lens/framing values; keyboard nudges give repeatable fine control without adding another control to every row, and each nudge uses the normal document-edit path |

| 2026-10-28 | Navigation uses ⌥ (Option) as its modifier; ⌘ chords fail closed to the responder chain | macOS shortcuts keep working, and the required professional map is exactly the one users asked for; remapping stays data-driven |
| 2026-10-28 | Trackball is an arcball quaternion around a pinned pivot, not a yaw/pitch orbit; horizon lock is opt-in and applied after release | Free multi-axis rotation including roll is the requirement; a fixed pivot and quaternion avoids flips and gimbal-like behavior |
| 2026-10-28 | The view camera is transient and reaches the renderer through `CameraOverride`; only Apply view writes the document | Navigation must never mutate production camera transforms or geometry, while preview and final renders still see the current view |
| 2026-10-28 | Clickable Orbit/Pan/Zoom tools supplement (never replace) modifier bindings; modifier drags always win | Mouse-only discovery and trackpad users need visible controls, but the documented Option map remains the authoritative shortcut surface |
| 2026-10-28 | OSL is adopted as a first-class authoring language, compiled to MSL and executed on the GPU; `oslc` is an authoring/build dependency, never a runtime link; the CPU reference runs real OSL for tests only | Running new programs without a rebuild is the reason to have OSL; the `.oso` boundary keeps zero third-party runtime libraries, and the OSL implementation itself becomes the parity oracle (`docs/design/29-osl-gpu-compiler.md`) |
| 2026-10-28 | The first OSL consumer is an animated Mandelbulb rendered as an `OslSdf` sphere-traced shape, not a meshed bake | It is the workload that is not viable per-hit on the CPU, and it exercises compile, dispatch, uniforms, animation, and shadow rays before closures are required |
| 2026-10-28 | Metal is the only render backend: OSL emits MSL, there is no SPIR-V/GLSL path, and the CPU transport is a test oracle / OSL reference rather than a selectable backend | A second shading target and a CPU fallback both hide feature gaps; one backend makes parity mean oracle-vs-Metal and turns every MSL restriction into a named OSL tier. The demotion landed the same day: app/CLI start `kMetal`, `--gpu` is rejected, and `--cpu` is the hidden oracle (`docs/design/29-osl-gpu-compiler.md` §0.3) |
| 2026-10-28 | GPU compute work is measurement-first and structural: fix the host/GPU boundary, memory layout, and specialization before sampling or denoise | The steady-state publish path still drains the GPU and copies the film to the host, so shader-level wins cannot be measured until the boundary and traffic are fixed (`docs/design/30-gpu-compute-optimization.md`) |
| 2026-10-28 | The render-core overhaul follows the bench lab's measured ranking: fused megakernel + hardware traversal + inline shadows, with hardware traversal first and no production wavefront/split-shadow path; sequencing amended to OV0–OV6 in doc 34 | The lab measured fused/hardware/inline winning every scene (2.45–6.33× over software mega), wavefront at 0.32–1.07× of software mega, and split shadows 1.43–1.54× slower; tetopath already has the fused loop but not hardware traversal, compact geometry, or a >16-light model (`docs/design/34-overhaul-phase-plan.md`) |
| 2026-10-28 | `Mesh::build_bvh()` allocates both children contiguously before recursing; the previous resize-then-`nodes.size()` order could point a split past the array and share/orphan subtrees | The new BVH audit found the defect. It is a correctness fix, not an estimator change; the three golden fixtures were already reachable under the old builder, so their software hashes were not reset (`tests/bvh_audit.cpp`, `docs/design/34-overhaul-phase-plan.md` §4.0) |
| 2026-10-28 | GPU geometry is `TriGeom` 48 B (positions) + `TriShade` 128 B (shading), emitted in BVH leaf order with a 32 B node; one retained primitive acceleration structure is keyed by a position-stream hash | Traversal reads 48 B instead of 192 B, `order[]` is gone, and progressive publishes reuse the AS. The geometric normal is derived, so the position record stays 48 B (`docs/design/34-overhaul-phase-plan.md` §4.0) |
| 2026-10-28 | Dropping a library material on a shape reuses the entry's live root and replaces the shape's `material` link; it never duplicates the material or stacks links | One material per shape keeps the plan unambiguous, and reuse makes repeated drops a reassignment rather than catalog growth (`docs/design/32-integration-todo.md` §3) |
| 2026-10-29 | The spectral photon tracer was an opt-in experimental second transport, not the production OV3.5 caustics path; it ran after the beauty pass and was limited to one analytic sphere, one plane, and one light | A preview must not silently replace the estimator or claim physical correctness; OV3.5 owns production dispersion and refractive caustics. The experimental kernel was removed on 2026-11-03, leaving path tracing as the app's only render transport |
| 2026-10-30 | The Procedural-named noise families enter as `TexNoise` families behind the existing texture seam, reimplemented per public definition, not as new node types: `BoxNoise3d` and `CellNoise3d` first; the family id rides the already-existing `Texture.b.w` lane, so the 112 B record and contract version do not change | The seam already carries a closed family id and an fBm parameter block, so a texture-family addition needs no struct growth; the remaining names are recognized and refused by name until their slot semantics are fitted against probe tiles (`docs/design/04-materials.md` §TexNoise) |
| 2026-10-30 | OV3.5 lands as an opt-in caustic photon map that partitions transport with the fused camera pass: photons travel the existing Fresnel/Snell/TIR/Beer/8-band Abbe state machine, deposit only on Lambert receivers reached after at least one delta event, and a shared radius gather runs on the CPU oracle and `trace_caustic_photons` on Metal. De-dup disables only the emitter/environment gathers the map actually replaces; v1 emits from the OV3 table plus the legacy sun and leaves the environment gather live | Partitioning, not additive light, is what keeps the estimator unbiased where both densities exist. Environment photons would require suppressing a transport the map does not yet sample, so they and the white-furnace energy gate are deferred to OV3.5b rather than claimed. The feature is correctness-first and opt-in, so default-off golden hashes stay valid (`docs/design/36` §0, `docs/design/34` §4.0e) |
| 2026-11-02 | OV3.5b emits environment photons at a fixed budget share (0.25 when the table also emits, all of it when the environment is the only emitter), sends them as uniform-direction parallel beams from the scene bounds, and suppresses the camera-side environment gather only when `caustic_map_has_environment` is true; the default stays off and the radius stays 0.004 | The fixed share keeps `N_env + N_table` exact and the flux denominator explicit without a host-side environment integral. Gating suppression on the map's actual emission keeps black/absent skies on the path estimator. The first radius sweep shows falling variance with no band-mean bias, but it does not expose hotspot blur, so it does not justify a default change (`docs/design/36` §0.1, `docs/design/34` §4.0f, `bench/tetopath_results/2026-11-02-ov35b`) |
| 2026-11-02 | LT1 adds per-bounce-class budgets (`maxDiffuseDepth`/`maxGlossyDepth`/`maxSpecularDepth`, `-1` inherits `maxDepth`) and `pathTerminationPower`; `Frame` grows 384 → 416 B. Class budgets stop only the continuation after the current vertex's NEE/emission/gather. Roulette survives with probability `p = clamp(luminance^power, 0.05, 1)` and divides throughput by `p`; `0` takes no RNG draw | Defaults off make the feature a strict superset of the historical transport, and the compensation is what makes termination variance redistribution rather than silent darkening. The CPU oracle and MSL kernel use the same event classes and draw positions, so parity remains the estimator check (`docs/design/58` §1, `the external observation archive (09)` §1) |
| 2026-10-30 | The Render workspace's bottom pane is `Teto Nodes`, a read-only projection of the live render snapshot through `layout_graph()`, keyed by the bridge generation; `Texture Graph` and `Geometry Graph` stay tabs | One snapshot, two views: the graph cannot disagree with the image about which material is linked. The generation key survives the allocator reusing a freed snapshot address, which a pointer key would not (`docs/design/39-phase5-material-node-editor.md` section 3.2) |
| 2026-10-30 | A shader-tree override is a native `MaterialOverride` node on the material chain (`Material.output -> override.material -> shape.material`), drawn as a cog row in the Shader Tree; it replaces only the channels it authors and inherits the rest, and `enabled = false` is an exact pass-through | The Shader Tree and node network must not disagree about what shades a surface, so the override is one node with one plan path instead of a parallel per-surface table. Partial replacement keeps the base reviewable while the cog shows exactly what changed (`docs/design/46-host-shader-tree-integration.md` section 16) |
| 2026-10-30 | Hardware shadow queries use any-hit only when no mesh material can pass a shadow ray; `Frame.gi_clamp` bit 2 is set from the shared `fakeShadows` gate, and the advance-and-continue loop remains for fake-shadow meshes. Delta lights with zero softness trace one shadow tap, and non-finite transport is dropped in both CPU and MSL | The bench lab left the any-hit/opaque-structure question open; when every first hit blocks, the boolean answer is identical, so the loop and payload fetch are pure ovtetoad. The tap and finite guards are image-neutral on finite paths and keep the CPU oracle in lockstep; no timing is claimed without the OV0 prewarm/interleave protocol |
| 2026-10-31 | The Teto product app is render-only: the `Render` workspace, its tab bar, `Teto Render`/`Teto Render Settings`, `Teto Nodes`, and `Render Options` are the surface; stock tetogui windows are hidden, unmenued, and not restored, and the `Physics` label is reserved for its own tab. Map layers follow the multires layer model (`base + baked + sum(enabled layer * opacity)`) with a native `tetopath-map` envelope and no vendor import | One app, one readable surface: the render product must not compete with the stock modeling editor. Keeping the stock window classes compiled until their services are decoupled avoids null-pointer churn, and the map model reuses the multires refusal and bake rules instead of inventing a second layer semantics (`docs/design/48-teto-milestone.md`). The render-only surface was superseded the same day: the Teto app is now the full editor wearing the Host 17.1 shell (`docs/design/49-teto-host-app-shell.md`) |
| 2026-10-31 | The viewport and modeling backends are portable C++17 modules before any pane is wired: `gl_viewport` plans draw path/buffers/material program from observed AGL/Gnz vocabulary, and `model_tools` owns the 63-tool catalog, the 40/12/5 operator families, the ordered stack, and the tool protocol. The AGL material plan binds `PlanMaterial` with deterministic texture units and refuses a sampled texture without texcoords | A menu must not become the first place a draw or operator policy is invented. The catalogs are closed, unknown tokens are loud errors, and `bake()` only finalizes bookkeeping; the material half follows the AGL shader/texture evidence instead of a second material model (`docs/design/50-gl-and-model-tools-backend.md`) |
| 2026-11-01 | The Procedural noise contract grows to two closed ids: `NoiseType` names the nine contract groups (one per distinct mangled tail; corrects the plan's predicted eight) and `NoiseFamily` names the 35 authored shaders. `PlanTexture`/`Texture` grow `noise_params_a`, `noise_params_b`, `noise_cyclic`, and a family/meta lane; the GPU record is 160 B and `shader_contract.h` carries `kTextureBytes`. This supersedes the 2026-10-30 "family rides `Texture.b.w`, no struct growth" decision | One group id cannot select four different noises, and leaving the parameter blocks implicit would force a second contract change at the parity fit. The carrier is byte-priced once; only `BoxNoise3d`/`CellNoise3d` remain fitted and every other name still fails loudly (`docs/design/04-materials.md` §TexNoise, deep-dive `plan.md` §3) |
| 2026-11-01 | The Blender fork runs tetopath as an in-process C++ RenderEngine (`TETO_PATHTRACER_CPP`) behind `WITH_TETOPATH`; the evaluated dependency graph becomes a `tetopath::Scene` directly, meshes hand off as temporary world-space OBJ per material slot, and unsupported materials/geometry publish a bridge note instead of a silent approximation. The Python subprocess engine stays selectable until the Teto material node lands | Removing the CLI round-trip is the point of the migration; keeping the Python engine as the reference and default avoids promising parity before the bridge covers the addon's material path. A stock Blender build stays free of the Metal/OpenSubdiv/MaterialX dependency because the option defaults off (`docs/design/51-blender-native-engine.md`) |
| 2026-11-01 | Stage 2 binds `scene.teto_pathtracer` to the native engine: the group is read through RNA before translation, spp/max depth/adaptive/GI clamp become kernel channels, caustics/photons become `RenderOptions`, `use_cpu` selects `tetopath::render_core`, and `keep_temp` retains the OBJ export directory. The same Render Properties panel polls both engine ids; CLI rows and Live Render remain Python-engine-only | One settings model keeps the engines comparable, and a copied snapshot prevents mid-frame edits. The CPU oracle has no progressive callback, so it publishes one frame and says so. Caustics state is printed after the render so a disabled request is never mistaken for a beauty-only success (`docs/design/51-blender-native-engine.md` §2/§5) |
| 2026-11-01 | Stage 3 exports image textures: base color, roughness (direct or `Separate Color` channel), and normal maps become `TexImage` items linked to the material, pixels are copied to PPM files in the per-render directory, `Mapping` scale/offset/rotation and wrap are preserved, and `colorSpace` is chosen from the loaded buffer. Tiled/UDIM images, metallic/emissive maps, and non-UV coordinates are reported and not approximated | Material parity is the largest visible gap between the two engines, but the scene contract still has one metalness value, constant emission, and one UV set. The source buffer decides sRGB vs linear so a normal map is never gamma-decoded, and the texture check renders through both transports to prove the payloads are actually sampled (`docs/design/51-blender-native-engine.md` §3/§5) |
| 2026-11-01 | Stage 4 translates `TETO_PN_Material`: the node linked to the active material output wins over an unconnected Principled BSDF, an orphan node is used only when the tree has no Principled surface, and model/albedo/roughness/specular/IOR/transmission/transmission color/emission map to the `Material` item. Transmission promotes a non-Specular node; linked node inputs keep their socket defaults and publish a note | The node is the addon's native authoring path, so the native engine must not keep falling back to `material.diffuse_color`. The discovery rules and channel mapping mirror `scene_export.py`, keeping the Python bridge a usable reference until stage 5 retires it (`docs/design/51-blender-native-engine.md` §2/§6) |
| 2026-11-01 | Stage 5 selects `TETO_PATHTRACER_CPP` in the LayerDev template and its runtime fallback, while `TETO_PATHTRACER` stays in the engine selector as the reference. Live rendering now drives both Teto engines: the native engine reads a hidden `live_spp` from the original scene for one frame, the Python engine keeps `effective_spp`, and `render_post` advances frames that finish before job polling. The native engine sets `RE_USE_EEVEE_VIEWPORT` and `draw_context.cc` falls back to Workbench for a render-only internal engine | One template default keeps the two backends from drifting, but deleting the Python engine would remove the comparison path. The hidden property carries a per-frame budget without dirtying the session's depsgraph watcher; reading the original ID avoids depending on an update the property deliberately does not tag. The viewport fallback fixes a real assertion when a render-only engine is selected in Material Preview/Rendered shading (`docs/design/51-blender-native-engine.md` §2/§4–§7) |
| 2026-11-02 | Mesh intake consumes shading normals: OBJ `vn` and glTF `NORMAL` are kept as per-corner normals in parallel `Mesh` arrays (never inside the 48-byte `Tri`), OBJ `s`/`usemtl` are retained per triangle, and `build_smooth_normals(angle)` bakes only corners without a supplied normal while honoring group ids and the break angle | Spectral prefers `A_NORMALS`/file normals over its own bake (the external reference archive (spectral-mesh-model.md)), and a parallel array keeps the Metal vertex layout unchanged. Supplied normals must win, `s off` must stay hard, and the default 180° preserves the existing fold image gate |
| 2026-11-02 | OCS2 node families are recognised from numeric ids, `typename`, or a human `name`; light material 131 becomes an emissive scene material, and environment detail textures (129 / "detail") are excluded from environment selection | The 2026 ids and typename grammar must coexist with the legacy fixture; a light material is an emitter, not a grey diffuse surface, and a detail texture that happens to contain "environment" must not replace the real sky. Legacy 30005/30007/30009 are output linkers (Texture/Material/Environment out), so the 300xx range is never treated as a material family. Constant values also resolve from a pin-level `<attr name='value'>` |
| 2026-11-02 | Crease intake is sanitized before the topology tables: duplicate edge/vertex entries collapse to the strongest sharpness, edge entries whose endpoints are not adjacent are dropped, and NaN/zero/negative values are inactive while `+infinity` stays infinitely sharp. UV charts are evaluated by a second `TopologyRefiner` over the UV connectivity (always edge-only, no creases) instead of an `FVarChannel` | OpenSubdiv applies position vertex/edge rules to a matching FVar channel, so a position vertex crease pinned the UV corner and the position boundary mode changed chart boundaries; Host treats charts as independent surfaces. The separate refiner also keeps `Limit()` in double precision instead of the float-literal face-varying limit path. Duplicate/non-existent crease entries otherwise either changed the result or printed one warning per entry. The oracle stores and decays sharpness as `float`, exactly like OpenSubdiv, and the multires envelope round-trips the cage crease tables instead of reloading a smoother surface |
| 2026-11-12 | Mesh intake reads Host `.lxo` document geometry directly: `load_lxo` / `load_lxo_cage` walk the LXOB `LAYR` + `PNTS`/`POLS`/`VMAP`/`VMAD` block, emit one mesh per non-empty layer, apply `VMAD` per-corner overrides over the per-point UV map, flip V to the top-left convention, and join `.obj` in the `load_mesh_cage` dispatch used by `subdivisionLevel` | A `MeshRef.meshFile` can now name the source scene without the Python importer's sidecar OBJ, while the full-scene node graph, cameras and materials still go through `tools/import_lxo.py`. Keeping one cage dispatch removes the `.obj`-only plan guard instead of adding a second subdivision branch; `meshio_smoke` pins the fixture's 12 baked triangles, 14 cage UVs, 7 seam overrides and 192 level-2 triangles |
| 2026-11-01 | Abandoned and removed the tetogui-fork application line: `src/teto/`, `scripts/build_teto.sh`, its capture/checker tools, and docs 39/40/41/49 are archived at `<analysis-workspace>/project/idk/_removed_teto_fork/`. Docs 47/48/53 stay because tetopath core (`multires.cpp`, `selection.cpp`, the live-supervisor work) cites them as specs. The standalone **Teto** app is now a slim ImGui (AppKit/Metal) shell at `<analysis-workspace>/project/idk/teto` that links the supervisor from this repo | The full-editor fork never reached a usable product and its vendored tetogui layer no longer exists; a slim shell over the already-gated supervisor (docs 10/23) is the shortest honest path to a user-facing app. Archiving instead of deleting keeps the work recoverable, and the three load-bearing docs cannot be removed without blinding live code |

## Risks and constraints

| Risk | Mitigation |
|---|---|
| Blueprint coverage gaps (things the guide docs don't cover) | Fall back to public/first-party API knowledge only; record what we know, don't guess |
| Metal kernel complexity ahead of experience | CPU reference path + parity gates from day one |
| Doc sprawl | Fixed doc tree, one page per subsystem, tuned via index |
| Accidental ingestion of vendor assets | Repo-root `.gitignore` bans `.dat/.metallib/.lx/.dylib/.cfg/.orbx` |
| Accidental ingestion from `the analysis workspace` (vendor binaries, pseudo-C, carved kernels) | Cite reports/CSVs only; observation pages paraphrase structure; no decompiled body, disassembly, kernel byte, hash, or vendor ID table under `docs/` or `src/` |
| AOV scope creep (100+ reference passes) | Closed five-pass set in `docs/design/06-aov-pass-plan.md`; unknown names fail |

## Next actions

1. Keep the Phase 4b AOV gates green (`aov_smoke`, `gpu_parity`) and add the
   info-channel split only when per-pass sampling or a second traversal is
   measured as necessary; `render_info` stays reserved until then.
2. The mesh payload bridge is gated for glTF/GLB, OBJ and LXOB geometry;
   transforms + UVs,
   `TexImage` (docs/design/13-image-textures.md), Phase B2a smooth shading +
   Oren-Nayar (docs/architecture/10), Phase B2b sheen + coat
   (docs/architecture/11), and Phase B3 bump/normal maps
   (docs/architecture/13) landed. N2 emission has landed in the plan and both
   renderers (`emissionColor`/`emissionWeight`, emitted radiance on the camera
   hit, and emissive triangles in the OV3 light table); the importer mapping
   and its own smoke gate are the remaining N2 work. Follow that with the
   deferred `AbsorptionMedium` and anisotropy work per
   `docs/design/14-quality-roadmap.md` §4 and
   `docs/design/19-proposed-integrations.md`.
3. Keep the adaptive gate green (`adaptive_smoke`, `gpu_parity`); the next
   sampling change (QMC or per-pass budgets) needs its own oracle and a
   recorded tolerance reset, not a quiet edit to this one.
4. Keep `the external observation archive (00-provenance.md)` links current as facts land;
   fold in `the analysis workspace` subsystem reports when they are actually published.
5. Retune the demo look now that the post stack exists; keep the tonemap out
   of the transport (exposure/display remain host settings).
6. Keep the Phase 5 gates green (`live_smoke`, `supervisor_smoke`,
   `settings_smoke`, `nodegraph_smoke`, `outstage_smoke`, `meshio_smoke`,
   pause/cancel checks in `gpu_parity`). Phase 5 UI and the CLI lifecycle are
   complete; the File menu now owns scene import/export (doc 15 §6.1) and the
   imported cube renders with native subdivision. Next: the displacement
   chain, plus the node-creation/undo surface; keep the progressive
   publish path behind the same parity gates as the CLI.
7. Progressive publish (`docs/design/23-progressive-publish.md`): P0–P4 landed
   2026-10-28. P0 added publish/wait instrumentation; P1 added the
   per-generation `PublishGate` and a 30 ms app cadence; P2 split encode from
   the publish boundary and capped in-flight buffers at 8; P3 made the publish
   post path allocation-free in steady state; P4 recorded the ~3.6× before/after
   and updated docs 09/10/22. The quality harness (`progressive_quality`, 48
   rows, ~5 s) is the no-regression gate; keep its transport at
   `publish_interval_ms = 0`.
8. Progressive-publish follow-ups (doc 23 §6): GPU tonemap/async display,
   interactive region + feather, resume-after-done, and a device-side
   convergence flag are deferred; each needs its own decision, measurement, and
   gate. Progressive file saving stays rejected (external observation 07 §5).
9. The remaining wish-list items are queued in
   `docs/design/32-integration-todo.md`. I0 (trackball direction), I1 (drag a
   library material onto a shape), and I2 (drop a scene file to import) landed
   2026-10-28. `19` N2 emission has its plan/render half; finish the importer
   mapping and smoke gate. I3/I5/I6 stay decision-gated and I7 (NVApaint) is a
   program, not a slice.
10. The backend-demotion slice in `docs/design/29-osl-gpu-compiler.md` §0.3
    landed 2026-10-28: the app and CLI start `kMetal`, `--gpu` is rejected,
    `--cpu` is the hidden oracle, and `supervisor_smoke`/`meshio_smoke` pin
    it. M0a, the hand-written MSL Mandelbulb as `OslSdf` with march, normal,
    shadow, and animation uniforms, landed 2026-11-03 with
    `mandelbulb_smoke` and a `gpu_parity` image case. M0b landed the same day:
    `FrameClock` drives one fresh generation per frame with a frame-keyed
    sample stream, `frame_clock_smoke` pins the reset/determinism rules, and
    `osl_bench` records the 640×360/16 spp image (CPU oracle hash plus the
    machine-local Metal target). M1 now adds the toolchain + `.oso` reader +
    Tier 0 emitter against that fixed image.
