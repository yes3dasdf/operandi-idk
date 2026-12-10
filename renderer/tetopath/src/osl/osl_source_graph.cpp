// tetopath — OSL source to native graph seed (docs/design/67).
//
// This is intentionally a lowering, not a second OSL evaluator: the F1 front
// end owns parsing and types, and the F8a plan owns scalar evaluation. The
// builder only recognizes the expression shapes that already have a node
// family and refuses everything else with a source location.
#include "tetopath/osl_source_graph.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "osl/frontend/frontend.h"

namespace tetopath {
namespace {

namespace ast = osl::frontend::ast;
using osl::frontend::DiagnosticSink;
using osl::frontend::SourceManager;
using osl::frontend::SourceSpan;

bool numeric_type(const ast::Type& type) {
  return type.array_len == 0 &&
         (type.kind == ast::TypeKind::kFloat ||
          type.kind == ast::TypeKind::kInt);
}

std::string located(const SourceManager& sources, const SourceSpan& span,
                    const std::string& message) {
  return sources.format_location(span.begin) + ": " + message;
}

// Numeric literals only. Defaults such as `P` or `color(1)` stay outside the
// slice because turning a global or a constructor into a constant would be a
// silent semantic guess.
bool read_number(const ast::Expr& expression, double* out) {
  switch (expression.kind) {
    case ast::Expr::Kind::kInt:
    case ast::Expr::Kind::kFloat: {
      char* end = nullptr;
      const double value = std::strtod(expression.text.c_str(), &end);
      if (!end || *end != '\0') return false;
      *out = value;
      return true;
    }
    case ast::Expr::Kind::kUnary: {
      if (expression.postfix || expression.operands.size() != 1) return false;
      if (expression.text != "-" && expression.text != "+") return false;
      double value = 0.0;
      if (!read_number(expression.operands[0], &value)) return false;
      *out = expression.text == "-" ? -value : value;
      return true;
    }
    case ast::Expr::Kind::kCast: {
      if (!numeric_type(expression.type) || expression.operands.size() != 1)
        return false;
      return read_number(expression.operands[0], out);
    }
    default:
      return false;
  }
}

uint64_t next_free_id(const Scene& scene) {
  uint64_t id = 1;
  for (const Item& item : scene.items) {
    if (item.id >= id) id = item.id + 1;
  }
  return id;
}

class Builder {
 public:
  Builder(Scene* scene, const SourceManager* sources,
          const ast::FunctionDecl* shader)
      : scene_(scene),
        sources_(*sources),
        shader_(*shader),
        next_id_(next_free_id(*scene)),
        temp_(0) {}

  bool build(std::string* err) {
    if (!create_parameter_nodes()) {
      *err = error_;
      return false;
    }
    for (const ast::Stmt& statement : shader_.body) {
      if (!visit_statement(statement)) {
        *err = error_;
        return false;
      }
    }
    if (!create_unassigned_outputs()) {
      *err = error_;
      return false;
    }
    scene_->rebuild_index();
    return true;
  }

 private:
  struct ValueRef {
    bool literal = false;
    bool created = false;  // node was made for this expression, not referenced
    double number = 0.0;
    uint64_t node = 0;
  };

  bool fail(const ast::Expr& expression, const std::string& message) {
    error_ = located(sources_, expression.span, message);
    return false;
  }

  bool fail(const SourceSpan& span, const std::string& message) {
    error_ = located(sources_, span, message);
    return false;
  }

  uint64_t add_node(const std::string& type, const std::string& name) {
    Item& item = scene_->add(next_id_++, type, name);
    return item.id;
  }

  // Scene::get uses the by_id index, which is only valid after rebuild_index.
  // The builder adds items as it goes, so it scans the vector directly.
  Item* find_node(uint64_t id) {
    for (Item& item : scene_->items) {
      if (item.id == id) return &item;
    }
    return nullptr;
  }

  std::string temp_name(const std::string& op) {
    return shader_.name + ".tmp" + std::to_string(++temp_) + "." + op;
  }

  bool set_input(uint64_t node, const std::string& channel,
                 const ValueRef& value) {
    if (value.literal) {
      Item* item = find_node(node);
      if (!item) return false;
      Channel& c = item->channel(channel);
      c.type = Channel::kFloat;
      c.f = value.number;
      return true;
    }
    scene_->links.push_back(Link{{value.node, "output"}, {node, channel}});
    return true;
  }

  bool create_parameter_nodes() {
    for (const ast::Param& parameter : shader_.params) {
      if (parameter.is_output) {
        if (!numeric_type(parameter.type)) {
          return fail(parameter.span,
                      "output parameter '" + parameter.name + "' is " +
                          ast::type_name(parameter.type) +
                          "; this slice only lowers numeric scalar outputs");
        }
        output_names_.insert(parameter.name);
        continue;
      }
      if (!numeric_type(parameter.type)) {
        return fail(parameter.span,
                    "input parameter '" + parameter.name + "' is " +
                        ast::type_name(parameter.type) +
                        "; this slice only lowers numeric scalar inputs");
      }
      double value = 0.0;
      if (!parameter.has_default) {
        return fail(parameter.span,
                    "input parameter '" + parameter.name +
                        "' has no default; this slice only lowers parameters "
                        "with an explicit numeric default");
      }
      if (!read_number(parameter.default_value, &value)) {
        return fail(parameter.default_value,
                    "default for parameter '" + parameter.name +
                        "' must be a numeric literal in this slice");
      }
      if (values_.find(parameter.name) != values_.end()) {
        return fail(parameter.span,
                    "duplicate parameter '" + parameter.name + "'");
      }
      const uint64_t node = add_node("Value", parameter.name);
      Channel& channel = find_node(node)->channel("value");
      channel.type = Channel::kFloat;
      channel.f = value;
      values_[parameter.name] = node;
    }
    return true;
  }

  bool create_unassigned_outputs() {
    for (const ast::Param& parameter : shader_.params) {
      if (!parameter.is_output) continue;
      if (assigned_.count(parameter.name)) continue;
      double value = 0.0;
      if (!parameter.has_default) {
        return fail(parameter.span,
                    "unassigned output '" + parameter.name +
                        "' has no default; this slice will not invent a value");
      }
      if (!read_number(parameter.default_value, &value)) {
        return fail(parameter.default_value,
                    "default for unassigned output '" + parameter.name +
                        "' must be a numeric literal in this slice");
      }
      const uint64_t node = add_node("Value", parameter.name);
      Channel& channel = find_node(node)->channel("value");
      channel.type = Channel::kFloat;
      channel.f = value;
      assigned_.insert(parameter.name);
    }
    return true;
  }

  bool visit_statement(const ast::Stmt& statement) {
    switch (statement.kind) {
      case ast::Stmt::Kind::kEmpty:
        return true;
      case ast::Stmt::Kind::kBlock:
        for (const ast::Stmt& nested : statement.body) {
          if (!visit_statement(nested)) return false;
        }
        return true;
      case ast::Stmt::Kind::kExpr:
        if (statement.expr.kind == ast::Expr::Kind::kBinary &&
            statement.expr.text == "=") {
          return assign_name(statement.expr);
        }
        if (statement.expr.kind == ast::Expr::Kind::kBinary &&
            (statement.expr.text == "+=" || statement.expr.text == "-=" ||
             statement.expr.text == "*=" || statement.expr.text == "/=" ||
             statement.expr.text == "%=" || statement.expr.text == "&=" ||
             statement.expr.text == "|=" || statement.expr.text == "^=" ||
             statement.expr.text == "<<=" || statement.expr.text == ">>=")) {
          return fail(statement.expr,
                      "compound assignment operator '" + statement.expr.text +
                          "' is outside the scalar node slice");
        }
        return fail(statement.expr,
                    "only assignments are lowered in this slice");
      case ast::Stmt::Kind::kDecl:
        return declare_locals(statement);
      default:
        return fail(statement.span,
                    "control flow is not lowered yet (F8b)");
    }
  }

  bool assign_name(const ast::Expr& assignment) {
    if (assignment.operands.size() != 2) {
      return fail(assignment, "malformed assignment");
    }
    const ast::Expr& target = assignment.operands[0];
    if (target.kind != ast::Expr::Kind::kIdentifier) {
      return fail(target,
                  "assignment target must be an output parameter or local");
    }
    if (output_names_.count(target.text)) {
      return assign_output(assignment);
    }
    if (local_names_.count(target.text)) {
      return assign_local(assignment);
    }
    return fail(target, "'" + target.text +
                            "' is not an output parameter or local (input "
                            "parameters are read-only)");
  }

  bool assign_output(const ast::Expr& assignment) {
    const ast::Expr& target = assignment.operands[0];
    if (assigned_.count(target.text)) {
      return fail(target,
                  "output '" + target.text + "' is assigned more than once");
    }

    ValueRef value;
    if (!lower_expression(assignment.operands[1], &value)) return false;
    if (!bind_value(value, target.text, assignment.operands[1].span))
      return false;
    assigned_.insert(target.text);
    return true;
  }

  bool assign_local(const ast::Expr& assignment) {
    const ast::Expr& target = assignment.operands[0];
    ValueRef value;
    if (!lower_expression(assignment.operands[1], &value)) return false;
    if (!bind_value(value, target.text, assignment.operands[1].span))
      return false;
    values_[target.text] = bound_node_;
    return true;
  }

  // A local/return binding keeps the expression's top node when the expression
  // created one (so `float x = a + b` is an Add named x), and otherwise inserts
  // the Relay family. A Relay is a real pass-through port; renaming a parameter
  // Value or an already-shared node would silently change another consumer.
  bool bind_value(const ValueRef& value, const std::string& name,
                  const SourceSpan& span) {
    bound_node_ = 0;
    if (value.literal) {
      const uint64_t node = add_node("Value", name);
      Channel& channel = find_node(node)->channel("value");
      channel.type = Channel::kFloat;
      channel.f = value.number;
      bound_node_ = node;
      return true;
    }
    if (value.created) {
      Item* node = find_node(value.node);
      if (!node) return fail(span, "internal node lookup failed");
      node->name = name;
      bound_node_ = value.node;
      return true;
    }
    const uint64_t node = add_node("Relay", name);
    if (!set_input(node, "input", value)) {
      return fail(span, "internal input write failed");
    }
    bound_node_ = node;
    return true;
  }

  bool declare_locals(const ast::Stmt& statement) {
    for (const ast::VarDecl& declaration : statement.declarations) {
      if (!numeric_type(declaration.type)) {
        return fail(declaration.span,
                    "local '" + declaration.name + "' is " +
                        ast::type_name(declaration.type) +
                        "; this slice only lowers numeric scalar locals");
      }
      if (!declaration.has_init) {
        return fail(declaration.span,
                    "local '" + declaration.name +
                        "' has no initializer; this slice will not invent an "
                        "undefined value");
      }
      if (values_.count(declaration.name) ||
          output_names_.count(declaration.name)) {
        return fail(declaration.span,
                    "local '" + declaration.name +
                        "' shadows a parameter or an earlier local");
      }
      ValueRef value;
      if (!lower_expression(declaration.init, &value)) return false;
      if (!bind_value(value, declaration.name, declaration.init.span))
        return false;
      values_[declaration.name] = bound_node_;
      local_names_.insert(declaration.name);
    }
    return true;
  }

  bool lower_expression(const ast::Expr& expression, ValueRef* out) {
    switch (expression.kind) {
      case ast::Expr::Kind::kInt:
      case ast::Expr::Kind::kFloat: {
        if (!read_number(expression, &out->number)) {
          return fail(expression, "malformed numeric literal");
        }
        out->literal = true;
        return true;
      }
      case ast::Expr::Kind::kUnary:
        return lower_unary(expression, out);
      case ast::Expr::Kind::kCast:
        if (!numeric_type(expression.type)) {
          return fail(expression,
                      "cast to " + ast::type_name(expression.type) +
                          " is outside the numeric scalar slice");
        }
        if (expression.operands.size() != 1) {
          return fail(expression, "malformed cast");
        }
        return lower_expression(expression.operands[0], out);
      case ast::Expr::Kind::kIdentifier:
        return lower_identifier(expression, out);
      case ast::Expr::Kind::kBinary:
        return lower_binary(expression, out);
      case ast::Expr::Kind::kCall:
        return lower_call(expression, out);
      default:
        return fail(expression,
                    "expression form is outside the scalar node slice");
    }
  }

  bool lower_identifier(const ast::Expr& expression, ValueRef* out) {
    const auto found = values_.find(expression.text);
    if (found == values_.end()) {
      return fail(expression, "unknown identifier '" + expression.text + "'");
    }
    out->node = found->second;
    out->created = false;
    return true;
  }

  bool lower_unary(const ast::Expr& expression, ValueRef* out) {
    if (expression.postfix || expression.operands.size() != 1) {
      return fail(expression, "postfix/increment operators are not lowered");
    }
    if (expression.text == "+") {
      return lower_expression(expression.operands[0], out);
    }
    if (expression.text != "-") {
      return fail(expression, "unary operator '" + expression.text +
                                  "' is outside the scalar node slice");
    }
    if (!lower_expression(expression.operands[0], out)) return false;
    if (out->literal) {
      out->number = -out->number;
      return true;
    }
    const uint64_t node = add_node("Subtract", temp_name("negate"));
    ValueRef zero;
    zero.literal = true;
    zero.number = 0.0;
    if (!set_input(node, "a", zero)) {
      return fail(expression, "internal input write failed");
    }
    if (!set_input(node, "b", *out)) {
      return fail(expression, "internal input write failed");
    }
    out->node = node;
    out->created = true;
    return true;
  }

  bool lower_binary(const ast::Expr& expression, ValueRef* out) {
    if (expression.operands.size() != 2) {
      return fail(expression, "malformed binary expression");
    }
    std::string type;
    if (expression.text == "+") {
      type = "Add";
    } else if (expression.text == "-") {
      type = "Subtract";
    } else if (expression.text == "*") {
      type = "Multiply";
    } else if (expression.text == "/") {
      type = "Divide";
    } else {
      return fail(expression, "operator '" + expression.text +
                                  "' is outside the scalar node slice");
    }

    ValueRef a;
    ValueRef b;
    if (!lower_expression(expression.operands[0], &a)) return false;
    if (!lower_expression(expression.operands[1], &b)) return false;

    const uint64_t node = add_node(type, temp_name(type));
    if (!set_input(node, "a", a) || !set_input(node, "b", b)) {
      return fail(expression, "internal input write failed");
    }
    out->node = node;
    out->created = true;
    return true;
  }

  bool lower_call(const ast::Expr& expression, ValueRef* out) {
    if (expression.operands.empty() ||
        expression.operands[0].kind != ast::Expr::Kind::kIdentifier) {
      return fail(expression, "only named function calls are lowered");
    }
    const std::string& name = expression.operands[0].text;
    if (name == "mix" && expression.args.size() == 3) {
      ValueRef a;
      ValueRef b;
      ValueRef factor;
      if (!lower_expression(expression.args[0], &a)) return false;
      if (!lower_expression(expression.args[1], &b)) return false;
      if (!lower_expression(expression.args[2], &factor)) return false;
      const uint64_t node = add_node("Mix", temp_name("Mix"));
      if (!set_input(node, "a", a) || !set_input(node, "b", b) ||
          !set_input(node, "factor", factor)) {
        return fail(expression, "internal input write failed");
      }
      out->node = node;
      out->created = true;
      return true;
    }
    if ((name == "min" || name == "max") && expression.args.size() == 2) {
      ValueRef a;
      ValueRef b;
      if (!lower_expression(expression.args[0], &a)) return false;
      if (!lower_expression(expression.args[1], &b)) return false;
      const std::string type = name == "min" ? "Minimum" : "Maximum";
      const uint64_t node = add_node(type, temp_name(type));
      if (!set_input(node, "a", a) || !set_input(node, "b", b)) {
        return fail(expression, "internal input write failed");
      }
      out->node = node;
      out->created = true;
      return true;
    }
    return fail(expression,
                "call '" + name + "' is outside the scalar node slice "
                "(supported: mix, min, max)");
  }

  Scene* scene_;
  const SourceManager& sources_;
  const ast::FunctionDecl& shader_;
  uint64_t next_id_;
  uint64_t temp_;
  std::unordered_map<std::string, uint64_t> values_;
  std::unordered_set<std::string> local_names_;
  std::unordered_set<std::string> output_names_;
  std::unordered_set<std::string> assigned_;
  uint64_t bound_node_ = 0;
  std::string error_;
};

bool build_from_result(const osl::frontend::CompileResult& result,
                       Scene* scene, OslSourceGraphInfo* info,
                       std::string* err) {
  const ast::FunctionDecl* shader = nullptr;
  for (const ast::FunctionDecl& function : result.ast.functions) {
    if (!function.is_shader) continue;
    if (shader) {
      *err = result.sources.format_location(function.span.begin) +
             ": more than one shader declaration; this slice builds one graph "
             "per file";
      return false;
    }
    shader = &function;
  }
  if (!shader) {
    *err = "no shader declaration found; the file only contains helper "
           "functions or types";
    return false;
  }
  if (shader->shader_type == "volume" ||
      shader->shader_type == "displacement") {
    *err = result.sources.format_location(shader->span.begin) + ": " +
           shader->shader_type +
           " shaders are not part of the scalar pattern-node slice";
    return false;
  }

  Builder builder(scene, &result.sources, shader);
  if (!builder.build(err)) return false;

  if (info) {
    info->shader_name = shader->name;
    info->source_path = result.ast.file;
    info->frontend_version = result.frontend_version;
    info->role = "pattern";
  }
  return true;
}

}  // namespace

bool build_osl_source_graph(const std::string& source, const std::string& path,
                            Scene* scene, OslSourceGraphInfo* info,
                            std::string* err) {
  if (!scene) {
    if (err) *err = "build_osl_source_graph: scene is null";
    return false;
  }
  *scene = Scene{};
  if (err) err->clear();

  osl::frontend::CompileOptions options;
  options.path = path.empty() ? "<osl-source>" : path;
  DiagnosticSink diagnostics;
  const osl::frontend::CompileResult result =
      osl::frontend::compile_osl_source(source, options, &diagnostics);
  if (!result.ok) {
    *err = diagnostics.format(result.sources);
    if (err->empty()) *err = "OSL front end rejected the source";
    return false;
  }
  // Build into a scratch scene: a refusal must leave the caller's scene empty,
  // not holding the prefix of a graph that was abandoned mid-build.
  Scene built;
  if (!build_from_result(result, &built, info, err)) return false;
  *scene = std::move(built);
  return true;
}

bool build_osl_source_graph_file(const std::string& path, Scene* scene,
                                 OslSourceGraphInfo* info, std::string* err) {
  if (!scene) {
    if (err) *err = "build_osl_source_graph_file: scene is null";
    return false;
  }
  *scene = Scene{};
  if (err) err->clear();

  osl::frontend::CompileOptions options;
  options.path = path;
  DiagnosticSink diagnostics;
  const osl::frontend::CompileResult result =
      osl::frontend::compile_osl_file(path, options, &diagnostics);
  if (!result.ok) {
    *err = diagnostics.format(result.sources);
    if (err->empty()) *err = "OSL front end rejected '" + path + "'";
    return false;
  }
  Scene built;
  if (!build_from_result(result, &built, info, err)) return false;
  *scene = std::move(built);
  return true;
}

}  // namespace tetopath
