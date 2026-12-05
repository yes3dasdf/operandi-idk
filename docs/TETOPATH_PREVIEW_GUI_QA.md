# tetopath Preview engine (M1/M2): GUI checklist

QA app: `OPERANDI_TETOPATH=1 scripts/bundle-dev.sh` (run
`scripts/build-tetopath.sh` first). Start it with `OPERANDI_DEV_DATA` pointing
at a throwaway folder — never an installed Operandi or a real user scene.
Start from `fixtures/`-style content: one cube, one camera, one sun.

**Getting to the nodes (UIC-157):** Layout ▸ Render is the render-work
layout. It opens the Preview window and docks the Shader Tree and **Node
View** side by side on the right; click the Node View tab to edit the
selected material's nodes. Node View can also be opened anywhere with
Cmd+Shift+N or Layout ▸ Palettes ▸ Node View.

1. Open the Preview. The Engine popup lists **Cycles** and **tetopath**;
   tetopath is enabled in this build. Selecting it starts a render through
   the scene camera. The picture arrives at full size and refines as samples
   accumulate (the status strip's sample count climbs).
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
6. Switch Engine back to Cycles and then to tetopath again: both pictures
   draw; the warning from the tetopath render is cleared on an unchanged
   scene and returns on the next tetopath render.
7. Set Material on a tagged polygon: put a small OSL shader in **OSL Source**
   (Role Surface), press OK, and render it with tetopath. The picture uses
   the shader. Undo/redo puts the previous program back. Clear the source in
   a second edit: the tag renders its Principled values again. Repeat with
   Cycles selected: it renders the Principled surface throughout and the
   source is not a crash.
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
    …" in a build without OIDN, "denoise: oidn …" with OIDN built). The
    picture itself does not change yet for that filter: tetopath runs it on
    the display stage and the Preview shows the linear film (Q3b in the
    integration TODO). Turn **MetalFX Denoise** on (macOS 26 and an M3 or
    newer): the suffix becomes "denoise: metalfx" and the picture refines
    smoothly, because MetalFX denoises the film itself. On a machine where
    MetalFX is unavailable the suffix names the fallback instead of
    pretending. Turn Denoise off: the suffix disappears.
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

## Recorded so far (2026-12-02)

- Items 1 and the render part of 2 pass in the QA app: the Engine popup lists
  both engines with tetopath enabled, and selecting tetopath produces a
  finished picture with no "doesn't include Cycles" error. Confirmed both on
  the default scene and on a shaderball `.lxo` loaded into the running app.
- Still to check in the app: Pause/Resume/Restart behaviour, no-camera refusal,
  camera and mesh edit restarts, the unsupported-feature badge and the
  capability window, switching back to Cycles and again to tetopath, the OSL
  rows (item 7), ACES + exposure (item 8), the image texture/refusal pair
  (item 9), the Checker/Noise procedural pair (item 10), the environment
  layers (item 11), bump/normal maps (item 12), light-unit parity (item 13),
  and Specular F0 (item 14).

Not in this pass (do not check here): node graphs, AOVs/EXR, and
plans reused across render jobs.
Image and procedural textures entered in M2 for Base Color and Roughness only
(a Specular texture is reported and uses the constant F0, which is converted
from Specular Ior Level); environment layers cover a single equirectangular image,
gradients and per-ray visibility; relief covers one UV-mapped bump or normal
image with its amplitude/scale, and displacement is reported.
Also still planned, not built: lens distortion in the render, and aperture
shape / vignette controls.
