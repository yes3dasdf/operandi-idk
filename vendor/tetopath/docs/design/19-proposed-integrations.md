# Proposed integrations — native consumers for the remaining imported channels

Status: N1 landed 2026-10-28; N2 landed 2026-10-29 with its MaterialX/LXOB
importer mapping completed 2026-10-31; N3 v1 (constant alpha-tested coverage)
landed 2026-11-05 with LXOB `opacity` mapping; N4–N7 proposed. Baseline:
`15-lxo-node-import.md` (translation contract),
`17-lxo-node-integration.md` §5.8 (the Standard Surface slice),
`14-quality-roadmap.md` (phase order).
Fixture: `example1.lxo`; evidence: Spectral attribute strings and xref
addresses in `the analysis workspace/analysis/reference-renderer-symbols.csv` (structural evidence
only — descriptions are paraphrased, no vendor body is copied).

## 0. Proposed list

| Slice | Proposal | Unblocks | Status |
|---|---|---|---|
| N1 | B3 bump/normal maps (base + coat) | `bump`, `bumpHeight`, `normal`, `coatingBump`, `coatingNormal` | landed 2026-10-28 — `../architecture/13-bump-normal-maps.md` |
| N2 | Emissive material | `emission`, `emissionColor`, `emissionWeight` | landed 2026-10-29 (plan + camera hit + emissive-triangle NEE); MaterialX importer mapping + smoke 2026-10-31 |
| N3 | Opacity / alpha coverage | `opacity` | v1 landed 2026-11-05 (inline constant alpha test + LXOB mapping); texture-valued/blended coverage deferred |
| N4 | Thin-wall transmission mode | `thinWall` | proposed |
| N5 | Thin-film reflectance | `filmwidth`, `filmIor` | deferred |
| N6 | Anisotropic coat/specular + sheen BRDF | `coatingAnisotropy`, `coatingRotation`, `scatteringAnisotropy`, `sheenBrdf` | proposed — after N2–N4 |
| N7 | Subsurface / participating medium | `subsurface`, `subsurfaceAnisotropy`, `radius`, `scattering` | deferred |

## 1. Where the importer stands

`python3 tools/import_lxo.py example1.lxo runtime/imported1.mrx` now reports
66 items, 24 translated, 27 native items, 19 links, **2 inert placeholders**
(the duplicate mesh wrapper and the area light), 0 warnings, 5
simplifications.

The Standard Surface slice left a list of source channels with *no native
consumer*. Nine of those were false blockers and are now integrated:

| Channel | Native consumer | How |
|---|---|---|
| `displacement` | `Material.displacement` | SS subtrees now run through `translate_upstream`, same as Universal Material |
| `roundEdges` | `Material.roundEdges` | same |
| `roughnessExtra` | `Material.roughness` | CSV: "additional (positive or negative) roughness on top of specular layer roughness"; added then clamped to `[0, 1]` |
| `dispersion_coefficient_B` | `Material.dispersionMode` / `dispersion` | CSV: "the dispersion coefficient, the meaning depends on the selected dispersion mode"; Abbe/Cauchy mode maps a positive coefficient, zero keeps `Off` |
| `bump`, `normal` | `Material.bump` / `Material.normal` | N1: UV-tangent height and tangent-space normal perturbation |
| `bumpHeight` | `Material.bumpHeight` | N1: inline signed height scale |
| `coatingBump`, `coatingNormal` | `Material.coatingBump` / `Material.coatingNormal` | N1: independent coat slots sharing the tangent-frame machinery |
| `emission`, `emissionColor`, `emissionWeight` | `Material.emissionWeight` / `Material.emissionColor` | N2: inline emitted radiance; MaterialX/LXOB import folds constant graphs and reports texture graphs |

The importer's simplification reason now names only the channels below, so
the report stays truthful about what is actually missing.

## 2. Remaining blocked channels

| LXOB channel | CSV xref | Source meaning (paraphrased) | Native gap | Slice |
|---|---|---|---|---|
| `opacity` | `0xfdf785f` | material coverage/transparency | inline constant alpha test only; texture-valued/blended coverage deferred | N3 v1 landed |
| `thinWall` | `0xfe2ae0a` | one-sided geometry: the ray exits immediately instead of entering the medium | no thin-wall transmission mode | N4 |
| `filmwidth`, `filmIor` | `0xfe28526`, `0xfe284fe` | thin-film thickness (nm) and IOR | no thin-film interference | N5 (deferred) |
| `coatingAnisotropy`, `coatingRotation` | `0xfe27ddf`, `0xfe27e64` | anisotropic coating reflection and its rotation | coat lobe is isotropic | N6 |
| `scatteringAnisotropy`, `subsurfaceAnisotropy` | `0xfe2a84b`, `0xfe2abfd` | HG phase anisotropy for the interior/subsurface medium | no participating medium | N7 (deferred) |
| `subsurface` | `0xfdfd9db` | diffuse-transmission (SSS) weight | no SSS | N7 (deferred) |
| `sheenBrdf` | `0xfe2a968` | sheen BRDF enum | one native sheen model | N6 |

The subsurface colors already have inert pins, so their edges survive before
their slices land. Emission is inline-only in the plan, so the importer folds
constant `emissionColor`/`emissionWeight` graphs into the inline channels and
reports a texture graph instead of preserving a link.

## 3. N1 — B3 bump/normal maps (landed 2026-10-28)

The implementation contract and formulas are recorded in
`../architecture/13-bump-normal-maps.md`; this section keeps the slice
decision trail.

**Plan contract.** `PlanMaterial` gained `bump_texture` + `bump_strength`,
`normal_texture` + `normal_scale`, and the coating pair
`coat_bump_texture` + `coat_bump_strength`, `coat_normal_texture` +
`coat_normal_scale`. Detail textures are forced linear; a non-constant map
must use UV projection, otherwise the plan fails. The strength/scale channels
are inline-only and must be finite.

**Evaluation.** At a mesh hit the renderer builds a tangent frame from the
triangle's UV derivatives, perturbs the shading normal with a central height
difference, then decodes the tangent-space normal map. Analytic shapes and
UV-less meshes keep the geometric normal. The coat slots perturb relative to
the base result; an unperturbed coat keeps the pre-B3 shared half-vector path
bit-for-bit. Flat maps and absent maps are bit-identical to no detail maps.

**Importer mapping.**

- `bump`/`bumpHeight` → bump texture + signed strength.
- `normal` → tangent-space normal texture; object/world-space input is a plan
  error until a space enum exists.
- `coatingBump`/`coatingNormal` → the independent coat slots;
  `coatingBumpHeight` follows `bumpHeight` because the fixture has no separate
  source attribute.
- The four links are native `Material` inputs, so their subtrees translate and
  the `standardSurface.inputs` report no longer names them.

**Gates.** `material_smoke` (plan resolution, UV-only rejection, signed
height, flat-normal exactness, render delta/control), `nodegraph_smoke` (the
four detail pins), `gpu_parity` (`detail-maps` and
`detail-maps-base-only`), and `meshio_smoke` (the report names only the
remaining blocked channels).

## 4. N2 — Emission

**Status:** N2 landed 2026-10-29 — plan contract, CPU/Metal evaluation,
emissive-triangle light sampling (OV3), and importer folding for both the
Universal and Standard Surface materials. The MaterialX importer maps constant
emission for `standard_surface`, `open_pbr_surface`, `gltf_pbr`, and
`usd_preview_surface`; `materialx_smoke` covers those folds and the
texture-emission refusal. `material_smoke` covers the plan and the inline-only
refusal, `render_smoke` covers the emissive first hit against a zero-weight
control, and `meshio_smoke` asserts the imported fold. The graph pins stay inert
until emission texture links are supported.

Doc 14 Phase A already specifies `Material.emission` +
`emissionStrength`.

**Plan contract.** `Vec3 emission_color`, `double emission_weight`,
optionally `PlanTexture emission_texture`.

**Evaluation.** Add emitted radiance on the first camera hit and gather it
from BSDF-sampled hits, balanced by MIS against the light-table NEE that
samples the same emitter. The kernel needs no new light type. Document the
unit policy: source `emissionWeight` is a multiplier, `emissionColor` is linear
RGB; no physical-watt claim.

**Importer mapping.** `emission` (the source's emission channel/weight) and
`emissionWeight` → `emissionWeight`; `emissionColor` (linked RGB or inline) →
`emission_color`. Both are folded to inline channels because emission texture
links are not supported yet, so the graph pins stay inert. The MaterialX
importer applies the same fold to the standard, OpenPBR, glTF, and USD preview
surface spellings; a texture or non-constant emission graph keeps the default
and reports the input instead of emitting a white fallback.

**Gates.** `material_smoke` (inline color/weight/two-sided, the legacy
`emission` spelling, and link refusal), `render_smoke` (emissive first hit vs a
zero-weight control), `gpu_parity` (the emissive-panel light-table case), and
`meshio_smoke` (both imported materials fold emission inline).

## 5. N3 — Opacity / alpha

**Status: v1 landed 2026-11-05.** The roadmap places this in Phase H with the
transport `opacityThreshold`. The chosen policy is alpha-tested coverage
(binary), not blended transparency: it keeps the current BVH/any-hit path and
needs no new per-hit coverage state.

**Plan contract (v1).** `double opacity` (default 1.0, clamped [0, 1]),
`double opacity_threshold` (default 0.5, clamped [0, 1]), and the shared
`plan_material_visible()` test (`opacity >= opacity_threshold`). The plan
culls an invisible shape at build time — before the light table, BVH, and
acceleration structures — so an invisible mesh also contributes no emissive
triangles. Per-triangle subset meshes cull by `Tri::mat`; single-material
meshes use the shape slot. Both backends therefore keep one binary hit
contract and no MSL `Material`/`LayerOp` bytes changed. Defaults are inert and
keep every existing image byte-identical.

**Importer mapping (v1).** LXOB `opacity` maps to inline `Material.opacity` for
both the Universal Material and Standard Surface families; the Standard
Surface consumed set names it so the import report stops listing it. The
default cutoff is used. The MaterialX importer does not fold `opacity` yet:
the report wording now says the native channel is inline-only rather than
claiming it does not exist. `PTAG`-style per-face alpha is out of scope.

**Refusals.** A texture link into `opacity` or `opacityThreshold` is a loud
plan error, matching the other inline-only channels. Blended transparency and
texture-valued coverage are deferred; a future blended mode must not reuse the
shadow-transmission shortcut.

**Gates.** `material_smoke` pins defaults, clamping, link refusal,
deduplication, and plan-time culling; `render_smoke` compares a visible sphere
with a culled one (black environment); `gpu_parity` renders visible and culled
cases on CPU/Metal and asserts the visible-vs-culled delta; `meshio_smoke`
drops `opacity` from the remaining-blocked-channel list.

## 6. N4 — Thin wall

`thinWall` changes the refraction path, not the IOR: the ray exits
immediately rather than entering the medium. Implement it as an explicit
transmission mode enum (`transmission_mode = Solid | ThinWall`) resolved in
the plan; the transport skips the interior path and Beer tracking for
`ThinWall`. Keep `fakeShadows` independent. The CSV wording ("one sided
planar … exits the material immediately") is the contract.

**Gates.** A thin-wall pane vs a solid pane through CPU/Metal parity, plus
`transmissionDepth` interaction cases.

## 7. N5 — Thin film (deferred)

`filmwidth`/`filmIor` need an airy/thin-film reflectance term on the coat
interface. This is deferred until N6 settles the anisotropy inputs (the coat
normal landed with N1). Any implementation must use a public formula, stay
CPU/Metal identical, and record the source refraction/Snell assumptions. Until
then the importer keeps naming the channels in the report.

## 8. N6 — Anisotropy and sheen BRDF

- **Coat anisotropy.** Extend the coat GGX lobe with `coat_anisotropy` and
  `coat_rotation` (tangent frame from N1). CSV: anisotropy `-1` horizontal,
  `1` vertical, `0` isotropic; rotation in degrees.
- **Specular anisotropy** (`anisotropyTexture`, already inert) follows the
  same frame; it is listed here so the frame work is done once.
- **Sheen BRDF.** The native sheen uses one documented lobe. Map `sheenBrdf`
  only if a native enum can be defined honestly; otherwise keep the current
  simplification and name the source value in the report. Do not add a
  branching enum that renders identically.

## 9. N7 — Subsurface / participating medium (deferred)

`subsurface`, `subsurfaceColor`, `radius`, `scattering`, and the two
anisotropy scalars require a participating-medium walk. This is the largest
slice and stays deferred; the importer keeps the color edges on inert pins
(`scattering`, `subsurfaceColor`, `radius`, `emissionColor`,
`emissionWeight`, …) so the topology is not lost. Revisit after N1–N4.

The first native consumer of this slice is the `tetosim` flame plume; the
renderer-side overhaul, format, phases and gates are owned by
[`69-tetosim-volume-overhaul.md`](69-tetosim-volume-overhaul.md). TV1 landed
2026-11-25 with a CPU emission/absorption march for the native `Volume` item,
but the *surface* `subsurface`/`scattering` channels remain on inert pins; N7
stays deferred until those channels are wired to the volume transport.

## 10. Order, dependencies, and repo integration

1. **N1 bump/normal** — landed 2026-10-28; unblocks five channels and the
   roadmap's B3 slice.
2. **N2 emission** — independent; gives the test scenes something to light.
3. **N3 opacity** — v1 (constant alpha test) landed 2026-11-05; texture and
   blended coverage remain deferred.
4. **N4 thin wall** — depends on the transmission channels only.
5. **N6 anisotropy** — depends on N1's tangent frame.
6. **N5 / N7** — deferred.

Each slice, when landed, must:

- update `tools/import_lxo.py` (mapping + remove the channel from the
  `standardSurface.inputs` "no native consumer" reason or from
  `MATERIAL_INERT_CHANNELS`);
- add or update the plan contract in `include/tetopath/material.h` and the
  CPU/MSL evaluation;
- extend `material_smoke`, `nodegraph_smoke`, `meshio_smoke` (importer
  census/report), and `gpu_parity`;
- update docs 15 (§2.3/§3.2.1), 17 (§5.8 and a new landed section), 14
  (phase status), and this doc's status;
- keep unknown modes and out-of-range values as **loud plan errors**; no
  silent clamping and no invented behavior.

## 11. Open questions

- Opacity: alpha-tested only, or blended too? The choice determines the BVH
  and hit-ordering work.
- Emission units: weight-only multiplier (recommended for this engine) versus
  a physical watt/lumen claim. The latter needs a radiometric contract.
- Normal-map space: tangent-space only, or an object/world enum? The fixture
  uses image textures, so object space would be a second path.
- Coat normal: share the base normal texture slot or keep a separate one?
  The source has separate inputs, so separate is more faithful; sharing is
  cheaper but loses the source distinction.
- Thin film: which public reflectance formula, and does it need spectral
  sampling or a 3-band fit to match the existing RGB transport?
