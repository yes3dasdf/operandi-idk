// tetopath — OSL lexer (F1).
#include "osl/frontend/lexer.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>

namespace tetopath::osl::frontend {
namespace {

bool is_ident_start(char c) {
  return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool is_ident_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' ||
         c == '\v';
}

SourceLocation make_location(const SourceManager& sources, FileId file,
                             std::uint32_t offset, int line_delta) {
  SourceLocation location = sources.location(file, offset);
  if (line_delta != 0 && location.valid()) {
    const long long shifted =
        static_cast<long long>(location.line) + line_delta;
    location.line = shifted > 0 ? static_cast<std::uint32_t>(shifted) : 1;
  }
  return location;
}

SourceSpan make_span(const SourceManager& sources, FileId file,
                     std::uint32_t begin, std::uint32_t end, int line_delta) {
  SourceSpan span;
  span.begin = make_location(sources, file, begin, line_delta);
  span.end = make_location(sources, file, end, line_delta);
  return span;
}

void lex_error(DiagnosticSink* diagnostics, const SourceManager& sources,
               FileId file, std::uint32_t offset, int line_delta,
               const std::string& code, const std::string& message) {
  if (!diagnostics) return;
  diagnostics->error(make_span(sources, file, offset, offset, line_delta),
                     code, message);
}

const char* const kLongestPunct[] = {
    "<<=", ">>=", "[[", "]]", "++", "--", "+=", "-=", "*=", "/=", "%=", "&=",
    "|=",  "^=",  "==", "!=", "<=", ">=", "&&", "||", "<<", ">>", "->", "::",
};

}  // namespace

const char* token_kind_name(TokenKind kind) {
  switch (kind) {
    case TokenKind::kEnd: return "end";
    case TokenKind::kIdentifier: return "identifier";
    case TokenKind::kKeyword: return "keyword";
    case TokenKind::kNumber: return "number";
    case TokenKind::kString: return "string";
    case TokenKind::kPunct: return "punctuation";
  }
  return "end";
}

bool is_osl_keyword(std::string_view text) {
  static const char* const keywords[] = {
      "if",          "else",        "for",        "while",
      "do",          "return",      "break",      "continue",
      "struct",      "shader",      "surface",    "displacement",
      "volume",      "output",      "void",
      "int",         "float",       "color",      "point",
      "vector",      "normal",      "matrix",     "string",
      "closure",     "bool",        "true",       "false",
      "const",       "typedef",     "class",      "enum",
      "union",       "template",    "namespace",  "using",
  };
  for (const char* keyword : keywords) {
    if (text == keyword) return true;
  }
  return false;
}

const char* token_display(const Token& token) {
  if (token.kind == TokenKind::kEnd) return "<end of input>";
  return token.text.c_str();
}

bool strip_comments(std::string_view text, const SourceManager& sources,
                    FileId file, int line_delta, DiagnosticSink* diagnostics,
                    std::string* out) {
  out->assign(text);
  std::size_t i = 0;
  while (i < text.size()) {
    const char c = text[i];
    if (c == '"') {
      ++i;
      while (i < text.size() && text[i] != '"') {
        if (text[i] == '\\' && i + 1 < text.size()) ++i;
        ++i;
      }
      if (i < text.size()) ++i;
      continue;
    }
    if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
      while (i < text.size() && text[i] != '\n') {
        (*out)[i] = ' ';
        ++i;
      }
      continue;
    }
    if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
      const std::size_t begin = i;
      (*out)[i] = ' ';
      (*out)[i + 1] = ' ';
      i += 2;
      while (i + 1 < text.size() &&
             !(text[i] == '*' && text[i + 1] == '/')) {
        if (text[i] != '\n' && text[i] != '\r') (*out)[i] = ' ';
        ++i;
      }
      if (i + 1 >= text.size()) {
        lex_error(diagnostics, sources, file,
                  static_cast<std::uint32_t>(begin), line_delta,
                  "lex/unterminated-comment", "unterminated block comment");
        return false;
      }
      (*out)[i] = ' ';
      (*out)[i + 1] = ' ';
      i += 2;
      continue;
    }
    ++i;
  }
  return true;
}

bool tokenize(std::string_view text, const SourceManager& sources, FileId file,
              std::uint32_t base_offset, int line_delta,
              DiagnosticSink* diagnostics, std::vector<Token>* out) {
  out->clear();
  std::size_t i = 0;
  const auto offset_at = [&](std::size_t index) {
    return static_cast<std::uint32_t>(base_offset + index);
  };

  while (i < text.size()) {
    const char c = text[i];
    if (is_space(c)) {
      ++i;
      continue;
    }

    // Comments are normally removed by strip_comments; accept them here too so
    // macro bodies and unit tests can tokenize fragments directly.
    if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
      while (i < text.size() && text[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
      const std::size_t begin = i;
      i += 2;
      while (i + 1 < text.size() &&
             !(text[i] == '*' && text[i + 1] == '/')) {
        ++i;
      }
      if (i + 1 >= text.size()) {
        lex_error(diagnostics, sources, file,
                  static_cast<std::uint32_t>(begin), line_delta,
                  "lex/unterminated-comment", "unterminated block comment");
        return false;
      }
      i += 2;
      continue;
    }

    if (is_ident_start(c)) {
      const std::size_t begin = i;
      ++i;
      while (i < text.size() && is_ident_char(text[i])) ++i;
      Token token;
      token.text.assign(text.substr(begin, i - begin));
      token.kind = is_osl_keyword(token.text) ? TokenKind::kKeyword
                                              : TokenKind::kIdentifier;
      token.span = make_span(sources, file, offset_at(begin), offset_at(i),
                             line_delta);
      out->push_back(std::move(token));
      continue;
    }

    if (std::isdigit(static_cast<unsigned char>(c)) ||
        (c == '.' && i + 1 < text.size() &&
         std::isdigit(static_cast<unsigned char>(text[i + 1])))) {
      const std::size_t begin = i;
      bool is_float = false;
      if (c == '0' && i + 1 < text.size() &&
          (text[i + 1] == 'x' || text[i + 1] == 'X')) {
        i += 2;
        while (i < text.size() &&
               std::isxdigit(static_cast<unsigned char>(text[i])))
          ++i;
      } else {
        while (i < text.size() &&
               std::isdigit(static_cast<unsigned char>(text[i])))
          ++i;
        if (i < text.size() && text[i] == '.') {
          is_float = true;
          ++i;
          while (i < text.size() &&
                 std::isdigit(static_cast<unsigned char>(text[i])))
            ++i;
        }
        if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
          is_float = true;
          ++i;
          if (i < text.size() && (text[i] == '+' || text[i] == '-')) ++i;
          const std::size_t exponent_start = i;
          while (i < text.size() &&
                 std::isdigit(static_cast<unsigned char>(text[i])))
            ++i;
          if (i == exponent_start) {
            lex_error(diagnostics, sources, file, offset_at(begin),
                      line_delta, "lex/invalid-number",
                      "malformed exponent in number");
            return false;
          }
        }
        if (i < text.size() && (text[i] == 'f' || text[i] == 'F')) {
          is_float = true;
          ++i;
        }
      }
      if (i < text.size() && is_ident_char(text[i])) {
        lex_error(diagnostics, sources, file, offset_at(begin), line_delta,
                  "lex/invalid-number", "malformed numeric literal");
        return false;
      }

      Token token;
      token.kind = TokenKind::kNumber;
      token.text.assign(text.substr(begin, i - begin));
      token.span = make_span(sources, file, offset_at(begin), offset_at(i),
                             line_delta);
      token.is_float = is_float;
      if (is_float) {
        token.float_value = std::strtod(token.text.c_str(), nullptr);
      } else {
        errno = 0;
        token.int_value =
            std::strtoll(token.text.c_str(), nullptr, 0);
        if (errno == ERANGE) {
          lex_error(diagnostics, sources, file, offset_at(begin), line_delta,
                    "lex/invalid-number", "integer literal out of range");
          return false;
        }
      }
      out->push_back(std::move(token));
      continue;
    }

    if (c == '"') {
      const std::size_t begin = i;
      ++i;
      std::string decoded;
      while (i < text.size() && text[i] != '"') {
        if (text[i] == '\\' && i + 1 < text.size()) {
          const char escaped = text[i + 1];
          switch (escaped) {
            case 'n': decoded.push_back('\n'); break;
            case 't': decoded.push_back('\t'); break;
            case 'r': decoded.push_back('\r'); break;
            case 'b': decoded.push_back('\b'); break;
            case 'f': decoded.push_back('\f'); break;
            case 'v': decoded.push_back('\v'); break;
            case '0': decoded.push_back('\0'); break;
            case '\\': decoded.push_back('\\'); break;
            case '"': decoded.push_back('"'); break;
            case '\'': decoded.push_back('\''); break;
            default: decoded.push_back(escaped); break;
          }
          i += 2;
          continue;
        }
        if (text[i] == '\n') {
          lex_error(diagnostics, sources, file, offset_at(begin), line_delta,
                    "lex/unterminated-string",
                    "string literal contains an unescaped newline");
          return false;
        }
        decoded.push_back(text[i]);
        ++i;
      }
      if (i >= text.size()) {
        lex_error(diagnostics, sources, file, offset_at(begin), line_delta,
                  "lex/unterminated-string", "unterminated string literal");
        return false;
      }
      ++i;  // closing quote
      Token token;
      token.kind = TokenKind::kString;
      token.text = std::move(decoded);
      token.span = make_span(sources, file, offset_at(begin), offset_at(i),
                             line_delta);
      out->push_back(std::move(token));
      continue;
    }

    // Longest-match punctuation.
    bool matched = false;
    for (const char* punct : kLongestPunct) {
      const std::size_t length = std::strlen(punct);
      if (i + length <= text.size() &&
          text.compare(i, length, punct) == 0) {
        Token token;
        token.kind = TokenKind::kPunct;
        token.text = punct;
        token.span =
            make_span(sources, file, offset_at(i), offset_at(i + length),
                      line_delta);
        out->push_back(std::move(token));
        i += length;
        matched = true;
        break;
      }
    }
    if (matched) continue;

    static const char kSinglePunct[] = "(){}[];,.:?+-*/%&|^~!=<>";
    if (std::strchr(kSinglePunct, c) != nullptr) {
      Token token;
      token.kind = TokenKind::kPunct;
      token.text.assign(1, c);
      token.span = make_span(sources, file, offset_at(i), offset_at(i + 1),
                             line_delta);
      out->push_back(std::move(token));
      ++i;
      continue;
    }

    lex_error(diagnostics, sources, file, offset_at(i), line_delta,
              "lex/invalid-character",
              std::string("unexpected character '") + c + "'");
    return false;
  }

  Token end;
  end.kind = TokenKind::kEnd;
  end.span = make_span(sources, file, offset_at(text.size()),
                       offset_at(text.size()), line_delta);
  out->push_back(std::move(end));
  return true;
}

}  // namespace tetopath::osl::frontend
