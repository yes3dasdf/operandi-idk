// tetopath — OSL source type helpers (F2).
#include "osl/frontend/types.h"

namespace tetopath::osl::frontend {
namespace {

BaseType base_for(ast::TypeKind kind) {
  switch (kind) {
    case ast::TypeKind::kVoid: return BaseType::kVoid;
    case ast::TypeKind::kBool:
    case ast::TypeKind::kInt: return BaseType::kInt;
    case ast::TypeKind::kFloat: return BaseType::kFloat;
    case ast::TypeKind::kColor: return BaseType::kColor;
    case ast::TypeKind::kPoint: return BaseType::kPoint;
    case ast::TypeKind::kVector: return BaseType::kVector;
    case ast::TypeKind::kNormal: return BaseType::kNormal;
    case ast::TypeKind::kMatrix: return BaseType::kMatrix;
    case ast::TypeKind::kString: return BaseType::kString;
    case ast::TypeKind::kClosure: return BaseType::kColor;
    case ast::TypeKind::kStruct: return BaseType::kStruct;
    case ast::TypeKind::kUnknown: return BaseType::kVoid;
  }
  return BaseType::kVoid;
}

bool triple_base(BaseType base) {
  return base == BaseType::kColor || base == BaseType::kPoint ||
         base == BaseType::kVector || base == BaseType::kNormal;
}

}  // namespace

bool to_type_spec(const ast::Type& type, TypeSpec* out) {
  if (!out) return false;
  TypeSpec spec;
  spec.base = base_for(type.kind);
  spec.closure = type.closure || type.kind == ast::TypeKind::kClosure;
  spec.struct_name = type.kind == ast::TypeKind::kStruct ? type.name : "";
  spec.array_len = type.array_len;
  if (spec.base == BaseType::kVoid && !spec.closure) return false;
  *out = spec;
  return true;
}

bool type_spec_from_keyword(const std::string& keyword, TypeSpec* out) {
  if (!out) return false;
  TypeSpec spec;
  if (keyword == "void") {
    spec.base = BaseType::kVoid;
  } else if (keyword == "bool" || keyword == "int") {
    spec.base = BaseType::kInt;
  } else if (keyword == "float") {
    spec.base = BaseType::kFloat;
  } else if (keyword == "color") {
    spec.base = BaseType::kColor;
  } else if (keyword == "point") {
    spec.base = BaseType::kPoint;
  } else if (keyword == "vector") {
    spec.base = BaseType::kVector;
  } else if (keyword == "normal") {
    spec.base = BaseType::kNormal;
  } else if (keyword == "matrix") {
    spec.base = BaseType::kMatrix;
  } else if (keyword == "string") {
    spec.base = BaseType::kString;
  } else {
    return false;
  }
  *out = spec;
  return true;
}

bool is_triple_type(const TypeSpec& type) {
  return type.array_len == 0 && !type.closure && triple_base(type.base);
}

bool is_scalar_numeric_type(const TypeSpec& type) {
  return type.array_len == 0 && !type.closure &&
         (type.base == BaseType::kInt || type.base == BaseType::kFloat);
}

TypeSpec promote_numeric_type(const TypeSpec& left, const TypeSpec& right) {
  if (is_triple_type(left)) return left;
  if (is_triple_type(right)) return right;
  if (left.base == BaseType::kFloat || right.base == BaseType::kFloat) {
    TypeSpec out;
    out.base = BaseType::kFloat;
    return out;
  }
  TypeSpec out;
  out.base = BaseType::kInt;
  return out;
}

bool assignment_compatible(const TypeSpec& from, const TypeSpec& to) {
  if (from.array_len != to.array_len) return false;
  if (from.closure != to.closure) return false;
  if (from.base == to.base) return true;
  // `.oso` assignment carries int<->float conversion; the emitter spells it.
  if (is_scalar_numeric_type(from) && is_scalar_numeric_type(to)) return true;
  // OSL replicates a scalar into a color/point/vector/normal (`vector v = 0`,
  // a float argument to a triple formal). The emitter spells the splat.
  if (is_scalar_numeric_type(from) && is_triple_type(to)) return true;
  // color/point/vector/normal are all float3 in the emitted MSL.
  if (is_triple_type(from) && is_triple_type(to)) return true;
  return false;
}

std::string type_spec_name(const TypeSpec& type) {
  std::string out;
  if (type.closure) out = "closure ";
  if (type.base == BaseType::kStruct) {
    out += "struct " + type.struct_name;
  } else {
    out += base_type_name(type.base);
  }
  if (type.array_len == -1) {
    out += "[]";
  } else if (type.array_len > 0) {
    out += "[" + std::to_string(type.array_len) + "]";
  }
  return out;
}

}  // namespace tetopath::osl::frontend
