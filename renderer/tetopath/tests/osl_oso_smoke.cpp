// tetopath — .oso reader gate (docs/design/29 §2, docs/design/29-osl-gpu-compiler.md O0).
//
// The six-program corpus is compiled by tests/osl_corpus.sh with the pinned
// oslc (1.15.3). This test parses every .oso, reproduces the committed
// parameter/op/hash dump, and checks that malformed input and unknown opcodes
// are loud errors. It never links OSL.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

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

std::string hex_hash(uint64_t value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "0x%016llx",
                static_cast<unsigned long long>(value));
  return buffer;
}

std::string type_string(const TypeSpec& type) {
  std::string out;
  if (type.closure) out = "closure ";
  if (type.base == BaseType::kStruct) {
    out += "struct " + type.struct_name;
  } else {
    out += base_type_name(type.base);
  }
  if (type.array_len == -1) {
    out += "[]";
  } else if (type.array_len > 0) {
    out += "[" + std::to_string(type.array_len) + "]";
  }
  return out;
}

std::string defaults_json(const Symbol& symbol) {
  std::string out = "[";
  for (size_t i = 0; i < symbol.defaults.size(); ++i) {
    if (i) out += ",";
    const DefaultValue& value = symbol.defaults[i];
    std::string escaped;
    json::write_string(value.text, &escaped);
    out += escaped;
  }
  out += "]";
  return out;
}

void print_summary(const Program& program, const std::string& file) {
  std::printf("file=%s\n", file.c_str());
  std::printf("shader=%s\n", program.name.c_str());
  std::printf("type=%s\n", program.shader_type.c_str());
  std::printf("ops=%zu\n", program.instructions.size());
  std::printf("hash=%s\n", hex_hash(canonical_hash(program)).c_str());
  for (const Symbol& symbol : program.symbols) {
    if (symbol.kind != SymbolKind::kParam &&
        symbol.kind != SymbolKind::kOutputParam)
      continue;
    std::printf("param=%s|%s|%s|%s\n", symbol.name.c_str(),
                type_string(symbol.type).c_str(),
                symbol.kind == SymbolKind::kOutputParam ? "output" : "input",
                defaults_json(symbol).c_str());
  }
}

const json::Value* find_program(const json::Value& root,
                                const std::string& file) {
  const json::Value* programs = root.at("programs").get();
  if (!programs || programs->kind != json::Value::kArray) return nullptr;
  for (const auto& entry : programs->arr) {
    if (entry && entry->s("file") == file) return entry.get();
  }
  return nullptr;
}

void check_program(const std::string& dir, const json::Value& expected) {
  const std::string file = expected.s("file");
  const std::string path = dir + "/" + file;
  Program program;
  ParseError error;
  ok(parse_oso_file(path, &program, &error),
     "parse " + path + (error.message.empty() ? "" : ": " + error.format()));
  ok(program.name == expected.s("shader"),
     file + " shader name is " + program.name);
  ok(program.shader_type == expected.s("type"),
     file + " shader type is " + program.shader_type);
  ok(program.instructions.size() ==
         static_cast<size_t>(expected.d("ops")),
     file + " op count is " + std::to_string(program.instructions.size()));
  const std::string hash = hex_hash(canonical_hash(program));
  ok(hash == expected.s("hash"), file + " canonical hash is " + hash);

  // The canonical form must not leak absolute source paths, or the hash would
  // be machine-dependent.
  const std::string dump = canonical_dump(program);
  ok(dump.find("/Users/") == std::string::npos,
     file + " canonical dump has no absolute user path");
  ok(dump.find("/tmp/") == std::string::npos,
     file + " canonical dump has no absolute tmp path");

  // Parsing twice is deterministic.
  Program again;
  ParseError again_error;
  ok(parse_oso(dump, &again, &again_error),
     "canonical dump re-parses: " + again_error.format());
  ok(canonical_hash(again) == canonical_hash(program),
     file + " canonical dump is stable");

  // Parameter reflection matches the committed table.
  std::vector<const Symbol*> params;
  for (const Symbol& symbol : program.symbols) {
    if (symbol.kind == SymbolKind::kParam ||
        symbol.kind == SymbolKind::kOutputParam)
      params.push_back(&symbol);
  }
  const json::Value* expected_params = expected.at("params").get();
  ok(expected_params && expected_params->kind == json::Value::kArray,
     file + " expected params is an array");
  ok(params.size() == expected_params->arr.size(),
     file + " parameter count is " + std::to_string(params.size()));
  for (size_t i = 0; i < params.size() && i < expected_params->arr.size();
       ++i) {
    const json::Value& want = *expected_params->arr[i];
    const Symbol& got = *params[i];
    const std::string label = file + " param " + want.s("name");
    ok(got.name == want.s("name"), label + " name");
    ok(type_string(got.type) == want.s("type"), label + " type");
    ok((got.kind == SymbolKind::kOutputParam) == want.boolean_of("output"),
       label + " output flag");
    const json::Value* defaults = want.at("defaults").get();
    ok(defaults && defaults->kind == json::Value::kArray,
       label + " defaults array");
    ok(defaults->arr.size() == got.defaults.size(), label + " default count");
    for (size_t d = 0; d < defaults->arr.size() && d < got.defaults.size();
         ++d) {
      ok(got.defaults[d].text == defaults->arr[d]->str,
         label + " default " + std::to_string(d));
    }
  }
}

void check_errors() {
  Program program;
  ParseError error;
  ok(!parse_oso("OpenShadingLanguage 1.00\nshader s\ncode ___main___\n"
                "\tbogus_op a b\n\tend\n",
                &program, &error),
     "unknown opcode is rejected");
  ok(error.message.find("unknown opcode") != std::string::npos,
     "unknown opcode error names the opcode");

  ok(!parse_oso("shader s\n", &program, &error),
     "missing header is rejected");
  ok(!parse_oso("OpenShadingLanguage 1.00\nshader s\nparam wat x 0\n"
                "code ___main___\n\tend\n",
                &program, &error),
     "unknown type is rejected");
  ok(!parse_oso("OpenShadingLanguage 1.00\nshader s\n\tend\n", &program,
                &error),
     "instruction before code marker is rejected");
  ok(!parse_oso("OpenShadingLanguage 1.00\nshader s\nparam float x 0 "
                "%read{1}\ncode ___main___\n\tend\n",
                &program, &error),
     "malformed hint is rejected");
  ok(!parse_oso_file("/nonexistent/tetopath-o0.oso", &program, &error),
     "missing file is rejected");

  ok(is_known_opcode("add"), "add is a known opcode");
  ok(is_known_opcode("functioncall"), "functioncall is a known opcode");
  ok(!is_known_opcode("definitely_not_an_opcode"),
     "an invented opcode is not known");

  // A valid minimal program still parses.
  ok(parse_oso("OpenShadingLanguage 1.00\nshader s\nparam float x 0\n"
               "code ___main___\n\tassign x $const1\n\tend\n",
               &program, &error),
     "minimal program parses: " + error.format());
  ok(program.symbols.size() == 1 && program.instructions.size() == 2,
     "minimal program has one symbol and two ops");
}

}  // namespace

int main(int argc, char** argv) {
  std::string dir = "build/osl_corpus";
  std::string expected_path = "tests/osl/corpus/expected.json";
  bool summary = false;
  std::vector<std::string> files;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--summary") {
      summary = true;
    } else if (arg == "--dir" && i + 1 < argc) {
      dir = argv[++i];
    } else if (arg == "--expected" && i + 1 < argc) {
      expected_path = argv[++i];
    } else if (arg.rfind("--", 0) != 0) {
      files.push_back(arg);
    } else {
      std::fprintf(stderr, "usage: %s [--summary] [--dir DIR] [--expected FILE]\n",
                   argv[0]);
      return 2;
    }
  }

  if (summary) {
    for (const std::string& file : files) {
      Program program;
      ParseError error;
      if (!parse_oso_file(file, &program, &error)) {
        std::fprintf(stderr, "%s: %s\n", file.c_str(), error.format().c_str());
        return 1;
      }
      print_summary(program, file);
    }
    return 0;
  }

  const std::string text = read_text(expected_path);
  ok(!text.empty(), "expected corpus table exists: " + expected_path);
  std::string parse_error;
  json::ValuePtr root = json::parse(text, &parse_error);
  ok(root && root->is_object(),
     "expected corpus table parses: " + parse_error);
  const json::Value* programs = root->at("programs").get();
  ok(programs && programs->kind == json::Value::kArray,
     "expected corpus table has programs");
  ok(programs->arr.size() == 6, "corpus has six programs");

  for (const auto& entry : programs->arr) check_program(dir, *entry);
  check_errors();

  std::printf("osl_oso_smoke: PASS (%d checks)\n", checks);
  return 0;
}
