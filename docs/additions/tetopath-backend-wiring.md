# tetopath backend wiring: what is left

Companion note to [tetopath-live-renderer.md](tetopath-live-renderer.md),
written 2026-12-03 on branch `m2-osl-authoring` while reviewing the packet
and Preview against tetopath's headers. It records the gaps found; it is not
a spec and does not change the plan of record.

**Legend:** **A** = both engines have the feature and the packet/app does not
wire it yet. **B** = tetopath has it and Operandi has no data or UI for it.
**C** = Operandi has it and tetopath cannot draw it (the capability panel
reports these).

## A. Both sides have it; wiring is missing

| Feature | Operandi source | tetopath target | Notes |
|---|---|---|---|
| Specular F0 | `Input::SpecularIorLevel` | `Material.specular` | **Fixed 2026-12-03:** constants now use `operandi_core::material::specular_reflectance` (0.5 → 0.04, default material included). **2026-12-13:** a Checker/Noise amount folds zone by zone through the same curve and links into tetopath's `specular` texture (a noise blending amounts over 50 % interpolates in F0, which the report states). An image on the input is still reported and the constant F0 stays, because tetopath samples a `specular` texture directly as F0 and its links cannot remap an amount. For a transmissive surface tetopath derives F0 from `ior` instead. |
| Ray depth budgets | `Settings.rays.depths` | `maxDiffuseDepth`, `maxGlossyDepth`, `maxSpecularDepth` | **Fixed 2026-12-03:** each budget is written and capped by `maxDepth` (as Cycles never takes more bounces than the total); tetopath inherits `maxDepth` for an absent per-lobe value. |
| Maximum Radiance | `Settings.rays.max_radiance` | `giClamp`, `giClampValue` | **Fixed 2026-12-03:** a value above 0 turns the clamp on; 0 turns it off. Both clamp indirect radiance, not direct light. |
| World Lights Diffuse | `Settings.world_lights_diffuse` | clear the Indirect bit of every `SkyLight.aspects` | **Fixed 2026-12-03:** off clears bit 1 (indirect) on every sky item, which is what Cycles' `world_hidden_from_diffuse` does; an aspect no layer claims is black. |
| Lens Distortion | `CameraSettings.lens_distortion` | `Camera.lensDistortion` | **Fixed 2026-12-03:** the camera item's -1..1 value is sent 1:1 (0 writes no channel); an out-of-range value clamps and reports. Cycles still ignores it. |
| Round edges | `RenderShader.rounded_edge` (the material's Rounded Edge Width, in metres) | `roundEdges`, `roundEdgesRoundness` | **Fixed 2026-12-03:** the metre width is written 1:1 when non-zero (0 writes no channel, both sides keep sharp edges); roundness is fixed at 1 (a full round) because Operandi has no roundness control. The same width drives Cycles' Bevel normal. |
| Coat darkening | `MaterialChannels.openpbr.coat_darkening` (carried on `Principled`/`RenderShader`) | `coatDarkening` | **Fixed 2026-12-03:** the OpenPBR value is written 1:1 (linear, both engines' `1 − coat·darkening`). Cycles always darkens (OPM-Q10), so 1 matches it; a value below 1 renders darker in tetopath than in Cycles. |
| Film back | `CameraSettings.film_width` | `Camera.filmWidth` | **Fixed 2026-12-03:** the camera item's own width, not the old 36 mm constant. The View still fixes the picture. |
| Diffuse model | `Input::DiffuseRoughness` | `diffuseModel` + `diffuseRoughness` | **Fixed 2026-12-07 (W3):** tetopath's Oren-Nayar has its own inline `diffuseRoughness` (0..1, absent keeps the old glossy fallback), so a non-zero Diffuse Roughness selects `OrenNayar` and carries the magnitude without changing the glossy lobe. A texture/noded input is still reported because the channel is inline-only. |
| Coat IOR | `Input::CoatIor` | `coatIor` | **Fixed 2026-12-03:** the constant is written 1:1 (both default 1.5); a value outside tetopath's 1..4 clamps and is reported. |
| Sheen tint | `Input::SheenTint` | `sheenColor` | **Fixed 2026-12-03:** Cycles' Sheen Tint and tetopath's `sheenColor` are both a colour multiplied into the sheen lobe; written 1:1 (white default). |
| Coat tint | `Input::CoatTint` | no channel | **Fixed 2026-12-03:** a non-white tint with a coat on is reported; tetopath's coat stays clear. |
| Dispersion | `Input::DispersionScale`, `Input::DispersionAbbe` | `dispersionMode`, `dispersion`, `dispersionScale` | **Fixed 2026-12-03:** a non-zero scale writes Abbe mode with the same Abbe number and scale (Cycles' two Principled sockets are OpenPBR's, OPM-Q02). tetopath resolves them to a Cauchy pair at plan time. |
| AOVs / Render Output passes | `Settings.passes`, `Settings.values` | `OtConfig.aov_mask` + `OtCallbacks.on_aov` | **Fixed 2026-12-05 (ABI v4, Q2):** one `OtAov` per requested pass after the beauty film, copied by the host into `Message::Aov`. The Preview fills `Settings.passes`/`values` from the scene's Render Outputs; Depth, Normal and Diffuse Color map to tetopath's depth/normal/albedo mask, and the rest (light passes, AO, UV, cryptomatte, material groups, values) are named in the packet report. The final image carries the planes as Cycles passes and Preview Save Image writes the supported outputs beside the picture. |
| Denoise | `Settings.denoise`, `Settings.denoise_method` | `Denoise` post layer + `SupervisorStatus.denoise` | **Fixed 2026-12-05:** the packet emits one `Denoise` post layer with `auto`/`oidn`/`atrous`/`metalfx`; `auto`/`oidn` use OIDN when built and the bilateral floor otherwise. `OtStatus.denoise` (ABI v3) names what ran or the fallback, and the bridge asks tetopath for the post stack's linear film (`post_linear_film`), so the Preview draws the denoised result with its own tone map. Raw AOVs and file output stay un-denoised. |
| Light groups | `Settings.light_groups`, `SceneLight.lightgroup` | `PlanLight.collection` + group AOVs | **Partly fixed 2026-12-05 (Q4):** a light's LP-22 group name (`lpe_label`) reaches tetopath's `group` channel, which a Light Group item matches to scale or switch it. tetopath has no per-group AOV channel, so `Settings.light_groups` is still reported rather than silently dropped. |
| Light linking | `SceneLight.light_membership`, `RenderMesh.light_set`, `RenderSdf.light_set` | `PlanLight.include`/`exclude` (object names) | **Fixed 2026-12-05 (Q5):** each light's receiver-set mask becomes the shorter of the include/exclude comma lists of packet object names (`meshN`, `sdfN`); a mask that lights nothing excludes every receiver. tetopath's Metal transport refuses linked lights, so a Metal preview renders the packet on the CPU and the report says so. Per-object Receive Shadows has no channel and is reported. |
| Displacement | `RenderShader.displacement` | `PlanMaterial.displacement_*` | **Fixed 2026-12-04:** a Checker/Noise height writes `displacementAmount` (the Displacement Distance) and `displacementZero` 0, with each zone folded to its height so the plan-time bake reads the same offset. **2026-12-13:** a plain image height (through `LUMA`, no remap) does the same — tetopath loads the displacement image into the plan table before the bake (deduped by path on the full load) and reads its red channel, which the report states; a greyscale height map is exact. Stacked layers, nodes and remapped images are reported, and a zone outside −1..1 is reported because the bake has no clamp. |
| Film scale | `RenderSettings.film_scale` | `Config.film_scale` | **Fixed 2026-12-04:** the Render item stores 1, 2 or 4 (the Kernel palette edits it) and the app sends it; the output stays the picture size and the CPU-oracle test pins a 2× render. Cycles renders at 1. |
| Adaptive gate | `Settings.adaptive_threshold` (the Preview's Noise Threshold) | `adaptive`, `adaptiveStrength`, `adaptiveMinSamples` | **Fixed 2026-12-04:** decided that both thresholds are a relative standard error of the pixel mean, so the Preview's value is sent 1:1; 0 turns the gate off and keeps tetopath's own 0.33 strength. The Render item's `adaptive_min_samples` (new) is sent as `adaptiveMinSamples`. |
| Lamps only | `Settings.lamps_only` | `Material.emissionWeight` | **Fixed 2026-12-05 (Q6):** tetopath has no separate light-sampling switch, so the plan filter zeroes the emission weight of every emissive surface (it would otherwise light the scene through NEE, which lamps-only rules out) and the report says so. The unshadowed helper render itself is still Cycles-only. |

Already handled, not gaps: `Settings.time_limit` (preview.rs stops at the
deadline), `Settings.rays.max_bounces` (`maxDepth`), `Settings.samples`
(`spp`), `Settings.threads` (Metal uses the GPU; no CPU thread knob),
`Settings.dicing_rate` (Operandi subdivides CPU-side before `RenderMesh`),
and `Settings.region` (tetopath's R5 region is a display update, not a
render region). P1 (2026-12-05) confirmed the mesh boundary: the packet
writes the render-level triangles with `subdivisionLevel` 0, keeps
per-corner UV/normal indices (seams), and sends normals to world space by
the inverse transpose; `packet.rs` tests lock all three.

## B. tetopath has it; Operandi has no data/UI

- **Camera:** none open. Aperture aspect/roundedness/edge, central
  obstruction, pixel aspect, perspective correction, optical vignette
  distance/scale and the Seidel gate plus four coefficients are on
  `CameraSettings` and wired (2026-12-04); Iris Blades/Rotation and Lens
  Distortion were already wired. Cycles ignores the lens-shape rows.
- **Lights:** exposure (EV), shadow samples/softness/bias, two-sided area
  emission and the Key/Fill/Rim/Practical/Other role are on
  `LightSettings` and wired (2026-12-04). Bounce cards are still open
  (`PlanLight.bounce_card`, no Operandi row), and tetopath's extra `Sun`
  role has no Operandi counterpart.
- **Material:** none open; round edges and coat darkening are wired
  (2026-12-03). There is no roundness control in Operandi, so tetopath
  always gets the full round.
- **Kernel:** the Neural radiance cache only; path termination power,
  adaptive minimum samples and ray-cone filtering are wired (2026-12-04).
- **Film:** the motion AOV; `film_scale` is wired (2026-12-04).
- **Environment:** background visibility/intensity/colour and the horizon
  channel. Operandi has layer visibility and intensity but no separate
  background switch.

`maxSubdivisionLevel` is not a gap: Operandi evaluates subdivision before
building `RenderMesh`, so tetopath receives final triangles.

## C. Operandi has it; tetopath cannot draw it

- Materials: thin film, subsurface, anisotropy, specular tint, a metallic
  mix, arbitrary shader node graphs (a tetopath-native graph imports and
  writes back verbatim; a Cycles node graph has no equivalent translation),
  an image on Specular Ior Level (Checker/Noise amounts fold to F0 since
  2026-12-13), OSL `pattern` programs (tetopath's plan refuses a pattern as
  a surface until shader-group connections exist; `surface`/`closure` bind).
- Geometry: displacement of a stacked or blended layer, and an image height
  through a remap/gamma/mix (a plain image height bakes since 2026-12-13).
- Lights: portal (it guides world sampling in Cycles; tetopath has no
  portal sampling), IES/photometric profiles and light gobos (no angular
  profile or cookie on `PlanLight`), dome, cylinder and mesh lights.
- Cameras: Spherical/Cylindrical panorama (no panoramic projection in
  either backend's camera ray generation).
- Film: a transparent (alpha) film; the ABI film is RGB only.
- Transparency: a constant Transparent/Glass layer maps to transmission;
  a node-driven amount and frosted-glass roughness
  (tetopath's transmission is smooth) are reported.
- Render Outputs beyond Depth, Shading/Geometric Normal and Diffuse Color:
  tetopath produces material/noise/motion/position/volume passes, but none
  is the quantity an Operandi pass names (segment colour, sample count,
  object-space coordinates), so they stay unrequested rather than mislabelled.
  Material-value outputs have no tetopath channel at all.
- Region rendering: removed from the Render window in the hard fork
  (2026-12-09) because tetopath renders the whole picture; the still
  refuses a saved region by name. Tetopath's supervisor region is a display
  update, not a render region.
- Light-group passes: a light's group name reaches tetopath's Light Group
  items, but there is no per-group AOV channel.
- Environment stacks: a single full-opacity equirectangular image, and the
  gradient kinds, are drawn; more than one image layer, light probes and
  blended/inverted/tilted images fall back to the gradient with a reason
  (one HDRI slot per SkyLight; a baked composite is future work).

These stay in the capability panel's "Not supported yet" list. Each is an
engine (tetopath) feature, not a packet wiring gap: the packet already
reports them by name instead of drawing them wrong.

## Suggested order

1. **Ray depths, Maximum Radiance, World Lights Diffuse** — done 2026-12-03.
2. **Coat IOR, sheen tint, dispersion** — done 2026-12-03. Diffuse model
   done 2026-12-07 (tetopath's own `diffuseRoughness`).
3. **AOV delivery** — ABI v4 (v3 carried the denoise status); unlocks Render
   Output passes and light groups.
4. **Denoise** — done 2026-12-05: both arms, the status line across ABI v3,
   the linear post film (so the filter reaches the picture, not just the
   engine's display bytes), and the comparison probe. OIDN still needs a
   build with `third_party/oidn`.
5. **Displacement** — procedural done 2026-12-04; plain image displacement
   done 2026-12-13 (the plan loads the displacement image before the bake).
6. **Light groups / linking** — done 2026-12-05: group names reach
   `PlanLight.collection` (group AOVs stay unsupported and reported) and a
   light's receiver-set mask becomes object-name include/exclude lists
   (CPU-only; a Metal preview falls back and says so).
