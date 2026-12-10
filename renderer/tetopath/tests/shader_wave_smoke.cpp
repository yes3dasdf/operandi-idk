// tetopath — specialization-wave key gate (docs/design/29 §7.1, todo C2).
//
// Pins the wave-key rule both generators put in their manifests: the key is a
// function of the call ABI only (OSL: role + param/output type tails; node
// graph: channel presence mask + texture binding count), never of program
// content — the content hash stays the per-program function selector inside
// the group. Fully hermetic: no Metal device, no MSL compile (that belongs to
// shader_msl_smoke / osl_ir_smoke); this gate only pins manifest identity.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "osl/ir.h"
#include "osl/msl_emitter.h"
#include "osl/oso_reader.h"
#include "tetopath/json.h"
#include "tetopath/shader_msl_emitter.h"
#include "tetopath/shader_name.h"
#include "tetopath/shader_program.h"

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

bool token_valid(const std::string& key) {
  for (char c : key) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
        c == '@')
      continue;
    return false;
  }
  return true;
}

std::string wave_key(const std::string& json) {
  std::string err;
  json::ValuePtr manifest = json::parse(json, &err);
  ok(manifest && manifest->is_object(), "manifest parses: " + err);
  const std::string key = manifest ? manifest->s("wave_key") : std::string();
  ok(!key.empty(), "manifest records a wave_key");
  return key;
}

// Two documents with the same channel presence and different op trees.
const char* kGraphA = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" nodename="mix" />
    <input name="specular_roughness" type="float" nodename="scale" />
  </standard_surface>
  <multiply name="scale" type="float">
    <input name="in1" type="float" value="0.5" />
    <input name="in2" type="float" value="0.4" />
  </multiply>
  <mix name="mix" type="color3">
    <input name="bg" type="color3" value="1, 0, 0" />
    <input name="fg" type="color3" value="0, 0, 1" />
    <input name="mix" type="float" value="0.25" />
  </mix>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

const char* kGraphB = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" value="0.3, 0.5, 0.7" />
    <input name="specular_roughness" type="float" value="0.2" />
  </standard_surface>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

// Same channel presence as B, a third op tree (const inputs only).
const char* kGraphC = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" value="0.3, 0.5, 0.7" />
    <input name="specular_roughness" type="float" value="0.2" />
    <input name="metalness" type="float" value="1.0" />
  </standard_surface>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

// Texture binding on base_color: the entry gains one texture parameter.
const char* kGraphT = R"XML(
<?xml version="1.0"?>
<materialx version="1.39">
  <standard_surface name="SR" type="surfaceshader">
    <input name="base_color" type="color3" nodename="tex" />
  </standard_surface>
  <image name="tex" type="color3">
    <input name="file" type="filename" value="dummy.tga" />
    <input name="color_space" type="string" value="srgb_texture" />
    <input name="uaddressmode" type="string" value="clamp" />
    <input name="vaddressmode" type="string" value="clamp" />
  </image>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)XML";

ShaderProgram compile(const char* text, const std::string& stem) {
  std::string err;
  ShaderProgram program;
  ok(compile_materialx_shader_text(text, stem, "M", &program, &err),
     stem + " compiles: " + err);
  return program;
}

// The channel compiler records a value for every fixed ABI channel (family
// defaults included), so documents compile to the full bit set today; the
// mask is where optional-channel ABI would first show. Dropping a channel's
// code (count == 0) clears its bit.
const uint64_t full_mask = (1ull << 20) - 1;

std::string graph_key(const ShaderProgram& program, const std::string& stem,
                      uint64_t* mask = nullptr) {
  ShaderMslArtifact artifact;
  ShaderMslError error;
  ok(emit_shader_program_msl(program, ShaderMslOptions(), &artifact, &error),
     stem + " emits: " + error.format());
  std::string json_error;
  json::ValuePtr manifest =
      json::parse(artifact.manifest_json, &json_error);
  ok(manifest && manifest->is_object(),
     stem + " manifest parses: " + json_error);
  const std::string key = wave_key(artifact.manifest_json);
  ok(token_valid(key), stem + " wave key uses the pinned alphabet: " + key);
  if (mask) {
    const uint64_t parsed =
        static_cast<uint64_t>(manifest ? manifest->d("wave_mask") : 0);
    ok(parsed == *mask,
       stem + " wave_mask pins the ABI channel bits (got " +
           std::to_string(parsed) + ")");
  }
  return key;
}

}  // namespace

int main() {
  // ---- token alphabet pins (osl_wave_token) ------------------------------
  ok(osl_wave_token({BaseType::kFloat, "", false, 0}) == "f1", "float is f1");
  ok(osl_wave_token({BaseType::kInt, "", false, 0}) == "i1", "int is i1");
  ok(osl_wave_token({BaseType::kColor, "", false, 0}) == "c3", "color is c3");
  ok(osl_wave_token({BaseType::kPoint, "", false, 0}) == "p3", "point is p3");
  ok(osl_wave_token({BaseType::kVector, "", false, 0}) == "v3", "vector is v3");
  ok(osl_wave_token({BaseType::kNormal, "", false, 0}) == "n3", "normal is n3");
  ok(osl_wave_token({BaseType::kMatrix, "", false, 0}) == "m1", "matrix is m1");
  ok(osl_wave_token({BaseType::kString, "", false, 0}) == "s1", "string is s1");
  ok(osl_wave_token({BaseType::kColor, "", true, 0}) == "x3",
     "closure color is x3");
  ok(osl_wave_token({BaseType::kColor, "", false, 2}) == "c3a2",
     "color[2] is c3a2");
  ok(osl_wave_token({BaseType::kFloat, "", false, -1}) == "f1a0",
     "unsized float[] is f1a0");
  ok(osl_wave_token({BaseType::kMatrix, "", false, 3}) == "m1a3",
     "matrix[3] is m1a3");
  ok(osl_wave_token({BaseType::kStruct, "ShadingArgs", false, 0}) ==
         "t_ShadingArgs",
     "struct carries its tag");

  // ---- the shared key format rule ---------------------------------------
  ok(shader_wave_key("osl", "sdf", "f1") == "osl@sdf@f1",
     "shader_wave_key is kind@role@tail");
  ok(token_valid(shader_wave_key("tp", "surface", "00009t0")),
     "keys stay in the alphabet");

  // ---- node-graph waves --------------------------------------------------
  ShaderProgram graph_a = compile(kGraphA, "graphA.mtlx");
  ShaderProgram graph_b = compile(kGraphB, "graphB.mtlx");
  uint64_t mask_ab = full_mask;
  const std::string key_a = graph_key(graph_a, "graphA", &mask_ab);
  const std::string key_b = graph_key(graph_b, "graphB", &mask_ab);
  ok(key_a == key_b,
     "different ops, same channels => same wave key (" + key_a + ")");
  ok(shader_program_hash(graph_a) != shader_program_hash(graph_b),
     "the same pair still hashes differently (selector, not group)");

  // A third op tree with the same channel presence stays in the wave.
  ShaderProgram graph_c = compile(kGraphC, "graphC.mtlx");
  ok(key_a == graph_key(graph_c, "graphC"),
     "a third document with the same presence shares the wave");

  // Dropping a program's metalness code clears bit 2: different call ABI.
  ShaderProgram graph_dropped = graph_a;
  graph_dropped.metalness.count = 0;
  uint64_t mask_dropped = full_mask & ~(1ull << 2);
  ok(key_a != graph_key(graph_dropped, "graphDropped", &mask_dropped),
     "a dropped channel changes the wave key");

  // Texture bindings are part of the entry signature.
  ShaderProgram graph_t = compile(kGraphT, "graphT");
  uint64_t mask_t = full_mask;
  ok(key_a != graph_key(graph_t, "graphT", &mask_t),
     "a texture binding changes the wave key");

  // ---- OSL wave ----------------------------------------------------------
  ParseError parse_error;
  Program program_text;
  ok(parse_oso_file("tests/osl/fixtures/mandelbulb.oso", &program_text,
                    &parse_error),
     "parse mandelbulb.oso: " + parse_error.format());
  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program_text, &module, &ir_error),
     "build IR: " + ir_error.format());

  MslArtifact osl_artifact;
  MslError emit_error;
  ok(emit_msl(module, MslEmitOptions(), &osl_artifact, &emit_error),
     "emit OSL MSL: " + emit_error.format());
  const std::string osl_key = wave_key(osl_artifact.manifest_json);
  ok(token_valid(osl_key), "OSL wave key uses the pinned alphabet: " + osl_key);

  // The manifest key must equal what the shared rule computes from the IR's
  // ABI — recomputed here independently of the emitter.
  std::string param_tail, output_tail;
  for (size_t i = 0; i < module.params.size(); ++i) {
    if (i) param_tail += "_";
    param_tail += osl_wave_token(
        module.values[static_cast<size_t>(module.params[i])].type);
  }
  for (size_t i = 0; i < module.outputs.size(); ++i) {
    if (i) output_tail += "_";
    output_tail += osl_wave_token(
        module.values[static_cast<size_t>(module.outputs[i])].type);
  }
  const std::string expected =
      shader_wave_key("osl", "sdf", param_tail + "@" + output_tail);
  ok(osl_key == expected,
     "OSL manifest wave_key matches the shared rule (" + expected + ")");

  MslArtifact again;
  MslError again_error;
  ok(emit_msl(module, MslEmitOptions(), &again, &again_error),
     "re-emit: " + again_error.format());
  ok(again.manifest_json == osl_artifact.manifest_json,
     "OSL manifest (wave_key included) is deterministic");

  std::printf("shader_wave_smoke: PASS (%d checks)\n", checks);
  return 0;
}
