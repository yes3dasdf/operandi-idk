# 13 — Bump and normal maps (Phase B3)

**Status:** implemented 2026-10-28 (base and coating bump/normal maps on
`Material`, UV-tangent perturbation, CPU/MSL parity).
**Sources (read-only spec):** `the external observation archive (04-feature-surface.md)` §6
(bump/normal height and slope semantics, per-layer bump/normal inputs),
`../design/19-proposed-integrations.md` §3 (N1 scope and importer mapping),
`../architecture/11-sheen-coat.md` (coat lobe this extends),
`../architecture/12-displacement-round-edges.md` (height-map precedent),
`../design/04-materials.md` (honesty contract and evaluator seam),
`../design/13-image-textures.md` (mesh UV contract), our
`src/core/material.cpp`, `src/core/render.cpp`, `src/gpu/kernels.metal`.

This page gates the B3 material slice. The observation names a height/bump
interpretation, a slope-calibration note, and per-layer bump/normal inputs on
the universal material. B3 adds **shading-only** perturbation for the base and
coating layers; it does not move geometry (that is Phase H displacement) and
does not claim the reference's exact height or slope calibration.

## 1. Channels

| Item | Channel | Type | Default | Meaning |
|---|---|---|---|---|
| `Material` | `bump` | texture | unlinked | height map for the base layer; red component is the height |
| `Material` | `bumpHeight` | float | `0` | base height scale in object/surface units; `0` disables the bump, negative inverts |
| `Material` | `normal` | texture | unlinked | tangent-space normal map for the base layer |
| `Material` | `normalScale` | float | `1` | x/y decode scale applied to the normal map |
| `Material` | `coatingBump` | texture | unlinked | height map for the coating layer |
| `Material` | `coatingBumpHeight` | float | `bumpHeight` | coating height scale; falls back to the base height when unauthored |
| `Material` | `coatingNormal` | texture | unlinked | tangent-space normal map for the coating layer |
| `Material` | `coatingNormalScale` | float | `1` | x/y decode scale for the coating normal map |

The four strength/scale channels are **inline-only**: a link into any of them
is a loud plan error, the same rule the transmission and dispersion channels
use. Strength and scale values must be finite; negative `bumpHeight` values are
honoured (invert) rather than clamped, because the source treats the height as
a signed quantity. `coatingBumpHeight` has no separate source attribute in the
fixture, so it defaults to `bumpHeight` while remaining authorable natively.

Detail textures are **tangent-space data only**:

- A non-constant detail texture must use the `UV` projection. Object/world
  normal spaces are not implemented, so the plan rejects them with an explicit
  message instead of silently reinterpreting the data.
- Detail maps are sampled in linear space. An authored sRGB flag on a height or
  normal value is ignored: gamma-decoding a height or tangent normal component
  would corrupt the value.
- A missing texture, `bumpHeight = 0`, or a `normalScale` that leaves the
  decoded x/y at zero is inert. Defaults therefore keep every pre-B3 scene
  bit-for-bit identical, and a flat `(0.5, 0.5, 1.0)` normal map is exactly
  inert even when the tangent frame exists.

## 2. Tangent frame

The frame comes from the hit triangle's UV derivatives, and the normal it is
orthonormalized against is the shading normal at that hit (the interpolated
smooth normal under `MeshRef.smoothShading`, otherwise the face normal). For
`e1 = v1 - v0`, `e2 = v2 - v0`, `d1 = uv1 - uv0`, `d2 = uv2 - uv0`:

```text
det = d1.x * d2.y - d2.x * d1.y
T   = (e1 * d2.y - e2 * d1.y) / det
B   = (e2 * d1.x - e1 * d2.x) / det
lu  = |T|        lv = |B|
t   = normalize(T - n * dot(n, T))
b   = normalize(B - n * dot(n, B))
```

`lu`/`lv` are `|dP/du|` and `|dP/dv|`, used to convert a height derivative in
UV units into a surface-space gradient. A degenerate UV chart (`det ≈ 0`), a
zero-length derivative, or a frame that collapses against `n` leaves the
normal unchanged. Analytic shapes (sphere/plane) carry no triangle frame and
therefore always keep their geometric normal; the same is true for a mesh
without usable UVs.

The frame is built per hit from the hit triangle's own corners, not from the
smooth vertex tangents. This keeps the CPU and Metal paths identical and
avoids a second mesh attribute; the trade-off is a piecewise-constant frame
across a triangle, which is recorded in §6.

## 3. Evaluation

Bump first, then the normal map. The base layer writes the shading normal used
by the diffuse and base-specular lobes; the coating layer starts from that
result and perturbs it again for the coat lobe.

**Bump.** With `h(uv)` the sampled height and `s = bumpHeight`:

```text
eps = 0.5 / max(image.width, image.height)   (image maps)
eps = 1 / 1024                               (procedural maps)
gu  = (h(u + eps, v) - h(u - eps, v)) / (2 eps) * s / lu
gv  = (h(u, v + eps) - h(u, v - eps)) / (2 eps) * s / lv
n'  = normalize(n - t * gu - b * gv)
```

The finite difference is central so a linear height ramp produces a constant
slope, and half a texel keeps an image map from stepping across its own
filter footprint. Procedurals get a fixed UV step because they have no texel
grid.

**Normal.** With `c` the linearly sampled colour:

```text
x = (2 c.x - 1) * normalScale
y = (2 c.y - 1) * normalScale
z = 2 c.z - 1
n'' = normalize(t * x + b * y + n' * z)
```

If `x == 0 && y == 0`, the evaluator returns `n'` bit-for-bit instead of
round-tripping it through the frame; that is what makes a flat map inert.
`normalScale` applies to x/y only, so it cannot drive the decoded vector into
a degenerate z.

## 4. Coat interaction

The base maps perturb the base shading normal. When `coat > 0`, the coating
maps build their own perturbed normal from the **already perturbed base
normal** (so a mapped base carries through under the coat). The coat lobe then
computes its own `ndl`, `ndh`, and `vdh` from that normal instead of reusing
the base half-vector terms:

```text
coat_ndl = max(0, dot(coat_n, l))
coat_ndh = max(0, dot(coat_n, h))
coat_vdh = max(0, dot(v, h))
lobe     = coat * F(coat_vdh) * D(coat_ndh) * G(coat_ndh, coat_vdh) * coat_ndl
```

When the coat normal is unperturbed (the default and every pre-B3 scene), the
code takes the original shared-term path bit-for-bit, so the optimization and
the old output are preserved. The coating bump shares `bumpHeight` by default
and `coatingNormalScale` defaults to `1`; the coating slots are independent of
the base slots even when both are mapped.

## 5. CPU / GPU contract

`PlanMaterial` carries the eight fields above. `build_engine_plan` loads every
detail image into the shared image table, and the Metal `Material` slot grows
by one `float4` (`detail`: bump strength, normal scale, coat bump strength,
coat normal scale) plus four texture indices. `kMaterialBytes` is `176`;
`Material` is `176` bytes in `kernels.metal` and `GMaterial`.

The CPU helper `eval_material_shading_normal` and the MSL helper
`eval_shading_normal` mirror the same constants (`0.5 / longest`,
`1 / 1024`, the flat-normal early-out). The render loop passes the hit
triangle index to the GPU (widening `Hit`/`Tri` plumbing), while the CPU keeps
a `const Tri*` on its hit. `parity[detail-maps]` covers base-only and
base+coat maps and must stay within the standard parity tolerance; the render
delta against an unlinked control guards against a silently ignored slot.

## 6. Honesty limits

- **Tangent space only.** Object- and world-space normal maps are rejected.
  No space enum, UV-set selector, or per-map transform outside the texture's
  own scale/offset/rotation is implemented.
- **No slope calibration.** `bumpHeight` is a signed surface-height scale, not
  a claim about the reference's slope units or its compatibility mode. The
  observation's "auto bump map from a normal map" and rest-position options
  are not implemented.
- **Per-triangle frame.** UV seams can show a frame change at triangle edges;
  mip-mapped normal maps, tangent welding across seams, and smooth vertex
  tangents are follow-ups.
- **Shading only.** The `normal` AOV stays geometric (B2a rule), silhouettes
  and shadow-ray geometry are unchanged, and energy/visibility for the
  perturbed normal uses the same direct-sun transport contract as B2b.
- **No coat propagation knobs.** "Affect roughness", per-layer priority, and
  anisotropic coat reflection remain N6 work.

## 7. Importer mapping

| Source channel | Native channel | Rule |
|---|---|---|
| `bump` | `bump` | texture link; requires a UV projection |
| `bumpHeight` | `bumpHeight` | inline scalar on both Universal and Standard Surface materials |
| `normal` | `normal` | texture link; tangent-space |
| `coatingBump` | `coatingBump` | texture link |
| `coatingNormal` | `coatingNormal` | texture link |

`NATIVE_INPUT_CHANNELS` and `MATERIAL_LINK_CHANNELS` accept these edges, so
their subtrees are translated instead of being left as placeholders. They are
no longer inert pins; the `standardSurface.inputs` simplification reason no
longer names them. `coatingBumpHeight` has no source attribute, so the coat
height follows `bumpHeight`.

## 8. Gates

- `material_smoke` — plan resolution, UV-only rejection, inline-only strength
  channels, signed height, flat-normal exactness, unit-length perturbation,
  base/coat slot split, and the render delta/bit-identical control.
- `nodegraph_smoke` — `Material` exposes nine ordered inputs, including the
  four detail pins.
- `gpu_parity` — CPU/MSL parity for base-only and base+coat maps, plus the
  delta against an unlinked control on both backends. The fixture combines a
  procedural base bump, a constant base normal, an image coat bump with an
  authored sRGB flag (forced linear), and a constant coat normal.
- `meshio_smoke` — the imported fixture report names only the channels that
  still have no native consumer.
