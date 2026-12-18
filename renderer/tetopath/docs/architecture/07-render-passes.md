# 07 — Render passes and AOVs

**Sources (read-only spec):** `the external observation archive (02-render-passes.md)`,
`the external observation archive (01-kernel-archive.md)`; kernel-control and post rules from
`03-kernel-controls.md`, `04-post-lens.md`.

## 1. What the reference teaches (observed structure)

1. **Passes are first-class outputs with identity and gates.** The reference
   exposes a large pass vocabulary (beauty and light terms, geometry,
   identity, utility, volume, Cryptomatte, denoiser outputs), each with
   enable/disable and sample-budget controls.
2. **Raw data is separate from display.** A post-processing pass and an
   output-AOV layer apply the imager/post stack; raw passes are not
   tonemapped by accident. Tonemapping is an operation over pass ids.
3. **AOVs have consumers inside the renderer.** Denoise albedo, shading
   normal, hit distance, and roughness are auxiliary inputs, and the denoiser
   emits per-component results.
4. **A dedicated info-channel kernel mode exists.** Render-pass generation is
   a kernel-mode sibling of path tracing and direct lighting, not a host
   afterthought.
5. **Export is layered.** Single pass, all enabled passes, multi-layer EXR,
   and deep EXR are different verbs; export names become layer names.

## 2. tetopath pass model

Phase 4b ships five passes, and R3 adds a sixth diagnostic pass. They are
deliberately the ones the current transport can produce honestly:

| Pass | Components | Space | Post/display | Source in transport |
|---|---|---|---|---|
| `beauty` | RGB | linear HDR | yes | path-traced radiance |
| `normal` | XYZ shading normal | linear, scene (world) space | no | first-hit shading normal |
| `depth` | 1 (ray distance) | linear scene units | no | first-hit distance |
| `material` | 1 (material slot index) | categorical, stored as float | no | first-hit material index |
| `albedo` | RGB | linear | no | first-hit resolved albedo |
| `noise` | 1 (relative standard error) | unitless, `>= 0` | no | adaptive luminance variance (R3) |
| `motion` | 2 (screen pixels) | screen space | no | host reprojection of the primary-hit depth plane (P4) |
| `position` | XYZ | world space | no | host reconstruction of the primary hit from depth plus the camera basis (PC7) |

The pass set is closed. An unknown pass name is a plan error, matching the
material/texture honesty contract. `beauty` is always present; the other passes
are opt-in.

**Why these:** the first five are the minimum useful set for look
development and for the existing host denoiser seam; `noise` is the adaptive
estimator's own convergence statistic exposed for diagnosis (design 06 §5).
They need no new intersection, no UV attribute, no object identity, and no
motion data. Motion vectors are the exception: the P4 merge slice landed a
host-resolved `motion` pass from the primary-hit depth plane and an explicit
previous camera position (translation-only); see
`docs/design/06-aov-pass-plan.md`. PC7 adds `position` the same way: the
primary hit in world space is reconstructed from the depth plane and the
camera basis, so it adds no transport pass or film slot. Object ID, light
passes, Cryptomatte, and deep output stay out until their inputs exist.

### Pass entry, not render mode

A pass is an output channel, not a kernel mode. `KernelSettings.mode` selects
the transport (currently `PathTracing` only). A pass selects what the
transport writes in addition to beauty. This keeps the two axes from
multiplying: one kernel mode produces many passes.

The reference's info-channel mode is still the right *future* seam when pass
data needs its own sample budget or extra traversal. Phase 4b fuses the passes
into the existing transport kernel because that avoids a second full traversal
and keeps CPU/GPU parity simple. `../design/06-aov-pass-plan.md` records the
buffer contract and the split trigger.

### Raw data, one post stack

- Only `beauty` enters the post stack (`Denoise` → `HotPixels` → `Clamp` →
  `Bloom` → `LensFlare` → `Glare` → `ChromaAberration` → `Vignette` → display
  → `Dither`, per `design/64` PF0/PF2–PF7).
- `normal`, `depth`, `material`, `albedo`, and `noise` bypass exposure,
  display transform, and dither. They are written as linear float data.
- `noise` is not a primary-hit channel: it is derived on the host from the
  adaptive estimator's `(sum L, sum L^2, count)` state and is zero when the
  gate is off.
- `material` is categorical. It is stored as a float payload for buffer
  uniformity but must not be filtered, averaged across edges, or tonemapped.
- `normal` is averaged per sample and normalized at resolve; a zero vector
  means background.
- `depth` is the average first-hit distance; `0` means background. It is a
  ray distance, not a z-buffer depth, until a camera-space depth pass is
  explicitly added.
- `albedo` is the average resolved base color at the first hit; background is
  black.

### Denoising seam

The existing `Denoise` post layer keeps operating on beauty. When `normal` and
`albedo` are enabled, the plan is to pass them to the denoiser as guidance in
a later slice. The first AOV slice must not pretend to denoise data passes:
`Denoise` never touches them.

## 3. Output surface

Phase 4b extends the existing `outputs` array rather than inventing a second
graph:

```json
"outputs": [{
  "name": "main",
  "filePath": "build/beauty.exr",
  "post": [{"type": "Denoise"}, {"type": "Dither"}],
  "passes": [
    {"channel": "beauty"},
    {"channel": "normal", "filePath": "build/normal.exr"},
    {"channel": "depth",  "filePath": "build/depth.exr"},
    {"channel": "material", "filePath": "build/material.exr"},
    {"channel": "albedo", "filePath": "build/albedo.exr"}
  ]
}]
```

- `passes` is optional. Absent means the legacy behavior: one post-processed
  beauty file at `filePath`.
- `samples` per pass is reserved and defaults to `0` = use the kernel sample
  budget. Phase 4b rejects a non-zero value with an explicit error until the
  info-channel kernel lands.
- `filePath` is required unless the CLI provides an output directory; the
  deterministic default is `<beauty-stem>_<pass>.<ext>`.
- CLI: `--aovs beauty,normal,depth,material,albedo,noise` and `--aov-dir DIR`.
  Unknown names fail. Only requested passes allocate buffers.
- Float passes require a float writer. Phase 4b adds a minimal uncompressed
  scanline EXR writer; TGA remains the display-referred beauty fallback.
  Writing depth/normal as 8-bit TGA is explicitly not an AOV implementation.

The schema is an additive v1 extension. Format v2 can promote the pass
entries to `RenderPass` items when the graph editor needs to wire them; the
behavioral contract above stays the same.

## 4. Color and filtering rules

| Pass | Storage | Filtering on read | Display transform | Dither |
|---|---|---|---|---|
| `beauty` | linear HDR float | normal pixel reconstruction | `KernelSettings.display` | optional |
| `normal` | linear float, `[-1,1]` expected | none / nearest for data consumers | never | never |
| `depth` | linear float, `>= 0` | none / nearest | never | never |
| `material` | float category id | nearest only | never | never |
| `albedo` | linear float, `[0,1]` expected | none / nearest | never | never |

The display stack may resize or blur beauty; data passes are never resampled
as a side effect of that stack. A consumer that wants a resampled data pass
must ask for it explicitly.

## 5. Failure and honesty rules

- unknown pass name, duplicate pass, or a non-beauty output with no float
  writer → plan error;
- `passes` present but empty → error (use no `passes` for legacy beauty);
- unsupported per-pass sample budget → error, not silent ignore;
- material ID requested from a scene with unresolved material indices →
  plan error;
- no fake AOV: a requested pass is computed or the render fails.

## 6. Tests (implemented)

`tests/aov_smoke.cpp` (100 checks) and `tests/gpu_parity.cpp` (561 checks)
cover:

- CPU/GPU parity for each pass on the demo, mesh/BVH, and material scenes;
- `beauty` byte-identity with the legacy path when no extra passes are
  requested;
- normal unit-length after resolve, background zero, no NaN;
- depth finite and non-negative, background zero, CPU/GPU within tolerance;
- material ID integral and valid, exact across progressive passes;
- albedo finite and non-negative with black background, CPU/GPU within
  tolerance;
- disabled/unrequested passes allocate no buffers (the plan mask is zero);
- unknown pass, duplicate pass, empty pass list, multiple outputs, and
  unsupported per-pass sample budgets fail loudly;
- data passes never receive exposure/display/dither;
- `.tga` data-pass rejection and float EXR structure.

See `../design/07-parity-roadmap.md` for the gate list and tolerances.

## Open questions

- Normal convention: shading normal (current plan) vs geometric normal vs
  both. The reference exposes both; tetopath starts with shading.
- Depth definition: ray distance vs camera-space z vs normalized depth. A
  camera-z pass is a follow-up, not a silent reinterpretation.
- First-hit vs averaged identity at mixed edges (material ID and depth).
- Per-pass sample budgets and run-after-beauty scheduling; these need the
  dedicated info-channel kernel.
- Denoiser guidance: whether the host bilateral proxy gains anything from
  albedo/normal, or awaits a real denoiser.
- Multi-layer EXR and layer naming; deferred to the format/export slice.
- Object ID, render-layer ID, cryptomatte, and light passes; all need inputs
  the current scene does not carry. Motion vectors are the exception: the P4
  merge slice landed a host-resolved `motion` pass from the primary-hit depth
  plane and an explicit previous camera position (translation-only); PC7 adds
  a host-resolved `position` pass from the same depth plane plus the camera
  basis. See `docs/design/06-aov-pass-plan.md`.
