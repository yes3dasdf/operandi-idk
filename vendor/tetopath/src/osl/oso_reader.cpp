// tetopath — .oso reader implementation (docs/design/29 §2, O0).
#include "osl/oso_reader.h"

#include <cerrno>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace tetopath::osl {
namespace {

// ---------------------------------------------------------------------------
// Opcode vocabulary.
//
// The operator/control names come from OSL 1.15's codegen (`add`, `if`, ...);
// the function names are the declarations in stdosl.h plus the builtin table
// in typecheck.cpp. Names are interface facts, not vendor code. Keep this list
// sorted enough to read; `is_known_opcode` is a linear scan because the list is
// small and only runs at load time.
// ---------------------------------------------------------------------------
const char* const kKnownOpcodes[] = {
    // Structural / control.
    "for", "while", "dowhile", "loop_begin", "loop_end", "break", "continue",
    "if", "goto", "goto_if", "goto_loop", "return", "end", "assign", "compref",
    "aref", "aassign", "arraycopy", "compassign", "mxcompassign", "mxcompref",
    "functioncall", "useparam",
    // Arithmetic, comparison, and bit operations.
    "add", "sub", "mul", "div", "mod", "neg", "not", "compl", "bitand",
    "bitor", "xor", "and", "or", "shl", "shr", "eq", "neq", "gt", "ge", "lt",
    "le",
    // Constructors.
    "closure", "color", "point", "vector", "normal", "matrix",
    // stdosl.h functions.
    "Dx", "Dy", "Dz", "aastep", "abs", "acos", "anisotropic_vdf",
    "artistic_ior", "asin", "atan", "atan2", "backfacing", "background",
    "blackbody", "burley_diffuse_bsdf", "cbrt", "ceil", "chiang_hair_bsdf",
    "clamp", "concat", "conductor_bsdf", "cos", "cosh", "cross", "debug",
    "degrees", "determinant", "dielectric_bsdf", "diffuse", "distance", "dot",
    "draw_string", "emission", "endswith", "erf", "erfc", "exp", "exp2",
    "expm1", "fabs", "faceforward", "filterwidth", "floor", "fmod", "fresnel",
    "generalized_schlick_bsdf", "getattribute", "getchar", "getmatrix", "hash",
    "holdout", "hypot", "inversesqrt", "iscameraray", "isdiffuseray",
    "isfinite", "isglossyray", "isinf", "isnan", "isshadowray", "layer",
    "length", "linearstep", "log", "log10", "log2", "logb", "luminance", "max",
    "medium_vdf", "microfacet", "min", "mix", "mod", "modp", "name",
    "normalize", "oren_nayar", "oren_nayar_diffuse_bsdf", "phong", "pow",
    "radians", "rampup", "raytype", "reflect", "reflection", "refract",
    "refraction", "rotate", "round", "select", "sheen_bsdf", "sign", "sin",
    "sincos", "sinh", "smooth_linearstep", "smoothstep", "sqr", "sqrt",
    "startswith", "step", "stof", "stoi", "strlen", "substr", "subsurface",
    "subsurface_bssrdf", "tan", "tanh", "transform", "transformc", "transformn",
    "transformu", "transformv",
    "translucent", "translucent_bsdf", "transparent", "transparent_bsdf",
    "transpose", "trunc", "uniform_edf", "ward", "wavelength_color", "wireframe",
    // Builtins declared outside stdosl.h.
    "area", "arraylength", "bump", "calculatenormal", "dict_find", "dict_next",
    "dict_value", "displace", "environment", "error", "exit", "format",
    "cellnoise", "fprintf", "gabornoise", "gaborpnoise", "genericnoise",
    "genericpnoise", "getmessage", "gettextureinfo", "hashnoise",
    "isconnected", "isconstant", "noise", "pcellnoise", "phashnoise", "pnoise",
    "pointcloud_get", "pointcloud_search", "pointcloud_write", "printf",
    "psnoise", "random", "regex_match", "regex_search", "setmessage",
    "simplexnoise", "snoise", "spline", "splineinverse", "split",
    "surfacearea", "texture", "texture3d", "trace", "usimplexnoise",
    "warning",
};

bool is_ident_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$' ||
         c == '.';
}

bool is_punct(char c) {
  return c == '[' || c == ']' || c == '{' || c == '}' || c == ':' ||
         c == ',';
}

std::string unescape(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] != '\\' || i + 1 >= in.size()) {
      out.push_back(in[i]);
      continue;
    }
    const char c = in[++i];
    switch (c) {
      case 'n': out.push_back('\n'); break;
      case 't': out.push_back('\t'); break;
      case 'r': out.push_back('\r'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'v': out.push_back('\v'); break;
      case '\\': out.push_back('\\'); break;
      case '"': out.push_back('"'); break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

std::string escape_string(const std::string& in) {
  std::string out;
  out.reserve(in.size() + 2);
  out.push_back('"');
  for (char c : in) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '"': out += "\\\""; break;
      case '\n': out += "\\n"; break;
      case '\t': out += "\\t"; break;
      case '\r': out += "\\r"; break;
      default: out.push_back(c); break;
    }
  }
  out.push_back('"');
  return out;
}

struct Token {
  enum class Kind { kIdent, kInt, kFloat, kString, kHint, kPunct } kind =
      Kind::kIdent;
  std::string text;
  long long integer = 0;
  double number = 0.0;
};

// Strip a `#` comment while respecting quoted strings (a filename hint may
// contain '#'). The OSL lexer skips comments anywhere outside a string.
std::string strip_comment(const std::string& line) {
  bool in_string = false;
  bool escaped = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (c == '\\') {
        escaped = true;
      } else if (c == '"') {
        in_string = false;
      }
    } else if (c == '"') {
      in_string = true;
    } else if (c == '#') {
      return line.substr(0, i);
    }
  }
  return line;
}

// Tokenize one .oso line. Hints are kept whole (`%read{20,30}`), strings are
// unescaped, and numbers are classified as int/float.
bool tokenize(const std::string& raw_line, std::vector<Token>* out,
              std::string* err) {
  const std::string line = strip_comment(raw_line);
  size_t i = 0;
  while (i < line.size()) {
    const char c = line[i];
    if (std::isspace(static_cast<unsigned char>(c))) {
      ++i;
      continue;
    }
    if (c == '%') {
      // %name or %name{...}; braces may contain quoted strings.
      size_t start = i++;
      while (i < line.size() && is_ident_char(line[i])) ++i;
      if (i < line.size() && line[i] == '{') {
        int depth = 0;
        bool in_string = false;
        bool escaped = false;
        for (; i < line.size(); ++i) {
          const char ch = line[i];
          if (in_string) {
            if (escaped) {
              escaped = false;
            } else if (ch == '\\') {
              escaped = true;
            } else if (ch == '"') {
              in_string = false;
            }
          } else if (ch == '"') {
            in_string = true;
          } else if (ch == '{') {
            ++depth;
          } else if (ch == '}') {
            --depth;
            if (depth == 0) {
              ++i;
              break;
            }
          }
        }
        if (depth != 0) {
          *err = "unterminated hint";
          return false;
        }
      }
      Token t;
      t.kind = Token::Kind::kHint;
      t.text = line.substr(start, i - start);
      out->push_back(std::move(t));
      continue;
    }
    if (c == '"') {
      ++i;
      bool escaped = false;
      bool closed = false;
      std::string value;
      for (; i < line.size(); ++i) {
        const char ch = line[i];
        if (escaped) {
          value.push_back('\\');
          value.push_back(ch);
          escaped = false;
        } else if (ch == '\\') {
          escaped = true;
        } else if (ch == '"') {
          ++i;
          closed = true;
          break;
        } else {
          value.push_back(ch);
        }
      }
      if (!closed) {
        *err = "unterminated string";
        return false;
      }
      Token t;
      t.kind = Token::Kind::kString;
      t.text = unescape(value);
      out->push_back(std::move(t));
      continue;
    }
    if (is_punct(c)) {
      Token t;
      t.kind = Token::Kind::kPunct;
      t.text.assign(1, c);
      out->push_back(std::move(t));
      ++i;
      continue;
    }
    // A word: number or identifier. Stop at whitespace, punctuation, quote, or
    // hint marker. A leading sign belongs to a number.
    size_t start = i;
    if ((c == '-' || c == '+') && i + 1 < line.size() &&
        (std::isdigit(static_cast<unsigned char>(line[i + 1])) ||
         line[i + 1] == '.')) {
      ++i;
    }
    while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i])) &&
           !is_punct(line[i]) && line[i] != '"' && line[i] != '%') {
      ++i;
    }
    const std::string word = line.substr(start, i - start);
    if (word.empty()) {
      *err = "unexpected character";
      return false;
    }
    Token t;
    t.text = word;
    // Integer: optional sign + digits only.
    bool is_int = true;
    size_t digit_start = (word[0] == '-' || word[0] == '+') ? 1 : 0;
    if (digit_start >= word.size()) is_int = false;
    for (size_t k = digit_start; is_int && k < word.size(); ++k)
      if (!std::isdigit(static_cast<unsigned char>(word[k]))) is_int = false;
    if (is_int) {
      t.kind = Token::Kind::kInt;
      t.integer = std::strtoll(word.c_str(), nullptr, 10);
    } else {
      // Float: digits with a '.' or exponent. strtod also accepts identifiers
      // as 0, so require a numeric first character or a leading sign + digit.
      const char first = word[0] == '-' || word[0] == '+' ? word[1] : word[0];
      if (std::isdigit(static_cast<unsigned char>(first)) ||
          (first == '.' && word.size() > 1 &&
           std::isdigit(static_cast<unsigned char>(word[2])))) {
        char* end = nullptr;
        errno = 0;
        const double value = std::strtod(word.c_str(), &end);
        if (end && *end == '\0' && end != word.c_str()) {
          t.kind = Token::Kind::kFloat;
          t.number = value;
        } else {
          t.kind = Token::Kind::kIdent;
        }
      } else {
        t.kind = Token::Kind::kIdent;
      }
    }
    out->push_back(std::move(t));
  }
  return true;
}

bool parse_hint(const Token& token, Hint* hint, std::string* err) {
  if (token.kind != Token::Kind::kHint || token.text.empty() ||
      token.text[0] != '%') {
    *err = "expected a hint";
    return false;
  }
  size_t pos = 1;
  while (pos < token.text.size() && is_ident_char(token.text[pos])) ++pos;
  hint->name = token.text.substr(1, pos - 1);
  if (hint->name.empty()) {
    *err = "empty hint name";
    return false;
  }
  if (pos < token.text.size() && token.text[pos] == '{') {
    const size_t end = token.text.rfind('}');
    if (end == std::string::npos || end < pos) {
      *err = "malformed hint " + token.text;
      return false;
    }
    hint->has_value = true;
    hint->value = token.text.substr(pos + 1, end - pos - 1);
  }
  return true;
}

bool hint_ints(const Hint& hint, int* a, int* b, std::string* err) {
  const std::string& v = hint.value;
  size_t comma = v.find(',');
  if (comma == std::string::npos) {
    *err = "hint %" + hint.name + " needs two integers";
    return false;
  }
  char* end = nullptr;
  const long long first = std::strtoll(v.c_str(), &end, 10);
  if (end == v.c_str()) {
    *err = "bad integer in %" + hint.name;
    return false;
  }
  const long long second = std::strtoll(v.c_str() + comma + 1, &end, 10);
  if (end == v.c_str() + comma + 1) {
    *err = "bad integer in %" + hint.name;
    return false;
  }
  *a = static_cast<int>(first);
  *b = static_cast<int>(second);
  return true;
}

bool hint_string(const Hint& hint, std::string* out, std::string* err) {
  const std::string& v = hint.value;
  if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
    *out = unescape(v.substr(1, v.size() - 2));
    return true;
  }
  *out = v;
  (void)err;
  return true;
}

bool hint_int(const Hint& hint, int* out, std::string* err) {
  if (hint.value.empty()) {
    *err = "hint %" + hint.name + " needs an integer";
    return false;
  }
  char* end = nullptr;
  const long long value = std::strtoll(hint.value.c_str(), &end, 10);
  if (end == hint.value.c_str()) {
    *err = "bad integer in %" + hint.name;
    return false;
  }
  *out = static_cast<int>(value);
  return true;
}

BaseType parse_base_type(const std::string& name) {
  if (name == "void") return BaseType::kVoid;
  if (name == "int") return BaseType::kInt;
  if (name == "float") return BaseType::kFloat;
  if (name == "color") return BaseType::kColor;
  if (name == "point") return BaseType::kPoint;
  if (name == "vector") return BaseType::kVector;
  if (name == "normal") return BaseType::kNormal;
  if (name == "matrix") return BaseType::kMatrix;
  if (name == "string") return BaseType::kString;
  return BaseType::kVoid;
}

std::string type_name(const TypeSpec& type) {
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

std::string hint_text(const Hint& hint) {
  std::string out = "%" + hint.name;
  if (hint.has_value) out += "{" + hint.value + "}";
  return out;
}

// Hints that carry source locations are machine-specific; omit them from the
// canonical form. The structural hints (read/write/argrw/line) are emitted as
// named fields instead.
bool is_location_hint(const std::string& name) {
  return name == "filename";
}

bool is_symbol_structural_hint(const std::string& name) {
  return name == "read" || name == "write" || name == "derivs";
}

bool is_instruction_structural_hint(const std::string& name) {
  return name == "line" || name == "argrw";
}

class Parser {
 public:
  Parser(Program* program, ParseError* error)
      : program_(program), error_(error) {}

  bool parse(const std::string& text) {
    std::istringstream stream(text);
    std::string raw;
    int line_no = 0;
    while (std::getline(stream, raw)) {
      ++line_no;
      if (!raw.empty() && raw.back() == '\r') raw.pop_back();
      if (!parse_line(raw, line_no)) return false;
      if (stopped_) break;
    }
    if (program_->spec.empty()) {
      return fail(0, "missing OpenShadingLanguage header");
    }
    if (program_->name.empty()) {
      return fail(0, "missing shader declaration");
    }
    if (program_->instructions.empty()) {
      return fail(0, "missing code section");
    }
    return true;
  }

 private:
  bool fail(int line, const std::string& message) {
    if (error_) {
      error_->line = line;
      error_->message = message;
    }
    return false;
  }

  bool parse_line(const std::string& raw, int line_no) {
    // The OSL lexer skips the remainder of the file after this marker.
    size_t first = raw.find_first_not_of(" \t\r");
    if (first != std::string::npos &&
        raw.compare(first, 19, "%preprocessed_source") == 0) {
      stopped_ = true;
      return true;
    }
    std::vector<Token> tokens;
    std::string token_error;
    if (!tokenize(raw, &tokens, &token_error)) {
      return fail(line_no, token_error);
    }
    if (tokens.empty()) return true;

    // Header: <spec> <version float>.
    if (program_->spec.empty()) {
      if (tokens.size() < 2 || tokens[0].kind != Token::Kind::kIdent ||
          (tokens[1].kind != Token::Kind::kFloat &&
           tokens[1].kind != Token::Kind::kInt)) {
        return fail(line_no, "expected OpenShadingLanguage <version>");
      }
      program_->spec = tokens[0].text;
      const double version =
          tokens[1].kind == Token::Kind::kFloat
              ? tokens[1].number
              : static_cast<double>(tokens[1].integer);
      program_->version_major = static_cast<int>(version);
      program_->version_minor =
          static_cast<int>(100.0 * (version - program_->version_major) + 0.5);
      return true;
    }

    // Shader declaration: <type> <name> [hints].
    if (program_->name.empty()) {
      if (tokens.size() < 2 || tokens[0].kind != Token::Kind::kIdent ||
          tokens[1].kind != Token::Kind::kIdent) {
        return fail(line_no, "expected shader <type> <name>");
      }
      program_->shader_type = tokens[0].text;
      program_->name = tokens[1].text;
      return true;
    }

    // Code marker.
    if (tokens[0].kind == Token::Kind::kIdent && tokens[0].text == "code") {
      if (tokens.size() < 2 || tokens[1].kind != Token::Kind::kIdent) {
        return fail(line_no, "expected code <name>");
      }
      section_ = tokens[1].text;
      program_->sections.push_back(section_);
      in_code_ = true;
      return true;
    }

    // Symbol table.
    if (!in_code_ && tokens[0].kind == Token::Kind::kIdent) {
      SymbolKind kind;
      if (!parse_symbol_kind(tokens[0].text, &kind)) {
        return fail(line_no, "unexpected symbol kind '" + tokens[0].text + "'");
      }
      return parse_symbol(tokens, line_no, kind);
    }

    // Instruction.
    if (!in_code_) {
      return fail(line_no, "instruction before code marker");
    }
    return parse_instruction(tokens, line_no);
  }

  bool parse_symbol_kind(const std::string& text, SymbolKind* kind) {
    if (text == "param") {
      *kind = SymbolKind::kParam;
      return true;
    }
    if (text == "oparam") {
      *kind = SymbolKind::kOutputParam;
      return true;
    }
    if (text == "global") {
      *kind = SymbolKind::kGlobal;
      return true;
    }
    if (text == "local") {
      *kind = SymbolKind::kLocal;
      return true;
    }
    if (text == "temp") {
      *kind = SymbolKind::kTemp;
      return true;
    }
    if (text == "const") {
      *kind = SymbolKind::kConst;
      return true;
    }
    return false;
  }

  bool parse_type(const std::vector<Token>& tokens, size_t* index,
                  TypeSpec* type, int line_no) {
    size_t i = *index;
    type->closure = false;
    if (i < tokens.size() && tokens[i].kind == Token::Kind::kIdent &&
        tokens[i].text == "closure") {
      type->closure = true;
      ++i;
    }
    if (i >= tokens.size() || tokens[i].kind != Token::Kind::kIdent) {
      return fail(line_no, "expected a type");
    }
    if (tokens[i].text == "struct") {
      ++i;
      if (i >= tokens.size() || tokens[i].kind != Token::Kind::kIdent) {
        return fail(line_no, "expected a struct name");
      }
      type->base = BaseType::kStruct;
      type->struct_name = tokens[i].text;
      ++i;
    } else {
      type->base = parse_base_type(tokens[i].text);
      if (type->base == BaseType::kVoid && tokens[i].text != "void") {
        return fail(line_no, "unknown type '" + tokens[i].text + "'");
      }
      ++i;
    }
    if (i < tokens.size() && tokens[i].kind == Token::Kind::kPunct &&
        tokens[i].text == "[") {
      ++i;
      if (i < tokens.size() && tokens[i].kind == Token::Kind::kPunct &&
          tokens[i].text == "]") {
        type->array_len = -1;
        ++i;
      } else if (i < tokens.size() && tokens[i].kind == Token::Kind::kInt) {
        type->array_len = static_cast<int>(tokens[i].integer);
        ++i;
        if (i >= tokens.size() || tokens[i].kind != Token::Kind::kPunct ||
            tokens[i].text != "]") {
          return fail(line_no, "expected ']' after array length");
        }
        ++i;
      } else {
        return fail(line_no, "expected an array length");
      }
    }
    *index = i;
    return true;
  }

  bool parse_symbol(const std::vector<Token>& tokens, int line_no,
                    SymbolKind kind) {
    Symbol symbol;
    symbol.kind = kind;
    size_t i = 1;
    if (!parse_type(tokens, &i, &symbol.type, line_no)) return false;
    if (i >= tokens.size() || tokens[i].kind != Token::Kind::kIdent) {
      return fail(line_no, "expected a symbol name");
    }
    symbol.name = tokens[i].text;
    ++i;
    for (; i < tokens.size(); ++i) {
      const Token& token = tokens[i];
      if (token.kind == Token::Kind::kHint) {
        Hint hint;
        std::string hint_error;
        if (!parse_hint(token, &hint, &hint_error)) {
          return fail(line_no, hint_error);
        }
        if (hint.name == "read") {
          if (!hint_ints(hint, &symbol.read_first, &symbol.read_last,
                         &hint_error)) {
            return fail(line_no, hint_error);
          }
          symbol.has_read = true;
        } else if (hint.name == "write") {
          if (!hint_ints(hint, &symbol.write_first, &symbol.write_last,
                         &hint_error)) {
            return fail(line_no, hint_error);
          }
          symbol.has_write = true;
        } else if (hint.name == "derivs") {
          symbol.has_derivs = true;
        }
        symbol.hints.push_back(std::move(hint));
        continue;
      }
      if (token.kind == Token::Kind::kInt) {
        DefaultValue value;
        value.kind = DefaultValue::Kind::kInt;
        value.text = token.text;
        symbol.defaults.push_back(std::move(value));
        continue;
      }
      if (token.kind == Token::Kind::kFloat) {
        DefaultValue value;
        value.kind = DefaultValue::Kind::kFloat;
        value.text = token.text;
        symbol.defaults.push_back(std::move(value));
        continue;
      }
      if (token.kind == Token::Kind::kString) {
        DefaultValue value;
        value.kind = DefaultValue::Kind::kString;
        value.text = token.text;
        symbol.defaults.push_back(std::move(value));
        continue;
      }
      return fail(line_no, "unexpected token '" + token.text + "' in symbol");
    }
    program_->symbols.push_back(std::move(symbol));
    return true;
  }

  bool parse_instruction(const std::vector<Token>& tokens, int line_no) {
    Instruction instruction;
    instruction.section = section_;
    size_t i = 0;
    if (tokens.size() >= 2 && tokens[0].kind == Token::Kind::kInt &&
        tokens[1].kind == Token::Kind::kPunct && tokens[1].text == ":") {
      instruction.label = static_cast<int>(tokens[0].integer);
      i = 2;
    }
    if (i >= tokens.size() || tokens[i].kind != Token::Kind::kIdent) {
      return fail(line_no, "expected an opcode");
    }
    instruction.op = tokens[i].text;
    ++i;
    if (!is_known_opcode(instruction.op)) {
      return fail(line_no, "unknown opcode '" + instruction.op + "'");
    }
    for (; i < tokens.size(); ++i) {
      const Token& token = tokens[i];
      if (token.kind == Token::Kind::kHint) {
        Hint hint;
        std::string hint_error;
        if (!parse_hint(token, &hint, &hint_error)) {
          return fail(line_no, hint_error);
        }
        if (hint.name == "line") {
          if (!hint_int(hint, &instruction.line, &hint_error)) {
            return fail(line_no, hint_error);
          }
        } else if (hint.name == "argrw") {
          if (!hint_string(hint, &instruction.argrw, &hint_error)) {
            return fail(line_no, hint_error);
          }
        }
        instruction.hints.push_back(std::move(hint));
        continue;
      }
      if (token.kind == Token::Kind::kInt) {
        instruction.jumps.push_back(static_cast<int>(token.integer));
        continue;
      }
      if (token.kind == Token::Kind::kIdent) {
        instruction.args.push_back(token.text);
        continue;
      }
      return fail(line_no, "unexpected token '" + token.text + "' in instruction");
    }
    program_->instructions.push_back(std::move(instruction));
    return true;
  }

  Program* program_;
  ParseError* error_;
  bool in_code_ = false;
  bool stopped_ = false;
  std::string section_;
};

}  // namespace

const char* symbol_kind_name(SymbolKind kind) {
  switch (kind) {
    case SymbolKind::kParam: return "param";
    case SymbolKind::kOutputParam: return "oparam";
    case SymbolKind::kGlobal: return "global";
    case SymbolKind::kLocal: return "local";
    case SymbolKind::kTemp: return "temp";
    case SymbolKind::kConst: return "const";
  }
  return "unknown";
}

const char* base_type_name(BaseType type) {
  switch (type) {
    case BaseType::kVoid: return "void";
    case BaseType::kInt: return "int";
    case BaseType::kFloat: return "float";
    case BaseType::kColor: return "color";
    case BaseType::kPoint: return "point";
    case BaseType::kVector: return "vector";
    case BaseType::kNormal: return "normal";
    case BaseType::kMatrix: return "matrix";
    case BaseType::kString: return "string";
    case BaseType::kClosure: return "closure";
    case BaseType::kStruct: return "struct";
  }
  return "unknown";
}

bool is_known_opcode(const std::string& op) {
  for (const char* known : kKnownOpcodes)
    if (op == known) return true;
  return false;
}

bool parse_oso(const std::string& text, Program* out, ParseError* err) {
  if (!out) return false;
  *out = Program();
  ParseError local;
  Parser parser(out, err ? err : &local);
  return parser.parse(text);
}

bool parse_oso_file(const std::string& path, Program* out, ParseError* err) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    if (err) {
      err->line = 0;
      err->message = "cannot open '" + path + "'";
    }
    return false;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  return parse_oso(buffer.str(), out, err);
}

std::string canonical_dump(const Program& program) {
  // The canonical form is itself valid `.oso` text (minus machine-specific
  // `%filename` hints), so `parse_oso(canonical_dump(p))` reproduces `p` and
  // the hash is a statement about the parser, not just the printer.
  std::ostringstream out;
  out << program.spec << ' ' << program.version_major << '.'
      << (program.version_minor < 10 ? "0" : "") << program.version_minor
      << '\n';
  out << program.shader_type << ' ' << program.name << '\n';

  for (const Symbol& symbol : program.symbols) {
    out << symbol_kind_name(symbol.kind) << ' ' << type_name(symbol.type) << ' '
        << symbol.name;
    for (size_t i = 0; i < symbol.defaults.size(); ++i) {
      const DefaultValue& value = symbol.defaults[i];
      out << ' ';
      if (value.kind == DefaultValue::Kind::kString)
        out << escape_string(value.text);
      else
        out << value.text;
    }
    if (symbol.has_read) {
      out << " %read{" << symbol.read_first << ',' << symbol.read_last << '}';
    }
    if (symbol.has_write) {
      out << " %write{" << symbol.write_first << ',' << symbol.write_last
          << '}';
    }
    if (symbol.has_derivs) out << " %derivs";
    for (const Hint& hint : symbol.hints) {
      if (is_location_hint(hint.name) || is_symbol_structural_hint(hint.name))
        continue;
      out << ' ' << hint_text(hint);
    }
    out << '\n';
  }

  std::string current_section;
  for (const Instruction& instruction : program.instructions) {
    if (instruction.section != current_section) {
      current_section = instruction.section;
      out << "code " << current_section << '\n';
    }
    if (instruction.label >= 0) out << instruction.label << ": ";
    out << instruction.op;
    for (const std::string& arg : instruction.args) out << ' ' << arg;
    for (int jump : instruction.jumps) out << ' ' << jump;
    if (instruction.line > 0) out << " %line{" << instruction.line << '}';
    if (!instruction.argrw.empty())
      out << " %argrw{" << escape_string(instruction.argrw) << '}';
    for (const Hint& hint : instruction.hints) {
      if (is_location_hint(hint.name) ||
          is_instruction_structural_hint(hint.name))
        continue;
      out << ' ' << hint_text(hint);
    }
    out << '\n';
  }
  // Keep the op count in the canonical text without making it an instruction.
  out << "# ops " << program.instructions.size() << '\n';
  return out.str();
}

uint64_t canonical_hash(const Program& program) {
  const std::string dump = canonical_dump(program);
  uint64_t hash = 1469598103934665603ull;  // FNV offset basis
  for (unsigned char c : dump) {
    hash ^= c;
    hash *= 1099511628211ull;  // FNV prime
  }
  return hash;
}

}  // namespace tetopath::osl
