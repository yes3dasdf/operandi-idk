# Cloth brush and Cloth Filter — phase plan

**Status:** planned 2026-12-20. Documentation only; no cloth code exists in
Operandi yet. The `operandi-idk` checkout already has unrelated uncommitted
changes; keep them out of the cloth work.
**Scope:** port Blender's sculpt Cloth brush (eight deform modes, PBD
constraint solver, simulation areas, plane/radial force falloff, collision)
and the Cloth Filter (Gravity, Inflate, Expand, Pinch, Scale) from the Blender
fork at commit `7f422d1ccdcf` into Operandi as native Rust tools that follow
Operandi's stroke, undo and settings rules.
**Source maps:** `../blender/docs/maps/cloth-brush.csv` (116 code-map rows)
and `../blender/docs/maps/cloth-brush-flow.csv` (24 runtime steps), measured
at the same commit. The implementation is almost all in
`source/blender/editors/sculpt_paint/mesh/sculpt_cloth.cc` (2574 lines) and
`sculpt_cloth.hh`, with hooks in `sculpt.cc`, `paint_stroke.cc`,
`paint_cursor.cc`, `blenkernel/intern/brush.cc`, `DNA_brush_enums.h`,
`DNA_brush_types.h`, `rna_brush.cc` and the Python UI.
**Branch/worktree:** start implementation on a new `sculpt-cloth` branch from
`main` with `scripts/new-worktree.sh sculpt-cloth`. Do not build or test in
the dirty `operandi-idk` checkout or in `../Operandi-merge-check`. Do not
commit or push without the maintainer's OK.

This is a working plan, not a parity claim. New behaviour is provisional
until its guide page and tests land with it (UIC-300).

## 1. What the Blender code does

The Cloth brush is a small position-based dynamics (PBD) cloth simulation
driven by the sculpt brush. Each simulation step does:

1. **Choose the simulation region.** LOCAL is a sphere fixed around the
   stroke-start point, radius `initial_radius × (1 + cloth_sim_limit)`.
   GLOBAL is every PBVH leaf node. DYNAMIC is a sphere around the current
   cursor, radius `radius × (1 + cloth_sim_limit)`.
2. **Build constraints once per node/region.** STRUCTURAL constraints link
   each visible vertex to its one-ring neighbours (deduplicated edges, rest
   length from initial/persistent positions). SOFTBODY constraints exist
   when `cloth_constraint_softbody_strength > 0`. DEFORMATION constraints
   pull vertices toward per-vertex targets for GRAB and SNAKE_HOOK, and for
   other brushes whose `deform_target` is `CLOTH_SIM`. PIN constraints hold
   vertices against `init_pos` when `use_cloth_pin_simulation_boundary` is on.
3. **Store current positions, activate nodes, apply brush forces.**
   - Drag: force along the cursor's last movement.
   - Push: force along the surface normal (pushed in with the inverted
     direction).
   - Inflate: force along each vertex's normal.
   - Pinch Point: pull toward the cursor (or plane falloff axis).
   - Pinch Perpendicular: pull along local X/Z axes.
   - Expand: lengthen rest lengths (`length_constraint_tweak += factor ×
     0.01`).
   - Grab: set deformation targets `init_pos + grab_delta × factor`
     (strength 1, or a clamped falloff factor with plane falloff).
   - Snake Hook: set deformation targets `pos + grab_delta × factor`
     (strength = factor).
   Radial force falloff uses the brush curve; Plane falloff uses a falloff
   plane built from the brush local frame. Gravity is applied inside the
   force pass.
4. **Solve constraints.** Five PBD iterations over all constraints of active
   nodes: correction `(b − a) × 0.6 × (1 − rest_length / distance)`, with
   rest length adjusted by Expand tweaks. Structural and pin corrections are
   split between endpoints; deformation constraints are weighted by
   `deformation_strength`; softbody constraints blend toward `softbody_pos`
   by the softbody plasticity setting.
5. **Integrate, damp, collide, write back.** `pos += acceleration × factor ×
   0.01`; prev-position inertia/damping is applied; optional collision
   raycasts each vertex against collider BVHs (friction 0.35, surface offset
   0.005); the result is written to Mesh positions, multires grid positions
   or BMesh vertices.

The Cloth Filter reuses the same `SimulationData` and solver over the whole
mesh: invoke builds constraints for all nodes, each horizontal mouse drag
applies Gravity/Inflate/Expand/Pinch/Scale forces (or deformation targets for
Scale) and runs a simulation step, and release ends the undo step.

Brush settings and defaults (Blender DNA, RNA and UI):

| Setting | Values | Default |
|---|---|---|
| Deformation Type | Drag, Push, Grab, Pinch Point, Pinch Perpendicular, Inflate, Expand, Snake Hook | Drag |
| Force Falloff | Radial, Plane | Radial |
| Simulation Area | Local, Global, Dynamic | Local |
| Cloth Mass | 0.01..2 (RNA), force divided by mass | 1 |
| Cloth Damping | 0.01..1 | 0.01 |
| Simulation Limit | 0.1..10, multiple of brush radius | 2.5 |
| Simulation Falloff | 0..1, share of the limit used for the smooth falloff zone | 0.75 |
| Soft Body Plasticity | 0..1 | 0 |
| Pin Simulation Boundary | bool, flag2 bit | off |
| Enable Collision | bool, flag2 bit | off |

Named constants in `sculpt_cloth.cc`: 5 solver iterations, 0.6 displacement
factor, 0.01 time step, deformation strengths 0.1 (Grab), 0.35 (Snake Hook)
and 0.01 (non-cloth brushes targeting the cloth sim), Expand tweak 0.01,
collision friction 0.35 and offset 0.005, initial constraint reserve 100000.

Blender-specific plumbing that is **not** a portability requirement: PBVH
node masks across Mesh/Grids/BMesh, sculpt masks/auto-masking/face sets/
textures/region clipping, sculpt-mode gravity settings, the brush asset
system, stroke undo, and the `deform_target` escape hatch that lets Pose or
Boundary brushes drive the cloth sim. Operandi has its own equivalents or
does not have the feature yet; section 2 says what happens to each.

## 2. What Operandi has and what must change

Operandi is not structured like Blender's sculpt code, and the port should
fit Operandi's architecture instead of imitating PBVH.

- **Brushes.** `crates/operandi-core/src/sculpting/sculpt.rs` holds every
  brush in one `Stroke` machine: `begin` snapshots the target meshes, dabs or
  grabs edit a world-space copy of the points, `flush` writes only changed
  points to the scene for live preview, and `finish_sculpt_stroke` restores
  the press-time scene and dispatches one `Command::SculptStroke`
  (`SculptEdit`) so the stroke is one ordinary undoable edit. Brushes are
  `SculptBrush` variants with per-brush `BrushSettings` in `SculptSettings`,
  saved in the user data folder (not in scenes). The app side is
  `crates/operandi-app/src/sculpting/sculpt_ui.rs` (`LiveStroke`,
  `SculptState`, Tool Properties rows) and the viewport gesture code.
- **Mesh.** A mesh is a point list `Mesh.vertices` plus polygons; there is
  no PBVH, no BMesh, and topology helpers live in `Mesh::edges`,
  `geometry/topology_cache.rs` (`PointFaces`), etc. Multires is an item-level level stack
  and is not a separate sculpt topology in `Stroke`.
- **A stroke has no simulation state today.** `Stroke` edits points per dab
  and is discarded at release. Cloth needs a persistent `ClothSim` for the
  life of the stroke (constraints, previous positions, velocities,
  deformation targets). That state belongs in core, with the app only
  feeding cursor positions and reading live points back.

Mapping from Blender to Operandi:

| Blender | Operandi port |
|---|---|
| `SimulationData` (arrays per vertex, node states) | `ClothSim` in new `sculpting/sculpt_cloth.rs`, one per active target item, positions in world space like `Target.world` |
| PBVH leaf nodes and masks | Active-point sets grouped by a spatial bucket; constraint building and region activation use point buckets instead of PBVH nodes |
| STRUCTURAL / DEFORMATION / SOFTBODY / PIN constraints | Same four constraint kinds with the same solver maths |
| Mesh / Grids / BMesh force and write-back variants | One point/face mesh path first; no BMesh; multires checked in CB-7 |
| Hide, mask, auto-masking, face sets, textures, region clip | Not in Operandi yet; factors come from protected/frozen points (`Protection`), active falloff (`StrokeSetup::falloff`), Lock Borders/Corners and the cloth simulation falloff. Do not add rows for absent features |
| Scene gravity | No scene gravity exists; use a cloth Gravity amount against the world up axis (provisional, section 7) |
| Collision modifier + depsgraph BVH | Other visible mesh items in the scene, static at the stroke press (CB-5) |
| Cloth Filter operator | Separate `sculpt.clothFilter` tool backed by the same `ClothSim` (CB-6) |
| Eight cloth brush assets | One `SculptBrush::Cloth` with a Deformation Type row (provisional, section 7) |
| Spacing fixed to a 100 px clamp, always space-stroke | Cloth steps follow pointer travel in pixels, independent of brush radius (CB-3) |
| `deform_target = CLOTH_SIM` for Pose/Boundary | Out of scope for this plan; can be added later if wanted |

The existing user prefs (`Saved { sculpt: SculptSettings }`) are the only
saved settings involved. No new scene fields are needed for the brush,
filter, or static collision; keep the scene document format unchanged.

## 3. Fixed conventions for every phase

- **Licence and attribution.** Blender is GPL-2.0-or-later. Adapted maths
  goes in new code under `crates/operandi-core/src/sculpting/` with Blender's
  SPDX notice, an "Adapted from Blender `<paths>` at `7f422d1ccdcf`" line,
  and a `docs/DEPENDENCIES.md` entry. Reuse existing `sculpt_blender` helpers
  (plane, falloff curves) from their own module; do not paste Blender's PBVH,
  brush-asset, RNA or UI code.
- **One tool, one place.** New core logic lives in its own
  `sculpt_cloth.rs` (split into a `sculpt_cloth/` folder with small files
  if it outgrows a readable single file). Shared lists get at most one
  sorted line per registration. Functions stay under 150 code lines, and
  existing allowlisted giants are not extended.
- **Operations stay in core.** Simulation, constraint building, force rules,
  solver, collision checks and filter steps live in `operandi-core` and are
  testable headless. The app turns pointer events into steps, draws
  overlays and shows forms.
- **Settings are user prefs.** `ClothSettings` is embedded in
  `BrushSettings` with serde defaults; old prefs JSON loads unchanged and
  invalid values reset like other brush settings. Do not persist simulation
  state or brush settings in scenes.
- **Undo.** A cloth stroke and a Cloth Filter drag each preview by updating
  scene points through the existing flush path, then commit one
  `Command::SculptStroke` (`SculptEdit`, label "Cloth Stroke" / "Cloth
  Filter") at release. Cancel restores the press-time scene. Preview,
  committed result, undo/redo and save/reopen must agree.
- **Honest UI.** Rows use the shared form (`UIC-125`), are greyed with one
  named reason when inapplicable (`UIC-117`), and never shown as working
  no-ops. Every user-visible phase ships its User Guide page under
  `docs/guide/src/sculpting/` and updates `SUMMARY.md` (`UIC-300`). New
  icons come from the icon studio or are labelled as placeholders.
- **Fast drags.** Per-step cost is bounded by the affected region. LOCAL and
  DYNAMIC must not scan or rebuild the whole mesh per step; GLOBAL may build
  whole-mesh constraints once at the first step and then runs only over the
  active point set. Named constants for every tuning value, with the
  Blender source noted.
- **No unrelated work.** Do not change existing sculpt brushes, sculpt
  settings, scene serialization or other tools except where a shared list
  needs its one new sorted entry.

## 4. Phase map

| Phase | Goal | Depends on | Main acceptance gate |
|---|---|---|---|
| CB-0 | Settings types, ranges, defaults, prefs round-trip and module skeleton | — | Old prefs load; new settings round-trip; invalid values rejected; licence note recorded |
| CB-1 | Point-mesh `ClothSim`: constraints, PBD solver, integration, damping, falloff factors | CB-0 | Headless tests for all four constraints, inertia/damping and rest-length recovery; deterministic |
| CB-2 | All eight deform modes, plane/radial falloff, Local/Global/Dynamic areas, symmetry, gravity | CB-1 | Mode/falloff/area/symmetry tests on grid and sphere; points outside the area untouched |
| CB-3 | `SculptBrush::Cloth` stroke path: press, drag steps, live flush, one-step undo, cursor overlays | CB-2 | App tests: press/drag/release equals undo/redo/save; cancel restores; grab/snake hook follow cursor |
| CB-4 | Cloth button, Tool Properties rows, commands, icon, guide page | CB-3 | UI/command/row/icon tests; manual sculpt smoke; guide page exists |
| CB-5 | Collision against other visible mesh items | CB-4 | Collider pushes simulated points out; off is unchanged; transformed and multiple colliders work |
| CB-6 | `sculpt.clothFilter`: Gravity, Inflate, Expand, Pinch, Scale as a modal tool | CB-4 | Every filter mode, orientation/axis, zero drag, cancel and undo/redo/save tests; guide page |
| CB-7 | Performance, allocation/laziness, multires decision, speed guard | CB-3, CB-6 | Region-scaling tests, speed guard, measured numbers; multires supported or greyed with a reason |
| CB-8 | Docs, GUI QA checklist and full-tier verification | CB-0..CB-7 | Guide complete; GUI checklist passed; fmt, clippy, workspace tests green |

The first usable slice is CB-0 through CB-4: an undoable, configurable Cloth
brush with all eight deformation modes in the Sculpt tab. CB-5 (collision),
CB-6 (Cloth Filter), CB-7 (scale/multires) and CB-8 (QA) then complete it.
Each phase should land as its own reviewable change with its tests and guide
update.

## 5. Phase details

### CB-0 — Settings contract and module skeleton

**Goal:** one core settings model that saves and validates correctly, with
no behaviour yet.

**Changes**
- Add `crates/operandi-core/src/sculpting/sculpt_cloth.rs` (registered in
  `sculpting/mod.rs` and `sculpting/README.md`) with:
  - `ClothDeform` { Drag, Push, Grab, PinchPoint, PinchPerpendicular,
    Inflate, Expand, SnakeHook };
  - `ClothForceFalloff` { Radial, Plane };
  - `ClothSimArea` { Local, Global, Dynamic };
  - `ClothSettings`: deform type, force falloff, simulation area,
    `cloth_mass` (default 1, 0.01..=2), `cloth_damping` (0.01, 0.01..=1),
    `cloth_sim_limit` (2.5, 0.1..=10), `cloth_sim_falloff` (0.75, 0..=1),
    `cloth_constraint_softbody_strength` (0, 0..=1),
    `use_cloth_pin_simulation_boundary` (false), `use_cloth_collision`
    (false), `gravity` (1, 0..=2, provisional Operandi row);
  - `ClothFilterKind` { Gravity, Inflate, Expand, Pinch, Scale } and
    `ClothFilterSettings` (mass 0..=2 for the filter, damping 0..=1,
    collision flag, orientation Local/World/View, force axis X/Y/Z/X|Y|Z).
- Embed `pub cloth: ClothSettings` in `BrushSettings` (in
  `sculpting/sculpt.rs`) with `#[serde(default)]`, so `SculptSettings`,
  `Saved` in `sculpt_ui.rs` and the data-folder prefs file carry it with no
  format break.
- Extend `BrushSettings::validate` and the `SculptSettings::sanitized`
  fallback; an out-of-range or non-finite cloth value resets the cloth
  brush to defaults.
- Add the SPDX/adaptation header and `docs/DEPENDENCIES.md` entry.

**Done when**
- Unit tests cover enum serde names, defaults, round-trip, range rejection
  and prefs JSON written before cloth existed loading with defaults.
- `cargo test --locked --workspace -- cloth` passes; no scene format change.

### CB-1 — Cloth simulation core

**Goal:** a deterministic point-mesh PBD simulation in core, independent of
the app and of brush input modes.

**Changes**
- Define `ClothSim` holding, per target mesh: `pos`, `init_pos`, `init_no`,
  `prev_pos`, `last_iteration_pos`, `acceleration`, `deformation_pos`,
  `deformation_strength`, `rest_length_tweak`, `softbody_pos`, `constraints`,
  per-point state (uninitialized / inactive / active), and later
  `colliders`. Simulation works in world space, matching `Target.world`; the
  stroke layer maps the result back to item-local points.
- Constraint record and kinds: STRUCTURAL with endpoints and rest length,
  DEFORMATION with target and strength, SOFTBODY with a softbody target,
  PIN with a strength. Build structural constraints for a point only when
  its region is first needed: one-ring neighbours from the mesh's topology
  helpers, deduplicated undirected edges, degenerate edges skipped, rest
  length from the press-time base positions. Add softbody/pin/deformation
  constraints from settings and per-point factors at the same time.
- Solver and integration:
  - `CLOTH_SIMULATION_ITERATIONS = 5`,
    `CLOTH_SOLVER_DISPLACEMENT_FACTOR = 0.6`,
    `CLOTH_SIMULATION_TIME_STEP = 0.01`;
  - PBD pass over constraints touching active points, with the rest-length
    tweak, endpoint split, deformation weighting and softbody blend from
    section 1;
  - position integration with damping and previous-position inertia,
    simulation falloff scaling of the carried motion, acceleration cleared
    after each step;
  - no-op collision hook until CB-5; fixed world-up gravity vector (scaled
    by the gravity setting) applied over the active region during the
    force/integration path;
  - per-point factor from protected/frozen state and active falloff, zero
    outside the simulation falloff.
- Point state becomes active for a step via region buckets and inactive
  after write-back, so later steps only process what the region touches.
- Functions for constraints, forces, solver and filter can live in
  `sculpt_cloth/` submodules if one file gets unwieldy.

**Done when**
- Core tests on a grid, a sphere and a single edge: a stretched edge
  returns to rest length over iterations; pin holds; deformation pulls to
  target; softbody plasticity blends as expected; damping and inertia decay
  without force; motion outside the falloff is zero; protected/frozen
  points never move; degenerate edges and zero-length inputs are safe;
  repeated runs are bit-for-bit deterministic.
- One test uses a non-identity item transform and confirms world-space
  simulation maps back to the expected local points.

### CB-2 — Forces, falloff modes and simulation areas

**Goal:** all eight deform modes and all three area modes work in core and
are driven by a step description.

**Changes**
- Define a core step input: brush centre and previous centre (world), view
  direction, surface normal, brush radius, strength/pressure, `grab_delta`,
  and per-point brush weights from the tip curve, hardness, active falloff
  and protected state. The app will produce this from pointer state; tests
  can call it directly.
- Port the force rules for Drag, Push, Inflate, Pinch Point, Pinch
  Perpendicular, Expand, Grab and Snake Hook as listed in section 1. Push
  uses the brush's `offset` from the normal, radius, strength and pressure;
  Grab and Snake Hook update `deformation_pos`/`deformation_strength` and
  create DEFORMATION constraints for newly reached points (strengths 0.1
  and 0.35 by default; radial/plane variants match section 1).
- Port radial force falloff and Plane falloff. Build the falloff plane from
  the brush local frame using `sculpt_blender::plane`; compute signed plane
  distances for factors; keep plane construction in one helper shared by
  forces and the later overlay.
- Port simulation areas and `sim_falloff`:
  - LOCAL: fixed around the first press point, radius
    `initial_radius × (1 + sim_limit)`, constraints prebuilt around the
    initial point at stroke start;
  - GLOBAL: whole mesh, constraints prebuilt at the first step;
  - DYNAMIC: sphere around the current cursor, radius
    `radius × (1 + sim_limit)`.
  Inside the falloff start (`radius × (1 + sim_limit × sim_falloff)`) the
  weight is 1; it smoothsteps down to 0 at the limit radius. Constraints
  are added lazily for points newly covered by the area and never rebuilt.
- Symmetry: mirror the step centre, normal and grab delta for each active
  symmetry plane through the target's mirror transform (Operandi's
  `Symmetry` in `sculpt.rs`), driving the same simulation; mirrored regions
  are covered by LOCAL too.
- Public core entry points for the app: create/start the simulation for a
  stroke target, apply one step, check whether a step is needed, read live
  positions, and finish/discard.

**Done when**
- Table-driven tests cover every deform type and both force falloffs on a
  grid/sphere, asserting the expected direction and that untouched points
  stay put.
- Tests cover Local (outside sphere unchanged, constraints not built
  outside), Global (whole mesh answers), Dynamic (region follows cursor),
  symmetry, Expand lengthening rest lengths, plane falloff acting on one
  side only, zero grab delta doing nothing, and a step before any
  constraints existing.

### CB-3 — Stroke integration and brush behavior

**Goal:** `SculptBrush::Cloth` works as a live sculpt stroke with the same
undo, cancel and prefs behaviour as every other brush.

**Changes**
- Add `SculptBrush::Cloth` with command `sculpt.cloth` and every match arm
  in `sculpt.rs` (`ALL`/`every`, `label`, `command`, `description`,
  `defaults`, `kind`, `per_sample`, `ctrl_effect`, `uses_normal_mode`, etc.).
  Defaults come from `ClothSettings::default()`. `Cloth` is neither a dab
  offset brush nor a plain grab brush; give it its own classification so
  `Stroke` routes it to the cloth path.
- Give `Stroke` an optional cloth state (or a stroke-kind enum) created at
  `begin` from `StrokeSetup` and the active targets:
  - press snapshots targets as today, copies initial positions and normals,
    prebuilds LOCAL constraints when Local is selected, stores the press
    point as the initial location, and **does not deform** on press;
  - each cloth step applies one CB-2 step and marks changed points dirty in
    the targets so existing `flush` updates the scene and `edit()` still
    returns the press-to-release point changes;
  - `restore` still puts the scene back at cancel or before `SculptStroke`;
  - release commits one `Command::SculptStroke` labelled "Cloth Stroke";
    Esc/cancel restores and records nothing.
- App `sculpt_ui.rs`:
  - `LiveStroke` gets a cloth path. Cloth steps follow pointer travel in
    pixels (start with one simulation step per 10 px of cursor travel,
    independent of brush radius, matching Blender's fixed 100 px spacing
    clamp); holding still does not step. Off-mesh moves pause the stroke.
  - For Grab and Snake Hook modes, compute the world `grab_delta` from the
    press anchor in the camera-facing plane through the hit point, as Move
    does, and pass it to the cloth step instead of calling `grab_to`.
  - Ctrl at press reads as the inverted direction where the mode has one
    (Push, Drag, Inflate); Shift smoothing is not added for cloth.
  - Right-drag size and middle-drag strength continue to work through the
    existing size/adjust gestures.
- Cursor overlays in `sculpt_ui.rs::draw_sculpt_cursor` (and
  `view_overlays.rs` if needed): for Cloth draw the simulation limit rings
  (dashed at `radius × (1 + limit × sim_falloff)`, solid at
  `radius × (1 + limit)`) projected on the surface normal plane; turn the
  cursor/limit cue red when the pointer is outside a LOCAL limit; for Plane
  force falloff draw a short axis/normal preview in the brush frame.
- Register `sculpt.cloth` in `command_registry/commands/sculpt.rs`, parse it
  in `commands/command_line.rs`, answer it in `command_handlers.rs`
  (`sculpt_answers`), and expose it through `sculpt_ui.rs` so tests can
  activate it before CB-4's final toolbox/rows.

**Done when**
- App tests cover: Cloth press + drag + release is one undo step; undo, redo
  and save/reopen agree; cancel restores the press-time mesh; no change
  before the first step; off-mesh moves pause; Grab and Snake Hook follow
  cursor delta; LOCAL leaves far points untouched; protected/locked points
  stay fixed; old prefs load; existing sculpt tests are unchanged.

### CB-4 — Cloth tool in the Sculpt tab and Tool Properties

**Goal:** Cloth is a first-class Sculpt tool users can select, configure and
learn.

**Changes**
- Extend `Row` and `row_field` in `sculpt_ui.rs` with cloth rows: Deformation
  Type, Force Falloff, Simulation Area, Cloth Mass, Cloth Damping, Simulation
  Limit, Simulation Falloff, Soft Body Plasticity, Pin Simulation Boundary
  and Gravity; add matching `toolbox_rows(SculptBrush::Cloth)` order and
  form tests. Show ranges and units like the existing rows; grey inapplicable
  rows with a reason (for example plane-only or boundary-only values) rather
  than hiding them.
- Add Cloth to `crates/operandi-app/assets/forms/toolbox.sculpt.json` with a
  tooltip and icon. Add `Icon::SculptCloth` in `controls/icons.rs`, a studio
  render (`tools/icon-studio/icons/sculpt-cloth.opscene`) and `icons.txt`
  entry via `scripts/render-icons.sh --install`; if art cannot be approved
  yet, use a clearly labelled placeholder and say so in the PR. Update
  `sculpt_ui_tests.rs` icon/table assertions and `sculpt_answers` states.
- Make sure commands and command-line forms resolve:
  `sculpt.cloth`, `tool.set sculpt.cloth on|off|?`, and `sculpt.cloth` as a
  toggle, with tests in `command_line.rs` and the app command tests.
- Add `docs/guide/src/sculpting/cloth-brush.md` and its `SUMMARY.md` entry:
  how to pick Cloth, how each deformation type behaves, simulation areas and
  limits, plane/radial falloff, gravity, damping, mass, softbody/plasticity,
  boundary pin, what is not supported yet (masks/face sets/textures,
  multires status, collision until CB-5), and undo/cancel behavior.

**Done when**
- Row/default/gating tests, toolbox and icon tests, command and command-line
  tests pass; `scripts/check-fast.sh sculpt` is green; the guide page exists
  and matches the rows actually shown.
- Manual smoke in a QA build: every mode is reachable from the Sculpt tab
  and its rows edit the right setting.

### CB-5 — Collision with scene meshes

**Goal:** `Enable Collision` keeps the simulated cloth outside other visible
mesh objects.

**Changes**
- Build a collider list when the cloth stroke starts (and for the Cloth
  Filter at invoke): every visible mesh item in the scene except the active
  sculpt targets and hidden items, using its current world matrix and
  triangles. Animated or deforming colliders are treated as static at press
  (provisional; record in `SPECIFICATION_QUESTIONS.md`). Reuse existing
  scene spatial structures if suitable; otherwise a small BVH in
  `sculpt_cloth` with no new dependency.
- Port the collision resolve: for each active point after integration,
  cast a segment from `last_iteration_pos` to `pos` against colliders in
  world space; on the first hit, place the point on the hit plane with the
  friction factor and small surface offset from section 1. Add a raycast
  callback equivalent; skip degenerate segments and already-inside cases
  safely.
- Expose `Use Collision` on the Cloth brush form (already in
  `ClothSettings`), and use the same flag in the Cloth Filter settings.
- Add collision tests and update the guide page (what collides, static
  colliders, cost).

**Done when**
- Tests cover: a falling/expanding cloth stops on a plane; rotated and
  scaled collider transforms; two colliders; collision off leaves the
  result unchanged; active targets are not self-colliders; hidden and
  non-mesh items are ignored; undo/redo and save/reopen preserve the result.
- A 10k-point local stroke against a moderate collider stays within the
  speed budget set in CB-7.

### CB-6 — Cloth Filter

**Goal:** ship the Cloth Filter tool with Gravity, Inflate, Expand, Pinch
and Scale over the active meshes.

**Changes**
- Core filter module in `sculpt_cloth`:
  - `ClothFilterKind` and `ClothFilterSettings` from CB-0; gravity direction
    per orientation (Local, World, View) and force axis (X/Y/Z bits),
    matching Blender's filter: Gravity/Inflate/Pinch add forces, Expand
    tweaks rest lengths, Scale sets deformation targets that scale around
    the object origin and runs through DEFORMATION constraints.
  - Invoke creates a full-mesh `ClothSim` (constraints over all points,
    mass/damping from the filter settings, softbody off, collision per
    setting, pinch point from the surface point under the press with a
    fallback to the median active point). Each drag step stores current
    positions, applies the filter forces/targets to all active points, and
    runs one simulation step.
- App tool in `sculpt_ui.rs` / a small filter file: a `sculpt.clothFilter`
  tool state separate from `SculptBrush` (no radius/tip). Tool Properties
  rows: Type, Mass, Damping, Orientation, Force Axis, Use Collisions, plus
  drag strength feedback. Add the toolbox button, icon
  (`sculpt-cloth-filter`, studio render or labelled placeholder), command
  registration and command-line parsing, and answer handlers.
- Gesture: primary press on the mesh starts the filter; horizontal pointer
  movement (direction and distance) sets the filter strength as in Blender's
  modal; release commits one `SculptStroke`-style undo step labelled "Cloth
  Filter"; Esc cancels and restores the press-time scene. Right/middle
  viewport gestures keep their normal behavior when not filtering.
- `Use Face Sets` from Blender's operator is **not** shown because Operandi
  has no face sets; note it in `SPECIFICATION_QUESTIONS.md`. Gravity uses
  the same provisional world-up gravity constant as the brush.
- Add `docs/guide/src/sculpting/cloth-filter.md` and its `SUMMARY.md` entry.

**Done when**
- Core tests cover each filter kind on a grid/sphere: gravity moves along
  the expected axis/orientation; Inflate expands along normals; Expand
  lengthens rest lengths and grows the mesh; Pinch pulls toward the pinch
  point; Scale scales around the origin; zero drag changes nothing; cancel
  restores; undo/redo/save/reopen agree; multiple active meshes all filter.
- UI and command tests cover selection, rows, icons and command-line forms.

### CB-7 — Scale, multires and performance

**Goal:** make cloth usable on real sculpt meshes, with measured limits and
an honest multires answer.

**Changes**
- Build a spatial bucket index once per stroke (or reuse the existing point
  `Grid` approach from `sculpt.rs`): each bucket stores its point indices
  and, lazily, the constraints owned by those points. LOCAL/DYNAMIC steps
  visit only buckets/spheres and constraints they need; GLOBAL builds once
  and then visits active points only. No whole-mesh allocation, normal
  recompute or constraint scan per LOCAL/DYNAMIC step.
- Keep hot loops allocation-free by reusing scratch buffers; store
  constraints compactly and validate precision on the CB-1/CB-2 tests.
  Release sim state promptly when a stroke or filter ends or is cancelled.
- Check multires: run Cloth on an item with multiresolution levels. If it
  sculpts the base mesh without losing detail, keep it supported and add a
  regression test; if detail or level mapping is wrong, make `SculptBrush::
  Cloth` unavailable on such items with one named UIC-117 reason and file a
  question. Do not claim multires support without the test.
- Add Cloth and Cloth Filter to `tool_speed_guard_tests.rs` (the fast-drag
  guard) and run the opt-in tool speed probes. Record measured frame costs
  for LOCAL/GLOBAL on representative grids in this plan or the status note.
- Confirm or tune the CB-3 pixel step cadence against Blender's feel in the
  GUI check; keep the constant named and documented either way.

**Done when**
- A region-scaling test shows LOCAL/DYNAMIC work does not grow with points
  outside the region on a large synthetic mesh; speed guard passes; probe
  numbers are recorded; the multires decision is tested; defaults and
  existing sculpt speed tests are unchanged.

### CB-8 — Docs, GUI QA and full-tier verification

**Goal:** close the port with evidence and no stale docs.

**Changes**
- Finish guide pages (`cloth-brush.md`, `cloth-filter.md`, the sculpting
  index/SUMMARY as needed) and make sure every visible row has a description
  and default. Update `docs/additions/TRACKER.md` status, and move the detail
  to `docs/PROGRESS.md` when it lands in a milestone.
- File unresolved items in `docs/SPECIFICATION_QUESTIONS.md`: gravity source,
  unsupported masks/auto-masking/face sets/textures, multires result,
  collision static-at-press semantics, cloth filter pinch point, and the
  single-tool versus preset-buttons question.
- Add a hands-on checklist `docs/SCULPT_CLOTH_GUI_QA.md`: each deformation
  mode, Local/Global/Dynamic, limit/falloff rings, plane falloff preview,
  Grab/Snake Hook cursor behavior, gravity/damping/mass, softbody/boundary
  pin, collision on/off with a second mesh, every Cloth Filter kind and
  axis, Esc cancel, undo/redo, save/reopen, multires note, and the Cloth
  Filter drag. Run it once on a QA build under `OPERANDI_DEV_DATA` as
  AGENTS describes.
- Run the full tier before calling the work done:
  `cargo fmt --check`,
  `cargo clippy --locked --workspace --all-targets -- -D warnings`,
  `cargo test --locked --workspace` (or `scripts/test-all.sh`), plus
  `scripts/check-no-painting.sh` if painting-visible code changed. Run the
  icon review/contact sheet step if new studio icons were installed.

**Done when**
- Full tier is green, the GUI checklist is recorded, docs and TRACKER match
  what shipped, and the maintainer has what is needed to review and merge.

## 6. Test matrix

| Area | Required focused tests |
|---|---|
| Settings/core model | defaults, enum serde names, ranges, validation/reset, old prefs load, round-trip |
| Simulation | structural/pin/deformation/softbody constraints, damping/inertia, falloff, determinism, transforms, degenerate input |
| Brush modes | each deform type direction/effect, radial/plane falloff, Expand rest length, Grab/Snake Hook target tracking |
| Areas/symmetry | Local leaves outside points unchanged, Global covers all, Dynamic follows cursor, mirrored steps agree |
| Stroke/undo | press no-op, first step, live flush, release one `SculptStroke`, cancel restore, undo/redo, save/reopen, off-mesh pause, protected/locked points, multi-mesh |
| App/UI | Cloth toolbox button, Tool Properties rows/defaults/gating, command and command-line forms, icons |
| Collision | hit plane/friction/offset, rotated/scaled/multiple colliders, self-exclusion, hidden/non-mesh skipped, off is unchanged |
| Cloth Filter | every kind, orientation/axis, zero drag, pinch point, cancel, undo/redo/save, multiple meshes |
| Performance | region scaling (no whole-mesh per-step work), speed guard, recorded probe numbers |
| Docs/QA | guide pages and SUMMARY, QA checklist, no parity wording without evidence |

## 7. Provisional decisions for maintainer review

1. **One Cloth brush tool, not eight preset buttons.** Operandi has no brush
   asset system, so the first port adds one `SculptBrush::Cloth` with a
   Deformation Type row. If separate toolbox buttons for common modes (Drag
   Cloth, Grab Cloth, etc.) are wanted later, they can presets of the same
   settings. Confirm this is the preferred shape.
2. **Gravity is a cloth setting.** Operandi has no scene gravity. The plan
   uses the world up axis with a Gravity amount (default 1, 0 turns it off),
   shown as a row. A scene-level gravity vector would be a separate,
   versioned scene change; not in this plan.
3. **Unsupported Blender inputs are left out, not faked.** Masks,
   auto-masking, face sets, textures and region clipping have no Operandi
   equivalent, so only protected/frozen points, the active falloff, Lock
   Borders/Corners and the cloth simulation falloff feed the solver. No rows
   are added for missing features unless clearly greyed with a reason.
4. **Collision means other visible meshes, static at press.** There is no
   Collision modifier or evaluated depsgraph in Operandi's sculpt path;
   colliders are other visible mesh items. Animated/deforming colliders and
   face-set filtering are out of scope for the first port.
5. **Cloth steps follow pixels, not dab radius.** The brush steps once per
   cursor-travel distance (start at 10 px) independent of brush size, rather
   than using the existing radius-relative dab spacing. Confirm the feel in
   the GUI pass.
6. **Cloth Filter is a separate tool and drops Use Face Sets.** It reuses the
   same simulation and undo path but is not a `SculptBrush`; its pinch point
   is the surface point under the press (fallback: median active point).
   `Use Face Sets` is omitted until face sets exist.
7. **Mesh path only.** No BMesh exists in Operandi. Multires is tested in
   CB-7 and is either supported with a regression test or greyed with a
   named reason.
8. **No scene format change.** Brush/filter settings live in user prefs only;
   no document version bump is needed for CB-0..CB-8 as planned. Any later
   scene-level cloth data must be optional and versioned.
