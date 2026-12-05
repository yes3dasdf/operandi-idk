# F3 — internal film resolution, 2026-11-03

Fixture `materials`, Metal (Apple M4), 640×360 output, 16 spp, 1 warmup +
3 measured runs. `raw.jsonl` is the unedited CLI bench rows; `meta.json`
records the command and device.

| film_scale | internal film | paths | wall median | GPU wait median |
|---:|---|---:|---:|---:|
| 1 | 640×360 | 3,686,400 | 7.45 ms | 6.93 ms |
| 2 | 1280×720 | 14,745,600 | 21.57 ms | 20.52 ms |
| 4 | 2560×1440 | 58,982,400 | 81.86 ms | 79.01 ms |

The output/display extent stays 640×360 for every row. Scale 2/4 trade path
count for AA: the sample budget is per internal pixel, so scale 2 traces 4×
and scale 4 traces 16× the scale-1 paths. Scale 1 remains the default and is
byte-identical to the historical render.

Image gate: `film_scale_smoke` (51 checks with the canonical case) pins the
CPU output extent, stats, AOV downsample, invalid-scale rejection, and scale-1
byte identity; `gpu_parity` adds CPU/Metal parity at scale 2/4 (mean 0.000000
in this run) and the scale-2 AOV downsample. The exact F3 gate — a 2×2 CPU
render of the 640×360/16 spp baseline — resolves to the same image modulo AA
with `TETOPATH_FILM_SCALE_BASELINE=1`: mean absolute difference **0.004018**
(threshold 0.06).
