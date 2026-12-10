# 04 — Materials, texture nodes, and the evaluator seam (Phase 3)

**Status:** implemented 2026-10-27 (material slots, linked-wins albedo,
constant/checker/noise/image textures, scalar texture channels, object/UV
projection, CPU/GPU parity; B1a transmission added — see
`../architecture/08-materials-transmission.md`; B2a diffuse model and B2b
sheen/coat layers — see `../architecture/10-smooth-shading-diffuse.md` and
`../architecture/11-sheen-coat.md`).
**Sources:** `../architecture/02-scene-and-graph.md` (items, pins, links,
string-enum subtypes), `../architecture/06-texture-evals.md` (evaluator seam
and honesty contract), our Phase 1/2 CPU reference in
`src/core/render.cpp`.

## 1. Graph model in tetopath

tetopath keeps **one graph store**: the scene document's `items` and `links`.
There is no second node array. An item is a graph node; its typed channels
are its pins; `links` wire an upstream item's output channel into a
downstream item's channel.

- Every node owns a synthetic `output` channel. Phase 3 understands
  `output` for `Material`, `TexConstant`, `TexChecker`, and `TexNoise`. A
  link's source channel is validated when the plan is built.
- **Linked-wins:** if a channel has an incoming link, the linked value wins
  over the inline value. The inline value remains the unlinked fallback.
- Material assignment itself is a link: `Material.output → shape.material`.
  For hand-written scenes, a shape may instead name a material inline
  (`materialTag` or `material` string, or `materialId` integer).
- Unsupported node types, models, projections, and texture targets are
  **plan errors**, not silent constant fallbacks (honesty contract).

## 2. Material item

One item type, several behaviors, selected by a string channel (the
architecture's string-enum pattern):

```json
{
  "id": 7,
  "name": "gold",
  "type": "Material",
  "channels": {
    "model":     {"type": "string", "v": "Metal"},
    "albedo":    {"type": "color",  "v": [0.95, 0.65, 0.25]},
    "roughness": {"type": "float",  "v": 0.3}
  }
}
```

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `model` | string | `Diffuse` | `Diffuse`, `Metal`, or `Specular` (case-insensitive) |
| `albedo` | color/vec3 | `0.8 0.8 0.8` | base color; may be linked to a texture node |
| `roughness` | float | `0.5` | GGX roughness; may be linked to a texture (red component); clamped to `[1e-3, 1]` by the lobe |
| `specular` | float | `0.05` | dielectric F0 for `Specular`; may be linked to a texture; ignored by the other models |
| `ior` | float | `1.5` | interior index of refraction (B1a, `Specular` only); clamped `[1, 4]`; inline only |
| `transmission` | float | `0` | transmission weight `0..1` (B1a, `Specular` only); `0` keeps the legacy behavior bit-for-bit; inline only |
| `transmissionColor` | color | `1 1 1` | Beer tint target, clamped `[0, 1]` (B1a); inline only |
| `transmissionDepth` | float | `0` | Beer distance; `0` = constant tint (B1a); inline only |
| `fakeShadows` | bool | `false` | shadow rays pass through, ignoring refraction (B1a); inline only |
| `diffuseModel` | string | `Lambert` | `Lambert` or `OrenNayar` (B2a); inline only |
| `sheen` | float | `0` | sheen weight `0..1` (B2b); `0` = no sheen; inline only |
| `sheenColor` | color | `1 1 1` | sheen reflectance, components clamped `[0, 1]` (B2b); inline only |
| `sheenRoughness` | float | `0.5` | sheen lobe width `0..1` (B2b); inline only |
| `coat` | float | `0` | coat weight `0..1` (B2b); `0` = no coat; inline only |
| `coatRoughness` | float | `0.1` | coat GGX roughness `0..1` (B2b); inline only |
| `coatIor` | float | `1.5` | coat IOR, clamped `[1, 4]` (B2b); inline only |
| `coatDarkening` | float | `0` | linear attenuation of the layers under the coat, `0..1` (B2b); inline only |
| `bump` | texture link | unlinked | base height map; red component; UV projection required (B3) |
| `bumpHeight` | float | `0` | signed base height scale in surface units; `0` disables (B3); inline only |
| `normal` | texture link | unlinked | tangent-space base normal map (B3) |
| `normalScale` | float | `1` | x/y normal-map decode scale (B3); inline only |
| `coatingBump` | texture link | unlinked | coating height map (B3) |
| `coatingBumpHeight` | float | `bumpHeight` | coating height scale (B3); inline only |
| `coatingNormal` | texture link | unlinked | coating tangent-space normal map (B3) |
| `coatingNormalScale` | float | `1` | coating x/y decode scale (B3); inline only |

Transmission behavior is specified in `../architecture/08-materials-
transmission.md` and summarized here: with `transmission > 0`, the bounce is
a weight-blend of the glass lobe (one Fresnel draw: mirror reflect or Snell
refract with `eta = 1/ior`) and the legacy hemisphere bounce; the sun
highlight uses `F0 = ((ior-1)/(ior+1))^2` and its diffuse term is scaled by
`1 - transmission`; segments inside the tracked medium pick up Beer
absorption `color^(t/depth)` (constant tint at `depth = 0`). Single-level
medium tracking; no nested dielectrics, rough refraction, or media items in
B1a.

B2a adds the `diffuseModel` choice (Lambert/Oren-Nayar) with smooth shading
normals on meshes. B2b adds two surface layers, both evaluated on the direct
sun like the base GGX lobe: a bounded grazing **sheen** lobe
(`sheen`/`sheenColor`/`sheenRoughness`) and a dielectric **coat** GGX lobe
(`coat`/`coatRoughness`/`coatIor`) whose `coatDarkening` linearly attenuates
every layer under it. Both default off, add no RNG draw, and keep the legacy
bounce direction. The full formulas, identity rules, and simplifications are
in `../architecture/11-sheen-coat.md`.

B3 adds shading-only bump and tangent-space normal maps for the base and
coating layers (`bump`/`bumpHeight`, `normal`/`normalScale`, and the
`coating*` pair). The tangent frame comes from the hit triangle's UV
derivatives; analytic shapes and UV-less meshes keep the geometric normal.
Detail maps sample linearly, a non-constant map must use UV projection, and a
flat or absent map is bit-identical to the pre-B3 output. The transport
integration and coat interaction are in
`../architecture/13-bump-normal-maps.md`.

Model behavior in the transport:

| Model | Diffuse lobe | Specular lobe | Bounce throughput |
|---|---|---|---|
| `Diffuse` | `albedo` | none | `albedo * 0.3` |
| `Metal` | none | conductor, `F0 = albedo` | `albedo` |
| `Specular` | `albedo` | dielectric, `F0 = specular` | `albedo * 0.3` |

The `0.3` bounce factor and the GGX/Smith-Schlick proxy are the Phase 1/2
transport, kept bit-for-bit for the CPU/GPU mirror. Phase 3 does not add a
new BRDF family, energy compensation, or multiple-scattering compensation.

The material buffer stores the **resolved** material, not the graph. Both
backends see exactly the same `PlanMaterial` after linked-wins evaluation.

## 3. Shape → material resolution

Shapes (`Sphere`, `Plane`, `MeshRef`) resolve in this order:

1. **Linked assignment:** a link into the shape's `material` channel whose
   source is a `Material` or `MaterialOverride` item. The link wins. The source
   channel must be `output`.
2. **Inline integer id:** `materialId` refers to a `Material` or
   `MaterialOverride` item id.
3. **Host-style material tag:** `materialTag` string names a `Material` item.
   This is the key the bridge writes on every `MeshRef`; it is a polygon-group
   tag in Host terms and resolves exactly like the older `material` name.
4. **Inline name:** `material` string names a `Material` item.
5. **Inline fallback:** no reference. The legacy shape channels are used:
   `color`, `roughness`, `metal`, and optional `specular`. `metal = true`
   becomes `Metal`; otherwise `roughness >= 1` becomes `Diffuse` and a
   smaller roughness becomes `Specular` with `F0 = specular` (default
   `0.05`). This reproduces the Phase 1/2 inline look exactly.

An explicit reference that cannot be resolved is an error. There is no
silent fallback from a misspelled material name.

`MaterialOverride` is the node-level override on that chain
(`46-host-shader-tree-integration.md` §16). It must link a base material into
its `material` input, and it replaces only the channels it authors; every
un-authored channel is inherited. An authored inline value clears the inherited
texture for that channel, and a disabled override passes the base through
unchanged. `resolve_material_node` walks the chain, so a shape sees the folded
result rather than a separate override layer.

### 3.1 Every shape has a material

The render projection guarantees an assignment for every renderable shape
(`Sphere`, `Plane`, `MeshRef`). `ensure_shape_materials` runs after the bridge
walk and:

- fills a missing `materialTag` from an existing `material` link,
  `materialId`, or `material` name, so the tag and the rendered assignment
  cannot disagree;
- links one shared neutral `Material` named `Default Material` into any shape
  with no assignment at all, then writes the matching tag.

The default is a real scene item, not an inline fallback: the Shader Tree, the
node graph, and the plan all see the same `Material` item and edge. The helper
is idempotent and portable (`src/core/material.cpp`), so a scene may run it
more than once without creating a second default or relinking an assigned
shape. A shape with a tag that names no `Material` still fails the plan
loudly; the helper never invents a material for a misspelling.

A mesh with more than one material is represented as more than one `MeshRef`
snapshot item, one per teto primitive group, each with its own `materialTag`
and `Material.output → MeshRef.material` link.

## 4. Texture nodes and the evaluator seam

Phase 3 ships four texture families behind one seam: resolve a node into a
`PlanTexture`, then evaluate it per hit. Every texture can drive the color
channels (`albedo`) or the scalar channels (`roughness`, `specular`); scalar
consumers read the evaluated texture's red component, so a scalar channel
(e.g. `{"type": "float", "v": 0.2}`) fills all three components. Image
intake, UV conventions, and mesh transforms are specified in
`13-image-textures.md`.

### `TexConstant`

| Channel | Type | Default |
|---|---|---|
| `value` | color/vec3/float | white |

Returns the constant value everywhere. It is also the scalar constant form:
`TexConstant.value` linked into `roughness` or `specular` resolves through the
normal linked-wins scalar path.

### `TexChecker`

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `colorA` | color/vec3/float | white | even parity color |
| `colorB` | color/vec3/float | black | odd parity color |
| `scale` | vec3/float | `1 1 1` | per-axis (or uniform) scale |
| `offset` | vec3/float | `0 0 0` | per-axis (or uniform) offset |
| `rotation` | vec3/float (degrees) | `0 0 0` | Euler XYZ (a scalar rotates around Y) |
| `projection` | string | `Object` | `Object` or `UV` |

### `TexNoise`

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `noiseType` | string | `Value` | `Value` plus the 35 Procedural names (see below; only `BoxNoise3d`/`CellNoise3d` are fitted) |
| `colorA` | color/vec3/float | black | value at noise 0 |
| `colorB` | color/vec3/float | white | value at noise 1 |
| `scale` | vec3/float | `1 1 1` | per-axis (or uniform) scale |
| `offset` | vec3/float | `0 0 0` | per-axis (or uniform) offset |
| `rotation` | vec3/float (degrees) | `0 0 0` | Euler XYZ (a scalar rotates around Y) |
| `octaves` | int | `4` | 1..8 fBm octaves |
| `lacunarity` | float | `2.0` | frequency multiplier per octave |
| `gain` | float | `0.5` | amplitude multiplier per octave (0..1) |
| `seed` | int | `0` | lattice seed |
| `cyclic` | bool | `false` | Procedural `b1` period slot; recognized but refused until a period contract exists |
| `projection` | string | `Object` | `Object` or `UV` |

### `TexImage`

| Channel | Type | Default | Meaning |
|---|---|---|---|
| `file` | string | required | image path (`.tga`, `.png`, `.jpg` or `.ppm`), resolved relative to the scene |
| `wrap` | string | `Repeat` | `Repeat` or `Clamp` |
| `colorSpace` | string | `sRGB` | `sRGB` (decode after bilinear) or `Linear` |
| `scale` | vec3/float | `1 1 1` | per-axis (or uniform) scale |
| `offset` | vec3/float | `0 0 0` | per-axis (or uniform) offset |
| `rotation` | vec3/float (degrees) | `0 0 0` | Euler XYZ (a scalar rotates around Y) |
| `projection` | string | `UV` | `UV` or `Object` |

The image is loaded once per authored path into `EnginePlan::images`; the
texture slot stores only the index. Sampling is bilinear with a top-left
origin, and `Repeat`/`Clamp` is applied per texel index. A missing file,
unsupported format, or malformed payload fails the plan. An invalid image
index falls back to `color_a`, while a structurally invalid image samples
magenta so the failure is visible.

`Value` is tetopath's own family: a quintic-interpolated value lattice mixed with
the public PCG u32 hash, summed as fBm and normalized by the amplitude sum.
It is deliberately not a claim of vendor/Procedural noise equivalence; the family
names form a closed list and unknown names fail the plan.

`BoxNoise3d` and `CellNoise3d` are the two fitted members of the Procedural-named
`_i1_vf2_f1_f1_b1_f1_` contract group (three-dimensional core, shared
octaves/lacunarity/gain/seed slots). They are reimplementations, not
transcriptions:

- `BoxNoise3d` samples the same PCG lattice as `Value` with **linear**
  interpolation, which is what gives a box-lattice noise its creased,
  box-shaped field.
- `CellNoise3d` returns one hash value per integer cell, constant inside the
  cell (the standard cellnoise definition). Octaves re-sample the cell at each
  frequency.

The 35 Procedural names are mapped at plan time to **nine contract groups**, one per
distinct mangled argument tail (the plan predicted eight; the 2026.6 re-check
found the separate `_i1_vf4_f1_f1_b1_f1_b1_` dents tail). `NoiseType` is the
group and `NoiseFamily` is the authored shader inside it. The group table is:

| `NoiseType` | mangling tail | members | count |
|---|---|---|---|
| `kNoiseProceduralCore3d` | `_i1_vf2_f1_f1_b1_f1_` | Box/Cell/Mod/VL Noise3d | 4 |
| `kNoiseProceduralCore4d` | `_i1_vf4_f1_f1_b1_f1_` | Box/Cell/Mod/VL Noise4d | 4 |
| `kNoiseProceduralDents` | `_i1_vf4_f1_f1_b1_f1_b1_` | DentsNoise | 1 |
| `kNoiseProceduralFbm` | `_i1_vf4_f1_b1_f1_b1_f1_f1_` | Fbm, Buya, RidgedMultifractal, DisplacedVoronoi3d/4d | 5 |
| `kNoiseProceduralBoolCore` | `_i1_vf4_f1_b1_f1_b1_` | CellVoronoi, NoiseNoise, TurbulenceNoise | 3 |
| `kNoiseProceduralVoronoi` | `_i1_vf4_f1_b1_f1_b1_i1_` | Voronoi | 1 |
| `kNoiseProceduralRamp` | `_i1_vf4_f1_b1_f1_b1_vf4_vf4_` | 13 ramp-pair shaders | 13 |
| `kNoiseProceduralRampExtra` | `_i1_vf4_f1_b1_f1_b1_vf4_vf4_f1_f1_` | Ober, Zada | 2 |
| `kNoiseProceduralRaw` | `_vf4_f1_f1_` | Electric, Gaseous | 2 |

The remaining 33 Procedural families are recognized at plan time and fail with
"recognized but not fitted yet" rather than a silent approximation; an unknown
name stays "unsupported". The `b1` `cyclic` slot is recognized and refused for
every family until a period contract exists. 4-D variants (`*Noise4d`) stay
unfitted with the rest of their group.

The contract grows one carrier block per texture, not one node type per shader:
`PlanTexture` stores the group (`noise_type`), the family (`noise_family`), two
`Vec4` parameter blocks (`noise_params_a/b`, slot meanings deliberately
unbound until the parity fit) and `noise_cyclic`. The host/kernel `Texture`
record grows from 112 B to **160 B** (three more `float4` lanes: two parameter
blocks and `noise_meta` = family + cyclic); `shader_contract.h` carries
`kTextureBytes` and both static asserts plus the manifest agree.

The name→group+family table is public as `kNoiseFamilies` in `material.h`; the
parser, the exhaustive mapping test, and
`tools/check_procedural_noise_contract.py` all read that one table. The audit script
cross-checks it against `procedural_shader_inventory.csv` (35 names, nine tails, the
fitted flag) and runs in `./build.sh --test`, so evidence and code cannot drift
silently.

Checker and noise evaluation, mirrored literally in CPU and Metal:

```text
q = p * scale
q = Rz(rot.z) * Ry(rot.y) * Rx(rot.x) * q
q = q + offset
checker: parity = int(floor(q.x)) + int(floor(q.y)) + int(floor(q.z))
         color = (parity & 1) ? colorB : colorA
noise:   n = fbm_value_noise(q, octaves, lacunarity, gain, seed)
         color = mix(colorA, colorB, n)
box:     n = fbm_box_lattice(q, octaves, lacunarity, gain, seed)
         color = mix(colorA, colorB, n)
cell:    n = fbm_cellnoise(q, octaves, lacunarity, gain, seed)
         color = mix(colorA, colorB, n)
```

`p` is the hit position in the owning mesh's object space (scene space for
analytic shapes). `MeshRef` bakes its placement into the mesh and carries the
inverse, so `Object` projection is a real per-object space. `UV` projection
uses the interpolated mesh texture coordinate `(u, v, 0)` instead; analytic
shapes have `(0,0)` and therefore no meaningful UV mapping. Plane hits pin the
plane-axis coordinate to the exact plane value on both backends, so a floor at
`y = 0` does not flip checker parity from float noise around the integer
boundary.

### Honesty list (Phase 3)

Supported texture nodes: `TexConstant`, `TexChecker`, `TexNoise`, `TexImage`.
Supported image formats: `.tga`, `.png`, `.jpg`/`.jpeg`, `.ppm`.
Supported noise families: `Value`, `BoxNoise3d`, `CellNoise3d`; all other Procedural
names are mapped to a group and refused as "recognized but not fitted yet".
Supported projections: `Object`, `UV`.
Supported wrap modes: `Repeat`, `Clamp`.
Supported color spaces: `sRGB`, `Linear`.
Supported material models: `Diffuse`, `Metal`, `Specular`.
Scalar texture targets: `roughness`, `specular` (any supported texture node).
Transmission (B1a, `../architecture/08-materials-transmission.md`):
`Specular` with inline `ior`/`transmission`/`transmissionColor`/
`transmissionDepth`/`fakeShadows`; perfect-specular glass lobe, single-level
medium tracking, binary fake shadows. Dispersion (B1b,
`../architecture/09-material-dispersion.md`): inline `dispersionMode`
(`Off`/`Abbe`/`Cauchy`)/`dispersion`/`dispersionScale`; 8 fixed wavelength
bands, Cauchy pair derived at plan time. B2a diffuse model: `Lambert` /
`OrenNayar` (inline only); `MeshRef.smoothShading` toggles smooth normals.
B2b surface layers (`../architecture/11-sheen-coat.md`): inline
`sheen`/`sheenColor`/`sheenRoughness` and
`coat`/`coatRoughness`/`coatIor`/`coatDarkening`; one tetopath-own grazing sheen
lobe, a dielectric GGX coat lobe, and linear coat darkening. B3 detail maps
(`../architecture/13-bump-normal-maps.md`): base and coating
`bump`/`normal` texture links with inline strengths/scales, UV tangent frame,
linear sampling, and a flat/absent map that is bit-identical to no detail.
Not yet: texture links into the transmission/dispersion/sheen/coat colour
channels, a separate fuzz layer, coat "affect roughness", rough (GGX)
refraction, nested dielectrics/priorities, `AbsorptionMedium` items, spectral
absorption, thin walls, SSS, object/world-space normal maps, and
channel-packed/mip-mapped maps.

Everything else fails the plan with an explicit message: unknown texture node
types, unknown noise families, out-of-range noise parameters, unknown
projections, unknown material models, broken links, a non-`Material` source
linked into `material`, and nested texture inputs (a link into a texture
node's own parameters). Phase 3 does **not** silently fall back to a
plausible constant.

Deferred to later phases: PNG/JPEG and embedded glTF images, mipmaps and
filter modes, alpha/coverage, channel-packed image maps, the remaining Procedural
families (recognized but unfitted), 4-D/time inputs, and material-layer
blending.

## 5. CPU / GPU contract

`build_engine_plan` resolves the graph once and produces:

- `EnginePlan::materials` — resolved `PlanMaterial` slots, deduplicated by
  value;
- `EnginePlan::images` — loaded image payloads, deduplicated by authored path;
- a material index on every `PlanSphere`, `PlanPlane`, and `PlanMesh`.

The CPU reference stores the index in its `Hit` and evaluates
`eval_material_albedo` / `eval_material_roughness` / `eval_material_specular`
with the hit's object-space position, interpolated UV, and the plan's image
table. The Metal kernel receives the same slots in a `Material` buffer
(binding 8), a deduped, integer-kind `Texture` table (binding 9), an
`ImageDesc` table (binding 13), and an `ImageTextures` argument buffer of
`texture2d<float>` handles (binding 14); each material carries `albedo_tex` /
`roughness_tex` / `specular_tex` indices (-1 means inline).
`Frame.material_count`, `Frame.texture_count`, and `Frame.image_count` bound
the lookups. `Texture.b.w` carries the noise contract group (0 `Value`, 1..9
the Procedural groups), `Texture.noise_meta.x` carries the authored family id,
`Texture.noise_a`/`noise_b` carry the two per-group parameter blocks, and
`Texture.extra` carries `(image, wrap, colorSpace, projection)`.

The texture evaluator is mirrored formula-for-formula, including the PCG
lattice hash, the float-precision transform order, bilinear sampling, wrap,
and sRGB decode, so noise and image samples agree without a tolerance hack.
The parity gate uses the showcase's rotated checker albedo plus noise/checker
roughness, and a textured cube with UV albedo, Object-space checker roughness,
linear/sRGB decode, and a baked non-uniform placement; hard checker and image
edges can still flip under float-vs-double rounding, so these cases are judged
by the same mean/outlier contract as silhouettes.

## Open questions

- Embedded glTF images; the current intake reads external TGA, PNG, JPEG or
  PPM files.
- Mipmaps, anisotropic filtering, and a sampler object instead of the
  closed `Repeat`/`Clamp` pair.
- Additional noise families from the Procedural ledger, one behavior at a time with a
  parity fit (`ModNoise3d`/`VLNoise3d` and the ramp families); the group
  contract, family id, and parameter block are already in place.
- Material graph layers/blending and AOV material IDs (Phase 4b; see
  `06-aov-pass-plan.md`).
