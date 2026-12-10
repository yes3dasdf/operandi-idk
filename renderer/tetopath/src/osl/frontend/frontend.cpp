// tetopath — OSL source front end (F1/F2).
#include "osl/frontend/frontend.h"

#include <fstream>
#include <sstream>
#include <utility>

#include "osl/frontend/ast_dump.h"
#include "osl/frontend/lower.h"
#include "osl/frontend/parser.h"
#include "osl/frontend/preprocessor.h"
#include "tetopath/shader_name.h"

namespace tetopath::osl::frontend {

namespace {

// FNV-1a mixing, matching the plan's F6 identity (design/65 §F6).
uint64_t fnv_mix(uint64_t hash, const std::string& text) {
  for (char c : text) {
    hash ^= static_cast<unsigned char>(c);
    hash *= 1099511628211ull;
  }
  return hash;
}

}  // namespace

const char* shader_role_name(ShaderRole role) {
  switch (role) {
    case ShaderRole::kAuto: return "auto";
    case ShaderRole::kSurface: return "surface";
    case ShaderRole::kClosure: return "closure";
    case ShaderRole::kPattern: return "pattern";
    case ShaderRole::kDisplacement: return "displacement";
  }
  return "auto";
}

const char* frontend_version() { return kFrontendVersion; }

CompileResult compile_osl_source(const std::string& source,
                                 const CompileOptions& options,
                                 DiagnosticSink* diagnostics) {
  CompileResult result;
  result.frontend_version = kFrontendVersion;

  const std::string path = options.path.empty() ? "<source>" : options.path;
  result.main_file = result.sources.add_file(path, source);
  result.source_bytes = source.size();
  const std::size_t errors_before =
      diagnostics ? diagnostics->error_count() : 0;

  PreprocessOptions preprocess_options;
  preprocess_options.include_roots = options.include_roots;
  preprocess_options.library_root = options.library_root;

  Preprocessor preprocessor(&result.sources, diagnostics, preprocess_options);
  PreprocessResult preprocessed;
  if (!preprocessor.run(result.main_file, &preprocessed)) {
    result.ok = false;
    return result;
  }

  Parser parser(std::move(preprocessed.tokens), &result.sources, diagnostics);
  result.ast.file = path;
  if (!parser.parse(&result.ast)) {
    result.ok = false;
    return result;
  }

  if (result.ast.functions.empty() && result.ast.structs.empty() &&
      result.ast.globals.empty()) {
    if (diagnostics)
      diagnostics->error(
          result.sources.span(result.main_file, 0, 0), "parse/empty-source",
          "OSL source contains no shader, function, struct, or global "
          "declaration");
    result.ok = false;
    return result;
  }

  if (!options.shader_name.empty()) {
    for (ast::FunctionDecl& function : result.ast.functions) {
      if (function.is_shader) {
        function.name = options.shader_name;
        break;
      }
    }
  }

  if (options.dump_ast) result.ast_dump = dump_ast(result.ast);

  if (options.lower_to_ir) {
    if (!lower_shader(result.ast, options, result.sources, diagnostics,
                      &result.module, &result.role)) {
      result.ok = false;
      return result;
    }
  }

  result.ok = !diagnostics || diagnostics->error_count() == errors_before;
  return result;
}

CompileResult compile_osl_file(const std::string& path,
                               const CompileOptions& options,
                               DiagnosticSink* diagnostics) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    CompileResult result;
    result.frontend_version = kFrontendVersion;
    result.main_file = result.sources.add_file(path, std::string());
    if (diagnostics)
      diagnostics->error(result.sources.span(result.main_file, 0, 0),
                         "frontend/file-not-found",
                         "cannot read OSL source '" + path + "'");
    return result;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  CompileOptions local = options;
  local.path = path;
  return compile_osl_source(buffer.str(), local, diagnostics);
}

std::string source_cache_token(const CompileResult& compiled) {
  uint64_t mixed = fnv_mix(1469598103934665603ull,
                           shader_hash_token(ir::hash_ir(compiled.module)));
  mixed = fnv_mix(mixed, "osl/");
  mixed = fnv_mix(mixed, compiled.frontend_version);
  for (const SourceFile& file : compiled.sources.files()) {
    if (file.id == compiled.main_file) continue;  // the IR covers the main file
    mixed = fnv_mix(mixed, file.path);
    mixed = fnv_mix(mixed, file.text);
  }
  return shader_hash_token(mixed);
}

}  // namespace tetopath::osl::frontend
