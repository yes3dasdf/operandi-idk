// tetopath — OSL lexer (design/65 §2, F1).
//
// Tokenization is deliberately independent of the parser and the IR. The
// preprocessor drives it one logical line at a time so a parse diagnostic can
// still name the exact file/line/column of the construct.
//
// OSL 1.15 lexical rules covered here: identifiers/keywords, decimal and hex
// integers, floats, string literals with escapes, line/block comments, and the
// operator/punctuation set used by the library sources. Unsupported lexical
// forms (character literals, raw strings, preprocessor paste tokens) are
// refused by name rather than guessed.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "osl/frontend/source.h"

namespace tetopath::osl::frontend {

enum class TokenKind {
  kEnd,
  kIdentifier,
  kKeyword,
  kNumber,
  kString,
  kPunct,
};

struct Token {
  TokenKind kind = TokenKind::kEnd;
  std::string text;  // spelling; for strings, the decoded value
  SourceSpan span;

  bool is_float = false;
  long long int_value = 0;
  double float_value = 0.0;

  bool is_punct(const char* spelling) const {
    return kind == TokenKind::kPunct && text == spelling;
  }
  bool is_keyword(const char* spelling) const {
    return kind == TokenKind::kKeyword && text == spelling;
  }
  bool is_identifier(const char* spelling) const {
    return kind == TokenKind::kIdentifier && text == spelling;
  }
};

const char* token_kind_name(TokenKind kind);
bool is_osl_keyword(std::string_view text);
const char* token_display(const Token& token);

// Tokenize `text`, which must start at `base_offset` in `file`. `line_delta`
// shifts reported line numbers for `#line` directives. Appends a synthetic
// kEnd token. Returns false and reports a located diagnostic on lexical error.
bool tokenize(std::string_view text, const SourceManager& sources, FileId file,
              std::uint32_t base_offset, int line_delta,
              DiagnosticSink* diagnostics, std::vector<Token>* out);

// Replace `//` and `/* ... */` comments with spaces while preserving every
// byte and newline. String literals are copied untouched, so offsets and
// columns remain those of the original file. Returns false on an unterminated
// block comment.
bool strip_comments(std::string_view text, const SourceManager& sources,
                    FileId file, int line_delta, DiagnosticSink* diagnostics,
                    std::string* out);

}  // namespace tetopath::osl::frontend
