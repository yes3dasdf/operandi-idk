# 04 — Post and lens stack

**Sources (read-only spec):** `spectral-re/docs/spectral-map/04-post-lens.md`,
`06-lens-ca.md`, `07-post-process.md`, `09-lens-knobs.md`, `15-aces-ocio.md`;
`the external observation archive (02-render-passes.md)` (pass/post/denoise split).

## 1. What the reference teaches (observed structure)

1. **Post = a user-arrangeable layer stack of items.** Each post effect is its
   own item type under an output item: denoise (with per-pass denoiser
   outputs and its own heavy stage), chromatic aberration, lens flare,
   dither, hot-pixel removal, clamp. Layers carry per-channel knobs were
   flagged (`postLayer`, `lensFlare`/`lensFlareExtent`; data-only layers
   evaluate nothing on frames — the renderer consumes their channels).
2. **Separate ray-level effects from post layers.** Dispersion is ray-level:
   a mode enum (Abbe number / Cauchy formula) with a per-material coefficient,
   connected via a node; random per-sample wavebands.
3. **Lens = thin-lens vs realistic-lens switch** with:
   - host-camera link gates: knobs like f-stop/focus/film offsets default to
     taking the host's camera values; when a gate is on, the renderer-side
     twin knob hides. Per-knob gate bools; gates switch camera-type-gated.
   - a catalog of named measured lens designs (double-Gauss family, Petzval
     family, retrofocus, fisheyes, magnifying glass) as *ray models*, driven
     by pin tables + a settings file; camera/imager/postproc are three
     separate pin tables (73/31/15 counts observed).
   - distortion/fisheye knob quintet, optical vignetting knobs.
4. **Color management.** A display-transform enum (basic / OCIO / ACES / AgX /
   smooth), applicable as the tail-layer of the tonemap; look/response-curve
   layers as thin enum slabs; the *math* is engine-side. Stack order observed
   in the emulating workspace's own pipeline: NR → CA → flare → tonemap →
   dither. The later 2026.6 decomp (`design/63` §2.3) corrects the energy/CA
   order; see §3.

## 2. tetopath translation

- **Post layers** — one item type per effect under a `RenderOutput` item,
  per-knob visibility hints (our own UI, Phase 5):
  `Denoise`, `ChromaAberration`, `Vignette`, `LensFlare`, `Bloom`, `Glare`,
  `Dither`, `HotPixels`, `Clamp`, the PC1 spatial filters `Blur` and
  `Sharpen`, the PC2 grading layers `WhiteBalance` and `Curve`, and the PC3
  `Lut`.
- **Display transform** — `mr_sdrDisplay` enum on kernel settings + a
  `mr_acesTonemap` "force" toggle, exactly mirroring the reference's quick
  toggle; other display slots (OCIO / AgX / smooth) are reserved enum slots
  for later phases. ACES math will be tetopath's own implementation of a public
  fit (not the engine one).
- **Lens.** Thin-lens first (focal length, focus distance, f-stop, aperture
  aspect), the gates (`useHostFStop` etc., defaulting on) keep scene-from-
  glTF cameras authoritative; realistic-lens presets are Phase 6 with a
  `mr_lensPreset` enum behind three tables (camera/imager/postproc), and the
  distortion quintet, optical vignette.
- **Dispersion.** `mr_dispersion` defaults 0 (identity in tests); modes
  number/units follow our own design: 1 = Abbe-number fit, 2 = Cauchy B with
  explicit wavelength unit handling; wavebands 400–700 nm sampled per ray.

### 2.1 AOVs are not post layers

The render-pass evidence (`the external observation archive (02-render-passes.md)`) separates
three things the reference keeps distinct:

1. **raw passes** — beauty, normal, depth, material ID, albedo, light/volume
   passes;
2. **post-processing** — denoise, hot pixels, bloom/glare/flare, CA, vignette,
   sharpen, blur;
3. **output AOV layer / tonemap** — the imager and display transform applied
   to a pass id for display or export.

Denoising is the bridge: it consumes beauty plus auxiliary albedo, shading
normal, hit distance, and roughness, and can emit per-component denoised
results. That is still a *pass consumer*, not a license to run the display
stack over every AOV.

tetopath rule:

- the post stack runs on **beauty only**;
- `normal`, `depth`, `material`, and `albedo` are raw linear data and bypass
  exposure, display, dither, denoise, clamp, CA, and flare;
- the host `Denoise` layer starts as beauty-only; albedo/normal buffers now
  exist and become optional guidance in a later slice;
- no per-pass tonemapping and no display-pass selection in v1.

See `07-render-passes.md` for the pass contract.

## 3. Stack order — tetopath fix order

```
render HDR accumulate → Denoise → HotPixels → Clamp → Blur → Bloom → LensFlare → Glare → CA → Vignette → Sharpen → WhiteBalance → Curve → Lut → Tonemap(SDR enum) → Dither → write output
```

(The Phase 4 emulation contract recorded NR → CA → flare → dither, but the
2026.6 decomp in `design/63` §2.3 puts the postFx energy family before CA;
PF0 (`design/64`) adopted that verified order; PF2/PF3 fill the `Bloom`/`Glare`
slots between Clamp and CA. PC1 (`design/14 §5`) adds the imager spatial
filters, placing `Blur` after `Clamp` and `Sharpen` after `Vignette`; PC2 adds
the `WhiteBalance` and `Curve` grading layers after `Sharpen`, and PC3 adds the
`.cube` `Lut` after `Curve`. Our version
still slots tonemap between the layers and dither, and clamps after denoise so
the denoiser never smooths clamped-out pixels. This order is a recorded
decision — test-gated in Phase 4.)

**Phase 4 realization:** `src/core/post.cpp` applies that exact order to the
beauty buffer; the display enum is `Linear`/`sRGB`/`ACES` (device `display_film`
indices 0/1/2) plus the PC5 host-only `sRGB709`/`Filmic`/`AgX` on
`KernelSettings.display`, and the optional OIDN backend (bilateral fallback)
resolves the denoiser question above. Pass data bypasses this stack. The full
channel table and identity gates live in `../design/05-kernel-post.md`; the pass
contract lives in `07-render-passes.md` and `../design/06-aov-pass-plan.md`.
PF5 (`design/64`) adds the observed CA `mask` texture pin: a procedural mask is
sampled in screen UV and scales the radial split per pixel, with an inline
uniform fallback; `1.0`/white is the bit-identical default. PF6 moves the
energy family and uniform-mask CA into the OV6 `display_film` command buffer;
PF8 completes that path with Vignette and the procedural CA mask pin. PC1 adds
host-only `Blur`/`Sharpen` layers around the device chain: a separable Gaussian
before the energy family and an unsharp mask after Vignette, both identity at
their zero effect knob. PC2 adds host-only `WhiteBalance` and `Curve` after
`Sharpen`; PC3 adds the host-only `.cube` `Lut` after `Curve`. Their defaults
are exact identities. The CPU chain stays the oracle, and denoise/hot pixels/
clamp plus the PC1/PC2/PC3 layers stay on the host.

## 4. Module plan

- `src/core/post_stack.*` — ordered layer list + `apply()` over the HDR
  buffer.
- `src/core/camera.*` — thin-lens sampler + gates + distortion row.
- `tests/post_smoke.cpp` — ACES anchors, identity-at-default correspondences
  per layer, disabled-layer ⇒ bit-identical output (the parity contract the
  reference-emulation workspace uses for every feature).

## Open questions

- Denoiser choice for v1 (bilateral approximation vs OpenImageDenoise
  dependency) — decide in design, not here. The observed auxiliary-AOV
  contract argues for keeping normal/albedo available if a real denoiser
  lands.
- Lens-flare extent semantics: PF4 (`design/64`) landed a single `extent`
  scalar for axis length/ghost spacing, with the direction recorded as ours;
  the recorded tooltip fixes only the intent.
- Whether display/tonemap ever needs per-AOV variants (the reference exposes
  per-pass tonemapping; tetopath v1 deliberately does not).
- Depth-aware fog (Phase C) is **landed as PC4 (2026-12-08)**: it consumes the
  same optional depth guide as the display-stage denoiser, is host-only, and
  is the identity when disabled, at density 0, or without a depth plane. PC7
  (2026-12-08) added height falloff from a host-resolved `position` guide
  (primary hit world space reconstructed from depth and the camera basis); a
  missing position plane is a named identity, not a screen-space guess. Blur
  and Sharpen are landed on the host path in the spots recorded above, and
  WhiteBalance/Curve/Lut/Fog follow. Bloom / glare / flare / CA / Vignette
  placement is landed
  (`Blur → Bloom → LensFlare → Glare → CA → Vignette → Sharpen → WhiteBalance → Curve → Lut → Fog`,
  PF0/PF2–PF8, PC1/PC2/PC3/PC4/PC7), but the host-only layers do not yet run
  inside the device chain. PC8 (2026-12-09) landed the imager authoring
  surface on the host path: WhiteBalance auto (grey-world, strength) with a
  core picker helper, and Curve control-point/hue curves. The viewport
  picker app wiring is still open. Phase C resumed 2026-12-08 with PC4
  depth-aware distance fog and PC7 height falloff (host path, depth plus
  world-position guides).
