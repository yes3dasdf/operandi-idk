# 06 — Camera and sampling geometry

**Status:** design only. Targets: primary-ray construction, thin-lens DOF,
pixel jitter, future area/cosine samplers.
**Claim:** a camera is a linear map plus one normalization; every sampling
distribution has exact moments. Both can be tested with statistics, not images.

## 1. Camera basis

The CPU and GPU build the basis the same way:

```
fwd   = normalize(target - position)
right = normalize(cross(fwd, world_up))
up    = cross(right, fwd)
```

with `half_h = tan(fov_vertical / 2)` and `aspect = W/H`. The primary direction
for NDC `(px, py)` is

```
d = normalize(fwd + right * (half_h * px) + up * (half_h * py))
```

where

```
px = ((x + jx) / W * 2 - 1) * aspect
py = 1 - (y + jy) / H * 2
```

and `jx, jy` are the pixel jitter in `[0,1)`.

### Invariants

1. **Orthonormal basis:** `|fwd|=|right|=|up|=1`, all pairwise dots zero.
2. **Handedness:** `up × right = fwd` (derive from the definitions; do not
   assume the opposite).
3. **Center ray:** for odd `W,H`, `x=(W-1)/2`, `y=(H-1)/2`, `jx=jy=0.5` gives
   `d = fwd` exactly.
4. **Edges:** `x=0, jx=0` gives `px=-aspect`; `x=W-1, jx=1` gives
   `px=+aspect`; `y=0, jy=0` gives `py=+1`; `y=H-1, jy=1` gives `py=-1`.
   Pixel indices are `0..W-1`, so `x=W` is out of range and must not be used
   as an edge case.
5. **Vertical FOV:** a ray at `px=0`, `py=1` makes angle `fov/2` with `fwd`,
   because the vertical half-extent is already `half_h = tan(fov/2)`. Using
   `py=tan(fov/2)` instead would give `atan(tan²(fov/2))`, which is not the
   FOV.
6. **Horizontal FOV:** `fov_h = 2 atan(aspect * tan(fov_v/2))`. Test that a
   ray at `px=aspect`, `py=0` has that angle.
7. **Resolution independence:** changing `W,H` at fixed aspect does not change
   the direction of a normalized pixel coordinate; changing aspect changes only
   the horizontal angle.

### Round-trip

Given a unit direction `d` from the camera, recover

```
px = (d·right) / (half_h * (d·fwd))
py = (d·up)    / (half_h * (d·fwd))
```

and compare to the authored NDC. This catches a swapped `right`/`up`, a
missing aspect, or a sign flip in `py`.

### Degenerate look-at

If `fwd` is parallel to `world_up`, `cross(fwd, world_up)` is zero and the basis
is undefined. The current code does not reject this: `Vec3::normalize()` returns
the zero vector for a zero input, so `right = up = 0` and every primary ray
becomes `fwd`. When `position == target`, `fwd` is zero too, so the primary
direction is zero rather than a unit vector. The test should pin that observed
behavior (or the plan-level rejection if one is added), not expect a NaN.

## 2. Pixel jitter

The box-filter sample is `(x+jx, y+jy)`. For `j ~ U[0,1)`:

```
E[j] = 1/2
Var[j] = 1/12
```

Test 1,000,000 samples (or 100,000 with a loose bound):

- all samples in `[0,1)`;
- mean within `4σ/√N` of `0.5`;
- variance within 5% of `1/12`;
- a chi-square test over 16 bins is not wildly rejected (optional, fixed seed);
- the two dimensions are not correlated (sample covariance near zero).

If stratification is introduced later, replace the variance test with a
**strata occupancy** test: every stratum is hit exactly once per `N` samples,
and the sample mean is still `1/2`. For a low-discrepancy sequence, test its
star-discrepancy bound instead; "exactly once per `N`" is a stratified-sampler
property, not a general QMC property.

## 3. Thin lens and depth of field

For `fstop > 0`:

```
focal_pt = cam_pos + d * (focus_dist / (d·fwd))
R        = focal_len_mm / (2 * fstop) / 1000     // aperture radius, meters
lens_pt  = cam_pos + right * (r cosθ) + up * (r sinθ)
ray      = normalize(focal_pt - lens_pt)
```

This is a thin lens at the camera plane, focused on the plane perpendicular to
`fwd` at distance `focus_dist`.

### Exact focus test

For a fixed primary direction `d`, every aperture sample must produce a ray
that passes through the same point
`focal_pt = cam_pos + d * (focus_dist / (d·fwd))`. Let
`s = |focal_pt - lens_pt|` and `ray_dir` be unit length; test

```
|lens_pt + s * ray_dir - focal_pt| < 1e-9
```

for many `(r, θ)`. The parameter `s` differs per lens point; only the point is
shared. This is exact and catches a wrong focus plane or a missing
normalization.

### Circle of confusion (object space)

Take a plane `z = z0` in camera space. Relative to the chief ray, a ray from
lens point `r` through the focal point at `f` intersects that plane at

```
x(z0) = r * (f - z0) / f
```

so the blur radius at that plane is `R |f-z0| / f` (object-space CoC). At
`z0=f` the spread is zero; at `z0=0` (lens plane) it is `R`; at `z0=2f` it is
again `R`, and it grows without bound as `z0` moves farther from the focus
plane on either side. Test with the sampled rays and a fixed primary direction.

Do **not** confuse this with an image-plane formula. In image space the blur
diameter at image distance `v` is `A |v - v_f| / v`, where `v_f` is the image
distance of the focus plane; for focus at infinity this reduces to
`A |v - f| / v`. Do not plug the object distance `z0` into that expression.
The test should name which plane and which distance it uses.

### Aperture sampling — a known gap

The current code samples the radius as `r = R * u`, i.e. **uniform in radius**.
A physically uniform disk sample is `r = R * sqrt(u)`, which is uniform in
area. The moments differ:

| Moment | `r = R u` (current) | `r = R √u` (area-uniform) |
|---|---:|---:|
| `E[r]` | `R/2` | `2R/3` |
| `E[r²]` | `R²/3` | `R²/2` |
| `E[x²] = E[y²]` | `R²/6` | `R²/4` |

This is exactly the kind of thing a math test should expose. The test should:

1. assert the **current** moments (so the suite is green today);
2. mark the area-uniform moments as the target;
3. fail with a clear “bias: radial sampling” message if a future change to
   `sqrt(u)` is made without updating the test;
4. record the energy/DOF consequence in `22-pre-denoise-quality.md` (radial
   sampling concentrates samples at the center and changes the bokeh).

## 4. Area-light triangle sampling (future)

For a triangle with corners `v0,v1,v2`, a uniform sample is

```
r1, r2 ~ U[0,1)
u = 1 - sqrt(r1)
v = r2 * sqrt(r1)
bary = (1-u-v, u, v)
P = bary · (v0,v1,v2)
```

The barycentrics are uniform on the simplex, so

```
E[u] = E[v] = 1/3
Var[u] = Var[v] = 1/18
Cov[u,v] = -1/36
E[P] = (v0+v1+v2)/3
```

Test 100,000 samples against those moments and assert every point is inside the
triangle (`u>=0`, `v>=0`, `u+v<=1`). If a different parameterization is used,
derive its moments before testing; do not copy the formulas blindly.

A second test checks the Jacobian: the sampled density is uniform, so the
fraction of samples in any sub-triangle converges to its area ratio. Use a
dense deterministic grid in `(r1, r2)` and map it through the sampler; a grid in
the output barycentrics would test the triangle, not the sampling map. Assert
the area ratio within the grid's `O(1/N_grid)` resolution, not bit-exactly.

## 5. Cosine-weighted hemisphere (future)

The physically correct diffuse bounce samples `ω` with pdf

```
p(ω) = cosθ / π
```

and the moments

```
E[z] = 2/3
E[z²] = 1/2
E[x²] = E[y²] = 1/4
```

Current bounce sampling is a perturbed-normal direction, not a cosine
hemisphere. When the sampler lands, this test should be part of the same slice:
the estimator is correct only if the pdf and the sampling agree. A test that
only checks “z > 0” is not enough.

## 6. Solid angle of a triangle (future, area lights)

For vectors `a,b,c` from the shading point to the triangle corners:

```
Ω = 2 atan2( |a·(b×c)|,
             |a||b||c| + (a·b)|c| + (b·c)|a| + (c·a)|b| )
```

Test:

- a small triangle far away approaches `area * cosθ / r²` (differential limit);
- a triangle containing the projection of the point (denominator sign) handles
  the `atan2` branch without wrapping to `2π`;
- a closed cube around the point has total absolute solid angle `4π` when
  summed over faces (use `|Ω|`; signed face solid angles cancel to zero);
- a disk/sphere limit: `Ω_sphere = 2π(1 - sqrt(1 - r²/d²))` for a sphere of
  radius `r` at distance `d` (with `d > r`), and the triangle mesh approaches
  it as resolution increases.

These are the formulas a future light sampler needs; they are also genuinely
fun to test.

## 7. Promotion

`tests/geometry_smoke.cpp` sections:

```
camera_basis()      // orthonormal, handedness, center ray
camera_ndc()        // edges, FOV, round-trip, aspect
camera_degenerate() // parallel up, zero target
jitter_moments()    // mean, variance, correlation
lens_focus()        // all rays hit focal point
lens_coc()          // object-space spread formula
lens_disk()         // current vs area-uniform moments (marked gap)
tri_sample()        // future: moments + containment
cosine_hemi()       // future: pdf moments
solid_angle()       // future: triangle/sphere formulas
```

Print `camera: basis=ok ndc=ok lens=ok jitter=ok`.

## Pitfalls

- Using `world_up = (0,1,0)` with a vertical look direction; the basis
  degenerates.
- Mixing vertical and horizontal FOV; only one is stored, the other is derived
  through `aspect`.
- Forgetting that `py` is flipped (image row 0 is the top).
- Sampling the lens disk uniformly in radius and calling it uniform in area.
- Comparing object-space and image-plane CoC formulas as if they were the same.
- Testing a sampler's mean but not its variance/covariance; a biased sampler
  can have the right mean.
- Using `atan2` without checking the branch for a triangle whose solid angle
  crosses `π`.
