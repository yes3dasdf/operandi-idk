# tetopath Preview engine (M1/M2): GUI checklist

QA app: `OPERANDI_TETOPATH=1 scripts/bundle-dev.sh` (run
`scripts/build-tetopath.sh` first). Start it with `OPERANDI_DEV_DATA` pointing
at a throwaway folder — never an installed Operandi or a real user scene.
Start from `fixtures/`-style content: one cube, one camera, one sun.

Cycles is gone from the product (hard fork, 2026-12-09): items that mention it
describe an engine-parity test or an older recorded run, not a reachable UI
choice. A build without tetopath reports that instead of switching engines.

**Getting to the nodes (UIC-157):** Layout ▸ Layouts ▸ Render is the
render-work layout. It opens the Preview window and docks the Shader Tree and
**Node View** side by side on the right; click the Node View tab to edit the
selected material's nodes. Node View can also be opened anywhere with
Cmd+Shift+N or Layout ▸ Palettes ▸ Node View.

1. Open the Preview. The toolbar's Engine row reads **tetopath**, this fork's
   only renderer: there is no engine picker and no Cycles fallback. A build
   without tetopath says so instead of switching engines. A tetopath build
   opens paused unless Preferences ▸ Rendering ▸ Preview ▸ Start Paused is
   off; the status button starts the render. The picture arrives at full size
   and refines as samples accumulate (the status strip's sample count climbs).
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
6. (Feature-off build: `OPERANDI_TETOPATH=0 scripts/bundle-dev.sh`.) The
   Preview says the build doesn't include the tetopath renderer and renders
   nothing; there is no fallback and no engine picker. Preview Settings and
   the status strip still draw.
7. Set Material on a tagged polygon: put a small OSL shader in **OSL Source**
   (Role Surface), press OK, and render it with tetopath. The picture uses
   the shader. Undo/redo puts the previous program back. Clear the source in
   a second edit: the tag renders its Principled values again.
8. In the Preview header pick **LUT: ACES**, then drag **Exposure** to
   +1 EV and −1 EV: the picture brightens/darkens at once, with the sample
   count unchanged (no restart). Set LUT back to sRGB and Exposure to 0 EV,
   save a picture, and check it matches the screen.
9. Put a plain image on a material's Base Color (an Image Map layer with its
   UVs on the mesh, or a UV Map node's scale/rotation): the tetopath picture
   shows the image with the same framing and colour as the parity test. Change the image's Tiling to Mirror (or feed Base Color through a
   Mix node): the ⚠ badge names the input and the picture falls back to the
   channel's constant — never a wrong texture. Put an image on Specular Ior
   Level: the badge says its texture is not linked and the surface keeps the
   constant F0. Put a Checker (zones 0.25 / 0.5) on Specular Ior Level
   instead: the highlight strength follows the zones (remapped to F0).
10. Add a Checker layer (Solid projection, Transition Width 0) to a
    material's Base Color: the tetopath picture shows the two zone colours in
    the expected cells. Repeat with a Noise layer (Fractal): tetopath's own
    value noise draws it and the ⚠ badge says how it is approximated. Set the
    Checker's Transition Width above 0 and switch to a Turbulence noise: the
    badge names each and the picture falls back to the constant. Rotate and
    scale the locator: the pattern follows in both engines.
11. Give the scene an environment with an equirectangular HDRI image layer:
    the tetopath picture shows the HDRI sky, and turning the environment's
    locator turns the picture the same way. Switch the Environment Material
    to 2 Color Gradient: the sky/ground split shows. Set it to 4 Color Gradient:
    the zenith, sky, ground and nadir colours and both exponents show exactly,
    including a hard horizon when Sky and Ground differ, with no approximation
    badge. Set it to Overcast: the horizon sky is a third of the zenith and the
    lower hemisphere is the nadir, with no approximation badge. Set it to
    Physically-based Daylight: with no Sun Light its four colours and exponents
    show exactly; with a Sun Light the ⚠ badge says the gradient is drawn
    without a scattering sky or sun disc. Add a second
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
    Switch the layer to an Image Map with a greyscale height: the mesh
    moves with the height and the ⚠ badge notes tetopath reads the image's
    red channel. Set a zone value outside −1..1:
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
    matching the physical formula within noise. Repeat with a Spot of the
    same strength (same brightness at the centre), an Area light 1×0.5 m
    whose radiance is 1, and the Sun: framing and exposure stay physical. Change an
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
    the palette shows the saved values; save, reopen and the Kernel palette
    still shows them, with its tetopath-only rows.

16. Camera lens shape: select the camera, open **Camera View** and set
    **Pixel Aspect** 2. The tetopath picture stretches the horizontal film
    (the cube gets narrower); tetopath is the only engine, so the row always
    has its effect. Set it back to 1. In
    **Camera Effects ▸ Lens Shape** turn on Depth of Field first, then set
    Aperture Aspect 2, Roundedness 1, Edge 0.3 and Central Obstruction 0.4
    with Iris Blades 0: the bokeh becomes an ellipse with a soft, donut
    centre. Set Iris Blades 5: the ⚠ badge says the central obstruction
    needs a circular aperture and the donut goes. Turn Depth of Field off:
    the vignette and Seidel rows grey, and the ⚠ badge says they need a
    thin lens. Undo each edit once and the previous value returns; save,
    reopen and the rows show the saved values. The report names any lens
    value tetopath cannot honour instead of silently ignoring it.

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
    group: it is lit too. Per-object **Receive Shadows** with links is
    reported as a difference, not silently applied.

18. SDF presentation: add a Mandelbulb from **Add Item > SDF**. The viewport
    shows its march box (no raymarched surface). In Item mode, click inside the
    box: the item is selected and its Properties tab opens; put a mesh in
    front of the box and click: the mesh picks instead. Hide the item (eye
    off) and click where the box was: nothing picks. Turn on **Show Label**:
    the item's name draws over the box. The Preview's tetopath engine draws
    the fractal inside the box; anything tetopath cannot draw is named in the
    capability badge/window. Set **Step Scale** to 0.5 and render: the same
    surface (the march is slower); type 1.5: the row refuses it with a message
    and the value stays as it was.
    **Scale check:** set **Field Scale** to 2: the march box doubles, clicking
    the enlarged box picks the item, and the read-only line reports effective
    scale 2 with the doubled world bounds; **Preview** renders the enlarged
    fractal without clipping. Set **Scale Factor** (Item Transform) to 3 on one
    axis: all three axes change together (linked uniform scale) and the
    readout reports effective scale 6; the box, picking, Preview and a final
    render all agree. Type an axis-only scale by unlinking first (non-uniform),
    or rotate the item: **Properties** names the refusal, the box turns dashed,
    and **Preview > Capabilities** reports the SDF as not rendered. Restore the
    uniform unrotated state: it renders again. Key **Field Scale** and **Scale
    Factor**, scrub the playhead: Preview follows both poses. Undo and
    save/reopen keep both scale values separately.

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

- Items 1 and the render part of 2 pass in the QA app: the toolbar reads
  **Engine: tetopath** (the product has no picker since 2026-12-09) and a
  finished picture appears. Confirmed both on the default scene and on a
  shaderball `.lxo` loaded into the running app.
- Still to check in the app: Pause/Resume/Restart behaviour, the feature-off
  build's "not included" message (item 6), no-camera refusal, camera and mesh
  edit restarts,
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
- The Cycles half of the step was removed with the engine on 2026-12-09
  (hard fork): the Preview has no engine picker and no Cycles fallback.
  `tetopath_is_the_only_preview_engine` pins the default.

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

### Item 27, SDF material shader nodes (2026-12-09)

Not yet driven in the GUI pass; the create/select/open halves are covered by
`open_shader_nodes_creates_the_group_and_opens_it` and the core
`ensure_material_creates_the_tag_group_from_its_stored_settings` test.

- Add an SDF item, set its Material **Name** to a new tag (e.g. `test`): the
  note says the shader tree has no group for it and the Preview shades it
  with the tree's defaults.
- Click **Open Shader Nodes**: a `test` Material Group appears in the Shader
  Tree with its Material selected, the Shader Tree panel comes forward and
  the Node View docks under the views showing the group. Edit the Material's
  colour in the Node View or Shader Tree: the Preview redraws the surface in
  the new colour. One Undo removes the created group; Redo restores it.
- Click again: the same group reopens, nothing is created.
- With the tag empty (**Default**): the Base Material is selected in the
  Shader Tree and the status line says a named material is needed to edit
  nodes.

### Item 28, SDF material OSL (2026-12-09)

Not yet driven in the GUI pass; covered by the core/app tests and the
ignored Metal probe `sdf_julia_osl_material_renders_on_metal`.

- With a named tag on an SDF item, paste the guide's Julia surface example
  (`reference/sdf-items.md`) into **OSL Source**, leave **OSL Role** on
  Surface and click out of the field: the note above the rows now says the
  material shades it with its OSL surface, and the tetopath Preview (Metal)
  redraws the fractal coloured by the Julia iteration over `P.x`/`P.y`
  (orange at the edges, deep blue inside). The final still shows the same
  surface: Cycles is gone from this fork.
- Empty the source and click out: the program is cleared (one Undo brings
  it back).
- Set the role to Pattern with a source present: the Preview reports the
  pattern refusal by name instead of drawing it.

### Item 29, final still through tetopath (2026-12-09)

Not yet driven in the GUI pass; the CPU oracle is tested by
`cpu_backend_renders_a_still_and_reports_progress` and the window lifecycle
by the existing render tests.

- New scene, add a cube, a camera (set as Render Camera) and a light. Render
  > Render (F9): the Render window opens, the picture fills in as the sample
  counter climbs, and the status ends "Rendered in … on tetopath (Metal)".
  There is no Cycles pass anywhere in the run. Pause shows **Paused** in the
  strip and the clock stops; Resume carries on.
- Pause, Resume, Finish (keeps the samples so far) and Cancel (keeps
  nothing) behave as before. Add a **Depth** Render Output and render again:
  its picture is saved beside the beauty render.
- The Preview pauses while the still runs and carries on afterwards.

### Item 30, no region tool (2026-12-09)

- The Render window has no **Render Region**, **Clear Region** or **Region**
  control. A plain drag on a zoomed picture pans it; a click does not make a
  region. When the scene names a region (an old saved setting), the render
  refuses it by name instead of cropping the display.

### Item 31, a build without tetopath (2026-12-09)

- Run a build without `--features tetopath`: Render > Render reports that
  the build doesn't include the tetopath renderer and opens no picture. It
  does not fall back to Cycles. Render and Preview are still lit in the
  menus and the Render button is enabled; neither says "no Cycles
  renderer".

### Item 32, Render Frame Range (2026-12-09)

Not yet driven in the GUI pass; covered by
`render_frame_range_writes_numbered_frames_through_the_still` and
`cancelling_a_frame_range_stops_the_current_still`.

- Animate > Render Frame Range over frames 0..2: one numbered
  `Shot_0000.png` per frame lands in the folder, the timeline progress
  counts up, and the status ends "Rendered 3 frames to ...".
- Start a range on a slow scene and cancel it (timeline Cancel): the queue
  and the frame being rendered stop, and no file appears for that frame.

### Item 33, preset thumbnails (2026-12-09)

Not yet driven in the GUI pass; the backdrop compositing is covered by
`backdrop_replaces_only_where_depth_misses`.

- Open the preset browser on a folder of material presets without stored
  pictures: tiles show placeholders first and fill in with tetopath renders
  of the cutaway ball over the grey gradient, without the window stalling.
  Reopen the folder: the cached renders show at once.
- Run F9 while thumbnails are rendering: the still goes first and the
  thumbnails follow.

### Item 34, matcap renders (2026-12-09)

Verified on the CPU oracle outside the GUI pass (not driven in the app).

- `operandi-app --render-matcap Gold out.png --hdri <sky.hdr>`: the sphere
  fills the circle, the corners are black (alpha 0 with `--transparent`),
  and the centre is the look's material lit by the HDRI. `--batch` writes
  every look plus CREDITS.txt naming tetopath.

### Item 35, the Tetopath layout and the Live Render strip (2026-12-10)

QA app: `scripts/bundle-dev.sh`, with a fresh `OPERANDI_DEV_DATA` folder —
never an installed Operandi or a real user scene.

- Start on a fresh profile: the window opens on **Tetopath**, the first and
  starred layout in Layout ▸ Layouts and in the Layouts pie. The Live Render
  strip runs along the top; Preview is the front tab of the centre group,
  3D View behind it; Shader Tree sits above Properties on the right;
  Schematic / Node View / Command History run under the centre.
- Strip **Live**: the Preview opens and starts even with Start Paused on;
  the dot turns orange and the sample count climbs. **Stop** closes the
  Preview and the dot goes grey. Pressing Pause/Resume on the strip and in
  the Preview window keeps both in step.
- Turn strip **Auto** off, move the cube: the picture holds. Click **Sync**:
  the picture rebuilds and "Preview synced from the scene" shows for a few
  seconds. Turn Auto on and move the cube: the picture restarts by itself.
- Paint enough of the Preview to have a picture, click **Snapshot**: one
  numbered file lands in the Renders folder, the Render window history gains
  it, and the strip shows "Snapshot saved …". Snapshot never restarts the
  render; with no picture the button is greyed and says why.
- Strip **Exposure** matches the Preview toolbar; **Quality** picks
  Draft/Normal/Extended/High, the Preview restarts at the new stop, and a
  hand-tuned sample count shows "Quality: Custom". Preview Settings shows
  the same three rows; a final render keeps the Render item's values.
- Switch to **Model** and back: the layout and its front tabs return.
  Restart the app: it still opens on Tetopath. An existing profile that had
  another layout does not jump to Tetopath.
- Narrow the window: the strip wraps to a second row instead of clipping a
  control. A build without the `tetopath` feature opens the layout with the
  Preview's "not included" state and a disabled strip, not a crash.

### Item 36, playback follows the playhead (2026-12-10)

Not yet driven in the GUI pass; the follow and cap are covered by
`playback_follows_the_playhead_at_the_playback_cap`,
`playback_follow_waits_for_the_first_frame` and
`playback_samples_is_a_cap_not_a_new_target`.

- Add a Mandelbulb, key `power` 2 → 8 → 2 over frames 0/48/96 with smooth
  keys, open the Preview and press Play. With **Automatic Geometry Updates**
  and **Options > Follow Playhead While Playing** on, the fractal changes
  continuously (about 12 poses a second) instead of stepping roughly three
  times a second. The status bar's sample target reads the **Playback
  Samples** value (16).
- Turn Follow Playhead off: the picture still catches up, but at the
  ordinary ~5 Hz restart. Turn Automatic Geometry Updates off: playback
  leaves the picture alone until **Reset Render**.
- Pause the Preview (status button) while the timeline plays: the picture
  holds; Resume restarts at the current pose. Scrub while stopped: the
  picture catches up after the settle.
- Set **Playback Samples** to 8 and 32: the first pose is noisier and
  cleaner; the normal **Samples** target is untouched. Set **Samples** below
  the cap: the cap never raises it.
- Close the Preview during playback and reopen it: no stale frame or crash.

### Item 37, tetopath graph nodes popover (2026-12-10)

Not yet driven in the GUI pass; covered by
`tetopath_graph_opens_as_a_popover_and_toggles`,
`tetopath_layer_has_a_nodes_popover_button` and
`shader_nodes_and_preview_lead_the_header_cluster`.

- Import a tetopath `.mrx` scene as a Node Material. Its layer's
  Properties shows the tetopath note on its own line, with **Nodes** and
  **Show Graph** buttons on the row below (both visible in a narrow
  Properties panel).
- Click **Nodes**: the graph opens read-only in the Node View as a popover
  by the button; the layout does not change and no Node View tab is
  docked. Roll off, press Esc or click **Nodes** again to close it; the
  circle pins it. Clicking another tetopath layer's **Nodes** swaps the
  graph inside the open popover.
- The graph's own Properties in the **Nodes** section has the same button.
  `operandi.nodeMaterial.showGraph layer:<id> popover` does the same.
- Import a tetopath `.mrx`: the layer's Properties lists the Material's
  channels (albedo/roughness/specular/ior/transmission/coat/sheen/
  emission…), except a channel a texture node drives. Edit one (say
  roughness) and the Preview/F9 render changes; undo returns it. The
  **Nodes** popover shows the same graph read-only with those inputs.
- In that popover/panel, click a teto node: edit its channels (numbers,
  colours, the model choice), **Add node** a Checker/Noise/Color/Image,
  wire its output into a channel under **Connect to**, disconnect with
  ✕, delete it — each edit undoable, the Preview reflecting the graph.
  Dragging on the canvas from a node's output socket (right edge) onto a
  channel socket (left edge) wires the same; the drag line follows.
- Drag the Node View popover by its title strip past the main window's
  edge: it tears off into a floating Node View window that can be moved
  anywhere (another screen included) and shows the same graph; drag that
  window's title strip back over the main window to dock it. Other
  popovers (Items, Toolbox…) stay inside when dragged out.
- The 3D view header's right cluster leads with **Shader Nodes** (nodes
  icon and label) and **Pview** (eye icon and label), left of Pan: Shader Nodes pops the selected
  layer's nodes (or the active item's material), lit while open; Preview
  opens the Preview window and is lit while it is open. The bottom bar no
  longer has a Preview button (Render stays).

### Item 38, realistic lens and depth-aware fog (2026-12-12)

Not yet driven in the GUI pass; covered by
`the_petzval_preset_sets_the_lens_shape_in_one_step`,
`realistic_lens_edits_round_trip_and_old_scenes_load_thin`,
`the_realistic_lens_replaces_the_synthetic_lens`,
`fog_becomes_a_post_layer` and `fog_note_names_the_result_or_nothing`.

- A perspective camera with Depth of Field on: tick **Realistic Lens**
  in Lens Shape. **Lens Preset** (Petzval 100mm / 85mm) is enabled;
  **Lens Distortion**, **Seidel Aberrations** and the optical vignette
  rows are greyed with the reason. **Apply Petzval-like** turns it on
  with the 100mm preset in one step; undo returns to the thin lens.
- Render (F9) or Preview with it on: the picture goes through the
  glass (its focal length comes from the prescription). Turn Depth of
  Field off and render again: the thin lens renders and the report
  names why.
- Image Processing > **Fog**: raise **Density**; Start, Fog Colour,
  Height and Height Falloff enable. The next render fades with depth
  and the status bar line ends with the fog result (`fog: depth`); with
  the height falloff up it needs the position guide, which tetopath
  resolves itself.

### Item 39, AI light votes and the firefly clamp (2026-12-12)

Not yet driven in the GUI pass; covered by
`kernel_carries_light_votes_and_the_firefly_clamp`,
`light_votes_note_names_the_counts_or_nothing`,
`light_path_ticks_reach_the_render_settings` and the Render item's
version-98 save/reopen tests.

- Preview > **Kernel**: **Light Sampling** reads **Uniform**. **AI Light
  Updates** and **AI Update Strength** are greyed with "Only with AI
  light sampling".
- Pick **AI votes**: both rows enable; change the strength (say 0.5).
  **Firefly Clamp** at 0 is off; raise it to 25. Undo once per gesture
  and the whole Kernel edit returns as one Render step.
- Render a scene with 16 or more lights on **AI votes**: the status bar
  ends with `light votes: ai: N updates, M observations` (N grows past 1
  on longer renders). Turn **AI Light Updates** off and render again: the
  count stays at 1 (the table builds once, then freezes). Under 16
  lights, or on **Uniform**, the picture is unchanged and no vote line
  appears.
- Save and reopen the scene: the sampling choice, update toggle,
  strength and clamp come back (native version 98); an older scene
  loads with Uniform and no clamp.

### Item 40, grading post: blur, sharpen, white balance, curve (2026-12-12)

Not yet driven in the GUI pass; covered by
`grading_rows_become_post_layers`,
`grading_rows_round_trip_and_old_json_loads_identity`,
`validate_refuses_out_of_range_settings`, the Preview mapping assertions
in `light_path_ticks_reach_the_render_settings` and the version-99 case
in `render_item`.

- Image Processing > **Blur**: **Max Radius** is greyed with "Set Sigma
  above 0 first". Raise **Sigma** (say 2.5): the radius enables; the
  next render softens with depth-independent blur.
- **Sharpen**: raise **Amount**; **Sigma**/**Threshold** enable. The next
  render gains edge bite; Amount 0 restores the plain picture.
- **White Balance**: **Manual** shows **White Point** enabled and
  **Strength** greyed ("Only in Auto mode"); pick **Auto** and the two
  swap. Manual with a warm white point (say 1.2, 1.0, 0.8) cools the
  next render.
- **Curve**: **Exposure** +1 doubles the brightness on the next render;
  **Saturation** 0 gives black and white; each row resets with its own
  reset, and returning every row to its default removes the layer.
- Save and reopen: blur/sharpen/white-balance/curve settings come back
  (native version 99); an older scene loads with every layer off.

### Item 41, Bloom and Glare in tetopath (2026-12-12)

Not yet driven in the GUI pass; covered by
`bloom_and_glare_become_tetopath_layers` and the rewritten
`post_effects_ui_tests`.

- Image Processing > **Bloom**: there is no **Tint** row any more.
  **Intensity** stops at 100 %. Tick **Bloom**, set Threshold/Intensity/
  Radius and render again: the glow is in the rendered picture (the
  shown finished picture does not change until the re-render).
- **Glare**: **Streaks** now fans from **Angle** over a half circle
  (2 is one line, 4 a fan), not a full cross. Render again to see it.
- Save Image in PNG and in EXR: both files carry the glow/streaks as
  rendered; Depth still saves its true numbers.
- An older scene with Bloom on opens with the same values ticked;
  a script-set tint still saves but no longer colours the glow.

### Item 42, Lens Flare (2026-12-12)

Not yet driven in the GUI pass; covered by
`lens_flare_becomes_a_tetopath_layer`, the core range/round-trip tests,
the version-100 ladder test and the MCP get/set/save test.

- Image Processing > **Lens Flare**: there is no **Tint** row. Tick
  **Lens Flare**, lower **Threshold** until a light or glint flares, and
  set **Strength** (100 % is tetopath's cap) and **Extent** (0.25-4).
  Render again: ghosts and a primary highlight appear opposite the
  bright point, the primary taking the camera aperture's blade shape.
- **Greyed rows**: with Lens Flare off, Threshold, Strength and Extent
  are greyed with "Lens Flare is off" (UIC-117).
- Save and reopen: the flare settings come back (native version 100);
  a 99 build refuses the file with "Lens Flare settings require native
  version 100".
- Script: `render_settings_set` takes `lens_flare`,
  `lens_flare_threshold`, `lens_flare_strength` and
  `lens_flare_extent`; `render_settings_get` reports them.

### Item 43, Post FX controls, denoise A/B and new post layers (2026-12-16)

Not yet driven in the GUI pass (the Metal toolchain is missing on this
machine, so no QA app build); covered by `post_effects_ui_tests`,
`preview_and_final_settings_agree_for_post_and_denoise`,
`preview::tests` denoise A/B tests, the core/packet/MCP tests and tetopath
`post_smoke` (397 checks) plus `post_linear_film_smoke` (9 checks).

- Image Processing and the Preview's **Post FX** palette stay editable while a
  tool is live; only rows that depend on a layer/mode are greyed, each with
  its reason (for example "Bloom is off", "LUT is off", "Only OIDN uses
  Denoise Quality and Device"). With all layers off, every enable row remains
  clickable.
- **Warp RGB** (provisional, host CPU layer): tick it, raise **Amount** and
  adjust **Red/Green/Blue**, **Direction** and **Smoothing**; switch **Wrap**
  between Clamp/Repeat/Reflect. Set **Channel Spread**, raise **Ripple** and
  edit the now-enabled **Channel Phase**, **Ripple Period**, **Ripple Phase**
  and **Ripple Falloff** (they stay greyed with the reason "Ripple is off"
  while Ripple is 0). Render: channels separate according to their weights
  and directions, the radial ripple modulates their push, and Amount 0 / all
  weights 0 give the unwarped film.
- **Curve** point rows: type `0,0 0.5,0.8 1,1` into **Master Points**; a bad
  list (`0,0 0,0`) shows the parse error and leaves the curve unchanged.
  Repeat for Red/Green/Blue/Hue.
- **LUT**: **File** stays editable while off. Choose a `.cube` with
  **Browse...** or type a path, tick **LUT**, set **Amount**, render; a
  missing or invalid file reports its named error in the status line rather
  than silently doing nothing.
- **Hot Pixels** and **Clamp**: tick each and edit **Threshold** and **Max**;
  render to see isolated spikes replaced and values clamped.
- **Bloom/Glare**: check spread start/end, spectral glow, scale with film
  size, angle blur and the **Tint** colour rows; tint now reaches tetopath.
- **Preview Settings**: switch **Denoise** methods Auto/OIDN/À-trous/MetalFX
  and test Strength/Quality/Device/Guides gating and the status line. The
  master **Denoise** switch off leaves the scene undenoised.
- Undo/redo and save/reopen: each edit is one Render Settings step (a drag is
  one step); a scene with any of these rows used writes native version 101–105
  and reopens with the same values, while a default scene keeps its older
  version and packet.

### Phase 7 verification, outside the app (2026-12-10)

The automated half of Phase 7 is green; the items above still need a person
at the screen. Run on an Apple M4 (Metal 4) with the feature build:

- `metal_backend_renders_a_still`, `metal_publishes_progressive_frames`,
  `sdf_julia_osl_material_renders_on_metal` and
  `metal_backend_renders_a_large_mesh` (131,072 triangles at 64x64 / 2 spp,
  216 ms) pass with `--ignored`.
- The 1080p `preview_performance_sweep` reaches 16 frames at 512 spp
  (first frame 77.8 ms cold, 29.8 ms warm, about 224 ms between frames), and
  `preview_repeated_starts_do_not_grow_memory` passes.
- `denoise_sweep` shows MetalFX working; `auto` falls back to the bilateral
  filter because this dylib has no OIDN support compiled in.
- Frame range, AOVs/EXR and the build-without-tetopath refusal have
  automated tests; items 29, 31, 32 and 33 are those same paths in the app.
- The release app built with `--features tetopath` ran
  `--render-matcap Gold ... --hdri fixtures/usd/usd_t1/sky.hdr` at 128 px and
  wrote its picture through tetopath Metal, with no Cycles library in the
  build (item 34's CLI path, now on the product backend).
- Still to do: a launch on a signed, notarized build on a clean machine
  (this machine has only an Apple Development certificate).
