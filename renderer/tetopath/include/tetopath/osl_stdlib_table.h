// tetopath — OSL standard-library conformance table (design/65 F2–F4,
// docs/design/90-tetorender-merge.md M3, phase.md P3a).
//
// The table is a coverage checklist, not a second evaluator. Each row names one
// overload of the OSL standard library that the superseded reference renderer
// exercised, and carries a small probe statement written in OSL. The selftest
// compiles the probe through the ordinary pipeline
//
//   source -> preprocessor -> lexer -> parser -> sema -> lowering -> IR -> MSL
//
// and reports, per row, whether the front end and the MSL emitter accept it.
// A row that is not implemented is reported as a *named refusal* (the front-end
// diagnostic code or the emitter op) and never as a silent value.
//
// Status vocabulary:
//   supported — the probe lowers to IR and emits MSL
//   refused   — a named diagnostic refuses the probe (arity, type, emitter op)
//   missing   — the front end does not know the name at all
//
// The row set is closed and pinned by `tests/osl_stdlib_smoke.cpp`: adding or
// removing a row changes the merged reference surface and must be deliberate.
#pragma once

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace tetopath {

enum class OslStdlibStatus {
  kSupported,
  kRefused,
  kMissing,
};

const char* osl_stdlib_status_name(OslStdlibStatus status);

// One reference row. `args` is the OSL signature display text (types only, the
// same shape a compiler prints), `probe` is the statement that computes the
// probe's `result` output, and `reference_stub` marks rows the reference
// renderer itself only stubbed (context-dependent functions).
struct OslStdlibRow {
  const char* name;
  const char* return_type;
  const char* args;
  const char* probe;
  bool reference_stub;
};

// The 66 rows, in reference catalog order (overloads are separate rows).
const std::vector<OslStdlibRow>& osl_stdlib_rows();

struct OslStdlibResult {
  const OslStdlibRow* row = nullptr;
  OslStdlibStatus status = OslStdlibStatus::kMissing;
  // `sema/unknown-function` for a missing row, the front-end code for a
  // refused source, or `msl/<op>` when the front end lowers but the emitter
  // refuses. Empty for a supported row.
  std::string detail;
  bool frontend_ok = false;
  bool emitter_ok = false;
};

// Compiles every row's probe. Pure host work: it never loads an image, never
// invokes Metal and never reads a catalog file.
std::vector<OslStdlibResult> run_osl_stdlib_selftest();

// Prints the human-readable report used by `tetopath osl --selftest` and by the
// gate. Returns the number of rows that are not `supported`.
std::size_t print_osl_stdlib_selftest(std::FILE* out);

}  // namespace tetopath
