// tetopath — OSL shading-context / texture / procedural conformance tables
// (merge slices P3b–P3d, docs/design/90-tetorender-merge.md M4–M6,
// phase.md P3).
//
// These are coverage checklists, not a second OSL runtime. Every row names one
// row of the superseded reference renderer's surface and carries a probe
// written in OSL. The probe is compiled by the ordinary pipeline
//
//   source -> preprocessor -> lexer -> parser -> sema -> lowering -> IR -> MSL
//
// and reported as supported | refused | missing, exactly like the P3a stdlib
// table. The run is pure host work: no image is loaded, no Metal device is
// created and no catalog file is read.
//
// Two row shapes are recorded:
//
//   * context rows are standard OSL `getattribute` names (P3b). The probe calls
//     the name directly, so `supported` means the emitter answers that exact
//     attribute; every name outside the hit payload is a *named refusal*.
//   * texture/procedural rows are reference-renderer wrapper names that are not
//     OSL builtins (P3c/P3d). Those rows are marked `reference_only` and their
//     probe exercises the native OSL operation or shared primitive the wrapper
//     is built on. The report says so on every such row; it never claims the
//     wrapper name itself compiles.
//
// Status vocabulary is the P3a one:
//   supported — the probe lowers to IR and emits MSL
//   refused   — a named diagnostic refuses the probe (arity, type, key set)
//   missing   — the front end does not know the name at all
//
// A named refusal is a pass. The row sets are closed and pinned by
// `tests/osl_conformance_smoke.cpp`; adding or removing a row changes the
// merged reference surface and must be deliberate.
#pragma once

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "tetopath/osl_stdlib_table.h"  // OslStdlibStatus (shared vocabulary)

namespace tetopath {

enum class OslConformanceArea {
  kContext,     // P3b: the 26-key shading context
  kTexture,     // P3c: the 22 texture/UV rows
  kProcedural,  // P3d: the 62 procedural/noise rows
};

const char* osl_conformance_area_name(OslConformanceArea area);

// One reference row. `return_type`/`args` are the reference signature display
// text. `probe` is the OSL statement body the selftest compiles. `note` names
// the native operation or shared primitive the row maps onto. `reference_only`
// marks a wrapper name that is not an OSL builtin: the probe covers the
// underlying operation, not the name.
struct OslConformanceRow {
  const char* name;
  const char* return_type;
  const char* args;
  const char* probe;
  const char* note;
  bool reference_only;
};

// The rows for one area, in reference catalog order.
const std::vector<OslConformanceRow>& osl_conformance_rows(
    OslConformanceArea area);

struct OslConformanceResult {
  const OslConformanceRow* row = nullptr;
  OslStdlibStatus status = OslStdlibStatus::kMissing;
  std::string detail;  // named refusal / miss reason, empty when supported
  bool frontend_ok = false;
  bool emitter_ok = false;
};

// Compiles every probe in `area`.
std::vector<OslConformanceResult> run_osl_conformance_selftest(
    OslConformanceArea area);

// Prints one area's report. Returns the number of rows that are not
// `supported`.
std::size_t print_osl_conformance_selftest(OslConformanceArea area,
                                           std::FILE* out);

// Prints all three reports. Returns the total unsupported row count.
std::size_t print_osl_conformance_all(std::FILE* out);

}  // namespace tetopath
