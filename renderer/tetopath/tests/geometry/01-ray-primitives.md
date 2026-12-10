# 01 — Ray primitives: sphere, plane, triangle

**Status:** design only. Target: `ray_sphere`, `ray_plane`, `ray_tri`.
**Claim:** every primary hit in the analytic path has a closed-form answer that
can be checked without rendering.

## 1. Ray–sphere

### Math

For a unit direction,

```
|o + t d - c|² = r²
t² + 2 b t + (|o-c|² - r²) = 0,   b = (o-c)·d
disc = b² - (|o-c|² - r²)
t± = -b ± sqrt(disc)
```

The near root is `t-`; if `t- < 1e-3` the code switches to `t+`, which handles
a camera inside the sphere. The hit normal is `(p - c) / r`.

The discriminant is the squared distance from the center to the ray minus `r²`,
so `disc < 0` is a miss, `disc == 0` is a tangent, and `disc > 0` is a
two-point hit. This is a nicer invariant than testing `t` alone.

### Cases

Sphere `c = (0,0,0)`, `r = 1`:

| Ray | Expected |
|---|---|
| `o=(0,0,5)`, `d=(0,0,-1)` | `t=4`, `p=(0,0,1)`, `n=(0,0,1)` |
| `o=(1,0,5)`, `d=(0,0,-1)` | tangent: `disc=0`, `t=5`, `n=(1,0,0)` |
| `o=(0,0,0)` , `d=(1,0,0)` | inside: near root `-1` rejected, `t=1`, `n=(1,0,0)` |
| `o=(0,0,0.5)`, `d=(0,0,1)` | inside: near root `-1.5` rejected, `t=0.5`, `n=(0,0,1)` |
| `o=(2,0,5)`, `d=(0,0,-1)` | miss, `disc<0` |
| `o=(0,0,5)`, `d=(0,1,0)` | miss (parallel offset) |
| sphere at `(0,0,10)`, `o=(0,0,5)`, `d=(0,0,-1)` | both roots negative ⇒ no hit |
| `o=(0,0,1)`, `d=(0,0,1)` | starts on sphere: both roots `0,-2` are below the epsilon ⇒ no hit |

Add a case with a non-unit `d`? The renderer normalizes camera rays, but a
defensive test should either normalize on entry or document that `t` is not a
distance. Do not silently change the contract.

### Property tests

For 10,000 random rays aimed at the sphere:

- a hit satisfies `| |p-c| - r | < tol`;
- `disc >= -tol` for every hit;
- the near root is chosen unless it is below the epsilon;
- `t` is invariant under rigid motion of `(o,c,d)` (rotate/translate both);
- scaling the sphere and the ray by `s` scales `t` by `s`.

The last two catch a hand-rolled formula that forgets the normalization.

## 2. Ray–plane

### Math

For a horizontal plane at height `y = h`:

```
t = (h - o.y) / d.y
p = o + t d
n = (0, sign(-d.y), 0)
```

The normal faces the ray, so a ray from above sees `+Y` and a ray from below
sees `-Y`. The code pins `p.y = h` exactly to avoid checker shimmer at `y=0`;
that is a deliberate exactness rule, not a rounding accident.

`|d.y| < 1e-9` is a parallel miss. `t < 1e-3` is rejected, so a ray starting on
the plane does not self-hit. `t >= best->t` keeps the closest hit.

### Cases

Plane `y = 0`:

| Ray | Expected |
|---|---|
| `o=(0,5,0)`, `d=(0,-1,0)` | `t=5`, `n=(0,1,0)` |
| `o=(0,-5,0)`, `d=(0,1,0)` | `t=5`, `n=(0,-1,0)` |
| `o=(0,5,0)`, `d=(1,0,0)` | miss (parallel) |
| `o=(0,1e-4,0)`, `d=(0,-1,0)` | reject (`t < 1e-3`) |
| `o=(3,2,-4)`, `d=(0,-1,0)` | `p=(3,0,-4)` exactly |

The last row is the interesting one: the renderer overwrites `p.y` with `h`,
so the test should assert exact equality, not tolerance, for that component.

## 3. Ray–triangle (Möller–Trumbore)

### Math

```
e1 = v1 - v0
e2 = v2 - v0
pvec = d × e2
det  = e1 · pvec
u    = ((o - v0) · pvec) / det
qvec = (o - v0) × e1
v    = (d · qvec) / det
t    = (e2 · qvec) / det
```

`(1-u-v, u, v)` are the barycentrics. The geometric normal is
`normalize(e1 × e2)`. `det` is proportional to the signed volume of the
tetrahedron `(o, v0, v1, v2)`; `det == 0` means the ray is parallel to the
triangle plane or the triangle is degenerate.

The implementation rejects `u < 0`, `u > 1`, `v < 0`, `u+v > 1`, and
`t <= 1e-6`. Those are the exact rules a test must encode.

`ray_tri` has the `t <= 1e-6` gate; `ray_mesh` additionally requires its
closest hit to satisfy `t > 1e-4`. Test both entry points separately because
the two epsilons differ by two orders of magnitude.

### Cases

Triangle `v0=(0,0,0)`, `v1=(1,0,0)`, `v2=(0,1,0)`, normal `+Z`. Unless the
ray column says otherwise, `d=(0,0,-1)`:

| Ray | Expected |
|---|---|
| `o=(0.2,0.3,1)`, `d=(0,0,-1)` | `t=1`, `u=0.2`, `v=0.3`, `p=(0.2,0.3,0)` |
| centroid `o=(1/3,1/3,1)` | `u=v=1/3`, `w=1/3` |
| vertex `o=(0,0,1)` | `u=v=0`, `w=1` |
| edge `o=(0.5,0,1)` | `u=0.5`, `v=0` |
| edge `o=(0,0.5,1)` | `u=0`, `v=0.5` |
| edge `o=(0.5,0.5,1)` | `u+v=1`, `w=0` |
| just outside `o=(1.01,0,1)` | miss |
| backward `o=(0.2,0.3,1)`, `d=(0,0,1)` | ray points away from the plane; `t<0` ⇒ miss |
| in-plane `o=(0.2,0.3,0)`, `d=(0,1,0)` | `det=0` ⇒ miss |
| backface `o=(0.2,0.3,-1)`, `d=(0,0,1)` | **hit**, same `u,v` (the renderer is double-sided) |
| degenerate `v2=(2,0,0)`, same ray as row 1 | `det=0` ⇒ miss |

Starting on the sphere is direction-sensitive: with `d=(0,0,-1)` from
`(0,0,1)`, the near root `0` is rejected and the far root `t=2` is the exit
hit. Only the outward case above has both roots below the epsilon.

The backface row is a contract check: shadows and primary hits use the same
two-sided test unless a material rule says otherwise.

### Derivation check

For a point `p` known to be in the triangle, recover barycentrics from areas:

```
u = area(v0,p,v2) / area(v0,v1,v2)
v = area(v0,v1,p) / area(v0,v1,v2)
```

with signed areas. This is an independent oracle: compute `p` from random
barycentrics, intersect the ray `(p + z, -z)`, and compare the returned
`(u,v)` to the authored pair. This catches sign and index swaps that a single
centroid case would miss.

### Watertightness

The current test is not watertight: a ray exactly on a shared edge can miss
both triangles because the barycentric endpoints are evaluated in floating
point. Design a **measured** test rather than pretending perfection:

1. Build a fan of `N` triangles around a vertex.
2. Cast rays through points on each shared edge and through the vertex.
3. Repeat with the sample point pushed `epsilon` into each adjacent triangle,
   using `epsilon = 0`, `1e-9`, `1e-7`, `1e-5` in the triangle plane.
4. Assert zero misses at the largest epsilon, and record the exact-edge
   (`epsilon = 0`) miss rate as a baseline.

If the rate is unacceptable later, the fix is a watertight edge rule (top-left
style or exact predicates), not a looser test. The doc records the measured
number so a future change has a target.

### Degenerate and extreme cases

- zero-area triangle (duplicate vertices, collinear points);
- very large coordinates (`1e7`) and very small triangles (`1e-7`) — the fixed
  `1e-12` determinant threshold is scale-dependent; measure where it breaks;
- grazing rays (angle below `1e-6` to the plane);
- self-intersection offset: `ray_tri` rejects `t <= 1e-6`, while the
  `ray_mesh` closest-hit wrapper additionally requires `t > 1e-4`. A ray from
  `p + n * 1e-3` aimed back at the triangle still hits at `t = 1e-3`; only an
  offset below the active epsilon, or a ray pointing away, avoids the
  self-hit. State which entry point the case uses.

## 4. Combined closest-hit rule

The analytic path tests sphere, then planes, then meshes, keeping the smallest
`t`. Design one mixed scene per backend:

- sphere and plane at `t=4` and `t=2`; assert plane wins;
- two meshes with overlapping triangles; assert nearest `t` wins even if the
  farther mesh is visited first;
- exact tie `t1 == t2`: document the deterministic order (first inserted wins)
  rather than asserting a physical preference.

This is the only test where the primitive functions are composed; keep it
separate from the scalar cases so a failure points at one layer.

## 5. Promotion

Implement `tests/geometry_smoke.cpp` with three sections:

```
sphere_cases()   // 6-8 exact cases + random property
plane_cases()    // 5 exact cases + exact y rule
triangle_cases() // 9 exact cases + area-oracle + edge sweep
```

Print one line per family (`sphere: 8/8`, `plane: 5/5`, `triangle: 12/12`)
and the worst observed `t` error. Link this page from the test header.

## Pitfalls

- Forgetting `d` normalization: `t` is no longer a distance and every analytic
  expected value is wrong.
- Using `disc >= 0` with a fixed epsilon that is too large for small spheres.
- Testing the centroid only: it hides `u`/`v` swaps and edge-sign errors.
- Expecting a hit when the code intentionally rejects `t < 1e-3`.
- Treating the geometric normal as a shading normal (smooth normals are
  covered in `03-transforms-normals-uv.md`).
- Comparing a double CPU `t` to a float GPU `t` with a double tolerance.
