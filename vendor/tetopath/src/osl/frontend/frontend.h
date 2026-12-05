// tetopath — OSL source front end (design/65 §2/§3).
//
// Public entry point for compiling OSL source text to the existing
// `osl::ir::Module`. The pipeline is:
//
//   source -> preprocessor -> lexer -> parser -> sema -> lowering -> ir::Module
//
// F1 state: preprocessing, lexing, and parsing are implemented; the result
// carries a source AST and a stable dump.
//
// F2 adds semantic analysis and straight-line lowering to `module` for the
// subset in design/65 §3: parameters/defaults, locals, arithmetic,
// constructors, component access, comparisons, logical/bitwise operators,
// ternaries, assignment, and scalar math builtins.
//
// F3a adds the structured control flow the IR and emitter already support:
// `if`/`else`, `for`, `while`, `do`/`while`, `break`, `continue`, `++`/`--`,
// and constant triple component indexing (`v[0]`). Arrays, structs, user
// functions, closures, and renderer services are still named refusals.
//
// Lowering stays opt-in via `CompileOptions::lower_to_ir` so F1 parse-only
// callers are unaffected; the plan pipeline (`osl_program.cpp`, F6) sets it
// explicitly for `.osl` sources. No LLVM, OSL runtime, `liboslcomp`,
// `liboslexec`, or `oslc` process is involved.
//
// This header is the only include `osl_program.cpp` needs.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "osl/frontend/ast.h"
#include "osl/frontend/spectral_intrinsics.h"
#include "osl/frontend/source.h"
#include "osl/ir.h"

namespace tetopath::osl::frontend {

// Bumped whenever the front end's accepted language or lowering changes. It is
// part of the plan cache key (design/65 F6), so keep it monotonic.
inline constexpr const char kFrontendVersion[] = "0.18.0-f5";

// The OSL language version this front end targets. Keep in step with the
// emitter's `kOslLanguageVersion` (1.15.3 => 11503).
inline constexpr int kTargetOslLanguageVersion = 11503;

// Role inferred from the shader declaration/interface, or supplied by the
// author. An authored role that disagrees with the inference is an error in
// F5. Inference follows the interface: any closure value (a closure output,
// `Ci`, or a closure parameter/local) selects `kClosure`; otherwise an output
// set drawn entirely from the closed Stage A slot names selects `kSurface`;
// any other non-empty output set selects `kPattern`.
enum class ShaderRole {
  kAuto,          // infer from the declaration
  kSurface,       // Stage A surface slots
  kClosure,       // Stage B closure packet
  kPattern,       // arbitrary reflected outputs
  kDisplacement,  // reserved; named refusal until the role exists
};

const char* shader_role_name(ShaderRole role);
const char* frontend_version();

struct CompileOptions {
  // Diagnostic spelling of the source. The caller may pass a real path or a
  // stable label such as "<inline>"; empty means "<source>".
  std::string path = "<source>";
  // Overrides the shader name declared in source. Empty keeps the declaration.
  std::string shader_name;
  // kAuto infers; an explicit role is verified in F5.
  ShaderRole role = ShaderRole::kAuto;
  // Additional quote-include roots after the source directory. The built-in
  // `stdosl.h` prelude is not a filesystem root.
  std::vector<std::string> include_roots;
  // Library root searched for angle/quote includes.
  std::string library_root;
  // Build the stable AST dump. Disabled by default because plan compilation
  // does not need it; tests and the `--dump-ast` hook enable it.
  bool dump_ast = false;
  // Run F2 semantic lowering into `CompileResult::module`. Off by default so
  // F1 callers/tests keep parse-only behavior; F6 turns it on for the pipeline.
  bool lower_to_ir = false;
};

struct CompileResult {
  bool ok = false;
  ir::Module module;   // F2 lowering output when `lower_to_ir` is set
  // F5: the role inferred from the lowered interface. `kAuto` until a
  // successful lowering; an authored `CompileOptions::role` must agree.
  ShaderRole role = ShaderRole::kAuto;
  ast::Module ast;     // source tree for F1 goldens and F2 semantic analysis
  std::string ast_dump;
  // Owns the source buffer(s) so diagnostics can be formatted after the call.
  SourceManager sources;
  FileId main_file = kInvalidFile;
  size_t source_bytes = 0;
  std::string frontend_version = kFrontendVersion;
};

// Compile OSL source text. `diagnostics` may be null when the caller only
// needs `ok`; otherwise every refusal is appended with a stable location and
// code. Preprocessor/lexer/parser failures return `ok = false`; a successful
// parse returns `ok = true` with `ast` populated and `module` still empty.
CompileResult compile_osl_source(const std::string& source,
                                 const CompileOptions& options,
                                 DiagnosticSink* diagnostics);

// Read and compile a source file. An unreadable file is reported through
// `*diagnostics` and returns `ok = false`.
CompileResult compile_osl_file(const std::string& path,
                               const CompileOptions& options,
                               DiagnosticSink* diagnostics);

// F6 cache identity for a successfully lowered source compile. The token mixes
// the lowered IR hash, the front-end version, and every include file's content
// (the main file is already covered by the IR). The plan uses this as
// `PlanOslProgram::source_hash`, which the GPU library cache keys on, so a
// front-end change or an edited header invalidates compiled programs even when
// the IR happens to match an older build. The result is a 16-hex token; an
// empty module still hashes deterministically.
std::string source_cache_token(const CompileResult& compiled);

}  // namespace tetopath::osl::frontend
