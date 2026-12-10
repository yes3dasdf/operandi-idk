# tetopath documentation

This tree records how the renderer works, the designs it implements, and the
provenance boundaries for the clean-room work.

## Tree

- `architecture/` — how each subsystem works. One numbered page per subsystem.
- `design/` — our own formats, UI, kernel, render and tooling plans.
- `TODO.md` — the actionable queue; details live in `design/32-integration-todo.md`.
- `upgradesplan.md` — the rendering-experience upgrade queue.

Observation evidence (vendor structure inventories, symbol/string exports and
the provenance ledger) is maintained in a separate, non-distributed archive.
The published repository contains our own designs and code, not vendor text,
binaries, carved assets or decompiled bodies.

## Rules

1. No vendor binary content, config text, carved code or vendor asset may
   appear anywhere under `docs/`.
2. Every architecture page opens with a **Sources** block. Cite the external
   archive by name; do not copy from it.
3. Facts that are not verified are marked `unverified:`.
4. Open questions go at the bottom of each page as `## Open questions`.
5. Internal naming is neutral: use *Spectral* for the reference renderer
   family and *Host* for the DCC host side. Legacy `cmOctane*` / `oc_octaneSubd`
   strings are file-format literals in the importer only.

## Architecture

| Page | Subject |
|---|---|
| `architecture/01-standalone-shell.md` | 01 — Standalone app shell |
| `architecture/02-scene-and-graph.md` | 02 — Scene model and node graph |
| `architecture/03-kernel-controls.md` | 03 — Kernel controls |
| `architecture/04-post-lens.md` | 04 — Post and lens stack |
| `architecture/05-render-core.md` | 05 — Render core |
| `architecture/06-texture-evals.md` | 06 — Texture evaluators |
| `architecture/07-render-passes.md` | 07 — Render passes and AOVs |
| `architecture/08-materials-transmission.md` | 08 — Material transmission (Phase B1a) |
| `architecture/09-material-dispersion.md` | 09 — Material dispersion (Phase B1b) |
| `architecture/10-smooth-shading-diffuse.md` | 10 — Smooth shading, shadow terminator, and the diffuse model (Phase B2a) |
| `architecture/11-sheen-coat.md` | 11 — Sheen and coat layers (Phase B2b) |
| `architecture/12-displacement-round-edges.md` | Displacement, scratches, and round edges |
| `architecture/13-bump-normal-maps.md` | 13 — Bump and normal maps (Phase B3) |
| `architecture/index_integrate.md` | index_integrate |

## Design

| Page | Subject |
|---|---|
| `design/00-format.md` | tetopath native scene format (v0 draft) |
| `design/01-ui.md` | 01 — UI definition and the kernel-settings form |
| `design/02-node-editor.md` | 02 — Node editor |
| `design/03-kernelplan.md` | 03 — Metal kernel plan (Phase 3 materials, Phase 4b AOVs, Phase 4c adaptive) |
| `design/04-materials.md` | 04 — Materials, texture nodes, and the evaluator seam (Phase 3) |
| `design/05-kernel-post.md` | 05 — Kernel settings and post stack (Phase 4) |
| `design/06-aov-pass-plan.md` | 06 — AOV / render-pass plan (Phase 4b) |
| `design/07-parity-roadmap.md` | 07 — Parity roadmap |
| `design/08-adaptive-sampling.md` | 08 — Adaptive sampling and the variance gate |
| `design/09-live-pass.md` | 09 — Live pass: fingerprint, diff, restart |
| `design/10-supervisor.md` | 10 — Render supervisor |
| `design/11-cli-output.md` | 11 — CLI on the supervisor + file stage |
| `design/12-mesh-intake.md` | 12 — Mesh intake (OBJ + glTF + LXOB geometry) |
| `design/13-image-textures.md` | 13 — Image textures, UVs, and mesh transforms |
| `design/14-quality-roadmap.md` | 14 — Render-quality roadmap (findings → phases) |
| `design/15-lxo-node-import.md` | LXOB node import + pane render controls |
| `design/17-lxo-node-integration.md` | LXO node translation & integration — session log |
| `design/18-subdivision-backend.md` | 18 — Subdivision backend: Pixar OpenSubdiv |
| `design/19-proposed-integrations.md` | Proposed integrations — native consumers for the remaining imported channels |
| `design/20-kernel-function-adaptation.md` | 20 — Adapting kernel functions from the CSV evidence |
| `design/21-kernel-shader-load.md` | 21 — Shader load and contract manifest (Phase 6a) |
| `design/22-pre-denoise-quality.md` | 22 — Pre-denoise image quality and progressive refinement (Phase 7) |
| `design/23-progressive-publish.md` | 23 — Progressive publish: wall-clock cadence, no per-pass host sync |
| `design/24-bottom-action-bar.md` | 24 — Bottom text-button bar (Spectral-style) |
| `design/25-render-camera.md` | 25 — Render camera |
| `design/26-material-library.md` | 26 — Imported material library |
| `design/27-viewport-navigation.md` | 27 — 3D viewport navigation |
| `design/28-lighting-lab.md` | Lighting lab |
| `design/29-osl-gpu-compiler.md` | 29 — OSL on Metal: compiler, runtime, and the animated Mandelbulb |
| `design/30-gpu-compute-optimization.md` | 30 — GPU compute optimization plan |
| `design/31-modeling-tools.md` | 31 — Modeling tools: surface focus, pivots, components, transforms |
| `design/32-integration-todo.md` | 32 — Next integrations: structured TODO |
| `design/33-materialx-import.md` | 33 — MaterialX document import |
| `design/34-overhaul-phase-plan.md` | 34 — Render-core overhaul phase plan |
| `design/36-refractive-caustics.md` | 36 — Refractive caustics (OV3.5) |
| `design/37-denoise-algorithm.md` | 37 — Denoise algorithm (v1 classical, v2 learned) |
| `design/38-nested-displacement-levels.md` | 38 — Nested displacement levels |
| `design/42-render-workspace-layout.md` | 42 - Render workspace layout |
| `design/43-neural-lights-ane.md` | 43 -- Neural lights on the coprocessor (ANE) -- agent execution brief |
| `design/44-live-camera-debug-session.md` | 44 - Live render camera updates: debug session and optimization plan |
| `design/45-add-node-catalog.md` | 45 - Add Node catalog and library assets |
| `design/46-host-shader-tree-integration.md` | 46 -- Host Shader Tree integration path |
| `design/47-teto-polygon-editor.md` | 47 - Teto polygon editor |
| `design/48-teto-milestone.md` | 48 - Teto render-only milestone and map blueprint |
| `design/50-gl-and-model-tools-backend.md` | 50 - GL viewport and model-tools backend |
| `design/51-blender-native-engine.md` | 51 - Blender native engine |
| `design/53-teto-live-session.md` | 53 - Teto live session: accumulation-first plan |
| `design/54-render-lab-default-ui.md` | 54 - Render Lab default interface |
| `design/56-shader-tree-live-map.md` | 56 - Host shader tree + live render: full map |
| `design/57-live-render-improvements.md` | 57 - Live rendering improvements: the Ghidra decompiler pattern dive |
| `design/58-light-transport-v2.md` | 58 — Light transport v2: path-budget control + voted photon focus |
| `design/59-live-render-update-policy.md` | 59 - Live render v2: update categories, two channels, and retained film |
| `design/60-film-slot-model.md` | 60 — Film-slot model (F1) |
| `design/61-shader-tree-render-row.md` | 61 — Shader Tree render row and live control popovers |
| `design/62-environment-stack.md` | 62 — Stacked environment layers and per-aspect override |
| `design/63-spectral-postfx-lens-ca.md` | 63 — Spectral lens flare & chromatic aberration, from the 2026.6 decomp → tetopath postfx improvements |
| `design/64-tetopath-postfx-phase-workflow.md` | 64 — tetopath post-fx phase workflow (Spectral-modelled) |
| `design/65-osl-source-frontend.md` | 65 - OSL source front end for the teto MSL pipeline |
| `design/66-spp-alternatives.md` | 66 — SPP alternatives, environment importance sampling, and progressive film refinement |
| `design/67-osl-source-graph.md` | 67 - OSL source to native node graph seed |
| `design/68-osl-frontend-diagnostics.md` | 68 - OSL source front-end diagnostics catalogue |
| `design/69-tetosim-volume-overhaul.md` | 69 — Tetosim volume overhaul: a pyro plume path for tetopath |
| `design/70-gpu-simulation-bench.md` | 70 — GPU simulation bench: a Metal smoke lab under `bench/simulation` |
| `design/90-tetorender-merge.md` | 90 — TetoRender → tetopath absorption: row-level inventory, gaps and acceptance |
| `design/osomsl.md` | GPU-Accelerated OSL → OSO → MSL |

The absorption order and stop rules live in the repository-root
[`phase.md`](../phase.md). `design/90` owns the per-row detail; update both in
the same change. A slice is only landed when `sh build.sh --test` (or the full
`sh build.sh --test-merge` for transport changes) is green.
