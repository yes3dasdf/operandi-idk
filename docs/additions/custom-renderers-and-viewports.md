# Custom renderers and viewport alternatives — findings

Survey of what Operandi has today for renderer backends, alternate viewports,
and rendering extension points. These are research notes, not a spec or a
promise to build anything.

## Bottom line

There is **one** interactive renderer: **wgpu**, hard-coded through eframe.
There is no renderer abstraction trait, no pluggable backend interface, and no
OpenGL / native Metal / Vulkan / DirectX / software viewport. Cycles is a
separate, optional path tracer for final renders and the Preview window — it
never draws the 3D viewport.

## What exists today

### wgpu only, via eframe

- `crates/operandi-app/src/main.rs:3863-3869` sets
  `eframe::NativeOptions { renderer: eframe::Renderer::Wgpu, wgpu_options: gpu::wgpu_configuration(), … }`.
- `crates/operandi-app/src/gpu.rs` owns offscreen render textures, depth and
  rasterization (`:1-4`); `ViewportGpu` at `:670-676`; `wgpu_configuration()`
  at `:359-385`.
- `crates/operandi-app/src/gpu_scene.rs:1-12` builds world-space geometry once
  and projects it in WGSL per view.
- Sub-renderers are concrete structs, not traits: `grid.rs:234 Renderer`,
  `backdrop_gpu.rs:61 Renderer`, `environment_gpu.rs:477 Renderer`, plus
  `material_gpu.rs`, `subd_gpu.rs`, `gpu_chunks.rs`, `display_shading.rs`.
- View shading styles (`view_display.rs:13-39`: Wireframe, Solid, Shaded,
  VertexMap, Gooch, Cel, Matcap, Texture, Default, Advanced) are all WGSL
  pipelines — modes of one renderer, not different renderers.

### Backend *ranking* is not a renderer backend

- `crates/operandi-app/src/gpu_backend.rs` (157 lines) only picks among wgpu's
  own adapters: Windows order `Vulkan, Dx12, Gl`; elsewhere `Metal, Vulkan,
  Gl, Dx12` (`:16-24`). Real GPU before software (`:26-41`).
- `WGPU_BACKEND=vulkan|dx12|gl` limits the choice (read by egui-wgpu); there is
  no UI setting for it.
- `gpu_memory.rs:128-132` uses `wgpu::hal::api::Metal` directly for the memory
  budget on macOS — a concrete coupling that would need work for another API.
- No renderer/backend feature flags in `operandi-app/Cargo.toml:64-77`; deps
  include `eframe` with `wgpu` and `egui-wgpu`, but no `glow`, `ash`, `metal`,
  `opengl` or `directx` crates.

### Headless/offscreen reuses wgpu

- `qa.rs:1-6` `OPERANDI_QA_OFFSCREEN` is a QA harness (never in the shipped
  bundle): it creates an `egui_wgpu::RenderState` with no window (`:58-66`)
  and drives the normal `ViewportGpu` (`:950-978`).
- `performance_tests.rs:728-769` `headless_gpu()` makes a wgpu device for
  benchmarks; `WGPU_BACKEND` selects the API; `OPERANDI_TEST_GPU=off` skips.
- No silent software fallback: `docs/PROGRESS.md:2842-2843` says backend errors
  are reported in diagnostics, not switched to a software viewport.

### Cycles is a separate pipeline, not the viewport

- `crates/operandi-cycles` is feature-gated (`cycles`); without it, Render
  reports "doesn't include the Cycles renderer" (`src/lib.rs:3620-3628`).
- Device choice is one boolean: `Settings.gpu` ("Render on the GPU (Metal on
  macOS) when there is one", `lib.rs:2043-2046`). `scripts/build-cycles.sh:10-11`
  enables CPU + Metal + OpenImageDenoise; CUDA/OptiX/HIP/oneAPI are switched
  off "for now" (flags `:74-82`). C++ `pick_device()` already queries all of
  them (`cycles/operandi_cycles.cpp:3378-3391`).
- A kept session backs the Preview window (`lib.rs:3673-3810`), so camera/item
  moves restart from a cached state (ABI 17, see `PROGRESS.md:3824-3827`).
- The app swaps render functions only as **test seams**, not a user API:
  `render_ui.rs:41-43 Renderer` (default `operandi_cycles::render_live`) and
  `preview_ui.rs:27-29 PreviewRenderer` (default `render_kept`), with
  test-only `set_renderer`. Render and Preview are their own OS windows
  (`render_ui.rs:211-225`, `preview_ui.rs:1-10`).
- `RenderSettings` (`render_settings.rs:114-147`) has no engine/device field;
  the "Ray Tracing Engine" row is explicitly unbuilt (`render_item_ui.rs:10-15`).
- `docs/RENDERING.md:1-57` sets the rule: Cycles is the source of truth for
  physics; no Modo-imitating fudges; shader tree compiles to plain
  Cycles/OpenPBR materials. The shader tree's noise/voronoi WGSL is derived
  from Cycles kernels (`docs/licenses/cycles/README.md:32-43`).

### Plugin/kit hooks — placeholder only

- `kit_item.rs:1-14` describes future kits adding item kinds (splat clouds,
  VDB); a missing kit opens and saves the item unchanged, drawing only a
  dashed bounding box (`camera_light_ui.rs:1025-1059`). `installed()` always
  returns `false` (`:95-98`).
- Compile-time extension points exist for **commands** (`command_runtime.rs`
  `Registry::register`) and **mesh-op types** (`meshop_types.rs`), but none for
  rendering (`docs/guide/src/scripting/kits.md:54-81`: no kit drawing/editing).
- `docs/Operandi_Architecture_v0_1.md:295` notes Rust traits are not a stable
  native plugin ABI; no ABI, sandbox or marketplace selected.

## Explicitly discussed / planned (but not alternative viewports)

- **Portability** of the wgpu path: Vulkan/DX12 for Windows/Linux; Windows
  prefers Vulkan→DX12→GL because of measured instability
  (`gpu_backend.rs:1-12`, `docs/DEPENDENCIES.md:12-13`,
  `Operandi_Architecture_v0_1.md:311`).
- **Cycles GPU backends beyond Metal** are compiled off for now; C++ already
  queries them if enabled later (`RELEASE_BUILDS.md:82-83`).
- **GPU-only evaluator / OpenSubdiv backend** are options D06/D09 in
  `Operandi_Architecture_v0_1.md:346,360,393` and `SUBD_GPU_DESIGN.md:118-148`,
  explicitly *not* to be built as production integration; OpenSubdiv's Metal
  backend was rejected because it cannot share buffers with wgpu without
  unsafe interop.
- **Persistent Cycles session** was a planned follow-up and is now built
  (`RP-Q3`, `SPECIFICATION_QUESTIONS.md:2012-2018`; `PROGRESS.md:3824`).
- **Ray Tracing Engine row, network rendering, geometry cache, other renderers'
  panels** remain unbuilt/deferred (`render_item_ui.rs:10-15`,
  `render_preferences.rs:263-267`).

## Gaps / absent

- No `dyn Renderer`, backend enum, or renderer registry anywhere.
- No alternate interactive viewport (OpenGL, Metal, Vulkan, DX, software, CPU).
- No offscreen *scene* renderer other than the wgpu QA/test harnesses; Cycles
  offscreen CLIs render still images only (`matcap_render.rs`,
  `icon_studio_cli.rs`, `operandi-cycles/examples/render_scene.rs`).
- No plugin API to register a custom item renderer, viewport overlay or
  backend; missing kit items use the fixed dashed-box placeholder.
- No software fallback by design.
- No planned work item in docs/specs for any of the above.

## Where to look

| Area | Files |
|---|---|
| wgpu adapter/backend policy | `crates/operandi-app/src/gpu_backend.rs` |
| wgpu setup / ViewportGpu | `crates/operandi-app/src/gpu.rs:346-385, 670-874` |
| Scene→GPU geometry | `crates/operandi-app/src/gpu_scene.rs` |
| View styles (WGSL) | `crates/operandi-app/src/view_display.rs:13-103` |
| Metal memory coupling | `crates/operandi-app/src/gpu_memory.rs:128-132` |
| Offscreen QA / headless | `qa.rs`, `performance_tests.rs:728-769` |
| Kit item data / drawing | `kit_item.rs`, `camera_light_ui.rs:1025-1059` |
| Extension points & limits | `docs/guide/src/scripting/kits.md:38-81` |
| Cycles API / Session / ABI | `operandi-cycles/src/lib.rs`, `cycles/operandi_cycles.h` |
| Cycles device pick / build | `operandi_cycles.cpp:3378-3391`, `scripts/build-cycles.sh` |
| Render/Preview seams | `render_ui.rs`, `preview_ui.rs` |
| Rendering philosophy | `docs/RENDERING.md`, `docs/CYCLES_SYNC_GUI_QA.md` |
| Design / status notes | `docs/Operandi_Architecture_v0_1.md`, `docs/STATUS.md:61-78`, `docs/PROGRESS.md` |
