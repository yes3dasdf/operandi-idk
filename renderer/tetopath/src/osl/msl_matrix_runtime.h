// tetopath — MSL matrix runtime for OSL programs (docs/design/29-osl-gpu-compiler.md O2,
// docs/design/29 §3/§9).
//
// This header is a string, not compiled C++: it is prepended to the generated
// MSL artifact only when the shader performs a matrix transform. OSL matrices
// are row-major with the translation in the last row; MSL `float4x4` is
// column-major. The emitter builds the MSL matrix with the OSL rows as columns
// (M_msl = M_osl^T), so `M_msl * float4(p, 1)` reproduces OSL's row-vector
// multiply, including the homogeneous divide.
//
// `transformn()` uses OSL's normal rule: the inverse transpose of the affine
// linear part (the translation does not affect directions). MSL has no
// `inverse` for matrices, so the 3x3 inverse-transpose is written out.
//
// Supported in O2: the matrix form of `transform()`, `transformv()` and
// `transformn()`, plus `transpose()`/`determinant()` and the float diagonal
// `matrix()` constructor. Named-space object/world/camera transforms use the
// affine rows carried by the hit payload (`osl_space_matrix`); unsupported
// space names are rejected by name in the emitter.
#pragma once

namespace tetopath::osl {

inline const char* msl_matrix_runtime() {
  return R"MSL(
// ── OSL matrix transform runtime (O2 projection slice) ─────────────────────

// OSL's robust_multVecMatrix: a point multiplies as (p, 1), divides by w, and
// a zero w yields the zero vector instead of a NaN.
inline float3 osl_transform_point(float4x4 m, float3 p) {
  const float4 r = m * float4(p, 1.0f);
  return r.w != 0.0f ? r.xyz / r.w : float3(0.0f);
}

// OSL's multDirMatrix: a direction multiplies as (v, 0), no translation.
inline float3 osl_transform_vector(float4x4 m, float3 v) {
  return (m * float4(v, 0.0f)).xyz;
}

// Inverse transpose of the affine linear part (OSL's normal rule).
inline float3 osl_transform_normal(float4x4 m, float3 n) {
  const float3x3 a = float3x3(m[0].xyz, m[1].xyz, m[2].xyz);
  const float a00 = a[0][0], a01 = a[1][0], a02 = a[2][0];
  const float a10 = a[0][1], a11 = a[1][1], a12 = a[2][1];
  const float a20 = a[0][2], a21 = a[1][2], a22 = a[2][2];
  const float det = a00 * (a11 * a22 - a12 * a21) -
                    a01 * (a10 * a22 - a12 * a20) +
                    a02 * (a10 * a21 - a11 * a20);
  if (det == 0.0f) return float3(0.0f);
  const float inv = 1.0f / det;
  // Rows of the inverse; the inverse transpose's columns are those rows.
  const float3 r0 = float3(a11 * a22 - a12 * a21,
                           a02 * a21 - a01 * a22,
                           a01 * a12 - a02 * a11) * inv;
  const float3 r1 = float3(a12 * a20 - a10 * a22,
                           a00 * a22 - a02 * a20,
                           a02 * a10 - a00 * a12) * inv;
  const float3 r2 = float3(a10 * a21 - a11 * a20,
                           a01 * a20 - a00 * a21,
                           a00 * a11 - a01 * a10) * inv;
  return float3x3(r0, r1, r2) * n;
}

// ── Named-space projections ─────────────────────────────────────────────────
//
// The hit payload carries affine maps in `Mat3x4` layout (row j maps output
// coordinate j, `w` is the translation; the transpose of OSL's 4×4). `osl_space_matrix` transposes the three rows into the MSL
// column-major form the helpers above expect, with the implicit (0,0,0,1)
// fourth row. `osl_space_inverse_matrix` builds the inverse affine map so
// object→world and camera→world are available without a second payload row
// triple. A singular linear part yields the zero matrix; the point helper then
// returns the zero vector instead of a NaN.
inline float4x4 osl_space_matrix(float4 r0, float4 r1, float4 r2) {
  return float4x4(float4(r0.x, r1.x, r2.x, 0.0f),
                  float4(r0.y, r1.y, r2.y, 0.0f),
                  float4(r0.z, r1.z, r2.z, 0.0f),
                  float4(r0.w, r1.w, r2.w, 1.0f));
}

inline float4x4 osl_space_inverse_matrix(float4 r0, float4 r1, float4 r2) {
  const float a00 = r0.x, a01 = r0.y, a02 = r0.z;
  const float a10 = r1.x, a11 = r1.y, a12 = r1.z;
  const float a20 = r2.x, a21 = r2.y, a22 = r2.z;
  const float det = a00 * (a11 * a22 - a12 * a21) -
                    a01 * (a10 * a22 - a12 * a20) +
                    a02 * (a10 * a21 - a11 * a20);
  if (det == 0.0f) return float4x4(0.0f);
  const float inv = 1.0f / det;
  const float3 i0 = float3(a11 * a22 - a12 * a21,
                           a02 * a21 - a01 * a22,
                           a01 * a12 - a02 * a11) * inv;
  const float3 i1 = float3(a12 * a20 - a10 * a22,
                           a00 * a22 - a02 * a20,
                           a02 * a10 - a00 * a12) * inv;
  const float3 i2 = float3(a10 * a21 - a11 * a20,
                           a01 * a20 - a00 * a21,
                           a00 * a11 - a01 * a10) * inv;
  const float3 t = -float3(dot(i0, float3(r0.w, r1.w, r2.w)),
                           dot(i1, float3(r0.w, r1.w, r2.w)),
                           dot(i2, float3(r0.w, r1.w, r2.w)));
  return osl_space_matrix(float4(i0, t.x), float4(i1, t.y),
                          float4(i2, t.z));
}
)MSL";
}

}  // namespace tetopath::osl
