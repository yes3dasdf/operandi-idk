# 31 — Modeling tools: surface focus, pivots, components, transforms

**Status:** landed 2026-10-28.
**Context:** `27-viewport-navigation.md` (camera/pivot input map),
`12-mesh-intake.md` (baked triangle contract), `28-lighting-lab.md` (the
separate history pattern this reuses).
**Claim:** tetopath gains surface-aware focus, component selection, and W/E/R
transforms without changing or re-binding the existing navigation gestures.

## 1. Non-negotiables

1. The Option-based navigation map is untouched. Modifier drags win over every
   modeling input; the render view checks the navigation map before the surface
   focus tool, the gizmo, light markers, or selection.
2. A pivot change never moves the camera and never edits the document. Focus,
   framing, and approach are separate commands with separate outcomes.
3. Object tracking and modeling only start from an explicit click on a gizmo or
   a modeling tool. A navigation drag can never become a transform.
4. The mesh contract is triangles. “Face” selection is baked triangle selection;
   there is no invented polygon mode for the imported n-gon cage.

   This rule governs the AppKit surface described on this page. It does not
   govern the teto editor viewport, where a facet is a real n-gon and Polygon
   mode is honest; that viewport is the one visible modeling surface in
   `Teto.app` (`47-teto-polygon-editor.md` section 2.6).

## 2. Surface focus and pivots

`ViewportSession::surface_at()` and `set_pivot_from_surface()` perform a strict
ray/mesh query. A miss leaves both the pivot and the camera exactly as they were
and reports failure; there is no view-plane fallback. `set_pivot_at()` keeps the
view-plane fallback for the older G / Option-click behaviour, so “surface
focus” and “centre on cursor” stay independent.

| Command | Camera | Pivot | Document |
|---|---|---|---|
| Set Pivot to Cursor Hit | unchanged | surface hit, or unchanged on a miss | unchanged |
| Focus Selection (Pivot Only) | unchanged | component centre or object bounds centre | unchanged |
| Frame Selection / Frame All | fit bounds | bounds centre | unchanged |
| Move Closer to Pivot | moves along the current view direction | unchanged | unchanged |
| Align View to Surface | faces the hit normal | surface hit | unchanged |
| Reset Pivot | unchanged | back to the view target | unchanged |

The optional move-closer uses `ModelingSettings.focus_distance` and clamps to
`min_focus_distance` (never below `1e-4`), so the eye cannot cross the surface.
Align View to Surface is command-only; it never runs as a side effect of a
focus click.

The pivot is stored on the viewport session, separately from every object’s
placement channels. `pivot_persist` controls whether a selection change clears
it; the marker is drawn only when `show_pivot_marker` is on.

## 3. Component selection

`ViewportGeometry::component_meshes()` derives topology lazily from the baked
world-space triangles, so it sees subdivision, displacement, and mesh
transforms exactly as the renderer does.

- **Vertex:** welded by exact baked position. Duplicate triangle corners at the
  same position are one pickable vertex.
- **Edge:** one unique undirected edge per shared triangle edge. The two
  triangle corners are stored once.
- **Face:** one baked triangle, with its three welded vertex ids and edge ids.

Selection changes switch the selected object to the component’s owner; focus
and frame use the component centre (vertex position, edge midpoint, triangle
centroid) or the enclosing object bounds for multi-object selection.

Component transform editing is intentionally not implemented. The transform
session edits object placement channels; a component gesture that silently moved
an entire object would be dishonest.

## 4. Transforms and gizmos

`TransformSession` (`include/tetopath/modeling.h`) owns one object gesture:

- **Move (W):** axis handles constrain to X/Y/Z; plane handles constrain to
  XY/YZ/XZ; a plane-handle drag projects the cursor ray onto the pivot plane.
- **Rotate (E):** three axis rings. The angle is the cursor’s angle around the
  pivot’s projected screen position, not the pivot’s direction from the camera.
  A free view-axis ring is drawn for orientation but axis rings are the hit
  targets.
- **Scale (R):** axis handles scale one axis; the centre square scales
  uniformly.

Escape cancels and restores the captured pre-gesture channels. Return confirms;
releasing the mouse confirms as one gesture. Cancel is a true restore, not an
inverse transform. The numeric HUD reports the live translation, Euler angle, or
scale factor and marks snapped values.

The AppKit seam orders a plain left click as: toolbar button → navigation
modifier/tool → surface focus tool → gizmo handle → light marker → selection.
Only the gizmo branch starts a transform.

## 5. Snapping

`ModelingSettings.snap_enabled` is the persistent toolbar/menu toggle. Holding
Shift during a transform enables snapping temporarily; Shift is never a
navigation modifier for modeling.

Defaults are 15° rotation and 0.1 scale. Supported targets are grid, welded
vertex, shared edge, surface, object origin, and the active pivot. Snapping is
computed before the transform is applied, so the snapped value drives the actual
channel write rather than only the readout. Surface snapping can optionally
align a single `MeshRef` to the target normal (`snap_align_normal`).

## 6. History

`ModelingHistory` is a full-scene snapshot stack with a 64-step limit. A
confirmed transform records exactly one step; a cancelled gesture records none.
It is separate from the lighting history so neither feature has to understand
the other’s edits.

The shell keeps `last_edit_family` (lighting or modeling) and routes Edit ▸
Undo/Redo to that family first, falling back to the other family only when the
preferred stack has no step. Undo/redo cancels any live gesture, refreshes the
geometry snapshot, and repaints the panels.

## 7. Preferences

`Application Support/tetopath/modeling.json` persists:

- selection mode, snap toggle and targets;
- grid size, angle increment, scale increment;
- focus distance and safe minimum;
- surface-normal alignment and pivot-marker/persistence flags;
- the W/E/R shortcut characters (empty disables a shortcut).

The Modeling Preferences window edits the same values. ⌘R is the manual render;
plain R is Scale, so the old render binding moved to the command chord.

## 8. Gates

`tests/modeling_smoke.cpp` (124 checks) covers:

- strict surface hits and misses; pivot changes leave camera and mesh untouched;
- approach distance clamping and explicit align-to-surface;
- focus versus frame versus frame-all;
- welded vertex, shared edge, and baked triangle picks and centres;
- free/axis move, cancel restore, confirm + undo/redo;
- grid/vertex/edge/surface snapping changing the applied value;
- rotation-axis math and 15° snapping; uniform/axis scale and 0.1 snapping;
- preference round-trip and independent history.

`tests/viewport_smoke.cpp` remains the navigation gate (148 checks). The app
target adds the modeling strip, HUD, preferences window, and menu routing.

## 9. Limits

- Component transforms are not exposed.
- Snapping targets are bounded by the baked geometry snapshot; there is no
  live cage/crease snapping.
- The transform session edits object placement only. Sphere exposes its centre,
  Plane its height; unsupported axes are omitted rather than faked.
- Undo/redo is one gesture per step, not a per-field edit log.
