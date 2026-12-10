// tetopath — O1 IR + MSL emitter gate (docs/design/29-osl-gpu-compiler.md O1,
// docs/design/29 §2/§9).
//
// This test is hermetic: it reads the committed `.oso` fixture, builds the
// structured IR, emits MSL, and (unless TETOPATH_OSL_METAL=0) compiles that
// MSL with the pinned Xcode Metal toolchain. It never invokes oslc and never
// links OSL.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "osl/ir.h"
#include "osl/msl_emitter.h"
#include "osl/oso_reader.h"
#include "tetopath/json.h"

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

const ir::Stmt* find_inline(const std::vector<ir::Stmt>& stmts,
                            std::string* name) {
  for (const ir::Stmt& stmt : stmts) {
    if (stmt.kind == ir::Stmt::Kind::kInline) {
      if (name) *name = stmt.inline_name;
      return &stmt;
    }
    if (stmt.kind == ir::Stmt::Kind::kIf) {
      if (const ir::Stmt* found = find_inline(stmt.then_body, name))
        return found;
      if (const ir::Stmt* found = find_inline(stmt.else_body, name))
        return found;
    }
    if (stmt.kind == ir::Stmt::Kind::kLoop) {
      if (const ir::Stmt* found = find_inline(stmt.init, name)) return found;
      if (const ir::Stmt* found = find_inline(stmt.cond_body, name)) return found;
      if (const ir::Stmt* found = find_inline(stmt.body, name)) return found;
      if (const ir::Stmt* found = find_inline(stmt.iter, name)) return found;
    }
  }
  return nullptr;
}

const ir::Stmt* find_loop(const std::vector<ir::Stmt>& stmts) {
  for (const ir::Stmt& stmt : stmts) {
    if (stmt.kind == ir::Stmt::Kind::kLoop) return &stmt;
  }
  return nullptr;
}

void check_mandelbulb(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.name == "mandelbulb", "fixture is the Mandelbulb shader");
  ok(program.instructions.size() == 53, "fixture has 53 .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.shader_name == "mandelbulb", "IR keeps the shader name");
  ok(module.source_ops == 53, "IR records the source op count");
  ok(module.closure_count == 0, "Mandelbulb has no closures");
  ok(module.params.size() == 5, "Mandelbulb has five input parameters");
  ok(module.outputs.size() == 2, "Mandelbulb has two outputs");
  ok(module.functions.size() == 1, "Mandelbulb has one code section");
  ok(module.main_function == 0, "the main section is selected");

  const ir::Function& main = module.functions[0];
  ok(main.name == "___main___", "main section is ___main___");
  ok(main.body.size() == 14,
     "top level has 14 statements (got " + std::to_string(main.body.size()) +
         ")");
  ok(main.body.back().kind == ir::Stmt::Kind::kEnd, "top level ends with end");

  const ir::Stmt* loop = find_loop(main.body);
  ok(loop != nullptr, "top level contains the Mandelbulb loop");
  ok(loop && loop->loop_kind == ir::LoopKind::kFor, "it is a for loop");
  ok(loop && loop->init.size() == 1, "for init has one statement");
  ok(loop && loop->cond_body.size() == 4,
     "for condition has four statements (got " +
         std::to_string(loop ? loop->cond_body.size() : 0) + ")");
  ok(loop && loop->body.size() == 28,
     "for body has 28 statements (got " +
         std::to_string(loop ? loop->body.size() : 0) + ")");
  ok(loop && loop->iter.size() == 1, "for iterator has one statement");

  if (loop) {
    ok(loop->cond_body.size() >= 3 &&
           loop->cond_body[2].kind == ir::Stmt::Kind::kIf,
       "the short-circuit && is a nested if in the loop condition");
    if (loop->cond_body.size() >= 3 &&
        loop->cond_body[2].kind == ir::Stmt::Kind::kIf) {
      ok(loop->cond_body[2].then_body.size() == 3,
         "the short-circuit if has a three-statement then block");
      ok(loop->cond_body[2].else_body.empty(),
         "the short-circuit if has no else block");
    }
    std::string inline_name;
    const ir::Stmt* inlined = find_inline(loop->body, &inline_name);
    ok(inlined != nullptr, "the clamp() functioncall is in the loop body");
    ok(inline_name == "clamp", "the inlined function is clamp");
    ok(inlined && inlined->inline_body.size() == 2,
       "clamp's body has min and max ops");
  }

  const std::string dump = ir::dump_ir(module);
  ok(dump.find("module mandelbulb") != std::string::npos,
     "IR dump names the module");
  ok(dump.find("closures 0") != std::string::npos,
     "IR dump records zero closures");
  ok(dump.find("inline \"clamp\"") != std::string::npos,
     "IR dump shows the inlined call");
  ok(dump.find("/Users/") == std::string::npos,
     "IR dump has no absolute user path");

  ir::Module again;
  ir::IrError again_error;
  ok(ir::build_ir(program, &again, &again_error),
     "rebuild IR: " + again_error.format());
  ok(ir::hash_ir(again) == ir::hash_ir(module), "IR hash is deterministic");
  ok(ir::dump_ir(again) == dump, "IR dump is deterministic");
  ir::Module renamed = module;
  renamed.shader_name = "renamed_for_diagnostics";
  ok(ir::hash_ir(renamed) == ir::hash_ir(module),
     "IR hash ignores the diagnostic module name");

  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, MslEmitOptions(), &artifact, &emit_error),
     "emit MSL: " + emit_error.format());
  MslArtifact renamed_artifact;
  MslError renamed_error;
  ok(emit_msl(renamed, MslEmitOptions(), &renamed_artifact, &renamed_error),
     "renamed module emits: " + renamed_error.format());
  ok(renamed_artifact.entry_name == artifact.entry_name,
     "renamed module keeps the content-addressed entry");
  ok(renamed_artifact.source == artifact.source,
     "renamed module keeps the generated MSL");
  ok(artifact.entry_name.rfind("osl_sdf_", 0) == 0,
     "entry starts with osl_sdf_");
  ok(artifact.entry_name.size() == std::string("osl_sdf_").size() + 16,
     "entry carries a 16-digit content hash (got " + artifact.entry_name + ")");
  ok(artifact.params_struct.rfind("osl_params_", 0) == 0,
     "parameter struct uses the content-addressed name");
  ok(artifact.result_struct.rfind("osl_result_", 0) == 0,
     "result struct uses the content-addressed name");
  ok(artifact.source.find("struct " + artifact.params_struct) !=
         std::string::npos,
     "MSL declares the parameter struct");
  ok(artifact.source.find("struct " + artifact.result_struct) !=
         std::string::npos,
     "MSL declares the result struct");
  ok(artifact.source.find("constant " + artifact.params_struct + " &params") !=
         std::string::npos,
     "MSL entry takes the parameter block");
  ok(artifact.source.find("float3 osl_P") != std::string::npos,
     "MSL entry takes P");
  ok(artifact.source.find("while (true)") != std::string::npos,
     "the for loop is emitted as a bounded while");
  ok(artifact.source.find("$") == std::string::npos,
     "MSL contains no .oso symbol punctuation");
  ok(artifact.source.find("inline") == std::string::npos,
     "MSL contains no C++ inline keyword from the IR dump");

  std::string json_error;
  json::ValuePtr manifest = json::parse(artifact.manifest_json, &json_error);
  ok(manifest && manifest->is_object(), "manifest parses: " + json_error);
  ok(manifest && manifest->s("kind") == "osl_msl",
     "manifest declares the OSL source-generation path");
  ok(manifest && manifest->s("role") == "sdf", "manifest role is sdf");
  ok(manifest && manifest->s("entry") == artifact.entry_name,
     "manifest records the entry");
  ok(manifest && manifest->s("shader") == "mandelbulb",
     "manifest keeps the source shader name for diagnostics");
  ok(manifest && manifest->d("closure_count") == 0,
     "manifest records zero closures");
  ok(manifest && manifest->d("source_ops") == 53,
     "manifest records the source op count");
  const json::Value* params = manifest ? manifest->at("params").get() : nullptr;
  const json::Value* outputs =
      manifest ? manifest->at("outputs").get() : nullptr;
  ok(params && params->kind == json::Value::kArray && params->arr.size() == 5,
     "manifest lists five parameters");
  ok(outputs && outputs->kind == json::Value::kArray && outputs->arr.size() == 2,
     "manifest lists two outputs");
  ok(manifest && manifest->s("ir_hash").rfind("0x", 0) == 0,
     "manifest records the IR hash");
  ok(manifest && manifest->s("hash") == manifest->s("ir_hash"),
     "manifest exposes the shared content-hash key");
  const json::Value* source_map =
      manifest ? manifest->at("source_map").get() : nullptr;
  ok(source_map && source_map->kind == json::Value::kArray &&
         !source_map->arr.empty(),
     "manifest records a source map");
  ok(source_map && !source_map->arr.empty() &&
         source_map->arr[0]->d("msl_line") > 0 &&
         source_map->arr[0]->d("osl_line") > 0,
     "source map entries carry generated and OSL lines");
  ok(artifact.source.find("// @osl ") != std::string::npos,
     "generated MSL carries OSL line markers");
  ok(artifact.source.find("mandelbulb") == std::string::npos,
     "generated MSL does not embed the authoring name");

  // Persist the artifact next to the other build outputs; the shell gate and a
  // human both need the generated source when Metal rejects it.
  std::error_code ec;
  std::filesystem::create_directories("build/osl_ir", ec);
  write_text("build/osl_ir/mandelbulb.msl", artifact.source);
  write_text("build/osl_ir/mandelbulb.manifest.json", artifact.manifest_json);

  ok(metal_compile("build/osl_ir/mandelbulb.msl", "build/osl_ir/mandelbulb.air"),
     "generated MSL compiles with the Metal toolchain");
}

void check_param_init_if(const std::string& fixture) {
  // regression: oslc numbers .oso jump targets globally across sections.
  // `code Vector` (the `Vector = P` parameter default) precedes ___main___,
  // so a per-section index would shift the statement-if's done target by one
  // and pull `x = a` into the then block.
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());
  ok(program.sections.size() == 2, "fixture has two .oso code sections");
  ok(program.sections[0] == "Vector" && program.sections[1] == "___main___",
     "the Vector parameter default precedes ___main___");
  ok(program.instructions.size() == 8, "fixture has eight .oso ops");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.source_ops == 8, "IR counts ops across every code section");
  ok(module.functions.size() == 2, "IR keeps both code sections");
  ok(module.main_function == 1, "the main section is selected");
  ok(module.functions[0].name == "Vector" &&
         module.functions[0].body.size() == 1,
     "the parameter default is its own section");

  const ir::Function& main = module.functions[1];
  ok(main.name == "___main___", "main section is ___main___");
  const ir::Stmt* branch = nullptr;
  for (const ir::Stmt& stmt : main.body) {
    if (stmt.kind == ir::Stmt::Kind::kIf) branch = &stmt;
  }
  ok(branch != nullptr, "main contains the statement if");
  ok(branch && branch->then_body.size() == 2,
     "the then block ends before the op after the if (got " +
         std::to_string(branch ? branch->then_body.size() : 0) + ")");
  ok(branch && branch->else_body.empty(), "the statement if has no else");
  if (branch) {
    ok(branch->then_body[0].kind == ir::Stmt::Kind::kOp &&
           branch->then_body[0].op.op == "assign",
       "the then block starts with the x = 1 assignment");
    ok(branch->then_body[1].kind == ir::Stmt::Kind::kOp &&
           branch->then_body[1].op.op == "sub",
       "the then block ends with the a -= Width update");
  }
}


void check_struct_param(const std::string& fixture) {
  // oslc emits a struct parameter as a container plus dotted field params
  // (`param struct color4 Cin` then `param color Cin.rgb`). The transport
  // binds the fields; the aggregate itself owns no storage.
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  ok(module.params.size() == 4,
     "IR lists the container and its three fields (got " +
         std::to_string(module.params.size()) + ")");

  int container = -1;
  int rgb = -1;
  int alpha = -1;
  int gain = -1;
  for (size_t i = 0; i < module.values.size(); ++i) {
    const ir::Value& value = module.values[i];
    if (value.name == "Cin") container = static_cast<int>(i);
    if (value.name == "Cin.rgb") rgb = static_cast<int>(i);
    if (value.name == "Cin.a") alpha = static_cast<int>(i);
    if (value.name == "Gain") gain = static_cast<int>(i);
  }
  ok(container >= 0 && rgb >= 0 && alpha >= 0 && gain >= 0,
     "IR keeps the aggregate and dotted field symbols");
  ok(ir::is_struct_container(module, container),
     "Cin is a dotted-field container");
  ok(!ir::is_struct_container(module, rgb) &&
         !ir::is_struct_container(module, alpha) &&
         !ir::is_struct_container(module, gain),
     "dotted fields and scalar params are not containers");

  MslEmitOptions options;
  options.role = "surface";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit MSL: " + emit_error.format());
  ok(artifact.params.size() == 3,
     "only the dotted fields and Gain are transported (got " +
         std::to_string(artifact.params.size()) + ")");
  ok(artifact.params[0].name == "Cin.rgb" &&
         artifact.params[0].offset == 0 && artifact.params[0].bytes == 16,
     "Cin.rgb is the first aligned float3 parameter");
  ok(artifact.params[1].name == "Cin.a" && artifact.params[1].offset == 16 &&
         artifact.params[1].bytes == 4,
     "Cin.a follows the rgb field");
  ok(artifact.params[2].name == "Gain" && artifact.params[2].offset == 20 &&
         artifact.params[2].bytes == 4,
     "Gain follows the struct fields");
  ok(artifact.param_block_bytes == 32,
     "the parameter block keeps float3 alignment (got " +
         std::to_string(artifact.param_block_bytes) + ")");
  ok(artifact.source.find("float3 Cin_rgb;") != std::string::npos,
     "the rgb field is a mangled MSL member");
  ok(artifact.source.find("float Cin_a;") != std::string::npos,
     "the alpha field is a mangled MSL member");
  ok(artifact.source.find("params.Cin_rgb") != std::string::npos,
     "the entry binds the dotted field from the parameter block");
  ok(artifact.source.find("struct color4 Cin") == std::string::npos,
     "the aggregate is not emitted as an MSL member");
  ok(artifact.source.find("struct color4") == std::string::npos,
     "the generated MSL declares no struct type");
  ok(artifact.manifest_json.find("\"param_tail\": \"c3_f1_f1\"") !=
         std::string::npos,
     "the wave tail reflects the fields, not the aggregate");

  // A program that uses the aggregate as a value needs a generated MSL
  // struct, which is outside the dotted-field slice. Name the refusal.
  Program whole = program;
  Instruction use;
  use.section = whole.instructions.back().section;
  use.op = "assign";
  use.args = {"albedo", "Cin"};
  use.argrw = "wr";
  whole.instructions.insert(whole.instructions.end() - 1, use);
  ir::Module whole_module;
  ir::IrError whole_error;
  ok(ir::build_ir(whole, &whole_module, &whole_error),
     "whole-struct IR builds: " + whole_error.format());
  MslArtifact refused;
  MslError refused_error;
  ok(!emit_msl(whole_module, options, &refused, &refused_error),
     "a whole-struct operand is refused");
  ok(refused_error.message.find("'Cin' is used as a whole value") !=
         std::string::npos,
     "the refusal names the aggregate: " + refused_error.format());

  std::error_code ec;
  std::filesystem::create_directories("build/osl_ir", ec);
  write_text("build/osl_ir/struct_param.msl", artifact.source);
  ok(metal_compile("build/osl_ir/struct_param.msl",
                   "build/osl_ir/struct_param.air"),
     "generated struct-param MSL compiles with the Metal toolchain");
}

void check_early_return_array(const std::string& fixture) {
  // oslc lowers a runtime-valued local array initializer to `aassign` stores
  // and writes an inlined function's result local before `return`. The emitter
  // lowers the store directly and turns the early return into a named flag plus
  // `break` out of the inline body, so no `goto` or real MSL call is needed.
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());

  int aassign = 0;
  for (const Instruction& inst : program.instructions)
    if (inst.op == "aassign") ++aassign;
  ok(aassign == 3, "the fixture has three aassign stores (got " +
                       std::to_string(aassign) + ")");

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build IR: " + ir_error.format());
  int inline_returns = 0;
  const ir::Stmt* inlined = find_inline(module.functions[module.main_function].body,
                                        nullptr);
  ok(inlined != nullptr, "the pick() call is an inlined body");
  if (inlined) {
    for (const ir::Stmt& stmt : inlined->inline_body) {
      if (stmt.kind == ir::Stmt::Kind::kReturn) ++inline_returns;
      for (const ir::Stmt& nested : stmt.then_body)
        if (nested.kind == ir::Stmt::Kind::kReturn) ++inline_returns;
    }
  }
  ok(inline_returns == 2,
     "the inlined body keeps two early returns (got " +
         std::to_string(inline_returns) + ")");

  MslEmitOptions options;
  options.role = "surface";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit MSL: " + emit_error.format());
  ok(artifact.source.find("values[vconst1] = u;") != std::string::npos,
     "the array elements are stored by index");
  ok(artifact.source.find("osl_fnret_0 = true;") != std::string::npos,
     "the early return sets the inline exit flag");
  ok(artifact.source.find("if (osl_fnret_0) break;") != std::string::npos,
     "the inline body exits on the flag");

  std::error_code ec;
  std::filesystem::create_directories("build/osl_ir", ec);
  write_text("build/osl_ir/early_return_array.msl", artifact.source);
  ok(metal_compile("build/osl_ir/early_return_array.msl",
                   "build/osl_ir/early_return_array.air"),
     "generated early-return/array MSL compiles with the Metal toolchain");
}

void check_corpus(const std::string& corpus_dir) {
  std::error_code ec;
  if (!std::filesystem::is_directory(corpus_dir, ec)) {
    std::printf("osl_ir_smoke: corpus %s absent, skipping corpus IR checks\n",
                corpus_dir.c_str());
    return;
  }
  std::vector<std::string> files;
  for (const auto& entry : std::filesystem::directory_iterator(corpus_dir)) {
    if (entry.path().extension() == ".oso") files.push_back(entry.path().string());
  }
  ok(files.size() == 6, "corpus exposes six .oso programs");
  std::filesystem::create_directories("build/osl_ir/corpus", ec);

  for (const std::string& file : files) {
    const std::string stem = std::filesystem::path(file).stem().string();
    Program program;
    ParseError parse_error;
    ok(parse_oso_file(file, &program, &parse_error),
       "parse corpus " + stem + ": " + parse_error.format());
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error),
       "IR for corpus " + stem + ": " + ir_error.format());
    ok(module.shader_name == program.name, stem + " IR keeps the shader name");

    MslArtifact artifact;
    MslError emit_error;
    const bool supported = stem == "bounded_loop" || stem == "constant" ||
                           stem == "sdf_sphere" || stem == "vector_math";
    if (supported) {
      ok(emit_msl(module, MslEmitOptions(), &artifact, &emit_error),
         "emit corpus " + stem + ": " + emit_error.format());
      const std::string msl = "build/osl_ir/corpus/" + stem + ".msl";
      const std::string air = "build/osl_ir/corpus/" + stem + ".air";
      write_text(msl, artifact.source);
      ok(metal_compile(msl, air), "corpus " + stem + " MSL compiles");
    } else if (stem == "texture_lookup") {
      ok(!emit_msl(module, MslEmitOptions(), &artifact, &emit_error),
         "texture_lookup is refused by the O1 emitter");
      ok(emit_error.format().find("O2") != std::string::npos,
         "texture_lookup error names the O2 slice");
    } else if (stem == "branch") {
      ok(!emit_msl(module, MslEmitOptions(), &artifact, &emit_error),
         "branch is refused until string outputs are in the runtime");
    }
  }
}

void check_printf_emit(const std::string& fixture) {
  Program program;
  ParseError parse_error;
  ok(parse_oso_file(fixture, &program, &parse_error),
     "parse " + fixture + ": " + parse_error.format());

  ir::Module module;
  ir::IrError ir_error;
  ok(ir::build_ir(program, &module, &ir_error),
     "build printf IR: " + ir_error.format());
  ok(module.shader_name == "printf_probe", "printf fixture shader name");

  MslEmitOptions options;
  options.role = "surface";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, options, &artifact, &emit_error),
     "emit printf MSL: " + emit_error.format());
  ok(artifact.print_sites.size() == 3,
     "fixture reflects three printf sites (got " +
         std::to_string(artifact.print_sites.size()) + ")");
  if (artifact.print_sites.size() == 3) {
    const OslPrintSite& scalar = artifact.print_sites[0];
    ok(scalar.line == 7, "first printf line is 7");
    ok(scalar.format == "gain=%f int=%d\n",
       "first printf format: " + scalar.format);
    ok(scalar.args.size() == 2, "first printf has two arguments");
    ok(scalar.args.size() == 2 &&
           scalar.args[0].kind == OslPrintArg::Kind::kFloat,
       "gain is a float slot");
    ok(scalar.args.size() == 2 &&
           scalar.args[1].kind == OslPrintArg::Kind::kInt,
       "7 is an int slot");

    // OSL expands a triple to three scalar convsersions separated by spaces.
    const OslPrintSite& aggregate = artifact.print_sites[1];
    ok(aggregate.format == "tint=%f %f %f label=%s\n",
       "color expands to three float conversions: " + aggregate.format);
    ok(aggregate.args.size() == 4, "tint printf has four metadata entries");
    ok(aggregate.args.size() == 4 &&
           aggregate.args[3].kind == OslPrintArg::Kind::kString &&
           aggregate.args[3].text == "ok",
       "the string argument is compile-time text");

    const OslPrintSite& literal = artifact.print_sites[2];
    ok(literal.format == "plain %% done\n",
       "literal percent stays escaped: " + literal.format);
    ok(literal.args.empty(), "literal percent consumes no argument");
  }

  ok(artifact.source.find("struct OslPrintRecord") != std::string::npos,
     "generated MSL carries the print record");
  ok(artifact.source.find("osl_print_reserve(osl_print_ring)") !=
         std::string::npos,
     "generated MSL reserves a ring slot");
  ok(artifact.source.find("device OslPrintRing *osl_print_ring") !=
         std::string::npos,
     "typed entry takes the ring pointer");
  ok(artifact.source.find("device OslPrintRing *print_ring") !=
         std::string::npos,
     "link wrapper forwards the ring pointer");

  std::string json_error;
  json::ValuePtr manifest = json::parse(artifact.manifest_json, &json_error);
  ok(manifest != nullptr, "printf manifest parses: " + json_error);
  const json::ValuePtr sites = manifest ? manifest->at("print_sites") : nullptr;
  ok(sites && sites->arr.size() == 3,
     "manifest reflects three printf sites");

  const std::string msl = "build/osl_ir/printf_probe.msl";
  const std::string air = "build/osl_ir/printf_probe.air";
  write_text(msl, artifact.source);
  write_text("build/osl_ir/printf_probe.manifest.json",
             artifact.manifest_json);
  ok(metal_compile(msl, air), "generated printf MSL compiles with Metal");

  // Unsupported or malformed calls are named refusals, never silent drops.
  auto emit_text = [&](const std::string& source, const std::string& role,
                       MslArtifact* out, MslError* err) {
    Program parsed;
    ParseError parse;
    if (!parse_oso(source, &parsed, &parse)) {
      err->message = "parse: " + parse.format();
      return false;
    }
    ir::Module built;
    ir::IrError built_error;
    if (!ir::build_ir(parsed, &built, &built_error)) {
      err->message = "ir: " + built_error.format();
      return false;
    }
    MslEmitOptions options;
    options.role = role;
    return emit_msl(built, options, out, err);
  };

  {
    MslArtifact refused;
    MslError error;
    ok(!emit_text("OpenShadingLanguage 1.00\nshader dyn\n"
                  "param string fmt\n"
                  "oparam color albedo 0 0 0\n"
                  "const int $const0 7\n"
                  "code ___main___\n"
                  "\tprintf fmt $const0\n"
                  "\tcolor albedo 0 0 0\n"
                  "\tend\n",
                  "surface", &refused, &error),
       "emitter refuses a dynamic printf format");
    ok(error.format().find("compile-time string constant") !=
           std::string::npos,
       "dynamic format error names the constant requirement");
  }
  {
    MslArtifact refused;
    MslError error;
    ok(!emit_text("OpenShadingLanguage 1.00\nshader missing\n"
                  "oparam color albedo 0 0 0\n"
                  "const string $const0 \"%d %d\\n\"\n"
                  "const int $const1 1\n"
                  "code ___main___\n"
                  "\tprintf $const0 $const1\n"
                  "\tcolor albedo 0 0 0\n"
                  "\tend\n",
                  "surface", &refused, &error),
       "emitter refuses a missing printf argument");
    ok(error.format().find("expects more arguments") != std::string::npos,
       "missing-argument error names the count");
  }
  {
    MslArtifact refused;
    MslError error;
    ok(!emit_text("OpenShadingLanguage 1.00\nshader extra\n"
                  "oparam color albedo 0 0 0\n"
                  "const string $const0 \"%d\\n\"\n"
                  "const int $const1 1\n"
                  "const int $const2 2\n"
                  "code ___main___\n"
                  "\tprintf $const0 $const1 $const2\n"
                  "\tcolor albedo 0 0 0\n"
                  "\tend\n",
                  "surface", &refused, &error),
       "emitter refuses an extra printf argument");
    ok(error.format().find("but the format string uses") !=
           std::string::npos,
       "extra-argument error names the mismatch");
  }
  {
    MslArtifact refused;
    MslError error;
    ok(!emit_text("OpenShadingLanguage 1.00\nshader pointer\n"
                  "oparam color albedo 0 0 0\n"
                  "const string $const0 \"%p\\n\"\n"
                  "const int $const1 1\n"
                  "code ___main___\n"
                  "\tprintf $const0 $const1\n"
                  "\tcolor albedo 0 0 0\n"
                  "\tend\n",
                  "surface", &refused, &error),
       "emitter refuses %p");
    ok(error.format().find("conversion '%p'") != std::string::npos,
       "%p refusal names the conversion");
  }
  {
    MslArtifact refused;
    MslError error;
    ok(!emit_text("OpenShadingLanguage 1.00\nshader sdf_print\n"
                  "const string $const0 \"%d\\n\"\n"
                  "const int $const1 1\n"
                  "code ___main___\n"
                  "\tprintf $const0 $const1\n"
                  "\tend\n",
                  "sdf", &refused, &error),
       "sdf role refuses printf");
    ok(error.format().find("no debug ring") != std::string::npos,
       "sdf refusal names the missing ring");
  }
  {
    std::string source = "OpenShadingLanguage 1.00\nshader wide\n"
                         "oparam color albedo 0 0 0\n"
                         "const string $const0 \"";
    for (int i = 0; i < 17; ++i) source += "%d ";
    source += "\"\n";
    for (int i = 0; i < 17; ++i)
      source += "const int $const" + std::to_string(i + 1) + " 1\n";
    source += "code ___main___\n\tprintf $const0";
    for (int i = 0; i < 17; ++i)
      source += " $const" + std::to_string(i + 1);
    source += "\n\tcolor albedo 0 0 0\n\tend\n";
    MslArtifact refused;
    MslError error;
    ok(!emit_text(source, "surface", &refused, &error),
       "emitter refuses more than the ring's scalar-slot cap");
    ok(error.format().find("scalar slots") != std::string::npos,
       "slot-cap refusal names the expansion");
  }
}

void check_errors() {
  // Unstructured 1.11 control flow is rejected by name, not guessed at.
  {
    Program program;
    ParseError error;
    ok(parse_oso("OpenShadingLanguage 1.00\nshader old\n"
                 "code ___main___\n\tgoto 1\n\tend\n",
                 &program, &error),
       "1.11 goto parses at the reader layer");
    ir::Module module;
    ir::IrError ir_error;
    ok(!ir::build_ir(program, &module, &ir_error),
       "IR rejects unstructured goto");
    ok(ir_error.message.find("unstructured") != std::string::npos,
       "goto error names the 1.11 vocabulary");
  }

  // Closures are Tier 2 for O1: the IR carries the count, the emitter refuses.
  {
    Program program;
    ParseError error;
    ok(parse_oso("OpenShadingLanguage 1.00\nshader closure_shader\n"
                 "param closure color c\n"
                 "code ___main___\n\tend\n",
                 &program, &error),
       "closure parameter parses");
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error), "closure IR builds");
    ok(module.closure_count == 1, "IR counts one closure");
    MslArtifact artifact;
    MslError emit_error;
    ok(!emit_msl(module, MslEmitOptions(), &artifact, &emit_error),
       "emitter rejects closures");
    ok(emit_error.format().find("closure") != std::string::npos,
       "closure error names the construct");
  }

  // Texture is documented Tier 0 but is O2 runtime work; the emitter must name
  // the slice rather than miscompile it.
  {
    Program program;
    ParseError error;
    ok(parse_oso("OpenShadingLanguage 1.00\nshader tex\n"
                 "param float u 0\nparam float v 0\n"
                 "oparam color sampled 0 0 0\n"
                 "oparam float alpha 1\n"
                 "const string $const0 \"tex.exr\"\n"
                 "const string $const1 \"alpha\"\n"
                 "code ___main___\n"
                 "\ttexture sampled $const0 u v $const1 alpha\n"
                 "\tend\n",
                 &program, &error),
       "texture program parses");
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error), "texture IR builds");
    MslArtifact artifact;
    MslError emit_error;
    ok(!emit_msl(module, MslEmitOptions(), &artifact, &emit_error),
       "emitter rejects texture in O1");
    ok(emit_error.format().find("O2") != std::string::npos,
       "texture error names the O2 slice");
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string fixture = "tests/osl/fixtures/mandelbulb.oso";
  std::string corpus_dir;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--fixture" && i + 1 < argc) {
      fixture = argv[++i];
    } else if (arg == "--corpus" && i + 1 < argc) {
      corpus_dir = argv[++i];
    } else {
      std::fprintf(stderr, "usage: %s [--fixture FILE] [--corpus DIR]\n",
                   argv[0]);
      return 2;
    }
  }

  const std::string text = read_text(fixture);
  ok(!text.empty(), "fixture exists: " + fixture);
  ok(text.find('/') == std::string::npos ||
         text.find("/Users/") == std::string::npos,
     "fixture has no absolute user path");
  check_mandelbulb(fixture);
  check_printf_emit("tests/osl/fixtures/printf_probe.oso");
  check_param_init_if("tests/osl/fixtures/param_init_if.oso");
  check_struct_param("tests/osl/fixtures/struct_param.oso");
  check_early_return_array("tests/osl/fixtures/early_return_array.oso");
  check_errors();
  if (!corpus_dir.empty()) check_corpus(corpus_dir);

  std::printf("osl_ir_smoke: PASS (%d checks)\n", checks);
  return 0;
}
