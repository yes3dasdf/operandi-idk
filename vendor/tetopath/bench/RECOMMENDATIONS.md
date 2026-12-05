# Recommendations

Derived from the audit in [`FINDINGS.md`](FINDINGS.md). Priorities are ordered by
risk and expected payoff for this lab, not by implementation effort.

---

## 1. Protect correctness first

### 1.1 Keep the CPU oracle and MSL estimator in lockstep

Every estimator/BSDF change must land in both `pt_kernels_common.h` and
`pt_cpu.cpp` in the same commit, followed by a validation run. The inverted
metallic Fresnel bug survived because the two implementations agreed with each
other while both were physically wrong; agreement alone is not correctness.

Recommended gate:

```sh
cd bench/pathtracer
./run.sh

for scene in cornell simple complex lights; do
  for arch in mega wavefront hybrid; do
    for backend in sw hw; do
      ./build/ptbench --metallib build/pt.metallib \
        --scene "$scene" --arch "$arch" --backend "$backend" \
        --shadow "$([ "$arch" = wavefront ] && echo split || echo inline)" \
        --width 160 --height 90 --spp 16 --bounces 5 \
        --validate --no-save --vcsv /tmp/validation.csv
    done
  done
done
```

Acceptance thresholds used by this audit:

- GPU-vs-CPU PSNR ≥ 95 dB on every row.
- Architecture-vs-mega-sw PSNR ≥ 95 dB on every row (or the `999.00`
  identical marker).
- Software hashes identical across architectures.
- Hardware hashes identical across architectures.
- `--check-bvh` reports zero for `missing`, `dup`, `badChild`, `badBounds`,
  `badRange`, and `escape`.

### 1.2 Add a golden-image regression test

The current lab reports hashes but does not fail on a changed software image
unless two architectures disagree with each other. Add a small golden set:

| Scene | Seed | spp | bounces | Size | SW hash (current build) |
|---|---:|---:|---:|---|---:|
| cornell | 7 | 2 | 3 | 640×360 | `13456437888973310857` |
| simple | 7 | 2 | 3 | 640×360 | `8502769224886327798` |
| complex | 7 | 2 | 3 | 640×360 | `10231494737142053579` |
| lights | 7 | 2 | 3 | 640×360 | `15195608700257305021` |

Hardware hashes for the same rows are
`15983897799856913330`, `8680450636282626144`, `11689228292564348596`, and
`8667645411717263990`. Treat SW hashes as the portable gate; HW hashes depend
on the GPU and driver. Any intentional rendering change must update the golden
values and the preserved baseline together.

Do not use these hashes after changing `leaf`, `spd`, spp, bounces, seed, or the
GPU toolchain; see [`THINGS_TO_AVOID.md`](THINGS_TO_AVOID.md).

### 1.3 Add a Fresnel unit test

The rendering bug was easy to miss because the image still looked plausible.
Add a direct BSDF test (host-side) that checks the metallic response at normal
and grazing incidence:

```text
normal incidence (cos theta = 1): Fv == albedo
grazing incidence (cos theta -> 0): Fv -> 1
```

Also test a dielectric branch separately: normal-incidence reflectance should
be approximately `((ior-1)/(ior+1))^2` (0.04 for ior 1.5), not the metal
formula. This catches both the original inversion and future copy/paste errors.

### 1.4 Test the CLI as part of the lab

The crashes and silent fallbacks were all reachable from ordinary typos. Add a
small shell test that asserts:

- Invalid scenes, zero/negative dimensions, zero spp/bounces/runs, unsupported
  `--spd`/tile/lights/shadow combinations exit with status 2.
- Non-numeric tokens (`--spp 1.5`, `--width abc`) exit with status 2.
- Oversized tile shapes (`--tilex 1024 --tiley 1024`) exit with status 2
  instead of being silently clamped.
- A valid tiny render exits 0.
- `summarize.py` exits 1 when a hash is corrupted, and `bench.sh` propagates
  that failure.

`FINDINGS.md` §8 contains ready-to-use commands.

---

## 2. Make the benchmark trustworthy

### 2.1 Keep the prewarm and add interleaved repeats

The harness now prewarms with 40 unmeasured runs. That fixed the worst
first-row bias, but absolute times still move with GPU clock state and external
contention. For any claim that matters:

1. Prewarm once.
2. Run the configs in an interleaved order (A, B, C, A, B, C, ...).
3. Repeat the whole matrix at least three times.
4. Report the median of per-repeat medians, plus min/max or standard deviation.

An interleaved run used for `FINDINGS.md` is preserved in
`results/interleaved_640x360_spp2_b3.jsonl`. Consider adding a `REPEATS=3` mode
to `bench.sh` so this is one command instead of a shell loop, and write the
repeat index into the JSON/CSV.

### 2.2 Add time-based warmup

`--warmup N` counts full renders, not milliseconds. At 640×360/2 spp, two
renders are a few milliseconds and do not reliably leave the low-power clock
state. Either:

- add `--warmup-ms N` and loop until the wall-clock budget is exhausted, or
- document that `--warmup` is "iterations, not time" and require a prewarm
  pass for benchmark claims.

The current 40-run prewarm is a workaround; a time-based budget is more robust
across resolutions and architectures.

### 2.3 Report ranges, not just medians

The CSV already stores `gpu_ms_min`, `gpu_ms_max`, `gpu_ms_sd`, and
`gpu_ms_runs`. The summary prints only median and sd. Add min/max to the
summary table, and flag cells where `max/min` exceeds, say, 1.25×. Those cells
need more samples before they are used for a speedup claim.

### 2.4 Separate "best-case kernel time" from "typical"

Use:

- `gpu_ms_min` for the best uncontended kernel time (useful for optimization
  comparisons).
- `gpu_ms_median` for the typical end-to-end command-buffer time (useful for
  user-facing performance).

Do not mix the two in one table. State which one is quoted.

### 2.5 Keep results immutable and dated

The canonical suite overwrites `results/`. That is convenient for iteration but
bad for history. Keep the current layout for quick runs, but for a reported
result copy the CSV/JSONL/validation/stages into a dated directory (the
pre-fix baseline is already in `baseline_2026-10-28/`). Include:

- git commit (if the bench tree is committed),
- device name and GPU family,
- macOS and Metal toolchain versions,
- build flags (`PT_FAST_MATH`),
- whether the prewarm and interleaving were used.

`build.txt` currently records date and build milliseconds; add the toolchain
and device probe output.

### 2.6 Record the scene and estimator version

Hashes are only meaningful with the scene code and BSDF version. The Fresnel
fix changed every hash; the preserved baseline is intentionally stale. Add a
short `SCENE_VERSION`/`ESTIMATOR_VERSION` string to the JSON row (or a hash of
the relevant sources) so a future reader can tell why a hash changed.

---

## 3. Performance work, in priority order

The measured baseline is clear: **mega + hardware RT + inline shadows** wins
every scene at 640×360/2 spp/3 bounces. Optimize that path first. Do not spend
time tuning wavefront unless the goal is to study scheduling architectures.

### 3.1 Measure megakernel occupancy and stalls

The megakernel's advantage is no per-bounce dispatch and register/local path
state. The next question is whether it is occupancy-limited, latency-limited,
or instruction-limited. Use Metal System Trace / the GPU counters available on
this device to inspect:

- occupancy and register usage of `pt_mega`,
- SIMD-group divergence by material type,
- memory stalls on BVH/acceleration-structure traversal,
- instruction mix in the BSDF and shadow ray.

The device supports timestamp sampling at stage boundaries only; use the
profiler for coarse attribution and Metal System Trace for kernel-level detail.

### 3.2 Reduce megakernel state and divergence

Hypotheses worth testing, in order:

1. **Shrink the live path state.** `PathStep` carries many fields even when the
   next bounce only needs a subset. Keep the hot loop's state in registers and
   avoid returning/copying a large struct from `stepPath`.
2. **Specialize material handling.** The current megakernel branches on
   `type` per hit. If rough metal, diffuse, and glass paths have very different
   register/instruction needs, try a switch with smaller scoped code paths, or
   a separate kernel only for the minority material if measurements show
   divergence dominates.
3. **Reduce shadow-ray work.** Inline shadows already beat split shadows. Try
   early-outs for zero-contribution NEE, and skip shadow rays when the BSDF
   weight or light contribution is below a threshold (with a documented bias
   trade-off).
4. **Test threadgroup sizes 64/128/256 per scene.** The M4 reports
   `threadExecutionWidth=32`; 64 was slightly better in one sweep, 128 in
   another. Do not adopt a new default without interleaved repeats.
5. **Test 2-D tiles per resolution.** `--tilex 16 --tiley 8` helped at 320×180
   and hurt at 640×360. Tile shape interacts with occupancy and cache; sweep it
   per workload.

### 3.3 Do not add stages without measuring the gap

The stage profile shows roughly 40–60% of the hardware-RT frame is outside the
timestamped kernels for wavefront/hybrid. That gap is dispatch/encoder/barrier
ovtetoad. Adding stages or splitting shadows increases it. If you pursue a
wavefront design, the required changes are structural:

- persistent threads with a compacted ray queue, not one dispatch per bounce,
- fewer barriers per bounce,
- path state in a compact SoA layout,
- avoid re-fetching materials/geometry in the shade stage.

Otherwise the current wavefront will remain 5–7× slower than mega/hw.

### 3.4 `--spd` is not a free win

Measured at 640×360, 4 spp, 3 bounces, cornell/hw:

| spd | median ms |
|---:|---:|
| 1 | 2.545 |
| 2 | 2.443 |
| 3 | 3.067 |
| 4 | 2.545 |

No consistent benefit. Test `spd` only when command-buffer ovtetoad is known to
be significant (large spp, small resolution, many bounces). Remember that
`spd` changes accumulation order and therefore hashes for some spp values.

### 3.5 Many-light scaling

The `lights` fixture now supports `--lights N`. For N beyond 8:

- measure light-sampling cost separately from traversal cost,
- test sampling by solid angle or a light BVH instead of cumulative power,
- keep total emitted power approximately constant while sweeping N,
- check whether the extra emissive materials increase divergence in the
  megakernel.

The current fixture is for stress, not calibrated lighting; do not compare
absolute brightness across N.

### 3.6 Hardware acceleration structure choices

The lab builds a primitive acceleration structure and uses
`primitive_acceleration_structure` in the kernels. That is appropriate for a
single static triangle mesh. If the scene gains instances or dynamic geometry,
evaluate an instance acceleration structure and refit/rebuild costs separately.
For the current benchmark, acceleration-structure build time is small relative
to render time; it is included in `setup_ms` but not reported separately, so
split it out if build/refit cost becomes a target.

### 3.7 Build and code hygiene

- Remove the unused `dispatch2D` host function.
- Remove or intentionally use the unused MSL parameters (`prevN`, `stg`,
  `accum`, `p`) so `-Wall -Wextra` is clean.
- Consider `-Werror` for the host and Metal compile in CI.
- Keep `PT_FAST_MATH` explicit in the results metadata; fast-math changes
  hashes and can change PSNR slightly.

---

## 4. Scene and estimator quality

The benchmark is only as useful as its scenes. Recommended additions:

1. **A caustics/glass stress scene.** The current glass sphere is a single-ior
   dielectric with no dispersion; caustics are noisy at low spp. A dedicated
   scene would expose MIS/light-sampling weaknesses.
2. **A rough-metal Fresnel test.** The inverted-Fresnel bug was invisible in
   aggregate means; a scene with a large metal sphere and a known environment
   makes the normal/grazing behavior obvious.
3. **A single-light MIS test.** Compare NEE-only, BSDF-only, and MIS on a
   diffuse plane with one area light. The three should converge to the same
   mean; this catches light-pdf/MIS mistakes.
4. **A multi-light test with equal and unequal powers.** Verify the cumulative
   power selection and `pSel` normalization, especially at N = 1, 2, 8, 32.
5. **A BVH robustness scene.** Coincident triangles, shared edges, and a mix of
   large/small triangles; use `--check-bvh` and `--trace` to inspect ties.

Keep the CPU oracle in sync for every new material or sampling strategy.

---

## 5. Suggested next experiments (ordered)

1. Interleaved occupancy/register sweep of `pt_mega` (threads 32/64/128/256,
   tile 1-D/8×8/16×8/32×8) on cornell and complex at 640×360 and 1280×720.
2. A `PathStep` minimization experiment; measure register count and time.
3. A material-specialization experiment for the metal/glass minority.
4. A time-based warmup plus 5-repeat interleaved suite, to quantify the
   measurement floor.
5. A many-light scaling sweep N = 1, 2, 4, 8, 16, 32 with mega/hw.
6. A wavefront persistent-thread prototype, only if scheduling architecture is
   a research goal; otherwise stop at the megakernel.

For each experiment, record the hypothesis, the exact command, the raw JSONL,
and whether the result is measured or inferred. Do not promote a single-run
delta to a recommendation.
