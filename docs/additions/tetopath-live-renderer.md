# Porting tetopath: a live renderer through the scene camera

**Status:** In progress (M1 code done; M2 image, procedural, environment,
relief and material-constant slices landed 2026-12-02/03; GUI check running),
2026-12-03.
Decision gates 1–2 answered; gate 3 provisional.
**Related:** [custom-renderers-and-viewports.md](custom-renderers-and-viewports.md),
[rust-and-cpp17-interop.md](rust-and-cpp17-interop.md).

This note is a porting plan, not an accepted spec. It describes one concrete
way to bring tetopath into Operandi as an **opt-in live renderer that looks
through the scene's camera**, without replacing Cycles or rewriting tetopath
in Rust.

**Custom-edits hard fork, 2026-12-09:** this fork departs from the
"permanent optional second engine" decision below and does not aim to merge
with upstream. The plan to make tetopath the only renderer and remove Cycles
entirely is [tetopath-replaces-cycles.md](tetopath-replaces-cycles.md).
Until that plan's later phases land, the porting notes here still describe
the existing code.

## Plan of record (added 2026-12-02)

What is verified, what must be decided, and the immediate order of work.
This stays short; the detail is in the sections below.

**Verified against this repo (read-only check, 2026-12-02):**

- `preview_ui.rs:28` has the `PreviewRenderer` alias and `:172` `set_renderer`;
  `render_ui.rs` has the matching `Renderer` seam. Both are test seams, as §2 says.
- `preview_ui.rs:463` `preview_base_view()` prefers the Preview camera popup,
  then `.or_else(|| scene.render_camera())` at `:474` — the viewport fallback
  is real and §5.1's "do not fall back" rule is a deliberate departure.
- `preview_ui.rs:495` `preview_request()` builds the neutral `Request`.
- `operandi-cycles/src/lib.rs`: `RenderMesh :33`, `RenderShader :227`,
  `Settings :2030` / `studio :2328` / `with_scene_world :2367` /
  `with_only_scene_lights :2388`, `scene_camera_view :2417`,
  `camera_view :2424`, `scene_meshes_at :3013`. The shared-data refactor in
  §4 is possible exactly as described.
- `operandi-cycles/build.rs` is the build.rs pattern §8 copies.

**Decision gates (maintainer, 2026-12-02):**

1. **Licence (§8, §11.8): answered.** Keep Operandi's source GPL-3.0-or-later;
   document the combined distribution that contains tetopath as
   GPL-3.0-only (see `docs/DEPENDENCIES.md`). Do not promise "or later" for
   the tetopath part.
2. **Engine policy (§11.1): answered — permanent second engine.** Cycles
   stays the default and the physics reference; tetopath is an optional,
   feature-gated live-preview engine on macOS. `docs/RENDERING.md` records
   which engine owns which output.
3. **Material refusals (§11.2): answered.** The implementation reports every
   unsupported material input, light and environment in the Preview's
   Engine Capabilities panel and renders their constant part; it never
   silently flattens a node graph (built 2026-12-03).
4. **Source location (§8): the renderer is in-tree (updated 2026-12-10).**
   tetopath was its own Git repository at
   `/Volumes/build/devel/projects/tetopath` (GitLab remote), tagged
   `operandi-pin-2026-12-04`, and its working tree was synced into this
   repository. Since the hard fork
   ([tetopath-replaces-cycles.md](tetopath-replaces-cycles.md)) the renderer
   is this repository's own source: it lives in `renderer/tetopath`, which is
   the source of truth and is edited in place. `PROVENANCE.txt` records the
   last external checkout, commit and tag.
   `scripts/build-tetopath.sh` copies the tree to
   `development/tetopath/src`, builds it and installs into
   `development/tetopath/install`, leaving the source untouched.
   `OPERANDI_TETOPATH_SRC` selects another checkout instead (the maintainer's
   `development/tetopath/src` symlink does the same), and
   `scripts/sync-tetopath.sh` refreshes the tree from an external checkout
   when one is wanted. On macOS `scripts/bundle-dev.sh` turns the engine on
   when `renderer/tetopath` is present and builds it on the first run;
   otherwise `scripts/build-tetopath.sh` then `cargo build --features tetopath`.

**Immediate order of work:**

1. ~~Settle licence and engine policy (gates 1–2)~~ — **answered 2026-12-02**
   (see above).
2. ~~M0 spike only~~ — **done 2026-12-02, rewired 2026-12-04**: the build
   uses the in-tree tetopath source at `renderer/tetopath` (last refreshed
   from tag `operandi-pin-2026-12-04`); `scripts/build-tetopath.sh`
   builds `liboperandi_tetopath.dylib` (+ metallib and shader manifest) into
   `development/tetopath/install/`; `crates/operandi-tetopath` carries the
   `ot_*` ABI (`native/ot.h`, v1) and a `LiveSession` over it; the exit test
   (a 64×64 linear cube frame comes back through the CPU backend; 20×
   cancel/destroy stays clean) passes.
3. Behaviour-neutral shared-data refactor (§4) *after* the spike proves the
   boundary, so the refactor is covered by existing Cycles tests.
4. M1 camera contract (§5) — **in progress**: the `View` → Camera item
   translation is in `operandi-tetopath/src/scene.rs` (position/target/up,
   fov + focalLength + filmWidth in mm, shift halved, orthoWidth, clip,
   f-stop/blades), with unit tests and a rendered framing test on the
   tetopath side (silhouette within a few pixels of the `View`'s
   projection).
   The live state machine is in `operandi-tetopath/src/live.rs`: it hashes
   the scene without its camera item, uses that hash as the plan-retention
   key, and sends a camera-only edit to `start_camera` (ABI v2) or anything
   else to a full `start`. Frames and statuses from superseded generations
   are dropped by generation id. The Cycles half of the framing test is
   `camera_framing_tests.rs` in `operandi-cycles` (runs with `--features
   cycles`, including a film-shifted camera).
   Note for the mapping: tetopath's `CameraForm::vertical_fov` prefers
   `focalLength`+`filmWidth` over the `fov` channel, so setting `fov`
   alone is ignored whenever focal length is present — the adapter writes
   all three consistently.
   **Single-frame slice (2026-12-02):** `packet.rs` turns
   `RenderMesh` + `Settings` into the `.mrx` scene (world-space OBJ
   payloads, constant Principled materials, sun/point/spot/area lights, a
   sampled SkyLight, KernelSettings) and reports what it cannot represent;
   `preview.rs` renders one finished frame through `LiveSession` and returns
   linear RGBA. The Preview's Engine popup selects Cycles or tetopath, and
   tetopath mode refuses the viewport-camera fallback (§5.1).
   **Progressive frames (2026-12-02):** `preview.rs::render_preview_live`
   applies the packet to `live::Preview` and publishes each newly resolved
   linear film to the Preview (a full-extent `Message::Frame`, not a Coarse
   pass); pause/resume/finish/cancel and generation guards come from the
   shared `RenderControl` and `live::Preview`. Tetopath's supervisor leaves a
   served snapshot marked "ready", so a later poll returns the original film
   forever; `crates/operandi-tetopath/native/consume_snapshot.py` patches a
   *build copy* of `supervisor.cpp` (the checkout stays pristine) to
   consume it, and `scripts/build-tetopath.sh` compiles that copy. Verified
   on Metal (several frames at 256²/512 spp, opt-in ignored test); tetopath's
   CPU oracle is one-shot and can only deliver its final film. Each app-level
   restart still opens a fresh native session, so a document camera edit
   re-renders rather than reusing the previous plan (the camera/scene
   classification itself is covered by `live.rs` tests); keeping one session
   across jobs is a later step. Richer textures (the plain image slice is
   in), light calibration and the capability panel are in; AOV delivery is
   in (ABI v4, below), and Render Outputs are mapped to it and saved (Q2,
   2026-12-05).
5. M2/M3/M4 only from real use, in that order.

Nothing here changes the default build: the feature stays off on all
platforms until M4, and Cycles remains the reference.

## 1. Goal

Add a renderer choice to the Preview window (and later the Render window):

- **Cycles** stays the default and the physics reference.
- **tetopath** is a macOS-only, feature-gated alternative that:
  - renders the current scene through the **scene render camera**, or a
    camera item chosen in the Preview's Camera popup;
  - refines progressively while the user works;
  - restarts from the new camera or scene when either changes;
  - supports pause, resume, finish and cancel;
  - reports scene features it cannot represent instead of silently dropping
    them.

The first milestone is **live preview**, not final output. Final stills,
AOV files and post-stack parity come later.

## 2. Bottom line

Use tetopath as a **native C++ library behind a small versioned C ABI**, the
same shape as `operandi-cycles`:

```
Operandi app (Rust)
  Preview window
    -> scene camera View + render settings
    -> operandi-tetopath (Rust adapter)
         -> ot_* C ABI
              -> liboperandi_tetopath.dylib (tetopath core)
    <- progressive frames / status / result callbacks
```

Do **not**:

- rewrite tetopath's Metal kernels in WGSL;
- port its AppKit shell, node editor, image viewer or `.mrx` authoring UI;
- make tetopath's scene format the user-facing scene format;
- replace Cycles;
- link the two renderers into one "best of both" pipeline.

The existing C++/Rust pattern is already proven by `operandi-cycles`; see
[rust-and-cpp17-interop.md](rust-and-cpp17-interop.md). The missing piece is a
renderer *choice* in the app: today the only swap points are the test seams
`PreviewRenderer` and `Renderer` ([preview_ui.rs](../../crates/operandi-app/src/preview_ui.rs),
[render_ui.rs](../../crates/operandi-app/src/render_ui.rs)).

## 3. What already exists, and what is missing

### Operandi side

The Preview already does the hard camera work:

- `preview_base_view()` picks the camera in this order: the Preview's Camera
  popup, then `scene.render_camera()`, then the viewport camera as a fallback
  ([preview_ui.rs](../../crates/operandi-app/src/preview_ui.rs)).
- `operandi_cycles::camera_view(scene, id, aspect)` and
  `scene_camera_view(scene, aspect)` turn a camera item into a `View` with
  position, basis, half-height tangent, film shift, clip and DOF
  ([lib.rs](../../crates/operandi-cycles/src/lib.rs)).
- `preview_request()` builds a `Request` with width, height, `View`, samples,
  threshold, denoise, light paths and a `scene_serial`.

The render packet is also already neutral enough:

- `scene_meshes_at(scene, render_level)` produces `RenderMesh` values:
  positions, triangles, smooth flags, UVs, normals, transform, per-surface
  `RenderShader`, light sets and names.
- `Settings::studio(...).with_only_scene_lights(scene).with_scene_world(scene)`
  adds the camera-like `View`, lights, world/environment, rays, samples,
  denoise, adaptive threshold and region.

What was missing was an engine switch and a second implementation of the
`Renderer` / `PreviewRenderer` path. The 2026-12-09 hard fork supplied both:
the Preview is tetopath-only (Phase 1) and the Render window's `Renderer` is
`operandi_tetopath::still::render_still` (Phase 2).

### tetopath side

tetopath already exposes a live supervisor rather than only a CLI:

- `RenderSupervisor::start(scene, config)`, `restart()`,
  `start_camera(config)`, `pause()`, `resume()`, `request_stop()`, `stop()`,
  `snapshot_film(...)` ([supervisor.h](../../development/tetopath/src/include/tetopath/supervisor.h)).
- `SupervisorConfig` carries resolution, spp, film scale, backend, AOV mask,
  publish interval, minimum display samples, plan-retention keys and a
  transient camera override.
- `FrameFn` publishes display RGB bytes; `StatusFn` publishes state;
  `ResultFn` returns the final linear frame and AOV buffers.
- `Scene` is a JSON `.mrx` document of typed items and links. Camera items
  carry `position`, `target`, `up`, `projection`, `fov`, `focalLength`,
  `filmWidth`, `lensShiftX/Y`, `fStop`, `focusDistance`, clip and aperture
  channels, plus the lens shape (aperture aspect/roundedness/edge, central
  obstruction, optical vignette, pixel aspect, perspective correction and
  the Seidel set). `MeshRef` points at OBJ/glTF/LXO payloads. Materials, lights,
  `KernelSettings` and the post stack are ordinary items
  ([scene.h](../../development/tetopath/src/include/tetopath/scene.h)).

That is enough to drive a live preview. The port is mostly a scene adapter
and a state machine, not a renderer rewrite.

## 4. Why this boundary

Use **`RenderMesh` + `Settings`**, not `operandi_core::Scene`, as the input to
the tetopath adapter.

Why:

- It is already the boundary Cycles uses. Both renderers see the same meshes,
  camera, lights and compiled surface description, so differences are renderer
  differences, not scene-walk differences.
- It avoids putting editor internals (undo, selection, item tree) behind a C
  ABI.
- `scene_meshes_at` and the `Settings` builders are pure Rust and do not need
  the native Cycles library, so the tetopath feature can be built without
  Cycles.

Recommended small refactor before phase 1: move `RenderMesh`, `RenderShader`,
`Settings`, `scene_meshes_at` and the light/world builders into a shared
`operandi-render` crate (or rename the data module inside `operandi-cycles`).
Otherwise `operandi-tetopath` depends on `operandi-cycles` only for types,
which is confusing but works. The refactor should be behaviour-neutral and
covered by the existing Cycles tests.

Do not pass `operandi_core::Scene` into C++. That would duplicate Operandi's
item model across the FFI and freeze editor types into an ABI.

## 5. The live scene-camera contract

This is the part that must be exact, because the user will judge the port by
whether the picture matches the scene camera.

### 5.1 Which camera

For the tetopath path:

1. If the Preview's Camera popup names a camera item, use it.
2. Otherwise use `scene.render_camera()`.
3. If the scene has no camera, **do not fall back to the viewport camera**.
   Show "tetopath live preview needs a scene camera" and keep the last frame.
   The viewport fallback is a Cycles convenience, not a scene-camera render.

The camera's render size (`camera_render_size`) or the Render item's frame
gives the aspect. The preview area gives the pixel size while preserving that
aspect, exactly as `preview_request()` does today.

### 5.2 View → tetopath Camera item

| Operandi `View` | tetopath Camera channel | Note |
|---|---|---|
| `position` | `position` | world metres |
| `position + forward` | `target` | tetopath derives its basis from position/target/up |
| `up` | `up` | hint; tetopath rejects a parallel hint |
| `orthographic` | `projection` | `Perspective` / `Orthographic` |
| `half_height_tan` | `fov` | `2 * atan(half_height_tan)` in degrees; do not also set `focalLength` for v1 |
| `orthographic` half-height | `orthoWidth` | `2 * half_height * aspect` |
| `shift` | `lensShiftX`, `lensShiftY` | same half-width/half-height convention |
| `clip` | `nearClipDepth`, `farClipDepth` | 0 means disabled |
| `dof.aperture_radius` | `fStop` | derive from focal length and radius, or extend the adapter |
| `dof.focus_distance` | `focusDistance` | metres |
| `dof.blades`, `blades_rotation` | `apertureBlades`, `apertureRotation` | the camera item's aperture aspect/roundedness/edge and central obstruction ride with them (2026-12-04) |
| `panorama` | — | unsupported; report and refuse that camera for v1 |

Cycle-through checks: a cube at the camera target, a ground plane, and a
film-shifted camera. The cube's silhouette and the horizon must land on the
same pixels in Cycles and tetopath within a small tolerance. This is the
cheapest way to catch a right/up/forward or film-fit mistake.

### 5.3 Live update rules

The app already debounces Preview restarts (about 120 ms settle, 200 ms scene
check). Keep that.

- **Camera-only edit** (camera item transform, focal length, shift, DOF):
  call tetopath's `start_camera(config)` equivalent. tetopath reuses the
  retained scene and plan, resets the accumulator, and renders from the new
  camera. This is the live-orbit path.
- **Any other scene edit** (mesh, material, light, render settings): call
  `start(scene, config)` with a new scene. Use a plan-retention key derived
  from the scene hash so tetopath can reuse GPU buffers it still recognises.
- **Resolution/aspect change**: restart the film. Do not try to reuse an
  accumulator of a different extent.
- **Pause / Resume**: map directly. A paused generation keeps its film.
- **Finish**: `request_stop()`; keep the accumulated film and publish the
  terminal frame.
- **Cancel / window close / newer edit**: `stop()` and discard the
  generation. Callbacks from an older generation must be dropped by the
  adapter (compare a generation id), not applied to the new preview.
- **Preview navigation**: for v1, disable orbit/pan/zoom in tetopath mode so
  the picture is always the scene camera. In v2, map navigation to tetopath's
  transient `CameraOverride` (pose + target + up + fov, no document edit),
  and keep "apply view to camera" as an explicit Operandi command.

### 5.4 Progressive delivery

The Preview window wants linear RGBA floats (`Image::rgba`, top row first).
tetopath's `FrameFn` returns display-referred RGB bytes after its host post
stack. Do not feed those bytes into a linear image path.

**Decision (2026-12-02):** the recommended option — per-publish linear
snapshot, RGB → RGBA with alpha 1, Operandi owns exposure/display, tetopath's
post stack off. `render_preview_live` polls `ot_snapshot_film` at the publish
cadence and throttles what reaches the UI; the native supervisor's "ready"
flag is consumed by the Operandi patch described in the plan of record, so
each poll gets the next film rather than the first one again. The display-byte
option was not taken: it would make the two engines differ for reasons that
have nothing to do with the renderer.

- **Alternative not taken:** show tetopath's post-processed display bytes
  directly in an egui texture, bypassing Operandi's viewer transform — the
  two engines would then differ for reasons unrelated to the renderer.

The final result uses `ResultFn` (linear + AOVs). The ABI delivers them as
one `OtAov` callback per requested pass after the film (ABI v4,
2026-12-05). Map tetopath AOVs to Operandi `Pass` values (`beauty`,
`normal`, `depth`, `material`, `albedo`, `noise`) and drop the rest until
Operandi has an output for them. Report the drop. The Rust adapter exposes
each plane as `Message::Aov`. The Preview maps Render Outputs to the mask
and saves the supported planes beside its picture (Q2, 2026-12-05); the
passes tetopath cannot produce are named in the packet report.

## 6. Translation table

| Operandi | tetopath | Notes |
|---|---|---|
| `RenderMesh.positions/triangles` | `MeshRef` + sidecar OBJ/glTF | One `MeshRef` per `RenderMesh`; a `MeshRef` may be split per surface already. |
| `RenderMesh.transform` | `position/rotation/scale` or a `Transform` item | Prefer passing world-space vertices for v1; it removes a whole class of transform bugs. |
| `RenderMesh.smooth` | `smoothShading` | Per-triangle flat/smooth cannot be expressed exactly; split the mesh or report. |
| `RenderMesh.uvs` | OBJ `vt` / glTF `TEXCOORD_0` | Keep seams; do not weld. |
| `RenderMesh.normals` | supplied normals if the payload supports them | If not, let tetopath bake and report the difference. |
| `RenderMesh.shader` | `Material` + texture nodes | See §6.1. |
| `Settings.view` | Camera item | See §5.2. |
| `Settings.lights` | `PointLight` / `SpotLight` / `DirectionalLight` / `AreaLight` / `SunLight` | See §6.2. |
| `Settings.world` | `Environment` / `SkyLight` / HDRI | `EnvironmentLayer` is additive; tetopath's sky is not. Report when more than one layer is active. |
| `Settings.samples/adaptive_threshold` | `KernelSettings` | |
| `Settings.denoise` | post denoise item (M3) | Done: the packet emits one `Denoise` layer with the requested method (`metalfx`, `oidn`, `atrous`, or `auto`), `auto`/`oidn` use OIDN when built and the bilateral floor otherwise, and `OtStatus.denoise` names what ran (fallbacks included) in the Preview's status bar. The bridge requests the post stack's linear film, so every method reaches the picture. |
| `Settings.rays` | `KernelSettings` depth/clamp | |
| `Settings.region` | unsupported in v1 | Report and render full frame. |
| `SceneLight.ies` | unsupported | Report. |
| `SceneLight` portal shape | unsupported | Report. |
| light groups | group name carried; group AOVs unsupported | A light's `lpe_label` reaches the `group` channel (a Light Group item matches it); per-group render passes are reported (Q4, 2026-12-05). |
| light linking | object-name include/exclude | A light's receiver-set mask becomes the shorter `include`/`exclude` list of `meshN`/`sdfN` names; tetopath's Metal transport refuses linked lights, so that packet renders on the CPU (Q5, 2026-12-05). Per-object Receive Shadows is reported. |
| `RenderShader.node_graph` (Cycles node graph) | `OslShader`/node items if a mapping exists | Unsupported in v1; report and refuse the surface (or fall back to its constant inputs). |
| instancing, replicators, volumes, curves, USD/VRM extras | not in `RenderMesh` | They either become meshes upstream or are unsupported; keep the existing `scene_meshes_at` filtering. |

### 6.1 Materials

tetopath's `PlanMaterial` already has the important physical inputs:
`albedo`, `roughness`, `specular`, `ior`, `transmission`,
`transmission_color/depth`, `dispersion`, `sheen`, `coat`, `metalness`,
`emission`, `opacity`, bump/normal, displacement and round edges
([material.h](../../development/tetopath/src/include/tetopath/material.h)).

Phase 1 can therefore render the constant part of a Cycles principled surface
without a node graph:

- `RenderShader.inputs` → the matching `Material` channels;
- image colour/alpha ops → tetopath image texture nodes;
- simple `MIX`, `CHANNEL`, `GAMMA`, `UV`, `TILE`, `INSIDE`, `RAMP` and the
  supported procedural noise ops → tetopath texture nodes;
- anything else (occlusion, arbitrary node graphs, probes, geometry nodes,
  attribute reads, volume beams) → capability report and a loud refusal.

A Cycles `RenderShader` op is not a promise that tetopath has an equivalent.
The adapter must return a structured report per surface, and the Preview must
show a small "unsupported material" badge with the reason. Operandi's rule is
no silent approximation; this is where that rule will be tested.

**M2 image slice (landed 2026-12-02).** A plain image on Base Color or
Roughness becomes one `TexImage` item linked into that channel. The mesh
UVs, or a UV Map node's scale and rotation, set the lookup; a Tiling node
whose two axes agree sets Repeat/Clamp; the image's raw flag chooses sRGB or
Linear decode; PNG, JPEG, TGA, PPM and HDR pass through. tetopath flips V on
OBJ intake, so the UV transform is converted to its top-left frame (negated
turn plus an offset) and the picture lines up with Cycles. The file path is
used as authored (tetopath checks it, then the packet folder). Everything
else — an alpha lookup, an image layer below full opacity or behind a mask,
mix/gamma/ramp chains, generated or object coordinates, mixed tiling, EXR —
keeps the channel's constant and adds one report line naming the input and
the reason. An image on any other Principled
input is reported the same way; tetopath has no link port there, and a
non-bilinear filter is stated because tetopath always filters bilinearly. The
CPU oracle test renders a four-quadrant PPM on a quad and checks every
quadrant, so the item, link, orientation and V conversion are exercised by
the real planner. Specular is different: Operandi's Specular Ior Level is a
0..1 amount while tetopath's `specular` is dielectric F0, so a constant is
converted with `specular_reflectance` (0.5 → 0.04) and a texture on that
input is reported rather than linked (tetopath's texture links cannot remap
an amount).

**M2 procedural slice (landed 2026-12-02).** A Checker or Noise procedural
layer on Base Color or Roughness becomes one `TexChecker` or
`TexNoise` item linked into that channel, the same way an image does. The
layer's `MIX(pattern, zone1, zone2)` with constant zones maps, and the Solid
locator's world→locator matrix is read as tetopath's scale → rotate (XYZ) →
offset channels. Checker: a Transition Width of 0 is required (tetopath's
checker is hard-edged); a Square checker must use the locator's Z axis and
must not be rotated off it (its ignored axis is pinned inside one cell), while
a Cube checker takes any axis; tetopath's parity is three-dimensional, so its
even cells take `colorA` (Operandi's zone 2) and its odd cells `colorB` (zone
1); Operandi halves each coordinate before taking parity, so the locator's
scale and offset are both doubled. Noise: Fractal and Simple draw through tetopath's fitted
Value family with the same scale, octaves (1–8), lacunarity and gain, but the
field is tetopath's own, not Cycles' pattern, and the report states that.
Turbulence, Smooth Tops, Flow, a Bias/Gain other than 50 %, zones driven by
nodes, a projection that is not a Solid locator, a non-uniform Size combined
with a rotation (or a mirror), and a procedural blended at less than full
opacity are each reported and the channel keeps its constant. CPU-oracle
tests render a checker quad (every quadrant's cell and zone colour) and a
noise quad (a varying field, with the report naming tetopath's own noise), so
the two items and links are exercised by the real planner too.

**M2 environment slice (landed 2026-12-03, gradients completed 2026-12-21).**
Every environment layer becomes one `SkyLight` item in Cycles' order, with an
`aspects` mask taken from the layer's camera, indirect, reflection and
refraction visibility. tetopath flattens its stack per aspect (the first layer
claiming a ray kind wins), which is exactly Cycles' "first visible layer" rule,
so a hidden layer claims nothing and the next one shows. A single full-opacity
equirectangular image layer becomes tetopath's HDRI slot: the file path, the
layer's Intensity, and a yaw converted from the image frame (tetopath's
equirectangular u starts 90° round from Operandi's, and it turns the lookup the
other way). A Constant or 2 Color Gradient maps exactly onto tetopath's
two-lobe sky. 4 Color Gradient, Overcast and Physically-based Daylight are
sent through the same exact gradient channels: `SkyLight` carries
`zenithColor`, `skyColor`, `groundColor`, `nadirColor`, `skyExponent` and
`groundExponent`; tetopath evaluates each hemisphere's
`lerp(pole, horizon, (1 - |y|)^exponent)` on CPU and Metal, including the hard
horizon when sky and ground differ. Overcast's curve is that gradient with
exponent 1, horizon sky `zenith / 3` and a flat nadir below; Physically-based
Daylight without a Sun Light uses its four colours and exponents exactly, and
with a Sun Light draws the same gradient while the report names the missing
scattering sky and sun disc. Material Invert/Opacity, Intensity and Constant
layers with linear mixes (Blend, Add, Multiply, Screen) fold into the four
corner colours transform-invariantly; non-linear constant mixes (Difference,
Darken, Lighten, Overlay) are exact at the corners and reported between them
on every gradient type. The `EnvRecord`/`GEnvRecord` layout grew 112 → 144 B
(contract version 24) with the zenith/nadir lanes, and the environment CDF
sits after the four records. tetopath's horizon channel is deliberately not
used. Light probes, a stack with more than one texture, a blended or inverted
image, an unreadable format and a tilted image frame are reported and fall
back to the gradient. An empty world still writes one black item claiming
every aspect, because with no `SkyLight` tetopath falls back to its engine
sky. World Lights Diffuse off clears the indirect bit from every layer, the
same rays Cycles hides the world from (`world_hidden_from_diffuse`); an aspect
no layer claims is black. CPU-oracle tests render an equirectangular image
along +X and −X (red and blue halves, proving the yaw and the V frame) and a
2 Color Gradient above and below the horizon; `environment_stack_smoke`
checks a 4 Color Gradient's poles, heights, hard horizon and CDF, and
`gpu_parity` checks the same 4 Color Gradient on Metal.

**M2 surface relief slice (landed 2026-12-03).** A Bump layer's height map
becomes a `TexImage` linked into tetopath's `bump` channel, with the folded
Bump Amplitude written to `bumpHeight` (Operandi's folded height is
`height × amplitude` in scene units, which is exactly tetopath's
`bumpHeight × texture`). The shader tree wraps a scalar channel in `LUMA`, so
the adapter looks through that node; the image is raw, so it stays linear.
A Normal layer's tangent-space colour becomes a `TexImage` linked into
`normal` with `normalScale` 1. A clear coat follows the base relief by
Clearcoat Bump: the same texture is linked into `coatingBump`/`coatingNormal`
with the scaled height/scale, which is what Cycles' coat does. A procedural
height, a stacked or blended layer, a constant normal, a non-UV projection
and any other node chain are reported and the surface keeps its flat normal.
tetopath samples the bump
height's red channel while Cycles uses its brightness, so a greyscale height
map is exact and a colour one is not. CPU-oracle tests render a ramp bump and
a tilted normal map and compare them with the flat quad.

**M2 material-constant slice (landed 2026-12-03).** The remaining Principled
constants with an exact tetopath channel are written 1:1: Coat IOR (default
1.5 on both sides; outside tetopath's 1..4 it clamps and is reported), Sheen
Tint as `sheenColor` (a colour on both sides) and OpenPBR dispersion as Abbe
mode with the same Abbe number and scale (Cycles' two Principled dispersion
sockets are OpenPBR's own inputs, OPM-Q02). A non-white Coat Tint is reported
because tetopath's coat stays clear. Diffuse Roughness is applied (2026-12-07):
a non-zero value selects tetopath's `OrenNayar` model and its own
`diffuseRoughness` channel carries the magnitude, so the glossy roughness is
untouched. Packet tests cover each channel and the Render item's per-lobe ray
depths and Maximum Radiance.

**M2 displacement slice (landed 2026-12-04).** A Checker or Noise layer on
Displacement becomes a `TexChecker`/`TexNoise` linked into tetopath's
`displacement` channel, with `displacementAmount` set to the material's
Displacement Distance and `displacementZero` 0. Operandi's folded height
(an image's Low/High remap, or a procedural's zone blend) is clamped to ±1
and scaled by the Displacement Distance; the adapter writes each zone's
folded height as a grey colour (tetopath's bake reads red), so
`(height − zero) × amount` gives the same picture. A zone outside
−1..1 would need a clamp at every sample of tetopath's bake, so it is
reported and the mesh stays flat. An image height, a stacked or blended
layer, a constant and a node chain are reported too: tetopath loads plan
images after dicing the mesh. Packet tests cover the channels and link, the
clamp refusal, the image note and an undisplaced material. **This completes
M2.**

**M2 image-displacement and specular-texture slice (landed 2026-12-13).**
A plain image height on Displacement (through `LUMA`, no Low/High remap)
now bakes in tetopath at plan time: the plan loads the displacement image
into its image table before the bake (deduped by authored path on the full
load, which now includes the displacement texture), and the packet writes
the image as a linear `TexImage` on `displacement` with the Displacement
Distance as the amount. tetopath reads the image's red channel where the
tree reads brightness, so a greyscale height map is exact and the report
states the reading; a remapped, gamma'd or layered image height is refused
with its reason. The same slice folds a Checker/Noise amount on Specular
Ior Level zone by zone through `specular_reflectance` and links it into
tetopath's `specular` channel (a noise blending amounts over 50 %
interpolates in F0, stated in the report); an image there still keeps the
constant F0. Packet tests cover both channels and links; tetopath's
`material_smoke` covers the image bake (image in the plan table, vertices
moved against an undisplaced control).

**M2 light slice (landed 2026-12-03).** Lights are written in the physical
quantity tetopath samples, so a scene lights the same way in both engines:
point and spot `strength / 4π` (radiant intensity), area
`strength / (area · π)` (radiance) with the size halved to tetopath's
half-extents, and the sun 1:1 (irradiance). A CPU-oracle test renders a white
Lambert plane under one π W/sr point light and reads the analytic 0.5.

**M2 SDF slice (landed 2026-12-03).** A Mandelbulb `SdfItem` becomes one
`OslSdf` item (tetopath program 0) with the `PlanSdf` channels. Its item
transform maps to `center` and a uniform `scale`, with the march bounds
scaled around the centre; a rotation or a non-uniform scale cannot be
represented by the isotropic field and is reported instead of drawing a
different shape. The material is the scene's clay `Material` for now (there
is no per-SDF material tag). Packet tests cover the item and its material
link, a transform that cannot be placed, and an out-of-range row. Cycles
ignores the SDF list, so the capability panel names each SDF item under
Cycles; tetopath's supported list gains it. Breathing it with keyed `power`
and item scale is the next slice.

**Later (2026-12-04/05).** The clay-only/material-tag limits above are
superseded by Phase F: each SDF carries a material tag, and the packet emits
one shared `Material` per tag with the tag's shader-tree surface. Programs
1–10 followed through the same `OslSdf` item, and breathing landed with
keyed `power`/scale restarting the Preview (Phase C).

**M2 capability panel (landed 2026-12-03).** The Preview's ⚠ badge shows the
number of unsupported features and opens an Engine Capabilities window: this
scene's translation report (every distinct reason, not just the first), what
tetopath draws today, and its standing limits. A scene with nothing to report
says so.

### 6.2 Lights

Map the shapes that both renderers share:

- `LightShape::Sun` → `SunLight` / `DirectionalLight` with angle;
- `LightShape::Point` → `PointLight` with radius;
- `LightShape::Spot` → `SpotLight` with cone and blend;
- `LightShape::Area` → `AreaLight` with width/height and ellipse;
- `LightShape::Portal` → unsupported in v1 (report).

Strength is already colour × power × (1 − dissolve). tetopath's intensity is
the physical quantity it samples, not Cycles' total power, so `light_item`
converts: point/spot `/ 4π` (radiant intensity), area `/(π · area)`
(radiance, with `sizeX/sizeY` written as half-extents because that is what
`PlanLight` means), and the sun 1:1 (irradiance). `light_power` in
`operandi-cycles` is the reference for the Cycles side, and a CPU-oracle test
(a white Lambert plane under one known point light) pins the result.

## 7. C ABI sketch

Keep the ABI tiny and versioned, like `operandi_cycles.h`. No STL types cross
the boundary; catch exceptions inside C++.

```c
#define OT_ABI_VERSION 1

typedef struct OtHandle OtHandle;

typedef struct OtConfig {
  int width, height;
  int spp;
  int film_scale;
  unsigned aov_mask;
  int publish_interval_ms;
  int min_display_samples;
  int backend;              /* 0 = Metal, 1 = CPU oracle */
  int start_paused;
  const char* label;
} OtConfig;

typedef struct OtStatus {
  int state;                /* idle, rendering, paused, done, failed */
  unsigned generation;
  int pass, passes;
  const char* backend;
  const char* error;
} OtStatus;

typedef struct OtCallbacks {
  void* user;
  void (*on_status)(void*, const OtStatus*);
  void (*on_linear)(void*, const float* rgb, int w, int h, int pass, int passes);
  void (*on_result)(void*, const float* rgb, int w, int h, const float* aovs);
} OtCallbacks;

int  ot_abi_version(void);
OtHandle* ot_create(const OtCallbacks* callbacks);
int  ot_set_scene_json(OtHandle*, const char* utf8, size_t len, const char* base_dir);
int  ot_set_mesh(OtHandle*, const char* name, const float* positions, size_t point_count,
                 const uint32_t* triangles, size_t triangle_count,
                 const float* uvs, const float* normals);
int  ot_start(OtHandle*, const OtConfig*);
int  ot_start_camera(OtHandle*, double position[3], double target[3], double up[3],
                     double fov_degrees, int orthographic, double ortho_width);
int  ot_pause(OtHandle*);
int  ot_resume(OtHandle*);
int  ot_finish(OtHandle*);
int  ot_cancel(OtHandle*);
int  ot_snapshot_film(OtHandle*, unsigned generation, int timeout_ms,
                      float** out_rgb, int* w, int* h);
void ot_free_film(OtHandle*, float*);
const char* ot_last_error(OtHandle*);
void ot_destroy(OtHandle*);
```

Notes:

- `ot_set_mesh` is the addition that avoids temp OBJ files for every live
  edit. For a first spike, writing a temporary OBJ/glTF and setting
  `MeshRef.meshFile` is acceptable; do not ship that as the long-term path.
- `on_linear` is the per-publish linear callback above. If adding it to the
  C++ supervisor is more work than expected, the spike can use the existing
  display callback and accept the visual mismatch temporarily.
- Every state-changing call returns 0 or a negative code; `ot_last_error`
  returns a UTF-8 string owned by the handle, valid until the next call.
- Callbacks run on tetopath's worker thread. The Rust adapter copies data into
  a channel and never calls egui from the callback.
- `OtStatus.generation` is the stale-result guard; the adapter drops frames
  from older generations.
- As built (ABI v4, 2026-12-05), the result is `on_result` + optional
  `on_aov(user, const OtAov*)`, one call per requested data pass, with an
  `OtAov` of channel, extent, components and borrowed floats. `ot_linear`
  was not needed: the result callback carries the final film and on-demand
  snapshots carry the progressive ones (M1).

## 8. Build, packaging and licences

### Build

- New crate `crates/operandi-tetopath` with `links = "operandi_tetopath"`,
  a `build.rs` that reads `OPERANDI_TETOPATH_LIB_DIR` and emits link search,
  link lib and rpath, mirroring `operandi-cycles`.
- New script `scripts/build-tetopath.sh` that builds only the renderer core
  (not the AppKit shell, CLI or tests) into
  `development/tetopath/install/lib/liboperandi_tetopath.dylib`.
- Pin tetopath source. Since tetopath is a separate GPL project, either a
  pinned git submodule or a fetch script like `scripts/fetch_materialx.sh`
  is acceptable. For local work, allow `OPERANDI_TETOPATH_SRC`.
- Link Metal, MetalFX, Foundation, OpenSubdiv; MaterialX and OIDN are optional
  and should stay optional in the tetopath build too.
- Feature-gate: `--features tetopath`; default builds must not require the
  library. On non-macOS, the feature is unavailable with a clear message
  (tetopath's GPU backend is Metal; its CPU oracle exists but is not a
  cross-platform product renderer). Since the 2026-12-09 hard fork there is
  no Cycles fallback: a build without tetopath says so in the Preview.
- Codesign and notarise the dylib with the app; keep the rpath relative to
  the bundle. `scripts/bundle-dev.sh` and `scripts/release-macos.sh` stage
  the dylib in `Contents/Frameworks` and the Metal kernels, shader manifest
  and tetopath licence in `Contents/Resources` through one block in
  `scripts/macos-app-bundle.sh`; the release signing loop covers the dylib.

### Licence and clean room

- Operandi is GPL-3.0-or-later. tetopath is currently GPL-3.0-only. A linked
  combined work cannot honestly promise "or later" for the tetopath part.
  **Resolve this before the first shipped build:**
  - preferred: relicense tetopath to GPL-3.0-or-later, if every tetopath
    contributor agrees; or
  - document the combined distribution as GPL-3.0-only while the Operandi
    source remains GPL-3.0-or-later.
- Add tetopath, OpenSubdiv, MaterialX and OIDN to `docs/DEPENDENCIES.md` and
  the licence notices. Do not ship the CC-BY-SA OSL shader pack unless it is
  actually needed and attributed.
- Clean-room: ship only tetopath's original source, tests and neutral docs.
  Keep external observation notes, vendor-derived evidence and any reference
  material outside the Operandi tree. Compatibility literals from LXO files
  are file-format data, not code; keep them at the import boundary. Write the
  provenance line in `DEPENDENCIES.md`.
- This matters because Operandi's [clean-room rules](../../docs/CLEAN_ROOM.md)
  are stricter than "it compiles": the source history must be defensible.

## 9. Phases

| Phase | Deliverable | Exit test |
|---|---|---|
| **M0 — spike** | Build `liboperandi_tetopath`, C ABI, render a hard-coded cube through a camera. | A 64×64 linear frame comes back; cancel and destroy do not crash. |
| **M1 — live preview** | Scene camera (`scene.render_camera()` / Camera popup), `RenderMesh` → tetopath meshes, constant materials, one sun/sky, progressive frames, pause/resume/finish/cancel. | Move the camera item and the Preview follows; move a cube and it restarts; no viewport-camera fallback. |
| **M2 — materials/lights** | Principled constants (Specular Ior Level converted to F0, 0.5 → 0.04), plain image textures (landed 2026-12-02), Checker/Noise procedurals on albedo/roughness (landed 2026-12-02), environment layers with HDRI, per-ray visibility and a gradient fallback (landed 2026-12-03), UV-mapped bump/normal maps with their amplitude/scale (landed 2026-12-03), physical light units with a calibration test (landed 2026-12-03) and the capability report panel (landed 2026-12-03); displacement still to do. | A textured, lit test scene matches Cycles closely enough for framing and exposure; unsupported materials say why. |
| **M3 — quality** | Subdivision, normals/UV seams, denoise, AOVs/EXR, post/display decision, performance and memory. | Golden images, no leaks over repeated starts, 1080p preview at interactive rates. Measured 2026-12-06: a warm 1080p restart puts its first frame up in ~30 ms and RSS stays flat over 12 starts ([preview-performance-2026-12-06.md](preview-performance-2026-12-06.md)). |
| **M4 — product** | Preferences/engine selector, docs, feature flags, packaging, CI. | Feature-off builds unchanged; feature-on macOS build signed; Windows/Linux still build. Checked 2026-12-06: the Engine picker fell back to Cycles without tetopath; the 2026-12-09 hard fork removed the picker and fallback (tetopath only), all four feature combinations compile, the release script stages the dylib/kernels/licence, the About licence line follows the GPL-3.0-only combined distribution, and the Guide has a Preview page. A signed/notarized release is still a maintainer-Mac run. |
| **M5 — optional** | Final Render window (done 2026-12-09: Phase 2 of the hard fork made the still tetopath; region rendering was dropped), temporary camera override, OSL/MaterialX features. | Decide from real use, not upfront. |

## 10. Test plan

- **C ABI smoke:** version mismatch is rejected; create/start/cancel/destroy
  100 times; no callback after destroy.
- **Camera framing:** render a cube + floor through `camera_view` and
  `scene_camera_view`; compare silhouette corners with Cycles within a small
  pixel tolerance; test film shift, ortho and DOF.
- **Live state machine:** camera-only edit uses the retained-scene path;
  material edit starts a full generation; stale frames are dropped; pause
  stops sample growth; finish keeps the film; cancel stops callbacks.
- **Translation:** unit tests for mesh UVs/normals/transform, light shapes,
  material constants, unsupported-op reports.
- **Golden renders:** same `.mrx` through the tetopath CLI and through the
  library (byte-identical for a fixed backend/spp; the opt-in test
  `tetopath_cli_and_library_render_the_same_film` compares the CLI's
  `bench --cpu` film hash with the library's, 2026-12-06); same scene through
  Cycles and tetopath with a perceptual tolerance for framing/exposure only
  (`cycles_and_tetopath_agree_on_framing_and_exposure`, 2026-12-06: one box
  at 160×120, 32 spp; measured exposure ratio 0.954, centroid offset 0.001
  of the frame, silhouette area ratio 0.994).
- **Memory/threads:** no leaked Metal objects; callbacks are `Send`; no UI
  calls off the main thread. The P2 probes
  `preview_performance_sweep` and
  `preview_repeated_starts_do_not_grow_memory` print 1080p latency and check
  RSS over repeated starts; numbers in
  [preview-performance-2026-12-06.md](preview-performance-2026-12-06.md).
- **Build matrix:** `--features cycles`, `--features tetopath`, both, neither;
  macOS arm64; Windows/Linux feature-off.

## 11. Risks and open questions

1. **Two renderers, two truths.** `docs/RENDERING.md` says Cycles is the
   source of truth. Decide whether tetopath is an experimental look preview,
   a permanent alternate engine, or a feature donor. If it is permanent,
   update that page and say which engine owns which output.
2. **Material gap.** Operandi's shader tree compiles to Cycles/OpenPBR; tetopath
   has its own node vocabulary. The first version will refuse some materials.
   Is a refusal acceptable in the Preview, or should the engine switch be
   disabled for that scene? Recommendation: show the refusal; never silently
   flatten.
3. **Camera parity.** Film fit, shift, ortho and DOF conventions differ. The
   framing test is not optional.
4. **ABI growth.** Keep the C surface small; do not expose `std::string`,
   `std::vector` or C++ classes. Version every struct change.
5. **Metal/wgpu handoff.** Returning pixels through the CPU is simple but
   expensive at high resolution. If the preview needs 4K, plan an IOSurface/
   shared-texture path later; do not block v1 on it.
6. **macOS only.** tetopath's product backend is Metal. A CPU fallback would
   duplicate Cycles on Windows/Linux; leave the feature off there.
7. **Build size/time.** Metal shaders, OpenSubdiv, MaterialX and OIDN add
   build time and bundle size. Keep MaterialX/OIDN optional and measure.
8. **Licence.** GPL-3.0-only vs GPL-3.0-or-later needs a decision before
   linking, not after.
9. **Live UX.** "Camera-only" must be computed from the translated scene, not
   guessed from which panel was touched. Undo/redo and multiple open scenes
   must invalidate the same way.
10. **Post/display ownership.** tetopath has a full post stack; Operandi has
    its own viewer transform. Pick one owner per output and document it, or
    the same render will look different in Preview and Render.

## 12. First PR checklist

1. Create `crates/operandi-tetopath` (skeleton, `build.rs`, `ffi.rs`,
   `scene.rs`, `live.rs`, unit tests).
2. Add `scripts/build-tetopath.sh` and pin the tetopath source.
3. Move or re-export `RenderMesh`, `RenderShader`, `Settings` and
   `scene_meshes_at` into a shared render-data module (behaviour-neutral).
4. Add `Engine` to the Preview state; keep Cycles as default.
5. Implement the scene camera → `Camera` item mapping and the framing test.
6. Implement `ot_create/start/pause/resume/finish/cancel/destroy` and the
   status/linear callbacks.
7. Wire the Preview job to the tetopath handle and drop stale generations.
8. ~~Add the capability report and a small unsupported-feature UI.~~ **Done
   2026-12-03:** the Preview's ⚠ badge and Engine Capabilities window.
9. Document the feature flag, build script, licence and clean-room provenance.
10. Run the macOS build with the feature on and off; run the existing Cycles
    tests unchanged.
