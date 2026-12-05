# 05 — Displacement and round edges: analytic surface tests

**Status:** design only. Targets: `displace_mesh`, round-edge normal blend in
`render_sample` / CPU reference.
**Claim:** displacement has a height-field interpretation and round edges have
a closed-form normal blend. Both can be tested without comparing images.

## 1. Displacement as a height field

The bake displaces each vertex along the normal selected by the plan's
`displacement_direction`:

```
P' = P + n * (h(P) - zero) * amount
```

where `h(P)` is the texture's scalar value, `zero` is the rest height, and
`amount` is meters per unit height. For the default `vertex` direction `n` is
the accumulated, crease-aware shading normal; `smoothed` uses the unweighted
average of the incident face normals; `geometric` uses each triangle's face
normal and does not weld across faces.

For `vertex`/`smoothed`, vertices are welded by exact position and the bake
samples `h` **at each corner with that corner's own UV**, then averages the
heights. A UV-seam copy therefore keeps one displaced position (watertight)
while its height is the mean of the chart heights. Averaging the corner UVs
first would sample a coordinate that exists on neither side of the seam; a
UV-dependent test should assert the per-corner-height rule.

For `geometric`, each corner is sampled with its own UV and displaced along its
own face normal. Shared positions may therefore separate: that is the intended
per-face behaviour, not a seam bug.

### Exact cases

Use a planar quad grid in `y = 0`, normal `+Y`, and a constant texture with
height `h`:

| Input | Expected |
|---|---|
| `amount = 0` | every vertex exactly unchanged |
| `h = zero` | every vertex exactly unchanged |
| `amount = 2`, `h = 1`, `zero = 0` | every vertex moves by `+2Y` |
| `amount = -1`, `h = 0.5`, `zero = 0.25` | every vertex moves by `-0.25Y` |
| amount negative | displacement reverses; no clamp |

These cases validate the sign convention, the rest height, and the no-op
conditions. They should be exact within floating-point tolerance (the texture
evaluation is a constant).

### Linear height field

Use a test-only image with a linear ramp or a constant-plus-gradient texture;
`displace_mesh` accepts a `PlanTexture` and `PlanImage`, so the unit test can
bypass the plan-level “image displacement is rejected” rule. With

```
h(x,z) = a x + b z + c
```

the displaced grid is the plane `y = (a x + b z + c - zero) * amount`. Every
vertex lies exactly on that plane, so:

- triangle area is exactly the base area times `sqrt(1 + A² + B²)`, where
  `A = a * amount`, `B = b * amount`;
- every geometric normal is exactly `normalize(-A, 1, -B)`;
- a ray–plane intersection can be solved in closed form and compared to the
  mesh hit (with a sufficiently dense grid; for a linear field, even one quad
  is exact in the interior).

This is the cleanest displacement test: the expected surface is a plane.

### Curved height field

For `h(x,z) = A sin(kx) sin(kz)`, the graph area is

```
Area = ∫∫ sqrt(1 + h_x² + h_z²) dx dz
```

and the normal is `normalize(-h_x, 1, -h_z)`. A test can:

1. compute the integral with a high-resolution midpoint quadrature in the test
   (no external dependency);
2. compare the mesh area at increasing grid resolutions;
3. assert the relative error decreases roughly as `O(1/N²)` for a smooth field
   and is below a recorded budget at the finest grid;
4. compare per-vertex normals at interior vertices, excluding the boundary
   where the one-sided normal is biased.

This is a convergence test, not an exact equality. Record the observed order;
do not assert a theoretical order the discretization does not deliver.

### Radial displacement

Take a regular octahedron centered at the origin (or a UV sphere built in the
test). By symmetry its vertex normals are radial. With `h` constant:

```
|P'| = |P| + (h - zero) * amount
```

for every vertex, provided `(h - zero) * amount > -|P|` so the signed factor
`1 + delta/|P|` stays positive. Assert the radius within the double tolerance;
this validates “along the vertex normal” rather than “along the face normal” or
“along world Y.”

### Watertightness

After welding and displacement:

- every shared edge has identical endpoint positions on both triangles;
- no crack appears at a UV seam (the seam vertices share the position but not
  the UV);
- `ray_mesh` does not return a hit in the gap because there is no gap.

Test by building an edge map over the displaced triangles and asserting each
interior edge has two coincident endpoints within `1e-12`.

### Adaptive tessellation

`displace_mesh` can refine the mesh before the bake
(`DisplacementTessellation`). For each edge it evaluates the displaced field at
the midpoint and compares it with the midpoint of the displaced endpoints; the
edge splits when the deviation exceeds `tolerance`. Tests should assert:

- a closed cube with a varying height field gains triangles
  (`triangles_after > triangles_before`) and reports `levels`;
- the closed surface stays two-manifold: every undirected edge occurs exactly
  twice;
- no vertex lies strictly inside another triangle's edge (no T-junction);
- every child normal points outward, i.e. the split preserves the parent
  winding (cover the one-, two-, and three-marked-edge cases; the two-marked
  quad is the one most likely to be reversed);
- `triangle_budget` below the next pass's count leaves the mesh untouched and
  sets `budget_limited`;
- `max_depth` reached with edges still marked sets `depth_limited`;
- `tolerance = 0` disables the pass.

A plan-level case should use a displaced `MeshRef` with
`renderSubdivision = true` and a `KernelSettings.maxSubdivisionLevel` above the
authored level: the authored triangle count stays the base and
`PlanMesh.displacement_triangles_after` grows, while the same scene with
`renderSubdivision = false` keeps the authored tessellation.

## 2. Round edges: shading-only normal blend

At a hit near a crease, the mesh carries:

- `rn`: the unit bisector of the two face normals at the nearest crease edge;
- `rd`: the distance to that edge.

The reference shade does:

```
d = bary[c] * altitude[c]              // perpendicular distance to edge c
k = clamp(1 - d/R, 0, 1)
k = smoothstep(k) * roundness
n_brdf = normalize(n + (rn - n) k)
```

with `smoothstep(x) = x²(3-2x)`. At `d >= R`, `k=0`. At `d=0`, `k=roundness`.
The geometric normal, positions, BVH, depth, and shadow rays are unchanged.

### Exact blend cases

For a 90° edge with face normals `n1=(0,1,0)` and `n2=(1,0,0)`:

```
rn = normalize(n1+n2) = (1,1,0)/√2
```

| Input | Expected `n_brdf` |
|---|---|
| `d=0`, `roundness=1` | `rn` exactly |
| `d=R`, any roundness | `n1` exactly |
| `d=R/2`, `roundness=1` | `normalize(n1 + (rn-n1)*0.5)` |
| `roundness=0` | `n1` exactly, for every `d` |
| `R=0` | `n1` exactly |
| no crease (`rn=0`) | `n1` exactly |
| `d` slightly below `R` | blend close to `n1`, continuous |
| `d` slightly above `R` | `n1` exactly (no branch discontinuity) |

The `d=R/2` case is the interesting one because `smoothstep(0.5)=0.5`; it
checks the polynomial, not just the endpoints.

### Crease classification

`build_smooth_normals` marks a shared edge as a crease only when

```
n1 · n2 < cos(60°) = 0.5
```

Test:

- two coplanar triangles (`dot=1`) ⇒ no crease, `rn=0`;
- 30° fold (`dot≈0.866`) ⇒ no crease;
- 61° fold (`dot≈0.485`) ⇒ crease, `rn=normalize(n1+n2)`;
- 90° fold ⇒ crease;
- boundary edge (one face) ⇒ no crease in the current implementation;
- non-manifold edge (three faces) ⇒ no crease.

The threshold is a closed rule; test both sides of it, not just “a sharp cube
has a crease.”

### Geometry invariance

This is the most important round-edge test:

Run the same scene with `roundness=0` and `roundness=1`:

- primary `t`, `p`, and geometric `n` are identical;
- the geometric-normal AOV is identical;
- depth AOV is identical;
- BVH hit/miss is identical;
- only the shading normal (and therefore the shaded color) changes.

If positions or silhouettes change, the effect is no longer “shading-only” and
the doc's contract is broken.

### Shadow invariance

Shadow rays must use the geometric normal and the geometric position. A
round-edge setting must not change whether a point is shadowed by a nearby
edge. Test a sun ray that grazes a cube edge with `roundness=0` and `1`; the
visibility mask must be identical. This protects the smooth-terminator rule in
`architecture/10`: shading may bend the BRDF normal, visibility may not.

### Round-edge distance

`altitude[c]` is the altitude from corner `c` to the opposite edge. For a
triangle, `bary[c] * altitude[c]` is the perpendicular distance to that edge
because barycentric coordinates are normalized subtriangle areas. Test:

- centroid of an equilateral triangle: `d = altitude/3` to each edge;
- a point on an edge: `d=0`;
- the vertex opposite that edge (corner `c`): `d=altitude`;
- a degenerate triangle: altitude 0, no divide-by-zero, no crease blend.

## 3. Interaction with subdivision

Displacement is baked on the **control cage** or the evaluated mesh? In the
current plan it is applied to the `Mesh` handed to the plan (after subdivision
when the source is a subdivision surface). A test should make the pipeline
order explicit:

1. cage → Catmull-Clark level `k` → mesh;
2. mesh → adaptive displacement splits (`renderSubdivision` + displaced
   material; the authored level stays the base);
3. split mesh → displacement bake → displaced triangles;
4. displaced triangles → smooth normals / round-edge adjacency / BVH;
5. object-space mesh → placement `transform_mesh` → world-space mesh, which
   rebuilds smooth normals, round-edge adjacency, and the BVH again.

Displacement is therefore in object space, before placement. A test that bakes a
transform first and displaces afterward is testing a different pipeline.

Test that a constant-height displacement of a subdivided cube moves every
vertex along its smooth normal, and that the result is still watertight. This
is the seam where “subdivision then displacement” can accidentally use cage
normals or cage UVs.

## 4. Promotion

`tests/geometry_smoke.cpp` sections:

```
disp_const()       // amount/zero/height table, exact
disp_linear()      // plane height field: area, normal, ray hit
disp_radial()      // octahedron radius
disp_watertight()  // seam edge endpoints
disp_adaptive()    // split count, watertight, winding, budget/depth caps
round_blend()      // d=0, R/2, R, roundness=0, no crease
round_crease()     // 60° threshold both sides
round_geometry()   // t/p/n/depth/AOV invariance
round_shadow()     // visibility mask invariance
```

Print `disp: const=5/5 linear=4/4 radial=2/2`, `round: blend=6/6 geom=ok`.

## Pitfalls

- Displacing along the geometric normal instead of the welded vertex normal.
- Applying `amount` before subtracting `zero` (or vice versa).
- Forgetting that UV-seam vertices must share one displaced position.
- Testing round edges by comparing a rendered image: use `t`, `n`, `sn`, and
  the AOV buffers directly.
- Treating the crease threshold as `dot < 0` instead of `dot < 0.5`.
- Using `smoothstep` endpoints only; the midpoint catches a wrong polynomial.
- Letting round edges change shadow rays or silhouettes; that violates the
  shading-only contract in `architecture/12`.
