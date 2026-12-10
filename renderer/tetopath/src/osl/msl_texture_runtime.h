// tetopath — MSL texture runtime for OSL programs (docs/design/29-osl-gpu-compiler.md O2,
// docs/design/29 §3/§9).
//
// This header is a string, not compiled C++: it is prepended to the generated
// MSL artifact only when the shader performs a texture lookup. The sampler
// contract mirrors the engine's existing image path (docs/design/34 OV4b):
// RGBA32Float `MTLTexture` handles, a compile-time `constexpr sampler`
// (linear filtering, repeat or clamp-to-edge), and an explicit `level(0)`.
// Explicit level is required because implicit derivatives are undefined in the
// divergent transport/probe kernels. The mip chain is uploaded but not
// selected: ray-differential LOD is the O3 differential slice.
//
// Coordinate convention: normalized s/t, with the engine's `PlanImage` row 0
// at t = 0 (the same convention as `sample_image` in src/core/material.cpp).
// OIIO's own image-orientation rule is an `osl_parity` oracle question; this
// slice pins the engine convention so the CPU reference and Metal agree.
//
// Supported in O2: `texture(name, s, t)`, `texture3d(name, P)` and
// `environment(name, R)`, in color or float result form, with the constant
// `wrap`, `colorspace` and `alpha` options. `wrap` accepts the OSL set
// `periodic`/`repeat`/`default`, `clamp`, `mirror` and `black` (P3c); the
// reference renderer's internal `border`/`once` modes are not OSL tokens and
// stay out. Every other option, the explicit derivative form, dynamic
// filenames and `gettextureinfo` are rejected by name in the emitter.
#pragma once

namespace tetopath::osl {

inline const char* msl_texture_runtime() {
  return R"MSL(
// ── OSL texture runtime (MTLTexture + constexpr sampler) ────────────────────

inline float osl_tex_srgb_channel(float c) {
  return c <= 0.04045f ? c / 12.92f
                       : pow((c + 0.055f) / 1.055f, 2.4f);
}

inline float3 osl_tex_srgb_to_linear(float3 c) {
  return float3(osl_tex_srgb_channel(c.x), osl_tex_srgb_channel(c.y),
                osl_tex_srgb_channel(c.z));
}

// 2D lookup. `wrap` is a compile-time literal folded by the emitter:
//   0 periodic/repeat, 1 clamp, 2 mirror, 3 black (zero outside [0,1]).
// `srgb` decodes after filtering, matching the engine's image oracle (the
// MTLTexture is RGBA32Float, so there is no sRGB pixel format).
inline float4 osl_tex2d_sample(texture2d<float> tex, float s, float t,
                               int wrap, int srgb) {
  constexpr sampler osl_tex_repeat_sampler(
      coord::normalized, address::repeat, filter::linear,
      mip_filter::linear);
  constexpr sampler osl_tex_clamp_sampler(
      coord::normalized, address::clamp_to_edge, filter::linear,
      mip_filter::linear);
  constexpr sampler osl_tex_mirror_sampler(
      coord::normalized, address::mirrored_repeat, filter::linear,
      mip_filter::linear);
  constexpr sampler osl_tex_black_sampler(
      coord::normalized, address::clamp_to_zero, filter::linear,
      mip_filter::linear);
  const sampler tex_sampler =
      wrap == 1 ? osl_tex_clamp_sampler
                : (wrap == 2 ? osl_tex_mirror_sampler
                             : (wrap == 3 ? osl_tex_black_sampler
                                          : osl_tex_repeat_sampler));
  float4 c = tex.sample(tex_sampler, float2(s, t), level(0.0f));
  if (srgb != 0) c = float4(osl_tex_srgb_to_linear(c.xyz), c.w);
  return c;
}

// 3D lookup (trilinear at level 0). Same four wrap modes as the 2D lookup.
inline float4 osl_tex3d_sample(texture3d<float> tex, float3 p,
                               int wrap, int srgb) {
  constexpr sampler osl_tex_repeat_sampler(
      coord::normalized, address::repeat, filter::linear,
      mip_filter::linear);
  constexpr sampler osl_tex_clamp_sampler(
      coord::normalized, address::clamp_to_edge, filter::linear,
      mip_filter::linear);
  constexpr sampler osl_tex_mirror_sampler(
      coord::normalized, address::mirrored_repeat, filter::linear,
      mip_filter::linear);
  constexpr sampler osl_tex_black_sampler(
      coord::normalized, address::clamp_to_zero, filter::linear,
      mip_filter::linear);
  const sampler tex_sampler =
      wrap == 1 ? osl_tex_clamp_sampler
                : (wrap == 2 ? osl_tex_mirror_sampler
                             : (wrap == 3 ? osl_tex_black_sampler
                                          : osl_tex_repeat_sampler));
  float4 c = tex.sample(tex_sampler, p, level(0.0f));
  if (srgb != 0) c = float4(osl_tex_srgb_to_linear(c.xyz), c.w);
  return c;
}

// Equirectangular environment lookup, matching the engine's environment
// transport: u = atan2(z, x)/(2*pi) + 0.5, v = acos(y)/pi, clamp-to-edge in
// both axes. A zero direction is treated as +Y rather than producing NaN.
inline float4 osl_tex_environment_sample(texture2d<float> tex, float3 dir,
                                         int srgb) {
  const float len2 = dot(dir, dir);
  const float3 d = len2 > 1e-20f ? dir * rsqrt(len2) : float3(0.0f, 1.0f, 0.0f);
  const float u = atan2(d.z, d.x) / (2.0f * 3.14159265358979323846f) + 0.5f;
  const float v = acos(clamp(d.y, -1.0f, 1.0f)) /
                  (3.14159265358979323846f);
  return osl_tex2d_sample(tex, u, v, 1, srgb);
}
)MSL";
}

}  // namespace tetopath::osl
