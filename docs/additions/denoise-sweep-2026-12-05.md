# Denoise sweep (2026-12-05)

The Q3 comparison artifact for the tetopath Preview: how each denoise arm
trades error for time at 1, 4 and 16 samples. It is a curve, not a verdict,
and it also covers the Q3b fix that made the engine's own denoise reach the
linear film the Preview displays.

## Method

`denoise_sweep` in `crates/operandi-tetopath/src/preview.rs` renders a unit
cube with the studio sky on the Metal backend at 128×128, then repeats the
render with:

| Arm | Packet |
|---|---|
| off | no `Denoise` layer |
| auto | `Denoise` layer, `method = "auto"` |
| metalfx | `Denoise` layer, `method = "metalfx"` |

The reference is a 256-sample raw render of the same scene. RMSE is over
linear RGB, so it measures Monte Carlo error (and any filter bias) rather
than a display transform. Wall time covers scene translation, plan build and
the render, not just the filter.

Run it:

```bash
cargo test --release -p operandi-tetopath --features tetopath -- \
  denoise_sweep --ignored --nocapture
```

## Results

Environment: Apple M4, macOS 26.7.3, Metal backend, `operandi-pin-2026-12-04`
with the vendored build (no OpenImageDenoise, so `auto` is tetopath's
bilateral floor).

| spp | arm | denoise status | ms | RMSE (linear RGB) |
|---:|---|---|---:|---:|
| 1 | off | off | 2.6 | 0.010987 |
| 1 | auto | bilateral fallback: OIDN support was not compiled in | 2.6 | 0.009271 |
| 1 | metalfx | metalfx | 255.3 | 0.010409 |
| 4 | off | off | 2.4 | 0.008962 |
| 4 | auto | bilateral fallback: OIDN support was not compiled in | 2.6 | 0.007910 |
| 4 | metalfx | metalfx | 3.7 | 0.010028 |
| 16 | off | off | 5.4 | 0.006827 |
| 16 | auto | bilateral fallback: OIDN support was not compiled in | 5.2 | 0.006432 |
| 16 | metalfx | metalfx | 8.2 | 0.009108 |

The 1-spp MetalFX time includes its one-time setup (about 1.5 s in a cold
process); later samples cost single-digit milliseconds.

## What the numbers say

- **`auto` now improves the film the Preview shows.** The first run of this
  probe had `auto` byte-identical to `off`, because tetopath's
  bilateral/OIDN/atrous denoise was a display-stage post while the linear
  film snapshot was raw unless MetalFX ran. Q3b closed that gap: tetopath
  keeps the post stack's linear output before exposure and the display encode
  (`SupervisorConfig::post_linear_film`, set by Operandi's bridge), so the
  Preview keeps its own EV/ACES/LUT and still sees the filtered film. The
  bilateral floor cuts error by 16% at 1 spp, 12% at 4 spp and 6% at 16 spp
  for 0.0-0.2 ms.
- **MetalFX reaches the film** (it denoises the raw film itself and the
  snapshot serves `metalfx_film`/the post linear film). It helps at 1 spp
  (0.0104 vs 0.0110) and is slightly worse at 4 and 16 spp (0.0100 vs 0.0090,
  0.0091 vs 0.0068). A static camera with no motion vectors is the worst case
  for a temporal filter, so this is the engine's E2/E3 question
  (`docs/denoise-options.md`), not a reason to drop the arm. It is also why
  the sweep reports rather than asserts a threshold.

## Limits

- OIDN is a build-time option (`third_party/oidn`); the vendored snapshot
  does not carry it, so this sweep cannot compare OIDN against MetalFX. The
  `auto` row measures the bilateral floor; a build with OIDN filters the same
  linear film and should lower these numbers further.
- A static camera keeps MetalFX's temporal history simple; a moving camera
  and the temporal-stability metric are tetopath's E3 work
  (`docs/denoise-options.md` §6).
- The scene is one cube and one sky. A textured/shadowed scene would show
  the filters' edge behaviour better; add one if a decision depends on it.
