# 63 — Spectral lens flare & chromatic aberration, from the 2026.6 decomp → tetopath postfx improvements

**Status:** written 2026-11-08; G1–G6 landed as PF0–PF6 (2026-11-08/09), and
PF7 completed the G2 `scaleWithFilmSize` shift tail plus the doc-14 Vignette
slot. G7 (the ray-level camera CA model) remains proposed and belongs to
`design/25 §6g`, not the post chain; see `design/64` for the landed phases.
**Evidence base (read-only):** `<analysis-workspace>/ghidra_12.2_PUBLIC/examine/spectral-kit-2026.6/` —
`the reference renderer library` (278 MB, image base 0x0) string/registry surfaces
(`host_live_rework/csv_libspectral/`), a targeted Ghidra decompilation of the
compositor/postfx launch code (`/tmp/flare/decomp`, from the function-scan below),
the Host kit cfg channel surfaces (`SpectralCameraPrescription`/`light_transport`
CSVs), the the reference kernel archive OSL headers (lens-optics *model* surfaces), and the
existing observation CSVs (`the external observation archive (spectral-camera-photon-flare)/`).
Nothing here copies vendor math or code; algorithm sketches marked **ours** are
written from the recorded structure, tooltips, and public literature.

Companion reading: `architecture/04-post-lens.md`, `design/05-kernel-post.md`,
`design/14-quality-roadmap.md §5 (Phase C)`, `upgradesplan.md R2`, and design 34
§4.0h (the GPU display handoff this plan rides on).

## 1. Where the effects actually live in Spectral (ground truth)

Three *distinct* mechanisms carry Spectral-looking flare/CA — tetopath currently has
one of its own; getting "Spectral-like" means matching the right one:

| surface | node/knob family | what decomp shows |
|---|---|---|
| **Post AOV layer** (user items) | `NT_OUTPUT_AOV_LAYER_ADD_BLOOM` (0x1c6), `ADD_GLARE` (0x1c7), `ADD_LENS_FLARE` (0x1c8), `ADD_CHROMATIC_ABERRATION` (0x1c9), `ADD_VIGNETTE` (0x18d) | registered like every other output-AOV layer, pin id 0x3aa/0x3ab (lensFlare/lensFlareExtent), 0xa28/0x3a8 (chromaticAberration/Intensity), legacy imager pair `P_BLOOM_POWER`(0xe)/`P_GLARE_{POWER,RAY_AMOUNT,ANGLE,BLUR}`(0x40,0x41,0x3e,0x3f) |
| **Device post-fx pass** (the film) | `ComputeRenderDevice::postFx(TonemapWork&, bool, RenderFilmData const&, TonemapInfo const&, Glsl::DevTonemapParams const&)` | lambdas `$_3..$_10` queue the whole finishing chain as Metal compute kernels (names below) |
| **Compositor module ops** (per-buffer DAG, standalone compositor) | `ComputeCompositorOperations::{addBloom, addGlare, addLensFlare, addChromaticAberration, addVignette, blur, sharpenCombine, convertForSdrDisplay{Basic,Aces,Agx,Smooth}, …}` | each op = one CPU wrapper + queueComputeShader<ParamsT>; ops take `(Compositor::BufferHandle const&, float…, bool…)` |
| **Ray-level lens** (transport) | universal camera `mChromaticAberration` + the Seidel block (`mSphericalAberration` … `mFieldCurvature`), simulated-lens camera (16 prescriptions) | camera-struct field dump at the the reference kernel archive symbol pool (0x494e8387 band): CA here is "0% = none, 100% = a realistic amount" **ray-sampled** per wavelength, not a post op |

So the answer to "does Spectral do CA in the lens or in post?" is *both*, keyed by
10 orders of magnitude of knob realism: the camera knob is a ray model; the
`Add chromatic aberration` layer is a screen-space post op with one intensity
float (`addChromaticAberration(BufferHandle, float)` — the whole effect is
one float).

## 2. The device post-fx chain, in order (from the mangled-name dispatch)

`postFx` encodes its launches as syslog-style lambdas; the mangled type names
appear in the libspectral string tables in *source order* inside
`ComputeRenderDevice::postFx`. The chain is:

```
postFxUploadAndConvert (upload film + exposure/context, DeviceImage2D)
  → PostFxAccumulate            (λ₃): accumulate downsampled samples
  → (mip loop, per level j)     λ₄( uint ) → kernel PostFxBloomParams
  →                             λ₅( bool, bool, float, float ) → kernel LensFlareParams
  →                             λ₆ → (flare tail pass)
  → (second loop, per level j)  λ₇( uint ) → kernel PostFxGlareParams
  →                             λ₈( bool, bool, float, float ) → (glare/flare-shaped launch, same 4-arg shape as λ₅)
  →                             λ₉ → (pass tail)
  →                             λ₁₀ → kernel ChromaticAberrationParams
  → (media prep per AOV)        postFxMedia → PostFxMedia{DataPrepAov,DataPrepD2d,
                                  DataPrepNormMist,BlurDownsample,BlurUpsample,Render}
```

Key structural facts to copy:

1. **Bloom is a mip pyramid, shared with glare.** Bloom and glare re-run
   *per mip level* (λ₄ and λ₇ take the level index). The shared knob docs state
   the radius space directly:
   - spread start ≈ `0.6·√2 / image_length`, spread end ≈ `614.4·√2 / image_length`;
   - "to maintain the same result when scaleWithFilmSize changes, add
     `log2(image_length)` to spectral shift".
   That is exactly radius = cumulative power of two blurs: each mip halves the
   blur wavelength; ~11 levels cover 0.85 px → 869 px (mip 10), and hue/color
   bookkeeping lives in the same log2 units.
2. **Lens flare and glare are separate kernels launched from the same pyramid
   state, flare first.** Two launches with the same `(bool, bool, float, float)`
   capture shape sit at the flare slot (before glare) and the glare tail —
   the same launch surface serves both, parameterization differs by kernel.
3. **Chromatic aberration is the *last* color-space op before media/display.**
   It runs after bloom/flare/glare, still on the linear device image
   (`ChromaticAberrationParams` is queued from λ₁₀ after the glare family), i.e.
   Spectral's own "post stack" order is effectively
   `accumulate → bloom(mips) → lens flare → glare(mips) → [tail] → CA → media → tonemap/display`.
   tetopath's recorded order (`denoise → hot → clamp → CA → flare → tonemap`) puts
   CA *before* flare — a real divergence, fixed in §5 G1.
4. **Exposure/gates are upstream.** The bloom/glare min-brightness doc:
   *"The minimum brightness of a pixel to have bloom and glare applied. The
   brightness is measured after the application of the exposure"* — the threshold
   is evaluated post-exposure inside the device pass, not on raw transport
   radiance.

## 3. Kernel inventory (all names ground-truth from strings)

Compositor op family (`ComputeCompositorOperations::*`, one GPU kernel each via
`queueComputeShader<Params>`):

`addLensFlare(BufferHandle, float, float, bool)` ·
`addChromaticAberration(BufferHandle, float)` ·
`addBloom(BufferHandle, float, float, bool, float, float, float, bool, float, float, bool)` ·
`addGlare(BufferHandle, float, uint, float, float, float, float, bool, float, bool, float, float, bool)` ·
`addVignette(BufferHandle, float)` ·
`blur(BufferHandle, float)` · `sharpenCombine(BufferHandle, float)` ·
`removeHotPixels(BufferHandle, float)` · `expandContract`, `unblend`, `blend`,
`adjustColor/Contrast/Hue/Opacity`, `mapRange`, `clamp`, `invert`, `applyGammaCurve`,
`applyCustomCurve`, `applyCameraResponseCurve`, `applyCustomLut`, `applyOcioLut`,
`applyRgbMatrix`, `boostHighlights`, `convertForSdrDisplay{Basic,Aces,Agx,Smooth}`,
`writeImage`, `writeTexture`, `writeSolidColor`, `writeCryptomatteMask`,
`prepareLegacyBlend`, `disablePartialAlpha`, `pickColor`, `openImageDenoise`,
`convertFromToOidnLayout`.

Supporting kernel params (name = ground truth): `CompositorAddBloom{Prepare,
BlurBloom, Accumulate, Finish}Params` + `CompositorAddBloomBlurGlareParams` —
**bloom = 5 GPU passes inside one op** (prepare bright pass → two blur paths —
bloom texture and glare texture → accumulate → finish). This is the strongest
single hint of Spectral's flare structure: the *bloom pyramid and the glare streak
layer are separate intermediate images that get combined in the finish pass*,
and `addLensFlare` is a *different op on top of that finish state*.

The film/postFx family: `PostFxAccumulate`, `PostFxBloom`, `PostFxGlare`,
`PostFxHotPixelFilter`, `PostFxComposite`, `PostFxProcessOutputAov`,
`PostFxMedia{DataPrepAov, DataPrepD2d, DataPrepNormMist, BlurDownsample,
BlurUpsample, Render}`, `LensFlare`, `ChromaticAberration`, `TonemapInfo`,
`TonemapBeauty`, `PreviewTonemap`, `InfoChannels`, `BakingPadding{,CleanEdges}`.

**Audit trail.** The op→launch mapping above was recovered without Ghidra by
decoding the ARM64 dispatch chains that reference the op-name strings
(`adrp+add` then `cmp`/`b.eq` sites in `__TEXT.__text`):

- compositor-op band, all in one dispatcher: `0x97156a0…0x9716cc8` —
  per-op sites map to `addGlare$_1/$_2/$_3`, the bloom `$_1/$_2` stages,
  `CompositorAddLensFlareParams → addLensFlare$_0` (0x97162b8),
  `CompositorAddChromaticAberrationParams → addChromaticAberration$_0` (0x9716590),
  `CompositorAddVignetteParams → addVignette$_0` (0x97167f8), and the
  `convertForSdrDisplay{Basic,Aces,Agx,*}` queue sites (0x97168f4…0x9716cc8);
- postFx band: `0x978737c…0x97889e4` — `postFx` closures `$_3`(PostFxAccumulate),
  `$_4(uint)`(PostFxBloom, four queued variants = EE0_…EE2_ nested),
  `$_5(bool,bool,float,float)`(LensFlareParams, 0x9788774),
  `$_6`, `$_7(uint)`(PostFxGlare + nested variants), `$_8(bool,bool,float,float)`,
  `$_9`, `$_10`(ChromaticAberrationParams), followed by `postFxMedia` closures.
  The duplicate `$_8` shape confirms one launch surface serves the
  flare-family kernel twice with the same 4-arg capture (§2.2).
- the two `queueComputeShader` for `LensFlareParams` and `ChromaticAberrationParams`
  in the 0x0c808xxx/0x0c809xxx string bands (tonemap-path kernels, distinct from
  the compositor op family in 0x0c7bxxxx) carry the same two-kernel split: **flare
  before glare, CA after both**, only one kernel for CA itself.

- **CPU-side observations (Ghidra decomp, the analysis workspace's `SpectralLib` project).** The
  flare launch cluster around `0x9715254`/`0x9715a70` (lambdas with vtables
  `PTR_FUN_10354bb8/c38/d38`, reached only via std::function dispatch — no direct
  callers) shows how the two declared floats are consumed:
  - `FUN_09715254`: builds a **20-byte** params block `{uint, major/minor
    direction ratio, (major–1, minor–1) from buffer dims at +0x18/+0x1c,
    dominance-flip bool}` and queues kernel hash `0x17fc09f6a4c83fa8` — i.e.
    flare works in **axis-major ratio space with the two frame dims fed
    explicitly** (the flare axis is anchored to the frame, consistent with the
    ghost-axis-through-frame model).
  - `FUN_09715a70`: `f1 /= (float)captured_uint`, `f2 *= 0.25 + captured_float`,
    queues kernel hash `0x2ef1be29def05c8` — the `×0.25` step supports a
    **per-stage quarter-stepped scaling** (extent semantics), but which float is
    strength vs extent is *not* pinned by this function; the (Strength, Extent)
    ordering stays channel-label based (`cmOctaneOutputAovLayerAddLensFlare`
    rows: `lensFlare → Strength`, `lensFlareExtent → Extent`).
  - The std::function type-compare thunks decompose the glue: each op emits
    clone/destroy/invoke managers at repeatable 96/64/32-byte shapes around its
    `$_0` (addGlare::$_3 thunk `0x9716000`, addLensFlare::$_0 thunk
    `0x97162b4`, addChromaticAberration::$_0 thunk `0x971658c`), and
    per-layer-node plumb lambdas push params by component hash (e.g.
    `0x426672aacfccdf`, `0x662f16dd8a8b9f17`, `0x52df45f5dfc4c8e`) into the DAG —
    confirming Spectral plumbs the AOV-layer knobs into the device postFx chain
    through the compositor graph, not a separate post stack.

Not recovered: the *field lists* of each params struct (asserted only as far as
the mangled signature lists); "λ₆/λ₉" are closure positions whose kernels did
not carry a flare-name string and are not asserted.

## 4. Knob semantics (tooltips verbatim, each is a design constraint)

From `csv_libspectral/strings.txt` (addresses noted):

| knob | doc in the binary | implication |
|---|---|---|
| `lensFlare` (strength) | "The intensity of the lens flare highlights. 0% means no lens flare. 100% means the lens flare is as strong as the original image (ignoring color tints)." | flare strength is normalized **relative to the image energy**, not an absolute additive; 1.0 doubles toward flare-equal-to-source |
| `lensFlareExtent` | "Controls the overall length and distances between lens flare highlights." | one scalar controls both ghost axis length *and* spacing (multiplicative, not list-of-offsets) |
| `chromaticAberrationIntensity` | "0% means no effect. 100% means an exaggerated effect." | deliberately unreal at max — Spectral's own doc admits the post CA is a style knob |
| `bloom_power`/`glare_power` | "0%…100% means the max bloom/glare possible given the spread start and spread end values" | power is normalized in the same (min,max) radius space ⇒ energy before/after clamp, not a plain gain |
| `glare_ray_amount` | "The number of glare rays to add. The angles of the rays are evenly spaced around a half circle." | streak set = N rotations spaced 180°/N; the kernel is a *directional* multi-rotation of one anamorphic streak |
| `glare_angle` | "The angle of the first glare ray in degrees clockwise from horizontal." | rotation-only re-mapping; distribution fixed |
| `glare_blur` | "The width of the range of angles covered by each glare ray, in degrees." | each ray has a *fan width*; implemented as angular spread of the streak kernel |
| `spectral_intensity` / `spectral_shift` | "rainbow-style color effect… strength/phase" | rainbow intensity + hue phase, in log2 mip units (see scaleWithFilmSize formula) |
| spread start/end | "minimum/maximum blur radius as a proportion of max(width,height); ideally ~half a pixel at max resolution" | radius space is frame-relative by default; the scale-with-film gate re-meters it |
| `minBrightness` | "minimum brightness of a pixel to have bloom/glare applied … measured after exposure" | hard gate on post-exposure luminance |
| `scaleWithFilmSize` | "bloom/glare scale with film size; stability formula: spread start = 0.6·√2/len, end = 614.4·√2/len, shift += log2(len)" | the hairline→macro span with fix numbers; the √2 factor is the exact per-mip blur growth (2D radial σ per mip step) |

Camera/transport-side CA (whole-context contrast, quoted once):
`mChromaticAberration` — "0% means none, 100% means a realistic amount. Larger
values result in an exaggerated effect."

## 5. tetopath today (state check against the decomp)

`src/core/post.cpp` (all CPU, linear-light HDR):

| layer | what it does now | decomp delta |
|---|---|---|
| `chroma_layer` | two bilinear taps, R shifted `+amount` px outward, B `−amount` px inward, radial dir from center, amount in *pixels* | order divergence: Spectral runs CA **after** bloom/flare/glare (§2.3); Spectral's amount is normalized 0–100%, and the wall-clock side (mChromaticAberration) is a separate ray-level model — teto's post CA should stay the post one, but move it |
| `flare_layer` | quarter-res bright pass (luminance > threshold) → two 3×3 box blurs → 4 mirrored ghosts (warm/cool tints, weights 1/.55/.45/.25) | missing: flare energy relative to the source (Strength normalization §4), `extent` spacing/length scalar, bloom-pyramid-coupled seed, `minBrightness`-style post-exposure gating, and the warm ghost set generated by *refraction order*, not fixed tint |
| — (no bloom layer) | gaps in R2 | Spectral ships `Add bloom` + `Add glare` as separate layers with shared spread/rainbow knobs; bloom is a 5-pass pyramid with a **glare texture** that then feeds the glare/flare kernels |
| order | `denoise → hot → clamp → CA → flare → tonemap → dither` | Spectral postfx on the *device film*: `accumulate → bloom(mips) → flare → glare(mips) → CA → media → tonemap/display`; teto's exposure/tonemap live after `apply_layers`, matching "measured after exposure" gating only if we gate inside flare on post-exposure luminance |

Also relevant: the *film* is now device-resident at the publish boundary and
`display_film` already runs a GPU tail in the shell command buffer (design 34
§4.0h, landed) — the OV6 "GPU post layers" slot is now filled by PF6
(`design/64`), which is exactly where Spectral's `postFx` model explains why it
*should* be a real chain there, not just tonemap+dither.

## 6. Improvement plan (graded, each independently landable)

Proposed delivery order; delivery is staged as the executable workflow in
`design/64-tetopath-postfx-phase-workflow.md` (phases PF0–PF7 mapping the
G-numbers below; that doc owns the slice loop and gates). Each is its own
slice with the same gate style teto
already uses (identity-at-default ⇒ bit-identical, CPU/Metal parity ≤ 1 LSB,
golden update with an A/B note).

### G1 — Fix the recorded engine order (no new pixels at defaults)

State change: `… → clamp → denoise → hot-pixels → bloom → flare → glare → CA → tonemap → dither`.
CA moves **after** the energy layers, matching the decomp chain; the
`docs/design/05` order table gets amended, not silently changed. Gate: goldens
for existing-simple-scenes (no bloom/flare/CA layers) stay bit-identical;
scene-with-CA-only changes (expected, call out the A/B).

### G2 — Bloom pyramid layer (`Add bloom`)

New `Bloom` item: `power`, `spreadStart`, `spreadEnd`, `spectralIntensity`,
`spectralShift`, `minBrightness`, `scaleWithFilmSize`. Implementation **ours**,
structured after the observed 5-pass shape:

1. bright pass (threshold = `minBrightness` on **post-exposure** luminance when
   the flare consumes it before tonemap; store mip0),
2. mip chain with per-level radius growth ×2 and the σ-per-mip factor √2/2
   (0.7071) implied by the recorded `0.6·√2 → 614.4·√2` span: `r(i) = spreadStart · 2^i` pixels,
   stop at `r ≥ spreadEnd · max(w,h)`; chain length `L = ceil(log2(spreadEnd/spreadStart))`,
3. accumulate power-scaled set: `power ∈ [0,1]` blends the accumulated chain
   contributions (the "100% = max possible given spread" meaning ⇒ do the
   normalized energy pass: `weight_i ∝ power`, normalize by `Σ weight_i`),
4. rainbow colorize: hue = `phase + i·Δ` (log2 units, public formula), strength
   = `spectralIntensity`,
5. finish: add accumulated bloom back to the film before tonemap.

Gate: half-pixel spread at `spreadStart = 0.5/max(w,h)·√2` matches ≥ half-pixel
blur honestly; `scaleWithFilmSize` parity test = render at 2× extent with the
recorded formula adjusted (spread × 2?, shift unchaned for film-relative); the
metadata `film_slots` report unchanged.

### G3 — Glare layers (`Add glare`) on top of the same chain

Item: `power`, `rayAmount (uint)`, `angle (deg)`, `angleBlur (deg)`,
spread/colorize/min-bright as shared with G2. Kernel sketch (**ours**): one
streak kernel run `N` times with rotations evenly spaced over a half circle
(`θ(k) = angle + 180°·k/N`), each streak an anamorphic Gaussian with fan width
`angleBlur`; per-streak contribution weights from the power normalization; the
streak set *adds to* the bloom pyramid (separate intermediate, like the
`BlurGlare/Finish` pair).

**Status:** landed 2026-11-08 as PF3 in `design/64`. The PF8 slice later fixed a
device ordering defect exposed by the stronger Vignette fixture: the glare
power/tint were assigned after the accumulation loop, so `post_glare_accumulate`
scaled every contribution by zero (a silent no-op on non-saturated input). See
`design/64` §4.PF8.

### G4 — Lens flare rebuild

Keep the ghost model, upgrade its contract:

- Inputs: `intensity` (0–1, additive energy ≤ "as strong as the original"),
  `extent` (single scalar; ghosts spaced by `extent^-1` multiplicative offsets,
  length clipped by extent), and the aperture (blade count/rotation/roundedness
  already on the camera item) driving a **blade-shaped primary highlight**,
  not a fixed warm/cool tint set (**ours** — Spectral's tint-cycling evidence is
  only indirect here),
- Seed: flare energy comes from the *bright* sources (`minBrightness` gate
  shared with G2/G3), sampled from the same pyramid so the effective resolution
  is uniform with bloom,
- Energy normalization: `Σ source_bright · intensity` makes "100% = as strong
  as the original image" a closed contract, matching the tooltip verbatim.

**Status:** landed 2026-11-08 as PF4 in `design/64` (extent direction is ours;
the recorded tooltip pins only "overall length and distances").

### G5 — CA correctness + placement

- Move CA after energy layers (G1 ordering).
- Radius-space fix: current code spreads `±amount` **pixels from the image
  center** on an already-wrapped radial — Spectral's doc ("100% = exaggerated")
  implies a normalized split that at least reaches the edge at max; keep
  bilinear taps, but clamp/parameterize as a 0..1 amount, our percent scale =
  `amount_px/max_r` where `max_r` = corner distance (documentation honesty: our
  scale, our unit).
- Optional `texture` pin (decomp registry `P_CHROMATIC_ABERRATION` 0xa28):
  when present, scale the radial split per-pixel by the texture — the pin is a
  *documented* extra (mask), so it is a graph-input slot in teto's post item
  contract, deferred to the AOV-layer input slice.

**Status:** landed 2026-11-08 as PF5 in `design/64`. The link resolves a
procedural `PlanTexture` sampled in screen UV; an inline `mask` channel is the
uniform fallback. Image masks remain a loud error until an image-input slice.

### G6 — GPU residency for the flare family (OV6/GPU-post-slot)

The decomp chain (§2) is a device pass in Spectral; teto's landed
`display_film` sink is the ride-on point:

- extend `DisplayFrame`/`DisplayBinding` (contract-v13, four-file bump) with
  the count of intermediate pyramid rows so the pass can allocate chain mips
  in display memory (the display is the *only* postfx slot that needs the
  pyramid; the CPU post stack keeps the parity contract),
- order: rotate the bloom/flare/glare/CA stages into `display_film`'s command
 buffer **before** the exposure+transform; when no pyramid is needed
 (no bloom/flare/glare layers), byte-identical path today (already the case),
- CPU fallback (headless, no command buffer) keeps the CPU chain so
  `display_hook_smoke`'s 1-LSB contract extends to flare: kernel `flare_mip` +
  CPU mirror at low mip counts.

**Status:** landed 2026-11-09 as PF6 in `design/64`. `DisplayFrame` (320 B)
carries the mip/chain layout and effect knobs; ten `post_*` entries run
bloom → flare → glare → CA on one shared chain buffer before `display_film`'s
exposure+transform tail. The CPU chain stays the oracle/fallback, and CA with
a linked mask texture stays on the host. `display_hook_smoke` gates the chain
≤ 1 LSB, the chain-vs-tail finite difference, and the no-pyramid
byte-identical path. **Extended by PF8** (`design/64` §PF8): contract v14 adds
`post_vignette` and the procedural-mask binding, so Vignette and linked-mask CA
also ride the chain; only denoise/hot pixels/clamp remain host-only.

### G7 — Camera-side CA is *not* this doc's postfl — record it

tetopath design 25 §6e already landed the Seidel ray-space set
(`sphericalAberration` … `fieldCurvature`); the universal-camera
`mChromaticAberration` **ray** pair (exit-pupil offset/radius LUT + per-sample
wavelength through the Seidel model) belongs in design 25 as a future §6g
(ray-level CA): per-pixel wavelength sampling already exists for dispersion
(`mr_dispersion`), so the pairing is: keep `mr_dispersion` for *material*, add
a camera knob only if a Seidel-linked waveband sample reuses the same sampler
state. No change to this post doc beyond the cross-reference.

## 7. Honest limits

- The **MFLT/MFB kernel bodies for flare/CA are not recovered** — param types,
  launch shapes, chain order, knob semantics and formulas above are string/
  registry/regression evidence; the per-pixel math is *ours* and labeled so.
- The exact float semantics of the Compositor `addLensFlare(buffer, f, f, bool)`
  pair are name-level (float, float) — treated as `(strength, extent)` from the
  channel labels, to be confirmed against a graph-tracing session if one opens.
- `spectral_shift` doc is indirect evidence for log2 hue units (the formula only
  mentions spread scaling); the hue step size per mip is our choice.
- Post-layer *defaults* (bloom spreading, glare 5 rays, etc.) are not in the
  tooltips; teto decides its own defaults and documents them as ours.

## 8. Gates summary (proposed)

1. `post_smoke`: new B/G/L/CA cases; identity-at-default; CA-order A/B
   recorded; `scaleWithFilmSize` parity at 2× extent; flare energy ≤ "as strong
   as the original" bound; glare ray-spacing determinism.
2. `display_hook_smoke`: extends to one bloom + one flare chain on GPU with
   CPU-mirror ≤ 1 LSB; no-pyramid path stays byte-identical.
3. `gpu_parity`: byte-identical when every energy layer is disabled.
4. Goldens: single update per landed slice with A/B note in `docs/design/05`.
