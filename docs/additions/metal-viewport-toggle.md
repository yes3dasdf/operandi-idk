# Porting metal-viewport as a toggled wgpu alternative viewport

Plan and research note (2026-12-16, status: Exploring — no code yet).
Not a spec and not a promise to ship; behavior changes to Operandi still go
through the usual spec / UI rules.

Source: `/Volumes/archive/data/projects/metal-viewport` (single commit
`726ecf1`, Swift + Metal carved out of teto3d on 2026-11-30; 2,133 lines
across `Sources/` and `Shaders/`).

Goal: port that renderer into `operandi-app` as an optional, macOS-only
**Metal viewport backend** that a user can toggle against the existing wgpu
viewport at runtime. wgpu stays the default and the only backend on Windows
and Linux. This follows [custom-renderers-and-viewports.md](custom-renderers-and-viewports.md),
which records that Operandi has one interactive renderer (wgpu via eframe)
and no backend switch.

## Bottom line

- **Port the renderer, not the host.** `MetalViewport.swift` (NSView,
  `CAMetalLayer`, `CADisplayLink`, mouse events) is replaced by egui's
  viewport rect, input and repaint loop. Only the pixels are exchanged:
  `viewport/view_ui.rs` paints a `TextureId` into the view rect
  (`painter.image(...)`, `view_ui.rs:362`), and all Operandi overlays,
  handles, HUD, tools, picking, undo and save stay where they are.
- **Toggle per user, default wgpu.** A preference (`wgpu` | `metal`),
  `pref.value` key, and command/menu entry, macOS + a cargo feature only.
  Switching never touches the scene, selection, camera or undo history.
  Unavailable Metal or a compile error falls back to wgpu with a reason.
- **Be honest about scope.** `metal-viewport` is a small demo rasterizer:
  vertex-coloured meshes, one hard-coded PBR material, grid and a
  selection outline, one perspective view. Operandi's wgpu viewport is
  ~34,000 lines of app code in `graphics/` plus the overlay/tool layer.
  The port starts as an **experimental A/B viewport**, not parity. Phases
  below add features one at a time; parity must be earned and measured.

## What metal-viewport contains

| Source (`metal-viewport/`) | Lines | What it is | Porting disposition |
|---|---:|---|---|
| `Sources/MetalViewport.swift` | 167 | `NSViewRepresentable` host, `CAMetalLayer` (BGRA8 sRGB, 3 drawables), `CADisplayLink`, orbit/pan/zoom/click input | **Don't port.** egui supplies rect, input, camera and repaint; keep Operandi navigation and picking. |
| `Sources/Renderer.swift` | 884 | Metal 4 renderer: 3 frames in flight, `MTL4CommandQueue`/buffers/allocators/argument table/residency set; pipelines for depth prepass, grid quads, opaque, outline, shadows, light-cluster compute; 4× MSAA, 3-cascade 1024² shadow array, forward+ 16×9 clusters (≤8 lights), split-sum IBL, ACES; overlay bits for grid/outline; click pick via `teto3d_core_pick` | **Port the core.** Drop `teto3d_*` and its cube/shaderball setup; replace with Operandi scene, camera, selection. Metal 4 types can be replaced by Metal 3 equivalents (see below). |
| `Shaders/Shaders.metal` | 286 | MSL: `viewport_vertex`, `shadow_vertex`, grid/outline instanced line quads, `build_light_clusters`, GGX direct light, cascaded `sample_compare` shadows, split-sum IBL (irradiance, prefiltered cube, BRDF LUT), ACES filmic | **Keep nearly verbatim** as an embedded asset first. Later reconcile look with `view_display` / Operandi colours. |
| `Sources/SceneBridge.swift` | 155 | Consumes the C ABI `teto3d_frame_packet_*`, expands indexed geometry into non-indexed `Vertex { position, normal, color }`, reads material colours and draw ranges | **Replace** with an Operandi scene adapter (from `WorldDraw` / `gpu_scene` resident geometry). No `teto3d` dependency. |
| `Sources/Environment.swift` | 199 | CPU procedural HDR sky → RGBA16F cubemap, irradiance (16²), prefiltered specular (64², 6 mips), 64² BRDF LUT | **Port to pure Rust** (math is device-free and testable everywhere). Later it can be swapped for Operandi's HDRI/environment path. |
| `Sources/Geometry.swift` | 132 | Unit quad corners, grid line instances, cube/cage, `faceOutline(face:)` assuming `face * 6` | Replace grid with Operandi grids; replace outline with selection geometry from the `Selection`. `faceOutline` is cube-specific. |
| `Sources/OrbitCamera.swift` | 67 | Orbit camera, `fovY = 0.9`, near `0.05`, far `1000`, GL-style projection (`[-1,1]` depth) | Replace with Operandi `Camera` (perspective + Top/Front/Side ortho, `Camera::project`, `depth = 1 - near/z`). |
| `Sources/AppSettings.swift` | 88 | `UserDefaults` material colours, viewport background | Replace with Operandi theme / view display / viewport preferences. |
| `Sources/ColorTransform.swift` | 36 | Identity and LUT `ColorTransform` hooks | Skip first; Operandi has its own display colour pipeline. |
| `Sources/KernelRegistry.swift` | 79 | FNV hashes and a manifest that verifies MSL functions exist | Port as a pipeline list + "every named MSL function exists" check/test. |
| `Sources/Shaders.swift` | 31 | Default library lookup with source fallback | Replace with embedded `include_str!` + runtime compile (or build-time `xcrun metal` if runtime compile proves unreliable). |
| `Sources/ViewportStats.swift` | 9 | FPS, draw calls, core version | Map to `graphics/frame_stats.rs` / status line. |

The README's "not included" pieces (`DocumentBridge`, `teto3d` C ABI,
`shaderBall.obj`, app shell) are not needed: Operandi supplies the scene,
camera, selection and app.

## Gap between what it draws and Operandi's viewport

| Feature | metal-viewport | Operandi wgpu viewport |
|---|---|---|
| Views | One perspective layer | Multiple docked views, perspective + ortho Top/Front/Side, per-view camera and display settings |
| Geometry | Cube or one OBJ via C ABI | All scene items with placements, shared instances, subdivision patches, mesh stacks, previews, non-mesh kinds |
| Shading | Vertex colour × GGX, `f0 = 0.04`, constant roughness 0.5 | Wireframe/Solid/Shaded/Vertex Map/Gooch/Cel/Matcap/Texture/Default/Advanced, materials, texture layers, transparency, weight/UV tints |
| Wire / points / selection | Only a cube face outline in quads; grid quads | Full wire (fading, per-stroke), point dots, rollovers, x-ray, tag outlines, item silhouettes, topology mode, UV seams |
| Lighting / environment | ≤8 lights, shadows only on first directional light, procedural split-sum IBL, tint/intensity | View key light or scene lights, HDRI/environment layers, backdrops, sky pictures, shadows, Advanced look behaviour |
| Overlays / UI | Grid + outline bitmask, FPS text | Handles, gizmos, falloff, HUD, view label, component overlays, playblast hiding, tool previews |
| Picking / input | `teto3d_core_pick` at click; NSView mouse orbit/pan/zoom | CPU `picking::Surface`, click/lasso/hover, navigation preferences, tablet, 3D mouse, tools |
| Colour | ACES in shader + sRGB drawable | Own display shading, theme palette, gamma-encoded RGBA8 target sampled by egui |

First slice should therefore target **one ordinary shaded view** (mesh
fills, grid, background, selection highlight/outline, egui overlays on top)
and state that textures, special styles, volumes/splats/backdrops, etc. are
not drawn by the Metal backend yet.

## Integration plan

### Where the seam is

The wgpu path is concrete, not a trait, but the paint boundary is narrow:

1. `viewport/view_ui.rs` allocates the view rect `r`, builds the scene,
   `WorldDraw` and overlays, calls `gpu.draw(self.drawing_view, size, ...)`
   (`graphics/gpu.rs:2001`), gets a `TextureId`, and paints it into `r`
   with `painter.image(texture, r, ...)` (`view_ui.rs:362`). Everything
   after that (HUD, overlays, handles, menus) is plain egui.
2. `ViewportGpu::draw` allocates/reuses a per-view target keyed by view id
   (`targets: BTreeMap<u32, Target>` in `gpu.rs`), renders with wgpu and
   registers the colour texture with egui
   (`register_native_texture`, `gpu.rs:2296`).

So the Metal backend is a drop-in replacement for the pixels of one view:

- Keep egui input, picking, tools, navigation, HUD and 2D overlays.
- For a Metal-selected view, skip wgpu scene rendering of that view and
  paint a texture produced by Metal into the same rect.
- One target/surface **per visible 3D view** (matching `ViewportGpu`'s
  targets map), because two views in a layout are sampled in the same
  egui frame. Provisional: per-view targets from the start for the active
  view and any other visible 3D views, or if that is too much for the
  spike, only the active view uses Metal and other views stay on wgpu
  with a status note.

No changes to scene files, `.opscene`, undo or core geometry. No
`dyn Renderer` refactor is required for the first slice; a small backend
enum + dispatch helper is enough. If repeated parity work follows, extract
a shared scene snapshot (`SceneFrame`: fills, lines, grid, lights, camera)
that both backends consume instead of duplicating `gpu_scene` logic.

### Getting Metal's pixels into egui

This is the main technical risk. Three options:

**A. Shared IOSurface texture (recommended).** Metal renders MSAA-resolved
colour into an `MTLTexture` backed by an `IOSurface`; create a matching
`MTLTexture` on the same `IOSurface` (or import the raw Metal texture) and
hand it to wgpu as a texture view, then `register_native_texture` for egui.
Zero copy, pixel-perfect inside egui, works with docking, clipping, split
views and Retina scaling.

Open details to verify in the spike:

- **wgpu 27 raw import route.** egui-wgpu re-exports two crates' `wgpu`;
  wrapping a raw Metal texture as a `wgpu::Texture` needs the wgpu-hal
  Metal bridge (`create_texture_from_hal` / `wgpu::hal` feature). If that
  is private or changes, fall back to creating the IOSurface on a texture
  wgpu knows how to import, or plan B.
- **Synchronisation.** Metal and wgpu submit on separate command queues.
  Ideally use the same `MTLDevice` (wrap wgpu's Metal device handle) and a
  shared `MTLSharedEvent`/fence if reachable; the simple safe first
  version commits Metal and uses `waitUntilCompleted` before egui's frame
  submission. That costs latency/serialisation — measure it. Then move
  to a 2–3 surface ring with completion handlers (display surface N−1).
- **Colour format.** Existing targets are `Rgba8Unorm`; the comment in
  `gpu.rs` (`snapshot_buffer`) notes egui samples native textures as
  gamma-encoded RGBA, not sRGB-aware views. Match that: either render
  `rgba8Unorm` with ACES + sRGB encoding in the shader, or import an sRGB
  view and verify no double encode. Capture a test frame to compare.
- **Unsafe code.** All raw handle/sync FFI is unsafe and needs written
  safety reasons (repo code rule); keep it in one small module.

**B. `CAMetalLayer` overlay subview (spike only).** Add a child `NSView`
with `CAMetalLayer` to the window's content view, sync its frame to the
view rect, make it hit-test transparent so egui keeps input. Problem:
egui's layer is rendered as one frame, so an overlay above egui hides
Operandi's egui handles/HUD; an overlay below needs a transparent hole in
egui's surface. Only practical for a separate tear-off Metal window, not
the in-place viewport. `objc2-app-kit` is already a macOS dependency if a
spike wants it.

**C. CPU readback into a wgpu texture.** Simple, no interop, but copies a
full frame every update (~8 MB at 1080p) and stalls the GPU; acceptable
only as a correctness harness/test renderer, not an interactive path.

### Metal bindings and shaders

The app currently has no Metal code or Metal crates; its macOS bindings are
pinned at `objc2 0.5.3`, `objc2-app-kit 0.2.2`, `objc2-foundation 0.2.2`
(`crates/operandi-app/Cargo.toml`).

- **Use Rust + `objc2-metal` / `objc2-quartz-core`** matching the pinned
  `objc2` generation, and port `Renderer.swift` to the **Metal 3 API**
  (`MTLCommandQueue`, `MTLBuffer`, `MTLTexture`, `MTLRenderPipelineState`,
  `MTLDepthStencilState`, `MTLSamplerState`, `MTLRenderCommandEncoder`).
  The source's Metal 4 objects (`MTL4CommandQueue`, `MTL4CommandBuffer`,
  `MTL4CommandAllocator`, `MTL4ArgumentTable`, `MTL4ResidencySet`) only
  automate per-draw binding/residency and arrived with macOS 26; nothing
  in `Shaders.metal` needs Metal 4 features. The Metal 3 port sets
  buffers/textures/samplers per pass instead of through an argument table.
  Keep the same pass order: light clusters (compute, or fill the cluster
  buffer on CPU first for the spike), shadow cascades, depth prepass, grid,
  opaque, outline.
- **Do not port Swift itself.** Embedding a Swift static library adds the
  Swift runtime to the bundle; a tiny Objective-C/C shim is the repo's
  existing pattern (`docs/additions/rust-and-cpp17-interop.md`) if
  `objc2-metal` bindings become the blocker, but it should be a last
  resort.
- **Shaders** go in `graphics/metal_viewport/shaders.metal`, embedded with
  `include_str!` and compiled at runtime with
  `newLibraryWithSource:options:error:` (the fallback in
  `Shaders.swift`). No `xcrun metal` needed at build time, and no build
  script conditional is needed first; verify runtime compilation works on
  a machine without the Xcode Metal toolchain, and keep a build-time
  `xcrun` compile as a fallback. Cache the library/pipelines; compile
  lazily on first toggle and fall back to wgpu with the error string if it
  fails.
- **Feature gate:** cargo feature `metal-viewport` (macOS only, off first),
  module under `#[cfg(all(target_os = "macos", feature = "metal-viewport"))]`.
  The default build, Linux/Windows CI and `--no-default-features` keep
  compiling with no Metal symbols. Runtime check
  (`MTLCreateSystemDefaultDevice`) decides availability even in a feature
  build. Record new dependencies and licences in `docs/DEPENDENCIES.md`.
- **Licence/provenance:** `metal-viewport` has no `LICENSE` file. Confirm
  it is the maintainer's own work (teto3d) or otherwise GPL-compatible
  before copying code/shaders, and record the origin in
  `docs/DEPENDENCIES.md`.

### Feeding Operandi's scene

Do not build a second independent scene walkers — pictures and picking
would drift. Feed Metal from the same frame data the wgpu path uses:

- `viewport/view_world.rs` builds `gpu::WorldDraw` from `display_scene`
  and the resident cache. Resident fills are
  `gpu_scene::ItemGeometry` world-space corners (position, normal,
  unlit `Color32`, tint, UV, program) with a placement; edges/dots are
  separate lists. For the first slice, an adapter in
  `graphics/metal_viewport/scene.rs` can read the same `WorldDraw` /
  resident geometry results (or extract a small shared snapshot type) and
  pack `Vertex { pos, normal, color }` for Metal. Keep the per-item
  buffer cache keyed by item id + geometry generation so orbiting/panning
  uploads nothing (same fast-drag rule as wgpu).
- **Selection:** read Operandi's `Selection` for selected face/edge
  colours and outline lines; replace `Geometry.faceOutline` (cube-only).
  The `metal-viewport` click pick (`teto3d_core_pick`) is removed —
  Operandi's CPU picking stays the single source of truth.
- **Grid/background:** use the view's grid and
  `view_display::Background` / theme background, not the hard-coded
  0.03/0.04/0.06 `AppSettings` value unless it is the chosen default.
- **Camera:** convert Operandi `Camera` to `simd_float4x4`-equivalent
  column-major matrices. Replace `OrbitCamera`'s GL-style projection (and
  its perspective-only limit) with Operandi's perspective/orthographic
  views. Metal clip depth is `[0, 1]`, which fits Operandi's perspective
  formula; ortho needs its own matrix. Add a unit test comparing the Metal
  matrix's projection of sample points with `Camera::project` (the same
  contract `gpu_scene.rs` documents), and keep click picking on Operandi's
  projector.
- **Lights/environment:** pack up to 8 lights from Operandi's view
  lighting (`KeyLight` / scene lights, Show Scene Lighting) into the
  source's 4×`float4` per light layout; first directional light gets the
  3 cascades. Port `Environment.swift`'s procedural sky/IBL in Rust for
  parity with the source; later map Operandi's environment/HDRI path.
- **Display look:** the source shader ignores Operandi's display styles
  and theme palette. First slice matches one basic shaded look and
  background; each additional style/material feature is explicit work in
  later phases.

### Toggle, preferences and commands

- **State:** add `backend: ViewportBackend` (`Wgpu` default, `Metal`) to
  `ViewportPreferences` (`settings/viewport_preferences.rs`, saved in
  `viewport-display.json` via `prefs_file.rs`). It is per user, not scene
  data. Use `serde(default)`; `deny_unknown_fields` means an older build
  will reject a file containing the new field — acceptable for a new
  opt-in (or keep it in a separate small preference file if that matters).
  Don't put the backend on `ViewDisplay`: that is per-view scene/workspace
  state and saved in layouts/presets.
- **Scriptable pref:** add `pref.value viewport.backend wgpu|metal|?` in
  `settings/prefs_commands.rs` (UIC-164 requires a key for every new
  preference; tests read the label).
- **UI + command:** a row on Preferences > Display
  (`settings/preferences.rs` `Page::Display`), and/or a View menu entry
  backed by a new command in `operandi-core/src/command_registry/commands/view.rs`
  (provisional name, check the reference name map first) classified
  `.ui()` (UIC-225) — not undoable, not in scene history. Optional shortcut
  through the input map. Only shown/enabled on macOS with the feature;
  otherwise disabled with "macOS only" or hidden.
- **Toggle behaviour:** switching applies on the next painted frame;
  Metal resources are created lazily and released when switching back
  (after in-flight frames complete). Scene, selection, undo history,
  camera and layout are untouched. If Metal is unavailable, the feature
  is off, the library/pipeline fails to compile, or a view is unsupported,
  paint with wgpu and show one status line naming the reason — never
  switch silently (`docs/PROGRESS.md` backend-error precedent).
- **User-facing docs:** once the toggle is visible, it changes what a user
  can do: UI bible check and a User Guide page note are required before
  merge (UIC-300, `docs/guide/RULES.md`). No new icon is needed unless a
  menu entry gets one (studio-rendered only).

### Proposed files

Follow the area-folder and one-file-per-thing rules (AGENTS.md):

- New (`crates/operandi-app/src/graphics/metal_viewport/`):
  - `mod.rs` — feature gate, availability, small handle for the viewport
    panel (create/update/draw view → `TextureId` or render target).
  - `renderer.rs` — port of `Renderer.swift` (Metal 3 objects, pipelines,
    passes, MSAA, shadows, clusters, IBL uploads); no Operandi app state.
  - `shaders.metal` — copy of `Shaders.metal`, later aligned per phase.
  - `environment.rs` — pure-Rust port of `Environment.swift`.
  - `scene.rs` — Operandi `WorldDraw`/`gpu_scene`/camera/lights adapter,
    line/grid packing, selection lines. Device-free math unit-testable on
    all targets.
  - `shared_texture.rs` — IOSurface ↔ MTLTexture ↔ wgpu texture/TextureId
    and frame synchronisation (macOS-only unsafe, documented safety).
- Touched (small seams, sorted one-line additions where applicable):
  - `graphics/mod.rs` (declare the module),
  - `graphics/gpu.rs` and/or a new `graphics/viewport_backend.rs`
    (backend enum + dispatch, register imported texture with egui),
  - `viewport/view_ui.rs` (branch around `gpu.draw` / `painter.image`),
  - `viewport/view_world.rs` if the shared snapshot is extracted there,
  - `settings/viewport_preferences.rs`, `settings/prefs_commands.rs`,
    `settings/preferences.rs`, `command_registry/commands/view.rs`,
    `operandi-app/Cargo.toml`, `docs/DEPENDENCIES.md`.
- Tests: pure math tests in the module (camera projection parity, light
  packing, cascade splits, IBL sample values, MSL function-name manifest);
  macOS GPU test gated behind the feature that creates a device, compiles
  shaders, renders a small offscreen frame and checks non-blank pixels /
  coverage vs the wgpu capture; preference round-trip and fallback tests
  that run everywhere.

## Acceptance criteria for the first slice

Written before coding, per the repo's "Building a tool" rule:

1. On macOS with `--features metal-viewport`, setting
   `viewport.backend` to `metal` (or the UI toggle) draws the active 3D
   view with the Metal renderer; default, feature-off and non-macOS builds
   still use wgpu and contain no Metal code paths.
2. The Metal view shows the same visible scene geometry as wgpu — item
   placements, flat/smooth normals, display colours, grid, background,
   selection colour/outline — inside the same egui rect, aligned with
   Operandi picking (projection parity test; clicked points/edges agree
   across backends).
3. egui overlays (handles, HUD, tool overlays, rollovers, menus) still
   draw on top and remain interactive; input, tools, undo and camera
   behave identically in both backends.
4. Switching back and forth during navigation/drag does not crash or leak;
   Metal targets/textures are released when returning to wgpu, and the
   wgpu backend pays no extra per-frame cost while selected.
5. When Metal is unavailable or shader/pipeline compilation fails, the
   view paints with wgpu and reports one clear reason; an invalid
   `pref.value` is rejected with a message and leaves the backend unchanged.
6. The preference persists across restarts per user and never affects
   `.opscene` save/reopen; scene bytes and undo history are unchanged by
   toggling.
7. Pure-Rust tests pass on every CI platform; the macOS GPU test passes on
   the real Apple GPU (`scripts/merge-check.sh`) and is skipped where no
   GPU exists; fmt, clippy and workspace tests pass with and without the
   feature.
8. If the toggle is user-visible, its Preferences/Guide text names its
   experimental subset honestly (no "Modo parity" claims) and no new
   non-studio icons are added.

## Phases

1. **Spike (de-risk first).** Add `objc2-metal`/`objc2-quartz-core` or a
   minimal shim, compile `Shaders.metal` at runtime, render the source's
   cube offscreen on an IOSurface, and get those pixels into an egui
   texture (raw wgpu import or temporary CPU readback). Measure shader
   compile time, toggle latency, and whether the Metal 3 port +
   `waitUntilCompleted` sync is fast enough to continue.
2. **Scene + camera + toggle.** Adapter from `WorldDraw`/resident geometry,
   Operandi camera matrices, grid, background, basic shaded look, 4× MSAA,
   per-view targets for the active view; hidden preference/command behind
   the feature flag and an env var until Phase 3.
3. **Selection, lights, environment.** Operandi selection colours/outline,
   view/scene lights, cascaded shadows, procedural IBL port, stats/status,
   per-view targets for all visible 3D views.
4. **Display-look parity, one piece at a time.** Match Operandi styles in
   order of usefulness (e.g. shaded/Default, wireframe overlay, active vs
   inactive colours, ortho views); decide per feature (textures, materials,
   transparency, backdrops, volumes, splats, matcaps/HDRI) whether to port
   or force wgpu for that view. Re-measure drag frame cost on the 16k
   polygon grid before calling a phase done.
5. **Evaluate.** Compare GPU/CPU time and memory with wgpu on real scenes,
   weigh maintenance of two viewport backends and macOS-only scope, and
   recommend keep / park / replace. Update this note and `TRACKER.md` with
   the outcome.

## Open questions / risks

1. **Why this port?** Performance on macOS, a step toward native Metal,
   or an experiment? The answer sets the stopping point (a shaded A/B view
   vs a real replacement) and should be the maintainer's call.
2. **Licence.** No LICENSE in `metal-viewport`; confirm ownership/GPL
   compatibility before importing source or shader code, and record it.
3. **Raw interop.** Does wgpu 27 expose a usable IOSurface / raw Metal
   texture import without patching crates? Same-device queue ordering?
   If not, only the tear-off-window or CPU-readback routes remain — which
   changes the value of the port.
4. **Metal 4 vs Metal 3.** The source is Metal 4 (macOS 26+). The pinned
   `objc2` bindings predate it. Confirm it is fine to port to Metal 3
   rather than using raw `msg_send!` for `MTL4*` classes (assumed yes: no
   shader feature needs Metal 4).
5. **Colour pipeline.** Avoid double sRGB encoding through egui's
   gamma-encoded sampling; decide target format and tonemap to match
   Operandi's display rather than `metal-viewport`'s drawable.
6. **Unsupported scene content.** When a view has materials, wire
   overlays, non-mesh items, backdrops or transparent surfaces, does the
   Metal backend draw its approximation (with a status note) or does the
   toggle fall back to wgpu per view? Provisional: draw the supported
   subset and name the gaps; never claim parity.
7. **Per-view vs global toggle.** Global preference first; per-view state
   would need to live in layout/workspace data and a Metal target per view.
   Decide before exposing the setting.
8. **Runtime shader compile** without Xcode's Metal toolchain; fallback
   is a feature-gated `build.rs` step using `xcrun -sdk macosx metal`.
9. **New dependency versions.** Pick `objc2-metal`/`objc2-quartz-core`
   matching `objc2 0.5.3`, or a tiny Objective-C shim; record licence and
   provenance in `docs/DEPENDENCIES.md`.

## Where to look

| Topic | Source |
|---|---|
| Source repo & inventory | `/Volumes/archive/data/projects/metal-viewport/README.md`, `Sources/`, `Shaders/Shaders.metal` |
| Existing renderer survey | [custom-renderers-and-viewports.md](custom-renderers-and-viewports.md) |
| Paint seam / texture registration | `crates/operandi-app/src/viewport/view_ui.rs:362`, `graphics/gpu.rs:2001,2296` |
| Per-view targets / view data | `crates/operandi-app/src/graphics/gpu.rs` (`Target`, `ViewportGpu`), `graphics/gpu_scene.rs`, `viewport/view_world.rs` |
| Scene/camera projection contract | `graphics/gpu_scene.rs` header, `camera.rs`, `viewport/pick.rs`, `picking/` |
| Display styles / colours | `view/view_display.rs`, `theme/`, `materials/display_shading.rs` |
| Preferences and command keys | `settings/viewport_preferences.rs`, `settings/prefs_commands.rs`, `settings/prefs_file.rs`, `command_registry/commands/view.rs` |
| Native interop precedent | [rust-and-cpp17-interop.md](rust-and-cpp17-interop.md), `operandi-tetopath/`, `docs/DEPENDENCIES.md` |
| Rules to follow when it becomes real | AGENTS.md (fast drags, safe Rust, deps), `docs/UI_BIBLE.md` (UIC-225, UIC-164, UIC-300), `docs/guide/RULES.md` |
