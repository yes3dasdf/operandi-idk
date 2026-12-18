# SDF item scale on tetopath — diagnosis and phase plan

**Status:** planned 2026-12-16. The current dirty worktree already contains a
partial field-scale fix in `scene_sdfs` and its tests; preserve it. SDF-SC-0
through SDF-SC-6 below treat that change as the starting point and nothing
else is implemented yet.
**Scope:** explain why an SDF item's scale can appear not to work in the
tetopath Preview/final render, make the existing scale controls honest and
consistent, and lay out the possible routes for rotated or non-uniformly
scaled SDF items.
**Branch/worktree:** work in the existing dirty worktree without reverting or
reformatting unrelated uncommitted changes. Do not commit or push without the
maintainer's OK.

This is a working plan, not a parity claim. New behaviour is provisional until
its guide page and tests land with it (UIC-300).

## 1. What "item scale" means on an SDF item

An SDF item has two independent scale controls, and they multiply:

1. **SDF Properties → Field Scale** (`SdfItem.scale`, default `1`, range
   `0.001..=1e6`): the world size of the formula before the item's own scale.
2. **Item Transform → Scale Factor** (`Transform.scale`): the item's placement
   scale in the scene hierarchy. Today `scene_sdfs` only accepts a uniform,
   positive scale here.

The effective field scale is therefore:

```
field_scale = sdf.scale * uniform_item_scale
```

`operandi_render::scene_sdfs` puts that value in `RenderSdf.scale`. Tetopath's
`PlanSdf.scale` is the conversion between world space and the formula's local
space: the distance estimator evaluates `(p - center) / scale` and returns the
estimate times `scale`. The world-space march bounds, stop epsilon and maximum
march distance must use the same `field_scale`, or the camera looks for the
surface in the wrong slab with the wrong tolerance.

The item's full world matrix is decomposed into `center` (translation) and the
uniform scale. There is no orientation or per-axis scale in `RenderSdf`,
`PlanSdf`, the packet's `OslSdf` channels, or the Metal `OslSdf` record.

## 2. Why scale does not work today

1. **The formula scale was applied to the DE scale but not the march slab.**
   Before the current dirty fix, `scene_sdfs` multiplied `RenderSdf.scale` by
   `sdf.scale` but left `bounds_min`/`bounds_max` anchored at the item's
   transform scale, and left `epsilon` and `max_distance` in field units.
   Changing **Field Scale** made the renderer march inside a box that did not
   grow or shrink with the field; changing the item's uniform scale also left
   the stop distance and maximum reach at their unscaled values. A scaled
   fractal could be clipped, missed, or marched with the wrong step budget.
   The dirty change now computes
   `field_scale = sdf.scale * uniform`, scales the bounds around `center` by
   `field_scale`, and scales `epsilon` and `max_distance` by it too; tests cover
   a `2 × 3 = 6` combination. This still needs the tetopath packet/render and
   viewport checks below, not just the host-side assertion.
2. **The viewport march box and picking still ignore Field Scale.**
   `crates/operandi-app/src/render/camera_light_ui.rs` draws
   `sdf.local_corners()` transformed only by the item's world matrix, and
   `crates/operandi-app/src/viewport/pick_sdf.rs` intersects the ray with the
   local bounds under the inverse item matrix. Neither multiplies the bounds by
   `sdf.scale`. So changing **Field Scale** does not resize the box or its
   pickable volume, and after the renderer fix the drawn box no longer matches
   the rendered field. Item uniform scale does resize the box, but Field Scale
   looks like a control with no visible effect.
3. **Rotation and non-uniform item scale are refused, and the refusal can
   look like broken scaling.** `SdfItem::placement_problem` rejects rotation,
   non-uniform scale and zero/negative scale; `scene_sdfs` independently
   detects the same conditions and writes `placement_problem`; the packet
   reports the note and skips that SDF (`not rendered`). A single-axis Scale
   Factor edit, a rotated parent/group, or a non-uniform parent therefore
   makes the fractal disappear instead of scaling it. The two checks also use
   slightly different wording (`zero or negative` versus `zero scale`, and a
   negative matrix can trip the axis-direction check first), so the note can
   be misleading.
4. **The remaining `PlanSdf` contract is scalar-only.** Tetopath's field record
   carries `center`, one scalar `scale`, and axis-aligned world bounds. It has
   no orientation basis or per-axis scale. Rotation and non-uniform scale are
   not representable by that record yet; that is a schema/implementation limit,
   not a claim that the field is mathematically unable to rotate. Rotation is
   exact if the march is done in the field's local frame; anisotropic scale
   needs a conservative distance correction or an explicit refusal.
5. **There is no scale-specific end-to-end test yet.** Current tests check
   host `scene_sdfs` values, keyed SDF preview restarts and placement notes,
   but not that a scaled SDF actually renders the same shape at a different
   size, that the drawn/pickable box follows Field Scale, or that CPU and
   Metal tetopath agree at a changed scale. Final rendering also only recently
   gained `sdfs` in `final_settings`; that path must stay covered.

## 3. Conventions for every phase

- Establish one shared effective-scale and world-bounds definition (in
  `operandi-render` or a core helper used by it) and use it from preview/final
  settings, viewport drawing and picking. Never re-derive scale independently
  in the app UI.
- Keep the existing saved scene fields. **Field Scale** remains the authored
  formula size; do not silently move it into `Transform.scale` or migrate it on
  load, because that would change channels, undo history and saved scenes.
- For every value that reaches the renderer, state whether it is local/field
  units or world units and scale it once. No double application of Field Scale
  or item scale.
- Placement refusal stays visible (Properties note, Preview warning badge and
  Engine Capabilities report) and never silently draws a different shape. If a
  phase makes a previously refused transform representable, remove the refusal
  for that case only and keep the tests for the remaining cases.
- New tetopath plan/packet fields are optional and default to the current
  axis-aligned scalar transform, so existing packets and older scenes keep
  their exact images. If any new scene data is persisted, bump the document
  version and add an older-file test.
- Follow UIC-117 for disabled rows/reasons and UIC-300 for the guide page.
  Record any provisional renderer semantics in
  `docs/SPECIFICATION_QUESTIONS.md`.
- Run focused tests while working and the full tier before calling a phase
  done. Do not commit unless asked.

## 4. Possible routes to make it functional

| Route | What becomes functional | Tradeoff / accuracy |
|---|---|---|
| **A. Fix the scalar pipeline** | Field Scale and uniform Item Scale on preview, final render, box and picking | Required first step; exact for the existing isotropic field and no packet schema break |
| **B. Add orientation to the SDF record** | Rotated SDF items, including rotated uniform scale and rotated parent items | Exact: move rays/queries into local space with the inverse rotation, keep the scalar DE factor, map normals back, and rotate the box. Needs plan/packet/CPU/Metal plumbing |
| **C1. Add per-axis scale with conservative DE** | Non-uniformly scaled SDF items | Local-space march with a safe under-estimate (for example `min(axis scales)` for the world-distance step), inverse-transpose normals and expanded world bounds; approximate and slower near stretched shapes, needs visual/parity validation |
| **C2. Keep non-uniform scale refused, enforce uniform UX** | Uniform scaling without accidental refusal | Cheapest and strict: link/lock SDF item scale axes and name the refusal for rotated/non-uniform parents. No anisotropic artwork |

**Recommendation:** do Route A first (SDF-SC-0..SC-3). Then implement Route B
if rotated SDF items are wanted; it is an honest extension of the existing
transform model. Decide Route C1 versus C2 with the maintainer rather than
shipping an unrequested anisotropic approximation. C2 is the safe default
until that decision.

## 5. Phase map

| Phase | Goal | Depends on | Main acceptance gate |
|---|---|---|---|
| SDF-SC-0 | Reproduce and lock the scale contract | — | Tests distinguish Field Scale vs uniform item scale; preview/final settings agree; keyed scale restarts Preview |
| SDF-SC-1 | Finish renderer scale plumbing through packet and tetopath | SDF-SC-0 | Scaled fields render at the intended world size; bounds/epsilon/reach match; CPU and Metal agree for scale 1 and a non-1 combination |
| SDF-SC-2 | Viewport box, picking and placement validation match the renderer | SDF-SC-1 | Box resizes with both scales; picking selects the drawn volume; one placement reason is shown and refused items are not silently rendered |
| SDF-SC-3 | UI clarity and uniform-scale guardrails | SDF-SC-2 | User can tell which scale is which and sees the effective world extent; SDF scale rows are keyable/undoable; guide updated |
| SDF-SC-4 | Optional Route B: orientation/rotation support | SDF-SC-1 | Rotated uniform-scale SDF renders correctly in CPU/Metal with rotated box and picking; old unrotated packets byte-identical |
| SDF-SC-5 | Route C decision: anisotropic support or uniform lock | SDF-SC-4 (or SC-3) | Either conservative non-uniform render with tests/guide, or linked uniform scale with explicit refusal and UI tests; no silent no-op |
| SDF-SC-6 | Docs, QA and full-tier verification | all chosen phases | Guide/QA checklist updated; full clippy/tests and tetopath smoke/parity gates green |

## 6. Phase details

### SDF-SC-0 — Reproduce and lock the scale contract

**Goal:** remove ambiguity about which control failed and protect every path
that must carry scale.

**Changes**
- Add a matrix of focused tests in `crates/operandi-render/src/lib.rs` that
  changes:
  - SDF **Field Scale** only (`1 → 2`, and a shrink such as `1 → 0.5`);
  - **Item Transform Scale Factor** only, uniformly (`1 → 3`);
  - both together (`2 × 3 = 6`);
  - an invalid placement (rotation, non-uniform scale, zero and negative
    scale) and confirms the placement problem is reported, not drawn.
- Assert `RenderSdf.scale`, world bounds, `epsilon`, `max_distance` and
  `center` for each case, and that Preview `Request::settings` and
  `final_settings` both carry the same SDF list.
- Add/confirm a keyed `scale` channel test (in addition to the existing keyed
  `power` test in `preview.rs`) and that `renders_differently` sees both `sdf`
  and `transform` changes.
- Record the current dirty `scene_sdfs` change as the baseline in the phase
  notes; do not overwrite it or unrelated preview/post-FX edits.

**Exit gate:** the matrix fails before the fix and passes after; no scale
change is silently absent from Preview or final settings.

### SDF-SC-1 — Complete renderer scale plumbing

**Goal:** make the renderer actually see the effective field scale everywhere
it uses world-space march parameters.

**Changes**
- Keep the dirty `scene_sdfs` calculation:
  `field_scale = sdf.scale * uniform_item_scale`;
  `bounds = center + bounds_in_field_units * field_scale`;
  `epsilon = sdf.epsilon * field_scale`;
  `max_distance = sdf.max_distance * field_scale`;
  `scale = field_scale`.
- Guard against overflow/non-finite values at extreme Field Scale × item scale
  combinations, returning a placement/diagnostic error rather than NaN/inf
  reaching the packet.
- Verify the packet sends the scaled values unchanged and that tetopath's
  `render.cpp` parser validates positive finite scale/bounds/epsilon/reach.
  Add a packet test with a non-1 scale combination.
- Add a tetopath render check (CPU smoke and Metal parity where available)
  that renders the same SDF shape at `scale = 1` and a scaled combination and
  compares silhouette/framing rather than only packet fields. Validate the
  scaled bounds, epsilon and max distance are used by the march, not just
  stored.
- Confirm `final_settings` SDF inclusion (already added in the dirty worktree)
  with a final-settings test.

**Exit gate:** Field Scale and uniform item scale both visibly change the
rendered fractal size in Preview and final render; scale 2 does not clip or
miss a field that renders at scale 1; CPU/Metal parity holds at the tested
scale; invalid extremes are refused cleanly.

**Files:** `crates/operandi-render/src/lib.rs`,
`crates/operandi-tetopath/src/packet.rs`,
`renderer/tetopath/src/core/render.cpp`,
`renderer/tetopath/tests/mandelbulb_smoke.cpp`,
`renderer/tetopath/tests/gpu_parity.cpp` (and packet/render tests alongside).

### SDF-SC-2 — Viewport box, picking and one placement check

**Goal:** what the viewport draws and picks is the same extent and placement
decision the renderer uses.

**Changes**
- Replace the viewport box's `world.transform_point3(sdf.local_corners())`
  with a shared world-bounds helper that applies `field_scale` (for example
  `center + corner * field_scale`, or equivalent world matrix plus
  `sdf.scale`), so moving, uniform scaling and Field Scale all resize the box
  correctly.
- Update `pick_sdf_box` to intersect the ray with the same effective bounds
  (multiply local bounds by `sdf.scale` before the inverse item transform, or
  use the shared world-space box). Add a picking test that changes Field Scale
  and confirms the pickable volume follows the drawn box.
- Make `SdfItem::placement_problem` the single validation source for the
  packet/render path (or have both call one decomposition helper), including
  negative scale and parent hierarchy. Keep the packet's report as a note and
  skip only genuinely unrepresentable placements. Decide and test whether the
  refused item's box is still drawn normally (for selection) or visually
  distinguished; it must not look rendered when it is skipped.
- Preserve item selection/highlight colours, Show Label and Selection-mode
  rules; add viewport note text tests only where existing UI tests cover them.

**Exit gate:** changing only Field Scale resizes both the drawn and pickable
box; changing only item uniform scale also matches; a rotated/non-uniform item
gets the same reason everywhere and no misleading box/render mismatch; tests
cover both scale controls.

**Files:** `crates/operandi-app/src/render/camera_light_ui.rs`,
`crates/operandi-app/src/viewport/pick_sdf.rs`,
`crates/operandi-core/src/scene_items/sdf.rs`,
`crates/operandi-render/src/lib.rs`, viewport/picking tests.

### SDF-SC-3 — UI clarity and uniform-scale guardrails

**Goal:** a user editing either scale sees what will happen before pressing
anything.

**Changes**
- Keep both controls (Field Scale is a field-property value; Scale Factor is
  the item transform), but clarify them in `sdf_ui.rs` / Item Transform rows:
  show the effective world size or effective scale (`Field Scale × item
  scale`) in a read-only line, and make clear which row changes the formula
  versus placement.
- For SDF items, make the Item Transform Scale Factor row uniform by default
  (link/lock axis channels) so a user dragging or typing one axis does not
  accidentally create a refused non-uniform placement. If axis-linked editing
  is changed in shared transform UI, follow UIC-117 and add tests for mesh
  items so non-SDF scaling is unchanged.
- Keep Field Scale and item scale animation circles/keying consistent with the
  existing SDF channel rows; verify undo/redo and save/reopen of both values.
- Add guide wording to `docs/guide/src/reference/sdf-items.md` (what each
  scale does, effective scale, limits of rotation/non-uniform scale) and add a
  GUI QA step to the SDF section of `docs/TETOPATH_PREVIEW_GUI_QA.md`.

**Exit gate:** a user can change either scale and see the box/render/readout
agree; accidental axis-only scaling of an SDF is prevented or clearly
explained; keying, undo, save/reopen and guide tests pass.

### SDF-SC-4 — Optional Route B: orientation/rotation

**Goal:** render rotated SDF items honestly instead of refusing them.

**Contract**
- Write the local-frame contract before changing the schema: `PlanSdf` carries
  the field's world origin, a rotation basis (or normalized quaternion), and
  scalar field scale; a query point is rotated into field space, the DE result
  is scaled back to world units (rotation preserves length), and the surface
  normal is rotated back to world space.
- Bounds become an oriented box in field space transformed to a world-space
  AABB for the renderer/picking, or an oriented box test in the viewport and
  ray slab test. Keep old center/scale/bounds fields meaning exactly what they
  do today for identity rotation.
- The viewport box and pick test use the same rotated OBB; a rotated parent
  item's world decomposition feeds the same orientation.

**Changes**
- Extend `RenderSdf`, packet `OslSdf` (optional orientation channels with an
  identity default), `PlanSdf`, CPU `osl_sdf.h`/march code, Metal `OslSdf`
  record and kernel, and `device.mm` upload. Keep the ABI bump rule in mind:
  changing the native `ot.h` struct/ABI requires bumping both numbers and
  rebuilding with `scripts/build-tetopath.sh`.
- Add CPU/Metal parity for a rotated Mandelbulb (or equivalent) with a
  non-1 uniform scale, plus packet tests proving identity rotation omits or
  defaults to the old packet.
- Remove only the rotation refusal from `placement_problem`/`scene_sdfs`; keep
  non-uniform/zero/negative refusals. Update the SDF guide and QA checklist.

**Exit gate:** rotating an SDF item renders the rotated fractal in Preview and
final render, box and picking follow it, old unrotated scenes produce
identical packets/images, and CPU/Metal agree.

### SDF-SC-5 — Route C decision: non-uniform scale or uniform lock

**Goal:** decide whether anisotropic item scale is a supported render feature
or an explicit, guarded refusal.

**If C2 (recommended default):**
- Keep non-uniform scale refused; finish the linked-uniform SDF UI from
  SDF-SC-3 and ensure parent/group non-uniform transforms report the same
  reason.
- Test axis-only edits in the Item Transform UI, parent rotation/non-uniform
  scale, zero/negative scale, and engine report notes. Update the guide to say
  clearly that an SDF field is isotropic and must be scaled uniformly.

**If C1 (if the maintainer wants stretched fractals):**
- Add per-axis scale to the field transform contract (local point is rotated
  and divided per axis). Derive a conservative world DE step factor from the
  smallest axis scale; document that it is conservative, not exact, and may
  need more steps. Transform normals by the inverse transpose and expand
  bounds to the world AABB/OBB.
- Add CPU/Metal tests for stretch, silhouette/bounds containment, step safety
  and scale extremes; update guide wording with the provisional accuracy note.
- Never silently ignore per-axis scale: if the conservative path cannot meet
  the quality gate, fall back to C2 and report the placement problem.

**Exit gate:** the chosen branch has end-to-end tests, guide text and no
ignored scale values.

### SDF-SC-6 — Docs, QA and full-tier verification

**Goal:** land the selected phases as a checked, documented tool behaviour.

**Changes**
- Update `docs/guide/src/reference/sdf-items.md` (Field Scale, Item Transform
  scale, effective scale, rotation/non-uniform policy, keyable channels,
  preview/final behaviour), `docs/TETOPATH_PREVIEW_GUI_QA.md` SDF steps and
  the relevant progress/status entry.
- Record any provisional plan/packet/ABI or anisotropic-DE decision in
  `docs/SPECIFICATION_QUESTIONS.md`.
- Run the fast checks while working, then the full tier before calling the
  work done:
  `cargo fmt --check`, strict workspace clippy, workspace tests, and the
  tetopath native/GPU parity gates affected by schema/ABI changes. Do not
  narrow to one crate/test program; follow the normal workspace/script checks.
- No commit or push without the maintainer's OK.

**Exit gate:** docs and QA cover both scale controls and the chosen transform
limits; full-tier checks pass; a fresh Preview and final render of a scaled
SDF agree.

## 7. Open decisions for the maintainer

1. Do we want rotated SDF items (Route B) now, or only fix uniform/Field Scale
   first?
2. For non-uniform item scale: keep it refused and enforce uniform SDF scaling
   (C2), or add conservative anisotropic support (C1)?
3. Should the SDF Item Transform Scale Factor row be linked/uniform by default
   in the shared transform panel, or should only the placement note explain
   the refusal?

## 8. Implementation status (2026-12-16)

Implemented route A (SDF-SC-0..SC-3) and route C2 (SDF-SC-5) with SDF-SC-6
docs/checks. Field Scale and uniform Item Transform scale are applied once
through `SdfWorldPlacement`; viewport box, picking, Properties readout/note,
packet and both Preview/final settings share it. SDF Scale Factor rows default
to linked uniform while mesh rows stay Independent. Refused placements draw a
dashed box, remain selectable, and are reported (never silently rendered).
Core/app/render/packet tests pass; tetopath `mandelbulb_smoke` (104130 checks,
including scaled render silhouette/framing) and `gpu_parity` (1650 checks,
including `mandelbulb-scaled`) pass on the local CPU/Metal build. Route B
(SDF-SC-4) and route C1 anisotropic support remain optional and unbuilt.
