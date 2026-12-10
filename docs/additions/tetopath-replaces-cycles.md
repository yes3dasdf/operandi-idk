# Replacing Cycles with tetopath (hard fork)

**Status:** Phases 1–6 done 2026-12-10, branch `custom-edits`; Phase 7 (verification and GUI pass) next.
**Decision owner:** maintainer.
**Related:** [tetopath-live-renderer.md](tetopath-live-renderer.md),
[tetopath-integration-todo.md](tetopath-integration-todo.md),
[docs/RENDERING.md](../RENDERING.md).

This is a **hard fork**. It does not aim to merge back into upstream
Operandi, and upstream's rendering decisions do not constrain it. Cycles is
not kept as a permanent second engine, a fallback, or a compatibility path.
tetopath becomes the renderer, and anything that exists only to serve Cycles
is deleted once the replacement path works.

That changes the shape of the work compared with a soft migration:

- **No compatibility shims.** Rename and move code freely; do not preserve
  `operandi_cycles::*` re-exports for upstream.
- **No deprecation window.** Remove the Cycles UI as soon as tetopath owns
  the output; there is no need to keep both engines switchable for users.
- **Delete, don't annotate.** Upstream's "two engines, one scene description"
  policy is replaced, not footnoted. `RENDERING.md` is rewritten for the fork.
- **Upstream tests are not sacred.** Cycles-oracle and engine-parity tests go
  with Cycles unless they test something the fork still has.
- **No upstream merge risk.** The risk is the opposite: future upstream
  fixes are not coming in automatically. Accepted.

## What "replace" means

Today the split is already half done:

- The Preview **opens with tetopath** as its only engine (Phase 1): the
  picker, the Cycles fallback and the Cycles capability badge are gone.
- `operandi-tetopath` depends on `operandi-render` (renamed from
  `operandi-cycles` in Phase 4) for the **neutral packet**:
  `RenderMesh`, `RenderShader`, `ShaderOp`, `Settings`, `View`, `Pass`,
  `SceneLight`, `EnvironmentLayer`, `scene_meshes_at`, `light_power`,
  `tile_code`, `snapshot`, `kit_renderer`. The Cycles C++ bridge, its
  `cycles` feature and the `render`/`render_live`/`Session` entry points
  are deleted; no Cycles library is linked by any crate.
- tetopath owns **File > Render Viewport**, **Render Frame Range**,
  preset thumbnails and the matcap renders too (Phases 2–3): the still, its
  per-frame renders, render outputs, history, EXR save, the MCP `render`
  call, the preset browser's rendered previews and `--render-matcap` run
  through the same packet and lifecycle as the Preview. The
  Hydra/3Delight/Arnold kit path was removed in Phase 6, and no Cycles
  build or packaging script remains (Phase 5).
- The icon studio (`crates/operandi-icon-studio`, `scripts/render-icons.sh`)
  renders icons through tetopath since Phase 4 (engine ported early so
  deleting Cycles left it compiling); the full contact sheet still needs
  visual approval in Phase 5.

## Fork decisions

These are the recommended calls; the maintainer can overrule any of them.
They are recorded so implementation does not stall on them.

- **Outputs kept:** Render Viewport still, Render Frame Range, Render
  Outputs/AOVs, EXR/PNG save, history strip, pause/finish/cancel,
  statistics. These are the product.
- **Render Region: dropped.** tetopath v1 refuses it by name
  (`packet.rs`: "region rendering is not supported in v1"). Do not fake it by
  cropping the display. If it returns, it is a tetopath feature.
- **Kits/Hydra/3Delight/Arnold: dropped from the fork.** They are separate
  renderers, not tetopath, and they were hosted in the Cycles crate. Remove
  their UI, commands and helper build. This removes a large amount of surface
  area that would otherwise slow the fork down.
- **Thumbnails:** preset and matcap thumbnails render through the tetopath
  still path at small resolution, cached on disk. No Cycles fallback.
- **Icon studio: ported to tetopath.** It uses the same neutral packet and
  the still renderer, so icons keep their Cycles studio look through
  tetopath. This is required for "no Cycles anywhere"; the alternative
  (keep Cycles as a dev tool forever) is rejected for a hard fork.
- **Render item / renderer picker:** tetopath is the only renderer. Remove
  the renderer chooser and the `operandi.render.renderer` kit names that only
  made sense with kits. Keep `operandi.render.renderers` reading as a
  one-entry list if scripts expect it, or delete it.
- **Cycles-only settings** (device, adaptive sampling, caustics, light tree,
  etc.) leave the Render item's UI and the packet unless tetopath has a
  matching knob. Do not carry dead controls "for compatibility".

## Route

Ordered for a hard fork: make tetopath own each output, then delete the
Cycles crate and everything that built it. Every phase leaves the fork
runnable.

### Phase 1 — tetopath-only app (1 day) — **done 2026-12-09**

- Remove `Engine::Cycles`: the variant is gone from product builds (a
  `#[cfg(test)]` stand-in keeps the preview lifecycle tests fast), with the
  `Engine::ALL` entry, picker row, label and Cycles branches gone from
  `preview_ui.rs`. `render_ui.rs` still owns the final-render path until
  Phase 2.
- Remove the Cycles fallback: a build without tetopath says so
  (`NOT_INCLUDED`) instead of switching engines.
- Remove the Cycles capability badge, Cycles-specific notes and the "no
  Cycles renderer" gates.
- The Render item's **Renderer** choice still says Cycles: it selects the
  final-render engine, so it moves with the kit surface in Phase 6 (the
  built-in entry keeps that id until the kit commands and strings go).
- Update the Preview guide page and the SDF page to say tetopath only.

### Phase 2 — tetopath renders final stills (3–5 days) — **done 2026-12-09**

Give the Render window a tetopath renderer; there is no second path to keep
in step.

- Added `operandi_tetopath::still::render_still`: it drives the same packet
  and `render_preview_live` loop the Preview uses, with the full output
  resolution, the Render item's samples, AOVs from Render Outputs and the
  denoise choice. It is the Render window's default `Renderer`; a build
  without tetopath reports `NOT_INCLUDED` (`a_build_without_tetopath_refuses_the_final_still`).
- The window lifecycle maps to the shared `RenderControl`: Pause/Resume,
  Finish (stop sampling, denoise, keep), Cancel, progressive publishes
  (`show_preview`) and samples progress. No second render loop. The live
  loop now reports tetopath's pass counts to the control (and its paused
  state), so the Preview and the still show "sample N of M" and a progress
  bar; `ot_ffi.cpp` forwards a status when the pass count changes, not only
  when the denoise line does.
- The existing `Done` path is unchanged: beauty film, output pictures, EXR
  cache/history, optional save to Pictures, MCP path. Kit renderers keep
  their own path.
- Denoise comes from `Settings.denoise` (the tetopath packet's `Denoise`
  layer); its own word for the filter reaches the status bar and the
  `denoised` flag.
- **Render Region is gone**: the window's Render Region, Clear Region and
  Region toggle are removed, a plain drag pans a zoomed picture, and the
  still refuses a region setting by name. tetopath v1 has no region render.
- **Render and Preview are no longer greyed in a build without Cycles**: the
  old `operandi_cycles::available()` gates on the Render and Preview commands,
  the Render button and the docked Preview are gone. A build without
  tetopath opens the window and reports `NOT_INCLUDED` (or draws with a kit
  renderer); it never claims there is "no Cycles renderer".
- Tests: `cpu_backend_renders_a_still_and_reports_progress`,
  `a_still_carries_its_render_outputs`, `a_region_setting_is_refused_by_name`,
  `cancel_stops_the_still`, `finishing_early_keeps_the_picture`,
  `metal_backend_renders_a_still` (ignored, run by hand), plus the existing
  render-window lifecycle/output/EXR tests (the still uses the same `Done`
  path) and `a_build_without_tetopath_refuses_the_final_still`.
- Guide: new `guide/rendering/render-window.md`; GUI checklist items 29–31
  in `TETOPATH_PREVIEW_GUI_QA.md`.

### Phase 3 — range and thumbnails (1–2 days) — **done 2026-12-09**

- **Render Frame Range** goes through the Phase 2 still per frame
  (`anim_ui`'s job calls `begin_render`): verified by
  `render_frame_range_writes_numbered_frames_through_the_still` (numbered
  files, progress, completion status). **Cancel now stops the still too**:
  `operandi.render.cancelRange` cancels the current frame's control, and
  `cancelling_a_frame_range_stops_the_current_still` proves no file is
  written for the cancelled frame.
- **Preset thumbnails** render through tetopath on the existing background
  render thread (`render_preview` → `tetopath_renderer_with_backend`, 160 px,
  24 samples), which waits while a scene render or the Preview runs — a
  cache miss never blocks the UI, and threads start lazily on the first
  request. tetopath's film is opaque, so the preview look's backdrop
  gradient is composited with the Depth pass as coverage
  (`depth_coverage`, feathered one pixel). The cache look is bumped to
  `RENDER_LOOK` 3 so Cycles-era renders regenerate. `render_into_file`, the
  `--rerender-thumbnails` and `--write-starter-meshes` commands gate on
  tetopath now.
- **Matcap renders** (`--render-matcap`, one and `--batch`) go through the
  same still path; the sphere's disc coverage is applied geometrically
  (`apply_disc_coverage`) because tetopath has no transparent film — opaque
  pictures stay black outside the circle, `--transparent` ones alpha 0.
  Verified on the CPU oracle: the ignored `cutaway_ball_render` writes the
  three ball looks, and a Gold matcap renders with a black/transparent
  corner and the sphere centred.
- **Playblast/viewport capture** stays app-side and is unaffected.
- GUI checklist: items 32–34 in `TETOPATH_PREVIEW_GUI_QA.md`.

### Phase 4 — keep the packet, delete the renderer (2–3 days) — **done 2026-12-09**

In a hard fork this is simpler than extracting a compatibility crate:

- Renamed `operandi-cycles` to **`operandi-render`** and kept only the
  neutral packet: `RenderMesh`, `RenderShader`, `ShaderOp`, `Settings`,
  `View`, light and environment translation, `scene_meshes*`,
  `surface_export`, `outputs`, `snapshot`, `Pass`, `tile_code`,
  `light_power`, `RenderShader::compile_through_graph`. The kit renderer
  modules were removed in Phase 6.
- Deleted the C++ bridge (`cycles/`), `build.rs`, the examples,
  `available`, `cycles_version`, `render`, `render_live`, `render_kept`,
  `release_kept`, `Session`, the `abi`/`ffi` modules, `resource_path` and
  the `cycles` feature (from `operandi-render`, `operandi-app` and the
  icon studio). The Render Device preference now picks tetopath's backend
  (Metal vs the CPU oracle) instead of a Cycles device.
- Pointed `operandi-tetopath`, the app and the icon studio at
  `operandi-render`. The icon studio's engine switch to tetopath (Phase 5
  work) was pulled into this phase so deleting `render` left it compiling:
  it renders through `operandi_tetopath::still::render_still` with Depth
  coverage for transparency, and `scripts/render-icons.sh` builds it with
  `--features tetopath`. The contact-sheet visual approval stays Phase 5.
- Tests: pure packet tests kept (inline packet tests plus the compile-only
  tests in `materialx_graph_tests`, `node_graph_tests`, `openpbr_tests`,
  `vertex_map_tests`, `material_extras_tests`, `node_editing_tests`,
  `caustics_tests`, `environment_tests`); render-engine tests deleted
  (inline Cycles renders, `session_tests`, `outputs_*_render_tests`,
  `anim_render_tests` and peers, the Cycles-vs-tetopath parity test). The
  app's USD render probes now render through the tetopath still. No
  `operandi_cycles`/`operandi-cycles` name remains in code or Cargo
  manifests.

### Phase 5 — remove Cycles everywhere (2–4 days) — **scripts/CI/packaging done 2026-12-10**

- The icon studio's engine switch landed in Phase 4 (see above). Remaining:
  verify the whole contact sheet against the current icons through
  tetopath; the set must keep one consistent look. Visual approval still
  applies before any `--install`. (All 584 icons rendered through tetopath
  on 2026-12-10, 0 failed:
  `development/icon-studio/contact-sheet.png`; approval is the
  maintainer's. `render-icons.sh` also points tetopath at its installed
  `tetopath.metallib` and shader manifest now, which a plain binary can't
  find by itself.)
- **Done:** deleted `scripts/build-cycles.sh` and
  `scripts/gather-cycles-libs.py` (the latter renamed
  `scripts/gather-shared-libs.py`, since the Hydra helper still uses it
  until Phase 6). OpenUSD and the Hydra helper now get Blender's library
  pack from the new `scripts/fetch-library-pack.sh`.
- **Done:** Cycles removed from `build-release.sh`, `release-macos.sh`,
  `macos-app-bundle.sh`, `watch-app.sh`, `rebuild-app.sh`, `release.sh`,
  `new-worktree.sh`, `nightly.sh`, `merge-check.sh`,
  `build-release-container.sh` (and its Containerfile's GPU compilers),
  `test-build.sh`, `tester-build.sh`, `test-release-painting.py`, the
  workflows, `xcode/build-app.sh` and `tools/guide_shots.py`; docs in
  `CI.md`, `RELEASING.md`, `RELEASE_BUILDS.md` and `SETUP.md`.
- **Done:** Cycles libraries, kernels and the built licence copy are gone
  from both bundles; tetopath's dylib, kernels and licences stay.
  `docs/licenses/cycles/` stays because `cycles_noise.rs` /
  `cycles_voronoi.rs` still adapt Cycles code that ships.

### Phase 6 — delete dead surface and rewrite docs (1–2 days) — **done 2026-12-10**

- **Done:** removed the renderer-kit surface: `kits/hydra`, the
  `kit_render`/`kit_hydra`/`kit_materials`/`kit_live`/`render_snapshot`/
  `render_renderer`/`live_delta`/`kit_outputs` modules, their commands
  (`operandi.kit.get`, `operandi.render.renderer(s)`,
  `operandi.render.rendererSetting`, `operandi.render.snapshot`,
  `operandi.shader.create`), the Storm view mode, the Preview's kit
  renderer path, the Arnold/3Delight installer UI and the
  `scripts/build-hydra-helper.sh` build. `[[renderer]]`, `[hydra]` and
  `[[material]]` are refused when a kit is loaded; `LayerExtras::kit`,
  `RenderSettings.renderer` and `renderer_settings` still read and write
  back an older scene's saved data.
- **Done:** the general kit system (importers, commands, panels, item
  kinds, Python) is unchanged; `[[item]]` remains kit API 3's part.
- **Done:** `docs/RENDERING.md` rewritten for tetopath as the only
  renderer, and `docs/KITS.md`, `docs/ARCHITECTURE.md`, `docs/CI.md`,
  `docs/DEPENDENCIES.md`, `docs/MCP_BRIDGE.md`, `docs/RELEASE_BUILDS.md`,
  `docs/SETUP.md` and the guide pages updated; the renderer-kit guide pages
  (`kits/renderers.md`, `kits/ors.md`, `kits/materials.md`,
  `rendering/hydra.md`) and the old renderer-kit QA pages are deleted.
- **Done:** user-facing "Cycles" strings and tooltips replaced; the
  examples' renderer kit (`examples/kits/snapshot_preview`) deleted.
- Not in this phase: the Phase 7 full tier, feature build and GUI pass.

### Phase 7 — verification (2 days)

- **Done (2026-12-10):** the full tier on the default build:
  `cargo fmt --check`, workspace clippy `-D warnings`, `scripts/test-all.sh`
  (9063 passed, 0 failed).
- **Done:** the tetopath feature build: workspace clippy with
  `--features operandi-app/tetopath` clean, and the workspace tests with the
  feature green (9097 passed, 119 ignored heavy probes; 34 tests only exist
  with the feature).
- **Done:** no-Cycles build: the default build has no `operandi-cycles`
  package or `cycles` feature left, and
  `a_build_without_tetopath_refuses_the_final_still` (run without the
  feature) shows the app reporting the missing renderer instead of
  switching engines. No Cycles library is installed or linked.
- **Done, real GPU (Apple M4, Metal 4):** `metal_backend_renders_a_still`,
  `metal_backend_renders_a_large_mesh` (131,072 triangles at 64x64, 2 spp,
  216 ms), `metal_publishes_progressive_frames`,
  `sdf_julia_osl_material_renders_on_metal` (SDF item + inline OSL), the
  1080p `preview_performance_sweep` (512 spp: first frame 77.8 ms cold /
  29.8 ms warm, 16 frames, ~224 ms between them),
  `preview_repeated_starts_do_not_grow_memory`, and `denoise_sweep`
  (MetalFX; `auto` falls back to the bilateral filter because this dylib
  has no OIDN support compiled in).
- **Done, outputs and frame range (tests):** AOVs save as Render Outputs
  (`tetopath_aovs_save_as_render_outputs`), and the frame range writes one
  numbered frame per still and stops on cancel
  (`render_frame_range_writes_numbered_frames_through_the_still`,
  `cancelling_a_frame_range_stops_the_current_still`). The still's own
  outputs/EXR tests run in the default tier. Item 32 of the GUI checklist
  still covers the same path in the app.
- **Done in Phase 5:** the icon studio contact sheet rendered through
  tetopath (584 icons, 0 failed). The maintainer's visual approval and
  `scripts/render-icons.sh --install` remain.
- **Done, the app binary with no Cycles:** a release build with
  `--features tetopath` ran
  `--render-matcap Gold ... --hdri fixtures/usd/usd_t1/sky.hdr` (128 px,
  8 spp) and wrote its PNG through tetopath's Metal still; the build has no
  Cycles package or library. A bare `target/release` binary needs
  `TETOPATH_METALLIB` and `TETOPATH_SHADER_MANIFEST` from
  `development/tetopath/install/share/tetopath` (the app bundle sets them).
- **Not done here:** the GUI pass with `OPERANDI_DEV_DATA`, recorded in
  `TETOPATH_PREVIEW_GUI_QA.md` (this agent's screen control is view-only;
  items 28-35 await the maintainer or Codex), and a launch on a signed,
  notarized build on a clean machine (no Developer ID certificate here).

## Work estimate

| Phase | Rough effort |
|---|---|
| 1 tetopath-only app | 1 day |
| 2 tetopath stills | 3–5 days |
| 3 range and thumbnails | 1–2 days |
| 4 packet crate, delete FFI | 2–3 days |
| 5 icon studio + scripts | 2–4 days |
| 6 dead surface + docs | 1–2 days |
| 7 verification | 2 days |
| **Total** | **~12–19 working days** |

Region render is not in the estimate; it would be a separate tetopath
feature.

## Risks and accepted losses

- **Region render is gone** unless tetopath implements it.
- **Kits are gone** (Hydra, 3Delight, Arnold). A scene that relied on a kit
  renderer has no path in this fork. Accepted under the hard-fork decision.
- **Coverage is not parity.** tetopath reports unsupported material inputs,
  lights and environments instead of approximating them. Those refusals are
  the design, not bugs to paper over.
- **macOS/Metal only.** The product path is Metal; the CPU oracle is for
  tests and CLI. Linux/Windows final rendering waits for a tetopath backend.
- **No upstream fixes.** Security fixes, new features and refactors from
  upstream Operandi must be ported by hand if wanted.
- **Packet coupling.** Moving the neutral packet is the riskiest mechanical
  step; do it with tests, not logic edits.
- **Icon studio port** is real work: camera, lights and materials must match
  the approved set, and a bad match changes every icon at once.
- **Existing function-size debt** is no longer a merge gate, but new code
  should still stay under the 150-line limit where practical.

## Done when

- The app builds and launches with no Cycles library and no `cycles`
  feature; tetopath is the only renderer offered.
- A still, a frame range, Render Outputs and EXR save work through tetopath,
  with pause/finish/cancel and the history strip.
- No Cycles UI, command, feature, build step, shipped library or test
  remains; the icon studio renders through tetopath.
- `RENDERING.md`, the guide, `CI.md`, `DEPENDENCIES.md` and `PROGRESS.md`
  describe this fork's tetopath-only renderer.
- Full tier and the GUI checklist pass.

## First three changes

1. Phase 1 alone: delete the Cycles engine from the UI and docs, leaving
   tetopath as the only Preview.
2. Phase 2: a tetopath still render in the Render window.
3. Phase 4: rename the neutral packet crate and delete the Cycles FFI, so
   later phases have nothing left to build against.

## Relation to the OSL cleanup

The OSL graph editor was removed on this branch; the inline OSL program on a
material tag stays because it is exactly what tetopath can compile
(`Material.osl` → the packet's `OslShader` link, Metal only). The Julia
surface example in `docs/guide/src/reference/sdf-items.md` is the guide for
that path. Nothing in this plan depends on the removed editor.
