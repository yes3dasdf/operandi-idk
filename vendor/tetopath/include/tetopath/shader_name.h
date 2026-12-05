// tetopath — content-addressed internal shader names.
//
// Every generated MSL program is named from the *content* of the program it
// lowers, never from a user-authored shader or material name. That gives one
// stable convention for both source generators:
//
//   OSL   .oso → typed IR      → osl_<role>_<hash>
//   graph ShaderProgram → MSL  → tp_<role>_<hash>
//
// The hash is the 64-bit FNV-1a of the canonical program (see
// `shader_program_hash` and `ir::hash_ir`). Diagnostic names stay in the
// manifest, so two different graphs can share generated code and the cache
// key is the code identity rather than a scene name.
//
// Contract: docs/design/29-osl-gpu-compiler.md §3.2/§7.1.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace tetopath {

// 16 lowercase hex digits, no `0x` prefix (valid in an MSL identifier).
inline std::string shader_hash_token(uint64_t hash) {
  char buffer[17];
  std::snprintf(buffer, sizeof(buffer), "%016llx",
                static_cast<unsigned long long>(hash));
  return std::string(buffer);
}

// `<prefix>_<role>_<hash>`, e.g. `osl_sdf_3f2a...` or `tp_surface_3f2a...`.
inline std::string shader_internal_name(const std::string& prefix,
                                        const std::string& role,
                                        uint64_t hash) {
  return prefix + "_" + role + "_" + shader_hash_token(hash);
}

// Wave key (design/29 §7.1): which generated programs can share one compiled
// library + one visible-function table. Program content (ops, image *refs*)
// does NOT belong in the key — programs in a wave must agree on the *call
// ABI* only, the same rule the reference uses to pack specialization waves:
// same key ⇒ same parameter/result layout, i.e. one dispatchable table.
//
//   OSL        `osl@<role>@<param-tail>@<output-tail>`
//   node graph `tp@surface@<presence-mask>t<image-count>`
//
// The per-program content hash remains the function selector *inside* the
// table; the wave key is for grouping. `tail` uses identifier-safe characters
// `[a-z0-9_]` only (the whole key is a grouping key, not an identifier).
inline std::string shader_wave_key(const std::string& kind,
                                   const std::string& role,
                                   const std::string& tail) {
  return kind + "@" + role + "@" + tail;
}

}  // namespace tetopath
