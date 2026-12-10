// tetopath — MSL spline runtime for OSL programs (docs/design/29-osl-gpu-compiler.md O2,
// docs/design/29 §3/§9).
//
// This header is a string, not compiled C++: it is prepended to the generated
// MSL artifact only when the shader calls `spline()`/`splineinverse()`. It
// transcribes OSL 1.15.3.0's `splineimpl.h`:
//
//   * the six bases (catmullrom, bezier, bspline, hermite, linear, constant)
//     with the reference basis matrices,
//   * the clamp to [0,1], segment count and Horner evaluation,
//   * `splineinverse`'s per-segment search with OIIO's `invert` (regula falsi,
//     bisection after 3/4 of the iterations, 32 iterations, 1e-6 tolerance).
//
// The emitter resolves the basis string and the knot count at compile time, so
// the MSL takes a basis id, a constant count and a pointer to the knot array.
// Only float and three-component knot arrays are emitted; matrix/int knots are
// named refusals in the emitter.
#pragma once

namespace tetopath::osl {

inline const char* msl_spline_runtime() {
  return R"MSL(
// ── OSL spline runtime (O2 curve slice) ────────────────────────────────────
//
// Basis ids match OSL's splineimpl.h enum:
// 0 catmullrom, 1 bezier, 2 bspline, 3 hermite, 4 linear, 5 constant.
inline int osl_spline_step(int basis) {
  return basis == 1 ? 3 : (basis == 3 ? 2 : 1);
}

// The reference `evaluate` builds the four polynomial coefficients tk[] from
// the knot window and the basis row, then applies Horner's rule.
inline float4 osl_spline_coeffs(int basis, float4 p) {
  switch (basis) {
    case 0:  // catmullrom
      return float4(dot(float4(-0.5f, 1.5f, -1.5f, 0.5f), p),
                    dot(float4(1.0f, -2.5f, 2.0f, -0.5f), p),
                    dot(float4(-0.5f, 0.0f, 0.5f, 0.0f), p),
                    dot(float4(0.0f, 1.0f, 0.0f, 0.0f), p));
    case 1:  // bezier
      return float4(dot(float4(-1.0f, 3.0f, -3.0f, 1.0f), p),
                    dot(float4(3.0f, -6.0f, 3.0f, 0.0f), p),
                    dot(float4(-3.0f, 3.0f, 0.0f, 0.0f), p),
                    dot(float4(1.0f, 0.0f, 0.0f, 0.0f), p));
    case 2:  // bspline
      return float4(dot(float4(-1.0f / 6.0f, 3.0f / 6.0f, -3.0f / 6.0f,
                               1.0f / 6.0f), p),
                    dot(float4(3.0f / 6.0f, -6.0f / 6.0f, 3.0f / 6.0f,
                               0.0f), p),
                    dot(float4(-3.0f / 6.0f, 0.0f, 3.0f / 6.0f, 0.0f), p),
                    dot(float4(1.0f / 6.0f, 4.0f / 6.0f, 1.0f / 6.0f,
                               0.0f), p));
    case 3:  // hermite
      return float4(dot(float4(2.0f, 1.0f, -2.0f, 1.0f), p),
                    dot(float4(-3.0f, -2.0f, 3.0f, -1.0f), p),
                    dot(float4(0.0f, 1.0f, 0.0f, 0.0f), p),
                    dot(float4(1.0f, 0.0f, 0.0f, 0.0f), p));
    default:  // linear
      return float4(0.0f, 0.0f, -p.y + p.z, p.y);
  }
}

inline float osl_spline_horner(float4 c, float x) {
  return ((c.x * x + c.y) * x + c.z) * x + c.w;
}

inline float osl_spline_f(int basis, float x, int count,
                          thread const float* knots) {
  const int step = osl_spline_step(basis);
  const int nsegs = ((count - 4) / step) + 1;
  float xx = clamp(x, 0.0f, 1.0f) * float(nsegs);
  int segnum = int(xx);
  if (segnum < 0) segnum = 0;
  if (segnum > nsegs - 1) segnum = nsegs - 1;
  if (basis == 5) return knots[segnum + 1];
  xx -= float(segnum);
  const int s = segnum * step;
  const float4 c = osl_spline_coeffs(
      basis, float4(knots[s], knots[s + 1], knots[s + 2], knots[s + 3]));
  return osl_spline_horner(c, xx);
}

inline float3 osl_spline_v(int basis, float x, int count,
                           thread const float3* knots) {
  const int step = osl_spline_step(basis);
  const int nsegs = ((count - 4) / step) + 1;
  float xx = clamp(x, 0.0f, 1.0f) * float(nsegs);
  int segnum = int(xx);
  if (segnum < 0) segnum = 0;
  if (segnum > nsegs - 1) segnum = nsegs - 1;
  if (basis == 5) return knots[segnum + 1];
  xx -= float(segnum);
  const int s = segnum * step;
  const float3 p0 = knots[s], p1 = knots[s + 1], p2 = knots[s + 2],
               p3 = knots[s + 3];
  const float4 cx = osl_spline_coeffs(
      basis, float4(p0.x, p1.x, p2.x, p3.x));
  const float4 cy = osl_spline_coeffs(
      basis, float4(p0.y, p1.y, p2.y, p3.y));
  const float4 cz = osl_spline_coeffs(
      basis, float4(p0.z, p1.z, p2.z, p3.z));
  return float3(osl_spline_horner(cx, xx), osl_spline_horner(cy, xx),
                osl_spline_horner(cz, xx));
}

// OIIO::invert over one spline segment: regula falsi for 3/4 of the iteration
// budget, then bisection. `brack` reports whether y is inside the segment.
inline float osl_spline_invert(int basis, float y, int count,
                               thread const float* knots, float x0, float x1,
                               thread bool &brack) {
  float v0 = osl_spline_f(basis, x0, count, knots);
  float v1 = osl_spline_f(basis, x1, count, knots);
  float x = x0;
  const bool increasing = v0 < v1;
  const float vmin = increasing ? v0 : v1;
  const float vmax = increasing ? v1 : v0;
  brack = y >= vmin && y <= vmax;
  if (!brack) return ((y < vmin) == increasing) ? x0 : x1;
  if (fabs(v0 - v1) < 1.0e-6f) return x;
  const int maxiters = 32;
  const int rfiters = (3 * maxiters) / 4;
  for (int iters = 0; iters < maxiters; ++iters) {
    float t;
    if (iters < rfiters) {
      t = (y - v0) / (v1 - v0);
      if (t <= 0.0f || t >= 1.0f) t = 0.5f;
    } else {
      t = 0.5f;
    }
    x = mix(x0, x1, t);
    const float v = osl_spline_f(basis, x, count, knots);
    if ((v < y) == increasing) {
      x0 = x;
      v0 = v;
    } else {
      x1 = x;
      v1 = v;
    }
    if (fabs(x1 - x0) < 1.0e-6f || fabs(v - y) < 1.0e-6f) return x;
  }
  return x;
}

inline float osl_splineinverse_f(int basis, float y, int count,
                                 thread const float* knots) {
  const int step = osl_spline_step(basis);
  const int lowindex = step == 1 ? 1 : 0;
  const int highindex = step == 1 ? count - 2 : count - 1;
  const bool increasing = knots[1] < knots[count - 2];
  if (increasing) {
    if (y <= knots[lowindex]) return 0.0f;
    if (y >= knots[highindex]) return 1.0f;
  } else {
    if (y >= knots[lowindex]) return 0.0f;
    if (y <= knots[highindex]) return 1.0f;
  }
  const int nsegs = ((count - 4) / step) + 1;
  const float nseginv = 1.0f / float(nsegs);
  float r0 = 0.0f;
  float x = 0.0f;
  for (int s = 0; s < nsegs; ++s) {
    const float r1 = nseginv * float(s + 1);
    bool brack = false;
    x = osl_spline_invert(basis, y, count, knots, r0, r1, brack);
    if (brack) return x;
    r0 = r1;
  }
  return x;
}
)MSL";
}

}  // namespace tetopath::osl
