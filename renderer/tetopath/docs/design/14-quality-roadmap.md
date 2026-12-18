# 14 — Render-quality roadmap (findings → phases)

**Status:** proposed 2026-10-27 — plan only; nothing here is implemented.
**Sources:** `the external observation archive (04-feature-surface.md)` (evidence),
`../architecture/03-kernel-controls.md`, `04-post-lens.md`,
`07-render-passes.md`, `../design/05-kernel-post.md`, `07-parity-roadmap.md`,
`08-adaptive-sampling.md`, `13-image-textures.md`, PROJECT.md clean-room
policy (docs-first, parity gates, honesty contract).

This page turns the 2026-10-27 deep dive of `the analysis workspace` into a prioritized,
tetopath-shaped roadmap for **functionality, features, and final image quality**.
Every phase is a *plan*: an architecture page must be written before the
phase's implementation is greenlit (policy 1 in PROJECT.md), and each phase
lands with the gates it names here, recorded per `07-parity-roadmap.md`.

## 1. Global rules (inherited, restated per phase)

1. **Docs-first.** Each phase below gets its own `docs/architecture/NN-*.md`
   before code. This page never gates implementation by itself.
2. **Two-stack rule.** Kernel knobs stay values on `KernelSettings`; effects
   stay scene items. Nothing in the imager surface moves into the transport
   kernel (`04-post-lens.md` §2).
3. **Transport stays linear HDR.** Post, display, and quantization run once
   on the host, after either backend (`05-kernel-post.md` §6).
4. **Honesty contract.** New models, projections, noise families, filters,
   and AOV names join the *closed lists* in `04-materials.md`/`06-aov-pass-
   plan.md`; unknown values fail the plan loudly.
5. **Parity is a gate, not an aspiration.** Any transport-side change ships
   with a CPU/GPU case per `07-parity-roadmap.md`; any post-side change
   ships with an identity gate in `post_smoke` (disabled ⇒ bit-identical).
6. **No dependencies by default.** The build stays clang++-only. Optional
   dependencies (e.g. a real denoiser library) are explicit decisions with
   a build flag and an honest fallback (see Phase E, §7).
7. **No vendor data.** All math is tetopath's own (published fits are cited);
   no archive bytes, hashes, identifiers, or decompiled bodies.

## 2. Priority table

Ordered by expected image-quality impact per unit of effort:

| Phase | Focus | Why it matters | Depends on |
|---|---|---|---|
| A | Environment + lights | tetopath cannot light a scene today except sun/sky ambient | — |
| B | Materials (transmission/IOR/media, anisotropy, sheen/coat, bump/normal) | surfaces read as real materials | A (emitters to show them off) |
| C | Imager completion (bloom/glare/vignette/blur/sharpen/WB/curve/LUT + display variants) | the final-image look | — (independent) |
| D | Sampling/transport knobs (pixel filter, QMC, depth split, thresholds) | noise quality + control | B for transmission depth |
| E | Guided denoiser | interactive quality | AOVs (landed) |
| F | Camera completion (panoramic/fisheye/aperture/shift/distortion) | framing + DOF look | — |
| G | Texture surface (projections, noise families, filters/mips, address modes) | material detail | UVs (landed, `13`) |
| H | Geometry quality (alpha, subdiv/displace, rounded edges, toon) | shape-level realism | B |
| I | Output/passes (multi-layer EXR, PNG, custom AOVs, light IDs) | compositing value | C for LUT/WB |

## 3. Phase A — Environment and lights (P1)

**Gap.** tetopath's only lighting is sun/sky ambient (`PROJECT.md` Phase 2). The
reference exposes HDRI environment light, daylight models, area/spot/IES/
blackbody emitters (`04-feature-surface.md` §5, §7).

**Scope (proposed).**

- `EnvLight` item: `file` (equirect HDRI), `intensity`, `rotation`, plus a
  tetopath-own `affectsCamera` toggle (environment *lighting* vs visible
  backplate are separate concerns in the reference; tetopath makes it one
  explicit bool). Sampling: a host-built luminance CDF over the HDRI
  (per-texel), sampled in the kernel for next-event estimation, combined
  with BSDF-lobe env hits through MIS. This changes the transport loop and
  needs its own parity case (flat-constant env ⇒ analytic answer).
- `AreaLight` item: shapes `Quad`/`Disc`/`Sphere` (closed list), `color`,
  `intensity` with an explicit unit choice (`radiance` vs `power`),
  `doubleSided`. Sampled by area→solid-angle NEE.
- `SpotLight` item: `angle`, `softness`, `falloff` (radius/distance/skew —
  tetopath-own falloff family, closed list). Barn doors and volumetric cones
  are out of scope.
- `Material.emission` + `emissionStrength` channels; a `blackbody`
  temperature mode (tetopath's own Planckian locus fit) as a later B-phase
  follow-up. Texture emission rides the existing texture seam once a color
  channel takes a linked texture.
- IES files and light portals are **A2/A3** slices: an tetopath-own IES parser
  (photometric table → sampling grid), and portal geometry that biases env
  sampling.

**Decisions to ratify.** MIS balance heuristic for env; power-vs-radiance
unit enum; whether sun remains a distinct item or becomes an env preset
(sun stays a distinct item — recorded decision once implemented).

**Gates.** `light_smoke` (parse/validate/plan, unknown shape/unit fails);
`gpu_parity` env-only, area-only, env+sun, MIS-correctness cases; demo
retune; `settings_smoke` rows for any new kernel knobs (none expected).

## 4. Phase B — Materials (P2)

**Gap.** Three models, no transmission/IOR/media/anisotropy/sheen/coat/
bump (`04-feature-surface.md` §6; detailed in
`the external observation archive (05-subsurface-transparency-dispersion.md)`). Mesh UVs landed
(`13-image-textures.md`), so bump/normal maps are unblocked. B1a/B1b/B2a/B2b
and B3 have since landed; the slice notes below record what remains.

**Scope (proposed), split into landable slices:**

- **B1 — transmission + IOR + media.** `Specular` gains `ior` (default 1.5),
  `transmission` weight, `transmissionColor`, `transmissionDepth` (Beer's
  law, zero-means-constant rule as observed), and an `AbsorptionMedium`
  (homogeneous absorption color first, with an invert-as-transparency
  switch). Refraction, total internal reflection, and rough transmission
  (GGX refract) are tetopath-own math. Dispersion (Abbe/Cauchy mode enum +
  coefficient + scale, own wavelength set) lands here once transmission
  works. Pairs with the transport `opacityThreshold` knob (Phase D).
  Shape evidence: `the external observation archive (05-subsurface-transparency-dispersion.md)`
  §2–§3, §6.
  **Status:** B1a (transmission/IOR/Beer/fakeShadows, perfect-specular
  glass, single-level medium) and B1b (dispersion: Abbe/Cauchy modes, 8
  wavelength bands) implemented 2026-10-27 —
  `../architecture/08-materials-transmission.md`,
  `../architecture/09-material-dispersion.md`. Remaining in B1: the
  `AbsorptionMedium` item (can ride along with the B2 medium-override
  work); rough refraction follows with the B2 lobe work.
- **B1 — anisotropy.** `anisotropy` (−1..1) + `anisotropyRotation` on the
  Metal/Specular GGX lobe. Tangent source: mesh UV tangent when present,
  object-space dominant axis otherwise (recorded decision; parity-gated).
- **B2 — sheen/fuzz + coat.** `sheen` weight/color/roughness and `coat`
  weight/roughness/IOR (+ coat darkening), tetopath-own energy-normalized
  lobes; `Diffuse.diffuseModel` gains `Lambert | OrenNayar` (own fit);
  **smooth shadow terminator** (blend geometric/shading normal for shadow
  rays — cheap, big low-poly win).
  **Status:** B2a (smooth shading/terminator/Oren-Nayar) and B2b (grazing
  sheen + dielectric coat with linear darkening) implemented 2026-10-27 —
  `../architecture/10-smooth-shading-diffuse.md`,
  `../architecture/11-sheen-coat.md`. The separate fuzz layer and textured
  layer channels remain recorded follow-ups; the coat normal/bump input landed
  with B3.
- **B3 — bump/normal maps.** `TexImage` consumed as height (bump strength +
  height semantics) and as a tangent-space normal map (decode + scale).
  Both extend the existing evaluator seam; parity via the showcase scene.
  **Status:** implemented 2026-10-28 — `../architecture/13-bump-normal-maps.md`
  (base + coat slots, UV tangent frame, CPU/Metal parity).
- **Later (explicitly deferred):** thin-film iridescence, subsurface
  (weight/radius/scale/anisotropy — shape recorded in
  `the external observation archive (05-subsurface-transparency-dispersion.md)` §1), nested
  dielectrics with priorities, composite/layered material blending, hair,
  toon (Phase H for toon), clay mode (cheap kernel knob, candidate for
  Phase H).

**Gates.** Per-lobe parity cases (glass slab vs known Fresnel; energy
checks); `material_smoke` extension; honesty list updated in
`04-materials.md` §4.

## 5. Phase C — Imager completion (P1, independent)

**Gap.** The Phase 4 stack has six layers; the reference's imager adds
bloom/glare (full params), vignette, blur, sharpen, white balance, curve,
LUT, and display variants (`04-feature-surface.md` §1, §3).

**Scope (proposed).**

- New layers (items, in the fixed stack's *named slots*): `Bloom`
  (power, spread start/end, rainbow tint), `Glare` (power, ray count,
  rotation, per-ray angle width, blur), `Vignette` (strength; landed PF7,
  hard mode and optical distance/scale later), `Blur` (Gaussian sigma, max radius),
  `Sharpen` (unsharp sigma + threshold), `WhiteBalance` (auto/manual;
  manual color; auto landed PC8, viewport picker core landed PC8 with app
  wiring later), `Curve` (grading-primary-style
  exposure/contrast/saturation + RGB control-point/hue curves, PC8),
  `Lut` (tetopath-own `.cube` 1D/3D
  reader + amount).
- `Fog` layer (post-volume analog): distance/density falloff **consuming the
  depth pass**. The depth-input contract is resolved (PC4): `apply_post`
  already carries an optional `AtrousGuides` view, so Fog reads
  `guides->depth`; no second depth path is added. v1 is linear-light
  **distance** fog (`color`, `density`, `start`). PC7 adds exponential
  height falloff (`height`, `heightFalloff`) from a host-resolved
  `position` guide (primary hit world Y reconstructed from depth plus the
  camera basis, the same reconstruction `motion` uses); the post stack still
  has one guide view and no screen-space approximation.
- `KernelSettings.display` gains `sRGB709` (piecewise IEC curve — answers
  the open question in `05-kernel-post.md` §4), `Filmic` (the published Hable
  fit, normalized to W = 11.2), and `AgX` (our implementation of the published
  AgX transform, including the Rec.2020 matrices). All three landed with PC5
  and are host-only until the device `display_film` tail mirrors them. Legacy
  `sRGB` stays exactly `pow(x, 1/2.2)`.
- Transport-side **firefly clamp** knob (`clampFirefly` threshold) distinct
  from `giClamp` (the reference separates GI clamp from a luminance
  firefly threshold). **Landed with PC6:** an absolute Rec.709 luminance
  ceiling on each completed path sample, applied after the volume composite
  and before the finite guard; RGB is scaled by the same factor so hue is
  preserved. `0` disables it and is bit-identical.

**Proposed fixed order** (extension of `05-kernel-post.md` §3; every new
layer is an exact identity when disabled):

```
Denoise → HotPixels → Clamp → Blur → Bloom → LensFlare → Glare
→ ChromaAberration → Vignette → Sharpen → WhiteBalance → Curve → Lut → Fog
→ exposure → display → Dither → quantize
```

**Gates.** `post_smoke` extension (identity per layer, LUT round-trip,
anchor checks per display transform); fog depth-contract case;
`supervisor_smoke` still passes (post settings rebuild per generation).

**Landed slices.** PC1 (2026-11-09) delivered the spatial filters: `Blur`
after `Clamp` (separable Gaussian, `sigma`/`maxRadius`, identity at 0) and
`Sharpen` after `Vignette` (unsharp mask with `amount`/`sigma`/`threshold`,
identity at 0). Both are host-only on `apply_post`, so the PF8 device chain is
byte-identical when they are absent; `post_smoke` pins the kernel contract,
parse/default/duplicate/range gates, blur symmetry/energy/constant-frame
behaviour, sharpen step contrast and threshold suppression, and workspace
reuse. PC2 (2026-11-09) delivered the grading layers: `WhiteBalance` (manual
white point mapped exactly to white, identity at (1,1,1)) and `Curve`
(exposure/contrast/saturation plus a per-channel power curve, all defaults
identity), both host-only and in-place after `Sharpen`. `post_smoke` pins the
gain/stop/contrast/saturation/gamma contracts, parse/default/duplicate/range
gates, bit-identical defaults, and the white-point and step-edge pixel cases.
PC3 (2026-11-09) delivered `Lut`: a Resolve/Iridas `.cube` reader (1D or 3D,
red-fastest, declared domain, finite-entry and size caps), linear/trilinear
sampling, and an `amount` blend, host-only after `Curve`. `post_smoke` pins the
per-channel 1D curves, trilinear 3D interpolation, domain mapping, reader
rejections, plan gates, amount-0 bit identity, and the 0/2 ramp pixel case.
PC4 (2026-12-08) delivered `Fog`: depth-aware distance fog after `Lut`,
host-only, reading the depth guide the supervisor already resolves for the
display stage. `transmittance = exp(-density · max(0, depth - start))`, the
film is blended toward the linear in-scatter `color`, and a background pixel
(depth 0) is never fogged. `density = 0` or a missing/mismatched depth plane
is the exact identity; the latter is named in the post status rather than
approximated. The supervisor requests the depth AOV whenever Fog is enabled
(it already does so for guided denoise), and `gpu_display_eligible` rejects
Fog so the PF8 device chain stays byte-identical when it is absent.
`post_smoke` pins parse/default/duplicate/range gates, the depth-0 background
rule, density monotonicity, the color blend, and no-depth identity.
PC7 (2026-12-08) added height falloff: a host-resolved `position` AOV
(primary hit world space from the depth plane and camera basis) feeds
`height` / `heightFalloff`, scaling the distance fog by
`exp(-(hitY - height) / H)`. `heightFalloff = 0` is the exact PC4 identity; a
missing position plane is a named identity. The supervisor requests position
with depth, and `outstage` refuses a height-fogged frame without it.
PC5 (2026-12-08) delivered display variants: `sRGB709` (piecewise IEC),
`Filmic` (Hable fit) and `AgX` (published transform with Rec.2020 inset/outset
and default contrast polynomial). All are host-only; the supervisor refuses
the device `display_film` handoff for them so no transform is silently
substituted, and the AppKit display cycle plus the CLI `--display` accept all
six names. `post_smoke` pins canonical parsing, per-transform anchors,
monotonicity and the AgX RGB-coupled dispatch; `settings_smoke` covers the new
enum options.

PC6 (2026-12-08) delivered the transport firefly clamp: `clampFirefly`
bounds each completed sample's Rec.709 luminance after the volume composite,
scaling RGB by the same factor so hue is untouched. It is distinct from
`giClamp`'s indirect per-channel bound, rides the reserved
`Frame.transport.w` lane (no layout or contract-version change), and `0` is
bit-identical. `gpu_parity` pins the off identity, CPU/Metal parity, the
threshold-bound mean envelope, and mean monotonicity in the threshold;
`settings_smoke` pins the catalog default/range/reset.

PC7 (2026-12-08) delivered fog height falloff: a host-resolved `position`
AOV (primary hit world space reconstructed from the depth plane and camera
basis, like `motion`) feeds the Fog layer's `height` / `heightFalloff`
channels. There is no screen-space guess: a missing position plane is a named
identity, and `heightFalloff = 0` is the exact PC4 distance identity.

PC8 (2026-12-09) delivered the imager authoring surface: `WhiteBalance`
gains `mode = manual|auto` (grey-world over the film at the WhiteBalance
slot, luminance-preserving, `strength` 0..1 raising the gains toward 1;
neutral/zero frames are a named identity in the workspace status) and a
core `pick_white_point` neighbourhood average for a future viewport
picker to write into the manual `color` channel; `Curve` gains
control-point string channels (`points` master, `redPoints`/
`greenPoints`/`bluePoints`, and `huePoints` hue-degrees→shift-degrees),
piecewise-linear with flat extrapolation, running after saturation and
before the `rgbCurve` power. Both layers stay host-only and exact
identities at their defaults; `post_smoke` pins the auto gains/strength,
picker clipping/degenerates, point-list parse/range/monotonicity/cap
gates, curve evaluation, hue rotation (primaries cycle, achromatic and
HDR scale preserved), and bit-identical defaults.

The remaining Phase C list is the viewport picker app wiring only; the
auto estimate, picker core, control-point RGB curves and hue curve have
landed (PC8).

**Phase C resumed (2026-12-08) with PC4–PC7, continued (2026-12-09) with
PC8.** PC1–PC8 stay in place and gated.

## 6. Phase D — Sampling and transport knobs (P2)

**Gap.** No pixel filter, no QMC, single bounce depth, no opacity threshold
or ray-epsilon knob (`04-feature-surface.md` §8).

**Scope (proposed).**

- **Pixel filter**: `KernelSettings.filter` (`Box | Triangle | Gaussian |
  BlackmanHarris`, closed list) + `filterRadius`. Accumulation becomes
  weighted. Identity rule: `Box` radius 1 must reproduce the current
  unweighted accumulation bit-for-bit before anything else lands.
- **QMC**: replace PCG-hash jitter with Sobol (+ Owen scrambling), tetopath's
  own implementation with public-domain direction numbers. Per
  `PROJECT.md` next-actions this needs its own oracle and a recorded
  tolerance reset, never a quiet edit.
- **Depth split**: landed as LT1 (`design/58`) with `maxDiffuseDepth`,
  `maxGlossyDepth`, `maxSpecularDepth`; `-1` inherits `maxDepth`, which
  stays the global budget.
- **Thresholds**: `opacityThreshold` (alpha cutoff, pairs with B1),
  `rayEpsilon` (global), `pathTerminationPower` (shaped Russian roulette;
  LT1 landed this as the continuation exponent).
- **Live sub-sampling**: the supervisor renders at a reduced resolution
  while interacting and full resolution when idle (tetopath-own ladder; the
  reference's sub/up-sampling modes are the structural precedent).

**Gates.** `sampling_smoke` (new): filter identity, depth-split
validation, RR monotonicity; `gpu_parity` count-map parity for the RR
change; `adaptive_smoke` unchanged and green.

## 7. Phase E — Guided denoiser (P3)

**Status:** deferred 2026-10-28; the guided-filter plan is superseded 2026-11-02
by the optional OIDN backend in `37-denoise-algorithm.md`. The pre-denoise
quality baseline and its gates are `22-pre-denoise-quality.md`; the denoiser
must be measured against that baseline, not used to define it. Both backends
now consume the feature AOVs (`06-aov-pass-plan.md`): à-trous uses all five
guides and OIDN uses the albedo/normal pair, resolved per progressive publish.

**Gap.** The host bilateral proxy sees only beauty; tetopath already produces
albedo + normal AOVs (`06-aov-pass-plan.md`) and the reference contract
uses them as *denoiser guidance* (`02-render-passes.md` §3,
`04-feature-surface.md` §13).

**Scope (proposed).**

- Guided joint bilateral on the host: edge stopping via albedo color
  distance + shading-normal angle; variance-scaled radius; blend knob.
- Scheduling: `denoiseOnce` vs (min samples, interval) — implemented in the
  supervisor's checkpoint path, not the transport.
- **OIDN decision (explicit, deferred):** integrating Open Image Denoise
  breaks the no-deps default. Options: (a) keep tetopath-own guided denoiser
  only; (b) optional dependency behind a build flag with honest fallback.
  Recorded as an open question until measured; default stays (a).

**Gates.** `post_smoke` synthetic-noise cases with albedo/normal guidance;
supervisor scheduling checks; no parity impact (host-only).

## 8. Phase F — Camera completion (P3)

**Gap.** Thin-lens only (`04-feature-surface.md` §2).

**Scope (proposed).**

- Panoramic projections: `equirect` (spherical) and `cylindrical` (with
  horizontal/vertical FOV); fisheye (`equidistant`, circular mask, angle,
  lens-circle containment toggle); **lens shift** (x/y as fractions of the
  image, tetopath's own convention recorded); aperture shaping (blade count,
  rotation, roundedness, anamorphic aspect — the last already exists as a
  knob slot); apodization ("aperture edge").
- **Orthographic camera**: tetopath-own addition (no observed label; recorded
  as our design, not an observed feature).
- Distortion (barrel/pincushion, texture-driven) and realistic-lens presets
  remain the existing Phase 6 slot (`04-post-lens.md` §2).
- Stereo is not adopted (§13).

**Gates.** Camera parity cases (equirect seam continuity, fisheye center,
aperture-shape energy distribution); `gpu_parity` camera block extension.

## 9. Phase G — Texture surface (P3)

**Gap.** Constant/checker/value-noise/image, Object/UV projection, bilinear,
Repeat/Clamp (`04-materials.md` §4; `04-feature-surface.md` §9).

**Scope (proposed).**

- **Projections** (closed list): `Box`, `Spherical`, `Cylindrical`,
  `Triplanar` (own world-space blend weights), keeping `Object`/`UV`.
- **Noise families**: `Gradient` (signed/unsigned Perlin-style, PCG-based —
  own math), `Cellular`/`Worley` (F1 + distance metric), `RidgedFractal`,
  `Turbulence` (abs-octave variant); **animated 4D noise** with a
  `staticNoise` seed toggle (the reference's "period-1 time dimension"
  pattern, tetopath-own construction).
- **Sampling quality**: mipmap chain built host-side, trilinear sampling,
  per-axis address modes (`Repeat | Clamp | Mirror`) + border color;
  anisotropic filtering deferred.
- **Geometric textures**: `Curvature` (mesh adjacency–based approximation),
  `Falloff` (direction/distance modes). MatCap, instance textures, UDIM,
  and procedural-effects nodes (scratches/dirt) are later or §13.
- **Converters**: gradient map, channel merge/pick, map range — only when a
  scene needs them (honesty list grows one entry at a time).

**Gates.** Texture parity cases per new family/projection;
`material_smoke` + `gpu_parity` texture block; honesty list updates.

## 10. Phase H — Geometry quality (P4)

**Gap.** No opacity/alpha and no toon (`04-feature-surface.md` §6, §10).
Catmull-Clark subdivision, texture displacement, procedural scratches, and
shading-only rounded edges landed 2026-10-28
(`architecture/12-displacement-round-edges.md`).

**Scope (proposed).**

- **Opacity/alpha**: per-material `opacity` + alpha texture; alpha-tested
  shadow rays in traversal (the reference's intersection payload carries an
  explicit alpha-shadow token role); pairs with D's `opacityThreshold`.
- **Subdivision**: Catmull-Clark at plan time from OBJ control cages
  (`12-mesh-intake.md` §4) landed: `MeshRef.subdivisionLevel` 0–8, boundary
  modes, per-corner UV seams, one baked triangle path for CPU and Metal. The
  evaluator supports edge/vertex creases (uniform semi-sharp decay) and
  projects to the Catmull-Clark limit surface by default; the in-tree oracle
  matches OpenSubdiv at `1e-9` for both. The source's render-time switch is
  translated: `oc_octaneSubd` → `MeshRef.renderSubdivision`, refined
  uniformly to the kernel's `maxSubdivisionLevel` (native limit 8).
  Remaining: Loop for pure-triangle (`SUBD`) meshes, `VMED`/`SUBV` crease
  intake, adaptive refinement, and a native authoring/UI surface.
- **Displacement (landed)**: texture displacement (height, zero value) baked
  on top of the subdivided cage and `12-mesh-intake.md`'s baked contract.
  Source LOD/filter attributes are not used; the bake samples cage vertices.
  Render-time subdivision raises that vertex spacing through the kernel
  ceiling, but there is still no per-hit displacement evaluation. Vertex
  displacement and displacement mixing remain later.
- **Rounded edges (landed)**: a shading-only fast mode (normal rounding at
  edges; edge adjacency in the mesh contract; tetopath-own design). Accurate
  ray-traced rounding and convex/concave selection remain later.
- **Toon**: `Toon` material model (diffuse/specular ramps, shadow ambient)
  + toon lights (stepped terms); tetopath-own ramp representation.
- **Small items**: clipping material, shadow catcher, a `clayOverride`
  kernel knob (white-diffuse preview).
- **Later**: VDB volumes + volume media, hair, SSS random walk, motion
  blur, instances/scatter.

**Gates.** `meshio_smoke` covers cage intake, level counts
(12/48/192 triangles), UV-seam subdivision, the plan guards, and the LXOB
importer end to end; the imported subdivided cube is bit-identical on CPU and
Metal. Alpha-shadow fixtures and a displacement parity case still land with
their slices; each feature keeps identity when disabled.

## 11. Phase I — Output and passes (P4)

**Gap.** One file per pass; no PNG; closed five-pass set
(`06-aov-pass-plan.md`).

**Scope (proposed).**

- **Multi-layer EXR**: extend tetopath's minimal scanline writer with
  channel-namespaced layers (single part first); a compression choice.
- **PNG writer**: decision between (a) an tetopath-own stored-deflate writer
  (valid PNG, larger files) and (b) the system Compression framework.
  JPEG is not adopted.
- **Custom AOVs**: `AovCustom` items + a capture node that records a
  texture per primary hit (tetopath picks a small closed cap, e.g. 8) — a
  deliberate, gated extension of `06`'s closed set (schema stays additive).
- **Light IDs + linking**: per-light `lightId`, per-shape receive masks,
  per-ID direct/indirect passes later (needs ≥2 light IDs to be meaningful
  — after Phase A).
- **Later**: cryptomatte (stable name hashing + bins), deep EXR, per-pass
  sample budgets via the info-channel split (already planned in `06` §2).

**Gates.** `aov_smoke`/`outstage_smoke` extensions; roundtrip of the new
schema fields via `roundtrip_smoke`.

## 12. Gates summary

| Suite | Extended by phases |
|---|---|
| `gpu_parity` | A (env/area/MIS), B (lobes), D (filter/RR), F (cameras), G (textures), H (subdiv/alpha) |
| `post_smoke` | C (layers/displays/fog), E (denoise guidance) |
| `light_smoke` (new) | A |
| `sampling_smoke` (new) | D |
| `material_smoke` | B, G |
| `meshio_smoke` | H |
| `aov_smoke` / `outstage_smoke` | I |
| `settings_smoke` / `nodegraph_smoke` | every new knob/layer/node type |

## 13. Not adopted (deliberate)

Carried from `the external observation archive (04-feature-surface.md)` §14 with the roadmap
consequence: no upscaler, no NRC/AI light, no photon/PMC transport, no
meshlets/splats/light fields, no virtual textures, no MaterialX, no baking,
no stereo, no deep/cryptomatte in v1, no compatibility-mode switches. OSL is
the one item that has since been adopted by an explicit decision
(`29-osl-gpu-compiler.md`, PROJECT.md 2026-10-28); it lands as tetopath's own
compiler/runtime, not as a Vectron-compatible node. Each remaining item is
revisited only by an explicit decision entry in PROJECT.md.

## Open questions

- **Spectral mode** (`04-feature-surface.md` §4): a paradigm change with a
  convergence cost; revisit only after Phases A–D land and there is a
  measured reason (out-of-gamut accuracy).
- **OIDN dependency** (Phase E): keep no-deps or add an optional flag?
  Decide by measurement, not by assumption.
- **PNG writer approach** (Phase I): own stored-deflate vs system
  Compression framework.
- **Imager-as-graph**: the reference wires imagers as a graph chain; tetopath
  keeps a fixed item stack. Is any per-imager-graph feature lost?
  (`unverified:` in observation §Open questions.)
- **Fog depth contract** (Phase C) — **resolved 2026-12-08 (PC4):** post keeps
  the existing optional guide view and Fog consumes its depth plane; no new
  info-channel dependency. **PC7 (2026-12-08)** resolved the height follow-up
  the same way: a host-resolved `position` AOV (depth plus camera basis) rides
  the same guide view, so height falloff does not need an info-channel split
  or a screen-space approximation.
- **Fog background rule** (PC4): a pixel with depth 0 (background) keeps full
  transmittance, so the sky/HDRI is never tinted by the fog color. Revisit only
  if a scene wants atmospheric aerial perspective on the environment.
- **Ortho camera** (Phase F) is our design, not an observed feature — keep
  labeled as such in the architecture page.
- Light-ID count: the sweep shows ≥16; confirm tetopath's own cap (we pick a
  small closed number, e.g. 8) when Phase I opens.
