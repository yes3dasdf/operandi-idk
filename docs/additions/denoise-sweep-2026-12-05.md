# Denoise sweep (2026-12-05)

The Q3 comparison artifact for the tetopath Preview: how each denoise arm
trades error for time at 1, 4 and 16 samples. It is a curve, not a verdict,
and it is also the evidence that the Preview's `auto` arm does not reach the
film it displays (see "What the numbers say").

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
| 1 | off | off | 3.2 | 0.010987 |
| 1 | auto | bilateral fallback: OIDN support was not compiled in | 4.9 | 0.010987 |
| 1 | metalfx | metalfx | 1456.4 | 0.010409 |
| 4 | off | off | 2.4 | 0.008962 |
| 4 | auto | bilateral fallback: OIDN support was not compiled in | 2.6 | 0.008962 |
| 4 | metalfx | metalfx | 3.8 | 0.010028 |
| 16 | off | off | 4.4 | 0.006827 |
| 16 | auto | bilateral fallback: OIDN support was not compiled in | 5.1 | 0.006827 |
| 16 | metalfx | metalfx | 11.0 | 0.009108 |

The 1-spp MetalFX time includes its one-time setup; later samples cost
single-digit milliseconds.

## What the numbers say

- **`auto` is byte-identical to `off`.** That is not a dead filter. tetopath's
  bilateral/OIDN/atrous denoise is a display-stage post: `apply_post` takes
  the linear film to display bytes, and the linear-film snapshot the Preview
  reads is raw unless MetalFX ran (`effective_film()` in `supervisor.cpp`).
  So on this host the filter runs, reports its fallback in the status bar,
  and changes nothing on screen. Making it visible is Q3b in
  `tetopath-integration-todo.md` (publish the post-denoised linear film, or
  display the engine's bytes and skip the Preview's tone map).
- **MetalFX reaches the film** (it denoises the raw film itself and the
  snapshot serves `metalfx_film`). It helps at 1 spp (0.0104 vs 0.0110) and
  is slightly worse at 4 and 16 spp (0.0100 vs 0.0090, 0.0091 vs 0.0068).
  A static camera with no motion vectors is the worst case for a temporal
  filter, so this is the engine's E2/E3 question (`docs/denoise-options.md`),
  not a reason to drop the arm. It is also why the sweep reports rather than
  asserts a threshold.

## Limits

- OIDN is a build-time option (`third_party/oidn`); the vendored snapshot
  does not carry it, so this sweep cannot compare OIDN against MetalFX, and
  the `auto` row measures the bilateral floor even if OIDN would change the
  display stage.
- A static camera keeps MetalFX's temporal history simple; a moving camera
  and the temporal-stability metric are tetopath's E3 work
  (`docs/denoise-options.md` §6).
- The scene is one cube and one sky. A textured/shadowed scene would show
  the filters' edge behaviour better; add one if a decision depends on it.
