# 03 — Transforms, normals, and UVs

**Status:** design only. Targets: `Mat3x4`, `transform_mesh`,
`build_smooth_normals`, `MeshHit::uv`, `MeshRef::world_to_object`.
**Claim:** a baked transform must preserve geometry exactly, and a normal is
not a vector — it transforms by the inverse transpose.

## 1. Affine transform algebra

An affine transform is `p' = A p + t`, stored row-major as a `Mat3x4`. A
direction (no translation) is `v' = A v`.

Two identities drive every test:

```
point round-trip:   M⁻¹(M(p)) = p
direction:          (A d) transformed as a direction, never as a point
```

A ray transforms as:

```
o' = A o + t
d' = normalize(A d)
s  = t_ray * |A d|
```

The parameter `s` on the transformed unit-direction ray is **not** the old `t`
unless `|A d| = 1`. This is the most common transform bug: people transform
the origin and direction, then compare `t` directly.

### Derivation of the parameter relation

Let `p = o + t d`. Then

```
M(p) = (A o + t0) + t (A d)
```

To write that as `o' + s d'` with `|d'|=1`, set `d' = A d / |A d|`. Then
`s = t |A d|`. A uniform scale `s0` gives `|A d| = s0`, so `s = s0 t`.

## 2. Normals: inverse transpose

For a tangent `e` with `n · e = 0`, the transformed tangent is `A e`. The
transformed normal must satisfy

```
n' · (A e) = 0
```

Choosing `n' = A⁻ᵀ n` gives

```
(A⁻ᵀ n) · (A e) = n · (A⁻¹ A e) = n · e = 0
```

so `n' = normalize(A⁻ᵀ n)` is the correct normal direction. A rotation matrix
has `A⁻ᵀ = A`, which is why “just rotate the normal” works only for rigid
transforms.

### Cross-product identity

For any invertible `A`:

```
(A e1) × (A e2) = det(A) A⁻ᵀ (e1 × e2)
```

Therefore the geometric normal computed from transformed winding is the
inverse-transpose normal **up to the sign of `det(A)`**. A mirror
(`det < 0`) flips the winding, and a renderer must flip the computed normal
back to keep it on the original side. `transform_mesh` does exactly that:

```
n = normalize(cross(v1'-v0', v2'-v0'))
if (det(A) < 0) n = -n
```

### Cases

Use a triangle in the XY plane, `v0=(0,0,0)`, `v1=(1,0,0)`, `v2=(0,1,0)`,
`n=(0,0,1)`:

| Transform | Expected normal | Why |
|---|---|---|
| identity | `(0,0,1)` | baseline |
| rotate 90° about X | `(0,-1,0)` | rigid; normal rotates |
| uniform scale 2 | `(0,0,1)` | shape preserved |
| scale `(2,1,1)` | `(0,0,1)` | plane unchanged |
| scale `(1,2,1)` | `(0,0,1)` | plane unchanged |
| shear `x += 0.5 y` | `(0,0,1)` | plane unchanged |
| mirror `x -> -x` | `(0,0,1)` | winding flips; code flips back |
| slanted triangle + non-uniform scale | `normalize(A⁻ᵀ n)` | the real test |

The last row is the one that catches a rotation-only normal transform. Use a
plane `x + y + z = 0` (normal `(1,1,1)/√3`) and `A = diag(2, 1, 0.5)`.

## 3. Baked mesh invariants

`transform_mesh` bakes positions, recomputes geometric normals from winding,
carries UVs, and rebuilds the BVH. Test:

1. **Area:** for a triangle with unit normal `n`, the affine area scale is
   `area(M(tri)) / area(tri) = |det(A)| * |A⁻ᵀ n|`, within tolerance for
   random triangles and random invertible affine transforms. The simpler
   `|det(A)|` factor is correct only when `|A⁻ᵀ n| = 1`, for example a
   triangle in `z = const` under `A = diag(2, 1, 1)`.
2. **Distance:** for a rigid transform, all pairwise distances and angles are
   preserved; orientation (sign of a tetrahedron volume) is preserved unless
   mirrored.
3. **Ray parameter:** transform a random ray, intersect both meshes, and check
   `s = t |A d|` and that the hit point maps through `A` to the original hit
   point.
4. **UV:** `uv` values are exactly the same arrays after baking; a transform
   must not touch texture coordinates.
5. **Material slots:** preserved per triangle.
6. **BVH:** rebuilt; `ray_mesh` on the baked mesh equals brute force on the
   baked triangles.
7. **Mirror:** `det(A) < 0` flips the geometric normal; the triangle's winding
   in world space is reversed but the outward normal agrees with the
   inverse-transpose direction.

### Degenerate transforms

`det(A) == 0` cannot be inverted. The plan should reject it loudly before
baking (zero scale on an axis). If `transform_mesh` is called anyway, the
current code falls back to `(0,1,0)` when the transformed cross product has
zero length; that is a **placeholder**, not a mathematical normal. The test
asserts the plan-level refusal and records the fallback as unreachable.

## 4. Smooth normals

`build_smooth_normals` welds vertices by exact position and accumulates
incident face normals weighted by the corner angle:

```
n_v = normalize( Σ_faces n_face * θ_face,v )
```

where `θ` is the angle between the two edges at that corner of the face. This
is the standard angle-weighted vertex normal; area weighting is a different
(non-equivalent) choice.

### Exact fixtures

**Regular tetrahedron centered at the origin.** Each vertex is incident to
three equilateral faces, so all three corner angles are `π/3`. By symmetry the
sum of the three outward face normals is parallel to the vertex direction:

```
sn_i == normalize(v_i)      for every vertex
```

That is a beautiful, exact test: it validates welding, accumulation, angle
weighting, and normalization in one line.

**Cube.** For a cube corner, each of the three incident square faces contributes
90° at that corner in total — either one 90° triangle or two 45° triangles.
The split cancels, so the angle-weighted normal is exactly `(1,1,1)/√3` for
the corner `(1,1,1)`. That cancellation is a satisfying check, but do not
generalize it: for an arbitrary triangulation the split changes individual
corner angles, so compute the independent oracle by summing per-triangle
angles.

**Flat quad split into two triangles.** All four vertex normals must equal the
face normal; the shared diagonal must not bend the shading.

**Two planes meeting at 90°.** The shared edge's two vertex normals are the
angle-weighted average of the two face normals. With equal angles, the result
is the 45° bisector.

## 5. UV interpolation

The hit UV is

```
uv = w uv0 + u uv1 + v uv2
```

with the same `(w,u,v)` as the position. Test:

| Point | Expected UV |
|---|---|
| vertex `v0` | `uv0` exactly |
| vertex `v1` | `uv1` exactly |
| centroid | `(uv0+uv1+uv2)/3` |
| midpoint of edge 0–1 | `(uv0+uv1)/2` |
| any barycentric combination | bilinear barycentric formula |

Then test seams: two triangles share a position edge but have different UV
indices. `ray_mesh` must return the UV of the triangle that was hit, with no
interpolation across the seam. A hit exactly on the seam may choose either
triangle; assert that the returned UV is one of the two valid values, not a
blend.

Coordinate convention: tetopath stores top-left origin UVs. Do not silently
flip `v` in a geometry test; the loaders own that conversion
(`13-image-textures.md`).

## 6. Object-space inverse

`MeshRef::world_to_object` is used by Object projection and by displacement.
Test:

```
M.world_to_object.point(M.transform.point(p)) == p
```

for 1,000 random points and TRS transforms with rotation, non-uniform scale,
and translation. Include a mirrored transform. The inverse of a `Mat3x4` is
unique; a failure is a bug in the 3×3 inverse or the translation composition.

Also test that transforming a **normal** by `world_to_object` uses the inverse
transpose, not the matrix itself. If the code path uses `vector()` on a normal,
the test should fail for non-uniform scale.

## 7. Promotion

`tests/geometry_smoke.cpp` sections:

```
xform_roundtrip()     // point/direction/inverse
xform_normal()        // inverse transpose vs transformed cross
xform_measure()       // area scale, rigid distance, mirror
xform_ray()           // t scaling relation
smooth_tetra()        // sn == vertex direction, exact
smooth_cube()         // independent angle-weighted oracle
uv_bary()             // vertices, centroid, edges
uv_seam()             // no cross-triangle blending
```

Print `xform: 24/24`, `smooth: 8/8`, `uv: 6/6`.

## Pitfalls

- Transforming normals with `A` instead of `A⁻ᵀ`.
- Forgetting to flip the normal when `det(A) < 0`.
- Comparing `t` after a non-uniform transform without the `|A d|` factor.
- Recomputing smooth normals from already-welded data and calling it an oracle.
- Assuming a cube-corner cancellation generalizes to an arbitrary triangulation;
  compute the angle sum.
- Flipping `v` in a geometry test “to match an image”; the UV convention belongs
  to the loaders.
- Treating a zero-determinant transform as a normal case; it is a plan error.
