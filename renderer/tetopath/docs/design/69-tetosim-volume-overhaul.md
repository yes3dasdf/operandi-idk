# 69 — Tetosim volume overhaul: a pyro plume path for tetopath

**Status:** TV0 (contract and intake), TV1 (CPU emission/absorption), TV2
(Metal emission/absorption with CPU parity) and TV3 (one-scatter with jittered
transmittance shadows, HG `g`, `singleScatterFactor`, and temperature/flame
AOVs) landed 2026-11-25; TV4–TV5 remain proposed. TV0 adds the scene v3 `Volume` item, the `.tpvol` container and
reader, `PlanVolume`/payload records, plan resolution, `--frame-index` plumbing,
and the `volume_smoke` gates. TV1 adds the CPU bounds/trilinear sampling,
jittered camera-ray march, blackbody emission gated by `flame`, Beer–Lambert
absorption, the `volumeDepth`/`density` AOVs, and the analytic gates. TV2
mirrors that march in MSL, packs the volume descriptor into the reserved Frame
lanes, carries the sample stream and volume AOV sums through the unused Metal
NRC buffer slots, and passes `gpu_parity`'s 0.004 max-abs gate (measured
2e-6), including both volume AOVs. TV3 adds one HG scatter event with its own
jittered transmittance march (capped by `shadowSteps`): the environment is
sampled from the phase distribution (so the phase cancels), while the sun and
the existing light table are explicit NEE samples with surface any-hit
visibility. `singleScatterFactor` scales the estimate and 0 exactly recovers
the TV1/TV2 image. A unit-albedo furnace returns ~0.98 of a unit environment
for any `g`; point-light, sun and CPU/Metal parity are 2e-6. TV5's
ramp/multiple-scatter work remains proposed.
**Sources:** `<analysis-workspace>/tetosim/docs/17-RENDER-INTEROP.md` (export
boundary), `<analysis-workspace>/tetosim/docs/18-TETOPATH-RENDERER.md` (capability
assessment), `<analysis-workspace>/tetosim/docs/NODE-FLAME-PLUME.md` (plume stages),
`<analysis-workspace>/tetosim/docs/06-FLAMES.md` (`flame` lifetime and temperature
semantics), `<analysis-workspace>/tetosim/src/sim/VolumeDump.{h,cpp}` (`.tetov`
frame layout), `<analysis-workspace>/tetosim/src/sim/SimCache.{h,cpp}`
(`cache.json`), and this tree's `include/tetopath/plan.h`, `image.h`, `aov.h`,
`render.h`, `supervisor.h`, `src/core/render.cpp`, `src/gpu/device.mm`,
`src/gpu/kernels.metal`, `docs/design/00-format.md`,
`docs/design/19-proposed-integrations.md` §9.

**Decision:** make `tetopath` the final-frame renderer for the `tetosim` flame
plume by adding a native **heterogeneous volume** path, delivered CPU-oracle
first and then on Metal. The first slice is emission/absorption, not a VDB
renderer and not Houdini-parity pyro. `tetosim` keeps its `.tetov` cache as the
public contract; a process-boundary adapter owns the translation into a
tetopath scene. No vendor content, no external renderer, no USD.

---

## 0. Summary

`tetosim` can already bake a render-ready flame plume: a frame sequence of
named float fields (`density`, `temperature`, `flame`, `vel.x/y/z`) plus a
self-describing `cache.json`. `tetopath` has the GPU machinery to upload and
sample 3D data, but it has no participating-medium transport: every primitive
is a surface (analytic sphere/plane, mesh/BVH, OSL SDF), and the roadmap
records subsurface/participating media as **N7, deferred**
(`docs/design/19-proposed-integrations.md` §9).

This page owns the overhaul that closes that gap:

- one native `Volume` scene item and one multi-field payload container;
- one heterogeneous **emission/absorption** ray-march (scattering optional);
- transmittance shadow rays through the same grid;
- volume AOVs (`volumeDepth`, `density`, `temperature`, `flame`);
- a CPU reference implementation and a Metal implementation that pass the
  existing parity discipline;
- a frame-index contract that lets an adapter render `frame_%04d` sequences
  without adding an animation system to the renderer.

The first acceptance target is deliberately narrow: the `tetosim` R1 plume
cache renders with glowing hot gas at the base, rising smoke, a non-black
background, and a deterministic sequence. Replacing Karma, rendering sparse
VDBs, deep compositing, volume motion blur, and OSL volume shaders are not part
of V1.

---

## 1. Why this page exists

The two repositories already agree on the boundary:

1. `tetosim` writes data and never produces final frames
   (`17-RENDER-INTEROP.md`).
2. `tetopath` is the owned final-frame renderer, but it is surface-only today
   (`18-TETOPATH-RENDERER.md`).
3. The missing capability is exactly the one a plume needs: participating
   media.

The strategic reason to do this inside `tetopath` rather than through an
external volume renderer is ownership. The renderer already has the hard parts
that a new implementation would have to rebuild:

| already present | evidence |
|---|---|
| Metal compute path tracer with hardware traversal | `src/gpu/kernels.metal`, `src/gpu/device.mm` |
| CPU reference transport used as the parity oracle | `src/core/render.cpp`, `--cpu` |
| a single backend-neutral scene walk (`EnginePlan`) | `include/tetopath/plan.h` |
| 3D texture upload as `MTLTextureType3D` | `src/gpu/device.mm` (`.tvox` path) |
| argument-buffer transport for 2D and 3D texture tables | `src/gpu/device.mm` (O4 Stage A) |
| progressive sampling, adaptive gate, deterministic accumulation | `docs/design/08-adaptive-sampling.md` |
| AOV resolve, EXR/TGA output, denoise/post | `docs/design/06-aov-pass-plan.md`, `docs/design/37` |
| `RenderSupervisor`, CLI, C API | `include/tetopath/supervisor.h`, `src/cli/main.cpp` |
| a CPU/Metal parity method and gate suite | `docs/design/07-parity-roadmap.md` |

A new renderer would rebuild those first. The volume slice reuses them and adds
one transport path.

---

## 2. Input contract: what `tetosim` actually hands over

### 2.1 Directory

```text
<cache>/
├── cache.json
├── frame_0001.tetov
├── frame_0002.tetov
└── ...
```

`cache.json` is authoritative for timing, grid, boundary and field inventory.
Each `.tetov` frame is a little-endian container:

```text
magic       "TETOVOL1"          8 bytes
version     uint32              1
fieldCount  uint32              ≤ 64
per field:
  nameLength uint32
  name       char[nameLength]
  sampling   uint8              0 center, 1 faceX, 2 faceY, 3 faceZ
  origin     double[3]          world position of sample (0,0,0)
  voxelSize  double[3]
  dims       int32[3]
  values     float32[dims.x * dims.y * dims.z]   x-fastest
```

The origin is the **sample** origin, not the cell corner: for center sampling
it is the center of cell `(0,0,0)`; for a MAC component it is the center of the
first face on that axis. This matches `tetosim::Grid` and must be preserved
exactly by the adapter.

### 2.2 Manifest fields the renderer or adapter consumes

| `cache.json` field | use |
|---|---|
| `version`, `format` | reject non-`tetosim.cache` input loudly |
| `source`, `scenario`, `shaping`, `burn` | report only; never changes transport |
| `firstFrame`, `lastFrame`, `frameStep`, `frameRate` | adapter loop and output naming |
| `dims`, `voxelSize`, `origin` | cross-check each `.tetov` header; disagreement is an error |
| `openFaces` | metadata; a volume outside its bounds is empty, so this does not alter transport in V1 |
| `fields` | expected names/sampling/dims; a missing required field is an error |

### 2.3 Fields and their renderer roles

| field | sampling | role |
|---|---|---|
| `density` | center | extinction and (when scattering is enabled) scattering |
| `temperature` | center | normalized heat, mapped through `temperatureMapping {T0, T1}` |
| `flame` | center | emission gate / remaining fuel; **not** a temperature |
| `vel.x`, `vel.y`, `vel.z` | MAC faces | deferred: debug AOV and motion blur only |
| `divergence` | center | optional debug AOV only |

`tetosim` defines the semantics (`06-FLAMES.md`): `flame` is a lifetime that
starts at 1 and decays, and all emissions are gated by the **remaining** flame.
`temperature` is normalized; the canonical mapping in `17-RENDER-INTEROP.md` is
`T = T0 + temperature * (T1 - T0)`. The renderer must not treat
`temperature` as Kelvin and must not ignore `flame`.

### 2.4 What the cache does not contain yet

- a resolved camera per frame (M11 export work on the `tetosim` side);
- authored exposure / look / colour-management decisions;
- checksums and `--verify` (M11);
- any notion of surface geometry, lights or materials.

V1 therefore needs a camera supplied by the adapter (from the `tetosim` scene)
and a small default light rig, or an environment. The plume can be judged
without a camera animation first.

---

## 3. Current gap in `tetopath`

| need | today | gap |
|---|---|---|
| volume scene item | only `Sphere`, `Plane`, `MeshRef`, `Sdf` | add `Volume` |
| multi-field payload | `.tvox` is 1/3/4-channel, single field, for OSL `texture3d` | add a named-field container |
| homogeneous/heterogeneous march | surface BVH/SDF traversal only | add a volume integrator |
| emission from heat | surface emission only | add blackbody/ramp transfer |
| absorption/scattering | N7 deferred | add coefficients and a phase function |
| transmittance shadows | surface shadow rays only | march shadow rays through the grid |
| volume AOVs | closed set has no volume pass | add volume passes |
| frame sequence | scene is static; `--frames` is a live publish limit | add `--frame-index` and an adapter loop |
| scene format | v2 is shader-tree layers | add the volume item without breaking v1/v2 readers |

The AOV set is explicitly closed (`include/tetopath/aov.h`), so volume passes
are a contract change, not an incidental buffer. Treat them with the same
version discipline as the existing passes.

---

## 4. Contract 1: the `Volume` scene item

Add one item type, `Volume`. It is a render item, not a shape: it has no
`material` link and does not participate in surface material resolution.

| channel | type | default | meaning |
|---|---|---|---|
| `payload` | string | required | path or path template to a `.tpvol` payload |
| `frame` | int | `1` | frame number substituted into `%04d` |
| `densityField` | string | `density` | field name for extinction |
| `temperatureField` | string | `temperature` | field name for heat |
| `flameField` | string | `flame` | field name for the emission gate |
| `extinction` | float | `1.0` | multiplier from density to `sigma_t` |
| `scatteringAlbedo` | float | `0.0` | `sigma_s / sigma_t`; 0 = pure absorption |
| `anisotropy` | float | `0.0` | HG `g`, only used when albedo > 0; clamped to ±0.999999 for sampling |
| `singleScatterFactor` | float | `1.0` | scale of the one-scatter estimate; 0 = emission/absorption only |
| `emissionMode` | enum | `blackbody` | `blackbody` or `ramp` |
| `temperatureT0` | float | `300` | Kelvin at normalized temperature 0 |
| `temperatureT1` | float | `3000` | Kelvin at normalized temperature 1 |
| `emissionScale` | float | `1.0` | radiance multiplier |
| `flameGate` | bool | `true` | multiply emission by the flame field |
| `stepSizeVoxels` | float | `0.5` | march step as a fraction of the smallest voxel |
| `maxSteps` | int | `1024` | hard cap per camera ray |
| `shadowSteps` | int | `64` | hard cap per transmittance shadow ray (environment, sun, light) |
| `seed` | int | `0` | transport seed; frame index is mixed in separately |

Rules:

1. **One volume per scene in V1.** Two `Volume` items are a plan error, not a
   silent pick. Multiple volumes need compositing/overlap semantics; that is a
   later slice.
2. `payload` is resolved against the scene's `base_dir`, the same rule as mesh
   payloads. A `%04d` or `%d` template is substituted with `frame`.
3. Required fields that are absent in the payload are a plan error. Extra
   fields are allowed and reported, never guessed into a role.
4. The payload's grid header is authoritative. The item does not duplicate
   `origin`/`voxelSize`/`dims`; those belong to the payload.
5. A `Volume` item does not appear in `scene_item_is_shape` lists and does not
   resolve a `Material`. It is a separate item class in the outliner and node
   graph.

### 4.1 Scene version 3 rule

Scene v2 is the Shader Tree layer model (`00-format.md` rule 14). Add a rule
15:

> **Scene version 3: volume items.** `Volume` is an ordinary item with the
> channels above and a `payload` reference. The writer bumps to 3 only when a
> `Volume` item is present. Readers accept versions `<= 3`, reject newer
> versions, and reject a `Volume` item inside a version-1 or version-2 document
> rather than silently ignoring it. A scene without a volume still writes the
> lowest version it needs, so v1/v2 scenes remain byte-identical on round-trip.

This mirrors the layer rule and keeps old readers honest.

---

## 5. Contract 2: the multi-field payload

### 5.1 Why not `.tvox`

`.tvox` is already the OSL `texture3d` format: one image, 1/3/4 channels, one
grid. That is the wrong shape for a simulation cache:

- it cannot name `density`, `temperature` and `flame` independently;
- it cannot carry MAC face sampling for velocity;
- its channels are RGBA semantics, not independent scalar fields;
- overloading it would silently change what `texture3d` accepts.

Keep `.tvox` untouched. Add a dedicated container for renderable volumes.

### 5.2 `TETOPATH-VOL 1` (`.tpvol`)

Little-endian, deterministic, self-describing:

```text
magic        "TETOPATHVOL1"     12 bytes
version      uint32             1
fieldCount   uint32             ≤ 64
per field:
  nameLength uint32
  name       char[nameLength]   UTF-8, no NUL
  sampling   uint8              0 center, 1 faceX, 2 faceY, 3 faceZ
  origin     float64[3]         world position of sample (0,0,0)
  voxelSize  float64[3]
  dims       int32[3]
  values     float32[dims.x * dims.y * dims.z]   x-fastest
```

- This is deliberately close to `.tetov`, so the adapter is a rename plus
  validation, not a resampling pass.
- The header is self-describing; there is no dependency on `cache.json` at
  sample time.
- `fieldCount`, `dims`, `nameLength` and total sample counts are bounded by the
  reader. A truncated file is a loud error.
- The container is not compressed in V1. `.mrx` payloads are already
  hash-addressed and deterministic; compression is a later packaging decision.
- The same container can carry a `temperature` field that the CPU oracle reads
  as normalized heat. No inversion of the normalisation is allowed: the
  mapping lives in the `Volume` item.

### 5.3 Adapter translation

```text
cache.json + frame_000N.tetov
        │
        ├── validate manifest and field inventory
        ├── copy the required fields into frame_000N.tpvol
        ├── emit a Volume item (payload template, transfer settings)
        ├── emit a Camera item from the tetosim scene
        └── pack or reference the payload from one scene.mrx
```

Two adapter modes:

| mode | scene | use |
|---|---|---|
| **linked** | one `.mrx` with `payload: "frames/frame_%04d.tpvol"` | iteration and sequence rendering |
| **packed** | one `.mrx` per frame with the payload in `payload/` | archival, reproducibility |

V1 renders one frame per scene. Sequence rendering is the adapter's loop, which
keeps the renderer free of an animation system.

---

## 6. Plan records

Extend the backend-neutral plan, not the scene walk:

```cpp
struct PlanVolumeField {
  std::string name;
  int sampling = 0;              // 0 center, 1..3 MAC faces
  Vec3 origin;
  Vec3 voxelSize;
  int dims[3] = {0, 0, 0};
  std::vector<float> values;
};

struct PlanVolumePayload {
  std::string source;            // resolved path, for reporting
  std::vector<PlanVolumeField> fields;
  Vec3 bounds_min, bounds_max;   // derived from the sample grid
  int find_field(const std::string& name) const;  // -1 when absent
};

struct PlanVolume {
  int payload = -1;              // index into EnginePlan::volume_payloads
  int density_field = -1;
  int temperature_field = -1;
  int flame_field = -1;
  double extinction = 1.0;
  double scattering_albedo = 0.0;
  double anisotropy = 0.0;
  int emission_mode = 0;         // 0 blackbody, 1 ramp (reserved)
  double temperature_t0 = 300.0;
  double temperature_t1 = 3000.0;
  double emission_scale = 1.0;
  bool flame_gate = true;
  double step_size_voxels = 0.5;
  int max_steps = 1024;
  int shadow_steps = 64;
  unsigned long long seed = 0;
  uint64_t item_id = 0;
  std::string name;
  std::string collection;
};
```

Add to `EnginePlan`:

```cpp
std::vector<PlanVolume> volumes;
std::vector<PlanVolumePayload> volume_payloads;
```

Host-side plan resolution lives next to the existing shape walk in
`src/core/render.cpp`. `build_engine_plan` already resolves images through
`load_plan_images`; volume payloads follow the same pattern with
`load_volume_payload`.

`EnginePlan` is copied to the Metal host and flattened; the volume record must
be mirrored in the MSL `Frame`/plan struct and the device upload. Keep the
existing four-file discipline: C++ plan struct, MSL mirror, device buffer
upload, manifest/schema. If a binding or record size changes, bump
`shader_contract` and its gate in the same change.

---

## 7. Transport design (V1)

### 7.1 Bounds and sampling

For a center-sampled field with origin `o`, voxel `h`, dims `n`:

```text
bounds_min = o - 0.5 * h
bounds_max = o + (n - 0.5) * h
```

- Clip the camera ray to the box; no samples outside it.
- Convert a world point to continuous grid coordinates
  `g = (p - o) / h`; trilinearly sample at `g`.
- A point outside `[0, n-1]` is zero density/emission. Clamp only at the
  boundary of the last valid cell; never wrap.
- MAC fields are not sampled in V1. They are loaded, reported and preserved for
  the later debug/motion-blur slices.

### 7.2 Coefficients

Let `d = density(p)`, `T = T0 + temperature(p) * (T1 - T0)`.

```text
sigma_t = max(d, 0) * extinction
sigma_s = sigma_t * clamp(scatteringAlbedo, 0, 1)
sigma_a = sigma_t - sigma_s
```

- Extinction is the only required optical property. Absorption-only smoke
  (`scatteringAlbedo = 0`) is the V1 default because it is stable, cheap and
  sufficient to judge a plume.
- Scattering is opt-in. When it is non-zero, use a Henyey-Greenstein phase
  function with `g = anisotropy`, and one scattering event per path in V1.
- No spectral transport. Coefficients are RGB-neutral; emission provides the
  colour.

### 7.3 Emission

```text
gate      = flameGate ? clamp(flame(p), 0, 1) : 1
blackbody = planckian_rgb(T)          // normalized to unit luminance
L_e       = blackbody * emissionScale * gate
```

- `planckian_rgb` is a host/shared helper evaluated on the CPU and mirrored in
  MSL. It must produce the same value in both paths; do not use two unrelated
  approximations.
- `flame` is a gate, not a temperature. A voxel with high temperature but zero
  remaining flame does not emit. This is the `tetosim` contract (`06-FLAMES.md`
  §1).
- `emissionMode = ramp` is reserved. Do not ship a dead ramp control: either
  implement the 1D ramp in the same slice as the look pass, or leave the enum
  at `blackbody` only.

### 7.4 Camera-ray integration

Use emission/absorption integration (not ratio tracking in V1):

```text
T = 1
L = 0
for each step along the clipped ray:
    T_step = exp(-sigma_t * dt)
    L += T * (1 - T_step) * L_e / max(sigma_t, eps)   // emission
    if scattering enabled:
        L += T * (1 - T_step) * sigma_s / sigma_t * L_scatter
    T *= T_step
    if T < 1e-4: break
L += T * L_background_or_surface
```

- Jitter the first step by a low-discrepancy value derived from the existing
  sample stream. A fixed step with no jitter produces visible shells.
- `dt = min(stepSizeVoxels * min(h), remaining)`; stop at `maxSteps`.
- The analytic absorption limit is exact only for a constant grid; the tests in
  §11 use a constant field so the continuum answer is known.
- The same loop must be callable for the CPU oracle and mirrorable in MSL. Keep
  the step schedule identical (same jitter source, same step count) so parity
  is measurable. TV1's CPU schedule uses the first step as a `jitter*dt` prefix
  of the clipped interval and full `dt` steps afterwards; covering `[t0,t1]`
  exactly makes the homogeneous slab gates independent of jitter and step size.
  The jitter is one `rng.unit()` draw taken *after* the bounce loop, so a scene
  without a volume keeps its historical RNG stream bit-for-bit.

### 7.5 Surfaces and compositing

V1 composites one volume with the existing surface path:

1. Trace the primary ray to the nearest surface (if any).
2. Integrate the volume from the camera to `min(surface_t, volume_exit_t)`.
3. Multiply the surface radiance by the accumulated transmittance.
4. If there is no surface, multiply the environment by the transmittance.

For a camera outside the plume and an opaque ground, this is the right
composite. A camera inside the volume starts with `t = 0`; the rest is the same.
Transmissive surfaces are treated as opaque for volume compositing in V1; that
is an explicit limitation, not a hidden approximation. Extending through
`B1a` transmission is a follow-up.

### 7.6 Shadows and single scattering

When `scatteringAlbedo > 0`, each march segment contributes three estimators:

- **Environment** — sample a direction from the HG distribution and use the
  incident environment radiance directly. Sampling the phase function cancels
  the phase value; applying it again is a 4π-scale energy error for `g != 0`.
- **Sun** — one deterministic directional NEE sample (`SunLight` is not in the
  light table). `SunLight.shadows` gates the surface any-hit query; the volume
  transmittance march always runs.
- **Light table** — one CDF-selected analytic/emissive light sample, reusing
  the surface `sample_light_at` / spot / range / area-pdf policy. The light
  table's "some entry has power" gate skips the work for an all-dark table.

Each light path multiplies by the standard HG phase value at the light
direction and by the surface `light_visibility` plus the volume's own
transmittance toward the light. One tap per segment is deliberate: the
segment already pays for the environment march, so `shadowSteps` is the volume
quality knob rather than `shadowSamples`. Light linking, per-light
`shadowBias`/`diffuse`/`specular` weights and `sun_shadow_softness` remain
surface-only; the volume has no object identity or BRDF to apply them to.

Transmittance march:

- fixed-step, jittered, capped by `shadowSteps`;
- `T_light = exp(-sum(sigma_t * dt))`;
- for directional lights, the ray is infinite; clip it to the volume bounds;
- for point/area lights, stop at the light position;
- no volumetric shadow map, no screen-space approximation.

Shadow rays must be deterministic for a given sample index and seed, so
CPU/Metal parity is meaningful.

### 7.7 Determinism and seeds

- Seed the transport with `Volume.seed`, the frame index, the pixel index and
  the sample index, following the existing RNG convention.
- The same seed and the same payload must produce the same image for a fixed
  sample budget.
- Frame index is part of the plan key: changing it must rebuild the volume
  payload binding, not silently reuse the previous frame.

---

## 8. AOV plan

Extend the closed pass set with four volume passes. TV1 lands
`volumeDepth`/`density`; TV3 adds `temperature`/`flame` as density-weighted
means over the marched segment:

| pass | per pixel | resolve | background |
|---|---|---|---|
| `volumeDepth` | scalar | average | 0 = no volume |
| `density` | scalar | average | 0 |
| `temperature` | scalar | average | 0 |
| `flame` | scalar | average | 0 |

Definitions:

- `volumeDepth`: distance along the primary ray to the point where accumulated
  transmittance first falls below 0.5; 0 when the volume never reaches that
  threshold. This is stable under step-size changes and more useful than the
  distance to the first non-zero sample.
- `density`: integrated `sigma_t` along the primary ray (optical depth), not a
  single sample. This makes it useful for compositing.
- `temperature`: density-weighted mean normalized temperature of the volume
  samples, in `[0, 1]`. It is a data pass, not a display image.
- `flame`: density-weighted mean flame gate, in `[0, 1]`.

Implementation notes:

- Add enum values and mask bits in `include/tetopath/aov.h`; update
  `aov_channel_name`, `aov_channel_from_name`, `AovBuffers`, `init_aov_buffers`,
  `resolve_aovs`, and the CLI/scene pass validation.
- Keep the existing noise pass meaning: it is the relative standard error of
  luminance. Volume variance contributes to it naturally.
- `material` remains `-1` for a volume-only path; do not invent a fake material
  id.
- AOV accumulation must be per sample, like the surface passes. Do not resolve
  a volume AOV from the final composited image; that would make it
  sample-count-dependent in the wrong way.

---

## 9. CPU oracle and Metal parity

### 9.1 CPU first

Implement the full transport in `src/core/render.cpp` first. The CPU oracle is
the reference for:

- sampling and bounds;
- coefficient and emission formulas;
- jitter and step schedule;
- transmittance and single-scatter semantics;
- AOV definitions.

This is not a temporary path. It stays as the parity oracle, exactly as the
surface transport does.

### 9.2 Metal second

- Reuse the `.tvox` `MTLTextureType3D` upload path; do not invent a second 3D
  texture abstraction.
- The payload is uploaded as one 3D texture per field (or one texture array if
  the existing transport prefers it). The plan record names field indices and
  the texture table slot.
- The kernel mirrors the CPU march in `render_sample`, before the final
  composite; shadow transmittance uses the same helper as the surface shadow
  path where possible.
- Keep the same RNG stream and sample ordering. A divergent march is still
  deterministic per sample.
- Add the volume binding(s) to the shader contract and bump the contract
  version. The existing `shader_contract_smoke` gate must cover the new binding
  and the no-volume bit-identical case.

### 9.3 Parity gate

Follow `07-parity-roadmap.md`: mean absolute channel difference on a fixed
fixture, not a per-pixel hash, for the transport. Add a separate exact/hash
gate where the CPU and Metal formulas are supposed to be identical
(e.g. payload decode, bounds, field lookup, AOV background values).

No-volume scenes must remain bit-identical to the current renderer. The volume
feature must be off by default in every existing scene and fixture.

---

## 10. CLI, render options, and sequence contract

### 10.1 New option

Add `--frame-index N` (not `--frames`, which is already the live publish
limit). It sets `RenderOptions::frame_index` and resolves the `Volume.frame`
channel for this render.

```sh
tetopath render plume.mrx -o frame_0001.exr --frame-index 1 --spp 256
tetopath render plume.mrx -o frame_0002.exr --frame-index 2 --spp 256
```

The adapter can also write the frame into the scene item, but a CLI override is
needed so one scene can drive a sequence without rewriting JSON per frame.
`-1` (the default in `RenderOptions`/`SupervisorConfig`, never produced by the
CLI parser) means "use the item's `frame` channel"; a non-negative value is
view state for this render only and never edits the scene.

### 10.2 Render stats

Add to `RenderStats` / supervisor status:

- `frame_index`;
- `volume_steps` (total samples marched on camera rays);
- `volume_shadow_steps`;
- `volume_fields` (count loaded);
- `volume_bytes`.

These are observations, not controls. They let the adapter and benchmarks see
whether a frame is unexpectedly expensive.

### 10.3 Adapter responsibilities

The `TETO.TRC.ADAPTER` process wrapper owns:

1. read `cache.json`; validate `format`, `version`, frame range and fields;
2. build or update one `.mrx` scene with a `Volume` item and a `Camera` item;
3. translate required `.tetov` fields to `.tpvol` (or pack them);
4. invoke `tetopath render` once per frame with `--frame-index`;
5. map exit status and stderr to a typed error;
6. write `frame_%04d.exr` in the requested output directory.

The adapter is the only component that knows both formats. `tetopath` never
reads `cache.json` and never learns `tetosim` semantics beyond the field roles
in the `Volume` item.

### 10.4 Failure policy

Loud, located errors:

- missing `cache.json` or a non-`tetosim.cache` format;
- a frame in `[firstFrame, lastFrame]` that does not exist;
- a field required by the item that the payload lacks;
- a payload whose grid disagrees with the manifest;
- a `%04d` template with no frame index;
- two `Volume` items in one scene;
- an unsupported sampling mode for a required field.

No silent black frames, no implicit fallback to an empty volume.

---

## 11. Phases and gates

Each phase lands code, gates and a doc update together. Phases are ordered by
dependency, not by visual payoff.

| phase | deliverable | exit gate |
|---|---|---|
| **TV0 — contract and intake** — landed 2026-11-25 | `Volume` item (scene v3), `.tpvol` reader/writer, `PlanVolume` + payload table, plan resolution, CLI `--frame-index` plumbing, docs; transports refuse volume scenes until TV1 | `volume_smoke` (75 checks) payload round-trip, malformed payloads, bounds, scene v3, one-volume rule, `--frame-index`; `cli_smoke` (57 checks); golden images unchanged; full `./build.sh --test` exit 0 |
| **TV1 — CPU emission/absorption** — landed 2026-11-25 | CPU march in `render.cpp`, bounds/trilinear sampling, shared Planckian helper, flame gate, absorption, `volumeDepth`/`density` AOVs, volume stats; Metal still refuses | `volume_smoke` (113 checks) analytic absorption slab, emission slab, constant-grid convergence, AOV background zeros, sampling helpers; `aov_smoke` 117 checks; `gpu_parity` 1316 checks; golden images unchanged; `./build.sh --test` exit 0. Scattering is refused until TV3. |
| **TV2 — Metal parity** — landed 2026-11-25 | 3D upload, kernel march, device plan record, reserved-lane packing, volume AOV slots, stats | `gpu_parity` volume mean/max-abs gate; payload/AOV exact gates; no-volume bit-identical |
| **TV3 — shadows and one scatter** — landed 2026-11-25 | transmittance shadow rays, standard HG phase, environment + sun + light-table NEE, `singleScatterFactor`, `temperature`/`flame` AOVs | `gpu_parity` furnace for `g = 0, 0.5, -0.3`; point-light/sun energy + 0.004 parity; scatter energy sanity; `volume_smoke`/`aov_smoke` |
| **TV4 — sequence and adapter** | linked/packed payload modes, camera intake, per-frame render loop, EXR sequence, error mapping | `sequence_smoke`; frame mapping; plume acceptance on the R1 cache |
| **TV5 — look and performance** | ramp override (if chosen), adaptive/majorant stepping, multiple-scatter approximation (if chosen), denoise interaction notes, benchmarks | measured budget at target resolution/SPP; documented look controls |

### 11.1 Gate matrix

| gate | kind | check |
|---|---|---|
| `volume_smoke` | unit | `.tpvol` write/read; field table; bounds; unknown/truncated payload rejected; `Volume` item round-trip; scene v3 rule |
| `volume_absorption` | analytic | constant density, no emission, uniform environment: radiance equals `env * exp(-sigma_a * L)` within tolerance |
| `volume_emission` | analytic | constant emission, no extinction: pixel equals the analytic line integral; with extinction, the emission/absorption closed form |
| `volume_furnace` | physical | `scatteringAlbedo = 1`, no absorption, enough samples: result matches the environment for `g = 0, 0.5, -0.3` |
| `volume_shadow` | analytic | uniform slab between a point light and a receiver: transmittance matches Beer–Lambert |
| `volume_light_nee` | physical | a point light and the sun each add energy to a scattering volume, and CPU/Metal agree within the R03 gate |
| `gpu_parity` | cross-backend | volume fixture mean-abs within the current surface thresholds; payload/AOV exact cases; 0 when the volume is absent |
| `aov_smoke` | unit | volume background values; resolve math; closed-set validation of the new pass names |
| `sequence_smoke` | CLI | `frame_%04d` resolves; missing frame is a located error; stats report `frame_index` |
| `plume_acceptance` | visual | R1 48×120×48 plume: lit base, rising smoke, non-black background, no marching shells |
| `volume_perf` | measurement | target resolution/SPP on the plume grid within the agreed offline budget; numbers recorded, not promised |

### 11.2 First acceptance case

Use the existing `tetosim` bake:

```sh
cd <analysis-workspace>/tetosim
./build/dev/teto_graph --builtin flame_plume --dims 48,120,48 --frames 48 \
    --cache <analysis-workspace>/sims/plume_cache
```

Then adapter-translate and render a mid-sequence frame at 640×360, 64 spp. The
image is accepted when:

- the source region glows and the plume rises above it;
- smoke absorbs the background and the ground shadow is visible;
- the plume silhouette is stable across neighbouring frames;
- the CPU and Metal images are within the parity gate;
- the same seed and frame produce the same image twice.

---

## 12. File-level change map

| file | change |
|---|---|
| `docs/design/00-format.md` | add rule 15: scene v3 and the `Volume` item |
| `include/tetopath/volume.h` (new) | `VolumeField`, `PlanVolumePayload`, `load_volume_payload`, bounds and sampling helpers |
| `src/core/volume.cpp` (new) | `.tpvol` reader/validator; field lookup; bounds |
| `include/tetopath/plan.h` | `PlanVolume`, `PlanVolumePayload`, `EnginePlan::volumes`, `EnginePlan::volume_payloads` |
| `src/core/render.cpp` | resolve `Volume` items in `build_engine_plan`; CPU march; shadow transmittance; AOV accumulation; stats |
| `src/gpu/kernels.metal` | plan/volume mirror; 3D sampling; camera march; transmittance; volume AOV stores |
| `src/gpu/device.mm` | upload payload fields as `MTLTextureType3D`; bind the volume table; frame-index upload; stats |
| `include/tetopath/shader_contract.h` + manifest | contract bump for the volume binding/record; gate update |
| `include/tetopath/aov.h`, `src/core/aov.cpp` | four volume passes, masks, buffers, resolve |
| `include/tetopath/render.h` | `frame_index`, volume stats fields |
| `include/tetopath/supervisor.h` | status/result plumbing for `frame_index` and volume stats |
| `src/cli/main.cpp` | `--frame-index`, volume AOV names, help text |
| `src/core/library.cpp`, `live.cpp`, `material.cpp`, `nodegraph.cpp` | item-class classification: `Volume` is renderable but not a shape and has no material |
| `src/app/shell.mm` | outliner/type label; optional bounds wireframe; no volume editor in V1 |
| `tests/` | `volume_smoke`, `aov_smoke` additions, `gpu_parity` cases, `sequence_smoke`, CLI negative tests |
| `docs/README.md` | register this page |
| `docs/design/19-proposed-integrations.md` | cross-link N7 to this page; N7 remains deferred until TV1 lands |
| `docs/TODO.md` | add the TV0 line only when the slice is scheduled, not before |

No changes to the existing surface transport, material model, post stack,
denoiser, or live-session policy. The volume path is additive and default-off.

---

## 13. Performance and memory

At the plume grid `48 × 120 × 48` (276,480 voxels), one float field is about
1.1 MB; the required three fields are about 3.3 MB per frame. That is
negligible next to the existing GPU buffers. The cost is the march, not the
upload.

A naive estimate shows why the step schedule matters:

```text
640 × 360 pixels × 64 spp = 14.7M paths
~100 marched samples per path = ~1.5B volume samples
```

That is a serious GPU workload even before shadows. Consequences:

- start benchmarks at 320×180 / 16 spp, then scale;
- use `stepSizeVoxels = 1.0` for the first measurement, not 0.25;
- cap `maxSteps` and `shadowSteps` loudly in stats;
- do not add scattering to the default fixture until the absorption-only cost
  is measured;
- majorant/delta tracking is the likely TV5 optimization, not a V1 promise;
- the existing adaptive sampler will naturally give volume-heavy pixels more
  samples; verify that it does not starve the background.

The renderer must report `volume_steps` so a regression is visible in the same
way `as_build_ms`, `image_upload_ms` and `film_copy_seconds` are visible today.

---

## 14. Non-goals (explicit)

- Sparse VDB / OpenVDB intake. V1 is a dense uniform grid.
- USD/Hydra, MaterialX volume shaders, OSL volume closures.
- Deep images, cryptomatte, volume motion blur, velocity-based deformation.
- Multiple scattering beyond the one-event option; no diffusion approximation
  in V1.
- Multiple volumes per scene, overlapping media, or volume instancing.
- Volumetric caustics or photon transport through media.
- A volume authoring UI beyond item fields and bounds display.
- Replacing the surface renderer or changing any existing surface image.
- Reading `cache.json` inside `tetopath`. That is the adapter's job.

---

## 15. Risks

1. **Look, not correctness.** Blackbody × flame gate can be physically
   defensible and still look wrong. Budget iteration on `emissionScale`,
   `T0/T1`, exposure and the flame gate.
2. **Single scatter can look flat.** If one event is not enough, decide between
   a cheap multi-scatter approximation and accepting a stylised look. Do not
   silently multiply the emission to compensate.
3. **March cost and divergence.** A dense grid is a different workload from BVH
   traversal. Measure on the real plume grid before promising a resolution/SPP
   budget.
4. **Two scene models drifting.** `.tpvol` and `.tetov` must not evolve
   independently in incompatible ways. The adapter's validation and the
   `volume_smoke` round-trip are the guard.
5. **Parity by construction, not by hope.** Duplicated formulas in CPU and MSL
   drift. Put the formula constants and the step schedule in one shared
   definition where possible, and gate the rest with analytic cases.
6. **Scene-version churn.** A v3 bump is small but affects readers and tests.
   Land it with the item, not after.
7. **Maturity.** The surface renderer has years of gate coverage; the volume
   path starts empty. Use the same gate discipline from TV0, and do not let the
   plume acceptance image be the only test.

---

## 16. Open questions

1. Is one scattering event enough for the first plume, or should V1 stay pure
   emission/absorption and defer all scattering to TV5?
2. Is a blackbody mapping the canonical first look, or does the plume want an
   artist ramp from day one? If both, which channel overrides which?
3. Should `volumeDepth` use the 0.5-transmittance crossing, the
   emission-weighted centroid, or the first non-zero sample? The 0.5 crossing
   is proposed here because it is stable, but it is a look decision.
4. Should the adapter default to linked payloads or packed `.mrx` for the first
   shot? Packed is reproducible; linked is faster to iterate.
5. Does the first shot need a per-frame camera? If yes, camera export is a
   `tetosim` M11 prerequisite, not a renderer change.
6. Is the `.tpvol` container sufficient once velocity fields and motion blur
   arrive, or should the header reserve a per-field transform/time now?
7. Do the volume AOVs need denoise guides before the final render, or is beauty
   denoise sufficient for V1?
8. Should `Volume` be visible in the node graph as a first-class item family,
   or only in the outliner until there is an editor?

---

## 17. References

- `docs/design/00-format.md` — scene container, version rules, payloads.
- `docs/design/06-aov-pass-plan.md` — closed pass set and resolve contract.
- `docs/design/07-parity-roadmap.md` — CPU/Metal gate method.
- `docs/design/08-adaptive-sampling.md` — sample budget and variance gate.
- `docs/design/13-image-textures.md` — image/`.tvox` intake.
- `docs/design/19-proposed-integrations.md` §9 — N7 participating media,
  deferred.
- `docs/design/29-osl-gpu-compiler.md` — OSL roles; volume role is a named
  refusal, unchanged here.
- `docs/design/58-light-transport-v2.md` — per-bounce budgets, RR, photon
  vocabulary; the volume path must not bypass the path budget.
- `docs/design/66-spp-alternatives.md` — cost model and adaptive allocation.
- `<analysis-workspace>/tetosim/docs/17-RENDER-INTEROP.md` — export boundary and
  camera/units expectations.
- `<analysis-workspace>/tetosim/docs/18-TETOPATH-RENDERER.md` — capability assessment
  and the V1 volume slice this page implements.
- `<analysis-workspace>/tetosim/docs/06-FLAMES.md` — `flame` lifetime and emission
  gating.
- `<analysis-workspace>/tetosim/src/sim/VolumeDump.{h,cpp}` — `.tetov` frame layout.
