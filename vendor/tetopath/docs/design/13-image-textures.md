# 13 — Image textures, UVs, and mesh transforms

**Status:** implemented 2026-10-27 (Phase 3 addendum); hardware sampling landed
2026-10-29 (OV4b).
**Sources:** `04-materials.md` (texture evaluator seam, linked-wins graph),
`12-mesh-intake.md` (OBJ/glTF intake, baked `Mesh` contract),
`03-kernelplan.md` (host/kernel buffer contract), our own
`src/core/material.cpp` evaluator and `src/gpu/kernels.metal` mirror.

This slice completes the Phase 3 texture seam: `TexImage` samples an image
file, UV projection uses real mesh texture coordinates, and `Object`
projection uses a real per-mesh object space because `MeshRef` now bakes an
affine placement. The CPU reference and Metal kernel share one sampling
formula and one parity gate.

## 1. Scope

Added:

- `TexImage` node with `file`, `projection`, `wrap`, `colorSpace`, and the
  shared scale/offset/rotation transform;
- image intake for `.tga` (true-color/gray, uncompressed or RLE), `.png`,
  `.jpg`/`.jpeg`, and `.ppm` (`P3`/`P6`), plus `.tvox` 3D volumes for the OSL
  `texture3d` transport;
- per-vertex UVs in `Tri`, barycentric interpolation in `ray_mesh`, and OBJ
  `vt` / glTF `TEXCOORD_0` intake;
- `MeshRef.position` / `rotation` / `scale`, baked into the mesh, with the
  inverse carried for object-space projection;
- `TextureProjection` (`Object`, `UV`), `TextureWrap` (`Repeat`, `Clamp`),
  and `TextureColorSpace` (`sRGB`, `Linear`).

Not added: mip **selection** (the chain is uploaded, but sampling uses explicit
`level(0)` until a ray-cone LOD exists), alpha coverage, normal/roughness image
maps with channel packing, or file-level materials.

## 2. Image intake

`include/tetopath/image.h` exposes:

```cpp
struct PlanImage {
  int width = 0;
  int height = 0;
  int depth = 1;  // > 1 only for a .tvox volume
  int channels = 4;
  std::vector<float> rgba;  // width * height * depth * 4, top-left origin
};

bool load_image(const std::string& path, PlanImage* out, std::string* err);
bool load_volume(const std::string& path, PlanImage* out, std::string* err);
bool is_volume_image(const std::string& path);
bool load_tga(const std::string& path, PlanImage* out, std::string* err);
bool load_png(const std::string& path, PlanImage* out, std::string* err);
bool load_jpeg(const std::string& path, PlanImage* out, std::string* err);
bool load_ppm(const std::string& path, PlanImage* out, std::string* err);
```

`load_image` dispatches on the lower-cased extension and is deliberately
2D-only: `.tvox` is refused there so a volume can never be silently bound to a
2D texture or environment lookup. Values are stored as authored in `[0,1]`;
the texture node's `colorSpace` decides sRGB decode at sampling time, so one
loaded image can drive albedo and scalar channels with different
interpretations.

### TGA

- Types 2/10 (true-color) and 3/11 (grayscale).
- Uncompressed and RLE packets; RLE overruns/truncation are errors.
- 24- and 32-bit true-color, 8-bit grayscale; color-mapped images are refused.
- The origin bits are honored: bottom-left files are flipped into the
  renderer's top-left table.
- Missing files, bad headers, unsupported depths/types, and truncated pixel
  data fail with a reason.

### PNG and JPEG

- Decoded through the stb_image copy already vendored with MaterialX; the
  renderer build enables only MaterialXCore/Format, so `image.cpp` owns the
  single file-local implementation.
- PNG palette, grayscale, RGB and RGBA inputs are converted to RGBA8; JPEG
  files decode to RGB and gain an opaque alpha channel.
- Decoded values are 8-bit and stored without a color-space transform, matching
  TGA and PPM intake.
- Malformed or truncated files fail with stb's reason plus the path.

### PPM

- `P3` (ASCII) and `P6` (binary), comments and arbitrary whitespace accepted.
- `maxval` 1..65535, with one- or two-byte samples; values normalize by
  `maxval`.
- Malformed headers, bad dimensions, and truncated pixel data fail.

### Volume (`.tvox`)

OSL's `texture3d` needs a real 3D image. The repository has no OpenVDB/OIIO
dependency, so the OSL transport owns one small, explicit container:

```
TETOPATH-VOX 1\n
<width> <height> <depth> <channels>\n
width*height*depth texels, z-slice-major (z, then y, then x), each texel
`channels` little-endian float32 values
```

- `width`, `height` and `depth` are positive; `depth` must be greater than 1
  (a one-slice volume is a 2D image and belongs in `load_image`).
- `channels` is 1 (gray), 3 (RGB) or 4 (RGBA). The decoded table is always
  RGBA; gray expands to RGB and a missing alpha is 1.
- Values are authored-linear floats; like `.hdr`, they are not clamped to 1.
- The payload length must match the extent exactly. Bad magic, a non-numeric
  header, an invalid depth/channel count, and short or long payloads fail with
  a reason.
- `load_volume` is routed by `is_volume_image` (case-insensitive `.tvox`).
  `texture`/`environment` still go through `load_image`, so a volume in a 2D
  slot is a named refusal instead of the first z slice.

## 3. UV convention

tetopath samples with `(0,0)` at the image's top-left.

| Source | Intake rule |
|---|---|
| OBJ `vt u v` | stored as `(u, 1 - v)` because OBJ's v origin is bottom-left |
| glTF `TEXCOORD_0` | used as authored (glTF already uses a top-left image origin) |
| analytic shapes | `(0,0)`; `UV` projection on a plane/sphere is not meaningful |
| missing UVs | `(0,0)` on every vertex |

`ray_tri` optionally returns barycentrics `u,v`; `ray_mesh` interpolates
`uv = uv0*(1-u-v) + uv1*u + uv2*v`. The Metal traversal mirrors the same
operation in `float`.

OBJ faces accept `v`, `v/vt`, `v//vn`, and `v/vt/vn`. The `vt` index is
validated (including negative relative indices); normal indices are accepted
but ignored because both loaders keep geometric face normals.

glTF `TEXCOORD_0` may be float, normalized unsigned byte/short, or unsigned
short; the accessor reader decodes the component type and `normalized` flag.
Index accessors still use their own 16/32-bit path.

## 4. Mesh transforms

`Mat3x4` is a row-major affine transform. `MeshRef` reads:

| Channel | Type | Default |
|---|---|---|
| `position` | vec3/color/float | `0 0 0` |
| `rotation` | vec3/color/float (degrees) | `0 0 0` (scalar = Y angle) |
| `scale` | vec3/color/float | `1 1 1` |

The rotation order is `Rz * Ry * Rx`, then non-uniform scale, then
translation, matching the texture transform order. A non-invertible scale is a
plan error.

`build_engine_plan` bakes the transform into every loaded sub-mesh with
`transform_mesh`, recomputes geometric normals from the transformed winding,
and keeps the inverse in `PlanMesh::world_to_object`. An identity transform
keeps the original mesh path unchanged, so existing mesh parity output is
bit-identical.

The inverse is what makes `Object` projection honest: the hit position is in
world space, but `q` is evaluated from the owning mesh's object-space point.
Analytic shapes use the scene-space hit directly.

## 5. Sampling and evaluation

`PlanTexture` gained:

| Field | Meaning |
|---|---|
| `projection` | `Object` (default) or `UV` |
| `wrap` | `Repeat` (default) or `Clamp`; image only |
| `color_space` | `sRGB` (default) or `Linear`; image only |
| `image` | index into `EnginePlan::images`, `-1` when not loaded |
| `image_path` | authored path, resolved relative to the scene |

The evaluator selects the base point, applies the shared texture transform,
then samples:

```text
base = projection == UV ? (uv.x, uv.y, 0) : object_p
q    = Rz(rot.z) * Ry(rot.y) * Rx(rot.x) * (base * scale) + offset

x = q.x * width  - 0.5
y = q.y * height - 0.5
bilinear sample of the four surrounding texels, each index wrapped
if colorSpace == sRGB: decode each channel with the standard sRGB transfer
```

Wrap is applied per texel index: `Repeat` is modulo `n` (negative values wrap
up), `Clamp` pins to `[0, n-1]`. Bilinear filtering happens in authored space;
sRGB decode happens **after** interpolation.

An unloaded/invalid image index returns the texture's `color_a` (the same
fallback as a missing slot), while a structurally invalid `PlanImage`
(`width/height <= 0` or short RGBA table) samples magenta so a broken payload
is visible rather than silently black.

## 6. Plan and GPU contract

- `EnginePlan::images` holds every `TexImage` payload, deduped by authored
  path. `load_plan_images` runs after material resolution and assigns
  `PlanTexture::image`.
- One `ImageDesc` per image (`width`, `height`, and a now-reserved `offset`).
  The decoded floats are uploaded as one mipmapped `MTLTexture` per image;
  there is no flattened pixel stream on the GPU any more.
- `Texture.extra = (image, wrap, colorSpace, projection)`.
- `Tri` carries `uv0/uv1/uv2`; `MeshRef` carries the three inverse affine rows.
- `Frame.image_count` bounds image lookups.

Metal bindings (contract version 4):

| Binding | Buffer |
|---:|---|
| 13 (transport) / 10 (caustic) | `ImageDesc[]` |
| 14 (transport) / 11 (caustic) | `ImageTextures` argument buffer (`texture2d<float> tex[64]`) |

`ImageTextures` is a tier-1 argument buffer encoded from the base transport
function; the caustic entry declares the same struct at its own index, so one
encoded buffer serves both. Filtering and address modes are MSL
`constexpr sampler`s inside `sample_image` (linear, `mip_filter::linear`,
repeat or clamp-to-edge). Host samplers were rejected: on this device a sampler
inside a tier-1 argument buffer is indexed flat by the texture count, so the
host-side index depends on the array size. Sampling passes an explicit
`level(0.0f)` because implicit derivatives are undefined in the divergent
kernel.

The CPU `sample_image` stays the oracle. The hardware path is gated on
`supports32BitFloatFiltering` (a loud error, not a silent fallback), capped at
`TETOPATH_MAX_IMAGES = 64` (checked by `shader_contract`), and reports
`image_upload_ms`, `image_bytes`, and `images_reused`. The retained texture
chain is keyed by an FNV-1a hash of the decoded pixels, so a changed image
rebuilds and an unchanged one uploads nothing.

The kernel's `sample_image` and `srgb_to_linear` remain literal mirrors of the
CPU functions. `Texture` is now 112 bytes, `Tri` 192 bytes (per-corner smooth
normals plus the Phase H rounded-edge payload), `MeshRef` 64 bytes, and
`ImageDesc` 16 bytes; both sides assert these sizes.

## 7. Gates

`tests/texture_smoke.cpp` (**75 checks**, CPU-only):

- TGA top-left/bottom-left equivalence, RLE runs, grayscale expansion;
- P3/P6 parity and channel order;
- missing/unsupported/truncated inputs fail loudly;
- bilinear center averaging, Repeat/Clamp behavior, and sRGB-vs-linear decode;
- a `TexImage` plan loads one image, samples it through UV projection, and
  drives the primary-hit albedo AOV;
- invalid `wrap`/`colorSpace` and a missing image file fail the plan;
- `TexImage` is recognized as a texture node by the editor model.

`tests/meshio_smoke.cpp` (**136 checks**) adds OBJ UV intake with the v flip,
out-of-range `vt` rejection, affine baking, inverse round-trip, transformed
`MeshRef` plan resolution, zero-scale rejection, and the Catmull-Clark
control-cage path (level counts, UV seams, plan guards, LXOB importer).

`tests/gpu_parity.cpp` (**882 checks**) adds:

| Case | Scene | Mean limit |
|---|---|---:|
| `textured-cube` | UV-sampled `TexImage` albedo + Object checker roughness | `0.012` |
| `textured-cube-srgb` | same with sRGB decode | `0.015` |
| `textured-cube-transformed` | baked non-uniform placement + inverse Object space | `0.015` |
| `ov4b[textured-cube]` | CPU manual bilinear vs hardware `MTLTexture` sampling | `0.002` mean, `0.15` max, `<0.5%` big |
| `ov4b` retention | changed pixels rebuild, unchanged pixels reuse at 0 ms, restore rebuilds | — |

Beauty and all data passes are compared. The image cases show a recorded
silhouette-flip residual (`big < 0.05%`); the texture AOV albedo is exact
away from those edges. On the M4, the hardware filtering delta is mean
`0.000371`, max `0.068`, big `0.0000%`; the AOV albedo delta is mean
`0.000030`. Upload is 0.21 ms cold, 0.00 ms on reuse, and 0.46 ms on a
changed-pixel rebuild.

## 8. Gaps and open questions

- Embedded glTF images and glTF sampler objects are not implemented; texture
  intake reads external TGA, PNG, JPEG or PPM files.
- The mip chain is uploaded but not selected: sampling is explicit `level(0)`.
  Ray-cone LOD (and therefore minification quality) is a later slice; anisotropy
  and authored filter modes are still absent.
- Image alpha is loaded but not used by coverage or transparency.
- Scalar image maps read the red channel; channel packing/selection is a
  future material-slot decision.
- UV projection on analytic shapes is allowed by the plan but degenerate;
  a proper planar/spherical analytic UV mapping is a separate design.
- Texture transform is a 3-D transform even for UV projection (the third
  component is zero and unused); a dedicated 2-D UV transform could simplify
  the editor surface later.
