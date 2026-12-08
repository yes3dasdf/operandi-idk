# SDF fractal catalogue

Status: **landed through program 17** (2026-12-07). This is a menu of
candidates for tetopath's built-in SDF programs and Operandi's SDF items,
after the original programs 0–5. It is not a spec, a schedule or a promise.
Formulas here are published mathematics; nothing comes from a paid pack's
OSL, names or presets.

The renderer stays the gate: a family is added to tetopath first (CPU and
Metal distance estimators, plan acceptance, smoke tests), then exposed in
Operandi. A family that cannot be marched reliably is not exposed.

## What already exists

| # | Operandi item | Field | Notes |
| --- | --- | --- | --- |
| 0 | Mandelbulb | triplex spherical `z -> z^power + c` | power 0.01–64, classic 8 |
| 1 | Menger Sponge | `abs` + sort + scale-3 fold | exact-looking IFS, cheap; fold offset 1.6–2.4 |
| 2 | Julia | quaternion `z -> z^power + c`, fixed `c` | power 2–8 |
| 3 | Mandelbox | box fold + sphere fold + scale | `fold_scale` −1.5 classic |
| 4 | Quaternion | quaternion Mandelbrot, `c` = point, w slice | power 2–8, slice W |
| 5 | Sierpinski | tetrahedral mirror fold + scale-2 step | iterations 12, bounds ±2 |
| 6 | Mandelbulb Julia | triplex step at power 8, fixed `julia_c` | the triplex Julia set |
| 7 | Burning Ship | `abs` components before the triplex step | power 2, depth 12 |
| 8 | Mandelbar | conjugate y and z before the triplex step | tricorn family |
| 9 | Celtic | `abs` of the power's x, then add c | power 2, depth 12 |
| 10 | Bicomplex | bicomplex square (`k² = +1`) on a w slice | `julia_c[3]` is the slice, default 0.1 |
| 11 | Kleinian | abs fold + sphere inversion + similarity | inversion radius, scale, offset |
| 12 | Apollonian | tetrahedral mirror fold + the same inversion | shared inversion fields |
| 13 | Koch Snowflake | folded 2D Koch SDF extruded along z | slab half-thickness in `julia_c[0]` |
| 14 | Polyhedral KIFS | antipodal face-plane fold + scale/offset | solid in `meta2.w`: tetra/octa/dodeca/icosa |
| 15 | Koch Surface | tetrahedral half-scale IFS shell | shell half-thickness in `julia_c[0]` |
| 16 | Bicomplex Julia | bicomplex square with fixed `c` on a w slice | `slice_w` is the slice; the Fixed Radius slot carries it |
| 17 | Periodic Surface | gyroid / Schwarz P / Schwarz D trig field | kind in `meta2.x`, frequency in `power`, shell in `julia_c[0]` |

Programs 0–10 share the 112-byte `OslSdf` record; the inversion fields
(`params3`, `meta2`) took it to 144 bytes for 11–12, and the Phase G warp
stack took it to 400 bytes for every program. Programs 6–17 reuse existing
rows or `julia_c`/`meta2`/`fixed_radius` slots, so neither the Koch prism, the
polyhedral KIFS, the Koch surface, the bicomplex Julia nor the periodic
surfaces added record growth (2026-12-07).

## How to judge a candidate

A candidate is worth a built-in program when all of these hold:

1. **Published and derivable.** The iteration or fold is described in public
   mathematics (papers, books, well-documented community formulas). No
   proprietary source is read or copied.
2. **A usable distance bound.** Escape-time estimators give
   `0.5 * log(r) * r / dr`; IFS/conformal folds give `|p| / dr`. If the bound
   is only heuristic (anti-holomorphic maps, non-conformal folds), the
   renderer needs a conservative step factor and the docs must say so.
3. **Bounded and finite.** The attractor fits a box and no parameter makes the
   DE NaN or infinite; validation refuses the bad corners.
4. **Affordable.** One DE costs about 10–20 iterations with a handful of
   arithmetic ops. A normal costs four more DEs; a shadow ray one more. A
   program that needs 20-plane folds at 30 iterations is a preview toy, not a
   default.
5. **A distinct look.** It should not be a renamed Mandelbox with one constant
   changed.
6. **Testable.** A point table, a hit and a miss, a normal, a shadow and a CPU
   image. Metal parity is the same arithmetic order, not a separate formula.

## Families at a glance

| Working name | Kind | Core operation | Extra fields | Cost | Risk | Priority |
| --- | --- | --- | --- | --- | --- | --- |
| Quaternion variants (Tricorn, Burning Ship, Celtic) | escape-time | quaternion power with conjugate/abs/celtic step | `variant` int | low | low | 1 (triplex versions landed as 6–9) |
| Mandelbox variants (box limit, rotation) | fold | box/sphere fold with limit or per-step rotation | box limit, rotation | low | low | 1 |
| Kleinian | conformal IFS | plane fold + sphere inversion + similarity | radius, offset | medium | medium | 2 |
| Apollonian | conformal IFS | tetrahedral fold + sphere inversion | radius, offset | medium | medium | 2 |
| Sierpinski tetrahedron | IFS | `abs` + sort + scale-2 fold | offset | low | low | 2 |
| Polyhedral KIFS (dodeca/icosa/tetra/octa) | IFS | repeated plane folds + scale | polyhedron, offset | medium | medium | 3 |
| Bicomplex Mandelbrot/Julia | escape-time | bicomplex square + c | slice | medium | medium | 3 (Mandelbrot slice landed as 10) |
| Menger variants / Jerusalem cube | IFS | scale-3 fold with a different cut | fold mode/offset | low | medium | 3 |
| Planar escape-time relief (Mandelbrot, Burning Ship, …) | escape-time 2D | 2D iteration + slab | kind, thickness | low | medium | 4 (landed as 18) |
| Koch (2D IFS, extruded) | planar IFS | four scale-1/3 maps | offset/thickness | low | medium | 4 |
| Gyroid / Schwarz P/D | periodic surface | trigonometric field | frequency, thickness | high | high (not a true SDF) | 4 |
| Sphereflake / finite sphere IFS | constructive | repeated sphere placements | depth, ratio | low | low | 5 (not classical) |

“Priority” is the order this catalogue recommends, not a commitment. The first
two rows are extensions of existing programs and cost no new program number.

## 1. Escape-time algebraic families

These keep the familiar `z -> F(z) + c` shape and the escape-time DE. They are
the cheapest way to get new looks because the march, bounds and UI already
exist.

### 1.1 Quaternion variants: Tricorn, Burning Ship, Celtic

The quaternion Julia (program 2) and quaternion Mandelbrot (program 4) already
carry `power`, `julia_c` and `sliceW`. A single `variant` row can select one
of these steps before the power:

```
variant 0, Standard:   q = q^p + c
variant 1, Conjugate:  q = conj(q)^p + c          // Tricorn / Mandelbar
variant 2, Abs:        q = abs4(q)^p + c          // Burning Ship flavour
variant 3, Celtic:     q = celtic(q^p) + c        // abs on the real part
```

`abs4` is component-wise absolute value. `celtic` takes the product, makes its
real part positive, and leaves the rest:

```
q2 = q * q
q2.x = abs(q2.x)
q = q2 + c
```

For a general power, repeated quaternion multiplication is used, exactly as
the Julia estimator already does. The derivative bound stays

```
dr = p * max(r, eps)^(p-1) * dr + (mandelbrot ? 1 : 0)
d  = 0.5 * log(max(r, eps)) * r / max(dr, eps)
```

The +1 term is present for the Mandelbrot form and absent for the Julia form,
as today.

**Caveat.** `conj` and `abs` are anti-holomorphic or non-holomorphic; the
scalar `dr` is a conservative bound, not an exact derivative. Use a step
factor (0.6–0.8) for these variants. The standard variant keeps the current
0.9. The landed triplex programs (6–9) keep the house 0.9 and the smoke
image shows no holes; the `step_scale` row can lower it per item later.

**UI.** Add a `Variant` choice row to programs 2 and 4. Its default is
Standard, so old scenes render exactly as before. The row is hidden for the
other programs.

**Why first.** It reuses the existing estimator and gives three visually
distinct families for a small amount of code. It needs one integer row, so it
lands with the `meta2` bump (or as a separate program number if the bump is
delayed). The names are generic mathematical names, not pack names.

**Landed differently (2026-12-04).** The triplex (Mandelbulb) forms became
programs 6 (Mandelbulb Julia, fixed `julia_c` at power 8), 7 (Burning Ship),
8 (Mandelbar) and 9 (Celtic), each reusing `power`, `bailout` and
`iterations`; the bicomplex square is program 10. The quaternion `variant`
row on programs 2 and 4 landed 2026-12-06 as described here.

### 1.2 Mandelbox variants (extension, not a new program)

The Mandelbox already has the box fold, sphere fold, scale and two radii. Two
continuous rows add a lot of range without a new program:

- **Box fold limit `L`.** Replace the fixed fold at 1 with
  `z = clamp(z, -L, L) * 2 - z`. `L = 1` is today's box; smaller `L` makes a
  denser, more folded shape.
- **Per-iteration rotation.** Apply a unit quaternion (or an axis-angle) to
  `z` before the scale-and-offset step. A rotation is an isometry, so the
  derivative factor does not change; the shape does.

```
for i in 0..n:
  z = clamp(z, -L, L) * 2 - z
  r2 = dot(z, z)
  if (r2 < min2) {
    k = fixed2 / min2
    z *= k
    dr *= k
  } else if (r2 < fixed2) {
    k = fixed2 / r2
    z *= k
    dr *= k
  }
  if (rotation) z = rotate(z, rotation)
  z = z * fold_scale + c
  dr = dr * abs(fold_scale) + 1
return length(z) / max(dr, eps) * scale
```

`L` now needs the 144-byte bump: `params2.w` carries `step_scale`, so `L`
belongs in `params3`. The rotation fits `julia_c`, which the Mandelbox does
not otherwise use.

**Look.** `L < 1` gives a more crystalline, less bulbous box; a slow rotation
turns the Mandelbox into a twisted, almost organic lattice. `fold_scale` is
already a row, so the −1.5/2/3/4 variants need no code.

**Landed (2026-12-06).** As above: `params3.w` is the box limit, `meta2.y`
turns the rotation on, and `julia_c.xyz`/`.w` hold the axis and the angle in
radians (the plan channel `boxRotationAngle` is in degrees and the reader
converts). The rotation is off by default so every earlier scene keeps its
shape.

### 1.3 Bicomplex Mandelbrot and Julia

Bicomplex numbers are four real components with

```
i^2 = j^2 = -1,   k = i j,   k^2 = +1,   i j = j i
```

Write `z = (a, b, c, d)` for `a + b i + c j + d k`. Multiplication is
commutative:

```
(a,b,c,d) * (e,f,g,h) =
  (a e - b f - c g + d h,
   a f + b e - c h - d g,
   a g - b h + c e - d f,
   a h + b g + c f + d e)
```

The square is the special case:

```
square(a,b,c,d) =
  (a^2 - b^2 - c^2 + d^2,
   2 a b - 2 c d,
   2 a c - 2 b d,
   2 a d + 2 b c)
```

The 3D slice fixes one component. A practical convention:

- Mandelbrot: `c = (x, y, z, sliceW)`, start `z = 0`.
- Julia: `c = julia_c` (four values), start `z = (x, y, z, sliceW)`.

Then `z = square(z) + c`. The escape radius is the 4D length
`r = sqrt(a^2 + b^2 + c^2 + d^2)`, and the derivative bound is

```
dr = 2 * r * dr + (mandelbrot ? 1 : 0)
d  = 0.5 * log(max(r, eps)) * r / max(dr, eps)
```

**Caveat.** Bicomplex numbers have zero divisors, so `|zw| = |z||w|` does not
hold in the ordinary norm; the estimate is a bound with a safety factor. Use
0.5–0.7 for stepping and test slices at several `sliceW` values. The result is
a genuinely different 4D slice, not a reparameterised quaternion. On the
`sliceW = 0` axis the center view sits on a cusp and the tetrahedral normal is
ill-conditioned, so the item default is `sliceW = 0.1`.

**Fields.** `power` is 2 (the square); a power row is unnecessary. `sliceW`
reuses the existing `julia_c[3]` convention if the program is added next to
program 4, or a dedicated field if the layout is bumped.

**Landed (2026-12-07).** Program 16, the bicomplex Julia set. Its whole
four-part constant is `julia_c`, so the slice gets its own `slice_w` field
(the Slice W row reads it; programs 4/10 keep `julia_c[3]`). The plan carries
it in the Fixed Radius slot, which program 16 does not otherwise use, so the
400-byte record stays. Default `c = 0.4i`, `slice_w = 0.1`, 12 iterations,
bailout 2, bounds ±2 and a 0.6 step (the catalogue's 0.5–0.7 range); the
estimate has no Mandelbrot `+1` term. A coarse-vs-fine probe found no holes at
0.9 either, but 0.6 keeps the margin the zero divisors make worthwhile.

### 1.4 Mandelbar / Tricorn as a standalone family

The 2D Tricorn is `z -> conj(z)^2 + c`. Its quaternion embedding is the
Conjugate variant above. A standalone program is only worth it if the UI wants
a separate Add Item entry; otherwise the variant row is enough. The 2D Tricorn
slice is also covered by the planar program in section 3.

### 1.5 “Mandelbulb 4D”, hypercomplex and other embeddings

There is no single canonical 3D/4D Mandelbulb. The triplex spherical formula
(program 0) and the quaternion formula (programs 2/4) are two embeddings with
different algebra. “4D rotation Mandelbulb” usually means a quaternion power
with a fixed 4D rotation applied between steps; that is a **variant of the
quaternion programs**, not a new base family. Add it only after the quaternion
variants settle, and expose the rotation as four numbers (a unit quaternion)
or an axis-angle row.

Avoid “project a 4D set into 3D and call it a distance estimator”: without a
derivative bound the march either stalls or overshoots.

## 2. Fold and IFS families

These are often the most striking shapes per line of code. The common pattern
is: fold the point into a fundamental domain, scale it, translate it, and
multiply the derivative by the scale. The distance estimate is
`|p| / dr` after the last fold.

### 2.1 Kleinian limit set

A Kleinian group is generated by inversions in spheres (and reflections). A
practical 3D estimator uses a plane fold, a sphere inversion and a similarity:

```
p = query
dr = 1
for i in 0..n:
  p = abs(p)                       // reflection fold, isometry
  r2 = max(dot(p, p), min_r2)      // clamp to keep dr finite
  k = R2 / r2                      // inversion derivative factor
  p = p * k                        // centre-origin inversion
  p = p * S - offset               // similarity: scale S, translation
  dr *= S * k
return length(p) / max(dr, eps)
```

`R2` is the squared inversion radius, `S` the similarity scale, `offset` a
3-vector. `abs(p)` is three plane reflections; it is an isometry, so `dr` does
not change there. The inversion is conformal, so the scalar factor is exact
until the clamp.

**Suggested defaults.** `R2 = 1`, `S = 2`, `offset = (1, 0, 0)`, `n = 12`,
`min_r2 = 1e-4`. Bounds about `[-4, 4]` are generous; the UI can tighten them.
Use a step factor of 0.9 unless testing shows holes.

**Look.** Bulbous, organic, negatively curved lattices with sphere-like
chambers. Changing `offset` moves through different Kleinian groups; small
changes are visually large.

**Risk.** Inversions make `dr` grow quickly; clamp `r2` and break out when
`|p|` exceeds the bounds. The exact group depends on the offset and the
inversion radius; the shape is a family, not one canonical object. Document
the chosen convention.

**Landed (2026-12-05).** Program 11, exactly the loop above. `params3.x` is the
inversion radius (the DE uses its square), `params3.y` the similarity scale,
`params3.z` the clamp radius (`min_radius`), and `julia_c.xyz` the offset;
`meta2` stays reserved. The item defaults are `R = 1`, `S = 2`, offset
`(0.5, 0.5, 0.5)`, `n = 12`, `min_radius = 0.01`, bounds `[-1.5, 1.5]`. The
offset differs from the `(1, 0, 0)` above because it fills the default box with
the symmetric limit-set pattern; `(1, 0, 0)` leaves the limit set as a thin
axis set near the origin, and a 0.9 step skips it. The 144-byte `OslSdf` bump
was taken here.

### 2.2 Apollonian gasket

The Apollonian gasket is the limit set of four mutually tangent spheres under
inversions. In 3D, combine a tetrahedral fold with a sphere inversion:

```
p = query
dr = 1
for i in 0..n:
  // tetrahedral mirror planes (reflections, isometries)
  if (p.x + p.y < 0) p.xy = -p.yx
  if (p.x + p.z < 0) p.xz = -p.zx
  if (p.y + p.z < 0) p.yz = -p.zy
  r2 = max(dot(p, p), min_r2)
  k = R2 / r2
  p = p * k
  p = p * S - offset
  dr *= S * k
return length(p) / max(dr, eps)
```

The three `if` swaps are reflections across the tetrahedral mirror planes; they
select the fundamental chamber. The inversion plus similarity generates the
gasket. Because the fold and inversion are both conformal/isometric, `dr` is a
valid scalar factor.

**Suggested defaults.** `R2 = 1`, `S = 2`, `offset = (1, 1, 1)` or
`(1, 0, 0)` (try both; they are different groups), `n = 12`, `min_r2 = 1e-4`.
Bounds `[-4, 4]`, step 0.9.

**Look.** A 3D sphere-packing gasket: round chambers, triangular tunnels,
self-similar at every scale.

**Risk.** The exact offsets and scale must be checked against a reference
render; many “Apollonian” formulas in circulation are Kleinian variants. Pick
one published construction, name it “Apollonian gasket (tetrahedral)” and
document the convention. Do not claim it is the unique 3D Apollonian.

**Landed (2026-12-07).** Program 12, exactly the loop above: the three
tetrahedral mirror swaps, then the sphere inversion (clamped by
`min_radius`) and the similarity. It reuses the Kleinian fields:
`inversion_radius` is R (the DE uses R²), `similarity_scale` S,
`min_radius` the clamp radius and `julia_c.xyz` the offset; no `OslSdf`
growth and no contract change. The item defaults are `R = 1`, `S = 2`,
offset `(1, 1, 1)`, `n = 12`, `min_radius = 0.01`, bounds `[-2, 2]` and
step 0.9. The offset is the published `(1, 1, 1)` choice; the core gasket
fills about ±2, while the self-similar outer chambers run past that box
and are clipped. The centre line runs through a tunnel, so the smoke test
uses an off-centre ray that enters a chamber.

### 2.3 Sierpinski tetrahedron (landed as program 5, 2026-12-03)

A low-cost IFS with a tetrahedral fold:

```
p = query
dr = 1
for i in 0..n:
  // tetrahedral mirrors x+y=0, x+z=0, y+z=0
  if (p.x + p.y < 0) p.xy = -p.yx
  if (p.x + p.z < 0) p.xz = -p.zx
  if (p.y + p.z < 0) p.yz = -p.zy
  p = p * 2 - 1
  dr *= 2
return length(p) / max(dr, eps)
```

The three reflections fold the point into the chamber nearest the vertex
`(1, 1, 1)`; the scale-2 step inverts the four corner maps. An `abs` + sort
fold gives the cube-symmetric “Sierpinski cube”, not the tetrahedron, so it is
not used here.

**Defaults.** `n = 12`, bounds `[-2, 2]`, step 0.9. The item's uniform scale
and `iterations` are the animated rows; there are no escape or fold rows.

**Look.** A four-sided pyramid of triangular holes; much lighter than the
Menger sponge and visually complementary.

**Risk.** The DE is a bound, not exact at chamber boundaries. The CPU smoke
test gates a hit, a miss, the normal, a shadow and a low-resolution image;
Metal uses the same arithmetic order.

### 2.4 Sierpinski octahedron and other simplex folds

The octahedral analogue uses the eight sign combinations and a different
fundamental chamber. A practical implementation is an IFS with 6 or 8
similitudes (one per face/vertex), choosing the nearest map each iteration;
the derivative scale is the product of the similarity ratios. This is more
branchy than the tetrahedral fold, but still cheap at 8–12 iterations.

**Priority.** Lower than the tetrahedron. The octahedral look is similar to
the tetrahedral one from many angles; add it only if users ask for the extra
symmetry.

### 2.5 Menger variants and the Jerusalem cube

The Menger sponge is the scale-3, offset-2, `abs` + sort fold. Natural variants:

- **Fold limit.** Replace the fixed `2` offset with a parameter near 2; this
  changes the hole size and thickness.
- **Jerusalem cube.** A recursive cross cut on every face rather than one
  through the centre. It is a Menger-family construction, but the exact DE is
  not the same one-line fold; it needs a derived fold or an IFS with more
  branches.
- **Cantor dust / carpet.** Remove the cross cut and keep the eight corner
  copies; the result is a dust with a simpler fold. A 2D Sierpinski carpet is
  a planar IFS (section 3) if extruded.

**Recommendation.** Add a `fold offset` (or `cross scale`) row to the Menger
program before adding a new program. It is one continuous parameter, fits the
existing record, and gives the family more range. Treat the Jerusalem cube as
a separate, provisional program only after its fold is derived and checked.

**Landed (2026-12-07).** Program 1 has a **Fold Offset** row: the fold's mod
period, 1.6–2.4 (2 is the classic sponge), stored in the otherwise unused
`julia_c[0]` of the plan. Smaller values widen the tunnels and thin the walls;
larger values narrow them. The range is what a six-axis coarse-vs-fine ray
probe found hole-free at the default 0.9 step; the Operandi item keeps the
value in its own optional `menger_fold` field so an older scene's `julia_c`
stays untouched. The Jerusalem cube is still open.

### 2.6 Polyhedral folds: dodecahedron and icosahedron

A polyhedral KIFS reflects the point across the face planes of a regular
polyhedron, then scales and translates:

```
p = query
dr = 1
for i in 0..n:
  for each face normal n_j:
    p -= 2 * min(0, dot(p, n_j)) * n_j
  p = p * S - offset
  dr *= S
return length(p) / max(dr, eps)
```

Plane reflections are isometries, so `dr` is exact. The normal sets are:

- tetrahedron: 4 normals `(1,1,1)`, `(1,-1,-1)`, `(-1,1,-1)`, `(-1,-1,1)`;
- octahedron: 8 normals `(±1, ±1, ±1)`;
- dodecahedron: 12 face normals built from the golden ratio;
- icosahedron: 20 face normals built from the golden ratio.

**Suggested defaults.** `S = 2`, `offset = (0.5, 0.5, 0.5)`, `n = 10`,
bounds `[-2, 2]`, step 0.9. Use 4 or 8 normals first; 12/20 are heavier.

**Look.** Crystalline, angular fractals with the symmetry of the chosen solid.
The dodecahedron and icosahedron are visually distinct from the cube-based
Menger family.

**Risk.** The fold count multiplies the DE cost. Keep the polyhedron as a
small enum and choose the normal table outside the inner loop. The DE is a
bound at the chamber boundaries.

**Landed (2026-12-07).** Program 14 holds all four solids in one program:
`meta2.w` is the solid (0 tetrahedron, 1 octahedron, 2 dodecahedron,
3 icosahedron), `fold_scale` is the scale step S and `julia_c.xyz` is the
offset. A row change is a real UI/command choice, not a separate program.
The fold keeps one plane of each antipodal normal pair (4, 4, 6 and 10
planes), which is half the catalogue's face list and keeps the inner loop
affordable. The catalogue's literal face-normal set does not generate a
finite reflection group for these solids — an orbit probe diverges — so the
fold is a kaleidoscopic approximation and the DE is only approximately
conservative at the chamber boundaries. A coarse-vs-fine ray probe at
step 0.9 saw 0.1–0.9% mismatches, mostly on silhouettes; the 0.9 default is
kept and holes are checked at that step. One shared offset does not frame all
four solids: the item's default is the tetrahedron's offset, and changing the
solid follows that solid's preset unless the user has tuned the offset.
Defaults are `n = 10`, `S = 2`, bounds `[-2, 2]`, step 0.9.

### 2.7 Koch snowflake / Koch surface

The 2D Koch curve is a four-map IFS with ratio 1/3 and rotations ±60°:

```
z -> z / 3
z -> z / 3 * e^{ i pi/3 } + 1/3
z -> z / 3 * e^{-i pi/3 } + 1/2 + i sqrt(3)/6
z -> z / 3 + 2/3
```

A reliable 3D item is a **Koch snowflake prism**: evaluate the 2D IFS on
`(x, y)` and extrude along `z` with a half-thickness (section 3). A true 3D
“Koch surface” (bumps on every face of a tetrahedron) is a fractal surface
with no interior; it needs a thickness and a more complex map set.

**Recommendation.** Do the prism first. A true 3D Koch surface is a later,
lower-priority experiment.

**Landed (2026-12-07).** Program 13: the published fold-based 2D Koch SDF
(Kathy kfahn22's `sdf/kochSDF.glsl`) divided by 3 to make it a conservative
1-Lipschitz estimate, then `max(cross, |z| - half)` along z. The measured raw
ratio was 1.40–3.00× the true distance, so the 3× scale keeps the default 0.9
step safe. The slab half-thickness rides `julia_c[0]`; no record growth.

**Landed (2026-12-07).** Program 15, the true 3D Koch surface: the attractor
of the four half-scale maps at the tetrahedron's vertices, a surface of
dimension 2 (`4 x (1/2)^d`) with no interior. The tetrahedral mirror fold
sends a query point to the piece at vertex `(1,1,1)/sqrt(3)`, whose first
approximation is the triangle with corners `(1,0,0)/sqrt(3)` and its
permutations; peeling the map back with `z -> 2z - v0` and dividing by `2^n`
gives the distance. A 0.5 safety factor keeps it conservative (a scan found
up to 1.65x the sampled attractor distance before it). `julia_c[0]` is the
shell's half-thickness, so the zero set is a thickened fractal surface rather
than an infinitely thin sheet. No `OslSdf` growth. A coarse (0.9) vs fine
(0.1) march probe at the default thickness found no holes from two axes;
`gpu_parity` checks the Metal mirror.

### 2.8 Generic KIFS program

Instead of one program per fold, a single **Kaleidoscopic IFS** program can
carry a fold mode:

```
fold_mode: box | tetra | octa | dodeca | icosa
p = fold(p, fold_mode)
p = p * scale - offset
dr *= scale
```

Parameters: `scale` (2–4), `offset` (3), `fold_mode` (enum), `iterations`.
This can reproduce the Sierpinski tetrahedron, Menger-like folds and the
polyhedral family. It is a strong “one program, many looks” candidate, but it
also makes the Properties panel abstract and the test matrix large.

**Recommendation.** Ship the concrete Sierpinski tetrahedron first, then decide
whether a generic KIFS is worth the UI. Do not build a bytecode interpreter;
a small enum of folds inside the DE is enough.

### 2.9 Sphereflake / finite sphere IFS

A recursive sphere arrangement is not a classical fractal but is a valid,
robust SDF and a good “mathy” item:

```
d = |p - centre| - radius
for each child at depth i:
  d = min(d, |p - child_centre| - child_radius)
```

The finite-depth union is exact (a union of spheres), and the infinite limit
is the fractal. It is cheap and hole-free, and makes a good testbed for the SDF
item UI. It is lower priority because it is not a distance-estimator fractal in
the same sense as the others.

## 3. Planar escape-time relief

A 2D escape-time set can become a 3D SDF item as a thin slab or a relief. This
is not a true 3D fractal, but it is cheap, familiar and visually useful.

Evaluate the 2D set in `(x, y)` with the usual escape-time DE:

```
d2 = 0.5 * log(max(r, eps)) * r / max(dr, eps)
```

For a slab of half-thickness `h` centred at `z0`:

```
outside = max(abs(z - z0) - h, 0)
d = sqrt(max(d2, 0)^2 + outside^2)
```

If the 2D set is filled (Mandelbrot interior), the escape DE is positive
outside and undefined inside; a practical signed form uses
`d2 = escaped ? d2 : -d2`, which is heuristic. A boundary ribbon (thin slab
around the boundary) is the honest version.

Candidate 2D iterations:

| Kind | Iteration |
| --- | --- |
| Mandelbrot | `z = 0`, `c = (x, y)`, `z -> z^2 + c` |
| Julia | `z = (x, y)`, `c` fixed, `z -> z^2 + c` |
| Burning Ship | `z -> (abs(Re z) + i abs(Im z))^2 + c` |
| Tricorn | `z -> conj(z)^2 + c` |
| Celtic | `z -> (abs(Re(z^2)) + i Im(z^2)) + c` |
| Buffalo | `z -> (abs(Re z) - i abs(Im z))^2 + c` |

Skip the 2D sets whose DE is not a distance bound without extra work:
Lyapunov (parameter-space, no natural DE), Magnet (poles), Newton/Nova
(root basins, no escape), Buddhabrot (density, not a surface).

**Why it is attractive.** One program with a `kind` enum gives users the
classic Mandelbrot and Burning Ship silhouettes in 3D, with a tiny DE and
predictable performance. The slab thickness is a single row.

**Risk.** It is a 2D set in a 3D item; say so in the UI. The normals on the
side walls are fine with the slab formula; a zero-thickness surface is not.

**Landed as program 18 (2026-12-07).** The Mandelbrot, Burning Ship, Tricorn,
Celtic and Buffalo rows are implemented; the 2D Julia is left out of v1 because
it needs a fixed constant of its own (one more item row and constant lane) and
the catalogue's fixed-constant Julia variants already cover that look in 3D.
The kind reuses the `variant` lane (`meta2.x`) and the slab half-thickness
`julia_c[0]`, so `OslSdf` stays 400 B. The signed form is
`d2 = escaped ? estimate : -max(estimate, floor)`, with `r` clamped to at
least 1 in the estimator; the slab is the exact intersection
`max(d2, |z| - half)`, and the diagonal is used only where both terms are
outside. Both marches cap the step at 0.5. The slice is centred at `z = 0`
(the catalogue's `z0` is fixed for v1).

## 4. Not fractals, but mathy SDF surfaces

These are periodic minimal surfaces, not fractals. They are worth listing
because they are common “mathy” SDF requests and test different machinery
(trigonometry, no escape loop).

### 4.1 Gyroid

```
g = sin(x) cos(y) + sin(y) cos(z) + sin(z) cos(x)
grad = (cos x cos y - sin z sin x,
        -sin x sin y + cos y cos z,
        -sin y sin z + cos z cos x)
d = abs(g) / max(length(grad), eps)
```

The surface is `g = 0`; a solid can use `g` directly, and a thick shell uses
`abs(g) - thickness`. The field is not a true SDF far from the surface; use a
step factor of 0.5 and tight bounds around the region of interest.

### 4.2 Schwarz P and D

```
P: cos(x) + cos(y) + cos(z)
D: cos(x) cos(y) cos(z) - sin(x) sin(y) sin(z)
```

Same approximate-distance treatment as the gyroid. These are period-one
surfaces; frequency is a scale on the point.

**Recommendation.** Treat these as a separate “periodic surface” program (or a
future material/displacement feature), not as a fractal family. They are
expensive per DE and need careful step scaling.

**Landed (2026-12-07).** Program 17, the periodic surface: one program with a
`Surface` row (**Gyroid**, **Schwarz P**, **Schwarz D**). The kind rides the
quaternion `variant` lane (`meta2.x`), the frequency the unused `power`
(`params.x`), and the shell half-thickness `julia_c[0]` (the Koch row), so
`OslSdf` stays 400 B and the contract v22. The CPU estimate is
`|g| / max(|grad g|, eps) - half` with the gradient scaled by the frequency;
both marches cap the step at 0.5 because the estimate is only locally a bound.
Defaults: frequency 2, half-thickness 0.1, bounds ±3.2, step 0.5.

## 5. Not good candidates for a base DE

- **Buddhabrot / Nebulabrot.** Density accumulation, not a surface; no
  distance field.
- **Lyapunov fractals.** A 2D parameter-space classification; no natural DE.
- **Fractal flames.** IFS with a logarithmic density/colour mapping; a
  renderer feature, not an SDF.
- **Arbitrary 4D projections.** Without a derivative bound, marching is
  unreliable.
- **Negative or fractional Mandelbulb powers.** Negative powers are singular
  at the origin; fractional powers need a branch convention and are not worth
  the validation surface.
- **Ridged multifractal noise as a base solid.** It is a displacement/height
  field, not an SDF; it belongs with materials or a terrain item.

## 6. Parameter budget and the `OslSdf` contract

The record has grown twice:

- **112 bytes** originally (programs 0–5).
- **144 bytes** when `params3`/`meta2` were added for programs 11–12.
- **400 bytes** when the Phase G warp stack added `float4 warp[16]`
  (2026-12-07).

```
float4 bounds_min;    // xyz
float4 bounds_max;    // xyz
float4 center_scale;  // xyz centre, w scale
float4 params;        // x power, y bailout, z epsilon, w max_distance
float4 params2;       // x fold scale, y min radius, z fixed radius, w step scale
float4 julia_c;       // quaternion constant / Kleinian+Apollonian offset /
                      // Koch half-thickness x / Mandelbox axis-angle
int4   meta;          // x iterations, y max_steps, z material, w program
float4 params3;       // x inversion radius, y similarity scale, z min radius,
                      // w box limit
int4   meta2;         // x variant, y Mandelbox rotation on, z warp count
float4 warp[16];      // kind, axis code, amount, amount2
```

Options, in order of preference:

1. **Use the free slots first.** `params2.w` is now the per-item `step_scale`
   (default 0.9, range 0.1–1.0; landed 2026-12-05). It is a safety feature for
   every estimated DE and needed no layout bump: the CPU and Metal marches
   clamp it, the plan reads `stepScale`, and Operandi exposes it as a row and
   channel.
   `julia_c` is unused by the Mandelbulb, Menger and Mandelbox programs; it can
   carry a 4-vector offset or rotation for a first new family.
2. **One deliberate bump for the next families.** Add `float4 params3` and
   `int4 meta2` (32 bytes, total 144). Suggested packing:
   - `params3.x`: inversion radius / sphere radius
   - `params3.y`: fold limit / slab half-thickness
   - `params3.z`: slice / extra offset
   - `params3.w`: reserved or a second scale
   - `meta2.x`: variant / kind enum
   - `meta2.y`: polyhedron / fold mode enum
   - `meta2.z`, `meta2.w`: reserved
   Then bump `kSdfBytes` 112 → 144 and `kContractVersion` 20 → 21 in the same
   change, mirror `GOslSdf` in `device.mm`, update `entries.json`, regenerate
   the manifest and keep `shader_contract_smoke` green. One bump for all
   families is cheaper than three.
   **Landed 2026-12-05/07, with one departure:** `params3`/`meta2` went in
   exactly as above (144 bytes), and the Koch prism then used the free
   `julia_c[0]` slot for its half-thickness instead of `params3.y`, so the
   record only grew again for Phase G's warp stack (400 bytes).
3. **Do not overload `meta.z`.** That is the material index; using it for a
   kind would break shading.

`PlanSdf` gets the same fields, with defaults that keep old `.mrx` files
working. `render.cpp` validates every field the selected program uses and
names the item and row in the error, as programs 2–4 already do.

## 7. Operandi surface

For every program that lands:

- `SdfProgram` variant, number, label and serde name.
- `SdfItem` fields with serde defaults; `for_program` sets the program's
  defaults; `validate` checks only the rows the program uses.
- `SdfRow` entries, row table, `SdfEdit` variant, `row()`, `label()`.
- `operandi.sdf/*` channels for continuous rows. Discrete rows are exposed
  through commands/UI: `variant` stays structural, while `polyhedron` is an
  `Int` channel (0..3) because the polyhedral KIFS's solid is a plain enum
  with a stable order.
- `AddItemKind` entry and key (`sdf.kleinian`, `sdf.apollonian`,
  `sdf.sierpinski`, `sdf.polyhedral`, `sdf.bicomplex`, `sdf.planar`,
  `sdf.koch`), label, icon fallback, SDF folder entry and `TOOL_PHRASES`.
- Properties rows in `sdf_ui.rs`, with ranges and tooltips; `changed_edits`
  for each new row.
- `RenderSdf` fields in `operandi-cycles`, per-program validation, and the
  packet channels in `operandi-tetopath`.
- Preview capability text and the item-list icon.
- Tests: add/undo/save/reopen, unused-row refusal, out-of-range errors,
  channel get/set, packet emission.

Old builds must refuse a scene with a new program: serde's unknown enum
variant already does that. A scene with only new rows on an old program should
still load because the fields are serde-defaulted; do not add a scene version
bump unless the field semantics make the old value wrong.

## 8. Suggested order

**Wave 1 — no new family**

1. `step_scale` in `params2.w`, clamped and mirrored in Metal. **Done
   2026-12-05:** tetopath `PlanSdf.step_scale`, the CPU/Metal marches, plan
   validation, the Operandi row/channel/`RenderSdf`/packet and tests. This
   makes every estimated DE safer before new families arrive.
2. The 144-byte `OslSdf` bump (`params3`, `meta2`), so a program can carry a
   variant/kind and a few extra numbers without overloading `params2.w`.
   **Done 2026-12-05**, when Kleinian took `params3.x/.y` and `meta2`.
3. Quaternion `variant` row (Standard, Conjugate, Burning Ship, Celtic) on
   programs 2 and 4. **Done 2026-12-06:** `meta2.x` carries Standard,
   Conjugate, Abs and Celtic; the non-standard steps cap the march at 0.75.
   The triplex variants stay their own programs 6–9 and the bicomplex square
   stays program 10.
4. Mandelbox `box_limit` and an optional per-iteration rotation (using
   `julia_c`). **Done 2026-12-06:** `params3.w` is the box limit and
   `julia_c.xyz`/`.w` the rotation axis/angle, with `meta2.y` as the explicit
   on switch so an unset axis stays inert.

**Wave 2 — the first new families**

4. Kleinian (next free program number, 11). Conformal, one inversion, high
   visual payoff. **Done 2026-12-05:** program 11 with the 144-byte
   `OslSdf` (`params3`/`meta2`), CPU and Metal DEs, the Operandi
   item/rows/channels/`RenderSdf`/packet and tests.
5. Apollonian (12), reusing the Kleinian loop with the tetrahedral fold and a
   different offset. **Done 2026-12-07:** program 12 with the shared
   inversion fields, CPU and Metal DEs, the Operandi item/rows/channels/
   `RenderSdf`/packet and tests.
6. Sierpinski tetrahedron — **done** as program 5 (2026-12-03): the
   tetrahedral-mirror fold, no new fields, CPU and Metal.

**Wave 3 — breadth**

7. Polyhedral KIFS (14: tetra, octa, dodeca, icosa modes). **Done
   2026-12-07:** program 14 with the solid row, CPU and Metal DEs, the
   Operandi item/rows/channels/`RenderSdf`/packet and tests.
8. Bicomplex Mandelbrot/Julia — the Mandelbrot slice is **done** as program
   10 (2026-12-04), its Julia form as program 16 (2026-12-07).
9. Menger fold-limit / Jerusalem cube (a row, not a new program). The **fold
   offset row landed** 2026-12-07 (program 1, 1.6–2.4); the Jerusalem cube
   stays open. Program 15 went to the true Koch surface below.

**Wave 4 — optional**

10. Planar escape-time relief (Mandelbrot, Burning Ship, …) — **done** as
    program 18 (2026-12-07); the 2D Julia form is left for later.
11. Koch prism — **done** as program 13 (2026-12-07).
12. Gyroid / Schwarz P/D as a separate periodic-surface program — **done** as
    program 17 (2026-12-07).
13. True 3D Koch surface — **done** as program 15 (2026-12-07).

If only three are wanted: **Kleinian, Sierpinski tetrahedron, and the quaternion
variants**.

## 9. Acceptance criteria template

Copy this for each program and fill the blanks:

- [ ] Renderer: CPU DE and Metal DE produce the same value within tolerance on
      a fixed point table (at least 16 points inside and outside the bounds).
- [ ] Renderer: a ray from outside hits the shape, a ray away from it misses,
      the normal is unit length and faces the camera, and a shadow ray toward
      the shape is blocked.
- [ ] Renderer: parameters at their minimum, maximum and a midpoint all
      validate; the invalid corners (zero radius, scale below 1 where required,
      non-finite offset, too many iterations) produce a named error, not a NaN.
- [ ] Renderer: a CPU image renders without holes at step factor 0.9; a second
      image at 0.5 differs only by noise, not by missing surface.
- [ ] Operandi: Add Item creates the program with its defaults; Properties
      shows only its rows; unused rows are refused by `SdfEdit`.
- [ ] Operandi: undo/redo and save/reopen preserve every row; an old build
      refuses a scene with the new program.
- [ ] Operandi: channels get/set the continuous rows; discrete rows are not
      exposed as keyable channels.
- [ ] Packet: `RenderSdf` carries every row; `operandi-tetopath` emits the
      channels tetopath reads; a round-trip test covers the program.
- [ ] Speed: a preview frame stays within the SDF budget (the existing 200 ms
      scene check); note the DE cost per march step in the status entry.
- [ ] Docs: defaults, ranges, the mathematical convention (especially for
      ambiguous 3D embeddings) and any approximation are written down.

## 10. Open questions

- **Step factor.** Should `step_scale` be a per-item row or a global render
  setting? Per-item is safer for mixed scenes; global is simpler. The
  catalogue recommends per-item with a default of 0.9. **Decided per-item
  (2026-12-05):** a Step Scale row and the `stepScale` channel on every SDF
  item, carried in `params2.w`.
- **Program vs variant.** Do users want “Tricorn” as an Add Item entry, or is
  a Variant row on Julia/Quaternion enough? The variant is cheaper; entries
  are more discoverable. Start with variants.
- **Discrete channels.** The channel system is numeric today. Variant and
  polyhedron rows are structural; keep them out of animation until an integer
  channel exists.
- **Bounds.** Should each program ship fixed default bounds, or derive them
  from the parameters? Fixed defaults plus a “fit to shape” button is simpler;
  a wrong bound is a visible miss, not a silent wrong shape.
- **True 3D Koch.** Decided 2026-12-07: the prism was enough for the M2 exit,
  but the genuine surface was also wanted and landed as program 15 (the
  tetrahedral half-scale IFS shell described in §2.7).
- **Apollonian convention.** Which published construction is the reference?
  Pick one, record it here, and test against it; do not average several
  community variants. **Decided (2026-12-07):** the tetrahedral construction
  in §2.2 (three mirror swaps, then the Kleinian inversion and similarity),
  named “Apollonian gasket (tetrahedral)” and landed as program 12.
