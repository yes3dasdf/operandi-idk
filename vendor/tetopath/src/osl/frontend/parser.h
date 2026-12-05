// tetopath — OSL recursive-descent parser (design/65 §2, F1).
//
// The parser consumes the preprocessor's flat token stream and produces a
// source-shaped AST. It accepts the declarations and statements the library
// corpus uses, plus the constructs scheduled for F2/F3 (structs, arrays,
// compound assignment, nested functions); unsupported syntax is refused with a
// located `parse/*` diagnostic rather than skipped.
#pragma once

#include <vector>

#include "osl/frontend/ast.h"
#include "osl/frontend/lexer.h"
#include "osl/frontend/source.h"

namespace tetopath::osl::frontend {

class Parser {
 public:
  Parser(std::vector<Token> tokens, const SourceManager* sources,
         DiagnosticSink* diagnostics);

  bool parse(ast::Module* out);

 private:
  const Token& peek(std::size_t lookahead = 0) const;
  const Token& current() const { return peek(); }
  bool at_end() const;
  void advance();

  bool check_punct(const char* text) const;
  bool check_keyword(const char* text) const;
  bool match_punct(const char* text);
  bool match_keyword(const char* text);
  bool expect_punct(const char* text, const char* context);
  bool expect_identifier(std::string* name, const char* context);

  bool fail(const SourceSpan& span, const std::string& code,
            const std::string& message);

  bool parse_top_level(ast::Module* module);
  bool reject_unsupported_declaration();
  bool parse_struct(ast::Module* module);
  bool parse_function_or_shader(ast::Module* module, bool is_shader,
                                std::string shader_type);
  bool parse_function_rest(ast::Module* module, ast::FunctionDecl* function);
  bool parse_params(std::vector<ast::Param>* params);
  bool parse_metadata(std::string* metadata);

  bool parse_type(ast::Type* type);
  bool is_type_start() const;
  bool looks_like_declaration() const;
  bool parse_array_suffix(ast::Type* type);

  bool parse_block(std::vector<ast::Stmt>* body);
  bool parse_statement(ast::Stmt* statement);
  bool parse_local_declaration(ast::Stmt* statement);
  bool parse_for(ast::Stmt* statement);
  bool parse_if(ast::Stmt* statement);
  bool parse_while(ast::Stmt* statement);
  bool parse_do_while(ast::Stmt* statement);
  bool parse_return(ast::Stmt* statement);

  bool parse_expression(ast::Expr* expression);
  bool parse_assignment(ast::Expr* expression);
  bool parse_conditional(ast::Expr* expression);
  bool parse_binary(ast::Expr* expression, int minimum_precedence);
  bool parse_unary(ast::Expr* expression);
  bool parse_postfix(ast::Expr* expression);
  bool parse_primary(ast::Expr* expression);
  bool parse_init_list(ast::Expr* expression);

  static int binary_precedence(const std::string& op);
  static bool is_assignment_operator(const std::string& op);

  std::vector<Token> tokens_;
  const SourceManager* sources_ = nullptr;
  DiagnosticSink* diagnostics_ = nullptr;
  std::size_t position_ = 0;
  bool failed_ = false;
  // Recursion guards. A malformed source can nest parentheses, unary
  // operators, assignments, or statements without bound; refusing at a fixed
  // depth keeps the parser inside its stack budget (F7 robustness).
  int expression_depth_ = 0;
  int statement_depth_ = 0;
};

}  // namespace tetopath::osl::frontend
