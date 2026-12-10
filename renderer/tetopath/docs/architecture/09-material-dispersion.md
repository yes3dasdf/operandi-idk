# 09 — Material dispersion (Phase B1b)

**Status:** implemented 2026-10-27 (channels, wavelength-band transport,
CPU/GPU parity gates).
**Sources (read-only spec):** `the external observation archive (05-subsurface-transparency-)
dispersion.md` §3–§4 (dispersion modes and the spectral substrate),
`08-materials-transmission.md` (the B1a transport this extends),
`../design/04-materials.md` (honesty contract), our `src/core/render.cpp`
and `src/gpu/kernels.metal`.

This page gates dispersion on top of the B1a glass lobe. The observed shape
is a **mode enum + one primary coefficient whose meaning switches with the
mode + a scale** (`05-…md` §3); tetopath adopts that shape with its own math and
its own wavelength policy. Chromatic aberration stays a post effect
(ray-level vs post-level, per `../architecture/04-post-lens.md` §2).

## 1. Channels

Added to `Material` (all inline-only, like the B1a channels; links fail the
plan):

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `dispersionMode` | string | `Off` | `Off`, `Abbe`, or `Cauchy` (case-insensitive) |
| `dispersion` | float | `0` | the coefficient; meaning switches with the mode (below) |
| `dispersionScale` | float | `1` | multiplier on the IOR deviation; clamped `[0, 10]` |

Mode semantics (the observed "how the IOR and dispersion coefficient inputs
are interpreted", made concrete):

- **`Abbe`**: `ior` is n_d at the d-line (587.56 nm); `dispersion` is the
  Abbe number V, clamped `[1, 1000]`. tetopath converts (n_d, V) to a Cauchy
  pair once at plan time (§2), so the transport only ever evaluates one
  formula.
- **`Cauchy`**: `ior` stays n_d (the channel meaning does not change);
  `dispersion` is the Cauchy B factor in nm², clamped `[0, 100000]`. A is
  derived from n_d. This drops the reference's separate B input — recorded
  as an tetopath simplification: one coefficient input, meaning per mode, A
  always derived so n(λ_d) = n_d exactly.

`Off` (the default) leaves the B1a behavior bit-for-bit unchanged.

## 2. Math (one formula set, mirrored exactly)

Standard Fraunhofer anchors (public constants): λ_d = 587.56 nm,
λ_F = 486.13 nm, λ_C = 656.27 nm.

```text
Abbe → Cauchy:  B = (n_d − 1) / (V · (1/λ_F² − 1/λ_C²))
                A = n_d − B/λ_d²
Cauchy:         B = dispersion;  A = n_d − B/λ_d²
n(λ)            = A + B/λ²                       (λ in nm)
n_used(λ)       = n_d + dispersionScale · (n(λ) − n_d)
```

Verification (plan-time, documented here): for n_d = 1.5, V = 60 the fit
gives n(λ_F) = 1.505825, n(λ_d) = 1.500000, n(λ_C) = 1.497492, and
n_F − n_C = (n_d − 1)/V exactly by construction.

## 3. Wavelength policy (tetopath's own)

The transport is RGB; dispersion needs to know *which wavelength* a given
refraction carried. tetopath uses **8 fixed wavelength bands** uniformly
covering 380–720 nm; band centers are `380 + (j + 0.5) · 42.5` nm
(401.25 … 698.75 nm).

Each band carries a fixed RGB gain (tetopath's own approximate visible-spectrum
ramp, normalized per channel so the mean across all 8 bands is exactly
white — white light stays white on average, and per-sample tints average
into fringes):

| band | λ (nm) | gain (r, g, b) |
|---|---|---|
| 0 | 401.25 | 1.12821, 0.00000, 2.00000 |
| 1 | 443.75 | 0.30769, 0.37500, 2.23529 |
| 2 | 486.25 | 0.10256, 1.12500, 2.00000 |
| 3 | 528.75 | 0.10256, 2.00000, 1.05882 |
| 4 | 571.25 | 0.92308, 2.12500, 0.23529 |
| 5 | 613.75 | 1.84615, 1.50000, 0.11765 |
| 6 | 656.25 | 1.94872, 0.62500, 0.11765 |
| 7 | 698.75 | 1.64103, 0.25000, 0.23529 |

Transport rules (extending `08-materials-transmission.md` §3.2):

1. **Entering** a dispersive medium through the glass lobe: one extra RNG
   draw selects the band (`j = floor(u · 8)`), drawn *after* the
   weight draw and *before* the Fresnel draw; the Fresnel F0 and the
   refraction both use `n_used(λ_j)`. The refracted ray's throughput is
   multiplied by the band gain. Reflected rays do not draw a band and are
   not tinted (reflection is not dispersed).
2. **Inside**, the band rides with the medium state (`inside_band`, −1 when
   the medium is not dispersive): exit Fresnel, TIR, and the exit refraction
   all use the entry band's `n_used`. The Beer tint stays RGB and
   wavelength-independent (recorded simplification: absorption is not
   spectral in this slice).
3. **Non-dispersive materials** never draw the band draw, so every
   pre-B1b path keeps its exact draw sequence.

The band index is per-sample path state alongside the B1a `inside` index;
both backends mirror the state machine exactly.

## 4. Buffers

`GMaterial`/MSL `Material` gains one `float4` (layout assert 96 bytes as of
B1b; B2b later reuses `dispersion.w` for sheen roughness and grows the struct
to 128 bytes, see `docs/architecture/11-sheen-coat.md`):

```text
dispersion = x Cauchy A, y Cauchy B (nm²), z dispersionScale, w pad
```

The band table is a compile-time constant array in both backends. No new
bindings; `Frame` unchanged.

## 5. Gates

| Gate | Extension |
|---|---|
| `material_smoke` | mode parsing (unknown mode fails loudly), clamps, A/B derivation spot-check against §2's numbers, dedupe, and `dispersionMode = Off` legacy bit-identity |
| `gpu_parity` | new `glass-dispersion` case (Abbe mode, V = 30, scale 1) judged by the standard mean/outlier contract — the band draw shifts both the direction and the tint, so float-vs-double rounding flips behave like silhouettes; plus an On-vs-Off delta check proving dispersion visibly changes the render on both backends |

`roundtrip_smoke` covers the new channels generically; no post, sampling, or
knob changes.

## 6. What this slice deliberately does not adopt

Spectral rendering (the §4 substrate), per-pin spectral textures, spectral
absorption (Beer stays RGB), the reference's separate Cauchy B input, thin
walls, nested dielectrics, SSS. The 8-band policy is tetopath's own and closed;
revisiting band count is a visible, gated change, not a silent edit.

## Open questions

- Is 8 bands enough for visible fringes at typical scales, or does the
  banding show as posterized fringes? Decide from a render, not a guess —
  the band count is one constant and the gate tolerance is the contract.
- Should `dispersionScale` allow negative values (anomalous dispersion)?
  Clamped to `[0, 10]` for now; revisit only with a scene that needs it.
- The Fresnel F0 at a dispersive boundary uses the band's n (not n_d) —
  physically consistent, but it makes reflection probability
  wavelength-dependent too, which slightly biases the reflect/refract split
  per band. Accepted for this slice; revisit if energy error is measurable.
