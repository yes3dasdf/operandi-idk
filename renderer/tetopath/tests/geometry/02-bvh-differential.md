# 02 — BVH: differential and structural tests

**Status:** design only. Target: `Mesh::build_bvh`, `ray_mesh`,
`ray_mesh_any`.
**Claim:** a BVH must not change the answer. It may only change how fast the
answer is found.

This is the highest-value geometry test in the set: a differential test against
brute force catches almost every traversal bug, and it needs no reference image.

## 1. The differential oracle

Build a mesh with `M = 64` random triangles. Cast `R = 5000` random rays.
Compute:

```
brute(r) = min t over all triangles, using ray_tri
bvh(r)   = ray_mesh(r, mesh).t
```

Assert, for every ray:

- `brute.hit == bvh.hit`;
- if hit, `|brute.t - bvh.t| <= 1e-9 * max(1, |t|)` (CPU double);
- if the nearest triangle is unique, `brute.tri == bvh.tri`;
- normals agree within `1e-9` after unit normalization.

The brute-force side uses the **same** `ray_tri` as the BVH. That is
intentional: this test isolates traversal, not the triangle formula. The
triangle formula has its own analytic tests in `01-ray-primitives.md`.
Apply the wrapper's `t > 1e-4` gate on the brute side too; otherwise a triangle
between `1e-6` and `1e-4` produces a legitimate mismatch that is not a
traversal bug.

### Deterministic ray generation

Generate directions uniformly on the sphere:

```
z   = 1 - 2 u
phi = 2π v
d   = (sqrt(1-z²) cos φ, sqrt(1-z²) sin φ, z)
```

Origins: uniform in a box that encloses the mesh, expanded by 20%. Add:

- 10% rays originating inside the box;
- 10% axis-aligned rays;
- 10% rays aimed at random triangle centroids (guaranteed hits);
- 5% grazing rays parallel to an axis.

Use one fixed seed and print it. A failure report must print the ray, the
expected and actual `t`, and the triangle index so it can be replayed in a
one-line repro.

## 2. Slab math

For an axis-aligned box `[lo, hi]` and a ray `o + t d`:

```
for each axis i:
  a = (lo[i] - o[i]) / d[i]
  b = (hi[i] - o[i]) / d[i]
  tmin = max(tmin, min(a,b))
  tmax = min(tmax, max(a,b))
hit if tmax >= max(tmin, 0)
```

The implementation substitutes `d[i] = 1e-30` when the direction component is
zero. That is a pragmatic parallel-ray guard. Tests must cover:

| Case | Expectation |
|---|---|
| box in front, ray through it | hit; `tmin >= 0` |
| box behind ray | `tmax < 0` ⇒ miss |
| origin inside box | `tmin < 0 < tmax` ⇒ overlap; clip the interval to `[0, tmax]` |
| ray parallel and inside slab | slab imposes no interval |
| ray parallel and outside slab | interval empty ⇒ miss |
| zero-thickness box (plane-like bounds) | hit only on the exact slab |
| ray exactly along a face | hit; no divide-by-zero |

The current traversal does not explicitly reject `tmax < 0`; it relies on the
triangle tests' distance gates (`ray_tri`: `t > 1e-6`, `ray_mesh`: `t > 1e-4`).
The test should assert the final result, not the intermediate interval, and a
future optimization may add the `tmax < 0` early-out. Record that in the test
name if it matters.

## 3. Structural invariants

For any mesh with `n > 0`:

1. `nodes[0]` is the root.
2. `tri_order` is a permutation of `0..n-1`.
3. Every **reachable** leaf has `tri_count in [1, 8]`; every reachable internal
   node has `left >= 0`, `tri_count == 0`, and `left + 1 < nodes.size()`.
   The build resizes to `b.node + 2` before visiting a node, so `nodes` may
   contain unreachable entries; validate the reachable tree, never every raw
   array slot.
4. For every node, its bounds contain the bounds of every triangle in its
   subtree (with a float epsilon because node bounds are `float`).
5. A parent's bounds contain both children's bounds.
6. The number of **reachable** nodes is `<= 2n - 1` (binary tree bound) and
   leaves are between `ceil(n/8)` and `n` for `n > 0`. `nodes.size()` itself can
   exceed that by unreachable entries; for `n = 1` it is exactly `2`, so do not
   assert the bound on `nodes.size()`.
7. Traversal stack depth is below the fixed `64` in the MSL **and** CPU
   traversal paths; the CPU *build* stack is the separate `128`. Compute the
   exact depth for the fixture and assert the traversal bound.
8. Build twice from the same triangles: the **set** of leaves is the same and
   traversal results are identical. Do not require identical `tri_order`:
   `std::sort` is not stable for equal centroid keys.

`n = 0, 1, 7, 8, 9, 16, 17` are the boundary sizes: `n = 0` is the empty
tree (`nodes.empty()`), `1 <= n <= 8` is one root leaf, and `n = 9` is the
first split.

## 4. Adversarial geometry

These are the cases that break naive BVHs:

| Fixture | What it stresses |
|---|---|
| all triangles coplanar | split axis ties; zero-thickness bounds |
| all centroids identical | median split degenerates; both halves still valid |
| duplicate triangles | equal `t`; traversal order tie |
| one huge triangle + many tiny ones | bounds dominated by one primitive |
| long thin slivers | float bounds and grazing rays |
| triangles at `1e7` offset | float node bounds lose precision |
| triangles at `1e-7` scale | fixed `1e-12` determinant threshold |
| degenerate (zero-area) triangles | zero bounds, `det ~ 0` |
| empty mesh | `nodes.empty()`, `ray_mesh` false |
| a mesh with exactly one triangle | root leaf, no child indices |

### Float-bounds test

The triangle positions are `double`, but `BvhNode` stores `float lo/hi`. A
triangle that lies just outside a node's rounded bounds can be skipped. Design
a dedicated test:

1. Place a cube at offset `1e7` with size `1` and cast rays at face centers.
2. Compare BVH hits against brute force.
3. Record any misses; if present, the fix is either `double` node bounds or a
   conservative epsilon expansion at build time, not a looser ray test.

This is a real correctness seam, not a hypothetical: the test should exist even
if the current scene scales do not hit it.

## 5. Any-hit traversal

`ray_mesh_any(r, m, max_t)` is the shadow-ray path. Its contract:

```
any_hit(r, max_t) == exists triangle with ray_tri and 1e-4 < t < max_t
```

Test on the same random fixture:

- for 1,000 random `max_t` values, compare against brute force;
- `max_t = 0` ⇒ false (unless a hit at exactly zero, which the primitive
  rejects);
- a ray starting at `p + n * 1e-3` and pointing **away** from the surface must
  not report that triangle; if it points back at the surface it hits at
  `t = 1e-3`, which is above the `1e-4` gate and is therefore a legitimate hit;
- any-hit may stop early, but must not report a hit when the closest hit is
  beyond `max_t`;
- the boolean result must equal `ray_mesh(...).hit && ray_mesh(...).t < max_t`
  (both paths use the same strict `t > 1e-4` gate).

The last equivalence is the cleanest gate: closest-hit and any-hit share the
same triangles and epsilons, so a mismatch is a traversal bug.

## 6. Performance smoke (optional, not a correctness gate)

Once correctness is green, record:

- build time for `M = 10^3, 10^4, 10^5` triangles;
- average node visits per ray vs brute-force triangle tests;
- any-hit early-out rate for shadow rays.

Do not assert absolute milliseconds in CI. Assert only that node visits grow
sublinearly with `M` on the fixed fixture, and print the numbers for the
record.

## 7. Promotion

`tests/geometry_smoke.cpp` sections:

```
bvh_diff()        // 64 tris × 5000 rays vs brute force
bvh_struct()      // counts, bounds, leaf sizes, depth
bvh_edge_sizes()  // n = 0,1,7,8,9,16,17
bvh_adversarial() // coplanar, duplicate, huge offset, tiny scale
bvh_anyhit()      // equivalence with closest hit
```

Print `bvh: rays=5000 mismatches=0`, `nodes=...`, `max_depth=...`. A mismatch
must print a replayable ray and triangle index.

## Pitfalls

- Comparing BVH output to a *different* intersection routine: then a failure
  cannot tell traversal from triangle math. Use the same `ray_tri`.
- Forgetting that node bounds are `float` while triangles are `double`.
- Treating equal-`t` coplanar triangles as a mismatch: compare `t`, not always
  `tri_idx`.
- Using random unseeded rays: a failure becomes unreproducible.
- Asserting `nodes.size() == 2 * leaves - 1` without accounting for the
  build's temporary resize; assert the bound, then the exact count on a
  fixture if desired.
- Forgetting that the shadow path has its own epsilon and early-out.
