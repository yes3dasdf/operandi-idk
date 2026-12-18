<!-- help-ids: render, Open Render Window ; template: panel ; since: 0.1.2 -->
# The Render window

The **Render window** shows a final picture of your scene, rendered at the size and sample count the Render item asks for. Choose **Render > Render** or press **F9**; the window opens and the picture fills in as the render progresses. Closing it stops the render.

## What it renders

- The scene's **Render Camera**. A scene with no camera renders from the viewport camera instead.
- The Render item's settings: resolution, samples, Ray Depth rows and the denoise choice.
- Every enabled **Render Output** as a second picture beside the beauty picture ([Render passes](render-passes.md)).
- **Render Frame Range** (Animate menu) renders each frame through the same window path, one picture per frame. Cancelling the range stops the queue and the frame being rendered, and writes nothing for that frame.

This fork renders with **tetopath**, the same engine as the Preview ([The Preview](preview.md)). There is no renderer picker for the built-in engine and no second engine to fall back on.

## While it renders

| Control | What it does |
|---|---|
| **Pause** | Holds the render where it is; the picture stays. Press **Resume** (or **P**) to carry on. |
| **Finish** | Stops adding samples, denoises and keeps the picture it has. |
| **Cancel** | Stops and keeps nothing. |

The status strip shows the sample count, the time taken and the denoiser's own word for the filter that ran. A small picture of the render fills in as samples accumulate; the window's own status line names the device (for example `tetopath (Metal)`) and where the picture was saved.

There is no render region: a plain drag on a zoomed picture pans it. The whole picture is always rendered, and an old scene that still names a region is reported instead of quietly cropping.

## The picture and its history

Every finished render joins the **Recent Frames** strip on the left as a float OpenEXR file, so you can compare and load earlier pictures without saving first. **Save Image…** writes the shown picture as PNG or JPEG through the chosen display transform.

A finished render is also saved to Pictures > Operandi Renders when **Preferences > Rendering > Also Save Every Render to Pictures** is on. An MCP `render` call always writes a file it can read back.

The side panel has **Image Processing** (Bloom and Glare on the finished picture, [Image Processing](image-processing.md)) and **Statistics** (size, samples, time, triangles and where it rendered).

## Related

- [The Preview](preview.md)
- [Preview settings](preview-settings.md)
- [Render passes](render-passes.md)
- [Image Processing: Bloom, Lens Flare and Glare](image-processing.md)
