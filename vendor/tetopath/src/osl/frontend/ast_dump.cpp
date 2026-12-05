// tetopath — stable AST text dump (F1).
#include "osl/frontend/ast_dump.h"

#include <sstream>
#include <string>
#include <vector>

namespace tetopath::osl::frontend {
namespace {

std::string escape_string(const std::string& text) {
  std::string out;
  for (char c : text) {
    switch (c) {
      case '\n': out += "\\n"; break;
      case '\t': out += "\\t"; break;
      case '\r': out += "\\r"; break;
      case '\\': out += "\\\\"; break;
      case '"': out += "\\\""; break;
      default: out += c; break;
    }
  }
  return out;
}

std::string array_suffix(const ast::Type& type) {
  if (type.array_len == 0) return {};
  if (type.array_len < 0) return "[]";
  return "[" + std::to_string(type.array_len) + "]";
}

std::string expr_text(const ast::Expr& expression);

std::string callee_text(const ast::Expr& expression) {
  if (expression.kind == ast::Expr::Kind::kIdentifier) return expression.text;
  return expr_text(expression);
}

std::string expression_list(const std::vector<ast::Expr>& expressions) {
  std::string out;
  for (std::size_t i = 0; i < expressions.size(); ++i) {
    if (i) out += ", ";
    out += expr_text(expressions[i]);
  }
  return out;
}

std::string expr_text(const ast::Expr& expression) {
  switch (expression.kind) {
    case ast::Expr::Kind::kInt:
    case ast::Expr::Kind::kFloat:
    case ast::Expr::Kind::kIdentifier:
      return expression.text;
    case ast::Expr::Kind::kString:
      return "\"" + escape_string(expression.text) + "\"";
    case ast::Expr::Kind::kUnary: {
      const std::string operand = expression.operands.empty()
                                      ? std::string()
                                      : expr_text(expression.operands[0]);
      if (expression.postfix) return "(" + operand + expression.text + ")";
      return "(" + expression.text + operand + ")";
    }
    case ast::Expr::Kind::kBinary: {
      if (expression.operands.size() != 2) return "<bad-binary>";
      return "(" + expr_text(expression.operands[0]) + " " + expression.text +
             " " + expr_text(expression.operands[1]) + ")";
    }
    case ast::Expr::Kind::kTernary: {
      if (expression.operands.size() != 3) return "<bad-ternary>";
      return "(" + expr_text(expression.operands[0]) + " ? " +
             expr_text(expression.operands[1]) + " : " +
             expr_text(expression.operands[2]) + ")";
    }
    case ast::Expr::Kind::kCall: {
      if (expression.operands.empty()) return "<bad-call>";
      return callee_text(expression.operands[0]) + "(" +
             expression_list(expression.args) + ")";
    }
    case ast::Expr::Kind::kIndex: {
      if (expression.operands.size() != 2) return "<bad-index>";
      return expr_text(expression.operands[0]) + "[" +
             expr_text(expression.operands[1]) + "]";
    }
    case ast::Expr::Kind::kMember: {
      if (expression.operands.empty()) return "<bad-member>";
      return expr_text(expression.operands[0]) + "." + expression.text;
    }
    case ast::Expr::Kind::kCast:
      return "(" + ast::type_name(expression.type) + ")" +
             (expression.operands.empty() ? std::string()
                                          : expr_text(expression.operands[0]));
    case ast::Expr::Kind::kInitList:
      return "{" + expression_list(expression.args) + "}";
  }
  return "<unknown>";
}

void indent_line(std::ostringstream& out, int indent, const std::string& text) {
  for (int i = 0; i < indent; ++i) out << "  ";
  out << text << '\n';
}

std::string declaration_text(const ast::VarDecl& declaration) {
  std::string text =
      ast::type_name(declaration.type) + " " + declaration.name;
  if (declaration.has_init)
    text += " = " + expr_text(declaration.init);
  return text;
}

void dump_statement(std::ostringstream& out, const ast::Stmt& statement,
                    int indent);

void dump_function(std::ostringstream& out, const ast::FunctionDecl& function,
                   int indent) {
  std::string signature;
  if (function.is_shader) {
    signature = function.shader_type + " " + function.name;
  } else {
    signature = ast::type_name(function.return_type) + " " + function.name;
  }
  signature += "(";
  for (std::size_t i = 0; i < function.params.size(); ++i) {
    if (i) signature += ", ";
    const ast::Param& parameter = function.params[i];
    if (parameter.is_output) signature += "output ";
    signature += ast::type_name(parameter.type) + " " + parameter.name;
    if (parameter.has_default)
      signature += " = " + expr_text(parameter.default_value);
    if (!parameter.metadata.empty())
      signature += " [[" + parameter.metadata + "]]";
  }
  signature += ")";
  if (!function.metadata.empty()) signature += " [[" + function.metadata + "]]";

  if (!function.has_body) {
    indent_line(out, indent, signature + ";");
    return;
  }
  indent_line(out, indent, signature + " {");
  for (const ast::Stmt& statement : function.body)
    dump_statement(out, statement, indent + 1);
  indent_line(out, indent, "}");
}

void dump_body(std::ostringstream& out, const std::vector<ast::Stmt>& body,
               int indent) {
  if (body.size() == 1 && body[0].kind == ast::Stmt::Kind::kBlock) {
    for (const ast::Stmt& statement : body[0].body)
      dump_statement(out, statement, indent);
    return;
  }
  for (const ast::Stmt& statement : body)
    dump_statement(out, statement, indent);
}

std::string statement_inline(const ast::Stmt& statement) {
  switch (statement.kind) {
    case ast::Stmt::Kind::kDecl: {
      std::string text;
      for (std::size_t i = 0; i < statement.declarations.size(); ++i) {
        if (i) text += ", ";
        text += declaration_text(statement.declarations[i]);
      }
      return text;
    }
    case ast::Stmt::Kind::kExpr:
      return expr_text(statement.expr);
    case ast::Stmt::Kind::kEmpty:
      return {};
    default:
      return "<statement>";
  }
}

void dump_statement(std::ostringstream& out, const ast::Stmt& statement,
                    int indent) {
  switch (statement.kind) {
    case ast::Stmt::Kind::kBlock:
      indent_line(out, indent, "{");
      for (const ast::Stmt& child : statement.body)
        dump_statement(out, child, indent + 1);
      indent_line(out, indent, "}");
      return;
    case ast::Stmt::Kind::kExpr:
      indent_line(out, indent, expr_text(statement.expr) + ";");
      return;
    case ast::Stmt::Kind::kDecl:
      for (const ast::VarDecl& declaration : statement.declarations)
        indent_line(out, indent, declaration_text(declaration) + ";");
      return;
    case ast::Stmt::Kind::kFunction:
      dump_function(out, statement.function, indent);
      return;
    case ast::Stmt::Kind::kIf:
      indent_line(out, indent, "if (" + expr_text(statement.expr) + ") {");
      dump_body(out, statement.body, indent + 1);
      if (!statement.else_body.empty()) {
        indent_line(out, indent, "} else {");
        dump_body(out, statement.else_body, indent + 1);
      }
      indent_line(out, indent, "}");
      return;
    case ast::Stmt::Kind::kFor: {
      std::string init;
      if (!statement.init.empty()) init = statement_inline(statement.init[0]);
      const std::string condition =
          statement.expr.kind == ast::Expr::Kind::kIdentifier &&
                  statement.expr.text.empty()
              ? std::string()
              : expr_text(statement.expr);
      const std::string iteration =
          statement.iter.kind == ast::Expr::Kind::kIdentifier &&
                  statement.iter.text.empty()
              ? std::string()
              : expr_text(statement.iter);
      indent_line(out, indent,
                  "for (" + init + "; " + condition + "; " + iteration + ") {");
      dump_body(out, statement.body, indent + 1);
      indent_line(out, indent, "}");
      return;
    }
    case ast::Stmt::Kind::kWhile:
      indent_line(out, indent, "while (" + expr_text(statement.expr) + ") {");
      dump_body(out, statement.body, indent + 1);
      indent_line(out, indent, "}");
      return;
    case ast::Stmt::Kind::kDoWhile:
      indent_line(out, indent, "do {");
      dump_body(out, statement.body, indent + 1);
      indent_line(out, indent, "} while (" + expr_text(statement.expr) + ");");
      return;
    case ast::Stmt::Kind::kReturn:
      if (statement.expr.text.empty() &&
          statement.expr.kind == ast::Expr::Kind::kIdentifier) {
        indent_line(out, indent, "return;");
      } else {
        indent_line(out, indent, "return " + expr_text(statement.expr) + ";");
      }
      return;
    case ast::Stmt::Kind::kBreak:
      indent_line(out, indent, "break;");
      return;
    case ast::Stmt::Kind::kContinue:
      indent_line(out, indent, "continue;");
      return;
    case ast::Stmt::Kind::kEmpty:
      indent_line(out, indent, ";");
      return;
  }
}

}  // namespace

namespace ast {

const char* type_kind_name(TypeKind kind) {
  switch (kind) {
    case TypeKind::kVoid: return "void";
    case TypeKind::kBool: return "bool";
    case TypeKind::kInt: return "int";
    case TypeKind::kFloat: return "float";
    case TypeKind::kColor: return "color";
    case TypeKind::kPoint: return "point";
    case TypeKind::kVector: return "vector";
    case TypeKind::kNormal: return "normal";
    case TypeKind::kMatrix: return "matrix";
    case TypeKind::kString: return "string";
    case TypeKind::kClosure: return "closure";
    case TypeKind::kStruct: return "struct";
    case TypeKind::kUnknown: return "unknown";
  }
  return "unknown";
}

std::string type_name(const Type& type) {
  std::string name;
  if (type.closure) {
    name = type.name.empty() ? "closure" : type.name;
  } else if (type.kind == TypeKind::kStruct) {
    name = type.name.empty() ? "struct" : type.name;
  } else {
    name = type_kind_name(type.kind);
  }
  name += array_suffix(type);
  return name;
}

}  // namespace ast

std::string dump_ast(const ast::Module& module) {
  std::ostringstream out;
  out << "module " << module.file << '\n';
  for (const ast::StructDecl& declaration : module.structs) {
    out << "struct " << declaration.name << " {\n";
    for (const ast::StructField& field : declaration.fields) {
      out << "  " << ast::type_name(field.type) << " " << field.name
          << ";\n";
    }
    out << "};\n";
  }
  for (const ast::VarDecl& declaration : module.globals)
    out << declaration_text(declaration) << ";\n";
  for (const ast::FunctionDecl& function : module.functions)
    dump_function(out, function, 0);
  return out.str();
}

}  // namespace tetopath::osl::frontend
