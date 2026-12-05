// tetopath — OSL recursive-descent parser (F1).
#include "osl/frontend/parser.h"

#include <utility>

namespace tetopath::osl::frontend {
namespace {

bool is_type_keyword(const std::string& text) {
  return text == "void" || text == "bool" || text == "int" || text == "float" ||
         text == "color" || text == "point" || text == "vector" ||
         text == "normal" || text == "matrix" || text == "string" ||
         text == "closure";
}

// Shader-type keywords are only reserved at the start of a shader
// declaration. OSL accepts them as ordinary identifiers elsewhere (the
// committed mandelbulb fixture has an output parameter named `surface`).
bool is_soft_keyword(const std::string& text) {
  return text == "shader" || text == "surface" || text == "displacement" ||
         text == "volume";
}

ast::TypeKind kind_for_keyword(const std::string& text) {
  if (text == "void") return ast::TypeKind::kVoid;
  if (text == "bool") return ast::TypeKind::kBool;
  if (text == "int") return ast::TypeKind::kInt;
  if (text == "float") return ast::TypeKind::kFloat;
  if (text == "color") return ast::TypeKind::kColor;
  if (text == "point") return ast::TypeKind::kPoint;
  if (text == "vector") return ast::TypeKind::kVector;
  if (text == "normal") return ast::TypeKind::kNormal;
  if (text == "matrix") return ast::TypeKind::kMatrix;
  if (text == "string") return ast::TypeKind::kString;
  if (text == "closure") return ast::TypeKind::kClosure;
  return ast::TypeKind::kUnknown;
}

SourceSpan join_span(const SourceSpan& begin, const SourceSpan& end) {
  SourceSpan span;
  span.begin = begin.begin;
  span.end = end.end;
  return span;
}

// F7 robustness: a malformed source must refuse, not exhaust the stack. The
// limits leave ample room for real shaders (the library corpus nests far
// below them) while keeping pathological inputs bounded.
constexpr int kMaxExpressionDepth = 512;
constexpr int kMaxStatementDepth = 512;

struct DepthScope {
  int* depth;
  ~DepthScope() { --*depth; }
};

}  // namespace

Parser::Parser(std::vector<Token> tokens, const SourceManager* sources,
               DiagnosticSink* diagnostics)
    : tokens_(std::move(tokens)), sources_(sources), diagnostics_(diagnostics) {
  if (tokens_.empty()) {
    Token end;
    end.kind = TokenKind::kEnd;
    tokens_.push_back(std::move(end));
  }
}

const Token& Parser::peek(std::size_t lookahead) const {
  const std::size_t index = position_ + lookahead;
  if (index >= tokens_.size()) return tokens_.back();
  return tokens_[index];
}

bool Parser::at_end() const { return peek().kind == TokenKind::kEnd; }

void Parser::advance() {
  if (!at_end()) ++position_;
}

bool Parser::check_punct(const char* text) const {
  return current().is_punct(text);
}

bool Parser::check_keyword(const char* text) const {
  return current().is_keyword(text);
}

bool Parser::match_punct(const char* text) {
  if (!check_punct(text)) return false;
  advance();
  return true;
}

bool Parser::match_keyword(const char* text) {
  if (!check_keyword(text)) return false;
  advance();
  return true;
}

bool Parser::fail(const SourceSpan& span, const std::string& code,
                  const std::string& message) {
  if (!failed_ && diagnostics_) diagnostics_->error(span, code, message);
  failed_ = true;
  return false;
}

bool Parser::expect_punct(const char* text, const char* context) {
  if (match_punct(text)) return true;
  return fail(current().span, "parse/expected-token",
              std::string("expected '") + text + "' " + context + ", got '" +
                  token_display(current()) + "'");
}

bool Parser::expect_identifier(std::string* name, const char* context) {
  const bool identifier = current().kind == TokenKind::kIdentifier ||
                          (current().kind == TokenKind::kKeyword &&
                           is_soft_keyword(current().text));
  if (!identifier) {
    return fail(current().span, "parse/expected-identifier",
                std::string("expected an identifier ") + context + ", got '" +
                    token_display(current()) + "'");
  }
  *name = current().text;
  advance();
  return true;
}

bool Parser::parse(ast::Module* out) {
  if (!out) return false;
  failed_ = false;
  out->structs.clear();
  out->globals.clear();
  out->functions.clear();
  while (!at_end() && !failed_) {
    if (!parse_top_level(out)) break;
  }
  return !failed_;
}

bool Parser::parse_top_level(ast::Module* module) {
  if (check_keyword("struct")) return parse_struct(module);

  if (check_keyword("shader") || check_keyword("surface") ||
      check_keyword("displacement") || check_keyword("volume")) {
    const std::string shader_type = current().text;
    advance();
    return parse_function_or_shader(module, true, shader_type);
  }

  if (reject_unsupported_declaration()) return false;

  ast::Type type;
  if (!parse_type(&type)) return false;
  std::string name;
  if (!expect_identifier(&name, "in declaration")) return false;

  if (check_punct("(")) {
    ast::FunctionDecl function;
    function.return_type = type;
    function.name = name;
    function.span = current().span;
    return parse_function_rest(module, &function);
  }

  // Top-level variable declaration (global).
  while (true) {
    ast::VarDecl declaration;
    declaration.type = type;
    declaration.name = name;
    declaration.span = current().span;
    if (!parse_array_suffix(&declaration.type)) return false;
    if (match_punct("=")) {
      declaration.has_init = true;
      if (!parse_assignment(&declaration.init)) return false;
    }
    module->globals.push_back(std::move(declaration));
    if (!match_punct(",")) break;
    if (!expect_identifier(&name, "in global declaration")) return false;
  }
  return expect_punct(";", "after global declaration");
}

bool Parser::reject_unsupported_declaration() {
  if (current().kind != TokenKind::kKeyword) return false;
  const std::string& text = current().text;
  if (text != "typedef" && text != "class" && text != "enum" &&
      text != "union" && text != "template" && text != "namespace" &&
      text != "using") {
    return false;
  }
  fail(current().span, "parse/unsupported-declaration",
       text + " declarations are not supported by the OSL front end");
  return true;
}

bool Parser::parse_struct(ast::Module* module) {
  const SourceSpan begin = current().span;
  advance();  // struct
  ast::StructDecl declaration;
  if (!expect_identifier(&declaration.name, "after 'struct'")) return false;
  if (!expect_punct("{", "to open struct body")) return false;
  while (!check_punct("}") && !at_end()) {
    ast::StructField field;
    field.span = current().span;
    if (!parse_type(&field.type)) return false;
    if (!expect_identifier(&field.name, "in struct field")) return false;
    if (!parse_array_suffix(&field.type)) return false;
    if (!expect_punct(";", "after struct field")) return false;
    declaration.fields.push_back(std::move(field));
  }
  const SourceSpan end = current().span;
  if (!expect_punct("}", "to close struct body")) return false;
  match_punct(";");
  declaration.span = join_span(begin, end);
  module->structs.push_back(std::move(declaration));
  return true;
}

bool Parser::parse_function_or_shader(ast::Module* module, bool is_shader,
                                      std::string shader_type) {
  ast::FunctionDecl function;
  function.is_shader = is_shader;
  function.shader_type = std::move(shader_type);
  function.span = current().span;
  function.return_type.kind = ast::TypeKind::kVoid;
  if (!expect_identifier(&function.name, "after shader/function keyword"))
    return false;
  return parse_function_rest(module, &function);
}

bool Parser::parse_function_rest(ast::Module* module,
                                 ast::FunctionDecl* function) {
  if (!expect_punct("(", "before parameter list")) return false;
  if (!parse_params(&function->params)) return false;
  if (!expect_punct(")", "after parameter list")) return false;
  if (!parse_metadata(&function->metadata)) return false;

  if (match_punct(";")) {
    function->has_body = false;
    if (module) module->functions.push_back(std::move(*function));
    return true;
  }
  if (!check_punct("{")) {
    return fail(current().span, "parse/expected-token",
                std::string("expected '{' or ';' after function '") +
                    function->name + "', got '" + token_display(current()) +
                    "'");
  }
  function->has_body = true;
  if (!parse_block(&function->body)) return false;
  if (module) module->functions.push_back(std::move(*function));
  return true;
}

bool Parser::parse_params(std::vector<ast::Param>* params) {
  if (check_punct(")")) return true;
  while (true) {
    ast::Param parameter;
    parameter.span = current().span;
    if (match_keyword("output")) {
      parameter.is_output = true;
    }
    match_keyword("const");
    if (!parse_type(&parameter.type)) return false;
    if (!expect_identifier(&parameter.name, "in parameter declaration"))
      return false;
    if (!parse_array_suffix(&parameter.type)) return false;
    if (match_punct("=")) {
      parameter.has_default = true;
      if (!parse_assignment(&parameter.default_value)) return false;
    }
    if (!parse_metadata(&parameter.metadata)) return false;
    params->push_back(std::move(parameter));
    if (!match_punct(",")) break;
    if (check_punct(")")) break;  // tolerate a trailing comma
  }
  return true;
}

bool Parser::parse_metadata(std::string* metadata) {
  if (!(check_punct("[[") || (check_punct("[") && peek(1).is_punct("["))))
    return true;
  if (match_punct("[[") == false) {
    advance();
    advance();
  }
  std::string text;
  int nesting = 1;
  while (!at_end() && nesting > 0) {
    if (current().is_punct("]]")) {
      --nesting;
      advance();
      if (nesting == 0) break;
      text += "]] ";
      continue;
    }
    if (current().is_punct("[")) {
      ++nesting;
      text += "[ ";
      advance();
      continue;
    }
    text += current().text;
    text += ' ';
    advance();
  }
  if (nesting != 0)
    return fail(current().span, "parse/expected-token",
                "unterminated metadata block");
  while (!text.empty() && text.back() == ' ') text.pop_back();
  *metadata = std::move(text);
  return true;
}

bool Parser::parse_type(ast::Type* type) {
  *type = ast::Type{};
  if (current().kind != TokenKind::kKeyword &&
      current().kind != TokenKind::kIdentifier) {
    return fail(current().span, "parse/expected-type",
                "expected a type, got '" + std::string(token_display(current())) +
                    "'");
  }
  if (current().kind == TokenKind::kKeyword) {
    if (current().text == "closure") {
      type->kind = ast::TypeKind::kClosure;
      type->closure = true;
      type->name = "closure";
      advance();
      if (current().kind == TokenKind::kKeyword &&
          is_type_keyword(current().text) && current().text != "closure") {
        type->name += " " + current().text;
        advance();
      }
      return true;
    }
    if (current().text == "struct") {
      advance();
      type->kind = ast::TypeKind::kStruct;
      if (!expect_identifier(&type->name, "after 'struct'")) return false;
      return true;
    }
    if (!is_type_keyword(current().text)) {
      return fail(current().span, "parse/expected-type",
                  "expected a type, got '" + current().text + "'");
    }
    type->kind = kind_for_keyword(current().text);
    type->name = current().text;
    advance();
    return true;
  }

  // A bare identifier is a struct type name.
  type->kind = ast::TypeKind::kStruct;
  type->name = current().text;
  advance();
  return true;
}

bool Parser::is_type_start() const {
  if (current().kind == TokenKind::kKeyword)
    return is_type_keyword(current().text) || current().text == "struct";
  return current().kind == TokenKind::kIdentifier;
}

bool Parser::looks_like_declaration() const {
  if (check_keyword("const")) return true;
  if (current().kind == TokenKind::kKeyword &&
      is_type_keyword(current().text)) {
    if (current().text == "closure") {
      if (peek(1).kind == TokenKind::kKeyword &&
          is_type_keyword(peek(1).text)) {
        return peek(2).kind == TokenKind::kIdentifier;
      }
      return peek(1).kind == TokenKind::kIdentifier;
    }
    return peek(1).kind == TokenKind::kIdentifier;
  }
  if (current().kind == TokenKind::kIdentifier)
    return peek(1).kind == TokenKind::kIdentifier;
  return false;
}

bool Parser::parse_array_suffix(ast::Type* type) {
  if (!match_punct("[")) return true;
  if (match_punct("]")) {
    type->array_len = -1;
    return true;
  }
  if (current().kind != TokenKind::kNumber || current().is_float) {
    return fail(current().span, "parse/array-size",
                "array size must be an integer literal");
  }
  const long long size = current().int_value;
  if (size <= 0) {
    return fail(current().span, "parse/array-size",
                "array size must be positive");
  }
  type->array_len = static_cast<int>(size);
  advance();
  if (!expect_punct("]", "after array size")) return false;
  if (check_punct("[")) {
    return fail(current().span, "parse/multidimensional-array",
                "multidimensional arrays are not supported");
  }
  return true;
}

bool Parser::parse_block(std::vector<ast::Stmt>* body) {
  if (!expect_punct("{", "to open block")) return false;
  while (!check_punct("}") && !at_end()) {
    ast::Stmt statement;
    if (!parse_statement(&statement)) return false;
    body->push_back(std::move(statement));
  }
  return expect_punct("}", "to close block");
}

bool Parser::parse_statement(ast::Stmt* statement) {
  if (statement_depth_ >= kMaxStatementDepth)
    return fail(current().span, "parse/statement-depth",
                "statement nesting exceeds the front end limit of " +
                    std::to_string(kMaxStatementDepth));
  ++statement_depth_;
  DepthScope depth_scope{&statement_depth_};

  if (check_punct("{")) {
    statement->kind = ast::Stmt::Kind::kBlock;
    statement->span = current().span;
    return parse_block(&statement->body);
  }

  if (check_keyword("if")) {
    const SourceSpan begin = current().span;
    advance();
    statement->kind = ast::Stmt::Kind::kIf;
    statement->span = begin;
    if (!expect_punct("(", "after 'if'")) return false;
    if (!parse_expression(&statement->expr)) return false;
    if (!expect_punct(")", "after if condition")) return false;
    ast::Stmt then_statement;
    if (!parse_statement(&then_statement)) return false;
    statement->body.push_back(std::move(then_statement));
    if (match_keyword("else")) {
      ast::Stmt else_statement;
      if (!parse_statement(&else_statement)) return false;
      statement->else_body.push_back(std::move(else_statement));
    }
    return true;
  }

  if (check_keyword("for")) {
    const SourceSpan begin = current().span;
    advance();
    statement->kind = ast::Stmt::Kind::kFor;
    statement->span = begin;
    if (!expect_punct("(", "after 'for'")) return false;
    if (!check_punct(";")) {
      ast::Stmt init;
      if (looks_like_declaration()) {
        if (!parse_local_declaration(&init)) return false;
      } else {
        init.kind = ast::Stmt::Kind::kExpr;
        init.span = current().span;
        if (!parse_expression(&init.expr)) return false;
        if (!expect_punct(";", "after for-init expression")) return false;
      }
      statement->init.push_back(std::move(init));
    } else {
      advance();
    }
    if (!check_punct(";")) {
      if (!parse_expression(&statement->expr)) return false;
    }
    if (!expect_punct(";", "after for condition")) return false;
    if (!check_punct(")")) {
      if (!parse_expression(&statement->iter)) return false;
    }
    if (!expect_punct(")", "after for iteration")) return false;
    ast::Stmt loop_body;
    if (!parse_statement(&loop_body)) return false;
    statement->body.push_back(std::move(loop_body));
    return true;
  }

  if (check_keyword("while")) {
    const SourceSpan begin = current().span;
    advance();
    statement->kind = ast::Stmt::Kind::kWhile;
    statement->span = begin;
    if (!expect_punct("(", "after 'while'")) return false;
    if (!parse_expression(&statement->expr)) return false;
    if (!expect_punct(")", "after while condition")) return false;
    ast::Stmt loop_body;
    if (!parse_statement(&loop_body)) return false;
    statement->body.push_back(std::move(loop_body));
    return true;
  }

  if (check_keyword("do")) {
    const SourceSpan begin = current().span;
    advance();
    statement->kind = ast::Stmt::Kind::kDoWhile;
    statement->span = begin;
    ast::Stmt loop_body;
    if (!parse_statement(&loop_body)) return false;
    statement->body.push_back(std::move(loop_body));
    if (!match_keyword("while")) {
      return fail(current().span, "parse/expected-token",
                  "expected 'while' after do-body");
    }
    if (!expect_punct("(", "after 'while'")) return false;
    if (!parse_expression(&statement->expr)) return false;
    if (!expect_punct(")", "after do/while condition")) return false;
    return expect_punct(";", "after do/while");
  }

  if (check_keyword("return")) {
    const SourceSpan begin = current().span;
    advance();
    statement->kind = ast::Stmt::Kind::kReturn;
    statement->span = begin;
    if (!check_punct(";")) {
      if (!parse_expression(&statement->expr)) return false;
    }
    return expect_punct(";", "after return");
  }

  if (check_keyword("break")) {
    statement->kind = ast::Stmt::Kind::kBreak;
    statement->span = current().span;
    advance();
    return expect_punct(";", "after break");
  }

  if (check_keyword("continue")) {
    statement->kind = ast::Stmt::Kind::kContinue;
    statement->span = current().span;
    advance();
    return expect_punct(";", "after continue");
  }

  if (match_punct(";")) {
    statement->kind = ast::Stmt::Kind::kEmpty;
    return true;
  }

  if (reject_unsupported_declaration()) return false;

  if (looks_like_declaration()) {
    return parse_local_declaration(statement);
  }

  statement->kind = ast::Stmt::Kind::kExpr;
  statement->span = current().span;
  if (!parse_expression(&statement->expr)) return false;
  return expect_punct(";", "after expression statement");
}

bool Parser::parse_local_declaration(ast::Stmt* statement) {
  const SourceSpan begin = current().span;
  match_keyword("const");
  ast::Type base;
  if (!parse_type(&base)) return false;

  std::string first_name;
  if (!expect_identifier(&first_name, "in local declaration")) return false;

  // A nested function definition/declaration, e.g. the helper functions inside
  // ChPatterns' shader body.
  if (check_punct("(")) {
    ast::FunctionDecl function;
    function.return_type = base;
    function.name = first_name;
    function.span = begin;
    statement->kind = ast::Stmt::Kind::kFunction;
    statement->span = begin;
    if (!parse_function_rest(nullptr, &function)) return false;
    statement->function = std::move(function);
    return true;
  }

  statement->kind = ast::Stmt::Kind::kDecl;
  statement->span = begin;
  std::string name = first_name;
  while (true) {
    ast::VarDecl declaration;
    declaration.type = base;
    declaration.name = name;
    declaration.span = current().span;
    if (!parse_array_suffix(&declaration.type)) return false;
    if (match_punct("=")) {
      declaration.has_init = true;
      if (!parse_assignment(&declaration.init)) return false;
    }
    statement->declarations.push_back(std::move(declaration));
    if (!match_punct(",")) break;
    if (!expect_identifier(&name, "after ',' in declaration")) return false;
  }
  return expect_punct(";", "after local declaration");
}

bool Parser::parse_expression(ast::Expr* expression) {
  return parse_assignment(expression);
}

bool Parser::parse_assignment(ast::Expr* expression) {
  if (expression_depth_ >= kMaxExpressionDepth)
    return fail(current().span, "parse/expression-depth",
                "expression nesting exceeds the front end limit of " +
                    std::to_string(kMaxExpressionDepth));
  ++expression_depth_;
  DepthScope depth_scope{&expression_depth_};

  if (!parse_conditional(expression)) return false;
  if (current().kind != TokenKind::kPunct ||
      !is_assignment_operator(current().text)) {
    return true;
  }
  ast::Expr assignment;
  assignment.kind = ast::Expr::Kind::kBinary;
  assignment.span = expression->span;
  assignment.text = current().text;
  advance();
  ast::Expr right;
  if (!parse_assignment(&right)) return false;
  assignment.operands.push_back(std::move(*expression));
  assignment.operands.push_back(std::move(right));
  assignment.span = join_span(assignment.operands[0].span,
                              assignment.operands[1].span);
  *expression = std::move(assignment);
  return true;
}

bool Parser::parse_conditional(ast::Expr* expression) {
  if (!parse_binary(expression, 1)) return false;
  if (!match_punct("?")) return true;
  ast::Expr conditional;
  conditional.kind = ast::Expr::Kind::kTernary;
  conditional.span = expression->span;
  conditional.operands.push_back(std::move(*expression));
  ast::Expr then_expression;
  if (!parse_assignment(&then_expression)) return false;
  if (!expect_punct(":", "in conditional expression")) return false;
  ast::Expr else_expression;
  if (!parse_assignment(&else_expression)) return false;
  conditional.operands.push_back(std::move(then_expression));
  conditional.operands.push_back(std::move(else_expression));
  conditional.span = join_span(conditional.operands[0].span,
                               conditional.operands[2].span);
  *expression = std::move(conditional);
  return true;
}

bool Parser::parse_binary(ast::Expr* expression, int minimum_precedence) {
  if (!parse_unary(expression)) return false;
  while (current().kind == TokenKind::kPunct) {
    const int precedence = binary_precedence(current().text);
    if (precedence < minimum_precedence) break;
    const std::string op = current().text;
    advance();
    ast::Expr right;
    if (!parse_binary(&right, precedence + 1)) return false;
    ast::Expr binary;
    binary.kind = ast::Expr::Kind::kBinary;
    binary.text = op;
    binary.operands.push_back(std::move(*expression));
    binary.operands.push_back(std::move(right));
    binary.span = join_span(binary.operands[0].span, binary.operands[1].span);
    *expression = std::move(binary);
  }
  return true;
}

bool Parser::parse_unary(ast::Expr* expression) {
  if (expression_depth_ >= kMaxExpressionDepth)
    return fail(current().span, "parse/expression-depth",
                "expression nesting exceeds the front end limit of " +
                    std::to_string(kMaxExpressionDepth));
  ++expression_depth_;
  DepthScope depth_scope{&expression_depth_};

  if (current().kind == TokenKind::kPunct &&
      (current().text == "+" || current().text == "-" ||
       current().text == "!" || current().text == "~" ||
       current().text == "++" || current().text == "--")) {
    const SourceSpan begin = current().span;
    const std::string op = current().text;
    advance();
    ast::Expr operand;
    if (!parse_unary(&operand)) return false;
    ast::Expr unary;
    unary.kind = ast::Expr::Kind::kUnary;
    unary.text = op;
    unary.span = join_span(begin, operand.span);
    unary.operands.push_back(std::move(operand));
    *expression = std::move(unary);
    return true;
  }

  // C-style cast: `(int)x`, `(float)(i)`, `(vector) v`.
  if (check_punct("(") && peek(1).kind == TokenKind::kKeyword &&
      is_type_keyword(peek(1).text)) {
    const std::size_t saved = position_;
    const SourceSpan begin = current().span;
    advance();
    ast::Type type;
    if (parse_type(&type) && check_punct(")")) {
      advance();
      ast::Expr operand;
      if (!parse_unary(&operand)) return false;
      ast::Expr cast;
      cast.kind = ast::Expr::Kind::kCast;
      cast.type = type;
      cast.span = join_span(begin, operand.span);
      cast.operands.push_back(std::move(operand));
      *expression = std::move(cast);
      return true;
    }
    position_ = saved;
  }

  return parse_postfix(expression);
}

bool Parser::parse_postfix(ast::Expr* expression) {
  if (!parse_primary(expression)) return false;
  while (!failed_) {
    if (match_punct("(")) {
      ast::Expr call;
      call.kind = ast::Expr::Kind::kCall;
      call.span = expression->span;
      call.operands.push_back(std::move(*expression));
      if (!check_punct(")")) {
        while (true) {
          ast::Expr argument;
          if (!parse_assignment(&argument)) return false;
          call.args.push_back(std::move(argument));
          if (!match_punct(",")) break;
        }
      }
      if (!expect_punct(")", "after call arguments")) return false;
      if (!call.args.empty())
        call.span = join_span(call.span, call.args.back().span);
      *expression = std::move(call);
      continue;
    }
    if (match_punct("[")) {
      ast::Expr index;
      index.kind = ast::Expr::Kind::kIndex;
      index.span = expression->span;
      index.operands.push_back(std::move(*expression));
      ast::Expr subscript;
      if (!parse_expression(&subscript)) return false;
      if (!expect_punct("]", "after array index")) return false;
      index.span = join_span(index.span, subscript.span);
      index.operands.push_back(std::move(subscript));
      *expression = std::move(index);
      continue;
    }
    if (match_punct(".") || match_punct("->")) {
      ast::Expr member;
      member.kind = ast::Expr::Kind::kMember;
      member.span = expression->span;
      member.operands.push_back(std::move(*expression));
      if (!expect_identifier(&member.text, "after '.'")) return false;
      member.span = join_span(member.span, peek().span);
      *expression = std::move(member);
      continue;
    }
    if (check_punct("++") || check_punct("--")) {
      ast::Expr postfix;
      postfix.kind = ast::Expr::Kind::kUnary;
      postfix.text = current().text;
      postfix.postfix = true;
      postfix.span = join_span(expression->span, current().span);
      postfix.operands.push_back(std::move(*expression));
      advance();
      *expression = std::move(postfix);
      continue;
    }
    break;
  }
  return true;
}

bool Parser::parse_primary(ast::Expr* expression) {
  if (current().kind == TokenKind::kNumber) {
    expression->kind = current().is_float ? ast::Expr::Kind::kFloat
                                          : ast::Expr::Kind::kInt;
    expression->text = current().text;
    expression->span = current().span;
    advance();
    return true;
  }
  if (current().kind == TokenKind::kString) {
    expression->kind = ast::Expr::Kind::kString;
    expression->text = current().text;
    expression->span = current().span;
    advance();
    return true;
  }
  if (current().kind == TokenKind::kIdentifier ||
      (current().kind == TokenKind::kKeyword &&
       (is_type_keyword(current().text) || is_soft_keyword(current().text) ||
        current().text == "true" || current().text == "false"))) {
    expression->kind = ast::Expr::Kind::kIdentifier;
    expression->text = current().text;
    expression->span = current().span;
    advance();
    return true;
  }
  if (match_punct("(")) {
    if (!parse_expression(expression)) return false;
    return expect_punct(")", "after parenthesized expression");
  }
  if (check_punct("{")) return parse_init_list(expression);

  return fail(current().span, "parse/expected-expression",
              "expected an expression, got '" +
                  std::string(token_display(current())) + "'");
}

bool Parser::parse_init_list(ast::Expr* expression) {
  expression->kind = ast::Expr::Kind::kInitList;
  expression->span = current().span;
  if (!expect_punct("{", "to open initializer list")) return false;
  if (!check_punct("}")) {
    while (true) {
      ast::Expr element;
      if (!parse_assignment(&element)) return false;
      expression->args.push_back(std::move(element));
      if (!match_punct(",")) break;
      if (check_punct("}")) break;
    }
  }
  if (!expect_punct("}", "to close initializer list")) return false;
  return true;
}

int Parser::binary_precedence(const std::string& op) {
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

bool Parser::is_assignment_operator(const std::string& op) {
  return op == "=" || op == "+=" || op == "-=" || op == "*=" ||
         op == "/=" || op == "%=" || op == "&=" || op == "|=" ||
         op == "^=" || op == "<<=" || op == ">>=";
}

}  // namespace tetopath::osl::frontend
