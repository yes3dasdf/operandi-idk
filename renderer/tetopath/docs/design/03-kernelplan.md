# 03 — Metal kernel plan (Phase 3 materials, Phase 4b AOVs, Phase 4c adaptive)

**Status:** implemented 2026-10-27 for the beauty transport (analytic + mesh
path, progressive passes), the fused AOV pass outputs, the adaptive
sample-count gate, and image-texture sampling. Both entry points are native MSL
since 2026-10-28: `resolve_film` moved from the (now archived) GLSL/SPIR-V seam
into `src/gpu/kernels.metal`. Bindings 10/11, binding 12, bindings 13/14,
`Frame.aov_mask`, `Frame.adaptive`, and `Frame.image_count` are in the build;
the CPU reference mirrors the same loop.
**Sources:** `architecture/05-render-core.md` (contract-first method),
`the external observation archive (01-kernel-archive.md)` and `the external observation archive (03-kernel-contract.md)`
(buffer-contract and mode evidence), `06-aov-pass-plan.md` (pass output
contract), `08-adaptive-sampling.md` (variance gate and count map), our own
Phase 1 CPU reference in `src/core/render.cpp`.

This page is the frozen contract between the host and the GPU. Implementation
lives in `src/gpu/kernels.metal` (device code) and `src/gpu/device.mm` (host);
the two struct definitions must change together — both sides carry
`static_assert`s on their sizes.

## 1. Stage plan

Phase 2 shipped **one fused kernel** per sample pass; Phase 3 keeps that shape
and adds resolved material slots as an input buffer. The documented stage
boundaries are kept as function seams so later phase work can split them
without changing the buffer contract.

| Stage | Where | Responsibility |
|---|---|---|
| `gen_primary` | `render_sample` | pixel jitter → thin-lens ray |
| `intersect` | `ray_sphere` / `ray_plane` / `ray_mesh` | closest hit: analytic sphere, plane, flattened BVH |
| `shade` | `eval_texture` + `sun_brdf` | per-hit albedo plus scalar roughness/F0 (constant/checker/noise/image) and the Lambert/GGX model |
| `direct_light` | `occluded` + `render_sample` | full-visibility sun shadow ray over spheres, planes, and meshes |
| `pass_output` | `render_sample` | optional normal/depth/material/albedo at the primary hit |
| `accumulate` | `render_sample` | per-pixel sum into the film and AOV buffers |
| `resolve_film` | `resolve_film` (native MSL) | divide the accumulation buffer by the sample count into a linear film |
| `resolve_aovs` | host (`src/core/aov.cpp`) | normal normalize, depth/albedo divide, material first-hit |
| `post` | host (`src/core/post.cpp`) | Phase 4: layers → exposure/display → dither → quantize; no tonemap in the kernel |

One thread owns one pixel for the whole kernel. The film buffer therefore
needs no atomics: each `thread_position_in_grid` writes a unique `(x,y)`.

## 2. Entry point and bindings

```metal
kernel void render_sample(constant const Frame &f [[buffer(0)]],
                          device const Sphere *spheres [[buffer(1)]],
                          device const Plane  *planes  [[buffer(2)]],
                          device const Tri    *tris    [[buffer(3)]],
                          device const Node   *nodes   [[buffer(4)]],
                          device const int    *order   [[buffer(5)]],
                          device const MeshRef*meshes  [[buffer(6)]],
                          device float        *accum   [[buffer(7)]],
                          device const Material*materials [[buffer(8)]],
                          device const Texture *textures  [[buffer(9)]],
                          device float4       *aov_geometry [[buffer(10)]],  // xyz normal, w depth
                          device float4       *aov_surface  [[buffer(11)]],  // rgb albedo, w material id
                          device float4       *adaptive_state [[buffer(12)]], // sum L, sum L^2, count, converged
                          device const ImageDesc *images [[buffer(13)]],      // width/height
                          constant ImageTextures &image_textures [[buffer(14)]], // texture2d<float>[64]
                          uint2 gid [[thread_position_in_grid]]);
```

Bindings 13 and 14 are the image-texture extension: one `ImageDesc` per
`EnginePlan::images` entry and a tier-1 argument buffer holding one
`texture2d<float>` per image (`TETOPATH_MAX_IMAGES = 64`; contract version 4).
`Texture.extra.x` is the image index; the host binds 16-byte dummies when the
plan has no images, and the kernel returns the texture's inline color when the
index is out of range. The caustic trace uses the same pair at bindings 10/11.
`ImageDesc.offset` is reserved; the pixel stream is gone. Sampling uses an MSL
`constexpr sampler` at explicit `level(0)`; the CPU manual bilinear path stays
the oracle (`13-image-textures.md` §6–§7).

Bindings 10 and 11 are the Phase 4b AOV extension. The host always binds
them; when the corresponding mask bits are clear it binds a 16-byte dummy,
and the kernel reads `Frame.aov_mask` before touching either pointer. The
kernel never dereferences an unrequested AOV buffer.

Binding 12 is the Phase 4c adaptive-sampling state. It is one `float4` per
pixel (`x` sum of luminance, `y` sum of squared luminance, `z` sample count,
`w` converged flag). The host binds a dummy when the gate is inactive and the
kernel checks `Frame.adaptive.x` before touching it. See
`08-adaptive-sampling.md`.

Dispatch is full-frame, 16×16 threads per group, `dispatchThreads` (non-uniform
groups). `Frame` is passed with `setBytes`; the scene arrays are shared
`MTLBuffer`s owned by the call.

### 2.1 Film resolve entry (native MSL)

`resolve_film` is declared beside the transport kernel in
`src/gpu/kernels.metal` and uses direct `[[buffer(n)]]` indices. The host binds
the indices recorded in `build/shader_manifest.json`; there is no descriptor
set or reflection hop (the former GLSL/SPIR-V authoring is archived under
`archive/spv/`).

| Set/binding | Resource | MSL index | Role |
|---:|---|---:|---|
| 0/0 | `FilmFrame` | 0 | `width`, `height`, `sample_count`, `adaptive`, `film_stride` (32 bytes) |
| 0/1 | `float4` | 1 | adaptive state (`float4`/pixel, `z` = count); 16-byte dummy when off |
| 0/2 | `float` | 2 | resolved linear film (3 floats/pixel) |
| 0/3 | `float` | 3 | `accum` (3 floats/pixel) |

The host dispatches transport then `resolve_film` in one command buffer, so the
accumulation and resolve stay ordered. The frame's `sample_count` is the number
of samples represented by `accum` after that pass; when `adaptive != 0`, the
kernel reads `counts[idx].z` instead. `resolve_aovs` remains host-side.

## 3. Struct layout

All vectors are `float4` (16-byte aligned); scalars are 4 bytes. These sizes
are asserted in both MSL and C++.

| Struct | Size | Fields |
|---|---:|---|
| `Frame` | 2432 | camera basis, sun/sky, resolution, counts (incl. `material_count`, `texture_count`, `image_count`), pass index, `bounces`, `gi_clamp_value`, `gi_clamp`, `aov_mask`, `sample_offset`, adaptive gate (`adaptive`), lens/camera overrides, lighting-lab env slots, and 16 × 128 B analytic `Light` records |
| `FilmFrame` | 32 | film resolve: `width`, `height`, `sample_count`, `adaptive`, `film_stride`, padding |
| `Sphere` | 32 | `center` (xyz, w=radius), `material` index |
| `Plane` | 16 | `y`, `material` index |
| `Tri` | 192 | `v0,v1,v2,n` + per-corner `sn0,sn1,sn2`, `uv0,uv1,uv2`, `material` index, rounded-edge normals/altitudes (`e0,e1,e2`) |
| `Texture` | 112 | colorA/kind, colorB/noise-family, scale, offset, rotation, noise params, image/wrap/colorSpace/projection |
| `ImageDesc` | 16 | `width`, `height`, reserved `offset` (textures are handles now) |
| `Material` | 176 | albedo/roughness, specular F0/model, transmission tint/weight, media (ior/depth/fakeShadows/diffuseModel), dispersion (A/B/scale/sheen roughness), sheen color/weight, coat (roughness/ior/darkening/weight), surface round-edges, detail strengths/scales, seven texture indices |
| `Node` | 48 | `lo`, `hi`, `left`, `tri_start`, `tri_count` |
| `MeshRef` | 64 | `root` node index, `smooth_shading` flag, three inverse affine rows |

`Frame` carries the camera basis (`cam_pos`, `cam_fwd`, `cam_right`, `cam_up`,
`half_h`, `aspect`) exactly as the CPU computes it, plus `fstop`, `focus_dist`,
`focal_len_mm` for the thin-lens disc. `sun_color.w` and `sky.w` are
intensities; `ground.w` is unused. Texture slots use
`a.w = kind` (`-1` none, `0` constant, `1` checker, `2` noise, `3` image),
`b.w = noise family` (`0` value), `params` carries
`octaves/lacunarity/gain/seed`, and `extra` carries
`(image, wrap, colorSpace, projection)`. Material slots use
`specular.w = model` (`0` diffuse, `1` metal, `2` specular),
`media.w = diffuse model` (`0` Lambert, `1` OrenNayar), `dispersion.w =
sheen roughness`, `detail` = `(bump strength, normal scale, coat bump
strength, coat normal scale)`, and integer `albedo_tex` / `roughness_tex` /
`specular_tex` / `bump_tex` / `normal_tex` / `coat_bump_tex` /
`coat_normal_tex` indices (`-1` = inline). B1a/B1b transmission and dispersion
plus B2a/B2b sheen/coat fields are documented in `architecture/08`–`11`.

Phase 4 reuses two former padding words without changing the 224-byte size:
`fstop` is followed by `gi_clamp_value`, and the trailing pad is now
`gi_clamp` (0/1). `bounces` is the resolved `KernelSettings.maxDepth`. When
`gi_clamp` is set, indirect sky and sun contributions (`b > 0`) are clamped to
`gi_clamp_value`; direct camera radiance is untouched.

Phase 4c appended one `float4 adaptive` (`x` enable, `y` strength, `z` minimum
samples, `w` reserved), which made `Frame` 240 bytes at that phase. Phase 7
then reused the following 8-byte pad for `sample_offset`, so the current
`Frame` is **256 bytes** (table above). The host and kernel must
agree on the *active* flag: a budget below the minimum makes the gate inert and
must not touch binding 12.

Phase 7 (pre-denoise quality) adds `ulong sample_offset` in the 8-byte pad
between `inv_res` and `adaptive`, keeping `Frame` at 256 bytes. The sample
stream index is `sample_offset + pass_index * spp_per_pass + si`; offset `0`
therefore reproduces the historical seed exactly, while a disjoint offset
provides an independent reference estimate (`docs/design/22`).

### 3.1 AOV fields and writes

Phase 4b used the first float pad after `gi_clamp_value` as an unsigned mask;
Phase 4c keeps that field and appends the adaptive `float4`, and Phase 7 uses
the following pad for `sample_offset` (256 bytes total):

```
uint aov_mask;  // bit 0 normal, bit 1 depth, bit 2 material, bit 3 albedo
```

The kernel accumulates AOVs only for set bits:

- geometry buffer (`float4` per pixel): `xyz` accumulates the primary shading
  normal; `w` accumulates the primary ray distance;
- surface buffer (`float4` per pixel): `xyz` accumulates the resolved albedo;
  `w` stores the first global sample's material slot.

Material is categorical: only `si_global == 0` writes it, so progressive and
one-shot dispatches agree and no average is ever formed. Both buffers are
host-resolved after the sample budget:

- normal: sum / samples, then normalize (zero stays zero);
- depth: sum / samples;
- albedo: sum / samples;
- material: first sample's index, unchanged.

Background values are normal `(0,0,0)`, depth `0`, albedo `(0,0,0)`, material
`-1`. The beauty `accum` buffer is unchanged. Color/space/post rules live in
`06-aov-pass-plan.md`; this section only freezes the GPU ABI.

## 4. Scene flattening (host)

- One `Sphere` (the Phase 1 plan supports one analytic sphere).
- N `Plane`s.
- Meshes are concatenated: each `Mesh`'s triangles get a base offset, its BVH
  node indices are rebased (`left += node_base`, `tri_start += order_base`),
  and its `tri_order` entries are rebased to the global triangle array. A
  `MeshRef` stores the root node and the `PlanMesh::world_to_object` affine
  rows. The kernel traverses all mesh roots with the same closest-hit
  accumulator, matching the CPU path's nearest-hit rule. `MeshRef` placement
  is already baked into the vertex buffer; the inverse is used only for
  object-space texture evaluation.
- `Tri` carries the three per-vertex UVs. `ray_mesh` interpolates them with
  the hit barycentrics, and the shading loop transforms the world hit by the
  owning `MeshRef` inverse before evaluating `Object` projection.
- Per-triangle material comes from the owning `PlanMesh`; every sphere, plane,
  and triangle carries an index into the flattened `Material` buffer. The
  graph has already been resolved (`linked-wins`, texture kind/transform) by
  `build_engine_plan`; the kernel never walks nodes. Texture slots are
  deduped by value into the `Texture` table, and each material references its
  albedo/roughness/specular texture by integer index.
- Images are deduped by authored path into `EnginePlan::images`, uploaded as
  mipmapped `MTLTexture`s, and described by one `ImageDesc` table. The
  `Texture.extra` word selects the image and the sampling mode.

## 5. Lighting convention

`SunLight.direction` in a scene is the direction the **light travels** (a
directional-light vector, normally pointing down). `build_engine_plan` inverts
it once into `EnginePlan::sun_dir`, which is the unit vector **toward the
light**; both backends consume only that form. Shadow rays start at
`hit + normal * 1e-3` and test every sphere, plane, and mesh, not just the
analytic sphere. `SunLight.intensity` is a linear multiplier on the sun's
radiance (the Phase 1 `×4` fudge factor is gone, so the channel reads as its
name says).

## 6. Sampling contract

Mirrors `tetopath::Rng` (xoroshiro128+):

```
seed  = y*73856093 ^ x*19349663 ^ (sample_index*83492791 + 1)
unit  = (next() >> 11) * 2^-53
```

With a progress callback the host batches up to four samples per pass (the
last batch may be smaller), so `sample_index = pass * spp_per_pass + i`.
Without one it dispatches the whole `spp` budget in one pass and
`sample_index = 0..spp-1`. The GPU evaluates the three bounce-jitter draws as
separate statements in x/y/z order, because MSL does not guarantee argument
evaluation order.

Adaptive sampling (Phase 4c) removes only *future* samples: `sample_index` is
the absolute index in the requested budget, and a stopped pixel keeps exactly
the samples a fixed render would have taken at the same indices. The kernel
evaluates the variance gate after each sample once `count >= minimum`, using
the same luminance statistic as the CPU reference. One-shot and progressive
dispatch therefore stop at the same count; see `08-adaptive-sampling.md`.

## 7. Parity contract

The CPU reference is the oracle. Parity means **same seeds and same transport
order**, so differences are float-vs-double rounding and silhouette flips only:

- finite values only;
- mean absolute channel difference below `0.006` (demo) / `0.008` (mesh) /
  `0.01` (shadow and material scenes) / `0.012`-`0.015` (textured and
  transformed-image scenes);
- fewer than 2% of channels may exceed `0.15` (silhouette flips).

`tests/gpu_parity.cpp` also checks that progressive accumulation matches the
one-shot dispatch, that a GPU image actually contains lit pixels (guards
against a silently no-op kernel), that shadowed floor points are dark in both
backends (sphere and mesh occluders), and that the metal/checker material
scene — including noise and checker scalar roughness — matches the CPU
evaluator. The textured-cube cases add UV image sampling, linear/sRGB decode,
Object-space checker roughness, and a baked non-uniform mesh placement whose
inverse must reach the GPU.

The same gate now covers `aov_geometry` / `aov_surface`: normal and albedo use
a `0.01` mean limit, depth uses `0.03` because the material scene has
silhouette flips at edges, material ID must match away from mixed edges
(`< 3%` mismatch budget), and progressive vs one-shot buffers must be
identical (`< 1e-5`, exact for material). `tests/gpu_parity.cpp` runs the AOV
case on the demo, cube/BVH, and material scenes. See
`06-aov-pass-plan.md` §8 and `07-parity-roadmap.md` §3.

Adaptive sampling adds a categorical gate: the CPU and GPU **sample-count
maps** must be exactly equal, not merely produce similar images. The suite
runs that gate on both the analytic demo and the mesh/BVH cube, and also
checks progressive counts against one-shot, that some pixels stop early,
that counts stay in `[min, spp]`, and that adaptive AOV resolve matches. See
`08-adaptive-sampling.md` §7.

## 8. Build and load contract

`build.sh` builds one `build/tetopath.metallib` with several entry points:

- `src/gpu/kernels.metal` (`render_sample` and `resolve_film`, both native
  MSL) via `metal -c` → `metal` AIRs → `metallib`, so shader errors fail the
  build;
- `tools/gen_metal_manifest.py` turns `src/gpu/entries.json` into
  `build/shader_manifest.json` and checks
  `include/tetopath/shader_contract.h`. `device.mm` loads both artifacts from,
in order: `TETOPATH_METALLIB` / `TETOPATH_SHADER_MANIFEST`, next to the
executable, the app bundle's `Contents/Resources`, the working directory,
`build/`. The app bundle gets both copies under `Resources/`.

The **load and cache contract** (manifest fields, shader key, PSO registry,
binary-archive cache) is specified in `21-kernel-shader-load.md`. That page
does not change this ABI; it makes the host side of it checkable before the
first dispatch. The host derives one `ShaderKey` per dispatch (entry + closed
feature bits), rejects unknown/reserved keys before touching the registry,
prewarms the default transport PSO asynchronously, and joins only on the first
dispatch. `--shader-stats` or `TETOPATH_SHADER_STATS=1` prints the measured
locate/library/manifest/prewarm/first-dispatch timings. Feature bits are
function constants (OV4), so each valid subset gets its own PSO; K3 persists
those variants in a keyed `MTLBinaryArchive` and falls back to a cold compile
when it is missing, corrupt, or disabled.
`./build.sh --test` runs the manifest/header smoke and the Metal-side load
smoke (prewarm, lazy film, invalid-key rejection, archive cold/warm/corrupt).

## Open questions

- Split the fused kernel into the documented stages once AOVs need per-stage
  buffers. The buffer indices are reserved for that. Phase 4b keeps the AOV
  writes in `render_sample`; `render_info` is the split candidate when
  per-pass sampling lands.
- ~~Port `render_sample` from MSL to GLSL/SPIR-V.~~ **Resolved 2026-10-28:**
  not adopted. The renderer is Metal-only and both entries are native MSL; the
  SPIR-V seam is archived (`archive/spv/`). Reopen only with a real second
  backend.
- MSL fast-math defaults vs strict IEEE for tighter parity; measure before
  changing (the current tight tolerance passes).
- Adaptive sampling landed with full-frame dispatch; per-tile progress
  ordering remains open (`08-adaptive-sampling.md`).
- QMC/low-discrepancy sampling: the archive exposes a QMC sample buffer, but
  tetopath's xoroshiro stream is parity-stable. Changing it is a deliberate
  sampling-slice decision, not an AOV detail.
- Material ID at mixed edges: Phase 4b ships the first global sample's slot
  (deterministic, cheap, stable across progressive dispatch). A modal or
  coverage-weighted rule is a deliberate future change, not a silent average;
  see `06-aov-pass-plan.md`.
