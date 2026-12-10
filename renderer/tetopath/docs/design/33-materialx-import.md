# 33 — MaterialX document import

**Status:** landed 2026-10-28; extended 2026-10-31 with the modern surface
families, constant graph folding, `tiledimage`/UV transforms, the N1/N2 detail
channels, material-level displacement/back-surface report rows, and a
shipped-example sweep. Pinned source tree, static Core + Format build, `.mtlx`
importer, strict catalog validation, File → Import Shader Library…, and
`materialx_smoke`.
**Sources:** `26-material-library.md` (catalog data contract, instancing,
Library tab), `19-proposed-integrations.md` §4–§9 (the native channel slice),
`32-integration-todo.md` (import entry points), the MaterialX 1.39.5
specification and `libraries/bxdf/standard_surface.mtlx` in the pinned source tree.

MaterialX is an authoring format, not a second renderer. This page defines the
one-way bridge: read a MaterialX document, map the supported surface material
slice into the existing `MaterialLibrary` JSON shape, and let the Library tab
instantiate ordinary scene nodes. Nothing in a `.mtlx` file is evaluated at
render time.

## 1. Dependency

- `third_party/MaterialX` is a fetched source tree pinned to **v1.39.5**
  (Apache-2.0, commit `7b64921`). It is source, not a runtime framework.
- `build.sh` configures that tree into `build/materialx` and builds only
  the static `MaterialXCore` and `MaterialXFormat` libraries. Shader
  generators (GLSL/OSL/MDL/MSL/Slang), OCIO/OIIO, the viewer, render tests,
  Python bindings, and the data library are off.
- Both include roots are required: the fetched tree's `source/` and the generated
  `build/materialx/source/` (`MaterialXCore/Generated.h`).
- A missing source tree or cmake is a loud build error with the exact
  `sh scripts/fetch_materialx.sh` / `brew install cmake` remedy. There is no
  silent fallback and no Homebrew MaterialX requirement.

The importer lives in `include/tetopath/materialx.h` and
`src/core/materialx.cpp`. It links into the CLI, the app, and the tests through
the same `CORE` object list as the rest of the portable core.

## 2. Entry points

```cpp
bool import_materialx_file(const std::string& path, MaterialLibrary* out,
                           std::string* err);
bool import_materialx_text(const std::string& xml,
                           const std::string& source_path,
                           MaterialLibrary* out, std::string* err);
```

Both replace `out` with a fresh catalog. On failure (`out` is never partially
written) they return `false` and set `err`:

- unreadable/invalid XML;
- a document with no material nodes;
- a catalog that fails the strict reader in `library.h`;
- any exception raised by MaterialX while reading or serializing.

`import_materialx_file` lets MaterialX resolve `<xi:include>` relative to the
document, serializes the resolved document back to XML, then reuses the text
path. That keeps includes, mapping, and validation on one implementation.

`import_materialx_text` sets the search path from `source_path`'s parent so
texture paths resolve the same way as a file import. `source_path` is identity
and asset resolution only; it does not have to exist.

## 3. Catalog identity

- `LibrarySource.file` is the document filename.
- `LibrarySource.importer` is `tetopath-materialx`.
- `LibrarySource.asset_mode` is `reference`: `TexImage.file` points at the
  resolved source path. There is no texture extraction or embedding step.
- Entry id is `<file-stem>/<material-name>`; duplicate names within one
  document get ` #2`, ` #3`, … in material order.
- `source_file`, `source_graph` (the shader node name), `source_graph_name`,
  and `source_root_type` preserve the authoring provenance.
- Every material node is emitted. A material whose surface shader is outside
  the supported slice (`standard_surface`, `open_pbr_surface`, `gltf_pbr`,
  `disney_principled`, `usd_preview_surface`) gets a neutral `Diffuse`
  fallback (albedo 0.5, roughness 0.5) plus an `unsupported.surfaceshader`
  report row; it is not dropped.

Items are local scene-shaped subgraphs: one `Material` root (id 1), then one
`TexImage` per referenced image. Links use local ids only. The completed entry
is serialized to JSON and re-read through `MaterialLibrary::parse_from_text`
before it is returned, so the importer cannot emit a shape the Library tab
would later reject.

### 3.1 Icons

A shader-library entry may carry its own preview icon. This is a tetopath
extension to the MaterialX document: the importer reads the first present
spelling on the material node —

```xml
<surfacematerial name="Steel" type="material" icon="icons/steel.png">
  <input name="surfaceshader" type="surfaceshader" nodename="SR_steel" />
</surfacematerial>
```

— also accepting `thumbnail="…"` or
`<input name="icon" type="filename" value="…">`. A relative path resolves
against the `.mtlx` document, exactly like a texture. The resolved absolute
path lands in `LibraryEntry.icon`; the Library row and Materials palette load
it directly instead of rendering a preview ball. A missing icon is recorded
under `unresolvedAssets` and the entry keeps `icon` empty, so the UI falls back
to the rendered preview rather than showing a broken image. An icon is display
metadata only: it never changes channels, links, instantiation, or the plan.

## 4. Surface mapping

The importer treats absent inputs as the MaterialX defaults and follows
connections through node-graph outputs and interface names. Four surface
families in addition to `standard_surface` share one mapping path, so their
value rules cannot drift.

### 4.1 Constant graph folding

A channel whose source reduces to constants becomes an inline value. The
supported reducers are:

- `constant` and `vector2` values;
- `add`, `subtract`, `multiply`, `divide`, `min`, `max`, `power`, `modulo`;
- `mix` (with a constant `mix`/`weight`), `clamp`, `invert`, `combine3`,
  `remap`, `smoothstep`;
- `abs`, `floor`, `ceil`, `round`, `sign`, `sqrt`, `exp`, `ln`, `sin`, `cos`,
  `tan`, `asin`, `acos`, `atan`, `fract`, `luminance`, `extract`, and
  `dotproduct`;
- `convert` and `normalize` pass-throughs.

Folding crosses `nodegraph` outputs and interface names, and scalar/colour
arithmetic is evaluated with the same rules the runtime would use. If a graph
contains no texture but cannot be folded (for example a procedural noise or a
non-constant factor), the channel keeps its inline/default value and is
recorded under `unsupported` — it is never silently resolved.

Texture selection is separate from constant folding. `resolve_texture_node`
walks through reducible wrappers and keeps an `image`/`tiledimage`:
`normalmap`; `mix` with a constant factor (factor 0 picks `bg`, 1 picks `fg`)
or a non-constant factor with exactly one textured branch; arithmetic with
exactly one textured branch; and `clamp`, `remap`, `smoothstep`, `invert`,
`convert`, `normalize`, `saturate`, `extract` (index 0), `separate3`, and
`separate2`. Modulation around the texture is kept as an approximation
row; two competing textures are not reducible and fall back with a row. One
texture slot per channel is a hard limit.

### 4.2 `standard_surface` mapping

| MaterialX input | tetopath target | Rule |
|---|---|---|
| `base` | `albedo` | scales `base_color` inline; a linked base weight is reported and ignored |
| `base_color` | `albedo` | colour, or an `image` linked to the channel |
| `metalness` | `model`, `albedo` | `>= 0.5` selects `Metal`; `0 < x < 0.5` is an approximation (dielectric threshold) |
| `specular_roughness` | `roughness` | scalar or image link |
| `specular` | `specular` | scalar dielectric F0 from IOR/weight, or image link; a linked image is sampled directly and reported as an approximation |
| `specular_color` | `specular` | folded into a scalar F0 tint (approximation) |
| `specular_IOR` | `ior` | clamped to 1–4 |
| `transmission` | `transmission` | direct |
| `transmission_color` | `transmissionColor` | direct Beer target |
| `transmission_depth` | `transmissionDepth` | direct |
| `transmission_extra_roughness` | `roughness` | folded into the inline roughness (approximation) |
| `sheen` | `sheen` | direct |
| `sheen_color` | `sheenColor` | direct |
| `sheen_roughness` | `sheenRoughness` | direct |
| `coat` | `coat` | direct |
| `coat_color` | `coatDarkening` | luminance folded into darkening (approximation) |
| `coat_roughness` | `coatRoughness` | direct |
| `coat_IOR` | `coatIor` | clamped to 1–4 |
| `diffuse_roughness` | `diffuseModel` + `diffuseRoughness` | non-zero selects `OrenNayar` and carries the magnitude 1:1 (2026-12-07) |
| `emission` | `emissionWeight` | scalar weight; folded only when every connected emission input is constant |
| `emission_color` | `emissionColor` | linear colour; a texture or procedural emission graph is reported and keeps the native default (N2 is inline-only) |
| `normal` | `normal` + `normalScale`, or `bump` + `bumpHeight` | an `image` directly, or an `image → normalmap` chain whose `scale` becomes `normalScale`; a `bump`/`heighttonormal` chain keeps its height texture and `scale` (N1), with the height-to-normal conversion approximated |
| `coat_normal` | `coatingNormal` + `coatingNormalScale`, or `coatingBump` + `coatingBumpHeight` | same rule for the coating layer |

### 4.3 Other surface families

`open_pbr_surface`, `gltf_pbr`, `disney_principled`, and
`usd_preview_surface` use the same native target channels with family-specific
input names and defaults. The MaterialX USD library spells its node category
`UsdPreviewSurface`; both that spelling and the lower-case id are accepted:

| Target | `open_pbr_surface` | `gltf_pbr` | `disney_principled` | `usd_preview_surface` |
|---|---|---|---|---|
| albedo | `base_color` × `base_weight` | `base_color` | `baseColor` | `diffuseColor` |
| metalness | `base_metalness` | `metallic` | `metallic` | `metallic` |
| specular F0 | `specular_weight`, `specular_color` | `specular`, `specular_color` | `specular`, `specularTint` | `useSpecularWorkflow`, `specularColor` |
| roughness | `specular_roughness` | `roughness` | `roughness` | `roughness` |
| IOR | `specular_ior` | `ior` | `ior` | `ior` |
| transmission | `transmission_weight` | `transmission` | `specTrans` | — |
| transmission colour/depth | `transmission_color`, `transmission_depth` | `attenuation_color`, `attenuation_distance` | — | — |
| sheen | `fuzz_weight`, `fuzz_color`, `fuzz_roughness` | weight derived from `sheen_color`; `sheen_roughness` | `sheen`, `sheenTint` | — |
| coat | `coat_weight`, `coat_color`, `coat_roughness`, `coat_ior` | `clearcoat`, `clearcoat_roughness` | `clearcoat`; `coatRoughness = 1 - clearcoatGloss` | `clearcoat`, `clearcoatRoughness` |
| diffuse model + roughness | `base_diffuse_roughness` → `diffuseModel` + `diffuseRoughness` | `diffuse_roughness` → `diffuseModel` + `diffuseRoughness` | — | — |
| normal | `geometry_normal`; `geometry_coat_normal` | `normal`; `clearcoat_normal` | — | `normal` |
| emission | `emission_luminance`, `emission_color` | `emissive`, `emissive_strength` | — | `emissiveColor` (unit weight) |
| dispersion | `transmission_dispersion_scale` + `_abbe_number` → native `dispersionMode=Abbe`, `dispersion`, `dispersionScale` | `dispersion` is reported (no equivalent) | — | — |

Family-specific rules are reported as approximations when they fire:

- OpenPBR maps `transmission_dispersion_abbe_number` to the native Abbe
  `dispersion` channel and `transmission_dispersion_scale` to
  `dispersionScale`. The channel is only emitted when both are positive.
- glTF's `attenuation_color`/`attenuation_distance` become
  `transmissionColor`/`transmissionDepth` only when `transmission > 0`; the
  mapping is a Beer-law approximation. Its sheen weight is the largest
  `sheen_color` component.
- Disney's `sheenTint` and `specularTint` blend white with `baseColor`;
  `coatRoughness` is `1 - clearcoatGloss`. Both are approximations.
- UsdPreviewSurface's `useSpecularWorkflow = 1` maps `specularColor` to a
  scalar dielectric F0 instead of deriving F0 from the IOR.

Model selection is deterministic for every family:

1. `metalness >= 0.5` → `Metal`;
2. otherwise `transmission > 0` or `specular > 0` → `Specular`;
3. otherwise → `Diffuse`.

## 5. Textures

An `image` or `tiledimage` node becomes one `TexImage`:

| Source | `TexImage` channel |
|---|---|
| `file` value | `file` — `fileprefix` and inherited filename resolvers are applied first, existing files become absolute under the document search path, and remaining paths resolve against the document directory and are lexically normalized |
| projection | `UV` (only UV0 is supported) |
| `uaddressmode` + `vaddressmode` on `image` | `wrap`: `Clamp` only when both axes clamp, otherwise `Repeat`; `tiledimage` is always `Repeat` |
| `uvtiling` on `tiledimage` | `scale` (x, y), composed with the `texcoord` chain |
| `uvoffset` on `tiledimage` | `offset` (x, y), negated because MaterialX subtracts it |
| a constant `multiply`/`divide`/`add`/`subtract` on the `texcoord` chain | `scale` and/or `offset`, when the other branch is a constant `vector2`/scalar |
| a constant `rotate2d` on the `texcoord` chain | `rotation.z` = `-amount` (MaterialX rotates the opposite way) |
| a pivot-free SRT `place2d` | `scale` = `1/scale`, `rotation.z` = `-rotate`, `offset` = `-offset` |
| `colorspace` on the file input or image | `colorSpace`: `sRGB` for `srgb` / `srgb_texture`, otherwise `Linear` |

Rules and reports:

- An image with no `file`, or a file containing an unresolved `<…>` token, is
  skipped with an `approximation`.
- A path that does not exist on disk is kept (the catalog is a reference) and
  recorded under `unresolvedAssets`; the Library tab shows it as missing.
- A non-UV0 `texcoord` is reported and sampled as UV0.
- A colour texture with no colorspace is reported and sampled as linear.
- Repeated `image` nodes with the same name and colour/data role share one
  `TexImage`.
- `normalmap` is folded into the tangent-space normal texture; its scale is
  preserved as `normalScale`, while texture-space inputs and the node itself
  are reported as approximations.
- `bump` and `heighttonormal` are folded into the native bump slot: the height
  image links to `bump` and `scale` becomes `bumpHeight`. The exact
  height-to-normal conversion differs and is reported as an approximation.
- The UV chain is folded into tetopath's one transform (`q = Rz * (p * scale) +
  offset`). Constant multiply/divide/add/subtract, `rotate2d`, and a
  pivot-free SRT `place2d` are exact. A `place2d` with a pivot or TRS order, a
  non-uniform scale after rotation, or any non-constant chain is reported and
  sampled as UV0; `realworldimagesize`/`realworldtilesize` are reported and
  ignored.
- A texture reached through a reducible graph (section 4.1) keeps its
  `TexImage`; modulation that cannot be represented is reported as an
  approximation, and two competing textures are not reduced.
- Any other connected node category has no native consumer: the input falls
  back to its inline value and is recorded under `unsupported`.

## 6. Honest report rows

Every approximation, unsupported feature, and unresolved asset is an entry
report row (`name`, `feature`, `reason`) that the Library panel already
surfaces. The importer never silently changes a channel.

The curated `standard_surface` set is:

- `opacity` (no coverage channel, N3);
- `thin_walled` (no thin-wall transmission mode, N4);
- all `subsurface_*`, `transmission_scatter*` (no SSS/media, N7);
- `transmission_dispersion` (no equivalent Cauchy/Abbe mode);
- `specular_anisotropy`, `specular_rotation`, `coat_anisotropy`,
  `coat_rotation` (no anisotropic lobe, N6);
- `coat_affect_color`, `coat_affect_roughness` (no coat coupling);
- `thin_film_thickness`, `thin_film_IOR` (no thin-film interference, N5).

The other families add their own rows under the family name:

- `open_pbr_surface`: geometry opacity/thin-wall, subsurface, participating
  media, specular/coat roughness anisotropy, thin film, and `coat_darkening`
  (only `coat_color` tint maps to the native darkening);
- `gltf_pbr`: alpha/alpha mode/cutoff, occlusion, iridescence, anisotropy,
  dispersion, thickness;
- `disney_principled`: anisotropy, subsurface and subsurface distance;
- `usd_preview_surface`: opacity/opacity mode/threshold, occlusion,
  displacement.

Emission is inline-only (N2). A constant emission graph maps to
`emissionWeight`/`emissionColor`; a texture or non-constant emission graph has
no native slot, so the channel keeps its default and reports
`<family>.emission*` under `unsupported`.

Only meaningful values report: a non-default scalar/bool, a non-white colour,
or any connection. An input left at its default does not create noise.
Mapping loss that is not an unsupported feature (for example folded tints,
`1 - gloss`, or attenuation) is an `approximation` row instead.

A mapped scalar or colour channel with no texture slot (for example
`metalness`, `transmission`, `sheen_color`, or `specular_color`) that is
connected to a graph which neither folds to a constant nor resolves to a
supported texture keeps its default and adds an `unsupported` row named
`<family>.<input>`. Texture-connected scalar channels are therefore visible,
not silently dropped.

The material node itself has two shader slots outside the surface mapping, and
both are reported rather than dropped:

- `displacementshader` → `material.displacementshader`. A native `Displacement`
  wrapper exists, but the plan accepts only procedural height fields and
  rejects image displacement after mesh construction. A conventional MaterialX
  image height map therefore cannot become a native displacement chain without
  claiming a result the renderer does not produce; the surface still imports
  with its channels. A constant displacement shader and a `mix` of displacement
  shaders report the same feature with their specific reason.
- `backsurfaceshader` → `material.backsurfaceshader`. tetopath has no
  back-surface shading path, so only the front `surfaceshader` is imported.

## 7. App path

`File → Import Shader Library…` accepts `.mtlx` alongside `.orbx` and library
`.json`. The `.mtlx` path runs the C++ importer on a background queue,
serializes the validated catalog, and merges it into the session catalog
through the existing `loadLibraryText` path. That means:

- the Library tab, search/filter, status badges, thumbnails, drag-drop
  assignment, and add/add-missing actions work unchanged; an imported
  `LibraryEntry.icon` is used as-is and bypasses the rendered-preview job;
- the importer's source identity, approximations, unsupported rows, and
  missing assets show up exactly as for an `.orbx` library;
- a failed import leaves the current catalog untouched and shows the error.

`.mtlx` is a material library, not a scene: it is not accepted by
`File → Import Scene…` or the scene-file drop.

## 8. Gates

`tests/materialx_smoke.cpp` reads
`tests/fixtures/materialx_import.mtlx`,
`tests/fixtures/materialx_surfaces.mtlx`, and
`tests/fixtures/materialx_details.mtlx` and pins (310 checks):

- all four base-fixture materials import, with stable `<stem>/<name>` ids;
- Metal model selection, albedo, roughness, dielectric F0, and IOR;
- image → `TexImage` files resolved relative to the document, sRGB
  colorspace, roughness/normal links, and `normalScale`;
- transmission channels and the Specular model;
- an unsupported shader becomes a reported Diffuse fallback, not a dropped
  entry;
- a document icon resolves against the `.mtlx` directory and survives the
  catalog round-trip; a missing icon is reported and leaves `icon` empty so
  the rendered-preview fallback applies;
- constant emission maps to `emissionWeight`/`emissionColor`; a texture
  emission graph is reported and keeps the native default, and missing
  textures become `unresolvedAssets`;
- constant colour and scalar arithmetic folds through node-graph outputs,
  including a folded metalness selecting `Metal`;
- a connected scalar channel with no texture slot (texture-linked metalness)
  keeps its default and reports `unsupported`, instead of silently changing
  the model;
- a constant `mix` factor picks exactly the expected image texture;
- `tiledimage` resolves its file, applies `fileprefix`, and carries
  `uvtiling`/`uvoffset` as `TexImage.scale`/`offset` (the offset sign is
  inverted to match MaterialX's subtract order);
- constant `multiply`/`add`, `rotate2d`, and pivot-free SRT `place2d` chains
  compose into `TexImage.scale`/`rotation`/`offset`;
- `bump` and `heighttonormal` keep their height texture and scale as the native
  `bump`/`bumpHeight`; the bump graph does not claim the normal slot;
- `open_pbr_surface`, `gltf_pbr`, `disney_principled`, and
  `usd_preview_surface` map their native channels, including OpenPBR Abbe
  dispersion, glTF derived sheen and clearcoat, Disney gloss→roughness, and
  UsdPreviewSurface's specular workflow (the fixture uses the real
  `UsdPreviewSurface` category spelling);
- the catalog round-trips through the strict reader and a texture-free entry
  instantiates and resolves through `PlanMaterial`;
- a material-level `displacementshader` imports its surface channels, invents
  no native displacement link, and reports `material.displacementshader`;
- a `backsurfaceshader` imports the front surface and reports
  `material.backsurfaceshader`;
- the pinned tree's `third_party/MaterialX/resources/Materials/Examples`
  library (50 documents, 73 entries) imports document by document, emits at
  least one entry each, and every entry instantiates and resolves through
  `PlanMaterial`; the sweep covers `standard_surface`, `open_pbr_surface`,
  `gltf_pbr`, `disney_principled`, and `UsdPreviewSurface`;
- the pinned `TestSuite/pbrlib/displacement/displaced_material.mtlx` imports
  both materials and reports `material.displacementshader` on each;
- malformed XML is rejected and leaves the output catalog untouched.

The Teto Shader Tree/Library scan reads `library/matx` recursively, skipping
`TestSuite` and `Lights` plus `_`-prefixed files, so example materials under
`Materials/Examples` are importable. That local tree is a reference mirror and
is not tracked; the gate uses the same example set from the pinned source tree
(`third_party/MaterialX/resources/Materials/Examples`), so a clean checkout
still exercises the real-library path. `build.sh` builds the smoke test with
the static MaterialX libraries and runs it in `--test`.

## 9. Limits

- No MaterialX runtime evaluation, no `MaterialXGenShader` output, and no
  second shader language. The renderer sees ordinary tetopath materials.
- `standard_surface`, `open_pbr_surface`, `gltf_pbr`, `disney_principled`,
  and `usd_preview_surface` are mapped. `surface` and other shader categories
  get the reported fallback.
- Graph folding is constant-only. Procedural noise/ramp/surface graphs with no
  texture keep their inline value and report `unsupported`.
- One texture per channel. A graph with two competing textures is not
  reducible and falls back with a row.
- Only UV0; no triplanar/object projections or procedural source graphs. A
  `place2d` with a pivot/TRS order and non-constant UV chains are approximated
  as UV0.
- Emission is inline-only. A texture emission graph keeps the native default
  and reports the channel; it does not create an emission texture slot.
- Bump maps use the native height-to-normal approximation; the MaterialX
  height-to-normal formula is not reproduced exactly.
- Material displacement and back-surface shaders do not map: the surface
  imports without them and the material slot is reported. Image height fields
  are not replaced with a bump or a procedural displacement guess.
- Textures are references, not extracted assets. A catalog moved without its
  textures stays honest as "missing asset" rather than silently rendering a
  constant.
- Material-channel gaps remain the N3–N7 work in
  `19-proposed-integrations.md`; this importer reports them but does not
  close them.
