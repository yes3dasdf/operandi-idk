// tetopath — OSL preprocessor (design/65 §2, F1).
//
// Supported directives: `#include`, `#define`/`#undef` (object- and
// function-like), `#if`/`#ifdef`/`#ifndef`/`#elif`/`#else`/`#endif`, `#line`,
// and `#pragma once`. Everything else is refused by name, including token
// pasting, stringizing, variadic macros, and non-`once` pragmas.
//
// The preprocessor emits a flat token stream with each token's original
// file/line/column span. Includes are expanded in place; macro expansions point
// at the invocation site. `stdosl.h`, `node_texture.h`, and Spectral's
// `spectral-oslintrin.h`/`spectral-vector.h` have built-in hand-authored preludes
// so the front end never needs the OSL install tree or Spectral's headers. The
// Spectral shim only declares the intrinsic names; `spectral_intrinsics.h`
// classifies each call as a lowering or a named refusal.
#pragma once

#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "osl/frontend/lexer.h"
#include "osl/frontend/source.h"

namespace tetopath::osl::frontend {

struct PreprocessOptions {
  // Quote-include roots, searched after the including file's directory.
  std::vector<std::string> include_roots;
  // Library root searched for angle and quote includes.
  std::string library_root;
  // Use the built-in `stdosl.h` macro/declaration prelude.
  bool builtin_stdosl = true;
  // Supply a declaration shim for the missing `node_texture.h` include. The
  // include is never silently dropped; the shim is a named built-in.
  bool builtin_node_texture = true;
  // Supply Spectral's `spectral-oslintrin.h` and `spectral-vector.h` as named
  // built-in shims. The intrinsics they declare are classified (lower or
  // refuse) by `spectral_intrinsics.h`, never dropped.
  bool builtin_spectral = true;
};

struct PreprocessResult {
  std::vector<Token> tokens;         // ends with one kEnd token
  std::vector<std::string> includes;  // resolved include spellings, in order
  std::size_t macro_expansions = 0;
};

class Preprocessor {
 public:
  Preprocessor(SourceManager* sources, DiagnosticSink* diagnostics,
               PreprocessOptions options = {});

  // Preprocess `main_file` and everything it includes. Returns false and
  // reports located diagnostics on any error.
  bool run(FileId main_file, PreprocessResult* out);

  static const char* builtin_stdosl();
  static const char* builtin_node_texture();
  static const char* builtin_spectral_intrinsics();
  static const char* builtin_spectral_vector();

 private:
  struct Macro {
    std::string name;
    bool function_like = false;
    std::vector<std::string> params;
    std::vector<Token> body;
    SourceLocation location;
  };

  struct Conditional {
    bool parent_active = true;
    bool active = true;
    bool taken = false;
    bool seen_else = false;
    SourceLocation location;
  };

  struct ResolvedInclude {
    FileId file = kInvalidFile;
    std::string key;   // canonical identity for `#pragma once`/cycles
    std::string path;  // diagnostic spelling
    bool builtin = false;
  };

  bool active() const;
  bool run_file(const ResolvedInclude& include, std::size_t depth,
                std::vector<Token>* out);

  bool handle_directive(std::string_view line, std::uint32_t line_offset,
                        int line_delta, std::size_t depth,
                        std::vector<Token>* out, bool* line_delta_changed,
                        int* new_line_delta);
  bool handle_include(std::string_view argument, SourceSpan span,
                      std::size_t depth, std::vector<Token>* out);
  bool resolve_include(std::string_view argument, bool quoted,
                       const SourceFile& from, ResolvedInclude* out,
                       SourceSpan span);
  bool define_macro(std::string_view rest, SourceSpan span,
                    std::uint32_t rest_offset, int line_delta);
  bool undef_macro(std::string_view rest, SourceSpan span);
  bool handle_conditional(std::string_view directive, std::string_view rest,
                          SourceSpan span, std::uint32_t rest_offset,
                          int line_delta, std::vector<Token>* out,
                          bool* line_delta_changed, int* new_line_delta);
  bool handle_line(std::string_view rest, SourceSpan span, int physical_line,
                   int* new_line_delta);

  bool emit_code(std::string_view line, std::uint32_t line_offset,
                 int line_delta, std::vector<Token>* out);
  bool expand_tokens(const std::vector<Token>& input,
                     std::vector<Token>* out, std::set<std::string> disabled,
                     int depth);
  bool expand_condition(std::string_view rest, SourceSpan span,
                        std::uint32_t rest_offset, int line_delta,
                        bool* value);
  bool eval_pp_expression(std::vector<Token> tokens, SourceSpan span,
                          long long* value);

  bool read_include_file(const std::string& path, std::string* text);
  ResolvedInclude builtin_include(std::string_view name);
  SourceLocation location_at(std::uint32_t offset, int line_delta) const;
  SourceSpan span_at(std::uint32_t begin, std::uint32_t end,
                     int line_delta) const;
  void error(SourceSpan span, std::string code, std::string message);
  void warning(SourceSpan span, std::string code, std::string message);

  SourceManager* sources_ = nullptr;
  DiagnosticSink* diagnostics_ = nullptr;
  PreprocessOptions options_;
  std::map<std::string, Macro> macros_;
  std::vector<Conditional> conditionals_;
  std::set<std::string> pragma_once_;
  std::set<std::string> active_files_;
  std::map<std::string, FileId> builtin_files_;
  PreprocessResult* result_ = nullptr;
  std::size_t expansion_count_ = 0;
  FileId current_file_ = kInvalidFile;
  std::string current_key_;
  int current_line_delta_ = 0;
};

}  // namespace tetopath::osl::frontend
