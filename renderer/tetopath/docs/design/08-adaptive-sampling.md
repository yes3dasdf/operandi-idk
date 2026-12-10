# 08 — Adaptive sampling and the variance gate

**Status:** implemented 2026-10-27 (Phase 4c).
**Sources:** `../architecture/03-kernel-controls.md` §1/§3 (adaptive-sampling
knob family), `../architecture/05-render-core.md` §2 (variance gate in the
accumulate stage), `03-kernelplan.md` §6 (sample stream), `07-parity-roadmap.md`
§4 rule 5 (the gate this page defines), our own Phase 1–4 reference loop.

This page freezes the adaptive-sampling slice. It is a *transport scheduling*
feature, not a new transport: the sample stream, camera ray, intersection,
shading, direct-light decision, and AOV payloads are unchanged. The only new
decision is **how many of the requested samples a pixel actually receives**.

## 1. Knobs

Three `KernelSettings` channels are realized. The names are tetopath's own; the
structure follows the adaptive-sampling family in
`../architecture/03-kernel-controls.md`.

| Channel | Type | Default | Accepted | Effect |
|---|---|---|---|---|
| `adaptive` | bool | `false` | — | enable the per-pixel variance gate |
| `adaptiveStrength` | percent | `0.33` | `(0, 1]` | target relative standard error of luminance |
| `adaptiveMinSamples` | int | `16` | `2..1,000,000` | samples every pixel receives before the gate is allowed to stop it |

`adaptive` defaults **off** in the scene parser so every Phase 1–4 image and
gate stays byte-identical until a scene or the CLI opts in. The reference
product's default-on setting is recorded as structural evidence; tetopath keeps
the switch off until the live view makes early convergence the point. The
built-in demo scene explicitly sets `adaptive: true`, so the showcase exercises
the feature.

`adaptiveStrength` is a *target*, not a fixed sample count: a larger value
accepts noisier pixels and therefore stops earlier. `adaptiveMinSamples` is a
hard floor; a budget below it makes the gate inert.

The reference's `adaptivePixelGroup` and `adaptiveExposure` knobs stay
**reserved**. They are not read in this slice; the generic scene parser keeps
unknown channels, but they never alter the gate or map to a different
behavior. The closed realized knob set is the three rows above.

Validation is loud, matching the material/post contract:

- `adaptiveStrength <= 0` or `> 1` → plan error;
- `adaptiveMinSamples < 2` or `> 1,000,000` → plan error;
- no silent fallback to a fixed budget or a different threshold.

## 2. Variance statistic

For each pixel, after `n` samples, let `L_i` be the Rec.709 luminance of the
sample's path radiance:

```
L_i  = 0.2126 R_i + 0.7152 G_i + 0.0722 B_i
mean = sum(L_i) / n
var  = max(0, sum(L_i^2) / n - mean^2)
se   = sqrt(var / n)                 // standard error of the mean
```

The pixel is converged when

```
n >= adaptiveMinSamples  and  se <= adaptiveStrength * mean
```

with the boundary case `mean <= 0` converged only when `var == 0`. In words:
the estimate of the pixel's mean luminance is within the requested relative
standard error. This is a luminance gate; chroma noise is not separately
weighted. A per-channel or perceptual metric is a future, deliberately visible
change, not a hidden variant of this rule.

The gate is evaluated **after** each sample, never before the first one, and
only up to the requested `spp` budget. A pixel can therefore receive between
`min(adaptiveMinSamples, spp)` and `spp` samples. The requested budget remains
the cap; adaptive sampling never adds samples.

## 3. Sample stream

The existing sampling contract is unchanged:

```
seed = y*73856093 ^ x*19349663 ^ (sample_index*83492791 + 1)
```

`sample_index` is the absolute index in the requested budget. Early stopping
removes *future* samples only; it never renumbers the samples a pixel did take.
Consequently:

- a pixel that stops after `n` samples has exactly the same first `n` samples
  as a fixed render of the same budget;
- adaptive and fixed renders agree on every sample that both paths take;
- the progressive path (up to four samples per pass) and the one-shot path
  make the same decisions because they evaluate the same running sums after
  the same absolute sample index.

This is the property the CPU/GPU gate checks: **the sample-count map**, not
merely the image, must agree.

## 4. CPU reference

`render_core` keeps the per-pixel loop but adds:

- `count`, `sum_lum`, `sumsq_lum` (double);
- the convergence check after each sample once `count >= min`;
- `break` when converged;
- division of beauty by `count` instead of the uniform `spp`;
- per-pixel counts for AOV resolve.

AOV writes are unchanged: normal/depth/albedo accumulate per sample and divide
by that pixel's count; material remains the first global sample's categorical
slot. Because the first sample always runs, material is never skipped.

`RenderStats` reports the requested budget (`spp`), the actual total
(`samples`), the actual minimum/maximum per-pixel counts, and the per-pixel
count map when the gate is enabled.

## 5. Metal contract

The fused `render_sample` kernel gains the same gate. `Frame` grows to 256
bytes with the screen reciprocal and one `float4`:

```
float2 inv_res;   // 1/width, 1/height
float4 adaptive;  // x enable, y strength, z min samples, w reserved
```

A twelfth binding carries one `float4` of state per pixel:

```
float4 adaptive_state;  // x sum(L), y sum(L^2), z count, w converged (0/1)
```

The host always binds it; when `adaptive` is disabled it binds a dummy and the
kernel never touches it. The kernel:

1. reads the pixel state;
2. skips the sample loop entirely when `w != 0`;
3. accumulates the normal path radiance and the luminance sums;
4. evaluates the same convergence rule after each sample;
5. writes the state back before returning.

The progressive dispatch batches up to four samples per pass, so the state
carries the running sums between passes. The one-shot dispatch evaluates the
rule inside its sample loop. Both stop at the same count. The host normalizes the film by
the per-pixel count and stops the progressive loop early when every pixel has
converged (the callback still reports the requested budget as the cap).

The AOV resolve takes the per-pixel count array, so adaptive renders do not
divide data passes by a budget that some pixels never used. With the gate off
the count array is uniform and the result is identical to the Phase 4b path.

## 6. CLI and app surface

```
tetopath render|demo|materials ... [--adaptive]
     [--adaptive-strength X] [--adaptive-min N]
```

- `--adaptive` enables the gate; `--adaptive-strength` and `--adaptive-min`
  write the knobs (they do not enable the gate by themselves).
- The output line reports the actual sample total; when the gate is active it
  also reports the min..max per-pixel range.
- The app's demo scene already opts in. The progressive title shows the pass
  budget while rendering; when the run finishes it switches to a `done` title
  with the actual min..max sample range, so an early-stopped render does not
  look stuck below the cap.

## 7. Gates

`tests/adaptive_smoke.cpp` (CPU + CLI):

- plan validation for strength/min ranges;
- gate off → every pixel gets exactly `spp`, total `W*H*spp`;
- gate on → every count in `[min, spp]`, at least one pixel below `spp`;
- a tighter strength (or a higher minimum) does not reduce total work;
- AOV resolve uses per-pixel counts (background/depth/normal invariants);
- CLI `--adaptive` writes a valid TGA.

`tests/gpu_parity.cpp` adds:

- adaptive beauty parity on an analytic scene and on a mesh/BVH scene, each
  with a clearly noisy and a clearly flat region;
- **exact** sample-count-map equality between CPU and GPU (categorical rule;
  no mean tolerance);
- progressive adaptive counts and beauty matching one-shot;
- adaptive AOV parity with per-pixel resolve.

The count map is categorical. If a future change makes a threshold decision
depend on float rounding at the boundary, the test must expose it as a real
mismatch rather than hide it behind a percentage budget. The current scenes
are chosen so the converged/unconverged regions are far from the threshold.

## Open questions

- Is luminance the right scalar for the gate, or should it be a perceptual /
  max-channel metric? A change needs a new gate and a visible tolerance reset.
- Should `adaptivePixelGroup` group pixels for a cheaper, less noisy decision?
  The reference exposes a pixel-group enum; tetopath has not decoded its values and
  will not guess.
- Should the progressive loop report the *last dispatched* pass or the
  requested cap in the callback's `passes` argument? The current contract keeps
  the cap, so consumers can size progress UI once.
- Adaptive sampling currently gates only the beauty transport. Per-pass sample
  budgets and the info-channel split remain separate reserved work
  (`06-aov-pass-plan.md`, `07-parity-roadmap.md`).
