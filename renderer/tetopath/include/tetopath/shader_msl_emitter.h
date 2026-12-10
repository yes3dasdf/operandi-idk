// tetopath — node graph → MSL source generation.
//
// This is the source-generation step that replaces the removed Metal-side
// `ShaderProgram` interpreter (docs/design/29 §2.4,
// docs/modeling-backend.md). It consumes the compiler's closed
// `ShaderProgram` IR and writes straight-line MSL: one `[[visible]]` surface
// entry plus one inline function per present channel. There is no opcode
// array, no dispatch loop, and no VM in the generated code.
//
// The CPU evaluator in `src/core/shader_program.cpp` stays the oracle. The
// emitter mirrors its per-op formulas exactly; image lookups use the same
// manual bilinear/wrap/linearize rule over a Metal texture so the generated
// code and the oracle see the same values.
//
// Naming is content-addressed (shader_name.h): `tp_surface_<hash>` and
// `tp_channel_<hash>_<n>`. The manifest records the source document, material,
// shader, channels, images, and texture bindings for diagnostics.
#pragma once

#include <cstdint>
#include <string>

#include "tetopath/shader_program.h"

namespace tetopath {

struct ShaderMslOptions {
  // Prefix for generated internal names. Keep `tp` for node-graph programs;
  // the OSL emitter uses `osl` (shader_name.h).
  std::string prefix = "tp";
};

struct ShaderMslArtifact {
  std::string source;
  std::string manifest_json;
  std::string hash;            // 16 hex digits, no prefix
  std::string entry_name;      // tp_surface_<hash>
  std::string context_struct;  // TpCtx_<hash>
  std::string surface_struct;  // TpSurface_<hash>
};

struct ShaderMslError {
  std::string op;
  int index = -1;
  std::string message;

  std::string format() const {
    std::string out;
    if (!op.empty()) out = "op '" + op + "'";
    if (index >= 0) {
      if (!out.empty()) out += " at ";
      out += "index " + std::to_string(index);
    }
    if (!out.empty()) out += ": ";
    out += message;
    return out;
  }
};

// Stable content hash of the graph: schema, family, ops, image references,
// and channel ranges. Source names and diagnostics are deliberately excluded
// so identical graphs dedupe across documents.
uint64_t shader_program_hash(const ShaderProgram& program);

// Emit MSL + manifest. Returns false only for a malformed ShaderProgram
// (stack underflow, unknown opcode, out-of-range channel). A graph the
// MaterialX compiler accepted must always emit.
bool emit_shader_program_msl(const ShaderProgram& program,
                             const ShaderMslOptions& options,
                             ShaderMslArtifact* out, ShaderMslError* err);

}  // namespace tetopath
