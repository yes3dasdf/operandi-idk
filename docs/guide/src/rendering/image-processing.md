<!-- help-ids: Image Viewer: Image Processing Tab ; template: panel ; since: 0.1.0 -->
# Image Processing: Bloom, Lens Flare and Glare

The **Image Processing** tab of the Render window adds a glow (**Bloom**), a lens flare (**Lens Flare**) and star streaks (**Glare**) around the brightest parts of a finished render, plus tetopath's **Hot Pixels**, **Clamp**, **Warp RGB**, **Blur**, **Chromatic Aberration**, **Vignette**, **Sharpen**, **White Balance**, **Curve**, **LUT** and **Fog**.

Every layer on this tab renders inside tetopath, so a change appears on the next render (in the Preview, as soon as it re-renders), not on the picture already shown. They are off in every new scene. The rows stay editable while a tool is live: a row greys out only when its own layer or mode makes it do nothing, and its tooltip says why.

## Parts of the tab

Open the Render window (**Render > Open Render Window**), then click **Image Processing** above its side panel (or press **I** while the window has the focus).

### Hot Pixels

Tetopath's hot-pixel filter: a pixel much brighter than its neighbours is replaced by the neighbourhood's median. **Threshold** is the multiple of the median a pixel must exceed to count as hot. It renders on the next render. **Threshold** greys out while **Hot Pixels** is off.

| Name | What it does | Default |
|---|---|---|
| **Hot Pixels** | Turns the filter on. | Off |
| **Threshold** | A pixel is replaced when it is brighter than this multiple of its 3×3 neighbourhood median. | 4 |

### Clamp

Caps linear values at **Max**, so stray values above it cannot reach the later layers. It renders on the next render. **Max** greys out while **Clamp** is off.

| Name | What it does | Default |
|---|---|---|
| **Clamp** | Turns the cap on. | Off |
| **Max** | Largest linear radiance left in the film. | 8 |

### Warp RGB

A provisional Operandi layer (not a port of another application's effect): it displaces each colour channel along the smoothed luminance gradient of the picture. The film itself supplies the warp field, so a bright edge pushes its channels sideways; separate **Red**, **Green** and **Blue** weights pull the channels apart, giving a colour fringe like a lens aberration. Switched on, it starts at a visible preset (Amount 25 %, Red 0.5, Green 1, Blue 1.5); raise **Amount** or spread the weights for a stronger split. The displacement is a share of the film's long side, so the same picture warps the same way at any render size, soft gradients included. It renders on the next render, and the Preview shows it as that render accumulates. **Amount** 0 or all three channel weights 0 is the exact identity, and the rows below the checkbox grey out while **Warp RGB** is off.

**Channel Spread** turns the channel push directions apart—red by minus the spread, green stays on the base direction and blue turns by plus the spread—so 120° gives three evenly spaced push directions and rainbow edges. **Ripple** adds concentric rings around the film centre that make the displacement stronger and weaker (depth 0 to 1; the factor never reverses the push). **Channel Phase** offsets the rings between red, green and blue (cycles, so 0.5 is a half-wave shift), **Ripple Period** sets the ring spacing as a share of the film's long side, **Ripple Phase** moves the rings relative to the centre, and **Ripple Falloff** decays the ripple outward for a calmer border (0 is uniform). The ripple's last four rows only apply while **Ripple** is above 0 and grey out while it is 0.

| Name | What it does | Default |
|---|---|---|
| **Warp RGB** | Turns the warp on. | Off |
| **Amount** | Overall displacement scale, 0 to 100 %. | 25 % |
| **Red**, **Green**, **Blue** | Per-channel displacement multipliers, 0 to 4. 0 leaves that channel unwarped. | 0.5, 1, 1.5 |
| **Direction** | Turns the gradient push direction, in degrees. | 0 ° |
| **Smoothing** | Box smoothing of the luminance gradient in pixels; 0 uses the raw gradient. | 1 |
| **Wrap** | How samples outside the film are wrapped: **Clamp**, **Repeat** or **Reflect**. | Clamp |
| **Channel Spread** | Rotates the channel push directions apart in degrees: red −spread, green 0, blue +spread. | 0 ° |
| **Ripple** | Depth of the radial displacement-length ripple around the film centre, 0 to 1. 0 is off. | 0 |
| **Channel Phase** | Shifts the ripple rings between channels in cycles: red −phase, green 0, blue +phase. Greyed while Ripple is 0. | 0 |
| **Ripple Period** | Ring spacing as a share of the film's long side, 0.01 to 0.5. Greyed while Ripple is 0. | 0.08 |
| **Ripple Phase** | Moves the ripple rings relative to the film centre, in degrees. Greyed while Ripple is 0. | 0 ° |
| **Ripple Falloff** | Exponential decay of the ripple depth outward from the centre, 0 to 4; 0 is uniform. Greyed while Ripple is 0. | 0 |

### LUT

Applies a `.cube` colour lookup table after **Curve**. Both 1D and 3D tables are accepted. It renders on the next render. **Amount** 0 is the identity; **Amount** and **File** grey out while **LUT** is off. The path is kept exactly as you type it. A missing or malformed file is reported by name in the Preview/render status rather than silently skipped, and an enabled LUT with an empty **File** is refused when the settings are applied.

| Name | What it does | Default |
|---|---|---|
| **LUT** | Turns the lookup table on. | Off |
| **Amount** | Blend weight of the table; 0 is the identity. | 100 % |
| **File** | Path to a `.cube` file, kept as written. | Empty |

### Blur

Tetopath's Gaussian blur, on linear light before the glow. It renders on the next render, like the other tetopath layers below. **Sigma** 0 is off; **Max Radius** greys out while it is off.

| Name | What it does | Default |
|---|---|---|
| **Sigma** | Blur width in pixels. | 0 |
| **Max Radius** | Kernel radius cap in pixels. 0 is automatic (three times **Sigma**). | 0 |

### Bloom

A soft glow that spreads out from bright areas, like light blooming in a camera lens. Tetopath renders it on the next render.

| Name | What it does | Default |
|---|---|---|
| **Bloom** | Turns the glow on. The rows below are greyed while it is off. | Off |
| **Threshold** | How bright a pixel must be before it glows. 1 is white. Lights, the sun and bright highlights are often far above 1, so they glow while a white wall doesn't. | 1 |
| **Intensity** | How much of the light over the threshold spreads into the glow. At 100 % the glow carries as much light again as was over the threshold; 100 % is also tetopath's cap. | 50 % |
| **Radius** | How far the glow reaches, as a share of the picture's width. Because it is a share, a glow looks the same at any render size. | 5 % |
| **Tint** | Linear colour multiplier for the glow; white keeps the source's colour. | (1, 1, 1) |
| **Spread Start**, **Spread End** | Explicit spread pair as a share of the film length. 0 derives the pair from **Radius** (end = Radius, start = end / 1024). End must be greater than Start. | 0 |
| **Spectral**, **Spectral Shift** | Rainbow energy over the glow's mip chain (0 is neutral) and its hue phase in mip units. | 0 |
| **Scale With Film Size** | Scales the spread pair with the film's long side; off measures it against a 1000 px reference. | On |

### Lens Flare

Ghosts and a bright highlight that appear opposite the brightest points, like pointing a camera at the sun. The highlight takes the shape of the render camera's aperture (its blades and roundedness), so a lens with a polygon aperture gives a polygon flare. Tetopath renders it on the next render.

| Name | What it does | Default |
|---|---|---|
| **Lens Flare** | Turns the flare on. The rows below are greyed while it is off. | Off |
| **Threshold** | How bright a point must be before it flares. 1 is white; lights and sun glints are often far brighter. | 1 |
| **Strength** | How much light the flare adds. At 100 % it carries as much light as the bright source; tetopath's energy bound keeps it from ever adding more. | 20 % |
| **Extent** | The flare's overall length and the spacing between its ghosts. Larger spreads the ghost family further along the line through each bright point. | 1 |

### Glare

Streaks out of bright points, like a star filter on a camera. Tetopath renders it on the next render.

| Name | What it does | Default |
|---|---|---|
| **Glare** | Turns the streaks on. The rows below are greyed while it is off. | Off |
| **Threshold** | How bright a point must be before it streaks. | 2 |
| **Intensity** | How much of the light over the threshold goes into the streaks. 100 % is tetopath's cap. | 30 % |
| **Streaks** | Rays fanning from **Angle** over a half circle around each bright point: **2** is one line, **4** a fan, **6** and **8** denser fans. | 4 |
| **Angle** | Where the fan starts. At 0 ° the first ray points to the right. | 45 ° |
| **Length** | How far the streaks reach, as a share of the picture's width. They fade out along it. | 20 % |
| **Tint** | Linear colour multiplier for the streaks; white keeps the source's colour. | (1, 1, 1) |
| **Spread Start**, **Spread End** | Explicit spread pair as a share of the film length. 0 derives the pair from **Length** (end = Length, start = end / 1024). End must be greater than Start. | 0 |
| **Spectral**, **Spectral Shift** | Rainbow energy over the streaks' mip chain (0 is neutral) and its hue phase in mip units. | 0 |
| **Scale With Film Size** | Scales the spread pair with the film's long side; off measures it against a 1000 px reference. | On |
| **Angle Blur** | Total fan width of each ray in degrees; 0 keeps every ray a single line. | 4 ° |

### Chromatic Aberration and Vignette

Tetopath post layers (they render on the next render, like Bloom and Glare above):

| Name | What it does | Default |
|---|---|---|
| **Chromatic Aberration** | Radial colour split growing toward the corners, like a cheap lens. 100 % reaches the frame corner. | 0 % |
| **Vignette** | Darkens the corners. 100 % reaches the display floor at the corner. | 0 % |

### Sharpen

Tetopath's unsharp mask: it adds the picture's own blurred detail back, so edges gain bite without changing flat areas. It renders on the next render. **Amount** 0 is off; **Sigma** and **Threshold** grey out while it is off.

| Name | What it does | Default |
|---|---|---|
| **Amount** | How much detail is added back. | 0 % |
| **Sigma** | Width of the detail blur, in pixels. | 1 |
| **Threshold** | Detail below this brightness difference is left unsharpened. | 0 |

### White Balance

Tetopath's white balance, in linear light. **Manual** maps the **White Point** colour exactly to white; **Auto** estimates the balance from the picture itself (grey world), scaled by **Strength**. Each mode's other row greys out with its reason. It renders on the next render.

| Name | What it does | Default |
|---|---|---|
| **White Balance Mode** | **Manual** or **Auto**. | Manual |
| **White Point** | The linear colour that becomes white (Manual only). (1, 1, 1) is off. | (1, 1, 1) |
| **Strength** | How much of the Auto estimate to apply; 0 is off (Auto only). | 100 % |

### Curve

Tetopath's grading curve, in linear light around middle grey. Every row's default is the exact identity, so each row stands alone. It renders on the next render.

| Name | What it does | Default |
|---|---|---|
| **Exposure** | Exposure added, in stops: +1 doubles the light. | 0 |
| **Contrast** | Slope around middle grey: −1 flattens, +1 stretches. | 0 |
| **Saturation** | Colour versus grey: 0 is black and white, 1 is the picture as rendered. | 1 |
| **Red**, **Green**, **Blue** | Per-channel power curves: above 1 lifts that channel's midtones, below 1 presses them down. | 1 |
| **Master Points**, **Red Points**, **Green Points**, **Blue Points** | Control-point curves as `x,y x,y` pairs with strictly increasing x (x and y 0 to 1,000,000; at most 32 points). Empty is the identity; a malformed or non-increasing list is refused and named under the row while you type. | Empty |
| **Hue Points** | Hue-shift control points as `inputDegrees,shiftDegrees` pairs with strictly increasing x (x 0..360, y -360..360; at most 32 points). Empty is the identity. | Empty |

### Fog

Tetopath's depth-aware fog, also a post layer that renders on the next render. The picture fades toward the fog colour with distance, using each pixel's depth. **Density** 0 is off; the rows below it grey out while it is off.

| Name | What it does | Default |
|---|---|---|
| **Density** | How quickly the picture fades with distance. | 0 |
| **Start** | Distance before the fog starts, in metres. | 0 |
| **Fog Colour** | The linear colour the picture fades to. Values above 1 are HDR in-scatter and are allowed. | Grey |
| **Height** | World height where the fog is full, in metres (works with **Height Falloff**). | 0 |
| **Height Falloff** | How quickly the fog thins above **Height**, in metres. 0 turns the height term off. | 0 |

The Preview status bar names the last fog result — including when the depth guide was unavailable — so a fog that did nothing is never silent.

## Common tasks

### Add a glow to a finished render

1. Render with **F9**.
2. In the Render window, click the **Image Processing** tab.
3. Tick **Bloom**.
4. Lower **Threshold** until the parts you want glowing glow, then set **Intensity** and **Radius** to taste.

Render again (or let the Preview re-render) to see the change: Bloom renders inside tetopath, so the shown picture does not change until then. Each change is one undo step, and one drag of a value is one step for the whole drag.

### Add star streaks to highlights

1. Tick **Glare**.
2. Pick the number of **Streaks**, then turn them with **Angle**.
3. Raise **Threshold** if too many small highlights streak.

## Good to know

- **Only Final Color.** The layers change the Final Color picture. Depth, Normal and the other outputs keep their true numbers, so they stay usable for compositing.
- **Saved with the scene.** The settings are part of the scene's render settings and are saved with it.
- **The one place for Bloom.** The Final Color render output no longer has Bloom rows of its own. A scene saved with them on opens with **Bloom** ticked here instead, at the same **Threshold**, full **Intensity** and about the same reach.
- **In saved pictures.** Every format saves the picture as rendered, tetopath's post layers (Bloom, Lens Flare and Glare included) and all. The Render window's history keeps every render as it was rendered.
- **Every slot.** The tab's settings belong to the open scene and apply to whichever picture the window shows.
- **Tints.** **Bloom Tint** and **Glare Tint** are linear colour multipliers for the glow and streaks; white keeps each light's own colour.
- **Greyed rows.** Each layer's child rows grey out with a reason while its switch is off. **Blur Sigma** 0 greys **Max Radius**; **Sharpen Amount** 0 greys **Sigma** and **Threshold**; **Fog Density** 0 greys its distance and height rows; **White Balance Mode** greys the row that belongs to the other mode. A live tool never greys post rows.
- **LUT errors.** A missing or malformed `.cube` file, or an enabled LUT with no file, is reported by name in the render status instead of being silently treated as the identity.
- **From a script.** `render_settings_set` takes `bloom`, `bloom_threshold`, `bloom_intensity`, `bloom_radius`, `bloom_tint`, `glare`, `glare_threshold`, `glare_intensity`, `glare_streaks`, `glare_angle`, `glare_length`, `glare_tint`, `lens_flare`, `lens_flare_threshold`, `lens_flare_strength`, `lens_flare_extent`, `warp_rgb`, `warp_amount`, `warp_red`, `warp_green`, `warp_blue`, `warp_direction`, `warp_smoothing`, `warp_wrap`, `warp_channel_spread`, `warp_channel_phase`, `warp_ripple`, `warp_ripple_period`, `warp_ripple_phase` and `warp_ripple_falloff`, and `render_settings_get` reports them. Intensities, Radius, Length, Strength and Warp Amount are fractions there (0.5 is 50 %), the angles (`glare_angle`, `warp_direction`, `warp_channel_spread`, `warp_ripple_phase`) are in radians, `warp_channel_phase` is in cycles (0–1), `warp_ripple_period` is a share of the long side (0.01–0.5), `warp_wrap` is Clamp, Repeat or Reflect, and tints are linear colours. The newer layers (Hot Pixels, Clamp, LUT, curve points, Bloom/Glare extras and the denoise method knobs) are edited in the panel and saved with the scene.

## Related

- [Render menu](../menus/render.md)
- [Scripting and the test bridge](../scripting/README.md)
