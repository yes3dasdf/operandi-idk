# 04 — Catmull-Clark: algebra, topology, and limits

**Status:** design only. Targets: `catmull_clark`, `subdivide_once`,
`triangulate`, UV subdivision.
**Claim:** before any shading, subdivision is linear algebra and topology. It
has exact counts, exact affine equivariance, and exact boundary rules.

## 1. The rules as implemented

For a closed 2-manifold cage:

```
face point    F_f = average(face vertices)
edge point    E_e = (v0 + v1 + F_left + F_right) / 4
vertex point  V'  = (F + 2 R + (n-3) P) / n
```

where `F` is the average of adjacent face points, `R` the average of edge
midpoints, and `n` the vertex valence. Every `n`-gon becomes `n` quads.

Boundary rules in `src/core/subdiv_native.cpp`:

- boundary edge point = midpoint;
- a vertex with exactly **two** boundary edges uses `(6P + P1 + P2) / 8`,
  where `P1`, `P2` are its boundary neighbours;
- a vertex with more irregular edges, or a non-manifold vertex, stays put;
- non-manifold interior edges use their midpoint.

Note the subtlety: a corner of a single open quad has two boundary edges, so it
uses the **boundary curve** rule, not “stay put.” The test must encode the
implemented rule, not the header comment's shorthand.

## 2. Exact topology counts

For a 2-manifold cage:

```
S   = Σ n_f = 2 E_int + E_boundary   (one quad per cage corner)
V'  = V + E + F                      (old vertices + one per edge + one per face)
F'  = S                              (each n-gon contributes n quads)
E'  = 2 E + S                        (2 per split old edge + one spoke per corner)
```

A non-manifold interior edge with `k > 2` faces breaks the `2 E_int` identity;
use `S = Σ n_f` directly. The `V'`, `F'`, and `E'` formulas still hold because
each corner still gets one quad and each unique edge still splits in two.

The face-point-to-edge-point spoke is shared by the two quads on either side
of that corner within the same original face, so it counts once in `E'`, not
`n` times. For a closed manifold `E_boundary = 0`, hence `S = 2E`,
`F' = 2E`, and `E' = 4E`. For an open mesh the boundary turns that into
`E' = 2E + S`, which is strictly less than `4E`. Equivalently, for a
manifold with boundary, `F' = 2E - E_boundary` and
`E' = 4E - E_boundary`. Never use `F' = 2E` or `E' = 4E` on a mesh with a
boundary.

These `V', E', F'` are counts of the refined **polygon cage**
(`subdivide_once`), before triangulation. The public `catmull_clark` returns a
triangle `Mesh`, where each quad gains one diagonal:

```
tris      = 2 F'
mesh_edges = E' + F'      (one diagonal per quad)
```

The cube's level 1 cage is `(26, 48, 24)`, but the returned triangle mesh has
`72` edges and `48` triangles. Do not assert the cage `E' = 48` on the
triangulated mesh; either reconstruct the cage counts through the relations
above or add a test seam for the refined cage.

### Cube fixture

Start with a quad cube: `V=8`, `E=12`, `F=6`.

| Level | V | E | F | Check |
|---:|---:|---:|---:|---|
| 0 | 8 | 12 | 6 | Euler: `8-12+6=2` |
| 1 | 26 | 48 | 24 | `26-48+24=2` |
| 2 | 98 | 192 | 96 | `98-192+96=2` |
| 3 | 386 | 768 | 384 | `386-768+384=2` |

Each level must satisfy Euler's formula with `χ = 2` (closed) and
`F_k = S_{k-1}`. Assert the exact integers, not a range.

### Triangle cage

For a single triangle: `V=3`, `E=3`, `F=1`, so `S = 3` and level 1 has
`V'=7`, `E'=2·3+3=9`, `F'=3`. Euler is `7-9+3=1`, the disk characteristic,
not `2`. All three output faces are quads. The count difference from the quad
case is a good check that the implementation does not assume quads.

For a single quad `V=4`, `E=4`, `F=1`, `S=4` ⇒ `V'=9`, `E'=12`, `F'=4`,
again with `χ=1`. Both fixtures are open, so any test that hard-codes
`E'=4E` or `F'=2E` will fail here — correctly.

## 3. Affine equivariance

All Catmull-Clark rules are convex/barycentric averages. Therefore, for any
affine `M`:

```
subdiv(M(cage)) == M(subdiv(cage))
```

exactly, up to floating-point rounding. This single identity covers
translation, rotation, uniform scale, non-uniform scale, shear, and mirroring.

Test with a random affine `M` and a small cage; compare every output vertex.
A failure means a rule uses a distance, an angle, or a normal where it must use
only positions — a common accidental “improvement.”

## 4. Planar and boundary fixtures

### Planar grid

A flat `n × n` quad grid in `y=0` must stay exactly in `y=0` at every level.
This catches a rule that accidentally projects or renormalizes positions.

### Straight boundary

A boundary vertex on a straight line must remain on that line:

```
P, P1, P2 collinear  ⇒  (6P + P1 + P2)/8 is collinear
```

and the boundary edge midpoint stays on the line. Test a 1×4 strip: every
subdivision level keeps `y=0` and `x` within the original segment.

### Boundary corner

For a single quad, compute the expected corner explicitly:

```
P' = (6P + P1 + P2) / 8
```

with `P1`, `P2` the two boundary neighbours at level 0. Assert that value; do
not assume the corner is fixed. The same test catches a future rule change.

### Non-manifold

A T-junction or three faces sharing an edge: the edge point must be the
midpoint and incident vertices must stay put. Assert no crash, no NaN, and the
documented fallback. This is a **limits** test: the implementation deliberately
does not invent topology.

## 5. Limit behavior

Subdivision is not a projection to a sphere. Do not test “cube becomes sphere.”
Test properties that are true:

1. **Containment:** for a convex cage, subdivided points stay inside the cage's
   convex hull (all rules are convex combinations).
2. **Symmetry:** a cube with octahedral symmetry produces a mesh with the same
   symmetry; sorted coordinate extents along `x`, `y`, `z` are equal.
3. **Convergence:** the maximum displacement of a **persistent** vertex
   decreases. New edge/face points have no level-`k` counterpart, so compare
   only old vertices, which Catmull-Clark keeps and moves:

   ```
   d_k = max over old vertices v of |V_v^(k+1) - V_v^(k)|
   d_{k+1} < d_k
   ```

   for `k = 1..5` on the cube fixture. This is a discrete Cauchy check, not an
   exact limit. Do not compare `max |V_{k+1} - V_k|` over the whole vertex sets:
   the sets have different sizes and no natural correspondence.
4. **Limit normal at a cube corner:** by symmetry the limit normal points
   along the body diagonal. For the corner `(1,1,1)` on a cube centered at the
   origin, the limit normal is `(1,1,1)/√3`. Assert the angle is below `1e-6`
   (CPU) after enough levels, or compute the limit normal via the subdivision
   matrix for an exact value.
5. **Planar grid:** the limit surface is the plane; normals stay `(0,1,0)`.

A genuine limit-position test can be added later using the Catmull-Clark
subdivision matrix and its dominant eigenvector. That is a fun extension, but
the test should not guess a closed form.

## 6. UV domains

UVs subdivide in their own topology. A UV-seam vertex has distinct indices per
side, so the seam becomes a UV boundary.

Test:

| Fixture | Expectation |
|---|---|
| quad with UVs `(0,0),(1,0),(1,1),(0,1)` | all UVs stay in `[0,1]²`; face-center UV `(0.5,0.5)` |
| cube with per-face UVs | each face chart stays in its own square; no chart bleeds into another |
| seam edge | UV edge point is the midpoint of the two seam-side UVs, not the position midpoint |
| cage with one face missing UVs | UV subdivision is skipped entirely; triangle UVs are `(0,0)` |
| shared position index, different UV indices | the position vertex stays shared; the UV topology splits, so the seam remains |

A useful invariant: all output UVs lie in the convex hull of the old UVs of
their UV chart. If a parent face is its own chart (every edge is a seam), the
tighter per-face hull also holds. Do not assert per-parent-face containment
for a shared chart vertex: its new UV is a convex combination of the whole
incident chart ring, not just the one parent face.

## 7. Level 0 and triangulation

`level = 0` still runs `triangulate`, so a quad cage becomes two triangles per
quad with no new points.

- vertex positions exactly equal the cage points;
- UVs exactly equal the cage UVs;
- total area equals the polygon area for a planar convex face (fan
  triangulation is exact in the plane);
- triangle count is `Σ (n_f - 2)`;
- BVH is built and `ray_mesh` agrees with brute force (link to
  `02-bvh-differential.md`).

Negative levels: the code clamps `<0` to `0`. Test the clamp, or reject at the
plan layer; do not leave it unspecified.

## 8. Determinism and indexing

Subdivision must be deterministic: same `PolyMesh` in, same `Mesh` out, byte
for byte (floating-point operations are the same sequence). Assert:

- `catmull_clark(cage, k)` twice gives identical positions;
- face iteration order changes indices and floating-point summation order, but
  the **set** of positions agrees within the double tolerance above, not
  necessarily bit-for-bit;
- a face with fewer than three corners or repeated point indices is sanitized
  away, and the remaining cage still subdivides.

Do not test that reordering faces leaves indices unchanged; it should not. Test
geometry after sorting by position.

## 9. Promotion

`tests/geometry_smoke.cpp` sections:

```
subdiv_counts()      // cube/triangle V,E,F per level, Euler
subdiv_affine()      // random affine commutes with subdivision
subdiv_planar()      // grid stays planar; boundary line stays straight
subdiv_boundary()    // single-quad corner formula
subdiv_symmetry()    // cube extents and corner limit normal
subdiv_uv()          // chart containment, seam midpoint, missing-UV fallback
subdiv_level0()      // triangulation counts/area
```

Print `subdiv: counts=ok affine=ok boundary=ok uv=ok`.

## Pitfalls

- Assuming the limit of a cube is a sphere.
- Using the header's “corner stays put” comment when the implemented rule for a
  two-boundary-edge corner is the boundary curve.
- Counting only quad cages; a triangle cage exposes quad-only assumptions.
- Comparing UVs across a seam as if they were one chart.
- Testing a limit position with an invented closed form instead of a matrix
  eigenvector or a convergence check.
- Letting face order change the expected geometric positions: sort before
  comparing sets.
