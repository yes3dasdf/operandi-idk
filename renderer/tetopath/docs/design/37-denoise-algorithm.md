# 37 — Denoise algorithm (v1 classical, v2 learned)

**Status:** proposed 2026-10-29; OIDN decision recorded 2026-11-02. The
classical v1 sketched below is superseded by the optional OIDN backend; the
bilateral filter remains the no-OIDN fallback. Post/UI code now exists
(`src/core/denoise.cpp`, the `Denoise` scene item, and the app kernel popover).
**Sources:** `22-pre-denoise-quality.md` (raw-film quality contract,
independent-reference method, post/denoise placeholder), `32-integration-todo.md`
§6 (I4 display toggle), `34-overhaul-phase-plan.md` §4 OV6 (publish handoff),
`05-kernel-post.md` (post stack and bilateral layer), `08-adaptive-sampling.md`
(variance gate), `../architecture/04-post-lens.md` (post boundary),
`the external reference archive (spectral-denoiser)/README.md` and its CSVs (reference evidence,
structure only), `include/tetopath/post.h`, `include/tetopath/aov.h`,
`include/tetopath/render.h`, `src/core/render.cpp`, `src/core/post.cpp`,
`src/core/supervisor.cpp`.

**Decision:** ship a **classical guided multi-scale (à-trous) denoiser** as
v1, consuming raw linear beauty plus albedo/normal/depth/material guides and a
variance or sample-count signal. It runs **after accumulation, on the display
image only**; raw film, AOVs, and file output stay raw unless a separate
"apply to output" switch is added later. v1 denoises beauty only, has no
temporal history, no upsampling, no per-lobe passes, and no volume head. A
learned kernel-predicting model is a **v2 decision**, gated on v1's measured
quality and cost.

Denoise remains an accelerator, never a quality gate. No test in this repo may
call the denoiser to decide whether the transport is correct.

**Decision update (2026-11-02, revised 2026-11-04):** Stage 1 ships **Intel
Open Image Denoise** as an optional runtime backend behind
`TETOPATH_HAVE_OIDN`. OIDN is not vendored; `scripts/fetch_oidn.sh` pins
v2.5.1, and the build compiles the **bilateral filter** when OIDN is absent.
The OIDN `RT` filter now consumes the clean albedo/normal pair as feature
guides: the supervisor ORs those AOV bits into the transport request and
`aov_per_publish` resolves them at every progressive publish, so refinement
frames and the terminal frame are filtered alike. A null or mismatched guide
pair falls back to the color-only filter. À-trous remains the clean-room
guided alternative beside it. `denoise_strength` is the raw/denoised blend,
not a filter sigma. The defaults are unchanged: no `Denoise` item means no
filter and byte-identical default-off frames.

---

## 1. What v1 is, in one diagram

```text
raw linear beauty ────────────────┐
raw guides: normal, depth, albedo,│
material id, variance/samples ────┤
                                  ▼
                       [guide preparation]
                  (background mask, optional prefilter)
                                  ▼
                     [input transform]
              log-luminance + chroma, background kept aside
                                  ▼
                 [edge-aware à-trous filter]
        4–5 scales, 5×5 B3 kernel, guide-stopped weights
                                  ▼
                      [result buffer, linear RGB]
                                  ▼
                 [weighted blend with raw]
              out = raw·(1−s) + denoised·s, s∈[0,1]
                                  ▼
                       display / file (opt-in)
```

The filter is the only new image operation. Everything around it — guide
request, variance estimate, blend, schedule, status — is a contract that must
be testable without looking at the filtered image.

## 2. What the reference evidence changes

The full evidence summary is `the external reference archive (spectral-denoiser)/README.md`. The
points that directly shape this design:

1. **The learned path is a separate module.** The main kernel archive contains
   zero denoiser kernels; the model has its own pipeline, textures, weights,
   surface/volume heads, and failure state. Teto should not put a learned
   denoiser in the render `entries.json`/PSO manifest. v1 is a post module, and
   v2 gets its own artifact and lifecycle.
2. **The input contract matters more than the network.** Albedo and normal are
   specified as **first diffuse bounce**, not primary hit. Depth is **hit
   distance**, not camera z. Roughness is an internal guide. This is why v1
   uses guides but does **not** demodulate by teto's primary-hit albedo.
3. **The blend is a separate operation.** The reference has a
   `DenoiseResultBlend` step and a compositor path with two weighted
   `Undenoised` inputs. v1 can use one beauty layer, but the blend must be a
   weight buffer, not a scalar baked into the filter.
4. **Lifecycle is explicit and sticky.** Initialize once, allocate after init,
   validate results, and require a render restart after a failed device
   operation. v1 copies the honesty, not the multi-device machinery.
5. **Scheduling is part of the feature.** `denoiserOnce`, minimum samples,
   maximum interval, and a 0–1 original blend. v1 adopts the schedule shape.
6. **Upsampling is separate.** The reference can render low-res, denoise, and
   upsample; it has its own mode, source percentage, samples, interval, and
   film configuration. v1 explicitly does not combine denoise with upscaling.
7. **A classical multi-scale path exists.** A `wavelet_denoise()` symbol is
   present in the same binary. v1's à-trous choice is a production shape, not a
   placeholder.

## 3. Why classical à-trous first

A guided à-trous filter is the right first slice because it is:

- **Deterministic and inspectable:** every weight is a formula, not a learned
  parameter. A failure can be traced to a guide or a sigma.
- **Cheap to iterate:** no model artifact, training data, device model loader,
  or licensing decision.
- **A real baseline for v2:** it produces the cost/quality point a learned
  model must beat. Without it, "the AI denoiser is better" is an opinion.
- **Safe at the boundary:** it consumes the same raw guides the reference uses,
  so the guide contract can be validated before a model depends on it.

It is **not** called an "AI denoiser". The UI label is the method name
(`Guided wavelet`) plus the mode/strength; no quality claim beyond the gates.

## 4. Input contract

### 4.1 Beauty

- Input is the raw linear film (`w*h*3` float), before exposure/tonemap/dither.
- The filter works in a luma/chroma space derived from linear RGB:
  `Y = 0.25r + 0.5g + 0.25b`, `Co = 0.5r − 0.5b`, `Cg = −0.25r + 0.5g − 0.25b`,
  then `L = log(1 + max(Y, 0))`, `co = Co / (Y + ε)`, `cg = Cg / (Y + ε)`.
  Filter `L` with the tight edge weights; filter `co`/`cg` with wider sigmas.
  Reconstruct in linear RGB after filtering.
- Negative or non-finite input is an error, not a pixel to clamp silently. The
  caller must report `denoiser: disabled (non-finite input)`.

### 4.2 Guides

| Guide | Source today | v1 use | Limitation |
|---|---|---|---|
| `normal` | `AovBuffers::normal` (unit shading normal, 0 background) | normal-difference weight | primary hit, not first diffuse bounce |
| `depth` | `AovBuffers::depth` (primary ray distance, 0 background) | relative depth weight | primary hit; reference uses hit distance |
| `albedo` | `AovBuffers::albedo` (linear base color, 0 background) | albedo-difference weight | primary hit; **not** used as a divisor |
| `material` | `AovBuffers::material` (categorical, −1 background) | hard material-boundary weight | categorical, not a lobe mask |
| `variance` | not surfaced yet | noise-adaptive range sigma | derived, not an authored AOV |
| `samples` | `RenderStats::sample_counts` when adaptive is on | confidence weight | empty for fixed renders |

**Background rule:** a pixel with `depth == 0` or `material == −1` is
background. It is copied from the raw image and never used as a filter source
for a foreground pixel. A foreground pixel with no valid neighbours copies its
own raw value.

**First-bounce gap:** teto's albedo/normal are primary-hit values. The
reference explicitly asks for the first diffuse bounce. v1 documents the gap
and uses the primary-hit guides only as edge signals, where they are still
useful. A future transport slice can add bounce-matched guides without
changing the filter contract.

### 4.3 Variance / noise estimate

The filter needs a per-pixel noise scale so it does not over-smooth a
well-converged region or under-smooth a 4-spp preview. Two sources are allowed,
in order:

1. **Exact variance (preferred):** extend the accumulation resolve with
   `sum`/`sum-of-squares` for luminance (CPU already computes both when adaptive
   is on; the Metal adaptive path stores them in `adaptive_state`). Resolve to
   `var = max(0, sumsq/n − mean²)/n` (standard error of the mean squared).
2. **Local fallback:** when exact variance is unavailable, estimate noise from
   the per-pixel sample count plus a 3×3 high-pass of `L`, guarded by the
   guide weights. This is approximate and must be reported as
   `variance: local`.

The status line names which source ran. A gate must not silently compare a run
with exact variance against one with the local fallback.

**Requesting guides:** the supervisor needs guides even when the user did not
ask for AOV files. Add an internal `guide_mask` to the render request; OR it
into the accumulation mask but keep the user's `AovPlan` (file outputs) exactly
as requested. Gate: adding `guide_mask` does not change beauty bytes and does
not create extra files.

## 5. Filter

### 5.1 À-trous kernel

Use the 5×5 B3 kernel, separable:

```text
h = [1, 4, 6, 4, 1] / 16
```

At scale `s` (0-based), sample at offsets `±2^s` and `±2·2^s` per axis. Five
scales give a 31-pixel support; four scales give 15 pixels. Default `scales = 5`
and expose it only if the quality gate can show a difference.

Each scale is two separable passes (horizontal, vertical). The CPU implementation
may fuse them; the Metal implementation uses two dispatches per scale so the
intermediate is a texture, not a shader-local array.

### 5.2 Edge-stopping weight

For centre pixel `p` and neighbour `q`:

```text
w = w_L · w_C · w_N · w_Z · w_A · w_M · w_S
```

| Term | Formula | Notes |
|---|---|---|
| `w_L` | `exp(−|L_p − L_q| / (σ_L · noise_p))` | `noise_p` is the per-pixel relative noise scale; clamp to `[0.25, 4]`. |
| `w_C` | `exp(−(|co_p−co_q| + |cg_p−cg_q|) / σ_C)` | chroma is filtered with a wider sigma. |
| `w_N` | `exp(−(1 − max(0, n_p·n_q)) / σ_N)` | `σ_N ≈ 0.1` means a ~25° turn starts to stop. |
| `w_Z` | `exp(−|z_p − z_q| / (σ_Z · min(z_p, z_q) + ε))` | relative depth, so far pixels get a wider tolerance. |
| `w_A` | `exp(−|a_p − a_q|₁ / σ_A)` | albedo is an edge signal, not a divisor. |
| `w_M` | `m_p == m_q ? 1 : 0` | categorical material boundary is hard. |
| `w_S` | `sqrt(min(n_p,n_q) / max(n_p,n_q))` | confidence; only when `n` is known. |

For background neighbours `w = 0`. If `Σw == 0`, copy the centre raw value and
mark the pixel as `unfiltered` in debug stats (not in the image).

`noise_p` is a relative scale, not an absolute variance:
`noise_p = sqrt(var_p) / (|L_p| + ε)` when exact variance is available, and
`noise_p = max(local_highpass_p, 1/sqrt(n_p))` for the local fallback, clamped
to `[0.25, 4]`. The clamp prevents a nearly converged pixel from turning the
filter into an edge-preserving no-op, and a noisy pixel from turning it into a
box blur.

Defaults are provisional; D1 sweeps them and records the chosen set with the
gate artifact. Do not hard-code a "look" before the sweep.

### 5.3 Optional stages

- **Guide prefilter (off by default):** a 3×3 joint filter on albedo/normal,
  guided by depth, to reduce noisy guides before they stop the main filter.
  The reference exposes this as an option and warns it costs time; teto does
  the same. A run must report `prefilter: on|off`.
- **Firefly clamp (off by default):** a relative median clamp in `L` before
  filtering (`L > k · local_median`, default `k = 8`). It is a separate feature
  because it biases the result; never enable it silently to make a gate pass.
- **Demodulation (not in v1):** dividing beauty by albedo and multiplying back
  is only valid when albedo matches the radiance being filtered. Teto's
  primary-hit albedo does not, so v1 does not demodulate. Revisit only with a
  first-diffuse-bounce albedo and a lobe mask.

### 5.4 Blend

```text
out = raw · (1 − s) + denoised · s
```

- `s = 0` is an early return of the raw buffer, byte-identical.
- `s = 1` is the full filter output.
- Background pixels always use `raw`, regardless of `s`.
- The blend is applied in linear RGB, after the filter reconstructs from
  luma/chroma.
- Write it as a weight buffer (`w = s` per pixel, background `w = 0`) even
  though v1 uses a constant. That is the seam for layered/per-lobe denoise and
  matches the reference's weighted `Undenoised` inputs.

The reference's `denoiserOriginalBlend` is the inverse of this `strength`
(0 = full denoise, 1 = original). Document the mapping so a future importer
does not invert it by accident.

## 6. Scheduling

Modes:

| Mode | When it runs | Default |
|---|---|---|
| `off` | never; raw display | yes |
| `final` | once when the render completes (or the user requests final) | offline default |
| `progressive` | when `spp >= min_samples` and the interval elapsed and the frame changed | interactive opt-in |

Rules:

1. **Never on every publish.** A publish is a display event, not a denoise
   trigger. `progressive` is explicit and rate-limited.
2. **Minimum samples.** `min_samples` (default 16) prevents denoising a
   two-sample preview into a misleadingly smooth image.
3. **Maximum interval.** `max_interval_s` (default 2.0) bounds the worst-case
   cadence; it never forces a run while a previous run is in flight.
4. **Budget.** `budget_ms` caps the display-path cost. If the filter would
   exceed it, publish raw and report `skipped (budget)`. `0` means no cap for
   `final`; `progressive` should default to a small cap (provisional 8 ms).
5. **No history.** v1 always filters the current raw frame from scratch. There
   is no temporal accumulation, so a restart or camera move cannot ghost.
6. **Restart/cancel.** Clear the workspace and status; do not preserve a
   partially denoised frame as if it were raw.
7. **Region render.** If a region/interactive-region mode is added later,
   follow the reference: disable mid-render denoise by default and say so.

`final` is the "denoise once" analogue. `progressive` is the min-samples +
interval analogue. The UI must name the mode, not just show a toggle.

**Channel shape (F5).** The filter consumes an ordered channel table rather
than one opaque beauty image: `DenoiseFilmPlan` (`denoise_film.h`) walks the
F1 film layout in its fixed order and assigns each present plane its fp32
offset in the packed film. Beauty at offset 0 is the only filtered plane in
v1; `aov:normal`/`aov:albedo` are the OIDN `RT` feature pair and also à-trous
edge signals; `aov:depth`/`aov:material` are à-trous-only edge signals. The
host-derived `noise` plane is the variance guide, not a film slot. The
`guides` post-layer channel (`auto | on | off`) selects the A/B arm: `auto`
keeps the historical behavior, `off` forces color-only, and an explicit choice
names itself in the status (`color-only`, `(guides unavailable)`, or
`+guides`). The interval knobs above sequence the denoise stage; the channel
table sequences the upload. With one filtered channel, interval 0 reduces to
the historical every-publish path.

## 7. CPU/GPU split and parity

- **CPU is the oracle.** `src/core/denoise.cpp` implements the exact formulas
  above, row-parallel over a persistent worker pool owned by the workspace.
  No per-publish thread creation.
- **Metal is the production path.** A separate `denoise` module (its own
  `.metal` source and host wrapper) implements the same separable passes. It is
  not added to the render PSO manifest; this mirrors the reference lesson that
  the model/filter module has a different lifecycle.
- **Determinism:** fixed row/scale order, no atomics, no random sampling.
  The same input produces the same output within a run and across runs.
- **Parity tolerance:** guide buffers exact; sample-count map exact; filtered
  RGB mean absolute difference `≤ 1e-4` relative and max `≤ 1e-3` at 8-bit
  display scale. `exp`/`log` differences make bit-exactness the wrong target.
- **Fallback:** if the Metal path is unavailable or fails, the status says
  `denoiser: final (cpu)` or `disabled (<reason>)`. A silent switch to a
  different filter is forbidden.

## 8. Public surface

The `Denoise` post item is **live and opt-in**: the app toggle makes the
scene bridge emit it, and the default document has no item (byte-identical
default-off frames). It is still an app/service setting, not a persisted
document layer. Shipped seam in `include/tetopath/denoise.h`:

```cpp
bool denoise_available();

struct DenoiseSettings {
  std::string quality = "fast";   // fast | balanced | high
  std::string device = "auto";    // auto | cpu | metal
};

bool denoise_apply(const float* color, int w, int h, const float* albedo,
                   const float* normal, const DenoiseSettings& settings,
                   float* out, std::string* status, std::string* err);
```

`post.cpp` owns the blend and background policy; `denoise_apply` only filters
linear HDR beauty. When both `albedo` and `normal` are non-null and match the
color extent, OIDN's `RT` filter consumes them as feature guides and names that
in `status` (`+guides`); otherwise the filter runs color-only. The guided
planes are clean linear albedo and unit normals from the primary hit; they are
inputs to the filter, not a divisor.

`PostSettings::denoise_guides` (`auto | on | off`) is the F5 A/B switch. `auto`
is the historical behavior; `off` makes `post.cpp` ignore any supplied guide
view and append `color-only` (OIDN) or name the color-only à-trous run;
`on` with no matching extent appends `(guides unavailable)`. The supervisor
also stops requesting the guide AOVs for `off`, so the color-only arm does not
pay for planes it will not read. The ordered upload table is
`DenoiseFilmPlan` (`denoise_film.h`), built from the same `FilmLayout` used for
the F1 budget report; no kernel binding changes.
  double max_interval_s = 2.0;
  int scales = 5;
  double sigma_lum = 0.25;      // relative to the noise scale
  double sigma_chroma = 0.5;
  double sigma_normal = 0.1;    // 1 - cos(angle)
  double sigma_depth = 0.02;    // relative to min(z)
  double sigma_albedo = 0.1;
  bool prefilter_guides = false;
  bool firefly_clamp = false;
  double firefly_k = 8.0;
  double budget_ms = 0.0;       // 0 = no display cap
  bool apply_to_output = false; // display only by default
};

struct DenoiseGuides {
  const float* normal = nullptr;    // w*h*3
  const float* depth = nullptr;     // w*h
  const float* albedo = nullptr;    // w*h*3
  const float* material = nullptr;  // w*h
  const float* variance = nullptr;  // w*h, optional
  const int* samples = nullptr;     // w*h, optional
  int width = 0, height = 0;
};

struct DenoiseStatus {
  std::string state;    // off|final|progressive|disabled
  std::string backend;  // cpu|metal|none
  std::string reason;   // why disabled/skipped
  std::string variance; // exact|local
  double ms = 0.0;
  size_t bytes = 0;
};

bool denoise_apply(const float* raw, int w, int h, const DenoiseGuides& guides,
                   const DenoiseSettings& settings, float* out,
                   DenoiseWorkspace* workspace, DenoiseStatus* status,
                   std::string* err);
```

`DenoiseWorkspace` owns:

- luma/chroma source and destination buffers,
- guide-resolved buffers (normalized normal, relative depth, background mask),
- two separable scratch buffers per scale,
- the blend weight buffer,
- the CPU worker pool.

It is sized once per frame size and reused across publishes, like
`PostWorkspace`. A size change reallocates; a repeat size allocates nothing.

## 9. Gates

Every gate names the scene, the checkpoint, the metric, and the limit. Raw-film
gates from doc 22 stay untouched and must not call `denoise_apply`.

| Gate | What it proves | Limit |
|---|---|---|
| `denoise_off_identity` | mode off / strength 0 is a true pass-through | display and raw bytes identical |
| `denoise_raw_untouched` | denoise on does not change raw film, AOVs, or files | baseline hashes identical |
| `denoise_guide_request_identity` | requesting guides is not a look change | beauty bytes identical |
| `denoise_variance_reduction` | the filter actually removes noise | flat-region variance reduced ≥ 50% at 16/64 spp |
| `denoise_reference_error` | it moves toward the converged image, not just blurs | `rel_rmse` improves ≥ 25% vs raw at 16/64 spp on the noisy scene; `mean_bias ≤ 2%`; `p99_rel ≤ 1.05×` raw |
| `denoise_edge_preservation` | edges and background are not bled | edge-mask error ≤ raw + 2%; zero foreground→background bleed |
| `denoise_temporal` | progressive output is stable and deterministic | same input ⇒ identical output; at increasing spp, frame delta ≤ raw delta × 1.25; no oscillation |
| `denoise_blend` | strength is linear and endpoint-safe | `s=0` identity, `s=1` full; monotone between |
| `denoise_cpu_gpu_parity` | both backends implement one filter | mean `≤ 1e-4` relative, max `≤ 1e-3` |
| `denoise_budget` | cost is bounded and reported | ms and bytes in status; over-budget publishes raw and says `skipped (budget)` |
| `denoise_failure` | missing/invalid guides are named | `disabled (<reason>)`; no silent filter change |
| existing `gpu_parity`, `post_smoke`, `cli_smoke` | the rest of the product is unchanged | unchanged suites |

**Reference method.** Use doc 22 §3: prediction at `N = 16, 64, 256` against an
independent `N_ref = 1024` (CI) / `4096` (nightly) render with a disjoint
`sample_offset`. A denoiser that reduces variance but increases reference
error fails, no matter how clean it looks.

**Edge metric.** Build a mask from normal/depth discontinuities and from
`material` changes. Report error on mask pixels separately from flat pixels. A
filter that passes the flat metric by smearing edges is rejected.

**Temporal metric.** v1 has no history, so "temporal" means: the same raw input
must produce the same output, and the displayed delta as samples increase must
not exceed the raw delta by more than 25%. This catches a filter that
oscillates with the noise estimate.

## 10. Cost and memory

Report per run:

- total ms, split into guide prep / filter / blend,
- ms per scale,
- workspace bytes and peak transient bytes,
- backend and variance source,
- whether the budget was hit.

Initial budget targets (provisional, to be replaced by measurement):

- 640×360, 5 scales, CPU oracle: recorded, not a shipping target.
- 640×360, 5 scales, Metal: ≤ 8 ms for `progressive`, ≤ 50 ms for `final`.
- 1920×1080, Metal: report first; do not promise a target before D2.

If the cost is dominated by guide prep or blend rather than the filter, say so.
Do not hide a slow boundary stage behind a fast filter.

## 11. Phases

### D0 — Seam and settings (no filter yet)

- [x] Add `DenoiseSettings`, workspace, and the optional OIDN seam.
- [x] Add the internal `guide_mask` request and prove beauty identity.
- [x] Surface exact variance when available; otherwise define and test the
      local fallback label.
- [x] Add `denoise_off_identity` and `denoise_guide_request_identity`.
- [x] Wire the scene `Denoise` item and app UI (Stage 1 is opt-in OIDN).

**Exit:** off is byte-identical, guides can be requested without a look change,
and the status vocabulary is fixed.

### D1 — CPU oracle and parameter sweep

- [x] Implement the luma/chroma transform, à-trous scales, guide weights,
      optional prefilter/firefly clamp, and blend. Partial: the filter core
      (`include/tetopath/atrous.h`, `src/core/atrous.cpp`, `atrous_smoke`) is
      in and routable as the `method=atrous` post layer (2026-11-04). Guides
      now reach the post call: the supervisor ORs the guide AOV bits into the
      transport request, keeps the user's file/AOV plan untouched, and hands
      same-extent normal/depth/material/albedo/noise planes to `apply_post`
      (`docs/denoise-options.md` §5.4). `aov_per_publish` makes the Metal
      transport resolve those planes at each progressive publish, and LM2
      post-only republish reuses the retained guides; the CPU oracle's single
      terminal publish resolves them at the end. Blend lives in `post.cpp` per
      §5.4, prefilter is a named error, the firefly clamp is implemented off
      by default, and the worker pool is process-wide (documented in the
      header). D2 was deferred first per the E1/E2 plan in
      `denoise-options.md`.
- [ ] Sweep `scales`, `sigma_lum`, `sigma_normal`, `sigma_depth`, `sigma_albedo`
      on the doc 22 scenes; record the chosen set and the rejected sets.
- [ ] Add `denoise_variance_reduction`, `denoise_reference_error`,
      `denoise_edge_preservation`, `denoise_blend` over the doc-22 scenes
      (the synthetic-scene versions of these gates exist in `atrous_smoke`).
- [ ] Record CPU ms and memory; no shipping claim yet.

**Exit:** the chosen parameter set passes the quality gates against the
independent reference, or the slice is rejected with the curve that failed.

### D2 — Metal module

- [ ] Implement the same filter as a separate Metal module with two dispatches
      per scale and a guide-prep pass.
- [ ] Add `denoise_cpu_gpu_parity`.
- [ ] Add `denoise_budget` and the over-budget publish path.
- [ ] Report 640×360 and 1920×1080 cost; tune the scale count only from
      measured quality loss.

**Exit:** parity passes and the display path stays inside the publish budget.

### D3 — Schedule and app surface

- [x] Wire `off | final | progressive` into the supervisor. The à-trous
      method uses the existing pacing knobs (`denoise_min_samples`,
      `denoise_interval`, `denoise_once`) and runs on progressive publishes;
      `method=auto`/`oidn` keeps the historical OIDN/bilateral path.
- [x] Add the app toggle, strength, method selector, and status line. The
      Render options popover now has `Kernel` and `Post` top tabs; method,
      quality/device, pacing, and the live status live under `Post`.
- [x] F5 AOV-shaped channels and the feature-guided vs color-only A/B
      (2026-11-04). `include/tetopath/denoise_film.h` maps the F1
      `FilmLayout` to the denoiser's ordered channel table (`ChannelsOffset`:
      beauty filtered at offset 0, normal/albedo as OIDN feature guides,
      depth/material as à-trous edge guides). The `Denoise` item accepts
      `guides = auto | on | off`; `off` forces color-only and each explicit
      arm names itself in the status. `denoise_film_smoke` pins the table and
      parser; `denoise_pacing_smoke`'s neutral case pins interval 0 == the
      historical every-publish behavior.
- [ ] Add `denoise_temporal`, `denoise_failure`, and restart/cancel tests.
- [x] Verify raw file output and AOV files are unchanged: guide AOVs are an
      internal request and `outstage` still writes only the authored passes.
      The package build additionally bundles the versioned OIDN install.

**Exit:** a user can turn it on, see the mode, and the raw contract is intact.

### D4 — Evidence and ratchet

- [ ] Archive the gate CSV (scene, spp, backend, variance source, metrics, ms).
- [ ] Tighten thresholds only after a reviewed baseline.
- [ ] Update `22`, `32` §6, `05`, `TODO.md`, `PROJECT.md`, and this page.
- [ ] Record the "denoise is not a quality gate" decision in `PROJECT.md` if it
      is not already there.

**Exit:** quality and cost are reproducible numbers, not screenshots.

### D5 — Learned model decision (v2, not v1)

Only start when D1–D4 have a recorded baseline and a demonstrated quality
ceiling that a learned model could beat. A v2 proposal must name:

- the model artifact and version,
- training data provenance and licensing,
- device initialization, memory, and failure contract,
- a CPU reference or a named fallback,
- a quality gate against v1 at equal cost,
- a rollback path to v1.

The reference's three-level, 128/129-channel kernel-predicting design is
evidence for what a learned model looks like, not a spec to copy. No Spectral
weights, models, or code may enter this repo.

## 12. Non-goals

- Making OIDN a build requirement, or adding a second third-party denoiser
  besides the optional OIDN backend.
- Albedo/normal-guided OIDN input (the RT filter now consumes that pair; the
  non-goal was the earlier color-only Stage 1 scope).
- Per-lobe denoised outputs in v1.
- Volume denoising or a volume model.
- Temporal reprojection, history buffers, or motion vectors.
- Upsampling / super-resolution.
- Demodulation by primary-hit albedo.
- A firefly clamp or guide prefilter enabled by default.
- Calling the filter "AI" or using a "quality" label before the gates exist.
- Making any quality gate depend on denoise output.
- Changing the default image to make a denoise curve look better.

## 13. Open questions

1. **Exact variance vs local estimate.** Is the transport change for exact
   `sum`/`sumsq` worth it in D0, or does the local fallback pass the gates? The
   answer changes `AovBuffers` and both backends, so decide before D1.
2. **First-bounce guides.** Does teto's transport need a separate
   first-diffuse-bounce albedo/normal, or are primary-hit guides enough for the
   v1 edge metric? The reference says first bounce; the gate should measure the
   difference before adding transport state.
3. **CPU worker pool.** Is a persistent pool in `DenoiseWorkspace` acceptable
   for the app, or should the CPU path be test-only and the display path
   GPU-only? The "no silent fallback" rule allows CPU if named.
4. **Budget defaults.** Is 8 ms the right `progressive` cap at 640×360, or
   should the app publish raw until the render is idle? Measure the publish
   cadence first.
5. **Strength semantics.** Confirm `strength` = amount of denoise
   (0 = raw, 1 = full) and document the inverse of the reference's
   `denoiserOriginalBlend` at the import boundary.
6. **Where the setting lives.** App/supervisor setting (recommended) or a
   scene item? The scene item stays frozen so old scenes do not gain a hidden
   look.
7. **Region render.** If interactive region rendering lands, does denoise run
   on the region only or the full frame? The reference disables mid-render
   denoise by default; follow that until a gate exists.
