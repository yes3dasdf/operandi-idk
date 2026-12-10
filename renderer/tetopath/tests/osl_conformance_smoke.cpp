// tetopath — OSL context/texture/procedural conformance gate (merge slices
// P3b–P3d, docs/design/90-tetorender-merge.md M4–M6, phase.md P3).
//
// Pins the three reference row sets, the current classification of every row
// and the report contract. This is a coverage checklist for the existing OSL
// front end and MSL emitter: it never evaluates shader math, never touches
// Metal and never loads an image. A row moving between `missing`, `refused`
// and `supported` is a deliberate front-end/emitter change and must update the
// pinned string below (and phase.md/90 in the same commit).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/osl_conformance.h"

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

char pinned_char(OslStdlibStatus status) {
  switch (status) {
    case OslStdlibStatus::kSupported: return 's';
    case OslStdlibStatus::kRefused: return 'r';
    case OslStdlibStatus::kMissing: return 'm';
  }
  return '?';
}

// P3b: 26 context keys, in reference ABI order.
//   1-9   camera:*                 r  (no camera state in OslHit)
//   10    shutter                  s  (OslHit.time)
//   11-13 shutter_open/close/rel   r  (no shutter interval)
//   14-20 hit:offset/t/.../uv      r  (no transport lanes)
//   21    hit:smooth-normal        s  (OslHit.N)
//   22-25 hit:w/local-dir, pixel,  r
//   26    osl:version              s
constexpr char kPinnedContext[] =
    "rrrrrrrrr"
    "s"
    "rrr"
    "rrrrrrr"
    "s"
    "rrrr"
    "s";
static_assert(sizeof(kPinnedContext) - 1 == 26, "26 context rows");

// P3c: all 22 reference wrapper rows map onto a supported native sampler.
constexpr char kPinnedTexture[] =
    "ssssssssssssssssssssss";
static_assert(sizeof(kPinnedTexture) - 1 == 22, "22 texture rows");

// P3d: all 62 reference effect rows map onto a supported shared primitive.
constexpr char kPinnedProcedural[] =
    "ssssssssssssssssssssssssssssssssssssssssssssssssssssssssssssss";
static_assert(sizeof(kPinnedProcedural) - 1 == 62, "62 procedural rows");

std::string report_for(OslConformanceArea area) {
  std::FILE* file = std::tmpfile();
  ok(file != nullptr, "tmpfile opens");
  char buffer[65536];
  std::size_t used = 0;
  std::rewind(file);
  print_osl_conformance_selftest(area, file);
  std::rewind(file);
  used = std::fread(buffer, 1, sizeof buffer - 1, file);
  buffer[used] = '\0';
  std::fclose(file);
  return std::string(buffer);
}

void check_rows() {
  const std::vector<OslConformanceRow>& context =
      osl_conformance_rows(OslConformanceArea::kContext);
  const std::vector<OslConformanceRow>& texture =
      osl_conformance_rows(OslConformanceArea::kTexture);
  const std::vector<OslConformanceRow>& procedural =
      osl_conformance_rows(OslConformanceArea::kProcedural);

  ok(context.size() == 26, "26 context rows");
  ok(texture.size() == 22, "22 texture rows");
  ok(procedural.size() == 62, "62 procedural rows");

  for (const OslConformanceRow& row : context) {
    ok(!row.reference_only, std::string(row.name) + " is a real OSL attribute");
    ok(row.note != nullptr && row.note[0] != '\0',
       std::string(row.name) + " records its mapping");
  }
  for (const OslConformanceRow& row : texture) {
    ok(row.reference_only,
       std::string(row.name) + " is a reference wrapper, not an OSL builtin");
    ok(row.note != nullptr && row.note[0] != '\0',
       std::string(row.name) + " records its native equivalent");
  }
  for (const OslConformanceRow& row : procedural) {
    ok(row.reference_only,
       std::string(row.name) + " is a reference effect wrapper");
    ok(row.note != nullptr && row.note[0] != '\0',
       std::string(row.name) + " records its primitive family");
  }

  // `fract` is the one duplicated reference name; everything else is distinct.
  std::size_t fract = 0;
  for (const OslConformanceRow& row : procedural) {
    if (std::strcmp(row.name, "fract") == 0) ++fract;
  }
  ok(fract == 2, "the reference procedural set has two fract overloads");
}

void check_pinned(OslConformanceArea area, const char* pinned,
                  std::size_t expected) {
  const std::vector<OslConformanceResult> results =
      run_osl_conformance_selftest(area);
  ok(results.size() == expected,
     std::string(osl_conformance_area_name(area)) + " row count");
  for (std::size_t index = 0; index < results.size(); ++index) {
    const OslConformanceResult& result = results[index];
    const std::string label =
        std::string(osl_conformance_area_name(area)) + " row " +
        std::to_string(index + 1) + " (" + result.row->name + ")";
    ok(pinned_char(result.status) == pinned[index],
       label + ": pinned status '" + std::string(1, pinned[index]) +
           "', got '" + std::string(1, pinned_char(result.status)) +
           "'" + (result.detail.empty() ? "" : " [" + result.detail + "]"));
    const bool supported = result.status == OslStdlibStatus::kSupported;
    ok(result.frontend_ok || !supported,
       label + ": a supported row compiled through the front end");
    ok(result.emitter_ok || !supported,
       label + ": a supported row emitted MSL");
    ok(supported || !result.detail.empty(),
       label + ": an unsupported row carries a named reason");
  }
}

void check_context_contract() {
  const std::vector<OslConformanceResult> results =
      run_osl_conformance_selftest(OslConformanceArea::kContext);
  for (const OslConformanceResult& result : results) {
    const std::string name = result.row->name;
    if (name == "hit:smooth-normal") {
      ok(result.status == OslStdlibStatus::kSupported,
         "hit:smooth-normal maps to OslHit.N");
    }
    if (name == "shutter") {
      ok(result.status == OslStdlibStatus::kSupported,
         "shutter maps to OslHit.time");
    }
    if (name == "osl:version") {
      ok(result.status == OslStdlibStatus::kSupported,
         "osl:version is answered by the emitter");
    }
    if (name == "camera:resolution") {
      ok(result.status == OslStdlibStatus::kRefused,
         "camera:resolution is a named refusal");
      ok(result.detail.find("camera") != std::string::npos,
         "the camera refusal names the namespace");
    }
    if (name == "hit:uv") {
      ok(result.status == OslStdlibStatus::kRefused,
         "hit:uv is refused rather than half-filled");
      ok(result.detail.find("hit:uv") != std::string::npos,
         "the hit refusal echoes the key");
    }
  }
}

void check_reports() {
  const std::string context = report_for(OslConformanceArea::kContext);
  ok(context.find("osl context conformance: 26 rows") != std::string::npos,
     "context report header");
  ok(context.find("osl context: 3 supported, 23 refused, 0 missing") !=
         std::string::npos,
     "context report counts");

  const std::string texture = report_for(OslConformanceArea::kTexture);
  ok(texture.find("osl texture conformance: 22 rows") != std::string::npos,
     "texture report header");
  ok(texture.find("osl texture: 22 supported, 0 refused, 0 missing") !=
         std::string::npos,
     "texture report counts");
  ok(texture.find("[reference-only row]") != std::string::npos,
     "texture rows are labelled reference-only");

  const std::string procedural = report_for(OslConformanceArea::kProcedural);
  ok(procedural.find("osl procedural conformance: 62 rows") !=
         std::string::npos,
     "procedural report header");
  ok(procedural.find("osl procedural: 62 supported, 0 refused, 0 missing") !=
         std::string::npos,
     "procedural report counts");

  std::FILE* file = std::tmpfile();
  ok(file != nullptr, "all-report tmpfile opens");
  const std::size_t unsupported = print_osl_conformance_all(file);
  ok(unsupported == 23, "the all-report returns the unsupported row count");
  std::fclose(file);
}

}  // namespace

int main() {
  check_rows();
  check_pinned(OslConformanceArea::kContext, kPinnedContext, 26);
  check_pinned(OslConformanceArea::kTexture, kPinnedTexture, 22);
  check_pinned(OslConformanceArea::kProcedural, kPinnedProcedural, 62);
  check_context_contract();
  check_reports();
  std::printf("osl_conformance_smoke: %d checks\n", checks);
  return 0;
}
