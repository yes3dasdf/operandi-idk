# Things to avoid

Practical traps found while auditing this lab. Each entry states the failure
mode and the safe alternative.

---

## Measurement traps

### 1. Do not compare absolute milliseconds across sessions

The same binary and configuration measured **1.01 ms** and **1.86–2.02 ms** for
cornell/mega/hw on different runs, with no code change. The rank order stayed
stable, but absolute times moved by ~2× due to GPU clock state and external
contention.

**Instead:** prewarm, interleave configurations, repeat the whole matrix, and
compare ratios measured in the same session. Report min/median/max.

### 2. Do not trust a single run, or a single warmup iteration

`--warmup 2` means two full renders, not two seconds. At 640×360/2 spp that is
only a few milliseconds; the first measured row was 30–70% slower than the same
row measured later.

**Instead:** use the harness prewarm (`bench.sh` does 40 unmeasured runs by
default), or add a time-based warmup. Repeat the matrix.

### 3. Do not benchmark while the machine is busy

WindowServer, browser animations, Spotlight, backups, and other GPU work can
double the measured time. The audit saw a stable 1.01 ms become a stable
2.00 ms for the same config during one contention period.

**Instead:** run on an idle machine, keep the display static, and discard
sessions whose `gpu_ms_min` is far above the usual floor.

### 4. Do not sum stage timings and call it the frame time

The stage profiler measures timestamped kernel intervals. It omits encoder gaps
and barrier stalls. In one representative hardware-RT run, the interval sum was
only **43–64%** of the calibrated total for wavefront/hybrid; software was
90–100%. Across repeated runs the gap stayed in roughly the 40–60% range.

**Instead:** use the calibrated total for end-to-end time and the stage
intervals only for relative attribution within one config. Do not add them to
the benchmark result.

### 5. Do not compare stage-profile totals with benchmark totals

When `--stages` is active, hybrid/wavefront use separate command encoders per
stage; the production path uses one encoder with memory barriers. The profiled
encoding is not the production encoding.

**Instead:** profile and benchmark separately, and state which one produced the
number.

### 6. Do not generalize from tiny, low-spp runs

At 37×23, 1 spp, 3 bounces, command-buffer/setup ovtetoad dominates. Rankings
at that size are not rankings at 1280×720/4 spp.

**Instead:** use a workload large enough that the kernel dominates, and report
the resolution/spp/bounces with every number.

### 7. Do not compare PSNR across scenes

`compareRGB` normalizes by the maximum absolute value in the image, not by a
fixed peak of 1. HDR scenes with peaks around 20–30 produce different dB
scales.

**Instead:** use PSNR within the same scene/config as a regression gate. The
`999.00` value means "identical", not a comparable dB result.

### 8. Do not use `gpu_ms_median` as "the kernel time"

`GPUEndTime - GPUStartTime` spans the command buffer, including dispatch gaps
and all sample batches. `gpu_ms_min` is closer to the uncontended floor;
`gpu_ms_median` is the typical end-to-end value.

**Instead:** state which metric is quoted; use min for optimization comparisons
and median for user-facing latency.

---

## Hash and parity traps

### 9. Do not compare hashes across `--spd` values

`--spd` batches samples and changes floating-point accumulation order. At
640×360, 4 spp, 3 bounces, cornell:

- spd = 1, 3, 4 produced the same hash and mean;
- spd = 2 produced a **different hash** with the same mean.

Batching `[0,1] + [2,3]` can round differently from `((0+1)+2)+3`. This is
last-bit accumulation order, not a rendering difference.

**Instead:** compare hashes only at identical `spd`, or compare means/PSNR when
changing spd.

### 10. Do not compare hashes across `--leaf` values

`--leaf` rebuilds the BVH and changes traversal/intersection order. Hashes
changed at every leaf size; on hardware, even cells with equal means had
different hashes. Minor mean differences also appeared.

**Instead:** treat leaf size as a scene/build change. Re-run parity and
re-baseline golden hashes after changing it.

### 11. Do not compare software and hardware hashes

The hardware intersector uses different triangle tests/barycentrics. SW and HW
images are not bit-identical; they agree at roughly 111–128 dB PSNR with
matching means.

**Instead:** compare SW hashes to SW hashes and HW hashes to HW hashes; compare
SW vs HW with PSNR/mean and a threshold.

### 12. Do not compare hashes across scenes, seeds, spp, or bounces

Even the same geometry with a different seed/spp/bounce count is a different
image. The summarizer now keys on
`(scene, backend, seed, spp, bounces, spd, leaf, threads, tilex, tiley)`.

**Instead:** keep the full configuration in the key. Do not "simplify" the key
back to `(scene, backend)`.

### 13. Do not reuse old hashes after a BSDF/scene change

The Fresnel fix changed every image hash and slightly changed image means
(cornell mega/sw: `0.627141` → `0.616465`). The pre-fix baseline is intentionally
stale.

**Instead:** re-run validation and regenerate golden hashes whenever the
estimator, scene, or toolchain changes.

### 14. Do not use `image_mean` as the only regression signal

The Fresnel inversion barely moved the mean relative to scene noise, but it
made every metal nearly white. Means can hide localized or material-specific
errors.

**Instead:** use hash equality for SW, PSNR/MAE for SW-vs-HW and GPU-vs-CPU, and
inspect a metal/glass test image.

### 15. Do not assume `threads`/tile changes are hash-safe forever

They happen not to change hashes in the current kernels (verified at 320×180
and 640×360), and the key includes them conservatively. A future scheduling
change could alter accumulation order.

**Instead:** re-check hash invariance if you change dispatch mapping, and keep
the conservative key.

---

## CLI and configuration traps

### 16. Do not parse CLI numbers with raw `std::stoi` / `std::stof`

They throw on garbage (uncaught → `SIGABRT`, exit 134) and silently accept
trailing text (`--spp 1.5` became 1). A benchmark typo must not abort or
benchmark a different config.

**Instead:** use `parseIntArg` / `parseFloatArg` (or equivalent), require the
whole token to be consumed, and reject non-finite floats.

### 17. Do not silently ignore unsupported options

Before the audit, `--spd`, `--tilex/--tiley`, `--lights`, and `--shadow` were
accepted in combinations where they had no effect. A result row could claim a
configuration that never ran.

**Instead:** reject unsupported combinations, or normalize and record the
strategy that actually executed. The CSV/JSON must match the kernel.

### 18. Do not assume `--shadow split` works with mega

The megakernel always traces shadows inline. The flag used to be ignored while
the CSV said `split`.

**Instead:** use `--shadow inline` with mega (now the default/normalized value)
or `--arch hybrid` for split shadows. Explicit `--shadow split --arch mega` is
now an error.

### 19. Do not assume `--scene` falls back to cornell

A typo used to render Cornell and label the row with the typo. The scene is now
whitelisted.

**Instead:** check the exit status and the `scene` field in the output.

### 20. Do not assume `--lights N` means N light records

Each area light is double-sided, so N area lights produce 2N records and N
emissive materials. `lights` (default 8) prints `lights=16`, `materials=15`.

**Instead:** describe the fixture as "N area lights" and read `scene.lights` as
"light records".

### 21. Do not assume `--lights` preserves total power exactly

For N > 1 the builder scales radiance by `8/N`; N = 1 uses the legacy radiance.
The fixture is approximately normalized, not calibrated.

**Instead:** use it for shadow/MIS scaling, not brightness comparisons. If you
need equal power, derive the area/intensity product explicitly and validate it.

### 22. Do not expect `--validate` to shrink explicit dimensions

It now shrinks only the implicit 640×360 defaults. An explicit
`--width 640 --height 360 --spp 64 --validate` really runs that size and can be
very slow.

**Instead:** pass explicit small dimensions for validation, and use the
implicit default only when you want the automatic 64×36/spp≤32 behavior.

### 23. Do not use `timeout` in macOS shell scripts

`timeout` is not installed by default (the audit hit `command not found: timeout`).
A missing wrapper can silently change what is being tested.

**Instead:** use `gtimeout` if installed, a shell watchdog, or omit the timeout
and rely on bounded CLI ranges.

### 24. Do not rely on zsh word splitting for argument lists

A loop like `for cfg in "mega sw inline"; do set -- $cfg; ...` does not split
in zsh, so `$1` becomes the whole string and the program receives one bogus
argument. This produced misleading "unknown option" and `stoi` failures during
the audit.

**Instead:** use explicit arguments, arrays, or colon-separated fields with
parameter expansion; add `set -e` so a bad invocation stops the run.

---

## Harness and shell traps

### 25. Do not mask exit status with `| tee`

`python3 summarize.py ... | tee summary.txt` returns `tee`'s status, so a
parity failure still exits 0.

**Instead:** capture the status, write the file, cat it, and `exit` the captured
status. This is what `bench.sh` now does.

### 26. Do not grep an accumulated log and relabel it

The old stage loop grepped the whole `stages.txt`, took the last eight lines,
and prefixed the **current** config. It could print the previous config's
stages under the new name.

**Instead:** write each invocation to its own temporary log, print/append only
that, then delete it.

### 27. Do not index CSV columns by position

`awk -F, '{print $25, $28}'` silently reports the wrong metric when a column is
inserted. The CSV has already gained columns in this lab's lifetime.

**Instead:** read by header name (`csv.DictReader` or an awk header map), and
keep the summarizer compatible with older CSVs via defaults.

### 28. Do not run a benchmark harness without `set -e` / explicit checks

A failed `ptbench` invocation inside a loop can leave a partial matrix that
looks like a complete one.

**Instead:** check each invocation (`|| exit 1`) and fail the suite on the first
error. The harness now does this for benchmark, validation, and stage passes.

### 29. Do not use a stale metallib with a rebuilt host

The host and MSL share byte-for-byte struct layouts (`pt_types.h` /
`pt_kernels_common.h`). Loading an old metallib after changing a layout can
misread buffers without a clean error.

**Instead:** use `./run.sh` (builds both) and pass the metallib it produced.
Do not mix `build/ptbench` from one revision with a saved metallib from another
unless you have verified the layouts.

---

## Rendering and estimator traps

### 30. Do not assume two implementations that agree are correct

The MSL and CPU both had the same inverted metallic Fresnel. Validation was
green because they agreed; the physics was still wrong.

**Instead:** test physical invariants (F0 = albedo, grazing → 1, dielectric
Fresnel at normal incidence) and inspect a known-material image.

### 31. Do not apply the conductor Fresnel formula to dielectrics

The metal branch uses `F0 = albedo`; the dielectric branch uses the
IOR-derived scalar reflectance. Copying the metal expression into the glass
path (or vice versa) is a common regression.

**Instead:** keep separate helpers and unit tests for both branches.

### 32. Do not add NEE/shadow terms on the last scheduled bounce

The estimator treats the last bounce as a gather-only step. Sampling a BSDF or
a light there adds an extra estimator term and changes the mean.

**Instead:** preserve the CPU/MSL ordering: `if (bounce + 1 >= maxBounces)
return` before NEE/BSDF sampling. Re-run CPU parity after touching it.

### 33. Do not ignore degenerate normalization

`normalize(wo + wi)` is undefined when `wo = -wi`. The MSL path guards it; the
CPU oracle now does too.

**Instead:** guard near-zero vector lengths in both implementations, and return
an invalid sample rather than NaN.

### 34. Do not tune the scene and the renderer in the same commit

Changing the Fresnel formula, light fixture, and benchmark harness together
makes it impossible to attribute a hash or timing change.

**Instead:** land correctness fixes separately, re-baseline, then tune. Keep
the pre-fix results in a dated directory.

---

## Performance-tuning traps

### 35. Do not assume "hardware RT always wins across architectures"

It wins within each architecture, but mega/sw beat hybrid/hw on the simple
scene (2.006 vs 3.194 ms). Scheduling ovtetoad can outweigh traversal savings.

**Instead:** compare complete configurations, not just the intersection
backend.

### 36. Do not add stages hoping for parallelism

Wavefront/hybrid/hw already spend roughly 40–60% of the frame outside the
timestamped kernels. More dispatches and barriers make that worse. The measured wavefront
is 5.4–7.3× slower than mega/hw.

**Instead:** optimize the megakernel first. If you pursue wavefront, target
persistent threads, queue compaction, and fewer barriers, then measure the gap
again.

### 37. Do not cargo-cult a tile shape or thread count

`--tilex 16 --tiley 8` was faster at 320×180 and slower at 640×360 for
cornell/hw. 64 threads was slightly better in one sweep and worse in another.
A tile is a full threadgroup, so `tilex*tiley` must be ≤ 1024; oversized
requests are now rejected instead of silently clamped, and `threads` records
the actual threadgroup size.

**Instead:** run an interleaved sweep per scene/resolution and keep the default
until the win is repeatable.

### 38. Do not use `--spd` as a default optimization

Measured at 640×360, 4 spp, 3 bounces, cornell/hw: spd 1 = 2.545 ms, spd 2 =
2.443 ms, spd 3 = 3.067 ms, spd 4 = 2.545 ms. No consistent win, and spd can
change hashes.

**Instead:** measure command-buffer ovtetoad first; batch only when it is
larger than the lost parallelism.

### 39. Do not tune leaf size from a single ordered sweep

The short leaf sweep suggested large leaves help complex/hw, but it was not
interleaved and did not improve cornell monotonically. Leaf also changes hashes.

**Instead:** interleave leaf sizes, repeat, and re-baseline parity before
adopting a new default.

### 40. Do not compare GPU-vs-CPU time as a performance result

The CPU oracle is scalar and single-threaded; it exists for correctness. A
"GPU is 20× faster" claim from the validation line is not a meaningful
optimization result.

**Instead:** use the GPU benchmark rows for performance and the CPU oracle only
for PSNR/mean parity.

---

## Maintenance traps

### 41. Do not let unused parameters and dead functions accumulate

`dispatch2D` is unused, and several MSL kernels have unused parameters. They
are benign today but make `-Wall -Wextra` noisy and hide real warnings.

**Instead:** remove or intentionally use them, and consider `-Werror` in CI.

### 42. Do not quote a single run in documentation without its conditions

Every performance number needs: device, OS/toolchain, resolution, spp,
bounces, runs/warmup, prewarm/interleaving, and metric (min vs median).

**Instead:** copy the command and the raw JSONL alongside the table, as done in
`FINDINGS.md`.

### 43. Do not commit generated images/hashes as "the truth"

Generated `.pfm`/`.tga` files and hashes are build/toolchain-dependent. The
pre-fix images in this lab were already stale after one BSDF fix.

**Instead:** keep a small golden-hash set with an explicit estimator/scene
version, and regenerate artifacts from the current build.
