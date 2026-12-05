// tetopath — node graph → MSL source-generation gate.
//
// This test proves the contract that replaced the Metal-side ShaderProgram
// interpreter: a compiled node graph is lowered to straight-line MSL with a
// content-addressed internal name, and the emitted source is compiled by the
// pinned Metal toolchain. It is hermetic (no OSL runtime, no LLVM, no Metal
// device) and does not execute the generated code; execution parity belongs to
// the CPU oracle and the eventual linked transport.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "tetopath/json.h"
#include "tetopath/shader_msl_emitter.h"
#include "tetopath/shader_program.h"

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

void write_text(const std::string& path, const std::string& text) {
  std::ofstream file(path, std::ios::binary);
  ok(static_cast<bool>(file), "create " + path);
  file << text;
}

bool metal_compile(const std::string& msl, const std::string& air) {
  const char* metal = std::getenv("TETOPATH_SHADER_MSL_METAL");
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

const char* kGraph = R"XML(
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

const char* kImage = R"XML(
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

void append_op(ShaderProgram* program, int op, float p0 = 0.0f,
               float p0y = 0.0f, float p0z = 0.0f, float p0w = 0.0f,
               int image = -1, int flags = 0) {
  ShaderOpCode code;
  code.op = op;
  code.image = image;
  code.flags = flags;
  code.p0[0] = p0;
  code.p0[1] = p0y;
  code.p0[2] = p0z;
  code.p0[3] = p0w;
  program->ops.push_back(code);
}

void push_const(ShaderProgram* program, float value = 0.5f) {
  append_op(program, kShaderOpConst, value, value, value, 1.0f);
}

// A single channel that walks every opcode in the closed ShaderProgram set.
// The stack stays at one value throughout, so the final top is a valid result.
ShaderProgram synthetic_program() {
  ShaderProgram program;
  program.family = kShaderFamilyStandardSurface;
  program.document = "synthetic.mtlx";
  program.material_name = "M";
  program.shader_name = "SR";
  program.images.push_back(
      ShaderImageRef{"dummy.tga", "dummy.tga", 1, 1});

  push_const(&program);

  // Unary / scalar math.
  append_op(&program, kShaderOpAbs);
  append_op(&program, kShaderOpFloor);
  append_op(&program, kShaderOpCeil);
  append_op(&program, kShaderOpRound);
  append_op(&program, kShaderOpSign);
  append_op(&program, kShaderOpSqrt);
  append_op(&program, kShaderOpExp);
  append_op(&program, kShaderOpLn);
  append_op(&program, kShaderOpSin);
  append_op(&program, kShaderOpCos);
  append_op(&program, kShaderOpTan);
  append_op(&program, kShaderOpAsin);
  append_op(&program, kShaderOpAcos);
  append_op(&program, kShaderOpAtan);
  append_op(&program, kShaderOpFract);
  append_op(&program, kShaderOpNormalize);
  append_op(&program, kShaderOpLength);
  append_op(&program, kShaderOpLuminance);
  push_const(&program);
  append_op(&program, kShaderOpInvert);

  // Binary / vector math.
  const int binary[] = {
      kShaderOpAdd,      kShaderOpSubtract, kShaderOpMultiply,
      kShaderOpDivide,   kShaderOpModulo,   kShaderOpPower,
      kShaderOpMin,      kShaderOpMax,      kShaderOpDot,
      kShaderOpCross,    kShaderOpDistance, kShaderOpReflect,
  };
  for (int op : binary) {
    push_const(&program, 0.75f);
    append_op(&program, op);
  }
  push_const(&program, 1.5f);
  push_const(&program, 0.5f);
  append_op(&program, kShaderOpRefract);

  // Combinators and remapping.
  push_const(&program, 0.5f);
  push_const(&program, 0.25f);
  append_op(&program, kShaderOpMix);
  push_const(&program, 0.0f);
  push_const(&program, 1.0f);
  append_op(&program, kShaderOpClamp);
  push_const(&program, 0.0f);
  push_const(&program, 1.0f);
  push_const(&program, 2.0f);
  push_const(&program, 4.0f);
  append_op(&program, kShaderOpRemap);
  push_const(&program, 0.0f);
  push_const(&program, 1.0f);
  append_op(&program, kShaderOpSmoothstep);
  push_const(&program);
  append_op(&program, kShaderOpCombine2);
  push_const(&program);
  push_const(&program);
  append_op(&program, kShaderOpCombine3);
  push_const(&program);
  push_const(&program);
  push_const(&program);
  append_op(&program, kShaderOpCombine4);
  append_op(&program, kShaderOpExtract, 2.0f);

  // UV transforms and derivatives.
  push_const(&program, 45.0f);
  append_op(&program, kShaderOpRotate2d);
  push_const(&program, 0.0f);
  push_const(&program, 2.0f);
  push_const(&program, 45.0f);
  push_const(&program, 0.25f);
  append_op(&program, kShaderOpPlace2d);
  push_const(&program, 0.75f);
  append_op(&program, kShaderOpNormalMap);
  push_const(&program, 0.5f);
  append_op(&program, kShaderOpBump);
  push_const(&program, 0.5f);
  append_op(&program, kShaderOpHeightToNormal);

  // Closed noise families.
  push_const(&program, 0.5f);
  append_op(&program, kShaderOpNoise2d, 4.0f, 2.0f, 0.5f);
  push_const(&program, 0.5f);
  append_op(&program, kShaderOpNoise3d, 4.0f, 2.0f, 0.5f);
  push_const(&program, 0.5f);
  append_op(&program, kShaderOpFractal2d, 4.0f, 2.0f, 0.5f);
  push_const(&program, 0.5f);
  append_op(&program, kShaderOpFractal3d, 4.0f, 2.0f, 0.5f);
  push_const(&program, 0.5f);
  append_op(&program, kShaderOpCellNoise2d, 4.0f, 2.0f, 0.5f);
  push_const(&program, 0.5f);
  append_op(&program, kShaderOpCellNoise3d, 4.0f, 2.0f, 0.5f);

  // Geometry inputs and an image lookup.
  append_op(&program, kShaderOpTexCoord);
  append_op(&program, kShaderOpPosition);
  append_op(&program, kShaderOpNormal);
  append_op(&program, kShaderOpTangent);
  append_op(&program, kShaderOpBitangent);
  append_op(&program, kShaderOpGeomColor);
  append_op(&program, kShaderOpTime);
  append_op(&program, kShaderOpFrame);
  append_op(&program, kShaderOpTexCoord);
  append_op(&program, kShaderOpImage, 0.0f, 0.0f, 0.0f, 0.0f, 0,
            kShaderImageClamp | kShaderImageSRGB);
  append_op(&program, kShaderOpConst, 1.0f, 0.0f, 0.0f, 1.0f);

  program.base_color.first = 0;
  program.base_color.count = int(program.ops.size());
  return program;
}

void check_no_interpreter(const ShaderMslArtifact& artifact) {
  const std::string& source = artifact.source;
  ok(source.find("switch (") == std::string::npos,
     "generated MSL has no opcode switch");
  ok(source.find("case kShaderOp") == std::string::npos,
     "generated MSL has no opcode cases");
  ok(source.find("StackValue") == std::string::npos,
     "generated MSL has no stack value type");
  ok(source.find("op.op") == std::string::npos,
     "generated MSL never inspects an opcode");
  ok(source.find("ShaderOpCode") == std::string::npos,
     "generated MSL carries no opcode array type");
  ok(source.find("[[visible]]") != std::string::npos,
     "generated MSL exposes a linked entry");
}

ShaderMslArtifact emit_program(const ShaderProgram& program,
                               const std::string& stem) {
  ShaderMslArtifact artifact;
  ShaderMslError error;
  ok(emit_shader_program_msl(program, ShaderMslOptions(), &artifact, &error),
     "emit " + stem + ": " + error.format());
  ok(artifact.entry_name.rfind("tp_surface_", 0) == 0,
     stem + " entry uses the content-addressed tp_surface_ convention");
  ok(artifact.entry_name.size() ==
         std::string("tp_surface_").size() + 16,
     stem + " entry carries a 16-digit content hash");
  ok(artifact.hash.size() == 16, stem + " artifact records the hash token");
  ok(artifact.entry_name == "tp_surface_" + artifact.hash,
     stem + " entry and hash agree");
  ok(artifact.source.find("struct " + artifact.context_struct) !=
         std::string::npos,
     stem + " declares the context struct");
  ok(artifact.source.find("struct " + artifact.surface_struct) !=
         std::string::npos,
     stem + " declares the surface struct");
  check_no_interpreter(artifact);

  ShaderMslArtifact again;
  ShaderMslError again_error;
  ok(emit_shader_program_msl(program, ShaderMslOptions(), &again,
                             &again_error),
     "re-emit " + stem + ": " + again_error.format());
  ok(again.source == artifact.source, stem + " MSL is deterministic");
  ok(again.manifest_json == artifact.manifest_json,
     stem + " manifest is deterministic");
  ok(shader_program_hash(program) == shader_program_hash(program),
     stem + " content hash is stable");

  std::string json_error;
  json::ValuePtr manifest = json::parse(artifact.manifest_json, &json_error);
  ok(manifest && manifest->is_object(),
     stem + " manifest parses: " + json_error);
  ok(manifest && manifest->s("kind") == "node_graph_msl",
     stem + " manifest declares the node graph path");
  ok(manifest && manifest->s("entry") == artifact.entry_name,
     stem + " manifest records the entry");
  ok(manifest && manifest->s("hash") == "0x" + artifact.hash,
     stem + " manifest records the hash");
  ok(manifest && manifest->s("source_generation").find("no opcode") !=
         std::string::npos,
     stem + " manifest states the no-interpreter contract");
  const json::Value* channels = manifest ? manifest->at("channels").get() : nullptr;
  ok(channels && channels->kind == json::Value::kArray &&
         channels->arr.size() == 20,
     stem + " manifest lists the 20 ABI channels");

  std::error_code ec;
  std::filesystem::create_directories("build/shader_msl", ec);
  const std::string msl = "build/shader_msl/" + stem + ".msl";
  const std::string air = "build/shader_msl/" + stem + ".air";
  write_text(msl, artifact.source);
  write_text("build/shader_msl/" + stem + ".manifest.json",
             artifact.manifest_json);
  ok(metal_compile(msl, air),
     stem + " generated MSL compiles with the Metal toolchain");
  return artifact;
}

}  // namespace

int main() {
  std::string err;

  ShaderProgram graph;
  ok(compile_materialx_shader_text(kGraph, "graph.mtlx", "M", &graph, &err),
     "math graph compiles: " + err);
  const ShaderMslArtifact graph_artifact = emit_program(graph, "graph");

  ShaderProgram image;
  ok(compile_materialx_shader_text(kImage, "image.mtlx", "M", &image, &err),
     "image graph compiles: " + err);
  const ShaderMslArtifact image_artifact = emit_program(image, "image");
  {
    std::string json_error;
    json::ValuePtr manifest =
        json::parse(image_artifact.manifest_json, &json_error);
    const json::Value* images = manifest ? manifest->at("images").get() : nullptr;
    ok(images && images->kind == json::Value::kArray &&
           images->arr.size() == 1,
       "image graph manifest lists one texture binding");
    ok(image_artifact.source.find("texture2d<float> image0") !=
           std::string::npos,
       "image graph emits a texture parameter");
    ok(image_artifact.source.find("tp_sample_") != std::string::npos,
       "image graph emits the shared sampler helper");
  }

  ShaderProgram synthetic = synthetic_program();
  const ShaderMslArtifact synthetic_artifact =
      emit_program(synthetic, "all_ops");
  {
    std::string json_error;
    json::ValuePtr manifest =
        json::parse(synthetic_artifact.manifest_json, &json_error);
    ok(manifest && manifest->d("op_count") ==
                       double(synthetic.ops.size()),
       "all-ops manifest records the op count");
  }

  // The hash is content, not a name: the same graph in another document and
  // with another material name must produce the same generated code.
  ShaderProgram renamed = graph;
  renamed.document = "other.mtlx";
  renamed.material_name = "Other";
  renamed.shader_name = "OtherSR";
  ok(shader_program_hash(renamed) == shader_program_hash(graph),
     "graph hash ignores document/material/shader names");
  ShaderMslArtifact renamed_artifact;
  ShaderMslError renamed_error;
  ok(emit_shader_program_msl(renamed, ShaderMslOptions(), &renamed_artifact,
                             &renamed_error),
     "renamed graph emits: " + renamed_error.format());
  ok(renamed_artifact.entry_name == graph_artifact.entry_name,
     "renamed graph keeps the same internal entry name");
  ok(renamed_artifact.source == graph_artifact.source,
     "renamed graph keeps the same generated source");
  {
    std::string json_error;
    json::ValuePtr manifest =
        json::parse(renamed_artifact.manifest_json, &json_error);
    ok(manifest && manifest->s("material") == "Other",
       "manifest still records the diagnostic material name");
  }

  // A changed graph changes the name.
  ShaderProgram changed = graph;
  changed.ops.push_back(ShaderOpCode{});
  changed.ops.back().op = kShaderOpConst;
  changed.base_color.count += 1;
  ok(shader_program_hash(changed) != shader_program_hash(graph),
     "a changed graph changes the content hash");

  // Image identity is part of the program: the same authored path resolving
  // elsewhere must not reuse another document's compiled texture binding.
  ShaderProgram resolved = image;
  resolved.images[0].resolved = "other/dummy.tga";
  ok(shader_program_hash(resolved) != shader_program_hash(image),
     "a different resolved image changes the content hash");

  std::printf("shader_msl_smoke: PASS (%d checks)\n", checks);
  return 0;
}
