# Geometry test design notes

**Status:** design only, 2026-10-28. No test code is added by this folder.
These are math-first specs to implement later “for fun” — small, exact, and
independent of the renderer's visual output.

**Why geometry is the fun part:** most geometry claims have an analytic
answer. A ray–sphere hit has a closed-form `t`; a transformed normal has an
inverse-transpose identity; a Catmull-Clark level has exact vertex/edge/face
counts. We can assert numbers, not tolerances on a picture.

## Folder layout

| File | Covers |
|---|---|
| `01-ray-primitives.md` | sphere, plane, triangle; closed-form hits and barycentrics |
| `02-bvh-differential.md` | BVH traversal vs brute force; slab math; structural invariants |
| `03-transforms-normals-uv.md` | affine transforms, inverse-transpose normals, mirrors, smooth normals, UV interpolation |
| `04-subdivision-algebra.md` | Catmull-Clark topology counts, affine invariance, boundary rules, limit behavior |
| `05-displacement-round-edges.md` | analytic height fields, displacement normals/area, round-edge normal blend |
| `06-camera-sampling-geometry.md` | pixel rays, thin lens, disk/triangle sampling moments, solid angle |

Each page has the same shape: **claim → math → cases → pitfalls → promotion**.
Pages never depend on a rendered image, a golden PNG, or a vendor file.

## Conventions

- `o` is the ray origin, `d` the ray direction, `t` the ray parameter, and
  `p(t) = o + t d`. Unless stated otherwise, `|d| = 1`, so `t` is a distance.
- `v0, v1, v2` are triangle corners; `e1 = v1 - v0`, `e2 = v2 - v0`.
- Barycentrics are `(w, u, v)` with `w = 1 - u - v`; the point is
  `w v0 + u v1 + v v2`. `u` belongs to `v1`, `v` to `v2`.
- Normals are unit length unless explicitly called “unnormalized”.
- Expected values are computed in **double**; the GPU is a float mirror.
- Topology counts (vertices, edges, faces, leaf sizes) are **exact integers**.
- Random property tests use a fixed seed and print the seed on failure.
- No test should import a renderer image to decide a geometry fact. Images are
  for the quality gates in `../../docs/design/22-pre-denoise-quality.md`.

## Tolerance policy

The renderer mixes double (CPU) and float (GPU) paths, and the code has
intentional epsilons: analytic primary surfaces accept `t >= 1e-3`, `ray_tri`
accepts `t > 1e-6`, and the `ray_mesh` closest-hit wrapper tightens that to
`t > 1e-4`. A test must state which rule and which entry point it is testing.

| Quantity | CPU (double) | GPU (float) |
|---|---|---|
| scalar `t`, coordinate | `1e-9 * max(1, |a|, |b|)` | `1e-5 * max(1, |a|, |b|)` |
| unit normal component | `1e-9` | `1e-5` |
| barycentric | `1e-10` | `1e-5` |
| area / volume | `1e-9 * scale²` | `1e-5 * scale²` |
| topology / index | exact | exact |

When a test straddles an epsilon boundary, it asserts the **documented rule**,
not an arbitrary ideal. For example, a ray starting exactly on a sphere and
pointing away is rejected because both roots are below `1e-3`; pointing inward,
it is accepted at the far root. The test says which case it means.

## Promotion checklist

When one of these pages becomes code:

1. Add `tests/geometry_smoke.cpp` (or split by page if it grows).
2. Implement the scalar cases first; they are cheap and pinpoint the formula.
3. Add the property/differential case with a fixed seed and a shrinkable
   failure report (print seed, ray, triangle, expected, actual).
4. Add the CPU/GPU mirror only for code both backends share; GPU tolerance is
   the table above.
5. Add the test to `build.sh` and print one line per invariant.
6. Leave this page as the derivation; link the test from it.
7. Prefer **one named invariant per check** (`"sphere tangent t == 5"`) over a
   generic `"geometry ok"`.

## What these tests deliberately do not cover

- Visual quality, noise, sampling convergence → `22-pre-denoise-quality.md`.
- Material shading, BRDF energy → `material_smoke` / `gpu_parity`.
- File intake and node translation → `meshio_smoke` / importer tests.
- Vendor behavior or archive data. Everything here is our own math.

## A useful mental model

Geometry tests form a pyramid:

```
closed-form scalar  →  one-object analytic scene  →  differential/property  →  CPU/GPU parity
```

The bottom is exact and fast. The top is expensive and only proves agreement.
If a formula is wrong, the bottom catches it before a renderer is involved.
