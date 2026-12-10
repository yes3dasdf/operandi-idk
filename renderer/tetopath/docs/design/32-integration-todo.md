# 32 — Next integrations: structured TODO

**Status:** maintained 2026-10-28. I0, I1, and I2 landed; I4 is proposed,
I3/I5/I6 are decision-gated, I7 is deferred.
**Sources:** `../architecture/Notes/idea.md` (the raw wish list this page
structures), `24-bottom-action-bar.md`, `25-render-camera.md`,
`26-material-library.md`, `27-viewport-navigation.md`, `28-lighting-lab.md`,
`29-osl-gpu-compiler.md`, `30-gpu-compute-optimization.md`,
`31-modeling-tools.md`, `19-proposed-integrations.md` (material-channel
stream N2–N7), `14-quality-roadmap.md`, and our own
`include/tetopath/library.h`, `src/core/library.cpp`, `src/app/shell.mm`.

This page is the single queue for the items in `idea.md` that are not yet a
landed slice. Each item gets one id, a current-state note, a bounded scope,
its gates, and its open questions. A slice may only start when its **Scope**
is written and its **Decision** (if any) is answered.

## 0. Rules for this queue

1. **One slice at a time.** A slice lands with code, gates, and a doc update;
   the table here changes status in the same change.
2. **No placebo controls.** A toggle that does not change output is not
   shipped, not even labelled "experimental". Items that need a decision stay
   `decision` instead of becoming a dead switch.
3. **No silent widening.** If an item grows past its bounded scope, stop and
   write a dedicated page (the precedent is `26`, `27`, `28`, `31`).
4. **Cross-link, do not duplicate.** The material-channel work already has a
   contract in `19-proposed-integrations.md`; this page only orders it.
5. **Every landed slice updates** `docs/README.md`, the owning design page, and
   this table's status.

## 1. Inventory

| Id | Item | Source line | Status | Depends on |
|---|---|---|---|---|
| I0 | Trackball horizontal direction is swapped | "left and right swap on trackball rotation" | **landed 2026-10-28** | — |
| I1 | Drag a library material onto a model | "apply library shaders drag drop on model" | **landed 2026-10-28** | `26`, `31` |
| I2 | Drop a scene file onto the viewport to import | "easy import mesh/scene" | **landed 2026-10-28** | I1 destination handling |
| I3 | Shadow quality pass | "shadows need improving" | decision — needs a repro | `28`, `22` |
| I4 | Denoiser as its own toggle | "denoiser its own toggle" | **landed 2026-11-02** | `22` (freeze lifted), `37`, `24` |
| I5 | Neural coprocessor (experimental) toggle | "neural coprocessor (experimental) toggle" | decision — no backend yet | `29`, `30` |
| I6 | Better algorithm for named nodes | "need better algorithm for certain nodes" | blocked — repro list missing | — |
| I7 | NVApaint: 2D light painting projected into 3D | "NVApaint — 2D Light Painting into 3D Space" | deferred — program, not a slice | `19` N2, `28`, new page |
| I8 | Host Shader Tree integration path | `shader_tree_writeup.csv` (Host 17.1) | proposed — P0 written | `15`, `17`, `19`, `45`, `46` |
| — | Material-channel stream N2–N7 | `19` §4–§9 | N2 next | `19` |

Status vocabulary: `proposed` (scope can be written now), `decision` (a policy
answer is required first), `blocked` (missing input), `deferred` (correctly out
of the current phase), `landed`.

## 2. I0 — Trackball horizontal inversion (landed 2026-10-28)

**Symptom.** Horizontal trackball drag rotated the wrong way (left drag turned
the model as a right drag and vice versa). Vertical orbit was already correct.

**Cause.** The arcball axis a left/right drag produces is the screen `+Y`
axis; the camera applied it without inverting the horizontal component, so the
model moved opposite the pointer.

**Fix.** `drag_navigation` negates only the screen-space `y` component of the
arcball axis before `screen_axis_to_world`, for the normal segment and the
opposite-vector fallback. The `x` component (vertical orbit) and `z` component
(roll) are unchanged, so up/down keeps its established direction. Negating the
component rather than the angle keeps the recorded release speed positive, so
inertia still starts.

**Gate.** `viewport_smoke` pins both axes from a controlled camera: drag right
must orbit the camera left (`position.x < 0`), while drag up must keep the
pre-fix camera-up orbit (`position.y > 0`). The first assertion fails on the
old sign; the second guards the vertical behavior that was already correct.

**Out of scope.** Inertia tuning, sensitivity defaults, any new binding. The
`27` §4 contract now records the horizontal-only rule.

## 3. I1 — Drag a library material onto a model (landed 2026-10-28)

**Goal.** In the Library tab, drag a material row onto a shape in the 3D view;
the catalog entry is instantiated on first use and its `Material.output` is
linked to that shape's `material` input. This is the shortest path from
"imported shader library" to "look on the model".

**Contract.**

- Core (`include/tetopath/library.h`):
  `assign_library_entry_to_shape(scene, library, entry_id, shape_id, &result,
  &err)`.
  - Missing entry, missing shape, or a non-shape target is a loud error and
    leaves the scene untouched.
  - An entry already present in the document reuses its live `Material` root;
    it is not duplicated.
  - Any previous link into `{shape, "material"}` is removed first, so a drop
    replaces the assignment instead of stacking links.
  - The shape's inline `material`/`materialId` fallbacks stay untouched;
    linked-wins already makes the drop authoritative, and removing them would
    destroy the author's fallback.
- App (`src/app/shell.mm`):
  - library rows are drag sources (`com.tetopath.library-entry` pasteboard
    type, copy operation);
  - `RenderView` is a dragging destination and resolves the drop point with
    the same pick used by selection;
  - a drop on empty space is refused with status text, never guessed;
  - after a successful drop the graph, Kernel/Camera/Lighting panels and the
    Library tab refresh, and the live pass restarts.

**Gates.** `library_smoke` covers assignment, replacement, reuse, non-shape
targets, unknown entry/shape, and plan resolution through the link. The
AppKit path has no headless gate; its only logic is point conversion + the
core call.

**Honest limits.** Component selection (vertex/edge/face) does not become a
per-face material override; the drop targets an object. There is no undo step
for an assignment yet (I1.1 below).

**Follow-ups.**

- [ ] I1.1 — one undo step per drop through the modeling history (assignment
      is a document edit like a transform).
- [ ] I1.2 — highlight the target object while a library row is dragged over
      it (hover outline, same rule as selection).
- [ ] I1.3 — "Assign to selection" button in the Library tab for keyboard-only
      use.

## 4. I2 — Drop a scene file to import (landed 2026-10-28)

**Current state.** `File → Import Scene…` and `File → Import Shader
Library…` exist; the viewport now accepts a dropped scene file and routes it
through the same importer.

**Contract.**

- `RenderView` registers `NSPasteboardTypeFileURL` beside the library-entry
  type and accepts exactly one file whose extension is `.mrx`, `.lxo`, or
  `.orbx` — the set `importURL:` already owns. No new parser is added.
- The drop hands the URL to the app's existing `importURL:` path, so the
  replace policy, background translator, staging path, report, and alert are
  identical to the menu.
- Multiple files are refused with status text ("one at a time"). Unsupported
  files (`.obj`, `.gltf`, `.glb`, `.json`, …) are refused with the accepted
  extension list; the view never guesses a scene wrapper.
- `.orbx` drops import a **scene**. Shader-library `.orbx`/`.json` drops are
  I2.2: the same package can mean either, and silently choosing one would be a
  guess.

**Follow-ups.**

- [ ] I2.1 — mesh-only drop (`.obj`/`.gltf`/`.glb`): needs a decision on
      "new scene from mesh" vs "append MeshRef to the current scene", then a
      core helper. Do not wrap a bare mesh in a fake document.
- [ ] I2.2 — shader-library drop: ask scene vs library for `.orbx`, or use a
      modifier. The Library tab's import button stays the explicit path.

**Gates.** Existing `meshio_smoke` + `roundtrip_smoke` cover the importers;
the drop path adds only URL/extension validation. Manual gate: drop
the library `example1.lxo`, an exported `.mrx`, and `example2.orbx`, confirm
the same report
as the File menu; drop two files and an `.obj`, confirm refusal text.

## 5. I3 — Shadow quality pass

**Current state.** `28-lighting-lab.md` landed analytic lights with
`shadow_samples`, `shadow_softness`, `shadow_bias`, a sun equivalent, blockers,
and debug overlays. "Shadows need improving" is therefore **not one feature**;
it needs a named failure.

**Candidate scopes** (pick one per slice):

- [ ] Area-light penumbra: more than the current jitter model, with a
      documented sample distribution and CPU/Metal parity.
- [ ] Contact hardening / distance-aware penumbra.
- [ ] Self-shadow bias/terminator policy (acne and peter-panning trade-off).
- [ ] Colored transmission shadows through the existing Beer transport.
- [ ] Shadow-catcher / blocker correctness and negative fill.

**Decision required.** A reference frame plus the failure mode: noisy, too
hard, detached, or wrong. Without that, any change is unmeasurable.

**Gates.** A fixed shadow scene in `quality_scenes.h`, `render_smoke` delta,
`gpu_parity` for the chosen model, and a note in `22` if the raw-film noise
changes.

## 6. I4 — Denoiser as its own toggle

**Current state. Landed 2026-11-02.** `37-denoise-algorithm.md` supersedes the
frozen bilateral layer with an optional **Intel OIDN** backend
(`TETOPATH_HAVE_OIDN`); the bilateral filter remains the no-OIDN fallback. The
`Denoise` post layer is emitted only when the toggle is on, so default-off
frames are byte-identical. The root ImGui app exposes a `Denoise` quick toggle
plus strength/quality/device knobs in the Render options popover. Denoise lives
inside the tetopath post stack only; the MGL/modeling renderer is untouched.

**Scope. A display-only switch, not a new quality claim.**

- [x] Add an app-level `denoise_enabled` state plus a control in the toolbar;
      it never edits the document (the bridge emits the post item).
- [x] When enabled, denoise the **display image only**; raw film, AOVs, and
      file output stay raw.
- [x] Label it with the denoiser name and strength; no "quality" wording.
- [x] Keep `22`'s gates untouched: no test may depend on the toggle.

**Decision.** Stage 1 ships OIDN (CPU or Metal device, `auto` falls back to
CPU) behind `scripts/fetch_oidn.sh` v2.5.1. `denoise_strength` is the
raw/denoised blend, not a filter sigma. The RT filter now consumes the
albedo/normal feature pair; the supervisor requests those AOVs internally and
resolves them per progressive publish. A mismatched or missing pair falls back
to the color-only filter. F5 (2026-11-04) makes that choice explicit: the
`Denoise` item accepts `guides = auto/on/off`, and `denoise_film.h` names the
AOV-shaped channel table/offsets so the feature-guided vs color-only A/B is
selectable without a rebuild.

**Follow-up.** The denoise post layer is driven by the scene document, so it
automatically follows the active path-tracing configuration (with or without
the caustic photon map); switching the caustic toggle clears the stale backend
label until the new render publishes. Verified by `denoise_smoke`,
`denoise_caustic_smoke`, and `denoise_toggle_smoke`. Region render and
persisted app-level enable state remain open.

## 7. I5 — Neural coprocessor (experimental) toggle

**Current state.** S2a of `43` now lands a real accelerator on the CPU oracle:
`nrc.enabled`, `nrc.warmup_spp`, and `nrc.online_training` drive a small MLP
that trains from fully traced path suffixes and is queried at diffuse bounces.
It is not a placebo: enabling it routes the Teto render to the CPU backend, and
the Metal backend rejects an enabled cache with a named error. The S2 GPU
baseline and the ANE arm are still open.

**Decision.** The CPU cache is a measurable baseline, not the shippable
accelerator. Do not present the toggle as "the neural coprocessor" until the
ANE arm in `43` §6 passes its gate; until then the honest label is "CPU neural
radiance cache (experimental)".

Do not add a persisted boolean that changes nothing. The accelerator comes
first; the toggle is a label over it.

## 8. I6 — Node algorithm improvements

**Current state.** The wish is real but unnamed. Candidate hotspots, each
with a plausible failure:

| Node / area | Possible complaint | Existing contract |
|---|---|---|
| `TexNoise` fBm | aliasing at grazing angles / sparse octaves | `06-texture-evals.md`, `13-image-textures.md` |
| `TexScratches` | pattern reads as bands, not scratches | `12` §2 |
| Displacement tessellation | budget limit flattens detail | `12` §1, §6 |
| Catmull-Clark boundaries | crease/boundary shading | `18` |
| OSL SDF / Mandelbulb | compile or step cost | `29` |

**Blocked on.** A concrete list: node name, scene, expected vs actual. Then
one node per slice, with a reference image and a parity gate.

## 9. I7 — NVApaint (deferred program)

**Goal.** Paint light on a 2D canvas; project it into the 3D scene as a
texture-modulated light.

**Why deferred.** It is a product surface, not an integration: 2D paint UI,
layer model, a projector light with texture projection, and a live link from
canvas to renderer. It also overlaps two streams that are not settled
(emission `19` N2, lighting `28`).

**Recommended decomposition** (each needs its own page before code):

1. **P0 — projector light.** A light type with position/direction/cone and a
   texture projection channel; CPU/Metal parity; no painting UI.
2. **P1 — canvas item.** A 2D paint document stored as a scene texture item;
   brush/erase/layers minimal set.
3. **P2 — live link.** Canvas edits invalidate the texture, the live
   fingerprint restarts, projector picks it up.
4. **P3 — multi-projector and masks.**

**Decision.** Is the canvas a raster texture (recommended, matches the
existing image seam) or a procedural graph? Raster keeps the first slice
small and honest.

## 10. I8 — Host Shader Tree integration (proposed)

**Source.** `<analysis-workspace>/ghidra/analysis-Host171/shader_tree_writeup.csv`
(57 structural rows; Host 17.1.1, build 251515), distilled in
`the external host shader-tree inventory/`.

**Current state.** `tools/import_lxo.py` flattens the source tree into native
nodes with hardcoded tables. Unsupported nodes become inert `SourceNode`
placeholders (the right honesty rule), but the tree structure — groups, masks,
blend/opacity, order, shared-vs-local scope, render outputs — is lost, and
there is no source/coverage view in Teto.

**Scope.** A staged path, not one slice:

1. **P0 — evidence** (landed 2026-10-30): role/support/slice inventory.
2. **P1 — SourceTree IR**: split the importer into `lxob`/`shader_tree`/
   `translate`/`report`; write `<stem>.tree.json`; keep the fixture `.mrx`
   byte-identical.
3. **P2 — mapping catalog**: `library/host/shader_tree_map.json` with
   `native`/`folded`/`inert`/`unsupported`/`unverified` status and evidence.
4. **P3 — CLI `shader-tree` verbs**: `inspect`, `translate`, `diff`,
   `catalog`.
5. **P4 — read-only Tree/Source/Coverage in Teto**, with badges and a
   "why inert?" inspector.
6. **P5 — native layer stack**: `ShaderTreeRoot`/`Group`/`Layer`, compile to
   `PlanMaterial`, masks/blend/opacity, scene v2.
7. **P6 — scope, localize, render outputs, light groups.**
8. **P7 — parity/quality** against layered fixtures and reference images.

**Format decision (resolved 2026-11-04).** P5 encodes a first v1 layer model in
scene format v2: three item types, explicit order, four blends, opacity, and
texture masks. Group/blend/mask math still has no reference render, so it remains
`unverified` in the honesty sense (design 46 §12) even though the model is now
documented and gated by `layer_smoke`.

**Gates.** P1: byte-identical `.mrx` + `meshio_smoke`; P2:
`shader_tree_map_smoke`; P4: MCP capture and CLI/app count parity; P5:
`layer_smoke` and `nodegraph_smoke` landed; `gpu_parity` and layered goldens
pending. Detail: `46-host-shader-tree-integration.md`.

## 11. Recommended order

| Order | Slice | Why now |
|---|---|---|
| 1 | **I1 drag-drop material** | landed in this pass; closes the library workflow |
| 2 | **I2 file drop import** | landed in this pass; reuses I1's destination |
| 3 | **I0 trackball sign** | landed in this pass; regression test pins both axes |
| 4 | **`19` N2 emission** | unblocks projector light (I7-P0) and emissive scenes |
| 5 | **`19` N3 opacity** | needs the alpha-tested vs blended decision |
| 6 | **I4 denoiser toggle** | display-only, no quality-gate risk |
| 7 | **I3 shadows** | only after a named failure exists |
| 8 | **I6 node algorithms** | only after the repro list exists |
| 9 | **I5 neural toggle** | only with a real accelerator |
| 10 | **I7 NVApaint** | program; start with P0 after N2 |
| 11 | **I8 Host Shader Tree** | P1/P2 are import-only and unblock the source/coverage view; P5 waits on observed layer semantics |

## 12. Open questions

- [x] I0: only horizontal was inverted; vertical and roll were already correct.
      The horizontal screen component is now flipped, and the regression test
      pins both directions.
- [ ] I2.1: mesh-only drop — new scene from mesh, or append a `MeshRef`?
- [ ] I3: which concrete shadow artifact is the target?
- [ ] I4: bilateral layer first, or wait for a better denoiser?
- [ ] I5: defer, or ship a read-only "no backend" diagnostic?
- [ ] I6: which nodes? Provide one scene per node.
- [ ] I7: raster canvas vs procedural graph; first projector light shape
      (spot vs area with textured emission)?
- [ ] I8: which layer semantics are observed well enough to become native
      channels (group opacity, blend, mask, tree precedence)? P1–P4 do not need
      the answer; P5 does. Detail: `46` §9 and §14.
