# Findings — Apple Silicon path-tracer benchmark lab

Date: 2026-10-28  
Lab: `bench/pathtracer/`  
Device: Mac mini (Mac16,10), Apple M4, 10 CPU cores, 16 GB unified memory  
OS/toolchain: macOS 26.7.2 (25G332), Metal 27.1 (metalfe-32023.921.6)

This document records confirmed defects and the evidence for each fix, then the
correctness and performance findings from the fixed build. It separates
**measured facts** from **hypotheses**; hypotheses are labelled as such.

---

## 1. How the audit was done

1. Read the MSL, host, scene, CPU-oracle, harness, and summarizer code.
2. Exercised the CLI with invalid and boundary inputs (including accidental
   crashes and silent fallbacks).
3. Compared the GPU and CPU estimators over all scenes and configurations.
4. Checked image-hash parity across architectures, bounces, light counts, and
   scheduling knobs.
5. Audited the BVH with `--check-bvh`.
6. Re-ran the benchmark matrix after each rendering change, with a GPU
   prewarm and interleaved repeats for the numbers quoted below.
7. Preserved the pre-fix results in `baseline_2026-10-28/`; all examples below
   labelled "before" come from that copy or from the commands shown.

The CPU oracle is a scalar reference implementation, not a performance
baseline. Its purpose is to catch estimator/BSDF/RNG divergence.

---

## 2. Fixed defects at a glance

| ID | Severity | Defect | Status |
|---|---|---|---|
| B1 | High | `--runs 0` crashed with SIGSEGV (exit 139) | Fixed: range check + empty-sample guard |
| B2 | High | Unknown `--scene` silently rendered Cornell but labelled the output with the bogus name | Fixed: scene whitelist |
| B3 | High | Non-numeric arguments aborted with an uncaught `std::invalid_argument`; `--spp 1.5` silently became 1 | Fixed: strict integer/float parsers |
| B4 | Medium | Width/height/spp/bounces/runs/warmup/threads/leaf/spd/tile/lights had missing or incomplete range checks | Fixed: explicit bounds and a pixel-count cap |
| B5 | Medium | `--spd`, `--tilex/--tiley`, `--lights`, and `--shadow` were silently ignored in unsupported combinations | Fixed: reject or normalize; metadata now tells the truth |
| B6 | High (correctness) | Metallic Fresnel was inverted in both MSL and CPU oracle | Fixed in both; images/hashes regenerated |
| B7 | Low (correctness) | CPU `evalBsdf` could normalize a near-zero half-vector | Fixed: guard matching the MSL path |
| B8 | Medium | `bench.sh` printed the previous config's stages under the current config's label | Fixed: per-config temporary log |
| B9 | Medium | `bench.sh` always exited 0 because `| tee` masked the summarizer's status | Fixed: capture status and exit it |
| B10 | Medium | Hash-parity key was too coarse and the summarizer crashed on older CSVs | Fixed: full image key + compatible defaults |
| B11 | Low | `--validate` shrank explicit 640×360 / high-spp requests | Fixed: only implicit defaults are shrunk |
| B12 | Low | `bench.sh` printed CSV columns by position, which silently breaks when columns change | Fixed: read by column name |
| B13 | Low | Missing command-queue nil check; unquoted include path; no guard for an empty timing vector | Fixed defensively |
| B14 | Low | Oversized tile shapes were silently clamped while CSV/JSON recorded the requested shape | Fixed: reject and record the real threadgroup size |

---

## 3. Defect details

### B1 — `--runs 0` segfault

Before:

```text
ptbench ... --runs 0 --bench --no-save
...
exit=139
```

`median()` was called on an empty `gpuMs` vector, so `std::min_element` /
indexing walked off the end. The fix has two layers:

- `--runs` is validated to `1..1000`.
- `renderRun` results are checked; if the vector is empty, the program calls
  `die("benchmark produced no timing samples")` instead of taking a median.

### B2 — Unknown scene silently fell back to Cornell

The scene builder ended with `else s = buildCornell(...)`. A typo such as
`--scene cornel` rendered Cornell geometry while the JSON row said
`"scene":"cornel"`, making results easy to mislabel. The parser now accepts
only `cornell`, `simple`, `complex`, and `lights`, and exits 2 otherwise.

### B3 — Numeric parsing aborted or truncated

`std::stoi` / `std::stof` throw `std::invalid_argument` on garbage. The
uncaught exception aborted the process (exit 134, `SIGABRT`). `std::stoi` also
accepts a valid prefix, so `--spp 1.5` silently became `--spp 1`.

Examples before the fix:

```text
--width abc        -> exit=134  libc++abi: terminating ... stoi: no conversion
--width --height   -> exit=134  (the flag was consumed as the value)
--spp 1.5          -> exit=0    (silently used 1)
--exposure nope    -> exit=134  stof: no conversion
```

The parser now uses `parseIntArg` / `parseFloatArg`, which require the entire
token to be consumed, reject non-finite floats, and print a clean message:

```text
ptbench: --width expects an integer, got 'abc'
ptbench: --spp expects an integer, got '1.5'
ptbench: --exposure expects a finite number, got 'nope'
```

All of these exit 2, never abort.

### B4 — Missing range validation

The CLI previously accepted `--width 0` / `--height 0`, and several other
numeric options had no useful upper/lower bound. Zero-sized work could produce
an empty dispatch or an empty CSV row while still exiting successfully.

The fixed validation is:

| Option | Accepted range |
|---|---|
| `--width`, `--height` | 1..65536 |
| `width * height` | ≤ 67,108,864 pixels |
| `--spp` | 1..65536 |
| `--bounces` | 1..1024 |
| `--runs` | 1..1000 |
| `--warmup` | 0..1000 |
| `--threads` | 1..1024 |
| `--leaf` | 1..1024 |
| `--spd` | 1..1024 |
| `--tilex`, `--tiley` | 0..1024 each, `tilex*tiley` ≤ 1024, and both must be set together |
| `--lights` | 0..256 (0 = scene default) |

The pixel cap keeps CPU indices and Metal buffer lengths inside the signed
32-bit pixel counts used by resolve/traverse.

### B5 — Silently ignored options

| Combination | Old behavior | New behavior |
|---|---|---|
| `--spd > 1` with `--arch hybrid/wavefront` | accepted, but `encodeSample` forced `spd=1` | error: `--spd > 1 is only supported by --arch mega` |
| `--tilex/--tiley` with non-mega | accepted, ignored | error: tiles are mega-only |
| `--lights > 1` with `simple`/`complex` | accepted, ignored by `makeScene` | error: lights are cornell/lights-only |
| `--shadow split` with `--arch mega` | accepted, but the megakernel always traced inline shadows; CSV/JSON still said `split` | normalized to `inline` by default; explicit `--shadow split` is rejected with a hint to use hybrid |
| `--shadow inline` with `--arch wavefront` | accepted, then silently forced to split | rejected when explicitly requested; default is normalized to split |

The motivation is not pedantry: a result row that claims `shadow=split` while
the kernel ran inline is a measurement bug. Now the CSV/JSON records the
strategy that actually executed.

### B6 — Inverted metallic Fresnel (rendering bug)

The old metallic branch in `pt_kernels_common.h` and `pt_cpu.cpp` was:

```c
float F = 0.04f + 0.96f * pow(1.0f - dot(wo, h), 5.0f);
float3 Fv = albedo * F + (1.0f - F);
```

At normal incidence (`dot(wo,h) ≈ 1`), `F ≈ 0.04`, so `Fv ≈ 0.04·albedo +
0.96 ≈ 0.96`: every metal became nearly white. At grazing incidence, `F ≈ 1`,
so `Fv ≈ albedo`: the color appeared where it should wash out to white. This
is exactly backwards for a conductor.

The corrected form uses the metal's albedo as `F0`:

```c
float f5 = pow(1.0f - max(0.0f, dot(wo, h)), 5.0f);
float3 Fv = albedo + (float3(1.0f) - albedo) * f5;
```

At normal incidence `Fv = albedo`; at grazing incidence `Fv → 1`. Both the MSL
and CPU oracle were changed together, and the change applies to both
`evalBsdf` and `sampleBsdf`.

Evidence of the change:

- All image hashes changed.
- Cornell 640×360, 2 spp, 3 bounces, mega/sw image mean changed from
  `0.627141` (baseline) to `0.616465`.
- GPU-vs-CPU validation still passes after the change (see §4), confirming the
  two implementations stayed in sync.

Do not compare old and new hashes or reuse old golden images.

### B7 — CPU half-vector guard

`evalBsdf` computes `h = normalize(wo + wi)`. If `wo = -wi`, the sum is zero and
the normalization produces NaN. The MSL version already guarded this; the CPU
oracle now does too:

```c
V3 hsum = wo + wi;
if (length(hsum) < 1e-6f) return e;
```

This is a degenerate-case guard, not an estimator change; validation is
unchanged.

### B8 — Stage-log mislabeling

The old stage loop did roughly:

```sh
./ptbench ... --stages >> "$STAGE_LOG"
grep -E 'stage timing|^  [a-z]' "$STAGE_LOG" | tail -n 8 |
  sed "s/^/  $arch\/$backend\/$shadow /"
```

Because it grepped the **accumulated** log and then labelled the last eight
lines with the **current** config, the console could show the previous
config's stages under the current config's name. The file itself was appended
in order, but the printed matrix was misleading.

The fix writes each config to `build/stage_<scene>_<arch>_<backend>_<shadow>.log`,
prints only that file, and appends it to `results/stages.txt`. A full suite now
has 32 self-consistent blocks (4 scenes × 8 configs), each with the stage set
expected for its architecture:

- mega: `path`
- wavefront: `generate`, `intersect`, `shade`, `shadow`, `finalize`
- hybrid: `generate`, `bounce`, and optionally `shadow`/`finalize`

### B9 — Summary failure masked by `tee`

The old final step was:

```sh
python3 summarize.py "$BENCH_CSV" "$VAL_CSV" | tee "$OUT/summary.txt"
```

The shell reports `tee`'s status, so a parity failure returned 0 and the suite
looked green. The fix captures the status, writes/cats the file, and exits with
the summarizer's status:

```sh
SUMMARY_STATUS=0
python3 summarize.py "$BENCH_CSV" "$VAL_CSV" > "$OUT/summary.txt" || SUMMARY_STATUS=$?
cat "$OUT/summary.txt"
exit "$SUMMARY_STATUS"
```

Verification: corrupting one row's `image_hash` in a copy of the benchmark CSV
makes the summarizer print `MISMATCH`, report
`FAIL: 1 image-hash parity group(s) mismatched`, and exit 1. The suite now
propagates that failure.

### B10 — Hash-parity key too coarse, and old-CSV crash

The old key was `(scene, backend)`. That compares rows that are not required to
match, for example the same scene/backend with different `spp`, `bounces`,
`spd`, `leaf`, `threads`, or tile shapes. It can produce a false mismatch, or
hide a real one by mixing groups.

The key is now:

```text
(scene, backend, seed, spp, bounces, spd, leaf, threads, tilex, tiley)
```

`shadow` and `arch` are deliberately excluded: the same backend must produce
the same image across scheduling architectures and shadow strategies. The key
is conservative for knobs (`threads`, tile) that currently do not change the
image; this prevents accidental cross-configuration comparisons.

Two compatibility bugs found while testing the preserved baseline:

- Older CSVs lack `tilex`/`tiley` (and possibly other newer columns). The
  summarizer now uses `.get()` defaults for those columns instead of raising
  `KeyError`.
- The parity failure is reported even when no validation CSV is supplied; the
  hash gate is the correctness contract.

### B11 — `--validate` shrank explicit requests

The old condition was based on values:

```c
if (o.validate && o.width == 640 && o.height == 360) { ... shrink ... }
```

An explicit `--width 640 --height 360 --spp 64` was silently changed to
64×36/spp≤32. The parser now tracks `widthSet`, `heightSet`, and `sppSet`, and
only shrinks the implicit 640×360 defaults. Explicit dimensions and spp are
honored exactly.

Verification:

```text
--validate --width 320 --height 180 --spp 4  -> scene: simple 320x180 ...
--validate (no size flags)                    -> scene: cornell 64x36 ...
```

### B12 — Positional CSV columns in the harness

`bench.sh` printed metrics with `awk -F, '{... $25, $28, $26, $27, $31 ...}'`.
The CSV has gained columns over time. If a column is inserted before
`gpu_ms_median`, the harness silently prints the wrong number under the right
label.

The harness now reads the last row with `csv.DictReader` and indexes by name.
This also makes the console output match the CSV header even if columns are
reordered.

### B13 — Defensive fixes

- `setupGPU` checks that `newCommandQueue` returned non-nil.
- The benchmark path rejects an empty timing vector before computing a median.
- `run.sh` quotes the include path (`-I"$(pwd)"`), so a checkout path with
  spaces does not break the Metal compile.
- Wavefront + inline shadows is rejected rather than silently rewritten when
  the user explicitly asks for it. The default is still normalized to split.
- `bench.sh` checks each `ptbench` invocation and aborts the suite on failure
  instead of continuing with a partial matrix.

### B14 — Tile shape metadata could lie

`encodeMega` clamps the requested tile to
`maxTotalThreadsPerThreadgroup` (1024 on this GPU). A request such as
`--tilex 1024 --tiley 1024` was accepted and dispatched as 1024×1, but the
CSV/JSON row still said `tilex=1024,tiley=1024`. A result could therefore be
attributed to a threadgroup shape that never ran.

The parser now rejects `tilex*tiley > 1024`, and when a tile is used it sets
`threads` to the actual threadgroup size so the two fields agree. `encodeMega`
also refuses to silently shrink a shape on a device with a lower limit. Image
hashes are unchanged across default, `8×8`, `16×8`, `32×32`, `1024×1`, and
`--threads 64` at the same scene/config.

---

## 4. Correctness evidence

### 4.1 GPU vs CPU oracle

`QUICK=1 ./bench.sh` runs validation at 160×90, 16 spp, 5 bounces for all four
scenes and all eight configs (32 rows):

| Scene | GPU-vs-CPU PSNR range | Architecture-vs-mega-sw PSNR range |
|---|---:|---:|
| cornell | 111.27–121.13 dB | 111.75–999.00 dB |
| simple | 115.25–116.23 dB | 116.36–999.00 dB |
| complex | 95.88–96.64 dB | 95.40–999.00 dB |
| lights | 118.85–119.32 dB | 127.76–999.00 dB |

- Worst CPU PSNR: **95.88 dB** (complex).
- Worst architecture parity: **95.40 dB** (complex).
- Maximum MAE: **6×10⁻⁶**.
- Maximum absolute difference: **0.036278** (a small number of HDR edge pixels).
- `999.00` is the code's "identical" marker (`mse == 0`), not a real dB value.

PSNR here uses the maximum absolute value in the two images as the peak, not a
fixed peak of 1. Do not compare dB values across scenes with different HDR
ranges; use them within the same scene/config.

### 4.2 Hash parity

- Software backend: mega, wavefront, and hybrid produce **identical hashes**
  for the same scene/seed/spp/bounces. This holds for both inline and split
  hybrid shadows.
- Hardware backend: mega, wavefront, and hybrid produce **identical hashes**
  for the same scene/seed/spp/bounces.
- Software vs hardware hashes differ. Metal's hardware intersection returns
  slightly different barycentrics/ordering than the software Möller–Trumbore
  traversal; the images agree to roughly 111–128 dB PSNR, with matching means.
  This is expected, not a parity failure.
- A 200-row sweep (4 scenes × bounces 1–5 × 8 configs, 160×90, 2 spp) produced
  **40 groups and 0 mismatches** when grouped by scene/backend/seed/spp/bounces.
- A light-count sweep (cornell and lights × N = 1, 2, 4, 8, 16 × 8 configs,
  160×90, 8 spp, 4 bounces) produced **80 rows, 20 groups, 0 mismatches**.
- Repeating the same configuration three times produced the same hash and mean.
  Changing only `--runs` (1, 2, 5) did not change the final image hash.

### 4.3 BVH integrity

`--check-bvh` on simple, complex, and lights reports:

| Scene | nodes | leaves | leaf triangles | max leaf | max depth | missing | dup | bad child | bad bounds | bad range | escape |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| simple | 571 | 286 | 992 | 4 | 10 | 0 | 0 | 0 | 0 | 0 | 0 |
| complex | 63,001 | 31,501 | 108,933 | 4 | 20 | 0 | 0 | 0 | 0 | 0 | 0 |
| lights | 2,727 | 1,364 | 4,474 | 4 | 14 | 0 | 0 | 0 | 0 | 0 | 0 |

The audit checks child indices, bounds containment, primitive ranges, duplicate
primitives, and escaped primitives.

### 4.4 Many-light fixture

`--lights N` now controls the number of area lights in the Cornell-style room:

- `cornell` defaults to 1 area light.
- `lights` defaults to 8 area lights.
- `lights --lights N` is identical to `cornell --lights N`; verified by equal
  hashes for N = 1, 2, 4, 8, 16.
- `scene.lights` in the JSON/CSV counts **light records**, not area lights.
  Each area light is double-sided, so N area lights produce 2N records and N
  emissive materials. The room has 7 base materials, so `lights` (default 8)
  prints `materials=15` (7 base + 8 emissive) and `lights=16` (2 per area
  light).
- For N > 1, emitted radiance is scaled by `8/N` to keep the fixture in a
  similar exposure range. This is approximate: it is not calibrated to equal
  the single-light fixture's total power, and the N = 1 branch keeps the
  original legacy radiance. Compare timing, not absolute brightness, across N.

The fixture is for shadow-ray/MIS and many-light scaling work, not for
physically calibrated lighting.

---

## 5. Performance findings

### 5.1 Measurement setup

The table below is from `results/interleaved_640x360_spp2_b3.jsonl`:

- 640×360, 2 spp, 3 bounces, seed 7.
- 3 repeats of the full 8-config × 4-scene matrix, 5 measured runs per cell,
  2 discard warmups per invocation.
- A 30-run 1280×720 prewarm before the matrix.
- Entries are the median of the three per-repeat medians; the spread across
  repeats was ≤ 18% and most cells were within 5%.

This is a different run from the single-pass `QUICK=1 ./bench.sh` CSV. Use the
relative ordering and the ratios; absolute milliseconds move with GPU clock
state (see §6).

### 5.2 Median GPU time and speedup vs mega/sw

Cells are `median ms (speedup vs mega/sw in the same scene)`.

| Config | cornell | simple | complex | lights |
|---|---:|---:|---:|---:|
| mega/sw/inline | 4.862 (1.00×) | 2.006 (1.00×) | 5.163 (1.00×) | 4.978 (1.00×) |
| **mega/hw/inline** | **1.010 (4.81×)** | **0.819 (2.45×)** | **0.815 (6.33×)** | **1.199 (4.15×)** |
| wavefront/sw/split | 9.389 (0.52×) | 6.347 (0.32×) | 7.698 (0.67×) | 9.434 (0.53×) |
| wavefront/hw/split | 6.323 (0.77×) | 5.941 (0.34×) | 4.845 (1.07×) | 6.435 (0.77×) |
| hybrid/sw/inline | 6.306 (0.77×) | 3.453 (0.58×) | 6.282 (0.82×) | 6.480 (0.77×) |
| hybrid/hw/inline | 3.496 (1.39×) | 3.194 (0.63×) | 2.856 (1.81×) | 3.531 (1.41×) |
| hybrid/sw/split | 7.510 (0.65×) | 5.080 (0.39×) | 6.511 (0.79×) | 7.574 (0.66×) |
| hybrid/hw/split | 5.063 (0.96×) | 4.910 (0.41×) | 4.076 (1.27×) | 5.172 (0.96×) |

Observations:

- **Mega + hardware RT + inline shadows is the clear winner** on every scene.
  It is 2.45–6.33× faster than mega/sw, 2.9–3.9× faster than hybrid/hw inline,
  and 5.4–7.3× faster than wavefront/hw.
- Hardware RT helps every architecture, but the gain is largest for the
  megakernel (4.8× / 2.5× / 6.3× / 4.2× vs its own software backend). Hybrid
  inline gains 1.1–2.2×; wavefront gains 1.1–1.6×. Hardware traversal removes
  the dominant cost, after which scheduling ovtetoad dominates the wavefront
  and hybrid designs.
- **Splitting shadows makes hybrid slower in every scene.** Hybrid/hw split is
  1.43–1.54× slower than hybrid/hw inline; hybrid/sw split is 1.04–1.47× slower
  than hybrid/sw inline. Extra dispatches and path-state traffic outweigh any
  occupancy benefit at this scale.
- **Wavefront is not competitive for this workload.** It is 0.32–0.77× of
  mega/sw except on complex, where hardware traversal lets it edge out mega/sw
  (1.07×). Per-bounce generate/intersect/shade/shadow/finalize dispatches and
  barrier gaps dominate.
- **Software mega can beat hardware hybrid on the simple scene** (2.006 vs
  3.194 ms), because the simple scene has little traversal work and hybrid's
  scheduling ovtetoad is large. Do not generalize "hardware always wins" across
  architectures; it is a per-design result.
- The many-light scene (8 area lights, 16 records) remains fastest with
  mega/hw at 1.199 ms. It is ~19% slower than cornell/mega/hw in this run,
  consistent with extra light sampling/shadow work and the larger scene; treat
  the exact delta as workload- and clock-dependent.

### 5.3 Stage profile: where the time goes

`results/stages.txt` uses `--stages` at 1 spp. Two facts matter:

1. The profiler uses separate command encoders per stage, so profiling changes
   the encoding relative to the production path. Stage totals are diagnostic,
   not directly comparable to the benchmark rows.
2. The "interval sum" is the sum of timestamped kernel intervals; it omits
   gaps between encoders/dispatches and barrier stalls.

Cornell, 640×360, 1 spp, 3 bounces (one representative profiling run;
absolute values move with clock state, so compare the shapes, not the exact
milliseconds):

| Config | GPU total | Interval sum | Sum / total | Main stages |
|---|---:|---:|---:|---|
| mega/sw/inline | 5.154 ms | 5.154 ms | 100% | `path` 5.154 |
| mega/hw/inline | 1.051 ms | 1.051 ms | 100% | `path` 1.051 |
| wavefront/sw/split | 8.706 ms | 8.518 ms | 98% | intersect 3.842, shade 2.537, shadow 1.150 |
| wavefront/hw/split | 6.684 ms | 4.064 ms | **61%** | shade 1.719, intersect 0.842, shadow 0.639 |
| hybrid/sw/inline | 6.171 ms | 6.008 ms | 97% | bounce 5.558 |
| hybrid/hw/inline | 4.972 ms | 3.088 ms | **62%** | bounce 2.557 |
| hybrid/sw/split | 7.307 ms | 6.851 ms | 94% | bounce 4.492, shadow 1.149, finalize 0.782 |
| hybrid/hw/split | 5.381 ms | 3.427 ms | **64%** | bounce 1.930, shadow 0.652, finalize 0.441 |

Complex shows the same pattern more strongly: wavefront/hw stage sum is 43% of
total and hybrid/hw inline is 53%; software stages are 90–100%.

Interpretation:

- With hardware RT, the kernels themselves are fast enough that dispatch,
  encoder, barrier, and path-state traffic become a large fraction of the
  frame. This is why adding more stages (wavefront, split shadows) loses.
- The megakernel has no per-bounce dispatch ovtetoad and keeps the path state
  in registers/local memory, which is why it wins despite lower theoretical
  parallelism.
- `mega` reports only one stage (`path`), so stage timestamps cannot attribute
  time inside the megakernel. Use Metal System Trace / shader profiling for
  that.

### 5.4 Scheduling knobs

- **`--spd` (mega only):** at 640×360, 4 spp, 3 bounces, cornell/hw:
  spd=1 2.545 ms, spd=2 2.443 ms, spd=3 3.067 ms, spd=4 2.545 ms. No consistent
  win; batching only helps if command-buffer ovtetoad is larger than the lost
  parallelism. The same pattern held on lights. Do not assume `--spd 4` is
  faster.
- **`--threads`:** at 320×180 cornell/hw, 64 threads was slightly faster than
  128 (0.831 vs 1.006 ms in one sweep), but at 640×360 the ranking was mixed and
  scene-dependent. The plist `threadExecutionWidth` is 32; 64–128 is a
  reasonable search range, not a guaranteed optimum.
- **Tile shape:** at 320×180 cornell/hw, `--tilex 16 --tiley 8` measured
  0.773 ms vs 1.006 ms for the default 1-D mapping. At 640×360 the same tile was
  slower for hardware (1.059 vs 1.008 ms) and only slightly better for software.
  Tile shape is workload- and resolution-dependent; sweep it per scene.
- **`--leaf`:** changing the leaf size rebuilds the BVH and changes traversal
  order. It is a performance knob **and** an image-changing knob. In a short
  non-interleaved sweep, complex/hw leaf 16 measured 0.541 ms vs 0.941 ms at
  leaf 4, but the sweep was ordered and not repeated; treat that as a
  hypothesis to test, not a result. Cornell/hw did not improve monotonically.
  Always re-baseline hashes after changing leaf size.

---

## 6. Measurement findings

### 6.1 Absolute GPU time is not stable across sessions

The same binary and configuration produced very different absolute times with
no rendering change:

- cornell/mega/sw, 640×360, 2 spp, 3 bounces: 8.509 ms in the first post-build
  suite, 4.99 ms after adding a prewarm, 4.86–4.90 ms in interleaved repeats.
- cornell/mega/hw: 1.011 ms in one interleaved session, 1.855–2.02 ms in
  another period, then 1.010 ms again in the next interleaved session.
- A deterministic 3-repeat test of the same configuration produced
  **identical hashes** but GPU times of 1.73, 0.93, and 1.23 ms.

This is consistent with GPU DVFS/clock-state changes and external GPU
contention (display/WindowServer, background work), not with a rendering
change. The rank order was stable across sessions.

Consequences:

- A single `bench.sh` pass is suitable for a smoke test, not for a precise
  claim about absolute milliseconds.
- Use a prewarm, interleave configurations, repeat the whole matrix, and report
  medians and ranges from the same session.
- `gpu_ms_min` is often closer to the uncontended kernel time; `gpu_ms_median`
  is the typical value. Report both when the difference is large.

### 6.2 Warmup iterations were too short

`--warmup 2` calls `renderRun` twice, which is only a few milliseconds at
640×360/2 spp. That is not enough to leave a low-power GPU clock state. The
harness now performs an unmeasured prewarm (40 runs of complex/mega/hw at 16
spp by default) before the first measured row. `SKIP_PREWARM=1` disables it.

The first row is still the most likely to be affected by a cold process/clock;
if a result matters, run the whole matrix twice and compare.

### 6.3 GPU timer semantics

`renderRun` measures each command buffer with `GPUEndTime - GPUStartTime` and
sums across sample batches/command buffers. Accumulation is reset in a separate
command buffer outside the measured region. This means:

- The measurement includes command-buffer scheduling gaps and all dispatches in
  that sample batch.
- For non-mega architectures, `spd` is forced to 1, so each sample is a separate
  command buffer; per-sample ovtetoad is included.
- For mega, `spd` batches samples into one command buffer; this changes both
  the timing and (for some spp/spd combinations) the accumulation order.

### 6.4 Stage profiling changes the encoding

As noted in §5.3, the profiler creates separate encoders per stage. The
production hybrid path uses one encoder with `memoryBarrierWithScope`, while the
profiled path uses separate encoders. Therefore:

- Stage totals are not directly comparable to benchmark totals.
- The interval sum is less than the total by the unmeasured gaps; on hardware
  RT the gaps were 36–57% of the frame in the representative run (roughly
  40–60% across repeated runs).
- Use stage timings for relative attribution within a config, not as a complete
  breakdown.

### 6.5 PSNR definition

`compareRGB` sets `peak = max(|a|, |b|)` over the whole image and computes
`10*log10(peak²/mse)`. With HDR values up to ~20–30, the resulting dB is higher
than a unit-peak PSNR. Use it as an internal regression gate, not as a
cross-scene quality score.

---

## 7. Known limitations (not bugs)

These are deliberate or acceptable limitations of the lab, documented so they
are not mistaken for defects:

1. **Software vs hardware images are not bit-identical.** The hardware
   intersector uses a different triangle test and barycentric convention. They
   are compared with PSNR and mean, not hashes.
2. **The CPU oracle is scalar and single-threaded.** It is a correctness
   reference; GPU-vs-CPU timing ratios are not meaningful performance claims.
3. **The many-light fixture is approximate.** For N > 1, radiance scales as
   `8/N`; the N = 1 case keeps the original values. Total power is not exactly
   equal across N, and `scene.lights` counts double-sided records (2N).
4. **Glass is a single-ior, non-dispersive dielectric.** There is no spectral
   dispersion, nested-medium stack, or caustic-specific sampling.
5. **Russian roulette starts after bounce 3.** The last scheduled bounce only
   gathers emission/environment; it does not sample a BSDF or a light. The CPU
   oracle follows the same ordering.
6. **Stage-boundary timestamp sampling only.** The M4 does not support
   dispatch-boundary counter sampling, so per-dispatch attribution inside a
   command buffer is unavailable through this API.
7. **Build warnings remain.** `dispatch2D` is unused in the host, and four MSL
   shader parameters (`prevN`, `stg`, `accum`, `p`) are unused in specific
   kernels. They are benign but add noise to warning-clean builds.
8. **`--spd` and `--leaf` change image hashes.** This is expected from
   accumulation order and BVH traversal order, respectively; see
   `THINGS_TO_AVOID.md`.
9. **The harness writes one row per config per pass.** It does not automatically
   interleave repeats; the interleaved JSONL used above was produced with an
   explicit shell loop (documented in `RECOMMENDATIONS.md`).
10. **No denoising.** Low-spp images are noisy by design; image means and PSNR
    are computed on the raw linear accumulation.

---

## 8. Reproduction commands

Build and run the standard suite:

```sh
cd bench/pathtracer
./run.sh
QUICK=1 ./bench.sh
```

Focused parity sweep (200 rows, 40 groups):

```sh
rm -f /tmp/parity.jsonl
for scene in cornell simple complex lights; do
  for b in 1 2 3 4 5; do
    for arch in mega wavefront hybrid; do
      for backend in sw hw; do
        for shadow in inline split; do
          if [ "$arch" = wavefront ] && [ "$shadow" = inline ]; then
            continue
          fi
          ./build/ptbench --metallib build/pt.metallib \
            --scene "$scene" --arch "$arch" --backend "$backend" \
            --shadow "$shadow" --width 160 --height 90 \
            --spp 2 --bounces "$b" --runs 1 --warmup 0 \
            --bench --no-save --json /tmp/parity.jsonl >/dev/null
        done
      done
    done
  done
done
```

Interleaved performance run (the method used for the table in §5.2):

```sh
# One unmeasured prewarm, then three interleaved passes.
./build/ptbench --metallib build/pt.metallib \
  --scene complex --arch mega --backend hw --width 1280 --height 720 \
  --spp 16 --bounces 5 --runs 30 --warmup 0 --bench --no-save >/dev/null

rm -f results/interleaved_640x360_spp2_b3.jsonl
for rep in 1 2 3; do
  for scene in cornell simple complex lights; do
    for cfg in \
      mega:sw:inline mega:hw:inline \
      wavefront:sw:split wavefront:hw:split \
      hybrid:sw:inline hybrid:hw:inline \
      hybrid:sw:split hybrid:hw:split; do
      arch=${cfg%%:*}; rest=${cfg#*:}
      backend=${rest%%:*}; shadow=${rest##*:}
      ./build/ptbench --metallib build/pt.metallib \
        --scene "$scene" --arch "$arch" --backend "$backend" \
        --shadow "$shadow" --width 640 --height 360 \
        --spp 2 --bounces 3 --runs 5 --warmup 2 \
        --bench --no-save \
        --json results/interleaved_640x360_spp2_b3.jsonl >/dev/null
    done
  done
done
```

CLI regression checks (all must exit nonzero except the last):

```sh
chk() { ./build/ptbench --metallib build/pt.metallib "$@" >/dev/null 2>&1; echo "$? $*"; }
chk --scene nope --width 16 --height 16 --spp 1 --bounces 1
chk --width 0 --height 16 --spp 1 --bounces 1
chk --spp 1.5 --width 16 --height 16 --bounces 1
chk --runs 0 --width 16 --height 16 --spp 1 --bounces 1
chk --spd 2 --arch hybrid --width 16 --height 16 --spp 1 --bounces 1
chk --lights 4 --scene simple --width 16 --height 16 --spp 1 --bounces 1
chk --arch mega --shadow split --width 16 --height 16 --spp 1 --bounces 1

# Valid control: must exit 0.
chk --scene cornell --arch mega --backend sw --shadow inline \
  --width 16 --height 16 --spp 1 --bounces 1 --runs 1 --warmup 0 \
  --bench --no-save
```

Expected: the valid control exits 0; every invalid one exits 2 with a one-line
`ptbench: ...` message.

BVH audit:

```sh
for scene in simple complex lights; do
  ./build/ptbench --metallib build/pt.metallib --scene "$scene" \
    --check-bvh --width 64 --height 36 --spp 1 --bounces 1 --no-save
done
```

Determinism check:

```sh
for i in 1 2 3; do
  ./build/ptbench --metallib build/pt.metallib \
    --scene complex --arch hybrid --backend hw --shadow split \
    --width 160 --height 90 --spp 4 --bounces 4 \
    --runs 3 --warmup 1 --bench --no-save --json /tmp/det.jsonl >/dev/null
done
# All three image_hash values must match.
```
