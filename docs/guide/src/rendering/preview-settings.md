<!-- help-ids: Preview Settings, Dither, Dither Strength, Playback Samples ; template: panel ; since: 0.1.1 -->
# Preview settings

The cog at the top right of the **Preview** window opens **Preview Settings**. Its rows control how the Preview renders and how its picture is shown. They are saved for you and apply to the Preview already open.

## Parts of the panel

| Row | What it does | Default |
|---|---|---|
| **Quality** | A sampling preset: **Draft**, **Normal**, **Extended** or **High**. Picking one sets **Samples**, **Noise Threshold** and **Adaptive Min Samples** together and restarts a running Preview. Editing any of those three by hand shows **Custom**. | Normal |
| **Samples** | Samples per pixel the Preview refines to. More is smoother and slower. | 256 |
| **Noise Threshold** | Stops adding samples once the noise is below this value. 0 keeps refining to the sample count. | 0.05 |
| **Adaptive Min Samples** | Fewest samples the adaptive sampler takes before a pixel may stop; only used while **Noise Threshold** is above 0. | 16 |
| **Playback Samples** | While the timeline plays, the Preview follows the playhead at this many samples, so each pose arrives quickly. It is a ceiling: a lower **Samples** value still wins. | 16 |
| **Denoise** | Cleans up the picture's noise once the render settles. | On |
| **Auto** / **OIDN** / **À-trous** / **MetalFX** | Which denoiser runs: **Auto** lets the engine choose (OIDN when built in, the bilateral filter otherwise); **OIDN** asks for OpenImageDenoise explicitly; **À-trous** runs tetopath's guided à-trous filter; **MetalFX** uses the temporal denoiser where the Mac supports it (macOS 26 and an M3 or newer). Checking an explicit method turns **Denoise** on and switches to it; checking the active method again returns to **Auto**. | Auto |
| **Denoise Strength** | How much of the clean picture is blended in: 0 keeps the raw film, 1 the full denoised output. Greyed with a reason under **MetalFX** or while **Denoise** is off. | 0.5 |
| **Denoise Quality** | OIDN filter quality: **Fast**, **Balanced** or **High**. Greyed under **À-trous**/**MetalFX** (fixed) or while **Denoise** is off. | Fast |
| **Denoise Device** | Where OIDN runs: **Auto**, **CPU** or **Metal**. Greyed under **À-trous**/**MetalFX** or while **Denoise** is off. | Auto |
| **Denoise Guides** | Albedo/normal guides: **Auto** uses them when the render supplies them, **On** asks explicitly, **Off** forces the colour-only filter. Greyed under **MetalFX** or while **Denoise** is off. | Auto |
| **Dither** | Adds an ordered pattern just before the picture is quantized to 8 bits, so smooth gradients show less banding. | Off |
| **Dither Strength** | How far the pattern moves a pixel: 0 is none, 1 is one 8-bit step. | 1 |
| **Show Viewport Controls** | Shows the navigation and maximise buttons over the picture. | On |
| **Show Status Bar** | Shows samples and time under the picture. | On |

The same denoise rows are in the Preview toolbar's **Post FX** palette, so you can switch denoisers beside the picture while it renders.

## Comparing denoisers

**Auto**, **OIDN**, **À-trous** and **MetalFX** are one-hot: only one is checked. Picking an explicit method switches the next Preview render to it and turns **Denoise** on; picking the checked method again returns to **Auto**. **Denoise** itself stays the master switch: with it off, nothing is denoised even when a method is checked, and the status line says the method was skipped.

The status line names the filter that actually ran, such as `oidn metal fast` or `atrous cpu`, or its fallback: `bilateral fallback` when OIDN is not built in, and a named message when MetalFX is unavailable or a guide is missing. An explicit **Denoise Guides** choice adds `color-only` (off) or `(guides unavailable)` (on) when the guide pair was not there to use.

## Playing an animation

While the timeline plays, the Preview follows the playhead so an animated material or fractal breathes in the window instead of stepping a few times a second. **Options > Follow Playhead While Playing** turns this on and off; it needs **Automatic Geometry Updates** too. The Preview keeps at most one render in flight and starts a new one when the pose changes, so a slow scene shows its previous pose rather than going blank.

**Playback Samples** is the sample count for those quick poses. The default 16 is noisy but keeps the motion moving; raise it for a cleaner picture at a slower rate. It never raises the normal **Samples** setting, only caps it.


Banding shows up as steps in a soft gradient, such as a sky or a wall lit by a soft light. **Dither** mixes the two neighbouring 8-bit levels in a fixed 8×8 pattern, which reads as fine grain instead of a hard line. It changes only the displayed or saved picture, never the render: turning it on, off or changing its strength redraws the last picture at once.

**Dither Strength** sets how far the pattern moves each pixel. At 1 the picture uses a full 8-bit step; lower values soften the pattern. Black and white stay exactly as they are.

## Related

- [The Preview](preview.md): the window, its toolbar and the engine row.
- [Image Processing: Bloom, Lens Flare and Glare](image-processing.md): effects on a finished render in the Render window.
- [The Render window](render-window.md): final stills through tetopath.
