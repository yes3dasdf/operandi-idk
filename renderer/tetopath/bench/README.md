# Path-tracer benchmark lab — findings and guidance

This directory contains the self-contained Apple Silicon path-tracer lab in
`bench/pathtracer/` plus the audit notes produced from it. The lab compares
three scheduling architectures (mega-kernel, wavefront, hybrid), each with
software traversal or Metal hardware ray tracing, under identical scenes and
seeds.

The downstream tetopath plan derived from these findings is
[`../docs/design/34-overhaul-phase-plan.md`](../docs/design/34-overhaul-phase-plan.md).

Start here:

| Document | What it covers |
|---|---|
| [`FINDINGS.md`](FINDINGS.md) | Confirmed bugs and fixes, correctness evidence, measured performance, measurement caveats |
| [`RECOMMENDATIONS.md`](RECOMMENDATIONS.md) | Prioritized next steps for correctness, benchmarking, and optimization |
| [`THINGS_TO_AVOID.md`](THINGS_TO_AVOID.md) | Concrete traps that produce wrong results or misleading benchmark numbers |

## Status (2026-10-28)

- Build: clean with `./run.sh`; only benign unused-function/unused-parameter
  warnings remain.
- Validation: 4 scenes × 8 configs at 160×90, 16 spp, 5 bounces = **32 rows**.
  Worst GPU-vs-CPU PSNR **95.88 dB** (complex scene); worst architecture-vs-
  mega-sw PSNR **95.40 dB** (complex scene). MAE ≤ 6×10⁻⁶.
- Determinism: repeated runs with the same seed/config produce the same image
  hash; changing only `--runs` does not change the final image.
- Hash parity: software images match across mega/wavefront/hybrid; hardware
  images match across mega/wavefront/hybrid. Software and hardware images
  differ (different intersection implementation), so they are compared with
  PSNR, not hashes.
- Fastest measured configuration: **mega + hardware RT + inline shadows**.
  At 640×360, 2 spp, 3 bounces, interleaved medians were 0.82–1.20 ms across
  the four scenes, 2.45–6.33× faster than mega/sw.
- The many-light fixture (`lights`, 8 area lights by default) renders
  identically to `cornell --lights 8` and remains fastest with mega/hw.

## Device and toolchain

Measured on:

| Item | Value |
|---|---|
| Machine | Mac mini (Mac16,10), Apple M4, 10 CPU cores (4P+6E), 16 GB unified memory |
| OS | macOS 26.7.2 (build 25G332) |
| Metal toolchain | Metal 27.1 (`32023.921`, metalfe-32023.921.6) |
| GPU | `threadExecutionWidth=32`, max 1024 threads/threadgroup, hardware ray tracing |
| GPU families | `apple9` yes, `apple10` no, `metal3` yes, `metal4` no |
| Counter sampling | timestamp counter set; stage-boundary sampling only |
| Buffer limits | max buffer 9093 MiB, recommended working set 12124 MiB |

`probe.mm` prints these values:

```sh
cd bench/pathtracer
xcrun clang++ -fobjc-arc -framework Metal -framework Foundation probe.mm -o /tmp/metal_probe
/tmp/metal_probe
```

## Quick start

```sh
cd bench/pathtracer

# Build only
./run.sh

# Fast suite: 640x360, 2 spp, 3 bounces, 3 runs, 4 scenes
QUICK=1 ./bench.sh

# Default suite: 1280x720, 4 spp, 5 bounces, 5 runs, 4 scenes
./bench.sh

# One configuration
./build/ptbench --metallib build/pt.metallib \
  --scene cornell --arch mega --backend hw --shadow inline \
  --width 640 --height 360 --spp 2 --bounces 3 \
  --runs 5 --warmup 2 --bench --no-save
```

Useful knobs:

- `--scene cornell|simple|complex|lights`
- `--arch mega|wavefront|hybrid`
- `--backend sw|hw`
- `--shadow inline|split` (mega is always inline; wavefront is always split)
- `--spd N` (mega only; batches N samples per command buffer)
- `--leaf N` (BVH leaf size; changes traversal order and image hashes)
- `--lights N` (cornell/lights only; number of area lights, `0` = scene default)
- `--tilex/--tiley` (mega only; 2-D threadgroup shape, `tilex*tiley` ≤ 1024)
- `--validate` (CPU oracle + architecture parity)
- `--check-bvh` (BVH integrity audit)
- `--stages` (timestamped per-stage profile)

## Outputs

`bench.sh` truncates and then writes:

| File | Contents |
|---|---|
| `results/bench_<W>x<H>_spp<S>_b<B>.csv` | one row per measured config |
| `results/bench_<W>x<H>_spp<S>_b<B>.jsonl` | the same rows as JSON |
| `results/bench_<W>x<H>_spp<S>_b<B>.summary.csv` | rows plus speedup and `hash_ok` |
| `results/validation.csv` | GPU-vs-CPU and architecture-vs-mega parity |
| `results/stages.txt` | per-config stage timestamps |
| `results/build.txt` | build timings |
| `results/summary.txt` | console summary |

`baseline_2026-10-28/` preserves the pre-fix baseline. Its hashes and image
means are **not** comparable with current results because the metallic
Fresnel fix changed every rendered image.

`results/interleaved_640x360_spp2_b3.jsonl` holds the interleaved repeat run
used for the performance table in `FINDINGS.md` (3 repeats × 5 runs after a
30-run prewarm). It is the best available estimate of relative performance;
the single-pass `bench.sh` numbers are noisier.

## Measurement caveat

Absolute GPU times on this machine are not stable across sessions. The same
binary and configuration was measured at 1.01 ms and 1.86–2.02 ms for
cornell/mega/hw in different sessions, with no code change. Rank order was
stable. Always prewarm the GPU, interleave configurations, repeat the whole
matrix, and compare ratios measured in the same session. See
[`FINDINGS.md`](FINDINGS.md#6-measurement-findings) and
[`THINGS_TO_AVOID.md`](THINGS_TO_AVOID.md).
