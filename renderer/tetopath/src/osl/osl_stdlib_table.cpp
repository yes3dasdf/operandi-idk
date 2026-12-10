// tetopath — OSL standard-library conformance table (implementation).
//
// See include/tetopath/osl_stdlib_table.h for the contract. The probes are
// ordinary OSL: the only inputs are the literal-valued locals in the preamble,
// so a row never depends on the renderer, an image or a device. The selftest
// runs the same `compile_osl_source` -> `emit_msl` path the plan pipeline uses;
// it does not compile a metallib and does not evaluate anything on the GPU.
#include "tetopath/osl_stdlib_table.h"

#include <iterator>
#include <string>

#include "osl/frontend/frontend.h"
#include "osl/msl_emitter.h"
#include "osl/osl_probe_runner.h"

namespace tetopath {
namespace {

// Fixed literal inputs shared by every probe. Names carry a trailing underscore
// so a probe can never collide with an OSL keyword or a function name.
const char kProbePreamble[] =
    "    float a_ = 0.5;\n"
    "    float b_ = 0.25;\n"
    "    float c_ = 0.75;\n"
    "    int i_ = 2;\n"
    "    int j_ = 3;\n"
    "    color ca_ = color(0.25, 0.5, 0.75);\n"
    "    color cb_ = color(0.5, 0.25, 0.125);\n"
    "    point pa_ = point(0.1, 0.2, 0.3);\n"
    "    point pb_ = point(0.4, 0.5, 0.6);\n"
    "    vector va_ = vector(1.0, 0.0, 0.0);\n"
    "    vector vb_ = vector(0.0, 1.0, 0.0);\n"
    "    normal na_ = normal(0.0, 0.0, 1.0);\n"
    "    normal nb_ = normal(0.0, 1.0, 0.0);\n"
    "    matrix m_ = matrix(0.5);\n";

// The 66 reference overloads, in catalog order. `probe` is a statement block
// that writes the shader's `result` output; anything a row needs beyond the
// preamble is declared inside the probe.
const OslStdlibRow kRows[] = {
    {"aastep", "float", "float edge, float s, float dedge, float ds",
     "result = aastep(a_, b_, 0.01, 0.02);", false},
    {"abs", "int", "int x", "result = abs(i_);", false},
    {"backfacing", "int", "", "result = backfacing();", true},
    {"blackbody", "color", "float temperatureK",
     "color t = blackbody(6500.0); result = t[0];", false},
    {"clamp", "normal", "normal x, normal minval, normal maxval",
     "normal t = clamp(na_, nb_, na_); result = t[0];", false},
    {"clamp", "vector", "vector x, vector minval, vector maxval",
     "vector t = clamp(va_, vb_, va_); result = t[0];", false},
    {"clamp", "point", "point x, point minval, point maxval",
     "point t = clamp(pa_, pb_, pa_); result = t[0];", false},
    {"clamp", "color", "color x, color minval, color maxval",
     "color t = clamp(ca_, cb_, ca_); result = t[0];", false},
    {"clamp", "float", "float x, float minval, float maxval",
     "result = clamp(a_, b_, c_);", false},
    {"clamp", "int", "int x, int minval, int maxval",
     "result = clamp(i_, 1, 3);", false},
    {"cross", "vector", "vector a, vector b",
     "vector t = cross(va_, vb_); result = t[0];", false},
    {"determinant", "float", "matrix m", "result = determinant(m_);", false},
    {"distance", "float", "point a, point b",
     "result = distance(pa_, pb_);", false},
    {"dot", "float", "vector a, vector b", "result = dot(va_, vb_);", false},
    {"erf", "float", "float x", "result = erf(a_);", false},
    {"erfc", "float", "float x", "result = erfc(a_);", false},
    {"fabs", "int", "int x", "result = fabs(i_);", false},
    {"faceforward", "vector", "vector N, vector I, vector Nref",
     "vector t = faceforward(va_, vb_, na_); result = t[0];", false},
    {"fresnel", "void",
     "vector I, normal N, float eta, output float Kr, output float Kt, "
     "output vector R, output vector T",
     "float kr = 0.0; float kt = 0.0; vector rr = va_; vector tt = va_;\n"
     "    fresnel(va_, na_, 1.5, kr, kt, rr, tt); result = kr;",
     false},
    {"getmatrix", "int", "string fromspace, output matrix M",
     "matrix gm = m_; int gok = getmatrix(\"camera\", gm); result = gok;",
     true},
    {"hash", "int", "int u", "result = hash(i_);", false},
    {"hypot", "float", "float a, float b, float c",
     "result = hypot(a_, b_, c_);", false},
    {"iscameraray", "int", "", "result = iscameraray();", true},
    {"isfinite", "int", "float x", "result = isfinite(a_);", false},
    {"isinf", "int", "float x", "result = isinf(a_);", false},
    {"isnan", "int", "float x", "result = isnan(a_);", false},
    {"length", "float", "vector v", "result = length(va_);", false},
    {"linearstep", "float", "float edge0, float edge1, float x",
     "result = linearstep(a_, b_, c_);", false},
    {"log", "normal", "normal a, float b",
     "normal t = log(na_, 2.0); result = t[0];", false},
    {"luminance", "float", "color c", "result = luminance(ca_);", false},
    {"max", "int", "int a, int b", "result = max(i_, j_);", false},
    {"min", "int", "int a, int b", "result = min(i_, j_);", false},
    {"mix", "normal", "normal x, normal y, float a",
     "normal t = mix(na_, nb_, a_); result = t[0];", false},
    {"mix", "vector", "vector x, vector y, vector a",
     "vector t = mix(va_, vb_, a_); result = t[0];", false},
    {"mix", "point", "point x, point y, point a",
     "point t = mix(pa_, pb_, a_); result = t[0];", false},
    {"mix", "color", "color x, color y, color a",
     "color t = mix(ca_, cb_, a_); result = t[0];", false},
    {"mix", "float", "float x, float y, float a",
     "result = mix(a_, b_, c_);", false},
    {"name", "normal", "normal x",
     "normal t = name(na_); result = t[0];", true},
    {"normalize", "normal", "normal v",
     "normal t = normalize(na_); result = t[0];", false},
    {"normalize", "vector", "vector v",
     "vector t = normalize(va_); result = t[0];", false},
    {"rampup", "float", "float x, float r", "result = rampup(a_, b_);", false},
    {"raytype", "int", "string typename",
     "result = raytype(\"camera\");", true},
    {"reflect", "vector", "vector I, vector N",
     "vector t = reflect(va_, na_); result = t[0];", false},
    {"rotate", "point", "point p, float angle, point a, point b",
     "point t = rotate(pa_, a_, pb_, pa_); result = t[0];", false},
    {"select", "normal", "normal x, normal y, normal cond",
     "normal t = select(na_, nb_, na_); result = t[0];", false},
    {"select", "vector", "vector x, vector y, vector cond",
     "vector t = select(va_, vb_, va_); result = t[0];", false},
    {"select", "point", "point x, point y, point cond",
     "point t = select(pa_, pb_, pa_); result = t[0];", false},
    {"select", "color", "color x, color y, color cond",
     "color t = select(ca_, cb_, ca_); result = t[0];", false},
    {"select", "float", "float x, float y, float cond",
     "result = select(a_, b_, c_);", false},
    {"smooth_linearstep", "float", "float edge0, float edge1, float x, float eps",
     "result = smooth_linearstep(a_, b_, c_, 0.01);", false},
    {"smoothstep", "float", "float edge0, float edge1, float x",
     "result = smoothstep(a_, b_, c_);", false},
    {"smoothstep", "color", "color edge0, color edge1, color in",
     "color t = smoothstep(ca_, cb_, ca_); result = t[0];", false},
    {"smoothstep", "vector", "vector edge0, vector edge1, vector in",
     "vector t = smoothstep(va_, vb_, va_); result = t[0];", false},
    {"sqr", "float", "float x", "result = sqr(a_);", false},
    {"step", "color", "color edge, color x",
     "color t = step(ca_, cb_); result = t[0];", false},
    {"step", "point", "point edge, point x",
     "point t = step(pa_, pb_); result = t[0];", false},
    {"step", "vector", "vector edge, vector x",
     "vector t = step(va_, vb_); result = t[0];", false},
    {"step", "normal", "normal edge, normal x",
     "normal t = step(na_, nb_); result = t[0];", false},
    {"step", "float", "float edge, float x", "result = step(a_, b_);", false},
    {"transform", "normal", "matrix Mto, normal p",
     "normal t = transform(m_, na_); result = t[0];", false},
    {"transform", "vector", "matrix Mto, vector p",
     "vector t = transform(m_, va_); result = t[0];", false},
    {"transform", "point", "matrix Mto, point p",
     "point t = transform(m_, pa_); result = t[0];", false},
    {"transformc", "color", "string from, string to, color c",
     "color t = transformc(\"linear\", \"sRGB\", ca_); result = t[0];", true},
    {"transformu", "float", "string tounits, float x",
     "result = transformu(\"m\", a_);", true},
    {"transpose", "matrix", "matrix m",
     "matrix t = transpose(m_); result = 0.0;", false},
    {"wavelength_color", "color", "float wavelength_nm",
     "color t = wavelength_color(550.0); result = t[0];", false},
};

static_assert(sizeof(kRows) / sizeof(kRows[0]) == 66,
              "the OSL stdlib reference surface is 66 rows; update the plan "
              "document and the smoke test when it changes");

std::string probe_source(const char* probe) {
  std::string source =
      "shader osl_stdlib_probe(output float result = 0.0)\n{\n";
  source += kProbePreamble;
  source += "    ";
  source += probe;
  source += "\n}\n";
  return source;
}

// The first error the front end reported, as a stable one-line token.
OslStdlibResult probe_row(const OslStdlibRow& row) {
  OslStdlibResult result;
  result.row = &row;

  const osl::probe_runner::Outcome outcome =
      osl::probe_runner::run(probe_source(row.probe),
                             std::string("stdlib:") + row.name);
  switch (outcome.status) {
    case osl::probe_runner::Status::kSupported:
      result.status = OslStdlibStatus::kSupported;
      break;
    case osl::probe_runner::Status::kRefused:
      result.status = OslStdlibStatus::kRefused;
      break;
    case osl::probe_runner::Status::kMissing:
      result.status = OslStdlibStatus::kMissing;
      break;
  }
  result.detail = outcome.detail;
  result.frontend_ok = outcome.frontend_ok;
  result.emitter_ok = outcome.emitter_ok;
  return result;
}

std::string one_line(std::string text) {
  for (char& c : text) {
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  }
  return text;
}

int status_width() { return 9; }

}  // namespace

const char* osl_stdlib_status_name(OslStdlibStatus status) {
  switch (status) {
    case OslStdlibStatus::kSupported: return "supported";
    case OslStdlibStatus::kRefused: return "refused";
    case OslStdlibStatus::kMissing: return "missing";
  }
  return "unknown";
}

const std::vector<OslStdlibRow>& osl_stdlib_rows() {
  static const std::vector<OslStdlibRow> rows(
      std::begin(kRows), std::end(kRows));
  return rows;
}

std::vector<OslStdlibResult> run_osl_stdlib_selftest() {
  const std::vector<OslStdlibRow>& rows = osl_stdlib_rows();
  std::vector<OslStdlibResult> results;
  results.reserve(rows.size());
  for (const OslStdlibRow& row : rows) results.push_back(probe_row(row));
  return results;
}

std::size_t print_osl_stdlib_selftest(std::FILE* out) {
  if (out == nullptr) out = stdout;
  const std::vector<OslStdlibResult> results = run_osl_stdlib_selftest();

  std::fprintf(out,
               "osl stdlib conformance: %zu rows "
               "(front end -> IR -> MSL; no device)\n",
               results.size());
  std::fprintf(out, "  %-3s %-*s %-22s %-8s %s\n", "#", status_width(),
               "status", "name", "return", "signature / refusal");

  std::size_t supported = 0;
  std::size_t refused = 0;
  std::size_t missing = 0;
  std::size_t stubbed = 0;
  for (std::size_t index = 0; index < results.size(); ++index) {
    const OslStdlibResult& result = results[index];
    const OslStdlibRow& row = *result.row;
    switch (result.status) {
      case OslStdlibStatus::kSupported: ++supported; break;
      case OslStdlibStatus::kRefused: ++refused; break;
      case OslStdlibStatus::kMissing: ++missing; break;
    }
    if (row.reference_stub) ++stubbed;

    std::string tail = row.args;
    if (result.status == OslStdlibStatus::kSupported) {
      if (row.reference_stub) tail += "  [reference stub]";
    } else {
      tail = one_line(result.detail);
    }
    std::fprintf(out, "  %-3zu %-*s %-22s %-8s %s\n", index + 1,
                 status_width(), osl_stdlib_status_name(result.status),
                 row.name, row.return_type, tail.c_str());
  }

  std::fprintf(out,
               "osl stdlib: %zu supported, %zu refused, %zu missing "
               "(%zu reference stubs)\n",
               supported, refused, missing, stubbed);
  return refused + missing;
}

}  // namespace tetopath
