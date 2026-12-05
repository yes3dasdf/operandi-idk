// tetopath — O4 surface-role Stage A gate (docs/design/29-osl-gpu-compiler.md O4,
// docs/design/29 §5.1).
//
// Hermetic: reads the committed hand-authored `.oso` fixture, builds the IR,
// emits the Stage A MSL, compiles it with the pinned Metal toolchain, and (when
// a device exists) dispatches `osl_shade_<hash>` over a hit-point corpus. The
// expected values are computed here from the fixture's arithmetic; this is the
// compiler gate, not the `osl_parity` oracle (real OSL is test-only and needs
// `TETOPATH_OSL_REFERENCE=1`). The slot -> Material copy is pinned through
// `apply_osl_surface`.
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
#include "tetopath/json.h"
#include "tetopath/material.h"
#include "tetopath/osl_surface.h"
#include "tetopath/shader_gpu.h"
#include "tetopath/vec.h"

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

void note(const std::string& what) { std::printf("osl_surface_smoke: %s\n", what.c_str()); }

std::string read_text(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return std::string();
  std::ostringstream buffer;
  buffer << file.rdbuf();
  return buffer.str();
}

void write_text(const std::string& path, const std::string& text) {
  std::ofstream file(path, std::ios::binary);
  ok(static_cast<bool>(file), "create " + path);
  file << text;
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

bool field_ok(double a, double b, double tol = 1e-6) {
  if (std::isfinite(a) != std::isfinite(b)) return false;
  if (!std::isfinite(a)) return true;
  return std::fabs(a - b) <= tol * std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

bool vec_ok(const Vec3& a, const Vec3& b, double tol = 1e-6) {
  return field_ok(a.x, b.x, tol) && field_ok(a.y, b.y, tol) &&
         field_ok(a.z, b.z, tol);
}

// The fixture's semantic parameter values. The byte layout is read from the
// manifest (`offset`/`bytes`, MSL alignment), so this test does not duplicate
// the emitter's packing rule.
struct StageAParams {
  float gain = 1.0f;
  float tint[3] = {0.8f, 0.5f, 0.2f};
  float rough = 0.4f;
};

int manifest_param_offset(const json::Value& manifest, const std::string& name) {
  const json::Value* params = manifest.at("params").get();
  if (!params || params->kind != json::Value::kArray) return -1;
  for (const auto& param : params->arr)
    if (param->s("name") == name) return int(param->d("offset"));
  return -1;
}

struct Expected {
  Vec3 albedo;
  double roughness;
  Vec3 f0;
  double transmission;
  Vec3 emission_color;
  double emission_weight;
};

Expected expected_for(const StageAParams& p, const GpuOslSurfaceSample& s) {
  const double ny = double(s.N[1]);
  const double v = double(s.v);
  const double u = double(s.u);
  Expected e;
  const Vec3 tint{p.tint[0], p.tint[1], p.tint[2]};
  const double shade = 0.5 + 0.5 * ny;
  e.albedo = {tint.x * shade * p.gain + 0.1 * s.P[0],
              tint.y * shade * p.gain + 0.1 * s.P[0],
              tint.z * shade * p.gain + 0.1 * s.P[0]};
  e.roughness = std::max(0.0, std::min(1.0, double(p.rough) + 0.25 * u));
  e.f0 = {0.04, 0.04, 0.04};
  e.transmission = 0.0;
  e.emission_color = {tint.x * v * 0.1, tint.y * v * 0.1, tint.z * v * 0.1};
  e.emission_weight = double(p.gain) * 0.5;
  return e;
}

void check_stage_a(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "stage_a_surface", "fixture is the Stage A surface shader");
  ok(program.instructions.size() == 17, "fixture has 17 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.shader_name == "stage_a_surface", "IR keeps the shader name");
  ok(module.params.size() == 3, "three input parameters");
  ok(module.outputs.size() == 6, "six Stage A output slots");
  ok(module.globals.size() == 4, "P, N, u, v globals are reflected");

  MslEmitOptions options;
  options.role = "surface";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit surface MSL: " + emit_error.format());

  ok(artifact.entry_name.rfind("osl_shade_", 0) == 0,
     "entry starts with osl_shade_");
  ok(artifact.entry_name.size() == std::string("osl_shade_").size() + 16,
     "entry carries a 16-digit content hash (got " + artifact.entry_name + ")");
  ok(artifact.params_struct.rfind("osl_params_", 0) == 0,
     "parameter struct is content-addressed");
  ok(artifact.result_struct == "OslSurface",
     "Stage A result uses the shared slot struct");
  ok(artifact.source.find("struct OslHit") != std::string::npos,
     "MSL declares the shared hit struct");
  ok(artifact.source.find("struct OslSurface") != std::string::npos,
     "MSL declares the shared slot struct");
  ok(artifact.source.find("constant " + artifact.params_struct +
                          " &params, OslHit hit") != std::string::npos,
     "entry takes the parameter block and hit payload");
  ok(artifact.source.find("const float3 N = hit.N;") != std::string::npos,
     "N is bound from the hit payload");
  ok(artifact.source.find("const float u = hit.u;") != std::string::npos,
     "u is bound from the hit payload");
  ok(artifact.source.find("const float v = hit.v;") != std::string::npos,
     "v is bound from the hit payload");
  ok(artifact.source.find("result.mask = 63u;") != std::string::npos,
     "all six slots are claimed");
  ok(artifact.source.find("stage_a_surface") == std::string::npos,
     "generated MSL does not embed the authoring name");

  std::string json_error;
  json::ValuePtr manifest = json::parse(artifact.manifest_json, &json_error);
  ok(manifest && manifest->is_object(), "manifest parses: " + json_error);
  ok(manifest && manifest->s("kind") == "osl_msl", "manifest kind");
  ok(manifest && manifest->s("role") == "surface", "manifest role is surface");
  ok(manifest && manifest->s("stage") == "A", "manifest declares Stage A");
  ok(manifest && manifest->s("entry") == artifact.entry_name,
     "manifest records the entry");
  ok(manifest && manifest->s("result_struct") == "OslSurface",
     "manifest records the shared result struct");
  ok(manifest && manifest->s("hit_struct") == "OslHit",
     "manifest records the shared hit struct");
  ok(manifest && manifest->d("slot_mask") == 63, "manifest records the slot mask");
  ok(manifest && manifest->d("closure_count") == 0, "manifest records no closures");
  ok(manifest && manifest->s("wave_key") == "osl@surface@f1_c3_f1@A",
     "Stage A wave key groups by the fixed result ABI (got " +
         (manifest ? manifest->s("wave_key") : std::string()) + ")");
  const json::Value* slots = manifest ? manifest->at("slots").get() : nullptr;
  ok(slots && slots->kind == json::Value::kArray && slots->arr.size() == 6,
     "manifest records six slot mappings");
  if (slots && slots->arr.size() == 6) {
    bool saw_albedo = false, saw_emission = false;
    for (const auto& slot : slots->arr) {
      if (slot->s("slot") == "albedo" && slot->s("output") == "albedo")
        saw_albedo = true;
      if (slot->s("slot") == "emission_color" &&
          slot->s("output") == "emissionColor")
        saw_emission = true;
    }
    ok(saw_albedo, "albedo is mapped by name");
    ok(saw_emission, "emissionColor is mapped by name");
  }
  const json::Value* params = manifest ? manifest->at("params").get() : nullptr;
  ok(params && params->kind == json::Value::kArray && params->arr.size() == 3,
     "manifest lists three parameters");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_surface", ec);
  write_text("build/osl_surface/stage_a.msl", artifact.source);
  write_text("build/osl_surface/stage_a.manifest.json", artifact.manifest_json);
  ok(metal_compile("build/osl_surface/stage_a.msl",
                   "build/osl_surface/stage_a.air"),
     "generated surface MSL compiles with the Metal toolchain");

  // Hit-point corpus: vary the position, normal and UV inputs the fixture
  // reads. Ng/I/time are still packed to exercise the full hit ABI.
  std::vector<GpuOslSurfaceSample> samples(64);
  const int side = 8;
  for (int i = 0; i < int(samples.size()); ++i) {
    GpuOslSurfaceSample& s = samples[size_t(i)];
    const float x = float(i % side) / float(side);
    const float y = float(i / side) / float(side);
    s.P[0] = x * 2.0f - 1.0f;
    s.P[1] = y * 2.0f - 1.0f;
    s.P[2] = 0.25f;
    s.N[0] = 0.0f;
    s.N[1] = y * 2.0f - 1.0f;
    s.N[2] = 0.0f;
    s.Ng[0] = 0.0f;
    s.Ng[1] = 1.0f;
    s.Ng[2] = 0.0f;
    s.I[0] = 0.0f;
    s.I[1] = 0.0f;
    s.I[2] = -1.0f;
    s.u = x;
    s.v = y;
    s.time = float(i) * 0.01f;
  }

  StageAParams packed;
  // Pack the `constant` block using the manifest offsets. The layout is
  // declaration order with MSL alignment: float gain @ 0, float3 tint @ 16,
  // float rough @ 32, block size 48 for this fixture.
  const int block_bytes = int(manifest->d("param_block_bytes"));
  ok(block_bytes == 48, "parameter block size follows MSL alignment (got " +
                            std::to_string(block_bytes) + ")");
  ok(manifest_param_offset(*manifest, "gain") == 0, "gain offset");
  ok(manifest_param_offset(*manifest, "tint") == 16, "tint offset");
  ok(manifest_param_offset(*manifest, "rough") == 32, "rough offset");
  std::vector<char> params_block(size_t(std::max(block_bytes, 4)), 0);
  const int gain_off = manifest_param_offset(*manifest, "gain");
  const int tint_off = manifest_param_offset(*manifest, "tint");
  const int rough_off = manifest_param_offset(*manifest, "rough");
  std::memcpy(params_block.data() + gain_off, &packed.gain, sizeof(float));
  std::memcpy(params_block.data() + tint_off, packed.tint, 3 * sizeof(float));
  std::memcpy(params_block.data() + rough_off, &packed.rough, sizeof(float));

  GpuOslSurfaceProgram gpu_program;
  gpu_program.source = artifact.source;
  gpu_program.entry_name = artifact.entry_name;
  gpu_program.params_struct = artifact.params_struct;
  gpu_program.result_struct = artifact.result_struct;
  gpu_program.token = artifact.entry_name.substr(
      std::string("osl_shade_").size());

  std::vector<OslSurfaceValues> values(samples.size());
  std::string gpu_error;
  GpuOslSurfaceTiming timing;
  const bool dispatched = gpu_osl_surface_eval(
      gpu_program, params_block.data(), params_block.size(), samples.data(),
      int(samples.size()), values.data(), &timing, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; GPU parity skipped (compile gate still ran)");
  } else {
    ok(dispatched, "GPU surface dispatch: " + gpu_error);
    for (size_t i = 0; i < samples.size(); ++i) {
      const Expected e = expected_for(packed, samples[i]);
      const OslSurfaceValues& v = values[i];
      ok(v.mask == kOslSurfaceAllSlots, "mask covers every Stage A slot");
      ok(vec_ok(v.albedo, e.albedo), "albedo parity");
      ok(field_ok(v.roughness, e.roughness), "roughness parity");
      ok(vec_ok(v.f0, e.f0), "f0 parity");
      ok(field_ok(v.transmission, e.transmission), "transmission parity");
      ok(vec_ok(v.emission_color, e.emission_color), "emission color parity");
      ok(field_ok(v.emission_weight, e.emission_weight),
         "emission weight parity");
    }
  }

  // Stage A writes Material slots; unwritten slots keep authored values.
  {
    PlanMaterial material;
    material.model = kMaterialSpecular;
    material.albedo = {0.1, 0.2, 0.3};
    material.roughness = 0.9;
    material.specular = 0.01;
    material.transmission = 0.75;
    material.emission_color = {0.0, 0.0, 0.0};
    material.emission_weight = 0.0;
    const OslSurfaceValues all = values.empty() ? OslSurfaceValues{} : values[0];
    OslSurfaceValues claimed = all;
    claimed.mask = kOslSurfaceAllSlots;
    claimed.albedo = {0.4, 0.5, 0.6};
    claimed.roughness = 0.25;
    claimed.f0 = {0.04, 0.04, 0.04};
    claimed.transmission = 0.5;
    claimed.emission_color = {1.0, 0.5, 0.0};
    claimed.emission_weight = 2.0;
    apply_osl_surface(claimed, &material);
    ok(vec_ok(material.albedo, {0.4, 0.5, 0.6}), "albedo slot copies");
    ok(field_ok(material.roughness, 0.25), "roughness slot copies");
    ok(field_ok(material.specular, 0.04), "f0 reduces to scalar specular");
    ok(field_ok(material.transmission, 0.5), "transmission slot copies");
    ok(vec_ok(material.emission_color, {1.0, 0.5, 0.0}),
       "emission color slot copies");
    ok(field_ok(material.emission_weight, 2.0), "emission weight slot copies");

    OslSurfaceValues partial;
    partial.mask = kOslSurfaceRoughness;
    partial.roughness = 0.1;
    partial.albedo = {9.0, 9.0, 9.0};
    partial.emission_weight = 9.0;
    apply_osl_surface(partial, &material);
    ok(field_ok(material.roughness, 0.1), "partial update writes its slot");
    ok(vec_ok(material.albedo, {0.4, 0.5, 0.6}),
       "partial update leaves unclaimed slots alone");
    ok(field_ok(material.emission_weight, 2.0),
       "partial update leaves emission alone");

    // A program that claims no slot must leave the fixed Material untouched:
    // the OSL path is opt-in per hit. PlanMaterial is not trivially copyable
    // (shared_ptr/string members), so compare the slots the copy could touch.
    const PlanMaterial before = material;
    OslSurfaceValues none;
    none.mask = 0;
    none.albedo = {9.0, 9.0, 9.0};
    none.roughness = 9.0;
    none.emission_weight = 9.0;
    apply_osl_surface(none, &material);
    const bool unchanged =
        material.model == before.model &&
        vec_ok(material.albedo, before.albedo) &&
        material.roughness == before.roughness &&
        material.specular == before.specular &&
        material.transmission == before.transmission &&
        vec_ok(material.emission_color, before.emission_color) &&
        material.emission_weight == before.emission_weight &&
        material.texture.kind == before.texture.kind &&
        material.roughness_texture.kind == before.roughness_texture.kind &&
        material.specular_texture.kind == before.specular_texture.kind &&
        material.osl_program == before.osl_program &&
        material.osl == before.osl;
    ok(unchanged, "an empty Stage A mask leaves the material unchanged");
  }
}

// O2 attribute service (docs/design/29 §3, O2): `getattribute`, `isconnected`
// and `isconstant`. The pinned `oslc` keeps all three as runtime ops at `-O0`
// and `-O1`; the emitter answers the closed set and the GPU dispatch pins the
// result.
void check_attribute_probe(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "attribute_probe", "fixture is the attribute probe");
  ok(program.instructions.size() == 49, "attribute probe has 49 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.params.size() == 1, "one input parameter (gain)");
  ok(module.outputs.size() == 3, "three Stage A output slots");
  ok(module.globals.size() == 0,
     "the probe reads no globals; s/t come from getattribute");

  MslEmitOptions options;
  options.role = "surface";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit attribute probe MSL: " + emit_error.format());

  // Standard userdata names map onto the hit payload, not onto globals.
  ok(artifact.source.find("sval = hit.u;") != std::string::npos,
     "getattribute(\"s\") reads hit.u");
  ok(artifact.source.find("tval = hit.v;") != std::string::npos,
     "getattribute(\"t\") reads hit.v");
  ok(artifact.source.find("version = 11503;") != std::string::npos,
     "getattribute(\"osl:version\") reports the pinned language version");
  // A type-mismatched lookup is a miss: ok=0 and the destination is untouched.
  ok(artifact.source.find("ok_wrong = 0;") != std::string::npos,
     "type-mismatched getattribute returns 0");
  ok(artifact.source.find("wrong = 11503") == std::string::npos,
     "type-mismatched getattribute leaves the destination untouched");
  // An absent renderer attribute is a miss, not a compile error.
  ok(artifact.source.find("ok_missing = 0;") != std::string::npos,
     "unknown renderer attribute returns 0");
  // Predicates: no groups are connected; only `.oso` const symbols are known.
  ok(artifact.source.find("connected = 0;") != std::string::npos,
     "isconnected() reports no shader-group connection");
  ok(artifact.source.find("const_literal = 1;") != std::string::npos,
     "isconstant() recognises a const symbol");
  ok(artifact.source.find("const_param = 0;") != std::string::npos,
     "isconstant() does not claim a parameter is constant");
  ok(artifact.source.find("result.mask = 7u;") != std::string::npos,
     "albedo, roughness and f0 are the only claimed slots");
  ok(artifact.source.find("camera:") == std::string::npos,
     "supported names leave no camera lookup in the MSL");

  std::string json_error;
  json::ValuePtr manifest = json::parse(artifact.manifest_json, &json_error);
  ok(manifest && manifest->is_object(), "manifest parses: " + json_error);
  ok(manifest && manifest->d("slot_mask") == 7, "manifest records slot mask 7");
  ok(manifest && manifest->d("closure_count") == 0,
     "the probe declares no closures");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_surface", ec);
  write_text("build/osl_surface/attribute_probe.msl", artifact.source);
  ok(metal_compile("build/osl_surface/attribute_probe.msl",
                   "build/osl_surface/attribute_probe.air"),
     "generated attribute probe MSL compiles with the Metal toolchain");

  // Hit corpus: u/v drive the s/t lookups; P/N/I keep the full hit ABI packed.
  std::vector<GpuOslSurfaceSample> samples(16);
  for (int i = 0; i < int(samples.size()); ++i) {
    GpuOslSurfaceSample& s = samples[size_t(i)];
    const float x = float(i % 4) / 4.0f;
    const float y = float(i / 4) / 4.0f;
    s.P[0] = x;
    s.P[1] = y;
    s.P[2] = 0.5f;
    s.N[0] = 0.0f;
    s.N[1] = 1.0f;
    s.N[2] = 0.0f;
    s.Ng[0] = 0.0f;
    s.Ng[1] = 1.0f;
    s.Ng[2] = 0.0f;
    s.I[0] = 0.0f;
    s.I[1] = 0.0f;
    s.I[2] = -1.0f;
    s.u = x;
    s.v = y;
    s.time = float(i) * 0.01f;
  }

  // Pack the `constant` block from the manifest layout, like the Stage A gate.
  const int block_bytes = int(manifest->d("param_block_bytes"));
  const int gain_off = manifest_param_offset(*manifest, "gain");
  ok(gain_off == 0, "gain offset");
  ok(block_bytes >= 4, "parameter block holds the gain");
  const float gain = 1.0f;
  std::vector<char> params_block(size_t(std::max(block_bytes, 4)), 0);
  std::memcpy(params_block.data() + gain_off, &gain, sizeof(float));

  GpuOslSurfaceProgram gpu_program;
  gpu_program.source = artifact.source;
  gpu_program.entry_name = artifact.entry_name;
  gpu_program.params_struct = artifact.params_struct;
  gpu_program.result_struct = artifact.result_struct;
  gpu_program.token = artifact.entry_name.substr(
      std::string("osl_shade_").size());

  std::vector<OslSurfaceValues> values(samples.size());
  std::string gpu_error;
  GpuOslSurfaceTiming timing;
  const bool dispatched = gpu_osl_surface_eval(
      gpu_program, params_block.data(), params_block.size(), samples.data(),
      int(samples.size()), values.data(), &timing, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; attribute GPU parity skipped (compile gate ran)");
    return;
  }
  ok(dispatched, "GPU attribute dispatch: " + gpu_error);
  for (size_t i = 0; i < samples.size(); ++i) {
    const GpuOslSurfaceSample& s = samples[i];
    const OslSurfaceValues& v = values[i];
    ok(v.mask == 7, "attribute probe claims albedo|roughness|f0");
    ok(vec_ok(v.albedo, {double(s.u), double(s.v), 1.0}),
       "getattribute(\"s\"/\"t\") parity");
    // 0.25 + 0.1*isconstant(0.5) + 0.01*isconstant(gain) +
    // 0.001*isconnected(gain) + 0.0001*(version-11503) +
    // 0.00001*wrong + 0.000001*missing.
    const double roughness =
        0.25 + 0.1 + 0.0 + 0.0 + 0.0 + 0.00001 * 0.25 + 0.000001 * 7.0;
    ok(field_ok(v.roughness, roughness), "attribute predicate parity");
    ok(vec_ok(v.f0, {0.02, 0.0, 0.0}),
       "getattribute miss codes reach the shader");
  }
}

void check_space_transform_probe(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "space_transform_probe",
     "fixture is the named-space transform probe");
  ok(program.instructions.size() == 50,
     "space transform probe has 50 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.outputs.size() == 3, "three Stage A output slots");

  MslEmitOptions options;
  options.role = "surface";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit named-space transform probe MSL: " + emit_error.format());

  ok(artifact.source.find("inline float4x4 osl_space_matrix(") !=
         std::string::npos,
     "the named-space matrix helper is included");
  ok(artifact.source.find("osl_space_inverse_matrix(") != std::string::npos,
     "object→world and camera→world use the affine inverse");
  ok(artifact.source.find("hit.w2o0") != std::string::npos,
     "object-space rows come from the hit payload");
  ok(artifact.source.find("hit.w2c0") != std::string::npos,
     "camera-space rows come from the hit payload");
  ok(artifact.source.find(
         "osl_transform_normal(osl_space_matrix(hit.w2c0, hit.w2c1, "
         "hit.w2c2) * osl_space_inverse_matrix(hit.w2o0, hit.w2o1, "
         "hit.w2o2),") != std::string::npos,
     "object→camera normals compose one from→to matrix");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_surface", ec);
  write_text("build/osl_surface/space_transform_probe.msl", artifact.source);
  ok(metal_compile("build/osl_surface/space_transform_probe.msl",
                   "build/osl_surface/space_transform_probe.air"),
     "generated named-space transform MSL compiles with the Metal toolchain");

  // A non-uniform world→object map (translation + scale) and an axis-swapped
  // camera view. The two maps together make every named-space edge distinct:
  // object→world is the inverse of w2o, world→camera rotates into the view,
  // and camera→world must return exactly the intermediate world point.
  Mat3x4 w2o;
  w2o.m[0] = 0.5;  w2o.m[1] = 0.0;  w2o.m[2] = 0.0;  w2o.m[3] = 1.0;
  w2o.m[4] = 0.0;  w2o.m[5] = 2.0;  w2o.m[6] = 0.0;  w2o.m[7] = -0.5;
  w2o.m[8] = 0.0;  w2o.m[9] = 0.0;  w2o.m[10] = 0.25; w2o.m[11] = 0.75;
  Mat3x4 w2c;
  w2c.m[0] = 0.0;  w2c.m[1] = 1.0;  w2c.m[2] = 0.0;  w2c.m[3] = -2.0;
  w2c.m[4] = 0.0;  w2c.m[5] = 0.0;  w2c.m[6] = 1.0;  w2c.m[7] = -3.0;
  w2c.m[8] = -1.0; w2c.m[9] = 0.0;  w2c.m[10] = 0.0; w2c.m[11] = 1.0;
  const Mat3x4 o2w = w2o.inverse();
  const Mat3x4 c2w = w2c.inverse();

  const auto normal_of = [](const Mat3x4& m, const Vec3& n) -> Vec3 {
    const Mat3x4 inv = m.inverse();
    return {inv.m[0] * n.x + inv.m[4] * n.y + inv.m[8] * n.z,
            inv.m[1] * n.x + inv.m[5] * n.y + inv.m[9] * n.z,
            inv.m[2] * n.x + inv.m[6] * n.y + inv.m[10] * n.z};
  };
  // `compose(a, b)` maps with `a` then `b`: in the Mat3x4 `point()`
  // convention q = b.point(a.point(p)), so linear = B·A and
  // translation = B·t_a + t_b. This is the composed map OSL's single
  // from→to matrix represents.
  const auto compose = [](const Mat3x4& a, const Mat3x4& b) -> Mat3x4 {
    Mat3x4 out;
    for (int i = 0; i < 3; ++i) {
      for (int j = 0; j < 3; ++j) {
        out.m[i * 4 + j] = b.m[i * 4] * a.m[j] +
                           b.m[i * 4 + 1] * a.m[4 + j] +
                           b.m[i * 4 + 2] * a.m[8 + j];
      }
      out.m[i * 4 + 3] = b.m[i * 4] * a.m[3] +
                         b.m[i * 4 + 1] * a.m[7] +
                         b.m[i * 4 + 2] * a.m[11] + b.m[i * 4 + 3];
    }
    return out;
  };
  const Mat3x4 o2c = compose(o2w, w2c);
  const Mat3x4 c2o = compose(c2w, w2o);

  std::vector<GpuOslSurfaceSample> samples(12);
  for (int i = 0; i < int(samples.size()); ++i) {
    GpuOslSurfaceSample& s = samples[size_t(i)];
    s.P[0] = -0.5f + 0.2f * float(i % 5);
    s.P[1] = 0.25f + 0.3f * float(i / 4);
    s.P[2] = -1.0f + 0.5f * float(i % 4);
    s.N[0] = 0.2f * float(i % 3) - 0.2f;
    s.N[1] = 1.0f;
    s.N[2] = 0.1f * float(i % 2);
    s.Ng[0] = s.N[0];
    s.Ng[1] = s.N[1];
    s.Ng[2] = s.N[2];
    s.I[0] = -0.3f + 0.1f * float(i);
    s.I[1] = 0.4f - 0.05f * float(i);
    s.I[2] = 0.9f;
    s.u = 0.0f;
    s.v = 0.0f;
    s.time = 0.0f;
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 4; ++c) {
        s.world_to_object[r][c] = float(w2o.m[r * 4 + c]);
        s.world_to_camera[r][c] = float(w2c.m[r * 4 + c]);
      }
    }
  }

  GpuOslSurfaceProgram gpu_program;
  gpu_program.source = artifact.source;
  gpu_program.entry_name = artifact.entry_name;
  gpu_program.params_struct = artifact.params_struct;
  gpu_program.result_struct = artifact.result_struct;
  gpu_program.token = artifact.entry_name.substr(
      std::string("osl_shade_").size());

  std::vector<OslSurfaceValues> values(samples.size());
  std::string gpu_error;
  GpuOslSurfaceTiming timing;
  const bool dispatched = gpu_osl_surface_eval(
      gpu_program, nullptr, 0, samples.data(), int(samples.size()),
      values.data(), &timing, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; named-space GPU parity skipped (compile gate ran)");
    return;
  }
  ok(dispatched, "GPU named-space transform dispatch: " + gpu_error);
  for (size_t i = 0; i < samples.size(); ++i) {
    const GpuOslSurfaceSample& s = samples[i];
    const OslSurfaceValues& v = values[i];
    const Vec3 p{double(s.P[0]), double(s.P[1]), double(s.P[2])};
    const Vec3 w = o2w.point(p);   // transform("world", P)
    const Vec3 o = w2o.point(w);   // transform("world", "object", w) == P
    const Vec3 c = o2c.point(p);   // transform("object", "camera", P)
    const Vec3 poc = c2o.point(c); // transform("camera", "object", c) == P
    const Vec3 cw = c2w.point(c);  // transform("camera", "world", c)
    ok(vec_ok(o, p, 1e-6), "world→object recovers P");
    ok(vec_ok(poc, p, 1e-5), "camera→object recovers P");
    const Vec3 d = o2w.vector(
        {double(s.I[0]), double(s.I[1]), double(s.I[2])});
    const Vec3 n = normal_of(
        o2w, {double(s.N[0]), double(s.N[1]), double(s.N[2])});
    const Vec3 ncam = normal_of(
        o2c, {double(s.N[0]), double(s.N[1]), double(s.N[2])});
    const Vec3 nco = normal_of(c2o, ncam);
    const double length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    const double roughness =
        std::max(0.0, std::min(1.0, length * 0.1 + std::fabs(n.y) * 0.2 +
                                     std::fabs(ncam.z) * 0.3));
    const Vec3 albedo{w.x * 0.25 + c.x * 0.75,
                      o.y * 0.25 + c.z * 0.75,
                      poc.z * 0.25 + cw.y * 0.75};
    const Vec3 f0{w.x * 0.05, o.y * 0.05, cw.z * 0.05 + nco.y * 0.02};

    ok(v.mask == 7, "named-space probe claims albedo|roughness|f0");
    ok(vec_ok(v.albedo, albedo, 1e-5), "object→world / camera parity");
    ok(field_ok(v.roughness, roughness, 1e-5),
       "named-space vector and composed-normal parity");
    ok(vec_ok(v.f0, f0, 1e-5), "camera→object normal round trip parity");
  }
}

// OSL 1.15.3.0 splineimpl.h transcription used as this gate's independent
// reference. The runtime under test evaluates the same basis matrices in MSL
// floats; this reference stays in doubles.
int spline_step(int basis) { return basis == 1 ? 3 : (basis == 3 ? 2 : 1); }

void spline_coeffs(int basis, const double p[4], double c[4]) {
  static const double catmull[4][4] = {
      {-0.5, 1.5, -1.5, 0.5},
      {1.0, -2.5, 2.0, -0.5},
      {-0.5, 0.0, 0.5, 0.0},
      {0.0, 1.0, 0.0, 0.0}};
  static const double bezier[4][4] = {
      {-1.0, 3.0, -3.0, 1.0},
      {3.0, -6.0, 3.0, 0.0},
      {-3.0, 3.0, 0.0, 0.0},
      {1.0, 0.0, 0.0, 0.0}};
  static const double bspline[4][4] = {
      {-1.0 / 6.0, 3.0 / 6.0, -3.0 / 6.0, 1.0 / 6.0},
      {3.0 / 6.0, -6.0 / 6.0, 3.0 / 6.0, 0.0},
      {-3.0 / 6.0, 0.0, 3.0 / 6.0, 0.0},
      {1.0 / 6.0, 4.0 / 6.0, 1.0 / 6.0, 0.0}};
  static const double hermite[4][4] = {
      {2.0, 1.0, -2.0, 1.0},
      {-3.0, -2.0, 3.0, -1.0},
      {0.0, 1.0, 0.0, 0.0},
      {1.0, 0.0, 0.0, 0.0}};
  static const double linear[4][4] = {
      {0.0, 0.0, 0.0, 0.0},
      {0.0, 0.0, 0.0, 0.0},
      {0.0, -1.0, 1.0, 0.0},
      {0.0, 1.0, 0.0, 0.0}};
  const double(*b)[4] = linear;
  if (basis == 0) b = catmull;
  if (basis == 1) b = bezier;
  if (basis == 2) b = bspline;
  if (basis == 3) b = hermite;
  for (int k = 0; k < 4; ++k)
    c[k] = b[k][0] * p[0] + b[k][1] * p[1] + b[k][2] * p[2] +
           b[k][3] * p[3];
}

double spline_horner(const double c[4], double x) {
  return ((c[0] * x + c[1]) * x + c[2]) * x + c[3];
}

double spline_eval_f(int basis, double x, int count, const double* knots) {
  const int step = spline_step(basis);
  const int nsegs = ((count - 4) / step) + 1;
  double xx = std::max(0.0, std::min(1.0, x)) * double(nsegs);
  int seg = int(xx);
  seg = std::max(0, std::min(nsegs - 1, seg));
  if (basis == 5) return knots[seg + 1];
  xx -= double(seg);
  const int s = seg * step;
  const double p[4] = {knots[s], knots[s + 1], knots[s + 2], knots[s + 3]};
  double c[4];
  spline_coeffs(basis, p, c);
  return spline_horner(c, xx);
}

double spline_invert(int basis, double y, int count, const double* knots,
                     double x0, double x1, bool* brack) {
  double v0 = spline_eval_f(basis, x0, count, knots);
  double v1 = spline_eval_f(basis, x1, count, knots);
  double x = x0;
  const bool increasing = v0 < v1;
  const double vmin = increasing ? v0 : v1;
  const double vmax = increasing ? v1 : v0;
  *brack = y >= vmin && y <= vmax;
  if (!*brack) return ((y < vmin) == increasing) ? x0 : x1;
  if (std::fabs(v0 - v1) < 1e-6) return x;
  const int maxiters = 32;
  const int rfiters = (3 * maxiters) / 4;
  for (int iters = 0; iters < maxiters; ++iters) {
    double t;
    if (iters < rfiters) {
      t = (y - v0) / (v1 - v0);
      if (t <= 0.0 || t >= 1.0) t = 0.5;
    } else {
      t = 0.5;
    }
    x = x0 + (x1 - x0) * t;
    const double v = spline_eval_f(basis, x, count, knots);
    if ((v < y) == increasing) {
      x0 = x;
      v0 = v;
    } else {
      x1 = x;
      v1 = v;
    }
    if (std::fabs(x1 - x0) < 1e-6 || std::fabs(v - y) < 1e-6) return x;
  }
  return x;
}

double spline_inverse(int basis, double y, int count, const double* knots) {
  const int step = spline_step(basis);
  const int lowindex = step == 1 ? 1 : 0;
  const int highindex = step == 1 ? count - 2 : count - 1;
  const bool increasing = knots[1] < knots[count - 2];
  if (increasing) {
    if (y <= knots[lowindex]) return 0.0;
    if (y >= knots[highindex]) return 1.0;
  } else {
    if (y >= knots[lowindex]) return 0.0;
    if (y <= knots[highindex]) return 1.0;
  }
  const int nsegs = ((count - 4) / step) + 1;
  const double nseginv = 1.0 / double(nsegs);
  double r0 = 0.0;
  double x = 0.0;
  for (int s = 0; s < nsegs; ++s) {
    const double r1 = nseginv * double(s + 1);
    bool brack = false;
    x = spline_invert(basis, y, count, knots, r0, r1, &brack);
    if (brack) return x;
    r0 = r1;
  }
  return x;
}

void check_spline_probe(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "spline_probe", "fixture is the spline probe");
  ok(program.instructions.size() == 49, "spline probe has 49 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.outputs.size() == 3, "three Stage A output slots");

  MslEmitOptions options;
  options.role = "surface";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit spline probe MSL: " + emit_error.format());

  ok(artifact.source.find("inline float osl_spline_f(") != std::string::npos,
     "the scalar spline helper is included");
  ok(artifact.source.find("inline float3 osl_spline_v(") != std::string::npos,
     "the three-component spline helper is included");
  ok(artifact.source.find("inline float osl_splineinverse_f(") !=
         std::string::npos,
     "the splineinverse helper is included");
  ok(artifact.source.find("osl_spline_f(4, x, 5, fk)") != std::string::npos,
     "the linear basis and knot count are compile-time constants");
  ok(artifact.source.find("osl_spline_f(5, x, 5, fk)") != std::string::npos,
     "the constant basis lowers to the knot pick");
  ok(artifact.source.find("osl_spline_v(0, x, 5, ck)") != std::string::npos,
     "the colour spline uses the triple helper");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_surface", ec);
  write_text("build/osl_surface/spline_probe.msl", artifact.source);
  ok(metal_compile("build/osl_surface/spline_probe.msl",
                   "build/osl_surface/spline_probe.air"),
     "generated spline MSL compiles with the Metal toolchain");

  static const float us[16] = {0.0f,  0.03f, 0.1f,  0.25f, 0.3f,  0.5f,
                               0.55f, 0.7f,  0.75f, 0.8f,  0.9f,  0.999f,
                               1.0f,  0.42f, 0.62f, 0.37f};
  static const float vs[16] = {0.0f, 0.1f,  0.5f,  0.9f,  1.0f,  0.25f,
                               0.75f, 0.33f, 0.66f, 0.2f,  0.8f,  0.4f,
                               0.6f, 0.05f, 0.95f, 0.5f};

  std::vector<GpuOslSurfaceSample> samples(16);
  for (size_t i = 0; i < samples.size(); ++i) {
    GpuOslSurfaceSample& s = samples[i];
    s.P[0] = 0.0f;
    s.P[1] = 0.0f;
    s.P[2] = 0.0f;
    s.N[1] = 1.0f;
    s.Ng[1] = 1.0f;
    s.u = us[i];
    s.v = vs[i];
  }

  GpuOslSurfaceProgram gpu_program;
  gpu_program.source = artifact.source;
  gpu_program.entry_name = artifact.entry_name;
  gpu_program.params_struct = artifact.params_struct;
  gpu_program.result_struct = artifact.result_struct;
  gpu_program.token = artifact.entry_name.substr(
      std::string("osl_shade_").size());

  std::vector<OslSurfaceValues> values(samples.size());
  std::string gpu_error;
  GpuOslSurfaceTiming timing;
  const bool dispatched = gpu_osl_surface_eval(
      gpu_program, nullptr, 0, samples.data(), int(samples.size()),
      values.data(), &timing, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; spline GPU parity skipped (compile gate ran)");
    return;
  }
  ok(dispatched, "GPU spline dispatch: " + gpu_error);

  for (size_t i = 0; i < samples.size(); ++i) {
    const GpuOslSurfaceSample& s = samples[i];
    const OslSurfaceValues& v = values[i];
    const double x = double(s.u);
    const double soft = double(s.v);

    double fk[5] = {0.0, soft, 1.0, 1.0 - soft, 0.0};
    double mk[5] = {0.0, 0.25, 0.5, 0.75, 1.0};
    Vec3 ck[5] = {{0.0, 0.0, 0.0},
                  {1.0, 0.0, 0.0},
                  {0.0, 1.0, 0.0},
                  {0.0, 0.0, 1.0},
                  {1.0, 1.0, 1.0}};

    const double lin = spline_eval_f(4, x, 5, fk);
    const double cat = spline_eval_f(0, x, 5, fk);
    const double bez = spline_eval_f(1, x, 5, fk);
    const double bsp = spline_eval_f(2, x, 5, fk);
    const double herm = spline_eval_f(3, x, 5, fk);
    const double con = spline_eval_f(5, x, 5, fk);
    const double inv = spline_inverse(4, x, 5, mk);
    const double invc = spline_inverse(0, x, 5, mk);

    // `spline_eval_f` walks a packed scalar array, so evaluate the colour
    // knots through one per-component copy rather than the address of a
    // single component inside the Vec3 array.
    double kx[5], ky[5], kz[5];
    for (int k = 0; k < 5; ++k) {
      kx[k] = ck[k].x;
      ky[k] = ck[k].y;
      kz[k] = ck[k].z;
    }
    const Vec3 cc{spline_eval_f(0, x, 5, kx), spline_eval_f(0, x, 5, ky),
                  spline_eval_f(0, x, 5, kz)};

    const Vec3 albedo{cc.x * 0.6 + lin * 0.4, cc.y * 0.6 + cat * 0.4,
                      cc.z * 0.6 + bez * 0.4};
    const double roughness =
        std::max(0.0, std::min(1.0, bsp * 0.5 + herm * 0.3 + con * 0.1 +
                                         inv * 0.1));
    const Vec3 f0{invc, lin * cat, bez * bsp};

    ok(v.mask == 7, "spline probe claims albedo|roughness|f0");
    ok(vec_ok(v.albedo, albedo, 2e-5), "spline basis parity");
    ok(field_ok(v.roughness, roughness, 2e-5),
       "spline constant-basis and splineinverse parity");
    ok(vec_ok(v.f0, f0, 2e-5), "splineinverse and knot-window parity");
  }
}

void check_printf_probe(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "printf_probe", "fixture is the printf probe");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build printf IR: " + ir_error.format());

  MslEmitOptions options;
  options.role = "surface";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit printf MSL: " + emit_error.format());
  ok(artifact.print_sites.size() == 3, "three printf sites reflected");
  ok(artifact.source.find("osl_print_reserve(osl_print_ring)") !=
         std::string::npos,
     "typed entry records into the debug ring");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_surface", ec);
  write_text("build/osl_surface/printf_probe.msl", artifact.source);
  ok(metal_compile("build/osl_surface/printf_probe.msl",
                   "build/osl_surface/printf_probe.air"),
     "generated printf MSL compiles with the Metal toolchain");

  // Pack the parameter block from the reflected manifest: the fixture's only
  // input is `gain`, but the block still carries the emitter's inert pad.
  std::string json_error;
  json::ValuePtr manifest = json::parse(artifact.manifest_json, &json_error);
  ok(manifest != nullptr, "printf manifest parses: " + json_error);
  const int block_bytes =
      manifest ? int(manifest->d("param_block_bytes")) : 0;
  ok(block_bytes >= 4 && block_bytes % 4 == 0,
     "printf parameter block is word aligned (got " +
         std::to_string(block_bytes) + ")");
  int gain_offset = -1;
  if (manifest) {
    const json::ValuePtr params = manifest->at("params");
    if (params) {
      for (const json::ValuePtr& param : params->arr) {
        if (param->s("name") == "gain")
          gain_offset = int(param->d("offset"));
      }
    }
  }
  ok(gain_offset >= 0, "printf manifest reflects the gain offset");
  std::vector<char> params_block(size_t(std::max(block_bytes, 4)), 0);
  const float gain = 2.5f;
  if (gain_offset >= 0)
    std::memcpy(params_block.data() + gain_offset, &gain, sizeof(gain));

  GpuOslSurfaceSample sample{};
  sample.P[0] = 0.1f;
  sample.P[1] = 0.2f;
  sample.P[2] = 0.3f;
  sample.N[1] = 1.0f;
  sample.Ng[1] = 1.0f;
  sample.I[2] = -1.0f;

  GpuOslSurfaceProgram gpu_program;
  gpu_program.source = artifact.source;
  gpu_program.entry_name = artifact.entry_name;
  gpu_program.params_struct = artifact.params_struct;
  gpu_program.result_struct = artifact.result_struct;
  gpu_program.token = artifact.entry_name.substr(
      std::string("osl_shade_").size());
  gpu_program.print_sites = artifact.print_sites;

  OslSurfaceValues value;
  GpuOslPrintResult prints;
  std::string gpu_error;
  GpuOslSurfaceTiming timing;
  const bool dispatched = gpu_osl_surface_eval(
      gpu_program, params_block.data(), params_block.size(), &sample, 1,
      &value, &timing, &gpu_error, &prints);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; printf ring GPU readback skipped");
    return;
  }
  ok(dispatched, "GPU printf dispatch: " + gpu_error);
  ok(value.mask == 1, "printf probe writes only albedo");
  ok(vec_ok(value.albedo, Vec3{gain, 0.0, 0.0}, 2e-5),
     "printf probe output is unaffected by the debug ring");
  ok(prints.overflow == 0, "printf ring did not overflow");
  ok(prints.lines.size() == 3,
     "printf ring has three records (got " +
         std::to_string(prints.lines.size()) + ")");
  if (prints.lines.size() == 3) {
    ok(prints.lines[0] == "gain=2.500000 int=7\n",
       "scalar printf formatting: " + prints.lines[0]);
    ok(prints.lines[1] == "tint=1.000000 2.000000 3.000000 label=ok\n",
       "aggregate and string expansion: " + prints.lines[1]);
    ok(prints.lines[2] == "plain % done\n",
       "literal percent formatting: " + prints.lines[2]);
  }
}

void check_transform_probe(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "transform_probe", "fixture is the transform probe");
  ok(program.instructions.size() == 27, "transform probe has 27 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.params.size() == 0, "the probe has no input parameters");
  ok(module.outputs.size() == 3, "three Stage A output slots");
  ok(module.globals.size() == 3, "P, I and N are the only globals");

  MslEmitOptions options;
  options.role = "surface";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit transform probe MSL: " + emit_error.format());

  ok(artifact.source.find("inline float3 osl_transform_point(") !=
         std::string::npos,
     "the matrix runtime is included for a point transform");
  ok(artifact.source.find("osl_transform_point(") != std::string::npos,
     "transform(point) uses the homogeneous point helper");
  ok(artifact.source.find("osl_transform_vector(") != std::string::npos,
     "transform(vector) uses the direction helper");
  ok(artifact.source.find("osl_transform_normal(") != std::string::npos,
     "transform(normal) uses the inverse-transpose helper");
  ok(artifact.source.find("float4(0.0f, 0.0f, 0.0f, ") != std::string::npos,
     "matrix(float) emits the diagonal constructor");

  std::string json_error;
  json::ValuePtr manifest = json::parse(artifact.manifest_json, &json_error);
  ok(manifest && manifest->is_object(), "manifest parses: " + json_error);
  ok(manifest && manifest->d("slot_mask") == 7,
     "manifest records slot mask 7");
  ok(manifest && manifest->d("param_block_bytes") == 4,
     "the parameterless probe keeps the inert pad member");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_surface", ec);
  write_text("build/osl_surface/transform_probe.msl", artifact.source);
  ok(metal_compile("build/osl_surface/transform_probe.msl",
                   "build/osl_surface/transform_probe.air"),
     "generated transform probe MSL compiles with the Metal toolchain");

  // Hit corpus: the shear makes the point/vector/normal cases distinct, and
  // I/N vary so a transposed or non-inverse-transposed matrix would diverge.
  std::vector<GpuOslSurfaceSample> samples(16);
  for (int i = 0; i < int(samples.size()); ++i) {
    GpuOslSurfaceSample& s = samples[size_t(i)];
    s.P[0] = -1.0f + 0.25f * float(i % 5);
    s.P[1] = -0.75f + 0.5f * float(i / 4);
    s.P[2] = 0.2f * float(i) - 1.0f;
    s.N[0] = 0.3f * float(i % 3) - 0.3f;
    s.N[1] = 1.0f + 0.1f * float(i % 4);
    s.N[2] = 0.2f - 0.05f * float(i % 3);
    s.Ng[0] = s.N[0];
    s.Ng[1] = s.N[1];
    s.Ng[2] = s.N[2];
    s.I[0] = 0.1f * float(i) - 0.7f;
    s.I[1] = -0.4f + 0.05f * float(i);
    s.I[2] = 1.0f;
    s.u = 0.0f;
    s.v = 0.0f;
    s.time = 0.01f * float(i);
  }

  GpuOslSurfaceProgram gpu_program;
  gpu_program.source = artifact.source;
  gpu_program.entry_name = artifact.entry_name;
  gpu_program.params_struct = artifact.params_struct;
  gpu_program.result_struct = artifact.result_struct;
  gpu_program.token = artifact.entry_name.substr(
      std::string("osl_shade_").size());

  std::vector<OslSurfaceValues> values(samples.size());
  std::string gpu_error;
  GpuOslSurfaceTiming timing;
  const bool dispatched = gpu_osl_surface_eval(
      gpu_program, nullptr, 0, samples.data(), int(samples.size()),
      values.data(), &timing, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; transform GPU parity skipped (compile gate ran)");
    return;
  }
  ok(dispatched, "GPU transform dispatch: " + gpu_error);
  for (size_t i = 0; i < samples.size(); ++i) {
    const GpuOslSurfaceSample& s = samples[i];
    const OslSurfaceValues& v = values[i];
    const double x = double(s.P[0]);
    const double y = double(s.P[1]);
    const double z = double(s.P[2]);
    // p' = p * M with OSL's row-major literal and the homogeneous divide
    // (w = 1 here): q = (x + 0.25, 0.5x + y - 0.5, z + 0.75).
    const Vec3 q{x + 0.25, 0.5 * x + y - 0.5, z + 0.75};
    // Directions ignore the last row: d = (Ix, 0.5Ix + Iy, Iz).
    const double ix = double(s.I[0]);
    const double iy = double(s.I[1]);
    const double iz = double(s.I[2]);
    const Vec3 d{ix, 0.5 * ix + iy, iz};
    // Normals use the inverse transpose of the linear part:
    // n = (Nx - 0.5Ny, Ny, Nz).
    const double nx = double(s.N[0]);
    const double ny = double(s.N[1]);
    const double nz = double(s.N[2]);
    const Vec3 n{nx - 0.5 * ny, ny, nz};
    const double length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    const double roughness =
        std::max(0.0, std::min(1.0, length * 0.5 + std::fabs(n.y) * 0.25));
    // matrix(2.0) is the 2 on every diagonal entry, so the homogeneous divide
    // cancels the scale: scaled = P, and f0 = 0.05 * P.
    const Vec3 f0{0.05 * x, 0.05 * y, 0.05 * z};

    ok(v.mask == 7, "transform probe claims albedo|roughness|f0");
    ok(vec_ok(v.albedo, q), "transform(point) parity");
    ok(field_ok(v.roughness, roughness), "transform(vector/normal) parity");
    ok(vec_ok(v.f0, f0), "matrix(float) diagonal and homogeneous divide");
  }

  // transpose()/determinant() share the matrix runtime; emit a small inline
  // program so the lowering is pinned independently of the fixture.
  {
    Program helper_program;
    ParseError helper_parse;
    ok(parse_oso("OpenShadingLanguage 1.00\nshader matrix_helpers\n"
                 "oparam float roughness 0\n"
                 "local matrix A\n"
                 "local matrix B\n"
                 "local float d\n"
                 "const float $one 1\n"
                 "code ___main___\n"
                 "\tmatrix\t\tA $one $one $one $one $one $one $one $one "
                 "$one $one $one $one $one $one $one $one\n"
                 "\ttranspose\tB A\n"
                 "\tdeterminant\td B\n"
                 "\tassign\t\troughness d\n"
                 "\tend\n",
                 &helper_program, &helper_parse),
       "matrix helper shader parses: " + helper_parse.format());
    ir::Module helper_module;
    ir::IrError helper_ir;
    ok(ir::build_ir(helper_program, &helper_module, &helper_ir),
       "matrix helper IR builds: " + helper_ir.format());
    MslArtifact helper_artifact;
    MslError helper_error;
    MslEmitOptions helper_options;
    helper_options.role = "surface";
    ok(emit_msl(helper_module, helper_options, &helper_artifact, &helper_error),
       "emit matrix helper MSL: " + helper_error.format());
    ok(helper_artifact.source.find("= transpose(") != std::string::npos,
       "transpose() lowers to the MSL matrix transpose");
    ok(helper_artifact.source.find("= determinant(") != std::string::npos,
       "determinant() lowers to the MSL determinant");
  }
}

// Pattern role: arbitrary authored outputs (Fac/Color/Transformed/Count)
// rather than the closed Stage A slot set. The same hit payload and texture
// bindings as Stage A, but a per-program result struct and the uniform
// `osl_link_<hash>` transport wrapper.
void check_pattern_probe(const std::string& fixture,
                         const std::string& texture_fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "pattern_probe", "fixture is the pattern probe");
  ok(program.instructions.size() == 26, "pattern probe has 26 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.params.size() == 2, "the pattern probe has gain and tint");
  ok(module.outputs.size() == 4, "four pattern outputs");

  MslEmitOptions options;
  options.role = "pattern";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit pattern probe MSL: " + emit_error.format());

  ok(artifact.pattern_outputs.size() == 4,
     "the artifact reflects four pattern outputs");
  const struct {
    const char* name;
    const char* field;
    const char* type;
    int components;
    bool is_int;
  } expected_outputs[] = {
      {"Fac", "Fac", "float", 1, false},
      {"Color", "Color", "color", 3, false},
      {"Transformed", "Transformed", "vector", 3, false},
      {"Count", "Count", "int", 1, true},
  };
  for (size_t i = 0; i < artifact.pattern_outputs.size(); ++i) {
    const MslOutputLayout& output = artifact.pattern_outputs[i];
    ok(output.name == expected_outputs[i].name, "pattern output name");
    ok(output.field == expected_outputs[i].field, "pattern output field");
    ok(output.type == expected_outputs[i].type, "pattern output type");
    ok(output.components == expected_outputs[i].components,
       "pattern output component count");
    ok(output.is_int == expected_outputs[i].is_int,
       "pattern output int flag");
  }
  ok(artifact.source.find("struct osl_result_") != std::string::npos,
     "the pattern role emits a per-program result struct");
  ok(artifact.source.find("int Count;") != std::string::npos,
     "int outputs keep their MSL type");
  ok(artifact.source.find("= int(") != std::string::npos,
     "int(float) lowers to an explicit MSL cast");
  ok(!artifact.link_entry.empty(),
     "the pattern role emits the uniform function-table link wrapper");
  ok(artifact.source.find("[[visible]] " + artifact.result_struct + " " +
                          artifact.link_entry + "(") != std::string::npos,
     "the pattern link wrapper returns the per-program result struct");
  ok(artifact.slot_mask == 0, "pattern programs claim no Stage A slots");

  std::string json_error;
  json::ValuePtr manifest = json::parse(artifact.manifest_json, &json_error);
  ok(manifest && manifest->is_object(), "manifest parses: " + json_error);
  ok(manifest && manifest->s("stage") == "pattern",
     "manifest records the pattern stage");
  ok(manifest && manifest->s("link_entry") == artifact.link_entry,
     "manifest records the pattern link entry");
  const json::Value* pattern_outputs =
      manifest ? manifest->at("pattern_outputs").get() : nullptr;
  ok(pattern_outputs && pattern_outputs->kind == json::Value::kArray &&
         pattern_outputs->arr.size() == 4,
     "manifest reflects four pattern outputs");
  if (pattern_outputs && pattern_outputs->arr.size() == 4) {
    ok(pattern_outputs->arr[3]->s("name") == "Count" &&
           pattern_outputs->arr[3]->d("components") == 1 &&
           pattern_outputs->arr[3]->boolean_of("is_int"),
       "manifest records the int output");
    ok(pattern_outputs->arr[1]->s("field") == "Color" &&
           pattern_outputs->arr[1]->d("components") == 3,
       "manifest records the color output");
  }

  std::error_code ec;
  std::filesystem::create_directories("build/osl_surface", ec);
  write_text("build/osl_surface/pattern_probe.msl", artifact.source);
  ok(metal_compile("build/osl_surface/pattern_probe.msl",
                   "build/osl_surface/pattern_probe.air"),
     "generated pattern probe MSL compiles with the Metal toolchain");

  const int gain_offset = manifest_param_offset(*manifest, "gain");
  const int tint_offset = manifest_param_offset(*manifest, "tint");
  ok(gain_offset >= 0 && tint_offset >= 0,
     "the manifest exposes the pattern parameter offsets");
  std::vector<char> params(size_t(artifact.param_block_bytes), 0);
  const float gain = 1.25f;
  const float tint[3] = {0.6f, 0.3f, 0.15f};
  ok(size_t(gain_offset) + sizeof(gain) <= params.size() &&
         size_t(tint_offset) + sizeof(tint) <= params.size(),
     "the parameter block covers gain and tint");
  std::memcpy(params.data() + gain_offset, &gain, sizeof(gain));
  std::memcpy(params.data() + tint_offset, tint, sizeof(tint));

  std::vector<GpuOslSurfaceSample> samples(8);
  for (int i = 0; i < int(samples.size()); ++i) {
    GpuOslSurfaceSample& s = samples[size_t(i)];
    s.P[0] = -1.0f + 0.3f * float(i);
    s.P[1] = 0.5f - 0.2f * float(i);
    s.P[2] = -0.4f + 0.25f * float(i);
    s.N[0] = 0.0f;
    s.N[1] = 0.1f * float(i) - 0.3f;
    s.N[2] = 1.0f;
    s.Ng[0] = s.N[0];
    s.Ng[1] = s.N[1];
    s.Ng[2] = s.N[2];
    s.u = 0.05f * float(i);
    s.v = -0.1f + 0.02f * float(i);
    s.time = 0.1f * float(i);
  }

  GpuOslPatternProgram gpu_program;
  gpu_program.source = artifact.source;
  gpu_program.entry_name = artifact.entry_name;
  gpu_program.link_entry = artifact.link_entry;
  gpu_program.params_struct = artifact.params_struct;
  gpu_program.result_struct = artifact.result_struct;
  gpu_program.token =
      artifact.entry_name.substr(std::string("osl_pattern_").size());
  for (const MslOutputLayout& output : artifact.pattern_outputs) {
    GpuOslPatternOutput reflected;
    reflected.name = output.name;
    reflected.field = output.field;
    reflected.type = output.type;
    reflected.components = output.components;
    reflected.is_int = output.is_int;
    gpu_program.outputs.push_back(std::move(reflected));
  }

  GpuOslPatternResult result;
  std::string gpu_error;
  GpuOslSurfaceTiming timing;
  const bool dispatched = gpu_osl_pattern_eval(
      gpu_program, params.data(), params.size(), samples.data(),
      int(samples.size()), &result, &timing, &gpu_error);
  if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
    note("no Metal device; pattern GPU parity skipped (compile gate ran)");
  } else {
    ok(dispatched, "GPU pattern dispatch: " + gpu_error);
    ok(result.count == int(samples.size()) && result.lanes == 8,
       "pattern probe returns 8 lanes per sample");
    for (size_t i = 0; i < samples.size(); ++i) {
      const GpuOslSurfaceSample& s = samples[i];
      const float* lanes = result.values.data() + i * size_t(result.lanes);
      const double shade = 0.5 + 0.5 * double(s.N[1]);
      const double fac = double(gain) * shade + 0.1 * double(s.u);
      const Vec3 color{double(tint[0]) * fac + 0.05 * double(s.P[0]),
                       double(tint[1]) * fac + 0.05 * double(s.P[1]),
                       double(tint[2]) * fac + 0.05 * double(s.P[2])};
      const Vec3 transformed{double(s.P[0]) + double(gain),
                             double(s.P[1]) - 0.5 * double(s.u),
                             double(s.P[2]) + double(s.v)};
      const double count = std::trunc(fac * 10.0);
      ok(field_ok(lanes[0], fac), "pattern float output parity");
      ok(vec_ok({lanes[1], lanes[2], lanes[3]}, color),
         "pattern color output parity");
      ok(vec_ok({lanes[4], lanes[5], lanes[6]}, transformed),
         "pattern vector output parity");
      ok(field_ok(lanes[7], count), "pattern int output parity");
    }
  }

  // The same artifact through the uniform `osl_link_<hash>` wrapper. The
  // wrapper is the transport function-table ABI, so parity with the typed
  // entry pins that call shape before a material consumes pattern outputs.
  {
    GpuOslPatternResult link_result;
    std::string link_error;
    GpuOslSurfaceTiming link_timing;
    const bool link_dispatched = gpu_osl_pattern_dispatch_eval(
        gpu_program, params.data(), params.size(), samples.data(),
        int(samples.size()), &link_result, &link_timing, &link_error);
    if (!link_dispatched &&
        link_error.find("no Metal device") != std::string::npos) {
      note("no Metal device; pattern link dispatch skipped (compile gate ran)");
    } else {
      ok(link_dispatched, "GPU pattern link dispatch: " + link_error);
      ok(link_result.count == result.count &&
             link_result.lanes == result.lanes &&
             link_result.values.size() == result.values.size(),
         "the link dispatch returns the same result shape");
      ok(link_result.values == result.values,
         "the link wrapper matches the typed entry bit-for-bit");
    }
  }

  // The pattern role shares the Stage A texture gate: the same surface module
  // lowers with arbitrary outputs and keeps its three image bindings.
  {
    Program texture_program;
    ParseError texture_parse;
    ok(parse_oso_file(texture_fixture, &texture_program, &texture_parse),
       "parse " + texture_fixture + ": " + texture_parse.format());
    ir::Module texture_module;
    ir::IrError texture_ir;
    ok(ir::build_ir(texture_program, &texture_module, &texture_ir),
       "build texture IR: " + texture_ir.format());
    MslArtifact texture_artifact;
    MslError texture_error;
    MslEmitOptions texture_options;
    texture_options.role = "pattern";
    ok(emit_msl(texture_module, texture_options, &texture_artifact,
                &texture_error),
       "pattern role accepts texture lookups: " + texture_error.format());
    ok(texture_artifact.textures.size() == 3,
       "pattern role keeps the three texture bindings");
    ok(texture_artifact.pattern_outputs.size() == 6,
       "pattern role reflects the texture fixture's six outputs");
    ok(!texture_artifact.link_entry.empty(),
       "textured pattern programs still emit the link wrapper");
  }

  // Pattern outputs are a closed value set; every other shape is a named
  // refusal rather than an opaque generated struct member.
  auto refused = [](const std::string& oso, std::string* message) -> bool {
    Program p;
    ParseError parse;
    if (!parse_oso(oso, &p, &parse)) return false;
    ir::Module m;
    ir::IrError ir;
    if (!ir::build_ir(p, &m, &ir)) return false;
    MslArtifact a;
    MslError emit;
    MslEmitOptions o;
    o.role = "pattern";
    if (emit_msl(m, o, &a, &emit)) return false;
    *message = emit.format();
    return true;
  };
  {
    std::string message;
    ok(refused("OpenShadingLanguage 1.00\nshader matrix_out\n"
               "oparam matrix M 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n"
               "code ___main___\n\tend\n",
               &message),
       "pattern role rejects a matrix output");
    ok(message.find("pattern outputs are scalar") != std::string::npos,
       "the matrix-output error names the pattern output contract");
  }
  {
    std::string message;
    ok(refused("OpenShadingLanguage 1.00\nshader array_out\n"
               "oparam float[2] arr 0 0\n"
               "code ___main___\n\tend\n",
               &message),
       "pattern role rejects an array output");
    ok(message.find("pattern outputs are scalar") != std::string::npos,
       "the array-output error names the pattern output contract");
  }
  {
    std::string message;
    ok(refused("OpenShadingLanguage 1.00\nshader no_output\n"
               "param float x 1\n"
               "code ___main___\n\tend\n",
               &message),
       "pattern role rejects a shader with no outputs");
    ok(message.find("no output parameter") != std::string::npos,
       "the no-output error names the missing output");
  }
}

// Pattern-role control flow: `oslc` inlines user functions and keeps their
// early `return` ops, and array element stores become `aassign`. Both are
// needed by the opt-in MAChainmail shader, so the committed fixture gates the
// lowering rather than relying on the untracked corpus. This checks the
// generated MSL shape, compiles it, and compares the two outputs with the
// fixture arithmetic over samples that cross both return thresholds and every
// array index.
void check_pattern_flow(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "pattern_flow", "fixture is the pattern flow probe");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.params.size() == 2, "the flow probe has x and index");
  ok(module.outputs.size() == 2, "two flow outputs");

  MslEmitOptions options;
  options.role = "pattern";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit pattern flow MSL: " + emit_error.format());
  ok(artifact.source.find("bool osl_fnret_") != std::string::npos,
     "an inlined early return lowers to a named flag");
  ok(artifact.source.find("osl_fnret_0 = true;") != std::string::npos,
     "the inlined return sets its flag before leaving the body");
  ok(artifact.source.find("w[vconst2] = vtmp1;") != std::string::npos,
     "aassign lowers to an MSL array store");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_surface", ec);
  write_text("build/osl_surface/pattern_flow.msl", artifact.source);
  ok(metal_compile("build/osl_surface/pattern_flow.msl",
                   "build/osl_surface/pattern_flow.air"),
     "generated pattern flow MSL compiles with the Metal toolchain");

  std::string json_error;
  json::ValuePtr manifest = json::parse(artifact.manifest_json, &json_error);
  ok(manifest && manifest->is_object(), "flow manifest parses: " + json_error);
  const int x_offset = manifest_param_offset(*manifest, "x");
  const int index_offset = manifest_param_offset(*manifest, "index");
  ok(x_offset >= 0 && index_offset >= 0,
     "the flow manifest exposes x and index offsets");

  struct Sample {
    float x;
    int index;
  };
  const Sample samples[] = {
      {-0.5f, 0}, {0.1f, 1}, {0.25f, 2}, {0.5f, 0},
      {0.75f, 1}, {0.9f, 2}, {1.5f, 0},  {0.0f, 2},
  };
  const int count = int(sizeof(samples) / sizeof(samples[0]));
  std::vector<char> params(size_t(artifact.param_block_bytes), 0);
  GpuOslSurfaceSample sample{};
  sample.P[0] = sample.P[1] = sample.P[2] = 0.0f;

  GpuOslPatternProgram gpu_program;
  gpu_program.source = artifact.source;
  gpu_program.entry_name = artifact.entry_name;
  gpu_program.link_entry = artifact.link_entry;
  gpu_program.params_struct = artifact.params_struct;
  gpu_program.result_struct = artifact.result_struct;
  gpu_program.token =
      artifact.entry_name.substr(std::string("osl_pattern_").size());
  for (const MslOutputLayout& output : artifact.pattern_outputs) {
    GpuOslPatternOutput reflected;
    reflected.name = output.name;
    reflected.field = output.field;
    reflected.type = output.type;
    reflected.components = output.components;
    reflected.is_int = output.is_int;
    gpu_program.outputs.push_back(std::move(reflected));
  }

  std::string gpu_error;
  GpuOslSurfaceTiming timing;
  bool skipped = false;
  for (int i = 0; i < count; ++i) {
    std::memcpy(params.data() + x_offset, &samples[i].x, sizeof(float));
    std::memcpy(params.data() + index_offset, &samples[i].index, sizeof(int));
    GpuOslPatternResult result;
    const bool dispatched = gpu_osl_pattern_eval(
        gpu_program, params.data(), params.size(), &sample, 1, &result,
        &timing, &gpu_error);
    if (!dispatched && gpu_error.find("no Metal device") != std::string::npos) {
      note("no Metal device; pattern flow GPU parity skipped (compile gate ran)");
      skipped = true;
      break;
    }
    ok(dispatched, "GPU pattern flow dispatch: " + gpu_error);
    ok(result.count == 1 && result.lanes == 2,
       "the flow probe returns two lanes");
    const double x = double(samples[i].x);
    const double bucket = x < 0.25 ? 1.0 : (x < 0.75 ? 2.0 : 3.0);
    const double weights[3] = {0.1 + x, 0.2 + x, 0.3 * x};
    const double picked = weights[samples[i].index];
    ok(field_ok(result.values[0], bucket),
       "early-return classify parity");
    ok(field_ok(result.values[1], picked), "array-index pick parity");
  }
  if (skipped) note("pattern flow parity exercised the compile gate only");
}

// Emit a surface shader from inline `.oso` text. Returns true when the emitter
// refuses it and fills `message` with the named error.
bool emit_refused(const std::string& oso, std::string* message) {
  Program program;
  ParseError parse_error;
  ok(parse_oso(oso, &program, &parse_error),
     "inline shader parses: " + parse_error.format());
  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "inline shader IR builds: " + ir_error.format());
  MslArtifact artifact;
  MslError emit_error;
  MslEmitOptions options;
  options.role = "surface";
  const bool emitted = emit_msl(module, options, &artifact, &emit_error);
  *message = emit_error.format();
  return !emitted;
}

void check_errors() {
  // The O2 attribute slice needs a compile-time name. A string parameter is
  // dynamic renderer state the emitter does not carry, so refuse it by name.
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader dyn_attr\n"
                    "param string name\n"
                    "oparam color albedo 0 0 0\n"
                    "local int ok\n"
                    "local float x\n"
                    "code ___main___\n"
                    "\tgetattribute\tok name x\n"
                    "\tend\n",
                    &message),
       "emitter rejects a dynamic attribute name");
    ok(message.find("compile-time string constant") != std::string::npos,
       "the dynamic-name error explains the constant requirement");
    ok(message.find("dynamic") != std::string::npos,
       "the dynamic-name error names the unsupported form");
  }

  // The object/array-index form carries extra renderer state; only the
  // three-argument form is in the O2 slice.
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader indexed_attr\n"
                    "oparam color albedo 0 0 0\n"
                    "local int ok\n"
                    "local float x\n"
                    "const string $name \"s\"\n"
                    "const int $idx 0\n"
                    "code ___main___\n"
                    "\tgetattribute\tok $name x $idx\n"
                    "\tend\n",
                    &message),
       "emitter rejects the object/array-index getattribute form");
    ok(message.find("object and array-index getattribute forms") !=
           std::string::npos,
       "the indexed-form error names the unsupported form");
  }

  // Standard namespaces with no Stage A state are refusals, not silent zeros.
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader camera_attr\n"
                    "oparam color albedo 0 0 0\n"
                    "local int ok\n"
                    "local float x\n"
                    "const string $name \"camera:fov\"\n"
                    "code ___main___\n"
                    "\tgetattribute\tok $name x\n"
                    "\tend\n",
                    &message),
       "emitter rejects a camera attribute");
    ok(message.find("camera attribute") != std::string::npos,
       "the camera error names the namespace");
    ok(message.find("camera:fov") != std::string::npos,
       "the camera error names the attribute");
  }
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader shader_attr\n"
                    "oparam color albedo 0 0 0\n"
                    "local int ok\n"
                    "local int x\n"
                    "const string $name \"shader:name\"\n"
                    "code ___main___\n"
                    "\tgetattribute\tok $name x\n"
                    "\tend\n",
                    &message),
       "emitter rejects a string attribute");
    ok(message.find("string attribute") != std::string::npos,
       "the string-attribute error names the namespace");
    ok(message.find("shader:name") != std::string::npos,
       "the string-attribute error names the attribute");
  }

  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader geom_attr\n"
                    "oparam color albedo 0 0 0\n"
                    "local int ok\n"
                    "local int x\n"
                    "const string $name \"geom:name\"\n"
                    "code ___main___\n"
                    "\tgetattribute\tok $name x\n"
                    "\tend\n",
                    &message),
       "emitter rejects a geometry attribute");
    ok(message.find("geometry attribute") != std::string::npos,
       "the geometry error names the namespace");
    ok(message.find("geom:name") != std::string::npos,
       "the geometry error names the attribute");
  }
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader ray_attr\n"
                    "oparam color albedo 0 0 0\n"
                    "local int ok\n"
                    "local int x\n"
                    "const string $name \"ray:type\"\n"
                    "code ___main___\n"
                    "\tgetattribute\tok $name x\n"
                    "\tend\n",
                    &message),
       "emitter rejects a ray attribute");
    ok(message.find("ray attribute") != std::string::npos,
       "the ray error names the namespace and asks for trace()");
    ok(message.find("ray:type") != std::string::npos,
       "the ray error names the attribute");
  }

  // An output with no Stage A slot is refused by name.
  {
    Program program;
    ParseError error;
    ok(parse_oso("OpenShadingLanguage 1.00\nshader bad_surface\n"
                 "oparam float mystery 0\n"
                 "code ___main___\n\tend\n",
                 &program, &error),
       "unknown-output surface parses");
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error), "unknown-output IR builds");
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions options;
    options.role = "surface";
    ok(!emit_msl(module, options, &artifact, &emit_error),
       "emitter rejects an output with no Stage A slot");
    ok(emit_error.format().find("mystery") != std::string::npos,
       "the error names the output");
    ok(emit_error.format().find("Stage A") != std::string::npos,
       "the error names the Stage A contract");
  }

  // A surface shader that declares no slots cannot write a Material.
  {
    Program program;
    ParseError error;
    ok(parse_oso("OpenShadingLanguage 1.00\nshader mute\n"
                 "param float x 1\n"
                 "code ___main___\n\tend\n",
                 &program, &error),
       "slotless surface parses");
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error), "slotless IR builds");
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions options;
    options.role = "surface";
    ok(!emit_msl(module, options, &artifact, &emit_error),
       "emitter rejects a surface shader with no slots");
  }

  // Closures are Stage B, not Stage A.
  {
    Program program;
    ParseError error;
    ok(parse_oso("OpenShadingLanguage 1.00\nshader closure_shader\n"
                 "param closure color c\n"
                 "code ___main___\n\tend\n",
                 &program, &error),
       "closure surface parses");
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error), "closure surface IR builds");
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions options;
    options.role = "surface";
    ok(!emit_msl(module, options, &artifact, &emit_error),
       "surface role rejects closures");
    ok(emit_error.format().find("closure") != std::string::npos,
       "the closure error names the construct");
  }

  // Duplicate slot claims are refused rather than silently last-wins.
  {
    Program program;
    ParseError error;
    ok(parse_oso("OpenShadingLanguage 1.00\nshader dup\n"
                 "oparam color f0 0 0 0\n"
                 "oparam float specular 0\n"
                 "code ___main___\n\tend\n",
                 &program, &error),
       "duplicate-slot surface parses");
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error), "duplicate-slot IR builds");
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions options;
    options.role = "surface";
    ok(!emit_msl(module, options, &artifact, &emit_error),
       "emitter rejects duplicate slot mappings");
    ok(emit_error.format().find("already claims") != std::string::npos,
       "the duplicate error explains the conflict");
  }

  // Named-space projections resolve object/world/camera through the hit
  // payload; spaces the transport does not carry stay named refusals rather
  // than silently collapsing to world.
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader screen_transform\n"
                    "oparam color albedo 0 0 0\n"
                    "global point P\n"
                    "local point q\n"
                    "const string $to \"screen\"\n"
                    "code ___main___\n"
                    "\ttransform\tq $to P\n"
                    "\tend\n",
                    &message),
       "emitter rejects an unsupported to-space");
    ok(message.find("not transported") != std::string::npos,
       "the unsupported-space error lists the transported spaces");
    ok(message.find("screen") != std::string::npos,
       "the unsupported-space error names the offending space");
  }
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader raster_transform\n"
                    "oparam color albedo 0 0 0\n"
                    "global point P\n"
                    "local point q\n"
                    "const string $from \"object\"\n"
                    "const string $to \"raster\"\n"
                    "code ___main___\n"
                    "\ttransform\tq $from $to P\n"
                    "\tend\n",
                    &message),
       "emitter rejects an unsupported from-space in the two-space form");
    ok(message.find("not transported") != std::string::npos,
       "the two-space error names the unsupported space");
  }
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader dynamic_space\n"
                    "oparam color albedo 0 0 0\n"
                    "global point P\n"
                    "local point q\n"
                    "local string s\n"
                    "code ___main___\n"
                    "\ttransform\tq s P\n"
                    "\tend\n",
                    &message),
       "emitter rejects a dynamic space name");
    ok(message.find("compile-time string constant") != std::string::npos,
       "the dynamic-space error explains the constant requirement");
  }
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader colour_transform\n"
                    "oparam color albedo 0 0 0\n"
                    "local color c\n"
                    "const color $k 1 1 1\n"
                    "code ___main___\n"
                    "\ttransformc\tc $k\n"
                    "\tend\n",
                    &message),
       "emitter rejects transformc()");
    ok(message.find("colour-space transformc()") != std::string::npos,
       "the transformc error names the unsupported colour helper");
  }
  // Spline helpers are compile-time; a partial or dynamic form is a named
  // refusal, not an implicit linear fallback.
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader bad_basis\n"
                    "oparam color albedo 0 0 0\n"
                    "local float x\n"
                    "local float[5] k\n"
                    "const int $n 5\n"
                    "const string $b \"cubic\"\n"
                    "code ___main___\n"
                    "\tspline\talbedo $b x $n k\n"
                    "\tend\n",
                    &message),
       "emitter rejects an unknown spline basis");
    ok(message.find("catmullrom") != std::string::npos,
       "the spline error lists the supported bases");
  }
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader dynamic_basis\n"
                    "oparam color albedo 0 0 0\n"
                    "local float x\n"
                    "local float[5] k\n"
                    "local string b\n"
                    "const int $n 5\n"
                    "code ___main___\n"
                    "\tspline\talbedo b x $n k\n"
                    "\tend\n",
                    &message),
       "emitter rejects a dynamic spline basis");
    ok(message.find("compile-time string constant") != std::string::npos,
       "the dynamic-basis error explains the constant requirement");
  }
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader dynamic_count\n"
                    "oparam color albedo 0 0 0\n"
                    "local float x\n"
                    "local float[5] k\n"
                    "local int n\n"
                    "const string $b \"linear\"\n"
                    "code ___main___\n"
                    "\tspline\talbedo $b x n k\n"
                    "\tend\n",
                    &message),
       "emitter rejects a dynamic knot count");
    ok(message.find("compile-time int") != std::string::npos,
       "the dynamic-count error explains the constant requirement");
  }
  {
    std::string message;
    ok(emit_refused("OpenShadingLanguage 1.00\nshader wrong_knots\n"
                    "oparam color albedo 0 0 0\n"
                    "local float x\n"
                    "local point[5] k\n"
                    "const int $n 5\n"
                    "const string $b \"linear\"\n"
                    "code ___main___\n"
                    "\tspline\talbedo $b x $n k\n"
                    "\tend\n",
                    &message),
       "emitter rejects a knot array whose type does not match the result");
    ok(message.find("does not match") != std::string::npos,
       "the knot-type error explains the mismatch");
  }

  // Unknown roles stay errors.
  {
    Program program;
    ParseError error;
    ok(parse_oso("OpenShadingLanguage 1.00\nshader x\n"
                 "oparam float roughness 0\n"
                 "code ___main___\n\tend\n",
                 &program, &error),
       "volume probe parses");
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error), "volume probe IR builds");
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions options;
    options.role = "volume";
    ok(!emit_msl(module, options, &artifact, &emit_error),
       "emitter rejects an unknown role");
    ok(emit_error.format().find("unsupported OSL role") != std::string::npos,
       "role error names the role contract");
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string fixture = "tests/osl/fixtures/surface_stage_a.oso";
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--fixture" && i + 1 < argc) {
      fixture = argv[++i];
    } else {
      std::fprintf(stderr, "usage: %s [--fixture FILE]\n", argv[0]);
      return 2;
    }
  }
  ok(!read_text(fixture).empty(), "fixture exists: " + fixture);
  check_stage_a(fixture);
  check_attribute_probe(
      (std::filesystem::path(fixture).parent_path() / "attribute_probe.oso")
          .string());
  check_transform_probe(
      (std::filesystem::path(fixture).parent_path() / "transform_probe.oso")
          .string());
  check_space_transform_probe(
      (std::filesystem::path(fixture).parent_path() /
       "space_transform_probe.oso")
          .string());
  check_spline_probe(
      (std::filesystem::path(fixture).parent_path() / "spline_probe.oso")
          .string());
  check_printf_probe(
      (std::filesystem::path(fixture).parent_path() / "printf_probe.oso")
          .string());
  check_pattern_probe(
      (std::filesystem::path(fixture).parent_path() / "pattern_probe.oso")
          .string(),
      (std::filesystem::path(fixture).parent_path() / "texture_stage_a.oso")
          .string());
  check_pattern_flow(
      (std::filesystem::path(fixture).parent_path() / "pattern_flow.oso")
          .string());
  check_errors();
  std::printf("osl_surface_smoke: PASS (%d checks)\n", checks);
  return 0;
}
