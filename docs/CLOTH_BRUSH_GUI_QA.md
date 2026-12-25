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
   Gravity. Defaults: Drag, Radial, Local, 1, 1 %, 2.5×, 75 %, 0 %,
   Off, 1.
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
12. **Known limits (expected, not bugs):** colliders are static at the
    press; no masks, face sets or textures; multiresolution untested with
    Cloth — use a plain mesh.

Provisional items behind these gestures: CLOTH-Q01…Q11 in
`docs/SPECIFICATION_QUESTIONS.md` (gravity row, cursor plane, step
spacing, row gating, static collision snapshot).
