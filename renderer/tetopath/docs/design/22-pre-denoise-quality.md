# 22 — Pre-denoise image quality and progressive refinement (Phase 7)

**Status:** proposed 2026-10-28. Design only; no renderer or post code changes.
The Phase 7 denoise freeze below was lifted 2026-11-02 by I4; see
`37-denoise-algorithm.md` and `32-integration-todo.md` §6. The raw-film gates
here still stand, and no gate may depend on denoise.
**Sources:** `03-kernelplan.md` §6–§7 (sampling and parity contract),
`06-aov-pass-plan.md` (raw pass boundary), `07-parity-roadmap.md` (gate
method), `08-adaptive-sampling.md` (variance gate), `09-live-pass.md`
(progressive publish), `10-supervisor.md` (display handoff),
`14-quality-roadmap.md` Phase D (sampling knobs), `../architecture/04-post-lens.md`
(the denoise boundary), `include/tetopath/render.h`,
`include/tetopath/gpu.h`, `src/core/render.cpp`, `src/gpu/kernels.metal`.

**Decision:** image quality is defined on the **raw linear transport film,
before post**. Post and denoise are a toggleable pass-through placeholder for
now; **denoise is explicitly out of scope** until a separate design lands.
No quality gate in this repo may depend on smoothing, a denoiser, or a display
transform. A future denoiser is an accelerator that must be measured against
this baseline, never the definition of “finished.”

This page is the contract the sampling, adaptive, and live-preview work is
measured against. It is deliberately about **evidence**, not a new renderer
feature list.

## 1. What “high quality before denoise” means

A raw frame is high quality when all of the following hold:

| Property | What it rules out | Gate |
|---|---|---|
| **Unbiased** | a filter, clamp, or adaptive rule that converges to the wrong image | mean signed error vs independent reference |
| **Convergent** | a render that gets prettier but stops improving | error curve slope and checkpoint envelope |
| **Stable** | flicker, pass-to-pass oscillation, fireflies that never settle | temporal delta and tail metrics |
| **Spatially honest** | blur masquerading as convergence | p99 / edge-vs-flat error, no smoothing stage |
| **Finite** | NaN/Inf, negative radiance, clipped HDR | non-finite and range checks |
| **Reproducible** | seed- or schedule-dependent results | same seed ⇒ identical; independent seed ⇒ similar error |
| **Efficient** | “quality” that costs minutes per pixel | error at equal time, samples-to-target |

“Before denoise” is not a temporary limitation. It is the baseline contract:
if the raw image is not converging, a denoiser would only hide the problem.

**Ceiling vs noise floor.** Transport correctness sets the ceiling: lights,
materials, camera, geometry, and AOVs (the feature phases in
`14-quality-roadmap.md`). Sampling sets the noise floor. This page governs the
noise floor only; a perfect sampler cannot fix a missing light model, and a
high-spp render of the wrong BRDF is still wrong. Both are required, and they
are gated separately.

## 2. Measurement point: the accumulation boundary

Quality is measured at exactly one place:

```
scene → transport (CPU / Metal) → raw linear film (float RGB)
      → [measurement here]
      → post placeholder (identity when disabled)
      → display / file
```

Rules:

1. **No post in the measurement path.** `apply_post*` is not called; AOVs stay
   raw (`06-aov-pass-plan.md`).
2. **No display transform.** sRGB/ACES/TGA are presentation, not quality.
3. **No AOV resolve in the beauty metric.** Beauty is the transport film;
   normal/depth/albedo are separate gates.
4. **No denoise.** The existing bilateral `Denoise` layer is frozen and
   excluded from every gate in this page.
5. **The same rule applies to CPU and GPU.** The CPU reference is the oracle
   for parity; the GPU is the performance target. Quality curves are collected
   per backend and compared only where the parity contract allows.

The current supervisor always calls `apply_post` to produce display bytes
(`src/core/supervisor.cpp`). That is a **view** step. The quality harness calls
`gpu_render` / `render_core` directly and never goes through the supervisor's
display path. A future post toggle is described in §7; it is a placeholder,
not part of this slice.

The progressive transport also has a display cadence
(`publish_interval_ms`, `23-progressive-publish.md`). The quality harness keeps
it at `0`, so every checkpoint is a completed batch and the callback sample
counts stay exact. The app's 30 ms cadence changes *when* a frame reaches the
display, never what the transport accumulates; it must not enter a quality
curve.

## 3. The progressive-refinement test

### 3.1 Why “compare pass N to pass N×4” is not enough

The existing `gpu_parity` progressive check proves **determinism**: progressive
accumulation equals the one-shot dispatch at the same `spp`
(`03-kernelplan.md` §7). That is necessary but not a quality test. It cannot
tell whether the image is approaching the correct answer, because both sides
share the same samples and the same possible bias.

The quality test needs an **independent reference**:

```
pred(N)  = render at N samples, stream A
reference = render at N_ref samples, stream B (disjoint samples)
error(N) = distance(pred(N), reference)
```

If stream B is the same stream as A, `pred(N)` is a literal prefix of the
reference and the measured error is optimistically small. A bug that repeats
samples would look perfectly converged. The test must avoid that trap.

### 3.2 Required transport seam: sample offset

Add one test-only-but-public option:

```cpp
// include/tetopath/render.h
struct RenderOptions {
  // ...
  unsigned long long sample_offset = 0;  // disjoint streams for quality A/B
};
```

The seed becomes:

```cpp
ulong si_global = ulong(pass_index) * ulong(spp_per_pass) + ulong(si);
ulong index = sample_offset + si_global;
ulong seed = y * 73856093 ^ x * 19349663 ^ (index * 83492791 + 1);
```

MSL mirrors the same expression; `Frame` carries the offset. `sample_offset = 0`
must reproduce every existing image bit-for-bit (parity gate). The reference
uses a fixed salt (for example `1ull << 40`), the second seed sweep uses
another. The value is never authored in a scene and never changes the default.

This is a deliberate contract change:

- update both `Frame` definitions and the `static_assert` pair;
- update `docs/design/03-kernelplan.md` §3 and its size table so the MSL
  asserts and the documented sizes stay identical;
- gate it with “offset 0 is byte-identical” before any quality number is
  accepted.

If adding a `Frame` field is deferred, the fallback is to keep the test to
**split-half consistency only** (two independent renders cannot be obtained
without the offset, so this fallback is weaker and must be documented as
such). The offset is the preferred design.

### 3.3 Checkpoints

| Checkpoint `N` | Purpose |
|---:|---|
| 4 | first visible accumulation; catches gross variance bugs |
| 16 | interactive preview quality |
| 64 | default preview / quick final |
| 256 | near-final raw quality |

GPU progressive dispatch batches four samples per pass, so checkpoints are
multiples of 4. The progress callback copies the linear image at each callback
(`GpuProgressFn` already provides it); the test keeps the copies. CPU
checkpoints rerender from scratch at `N = 4, 16, 64, 256`; because the sample
stream is a deterministic prefix, this is the same prefix the GPU accumulates.
The reference is rendered once at `N_ref`:

- **CI:** 1024 spp at 96×72 or 128×96.
- **Nightly/manual:** 4096 spp at 192×144, recorded as a CSV artifact, not a
  committed image.

The reference is always rendered through the same transport, with the same
scene and AOVs, and a disjoint `sample_offset`. It is not a hand-authored
ground truth.

### 3.4 Metrics

For linear RGB values `p` (prediction) and `r` (reference), over all pixels and
channels:

| Metric | Definition | Use |
|---|---|---|
| `rmse` | `sqrt(mean((p-r)^2))` | headline convergence |
| `rel_rmse` | `rmse / (mean(r) + 1e-6)` | scene-independent comparison |
| `mean_bias` | `mean(p-r)` per channel | unbiasedness |
| `p99_rel` | 99th percentile of `|p-r| / max(r, 0.01)`, capped at 10 | tail/firefly behavior |
| `firefly_frac` | fraction of pixels with `max(p) > k * local median` | unstable outliers |
| `temporal` | `mean|I_N - I_{N/4}| / mean(I_N)` | pass-to-pass stability |
| `nonfinite` | count of non-finite values | hard failure |

Thresholds are **provisional** until Q1 records the first curves, then ratchet
(only tighten; loosening needs a decision row):

| Gate | Provisional rule |
|---|---|
| monotone envelope | `rel_rmse(N_{k+1}) <= rel_rmse(N_k) * 1.05` on sorted checkpoints |
| convergence slope | log–log fit over `N` in `[4, 256]` has slope in `[-0.75, -0.30]`; ideal `-0.5` |
| end-to-end | `rel_rmse(4N) <= 0.65 * rel_rmse(N)` for `N >= 16`; ideal `0.5` |
| bias | `|mean_bias| <= 0.02 * mean(r)` per channel |
| tail | `p99_rel(4N) <= p99_rel(N) * 1.05` and `firefly_frac` non-increasing |
| finite | `nonfinite == 0`; no negative radiance |
| seed sweep | two independent salts differ in `rel_rmse` by no more than 25% |
| reference floor | final checkpoint error must be at least 3× the estimated reference noise; otherwise increase `N_ref` |

The 25% seed tolerance and the 5% envelope slack are there because the
reference itself has noise. They are not licenses to regress; the Q1 baseline
will set tighter absolute budgets per scene.

The 4→16 step is outside the adjacent 4N envelope: 4 spp is the gross-variance
checkpoint, and at that budget the error is dominated by the reference floor and
sparse outliers rather than by the transport's convergence rate. The measured
envelope therefore starts at 16→64. The log–log slope still includes the 4-spp
point, so a gross low-budget regression is not hidden. Q1 records whether the
reference budget is high enough to bring 4→16 back inside the envelope.

The fixed-spp curves disable the adaptive gate on the shared builders. The demo
builder opts into adaptive sampling for the app showcase; leaving it on would
make the checkpoint and the 1024-spp reference stop at nearly the same sample
count, so the measured curve would be the difference between two early-stopped
images. Adaptive has its own gate (§3.6).

### 3.5 Scenes

Use small, deterministic scenes that isolate one failure mode each:

| Scene | Covers | Why it is in the gate |
|---|---|---|
| analytic demo (sphere + plane + sun) | primary rays, shadows, sky | fastest curve; catches gross sampling errors |
| cube / BVH + checker | mesh intersection, UVs, texture eval | geometry-path convergence and edge behavior |
| material showcase (metal / glass / coat) | BSDF tails, transmission, fireflies | the noisiest real path; drives the tail budget |

The quality harness reuses the same scene builders as `gpu_parity` through a
shared `tests/quality_scenes.h`; it must not invent a second scene dialect.

### 3.6 Adaptive sampling has a separate gate

Fixed-spp convergence and adaptive stopping answer different questions:

- Fixed: does the estimator converge at the expected rate?
- Adaptive: does stopping early preserve the converged image without bias?

For adaptive, compare at **equal actual sample count** and at **equal error**:

| Gate | Rule |
|---|---|
| count map | CPU and GPU choose exactly the same pixels (existing rule) |
| budget | `samples <= fixed_budget` and some pixels stop early |
| no quality loss | `rel_rmse(adaptive) <= 1.05 * rel_rmse(fixed at same total samples)` |
| efficiency | adaptive reaches the fixed final error with materially fewer samples (recorded, then ratcheted) |
| no false stop | pixels that stop early are not systematically darker/brighter than the reference (bias check on stopped pixels) |

### 3.7 Report format

The harness prints one CSV row per `(scene, backend, checkpoint, salt)` and a
human summary:

```
scene,backend,salt,spp,rel_rmse,p99_rel,mean_bias,temporal,firefly_frac,nonfinite
demo,gpu,0,4,...,...,...,...,...,0
...
```

CSV is the artifact; images are not committed. A failing row names the scene,
checkpoint, metric, actual value, and limit. The same rows are what a future
denoiser comparison must beat.

## 4. Sampling quality: what to improve, in order

The baseline is one xoroshiro stream per pixel, a box-filter pixel jitter, and
fixed one-sample accumulation. The quality levers below are **candidates**,
not commitments. Each lands only with a before/after curve at equal samples and
equal time.

| Lever | Effect | Risk | Decision gate |
|---|---|---|---|
| Per-pass decorrelation | removes correlation between passes | none if stream is already good | seed sweep |
| Stratified/low-discrepancy pixel samples (scrambled Sobol/Halton over `spp`) | faster error slope, less clumping | implementation + parity cost | slope and `4N` rule must improve |
| Pixel reconstruction filter (tent/Gaussian) | softer, lower-variance edges | changes the image definition; needs its own scope | A/B against unfiltered reference |
| Russian roulette / depth termination | more paths per second | variance if the survival rule is bad | error at equal time, bias |
| Firefly clamp (kernel knob, default off; landed PC6) | fewer extreme outliers | biases energy; can hide transport bugs | tail + bias; never default-on without measurement |
| NEE/MIS (with the light phase) | large variance reduction | new transport contract | separate architecture page + parity |

“High quality” therefore means **actual convergence**, not a post filter. A
denoiser may later make 16 spp look like 256 spp; it may not make a 16 spp
frame pass a 256 spp quality gate.

## 5. Adaptive sampling quality design

The current gate uses a luminance relative standard error and a minimum sample
count (`08-adaptive-sampling.md`). Keep the shape and strengthen the evidence:

1. **Estimator:** retain sum / sum-of-squares but apply the Bessel correction
   (`n-1`) before taking the standard error; document the estimator in 08.
2. **Stop rule:** `s / sqrt(n) <= target_rel * mean_luminance`, with
   `n >= min_samples`, exactly the same on CPU and GPU.
3. **Target is an error budget, not a speed knob:** expose it as a kernel
   setting only if the quality gate can name the resulting error; otherwise
   keep the current threshold internal.
4. **Guard against false convergence:** clamp the variance estimate with a
   small floor and require the minimum sample count; a single lucky bright
   sample must not stop a pixel.
5. **Report:** per-pixel counts plus a host-side estimate of the fraction of
   pixels still above target. Do not show a denoised preview as proof of
   convergence.

Adaptive is accepted only if it is **not worse** than fixed at the same total
samples and demonstrably better at equal error. That is the whole point of the
gate.

## 6. App behavior before denoise

The app should present the raw image honestly:

- **Live view:** publish the raw accumulation at the supervisor's wall-clock
  cadence (30 ms; `23-progressive-publish.md`). The display transform is a view
  concern, not a quality claim, and the transport itself is unchanged.
- **Status:** sample count, elapsed time, and (once adaptive exists) the
  fraction of pixels above target. No “denoised” label, because none exists.
- **Final output:** raw linear EXR for quality review; TGA only as a
  display-referred convenience (`11-cli-output.md`).
- **Restart:** a live restart resets accumulation; it must not preserve a
  partially denoised or post-processed frame as if it were raw.
- **Post toggle:** a single, explicit placeholder toggle. When off, the
  transport frame is passed through unchanged; when on, the existing fixed
  stack may run. It is not a quality control and is not required for Phase 7.

No UI for denoise is added in this phase.

## 7. Post and denoise placeholder

This page freezes the boundary, not the implementation.

> **Update 2026-11-02:** the freeze below was lifted for the optional OIDN
> backend. `PostSettings` and the `Denoise` item are now live behind an opt-in
> app toggle; the default-off path is still a byte-identical early return, and
> every gate in this page still measures the raw film.

- `PostSettings` and the scene `Denoise` item remain parseable so old scenes do
  not break, but they are **frozen**: no new layers, no denoiser work, no
  scheduler, no dependency.
- A future `post_enabled` toggle is the only planned API change. Its contract:
  - `false` ⇒ a direct early return of the linear input (byte-identical: no
    exposure, display, or dither), not a stack with every layer disabled;
  - `true` ⇒ today’s fixed stack, unchanged;
  - the quality harness never enables it.
- A future denoiser consumes **raw film + raw AOVs**, runs after accumulation,
  and is scheduled by the supervisor. It must be evaluated with the same
  independent-reference methodology in §3, showing that it moves the image
  toward the reference rather than merely reducing variance.
- Denoise is **not** part of the Phase 7 exit criteria. The user’s later design
  owns it.

The observed pass/post split (`the external observation archive (02-render-passes.md)`) supports
this boundary: passes are raw data, the imager is a separate stack. tetopath
keeps that split and adds no hidden smoothing before it.

That future design now exists: `37-denoise-algorithm.md` proposes a
display-only guided à-trous denoiser and keeps this page's raw-film gates
untouched. This page still owns the quality contract; doc 37 owns the filter.

## 8. Phases

### Q0 — Harness and measurement seam

**State:** landed 2026-10-28. The harness runs in ~5 s at 96×72 and prints a
curve for all three scenes; `progressive_quality` passes.

- [x] Add `RenderOptions.sample_offset` + `Frame` field; mirror in MSL/CPU;
      update both `static_assert`s and `03-kernelplan.md` §3 (fix the 240/256
      drift while there).
- [x] Assert `sample_offset == 0` is byte-identical to today.
- [x] Add `tests/progressive_quality.cpp`: checkpoint capture through
      `GpuProgressFn`, CPU prefix renders, metrics, CSV output.
- [x] Add `tests/quality_scenes.h` and reuse the existing scene builders. The
      fixed-spp harness disables the adaptive gate on the shared builders; the
      demo builder opts in for the app showcase.
- [x] Add the post-off identity check: `PostSettings{display="Linear",
      exposure=1}` with no layers leaves the film unchanged; a future
      `post_enabled=false` must be a direct early return, not a disabled stack.

**Exit:** curve prints for the three scenes; no default image changes.

### Q1 — Baseline and ratchet

**State:** in progress 2026-10-28. First CI curves recorded below (96×72,
1024-spp reference, salt 0, Metal); thresholds stay provisional until the
reference floor and seed tolerance are measured.

| Scene | 4 spp | 16 spp | 64 spp | 256 spp | slope (4→256) |
|---|---:|---:|---:|---:|---:|
| demo | 0.060815 | 0.039424 | 0.019411 | 0.008874 | −0.46 |
| cube | 0.086940 | 0.064844 | 0.029173 | 0.009628 | −0.53 |
| materials | 0.548180 | 0.344636 | 0.154915 | 0.085621 | −0.45 |

All three are inside the provisional slope band `[-0.75, -0.30]`; the 16→64
and 64→256 steps are inside the 0.65 envelope. The 4→16 step is excluded (see
§3.4). Bias, `p99_rel`, temporal, firefly, and non-finite values are in
`build/progressive_quality.csv`.

- [x] Record `rel_rmse`, slope, bias, `p99_rel`, temporal, and firefly for
      every scene at 4/16/64/256.
- [ ] Add samples/second to the harness row and CSV.
- [ ] Render the 1024/4096 independent references; record the reference noise
      floor.
- [ ] Set per-scene absolute budgets and seed tolerances from the data; write
      them into the doc and the test.
- [ ] Add the smoke gate to `build.sh`; nightly high-spp stays manual.

**Exit:** a regression in convergence fails a named metric; the baseline is
versioned in this doc.

### Q2 — Sampling quality (measured, one lever at a time)

- [ ] Evaluate per-pass decorrelation and stratified sampling; keep only what
      improves the slope or the `4N` rule.
- [ ] Evaluate a reconstruction filter as a separate, visible change.
- [ ] Evaluate Russian roulette and an opt-in firefly clamp for equal-time
      error and bias.
- [ ] Do not change defaults until the curve and `gpu_parity` both pass.

**Exit:** at least one measured lever lands, or every candidate is recorded as
“rejected — no measured win.”

### Q3 — Adaptive quality

- [ ] Apply the Bessel correction and variance floor; document the estimator.
- [ ] Add the equal-samples bias gate and the equal-error efficiency record.
- [ ] Keep the CPU/GPU count-map identity gate.
- [ ] Expose the still-above-target fraction in stats (not a denoised preview).

**Exit:** adaptive is non-inferior to fixed at equal samples and saves work at
equal error.

### Q4 — Post/denoise seam (design freeze only)

- [ ] Record the `post_enabled` pass-through contract; implement only when the
      post design is greenlit.
- [ ] Keep `Denoise` parseable and frozen; no UI, no scheduler, no dependency.
- [ ] Add a test that post-off is byte-identical (cheap and permanent).

**Exit:** the seam is specified; no denoise code ships in Phase 7.

### Q5 — Nightly evidence and docs

- [ ] Nightly 4096-spp reference run; archive the CSV.
- [ ] Ratchet thresholds only after a reviewed baseline.
- [ ] Update `PROJECT.md`, `docs/README.md`, `07-parity-roadmap.md`, and the
      adaptive/live docs with the final numbers.
- [ ] Record the “denoise is not a quality gate” decision in `PROJECT.md`.

**Exit:** quality is a reproducible number, not an opinion.

## 9. Gates

| Gate | What it proves | Where |
|---|---|---|
| `progressive_quality` (new) | error decreases at the expected rate, unbiased, finite, seed-stable | new test |
| `offset_zero_identity` | the measurement seam does not change default images | new test + `gpu_parity` |
| `quality_curve` | 4/16/64/256 checkpoints improve within the envelope | new test |
| `adaptive_quality` | no bias at equal samples; saves work at equal error | extends `adaptive_smoke` |
| `post_off_identity` | the placeholder cannot contaminate the raw film | `post_smoke` or harness |
| existing `gpu_parity` | transport parity is unchanged | unchanged suite |
| `render_smoke` / `live_smoke` | progressive publish and restart still behave | unchanged suites |

A quality gate must never call `apply_post`, `apply_post_float`, or a denoise
layer. If it does, it is measuring the wrong product. `progressive_quality`
runs with `publish_interval_ms = 0`; the cadence is a presentation setting and
must never enter the quality curve.

## 10. Non-goals

- Implementing denoise, a guided denoiser, OIDN, or a denoise scheduler.
- Adding post layers, bloom/glare, LUTs, or a new display transform.
- Replacing the sampling strategy by assertion; Q2 measures first.
- Defining quality by a denoised screenshot or a “looks clean at 16 spp” claim.
- Shipping reference images as opaque golden files; metrics are the artifact.
- Changing the default image to make a curve look better.

## Open questions

- Is 1024 spp at 128×96 a low enough reference floor for the 256-spp
  checkpoint on the glass scene, or does the CI reference need 2048? Q1
  measures the floor; nightly uses 4096.
- Should the sample offset live on `RenderOptions` (public, test-visible) or in
  a dedicated `QualityOptions`? A flat option is simpler, but it must be
  documented as “stream selection, not a look control.”
- Do we need a perceptual metric beyond `rel_rmse` + `p99_rel`? A tiny
  structural metric could catch blotchy convergence that RMSE misses, but it
  must not add a dependency or reward blur.
- Is the existing `Denoise` scene item kept forever as a legacy no-op, or
  removed when the future denoiser replaces it? Freeze it now; decide later.
- Should the app ever display a post-processed frame before the raw curve
  reaches its budget? If yes, the UI must label it as provisional; prefer raw
  until the baseline is met.
