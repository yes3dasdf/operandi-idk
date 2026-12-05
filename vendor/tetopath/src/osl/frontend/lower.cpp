// tetopath — OSL source lowering (F2 straight-line subset, F3a control flow,
// F3b user-function inlining, F3c fixed-size arrays and structs).
#include "osl/frontend/lower.h"

#include <cctype>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "osl/frontend/types.h"

namespace tetopath::osl::frontend {
namespace {

using ast::Expr;
using ast::Stmt;

struct ExprValue {
  int value = -1;
  TypeSpec type;
  // F3c structs: non-empty only for a whole-struct instance reference. The
  // string is the value's dotted prefix ("tint", "o.inner"); the storage is
  // the flattened dotted field values (oslc's encoding: `local color
  // tint.rgb`), so a struct instance never becomes a whole value.
  std::string dotted;
};

// One live struct instance: its dotted prefix, declared type, and the
// flattened leaf fields ((relative path, value index), e.g. ("inner.rgb", i)).
struct StructVar {
  std::string name;  // dotted prefix, unique per instance
  TypeSpec type;
  std::vector<std::pair<std::string, int>> leaves;
};

// F5: the closed Stage A output-name set, mirroring the emitter's
// `map_surface_output` (docs/design/29 §5.1). Role inference uses the same
// spelling so the front end and the emitter cannot disagree about whether an
// output set is a surface plan or a generic pattern.
bool is_stage_a_slot_name(const std::string& name) {
  return name == "albedo" || name == "roughness" || name == "f0" ||
         name == "specular" || name == "specularColor" ||
         name == "specular_color" || name == "transmission" ||
         name == "emissionColor" || name == "emission_color" ||
         name == "emission" || name == "emissionWeight" ||
         name == "emission_weight";
}

bool is_zero_literal_text(DefaultValue::Kind kind, const std::string& text) {
  if (kind == DefaultValue::Kind::kInt) return text == "0";
  if (kind != DefaultValue::Kind::kFloat) return false;
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  return end != text.c_str() && *end == '\0' && value == 0.0;
}

// F5: every OSL closure constructor the front end recognises. The supported
// subset is the Stage B packet's closed set; the rest are still listed so a
// call is refused by name as an unsupported closure family instead of the
// generic unknown-function diagnostic.
bool is_closure_constructor_name(const std::string& name) {
  return name == "diffuse" || name == "emission" || name == "background" ||
         name == "uniform_edf" || name == "transparent" ||
         name == "transparent_bsdf" || name == "holdout" ||
         name == "sheen_bsdf" || name == "dielectric_bsdf" ||
         name == "oren_nayar_diffuse_bsdf" || name == "reflection" ||
         name == "refraction" || name == "microfacet" ||
         name == "microfacet_beckmann" || name == "microfacet_ggx" ||
         name == "phong" || name == "ward" || name == "ashikhmin_shirley" ||
         name == "subsurface" || name == "bssrdf";
}

// A source expression that is a compile-time zero colour: a numeric literal
// `0`, or `color(0)` / `color(0, 0, 0)`. The dielectric coat constructor needs
// a constant-zero transmission tint, and source constructors normally lower to
// a runtime `color` temp, so fold this one literal shape before emission.
bool is_zero_color_expression(const Expr& expression) {
  if (expression.kind == Expr::Kind::kInt)
    return is_zero_literal_text(DefaultValue::Kind::kInt, expression.text);
  if (expression.kind == Expr::Kind::kFloat)
    return is_zero_literal_text(DefaultValue::Kind::kFloat, expression.text);
  if (expression.kind != Expr::Kind::kCall || expression.operands.empty() ||
      expression.operands[0].kind != Expr::Kind::kIdentifier ||
      expression.operands[0].text != "color")
    return false;
  if (expression.args.size() != 1 && expression.args.size() != 3) return false;
  for (const Expr& argument : expression.args) {
    if (argument.kind == Expr::Kind::kInt) {
      if (!is_zero_literal_text(DefaultValue::Kind::kInt, argument.text))
        return false;
    } else if (argument.kind == Expr::Kind::kFloat) {
      if (!is_zero_literal_text(DefaultValue::Kind::kFloat, argument.text))
        return false;
    } else {
      return false;
    }
  }
  return true;
}

class Lowerer {
 public:
  Lowerer(const ast::Module& module, const CompileOptions& options,
          const SourceManager& sources, DiagnosticSink* diagnostics,
          ir::Module* out, ShaderRole* inferred_role)
      : module_(module),
        options_(options),
        sources_(sources),
        diagnostics_(diagnostics),
        out_(out),
        inferred_role_(inferred_role) {}

  bool run();

 private:
  // ── diagnostics ──────────────────────────────────────────────────────────
  bool fail(const SourceSpan& span, const std::string& code,
            const std::string& message) {
    if (diagnostics_) diagnostics_->error(span, code, message);
    return false;
  }

  // ── values and scopes ────────────────────────────────────────────────────
  int add_value(const std::string& name, const TypeSpec& type, SymbolKind kind,
                std::vector<DefaultValue> defaults = {});
  int add_constant(const TypeSpec& type, DefaultValue value);
  int add_int_constant(int value, const SourceSpan& span);
  int add_temp(const TypeSpec& type);
  void bind(const std::string& name, int index) { scopes_.back()[name] = index; }
  void bind_struct(const std::string& name, const std::string& dotted) {
    struct_scopes_.back()[name] = dotted;
  }
  void push_scope() {
    scopes_.emplace_back();
    struct_scopes_.emplace_back();
  }
  void pop_scope() {
    scopes_.pop_back();
    struct_scopes_.pop_back();
  }
  int lookup(const std::string& name) const;
  // F3c structs: resolve an authored name to its struct instance's dotted
  // prefix ("tint" or "o.inner"), searching scopes inside out like `lookup`.
  bool lookup_struct(const std::string& name, std::string* dotted) const;
  int resolve_identifier(const std::string& name, const SourceSpan& span,
                         TypeSpec* type);
  std::string unique_local_name(const std::string& base);
  std::string unique_struct_instance_name(
      const std::string& base,
      const std::vector<std::pair<std::string, TypeSpec>>& leaves);

  // ── statements and expressions ───────────────────────────────────────────
  void emit_op(const std::string& op, const SourceSpan& span,
               std::vector<int> args);
  void emit_stmt(ir::Stmt statement);
  bool lower_block(const std::vector<Stmt>& body);
  bool lower_statements(const std::vector<Stmt>& body);
  // Lower a branch/loop body into its own statement list. Loop regions pass
  // `scoped = false` so a `for (int i = …)` header declaration stays visible
  // in the body and the iteration expression (OSL scopes the whole header
  // with the body, and the emitter declares loop locals at function scope).
  bool lower_region(const std::vector<Stmt>& body, std::vector<ir::Stmt>* out,
                    bool scoped = true);
  bool lower_stmt(const Stmt& stmt);
  bool lower_declaration(const ast::VarDecl& declaration);
  // F3c structs: a struct local becomes one `kLocal` value per flattened leaf
  // field with a dotted name (`tint.rgb`, `o.inner.a`), exactly the symbols
  // oslc emits; the aggregate itself owns no value. The initializer list
  // lowers to one `assign` per leaf, and a struct-to-struct initializer is an
  // element-wise copy.
  bool struct_local(const ast::VarDecl& declaration);
  bool struct_initializer(const std::string& prefix, const TypeSpec& type,
                          const Expr& init);
  // Element-wise copy between two struct instances of the same declared type,
  // in flattened leaf order (oslc's `copy = tint` encoding).
  bool struct_copy(const std::string& destination, const TypeSpec& type,
                   const std::string& source, const SourceSpan& span);
  // F3c struct input parameters: a container value plus nested containers and
  // dotted field params (`param struct color4 Cin` + `param color Cin.rgb`),
  // exactly oslc's encoding. Field defaults come from the initializer list;
  // a parameter without one gets zero defaults (oslc refuses, the frontend
  // lowers). Output and array struct parameters refuse by name.
  bool lower_struct_param(const ast::Param& param, const TypeSpec& type);
  bool lower_struct_param_fields(const std::string& prefix,
                                 const TypeSpec& type, const Expr* init,
                                 const SourceSpan& span);
  bool lower_expression_statement(const Expr& expression);
  // F4a: `expected` is an optional contextual type. Only overloaded builtins
  // (the noise family) consume it; every other expression ignores it. It is
  // threaded from declarations, assignments, returns, arguments, ternaries, and
  // type-preserving operators so `vector d = snoise(p)` selects the triple
  // overload while `float f = snoise(p)` selects the float one. When absent,
  // the float-first ranking matches oslc's default.
  bool expr(const Expr& expression, ExprValue* out,
            const TypeSpec* expected = nullptr);
  // Conditions for `if`/loops. The emitter spells `if ((cond) != 0)`, so the
  // result must be an int scalar; comparisons and logicals already produce
  // one, and a float/bool condition is converted with an explicit int assign.
  // An absent condition (`for (;;)`) is the constant true.
  bool condition_value(const Expr& expression, const SourceSpan& span,
                       ExprValue* out);
  // Lower a loop guard into `loop.cond_body` so it re-evaluates on every
  // iteration, and point `loop.cond` at the guard temp.
  bool condition_region(const Expr& expression, const SourceSpan& span,
                        ir::Stmt* loop);
  bool component_index(const Expr& expression, const ExprValue& base,
                       ExprValue* out);
  bool array_index(const Expr& expression, const ExprValue& base,
                   ExprValue* out);
  bool increment(const Expr& expression, ExprValue* out);
  bool assignment(const Expr& lhs, const Expr& rhs, const std::string& op,
                  const SourceSpan& span, ExprValue* out);
  // F3c structs: a dotted assignment target. A leaf field (`p.x = e`,
  // `p.x += e`) assigns the field's own value exactly like a plain local; a
  // whole-struct field (`o.inner = tint`) copies element-wise. A triple
  // component swizzle (`c.r = e`) is still refused — use the F3a `[0]`
  // indexing form.
  bool member_assignment(const Expr& lhs, const Expr& rhs,
                         const std::string& op, const SourceSpan& span,
                         ExprValue* out);
  // F3c structs: whole-struct assignment (`copy = tint`). Both sides must be
  // instances of the same declared struct type; the copy is one `assign` per
  // flattened leaf, in declaration order.
  bool struct_assignment(const std::string& destination, const Expr& rhs,
                         const std::string& op, const SourceSpan& span,
                         ExprValue* out);
  // Store into an existing scalar/triple value: plain `=` is a straight
  // `assign` with the assignment-compatibility check; compound ops are
  // read-modify-write through `binary_operator`. Shared by the identifier and
  // struct-field assignment paths.
  bool assign_to(int target, const TypeSpec& target_type, const Expr& rhs,
                 const std::string& op, const SourceSpan& span, ExprValue* out);
  // Constant-index component assignment on a triple lvalue (`p[0] = x`,
  // `p[0] += x`): an early F3c slice. Reads go through `compref`, writes
  // through the emitter's `compassign` op.
  bool component_assignment(const Expr& lhs, const ExprValue& base,
                            const Expr& rhs, const std::string& op,
                            const SourceSpan& span, ExprValue* out);
  // F3c: array element assignment on a fixed-size array lvalue (`a[i] = x`,
  // `a[i] += x`). Reads go through the emitter's `aref` op, writes through
  // `aassign`; the index may be any int expression, matching OSL.
  bool element_assignment(const Expr& lhs, const ExprValue& base,
                          const Expr& rhs, const std::string& op,
                          const SourceSpan& span, ExprValue* out);
  // F3c: element-wise copy between two same-typed fixed-size arrays. MSL
  // arrays are not assignable values, so a by-value array pass, an array
  // initializer from another array, and `a = b` all lower to `aref`/`aassign`
  // pairs in source order.
  bool array_copy(int destination, int source, const TypeSpec& type,
                  const SourceSpan& span);
  bool array_initializer(const ast::VarDecl& declaration, int target,
                         const TypeSpec& type);
  bool index_operand(const Expr& expression, ExprValue* out);
  int add_zero_constant(const TypeSpec& type, const SourceSpan& span);
  bool binary_operator(const std::string& op, const ExprValue& left,
                       const ExprValue& right, const SourceSpan& span,
                       ExprValue* out);
  bool unary_operator(const std::string& op, const ExprValue& operand,
                      const SourceSpan& span, ExprValue* out);
  bool ternary(const Expr& expression, ExprValue* out,
               const TypeSpec* expected);
  bool call(const Expr& expression, ExprValue* out,
            const TypeSpec* expected);
  // F3b: inline a user function at the call site. The formals become fresh
  // locals assigned from the evaluated arguments, the body lowers into a
  // `kInline` statement (the same node the `.oso` reader lifts oslc's
  // already-inlined `functioncall` bodies into), and a valued `return`
  // assigns the result local before the inline region exits early.
  bool user_call(const ast::FunctionDecl& function, const Expr& expression,
                 ExprValue* out);
  const ast::FunctionDecl* find_user_function(const std::string& name,
                                              std::size_t arity) const;
  bool constructor(const std::string& name, const Expr& expression,
                   const TypeSpec* expected, ExprValue* out);
  bool builtin(const std::string& name, const Expr& expression,
               const TypeSpec* expected, ExprValue* out);
  // F4a: the non-string noise family (`noise`, `snoise`, `cellnoise`,
  // `hashnoise`, and the `p*` periodic forms). The result is float unless the
  // expected type is a triple, which selects the vector/color overload exactly
  // like oslc's context-sensitive resolution. String-selected kinds (gabor,
  // `noise("cell", P)`) and the simplex/generic forms refuse by name.
  bool noise_builtin(const std::string& name, const Expr& expression,
                     const TypeSpec* expected, ExprValue* out);
  // F4b: `noise("gabor", coords..., "option", value, ...)`. The emitter owns
  // the gabor runtime; this helper validates the coordinate/option grammar and
  // emits the string operands the emitter already understands.
  bool gabor_noise(const std::string& name, const Expr& expression,
                   const TypeSpec* expected, ExprValue* out);
  // F4c: `spline(basis, x, count, knots)` and `splineinverse(...)`. The basis
  // and count are compile-time constants and the knots are a fixed-size local
  // or parameter array; the emitter owns the runtime. Every dynamic or
  // mismatched form is a located refusal, never a linear fallback.
  bool spline_builtin(const std::string& name, const Expr& expression,
                      const TypeSpec* expected, ExprValue* out);
  // F4c: `transform`/`transformv`/`transformn`. The matrix form takes a
  // matrix value; the named-space form takes compile-time object/world/camera
  // strings and folds them into the emitter's three- or four-operand op. The
  // plain `transform` name selects the point/vector/normal helper from the
  // value type, matching oslc's overload resolution.
  bool transform_builtin(const std::string& name, const Expr& expression,
                         const TypeSpec* expected, ExprValue* out);
  // F4c: the attribute service. `getattribute(name, data)` keeps the OSL
  // found/miss protocol and writes through a simple writable lvalue;
  // `isconnected(param)` and `isconstant(expr)` stay explicitly
  // non-constant-propagating, matching the emitter's documented answers.
  bool attribute_builtin(const std::string& name, const Expr& expression,
                         const TypeSpec* expected, ExprValue* out);
  // F4c: `raytype("camera")`. The name folds to a compile-time string; the
  // transport currently carries only the camera bit, so every other OSL ray
  // type is a named refusal rather than a false secondary-ray result.
  bool raytype_builtin(const std::string& name, const Expr& expression,
                       const TypeSpec* expected, ExprValue* out);
  // F4c: `texture`/`texture3d`/`environment`. The filename is a compile-time
  // string or a scalar string input parameter; coordinates and the closed
  // option set (`wrap`, `colorspace`, `alpha`) become the emitter's operand
  // layout. Derivatives, dynamic names, and unsupported options refuse by
  // name.
  bool texture_builtin(const std::string& name, const Expr& expression,
                       const TypeSpec* expected, ExprValue* out);
  // F4c: `gettextureinfo(filename, dataname, data)` and its s/t form. Both
  // strings fold to compile-time operands; the destination is a writable
  // local/output whose type is checked against the dataname.
  bool texture_info_builtin(const Expr& expression, ExprValue* out);
  // F5: the closure constructors the Stage B packet implements. Each call
  // validates the OSL signature, folds the constructor name to a constant
  // string, and emits the emitter's `closure <dst> <name> ...` op. A
  // constructor outside the packet's closed set is refused by name.
  bool closure_builtin(const std::string& name, const Expr& expression,
                       ExprValue* out);
  bool member(const Expr& expression, ExprValue* out);
  bool lvalue(const Expr& expression, int* value, TypeSpec* type);

  // ── F3c structs ──────────────────────────────────────────────────────────
  const ast::StructDecl* find_struct(const std::string& name) const;
  // Flattened leaf fields of a struct type ("inner.rgb" paths first), with
  // each leaf's own type. Fields that F3c cannot store — matrix/string/closure
  // or array fields, unknown nested struct names — are named refusals.
  bool flatten_struct(const TypeSpec& type, const std::string& prefix,
                      const SourceSpan& span,
                      std::vector<std::pair<std::string, TypeSpec>>* leaves,
                      int depth = 0);
  // The live struct instance for a dotted prefix, registered at declaration.
  const StructVar* find_struct_var(const std::string& dotted) const;
  // The sub-struct instance one field deeper (`"o"` + "inner" → "o.inner"),
  // sharing the parent's flattened leaf values with the prefix stripped.
  bool derive_struct_var(const std::string& dotted, const std::string& field);

  // ── helpers ──────────────────────────────────────────────────────────────
  bool default_values(const Expr& expression, const TypeSpec& type,
                      std::vector<DefaultValue>* out);
  bool array_default_values(const Expr& expression, const TypeSpec& type,
                            std::vector<DefaultValue>* out);
  bool scalar_literal(const Expr& expression, DefaultValue* out);
  // F5: true when `expression` is a literal zero (`0`/`0.0`), the one value
  // that stores into a closure as the empty packet.
  bool zero_literal(const Expr& expression) const;
  bool to_int(const ExprValue& input, const SourceSpan& span,
              ExprValue* out);
  bool to_float(const ExprValue& input, const SourceSpan& span,
                ExprValue* out);
  int count_ops(const std::vector<ir::Stmt>& body) const;

  const ast::Module& module_;
  const CompileOptions& options_;
  const SourceManager& sources_;
  DiagnosticSink* diagnostics_ = nullptr;
  ir::Module* out_ = nullptr;
  ShaderRole* inferred_role_ = nullptr;

  std::vector<std::map<std::string, int>> scopes_;
  std::vector<std::map<std::string, std::string>> struct_scopes_;
  std::map<std::string, int> builtin_globals_;
  std::map<std::string, int> literal_constants_;
  std::map<std::string, int> name_suffixes_;
  // F3c structs: source struct declarations keyed by name, live struct
  // instances keyed by their dotted prefix, and each flattened leaf field's
  // value index keyed by its full dotted name ("o.inner.rgb"). A struct
  // instance is a name for its leaves — never a whole value — matching the
  // symbols oslc emits for struct locals.
  std::map<std::string, const ast::StructDecl*> structs_;
  std::map<std::string, StructVar> struct_vars_;
  std::map<std::string, int> dotted_values_;
  // Statement sink stack. `body_` is the shader body at the bottom; nested
  // `if`/loop regions push their own `ir::Stmt` member so branch and loop
  // statements land inside the control-flow node instead of the enclosing
  // block.
  std::vector<ir::Stmt> body_;
  std::vector<std::vector<ir::Stmt>*> targets_;
  int loop_depth_ = 0;
  // OSL allows a bare global as a parameter default (`vector Vector = P`).
  // oslc records such a parameter with a zero default plus an `%initexpr`
  // hint and writes a `code <param>` section that assigns the global. The
  // init is pending until every parameter exists so the value order matches
  // `.oso` (params/oparams, then globals), then becomes its own function.
  struct ParamInit {
    int param_index = -1;
    std::string global_name;
    SourceSpan span;
    TypeSpec type;
  };
  std::vector<ParamInit> param_inits_;
  std::vector<ir::Function> param_init_functions_;
  int temp_counter_ = 0;
  int const_counter_ = 0;
  const ast::FunctionDecl* shader_ = nullptr;
  // F5: the body referenced the global `Ci`. Role inference promotes the
  // program to the closure role, and the emitter materialises `Ci` as the
  // writable Stage B packet.
  bool uses_ci_ = false;

  // ── F3b user functions ────────────────────────────────────────────────────
  // Every declared non-shader function, in declaration order (top-level ones
  // up front; nested declarations register when their `kFunction` statement
  // lowers, so OSL's declare-before-use rule holds). Overloads share a name
  // and are selected by arity at the call site.
  std::vector<const ast::FunctionDecl*> functions_;
  // State while a callee body is being lowered inline. `return_target_` is the
  // result local a valued `return` assigns; -1 outside an inlined body.
  int return_target_ = -1;
  TypeSpec return_type_;
  bool in_inline_ = false;
  int inline_depth_ = 0;
  static constexpr int kMaxInlineDepth = 64;
  // F3c: flattening recursion limit; a self-referential struct declaration
  // cannot lower to a finite leaf list.
  static constexpr int kMaxStructNesting = 32;
};

int Lowerer::add_value(const std::string& name, const TypeSpec& type,
                       SymbolKind kind,
                       std::vector<DefaultValue> defaults) {
  ir::Value value;
  value.name = name;
  value.type = type;
  value.kind = kind;
  value.defaults = std::move(defaults);
  value.is_constant = kind == SymbolKind::kConst;
  value.is_input_param = kind == SymbolKind::kParam;
  value.is_output_param = kind == SymbolKind::kOutputParam;
  value.is_global = kind == SymbolKind::kGlobal;
  const int index = static_cast<int>(out_->values.size());
  out_->values.push_back(std::move(value));
  return index;
}

int Lowerer::add_constant(const TypeSpec& type, DefaultValue value) {
  const std::string key = type_spec_name(type) + "|" + value.text;
  auto found = literal_constants_.find(key);
  if (found != literal_constants_.end()) return found->second;
  const int index = add_value("$const" + std::to_string(++const_counter_), type,
                              SymbolKind::kConst, {std::move(value)});
  literal_constants_[key] = index;
  return index;
}

int Lowerer::add_temp(const TypeSpec& type) {
  return add_value("$tmp" + std::to_string(++temp_counter_), type,
                   SymbolKind::kTemp);
}

void Lowerer::emit_op(const std::string& op, const SourceSpan& span,
                      std::vector<int> args) {
  ir::Stmt statement;
  statement.kind = ir::Stmt::Kind::kOp;
  statement.line = static_cast<int>(span.begin.line);
  statement.op.op = op;
  statement.op.args = std::move(args);
  statement.op.line = static_cast<int>(span.begin.line);
  emit_stmt(std::move(statement));
}

void Lowerer::emit_stmt(ir::Stmt statement) {
  targets_.back()->push_back(std::move(statement));
}

int Lowerer::lookup(const std::string& name) const {
  for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
    auto found = scope->find(name);
    if (found != scope->end()) return found->second;
  }
  return -1;
}

bool Lowerer::lookup_struct(const std::string& name, std::string* dotted) const {
  for (auto scope = struct_scopes_.rbegin(); scope != struct_scopes_.rend();
       ++scope) {
    auto found = scope->find(name);
    if (found != scope->end()) {
      *dotted = found->second;
      return true;
    }
  }
  return false;
}

// F3c structs: the declared struct for a type name, registered in run() so
// declare-before-use holds (a field can only name an already-declared struct).
const ast::StructDecl* Lowerer::find_struct(const std::string& name) const {
  auto found = structs_.find(name);
  return found == structs_.end() ? nullptr : found->second;
}

const StructVar* Lowerer::find_struct_var(const std::string& dotted) const {
  auto found = struct_vars_.find(dotted);
  return found == struct_vars_.end() ? nullptr : &found->second;
}

// Flattened leaf fields of a struct type, in declaration order, with each
// leaf's dotted path relative to `prefix`. A struct field recurses into the
// field's own declaration; a leaf field must be int/float or a triple type.
// Matrix/string/closure and array fields are named refusals, matching the F3c
// value subset the emitter and plan transport.
bool Lowerer::flatten_struct(
    const TypeSpec& type, const std::string& prefix, const SourceSpan& span,
    std::vector<std::pair<std::string, TypeSpec>>* leaves, int depth) {
  const ast::StructDecl* decl = find_struct(type.struct_name);
  if (decl == nullptr) {
    return fail(span, "sema/unknown-type",
                "struct '" + type.struct_name + "' is not declared");
  }
  if (decl->fields.empty()) {
    return fail(span, "sema/unsupported-type",
                "struct '" + decl->name + "' declares no fields");
  }
  if (depth > kMaxStructNesting) {
    return fail(span, "sema/unsupported-type",
                "struct '" + decl->name +
                    "' nests deeper than the F3c limit of " +
                    std::to_string(kMaxStructNesting) +
                    " (a self-referential struct cannot flatten)");
  }
  for (const ast::StructField& field : decl->fields) {
    TypeSpec field_type;
    if (!to_type_spec(field.type, &field_type) ||
        field_type.base == BaseType::kVoid) {
      return fail(field.span, "sema/unsupported-type",
                  "field '" + field.name + "' of struct '" + decl->name +
                      "' has an unsupported type");
    }
    if (field.type.kind == ast::TypeKind::kStruct) {
      const std::string child =
          prefix.empty() ? field.name : prefix + "." + field.name;
      if (!flatten_struct(field_type, child, field.span, leaves, depth + 1)) {
        return false;
      }
      continue;
    }
    if (field_type.array_len != 0 || field_type.closure ||
        !(is_scalar_numeric_type(field_type) || is_triple_type(field_type))) {
      return fail(field.span, "lower/struct-field-not-in-f3c",
                  "field '" + prefix + "." + field.name + "' has type '" +
                      type_spec_name(field_type) +
                      "', which the F3c struct slice does not store");
    }
    leaves->push_back({prefix.empty() ? field.name : prefix + "." + field.name,
                       field_type});
  }
  return true;
}

int Lowerer::resolve_identifier(const std::string& name, const SourceSpan& span,
                                TypeSpec* type) {
  const int local = lookup(name);
  if (local >= 0) {
    if (type) *type = out_->values[static_cast<size_t>(local)].type;
    return local;
  }

  auto global = builtin_globals_.find(name);
  if (global != builtin_globals_.end()) {
    if (type) *type = out_->values[static_cast<size_t>(global->second)].type;
    return global->second;
  }

  TypeSpec spec;
  if (name == "P") {
    spec.base = BaseType::kPoint;
  } else if (name == "N" || name == "Ng") {
    spec.base = BaseType::kNormal;
  } else if (name == "I" || name == "dPdu" || name == "dPdv") {
    spec.base = BaseType::kVector;
  } else if (name == "u" || name == "v" || name == "time") {
    spec.base = BaseType::kFloat;
  } else if (name == "Ci") {
    spec.base = BaseType::kColor;
    spec.closure = true;
  } else {
    fail(span, "sema/unknown-identifier",
         "identifier '" + name + "' is not declared");
    return -1;
  }
  if (spec.closure && name != "Ci") {
    fail(span, "lower/closures-not-in-f5",
         "closure value '" + name + "' is not in the F5 lowering subset");
    return -1;
  }
  const int index = add_value(name, spec, SymbolKind::kGlobal);
  builtin_globals_[name] = index;
  out_->globals.push_back(index);
  if (name == "Ci") uses_ci_ = true;
  if (type) *type = spec;
  return index;
}

std::string Lowerer::unique_local_name(const std::string& base) {
  bool used = lookup(base) >= 0;
  if (!used) {
    for (const ir::Value& value : out_->values) {
      if (value.name == base) {
        used = true;
        break;
      }
    }
  }
  if (!used) return base;
  std::string candidate;
  do {
    candidate = base + "_" + std::to_string(++name_suffixes_[base]);
  } while (lookup(candidate) >= 0);
  return candidate;
}

// F3c structs: a struct instance's internal name must keep every dotted leaf
// name unique across the whole program (`p.x` is a value name), because the
// flattened leaves are ordinary values keyed by their dotted name.
std::string Lowerer::unique_struct_instance_name(
    const std::string& base,
    const std::vector<std::pair<std::string, TypeSpec>>& leaves) {
  std::string candidate = unique_local_name(base);
  while (true) {
    bool taken = false;
    for (const auto& leaf : leaves) {
      if (dotted_values_.count(candidate + "." + leaf.first) != 0) {
        taken = true;
        break;
      }
    }
    if (!taken) break;
    candidate = unique_local_name(candidate);
  }
  return candidate;
}

bool Lowerer::default_values(const Expr& expression, const TypeSpec& type,
                             std::vector<DefaultValue>* out) {
  DefaultValue literal;
  if (expression.kind == Expr::Kind::kIdentifier &&
      (expression.text == "true" || expression.text == "false")) {
    literal.kind = DefaultValue::Kind::kInt;
    literal.text = expression.text == "true" ? "1" : "0";
    out->push_back(std::move(literal));
    return true;
  }
  if (expression.kind == Expr::Kind::kInt ||
      expression.kind == Expr::Kind::kFloat ||
      expression.kind == Expr::Kind::kString) {
    if (!scalar_literal(expression, &literal)) return false;
    out->push_back(std::move(literal));
    return true;
  }
  if (expression.kind == Expr::Kind::kUnary &&
      expression.text == "-" && expression.operands.size() == 1) {
    if (!default_values(expression.operands[0], type, out)) return false;
    for (DefaultValue& value : *out) value.text = "-" + value.text;
    return true;
  }
  if (expression.kind == Expr::Kind::kCall &&
      !expression.operands.empty() &&
      expression.operands[0].kind == Expr::Kind::kIdentifier) {
    const std::string& name = expression.operands[0].text;
    TypeSpec constructor_type;
    if (!type_spec_from_keyword(name, &constructor_type)) {
      return fail(expression.span, "sema/default-not-constant",
                  "default value for '" + type_spec_name(type) +
                      "' calls '" + name +
                      "', which is not a constant constructor");
    }
    if (!assignment_compatible(constructor_type, type)) {
      return fail(expression.span, "sema/type-mismatch",
                  "default value for '" + type_spec_name(type) +
                      "' constructs '" + type_spec_name(constructor_type) +
                      "'");
    }
    if (is_triple_type(constructor_type)) {
      for (const Expr& argument : expression.args) {
        if (!scalar_literal(argument, &literal)) {
          return fail(argument.span, "sema/default-not-constant",
                      "vector default components must be numeric literals");
        }
        out->push_back(std::move(literal));
      }
      if (out->empty() || out->size() > 3) {
        return fail(expression.span, "sema/default-not-constant",
                    "a vector default needs one to three literal components");
      }
      return true;
    }
    if (expression.args.size() != 1 ||
        !scalar_literal(expression.args[0], &literal)) {
      return fail(expression.span, "sema/default-not-constant",
                  "scalar default must be a numeric or string literal");
    }
    out->push_back(std::move(literal));
    return true;
  }
  return fail(expression.span, "sema/default-not-constant",
              "default value is not a literal or literal constructor");
}

// F3c: an array parameter default is an initializer list of constant
// elements. Each element goes through the scalar/triple default rules, so the
// emitted defaults flatten to one entry per scalar component in declaration
// order.
bool Lowerer::array_default_values(const Expr& expression, const TypeSpec& type,
                                   std::vector<DefaultValue>* out) {
  if (expression.kind != Expr::Kind::kInitList) {
    return fail(expression.span, "lower/array-default-not-in-f3c",
                "an array parameter default must be an initializer list");
  }
  if (static_cast<int>(expression.args.size()) != type.array_len) {
    return fail(expression.span, "sema/array-initializer-length",
                "array default has " +
                    std::to_string(expression.args.size()) +
                    " element(s), expected " + std::to_string(type.array_len));
  }
  TypeSpec element = type;
  element.array_len = 0;
  for (const Expr& item : expression.args) {
    if (!default_values(item, element, out)) return false;
  }
  return true;
}

bool Lowerer::scalar_literal(const Expr& expression, DefaultValue* out) {
  switch (expression.kind) {
    case Expr::Kind::kInt:
      out->kind = DefaultValue::Kind::kInt;
      out->text = expression.text;
      return true;
    case Expr::Kind::kFloat:
      out->kind = DefaultValue::Kind::kFloat;
      out->text = expression.text;
      return true;
    case Expr::Kind::kString:
      out->kind = DefaultValue::Kind::kString;
      out->text = expression.text;
      return true;
    default:
      return false;
  }
}

bool Lowerer::zero_literal(const Expr& expression) const {
  if (expression.kind == Expr::Kind::kInt)
    return is_zero_literal_text(DefaultValue::Kind::kInt, expression.text);
  if (expression.kind == Expr::Kind::kFloat)
    return is_zero_literal_text(DefaultValue::Kind::kFloat, expression.text);
  return false;
}

bool Lowerer::lower_statements(const std::vector<Stmt>& statements) {
  for (const Stmt& statement : statements) {
    if (!lower_stmt(statement)) return false;
  }
  return true;
}

bool Lowerer::lower_block(const std::vector<Stmt>& statements) {
  push_scope();
  if (!lower_statements(statements)) {
    pop_scope();
    return false;
  }
  pop_scope();
  return true;
}

bool Lowerer::lower_region(const std::vector<Stmt>& statements,
                           std::vector<ir::Stmt>* out, bool scoped) {
  if (scoped) push_scope();
  targets_.push_back(out);
  const bool lowered = lower_statements(statements);
  targets_.pop_back();
  if (scoped) pop_scope();
  return lowered;
}

bool Lowerer::lower_stmt(const Stmt& statement) {
  switch (statement.kind) {
    case Stmt::Kind::kBlock:
      return lower_block(statement.body);
    case Stmt::Kind::kDecl:
      for (const ast::VarDecl& declaration : statement.declarations)
        if (!lower_declaration(declaration)) return false;
      return true;
    case Stmt::Kind::kExpr:
      return lower_expression_statement(statement.expr);
    case Stmt::Kind::kEmpty:
      return true;
    case Stmt::Kind::kReturn: {
      const bool valued = !(statement.expr.kind == Expr::Kind::kIdentifier &&
                            statement.expr.text.empty());
      if (valued && !in_inline_) {
        return fail(statement.span, "sema/return-value-in-shader",
                    "the shader body cannot return a value; assign to an "
                    "output parameter instead");
      }
      if (valued && return_type_.base == BaseType::kVoid) {
        return fail(statement.span, "sema/return-value-in-void-function",
                    "a void function cannot return a value");
      }
      if (valued) {
        ExprValue value;
        if (!expr(statement.expr, &value, &return_type_)) return false;
        if (!assignment_compatible(value.type, return_type_)) {
          return fail(statement.span, "sema/type-mismatch",
                      "cannot return '" + type_spec_name(value.type) +
                          "' from a function returning '" +
                          type_spec_name(return_type_) + "'");
        }
        emit_op("assign", statement.span, {return_target_, value.value});
      } else if (in_inline_ && return_type_.base != BaseType::kVoid) {
        return fail(statement.span, "sema/return-missing-value",
                    "a function returning '" + type_spec_name(return_type_) +
                        "' must return a value");
      }
      {
        ir::Stmt result;
        result.kind = ir::Stmt::Kind::kReturn;
        result.line = static_cast<int>(statement.span.begin.line);
        emit_stmt(std::move(result));
      }
      return true;
    }
    case Stmt::Kind::kFunction: {
      // F3b: a nested function definition registers for later inlining. OSL
      // requires a function to be declared before its caller, so sequential
      // registration keeps the visibility rule.
      const ast::FunctionDecl& function = statement.function;
      if (function.is_shader) {
        return fail(statement.span, "lower/nested-shader",
                    "a shader declaration cannot be nested in a body");
      }
      if (!function.has_body) {
        return fail(statement.span, "lower/function-prototype-not-in-f3b",
                    "function prototype '" + function.name +
                        "' has no body to inline");
      }
      functions_.push_back(&function);
      return true;
    }
    case Stmt::Kind::kIf: {
      ExprValue condition;
      if (!condition_value(statement.expr, statement.span, &condition)) {
        return false;
      }
      ir::Stmt result;
      result.kind = ir::Stmt::Kind::kIf;
      result.line = static_cast<int>(statement.span.begin.line);
      result.cond = condition.value;
      if (!lower_region(statement.body, &result.then_body)) return false;
      if (!lower_region(statement.else_body, &result.else_body)) return false;
      emit_stmt(std::move(result));
      return true;
    }
    case Stmt::Kind::kFor: {
      ir::Stmt result;
      result.kind = ir::Stmt::Kind::kLoop;
      result.loop_kind = ir::LoopKind::kFor;
      result.line = static_cast<int>(statement.span.begin.line);
      // One scope covers the whole loop header so a `for (int i = …)` init
      // stays visible in the condition, the body and the iteration
      // expression. The condition therefore lowers after the init.
      push_scope();
      if (!lower_region(statement.init, &result.init, /*scoped=*/false)) {
        pop_scope();
        return false;
      }
      // The condition must re-evaluate on every iteration: lower its
      // expression into `cond_body`, which the emitter emits inside the loop
      // right before the break test. Lowering it into the enclosing body
      // (eagerly) would compute the guard once and loop forever when it
      // starts true.
      if (!condition_region(statement.expr, statement.span, &result)) {
        pop_scope();
        return false;
      }
      ++loop_depth_;
      const bool body_lowered =
          lower_region(statement.body, &result.body, /*scoped=*/false);
      --loop_depth_;
      if (!body_lowered) {
        pop_scope();
        return false;
      }
      std::vector<Stmt> iteration;
      if (!(statement.iter.kind == Expr::Kind::kIdentifier &&
            statement.iter.text.empty())) {
        Stmt iter_statement;
        iter_statement.kind = Stmt::Kind::kExpr;
        iter_statement.span = statement.iter.span;
        iter_statement.expr = statement.iter;
        iteration.push_back(std::move(iter_statement));
      }
      ++loop_depth_;
      const bool iter_lowered =
          lower_region(iteration, &result.iter, /*scoped=*/false);
      --loop_depth_;
      if (!iter_lowered) {
        pop_scope();
        return false;
      }
      pop_scope();
      emit_stmt(std::move(result));
      return true;
    }
    case Stmt::Kind::kWhile: {
      ir::Stmt result;
      result.kind = ir::Stmt::Kind::kLoop;
      result.loop_kind = ir::LoopKind::kWhile;
      result.line = static_cast<int>(statement.span.begin.line);
      // Same per-iteration rule as `for`: the guard lives in `cond_body`.
      if (!condition_region(statement.expr, statement.span, &result)) {
        return false;
      }
      push_scope();
      ++loop_depth_;
      const bool body_lowered =
          lower_region(statement.body, &result.body, /*scoped=*/false);
      --loop_depth_;
      pop_scope();
      if (!body_lowered) return false;
      emit_stmt(std::move(result));
      return true;
    }
    case Stmt::Kind::kDoWhile: {
      ir::Stmt result;
      result.kind = ir::Stmt::Kind::kLoop;
      result.loop_kind = ir::LoopKind::kDoWhile;
      result.line = static_cast<int>(statement.span.begin.line);
      // do/while runs the body first and checks the condition after it, so
      // `iter` stays empty — but the guard itself still re-evaluates per
      // iteration through `cond_body` (the emitter emits it after the body).
      if (!condition_region(statement.expr, statement.span, &result)) {
        return false;
      }
      push_scope();
      ++loop_depth_;
      const bool body_lowered =
          lower_region(statement.body, &result.body, /*scoped=*/false);
      --loop_depth_;
      pop_scope();
      if (!body_lowered) return false;
      emit_stmt(std::move(result));
      return true;
    }
    case Stmt::Kind::kBreak:
    case Stmt::Kind::kContinue: {
      if (loop_depth_ == 0) {
        return fail(statement.span, "sema/break-outside-loop",
                    statement.kind == Stmt::Kind::kBreak
                        ? "'break' outside a loop"
                        : "'continue' outside a loop");
      }
      ir::Stmt result;
      result.kind = statement.kind == Stmt::Kind::kBreak
                        ? ir::Stmt::Kind::kBreak
                        : ir::Stmt::Kind::kContinue;
      result.line = static_cast<int>(statement.span.begin.line);
      emit_stmt(std::move(result));
      return true;
    }
  }
  return fail(statement.span, "lower/unsupported-statement",
              "statement is not in the F2 lowering subset");
}

bool Lowerer::lower_declaration(const ast::VarDecl& declaration) {
  TypeSpec type;
  if (!to_type_spec(declaration.type, &type)) {
    return fail(declaration.span, "sema/unsupported-type",
                "local '" + declaration.name + "' has an unsupported type");
  }
  // F3c structs: a struct local flattens to dotted leaves; a struct array
  // local is beyond the slice and refuses by name.
  if (type.base == BaseType::kStruct) {
    if (type.array_len != 0) {
      return fail(declaration.span, "lower/struct-array-not-in-f3c",
                  "local '" + declaration.name +
                      "' is a struct array; struct arrays are not in the "
                      "F3c subset");
    }
    return struct_local(declaration);
  }
  if (type.closure) {
    // F5: `closure color` locals are one packet value. The emitter declares
    // them zeroed and handles assignment, constructor, and arithmetic ops.
    if (type.array_len != 0) {
      return fail(declaration.span, "lower/closure-array-not-in-f5",
                  "local '" + declaration.name +
                      "' is a closure array; closure arrays are not in the "
                      "F5 closure-packet slice");
    }
    if (type.base != BaseType::kColor) {
      return fail(declaration.span, "sema/unsupported-type",
                  "local '" + declaration.name +
                      "' is not `closure color`; the Stage B packet has no "
                      "other closure type");
    }
    const std::string internal = unique_local_name(declaration.name);
    const int index = add_value(internal, type, SymbolKind::kLocal);
    bind(declaration.name, index);
    if (!declaration.has_init) return true;
    ExprValue stored;
    return assign_to(index, type, declaration.init, "=", declaration.span,
                     &stored);
  }
  if (type.array_len == -1) {
    return fail(declaration.span, "lower/unsized-array",
                "local '" + declaration.name +
                    "' has an unsized array type; a local array needs a "
                    "fixed size");
  }
  TypeSpec element = type;
  element.array_len = 0;
  const bool array = type.array_len > 0;
  // F4c: a scalar matrix local carries the transform matrix form. Arrays of
  // matrices stay outside the slice.
  const bool matrix = !array && type.base == BaseType::kMatrix;
  if (!is_scalar_numeric_type(array ? element : type) &&
      !is_triple_type(array ? element : type) && !matrix) {
    return fail(declaration.span, "sema/unsupported-type",
                "local '" + declaration.name + "' has type '" +
                    type_spec_name(type) + "', which F3c does not lower");
  }
  const std::string internal = unique_local_name(declaration.name);
  const int index = add_value(internal, type, SymbolKind::kLocal);
  bind(declaration.name, index);
  if (!declaration.has_init) return true;
  if (array) return array_initializer(declaration, index, type);
  ExprValue value;
  if (!expr(declaration.init, &value, &type)) return false;
  if (!assignment_compatible(value.type, type)) {
    return fail(declaration.span, "sema/type-mismatch",
                "cannot initialize '" + declaration.name + "' of type '" +
                    type_spec_name(type) + "' from '" +
                    type_spec_name(value.type) + "'");
  }
  emit_op("assign", declaration.span, {index, value.value});
  return true;
}

// F3c: a struct local is oslc's flattened encoding — one `local` value per
// leaf field named `<var>.<path>` (`tint.rgb`, `o.inner.a`); the aggregate
// owns no value. The emitter zero-initializes each leaf local, which is OSL's
// "locals start zeroed" rule.
bool Lowerer::struct_local(const ast::VarDecl& declaration) {
  TypeSpec type;
  if (!to_type_spec(declaration.type, &type)) {
    return fail(declaration.span, "sema/unsupported-type",
                "local '" + declaration.name + "' has an unsupported type");
  }
  std::vector<std::pair<std::string, TypeSpec>> leaves;
  if (!flatten_struct(type, "", declaration.span, &leaves)) return false;
  const std::string internal = unique_struct_instance_name(declaration.name,
                                                          leaves);
  StructVar instance;
  instance.name = internal;
  instance.type = type;
  for (const auto& leaf : leaves) {
    const std::string name = internal + "." + leaf.first;
    const int index = add_value(name, leaf.second, SymbolKind::kLocal);
    dotted_values_[name] = index;
    instance.leaves.push_back({leaf.first, index});
  }
  struct_vars_[internal] = std::move(instance);
  bind_struct(declaration.name, internal);
  if (!declaration.has_init) return true;
  if (declaration.init.kind == Expr::Kind::kInitList) {
    return struct_initializer(internal, type, declaration.init);
  }
  // A struct constructor call (`color4(c, 0.5)`) is oslc's other spelling of
  // the same per-leaf initializer.
  if (declaration.init.kind == Expr::Kind::kCall &&
      !declaration.init.operands.empty() &&
      declaration.init.operands[0].kind == Expr::Kind::kIdentifier &&
      declaration.init.operands[0].text == type.struct_name) {
    return struct_initializer(internal, type, declaration.init);
  }
  ExprValue value;
  if (!expr(declaration.init, &value)) return false;
  if (value.dotted.empty() || value.type.struct_name != type.struct_name) {
    return fail(declaration.span, "sema/type-mismatch",
                "cannot initialize struct '" + declaration.name + "' of type '" +
                    type_spec_name(type) + "' from '" +
                    type_spec_name(value.type) + "'");
  }
  return struct_copy(internal, type, value.dotted, declaration.span);
}

// F3c: `color4 tint = { color(1,0,0), 0.5 }` lowers to one `assign` per leaf
// in flattened order; a nested struct field takes a nested list (`{ {c, 0.5},
// 2.0 }`) or a nested constructor call (`color4(...)`, which oslc lowers the
// same way). The list must have one item per field of the struct it
// initializes.
bool Lowerer::struct_initializer(const std::string& prefix, const TypeSpec& type,
                                 const Expr& init) {
  const ast::StructDecl* decl = find_struct(type.struct_name);
  if (decl == nullptr) {
    return fail(init.span, "sema/unknown-type",
                "struct '" + type.struct_name + "' is not declared");
  }
  const std::vector<Expr>* items = nullptr;
  if (init.kind == Expr::Kind::kInitList) {
    items = &init.args;
  } else if (init.kind == Expr::Kind::kCall && !init.operands.empty() &&
             init.operands[0].kind == Expr::Kind::kIdentifier &&
             init.operands[0].text == type.struct_name) {
    // A struct constructor call (`color4(c, 0.5)`) is oslc's other spelling
    // of the same per-leaf assigns.
    items = &init.args;
  } else {
    return fail(init.span, "sema/type-mismatch",
                "struct '" + decl->name +
                    "' initializes from an initializer list or a '" +
                    decl->name + "(...)' constructor call");
  }
  if (items->size() != decl->fields.size()) {
    return fail(init.span, "sema/struct-initializer-length",
                "struct '" + decl->name + "' has " +
                    std::to_string(decl->fields.size()) +
                    " field(s) but the initializer has " +
                    std::to_string(items->size()));
  }
  for (std::size_t i = 0; i < decl->fields.size(); ++i) {
    const ast::StructField& field = decl->fields[i];
    const Expr& item = (*items)[i];
    TypeSpec field_type;
    if (!to_type_spec(field.type, &field_type)) {
      return fail(field.span, "sema/unsupported-type",
                  "field '" + field.name + "' of struct '" + decl->name +
                      "' has an unsupported type");
    }
    const std::string child = prefix + "." + field.name;
    if (field.type.kind == ast::TypeKind::kStruct) {
      const bool nested_aggregate =
          item.kind == Expr::Kind::kInitList ||
          (item.kind == Expr::Kind::kCall && !item.operands.empty() &&
           item.operands[0].kind == Expr::Kind::kIdentifier &&
           item.operands[0].text == field_type.struct_name);
      if (!nested_aggregate) {
        return fail(item.span, "sema/type-mismatch",
                    "field '" + child + "' of type '" +
                        type_spec_name(field_type) +
                        "' needs a nested initializer list or constructor "
                        "call");
      }
      if (!struct_initializer(child, field_type, item)) return false;
      continue;
    }
    ExprValue value;
    if (!expr(item, &value, &field_type)) return false;
    if (!assignment_compatible(value.type, field_type)) {
      return fail(item.span, "sema/type-mismatch",
                  "cannot initialize field '" + child + "' of type '" +
                      type_spec_name(field_type) + "' from '" +
                      type_spec_name(value.type) + "'");
    }
    emit_op("assign", item.span, {dotted_values_[child], value.value});
  }
  return true;
}

// F3c: oslc lowers `copy = tint` to one `assign` per flattened leaf, in
// declaration order. Both prefixes name instances of the same declared type.
bool Lowerer::struct_copy(const std::string& destination, const TypeSpec& type,
                          const std::string& source, const SourceSpan& span) {
  const StructVar* dst = find_struct_var(destination);
  const StructVar* src = find_struct_var(source);
  if (dst == nullptr || src == nullptr) {
    return fail(span, "lower/aggregate-not-in-f3c",
                "struct instance '" + (dst == nullptr ? destination : source) +
                    "' is not a live F3c struct");
  }
  if (dst->leaves.size() != src->leaves.size()) {
    return fail(span, "sema/type-mismatch",
                "cannot assign '" + type_spec_name(src->type) + "' to '" +
                    type_spec_name(dst->type) + "'");
  }
  for (std::size_t i = 0; i < dst->leaves.size(); ++i) {
    if (dst->leaves[i].first != src->leaves[i].first) {
      return fail(span, "sema/type-mismatch",
                  "cannot assign '" + type_spec_name(src->type) + "' to '" +
                      type_spec_name(dst->type) + "'");
    }
    emit_op("assign", span, {dst->leaves[i].second, src->leaves[i].second});
  }
  (void)type;
  return true;
}

// F3c: `o.inner` registers the sub-struct instance one field deeper, sharing
// the parent's flattened leaf values with the field prefix stripped, so field
// reads and whole-struct copies through a nested path resolve like a top-level
// instance.
bool Lowerer::derive_struct_var(const std::string& dotted,
                                const std::string& field) {
  const StructVar* parent = find_struct_var(dotted);
  if (parent == nullptr) return false;
  const ast::StructDecl* decl = find_struct(parent->type.struct_name);
  if (decl == nullptr) return false;
  const ast::StructField* target = nullptr;
  for (const ast::StructField& field_decl : decl->fields) {
    if (field_decl.name == field) target = &field_decl;
  }
  if (target == nullptr || target->type.kind != ast::TypeKind::kStruct) {
    return false;
  }
  TypeSpec field_type;
  if (!to_type_spec(target->type, &field_type)) return false;
  const std::string child = dotted + "." + field;
  StructVar instance;
  instance.name = child;
  instance.type = field_type;
  const std::string prefix = field + ".";
  for (const auto& leaf : parent->leaves) {
    if (leaf.first.rfind(prefix, 0) != 0) continue;
    instance.leaves.push_back({leaf.first.substr(prefix.size()), leaf.second});
  }
  struct_vars_[child] = std::move(instance);
  return true;
}

// F3c: a struct **input** parameter. The container value carries no default
// and owns no storage lane (the emitter and plan skip it by name prefix,
// `is_struct_container`); the dotted field params after it carry the
// defaults, in declaration order, exactly the symbols oslc emits. The
// parameter name binds as a dotted struct instance so the body reads and
// assigns through `Cin.rgb` like a struct local.
bool Lowerer::lower_struct_param(const ast::Param& param, const TypeSpec& type) {
  std::vector<std::pair<std::string, TypeSpec>> leaves;
  if (!flatten_struct(type, "", param.span, &leaves)) return false;
  const int container = add_value(param.name, type, SymbolKind::kParam);
  bind_struct(param.name, param.name);
  out_->params.push_back(container);
  const Expr* init =
      param.has_default &&
              param.default_value.kind == Expr::Kind::kInitList
          ? &param.default_value
          : nullptr;
  if (param.has_default && init == nullptr) {
    return fail(param.default_value.span, "lower/struct-default-not-in-f3c",
                "struct parameter '" + param.name + "' of type '" +
                    type_spec_name(type) +
                    "' needs an initializer-list default matching its "
                    "fields");
  }
  return lower_struct_param_fields(param.name, type, init, param.span);
}

// Recursively emits one struct level: nested struct containers first, then
// each leaf field param with its default. `init` is the matching initializer
// list (or null for zero defaults).
bool Lowerer::lower_struct_param_fields(const std::string& prefix,
                                        const TypeSpec& type, const Expr* init,
                                        const SourceSpan& span) {
  const ast::StructDecl* decl = find_struct(type.struct_name);
  if (decl == nullptr) {
    return fail(span, "sema/unknown-type",
                "struct '" + type.struct_name + "' is not declared");
  }
  if (init != nullptr && init->args.size() != decl->fields.size()) {
    return fail(init->span, "sema/struct-initializer-length",
                "struct '" + decl->name + "' has " +
                    std::to_string(decl->fields.size()) +
                    " field(s) but the initializer has " +
                    std::to_string(init->args.size()));
  }
  for (std::size_t i = 0; i < decl->fields.size(); ++i) {
    const ast::StructField& field = decl->fields[i];
    TypeSpec field_type;
    if (!to_type_spec(field.type, &field_type)) {
      return fail(field.span, "sema/unsupported-type",
                  "field '" + field.name + "' of struct '" + decl->name +
                      "' has an unsupported type");
    }
    const Expr* item =
        init != nullptr && i < init->args.size() ? &init->args[i] : nullptr;
    const std::string full = prefix + "." + field.name;
    if (field.type.kind == ast::TypeKind::kStruct) {
      // A nested struct field is a container of its own (oslc emits `param
      // struct color4 B.inner`); its dotted leaves follow.
      const int nested = add_value(full, field_type, SymbolKind::kParam);
      out_->params.push_back(nested);
      if (!lower_struct_param_fields(full, field_type, item, field.span)) {
        return false;
      }
      continue;
    }
    std::vector<DefaultValue> defaults;
    if (item == nullptr) {
      // No authored default: zero field defaults (oslc refuses a struct
      // parameter without an initializer; the frontend lowers instead).
      const int components = is_triple_type(field_type) ? 3 : 1;
      for (int c = 0; c < components; ++c) {
        DefaultValue zero;
        zero.kind = field_type.base == BaseType::kInt
                        ? DefaultValue::Kind::kInt
                        : DefaultValue::Kind::kFloat;
        zero.text = "0";
        defaults.push_back(zero);
      }
    } else if (!default_values(*item, field_type, &defaults)) {
      return false;
    }
    const int index =
        add_value(full, field_type, SymbolKind::kParam, std::move(defaults));
    dotted_values_[full] = index;
    out_->params.push_back(index);
  }

  // A struct parameter is also a live dotted instance for body reads and
  // assignments (`Cin.rgb`, `B.inner.rgb`). The flattened leaves were just
  // emitted into `dotted_values_`, so bind the container now that they exist.
  std::vector<std::pair<std::string, TypeSpec>> leaves;
  if (!flatten_struct(type, "", span, &leaves)) return false;
  StructVar instance;
  instance.name = prefix;
  instance.type = type;
  for (const auto& leaf : leaves) {
    auto found = dotted_values_.find(prefix + "." + leaf.first);
    if (found == dotted_values_.end()) {
      return fail(span, "lower/aggregate-not-in-f3c",
                  "struct parameter '" + prefix + "." + leaf.first +
                      "' has no live F3c value");
    }
    instance.leaves.push_back({leaf.first, found->second});
  }
  struct_vars_[prefix] = std::move(instance);
  return true;
}

// F3c: `float a[3] = {x, y, z}` lowers to one `aassign` per element, matching
// oslc's encoding. A shorter list leaves the remaining elements at the zero
// the emitter initializes array locals with; a longer list is refused. An
// initializer that is another array is an element-wise copy, because MSL
// arrays have no assignment operator.
bool Lowerer::array_initializer(const ast::VarDecl& declaration, int target,
                                const TypeSpec& type) {
  TypeSpec element = type;
  element.array_len = 0;
  if (declaration.init.kind == Expr::Kind::kInitList) {
    const std::vector<Expr>& items = declaration.init.args;
    if (static_cast<int>(items.size()) > type.array_len) {
      return fail(declaration.init.span, "sema/array-initializer-too-long",
                  "array '" + declaration.name + "' has " +
                      std::to_string(type.array_len) +
                      " element(s) but the initializer has " +
                      std::to_string(items.size()));
    }
    for (int i = 0; i < type.array_len; ++i) {
      const int element_index = add_int_constant(i, declaration.init.span);
      int stored = -1;
      if (static_cast<std::size_t>(i) < items.size()) {
        ExprValue item;
        if (!expr(items[static_cast<std::size_t>(i)], &item, &element)) {
          return false;
        }
        if (!assignment_compatible(item.type, element)) {
          return fail(items[static_cast<std::size_t>(i)].span,
                      "sema/type-mismatch",
                      "element " + std::to_string(i) + " of '" +
                          declaration.name + "' has type '" +
                          type_spec_name(item.type) +
                          "', which cannot initialize '" +
                          type_spec_name(element) + "'");
        }
        stored = item.value;
      } else {
        stored = add_zero_constant(element, declaration.init.span);
      }
      emit_op("aassign", declaration.span, {target, element_index, stored});
    }
    return true;
  }

  ExprValue source;
  if (!expr(declaration.init, &source)) return false;
  if (!assignment_compatible(source.type, type)) {
    return fail(declaration.span, "sema/type-mismatch",
                "cannot initialize array '" + declaration.name + "' of type '" +
                    type_spec_name(type) + "' from '" +
                    type_spec_name(source.type) + "'");
  }
  return array_copy(target, source.value, type, declaration.span);
}

bool Lowerer::array_copy(int destination, int source, const TypeSpec& type,
                         const SourceSpan& span) {
  TypeSpec element = type;
  element.array_len = 0;
  for (int i = 0; i < type.array_len; ++i) {
    const int element_index = add_int_constant(i, span);
    const int temporary = add_temp(element);
    emit_op("aref", span, {temporary, source, element_index});
    emit_op("aassign", span, {destination, element_index, temporary});
  }
  return true;
}

bool Lowerer::lower_expression_statement(const Expr& expression) {
  // A call to a void user function is a valid statement; `expr()` refuses
  // void results in value position, so lower it directly here.
  if (expression.kind == Expr::Kind::kCall &&
      expression.operands.size() == 1 &&
      expression.operands[0].kind == Expr::Kind::kIdentifier) {
    const std::string& name = expression.operands[0].text;
    TypeSpec unused;
    if (!type_spec_from_keyword(name, &unused)) {
      const ast::FunctionDecl* function =
          find_user_function(name, expression.args.size());
      if (function != nullptr && function->has_body &&
          function->return_type.kind == ast::TypeKind::kVoid) {
        ExprValue ignored;
        return user_call(*function, expression, &ignored);
      }
    }
  }
  ExprValue value;
  return expr(expression, &value);
}

bool Lowerer::condition_value(const Expr& expression, const SourceSpan& span,
                              ExprValue* out) {
  if (expression.kind == Expr::Kind::kIdentifier && expression.text.empty()) {
    TypeSpec type;
    type.base = BaseType::kInt;
    DefaultValue value;
    value.kind = DefaultValue::Kind::kInt;
    value.text = "1";
    out->value = add_constant(type, std::move(value));
    out->type = type;
    return true;
  }
  if (!expr(expression, out)) return false;
  if (out->type.base == BaseType::kInt) return true;
  if (!is_scalar_numeric_type(out->type)) {
    return fail(span, "sema/type-mismatch",
                "a condition must be a scalar int or float, got '" +
                    type_spec_name(out->type) + "'");
  }
  ExprValue converted;
  if (!to_int(*out, span, &converted)) return false;
  *out = converted;
  return true;
}

bool Lowerer::condition_region(const Expr& expression, const SourceSpan& span,
                               ir::Stmt* loop) {
  ExprValue condition;
  targets_.push_back(&loop->cond_body);
  const bool lowered = condition_value(expression, span, &condition);
  targets_.pop_back();
  if (!lowered) return false;
  loop->cond = condition.value;
  return true;
}

bool Lowerer::component_index(const Expr& expression, const ExprValue& base,
                              ExprValue* out) {
  const Expr& index = expression.operands[1];
  if (index.kind != Expr::Kind::kInt) {
    return fail(index.span, "lower/index-not-constant",
                "component index must be a constant int in F3a");
  }
  int value = 0;
  try {
    value = std::stoi(index.text);
  } catch (...) {
    return fail(index.span, "lower/index-not-constant",
                "component index must be a constant int in F3a");
  }
  if (value < 0 || value > 2) {
    return fail(index.span, "sema/index-out-of-range",
                "component index " + std::to_string(value) +
                    " is outside a 3-vector");
  }
  TypeSpec type;
  type.base = BaseType::kFloat;
  const int destination = add_temp(type);
  emit_op("compref", expression.span,
          {destination, base.value, add_int_constant(value, index.span)});
  out->value = destination;
  out->type = type;
  return true;
}

bool Lowerer::array_index(const Expr& expression, const ExprValue& base,
                           ExprValue* out) {
  if (base.type.array_len == -1) {
    return fail(expression.span, "lower/unsized-array",
                "an unsized array cannot be indexed");
  }
  ExprValue index;
  if (!index_operand(expression.operands[1], &index)) return false;
  TypeSpec element = base.type;
  element.array_len = 0;
  const int destination = add_temp(element);
  emit_op("aref", expression.span, {destination, base.value, index.value});
  out->value = destination;
  out->type = element;
  return true;
}

// OSL array indices are int expressions, unlike the constant-only component
// index on a triple. The emitter writes `agg[index]` directly, so any int
// value (literal, local, or expression result) is accepted.
bool Lowerer::index_operand(const Expr& expression, ExprValue* out) {
  ExprValue value;
  if (!expr(expression, &value)) return false;
  if (value.type.array_len != 0 || value.type.closure ||
      value.type.base != BaseType::kInt) {
    return fail(expression.span, "sema/type-mismatch",
                "an array index must be an int, got '" +
                    type_spec_name(value.type) + "'");
  }
  *out = value;
  return true;
}

// Zero literal of `type`, used for omitted array initializer elements and for
// the emitter's array-local initialization contract.
int Lowerer::add_zero_constant(const TypeSpec& type, const SourceSpan& span) {
  (void)span;
  TypeSpec element = type;
  element.array_len = 0;
  const int components = is_triple_type(element) ? 3 : 1;
  DefaultValue zero;
  zero.kind = element.base == BaseType::kInt ? DefaultValue::Kind::kInt
                                             : DefaultValue::Kind::kFloat;
  zero.text = "0";
  std::vector<DefaultValue> defaults(static_cast<std::size_t>(components),
                                     zero);
  const std::string key = type_spec_name(element) + "|" + zero.text;
  auto found = literal_constants_.find(key);
  if (found != literal_constants_.end()) return found->second;
  const int index = add_value("$const" + std::to_string(++const_counter_),
                              element, SymbolKind::kConst, std::move(defaults));
  literal_constants_[key] = index;
  return index;
}

bool Lowerer::increment(const Expr& expression, ExprValue* out) {
  const Expr& target_expression = expression.operands[0];
  if (target_expression.kind != Expr::Kind::kIdentifier) {
    return fail(expression.span, "lower/increment-lvalue-not-in-f3a",
                "'++'/'--' needs a simple named lvalue in F3a");
  }
  int target = -1;
  TypeSpec target_type;
  if (!lvalue(target_expression, &target, &target_type)) return false;
  const ir::Value& destination = out_->values[static_cast<std::size_t>(target)];
  if (destination.is_constant || destination.is_input_param ||
      destination.is_global) {
    return fail(target_expression.span, "sema/assignment-to-readonly",
                "'" + destination.name + "' is read-only");
  }
  if (!is_scalar_numeric_type(target_type)) {
    return fail(expression.span, "lower/increment-not-in-f3a",
                "'++'/'--' needs an int or float lvalue, got '" +
                    type_spec_name(target_type) + "'");
  }

  // A postfix increment reads the old value before the store.
  int old_value = -1;
  if (expression.postfix) {
    old_value = add_temp(target_type);
    emit_op("assign", expression.span, {old_value, target});
  }

  TypeSpec one_type;
  one_type.base = target_type.base == BaseType::kInt ? BaseType::kInt
                                                     : BaseType::kFloat;
  DefaultValue one;
  one.kind = one_type.base == BaseType::kInt ? DefaultValue::Kind::kInt
                                             : DefaultValue::Kind::kFloat;
  one.text = one_type.base == BaseType::kInt ? "1" : "1.0";
  ExprValue step;
  step.value = add_constant(one_type, std::move(one));
  step.type = one_type;

  ExprValue left;
  left.value = target;
  left.type = target_type;
  ExprValue stepped;
  if (!binary_operator(expression.text == "++" ? "+" : "-", left, step,
                       expression.span, &stepped)) {
    return false;
  }
  if (!assignment_compatible(stepped.type, target_type)) {
    return fail(expression.span, "sema/type-mismatch",
                "cannot store '" + type_spec_name(stepped.type) + "' in '" +
                    type_spec_name(target_type) + "'");
  }
  emit_op("assign", expression.span, {target, stepped.value});
  out->value = expression.postfix ? old_value : target;
  out->type = target_type;
  return true;
}

bool Lowerer::expr(const Expr& expression, ExprValue* out,
                   const TypeSpec* expected) {
  switch (expression.kind) {
    case Expr::Kind::kInt: {
      TypeSpec type;
      type.base = BaseType::kInt;
      DefaultValue value;
      value.kind = DefaultValue::Kind::kInt;
      value.text = expression.text;
      out->value = add_constant(type, std::move(value));
      out->type = type;
      return true;
    }
    case Expr::Kind::kFloat: {
      TypeSpec type;
      type.base = BaseType::kFloat;
      DefaultValue value;
      value.kind = DefaultValue::Kind::kFloat;
      value.text = expression.text;
      out->value = add_constant(type, std::move(value));
      out->type = type;
      return true;
    }
    case Expr::Kind::kString: {
      TypeSpec type;
      type.base = BaseType::kString;
      DefaultValue value;
      value.kind = DefaultValue::Kind::kString;
      value.text = expression.text;
      out->value = add_constant(type, std::move(value));
      out->type = type;
      return true;
    }
    case Expr::Kind::kIdentifier: {
      if (expression.text == "true" || expression.text == "false") {
        TypeSpec type;
        type.base = BaseType::kInt;
        DefaultValue value;
        value.kind = DefaultValue::Kind::kInt;
        value.text = expression.text == "true" ? "1" : "0";
        out->value = add_constant(type, std::move(value));
        out->type = type;
        return true;
      }
      // F3c structs: a struct instance resolves to a dotted reference. The
      // value stays -1 because the instance owns no whole value — the storage
      // is its flattened leaf fields, reached through kMember or a
      // whole-struct assignment/copy.
      std::string dotted;
      if (lookup_struct(expression.text, &dotted)) {
        const StructVar* instance = find_struct_var(dotted);
        if (instance == nullptr) {
          return fail(expression.span, "lower/aggregate-not-in-f3c",
                      "struct instance '" + expression.text +
                          "' is not a live F3c struct");
        }
        out->value = -1;
        out->type = instance->type;
        out->dotted = dotted;
        return true;
      }
      out->value = resolve_identifier(expression.text, expression.span,
                                      &out->type);
      return out->value >= 0;
    }
    case Expr::Kind::kUnary: {
      if (expression.text == "++" || expression.text == "--") {
        return increment(expression, out);
      }
      ExprValue operand;
      const bool preserves_type = expression.text == "+" ||
                                  expression.text == "-";
      if (!expr(expression.operands[0], &operand,
                preserves_type ? expected : nullptr)) {
        return false;
      }
      return unary_operator(expression.text, operand, expression.span, out);
    }
    case Expr::Kind::kBinary: {
      if (expression.text == "=" || expression.text == "+=" ||
          expression.text == "-=" || expression.text == "*=" ||
          expression.text == "/=" || expression.text == "%=" ||
          expression.text == "&=" || expression.text == "|=" ||
          expression.text == "^=" || expression.text == "<<=" ||
          expression.text == ">>=") {
        return assignment(expression.operands[0], expression.operands[1],
                          expression.text, expression.span, out);
      }
      // F4a: `+ - * /` preserve their operand type, so a contextual result
      // type reaches both operands. That is what lets `r += a * snoise(P)`
      // select the float noise overload while `vector d = snoise(P)` selects
      // the triple one. Comparisons, logicals, and bitwise operators return
      // int and never propagate a hint.
      const bool preserves_type =
          expression.text == "+" || expression.text == "-" ||
          expression.text == "*" || expression.text == "/";
      const TypeSpec* operand_expected = preserves_type ? expected : nullptr;
      ExprValue left, right;
      if (!expr(expression.operands[0], &left, operand_expected)) return false;
      if (!expr(expression.operands[1], &right, operand_expected)) return false;
      return binary_operator(expression.text, left, right, expression.span,
                             out);
    }
    case Expr::Kind::kTernary:
      return ternary(expression, out, expected);
    case Expr::Kind::kCall: {
      if (!call(expression, out, expected)) return false;
      if (out->value < 0) {
        const std::string callee = expression.operands.empty()
                                       ? std::string("call")
                                       : expression.operands[0].text;
        return fail(expression.span, "lower/void-call-as-value",
                    "'" + callee +
                        "' returns void and cannot be used as a value");
      }
      return true;
    }
    case Expr::Kind::kCast: {
      TypeSpec target;
      if (!to_type_spec(expression.type, &target)) {
        return fail(expression.span, "sema/unsupported-type",
                    "cast target is not a supported type");
      }
      if (!is_scalar_numeric_type(target) && !is_triple_type(target)) {
        return fail(expression.span, "sema/unsupported-type",
                    "cast target '" + type_spec_name(target) +
                        "' is not in the F2 subset");
      }
      ExprValue source;
      if (!expr(expression.operands[0], &source, &target)) return false;
      if (!assignment_compatible(source.type, target)) {
        return fail(expression.span, "sema/type-mismatch",
                    "cannot cast '" + type_spec_name(source.type) + "' to '" +
                        type_spec_name(target) + "'");
      }
      const int destination = add_temp(target);
      emit_op("assign", expression.span, {destination, source.value});
      out->value = destination;
      out->type = target;
      return true;
    }
    case Expr::Kind::kMember:
      return member(expression, out);
    case Expr::Kind::kIndex: {
      ExprValue base;
      if (!expr(expression.operands[0], &base)) return false;
      if (is_triple_type(base.type)) {
        return component_index(expression, base, out);
      }
      if (base.type.array_len != 0) {
        return array_index(expression, base, out);
      }
      return fail(expression.span, "sema/type-mismatch",
                  "cannot index '" + type_spec_name(base.type) + "'");
    }
    case Expr::Kind::kInitList:
      return fail(expression.span, "lower/init-list-outside-declaration",
                  "an initializer list is only an array or struct "
                  "declaration, or a parameter default");
  }
  return fail(expression.span, "lower/unsupported-expression",
              "expression is not in the F2 lowering subset");
}

bool Lowerer::lvalue(const Expr& expression, int* value, TypeSpec* type) {
  if (expression.kind != Expr::Kind::kIdentifier) {
    return fail(expression.span, "lower/lvalue-not-in-f2",
                "F2 assignment targets must be simple identifiers");
  }
  *value = resolve_identifier(expression.text, expression.span, type);
  return *value >= 0;
}

bool Lowerer::assignment(const Expr& lhs, const Expr& rhs,
                         const std::string& op, const SourceSpan& span,
                         ExprValue* out) {
  if (lhs.kind == Expr::Kind::kIndex) {
    ExprValue base;
    if (!expr(lhs.operands[0], &base)) return false;
    if (is_triple_type(base.type)) {
      return component_assignment(lhs, base, rhs, op, span, out);
    }
    if (base.type.array_len != 0) {
      return element_assignment(lhs, base, rhs, op, span, out);
    }
    return fail(lhs.span, "sema/type-mismatch",
                "indexed assignment needs a color/point/vector/normal or "
                "array lvalue, got '" + type_spec_name(base.type) + "'");
  }
  // F3c structs: a dotted field target (`p.x = e`, `o.inner = tint`) or a
  // whole-struct target (`copy = tint`).
  if (lhs.kind == Expr::Kind::kMember) {
    return member_assignment(lhs, rhs, op, span, out);
  }
  if (lhs.kind == Expr::Kind::kIdentifier) {
    std::string dotted;
    if (lookup_struct(lhs.text, &dotted)) {
      return struct_assignment(dotted, rhs, op, span, out);
    }
  }
  int target = -1;
  TypeSpec target_type;
  if (!lvalue(lhs, &target, &target_type)) return false;
  const ir::Value& destination = out_->values[static_cast<size_t>(target)];
  const bool writable_ci =
      destination.is_global && destination.name == "Ci" &&
      target_type.closure && target_type.base == BaseType::kColor &&
      target_type.array_len == 0;
  if (destination.is_constant || destination.is_input_param ||
      (destination.is_global && !writable_ci)) {
    return fail(lhs.span, "sema/assignment-to-readonly",
                "'" + destination.name + "' is read-only");
  }

  // F3c: whole-array assignment copies element-wise; MSL arrays have no
  // assignment operator. A compound array assignment has no meaning in OSL.
  if (target_type.array_len != 0) {
    if (op != "=") {
      return fail(span, "lower/unsupported-assignment",
                  "compound assignment '" + op + "' is not defined for arrays");
    }
    ExprValue array_source;
    if (!expr(rhs, &array_source)) return false;
    if (!assignment_compatible(array_source.type, target_type)) {
      return fail(span, "sema/type-mismatch",
                  "cannot assign '" + type_spec_name(array_source.type) +
                      "' to '" + type_spec_name(target_type) + "'");
    }
    if (!array_copy(target, array_source.value, target_type, span)) return false;
    out->value = target;
    out->type = target_type;
    return true;
  }

  return assign_to(target, target_type, rhs, op, span, out);
}

// Store into an existing scalar/triple value: plain `=` is a straight
// `assign` with the assignment-compatibility check; compound ops are
// read-modify-write through `binary_operator`. Shared by the identifier and
// struct-field assignment paths.
bool Lowerer::assign_to(int target, const TypeSpec& target_type,
                        const Expr& rhs, const std::string& op,
                        const SourceSpan& span, ExprValue* out) {
  // F5: `closure color c = 0` / `Ci = 0` is the empty packet. The emitter
  // recognises an `assign` whose source is the constant int zero, so fold the
  // literal here instead of asking for a closure-valued expression.
  if (target_type.closure && op == "=" && zero_literal(rhs)) {
    const int zero = add_int_constant(0, rhs.span);
    emit_op("assign", span, {target, zero});
    out->value = target;
    out->type = target_type;
    return true;
  }

  ExprValue right;
  if (!expr(rhs, &right, &target_type)) return false;

  if (op == "=") {
    if (!assignment_compatible(right.type, target_type)) {
      return fail(span, "sema/type-mismatch",
                  "cannot assign '" + type_spec_name(right.type) + "' to '" +
                      type_spec_name(target_type) + "'");
    }
    emit_op("assign", span, {target, right.value});
    out->value = target;
    out->type = target_type;
    return true;
  }

  ExprValue left;
  left.value = target;
  left.type = target_type;
  std::string base;
  if (op == "+=") base = "+";
  else if (op == "-=") base = "-";
  else if (op == "*=") base = "*";
  else if (op == "/=") base = "/";
  else if (op == "%=") base = "%";
  else if (op == "&=") base = "&";
  else if (op == "|=") base = "|";
  else if (op == "^=") base = "^";
  else if (op == "<<=") base = "<<";
  else if (op == ">>=") base = ">>";
  else {
    return fail(span, "lower/unsupported-assignment",
                "assignment operator '" + op + "' is not in the F2 subset");
  }
  ExprValue result;
  if (!binary_operator(base, left, right, span, &result)) return false;
  if (!assignment_compatible(result.type, target_type)) {
    return fail(span, "sema/type-mismatch",
                "compound assignment produces '" +
                    type_spec_name(result.type) + "', which cannot be stored "
                    "in '" + type_spec_name(target_type) + "'");
  }
  emit_op("assign", span, {target, result.value});
  out->value = target;
  out->type = target_type;
  return true;
}

// F3c: a dotted assignment target. A leaf field (`p.x = e`, `p.x += e`)
// assigns the field's own value exactly like a plain local, through the
// shared `assign_to` tail; a whole-struct field (`o.inner = tint`) copies
// element-wise. A triple component swizzle (`c.r = e`) is still refused —
// use the F3a `[0]` indexing form.
bool Lowerer::member_assignment(const Expr& lhs, const Expr& rhs,
                                const std::string& op, const SourceSpan& span,
                                ExprValue* out) {
  if (lhs.operands.size() != 1) {
    return fail(lhs.span, "lower/lvalue-not-in-f2",
                "a member assignment target needs a base and a field");
  }
  ExprValue base;
  if (!expr(lhs.operands[0], &base)) return false;
  if (base.dotted.empty()) {
    if (is_triple_type(base.type)) {
      return fail(lhs.span, "lower/lvalue-not-in-f2",
                  "a swizzle assignment target is not in the F2/F3 subset; "
                  "use the `[0]` indexing form");
    }
    return fail(lhs.span, "lower/lvalue-not-in-f2",
                "member assignment targets must name a struct field");
  }
  const StructVar* instance = find_struct_var(base.dotted);
  if (instance == nullptr) {
    return fail(lhs.span, "lower/aggregate-not-in-f3c",
                "struct instance '" + base.dotted +
                    "' is not a live F3c struct");
  }
  const ast::StructDecl* decl = find_struct(instance->type.struct_name);
  if (decl == nullptr) {
    return fail(lhs.span, "sema/unknown-type",
                "struct '" + instance->type.struct_name + "' is not declared");
  }
  for (const ast::StructField& field : decl->fields) {
    if (field.name != lhs.text) continue;
    TypeSpec field_type;
    if (!to_type_spec(field.type, &field_type)) {
      return fail(field.span, "sema/unsupported-type",
                  "field '" + field.name + "' of struct '" + decl->name +
                      "' has an unsupported type");
    }
    if (field.type.kind == ast::TypeKind::kStruct) {
      if (op != "=") {
        return fail(span, "lower/unsupported-assignment",
                    "compound assignment '" + op +
                        "' is not defined for struct fields");
      }
      const std::string child = base.dotted + "." + field.name;
      if (!derive_struct_var(base.dotted, field.name)) {
        return fail(field.span, "lower/struct-field-not-in-f3c",
                    "field '" + child + "' has type '" +
                        type_spec_name(field_type) +
                        "', which the F3c struct slice does not store");
      }
      return struct_assignment(child, rhs, op, span, out);
    }
    const std::string full = base.dotted + "." + field.name;
    auto found = dotted_values_.find(full);
    if (found == dotted_values_.end()) {
      return fail(lhs.span, "lower/aggregate-not-in-f3c",
                  "struct field '" + full + "' is not a live F3c value");
    }
    const int target = found->second;
    const ir::Value& destination = out_->values[static_cast<size_t>(target)];
    if (destination.is_constant || destination.is_input_param ||
        destination.is_global) {
      return fail(lhs.span, "sema/assignment-to-readonly",
                  "'" + destination.name + "' is read-only");
    }
    return assign_to(target, destination.type, rhs, op, span, out);
  }
  return fail(lhs.span, "sema/no-member",
              "struct '" + decl->name + "' has no field '" + lhs.text + "'");
}

// F3c: whole-struct assignment (`copy = tint`). Both sides must be live
// instances of the same declared struct type; the copy is one `assign` per
// flattened leaf, in declaration order. A compound struct assignment has no
// meaning in OSL.
bool Lowerer::struct_assignment(const std::string& destination, const Expr& rhs,
                                const std::string& op, const SourceSpan& span,
                                ExprValue* out) {
  if (op != "=") {
    return fail(span, "lower/unsupported-assignment",
                "compound assignment '" + op + "' is not defined for structs");
  }
  const StructVar* dst = find_struct_var(destination);
  if (dst == nullptr) {
    return fail(span, "lower/aggregate-not-in-f3c",
                "struct instance '" + destination +
                    "' is not a live F3c struct");
  }
  // The destination leaves are ordinary values; input parameters and
  // constants are read-only exactly like the scalar assignment path.
  for (const auto& leaf : dst->leaves) {
    const ir::Value& target = out_->values[static_cast<size_t>(leaf.second)];
    if (target.is_input_param || target.is_constant || target.is_global) {
      return fail(span, "sema/assignment-to-readonly",
                  "'" + destination + "' is read-only");
    }
  }
  if (rhs.kind == Expr::Kind::kInitList) {
    // `copy = { ... }` re-initializes the destination field-by-field.
    return struct_initializer(destination, dst->type, rhs);
  }
  // `copy = color4(...)` re-initializes through the constructor spelling.
  if (rhs.kind == Expr::Kind::kCall && !rhs.operands.empty() &&
      rhs.operands[0].kind == Expr::Kind::kIdentifier &&
      rhs.operands[0].text == dst->type.struct_name) {
    return struct_initializer(destination, dst->type, rhs);
  }
  ExprValue source;
  if (!expr(rhs, &source)) return false;
  if (source.dotted.empty()) {
    return fail(rhs.span, "sema/type-mismatch",
                "cannot assign '" + type_spec_name(source.type) + "' to '" +
                    type_spec_name(dst->type) + "'; a struct assignment "
                    "needs a struct of the same type");
  }
  if (source.type.struct_name != dst->type.struct_name) {
    return fail(rhs.span, "sema/type-mismatch",
                "cannot assign '" + type_spec_name(source.type) + "' to '" +
                    type_spec_name(dst->type) + "'");
  }
  if (!struct_copy(destination, dst->type, source.dotted, span)) return false;
  out->value = -1;
  out->type = dst->type;
  out->dotted = destination;
  return true;
}

bool Lowerer::component_assignment(const Expr& lhs, const ExprValue& base,
                                   const Expr& rhs, const std::string& op,
                                   const SourceSpan& span, ExprValue* out) {
  if (lhs.operands.size() != 2) {
    return fail(lhs.span, "lower/lvalue-not-in-f2",
                "an indexed assignment target needs a base and an index");
  }
  const Expr& index = lhs.operands[1];
  if (index.kind != Expr::Kind::kInt) {
    return fail(index.span, "lower/index-not-constant",
                "a component assignment index must be a constant int");
  }
  int component = 0;
  try {
    component = std::stoi(index.text);
  } catch (...) {
    return fail(index.span, "lower/index-not-constant",
                "a component assignment index must be a constant int");
  }
  if (component < 0 || component > 2) {
    return fail(index.span, "sema/index-out-of-range",
                "component index " + std::to_string(component) +
                    " is outside a 3-vector");
  }
  const ir::Value& destination = out_->values[static_cast<std::size_t>(base.value)];
  if (destination.is_constant || destination.is_input_param ||
      destination.is_global) {
    return fail(lhs.operands[0].span, "sema/assignment-to-readonly",
                "'" + destination.name + "' is read-only");
  }
  const int index_constant = add_int_constant(component, index.span);

  TypeSpec component_type;
  component_type.base = BaseType::kFloat;
  ExprValue right;
  if (!expr(rhs, &right, &component_type)) return false;

  if (op == "=") {
    if (!is_scalar_numeric_type(right.type)) {
      return fail(rhs.span, "sema/type-mismatch",
                  "cannot assign '" + type_spec_name(right.type) +
                      "' to a float component");
    }
    ExprValue value;
    if (!to_float(right, rhs.span, &value)) return false;
    emit_op("compassign", span, {base.value, index_constant, value.value});
    out->value = value.value;
    out->type = component_type;
    return true;
  }

  // A compound component assignment is read-modify-write: read the current
  // component with `compref`, apply the scalar op, store with `compassign`.
  std::string base_op;
  if (op == "+=") base_op = "+";
  else if (op == "-=") base_op = "-";
  else if (op == "*=") base_op = "*";
  else if (op == "/=") base_op = "/";
  else if (op == "%=") base_op = "%";
  else {
    return fail(span, "lower/unsupported-assignment",
                "component assignment operator '" + op +
                    "' is not in the F3 subset");
  }
  const int current = add_temp(component_type);
  emit_op("compref", span, {current, base.value, index_constant});
  ExprValue left;
  left.value = current;
  left.type = component_type;
  ExprValue result;
  if (!binary_operator(base_op, left, right, span, &result)) return false;
  if (!is_scalar_numeric_type(result.type)) {
    return fail(span, "sema/type-mismatch",
                "compound component assignment produces '" +
                    type_spec_name(result.type) + "', which cannot be stored "
                    "in a float component");
  }
  ExprValue converted;
  if (!to_float(result, span, &converted)) return false;
  emit_op("compassign", span, {base.value, index_constant, converted.value});
  out->value = converted.value;
  out->type = component_type;
  return true;
}

bool Lowerer::element_assignment(const Expr& lhs, const ExprValue& base,
                                 const Expr& rhs, const std::string& op,
                                 const SourceSpan& span, ExprValue* out) {
  if (lhs.operands.size() != 2) {
    return fail(lhs.span, "sema/type-mismatch",
                "an indexed assignment target needs a base and an index");
  }
  if (base.type.array_len == -1) {
    return fail(lhs.span, "lower/unsized-array",
                "an unsized array element cannot be assigned");
  }
  const ir::Value& destination =
      out_->values[static_cast<std::size_t>(base.value)];
  if (destination.is_constant || destination.is_input_param ||
      destination.is_global) {
    return fail(lhs.operands[0].span, "sema/assignment-to-readonly",
                "'" + destination.name + "' is read-only");
  }
  ExprValue index;
  if (!index_operand(lhs.operands[1], &index)) return false;
  TypeSpec element = base.type;
  element.array_len = 0;

  if (op == "=") {
    ExprValue right;
    if (!expr(rhs, &right, &element)) return false;
    if (!assignment_compatible(right.type, element)) {
      return fail(rhs.span, "sema/type-mismatch",
                  "cannot assign '" + type_spec_name(right.type) +
                      "' to an element of type '" + type_spec_name(element) +
                      "'");
    }
    emit_op("aassign", span, {base.value, index.value, right.value});
    out->value = right.value;
    out->type = element;
    return true;
  }

  std::string base_op;
  if (op == "+=") base_op = "+";
  else if (op == "-=") base_op = "-";
  else if (op == "*=") base_op = "*";
  else if (op == "/=") base_op = "/";
  else if (op == "%=") base_op = "%";
  else {
    return fail(span, "lower/unsupported-assignment",
                "array element assignment operator '" + op +
                    "' is not in the F3c subset");
  }

  // Read-modify-write through the same `aref`/`aassign` pair the read and
  // plain store use.
  const int current = add_temp(element);
  emit_op("aref", span, {current, base.value, index.value});
  ExprValue left;
  left.value = current;
  left.type = element;
  ExprValue right;
  if (!expr(rhs, &right, &element)) return false;
  ExprValue result;
  if (!binary_operator(base_op, left, right, span, &result)) return false;
  if (!assignment_compatible(result.type, element)) {
    return fail(span, "sema/type-mismatch",
                "compound element assignment produces '" +
                    type_spec_name(result.type) +
                    "', which cannot be stored in '" +
                    type_spec_name(element) + "'");
  }
  emit_op("aassign", span, {base.value, index.value, result.value});
  out->value = result.value;
  out->type = element;
  return true;
}

bool Lowerer::binary_operator(const std::string& op, const ExprValue& left,
                              const ExprValue& right, const SourceSpan& span,
                              ExprValue* out) {
  // F5: closure arithmetic. The Stage B packet implements `+` (closure +
  // closure) and `*`/`/` with one scalar or colour weight; every other
  // operator, a closure/closure product, and closure comparisons are named
  // refusals rather than approximate packet math.
  if (left.type.closure || right.type.closure) {
    const bool left_closure = left.type.closure;
    const bool right_closure = right.type.closure;
    if (!left_closure || !right_closure) {
      const TypeSpec& weight = left_closure ? right.type : left.type;
      const bool colour_weight =
          is_triple_type(weight) && weight.base == BaseType::kColor;
      if (op == "*" || op == "/") {
        if (!is_scalar_numeric_type(weight) && !colour_weight) {
          return fail(span, "sema/type-mismatch",
                      "closure '" + op + "' weight has type '" +
                          type_spec_name(weight) +
                          "'; expected float, int or color");
        }
        if (op == "/" && !left_closure) {
          return fail(span, "lower/closure-division-not-in-f5",
                      "closure division requires the closure as the "
                      "numerator");
        }
        TypeSpec result;
        result.base = BaseType::kColor;
        result.closure = true;
        const int destination = add_temp(result);
        emit_op(op == "*" ? "mul" : "div", span,
                {destination, left.value, right.value});
        out->value = destination;
        out->type = result;
        return true;
      }
      return fail(span, "lower/closure-operator-not-in-f5",
                  "operator '" + op +
                      "' is not in the F5 closure-packet slice (use +, *, / "
                      "with a closure and a scalar or colour weight)");
    }
    if (op == "+") {
      TypeSpec result;
      result.base = BaseType::kColor;
      result.closure = true;
      const int destination = add_temp(result);
      emit_op("add", span, {destination, left.value, right.value});
      out->value = destination;
      out->type = result;
      return true;
    }
    if (op == "-" || op == "*" || op == "/" || op == "%" ||
        op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" ||
        op == ">=") {
      return fail(span, "lower/closure-operator-not-in-f5",
                  "operator '" + op +
                      "' is not defined for two closure operands in the F5 "
                      "closure-packet slice");
    }
    return fail(span, "lower/closure-operator-not-in-f5",
                "operator '" + op +
                    "' is not in the F5 closure-packet slice");
  }

  std::string msl_op;
  bool comparison = false;
  bool logical = false;
  bool bitwise = false;
  if (op == "+") msl_op = "add";
  else if (op == "-") msl_op = "sub";
  else if (op == "*") msl_op = "mul";
  else if (op == "/") msl_op = "div";
  else if (op == "%") msl_op = "mod";
  else if (op == "==") { msl_op = "eq"; comparison = true; }
  else if (op == "!=") { msl_op = "neq"; comparison = true; }
  else if (op == ">") { msl_op = "gt"; comparison = true; }
  else if (op == ">=") { msl_op = "ge"; comparison = true; }
  else if (op == "<") { msl_op = "lt"; comparison = true; }
  else if (op == "<=") { msl_op = "le"; comparison = true; }
  else if (op == "&&") { msl_op = "and"; logical = true; }
  else if (op == "||") { msl_op = "or"; logical = true; }
  else if (op == "&") { msl_op = "bitand"; bitwise = true; }
  else if (op == "|") { msl_op = "bitor"; bitwise = true; }
  else if (op == "^") { msl_op = "xor"; bitwise = true; }
  else if (op == "<<") { msl_op = "shl"; bitwise = true; }
  else if (op == ">>") { msl_op = "shr"; bitwise = true; }
  else {
    return fail(span, "lower/unsupported-operator",
                "operator '" + op + "' is not in the F2 subset");
  }

  if (comparison) {
    // OSL comparisons are scalar; a triple would emit `float3 == float3`,
    // which MSL rejects.
    if (!is_scalar_numeric_type(left.type) ||
        !is_scalar_numeric_type(right.type)) {
      return fail(span, "sema/type-mismatch",
                  "comparison operands must be scalar, got '" +
                      type_spec_name(left.type) + "' and '" +
                      type_spec_name(right.type) + "'");
    }
  }
  if (logical || bitwise) {
    // `&&`, `||`, and the bitwise/shift operators are integer-only in OSL.
    const auto is_int_scalar = [](const TypeSpec& type) {
      return type.array_len == 0 && !type.closure &&
             type.base == BaseType::kInt;
    };
    if (!is_int_scalar(left.type) || !is_int_scalar(right.type)) {
      return fail(span, "sema/type-mismatch",
                  "operator '" + op + "' needs int operands, got '" +
                      type_spec_name(left.type) + "' and '" +
                      type_spec_name(right.type) + "'");
    }
  }

  if (comparison || logical || bitwise) {
    TypeSpec result_type;
    result_type.base = BaseType::kInt;
    const int destination = add_temp(result_type);
    emit_op(msl_op, span, {destination, left.value, right.value});
    out->value = destination;
    out->type = result_type;
    return true;
  }

  if (!is_scalar_numeric_type(left.type) && !is_triple_type(left.type)) {
    return fail(span, "sema/unsupported-type",
                "left operand of '" + op + "' has type '" +
                    type_spec_name(left.type) + "'");
  }
  if (!is_scalar_numeric_type(right.type) && !is_triple_type(right.type)) {
    return fail(span, "sema/unsupported-type",
                "right operand of '" + op + "' has type '" +
                    type_spec_name(right.type) + "'");
  }
  if (op == "%" && (!is_scalar_numeric_type(left.type) ||
                    !is_scalar_numeric_type(right.type))) {
    return fail(span, "sema/type-mismatch",
                "operator '%' needs scalar operands, got '" +
                    type_spec_name(left.type) + "' and '" +
                    type_spec_name(right.type) + "'");
  }
  const TypeSpec result_type = promote_numeric_type(left.type, right.type);
  const int destination = add_temp(result_type);
  emit_op(msl_op, span, {destination, left.value, right.value});
  out->value = destination;
  out->type = result_type;
  return true;
}

bool Lowerer::unary_operator(const std::string& op, const ExprValue& operand,
                             const SourceSpan& span, ExprValue* out) {
  if (op == "+") {
    *out = operand;
    return true;
  }
  std::string msl_op;
  TypeSpec result_type = operand.type;
  if (op == "-") msl_op = "neg";
  else if (op == "!") { msl_op = "not"; result_type = TypeSpec(); result_type.base = BaseType::kInt; }
  else if (op == "~") { msl_op = "compl"; result_type = TypeSpec(); result_type.base = BaseType::kInt; }
  else {
    return fail(span, "lower/unsupported-operator",
                "unary operator '" + op + "' is not in the F2 subset");
  }
  if (op == "-" && !is_scalar_numeric_type(operand.type) &&
      !is_triple_type(operand.type)) {
    return fail(span, "sema/unsupported-type",
                "unary '-' needs a numeric operand, got '" +
                    type_spec_name(operand.type) + "'");
  }
  if ((op == "!" || op == "~") &&
      (operand.type.base != BaseType::kInt ||
       operand.type.array_len != 0 || operand.type.closure)) {
    return fail(span, "sema/type-mismatch",
                "unary '" + op + "' needs an int operand, got '" +
                    type_spec_name(operand.type) + "'");
  }
  const int destination = add_temp(result_type);
  emit_op(msl_op, span, {destination, operand.value});
  out->value = destination;
  out->type = result_type;
  return true;
}

bool Lowerer::ternary(const Expr& expression, ExprValue* out,
                      const TypeSpec* expected) {
  ExprValue condition, then_value, else_value;
  if (!expr(expression.operands[0], &condition)) return false;
  if (!expr(expression.operands[1], &then_value, expected)) return false;
  if (!expr(expression.operands[2], &else_value, expected)) return false;
  if (!is_scalar_numeric_type(condition.type)) {
    return fail(expression.operands[0].span, "sema/type-mismatch",
                "ternary condition must be a scalar int or float, got '" +
                    type_spec_name(condition.type) + "'");
  }
  if (condition.type.base == BaseType::kFloat) {
    ExprValue cast;
    if (!to_int(condition, expression.operands[0].span, &cast)) return false;
    condition = cast;
  }
  const TypeSpec result_type =
      promote_numeric_type(then_value.type, else_value.type);
  if (!assignment_compatible(then_value.type, result_type) ||
      !assignment_compatible(else_value.type, result_type)) {
    return fail(expression.span, "sema/type-mismatch",
                "ternary branches have incompatible types '" +
                    type_spec_name(then_value.type) + "' and '" +
                    type_spec_name(else_value.type) + "'");
  }
  const int destination = add_temp(result_type);
  emit_op("select", expression.span,
          {destination, condition.value, then_value.value, else_value.value});
  out->value = destination;
  out->type = result_type;
  return true;
}

const ast::FunctionDecl* Lowerer::find_user_function(
    const std::string& name, std::size_t arity) const {
  for (const ast::FunctionDecl* function : functions_) {
    if (function->name != name || !function->has_body) continue;
    if (function->params.size() != arity) continue;
    return function;
  }
  return nullptr;
}

bool Lowerer::user_call(const ast::FunctionDecl& function,
                        const Expr& expression, ExprValue* out) {
  if (inline_depth_ >= kMaxInlineDepth) {
    return fail(expression.span, "lower/inline-too-deep",
                "call to '" + function.name +
                    "' exceeds the F3b inlining depth of " +
                    std::to_string(kMaxInlineDepth) +
                    " (recursive functions cannot inline)");
  }
  TypeSpec return_type;
  const bool returns_value = function.return_type.kind != ast::TypeKind::kVoid;
  if (returns_value) {
    if (!to_type_spec(function.return_type, &return_type)) {
      return fail(function.span, "sema/unsupported-type",
                  "function '" + function.name + "' has an unsupported return "
                  "type");
    }
    if (return_type.array_len != 0 || return_type.closure ||
        return_type.base == BaseType::kMatrix ||
        return_type.base == BaseType::kString) {
      return fail(function.span, "lower/return-type-not-in-f3c",
                  "return type '" + type_spec_name(return_type) +
                      "' of '" + function.name +
                      "' needs F3c array or F5 aggregate/closure lowering");
    }
    if (return_type.base == BaseType::kStruct) {
      return fail(function.span, "lower/struct-return-not-in-f3c",
                  "return type '" + type_spec_name(return_type) + "' of '" +
                      function.name +
                      "' is a struct; functions cannot return aggregates in "
                      "the F3c subset");
    }
  }
  if (expression.args.size() != function.params.size()) {
    return fail(expression.span, "sema/arity-mismatch",
                "'" + function.name + "' expects " +
                    std::to_string(function.params.size()) +
                    " argument(s), got " +
                    std::to_string(expression.args.size()));
  }
  for (const ast::Param& formal : function.params) {
    TypeSpec formal_type;
    if (!to_type_spec(formal.type, &formal_type)) {
      return fail(formal.span, "sema/unsupported-type",
                  "formal parameter '" + formal.name + "' of '" +
                      function.name + "' has an unsupported type");
    }
    // F3b output formals alias the caller's lvalue, so only value shapes the
    // scope map already carries can pass by reference. A string formal has no
    // writable value lane, and a struct instance is a set of flattened leaves,
    // not one value; both stay named refusals.
    if (formal.is_output && formal_type.base == BaseType::kStruct) {
      return fail(formal.span, "lower/output-struct-not-in-f3c",
                  "output formal parameter '" + formal.name + "' of '" +
                      function.name + "' has type '" +
                      type_spec_name(formal_type) +
                      "'; a struct output formal cannot alias a caller value");
    }
    if (formal.is_output && !formal_type.closure &&
        formal_type.base == BaseType::kString) {
      return fail(formal.span, "lower/output-formal-not-in-f3b",
                  "output formal parameter '" + formal.name + "' of '" +
                      function.name +
                      "' has string type; strings have no writable value lane");
    }
    if (formal_type.array_len == -1) {
      return fail(formal.span, "lower/unsized-array",
                  "formal parameter '" + formal.name + "' of '" +
                      function.name +
                      "' has an unsized array type; a by-value array needs a "
                      "fixed size");
    }
    if (formal_type.array_len > 0) {
      TypeSpec element = formal_type;
      element.array_len = 0;
      if (!is_scalar_numeric_type(element) && !is_triple_type(element)) {
        return fail(formal.span, "sema/unsupported-type",
                    "formal parameter '" + formal.name + "' of '" +
                        function.name + "' is an array of '" +
                        type_spec_name(element) +
                        "', which F3c does not lower");
      }
    } else if (formal_type.base == BaseType::kStruct) {
      return fail(formal.span, "lower/struct-formal-not-in-f3c",
                  "formal parameter '" + formal.name + "' of '" +
                      function.name + "' has type '" +
                      type_spec_name(formal_type) +
                      "'; structs cannot pass through function calls in the "
                      "F3c subset");
    } else if (formal_type.closure) {
      return fail(formal.span, "lower/formal-type-not-in-f3c",
                  "formal parameter '" + formal.name + "' of '" +
                      function.name + "' has type '" +
                      type_spec_name(formal_type) +
                      "'; F3c owns fixed-size arrays, F5 owns closures");
    }
  }

  // Arguments evaluate in the caller's scope, before the callee scope opens.
  // An output formal aliases the caller's lvalue: there is no callee copy and
  // no copy back, so sequential writes, aliased arguments, and a read before
  // the first write all follow OSL's reference semantics. The argument must be
  // a writable simple identifier with exactly the formal's type.
  std::vector<ExprValue> args;
  std::vector<TypeSpec> formal_types;
  for (std::size_t i = 0; i < function.params.size(); ++i) {
    TypeSpec formal_type;
    if (!to_type_spec(function.params[i].type, &formal_type)) return false;
    formal_types.push_back(formal_type);
  }
  for (std::size_t i = 0; i < expression.args.size(); ++i) {
    const ast::Param& formal = function.params[i];
    ExprValue value;
    if (formal.is_output) {
      if (expression.args[i].kind != Expr::Kind::kIdentifier) {
        return fail(expression.args[i].span,
                    "lower/output-argument-not-lvalue",
                    "output argument " + std::to_string(i) + " of '" +
                        function.name +
                        "' must be a writable simple identifier");
      }
      if (!lvalue(expression.args[i], &value.value, &value.type)) return false;
      const ir::Value& destination =
          out_->values[static_cast<size_t>(value.value)];
      if (destination.is_constant || destination.is_input_param ||
          (destination.is_global && destination.name != "Ci")) {
        return fail(expression.args[i].span, "sema/assignment-to-readonly",
                    "output argument " + std::to_string(i) + " of '" +
                        function.name + "' writes '" + destination.name +
                        "', which is read-only");
      }
      // An alias cannot convert: the callee writes the formal's type straight
      // into the caller's lane. int/float or scalar/triple promotion would
      // need a temp and a copy back, which is a different contract.
      if (value.type.base != formal_types[i].base ||
          value.type.array_len != formal_types[i].array_len ||
          value.type.closure != formal_types[i].closure) {
        return fail(expression.args[i].span, "sema/type-mismatch",
                    "output argument " + std::to_string(i) + " of '" +
                        function.name + "' has type '" +
                        type_spec_name(value.type) +
                        "', which must exactly match formal '" + formal.name +
                        "' of type '" + type_spec_name(formal_types[i]) +
                        "'");
      }
      args.push_back(value);
      continue;
    }
    if (!expr(expression.args[i], &value, &formal_types[i])) return false;
    if (!assignment_compatible(value.type, formal_types[i])) {
      return fail(expression.args[i].span, "sema/type-mismatch",
                  "argument " + std::to_string(i) + " of '" + function.name +
                      "' has type '" + type_spec_name(value.type) +
                      "', which cannot pass to formal '" +
                      function.params[i].name + "' of type '" +
                      type_spec_name(formal_types[i]) + "'");
    }
    args.push_back(value);
  }

  // The callee body sees only its own formals and the shader globals; caller
  // locals are out of scope exactly as OSL requires. F3c: struct bindings
  // swap in parallel with the scalar scopes.
  std::vector<std::map<std::string, int>> caller_scopes;
  std::vector<std::map<std::string, std::string>> caller_struct_scopes;
  scopes_.swap(caller_scopes);
  struct_scopes_.swap(caller_struct_scopes);
  push_scope();

  // Nested inlining (a valued function that calls another valued function)
  // must not clobber the enclosing call's return state: MAChainmail's
  // basepattern() calls rmap(), which calls between(), and every one of them
  // returns a value. Save and restore around the body.
  const bool enclosing_in_inline = in_inline_;
  const int enclosing_return_target = return_target_;
  const TypeSpec enclosing_return_type = return_type_;

  ir::Stmt inline_stmt;
  inline_stmt.kind = ir::Stmt::Kind::kInline;
  inline_stmt.line = static_cast<int>(expression.span.begin.line);
  inline_stmt.inline_name = function.name;
  targets_.push_back(&inline_stmt.inline_body);

  for (std::size_t i = 0; i < function.params.size(); ++i) {
    // An output formal is the caller's value, not a fresh local: binding the
    // name to that index is the whole pass-by-reference contract.
    if (function.params[i].is_output) {
      bind(function.params[i].name, args[i].value);
      continue;
    }
    const std::string internal = unique_local_name(function.params[i].name);
    const int index = add_value(internal, formal_types[i], SymbolKind::kLocal);
    bind(function.params[i].name, index);
    if (formal_types[i].array_len > 0) {
      // Arrays are by-value in OSL: copy the argument element-wise into the
      // fresh formal so writes inside the callee cannot alias the caller.
      if (!array_copy(index, args[i].value, formal_types[i],
                      expression.args[i].span)) {
        return false;
      }
    } else {
      emit_op("assign", expression.args[i].span, {index, args[i].value});
    }
  }

  int result_index = -1;
  if (returns_value) {
    const std::string result_name =
        unique_local_name(function.name + "_result");
    result_index = add_value(result_name, return_type, SymbolKind::kLocal);
  }
  return_type_ = return_type;
  return_target_ = result_index;
  in_inline_ = true;
  ++inline_depth_;
  const bool body_lowered = lower_statements(function.body);
  --inline_depth_;
  in_inline_ = enclosing_in_inline;
  return_target_ = enclosing_return_target;
  return_type_ = enclosing_return_type;
  targets_.pop_back();
  pop_scope();
  scopes_.swap(caller_scopes);
  struct_scopes_.swap(caller_struct_scopes);
  if (!body_lowered) return false;

  emit_stmt(std::move(inline_stmt));
  out->value = result_index;
  out->type = return_type;
  return true;
}

bool Lowerer::call(const Expr& expression, ExprValue* out,
                   const TypeSpec* expected) {
  if (expression.operands.empty() ||
      expression.operands[0].kind != Expr::Kind::kIdentifier) {
    return fail(expression.span, "lower/unsupported-call",
                "F2 calls need a named function or type constructor");
  }
  const std::string name = expression.operands[0].text;
  TypeSpec constructor_type;
  if (type_spec_from_keyword(name, &constructor_type)) {
    return constructor(name, expression, expected, out);
  }
  // F3b: a declared user function inlines at the call site. Overloads share
  // the name and are selected by arity; a name with no body and no arity
  // match is refused by name rather than falling through to the builtins.
  const ast::FunctionDecl* match = find_user_function(name, expression.args.size());
  const ast::FunctionDecl* declared = nullptr;
  if (match == nullptr) {
    for (const ast::FunctionDecl* function : functions_) {
      if (function->name != name) continue;
      declared = function;
      break;
    }
  }
  if (match != nullptr) return user_call(*match, expression, out);
  if (declared != nullptr) {
    if (!declared->has_body) {
      return fail(expression.span, "lower/function-without-body",
                  "call to '" + name + "' has no function body to inline");
    }
    return fail(expression.span, "sema/arity-mismatch",
                "no overload of '" + name + "' takes " +
                    std::to_string(expression.args.size()) + " argument(s)");
  }
  return builtin(name, expression, expected, out);
}

bool Lowerer::constructor(const std::string& name, const Expr& expression,
                          const TypeSpec* expected, ExprValue* out) {
  TypeSpec type;
  if (!type_spec_from_keyword(name, &type)) {
    return fail(expression.span, "sema/unsupported-type",
                "unknown constructor '" + name + "'");
  }
  // F4c: `matrix(f)` is the diagonal constructor and `matrix(a, ..., p)` is
  // the sixteen-component literal. The emitter already spells both forms; a
  // different arity is a named refusal rather than a partially-built matrix.
  if (type.base == BaseType::kMatrix) {
    if (expression.args.size() == 1) {
      TypeSpec component_type;
      component_type.base = BaseType::kFloat;
      ExprValue argument;
      if (!expr(expression.args[0], &argument, &component_type)) return false;
      if (!is_scalar_numeric_type(argument.type)) {
        return fail(expression.args[0].span, "sema/type-mismatch",
                    "'" + name + "' diagonal constructor needs a scalar, got '" +
                        type_spec_name(argument.type) + "'");
      }
      ExprValue cast;
      if (!to_float(argument, expression.args[0].span, &cast)) return false;
      const int destination = add_temp(type);
      emit_op("assign", expression.span, {destination, cast.value});
      out->value = destination;
      out->type = type;
      return true;
    }
    if (expression.args.size() == 16) {
      const int destination = add_temp(type);
      std::vector<int> components;
      components.push_back(destination);
      TypeSpec component_type;
      component_type.base = BaseType::kFloat;
      for (const Expr& argument : expression.args) {
        ExprValue value;
        if (!expr(argument, &value, &component_type)) return false;
        if (!is_scalar_numeric_type(value.type)) {
          return fail(argument.span, "sema/type-mismatch",
                      "matrix components must be scalars, got '" +
                          type_spec_name(value.type) + "'");
        }
        ExprValue cast;
        if (!to_float(value, argument.span, &cast)) return false;
        components.push_back(cast.value);
      }
      emit_op("matrix", expression.span, std::move(components));
      out->value = destination;
      out->type = type;
      return true;
    }
    return fail(expression.span, "sema/arity-mismatch",
                "'" + name +
                    "' construction expects one scalar or sixteen components");
  }
  if (type.base == BaseType::kString || type.base == BaseType::kVoid) {
    return fail(expression.span, "lower/constructor-not-in-f2",
                "'" + name + "' construction needs a later phase");
  }

  if (is_scalar_numeric_type(type)) {
    if (expression.args.size() != 1) {
      return fail(expression.span, "sema/arity-mismatch",
                  "'" + name + "' expects one argument");
    }
    ExprValue argument;
    if (!expr(expression.args[0], &argument, &type)) return false;
    if (!assignment_compatible(argument.type, type)) {
      return fail(expression.args[0].span, "sema/type-mismatch",
                  "cannot construct '" + type_spec_name(type) + "' from '" +
                      type_spec_name(argument.type) + "'");
    }
    const int destination = add_temp(type);
    emit_op("assign", expression.span, {destination, argument.value});
    out->value = destination;
    out->type = type;
    return true;
  }

  // F4c: `color("hsv", h, s, v)` is OSL's string-selected colour
  // constructor. The emitter spells the HSV-to-RGB conversion; another space
  // is a named refusal rather than a silent RGB reinterpretation.
  if (!expression.args.empty() &&
      expression.args[0].kind == Expr::Kind::kString) {
    if (name != "color") {
      return fail(expression.args[0].span,
                  "lower/string-constructor-not-in-f4c",
                  "'" + name + "' does not take a colour-space name");
    }
    const std::string& space = expression.args[0].text;
    if (space != "hsv") {
      return fail(expression.args[0].span, "lower/color-space-not-in-f4c",
                  "colour space \"" + space +
                      "\" is not in the F4c slice (only hsv)");
    }
    if (expression.args.size() != 4) {
      return fail(expression.span, "sema/arity-mismatch",
                  "color(\"hsv\", ...) expects h, s, and v");
    }
    const int destination = add_temp(type);
    std::vector<int> components;
    components.push_back(destination);
    ExprValue space_value;
    if (!expr(expression.args[0], &space_value)) return false;
    components.push_back(space_value.value);
    TypeSpec component_type;
    component_type.base = BaseType::kFloat;
    for (std::size_t i = 1; i < 4; ++i) {
      ExprValue value;
      if (!expr(expression.args[i], &value, &component_type)) return false;
      if (!is_scalar_numeric_type(value.type)) {
        return fail(expression.args[i].span, "sema/type-mismatch",
                    "color(\"hsv\", ...) components must be scalars");
      }
      ExprValue cast;
      if (!to_float(value, expression.args[i].span, &cast)) return false;
      components.push_back(cast.value);
    }
    emit_op("color", expression.span, std::move(components));
    out->value = destination;
    out->type = type;
    return true;
  }

  // color/point/vector/normal
  if (expression.args.size() == 1) {
    ExprValue argument;
    if (!expr(expression.args[0], &argument, &type)) return false;
    if (is_triple_type(argument.type)) {
      const int destination = add_temp(type);
      emit_op("assign", expression.span, {destination, argument.value});
      out->value = destination;
      out->type = type;
      return true;
    }
    if (!is_scalar_numeric_type(argument.type)) {
      return fail(expression.args[0].span, "sema/type-mismatch",
                  "'" + name + "' constructor needs one scalar or a triple");
    }
    ExprValue cast;
    if (!to_float(argument, expression.args[0].span, &cast)) return false;
    const int destination = add_temp(type);
    emit_op(name, expression.span, {destination, cast.value});
    out->value = destination;
    out->type = type;
    return true;
  }

  if (expression.args.size() == 3) {
    const int destination = add_temp(type);
    std::vector<int> components;
    components.push_back(destination);
    TypeSpec component_type;
    component_type.base = BaseType::kFloat;
    for (const Expr& argument : expression.args) {
      ExprValue value;
      if (!expr(argument, &value, &component_type)) return false;
      if (!is_scalar_numeric_type(value.type)) {
        return fail(argument.span, "sema/type-mismatch",
                    "'" + name + "' components must be scalars");
      }
      ExprValue cast;
      if (!to_float(value, argument.span, &cast)) return false;
      components.push_back(cast.value);
    }
    emit_op(name, expression.span, std::move(components));
    out->value = destination;
    out->type = type;
    return true;
  }

  return fail(expression.span, "lower/constructor-not-in-f2",
              "'" + name + "' construction needs one or three arguments");
}

bool Lowerer::builtin(const std::string& name, const Expr& expression,
                      const TypeSpec* expected, ExprValue* out) {
  // F5: closure constructors. The emitter's Stage B packet owns the closed
  // set; the front end only validates the OSL signature and emits the same
  // `closure` op the `.oso` path carries.
  if (is_closure_constructor_name(name)) {
    return closure_builtin(name, expression, out);
  }
  // F4a: the noise family is context-typed; it has its own dispatcher.
  if (name == "noise" || name == "pnoise" || name == "snoise" ||
      name == "psnoise" || name == "cellnoise" || name == "pcellnoise" ||
      name == "hashnoise" || name == "phashnoise" ||
      name == "simplexnoise" || name == "usimplexnoise" ||
      name == "genericnoise" || name == "genericpnoise") {
    return noise_builtin(name, expression, expected, out);
  }
  // F4c: curve evaluation over a fixed-size knot array.
  if (name == "spline" || name == "splineinverse") {
    return spline_builtin(name, expression, expected, out);
  }
  // F4c: the projection surface. The emitter owns both the matrix helpers and
  // the named-space composition; the front end only folds the space names and
  // selects the point/vector/normal helper.
  if (name == "transform" || name == "transformv" || name == "transformn") {
    return transform_builtin(name, expression, expected, out);
  }
  // F4c: the closed attribute service set the emitter already answers.
  if (name == "getattribute" || name == "isconnected" ||
      name == "isconstant") {
    return attribute_builtin(name, expression, expected, out);
  }
  // F4c: the ray-type predicate. Only the camera bit is transported today.
  if (name == "raytype") {
    return raytype_builtin(name, expression, expected, out);
  }
  // F4c: the texture surface. The emitter owns the sampler and the plan-time
  // image binding; the front end folds names and selects the result overload.
  if (name == "texture" || name == "texture3d" || name == "environment") {
    return texture_builtin(name, expression, expected, out);
  }
  if (name == "gettextureinfo") {
    return texture_info_builtin(expression, out);
  }
  enum class Result { kArgument, kPromote, kFloat, kVector };
  Result result_kind = Result::kPromote;
  std::size_t minimum = 1;
  std::size_t maximum = 1;

  if (name == "abs" || name == "fabs" || name == "floor" ||
      name == "ceil" || name == "round" || name == "trunc" ||
      name == "sign" || name == "degrees" || name == "radians" ||
      name == "sin" || name == "cos" || name == "tan" ||
      name == "asin" || name == "acos" || name == "atan" ||
      name == "sinh" || name == "cosh" || name == "tanh" ||
      name == "sqrt" || name == "inversesqrt" || name == "cbrt" ||
      name == "exp" || name == "exp2" || name == "log" ||
      name == "log2" || name == "log10" || name == "normalize" ||
      name == "sqr") {
    result_kind = Result::kArgument;
  } else if (name == "length" || name == "distance" || name == "dot") {
    result_kind = Result::kFloat;
    minimum = name == "length" ? 1 : 2;
    maximum = minimum;
  } else if (name == "cross") {
    result_kind = Result::kVector;
    minimum = maximum = 2;
  } else if (name == "min" || name == "max" || name == "pow" ||
             name == "atan2" || name == "fmod" || name == "hypot" ||
             name == "mod") {
    minimum = maximum = 2;
  } else if (name == "clamp" || name == "mix" || name == "smoothstep") {
    minimum = maximum = 3;
  } else {
    return fail(expression.span, "sema/unknown-function",
                "unknown function '" + name + "'");
  }

  if (expression.args.size() < minimum ||
      expression.args.size() > maximum) {
    return fail(expression.span, "sema/arity-mismatch",
                "'" + name + "' expects " + std::to_string(minimum) +
                    " argument(s), got " +
                    std::to_string(expression.args.size()));
  }

  std::vector<ExprValue> args;
  for (const Expr& argument : expression.args) {
    ExprValue value;
    if (!expr(argument, &value)) return false;
    if (!is_scalar_numeric_type(value.type) && !is_triple_type(value.type)) {
      return fail(argument.span, "sema/type-mismatch",
                  "'" + name + "' argument has unsupported type '" +
                      type_spec_name(value.type) + "'");
    }
    args.push_back(value);
  }

  if ((name == "dot" || name == "normalize") &&
      !is_triple_type(args[0].type)) {
    return fail(expression.span, "sema/type-mismatch",
                "'" + name + "' needs a color/point/vector/normal operand");
  }
  if (name == "dot" && !is_triple_type(args[1].type)) {
    return fail(expression.span, "sema/type-mismatch",
                "'dot' needs two color/point/vector/normal operands");
  }
  if (name == "distance" && (!is_triple_type(args[0].type) ||
                             !is_triple_type(args[1].type))) {
    return fail(expression.span, "sema/type-mismatch",
                "'distance' needs two color/point/vector/normal operands");
  }

  TypeSpec result_type;
  if (result_kind == Result::kFloat) {
    result_type.base = BaseType::kFloat;
  } else if (result_kind == Result::kVector) {
    // cross() returns a vector even when its arguments are points/normals.
    result_type.base = BaseType::kVector;
    if (!is_triple_type(args[0].type) || !is_triple_type(args[1].type)) {
      return fail(expression.span, "sema/type-mismatch",
                  "'" + name + "' needs vector operands");
    }
  } else if (result_kind == Result::kArgument) {
    result_type = args[0].type;
  } else {
    result_type = args[0].type;
    for (std::size_t i = 1; i < args.size(); ++i)
      result_type = promote_numeric_type(result_type, args[i].type);
  }

  const int destination = add_temp(result_type);
  std::vector<int> operands;
  operands.push_back(destination);
  for (const ExprValue& argument : args) operands.push_back(argument.value);
  emit_op(name, expression.span, std::move(operands));
  out->value = destination;
  out->type = result_type;
  return true;
}

bool Lowerer::spline_builtin(const std::string& name, const Expr& expression,
                             const TypeSpec* expected, ExprValue* out) {
  (void)expected;
  if (expression.args.size() != 4) {
    return fail(expression.span, "sema/arity-mismatch",
                "'" + name +
                    "' expects (basis, x, count, knots), got " +
                    std::to_string(expression.args.size()) + " argument(s)");
  }

  // The basis and count select the emitter's helper at compile time, exactly
  // like oslc's constant-folded `spline` op. A dynamic basis or count cannot
  // become a helper call, so it refuses here rather than at emit time.
  const Expr& basis_expr = expression.args[0];
  if (basis_expr.kind != Expr::Kind::kString) {
    return fail(basis_expr.span, "lower/spline-not-in-f4c",
                "the spline basis must be a compile-time string constant");
  }
  const std::string& basis = basis_expr.text;
  if (!(basis.empty() || basis == "linear" || basis == "catmullrom" ||
        basis == "bezier" || basis == "bspline" || basis == "hermite" ||
        basis == "constant")) {
    return fail(basis_expr.span, "lower/spline-basis-not-in-f4c",
                "spline basis \"" + basis +
                    "\" is not supported (catmullrom, bezier, bspline, "
                    "hermite, linear, constant)");
  }

  // The coordinate is any scalar; an int is cast to float by the emitter.
  ExprValue x;
  if (!expr(expression.args[1], &x)) return false;
  if (!is_scalar_numeric_type(x.type)) {
    return fail(expression.args[1].span, "sema/type-mismatch",
                "the spline coordinate must be a scalar, got '" +
                    type_spec_name(x.type) + "'");
  }
  ExprValue x_float;
  if (!to_float(x, expression.args[1].span, &x_float)) return false;

  ExprValue count;
  if (!expr(expression.args[2], &count)) return false;
  if (count.value < 0 || count.type.base != BaseType::kInt ||
      count.type.array_len != 0 || count.dotted.size() != 0) {
    return fail(expression.args[2].span, "lower/spline-count-not-constant",
                "the spline knot count must be a compile-time int");
  }
  const ir::Value& count_value =
      out_->values[static_cast<std::size_t>(count.value)];
  if (!count_value.is_constant || count_value.defaults.size() != 1 ||
      count_value.defaults[0].kind != DefaultValue::Kind::kInt) {
    return fail(expression.args[2].span, "lower/spline-count-not-constant",
                "the spline knot count must be a compile-time int");
  }
  int knot_count = 0;
  try {
    knot_count = std::stoi(count_value.defaults[0].text);
  } catch (...) {
    return fail(expression.args[2].span, "lower/spline-count-not-constant",
                "the spline knot count must be a compile-time int");
  }
  if (knot_count < 4) {
    return fail(expression.args[2].span, "lower/spline-count-not-in-f4c",
                "the spline knot count must be at least 4 (got " +
                    std::to_string(knot_count) + ")");
  }

  // The knots are a fixed-size array of float or a triple type. A struct,
  // unsized, constant, or too-short array is a located refusal.
  ExprValue knots;
  if (!expr(expression.args[3], &knots)) return false;
  if (knots.dotted.size() != 0 || knots.type.base == BaseType::kStruct ||
      knots.type.closure || knots.type.array_len <= 0) {
    return fail(expression.args[3].span, "lower/spline-knots-not-in-f4c",
                "the spline knots must be a fixed-size local or parameter "
                "array, got '" +
                    type_spec_name(knots.type) + "'");
  }
  TypeSpec element = knots.type;
  element.array_len = 0;
  if (!is_scalar_numeric_type(element) && !is_triple_type(element)) {
    return fail(expression.args[3].span, "lower/spline-knots-not-in-f4c",
                "spline knots must be float, color, point, vector, or normal, "
                "got '" +
                    type_spec_name(element) + "'");
  }
  if (element.base == BaseType::kInt) {
    return fail(expression.args[3].span, "lower/spline-knots-not-in-f4c",
                "int spline knots are not in the F4c slice; use a float "
                "array");
  }
  if (knots.value < 0) {
    return fail(expression.args[3].span, "lower/spline-knots-not-in-f4c",
                "the spline knots must be a named array");
  }
  const ir::Value& knots_value =
      out_->values[static_cast<std::size_t>(knots.value)];
  if (knots_value.is_constant) {
    return fail(expression.args[3].span, "lower/spline-knots-not-in-f4c",
                "a constant knot array is not in the F4c slice; assign it to "
                "a local array first");
  }
  if (knots.type.array_len < knot_count) {
    return fail(expression.args[3].span, "lower/spline-knots-not-in-f4c",
                "the knot array has " + std::to_string(knots.type.array_len) +
                    " elements but the knot count is " +
                    std::to_string(knot_count));
  }

  // splineinverse is scalar-only; spline returns the knot element type, which
  // is what oslc's overload resolution selects.
  TypeSpec result_type = element;
  if (name == "splineinverse") {
    if (element.base != BaseType::kFloat) {
      return fail(expression.span, "lower/splineinverse-not-in-f4c",
                  "splineinverse needs a float knot array, got '" +
                      type_spec_name(element) + "'");
    }
    result_type.base = BaseType::kFloat;
  }

  const int destination = add_temp(result_type);
  ExprValue basis_value;
  if (!expr(basis_expr, &basis_value)) return false;
  emit_op(name, expression.span,
          {destination, basis_value.value, x_float.value, count.value,
           knots.value});
  out->value = destination;
  out->type = result_type;
  return true;
}

bool Lowerer::transform_builtin(const std::string& name, const Expr& expression,
                                const TypeSpec* expected, ExprValue* out) {
  (void)expected;
  const std::size_t argc = expression.args.size();
  if (argc < 2 || argc > 3) {
    return fail(expression.span, "sema/arity-mismatch",
                "'" + name +
                    "' expects (matrix, value), (space, value), or "
                    "(from-space, to-space, value), got " +
                    std::to_string(argc) + " argument(s)");
  }

  // The three-argument form is always the named-space two-string form. The
  // two-argument form is either (space, value) or (matrix, value).
  bool matrix_form = false;
  bool has_from_space = false;
  std::size_t from_index = 0;
  std::size_t to_index = 0;
  std::size_t value_index = 0;
  ExprValue first_value;
  bool have_first_value = false;
  if (argc == 3) {
    has_from_space = true;
    from_index = 0;
    to_index = 1;
    value_index = 2;
    if (expression.args[from_index].kind != Expr::Kind::kString ||
        expression.args[to_index].kind != Expr::Kind::kString) {
      return fail(expression.args[from_index].span,
                  "lower/transform-space-not-constant",
                  "the transform from/to spaces must be compile-time string "
                  "constants");
    }
  } else {
    // The two-argument form is ambiguous until the first argument is typed:
    // a matrix selects the matrix form, a string is a (possibly dynamic)
    // named space. Evaluate it once so a matrix constructor is not emitted
    // twice on the refusal path.
    if (!expr(expression.args[0], &first_value)) return false;
    have_first_value = true;
    if (first_value.type.array_len == 0 &&
        first_value.type.base == BaseType::kString) {
      to_index = 0;
      value_index = 1;
    } else {
      matrix_form = true;
      value_index = 1;
    }
  }

  // The named spaces must be ones the hit payload can transport. Rejecting
  // them here keeps the source diagnostic attached to the authored span
  // instead of waiting for the emitter's line-only error.
  const auto space_operand = [&](std::size_t index, ExprValue* space_value)
      -> bool {
    const Expr& space = expression.args[index];
    if (space.kind != Expr::Kind::kString) {
      return fail(space.span, "lower/transform-space-not-constant",
                  "the transform space must be a compile-time string "
                  "constant");
    }
    if (!(space.text.empty() || space.text == "common" ||
          space.text == "object" || space.text == "world" ||
          space.text == "camera")) {
      return fail(space.span, "lower/transform-space-not-in-f4c",
                  "space \"" + space.text +
                      "\" is not transported (object, world and camera are; "
                      "screen/raster/NDC/shader are not)");
    }
    return expr(space, space_value);
  };

  ExprValue matrix_value;
  if (matrix_form) {
    matrix_value = first_value;
    if (!have_first_value || matrix_value.type.array_len != 0 ||
        matrix_value.type.base != BaseType::kMatrix) {
      return fail(expression.args[0].span, "lower/transform-form-not-in-f4c",
                  "the first transform argument must be a matrix (the matrix "
                  "form) or a compile-time space name, got '" +
                      type_spec_name(matrix_value.type) + "'");
    }
  }

  ExprValue value;
  if (!expr(expression.args[value_index], &value)) return false;

  // `transform` is overloaded on its value type; the explicit spellings keep
  // their OSL signature. A colour value belongs to transformc(), which is a
  // different helper and outside this slice.
  std::string op_name = name;
  if (name == "transform") {
    if (value.type.array_len == 0 && value.type.base == BaseType::kPoint) {
      op_name = "transform";
    } else if (value.type.array_len == 0 &&
               value.type.base == BaseType::kVector) {
      op_name = "transformv";
    } else if (value.type.array_len == 0 &&
               value.type.base == BaseType::kNormal) {
      op_name = "transformn";
    } else if (value.type.array_len == 0 &&
               value.type.base == BaseType::kColor) {
      return fail(expression.args[value_index].span,
                  "lower/transform-value-not-in-f4c",
                  "transform() of a colour needs transformc(), which is not "
                  "in the F4c slice");
    } else {
      return fail(expression.args[value_index].span,
                  "lower/transform-value-not-in-f4c",
                  "transform() needs a point, vector, or normal value, got '" +
                      type_spec_name(value.type) + "'");
    }
  } else if (name == "transformv") {
    if (value.type.array_len != 0 ||
        value.type.base != BaseType::kVector) {
      return fail(expression.args[value_index].span, "sema/type-mismatch",
                  "transformv() needs a vector value, got '" +
                      type_spec_name(value.type) + "'");
    }
  } else if (name == "transformn") {
    if (value.type.array_len != 0 ||
        value.type.base != BaseType::kNormal) {
      return fail(expression.args[value_index].span, "sema/type-mismatch",
                  "transformn() needs a normal value, got '" +
                      type_spec_name(value.type) + "'");
    }
  }

  ExprValue from_space;
  ExprValue to_space;
  if (!matrix_form) {
    if (has_from_space && !space_operand(from_index, &from_space)) return false;
    if (!space_operand(to_index, &to_space)) return false;
  }

  const int destination = add_temp(value.type);
  std::vector<int> operands;
  operands.push_back(destination);
  if (matrix_form) {
    operands.push_back(matrix_value.value);
  } else if (has_from_space) {
    operands.push_back(from_space.value);
  }
  if (!matrix_form) operands.push_back(to_space.value);
  operands.push_back(value.value);
  emit_op(op_name, expression.span, std::move(operands));
  out->value = destination;
  out->type = value.type;
  return true;
}

bool Lowerer::attribute_builtin(const std::string& name, const Expr& expression,
                                const TypeSpec* expected, ExprValue* out) {
  (void)expected;
  TypeSpec int_type;
  int_type.base = BaseType::kInt;

  if (name == "getattribute") {
    // Only the two-argument (name, data) form is in the emitter's attribute
    // slice; the object and array-index forms need object bindings.
    if (expression.args.size() != 2) {
      return fail(expression.span, "lower/getattribute-form-not-in-f4c",
                  "'getattribute' expects (name, data); the object and "
                  "array-index forms are not in the F4c slice");
    }
    const Expr& name_expr = expression.args[0];
    if (name_expr.kind != Expr::Kind::kString) {
      return fail(name_expr.span, "lower/getattribute-name-not-constant",
                  "the getattribute name must be a compile-time string "
                  "constant");
    }
    // The destination is an output parameter and must be a simple writable
    // lvalue. The emitter owns the found/miss semantics for the closed name
    // set; the front end only enforces the storage contract.
    if (expression.args[1].kind != Expr::Kind::kIdentifier) {
      return fail(expression.args[1].span,
                  "lower/getattribute-target-not-in-f4c",
                  "the getattribute data argument must be a simple writable "
                  "local or output parameter");
    }
    int target = -1;
    TypeSpec target_type;
    if (!lvalue(expression.args[1], &target, &target_type)) return false;
    const ir::Value& data = out_->values[static_cast<std::size_t>(target)];
    if (data.is_constant || data.is_input_param || data.is_global) {
      return fail(expression.args[1].span,
                  "lower/getattribute-target-not-in-f4c",
                  "getattribute needs a writable local or output parameter, "
                  "not a constant, input parameter, or global");
    }
    if (target_type.array_len != 0 ||
        (!is_scalar_numeric_type(target_type) &&
         !is_triple_type(target_type))) {
      return fail(expression.args[1].span,
                  "lower/getattribute-target-not-in-f4c",
                  "getattribute data must be an int, float, color, point, "
                  "vector, or normal, got '" +
                      type_spec_name(target_type) + "'");
    }
    ExprValue name_value;
    if (!expr(name_expr, &name_value)) return false;
    const int destination = add_temp(int_type);
    emit_op("getattribute", expression.span,
            {destination, name_value.value, target});
    out->value = destination;
    out->type = int_type;
    return true;
  }

  if (name == "isconnected") {
    if (expression.args.size() != 1) {
      return fail(expression.span, "sema/arity-mismatch",
                  "'isconnected' expects one parameter argument, got " +
                      std::to_string(expression.args.size()));
    }
    if (expression.args[0].kind != Expr::Kind::kIdentifier) {
      return fail(expression.args[0].span,
                  "lower/isconnected-argument-not-parameter",
                  "isconnected() needs a named shader parameter");
    }
    ExprValue argument;
    if (!expr(expression.args[0], &argument)) return false;
    if (argument.value < 0) {
      return fail(expression.args[0].span,
                  "lower/isconnected-argument-not-parameter",
                  "isconnected() needs a scalar shader parameter, not an "
                  "aggregate");
    }
    const ir::Value& value =
        out_->values[static_cast<std::size_t>(argument.value)];
    if (!(value.is_input_param || value.is_output_param)) {
      return fail(expression.args[0].span,
                  "lower/isconnected-argument-not-parameter",
                  "isconnected() needs a shader parameter, not a local or "
                  "global");
    }
    const int destination = add_temp(int_type);
    emit_op("isconnected", expression.span, {destination, argument.value});
    out->value = destination;
    out->type = int_type;
    return true;
  }

  // isconstant: the operand is evaluated normally and the emitter answers
  // from its constant-symbol flag. There is no source-level constant folding,
  // so a local or parameter is honestly reported as not constant.
  if (expression.args.size() != 1) {
    return fail(expression.span, "sema/arity-mismatch",
                "'isconstant' expects one argument, got " +
                    std::to_string(expression.args.size()));
  }
  ExprValue argument;
  if (!expr(expression.args[0], &argument)) return false;
  if (argument.value < 0) {
    return fail(expression.args[0].span,
                "lower/isconstant-operand-not-in-f4c",
                "isconstant() needs a value operand; aggregates do not have "
                "a single constant flag in the F4c slice");
  }
  const int destination = add_temp(int_type);
  emit_op("isconstant", expression.span, {destination, argument.value});
  out->value = destination;
  out->type = int_type;
  return true;
}

bool Lowerer::raytype_builtin(const std::string& name, const Expr& expression,
                              const TypeSpec* expected, ExprValue* out) {
  (void)expected;
  (void)name;
  if (expression.args.size() != 1) {
    return fail(expression.span, "sema/arity-mismatch",
                "'raytype' expects one ray-type name, got " +
                    std::to_string(expression.args.size()));
  }
  const Expr& name_expr = expression.args[0];
  if (name_expr.kind != Expr::Kind::kString) {
    return fail(name_expr.span, "lower/raytype-name-not-constant",
                "the raytype name must be a compile-time string constant");
  }
  const std::string& ray_type = name_expr.text;
  static const char* const kRayTypes[] = {
      "camera",   "shadow",  "reflection", "refraction",
      "diffuse",  "glossy",  "subsurface", "displacement",
  };
  bool known = false;
  for (const char* candidate : kRayTypes) {
    if (ray_type == candidate) {
      known = true;
      break;
    }
  }
  if (!known) {
    return fail(name_expr.span, "lower/raytype-not-an-osl-ray-type",
                "raytype(\"" + ray_type + "\") is not an OSL ray type");
  }
  if (ray_type != "camera") {
    return fail(name_expr.span, "lower/raytype-not-in-f4c",
                "raytype(\"" + ray_type +
                    "\") is not in the F4c slice (only 'camera' is "
                    "transported)");
  }
  ExprValue name_value;
  if (!expr(name_expr, &name_value)) return false;
  TypeSpec int_type;
  int_type.base = BaseType::kInt;
  const int destination = add_temp(int_type);
  emit_op("raytype", expression.span, {destination, name_value.value});
  out->value = destination;
  out->type = int_type;
  return true;
}

bool Lowerer::closure_builtin(const std::string& name, const Expr& expression,
                              ExprValue* out) {
  TypeSpec closure_type;
  closure_type.base = BaseType::kColor;
  closure_type.closure = true;

  const auto unsupported = [&](const std::string& why) {
    return fail(expression.span, "lower/closure-not-in-f5",
                "closure '" + name + "' " + why);
  };
  if (name == "microfacet_beckmann" || name == "microfacet_ggx") {
    return unsupported(
        "is not in the Stage B closure-packet slice; use "
        "microfacet(\"ggx\", ...), the packet carries no Beckmann/GGX "
        "distribution distinction");
  }
  if (name == "phong" || name == "ward" || name == "ashikhmin_shirley") {
    return unsupported(
        "is not in the Stage B closure-packet slice (the packet has no lobe "
        "for that BRDF)");
  }
  if (name == "subsurface" || name == "bssrdf") {
    return unsupported(
        "is not in the Stage B closure-packet slice (the packet has no "
        "subsurface lobe)");
  }

  std::vector<ExprValue> args;
  args.reserve(expression.args.size());

  const auto arity = [&](std::size_t wanted) {
    if (expression.args.size() == wanted) return true;
    return fail(expression.span, "sema/arity-mismatch",
                "'" + name + "' expects " + std::to_string(wanted) +
                    " argument(s), got " +
                    std::to_string(expression.args.size()));
  };
  const auto type_error = [&](std::size_t index, const std::string& formal,
                              const TypeSpec& got) {
    return fail(expression.args[index].span, "sema/type-mismatch",
                "closure '" + name + "' expects " + formal + ", got '" +
                    type_spec_name(got) + "'");
  };
  const auto vector_arg = [&](std::size_t index, const char* formal) {
    ExprValue value;
    if (!expr(expression.args[index], &value)) return false;
    if (!is_triple_type(value.type) || value.type.base == BaseType::kColor)
      return type_error(index, formal, value.type);
    args.push_back(value);
    return true;
  };
  const auto colour_arg = [&](std::size_t index, const char* formal) {
    ExprValue value;
    if (!expr(expression.args[index], &value)) return false;
    if (is_scalar_numeric_type(value.type)) {
      if (value.type.base == BaseType::kInt &&
          !to_float(value, expression.args[index].span, &value))
        return false;
      args.push_back(value);
      return true;
    }
    if (is_triple_type(value.type) && value.type.base == BaseType::kColor) {
      args.push_back(value);
      return true;
    }
    return type_error(index, formal, value.type);
  };
  const auto float_arg = [&](std::size_t index, const char* formal) {
    ExprValue value;
    if (!expr(expression.args[index], &value)) return false;
    if (!is_scalar_numeric_type(value.type))
      return type_error(index, formal, value.type);
    args.push_back(value);
    return true;
  };
  const auto distribution_arg = [&](std::size_t index) {
    ExprValue value;
    if (!expr(expression.args[index], &value)) return false;
    if (value.type.base != BaseType::kString || value.type.array_len != 0 ||
        value.type.closure)
      return type_error(index, "a compile-time distribution string", value.type);
    const ir::Value& constant =
        out_->values[static_cast<std::size_t>(value.value)];
    if (!constant.is_constant) {
      return fail(expression.args[index].span,
                  "lower/closure-distribution-not-constant",
                  "the closure distribution must be a compile-time string "
                  "constant");
    }
    args.push_back(value);
    return true;
  };

  if (name == "diffuse") {
    if (!arity(1) || !vector_arg(0, "a normal")) return false;
  } else if (name == "emission" || name == "background" ||
             name == "transparent" || name == "transparent_bsdf" ||
             name == "holdout") {
    if (!arity(0)) return false;
  } else if (name == "uniform_edf") {
    if (!arity(1) || !colour_arg(0, "a color emittance")) return false;
  } else if (name == "sheen_bsdf") {
    if (!arity(3) || !vector_arg(0, "a normal") ||
        !colour_arg(1, "a color albedo") ||
        !float_arg(2, "a float roughness"))
      return false;
  } else if (name == "oren_nayar_diffuse_bsdf") {
    if (!arity(3) || !vector_arg(0, "a normal") ||
        !colour_arg(1, "a color albedo") ||
        !float_arg(2, "a float roughness"))
      return false;
  } else if (name == "dielectric_bsdf") {
    if (!arity(8) || !vector_arg(0, "a normal") ||
        !vector_arg(1, "a tangent vector") ||
        !colour_arg(2, "a color reflection_tint") ||
        !colour_arg(3, "a color transmission_tint") ||
        !float_arg(4, "a float roughness_x") ||
        !float_arg(5, "a float roughness_y") ||
        !float_arg(6, "a float ior") || !distribution_arg(7))
      return false;
    const ir::Value& distribution =
        out_->values[static_cast<std::size_t>(args[7].value)];
    if (distribution.defaults.size() != 1 ||
        distribution.defaults[0].text != "ggx") {
      return fail(expression.args[7].span,
                  "lower/closure-distribution-not-in-f5",
                  "dielectric_bsdf distribution '" +
                      (distribution.defaults.empty()
                           ? std::string()
                           : distribution.defaults[0].text) +
                      "' is not in the F5 closure-packet slice (ggx only)");
    }
    // The Stage B coat slice transports the reflection half only; the emitter
    // requires a constant-zero transmission tint. Fold a literal zero colour
    // to a constant so the emitter can prove that, and refuse anything else by
    // name instead of dropping the transmission half.
    if (!is_zero_color_expression(expression.args[3])) {
      return fail(expression.args[3].span,
                  "lower/closure-dielectric-transmission-not-zero",
                  "dielectric_bsdf transmission_tint must be a constant zero "
                  "in the F5 closure-packet slice (reflection only)");
    }
    TypeSpec color_type;
    color_type.base = BaseType::kColor;
    DefaultValue zero;
    zero.kind = DefaultValue::Kind::kFloat;
    zero.text = "0";
    args[3].value = add_constant(color_type, std::move(zero));
    args[3].type = color_type;
  } else if (name == "reflection") {
    if (expression.args.size() != 1 && expression.args.size() != 2) {
      return fail(expression.span, "sema/arity-mismatch",
                  "'reflection' expects (normal) or (normal, float eta), got " +
                      std::to_string(expression.args.size()) +
                      " argument(s)");
    }
    if (!vector_arg(0, "a normal")) return false;
    if (expression.args.size() == 2 && !float_arg(1, "a float eta"))
      return false;
  } else if (name == "refraction") {
    if (!arity(2) || !vector_arg(0, "a normal") ||
        !float_arg(1, "a float eta"))
      return false;
  } else if (name == "microfacet") {
    if (expression.args.size() != 5 && expression.args.size() != 7) {
      return fail(expression.span, "sema/arity-mismatch",
                  "'microfacet' expects (distribution, N, U, xalpha, yalpha, "
                  "eta, refract) or (distribution, N, alpha, eta, refract), "
                  "got " +
                      std::to_string(expression.args.size()) +
                      " argument(s)");
    }
    if (!distribution_arg(0)) return false;
    const ir::Value& distribution =
        out_->values[static_cast<std::size_t>(args[0].value)];
    if (distribution.defaults.size() != 1 ||
        distribution.defaults[0].text != "ggx") {
      return fail(expression.args[0].span,
                  "lower/closure-distribution-not-in-f5",
                  "microfacet distribution '" +
                      (distribution.defaults.empty()
                           ? std::string()
                           : distribution.defaults[0].text) +
                      "' is not in the F5 closure-packet slice (ggx only)");
    }
    if (!vector_arg(1, "a normal")) return false;
    if (expression.args.size() == 7) {
      if (!vector_arg(2, "a tangent vector") ||
          !float_arg(3, "a float xalpha") ||
          !float_arg(4, "a float yalpha") || !float_arg(5, "a float eta") ||
          !float_arg(6, "a float refract"))
        return false;
    } else {
      if (!float_arg(2, "a float alpha") ||
          !float_arg(3, "a float eta") ||
          !float_arg(4, "a float refract"))
        return false;
    }
  } else {
    return unsupported("is not in the F5 closure-packet slice");
  }

  TypeSpec string_type;
  string_type.base = BaseType::kString;
  DefaultValue constructor_name;
  constructor_name.kind = DefaultValue::Kind::kString;
  constructor_name.text = name;
  const int constructor_index =
      add_constant(string_type, std::move(constructor_name));

  const int destination = add_temp(closure_type);
  std::vector<int> operands;
  operands.reserve(args.size() + 2);
  operands.push_back(destination);
  operands.push_back(constructor_index);
  for (const ExprValue& argument : args) operands.push_back(argument.value);
  emit_op("closure", expression.span, std::move(operands));

  out->value = destination;
  out->type = closure_type;
  return true;
}

bool Lowerer::texture_builtin(const std::string& name, const Expr& expression,
                              const TypeSpec* expected, ExprValue* out) {
  const bool two_d = name == "texture";
  const bool environment_map = name == "environment";
  // `texture` needs a filename plus s and t; the 3D and environment forms need
  // a filename plus one point/vector coordinate.
  const std::size_t minimum = two_d ? 3u : 2u;
  if (expression.args.size() < minimum) {
    return fail(expression.span, "sema/arity-mismatch",
                "'" + name + "' expects a filename and " +
                    (two_d ? "s and t" : "a point/vector coordinate"));
  }

  // oslc has color and float overloads. A triple destination selects the
  // color result; everything else, including an untyped operand, selects the
  // float result. The emitter only distinguishes color from float, so a
  // vector/normal destination still returns color and the assignment converts.
  TypeSpec result_type;
  result_type.base = (expected != nullptr && expected->array_len == 0 &&
                      is_triple_type(*expected))
                         ? BaseType::kColor
                         : BaseType::kFloat;

  const Expr& filename_expr = expression.args[0];
  ExprValue filename;
  if (filename_expr.kind == Expr::Kind::kString) {
    if (filename_expr.text.empty()) {
      return fail(filename_expr.span, "lower/texture-filename-not-in-f4c",
                  "the texture filename is empty");
    }
    if (!expr(filename_expr, &filename)) return false;
  } else if (filename_expr.kind == Expr::Kind::kIdentifier) {
    // The plan resolves a scalar string input parameter (authored channel or
    // `.oso` default) before loading pixels. String locals and computed names
    // would be value-dependent, which this slice does not transport.
    if (!expr(filename_expr, &filename)) return false;
    const ir::Value& value =
        out_->values[static_cast<std::size_t>(filename.value)];
    if (!(value.is_input_param && value.type.base == BaseType::kString &&
          value.type.array_len == 0)) {
      return fail(filename_expr.span, "lower/texture-filename-not-in-f4c",
                  "the texture filename must be a compile-time string "
                  "constant or a scalar string input parameter");
    }
  } else {
    return fail(filename_expr.span, "lower/texture-filename-not-in-f4c",
                "the texture filename must be a compile-time string "
                "constant or a scalar string input parameter");
  }

  std::vector<int> operands;
  operands.push_back(-1);  // destination, filled after the operands are typed
  operands.push_back(filename.value);

  std::size_t option_start = 0;
  if (two_d) {
    for (std::size_t i = 1; i <= 2; ++i) {
      ExprValue coordinate;
      if (!expr(expression.args[i], &coordinate)) return false;
      if (!is_scalar_numeric_type(coordinate.type) ||
          coordinate.type.array_len != 0) {
        return fail(expression.args[i].span, "sema/type-mismatch",
                    "the 2D texture coordinates must be float s and t, got '" +
                        type_spec_name(coordinate.type) + "'");
      }
      operands.push_back(coordinate.value);
    }
    option_start = 3;
  } else {
    ExprValue coordinate;
    if (!expr(expression.args[1], &coordinate)) return false;
    if (!is_triple_type(coordinate.type) || coordinate.type.array_len != 0) {
      return fail(expression.args[1].span, "sema/type-mismatch",
                  std::string("the ") +
                      (environment_map ? "environment direction"
                                       : "3D texture coordinate") +
                      " must be a point/vector, got '" +
                      type_spec_name(coordinate.type) + "'");
    }
    operands.push_back(coordinate.value);
    option_start = 2;
  }

  // Explicit derivatives (`texture(f, s, t, dsdx, dtdx, dsdy, dtdy)`) need the
  // O3 differential block; the emitter refuses them, so name the form here.
  if (option_start < expression.args.size() &&
      (expression.args[option_start].kind == Expr::Kind::kFloat ||
       expression.args[option_start].kind == Expr::Kind::kInt)) {
    ExprValue derivative;
    if (!expr(expression.args[option_start], &derivative)) return false;
    if (is_scalar_numeric_type(derivative.type)) {
      return fail(expression.args[option_start].span,
                  "lower/texture-derivatives-not-in-f4c",
                  "explicit texture derivatives are not in the F4c slice "
                  "(there is no differential block for texture yet)");
    }
  }

  const auto lower_ascii = [](std::string value) {
    for (char& c : value)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
  };

  for (std::size_t i = option_start; i < expression.args.size();) {
    const Expr& key_expr = expression.args[i];
    if (key_expr.kind != Expr::Kind::kString) {
      return fail(key_expr.span, "lower/texture-option-not-in-f4c",
                  "texture option names must be compile-time string "
                  "constants");
    }
    if (i + 1 >= expression.args.size()) {
      return fail(key_expr.span, "lower/texture-option-not-in-f4c",
                  "texture option '" + key_expr.text +
                      "' is missing its value");
    }
    const std::string& key = key_expr.text;
    const Expr& value_expr = expression.args[i + 1];
    ExprValue value;
    if (key == "wrap") {
      if (value_expr.kind != Expr::Kind::kString) {
        return fail(value_expr.span, "lower/texture-option-not-in-f4c",
                    "the 'wrap' option must be a compile-time string "
                    "constant");
      }
      const std::string mode = lower_ascii(value_expr.text);
      const bool known = mode == "repeat" || mode == "periodic" ||
                         mode == "default" || mode == "clamp" ||
                         mode == "mirror" || mode == "black";
      if (!known) {
        return fail(value_expr.span, "lower/texture-option-not-in-f4c",
                    "texture wrap mode '" + value_expr.text +
                        "' is not in the F4c slice (periodic/repeat/clamp/"
                        "mirror/black only)");
      }
      if (!expr(value_expr, &value)) return false;
    } else if (key == "colorspace") {
      if (value_expr.kind != Expr::Kind::kString) {
        return fail(value_expr.span, "lower/texture-option-not-in-f4c",
                    "the 'colorspace' option must be a compile-time string "
                    "constant");
      }
      const std::string space = lower_ascii(value_expr.text);
      const bool known = space == "linear" || space == "lin" ||
                         space == "scene_linear" || space == "data" ||
                         space == "srgb" || space == "srgb_texture";
      if (!known) {
        return fail(value_expr.span, "lower/texture-option-not-in-f4c",
                    "texture color space '" + value_expr.text +
                        "' is not in the F4c slice (linear/sRGB only)");
      }
      if (!expr(value_expr, &value)) return false;
    } else if (key == "alpha") {
      if (!expr(value_expr, &value)) return false;
      if (value.value < 0 ||
          out_->values[static_cast<std::size_t>(value.value)].is_constant ||
          out_->values[static_cast<std::size_t>(value.value)].is_input_param ||
          out_->values[static_cast<std::size_t>(value.value)].is_global) {
        return fail(value_expr.span, "lower/texture-option-not-in-f4c",
                    "the 'alpha' output must be a writable float lvalue, not "
                    "a constant, input parameter, or global");
      }
      if (value.type.base != BaseType::kFloat || value.type.array_len != 0) {
        return fail(value_expr.span, "sema/type-mismatch",
                    "the 'alpha' output must be float, got '" +
                        type_spec_name(value.type) + "'");
      }
    } else if (key == "swrap" || key == "twrap" || key == "rwrap") {
      return fail(key_expr.span, "lower/texture-option-not-in-f4c",
                  "per-axis texture option '" + key +
                      "' is not in the F4c slice (use 'wrap')");
    } else {
      return fail(key_expr.span, "lower/texture-option-not-in-f4c",
                  "texture option '" + key +
                      "' is not in the F4c slice (supported: wrap, "
                      "colorspace, alpha)");
    }
    ExprValue key_value;
    if (!expr(key_expr, &key_value)) return false;
    operands.push_back(key_value.value);
    operands.push_back(value.value);
    i += 2;
  }

  const int destination = add_temp(result_type);
  operands[0] = destination;
  emit_op(name, expression.span, std::move(operands));
  out->value = destination;
  out->type = result_type;
  return true;
}

bool Lowerer::texture_info_builtin(const Expr& expression, ExprValue* out) {
  const std::size_t count = expression.args.size();
  if (count != 3 && count != 5) {
    return fail(expression.span, "sema/arity-mismatch",
                "'gettextureinfo' expects (filename, dataname, data) or "
                "(filename, s, t, dataname, data), got " +
                    std::to_string(count) + " argument(s)");
  }
  const bool with_coords = count == 5;
  const std::size_t dataname_index = with_coords ? 3u : 1u;
  const std::size_t data_index = with_coords ? 4u : 2u;

  const Expr& filename_expr = expression.args[0];
  if (filename_expr.kind != Expr::Kind::kString) {
    return fail(filename_expr.span,
                "lower/gettextureinfo-name-not-constant",
                "the gettextureinfo image name must be a compile-time string "
                "constant");
  }
  if (filename_expr.text.empty()) {
    return fail(filename_expr.span,
                "lower/gettextureinfo-name-not-constant",
                "the gettextureinfo image name is empty");
  }

  const Expr& dataname_expr = expression.args[dataname_index];
  if (dataname_expr.kind != Expr::Kind::kString) {
    return fail(dataname_expr.span,
                "lower/gettextureinfo-dataname-not-constant",
                "the gettextureinfo dataname must be a compile-time string "
                "constant");
  }
  const std::string& dataname = dataname_expr.text;

  ExprValue s;
  ExprValue t;
  if (with_coords) {
    for (std::size_t i = 1; i <= 2; ++i) {
      ExprValue& coordinate = i == 1 ? s : t;
      if (!expr(expression.args[i], &coordinate)) return false;
      if (!is_scalar_numeric_type(coordinate.type) ||
          coordinate.type.array_len != 0) {
        return fail(expression.args[i].span, "sema/type-mismatch",
                    "the gettextureinfo s/t coordinates must be floats, "
                    "got '" +
                        type_spec_name(coordinate.type) + "'");
      }
    }
  }

  const Expr& data_expr = expression.args[data_index];
  if (data_expr.kind != Expr::Kind::kIdentifier) {
    return fail(data_expr.span, "lower/gettextureinfo-target-not-in-f4c",
                "the gettextureinfo data argument must be a simple writable "
                "local or output parameter");
  }
  int target = -1;
  TypeSpec target_type;
  if (!lvalue(data_expr, &target, &target_type)) return false;
  const ir::Value& data = out_->values[static_cast<std::size_t>(target)];
  if (data.is_constant || data.is_input_param || data.is_global) {
    return fail(data_expr.span, "lower/gettextureinfo-target-not-in-f4c",
                "gettextureinfo needs a writable local or output parameter, "
                "not a constant, input parameter, or global");
  }

  const auto scalar_int = [](const TypeSpec& type) {
    return type.base == BaseType::kInt && type.array_len == 0;
  };
  const auto int_array = [](const TypeSpec& type, int first, int second) {
    return type.base == BaseType::kInt &&
           (type.array_len == first || type.array_len == second);
  };

  if (dataname == "resolution") {
    if (!int_array(target_type, 2, 3)) {
      return fail(data_expr.span, "lower/gettextureinfo-target-not-in-f4c",
                  "'resolution' requires an int[2] or int[3] output, got '" +
                      type_spec_name(target_type) + "'");
    }
  } else if (dataname == "channels" || dataname == "exists" ||
             dataname == "subimages" || dataname == "miplevels") {
    if (!scalar_int(target_type)) {
      return fail(data_expr.span, "lower/gettextureinfo-target-not-in-f4c",
                  "'" + dataname + "' requires a scalar int output, got '" +
                      type_spec_name(target_type) + "'");
    }
  } else if (dataname == "datawindow" || dataname == "displaywindow") {
    if (!int_array(target_type, 4, 6)) {
      return fail(data_expr.span, "lower/gettextureinfo-target-not-in-f4c",
                  "'" + dataname +
                      "' requires an int[4] or int[6] output, got '" +
                      type_spec_name(target_type) + "'");
    }
  } else {
    return fail(dataname_expr.span,
                "lower/gettextureinfo-dataname-not-in-f4c",
                "dataname '" + dataname +
                    "' is not in the F4c slice (supported: resolution, "
                    "channels, exists, subimages, miplevels, datawindow, "
                    "displaywindow)");
  }

  ExprValue filename;
  if (!expr(filename_expr, &filename)) return false;
  ExprValue dataname_value;
  if (!expr(dataname_expr, &dataname_value)) return false;

  TypeSpec int_type;
  int_type.base = BaseType::kInt;
  const int destination = add_temp(int_type);
  std::vector<int> operands;
  operands.push_back(destination);
  operands.push_back(filename.value);
  if (with_coords) {
    operands.push_back(s.value);
    operands.push_back(t.value);
  }
  operands.push_back(dataname_value.value);
  operands.push_back(target);
  emit_op("gettextureinfo", expression.span, std::move(operands));
  out->value = destination;
  out->type = int_type;
  return true;
}

bool Lowerer::noise_builtin(const std::string& name, const Expr& expression,
                            const TypeSpec* expected, ExprValue* out) {
  // Simplex and the generic (non-constant kind) forms stay outside the slice.
  // The emitter refuses them too; refusing here keeps the source path honest
  // before any IR is built.
  if (name == "simplexnoise" || name == "usimplexnoise") {
    return fail(expression.span, "lower/noise-not-in-f4b",
                "'" + name + "' (simplex noise) is not in the F4b slice");
  }
  if (name == "genericnoise" || name == "genericpnoise") {
    return fail(expression.span, "lower/noise-not-in-f4b",
                "'" + name +
                    "' needs a non-constant noise kind, which is not in the "
                    "F4b slice");
  }

  const bool periodic = name == "pnoise" || name == "psnoise" ||
                        name == "pcellnoise" || name == "phashnoise";

  // F4b: a leading string selects the noise kind (`noise("cell", P)`,
  // `pnoise("perlin", x, y, px, py)`). Only `noise`/`pnoise` take a name;
  // `snoise("cell", ...)` and friends are refused by name. The string stays a
  // compile-time operand so the IR/emitter contract is the same one the
  // `.oso` path already uses.
  bool has_kind = false;
  ExprValue kind_value;
  std::size_t first_coord = 0;
  if (!expression.args.empty() &&
      expression.args[0].kind == Expr::Kind::kString) {
    if (name != "noise" && name != "pnoise") {
      return fail(expression.args[0].span,
                  "lower/string-noise-name-not-allowed",
                  "'" + name +
                      "' does not take a noise-type name; only 'noise' and "
                      "'pnoise' select a kind by string");
    }
    const std::string& kind = expression.args[0].text;
    if (kind == "gabor") return gabor_noise(name, expression, expected, out);
    if (kind == "simplex" || kind == "usimplex" || kind == "simplexnoise" ||
        kind == "usimplexnoise") {
      return fail(expression.args[0].span, "lower/noise-not-in-f4b",
                  "\"" + kind + "\" (simplex noise) is not in the F4b slice");
    }
    // Accepted aliases, matching OSL's `Hashes` table (note that OSL's
    // "perlin" is the SNoise implementation, as in the reference runtime).
    const bool known =
        kind == "perlin" || kind == "uperlin" || kind == "noise" ||
        kind == "pnoise" || kind == "snoise" || kind == "psnoise" ||
        kind == "cell" || kind == "cellnoise" || kind == "hash" ||
        kind == "hashnoise";
    if (!known) {
      return fail(expression.args[0].span, "lower/unknown-noise-type",
                  "unknown noise type \"" + kind + "\"");
    }
    if (!expr(expression.args[0], &kind_value)) return false;
    has_kind = true;
    first_coord = 1;
  }

  std::vector<ExprValue> args;
  args.reserve(expression.args.size() - first_coord);
  for (std::size_t i = first_coord; i < expression.args.size(); ++i) {
    const Expr& argument = expression.args[i];
    ExprValue value;
    if (!expr(argument, &value)) return false;
    if (value.type.base == BaseType::kString) {
      return fail(argument.span, "lower/generic-noise-not-in-f4b",
                  "a non-constant noise type is not in the F4b slice");
    }
    if (!is_scalar_numeric_type(value.type) && !is_triple_type(value.type)) {
      return fail(argument.span, "sema/type-mismatch",
                  "'" + name + "' coordinate has unsupported type '" +
                      type_spec_name(value.type) + "'");
    }
    args.push_back(value);
  }

  const auto scalar = [](const ExprValue& value) {
    return is_scalar_numeric_type(value.type);
  };
  const auto triple = [](const ExprValue& value) {
    return is_triple_type(value.type);
  };

  if (args.empty()) {
    return fail(expression.span, "sema/arity-mismatch",
                "'" + name + "' needs a coordinate");
  }

  // The coordinate shape is OSL's: 1D/2D scalar (x[, y]) or 3D/4D point
  // (P[, t]) for the non-periodic forms; the periodic forms add a matching
  // period after each coordinate group.
  const bool point = triple(args[0]);
  const std::size_t count = args.size();
  if (!periodic) {
    const bool ok = point ? (count == 1 || (count == 2 && scalar(args[1])))
                          : (count == 1 || (count == 2 && scalar(args[1])));
    if (!ok) {
      return fail(expression.span, "sema/arity-mismatch",
                  "'" + name +
                      "' expects (x), (x, y), (P), or (P, t) in the F4b slice");
    }
  } else if (point) {
    const bool ok = (count == 2 && triple(args[1])) ||
                    (count == 4 && scalar(args[1]) && triple(args[2]) &&
                     scalar(args[3]));
    if (!ok) {
      return fail(expression.span, "sema/arity-mismatch",
                  "'" + name +
                      "' expects (P, Pperiod) or (P, t, Pperiod, tperiod) in "
                      "the F4b slice");
    }
  } else {
    const bool ok = (count == 2 && scalar(args[1])) ||
                    (count == 4 && scalar(args[1]) && scalar(args[2]) &&
                     scalar(args[3]));
    if (!ok) {
      return fail(expression.span, "sema/arity-mismatch",
                  "'" + name +
                      "' expects (x, xperiod) or (x, y, xperiod, yperiod) in "
                      "the F4b slice");
    }
  }

  // Context selects the overload: a triple destination asks for the
  // color/vector result, otherwise float (oslc's float-first ranking).
  TypeSpec result_type;
  if (expected != nullptr && is_triple_type(*expected)) {
    result_type = *expected;
  } else {
    result_type.base = BaseType::kFloat;
  }

  const int destination = add_temp(result_type);
  std::vector<int> operands;
  operands.push_back(destination);
  if (has_kind) operands.push_back(kind_value.value);
  for (const ExprValue& argument : args) operands.push_back(argument.value);
  emit_op(name, expression.span, std::move(operands));
  out->value = destination;
  out->type = result_type;
  return true;
}

// F4b: `noise("gabor", coords..., "option", value, ...)`. The emitter owns the
// gabor runtime and folds the options; this helper validates the coordinate
// shapes and the option grammar at the source span, then emits the same
// string/key/value operand layout the `.oso` path already uses.
bool Lowerer::gabor_noise(const std::string& name, const Expr& expression,
                          const TypeSpec* expected, ExprValue* out) {
  const bool periodic = name == "pnoise";

  // Coordinates run from just after the "gabor" name to the first string
  // operand, which starts the key/value option list.
  std::size_t option_start = expression.args.size();
  for (std::size_t i = 1; i < expression.args.size(); ++i) {
    if (expression.args[i].kind == Expr::Kind::kString) {
      option_start = i;
      break;
    }
  }

  std::vector<ExprValue> coords;
  for (std::size_t i = 1; i < option_start; ++i) {
    const Expr& argument = expression.args[i];
    ExprValue value;
    if (!expr(argument, &value)) return false;
    if (!is_scalar_numeric_type(value.type) && !is_triple_type(value.type)) {
      return fail(argument.span, "sema/type-mismatch",
                  "gabor coordinate has unsupported type '" +
                      type_spec_name(value.type) + "'");
    }
    coords.push_back(value);
  }

  const auto scalar = [](const ExprValue& value) {
    return is_scalar_numeric_type(value.type);
  };
  const auto triple = [](const ExprValue& value) {
    return is_triple_type(value.type);
  };
  const std::size_t count = coords.size();
  if (!periodic) {
    const bool ok =
        (count == 1 && (scalar(coords[0]) || triple(coords[0]))) ||
        (count == 2 &&
         ((triple(coords[0]) && scalar(coords[1])) ||
          (scalar(coords[0]) && scalar(coords[1]))));
    if (!ok) {
      return fail(expression.span, "sema/arity-mismatch",
                  "gabor noise expects (x), (x, y), (P), or (P, t) before "
                  "its options");
    }
  } else {
    const bool ok =
        (count == 2 &&
         ((scalar(coords[0]) && scalar(coords[1])) ||
          (triple(coords[0]) && triple(coords[1])))) ||
        (count == 4 &&
         ((scalar(coords[0]) && scalar(coords[1]) && scalar(coords[2]) &&
           scalar(coords[3])) ||
          (triple(coords[0]) && scalar(coords[1]) && triple(coords[2]) &&
           scalar(coords[3]))));
    if (!ok) {
      return fail(expression.span, "sema/arity-mismatch",
                  "periodic gabor noise expects (x, xperiod), "
                  "(x, y, xperiod, yperiod), (P, Pperiod), or "
                  "(P, t, Pperiod, tperiod) before its options");
    }
  }

  // The remaining arguments are ("option", value) pairs. The names must be
  // compile-time strings, exactly like the emitter requires.
  if ((expression.args.size() - option_start) % 2 != 0) {
    return fail(expression.span, "sema/arity-mismatch",
                "gabor noise options must be key/value pairs");
  }

  TypeSpec result_type;
  if (expected != nullptr && is_triple_type(*expected)) {
    result_type = *expected;
  } else {
    result_type.base = BaseType::kFloat;
  }
  const int destination = add_temp(result_type);

  std::vector<int> operands;
  operands.push_back(destination);
  // The kind string is the first operand after the destination.
  ExprValue kind_value;
  if (!expr(expression.args[0], &kind_value)) return false;
  operands.push_back(kind_value.value);
  for (const ExprValue& coordinate : coords)
    operands.push_back(coordinate.value);

  for (std::size_t i = option_start; i < expression.args.size(); i += 2) {
    const Expr& key = expression.args[i];
    if (key.kind != Expr::Kind::kString) {
      return fail(key.span, "lower/gabor-option",
                  "gabor noise option names must be compile-time string "
                  "constants");
    }
    const std::string& option = key.text;
    ExprValue key_value;
    if (!expr(key, &key_value)) return false;

    ExprValue value;
    if (option == "anisotropic" || option == "do_filter") {
      if (!expr(expression.args[i + 1], &value)) return false;
      if (value.type.base != BaseType::kInt) {
        return fail(expression.args[i + 1].span, "sema/type-mismatch",
                    "gabor option \"" + option + "\" expects an int");
      }
    } else if (option == "direction") {
      if (!expr(expression.args[i + 1], &value)) return false;
      if (!is_triple_type(value.type)) {
        return fail(expression.args[i + 1].span, "sema/type-mismatch",
                    "gabor option \"direction\" expects a vector");
      }
    } else if (option == "bandwidth" || option == "impulses") {
      if (!expr(expression.args[i + 1], &value)) return false;
      if (!is_scalar_numeric_type(value.type)) {
        return fail(expression.args[i + 1].span, "sema/type-mismatch",
                    "gabor option \"" + option + "\" expects a float");
      }
    } else {
      return fail(key.span, "lower/gabor-option-not-in-f4b",
                  "gabor noise option \"" + option +
                      "\" is not in the F4b slice");
    }
    operands.push_back(key_value.value);
    operands.push_back(value.value);
  }

  emit_op(name, expression.span, std::move(operands));
  out->value = destination;
  out->type = result_type;
  return true;
}

bool Lowerer::member(const Expr& expression, ExprValue* out) {
  ExprValue base;
  if (!expr(expression.operands[0], &base)) return false;
  // F3c structs: a field access on a struct instance. A leaf field is the
  // flattened value oslc stores (`tint.rgb`), read directly; a nested struct
  // field (`o.inner`) registers the sub-instance and stays a dotted
  // reference for further member access or whole-struct copy.
  if (!base.dotted.empty()) {
    const StructVar* instance = find_struct_var(base.dotted);
    if (instance == nullptr) {
      return fail(expression.span, "lower/aggregate-not-in-f3c",
                  "struct instance '" + base.dotted +
                      "' is not a live F3c struct");
    }
    const ast::StructDecl* decl = find_struct(instance->type.struct_name);
    if (decl == nullptr) {
      return fail(expression.span, "sema/unknown-type",
                  "struct '" + instance->type.struct_name + "' is not declared");
    }
    for (const ast::StructField& field : decl->fields) {
      if (field.name != expression.text) continue;
      TypeSpec field_type;
      if (!to_type_spec(field.type, &field_type)) {
        return fail(field.span, "sema/unsupported-type",
                    "field '" + field.name + "' of struct '" + decl->name +
                        "' has an unsupported type");
      }
      if (field.type.kind == ast::TypeKind::kStruct) {
        const std::string child = base.dotted + "." + field.name;
        if (!derive_struct_var(base.dotted, field.name)) {
          return fail(field.span, "lower/struct-field-not-in-f3c",
                      "field '" + child + "' has type '" +
                          type_spec_name(field_type) +
                          "', which the F3c struct slice does not store");
        }
        out->value = -1;
        out->type = field_type;
        out->dotted = child;
        return true;
      }
      const std::string full = base.dotted + "." + field.name;
      auto found = dotted_values_.find(full);
      if (found == dotted_values_.end()) {
        return fail(expression.span, "lower/aggregate-not-in-f3c",
                    "struct field '" + full + "' is not a live F3c value");
      }
      out->value = found->second;
      out->type = out_->values[static_cast<std::size_t>(found->second)].type;
      return true;
    }
    return fail(expression.span, "sema/no-member",
                "struct '" + decl->name + "' has no field '" +
                    expression.text + "'");
  }
  if (!is_triple_type(base.type)) {
    return fail(expression.span, "lower/member-not-in-f2",
                "member access needs a color/point/vector/normal, got '" +
                    type_spec_name(base.type) + "'");
  }
  const std::string& member = expression.text;
  const auto component = [&](char c) -> int {
    if (c == 'x' || c == 'r') return 0;
    if (c == 'y' || c == 'g') return 1;
    if (c == 'z' || c == 'b') return 2;
    return -1;
  };
  if (member.size() == 1) {
    const int index = component(member[0]);
    if (index < 0) {
      return fail(expression.span, "lower/member-not-in-f2",
                  "component '." + member + "' is not in x/y/z or r/g/b");
    }
    TypeSpec type;
    type.base = BaseType::kFloat;
    const int destination = add_temp(type);
    emit_op("compref", expression.span,
            {destination, base.value, add_int_constant(index, expression.span)});
    out->value = destination;
    out->type = type;
    return true;
  }
  if (member == "xyz" || member == "rgb") {
    *out = base;
    return true;
  }
  return fail(expression.span, "lower/member-not-in-f2",
              "swizzle '." + member + "' is not in the F2 subset");
}

int Lowerer::add_int_constant(int value, const SourceSpan& span) {
  (void)span;
  TypeSpec type;
  type.base = BaseType::kInt;
  DefaultValue literal;
  literal.kind = DefaultValue::Kind::kInt;
  literal.text = std::to_string(value);
  return add_constant(type, std::move(literal));
}

bool Lowerer::to_int(const ExprValue& input, const SourceSpan& span,
                     ExprValue* out) {
  if (input.type.base == BaseType::kInt) {
    *out = input;
    return true;
  }
  TypeSpec type;
  type.base = BaseType::kInt;
  const int destination = add_temp(type);
  emit_op("assign", span, {destination, input.value});
  out->value = destination;
  out->type = type;
  return true;
}

bool Lowerer::to_float(const ExprValue& input, const SourceSpan& span,
                       ExprValue* out) {
  if (input.type.base == BaseType::kFloat) {
    *out = input;
    return true;
  }
  TypeSpec type;
  type.base = BaseType::kFloat;
  const int destination = add_temp(type);
  emit_op("assign", span, {destination, input.value});
  out->value = destination;
  out->type = type;
  return true;
}

int Lowerer::count_ops(const std::vector<ir::Stmt>& body) const {
  int count = 0;
  for (const ir::Stmt& statement : body) {
    // The terminating `end` statement counts, matching the .oso path whose
    // `source_ops` is the bytecode instruction count (the end op included).
    if (statement.kind == ir::Stmt::Kind::kOp ||
        statement.kind == ir::Stmt::Kind::kEnd)
      ++count;
    count += count_ops(statement.then_body);
    count += count_ops(statement.else_body);
    count += count_ops(statement.init);
    count += count_ops(statement.cond_body);
    count += count_ops(statement.body);
    count += count_ops(statement.iter);
    count += count_ops(statement.inline_body);
  }
  return count;
}

bool Lowerer::run() {
  for (const ast::FunctionDecl& function : module_.functions) {
    if (function.is_shader) {
      shader_ = &function;
      break;
    }
  }
  // F3b: every non-shader declaration is a potential inline target.
  for (const ast::FunctionDecl& function : module_.functions) {
    if (!function.is_shader) functions_.push_back(&function);
  }
  if (!shader_) {
    SourceSpan span;
    if (!module_.functions.empty()) span = module_.functions.front().span;
    return fail(span, "lower/no-shader",
                "source declares no shader/surface entry point");
  }
  if (shader_->shader_type == "displacement" ||
      shader_->shader_type == "volume") {
    return fail(shader_->span, "lower/role-not-in-f5",
                "'" + shader_->shader_type +
                    "' shaders are not in the F5 lowering subset");
  }
  if (options_.role == ShaderRole::kDisplacement) {
    return fail(shader_->span, "lower/role-not-in-f5",
                "the displacement role is not in the F5 lowering subset");
  }
  if (!shader_->has_body) {
    return fail(shader_->span, "lower/no-shader-body",
                "shader '" + shader_->name + "' has no body");
  }

  out_->spec = "OpenShadingLanguage";
  out_->version_major = 1;
  out_->version_minor = 0;
  out_->shader_type = shader_->shader_type.empty() ? "shader"
                                                   : shader_->shader_type;
  out_->shader_name = shader_->name;
  out_->main_function = 0;

  // F3c structs: register every declared struct by name. The parser accepts
  // declarations in any order, but `flatten_struct` resolves field types
  // through this map, so a struct field naming an undeclared struct is a
  // named refusal rather than a crash.
  for (const ast::StructDecl& declaration : module_.structs) {
    structs_[declaration.name] = &declaration;
  }

  push_scope();
  targets_.push_back(&body_);
  for (const ast::Param& param : shader_->params) {
    TypeSpec type;
    if (!to_type_spec(param.type, &type) || type.base == BaseType::kVoid) {
      pop_scope();
      return fail(param.span, "sema/unsupported-type",
                  "parameter '" + param.name + "' has an unsupported type");
    }
    // F3c structs: input struct parameters lower to a container value plus
    // nested containers and dotted field params, mirroring oslc's encoding.
    // The container is not a whole value — the body reads the fields.
    if (type.base == BaseType::kStruct) {
      if (param.is_output) {
        pop_scope();
        return fail(param.span, "lower/output-struct-not-in-f3c",
                    "output parameter '" + param.name +
                        "' is a struct; output aggregates are not in the "
                        "F3c pattern/surface contract");
      }
      if (type.array_len != 0) {
        pop_scope();
        return fail(param.span, "lower/struct-array-not-in-f3c",
                    "parameter '" + param.name +
                        "' is a struct array; struct arrays are not in the "
                        "F3c subset");
      }
      if (!lower_struct_param(param, type)) {
        pop_scope();
        return false;
      }
      continue;
    }
    if (type.closure) {
      // F5: a closure parameter is `closure color` and one 400-byte packet.
      // OSL's only closure parameter type is `closure color`; an array is
      // outside the packet ABI. A literal zero default is the empty packet;
      // any other default expression needs a code section the emitter does
      // not apply, so it is a named refusal rather than a silent zero.
      if (type.base != BaseType::kColor || type.array_len != 0) {
        pop_scope();
        return fail(param.span, "sema/unsupported-type",
                    "parameter '" + param.name +
                        "' must be `closure color`; the Stage B packet has "
                        "no other closure type or closure array");
      }
      if (param.has_default && !zero_literal(param.default_value)) {
        pop_scope();
        return fail(param.default_value.span,
                    "lower/closure-default-not-in-f5",
                    "parameter '" + param.name +
                        "' has a closure default expression; only the literal "
                        "zero empty closure is in the F5 slice");
      }
      const SymbolKind kind = param.is_output ? SymbolKind::kOutputParam
                                             : SymbolKind::kParam;
      const int index = add_value(param.name, type, kind);
      bind(param.name, index);
      if (param.is_output) {
        out_->outputs.push_back(index);
      } else {
        out_->params.push_back(index);
      }
      continue;
    }
    if (type.array_len == -1) {
      pop_scope();
      return fail(param.span, "lower/unsized-array",
                  "parameter '" + param.name +
                      "' has an unsized array type; a fixed size is required");
    }
    TypeSpec element = type;
    element.array_len = 0;
    const bool array = type.array_len > 0;
    // F4c: a scalar string input parameter is a plan-time filename key, not a
    // constant-block lane. Output and array string parameters stay refused.
    const bool string_scalar =
        !array && !param.is_output && type.base == BaseType::kString;
    if (!is_scalar_numeric_type(array ? element : type) &&
        !is_triple_type(array ? element : type) && !string_scalar) {
      pop_scope();
      return fail(param.span, "sema/unsupported-type",
                  "parameter '" + param.name + "' has type '" +
                      type_spec_name(type) + "', which F3c does not lower");
    }
    if (array && param.is_output) {
      pop_scope();
      return fail(param.span, "lower/output-array-not-in-f3c",
                  "output parameter '" + param.name +
                      "' is an array; output arrays are not in the F3c "
                      "pattern/surface contract");
    }
    std::vector<DefaultValue> defaults;
    bool global_default = false;
    if (param.has_default) {
      // A bare identifier default is a global default (`vector Vector = P`).
      // `true`/`false` stay literal int defaults.
      const bool bare_identifier =
          param.default_value.kind == Expr::Kind::kIdentifier &&
          param.default_value.text != "true" &&
          param.default_value.text != "false";
      if (bare_identifier) global_default = true;
    }
    if (global_default) {
      if (array) {
        pop_scope();
        return fail(param.span, "lower/array-default-not-in-f3c",
                    "array parameter '" + param.name +
                        "' cannot default to a bare global; use an "
                        "initializer list");
      }
      // oslc writes the zero default and defers the init to a `code <param>`
      // section; the init is emitted after every parameter exists.
      const int components = is_triple_type(type) ? 3 : 1;
      for (int c = 0; c < components; ++c) {
        DefaultValue zero;
        zero.kind = type.base == BaseType::kInt ? DefaultValue::Kind::kInt
                                                : DefaultValue::Kind::kFloat;
        zero.text = "0";
        defaults.push_back(zero);
      }
    } else if (array) {
      if (param.has_default &&
          !array_default_values(param.default_value, type, &defaults)) {
        pop_scope();
        return false;
      }
    } else if (param.has_default &&
               !default_values(param.default_value, type, &defaults)) {
      pop_scope();
      return false;
    }
    const SymbolKind kind = param.is_output ? SymbolKind::kOutputParam
                                           : SymbolKind::kParam;
    const int index = add_value(param.name, type, kind, std::move(defaults));
    bind(param.name, index);
    if (global_default) {
      ParamInit init;
      init.param_index = index;
      init.global_name = param.default_value.text;
      init.span = param.default_value.span;
      init.type = type;
      param_inits_.push_back(init);
    }
    if (param.is_output) {
      out_->outputs.push_back(index);
    } else {
      out_->params.push_back(index);
    }
  }

  // Now that every parameter exists, resolve each global default and record
  // its init section exactly as oslc's `code <param>` does.
  for (const ParamInit& pending : param_inits_) {
    TypeSpec global_type;
    const int global_index = resolve_identifier(
        pending.global_name, pending.span, &global_type);
    if (global_index < 0) {
      pop_scope();
      return false;
    }
    if (!assignment_compatible(global_type, pending.type)) {
      pop_scope();
      return fail(pending.span, "sema/type-mismatch",
                  "parameter '" + out_->values[static_cast<size_t>(
                                                       pending.param_index)]
                                       .name +
                      "' default global '" + pending.global_name +
                      "' has type '" + type_spec_name(global_type) + "'");
    }
    ir::Function init;
    init.name = out_->values[static_cast<size_t>(pending.param_index)].name;
    std::vector<ir::Stmt> body;
    targets_.push_back(&body);
    emit_op("assign", pending.span, {pending.param_index, global_index});
    targets_.pop_back();
    init.body = std::move(body);
    param_init_functions_.push_back(std::move(init));
  }

  const bool lowered = lower_block(shader_->body);
  pop_scope();
  if (!lowered) return false;

  // F5: closure count and role inference. The count covers every closure
  // symbol (parameters, `Ci`, locals, temporaries) exactly once; the role
  // follows the interface contract in design/29 §5.1: a closure value selects
  // the Stage B closure packet, a closed Stage A slot set selects the surface
  // program, and any other value output set selects the generic pattern role.
  out_->closure_count = 0;
  bool closure_output = false;
  for (const ir::Value& value : out_->values) {
    if (ir::has_closure_type(value.type)) ++out_->closure_count;
  }
  for (int index : out_->outputs) {
    if (out_->values[static_cast<std::size_t>(index)].type.closure)
      closure_output = true;
  }
  if (uses_ci_ && !out_->outputs.empty()) {
    return fail(shader_->span, "lower/closure-output-ambiguous",
                "shader writes the global `Ci` and also declares output "
                "parameter(s); the closure result must have exactly one "
                "spelling");
  }
  ShaderRole inferred = ShaderRole::kPattern;
  if (out_->closure_count > 0) {
    inferred = ShaderRole::kClosure;
  } else if (!out_->outputs.empty()) {
    bool stage_a_slots = true;
    for (int index : out_->outputs) {
      const ir::Value& value =
          out_->values[static_cast<std::size_t>(index)];
      if (!is_stage_a_slot_name(value.name)) {
        stage_a_slots = false;
        break;
      }
    }
    if (stage_a_slots) inferred = ShaderRole::kSurface;
  }
  // A closure output with no closure symbol cannot happen (the output itself
  // is a closure value), but keep the check explicit for the diagnostic.
  if (closure_output && inferred != ShaderRole::kClosure) {
    return fail(shader_->span, "lower/role-mismatch",
                "closure output implies the closure role, but inference "
                "selected '" +
                    std::string(shader_role_name(inferred)) + "'");
  }
  if (options_.role != ShaderRole::kAuto && options_.role != inferred) {
    return fail(shader_->span, "lower/role-mismatch",
                "authored role '" +
                    std::string(shader_role_name(options_.role)) +
                    "' disagrees with the interface, which infers '" +
                    std::string(shader_role_name(inferred)) + "'");
  }
  if (inferred_role_) *inferred_role_ = inferred;

  // The emitter emits the typed entry's `return result;` from a terminating
  // `end` statement (the .oso path gets one from the bytecode's end op, ir.cpp
  // "end" → kEnd). A source-lowered body must carry the same terminator or the
  // emitted entry falls off the end and returns an unclaimed OslSurface.
  ir::Stmt end_stmt;
  end_stmt.kind = ir::Stmt::Kind::kEnd;
  body_.push_back(std::move(end_stmt));

  // An empty output list is useful as a diagnostic but the emitter's pattern
  // role rejects it; surface/closure roles have their own output checks.
  targets_.clear();
  ir::Function main_function;
  main_function.name = "___main___";
  main_function.body = std::move(body_);
  // oslc writes parameter-default sections before ___main___ and numbers jump
  // targets globally, so keep the same order and index.
  out_->functions = std::move(param_init_functions_);
  out_->functions.push_back(std::move(main_function));
  out_->main_function = static_cast<int>(out_->functions.size()) - 1;
  int ops = 0;
  for (const ir::Function& function : out_->functions)
    ops += count_ops(function.body);
  out_->source_ops = ops;
  return true;
}

}  // namespace

bool lower_shader(const ast::Module& module, const CompileOptions& options,
                  const SourceManager& sources, DiagnosticSink* diagnostics,
                  ir::Module* out, ShaderRole* inferred_role) {
  if (!out) return false;
  *out = ir::Module();
  Lowerer lowerer(module, options, sources, diagnostics, out, inferred_role);
  return lowerer.run();
}

}  // namespace tetopath::osl::frontend
