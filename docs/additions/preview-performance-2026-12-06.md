# Preview performance and memory (2026-12-06)

The P2 measurement for the tetopath Preview: how long a 1080p preview takes to
show its first frame and refine, how much of a frame's cost is Operandi's
handoff, and whether repeated starts grow the process. It measures before any
handoff change, so a later IOSurface/shared-texture decision (the 4K question)
has a baseline.

## Method

Two ignored probes in `crates/operandi-tetopath/src/preview.rs`.

`preview_performance_sweep` renders the unit cube with the studio sky at
1920×1080 through `render_preview_live`, the same entry the Preview's worker
calls. Each backend runs twice: **cold** is the first start in the process,
**warm** is the restart the Preview makes when the camera or scene changes
(every start opens a fresh native session and rebuilds the packet). The frame
callback records when each film arrived; `first_frame_ms` covers packet build,
session open, plan build and the first sample. `median_handoff_ms` is
`film_to_image` in the callback — the linear RGB → exposed RGBA conversion the
worker does before the texture upload. The arms run to convergence or the time
limit, whichever comes first.

`preview_repeated_starts_do_not_grow_memory` runs four warm-up 1080p starts,
reads RSS, runs twelve more and reads it again. Four warm-ups let allocator
arenas and Metal's driver settle; the twelve measured starts are the Preview's
real open–render–drop cycle.

```bash
cargo test --release -p operandi-tetopath --features tetopath -- \
  preview_performance_sweep --ignored --nocapture
cargo test --release -p operandi-tetopath --features tetopath -- \
  preview_repeated_starts_do_not_grow_memory --ignored --nocapture
```

## Results

Environment: Apple M4, macOS 26.7.3, Metal backend and the CPU oracle, the
vendored build from `scripts/build-tetopath.sh`.

### 1080p frame delivery

| backend | pass | spp | first frame (ms) | frames | median gap (ms) | median handoff (ms) | max handoff (ms) | total (ms) |
|---|---|---|---|---:|---:|---:|---:|---:|---:|
| Metal | cold | 512 | 77.1 | 16 | 215.7 | 3.42 | 5.10 | 3154 |
| Metal | warm | 512 | 30.2 | 16 | 216.4 | 3.42 | 3.56 | 3162 |
| CPU | cold | 4 | 729.7 | 1 | — | 3.57 | 3.57 | 771 |
| CPU | warm | 4 | 733.4 | 1 | — | 3.48 | 3.48 | 774 |

A further two runs of the same probe gave 98.4 / 30.1 ms and 113.4 / 33.0 ms
for the Metal first frames and 3.42–3.46 ms median handoff (9.65 ms worst in
one cold run); the cold number moves with the shader cache and buffer setup,
the warm one stays near 30 ms.

### Repeated starts

| starts | RSS before | RSS after | growth |
|---:|---:|---:|---:|
| 12 × 1080p Metal | 480 256 kB | 480 432 kB | 176 kB |

Growth is under 15 kB per start, so the native session, its Metal objects,
the callback buffers and the temp packet folder are all released.

## What the numbers say

- **A warm restart is interactive.** The first 1080p frame arrives in about
  30 ms once the process has rendered once, and 77–113 ms cold. That covers
  the whole path from packet build through the first sample, which is what a
  camera drag pays after the Preview's existing debounce.
- **Progressive refinement is tetopath's publish batch, not the handoff.**
  The film advances every ~216 ms, which is 32 samples per pixel at 1080p
  (16 publishes for 512 spp). Operandi's linear → RGBA handoff costs ~3.4 ms
  typically (under 10 ms worst), about 1.6% of the gap, so the handoff is not
  the bottleneck. Changing it would not make the picture refine faster.
- **The CPU oracle is the test backend.** 1080p at 4 spp takes ~0.73 s, about
  185 ms per sample; it is not the interactive path.
- **4K is a later question.** The handoff scales with pixels: ~14 ms at 4K if
  nothing else changes, still small beside a publish batch four times as long.
  The current numbers do not argue for an IOSurface/shared-texture path in v1;
  revisit it if a 4K preview profile shows the handoff or texture upload
  dominating.

## Limits

- One cube and the studio sky keep the render cheap. A heavy scene spends its
  time in shading and tracing, not in the handoff, so these frame percentages
  are an upper bound for the handoff's share.
- RSS does not see every kind of GPU allocation. The probe rules out growth in
  the process's own memory and in driver mappings that show up in RSS; Metal's
  internal accounting would need its own instrumentation to be exhaustive.
- The cold first frame depends on the OS shader cache. Compare warm numbers
  between builds; use cold numbers only within one session.
- The probe ends at `film_to_image`; the Preview's egui texture upload happens
  afterwards on the UI thread and is not timed here. It is one RGBA upload per
  published frame (8 MB at 1080p), so profile the UI thread separately if the
  app feels slower than these worker numbers.
