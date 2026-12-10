# 10 — Smooth shading, shadow terminator, and the diffuse model (Phase B2a)

**Status:** implemented 2026-10-27 (mesh smooth shading normals, terminator
policy, `diffuseModel` Lambert/OrenNayar); extended 2026-10-28 (the diffuse
bounce frame follows the interpolated normal on smooth meshes).
**Sources (read-only spec):** `the external observation archive (04-feature-surface.md)` §6
(diffuse variants, smooth shadow terminator), `../design/04-materials.md`
(honesty contract), `12-mesh-intake.md`../design (mesh contract this
extends), our `src/core/mesh.cpp`, `src/core/render.cpp`,
`src/gpu/kernels.metal`.

This page gates the first B2 slice. The observed reference offers Lambert /
Oren-Nayar / energy-preserving Oren-Nayar diffuse variants and a "smooth
shadow terminator" that fixes the self-intersecting low-poly terminator.
tetopath's meshes currently carry only flat face normals, so the terminator on
low-poly meshes is polygonal. This slice adds smooth shading normals as the
foundation and adopts the Oren-Nayar diffuse variant with tetopath's own math.
Sheen/fuzz and coat lobes are the follow-up B2b slice.

## 1. Channels

| Item | Channel | Type | Default | Meaning |
|---|---|---|---|---|
| `Material` | `diffuseModel` | string | `Lambert` | `Lambert` or `OrenNayar` (case-insensitive); unknown values fail the plan |
| `Material` | `diffuseRoughness` | float | absent (legacy) | Oren-Nayar's own roughness, clamped 0..1; absent keeps the glossy `roughness`, so earlier scenes render exactly as before |
| `MeshRef` | `smoothShading` | bool | `false` | use interpolated smooth normals for BRDF evaluation on this mesh |

`diffuseModel` is an enum channel (no link semantics, like
`dispersionMode`; a link attempt fails the plan for consistency). When
`Lambert` (the default) or the effective diffuse roughness is 0, all paths
stay bit-for-bit identical to the pre-B2a behavior.

## 2. Smooth shading normals (mesh contract extension)

tetopath's `Tri` carries flat geometric normals only. The slice adds per-corner
**shading normals**:

- **Computation (tetopath-own).** At BVH build time, vertices are welded by
  exact position and split by OBJ smooth group; for each corner the face
  normals of incident triangles in the same group are accumulated weighted by
  the triangle's angle at that vertex (angle-weighted vertex normals), then
  normalized and written back to each corner (`sn0/sn1/sn2`). Corners whose
  accumulation is degenerate keep the face normal. Computing inside
  `build_bvh()` means baked transforms (`transform_mesh`) re-derive consistent
  normals for free.
- **Break angle and hard groups.** `build_smooth_normals(angle)` accepts a
  0–180° break angle (default 180 keeps the historical all-smooth result),
  and an OBJ `s off` / negative group always stays hard. Different smooth
  groups never average across an edge.
- **File-provided normals win**: OBJ `vn` and glTF `NORMAL` both land in
  `Mesh::corner_normals`; missing or degenerate corners are derived with the
  rules above.
- **Interpolation.** At hit time the corner normals are interpolated with
  the same barycentric weights as the UV and normalized; a degenerate
  result falls back to the face normal. `MeshHit`/`Hit` gain a shading
  normal field alongside the geometric one.

## 3. Terminator policy (tetopath-own)

The observed fix targets the self-intersecting terminator that appears when
shading and ray construction share one normal. tetopath's policy separates the
two concerns:

- **BRDF evaluation uses the shading normal** `sn` when the owning MeshRef
  has `smoothShading` (direct-sun ndl, GGX, Oren-Nayar). Analytic shapes
  and meshes without the flag keep the geometric normal.
- **Ray construction stays geometric where self-intersection matters.**
  Shadow-ray origin offset, the light-visibility gate (`l·n_geom > 0`), and
  the refraction side tests keep the geometric normal. The shadow ray is not
  traced in the terminator band where the facet faces away but `sn` faces the
  light; the BRDF then fades the sun through `ndl_sn` instead of ending on a
  facet edge.
- **The diffuse bounce hemisphere follows `sn`** on smooth meshes, so the
  sky/indirect term is evaluated around the interpolated surface normal rather
  than the tessellation facets. The origin offset stays geometric, and the
  RNG draw order is unchanged (three jitter draws, same order).
- **The normal AOV stays geometric** (data passes describe geometry).

## 4. Oren-Nayar diffuse (published fit, cited)

Oren & Nayar 1994, the standard A+B simplification (as used in common
open-source renderers):

```text
sigma = roughness * (pi / 2)          # tetopath-own mapping; roughness in [0,1]
A     = 1 - sigma^2 / (2 * (sigma^2 + 0.33))
B     = 0.45 * sigma^2 / (sigma^2 + 0.09)
f_d   = albedo / pi * (A + B * max(0, cos(phi_i - phi_o)) * sin(alpha) * tan(beta)) * ndl
alpha = max(theta_i, theta_o);  beta = min(theta_i, theta_o)
```

- `diffuseRoughness` (inline only, 0..1) drives sigma independently of the
  specular lobe's `roughness`. When it is absent, sigma keeps the historical
  fallback to the glossy `roughness`, so scenes written before the channel
  existed are unchanged. MaterialX's `diffuse_roughness` /
  `base_diffuse_roughness` is now carried here instead of being reduced to
  "OrenNayar at the glossy roughness".
- `cos(phi_i - phi_o)` comes from the tangent-plane projections of `l` and
  `v`, clamped to `[0, 1]`; it is 0 when either perpendicular component
  vanishes.
- `sin(alpha) * tan(beta)` is evaluated in the numerically stable algebraic
  form `sqrt(1-ndl^2) * sqrt(1-ndv^2) / max(ndl, ndv)` (denominator > 0
  because ndl > 0 is guaranteed by the early return).
- The model applies to the diffuse term of every material model (Metal's
  diffuse term is zero anyway).
- The reference's *energy-preserving* Oren-Nayar variant is **not adopted**
  (recorded simplification; revisit only with a measured need).

## 5. Buffers

```text
CPU Tri / MSL Tri / GTri:  + 3 shading normals per corner (sn0, sn1, sn2)
                           MSL Tri layout assert 96 -> 144 bytes
GMeshRef:                  pad0 = smoothShading flag (0/1), size unchanged
MSL Material:              media.w = diffuse model enum (0 Lambert, 1 OrenNayar)
                           surface.z = diffuse roughness (-1 = glossy fallback)
                           (was pad; B2b later grows Material to 128, doc 11;
                           surface.z was a reserved lane, so the 224 B record
                           and contract version 22 are unchanged)
```

No new bindings; `Frame` unchanged.

## 6. Gates

| Gate | Extension |
|---|---|
| `material_smoke` | `diffuseModel` parsing (unknown fails loudly), dedupe, `OrenNayar` with no `diffuseRoughness` and `roughness = 0` renders bit-identically to `Lambert`, a visible On-vs-Off delta at `roughness > 0`, and `diffuseRoughness` changing the lobe while the glossy roughness stays 0 |
| `meshio_smoke` | corner shading normals are unit-length; welded shared vertices produce identical corner normals across adjacent triangles; mirrored transforms flip shading normals consistently |
| `gpu_parity` | new `cube-smooth` case (`smoothShading = true` on the existing cube fixture, standard mean/outlier contract) plus a smooth-vs-faceted delta check on both backends; new `oren-nayar` case plus a delta-vs-Lambert check; a sun-off sky/indirect delta proves the bounce frame follows `sn` |

Faceted and analytic cases keep their exact behavior (`brdf_n` is the geometric
normal); smooth-shaded cases are re-gated by the `cube-smooth` parity case and
the sun-off sky/indirect delta.

## 7. What this slice deliberately does not adopt

Energy-preserving Oren-Nayar, the sheen-like-roughness diffuse lobe,
curvature-based (as opposed to angle-weighted) normal smoothing, break-angle
edge preservation, consumption of file-provided normals, sheen/fuzz and coat
lobes (B2b), and a change to the number or order of RNG draws. (The bounce
hemisphere now follows `sn`; that reuses the same three draws.)

## Open questions

- Should the light-visibility gate move fully to the shading normal (with a
  geometric offset or a self-hit exclusion) for more physically consistent
  grazing behavior? The geometric gate plus the untraced terminator band is
  the conservative choice; revisit if visible artifacts appear at silhouettes.
- The interpolated silhouette still follows the tessellation at low
  subdivision levels; that is geometry, not shading. Limit-surface projection
  now runs by default (`../design/18-subdivision-backend.md` §2.2), so the
  remaining lever is more tessellation or feature-adaptive refinement rather
  than a higher level alone.
- Is the linear `sigma = roughness * pi/2` mapping perceptually right, or
  should it be quadratic (finer control near 0)? Decide from renders.
- Should `smoothShading` default to true for new scenes once visual
  regression is confirmed safe? A default flip is a visible, gated change.
