# Rendering-experience upgrades plan

**Sources:** `the external observation archive (10-rendering-experience.md)` (the 2026.11.03
examine set: `the reference kernel archive` carve, film writeup, live-render writeup),
`the external observation archive (06-progressive-pipeline.md)` (§3 queue, which this plan
inherits and reorders), the 2026.11 camera-prescription set
(`09-spectral-kit-examine.md`), and the current contract set
(`docs/design/21`, `23-progressive-publish`, `29-osl-gpu-compiler`,
`docs/TODO.md`).

**Rule:** structural observations only — teto implements the *behavior* of the
reference, never vendor code, bytes, or assets. Every upgrade below names its
observation, the current teto state, the work, and the gate. Nothing here
starts without its gate in `build.sh --test` shape.

---

## R1 — Frame presentation: tonemap paced by the film, not by the host

| | |
|---|---|
| Observed | Every post-sample device pass (tonemap, postFx, imager white-point picker) consumes `RenderFilmData`; the tonemap white point is recomputed **from film contents**; interactive tonemaps are interval-paced (`oc_maxTonemapInterval`) and run off the render thread. |
| Now (teto) | `post.h` tonemaps on the worker thread ("linear film → `apply_post_float`") each publish. **R1 item 1 landed 2026-11-03 with H2/OV6:** `display_film` consumes the device-resident snapshot in the shell command buffer (exposure/Linear/sRGB/ACES/dither/quantize) when there is no host post layer and the region is full-frame; other publishes keep `apply_post`. White point still does not adapt; exposure is a knob. |
| Work | 1. ~~Move tonemap to a `display_film`-style device pass reading the device-resident film, queued right after resolve.~~ **Landed** (`design/34` §4.0h). 2. Add the film-derived white-point/hot-pixel framing pass (statistics over the film, then tonemap) — **open**. 3. Pace repasses by a wall-clock interval instead of per-pass — **landed** on the publish gate (doc 23); the display pass rides that cadence. |
| Gate | `display_hook_smoke`: decomposed tonemap equals `apply_post` within 1 LSB (float vs double) at interval 0; the snapshot is bit-identical to the CPU result; GPU/host routing and the region/host-layer fallback are asserted. Cadence is covered by `supervisor_smoke`/`gpu_parity`. |
| Risk | Removing the worker memcpy path while keeping the IMGui thread's 8-bit upload — solved by the publish-boundary snapshot: the engine waits its resolve, the shell encodes into the same command buffer that samples the texture, and a headless caller converts from the shared snapshot. |

## R2 — Post stack completion: imager/post as film-consuming layers

| | |
|---|---|
| Observed | The post chain is a DAG of film-consuming layer nodes (49 named post/AOV layer families); **bloom/glare/vignette** scale with film size (`oc_scaleWithFilm`, `oc_spreadStart/End`); chromatic aberration is declared an **imager-layer effect, post-raster, not per-sample dispersion**. |
| Now (teto) | `post.h` denoise/hot-pixels/clamp/bloom/flare/glare/CA/vignette/exposure/tonemap/dither; the fixed chain has film-relative spreads and the completed spectral compensation. **P1 landed 2026-11-08:** teto's Post palette authors the existing six layers as document items and exports them; bloom/vignette were the gap (PF2 closes bloom). **PF0 landed 2026-11-08** (`design/64`): CA now runs after the energy family, with reserved Bloom/Glare slots; no-CA and CA-only scenes are byte-identical. **PF1 landed 2026-11-08:** CA amount is a normalized 0..1 corner-distance split and LensFlare uses `strength`/`minBrightness` with the gate measured post-exposure. **PF2 landed 2026-11-08:** `Bloom` arrives as a quarter-res mip pyramid with normalized power, the recorded spread pair, spectral tint, post-exposure gating, and film-size scaling. **PF3 landed 2026-11-08:** `Glare` adds `angle + 180°·k/N` streak rays with a fan width on the shared mip ladder, the same post-exposure gate, and a ray-count-independent `power / (levels · rays)` energy bound. **PF4 landed 2026-11-08:** `LensFlare` adds a single `extent` scalar, a capped bright-source list, extent-warped ghosts, a blade-shaped primary from the render camera's aperture, and a `Σ ghosts + primary ≤ strength × source` energy bound. **PF5 landed 2026-11-08:** `ChromaAberration` gains the observed `mask` texture pin (procedural mask sampled in screen UV) plus a uniform fallback channel; 1.0/white is bit-identical. **PF6 landed 2026-11-09:** the energy family and uniform-mask CA run as ten `post_*` entries on one chain buffer inside the OV6 `display_film` command buffer (320 B `DisplayFrame`, ordered bloom → flare → glare → CA), while denoise/hot pixels/clamp and linked CA masks keep the host path; the CPU chain stays the ≤ 1 LSB oracle and the no-pyramid path is byte-identical. **PF7 landed 2026-11-09:** the `scaleWithFilmSize` hue compensation is complete (`spectralShift` in log2 mip units, `log2(len/1000)` added while film-relative and mirrored in the device hue field), and `Vignette` joins the CA-adjacent slot on the host path with a 1/255 gain floor. **PF8 landed 2026-11-09:** the post chain completes on device — contract v14 adds `post_vignette` and the shared `PostBinding::Mask` Texture record, so Vignette and the CA procedural mask pin run beside bloom/flare/glare/CA on the one `display_film` chain buffer; only denoise/hot pixels/clamp stay host-only, and the CPU mirror stays within 1 LSB. **PC1 landed 2026-11-09:** `Blur` (separable Gaussian after `Clamp`, `sigma`/`maxRadius`, identity at 0) and `Sharpen` (unsharp mask after `Vignette`, `amount`/`sigma`/`threshold`, identity at 0) join the host path; `gpu_display_eligible` rejects both so the device chain is byte-identical when absent. **PC2 landed 2026-11-09:** `WhiteBalance` (manual white point, identity at (1,1,1)) and `Curve` (exposure/contrast/saturation/per-channel power, all defaults identity) follow `Sharpen` on the host path; the device eligibility gate rejects them too. **PC3 landed 2026-11-09:** `Lut` reads Resolve/Iridas `.cube` files (1D/3D, declared domain, red-fastest) after `Curve` with an `amount` blend and `amount = 0` as the identity; host-only, so the device chain stays byte-identical when absent. **PC4 landed 2026-12-08:** depth-aware `Fog` v1 (linear-light distance fog after `Lut`, consuming the display stage's depth guide, background unfogged, host-only). **PC5 landed 2026-12-08:** `sRGB709` (exact IEC curve), `Filmic` (Hable fit) and `AgX` (published transform) join the display enum; all host-only, with `gpu_display_eligible` refusing the device tail. Phase C resumed at PC4/PC5. |
| Work | Add `bloom` and `vignette` layer items with the film-relative radius semantics (spread as a fraction of frame size; disabling = fixed pixel radius, kept for A/B honesty). Keep CA in the imager layer position. Layer order stays the fixed recorded order — a missing item is a disabled layer (same contract as `build_post_settings`). **Landed:** bloom (PF2), vignette (PF7), the spatial filters blur/sharpen (PC1), the grading layers white balance/curve (PC2), and the `.cube` LUT (PC3); PC4 (fog), PC5 (display variants), PC6 (transport firefly clamp) and PC7 (fog height falloff) also landed; PC8 (2026-12-09) landed the rest of doc 14 §5's authoring surface (white balance auto + picker core, control-point RGB/hue curves); the residual work is the viewport picker app wiring. |
| Gate | `post_smoke` extension: bloom output scales identically at 2× frame size when film-relative (byte parity under a global exposure rescale), vignette never darkens below 1/255 at fall-off > 1.0. **Landed** with PF2/PF7 (`post_smoke` 2× spread/phase A/B and the vignette floor case). |
| Risk | Ordering vs denoise: bloom must stay post-tonemap? No — reference runs postFx after tonemap (stage 9 follows 8). Match that order and record it in design 05. |

**Deep-dive addendum (2026-11-08):** `design/63-spectral-postfx-lens-ca.md` pins
the decomp-verified postfx chain (accumulate → bloom per-mip → lens flare →
glare per-mip → chromatic aberration → media/tonemap), the 5-pass bloom kernel
split (prepare/blur-bloom/blur-glare/accumulate/finish — bloom and glare are
separate intermediates combined at finish), and the knob formulas
(`0.6·√2/len → 614.4·√2/len` radius span, `log2(len)` spectral-shift
compensation, min-brightness evaluated post-exposure). Note: the decomp puts CA
*after* the energy layers in the device chain (this row's earlier note is kept
as-written for honesty in the record — design 63 §5 G1 supersedes the ordering).

## R3 — Convergence UX: adaptive gate, noise AOV, paced denoise, resume

**Landed 2026-11-03 (items 1–4).** The adaptive counter gate is
device-resident: `kernels.metal` accumulates `(sum L, sum L^2, count,
converged)` in `adaptive_state`, evaluates the stop in-kernel, and the host
reads it only at publish boundaries (`gpu_parity` count-map parity). The denoise
probe scheduler is live:
`SupervisorConfig.denoise_min_samples`, `denoise_max_interval`, and
`denoise_once` gate the layer at the publish boundary, with the terminal
publish always denoising (`denoise_pacing_smoke`, 32 checks). The
`min_display_samples` cadence floor is now on both `PublishGate` and the
progressive transport: intermediate publishes/resolves wait until the film
reaches the floor, while the first and last frames always land
(`supervisor_smoke` gate rows; `gpu_parity` 1,003 checks; `progressive_quality`
48 rows). The noise-estimate AOV is a sixth pass: the per-pixel relative
standard error of mean luminance, host-resolved from the existing adaptive
state with no kernel/layout change (`aov_smoke`; `gpu_parity` exact-zero and
active parity rows).

| | |
|---|---|
| Observed | Adaptive sampling is a per-pixel estimator with progressive knobs (`FinishedSpp`/`SamplesToDo`, noise estimate, pixel-group, adaptive strength/min samples); denoise is a **mid-render, interval-scheduled probe** (`oc_minDenoiserSamples`, `oc_maxDenoiserInterval`, `oc_denoiserOnce` applies outside the interactive region); min display samples caps cheap display updates. |
| Now (teto) | All four R3 items landed 2026-11-03: device-resident adaptive counter, noise-estimate AOV, paced denoise, and the display floor. |
| Work | (Inherited from external observation 06 §3, now with direct evidence.) 1. Device-resident adaptive counter gate. 2. Noise-estimate AOV as a diagnosable pass. 3. Denoise probe scheduler: `min_denoise_samples` + `denoise_interval_ms` + region-aware "once" flag in the supervisor loop. 4. `min_display_samples` cadence floor on the publish gate. |
| Gate | `progressive_quality` stays green; `denoise_toggle_smoke` gains an "interval 0 == current behavior" row; adaptive count-map parity stays exact in `gpu_parity`. |
| Risk | OIDN cost per probe at 1080p — measure before committing the default interval; default the feature off like denoise itself. |

## R4 — Live-edit classification: cheap pin writes vs restart

**Landed 2026-11-03 (post-layer pin half; app adapter).** The Options dialog
and the toolbar's Denoise toggle now route the non-restarting class through
`set_scene` instead of `restart_requested`: samples (landed 2026-11-03),
exposure/EV, the denoise layer (enable, blend, quality, device). The adapter
covers those edits from the retained film (LM2 post republish,
`restart_scope=post`, no generation), and a covered request that lands
*while a generation integrates* is no longer dropped — it arms one boundary
re-apply that the next `render()` consumes once the film is idle, carrying
the request's own preview flag and samples override so a preview→final
switch re-targets the right budget. A generation that does start clears the
pending edit (its scene already carries the current post and budget). So a
mid-flight exposure edit lands on the terminal frame without a film reset
(`pathtracer_smoke` R4 row: mid-flight edit, `post`/`keep`/generation
unchanged, byte parity against a fresh render at the new exposure).
tetopath's classifier names the pin set: `is_post_channel` (live.cpp) is the
cheap class; the co-edit rows in `live_smoke` pin that a cheap edit never
downgrades a plan change.

**Deferred honestly:** GI clamp (`giClamp`/`giClampValue`) and material
scalar-uniform-with-graph-unchanged stay in the restart class ("clamp-only
if measured" — design/59 §4.1) until a continuation-parity measurement
exists for accumulating a film across a transport-input change; the live_smoke
row pins that `giClamp` still classifies full. Filter radius does not exist
in teto's kernel options catalog.

| | |
|---|---|
| Observed | One publish point classifies edits: **cheap** = in-place kernel-pin write (`SetNonRestartingIntKernelPin`), accumulated film survives; **expensive** = restart. Clay/subsample proxies bypass the node graph as fast engine switches. |
| Now (teto) | Live path (doc 09, LM0–LM4) restarts by fingerprint class; no "cheap kernel-pin" class yet; camera uses the preview budget. |
| Work | Extend the live-update policy table with a `non_restarting` class: values that only feed kernel params (exposure/EV, display transform, denoise blend, filter radius, GI clamp, material scalar uniforms where the graph is unchanged) update the plan block in place and keep the film; names recorded in `live.h` fingerprint mask. |
| Gate | `live_smoke` new rows: exposure-only edit preserves `generation == 0` film accumulators; material graph edit still restarts. |
| Risk | Any incorrectly-classified cheap edit silently invalidates parity — the fingerprint unit test pins each class. |

## R5 — Region re-renders with wipe/staleness arbitration

**Landed 2026-11-03 (display/token half).** `RenderRegion` and the
wipe/work/blend triple are on `SupervisorConfig`/`SupervisorStatus`/
`RenderStats`; `RenderSupervisor::deliver_display` drops a superseded result by
name (`wipe count outdated`, `work id outdated`, `blend key outdated`) and
`republish_post` validates the caller's tokens before display work. A requested
region is blended over the previous display with a publish-time feather; the
transport still renders the full frame. The transport-side subrect (region
offset/size over the device film) is deferred to LM8 because it moves the
`Frame` layout, `kernels.metal`, `device.mm`, `shader_contract.h`, and
`entries.json` together. Gate: `region_smoke` (41 checks) plus the R5 rows in
`supervisor_smoke` (144 checks).

| | |
|---|---|
| Observed | Interactive region is first-class: film region pins with feather (`Region{}` + `FeatherSizeSqu/Exp`); re-rendered regions bump **wipe counts + blend keys**; results with outdated counts/keys are dropped ("discarding outdated interactive region render result", "skipping … wipe count or blend key is outdated"). |
| Now (teto) | Display/token half landed 2026-11-03; transport subrect still renders the full frame (LM8). |
| Work | 1. Adopt the three tokens in `RenderControl`/`RenderSupervisor`: `generation` (wipe count), `work` (engagement id), `blend_key` (display ordering). 2. Region-scoped `Frame` offset/size over the same full-frame device film; feather is a publish-time blend weight, not a kernel complexity. 3. Two named staleness guards at publish: drop outcomes whose (wc, bk) are outdated. |
| Gate | `region_smoke`: stale result dropped by name; full-frame parity unchanged when region covers the frame; supervisor tokens exercised in `supervisor_smoke`. |
| Risk | None of this changes the kernel — it is supervisor/bookkeeping work; the film stays device-resident (already true after LM work). |

## R6 — Lens & imager surface: camera-side ray effects as data

| | |
|---|---|
| Observed | Camera rays sample direction on the **film plane** and are warped by projection + distortion, offset on the aperture disc (polygonal/notched/custom blades), re-converged to the focal plane; aberration family is pure ray-space arithmetic (spherical/coma/astigmatism/field curvature/distortion/optical vignette/central obstruction/diopter split-focus); CA is post-raster on the imager. Plugin mirrors host channels onto the camera item and appends by era (append-only versioning). |
| Now (teto) | Thin lens with `focus_dist`/`fstop`; aperture shape (aspect/blades/rotation/roundedness) landed; **radial `lensDistortion` landed 2026-11-05** (design 25 §6b, `Frame` 432 → 448 B); **near/far clip landed 2026-11-05** (design 25 §6c, contract v9 reuses `Frame.camera3.y/z`, layout stays 448 B); **optical vignette landed 2026-11-05** (design 25 §6d, contract v10 adds `Frame.camera4`, `Frame` 448 → 464 B); **Seidel aberration set landed 2026-11-05** (design 25 §6e, contract v11 adds `Frame.camera5`, `Frame` 464 → 480 B); **aperture edge + central obstruction landed 2026-11-08** (design 25 §6f, contract v12 appends `Frame.lens2`, `Frame` 480 → 496 B); **C1 host focus pick, render-camera frame selection/all, and horizontal-FOV field landed 2026-11-08** (design 25 §4); **realistic Petzval lens landed 2026-12-11** (design 25 §6g, contract v22 appends `Frame.lens_surf[10]`/`lens_meta*`, `Frame` 496 → 704 B). Still absent: notched/custom aperture, split-focus diopter, and the fisheye/cubemap projection families. |
| Work | Extend `Frame`/camera plan with the aperture-shape family (polygon sides/rotation/roundedness, notch), radial distortion, near/far clip, and the two-aperture optical-vignette clip — the exact arithmetic shape recorded in external observation 10/09. The Seidel set is landed behind one master flag; central obstruction, notched/custom aperture, and the split-focus diopter remain (the diopter needs modified focal sampling). |
| Gate | `camera_smoke` ray-trace pins: film-plane sample == generated `dir` for the reference pose; distortion monotonic; clip test cuts rays; parity harness adds a bokeh-shape case. |
| Risk | Kernel `Frame` layout growth bumps the contract — `shader_contract` static asserts together with `kernels.metal`. |

## R7 — Film checkpoint + resume-after-done

| | |
|---|---|
| Observed | Film is checkpointed to render state (restart-from-partial-film: sub-sample mode, tiles, finished-sample counters, buffer). Plugin exposes continue/pause/stop; sample/second progressive saves exist but are data-driven (honest gap). |
| Now (teto) | `FilmState` lives device-side; `continue_film=false` default; "increase spp and continue" deferred in doc 23 §6. No checkpoint file. |
| Work | 1. Resume-after-done (external observation 06 item 5) — keep device film on finish, "increase spp" continues the same stream (`sample_offset` seam already proposed). 2. Optional checkpoint: serialize counters + film to `/~/`-cache on explicit save only; never implicit — progressive *automatic* saves stay rejected (external observation 07 §5). |
| Gate | `supervisor_smoke` resume rows; checkpoint round-trip preserves bit-exact continuation (two-partition render == one-partition render). |
| Risk | Sector/local-device film persistence — gate behind MetalFX-free explicit action only. |

## R8 — Shader-program runtime: finish the "only then compiles" contract

| | |
|---|---|
| Observed | Every vendor program is a **precompiled** MTLB/air-bundle blob dispatching by stable name/hash through function tables; specialization is per-signature (`_getCellularF_vf3_u1_i1_`), with `force_indirect_function_call_support` texture evaluator waves. No render-loop compilation anywhere. |
| Now (teto, landed 2026-11-03) | Source generators for both inputs (`osl_sdf_<hash>`, `tp_surface_<hash>`); in-process `newLibraryWithSource:` + `MTLLinkedFunctions` compile/self-link/dispatch probe + oracle parity gate (`shader_gpu_smoke`, 2,579 checks) landed today; `Material.shader` reserved, always −1. |
| Next | 1. **M2-O1**: transport-linked dispatch — `MTLVisibleFunctionTable` built per program set from the probe's linking pattern; `Material.shader.x = program index` consumed at hits for monochrome slot passthrough (albedo/roughness/emission), legacy flat materials untouched. 2. `\~/Library` artifact cache keyed by content hash + MSL language version + runtime-library version (design 29 §7), with corrupt-entry recompile. 3. O1 runtime core (`noise`/`snoise`/`cellnoise`, `transform`) to unlock parity with the Mandelbulb target. |
| Gate | `material_smoke` with one graphed material renders through the linked program vs CPU oracle difference ≤ tolerance; `shader_cache_smoke` (new) invalidates on toolchain version. |
| Risk | Divergence at hits with divergent program sets — the bench-lab evidence says measure before replacing the fused default (doc 29 §5.4). |

## R9 — Deferred, do not chase (recorded as non-upgrades)

| Item | Reason |
|---|---|
| Progressive *automatic* save | The reference's `CheckForProgressiveSave` has no statically resolvable caller; external observation 07's finding stands (dormant/unreachable in the vendor build). Explicit saves are already in teto. |
| Network-render film works | No host loop for teto; the token model from R5 makes this a later protocol exercise, not an experience upgrade. |
| Deep / cryptomatte film slots | AOV surface (obs 02 §3) already records pass vocabulary; deep EXR needs its own file contract first. |
| Thin-film material coating | The shader-side kernel is unfound in the carve; no clean evidence to copy behavior from (film writeup §5). |
| MetalFX upsampling | **Landed as F4 (2026-11-04, `design/34` §4.0j):** `DisplayUpsampler ∈ {none, linear, metalfx}` behind the R1 display pass with `display_resolution`, `upsample_on_completion`, and `min_upsampler_samples`. Deferred remainder: automatic per-device selection and temporal/motion-vector upscalers. |
| Seidel-imager mimicry set beyond R6's flag | Ray-space arithmetic confirmed but the full block (8+ params) is big; ship behind the flag and measure bokeh quality first. |

---

## Order of execution

1. **R4 cheap-edit classification** (small, unlocks R5/R3 cadence concepts).
2. **R5 tokens + region** (supervisor work; unblocks every later live feature).
3. **R3 convergence UX** (adaptive gate + denoise scheduler; biggest player-visible win).
4. **R1 display pass** + **R2 post layers** (player-visible finishing pass, same publish boundary).
5. **R6 lens surface** (kernel contract growth, gates versioned).
6. **R7 checkpoint/resume** (explicit action only).
7. **R8** continues under the existing O1/M2 queue (docs/TODO §Compiler) — it is already in flight and not reordered by this plan.

Cross-cutting: every item keeps the honesty contract — a knob that does nothing
is a plan error, never a silent skip. Bench against the existing 640×360/16 spp
harness before and after each kernel-touching item.
