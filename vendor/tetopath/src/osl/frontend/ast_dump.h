// tetopath — stable AST text dump (design/65 §5 F1).
#pragma once

#include <string>

#include "osl/frontend/ast.h"

namespace tetopath::osl::frontend {

// Deterministic, source-shaped dump used by AST goldens and `--dump-ast`.
// Contains no pointers, spans, or absolute paths.
std::string dump_ast(const ast::Module& module);

}  // namespace tetopath::osl::frontend
