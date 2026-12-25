# Cloth brush — GUI check (branch sculpt-cloth, CB-4)

Use the QA app with its own data folder (`OPERANDI_DEV_DATA`), never an
installed Operandi or a real user scene. Start from a scene with a
subdivided sphere and a plane/grid (a few subdivision levels), Sculpt
tab open. The Cloth brush is the last button in the Brush tool set; its
command is `sculpt.cloth`.

1. **Tool Properties rows.** With Cloth on, the rows after Sculpt Mode
   and Offset Amount read, in order: Deformation Type, Force Falloff,
   Simulation Area, Cloth Mass, Cloth Damping, Simulation Limit,
   Simulation Falloff, Soft Body Plasticity, Pin Simulation Boundary,
   Use Collision, Gravity. Defaults: Drag, Radial, Local, 1, 1 %, 2.5×,
   75 %, 0 %, Off, Off, 1.
2. **Row gating.** Simulation Limit and Simulation Falloff grey out with
   a reason under Global; Pin Simulation Boundary greys under Global
   and Dynamic. All other rows stay put.
3. **Press alone does nothing.** Press on the mesh and hold still: no
   dent, no undo step. Drag a short way: the surface follows in steps
   as the pointer travels; holding still does not advance the sim.
4. **Deformation types** (one short drag each on the grid): Drag pulls
   along the stroke; Push dents the cloth in (Ctrl pulls out),
   Grab carries the pressed patch with the pointer, Pinch Point
   gathers toward the centre, Pinch Perpendicular narrows around the
   stroke line, Inflate bulges along the normals (Ctrl caves in),
   Expand loosens and spreads the fabric, Snake Hook stretches a
   trailing hook of cloth. Ctrl reverses Drag, Push and Inflate only.
5. **Shift does not smooth.** Shift while dragging keeps simulating
   (no "Smooth Stroke" in the history).
6. **One undo step.** Let go: history reads one "Cloth Stroke" step.
   Undo restores the mesh exactly; redo reapplies. Esc mid-stroke
   cancels and restores the press-time mesh.
7. **Simulation areas.** Local: the dashed/solid cursor rings stay
   where you pressed, and the cursor turns red past the solid limit.
   Dynamic: the rings follow the pointer. Global: no rings, the whole
   mesh settles. Pin Simulation Boundary (Local, on) holds the ring's
   edge fixed.
8. **Off-mesh pause.** Drag off the mesh and back on: the sim pauses
   off-mesh and resumes from the new point without a jump.
9. **Gravity (provisional).** With Gravity at its default 1, a Local
   stroke on the sphere's underside sags downward along world up over
   repeated strokes; 0 turns the sag off.
10. **Locks and symmetry.** Lock Borders holds open-edge points; Lock
    Corners (on by default) holds single-polygon border points.
    Symmetry X mirrors the stroke point-for-point.
11. **Use Collision.** With Use Collision on and another visible mesh (for
    example a plane or grid) under the cloth, dragging the cloth into it
    stops points on its surface with a small offset; the collider does not
    move if it is animated/deformed; active targets ignore themselves.
    Hidden or non-mesh items are ignored; off skips collision checks.
12. **Multiresolution.** On a mesh with multiresolution levels, select
    level 1 (with detail sculpted on level 2) and drag Cloth. The current
    level deforms and the level 2 detail stays: step to level 2, undo,
    redo, and save/reopen to check it. The Cloth Filter does the same.
13. **Known limits (expected, not bugs):** colliders are static at the
    press; no masks, face sets or textures.

## Cloth Filter (CB-6)

14. **Tool selection.** Click **Cloth Filter** in the Sculpt tab (`sculpt.clothFilter`).
    Tool Properties reads Type, Mass, Damping, Orientation, Force Axis X/Y/Z
    and Use Collisions. Defaults: Gravity, 1, 1 %, World, On/On/On, Off.
    Force Axis X/Y/Z grey out with a reason unless Type is Scale.
15. **Horizontal drag.** Press on a mesh and drag right: the status line
    shows the strength percentage rising; drag left to reverse it. A press
    with no horizontal move records nothing. Vertical motion alone does not
    change strength.
16. **Every type.** Test Gravity (Local, World, View), Inflate, Expand,
    Pinch and Scale on a grid and a sphere. With Scale, toggle the Force
    Axis rows and check that disabled axes stay close to their press
    positions (structural bleed only).
17. **Collisions and multiple meshes.** With Use Collisions on and a
    second visible mesh below, expanding/gravity stops on the collider;
    hidden and active target meshes do not collide. Select two meshes and
    check both filter in one drag.
18. **Undo and cancel.** Release: one "Cloth Filter Stroke" step in the
    history; undo, redo and save/reopen agree. Esc mid-drag restores both
    meshes and records nothing.

Provisional items behind these gestures: CLOTH-Q01…Q12 in
`docs/SPECIFICATION_QUESTIONS.md` (gravity row, cursor plane, step
spacing, row gating, static collision snapshot, filter defaults).
Placeholder icon: Cloth Filter uses the rendered `sculpt-cloth` artwork
until a `sculpt-cloth-filter` studio render is approved.
