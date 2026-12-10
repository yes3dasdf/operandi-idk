# 66 — SPP alternatives, environment importance sampling, and progressive film refinement

**Status:** brainstorm / research note, 2026-11-13. **Phase 0 and Phase 1
landed 2026-11-13** (OIDN linked and verified; environment luminance-CDF
importance sampling implemented for CPU and Metal). Phases 2–4 remain design.
**Update 2026-11-25: the live infinite quality mode has been removed.** The
quality ladder now ends at `high`, and the `refine_until_stopped` transport flag
is gone; sections below that describe infinite refinement are kept as historical
design notes, not shipped behavior.
This page collects the design space around "more samples per pixel" for
tetopath, with special attention to the (now removed) live infinite mode,
dispersion caustics, and the OIDN progressive path.

**Why now.** A live dispersion-caustic frame was observed at roughly
`4036 spp`, `381 samples/s`, `10.6 s`, quality `infinite`, `Denoise` enabled
with `method = oidn`. The frame was still extremely noisy, and the running
sidecar turned out to have been built without OIDN at all. That combination is
a useful stress case for the whole question: the obvious answer ("raise spp")
is both expensive and, for a caustic, often the wrong lever.

**Sources:** `08-adaptive-sampling.md` (per-pixel variance gate),
`23-progressive-publish.md` (cadence, display floor, no per-pass sync),
`34-overhaul-phase-plan.md` (4-spp progressive batch, caustic map lifetime),
`36-refractive-caustics.md` (CPM, environment photons, radius sweep),
`37-denoise-algorithm.md` (OIDN/à-trous, guide pair, pacing),
`58-light-transport-v2.md` (per-bounce budgets, shaped RR, photon votes),
`62-environment-stack.md` (environment aspects, S4 HDRI IS deferred),
`05-kernel-post.md`, `22-pre-denoise-quality.md`;
`src/gpu/kernels.metal`, `src/gpu/device.mm`, `src/core/render.cpp`,
`src/core/supervisor.cpp`, `src/core/post.cpp`, `src/core/denoise.cpp`,
`include/tetopath/plan.h`, `include/tetopath/render.h`.

---

## 1. Executive summary

SPP is a **cost meter**, not a quality meter. The quality of a path-traced
image is set by estimator variance at a fixed wall-clock budget. Uniformly
increasing spp is only one way to buy variance reduction, and for caustics and
dispersion it scales badly because most camera paths never carry the energy
that the noisy pixels need.

The alternatives that matter for teto, in rough order of payoff:

1. **Fix OIDN linkage and make progressive denoise honest.** A denoiser that
   is silently not in the binary is a correctness and UX failure, not a tuning
   problem. This is the first thing to close.
2. **Environment importance sampling.** The current environment NEE samples a
   uniform sphere and the caustic map emits uniform environment photons. A
   luminance CDF over the sky/HDRI (and the same CDF for photons) reduces
   variance in sky-lit diffuse transport and sky-driven caustics with no extra
   camera samples.
3. **Error-ordered progressive refinement.** Infinite mode should spend new
   samples where the film is actually noisy, not uniformly over the frame. The
   existing adaptive per-pixel gate is the seed; a tile/error scheduler is the
   next step.
4. **Caustic-specific estimators.** For dispersion caustics, progressive
   photon mapping (shrinking gather radius, accumulated photon statistics) and
   a better photon budget are more effective per second than camera spp.
5. **Reconstruction on top of a converging signal.** OIDN, temporal reuse, and
   upscaling can make a good estimator look clean; they cannot recover caustic
   structure or energy that was never sampled.
6. **A budget interface that names the real goal.** Time budget, error target,
   or region importance is more honest than a giant spp number.

The rest of this page expands each family, gives implementation sketches for
teto's current code, and proposes an experiment plan that compares alternatives
at **equal wall time**, not equal spp.

---

## 2. What teto does today

| Mechanism | Where | What it gives us | Current limit |
|---|---|---|---|
| Uniform spp | `RenderOptions::spp`, `device.mm` batch loop | Unbiased reference image | Cost is linear in spp |
| Progressive 4-spp batches | `device.mm` `per_pass = min(4, pending)` | Fewer command buffers, live updates | Same 4 spp everywhere |
| ~~Infinite refine~~ (removed 2026-11-25) | Formerly `RenderOptions::refine_until_stopped`, live `quality=infinite` | Kept sampling past nominal spp | Removed: no error-driven allocation; the ladder now stops at `high` |
| Per-pixel adaptive gate | `adaptive` / `adaptiveStrength` / `adaptiveMinSamples`, doc 08 | Stops converged pixels early | Luminance SE only; no tile scheduler |
| Display floor / cadence | `publish_interval_ms`, `min_display_samples`, doc 23 | Live view without per-pass sync | Cadence, not sample allocation |
| Per-bounce budgets + shaped RR | `maxDiffuseDepth` / `maxGlossyDepth` / `maxSpecularDepth`, `pathTerminationPower`, doc 58 | Cheaper paths, fewer wasted bounces | Default off |
| Environment NEE + MIS | `kernels.metal` `sample_environment_direction`, `render.cpp` CPU mirror | Correct sky lighting | Uniform sphere; no CDF |
| Caustic photon map | `trace_caustic_photons`, `build_caustic_map`, doc 36 | Specular-to-Lambert caustics | Fixed radius, rebuilt per batch |
| Environment photons | same, fixed 25% budget share | Sky-driven caustics | Uniform sphere |
| OIDN | `src/core/denoise.cpp`, `Denoise` post item | Learned/RT denoise when compiled in | Binary was built without OIDN; progressive pacing needs verification |
| À-trous fallback | `src/core/atrous.cpp`, `post.cpp` | Clean-room guided alternative | CPU-only, much weaker than OIDN |
| Bilateral fallback | `post.cpp` | Last resort when OIDN absent | Barely hides noise, not a real denoiser |

The important structural fact is that teto already has most of the **hooks**
for a better system: per-pixel sample counts, a variance/SE estimate, a
progressive publish seam, per-batch photon maps, and a denoise stage with guide
planes. The missing part is a policy that uses those hooks to decide *where*
and *how* to spend work.

---

## 3. The cost model: spp versus effective samples

For an unbiased Monte Carlo estimator with per-sample variance `σ²`, the error
after `N` samples falls as:

```text
SE(N) = σ / sqrt(N)
```

Doubling quality on a fixed estimator costs 4× the samples. But `σ` is not a
property of the scene alone; it depends on the sampling distribution.

For a path that only contributes when it hits a small caustic receiver, the
probability of a useful sample is `p_c`. The variance of the contribution is
roughly proportional to `1 / p_c`. Increasing camera spp raises `N`, but if
`p_c` is tiny, the **effective** sample count for the caustic is `N * p_c`.
That is why a 4k-spp image can still look like 8 spp in the caustic.

The useful figures of merit are therefore:

```text
effective_spp(lobe)  = N * acceptance_probability(lobe)
error_at_time(t)     = sigma(strategy) / sqrt(samples_possible(t, strategy))
```

A good strategy increases the numerator's useful fraction or decreases
`sigma`, not just `N`.

### 3.1 What "spp alternatives" can mean

1. Keep the estimator, change the sample **sequence** (QMC, stratification).
2. Keep the estimator, change the **distribution** (importance sampling).
3. Keep the estimator, change the **allocation** (adaptive/error-driven).
4. Change the **estimator** (photon mapping, ReSTIR, caching).
5. Change the **reconstruction** (denoise, temporal reuse, upscaling).
6. Change the **budget interface** (time, error, region, quality target).

These compose. The rest of this page treats each family.

---

## 4. Family A — Adaptive sample allocation

### 4.1 Per-pixel variance gating (exists)

Doc 08 defines the current gate:

```text
mean = sum(L_i) / n
var  = max(0, sum(L_i^2)/n - mean^2)
se   = sqrt(var / n)
converged when n >= min_samples and se <= strength * mean
```

This is a good first-order allocator. It already prevents a flat background
from consuming the full budget. Its weaknesses are known:

- **Luminance only.** Chroma noise and fireflies can remain while luminance
  looks converged.
- **Dark-pixel optimism.** A dark pixel that rarely sees a light has low
  measured variance until the first bright sample arrives. The reference
  product guards this with an exposure-side "bright pixel" threshold; teto
  does not yet.
- **Per-pixel decisions are noisy.** A single lucky sample can stop a pixel
  early.
- **No spatial priority.** Every pixel still gets the same first `min_samples`
  and the scheduler is a linear dispatch, not an error queue.

### 4.2 Tile-level adaptivity

Instead of deciding per pixel, compute an error statistic over an 8×8 or 16×16
tile (mean or max of per-pixel SE, plus a high-percentile term). Dispatch a
tile for another batch only if it exceeds the target.

Advantages:

- One decision per tile, cheaper and less noisy than per-pixel stopping.
- Natural unit for a GPU work queue and for a display "refine this region"
  hint.
- A tile can keep its per-pixel gate for final stopping.

Risks:

- One caustic pixel in a flat tile is diluted. Use `max` or p95 rather than
  mean, or keep a small per-pixel outlier list.
- Tile boundaries can become visible if tiles stop at different spp and the
  denoiser is not sample-aware. OIDN's `cleanAux`/guide path and the
  per-pixel count guide should handle this, but it needs a gate.

### 4.3 Error-diffusion scheduler for infinite mode

The strongest version of Family A is a work queue ordered by estimated error:

```text
for each tile:
    error[tile] = p95(relative SE over pixels)
while not stopped:
    pick the K tiles with the largest error
    dispatch one batch (4 spp) for those tiles only
    update running mean/variance and error[tile]
    publish if the display cadence allows
```

Implementation options for teto:

- **Host scheduler, GPU dispatch.** The host already reads the adaptive count
  map at publish boundaries. Add a compact per-tile error buffer and dispatch
  a tile list. This avoids changing the transport kernel's per-pixel loop.
- **GPU priority queue.** A compute pass sorts tiles into a work list; the
  transport dispatch uses an indirect tile count. More complex, but no host
  round-trip per batch.
- **Hybrid.** Host computes the tile priority once per display interval; the
  GPU runs several batches on that list before the next readback.

The first version should be host-driven and conservative: it only changes
**which** pixels receive extra samples, never the sample stream for a pixel
that is sampled. The existing adaptive contract (a pixel's first `n` samples
are identical to a fixed render) must be preserved.

### 4.4 What adaptive allocation cannot fix

If a feature has near-zero acceptance probability under the current
distribution, no scheduler will find it in reasonable time. A caustic that
requires a specific refraction chain and a specific dispersion band needs a
different estimator or an importance distribution. Adaptive allocation
amplifies a signal; it does not create one.

---

## 5. Family B — Better samples for the same distribution

Before changing the estimator, make the existing samples less correlated.

- **Stratified / low-discrepancy sequences.** A Sobol/Halton prefix or a
  blue-noise sequence for the first few dimensions (pixel jitter, lens, light
  selection, first bounce) reduces clumping. This is often a 10–30% variance
  win for almost no structural change.
- **Per-pixel decorrelation.** The current seed is
  `y*73856093 ^ x*19349663 ^ (sample_index*83492791 + 1)` (doc 08). It is
  deterministic and parity-friendly, but a hash-only sequence can show
  structured correlation in large flat regions. A Owen-scrambled Sobol or a
  PCG-based per-pixel stream is worth measuring.
- **Sample dimension reuse.** Reuse the same low-discrepancy point for
  correlated decisions (lens and pixel jitter) instead of drawing independent
  randoms, or deliberately decorrelate them. Which is right depends on the
  estimator; measure both.
- **Blue-noise dithering in the film resolve.** This does not reduce variance,
  but it makes low-spp noise less visually objectionable and interacts better
  with denoisers. It is a post/display choice, not a transport change.

Gates: CPU/GPU parity on the sample-count map and image; deterministic
same-input/same-output; no change to default-off goldens unless the sequence
is explicitly opted in.

---

## 6. Family C — Importance sampling

Importance sampling is the highest-leverage variance reduction because it
changes `sigma` directly while keeping the estimator unbiased (with the correct
pdf and MIS weights).

### 6.1 Current state

- Analytic/emissive light NEE uses a light table with a selection CDF
  (`select_light` in `kernels.metal`, CPU mirror in `render.cpp`).
- Environment NEE uses a **uniform sphere**:
  `pdf = 1/(4π)`, direction uniform in `z` and `phi`.
- The BSDF sample is cosine/GGX/mixture depending on the material.
- MIS is the balance heuristic (`p_light / (p_light + p_bsdf)`).
- Environment photons also use a uniform sphere.
- There is no HDRI luminance CDF, no path guiding, and no per-light voting
  (design/43 S1 remains open).

### 6.2 Environment importance sampling — design

This is the most valuable missing IS feature for sky/HDRI scenes, and it also
feeds the caustic map.

**Host-side CDF build.** For an equirectangular environment image:

1. Convert the image to luminance `L(u,v)` (linear RGB, Rec.709 weights).
2. Build a 2D distribution over `(u,v)` with the equirect solid-angle weight
   `sin(theta)`, where `theta = v * π`. A row `v` subtends
   `dω = sin(theta) * dtheta * dphi`; omitting the sine biases sampling toward
   the poles.
3. Optionally build a hierarchical/mip CDF for cheap conditional sampling:
   choose a row proportional to its total, then a column within the row.
4. Store a normalized CDF (float32) plus a total. For a 2k×1k HDRI, this is a
   few MB; build once per plan/light-domain change, not per frame.

**Sampling.** Given a uniform pair `(r1, r2)`:

```text
row    = binary_search(row_cdf, r1)
u      = binary_search(col_cdf[row], r2) / width
theta  = v * pi
phi    = u * 2*pi - pi
dir    = (sin(theta)*cos(phi), cos(theta), sin(theta)*sin(phi))
pdf_sa = L(dir) / (total * ...)   // exact form depends on the stored CDF
```

The pdf must be in **solid angle**, not in texel space. If the CDF stores
`p(u,v)`, then

```text
pdf_sa = p(u,v) / (2*pi^2 * sin(theta))
```

for the standard equirect parameterization. Getting this Jacobian wrong is the
classic environment-IS bug: the image gets darker or brighter toward the poles,
and the error is easy to miss in a noisy preview.

**MIS.** The environment NEE sample is balanced against the BSDF sample using
the same balance heuristic already used for analytic lights:

```text
w_env  = p_env / (p_env + p_bsdf)
w_bsdf = p_bsdf / (p_bsdf + p_env)
```

For a delta BSDF, the BSDF path owns the environment and NEE is skipped. For a
Lambert/GGX receiver, both estimators run and MIS removes the double count.

**Background vs lighting.** The environment stack (doc 62) resolves a different
record per aspect. The CDF should be built per environment layer/source that
can be hit by `indirect`, `reflection`, or `refraction`. A layer that only
claims `camera` does not need a lighting CDF. A black/unclaimed aspect returns
zero and should not consume a CDF sample.

**Procedural sky.** A procedural sky (sky/ground/horizon colors) can be sampled
analytically or with a small precomputed CDF. The analytic route is attractive
because the current procedural model is simple and the pdf is cheap:

- For a smooth `L(y)` with `y = cos(theta)`, build a 1D CDF in `y` or sample
  the dominant component. The exact choice depends on whether the sky is
  linear in `y`, a horizon blend, or a texture.
- If the procedural model changes often, build a tiny 64×32 CDF once per plan
  change and reuse it. It is negligible memory and keeps one sampling path for
  procedural and HDRI sources.

**Environment photons.** The caustic map's environment emission should use the
same CDF and the same solid-angle pdf. The current parallel-beam construction
uses a square of area `(2*margin)^2` and `flux = L_e * 4π * area / N_env`
(doc 36 §0.1). With importance sampling, the flux estimator becomes
`L_e(dir) / pdf_sa` times the beam area normalization. The beam construction
must be checked against the new distribution: a uniform-square beam is no
longer uniform in solid angle, so either:

- keep the uniform-square beam and importance-sample only the radiance lookup
  (limited win), or
- sample the beam origin/direction from the CDF and carry the correct
  solid-angle/pdf weight (larger win, more code).

The second is the real feature; the first is a safe intermediate.

**Gates:**

- **White furnace**: environment-only scene with constant radiance must keep
  the same mean under uniform vs CDF sampling. A pole-biased pdf shows up as a
  brightness gradient.
- **MIS energy**: environment NEE + BSDF gather with CDF vs uniform must agree
  within the existing spectral parity envelope at equal spp.
- **Variance**: on an HDRI with a small bright sun, CDF sampling reduces
  variance at equal spp; record the ratio and the wall-time cost of the CDF
  build.
- **Aspect isolation**: camera-only layers do not enter the lighting CDF;
  reflection/refraction aspects sample the correct layer.
- **Determinism/parity**: CPU and Metal use the same CDF layout and the same
  discrete inverse-CDF convention, or the gate is split into separate
  backends with a named tolerance.

### 6.3 Path guiding (later)

Path guiding learns a directional distribution for the *next* bounce from
previous samples. It is the natural next step for diffuse interiors and
multi-bounce caustics, but it is a large feature:

- a spatial structure (grid, hash grid, or tree),
- a directional distribution per cell (spherical harmonics, vMF mixture, or a
  learned model),
- training/update passes and a sampling/inversion path,
- bias control and a fallback when the guide is untrained.

It should wait until environment IS and adaptive scheduling have a measured
baseline. A bad guide is worse than uniform sampling because it adds bias and
can hide rare paths.

### 6.4 Light sampling and voting

The light table already has a selection CDF. The open opportunity is **dynamic
per-light importance** (design/43 S1): track which lights actually contribute
and reshape the selection probabilities. This is statistics, not a neural net.
It helps scenes with many lights of very different contributions, and it is a
good fit for the existing light-table ABI.

---

## 7. Family D — Path-space budgets and splitting

Doc 58 already defines per-bounce-class budgets and shaped Russian roulette.
The SPP-alternative framing adds:

- **Per-lobe sample budgets.** Instead of one camera ray split equally among
  lobes, give the dominant lobe more samples and the weak lobe fewer. For a
  glass cube, the refraction lobe that produces the caustic deserves more
  continuation rays than the Fresnel reflection lobe that misses it.
- **Path splitting only for high-value branches.** At a glass interface,
  tracing both reflection and refraction can beat doubling camera spp when the
  refraction branch is the interesting one. Bias is zero if weights are
  correct; variance can drop sharply. The cost is more rays per camera sample.
- **Russian roulette on contribution, not depth.** A path that is about to
  contribute a caustic should survive; a path with tiny throughput should die.
  The current shaped RR (`pathTerminationPower`) is a step in this direction;
  the next step is to include the environment/light contribution estimate in
  the continuation probability.
- **Bounce-class-aware adaptive allocation.** A pixel whose variance comes from
  specular/caustic transport needs a different budget from a diffuse pixel.
  The film could carry a per-pixel "dominant class" tag, and the scheduler
  could bias extra samples toward caustic-class pixels.

---

## 8. Family E — Reuse, resampling, and caching

These change the estimator rather than the sample count.

### 8.1 Spatiotemporal resampling (ReSTIR-shaped)

Reservoir resampling reuses light/environment samples across pixels and frames.
It can produce a large effective-spp multiplier for direct lighting, but it
needs:

- a reservoir per pixel (sample, weight, count),
- temporal reprojection with motion vectors and disocclusion tests,
- spatial reuse with a neighborhood,
- unbiased combination weights (or a documented bias cap).

For teto's live path, this is attractive for environment/direct lighting, but
it is a significant correctness surface. It should not be the first feature
after environment IS.

### 8.2 Neural radiance cache (NRC)

The CPU oracle has an NRC path (doc 43). It trains on path suffixes and caches
radiance. It can cut multi-bounce cost, but it is a learned component with its
own artifact/lifecycle and must not be in the correctness path. Keep it
explicitly opt-in and compare against a no-cache reference.

### 8.3 Irradiance/radiance caching

A world-space cache of diffuse irradiance can be effective for static scenes
and huge for animation, but it introduces bias and cache-popping. It is a
different product feature; not a quick SPP alternative.

### 8.4 Temporal accumulation

Already implicit in progressive mode: the film accumulates samples over time.
The next step is to make the *display* reuse less noisy history while sampling
continues, but that is denoise/temporal reprojection territory (see Family G),
not transport.

---

## 9. Family F — Caustics-specific estimators

This is where the screenshot lives.

### 9.1 Why camera spp is the wrong lever

A dispersion caustic requires a path to:

1. hit the glass at the right point,
2. refract through the right interface,
3. choose one of 8 wavelength bands,
4. exit through another interface,
5. land on the receiver, and
6. survive the receiver's BRDF sampling.

The combined acceptance probability is small. Doubling spp doubles the number
of attempts, but the estimator's variance is dominated by the rare successful
paths and their band-dependent weights. The caustic can look noisy at 4k spp
while the rest of the image is already clean.

### 9.2 Progressive photon mapping (SPPM)

SPPM is the canonical fix:

- Trace photons from lights/environment through the glass/dispersion state
  machine, depositing flux on receivers.
- At each camera hit, gather photons within a radius.
- Over time, shrink the radius (and/or increase the photon count) while
  accumulating the estimate, so the result converges to the true radiance.

A practical teto version:

```text
state per receiver (or per pixel):
    accumulated_flux
    accumulated_weight
    radius
    photon_count

for each progressive iteration:
    trace a fresh photon batch from the same CDF/importance distribution
    build the hash grid at the current radius
    for each camera pixel that has a caustic gather:
        gather photons within radius
        update flux/weight with the standard SPPM reduction
        shrink radius by a schedule (e.g. radius *= sqrt((N+alpha)/N))
    publish the accumulated estimate
```

The important properties:

- **The estimate improves with photon count and with iterations**, not just
  camera spp.
- **The radius reduction is a bias/convergence trade.** It must be exposed and
  gated; do not silently shrink to zero.
- **Dispersion bands** multiply the state (8 bands for the current policy).
  Keep per-band flux or treat the spectrum as a small vector; do not average
  bands before the gather.
- **Environment photons** should use the same environment CDF as NEE, with the
  correct solid-angle weight.
- **The beauty pass must not double-count** the transport the map owns. The
  existing de-dup (`after_diffuse` / `delta_since_diffuse`) is the seam.

### 9.3 Simpler intermediate: fixed radius, more photons

Before full SPPM, the current fixed-radius CPM can be improved by:

- increasing the photon budget for caustic pixels while reducing camera rays
  that never reach the caustic,
- adding a per-band photon count so rare bands are not starved,
- using a tighter radius for high-frequency dispersion and a wider radius for
  low-frequency,
- reusing photon map statistics across progressive batches instead of throwing
  them away every batch (the current OV3.5c rebuilds per batch for temporal
  correctness; an accumulate-only mode is a separate estimator with its own
  bias).

The last point is important: the per-batch rebuild was a deliberate fix for
frozen-map bias. Any reuse must be a new mode with a named bias and a gate, not
a silent change.

### 9.4 Dispersion-specific sampling

The current policy samples one of 8 wavelength bands at entry and carries it
through the medium. Alternatives:

- **Hero wavelength + MIS across bands** (spectral rendering): one path carries
  a hero wavelength and a small set of secondary wavelengths, with MIS weights.
  This reduces chromatic noise at the cost of more spectral state.
- **Band-importance sampling**: choose the band proportional to the
  material's dispersion/absorption contribution at that interface, and carry
  the selection pdf. This can help strongly dispersive glass without adding
  bands.
- **Spectral denoising**: denoise luminance and chroma separately, or use the
  band count as a guide. Do not denoise a spectral signal as if it were RGB
  without checking the reconstruction.

These are larger changes; the first step is to measure how much of the
caustic noise is **band-selection noise** versus geometric acceptance noise.

---

## 10. Family G — Reconstruction (denoise, temporal, upscale)

### 10.1 OIDN status

The immediate observed failure was not an OIDN algorithm bug: the sidecar
binary had no `libOpenImageDenoise` link and contained the string
`OIDN support was not compiled in`. The scene exported `Denoise` with
`method=oidn`, so every publish fell back to the bilateral filter.

The fix path is structural:

- install a pinned OIDN runtime (`scripts/fetch_oidn.sh`),
- make `build.sh` find the install in the renderer's `third_party` as well as
  the repository root,
- verify `otool -L build/tetopath` contains OIDN and `denoise_smoke` reports
  `oidn ...`,
- bundle the dylibs into the app and set the runtime search path.

No OIDN source modification is required for this project. It is a
build/packaging and status-reporting problem.

### 10.2 Progressive denoise semantics

Once OIDN is linked, the progressive path has several traps:

- **Denoise pacing.** The supervisor only runs the layer when the sample floor
  and interval allow it. In infinite mode there is no "terminal publish", so
  the floor/interval is the only trigger. The status must say `deferred (...)`
  rather than leaving a stale `oidn ...` label on a raw frame.
- **Guides must match the film.** OIDN's RT filter needs albedo/normal from the
  same publish. `aov_per_publish` resolves them at each progressive boundary;
  if `upscaled` or a region publish bypasses that, the filter must run
  color-only and say so.
- **Sample-count guide.** OIDN does not take a sample count directly, but the
  denoiser should receive a noise/confidence signal where possible. The
  existing `noise` AOV is the variance/SE estimate; using it as a guide or to
  blend strength would make low-spp regions cleaner without over-smoothing
  converged ones.
- **Strength is a blend, not a filter sigma.** `out = raw*(1-s) + denoised*s`.
  At `s=1` the result is fully OIDN; at `s=0` it is byte-identical raw. Do not
  reinterpret it as denoise strength in the filter itself.
- **Temporal stability.** OIDN is stateless in this integration, so a raw film
  that changes slightly between publishes can make the denoised result flicker.
  Gate frame-to-frame delta at increasing spp (doc 37 `denoise_temporal`).
- **Fireflies.** OIDN can spread a firefly into a blotch. A pre-denoise
  relative median clamp (doc 37 §5.3) is safer than asking the denoiser to
  invent a value, but it must stay off by default and be named.

### 10.3 Temporal reuse and upscaling

- **Temporal denoise** can reuse previous frames, but needs motion vectors,
  disocclusion masks, and a history-confidence term. It is a large feature and
  should not be mixed into the first OIDN fix.
- **Upscaling** (linear/MetalFX) is orthogonal. It reduces pixel count, not
  variance per pixel; pair it with denoise and a reference check.

### 10.4 What reconstruction cannot do

A denoiser cannot restore a caustic that the estimator never found. At very
low effective caustic spp, OIDN will produce a smooth, plausible, wrong blob.
The quality gate must compare against a high-spp or SPPM reference, not against
"looks clean".

---

## 11. Family H — Budget interface

The UI currently exposes `spp` and a quality slider whose top stop is
`infinite`. Alternatives:

- **Time budget**: render for N seconds, then stop. Honest for live work;
  requires a deterministic stop point for tests.
- **Error target**: stop when p95 relative SE (or tile error) is below a
  threshold. Maps directly to the adaptive/cinematic goal.
- **Region importance**: spend most samples in a user-selected rectangle or
  around the focal plane.
- **Quality target**: map a slider to a target noise level, and let the
  scheduler choose spp per region. The displayed "spp" becomes an average, not
  a promise.
- **Photon budget**: for caustic scenes, expose photons and radius alongside
  camera samples; otherwise the user has no control over the dominant noise
  source.

Whatever the interface, the status line must name the **actual** budget and
the **effective** work: e.g. `4.0k avg spp, 12k caustic spp, 1M photons,
radius 0.004, denoise oidn metal fast`.

---

## 12. Progressive infinite film refinement

### 12.1 Historical behavior (mode removed 2026-11-25)

Infinite mode used to set `refine_until_stopped`; the transport looped batches of 4
spp until stopped. The supervisor published on a cadence (200 ms for the
infinite profile), and denoise ran after the sample floor and interval. The
film was a running mean, so more samples improved it in expectation, but the
improvement was uniform and slow in caustic regions.

### 12.2 Proposed refinement state

Add a per-tile (or per-pixel) refinement record alongside the film:

```text
struct RefinementTile {
    float mean_lum;        // running mean
    float m2_lum;          // running variance accumulator
    uint  samples;         // actual per-pixel count (min or mean)
    float rel_error;       // sqrt(var/n)/mean, clamped
    uint  last_refined;    // generation/batch stamp
    uint  flags;           // caustic/edge/background hints
};
```

The scheduler uses `rel_error` and flags to choose work. The transport still
owns the sample stream; the scheduler only decides which tiles receive the next
batch. For a first cut, keep the film layout and add a separate side buffer.

### 12.3 Refinement loop

```text
while not stopped:
    if display interval elapsed:
        read tile error map (or a compact summary)
        choose K worst tiles + a small exploration set
        dispatch 4-spp batches on those tiles
        update error map
        publish if due
    else:
        dispatch next scheduled batch
```

The "exploration set" prevents starvation: always include some low-error tiles
so a new feature (camera move, light change) is discovered. On any camera or
light-domain change, reset the error map and the film (or use the existing
generation/restart contract).

### 12.4 Denoise interaction

Denoise should run on the current raw film at the publish cadence, not on every
batch. The denoised image is a display product; the raw film remains the
estimator. If the scheduler changes the sample density per tile, the denoiser
must know the per-pixel counts so it does not over-smooth a low-spp tile next
to a high-spp tile. The existing `noise` plane is the natural guide; OIDN's
`cleanAux` should stay false unless the guides are known clean.

### 12.5 Convergence and stop

For infinite mode the user stops manually, but the status should still report a
convergence estimate:

- p95 tile relative error,
- caustic-region error (if a caustic mask exists),
- average/effective spp,
- denoise backend and ms.

The existing `convergence_target`/`convergence_p95` machinery (supervisor) is a
good starting point; it already samples a tile grid and reports p95. Extending
it to drive the scheduler is the smallest step.

---

## 13. Environment importance sampling — worked details

This section expands §6.2 with the formulas and integration points.

### 13.1 Equirect parameterization

Given a direction `d`:

```text
u = atan2(d.z, d.x) / (2π) + 0.5
v = acos(clamp(d.y, -1, 1)) / π
theta = v * π
```

The solid-angle element is, with `u ∈ [0,1)`, `v ∈ [0,1]`:

```text
phi   = 2πu
theta = πv
dω    = sin(theta) * dtheta * dphi = 2π² * sin(theta) * du * dv
```

So if a discrete CDF gives `P(i,j) ≈ p(u,v) du dv`, the solid-angle pdf is:

```text
pdf_sa = p(u,v) / (2π² * sin(theta))
```

This is the factor to divide by. A common bug is to divide by `p(u,v)` alone,
which over-brightens the poles.

### 13.2 CDF construction

For a `W×H` image with linear luminance `L`:

```text
for j in rows:
    row_weight[j] = sum_i L[i,j] * sin(π * (j+0.5)/H)
    row_cdf[j] = cumulative(row_weight) / total
for each row j:
    col_weight[i] = L[i,j]
    col_cdf[j][i] = cumulative(col_weight) / row_total[j]
```

Sampling:

```text
r1, r2 = uniforms
j = lower_bound(row_cdf, r1)
i = lower_bound(col_cdf[j], r2)
u = (i + r2_residual) / W
v = (j + r1_residual) / H
```

For a cheaper build, use a coarse 256×128 CDF and bilinear-interpolate the
selection, but keep the pdf exact enough for the energy gate. A coarse CDF is a
bias; a fine CDF is memory. Start fine (e.g. 512×256) and measure.

### 13.3 Procedural sky

For the current `sky/ground/horizon` model, the radiance is a function of
`y = cos(theta)` only (no azimuth dependence) unless a horizon tint or
rotation breaks symmetry. The CDF can be 1D in `y`:

```text
p(y) ∝ L(y)          // y-space
pdf_sa = p(y) / (2π) // because dω = 2π dy for azimuthally symmetric
```

If the model has an azimuthal component, fall back to the 2D path. A rotation
of the environment is an azimuth shift; it does not change the CDF if the image
is rotated before the build, or it can be applied as a `phi` offset at lookup.

### 13.4 MIS and delta paths

- **Lambert / GGX / mixture receivers**: run environment NEE and BSDF sampling,
  combine with the balance heuristic.
- **Delta mirror / perfect refraction**: no environment NEE; the BSDF path
  owns the environment. The MIS weight is 1 for the BSDF sample.
- **Glass with finite roughness**: depends on whether the lobe has a finite
  density. If the lobe is modeled as delta, do not NEE against it.
- **Multiple environment layers**: each aspect resolves one layer. Build one
  CDF per layer that claims a lighting aspect. A camera-only layer's CDF is
  unused.

### 13.5 Caustic photons

For environment photons, the estimator is:

```text
pick direction w ~ p_env(w)
flux = L_e(w) / p_env(w) * (beam_area_normalization)
```

The current parallel-beam construction starts photons on a square of area
`(2*margin)^2` and uses `flux = L_e * 4π * area / N_env`. With importance
sampling, the `4π * L_e` term is replaced by `L_e(w)/p_env(w)`, and the beam
area normalization must be re-derived for the chosen origin distribution. If
the origin remains uniform on the square, the area factor stays; only the
direction/pdf part changes. This is the safe first implementation.

### 13.6 Gates

1. **Constant-radiance furnace**: uniform and CDF sampling agree in mean
   (within a small tolerance, at equal spp). A pole bias fails loudly.
2. **MIS energy**: NEE + BSDF with CDF agrees with the uniform path.
3. **Variance win**: on a synthetic HDRI with a small bright spot, CDF
   reduces variance at equal spp; record the ratio.
4. **Cost**: report CDF build ms and memory, sampled once per plan change.
5. **Aspect isolation**: camera-only layers do not contribute lighting.
6. **CPU/GPU parity**: same CDF or a named tolerance; deterministic build.
7. **Photon energy**: furnace with environment photons stays unbiased.

---

## 14. Dispersion caustics — a decision table

For the observed screenshot, rank the options by expected improvement per
implementation risk:

| Option | Expected effect on caustic noise | Risk | Notes |
|---|---|---|---|
| Link OIDN correctly | High apparent quality; no new caustic energy | Low | Immediate; verify guide/status |
| Environment IS | Medium–high for sky-driven caustics | Low–medium | CDF + pdf + MIS; also helps photons |
| Error-ordered infinite mode | Medium; stops wasting samples on flat areas | Medium | Needs tile error map and scheduler |
| More photons / fixed radius | Medium; directly attacks caustic estimator | Low | Tune budget and radius; measure bias |
| SPPM radius reduction | High; the right long-term fix | High | State, bias schedule, gates |
| Band-importance sampling | Medium for strongly dispersive glass | Medium | Requires spectral MIS/weights |
| Path splitting at glass | Medium–high | Medium | More rays, unbiased if weighted |
| Camera spp only | Low–medium; linear cost | Low | Worst value at 4k+ |
| Temporal denoise | High apparent quality | High | Motion vectors, ghosting, history |
| Upscaling | No variance reduction per pixel | Low | Orthogonal; pair with denoise |

The table is a hypothesis, not a measurement. The experiment plan in §16 is
how it becomes evidence.

---

## 15. OIDN: why "broken" was a build problem

Recorded here because the same symptom will recur:

- The live sidecar is `renderer/tetopath/build/tetopath`, not the `.app`.
- A build can succeed with `TETOPATH_HAVE_OIDN=0` and still ship a working
  binary; `denoise_apply` then returns `"OIDN support was not compiled in"` and
  `post.cpp` falls back to the bilateral filter.
- The scene item still says `method=oidn`; the UI still shows OIDN. Nothing in
  the image or the status necessarily says "fallback" unless the denoise status
  line is visible.
- `otool -L` and `strings` are the fast checks:
  `otool -L build/tetopath | grep -i oidn` and
  `strings build/tetopath | grep -i 'OIDN support'`.

The structural fix:

1. `scripts/fetch_oidn.sh` installs the pinned release under
   `renderer/tetopath/third_party/oidn-<version>.<arch>.<os>`.
2. `build.sh` searches the renderer's `third_party` and the repository root.
3. `denoise_smoke` must print `OIDN ...` (not `bilateral fallback`) when the
   install is present.
4. The app bundle copies the dylibs and sets the runtime search path; the bare
   build tree uses `DYLD_LIBRARY_PATH` (already handled by the Rust renderer
   wrapper for the `.app` layout).
5. Status must distinguish `oidn`, `atrous`, `bilateral fallback`, and
   `disabled (<reason>)` in every publish, including infinite mode.

No OIDN source modification is needed. The only OIDN-specific design choices
are the guide pair, quality/device, and the blend semantics.

---

## 16. Experiment plan

Every alternative must be compared at **equal wall time** against a high-spp
reference, not at equal spp. Use the doc-22 method: prediction at `N` vs an
independent `N_ref` with a disjoint sample offset.

Suggested scenes:

1. **Flat + HDRI**: a diffuse plane lit by a small bright environment spot.
   Measures environment IS and denoise.
2. **Glass cube, no dispersion**: measures caustic estimator and MIS.
3. **Dispersion cube**: the observed case; measures band noise and SPPM.
4. **Interior multi-bounce**: measures path budgets, RR, and adaptive.
5. **Live camera move**: measures restart, guides, and temporal stability.

Metrics:

- relative RMSE vs reference,
- variance in flat/caustic/edge masks,
- p95 tile error,
- time to reach a target error,
- denoise frame-to-frame delta,
- GPU ms per batch and per publish,
- CDF/photon build ms and memory.

Report a table like:

| Strategy | spp / photons | Wall | relRMSE | Caustic RMSE | Edge error | Denoise |
|---|---:|---:|---:|---:|---:|---|
| uniform 64 | 64 | t | ... | ... | ... | off |
| uniform 256 | 256 | 4t | ... | ... | ... | off |
| adaptive | avg ... | t | ... | ... | ... | off |
| env CDF | 64 | 1.1t | ... | ... | ... | off |
| env CDF + OIDN | 64 | 1.2t | ... | ... | ... | oidn |
| CPM fixed radius | ... | ... | ... | ... | ... | off |
| SPPM | ... | ... | ... | ... | ... | off |

If a strategy reduces variance but increases reference error (bias), it fails.
If it only looks better after denoise, report the raw and denoised columns
separately.

---

## 17. Recommended roadmap

### Phase 0 — Restore the baseline (immediate) — landed

- [x] OIDN install/build/link; `scripts/fetch_oidn.sh` installs the pinned
      runtime and `build.sh` links it. Verified with
      `otool -L build/tetopath | grep -i oidn` and `build/denoise_smoke`:
      `OIDN compiled in`, `metal fast`, `cpu fast`, 33 checks.
- [x] The live status always names the actual denoise backend in infinite mode
      (`oidn …`, `bilateral fallback: …`, `off`, `deferred (…)`); the deferred
      labels are in `supervisor.cpp` and cover the sample floor, the denoise
      interval, and the terminal-only policy.
- [x] `denoise_smoke` asserts the post path reports `oidn …` whenever OIDN is
      compiled in, so a silent fallback to the bilateral filter fails the gate.

### Phase 1 — Cheap variance wins (low risk) — landed

- [x] Environment luminance CDF for procedural sky/HDRI, built at 256×128 with
      the `sin(theta)` solid-angle weight. `include/tetopath/environment.h`
      plus `src/core/render.cpp` hold the shared builder; sample and pdf use
      `pdf_sa = luminance(cell) / total`.
- [x] MIS: environment NEE, the BSDF gather's balance-heuristic weight, and
      the caustic map's environment photons all consume the same CDF.
- [x] Same CDF for environment photons: the direction is CDF-sampled and the
      parallel-beam flux becomes `L/pdf * area / N`; the uniform beam origin
      and area normalization are unchanged.
- [x] Gates in `environment_stack_smoke`: constant-radiance density
      normalization, unbiased importance estimate with zero variance, HDRI
      spot concentration, and importance variance strictly below uniform.
      End-to-end `demo` means with IS on/off agree to ~0.01% at 64 spp on
      Metal.
- [x] Opt-in via `--environment-is` (CLI/bench); live profiles enable it by
      default because it is unbiased and only changes variance. Golden/CLI
      default renders keep the historical uniform sphere and RNG stream.

### Phase 1b — Measured remaining work

- [ ] Equal-wall-time HDRI variance table (build ms, memory, variance ratio).
- [x] GPU/CPU parity gate with the flag enabled: `gpu_parity` now renders the
      demo scene with `environment_is` on/off on both backends. The gate checks
      that the flag changes the Metal sample stream, that the IS mean matches
      the uniform mean on each backend, and that CPU/Metal agree (they are
      bit-identical on this scene). Note the arm uses named Diffuse materials:
      the balance heuristic only consumes the CDF where MIS is valid, so an
      inline material with roughness < 1 (resolved to `kMaterialSpecular`)
      takes the gather-only path and the flag is inert.
- [ ] Higher-resolution or hierarchical CDF for very small HDRI suns.

### Phase 2 — Infinite mode allocator

- [ ] Tile-level error map derived from the existing adaptive state.
- [ ] Host scheduler chooses the worst K tiles for the next 4-spp batches.
- [ ] Exploration set and reset-on-generation-change.
- [ ] Status: average spp, p95 tile error, caustic-region error.
- [ ] Gate: the scheduler never changes a sampled pixel's stream; final image
      is a valid unbiased estimate (within the adaptive contract).

### Phase 3 — Caustic estimator

- [ ] Measure band-selection vs geometric acceptance noise.
- [ ] Tune fixed-radius CPM photon budget/radius per band.
- [ ] Prototype SPPM radius reduction on the CPU oracle first.
- [ ] Gate against a high-photon reference; report bias and convergence.

### Phase 4 — Reconstruction and reuse

- [ ] OIDN sample/noise-guided strength (per-pixel blend) gated.
- [ ] Temporal denoise only after motion vectors exist.
- [ ] ReSTIR-style reuse only after environment IS and SPPM baselines exist.

---

## 18. Non-goals / cautions

- Do not call a denoised image "converged". The raw film is the estimator.
- Do not silently switch estimators or sampling distributions. Name the
  strategy in the status line.
- Do not tune the default image to make a denoise curve look better.
- Do not add a second third-party denoiser until OIDN is reliably linked and
  measured.
- Do not let adaptive sampling starve a new feature after a camera/light
  change; reset or explore.
- Do not add path guiding or NRC before there is a measured baseline; a bad
  guide is worse than uniform sampling.
- Do not multiply dispersion bands by 8 in the caustic state without a memory
  budget; measure first.

---

## 19. Open questions

1. **What is the dominant noise source in the observed dispersion frame?**
   Geometric caustic acceptance, band selection, environment sampling, or
   denoise absence? Measure before choosing SPPM.
2. **Historical: should infinite mode have had a user-facing target error**
   instead of a sample count? The mode was removed, so this is a question for
   any future bounded-quality reintroduction.
3. **Tile vs per-pixel scheduling**: what tile size keeps caustic outliers
   visible without excessive dispatch overhead?
4. **Environment CDF resolution**: 512×256 vs full HDRI; what is the memory /
   bias trade at the target resolutions?
5. **Photon map accumulation**: can SPPM reuse statistics across batches
   without reintroducing the frozen-map bias OV3.5c fixed? What is the gate?
6. **Denoise guide quality**: are primary-hit albedo/normal good enough for a
   dispersion caustic, or does the RT filter need a first-diffuse-bounce guide
   (doc 37 open question 2)?
7. **Spectral noise**: is hero-wavelength MIS worth the state growth for the
   current 8-band policy?
8. **CPU oracle scope**: which of these features must exist on the CPU oracle
   for parity, and which are explicitly GPU-only with a named gate?

---

## 20. Appendix — formulas and pseudo-code

### 20.1 Relative standard error

```text
mean = sum_i L_i / n
var  = max(0, sum_i L_i^2 / n - mean^2)
se   = sqrt(var / n)
rel  = se / max(mean, eps)
```

### 20.2 Environment equirect pdf

```text
theta = v * pi
pdf_sa = p_uv / (2 * pi^2 * sin(theta))
```

### 20.3 Balance heuristic

```text
w_env  = p_env  / (p_env + p_bsdf)
w_bsdf = p_bsdf / (p_bsdf + p_env)
```

### 20.4 Adaptive tile scheduler

```text
struct Tile { float mean; float m2; int n; float err; };
update(tile, L):
    tile.n += 1
    delta = L - tile.mean
    tile.mean += delta / tile.n
    tile.m2 += delta * (L - tile.mean)
    tile.err = sqrt(max(0, tile.m2 / (tile.n - 1)) / tile.n) /
               max(tile.mean, eps)

schedule(tiles, K):
    sort tiles by err descending
    return first K tiles, plus a small random exploration sample
```

### 20.5 SPPM reduction sketch

```text
// per receiver state
N += alpha * M              // accumulated photon count
R  = R * sqrt(N / (N + alpha * M))  // radius reduction (schedule-dependent)
tau = (tau + Phi * f) * (N_new / N_old)  // standard SPPM flux update
```

The exact update depends on the chosen SPPM variant; the point is that the
radius and the accumulated flux are state, and the estimator improves with
iterations rather than with camera spp alone.
