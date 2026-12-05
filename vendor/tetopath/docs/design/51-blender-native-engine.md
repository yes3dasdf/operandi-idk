# 51 - Blender native engine

**Status:** stage 5 landed 2026-11-01 (stages 1-4 landed the same day). This
page records the in-process C++ `RenderEngine` that replaces the Python addon's
subprocess path. The Python bridge
(`scripts/addons_core/teto_pathtracer`) stays selectable as the reference
engine; the LayerDev template now selects the native one.

## 1. Goal

Run tetopath inside Blender, not beside it:

- one render call, no `subprocess` and no renderer CLI in the loop;
- the evaluated dependency graph is translated directly into
  `tetopath::Scene`;
- Metal is the backend, through the same `tetopath_core` static library the
  Teto app links;
- progressive frames publish through Blender's `Render Result` API, so the
  image window, border render, and `F12` behave like any other engine;
- unsupported source features are reported, never silently approximated.

## 2. What landed

| Piece | Location / behavior |
|---|---|
| Build option | `WITH_TETOPATH` (default `OFF`, macOS only) in the top-level `CMakeLists.txt` |
| Renderer library | `source/tetopath/src/teto/tetopath_core.cmake` builds `tetopath_core` from the same core/Metal sources as `build.sh`; `tools/check_core_sources.py` guards drift |
| Engine | `source/blender/render/intern/tetopath_engine.cc`, registered as `TETO_PATHTRACER_CPP` from `RE_engines_init()` with `RE_INTERNAL \| RE_USE_EEVEE_VIEWPORT` |
| Scene bridge | `source/blender/render/intern/tetopath_scene_bridge.{hh,cc}` walks the evaluated depsgraph and writes an in-memory tetopath scene |
| Geometry handoff | One temporary Wavefront OBJ per evaluated mesh and material slot, transformed to world space; `MeshRef` keeps the established OBJ intake |
| Materials | `TETO_PN_Material` (model/albedo/roughness/specular/IOR/transmission/transmission color/emission), Principled BSDF (base color, metallic, roughness, IOR, transmission, emission, specular), and the legacy non-node material path; one `Material` per Blender material |
| Textures | One `TexImage` per material image slot: base color, roughness (direct or `Separate Color` channel), and normal (`Normal Map` strength → `normalScale`), with `Mapping` scale/offset/rotation, wrap mode, and sRGB/linear tagging from the loaded buffer |
| Camera | Evaluated object transform, perspective/orthographic projection, sensor fit, lens shift, and DOF (focus distance, f-stop, aperture blades/rotation/aspect) |
| Lights | Sun, point, spot, and area lights; Blender total flux is converted to the renderer's radiant intensity/radiance units |
| World | Background color and strength, including the legacy world fallback |
| Publishing | Each progressive Metal pass calls `RE_engine_begin_result`/`RE_engine_end_result`; `RenderEngine::test_break` cancels through `RenderControl` |
| Settings | `scene.teto_pathtracer` is read through RNA before translation: spp, max depth, adaptive (strength/min samples), GI clamp, caustics/photon budget, `use_cpu`, and `keep_temp`; the hidden live intent (`live_spp` target, `live_reset` scope, `live_generation`, `live_cancel`) is read from the original scene |
| Transport | `use_cpu` selects `tetopath::render_core`; otherwise `tetopath::gpu_render` publishes every completed pass |
| Live rendering | `teto_pathtracer.live_render` drives both engines. The native engine owns one accumulating film across jobs: `live_spp` is the accumulated target, `live_reset` chooses keep/film/partial/full, and `advance()` renders in sample chunks from `sample_offset`, merging each chunk into the retained film. When AOVs are requested the remaining budget is rendered in one call because `AovBuffers` is resolved per call. The Python engine and Cycles cannot accumulate across jobs, so they keep the 4, 8, 16, ... budget ladder |
| World HDRI | A world environment image is re-projected from Blender's equirectangular parameterisation into the renderer's Y-pole/opposite-azimuth layout and written as Radiance RGBE with the world Mapping rotation baked in; byte buffers decode sRGB, float buffers stay linear |
| AOV passes | View-layer passes `Normal`, `Depth`, `Material Index`, and `Diffuse Color` map to `tetopath::kAovBit*`; the engine publishes them as `RE_PASSNAME_NORMAL`, `RE_PASSNAME_Z`, `RE_PASSNAME_INDEXMA`, and `RE_PASSNAME_DIFFUSE_COLOR` alongside the combined beauty pass |
| Template | The LayerDev `startup.blend` and its runtime fallback select `TETO_PATHTRACER_CPP`; `TETO_PATHTRACER` stays in the engine selector as the reference implementation |
| UI | The existing Render Properties panel polls both `TETO_PATHTRACER` and `TETO_PATHTRACER_CPP`; the CLI path rows are Python-engine-only. The Render workspace toolbar shows Live Render for both engines, plus a shared Teto settings popover and a Cycles popover (`samples`, adaptive sampling, denoise, device, seed, persistent data, live status). The fork's Render layout exposes exactly native Teto and Cycles: its engine menu (`TETO_MT_live_engine`, also reused by the Render menu) lists only those two, and `teto.use_engine(engine=...)` switches between them. Python Teto stays available from the stock engine selector as the reference. Cycles appears only when its add-on has registered the scene properties |
| Viewport | The native engine has no `draw`/`view_update`/`view_draw`. Material Preview is routed to EEVEE by `RE_USE_EEVEE_VIEWPORT`; Rendered shading falls back to Workbench instead of asserting |
| Diagnostics | Stats line reports mesh/triangle/material/texture/light counts and the final sample count; the effective settings and kept export path print to the console |
| Build script | `tools/fork/build_blender.sh` configures `WITH_TETOPATH=ON`, prefers Blender's bundled OpenSubdiv tree (falling back to brew), checks the prebuilt MaterialX tree, and runs the engine, render, settings, texture, material, world, AOV, and live checks |

Entry points:

```sh
tools/fork/build_blender.sh --no-update
build_darwin/bin/Blender.app/Contents/MacOS/Blender \
    --factory-startup --background \
    --python tools/fork/check_teto_cpp_render.py

build_darwin/bin/Blender.app/Contents/MacOS/Blender \
    --factory-startup --background \
    --python tools/fork/check_teto_cpp_settings.py

build_darwin/bin/Blender.app/Contents/MacOS/Blender \
    --factory-startup --background \
    --python tools/fork/check_teto_cpp_textures.py

build_darwin/bin/Blender.app/Contents/MacOS/Blender \
    --factory-startup --background \
    --python tools/fork/check_teto_cpp_materials.py

build_darwin/bin/Blender.app/Contents/MacOS/Blender \
    --factory-startup --background \
    --python tools/fork/check_teto_cpp_world.py

build_darwin/bin/Blender.app/Contents/MacOS/Blender \
    --factory-startup --background \
    --python tools/fork/check_teto_cpp_aovs.py

build_darwin/bin/Blender.app/Contents/MacOS/Blender \
    --factory-startup \
    --python tools/fork/check_teto_cpp_live.py

build_darwin/bin/Blender.app/Contents/MacOS/Blender \
    --factory-startup \
    --python tools/fork/check_teto_cycles_live.py

build_darwin/bin/Blender.app/Contents/MacOS/Blender \
    --factory-startup --app-template LayerDev \
    --python tools/fork/check_teto_render_tab.py
```

The render check asserts that setting `scene.render.engine` to
`TETO_PATHTRACER_CPP` renders a non-empty PNG. The settings check sets every
bound value to a non-default value, renders through the CPU oracle, and checks
that the Render Properties panel polls for both engine ids. The texture check
renders a mapped checker, roughness channel, and normal map through the CPU
oracle by default; `TETOPATH_TEXTURE_CPU=0` repeats it on the Metal transport.
The engine prints the effective settings (including the sample budget) before
rendering, so a harness can see what actually ran. `TETOPATH_SPP` remains a
harness override; otherwise `scene.teto_pathtracer.spp` is the sample budget.
The materials check renders a Teto node linked to the active output (with a
decoy Principled BSDF) and an orphan Teto node in a tree without a Principled
BSDF; both must show the node's red albedo and green emission rather than the
material's blue diffuse fallback. The world check writes an RGBE environment
map from a generated byte image, renders through the CPU oracle, and verifies
the re-projected mean matches the source. The AOV check saves a multilayer EXR
and requires the combined, normal, depth, material-index, and diffuse-color
channels. The native live check runs in UI mode, waits for the accumulated
target (`8/8 spp`), asserts `live_accumulated` matches, and restarts the
unchanged scene to prove the retained film resumes without resetting. The
Cycles live check requires the ladder to reach `8/8 spp`, then edits the scene
and checks that refinement restarts. The live camera check converges a frame,
moves the scene camera, and requires the session to publish a new rendered
frame. The LayerDev render-tab check drives the Render workspace itself: menus,
tabbed settings, both live engines (including the Cycles popover and native
switch), the live-render/camera-view/node layout, camera/material/node
operators, properties contexts, and Save Frame.

## 3. Scene contract

The C++ bridge must agree with the Python bridge on the scene document
(`docs/design/00-format.md`), because the renderer consumes one format:

| Source | Translation |
|---|---|
| Evaluated mesh | `mesh->vert_positions()`, `mesh->corner_tris()`, active UV map on the corner domain |
| Negative object determinant | Triangle winding is reversed so mirrored objects keep front faces |
| Material slots | One `MeshRef` per `material_index`; `materialId` names the `Material` item and a `MeshRef.material` link points at it |
| Teto material | The `TETO_PN_Material` linked to the active material output (or an orphan node when the tree has no Principled BSDF) → one `Material` with `model`, `albedo`, `roughness`, `specular`, `ior`, `transmission`, `transmissionColor`, `emissionColor`, and `emissionWeight`; a linked input keeps its socket default and is reported |
| Image textures | An `Image Texture` linked to a material socket → one `TexImage` linked to the material's `albedo`/`roughness`/`normal`; pixels are written to a PPM in the export directory, `colorSpace` is `sRGB` for byte buffers in an sRGB space and `Linear` otherwise |
| Texture channel | `Base Color` uses RGB; `Roughness` uses the image's selected `Separate Color` channel, or red for a direct image; `Normal` requires a `Normal Map` node and becomes `normalScale` |
| Texture mapping | `Mapping` scale/offset/rotation are copied onto the `TexImage`; wrap is `Repeat` only for `TEX_REPEAT`, otherwise `Clamp` |
| UVs | Written as `vt` with per-corner indices, so seams survive |
| Smooth shading | `MeshRef.smoothShading` is true when any face is not `sharp_face` |
| Camera | `KernelSettings.camera` names one `Camera` item; position/target/up, vertical FOV, film width, focal length, projection, shifts, DOF |
| Sun | First sun is `SunLight`, additional suns are `DirectionalLight` |
| Point/spot | `PointLight`/`SpotLight`; power divided by `4*pi` for radiant intensity |
| Area | `AreaLight`; `energy / (pi * area)` for radiance, half extents in `sizeX`/`sizeY` |
| World | One `SkyLight` with `skyColor`, `groundColor`, and `intensity` |

The mesh and texture files live in a per-render directory under
`BKE_tempdir_session()`. `TetopathSceneExport` owns that directory and removes
it in its destructor, so the scene and its payloads share one lifetime.
`scene.teto_pathtracer.keep_temp` suppresses that removal and prints the
retained path. The struct is deliberately neither copyable nor movable because
`Scene::by_id` points into the item vector; `rebuild_index()` runs once, after
the last item is added.

## 4. Deliberate limits

These are reported by name in the bridge notes, not approximated silently:

- **Only image nodes reach the renderer.** Base color, roughness, and normal
  maps translate when an `Image Texture` (optionally through `Separate Color`
  or `Normal Map`) drives the socket; any other node graph falls back to the
  socket default and is reported.
- **Metallic and emissive maps are not representable.** The material contract
  has one metalness value and a constant emission channel; linked maps are
  reported and the constant socket value is used.
- **UDIM/tiled images are dropped** with a note; only a single image buffer is
  exported. Animated sequences are sampled at their first frame and reported.
- **Texture coordinates are UV-only.** Object, generated, and normal/window
  coordinates are sampled with UV set 0 and reported.
- **Teto node inputs are constants.** `TETO_PN_Material` maps its model and
  socket defaults to one `Material` item. A linked Albedo, Roughness,
  Specular, IOR, Transmission, Transmission Color, or Emission input keeps the
  socket default and is reported; the node has no normal input. The Principled
  path remains authoritative for image textures.
- **Alpha is opaque.** Blender alpha below 1 is reported and ignored.
- **No panorama.** A panoramic camera is rendered as perspective and reported.
- **Disk/ellipse area lights** are rendered as rectangles and reported.
- **Environment/sky textures** are reduced to the Background color and
  reported. Sky textures are not evaluated.
- **Non-mesh geometry** that does not evaluate to a mesh is skipped with a
  note. Evaluated curves, surfaces, text, and metaballs that produce a mesh
  already follow the normal mesh path.
- **No viewport draw.** `draw`, `view_update`, and `view_draw` are null; this
  engine is for final/progressive renders, not the 3D viewport. Material
  Preview uses EEVEE through `RE_USE_EEVEE_VIEWPORT`, and Rendered shading
  falls back to Workbench.
- **Live refinement is a budget ladder, not an accumulating render.** Each
  Teto frame is a complete render at the current budget (`live_spp` for the
  native engine, `effective_spp` for the Python engine); samples do not
  accumulate across frames. The final frame equals a normal render at `spp`,
  and intermediate frames are replaced. The CPU oracle still publishes one
  frame per job, so only the Metal transport also shows passes inside a job.
- **The CPU oracle publishes one frame.** `use_cpu` runs
  `tetopath::render_core`, which has no progressive callback, so the image
  appears when the render finishes.
- **One view layer and the Combined pass.** AOV registration is limited to the
  Combined RGBA pass.

## 5. Verification

Built and checked on 2026-11-01 with macOS arm64, Blender 5.2.3, Metal:

| Check | Evidence |
|---|---|
| Engine builds | `ninja -C ../build_darwin bf_render` reports no work after the initial build; the full link succeeds |
| Engine registered | `scene.render.engine = "TETO_PATHTRACER_CPP"` sticks and renders |
| Basic scene | `tools/fork/check_teto_cpp_render.py` writes a non-empty 64x64 PNG |
| Default startup scene | The factory cube/light/camera renders through the bridge |
| LayerDev startup file | The bundled `startup.blend` renders without a bridge error |
| Materials | A Principled BSDF with a base-color node graph, a metallic link, and a non-Normal-Map normal link prints the three expected limitation notes |
| Image textures | `check_teto_cpp_textures.py` renders a checker base color through `Mapping`, a green-channel roughness map, and a non-color normal map; it checks three PPM payloads, the replicated roughness channel, the flat normal, and red/green samples in the rendered image |
| Texture transport | The same check passes with `use_cpu=True` (software oracle) and `TETOPATH_TEXTURE_CPU=0` (Metal hardware sampling) |
| Unsupported texture paths | A generated image on base color, metallic/emission image links, and `Generated` coordinates print the expected notes and still render |
| Teto node | `check_teto_cpp_materials.py` renders a connected `TETO_PN_Material` beside a decoy Principled BSDF and an orphan node without a Principled tree; both show the node's red albedo and green emission instead of the blue diffuse fallback |
| Non-mesh geometry | A bevelled curve evaluates to a mesh and renders |
| Settings binding | `check_teto_cpp_settings.py` sets non-default spp/depth/adaptive/clamp/caustics/CPU values; the engine prints exactly those values and renders through the CPU oracle |
| Native Metal settings | A 32x32 scene with `caustics=True`, `caustic_photons=2048`, and `keep_temp=True` prints `caustics=on`, reports the completed sample count, and retains the export directory |
| Native live rendering | `check_teto_cpp_live.py` runs in UI mode, observes the accumulated target `8/8 spp` with `live_accumulated == 8`, and restarts the unchanged scene to prove the retained film resumes; `live_spp` and `live_cancel` are cleared on stop |
| Live camera follow | `check_teto_cpp_live_camera.py` converges `4/4 spp`, waits for the frame counter to settle, moves the scene camera, and requires a new completed frame |
| Live edit coalescing | `check_teto_cpp_live_edit.py` holds a modal camera drag for a second and asserts no render job starts during the drag and exactly one restart happens after release |
| Render Lab layout | `check_render_lab_default.py` reads the shipped startup: live render left, locked camera view right, node workstation below both, native engine |
| Render workspace layout | `check_teto_render_tab.py` asserts the same pane order in the LayerDev Render workspace before driving its controls |
| World HDRI | `check_teto_cpp_world.py` writes a 431-byte RGBE environment payload, renders through the CPU oracle, and matches the re-projected mean RGB |
| AOV passes | `check_teto_cpp_aovs.py` writes a multilayer EXR with 12 channels: Combined RGBA, Normal XYZ, Depth Z, Material Index X, and Diffuse Color RGB |
| Cycles live | `check_teto_cycles_live.py` drives the 4 → 8 ladder in the Render workspace, checks `8/8 spp`, then edits the scene and confirms refinement restarts and persistent data is restored on stop |
| Render tab | `check_teto_render_tab.py` walks the LayerDev Render workspace: layout, Render menu operators, tabbed settings, the live engine menu (only Teto and Cycles; Cycles switch, Cycles live-capable, native `teto.use_engine`), camera/material/node operators, properties contexts, and Save Frame |
| LayerDev template | Launching `--app-template LayerDev` reports `engine=TETO_PATHTRACER_CPP`, contains the `Render` and `Teto Path Tracer` workspaces, and emits no draw-context assertion |
| Viewport fallback | Material Preview renders through EEVEE (`RE_USE_EEVEE_VIEWPORT`); Rendered shading on a render-only internal engine uses Workbench instead of `BLI_assert_unreachable()` |
| Panel availability | `TETO_PT_render.poll()` returns true for both `TETO_PATHTRACER` and `TETO_PATHTRACER_CPP` |

`ninja install` (or `make ninja`, which runs it) is required after adding or
renaming Python add-on files: the runtime loads scripts from
`build_darwin/bin/Blender.app/Contents/Resources/5.2/scripts`, not from the
source tree. A stale install was the only failure found while verifying the
Teto-node note.

## 6. Next stages

Stage 5 landed 2026-11-01: the LayerDev template selects
`TETO_PATHTRACER_CPP`, the Render workspace drives live rendering for both the
native engine and Cycles, world HDRI export and AOV passes publish through the
native engine, and the accumulating session resumes an unchanged film. The
Python engine remains selectable as the reference implementation. The remaining
stage is:

| Stage | Scope | Why now |
|---|---|---|
| 6 | Viewport draw and live viewport integration | The Render workspace live path is complete; interactive 3D viewport rendering is the remaining gap |

The Python bridge stays the reference implementation; its `scene_export.py`
and the C++ bridge must agree on every channel they both write.

## 7. Decisions

| Topic | Decision | Why |
|---|---|---|
| Engine identity | A new `TETO_PATHTRACER_CPP` id, not a replacement for `TETO_PATHTRACER` | The Python engine stays selectable as the reference implementation while the native path is still missing viewport draw and AOVs |
| LayerDev template | The template selects `TETO_PATHTRACER_CPP`; the Python engine is still listed in the engine selector | One default avoids two backends drifting apart, but removing the reference would make bridge comparisons and fallback impossible |
| Legacy engine name | The native id is `TETO_PATHTRACER_CPP`, not `TETOPATH_CPP` or a renamed `TETO_PATHTRACER` | Keeps existing files, checks, and documentation unambiguous; opening an old file on the Python engine still works |
| Viewport fallback | The native engine sets `RE_USE_EEVEE_VIEWPORT`, and `draw_context.cc` falls back to Workbench for a render-only internal engine instead of asserting | Material Preview has a real preview path, Rendered mode cannot crash on an engine with no `view_draw`, and the assert stays meaningful only for impossible states |
| Mesh handoff | Temporary OBJ per mesh and material slot | Reuses the one mesh intake both backends already share; an in-memory intake is an optimization, not a correctness need |
| Build default | `WITH_TETOPATH=OFF`, with the fork script turning it on | A stock Blender checkout must not require OpenSubdiv, MaterialX, or the Metal shader build |
| Settings source | Stage 2 reads `scene.teto_pathtracer` through RNA before translation; `TETOPATH_SPP` stays a harness override only | One settings model for both engines, and a copied snapshot keeps a live edit from changing a frame halfway through |
| CPU switch | `use_cpu` selects `tetopath::render_core` instead of the Metal transport | Keeps the existing UI control meaningful and gives a deterministic comparison path; the one-frame publish is reported, not hidden |
| Caustics | `caustics` and `caustic_photons` map to `RenderOptions`; the final stats/console line prints the actual state | A requested map that the scene cannot run must say why, never render beauty-only while claiming caustics ran |
| Keep files | `keep_temp` suppresses temp-directory removal and prints the path | Same option name and effect as the Python engine; useful for inspecting the OBJ handoff |
| Live render | One session drives the native engine, the Python engine, and Cycles. The native engine retains one accumulating film across jobs and reads hidden `live_*` intent from the original scene; the Python engine and Cycles keep a 4 → target ladder | The native engine can accumulate, so resetting it per job would throw away converged samples. The external CLI and Cycles cannot accumulate across jobs, so a ladder keeps edits responsive. The hidden intent avoids an RNA update callback that would dirty the depsgraph watcher |
| Failure policy | Missing camera, mesh write failure, and publish failure stop the render with an error; feature gaps are notes | A render must not look complete when geometry or a material was dropped |
| Script install | `make ninja` (which installs) is the documented build command | The engine and add-on are loaded from the installed resource tree, so a link-only build tests stale scripts |
