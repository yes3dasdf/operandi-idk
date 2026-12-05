// tetopath — Spectral OSL intrinsic classification (design/65 §6.1).
#include "osl/frontend/spectral_intrinsics.h"

namespace tetopath::osl::frontend {
namespace {

constexpr SpectralIntrinsic kIntrinsics[] = {
    // Delayed texture evaluation. Spectral binds a texture parameter and then
    // evaluates it with custom UVs. teto has no delayed-evaluation node yet,
    // and plain texture() is not equivalent: Spectral's projection/wrap state
    // and subframe behaviour live in the delayed node, not in the call.
    {"_evaluateDelayed", SpectralDisposition::kRefuse, "",
     "Spectral delayed texture evaluation needs a node-graph texture input "
     "(F8); texture() is not semantically equivalent"},
    {"_evaluateDelayedP", SpectralDisposition::kRefuse, "",
     "Spectral delayed texture evaluation with an explicit point needs a "
     "node-graph texture input (F8)"},

    // CUDA math helpers.
    {"_inversecbrt", SpectralDisposition::kRefuse, "",
     "inverse cube root has no exact OSL lowering yet; pow() differs for "
     "negative values"},
    {"_safediv", SpectralDisposition::kLower, "guarded division",
     "a / b with the fallback selected when b == 0 (component-wise)"},

    // Spectral render state and attributes.
    {"_time", SpectralDisposition::kLower, "time global",
     "the emitter exposes the OSL `time` global; the call becomes that value"},
    {"_wipes", SpectralDisposition::kRefuse, "",
     "Spectral wipe state has no teto render-settings equivalent"},
    {"_getuv", SpectralDisposition::kRefuse, "",
     "Spectral UV channels are not wired to teto UV sets yet"},
    {"_getinstanceid", SpectralDisposition::kRefuse, "",
     "Spectral instance IDs are not in the teto hit payload"},
    {"_fetchvolumeDist", SpectralDisposition::kRefuse, "",
     "fog-volume and volume-SDF sampling are not in the teto volume slice"},
    {"_fetchvolumeTex", SpectralDisposition::kRefuse, "",
     "fog-volume and volume-SDF sampling are not in the teto volume slice"},
    {"_loadattributef", SpectralDisposition::kLower, "getattribute",
     "the OSL getattribute(name, value) attribute service (F4)"},
    {"_loadattributev", SpectralDisposition::kLower, "getattribute",
     "the OSL getattribute(name, value) attribute service (F4)"},
    {"_loadrestposattribute", SpectralDisposition::kRefuse, "",
     "Spectral rest-position attributes are not in the teto attribute service"},
    {"_loadrestnormalattribute", SpectralDisposition::kRefuse, "",
     "Spectral rest-normal attributes are not in the teto attribute service"},

    // Spectral functions. tetopath shades RGB; none of these has a lossless
    // RGB equivalent, so they stay named refusals rather than approximations.
    {"_gaussian", SpectralDisposition::kRefuse, "",
     "tetopath shades RGB; a Gaussian spectrum has no lossless RGB "
     "equivalent"},
    {"_squareSpectrum", SpectralDisposition::kRefuse, "",
     "tetopath shades RGB; a square spectrum has no lossless RGB equivalent"},
    {"_triangularSpectrum", SpectralDisposition::kRefuse, "",
     "tetopath shades RGB; a triangular spectrum has no lossless RGB "
     "equivalent"},
    {"_spectrum", SpectralDisposition::kRefuse, "",
     "tetopath shades RGB; spectral colour construction is not supported"},
    {"_arraySpectrum", SpectralDisposition::kRefuse, "",
     "tetopath shades RGB; array-backed spectra are not supported"},
    {"_whiteLightSpectrum", SpectralDisposition::kRefuse, "",
     "tetopath shades RGB; the user white-light spectrum is not supported"},
    {"_hueshift", SpectralDisposition::kRefuse, "",
     "Spectral's spectral hue shift has no teto RGB implementation yet"},

    // Baking and debugging.
    {"_findBakingPrimitive", SpectralDisposition::kRefuse, "",
     "baking primitives are not part of the teto render"},
    {"_debugprint", SpectralDisposition::kRefuse, "",
     "Spectral debug printing has no teto equivalent"},
    {"_debugprintpx", SpectralDisposition::kRefuse, "",
     "Spectral per-pixel debug printing has no teto equivalent"},
    {"_meshletIdRgb", SpectralDisposition::kRefuse, "",
     "meshlet IDs are not in the teto hit payload"},
};

}  // namespace

const SpectralIntrinsic* spectral_intrinsics(std::size_t* count) {
  if (count) *count = sizeof(kIntrinsics) / sizeof(kIntrinsics[0]);
  return kIntrinsics;
}

const SpectralIntrinsic* find_spectral_intrinsic(std::string_view name) {
  const std::size_t count = sizeof(kIntrinsics) / sizeof(kIntrinsics[0]);
  for (std::size_t i = 0; i < count; ++i) {
    if (name == kIntrinsics[i].name) return &kIntrinsics[i];
  }
  return nullptr;
}

bool is_spectral_intrinsic(std::string_view name) {
  return find_spectral_intrinsic(name) != nullptr;
}

const char* spectral_disposition_name(SpectralDisposition disposition) {
  switch (disposition) {
    case SpectralDisposition::kLower: return "lower";
    case SpectralDisposition::kRefuse: return "refuse";
  }
  return "refuse";
}

}  // namespace tetopath::osl::frontend
