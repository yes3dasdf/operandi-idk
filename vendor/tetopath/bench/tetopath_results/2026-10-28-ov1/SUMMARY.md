# tetopath OV0/OV1 baseline — 2026-10-28

Immutable raw artifact: `raw.jsonl` (18 rows), `meta.json`. This summary is a
reading of that artifact, not a second measurement.

## Conditions

| | |
|---|---|
| Device | Apple M4, 12124 MiB working set |
| OS | macOS 26.7.2 |
| Metal | 32023.921 (Metal toolchain 27.1.266.1) |
| Commit | `8afe846` (dirty: yes — OV0/OV1 working tree) |
| Fixtures | `demo materials runtime/imported1.mrx` |
| Resolution / spp / depth | 640×360 / 2 / 3 |
| Protocol | one 1500 ms prewarm at 1280×720/16 spp per fixture+config, then 3 repeats × 5 runs, 2 discard warmups, interleaved `hw, sw` |
| Metric | `gpu_wait_ms` (Metal), min and median-of-per-repeat-medians |

Absolute milliseconds move with clock state. Only the same-session `hw`/`sw`
ratio for the mesh fixture is a claim here.

## Result

```
fixture                  backend config res         spp depth trav   median ms      min      max  spread    as ms  reuse reps
demo                     metal   hw     640x360       2     3 sw         1.179    0.864    1.464   50.8%    0.000    0/3    3
demo                     metal   sw     640x360       2     3 sw         1.102    0.867    2.341  133.7%    0.000    0/3    3
materials                metal   hw     640x360       2     3 sw         1.311    1.029    2.866  140.1%    0.000    0/3    3
materials                metal   sw     640x360       2     3 sw         1.331    0.953    3.233  171.3%    0.000    0/3    3
runtime/imported1.mrx    metal   hw     640x360       2     3 hw         0.974    0.595    1.596  102.8%    0.000    3/3    3
runtime/imported1.mrx    metal   sw     640x360       2     3 sw         1.775    1.189    2.794   90.4%    0.000    0/3    3
```

## Reading

- **The mesh fixture is the only hardware-traversal case.** `runtime/imported1.mrx`
  carries a 192-triangle subdivided cube, so `--traverse hw` reports
  `traversal: hw`, builds one primitive acceleration structure, and the
  measured rows report `as_reused: true` with `as_build_ms: 0`. The prewarm
  pass paid the build; the measured matrix is steady state, as the protocol
  requires.
- **`demo` and `materials` have no triangles.** Asking for `hw` there does not
  build an empty acceleration structure and does not silently claim hardware
  traversal: the row reports `traversal: sw` because there is nothing to
  accelerate. The `hw`/`sw` timings are therefore the same software path, which
  is why they agree within noise.
- **Same-session hardware ratio on the mesh fixture:** min 1.189 → 0.595 ms
  (2.00×), median 1.775 → 0.974 ms (1.82×). This is below the lab's 6.33×
  reference because that number included its own geometry layout and light
  work; it is not copied as a target.
- **Spread is high** (51–171%) because each cell is about 1 ms and the
  measurement is `gpu_wait_ms` for a very short dispatch. The design protocol
  quotes `min` for kernel comparisons; use the min ratio, not the median ratio,
  when comparing traversal backends. A later phase that makes each cell longer
  will tighten this; do not "fix" it by loosening the protocol.
- The artifact was regenerated after the final defensive shader guard
  (degenerate-normal fallback). The guard does not change any non-degenerate
  hit, and all four hashes are identical to the first run.
- The software hashes inside each group are identical across the three repeats
  (`0x9ab74509fba53258` demo, `0x076cbddaba563d79` materials,
  `0x0250496e5d2c3363` mesh-software, `0x406111105b92f545` mesh-hardware). The
  hardware hash is recorded for drift detection only; it is never compared with
  the software hash.

## Pre-OV1 baseline

The pre-overhaul baseline is not overwritten. `bench/pathtracer/baseline_2026-10-28`
is the lab artifact; this directory is the first tetopath in-tree baseline with
the compact geometry, 32 B nodes, and retained acceleration structure.
