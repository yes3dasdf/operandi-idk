# 08 — Material transmission (Phase B1a)

**Status:** implemented 2026-10-27 (channels, CPU/GPU transport, parity gates).
**Sources (read-only spec):** `the external observation archive (05-subsurface-transparency-)
dispersion.md` §2 (transmission/opacity evidence), `../design/04-materials.md`
(material item, evaluator seam, honesty contract), `../design/03-kernelplan.md`
(buffer contract), `../design/07-parity-roadmap.md` (gate method), our
`src/core/render.cpp` transport and `src/gpu/kernels.metal` mirror.

This page gates the first transmission slice. It freezes the channel set,
the transport math, and the gates so the CPU reference, the Metal kernel, the
plan builder, and the tests change together. Everything here is tetopath's own
math; the observation page supplies *shape* evidence only.

## 1. Scope

`Specular` gains dielectric transmission:

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `ior` | float | `1.5` | index of refraction of the interior; clamped to `[1, 4]` by the plan |
| `transmission` | float | `0` | transmission weight `0..1`; `0` preserves the pre-B1 behavior bit-for-bit |
| `transmissionColor` | color | `1 1 1` | tint of transmitted light (Beer target color) |
| `transmissionDepth` | float | `0` | Beer's law distance; `0` means the tint is applied constantly (the observed zero rule) |
| `fakeShadows` | bool | `false` | shadow rays pass through this material, ignoring refraction (the observed "fake shadows" semantics, binary in tetopath) |

Non-goals for this slice (each is a later slice, recorded in
`../design/14-quality-roadmap.md` §4): rough (GGX) refraction, nested
dielectrics and priorities, the `AbsorptionMedium` item and phase functions,
dispersion, thin walls, texture links into the new channels, SSS.

## 2. Plan representation

`PlanMaterial` gains `ior`, `transmission`, `transmission_color`,
`transmission_depth`, `fake_shadows`. The channels are **inline-only** in
this slice: a link into any of them is a plan error (honesty contract — no
silent inline fallback). `transmissionColor` is clamped to `[0, 1]` per
channel at resolve time so the Beer exponent is always well-defined.

`same_material` extends with the five new fields, so dedup stays exact. The
legacy inline shape fallback resolves with the defaults (`transmission = 0`),
reproducing the Phase 1–3 look exactly.

## 3. Transport math (one formula set, mirrored exactly)

Definitions used by both backends (`cos` clamped to `[0, 1]` everywhere):

```text
schlick_f0(ior)   = ((ior - 1) / (ior + 1))^2
schlick(f0, cos)  = f0 + (1 - f0) * (1 - cos)^5
refract(eta, d, n): cos_i = -dot(d, n); k = 1 - eta^2 * (1 - cos_i^2)
                    k < 0  ⇒ total internal reflection
                    else   ⇒ eta * d + (eta * cos_i - sqrt(k)) * n
beer(color, depth, t) = depth > 0 ? color^(t / depth) : color
```

### 3.1 Direct sun

A transmissive `Specular` keeps the existing GGX sun highlight with
`F0 = schlick_f0(ior)` in place of the `specular` scalar (which is ignored
when `transmission > 0`), and its diffuse term scaled by
`(1 - transmission)`. Non-transmissive materials are unchanged.

### 3.2 Bounce (replaces the hemisphere heuristic for transmissive Specular)

At a hit with a transmissive `Specular`, one RNG draw `u` decides the lobe:

- **Entering** (outside): `F = schlick(f0, cos_i)`. `u < F` ⇒ mirror
  reflection about the normal; else Snell refraction with `eta = 1 / ior`
  and the ray continues from the far-side origin (`p - n * eps`). The ray
  enters the medium: the path records the material index and the entry point.
- **Inside, hitting the same material**: apply `beer(color, depth, t)` for
  the segment just traveled to the path throughput, then `F = schlick(f0,
  cos_t)` with `cos_t` from the *transmitted* direction (the standard
  exiting form; TIR ⇒ `F = 1` ⇒ reflect). `u < F` ⇒ reflect back inside
  (origin offset inward); else refract out with `eta = ior` and leave the
  medium.
- **Inside, hitting anything else**: the Beer tint for the segment is
  applied, then the hit surface is shaded with its own material and the ray
  is treated as outside (the tracked medium ends). This is the documented
  B1 simplification standing in for nested-dielectric tracking.
- Throughput is *not* multiplied by albedo on either lobe — absorption is
  Beer's job; the albedo channel still feeds the AOV and the scaled diffuse
  sun term.

RNG draw order is fixed per branch (one `u` draw, no jitter draws on the
specular lobes) and mirrored byte-for-byte in MSL. Materials with
`transmission == 0` keep the existing three-draw hemisphere bounce, so the
legacy path stays bit-identical.

### 3.3 Shadow rays

`occluded` becomes fake-shadow aware: when the closest occluder's material
has `fakeShadows && transmission > 0`, the trace continues past it (bounded
re-trace, 4 steps) so glass does not block the sun; tinted or partial shadow
is out of scope. With `fakeShadows = false` the surface occludes as today.

## 4. Buffers

`GMaterial`/MSL `Material` gains two `float4` slots (layout frozen by the
existing `static_assert`, now 80 bytes):

```text
transmission = rgb transmissionColor, w transmission weight
media        = x ior, y transmissionDepth, z fakeShadows (0/1), w pad
```

`device.mm` packs them from the plan; the MSL struct mirrors the offsets. No
new buffer bindings, no `Frame` change.

## 5. Gates

| Gate | Extension |
|---|---|
| `material_smoke` | new channels parse with defaults and clamping; a link into any new channel fails the plan loudly; dedupe respects the new fields; a `transmission = 0` material renders **bit-identically** with and without the new channels present (legacy invariance) |
| `gpu_parity` | new `glass` case: tinted glass sphere (ior 1.5, transmission 1, depth > 0) over the floor; new `glass-fakeshadows` case (light passes through); judged by the standard mean/outlier contract — the Fresnel branch can flip under float-vs-double rounding exactly like a silhouette |
| `roundtrip_smoke` | new channels survive the scene roundtrip (generic JSON path, no schema change) |

`render_smoke`, `adaptive_smoke`, `post_smoke` are untouched: no kernel
knobs, no post change, no sampling change.

## 6. What this slice deliberately does not adopt

Carried from `the external observation archive (05-subsurface-transparency-dispersion.md)` §6:
nested dielectrics/priorities (needs intersection-state IOR tracking), rough
refraction, reciprocal-IOR texture maps, tinted/partial fake shadows,
`AbsorptionMedium` as an item (B1b), dispersion (B1b, needs a wavelength
policy), thin walls, SSS (B2+). The `specular` F0 scalar keeps its role for
non-transmissive `Specular`; only transmissive materials ignore it.

## Open questions

- Should `ior` below 1 be a plan error instead of a clamp? (Physical
  metamaterials aside, `< 1` usually signals a user mistake.) Deferred until
  a scene needs it.
- The bounded re-trace for fake shadows (4 steps) is a magic number; revisit
  if a scene stacks more glass panes.
- B1b ordering: `AbsorptionMedium` item vs dispersion — resolved:
  dispersion landed first (`09-material-dispersion.md`); the medium item
  rides along with the medium-override work in B2.
