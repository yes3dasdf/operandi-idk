// tetopath — OSL stdlib conformance gate (merge slice P3a / 90 M3).
//
// Pins the 66-row reference surface, the current classification of every row
// and the report contract. The table is a coverage checklist for the existing
// OSL front end; this test never evaluates shader math, never touches Metal and
// never loads an image. A row moving between `missing`, `refused` and
// `supported` is a deliberate front-end change and must update the pinned
// string below (and phase.md/90 in the same commit).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/osl_stdlib_table.h"

using namespace tetopath;

namespace {

int checks = 0;
void ok(bool condition, const std::string& what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what.c_str());
    std::exit(1);
  }
}

// One character per row, in catalog order. This is the coverage contract, not
// a cache: every row's status is asserted individually below.
constexpr char kPinnedStatus[67] =
    "ms"      // 1-2   aastep, abs
    "m"       // 3     backfacing
    "m"       // 4     blackbody
    "ssssss"  // 5-10  clamp normal/vector/point/color/float/int
    "s"       // 11    cross
    "m"       // 12    determinant
    "ss"      // 13-14 distance, dot
    "mm"      // 15-16 erf, erfc
    "s"       // 17    fabs(int)
    "m"       // 18    faceforward
    "m"       // 19    fresnel
    "m"       // 20    getmatrix
    "m"       // 21    hash
    "r"       // 22    hypot(3)
    "m"       // 23    iscameraray
    "mmm"     // 24-26 isfinite, isinf, isnan
    "s"       // 27    length
    "m"       // 28    linearstep
    "r"       // 29    log(normal, float)
    "m"       // 30    luminance
    "sssssss" // 31-37 max, min, mix normal/vector/point/color/float
    "m"       // 38    name
    "ss"      // 39-40 normalize normal/vector
    "m"       // 41    rampup
    "s"       // 42    raytype("camera")
    "m"       // 43    reflect
    "m"       // 44    rotate
    "mmmmm"   // 45-49 select normal/vector/point/color/float
    "m"       // 50    smooth_linearstep
    "ssss"    // 51-54 smoothstep float/color/vector, sqr
    "mmmmm"   // 55-59 step color/point/vector/normal/float
    "sss"     // 60-62 transform normal/vector/point
    "mm"      // 63-64 transformc, transformu
    "m"       // 65    transpose
    "m"       // 66    wavelength_color
    ;

constexpr std::size_t pinned_length(const char* text) {
  std::size_t length = 0;
  while (text[length] != '\0') ++length;
  return length;
}

static_assert(pinned_length(kPinnedStatus) == 66,
              "the pinned status string must have one character per row");

char pinned_char(OslStdlibStatus status) {
  switch (status) {
    case OslStdlibStatus::kSupported: return 's';
    case OslStdlibStatus::kRefused: return 'r';
    case OslStdlibStatus::kMissing: return 'm';
  }
  return '?';
}

bool is_named_refusal(const std::string& detail) {
  return detail.rfind("sema/", 0) == 0 || detail.rfind("msl/", 0) == 0;
}

}  // namespace

int main() {
  const std::vector<OslStdlibRow>& rows = osl_stdlib_rows();
  ok(rows.size() == 66, "the reference surface is 66 rows");

  // 44 distinct names; overloads are separate rows.
  std::vector<std::string> names;
  std::size_t stubs = 0;
  for (const OslStdlibRow& row : rows) {
    bool seen = false;
    for (const std::string& name : names) {
      if (name == row.name) { seen = true; break; }
    }
    if (!seen) names.push_back(row.name);
    if (row.reference_stub) ++stubs;
    ok(std::strlen(row.probe) > 0, std::string("row '") + row.name +
                                      "' carries a probe statement");
  }
  ok(names.size() == 44, "44 distinct reference names (got " +
                             std::to_string(names.size()) + ")");
  ok(stubs == 7, "seven rows are reference stubs (got " +
                     std::to_string(stubs) + ")");

  const std::vector<OslStdlibResult> results = run_osl_stdlib_selftest();
  ok(results.size() == rows.size(), "one result per row");

  std::size_t supported = 0;
  std::size_t refused = 0;
  std::size_t missing = 0;
  for (std::size_t index = 0; index < results.size(); ++index) {
    const OslStdlibResult& result = results[index];
    const std::string label =
        std::string(rows[index].name) + " #" + std::to_string(index + 1);

    ok(result.row == &rows[index], label + ": result points at its row");
    ok(pinned_char(result.status) == kPinnedStatus[index],
       label + ": pinned status '" + std::string(1, kPinnedStatus[index]) +
           "' (got '" + std::string(1, pinned_char(result.status)) + "')");

    switch (result.status) {
      case OslStdlibStatus::kSupported:
        ++supported;
        ok(result.frontend_ok, label + ": supported rows lower to IR");
        ok(result.emitter_ok, label + ": supported rows emit MSL");
        ok(result.detail.empty(), label + ": supported rows carry no refusal");
        break;
      case OslStdlibStatus::kRefused:
        ++refused;
        ok(is_named_refusal(result.detail),
           label + ": a refusal names its code, got '" + result.detail + "'");
        break;
      case OslStdlibStatus::kMissing:
        ++missing;
        ok(result.detail.rfind("sema/unknown-function", 0) == 0,
           label + ": a missing row is an unknown-function diagnostic (got '" +
               result.detail + "')");
        break;
    }
  }

  ok(supported == 29, "29 rows currently compile end to end (got " +
                          std::to_string(supported) + ")");
  ok(refused == 2, "2 rows are refused by arity (got " +
                       std::to_string(refused) + ")");
  ok(missing == 35, "35 rows are missing from the front end (got " +
                        std::to_string(missing) + ")");

  // The two refusals are signature gaps, not unknown names: they must keep
  // naming the arity so a future implementation cannot silently widen them.
  const std::size_t hypot_row = 21;  // zero-based row 22
  const std::size_t log_row = 28;    // zero-based row 29
  ok(results[hypot_row].status == OslStdlibStatus::kRefused,
     "hypot(3) stays a named refusal until it is implemented");
  ok(results[hypot_row].detail.find("sema/arity-mismatch") == 0,
     "hypot(3) refusal is an arity diagnostic");
  ok(results[log_row].status == OslStdlibStatus::kRefused,
     "log(normal, float) stays a named refusal until it is implemented");
  ok(results[log_row].detail.find("sema/arity-mismatch") == 0,
     "log(normal, float) refusal is an arity diagnostic");

  // Determinism: the report is a pure host compile, so two runs agree exactly.
  const std::vector<OslStdlibResult> again = run_osl_stdlib_selftest();
  for (std::size_t index = 0; index < results.size(); ++index) {
    ok(again[index].status == results[index].status,
       std::string(rows[index].name) + ": status is deterministic");
    ok(again[index].detail == results[index].detail,
       std::string(rows[index].name) + ": refusal text is deterministic");
  }

  // The printer reports the same non-supported count and is not empty.
  std::FILE* report = std::tmpfile();
  ok(report != nullptr, "tmpfile for the report");
  const std::size_t unsupported = print_osl_stdlib_selftest(report);
  ok(unsupported == refused + missing,
     "the report counts every non-supported row");
  ok(std::fflush(report) == 0, "report flush");
  ok(std::fseek(report, 0, SEEK_END) == 0, "report seek");
  const long bytes = std::ftell(report);
  ok(bytes > 0, "the report is written");
  std::fclose(report);

  std::printf("osl_stdlib_smoke: %d checks, %zu supported, %zu refused, "
              "%zu missing\n",
              checks, supported, refused, missing);
  return 0;
}
