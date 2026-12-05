// tetopath — OSL source lowering (design/65 §3, F2/F3a/F3b).
//
// F2 lowers the straight-line subset of the source AST into the existing
// typed `osl::ir::Module`: shader parameters and defaults, locals, arithmetic,
// constructors, component/swizzle access, comparisons, logical/bitwise
// operators, ternaries, assignment (including compound assignment), and the
// scalar math builtins.
//
// F3a lowers structured control flow onto the same module: `if`/`else`,
// `for`, `while`, `do`/`while`, `break`, `continue`, `++`/`--`, and constant
// triple component indexing.
//
// F3b inlines user functions (top-level and nested, overloads by arity) into
// the existing `kInline` statement shape the `.oso` reader produces; a valued
// `return` assigns the callee result local, and an `output` formal aliases the
// caller's writable lvalue. Struct/closure formals, closures, and renderer
// services are named refusals until F3c/F4/F5.
//
// The output is the same module shape `.oso` produces, so the existing MSL
// emitter, plan reflection, and transport stay authoritative.
#pragma once

#include "osl/frontend/ast.h"
#include "osl/frontend/frontend.h"
#include "osl/frontend/source.h"
#include "osl/ir.h"

namespace tetopath::osl::frontend {

// Lower the first shader declaration in `module` into `out`. Returns false and
// appends one or more located diagnostics when the source uses a construct
// outside the lowered subset. `diagnostics` may be null when the caller only
// needs the boolean result. `inferred_role`, when non-null, receives the role
// implied by the shader interface (F5); an authored `CompileOptions::role`
// that disagrees is itself a named refusal.
bool lower_shader(const ast::Module& module, const CompileOptions& options,
                  const SourceManager& sources, DiagnosticSink* diagnostics,
                  ir::Module* out,
                  ShaderRole* inferred_role = nullptr);

}  // namespace tetopath::osl::frontend
