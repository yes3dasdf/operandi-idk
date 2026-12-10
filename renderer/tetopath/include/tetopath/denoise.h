// tetopath — optional denoise backend seam.
//
// The post stack owns the blend and background policy; this module only turns
// a linear HDR beauty buffer into a filtered linear HDR buffer. Stage 1 uses
// Intel Open Image Denoise when it is compiled in (TETOPATH_HAVE_OIDN), with
// the existing bilateral filter in post.cpp as the explicit fallback.
#pragma once

#include <string>

namespace tetopath {

struct DenoiseSettings {
  // "fast", "balanced", or "high". Unknown values are an error at the scene
  // boundary, not a silent fallback.
  std::string quality = "fast";
  // "auto", "cpu", or "metal". "auto" lets OIDN choose its fastest device.
  std::string device = "auto";
};

// True when the library was compiled with OIDN support. A true value does not
// guarantee that a device can be created; `denoise_apply` reports that.
bool denoise_available();

// Filters `color` (w*h*3 linear RGB) into `out`. `albedo` and `normal` are
// optional guides; both must be non-null to be used. The output is not blended
// with the input here. On failure, returns false, sets `err`, and leaves `out`
// unspecified. `status`, when non-null, receives a short backend/timing label
// (for the app status line).
bool denoise_apply(const float* color, int w, int h, const float* albedo,
                   const float* normal, const DenoiseSettings& settings,
                   float* out, std::string* status, std::string* err);

}  // namespace tetopath
