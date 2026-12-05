// tetopath — OSL source AST (design/65 §2, F1).
//
// This is a source-shaped tree, not the IR: it keeps function bodies, nested
// functions, declarations, initializers, and metadata so F2/F3 can type-check
// and lower it. Spans are retained for every node so diagnostics stay located.
#pragma once

#include <string>
#include <vector>

#include "osl/frontend/source.h"

namespace tetopath::osl::frontend::ast {

enum class TypeKind {
  kVoid,
  kBool,
  kInt,
  kFloat,
  kColor,
  kPoint,
  kVector,
  kNormal,
  kMatrix,
  kString,
  kClosure,
  kStruct,
  kUnknown,
};

struct Type {
  TypeKind kind = TypeKind::kUnknown;
  std::string name;   // struct name, or the source spelling for diagnostics
  bool closure = false;
  int array_len = 0;  // 0 = scalar, -1 = unsized, >0 = fixed length
};

struct Expr {
  enum class Kind {
    kInt,
    kFloat,
    kString,
    kIdentifier,
    kUnary,
    kBinary,
    kTernary,
    kCall,
    kIndex,
    kMember,
    kCast,
    kInitList,
  };

  Kind kind = Kind::kIdentifier;
  SourceSpan span;
  std::string text;  // literal spelling, identifier, operator, or member
  Type type;         // cast target or constructor type
  bool postfix = false;
  std::vector<Expr> operands;
  std::vector<Expr> args;
};

struct VarDecl {
  Type type;
  std::string name;
  bool has_init = false;
  Expr init;
  SourceSpan span;
};

struct Param {
  Type type;
  std::string name;
  bool is_output = false;
  bool has_default = false;
  Expr default_value;
  std::string metadata;
  SourceSpan span;
};

struct Stmt;

struct FunctionDecl {
  bool is_shader = false;
  std::string shader_type;  // shader/surface/displacement/volume
  Type return_type;
  std::string name;
  std::vector<Param> params;
  std::string metadata;
  bool has_body = false;
  std::vector<Stmt> body;
  SourceSpan span;
};

struct StructField {
  Type type;
  std::string name;
  SourceSpan span;
};

struct StructDecl {
  std::string name;
  std::vector<StructField> fields;
  SourceSpan span;
};

struct Stmt {
  enum class Kind {
    kBlock,
    kExpr,
    kDecl,
    kFunction,
    kIf,
    kFor,
    kWhile,
    kDoWhile,
    kReturn,
    kBreak,
    kContinue,
    kEmpty,
  };

  Kind kind = Kind::kEmpty;
  SourceSpan span;

  std::vector<Stmt> body;       // block body, then-branch, or loop body
  std::vector<Stmt> else_body;  // if/else
  std::vector<Stmt> init;       // for-init (a declaration or expression)
  std::vector<VarDecl> declarations;
  FunctionDecl function;  // nested function declaration/definition

  Expr expr;  // expression/condition/return value
  Expr iter;  // for-iteration expression
};

struct Module {
  std::string file;
  std::vector<StructDecl> structs;
  std::vector<VarDecl> globals;
  std::vector<FunctionDecl> functions;
};

const char* type_kind_name(TypeKind kind);
std::string type_name(const Type& type);

}  // namespace tetopath::osl::frontend::ast
