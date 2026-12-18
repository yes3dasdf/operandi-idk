# 06 — AOV / render-pass plan (Phase 4b)

**Status:** implemented 2026-10-27. The fused-kernel slice, host resolve, EXR
writer, CLI flags, scene pass schema, and parity gates are in the build.
**R3 extension (2026-11-03):** a sixth diagnostic pass, `noise`, derived on the
host from the adaptive estimator (§5). No kernel binding or `Frame` change.
**Sources:** `../architecture/07-render-passes.md` (behavior),
`the external observation archive (02-render-passes.md)` (evidence),
`the external observation archive (03-kernel-contract.md)` (buffer/mode evidence),
`03-kernelplan.md` (GPU contract), `05-kernel-post.md` (post/display).

This page freezes the first AOV slice so the CPU reference, the Metal kernel,
the scene reader, the CLI, and the tests change together.

## 1. Scope

Ship six passes:

```
beauty | normal | depth | material | albedo | noise
```

`beauty` is always produced. The other five are opt-in and produce linear
float data. `normal`/`depth`/`material`/`albedo` come from the primary hit;
`noise` is a diagnostic derived from the adaptive estimator (R3, §10). No
object IDs, light passes, cryptomatte, deep output, or per-pass sample budgets
in this slice.

**P4 extension (TetoRender merge, 2026-12-02):** `motion` is a seventh,
host-resolved pass. The transport only accumulates the primary-ray depth plane;
`resolve_motion_aov` reconstructs the pixel-centre hit from the averaged depth
plane and reprojects it through a previous camera position (translation-only,
the TetoRender AOV motion contract). It consumes no RNG and is exactly zero
when no previous camera is supplied, so the default image and the existing
`kAovBitAll` gates are unchanged. `--previous-camera X,Y,Z` supplies the
reprojection origin; the EXR stores the x component in R and y in G (B stays
zero). See `phase.md` P4 and `include/tetopath/aov.h`.

**PC7 extension (fog height falloff, 2026-12-08):** `position` is an eighth,
host-resolved pass. It reuses the same depth plane and camera basis as
`motion`: `resolve_position_aov` reconstructs the pixel-centre primary hit in
world space (`origin + direction * depth`) and leaves a background pixel at
(0,0,0). It is a post guide for `Fog` height falloff and an ordinary EXR data
pass; it is not a transport film slot and is not in `kAovBitAll`, so the
design/60 film layout is unchanged. Requesting `position` alone forces the
internal depth write, just like `motion`.

The pass *set* is closed. Unknown names fail the plan.

## 2. Why a fused kernel first

The shipped `render_sample` is one thread per pixel, one traversal per
sample. The AOV writes are fused at the primary hit: a few stores and no
second traversal. A separate info-channel kernel (the reference's model) is
the right move when:

- passes need their own sample budget or ordering;
- passes need a different traversal (e.g. object IDs without shading);
- the extra buffers make the beauty kernel register- or bandwidth-bound.

Until one of those is measured, fusing is the honest, parity-friendly choice.
`render_info` is a reserved future entry point, not shipped dead code.

## 3. Data layout

The film buffer stays as it is: interleaved linear RGB float per pixel
(`binding 7`). Two optional `float4` buffers carry the four data passes:

| Binding | Buffer | Per pixel | Resolve |
|---:|---|---|---|
| 7 | `accum` | `float` RGB | divide by sample count |
| 8 | `materials` | material slot | unchanged |
| 9 | `textures` | texture slot | unchanged |
| 10 | `aov_geometry` | `float4(xyz normal, w depth)` | normal: sum, normalize; depth: sum / samples |
| 11 | `aov_surface` | `float4(rgb albedo, w material id)` | albedo: sum / samples; material: first sample |

- `normal` and `depth` share a buffer because both are first-hit geometry
  data. `albedo` and `material` share the other because both come from the
  resolved first-hit material.
- The host allocates a buffer only when its pass is requested. `aov_mask`
  tells the kernel which writes are valid; an unallocated binding is not
  dereferenced. Bindings 10/11 are always bound; the host supplies a 16-byte
  dummy when the corresponding mask has no bits.
- Background: normal `(0,0,0)`, depth `0`, albedo `(0,0,0)`, material `-1`.
- Material IDs are stored as floats but are categorical. Never average them
  across samples or edges. The resolve takes the first sample's ID; a later
  coverage-aware scheme must be an explicit change, not a silent average.

### Frame changes

Phase 4b kept `Frame` at 224 bytes by using one former float pad as an
unsigned mask; Phase 4c appends an adaptive `float4` and grows it to 240
bytes (`08-adaptive-sampling.md`). The mask field is:

```
uint aov_mask;   // bit 0 normal, 1 depth, 2 material, 3 albedo, 4 noise
```

The MSL and C++ structs must change together; `static_assert(sizeof(Frame) ==
224)` stays. If a later slice needs more flags, grow the struct and bump both
asserts rather than stealing another field.

## 4. Sampling and parity contract

The AOVs use the same samples, the same camera rays, the same hit, and the
same material evaluation as beauty. There is no second RNG stream and no
separate jitter sequence. Consequences:

- CPU and GPU resolve the same sample set; parity is the existing
  float-vs-double tolerance, except material ID, which must match exactly
  away from mixed edges.
- Progressive accumulation works unchanged: every pass adds its AOV
  contribution into the same buffers. Resolve happens on the host after the
  final sample.
- A one-shot dispatch and a progressive dispatch must produce the same AOV
  buffers (same gate as beauty).

The CPU reference computes the AOVs in the same inner loop:

- on a primary hit, store `normal`, `t`, `albedo`, `material`;
- on a primary miss, store background values;
- accumulate `normal`/`depth`/`albedo`; keep the first sample's material.

Do not add a second render loop for AOVs; that would double the oracle surface
and invite drift.

## 5. Resolve and output

Host resolve after transport:

| Pass | Resolve | Value written |
|---|---|---|
| beauty | `sum / samples` | linear HDR RGB |
| normal | `sum / samples`, normalize | `[-1,1]` XYZ; zero for background |
| depth | `sum / samples` | `>= 0` scene units; `0` background |
| material | first sample | categorical float; `-1` background |
| albedo | `sum / samples` | linear RGB |
| noise | adaptive state | relative standard error of mean luminance; `0` gate off |

When adaptive sampling is enabled (Phase 4c), `samples` above is each pixel's
**actual count**, not the requested budget. `resolve_aovs` accepts an optional
per-pixel count array; material remains the first global sample's categorical
slot. With the gate off the count is uniform and the Phase 4b behavior is
unchanged (`08-adaptive-sampling.md`).

### Noise-estimate AOV (R3)

`noise` is the per-pixel **relative standard error of the mean luminance**:

```
mean = sum(L) / n
var  = max(0, sum(L^2)/n - mean^2)
noise = sqrt(var / n) / mean        (0 when mean <= 0)
```

This is the same statistic the adaptive gate compares against
`adaptiveStrength`, so the pass is a direct diagnostic of why a pixel stopped
or kept integrating. It is derived on the host from state that already exists:

- CPU: `pixel_sum_lum`, `pixel_sumsq_lum`, `pixel_count`;
- Metal: the `adaptive_state` `float4(sum_lum, sumsq_lum, count, converged)`.

No kernel write, binding, or `Frame` change is involved. The buffer starts at
zero and is only filled when the adaptive gate is active
(`adaptive && spp >= adaptiveMinSamples`); otherwise the pass is a zero plane.
A black pixel reports `0` rather than an undefined ratio. The scalar EXR
channel name is `noise`.

- `.tga` beauty goes through `build_post_settings` + `apply_post` exactly as
  today (display-referred, quantized).
- `.exr` beauty is the **raw linear HDR** transport result. This is a
  deliberate Phase 4b deviation: the post stack is display-referred and is
  not baked into a linear HDR deliverable. The same scene can be rendered to
  `.tga` for the look and `.exr` for the linear plate.
- Data passes go straight to the float writer. No exposure, display
  transform, dither, denoise, clamp, CA, or flare.
- Phase 4b adds a minimal uncompressed scanline EXR writer for float data.
  TGA remains available for display-referred beauty. A **data pass** path
  must be `.exr`; a data pass with a `.tga` (or non-EXR) path fails loudly.
  Beauty may be `.tga` while data passes are `.exr`; the writer choice is per
  file.
- File naming: an explicit `filePath` on a pass wins; otherwise
  `<beauty-stem>_<pass>.exr` in the output directory (or `--aov-dir`).

## 6. Scene and CLI surface

### Scene

Additive v1 extension to `outputs[]` (see `00-format.md` §3.12):

```json
{
  "name": "main",
  "filePath": "build/beauty.exr",
  "post": [{"type": "Denoise"}],
  "passes": [
    {"channel": "beauty"},
    {"channel": "normal", "filePath": "build/normal.exr"},
    {"channel": "depth"},
    {"channel": "material", "filePath": "build/material.exr"},
    {"channel": "albedo"}
  ]
}
```

- `passes` absent → legacy beauty-only output with output-level post.
- `passes` present → non-empty, unique channels; `beauty` optional but always
  produced; only listed data passes are allocated/written.
- `filePath` on a pass is optional. The output's `filePath` is the beauty
  path for legacy and for the beauty pass.
- `samples` is reserved. Phase 4b accepts only `0`/absent and fails on a
  non-zero value with "per-pass sample budgets need the info-channel kernel".

### CLI

```
tetopath render scene.mrx -o build/beauty.exr --aovs beauty,normal,depth,material,albedo,noise
tetopath render scene.mrx -o build/beauty.exr --aovs normal,depth --aov-dir build/aov
```

- `--aovs` absent uses the scene's `outputs[].passes`; if the scene has no
  pass list, it falls back to `beauty`. An explicit `--aovs` overrides the
  scene list for that invocation.
- `-o` overrides the scene/output beauty path; absent `-o` uses the scene
  output `filePath`, then `beauty.tga`.
- `--aov-dir` sets the default directory for passes without a `filePath`.
- Unknown pass names, duplicate names, and data passes with a `.tga` or
  non-EXR path are errors.
- The summary line lists each written pass and its sample count. Beauty is
  always listed first.

### App

The progressive view continues to display beauty only. The AOV buffers are
allocated only when the scene/CLI requests them; the app does not grow a pass
selector until the inspector UI exists.

## 7. Implementation order

1. Scene/plan: parse the pass list, validate, allocate masks and output
   paths; `AovPlan` lives beside `EnginePlan` in `include/tetopath/aov.h`.
2. CPU reference: extend the inner loop and resolve; add the float EXR
   writer (`src/core/aov.cpp`, `src/core/exr.cpp`).
3. Metal: `Frame.aov_mask`, bindings 10/11, primary-hit writes, host resolve
   (`src/gpu/kernels.metal`, `src/gpu/device.mm`).
4. CLI/app: `--aovs`, `--aov-dir`, `.exr` beauty, per-pass summary, error
   paths.
5. Tests: `tests/aov_smoke.cpp`, `gpu_parity` AOV cases for demo, cube/BVH,
   and material scenes, plus progressive-vs-one-shot.
6. Docs: status flipped here and in `../../PROJECT.md`; deviations recorded
   below.

All steps landed together; the CPU reference remains the oracle.

## 8. Acceptance gates (verified)

`tests/aov_smoke.cpp` (100 checks) and `tests/gpu_parity.cpp` (561 checks)
cover the slice (the suite also carries the later adaptive gate):

- `beauty` only: byte-identical post output to the legacy path. The AOV smoke
  compares beauty with and without the mask.
- `normal`/`depth`/`albedo`/`material` on the demo, cube/BVH, and material
  scenes: CPU/GPU within the existing mean/outlier tolerance; material ID
  exactly equal away from silhouettes. `gpu_parity` gates all three scenes.
- Progressive vs one-shot AOV buffers identical. `gpu_parity` compares all
  four data passes and the categorical material ID.
- Resolve invariants: unit normals, zero background, no NaN/Inf, depth
  non-negative. `aov_smoke` and `gpu_parity` check both backends.
- Data passes unaffected by exposure/display/dither/denoise. `aov_smoke`
  renders the same scene with exposure 3, ACES, and dither on and compares
  the raw AOV buffers.
- Unknown pass, duplicate pass, non-zero per-pass samples, non-EXR data pass,
  empty pass list, and multiple outputs all fail loudly.
- No file is written for an unrequested pass; the CLI writes only planned
  passes.
- `noise` is finite and non-negative; it is a zero plane when the adaptive gate
  is off and is populated on both backends when the gate is on. `aov_smoke`
  checks the zero and active cases; `gpu_parity` compares the CPU/GPU planes
  (exact zero when off, tolerance parity when on).

## 9. Deliberate omissions

- per-pass sampling and run-info-after-beauty ordering;
- a separate `render_info` kernel;
- object/render-layer IDs, Cryptomatte, deep output;
- motion vectors are **landed** as the P4 host-resolved `motion` pass; a
  temporal consumer (history, disocclusion) is still out of scope;
- world position is **landed** as the PC7 host-resolved `position` pass for
  Fog height falloff; a separate info-channel traversal is still out of scope;
- light 1–8 / diffuse / reflection split passes;
- multi-layer EXR, PNG 16-bit, deep EXR;
- denoiser guidance use of albedo/normal (the buffers exist; the consumer
  comes later).

## Open questions

- **Resolved for Phase 4b:** `material` is the first global sample's slot
  (deterministic, cheap); `depth` is the primary ray distance; the float EXR
  writer ships with the slice because 8-bit data passes would be dishonest.
- Do data passes need a coverage/alpha channel before they are useful in
  compositing? Background encoding currently uses zero/-1. A coverage pass is
  a candidate for the next AOV slice.
- When the info-channel kernel lands, does it re-traverse or consume a
  compacted sample/film buffer? The reference reflection shows compacted
  sample data, but the schedule is not evidenced.
- Modal vs first-sample material ID at mixed edges. First sample is shipped;
  modal is a deliberate future change, not a silent average.
- Multi-layer EXR and layer naming remain Phase 6 work; Phase 4b writes one
  file per pass.
