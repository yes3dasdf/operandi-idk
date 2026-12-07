# tetopath render layout: camera lensing, kernel and post controls

**Status:** Plan plus the first slice (display exposure and ACES, 2026-12-02),
the Preview render toolbar with the exact kernel wiring, and the camera
film/lens slice (both 2026-12-03). The Kernel control opens as a floating
palette (like Preview Settings and Engine Capabilities) instead of a menu
popup (2026-12-03).
**Related:** [tetopath-live-renderer.md](tetopath-live-renderer.md),
[osl-shader-authoring.md](osl-shader-authoring.md),
`crates/operandi-tetopath/src/scene.rs`, `crates/operandi-app/src/preview_ui.rs`.

This note plans the three control groups a render layout needs on top of the
M1 live preview: the camera's lens, the renderer's kernel, and the film/post
chain. It also records what the first slice already ships.

## What exists today

- Layout ▸ Render opens the Preview and docks Shader Tree + Node View
  (UIC-157). The Preview header has Options, Effect, Status and Lock. A
  **render toolbar** under the picture (above the status bar) has Engine,
  the capabilities badge, Camera, Shading, LUT, Exposure and, for tetopath,
  **Kernel**. It is one row at 840 points and wider, two rows below that.
- The camera panel already has Focal Length, Lens Preset, Angle of View,
  Lens Distortion (stored), Film Back, F-Stop, Focus Distance, Autofocus,
  Iris Blades and Iris Rotation. Depth of Field is stored per camera.
- `operandi-tetopath::scene` translates a `View` into the tetopath `Camera`
  item: position/target/up, projection, focal length, the camera item's own
  film width, Lens Distortion, lens shift, clip depths, and the DOF channels.
- The packet now sends the ray depths and clamp plus path termination,
  adaptive (`adaptive`/`adaptiveStrength` from the Preview's Noise Threshold,
  `adaptiveMinSamples` from the Render item), ray-cone filtering and
  `spp = 0`/`resolution`. The remaining tetopath knobs (NRC) keep their own
  default.
- The app owns display: the render returns linear RGBA and the Preview applies
  exposure, the LUT and the effect. The new exposure control (EV) and ACES
  curve therefore work identically for Cycles and tetopath without a restart.

## Camera lensing

| Operandi control | tetopath camera channel | State |
|---|---|---|
| Focal Length / Angle of View | `focalLength`, `fov` | Done (from `View`) |
| Film Width | `filmWidth` | Done; the packet's 36 mm cancels in the focal/F-stop conversion |
| Lens Shift / Film Offset | `lensShiftX`, `lensShiftY` | Done |
| Near / Far Clip | `nearClipDepth`, `farClipDepth` | Done |
| F-Stop, Focus Distance | `fStop`, `focusDistance` | Done |
| Iris Blades / Rotation | `apertureBlades`, `apertureRotation` | Done |
| Lens Distortion | `lensDistortion` | Done for tetopath: sent 1:1 (-1..1); Cycles still ignores it |
| Aperture shape | `apertureAspect`, `apertureRoundedness`, `apertureEdge`, `centralObstruction` | Done (2026-12-04): Lens Shape rows; written only when set |
| Optical vignette | `opticalVignetteDistance`, `opticalVignetteScale` | Done (2026-12-04); needs Depth of Field, else the packet reports and leaves it off |
| Seidel aberrations | `seidelAberrations` + four coefficients | Done (2026-12-04); needs Depth of Field, else reported and off |
| Lens Squeeze / Film Roll | (stored; no channel yet) | Stored only |
| Perspective correction | `perspectiveCorrection` | Done (2026-12-04), with Pixel Aspect, in Camera View |

**Direction:** grow `CameraSpec` from "a View plus a film width" into "the
camera item's settings plus the resolved View". The View stays the render
geometry (position, orientation, FOV, clip); the item supplies the lens shape
and film back. `packet.rs` then passes the camera item's `film_width` and new
lens fields. Each new field is `#[serde(default)]` on `CameraSettings` so old
scenes open.

**First lens slice (done):** the camera item's real film width and Lens
Distortion reach the tetopath camera, and an existing scene without them
renders as before (zero distortion writes no channel). Cycles still ignores
distortion, so the two engines differ when it is non-zero.

## Kernel control

tetopath's implemented knobs (`development/tetopath`, `core/settings.cpp`):

| Channel | Default | Restart class | Packet today |
|---|---|---|---|
| `spp` | 0 (supervisor budget) | restart | 0 |
| `maxDepth` | 2 | restart | clamped `rays.max_bounces` |
| `maxDiffuseDepth` / `maxGlossyDepth` / `maxSpecularDepth` | -1 | restart | `rays.depths` |
| internal film scale (`Config.film_scale`) | 1 | restart | the Render item's `film_scale` (1/2/4) |
| `pathTerminationPower` | 0 | restart | the Render item's `path_termination_power` |
| `adaptive`, `adaptiveStrength`, `adaptiveMinSamples` | off, 0.33, 16 | restart | the Preview's Noise Threshold (1:1 relative standard error) and the Render item's `adaptive_min_samples` |
| `rayConeFiltering` | off | restart (GPU only) | the Render item's `ray_cone_filtering` |
| `giClamp`, `giClampValue` | off, 1.0 | restart | `max_radiance` (0 = off) |
| `nrc.enabled`, `nrc.warmup_spp`, `nrc.online_training` | off, 64, off | restart | not sent |
| `exposure` | 1.0 | post (no restart) | not sent; the app owns exposure |
| `display` | sRGB | post (no restart) | not sent; the app owns display |
| `dither`, `ditherStrength` | off, 1.0 | post (no restart) | not sent |

**Direction:** add a `KernelSettings` value to the render settings, saved with
the scene, with only the knobs we can honour. Keep the app's display chain in
charge: the packet sends `display = Linear`, `exposure = 1`, `dither = false`
so tetopath's post never runs twice. (The snapshot API returns linear film
today, but pinning the channels keeps that contract visible.)

The GUI is a **Kernel** toggle in the Preview's render toolbar that opens a
floating palette (the same kind of always-on-top OS palette as Preview
Settings and Engine Capabilities), shown only when the Engine is tetopath:
Diffuse, Reflection and Refraction Depth, Maximum Radiance (the GI clamp),
Path Termination Power, Adaptive Min Samples, Ray-Cone Filtering and the
internal Film Scale (1×/2×/4×). It edits the Render item through
`SetRenderSettings`, so save/reopen, undo and both engines read one source;
a drag is one undo step. Samples and the adaptive strength (Noise Threshold)
stay in Preview Settings. NRC stays hidden until Metal supports it; the
packet already reports that refusal.

**Accepted first kernel slice:** the fields reach the `.mrx` with the values
the popup shows, a zero Maximum Radiance turns the clamp off, and a scene
with the historical ray defaults sends its per-lobe depths.

**Accepted kernel-extras slice (2026-12-04):** Path Termination Power,
Adaptive Min Samples, Ray-Cone Filtering and Film Scale save and reopen in
the Render item (version 66 only once a row leaves its default); the packet
sends them, the Preview's Noise Threshold becomes `adaptiveStrength` 1:1
(0 = off), and a 2× film scale still returns the picture's own size.

## Post control

- **Exposure** — done: `Saved.exposure_ev` (stops), applied as `2^EV` to the
  linear film before the LUT. Range −20…+20 EV.
- **Display / view transform** — done: LUT popup gains **ACES**
  (Narkowicz's fit, the same curve as tetopath's `aces_tonemap`), beside sRGB
  and Linear. All three apply to Cycles and tetopath frames.
- **Dither** — done 2026-12-05 (W7): an ordered 8×8 Bayer offset applied
  just before the 8-bit quantize in `display_pixels`, so it covers the screen
  texture and **Options > Save Image** in one place. `Saved.dither` (off) and
  `Saved.dither_strength` (0 = none, 1 = one 8-bit step; default 1) back the
  **Dither** and **Dither Strength** rows in Preview Settings. Still not sent
  to an engine: both return linear film, and the app owns display.
- **Denoise** — both arms land in the picture (2026-12-05). The Preview's
  Denoise checkbox emits one tetopath `Denoise` post layer: the engine's own
  filter (`auto`, OIDN when the build has it, the bilateral floor otherwise)
  or the opt-in MetalFX temporal filter when **MetalFX Denoise** is checked.
  tetopath's `SupervisorStatus.denoise` crosses the C ABI (`OtStatus.denoise`,
  ABI v3) and the Preview's status bar shows what ran, including a named
  fallback ("denoise: metalfx", "denoise: bilateral fallback: …"). The post
  stack's linear output is what the Preview draws (the bridge sets
  `SupervisorConfig::post_linear_film`), so the engine's own denoise reaches
  the picture without applying a second tone map; raw film, AOVs and file
  output stay un-denoised. The comparison sweep is `denoise_sweep` in
  `crates/operandi-tetopath/src/preview.rs`; OIDN needs a tetopath build with
  `third_party/oidn`.
- **Bloom / glare / vignette** — tetopath has post layers but no kernel knob
  exposes them yet. Keep them out of the panel until the engine's settings
  exist; add a row only with a matching channel.

**Accepted first post slice:** LUT ACES and Exposure EV change the displayed
and saved picture for both engines with no re-render, and undo does not apply
(display settings are per user, like the Preview's samples). Exposure is
saved with the Preview's settings, so it survives a restart; the LUT, like
Effect and Shading, is remembered for the session only.

## GUI placement

- **Preview header:** Options, Effect, Status, Lock. Always visible, both
  engines; the triangle hides it and leaves the picture.
- **Render toolbar, under the picture:** Engine, capabilities badge, Camera,
  Shading, LUT (sRGB / ACES / Linear), Exposure (EV), and a tetopath-only
  Kernel toggle that opens a floating palette (stays open until closed, like
  Preview Settings). Wraps to two rows under 840 points.
- **Preview Settings (cog):** Sampling (Samples, Noise Threshold, Denoise).
  Display choices stay in the toolbar.
- **Camera Properties:** lens and film back, where they already live. The
  render layout's Properties tab shows them; no duplicate preview copy.
- The Kernel values live on the scene's Render item; the packet reads that
  one source, never `Saved`.

## Storage

- Per-user display/Preview choices belong in `preview::Saved` (window place,
  samples, denoise, exposure). They are not part of the document.
- Scene-level kernel values belong in the render settings that already save
  with the scene, never in `Saved`.
- Camera lens values are already on the camera item.

## Tests

1. **Camera translation** — done (`lens_distortion_maps_to_its_channel`,
   `the_camera_film_back_sets_its_own_width`; packet:
   `the_camera_item_carries_its_film_back_and_lens`): a camera with a 50 mm
   film back sends that value, distortion maps to its channel, out-of-range
   values clamp and report, and a plain scene keeps the old bits.
2. **Packet** — done (`kernel_carries_the_render_items_rays_and_clamp`): the
   three budgets and Maximum Radiance reach the kernel item, a zero turns
   the clamp off, and the total caps each budget.
3. **Display** — `preview::tests`: exposure is stops applied before the LUT,
   ACES matches the Narkowicz curve, alpha ignores exposure, and `Saved`
   rejects a non-finite or out-of-range exposure.
4. **GUI smoke** — `the_render_toolbar_wraps_before_its_controls_collide`
   checks the one-row / two-row heights. The Preview is a second OS viewport,
   so the headless tests cannot click its controls; the visual check is
   still pending.
5. **Renderer** — an opt-in tetopath frame test with ACES and an exposure
   value compares against the same film through the CPU oracle; kept
   `#[ignore]` with the Metal reason.
6. **Lens shape** — done 2026-12-04: `the_lens_shape_channels_are_written_only_when_set`
   and `the_camera_carries_its_lens_shape_and_reports_the_parts_it_cannot_use`
   cover the translation and refusals; `pixel_aspect_widens_the_horizontal_film`
   renders a cube with Pixel Aspect 1 and 2 through the CPU oracle and checks
   its width halves while its height stays. The core test saves at version 67
   and refuses a v66 file. Headless panel tests check the Camera View and Lens
   Shape row order and click both switches (one undo step each).

```bash
cargo test --locked --workspace -- preview::
cargo test --locked --workspace -- camera::
cargo test --locked --workspace -- packet::
scripts/check-fast.sh preview
```

## Slices

1. **Done:** Preview exposure (EV) and ACES LUT, both engines.
2. **Camera film/lens pass:** done — the item's real film width and Lens
   Distortion reach the packet; distortion outside -1..1 clamps and reports.
   Panel rows still mark what does not render in Cycles.
3. **Kernel section:** first half done — three ray depths and Maximum
   Radiance in the toolbar popup, packet and save/reopen. Path termination,
   adaptive strength/minimum and ray-cone filtering wait on core fields;
   NRC waits on Metal.
4. **Post pass:** dither, then tetopath denoise or a clear refusal note.
5. **Camera shape pass:** done 2026-12-04. The camera item stores aperture
   aspect/roundedness/edge, central obstruction, pixel aspect, perspective
   correction, optical vignette and the Seidel set; the packet writes each
   channel when set and reports the parts tetopath cannot use without a
   thin lens or a circular aperture.

## Open questions

- Lens Distortion is stored only in Operandi (CP-V16) with no recorded sign
  convention. tetopath's positive value is barrel; the packet sends the value
  unchanged, so that is the assumption to confirm (TET-Q01).
- Should the kernel values be one scene-level struct for both engines (a
  translation table) or a tetopath-only subtree? A shared struct invites
  false parity; a subtree duplicates Max Depth.
- Is display exposure a per-user preview choice or a per-scene film setting?
  Today it is per user, like the Preview's samples.
- Should the final render window share this display chain? It still saves its
  own sRGB output; ACES and Exposure here apply to the Preview and its saved
  picture, not to F9's render.
- Does a camera's film width also change the picture's aspect or only the
  focal-length conversion? The current View already fixes the aspect.
