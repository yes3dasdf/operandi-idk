# 25 — Render camera

**Status:** in progress 2026-11-05. The C0 core is landed: `KernelSettings.camera`
selection, `up`/basis errors, `CameraForm`, and `camera_smoke`. C2
(orthographic + lens shift) and C3 (aperture shape) are implemented; C3b adds
radial lens distortion, C3c adds near/far clipping, C3d adds the two-aperture
optical-vignette clip, C3e adds the third-order Seidel aberration set, and C3f
adds aperture edge softness + central obstruction. C1's host helpers (focus
pick, render-camera frame selection/all, horizontal-FOV field) are landed. The
Teto host writes the selector and tags each scene's render camera; the
remaining C0 host work is the full side-panel Camera form/tab.
**Sources:** `the external observation archive (04-feature-surface.md)` §2 (camera/lens families,
paraphrased), `../architecture/04-post-lens.md` §1–2 (lens scope),
`14-quality-roadmap.md` §8 (Phase F — camera completion),
`15-lxo-node-import.md` §3.3 (camera translation), and a structural read of
the reference camera sheet (label vocabulary only). Own code:
`include/tetopath/plan.h` (`EnginePlan` camera fields),
`src/core/render.cpp` (`build_engine_plan` camera read, ray generation),
`src/gpu/device.mm` (the matching `GFrame`), `src/core/demo.cpp`.

This page makes the **render camera** explicit. It was an implicit
thin-lens camera: every `Camera` item was read in document order and the last
one won, with a fixed `+Y` look-at. C0 now selects one camera by name through
`KernelSettings.camera`, uses a stable `up`-hint basis, and exposes a camera
form in tetopath core. The Teto host writes that selector on every scene
bridge build, names the snapshot `Camera` item after the teto camera, and tags
the scene's authored render camera. Projection features (orthographic, shift,
aperture shape, radial distortion) land in C1–C3b; the remaining exotic families
stay in Phase F.

## 1. Reference shape (what we borrow, what we do not)

The reference separates a **render camera** (the scene camera the engine
uses) from the host viewport camera. Its viewport-navigation exit asks
whether to transfer the viewport camera back to the host camera, and its
render-camera command fails with "no render camera found" when the host has
none. The camera sheet itself is organized as Camera / Stereo / Imager /
Post Processing; the Camera page carries:

- **Projection**: camera type (thin lens / universal / realistic / baking /
  OSL), panoramic and fisheye modes, horizontal and vertical FOV,
  orthographic, keep-upright.
- **Lens**: focal length, lens shift X/Y, perspective correction, pixel
  aspect, near/far clip, scale, distortion and chromatic aberration.
- **Aperture/DOF**: f-stop, aperture radius and aspect, aperture edge,
  bokeh side count / rotation / roundedness, aperture shape, central
  obstruction, focus distance and auto-focus.
- **Camera selection**: a camera index for the viewport and a separate
  render-camera command.

We keep the *structure* (a selectable render camera + a projection/DOF
contract) and our own names. We do not adopt the universal/realistic lens
families, panoramic/fisheye projections, stereo, baking, or OSL cameras in
this plan; Phase F owns those. This is the same split the docs already use
for kernel modes and materials: one implemented family, reserved slots that
fail loudly.

## 2. Current state and gaps

Implemented in `render.cpp` / `device.mm`:

| Area | Current behavior |
|---|---|
| Camera selection | `KernelSettings.camera` names one `Camera`; empty selects the first; missing/duplicate names fail loudly |
| Basis | `fwd = normalize(target - position)`, `right = normalize(cross(fwd, up_hint))`, `up = cross(right, fwd)`; parallel up is a plan error |
| Projection | perspective + orthographic; `fov` is **vertical** (legacy) or derived from `focalLength`/`filmWidth`; `aspect = W/H`; lens shift; radial `lensDistortion`; `pixelAspectRatio` horizontal film stretch; `perspectiveCorrection` keep-verticals |
| Sensor | `focalLength` + `filmWidth` are authoritative when `focalLength` is declared; otherwise the legacy vertical `fov` is used |
| DOF | thin lens; `fStop <= 0` = pinhole; disc radius `focalLength / (2·fStop)`; circular or shaped by `apertureAspect/Blades/Rotation/Roundedness`; focus plane perpendicular to `fwd` at `focusDistance` |
| Clipping | near/far planes along the view axis (`nearClipDepth` / `farClipDepth`, 0 = disabled); primary rays only |
| Import | position/target from the LXO transform; `fov` from aperture-Y and focal length; `fStop`/`focusDistance` from the camera item |
| UI | `CameraForm` in tetopath core; Teto exposes a camera picker in the render header. A full Camera tab beside Kernel is still pending |

Gaps this plan addresses:

1. The host UI still has no editable Camera form/tab beside Kernel; the
   selector exists in the document and in the Teto render header.
2. There is no camera roll control in the host, even though the basis now
   consumes an `up` hint and rejects a parallel one.
3. `filmWidth` is dead; the FOV / focal-length / sensor relationship is
   undocumented in code and only half-used.
4. No focus pick or framing reset in the host.
5. No corner (`moustache`) or spherical-projection distortion, notched/custom
   aperture, or split-focus diopter (R6 follow-ups;
   Phase F). The radial warp, near/far clip, optical-vignette ray clip,
   Seidel aberration set, and aperture edge/central obstruction are landed
   (§6b–§6f).

## 3. C0 — explicit render camera (first slice)

### 3.1 Selection

Add one channel to `KernelSettings`:

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `camera` | string | `""` | render-camera selector |

Resolution rules (deterministic, loud):

1. `camera` empty → first `Camera` item in document order (this preserves
   every current fixture, including the demo and the imported example).
2. `camera` names a camera item by `name` → that item.
3. No `Camera` item at all → the built-in default camera (current
   `EnginePlan` defaults: pos `(0,1.2,4.5)`, target `(0,0.5,0)`, fov 39).
4. Name not found → `build_engine_plan` fails with
   `KernelSettings.camera: no Camera item named '<x>'`.
5. Duplicate camera names → fail with an explicit ambiguity error; the
   user must rename. (Ids are not stable across import, so the selector is
   a name; names are already the document's user-facing key.)

The selector is a document channel, so changing it is a normal edit and the
live pass restarts the render. It is not a view-only preference.

**Teto host integration (2026-10-30).** `TetopathSceneBridge::build()` writes
`KernelSettings.camera` to the selected teto camera's name and names the
snapshot `Camera` item with that same name. An unnamed camera keeps the
`camera` fallback. `update_camera()` follows a rename. The scene's authored
render camera carries the item tag `render_camera`: the startup scene tags
`Camera A`, and a new scene's sole camera is tagged. The Teto render window
prefers the camera bound to the camera view, then a tagged camera, then the
active camera, then the first selectable one. The camera view wins so the
live render and the viewport can always be compared at the same perspective.
The Details pane and the log report the resolved item name, the selector, the
tag, and the vertical-FOV/pose deltas.

### 3.2 Channels (C0)

`Camera` keeps the existing channels and gains `up`:

| Channel | Type | Default | Contract |
|---|---|---|---|
| `position` | vec3 | `(0,1.2,4.5)` | world-space eye |
| `target` | vec3 | `(0,0.5,0)` | world-space aim point; must differ from `position` |
| `up` | vec3 | `(0,1,0)` | up hint; not required to be orthogonal |
| `fov` | float (deg) | `39` | **vertical** FOV, `(0,179)`; authoritative |
| `focalLength` | float (mm) | `35` | physical focal length; drives DOF only in C0 |
| `filmWidth` | float (mm) | `36` | sensor width metadata; not read by the projection in C0 |
| `fStop` | float | `0` | `0` = pinhole; `> 0` = thin lens |
| `focusDistance` | float (m) | `4.5` | distance along `fwd` to the focus plane |

`filmWidth` stays in the schema because the importer and demo already write
it and round-trip tests cover it, but C0 documents it as metadata. Promoting
it to a real sensor model (sensor fit, film height, focal/FOV coupling) is a
C1 decision, not a silent behavior change.

### 3.3 Basis contract (fixes the vertical-look NaN)

```
fwd   = normalize(target - position)          // error if |target-position| < 1e-9
right = normalize(cross(fwd, up_hint))        // error if |cross| < 1e-6
up    = cross(right, fwd)
```

- `up_hint` is the `up` channel; it does not need to be unit length or
  perpendicular.
- A camera aimed along its up hint is a **plan error**, not a silent
  fallback: `Camera: up hint is parallel to the view direction`.
- Existing scenes are unaffected: they use the default `(0,1,0)` and never
  look exactly along it. The fixtures that point down do so at a non-zero
  angle.
- CPU and Metal compute the same three vectors from the same `EnginePlan`
  fields; `gpu_parity` compares the rendered result, not the basis struct.

### 3.4 Projection contract (perspective, C0)

```
half_v = tan(fov/2)
film_aspect = aspect * pixelAspect
p = ( (x + jx)/W * 2 - 1 ) * film_aspect + 2 * lensShiftX
q = 1 - (y + jy)/H * 2 + 2 * lensShiftY + perspectiveShiftY
dir = normalize(leveled_fwd + right * half_v * p + up * half_v * q)
```

`fov` is vertical and `aspect = W/H`. `pixelAspect` scales horizontal film
coverage only; the vertical FOV and `half_v` stay fixed (`plan.h
camera_half_height_tangent` still takes the image aspect). Orthographic mode
scales `orthoWidth` by `pixelAspect` for the same reason.

`perspectiveCorrection` replaces `fwd` with its component perpendicular to the
up hint, making vertical lines parallel when the hint is vertical. It then
shifts vertically by `perspectiveShiftY`, the target's tangent offset in
normalized half-height film units, so the document target stays centered. The
flag and shift are a no-op in orthographic projection and for transient viewport
navigation overrides.

### 3.5 DOF contract (C0)

- `fStop <= 0`: pinhole; the ray origin is the eye, bit-identical to today.
- `fStop > 0`: sample a uniform disc of radius `focalLength / (2·fStop) / 1000`
  metres in the `right`/`up` plane; aim at the focus plane
  `position + dir · (focusDistance / dot(dir, fwd))`.
- `focusDistance <= 0` is a plan error when `fStop > 0`.
- `focalLength <= 0` is a plan error when `fStop > 0`.
- No aperture aspect, blades, or rotation in C0 (C3). The disc stays
  circular.

### 3.6 Form model

A `CameraForm` mirrors `KernelForm`: read through linked-wins evaluation,
write one channel as a document edit, clamp numbers to the form range, refuse
linked channels (`kLinked`), refuse a missing camera (`kNoCamera`), and
never call the renderer.

| Field | Kind | Form range | Default |
|---|---|---|---|
| Camera | enum (camera names) | — | `""` (first) |
| Position X/Y/Z | float | −10,000..10,000 m | `(0,1.2,4.5)` |
| Target X/Y/Z | float | −10,000..10,000 m | `(0,0.5,0)` |
| Up X/Y/Z | float | −1..1 (hint; not normalized) | `(0,1,0)` |
| Vertical FOV | float | 1..179 deg | `39` |
| Focal length | float | 1..2,000 mm | `35` |
| Film width | float | 1..100 mm | `36` |
| F-stop | float | 0..256 (`0` = pinhole) | `0` |
| Focus distance | float | 0.001..10,000 m | `4.5` |
| Reset camera | command | — | documented defaults |

When `fStop == 0`, the focus row is disabled and says "pinhole". The form
shows one derived, read-only line: horizontal FOV from `fov` and the current
resolution aspect, plus aperture diameter `focalLength/fStop` when DOF is on.
Derived values are display-only; the scene stores only the channels above.

Camera selection changes `KernelSettings.camera`; all other rows write the
selected `Camera` item. A camera rename invalidates the selector (rule 4),
which is loud and correct.

### 3.7 UI

The `Camera` action from `24-bottom-action-bar.md` selects a **Camera** tab
beside **Kernel** in the right pane. Both tabs are document forms on one
surface; the camera is not a popover or a transient window:

```
┌ Kernel │ Camera ┐
│ Camera            [ popup: Camera, Camera #2 … ]
│ Position          X [    ] Y [    ] Z [    ]
│ Target            X [    ] Y [    ] Z [    ]
│ Up                X [    ] Y [    ] Z [    ]
│ Vertical FOV      [ 39.0 ] deg
│ Focal length      [ 35.0 ] mm
│ Film width        [ 36.0 ] mm
│ F-stop            [ 0.0  ]  (0 = pinhole)
│ Focus distance    [ 4.5  ] m
│ Horizontal FOV 65.5° · aperture — (pinhole)     [ derived, dim ]
│ [ Reset camera ]
└───────────────────┘
```

- Every edit goes through `CameraForm`, then the live fingerprint restarts the
  render (same tick as a kernel edit). No separate "apply" button.
- Numeric fields use ↑/↓ to nudge by the catalog step, ⇧ for 10×, and ⌥ for
  0.1×; each vector component is tuned independently.
- The popup lists `Camera` items by name plus id suffix when names collide,
  but writes the name; duplicate names are already a plan error.
- The bottom bar's `Beauty` action still returns to the image; `Camera` and
  `Kernel` select their tabs, and selecting a tab directly updates the bar.
- No numeric drag on the image in C0. Focus pick and apply-view are C1/C4.

## 4. C1 — focus pick and framing helpers

- **Focus pick.** A click in the image casts the same camera ray through the
  pixel, intersects the scene (BVH for meshes, analytic shapes), and writes
  `focusDistance = t · dot(dir, fwd)` for the nearest hit. A sky miss leaves
  the value unchanged and sets the status line. This mirrors the reference's
  focus-pick tool without its icon bar.
- **Frame selected / frame all.** Compute the bounds of the selected shape
  (or all renderable shapes), place the eye along the current `fwd` at a
  distance that fits the bounds in `fov`, and aim at the center. Writes
  `position`/`target`; focus distance follows only if the user asks.
- **Horizontal FOV field.** Optional second FOV field that edits `fov`
  through the aspect conversion (one canonical value, two views).

These are document edits and restart the render; they are not view-only.

**Teto host (2026-11-08).** The camera palette's focus row has a `Pick` arm
button; the next click inside the render image writes the selected camera's
`focusDistance` and reports the distance on the status line. Picking uses the
same viewport camera the pane painted (including the letterboxed image rect),
so the cursor maps to the visible surface. `Selection` / `All` buttons in the
**Framing** group fit the document camera around the selection (falling back
to the scene when empty) or every visible mesh, writing `target` and the item
origin. Orthographic framing also widens `orthoWidth` to fit both axes.

The host keeps focal length canonical, so the `Horizontal FOV` field is
derived from `focalLength`, `filmWidth` and `pixelAspectRatio` and editing it
solves the focal length. A read-only hint shows the vertical FOV at the live
output aspect. All three helpers write through `item.set`/`item.move`, so the
existing live-domain classifier decides between a cheap camera update and a
re-export.

## 5. C2 — orthographic and lens shift

- `projection` enum: `Perspective` (default) / `Orthographic`.
- `orthoWidth` (world units across the image width, `> 0`). The ray origin
  is `position + right·(p·orthoWidth/2) + up·(q·orthoWidth/2)`, direction
  `fwd`; no perspective divide. Ortho disables DOF in C2 (a non-zero `fStop`
  is a loud plan error, not a silent ignore); ortho DOF gets its own slice if
  wanted.
- `lensShiftX` / `lensShiftY` as fractions of image width/height, applied to
  the ray origin in the image plane for perspective (and to the ortho
  window). This is the one framing knob the reference exposes everywhere and
  the cheapest to add; it does not change FOV.
- `pixelAspect` stays out until a real need; resolution aspect is enough.

## 6. C3 — aperture shape

Add to the thin-lens sampler (CPU and Metal share the same 2D aperture
function):

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `apertureAspect` | float | `1.0` | X:Y lens disc ratio (anamorphic) |
| `apertureBlades` | int | `0` | `0` = circle, `>= 3` = polygon |
| `apertureRotation` | float (deg) | `0` | polygon rotation |
| `apertureRoundedness` | percent | `0` | blend polygon → circle |
| `apertureEdge` | float | `0.0` | soft rim: `0` = hard edge, `1` = fully soft |
| `centralObstruction` | float | `0.0` | catadioptric mirror radius, `0..0.99` of the aperture radius; circular apertures only |

Sampling stays uniform-area (rejection-free polygon sampling or the
equal-area mapping); the energy distribution gate compares a defocused
point to the analytic disc. `apertureAspect == 1`, `blades == 0`,
`roundedness == 0`, `edge == 0`, and `obstruction == 0` is bit-identical
to C0. The soft rim rejects samples inside the last `edge` fraction of the
radial span with a smoothstep weight, so the surviving density fades to
zero at the boundary; circular apertures sample the annulus directly so a
large obstruction cannot exhaust the rejection budget. Custom aperture maps
are out (no texture-driven aperture in this plan).

## 6b. C3b — radial lens distortion

First slice of the R6 lens surface (`upgradesplan.md` R6, `TODO.md` L1).
The reference exposes `oc_distortion` (and the universal-camera
`oc_barrelDistortion` / `oc_barrelDistortionCorners` pair); we start with the
single radial term and leave the corner/moustache and spherical terms out until
a fixture needs them.

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `lensDistortion` | float | `0.0` | radial film-plane warp, `-1..1`; positive = barrel, negative = pincushion |

The warp is applied to the normalized film sample after lens shift and before
the ray is formed; DOF then converges on the warped direction:

```
x  = u * aspect
y  = v
r2 = (x² + y²) / (aspect² + 1)     // 1 at the image corner for any aspect
s  = 1 + k * r2
u' = x * s / aspect
v' = y * s
```

`k = 0` returns the input unchanged, so every existing scene stays
bit-identical. The corner radius is normalized to one, which makes the channel
range readable: `k = 1` doubles the corner radius, `k = -0.5` halves it. The
warp applies to both perspective and orthographic film-plane mapping. The
transient view override disables it along with DOF and lens shift, so
navigation stays rectilinear.

CPU (`camera_lens_warp` in `plan.h`) and Metal (`Frame.camera3.x` in
`kernels.metal`) share the formula; the `Frame` contract grew 432 -> 448 B
(version 8). Out of scope for this slice: the corner (`moustache`) term,
`sphericalDistortion`, the Seidel aberration set, and optical vignette (now
§6d).

## 6c. C3c — near/far clip

Third slice of the R6 lens surface (`upgradesplan.md` R6, `TODO.md`
L1). The reference exposes `oc_nearClipDepth` / `oc_farClipDepth` as distances
from the camera in metres; both planes are perpendicular to the view axis.

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `nearClipDepth` | float (m) | `0.0` | near plane distance along the view axis; `0` = disabled |
| `farClipDepth` | float (m) | `0.0` | far plane distance along the view axis; `0` = disabled |

For a normalized camera ray with `cosθ = dot(dir, fwd)`:

```
t_near = near > 0 ? near / cosθ : 0
t_far  = far  > 0 ? far  / cosθ - t_near : ∞
```

The near plane offsets the primary ray origin by `dir · t_near`; the far plane
seeds the primary hit bound (`best.t`), so any intersection beyond it is a miss
and the path sees the environment instead. Only the **primary** (camera) ray is
clipped: secondary, shadow, and photon rays keep their scene-geometry
semantics. `AovDepth` reports distance from the camera, so it adds `t_near`
back. Both channels at `0` leave every existing scene bit-identical. The
transient view override disables both, along with DOF, lens shift, and
distortion, so navigation never clips the geometry being edited.

Validation is loud: both values must be finite and `>= 0`; when both are
enabled, `farClipDepth > nearClipDepth`. CPU (`camera_clip_interval` in
`plan.h`) and Metal (`Frame.camera3.y/z` in `kernels.metal`) share the formula.
Contract version 9 changes only the *meaning* of the two reserved lanes, so the
`Frame` stays 448 B. Out of scope for this slice: optical vignette (now §6d),
per-object clip groups, and clipping of shadow/secondary rays.

## 6d. C3d — optical vignette

Fourth slice of the R6 lens surface (`upgradesplan.md` R6, `TODO.md`
L1). The reference exposes `oc_opticalVignetteDistance` /
`oc_opticalVignetteScale` as the two-aperture barrel clip: a ray leaving the
aperture must also pass the circular opening of the lens barrel in front of
it.

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `opticalVignetteDistance` | float (m) | `0.0` | distance from the lens plane to the barrel opening along the view axis; `0` with scale `1` = disabled |
| `opticalVignetteScale` | float | `1.0` | barrel opening radius relative to the aperture radius |

For each camera sample the DOF sampler returns normalized aperture coordinates
`(ax, ay)` on the unit aperture disc. Let `r = focalLength / (2 * fStop) / 1000`
be the aperture radius in metres, `n = distance / r`, and `(dx, dy, dz)` the
ray direction in the camera basis (`right`, `up`, `fwd`). The ray crosses the
barrel plane at

```
qx = ax + n * dx / dz
qy = ay + n * dy / dz
```

The sample is vignetted when `qx² + qy² > scale²`. A clipped sample
contributes **black**: it skips the bounce loop entirely, so it never sees the
environment. This is a hard two-aperture clip, not a smooth vignette falloff.

The aperture sampler's draw order is unchanged; both the circular historical
lens and the shaped-lens rejection sampler keep their normalized `(ax, ay)` for
the test. `distance = 0`, `scale = 1` returns before any division, so every
existing DOF image stays bit-identical. The transient view override disables
the vignette (defaults restored), along with DOF, lens shift, distortion, and
near/far clip.

Validation is loud: both values must be finite, distance `>= 0`, scale `>= 0`;
an active clip requires `fStop > 0` and a perspective lens. CPU
(`camera_barrel_clip` in `plan.h`) and Metal (`Frame.camera4` in
`kernels.metal`) share the formula. Contract version 10 adds `Frame.camera4`,
growing `Frame` 448 -> 464 B. Out of scope for this slice: smooth vignette
falloff (post-process), `oc_hardVignette` for fisheye, per-object clip groups,
and the Seidel aberration set.

## 6e. C3e — Seidel aberration set

Fifth and final slice of the R6 lens surface (`upgradesplan.md` R6,
`TODO.md` L1). The reference's universal ("realistic lens") camera
exposes the four third-order terms as `oc_sphericalAberration`, `oc_coma`,
`oc_astigmatism`, and `oc_fieldCurvature`; the tooltips describe them as
ray-space offsets, not a full lens prescription. teto gates the whole block
behind one master flag so the historical thin lens is one channel away.

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `seidelAberrations` | bool | `false` | master gate for the four third-order terms |
| `sphericalAberration` | float | `0.0` | on-axis halo: marginal rays converge closer to the lens, `-1..1` |
| `coma` | float | `0.0` | comet-shaped off-axis bokeh growing with field radius, `-1..1` |
| `astigmatism` | float | `0.0` | tangential vs sagittal focus split (elliptical bokeh), `-1..1` |
| `fieldCurvature` | float | `0.0` | Petzval-like focus shift; `+1` pulls the corner to half the axial focus distance, `-1..1` |

The flag is the gate: with it off, the coefficients are read, range-checked,
and then ignored. With it on but all coefficients zero, every path skips the
helper before any square root, so the frame is bit-identical and the aperture
sampler's draw order is unchanged.

The three transverse terms are applied to the aperture-side convergence point
in normalized half-height film units. For warped film coordinates `(u, v)`,
field radius `q²`, unit-disc aperture sample `(ax, ay)`, `ρ² = ax² + ay²`, and
`h = (u·aspect, v)`, let `e = h/|h|` be the field direction and
`e⊥ = (-e.y, e.x)` its perpendicular. With `ch = ap·e` and `sh = ap·e⊥`:

```
q² = ((u·aspect)² + v²) / (aspect² + 1)     // 1 at the image corner
spherical   : d += spherical · ρ² · ap
coma        : d += coma · q · ((2 + cos2θ)·e + sin2θ·e⊥),  cos2θ = ch²-sh²,
                                                            sin2θ = 2·ch·sh
astigmatism : d += astigmatism · q² · (ch·e - sh·e⊥)
```

The convergence point then moves by `right·d.x·half_height +
up·d.y·half_height`, which is the same aperture-side displacement the
reference describes. Spherical is the only on-axis term; coma and astigmatism
vanish at `q = 0` (the helper returns before dividing by `|h|`). For a
horizontal field the tangential rim of coma is three times the sagittal rim,
and astigmatism moves the tangential and sagittal rims in opposite directions.

Field curvature is a per-sample focus-distance shift instead of a transverse
offset:

```
focus_eff = focusDist · (1 - 0.5 · fieldCurvature · q²)
```

so `0` leaves the axial focus plane untouched, `+1` brings the corner focus to
half the axial distance, and negative values push it away. It is only read on
the DOF path.

Validation is loud: each coefficient must be finite and in `-1..1`; an active
set requires a perspective lens and `fStop > 0`. The transient view override
restores the historical thin lens (flag false, all coefficients zero), along
with DOF, lens shift, distortion, near/far clip, and optical vignette.

CPU (`camera_seidel_field_q2`, `camera_field_curvature_focus`, and
`camera_seidel_offset` in `plan.h`; consumed by `render.cpp`) and Metal
(`seidel_field_q2`, `field_curvature_focus`, and `seidel_offset` in
`kernels.metal`) share the formulas. Contract version 11 reuses
`Frame.camera4.z` as the flag and adds `Frame.camera5` for the four
coefficients, growing `Frame` 464 -> 480 B. Out of scope for this slice:
independent per-term enable flags, notched/custom aperture, split-focus
diopter, and a physical double-Gauss lens model — this is first-order mimicry
of the observed ray-space arithmetic, not a lens prescription.

## 6f. C3f — aperture edge + central obstruction

Final bokeh-shaping slice of the R6 lens surface (`upgradesplan.md` R6,
`TODO.md` L1). The reference exposes `oc_aperture_edge` (0 = hard edge,
1 = fully soft) and `oc_centralObstruction` (the secondary mirror of a
catadioptric system, valid only on circular apertures).

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `apertureEdge` | float | `0.0` | smoothstep falloff across the last `edge` fraction of the aperture radius |
| `centralObstruction` | float | `0.0` | radius fraction of the blocked central disc, `0..0.99` |

Both channels are only meaningful with depth of field (`fStop > 0`). The
obstruction is a plan error on a polygonal aperture (`apertureBlades != 0`),
matching the reference tooltip; the Teto palette disables the row and zeros
the value when blades are selected. Values outside `0..1` (edge) or
`0..0.99` (obstruction) and non-finite values fail loudly.

The sampler (CPU `aperture_sample` and Metal `sample_aperture`) samples a
circular aperture's annulus directly (radius `sqrt(c² + u(1-c²))` with
`c = obstruction`) and then applies the smoothstep rim rejection for
`edge > 0`. Polygonal apertures keep the historical rejection loop and add
the same rim weight relative to the local polygon radius. Zero defaults
consume no extra RNG draws, so every existing image stays bit-identical.
The central obstruction keeps the sampled aperture area normalized, so
bokeh shape changes without changing exposure.

Contract version 12 appends `Frame.lens2` (x edge, y obstruction) and grows
`Frame` 480 -> 496 B; the transient view override restores the historical
thin lens. Deferred: notched/custom aperture maps and split-focus diopter.

## 6g. C3g — realistic lens prescription

The synthetic lens surface above is a thin-lens model with additive
distortion/aberration terms. This slice adds an actual optical prescription: the
primary ray is traced from the film point through sequential spherical
surfaces (refraction, no paraxial approximation) and leaves the front
element toward the scene. The look is the real glass's—field curvature,
coma, spherical aberration, chromatic-free but geometrically exact—rather
than a preset bokeh filter.

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `realisticLens` | bool | `false` | master switch; `false` keeps the historical thin lens bit-identical |
| `lensPreset` | enum | `Petzval 100mm` | `Off`, `Petzval 100mm`, or `Petzval 85mm` |

The priority prescription is the Kidger/COMSOL Petzval 100 mm f/2.4 with a
field flattener (9 surfaces, stop at surface 3). `Petzval 85mm` scales the
same geometry by 0.85. The design is stored in `LensPrescription`
(`include/tetopath/plan.h`) and resolved at plan time; the transport receives
the flattened geometry so the constants are not duplicated in MSL.

Physics contract:

- `cam_pos` is the film-plane centre. A pixel maps to film millimetres
  `(u·filmWidth·pixelAspect/2, v·filmWidth/(2·aspect))`; the reverse trace
  starts from the negated film coordinate (the optics invert the image) and
  the exit ray is written back in the camera basis.
- Each sample draws one point inside the physical stop. The shaped-aperture
  sampler (aspect, blades, rotation, roundedness, edge, central obstruction)
  still applies, so bokeh shape survives; the sample is scaled to the stop
  radius. `fStop = 0` is a pinhole through the stop centre and consumes no
  aperture RNG draws.
- A fixed-Jacobian solve lands the ray on the requested stop point. The
  rear-group paraxial map starts the launch slope and three exact stop-plane
  traces converge below a micrometre at the frame corners. No iteration is
  needed on axis.
- Focusing solves the paraxial ABCD system
  `A(Δ)·do + B(Δ) = 0` for the film extension `Δ`; `do` is measured from the
  front vertex. The Petzval's minimum focus is ~0.55 m; a closer request is a
  loud plan error. `focusDistance` is measured from the film plane, matching
  a real camera's focal-plane mark.
- The iris closes below the authored f/2.4 but cannot open past it: the stop
  radius is `16.631 mm` at f/2.4 and scales as `2.4 / fStop` above that.
- Element and window clear apertures are enforced. A ray outside one is
  mechanically vignetted and contributes black—this is the real cat's-eye
  pupil, edge falloff, and swirly Petzval bokeh. The 100 mm prescription
  covers a ~38 mm image circle, so the extreme corners of a 36 mm sensor can
  clip; that is honest coverage, not a bug.

Incompatible combinations are loud plan errors because the glass already
supplies the effect: `lensDistortion != 0`, an active Seidel set, an active
optical vignette, and orthographic projection. `focalLength` is ignored for
framing (the prescription's EFL sets the field of view); `filmWidth` and
`pixelAspectRatio` still define the film rectangle. The transient view
override turns the realistic lens off, so viewport navigation keeps the
historical thin lens.

Contract version 22 appends `Frame.lens_surf[10]`, `lens_meta`, `lens_meta2`,
and `lens_meta3`, growing `Frame` 496 -> 704 B. CPU and Metal run the same
trace; the CPU uses `double`, Metal `float`, so `gpu_parity` pins a bounded
mean difference rather than bit equality for the glass path.

## 7. C4 — view camera (optional)

If we want the reference's "navigate the viewport, then transfer to the
camera" workflow, add a transient `ViewCamera` in the shell:

- orbit / pan / dolly with mouse drags and scroll, no document write;
- `Lock to render camera` toggle (default on, so today's behavior is
  unchanged);
- `Apply view to render camera` writes `position`/`target`/`up` in one
  document edit and restarts once;
- the image draws a "view camera" badge when unlocked.

This is view state, not scene state, and is not in the fingerprint. It is
optional because the app currently has no mouse navigation; the bottom bar
does not depend on it.

## 8. Import, export, format

- `import_lxo.py` already writes `position`, `target`, `fov`,
  `focalLength`, `filmWidth`, `fStop`, `focusDistance`. C0 adds nothing it
  must change; it should write `up` only if the LXO rotation gives a stable
  up vector distinct from `+Y` (the fixture does not; keep the default).
- The importer should set `KernelSettings.camera` to the imported camera's
  name so the selection is explicit rather than relying on "first".
- `.mrx` is channel-generic; the new `up`/`camera` channels round-trip with
  no format bump. The writer already emits the synthetic `output` channel.
- Export keeps the camera selector and all camera channels; no vendor ids
  or ordinals leak into the document.
- `tetopath inspect` should print the resolved camera (name, position,
  target, fov, f-stop) so the headless path can assert selection.

## 9. Gates

New `tests/camera_smoke.cpp` (CPU-only, headless):

- selector: empty → first; named → that camera; missing name → error;
  duplicate names → error; no camera → default; selector change moves the
  live fingerprint.
- basis: standard yaw/pitch; `up` hint non-orthogonal; parallel up → plan
  error; `position == target` → plan error.
- projection: center pixel ray equals `fwd`; vertical edge angle equals
  `fov/2`; horizontal edge angle equals `atan(tan(fov/2)·aspect)`.
- DOF: `fStop = 0` is bit-identical to the current pinhole path; focus
  distance only changes blur, not the pinhole framing; zero/negative
  `focusDistance` with `fStop > 0` fails; `focalLength <= 0` with
  `fStop > 0` fails.
- Lens distortion: `lensDistortion = 0` is an exact identity; the center is
  pinned; `k = 1` doubles the image-corner radius; `k = -0.5` halves it; the
  radial scale is monotonic; values outside `-1..1` or non-finite fail loudly;
  `gpu_parity` renders zero (bit-identical) and barrel (CPU == Metal).
- Near/far clip: both `0` keeps the ray unbounded and bit-identical; the
  interval divides depth by the view cosine and subtracts the near offset; a
  near-only, far-only, and perpendicular-ray case; negative/non-finite values
  and `far <= near` fail loudly; the view override disables both; `gpu_parity`
  renders near-clipped and far-clipped scenes CPU == Metal.
- Optical vignette: defaults `0` / `1` leave the barrel unbounded and
  bit-identical; an on-axis sample passes; an outward rim sample misses the
  opening; a wider barrel keeps it; a perpendicular ray is not tested;
  negative/non-finite values fail loudly; an active clip without `fStop > 0`
  or under orthographic projection fails; the view override restores the
  defaults; `gpu_parity` renders a two-aperture case CPU == Metal.
- Seidel set: all-zero flag is an exact no-op; the corner has unit normalized
  field radius; spherical follows `ρ²` and is the only on-axis term; coma
  vanishes on axis and has the 3:1 tangential/sagittal rim; astigmatism moves
  the two rim axes oppositely; field curvature leaves the axial focus alone
  and moves the corner to half the axial distance at `+1`; coefficients
  outside `-1..1` or non-finite fail loudly; an active set without
  `fStop > 0` or under orthographic projection fails; the view override
  clears the flag and coefficients; `gpu_parity` pins the zero flag
  bit-identical, the combined case CPU == Metal, and a wide-aperture
  field-curvature case (the default f/2.8 lens makes the focus shift
  sub-pixel, so the curvature gate opens the lens).
- aperture edge + obstruction: zero defaults are bit-identical; a soft rim
  changes the defocused image; a central obstruction changes it and is a
  loud plan error on a polygon; `gpu_parity` pins zero bit-identical and
  renders soft-rim and obstruction cases CPU == Metal.
- realistic lens: `lensPreset` resolves the 100 mm/85 mm Petzval (9 surfaces,
  EFL ≈ 100.1/85.1 mm, stop index 3); `Off` is the inert preset; an unknown
  name is a loud plan error; the focus solve returns the paraxial extension
  and rejects a request closer than the minimum focus; the fixed-Jacobian
  solve lands within a micrometre; the center ray is `fwd`; a film corner
  leaves the front element toward the matching world direction; `realisticLens`
  off leaves the thin-lens image bit-identical; orthographic projection,
  `lensDistortion`, the Seidel set, and the optical vignette are loud errors
  while it is on; the view override turns it off; `gpu_parity` renders a
  defocused Petzval case CPU ≈ Metal.
- C1 host helpers (`teto-app` unit tests): horizontal FOV round-trips through
  focal length (including pixel aspect), the vertical-FOV hint matches the
  renderer's sensor fit, the frame distance fits the narrower axis, the focus
  distance is the view-axis projection of the picked point, and the letterbox
  rect preserves the frame aspect.
- form: read/write/clamp for every row, linked-channel refusal, missing
  camera refusal, reset to defaults, unknown camera name, and a write that
  changes the fingerprint.
- `filmWidth` is accepted and round-trips but does not change the C0 image
  (documented metadata).

Existing gates to extend:

| Gate | Addition |
|---|---|
| `gpu_parity` | camera-basis case (yaw/pitch/roll), DOF-on case, selector case; CPU vs Metal within the existing tolerance |
| `render_smoke` | fov 90 edge ray, pinhole identity, focus-only blur delta |
| `live_smoke` | editing `position`/`fov` restarts; editing `up` restarts |
| `roundtrip_smoke` | `up` and `KernelSettings.camera` survive |
| `meshio_smoke` | imported camera resolves by name |
| `settings_smoke` | no change; the camera form is a separate model |

Manual gate: launch, select the `Camera` tab beside `Kernel`, edit
position/FOV/F-stop, watch the image restart with `· item#N`; switch cameras
with two `Camera` items; reset; tab through the section; confirm the pane
reports `pinhole` at `fStop = 0`.

## 10. Phases

| Phase | Scope | Status |
|---|---|---|
| C0 | selection, `up`, basis errors, camera form, Camera tab beside Kernel | core landed 2026-10-30; Teto host tab pending |
| C1 | focus pick, frame selected/all, horizontal-FOV field | host helpers landed 2026-11-08 |
| C2 | orthographic + lens shift | landed |
| C3 | aperture aspect/blades/rotation/roundedness | landed |
| C3b | radial lens distortion (`lensDistortion`, CPU + Metal) | landed 2026-11-05 |
| C3c | near/far clip (`nearClipDepth` / `farClipDepth`, CPU + Metal) | landed 2026-11-05 |
| C3d | optical vignette (`opticalVignetteDistance` / `opticalVignetteScale`, CPU + Metal) | landed 2026-11-05 |
| C3e | Seidel aberration set (`seidelAberrations` + spherical/coma/astigmatism/field curvature, CPU + Metal) | landed 2026-11-05 |
| C3f | aperture edge + central obstruction (`apertureEdge` / `centralObstruction`, CPU + Metal) | landed 2026-11-08 |
| C4 | optional view camera + apply view | optional |
| Phase F | panoramic/fisheye, corner/spherical distortion, realistic lens presets, stereo, motion blur | `14-quality-roadmap.md` §8; not this page |

Out of scope for this plan: camera motion blur (a transport/time change),
camera visibility masks, baking/OSL cameras, custom aperture maps, physical
lens-prescription simulation, and per-camera render outputs.

## 11. Open questions

- **FOV vs focal length authority.** C0 keeps `fov` canonical and treats
  `focalLength`/`filmWidth` as physical metadata. The Teto host keeps focal
  length canonical instead and derives both FOV views from it; editing the
  horizontal FOV solves focal length. A future engine-wide inversion would
  still be a behavior change for every imported scene, so it stays out of C1.
- **Sensor fit.** `filmWidth` is dead today. Do we add `filmHeight` and a
  `sensorFit` enum (`Horizontal`/`Vertical`/`Fill`/`Crop`), or delete the
  film channels and keep FOV only? The reference exposes both; our importer
  writes both.
- **Selector location.** `KernelSettings.camera` is the smallest change.
  A dedicated `RenderSettings`/`Output` item would be cleaner once outputs
  multiply, but it is a format addition.
- **Default when multiple cameras exist.** C0 picks the first to preserve
  behavior. An explicit error would be more honest but breaks scenes that
  carry stray cameras.
- **Ortho DOF.** Error on `fStop > 0` in ortho, or ignore with a status
  warning? Error is consistent with the "unknown mode fails loudly" rule.
- **View camera scope.** Is mouse navigation wanted at all, or is the
  camera form enough for this app? C4 stays optional until the answer.
- **Focus pick in an empty scene.** Leave the value, or set it to the far
  clip? Leave it and report "no hit".
