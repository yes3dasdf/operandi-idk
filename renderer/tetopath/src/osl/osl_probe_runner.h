// tetopath — shared OSL conformance probe runner (merge slices P3a–P3d).
//
// One place that compiles a probe through the ordinary pipeline
//
//   source -> preprocessor -> lexer -> parser -> sema -> lowering -> IR -> MSL
//
// and reduces the outcome to supported / refused / missing. The stdlib table
// (P3a) and the context/texture/procedural tables (P3b–P3d) share it so the
// status vocabulary and the diagnostic rules cannot drift apart.
//
// This is test-only infrastructure: it never loads an image, never invokes
// Metal and never reads a catalog file. A named refusal is a *result*, not an
// error — the gate pins it like any other row.
#pragma once

#include <string>

#include "osl/frontend/frontend.h"
#include "osl/msl_emitter.h"

namespace tetopath::osl::probe_runner {

enum class Status {
  kSupported,
  kRefused,
  kMissing,
};

struct Outcome {
  Status status = Status::kMissing;
  std::string detail;
  bool frontend_ok = false;
  bool emitter_ok = false;
};

inline std::string first_frontend_error(
    const frontend::DiagnosticSink& sink) {
  for (const frontend::Diagnostic& diagnostic : sink.diagnostics()) {
    if (diagnostic.severity != frontend::DiagnosticSeverity::kError) continue;
    return diagnostic.code + ": " + diagnostic.message;
  }
  return "unknown: the front end refused the probe without a diagnostic";
}

inline bool is_missing_diagnostic(const frontend::DiagnosticSink& sink) {
  for (const frontend::Diagnostic& diagnostic : sink.diagnostics()) {
    if (diagnostic.code == "sema/unknown-function") return true;
  }
  return false;
}

// Compile `source` and emit MSL. `label` becomes the compile path so a failing
// row is identifiable in a diagnostic.
inline Outcome run(const std::string& source, const std::string& label) {
  Outcome result;

  frontend::CompileOptions options;
  options.path = "<osl-conformance:" + label + ">";
  options.lower_to_ir = true;

  frontend::DiagnosticSink sink;
  frontend::CompileResult compiled =
      frontend::compile_osl_source(source, options, &sink);
  if (!compiled.ok) {
    result.status = is_missing_diagnostic(sink) ? Status::kMissing
                                                : Status::kRefused;
    result.detail = first_frontend_error(sink);
    return result;
  }
  result.frontend_ok = true;

  MslEmitOptions emit_options;
  emit_options.role = "pattern";
  emit_options.source_kind = "osl";
  emit_options.frontend_version = compiled.frontend_version;

  MslArtifact artifact;
  MslError error;
  if (!emit_msl(compiled.module, emit_options, &artifact, &error)) {
    result.status = Status::kRefused;
    result.detail = "msl/" + error.op + ": " + error.message;
    return result;
  }
  result.emitter_ok = true;
  result.status = Status::kSupported;
  return result;
}

}  // namespace tetopath::osl::probe_runner
