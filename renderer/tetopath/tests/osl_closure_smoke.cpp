// tetopath — Stage B1 closure-packet gate (docs/design/29-osl-gpu-compiler.md O5,
// docs/design/29 §5.2).
//
// Hermetic: parses the committed `closure_packet_a.oso` fixture, emits the
// Stage B `osl_closure_<hash>` program, compiles it with the pinned Metal
// toolchain, dispatches it over a hit corpus, and compares the 400-byte
// closure packet the shader writes to its `device` buffer. The transport cases
// (B2b2a/B2b2b/B2b2c/B2b3/B2b4/B2b5/B2b6/B2b7/B2b8/B2b9/B2b10/B2b11/B2b12/
// B2b13/B2b14/B2b15/B2b16/B2b17/B2b18) render emission/holdout/thin-wall, diffuse, isotropic
// microfacet, delta mirror/refraction, additive sheen, the
// diffuse+microfacet mixture, the
// diffuse+scalar-microfacet+sheen layered Specular reduction, the coloured-F0
// three-layer mixture, a textured closure, the multi-microfacet finite
// mixture, the thin-wall+diffuse discrete/continuous mixture, the
// delta+diffuse discrete/continuous mixture, the anisotropic ggx microfacet,
// the rough dielectric transmission (refract 1/2) and the reflection-only
// dielectric coat (`dielectric_bsdf`) through the closure role table, check
// the
// single-lobe cases against their fixed-path controls bit-for-bit, and check
// the delta lobes, the mixtures, the anisotropic lobe, the transmission lobe
// and the coat lobe against analytic results. B2b16 also checks that a
// thin-wall-only closure passes shadow rays while an opaque or partial mix
// still blocks them. B2b17 checks per-lane count masking: a closure program
// whose lobe count depends on the hit emits one lobe on one half of a plane
// and two on the other, and each half must be bit-identical to the matching
// uniform-count control. B2b18 lets thin-wall transmission and a delta
// reflection/refraction coexist: the non-continuous probability is split
// between the two discrete strategies, and one pick chooses continuous,
// thin-wall or delta. The gate pins the plan records, sun-only NEE against the
// continuous diffuse BRDF, the constant-sky quadrature over all three
// branches, and a pure thin+delta packet with no continuous lobe.
//
// The field expectations are the Stage B packet contract in
// docs/design/29 §5.2: type/flags/weight plus the two float4 lanes. The
// overflow case pins that a ninth lobe is recorded in the header instead of
// being silently dropped.
#include <algorithm>
#include <array>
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
#include "tetopath/gpu.h"
#include "tetopath/image.h"
#include "tetopath/osl_closure.h"
#include "tetopath/osl_program.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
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
  std::printf("osl_closure_smoke: %s\n", what.c_str());
}

Channel flt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

Channel integer(long long v) {
  Channel c;
  c.type = Channel::kInt;
  c.i = v;
  return c;
}

Channel color(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}

Channel str(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}

bool field_ok(float a, float b, float tol = 1e-5f) {
  if (std::isfinite(a) != std::isfinite(b)) return false;
  if (!std::isfinite(a)) return true;
  return std::fabs(a - b) <= tol * std::max(1.0f, std::max(std::fabs(a), std::fabs(b)));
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

bool emit_closure(const Program& program, MslArtifact* artifact,
                  MslError* error) {
  ir::Module module;
  ir::IrError ir_error;
  if (!ir::build_ir(program, &module, &ir_error)) {
    error->message = "IR: " + ir_error.format();
    return false;
  }
  MslEmitOptions options;
  options.role = "closure";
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

bool emit_oso_closure(const std::string& text, MslArtifact* artifact,
                      MslError* error) {
  return emit_oso_role(text, "closure", artifact, error);
}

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
  }
}

GpuOslSurfaceProgram gpu_program_for(const MslArtifact& artifact) {
  GpuOslSurfaceProgram program;
  program.source = artifact.source;
  program.entry_name = artifact.entry_name;
  program.link_entry = artifact.link_entry;
  program.params_struct = artifact.params_struct;
  program.result_struct = artifact.result_struct;
  const std::string prefix = "osl_closure_";
  ok(artifact.entry_name.rfind(prefix, 0) == 0,
     "closure entry starts with osl_closure_");
  program.token = artifact.entry_name.substr(prefix.size());
  return program;
}

bool run_gpu(const MslArtifact& artifact,
             const std::vector<GpuOslSurfaceSample>& samples,
             std::vector<GpuOslClosurePacketValues>* values,
             std::string* error) {
  const GpuOslSurfaceProgram program = gpu_program_for(artifact);
  const std::vector<char> params(size_t(std::max(artifact.param_block_bytes, 4)),
                                 0);
  GpuOslSurfaceTiming timing;
  values->assign(samples.size(), GpuOslClosurePacketValues{});
  return gpu_osl_closure_eval(program, params.data(), params.size(),
                              samples.data(), int(samples.size()),
                              values->data(), &timing, error);
}

// The Stage B transport dispatch probe calls the link wrapper through a
// visible-function table; it must produce the same 400-byte packet as the
// direct typed-entry probe above.
bool run_gpu_dispatch(const MslArtifact& artifact,
                      const std::vector<GpuOslSurfaceSample>& samples,
                      std::vector<GpuOslClosurePacketValues>* values,
                      std::string* error) {
  const GpuOslSurfaceProgram program = gpu_program_for(artifact);
  const std::vector<char> params(size_t(std::max(artifact.param_block_bytes, 4)),
                                 0);
  GpuOslSurfaceTiming timing;
  values->assign(samples.size(), GpuOslClosurePacketValues{});
  return gpu_osl_closure_dispatch_eval(program, params.data(), params.size(),
                                       samples.data(), int(samples.size()),
                                       values->data(), &timing, error);
}

bool packet_equal(const GpuOslClosurePacketValues& a,
                  const GpuOslClosurePacketValues& b) {
  if (a.count != b.count || a.overflow != b.overflow) return false;
  for (int s = 0; s < 8; ++s) {
    const GpuOslClosureSlotValues& x = a.slots[s];
    const GpuOslClosureSlotValues& y = b.slots[s];
    if (x.type != y.type || x.flags != y.flags || x.weight != y.weight)
      return false;
    for (int c = 0; c < 4; ++c) {
      if (x.a[c] != y.a[c] || x.b[c] != y.b[c]) return false;
    }
  }
  return true;
}

struct SlotExpect {
  uint32_t type;
  uint32_t flags;
  float weight;
  float a[4];
  float b[4];
};

void check_slot(const GpuOslClosureSlotValues& slot, const SlotExpect& want,
                const std::string& what) {
  ok(slot.type == want.type, what + " type");
  ok(slot.flags == want.flags, what + " flags");
  ok(field_ok(slot.weight, want.weight), what + " weight");
  for (int c = 0; c < 4; ++c) {
    ok(field_ok(slot.a[c], want.a[c]), what + " a" + std::to_string(c));
    ok(field_ok(slot.b[c], want.b[c]), what + " b" + std::to_string(c));
  }
}

void check_packet_fixture(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "closure_packet", "fixture is the closure packet shader");
  ok(program.instructions.size() == 19, "fixture has 19 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.closure_count > 0, "IR records closure values");

  MslArtifact artifact;
  MslError emit_error;
  ok(emit_closure(program, &artifact, &emit_error),
     "emit closure MSL: " + emit_error.format());
  ok(artifact.closure_output == "Ci", "artifact names the closure output");
  ok(artifact.closure_packet_bytes == 400, "artifact packet is 400 B");
  ok(artifact.link_entry == "osl_link_" + artifact.entry_name.substr(
                                  std::string("osl_closure_").size()),
     "artifact exports the Stage B link wrapper");
  ok(artifact.source.find("struct OslClosurePacket") != std::string::npos,
     "MSL declares OslClosurePacket");
  ok(artifact.source.find("OslClosureSlot slots[8]") != std::string::npos,
     "packet has eight slots");
  ok(artifact.source.find("device OslClosurePacket *osl_out") !=
         std::string::npos,
     "entry writes the packet to a device buffer");
  ok(artifact.source.find("osl_closure_add(") != std::string::npos,
     "closure addition uses the packet helper");
  ok(artifact.source.find("osl_closure_tint(") != std::string::npos,
     "colour weights tint the closure slot");
  ok(artifact.source.find("osl_closure_scale(") != std::string::npos,
     "scalar weights scale the closure slot");
  ok(artifact.manifest_json.find("\"stage\": \"B\"") != std::string::npos,
     "manifest records Stage B");
  ok(artifact.manifest_json.find("\"closure_packet_bytes\": 400") !=
         std::string::npos,
     "manifest records the packet size");
  // 0.25*diffuse, emission, microfacet, sheen, transparent, holdout,
  // reflection, refraction: diffuse|microfacet|transmission|emission|sheen|
  // holdout, with no coat constructor in this program.
  const uint32_t fixture_mask =
      osl_closure_type_bit(kOslClosureDiffuse) |
      osl_closure_type_bit(kOslClosureMicrofacet) |
      osl_closure_type_bit(kOslClosureTransmission) |
      osl_closure_type_bit(kOslClosureEmission) |
      osl_closure_type_bit(kOslClosureSheen) |
      osl_closure_type_bit(kOslClosureHoldout);
  ok(fixture_mask == 0x5Fu, "fixture type set is 0x5F");
  ok(artifact.closure_type_mask == fixture_mask,
     "artifact reflects the compile-time closure type set (0x5F)");
  ok(artifact.closure_flag_mask ==
         (kOslClosureThinWall | kOslClosureDelta),
     "artifact reflects the compile-time closure flag set (thin-wall+delta)");
  ok(artifact.manifest_json.find("\"closure_type_mask\": 95") !=
         std::string::npos,
     "manifest records the closure type mask");
  ok(artifact.manifest_json.find(
         "\"closure_types\": [\"diffuse\", \"microfacet\", \"transmission\", "
         "\"emission\", \"sheen\", \"holdout\"]") != std::string::npos,
     "manifest names the closure types in id order");
  ok(artifact.manifest_json.find("\"closure_flag_mask\": 3") !=
         std::string::npos,
     "manifest records the closure flag mask");
  ok(artifact.manifest_json.find("\"closure_flags\": [\"thin-wall\", \"delta\"]") !=
         std::string::npos,
     "manifest names the closure flags in bit order");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_closure", ec);
  {
    std::ofstream out("build/osl_closure/closure_packet.msl", std::ios::binary);
    ok(static_cast<bool>(out), "create closure_packet.msl");
    out << artifact.source;
  }
  ok(metal_compile("build/osl_closure/closure_packet.msl",
                   "build/osl_closure/closure_packet.air"),
     "generated closure MSL compiles with the Metal toolchain");

  std::vector<GpuOslSurfaceSample> samples(64);
  fill_samples(samples);
  std::vector<GpuOslClosurePacketValues> values;
  std::string gpu_error;
  const bool dispatched = run_gpu(artifact, samples, &values, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; GPU packet parity skipped (compile gate ran)");
    return;
  }
  ok(dispatched, "GPU closure dispatch: " + gpu_error);

  const SlotExpect expected[8] = {
      // 0.25 * diffuse(N)
      {0, 0, 0.25f, {1, 1, 1, 0}, {0, 0, 0, 0}},
      // 0.5 * emission() * color(1,2,3)
      {3, 0, 0.5f, {1, 2, 3, 0}, {0, 0, 0, 0}},
      // microfacet("ggx", N, U, 0.15, 0.25, 1.5, 1)
      {1, 0, 1.0f, {1, 1, 1, 0}, {0.15f, 0.25f, 1.5f, 1.0f}},
      // sheen_bsdf(N, color(0.8,0.4,0.2), 0.35)
      {4, 0, 1.0f, {0.8f, 0.4f, 0.2f, 0}, {0.35f, 0, 0, 0}},
      // transparent()
      {2, 1, 1.0f, {1, 1, 1, 0}, {0, 0, 0, 0}},
      // holdout()
      {6, 0, 1.0f, {1, 1, 1, 0}, {0, 0, 0, 0}},
      // reflection(N, 1.5) is a delta mirror, so it carries the delta flag
      {1, 2, 1.0f, {1, 1, 1, 0}, {0, 0, 1.5f, 0}},
      // refraction(N, 1.5)
      {2, 2, 1.0f, {1, 1, 1, 0}, {0, 0, 1.5f, 0}},
  };

  for (size_t i = 0; i < samples.size(); ++i) {
    const GpuOslClosurePacketValues& packet = values[i];
    ok(packet.count == 8, "packet has eight lobes");
    ok(packet.overflow == 0, "packet overflow is zero");
    for (int s = 0; s < 8; ++s) {
      check_slot(packet.slots[s], expected[s],
                 "packet lobe " + std::to_string(s));
    }
  }

  // Stage B transport dispatch probe: the closure wrapper reached through a
  // visible-function table must match the direct typed-entry packet.
  std::vector<GpuOslClosurePacketValues> table_values;
  std::string table_error;
  ok(run_gpu_dispatch(artifact, samples, &table_values, &table_error),
     "GPU closure function-table dispatch: " + table_error);
  for (size_t i = 0; i < samples.size(); ++i) {
    ok(packet_equal(values[i], table_values[i]),
       "function-table packet matches the direct entry at sample " +
           std::to_string(i));
  }
  note("visible-function-table dispatch matches the direct typed entry");
}

// Real OSL surface shaders write the global `Ci` instead of declaring an
// `output closure color` parameter. Stage B accepts that form too: the IR has
// no outputs but a closure-writing global, and the emitter must materialise a
// mutable `Ci` packet and store it through the device-buffer ABI.
void check_global_ci_fixture(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "closure_global_ci", "fixture is the global-Ci shader");
  ok(program.instructions.size() == 3, "global-Ci fixture has 3 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build global-Ci IR: " + ir_error.format());
  ok(module.outputs.empty(), "global-Ci program declares no output parameter");
  ok(module.closure_count > 0, "global-Ci IR records closure values");
  ok(!module.globals.empty(), "global-Ci IR records globals");

  MslArtifact artifact;
  MslError emit_error;
  ok(emit_closure(program, &artifact, &emit_error),
     "emit global-Ci closure MSL: " + emit_error.format());
  ok(artifact.closure_output == "Ci", "artifact names the global `Ci` output");
  ok(artifact.closure_type_mask == osl_closure_type_bit(kOslClosureDiffuse),
     "global-Ci artifact reflects the diffuse type");
  ok(artifact.closure_flag_mask == 0,
     "global-Ci artifact reflects the diffuse zero flags");
  ok(artifact.source.find("OslClosurePacket Ci = OslClosurePacket{};") !=
         std::string::npos,
     "MSL declares a mutable `Ci` packet");
  ok(artifact.source.find("*osl_out = Ci;") != std::string::npos,
     "closure entry writes the `Ci` packet to the device buffer");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_closure", ec);
  {
    std::ofstream out("build/osl_closure/closure_global_ci.msl",
                      std::ios::binary);
    ok(static_cast<bool>(out), "create closure_global_ci.msl");
    out << artifact.source;
  }
  ok(metal_compile("build/osl_closure/closure_global_ci.msl",
                   "build/osl_closure/closure_global_ci.air"),
     "generated global-Ci MSL compiles with the Metal toolchain");

  std::vector<GpuOslSurfaceSample> samples(8);
  fill_samples(samples);
  std::vector<GpuOslClosurePacketValues> values;
  std::string gpu_error;
  const bool dispatched = run_gpu(artifact, samples, &values, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; global-Ci GPU packet parity skipped");
    return;
  }
  ok(dispatched, "GPU global-Ci dispatch: " + gpu_error);
  const SlotExpect expect = {0, 0, 0.25f, {1, 1, 1, 0}, {0, 0, 0, 0}};
  for (const GpuOslClosurePacketValues& packet : values) {
    ok(packet.count == 1, "global-Ci packet has one lobe");
    ok(packet.overflow == 0, "global-Ci packet overflow is zero");
    check_slot(packet.slots[0], expect, "global-Ci lobe 0");
  }
}

void check_closure_param_fixture(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "closure_param", "fixture is the closure-parameter shader");
  ok(program.instructions.size() == 2, "closure-param fixture has 2 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build closure-param IR: " + ir_error.format());
  ok(module.outputs.empty(), "closure-param program declares no output");
  ok(module.params.size() == 1, "closure-param program declares one parameter");
  ok(module.closure_count > 0, "closure-param IR records the closure value");

  MslArtifact artifact;
  MslError emit_error;
  ok(emit_closure(program, &artifact, &emit_error),
     "emit closure-param MSL: " + emit_error.format());
  ok(artifact.closure_output == "Ci", "closure-param output is the global `Ci`");
  ok(artifact.params.size() == 1, "artifact reflects the closure parameter");
  ok(artifact.params[0].name == "Cin" && artifact.params[0].type == "closure color",
     "closure parameter keeps its name and type");
  ok(artifact.params[0].offset == 0 && artifact.params[0].bytes == 400,
     "closure parameter is one 400-byte packet at offset 0");
  ok(artifact.param_block_bytes == 400,
     "closure parameter block is exactly one packet");
  ok(artifact.source.find("OslClosurePacket Cin = params.Cin;") !=
         std::string::npos,
     "MSL binds the closure parameter from the constant block");
  ok(artifact.source.find("Ci = Cin;") != std::string::npos,
     "MSL copies the closure parameter into `Ci`");
  ok(artifact.source.find("*osl_out = Ci;") != std::string::npos,
     "closure entry writes the copied packet to the device buffer");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_closure", ec);
  {
    std::ofstream out("build/osl_closure/closure_param.msl", std::ios::binary);
    ok(static_cast<bool>(out), "create closure_param.msl");
    out << artifact.source;
  }
  ok(metal_compile("build/osl_closure/closure_param.msl",
                   "build/osl_closure/closure_param.air"),
     "generated closure-param MSL compiles with the Metal toolchain");

  // The plan leaves an unconnected closure parameter empty, so the packet the
  // shader copies is a zero packet. This exercises the 400-byte binding and
  // the by-value copy without inventing a connected closure.
  std::vector<GpuOslSurfaceSample> samples(4);
  fill_samples(samples);
  std::vector<GpuOslClosurePacketValues> values;
  std::string gpu_error;
  const bool dispatched = run_gpu(artifact, samples, &values, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; closure-param GPU dispatch skipped");
    return;
  }
  ok(dispatched, "GPU closure-param dispatch: " + gpu_error);
  for (const GpuOslClosurePacketValues& packet : values) {
    ok(packet.count == 0, "empty closure parameter stays an empty packet");
    ok(packet.overflow == 0, "closure-param packet overflow is zero");
  }
}

std::string overflow_source() {
  std::ostringstream out;
  out << "OpenShadingLanguage 1.00\nshader closure_overflow\n"
         "oparam closure color Ci 0\nglobal normal N\n"
         "const string $cd \"diffuse\"\n";
  for (int i = 0; i < 9; ++i)
    out << "temp closure color $c" << i << "\n";
  for (int i = 0; i < 8; ++i)
    out << "temp closure color $s" << i << "\n";
  out << "code ___main___\n";
  for (int i = 0; i < 9; ++i)
    out << "\tclosure $c" << i << " $cd N\n";
  out << "\tadd $s0 $c0 $c1\n";
  for (int i = 1; i < 8; ++i)
    out << "\tadd $s" << i << " $s" << (i - 1) << " $c" << (i + 1) << "\n";
  out << "\tassign Ci $s7\n\tend\n";
  return out.str();
}

void check_overflow() {
  MslArtifact artifact;
  MslError error;
  ok(emit_oso_closure(overflow_source(), &artifact, &error),
     "emit overflow program: " + error.format());
  ok(artifact.closure_type_mask == osl_closure_type_bit(kOslClosureDiffuse),
     "overflow artifact reflects only the emitted diffuse type");
  ok(artifact.closure_flag_mask == 0,
     "overflow artifact reflects the diffuse slot's zero flags");
  ok(artifact.manifest_json.find("\"closure_type_mask\": 1") !=
         std::string::npos,
     "overflow manifest records the diffuse-only mask");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_closure", ec);
  {
    std::ofstream out("build/osl_closure/closure_overflow.msl", std::ios::binary);
    ok(static_cast<bool>(out), "create closure_overflow.msl");
    out << artifact.source;
  }
  ok(metal_compile("build/osl_closure/closure_overflow.msl",
                   "build/osl_closure/closure_overflow.air"),
     "generated overflow MSL compiles");

  std::vector<GpuOslSurfaceSample> samples(8);
  fill_samples(samples);
  std::vector<GpuOslClosurePacketValues> values;
  std::string gpu_error;
  const bool dispatched = run_gpu(artifact, samples, &values, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; GPU overflow parity skipped");
    return;
  }
  ok(dispatched, "GPU overflow dispatch: " + gpu_error);
  for (const GpuOslClosurePacketValues& packet : values) {
    ok(packet.count == 8, "overflow packet clamps at eight lobes");
    ok(packet.overflow == 1, "ninth lobe is recorded, not silently dropped");
  }
}

// B2a: the plan layer accepts `role = closure`, reflects the packet contract,
// and retains everything the transport needs to dispatch the program.
void check_plan_role() {
  Scene scene;
  auto& shader = scene.add(1, "OslShader", "closure plan");
  shader.channel("role").type = Channel::kString;
  shader.channel("role").s = "closure";
  shader.channel("source").type = Channel::kString;
  shader.channel("source").s = "tests/osl/fixtures/closure_packet_a.oso";
  scene.rebuild_index();

  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
     "plan resolves a closure OslShader: " + error);
  ok(record->role == "closure", "plan role is closure");
  ok(record->closure_output == "Ci", "plan names the closure output");
  ok(record->closure_packet_bytes == 400, "plan pins the 400-byte packet");
  ok(record->closure_type_mask == 0x5Fu,
     "plan reflects the closure type mask");
  ok(record->closure_flag_mask == (kOslClosureThinWall | kOslClosureDelta),
     "plan reflects the closure flag mask");
  ok(record->result_struct == "OslClosurePacket", "plan result is the packet");
  ok(record->entry_name.rfind("osl_closure_", 0) == 0,
     "plan entry is osl_closure_<hash>");
  ok(record->link_entry.rfind("osl_link_", 0) == 0,
     "plan exports the link wrapper");
  ok(record->slot_mask == 0 && record->slots.empty(),
     "closure plan carries no Stage A slot mask");
  ok(record->param_block.size() >= 4, "plan packs the constant block");
  ok(!record->msl_source.empty(), "plan retains the MSL artifact");

  // Dispatch the plan record through the transport probe, not the raw
  // artifact, proving the plan metadata is enough to run the packet.
  GpuOslSurfaceProgram gpu;
  gpu.source = record->msl_source;
  gpu.entry_name = record->entry_name;
  gpu.link_entry = record->link_entry;
  gpu.params_struct = record->params_struct;
  gpu.result_struct = record->result_struct;
  gpu.token = record->token;
  std::vector<GpuOslSurfaceSample> samples(8);
  fill_samples(samples);
  std::vector<GpuOslClosurePacketValues> values(samples.size());
  GpuOslSurfaceTiming timing;
  std::string gpu_error;
  if (!gpu_osl_closure_dispatch_eval(gpu, record->param_block.data(),
                                     record->param_block.size(),
                                     samples.data(), int(samples.size()),
                                     values.data(), &timing, &gpu_error)) {
    if (gpu_error.find("no Metal device") != std::string::npos) {
      note("no Metal device; plan closure dispatch skipped");
      return;
    }
    ok(false, "plan closure dispatch: " + gpu_error);
  }
  for (const GpuOslClosurePacketValues& packet : values) {
    ok(packet.count == 8 && packet.overflow == 0,
       "plan closure packet has eight lobes");
  }
}

// O6 closure parameter transport: the plan reflects the 400-byte packet and
// packs an empty one. `closure_param.oso` copies it to `Ci`, so the dispatched
// packet has zero lobes until a shader group connects a real closure.
void check_closure_param_plan() {
  Scene scene;
  auto& shader = scene.add(1, "OslShader", "closure param plan");
  shader.channel("role") = str("closure");
  shader.channel("source") = str("tests/osl/fixtures/closure_param.oso");
  scene.rebuild_index();

  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
     "plan resolves a closure-parameter shader: " + error);
  ok(record->role == "closure", "closure-param plan role is closure");
  ok(record->params.size() == 1, "plan reflects one closure parameter");
  ok(record->params[0].name == "Cin" && record->params[0].type == "closure",
     "plan reflects the closure parameter name and type");
  ok(record->params[0].offset == 0 && record->params[0].bytes == 400,
     "plan reflects the 400-byte packet offset");
  ok(record->param_block.size() == 400,
     "plan packs exactly one closure packet");

  GpuOslSurfaceProgram gpu;
  gpu.source = record->msl_source;
  gpu.entry_name = record->entry_name;
  gpu.link_entry = record->link_entry;
  gpu.params_struct = record->params_struct;
  gpu.result_struct = record->result_struct;
  gpu.token = record->token;
  std::vector<GpuOslSurfaceSample> samples(4);
  fill_samples(samples);
  std::vector<GpuOslClosurePacketValues> values(samples.size());
  GpuOslSurfaceTiming timing;
  std::string gpu_error;
  if (!gpu_osl_closure_dispatch_eval(gpu, record->param_block.data(),
                                     record->param_block.size(),
                                     samples.data(), int(samples.size()),
                                     values.data(), &timing, &gpu_error)) {
    if (gpu_error.find("no Metal device") != std::string::npos) {
      note("no Metal device; closure-param plan dispatch skipped");
      return;
    }
    ok(false, "closure-param plan dispatch: " + gpu_error);
  }
  for (const GpuOslClosurePacketValues& packet : values)
    ok(packet.count == 0, "plan's empty closure parameter stays empty");
}

// O6 string-parameter + background() promotion path. `background_env.oso` is
// MaterialX envmap.osl's shape: an environment texture whose filename is a
// string input parameter, multiplied into the background closure. The plan
// resolves the authored filename and packs no string lane; the closure packet
// carries the emission lobe that `background()` maps to.
void check_background_env_plan() {
  Scene scene;
  auto& shader = scene.add(1, "OslShader", "background env");
  shader.channel("role") = str("closure");
  shader.channel("source") = str("tests/osl/fixtures/background_env.oso");
  shader.channel("param.Kb") = flt(2.0);
  shader.channel("param.filename") =
      str("tests/osl/fixtures/texture_grid.ppm");
  scene.rebuild_index();

  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
     "plan resolves the envmap/background fixture: " + error);
  ok(record->role == "closure", "background fixture is the closure role");
  ok(record->closure_output == "Ci", "background fixture writes the global Ci");
  ok((record->closure_type_mask & osl_closure_type_bit(kOslClosureEmission)) !=
         0u,
     "background() maps to the emission slot");
  ok(record->textures.size() == 1 &&
         record->textures[0].kind == 2 &&
         record->textures[0].param == "filename",
     "environment image binds through the string parameter");
  ok(record->params.size() == 2, "Kb and filename are both reflected");
  ok(record->params[0].name == "Kb" && record->params[0].type == "float" &&
         record->params[0].offset == 0 && record->params[0].bytes == 4,
     "Kb remains the only constant-block lane");
  ok(record->params[1].name == "filename" &&
         record->params[1].type == "string" &&
         record->params[1].offset == 0 && record->params[1].bytes == 0,
     "filename reflects as a plan-time string");
  ok(record->param_block.size() == 4,
     "the string parameter adds no bytes to the constant block");
  ok(record->msl_source.find("params.filename") == std::string::npos,
     "generated closure MSL does not bind the string parameter");

  std::error_code mkdir_error;
  std::filesystem::create_directories("build/osl_closure", mkdir_error);
  const std::string msl = "build/osl_closure/background_env.msl";
  const std::string air = "build/osl_closure/background_env.air";
  {
    std::ofstream out(msl, std::ios::binary);
    ok(static_cast<bool>(out), "create " + msl);
    out << record->msl_source;
  }
  ok(metal_compile(msl, air),
     "envmap/background MSL compiles (string parameter + environment + "
     "background)");
}

// O4 raytype promotion. `raytype_background.oso` is MaterialX's
// `raytype_background.osl` shape: the authored colour on camera rays and an
// environment lookup on every secondary ray. The plan must keep the closure
// role, resolve the string filename to the environment binding, and the
// generated MSL must test the hit payload's ray-type mask instead of folding
// the camera branch.
void check_raytype_background_plan() {
  Scene scene;
  auto& shader = scene.add(1, "OslShader", "raytype background");
  shader.channel("role") = str("closure");
  shader.channel("source") = str("tests/osl/fixtures/raytype_background.oso");
  shader.channel("param.Cin") = color({0.25, 0.5, 0.75});
  scene.rebuild_index();

  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
     "plan resolves the raytype background fixture: " + error);
  ok(record->role == "closure", "raytype background is the closure role");
  ok(record->closure_output == "Ci",
     "raytype background writes the global Ci");
  ok((record->closure_type_mask & osl_closure_type_bit(kOslClosureEmission)) !=
         0u,
     "raytype background reflects the emission lobe");
  ok(record->textures.size() == 1 && record->textures[0].kind == 2 &&
         record->textures[0].param == "envmap_filename",
     "raytype background binds the environment through the string parameter");
  ok(record->params.size() == 2 && record->params[0].name == "Cin" &&
         record->params[0].type == "color" &&
         record->params[1].name == "envmap_filename" &&
         record->params[1].type == "string" &&
         record->params[1].bytes == 0,
     "Cin stays a constant lane and the filename is plan-time only");
  ok(record->msl_source.find("hit.raytype") != std::string::npos,
     "generated closure MSL tests the hit ray-type mask");
  ok(record->msl_source.find("hit.raytype & 1u") != std::string::npos,
     "the camera branch lowers to the camera bit");

  std::error_code mkdir_error;
  std::filesystem::create_directories("build/osl_closure", mkdir_error);
  const std::string msl = "build/osl_closure/raytype_background.msl";
  const std::string air = "build/osl_closure/raytype_background.air";
  {
    std::ofstream out(msl, std::ios::binary);
    ok(static_cast<bool>(out), "create " + msl);
    out << record->msl_source;
  }
  ok(metal_compile(msl, air),
     "raytype background MSL compiles (raytype + environment + emission)");
}

// The transport packs the camera bit into the Stage B hit lane. A program that
// selects its emission weight with `raytype("camera")` must see one on primary
// rays and zero on secondary rays; the visible-function-table dispatch must
// produce the same packets.
void check_raytype_transport() {
  const char* oso =
      "OpenShadingLanguage 1.00\n"
      "shader raytype_mix\n"
      "param\tfloat\tcamera_value\t1\n"
      "param\tfloat\tsecondary_value\t0.25\n"
      "global\tclosure color\tCi\n"
      "local\tfloat\tweight\n"
      "temp\tint\t$tmp1\n"
      "const\tstring\t$const1\t\"camera\"\n"
      "temp\tint\t$tmp2\n"
      "const\tint\t$const2\t0\n"
      "temp\tclosure color\t$tmp3\n"
      "const\tstring\t$const3\t\"emission\"\n"
      "code ___main___\n"
      "\tassign\t\tweight camera_value\n"
      "\traytype\t\t$tmp1 $const1\n"
      "\teq\t\t$tmp2 $tmp1 $const2\n"
      "\tif\t\t$tmp2 5 5\n"
      "\tassign\t\tweight secondary_value\n"
      "\tclosure\t\t$tmp3 $const3\n"
      "\tmul\t\tCi $tmp3 weight\n"
      "\tend\n";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_oso_closure(oso, &artifact, &emit_error),
     "emit raytype closure MSL: " + emit_error.format());
  ok(artifact.param_block_bytes == 8,
     "raytype closure has two float parameter lanes");
  ok(artifact.source.find("hit.raytype & 1u") != std::string::npos,
     "raytype lowers to the camera bit test");

  std::vector<GpuOslSurfaceSample> samples(32);
  fill_samples(samples);
  for (size_t i = 0; i < samples.size(); ++i)
    samples[i].raytype = (i % 2 == 0) ? 1 : 0;

  std::vector<char> params(size_t(artifact.param_block_bytes), 0);
  const float values[2] = {1.0f, 0.25f};
  std::memcpy(params.data(), values, sizeof(values));

  GpuOslSurfaceProgram program;
  program.source = artifact.source;
  program.entry_name = artifact.entry_name;
  program.link_entry = artifact.link_entry;
  program.params_struct = artifact.params_struct;
  program.result_struct = artifact.result_struct;
  program.token = artifact.entry_name.substr(std::string("osl_closure_").size());

  std::vector<GpuOslClosurePacketValues> direct(samples.size());
  std::vector<GpuOslClosurePacketValues> dispatch(samples.size());
  GpuOslSurfaceTiming timing;
  std::string gpu_error;
  const bool ran = gpu_osl_closure_eval(
      program, params.data(), params.size(), samples.data(),
      int(samples.size()), direct.data(), &timing, &gpu_error);
  if (!ran && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; raytype transport parity skipped (compile gate ran)");
    return;
  }
  ok(ran, "raytype closure GPU dispatch: " + gpu_error);
  std::string table_error;
  ok(gpu_osl_closure_dispatch_eval(
         program, params.data(), params.size(), samples.data(),
         int(samples.size()), dispatch.data(), &timing, &table_error),
     "raytype closure function-table dispatch: " + table_error);

  for (size_t i = 0; i < samples.size(); ++i) {
    const bool camera = samples[i].raytype != 0;
    ok(direct[i].count == 1, "raytype packet has one emission lobe");
    ok(direct[i].slots[0].type == kOslClosureEmission,
       "raytype packet lobe is emission");
    const float want = camera ? 1.0f : 0.25f;
    ok(field_ok(direct[i].slots[0].weight, want),
       camera ? "camera lane uses the camera weight"
              : "secondary lane uses the secondary weight");
    ok(packet_equal(direct[i], dispatch[i]),
       "raytype function-table packet matches the direct entry at sample " +
           std::to_string(i));
  }
}

// B2b2a/B2b2b: the closure role reaches the transport. The integrated lobes
// are emission, holdout, thin-wall transmission and diffuse; the scene has no
// sun so the only radiance is the packet plus the pass-through background.
void check_transport_render() {
  auto make_scene = [](const std::string& fixture, const char* inline_oso) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "closure transport shader");
    shader.channel("role") = str("closure");
    if (inline_oso)
      shader.channel("sourceInline") = str(inline_oso);
    else
      shader.channel("source") = str(fixture);

    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Diffuse");
    material.channel("albedo") = color({0, 0, 0});
    material.channel("roughness") = flt(0.5);

    // A thin-wall film is a surface, not a closed volume: use an infinite
    // plane so the pass-through ray leaves the surface and reaches the sky.
    // A closed sphere would re-hit its own backface from inside.
    auto& plane = scene.add(3, "Plane", "closure plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 3.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("fov") = flt(40.0);
    camera.channel("fStop") = flt(0.0);

    auto& sky = scene.add(5, "SkyLight", "sky");
    sky.channel("skyColor") = color({0.2, 0.2, 0.2});
    sky.channel("groundColor") = color({0.2, 0.2, 0.2});
    sky.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(6, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.links.push_back({{1, "output"}, {2, "osl"}});
    scene.rebuild_index();
    return scene;
  };

  {
    Scene scene = make_scene("tests/osl/fixtures/closure_transport_emission.oso",
                             nullptr);
    std::shared_ptr<const PlanOslProgram> record;
    std::string error;
    ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
       "plan binds the emission+transparent closure: " + error);
    ok(record->closure_type_mask ==
           (osl_closure_type_bit(kOslClosureEmission) |
            osl_closure_type_bit(kOslClosureTransmission)),
       "emission+transparent plan reflects the supported type pair");
    ok(record->closure_flag_mask == kOslClosureThinWall,
       "emission+transparent plan reflects the thin-wall flag");

    RenderOptions opts;
    opts.spp = 1;
    opts.resolution_over = "8x8";
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; closure transport render skipped");
    } else {
      ok(rendered, "closure transport render: " + error);
      // The frame is not guaranteed to centre the sphere (the fallback camera
      // can win when a scene authors none of the lens channels the plan reads),
      // so locate a fully covered sphere pixel by the emission it adds over the
      // 0.2 sky background. There: emission() * (0.2,0.4,0.8) plus
      // transparent() * 0.5 through the zero-albedo sphere to the sky.
      size_t brightest = 0;
      for (size_t k = 0; k + 2 < image.size(); k += 3)
        if (image[k] > image[brightest]) brightest = k;
      const Vec3 expected{0.3, 0.5, 0.9};
      ok(field_ok(image[brightest + 0], float(expected.x)) &&
             field_ok(image[brightest + 1], float(expected.y)) &&
             field_ok(image[brightest + 2], float(expected.z)),
         "closure transport emits and passes through with the authored weights");
    }
  }

  {
    Scene scene = make_scene("tests/osl/fixtures/closure_transport_holdout.oso",
                             nullptr);
    std::shared_ptr<const PlanOslProgram> record;
    std::string error;
    ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
       "plan binds the holdout closure: " + error);
    ok(record->closure_type_mask == osl_closure_type_bit(kOslClosureHoldout),
       "holdout plan reflects the holdout type");

    RenderOptions opts;
    opts.spp = 1;
    opts.resolution_over = "8x8";
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; closure holdout render skipped");
    } else {
      ok(rendered, "closure holdout render: " + error);
      size_t darkest = 0;
      for (size_t k = 0; k + 2 < image.size(); k += 3)
        if (image[k] < image[darkest]) darkest = k;
      ok(field_ok(image[darkest + 0], 0.0f) &&
             field_ok(image[darkest + 1], 0.0f) &&
             field_ok(image[darkest + 2], 0.0f),
         "holdout closure contributes black and does not transmit");
    }
  }

}

// B2b2b: a diffuse closure is exactly a Lambert albedo. The summed diffuse
// slots must reproduce the fixed-path Lambert material bit-for-bit, which
// proves sampling, PDF and NEE/MIS parity rather than merely a plausible
// image. The closure material deliberately authors a different model, albedo
// and roughness: the packet owns the shading description.
void check_diffuse_parity() {
  auto make_scene = [](bool closure) {
    Scene scene;
    if (closure) {
      auto& shader = scene.add(1, "OslShader", "diffuse closure shader");
      shader.channel("role") = str("closure");
      shader.channel("source") =
          str("tests/osl/fixtures/closure_transport_diffuse.oso");

      auto& material = scene.add(2, "Material", "closure material");
      material.channel("model") = str("Specular");
      material.channel("albedo") = color({0.1, 0.1, 0.1});
      material.channel("roughness") = flt(0.9);

      scene.links.push_back({{1, "output"}, {2, "osl"}});
    } else {
      auto& material = scene.add(2, "Material", "fixed material");
      material.channel("model") = str("Diffuse");
      material.channel("albedo") = color({0.5, 0.6, 0.7});
      material.channel("roughness") = flt(0.0);
    }

    auto& plane = scene.add(3, "Plane", "diffuse plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 3.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("fov") = flt(40.0);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({0.35, -1.0, -0.4});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(3.0);

    auto& sky = scene.add(6, "SkyLight", "sky");
    sky.channel("skyColor") = color({0.2, 0.3, 0.5});
    sky.channel("groundColor") = color({0.03, 0.03, 0.035});
    sky.channel("intensity") = flt(0.5);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  Scene closure_scene = make_scene(true);
  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(closure_scene, *closure_scene.get(1), "", &record,
                       &error),
     "plan binds the diffuse closure: " + error);
  ok(record->closure_type_mask == osl_closure_type_bit(kOslClosureDiffuse),
     "diffuse plan reflects only the diffuse type");
  ok(record->closure_flag_mask == 0, "diffuse plan reflects no flags");

  Scene fixed_scene = make_scene(false);

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";
  std::vector<float> closure_image;
  std::vector<float> fixed_image;
  RenderStats closure_stats;
  RenderStats fixed_stats;
  error.clear();
  const bool closure_rendered =
      gpu_render(closure_scene, opts, &closure_image, &closure_stats, &error);
  if (!closure_rendered && error.find("no Metal device") != std::string::npos) {
    note("no Metal device; diffuse closure parity skipped");
    return;
  }
  ok(closure_rendered, "diffuse closure render: " + error);
  error.clear();
  ok(gpu_render(fixed_scene, opts, &fixed_image, &fixed_stats, &error),
     "fixed Lambert control render: " + error);
  ok(closure_image.size() == fixed_image.size(),
     "diffuse closure and fixed control share the extent");
  size_t mismatches = 0;
  float max_delta = 0.0f;
  for (size_t k = 0; k < closure_image.size(); ++k) {
    const float delta = std::fabs(closure_image[k] - fixed_image[k]);
    max_delta = std::max(max_delta, delta);
    if (closure_image[k] != fixed_image[k]) ++mismatches;
  }
  ok(mismatches == 0,
     "diffuse closure matches the fixed Lambert path bit-for-bit (max delta " +
         std::to_string(max_delta) + ")");

  {
    // A closure program owns the shading description. An authored fixed
    // transmission/sheen/coat/emission layer is a named plan error, not a
    // silently dropped effect.
    Scene scene = make_scene(true);
    Item* material = const_cast<Item*>(scene.get(2));
    material->channel("transmission") = flt(0.5);
    scene.rebuild_index();

    RenderOptions guard_opts;
    guard_opts.spp = 1;
    guard_opts.resolution_over = "8x8";
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, guard_opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; closure fixed-layer guard skipped");
    } else {
      ok(!rendered, "closure material with an authored fixed layer is refused");
      ok(error.find("owns the shading description") != std::string::npos,
         "the guard names the shading ownership (got " + error + ")");
    }
  }
}

// B2b2c: a single isotropic ggx microfacet reflection is a GGX conductor whose
// F0 is the dielectric Fresnel term. The fixed metal path already samples and
// weights exactly that lobe, so the closure must reproduce a fixed metal
// material with F0 = schlick_f0(eta) and roughness = sqrt(alpha) bit-for-bit.
// That proves sampling, PDF and NEE parity rather than a plausible image.
void check_microfacet_parity() {
  const float eta = 1.5f;
  const float fresnel = (eta - 1.0f) / (eta + 1.0f);
  const float f0 = fresnel * fresnel;
  const float alpha = 0.25f;
  const float fixed_roughness = std::sqrt(alpha);

  auto make_scene = [&](bool closure, const char* inline_oso) {
    Scene scene;
    if (closure) {
      auto& shader = scene.add(1, "OslShader", "microfacet closure shader");
      shader.channel("role") = str("closure");
      if (inline_oso)
        shader.channel("sourceInline") = str(inline_oso);
      else
        shader.channel("source") =
            str("tests/osl/fixtures/closure_transport_microfacet.oso");

      auto& material = scene.add(2, "Material", "closure material");
      material.channel("model") = str("Specular");
      material.channel("albedo") = color({0.1, 0.1, 0.1});
      material.channel("roughness") = flt(0.9);

      scene.links.push_back({{1, "output"}, {2, "osl"}});
    } else {
      auto& material = scene.add(2, "Material", "fixed metal");
      material.channel("model") = str("Metal");
      material.channel("albedo") = color({f0, f0, f0});
      material.channel("roughness") = flt(fixed_roughness);
    }

    auto& plane = scene.add(3, "Plane", "microfacet plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 3.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("fov") = flt(40.0);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({0.35, -1.0, -0.4});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(3.0);

    auto& sky = scene.add(6, "SkyLight", "sky");
    sky.channel("skyColor") = color({0.2, 0.3, 0.5});
    sky.channel("groundColor") = color({0.03, 0.03, 0.035});
    sky.channel("intensity") = flt(0.5);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  Scene closure_scene = make_scene(true, nullptr);
  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(closure_scene, *closure_scene.get(1), "", &record,
                       &error),
     "plan binds the microfacet closure: " + error);
  ok(record->closure_type_mask ==
         osl_closure_type_bit(kOslClosureMicrofacet),
     "microfacet plan reflects only the microfacet type");
  ok(record->closure_flag_mask == 0, "microfacet plan reflects no flags");

  Scene fixed_scene = make_scene(false, nullptr);

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";
  std::vector<float> closure_image;
  std::vector<float> fixed_image;
  RenderStats closure_stats;
  RenderStats fixed_stats;
  error.clear();
  const bool closure_rendered =
      gpu_render(closure_scene, opts, &closure_image, &closure_stats, &error);
  if (!closure_rendered && error.find("no Metal device") != std::string::npos) {
    note("no Metal device; microfacet closure parity skipped");
    return;
  }
  ok(closure_rendered, "microfacet closure render: " + error);
  error.clear();
  ok(gpu_render(fixed_scene, opts, &fixed_image, &fixed_stats, &error),
     "fixed metal control render: " + error);
  ok(closure_image.size() == fixed_image.size(),
     "microfacet closure and fixed control share the extent");
  size_t mismatches = 0;
  float max_delta = 0.0f;
  for (size_t k = 0; k < closure_image.size(); ++k) {
    const float delta = std::fabs(closure_image[k] - fixed_image[k]);
    max_delta = std::max(max_delta, delta);
    if (closure_image[k] != fixed_image[k]) ++mismatches;
  }
  ok(mismatches == 0,
     "microfacet closure matches the fixed metal path bit-for-bit (max delta " +
         std::to_string(max_delta) + ")");

  // ── named transport refusals ────────────────────────────────────────────
  struct Case {
    const char* name;
    const char* oso;
    const char* needle;
  };
  const Case cases[] = {
      {"zero-alpha microfacet without the delta flag is refused",
       "OpenShadingLanguage 1.00\nshader cmd\noparam closure color Ci 0\n"
       "global normal N\nconst string $cm \"microfacet\"\n"
       "const string $cggx \"ggx\"\nconst float $a 0.0\n"
       "const float $e 1.5\nconst int $r 0\ntemp closure color $m\n"
       "code ___main___\n\tclosure $m $cm $cggx N $a $e $r\n"
       "\tassign Ci $m\n\tend\n",
       "zero-alpha microfacet"},
  };
  for (const Case& c : cases) {
    Scene scene = make_scene(true, c.oso);
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; microfacet refusal skipped");
      return;
    }
    ok(!rendered, std::string("refuses: ") + c.name);
    ok(error.find(c.needle) != std::string::npos,
       std::string("the refusal names the reason for: ") + c.name + " (got " +
           error + ")");
  }
}

// B2b13: `microfacet("ggx", N, U, xalpha, yalpha, eta, 0)` with xalpha !=
// yalpha is an anisotropic GGX conductor. The packet has no third lane, so the
// emitter stores the tangent azimuth in `a.w` relative to the hit's UV frame
// (the Duff frame for an analytic plane). The gate renders a plane with two
// different tangents, checks sun-only NEE against the analytic anisotropic
// BRDF (height-correlated Smith, Schlick Fresnel) and a constant-sky mean
// (`spp = 8192`) against the BRDF quadrature within 1%. The two tangents must
// produce different images, which proves the encoded angle reaches the model.
void check_anisotropic_microfacet() {
  const double pi = 3.14159265358979323846;
  const double eta = 1.5;
  const double ax = 0.4;
  const double ay = 0.1;
  const double sun_intensity = 3.0;
  const double sun_raw[3] = {0.4, -1.0, 0.6};
  const double sun_len = std::sqrt(sun_raw[0] * sun_raw[0] +
                                   sun_raw[1] * sun_raw[1] +
                                   sun_raw[2] * sun_raw[2]);
  const double light[3] = {-sun_raw[0] / sun_len, -sun_raw[1] / sun_len,
                           -sun_raw[2] / sun_len};
  const double n[3] = {0.0, 1.0, 0.0};
  const double v[3] = {0.0, 1.0, 0.0};

  auto dot3 = [](const double a[3], const double b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  };
  auto cross3 = [](const double a[3], const double b[3], double out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
  };

  // Duff et al. 2017 frame for the plane normal; the emitter and the kernel
  // both fall back to this when the hit has no UV tangent.
  double t0[3], b0[3];
  {
    const double sign = n[2] >= 0.0 ? 1.0 : -1.0;
    const double a = -1.0 / (sign + n[2]);
    const double c = n[0] * n[1] * a;
    t0[0] = 1.0 + sign * n[0] * n[0] * a;
    t0[1] = sign * c;
    t0[2] = -sign * n[0];
    b0[0] = c;
    b0[1] = sign + n[1] * n[1] * a;
    b0[2] = -n[1];
  }

  auto tangent_for = [&](const double u[3], double t[3]) {
    const double ul = std::sqrt(dot3(u, u));
    const double angle = std::atan2(dot3(u, b0) / ul, dot3(u, t0) / ul);
    for (int i = 0; i < 3; ++i)
      t[i] = t0[i] * std::cos(angle) + b0[i] * std::sin(angle);
  };

  auto aniso_brdf_ndl = [&](const double t[3], const double l[3]) {
    double b[3];
    cross3(n, t, b);
    auto local = [&](const double w[3], double out[3]) {
      out[0] = dot3(w, t);
      out[1] = dot3(w, b);
      out[2] = dot3(w, n);
    };
    const double ndl = dot3(n, l);
    if (ndl <= 0.0) return 0.0;
    double h[3] = {v[0] + l[0], v[1] + l[1], v[2] + l[2]};
    const double hl_len = std::sqrt(dot3(h, h));
    if (hl_len < 1e-9) return 0.0;
    for (int i = 0; i < 3; ++i) h[i] /= hl_len;
    double vl[3], ll[3], hl[3];
    local(v, vl);
    local(l, ll);
    local(h, hl);
    const double c2 = hl[2] * hl[2];
    const double sx = hl[0] / ax;
    const double sy = hl[1] / ay;
    const double s2 = sx * sx + sy * sy;
    const double denom = c2 + s2;
    const double D = 1.0 / (pi * ax * ay * denom * denom);
    auto lambda = [&](const double w[3]) {
      const double wc2 = w[2] * w[2];
      const double wx = w[0] * ax;
      const double wy = w[1] * ay;
      const double ws2 = wx * wx + wy * wy;
      const double a2 = wc2 / std::max(ws2, 1e-20);
      return 0.5 * (std::sqrt(1.0 + 1.0 / std::max(a2, 1e-20)) - 1.0);
    };
    const double G2 = 1.0 / (lambda(vl) + lambda(ll) + 1.0);
    const double r = (eta - 1.0) / (eta + 1.0);
    const double f0 = r * r;
    const double vdh = std::max(0.0, dot3(vl, hl));
    const double one_minus = 1.0 - vdh;
    const double m5 = one_minus * one_minus * one_minus * one_minus *
                      one_minus;
    const double F = f0 + (1.0 - f0) * m5;
    return F * (D * G2 / (4.0 * vl[2] * ll[2])) * ndl;
  };

  auto make_oso = [&](const char* ux, const char* uy, const char* uz) {
    return std::string("OpenShadingLanguage 1.00\nshader aniso\n") +
           "oparam closure color Ci 0\nglobal normal N\n" +
           "const string $cm \"microfacet\"\n" +
           "const string $cggx \"ggx\"\n" +
           "const vector $U " + ux + " " + uy + " " + uz + "\n" +
           "const float $ax " + std::to_string(ax) + "\n" +
           "const float $ay " + std::to_string(ay) + "\n" +
           "const float $e " + std::to_string(eta) + "\n" +
           "const int $r 0\ntemp closure color $m\n" +
           "code ___main___\n\tclosure $m $cm $cggx N $U $ax $ay $e $r\n" +
           "\tassign Ci $m\n\tend\n";
  };

  auto make_scene = [&](const std::string& inline_oso, double sun_int,
                        const double sky[3]) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "aniso closure shader");
    shader.channel("role") = str("closure");
    shader.channel("sourceInline") = str(inline_oso);
    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Diffuse");
    material.channel("albedo") = color({0.0, 0.0, 0.0});
    material.channel("roughness") = flt(0.5);
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "aniso plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 0.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    camera.channel("fov") = flt(0.1);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({sun_raw[0], sun_raw[1], sun_raw[2]});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(sun_int);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  const double sky_black[3] = {0.0, 0.0, 0.0};
  const double sky_env[3] = {0.2, 0.4, 0.8};
  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";

  // Constant-sky quadrature of the anisotropic BRDF for one tangent.
  auto quadrature = [&](const double t[3]) {
    std::array<double, 3> integral = {0.0, 0.0, 0.0};
    const int theta_steps = 512;
    const int phi_steps = 1024;
    const double dtheta = (pi * 0.5) / double(theta_steps);
    const double dphi = (2.0 * pi) / double(phi_steps);
    for (int it = 0; it < theta_steps; ++it) {
      const double theta = (double(it) + 0.5) * dtheta;
      const double sin_t = std::sin(theta);
      const double cos_t = std::cos(theta);
      for (int ip = 0; ip < phi_steps; ++ip) {
        const double phi = (double(ip) + 0.5) * dphi;
        const double l[3] = {sin_t * std::cos(phi), cos_t,
                             sin_t * std::sin(phi)};
        const double f = aniso_brdf_ndl(t, l);
        const double dw = sin_t * dtheta * dphi;
        for (int c = 0; c < 3; ++c) integral[size_t(c)] += f * dw;
      }
    }
    return integral;
  };

  const double u_x[3] = {1.0, 0.0, 0.0};
  const double u_z[3] = {0.0, 0.0, 1.0};
  double t_x[3], t_z[3];
  tangent_for(u_x, t_x);
  tangent_for(u_z, t_z);

  const std::string oso_x = make_oso("1", "0", "0");
  const std::string oso_z = make_oso("0", "0", "1");

  // Plan: the anisotropic lobe is transportable now.
  {
    Scene plan_scene = make_scene(oso_x, 0.0, sky_black);
    std::shared_ptr<const PlanOslProgram> record;
    std::string error;
    ok(build_osl_program(plan_scene, *plan_scene.get(1), "", &record, &error),
       "plan binds the anisotropic microfacet closure: " + error);
    ok(record->closure_type_mask ==
           osl_closure_type_bit(kOslClosureMicrofacet),
       "anisotropic plan reflects the microfacet type");
    ok(record->closure_flag_mask == 0u,
       "anisotropic plan carries no delta flag");
  }

  auto check_case = [&](const std::string& oso, const char* what,
                        const double t[3]) {
    // Sun-only NEE equals the analytic anisotropic BRDF.
    {
      Scene scene = make_scene(oso, sun_intensity, sky_black);
      std::vector<float> image;
      RenderStats stats;
      std::string error;
      const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
      if (!rendered && error.find("no Metal device") != std::string::npos) {
        note("no Metal device; anisotropic NEE skipped");
        return false;
      }
      ok(rendered, std::string(what) + " sun-only render: " + error);
      const double want = aniso_brdf_ndl(t, light) * sun_intensity;
      size_t mismatches = 0;
      float max_delta = 0.0f;
      for (size_t k = 0; k + 2 < image.size(); k += 3) {
        for (int c = 0; c < 3; ++c) {
          const float delta =
              std::fabs(image[k + size_t(c)] - float(want));
          max_delta = std::max(max_delta, delta);
          if (delta > 1e-2f * std::max(1.0f, float(want))) ++mismatches;
        }
      }
      ok(mismatches == 0,
         std::string(what) +
             " NEE equals the anisotropic analytic BRDF (max delta " +
             std::to_string(max_delta) + ")");
    }

    // Constant sky: the mean equals the BRDF quadrature within 1%.
    {
      Scene scene = make_scene(oso, 0.0, sky_env);
      RenderOptions sky_opts = opts;
      sky_opts.spp = 8192;
      std::vector<float> image;
      RenderStats stats;
      std::string error;
      const bool rendered = gpu_render(scene, sky_opts, &image, &stats, &error);
      if (!rendered && error.find("no Metal device") != std::string::npos) {
        note("no Metal device; anisotropic sky gate skipped");
        return false;
      }
      ok(rendered, std::string(what) + " sky-only render: " + error);
      const std::array<double, 3> integral = quadrature(t);
      double sum[3] = {0.0, 0.0, 0.0};
      size_t pixels = 0;
      for (size_t k = 0; k + 2 < image.size(); k += 3) {
        for (int c = 0; c < 3; ++c) sum[c] += image[k + size_t(c)];
        ++pixels;
      }
      size_t mismatches = 0;
      float max_delta = 0.0f;
      for (int c = 0; c < 3; ++c) {
        const double want = sky_env[c] * integral[size_t(c)];
        const double got = sum[c] / double(pixels);
        const double delta = std::fabs(got - want);
        max_delta = std::max(max_delta, float(delta));
        if (delta > 1e-2 * std::max(1.0, std::fabs(want))) ++mismatches;
      }
      ok(mismatches == 0,
         std::string(what) +
             " sky mean equals the anisotropic BRDF quadrature (max delta " +
             std::to_string(max_delta) + ")");
    }
    return true;
  };

  if (!check_case(oso_x, "anisotropic tangent +x", t_x)) return;

  // The two tangents must produce different images: if the encoded angle were
  // dropped, both renders would collapse onto the same isotropic-looking lobe.
  {
    Scene scene_x = make_scene(oso_x, sun_intensity, sky_black);
    Scene scene_z = make_scene(oso_z, sun_intensity, sky_black);
    std::vector<float> image_x, image_z;
    RenderStats stats_x, stats_z;
    std::string error;
    const bool rendered_x =
        gpu_render(scene_x, opts, &image_x, &stats_x, &error);
    if (!rendered_x && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; anisotropic tangent comparison skipped");
      return;
    }
    error.clear();
    const bool rendered_z =
        gpu_render(scene_z, opts, &image_z, &stats_z, &error);
    ok(rendered_x && rendered_z,
       "anisotropic tangent comparison renders: " + error);
    double max_delta = 0.0;
    for (size_t k = 0; k + 2 < image_x.size() && k + 2 < image_z.size();
         k += 3) {
      for (int c = 0; c < 3; ++c)
        max_delta = std::max(max_delta,
                             double(std::fabs(image_x[k + size_t(c)] -
                                              image_z[k + size_t(c)])));
    }
    ok(max_delta > 1e-3,
       "a 90-degree tangent rotation changes the anisotropic image (max delta " +
           std::to_string(max_delta) + ")");
  }

  if (!check_case(oso_z, "anisotropic tangent +z", t_z)) return;
}

// B2b14: `microfacet("ggx", N, U, xalpha, yalpha, eta, refract)` with
// refract 1/2 is a rough dielectric transmission (and, for 2, its reflection
// half). The transport samples the lower hemisphere with OSL's VNDF
// micro-normal sampler, the anisotropic D/Lambda and height-correlated Smith
// masking-shadowing, and the exact dielectric Fresnel term. The gate checks:
//  - transmission-only: a constant-sky mean equals the analytic transmission
//    quadrature within 1% at `spp = 8192`;
//  - refract=2: the mean equals the reflection + transmission quadrature;
//  - anisotropic transmission at a tilted view: a 90-degree tangent rotation
//    changes the horizon-lit image, proving the encoded angle reaches the
//    transmission sampler.
void check_transmissive_microfacet() {
  const double pi = 3.14159265358979323846;
  const double eta = 1.5;
  const double n[3] = {0.0, 1.0, 0.0};
  const double t[3] = {1.0, 0.0, 0.0};
  const double v[3] = {0.0, 1.0, 0.0};

  auto dot3 = [](const double a[3], const double b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  };
  auto cross3 = [](const double a[3], const double b[3], double out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
  };
  auto fresnel_dielectric = [](double cosi, double e) {
    if (e == 0.0) return 1.0;
    if (cosi < 0.0) e = 1.0 / e;
    const double c = std::fabs(cosi);
    double g = e * e - 1.0 + c * c;
    if (g > 0.0) {
      g = std::sqrt(g);
      const double A = (g - c) / (g + c);
      const double B = (c * (g + c) - 1.0) / (c * (g - c) + 1.0);
      return 0.5 * A * A * (1.0 + B * B);
    }
    return 1.0;
  };
  auto lambda = [](const double w[3], double ax, double ay) {
    const double c2 = w[2] * w[2];
    const double sx = w[0] * ax;
    const double sy = w[1] * ay;
    const double s2 = sx * sx + sy * sy;
    const double a2 = c2 / std::max(s2, 1e-20);
    return 0.5 * (std::sqrt(1.0 + 1.0 / std::max(a2, 1e-20)) - 1.0);
  };
  // Transmission f * (n·l), exactly `osl_trans_brdf_ndl_local` with tint 1.
  auto trans_brdf_ndl = [&](double ax, double ay, const double l[3]) {
    double b[3];
    cross3(n, t, b);
    auto local = [&](const double w[3], double out[3]) {
      out[0] = dot3(w, t);
      out[1] = dot3(w, b);
      out[2] = dot3(w, n);
    };
    double vl[3], ll[3];
    local(v, vl);
    local(l, ll);
    if (!(vl[2] > 0.0) || !(ll[2] < 0.0)) return 0.0;
    double ht[3] = {-(eta * ll[0] + vl[0]), -(eta * ll[1] + vl[1]),
                    -(eta * ll[2] + vl[2])};
    if (eta < 1.0) {
      ht[0] = -ht[0];
      ht[1] = -ht[1];
      ht[2] = -ht[2];
    }
    const double hlen2 = dot3(ht, ht);
    if (!(hlen2 > 1e-20)) return 0.0;
    const double inv = 1.0 / std::sqrt(hlen2);
    double Ht[3] = {ht[0] * inv, ht[1] * inv, ht[2] * inv};
    if (!(Ht[2] > 0.0)) return 0.0;
    const double cosHO = dot3(Ht, vl);
    const double cosHI = dot3(Ht, ll);
    const double Ft = 1.0 - fresnel_dielectric(cosHO, eta);
    if (!(Ft > 0.0)) return 0.0;
    const double c2 = Ht[2] * Ht[2];
    const double sx = Ht[0] / ax;
    const double sy = Ht[1] / ay;
    const double s2 = sx * sx + sy * sy;
    const double denom = c2 + s2;
    const double D = 1.0 / (pi * ax * ay * denom * denom);
    const double G2 = 1.0 / (lambda(vl, ax, ay) + lambda(ll, ax, ay) + 1.0);
    return Ft * G2 * std::fabs(cosHI * cosHO) * eta * eta * D / hlen2 /
           vl[2];
  };
  // Reflection f * (n·l), exactly `osl_metal_brdf_ndl` with F0 from the
  // dielectric Fresnel term and `roughness = sqrt(alpha)`.
  auto refl_brdf_ndl = [&](double alpha, const double l[3]) {
    const double ndl = dot3(n, l);
    if (!(ndl > 0.0)) return 0.0;
    double hv[3] = {v[0] + l[0], v[1] + l[1], v[2] + l[2]};
    const double hl = std::sqrt(dot3(hv, hv));
    if (hl < 1e-9) return 0.0;
    for (int i = 0; i < 3; ++i) hv[i] /= hl;
    const double ndh = std::max(0.0, dot3(n, hv));
    const double vdh = std::max(0.0, dot3(v, hv));
    const double a = std::max(1e-3, alpha);
    const double a2 = a * a;
    const double dt = (ndh * ndh) * (a2 - 1.0) + 1.0;
    const double D = a2 / (pi * dt * dt);
    const double G = 2.0 * ndh / (vdh + a2 * (1.0 - vdh * vdh) + 1e-9);
    const double r = (eta - 1.0) / (eta + 1.0);
    const double f0 = r * r;
    const double m5 = std::pow(1.0 - vdh, 5.0);
    const double F = f0 + (1.0 - f0) * m5;
    return F * (D * G * ndl);
  };
  auto integrate = [&](bool transmission, double ax, double ay) {
    double integral = 0.0;
    const int theta_steps = 512;
    const int phi_steps = 1024;
    const double dtheta = (pi * 0.5) / double(theta_steps);
    const double dphi = (2.0 * pi) / double(phi_steps);
    for (int it = 0; it < theta_steps; ++it) {
      const double theta = (double(it) + 0.5) * dtheta;
      const double sin_t = std::sin(theta);
      const double cos_t = std::cos(theta);
      for (int ip = 0; ip < phi_steps; ++ip) {
        const double phi = (double(ip) + 0.5) * dphi;
        const double l[3] = {sin_t * std::cos(phi),
                             transmission ? -cos_t : cos_t,
                             sin_t * std::sin(phi)};
        integral += (transmission ? trans_brdf_ndl(ax, ay, l)
                                  : refl_brdf_ndl(ax, l)) *
                    sin_t * dtheta * dphi;
      }
    }
    return integral;
  };

  auto make_oso = [&](double xalpha, double yalpha, int refract,
                      const char* ux, const char* uy, const char* uz) {
    return std::string("OpenShadingLanguage 1.00\nshader trans\n") +
           "oparam closure color Ci 0\nglobal normal N\n" +
           "const string $cm \"microfacet\"\n" +
           "const string $cggx \"ggx\"\n" +
           "const vector $U " + ux + " " + uy + " " + uz + "\n" +
           "const float $ax " + std::to_string(xalpha) + "\n" +
           "const float $ay " + std::to_string(yalpha) + "\n" +
           "const float $e " + std::to_string(eta) + "\n" +
           "const int $r " + std::to_string(refract) + "\ntemp closure color $m\n" +
           "code ___main___\n\tclosure $m $cm $cggx N $U $ax $ay $e $r\n" +
           "\tassign Ci $m\n\tend\n";
  };

  auto make_scene = [&](const std::string& oso, const double sky[3],
                        const double ground[3], const double cam[3],
                        double fov) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "transmissive closure shader");
    shader.channel("role") = str("closure");
    shader.channel("sourceInline") = str(oso);
    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Diffuse");
    material.channel("albedo") = color({0.0, 0.0, 0.0});
    material.channel("roughness") = flt(0.5);
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "transmissive plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({cam[0], cam[1], cam[2]});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    camera.channel("fov") = flt(fov);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({0.0, -1.0, 0.0});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(0.0);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") = color({ground[0], ground[1], ground[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  auto mean = [](const std::vector<float>& image, int c) {
    double sum = 0.0;
    size_t count = 0;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      sum += image[k + size_t(c)];
      ++count;
    }
    return count > 0 ? sum / double(count) : 0.0;
  };

  const double env[3] = {0.2, 0.4, 0.8};
  const double black[3] = {0.0, 0.0, 0.0};
  const double cam_normal[3] = {0.0, 1.0, 0.0};
  RenderOptions opts;
  opts.spp = 8192;
  opts.resolution_over = "8x8";

  // Transmission-only: the constant-sky mean is the transmission quadrature.
  {
    const double ax = 0.4;
    const std::string oso = make_oso(ax, ax, 1, "1", "0", "0");
    Scene scene = make_scene(oso, env, env, cam_normal, 0.02);
    std::shared_ptr<const PlanOslProgram> record;
    std::string error;
    ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
       "plan binds the transmissive microfacet closure: " + error);
    ok(record->closure_type_mask ==
           osl_closure_type_bit(kOslClosureMicrofacet),
       "transmissive plan reflects the microfacet type");
    ok(record->closure_flag_mask == 0u,
       "transmissive plan carries no delta flag");

    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; transmissive microfacet render skipped");
      return;
    }
    ok(rendered, "transmissive microfacet render: " + error);
    const double want = env[0] * integrate(true, ax, ax);
    const double got = mean(image, 0);
    ok(std::fabs(got - want) <= 1e-2 * std::max(1.0, std::fabs(want)),
       "transmission-only sky mean equals the transmission quadrature (got " +
           std::to_string(got) + ", want " + std::to_string(want) + ")");
  }

  // refract=2: the mean is the reflection plus transmission quadrature.
  {
    const double ax = 0.4;
    const std::string oso = make_oso(ax, ax, 2, "1", "0", "0");
    Scene scene = make_scene(oso, env, env, cam_normal, 0.02);
    std::vector<float> image;
    RenderStats stats;
    std::string error;
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; refract=2 render skipped");
      return;
    }
    ok(rendered, "refract=2 render: " + error);
    const double want =
        env[0] * (integrate(false, ax, ax) + integrate(true, ax, ax));
    const double got = mean(image, 0);
    ok(std::fabs(got - want) <= 1e-2 * std::max(1.0, std::fabs(want)),
       "refract=2 sky mean equals the reflection+transmission quadrature (got " +
           std::to_string(got) + ", want " + std::to_string(want) + ")");
  }

  // Anisotropic transmission at a tilted view: the two orthogonal tangents
  // must produce different horizon-lit images. The environment is a sharp
  // sky/ground split, so rotating the anisotropic footprint changes how much
  // of the transmitted lobe crosses the horizon.
  {
    const double ax = 0.6;
    const double ay = 0.15;
    const double sky[3] = {0.9, 0.9, 0.9};
    const double ground[3] = {0.05, 0.05, 0.05};
    const double cam_tilted[3] = {0.8660254037844386, 0.5, 0.0};
    const std::string oso_x = make_oso(ax, ay, 1, "1", "0", "0");
    const std::string oso_z = make_oso(ax, ay, 1, "0", "0", "1");
    RenderOptions tilt_opts = opts;
    tilt_opts.spp = 4096;
    Scene scene_x = make_scene(oso_x, sky, ground, cam_tilted, 0.02);
    Scene scene_z = make_scene(oso_z, sky, ground, cam_tilted, 0.02);
    std::vector<float> image_x, image_z;
    RenderStats stats_x, stats_z;
    std::string error;
    const bool rendered_x =
        gpu_render(scene_x, tilt_opts, &image_x, &stats_x, &error);
    if (!rendered_x && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; anisotropic transmission comparison skipped");
      return;
    }
    error.clear();
    const bool rendered_z =
        gpu_render(scene_z, tilt_opts, &image_z, &stats_z, &error);
    ok(rendered_x && rendered_z,
       "anisotropic transmission comparison renders: " + error);
    double mean_delta = 0.0;
    for (int c = 0; c < 3; ++c)
      mean_delta =
          std::max(mean_delta, std::fabs(mean(image_x, c) - mean(image_z, c)));
    ok(mean_delta > 1e-3,
       "a 90-degree tangent rotation changes the transmissive image (mean "
       "delta " +
           std::to_string(mean_delta) + ")");
  }
}

// B2b5: `sheen_bsdf(N, albedo, roughness)` is the fixed additive sheen layer.
// The closure must reproduce a fixed material with the same sheen weight,
// colour and roughness bit-for-bit, and a diffuse+sheen packet must reproduce
// the fixed layered material. That proves the packet owns the layer and reuses
// the fixed sampling/NEE path rather than adding a second estimator. Two sheen
// slots with different roughness cannot map onto the one fixed layer and are a
// named mixture refusal.
void check_sheen_parity() {
  const double sheen_color[3] = {0.9, 0.6, 0.3};
  const double sheen_roughness = 0.8;
  const double diffuse[3] = {0.5, 0.6, 0.7};

  auto make_scene = [&](bool closure, bool with_diffuse,
                        const char* inline_oso = nullptr) {
    Scene scene;
    if (closure) {
      auto& shader = scene.add(1, "OslShader", "sheen closure shader");
      shader.channel("role") = str("closure");
      if (inline_oso)
        shader.channel("sourceInline") = str(inline_oso);
      else
        shader.channel("source") =
            str(with_diffuse
                    ? "tests/osl/fixtures/closure_transport_sheen_diffuse.oso"
                    : "tests/osl/fixtures/closure_transport_sheen.oso");

      auto& material = scene.add(2, "Material", "closure material");
      material.channel("model") = str("Specular");
      material.channel("albedo") = color({0.1, 0.1, 0.1});
      material.channel("roughness") = flt(0.9);

      scene.links.push_back({{1, "output"}, {2, "osl"}});
    } else {
      auto& material = scene.add(2, "Material", "fixed sheen material");
      material.channel("model") = str("Diffuse");
      material.channel("albedo") =
          color({with_diffuse ? diffuse[0] : 0.0,
                 with_diffuse ? diffuse[1] : 0.0,
                 with_diffuse ? diffuse[2] : 0.0});
      material.channel("roughness") = flt(0.0);
      material.channel("sheen") = flt(1.0);
      material.channel("sheenColor") =
          color({sheen_color[0], sheen_color[1], sheen_color[2]});
      material.channel("sheenRoughness") = flt(sheen_roughness);
    }

    auto& plane = scene.add(3, "Plane", "sheen plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 3.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("fov") = flt(40.0);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({0.35, -1.0, -0.4});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(3.0);

    auto& sky = scene.add(6, "SkyLight", "sky");
    sky.channel("skyColor") = color({0.2, 0.3, 0.5});
    sky.channel("groundColor") = color({0.03, 0.03, 0.035});
    sky.channel("intensity") = flt(0.5);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";
  std::string error;

  for (int pass = 0; pass < 2; ++pass) {
    const bool with_diffuse = pass == 1;
    Scene closure_scene = make_scene(true, with_diffuse);
    std::shared_ptr<const PlanOslProgram> record;
    error.clear();
    ok(build_osl_program(closure_scene, *closure_scene.get(1), "", &record,
                         &error),
       "plan binds the sheen closure: " + error);
    const uint32_t expected =
        osl_closure_type_bit(kOslClosureSheen) |
        (with_diffuse ? osl_closure_type_bit(kOslClosureDiffuse) : 0u);
    ok(record->closure_type_mask == expected,
       with_diffuse ? "diffuse+sheen plan reflects both types"
                    : "sheen plan reflects only the sheen type");
    ok(record->closure_flag_mask == 0, "sheen plan reflects no flags");

    Scene fixed_scene = make_scene(false, with_diffuse);

    std::vector<float> closure_image;
    std::vector<float> fixed_image;
    RenderStats closure_stats;
    RenderStats fixed_stats;
    error.clear();
    const bool closure_rendered = gpu_render(closure_scene, opts,
                                             &closure_image, &closure_stats,
                                             &error);
    if (!closure_rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; sheen closure parity skipped");
      return;
    }
    ok(closure_rendered, "sheen closure render: " + error);
    error.clear();
    ok(gpu_render(fixed_scene, opts, &fixed_image, &fixed_stats, &error),
       "fixed sheen control render: " + error);
    ok(closure_image.size() == fixed_image.size(),
       "sheen closure and fixed control share the extent");
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k < closure_image.size(); ++k) {
      const float delta = std::fabs(closure_image[k] - fixed_image[k]);
      max_delta = std::max(max_delta, delta);
      if (closure_image[k] != fixed_image[k]) ++mismatches;
    }
    ok(mismatches == 0,
       std::string(with_diffuse ? "diffuse+sheen" : "sheen") +
           " closure matches the fixed path bit-for-bit (max delta " +
           std::to_string(max_delta) + ")");
  }

  {
    // Two sheen slots with different roughness need per-lobe sampling; the
    // fixed layer has one roughness and must not silently pick one.
    const char* mixed_oso =
        "OpenShadingLanguage 1.00\nshader csm\noparam closure color Ci 0\n"
        "global normal N\nconst string $cs \"sheen_bsdf\"\n"
        "const color $a 0.9 0.6 0.3\nconst float $r1 0.2\n"
        "const float $r2 0.8\ntemp closure color $s1\n"
        "temp closure color $s2\ntemp closure color $sum\n"
        "code ___main___\n\tclosure $s1 $cs N $a $r1\n"
        "\tclosure $s2 $cs N $a $r2\n\tadd $sum $s1 $s2\n"
        "\tassign Ci $sum\n\tend\n";
    Scene scene = make_scene(true, false, mixed_oso);
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; sheen roughness mixture refusal skipped");
      return;
    }
    ok(!rendered, "two sheen roughnesses are refused");
    ok(error.find("mixed sampled lobes") != std::string::npos,
       "the sheen mixture refusal names the sampled lobes (got " + error + ")");
  }
}

// B2b7: a diffuse + untinted (scalar-F0) microfacet + additive sheen packet is
// exactly the fixed `Specular` model with the same albedo, scalar F0,
// roughness and sheen layer. The fixed path already owns that sampling, PDF,
// NEE and sheen estimator, so the closure must reproduce it bit-for-bit. A
// tinted F0 has no fixed model and is covered by the B2b8 mixture gate.
void check_layered_specular_parity() {
  const double diffuse[3] = {0.5, 0.6, 0.7};
  const double sheen_color[3] = {0.9, 0.6, 0.3};
  const double sheen_roughness = 0.8;
  // Match the kernel's float Fresnel and sqrt(alpha) exactly.
  const float alpha = 0.25f;
  const float eta = 1.5f;
  const float fresnel = (eta - 1.0f) / (eta + 1.0f);
  const float f0 = fresnel * fresnel;
  const float roughness = std::sqrt(alpha);

  auto make_scene = [&](bool closure) {
    Scene scene;
    if (closure) {
      auto& shader = scene.add(1, "OslShader", "layered specular shader");
      shader.channel("role") = str("closure");
      shader.channel("source") = str(
          "tests/osl/fixtures/closure_transport_diffuse_microfacet_sheen.oso");

      auto& material = scene.add(2, "Material", "closure material");
      material.channel("model") = str("Specular");
      material.channel("albedo") = color({0.1, 0.1, 0.1});
      material.channel("roughness") = flt(0.9);

      scene.links.push_back({{1, "output"}, {2, "osl"}});
    } else {
      auto& material = scene.add(2, "Material", "fixed specular control");
      material.channel("model") = str("Specular");
      material.channel("albedo") =
          color({diffuse[0], diffuse[1], diffuse[2]});
      material.channel("roughness") = flt(roughness);
      material.channel("specular") = flt(f0);
      material.channel("sheen") = flt(1.0);
      material.channel("sheenColor") =
          color({sheen_color[0], sheen_color[1], sheen_color[2]});
      material.channel("sheenRoughness") = flt(sheen_roughness);
    }

    auto& plane = scene.add(3, "Plane", "layered plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 3.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("fov") = flt(40.0);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({0.35, -1.0, -0.4});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(3.0);

    auto& sky = scene.add(6, "SkyLight", "sky");
    sky.channel("skyColor") = color({0.2, 0.3, 0.5});
    sky.channel("groundColor") = color({0.03, 0.03, 0.035});
    sky.channel("intensity") = flt(0.5);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  Scene closure_scene = make_scene(true);
  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(closure_scene, *closure_scene.get(1), "", &record,
                       &error),
     "plan binds the layered specular closure: " + error);
  const uint32_t expected = osl_closure_type_bit(kOslClosureDiffuse) |
                            osl_closure_type_bit(kOslClosureMicrofacet) |
                            osl_closure_type_bit(kOslClosureSheen);
  ok(record->closure_type_mask == expected,
     "diffuse+microfacet+sheen plan reflects all three types");
  ok(record->closure_flag_mask == 0,
     "diffuse+microfacet+sheen plan reflects no flags");

  Scene fixed_scene = make_scene(false);

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";
  std::vector<float> closure_image;
  std::vector<float> fixed_image;
  RenderStats closure_stats;
  RenderStats fixed_stats;
  error.clear();
  const bool closure_rendered =
      gpu_render(closure_scene, opts, &closure_image, &closure_stats, &error);
  if (!closure_rendered && error.find("no Metal device") != std::string::npos) {
    note("no Metal device; layered specular closure parity skipped");
    return;
  }
  ok(closure_rendered, "layered specular closure render: " + error);
  error.clear();
  ok(gpu_render(fixed_scene, opts, &fixed_image, &fixed_stats, &error),
     "fixed specular control render: " + error);
  ok(closure_image.size() == fixed_image.size(),
     "layered specular closure and fixed control share the extent");
  size_t mismatches = 0;
  float max_delta = 0.0f;
  for (size_t k = 0; k < closure_image.size(); ++k) {
    const float delta = std::fabs(closure_image[k] - fixed_image[k]);
    max_delta = std::max(max_delta, delta);
    if (closure_image[k] != fixed_image[k]) ++mismatches;
  }
  ok(mismatches == 0,
     "diffuse+microfacet+sheen closure matches the fixed Specular path "
     "bit-for-bit (max delta " +
         std::to_string(max_delta) + ")");
}

// B2b8: a diffuse + coloured-F0 finite microfacet + additive sheen packet has
// no fixed model (model 2's specular F0 is scalar, model 1 has no diffuse
// base), so it rides the B2b6 per-lane mixture and adds the sheen term to the
// summed BRDF. The sheen lobe needs no third sampling strategy because the
// diffuse+GGX density covers the hemisphere. The gate pins sun-only NEE
// against the summed analytic BRDF and a constant-sky mean against the
// summed-BRDF quadrature, with a tilted view so the grazing sheen term is
// actually exercised.
void check_coloured_microfacet_sheen_mixture() {
  const double pi = 3.14159265358979323846;
  const double diffuse[3] = {0.5, 0.6, 0.7};
  const double tint[3] = {0.5, 0.7, 0.9};
  const double sheen_color[3] = {0.9, 0.6, 0.3};
  const double sheen_roughness = 0.8;
  // Match the kernel's float Fresnel and sqrt(alpha).
  const float alpha = 0.25f;
  const float eta = 1.5f;
  const float fresnel = (eta - 1.0f) / (eta + 1.0f);
  const float f0 = fresnel * fresnel;
  const double f0d[3] = {tint[0] * double(f0), tint[1] * double(f0),
                         tint[2] * double(f0)};
  const double roughnessd = double(std::sqrt(alpha));
  const double sun_intensity = 3.0;
  const double sun_raw[3] = {0.35, -1.0, -0.4};
  const double sun_len = std::sqrt(sun_raw[0] * sun_raw[0] +
                                   sun_raw[1] * sun_raw[1] +
                                   sun_raw[2] * sun_raw[2]);
  const double light[3] = {-sun_raw[0] / sun_len, -sun_raw[1] / sun_len,
                           -sun_raw[2] / sun_len};
  const double n[3] = {0.0, 1.0, 0.0};
  // Tilted camera so n·v is well below 1 and the sheen rim is non-zero.
  const double camera[3] = {0.5, 1.0, 3.0};
  const double camera_len = std::sqrt(camera[0] * camera[0] +
                                      camera[1] * camera[1] +
                                      camera[2] * camera[2]);
  const double v[3] = {camera[0] / camera_len, camera[1] / camera_len,
                       camera[2] / camera_len};
  const double ndv = v[1];
  const double sheen_p = 1.0 + 4.0 * (1.0 - sheen_roughness);
  const double sheen_g = std::pow(std::max(0.0, 1.0 - ndv), sheen_p);

  // Mirrors osl_mix_brdf_ndl() in kernels.metal: Lambert + coloured metal GGX
  // + the fixed additive sheen term, already multiplied by n·l.
  auto mix_brdf_ndl = [&](const double l[3]) -> std::array<double, 3> {
    const double ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
    if (ndl <= 0.0) return {0.0, 0.0, 0.0};
    const double h_raw[3] = {v[0] + l[0], v[1] + l[1], v[2] + l[2]};
    const double h_len = std::sqrt(h_raw[0] * h_raw[0] +
                                   h_raw[1] * h_raw[1] +
                                   h_raw[2] * h_raw[2]);
    const double h[3] = {h_raw[0] / h_len, h_raw[1] / h_len,
                         h_raw[2] / h_len};
    const double ndh = std::max(0.0, n[0] * h[0] + n[1] * h[1] + n[2] * h[2]);
    const double vdh = std::max(0.0, v[0] * h[0] + v[1] * h[1] + v[2] * h[2]);
    const double a = std::max(1e-3, roughnessd * roughnessd);
    const double a2 = a * a;
    const double dt = ndh * ndh * (a2 - 1.0) + 1.0;
    const double D = a2 / (pi * dt * dt);
    const double G = 2.0 * ndh / (vdh + a2 * (1.0 - vdh * vdh) + 1e-9);
    const double schlick = std::pow(1.0 - vdh, 5.0);
    std::array<double, 3> result;
    for (int c = 0; c < 3; ++c) {
      const double F = f0d[c] + (1.0 - f0d[c]) * schlick;
      const double metal = F * D * G * ndl;
      const double sheen = sheen_color[c] * (sheen_g * ndl / pi);
      result[size_t(c)] = diffuse[c] * (ndl / pi) + metal + sheen;
    }
    return result;
  };

  const char* oso =
      "OpenShadingLanguage 1.00\nshader cmst\noparam closure color Ci 0\n"
      "global normal N\nconst string $cd \"diffuse\"\n"
      "const string $cm \"microfacet\"\nconst string $cggx \"ggx\"\n"
      "const string $cs \"sheen_bsdf\"\n"
      "const color $dcol 0.5 0.6 0.7\nconst color $tint 0.5 0.7 0.9\n"
      "const color $scol 0.9 0.6 0.3\nconst float $alpha 0.25\n"
      "const float $eta 1.5\nconst int $refr 0\nconst float $srough 0.8\n"
      "temp closure color $d\ntemp closure color $m\ntemp closure color $s\n"
      "temp closure color $t\ntemp closure color $u\n"
      "code ___main___\n\tclosure $d $cd N\n\tmul $d $d $dcol\n"
      "\tclosure $m $cm $cggx N $alpha $eta $refr\n\tmul $m $m $tint\n"
      "\tclosure $s $cs N $scol $srough\n\tadd $t $d $m\n\tadd $u $t $s\n"
      "\tassign Ci $u\n\tend\n";

  auto make_scene = [&](double sun_int, const double sky[3]) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "coloured layered shader");
    shader.channel("role") = str("closure");
    shader.channel("sourceInline") = str(oso);
    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Specular");
    material.channel("albedo") = color({0.1, 0.1, 0.1});
    material.channel("roughness") = flt(0.9);
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "coloured layered plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& cam = scene.add(4, "Camera", "camera");
    cam.channel("position") = color({camera[0], camera[1], camera[2]});
    cam.channel("target") = color({0.0, 0.0, 0.0});
    cam.channel("up") = color({0.0, 0.0, 1.0});
    // Small FOV keeps the view direction effectively constant across pixels.
    cam.channel("fov") = flt(0.1);
    cam.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({sun_raw[0], sun_raw[1], sun_raw[2]});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(sun_int);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  std::string error;
  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";

  {
    const double sky_black[3] = {0.0, 0.0, 0.0};
    Scene scene = make_scene(3.0, sky_black);
    // The plan must accept the coloured three-layer packet.
    std::shared_ptr<const PlanOslProgram> record;
    ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
       "plan binds the coloured layered closure: " + error);
    const uint32_t expected = osl_closure_type_bit(kOslClosureDiffuse) |
                              osl_closure_type_bit(kOslClosureMicrofacet) |
                              osl_closure_type_bit(kOslClosureSheen);
    ok(record->closure_type_mask == expected,
       "coloured layered plan reflects all three types");
    ok(record->closure_flag_mask == 0,
       "coloured layered plan reflects no flags");

    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; coloured layered NEE gate skipped");
      return;
    }
    ok(rendered, "coloured layered sun-only render: " + error);
    const std::array<double, 3> expected_brdf = mix_brdf_ndl(light);
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) {
        const double want = expected_brdf[size_t(c)] * sun_intensity;
        const float delta =
            std::fabs(image[k + size_t(c)] - float(want));
        max_delta = std::max(max_delta, delta);
        if (delta > 1e-2f * std::max(1.0f, float(want))) ++mismatches;
      }
    }
    ok(mismatches == 0,
       "coloured layered NEE equals the summed analytic BRDF (max delta " +
           std::to_string(max_delta) + ")");
  }

  {
    const double sky[3] = {0.2, 0.4, 0.8};
    Scene scene = make_scene(0.0, sky);
    RenderOptions sky_opts = opts;
    sky_opts.spp = 512;
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, sky_opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; coloured layered sky gate skipped");
      return;
    }
    ok(rendered, "coloured layered sky-only render: " + error);

    double integral[3] = {0.0, 0.0, 0.0};
    const int theta_steps = 1024;
    const int phi_steps = 2048;
    const double dtheta = (pi * 0.5) / double(theta_steps);
    const double dphi = (2.0 * pi) / double(phi_steps);
    for (int it = 0; it < theta_steps; ++it) {
      const double theta = (double(it) + 0.5) * dtheta;
      const double sin_t = std::sin(theta);
      const double cos_t = std::cos(theta);
      for (int ip = 0; ip < phi_steps; ++ip) {
        const double phi = (double(ip) + 0.5) * dphi;
        const double l[3] = {sin_t * std::cos(phi), cos_t,
                             sin_t * std::sin(phi)};
        const std::array<double, 3> f = mix_brdf_ndl(l);
        const double dw = sin_t * dtheta * dphi;
        for (int c = 0; c < 3; ++c) integral[c] += f[size_t(c)] * dw;
      }
    }

    double sum[3] = {0.0, 0.0, 0.0};
    size_t pixels = 0;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) sum[c] += image[k + size_t(c)];
      ++pixels;
    }
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (int c = 0; c < 3; ++c) {
      const double want = sky[c] * integral[c];
      const double got = sum[c] / double(pixels);
      const double delta = std::fabs(got - want);
      max_delta = std::max(max_delta, float(delta));
      if (delta > 5e-3 * std::max(1.0, std::fabs(want))) ++mismatches;
    }
    ok(mismatches == 0,
       "coloured layered sky mean equals the BRDF quadrature (max delta " +
           std::to_string(max_delta) + ")");
  }
}

// B2b10: two or more finite microfacet slots plus the diffuse base and the
// additive sheen layer form one generalized pick-one mixture. The estimator
// selects the diffuse lobe or one GGX lobe by the luminance weights, evaluates
// the summed BRDF and divides by the summed density. The gate pins sun-only NEE
// against the summed analytic BRDF and a constant-sky mean against the
// summed-BRDF quadrature, with a tilted view so the sheen rim is non-zero.
void check_multi_microfacet_mixture() {
  const double pi = 3.14159265358979323846;
  const double diffuse[3] = {0.3, 0.35, 0.4};
  const double sheen_color[3] = {0.2, 0.25, 0.3};
  const double sheen_roughness = 0.5;
  const float alpha1 = 0.09f;
  const float alpha2 = 0.36f;
  const float eta = 1.5f;
  const float fresnel = (eta - 1.0f) / (eta + 1.0f);
  const float f0 = fresnel * fresnel;
  const double f0d = double(f0);
  const double roughness1 = double(std::sqrt(alpha1));
  const double roughness2 = double(std::sqrt(alpha2));
  const double sun_intensity = 3.0;
  const double sun_raw[3] = {0.35, -1.0, -0.4};
  const double sun_len = std::sqrt(sun_raw[0] * sun_raw[0] +
                                   sun_raw[1] * sun_raw[1] +
                                   sun_raw[2] * sun_raw[2]);
  const double light[3] = {-sun_raw[0] / sun_len, -sun_raw[1] / sun_len,
                           -sun_raw[2] / sun_len};
  const double n[3] = {0.0, 1.0, 0.0};
  const double camera[3] = {0.5, 1.0, 3.0};
  const double camera_len = std::sqrt(camera[0] * camera[0] +
                                      camera[1] * camera[1] +
                                      camera[2] * camera[2]);
  const double v[3] = {camera[0] / camera_len, camera[1] / camera_len,
                       camera[2] / camera_len};
  const double ndv = v[1];
  const double sheen_p = 1.0 + 4.0 * (1.0 - sheen_roughness);
  const double sheen_g = std::pow(std::max(0.0, 1.0 - ndv), sheen_p);

  // One metal GGX lobe, mirroring osl_metal_brdf_ndl().
  auto metal_ndl = [&](const double l[3], double ndl, double roughness)
      -> double {
    const double h_raw[3] = {v[0] + l[0], v[1] + l[1], v[2] + l[2]};
    const double h_len = std::sqrt(h_raw[0] * h_raw[0] +
                                   h_raw[1] * h_raw[1] +
                                   h_raw[2] * h_raw[2]);
    if (h_len < 1e-12) return 0.0;
    const double h[3] = {h_raw[0] / h_len, h_raw[1] / h_len,
                         h_raw[2] / h_len};
    const double ndh = std::max(0.0, n[0] * h[0] + n[1] * h[1] + n[2] * h[2]);
    const double vdh = std::max(0.0, v[0] * h[0] + v[1] * h[1] + v[2] * h[2]);
    const double a = std::max(1e-3, roughness * roughness);
    const double a2 = a * a;
    const double dt = ndh * ndh * (a2 - 1.0) + 1.0;
    const double D = a2 / (pi * dt * dt);
    const double G = 2.0 * ndh / (vdh + a2 * (1.0 - vdh * vdh) + 1e-9);
    const double fres = f0d + (1.0 - f0d) * std::pow(1.0 - vdh, 5.0);
    return fres * D * G * ndl;
  };

  // Mirrors osl_finite_brdf_ndl(): Lambert + two GGX lobes + sheen.
  auto multi_brdf_ndl = [&](const double l[3]) -> std::array<double, 3> {
    const double ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
    if (ndl <= 0.0) return {0.0, 0.0, 0.0};
    const double metal = metal_ndl(l, ndl, roughness1) +
                         metal_ndl(l, ndl, roughness2);
    std::array<double, 3> result;
    for (int c = 0; c < 3; ++c) {
      const double sheen = sheen_color[c] * (sheen_g * ndl / pi);
      result[size_t(c)] = diffuse[c] * (ndl / pi) + metal + sheen;
    }
    return result;
  };

  const char* oso =
      "OpenShadingLanguage 1.00\nshader cmulti\noparam closure color Ci 0\n"
      "global normal N\nconst string $cd \"diffuse\"\n"
      "const string $cm \"microfacet\"\nconst string $cggx \"ggx\"\n"
      "const string $cs \"sheen_bsdf\"\n"
      "const color $dcol 0.3 0.35 0.4\nconst color $scol 0.2 0.25 0.3\n"
      "const float $a1 0.09\nconst float $a2 0.36\n"
      "const float $e 1.5\nconst int $r 0\nconst float $srough 0.5\n"
      "temp closure color $d\ntemp closure color $m1\ntemp closure color $m2\n"
      "temp closure color $s\ntemp closure color $t\ntemp closure color $u\n"
      "code ___main___\n\tclosure $d $cd N\n\tmul $d $d $dcol\n"
      "\tclosure $m1 $cm $cggx N $a1 $e $r\n"
      "\tclosure $m2 $cm $cggx N $a2 $e $r\n"
      "\tclosure $s $cs N $scol $srough\n"
      "\tadd $t $d $m1\n\tadd $u $t $m2\n\tadd $t $u $s\n"
      "\tassign Ci $t\n\tend\n";

  auto make_scene = [&](double sun_int, const double sky[3]) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "multi layered shader");
    shader.channel("role") = str("closure");
    shader.channel("sourceInline") = str(oso);
    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Specular");
    material.channel("albedo") = color({0.1, 0.1, 0.1});
    material.channel("roughness") = flt(0.9);
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "multi layered plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& cam = scene.add(4, "Camera", "camera");
    cam.channel("position") = color({camera[0], camera[1], camera[2]});
    cam.channel("target") = color({0.0, 0.0, 0.0});
    cam.channel("up") = color({0.0, 0.0, 1.0});
    cam.channel("fov") = flt(0.1);
    cam.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({sun_raw[0], sun_raw[1], sun_raw[2]});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(sun_int);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  std::string error;
  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";

  {
    const double sky_black[3] = {0.0, 0.0, 0.0};
    Scene scene = make_scene(3.0, sky_black);
    std::shared_ptr<const PlanOslProgram> record;
    ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
       "plan binds the multi-lobe closure: " + error);
    const uint32_t expected = osl_closure_type_bit(kOslClosureDiffuse) |
                              osl_closure_type_bit(kOslClosureMicrofacet) |
                              osl_closure_type_bit(kOslClosureSheen);
    ok(record->closure_type_mask == expected,
       "multi-lobe plan reflects all three types");
    ok(record->closure_flag_mask == 0, "multi-lobe plan reflects no flags");

    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; multi-lobe NEE gate skipped");
      return;
    }
    ok(rendered, "multi-lobe sun-only render: " + error);
    const std::array<double, 3> expected_brdf = multi_brdf_ndl(light);
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) {
        const double want = expected_brdf[size_t(c)] * sun_intensity;
        const float delta = std::fabs(image[k + size_t(c)] - float(want));
        max_delta = std::max(max_delta, delta);
        if (delta > 1e-2f * std::max(1.0f, float(want))) ++mismatches;
      }
    }
    ok(mismatches == 0,
       "multi-lobe NEE equals the summed analytic BRDF (max delta " +
           std::to_string(max_delta) + ")");
  }

  {
    const double sky[3] = {0.2, 0.4, 0.8};
    Scene scene = make_scene(0.0, sky);
    RenderOptions sky_opts = opts;
    sky_opts.spp = 8192;
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, sky_opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; multi-lobe sky gate skipped");
      return;
    }
    ok(rendered, "multi-lobe sky-only render: " + error);

    double integral[3] = {0.0, 0.0, 0.0};
    const int theta_steps = 1024;
    const int phi_steps = 2048;
    const double dtheta = (pi * 0.5) / double(theta_steps);
    const double dphi = (2.0 * pi) / double(phi_steps);
    for (int it = 0; it < theta_steps; ++it) {
      const double theta = (double(it) + 0.5) * dtheta;
      const double sin_t = std::sin(theta);
      const double cos_t = std::cos(theta);
      for (int ip = 0; ip < phi_steps; ++ip) {
        const double phi = (double(ip) + 0.5) * dphi;
        const double l[3] = {sin_t * std::cos(phi), cos_t,
                             sin_t * std::sin(phi)};
        const std::array<double, 3> f = multi_brdf_ndl(l);
        const double dw = sin_t * dtheta * dphi;
        for (int c = 0; c < 3; ++c) integral[c] += f[size_t(c)] * dw;
      }
    }

    double sum[3] = {0.0, 0.0, 0.0};
    size_t pixels = 0;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) sum[c] += image[k + size_t(c)];
      ++pixels;
    }
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (int c = 0; c < 3; ++c) {
      const double want = sky[c] * integral[c];
      const double got = sum[c] / double(pixels);
      const double delta = std::fabs(got - want);
      max_delta = std::max(max_delta, float(delta));
      if (delta > 1e-2 * std::max(1.0, std::fabs(want))) ++mismatches;
    }
    ok(mismatches == 0,
       "multi-lobe sky mean equals the BRDF quadrature (max delta " +
           std::to_string(max_delta) + ")");
  }
}

// B2b9: the closure role uses the same Stage A texture runtime and nested
// `OslTextureTable` as a surface program. The transport already forwards
// `osl.textures[program]` to the closure wrapper; this gate pins that the
// emitter accepts `texture`/`gettextureinfo` in the closure role, that the plan
// records the binding and loads the image, and that a closure tinted by a
// texture texel matches a fixed Lambert material with that texel colour.
// Constant texel-centre coordinates keep the check independent of the plane's
// UV layout while still exercising s/t binding.
void check_textured_closure_transport() {
  const std::string image_path = "tests/osl/fixtures/texture_grid.ppm";
  PlanImage grid;
  std::string image_error;
  ok(load_image(image_path, &grid, &image_error),
     "loads the closure texture fixture: " + image_error);
  ok(grid.width == 4 && grid.height == 4,
     "closure texture fixture is 4x4");

  auto texel_color = [&](int col, int row) {
    const size_t base =
        (size_t(row) * size_t(grid.width) + size_t(col)) * 4u;
    return Vec3{grid.rgba[base], grid.rgba[base + 1], grid.rgba[base + 2]};
  };

  auto make_oso = [&](double u, double v) {
    std::ostringstream out;
    out << "OpenShadingLanguage 1.00\nshader ctex\n"
        << "oparam closure color Ci 0\n"
        << "global normal N\n"
        << "const string $cd \"diffuse\"\n"
        << "const string $file \"" << image_path << "\"\n"
        << "const string $wrap \"wrap\"\n"
        << "const string $clamp \"clamp\"\n"
        << "const string $space \"colorspace\"\n"
        << "const string $linear \"linear\"\n"
        << "const string $resname \"resolution\"\n"
        << "const float $u " << u << "\nconst float $v " << v << "\n"
        << "temp color $c\ntemp closure color $d\ntemp int $ok\n"
        << "temp int[2] $res\n"
        << "code ___main___\n"
        << "\ttexture $c $file $u $v $wrap $clamp $space $linear\n"
        << "\tgettextureinfo $ok $file $resname $res\n"
        << "\tclosure $d $cd N\n\tmul $d $d $c\n\tassign Ci $d\n\tend\n";
    return out.str();
  };

  auto make_scene = [&](bool closure, const std::string& oso,
                        Vec3 albedo) {
    Scene scene;
    if (closure) {
      auto& shader = scene.add(1, "OslShader", "textured closure shader");
      shader.channel("role") = str("closure");
      shader.channel("sourceInline") = str(oso);
      auto& material = scene.add(2, "Material", "closure material");
      material.channel("model") = str("Specular");
      material.channel("albedo") = color({0.1, 0.1, 0.1});
      material.channel("roughness") = flt(0.9);
      scene.links.push_back({{1, "output"}, {2, "osl"}});
    } else {
      auto& material = scene.add(2, "Material", "fixed textured control");
      material.channel("model") = str("Diffuse");
      material.channel("albedo") = color(albedo);
      material.channel("roughness") = flt(0.0);
    }

    auto& plane = scene.add(3, "Plane", "textured plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 3.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("fov") = flt(40.0);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({0.35, -1.0, -0.4});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(3.0);

    auto& sky = scene.add(6, "SkyLight", "sky");
    sky.channel("skyColor") = color({0.2, 0.3, 0.5});
    sky.channel("groundColor") = color({0.03, 0.03, 0.035});
    sky.channel("intensity") = flt(0.5);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";
  std::string error;

  const struct {
    int col;
    int row;
  } texels[] = {{0, 0}, {2, 1}};
  for (const auto& texel : texels) {
    const double u = (double(texel.col) + 0.5) / double(grid.width);
    const double v = (double(texel.row) + 0.5) / double(grid.height);
    const Vec3 want = texel_color(texel.col, texel.row);
    Scene closure_scene = make_scene(true, make_oso(u, v), want);

    std::shared_ptr<const PlanOslProgram> record;
    error.clear();
    ok(build_osl_program(closure_scene, *closure_scene.get(1), "", &record,
                         &error),
       "plan binds the textured closure: " + error);
    ok(record->role == "closure", "textured program keeps the closure role");
    ok(record->textures.size() == 1,
       "textured closure reflects one texture binding");
    ok(record->textures[0].kind == 0 && record->textures[0].srgb == 0,
       "textured closure binding is a linear 2D image");

    Scene fixed_scene = make_scene(false, "", want);
    std::vector<float> closure_image;
    std::vector<float> fixed_image;
    RenderStats closure_stats;
    RenderStats fixed_stats;
    error.clear();
    const bool rendered = gpu_render(closure_scene, opts, &closure_image,
                                     &closure_stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; textured closure parity skipped");
      return;
    }
    ok(rendered, "textured closure render: " + error);
    error.clear();
    ok(gpu_render(fixed_scene, opts, &fixed_image, &fixed_stats, &error),
       "fixed textured control render: " + error);
    ok(closure_image.size() == fixed_image.size(),
       "textured closure and fixed control share the extent");
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k < closure_image.size(); ++k) {
      const float delta = std::fabs(closure_image[k] - fixed_image[k]);
      max_delta = std::max(max_delta, delta);
      if (delta > 1e-6f) ++mismatches;
    }
    ok(mismatches == 0,
       "textured closure texel (" + std::to_string(texel.col) + "," +
           std::to_string(texel.row) +
           ") matches the fixed Lambert colour (max delta " +
           std::to_string(max_delta) + ")");
  }
}

// B2b6: one diffuse plus one finite microfacet lobe is sampled per lane. The
// gate proves the two reductions (a zero-weight half falls back to the exact
// fixed single-lobe path) and the genuine mixture: sun-only NEE must equal the
// summed analytic BRDF, and a constant-sky render must equal the quadrature of
// the summed BRDF over the hemisphere (NEE + BSDF MIS).
void check_diffuse_microfacet_mixture() {
  const double pi = 3.14159265358979323846;
  const double diffuse[3] = {0.5, 0.6, 0.7};
  // Match the kernel's float Fresnel and sqrt(alpha) exactly; the fixed metal
  // control must use the same float F0/roughness or the parity is a few ULPs
  // off even though the code path is identical.
  const float alpha = 0.25f;
  const float eta = 1.5f;
  const float fresnel = (eta - 1.0f) / (eta + 1.0f);
  const float f0 = fresnel * fresnel;
  const float roughness = std::sqrt(alpha);
  const double f0d = double(f0);
  const double roughnessd = double(roughness);
  const double sun_intensity = 3.0;
  const double sun_raw[3] = {0.35, -1.0, -0.4};
  const double sun_len = std::sqrt(sun_raw[0] * sun_raw[0] +
                                   sun_raw[1] * sun_raw[1] +
                                   sun_raw[2] * sun_raw[2]);
  // `SunLight.direction` points down; the transport consumes "to light".
  const double light[3] = {-sun_raw[0] / sun_len, -sun_raw[1] / sun_len,
                           -sun_raw[2] / sun_len};
  const double n[3] = {0.0, 1.0, 0.0};
  const double v[3] = {0.0, 1.0, 0.0};

  // Mirrors osl_mix_brdf_ndl() in kernels.metal: Lambert + the fixed metal
  // GGX lobe, already multiplied by n·l.
  auto mix_brdf_ndl = [&](const double l[3]) -> std::array<double, 3> {
    const double ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
    if (ndl <= 0.0) return {0.0, 0.0, 0.0};
    const double h_raw[3] = {v[0] + l[0], v[1] + l[1], v[2] + l[2]};
    const double h_len = std::sqrt(h_raw[0] * h_raw[0] +
                                   h_raw[1] * h_raw[1] +
                                   h_raw[2] * h_raw[2]);
    const double h[3] = {h_raw[0] / h_len, h_raw[1] / h_len,
                         h_raw[2] / h_len};
    const double ndh = std::max(0.0, n[0] * h[0] + n[1] * h[1] + n[2] * h[2]);
    const double vdh = std::max(0.0, v[0] * h[0] + v[1] * h[1] + v[2] * h[2]);
    const double a = std::max(1e-3, roughnessd * roughnessd);
    const double a2 = a * a;
    const double dt = ndh * ndh * (a2 - 1.0) + 1.0;
    const double D = a2 / (pi * dt * dt);
    const double G = 2.0 * ndh / (vdh + a2 * (1.0 - vdh * vdh) + 1e-9);
    const double fres = f0d + (1.0 - f0d) * std::pow(1.0 - vdh, 5.0);
    const double metal = fres * D * G * ndl;
    return {diffuse[0] * (ndl / pi) + metal,
            diffuse[1] * (ndl / pi) + metal,
            diffuse[2] * (ndl / pi) + metal};
  };

  auto make_scene = [&](int kind, const char* inline_oso, double sun_int,
                        const double sky[3], double fov) {
    Scene scene;
    if (kind == 0 || kind == 1) {
      auto& shader = scene.add(1, "OslShader", "mix closure shader");
      shader.channel("role") = str("closure");
      if (kind == 1)
        shader.channel("sourceInline") = str(inline_oso);
      else
        shader.channel("source") = str(
            "tests/osl/fixtures/closure_transport_diffuse_microfacet.oso");
      auto& material = scene.add(2, "Material", "closure material");
      material.channel("model") = str("Specular");
      material.channel("albedo") = color({0.1, 0.1, 0.1});
      material.channel("roughness") = flt(0.9);
      scene.links.push_back({{1, "output"}, {2, "osl"}});
    } else if (kind == 2) {
      auto& material = scene.add(2, "Material", "fixed Lambert control");
      material.channel("model") = str("Diffuse");
      material.channel("albedo") =
          color({diffuse[0], diffuse[1], diffuse[2]});
      material.channel("roughness") = flt(0.0);
    } else {
      auto& material = scene.add(2, "Material", "fixed metal control");
      material.channel("model") = str("Metal");
      material.channel("albedo") = color({f0, f0, f0});
      material.channel("roughness") = flt(roughness);
    }

    auto& plane = scene.add(3, "Plane", "mix plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 0.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    camera.channel("fov") = flt(fov);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({sun_raw[0], sun_raw[1], sun_raw[2]});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(sun_int);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  const double sky_std[3] = {0.2, 0.3, 0.5};
  const double sky_black[3] = {0.0, 0.0, 0.0};
  const double sky_env[3] = {0.2, 0.4, 0.8};

  Scene mix_scene = make_scene(0, nullptr, sun_intensity, sky_std, 40.0);
  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(mix_scene, *mix_scene.get(1), "", &record, &error),
     "plan binds the diffuse+microfacet mixture: " + error);
  ok(record->closure_type_mask ==
         (osl_closure_type_bit(kOslClosureDiffuse) |
          osl_closure_type_bit(kOslClosureMicrofacet)),
     "diffuse+microfacet plan reflects both types");
  ok(record->closure_flag_mask == 0,
     "diffuse+microfacet plan reflects no flags");

  // A zero-weight half falls back to the exact fixed single-lobe path. This
  // pins the mixture detector: it must not route a one-lobe packet through the
  // new estimator.
  const char* zero_metal =
      "OpenShadingLanguage 1.00\nshader cmzm\noparam closure color Ci 0\n"
      "global normal N\nconst string $cd \"diffuse\"\n"
      "const string $cm \"microfacet\"\nconst string $cggx \"ggx\"\n"
      "const color $dcol 0.5 0.6 0.7\nconst float $a 0.25\n"
      "const float $e 1.5\nconst int $r 0\nconst float $z 0\n"
      "temp closure color $d\ntemp closure color $m\ntemp closure color $s\n"
      "code ___main___\n\tclosure $d $cd N\n\tmul $d $d $dcol\n"
      "\tclosure $m $cm $cggx N $a $e $r\n\tmul $m $m $z\n"
      "\tadd $s $d $m\n\tassign Ci $s\n\tend\n";
  const char* zero_diffuse =
      "OpenShadingLanguage 1.00\nshader cmzd\noparam closure color Ci 0\n"
      "global normal N\nconst string $cd \"diffuse\"\n"
      "const string $cm \"microfacet\"\nconst string $cggx \"ggx\"\n"
      "const color $dcol 0.5 0.6 0.7\nconst float $a 0.25\n"
      "const float $e 1.5\nconst int $r 0\nconst float $z 0\n"
      "temp closure color $d\ntemp closure color $m\ntemp closure color $s\n"
      "code ___main___\n\tclosure $d $cd N\n\tmul $d $d $dcol\n"
      "\tclosure $m $cm $cggx N $a $e $r\n\tmul $d $d $z\n"
      "\tadd $s $d $m\n\tassign Ci $s\n\tend\n";

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";

  auto render_parity = [&](int closure_kind, const char* inline_oso,
                           int fixed_kind, const char* what) {
    Scene closure_scene =
        make_scene(closure_kind, inline_oso, sun_intensity, sky_std, 40.0);
    Scene fixed_scene =
        make_scene(fixed_kind, nullptr, sun_intensity, sky_std, 40.0);
    std::vector<float> closure_image;
    std::vector<float> fixed_image;
    RenderStats closure_stats;
    RenderStats fixed_stats;
    error.clear();
    const bool closure_rendered = gpu_render(closure_scene, opts,
                                             &closure_image, &closure_stats,
                                             &error);
    if (!closure_rendered &&
        error.find("no Metal device") != std::string::npos) {
      note("no Metal device; diffuse+microfacet reduction skipped");
      return false;
    }
    ok(closure_rendered, std::string(what) + " render: " + error);
    error.clear();
    ok(gpu_render(fixed_scene, opts, &fixed_image, &fixed_stats, &error),
       std::string(what) + " fixed control render: " + error);
    ok(closure_image.size() == fixed_image.size(),
       std::string(what) + " and the control share the extent");
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k < closure_image.size(); ++k) {
      const float delta = std::fabs(closure_image[k] - fixed_image[k]);
      max_delta = std::max(max_delta, delta);
      if (closure_image[k] != fixed_image[k]) ++mismatches;
    }
    ok(mismatches == 0,
       std::string(what) +
           " matches the fixed single-lobe path bit-for-bit (max delta " +
           std::to_string(max_delta) + ")");
    return true;
  };

  if (!render_parity(1, zero_metal, 2, "zero-weight microfacet")) return;
  if (!render_parity(1, zero_diffuse, 3, "zero-weight diffuse")) return;

  // Sun-only NEE: every pixel is the summed analytic BRDF times the sun. The
  // 0.1-degree FOV keeps the view direction effectively normal while still
  // exercising the real camera path.
  {
    Scene scene = make_scene(0, nullptr, sun_intensity, sky_black, 0.1);
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; diffuse+microfacet NEE skipped");
      return;
    }
    ok(rendered, "diffuse+microfacet sun-only render: " + error);
    const std::array<double, 3> expected = mix_brdf_ndl(light);
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) {
        const double want = expected[size_t(c)] * sun_intensity;
        const float delta =
            std::fabs(image[k + size_t(c)] - float(want));
        max_delta = std::max(max_delta, delta);
        if (delta > 1e-2f * std::max(1.0f, float(want))) ++mismatches;
      }
    }
    ok(mismatches == 0,
       "diffuse+microfacet NEE equals the summed analytic BRDF (max delta " +
           std::to_string(max_delta) + ")");
  }

  // Constant sky, no sun: the frame mean is the quadrature of the summed BRDF
  // over the hemisphere. NEE and the BSDF sample are combined with MIS, so
  // this checks the per-lane selection, the GGX density and the MIS weights.
  {
    Scene scene = make_scene(0, nullptr, 0.0, sky_env, 0.1);
    RenderOptions sky_opts = opts;
    sky_opts.spp = 512;
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, sky_opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; diffuse+microfacet sky gate skipped");
      return;
    }
    ok(rendered, "diffuse+microfacet sky-only render: " + error);

    double integral[3] = {0.0, 0.0, 0.0};
    const int theta_steps = 1024;
    const int phi_steps = 2048;
    const double dtheta = (pi * 0.5) / double(theta_steps);
    const double dphi = (2.0 * pi) / double(phi_steps);
    for (int it = 0; it < theta_steps; ++it) {
      const double theta = (double(it) + 0.5) * dtheta;
      const double sin_t = std::sin(theta);
      const double cos_t = std::cos(theta);
      for (int ip = 0; ip < phi_steps; ++ip) {
        const double phi = (double(ip) + 0.5) * dphi;
        const double l[3] = {sin_t * std::cos(phi), cos_t,
                             sin_t * std::sin(phi)};
        const std::array<double, 3> f = mix_brdf_ndl(l);
        const double dw = sin_t * dtheta * dphi;
        for (int c = 0; c < 3; ++c) integral[c] += f[size_t(c)] * dw;
      }
    }

    double sum[3] = {0.0, 0.0, 0.0};
    size_t pixels = 0;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) sum[c] += image[k + size_t(c)];
      ++pixels;
    }
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (int c = 0; c < 3; ++c) {
      const double want = sky_env[c] * integral[c];
      const double got = sum[c] / double(pixels);
      const double delta = std::fabs(got - want);
      max_delta = std::max(max_delta, float(delta));
      if (delta > 5e-3 * std::max(1.0, std::fabs(want))) ++mismatches;
    }
    ok(mismatches == 0,
       "diffuse+microfacet sky mean equals the BRDF quadrature (max delta " +
           std::to_string(max_delta) + ")");
  }
}

// B2b11: thin-wall transmission mixed with a diffuse lobe is one
// discrete/continuous pick-one estimator. The straight-through branch keeps
// the tinted sky, the finite branch keeps the diffuse reflection, and the
// NEE/MIS pdf is the continuous density scaled by the continuous selection
// probability.
void check_thin_wall_diffuse_mixture() {
  const double pi = 3.14159265358979323846;
  const double diffuse[3] = {0.5, 0.6, 0.7};
  const double tint[3] = {0.2, 0.25, 0.3};
  const double sun_intensity = 3.0;
  const double sun_raw[3] = {0.35, -1.0, -0.4};
  const double sun_len = std::sqrt(sun_raw[0] * sun_raw[0] +
                                   sun_raw[1] * sun_raw[1] +
                                   sun_raw[2] * sun_raw[2]);
  const double light[3] = {-sun_raw[0] / sun_len, -sun_raw[1] / sun_len,
                           -sun_raw[2] / sun_len};
  const double n[3] = {0.0, 1.0, 0.0};

  auto diffuse_brdf_ndl = [&](const double l[3]) -> std::array<double, 3> {
    const double ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
    if (ndl <= 0.0) return {0.0, 0.0, 0.0};
    return {diffuse[0] * (ndl / pi), diffuse[1] * (ndl / pi),
            diffuse[2] * (ndl / pi)};
  };

  const char* thin_diffuse =
      "OpenShadingLanguage 1.00\n"
      "shader thin_diffuse\n"
      "oparam closure color Ci 0\n"
      "global normal N\n"
      "const string $cd \"diffuse\"\n"
      "const string $ct \"transparent\"\n"
      "const color $dcol 0.5 0.6 0.7\n"
      "const color $tcol 0.2 0.25 0.3\n"
      "temp closure color $d\n"
      "temp closure color $t\n"
      "code ___main___\n"
      "\tclosure $d $cd N\n"
      "\tmul $d $d $dcol\n"
      "\tclosure $t $ct\n"
      "\tmul $t $t $tcol\n"
      "\tadd Ci $d $t\n"
      "\tend\n";

  auto make_scene = [&](const char* inline_oso, double sun_int,
                        const double sky[3], double fov) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "thin+diffuse closure shader");
    shader.channel("role") = str("closure");
    shader.channel("sourceInline") = str(inline_oso);
    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Diffuse");
    material.channel("albedo") = color({0.0, 0.0, 0.0});
    material.channel("roughness") = flt(0.5);
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "thin+diffuse plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 0.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    camera.channel("fov") = flt(fov);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({sun_raw[0], sun_raw[1], sun_raw[2]});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(sun_int);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  const double sky_black[3] = {0.0, 0.0, 0.0};
  const double sky_env[3] = {0.2, 0.4, 0.8};

  Scene plan_scene = make_scene(thin_diffuse, 0.0, sky_black, 0.1);
  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(plan_scene, *plan_scene.get(1), "", &record, &error),
     "plan binds the thin-wall+diffuse mixture: " + error);
  ok(record->closure_type_mask ==
         (osl_closure_type_bit(kOslClosureDiffuse) |
          osl_closure_type_bit(kOslClosureTransmission)),
     "thin-wall+diffuse plan reflects both types");
  ok(record->closure_flag_mask == kOslClosureThinWall,
     "thin-wall+diffuse plan reflects the thin-wall flag");

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";

  // Sun-only NEE: the thin-wall branch does not see the sun (matching the
  // standalone thin-wall path), so the frame is the diffuse analytic BRDF.
  {
    Scene scene = make_scene(thin_diffuse, sun_intensity, sky_black, 0.1);
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; thin-wall+diffuse NEE skipped");
      return;
    }
    ok(rendered, "thin-wall+diffuse sun-only render: " + error);
    const std::array<double, 3> expected = diffuse_brdf_ndl(light);
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) {
        const double want = expected[size_t(c)] * sun_intensity;
        const float delta = std::fabs(image[k + size_t(c)] - float(want));
        max_delta = std::max(max_delta, delta);
        if (delta > 1e-2f * std::max(1.0f, float(want))) ++mismatches;
      }
    }
    ok(mismatches == 0,
       "thin-wall+diffuse NEE equals the diffuse analytic BRDF (max delta " +
           std::to_string(max_delta) + ")");
  }

  // Constant sky, no sun: the mean is the diffuse hemisphere quadrature plus
  // the straight-through tint times the sky. The pick-one split must conserve
  // both branches.
  {
    Scene scene = make_scene(thin_diffuse, 0.0, sky_env, 0.1);
    RenderOptions sky_opts = opts;
    sky_opts.spp = 8192;
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, sky_opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; thin-wall+diffuse sky gate skipped");
      return;
    }
    ok(rendered, "thin-wall+diffuse sky-only render: " + error);

    double integral[3] = {0.0, 0.0, 0.0};
    const int theta_steps = 1024;
    const int phi_steps = 2048;
    const double dtheta = (pi * 0.5) / double(theta_steps);
    const double dphi = (2.0 * pi) / double(phi_steps);
    for (int it = 0; it < theta_steps; ++it) {
      const double theta = (double(it) + 0.5) * dtheta;
      const double sin_t = std::sin(theta);
      const double cos_t = std::cos(theta);
      for (int ip = 0; ip < phi_steps; ++ip) {
        const double phi = (double(ip) + 0.5) * dphi;
        const double l[3] = {sin_t * std::cos(phi), cos_t,
                             sin_t * std::sin(phi)};
        const std::array<double, 3> f = diffuse_brdf_ndl(l);
        const double dw = sin_t * dtheta * dphi;
        for (int c = 0; c < 3; ++c) integral[c] += f[size_t(c)] * dw;
      }
    }

    double sum[3] = {0.0, 0.0, 0.0};
    size_t pixels = 0;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) sum[c] += image[k + size_t(c)];
      ++pixels;
    }
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (int c = 0; c < 3; ++c) {
      const double want = sky_env[c] * (integral[c] + tint[c]);
      const double got = sum[c] / double(pixels);
      const double delta = std::fabs(got - want);
      max_delta = std::max(max_delta, float(delta));
      if (delta > 1e-2 * std::max(1.0, std::fabs(want))) ++mismatches;
    }
    ok(mismatches == 0,
       "thin-wall+diffuse sky mean equals the diffuse quadrature plus the "
       "transmitted sky (max delta " + std::to_string(max_delta) + ")");
  }

  // Sheen alone has no sampling density, so thin-wall + sheen-only is still a
  // named refusal rather than a silently dropped lobe.
  {
    const char* thin_sheen =
        "OpenShadingLanguage 1.00\n"
        "shader thin_sheen\n"
        "oparam closure color Ci 0\n"
        "global normal N\n"
        "const string $cs \"sheen_bsdf\"\n"
        "const string $ct \"transparent\"\n"
        "const color $scol 0.3 0.3 0.3\n"
        "const float $srough 0.5\n"
        "temp closure color $s\n"
        "temp closure color $t\n"
        "code ___main___\n"
        "\tclosure $s $cs N $scol $srough\n"
        "\tclosure $t $ct\n"
        "\tadd Ci $s $t\n"
        "\tend\n";
    Scene scene = make_scene(thin_sheen, 0.0, sky_env, 0.1);
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; thin-wall+sheen refusal skipped");
      return;
    }
    ok(!rendered, "thin-wall+sheen-only is refused");
    ok(error.find("mixed sampled lobes") != std::string::npos,
       "the thin-wall+sheen refusal names the unsampled mixture (got " +
           error + ")");
  }
}

// B2b12: a delta reflection/refraction mixed with a finite lobe is one
// discrete/continuous pick-one estimator. The delta branch keeps its Fresnel
// weight divided by the delta selection probability; the finite branch keeps
// the continuous BRDF divided by `cont_scale * pdf`.
void check_delta_diffuse_mixture() {
  const double pi = 3.14159265358979323846;
  const double diffuse[3] = {0.5, 0.6, 0.7};
  const double sun_intensity = 3.0;
  const double sun_raw[3] = {0.35, -1.0, -0.4};
  const double sun_len = std::sqrt(sun_raw[0] * sun_raw[0] +
                                   sun_raw[1] * sun_raw[1] +
                                   sun_raw[2] * sun_raw[2]);
  const double light[3] = {-sun_raw[0] / sun_len, -sun_raw[1] / sun_len,
                           -sun_raw[2] / sun_len};
  const double n[3] = {0.0, 1.0, 0.0};

  auto diffuse_brdf_ndl = [&](const double l[3]) -> std::array<double, 3> {
    const double ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
    if (ndl <= 0.0) return {0.0, 0.0, 0.0};
    return {diffuse[0] * (ndl / pi), diffuse[1] * (ndl / pi),
            diffuse[2] * (ndl / pi)};
  };

  const char* reflect_diffuse =
      "OpenShadingLanguage 1.00\n"
      "shader reflect_diffuse\n"
      "oparam closure color Ci 0\n"
      "global normal N\n"
      "const string $cd \"diffuse\"\n"
      "const string $cr \"reflection\"\n"
      "const color $dcol 0.5 0.6 0.7\n"
      "const float $eta 2.0\n"
      "temp closure color $d\n"
      "temp closure color $r\n"
      "code ___main___\n"
      "\tclosure $d $cd N\n"
      "\tmul $d $d $dcol\n"
      "\tclosure $r $cr N $eta\n"
      "\tadd Ci $d $r\n"
      "\tend\n";

  const char* refract_diffuse =
      "OpenShadingLanguage 1.00\n"
      "shader refract_diffuse\n"
      "oparam closure color Ci 0\n"
      "global normal N\n"
      "const string $cd \"diffuse\"\n"
      "const string $ct \"refraction\"\n"
      "const color $dcol 0.5 0.6 0.7\n"
      "const float $eta 1.5\n"
      "temp closure color $d\n"
      "temp closure color $r\n"
      "code ___main___\n"
      "\tclosure $d $cd N\n"
      "\tmul $d $d $dcol\n"
      "\tclosure $r $ct N $eta\n"
      "\tadd Ci $d $r\n"
      "\tend\n";

  auto make_scene = [&](const char* inline_oso, double sun_int,
                        const double sky[3], double fov) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "delta+diffuse closure shader");
    shader.channel("role") = str("closure");
    shader.channel("sourceInline") = str(inline_oso);
    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Diffuse");
    material.channel("albedo") = color({0.0, 0.0, 0.0});
    material.channel("roughness") = flt(0.5);
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "delta+diffuse plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 0.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    camera.channel("fov") = flt(fov);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({sun_raw[0], sun_raw[1], sun_raw[2]});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(sun_int);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  const double sky_black[3] = {0.0, 0.0, 0.0};
  const double sky_env[3] = {0.2, 0.4, 0.8};

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";

  // Constant-sky diffuse quadrature, reused by both sky gates.
  double integral[3] = {0.0, 0.0, 0.0};
  {
    const int theta_steps = 1024;
    const int phi_steps = 2048;
    const double dtheta = (pi * 0.5) / double(theta_steps);
    const double dphi = (2.0 * pi) / double(phi_steps);
    for (int it = 0; it < theta_steps; ++it) {
      const double theta = (double(it) + 0.5) * dtheta;
      const double sin_t = std::sin(theta);
      const double cos_t = std::cos(theta);
      for (int ip = 0; ip < phi_steps; ++ip) {
        const double phi = (double(ip) + 0.5) * dphi;
        const double l[3] = {sin_t * std::cos(phi), cos_t,
                             sin_t * std::sin(phi)};
        const std::array<double, 3> f = diffuse_brdf_ndl(l);
        const double dw = sin_t * dtheta * dphi;
        for (int c = 0; c < 3; ++c) integral[c] += f[size_t(c)] * dw;
      }
    }
  }

  auto check_case = [&](const char* oso, const char* what, float eta,
                        bool refract) {
    Scene plan_scene = make_scene(oso, 0.0, sky_black, 0.1);
    std::shared_ptr<const PlanOslProgram> record;
    std::string error;
    ok(build_osl_program(plan_scene, *plan_scene.get(1), "", &record, &error),
       std::string("plan binds the ") + what + ": " + error);
    const uint32_t delta_type =
        refract ? osl_closure_type_bit(kOslClosureTransmission)
                : osl_closure_type_bit(kOslClosureMicrofacet);
    ok(record->closure_type_mask ==
           (osl_closure_type_bit(kOslClosureDiffuse) | delta_type),
       std::string(what) + " plan reflects both types");
    ok(record->closure_flag_mask == kOslClosureDelta,
       std::string(what) + " plan reflects the delta flag");

    // Sun-only NEE: the delta branch does not see the directional sun, so the
    // frame is the diffuse analytic BRDF.
    {
      Scene scene = make_scene(oso, sun_intensity, sky_black, 0.1);
      std::vector<float> image;
      RenderStats stats;
      error.clear();
      const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
      if (!rendered && error.find("no Metal device") != std::string::npos) {
        note("no Metal device; delta+diffuse NEE skipped");
        return false;
      }
      ok(rendered, std::string(what) + " sun-only render: " + error);
      const std::array<double, 3> expected = diffuse_brdf_ndl(light);
      size_t mismatches = 0;
      float max_delta = 0.0f;
      for (size_t k = 0; k + 2 < image.size(); k += 3) {
        for (int c = 0; c < 3; ++c) {
          const double want = expected[size_t(c)] * sun_intensity;
          const float delta = std::fabs(image[k + size_t(c)] - float(want));
          max_delta = std::max(max_delta, delta);
          if (delta > 1e-2f * std::max(1.0f, float(want))) ++mismatches;
        }
      }
      ok(mismatches == 0,
         std::string(what) +
             " NEE equals the diffuse analytic BRDF (max delta " +
             std::to_string(max_delta) + ")");
    }

    // Constant sky: diffuse quadrature plus the delta branch's normal-
    // incidence Fresnel weight times the sky. `eta` is the closure ior.
    {
      Scene scene = make_scene(oso, 0.0, sky_env, 0.1);
      RenderOptions sky_opts = opts;
      sky_opts.spp = 8192;
      std::vector<float> image;
      RenderStats stats;
      error.clear();
      const bool rendered = gpu_render(scene, sky_opts, &image, &stats, &error);
      if (!rendered && error.find("no Metal device") != std::string::npos) {
        note("no Metal device; delta+diffuse sky gate skipped");
        return false;
      }
      ok(rendered, std::string(what) + " sky-only render: " + error);

      const double r = (double(eta) - 1.0) / (double(eta) + 1.0);
      const double f0 = r * r;
      const double weight = refract ? (1.0 - f0) : f0;
      double sum[3] = {0.0, 0.0, 0.0};
      size_t pixels = 0;
      for (size_t k = 0; k + 2 < image.size(); k += 3) {
        for (int c = 0; c < 3; ++c) sum[c] += image[k + size_t(c)];
        ++pixels;
      }
      size_t mismatches = 0;
      float max_delta = 0.0f;
      for (int c = 0; c < 3; ++c) {
        const double want = sky_env[c] * (integral[c] + weight);
        const double got = sum[c] / double(pixels);
        const double delta = std::fabs(got - want);
        max_delta = std::max(max_delta, float(delta));
        if (delta > 1e-2 * std::max(1.0, std::fabs(want))) ++mismatches;
      }
      ok(mismatches == 0,
         std::string(what) +
             " sky mean equals the diffuse quadrature plus the delta weight "
             "(max delta " + std::to_string(max_delta) + ")");
    }
    return true;
  };

  if (!check_case(reflect_diffuse, "delta reflection+diffuse", 2.0f, false))
    return;
  if (!check_case(refract_diffuse, "delta refraction+diffuse", 1.5f, true))
    return;
}

// B2b18: thin-wall transmission and a delta reflection/refraction coexist in
// one closure packet. Both are discrete events, so the non-continuous
// probability is split between them and one pick selects continuous,
// thin-wall or delta. The gate pins the plan record, sun-only NEE (only the
// continuous diffuse lobe sees the sun), the constant-sky quadrature (all
// three branches), and a pure thin+delta packet with no continuous lobe.
void check_thin_wall_delta_mixture() {
  const double pi = 3.14159265358979323846;
  const double diffuse[3] = {0.5, 0.6, 0.7};
  const double tint[3] = {0.2, 0.25, 0.3};
  const double sun_intensity = 3.0;
  const double sun_raw[3] = {0.35, -1.0, -0.4};
  const double sun_len = std::sqrt(sun_raw[0] * sun_raw[0] +
                                   sun_raw[1] * sun_raw[1] +
                                   sun_raw[2] * sun_raw[2]);
  const double light[3] = {-sun_raw[0] / sun_len, -sun_raw[1] / sun_len,
                           -sun_raw[2] / sun_len};
  const double n[3] = {0.0, 1.0, 0.0};

  auto diffuse_brdf_ndl = [&](const double l[3]) -> std::array<double, 3> {
    const double ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
    if (ndl <= 0.0) return {0.0, 0.0, 0.0};
    return {diffuse[0] * (ndl / pi), diffuse[1] * (ndl / pi),
            diffuse[2] * (ndl / pi)};
  };

  const char* thin_reflect_diffuse =
      "OpenShadingLanguage 1.00\n"
      "shader thin_reflect_diffuse\n"
      "oparam closure color Ci 0\n"
      "global normal N\n"
      "const string $cd \"diffuse\"\n"
      "const string $ct \"transparent\"\n"
      "const string $cr \"reflection\"\n"
      "const color $dcol 0.5 0.6 0.7\n"
      "const color $tcol 0.2 0.25 0.3\n"
      "const float $eta 2.0\n"
      "temp closure color $d\n"
      "temp closure color $t\n"
      "temp closure color $r\n"
      "temp closure color $sum\n"
      "code ___main___\n"
      "\tclosure $d $cd N\n"
      "\tmul $d $d $dcol\n"
      "\tclosure $t $ct\n"
      "\tmul $t $t $tcol\n"
      "\tclosure $r $cr N $eta\n"
      "\tadd $sum $d $t\n"
      "\tadd $sum $sum $r\n"
      "\tassign Ci $sum\n"
      "\tend\n";

  const char* thin_refract_diffuse =
      "OpenShadingLanguage 1.00\n"
      "shader thin_refract_diffuse\n"
      "oparam closure color Ci 0\n"
      "global normal N\n"
      "const string $cd \"diffuse\"\n"
      "const string $ct \"transparent\"\n"
      "const string $cr \"refraction\"\n"
      "const color $dcol 0.5 0.6 0.7\n"
      "const color $tcol 0.2 0.25 0.3\n"
      "const float $eta 1.5\n"
      "temp closure color $d\n"
      "temp closure color $t\n"
      "temp closure color $r\n"
      "temp closure color $sum\n"
      "code ___main___\n"
      "\tclosure $d $cd N\n"
      "\tmul $d $d $dcol\n"
      "\tclosure $t $ct\n"
      "\tmul $t $t $tcol\n"
      "\tclosure $r $cr N $eta\n"
      "\tadd $sum $d $t\n"
      "\tadd $sum $sum $r\n"
      "\tassign Ci $sum\n"
      "\tend\n";

  // No continuous lobe: the pure discrete pick between thin-wall and delta.
  const char* thin_reflect =
      "OpenShadingLanguage 1.00\n"
      "shader thin_reflect\n"
      "oparam closure color Ci 0\n"
      "global normal N\n"
      "const string $ct \"transparent\"\n"
      "const string $cr \"reflection\"\n"
      "const color $tcol 0.2 0.25 0.3\n"
      "const float $eta 2.0\n"
      "temp closure color $t\n"
      "temp closure color $r\n"
      "temp closure color $sum\n"
      "code ___main___\n"
      "\tclosure $t $ct\n"
      "\tmul $t $t $tcol\n"
      "\tclosure $r $cr N $eta\n"
      "\tadd $sum $t $r\n"
      "\tassign Ci $sum\n"
      "\tend\n";

  auto make_scene = [&](const char* inline_oso, double sun_int,
                        const double sky[3]) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "thin+delta closure shader");
    shader.channel("role") = str("closure");
    shader.channel("sourceInline") = str(inline_oso);
    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Diffuse");
    material.channel("albedo") = color({0.0, 0.0, 0.0});
    material.channel("roughness") = flt(0.5);
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "thin+delta plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 0.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    camera.channel("fov") = flt(0.1);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({sun_raw[0], sun_raw[1], sun_raw[2]});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(sun_int);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  const double sky_black[3] = {0.0, 0.0, 0.0};
  const double sky_env[3] = {0.2, 0.4, 0.8};

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";

  // Constant-sky diffuse quadrature, reused by the sky gates.
  double integral[3] = {0.0, 0.0, 0.0};
  {
    const int theta_steps = 1024;
    const int phi_steps = 2048;
    const double dtheta = (pi * 0.5) / double(theta_steps);
    const double dphi = (2.0 * pi) / double(phi_steps);
    for (int it = 0; it < theta_steps; ++it) {
      const double theta = (double(it) + 0.5) * dtheta;
      const double sin_t = std::sin(theta);
      const double cos_t = std::cos(theta);
      for (int ip = 0; ip < phi_steps; ++ip) {
        const double phi = (double(ip) + 0.5) * dphi;
        const double l[3] = {sin_t * std::cos(phi), cos_t,
                             sin_t * std::sin(phi)};
        const std::array<double, 3> f = diffuse_brdf_ndl(l);
        const double dw = sin_t * dtheta * dphi;
        for (int c = 0; c < 3; ++c) integral[c] += f[size_t(c)] * dw;
      }
    }
  }

  auto check_case = [&](const char* oso, const char* what, float eta,
                        bool refract, bool has_diffuse,
                        uint32_t want_types) -> bool {
    Scene plan_scene = make_scene(oso, 0.0, sky_black);
    std::shared_ptr<const PlanOslProgram> record;
    std::string error;
    ok(build_osl_program(plan_scene, *plan_scene.get(1), "", &record, &error),
       std::string("plan binds the ") + what + ": " + error);
    ok(record->closure_type_mask == want_types,
       std::string(what) + " plan reflects the lobe types");
    ok(record->closure_flag_mask ==
           (kOslClosureThinWall | kOslClosureDelta),
       std::string(what) + " plan reflects thin-wall+delta");
    ok(!osl_closure_thin_wall_only(record->closure_type_mask,
                                   record->closure_flag_mask),
       std::string(what) + " is not shadow-transparent");

    // Sun-only NEE: only the continuous diffuse lobe sees the directional
    // sun; the thin-wall pass-through and the delta branch do not.
    {
      Scene scene = make_scene(oso, sun_intensity, sky_black);
      std::vector<float> image;
      RenderStats stats;
      error.clear();
      const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
      if (!rendered && error.find("no Metal device") != std::string::npos) {
        note("no Metal device; thin-wall+delta NEE skipped");
        return false;
      }
      ok(rendered, std::string(what) + " sun-only render: " + error);
      const std::array<double, 3> expected =
          has_diffuse ? diffuse_brdf_ndl(light)
                      : std::array<double, 3>{0.0, 0.0, 0.0};
      size_t mismatches = 0;
      float max_delta = 0.0f;
      for (size_t k = 0; k + 2 < image.size(); k += 3) {
        for (int c = 0; c < 3; ++c) {
          const double want = expected[size_t(c)] * sun_intensity;
          const float delta = std::fabs(image[k + size_t(c)] - float(want));
          max_delta = std::max(max_delta, delta);
          if (delta > 1e-2f * std::max(1.0f, float(want))) ++mismatches;
        }
      }
      ok(mismatches == 0,
         std::string(what) +
             " NEE equals the continuous diffuse BRDF (max delta " +
             std::to_string(max_delta) + ")");
    }

    // Constant sky: the sum of the three branches, so the pick-one split must
    // conserve the diffuse quadrature, the thin-wall tint and the delta
    // Fresnel weight.
    {
      Scene scene = make_scene(oso, 0.0, sky_env);
      RenderOptions sky_opts = opts;
      sky_opts.spp = 8192;
      std::vector<float> image;
      RenderStats stats;
      error.clear();
      const bool rendered = gpu_render(scene, sky_opts, &image, &stats, &error);
      if (!rendered && error.find("no Metal device") != std::string::npos) {
        note("no Metal device; thin-wall+delta sky gate skipped");
        return false;
      }
      ok(rendered, std::string(what) + " sky-only render: " + error);

      const double r = (double(eta) - 1.0) / (double(eta) + 1.0);
      const double f0 = r * r;
      const double delta_weight = refract ? (1.0 - f0) : f0;
      double sum[3] = {0.0, 0.0, 0.0};
      size_t pixels = 0;
      for (size_t k = 0; k + 2 < image.size(); k += 3) {
        for (int c = 0; c < 3; ++c) sum[c] += image[k + size_t(c)];
        ++pixels;
      }
      size_t mismatches = 0;
      float max_delta = 0.0f;
      for (int c = 0; c < 3; ++c) {
        const double want =
            sky_env[c] * ((has_diffuse ? integral[c] : 0.0) + tint[c] +
                          delta_weight);
        const double got = sum[c] / double(pixels);
        const double delta = std::fabs(got - want);
        max_delta = std::max(max_delta, float(delta));
        if (delta > 1e-2 * std::max(1.0, std::fabs(want))) ++mismatches;
      }
      ok(mismatches == 0,
         std::string(what) +
             " sky mean equals diffuse + thin-wall + delta (max delta " +
             std::to_string(max_delta) + ")");
    }
    return true;
  };

  const uint32_t thin_bit =
      osl_closure_type_bit(kOslClosureTransmission);
  const uint32_t diffuse_bit = osl_closure_type_bit(kOslClosureDiffuse);
  const uint32_t micro_bit = osl_closure_type_bit(kOslClosureMicrofacet);

  if (!check_case(thin_reflect_diffuse,
                  "thin-wall+delta reflection+diffuse", 2.0f, false, true,
                  diffuse_bit | thin_bit | micro_bit))
    return;
  if (!check_case(thin_refract_diffuse,
                  "thin-wall+delta refraction+diffuse", 1.5f, true, true,
                  diffuse_bit | thin_bit))
    return;
  if (!check_case(thin_reflect, "thin-wall+delta reflection", 2.0f, false,
                  false, thin_bit | micro_bit))
    return;
}

// B2b3: `reflection(N, eta)` is a delta mirror. A mirror plane under a
// two-sided sky reflects the sky hemisphere, so every pixel must be the sky
// colour times the Schlick Fresnel weight at the incident angle. Using a
// different sky and ground colour proves the ray was reflected rather than
// passed through, and the Fresnel weight proves the lobe is a mirror rather
// than a diffuse albedo.
void check_delta_reflection() {
  const float eta = 1.5f;
  const float fresnel = (eta - 1.0f) / (eta + 1.0f);
  const float f0 = fresnel * fresnel;
  const float sky[3] = {0.2f, 0.4f, 0.8f};
  const float ground[3] = {0.8f, 0.2f, 0.1f};

  auto make_scene = [&](const char* inline_oso) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "reflection closure shader");
    shader.channel("role") = str("closure");
    if (inline_oso)
      shader.channel("sourceInline") = str(inline_oso);
    else
      shader.channel("source") =
          str("tests/osl/fixtures/closure_transport_reflection.oso");

    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Diffuse");
    material.channel("albedo") = color({0.1, 0.1, 0.1});
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "mirror plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 0.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    camera.channel("fov") = flt(10.0);
    camera.channel("fStop") = flt(0.0);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") =
        color({ground[0], ground[1], ground[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  Scene scene = make_scene(nullptr);
  std::shared_ptr<const PlanOslProgram> record;
  std::string error;
  ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
     "plan binds the reflection closure: " + error);
  ok(record->closure_type_mask ==
         osl_closure_type_bit(kOslClosureMicrofacet),
     "reflection plan reflects the microfacet type");
  ok(record->closure_flag_mask == kOslClosureDelta,
     "reflection plan reflects the delta flag");

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";
  std::vector<float> image;
  RenderStats stats;
  error.clear();
  const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
  if (!rendered && error.find("no Metal device") != std::string::npos) {
    note("no Metal device; delta reflection render skipped");
    return;
  }
  ok(rendered, "delta reflection render: " + error);
  ok(!image.empty(), "delta reflection produced pixels");

  // At normal incidence Schlick is exactly f0. A mirror reflects the sky
  // hemisphere; a pass-through would show the ground colour and a diffuse
  // lobe would show the sky at the material albedo.
  size_t mismatches = 0;
  float max_delta = 0.0f;
  for (size_t k = 0; k + 2 < image.size(); k += 3) {
    for (int c = 0; c < 3; ++c) {
      const float expected = sky[c] * f0;
      const float delta = std::fabs(image[k + size_t(c)] - expected);
      max_delta = std::max(max_delta, delta);
      if (delta > 2e-4f) ++mismatches;
    }
  }
  ok(mismatches == 0,
     "delta reflection is sky*Fresnel at normal incidence (max delta " +
         std::to_string(max_delta) + ")");

  // A second reflection lobe is additive with the first and must stay a
  // mirror, not become a sampled mixture.
  const char* double_oso =
      "OpenShadingLanguage 1.00\nshader cdr\noparam closure color Ci 0\n"
      "global normal N\nconst string $cr \"reflection\"\n"
      "const float $e 1.5\ntemp closure color $a\ntemp closure color $b\n"
      "temp closure color $s\n"
      "code ___main___\n\tclosure $a $cr N $e\n\tclosure $b $cr N $e\n"
      "\tadd $s $a $b\n\tassign Ci $s\n\tend\n";
  {
    Scene doubled = make_scene(double_oso);
    std::vector<float> image2;
    RenderStats stats2;
    error.clear();
    const bool rendered2 =
        gpu_render(doubled, opts, &image2, &stats2, &error);
    if (!rendered2 && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; additive delta reflection skipped");
      return;
    }
    ok(rendered2, "additive delta reflection render: " + error);
    size_t double_mismatches = 0;
    for (size_t k = 0; k + 2 < image2.size(); k += 3) {
      for (int c = 0; c < 3; ++c) {
        const float expected = sky[c] * f0 * 2.0f;
        if (std::fabs(image2[k + size_t(c)] - expected) > 4e-4f)
          ++double_mismatches;
      }
    }
    ok(double_mismatches == 0,
       "two additive delta reflections sum the Fresnel weight");
  }

  // OSL defines `reflection(N)` as `reflection(N, 0)`, the ignore-fresnel
  // mirror: a perfect reflector that returns the sky unchanged.
  const char* no_eta_oso =
      "OpenShadingLanguage 1.00\nshader cdr0\noparam closure color Ci 0\n"
      "global normal N\nconst string $cr \"reflection\"\n"
      "temp closure color $r\n"
      "code ___main___\n\tclosure $r $cr N\n\tassign Ci $r\n\tend\n";
  {
    Scene perfect = make_scene(no_eta_oso);
    std::vector<float> image0;
    RenderStats stats0;
    error.clear();
    const bool rendered0 =
        gpu_render(perfect, opts, &image0, &stats0, &error);
    if (!rendered0 && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; no-eta delta reflection skipped");
      return;
    }
    ok(rendered0, "no-eta delta reflection render: " + error);
    // The scene differs from the eta=1.5 render only in the Fresnel weight, so
    // the perfect mirror must equal that image divided by f0. Comparing the
    // two renders cancels any sky gradient rather than assuming a flat colour.
    size_t perfect_mismatches = 0;
    float perfect_max = 0.0f;
    for (size_t k = 0; k + 2 < image0.size(); k += 3) {
      for (int c = 0; c < 3; ++c) {
        const float expected = image[k + size_t(c)] / f0;
        const float delta = std::fabs(image0[k + size_t(c)] - expected);
        perfect_max = std::max(perfect_max, delta);
        if (delta > 2e-4f) ++perfect_mismatches;
      }
    }
    ok(perfect_mismatches == 0,
       "reflection(N) is the ignore-fresnel perfect mirror (max delta " +
           std::to_string(perfect_max) + ")");
  }

}


// B2b4: `refraction(N, eta)` is a delta transmission, the Fresnel transmission
// half of the dielectric interface. A standalone refraction on a plane sends
// every ray into the lower hemisphere with weight 1 - F, so the render must be
// the ground environment times that weight. A `reflection` + `refraction` pair
// with one ior is the full interface: it samples reflect with probability F and
// refract with 1 - F, so the frame mean is F*sky + (1-F)*ground. Mixed iors are
// a named refusal.
void check_delta_refraction() {
  const float eta = 1.5f;
  const float fresnel = (eta - 1.0f) / (eta + 1.0f);
  const float f0 = fresnel * fresnel;
  const float ft = 1.0f - f0;
  const float sky[3] = {0.2f, 0.4f, 0.8f};
  const float ground[3] = {0.8f, 0.2f, 0.1f};

  auto make_scene = [&](const char* fixture, const char* inline_oso) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "refraction closure shader");
    shader.channel("role") = str("closure");
    if (inline_oso)
      shader.channel("sourceInline") = str(inline_oso);
    else
      shader.channel("source") = str(fixture);

    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Diffuse");
    material.channel("albedo") = color({0.1, 0.1, 0.1});
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "refraction plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 0.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    camera.channel("fov") = flt(10.0);
    camera.channel("fStop") = flt(0.0);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") =
        color({ground[0], ground[1], ground[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  RenderOptions opts;
  opts.spp = 64;
  opts.resolution_over = "8x8";
  std::string error;

  // Standalone refraction: every pixel is ground * (1 - F).
  {
    Scene scene = make_scene("tests/osl/fixtures/closure_transport_refraction.oso",
                             nullptr);
    std::shared_ptr<const PlanOslProgram> record;
    error.clear();
    ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
       "plan binds the refraction closure: " + error);
    ok(record->closure_type_mask ==
           osl_closure_type_bit(kOslClosureTransmission),
       "refraction plan reflects the transmission type");
    ok(record->closure_flag_mask == kOslClosureDelta,
       "refraction plan reflects the delta flag");

    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; delta refraction render skipped");
      return;
    }
    ok(rendered, "delta refraction render: " + error);
    ok(!image.empty(), "delta refraction produced pixels");

    // The refracted direction is within ~7 degrees of straight down, so the
    // environment is the ground colour plus a <= 0.2% sky gradient.
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) {
        const float expected = ground[c] * ft;
        const float delta = std::fabs(image[k + size_t(c)] - expected);
        max_delta = std::max(max_delta, delta);
        if (delta > 2.5e-3f) ++mismatches;
      }
    }
    ok(mismatches == 0,
       "delta refraction is ground*(1-F) (max delta " +
           std::to_string(max_delta) + ")");
  }

  // The reflection+refraction pair is one dielectric interface. The frame mean
  // must be F*sky + (1-F)*ground; the Fresnel branch keeps the throughput tint.
  {
    RenderOptions pair_opts = opts;
    pair_opts.spp = 256;
    Scene scene = make_scene("tests/osl/fixtures/closure_transport_dielectric.oso",
                             nullptr);
    std::shared_ptr<const PlanOslProgram> record;
    error.clear();
    ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
       "plan binds the dielectric pair: " + error);
    ok(record->closure_type_mask ==
           (osl_closure_type_bit(kOslClosureMicrofacet) |
            osl_closure_type_bit(kOslClosureTransmission)),
       "dielectric pair reflects the microfacet+transmission types");
    ok(record->closure_flag_mask == kOslClosureDelta,
       "dielectric pair reflects the delta flag");

    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, pair_opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; dielectric pair render skipped");
      return;
    }
    ok(rendered, "dielectric pair render: " + error);
    ok(!image.empty(), "dielectric pair produced pixels");

    double sum[3] = {0.0, 0.0, 0.0};
    size_t pixels = 0;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) sum[c] += image[k + size_t(c)];
      ++pixels;
    }
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (int c = 0; c < 3; ++c) {
      const double expected =
          double(f0 * sky[c] + ft * ground[c]) * double(pixels);
      const double delta = std::fabs(sum[c] - expected) / double(pixels);
      max_delta = std::max(max_delta, float(delta));
      if (delta > 5e-3) ++mismatches;
    }
    ok(mismatches == 0,
       "dielectric pair splits F*sky + (1-F)*ground (max delta " +
           std::to_string(max_delta) + ")");
  }

  // Mixed iors are not one interface and are a named refusal.
  {
    const char* mixed_oso =
        "OpenShadingLanguage 1.00\nshader cdrm\noparam closure color Ci 0\n"
        "global normal N\nconst string $cr \"reflection\"\n"
        "const string $ct \"refraction\"\n"
        "const float $e 1.5\nconst float $f 1.3\n"
        "temp closure color $a\ntemp closure color $b\ntemp closure color $s\n"
        "code ___main___\n\tclosure $a $cr N $e\n\tclosure $b $ct N $f\n"
        "\tadd $s $a $b\n\tassign Ci $s\n\tend\n";
    Scene scene = make_scene(nullptr, mixed_oso);
    std::vector<float> image;
    RenderStats stats;
    error.clear();
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; dielectric ior mismatch refusal skipped");
      return;
    }
    ok(!rendered, "delta reflection/refraction with mixed iors is refused");
    ok(error.find("inconsistent iors") != std::string::npos,
       "the refusal names the inconsistent iors (got " + error + ")");
  }

}


// B2b15: `dielectric_bsdf(N, U, reflection_tint, 0, rx, ry, ior, "ggx")` is
// the reflection-only dielectric GGX lobe, i.e. the coat. It is emitted as a
// type-5 coat slot and joins the finite reflection-lobe estimator. The gate
// checks:
//  - sun-only NEE against the analytic coat BRDF (Schlick Fresnel, fixed
//    D/G), proving the slot is the fixed coat lobe;
//  - the full render against a fixed metal material with
//    `albedo = schlick_f0(ior)` and `roughness = rx` bit-for-bit, proving the
//    isotropic scalar-F0 fast path keeps the fixed sampling/gather parity;
//  - a diffuse+coat packet's sun NEE against the summed analytic BRDF and its
//    constant-sky mean against the summed quadrature within 1%, proving the
//    B2b6/B2b10 mixture sampling and density;
//  - an anisotropic coat at two orthogonal tangents, proving the encoded
//    angle reaches the B2b13 anisotropic lobe.
void check_coat_parity() {
  const double pi = 3.14159265358979323846;
  const double eta = 1.5;
  const double rx = 0.5;
  const double ry = 0.5;
  const double r = (eta - 1.0) / (eta + 1.0);
  const double f0 = r * r;
  // Match the kernel's float Fresnel and sqrt(alpha) exactly for the fixed
  // metal control.
  const float eta_f = 1.5f;
  const float fresnel_f = (eta_f - 1.0f) / (eta_f + 1.0f);
  const float f0_f = fresnel_f * fresnel_f;

  const double sun_intensity = 3.0;
  const double sun_raw[3] = {0.4, -1.0, 0.6};
  const double sun_len = std::sqrt(sun_raw[0] * sun_raw[0] +
                                   sun_raw[1] * sun_raw[1] +
                                   sun_raw[2] * sun_raw[2]);
  const double light[3] = {-sun_raw[0] / sun_len, -sun_raw[1] / sun_len,
                           -sun_raw[2] / sun_len};
  const double n[3] = {0.0, 1.0, 0.0};
  const double v[3] = {0.0, 1.0, 0.0};

  auto dot3 = [](const double a[3], const double b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  };

  // f * (n·l) for the fixed coat lobe (docs/architecture/11 §4), with
  // v = n = +Y so the quadrature is the upper-hemisphere integral.
  auto coat_brdf_ndl = [&](const double l[3]) {
    const double ndl = dot3(n, l);
    if (ndl <= 0.0) return 0.0;
    double h[3] = {v[0] + l[0], v[1] + l[1], v[2] + l[2]};
    const double hl = std::sqrt(dot3(h, h));
    if (hl < 1e-9) return 0.0;
    for (int i = 0; i < 3; ++i) h[i] /= hl;
    const double ndh = std::max(0.0, dot3(n, h));
    const double vdh = std::max(0.0, dot3(v, h));
    const double a = std::max(1e-3, rx * rx);
    const double a2 = a * a;
    const double dt = (ndh * ndh) * (a2 - 1.0) + 1.0;
    const double D = a2 / (pi * dt * dt);
    const double G =
        2.0 * ndh / (vdh + a2 * (1.0 - vdh * vdh) + 1e-9);
    const double one_minus = 1.0 - vdh;
    const double m5 = one_minus * one_minus * one_minus * one_minus *
                      one_minus;
    const double F = f0 + (1.0 - f0) * m5;
    return F * D * G * ndl;
  };

  auto quadrature = [&](const double diffuse[3]) {
    std::array<double, 3> integral = {0.0, 0.0, 0.0};
    const int theta_steps = 512;
    const int phi_steps = 1024;
    const double dtheta = (pi * 0.5) / double(theta_steps);
    const double dphi = (2.0 * pi) / double(phi_steps);
    for (int it = 0; it < theta_steps; ++it) {
      const double theta = (double(it) + 0.5) * dtheta;
      const double sin_t = std::sin(theta);
      const double cos_t = std::cos(theta);
      for (int ip = 0; ip < phi_steps; ++ip) {
        const double phi = (double(ip) + 0.5) * dphi;
        const double l[3] = {sin_t * std::cos(phi), cos_t,
                             sin_t * std::sin(phi)};
        const double f = coat_brdf_ndl(l);
        const double dw = sin_t * dtheta * dphi;
        for (int c = 0; c < 3; ++c)
          integral[size_t(c)] +=
              (diffuse[c] * (std::max(0.0, l[1]) / pi) + f) * dw;
      }
    }
    return integral;
  };

  enum SceneMode { kClosure = 0, kFixedCoat = 1, kFixedMetal = 2 };
  auto make_scene = [&](SceneMode mode, const std::string& inline_oso,
                        double sun_int, const double sky[3]) {
    Scene scene;
    if (mode == kClosure) {
      auto& shader = scene.add(1, "OslShader", "coat closure shader");
      shader.channel("role") = str("closure");
      if (inline_oso.empty())
        shader.channel("source") =
            str("tests/osl/fixtures/closure_transport_coat.oso");
      else
        shader.channel("sourceInline") = str(inline_oso);

      auto& material = scene.add(2, "Material", "closure material");
      material.channel("model") = str("Specular");
      material.channel("albedo") = color({0.1, 0.1, 0.1});
      material.channel("roughness") = flt(0.9);

      scene.links.push_back({{1, "output"}, {2, "osl"}});
    } else if (mode == kFixedCoat) {
      auto& material = scene.add(2, "Material", "fixed coat");
      material.channel("model") = str("Diffuse");
      material.channel("albedo") = color({0.0, 0.0, 0.0});
      material.channel("roughness") = flt(0.0);
      material.channel("coat") = flt(1.0);
      material.channel("coatRoughness") = flt(rx);
      material.channel("coatIor") = flt(eta);
      material.channel("coatDarkening") = flt(0.0);
    } else {
      auto& material = scene.add(2, "Material", "fixed metal");
      material.channel("model") = str("Metal");
      material.channel("albedo") = color({f0_f, f0_f, f0_f});
      material.channel("roughness") = flt(rx);
    }

    auto& plane = scene.add(3, "Plane", "coat plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 0.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    // Near-normal view: the analytic coat NEE below assumes v == n, so keep
    // the ray fan small enough that the per-pixel tilt stays below the 1e-4
    // tolerance.
    camera.channel("fov") = flt(0.001);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({sun_raw[0], sun_raw[1], sun_raw[2]});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(sun_int);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("groundColor") = color({sky[0], sky[1], sky[2]});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  const double sky_black[3] = {0.0, 0.0, 0.0};
  const double sky_env[3] = {0.2, 0.4, 0.8};
  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";

  // Plan: the coat lobe is transportable now.
  {
    Scene scene = make_scene(kClosure, "", 0.0, sky_black);
    std::shared_ptr<const PlanOslProgram> record;
    std::string error;
    ok(build_osl_program(scene, *scene.get(1), "", &record, &error),
       "plan binds the coat closure: " + error);
    ok(record->closure_type_mask == osl_closure_type_bit(kOslClosureCoat),
       "coat plan reflects the coat type");
    ok(record->closure_flag_mask == 0u, "coat plan carries no flags");
  }

  // Sun-only NEE equals the analytic fixed coat lobe.
  {
    Scene scene = make_scene(kClosure, "", sun_intensity, sky_black);
    std::vector<float> image;
    RenderStats stats;
    std::string error;
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; coat NEE skipped");
      return;
    }
    ok(rendered, "coat sun-only render: " + error);
    const double want = coat_brdf_ndl(light) * sun_intensity;
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) {
        const float delta = std::fabs(image[k + size_t(c)] - float(want));
        max_delta = std::max(max_delta, delta);
        if (delta > 1e-4f * std::max(1.0f, float(want))) ++mismatches;
      }
    }
    ok(mismatches == 0,
       "coat NEE equals the analytic coat BRDF (max delta " +
           std::to_string(max_delta) + ")");
  }

  // The isotropic scalar-F0 coat maps onto the fixed metal path, so a full
  // render must match a fixed metal material with the same F0/roughness
  // bit-for-bit. That is the sampling/PDF/gather parity of this slice.
  {
    Scene closure_scene = make_scene(kClosure, "", 0.0, sky_env);
    Scene metal_scene = make_scene(kFixedMetal, "", 0.0, sky_env);
    std::vector<float> closure_image;
    std::vector<float> metal_image;
    RenderStats closure_stats;
    RenderStats metal_stats;
    std::string error;
    const bool closure_rendered =
        gpu_render(closure_scene, opts, &closure_image, &closure_stats, &error);
    if (!closure_rendered &&
        error.find("no Metal device") != std::string::npos) {
      note("no Metal device; coat sampling parity skipped");
      return;
    }
    ok(closure_rendered, "coat closure render: " + error);
    error.clear();
    ok(gpu_render(metal_scene, opts, &metal_image, &metal_stats, &error),
       "fixed metal coat control render: " + error);
    ok(closure_image.size() == metal_image.size(),
       "coat closure and fixed metal control share the extent");
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k < closure_image.size(); ++k) {
      const float delta = std::fabs(closure_image[k] - metal_image[k]);
      max_delta = std::max(max_delta, delta);
      if (closure_image[k] != metal_image[k]) ++mismatches;
    }
    ok(mismatches == 0,
       "coat closure matches the fixed metal path bit-for-bit (max delta " +
           std::to_string(max_delta) + ")");
  }

  // A diffuse + coat packet rides the B2b6/B2b10 mixture. Its sun NEE must
  // equal the summed analytic BRDF and its sky mean the summed quadrature.
  const std::string mix_oso =
      "OpenShadingLanguage 1.00\nshader coatmix\noparam closure color Ci 0\n"
      "global normal N\n"
      "const string $cd \"diffuse\"\n"
      "const string $cc \"dielectric_bsdf\"\n"
      "const string $cggx \"ggx\"\n"
      "const vector $u 1.0 0.0 0.0\n"
      "const color $dc 0.5 0.6 0.7\n"
      "const color $tint 1.0 1.0 1.0\n"
      "const color $clear 0.0 0.0 0.0\n"
      "const float $rx 0.5\nconst float $ry 0.5\nconst float $eta 1.5\n"
      "temp closure color $d\ntemp closure color $c\ntemp closure color $s\n"
      "code ___main___\n"
      "\tclosure $d $cd N\n\tmul $d $d $dc\n"
      "\tclosure $c $cc N $u $tint $clear $rx $ry $eta $cggx\n"
      "\tadd $s $d $c\n\tassign Ci $s\n\tend\n";
  const double mix_diffuse[3] = {0.5, 0.6, 0.7};
  {
    Scene scene = make_scene(kClosure, mix_oso, sun_intensity, sky_black);
    std::vector<float> image;
    RenderStats stats;
    std::string error;
    const bool rendered = gpu_render(scene, opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; diffuse+coat NEE skipped");
      return;
    }
    ok(rendered, "diffuse+coat sun-only render: " + error);
    const double ndl = dot3(n, light);
    const double coat = coat_brdf_ndl(light);
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) {
        const double want =
            (mix_diffuse[c] * (ndl / pi) + coat) * sun_intensity;
        const float delta = std::fabs(image[k + size_t(c)] - float(want));
        max_delta = std::max(max_delta, delta);
        if (delta > 1e-4f * std::max(1.0f, float(want))) ++mismatches;
      }
    }
    ok(mismatches == 0,
       "diffuse+coat NEE equals the summed analytic BRDF (max delta " +
           std::to_string(max_delta) + ")");
  }
  {
    Scene scene = make_scene(kClosure, mix_oso, 0.0, sky_env);
    RenderOptions sky_opts = opts;
    sky_opts.spp = 8192;
    std::vector<float> image;
    RenderStats stats;
    std::string error;
    const bool rendered =
        gpu_render(scene, sky_opts, &image, &stats, &error);
    if (!rendered && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; diffuse+coat sky gate skipped");
      return;
    }
    ok(rendered, "diffuse+coat sky-only render: " + error);
    const std::array<double, 3> integral = quadrature(mix_diffuse);
    double sum[3] = {0.0, 0.0, 0.0};
    size_t pixels = 0;
    for (size_t k = 0; k + 2 < image.size(); k += 3) {
      for (int c = 0; c < 3; ++c) sum[c] += image[k + size_t(c)];
      ++pixels;
    }
    size_t mismatches = 0;
    float max_delta = 0.0f;
    for (int c = 0; c < 3; ++c) {
      const double want = sky_env[c] * integral[size_t(c)];
      const double got = sum[c] / double(pixels);
      const double delta = std::fabs(got - want);
      max_delta = std::max(max_delta, float(delta));
      if (delta > 1e-2 * std::max(1.0, std::fabs(want))) ++mismatches;
    }
    ok(mismatches == 0,
       "diffuse+coat sky mean equals the summed BRDF quadrature (max delta " +
           std::to_string(max_delta) + ")");
  }

  // An anisotropic coat takes the B2b13 lobe; a 90-degree tangent rotation
  // must change the image, proving the encoded angle reaches the sampler.
  auto aniso_oso = [&](const char* ux, const char* uy, const char* uz) {
    return std::string("OpenShadingLanguage 1.00\nshader coataniso\n") +
           "oparam closure color Ci 0\nglobal normal N\n" +
           "const string $cc \"dielectric_bsdf\"\n" +
           "const string $cggx \"ggx\"\n" +
           "const vector $U " + ux + " " + uy + " " + uz + "\n" +
           "const color $tint 1.0 1.0 1.0\n" +
           "const color $clear 0.0 0.0 0.0\n" +
           "const float $rx 0.4\nconst float $ry 0.1\n" +
           "const float $eta 1.5\n" +
           "temp closure color $c\n" +
           "code ___main___\n\tclosure $c $cc N $U $tint $clear $rx $ry $eta "
           "$cggx\n\tassign Ci $c\n\tend\n";
  };
  {
    Scene scene_x = make_scene(kClosure, aniso_oso("1", "0", "0"),
                               sun_intensity, sky_black);
    Scene scene_z = make_scene(kClosure, aniso_oso("0", "0", "1"),
                               sun_intensity, sky_black);
    // The analytic checks above need v == n, but the tangent comparison wants
    // a tilted view where the anisotropic NDF is visibly asymmetric. Widen
    // only these two cameras.
    for (Scene* scene : {&scene_x, &scene_z}) {
      const_cast<Item*>(scene->get(4))->channel("fov") = flt(40.0);
      scene->rebuild_index();
    }
    std::vector<float> image_x, image_z;
    RenderStats stats_x, stats_z;
    std::string error;
    const bool rendered_x =
        gpu_render(scene_x, opts, &image_x, &stats_x, &error);
    if (!rendered_x && error.find("no Metal device") != std::string::npos) {
      note("no Metal device; anisotropic coat comparison skipped");
      return;
    }
    error.clear();
    const bool rendered_z =
        gpu_render(scene_z, opts, &image_z, &stats_z, &error);
    ok(rendered_x && rendered_z,
       "anisotropic coat tangent comparison renders: " + error);
    double max_delta = 0.0;
    for (size_t k = 0; k + 2 < image_x.size() && k + 2 < image_z.size();
         k += 3) {
      for (int c = 0; c < 3; ++c)
        max_delta = std::max(max_delta,
                             double(std::fabs(image_x[k + size_t(c)] -
                                              image_z[k + size_t(c)])));
    }
    ok(max_delta > 1e-3,
       "a 90-degree tangent rotation changes the anisotropic coat image "
       "(max delta " +
           std::to_string(max_delta) + ")");
  }
}

// B2b16: closure transparency in shadow rays. A closure program whose
// compile-time type set is exactly thin-wall transmission has no opaque lobe,
// so a shadow ray passes it (binary, the same rule as the fixed `fakeShadows`).
// A partial mix (diffuse + transparent) keeps blocking, the conservative
// direction. The gate places an infinite OSL plane at y=0.5 above a fixed
// Lambert ground, with the camera below the plane, so the only interaction is
// the ground's sun shadow ray through the occluder:
//  - pure `transparent()`: the image matches the no-occluder render;
//  - `diffuse(N)`: the sun is blocked, so the ground is black;
//  - `diffuse(N) + transparent()`: still blocks, so the ground is black;
//  - the plan-time classifier marks the pure program thin-wall-only.
void check_shadow_transparency() {
  const std::string pure =
      "OpenShadingLanguage 1.00\nshader st\noparam closure color Ci 0\n"
      "global normal N\nconst string $ct \"transparent\"\n"
      "temp closure color $c\n"
      "code ___main___\n\tclosure $c $ct\n\tassign Ci $c\n\tend\n";
  const std::string opaque =
      "OpenShadingLanguage 1.00\nshader so\noparam closure color Ci 0\n"
      "global normal N\nconst string $cd \"diffuse\"\n"
      "temp closure color $c\n"
      "code ___main___\n\tclosure $c $cd N\n\tassign Ci $c\n\tend\n";
  const std::string partial =
      "OpenShadingLanguage 1.00\nshader sp\noparam closure color Ci 0\n"
      "global normal N\nconst string $cd \"diffuse\"\n"
      "const string $ct \"transparent\"\n"
      "temp closure color $a\ntemp closure color $b\ntemp closure color $s\n"
      "code ___main___\n\tclosure $a $cd N\n\tclosure $b $ct\n"
      "\tadd $s $a $b\n\tassign Ci $s\n\tend\n";

  auto make_scene = [](const char* occluder_oso) {
    Scene scene;
    auto& ground = scene.add(2, "Material", "ground");
    ground.channel("model") = str("Diffuse");
    ground.channel("albedo") = color({0.8, 0.8, 0.8});
    ground.channel("roughness") = flt(0.0);

    auto& ground_plane = scene.add(3, "Plane", "ground plane");
    ground_plane.channel("y") = flt(0.0);
    ground_plane.channel("materialId") = integer(2);

    if (occluder_oso) {
      auto& shader = scene.add(1, "OslShader", "occluder shader");
      shader.channel("role") = str("closure");
      shader.channel("sourceInline") = str(occluder_oso);

      auto& material = scene.add(4, "Material", "occluder material");
      material.channel("model") = str("Diffuse");
      material.channel("albedo") = color({0.0, 0.0, 0.0});
      material.channel("roughness") = flt(0.0);
      scene.links.push_back({{1, "output"}, {4, "osl"}});

      auto& occluder = scene.add(5, "Plane", "occluder plane");
      occluder.channel("y") = flt(0.5);
      occluder.channel("materialId") = integer(4);
    }

    auto& camera = scene.add(6, "Camera", "camera");
    camera.channel("position") = color({0.0, 0.2, 3.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("fov") = flt(4.0);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(7, "SunLight", "sun");
    sun.channel("direction") = color({0.3, -1.0, 0.2});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(3.0);

    auto& sky = scene.add(8, "SkyLight", "sky");
    sky.channel("skyColor") = color({0.0, 0.0, 0.0});
    sky.channel("groundColor") = color({0.0, 0.0, 0.0});
    sky.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(9, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "8x8";

  auto render = [&](const char* occluder_oso, std::vector<float>* image,
                    std::string* error) {
    Scene scene = make_scene(occluder_oso);
    RenderStats stats;
    return gpu_render(scene, opts, image, &stats, error);
  };

  std::vector<float> base_image;
  std::string error;
  const bool base_rendered = render(nullptr, &base_image, &error);
  if (!base_rendered && error.find("no Metal device") != std::string::npos) {
    note("no Metal device; closure shadow transparency skipped");
    return;
  }
  ok(base_rendered, "shadow-transparency ground-only render: " + error);

  std::vector<float> transparent_image;
  error.clear();
  const bool transparent_rendered =
      render(pure.c_str(), &transparent_image, &error);
  ok(transparent_rendered,
     "thin-wall-only closure occluder renders: " + error);

  // The pure transparent plane must not block the ground's sun shadow ray.
  ok(transparent_image.size() == base_image.size(),
     "transparent occluder and ground-only share the extent");
  size_t mismatches = 0;
  float max_delta = 0.0f;
  for (size_t k = 0; k < base_image.size(); ++k) {
    const float delta = std::fabs(transparent_image[k] - base_image[k]);
    max_delta = std::max(max_delta, delta);
    if (delta > 1e-4f) ++mismatches;
  }
  ok(mismatches == 0,
     "thin-wall-only closure passes the shadow ray (max delta " +
         std::to_string(max_delta) + ")");

  auto mean_of = [](const std::vector<float>& image) {
    double sum = 0.0;
    for (float v : image) sum += double(v);
    return image.empty() ? 0.0 : sum / double(image.size());
  };
  const double base_mean = mean_of(base_image);
  ok(base_mean > 1e-3, "ground-only render is lit");

  auto expect_blocked = [&](const char* oso, const char* what) {
    std::vector<float> image;
    std::string render_error;
    const bool rendered = render(oso, &image, &render_error);
    ok(rendered, std::string(what) + " occluder renders: " + render_error);
    const double mean = mean_of(image);
    ok(mean < 1e-4,
       std::string(what) +
           " closure blocks the shadow ray (mean " + std::to_string(mean) +
           ")");
  };
  expect_blocked(opaque.c_str(), "opaque");
  expect_blocked(partial.c_str(), "diffuse+transparent");

  // The plan-time classifier is the shared rule both backends use.
  {
    Scene scene = make_scene(pure.c_str());
    std::shared_ptr<const PlanOslProgram> record;
    std::string plan_error;
    ok(build_osl_program(scene, *scene.get(1), "", &record, &plan_error),
       "plan binds the transparent occluder: " + plan_error);
    ok(osl_closure_thin_wall_only(record->closure_type_mask,
                                  record->closure_flag_mask),
       "pure transparent closure is classified thin-wall-only");
  }
  {
    Scene scene = make_scene(partial.c_str());
    std::shared_ptr<const PlanOslProgram> record;
    std::string plan_error;
    ok(build_osl_program(scene, *scene.get(1), "", &record, &plan_error),
       "plan binds the partial occluder: " + plan_error);
    ok(!osl_closure_thin_wall_only(record->closure_type_mask,
                                   record->closure_flag_mask),
       "diffuse+transparent closure is not thin-wall-only");
  }
}

// B2b17: per-lane count masking. `ClosurePacket.count` is per lane, so a
// program that emits a data-dependent number of lobes gives different counts
// to different lanes of one SIMD group. The transport must integrate each
// lane's own slots and mask the rest; a group-wide count would leak a
// neighbour's lobes into a single-lobe lane. The gate uses a branch on the
// hit's world `P.x` to emit diffuse alone on one half of a plane and
// diffuse+microfacet on the other, then requires each half to be
// bit-identical to the corresponding uniform-count control.
void check_per_lane_count_masking() {
  const std::string branch_fixture =
      "tests/osl/fixtures/closure_transport_count_branch.oso";
  const std::string diffuse_fixture =
      "tests/osl/fixtures/closure_transport_diffuse.oso";
  const std::string mix_fixture =
      "tests/osl/fixtures/closure_transport_diffuse_microfacet.oso";

  // Direct packet probe: a corpus with mixed P.x must report the per-lane
  // count, not the maximum across the group.
  {
    Program program;
    ParseError parse_error;
    ok(parse_oso_file(branch_fixture, &program, &parse_error),
       "parse " + branch_fixture + ": " + parse_error.format());
    MslArtifact artifact;
    MslError emit_error;
    ok(emit_closure(program, &artifact, &emit_error),
       "emit count-branch closure MSL: " + emit_error.format());

    std::vector<GpuOslSurfaceSample> samples(4);
    for (int i = 0; i < 4; ++i) {
      samples[size_t(i)] = GpuOslSurfaceSample{};
      samples[size_t(i)].N[1] = 1.0f;
      samples[size_t(i)].Ng[1] = 1.0f;
      samples[size_t(i)].I[2] = -1.0f;
      samples[size_t(i)].P[0] = (i % 2 == 0) ? -1.0f - float(i)
                                             : 1.0f + float(i);
    }
    std::vector<GpuOslClosurePacketValues> values;
    std::string gpu_error;
    if (!run_gpu(artifact, samples, &values, &gpu_error)) {
      if (gpu_error.find("no Metal device") != std::string::npos) {
        note("no Metal device; per-lane count probe skipped");
        return;
      }
      ok(false, "count-branch packet probe: " + gpu_error);
    }
    ok(values[0].count == 1 && values[1].count == 2 &&
           values[2].count == 1 && values[3].count == 2,
       "packet count follows each lane's P.x (got " +
           std::to_string(values[0].count) + ", " +
           std::to_string(values[1].count) + ", " +
           std::to_string(values[2].count) + ", " +
           std::to_string(values[3].count) + ")");
    ok(values[0].slots[0].type == kOslClosureDiffuse,
       "negative-P lane emits diffuse only");
    ok(values[1].slots[0].type == kOslClosureDiffuse &&
           values[1].slots[1].type == kOslClosureMicrofacet,
       "positive-P lane emits diffuse+microfacet");
  }

  auto make_scene = [&](const std::string& fixture) {
    Scene scene;
    auto& shader = scene.add(1, "OslShader", "count shader");
    shader.channel("role") = str("closure");
    shader.channel("source") = str(fixture);

    auto& material = scene.add(2, "Material", "closure material");
    material.channel("model") = str("Specular");
    material.channel("albedo") = color({0.1, 0.1, 0.1});
    material.channel("roughness") = flt(0.9);
    scene.links.push_back({{1, "output"}, {2, "osl"}});

    auto& plane = scene.add(3, "Plane", "count plane");
    plane.channel("y") = flt(0.0);
    plane.channel("materialId") = integer(2);

    auto& camera = scene.add(4, "Camera", "camera");
    camera.channel("position") = color({0.0, 1.0, 0.0});
    camera.channel("target") = color({0.0, 0.0, 0.0});
    camera.channel("up") = color({0.0, 0.0, 1.0});
    camera.channel("fov") = flt(40.0);
    camera.channel("fStop") = flt(0.0);

    auto& sun = scene.add(5, "SunLight", "sun");
    sun.channel("direction") = color({0.35, -1.0, -0.4});
    sun.channel("color") = color({1.0, 1.0, 1.0});
    sun.channel("intensity") = flt(3.0);

    auto& sky_light = scene.add(6, "SkyLight", "sky");
    sky_light.channel("skyColor") = color({0.0, 0.0, 0.0});
    sky_light.channel("groundColor") = color({0.0, 0.0, 0.0});
    sky_light.channel("intensity") = flt(1.0);

    auto& kernel = scene.add(7, "KernelSettings", "kernel");
    kernel.channel("adaptive") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("giClamp") = [] {
      Channel c;
      c.type = Channel::kBool;
      c.b = false;
      return c;
    }();
    kernel.channel("maxDepth") = integer(2);

    scene.rebuild_index();
    return scene;
  };

  constexpr int kWidth = 16;
  constexpr int kHeight = 16;
  RenderOptions opts;
  opts.spp = 4;
  opts.resolution_over = "16x16";

  auto render = [&](const std::string& fixture, std::vector<float>* image,
                    std::string* error) {
    Scene scene = make_scene(fixture);
    RenderStats stats;
    return gpu_render(scene, opts, image, &stats, error);
  };

  std::vector<float> branch_image, diffuse_image, mix_image;
  std::string error;
  const bool branch_ok = render(branch_fixture, &branch_image, &error);
  if (!branch_ok && error.find("no Metal device") != std::string::npos) {
    note("no Metal device; per-lane count render skipped");
    return;
  }
  ok(branch_ok, "count-branch render: " + error);
  error.clear();
  ok(render(diffuse_fixture, &diffuse_image, &error),
     "uniform diffuse control render: " + error);
  error.clear();
  ok(render(mix_fixture, &mix_image, &error),
     "uniform mixture control render: " + error);
  ok(branch_image.size() == size_t(kWidth) * kHeight * 3 &&
         diffuse_image.size() == branch_image.size() &&
         mix_image.size() == branch_image.size(),
     "count renders share the extent");

  auto mismatches = [&](const std::vector<float>& a,
                        const std::vector<float>& b, int x0, int x1) {
    size_t count = 0;
    for (int y = 0; y < kHeight; ++y) {
      for (int x = x0; x < x1; ++x) {
        const size_t base = (size_t(y) * kWidth + size_t(x)) * 3;
        for (int c = 0; c < 3; ++c)
          if (a[base + size_t(c)] != b[base + size_t(c)]) ++count;
      }
    }
    return count;
  };

  // Skip the two centre columns: the branch flips there and the exact pixel
  // on P.x == 0 emits diffuse alone.
  struct Half {
    size_t mix = 0;
    size_t diffuse = 0;
  };
  auto half = [&](int x0, int x1) {
    Half h;
    h.mix = mismatches(branch_image, mix_image, x0, x1);
    h.diffuse = mismatches(branch_image, diffuse_image, x0, x1);
    return h;
  };
  const Half left = half(0, kWidth / 2 - 1);
  const Half right = half(kWidth / 2 + 1, kWidth);
  const bool left_is_mix = left.mix == 0 && left.diffuse > 0;
  const bool left_is_diffuse = left.diffuse == 0 && left.mix > 0;
  const bool right_is_mix = right.mix == 0 && right.diffuse > 0;
  const bool right_is_diffuse = right.diffuse == 0 && right.mix > 0;
  ok((left_is_mix && right_is_diffuse) ||
         (left_is_diffuse && right_is_mix),
     "each half is bit-identical to a different single-count control (left "
     "mix/diff " +
         std::to_string(left.mix) + "/" + std::to_string(left.diffuse) +
         ", right mix/diff " + std::to_string(right.mix) + "/" +
         std::to_string(right.diffuse) + ")");
  ok(mismatches(mix_image, diffuse_image, 0, kWidth) > 0,
     "the single-count controls differ, so the half match is meaningful");
}

void check_refusals() {
  struct Case {
    const char* name;
    const char* role;
    const char* oso;
    const char* needle;
  };
  const Case cases[] = {
      {"surface role keeps the Stage A closure refusal", "surface",
       "OpenShadingLanguage 1.00\nshader sc\noparam closure color Ci 0\n"
       "global normal N\nconst string $cd \"diffuse\"\ntemp closure color $c\n"
       "code ___main___\n\tclosure $c $cd N\n\tassign Ci $c\n\tend\n",
       "Stage B"},
      {"closure role needs an output or the Ci global", "closure",
       "OpenShadingLanguage 1.00\nshader cn\ncode ___main___\n\tend\n",
       "output parameter or the global `Ci`"},
      {"closure role needs exactly one output", "closure",
       "OpenShadingLanguage 1.00\nshader cm\noparam closure color Ci 0\n"
       "oparam closure color Cj 0\ncode ___main___\n\tend\n",
       "exactly one output"},
      {"closure output must be closure color", "closure",
       "OpenShadingLanguage 1.00\nshader co\noparam color albedo 0 0 0\n"
       "code ___main___\n\tend\n",
       "`closure color`"},
      {"closure parameters are only in the closure role", "surface",
       "OpenShadingLanguage 1.00\nshader cp\nparam closure color c\n"
       "oparam color albedo 0 0 0\ncode ___main___\n\tend\n",
       "closure"},
      {"closure arrays are refused", "closure",
       "OpenShadingLanguage 1.00\nshader ca\noparam closure color Ci 0\n"
       "temp closure color[3] $a\ncode ___main___\n\tend\n",
       "closure array"},
      {"unsupported closure constructor is named", "closure",
       "OpenShadingLanguage 1.00\nshader cu\noparam closure color Ci 0\n"
       "global normal N\nconst string $cp \"phong\"\ntemp closure color $c\n"
       "code ___main___\n\tclosure $c $cp N 10\n\tassign Ci $c\n\tend\n",
       "closure 'phong'"},
      {"raytype only transports the camera bit", "closure",
       "OpenShadingLanguage 1.00\nshader cr\noparam closure color Ci 0\n"
       "const string $cn \"shadow\"\nconst string $ce \"emission\"\n"
       "temp int $r\ntemp closure color $c\ncode ___main___\n"
       "\traytype $r $cn\n\tclosure $c $ce\n\tassign Ci $c\n\tend\n",
       "only 'camera' is transported"},
      {"raytype needs a constant ray-type name", "closure",
       "OpenShadingLanguage 1.00\nshader crn\noparam closure color Ci 0\n"
       "param string name\nconst string $ce \"emission\"\n"
       "temp int $r\ntemp closure color $c\ncode ___main___\n"
       "\traytype $r name\n\tclosure $c $ce\n\tassign Ci $c\n\tend\n",
       "requires a constant ray-type name"},
      {"microfacet distribution must be ggx", "closure",
       "OpenShadingLanguage 1.00\nshader cd\noparam closure color Ci 0\n"
       "global normal N\nglobal vector U\nconst string $cm \"microfacet\"\n"
       "const string $cb \"beckmann\"\nconst float $a 0.1\n"
       "const float $e 1.5\nconst int $r 0\ntemp closure color $c\n"
       "code ___main___\n\tclosure $c $cm $cb N U $a $a $e $r\n"
       "\tassign Ci $c\n\tend\n",
       "distribution 'beckmann'"},
      {"closure subtraction is refused", "closure",
       "OpenShadingLanguage 1.00\nshader cs\noparam closure color Ci 0\n"
       "global normal N\nconst string $cd \"diffuse\"\n"
       "temp closure color $a\ntemp closure color $b\n"
       "code ___main___\n\tclosure $a $cd N\n\tclosure $b $cd N\n"
       "\tsub Ci $a $b\n\tend\n",
       "operator 'sub'"},
      {"dielectric_bsdf distribution must be ggx", "closure",
       "OpenShadingLanguage 1.00\nshader cdb\noparam closure color Ci 0\n"
       "global normal N\nconst vector $u 1.0 0.0 0.0\n"
       "const string $cc \"dielectric_bsdf\"\n"
       "const string $cb \"beckmann\"\nconst color $tint 1.0 1.0 1.0\n"
       "const color $clear 0.0 0.0 0.0\nconst float $rx 0.5\n"
       "const float $ry 0.5\nconst float $e 1.5\ntemp closure color $c\n"
       "code ___main___\n\tclosure $c $cc N $u $tint $clear $rx $ry $e $cb\n"
       "\tassign Ci $c\n\tend\n",
       "distribution 'beckmann'"},
      {"dielectric_bsdf transmission tint must be zero", "closure",
       "OpenShadingLanguage 1.00\nshader cdt\noparam closure color Ci 0\n"
       "global normal N\nconst vector $u 1.0 0.0 0.0\n"
       "const string $cc \"dielectric_bsdf\"\n"
       "const string $cg \"ggx\"\nconst color $tint 1.0 1.0 1.0\n"
       "const color $clear 0.1 0.0 0.0\nconst float $rx 0.5\n"
       "const float $ry 0.5\nconst float $e 1.5\ntemp closure color $c\n"
       "code ___main___\n\tclosure $c $cc N $u $tint $clear $rx $ry $e $cg\n"
       "\tassign Ci $c\n\tend\n",
       "transmission_tint"},
      {"dielectric_bsdf needs its full signature", "closure",
       "OpenShadingLanguage 1.00\nshader cdf\noparam closure color Ci 0\n"
       "global normal N\nconst vector $u 1.0 0.0 0.0\n"
       "const string $cc \"dielectric_bsdf\"\n"
       "const color $tint 1.0 1.0 1.0\nconst color $clear 0.0 0.0 0.0\n"
       "const float $rx 0.5\nconst float $ry 0.5\nconst float $e 1.5\n"
       "temp closure color $c\n"
       "code ___main___\n\tclosure $c $cc N $u $tint $clear $rx $ry $e\n"
       "\tassign Ci $c\n\tend\n",
       "dielectric_bsdf expects"},
  };
  for (const Case& c : cases) {
    MslArtifact artifact;
    MslError error;
    ok(!emit_oso_role(c.oso, c.role, &artifact, &error),
       std::string("refuses: ") + c.name);
    ok(error.format().find(c.needle) != std::string::npos,
       std::string("error names the reason for: ") + c.name + " (got " +
           error.format() + ")");
  }
}

}  // namespace

int main() {
  check_packet_fixture("tests/osl/fixtures/closure_packet_a.oso");
  check_global_ci_fixture("tests/osl/fixtures/closure_global_ci.oso");
  check_closure_param_fixture("tests/osl/fixtures/closure_param.oso");
  check_plan_role();
  check_closure_param_plan();
  check_background_env_plan();
  check_raytype_background_plan();
  check_raytype_transport();
  check_overflow();
  check_transport_render();
  check_diffuse_parity();
  check_microfacet_parity();
  check_anisotropic_microfacet();
  check_transmissive_microfacet();
  check_sheen_parity();
  check_diffuse_microfacet_mixture();
  check_layered_specular_parity();
  check_coloured_microfacet_sheen_mixture();
  check_multi_microfacet_mixture();
  check_thin_wall_diffuse_mixture();
  check_textured_closure_transport();
  check_delta_reflection();
  check_delta_refraction();
  check_delta_diffuse_mixture();
  check_thin_wall_delta_mixture();
  check_coat_parity();
  check_shadow_transparency();
  check_per_lane_count_masking();
  check_refusals();
  std::printf("osl_closure_smoke: %d checks\n", checks);
  return 0;
}
