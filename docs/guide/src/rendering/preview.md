<!-- help-ids: Preview ; template: panel ; since: 0.1.2 -->
# The Preview

The **Preview** shows your scene through its render camera and refines the picture while you wait. The first frame arrives at full size; more samples smooth it out. Closing the Preview stops the render and lets its memory go.

## Opening the Preview

- Choose **Render > Preview**, or press **F8**.
- **Layout > Layouts > Render** opens the Preview beside the Shader Tree and Node View, ready for material work.

The Preview starts paused, so opening it doesn't take the machine over. With **Preferences > Rendering > Preview > Start Paused** off it starts rendering as soon as it opens; otherwise click the status button to begin.

The Preview looks through the scene's **Render Camera** unless you pick another camera in its toolbar. Editing the camera or the scene starts the render again from the first sample. A viewport zone can show the Preview instead of a floating window ([Windows and the Pie Menu](../interface/windows-pie.md)).

## Following playback

While the timeline plays, the Preview follows the playhead: each new pose starts a quick render through its **Playback Samples** cap, so an animated fractal or material changes in the window as it plays. **Options > Follow Playhead While Playing** controls this and is on by default; it needs **Automatic Geometry Updates**. With Automatic Updates off, playback changes the scene but the picture waits for **Reset Render**.

The follow keeps one render in flight. A slow pose keeps the previous picture until its first frame arrives, and the Preview never restarts faster than about twelve times a second. Scrubbing the playhead uses the ordinary restart, a moment after the frame settles.

## The toolbar

The row under the picture holds:

| Control | What it does |
|---|---|
| **Engine** | The renderer: **tetopath**, the path tracer the Preview is built around. This fork ships tetopath as its only engine, so there is no picker and no fallback. |
| **Camera** | Shows the **Render Camera** or a named camera in the scene. |
| **Shading** | **Full** or **Fast**. Fast renders like Full for now. |
| **LUT** | The display curve: **sRGB**, **ACES** or **Linear**. It changes the shown picture without rendering again. |
| **Exposure** | Display exposure in stops (EV): +1 doubles the light. It applies without rendering again. |
| **Kernel** | Opens tetopath's kernel palette: ray depths and Maximum Radiance, saved with the Render item. |

Above the picture, the **Options** menu holds **Reset Render**, **Save Image…** and the render options, and the **Effect** picker shows **(Shading)**, **Final Colour** or **Alpha**. The status button reads **Rendering**, **Paused** or **Finished**: click it to pause, carry on, or render again from the first sample. The cog opens **Preview Settings** ([Preview settings](preview-settings.md)).

## Status and capabilities

The status bar under the toolbar shows the samples done and the time taken. When a denoiser runs, it also names the filter that actually ran or its fallback, such as `denoise: bilateral fallback`.

The **Capabilities** button opens a window listing what tetopath cannot draw in this scene, so a missing material or light is named instead of silently flattened.

## Saving the picture

Choose **Options > Save Image** in the Preview window to write the picture as PNG or JPEG through the chosen LUT and exposure. Render Outputs that the engine supports are written beside it.

## Related

- [Preview settings](preview-settings.md): samples, noise threshold, denoise, dither and the status bar.
- [Render passes](../rendering/render-passes.md): the Render Outputs a picture can carry.
- [SDF items](../reference/sdf-items.md): procedural shapes and how the Preview draws them.
