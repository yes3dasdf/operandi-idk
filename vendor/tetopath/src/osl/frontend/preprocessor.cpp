// tetopath — OSL preprocessor (F1).
#include "osl/frontend/preprocessor.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace tetopath::osl::frontend {
namespace {

constexpr int kMaxMacroDepth = 64;

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' ||
         c == '\v';
}

bool is_ident_start(char c) {
  return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool is_ident_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::string_view trim(std::string_view text) {
  std::size_t begin = 0;
  while (begin < text.size() && is_space(text[begin])) ++begin;
  std::size_t end = text.size();
  while (end > begin && is_space(text[end - 1])) --end;
  return text.substr(begin, end - begin);
}

bool parse_identifier(std::string_view text, std::size_t* position,
                      std::string* name) {
  std::size_t i = *position;
  if (i >= text.size() || !is_ident_start(text[i])) return false;
  const std::size_t begin = i;
  ++i;
  while (i < text.size() && is_ident_char(text[i])) ++i;
  name->assign(text.substr(begin, i - begin));
  *position = i;
  return true;
}

std::string number_token_text(long long value) {
  return std::to_string(value);
}

int binary_precedence(const std::string& op) {
  if (op == "||") return 1;
  if (op == "&&") return 2;
  if (op == "|") return 3;
  if (op == "^") return 4;
  if (op == "&") return 5;
  if (op == "==" || op == "!=") return 6;
  if (op == "<" || op == "<=" || op == ">" || op == ">=") return 7;
  if (op == "<<" || op == ">>") return 8;
  if (op == "+" || op == "-") return 9;
  if (op == "*" || op == "/" || op == "%") return 10;
  return 0;
}

class PpExpression {
 public:
  PpExpression(std::vector<Token> tokens, SourceSpan span,
               DiagnosticSink* diagnostics)
      : tokens_(std::move(tokens)), span_(span), diagnostics_(diagnostics) {}

  bool evaluate(long long* value) {
    if (tokens_.empty()) {
      fail("empty preprocessor expression");
      return false;
    }
    const long long result = parse_binary(1);
    if (!ok_) return false;
    if (position_ != tokens_.size()) {
      fail("unexpected token '" + tokens_[position_].text +
           "' in preprocessor expression");
      return false;
    }
    *value = result;
    return true;
  }

 private:
  bool is_punct(const char* text) const {
    return position_ < tokens_.size() && tokens_[position_].is_punct(text);
  }

  const Token& current() const { return tokens_[position_]; }

  void fail(const std::string& message) {
    if (ok_) {
      ok_ = false;
      if (diagnostics_)
        diagnostics_->error(span_, "preprocess/invalid-expression", message);
    }
  }

  long long parse_primary() {
    if (!ok_) return 0;
    if (position_ >= tokens_.size()) {
      fail("expected a value in preprocessor expression");
      return 0;
    }
    const Token& token = current();
    if (token.is_punct("(")) {
      ++position_;
      const long long value = parse_binary(1);
      if (!ok_) return 0;
      if (!is_punct(")")) {
        fail("expected ')' in preprocessor expression");
        return 0;
      }
      ++position_;
      return value;
    }
    if (token.kind == TokenKind::kNumber) {
      ++position_;
      return token.is_float ? static_cast<long long>(token.float_value)
                            : token.int_value;
    }
    if (token.kind == TokenKind::kKeyword && token.text == "true") {
      ++position_;
      return 1;
    }
    if (token.kind == TokenKind::kKeyword && token.text == "false") {
      ++position_;
      return 0;
    }
    if (token.kind == TokenKind::kIdentifier) {
      // Undefined identifiers are 0, matching the C preprocessor.
      ++position_;
      return 0;
    }
    fail("unexpected token '" + token.text + "' in preprocessor expression");
    return 0;
  }

  long long parse_unary() {
    if (!ok_) return 0;
    if (is_punct("+")) {
      ++position_;
      return parse_unary();
    }
    if (is_punct("-")) {
      ++position_;
      return -parse_unary();
    }
    if (is_punct("!")) {
      ++position_;
      return parse_unary() == 0 ? 1 : 0;
    }
    if (is_punct("~")) {
      ++position_;
      return ~parse_unary();
    }
    return parse_primary();
  }

  long long parse_binary(int minimum) {
    long long left = parse_unary();
    while (ok_ && position_ < tokens_.size() &&
           tokens_[position_].kind == TokenKind::kPunct) {
      const std::string op = tokens_[position_].text;
      const int precedence = binary_precedence(op);
      if (precedence < minimum) break;
      ++position_;
      const long long right = parse_binary(precedence + 1);
      if (!ok_) return 0;
      if (op == "||") left = (left != 0 || right != 0) ? 1 : 0;
      else if (op == "&&") left = (left != 0 && right != 0) ? 1 : 0;
      else if (op == "|") left = left | right;
      else if (op == "^") left = left ^ right;
      else if (op == "&") left = left & right;
      else if (op == "==") left = left == right;
      else if (op == "!=") left = left != right;
      else if (op == "<") left = left < right;
      else if (op == "<=") left = left <= right;
      else if (op == ">") left = left > right;
      else if (op == ">=") left = left >= right;
      else if (op == "<<") left = left << right;
      else if (op == ">>") left = left >> right;
      else if (op == "+") left = left + right;
      else if (op == "-") left = left - right;
      else if (op == "*") left = left * right;
      else if (op == "/") {
        if (right == 0) {
          fail("division by zero in preprocessor expression");
          return 0;
        }
        left = left / right;
      } else if (op == "%") {
        if (right == 0) {
          fail("modulo by zero in preprocessor expression");
          return 0;
        }
        left = left % right;
      } else {
        fail("unsupported operator '" + op + "' in preprocessor expression");
        return 0;
      }
    }
    return left;
  }

  std::vector<Token> tokens_;
  SourceSpan span_;
  DiagnosticSink* diagnostics_ = nullptr;
  std::size_t position_ = 0;
  bool ok_ = true;
};

}  // namespace

const char* Preprocessor::builtin_stdosl() {
  return
      "/* tetopath built-in stdosl.h prelude (F1: constants and macros) */\n"
      "#define M_E 2.71828182845904523536\n"
      "#define M_PI 3.14159265358979323846\n"
      "#define M_2PI 6.28318530717958647692\n"
      "#define M_PI_2 1.57079632679489661923\n"
      "#define M_PI_4 0.78539816339744830962\n"
      "#define M_SQRT2 1.41421356237309504880\n"
      "#define M_SQRT1_2 0.70710678118654752440\n"
      "#define M_LN2 0.69314718055994530942\n";
}

const char* Preprocessor::builtin_node_texture() {
  return
      "/* tetopath built-in node_texture.h shim (F1).\n"
      " * The library shader ChPatterns.osl includes this missing header. The\n"
      " * include is named here, not dropped; calls such as voronoi() and\n"
      " * spline() remain ordinary call expressions for the parser. F4 replaces\n"
      " * this shim with emitter-backed declarations or a named refusal. */\n";
}

const char* Preprocessor::builtin_spectral_vector() {
  return
      "/* tetopath built-in spectral-vector.h shim (design/65 §6.1).\n"
      " * Spectral's real header is not distributed with OSL. These declarations\n"
      " * only let the parser accept spectral-oslintrin.h; every intrinsic is\n"
      " * classified in spectral_intrinsics.cpp. No spectral bin count or value\n"
      " * is claimed here because spectral intrinsics are named refusals. */\n"
      "#pragma once\n"
      "struct _vector2 { float x; float y; };\n"
      "struct _vector4 { float x; float y; float z; float w; };\n"
      "struct _color4 { float r; float g; float b; float a; };\n";
}

const char* Preprocessor::builtin_spectral_intrinsics() {
  return
      "/* tetopath built-in spectral-oslintrin.h shim (design/65 §6.1).\n"
      " * Declarations only: the parser accepts Spectral's intrinsic names and\n"
      " * spectral_intrinsics.cpp classifies each call as a lowering or a named\n"
      " * refusal. Nothing is silently dropped or approximated. */\n"
      "#pragma once\n"
      "#ifndef SPECTRAL_OSLINTRIN_H\n"
      "#define SPECTRAL_OSLINTRIN_H\n"
      "#define BUILTIN [[ int builtin = 1 ]]\n"
      "#include \"spectral-vector.h\"\n"
      "struct _sdf { int objId; int matId; float u; float v; float dist; };\n"
      "#define _SDFDEF_DIST 1000000\n"
      "#define _SDFDEF {0, 0, 0, 0, _SDFDEF_DIST}\n"
      "#define _SDF_WITH_MAT(obj, mat) {obj, mat, 0, 0, _SDFDEF_DIST}\n"
      "#define _construct_sdf(obj, mat) _sdf(obj, mat, 0, 0, _SDFDEF_DIST)\n"
      "#define DEFINE_DELAYED(Type) Type _evaluateDelayed(Type variable, float customU, float customV) BUILTIN; Type _evaluateDelayedP(Type variable, point customP) BUILTIN;\n"
      "DEFINE_DELAYED(float)\n"
      "DEFINE_DELAYED(int)\n"
      "DEFINE_DELAYED(color)\n"
      "DEFINE_DELAYED(_color4)\n"
      "DEFINE_DELAYED(_vector2)\n"
      "DEFINE_DELAYED(vector)\n"
      "DEFINE_DELAYED(_vector4)\n"
      "DEFINE_DELAYED(_sdf)\n"
      "#undef DEFINE_DELAYED\n"
      "float _inversecbrt(float f) BUILTIN;\n"
      "color _inversecbrt(color f) BUILTIN;\n"
      "point _inversecbrt(point f) BUILTIN;\n"
      "vector _inversecbrt(vector f) BUILTIN;\n"
      "normal _inversecbrt(normal f) BUILTIN;\n"
      "float _safediv(float a, float b, float fallback) BUILTIN;\n"
      "color _safediv(color a, color b, color fallback) BUILTIN;\n"
      "point _safediv(point a, point b, point fallback) BUILTIN;\n"
      "vector _safediv(vector a, vector b, vector fallback) BUILTIN;\n"
      "normal _safediv(normal a, normal b, normal fallback) BUILTIN;\n"
      "float _time() BUILTIN;\n"
      "int _wipes() BUILTIN;\n"
      "point _getuv(int index) BUILTIN;\n"
      "int _getinstanceid() BUILTIN;\n"
      "float _fetchvolumeDist(int mapIndex, int channelOffset, vector pos, int hardEdge) BUILTIN;\n"
      "color _fetchvolumeTex(int mapIndex, int channelOffset, int channelCount, vector pos, int hardEdge) BUILTIN;\n"
      "int _loadattributef(output float value, float defaultValue, string globalChannel) BUILTIN;\n"
      "int _loadattributev(output vector value, vector defaultValue, string globalChannel) BUILTIN;\n"
      "int _loadrestposattribute(output vector value, vector defaultValue, int spectralPositionType) BUILTIN;\n"
      "int _loadrestnormalattribute(output vector value, vector defaultValue, int spectralPositionType) BUILTIN;\n"
      "color _gaussian(float mean, float width) BUILTIN;\n"
      "color _squareSpectrum(float begin, float end) BUILTIN;\n"
      "color _triangularSpectrum(float mean, float spread) BUILTIN;\n"
      "color _spectrum(float a, float b, float c, float d) BUILTIN;\n"
      "color _spectrum(float a[]) BUILTIN;\n"
      "color _spectrum(color c) BUILTIN;\n"
      "color _arraySpectrum(float spectrum[], int start, int numElements) BUILTIN;\n"
      "color _arraySpectrum(float spectrum[]) { return _arraySpectrum(spectrum, 0, arraylength(spectrum)); }\n"
      "color _whiteLightSpectrum() BUILTIN;\n"
      "color _hueshift(color c, float shift) BUILTIN;\n"
      "int _findBakingPrimitive(float u, float v) BUILTIN;\n"
      "void _debugprint(string name, int val) BUILTIN;\n"
      "void _debugprint(string name, float val) BUILTIN;\n"
      "void _debugprint(string name, float val[2]) BUILTIN;\n"
      "void _debugprint(string name, point val) BUILTIN;\n"
      "void _debugprint(string name, color val) BUILTIN;\n"
      "void _debugprintpx() BUILTIN;\n"
      "color _meshletIdRgb() BUILTIN;\n"
      "#undef BUILTIN\n"
      "#endif\n";
}

Preprocessor::Preprocessor(SourceManager* sources, DiagnosticSink* diagnostics,
                           PreprocessOptions options)
    : sources_(sources), diagnostics_(diagnostics), options_(std::move(options)) {}

SourceLocation Preprocessor::location_at(std::uint32_t offset,
                                         int line_delta) const {
  SourceLocation location = sources_->location(current_file_, offset);
  if (line_delta != 0 && location.valid()) {
    const long long shifted =
        static_cast<long long>(location.line) + line_delta;
    location.line = shifted > 0 ? static_cast<std::uint32_t>(shifted) : 1;
  }
  return location;
}

SourceSpan Preprocessor::span_at(std::uint32_t begin, std::uint32_t end,
                                 int line_delta) const {
  SourceSpan span;
  span.begin = location_at(begin, line_delta);
  span.end = location_at(end, line_delta);
  return span;
}

void Preprocessor::error(SourceSpan span, std::string code,
                         std::string message) {
  if (diagnostics_) diagnostics_->error(span, std::move(code), std::move(message));
}

void Preprocessor::warning(SourceSpan span, std::string code,
                           std::string message) {
  if (diagnostics_)
    diagnostics_->warning(span, std::move(code), std::move(message));
}

bool Preprocessor::run(FileId main_file, PreprocessResult* out) {
  if (!sources_ || !out) return false;
  const std::size_t errors_before =
      diagnostics_ ? diagnostics_->error_count() : 0;

  result_ = out;
  out->tokens.clear();
  out->includes.clear();
  out->macro_expansions = 0;
  macros_.clear();
  conditionals_.clear();
  pragma_once_.clear();
  active_files_.clear();
  builtin_files_.clear();
  expansion_count_ = 0;

  // The built-in stdosl.h prelude is the implicit first include of every
  // translation unit: library shaders such as ChPatterns.osl use M_PI/M_SQRT2
  // without naming the header. Registering it in the once-set makes an explicit
  // `#include <stdosl.h>` (or the quoted form) skip cleanly.
  //
  // Do this before taking a SourceFile pointer: add_file() may reallocate the
  // manager's file vector.
  if (options_.builtin_stdosl) {
    ResolvedInclude prelude;
    prelude.file = sources_->add_file("<stdosl.h>", builtin_stdosl());
    prelude.key = "<stdosl.h>";
    prelude.path = "<stdosl.h>";
    prelude.builtin = true;
    builtin_files_[prelude.key] = prelude.file;
    if (!run_file(prelude, 0, &out->tokens)) return false;
    pragma_once_.insert(prelude.key);
  }

  const SourceFile* main = sources_->file(main_file);
  if (!main) {
    error(SourceSpan{}, "preprocess/missing-source",
          "internal: main source file is not registered");
    return false;
  }

  const std::size_t main_size = main->text.size();
  ResolvedInclude include;
  include.file = main_file;
  include.key = main->path.empty() ? std::string("<source>") : main->path;
  include.path = main->path;
  if (!run_file(include, 0, &out->tokens)) return false;

  // `run_file` restores the previous current file, so EOF must be located
  // through the main file id directly; otherwise a truncated source reports
  // `<unknown>` for every "expected ... got <end of input>" diagnostic.
  Token end;
  end.kind = TokenKind::kEnd;
  end.span = sources_->span(main_file, static_cast<std::uint32_t>(main_size),
                            static_cast<std::uint32_t>(main_size));
  out->tokens.push_back(std::move(end));
  out->macro_expansions = expansion_count_;
  return diagnostics_ ? diagnostics_->error_count() == errors_before : true;
}

bool Preprocessor::run_file(const ResolvedInclude& include, std::size_t depth,
                            std::vector<Token>* out) {
  if (depth > kMaxMacroDepth) {
    error(span_at(0, 0, current_line_delta_), "preprocess/include-depth",
          "include nesting is too deep");
    return false;
  }
  if (pragma_once_.count(include.key) != 0) return true;
  if (active_files_.count(include.key) != 0) {
    error(span_at(0, 0, current_line_delta_), "preprocess/include-cycle",
          "include cycle for '" + include.path + "'");
    return false;
  }

  const SourceFile* source = sources_->file(include.file);
  if (!source) {
    error(span_at(0, 0, current_line_delta_), "preprocess/missing-source",
          "cannot open included file '" + include.path + "'");
    return false;
  }

  const FileId saved_file = current_file_;
  const std::string saved_key = current_key_;
  const int saved_line_delta = current_line_delta_;
  const std::size_t conditionals_start = conditionals_.size();
  const std::size_t source_size = source->text.size();

  current_file_ = include.file;
  current_key_ = include.key;
  current_line_delta_ = 0;
  active_files_.insert(include.key);

  std::string stripped;
  if (!strip_comments(source->text, *sources_, include.file, 0, diagnostics_,
                      &stripped)) {
    active_files_.erase(include.key);
    current_file_ = saved_file;
    current_key_ = saved_key;
    current_line_delta_ = saved_line_delta;
    return false;
  }

  int line_delta = 0;
  std::size_t position = 0;
  bool ok = true;
  while (position < stripped.size()) {
    const std::size_t newline = stripped.find('\n', position);
    const std::size_t end =
        newline == std::string::npos ? stripped.size() : newline;
    const std::string_view line(stripped.data() + position, end - position);
    const std::size_t first = line.find_first_not_of(" \t\r");
    if (first != std::string_view::npos && line[first] == '#') {
      bool changed = false;
      int next_delta = line_delta;
      if (!handle_directive(line, static_cast<std::uint32_t>(position),
                            line_delta, depth, out, &changed, &next_delta)) {
        ok = false;
        break;
      }
      if (changed) line_delta = next_delta;
    } else if (active() && first != std::string_view::npos) {
      if (!emit_code(line, static_cast<std::uint32_t>(position), line_delta,
                     out)) {
        ok = false;
        break;
      }
    }
    if (newline == std::string::npos) break;
    position = newline + 1;
  }

  if (ok && conditionals_.size() != conditionals_start) {
    error(span_at(static_cast<std::uint32_t>(source_size),
                  static_cast<std::uint32_t>(source_size), 0),
          "preprocess/unterminated-conditional",
          "unterminated #if/#ifdef/#ifndef in '" + include.path + "'");
    ok = false;
  }

  active_files_.erase(include.key);
  current_file_ = saved_file;
  current_key_ = saved_key;
  current_line_delta_ = saved_line_delta;
  return ok;
}

bool Preprocessor::active() const {
  return conditionals_.empty() || conditionals_.back().active;
}

bool Preprocessor::handle_directive(std::string_view line,
                                    std::uint32_t line_offset, int line_delta,
                                    std::size_t depth,
                                    std::vector<Token>* out,
                                    bool* line_delta_changed,
                                    int* new_line_delta) {
  const std::size_t hash = line.find('#');
  if (hash == std::string_view::npos) return true;
  std::size_t name_begin = hash + 1;
  while (name_begin < line.size() && (line[name_begin] == ' ' ||
                                      line[name_begin] == '\t'))
    ++name_begin;
  if (name_begin >= line.size()) return true;

  std::size_t name_end = name_begin;
  while (name_end < line.size() && is_ident_char(line[name_end])) ++name_end;
  const std::string_view name = line.substr(name_begin, name_end - name_begin);

  std::size_t rest_begin = name_end;
  while (rest_begin < line.size() &&
         (line[rest_begin] == ' ' || line[rest_begin] == '\t'))
    ++rest_begin;
  const std::string_view rest = line.substr(rest_begin);

  const SourceSpan span =
      span_at(line_offset + static_cast<std::uint32_t>(hash),
              line_offset + static_cast<std::uint32_t>(line.size()), line_delta);
  const std::uint32_t rest_offset =
      line_offset + static_cast<std::uint32_t>(rest_begin);

  if (name == "if" || name == "ifdef" || name == "ifndef" ||
      name == "elif" || name == "else" || name == "endif") {
    return handle_conditional(name, rest, span, rest_offset, line_delta, out,
                              line_delta_changed, new_line_delta);
  }

  if (!active()) return true;

  if (name == "include") {
    return handle_include(rest, span, depth, out);
  }
  if (name == "define") {
    return define_macro(rest, span, rest_offset, line_delta);
  }
  if (name == "undef") {
    return undef_macro(rest, span);
  }
  if (name == "line") {
    const SourceLocation physical = sources_->location(current_file_, line_offset);
    return handle_line(rest, span, static_cast<int>(physical.line),
                       new_line_delta) &&
           (*line_delta_changed = true, true);
  }
  if (name == "pragma") {
    const std::string_view argument = trim(rest);
    if (argument == "once") {
      pragma_once_.insert(current_key_);
      return true;
    }
    error(span, "preprocess/unsupported-pragma",
          "unsupported #pragma '" + std::string(argument) + "'");
    return false;
  }
  if (name == "error") {
    error(span, "preprocess/error-directive",
          "#error " + std::string(trim(rest)));
    return false;
  }
  if (name == "warning") {
    warning(span, "preprocess/warning-directive",
            "#warning " + std::string(trim(rest)));
    return true;
  }

  error(span, "preprocess/unknown-directive",
        "unsupported preprocessor directive '#" + std::string(name) + "'");
  return false;
}

bool Preprocessor::handle_include(std::string_view argument, SourceSpan span,
                                  std::size_t depth,
                                  std::vector<Token>* out) {
  const std::string_view trimmed = trim(argument);
  if (trimmed.empty()) {
    error(span, "preprocess/missing-include", "#include needs a file name");
    return false;
  }
  bool quoted = false;
  std::string_view name;
  std::size_t close = std::string_view::npos;
  if (trimmed[0] == '"') {
    quoted = true;
    close = trimmed.find('"', 1);
    if (close == std::string_view::npos) {
      error(span, "preprocess/malformed-include",
            "unterminated quoted #include");
      return false;
    }
    name = trimmed.substr(1, close - 1);
  } else if (trimmed[0] == '<') {
    close = trimmed.find('>', 1);
    if (close == std::string_view::npos) {
      error(span, "preprocess/malformed-include",
            "unterminated angle-bracket #include");
      return false;
    }
    name = trimmed.substr(1, close - 1);
  } else {
    error(span, "preprocess/unsupported-include",
          "#include argument must be \"file\" or <file>");
    return false;
  }
  if (trim(trimmed.substr(close + 1)).size() != 0) {
    error(span, "preprocess/malformed-include",
          "trailing tokens after #include file name");
    return false;
  }

  const SourceFile* from = sources_->file(current_file_);
  if (!from) {
    error(span, "preprocess/missing-source",
          "internal: include has no containing file");
    return false;
  }
  ResolvedInclude resolved;
  if (!resolve_include(name, quoted, *from, &resolved, span)) return false;
  if (pragma_once_.count(resolved.key) != 0) return true;
  if (active_files_.count(resolved.key) != 0) {
    error(span, "preprocess/include-cycle",
          "include cycle for '" + resolved.path + "'");
    return false;
  }
  result_->includes.push_back(resolved.path);
  return run_file(resolved, depth + 1, out);
}

Preprocessor::ResolvedInclude Preprocessor::builtin_include(
    std::string_view name) {
  ResolvedInclude include;
  std::string text;
  if (options_.builtin_stdosl &&
      (name == "stdosl.h" || name == "osl.h")) {
    include.key = "<stdosl.h>";
    text = builtin_stdosl();
  } else if (options_.builtin_node_texture && name == "node_texture.h") {
    include.key = "<node_texture.h>";
    text = builtin_node_texture();
  } else if (options_.builtin_spectral && name == "spectral-oslintrin.h") {
    include.key = "<spectral-oslintrin.h>";
    text = builtin_spectral_intrinsics();
  } else if (options_.builtin_spectral && name == "spectral-vector.h") {
    include.key = "<spectral-vector.h>";
    text = builtin_spectral_vector();
  } else {
    return include;
  }

  const auto found = builtin_files_.find(include.key);
  if (found != builtin_files_.end()) {
    include.file = found->second;
  } else {
    include.file = sources_->add_file(include.key, std::move(text), current_file_);
    builtin_files_[include.key] = include.file;
  }
  include.path = include.key;
  include.builtin = true;
  return include;
}

bool Preprocessor::resolve_include(std::string_view argument, bool quoted,
                                   const SourceFile& from,
                                   ResolvedInclude* out, SourceSpan span) {
  const std::string name(argument);
  // builtin_include()/add_file() may reallocate the SourceManager's file
  // vector, so copy everything we need from `from` before resolving.
  const FileId from_id = from.id;
  const std::string from_path_string = from.path;

  ResolvedInclude builtin = builtin_include(name);
  if (builtin.file != kInvalidFile) {
    *out = std::move(builtin);
    return true;
  }

  std::vector<std::string> candidates;
  const auto add_candidate = [&](const std::string& directory) {
    if (directory.empty()) {
      candidates.push_back(name);
    } else if (directory.back() == '/') {
      candidates.push_back(directory + name);
    } else {
      candidates.push_back(directory + "/" + name);
    }
  };

  if (quoted) {
    const std::filesystem::path from_path(from_path_string);
    const std::string directory = from_path.parent_path().string();
    if (!directory.empty()) add_candidate(directory);
  }
  for (const std::string& root : options_.include_roots) add_candidate(root);
  if (!options_.library_root.empty()) add_candidate(options_.library_root);

  std::set<std::string> seen;
  for (const std::string& candidate : candidates) {
    if (!seen.insert(candidate).second) continue;
    std::string text;
    if (!read_include_file(candidate, &text)) continue;

    std::string key = candidate;
    std::error_code ec;
    const std::filesystem::path canonical =
        std::filesystem::weakly_canonical(candidate, ec);
    if (!ec) key = canonical.string();

    out->file = sources_->add_file(candidate, std::move(text), from_id);
    out->key = key;
    out->path = candidate;
    out->builtin = false;
    return true;
  }

  error(span, "preprocess/missing-include",
        "cannot resolve #include '" + name + "'");
  return false;
}

bool Preprocessor::read_include_file(const std::string& path,
                                     std::string* text) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  std::ostringstream buffer;
  buffer << file.rdbuf();
  if (!file.good() && !file.eof()) return false;
  *text = buffer.str();
  return true;
}

bool Preprocessor::define_macro(std::string_view rest, SourceSpan span,
                                std::uint32_t rest_offset, int line_delta) {
  std::size_t position = 0;
  std::string name;
  if (!parse_identifier(rest, &position, &name)) {
    error(span, "preprocess/malformed-define",
          "#define needs a macro name");
    return false;
  }

  Macro macro;
  macro.name = name;
  macro.location = span.begin;

  std::size_t body_begin = position;
  if (position < rest.size() && rest[position] == '(') {
    macro.function_like = true;
    ++position;
    while (true) {
      while (position < rest.size() && is_space(rest[position])) ++position;
      if (position >= rest.size()) {
        error(span, "preprocess/malformed-define",
              "unterminated parameter list for macro '" + name + "'");
        return false;
      }
      if (rest[position] == ')') {
        ++position;
        break;
      }
      if (rest[position] == '.' && position + 2 < rest.size() &&
          rest[position + 1] == '.' && rest[position + 2] == '.') {
        error(span, "preprocess/variadic-macro",
              "variadic macro '" + name + "' is not supported");
        return false;
      }
      std::string parameter;
      if (!parse_identifier(rest, &position, &parameter)) {
        error(span, "preprocess/malformed-define",
              "expected a parameter name in macro '" + name + "'");
        return false;
      }
      macro.params.push_back(parameter);
      while (position < rest.size() && is_space(rest[position])) ++position;
      if (position < rest.size() && rest[position] == ',') {
        ++position;
        continue;
      }
      if (position < rest.size() && rest[position] == ')') {
        ++position;
        break;
      }
      error(span, "preprocess/malformed-define",
            "expected ',' or ')' in macro parameter list");
      return false;
    }
    body_begin = position;
  }

  std::size_t body_start = body_begin;
  while (body_start < rest.size() && is_space(rest[body_start])) ++body_start;
  std::size_t body_end = rest.size();
  while (body_end > body_start && is_space(rest[body_end - 1])) --body_end;
  const std::string_view body = rest.substr(body_start, body_end - body_start);

  if (body.find("##") != std::string_view::npos) {
    error(span, "preprocess/token-pasting",
          "token pasting ('##') is not supported");
    return false;
  }
  if (body.find('#') != std::string_view::npos) {
    error(span, "preprocess/stringize",
          "stringizing ('#') is not supported");
    return false;
  }

  std::vector<Token> tokens;
  if (!tokenize(body, *sources_, current_file_,
                rest_offset + static_cast<std::uint32_t>(body_start), line_delta,
                diagnostics_, &tokens))
    return false;
  if (!tokens.empty() && tokens.back().kind == TokenKind::kEnd)
    tokens.pop_back();
  macro.body = std::move(tokens);
  macros_[name] = std::move(macro);
  return true;
}

bool Preprocessor::undef_macro(std::string_view rest, SourceSpan span) {
  std::size_t position = 0;
  std::string name;
  if (!parse_identifier(rest, &position, &name)) {
    error(span, "preprocess/malformed-undef", "#undef needs a macro name");
    return false;
  }
  macros_.erase(name);
  return true;
}

bool Preprocessor::handle_conditional(std::string_view directive,
                                      std::string_view rest, SourceSpan span,
                                      std::uint32_t rest_offset,
                                      int line_delta,
                                      std::vector<Token>* out,
                                      bool* line_delta_changed,
                                      int* new_line_delta) {
  (void)out;
  (void)line_delta_changed;
  (void)new_line_delta;
  if (directive == "if" || directive == "ifdef" || directive == "ifndef") {
    const bool parent = active();
    bool value = false;
    if (parent) {
      if (directive == "if") {
        if (!expand_condition(rest, span, rest_offset, line_delta, &value))
          return false;
      } else {
        std::size_t position = 0;
        std::string name;
        if (!parse_identifier(trim(rest), &position, &name)) {
          error(span, "preprocess/malformed-conditional",
                "#" + std::string(directive) + " needs a macro name");
          return false;
        }
        value = macros_.count(name) != 0;
        if (directive == "ifndef") value = !value;
      }
    }
    Conditional conditional;
    conditional.parent_active = parent;
    conditional.active = parent && value;
    conditional.taken = parent && value;
    conditional.location = span.begin;
    conditionals_.push_back(conditional);
    return true;
  }

  if (directive == "elif") {
    if (conditionals_.empty()) {
      error(span, "preprocess/unmatched-conditional",
            "#elif without a matching #if");
      return false;
    }
    Conditional& conditional = conditionals_.back();
    if (conditional.seen_else) {
      error(span, "preprocess/malformed-conditional",
            "#elif after #else");
      return false;
    }
    if (!conditional.parent_active || conditional.taken) {
      conditional.active = false;
      return true;
    }
    bool value = false;
    if (!expand_condition(rest, span, rest_offset, line_delta, &value))
      return false;
    conditional.active = value;
    if (value) conditional.taken = true;
    return true;
  }

  if (directive == "else") {
    if (conditionals_.empty()) {
      error(span, "preprocess/unmatched-conditional",
            "#else without a matching #if");
      return false;
    }
    Conditional& conditional = conditionals_.back();
    if (conditional.seen_else) {
      error(span, "preprocess/malformed-conditional",
            "duplicate #else");
      return false;
    }
    conditional.seen_else = true;
    conditional.active = conditional.parent_active && !conditional.taken;
    conditional.taken = true;
    return true;
  }

  // endif
  if (conditionals_.empty()) {
    error(span, "preprocess/unmatched-conditional",
          "#endif without a matching #if");
    return false;
  }
  conditionals_.pop_back();
  return true;
}

bool Preprocessor::handle_line(std::string_view rest, SourceSpan span,
                               int physical_line, int* new_line_delta) {
  const std::string_view trimmed = trim(rest);
  if (trimmed.empty()) {
    error(span, "preprocess/malformed-line", "#line needs a line number");
    return false;
  }
  std::size_t position = 0;
  long long number = 0;
  if (std::isdigit(static_cast<unsigned char>(trimmed[position]))) {
    char* end = nullptr;
    number = std::strtoll(trimmed.data(), &end, 10);
    if (end == trimmed.data()) {
      error(span, "preprocess/malformed-line", "#line needs a line number");
      return false;
    }
    position = static_cast<std::size_t>(end - trimmed.data());
  } else {
    error(span, "preprocess/malformed-line", "#line needs a line number");
    return false;
  }
  if (number < 1 || number > 1000000000) {
    error(span, "preprocess/malformed-line", "#line number is out of range");
    return false;
  }
  while (position < trimmed.size() && is_space(trimmed[position])) ++position;
  if (position < trimmed.size()) {
    if (trimmed[position] == '"') {
      warning(span, "preprocess/line-filename-ignored",
              "the file name in #line is ignored; spans keep the real file");
    } else {
      error(span, "preprocess/malformed-line",
            "unexpected text after #line number");
      return false;
    }
  }
  *new_line_delta =
      static_cast<int>(number) - (physical_line + 1);
  return true;
}

bool Preprocessor::emit_code(std::string_view line, std::uint32_t line_offset,
                             int line_delta, std::vector<Token>* out) {
  std::vector<Token> raw;
  if (!tokenize(line, *sources_, current_file_, line_offset, line_delta,
                diagnostics_, &raw))
    return false;
  if (!raw.empty() && raw.back().kind == TokenKind::kEnd) raw.pop_back();
  if (raw.empty()) return true;
  std::vector<Token> expanded;
  if (!expand_tokens(raw, &expanded, {}, 0)) return false;
  for (Token& token : expanded) out->push_back(std::move(token));
  return true;
}

bool Preprocessor::expand_condition(std::string_view rest, SourceSpan span,
                                    std::uint32_t rest_offset, int line_delta,
                                    bool* value) {
  std::vector<Token> raw;
  if (!tokenize(rest, *sources_, current_file_, rest_offset, line_delta,
                diagnostics_, &raw))
    return false;
  if (!raw.empty() && raw.back().kind == TokenKind::kEnd) raw.pop_back();

  // Resolve `defined` before ordinary macro expansion.
  std::vector<Token> defined;
  for (std::size_t i = 0; i < raw.size();) {
    if (raw[i].kind == TokenKind::kIdentifier && raw[i].text == "defined") {
      std::size_t j = i + 1;
      bool parenthesized = false;
      if (j < raw.size() && raw[j].is_punct("(")) {
        parenthesized = true;
        ++j;
      }
      if (j >= raw.size() || raw[j].kind != TokenKind::kIdentifier) {
        error(raw[i].span, "preprocess/invalid-expression",
              "defined needs a macro name");
        return false;
      }
      const bool is_defined = macros_.count(raw[j].text) != 0;
      Token number;
      number.kind = TokenKind::kNumber;
      number.int_value = is_defined ? 1 : 0;
      number.text = number_token_text(number.int_value);
      number.span = raw[i].span;
      defined.push_back(std::move(number));
      ++j;
      if (parenthesized) {
        if (j >= raw.size() || !raw[j].is_punct(")")) {
          error(raw[i].span, "preprocess/invalid-expression",
                "expected ')' after defined(...)");
          return false;
        }
        ++j;
      }
      i = j;
      continue;
    }
    defined.push_back(raw[i]);
    ++i;
  }

  std::vector<Token> expanded;
  if (!expand_tokens(defined, &expanded, {}, 0)) return false;
  PpExpression expression(std::move(expanded), span, diagnostics_);
  long long result = 0;
  if (!expression.evaluate(&result)) return false;
  *value = result != 0;
  return true;
}

bool Preprocessor::expand_tokens(const std::vector<Token>& input,
                                 std::vector<Token>* out,
                                 std::set<std::string> disabled, int depth) {
  if (depth > kMaxMacroDepth) {
    error(input.empty() ? span_at(0, 0, current_line_delta_)
                        : input.front().span,
          "preprocess/macro-depth", "macro expansion is too deep");
    return false;
  }

  for (std::size_t i = 0; i < input.size(); ++i) {
    const Token& token = input[i];
    if (token.kind == TokenKind::kEnd) continue;

    if (token.kind == TokenKind::kIdentifier &&
        disabled.count(token.text) == 0) {
      const auto found = macros_.find(token.text);
      if (found != macros_.end()) {
        const Macro& macro = found->second;
        ++expansion_count_;

        if (!macro.function_like) {
          std::vector<Token> substituted = macro.body;
          for (Token& body_token : substituted) body_token.span = token.span;
          std::set<std::string> nested = disabled;
          nested.insert(macro.name);
          std::vector<Token> expanded;
          if (!expand_tokens(substituted, &expanded, std::move(nested),
                             depth + 1))
            return false;
          for (Token& expanded_token : expanded) {
            expanded_token.span = token.span;
            out->push_back(std::move(expanded_token));
          }
          continue;
        }

        if (i + 1 >= input.size() || !input[i + 1].is_punct("(")) {
          out->push_back(token);
          continue;
        }

        std::vector<std::vector<Token>> arguments;
        std::vector<Token> argument;
        std::size_t j = i + 2;
        int nesting = 1;
        bool saw_argument = false;
        std::size_t close_index = i + 1;
        while (j < input.size()) {
          if (input[j].is_punct("(")) {
            ++nesting;
            argument.push_back(input[j]);
          } else if (input[j].is_punct(")")) {
            --nesting;
            if (nesting == 0) {
              close_index = j;
              break;
            }
            argument.push_back(input[j]);
          } else if (input[j].is_punct(",") && nesting == 1) {
            arguments.push_back(argument);
            argument.clear();
            saw_argument = true;
          } else {
            argument.push_back(input[j]);
          }
          ++j;
        }
        if (nesting != 0) {
          error(token.span, "preprocess/malformed-invocation",
                "unterminated invocation of macro '" + macro.name + "'");
          return false;
        }
        if (saw_argument || !argument.empty()) arguments.push_back(argument);
        if (arguments.size() != macro.params.size()) {
          error(token.span, "preprocess/macro-argument-count",
                "macro '" + macro.name + "' expects " +
                    std::to_string(macro.params.size()) + " argument(s), got " +
                    std::to_string(arguments.size()));
          return false;
        }

        std::vector<std::vector<Token>> expanded_arguments(arguments.size());
        for (std::size_t a = 0; a < arguments.size(); ++a) {
          if (!expand_tokens(arguments[a], &expanded_arguments[a], disabled,
                             depth + 1))
            return false;
        }

        std::vector<Token> substituted;
        for (const Token& body_token : macro.body) {
          std::size_t parameter = macro.params.size();
          if (body_token.kind == TokenKind::kIdentifier) {
            for (std::size_t p = 0; p < macro.params.size(); ++p) {
              if (macro.params[p] == body_token.text) {
                parameter = p;
                break;
              }
            }
          }
          if (parameter < macro.params.size()) {
            for (Token argument_token : expanded_arguments[parameter])
              substituted.push_back(std::move(argument_token));
          } else {
            substituted.push_back(body_token);
          }
        }

        std::set<std::string> nested = disabled;
        nested.insert(macro.name);
        std::vector<Token> expanded;
        if (!expand_tokens(substituted, &expanded, std::move(nested),
                           depth + 1))
          return false;
        for (Token& expanded_token : expanded) {
          expanded_token.span = token.span;
          out->push_back(std::move(expanded_token));
        }
        i = close_index;
        continue;
      }
    }

    out->push_back(token);
  }
  return true;
}

}  // namespace tetopath::osl::frontend
