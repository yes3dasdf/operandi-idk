// tetopath — typed structured IR for OSL programs (docs/design/29 §2,
// docs/design/29-osl-gpu-compiler.md O1).
//
// The `.oso` reader produces a flat, assembly-like instruction list. This
// layer gives every operand a declared type and recovers the source-level
// control structure that `oslc` encoded as jump targets:
//
//   `if cond false done`       → if (cond) { ... } else { ... }
//   `for cond body iter done`  → init; while (cond) { body; iter; }
//   `functioncall name end`    → inlined body (oslc already inlined the callee)
//
// The result is *structured* rather than a CFG because MSL has no `goto`
// (docs/design/29 §3.2). It is "SSA-ish" in the same sense as `.oso`: `oslc`
// has already given every expression result a fresh temporary, while named
// locals remain mutable across iterations. O1 deliberately preserves those
// mutable locals instead of introducing phi nodes; the MSL emitter declares
// them once at function scope, which is exactly the OSL execution model.
//
// This layer has no Metal, LLVM, or OSL dependency. Unsupported constructs are
// rejected by name so the plan error can cite the shader and the construct.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "osl/oso_reader.h"

namespace tetopath::osl::ir {

enum class LoopKind { kFor, kWhile, kDoWhile };

// One typed storage location from the `.oso` symbol table. Instruction
// operands index into Module::values.
struct Value {
  std::string name;
  TypeSpec type;
  SymbolKind kind = SymbolKind::kLocal;
  std::vector<DefaultValue> defaults;
  bool is_constant = false;
  bool is_input_param = false;
  bool is_output_param = false;
  bool is_global = false;
};

// A straight-line operation from `.oso`. `args` are Value indices; `op` is the
// `.oso` opcode. Control-flow opcodes (`if`, `for`, `functioncall`, ...) are
// lifted into Stmt and never appear here.
struct Op {
  std::string op;
  std::vector<int> args;
  int line = 0;  // `%line` hint, 0 when absent
};

struct Stmt {
  enum class Kind {
    kOp,
    kIf,
    kLoop,
    kInline,
    kBreak,
    kContinue,
    kReturn,
    kEnd,
  };

  Kind kind = Kind::kOp;

  // `%line` hint for this statement, 0 when absent. Control statements carry
  // the line of their `if`/`for`/`functioncall` op so the manifest can map it.
  int line = 0;

  // kOp
  Op op;

  // kIf, kLoop
  int cond = -1;

  // kIf
  std::vector<Stmt> then_body;
  std::vector<Stmt> else_body;

  // kLoop
  LoopKind loop_kind = LoopKind::kFor;
  std::vector<Stmt> init;
  std::vector<Stmt> cond_body;
  std::vector<Stmt> body;
  std::vector<Stmt> iter;

  // kInline (oslc's already-inlined functioncall body)
  std::vector<Stmt> inline_body;
  std::string inline_name;
};

struct Function {
  std::string name;  // `.oso` code section, typically "___main___"
  std::vector<Stmt> body;
};

struct Module {
  std::string spec;
  int version_major = 0;
  int version_minor = 0;
  std::string shader_type;
  std::string shader_name;

  std::vector<Value> values;
  std::vector<Function> functions;

  std::vector<int> params;   // input parameters, declaration order
  std::vector<int> outputs;  // output parameters, declaration order
  std::vector<int> globals;  // global inputs (P, N, ...)

  int main_function = -1;
  int closure_count = 0;
  int source_ops = 0;
};

struct IrError {
  int line = 0;
  std::string message;

  std::string format() const {
    if (line > 0) return "line " + std::to_string(line) + ": " + message;
    return message;
  }
};

// Build the structured IR. Fails on malformed jump targets, unrecognised
// symbols, unsupported control-flow opcodes, or a control-flow shape that
// cannot be represented without `goto`.
bool build_ir(const Program& program, Module* out, IrError* err);

// Stable text form for diagnostics and golden tests. Contains no pointers or
// absolute paths.
std::string dump_ir(const Module& module);

// FNV-1a 64 over dump_ir(); recorded in the MSL manifest.
uint64_t hash_ir(const Module& module);

// True when the value is a closure or contains one. The `sdf` and `surface`
// roles refuse closures; the Stage B `closure` role lowers them to the packet
// (docs/design/29 §5.2), and the emitter names any unsupported construct.
bool has_closure_type(const TypeSpec& type);

// True when `index` is an input struct parameter that only aggregates dotted
// field parameters. `oslc` emits `param struct color4 Cin` followed by
// `param color Cin.rgb` / `param float Cin.a`; the fields carry the layout and
// the aggregate is a container. The emitter/plan skip the container and
// transport the fields under their dotted names.
bool is_struct_container(const Module& module, int index);

const char* stmt_kind_name(Stmt::Kind kind);
const char* loop_kind_name(LoopKind kind);

}  // namespace tetopath::osl::ir
