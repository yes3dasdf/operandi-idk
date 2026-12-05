# 11 — Sheen and coat layers (Phase B2b)

**Status:** implemented 2026-10-27 (inline sheen and coat channels on
`Material`, direct-sun lobes, coat base attenuation); extended 2026-10-28
(coat bump/normal inputs, B3 — `13-bump-normal-maps.md`).
**Sources (read-only spec):** `the external observation archive (04-feature-surface.md)` §6
(universal-material layers: sheen/fuzz weight/color/roughness, coating with
roughness/IOR/darkening), `../design/14-quality-roadmap.md` §4 (B2 slice
split), `04-materials.md` (honesty contract and evaluator seam),
`10-smooth-shading-diffuse.md` (B2a terminator policy this extends), our
`src/core/render.cpp`, `src/core/material.cpp`, `src/gpu/kernels.metal`.

This page gates the second B2 slice. B2a added smooth shading normals, the
terminator policy, and the Lambert/Oren-Nayar diffuse choice. B2b adds the two
remaining surface layers that the observation names on the universal material:
a **sheen** layer for the grazing, fibre-like response, and a **coat** layer
for a dielectric gloss over the base. Both are tetopath-own formulas, are off by
default, and are mirrored formula-for-formula on CPU and Metal.

## 1. Channels

| Item | Channel | Type | Default | Meaning |
|---|---|---|---|---|
| `Material` | `sheen` | float | `0` | sheen weight, clamped `[0, 1]`; `0` means no sheen and bit-identical legacy output |
| `Material` | `sheenColor` | color | `1 1 1` | sheen reflectance, each component clamped `[0, 1]` |
| `Material` | `sheenRoughness` | float | `0.5` | sheen lobe width, clamped `[0, 1]`; rough = broad, smooth = tight grazing |
| `Material` | `coat` | float | `0` | coat weight, clamped `[0, 1]`; `0` means no coat |
| `Material` | `coatRoughness` | float | `0.1` | coat GGX roughness, clamped `[0, 1]`; evaluated with the existing lobe floor |
| `Material` | `coatIor` | float | `1.5` | coat dielectric IOR, clamped `[1, 4]` |
| `Material` | `coatDarkening` | float | `0` | linear attenuation of every layer under the coat, clamped `[0, 1]` |

All seven channels are **inline-only** in B2b. A link into any of them is a
loud plan error, the same rule the transmission and dispersion channels use.
`sheenColor` is a colour input, not a texture target; texture-linked sheen or
coat colour/roughness remains unsupported. The coating layer's bump/normal
inputs are a separate B3 feature (`13-bump-normal-maps.md`), not links into
these seven channels.

`sheen` and `coat` are weights, not switches: `0.35` is a partially applied
layer. Defaults keep every pre-B2b scene bit-for-bit identical.

## 2. Evaluation point and scope

tetopath's transport evaluates glossy lobes against the **direct sun only**; the
legacy bounce carries a diffuse throughput and the sky term, exactly as the
Phase 2/3 GGX lobe does (`04-materials.md` §2). B2b follows that contract:

- Sheen and coat are added to the direct-sun term.
- The legacy bounce throughput is unchanged **except** that coat darkening
  scales the base throughput (a coat that absorbs the layer below must also
  dim what that layer sends into secondary bounces).
- Neither layer introduces an RNG draw, changes the bounce direction, or
  reorders existing draws. Turning both off leaves the sample stream and all
  arithmetic identities untouched.
- The `albedo` AOV stays the base albedo; sheen and coat are look layers, not
  data passes. The `normal` AOV stays geometric (B2a rule).
- The terminator policy is unchanged: the lobes use the shading normal when
  the mesh opts into `smoothShading`; ray construction and the shadow gate
  stay geometric.

## 3. Sheen (tetopath-own grazing lobe)

The observation names sheen/fuzz as universal-material layers with
weight/colour/roughness and several BRDF models. tetopath adopts **one** closed
lobe rather than a model menu:

```text
p     = 1 + 4 * (1 - sheenRoughness)        # rough 1 -> broad, smooth 0 -> tight
g_v   = (1 - max(0, ndv))^p                 # ndv = max(0, dot(n, v))
sheen = sheenColor * sheen * g_v * (ndl / pi)
```

- `n` is the BRDF normal (geometric, or the interpolated shading normal under
  B2a's `smoothShading`), `l` is toward the sun, and `v` is toward the viewer.
- The lobe is a view-dependent additive term: it is strongest at grazing view
  angles and vanishes when looking straight down the normal. `sheenRoughness`
  moves the exponent between `5` (tight rim) and `1` (broad wash).
- It is deliberately **not** energy-normalized and makes no unit-albedo claim;
  `sheen` is a linear artistic weight over a bounded `[0, 1]` response.
- The separate **fuzz** layer is not adopted as a second lobe in B2b. The
  observed fuzz vocabulary is the same weight/colour/roughness shape; one
  lobe with the roughness control covers that role until a measured need for
  two independent layers appears. This is a recorded simplification, not a
  silent merge.

## 4. Coat (dielectric gloss layer with base attenuation)

The coat is a standard dielectric GGX lobe with its own roughness and IOR,
reusing the exact `D`/`G`/Schlick shape already mirrored by both backends:

```text
alpha_c = max(coatRoughness^2, 1e-3)
ndh     = max(0, dot(n, h)),  h = normalize(v + l)
vdh     = max(0, dot(v, h))
D       = alpha_c^2 / (pi * (ndh^2 * (alpha_c^2 - 1) + 1)^2)
G       = 2 * ndh / (vdh + alpha_c^2 * (1 - vdh^2) + 1e-9)
F0_c    = ((coatIor - 1) / (coatIor + 1))^2
F_c     = F0_c + (1 - F0_c) * (1 - vdh)^5
coat    = coat * F_c * D * G * ndl          # scalar, applied to all channels

base_scale = 1 - coat * coatDarkening
```

- `base_scale` multiplies the underlying diffuse, GGX-specular, and sheen
  lobes and the legacy bounce throughput. `coatDarkening = 0` keeps the base
  untouched; `coat = coatDarkening = 1` leaves only the coat lobe. This is
  tetopath's explicit linear meaning for the observed "darkening" knob; the
  observation does not carry the reference's exact falloff, so tetopath does not
  claim equivalence.
- The coat lobe is **additive** and is not multiplied by `base_scale`.
- `coatIor` changes only the coat Fresnel; the material's own `ior` keeps its
  B1a/B1b transmission meaning.
- Coat bump/normal inputs landed with B3 (`13-bump-normal-maps.md`). An
  "affect roughness" propagation knob and per-layer priority are still not
  implemented.

## 5. Combined direct-sun response

```text
base = diffuse (Lambert or Oren-Nayar) + existing GGX specular (Metal/Specular)
out  = base * base_scale
     + sheenColor * sheen * (1 - max(0, ndv))^p * (ndl / pi) * base_scale
     + coat * F_c * D_c * G_c * ndl
```

`Diffuse` has no base GGX term; `Metal` has no diffuse term; the sheen and
coat terms apply to all three models. The transmissive `Specular` path keeps
its own transmission/exterior logic; the direct-sun block still evaluates the
same combined response with its `diffuse_scale = 1 - transmission`, so a
coated glass keeps its coat highlight.

## 6. Buffers

```text
CPU PlanMaterial:   + sheen, sheen_color, sheen_roughness,
                      coat, coat_roughness, coat_ior, coat_darkening
MSL / G Material:   + float4 sheen  (rgb sheenColor, w sheen)
                    + float4 coat   (x roughness, y ior, z darkening, w weight)
                    dispersion.w    = sheen roughness (was padding)
                    Material layout assert 96 -> 128 bytes
```

No new bindings, no `Frame` change, no texture-table change. The host flattens
the resolved `PlanMaterial` once, so both backends consume the same slot.

## 7. Gates

| Gate | Extension |
|---|---|
| `material_smoke` | parse/clamp every sheen/coat channel, default identity, link-into-layer refusal, dedupe sensitivity, and render deltas: sheen on vs off and coat on vs off must differ, while both-off is bit-identical to a pre-B2b material |
| `gpu_parity` | new `sheen` and `coat` cases on a sphere fixture (standard mean/outlier contract), plus CPU/GPU "does it do something" deltas for each layer and a coat-darkening case |
| `meshio_smoke` | unchanged; B2b adds no mesh-contract fields |
| `docs/design/07-parity-roadmap.md` | gate table and counts updated with the new cases |

Tolerances follow the existing per-case mean/outlier contract: these are
smooth lobes, so the limits stay tight (`< 0.01` mean); the compares only need
to absorb float-vs-double rounding, not independent sampling.

## 8. What this slice deliberately does not adopt

Multiple sheen BRDF models, a separate fuzz layer, textured sheen/coat
colour/roughness channels, coat "affect roughness", anisotropy, the
`AbsorptionMedium` item, thin-film iridescence, and any change to the bounce
direction or RNG draw order. The coat bump/normal inputs are B3
(`13-bump-normal-maps.md`). `coatDarkening` is tetopath's own linear
interpretation, not a claim about the reference's falloff.

## Open questions

- Does sheen need to reach the sky/indirect term to read correctly on
  silhouettes, or is the direct-sun lobe enough at the demo's light ratios?
  Decide from renders before adding a second transport path.
- Is the linear `coatDarkening` mapping perceptually right, or should it be
  driven by the coat Fresnel/transmission? The observation does not pin the
  reference's falloff; keep ours explicit until a measured scene disagrees.
- Should sheen and coat channels accept scalar/colour textures once the
  texture seam has a reason to grow, or stay inline-only as authored look
  controls?
