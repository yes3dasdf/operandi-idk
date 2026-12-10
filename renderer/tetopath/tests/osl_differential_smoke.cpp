// tetopath — O3 differential gate (docs/design/29-osl-gpu-compiler.md O3,
// docs/design/29 §3.1).
//
// Hermetic: parses the committed `differential_surface_a.oso` and
// `differential_normal_a.oso` fixtures, emits Stage A MSL, compiles it with the
// pinned Metal toolchain, and dispatches the generated entry over a hit corpus
// carrying the differential block and geometric tangents. The expected values
// are the derivative rules from OSL 1.15 (`Dx`/`Dy` are the straight-line
// derivative; `filterwidth` is sqrt(dx^2 + dy^2); `calculatenormal` and `area`
// follow cross(Dx, Dy)), not a liboslexec run. Named refusals pin the parts of
// O3 that are not landed.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "osl/ir.h"
#include "osl/msl_emitter.h"
#include "osl/oso_reader.h"
#include "tetopath/osl_surface.h"
#include "tetopath/shader_gpu.h"

using namespace tetopath;
using namespace tetopath::osl;

namespace {

int checks = 0;

void ok(bool condition, const std::string& what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what.c_str());
    std::exit(1);
  }
}

void note(const std::string& what) {
  std::printf("osl_differential_smoke: %s\n", what.c_str());
}

bool field_ok(double a, double b, double tol = 1e-5) {
  if (std::isfinite(a) != std::isfinite(b)) return false;
  if (!std::isfinite(a)) return true;
  return std::fabs(a - b) <= tol * std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

bool vec_ok(const Vec3& a, const Vec3& b, double tol = 1e-5) {
  return field_ok(a.x, b.x, tol) && field_ok(a.y, b.y, tol) &&
         field_ok(a.z, b.z, tol);
}

bool metal_compile(const std::string& msl, const std::string& air) {
  const char* metal = std::getenv("TETOPATH_OSL_METAL");
  if (metal && std::string(metal) == "0") return true;
  std::string prefix;
  if (!std::getenv("DEVELOPER_DIR") &&
      std::filesystem::exists("/Applications/Xcode.app/Contents/Developer")) {
    prefix = "DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer ";
  }
  const std::string cmd = prefix + "xcrun -sdk macosx metal -x metal -c '" +
                          msl + "' -o '" + air + "'";
  return std::system(cmd.c_str()) == 0;
}

struct Expected {
  Vec3 albedo;
  double roughness;
};

Expected expected_for(const GpuOslSurfaceSample& s) {
  const double dx[3] = {s.dPdx[0], s.dPdx[1], s.dPdx[2]};
  const double dy[3] = {s.dPdy[0], s.dPdy[1], s.dPdy[2]};
  double fw[3];
  for (int c = 0; c < 3; ++c)
    fw[c] = std::sqrt(dx[c] * dx[c] + dy[c] * dy[c]);
  Expected e;
  e.albedo = {dx[0] * 0.5 + dy[0] * 0.25 + fw[0] * 0.125,
              dx[1] * 0.5 + dy[1] * 0.25 + fw[1] * 0.125,
              dx[2] * 0.5 + dy[2] * 0.25 + fw[2] * 0.125};
  const double width_u =
      std::sqrt(double(s.dudx) * double(s.dudx) + double(s.dudy) * double(s.dudy));
  e.roughness = std::max(
      0.0, std::min(1.0, double(s.dudx) + double(s.dvdy) + width_u +
                            0.5 * double(s.dudx)));
  return e;
}

bool emit_surface(const Program& program, MslArtifact* artifact,
                  MslError* error) {
  ir::Module module;
  ir::IrError ir_error;
  if (!ir::build_ir(program, &module, &ir_error)) {
    error->message = "IR: " + ir_error.format();
    return false;
  }
  MslEmitOptions options;
  options.role = "surface";
  return emit_msl(module, options, artifact, error);
}

bool emit_oso_role(const std::string& text, const std::string& role,
                   MslArtifact* artifact, MslError* error) {
  Program program;
  ParseError parse_error;
  if (!parse_oso(text, &program, &parse_error)) {
    error->message = "parse: " + parse_error.format();
    return false;
  }
  ir::Module module;
  ir::IrError ir_error;
  if (!ir::build_ir(program, &module, &ir_error)) {
    error->message = "IR: " + ir_error.format();
    return false;
  }
  MslEmitOptions options;
  options.role = role;
  return emit_msl(module, options, artifact, error);
}

bool emit_oso(const std::string& text, MslArtifact* artifact, MslError* error) {
  return emit_oso_role(text, "surface", artifact, error);
}

// Deterministic hit corpus shared by the O3a and O3b fixtures. The values stay
// small so a `calculatenormal` cross product and `area` length fit comfortably
// in float range.
void fill_samples(std::vector<GpuOslSurfaceSample>& samples) {
  const int side = 8;
  for (int i = 0; i < int(samples.size()); ++i) {
    GpuOslSurfaceSample& s = samples[size_t(i)];
    const float x = float(i % side) / float(side);
    const float y = float(i / side) / float(side);
    s.P[0] = x * 2.0f - 1.0f;
    s.P[1] = y * 2.0f - 1.0f;
    s.P[2] = 0.25f;
    s.N[1] = 1.0f;
    s.Ng[1] = 1.0f;
    s.I[2] = -1.0f;
    s.u = x;
    s.v = y;
    s.time = float(i) * 0.01f;
    s.dPdx[0] = 0.01f + 0.02f * x;
    s.dPdx[1] = -0.03f + 0.01f * y;
    s.dPdx[2] = 0.02f * x * y;
    s.dPdy[0] = 0.015f - 0.01f * y;
    s.dPdy[1] = 0.025f + 0.02f * x;
    s.dPdy[2] = -0.02f * x + 0.01f;
    s.dudx = 0.05f + 0.1f * x;
    s.dudy = -0.04f + 0.03f * y;
    s.dvdx = 0.02f * y - 0.01f;
    s.dvdy = 0.06f + 0.05f * x;
    s.dPdu[0] = 0.2f + 0.1f * y;
    s.dPdu[1] = -0.15f + 0.05f * x;
    s.dPdu[2] = 0.3f - 0.02f * x * y;
    s.dPdv[0] = -0.1f + 0.04f * x;
    s.dPdv[1] = 0.25f + 0.03f * y;
    s.dPdv[2] = 0.12f - 0.06f * x;
  }
}

GpuOslSurfaceProgram gpu_program_for(const MslArtifact& artifact) {
  GpuOslSurfaceProgram program;
  program.source = artifact.source;
  program.entry_name = artifact.entry_name;
  program.params_struct = artifact.params_struct;
  program.result_struct = artifact.result_struct;
  program.token = artifact.entry_name.substr(
      std::string("osl_shade_").size());
  return program;
}

bool run_gpu(const MslArtifact& artifact,
             const std::vector<GpuOslSurfaceSample>& samples,
             std::vector<OslSurfaceValues>* values, std::string* error) {
  const GpuOslSurfaceProgram program = gpu_program_for(artifact);
  // Parameterless fixtures still emit one inert pad member, so keep the
  // constant binding non-empty.
  const std::vector<char> params(size_t(std::max(artifact.param_block_bytes, 4)),
                                 0);
  GpuOslSurfaceTiming timing;
  values->assign(samples.size(), OslSurfaceValues{});
  return gpu_osl_surface_eval(program, params.data(), params.size(),
                              samples.data(), int(samples.size()), values->data(),
                              &timing, error);
}

void check_fixture(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "differential_surface", "fixture is the O3 surface shader");
  ok(program.instructions.size() == 18, "fixture has 18 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());

  MslArtifact artifact;
  MslError emit_error;
  ok(emit_surface(program, &artifact, &emit_error),
     "emit surface MSL: " + emit_error.format());
  ok(artifact.entry_name.rfind("osl_shade_", 0) == 0,
     "entry starts with osl_shade_");
  ok(artifact.source.find("float3 dPdx;") != std::string::npos,
     "OslHit declares dPdx");
  ok(artifact.source.find("float dvdy;") != std::string::npos,
     "OslHit declares dvdy");
  ok(artifact.source.find("hit.dPdx") != std::string::npos,
     "Dx(P) lowers to the hit differential block");
  ok(artifact.source.find("hit.dPdy") != std::string::npos,
     "Dy(P) lowers to the hit differential block");
  ok(artifact.source.find("hit.dudx") != std::string::npos,
     "Dx(u) lowers to the hit differential block");
  ok(artifact.source.find("hit.dvdy") != std::string::npos,
     "Dy(v) lowers to the hit differential block");
  ok(artifact.source.find("sqrt(") != std::string::npos,
     "filterwidth lowers to sqrt(dx^2 + dy^2)");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_differential", ec);
  {
    std::ofstream out("build/osl_differential/differential.msl",
                      std::ios::binary);
    ok(static_cast<bool>(out), "create differential.msl");
    out << artifact.source;
  }
  ok(metal_compile("build/osl_differential/differential.msl",
                   "build/osl_differential/differential.air"),
     "generated differential MSL compiles with the Metal toolchain");

  std::vector<GpuOslSurfaceSample> samples(64);
  fill_samples(samples);

  std::vector<OslSurfaceValues> values;
  std::string gpu_error;
  const bool dispatched = run_gpu(artifact, samples, &values, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; GPU parity skipped (compile gate still ran)");
  } else {
    ok(dispatched, "GPU differential dispatch: " + gpu_error);
    for (size_t i = 0; i < samples.size(); ++i) {
      const Expected e = expected_for(samples[i]);
      const OslSurfaceValues& v = values[i];
      ok((v.mask & kOslSurfaceAlbedo) != 0, "albedo slot is claimed");
      ok((v.mask & kOslSurfaceRoughness) != 0, "roughness slot is claimed");
      ok(vec_ok(v.albedo, e.albedo), "albedo differential parity");
      ok(field_ok(v.roughness, e.roughness), "roughness differential parity");
    }
  }
}

void check_normal_fixture(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "differential_normal",
     "fixture is the O3b normal/area shader");
  ok(program.instructions.size() == 12, "fixture has 12 .oso ops");

  MslArtifact artifact;
  MslError emit_error;
  ok(emit_surface(program, &artifact, &emit_error),
     "emit surface MSL: " + emit_error.format());
  ok(artifact.source.find("float3 dPdu;") != std::string::npos,
     "OslHit declares dPdu");
  ok(artifact.source.find("float3 dPdv;") != std::string::npos,
     "OslHit declares dPdv");
  ok(artifact.source.find("hit.dPdu") != std::string::npos,
     "dPdu lowers to the hit tangent");
  ok(artifact.source.find("hit.dPdv") != std::string::npos,
     "dPdv lowers to the hit tangent");
  ok(artifact.source.find("cross(") != std::string::npos,
     "calculatenormal lowers to cross(Dx, Dy)");
  ok(artifact.source.find("length(cross(") != std::string::npos,
     "area lowers to length(cross(Dx, Dy))");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_differential", ec);
  {
    std::ofstream out("build/osl_differential/differential_normal.msl",
                      std::ios::binary);
    ok(static_cast<bool>(out), "create differential_normal.msl");
    out << artifact.source;
  }
  ok(metal_compile("build/osl_differential/differential_normal.msl",
                   "build/osl_differential/differential_normal.air"),
     "generated normal/area MSL compiles with the Metal toolchain");

  std::vector<GpuOslSurfaceSample> samples(64);
  fill_samples(samples);

  std::vector<OslSurfaceValues> values;
  std::string gpu_error;
  const bool dispatched = run_gpu(artifact, samples, &values, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; GPU normal/area parity skipped (compile gate ran)");
    return;
  }
  ok(dispatched, "GPU normal/area dispatch: " + gpu_error);
  for (size_t i = 0; i < samples.size(); ++i) {
    const GpuOslSurfaceSample& s = samples[i];
    const double dx[3] = {s.dPdx[0], s.dPdx[1], s.dPdx[2]};
    const double dy[3] = {s.dPdy[0], s.dPdy[1], s.dPdy[2]};
    const double cross[3] = {dx[1] * dy[2] - dx[2] * dy[1],
                             dx[2] * dy[0] - dx[0] * dy[2],
                             dx[0] * dy[1] - dx[1] * dy[0]};
    const Vec3 expected_albedo{
        cross[0] * 0.5 + double(s.dPdu[0]) * 0.25 + double(s.dPdv[0]) * 0.125,
        cross[1] * 0.5 + double(s.dPdu[1]) * 0.25 + double(s.dPdv[1]) * 0.125,
        cross[2] * 0.5 + double(s.dPdu[2]) * 0.25 + double(s.dPdv[2]) * 0.125};
    const double area =
        std::sqrt(cross[0] * cross[0] + cross[1] * cross[1] +
                  cross[2] * cross[2]);
    const double expected_roughness =
        std::max(0.0, std::min(1.0, area * 0.25));
    const OslSurfaceValues& v = values[i];
    ok((v.mask & kOslSurfaceAlbedo) != 0, "normal albedo slot is claimed");
    ok((v.mask & kOslSurfaceRoughness) != 0,
       "normal roughness slot is claimed");
    ok(vec_ok(v.albedo, expected_albedo), "calculatenormal/tangent parity");
    ok(field_ok(v.roughness, expected_roughness), "area parity");
  }
}

void check_refusals() {
  struct Case {
    const char* name;
    const char* oso;
    const char* needle;
  };
  const Case cases[] = {
      {"Dz has no dPdz block",
       "OpenShadingLanguage 1.00\nshader dz\noparam color albedo 0 0 0\n"
       "global point P\ntemp vector t\ncode ___main___\n\tDz t P\n\tend\n",
       "dPdz"},
      {"displace needs the displacement role",
       "OpenShadingLanguage 1.00\nshader dp\noparam color albedo 0 0 0\n"
       "global point P\ntemp point p\ncode ___main___\n"
       "\tdisplace p P\n\tend\n",
       "displacement role"},
      {"area result must be float",
       "OpenShadingLanguage 1.00\nshader ar\noparam color albedo 0 0 0\n"
       "global point P\ntemp vector t\ncode ___main___\n"
       "\tarea t P\n\tend\n",
       "area result must be float"},
      {"calculatenormal result must be a triple",
       "OpenShadingLanguage 1.00\nshader cn\noparam color albedo 0 0 0\n"
       "global point P\ntemp float t\ncode ___main___\n"
       "\tcalculatenormal t P\n\tend\n",
       "calculatenormal result must be a triple"},
      {"N has no differential",
       "OpenShadingLanguage 1.00\nshader dn\noparam color albedo 0 0 0\n"
       "global normal N\ntemp vector t\ncode ___main___\n\tDx t N\n\tend\n",
       "no differential"},
      {"unsupported source op",
       "OpenShadingLanguage 1.00\nshader dm\noparam color albedo 0 0 0\n"
       "global float u\nconst float k 2\ntemp float a\ntemp float b\n"
       "code ___main___\n\tmod a u k\n\tDx b a\n\tend\n",
       "'mod'"},
      {"multiple definitions",
       "OpenShadingLanguage 1.00\nshader dd\noparam color albedo 0 0 0\n"
       "global float u\ntemp float a\ntemp float b\ncode ___main___\n"
       "\tassign a u\n\tassign a u\n\tDx b a\n\tend\n",
       "assigned more than once"},
  };
  for (const Case& c : cases) {
    MslArtifact artifact;
    MslError error;
    ok(!emit_oso(c.oso, &artifact, &error),
       std::string("refuses: ") + c.name);
    ok(error.format().find(c.needle) != std::string::npos,
       std::string("error names the reason for: ") + c.name + " (got " +
           error.format() + ")");
  }

  // The sdf role has no hit differential block; the same shader must fail by
  // name instead of emitting a reference to a `hit` payload that does not
  // exist in the sdf entry.
  {
    MslArtifact artifact;
    MslError error;
    ok(!emit_oso_role(
           "OpenShadingLanguage 1.00\nshader dsdf\noparam color out 0 0 0\n"
           "global point P\ntemp vector t\ncode ___main___\n\tDx t P\n\tend\n",
           "sdf", &artifact, &error),
       "sdf role refuses differentials");
    ok(error.format().find("surface Stage A") != std::string::npos,
       "sdf refusal names the surface Stage A runtime (got " +
           error.format() + ")");
  }
}

}  // namespace

int main() {
  check_fixture("tests/osl/fixtures/differential_surface_a.oso");
  check_normal_fixture("tests/osl/fixtures/differential_normal_a.oso");
  check_refusals();
  std::printf("osl_differential_smoke: %d checks\n", checks);
  return 0;
}
