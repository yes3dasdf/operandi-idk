# 27 — 3D viewport navigation

**Status:** landed 2026-10-28. Core + AppKit seam + preferences + gate
(`tests/viewport_smoke`, 148 checks).
**Sources:** own design. The render-camera contract is
`25-render-camera.md`; the AppKit/worker seam is
`../architecture/01-standalone-shell.md` §2; the transient camera override is
`include/tetopath/camera_override.h` and `EnginePlan` (`include/tetopath/plan.h`);
the preview cadence is `23-progressive-publish.md`.

This page defines the navigation layer for the 3D viewport: the exact macOS
bindings, the virtual trackball math, pivot and framing rules, pan/zoom
contracts, clickable tools, preference persistence, and the renderer handoff.
Navigation is *view state*. It never edits scene geometry or the production
`Camera` item unless the user explicitly chooses **Apply view**.

## 1. Required default map (macOS)

Option (⌥) is the navigation modifier. Command (⌘) is never substituted; a
`⌘`-modified chord fails closed to `kNone` and reaches the responder chain.

| Input | Action | `NavAction` |
|---|---|---|
| ⌥ + left drag | free virtual-trackball rotation | `kTrackball` |
| ⇧⌥ + left drag | pan parallel to the image plane | `kPan` |
| ⌃⌥ + left drag | cursor-centred dolly | `kZoomDrag` |
| ⌥ + middle drag | roll/bank around the viewing axis | `kRoll` |
| ⇧⌥ + right drag | roll alternative (no-middle-button device) | `kRoll` |
| ⌥ + right drag | inertial rotation (release momentum) | `kInertialRotate` |
| wheel | cursor-centred zoom | `kWheelZoom` |
| two-finger scroll | pan (precise deltas) | `kPan` |
| pinch | cursor-centred zoom | `kWheelZoom` |
| A | frame all visible objects | `kFrameAll` |
| ⇧A | frame the selection | `kFrameSelected` |
| G | centre the view on the point under the cursor | `kCenterCursor` |
| . | zoom in | `kZoomIn` |
| , | zoom out | `kZoomOut` |
| ⇧/ | restore an upright horizon | `kRestoreHorizon` |
| / | toggle continuous spin | `kToggleSpin` |
| P | toggle perspective / orthographic | `kToggleProjection` |
| 0 | reset the view to the render camera | `kResetView` |
| — | apply the view to the document camera (button/menu only) | `kApplyView` |

Bindings match the full modifier mask exactly. That is why plain LMB remains a
selection click, and why ⌥RMB (inertia) and ⇧⌥RMB (roll) cannot collide. The
input map is data, not a chain of `if` statements.

## 2. Layers

```
NSEvent ──► RenderView (Cocoa → button/modifier/u/v/dt)
              │
              ├─ NavInputMap(settings) ──► NavAction
              │
              └─ ViewportSession ──► ViewCamera + ViewportGeometry
                                       │
                                       └─ CameraOverride ──► EnginePlan / GPU
```

- `include/tetopath/viewport.h` / `src/core/viewport.cpp` are portable C++ and
  hold all math and binding decisions. They do not include Cocoa.
- `src/app/shell.mm` only translates events, draws the overlays, and owns the
  AppKit preference window. No camera math lives in a UI control.
- One `ViewportSession` is shared by every 3D view. All results are derived
  from the current aspect and render-camera snapshot, so additional views get
  identical behavior rather than a second input handler.
- `ViewportGeometry` is built from the same `EnginePlan` the CPU and Metal
  paths consume. Picks and framing therefore include subdivision, baked mesh
  transforms, and displacement.

## 3. Camera model

`ViewCamera` stores `position`, `target`, `up`, `ortho`, `fov` (vertical), and
`ortho_width`. The basis is `forward = normalize(target - position)`,
`right = normalize(cross(forward, up_hint))`, and `up = cross(right, forward)`.
A degenerate up hint falls back to `-Z` or `+X` so a top/bottom view can never
produce a NaN basis.

`ray(u,v)` and `project(point)` use the same perspective/orthographic
contract, with `u` right and `v` up. Picking and cursor-centred zoom therefore
agree with the rendered image.

### 3.1 Pan

Pan translates both `position` and `target` by
`right * (-dx_px * units_per_px) + up * (-dy_px * units_per_px)`, where the
scale is the ortho width or `2 * distance * tan(fov/2)` per viewport height.
Orientation and target distance are invariant. `pan_speed` scales the
translation only.

### 3.2 Dolly (not lens zoom)

Zoom moves the eye toward or away from the navigation pivot. With factor `f`
the eye and target become `pivot + (point - pivot) * f`; the viewing
direction and `fov` are unchanged. This is a true dolly: composition changes
without a lens change. Clamping uses `min_distance` / `max_distance`.
`inverted_zoom` flips the direction; `zoom_speed` scales the step.

Wheel and pinch input applies 70 % of its step immediately and settles the
remaining 30 % over the next ticks, so the view is responsive but not steppy.
`/` and `,` use the same cursor-centred dolly path.

### 3.3 Orthographic projection

Entering ortho keeps the current apparent width
(`2 * distance * tan(fov/2) * aspect`) so the switch does not jump. Dolly
scales `ortho_width` by the same factor around the pivot; because both the
width and the eye offset scale together, the point under the cursor remains
fixed. The camera distance remains a depth placement, not a framing parameter.

## 4. Virtual trackball

The trackball is an arcball, not a yaw/pitch orbit.

1. The pointer is mapped to a virtual sphere:
   `x = (2u-1) * aspect`, `y = 2v-1`, `z = sqrt(r² - x² - y²)` with `r = 0.9`
   in half-viewport-height units. The sphere is circular in pixels; outside
   the sphere the point is projected onto the rim (stable, no divide by zero).
2. Each drag segment uses the great-circle rotation between the previous and
   current sphere vectors: `axis = cross(v0, v1)`,
   `angle = atan2(|axis|, dot(v0, v1))`.
3. The sphere axis is screen-space; it is converted to the equivalent world
   axis through `right`, `up`, and `-forward`. This matters: treating a screen
   axis as a world axis silently turns the ball into a world-yaw/world-pitch
   orbit and makes edge drags behave incorrectly. Only the horizontal screen
   component is inverted before conversion: a right drag orbits the camera left
   so the model turns right, while the vertical orbit (camera moves up when the
   pointer moves up) and roll keep their established directions.
4. A quaternion rotates the forward vector, the eye offset from the pivot, and
   the up vector. The camera therefore rolls when the pointer rolls around the
   ball. The horizon is **not** forced upright during trackball operation.
5. Sensitivity multiplies the angle only; direction and the fixed pivot are
   preserved. Opposite sphere vectors use a deterministic perpendicular axis
   instead of dividing by zero, so there are no flips.
6. The pivot distance is re-derived from the unrotated distance each segment,
   keeping the subject the same size during rotation.

`restore_horizon` projects world up onto the plane perpendicular to forward
and uses `-Z`/`+X` only when looking exactly along world up. It is available on
⇧/ and is also the optional `horizon_lock` applied *after* a drag, never
during it.

### 4.1 Roll

⌥ + middle drag rotates `up` around the current forward axis by
`dx_px * 0.0045` radians. Forward and position are unchanged. The no-middle
alternative is ⇧⌥ + right drag; both are ordinary bindings, so either can be
remapped.

### 4.2 Inertia and spin

The drag records its last world axis and angular speed. On release,
`kInertialRotate` (⌥RMB) always starts momentum; `kTrackball` starts it only
when `trackball_inertia` is enabled. Momentum continues about the drag pivot
and decays as `speed *= exp(-damping * dt)`, stopping below `0.02 rad/s`.
`inertia` scales the release velocity. Continuous spin (`/`) rotates about
world Y around the current pivot at `spin_speed` rad/s and is independent of
the pointer. Both are advanced by the 60 Hz navigation clock.

## 5. Pivot and focus

Pivot selection is deterministic and pinned at drag start:

1. An explicit pivot (set with G, an ⌥-click on geometry, or framing) wins.
2. Otherwise, when `orbit_around_selection` is on and objects are selected,
   the selected bounding-box centre wins.
3. Otherwise, the stable look-at target wins. Deliberately using the surface
   point under the pointer as the no-selection orbit pivot would make a drag
   jump whenever it starts over an object edge.

`active_pivot()` is fixed for the whole drag. A subtle amber ring/cross is
drawn at the projected pivot while navigating or when an explicit pivot
exists. `frame_all`/`frame_selected` set the explicit pivot to the fitted
centre. `center_under_cursor` (G) moves the target to the picked point (or the
view-plane point under the cursor when the ray misses geometry) without
changing the viewing direction or distance.

Cursor-centred zoom uses the picked point under the pointer when
`cursor_centered_zoom` is on; otherwise it uses the target. A drag pins that
point once, so zoom cannot drift to a different pivot mid-gesture.

## 6. Standard views, framing, projection

`StandardView` provides Front/Back/Left/Right/Top/Bottom/Isometric. Each keeps
the current pivot and distance and replaces only the viewing direction and a
consistent up hint (`-Z` for Top, `+Z` for Bottom). `frame_all` and
`frame_selected` fit bounded objects with a 1.18 margin, clamp to the distance
range, and keep the current direction.

`toggle_projection` switches perspective ↔ orthographic while preserving
apparent size. The toolbar label reflects the state (`Persp`/`Ortho`). An XYZ
orientation gizmo is drawn from the live camera basis, and the standard-view
buttons plus the View menu are always available.

## 7. Clickable controls

The viewport toolbar is drawn inside the render view:

| Row | Buttons |
|---|---|
| 1 | Orbit, Pan, Zoom, Frame, Frame Sel, Persp/Ortho, Reset, Apply |
| 2 | Spin/Stop, Front, Back, Left, Right, Top, Bottom, Iso |

Orbit/Pan/Zoom are modal tools: a plain left drag performs that action without
a modifier, and the active tool is highlighted. Escape returns to Select.
Modifier bindings always win over the active tool, so the required ⌥ map is
never blocked. A tool click/drag never selects an object and never changes the
pivot. Frame/Frame Sel/Projection/Reset/Apply/Spin and the standard views map
to the same `ViewportSession` commands as the keyboard and View menu.

## 8. Input handling rules

- **Click vs drag.** A navigation gesture is active from mouse-down. A plain
  click only selects if it moved less than 3 px and no navigation action
  began. A navigation drag therefore cannot select on release.
- **Priority.** Modifier navigation beats selection (and any future transform
  tool). ⌥-click without crossing the drag threshold sets the explicit pivot
  instead of selecting. ⌘ chords are not claimed.
- **Buttons.** Left, middle (button 2), and right have independent bindings.
  The default map includes a middle-button-free roll alternative.
- **Trackpad.** Precise scroll pans; a modified precise scroll (and plain
  Option scroll) falls back to wheel zoom so two-finger Option zoom works.
  `magnifyWithEvent:` maps pinch magnification to the same cursor dolly.
- **Keys.** The render view is the first responder. `a`/`A`, `g`, `.`/`,`,
  `/`/`?`, and `p` are consumed only through `NavInputMap`; other keys fall
  through to the exposure/display/live shortcuts or the responder chain.
  macOS delivers ⇧/ as `?`, so the map has an explicit shifted-slash fallback.
- **Every viewport.** The single session is view-agnostic; the AppKit view
  only contributes aspect and event coordinates, so a second 3D view would
  share the same map and preference file.

## 9. Preferences and persistence

`NavigationSettings` is persisted as
`~/Library/Application Support/tetopath/navigation.json`. App menu →
**Navigation Preferences…** edits the same fields:

| Group | Fields |
|---|---|
| Feel | `pan_speed`, `zoom_speed`, `trackball_sensitivity`, `inertia`, `damping`, `spin_speed` |
| Limits | `min_distance`, `max_distance` |
| Behavior | `inverted_zoom`, `cursor_centered_zoom`, `horizon_lock`, `orbit_around_selection`, `trackball_inertia` |
| Bindings | action × input kind × button × modifier mask × key |

The file is written atomically on close and on app termination. Missing files
use the documented defaults; malformed JSON is rejected rather than silently
half-applied, and numeric values are clamped to safe ranges (distance range is
reordered if authored backwards). Bindings are parsed strictly; an entry with
no key or no button is dropped.

## 10. Renderer handoff

While the view is free (`free_view() == true`), the AppKit seam passes
`ViewCamera::override()` through `SupervisorConfig.camera_override`. The
renderer uses that eye/target/up/projection and disables DOF for the transient
view. The document `Camera` item is untouched.

Navigation marks a preview restart (1 spp) at roughly 90 ms intervals and a
full-quality refine after release/momentum settles. Camera changes never enter
the live-scene fingerprint, so the navigation clock owns those restarts.
**Apply view** is the only path that writes `Camera.position/target/up/
projection/orthoWidth`; **Reset view** drops the free view and re-locks to the
document camera.

## 11. Validation

`tests/viewport_smoke` is the headless gate (148 checks). It covers:

- every required default binding, including the ⌘-is-never-Option rule;
- modifier text and round-trip preference persistence;
- camera basis/ray/projection and `CameraOverride` plan propagation;
- pan orientation/distance invariance and speed scaling;
- true arcball rotation, pivot distance, roll, finite bases, no forced
  horizon, sensitivity scaling;
- explicit and selection-derived pivots pinned through a drag;
- cursor-centred wheel zoom (the cursor point projects to the same pixel);
- dolly vs lens, inversion, min/max distance, drag zoom, roll;
- framing, selection, all standard views, projection toggle, horizon restore;
- inertia damping, continuous spin, and optional horizon lock;
- Apply view writes the document; navigation alone leaves the document text
  byte-identical.

The AppKit layer is exercised by compiling `shell.mm`, launching the app, and
using the toolbar/keyboard surface; the portable gate owns every binding and
camera assertion so behavior cannot regress behind a visual-only change.

## Open questions

1. Modifier remapping is data-complete, but the preference window currently
   renders the default binding rows. A future editor should add/remove rows and
   detect collisions live.
2. A second 3D view shares one `ViewportSession` today. Per-view sessions would
   need their own free-view flags while sharing one settings file.
3. Region render, safe-frame guides, and axis-constrained pan are out of scope
   for this slice.
