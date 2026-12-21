<!-- help-ids: Preview ; template: panel ; since: 0.1.2 -->
# The Preview

The **Preview** shows your scene through its render camera and refines the picture while you wait. The first frame arrives at full size; more samples smooth it out. Closing the Preview stops the render and lets its memory go.

## Opening the Preview

- Choose **Render > Preview**, or press **F8**.
- Click the **Pview** button (eye icon and label) at the top right of a
  3D view, beside **Shader Nodes**.
- **Layout > Layouts > Render** opens the Preview beside the Shader Tree and Node View, ready for material work.

The Preview starts paused, so opening it doesn't take the machine over. With **Preferences > Rendering > Preview > Start Paused** off it starts rendering as soon as it opens; otherwise click the status button to begin.

The Preview looks through the scene's **Render Camera** unless you pick another camera in its toolbar. Editing the camera or the scene starts the render again from the first sample. A viewport zone can show the Preview instead of a floating window ([Windows and the Pie Menu](../interface/windows-pie.md)).

## Following playback

While the timeline plays, the Preview follows the playhead: each new pose starts a quick render through its **Playback Samples** cap, so an animated fractal or material changes in the window as it plays. **Options > Follow Playhead While Playing** controls this and is on by default; it needs **Automatic Geometry Updates**. With Automatic Updates off, playback changes the scene but the picture waits for **Reset Render**.

The follow keeps one render in flight. A slow pose keeps the previous picture until its first frame arrives, and the Preview never restarts faster than about twelve times a second. Scrubbing the playhead uses the ordinary restart, a moment after the frame settles.

## Lens shape

A camera's **Lens Shape** section (in its Properties) shapes how tetopath's thin lens works: aperture aspect, roundedness, edge and central obstruction, optical vignette, and the Seidel aberrations (spherical, coma, astigmatism, field curvature). They need Depth of Field on a perspective camera; the 3D view stays sharp. **Realistic Lens** instead traces the primary rays through a glass prescription: tick it and pick a **Lens Preset** (**Petzval 100mm** or **Petzval 85mm**). The glass supplies the distortion, aberrations and vignetting, so **Lens Distortion**, the **Seidel Aberrations** and the optical vignette rows grey out while it is on, and it needs Depth of Field (a focus distance) on a perspective camera. **Apply Petzval-like** turns Realistic Lens on with the Petzval 100mm preset in one step.

## Light sampling and the firefly clamp

The lower rows of the **Kernel** palette shape how tetopath gathers light; like the ray depths, they are saved with the Render item.

**Light Sampling** is **Uniform**, the default, which picks lights from their power, or **AI votes**, which watches the brightness each light actually contributes and folds that into the choice. The "AI" here is plain statistics, and below 16 lights the two are identical. With **AI votes** chosen, **AI Light Updates** keeps rebuilding that table from each new batch of samples (on by default; off builds it once after the first few samples and then leaves it frozen), and **AI Update Strength** sets how quickly it follows them: 0.25 by default, lower is steadier. The two update rows grey out while sampling is **Uniform**, since they would do nothing.

**Firefly Clamp** puts an absolute ceiling on a sample's luminance, direct light included, so a stray path cannot sparkle. 0 is off and the default; it quiets fireflies but can also dull real highlights, so raise it only as far as the scene needs.

## The toolbar

The row under the picture holds:

| Control | What it does |
|---|---|
| **Engine** | The renderer: **tetopath**, the path tracer the Preview is built around. This fork ships tetopath as its only engine, so there is no picker and no fallback. |
| **Camera** | Shows the **Render Camera** or a named camera in the scene. |
| **Shading** | **Full** or **Fast**. Fast renders like Full for now. |
| **LUT** | The display curve: **sRGB**, **ACES** or **Linear**. It changes the shown picture without rendering again. |
| **Exposure** | Display exposure in stops (EV): +1 doubles the light. It applies without rendering again. |
| **Kernel** | Opens tetopath's kernel palette: ray depths, Maximum Radiance, light sampling and the firefly clamp, saved with the Render item. |

Above the picture, the **Options** menu holds **Reset Render**, **Save Image…** and the render options, and the **Effect** picker shows **(Shading)**, **Final Colour** or **Alpha**. The status button reads **Rendering**, **Paused** or **Finished**: click it to pause, carry on, or render again from the first sample. The cog opens **Preview Settings** ([Preview settings](preview-settings.md)).

## Status and capabilities

The status bar under the toolbar shows the samples done and the time taken. When a denoiser runs, it also names which method ran and its fallback details, such as `oidn metal fast`, `atrous cpu` or `denoise: bilateral fallback`; pick the method in **Preview Settings** or the toolbar's **Post FX** palette (see [Preview settings](preview-settings.md)). With **AI votes** light sampling it adds the finished generation's vote counts, such as `light votes: ai: 3 updates, 12345 observations`, so you can see the table learning; **Uniform** sampling adds nothing.

The **Capabilities** button opens a window listing what tetopath cannot draw in this scene, so a missing material or light is named instead of silently flattened. Checker and Noise amounts on **Specular Ior Level** draw (each zone is remapped to a reflectance), an image height on **Displacement** bakes into the mesh, and a constant Transparent or Glass layer maps to transmission; an image on Specular Ior Level, a node-driven glass amount, frosted-glass roughness and the engine limits (panoramic cameras, portals, light groups as passes, region rendering) stay in the window's *Not supported yet* list.

Environment gradients draw exactly for **Constant**, **2 Color Gradient**, **4 Color Gradient** and **Overcast**; the 4 Color Gradient carries its zenith, sky, ground and nadir colours, its two exponents and its hard horizon when sky and ground differ. **Physically-based Daylight** with no Sun Light draws its 4 Color Gradient exactly. With a Sun Light it draws the same colour gradient instead of a scattering sky or sun disc, and the Capabilities window names that omission. A constant layer blended non-linearly is exact at the gradient's corner colours and reported between them.

The **Log** button beside it (or **Options > Tetopath Log…**) opens the **Tetopath Log** window, a running record with two tabs. **Events** lists what the Preview asked tetopath for and what came back, oldest first: each render's start (size and samples), its translation report entries, the denoise and fog results, light-vote counts, and whether it finished or failed and why. **Native** holds the renderer's own diagnostic lines (`shader.load: …`, `publish.stats: …`, archive and subdivision warnings) — the same lines tetopath writes to its stderr. The shader-load and publish-stats lines are verbose diagnostics and only print when `TETOPATH_SHADER_STATS=1` or `TETOPATH_PUBLISH_STATS=1` is set in Operandi's environment, for example when launching the app from a terminal; warnings always appear. **Copy** copies the visible tab and **Clear** empties it. The log keeps the last 500 lines per tab across renders.

## Saving the picture

Choose **Options > Save Image** in the Preview window to write the picture as PNG or JPEG through the chosen LUT and exposure. Render Outputs that the engine supports are written beside it.

## Related

- [Preview settings](preview-settings.md): samples, noise threshold, denoise, dither and the status bar.
- [Render passes](../rendering/render-passes.md): the Render Outputs a picture can carry.
- [SDF items](../reference/sdf-items.md): procedural shapes and how the Preview draws them.
