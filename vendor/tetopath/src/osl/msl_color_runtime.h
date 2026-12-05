// tetopath — MSL colour-space runtime for OSL programs (docs/design/29-osl-gpu-compiler.md
// O6, docs/design/29 §3).
//
// This header is a string, not compiled C++: it is prepended to the generated
// MSL artifact only when the shader uses a string colour-space constructor
// (`color("hsv", h, s, v)`). The conversion transcribes OSL 1.15.3.0's
// `hsv_to_rgb` (`opcolor_impl.h`), including the low-saturation grey path.
#pragma once

namespace tetopath::osl {

inline const char* msl_color_runtime() {
  return R"MSL(
// ── OSL colour-space runtime (O6 hsv constructor) ──────────────────────────

// OSL's hsv_to_rgb (Foley & van Dam). `h` is wrapped into [0, 1), and a
// saturation below 1e-4 returns the value as grey.
inline float3 osl_hsv_to_rgb(float3 hsv) {
  const float h = hsv.x;
  const float s = hsv.y;
  const float v = hsv.z;
  if (s < 0.0001f) return float3(v);
  const float h6 = 6.0f * (h - floor(h));
  const int hi = int(floor(h6));
  const float f = h6 - float(hi);
  const float p = v * (1.0f - s);
  const float q = v * (1.0f - s * f);
  const float t = v * (1.0f - s * (1.0f - f));
  switch (hi) {
    case 0: return float3(v, t, p);
    case 1: return float3(q, v, p);
    case 2: return float3(p, v, t);
    case 3: return float3(p, q, v);
    case 4: return float3(t, p, v);
    default: return float3(v, p, q);
  }
}
)MSL";
}

}  // namespace tetopath::osl
