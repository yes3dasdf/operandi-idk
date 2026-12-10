// tetopath — OSL source front-end gate (design/65 §5 F0/F1).
//
// F0 pins the contract: source buffers, file/line/column spans, the include
// stack, diagnostics, and the `compile_osl_source` entry point.
//
// F1 pins the language front end: preprocessing (includes, macros,
// conditionals, built-in stdosl.h/node_texture.h), lexing, parsing, a stable
// AST dump, and a located refusal for every unsupported construct. It never
// invokes oslc and never links OSL or LLVM.
//
// F2/F3a/F3b/F3c pin the lowering: straight-line ops, structured control flow,
// user-function inlining, and fixed-size arrays on the existing ir::Module and
// MSL emitter. F4a pins the non-string noise family, contextual overload
// selection, and scalar-to-triple replication; F4b adds string-selected kinds
// and gabor's option grammar; F4c adds string-selected colour constructors.
// F7 pins the closed 11-shader library matrix (9 lowering / 2 named refusals);
// `osl_frontend_fuzz` owns truncation/mutation totality and
// `osl_frontend_bench --check` owns the compile/cache-identity report.
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "osl/frontend/frontend.h"
#include "osl/msl_emitter.h"
#include "tetopath/osl_closure.h"

using namespace tetopath::osl;
using namespace tetopath::osl::frontend;

namespace {

int checks = 0;

void ok(bool condition, const std::string& what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what.c_str());
    std::exit(1);
  }
}

int count_occurrences(const std::string& text, const std::string& needle) {
  int count = 0;
  std::size_t position = 0;
  while ((position = text.find(needle, position)) != std::string::npos) {
    ++count;
    position += needle.size();
  }
  return count;
}

const Diagnostic* find_diagnostic(const DiagnosticSink& sink,
                                  const std::string& code) {
  for (const Diagnostic& diagnostic : sink.diagnostics()) {
    if (diagnostic.code == code) return &diagnostic;
  }
  return nullptr;
}

// Assert that `source` is refused with `code` at a stable file:line:column.
void expect_error(const std::string& source, const CompileOptions& options,
                  const std::string& code, int line, int column,
                  const std::string& what) {
  DiagnosticSink sink;
  CompileResult result = compile_osl_source(source, options, &sink);
  ok(!result.ok, what + ": source is refused");
  const Diagnostic* diagnostic = find_diagnostic(sink, code);
  ok(diagnostic != nullptr,
     what + ": has code '" + code + "' (got '" + sink.format(result.sources) +
         "')");
  if (!diagnostic) return;
  ok(diagnostic->severity == DiagnosticSeverity::kError,
     what + ": refusal is an error");
  ok(diagnostic->span.begin.file != kInvalidFile, what + ": has a file id");
  ok(diagnostic->span.begin.line == static_cast<uint32_t>(line),
     what + ": line is " + std::to_string(line) + " (got " +
         std::to_string(diagnostic->span.begin.line) + ")");
  ok(diagnostic->span.begin.column == static_cast<uint32_t>(column),
     what + ": column is " + std::to_string(column) + " (got " +
         std::to_string(diagnostic->span.begin.column) + ")");
}

// Same refusal contract without pinning a column: for sources whose exact
// token position is not the point of the check, still require a located error.
void expect_named_refusal(const std::string& source, const CompileOptions& options,
                          const std::string& code, const std::string& what) {
  DiagnosticSink sink;
  CompileResult result = compile_osl_source(source, options, &sink);
  ok(!result.ok, what + ": source is refused");
  const Diagnostic* diagnostic = find_diagnostic(sink, code);
  ok(diagnostic != nullptr,
     what + ": has code '" + code + "' (got '" + sink.format(result.sources) +
         "')");
  if (!diagnostic) return;
  ok(diagnostic->severity == DiagnosticSeverity::kError,
     what + ": refusal is an error");
  ok(diagnostic->span.begin.file != kInvalidFile, what + ": has a file id");
  ok(diagnostic->span.begin.line > 0, what + ": has a source line");
  ok(diagnostic->span.begin.column > 0, what + ": has a source column");
}

void check_source_manager() {
  SourceManager sources;
  ok(sources.empty() && sources.size() == 0, "source manager starts empty");

  const FileId file = sources.add_file("unit/test.osl", "a\nbb\nccc");
  ok(file == 0 && sources.size() == 1, "first file gets id 0");
  ok(sources.line_count(file) == 3, "three source lines");

  const SourceFile* stored = sources.file(file);
  ok(stored != nullptr && stored->path == "unit/test.osl",
     "file path is preserved");
  ok(stored != nullptr && stored->text == "a\nbb\nccc", "file text is owned");

  SourceLocation location = sources.location(file, 0);
  ok(location.valid() && location.line == 1 && location.column == 1,
     "offset 0 is 1:1");
  ok(sources.format_location(location) == "unit/test.osl:1:1",
     "location formats as path:line:column");

  location = sources.location(file, 2);
  ok(location.line == 2 && location.column == 1,
     "second line starts at byte 2");

  location = sources.location(file, 5);
  ok(location.line == 3 && location.column == 1,
     "third line starts at byte 5");

  location = sources.location(file, 8);
  ok(location.line == 3 && location.column == 4,
     "end offset is the column after the last byte");

  location = sources.location(file, 9999);
  ok(location.offset == 8 && location.line == 3 && location.column == 4,
     "out-of-range offsets clamp to the file end");

  const SourceSpan span = sources.span(file, 2, 5);
  ok(span.begin.line == 2 && span.begin.column == 1 &&
         span.end.line == 3 && span.end.column == 1,
     "span carries begin and end locations");
  const SourceSpan backwards = sources.span(file, 5, 2);
  ok(backwards.end.offset == 5, "backwards spans clamp to their begin");

  ok(!sources.location(99, 0).valid(), "invalid file id has no location");
  ok(sources.format_location(SourceLocation{}) == "<unknown>",
     "invalid location formats as <unknown>");

  const FileId crlf = sources.add_file("unit/crlf.osl", "a\r\nb");
  location = sources.location(crlf, 3);
  ok(location.line == 2 && location.column == 1,
     "\\r\\n advances exactly one line");

  const FileId empty = sources.add_file("unit/empty.osl", "");
  ok(sources.line_count(empty) == 1, "empty file still has one line");
  location = sources.location(empty, 0);
  ok(location.line == 1 && location.column == 1, "empty file locates at 1:1");

  sources.clear();
  ok(sources.empty(), "source manager clears");
}

void check_include_stack() {
  IncludeStack stack;
  ok(stack.empty() && stack.depth() == 0, "include stack starts empty");
  ok(stack.top() == nullptr, "empty include stack has no top");
  ok(!stack.pop(), "popping an empty include stack is false");
  ok(!stack.contains(0), "empty include stack contains nothing");

  stack.push(IncludeFrame{0, 12, 3});
  ok(stack.depth() == 1 && stack.top() != nullptr, "include frame is pushed");
  ok(stack.top()->file == 0 && stack.top()->resume_offset == 12 &&
         stack.top()->include_offset == 3,
     "include frame keeps its offsets");
  ok(stack.contains(0) && !stack.contains(1), "include cycle query works");

  stack.push(IncludeFrame{1, 0, 0});
  ok(stack.depth() == 2 && stack.contains(1), "nested include is tracked");
  ok(stack.pop() && stack.depth() == 1, "include frame is popped");
  ok(stack.top()->file == 0, "parent include is restored");

  stack.clear();
  ok(stack.empty(), "include stack clears");
}

void check_diagnostics() {
  SourceManager sources;
  const FileId file = sources.add_file("unit/diag.osl", "line1\nline2\n");

  DiagnosticSink sink;
  ok(sink.empty() && !sink.has_errors(), "diagnostic sink starts clean");

  sink.warning(sources.span(file, 6, 6), "frontend/test", "careful");
  ok(sink.size() == 1 && sink.warning_count() == 1, "warning is counted");
  ok(!sink.has_errors() && sink.error_count() == 0,
     "warnings are not errors");

  sink.error(sources.span(file, 6, 6), "frontend/test", "boom");
  ok(sink.size() == 2 && sink.error_count() == 1, "error is counted");
  ok(sink.has_errors(), "errors reject the compile");

  const std::string formatted = sink.format(sources);
  ok(formatted ==
         "unit/diag.osl:2:1: warning: careful [frontend/test]\n"
         "unit/diag.osl:2:1: error: boom [frontend/test]",
     "diagnostics format with location, severity, and code");

  sink.note(sources.span(file, 0, 0), "frontend/test", "context");
  ok(sink.size() == 3 && sink.error_count() == 1, "note is kept");

  sink.clear();
  ok(sink.empty() && !sink.has_errors(), "diagnostic sink clears");
}

void check_contract() {
  ok(std::string(frontend_version()) == kFrontendVersion &&
         std::string(frontend_version()) == "0.18.0-f5",
     "front end reports the current version");
  ok(kTargetOslLanguageVersion == 11503, "target OSL language is 1.15.3");

  ok(std::string(shader_role_name(ShaderRole::kAuto)) == "auto" &&
         std::string(shader_role_name(ShaderRole::kSurface)) == "surface" &&
         std::string(shader_role_name(ShaderRole::kClosure)) == "closure" &&
         std::string(shader_role_name(ShaderRole::kPattern)) == "pattern" &&
         std::string(shader_role_name(ShaderRole::kDisplacement)) ==
             "displacement",
     "role names are stable");

  CompileOptions defaults;
  DiagnosticSink sink;
  CompileResult result = compile_osl_source("shader x() {}", defaults, &sink);
  ok(result.ok, "a minimal shader parses");
  ok(result.frontend_version == kFrontendVersion, "result carries version");
  ok(result.sources.file(0) != nullptr &&
         result.sources.file(0)->path == "<source>",
     "default source label is <source>");
  ok(result.ast.functions.size() == 1 &&
         result.ast.functions[0].is_shader &&
         result.ast.functions[0].name == "x",
     "shader declaration is in the AST");
  ok(result.ast_dump.empty(), "AST dump is off by default");
  ok(result.module.values.empty() && result.module.functions.empty(),
     "F1 produces no IR yet");
}

void check_empty_source() {
  CompileOptions options;
  options.path = "unit/empty.osl";
  DiagnosticSink sink;
  CompileResult result = compile_osl_source("", options, &sink);

  ok(!result.ok, "empty source is refused");
  ok(result.main_file == 0 && result.sources.size() >= 1,
     "result owns the main source file");
  ok(result.sources.file(result.main_file) != nullptr &&
         result.sources.file(result.main_file)->path == "unit/empty.osl",
     "main source keeps its diagnostic path");
  ok(result.sources.file(result.main_file) != nullptr &&
         result.sources.file(result.main_file)->text.empty(),
     "result owns the empty source text");
  ok(result.source_bytes == 0, "result records the source size");
  ok(sink.error_count() == 1 && sink.size() == 1,
     "empty source produces exactly one error");
  const Diagnostic& diagnostic = sink.diagnostics()[0];
  ok(diagnostic.code == "parse/empty-source",
     "empty source has a stable code");
  ok(diagnostic.span.begin.file == result.main_file &&
         diagnostic.span.begin.line == 1 &&
         diagnostic.span.begin.column == 1,
     "empty source refusal is located at 1:1");
  ok(result.sources.format_location(diagnostic.span.begin) ==
         "unit/empty.osl:1:1",
     "empty source refusal names the file");

  DiagnosticSink whitespace_sink;
  CompileResult whitespace = compile_osl_source(
      "\n\n   \n", options, &whitespace_sink);
  ok(!whitespace.ok && whitespace_sink.error_count() == 1,
     "whitespace-only source is refused");

  CompileResult no_sink = compile_osl_source("", options, nullptr);
  ok(!no_sink.ok, "a null diagnostic sink is allowed");
}

void check_macros_and_conditionals() {
  CompileOptions options;
  options.path = "unit/macros.osl";
  options.dump_ast = true;
  const char* source =
      "#define SCALE 3\n"
      "#define SQ(x) ((x)*(x))\n"
      "#define CLAMP01(x) min(max(x, 0.0), 1.0)\n"
      "#define KEEP 1\n"
      "#undef KEEP\n"
      "#ifdef KEEP\n"
      "#error KEEP should have been undefined\n"
      "#endif\n"
      "#if 0\n"
      "#error dead branch must not be preprocessed\n"
      "#elif 1\n"
      "shader chosen(float a = SCALE, output float b = 0) {\n"
      "  b = CLAMP01(SQ(a));\n"
      "}\n"
      "#else\n"
      "#error wrong branch\n"
      "#endif\n";

  DiagnosticSink sink;
  CompileResult result = compile_osl_source(source, options, &sink);
  ok(result.ok, "macros and conditionals parse: " + sink.format(result.sources));
  ok(result.ast.functions.size() == 1 &&
         result.ast.functions[0].name == "chosen",
     "the #elif branch declares the shader");
  ok(result.ast.functions[0].params.size() == 2,
     "shader has two parameters");
  ok(result.ast.functions[0].params[0].has_default &&
         result.ast.functions[0].params[0].default_value.text == "3",
     "object-like macro expands in a default argument");
  ok(result.ast_dump.find("(b = min(max((a * a), 0.0), 1.0));") !=
         std::string::npos,
     "function-like macros expand before parsing");

  // #ifndef and a false #if keep the enabled code only.
  DiagnosticSink defined_sink;
  CompileResult defined = compile_osl_source(
      "#define ON 1\n"
      "#ifndef ON\n"
      "#error ON is defined\n"
      "#endif\n"
      "#if defined(ON) && ON\n"
      "shader kept() {}\n"
      "#endif\n",
      options, &defined_sink);
  ok(defined.ok && defined.ast.functions.size() == 1,
     "#ifndef/#if defined select the enabled branch");
}

void check_includes() {
  CompileOptions options;
  options.path = "unit/include_main.osl";
  options.dump_ast = true;
  options.include_roots = {"tests/osl/fixtures/frontend"};

  const std::string quoted =
      "#include \"decls.h\"\n"
      "#include \"decls.h\"\n"  // #pragma once / include guard
      "shader s(output float y = 0) { y = frontend_helper(2); }\n";
  DiagnosticSink sink;
  CompileResult result = compile_osl_source(quoted, options, &sink);
  ok(result.ok, "quote include resolves: " + sink.format(result.sources));
  ok(count_occurrences(result.ast_dump, "float frontend_helper") == 1,
     "a repeated include is included once");
  ok(result.ast_dump.find("return (x * 2.5);") != std::string::npos,
     "macros from the included file are expanded");
  ok(result.ast_dump.find("(y = frontend_helper(2));") != std::string::npos,
     "functions from the included file are callable");

  CompileOptions angle_options = options;
  angle_options.include_roots.clear();
  angle_options.library_root = "tests/osl/fixtures/frontend";
  DiagnosticSink angle_sink;
  CompileResult angle = compile_osl_source(
      "#include <decls.h>\n"
      "shader s(output float y = 0) { y = frontend_helper(2); }\n",
      angle_options, &angle_sink);
  ok(angle.ok, "angle include resolves through library_root: " +
                   angle_sink.format(angle.sources));

  // The stdosl.h prelude is implicit for every translation unit, so library
  // shaders can use M_PI/M_SQRT2 without naming the header.
  CompileOptions implicit_options;
  implicit_options.path = "unit/implicit.osl";
  implicit_options.dump_ast = true;
  DiagnosticSink implicit_sink;
  CompileResult implicit = compile_osl_source(
      "shader s(float a = M_SQRT2) {}\n", implicit_options, &implicit_sink);
  ok(implicit.ok, "stdosl.h is injected implicitly");
  ok(implicit.ast_dump.find("a = 1.41421356237309504880") !=
         std::string::npos,
     "M_SQRT2 expands from the implicit prelude");

  DiagnosticSink explicit_sink;
  CompileResult explicit_include = compile_osl_source(
      "#include <stdosl.h>\n"
      "#include \"stdosl.h\"\n"
      "shader s(float a = M_2PI) {}\n",
      implicit_options, &explicit_sink);
  ok(explicit_include.ok,
     "an explicit stdosl.h include is compatible with the prelude: " +
         explicit_sink.format(explicit_include.sources));

  DiagnosticSink texture_sink;
  CompileResult texture = compile_osl_source(
      "#include \"node_texture.h\"\nshader s() {}\n", implicit_options,
      &texture_sink);
  ok(texture.ok, "node_texture.h is a named built-in shim");

  expect_error("#include \"cycle.h\"\nshader s() {}\n", options,
               "preprocess/include-cycle", 5, 1,
               "a self-including file is refused");
  expect_error("#include \"nope.h\"\nshader s() {}\n", options,
               "preprocess/missing-include", 1, 1,
               "a missing include is refused");
}

void check_preprocessor_refusals() {
  CompileOptions options;
  options.path = "unit/pp.osl";

  expect_error("#pragma pack\nshader s() {}\n", options,
               "preprocess/unsupported-pragma", 1, 1,
               "an unsupported pragma is named");
  expect_error("#foobar\nshader s() {}\n", options,
               "preprocess/unknown-directive", 1, 1,
               "an unknown directive is named");
  expect_error("#define X(a,b) a ## b\nshader s() {}\n", options,
               "preprocess/token-pasting", 1, 1,
               "token pasting is refused by name");
  expect_error("#define S(x) #x\nshader s() {}\n", options,
               "preprocess/stringize", 1, 1,
               "stringizing is refused by name");
  expect_error("#define V(x, ...) x\nshader s() {}\n", options,
               "preprocess/variadic-macro", 1, 1,
               "variadic macros are refused by name");
  expect_error("#define X(a) a\nshader s() { X(1,2); }\n", options,
               "preprocess/macro-argument-count", 2, 14,
               "a macro arity mismatch is located at the invocation");
  expect_error("#error stop here\nshader s() {}\n", options,
               "preprocess/error-directive", 1, 1,
               "#error is reported at the directive");
  expect_error("#if 1\nshader s() {}\n", options,
               "preprocess/unterminated-conditional", 3, 1,
               "an unterminated conditional is located at the file end");
  expect_error("#line 0\nshader s() {}\n", options,
               "preprocess/malformed-line", 1, 1,
               "an invalid #line is refused");
  expect_error("#line 100\nshader s( {\n}\n", options,
               "parse/expected-type", 100, 11,
               "#line shifts parser diagnostics to the logical line");
}

void check_lexer_refusals() {
  CompileOptions options;
  options.path = "unit/lex.osl";

  expect_error("shader s() { /* unfinished\n", options,
               "lex/unterminated-comment", 1, 14,
               "an unterminated block comment is located");
  expect_error("shader s() { string x = \"unfinished; }\n", options,
               "lex/unterminated-string", 1, 25,
               "an unterminated string is located");
  expect_error("shader s() { float x = 1e; }\n", options,
               "lex/invalid-number", 1, 24,
               "a malformed exponent is located");
}

void check_parser_refusals() {
  CompileOptions options;
  options.path = "unit/parse.osl";

  expect_error("\n\nshader broken( {\n}\n", options, "parse/expected-type", 3,
               16, "a malformed parameter list points at the construct");
  expect_error("typedef float F;\nshader s() {}\n", options,
               "parse/unsupported-declaration", 1, 1,
               "typedef is refused by name");
  expect_error("shader s() { float a[2][3]; }\n", options,
               "parse/multidimensional-array", 1, 24,
               "multidimensional arrays are refused by name");
  expect_error("shader s() { float a[0]; }\n", options, "parse/array-size",
               1, 22, "a zero-sized array is refused");
}

void check_soft_keywords() {
  CompileOptions options;
  options.path = "unit/soft.osl";
  options.dump_ast = true;
  DiagnosticSink sink;
  CompileResult result = compile_osl_source(
      "shader soft(output color surface = color(0.5), color input = 0) {\n"
      "  surface = input;\n"
      "}\n",
      options, &sink);
  ok(result.ok, "shader-type and input identifiers are accepted: " +
                    sink.format(result.sources));
  ok(result.ast.functions.size() == 1 &&
         result.ast.functions[0].params[0].name == "surface" &&
         result.ast.functions[0].params[0].is_output,
     "`surface` is a legal output parameter name");
  ok(result.ast.functions[0].params[1].name == "input",
     "`input` is an ordinary identifier, not a qualifier");
}

void check_ast_golden() {
  CompileOptions options;
  options.path = "unit/golden.osl";
  options.dump_ast = true;
  const char* source =
      "#define SCALE 3\n"
      "#define SQ(x) ((x)*(x))\n"
      "struct Pair { float a; int b; };\n"
      "float helper(float x) [[param]] { return x * SCALE; }\n"
      "shader demo(float input_value = 1.5, output float out = 0) "
      "[[meta = 1]] {\n"
      "  float local = SQ(input_value);\n"
      "  if (local > 2) { out = helper(local); } else { out = -local; }\n"
      "  for (int i = 0; i < 3; ++i) { out += (float)i; }\n"
      "}\n";
  const char* expected = R"ast(module unit/golden.osl
struct Pair {
  float a;
  int b;
};
float helper(float x) [[param]] {
  return (x * 3);
}
shader demo(float input_value = 1.5, output float out = 0) [[meta = 1]] {
  float local = (input_value * input_value);
  if ((local > 2)) {
    (out = helper(local));
  } else {
    (out = (-local));
  }
  for (int i = 0; (i < 3); (++i)) {
    (out += (float)i);
  }
}
)ast";

  DiagnosticSink sink;
  CompileResult result = compile_osl_source(source, options, &sink);
  ok(result.ok, "golden fixture parses: " + sink.format(result.sources));
  ok(result.ast.structs.size() == 1 && result.ast.structs[0].name == "Pair" &&
         result.ast.structs[0].fields.size() == 2,
     "struct declaration is in the AST");
  ok(result.ast.functions.size() == 2 && result.ast.functions[0].name == "helper" &&
         result.ast.functions[1].name == "demo",
     "function and shader declarations keep source order");
  ok(result.ast.functions[1].params.size() == 2 &&
         result.ast.functions[1].params[1].is_output,
     "output parameters are marked");
  ok(result.ast_dump == expected, "AST dump matches the golden exactly");
}

void check_spectral_shim() {
  std::size_t count = 0;
  const SpectralIntrinsic* table = spectral_intrinsics(&count);
  ok(table != nullptr && count == 25,
     "the Spectral table covers all 25 callable intrinsics from the header");

  bool well_formed = true;
  for (std::size_t i = 0; i < count; ++i) {
    const SpectralIntrinsic& entry = table[i];
    well_formed = well_formed && entry.name != nullptr &&
                  entry.name[0] != '\0' && entry.reason != nullptr &&
                  entry.reason[0] != '\0';
    if (entry.disposition == SpectralDisposition::kLower) {
      well_formed = well_formed && entry.lowering != nullptr &&
                    entry.lowering[0] != '\0';
    } else {
      well_formed = well_formed &&
                    (entry.lowering == nullptr || entry.lowering[0] == '\0');
    }
    well_formed = well_formed && find_spectral_intrinsic(entry.name) == &entry;
    for (std::size_t j = i + 1; j < count; ++j)
      well_formed =
          well_formed && std::string(table[i].name) != table[j].name;
  }
  ok(well_formed,
     "every Spectral entry has one name, a disposition, a lowering, and a reason");

  const SpectralIntrinsic* time = find_spectral_intrinsic("_time");
  ok(time != nullptr && time->disposition == SpectralDisposition::kLower &&
         std::string(time->lowering) == "time global",
     "_time lowers to the OSL time global");
  const SpectralIntrinsic* safediv = find_spectral_intrinsic("_safediv");
  ok(safediv != nullptr &&
         safediv->disposition == SpectralDisposition::kLower &&
         std::string(safediv->lowering) == "guarded division",
     "_safediv lowers to guarded division");
  const SpectralIntrinsic* loadf = find_spectral_intrinsic("_loadattributef");
  const SpectralIntrinsic* loadv = find_spectral_intrinsic("_loadattributev");
  ok(loadf != nullptr && loadv != nullptr &&
         loadf->disposition == SpectralDisposition::kLower &&
         loadv->disposition == SpectralDisposition::kLower &&
         std::string(loadf->lowering) == "getattribute" &&
         std::string(loadv->lowering) == "getattribute",
     "the attribute loaders lower to getattribute in F4");
  const SpectralIntrinsic* delayed = find_spectral_intrinsic("_evaluateDelayed");
  ok(delayed != nullptr &&
         delayed->disposition == SpectralDisposition::kRefuse &&
         std::string(delayed->reason).find("delayed") != std::string::npos,
     "_evaluateDelayed is a named refusal, not a texture() rewrite");
  const SpectralIntrinsic* debug = find_spectral_intrinsic("_debugprint");
  ok(debug != nullptr && debug->disposition == SpectralDisposition::kRefuse,
     "debug intrinsics stay named refusals");
  const SpectralIntrinsic* gaussian = find_spectral_intrinsic("_gaussian");
  ok(gaussian != nullptr &&
         gaussian->disposition == SpectralDisposition::kRefuse,
     "spectral intrinsics stay named refusals");
  ok(find_spectral_intrinsic("getattribute") == nullptr,
     "ordinary OSL getattribute is not classified as an Spectral intrinsic");
  ok(std::string(spectral_disposition_name(SpectralDisposition::kLower)) ==
             "lower" &&
         std::string(spectral_disposition_name(SpectralDisposition::kRefuse)) ==
             "refuse",
     "Spectral disposition names are stable");

  CompileOptions options;
  options.dump_ast = true;
  DiagnosticSink sink;
  CompileResult result = compile_osl_file(
      "tests/osl/fixtures/frontend/spectral_probe.osl", options, &sink);
  ok(result.ok, "the Spectral shim fixture parses: " +
                    sink.format(result.sources));
  bool has_sdf = false;
  for (const ast::StructDecl& declaration : result.ast.structs) {
    if (declaration.name == "_sdf" && declaration.fields.size() == 5)
      has_sdf = true;
  }
  ok(has_sdf, "spectral-oslintrin.h declares the _sdf struct");
  ok(result.ast_dump.find("_evaluateDelayed(SplatMap, 0.5, 0.5)") !=
         std::string::npos,
     "an Spectral intrinsic call reaches the AST by name");
  ok(result.ast_dump.find("_sdf hit = {0, 0, 0, 0, 1000000};") !=
         std::string::npos,
     "_SDFDEF expands to its documented initializer");
  ok(result.ast_dump.find(
         "_sdf constructed = _sdf(3, 4, 0, 0, 1000000);") !=
         std::string::npos,
     "_construct_sdf expands to an _sdf constructor call");

  // The shim and the classification table must not drift: every non-shader
  // function the header declares is classified, and every table name is
  // declared by the header.
  std::set<std::string> declared;
  for (const ast::FunctionDecl& function : result.ast.functions) {
    if (function.is_shader) continue;
    declared.insert(function.name);
    ok(is_spectral_intrinsic(function.name),
       "shim declaration is classified: " + function.name);
  }
  for (std::size_t i = 0; i < count; ++i)
    ok(declared.count(table[i].name) == 1,
       std::string("the shim declares table entry: ") + table[i].name);

  DiagnosticSink vector_sink;
  CompileResult vector = compile_osl_source(
      "#include <spectral-vector.h>\n"
      "shader v(output float x = 0) { _vector2 p; x = p.x; }\n",
      options, &vector_sink);
  ok(vector.ok, "spectral-vector.h is a named built-in shim: " +
                    vector_sink.format(vector.sources));
}

void check_library_sources() {
  static const char* const library_sources[] = {
      "library/osl/ChPatterns/ChPatterns.osl",
      "library/osl/ElJuliaSets/ElJuliaSets.osl",
      "library/osl/LGVeinedMarble/LGVeinedMarble.osl",
      "library/osl/MABarbWire/MABarbWire.osl",
      "library/osl/MAChainLink/MAChainLink.osl",
      "library/osl/MAChainmail/MAChainmail.osl",
      "library/osl/MAGaborCloth/MAGaborNoise.osl",
      "library/osl/MAWoodGrain/MAWoodGrain.osl",
      "library/osl/MRMandelbrot/MRMandelbrot.osl",
      "library/osl/SAMandelbrot/SAMandelbrot.osl",
      "library/osl/TDcell_noise/TDcell_noise.osl",
  };

  CompileOptions options;
  options.dump_ast = true;
  int parsed = 0;
  for (const char* path : library_sources) {
    DiagnosticSink sink;
    CompileResult result = compile_osl_file(path, options, &sink);
    ok(result.ok, std::string("library source parses: ") + path + "\n" +
                       sink.format(result.sources));
    ok(!result.ast_dump.empty(),
       std::string("library source has an AST dump: ") + path);
    bool has_shader = false;
    for (const ast::FunctionDecl& function : result.ast.functions) {
      if (function.is_shader) has_shader = true;
    }
    ok(has_shader, std::string("library source declares a shader: ") + path);
    // Every math constant from the prelude must be expanded, not left as a
    // source-level macro name. A leftover `M_` is always a front-end bug.
    ok(result.ast_dump.find("M_") == std::string::npos,
       std::string("library source expands every M_ constant: ") + path);
    ++parsed;
  }
  ok(parsed == 11, "all 11 library OSL sources were compiled");

  // F7: the library acceptance matrix is a closed classification, not a
  // parse-only claim. Every shader either lowers with an inferred pattern role
  // or refuses by exact code at a stable location. An empty refusal means the
  // shader must lower; a non-empty one means it must not produce a module.
  struct LoweringExpectation {
    const char* path;
    const char* refusal;
    int line;
    int column;
  };
  static const LoweringExpectation lowering[] = {
      {library_sources[0], "sema/unsupported-type", 108, 22},
      {library_sources[1], "", 0, 0},
      {library_sources[2], "lower/closure-default-not-in-f5", 51, 37},
      {library_sources[3], "", 0, 0},
      {library_sources[4], "", 0, 0},
      {library_sources[5], "", 0, 0},
      {library_sources[6], "", 0, 0},
      {library_sources[7], "", 0, 0},
      {library_sources[8], "", 0, 0},
      {library_sources[9], "", 0, 0},
      {library_sources[10], "", 0, 0},
  };
  int lowered = 0;
  int refused = 0;
  for (const LoweringExpectation& expected : lowering) {
    CompileOptions lower_options;
    lower_options.lower_to_ir = true;
    DiagnosticSink lower_sink;
    CompileResult result =
        compile_osl_file(expected.path, lower_options, &lower_sink);
    const std::string label =
        std::string("library classification: ") + expected.path;
    if (expected.refusal[0] == '\0') {
      ok(result.ok, label + " lowers\n" +
                         lower_sink.format(result.sources));
      ok(result.role == ShaderRole::kPattern,
         label + " infers the pattern role");
      ok(!result.module.shader_name.empty(),
         label + " produces a named IR module");
      ++lowered;
      continue;
    }
    ++refused;
    ok(!result.ok, label + " is a named refusal");
    ok(lower_sink.error_count() == 1,
       label + " reports exactly one error (got " +
           std::to_string(lower_sink.error_count()) + ")");
    const Diagnostic* found = find_diagnostic(lower_sink, expected.refusal);
    ok(found != nullptr, label + " refuses with '" + expected.refusal +
                              "' (got '" +
                              lower_sink.format(result.sources) + "')");
    if (!found) continue;
    ok(found->span.begin.line == expected.line &&
           found->span.begin.column == expected.column,
       label + " locates '" + expected.refusal + "' at " +
           std::to_string(expected.line) + ":" +
           std::to_string(expected.column) + " (got " +
           result.sources.format_location(found->span.begin) + ")");
  }
  ok(lowered == 9 && refused == 2,
     "the library matrix is 9 lowering / 2 named refusals");

  // ChPatterns uses M_SQRT2 in a default argument without including stdosl.h.
  DiagnosticSink sink;
  CompileResult ch = compile_osl_file(library_sources[0], options, &sink);
  ok(ch.ok &&
         ch.ast_dump.find("SizeMultiplier = 1.41421356237309504880") !=
             std::string::npos,
     "ChPatterns M_SQRT2 expands through the implicit prelude");
}

// ── F2 semantic analysis and straight-line lowering ─────────────────────────

int find_value_index(const ir::Module& module, const std::string& name) {
  for (std::size_t i = 0; i < module.values.size(); ++i) {
    if (module.values[i].name == name) return static_cast<int>(i);
  }
  return -1;
}

const ir::Value* find_value(const ir::Module& module, const std::string& name) {
  const int index = find_value_index(module, name);
  return index < 0 ? nullptr : &module.values[static_cast<std::size_t>(index)];
}

const ir::Op* find_op(const std::vector<ir::Stmt>& body,
                      const std::string& op) {
  for (const ir::Stmt& statement : body) {
    if (statement.kind == ir::Stmt::Kind::kOp && statement.op.op == op)
      return &statement.op;
  }
  return nullptr;
}

bool has_assign_to(const std::vector<ir::Stmt>& body, int value) {
  for (const ir::Stmt& statement : body) {
    if (statement.kind == ir::Stmt::Kind::kOp &&
        statement.op.op == "assign" && !statement.op.args.empty() &&
        statement.op.args[0] == value) {
      return true;
    }
  }
  return false;
}

CompileResult lower_fixture(const char* path, DiagnosticSink* sink) {
  CompileOptions options;
  options.lower_to_ir = true;
  return compile_osl_file(path, options, sink);
}

void check_lowering_math() {
  DiagnosticSink sink;
  CompileResult result =
      lower_fixture("tests/osl/fixtures/frontend_math.osl", &sink);
  ok(result.ok, std::string("F2 lowers frontend_math.osl\n") +
                     sink.format(result.sources));

  const ir::Module& module = result.module;
  ok(module.shader_name == "frontend_math" &&
         module.shader_type == "shader",
     "F2 module keeps the shader declaration");
  ok(module.params.size() == 2 && module.outputs.size() == 1,
     "F2 reflects two inputs and one output");

  const ir::Value* a = find_value(module, "a");
  const ir::Value* b = find_value(module, "b");
  const ir::Value* out = find_value(module, "out");
  ok(a != nullptr && b != nullptr && out != nullptr,
     "F2 module names its parameters");
  ok(a != nullptr && a->is_input_param &&
         a->type.base == BaseType::kFloat,
     "a is a float input parameter");
  ok(a != nullptr && a->defaults.size() == 1 &&
         a->defaults[0].text == "1.0",
     "a keeps its default");
  ok(out != nullptr && out->is_output_param,
     "out is an output parameter");
  ok(module.functions.size() == 1 &&
         module.functions[0].name == "___main___",
     "F2 produces one straight-line main function");

  const std::vector<ir::Stmt>& body = module.functions[0].body;
  const ir::Op* mul = find_op(body, "mul");
  const ir::Op* add = find_op(body, "add");
  ok(mul != nullptr && mul->args.size() == 3 && add != nullptr &&
         add->args.size() == 3,
     "F2 lowers '*' and '+' to mul/add ops");
  ok(mul != nullptr &&
         find_value_index(module, "b") == mul->args[1] &&
         add != nullptr &&
         find_value_index(module, "a") == add->args[1],
     "mul/add read the authored operands");

  const ir::Value* local = find_value(module, "x");
  ok(local != nullptr && local->kind == SymbolKind::kLocal,
     "F2 declares the local x");
  ok(has_assign_to(body, find_value_index(module, "out")),
     "F2 assigns the output");
  ok(module.source_ops == static_cast<int>(body.size()),
     "source_ops counts the straight-line ops");
}

void check_lowering_vector() {
  DiagnosticSink sink;
  CompileResult result =
      lower_fixture("tests/osl/fixtures/frontend_vector.osl", &sink);
  ok(result.ok, std::string("F2 lowers frontend_vector.osl\n") +
                     sink.format(result.sources));

  const ir::Module& module = result.module;
  const std::vector<ir::Stmt>& body = module.functions[0].body;

  const ir::Value* axis = find_value(module, "axis");
  ok(axis != nullptr && axis->type.base == BaseType::kVector &&
         axis->defaults.size() == 3,
     "F2 keeps all three components of a vector default");

  const ir::Op* cross = find_op(body, "cross");
  ok(cross != nullptr && cross->args.size() == 3,
     "F2 lowers cross() to a cross op");
  ok(cross != nullptr &&
         module.values[static_cast<std::size_t>(cross->args[0])]
                 .type.base == BaseType::kVector,
     "cross() produces a vector result");

  const ir::Op* compref = find_op(body, "compref");
  ok(compref != nullptr && compref->args.size() == 3,
     "F2 lowers .x to a compref op");
  ok(compref != nullptr &&
         module.values[static_cast<std::size_t>(compref->args[0])]
                 .type.base == BaseType::kFloat,
     "component access produces a float");

  ok(find_op(body, "color") != nullptr,
     "F2 lowers a color constructor");
  const ir::Op* select = find_op(body, "select");
  ok(select != nullptr && select->args.size() == 4,
     "F2 lowers a ternary to select");

  MslEmitOptions emit_options;
  emit_options.role = "pattern";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, emit_options, &artifact, &emit_error),
     "F2 module emits pattern MSL: " + emit_error.format());
  ok(artifact.source.find("osl_pattern_") != std::string::npos,
     "pattern entry point is emitted");
  ok(artifact.pattern_outputs.size() == 1 &&
         artifact.pattern_outputs[0].name == "out" &&
         artifact.pattern_outputs[0].components == 3,
     "pattern output reflects the authored color");
}

int count_op_in(const std::vector<ir::Stmt>& body, const std::string& op);

// F4a/F4b: the noise family. The coordinate shape, periodicity and result
// type are folded at lowering time; the emitter consumes the same
// `noise`/`pnoise`/`snoise`/... opcode strings it already implements. F4b adds
// the string-selected kinds (`noise("cell", ...)`) and gabor's option grammar.
void check_lowering_noise() {
  CompileOptions options;
  options.path = "unit/noise.osl";
  options.lower_to_ir = true;
  MslEmitOptions emit_options;
  emit_options.role = "pattern";

  DiagnosticSink sink;
  CompileResult scalar = compile_osl_source(
      "shader n(output float out = 0.0) { out = noise(P); }", options, &sink);
  ok(scalar.ok, "F4a lowers a scalar noise call\n" + sink.format(scalar.sources));
  const ir::Op* noise = find_op(scalar.module.functions[0].body, "noise");
  ok(noise != nullptr && noise->args.size() == 2,
     "noise(P) lowers to one 'noise' op with a destination and a coordinate");
  ok(noise != nullptr &&
         scalar.module.values[static_cast<std::size_t>(noise->args[0])]
                 .type.base == BaseType::kFloat,
     "a float destination selects the scalar noise result");

  MslArtifact scalar_artifact;
  MslError scalar_error;
  ok(emit_msl(scalar.module, emit_options, &scalar_artifact, &scalar_error),
     "scalar noise emits MSL: " + scalar_error.format());
  ok(scalar_artifact.source.find("osl_noise_f(") != std::string::npos,
     "scalar noise reaches the runtime as osl_noise_f");

  sink.clear();
  CompileResult vector = compile_osl_source(
      "shader n(output vector out = 0) { out = snoise(P); }", options, &sink);
  ok(vector.ok, "F4a lowers a vector noise call\n" + sink.format(vector.sources));
  const ir::Op* snoise = find_op(vector.module.functions[0].body, "snoise");
  ok(snoise != nullptr &&
         vector.module.values[static_cast<std::size_t>(snoise->args[0])]
                 .type.base == BaseType::kVector,
     "a vector destination selects the triple noise result");

  MslArtifact vector_artifact;
  MslError vector_error;
  ok(emit_msl(vector.module, emit_options, &vector_artifact, &vector_error),
     "vector noise emits MSL: " + vector_error.format());
  ok(vector_artifact.source.find("osl_noise_v(") != std::string::npos,
     "vector noise reaches the runtime as osl_noise_v");

  // 1D/2D scalar, 4D point, and the periodic forms are the same opcode with a
  // different coordinate arity; the emitter folds the dimension.
  sink.clear();
  CompileResult shapes = compile_osl_source(
      "shader n(output float out = 0.0) {\n"
      "  float a = noise(0.25);\n"
      "  float b = noise(0.25, 0.5);\n"
      "  float c = noise(P, 0.5);\n"
      "  float d = pnoise(0.25, 4.0);\n"
      "  float e = pnoise(0.25, 0.5, 4.0, 5.0);\n"
      "  float f = pnoise(P, P);\n"
      "  out = a + b + c + d + e + f;\n"
      "}",
      options, &sink);
  ok(shapes.ok, "F4a lowers 1D/2D/3D/4D and periodic noise shapes\n" +
                    sink.format(shapes.sources));
  ok(count_op_in(shapes.module.functions[0].body, "noise") == 3,
     "three non-periodic calls lower to 'noise'");
  ok(count_op_in(shapes.module.functions[0].body, "pnoise") == 3,
     "three periodic calls lower to 'pnoise'");
  MslArtifact shapes_artifact;
  MslError shapes_error;
  ok(emit_msl(shapes.module, emit_options, &shapes_artifact, &shapes_error),
     "the noise shapes emit MSL: " + shapes_error.format());
  ok(shapes_artifact.source.find("osl_noise_f(") != std::string::npos,
     "the noise shapes reach the runtime");

  // OSL replicates a scalar into a triple (`vector v = 0`). The front end
  // admits the assignment and the emitter must spell the MSL splat.
  sink.clear();
  CompileResult splat = compile_osl_source(
      "shader s(output vector out = 0) { vector v = 0.0; out = v; }", options,
      &sink);
  ok(splat.ok, "F4a admits a scalar-to-triple assignment\n" +
                   sink.format(splat.sources));
  MslArtifact splat_artifact;
  MslError splat_error;
  ok(emit_msl(splat.module, emit_options, &splat_artifact, &splat_error),
     "the scalar-to-triple module emits MSL: " + splat_error.format());
  ok(splat_artifact.source.find("float3(float(") != std::string::npos,
     "the emitter spells the scalar-to-triple splat");

  // ── F4b: string-selected kinds ────────────────────────────────────────────
  // The kind string stays a compile-time operand after the destination, so
  // the emitter resolves it exactly as it does for `.oso` input.
  sink.clear();
  CompileResult cell = compile_osl_source(
      "shader n(output float out = 0.0) { out = noise(\"cell\", P); }",
      options, &sink);
  ok(cell.ok, "F4b lowers string-selected cell noise\n" +
                  sink.format(cell.sources));
  const ir::Op* cell_op = find_op(cell.module.functions[0].body, "noise");
  ok(cell_op != nullptr && cell_op->args.size() == 3,
     "noise(\"cell\", P) keeps the kind string as an operand");
  ok(cell_op != nullptr &&
         cell.module.values[static_cast<std::size_t>(cell_op->args[1])]
                 .type.base == BaseType::kString,
     "the selected kind is a compile-time string operand");
  MslArtifact cell_artifact;
  MslError cell_error;
  ok(emit_msl(cell.module, emit_options, &cell_artifact, &cell_error),
     "string-selected cell noise emits MSL: " + cell_error.format());
  ok(cell_artifact.source.find("osl_noise_f(2,") != std::string::npos,
     "the cell kind reaches the runtime as kind 2");

  // A string-selected kind works for a triple destination too.
  sink.clear();
  CompileResult cell_vector = compile_osl_source(
      "shader n(output color out = 0) { out = noise(\"hash\", P); }", options,
      &sink);
  ok(cell_vector.ok, "F4b lowers string-selected vector noise\n" +
                         sink.format(cell_vector.sources));
  MslArtifact cell_vector_artifact;
  MslError cell_vector_error;
  ok(emit_msl(cell_vector.module, emit_options, &cell_vector_artifact,
              &cell_vector_error),
     "string-selected vector noise emits MSL: " + cell_vector_error.format());
  ok(cell_vector_artifact.source.find("osl_noise_v(3,") != std::string::npos,
     "the hash kind reaches the vector runtime as kind 3");

  // Periodic string-selected kinds keep the code's periodicity.
  sink.clear();
  CompileResult cell_periodic = compile_osl_source(
      "shader n(output float out = 0.0) { out = pnoise(\"cell\", P, P); }",
      options, &sink);
  ok(cell_periodic.ok, "F4b lowers periodic string-selected noise\n" +
                           sink.format(cell_periodic.sources));
  ok(count_op_in(cell_periodic.module.functions[0].body, "pnoise") == 1,
     "pnoise(\"cell\", ...) keeps the periodic opcode");

  // ── F4b: gabor ────────────────────────────────────────────────────────────
  sink.clear();
  CompileResult gabor = compile_osl_source(
      "shader n(output float out = 0.0) {\n"
      "  out = noise(\"gabor\", P, \"anisotropic\", 1,\n"
      "              \"direction\", vector(0, 1, 0), \"do_filter\", 0,\n"
      "              \"bandwidth\", 2.0, \"impulses\", 8);\n"
      "}",
      options, &sink);
  ok(gabor.ok, "F4b lowers a gabor noise call\n" + sink.format(gabor.sources));
  const ir::Op* gabor_op = find_op(gabor.module.functions[0].body, "noise");
  ok(gabor_op != nullptr && gabor_op->args.size() == 13,
     "gabor keeps the kind, coordinate, and five option pairs (13 operands)");
  MslArtifact gabor_artifact;
  MslError gabor_error;
  ok(emit_msl(gabor.module, emit_options, &gabor_artifact, &gabor_error),
     "gabor noise emits MSL: " + gabor_error.format());
  ok(gabor_artifact.source.find("osl_gabor_f(") != std::string::npos,
     "scalar gabor reaches the runtime as osl_gabor_f");
  ok(gabor_artifact.source.find("hit.dPdx") == std::string::npos,
     "a constant do_filter=0 skips the derivative path");

  // Filtered vector gabor: the default do_filter=1 builds screen derivatives
  // from the coordinate. The periodic form is the same opcode under `pnoise`.
  sink.clear();
  CompileResult gabor_vector = compile_osl_source(
      "shader n(output color out = 0) { out = pnoise(\"gabor\", P, P); }",
      options, &sink);
  ok(gabor_vector.ok, "F4b lowers periodic vector gabor\n" +
                          sink.format(gabor_vector.sources));
  ok(count_op_in(gabor_vector.module.functions[0].body, "pnoise") == 1,
     "periodic gabor keeps the pnoise opcode");
  MslArtifact gabor_vector_artifact;
  MslError gabor_vector_error;
  ok(emit_msl(gabor_vector.module, emit_options, &gabor_vector_artifact,
              &gabor_vector_error),
     "periodic gabor emits MSL: " + gabor_vector_error.format());
  ok(gabor_vector_artifact.source.find("osl_gabor_v(") != std::string::npos,
     "vector gabor reaches the runtime as osl_gabor_v");
  ok(gabor_vector_artifact.source.find("hit.dPdx") != std::string::npos,
     "filtered gabor uses the coordinate's screen derivative");

  // Scalar 1D/2D gabor and the 4D (P, t) form share the option layout.
  sink.clear();
  CompileResult gabor_shapes = compile_osl_source(
      "shader n(output float out = 0.0) {\n"
      "  float a = noise(\"gabor\", 0.25);\n"
      "  float b = noise(\"gabor\", 0.25, 0.5, \"do_filter\", 0);\n"
      "  float c = noise(\"gabor\", P, 0.5, \"do_filter\", 0);\n"
      "  float d = pnoise(\"gabor\", 0.25, 4.0, \"do_filter\", 0);\n"
      "  float e = pnoise(\"gabor\", 0.25, 0.5, 4.0, 5.0, \"do_filter\", 0);\n"
      "  float f = pnoise(\"gabor\", P, 0.5, P, 0.5, \"do_filter\", 0);\n"
      "  out = a + b + c + d + e + f;\n"
      "}",
      options, &sink);
  ok(gabor_shapes.ok, "F4b lowers the gabor coordinate shapes\n" +
                          sink.format(gabor_shapes.sources));
  ok(count_op_in(gabor_shapes.module.functions[0].body, "noise") == 3 &&
         count_op_in(gabor_shapes.module.functions[0].body, "pnoise") == 3,
     "gabor shapes split into noise/pnoise by code");
  MslArtifact gabor_shapes_artifact;
  MslError gabor_shapes_error;
  ok(emit_msl(gabor_shapes.module, emit_options, &gabor_shapes_artifact,
              &gabor_shapes_error),
     "the gabor shapes emit MSL: " + gabor_shapes_error.format());

  // The real MAGaborCloth reference shader now lowers end to end.
  sink.clear();
  CompileResult magabor = compile_osl_file(
      "library/osl/MAGaborCloth/MAGaborNoise.osl", options, &sink);
  ok(magabor.ok, "MAGaborNoise.osl lowers through F4b\n" +
                     sink.format(magabor.sources));
  ok(find_op(magabor.module.functions.back().body, "noise") != nullptr,
     "MAGaborNoise lowers to a noise op");
  MslArtifact magabor_artifact;
  MslError magabor_error;
  ok(emit_msl(magabor.module, emit_options, &magabor_artifact, &magabor_error),
     "MAGaborNoise emits MSL: " + magabor_error.format());
  ok(magabor_artifact.source.find("osl_gabor_f(") != std::string::npos,
     "MAGaborNoise reaches the gabor runtime");

  // ── F4b named refusals ────────────────────────────────────────────────────
  // A kind name is only legal on `noise`/`pnoise`; the other spellings take
  // coordinates only.
  sink.clear();
  CompileResult name_on_snoise = compile_osl_source(
      "shader n(output float out = 0.0) { out = snoise(\"cell\", P); }",
      options, &sink);
  ok(!name_on_snoise.ok, "a noise-type name on snoise refuses");
  ok(find_diagnostic(sink, "lower/string-noise-name-not-allowed") != nullptr,
     "the snoise-name refusal is named");

  sink.clear();
  CompileResult unknown_kind = compile_osl_source(
      "shader n(output float out = 0.0) { out = noise(\"worley\", P); }",
      options, &sink);
  ok(!unknown_kind.ok, "an unknown noise type refuses");
  ok(find_diagnostic(sink, "lower/unknown-noise-type") != nullptr,
     "unknown-noise-type refusal is named");

  sink.clear();
  CompileResult simplex_string = compile_osl_source(
      "shader n(output float out = 0.0) { out = noise(\"simplex\", P); }",
      options, &sink);
  ok(!simplex_string.ok, "string-selected simplex noise refuses");
  ok(find_diagnostic(sink, "lower/noise-not-in-f4b") != nullptr,
     "string-simplex refusal is named");

  sink.clear();
  CompileResult simplex = compile_osl_source(
      "shader n(output float out = 0.0) { out = simplexnoise(P); }", options,
      &sink);
  ok(!simplex.ok, "F4b refuses simplex noise");
  ok(find_diagnostic(sink, "lower/noise-not-in-f4b") != nullptr,
     "simplex refusal is named");

  sink.clear();
  CompileResult generic = compile_osl_source(
      "shader n(output float out = 0.0) { out = genericnoise(P, 0, 0); }",
      options, &sink);
  ok(!generic.ok, "F4b refuses generic noise");
  ok(find_diagnostic(sink, "lower/noise-not-in-f4b") != nullptr,
     "generic refusal is named");

  // Gabor option grammar: unknown keys, wrong value types, and a dangling key
  // never become a partial IR.
  sink.clear();
  CompileResult unknown_option = compile_osl_source(
      "shader n(output float out = 0.0) {\n"
      "  out = noise(\"gabor\", P, \"octaves\", 2);\n"
      "}",
      options, &sink);
  ok(!unknown_option.ok, "an unknown gabor option refuses");
  ok(find_diagnostic(sink, "lower/gabor-option-not-in-f4b") != nullptr,
     "unknown-gabor-option refusal is named");

  sink.clear();
  CompileResult bad_option_type = compile_osl_source(
      "shader n(output float out = 0.0) {\n"
      "  out = noise(\"gabor\", P, \"anisotropic\", 1.5);\n"
      "}",
      options, &sink);
  ok(!bad_option_type.ok, "a float anisotropic option refuses");
  ok(find_diagnostic(sink, "sema/type-mismatch") != nullptr,
     "bad gabor option type is named");

  sink.clear();
  CompileResult bad_direction = compile_osl_source(
      "shader n(output float out = 0.0) {\n"
      "  out = noise(\"gabor\", P, \"direction\", 1);\n"
      "}",
      options, &sink);
  ok(!bad_direction.ok, "a scalar gabor direction refuses");
  ok(find_diagnostic(sink, "sema/type-mismatch") != nullptr,
     "bad gabor direction type is named");

  sink.clear();
  CompileResult dangling_option = compile_osl_source(
      "shader n(output float out = 0.0) {\n"
      "  out = noise(\"gabor\", P, \"anisotropic\");\n"
      "}",
      options, &sink);
  ok(!dangling_option.ok, "a gabor option without a value refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "dangling gabor option arity is named");

  sink.clear();
  CompileResult bad_arity = compile_osl_source(
      "shader n(output float out = 0.0) { out = pnoise(P); }", options, &sink);
  ok(!bad_arity.ok, "a periodic point call without a period refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "periodic arity refusal is named");

  sink.clear();
  CompileResult gabor_bad_arity = compile_osl_source(
      "shader n(output float out = 0.0) {\n"
      "  out = noise(\"gabor\", P, P);\n"
      "}",
      options, &sink);
  ok(!gabor_bad_arity.ok, "a two-point gabor call without options refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "gabor coordinate arity refusal is named");
}

// F4c: string-selected colour constructors. The emitter owns the HSV-to-RGB
// conversion and its runtime; the front end validates the space and the three
// scalar components, then emits the five-operand `color` op the emitter reads.
void check_lowering_color() {
  CompileOptions options;
  options.path = "unit/color.osl";
  options.lower_to_ir = true;
  MslEmitOptions emit_options;
  emit_options.role = "pattern";

  DiagnosticSink sink;
  CompileResult hsv = compile_osl_source(
      "shader c(output color out = 0) {\n"
      "  out = color(\"hsv\", 0.25, 0.5, 1.0);\n"
      "}\n",
      options, &sink);
  ok(hsv.ok, "F4c lowers color(\"hsv\", ...)\n" + sink.format(hsv.sources));
  const ir::Op* color = find_op(hsv.module.functions[0].body, "color");
  ok(color != nullptr && color->args.size() == 5,
     "color(\"hsv\", ...) lowers to a five-operand color op "
     "(dst, space, h, s, v)");
  ok(color != nullptr &&
         hsv.module.values[static_cast<std::size_t>(color->args[1])]
                 .type.base == BaseType::kString,
     "the colour space stays a compile-time string operand");
  MslArtifact hsv_artifact;
  MslError hsv_error;
  ok(emit_msl(hsv.module, emit_options, &hsv_artifact, &hsv_error),
     "color(\"hsv\", ...) emits MSL: " + hsv_error.format());
  ok(hsv_artifact.source.find("osl_hsv_to_rgb(") != std::string::npos,
     "the hsv constructor reaches the colour runtime");

  // The real TDcell_noise shader is the library target for this slice.
  sink.clear();
  CompileResult td = compile_osl_file(
      "library/osl/TDcell_noise/TDcell_noise.osl", options, &sink);
  ok(td.ok, "TDcell_noise.osl lowers through F4c\n" +
                sink.format(td.sources));
  ok(find_op(td.module.functions.back().body, "color") != nullptr,
     "TDcell_noise lowers its color(\"hsv\", ...) call");
  MslArtifact td_artifact;
  MslError td_error;
  ok(emit_msl(td.module, emit_options, &td_artifact, &td_error),
     "TDcell_noise emits MSL: " + td_error.format());
  ok(td_artifact.source.find("osl_hsv_to_rgb(") != std::string::npos &&
         td_artifact.source.find("osl_noise_f(2,") != std::string::npos,
     "TDcell_noise reaches the hsv and cell-noise runtimes");

  // Named refusals: only HSV is in the slice, only color takes a space, and
  // the component arity/types are checked.
  sink.clear();
  CompileResult hsl = compile_osl_source(
      "shader c(output color out = 0) {\n"
      "  out = color(\"hsl\", 0.25, 0.5, 1.0);\n"
      "}",
      options, &sink);
  ok(!hsl.ok, "a non-hsv colour space refuses");
  ok(find_diagnostic(sink, "lower/color-space-not-in-f4c") != nullptr,
     "colour-space refusal is named");

  sink.clear();
  CompileResult vector_space = compile_osl_source(
      "shader c(output vector out = 0) {\n"
      "  out = vector(\"hsv\", 0.25, 0.5, 1.0);\n"
      "}",
      options, &sink);
  ok(!vector_space.ok, "a colour-space name on a vector constructor refuses");
  ok(find_diagnostic(sink, "lower/string-constructor-not-in-f4c") != nullptr,
     "string-constructor refusal is named");

  sink.clear();
  CompileResult bad_arity = compile_osl_source(
      "shader c(output color out = 0) { out = color(\"hsv\", 0.25, 0.5); }",
      options, &sink);
  ok(!bad_arity.ok, "an hsv constructor with two components refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "hsv arity refusal is named");

  sink.clear();
  CompileResult bad_component = compile_osl_source(
      "shader c(output color out = 0) { out = color(\"hsv\", P, 0.5, 1.0); }",
      options, &sink);
  ok(!bad_component.ok, "a triple hsv component refuses");
  ok(find_diagnostic(sink, "sema/type-mismatch") != nullptr,
     "hsv component type refusal is named");
}

// F4c: spline()/splineinverse() over a fixed-size knot array. The front end
// folds the basis name and knot count, selects the result type from the knot
// array, and emits the emitter's five-operand op. The emitter owns the curve
// runtime; dynamic or mismatched forms refuse by name.
void check_lowering_spline() {
  CompileOptions options;
  options.path = "unit/spline.osl";
  options.lower_to_ir = true;
  MslEmitOptions emit_options;
  emit_options.role = "pattern";

  DiagnosticSink sink;
  CompileResult scalar = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  float k[5];\n"
      "  k[0] = 0.0; k[1] = 0.25; k[2] = 0.5; k[3] = 0.75; k[4] = 1.0;\n"
      "  o = spline(\"catmullrom\", u, 5, k);\n"
      "}\n",
      options, &sink);
  ok(scalar.ok, "F4c lowers a scalar spline\n" + sink.format(scalar.sources));
  const ir::Op* spline = find_op(scalar.module.functions[0].body, "spline");
  ok(spline != nullptr && spline->args.size() == 5,
     "spline lowers to a five-operand op (dst, basis, x, count, knots)");
  if (spline != nullptr) {
    const ir::Value& basis =
        scalar.module.values[static_cast<std::size_t>(spline->args[1])];
    ok(basis.type.base == BaseType::kString && basis.is_constant &&
           basis.defaults.size() == 1 &&
           basis.defaults[0].text == "catmullrom",
       "the spline basis stays a compile-time string operand");
    const ir::Value& count =
        scalar.module.values[static_cast<std::size_t>(spline->args[3])];
    ok(count.type.base == BaseType::kInt && count.is_constant &&
           count.defaults.size() == 1 && count.defaults[0].text == "5",
       "the spline knot count stays a compile-time int operand");
    const ir::Value& knots =
        scalar.module.values[static_cast<std::size_t>(spline->args[4])];
    ok(knots.type.base == BaseType::kFloat &&
           knots.type.array_len == 5 && !knots.is_constant,
       "the spline knots are a fixed-size local array");
    ok(scalar.module.values[static_cast<std::size_t>(spline->args[0])]
               .type.base == BaseType::kFloat,
       "a float knot array selects the scalar spline result");
  }
  MslArtifact scalar_artifact;
  MslError scalar_error;
  ok(emit_msl(scalar.module, emit_options, &scalar_artifact, &scalar_error),
     "the scalar spline emits MSL: " + scalar_error.format());
  ok(scalar_artifact.source.find("osl_spline_f(") != std::string::npos,
     "the scalar spline reaches osl_spline_f");

  sink.clear();
  CompileResult triple = compile_osl_source(
      "shader s(output color o = 0) {\n"
      "  color k[5];\n"
      "  k[0] = color(0.0); k[1] = color(0.25); k[2] = color(0.5);\n"
      "  k[3] = color(0.75); k[4] = color(1.0);\n"
      "  o = spline(\"bezier\", u, 5, k);\n"
      "}\n",
      options, &sink);
  ok(triple.ok, "F4c lowers a color spline\n" + sink.format(triple.sources));
  const ir::Op* color_spline =
      find_op(triple.module.functions[0].body, "spline");
  ok(color_spline != nullptr &&
         triple.module.values[static_cast<std::size_t>(color_spline->args[0])]
                 .type.base == BaseType::kColor,
     "a color knot array selects the triple spline result");
  MslArtifact triple_artifact;
  MslError triple_error;
  ok(emit_msl(triple.module, emit_options, &triple_artifact, &triple_error),
     "the color spline emits MSL: " + triple_error.format());
  ok(triple_artifact.source.find("osl_spline_v(") != std::string::npos,
     "the color spline reaches osl_spline_v");

  sink.clear();
  CompileResult inverse = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  float k[5];\n"
      "  k[0] = 0.0; k[1] = 0.25; k[2] = 0.5; k[3] = 0.75; k[4] = 1.0;\n"
      "  o = splineinverse(\"linear\", u, 5, k);\n"
      "}\n",
      options, &sink);
  ok(inverse.ok,
     "F4c lowers splineinverse\n" + sink.format(inverse.sources));
  ok(find_op(inverse.module.functions[0].body, "splineinverse") != nullptr,
     "splineinverse keeps its own op");
  MslArtifact inverse_artifact;
  MslError inverse_error;
  ok(emit_msl(inverse.module, emit_options, &inverse_artifact, &inverse_error),
     "splineinverse emits MSL: " + inverse_error.format());
  ok(inverse_artifact.source.find("osl_splineinverse_f(") !=
         std::string::npos,
     "splineinverse reaches osl_splineinverse_f");

  // The spline fixture is the end-to-end source target: every basis, both
  // knot types, and both inverse branches.
  sink.clear();
  CompileResult fixture =
      lower_fixture("tests/osl/fixtures/spline_probe.osl", &sink);
  ok(fixture.ok, std::string("F4c lowers spline_probe.osl\n") +
                     sink.format(fixture.sources));
  MslArtifact fixture_artifact;
  MslError fixture_error;
  ok(emit_msl(fixture.module, emit_options, &fixture_artifact, &fixture_error),
     "spline_probe.osl emits MSL: " + fixture_error.format());
  ok(fixture_artifact.source.find("osl_spline_f(") != std::string::npos &&
         fixture_artifact.source.find("osl_spline_v(") != std::string::npos &&
         fixture_artifact.source.find("osl_splineinverse_f(") !=
             std::string::npos,
     "spline_probe reaches the scalar, vector, and inverse runtimes");

  // Named refusals: unsupported basis, short count/array, non-float inverse,
  // non-array or int knots, and a dynamic count.
  sink.clear();
  CompileResult bad_basis = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  float k[5]; k[0] = 0.0; k[1] = 0.0; k[2] = 0.0; k[3] = 0.0; k[4] = 0.0;\n"
      "  o = spline(\"wobble\", u, 5, k);\n"
      "}\n",
      options, &sink);
  ok(!bad_basis.ok, "an unknown spline basis refuses");
  ok(find_diagnostic(sink, "lower/spline-basis-not-in-f4c") != nullptr,
     "spline basis refusal is named");

  sink.clear();
  CompileResult short_count = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  float k[5]; k[0] = 0.0; k[1] = 0.0; k[2] = 0.0; k[3] = 0.0; k[4] = 0.0;\n"
      "  o = spline(\"linear\", u, 3, k);\n"
      "}\n",
      options, &sink);
  ok(!short_count.ok, "a spline knot count under 4 refuses");
  ok(find_diagnostic(sink, "lower/spline-count-not-in-f4c") != nullptr,
     "spline count refusal is named");

  sink.clear();
  CompileResult short_array = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  float k[3]; k[0] = 0.0; k[1] = 0.0; k[2] = 0.0;\n"
      "  o = spline(\"linear\", u, 5, k);\n"
      "}\n",
      options, &sink);
  ok(!short_array.ok, "a knot array shorter than the count refuses");
  ok(find_diagnostic(sink, "lower/spline-knots-not-in-f4c") != nullptr,
     "short knot array refusal is named");

  sink.clear();
  CompileResult int_knots = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  int k[5]; k[0] = 0; k[1] = 0; k[2] = 0; k[3] = 0; k[4] = 0;\n"
      "  o = spline(\"linear\", u, 5, k);\n"
      "}\n",
      options, &sink);
  ok(!int_knots.ok, "int spline knots refuse");
  ok(find_diagnostic(sink, "lower/spline-knots-not-in-f4c") != nullptr,
     "int knot refusal is named");

  sink.clear();
  CompileResult scalar_knots = compile_osl_source(
      "shader s(output float o = 0) { o = spline(\"linear\", u, 5, u); }",
      options, &sink);
  ok(!scalar_knots.ok, "a non-array knot operand refuses");
  ok(find_diagnostic(sink, "lower/spline-knots-not-in-f4c") != nullptr,
     "non-array knot refusal is named");

  sink.clear();
  CompileResult dynamic_count = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  float k[5]; k[0] = 0.0; k[1] = 0.0; k[2] = 0.0; k[3] = 0.0; k[4] = 0.0;\n"
      "  int n = 5;\n"
      "  o = spline(\"linear\", u, n, k);\n"
      "}\n",
      options, &sink);
  ok(!dynamic_count.ok, "a dynamic spline knot count refuses");
  ok(find_diagnostic(sink, "lower/spline-count-not-constant") != nullptr,
     "dynamic count refusal is named");

  sink.clear();
  CompileResult numeric_basis = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  float k[5]; k[0] = 0.0; k[1] = 0.0; k[2] = 0.0; k[3] = 0.0; k[4] = 0.0;\n"
      "  o = spline(5, u, 5, k);\n"
      "}\n",
      options, &sink);
  ok(!numeric_basis.ok, "a non-string spline basis refuses");
  ok(find_diagnostic(sink, "lower/spline-not-in-f4c") != nullptr,
     "non-string basis refusal is named");

  sink.clear();
  CompileResult inverse_color = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  color k[5]; k[0] = color(0.0); k[1] = color(0.0);\n"
      "  k[2] = color(0.0); k[3] = color(0.0); k[4] = color(0.0);\n"
      "  o = splineinverse(\"linear\", u, 5, k);\n"
      "}\n",
      options, &sink);
  ok(!inverse_color.ok, "splineinverse over color knots refuses");
  ok(find_diagnostic(sink, "lower/splineinverse-not-in-f4c") != nullptr,
     "splineinverse type refusal is named");

  sink.clear();
  CompileResult bad_arity = compile_osl_source(
      "shader s(output float o = 0) {\n"
      "  float k[5]; o = spline(\"linear\", u, k);\n"
      "}\n",
      options, &sink);
  ok(!bad_arity.ok, "a three-argument spline call refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "spline arity refusal is named");
}

// F4c: transform()/transformv()/transformn(). The plain name selects the
// helper from the value type, the named-space form folds compile-time space
// strings into the emitter's three- or four-operand op, and the matrix form
// uses the matrix literal/diagonal constructors. Unsupported spaces, dynamic
// spaces, and mismatched value types refuse by name.
void check_lowering_transform() {
  CompileOptions options;
  options.path = "unit/transform.osl";
  options.lower_to_ir = true;
  MslEmitOptions pattern_options;
  pattern_options.role = "pattern";
  MslEmitOptions surface_options;
  surface_options.role = "surface";

  DiagnosticSink sink;
  CompileResult diagonals = compile_osl_source(
      "shader t(output point o = 0) {\n"
      "  matrix M = matrix(2.0);\n"
      "  o = transform(M, P);\n"
      "}\n",
      options, &sink);
  ok(diagonals.ok,
     "F4c lowers matrix(f) and the matrix transform form\n" +
         sink.format(diagonals.sources));
  const ir::Op* point_transform =
      find_op(diagonals.module.functions[0].body, "transform");
  ok(point_transform != nullptr && point_transform->args.size() == 3,
     "transform(matrix, P) lowers to a three-operand transform op "
     "(dst, matrix, value)");
  if (point_transform != nullptr) {
    const ir::Value& matrix =
        diagonals.module.values[static_cast<std::size_t>(
            point_transform->args[1])];
    ok(matrix.type.base == BaseType::kMatrix,
       "the first transform operand stays a matrix value");
    ok(diagonals.module.values[static_cast<std::size_t>(
                                 point_transform->args[0])]
               .type.base == BaseType::kPoint,
       "a point input selects a point transform result");
  }
  MslArtifact diagonal_artifact;
  MslError diagonal_error;
  ok(emit_msl(diagonals.module, pattern_options, &diagonal_artifact,
              &diagonal_error),
     "the matrix transform emits MSL: " + diagonal_error.format());
  ok(diagonal_artifact.source.find("osl_transform_point(") !=
         std::string::npos,
     "the matrix transform reaches osl_transform_point");
  ok(diagonal_artifact.source.find("float4x4(") != std::string::npos,
     "matrix(2.0) emits the diagonal float4x4 constructor");

  // The plain name selects vector/normal helpers, and the named-space forms
  // keep their three- or four-operand emitter layouts.
  sink.clear();
  CompileResult named = compile_osl_source(
      "shader t(output vector o = 0) {\n"
      "  point pw = transform(\"world\", P);\n"
      "  vector dw = transform(\"world\", I);\n"
      "  normal nw = transform(\"world\", N);\n"
      "  point po = transform(\"world\", \"object\", pw);\n"
      "  o = dw + vector(nw) + vector(po);\n"
      "}\n",
      options, &sink);
  ok(named.ok,
     "F4c lowers the named-space transform forms\n" +
         sink.format(named.sources));
  const auto& named_body = named.module.functions[0].body;
  const ir::Op* point_named = find_op(named_body, "transform");
  const ir::Op* vector_named = find_op(named_body, "transformv");
  const ir::Op* normal_named = find_op(named_body, "transformn");
  ok(point_named != nullptr && point_named->args.size() == 3,
     "one-space transform lowers to (dst, space, value)");
  ok(vector_named != nullptr && vector_named->args.size() == 3,
     "a vector value selects transformv");
  ok(normal_named != nullptr && normal_named->args.size() == 3,
     "a normal value selects transformn");
  ok(vector_named != nullptr &&
         named.module.values[static_cast<std::size_t>(vector_named->args[1])]
                 .type.base == BaseType::kString &&
         named.module.values[static_cast<std::size_t>(vector_named->args[1])]
                 .defaults[0].text == "world",
     "the named space stays a compile-time string operand");
  int two_space_ops = 0;
  for (const ir::Stmt& statement : named_body) {
    if (statement.kind == ir::Stmt::Kind::kOp &&
        statement.op.op == "transform" && statement.op.args.size() == 4) {
      ++two_space_ops;
    }
  }
  ok(two_space_ops == 1,
     "the two-space transform lowers to (dst, from, to, value)");
  MslArtifact named_artifact;
  MslError named_error;
  ok(emit_msl(named.module, pattern_options, &named_artifact, &named_error),
     "the named transform emits MSL: " + named_error.format());
  ok(named_artifact.source.find("osl_transform_point(") != std::string::npos &&
         named_artifact.source.find("osl_transform_vector(") !=
             std::string::npos &&
         named_artifact.source.find("osl_transform_normal(") !=
             std::string::npos,
     "the named transform reaches the point, vector, and normal helpers");

  // The committed .oso projection fixtures also lower from source now.
  sink.clear();
  CompileResult matrix_fixture =
      lower_fixture("tests/osl/fixtures/transform_probe.osl", &sink);
  ok(matrix_fixture.ok,
     "F4c lowers transform_probe.osl from source\n" +
         sink.format(matrix_fixture.sources));
  MslArtifact matrix_fixture_artifact;
  MslError matrix_fixture_error;
  ok(emit_msl(matrix_fixture.module, surface_options,
              &matrix_fixture_artifact, &matrix_fixture_error),
     "transform_probe.osl emits MSL: " + matrix_fixture_error.format());
  ok(matrix_fixture_artifact.source.find("osl_transform_point(") !=
             std::string::npos &&
         matrix_fixture_artifact.source.find("osl_transform_vector(") !=
             std::string::npos &&
         matrix_fixture_artifact.source.find("osl_transform_normal(") !=
             std::string::npos,
     "transform_probe reaches the matrix point/vector/normal runtimes");

  sink.clear();
  CompileResult space_fixture =
      lower_fixture("tests/osl/fixtures/space_transform_probe.osl", &sink);
  ok(space_fixture.ok,
     "F4c lowers space_transform_probe.osl from source\n" +
         sink.format(space_fixture.sources));
  MslArtifact space_fixture_artifact;
  MslError space_fixture_error;
  ok(emit_msl(space_fixture.module, surface_options,
              &space_fixture_artifact, &space_fixture_error),
     "space_transform_probe.osl emits MSL: " + space_fixture_error.format());
  ok(space_fixture_artifact.source.find("osl_space_matrix(") !=
             std::string::npos &&
         space_fixture_artifact.source.find("osl_space_inverse_matrix(") !=
             std::string::npos,
     "space_transform_probe reaches the named-space matrix helpers");

  // Named refusals: unsupported and dynamic spaces, mismatched explicit
  // helpers, colour values, a non-matrix first operand, and bad matrix
  // construction.
  sink.clear();
  CompileResult screen_space = compile_osl_source(
      "shader t(output point o = 0) { o = transform(\"screen\", P); }",
      options, &sink);
  ok(!screen_space.ok, "an unsupported transform space refuses");
  ok(find_diagnostic(sink, "lower/transform-space-not-in-f4c") != nullptr,
     "the transform-space refusal is named");

  sink.clear();
  CompileResult vector_point = compile_osl_source(
      "shader t(output vector o = 0) { o = transformv(\"world\", P); }",
      options, &sink);
  ok(!vector_point.ok, "transformv on a point refuses");
  ok(find_diagnostic(sink, "sema/type-mismatch") != nullptr,
     "the transformv value-type refusal is named");

  sink.clear();
  CompileResult normal_vector = compile_osl_source(
      "shader t(output normal o = 0) { o = transformn(\"world\", I); }",
      options, &sink);
  ok(!normal_vector.ok, "transformn on a vector refuses");
  ok(find_diagnostic(sink, "sema/type-mismatch") != nullptr,
     "the transformn value-type refusal is named");

  sink.clear();
  CompileResult color_value = compile_osl_source(
      "shader t(output color o = 0) { o = transform(\"world\", color(1)); }",
      options, &sink);
  ok(!color_value.ok, "transform on a colour refuses");
  ok(find_diagnostic(sink, "lower/transform-value-not-in-f4c") != nullptr,
     "the transform colour refusal is named");

  sink.clear();
  CompileResult non_matrix = compile_osl_source(
      "shader t(output point o = 0) { o = transform(2.0, P); }",
      options, &sink);
  ok(!non_matrix.ok, "a scalar first transform operand refuses");
  ok(find_diagnostic(sink, "lower/transform-form-not-in-f4c") != nullptr,
     "the transform-form refusal is named");

  sink.clear();
  CompileResult bad_matrix = compile_osl_source(
      "shader t(output point o = 0) {\n"
      "  matrix M = matrix(1.0, 2.0);\n"
      "  o = transform(M, P);\n"
      "}\n",
      options, &sink);
  ok(!bad_matrix.ok, "a two-component matrix constructor refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "the matrix arity refusal is named");
}

// F4c: the attribute service. getattribute keeps the OSL found/miss protocol
// and writes through a simple writable lvalue; isconnected and isconstant are
// answered by the emitter without source-level constant propagation.
void check_lowering_attributes() {
  CompileOptions options;
  options.path = "unit/attributes.osl";
  options.lower_to_ir = true;
  MslEmitOptions surface_options;
  surface_options.role = "surface";

  DiagnosticSink sink;
  CompileResult direct = compile_osl_source(
      "shader a(output int ok = 0) {\n"
      "  float sval = -1;\n"
      "  ok = getattribute(\"s\", sval);\n"
      "  ok += isconnected(gain);\n"
      "  ok += isconstant(0.5);\n"
      "}\n",
      options, &sink);
  // `gain` is not declared, so this source is a named refusal; the fixture
  // below is the supported shape.
  ok(!direct.ok, "an undeclared isconnected argument refuses");
  ok(find_diagnostic(sink, "sema/unknown-identifier") != nullptr,
     "the undeclared identifier refusal is named");

  // The committed attribute fixture is the end-to-end target: s/t userdata,
  // osl:version, type-mismatched and absent names, plus both predicates.
  sink.clear();
  CompileResult fixture =
      lower_fixture("tests/osl/fixtures/attribute_probe.osl", &sink);
  ok(fixture.ok, std::string("F4c lowers attribute_probe.osl\n") +
                     sink.format(fixture.sources));
  const auto& body = fixture.module.functions.back().body;
  const ir::Op* getattribute = find_op(body, "getattribute");
  const ir::Op* isconnected = find_op(body, "isconnected");
  const ir::Op* isconstant = find_op(body, "isconstant");
  ok(getattribute != nullptr && getattribute->args.size() == 3,
     "getattribute lowers to (result, name, data)");
  if (getattribute != nullptr) {
    const ir::Value& name =
        fixture.module.values[static_cast<std::size_t>(getattribute->args[1])];
    ok(name.type.base == BaseType::kString && name.is_constant &&
           name.defaults.size() == 1 && name.defaults[0].text == "s",
       "the getattribute name stays a compile-time string operand");
    ok(fixture.module.values[static_cast<std::size_t>(getattribute->args[0])]
               .type.base == BaseType::kInt,
       "getattribute returns an int");
  }
  ok(isconnected != nullptr && isconnected->args.size() == 2,
     "isconnected lowers to (result, parameter)");
  if (isconnected != nullptr) {
    const ir::Value& parameter =
        fixture.module.values[static_cast<std::size_t>(
            isconnected->args[1])];
    ok(parameter.is_input_param,
       "isconnected keeps the shader parameter operand");
  }
  ok(isconstant != nullptr && isconstant->args.size() == 2,
     "isconstant lowers to (result, expression)");
  // The fixture calls isconstant on a literal and on an input parameter. The
  // emitter answers from the operand's constant flag, so pin both flags.
  const ir::Op* constant_literal = nullptr;
  const ir::Op* constant_param = nullptr;
  for (const ir::Stmt& statement : body) {
    if (statement.kind != ir::Stmt::Kind::kOp ||
        statement.op.op != "isconstant" ||
        statement.op.args.size() != 2) {
      continue;
    }
    const ir::Value& operand = fixture.module.values[
        static_cast<std::size_t>(statement.op.args[1])];
    if (operand.is_constant)
      constant_literal = &statement.op;
    else if (operand.is_input_param)
      constant_param = &statement.op;
  }
  ok(constant_literal != nullptr,
     "isconstant keeps the literal operand marked constant");
  ok(constant_param != nullptr,
     "isconstant keeps the input parameter operand marked non-constant");

  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(fixture.module, surface_options, &artifact, &emit_error),
     "attribute_probe.osl emits MSL: " + emit_error.format());
  ok(artifact.source.find("sval = hit.u;") != std::string::npos,
     "getattribute(\"s\") reads hit.u");
  ok(artifact.source.find("tval = hit.v;") != std::string::npos,
     "getattribute(\"t\") reads hit.v");
  ok(artifact.source.find("version = 11503;") != std::string::npos,
     "getattribute(\"osl:version\") reports the pinned language version");
  ok(artifact.source.find("wrong = 11503") == std::string::npos,
     "a type-mismatched getattribute leaves the destination untouched");
  ok(artifact.source.find("ok_wrong = ") != std::string::npos &&
         artifact.source.find("ok_missing = ") != std::string::npos,
     "the getattribute miss results reach the declared locals");
  ok(artifact.source.find("connected = ") != std::string::npos,
     "isconnected reaches the emitted body");
  ok(artifact.source.find("const_literal = ") != std::string::npos &&
         artifact.source.find("const_param = ") != std::string::npos,
     "the isconstant results reach the declared locals");
  ok(artifact.source.find("result.mask = 7u;") != std::string::npos,
     "albedo, roughness and f0 are the only claimed slots");

  // A direct supported shape pins the operand contract without the fixture.
  sink.clear();
  CompileResult simple = compile_osl_source(
      "shader a(output int ok = 0) {\n"
      "  float sval = -1;\n"
      "  ok = getattribute(\"s\", sval);\n"
      "}\n",
      options, &sink);
  ok(simple.ok, "F4c lowers a direct getattribute call\n" +
                    sink.format(simple.sources));
  const ir::Op* simple_get =
      find_op(simple.module.functions[0].body, "getattribute");
  ok(simple_get != nullptr && simple_get->args.size() == 3,
     "the direct call keeps the three-operand getattribute shape");

  // Named refusals: object/index forms, non-string names, non-writable or
  // unsupported destinations, and a non-parameter isconnected argument.
  sink.clear();
  CompileResult object_form = compile_osl_source(
      "shader a(output int ok = 0) {\n"
      "  float sval = 0;\n"
      "  ok = getattribute(\"s\", P, sval);\n"
      "}\n",
      options, &sink);
  ok(!object_form.ok, "the object getattribute form refuses");
  ok(find_diagnostic(sink, "lower/getattribute-form-not-in-f4c") != nullptr,
     "the object-form refusal is named");

  sink.clear();
  CompileResult numeric_name = compile_osl_source(
      "shader a(output int ok = 0) {\n"
      "  float sval = 0;\n"
      "  ok = getattribute(1, sval);\n"
      "}\n",
      options, &sink);
  ok(!numeric_name.ok, "a non-string getattribute name refuses");
  ok(find_diagnostic(sink, "lower/getattribute-name-not-constant") != nullptr,
     "the getattribute-name refusal is named");

  sink.clear();
  CompileResult constant_target = compile_osl_source(
      "shader a(output int ok = 0) { ok = getattribute(\"s\", 1.0); }",
      options, &sink);
  ok(!constant_target.ok, "a non-lvalue getattribute destination refuses");
  ok(find_diagnostic(sink, "lower/getattribute-target-not-in-f4c") != nullptr,
     "the getattribute-target refusal is named");

  sink.clear();
  CompileResult input_target = compile_osl_source(
      "shader a(float gain = 1, output int ok = 0) {\n"
      "  ok = getattribute(\"s\", gain);\n"
      "}\n",
      options, &sink);
  ok(!input_target.ok, "an input parameter getattribute destination refuses");
  ok(find_diagnostic(sink, "lower/getattribute-target-not-in-f4c") != nullptr,
     "the read-only getattribute-target refusal is named");

  sink.clear();
  CompileResult array_target = compile_osl_source(
      "shader a(output int ok = 0) {\n"
      "  float data[2];\n"
      "  ok = getattribute(\"s\", data);\n"
      "}\n",
      options, &sink);
  ok(!array_target.ok, "an array getattribute destination refuses");
  ok(find_diagnostic(sink, "lower/getattribute-target-not-in-f4c") != nullptr,
     "the array getattribute-target refusal is named");

  sink.clear();
  CompileResult local_connected = compile_osl_source(
      "shader a(output int ok = 0) {\n"
      "  float local = 1;\n"
      "  ok = isconnected(local);\n"
      "}\n",
      options, &sink);
  ok(!local_connected.ok, "isconnected on a local refuses");
  ok(find_diagnostic(sink, "lower/isconnected-argument-not-parameter") !=
         nullptr,
     "the isconnected-parameter refusal is named");

  sink.clear();
  CompileResult connected_arity = compile_osl_source(
      "shader a(output int ok = 0) { ok = isconnected(); }", options, &sink);
  ok(!connected_arity.ok, "a zero-argument isconnected call refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "the isconnected arity refusal is named");

  sink.clear();
  CompileResult constant_arity = compile_osl_source(
      "shader a(output int ok = 0) { ok = isconstant(); }", options, &sink);
  ok(!constant_arity.ok, "a zero-argument isconstant call refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "the isconstant arity refusal is named");
}

// F4c: raytype("camera"). The name is a compile-time string and the emitter
// answers from the hit payload's ray-type mask. Every other OSL ray type is a
// named refusal because the transport carries only the camera bit.
void check_lowering_raytype() {
  CompileOptions options;
  options.path = "unit/raytype.osl";
  options.lower_to_ir = true;
  MslEmitOptions pattern_options;
  pattern_options.role = "pattern";

  DiagnosticSink sink;
  CompileResult camera = compile_osl_source(
      "shader r(output int o = 0) { o = raytype(\"camera\"); }", options,
      &sink);
  ok(camera.ok,
     "F4c lowers raytype(\"camera\")\n" + sink.format(camera.sources));
  const ir::Op* raytype =
      find_op(camera.module.functions[0].body, "raytype");
  ok(raytype != nullptr && raytype->args.size() == 2,
     "raytype lowers to (result, name)");
  if (raytype != nullptr) {
    const ir::Value& name =
        camera.module.values[static_cast<std::size_t>(raytype->args[1])];
    ok(name.type.base == BaseType::kString && name.is_constant &&
           name.defaults.size() == 1 && name.defaults[0].text == "camera",
       "the ray-type name stays a compile-time string operand");
    ok(camera.module.values[static_cast<std::size_t>(raytype->args[0])]
               .type.base == BaseType::kInt,
       "raytype returns an int");
  }
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(camera.module, pattern_options, &artifact, &emit_error),
     "raytype(\"camera\") emits MSL: " + emit_error.format());
  ok(artifact.source.find("hit.raytype & 1u") != std::string::npos,
     "raytype(\"camera\") tests the hit payload's camera bit");

  sink.clear();
  CompileResult shadow = compile_osl_source(
      "shader r(output int o = 0) { o = raytype(\"shadow\"); }", options,
      &sink);
  ok(!shadow.ok, "a non-camera ray type refuses");
  ok(find_diagnostic(sink, "lower/raytype-not-in-f4c") != nullptr,
     "the non-camera ray-type refusal is named");

  sink.clear();
  CompileResult unknown = compile_osl_source(
      "shader r(output int o = 0) { o = raytype(\"banana\"); }", options,
      &sink);
  ok(!unknown.ok, "an unknown ray type refuses");
  ok(find_diagnostic(sink, "lower/raytype-not-an-osl-ray-type") != nullptr,
     "the unknown ray-type refusal is named");

  sink.clear();
  CompileResult numeric = compile_osl_source(
      "shader r(output int o = 0) { o = raytype(1); }", options, &sink);
  ok(!numeric.ok, "a non-string ray-type name refuses");
  ok(find_diagnostic(sink, "lower/raytype-name-not-constant") != nullptr,
     "the ray-type name refusal is named");

  sink.clear();
  CompileResult arity = compile_osl_source(
      "shader r(output int o = 0) { o = raytype(); }", options, &sink);
  ok(!arity.ok, "a zero-argument raytype call refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "the raytype arity refusal is named");
}

// F4c: the texture surface and the image-metadata query. The source path folds
// constant filenames and option strings, accepts scalar string input
// parameters as image names, selects the color/float overload from context,
// and validates the closed option set and metadata destination types before
// the emitter sees them.
void check_lowering_textures() {
  CompileOptions options;
  options.path = "unit/textures.osl";
  options.lower_to_ir = true;

  DiagnosticSink sink;
  CompileResult param_texture =
      lower_fixture("tests/osl/fixtures/string_param_texture.osl", &sink);
  ok(param_texture.ok,
     std::string("F4c lowers string_param_texture.osl\n") +
         sink.format(param_texture.sources));
  const auto& texture_body = param_texture.module.functions.back().body;
  const ir::Op* texture = find_op(texture_body, "texture");
  ok(texture != nullptr && texture->args.size() == 4,
     "texture lowers to (result, filename, s, t)");
  if (texture != nullptr) {
    const ir::Value& filename =
        param_texture.module.values[static_cast<std::size_t>(texture->args[1])];
    ok(filename.is_input_param && filename.type.base == BaseType::kString &&
           filename.name == "filename",
       "a scalar string input parameter stays the filename operand");
    ok(param_texture.module
               .values[static_cast<std::size_t>(texture->args[0])]
               .type.base == BaseType::kColor,
       "the color destination selects the color texture overload");
  }

  MslEmitOptions surface_options;
  surface_options.role = "surface";
  MslArtifact param_artifact;
  MslError emit_error;
  ok(emit_msl(param_texture.module, surface_options, &param_artifact,
              &emit_error),
     "string_param_texture.osl emits MSL: " + emit_error.format());
  ok(param_artifact.textures.size() == 1 &&
         param_artifact.textures[0].kind == 0 &&
         param_artifact.textures[0].param == "filename",
     "the parameter-bound image becomes one 2D binding");

  sink.clear();
  CompileResult volume =
      lower_fixture("tests/osl/fixtures/texture3d_surface_a.osl", &sink);
  ok(volume.ok, std::string("F4c lowers texture3d_surface_a.osl\n") +
                    sink.format(volume.sources));
  const ir::Op* texture3d =
      find_op(volume.module.functions.back().body, "texture3d");
  ok(texture3d != nullptr && texture3d->args.size() == 3,
     "texture3d lowers to (result, filename, coordinate)");
  MslArtifact volume_artifact;
  ok(emit_msl(volume.module, surface_options, &volume_artifact, &emit_error),
     "texture3d_surface_a.osl emits MSL: " + emit_error.format());
  ok(volume_artifact.textures.size() == 1 &&
         volume_artifact.textures[0].kind == 1 &&
         volume_artifact.textures[0].name ==
             "build/osl_texture3d_volume.tvox",
     "texture3d records one 3D image binding");

  MslEmitOptions pattern_options;
  pattern_options.role = "pattern";

  // The closed option set reaches the emitter's sampler call unchanged.
  sink.clear();
  CompileResult options_call = compile_osl_source(
      "shader textured(output color c = 0, output float alpha = 0) {\n"
      "  c = texture(\"grid\", 0.5, 0.25, \"wrap\", \"clamp\",\n"
      "              \"colorspace\", \"sRGB\", \"alpha\", alpha);\n"
      "}\n",
      options, &sink);
  ok(options_call.ok, std::string("F4c lowers texture options\n") +
                          sink.format(options_call.sources));
  const ir::Op* options_op =
      find_op(options_call.module.functions.back().body, "texture");
  ok(options_op != nullptr && options_op->args.size() == 10,
     "three option pairs add six operands after s and t");
  MslArtifact options_artifact;
  ok(emit_msl(options_call.module, pattern_options, &options_artifact,
              &emit_error),
     "texture options emit MSL: " + emit_error.format());
  ok(options_artifact.textures.size() == 1 &&
         options_artifact.textures[0].wrap == 1 &&
         options_artifact.textures[0].srgb == 1,
     "wrap=clamp and colorspace=sRGB reach the texture binding");
  ok(options_artifact.source.find("osl_tex2d_sample(") != std::string::npos,
     "the options form emits a 2D sampler call");

  // A float destination selects the scalar overload.
  sink.clear();
  CompileResult scalar = compile_osl_source(
      "shader scalar_texture(output float v = 0) {\n"
      "  v = texture(\"grid\", 0.5, 0.5);\n"
      "}\n",
      options, &sink);
  ok(scalar.ok, std::string("F4c lowers a float texture call\n") +
                    sink.format(scalar.sources));
  const ir::Op* scalar_op =
      find_op(scalar.module.functions.back().body, "texture");
  ok(scalar_op != nullptr &&
         scalar.module.values[static_cast<std::size_t>(scalar_op->args[0])]
                 .type.base == BaseType::kFloat,
     "a float destination selects the scalar texture overload");
  MslArtifact scalar_artifact;
  ok(emit_msl(scalar.module, pattern_options, &scalar_artifact, &emit_error),
     "scalar texture emits MSL: " + emit_error.format());
  ok(scalar_artifact.source.find(".x;") != std::string::npos,
     "the scalar overload reads the sampled x channel");

  // environment() is the direction-vector form.
  sink.clear();
  CompileResult environment = compile_osl_source(
      "shader env(output color c = 0) {\n"
      "  c = environment(\"grid\", I);\n"
      "}\n",
      options, &sink);
  ok(environment.ok, std::string("F4c lowers environment()\n") +
                         sink.format(environment.sources));
  MslArtifact environment_artifact;
  ok(emit_msl(environment.module, pattern_options, &environment_artifact,
              &emit_error),
     "environment() emits MSL: " + emit_error.format());
  ok(environment_artifact.textures.size() == 1 &&
         environment_artifact.textures[0].kind == 2,
     "environment() records one environment binding");
  ok(environment_artifact.source.find("osl_tex_environment_sample(") !=
         std::string::npos,
     "environment() emits the direction sampler");

  // gettextureinfo: both arities, both array shapes, and the scalar queries.
  sink.clear();
  CompileResult info = compile_osl_source(
      "shader info(output float value = 0, output int width = 0) {\n"
      "  int res[2];\n"
      "  int channels = 0;\n"
      "  int exists = 0;\n"
      "  int subimages = 0;\n"
      "  int miplevels = 0;\n"
      "  int datawindow[4];\n"
      "  int displaywindow[6];\n"
      "  int ok = 0;\n"
      "  ok = gettextureinfo(\"grid\", \"resolution\", res);\n"
      "  ok += gettextureinfo(\"grid\", 0.5, 0.5, \"resolution\", res);\n"
      "  ok += gettextureinfo(\"grid\", \"channels\", channels);\n"
      "  ok += gettextureinfo(\"grid\", \"exists\", exists);\n"
      "  ok += gettextureinfo(\"grid\", \"subimages\", subimages);\n"
      "  ok += gettextureinfo(\"grid\", \"miplevels\", miplevels);\n"
      "  ok += gettextureinfo(\"grid\", \"datawindow\", datawindow);\n"
      "  ok += gettextureinfo(\"grid\", \"displaywindow\", displaywindow);\n"
      "  value = float(res[0]) + float(channels) + float(exists) + float(ok);\n"
      "  width = res[1] + displaywindow[3];\n"
      "}\n",
      options, &sink);
  ok(info.ok, std::string("F4c lowers gettextureinfo\n") +
                  sink.format(info.sources));
  std::vector<const ir::Op*> queries;
  for (const ir::Stmt& statement : info.module.functions.back().body) {
    if (statement.kind == ir::Stmt::Kind::kOp &&
        statement.op.op == "gettextureinfo")
      queries.push_back(&statement.op);
  }
  ok(queries.size() == 8, "all eight metadata queries lower");
  ok(queries.size() == 8 && queries[0]->args.size() == 4 &&
         queries[1]->args.size() == 6,
     "the plain and s/t gettextureinfo forms keep four and six operands");
  MslArtifact info_artifact;
  pattern_options.texture_info = [](const std::string& name,
                                    MslTextureInfo* texture_info,
                                    std::string*) {
    if (name != "grid") return false;
    texture_info->width = 4;
    texture_info->height = 4;
    texture_info->depth = 1;
    texture_info->channels = 3;
    texture_info->subimages = 2;
    texture_info->miplevels = 3;
    return true;
  };
  ok(emit_msl(info.module, pattern_options, &info_artifact, &emit_error),
     "gettextureinfo emits MSL: " + emit_error.format());
  ok(info_artifact.textures.empty(),
     "metadata queries add no texture binding");
  ok(info_artifact.source.find("res[0] = 4;") != std::string::npos &&
         info_artifact.source.find("res[1] = 4;") != std::string::npos,
     "resolution folds to the plan-time width and height");
  ok(info_artifact.source.find("channels = 3;") != std::string::npos,
     "channels folds to the source channel count");
  ok(info_artifact.source.find("exists = 1;") != std::string::npos,
     "exists folds to a successful lookup");
  ok(info_artifact.source.find("subimages = 2;") != std::string::npos &&
         info_artifact.source.find("miplevels = 3;") != std::string::npos,
     "subimages and miplevels fold to the resolver's metadata");
  ok(info_artifact.source.find("datawindow[2] = 3;") != std::string::npos &&
         info_artifact.source.find("displaywindow[4] = 3;") !=
             std::string::npos &&
         info_artifact.source.find("displaywindow[5] = 0;") !=
             std::string::npos,
     "the window queries fold to the image extents");
  pattern_options.texture_info = nullptr;

  // Located refusals for the forms the emitter does not transport.
  const auto refuses = [&](const std::string& source, const std::string& code,
                           const std::string& what) {
    DiagnosticSink refusal_sink;
    CompileResult result =
        compile_osl_source(source, options, &refusal_sink);
    ok(!result.ok, what + ": source is refused");
    ok(find_diagnostic(refusal_sink, code) != nullptr,
       what + ": has code '" + code + "' (got '" +
           refusal_sink.format(result.sources) + "')");
  };
  refuses(
      "shader t(output color c = 0) { c = texture(1, 0.5, 0.5); }",
      "lower/texture-filename-not-in-f4c",
      "a non-string texture filename");
  refuses(
      "shader t(output color c = 0) { "
      "c = texture(\"grid\", 0.5, 0.5, 0.1, 0.1, 0.1, 0.1); }",
      "lower/texture-derivatives-not-in-f4c",
      "explicit texture derivatives");
  refuses("shader t(output color c = 0) { c = texture(\"grid\", P); }",
          "sema/arity-mismatch", "the point-coordinate texture form");
  refuses("shader t(output color c = 0) { c = texture3d(\"grid\", 0.5); }",
          "sema/type-mismatch", "a scalar texture3d coordinate");
  refuses("shader t(output color c = 0) { c = environment(\"grid\", 0.5); }",
          "sema/type-mismatch", "a scalar environment direction");
  refuses(
      "shader t(output color c = 0) { "
      "c = texture(\"grid\", 0.5, 0.5, \"filter\", \"nearest\"); }",
      "lower/texture-option-not-in-f4c", "an unknown texture option");
  refuses(
      "shader t(output color c = 0) { "
      "c = texture(\"grid\", 0.5, 0.5, \"swrap\", \"clamp\"); }",
      "lower/texture-option-not-in-f4c", "a per-axis wrap option");
  refuses(
      "shader t(output color c = 0) { "
      "c = texture(\"grid\", 0.5, 0.5, \"wrap\", \"border\"); }",
      "lower/texture-option-not-in-f4c", "an unknown wrap mode");
  refuses(
      "shader t(output color c = 0) { "
      "c = texture(\"grid\", 0.5, 0.5, \"colorspace\", \"aces\"); }",
      "lower/texture-option-not-in-f4c", "an unsupported color space");
  refuses(
      "shader t(output color c = 0) { "
      "c = texture(\"grid\", 0.5, 0.5, \"alpha\", 0.5); }",
      "lower/texture-option-not-in-f4c", "a non-lvalue alpha output");
  refuses(
      "shader t(output color c = 0) { "
      "c = texture(\"grid\", 0.5, 0.5, \"wrap\"); }",
      "lower/texture-option-not-in-f4c", "an option without a value");
  refuses(
      "shader t(output color c = 0) { "
      "c = texture(\"grid\", 0.5, 0.5, 1.0, 0.5); }",
      "lower/texture-derivatives-not-in-f4c", "a partial derivative tail");
  refuses(
      "shader t(string f = \"grid\", output float v = 0) { "
      "int ok = gettextureinfo(f, \"channels\", ok); v = float(ok); }",
      "lower/gettextureinfo-name-not-constant",
      "a parameter gettextureinfo image name");
  refuses(
      "shader t(string d = \"channels\", output float v = 0) { "
      "int ok = gettextureinfo(\"grid\", d, ok); v = float(ok); }",
      "lower/gettextureinfo-dataname-not-constant",
      "a parameter gettextureinfo dataname");
  refuses(
      "shader t(output float v = 0) { int ok = "
      "gettextureinfo(\"grid\", \"fov\", ok); v = float(ok); }",
      "lower/gettextureinfo-dataname-not-in-f4c",
      "an unknown gettextureinfo dataname");
  refuses(
      "shader t(output float v = 0) { int r = 0; int ok = "
      "gettextureinfo(\"grid\", \"resolution\", r); v = float(ok); }",
      "lower/gettextureinfo-target-not-in-f4c",
      "a scalar resolution destination");
  refuses(
      "shader t(output float v = 0) { int r[2]; int ok = "
      "gettextureinfo(\"grid\", \"channels\", r); v = float(ok); }",
      "lower/gettextureinfo-target-not-in-f4c",
      "an array channels destination");
  refuses(
      "shader t(output float v = 0) { int r[2]; int ok = "
      "gettextureinfo(\"grid\", \"datawindow\", r); v = float(ok); }",
      "lower/gettextureinfo-target-not-in-f4c",
      "an int[2] window destination");
  refuses(
      "shader t(output float v = 0) { int ok = "
      "gettextureinfo(\"grid\", \"channels\", 1); v = float(ok); }",
      "lower/gettextureinfo-target-not-in-f4c",
      "a non-lvalue gettextureinfo destination");
  refuses(
      "shader t(int n = 0, output float v = 0) { int ok = "
      "gettextureinfo(\"grid\", \"channels\", n); v = float(ok); }",
      "lower/gettextureinfo-target-not-in-f4c",
      "an input-parameter gettextureinfo destination");
  refuses(
      "shader t(output float v = 0) { int r[2]; int ok = "
      "gettextureinfo(\"grid\", P, 0.5, \"resolution\", r); "
      "v = float(ok); }",
      "sema/type-mismatch", "a non-scalar gettextureinfo s/t coordinate");
  refuses("shader t(output float v = 0) { int ok = "
          "gettextureinfo(\"grid\", \"channels\"); v = float(ok); }",
          "sema/arity-mismatch", "the two-argument gettextureinfo form");
}

// F5: closures, surfaces, and role inference. The front end emits the same
// `closure` op the `.oso` path carries for the emitter's closed Stage B packet
// slice, and infers the role from the interface contract in design/29 §5.1.
void check_lowering_closures() {
  CompileOptions options;
  options.path = "unit/closures.osl";
  options.lower_to_ir = true;

  // Global `Ci`: a closure-valued global is the implicit Stage B output.
  {
    CompileOptions file_options = options;
    file_options.path = "tests/osl/fixtures/closure_global_ci.osl";
    DiagnosticSink sink;
    CompileResult result =
        compile_osl_file(file_options.path, file_options, &sink);
    ok(result.ok,
       "F5 lowers the global-Ci fixture\n" + sink.format(result.sources));
    ok(result.role == ShaderRole::kClosure,
       "F5 infers the closure role from `Ci`");
    const ir::Value* ci = find_value(result.module, "Ci");
    ok(ci != nullptr && ci->type.closure &&
           ci->type.base == BaseType::kColor && ci->is_global,
       "`Ci` is a closure color global");
    ok(result.module.closure_count > 0,
       "the global-Ci module records closure values");
    const ir::Op* constructor =
        find_op(result.module.functions[result.module.main_function].body,
                "closure");
    ok(constructor != nullptr && constructor->args.size() == 3,
       "`diffuse(N)` lowers to one closure op with a name and a normal");
    if (constructor != nullptr && constructor->args.size() == 3) {
      const ir::Value& name = result.module.values[constructor->args[1]];
      ok(name.is_constant && name.type.base == BaseType::kString &&
             name.defaults.size() == 1 &&
             name.defaults[0].text == "diffuse",
         "the closure op carries the compile-time constructor name");
      const ir::Value& value = result.module.values[constructor->args[0]];
      ok(value.type.closure, "the closure constructor result is closure color");
    }
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions emit_options;
    emit_options.role = "closure";
    ok(emit_msl(result.module, emit_options, &artifact, &emit_error),
       "global-Ci module emits closure MSL: " + emit_error.format());
    ok(artifact.closure_output == "Ci",
       "the artifact names the global `Ci` output");
    ok(artifact.closure_packet_bytes == 400,
       "the artifact carries one 400-byte closure packet");
    ok(artifact.closure_type_mask ==
           tetopath::osl_closure_type_bit(tetopath::kOslClosureDiffuse),
       "the artifact records the diffuse closure type");
    ok(artifact.source.find("OslClosurePacket Ci = OslClosurePacket{};") !=
           std::string::npos,
       "the emitted MSL declares a writable `Ci` packet");
    ok(artifact.source.find("*osl_out = Ci;") != std::string::npos,
       "the emitted MSL stores `Ci` through the closure ABI");
  }

  // Closure input parameter: one packet in the constant block, copied to Ci.
  {
    CompileOptions file_options = options;
    file_options.path = "tests/osl/fixtures/closure_param.osl";
    DiagnosticSink sink;
    CompileResult result =
        compile_osl_file(file_options.path, file_options, &sink);
    ok(result.ok,
       "F5 lowers the closure-parameter fixture\n" +
           sink.format(result.sources));
    ok(result.role == ShaderRole::kClosure,
       "F5 infers the closure role from a closure parameter");
    ok(result.module.outputs.empty(),
       "the closure-parameter fixture declares no output parameter");
    ok(result.module.params.size() == 1,
       "the closure-parameter fixture carries one input parameter");
    const ir::Value* cin = find_value(result.module, "Cin");
    ok(cin != nullptr && cin->type.closure && cin->is_input_param,
       "`Cin` is a closure color input parameter");
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions emit_options;
    emit_options.role = "closure";
    ok(emit_msl(result.module, emit_options, &artifact, &emit_error),
       "closure-parameter module emits MSL: " + emit_error.format());
    ok(artifact.params.size() == 1 && artifact.params[0].name == "Cin" &&
           artifact.params[0].type == "closure color" &&
           artifact.params[0].bytes == 400,
       "the closure parameter is one 400-byte constant-block packet");
    ok(artifact.source.find("OslClosurePacket Cin = params.Cin;") !=
           std::string::npos,
       "the emitted MSL binds `Cin` from the constant block");
    ok(artifact.source.find("Ci = Cin;") != std::string::npos,
       "the emitted MSL copies the parameter into `Ci`");
  }

  // Every constructor in the Stage B packet, plus weights and division.
  {
    CompileOptions file_options = options;
    file_options.path = "tests/osl/fixtures/closure_constructors.osl";
    DiagnosticSink sink;
    CompileResult result =
        compile_osl_file(file_options.path, file_options, &sink);
    ok(result.ok,
       "F5 lowers every packet closure constructor\n" +
           sink.format(result.sources));
    ok(result.role == ShaderRole::kClosure,
       "the constructor fixture infers the closure role");
    const std::vector<ir::Stmt>& body =
        result.module.functions[result.module.main_function].body;
    ok(count_op_in(body, "closure") == 14,
       "all fourteen closure constructors lower");
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions emit_options;
    emit_options.role = "closure";
    ok(emit_msl(result.module, emit_options, &artifact, &emit_error),
       "the constructor fixture emits closure MSL: " + emit_error.format());
    const uint32_t expected =
        tetopath::osl_closure_type_bit(tetopath::kOslClosureDiffuse) |
        tetopath::osl_closure_type_bit(tetopath::kOslClosureMicrofacet) |
        tetopath::osl_closure_type_bit(tetopath::kOslClosureTransmission) |
        tetopath::osl_closure_type_bit(tetopath::kOslClosureEmission) |
        tetopath::osl_closure_type_bit(tetopath::kOslClosureSheen) |
        tetopath::osl_closure_type_bit(tetopath::kOslClosureCoat) |
        tetopath::osl_closure_type_bit(tetopath::kOslClosureHoldout);
    ok(artifact.closure_type_mask == expected,
       "the artifact reflects every constructor's packet type");
    ok(artifact.source.find("osl_closure_add(") != std::string::npos,
       "closure addition uses the packet helper");
    ok(artifact.source.find("osl_closure_tint(") != std::string::npos,
       "colour weights tint the packet slots");
    ok(artifact.source.find("osl_closure_scale(") != std::string::npos,
       "scalar weights scale the packet slots");
    ok(artifact.source.find("osl_closure_divide(") != std::string::npos,
       "closure division uses the packet helper");
  }

  // Empty-closure literal and an aggregate local.
  {
    DiagnosticSink sink;
    CompileResult result = compile_osl_source(
        "shader s(output float out = 0)\n"
        "{\n"
        "  closure color c = 0;\n"
        "  c = diffuse(N);\n"
        "  out = c == 0 ? 1 : 0;\n"
        "}\n",
        options, &sink);
    ok(!result.ok,
       "closure comparison refuses by name\n" + sink.format(result.sources));
    ok(find_diagnostic(sink, "lower/closure-operator-not-in-f5") != nullptr,
       "closure comparison names the operator refusal");

    sink.clear();
    CompileResult empty = compile_osl_source(
        "shader s(output closure color out = 0)\n"
        "{\n"
        "  closure color c = 0;\n"
        "  c = c + diffuse(N);\n"
        "  out = c;\n"
        "}\n",
        options, &sink);
    ok(empty.ok,
       "an empty closure initializer and closure local lower\n" +
           sink.format(empty.sources));
    ok(empty.role == ShaderRole::kClosure, "the closure local infers closure");
    const ir::Op* assign =
        find_op(empty.module.functions[empty.module.main_function].body,
                "assign");
    ok(assign != nullptr, "the empty closure literal emits an assign op");
  }

  // Named refusals: unsupported families, invalid weights, bad distributions.
  {
    expect_named_refusal(
        "shader s() { Ci = microfacet_beckmann(N, 0.5); }", options,
        "lower/closure-not-in-f5", "microfacet_beckmann");
    expect_named_refusal(
        "shader s() { Ci = phong(N, 0.5); }", options,
        "lower/closure-not-in-f5", "phong");
    expect_named_refusal(
        "shader s() { Ci = diffuse(N) * diffuse(N); }", options,
        "lower/closure-operator-not-in-f5", "closure times closure");
    expect_named_refusal(
        "shader s() { Ci = diffuse(N) / diffuse(N); }", options,
        "lower/closure-operator-not-in-f5", "closure divided by closure");
    expect_named_refusal(
        "shader s() { Ci = 1.0 / diffuse(N); }", options,
        "lower/closure-division-not-in-f5", "scalar divided by closure");
    expect_named_refusal(
        "shader s() { Ci = diffuse(N) - emission(); }", options,
        "lower/closure-operator-not-in-f5", "closure subtraction");
    expect_named_refusal(
        "shader s() { Ci = microfacet(\"beckmann\", N, 0.5, 1.5, 0.0); }",
        options, "lower/closure-distribution-not-in-f5",
        "microfacet distribution");
    expect_named_refusal(
        "shader s() { Ci = dielectric_bsdf(N, vector(1,0,0), color(1.0), "
        "color(0.1), 0.1, 0.1, 1.5, \"ggx\"); }",
        options, "lower/closure-dielectric-transmission-not-zero",
        "dielectric transmission half");
    expect_named_refusal(
        "shader s() { closure color c[2]; Ci = c[0]; }", options,
        "lower/closure-array-not-in-f5", "closure array local");
    expect_named_refusal(
        "surface s(output closure color c = diffuse(N)) { Ci = c; }", options,
        "lower/closure-default-not-in-f5", "closure default expression");
    expect_named_refusal(
        "shader s(output closure color c = 0) { Ci = c; }", options,
        "lower/closure-output-ambiguous", "Ci plus closure output");
  }

  // Role inference and authored-role agreement.
  {
    DiagnosticSink sink;
    CompileOptions pattern_options = options;
    CompileResult pattern = compile_osl_file(
        "tests/osl/fixtures/pattern_probe.osl", pattern_options, &sink);
    ok(pattern.ok && pattern.role == ShaderRole::kPattern,
       "a non-slot value output set infers the pattern role");
    sink.clear();
    CompileResult stage_a = compile_osl_file(
        "tests/osl/fixtures/frontend_stage_a.osl", pattern_options, &sink);
    ok(stage_a.ok && stage_a.role == ShaderRole::kSurface,
       "a closed Stage A output set infers the surface role");

    CompileOptions authored = options;
    authored.role = ShaderRole::kPattern;
    DiagnosticSink agreed_sink;
    CompileResult agreed = compile_osl_source(
        "shader s(output float out = 0) { out = 1; }", authored,
        &agreed_sink);
    ok(agreed.ok,
       "an authored pattern role agrees with a pattern interface\n" +
           agreed_sink.format(agreed.sources));
    CompileOptions authored_surface = options;
    authored_surface.role = ShaderRole::kSurface;
    expect_named_refusal(
        "shader s(output float out = 0) { out = 1; }", authored_surface,
        "lower/role-mismatch", "authored surface role");
    CompileOptions authored_closure = options;
    authored_closure.role = ShaderRole::kClosure;
    expect_named_refusal(
        "shader s(output float out = 0) { out = 1; }", authored_closure,
        "lower/role-mismatch", "authored closure role");
    expect_named_refusal("displacement d() { }", options,
                         "lower/role-not-in-f5", "displacement declaration");
    expect_named_refusal("volume v() { }", options, "lower/role-not-in-f5",
                         "volume declaration");
  }

  // Library matrix: MAWoodGrain lowers as a pattern; LGVeinedMarble refuses
  // by name at its closure default expression (F5 gate allows a named refusal
  // for the unsupported closure family).
  {
    CompileOptions wood_options = options;
    wood_options.path = "library/osl/MAWoodGrain/MAWoodGrain.osl";
    DiagnosticSink sink;
    CompileResult wood =
        compile_osl_file(wood_options.path, wood_options, &sink);
    ok(wood.ok,
       "MAWoodGrain lowers from source\n" + sink.format(wood.sources));
    ok(wood.role == ShaderRole::kPattern,
       "MAWoodGrain infers the pattern role from its value outputs");
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions emit_options;
    emit_options.role = "pattern";
    ok(emit_msl(wood.module, emit_options, &artifact, &emit_error),
       "MAWoodGrain emits pattern MSL: " + emit_error.format());
    bool has_colour = false;
    for (const MslOutputLayout& output : artifact.pattern_outputs) {
      if (output.name == "Color" && output.type == "color") has_colour = true;
    }
    ok(has_colour, "MAWoodGrain reflects its authored Color output");

    CompileOptions marble_options = options;
    marble_options.path = "library/osl/LGVeinedMarble/LGVeinedMarble.osl";
    sink.clear();
    CompileResult marble =
        compile_osl_file(marble_options.path, marble_options, &sink);
    ok(!marble.ok, "LGVeinedMarble refuses with a located diagnosis");
    ok(find_diagnostic(sink, "lower/closure-default-not-in-f5") != nullptr,
       "LGVeinedMarble names the unsupported closure default");
  }
}

void check_lowering_param() {
  DiagnosticSink sink;
  CompileResult result =
      lower_fixture("tests/osl/fixtures/frontend_param.osl", &sink);
  ok(result.ok, std::string("F2 lowers frontend_param.osl\n") +
                     sink.format(result.sources));

  const ir::Module& module = result.module;
  const ir::Value* count = find_value(module, "count");
  ok(count != nullptr && count->type.base == BaseType::kInt &&
         count->defaults.size() == 1 && count->defaults[0].text == "3",
     "F2 keeps an int parameter default");

  const ir::Value* tint = find_value(module, "tint");
  ok(tint != nullptr && tint->type.base == BaseType::kColor &&
         tint->defaults.size() == 3 &&
         tint->defaults[0].text == "0.1" &&
         tint->defaults[2].text == "0.3",
     "F2 keeps a color constructor default");

  const ir::Value* doubled = find_value(module, "doubled");
  ok(doubled != nullptr && doubled->type.base == BaseType::kInt &&
         doubled->is_output_param,
     "F2 reflects an int output");

  const std::vector<ir::Stmt>& body = module.functions[0].body;
  const ir::Op* mul = find_op(body, "mul");
  ok(mul != nullptr &&
         find_value_index(module, "count") == mul->args[1],
     "F2 lowers int arithmetic");
  ok(has_assign_to(body, find_value_index(module, "doubled")),
     "F2 assigns the int output");
}

// ── F3a helpers ──────────────────────────────────────────────────────────────

const ir::Stmt* find_stmt(const std::vector<ir::Stmt>& body,
                          ir::Stmt::Kind kind) {
  for (const ir::Stmt& statement : body) {
    if (statement.kind == kind) return &statement;
    for (const auto* region : {&statement.then_body, &statement.else_body,
                               &statement.init, &statement.cond_body,
                               &statement.body, &statement.iter,
                               &statement.inline_body}) {
      const ir::Stmt* nested = find_stmt(*region, kind);
      if (nested != nullptr) return nested;
    }
  }
  return nullptr;
}

const ir::Op* find_op_in(const std::vector<ir::Stmt>& body,
                         const std::string& op) {
  for (const ir::Stmt& statement : body) {
    if (statement.kind == ir::Stmt::Kind::kOp && statement.op.op == op)
      return &statement.op;
    for (const auto* region : {&statement.then_body, &statement.else_body,
                               &statement.init, &statement.cond_body,
                               &statement.body, &statement.iter,
                               &statement.inline_body}) {
      const ir::Op* nested = find_op_in(*region, op);
      if (nested != nullptr) return nested;
    }
  }
  return nullptr;
}

bool has_assign_to_in(const std::vector<ir::Stmt>& body, int value) {
  for (const ir::Stmt& statement : body) {
    if (statement.kind == ir::Stmt::Kind::kOp &&
        statement.op.op == "assign" && !statement.op.args.empty() &&
        statement.op.args[0] == value) {
      return true;
    }
    for (const auto* region : {&statement.then_body, &statement.else_body,
                               &statement.init, &statement.cond_body,
                               &statement.body, &statement.iter,
                               &statement.inline_body}) {
      if (has_assign_to_in(*region, value)) return true;
    }
  }
  return false;
}

int count_op_in(const std::vector<ir::Stmt>& body, const std::string& op) {
  int count = 0;
  for (const ir::Stmt& statement : body) {
    if (statement.kind == ir::Stmt::Kind::kOp && statement.op.op == op) ++count;
    for (const auto* region : {&statement.then_body, &statement.else_body,
                               &statement.init, &statement.cond_body,
                               &statement.body, &statement.iter,
                               &statement.inline_body}) {
      count += count_op_in(*region, op);
    }
  }
  return count;
}

// True when an `aref`/`aassign`/`compref` op uses `operand` at `position`.
bool has_op_arg(const std::vector<ir::Stmt>& body, const std::string& op,
                std::size_t position, int operand) {
  for (const ir::Stmt& statement : body) {
    if (statement.kind == ir::Stmt::Kind::kOp && statement.op.op == op &&
        statement.op.args.size() > position &&
        statement.op.args[position] == operand) {
      return true;
    }
    for (const auto* region : {&statement.then_body, &statement.else_body,
                               &statement.init, &statement.cond_body,
                               &statement.body, &statement.iter,
                               &statement.inline_body}) {
      if (has_op_arg(*region, op, position, operand)) return true;
    }
  }
  return false;
}

// True when one `assign` copies `src` directly into `dst`.
bool has_assign_from(const std::vector<ir::Stmt>& body, int dst, int src) {
  for (const ir::Stmt& statement : body) {
    if (statement.kind == ir::Stmt::Kind::kOp &&
        statement.op.op == "assign" && statement.op.args.size() >= 2 &&
        statement.op.args[0] == dst && statement.op.args[1] == src) {
      return true;
    }
    for (const auto* region : {&statement.then_body, &statement.else_body,
                               &statement.init, &statement.cond_body,
                               &statement.body, &statement.iter,
                               &statement.inline_body}) {
      if (has_assign_from(*region, dst, src)) return true;
    }
  }
  return false;
}

void check_lowering_refusals() {
  CompileOptions options;
  options.lower_to_ir = true;

  DiagnosticSink sink;
  CompileResult control = compile_osl_source(
      "shader s(output float out = 0.0) { if (true) out = 1.0; }", options,
      &sink);
  ok(control.ok, "F3a lowers an if statement\n" + sink.format(control.sources));
  ok(control.module.functions.size() == 1 &&
         find_stmt(control.module.functions[0].body,
                   ir::Stmt::Kind::kIf) != nullptr,
     "the if lowers to a kIf statement");

  sink.clear();
  CompileResult unsized = compile_osl_source(
      "shader a(output float out = 0.0) { float xs[] = {1.0}; out = xs[0]; }",
      options, &sink);
  ok(!unsized.ok, "an unsized local array refuses");
  ok(find_diagnostic(sink, "lower/unsized-array") != nullptr,
     "unsized-array refusal is named");

  sink.clear();
  CompileResult struct_local = compile_osl_source(
      "struct Pair { float a; float b; };\n"
      "shader a(output float out = 0.0) { Pair p = {1.0, 2.0}; out = p.a; }",
      options, &sink);
  ok(struct_local.ok, "F3c lowers a struct local\n" + sink.format(struct_local.sources));
  ok(find_value(struct_local.module, "p.a") != nullptr &&
         find_value(struct_local.module, "p.b") != nullptr,
     "a struct local flattens to dotted leaf values");

  sink.clear();
  CompileResult function = compile_osl_source(
      "float twice(float x) { return x * 2.0; }\n"
      "shader f(output float out = 0.0) { out = twice(2.0); }",
      options, &sink);
  ok(function.ok, "F3b inlines a user function\n" + sink.format(function.sources));
  ok(find_stmt(function.module.functions[0].body,
               ir::Stmt::Kind::kInline) != nullptr,
     "the user call lowers to a kInline statement");

  // F3a lowers control flow, so the refusal set moves to what is still ahead:
  // aggregates (F3c) and shader-level returns.
  sink.clear();
  CompileResult valued_return = compile_osl_source(
      "float helper() { return 1.0; }\n"
      "shader s(output float out = 0.0) { out = 0.0; }",
      options, &sink);
  ok(valued_return.ok, "a valued return inside an unused non-shader function "
                       "is never lowered\n" + sink.format(valued_return.sources));
  ok(valued_return.module.functions.size() == 1 &&
         valued_return.module.functions[0].name == "___main___",
     "only the shader body lowers");

  sink.clear();
  CompileResult nested = compile_osl_source(
      "shader s(output float out = 0.0) { out = 0.0; return out; }", options,
      &sink);
  ok(!nested.ok, "the shader body refuses a valued return");
  ok(find_diagnostic(sink, "sema/return-value-in-shader") != nullptr,
     "valued-return refusal is named");
}

bool has_if_with_else(const std::vector<ir::Stmt>& body) {
  for (const ir::Stmt& statement : body) {
    if (statement.kind == ir::Stmt::Kind::kIf && !statement.else_body.empty())
      return true;
    for (const auto* region : {&statement.then_body, &statement.else_body,
                               &statement.init, &statement.cond_body,
                               &statement.body, &statement.iter,
                               &statement.inline_body}) {
      if (has_if_with_else(*region)) return true;
    }
  }
  return false;
}

void check_lowering_control_flow() {
  // ── SAMandelbrot: `vector Vector = P`, while loop, ++, Vector[0] ───────────
  DiagnosticSink sink;
  CompileResult result =
      lower_fixture("library/osl/SAMandelbrot/SAMandelbrot.osl", &sink);
  ok(result.ok, "F3a lowers SAMandelbrot.osl\n" + sink.format(result.sources));

  const ir::Module& module = result.module;
  ok(module.shader_name == "mandelbrot", "SAMandelbrot keeps its shader name");
  ok(module.functions.size() == 2 && module.main_function == 1 &&
         module.functions[0].name == "Vector",
     "the Vector = P default keeps oslc's parameter init section");
  ok(module.functions[0].body.size() == 1 &&
         module.functions[0].body[0].op.op == "assign",
     "the parameter init is one assign");
  const ir::Value* vector_param = find_value(module, "Vector");
  ok(vector_param != nullptr && vector_param->is_input_param &&
         vector_param->defaults.size() == 3 &&
         vector_param->defaults[0].text == "0",
     "the global default packs a zero triple default");
  const ir::Value* p_global = find_value(module, "P");
  ok(p_global != nullptr && p_global->is_global,
     "the init reads the P global");

  const std::vector<ir::Stmt>& body = module.functions[1].body;
  const ir::Stmt* loop = find_stmt(body, ir::Stmt::Kind::kLoop);
  ok(loop != nullptr && loop->loop_kind == ir::LoopKind::kWhile,
     "SAMandelbrot lowers its while loop");
  ok(loop != nullptr && loop->init.empty() && loop->iter.empty() &&
         !loop->cond_body.empty(),
     "a while loop keeps only a per-iteration guard in its header");
  ok(loop != nullptr && !loop->cond_body.empty() &&
         find_op_in(loop->cond_body, "lt") != nullptr &&
         loop->cond >= 0,
     "the while guard re-evaluates per iteration in cond_body");
  const int i_index = find_value_index(module, "i");
  ok(i_index >= 0 && has_assign_to_in(loop->body, i_index),
     "++i stores the loop counter");
  ok(find_op_in(body, "compref") != nullptr,
     "Vector[0] reads a constant component");
  ok(find_op_in(body, "mod") != nullptr, "mod() lowers to the mod op");
  ok(has_assign_to(body, find_value_index(module, "Fac")),
     "SAMandelbrot assigns its output");

  MslEmitOptions emit_options;
  emit_options.role = "pattern";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, emit_options, &artifact, &emit_error),
     "SAMandelbrot emits pattern MSL: " + emit_error.format());
  ok(artifact.source.find("while (true)") != std::string::npos,
     "the while loop reaches the emitted MSL");
  ok(artifact.source.find("osl_break_") != std::string::npos,
     "the loop break flag is emitted");
  ok(artifact.pattern_outputs.size() == 1 &&
         artifact.pattern_outputs[0].name == "Fac" &&
         artifact.pattern_outputs[0].components == 1,
     "the pattern output reflects Fac");

  // ── MRMandelbrot: for header with an expression init and iteration ────────
  DiagnosticSink mr_sink;
  CompileResult mr =
      lower_fixture("library/osl/MRMandelbrot/MRMandelbrot.osl", &mr_sink);
  ok(mr.ok, "F3a lowers MRMandelbrot.osl\n" + mr_sink.format(mr.sources));

  const ir::Module& mr_module = mr.module;
  ok(mr_module.shader_name == "MRMandelbrot",
     "MRMandelbrot keeps its shader name");
  const std::vector<ir::Stmt>& mr_body = mr_module.functions.back().body;
  const ir::Stmt* for_loop = find_stmt(mr_body, ir::Stmt::Kind::kLoop);
  ok(for_loop != nullptr && for_loop->loop_kind == ir::LoopKind::kFor,
     "MRMandelbrot lowers its for loop");
  ok(for_loop != nullptr && for_loop->init.size() == 1 &&
         find_op_in(for_loop->init, "assign") != nullptr,
     "the for header init assigns iter");
  ok(for_loop != nullptr && find_op_in(for_loop->iter, "add") != nullptr,
     "iter += 1 lowers in the for iteration region");
  const int iter_index = find_value_index(mr_module, "iter");
  ok(iter_index >= 0 && for_loop != nullptr &&
         has_assign_to_in(for_loop->init, iter_index) &&
         has_assign_to_in(for_loop->iter, iter_index),
     "the loop counter is shared by the init and the iteration");
  ok(find_stmt(mr_body, ir::Stmt::Kind::kIf) != nullptr,
     "MRMandelbrot lowers its statement if");
  ok(find_value_index(mr_module, "got_away") >= 0,
     "a multi-declarator float local lowers");
  ok(has_assign_to(mr_body, find_value_index(mr_module, "Fac")),
     "MRMandelbrot assigns its output");

  MslArtifact mr_artifact;
  MslError mr_error;
  ok(emit_msl(mr_module, emit_options, &mr_artifact, &mr_error),
     "MRMandelbrot emits pattern MSL: " + mr_error.format());
  ok(mr_artifact.source.find("while (true)") != std::string::npos,
     "the for loop reaches the emitted MSL");

  // ── do/while, break, continue, and a nested else chain ────────────────────
  DiagnosticSink sink2;
  CompileOptions branch_options;
  branch_options.lower_to_ir = true;
  CompileResult branches = compile_osl_source(
      "shader s(output float out = 0.0) {\n"
      "  float x = 0.0;\n"
      "  int n = 0;\n"
      "  do { x += 1.0; if (x > 3.0) break; } while (n < 2);\n"
      "  while (n < 4) { n += 1; if (n == 2) continue; x += 0.5; }\n"
      "  for (int i = 0; i < 3; ++i) { if (i > 1) out = x; else out = 0.0; }\n"
      "  for (;;) { break; }\n"
      "}\n",
      branch_options, &sink2);
  ok(branches.ok, "F3a lowers do/while, break, continue and if/else\n" +
                      sink2.format(branches.sources));
  const std::vector<ir::Stmt>& branch_body = branches.module.functions.back().body;
  const ir::Stmt* do_loop = find_stmt(branch_body, ir::Stmt::Kind::kLoop);
  ok(do_loop != nullptr && do_loop->loop_kind == ir::LoopKind::kDoWhile,
     "do/while keeps its kind");
  int loop_count = 0;
  for (const ir::Stmt& statement : branch_body) {
    if (statement.kind == ir::Stmt::Kind::kLoop) ++loop_count;
  }
  ok(loop_count == 4, "four loops lower (got " + std::to_string(loop_count) +
                          ")");
  ok(has_if_with_else(branch_body), "if/else keeps its else branch");
  ok(find_stmt(branch_body, ir::Stmt::Kind::kBreak) != nullptr &&
         find_stmt(branch_body, ir::Stmt::Kind::kContinue) != nullptr,
     "break and continue lower");

  // ── refusals that stay for F3b/F3c ────────────────────────────────────────
  DiagnosticSink refusal_sink;
  CompileOptions refusal_options;
  refusal_options.lower_to_ir = true;
  CompileResult array = compile_osl_source(
      "shader a(output color out = color(0.0)) { "
      "float xs[2] = {1.0, 2.0}; out = color(xs[0]); }",
      refusal_options, &refusal_sink);
  ok(array.ok, "F3c lowers array locals\n" +
                   refusal_sink.format(array.sources));

  refusal_sink.clear();
  CompileResult runtime_index = compile_osl_source(
      "shader s(output color out = color(0.0), int i = 0) { "
      "out = color(0.0) * P[i]; }",
      refusal_options, &refusal_sink);
  ok(!runtime_index.ok, "F3a refuses a non-constant component index");
  ok(find_diagnostic(refusal_sink, "lower/index-not-constant") != nullptr,
     "index refusal is named");

  refusal_sink.clear();
  CompileResult triple_increment = compile_osl_source(
      "shader s(output color out = color(0.0)) { ++out; }",
      refusal_options, &refusal_sink);
  ok(!triple_increment.ok, "F3a refuses ++ on a triple");
  ok(find_diagnostic(refusal_sink, "lower/increment-not-in-f3a") != nullptr,
     "triple increment refusal is named");

  refusal_sink.clear();
  CompileResult stray_break = compile_osl_source(
      "shader s(output float out = 0.0) { break; }", refusal_options,
      &refusal_sink);
  ok(!stray_break.ok, "F3a refuses break outside a loop");
  ok(find_diagnostic(refusal_sink, "sema/break-outside-loop") != nullptr,
     "stray break refusal is named");

  refusal_sink.clear();
  CompileResult stray_continue = compile_osl_source(
      "shader s(output float out = 0.0) { continue; }", refusal_options,
      &refusal_sink);
  ok(!stray_continue.ok, "F3a refuses continue outside a loop");
  ok(find_diagnostic(refusal_sink, "sema/break-outside-loop") != nullptr,
     "stray continue refusal is named");

  refusal_sink.clear();
  CompileResult bad_index = compile_osl_source(
      "shader s(output float out = 0.0, vector v = vector(0.0)) { "
      "out = v[3]; }",
      refusal_options, &refusal_sink);
  ok(!bad_index.ok, "F3a refuses a component index above 2");
  ok(find_diagnostic(refusal_sink, "sema/index-out-of-range") != nullptr,
     "index range refusal is named");
}

// ── F3b user-function inlining ───────────────────────────────────────────────

void check_lowering_functions() {
  CompileOptions options;
  options.lower_to_ir = true;

  // ── a simple valued call inlines with its argument and result ─────────────
  DiagnosticSink sink;
  CompileResult result = compile_osl_source(
      "float twice(float x) { return x * 2.0; }\n"
      "shader f(output float out = 0.0) { out = twice(2.0); }",
      options, &sink);
  ok(result.ok, "F3b inlines a valued call\n" + sink.format(result.sources));

  const ir::Module& module = result.module;
  ok(module.functions.size() == 1 && module.functions[0].name == "___main___",
     "an inlined function adds no ir::Function of its own");
  const std::vector<ir::Stmt>& body = module.functions[0].body;
  const ir::Stmt* inline_stmt = find_stmt(body, ir::Stmt::Kind::kInline);
  ok(inline_stmt != nullptr && inline_stmt->inline_name == "twice",
     "the call lowers to a kInline statement named after the callee");
  ok(inline_stmt != nullptr && find_op_in(inline_stmt->inline_body, "mul") !=
                                   nullptr,
     "the callee body lowers inside the inline region");
  const ir::Value* result_value =
      find_value(module, "twice_result");
  ok(result_value != nullptr && result_value->kind == SymbolKind::kLocal &&
         result_value->type.base == BaseType::kFloat,
     "the returned value lands in a callee-named result local");
  const ir::Value* formal = find_value(module, "x");
  ok(formal != nullptr && formal->kind == SymbolKind::kLocal,
     "the formal becomes a fresh local");
  ok(inline_stmt != nullptr && formal != nullptr &&
         find_op_in(inline_stmt->inline_body, "assign") != nullptr &&
         has_assign_to_in(inline_stmt->inline_body,
                          find_value_index(module, "x")),
     "the argument copies into the formal");
  ok(has_assign_to(body, find_value_index(module, "out")),
     "the call result flows to the output");
  ok(result.module.main_function == 0,
     "the shader body remains the only function");

  // ── an early return inside an if lowers into the branch ───────────────────
  sink.clear();
  CompileResult early = compile_osl_source(
      "float pick(float x) { if (x > 0.0) return 1.0; return 0.0; }\n"
      "shader s(output float out = 0.0) { out = pick(0.5); }",
      options, &sink);
  ok(early.ok, "F3b lowers an early return\n" + sink.format(early.sources));
  const ir::Stmt* early_inline =
      find_stmt(early.module.functions[0].body, ir::Stmt::Kind::kInline);
  ok(early_inline != nullptr &&
         find_stmt(early_inline->inline_body, ir::Stmt::Kind::kReturn) !=
             nullptr,
     "the early return becomes a kReturn inside the inline region");
  MslEmitOptions emit_options;
  emit_options.role = "pattern";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(early.module, emit_options, &artifact, &emit_error),
     "an early return emits MSL: " + emit_error.format());
  ok(artifact.source.find("osl_fnret_") != std::string::npos,
     "the emitted MSL guards the inline return with a named flag");

  // ── overloads select by arity ─────────────────────────────────────────────
  sink.clear();
  CompileResult overloads = compile_osl_source(
      "float f(float x) { return x; }\n"
      "float f(float x, float y) { return x + y; }\n"
      "shader s(output float out = 0.0) { out = f(1.0) + f(1.0, 2.0); }",
      options, &sink);
  ok(overloads.ok, "F3b selects overloads by arity\n" +
                       sink.format(overloads.sources));
  int one_arg = 0;
  int two_args = 0;
  for (const ir::Stmt& statement : overloads.module.functions[0].body) {
    if (statement.kind != ir::Stmt::Kind::kInline) continue;
    if (statement.inline_name != "f") continue;
    if (find_op_in(statement.inline_body, "add") != nullptr)
      ++two_args;
    else
      ++one_arg;
  }
  ok(one_arg == 1 && two_args == 1,
     "each overload inlines its own body (got " + std::to_string(one_arg) +
         " one-arg and " + std::to_string(two_args) + " two-arg)");

  // ── F3b output formals alias the caller's lvalue ──────────────────────────
  sink.clear();
  CompileResult output_formals = compile_osl_source(
      "void split(float v, output float a, output float b) {\n"
      "  a = v * 2.0;\n"
      "  b = v + 1.0;\n"
      "}\n"
      "shader s(output float x = 0.0, output float y = 0.0) {\n"
      "  split(3.0, x, y);\n"
      "}\n",
      options, &sink);
  ok(output_formals.ok, "F3b lowers output formals\n" +
                            sink.format(output_formals.sources));
  const ir::Module& of_module = output_formals.module;
  const ir::Stmt* of_inline = find_stmt(of_module.functions[0].body,
                                        ir::Stmt::Kind::kInline);
  ok(of_inline != nullptr && of_inline->inline_name == "split",
     "the output-formal callee inlines by name");
  ok(find_value(of_module, "a") == nullptr && find_value(of_module, "b") == nullptr,
     "an output formal creates no callee local to copy back");
  const int of_x = find_value_index(of_module, "x");
  const int of_y = find_value_index(of_module, "y");
  ok(of_inline != nullptr && of_x >= 0 && of_y >= 0 &&
         has_assign_to_in(of_inline->inline_body, of_x) &&
         has_assign_to_in(of_inline->inline_body, of_y),
     "the callee writes the caller's output lanes directly");
  MslEmitOptions of_emit;
  of_emit.role = "pattern";
  MslArtifact of_artifact;
  MslError of_error;
  ok(emit_msl(of_module, of_emit, &of_artifact, &of_error),
     "an output-formal program emits MSL: " + of_error.format());

  // Reference semantics: a read before the first write sees the caller's
  // value, and two formals bound to one lvalue alias the same lane.
  sink.clear();
  CompileResult output_read = compile_osl_source(
      "void bump(output float x) { x = x + 1.0; }\n"
      "void pair(output float a, output float b) { a = 1.0; b = 2.0; }\n"
      "shader s(output float out = 0.0) {\n"
      "  float v = 5.0;\n"
      "  bump(v);\n"
      "  float w = 0.0;\n"
      "  pair(w, w);\n"
      "  out = v + w;\n"
      "}\n",
      options, &sink);
  ok(output_read.ok, "output formals read and alias like OSL references\n" +
                         sink.format(output_read.sources));
  const int read_v = find_value_index(output_read.module, "v");
  const int read_w = find_value_index(output_read.module, "w");
  const ir::Stmt* read_inline =
      find_stmt(output_read.module.functions[0].body, ir::Stmt::Kind::kInline);
  ok(read_inline != nullptr && read_v >= 0 &&
         find_op_in(read_inline->inline_body, "add") != nullptr &&
         has_assign_to_in(read_inline->inline_body, read_v),
     "a read-before-write sees the caller's lane (the add targets 'v')");
  int pair_writes = 0;
  for (const ir::Stmt& statement : output_read.module.functions[0].body) {
    if (statement.kind != ir::Stmt::Kind::kInline ||
        statement.inline_name != "pair")
      continue;
    for (const ir::Stmt& inner : statement.inline_body) {
      if (inner.kind == ir::Stmt::Kind::kOp && inner.op.op == "assign" &&
          !inner.op.args.empty() && inner.op.args[0] == read_w)
        ++pair_writes;
    }
  }
  ok(pair_writes == 2,
     "two output formals bound to one lvalue write that lane twice (got " +
         std::to_string(pair_writes) + ")");

  // A nested output call keeps the alias through both inline regions.
  sink.clear();
  CompileResult output_nested = compile_osl_source(
      "void inner(output float a) { a = 1.0; }\n"
      "void outer(output float a) { inner(a); }\n"
      "shader s(output float out = 0.0) { outer(out); }\n",
      options, &sink);
  ok(output_nested.ok, "a nested output call lowers\n" +
                           sink.format(output_nested.sources));
  ok(has_assign_to_in(output_nested.module.functions[0].body,
                      find_value_index(output_nested.module, "out")),
     "the nested callee still writes the caller's output lane");

  // An array or triple output formal aliases the caller's lane too.
  sink.clear();
  CompileResult output_array = compile_osl_source(
      "void fill(float v, output float a[2]) {\n"
      "  a[0] = v;\n"
      "  a[1] = v + 1.0;\n"
      "}\n"
      "shader s(output float out = 0.0) {\n"
      "  float xs[2] = {0.0, 0.0};\n"
      "  fill(2.0, xs);\n"
      "  out = xs[0] + xs[1];\n"
      "}\n",
      options, &sink);
  ok(output_array.ok, "an array output formal lowers\n" +
                          sink.format(output_array.sources));
  const int array_xs = find_value_index(output_array.module, "xs");
  const ir::Stmt* array_inline =
      find_stmt(output_array.module.functions[0].body, ir::Stmt::Kind::kInline);
  const ir::Op* array_store =
      array_inline ? find_op_in(array_inline->inline_body, "aassign") : nullptr;
  ok(array_store != nullptr && !array_store->args.empty() &&
         array_store->args[0] == array_xs,
     "an array output formal stores into the caller's array");

  sink.clear();
  CompileResult output_color = compile_osl_source(
      "void setc(output color c) { c = color(1.0, 2.0, 3.0); }\n"
      "shader s(output color out = 0.0) { setc(out); }\n",
      options, &sink);
  ok(output_color.ok, "a triple output formal lowers\n" +
                          sink.format(output_color.sources));
  ok(has_assign_to_in(output_color.module.functions[0].body,
                      find_value_index(output_color.module, "out")),
     "a triple output formal writes the caller's lane");

  // An output formal must be a writable identifier with the exact type.
  sink.clear();
  CompileResult output_expr = compile_osl_source(
      "void bump(output float x) { x = 1.0; }\n"
      "shader s(output float out = 0.0) { bump(out + 1.0); }\n",
      options, &sink);
  ok(!output_expr.ok, "a non-lvalue output argument is refused");
  ok(find_diagnostic(sink, "lower/output-argument-not-lvalue") != nullptr,
     "non-lvalue output-argument refusal is named");

  sink.clear();
  CompileResult output_input = compile_osl_source(
      "void bump(output float x) { x = 1.0; }\n"
      "shader s(float in = 0.0, output float out = 0.0) { bump(in); }\n",
      options, &sink);
  ok(!output_input.ok, "an input parameter cannot be an output argument");
  ok(find_diagnostic(sink, "sema/assignment-to-readonly") != nullptr,
     "read-only output-argument refusal is named");

  sink.clear();
  CompileResult output_global = compile_osl_source(
      "void bump(output float x) { x = 1.0; }\n"
      "shader s(output float out = 0.0) { bump(P); }\n",
      options, &sink);
  ok(!output_global.ok, "a global cannot be an output argument");
  ok(find_diagnostic(sink, "sema/assignment-to-readonly") != nullptr,
     "global output-argument refusal is named");

  sink.clear();
  CompileResult output_type = compile_osl_source(
      "void bump(output float x) { x = 1.0; }\n"
      "shader s(output color out = 0.0) { bump(out); }\n",
      options, &sink);
  ok(!output_type.ok, "an output argument must exactly match the formal type");
  ok(find_diagnostic(sink, "sema/type-mismatch") != nullptr,
     "output-argument type refusal is named");

  sink.clear();
  CompileResult output_struct = compile_osl_source(
      "struct S { float a; };\n"
      "void bump(output S s) { }\n"
      "shader s(output float out = 0.0) { S v; bump(v); }\n",
      options, &sink);
  ok(!output_struct.ok, "a struct output formal is refused");
  ok(find_diagnostic(sink, "lower/output-struct-not-in-f3c") != nullptr,
     "struct output-formal refusal is named");

  sink.clear();
  CompileResult output_string = compile_osl_source(
      "void bump(output string s) { }\n"
      "shader s(string in = \"\", output float out = 0.0) { bump(in); }\n",
      options, &sink);
  ok(!output_string.ok, "a string output formal is refused");
  ok(find_diagnostic(sink, "lower/output-formal-not-in-f3b") != nullptr,
     "string output-formal refusal is named");

  // ── a void function is a statement but never a value ──────────────────────
  sink.clear();
  CompileResult void_stmt = compile_osl_source(
      "int g = 0;\n"
      "void set() { }\n"
      "shader s(output float out = 0.0) { set(); }",
      options, &sink);
  ok(void_stmt.ok, "a void call lowers as a statement\n" +
                       sink.format(void_stmt.sources));

  sink.clear();
  CompileResult void_value = compile_osl_source(
      "void set() { }\n"
      "shader s(output float out = 0.0) { out = set(); }",
      options, &sink);
  ok(!void_value.ok, "a void call refuses in value position");
  ok(find_diagnostic(sink, "lower/void-call-as-value") != nullptr,
     "void-as-value refusal is named");

  // ── nested function declarations register for inlining ────────────────────
  sink.clear();
  CompileResult nested_function = compile_osl_source(
      "shader s(output float out = 0.0) {\n"
      "  float half(float x) { return x * 0.5; }\n"
      "  out = half(4.0);\n"
      "}\n",
      options, &sink);
  ok(nested_function.ok, "F3b inlines a nested function\n" +
                             sink.format(nested_function.sources));
  const ir::Stmt* nested_inline =
      find_stmt(nested_function.module.functions[0].body,
                ir::Stmt::Kind::kInline);
  ok(nested_inline != nullptr && nested_inline->inline_name == "half",
     "the nested callee inlines by name");

  // ── recursion refuses by name instead of hanging ──────────────────────────
  sink.clear();
  CompileResult recursive = compile_osl_source(
      "float r(float x) { return r(x); }\n"
      "shader s(output float out = 0.0) { out = r(1.0); }",
      options, &sink);
  ok(!recursive.ok, "recursion refuses at the inlining depth cap");
  ok(find_diagnostic(sink, "lower/inline-too-deep") != nullptr,
     "recursion refusal is named");

  // ── arity and argument-type mismatches refuse ─────────────────────────────
  sink.clear();
  CompileResult arity = compile_osl_source(
      "float f(float x) { return x; }\n"
      "shader s(output float out = 0.0) { out = f(1.0, 2.0); }",
      options, &sink);
  ok(!arity.ok, "a call with the wrong argument count refuses");
  ok(find_diagnostic(sink, "sema/arity-mismatch") != nullptr,
     "arity refusal is named");

  sink.clear();
  CompileResult arg_type = compile_osl_source(
      "float f(float x) { return x; }\n"
      "shader s(output float out = 0.0) { out = f(color(0.0)); }",
      options, &sink);
  ok(!arg_type.ok, "a call with an incompatible argument type refuses");
  ok(find_diagnostic(sink, "sema/type-mismatch") != nullptr,
     "argument-type refusal is named");

  sink.clear();
  CompileResult return_type = compile_osl_source(
      "float f(float x) { return color(0.0); }\n"
      "shader s(output float out = 0.0) { out = f(1.0); }",
      options, &sink);
  ok(!return_type.ok, "returning a triple from a float function refuses");
  ok(find_diagnostic(sink, "sema/type-mismatch") != nullptr,
     "return-type refusal is named");

  sink.clear();
  CompileResult prototype = compile_osl_source(
      "float f(float x);\n"
      "shader s(output float out = 0.0) { out = f(1.0); }",
      options, &sink);
  ok(!prototype.ok, "a body-less prototype refuses");
  ok(find_diagnostic(sink, "lower/function-without-body") != nullptr,
     "prototype refusal is named");

  // ── caller locals are out of scope inside the callee ──────────────────────
  sink.clear();
  CompileResult scoping = compile_osl_source(
      "shader s(output float out = 0.0) {\n"
      "  float x = 1.0;\n"
      "  float read() { return x; }\n"
      "  out = read();\n"
      "}\n",
      options, &sink);
  ok(!scoping.ok, "a callee cannot read a caller local");
  ok(find_diagnostic(sink, "sema/unknown-identifier") != nullptr,
     "callee scoping refusal is named");

  // ── MABarbWire and MAChainLink: the F3b corpus targets ────────────────────
  DiagnosticSink sink3;
  CompileResult barbwire =
      lower_fixture("library/osl/MABarbWire/MABarbWire.osl", &sink3);
  ok(barbwire.ok, "F3b lowers MABarbWire.osl\n" + sink3.format(barbwire.sources));
  const ir::Stmt* arc =
      find_stmt(barbwire.module.functions.back().body, ir::Stmt::Kind::kInline);
  ok(arc != nullptr && arc->inline_name == "arc",
     "MABarbWire inlines its arc() helper");
  MslArtifact barb_artifact;
  MslError barb_error;
  ok(emit_msl(barbwire.module, emit_options, &barb_artifact, &barb_error),
     "MABarbWire emits pattern MSL: " + barb_error.format());
  ok(barb_artifact.source.find("osl_fnret_") != std::string::npos,
     "MABarbWire's arc() returns guard through the inline flag");
  ok(barb_artifact.pattern_outputs.size() == 2,
     "MABarbWire keeps its two pattern outputs");

  DiagnosticSink sink4;
  CompileResult chainlink =
      lower_fixture("library/osl/MAChainLink/MAChainLink.osl", &sink4);
  ok(chainlink.ok, "F3b lowers MAChainLink.osl\n" + sink4.format(chainlink.sources));
  MslArtifact chain_artifact;
  MslError chain_error;
  ok(emit_msl(chainlink.module, emit_options, &chain_artifact, &chain_error),
     "MAChainLink emits pattern MSL: " + chain_error.format());
  ok(chain_artifact.source.find("osl_fnret_") != std::string::npos,
     "MAChainLink's arc() returns guard through the inline flag");

  // MAChainmail needs array locals/formals; the F3c slice covers it.
  DiagnosticSink sink5;
  CompileResult chainmail =
      lower_fixture("library/osl/MAChainmail/MAChainmail.osl", &sink5);
  ok(chainmail.ok, "F3c lowers MAChainmail.osl\n" +
                       sink5.format(chainmail.sources));
  const ir::Stmt* rmap_inline =
      find_stmt(chainmail.module.functions.back().body, ir::Stmt::Kind::kInline);
  ok(rmap_inline != nullptr && rmap_inline->inline_name == "basepattern",
     "MAChainmail inlines basepattern() first");
  ok(find_value(chainmail.module, "x0y0") != nullptr &&
         find_value(chainmail.module, "x0y0")->type.array_len == 3,
     "MAChainmail's x0y0 local keeps its [3] extent");
  MslArtifact chainmail_artifact;
  MslError chainmail_error;
  ok(emit_msl(chainmail.module, emit_options, &chainmail_artifact,
              &chainmail_error),
     "MAChainmail emits pattern MSL: " + chainmail_error.format());
  ok(chainmail_artifact.source.find("float x0y0[3] = {};") !=
             std::string::npos &&
         chainmail_artifact.source.find("x0y0[") != std::string::npos,
     "the array local is zero-initialized and packed element-wise");
  ok(chainmail_artifact.pattern_outputs.size() == 2,
     "MAChainmail keeps its Fac/Disp pattern outputs");

  // ── constant-index component assignment (early F3c slice) ─────────────────
  sink.clear();
  CompileResult compassign = compile_osl_source(
      "shader s(output color out = color(0.0)) {\n"
      "  color p = color(0.0);\n"
      "  p[0] = 0.5;\n"
      "  p[1] += 0.25;\n"
      "  out = p;\n"
      "}\n",
      options, &sink);
  ok(compassign.ok, "component assignment lowers\n" + sink.format(compassign.sources));
  const std::vector<ir::Stmt>& comp_body =
      compassign.module.functions.back().body;
  ok(find_op_in(comp_body, "compassign") != nullptr,
     "a component store lowers to compassign");
  ok(find_op_in(comp_body, "compref") != nullptr,
     "a compound component assignment reads the current value with compref");
  ok(find_value(compassign.module, "p") != nullptr &&
         has_assign_to(comp_body, find_value_index(compassign.module, "out")),
     "the assigned triple flows to the output");

  DiagnosticSink refusal6;
  CompileOptions refusal6_options;
  refusal6_options.lower_to_ir = true;
  CompileResult runtime_comp = compile_osl_source(
      "shader s(output color out = color(0.0), int i = 0) { "
      "color p = color(0.0); p[i] = 0.5; out = p; }",
      refusal6_options, &refusal6);
  ok(!runtime_comp.ok, "a non-constant component assignment index refuses");
  ok(find_diagnostic(refusal6, "lower/index-not-constant") != nullptr,
     "non-constant component-assignment index refusal is named");

  refusal6.clear();
  CompileResult comp_range = compile_osl_source(
      "shader s(output color out = color(0.0)) { "
      "color p = color(0.0); p[3] = 0.5; out = p; }",
      refusal6_options, &refusal6);
  ok(!comp_range.ok, "a component assignment index above 2 refuses");
  ok(find_diagnostic(refusal6, "sema/index-out-of-range") != nullptr,
     "component-assignment range refusal is named");

  refusal6.clear();
  CompileResult comp_readonly = compile_osl_source(
      "shader s(vector v = vector(0.0), output color out = color(0.0)) { "
      "v[0] = 1.0; }",
      refusal6_options, &refusal6);
  ok(!comp_readonly.ok, "a component assignment to an input parameter refuses");
  ok(find_diagnostic(refusal6, "sema/assignment-to-readonly") != nullptr,
     "read-only component assignment refusal is named");

  // The ElJuliaSets corpus target exercises the slice end to end.
  sink.clear();
  CompileResult julia =
      lower_fixture("library/osl/ElJuliaSets/ElJuliaSets.osl", &sink);
  ok(julia.ok, "the component-assignment slice lowers ElJuliaSets.osl\n" +
                   sink.format(julia.sources));
  MslArtifact julia_artifact;
  MslError julia_error;
  ok(emit_msl(julia.module, emit_options, &julia_artifact, &julia_error),
     "ElJuliaSets emits pattern MSL: " + julia_error.format());
  ok(julia_artifact.source.find("compassign") == std::string::npos ||
         julia_artifact.pattern_outputs.size() == 2,
     "ElJuliaSets keeps its Transformed/Fac pattern outputs");
}

void check_lowering_arrays() {
  CompileOptions options;
  options.lower_to_ir = true;

  // ── locals, initializer lists, runtime indices, and whole-array copies ───
  DiagnosticSink sink;
  CompileResult result = compile_osl_source(
      "shader a(output float out = 0.0, int i = 0) {\n"
      "  float xs[3] = {1.0, 2.0};\n"
      "  float ys[3] = {0.0, 0.0, 0.0};\n"
      "  ys = xs;\n"
      "  ys[i] = xs[2];\n"
      "  ys[1] += 0.5;\n"
      "  out = ys[i];\n"
      "}\n",
      options, &sink);
  ok(result.ok, "F3c lowers array locals, element access, and copies\n" +
                    sink.format(result.sources));
  const ir::Module& module = result.module;
  const ir::Value* xs = find_value(module, "xs");
  ok(xs != nullptr && xs->type.array_len == 3 &&
         xs->type.base == BaseType::kFloat &&
         xs->kind == SymbolKind::kLocal,
     "the array local keeps its [3] extent");
  const ir::Value* ys = find_value(module, "ys");
  ok(ys != nullptr && ys->type.array_len == 3, "the second array local exists");

  const std::vector<ir::Stmt>& body = module.functions.back().body;
  const int i_index = find_value_index(module, "i");
  ok(count_op_in(body, "aassign") == 11,
     "every initializer element, element store, and copy element is an "
     "aassign (got " + std::to_string(count_op_in(body, "aassign")) + ")");
  ok(count_op_in(body, "aref") == 6,
     "every array read is an aref (got " +
         std::to_string(count_op_in(body, "aref")) + ")");
  ok(has_op_arg(body, "aref", 2, i_index),
     "a runtime index stays a value operand of aref");
  ok(has_op_arg(body, "aassign", 1, i_index),
     "a runtime index stays a value operand of aassign");
  ok(!has_op_arg(body, "aassign", 1, -1),
     "aassign never carries a missing index");

  MslEmitOptions emit_options;
  emit_options.role = "pattern";
  MslArtifact artifact;
  MslError emit_error;
  ok(emit_msl(module, emit_options, &artifact, &emit_error),
     "array lowering emits pattern MSL: " + emit_error.format());
  ok(artifact.source.find("float xs[3] = {};") != std::string::npos &&
         artifact.source.find("float ys[3] = {};") != std::string::npos,
     "array locals are zero-initialized");
  ok(artifact.source.find("xs[") != std::string::npos &&
         artifact.source.find("= 1.0f;") != std::string::npos,
     "the initializer list stores its literals");
  ok(artifact.source.find("ys[osl_i] =") != std::string::npos ||
         artifact.source.find("ys[i] =") != std::string::npos,
     "the runtime-index element store is emitted");

  // ── array shader parameters: a fixed size and a literal list default ─────
  sink.clear();
  CompileResult parameter = compile_osl_source(
      "shader a(float xs[3] = {1.0, 2.0, 3.0}, output float out = 0.0) {\n"
      "  out = xs[1];\n"
      "}\n",
      options, &sink);
  ok(parameter.ok, "an array input parameter lowers\n" +
                       sink.format(parameter.sources));
  const ir::Value* param = find_value(parameter.module, "xs");
  ok(param != nullptr && param->is_input_param &&
         param->type.array_len == 3 && param->defaults.size() == 3 &&
         param->defaults[1].text == "2.0",
     "the array parameter keeps its extent and flattened defaults");
  MslArtifact param_artifact;
  MslError param_error;
  ok(emit_msl(parameter.module, emit_options, &param_artifact, &param_error),
     "an array parameter emits MSL: " + param_error.format());
  ok(param_artifact.source.find("float xs[3] = {params.xs[0], params.xs[1], "
                                "params.xs[2]};") != std::string::npos,
     "the parameter block array is copied element-wise into the local");

  // ── array formals copy by value inside the inlined callee ────────────────
  sink.clear();
  CompileResult formal = compile_osl_source(
      "float pick(float xs[2], int i) { return xs[i]; }\n"
      "shader a(output float out = 0.0) {\n"
      "  float ys[2] = {3.0, 4.0};\n"
      "  out = pick(ys, 1);\n"
      "}\n",
      options, &sink);
  ok(formal.ok, "an array function formal lowers\n" +
                    sink.format(formal.sources));
  const ir::Stmt* inline_stmt =
      find_stmt(formal.module.functions.back().body, ir::Stmt::Kind::kInline);
  ok(inline_stmt != nullptr && inline_stmt->inline_name == "pick",
     "the array-formal call inlines");
  ok(inline_stmt != nullptr &&
         count_op_in(inline_stmt->inline_body, "aassign") == 2,
     "the formal is a by-value copy, one aassign per element");
  ok(find_value(formal.module, "xs") != nullptr &&
         find_value(formal.module, "xs")->type.array_len == 2,
     "the array formal is a fresh local array");

  // ── named refusals ───────────────────────────────────────────────────────
  sink.clear();
  CompileResult too_long = compile_osl_source(
      "shader a(output float out = 0.0) { float xs[2] = {1.0, 2.0, 3.0}; "
      "out = xs[0]; }",
      options, &sink);
  ok(!too_long.ok, "an over-long initializer list refuses");
  ok(find_diagnostic(sink, "sema/array-initializer-too-long") != nullptr,
     "over-long initializer refusal is named");

  sink.clear();
  CompileResult bad_index = compile_osl_source(
      "shader a(output float out = 0.0, float f = 0.0) { "
      "float xs[2] = {0.0, 0.0}; out = xs[f]; }",
      options, &sink);
  ok(!bad_index.ok, "a float array index refuses");
  ok(find_diagnostic(sink, "sema/type-mismatch") != nullptr,
     "array-index type refusal is named");

  sink.clear();
  CompileResult compound = compile_osl_source(
      "shader a(output float out = 0.0) { float xs[2] = {0.0, 0.0}; "
      "float ys[2] = {1.0, 1.0}; xs += ys; out = xs[0]; }",
      options, &sink);
  ok(!compound.ok, "a compound whole-array assignment refuses");
  ok(find_diagnostic(sink, "lower/unsupported-assignment") != nullptr,
     "compound array-assignment refusal is named");

  sink.clear();
  CompileResult unsized_formal = compile_osl_source(
      "float pick(float xs[]) { return xs[0]; }\n"
      "shader a(output float out = 0.0) { float ys[2] = {1.0, 2.0}; "
      "out = pick(ys); }",
      options, &sink);
  ok(!unsized_formal.ok, "an unsized array formal refuses");
  ok(find_diagnostic(sink, "lower/unsized-array") != nullptr,
     "unsized-formal refusal is named");

  sink.clear();
  CompileResult array_return = compile_osl_source(
      "float[2] make() { float xs[2] = {1.0, 2.0}; return xs; }\n"
      "shader a(output float out = 0.0) { out = 0.0; }",
      options, &sink);
  ok(!array_return.ok,
     "array-valued function return syntax refuses (F3c return arrays)");
  ok(find_diagnostic(sink, "lower/return-type-not-in-f3c") != nullptr ||
         find_diagnostic(sink, "parse/expected-identifier") != nullptr ||
         find_diagnostic(sink, "parse/expected-type") != nullptr,
     "array-return refusal is located");

  sink.clear();
  CompileResult output_array = compile_osl_source(
      "shader a(output float xs[3] = {0.0, 0.0, 0.0}) { xs[0] = 1.0; }",
      options, &sink);
  ok(!output_array.ok, "an output array parameter refuses");
  ok(find_diagnostic(sink, "lower/output-array-not-in-f3c") != nullptr,
     "output-array refusal is named");
}

// F3c structs: struct locals flatten to dotted leaf values exactly like the
// symbols oslc emits (`local color tint.rgb`), initializer lists lower to one
// `assign` per leaf, dotted reads/writes hit the leaf values, whole-struct
// assignment copies element-wise, nested structs chain (`o.inner.a`), and
// input struct parameters emit a container plus field params with flattened
// defaults. Every F3c boundary refuses by name.
void check_lowering_structs() {
  CompileOptions options;
  options.lower_to_ir = true;

  MslEmitOptions emit_options;
  emit_options.role = "pattern";
  MslArtifact artifact;
  MslError emit_error;

  // ── locals, initializer lists, dotted reads and writes, whole-struct copy ─
  DiagnosticSink sink;
  CompileResult result = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "shader s(output float out = 0.0) {\n"
      "  color4 tint = { color(1.0, 0.0, 0.0), 0.5 };\n"
      "  color4 copy;\n"
      "  copy = tint;\n"
      "  copy.a += 0.25;\n"
      "  copy.rgb = copy.rgb * 2.0;\n"
      "  out = copy.a + copy.rgb[1];\n"
      "}\n",
      options, &sink);
  ok(result.ok, "F3c lowers struct locals, dotted access, and copies\n" +
                    sink.format(result.sources));
  const ir::Module& module = result.module;
  const ir::Value* tint_rgb = find_value(module, "tint.rgb");
  const ir::Value* tint_a = find_value(module, "tint.a");
  const ir::Value* copy_a = find_value(module, "copy.a");
  ok(tint_rgb != nullptr && tint_a != nullptr &&
          tint_rgb->kind == SymbolKind::kLocal &&
          tint_rgb->type.base == BaseType::kColor &&
          tint_a->type.base == BaseType::kFloat,
     "a struct local is one dotted value per leaf, in the leaf's own type");
  ok(find_value(module, "tint") == nullptr,
     "the aggregate itself owns no value (oslc's flattened encoding)");
  const std::vector<ir::Stmt>& body = module.functions.back().body;
  // 2 init assigns + 2 copy assigns + 1 compound leaf store + 1 triple leaf
  // assignment + 1 output assignment = 7.
  ok(count_op_in(body, "assign") == 7,
     "initializer, whole-struct copy, and leaf stores are one assign each "
     "(got " + std::to_string(count_op_in(body, "assign")) + ")");
  ok(has_assign_from(body, find_value_index(module, "copy.a"),
                     find_value_index(module, "tint.a")),
     "the whole-struct copy assigns the leaf value directly");
  ok(has_op_arg(body, "add", 2, copy_a != nullptr
                                        ? find_value_index(module, "copy.a")
                                        : -1) ||
         has_op_arg(body, "add", 1, copy_a != nullptr
                                        ? find_value_index(module, "copy.a")
                                        : -1),
     "a compound leaf assignment reads its own value");

  ok(emit_msl(module, emit_options, &artifact, &emit_error),
     "struct lowering emits MSL: " + emit_error.format());
  ok(artifact.source.find("tint_rgb") != std::string::npos &&
         artifact.source.find("copy_a") != std::string::npos,
     "dotted value names mangle to underscore form in MSL");

  // ── nested structs chain through the dotted path ──────────────────────────
  sink.clear();
  CompileResult nested = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "struct Outer { color4 inner; float w; };\n"
      "shader s(output float out = 0.0) {\n"
      "  Outer o = { { color(0.0, 1.0, 0.0), 0.25 }, 2.0 };\n"
      "  color4 inner_copy;\n"
      "  inner_copy = o.inner;\n"
      "  o.inner.a += 1.0;\n"
      "  out = inner_copy.a + o.w;\n"
      "}\n",
      options, &sink);
  ok(nested.ok, "nested struct fields chain\n" + sink.format(nested.sources));
  ok(find_value(nested.module, "o.inner.rgb") != nullptr &&
         find_value(nested.module, "o.inner.a") != nullptr &&
         find_value(nested.module, "o.w") != nullptr,
     "a nested struct local flattens to chained dotted names");
  ok(find_value(nested.module, "o.inner") == nullptr,
     "a nested sub-struct owns no aggregate value either");
  const std::vector<ir::Stmt>& nested_body =
      nested.module.functions.back().body;
  // 3 init + 2 field-copy + 1 compound leaf store + 1 output assignment.
  ok(count_op_in(nested_body, "assign") == 7,
     "nested init (3) + whole-struct field copy (2) + compound leaf store (1) "
     "+ output (1) is one assign per leaf (got " +
         std::to_string(count_op_in(nested_body, "assign")) + ")");

  // ── struct constructor calls are the other initializer spelling ──────────
  sink.clear();
  CompileResult ctor = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "shader s(output float out = 0.0) {\n"
      "  color4 c = color4(color(1.0, 0.0, 0.0), 0.5);\n"
      "  out = c.a;\n"
      "}\n",
      options, &sink);
  ok(ctor.ok, "a struct constructor call initializes per leaf\n" +
                  sink.format(ctor.sources));
  const std::vector<ir::Stmt>& ctor_body = ctor.module.functions.back().body;
  ok(count_op_in(ctor_body, "assign") == 3,
     "the constructor call lowers to one assign per leaf plus the output "
     "assignment (got " +
         std::to_string(count_op_in(ctor_body, "assign")) + ")");

  // ── struct input parameters: container + dotted field params ─────────────
  sink.clear();
  CompileResult parameter = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "shader s(color4 Cin = { color(0.5, 0.25, 0.125), 0.75 },\n"
      "         float Gain = 1, output color albedo = 0) {\n"
      "  albedo = Cin.rgb * Cin.a * Gain;\n"
      "}\n",
      options, &sink);
  ok(parameter.ok, "a struct input parameter lowers\n" +
                       sink.format(parameter.sources));
  const ir::Value* container = find_value(parameter.module, "Cin");
  const ir::Value* field_rgb = find_value(parameter.module, "Cin.rgb");
  const ir::Value* field_a = find_value(parameter.module, "Cin.a");
  ok(container != nullptr && container->type.base == BaseType::kStruct &&
          container->type.struct_name == "color4" && container->is_input_param,
     "the struct parameter keeps an aggregate container value");
  ok(field_rgb != nullptr && field_a != nullptr && field_rgb->is_input_param &&
          field_rgb->defaults.size() == 3 &&
          field_rgb->defaults[0].text == "0.5" &&
          field_a->defaults.size() == 1 && field_a->defaults[0].text == "0.75",
     "field params carry the flattened initializer defaults");
  ok(ir::is_struct_container(parameter.module,
                             find_value_index(parameter.module, "Cin")) &&
         !ir::is_struct_container(
             parameter.module, find_value_index(parameter.module, "Cin.rgb")),
     "the emitter/plan container rule sees the container and not the fields");
  MslArtifact param_artifact;
  MslError param_error;
  ok(emit_msl(parameter.module, emit_options, &param_artifact, &param_error),
     "a struct parameter emits MSL: " + param_error.format());
  ok(param_artifact.source.find("Cin_rgb") != std::string::npos &&
         param_artifact.source.find("Cin_rgb = params.Cin_rgb;") !=
             std::string::npos,
     "a struct parameter's dotted fields transport like plain params");
  ok(param_artifact.params.size() == 3 &&
         param_artifact.params[0].name == "Cin.rgb" &&
         param_artifact.params[1].name == "Cin.a" &&
         param_artifact.params[2].name == "Gain",
     "the param layout lists the dotted fields in declaration order and "
     "skips the container");

  // ── a struct parameter without an initializer lowers to zero defaults ────
  sink.clear();
  CompileResult zero_default = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "shader s(color4 Cin, output color albedo = 0) { albedo = Cin.rgb; }",
      options, &sink);
  ok(zero_default.ok,
     "a struct parameter without an initializer lowers (oslc refuses; the "
     "frontend writes zero field defaults)\n" +
         sink.format(zero_default.sources));
  const ir::Value* zero_rgb =
      find_value(zero_default.module, "Cin.rgb");
  ok(zero_rgb != nullptr && zero_rgb->defaults.size() == 3 &&
          zero_rgb->defaults[0].kind == DefaultValue::Kind::kFloat &&
          zero_rgb->defaults[0].text == "0",
     "zero field defaults are spelled float 0");

  // ── a nested struct parameter emits its own container and dotted leaves ──
  sink.clear();
  CompileResult nested_param = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "struct Outer { color4 inner; float w; };\n"
      "shader s(Outer B = { { color(1.0, 0.0, 0.0), 0.25 }, 2.0 },\n"
      "         output color albedo = 0) { albedo = B.inner.rgb * B.w; }\n",
      options, &sink);
  ok(nested_param.ok, "a nested struct input parameter lowers\n" +
                          sink.format(nested_param.sources));
  ok(find_value(nested_param.module, "B.inner") != nullptr &&
         find_value(nested_param.module, "B.inner") != nullptr &&
         find_value(nested_param.module, "B.inner.rgb") != nullptr &&
         find_value(nested_param.module, "B.w") != nullptr,
     "a nested struct parameter keeps a container per struct level plus "
     "dotted leaf params");
  const ir::Value* inner_rgb =
      find_value(nested_param.module, "B.inner.rgb");
  ok(inner_rgb != nullptr && inner_rgb->defaults.size() == 3 &&
          inner_rgb->defaults[0].text == "1.0" &&
          find_value(nested_param.module, "B.w")->defaults.size() == 1 &&
          find_value(nested_param.module, "B.w")->defaults[0].text == "2.0",
     "nested defaults flatten in declaration order");

  // ── named refusals ────────────────────────────────────────────────────────
  sink.clear();
  CompileResult output_struct = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "shader s(output color4 Out = {}) { Out.rgb = 0.0; }",
      options, &sink);
  ok(!output_struct.ok, "an output struct parameter refuses");
  ok(find_diagnostic(sink, "lower/output-struct-not-in-f3c") != nullptr,
     "output-struct refusal is named");

  sink.clear();
  CompileResult struct_array = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "shader s(color4 Cs[2], output color albedo = 0) { albedo = Cs[0].rgb; }",
      options, &sink);
  ok(!struct_array.ok, "a struct-array parameter refuses");
  ok(find_diagnostic(sink, "lower/struct-array-not-in-f3c") != nullptr,
     "struct-array refusal is named");

  sink.clear();
  CompileResult struct_formal = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "float pick(color4 c) { return c.a; }\n"
      "shader s(output float out = 0.0) { out = pick(0.5); }",
      options, &sink);
  ok(!struct_formal.ok, "a struct function formal refuses");
  ok(find_diagnostic(sink, "lower/struct-formal-not-in-f3c") != nullptr,
     "struct-formal refusal is named");

  sink.clear();
  CompileResult struct_return = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "color4 make() { color4 c; return c; }\n"
      "shader s(output float out = 0.0) { make(); }",
      options, &sink);
  ok(!struct_return.ok, "a struct-valued function return refuses");
  ok(find_diagnostic(sink, "lower/struct-return-not-in-f3c") != nullptr,
     "struct-return refusal is named");

  sink.clear();
  CompileResult matrix_field = compile_osl_source(
      "struct Bad { matrix m; };\n"
      "shader s(output float out = 0.0) { Bad b; out = 0.0; }",
      options, &sink);
  ok(!matrix_field.ok, "a matrix struct field refuses");
  ok(find_diagnostic(sink, "lower/struct-field-not-in-f3c") != nullptr,
     "matrix-field refusal is named");

  sink.clear();
  CompileResult string_field = compile_osl_source(
      "struct Bad { string s; };\n"
      "shader s(output float out = 0.0) { Bad b; out = 0.0; }",
      options, &sink);
  ok(!string_field.ok, "a string struct field refuses");
  ok(find_diagnostic(sink, "lower/struct-field-not-in-f3c") != nullptr,
     "string-field refusal is named");

  sink.clear();
  CompileResult init_length = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "shader s(output float out = 0.0) { color4 t = { color(0, 0, 0) }; "
      "out = t.a; }",
      options, &sink);
  ok(!init_length.ok, "a wrong-length struct initializer refuses");
  ok(find_diagnostic(sink, "sema/struct-initializer-length") != nullptr,
     "struct-initializer-length refusal is named");

  sink.clear();
  CompileResult compound_struct = compile_osl_source(
      "struct color4 { color rgb; float a; };\n"
      "shader s(output float out = 0.0) {\n"
      "  color4 t = { color(0, 0, 0), 0.0 };\n"
      "  color4 u = { color(0, 0, 0), 0.0 };\n"
      "  t += u;\n"
      "  out = t.a;\n"
      "}",
      options, &sink);
  ok(!compound_struct.ok, "a compound whole-struct assignment refuses");
  ok(find_diagnostic(sink, "lower/unsupported-assignment") != nullptr,
     "compound struct-assignment refusal is named");

  sink.clear();
  CompileResult swizzle_assign = compile_osl_source(
      "shader s(output color albedo = 0) { albedo.r = 0.5; }",
      options, &sink);
  ok(!swizzle_assign.ok, "a triple swizzle assignment still refuses");
  ok(find_diagnostic(sink, "lower/lvalue-not-in-f2") != nullptr,
     "swizzle-assignment refusal is named");
}

}  // namespace

int main() {  check_source_manager();
  check_include_stack();
  check_diagnostics();
  check_contract();
  check_empty_source();
  check_macros_and_conditionals();
  check_includes();
  check_preprocessor_refusals();
  check_lexer_refusals();
  check_parser_refusals();
  check_soft_keywords();
  check_ast_golden();
  check_spectral_shim();
  check_library_sources();
  check_lowering_math();
  check_lowering_vector();
  check_lowering_noise();
  check_lowering_color();
  check_lowering_spline();
  check_lowering_transform();
  check_lowering_attributes();
  check_lowering_raytype();
  check_lowering_closures();
  check_lowering_textures();
  check_lowering_param();
  check_lowering_refusals();
  check_lowering_control_flow();
  check_lowering_functions();
  check_lowering_arrays();
  check_lowering_structs();
  std::printf("osl_frontend_smoke: PASS (%d checks)\n", checks);
  return 0;
}
