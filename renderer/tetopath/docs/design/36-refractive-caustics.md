# 36 — Refractive caustics (OV3.5)

**Status:** landed (v1) 2026-10-30, completed by OV3.5b 2026-11-02 and
OV3.5c 2026-11-02. The production caustic photon map is in
`src/core/render.cpp`, `src/gpu/kernels.metal`, `src/gpu/device.mm`, the CLI,
and the app. The v1 scope, the OV3.5b additions, and the per-batch map lifetime
are recorded in §0 before the original contract, which stays as the design
record.
**Sources:** `docs/architecture/08-materials-transmission.md` (the B1a glass
transport), `docs/architecture/09-material-dispersion.md` (8-band policy,
Cauchy/Abbe derivation), `docs/design/34-overhaul-phase-plan.md` §4 OV3.5 and
§4.0b (OV3 light table, NEE/MIS), `include/tetopath/light_table.h`,
`src/core/render.cpp`, `src/gpu/kernels.metal`, `bench/FINDINGS.md`
(the caustic-gap note), `bench/RECOMMENDATIONS.md` §285.

**Decision:** add a **caustic photon map (CPM)** as a second, camera-independent
transport that runs beside the beauty pass: trace photons from the OV3 light
table through the existing glass/Fresnel/Abbe state machine, deposit only on
Lambert receivers reached through at least one specular event, and gather at
diffuse vertices in both backends. The beauty pass explicitly gives up the
vanishing-density specular-to-light paths the map replaces, so the two
estimators partition transport instead of adding. Dispersion reuses the closed
8-band policy; there is no new spectral substrate.

OV3.5 is a **correctness feature, not a speedup**. It adds dispatches, so it is
opt-in and its cost is reported. Doc 34 §8's "no stage without an interleaved
win" applies to optimization stages; here the stage supplies a signal the fused
loop cannot represent, and the phase is judged by converged variance and
energy, not by ms.

## 0. Landed v1 scope (2026-10-30)

The implementation was first committed in `0c6a05a` (2026-10-29) and is verified
here against the gates that apply to v1. It is opt-in (`caustics = 0` by
default), so the golden software hashes did not move.

**Implemented.**

- CPU oracle: `CausticMap` / `build_caustic_map` / `caustic_gather` in
  `src/core/render.cpp`, with the same per-photon seed derivation as the GPU.
- Metal: `trace_caustic_photons` (64×1) in `src/gpu/kernels.metal`, bindings
  18–21 on the transport and 0–16 on the trace entry.
- Emission from the OV3 light table plus the legacy sun: directional, area,
  emissive-triangle, spot, and point. Flux uses the table weight and the
  selection probability; area/emissive photons are cosine-emitted, so the
  cosine and `1/π` cancel.
- Propagation reuses the camera path's Fresnel, TIR, Beer, 8-band Abbe, and
  medium state; deposits require at least one delta event and a Lambert
  receiver. The horizontal hash grid and radius gather are shared in spirit
  and checked by a CPU/Metal parity case.
- De-duplication: `after_diffuse` / `delta_since_diffuse` suppress the emitter
  gather the map owns, while a directly visible mirror or glass path
  (`camera -> delta -> light`, `after_diffuse == false`) stays. The environment
  gather stays live in v1 because the map does not yet emit sky photons
  (OV3.5b).
- Knobs and surfaces: `--caustics`, `--caustic-photons`, `--caustic-radius`,
  `--caustic-bounces`; `RenderOptions`, `SupervisorConfig`, the app checkbox,
  the three numeric fields, and the live stats line.
- Stats: `caustics` (`off` / `on` / `disabled: <reason>`), requested photons,
  deposits, build ms, grid buckets, and `caustic_reused`.

**Verified (HEAD 267df43, 2026-10-30).**

| Gate | Result |
|---|---|
| `gpu_parity` | PASS, 908 checks. Caustic existence `off=0.244207 on=0.490109` (ratio `2.007`); CPU/Metal parity at 4096 photons mean `0.000001`, max `0.0032`; no-glass and no-receiver cases bit-identical with zero deposits; Abbe delta `-0.11041` → `-0.13417`; software determinism exact. |
| `golden_smoke` | PASS, 3 cases; default-off hashes unchanged. |
| `cli_smoke` | PASS, including the caustic range/exit-2 cases. |
| `shader_contract_smoke` | PASS, 412 checks. |
| `shader_load_smoke` | PASS, 42 checks / 4 PSOs. |
| Bench | `bench/tetopath_results/2026-10-29-ov35/` (1M photons, 320×180, 2 spp): off `0.79–1.14 ms`, on `2.76–3.09 ms` median, `111668` deposits, `2.64–2.88 ms` map build. No speedup claim. |

**v1 deviations (closed by OV3.5b where noted).**

1. **Environment photons were deferred in v1** (closed by OV3.5b). V1 emitted
   from analytic and emissive table entries plus the legacy sun; it did not
   emit from the sky/HDRI, so the environment gather stayed live and there were
   no sky-driven caustics. §0.1 adds environment emission at a fixed budget
   share and suppresses the gather only when the map actually emitted those
   photons.
2. **One map per render generation, not per progressive batch** (closed by
   OV3.5c). V1 rebuilt the map before the camera pass and reused it for every
   batch in that render; `caustic_reused` was false. The map is now rebuilt per
   batch with a batch-derived seed, as §7.2 specifies; `caustic_reused` remains
   false because nothing is cached across renders.
3. **`CausticParams` is the packed 32 B form** (`v0` = radius, bucket count,
   photon count, max bounces; `v1` = scene centre, directional margin). The
   seed is derived from the batch's first global sample index
   (`Frame.sample_offset + pass_index * spp_per_pass`), so the separate `seed`,
   `env_fraction`, and `flags` lanes in the design sketch are not present.
   `Photon` is the compact 32 B record (position + flux); the incoming
   direction was dropped because neither gather reads it.
4. **Receivers stay Lambert-only**, as designed: glossy/coat/sheen/rough
   Oren-Nayar receivers keep the path estimator and report no caustic gather.
   Fixed radius, no SPPM, no exact Fresnel, no spectral absorption.
5. **Energy and direct-only de-dup gates were deferred with environment
   photons** (closed by OV3.5b). The v1 gates above prove existence, parity,
   de-dup on the no-glass control, miss/terminate, dispersion, and determinism.
   §0.1 adds the white-furnace energy gate, the Metal-side energy parity, and
   the direct-only de-dup case.

---

## 0.1 Landed OV3.5b (2026-11-02)

**Goal:** let the map emit the environment/sky transport it suppresses, and
gate the energy split instead of assuming it.

**Implemented.**

- Environment emission in both backends (`build_caustic_map` and
  `trace_caustic_photons`): a uniform sky/HDRI direction, a parallel beam
  starting on the scene-bounds square, and `flux = L_e(ω) · 4π · area / N_env`.
  The beam keeps the irradiance `π L_e` at every receiver; a radial ray from the
  bounds sphere would be a point source and could not replace the uniform
  environment.
- Fixed budget split (design §4.1): `N_env = 0.25 · N` when the environment and
  the table both emit, `N_env = N` when the environment is the only emitter,
  and `N_env = 0` otherwise. `N_env + N_table` is exactly the requested count,
  so each flux denominator is exact.
- Environment-gather suppression is keyed on the map actually having emitted
  environment photons (`caustic_map_has_environment`), not on the plan having a
  sky. A black/absent sky keeps its path-estimated environment transport.
- `RenderStats.caustic_environment_photons` is reported on CPU and Metal and is
  printed by the CLI/app stats line.

**Verified (2026-11-02, `gpu_parity` 945 checks).**

| Gate | Result |
|---|---|
| White furnace | CPU off mean `0.50063`, on `0.50390`; floor off `0.50257`, on `0.50609`. The map replaces the suppressed environment transport instead of adding to it. |
| Furnace CPU/Metal | mean `0.000006`, max `0.0379`; both spend the whole budget on the sky and deposit > 0. |
| Direct-only de-dup | black sky: 0 environment photons, requested budget kept, no pixel loses light (`min diff = 0`, `neg = 0`), sky rows unchanged, caustic mean gain `+0.078485`. |
| Existing v1 gates | existence ratio `2.128` at 65536 photons, CPU/Metal parity mean `0.000001`, no-glass/no-receiver bit-identical, Abbe dispersion, software determinism. |
| Golden policy | default is still off; default-off goldens unchanged. |

**Radius sweep:** `bench/tetopath_results/2026-11-02-ov35b/` (CPU oracle,
96×72, 64 spp, 1M photons, radii `0.001/0.002/0.004/0.008` against a 4M-photon
reference). Relative band RMSE falls `0.2277 → 0.1193` as the radius widens,
while the band-mean bias stays within ±0.3%. The default remains `0.004`: the
band mean does not expose the hotspot blur that a wider radius trades for the
noise reduction.

**Not claimed:** a GPU variance measurement of the sweep, SPPM/radius
reduction, HDRI importance sampling (uniform sphere only), or a default change.

---

## 0.2 Landed OV3.5c (2026-11-02)

**Goal:** close the v1 lifetime deviation and shrink the hot photon record.
Trace a fresh photon map for every progressive batch instead of freezing the
map's bias for the whole render, and store only the fields the gather reads.

**Implemented.**

- Metal `gpu_render` now encodes the map build before each transport batch
  (separate command buffer, same in-order queue) instead of building once
  before the batch loop. Shared map buffers are reused; queue ordering makes
  each map write visible to its gather and ordered after the previous batch's
  reads, without a host wait.
- `trace_caustic_photons` seeds from the batch's first global sample index,
  `Frame.sample_offset + pass_index * spp_per_pass`. Pass 0 therefore keeps the
  old seed, so the CPU oracle (one batch, pass 0) remains the parity reference.
- The per-batch clear is a blit fill of `heads` and the deposit counter in the
  map command buffer.
- Stats: `caustic_build_ms` is the last completed batch's map GPU time (from
  `GPUStartTime`/`GPUEndTime`, `0` when unavailable); `caustic_deposited` is
  the last batch's shared counter. `caustic_reused` stays false.
- Compact record: `Photon` drops the unused incoming-direction lane, going from
  48 B to 32 B (`float4` position with band id + `float4` flux). The CPU
  mirror, `device.mm` `GPhoton`, `shader_contract.h`
  (`kCausticPhotonBytes`), `entries.json`, and the kernel assert all move
  together. The gather never read direction, so this is a pure bandwidth win.
- CPU `build_caustic_map` is unchanged: the oracle renders one batch, so one
  deterministic map is the correct reference. The source comments now say so.

**Verified (2026-11-02, `gpu_parity` 952 checks).**

| Gate | Result |
|---|---|
| Per-batch lifetime | `spp_per_pass = 4` vs `1`, same camera stream: both finite and deposit > 0, same bucket count, image mean abs diff `0.10499574` (max `14.275972`) — the fresh maps change the caustic result. |
| Compact record | manifest, header, host mirror, and kernel assert agree at 32 B; the gather reads the same position/flux fields, so output is unchanged. |
| Existing v1/OV3.5b gates | existence `2.128`, CPU/Metal parity `0.000001`, furnace/direct-only energy, no-glass/no-receiver bit identity, dispersion, determinism all unchanged. |
| Default-off | goldens bit-identical; `caustics = 0` allocates nothing and consumes no draws. |

**Not claimed:** radius reduction/SPPM, a cached map mode, Metal variance
measurement, or a default change. The research digest ranks those follow-ups:
`the external reference archive (photon-tracing-kernels)/`.

---

## 1. What is missing today

The fused path tracer samples lights with NEE and samples BSDFs with the
cosine/GGX lobes. A caustic path has the shape

```text
light -> glass* -> diffuse -> camera        (light subpath, the caustic)
camera -> diffuse -> glass* -> light        (its camera-side adjoint)
```

where `glass*` is one or more delta events (refraction, TIR, mirror). Neither
estimator has a usable density for it:

- **NEE** cannot connect a diffuse vertex to a light through glass: the shadow
  ray hits the glass and reports occlusion. The connection has zero density.
- **BSDF sampling** must guess the exact direction that refracts into the
  light. For a point/delta light that set has measure zero; for a finite area
  light its probability is vanishingly small and the estimator converges to
  "no caustic", not to a noisy caustic.
- **OV3 MIS** does not change this: balance is only defined where both
  densities are nonzero.

The result is the familiar missing-caustic image: a glass sphere over a floor
casts a hard shadow with no focused light. B1b dispersion is present on
directly visible refraction, so the rainbow appears in the glass but not in
the light it focuses. That is the gap OV3.5 closes.

An earlier experimental preview was deliberately not this slice: one analytic
sphere, one plane, one light, an additive screen-space splat, and no
de-duplication. It has since been removed from the source tree.

## 2. Options considered

| Option | Verdict | Reason |
|---|---|---|
| **Caustic photon map + diffuse final gather** | **chosen** | The only option that gives nonzero density for `light -> delta -> diffuse` with the existing scene data; works with the OV1 acceleration structure, the OV3 light table, and all geometries. |
| Bidirectional path tracing (BDPT) | rejected for this slice | Still cannot connect through a delta chain (SDS); it solves diffuse-diffuse connections the current estimator already handles. |
| Manifold exploration / path guiding | rejected for this slice | Needs curvature/derivative machinery and a guiding structure; a much larger correctness surface than OV3.5. |
| Screen-space caustic splat | rejected as production | View-dependent, no correct occlusion/reflection, cannot feed later bounces; the experimental splat was removed from the source tree. |
| SPPM (progressive radius reduction) | deferred | The right long-term shape, but it needs per-pixel radius/throughput state and a different film contract. OV3.5 uses a fixed radius and records the bias. |
| Exact Fresnel + spectral substrate | deferred | The beauty pass uses Schlick and 8 RGB bands. A caustic pass with a different Fresnel would visibly disagree with its own glass; both change together or not at all. |

## 3. Contract

### 3.1 Knobs

| Knob | Type | Default | Range | Meaning |
|---|---|---|---|---|
| `caustics` | int/bool | `0` (off) | 0/1 | enable the caustic photon map |
| `caustic_photons` | int | `1048576` | `1024 .. 8388608` | photons traced per map generation |
| `caustic_radius_scale` | float | `0.004` | `1e-5 .. 0.1` | gather radius as a fraction of the scene bounds diagonal |
| `caustic_max_bounces` | int | `8` | `1 .. 32` | photon path cap (not the camera depth) |
| `caustic_seed` | derived | scene seed | — | `seed ^ 0x9e3779b9u` mixed with the map generation; never authored per sample |

Defaults are deliberately **off**. Enabling caustics changes pixels and adds a
stage; the default flips only with a measured artifact and a recorded golden
reset (§10). The knob names are tetopath's own; no vendor naming is implied.

CLI: `--caustics`, `--caustic-photons N`, `--caustic-radius F`,
`--caustic-bounces N`. Whole-token parsing, exit 2 on a bad value, per the
OV0 CLI contract. `render`, `demo`, `materials`, and `bench` accept them; the
GUI exposes the same four knobs (off by default) and reports the photon count
and build time. `--caustics` enables the OV3.5 production photon map; the
experimental second transport and its `--photon` flag have been removed.

### 3.2 Eligibility (no silent approximations)

Caustics run only when **all** of the following hold; otherwise the render
reports `caustics: disabled (<reason>)` and leaves the beauty image unchanged:

- `direct_mode == 2` (MIS). The caustic gather is an indirect estimator and is
  not mixed into the BSDF-only / NEE-only reference modes.
- no light linking (`include`/`exclude`) and no `PlanBlocker`: both are
  CPU-only OV3 features, and a GPU photon path that cannot see them would
  disagree with the beauty shadow. This mirrors the OV3 MIS policy.
- the active backend supports the photon pipeline (Metal, or the CPU oracle).

`fakeShadows` is a direct-sun shadow policy and does not disable caustics;
photons always trace real geometry. Opacity/alpha-tested media are not modeled
until N3; a transmissive surface is the only non-opaque case in this slice.

With `caustics = 0`, the pass allocates nothing and the camera path consumes
the same RNG draws as before. The photon pass owns a separate RNG stream, so
turning caustics on changes the estimator terms but never shifts the camera
sample stream. That is what makes the off image bit-identical and the A/B
gates comparable at one seed.

### 3.3 CPU oracle

The CPU path must implement the same estimator. `gpu_parity` runs both
backends with small photon counts (4096), and
the software golden hash is the determinism source. A GPU-only feature that
cannot run on the oracle is not eligible for this phase.

## 4. Photon transport

### 4.1 Emission

The OV3 light table is the emission distribution. For each photon:

1. Select a table entry by the same float32 CDF the beauty path uses.
2. Sample the emitter geometry the way NEE does, then emit with the photon-side
   directional density:
   - analytic point/spot: the exact `PlanLight.position` (no jitter, so the
     caustic is as sharp as the direct light), direction uniform over the
     sphere or the spot cone;
   - analytic area: uniform area point, cosine-weighted normal direction;
   - emissive triangle: uniform area point, cosine-weighted normal direction,
     honouring `emissionTwoSided`;
   - environment: a fixed fraction (`0.25` when the environment emits, the
     whole budget when it is the only emitter) samples a direction uniformly
     over the sphere, starting on the scene-bounds sphere, with
     `flux = L_e(ω) · 4π / N_env`, matching the OV3 environment density. The
     remaining `N_table = N - N_env` photons keep the table distribution, so
     `N_table + N_env` is exactly the requested count. OV3.5b.

   NEE samples an area emitter uniformly by area and converts to solid angle
   at the receiver; the photon pass samples the same emitter but emits
   cosine-weighted, which is the radiance × cosine form. The two densities are
   different on purpose; the flux convention below makes the irradiance agree.
3. The photon's flux is the table sampling weight divided by the photon count
   allotted to the table and the selection probability:

```text
Phi_p   = power(entry) / (N_table · p_select)   // analytic area/delta, emissive
Phi_env = L_e(omega) · 4π / N_env                // environment
```

`N_table + N_env` is the requested `caustic_photons`.

`power()` is the OV3 sampling weight (luminance, luminance × area), not a
physical-watt claim. The direction density is implicit: a surface that
subtends solid angle Ω receives `N·Ω/4π` photons, each carrying `P/N`. Area
lights are cosine-sampled, so the cosine and the 1/π cancel exactly.

### 4.2 Propagation

The photon state machine mirrors the beauty pass field for field, so the two
transports agree on materials without a second implementation:

| Beauty state | Photon state | Rule |
|---|---|---|
| `inside` | `inside` | single-level medium, cleared on a hit of another material (B1 simplification) |
| `inside_band` | `inside_band` | chosen at entry, carried through the medium |
| `through` | `flux` | RGB throughput; band gain at entry, Beer per segment |
| `prev_specular` | `specular_events` | count of delta events on the photon path |
| `prev_use_mis` | — | photons do not use MIS |

At each hit:

- apply Beer for the segment just travelled inside a medium (RGB, B1b
  simplification);
- `same_boundary` handling matches the camera path (exit Fresnel/TIR uses the
  entry band's `n`);
- a transmissive material runs the same weight/Fresnel/refraction sequence,
  takes a band draw only when dispersive, and multiplies flux by the band gain
  on refraction;
- a non-transmissive specular (roughness 0 mirror) reflects; it counts as a
  delta event;
- a diffuse receiver deposits and terminates;
- anything else terminates without depositing.

A glass reflection, a mirror reflection, and a refraction all count as
specular events. A reflected photon that later reaches a diffuse receiver
therefore deposits, which keeps mirror caustics (e.g. a curved mirror focusing
light) in the same map.

### 4.3 Deposit

A photon deposits only when **all** hold:

- it has seen `specular_events >= 1` (direct light is NEE's job);
- the hit material is `kMaterialDiffuse` with the Lambert fast path
  (`diffuse_model == 0` or `roughness == 0`) and no coat/sheen;
- the hit is not emissive and not the tracked medium boundary.

The deposit stores position, incoming direction, RGB flux, and the band id; it
does not store albedo. The receiver's BRDF is evaluated at gather time, so one
map serves every camera path and every receiver albedo.

Glossy, coat, sheen, and Oren-Nayar receivers are outside the first slice. They
keep the native path estimator (noisy but nonzero for area lights) and report
no caustic gather. This is a deliberate, visible limitation, not a silent
fallback; a later slice can widen the receiver set with a full BRDF in the
gather.

## 5. Map and gather

### 5.1 Hash grid

- cell size = gather radius `r`;
- cell key = 32-bit hash of `floor(position / r)`, one shared integer mix in
  both backends;
- bucket count = next power of two ≥ `2 · photon_count`, clamped to
  `[1024, 1 << 22]`;
- `head[bucket]` is an `int32` photon index (`-1` empty);
- each photon carries `next` (one `int32`), inserted with `atomic_exchange` on
  Metal and by bucket sort on the CPU.

The linked list needs no prefix sum, no host readback, and no overflow policy.
A hash collision merges two cells; the gather distance test rejects photons
outside `r`, so collisions cost time but never correctness.

### 5.2 Gather

At every eligible diffuse vertex `x` with outgoing direction `wo`:

```text
L_caustic(x, wo) = (1 / (π r²)) · Σ_{p : |p.x - x| <= r}
                     f_r(n, wo, -p.incoming) · Phi_p
```

`p.incoming` is the photon's travel direction, so `-p.incoming` is the
direction from the receiver toward the photon.

For the Lambert receiver this is `ρ/(π²r²) · Σ Phi_p`. The irradiance
estimate already integrates over the hemisphere, so there is no extra cosine
in the gather. The normal test is `|dot(n, x - p.x)|`, i.e. both sides of a
thin receiver collect; two-sided emission is handled at deposit time by the
light table's flag, not here.

The gather walks the 27 neighbouring buckets, distance-tests, and sums in
bucket order. Only `L_caustic * through` is added to the path. At `b > 0` it
goes through the existing `clamp_gi` boundary like any indirect term; at the
primary hit it is added raw like the primary emission.

### 5.3 De-duplication (the part that must be provably right)

Let `after_diffuse` mean the camera path has already scattered at a non-delta
lobe, and `delta_since_diffuse` mean at least one delta event has happened
since that scatter. The path state is updated as:

- non-delta bounce: `after_diffuse = true`, `delta_since_diffuse = false`;
- delta event: `delta_since_diffuse = true`.

Then:

1. **Add** `L_caustic` at every eligible diffuse vertex, including the primary
   hit and the final gather-only vertex.
2. **Suppress** the emitter hit and the environment miss gather when
   `after_diffuse && delta_since_diffuse`. That contribution is the caustic at
   the last diffuse vertex, which the map now owns. `after_diffuse` is the
   guard that keeps directly visible specular reflections/refractions
   (`camera -> mirror -> light`, `camera -> glass -> light`) intact. The
   environment half is suppressed only when the map actually emitted
   environment photons (`caustic_map_has_environment`), so a scene whose sky
   has no radiance keeps its path-estimated environment transport. OV3.5b.

This partitions the paths exactly: the map owns light that reaches a diffuse
vertex through delta events; the path estimator owns everything else. NEE is
unchanged and needs no suppression: the glass occludes its shadow ray, so NEE
contributes nothing to the caustic. The energy gate (§9) checks the sum, and
the de-dup gate checks that turning caustics on does not add light to a scene
with no glass.

`PlanLight.diffuse_weight` and `specular_weight` are beauty-lobe controls;
the photon pass uses the emitter's total power and does not apply them. A
scene that relies on those weights for light shaping will show a caustic that
does not follow the same weight; this is recorded, not silently approximated.

Two known approximations are recorded, not hidden:

- **Band decorrelation.** The camera-side glass chooses its own band, and the
  photon-side glass chooses another. The film averages the two independent
  tints correctly, but a single sample does not carry one wavelength through
  the whole camera-plus-light path. A spectral substrate would; OV3.5 does
  not.
- **Fixed radius.** A fixed `r` blurs the caustic and biases it toward the
  local mean. The bias shrinks with `r` and grows with photon noise. SPPM is
  the follow-up that removes the choice.

## 6. Dispersion and Fresnel

OV3.5 adds no new optics. The photon path calls the same functions as the
beauty pass:

- 8 fixed bands, `380 + (j + 0.5) · 42.5` nm, same gain table, white on
  average;
- `n_used(λ) = n_d + dispersionScale · (A + B/λ² − n_d)`, with `A/B` derived
  from Abbe or Cauchy at plan time;
- Schlick `F0 = ((n − 1)/(n + 1))²` and `F(θ) = F0 + (1 − F0)(1 − cosθ)^5`
  at the band's `n`;
- unpolarized Fresnel is the same approximation in both transports. Replacing
  it with exact Fresnel is a separate visible change that must move both
  paths and both gates together.

Consequences that the gates must accept:

- a dispersive glass produces coloured fringes because each photon carries
  one band's direction and gain;
- the Abbe-on vs Abbe-off delta must be visible in the caustic region, not
  only in the glass;
- white light through a non-dispersive glass must stay neutral on average
  (the band table is white-normalized).

## 7. Host, buffers, and bindings

### 7.1 Entries and layout

One new entry in `src/gpu/entries.json` and the manifest:

| Entry | Role | Workgroup | Purpose |
|---|---|---|---|
| `trace_caustic_photons` | transport | 64×1 | emit, trace, insert into the hash grid |

A separate `build_caustic_grid` entry lands only if clearing the head table on
the host is measured as a cost; v1 clears it with a small host fill/blit and
does not add an entry that the metallib must carry.

The transport entry reuses the existing transport bindings 0–17 and appends
four caustic buffers. The film and photon-preview entries are unchanged.

```text
TransportBinding additions (OV3.5):
  18 CausticParams
  19 CausticPhotons
  20 CausticHeads
  21 CausticNext
```

Struct sizes (asserted in `shader_contract.h`, `device.mm`, and
`kernels.metal`; recorded in the manifest):

```text
Photon (32 B) = float4 position (w = band id)
                float4 flux     (w = unused)
CausticParams (32 B, v1 packed form) = v0: radius, bucket_count,
                                          photon_count, max_bounces
                                       v1: centre xyz, directional margin
```

The incoming direction was dropped from the landed record: neither gather
reads it, so the hot record is 32 B instead of the 48 B sketch. The seed is
derived from the batch's first global sample index; the sketch's separate
`env_fraction`, `seed`, and `flags` lanes are not in the landed 32 B record
(§0). Environment photons use the fixed share from §4.1, so there is no
per-parameter fraction to carry.

The new entry's manifest `structs` block adds `Photon: 32` and
`CausticParams: 32`; the shared `Frame`, geometry, material, and light records
are the transport's existing sizes, not copies.

`Frame` does not grow. The transport branches on `CausticParams.photon_count
> 0`; an off render binds the same dummy buffers as the other optional
bindings, so the binding surface and the shader key are stable.

### 7.2 Map lifetime

The map is camera-independent. It is rebuilt per progressive **batch** — one
map per `spp_per_pass` dispatch group, not per publish boundary — with a seed
derived from the batch's first global sample index
(`Frame.sample_offset + pass_index * spp_per_pass`), and reused by every camera
sample in that batch. The film average therefore converges in both camera and
photon sampling; the radius bias remains. This is deliberately not cached
across batches like the OV1 acceleration structure: a cached map would stop
improving with `spp`, and a progressive renderer must not hide that.

Landing detail (OV3.5c): the Metal host commits a short map command buffer
before each transport batch, on the same in-order queue. That orders each map
write after the previous batch's gather reads and before this batch's gather,
so the shared map buffers are safe without a host wait. Pass 0's seed is exactly
the old `Frame.sample_offset` expression, which is why one-batch CPU/Metal
parity is unchanged.

External research digest for this lifetime and the surrounding gather options:
`the external reference archive (photon-tracing-kernels)/` (SPPM, stochastic hashing, hardware-RT
inverse radius search, tiled gather; `sources.json` is machine-readable).

A future cached mode (`caustic_rebuild = 0`) is an option, not a default; it
must report `caustic_reused` and the quality loss.

The CPU oracle builds the grid from a sorted `(bucket, index)` vector, so the
software hash is deterministic. The Metal linked list is insertion-order
nondeterministic at the bit level; that is acceptable because hardware
agreement is a mean gate and golden hashes are software-only (doc 34 §7).

### 7.3 Stats

`RenderStats` gains:

| Field | Meaning |
|---|---|
| `caustics` | `off`, `on`, or `disabled: <reason>` |
| `caustic_photons` | requested count |
| `caustic_environment_photons` | share emitted from the environment (`0` when the sky has no radiance) |
| `caustic_deposited` | photons that reached a receiver in the last batch |
| `caustic_build_ms` | emission + trace + grid insert for the last completed batch (Metal uses map command-buffer GPU time; `0` when timestamps are unavailable) |
| `caustic_reused` | true when a batch reused the previous map (always false while every batch rebuilds) |
| `caustic_grid_buckets` | allocated bucket count |

The CLI prints them with `--stats`; the app shows the count and build time
beside the checkbox. No number is invented when the feature is off.

## 8. Measurement

A caustic claim is a quality claim with a cost, not a speedup.

**Fixture.** `caustic-lab`: a glass sphere (`ior` 1.5, `transmission` 1) at
radius 1 above a Lambert floor, one area light above and behind, a camera that
sees both the focused spot and the shadow. Two variants: `Abbe V=30` and
`Off`. Keep the fixture in `tests/fixtures/` and the bench matrix.

**Method.** Same protocol as doc 34 §7: idle machine, prewarm, interleave
`off`/`on`, three repeats, 5 runs per cell, 2 discards. Report:

- `gpu_ms_min` and median for off and on;
- `caustic_build_ms`, `caustic_deposited`, photons/s;
- variance and bias versus a high-photon reference (e.g. 64M photons, 1024
  spp) at a fixed radius;
- a radius sweep (`0.001`, `0.002`, `0.004`, `0.008`) showing the bias/noise
  trade, not a single "best" number.

`build/caustic_quality` implements the CPU sweep: it renders a high-photon
reference, then each radius at a fixed budget, and writes
`build/caustic_quality.csv` over the same 96×72 band `gpu_parity` uses. The
OV3.5b artifact is `bench/tetopath_results/2026-11-02-ov35b/`.

Do not quote the lab's traversal ratios, do not sum stage timestamps, and do
not compare absolute ms across sessions. OV3.5's claim is "the caustic exists,
is dispersion-correct, and costs X ms at Y photons"; there is no speedup claim.

## 9. Gates

| Gate | Case | Pass condition |
|---|---|---|
| `gpu_parity` caustic existence | sphere + floor + one light, caustics on vs off | floor luminance under the sphere rises by a documented factor; off is bit-identical to the pre-OV3.5 image |
| `gpu_parity` CPU/Metal | same fixture, 4096 photons | existing mean-abs tolerance; no nonfinite values |
| `gpu_parity` energy | white furnace: uniform environment, non-dispersive glass, no absorption | every pixel stays at the environment radiance with the map on or off; CPU and Metal agree (§0.1) |
| `gpu_parity` dispersion | `Abbe V=30` vs `Off`, caustics on | red/blue separation in the caustic region changes monotonically; the off case is unchanged |
| `gpu_parity` de-dup | scene with no glass, caustics on | bit-identical to caustics off (the map has nothing to add) |
| `gpu_parity` de-dup | glass scene, direct-only lights | zero environment photons, requested budget kept, no pixel loses path-estimated light, sky rows unchanged (§0.1) |
| `gpu_parity` miss/terminate | light below the floor / no receiver | zero deposits, image unchanged |
| `gpu_parity` per-batch lifetime | `spp_per_pass = 4` vs `1`, caustics on, same camera stream | both finite and deposit > 0, same bucket count, non-zero image difference (§0.2) |
| `golden_smoke` | `demo`, `materials`, `imported1` | unchanged while caustics default to off; a deliberate default flip resets the set in the same commit |
| determinism | same software seed twice, `--runs 1` vs `--runs 2` | identical software hash |
| `cli_smoke` | `--caustic-photons 0`, `-1`, `abc`; `--caustic-radius -1`; unknown value | exit 2, one-line message, no abort |
| `shader_contract` | new entry, bindings 18–21, struct sizes | manifest, header, and kernel asserts agree |
| `shader_load` | entry count | the photon entry loads; a missing entry fails init |
| `gpu_bench` | `caustic-lab` off/on | raw JSONL exists; `caustic_build_ms` and `gpu_ms_min` reported |

OV3.5b/OV3.5c result: all rows above pass (2026-11-02; `gpu_parity` grew
from 945 to 952 checks with the per-batch lifetime case). The 908-check v1 run
is the historical record in §0. Gate rules from doc 34 §6 apply: a gate that
can pass with the feature disabled is not a gate, so every caustic case must
assert that the output actually changed (except the explicit de-dup/miss cases,
which assert it did not).

## 10. Golden policy

Default off means the current golden software hashes stay valid. If a later
decision makes caustics default-on, that commit must:

1. reset `tests/golden_software.json` in the same change;
2. record the pre/post hashes and the reason in `PROJECT.md` and doc 34;
3. keep the pre-caustic baseline artifact, exactly like the OV3 MIS reset;
4. not mix caustic-on and caustic-off rows in one performance table.

## 11. Risks and rollback

| Risk | Guard |
|---|---|
| Double counting | the `after_diffuse`/`delta_since_diffuse` partition + energy and no-glass gates |
| Radius bias mistaken for convergence | fixed radius documented; radius sweep; SPPM deferred |
| New stage cost | opt-in default, `caustic_build_ms` reported, bench row required |
| GPU nondeterminism | mean gate only; software hash is the determinism gate |
| Memory blowup | 32 B/photon + 4 B `next` + heads; cap 8M photons and report the allocation |
| Band decorrelation | documented approximation; white-average and dispersion gates |
| Parity drift between transports | photon path calls the shared Fresnel/Beer/band functions; no second optics |
| Light-linking/blocker mismatch | disable with a named reason, never render a divergent image |
| Stale map across geometry edits | key the batch on the geometry/material/light hashes; rebuild on any change |

**Rollback:** set `caustics = 0` (the default) and bind the dummy buffers. The
beauty pass is unchanged, the acceleration structure and light table are
unchanged, and the software hashes stay valid.

## 12. Non-goals

- SPPM radius reduction, BDPT, manifold exploration, path guiding;
- HDRI importance sampling for environment photons (uniform sphere only);
- spectral absorption, the §4 spectral substrate, nested dielectrics, SSS;
- glossy/coat/sheen/rough Oren-Nayar caustic receivers (v1 is Lambert only);
- exact Fresnel or polarization;
- caustics on the final gather-only bounce beyond the map add (no new NEE);
- a light BVH for emission (the OV3 CDF is enough at the tested N);
- GPU-deterministic float sums;
- denoise, post, or AOV changes.

## Open questions

- **Partly answered (OV3.5b):** the first radius sweep
  (`2026-11-02-ov35b`) shows band-mean bias within ±0.3% and relative RMSE
  falling from `0.2277` (r=0.001) to `0.1193` (r=0.008) at 1M photons, 64 spp.
  It is a CPU measurement over one resolution; the default stays `0.004`
  because the artifact does not yet expose hotspot blur, and 160×90/640×360
  plus a Metal variance row are still owed before a default change.
- **Answered by OV3.5c:** per-batch rebuild is affordable on the measured
  fixture and is now the landed lifetime (§0.2, §7.2). A cached mode remains
  opt-in future work; `caustic_reused` stays false until one exists.
- **Answered for OV3.5b:** the environment fraction is fixed at `0.25` when the
  environment and the table both emit, and the whole budget when the
  environment is the only emitter. A power-weighted split would need a host-side
  environment integral and a second sampling distribution; the fixed share
  keeps `N_env + N_table` exact and the flux normalization in §4.1 explicit.
  The white-furnace gate checks the result.
- Do `PlanLight.diffuse_weight`/`specular_weight` need a photon-side meaning,
  or is "total power, no lobe weights" acceptable for the first slice?
- Does the CPU oracle need full 1M-photon parity, or is 4096 enough to catch
  a de-dup/optics bug while the GPU carries the quality case?
- Can the de-dup state be expressed as one shader flag, or does the final
  gather-only bounce need a separate condition?
- When should the default flip on, and does that require an OV4 specialization
  bit rather than a runtime branch?
- Does the shadow any-hit/opaque-mask work from OV1 change the photon
  visibility rules for alpha-tested glass?
