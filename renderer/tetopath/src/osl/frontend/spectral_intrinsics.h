// tetopath — Spectral OSL intrinsic classification (design/65 §6.1).
//
// Spectral ships its own `spectral-oslintrin.h` with intrinsic calls that are
// lowered to Spectral's CUDA snippets, not to portable OSL. The front end must
// never drop one of these calls: every name is listed here with an explicit
// disposition. `kLower` names the teto construct the call becomes; `kRefuse`
// names what is missing so F2/F4/F8 can report a located refusal instead of
// guessing. This table is shared by the parser/checker and the tests.
#pragma once

#include <cstddef>
#include <string_view>

namespace tetopath::osl::frontend {

enum class SpectralDisposition {
  kLower,   // translate to an existing OSL/IR construct
  kRefuse,  // recognized, but refused by name until a later phase
};

struct SpectralIntrinsic {
  const char* name;
  SpectralDisposition disposition;
  // Target construct for `kLower`; empty for `kRefuse`.
  const char* lowering;
  // Stable human reason. For `kLower` it names the lowering; for `kRefuse` it
  // names exactly what is missing.
  const char* reason;
};

// The complete table, in declaration order. `count` receives the length.
const SpectralIntrinsic* spectral_intrinsics(std::size_t* count);

// Look up a callable name. Returns null for anything that is not an Spectral
// intrinsic (including ordinary OSL names such as `getattribute`).
const SpectralIntrinsic* find_spectral_intrinsic(std::string_view name);

bool is_spectral_intrinsic(std::string_view name);

const char* spectral_disposition_name(SpectralDisposition disposition);

}  // namespace tetopath::osl::frontend
