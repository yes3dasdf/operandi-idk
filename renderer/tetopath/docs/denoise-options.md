# Denoise options (beyond Open Image Denoise)

**Status:** first proposed 2026-11-04; rewritten the same day. The
original version selected MetalFX and the implementation was built the same
day — then withdrawn before commit. This rewrite replaces that decision-first
page with an **options comparison against the reference renderer's denoiser**
(using the reverse-engineering evidence gathered 2026.11.01–11.03), a record of
the withdrawn attempt, and a *comparison plan* whose recorded outcome is what
selects the method. E0–E1 progress is recorded in §6 (the E1 filter core landed
2026-11-04 as a CPU oracle; the doc-22 measurement sweep is still open).
**Scope:** teto on this Mac (Apple M4, macOS 26). Denoise is a **display-stage
effect only** — raw film, AOVs, and file output stay raw unless a future output
switch explicitly says otherwise. A default-off denoiser must leave every byte
of the display path unchanged.
**Method rule of this page:** no vendor code, weights, models, or design docs
are copied. The reference's contracts and control knobs are learned from
strings, symbols, and config inventories; teto copies the *shape of the
problem*, never an implementation.

**Related:** `docs/design/37-denoise-algorithm.md` (v1 algorithm + phases D0–D5
and the gate catalog), `docs/design/22-pre-denoise-quality.md`
(reference-error method), `docs/design/34-overhaul-phase-plan.md`
(§4.0i film scale, §4.0j display upsampler, landed 2026-11-04),
`docs/design/60-film-slot-model.md`, `the external observation archive (apple-ai-stack)/README.md`
(F11 MetalFX finding), `the external reference archive (spectral-denoiser)/README.md` + its CSVs
(the anchor evidence, below), `include/tetopath/post.h`, `src/core/post.cpp`,
`src/core/denoise.cpp`, `src/core/supervisor.cpp`, `include/tetopath/gpu.h`.

---

## 0. Source anchors for this page

| Anchor | Path | Used for |
|---|---|---|
| `SRC-OCT-DEN` | `the external reference archive (spectral-denoiser)/README.md` and its nine CSVs | method enum, knobs, lifecycle, guides, compositor channels, device status |
| `SRC-OCT-FILM` | `<analysis-workspace>/ghidra_12.2_PUBLIC/examine/film-writeup-2026.11.03/WHAT-HAPPENS-TO-FILM.md` | film pipeline stage order, `UpSampler{Type, Denoise}` in kernel params, film save/load carrying denoise/upsample config |
| `SRC-HOST-LIVE` | `<analysis-workspace>/ghidra_12.2_PUBLIC/examine/live-render-writeup-2026.11.03/HOW-LIVE-RENDERING-PROGRESSES.md` + `.../host_live_rework` notes | how the schedule knobs sit inside the live-update loop of a real host |
| `SRC-APPL-F11` | `the external observation archive (apple-ai-stack)/README.md` F11 + the devtalk link in it | `MTLFXTemporalDenoisedScaler` capability and the community quality reports |
| This machine | probe block in §3 | MetalFX availability *for denoising*, verified 2026-11-04 |

---

## 1. What teto ships today, before this decision

`./build.sh` auto-detects OIDN under `third_party/oidn` or a versioned
`third_party/oidn-*` release (preferring the newest), and reports either
`OIDN: <prefix>` or `OIDN: not found (bilateral fallback only)`. Without a
detected install the shipped post stack has exactly one working denoiser and a
pile of noise *reduction* by other means:

| Option | Where | Behaviour |
|---|---|---|
| OIDN (optional) | `src/core/denoise.cpp` | `RT` filter with optional albedo/normal feature guides (`+guides` in status), `fast/balanced/high`, `auto/cpu/metal`, and the F5 `guides = auto/on/off` A/B (`off` names `color-only`); auto-detected from `third_party/oidn-2.5.1.arm64.macos` in this tree |
| Bilateral fallback | `src/core/post.cpp` | 3×3 luminance-guided blur, sigma from `denoise_strength`; not guide-aware |
| Hot-pixel filter | `src/core/post.cpp` | 8-neighbour outlier clamp, not a denoiser |
| Clamp / adaptive sampling / progressive accumulation | `post.cpp`, `render.cpp`, `supervisor.cpp` | Noise *reduction* by other means, not a screen-space filter |
| NRC / photon map | `src/core/nrc.cpp`, caustic kernels | Reduces variance in specific light paths, not a beauty denoiser |

Guides already exist as AOVs — `normal`, `depth`, `material`, `albedo`,
`noise` (`include/tetopath/aov.h`) — and `design/37` D0 already shipped the
`guide_mask` request seam plus the two identity gates. Both display-stage
backends now consume them: à-trous uses all five as edge signals, and OIDN's
`RT` filter takes the albedo/normal pair, resolved per progressive publish by
`aov_per_publish`. The withdrawn attempt in §3 built its own filter and was
removed; it is not the path in the tree.

## 2. How the reference does it (`SRC-OCT-DEN`)

This is the anchor for every comparison below. Nine findings and one
synthesis, each with its source.

### 2.1 Two methods, method-owned knobs

`denoiserType` has exactly two values: `SPECTRAL_AI` (proprietary spectral AI
denoiser) and `OPEN_IMAGE_DENOISE`. They share nothing — the OIDN path owns
`FAST/BALANCED/HIGH` quality and the "prefilter auxiliary AOVs" toggle; the AI
path owns `denoiseVolume` and the model vocabulary
(`spectral_denoiser_strings.csv`). Teto implication: any method enum must keep
quality/device knobs owned by the method.

### 2.2 The AI method is a multi-scale kernel-predicting network

The CUDA inventory in `the reference kernel archive` (`spectral_dat_cuda_kernels.csv`) shows a
three-level input/output pyramid, 128/129-channel filters, `elu`/`softmax`
activation and normalisation, separate merge/upscale strategies, and a separate
volume head. The Metal side mirrors it: a per-device pipeline module with data/input/
**weight** textures and separate surface and volume models. The learned method
ships as its own module — the render kernel archive contains zero denoiser
kernels. Do not treat this as v1; treat it as the shape of a **v2** learned
method (`design/37` D5) with its own artifact, init, and failure contract.

### 2.3 The input contract is more important than the method

Registered denoiser inputs (`spectral_denoiser_aovs.csv`): **first
diffuse-bounce** albedo and normal, hit-distance z, internal roughness, diffuse/
reflection noise AOVs, and **per-lobe denoised outputs** (diffuse direct/indirect,
reflection direct/indirect, emission, remainder, volume) each registered as its
own `...Package`/`...Instance` pair. Teto's guides are primary-hit; the gap is
documented in `design/37` §4.2 and v1 uses guides as edge signals, not to
demodulate.

### 2.4 Scheduling is a first-class knob group

`oc_minDenoiserSamples` / `oc_maxDenoiserInterval` / `oc_denoiserOnce` /
`oc_denoiserOriginalBlend`, with `oc_denoiserOnce` applying only **outside the
interactive region** (`SRC-HOST-LIVE` §3c). The same knob shape reappears for
upsampling: *Upsample On Completion*, *Min Upsampler Samples*,
*Max Upsampler Interval* (`spectral_denoiser_upsampler_strings.csv`). A
progressive scheduler with min-samples + interval + endpoint-only mode is the
production pattern, and `design/37` §6 already adopts it.

### 2.5 The blend is a separate operation over weight buffers

A dedicated `DenoiseResultBlend` operation exists, and the compositor registers
`ChannelUndenoised1/2{X,Y,Z,Weight}` — **two** noisy inputs with independent
weights, plus `ChannelWeight`, work and filter channels
(`spectral_denoiser_compositor_channels.csv`). The model returns a result; the
compositor blends it. v1 copies the seam (weight buffer), not the multi-layer
UI.

### 2.6 Lifecycle is a state machine with sticky failure

`initialize(device, model type) → allocate → run → result → deinitialize`,
with named violations: "Trying to inititalize more than once", allocation
before successful init rejected, "received invalid denoiser result", a failed
device op sticky until "the render must be stopped and restarted"
(`spectral_denoiser_lifecycle_strings.csv`, `spectral_denoiser_function_map.csv`).

### 2.7 Device fallback is named, never silent

"Switching to the CPU denoiser, because the selected denoising devices do not
support the %s", "Problem encountered while attempting to create a Metal
denoiser… switching to the CPU version", device status vocabulary
`supportedForDenoising` / `usedForDenoising`, `denoiserResourceSize`
(`spectral_denoiser_device_strings.csv`). Teto's `disabled (<reason>)` /
`denoiser: final (cpu)` vocabulary in `design/37` §7 matches.

### 2.8 A classical multi-scale path lives in the same binary

A `wavelet_denoise()` symbol exists (`SRC-OCT-DEN` §11). The learned and the
classical methods coexist; a guided multi-scale v1 is not an invented
shortcut.

### 2.9 Upsampling and denoising are separate stages — and the reference does **not** use MetalFX as a denoiser

The film pipeline enumerates film up-sampling (`NoUpSampling/2×2/4×4`) and
AI/output up-sampling (`Upsampler Type: None/Linear/LegacyAIupsampler/DLSS/FSR/**MetalFX**`, source %, on-completion, min samples) **before** denoising
(`SRC-OCT-FILM` stages 6–7). Stage 7's denoiser is `OidnThread::uploadFilmBuffer`
— OIDN looping the film by channel offsets. `UpSampler{Type, Denoise}` rides
the film's kernel params, i.e. the upsample output can be a *denoise input*, but
`MetalFX` appears only in the **upsampler** type list. On the same Apple
hardware family, the reference ships its own spectral AI denoiser + bundled
OpenImageDenoise (the Host-side evidence shows OpenImageDenoise 1.4.3
embedded) and does not reach for `MTLFXTemporalDenoisedScaler` as a denoiser.
That is the single most decision-relevant fact in this page: the production
reference that *could* use MetalFX as a platform denoiser uses it as an
upsampler only.

(Note teto anyway mirrors this for F4: §4.0j's `DisplayUpsampler` uses
`MTLFXSpatialScaler` as an upsampler — the same role MetalFX plays in the
reference.)

### 2.10 What this means for the options below

A valid teto plan should look like the reference's shape even if it picks
nothing proprietary: a **method enum** (at least two families over its life),
**separate stages** for denoise and upsample, **schedule + blend + sticky
state** around whichever filter runs, and a **display-only** boundary. Any
option that requires teto to violate one of these gets an explicit reason or
does not ship.

---

## 3. The withdrawn attempt (record, not a decision)

What was built on 2026-11-04 and removed from the tree before commit, because
the plan outpaced the comparison (this page is the fix):

- `gpu.h`: `GpuDenoiseGuides/Params/Info/Result`, `gpu_denoiser_available`,
  `gpu_denoise_encode` (display-only seam off the F4 snapshot pattern).
- `device.mm`: one cached `MTLFXTemporalDenoisedScaler` + guide textures,
  rebuilt on extent change; `denoise_prepare`/`denoise_resolve` MSL bridge
  kernels (`DenoiseFrame`/`DenoiseResolveFrame` in the contract).
- `entries.json` + manifest expectations + a `denoise_metalfx_smoke` gate.
- Probe on this machine (2026-11-04, clean-room, no vendor code):

```
supportsDevice:          YES   (Apple M4, Apple9)
supportsMetal4FX:        YES
1:1 scaler at 64x36, 320x180, 1280x720: created
supportedInputContentMinScale: 1.000
supportedInputContentMaxScale: 3.000
encode with color+depth+motion+output, with and without albedo: Completed
```

What the attempt taught before it was deleted:

1. **The API shape works** — 1:1 denoise-only mode exists, validate-and-fail
   contracts are expressible, and the F4 snapshot owner pattern carries the
   output buffer. Appendix A keeps the worked-through header shape for a
   re-land.
2. **It is a temporal method wearing a spatial seam.** History reset rules
   (generation/camera cut), a provisional depth-Reversed mapping, and zero
   motion vectors for a static camera are *temporal* contracts that
   `design/37` explicitly excludes from its classical v1. Deciding between a
   temporal and a spatial method without a common measurement was exactly the
   gap that motivated the withdrawal.
3. **It is unmeasured against any baseline.** The devtalk thread in
   `SRC-APPL-F11` reports mixed quality (ghosting, soft reflections) for other
   integrators. No number from this attempt exists; nothing was claimed.

The withdrawal did not delete the MetalFX *upsampler* (F4, §4.0j) or the
`-framework MetalFX` link — those are shipped and unrelated to this page's
decision.

## 4. Options, compared against the reference

Each option is scored on: evidence on this machine, the reference analogue (if
the reference has one at all), and what it costs teto's contracts to adopt.

### 4.1 Platform frameworks

| Option | Reference analogue | Evidence | Trade-off for teto |
|---|---|---|---|
| **MetalFX `MTLFXTemporalDenoisedScaler`** | **None as a denoiser.** MetalFX appears in the reference's upsampler list only (§2.9). Closest spirit: the reference's temporal-ish AI method, but that is a proprietary module. | `verified` exists (macOS 26+, Apple9 = M3+); probe above; WWDC26 Redshift-at-1-spp demo (F11); community reports ghosting/blur at low spp (`unverified`, devtalk) | *Temporal* contract: history retention/reset, motion-vector lineage, reset discipline; conflicts with `design/37`'s v1 no-history rule; display device family floor (M3+) needs a documented gate; quality unmeasured in this repo |
| MetalFX `MTLFXSpatialScaler` | Reference's DLSS/FSR/MetalFX *upsampler* family (§2.9) | Already shipped for F4 upsampling | Not a denoiser; irrelevant here except as §2.9's precedent |
| MPS bilateral/gaussian | The reference does not route denoising through MPS | No guides, no variance — worse than the existing fallback it would replace | None; skip |
| Core Image `CINoiseReduction` | None | Photographic noise model, wrong signal for path tracing | Skip |
| MPS Graph | Closest spirit: the reference runs its AI on a GPU via graph machinery | Could host a small network | A model-project seam, not a denoiser seam; belongs to `design/43`, not this page |

### 4.2 Clean-room algorithms

| Option | Reference analogue | Evidence / effort | Trade-off for teto |
|---|---|---|---|
| **Guided à-trous / edge-avoiding wavelet** | **`wavelet_denoise()` symbol in libspectral itself** (§2.8); the reference carries a classical multi-scale path alongside its learned one | 2–4 d CPU + Metal (`design/37` §5 specifies kernel, weights, background rule) | Deterministic, guide-aware, no history → the honest baseline; also the measurement instrument for every other option |
| Guided joint bilateral | Related to OIDN's "prefilter auxiliary AOVs" stage, which the reference exposes as an option | <1 d to upgrade the existing fallback with guides + noise AOV | Weak at low spp; fine as a *pre-filter* stage, not the headline |
| SVGF (temporal + variance) | None — the reference's temporal behavior lives inside its proprietary module | 1–2 weeks; history, reprojection, disocclusion | Same temporal contract that makes MetalFX heavy; defer to a v2-style decision with its own gates |
| Non-local means | None | 2–4 d | Poor viewport latency; an offline comparison arm at best |
| BM3D | None | 2–4 d | Offline reference comparison only |
| Kernel-predicting CNN / U-Net | **The reference's `SPECTRAL_AI` method itself** — three-level pyramid, 128/129-channel filters, softmax-normalized weights (§2.2) | Weeks; own artifact, init, failure contract, licensing | This is **v2** (`design/37` D5), gated on a measured v1 ceiling; do not start before the classical baseline's numbers exist |

### 4.3 Third-party besides OIDN

| Option | Reference analogue | Verdict |
|---|---|---|
| NVIDIA OptiX AI denoiser | The reference's upsampler list includes **DLSS** the same way — an unavailable-on-Mac vendor method | Unavailable on macOS/Apple GPUs; listed only to complete the survey |
| AMD Radeon Image Filters | None | Not a dependable macOS dependency; heavyweight |
| OpenCV `fastNlMeansDenoising` / `bilateralFilter` / `guidedFilter` | None | Adds a dependency; CPU-bound; no advantage over an in-tree Metal filter |
| OIDN itself | **The reference's second method** (bundled 1.4.3 on the Host side) | Already integrated as the optional backend; its quality knobs stay OIDN-owned (`design/37` §8), not this page's |

### 4.4 What the comparison says

- The reference's own choices bracket the space: **a classical multi-scale
  filter** (`wavelet_denoise`) and **a proprietary multi-scale learned model**,
  plus **OIDN** as a third, swappable method — all behind the same schedule/blend/
  state machine, with the model as a separate module.
- The one platform-native denoiser on this machine (MetalFX temporal) is **not
  used as a denoiser by the reference on the same hardware family**, and it is
  the only option here whose contract (temporal history) teto's design rules
  currently forbid by default.
- Therefore: the strongest **default candidate** is the guided à-trous
  classical path, and the strongest **comparison candidate** is MetalFX —
  exactly the pairing the withdrawn attempt rushed past. The decision below
  turns that pairing into a measured plan instead of an assertion.

## 5. What any method must satisfy (shared contract, before any filter lands)

`design/37` D0 already shipped this; it is restated here because the withdrawn
attempt (§3) went straight to a filter without agreeing, in writing, which
rules any method would have to obey. That written agreement is what makes E3
fair.

1. **Schedule-created, not publish-triggered.** Modes `off | final |
   progressive`; minimum samples; maximum interval; endpoint-only semantics
   outside interactive regions (`§2.4`).
2. **Blended result, weight buffer seam.** `out = w·denoised + (1−w)·raw`,
   `w = 0` background (`§2.5`).
3. **Sticky, named state.** `disabled (<reason>)`, `backend`, `variance`,
   `ms`, bytes; a failed device op requires a render restart, not a retry
   (`§2.6`); failures named like §2.7.
4. **Guides requested, not assumed.** Internal `guide_mask` OR-ed in, AOV
   file plan untouched; exact variance preferred, local fallback labeled
   (`design/37` §4.3).
5. **Display-only, raw untouched, default off byte-identical.**
6. **Method-owned knobs.** A quality/device knob never changes meaning per
   method (`§2.1`).
7. **Filtered-stage separation.** A learned model is its own module/artifact with
   own lifecycle and memory report (`§2.2`); a platform denoiser is a display
   stage (`§2.9`), never fused into upsampling or the transport.

## 6. Evaluation plan (this is what "decide later" means)

Ordered; each step records numbers, not screenshots. Gates live in
`design/37` §9 and `22` §3; this plan only orders the arms.

| Step | What | Output |
|---|---|---|
| **E0** | Confirm the §5 contract surface is intact post-withdrawal (guide_mask seams, identity gates, status vocabulary) | checklist against `design/37` D0 exit — **confirmed 2026-11-04: the seam survived the withdrawal (OIDN/bilateral path unchanged, `method=atrous` added beside it, default `auto` byte-identical)** |
| **E1** | Implement the guided à-trous CPU oracle (D1 of `design/37`): transform, scales, guide weights, prefilter/firefly stages, blend; run `denoise_variance_reduction`, `denoise_reference_error`, `denoise_edge_preservation`, `denoise_blend` on the doc-22 scenes | the deterministic baseline's quality + cost numbers — **in progress 2026-11-04: filter core + `atrous_smoke` synthetic gates landed (`include/tetopath/atrous.h`, `src/core/atrous.cpp`, post routing); guides now reach the post call from the supervisor per publish (guide AOVs requested internally, retained for LM2 republish), and the doc-22 sweep is open. F5's channel table (`denoise_film.h`) and the `guides=auto/on/off` A/B switch landed 2026-11-04; the measured guided-vs-color-only numbers still belong to this sweep.** |
| **E2** | Re-land the MetalFX spike (Appendix A is the API design) **as a temporary branch**, behind the same §5 contract, exercising both a static camera (reset per generation) and a progressive publish scenario; measure the same gates at 1/4/16 spp + the temporal-stability metric | the platform method's quality + cost numbers, with fresh self-targets — **seam re-landed 2026-12-02 as an opt-in display-stage encoder (`gpu_denoise_encode`, `denoise_prepare`/`denoise_resolve`, cached scaler) with a synthetic smoke gate; host wiring landed 2026-12-04: the `Denoise` post layer accepts `method = metalfx`, the supervisor runs it on the raw film before the display stack (`gpu_denoise_host`; history resets per generation), and Operandi's Preview has an opt-in MetalFX checkbox (off by default). The 1/4/16 spp quality/cost sweep and temporal-stability metric are still open.** |
| **E3** | Compare: reference error at equal spp, edge metric, temporal delta-vs-raw, ms and bytes per publish; curve, not verdict | a recorded comparison artifact in CSV form + this page's §7 update |
| **E4** | Pick the default; the loser stays as a second (method-owned) family — the reference's two-method pattern (§2.1), no generic knobs | update this page, `37`, `TODO.md`, and the app settings doc |

E2 is deliberately *post-E1*: `design/37` §3 justifies that any learned-model
claim must first have a baseline to beat — and a method comparison is the
cheap version of the same rule.

## 7. Decision

**Deferred, deliberately.** Withdrawn ≠ rejected: the MetalFX spike is the E2
arm and nothing in §3 disqualifies it. The standing lean — for now — is that
the default answer is likely to be the classical guided wavelet family
(reference analogue exists; no history contract; deterministic; already phased
in `37`), with MetalFX as the second family decided by E3's numbers, mirroring
the reference's own two-method structure. What this page commits to today is
not the winner; it is the **contract (§5), the pairing (§4.4), and the
comparison plan (§6)**.

## 8. GUI: the opt-in switch that landed

Wired 2026-12-04, ahead of E3, because the maintainer wants the comparison
arm available first. The Preview Settings keep one master `Denoise` toggle
and add an opt-in `MetalFX Denoise` toggle (default **off**); turning it on
turns the master toggle on too. The packet then emits one `Denoise` post
layer with `method = "metalfx"`. On an unsupported device the supervisor
falls back to the regular post denoise and names it in its denoise status —
never silently. The raw film, AOVs and file output stay untouched.

Still deferred until E3: the method combo (à-trous/OIDN), per-method panels,
scheduling knobs in the UI, and choosing the default. This section records
the shape, not a promise that E3 is done:

```
Denoise
  [x] Enable
  [ ] MetalFX Denoise        (opt-in; macOS 26+, M3+; off by default)
  -- later, after E3 --
  Method:  ( ) Off   ( ) À-trous   ( ) MetalFX   ( ) OIDN (unavailable)
  ...
```

## 9. Non-goals for this slice

- Real motion vectors, reprojection, disocclusion masks, SVGF-style temporal
  filters (E2's *reset-on-cut* is the only temporal behavior on the table).
- Training or shipping a learned model (that is `37` D5).
- Per-lobe denoised outputs.
- Fusing denoise with upsampling (`§2.9`: separate stages; §4.0j already ships
  the upsampler independently).
- A second third-party runtime dependency.
- GUI/app wiring before the comparison artifact exists.
- Making denoise a kernel setting or restarting generation when only the
  display filter changes.
- Making any gate depend on denoise output.

---

## Appendix A — the withdrawn MetalFX seam design (kept for a re-land)

Everything below was designed and reviewed on 2026-11-04, then removed with
the withdrawal. It satisfies the §5 contract and can be re-landed as E2. The
doc conventions match `include/tetopath/gpu.h` at the time of writing.

> **As built (2026-12-02, gate pending).** The seam is in
> `include/tetopath/gpu.h` (`gpu_denoiser_available`, `gpu_denoise_encode`,
> `GpuDenoiseGuides/Params/Result`) with the cached scaler and textures in
> `src/gpu/device.mm`; the bridge entries are `denoise_prepare` /
> `denoise_resolve` at contract version 19. `GpuDenoiseResult` carries the
> owned `film` snapshot plus `method`, `temporal_history` and the named
> `fallback`, so the separate `GpuDenoiseInfo` below was not needed. The
> guide pointers are `void*` (`id<MTLBuffer>`) to match
> `GpuFilmSnapshot::buffer`, and optional guide textures are always bound
> (neutral data when absent) so the prepare kernel can gate reads by flags.
> The seam is not yet wired to a `viewport` verb, `--no-history` or a
> strength mask; `denoise-strength` is still undefined (open question 6).

### A.1 API shape

```cpp
struct GpuDenoiseGuides {
  void* normal;   // id<MTLBuffer>, w*h*3 float, unit normal (optional)
  void* albedo;   // id<MTLBuffer>, w*h*3 float, linear albedo (optional)
  void* depth;    // id<MTLBuffer>, w*h float, primary distance (optional)
  void* motion;   // id<MTLBuffer>, w*h*2 float, screen-space motion (optional)
};

struct GpuDenoiseParams {
  int method;            // 0 off, 1 metalfx
  bool reset_history;    // true on a generation/camera cut
  float pre_exposure;    // scales the input color before MetalFX
};

struct GpuDenoiseInfo {
  int requested;
  int method;            // effective
  bool temporal_history; // MetalFX keeps history between calls
  std::string fallback;  // named reason when requested != effective
};

bool gpu_denoiser_available(int method, std::string* why = nullptr);

bool gpu_denoise_encode(void* command_buffer, const GpuFilmSnapshot& film,
                        const GpuDenoiseGuides& guides,
                        const GpuDenoiseParams& params,
                        GpuDenoiseResult* out, std::string* err);
```

`GpuDenoiseResult::film` is a new float3 snapshot (stride 3) owned by the GPU
module, so the display tail consumes it exactly like a render snapshot. The
caller commits and waits; hosts read the buffer only after completion.

### A.2 Two shader entries as the bridge

MetalFX reads textures; the display tail consumes a packed float buffer. Two
small native MSL entries bridge that:

| Entry | Direction | Buffers / textures |
|---|---|---|
| `denoise_prepare` | film + guides → textures | `DenoiseFrame`, film (float3), optional normal/albedo/depth/motion buffers, `color_out` RGBA16F, `depth_out` R32F, `motion_out` RG32F, optional `albedo_out` RGBA16F |
| `denoise_resolve` | RGBA16F texture → float3 | `DenoiseResolveFrame`, denoised texture, `out` float buffer |

`denoise_prepare` owns the conventions:

- Color: linear RGB copied 1:1, alpha 1, scaled by `pre_exposure`.
- Depth: `1 / (1 + d)`, background `d = 0` → 0, with the scaler configured
  `depthReversed = YES`. Deliberately provisional; a real camera near/far
  mapping replaces it when motion vectors land.
- Motion: copied from the guide, else zero.
- Normal/albedo: copied when present, else neutral; the texture is bound to
  MetalFX only when the host supplied the guide.

`denoise_resolve` writes tightly packed float3, so `gpu_display_encode` and the
F4 snapshot tail are unchanged.

### A.3 Device resources

One cached `MTLFXTemporalDenoisedScaler` + private textures on the pipeline,
rebuilt only on an extent change:

```
color   RGBA16F   scaler.colorTextureUsage   | ShaderWrite
depth   R32F      scaler.depthTextureUsage   | ShaderWrite
motion  RG32F     scaler.motionTextureUsage  | ShaderWrite
albedo  RGBA16F   scaler.diffuseAlbedoTextureUsage | ShaderWrite
normal  RGBA16F   ShaderRead | ShaderWrite   (not bound to MetalFX)
output  RGBA16F   scaler.outputTextureUsage   (ShaderRead|Write|RT)
```

First-slice scaler properties: identity `worldToView`/`viewToClip`, zero
jitter, `motionVectorScale = 1`, `depthReversed = YES`,
`preExposure = params.pre_exposure`,
`shouldResetHistory = params.reset_history`.

### A.4 Semantics and failure (already aligned with §5)

- `method == 0` never allocates textures or dispatches; byte-identical
  display path.
- Unsupported OS/device → `gpu_denoiser_available` returns a stable reason;
  the supervisor keeps the host path and reports the named fallback.
- Scaler/texture creation failure is a named error, never a partial frame.
- History resets on a generation or camera cut. A static camera with zero
  motion is the supported first slice; orbiting **without** motion vectors is
  documented as unsupported rather than silently ghosting.
- Output is shared-storage float3 and survives the command buffer via the F4
  snapshot owner pattern.

### A.5 Gates (the withdrawn slice's list, kept for E2)

| Gate | What it proves |
|---|---|
| `denoise_metalfx_smoke` | availability on the device; named failure for unknown/off method; encode completes; output is finite; variance of synthetic speckle drops; reset-twice determinism; same-extent output |
| `shader_contract_smoke` | new entries, struct sizes, bindings, entry count |
| `shader_load_smoke` | manifest declares every contract entry; missing-metallib/manifest still fail loudly |
| `display_hook_smoke` | unchanged when denoise is off |
| `./build.sh --test` | full existing gate list |
