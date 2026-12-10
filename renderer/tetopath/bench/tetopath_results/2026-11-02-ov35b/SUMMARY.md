# OV3.5b — caustic radius sweep (2026-11-02)

First recorded radius sweep for the production caustic photon map, as required
by `docs/design/36-refractive-caustics.md` §8. This is a quality artifact, not a
speed claim and not a default change.

## Method

- Fixture: `caustic_lab_scene(true, 0.0)` — glass sphere (`ior` 1.5,
  `transmission` 1), Lambert floor, one area light, no environment emitter.
- Film: raw linear CPU oracle, 96×72, 64 spp, 8 photon bounces.
- Reference: 4,194,304 photons at radius scale `0.004`, sample offset
  `1 << 40` so its photon and camera streams are independent of the sweep rows.
- Sweep: 1,048,576 photons at radius scales `0.001`, `0.002`, `0.004`,
  `0.008`, sample offset `0`.
- Band: image x 30–66, y 48–70 (the same band `gpu_parity` uses for the
  existence gate).
- Tool: `build/caustic_quality` (source
  `tests/caustic_quality.cpp`); raw rows in `radius_sweep.csv`.

## Results

| radius scale | band mean | bias | RMSE | rel. RMSE | bias-corrected noise |
|---:|---:|---:|---:|---:|---:|
| 0.001 | 0.536010 | −0.001574 | 0.122386 | 0.2277 | 0.122376 |
| 0.002 | 0.536779 | −0.000805 | 0.093396 | 0.1737 | 0.093392 |
| 0.004 | 0.537692 | +0.000107 | 0.080326 | 0.1494 | 0.080326 |
| 0.008 | 0.536490 | −0.001094 | 0.064127 | 0.1193 | 0.064117 |

Reference band mean: `0.537584` (368,426 deposits, 441.72 ms build).
Sweep rows: 91,715 deposits each, ~105 ms build at 1M photons.

## Reading

- Every radius reproduces the band mean within ±0.3%; the band is broad enough
  that a 2× radius change does not move its mean. The sweep therefore does not
  justify a new default by bias alone.
- Per-pixel error falls monotonically with radius (`0.1224` → `0.0641`); larger
  radii pool more photons and cut variance. The cost is blur, which this band
  statistic does not expose, so the sweep is not a licence to widen the radius.
- The default stays `caustic_radius_scale = 0.004`. A radius decision needs a
  peak/hotspot metric in addition to the band mean, and that metric is not part
  of this artifact.

## Caveats

- CPU oracle only. The Metal estimator uses the same radius and gather
  normalization, but this artifact does not measure its variance.
- 64 spp is enough to rank radii here, not to claim converged caustics; no
  variance reduction (SPPM) is in scope.
- No timing comparison is recorded: OV3.5b adds environment emission only when
  the sky/HDRI emits, and this fixture has no environment emitter.
