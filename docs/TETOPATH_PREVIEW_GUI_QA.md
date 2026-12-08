# tetopath Preview engine (M1/M2): GUI checklist

QA app: `OPERANDI_TETOPATH=1 scripts/bundle-dev.sh` (run
`scripts/build-tetopath.sh` first). Start it with `OPERANDI_DEV_DATA` pointing
at a throwaway folder — never an installed Operandi or a real user scene.
Start from `fixtures/`-style content: one cube, one camera, one sun.

Where an item compares "both engines", Cycles is not in the product picker
(2026-12-04); the app tests drive it through the kept Cycles path, and item 6
covers the feature-off build where Cycles is the engine.

**Getting to the nodes (UIC-157):** Layout ▸ Layouts ▸ Render is the
render-work layout. It opens the Preview window and docks the Shader Tree and
**Node View** side by side on the right; click the Node View tab to edit the
selected material's nodes. Node View can also be opened anywhere with
Cmd+Shift+N or Layout ▸ Palettes ▸ Node View.

1. Open the Preview. The Engine popup lists **tetopath** in this build;
   **Cycles** is greyed out and says "not in this build" (the Preview offers
   tetopath only, the maintainer's call of 2026-12-04). A tetopath build opens
   paused unless Preferences ▸ Rendering ▸ Preview ▸ Start Paused is off; the
   status button starts the render. The picture arrives at full size and
   refines as samples accumulate (the status strip's sample count climbs).
2. Status button: Pause holds the last picture and stops the sample count;
   Resume lets it grow again; Restart starts from the first sample. Close the
   Preview mid-render and reopen it: no stale frame, no crash.
3. Camera popup on "(Render Camera)" and on a named camera item: the picture
   follows that camera. Delete/deselect the scene camera (no camera left):
   the Preview shows "tetopath live preview needs a scene camera" and does
   **not** fall back to the viewport camera.
4. Move the camera item (item transform): after the settle pause the preview
   re-renders from the new camera. Move the cube: the preview restarts from
   the new scene. Undo/redo either edit: the same restart happens.
5. Give the cube a material with an unsupported input, or add a portal light:
   the warning badge (⚠) shows how many features were left out, and the
   picture shows the constant part rather than a silent approximation. Click
   the badge: the Engine Capabilities window lists each reason for this
   scene, what tetopath supports, and its standing limits. A clean scene
   shows "Everything in this scene is represented."
6. (Feature-off build: `OPERANDI_CYCLES=1 OPERANDI_TETOPATH=0
   scripts/bundle-dev.sh`.) Open the Preview: it opens on Cycles and renders;
   the Engine popup lists tetopath greyed out with "not in this build" and a
   tooltip saying this build has no tetopath. Preview Settings and the status
   strip work as before.
7. Set Material on a tagged polygon: put a small OSL shader in **OSL Source**
   (Role Surface), press OK, and render it with tetopath. The picture uses
   the shader. Undo/redo puts the previous program back. Clear the source in
   a second edit: the tag renders its Principled values again. (Cycles is not
   offered by the product picker; its own tests pin the Principled result and
   that the source is not a crash.)
8. In the Preview header pick **LUT: ACES**, then drag **Exposure** to
   +1 EV and −1 EV: the picture brightens/darkens at once, with the sample
   count unchanged (no restart). Set LUT back to sRGB and Exposure to 0 EV,
   save a picture, and check it matches the screen.
9. Put a plain image on a material's Base Color (an Image Map layer with its
   UVs on the mesh, or a UV Map node's scale/rotation): the tetopath picture
   shows the image, and switching to Cycles shows the same framing and
   colour. Change the image's Tiling to Mirror (or feed Base Color through a
   Mix node): the ⚠ badge names the input and the picture falls back to the
   channel's constant — never a wrong texture. Put an image on Specular Ior
   Level: the badge says its texture is not linked and the surface keeps the
   constant F0.
10. Add a Checker layer (Solid projection, Transition Width 0) to a
    material's Base Color: the tetopath picture shows the two zone colours in
    the same cells as Cycles. Repeat with a Noise layer (Fractal): the shapes
    differ (tetopath's own value noise) and the ⚠ badge says so. Set the
    Checker's Transition Width above 0 and switch to a Turbulence noise: the
    badge names each and the picture falls back to the constant. Rotate and
    scale the locator: the pattern follows in both engines.
11. Give the scene an environment with an equirectangular HDRI image layer:
    the tetopath picture shows the same sky as Cycles, and turning the
    environment's locator turns the picture the same way. Switch the
    Environment Material to 2 Color Gradient: both engines show the same
    sky/ground split. Set it to 4 Color Gradient or Physically-based
    Daylight: the ⚠ badge says the gradient is approximated. Add a second
    environment visible only to reflections: the camera still shows the
    first, and a reflection shows the second, in both engines.
12. Add a Bump layer with a greyscale height image (UV projection) to a
    material and raise Bump Amplitude: both engines tilt the shading the same
    way, and setting the amplitude to 0 flattens it. Replace it with a Normal
    layer using a normal map image: both engines show the same bumps. Give
    the Bump layer a Solid projection or stack two bump layers: the ⚠ badge
    names it and the surface stays flat (never a wrong normal). Add a
    Displacement layer with a Checker or Noise height and a non-zero
    Displacement Distance: the mesh moves the same way in both engines.
    Switch the layer to an Image Map: the ⚠ badge says image displacement is
    not supported and the mesh stays put. Set a zone value outside −1..1:
    the badge says so and the mesh stays flat.
15. Preview Settings (cog): with **Denoise** on and **MetalFX Denoise** off,
    the status bar names the engine's filter ("denoise: bilateral fallback:
    …" in a build without OIDN, "denoise: oidn …" with OIDN built) and the
    picture is visibly cleaner at low sample counts. Turn **MetalFX Denoise**
    on (macOS 26 and an M3 or newer): the suffix becomes "denoise: metalfx",
    the picture refines smoothly and the EV/ACES controls still work (the
    Preview tone-maps the engine's linear film, not pre-encoded bytes). On a
    machine where MetalFX is unavailable the suffix names the fallback instead
    of pretending. Turn Denoise off: the suffix disappears and the raw film
    returns. Turn **Dither** on and leave **Dither Strength** at 1: a soft
    gradient (a white plane under a large area light, or an HDRI sky) shows
    fine grain instead of bands, and the sample count does not change (no
    restart). Drag Strength to 0: the plain steps return; turn Dither off and
    the picture is identical to Strength 0. Save the picture through
    **Options > Save Image**: it matches the screen, grain included.
13. Light units: put a Point light 1 m above a white Lambert plane (albedo
    0.5) with Strength 16π W, so its radiant intensity is 4 W/sr, and no
    world/sun. The tetopath picture's lit value is albedo · I / (π r²) ≈ 0.64,
    matching Cycles within noise. Repeat with a Spot of the same strength
    (same brightness at the centre), an Area light 1×0.5 m whose radiance is
    1, and the Sun: the two engines agree on framing and exposure. Change an
    area light's Size and Strength together so the radiance stays fixed:
    brightness does not change. Add an elliptical area light: the ⚠ badge
    says a rectangle was used.
14. Specular F0: give a smooth dielectric surface (Metallic 0) Specular Ior
    Level 0.5 and compare a highlight in both engines: they agree (F0 0.04,
    not 0.5). At 0 the dielectric reflection disappears; at 1 it is much
    brighter. This checks the amount-to-F0 conversion, not just "specular on".
15. Kernel palette: in the tetopath Preview open **Kernel**. Set Diffuse
    Depth 1 and confirm paths stop after one diffuse bounce; set Path
    Termination Power 0.5 and the picture changes; in Preview Settings set
    Noise Threshold above 0, then set Adaptive Min Samples below and above
    the sample count and confirm the render stops refining earlier or keeps
    going; tick Ray-Cone Filtering on an angled image texture and confirm the
    CPU backend neither crashes nor changes the picture; set Film Scale 4×
    and confirm the picture keeps its size while edges get smoother, then
    1×. Undo each drag once and the previous value returns; save, reopen and
    the palette shows the saved values; switch Engine to Cycles: the Kernel
    palette hides, and the Render item's Settings tab still shows the same
    depths and Maximum Radiance; switch back to tetopath and the Kernel
    palette still shows the tetopath-only rows.

16. Camera lens shape: select the camera, open **Camera View** and set
    **Pixel Aspect** 2. The tetopath picture stretches the horizontal film
    (the cube gets narrower); Cycles ignores the row, so switching engines
    shows that difference on purpose. Set it back to 1. In
    **Camera Effects ▸ Lens Shape** turn on Depth of Field first, then set
    Aperture Aspect 2, Roundedness 1, Edge 0.3 and Central Obstruction 0.4
    with Iris Blades 0: the bokeh becomes an ellipse with a soft, donut
    centre. Set Iris Blades 5: the ⚠ badge says the central obstruction
    needs a circular aperture and the donut goes. Turn Depth of Field off:
    the vignette and Seidel rows grey, and the ⚠ badge says they need a
    thin lens. Undo each edit once and the previous value returns; save,
    reopen and the rows show the saved values. Switch to Cycles: the lens
    shape is ignored and the badge/report says so only where the scene uses
    it.

17. Render Outputs and lights (Q1–Q5): add a Depth Render Output and render
    tetopath: **Options > Save Image** writes the picture and the output
    beside it; an output tetopath cannot produce is named in the Engine
    Capabilities window, never silently missing. Give a light an LPE Label:
    its group reaches tetopath's group channel, and per-group AOVs are listed
    as a limit. On a Spot light turn on **Control Light Linking**, Include a
    group holding only the cube, and render: the cube is lit, a second sphere
    is not. Switch the Mode to Exclude: the sphere is lit and the cube is
    not. The status names the CPU backend it switched to; on a Mac where Metal
    is selected the same fallback happens. Put an SDF item in the included
    group: it is lit too. Switch to Cycles with the same links: both engines
    agree on which object is lit. Per-object **Receive Shadows** with links is
    reported as a difference, not silently applied.

18. SDF presentation: add a Mandelbulb from **Add Item > SDF**. The viewport
    shows its march box (no raymarched surface). In Item mode, click inside the
    box: the item is selected and its Properties tab opens; put a mesh in
    front of the box and click: the mesh picks instead. Hide the item (eye
    off) and click where the box was: nothing picks. Turn on **Show Label**:
    the item's name draws over the box. The Preview's tetopath engine draws
    the fractal inside the box; Cycles names the item as undrawn in the
    capability badge/window. Set **Step Scale** to 0.5 and render: the same
    surface (the march is slower); type 1.5: the row refuses it with a message
    and the value stays as it was.

19. SDF variants and the rotating Mandelbox: add a Julia from **Add Item >
    SDF** and open its tab. Set **Variant** to Conjugate, Abs and Celtic in
    turn: each Preview restart draws a different surface and the standard
    choice restores the original. Add a Mandelbox: set **Box Limit** to 0.8
    and the surface folds tighter; type 0: the row refuses it. Turn
    **Rotate** on and set **Rotation Angle** to 30°: the shape twists. Turn
    **Rotate** off: the axis and angle rows stay but the shape returns to
    its untwisted form. Undo returns each row to its previous value.

20. SDF Koch snowflake prism: add **Koch Snowflake** from **Add Item > SDF**
    and open its tab. The Preview draws a filled snowflake slab with a
    notched, self-similar outline inside the march box. Raise **Half
    Thickness** to 0.35: the slab gets thicker; type 0: the row refuses it and
    keeps the old value. Set **Iterations** to 4: the outline's notches
    coarsen. Undo returns both rows. Save, close and reopen: the item comes
    back with the same program and rows.

21. SDF polyhedral KIFS: add **Polyhedral KIFS** from **Add Item > SDF** and
    open its tab. The Preview draws a tetrahedral crystalline fractal inside
    the march box. Choose **Octahedron**, **Dodecahedron** and **Icosahedron**
    in the **Polyhedron** row: each solid changes the fold's symmetry and its
    **Offset** jumps to that solid's framing preset. Tune **Offset X**, then
    change the solid again: the tuned offset is kept. Type 4 in **Fold Scale**
    (or 1): the row refuses it and keeps the old value. Set **Iterations** to
    4: the chambers coarsen. Undo returns each change. Save, close and reopen:
    the item comes back with the same solid, fold scale and offset.

22. SDF Menger fold offset: add **Menger Sponge** from **Add Item > SDF** and
    open its tab. The Preview draws the classic sponge. Set **Fold Offset** to
    1.7: the tunnels widen and the walls thin. Set it to 2.3: the walls thicken.
    Type 1.5 (or 2.5): the row refuses it and keeps the old value. Undo returns
    the previous period. Save, close and reopen: the item comes back with the
    same fold offset.

23. SDF true 3D Koch surface: add **Koch Surface** from **Add Item > SDF**
    and open its tab. The Preview draws a spiky fractal shell inside the
    march box, with bumps on every face of a tetrahedron and no solid
    interior. Raise **Half Thickness** to 0.15: the shell thickens; type 0:
    the row refuses it and keeps the old value. Set **Iterations** to 4: the
    bumps coarsen. Undo returns both rows. Save, close and reopen: the item
    comes back with the same program and rows.

24. SDF bicomplex Julia: add **Bicomplex Julia** from **Add Item > SDF** and
    open its tab. The Preview draws a symmetric, bulbous fractal slice inside
    the march box. Change **Slice W** from 0.1 to 0.35: the cross-section
    changes shape (the slice is the fourth coordinate, not the constant's
    **W**). Type 4 in **Julia C Y**: the row refuses it and keeps the old
    value. Set **Iterations** to 4: the detail coarsens. Undo returns each
    row. Save, close and reopen: the item comes back with the same constant,
    slice and rows.

25. SDF planar relief: add **Planar Relief** from **Add Item > SDF** and open
    its tab. The Preview draws the Mandelbrot silhouette extruded into a thin
    slab inside the march box. Change **Set** to **Burning Ship**, then
    **Tricorn**, **Celtic** and **Buffalo**: each draws a different silhouette
    on the same slab. Raise **Half Thickness** to 0.3: the slab thickens; type
    0: the row refuses it and keeps the old value. Set **Iterations** to 8:
    the boundary coarsens. Undo returns each row. Save, close and reopen: the
    item comes back with the same set and rows. With the item turned or
    non-uniformly scaled, the placement note appears and the field is not
    drawn as a different shape.

26. SDF periodic surface: add **Periodic Surface** from **Add Item > SDF**
    and open its tab. The Preview draws a gyroid shell inside the march
    box. Choose **Schwarz P** and **Schwarz D** in the **Surface** row: each
    draws a different lattice on the same shell. Raise **Frequency** to 3:
    the lattice gets denser. Raise **Half Thickness** to 0.2: the shell
    thickens; type 0: the row refuses it and keeps the old value. Undo
    returns each row. Save, close and reopen: the item comes back with the
    same surface, frequency and thickness.

## Recorded so far (2026-12-02)

- Items 1 and the render part of 2 pass in the QA app: the Engine popup lists
  tetopath enabled and Cycles greyed out (the product offers tetopath only,
  maintainer 2026-12-04), and selecting tetopath produces a finished picture
  with no "doesn't include Cycles" error. Confirmed both on the default scene
  and on a shaderball `.lxo` loaded into the running app.
- Still to check in the app: Pause/Resume/Restart behaviour, the feature-off
  Cycles fallback (item 6), no-camera refusal, camera and mesh edit restarts,
  the unsupported-feature badge and the capability window, the OSL rows
  (item 7), ACES + exposure (item 8), the image texture/refusal pair (item 9),
  the Checker/Noise procedural pair (item 10), the environment layers
  (item 11), bump/normal maps (item 12), light-unit parity (item 13), and
  Specular F0 (item 14).

### Item 18, SDF presentation (2026-12-05)

Checked in the QA app built from branch `custom-edits` with a Mandelbulb added
from **Add Item > SDF**:

- The viewport shows only the march box (no raymarched surface). In Item mode
  a click inside the box selects the item and its Properties tab opens.
- A 1 m cube placed in front picks instead where it covers the box; clicking
  the box's uncovered part selects the box again.
- With the eye off, a click where the box was selects nothing.
- With **Show Label** on, the item's name draws over the box.
- The Preview's tetopath engine drew the fractal: the picture area was pure
  black while the Preview was paused and filled with the raymarched surface
  after Resume, finishing with `Finished · denoise`.
- **Step Scale** 0.5 rendered the same surface as the default 0.9 (march
  silhouette IoU 0.988, mean pixel difference 1/255 from denoise). Typing 1.5
  was refused with "Step Scale must be 0.1..1" and the value stayed 0.9.
- The Cycles half of the step is not reachable in the app: the Preview offers
  tetopath only (`CYCLES_PREVIEW` off, maintainer 2026-12-04). The caveat that
  names an SDF item as undrawn by Cycles is pinned by
  `cycles_capabilities_name_the_sdf_item_it_cannot_draw`, and
  `tetopath_is_the_default_and_only_offered_preview_engine` pins the picker.

Not in this pass (do not check here): node graphs and plans reused across
render jobs.

### Items 20–26, SDF wave 4 (2026-12-07/08)

Items 20–25 were driven in the QA app on 2026-12-07 (screenshots and saved
scenes in `development/tetopath-qa-wave4-shots/` and
`development/tetopath-qa-wave4-data/`): Koch prism default/thickened/iter-4;
polyhedral tetra/octa/dodeca/icosa and iterations; Menger fold 1.7/2.0/2.3;
Koch surface default/thickened/iter-4; bicomplex Julia slices 1.0–3.5 and
iter-4; planar relief all five sets. Item 25's Mandelbrot shot was
re-checked on 2026-12-08: the Preview (tetopath, `Finished · denoise:
bilateral fallback: OIDN support was not compiled in`) draws the extruded
slab with the set's silhouette. The row edits, refusals, undo and
save/reopen halves of items 20–25 are covered by the `sdf_items` and
packet tests, all green in the full-tier run recorded in `PROGRESS.md`
(2026-12-08).

Item 26 (periodic surface) was driven live on 2026-12-08: **Periodic
Surface** adds with the gyroid defaults (surface, frequency 2, half
thickness 0.1, step scale 0.5, read back over `item.channel`), the
viewport shows only its ±3.2 march box, and the Preview's tetopath engine
finishes drawing the gyroid shell. Finding: the stock camera (0, 0.75, 4)
is too close to the ±3.2 bounds, so the shell overfills the frame as a
washed-out close-up; pulling the camera back to (0, 2.5, 10) shows the
lattice. The Surface/Frequency/Half Thickness row clicks were not driven
in this pass; they are covered by the core/packet/UI tests. Saving the
periodic scene is covered by the same `sdf_items` save/reopen tests.
Image and procedural textures entered in M2 for Base Color and Roughness only
(a Specular texture is reported and uses the constant F0, which is converted
from Specular Ior Level); environment layers cover a single equirectangular image,
gradients and per-ray visibility; relief covers one UV-mapped bump or normal
image with its amplitude/scale, and displacement is reported.
