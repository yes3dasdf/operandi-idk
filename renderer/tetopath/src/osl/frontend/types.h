// tetopath — OSL source type helpers (design/65 §2/§3, F2).
//
// Maps the source AST's type spelling onto the `.oso`/IR TypeSpec the emitter
// already consumes. This keeps the front end's type rules in one place so the
// parser, semantic checks, and lowering cannot drift.
#pragma once

#include <string>

#include "osl/frontend/ast.h"
#include "osl/oso_reader.h"

namespace tetopath::osl::frontend {

// Map an AST type to the IR type. `bool` becomes `int`, matching `.oso`.
// Structs keep their name; arrays keep their extent. Returns false for an
// unsupported source type (closure is mapped, but the caller decides whether
// the current phase supports it).
bool to_type_spec(const ast::Type& type, TypeSpec* out);

// A type constructed from a source keyword (`color`, `float`, ...).
bool type_spec_from_keyword(const std::string& keyword, TypeSpec* out);

// color/point/vector/normal are all three-component values in the IR.
bool is_triple_type(const TypeSpec& type);

// int/float/bool (bool is int) are scalar numeric values.
bool is_scalar_numeric_type(const TypeSpec& type);

// Numeric promotion for arithmetic. Triple types win over scalars; a triple's
// exact kind follows the left operand so `color * float` stays `color`.
TypeSpec promote_numeric_type(const TypeSpec& left, const TypeSpec& right);

// True when `from` can be assigned to `to` without a named refusal.
bool assignment_compatible(const TypeSpec& from, const TypeSpec& to);

// Stable spelling for diagnostics (same syntax as the IR dump).
std::string type_spec_name(const TypeSpec& type);

}  // namespace tetopath::osl::frontend
