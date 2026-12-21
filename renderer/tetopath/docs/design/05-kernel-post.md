# 05 — Kernel settings and post stack (Phase 4)

**Status:** implemented 2026-10-27 for kernel knobs, post layers, ACES
display, the Phase 4b AOV slice (§8), and the Phase 4c adaptive gate (§1).
**Sources:** `../architecture/03-kernel-controls.md` (knob ledger),
`../architecture/04-post-lens.md` (layer stack and display enum),
`../architecture/07-render-passes.md` (pass vs post boundary),
`03-kernelplan.md` (GPU contract), `08-adaptive-sampling.md` (variance gate),
our own Phase 1–3 reference loop.

This page records the split that Phase 4 ships:

- **Kernel knobs** are values on one `KernelSettings` item. They shape the
  render (bounce budget, sample budget, GI clamp), or configure the host
  display stage (exposure, display transform, dither gate).
- **Post effects** are ordinary scene items (`Denoise`, `HotPixels`, `Clamp`,
  `Bloom`, `ChromaAberration`, `Vignette`, `LensFlare`, `Dither`). They are never
  kernel knobs;
  this is the sharp architectural rule from `03-kernel-controls.md §2`.
- **Transport stays linear HDR.** `render_core` / `gpu_render` hand back
  radiance. Exposure, tonemapping, effects, and quantization happen once on
  the host, after either backend has finished.

## 1. `KernelSettings` channels

| Channel | Type | Default | Accepted | Effect |
|---|---|---|---|---|
| `mode` | string | `PathTracing` | `PathTracing`/`PathTracer`/`Path Tracing` (Phase 4b); `DirectLighting`, `InfoChannel` reserved | transport program; reserved values fail until implemented |
| `maxDepth` | int | `2` | 1..8 | primary path bounce budget (CPU + Metal) |
| `spp` | int | `0` | 0..1,000,000 | per-scene sample budget cap; `0` = CLI/default |
| `adaptive` | bool | `false` | — | per-pixel variance gate (`08-adaptive-sampling.md`) |
| `adaptiveStrength` | percent | `0.33` | `(0, 1]` | target relative standard error of luminance |
| `adaptiveMinSamples` | int | `16` | 2..1,000,000 | samples before the gate may stop a pixel |
| `giClamp` | bool | `false` | — | clamp indirect radiance per sample |
| `giClampValue` | float | `1.0` | > 0 | clamp magnitude (linear radiance) |
| `clampFirefly` | float | `0.0` | ≥ 0 (0 = off) | absolute Rec.709 luminance ceiling per completed path sample; scales RGB by the same factor (PC6) |
| `exposure` | float | `1.0` | ≥ 0 | linear multiplier before display |
| `display` | string | `"sRGB"` | `Linear`, `sRGB`, `ACES` | display transform |
| `dither` | bool | `false` | — | kernel-side gate for the dither layer |
| `ditherStrength` | float | `1.0` | 0..1 | kernel-side dither amount |
| `nrc.enabled` | bool | `false` | — | CPU-oracle MLP radiance cache; Metal rejects it loudly |
| `nrc.warmup_spp` | int | `64` | 1..1,000,000 when enabled | samples per pixel traced fully before queries |
| `nrc.online_training` | bool | `false` | — | keep training after warm-up; requires `nrc.enabled` |
| `light.sampling` | string | `"uniform"` | `uniform`, `ai` | per-light importance votes (`design/43` S1); CPU oracle and Metal transport |
| `light.ai_update` | bool | `true` | — | keep rebuilding the vote CDF each batch after the warm-up; off freezes it after the first rebuild; inert unless `light.sampling = ai` |
| `light.ai_update_strength` | percent | `0.25` | `(0, 1]` | EMA weight of one batch of observed contributions |

Light importance sampling (S1) is a transport knob, not a post layer. The
default `uniform` keeps the OV3 power CDF and every existing image. With `ai`,
the path transport votes on the mean observed NEE contribution luminance per
light, folds it into an EMA, and rebuilds the pick CDF after a short warm-up
and then each batch while `light.ai_update` is on (off freezes the CDF after
the first rebuild); scenes below 16 lights are byte-identical between the two
modes. The update strength must be in `(0, 1]`, and an unknown mode fails the
plan rather than silently rendering uniform.

GI clamping applies only to **indirect** contributions: sky hits and sun
samples after the first bounce (`b > 0`). Primary camera radiance is never
clamped, so the clamp cannot darken directly lit surfaces. CPU and MSL both
implement the same rule; MSL uses `min(c, gi_clamp_value)` only when the frame
flag is set.

The firefly clamp is a separate transport knob (PC6, `doc 14 §5`, `doc 22`).
It runs once per completed path sample, after the volume composite and before
the finite-sample guard: `lum = 0.2126 R + 0.7152 G + 0.0722 B`; when
`lum > clampFirefly`, the sample is scaled by `clampFirefly / lum`. Hue is
preserved and the direct-light path is bounded too, unlike `giClamp`. `0`
disables it and is bit-identical. The value rides the reserved
`Frame.transport.w` lane, so the Frame layout is unchanged. CPU and MSL mirror
the same operation.

Sampling precedence is: explicit `RenderOptions.spp` (CLI `--spp`, app
override) → `KernelSettings.spp` → built-in `4`. Adaptive sampling can only
stop a pixel early; the resolved value remains the per-pixel cap
(`08-adaptive-sampling.md`).

Validation is loud, matching the material-plan honesty contract:

- `maxDepth` outside 1..8, negative `spp`, `adaptiveStrength` outside
  `(0, 1]`, `adaptiveMinSamples` outside 2..1,000,000, non-positive
  `giClampValue`, negative or non-finite `clampFirefly`, negative `exposure`,
  unknown `display`, `nrc.warmup_spp`
  outside 0..1,000,000, `nrc.online_training` without `nrc.enabled`, an unknown
  `light.sampling` value, `light.ai_update_strength` outside `(0, 1]`, or an
  unsupported/reserved `mode` → plan/post build fails with an error;
- no silent fallback to a different display transform or depth.

## 2. Post-layer items

| Item type | Channels | Default | Accepted | Stage |
|---|---|---|---|---|
| `Denoise` | `enabled`, `strength` | on, 0.5 | 0..1 | edge-aware 3×3 smoothing |
| `HotPixels` | `enabled`, `threshold` | on, 4.0 | > 0 | 3×3 median replacement above `median × threshold` |
| `Clamp` | `enabled`, `max` | on, 8.0 | > 0 | clamp linear values into `[0, max]` |
| `Blur` | `enabled`, `sigma`, `maxRadius` | on, 0.0 / 0 | 0..64 / 0..128 | separable Gaussian on linear light, fixed 3·sigma support, `0` radius = auto (PC1) |
| `Bloom` | `enabled`, `power`, `spreadStart`, `spreadEnd`, `spectralIntensity`, `spectralShift`, `minBrightness`, `scaleWithFilmSize`, `tint` | on, 0.0 / pair below / (1,1,1) | 0..1 / > 0 / 0..1 / any / ≥ 0 / bool / each ≥ 0 | quarter-res mip pyramid, power-normalized accumulate, optional rainbow tint (PF2); `tint` multiplies the glow colour (white is neutral, PFX-6) |
| `Glare` | `enabled`, `power`, `rayAmount`, `angle`, `angleBlur`, `spreadStart`, `spreadEnd`, `spectralIntensity`, `spectralShift`, `minBrightness`, `scaleWithFilmSize`, `tint` | on, 0.0 / 5 / 0° / 4° / pair below / (1,1,1) | 0..1 / 1..64 / any / 0..180 / > 0 / 0..1 / any / ≥ 0 / bool / each ≥ 0 | half-circle streak rays on the shared mip ladder, fan width, power-normalized accumulate (PF3); `tint` multiplies the streak colour (PFX-6) |
| `WarpRgb` | `enabled`, `amount`, `warpRed`, `warpGreen`, `warpBlue`, `direction`, `smoothing`, `wrap`, optional `channelSpread`, `channelPhase`, `ripple`, `ripplePeriod`, `ripplePhase`, `rippleFalloff` | on, 0.25 / 0.5,1,1.5 / 0° / 1.0 / `clamp`; modifiers 0 / 0 / 0 / 0.08 / 0° / 0 | 0..1 / each 0..4 / -360..360 / 0..64 / clamp\|repeat\|reflect; -180..180 / 0..1 / 0..1 / 0.01..0.5 / 0..360 / 0..4 | provisional clean-room channel warp after Clamp before Blur; luminance-gradient displacement, bilinear sample; optional per-channel spread/phase and radial ripple (§10, PFX-3) |
| `ChromaAberration` | `enabled`, `amount`, `mask` | on, 0.10 / 1.0 | 0..1 / 0..1 | radial R/B separation, bilinear; normalized split (PF1), per-pixel mask input with a uniform fallback (PF5) |
| `Vignette` | `enabled`, `strength` | on, 0.0 | 0..1 | radial gain after CA, before tonemap; smoothstep falloff, gain floored at 1/255 (PF7) |
| `Sharpen` | `enabled`, `amount`, `sigma`, `threshold` | on, 0.0 / 1.0 / 0.0 | 0..1 / 0.01..64 / ≥ 0 | unsharp mask after Vignette, threshold gates the detail term (PC1) |
| `WhiteBalance` | `enabled`, `color`, `mode`, `strength` | on, (1,1,1) / manual / 1.0 | each 0.001..1000 / manual\|auto / 0..1 | manual white point on linear light (`color` maps exactly to white, (1,1,1) is the identity, PC2); PC8 `mode=auto` is a luminance-preserving grey-world estimate over the film at this slot, raised to `strength` (0 = identity), still range-checking `color` when authored |
| `Curve` | `enabled`, `exposure`, `contrast`, `saturation`, `rgbCurve`, `points`, `redPoints`, `greenPoints`, `bluePoints`, `huePoints` | on, 0 / 0 / 1 / (1,1,1) / empty | -8..8 stops / -1..1 / 0..2 / each 0.1..10 / point lists below | grading curve after WhiteBalance: exposure → contrast → saturation → master/per-channel control points → hue shift → per-channel power; defaults are the identity (PC2 + PC8) |
| `Lut` | `enabled`, `file`, `amount` | on, "" / 1.0 | non-empty path / 0..1 | `.cube` 1D/3D LUT after Curve; `amount = 0` is the identity and the file is parsed at plan time (PC3) |
| `Fog` | `enabled`, `color`, `density`, `start`, `height`, `heightFalloff` | on, (0.5, 0.5, 0.5) / 0.0 / 0.0 / 0.0 / 0.0 | each ≥ 0 / 0..1000 / 0..1e6 / -1e6..1e6 / 0..1e6 | depth-aware fog after Lut: distance `T = exp(-density · max(0, depth - start))`, with optional PC7 height scale `exp(-(hitY - height) / heightFalloff)` from the world-position guide; film blended toward linear `color`; background (depth 0) unfogged; host-only and identity at density 0 or heightFalloff 0 (PC4/PC7) |
| `LensFlare` | `enabled`, `strength`, `extent`, `minBrightness` | on, 0.2 / 1.0 / 1.0 | 0..1 / 0.25..4.0 / ≥ 0 | quarter-res bright pass, capped source list, extent-warped ghosts, blade-shaped aperture primary; strength bounds source energy (PF4) |
| `Dither` | `enabled`, `strength` | on, 1.0 | 0..1 | 8×8 Bayer quantization noise |

`enabled` defaults to true; setting it false removes the layer. Duplicate
layer items of the same type are an error rather than "last one wins".
`Bloom` landed with PF2, `Glare` with PF3, the `LensFlare` rebuild with PF4,
and `Vignette` with PF7. `Blur` and `Sharpen` landed with PC1, `WhiteBalance`
and `Curve` with PC2, `Lut` with PC3, and `Fog` with PC4 (`design/14 §5`).
PC8 adds WhiteBalance auto mode and Curve control-point/hue curves.
Bloom/glare default
`power` to `0`, Vignette/Blur/Sharpen default their effect knob to `0`, the PC2
grading layers default to exposure 0 / contrast 0 / saturation 1 / white
(1,1,1) / rgbCurve (1,1,1) / mode manual / strength 1.0 / empty point lists,
and a `Lut` item requires a non-empty `file`; its
`amount = 0` is the identity and `amount = 1` is the full table. `Fog` defaults
its `density` to `0` (identity), reads the depth guide, and is unfogged on
background pixels. PC7 height falloff is off at `heightFalloff = 0` (the exact
PC4 distance form) and needs the world-position guide only when enabled. A
present item
is therefore the identity until its effect knob is raised; flare defaults to
`strength` 0.2 and is the identity when disabled or at strength 0.

**teto authoring (P1, 2026-11-08).** These layers are ordinary teto scene
items (`ItemKind::Denoise` … `ItemKind::Dither`) in the document and in the
exported `.mrx`. The **Post Processing** palette creates a layer item the
first time its checkbox is enabled and writes `enabled`/knob channels through
`item.set`, so layers undo like any other edit and save with the document.
Disabling keeps the item and its knobs with `enabled = false`, matching the
"missing item is a disabled layer" contract. Live classification sends a
post-layer add/set/delete as a `POST` batch with an explicit export flag: the
app re-exports the `.mrx`, but the sidecar republishes the film instead of
restarting it. Display/exposure stay live-session imager values rather than
scene channels.

Two export details keep that republish path intact. First, post layers are
removed before the renderer's `library --add` merge and re-appended above the
merged maximum item id, because material ids are assigned from that maximum:
adding a layer must not renumber a material and dirty shading. Second, the
shading fingerprint folds the *contents* of a `materialxDocument`, not its
path, so each export's private `materials.mtlx` directory does not look like a
shading edit. A real MaterialX edit still changes the fold.

`Dither` is special only in that `KernelSettings.dither` is an equivalent
gate: either enables dithering. A present `Dither` item overrides
`KernelSettings.ditherStrength` with its own `strength`.

## 3. Stack order and identity gates

The stack is fixed in Phase 4 and applies to **beauty only** (see §8):

```
linear beauty HDR
  → Denoise
  → HotPixels
  → Clamp
  → WarpRgb            (PFX-3, §10; provisional)
  → Blur               (PC1, design/14 §5)
  → Bloom              (PF2, design/64)
  → LensFlare
  → Glare              (PF3, design/64)
  → ChromaAberration
  → Vignette           (PF7, design/64)
  → Sharpen            (PC1, design/14 §5)
  → WhiteBalance       (PC2, design/14 §5)
  → Curve              (PC2, design/14 §5)
  → Lut                (PC3, design/14 §5)
  → Fog                (PC4, design/14 §5; depth guide; host-only)
  → exposure × tonemap(display)
  → Dither
  → 8-bit quantize
```

**Chain-order revision (2026-11-08, PF0).** ChromaAberration moved after the
energy family (LensFlare today; Bloom/Glare slots between Clamp and CA). The
decomp-verified device chain runs postFx energy layers before CA, and CA is
the last color-space op on the linear device image (`design/63` §2.3). Scenes
without CA are byte-identical; a CA-only scene is unchanged because flare is
absent; only a scene that enables both changes, and that A/B is recorded in
`post_smoke`. `design/64` owns the remaining PF phases.

**Normalized knob contracts (2026-11-08, PF1).** The energy family adopts the
reference's normalized scales so the closed sentences are expressible:

- `ChromaAberration.amount` stays the same channel but is now a **0..1 split**
  rather than raw pixels: `shift_px = amount × √(cx² + cy²)` (corner
  distance), so `1.0` reaches the frame edge. The default `0.10` is ours, and
  the old `0..64 px` parser is gone — authored px values are a recorded
  breaking change (no fixture enables CA, so goldens do not move).
- `LensFlare.strength` replaces `intensity` on a `0..1` scale with the closed
  sentence "100% adds energy equal to the bright-source energy feeding it
  (tints excluded)". The current ghost weights remain ours until PF4 turns
  that sentence into an enforced energy bound; PF1 only fixes the knob scale.
- `LensFlare.minBrightness` replaces `threshold`. The bright pass compares it
  to **post-exposure** luminance (`exposure × luminance`), matching the
  reference's "measured after the application of the exposure". At
  `exposure = 1` the old `threshold` value is the anchor; the default stays
  `1.0`.
**Bloom pyramid (2026-11-08, PF2).** The first energy layer is a quarter-res
mip chain, following the observed prepare/blurBloom/blurGlare/accumulate/finish
pass shape; the math is ours.

- `spreadStart`/`spreadEnd` are **proportions of a reference film length**,
  matching the tooltip "as a proportion of max(width,height)". With
  `scaleWithFilmSize` on the reference is `max(w, h)`; off it is the fixed
  1000 px `kBloomReferenceLength`. The default pair is the recorded
  `0.6·√2 / 1000` → `614.4·√2 / 1000`, a ratio of exactly 1024.
- Chain length is `ceil(log2(spreadEnd/spreadStart)) + 1`, clamped to the
  frame's quarter-res halving depth (`bloom_mip_capacity`, ≤ 12 levels). The
  default pair wants 11 levels; small frames stop when a mip reaches 1×1.
- `power` 0 is the identity. Weights are `power / levels`; the quarter-res
  seed is upsampled back across its footprint, so each level carries roughly
  the bright-source energy and `power = 1` adds at most that source energy — a
  testable stand-in for "100% = the max possible given the spread pair".
- The bright pass gates on **post-exposure** luminance, same as `LensFlare`.
  `spectralIntensity` lerps each level toward a rainbow hue;
  `spectralShift + i/6` is the log2-mip hue phase (the per-level step is ours).
- PF3 reuses the workspace ladder for glare, so the blur-glare intermediate
  is no longer a reserved empty buffer.

**Glare streaks (2026-11-08, PF3).** Glare shares the bright seed, spread
pair, spectral tint and post-exposure `minBrightness` with bloom, but turns
each level into a directional streak.

- `rayAmount` streaks start at `angle` and are evenly spaced over the half
  circle: `angle + 180°·k/N`, wrapped to `[0, 360)`. `angleBlur` is the total
  fan width in degrees; `glare_fan_sample_count` turns it into 1 (zero width)
  to 17 sub-rays (ours).
- Each mip level is a box line blur along the ray, fed into the next halving
  step so the chain supplies the long radii; the quarter-res streak
  accumulator is upsampled once at finish. The 8-level-pixel line radius is
  ours (`design/64` PF3).
- Contributions are weighted `power / (levels · rayAmount)`, so the same
  `power` bound holds for any ray count: the set redistributes energy, it does
  not multiply it. `power = 0` is the identity.

**Lens flare (2026-11-08, PF4).** `LensFlare` keeps the PF1 post-exposure
gate and adds `extent` plus the render camera's aperture.

- The quarter-res bright pass feeds a capped bright-source list (4×4
  quarter-res blocks, eight strongest) for the primary; the ghosts warp the
  full bright field.
- Four ghosts sit at signed multiplicative offsets along the source-centre
  axis. Larger `extent` lengthens the axis and the gaps; the `1/m²` warp
  amplitude keeps their energy independent of extent. The mapping is ours —
  `design/63` §4.1 records only the scalar's intent.
- The primary uses the selected camera's
  `apertureAspect/Blades/Rotation/Roundedness`; its silhouette weights are
  normalized over the footprint. `flare_aperture_weight` is exposed for
  silhouette tests.
- Energy contract: ghosts take `0.4 · strength`, primaries `0.6 · strength`,
  so `Σ ghosts + primary ≤ strength × bright-source energy` at any extent;
  `strength = 0` is the identity.

**Chroma mask pin (2026-11-08, PF5).** `ChromaAberration` keeps the two-tap
bilinear split and adds the observed optional `texture` pin as a `mask` graph
input.

- A link into `ChromaAberration.mask` resolves a procedural texture and samples
  it in screen UV (0..1 across the frame); the inline `mask` channel (0..1,
  default 1.0) is the uniform fallback. The sampled mask scales the radial
  split per pixel.
- `mask = 1.0` (or a white texture) is bit-identical to no mask, and `0`
  removes the split. Image masks and procedural kinds the CPU cannot evaluate
  are loud `build_post_settings` errors rather than silent black masks.
- The nodegraph exposes the pin with `PortKind::kTexture`; the Rust schema,
  Post palette and `.mrx` export carry the uniform fallback channel.

**Spatial filters (2026-11-09, PC1).** The first Phase C imager layers land in
their named slots; the Gaussian math is ours (`design/14 §5` names the filter
families and knobs, not the kernel body).

- `Blur` sits after `Clamp` and before the energy family, on linear light. A
  separable Gaussian with pixel `sigma` (0..64; `0` is the identity) uses
  clamped edge coordinates, so a constant frame is unchanged and total energy
  is preserved. `maxRadius` (0..128) truncates the kernel; `0` selects the
  automatic `ceil(3·sigma)`.
- `Sharpen` sits after `Vignette` and before exposure/tonemap. It is an unsharp
  mask: `source + amount·(source - blurred)` when the absolute channel
  difference exceeds `threshold`, otherwise the source is unchanged; the result
  is clamped to non-negative radiance. `amount = 0` is the identity, and the
  `sigma`/`threshold` semantics are ours.
- Both layers are host-only in this slice: `gpu_display_eligible` keeps them on
  `apply_post`, so the PF8 device chain remains byte-identical whenever either
  item is absent. Their workspace use adds one full-frame intermediate
  (`spatial_tmp`) and reuses `scratch` for the unsharp source.

**Grading layers (2026-11-09, PC2).** The first color-grading imager layers
land after `Sharpen`, still on linear light and before exposure/display; the
math is ours (`design/14 §5` names the families and knobs only).

- `WhiteBalance` manual mode (PC2): `color` is the linear-light color
  that becomes white, applied as a per-channel reciprocal, so the chosen color
  maps exactly to `(1,1,1)` and `(1,1,1)` is the identity.
- `Curve` is the grading-primary subset: exposure in stops, a linear-light
  contrast slope around middle grey `0.18`, a Rec.709 luma saturation lerp, and
  a per-channel power curve (`rgbCurve`). Operations run in that order; every
  default is an exact identity, and negative radiance is clamped at each stage.

**Imager authoring (2026-12-09, PC8).** The recorded PC2 follow-ups land on
the same two layers, still host-only and identity by default:

- `WhiteBalance.mode = auto` estimates the white point from the film itself
  (grey-world, ours): per-channel means over finite samples map to their
  Rec.709 luma, so brightness is preserved, and `strength` (0..1) raises the
  gains toward 1. A neutral or all-zero frame is the identity and is named
  in `PostWorkspace::white_balance_status` (`auto`, `manual`, or a named
  identity), never a silent no-op. The core picker seam is
  `pick_white_point(rgb, w, h, x, y, radius)`: the neighbourhood average a
  viewport picker will write into the manual `color` channel. No app
  control ships it yet, so there is no placebo UI.
- `Curve` gains control-point string channels — `points` (master, applied
  to each channel value), `redPoints`/`greenPoints`/`bluePoints`, and
  `huePoints` (hue degrees → shift degrees). The text form is
  `"x,y x,y ..."`; at most `kCurveMaxPoints` (32) points, strictly
  increasing `x`, piecewise-linear between points and flat past both ends.
  Master/per-channel coordinates are non-negative linear-light values
  (cap `1e6`); hue `x` is 0..360 and `y` is −360..360. The hue shift goes
  through a scale-free HSL walk (normalise by channel max, rotate, scale
  back), so HDR scale and achromatic pixels are preserved. Order inside
  the layer: exposure → contrast → saturation → master → per-channel →
  hue → `rgbCurve` power. Malformed lists fail `build_post_settings` by
  channel name.
- Both layers are host-only: `gpu_display_eligible` rejects them, so the PF8
  device chain is byte-identical when either item is absent. They are in-place
  and need no workspace storage.

**LUT (2026-11-09, PC3).** The `.cube` layer closes the linear imager chain
after `Curve`, before exposure/display.

- The reader accepts the Resolve/Iridas text form: optional `TITLE`,
  `DOMAIN_MIN`/`DOMAIN_MAX`, and `LUT_1D_SIZE n` or `LUT_3D_SIZE n` followed by
  RGB triples. 3D entries are red-fastest and sampled trilinearly; in a 1D
  table each triple is a per-channel curve (R by red input, G by green, B by
  blue). Both clamp to the declared domain.
- Sizes are capped (`kLutMax1dSize`, `kLutMax3dSize`) and every entry must be
  finite; the plan error names the file and line. `amount = 0` is an exact
  identity and the file is parsed once per settings build.
- The layer is host-only: `gpu_display_eligible` rejects `lut`, so the PF8
  device chain is byte-identical when the item is absent. It is in-place and
  needs no workspace storage.

**Device chain (2026-11-09, PF6/PF8).** The energy family, CA and Vignette ride
the landed OV6 `display_film` command buffer before the
exposure/display/dither tail.

- `DisplayFrame` (320 B) carries the chain-slot offsets, the 12-level mip
  table, and the effect knobs; eleven `post_*` entries share one chain buffer
  and the order `bloom → flare → glare → CA → vignette`. The CPU PF2–PF5/PF7
  layers remain the parity oracle.
- The supervisor keeps the host path for `denoise`, `hot_pixels`, `clamp` and
  the PC1/PC2/PC3 layers (`blur`, `sharpen`, `white_balance`, `curve`, `lut`).
  Bloom/flare/glare, CA (uniform or procedural-texture mask) and Vignette are
  device-eligible. The CA mask pin binds one procedural `Texture` record at
  `PostBinding::Mask`; image masks are still a loud build error.
- With no active layer the encoder emits the historical tail unchanged; the
  no-pyramid path is byte-identical. `display_hook_smoke` gates the device
  mirror at ≤ 1 LSB and asserts the enabled chain is a non-zero finite
  difference of the tail-only output.

**Completion extras (2026-11-09, PF7).** `Vignette` joins the CA-adjacent slot
and runs on linear light before exposure/tonemap. Its only knob is `strength`
(Phase C scope); the smoothstep radial falloff is ours, and the gain is floored
at `1/255` so the layer can never quantize a lit pixel to zero. PF8 then moved
the gain into the device chain (`post_vignette`), so PF7's earlier host-only
note is superseded by the PF8 slot.

PF7 also completes the recorded `scaleWithFilmSize` formula set. Bloom/glare
`spectralShift` is now interpreted in log2 mip units (matching design/63 §4);
with film-relative spreads, `spectral_phase_mips` adds
`log2(max(width,height) / 1000)` to the phase before the per-level `1/6` hue
step. A 2× film therefore adds exactly one mip step, keeping the hue of the
matching physical radius. The device fill folds the same phase into the
existing `DisplayFrame` hue field, so the PF6 GPU mirror keeps its ≤ 1 LSB
contract without a struct change. With no Vignette item and spectral intensity
0, every output stays byte-identical.

Data passes (`normal`, `depth`, `material`, `albedo`) bypass this stack
entirely: no exposure, display, dither, denoise, clamp, bloom, CA, vignette,
or flare.

Every layer is an exact identity when disabled (`amount`/`strength` 0, or the
item is absent), so the default pipeline is exactly `display(linear)` and
quantize. The identity is gated by `post_smoke`: the default byte image must
equal the legacy `linear_to_srgb8` output channel-for-channel.

Scene-item order is not yet used to reorder the stack. The canonical order
above is the recorded decision; arbitrary user arrangement remains an open
question (§9).

## 4. Display transforms

All transforms are applied after `exposure`, on values clamped at zero:

| `display` | Formula | Notes |
|---|---|---|
| `Linear` | `x` | values may exceed 1; quantize clamps |
| `sRGB` | `x^(1/2.2)` | legacy Phase 1–3 encode, kept for output stability |
| `ACES` | Narkowicz ACES fit | tetopath's own implementation of a public fit |
| `sRGB709` | `x ≤ 0.0031308 ? 12.92x : 1.055x^(1/2.4) − 0.055` | exact IEC 61966-2-1 curve (PC5); host-only |
| `Filmic` | Hable fit normalized to W = 11.2 | published filmic S-curve (PC5); host-only |
| `AgX` | Rec.2020 → inset → log2 range → contrast polynomial → outset → `x^2.2` → Rec.2020 | published AgX transform (PC5); RGB-coupled and host-only |

ACES fit:

```
num = x * (2.51x + 0.03)
den = x * (2.43x + 0.59) + 0.14
y   = clamp(num / den, 0, 1)
```

Anchors asserted in `post_smoke`: `f(0) = 0`, `f(0.18) ≈ 0.267`, monotonic
on `[0, 10]`, bounded to `[0, 1]` at large input.

`sRGB` is deliberately the legacy `pow(x, 1/2.2)` rather than the piecewise
IEC 61966-2-1 curve: switching would change every existing image. PC5 answers
the recorded open question by adding the exact curve under the **new name**
`sRGB709`; the legacy name and its pixels are untouched. `Filmic` and `AgX`
are likewise additive and host-only — the supervisor refuses the device
handoff for them, because `display_film` only knows indices 0/1/2 and would
otherwise silently substitute sRGB. `post_smoke` anchors: `sRGB709(0.18) ≈
0.4614`, `Filmic(0.18) ≈ 0.0671`, `AgX(0.18 grey) ≈ 0.459`. The scalar curves
are monotonic on `[0, 10]`; AgX is bounded to `[0, 1]` and monotonic through
the display range, then deliberately rolls highlights off beyond white.

## 5. Dither

Dither is ordered 8×8 Bayer noise in display space:

```
bayer = (k + 0.5) / 64
jitter = (bayer - 0.5) * (1/255) * strength
byte = round(clamp(display_value + jitter, 0, 1) * 255)
```

It breaks flat-field banding, preserves the local mean, and leaves a
constant field uniform when disabled.

## 6. Host/transport boundary

- `render_core` and `gpu_render` return **linear HDR**, unchanged contract.
- `render_cpu` (the TGA convenience path), the CLI, and the app's publish
  callback call `build_post_settings` once and then `apply_post` /
  `apply_post_float`.
- `kernels.metal` carries `display_film` (exposure/display/dither) and, since
  PF6/PF8, the eleven `post_*` chain entries. The supervisor routes a full-frame,
  device-eligible publish through that command buffer; host-only layers and
  region blends keep `apply_post`.
- The CPU chain stays the parity oracle. `display_hook_smoke` compares the
  device chain against it within one LSB and byte-compares the no-pyramid
  path; `gpu_parity` continues to compare pre-post radiance unchanged.

`apply_post_float` returns display-referred values (0..1 for `sRGB`/`ACES`,
possibly >1 for `Linear`) for the live view and tests. `apply_post` quantizes.

## 7. CLI and app surface

```
tetopath render|demo|materials <scene> [-o out.tga|out.exr] [--spp N] [--res WxH]
     [--depth N] [--exposure X]
     [--display Linear|sRGB|ACES|sRGB709|Filmic|AgX] [--dither]
     [--adaptive] [--adaptive-strength X] [--adaptive-min N]
     [--aovs beauty,normal,depth,material,albedo,noise] [--aov-dir DIR]
```

- `--spp` default `0` → scene `KernelSettings.spp` → 4.
- `--depth` default `-1` (leave the scene value); explicit values validate
  against the same 1..8 range.
- `--exposure`, `--display`, `--dither` write channels onto a
  `KernelSettings` item, creating the item if the scene has none.
- `--adaptive` enables the variance gate; `--adaptive-strength` and
  `--adaptive-min` write its knobs without enabling it by themselves.
- The CLI prints the active display name with the output line; an adaptive
  render also prints its actual `min..max` per-pixel range.
- Phase 4b adds `--aovs beauty,normal,depth,material,albedo` and
  `--aov-dir`; `.tga` beauty is display-referred, `.exr` beauty is raw
  linear. See `06-aov-pass-plan.md` §6.
- The Phase 5c kernel-settings pane writes these channels through
  `KernelForm` (`01-ui.md`); the supervisor rebuilds post settings from the
  cloned scene for every generation, so an exposure/display/dither edit is a
  live-pass restart rather than a stale host setting.
- The teto **Post Processing** palette (render toolbar) authors the same
  layers: checkboxes for `Denoise`, `HotPixels`, `Clamp`, `Bloom`, `Glare`,
  `ChromaAberration`, `LensFlare` and `Dither` with their knob ranges, plus
  the imager display/exposure block. Layer edits are document edits (see §2);
  they export the `.mrx` without restarting the live film.

## 8. AOVs and the post boundary (Phase 4b, implemented)

Phase 4 originally deferred AOVs. The kernel-archive and render-pass evidence
(`the external observation archive (02-render-passes.md)`) produced a concrete plan, now frozen
and implemented in `06-aov-pass-plan.md`:

- passes: `beauty`, `normal`, `depth`, `material`, `albedo`;
- beauty alone runs this post stack; data passes are linear, raw, and
  untonemapped;
- per-pass sample budgets are reserved but rejected until the info-channel
  kernel exists;
- denoiser guidance (albedo/normal) is a later consumer, not part of the
  first slice;
- float data passes require a float writer; 8-bit TGA is not an AOV.

This keeps the Phase 4 rule intact: effects are layers, kernel knobs are
values, and post never leaks into raw pass data.

## 9. Tests

- `tests/post_smoke.cpp` (143 checks): ACES anchors/range/monotonicity, default
  settings, full kernel + layer parse, disabled layers, unknown display,
  duplicate layers, range rejection, default-vs-legacy byte identity, exposure,
  all three displays, clamp, dither uniformity/mean, chroma identity and
  separation, flare energy, denoise variance, hot-pixel removal, the PF2–PF5
  energy/CA cases, and an end-to-end demo render → post → bytes path.
- `tests/gpu_parity.cpp` (1305 checks) still passes: the kernel-side changes
  are the `bounces` field, GI clamp, the two repurposed `Frame` words, the AOV
  bindings, and the Phase 4c adaptive `Frame`/binding-12 state; a
  `kernel-knobs` case gates one-bounce depth + a tight GI clamp on both
  backends, asserts the knobs actually change the CPU transport, three AOV
  cases gate the pass buffers, and the adaptive case gates the exact
  sample-count map plus progressive and AOV behavior.
- `tests/display_hook_smoke.mm` (133 checks): the display tail and the PF6
  chain mirror `apply_post` within one LSB, the enabled chain is a finite
  difference of the tail, the no-pyramid path is byte-identical, and the
  supervisor routes full-frame device publishes while falling back for regions
  and declined sinks.
- `tests/aov_smoke.cpp` (100 checks): pass parse, unknown/duplicate pass
  errors, normal/depth/albedo/material resolve invariants, beauty-only post
  identity, data-pass immunity to display knobs, TGA-data-pass rejection,
  mode validation, EXR structure, and CLI pass files.
- `tests/adaptive_smoke.cpp` (50 checks): knob defaults/ranges, fixed-vs-
  adaptive counts, strength/minimum monotonicity, inert-below-minimum, AOV
  resolve with per-pixel counts, AOV identity, and the CLI `--adaptive`
  surface. See `08-adaptive-sampling.md`.
- CLI smoke:
  `./build/tetopath demo --res 64x48 --spp 2 --exposure 1.5 --display ACES --dither -o build/post.tga`.

## 10. Warp RGB (PFX-3, provisional, 2026-12-16)

This layer is Operandi's own clean-room addition, shaped by a parameter
vocabulary after a lens-distortion effect in a supplied effects list. It is
not a parity port of any vendor effect: the field derivation, ranges and
sampling below are our decision, recorded in
`docs/SPECIFICATION_QUESTIONS.md` (PFX-Q1..PFX-Q3), and stay provisional
until reviewed in a Preview.

**Slot.** Fixed after `Clamp` and before `Blur`, so the spatial filter, the
energy family and grading layers all see the warped film.

**Item.** Type `WarpRgb`, duplicate items are an error, `enabled` defaults
to true. Channels:

| Channel | Default | Accepted | Meaning |
|---|---|---|---|
| `amount` | 0.25 | 0..1 (`kWarpMaxAmount`) | Overall warp scale. 0 is the identity. |
| `warpRed`, `warpGreen`, `warpBlue` | 0.5, 1.0, 1.5 | 0..4 (`kWarpMaxChannelWeight`) | Per-channel displacement multiplier. All three 0 is the identity; 0 leaves that channel unwarped. |
| `direction` | 0° | -360..360 (`kWarpMaxDirectionDegrees`) | Turns the gradient push, degrees counter-clockwise from +x. |
| `smoothing` | 1.0 px | 0..64 (`kWarpMaxSmoothingPx`) | Square box-smoothing radius on the luminance plane; 0 uses the raw luminance. A positive value rounds to at least 1 px. |
| `wrap` | `"clamp"` | `clamp`, `repeat`, `reflect` | Sampling rule outside the film. |
| `channelSpread` | 0° | -180..180 (`kWarpMaxChannelSpreadDegrees`) | Rotates the channel push directions apart: red by `-spread`, green 0, blue by `+spread`, same counter-clockwise sense as `direction`. 0 keeps them parallel. |
| `channelPhase` | 0 cycles | 0..1 (`kWarpMaxChannelPhase`) | Shifts the ripple phase between channels: red by `-360·p`°, green 0, blue by `+360·p`°. Inert while `ripple` is 0. |
| `ripple` | 0 | 0..1 (`kWarpMaxRipple`) | Depth of the radial displacement-length modulation around the film centre; 0 is off. |
| `ripplePeriod` | 0.08 | 0.01..0.5 (`kWarpMinRipplePeriod`..`kWarpMaxRipplePeriod`) | Distance between ripple rings as a share of the film's long side. Inert while `ripple` is 0. |
| `ripplePhase` | 0° | 0..360 (`kWarpMaxRipplePhaseDegrees`) | Moves the ripple rings relative to the film centre, degrees. Inert while `ripple` is 0. |
| `rippleFalloff` | 0 | 0..4 (`kWarpMaxRippleFalloff`) | Exponential radial decay of the ripple depth; 0 is uniform across the film. Inert while `ripple` is 0. |

The six modifier channels are optional in a packet: the host omits each
while it holds its neutral value (0, 0, 0, 0.08, 0°, 0), so packets written
before them keep the same channels and bytes.

**Field derivation.** There is one film in our post stack (no second lens
input), so the warp field is derived from the film itself:

1. Take the linear Rec.709 luminance of every pixel (before any change).
2. Optionally box-smooth it over a `2·radius+1` square clamped at the
   edges (`radius = max(1, round(smoothing))`; 0 skips the smoothing).
3. Per pixel, the raw gradient is the central difference of the smoothed
   luma with clamped 1-pixel borders:
   `gx = 0.5·(L[x+1] − L[x−1])`, `gy = 0.5·(L[y+1] − L[y−1])`.
4. The displacement for channel `c` is along `atan2(gy, gx) + direction`,
   measured film-relatively so the same picture warps the same way at any
   resolution (amended 2026-12-21 after the first Preview review: the
   original per-pixel form `32 · |grad|` px moved hundredths of a pixel on
   smooth gradients at real render sizes, so Warp RGB did nothing visible
   there). With `extent = max(w, h)` and `across = |grad| · extent` (the
   luminance change across the whole film):
   `dist = extent · min(kWarpMaxDisplacementFrac, kWarpGradientScaleFrac · across) · amount · weight[c]`,
   with `kWarpGradientScaleFrac = 0.08` and `kWarpMaxDisplacementFrac = 0.025`
   (2.5 % of the long side before amount/weights, so a hard edge at weight 1
   fringes by about what the per-pixel form gave on an ~800 px film).
   `dx = cos(angle)·dist`, `dy = sin(angle)·dist`; non-finite inputs or a
   non-positive extent give no displacement, and a zero distance copies the
   source pixel exactly.
   With modifiers (provisional, own design; neutral values keep the original
   shared unit vector and bit-identical pixels): channel `c`'s push angle is
   `atan2(gy, gx) + direction + spread[c]`, with `spread = [-channelSpread,
   0, +channelSpread]` in degrees. Its base distance `d` (the formula above
   before `weight[c]`) is multiplied by the ripple factor
   `f_c = 1 − ripple · exp(−rippleFalloff · r) · 0.5 · (1 + sin(2π·r/ripplePeriod + phase_c))`,
   where `r = hypot(x − (w−1)/2, y − (h−1)/2) / max(w, h)` is the radius
   from the film centre as a share of the long side and `phase_c` is
   `ripplePhase + [-360·channelPhase, 0, +360·channelPhase]` converted to
   radians. The factor stays in `[0, 1]` (depth is at most 1), so the ripple
   only weakens or strengthens the push and never flips it. The packet
   reader rejects out-of-range values and non-finite values (like the other
   Warp RGB channels); the helpers and the layer also clamp direct
   out-of-range settings and fall back to neutral on non-finite ones.
   `channelPhase`, `ripplePeriod`,
   `ripplePhase` and `rippleFalloff` have no effect while `ripple` is 0.
   `dist_c = f_c · d · weight[c]`, then `dx_c = cos(angle_c)·dist_c`,
   `dy_c = sin(angle_c)·dist_c`.
5. Each channel is sampled at `(x + dx, y + dy)` from the unmodified source
   film with bilinear interpolation and the wrap rule: `clamp` clamps to the
   edge, `repeat` tiles pixel centres modulo `limit` (so a sample landing
   exactly on the last pixel centre returns that pixel, and a bilinear cell
   crossing the seam blends the last pixel with the first), `reflect`
   mirrors over a `2·(limit − 1)` period. The unmodified RGB source lives in
   `PostWorkspace::scratch`; the luma planes live in `warp_luma` and
   `spatial_tmp`, all reserved before the frame so a steady-state publish
   allocates nothing.

**Identity.** Off, `amount = 0`, all three channel weights 0, or a frame
smaller than 2×2 leaves the film bit-identical; the modifiers never change
that identity. The host omits the item in all identity cases, so an old
scene's packet is unchanged. With the modifiers neutral, the old Warp RGB
fields and pixels are bit-identical to before they were added.

**Status and delivery.** WarpRgb is a host-only CPU layer in the post stack
(like HotPixels and Clamp); the device path reads the post-processed host
film, so there is no GPU mirror to diverge. `warp_rgb_offset`,
`warp_rgb_channel_spread_deg`, `warp_rgb_channel_phase_deg`,
`warp_rgb_ripple_factor`, `warp_wrap_coordinate`, `warp_sample_channel`
and `parse_warp_wrap` are exposed in `post.h` so `post_smoke` can test the
contract apart from pixels.

## Open questions

- Use the exact piecewise sRGB transfer curve, or keep the legacy 2.2 power?
  **Answered (PC5, 2026-12-08):** both, under distinct names. `sRGB` stays the
  legacy 1/2.2 power; `sRGB709` is the exact IEC curve.
- Honor scene-item order for post layers (true user-arrangeable stack), and
  what happens to layers whose order is undefined?
- Implement post on Metal for 4K/HDR output, or keep the host stage and only
  move it for interactive 4K? **PF6/PF8 answered the display-time half:** the
  energy family, CA (including the procedural mask pin) and Vignette run on
  device; denoise/hot pixels/clamp remain host-only.
- Adaptive sampling landed in Phase 4c; its variance metric, reserved knobs,
  and sample-count gate are frozen in `08-adaptive-sampling.md`.
- AOV implementation details and the info-channel split: see
  `06-aov-pass-plan.md`.
