// tetopath — typed structured IR implementation (O1).
#include "osl/ir.h"

#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace tetopath::osl::ir {
namespace {

constexpr int kMaxNesting = 64;

std::string type_text(const TypeSpec& type) {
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

std::string default_text(const DefaultValue& value) {
  if (value.kind != DefaultValue::Kind::kString) return value.text;
  std::string out = "\"";
  for (char c : value.text) {
    if (c == '\\' || c == '"') out.push_back('\\');
    out.push_back(c);
  }
  out += '"';
  return out;
}

class Builder {
 public:
  Builder(const Program& program, Module* module, IrError* error)
      : program_(program), module_(module), error_(error) {}

  bool build() {
    module_->spec = program_.spec;
    module_->version_major = program_.version_major;
    module_->version_minor = program_.version_minor;
    module_->shader_type = program_.shader_type;
    module_->shader_name = program_.name;
    module_->source_ops = static_cast<int>(program_.instructions.size());

    if (!build_values()) return false;
    if (!build_functions()) return false;
    return true;
  }

 private:
  bool fail(int line, const std::string& message) {
    if (error_) {
      error_->line = line;
      error_->message = message;
    }
    return false;
  }

  bool build_values() {
    std::map<std::string, int> by_name;
    for (const Symbol& symbol : program_.symbols) {
      Value value;
      value.name = symbol.name;
      value.type = symbol.type;
      value.kind = symbol.kind;
      value.defaults = symbol.defaults;
      value.is_constant = symbol.kind == SymbolKind::kConst;
      value.is_input_param = symbol.kind == SymbolKind::kParam;
      value.is_output_param = symbol.kind == SymbolKind::kOutputParam;
      value.is_global = symbol.kind == SymbolKind::kGlobal;
      if (has_closure_type(value.type)) ++module_->closure_count;
      const int index = static_cast<int>(module_->values.size());
      by_name[value.name] = index;
      module_->values.push_back(std::move(value));
    }
    names_ = std::move(by_name);

    for (size_t i = 0; i < module_->values.size(); ++i) {
      const Value& value = module_->values[i];
      if (value.is_input_param) module_->params.push_back(static_cast<int>(i));
      if (value.is_output_param) module_->outputs.push_back(static_cast<int>(i));
      if (value.is_global) module_->globals.push_back(static_cast<int>(i));
    }
    return true;
  }

  int find_value(const std::string& name) const {
    auto it = names_.find(name);
    return it == names_.end() ? -1 : it->second;
  }

  bool build_functions() {
    // Preserve the `.oso` section order. In 1.15 oslc inlines user functions
    // into ___main___, so this is normally a single section. Parameter
    // defaults that need real ops get their own section *before* ___main___;
    // oslc numbers jump targets globally across all sections, so remember
    // where each section starts in the file.
    std::vector<std::string> sections;
    std::map<std::string, std::vector<const Instruction*>> by_section;
    std::map<std::string, int> section_base;
    int global_index = 0;
    for (const Instruction& inst : program_.instructions) {
      if (!by_section.count(inst.section)) {
        sections.push_back(inst.section);
        section_base[inst.section] = global_index;
      }
      by_section[inst.section].push_back(&inst);
      ++global_index;
    }

    for (const std::string& section : sections) {
      const int base = section_base[section];
      const auto& pointers = by_section[section];
      std::vector<Instruction> instructions;
      instructions.reserve(pointers.size());
      for (const Instruction* inst : pointers) instructions.push_back(*inst);

      // Explicit labels are optional in `.oso`; oslc 1.15 omits them. When
      // present they name instruction indices, so resolve through the table
      // to support both spellings.
      std::map<int, int> label_to_index;
      for (size_t i = 0; i < instructions.size(); ++i) {
        if (instructions[i].label >= 0)
          label_to_index[instructions[i].label] = static_cast<int>(i);
      }

      Function function;
      function.name = section;
      int index = 0;
      if (!parse_region(instructions, label_to_index, base, 0,
                        static_cast<int>(instructions.size()), 0, 0,
                        &function.body, &index))
        return false;
      if (index != static_cast<int>(instructions.size())) {
        return fail(0, "unconsumed instructions in code section '" + section +
                           "' (stopped at op " + std::to_string(index) + ")");
      }
      module_->functions.push_back(std::move(function));
    }

    if (module_->functions.empty())
      return fail(0, "no code sections in program");
    module_->main_function = 0;
    for (size_t i = 0; i < module_->functions.size(); ++i) {
      if (module_->functions[i].name == "___main___") {
        module_->main_function = static_cast<int>(i);
        break;
      }
    }
    return true;
  }

  int resolve(const std::map<int, int>& labels, int base, int target) const {
    auto it = labels.find(target);
    if (it != labels.end()) return it->second;
    return target - base;
  }

  bool resolve_args(const Instruction& inst, std::vector<int>* args) {
    for (const std::string& name : inst.args) {
      const int value = find_value(name);
      if (value < 0) {
        return fail(inst.line, "op '" + inst.op + "' uses unknown symbol '" +
                                   name + "'");
      }
      args->push_back(value);
    }
    return true;
  }

  bool parse_region(const std::vector<Instruction>& inst,
                    const std::map<int, int>& labels, int base, int begin,
                    int end, int depth, int loop_depth,
                    std::vector<Stmt>* out, int* next) {
    if (depth > kMaxNesting)
      return fail(0, "control flow nesting exceeds " +
                         std::to_string(kMaxNesting) + " levels");
    int i = begin;
    while (i < end) {
      const Instruction& ins = inst[static_cast<size_t>(i)];
      Stmt stmt;
      stmt.line = ins.line;

      if (ins.op == "if") {
        if (ins.jumps.size() < 2)
          return fail(ins.line, "if needs false/done jump targets");
        const int false_target = resolve(labels, base, ins.jumps[0]);
        const int done_target = resolve(labels, base, ins.jumps[1]);
        if (false_target < i + 1 || done_target < false_target ||
            done_target > end) {
          return fail(ins.line,
                      "if jumps are outside the enclosing region (false " +
                          std::to_string(false_target) + ", done " +
                          std::to_string(done_target) + ", region end " +
                          std::to_string(end) + ")");
        }
        std::vector<int> args;
        if (!resolve_args(ins, &args)) return false;
        if (args.empty()) return fail(ins.line, "if has no condition");
        stmt.kind = Stmt::Kind::kIf;
        stmt.cond = args[0];
        if (!parse_region(inst, labels, base, i + 1, false_target, depth + 1,
                          loop_depth, &stmt.then_body, next))
          return false;
        if (!parse_region(inst, labels, base, false_target, done_target, depth + 1,
                          loop_depth, &stmt.else_body, next))
          return false;
        out->push_back(std::move(stmt));
        i = done_target;
        continue;
      }

      if (ins.op == "for" || ins.op == "while" || ins.op == "dowhile") {
        if (ins.jumps.size() < 4)
          return fail(ins.line,
                      ins.op + " needs cond/body/iter/done jump targets");
        const int cond_target = resolve(labels, base, ins.jumps[0]);
        const int body_target = resolve(labels, base, ins.jumps[1]);
        const int iter_target = resolve(labels, base, ins.jumps[2]);
        const int done_target = resolve(labels, base, ins.jumps[3]);
        if (cond_target < i + 1 || body_target < cond_target ||
            iter_target < body_target || done_target < iter_target ||
            done_target > end) {
          return fail(ins.line,
                      ins.op +
                          " jumps are not an ordered region inside the "
                          "enclosing block");
        }
        std::vector<int> args;
        if (!resolve_args(ins, &args)) return false;
        if (args.empty())
          return fail(ins.line, ins.op + " has no condition variable");
        stmt.kind = Stmt::Kind::kLoop;
        stmt.cond = args[0];
        stmt.loop_kind = ins.op == "for"     ? LoopKind::kFor
                         : ins.op == "while" ? LoopKind::kWhile
                                             : LoopKind::kDoWhile;
        if (!parse_region(inst, labels, base, i + 1, cond_target, depth + 1,
                          loop_depth + 1, &stmt.init, next))
          return false;
        if (!parse_region(inst, labels, base, cond_target, body_target, depth + 1,
                          loop_depth + 1, &stmt.cond_body, next))
          return false;
        if (!parse_region(inst, labels, base, body_target, iter_target, depth + 1,
                          loop_depth + 1, &stmt.body, next))
          return false;
        if (!parse_region(inst, labels, base, iter_target, done_target, depth + 1,
                          loop_depth + 1, &stmt.iter, next))
          return false;
        out->push_back(std::move(stmt));
        i = done_target;
        continue;
      }

      if (ins.op == "functioncall") {
        if (ins.jumps.size() < 1)
          return fail(ins.line, "functioncall needs an end jump target");
        const int done_target = resolve(labels, base, ins.jumps[0]);
        if (done_target < i + 1 || done_target > end) {
          return fail(ins.line,
                      "functioncall body is outside the enclosing region");
        }
        std::vector<int> args;
        if (!resolve_args(ins, &args)) return false;
        stmt.kind = Stmt::Kind::kInline;
        if (!args.empty()) {
          const Value& name_value = module_->values[static_cast<size_t>(args[0])];
          if (!name_value.defaults.empty())
            stmt.inline_name = name_value.defaults[0].text;
          else
            stmt.inline_name = name_value.name;
        }
        if (!parse_region(inst, labels, base, i + 1, done_target, depth + 1,
                          loop_depth, &stmt.inline_body, next))
          return false;
        out->push_back(std::move(stmt));
        i = done_target;
        continue;
      }

      if (ins.op == "break" || ins.op == "continue") {
        if (loop_depth == 0)
          return fail(ins.line, ins.op + " outside a loop");
        stmt.kind =
            ins.op == "break" ? Stmt::Kind::kBreak : Stmt::Kind::kContinue;
        out->push_back(std::move(stmt));
        ++i;
        continue;
      }

      if (ins.op == "return" || ins.op == "exit") {
        stmt.kind = Stmt::Kind::kReturn;
        out->push_back(std::move(stmt));
        ++i;
        continue;
      }

      if (ins.op == "end") {
        stmt.kind = Stmt::Kind::kEnd;
        out->push_back(std::move(stmt));
        ++i;
        if (i != end)
          return fail(ins.line, "end is not the last op in its code section");
        continue;
      }

      if (ins.op == "goto" || ins.op == "goto_if" ||
          ins.op == "goto_loop" || ins.op == "loop_begin" ||
          ins.op == "loop_end") {
        return fail(ins.line,
                    "opcode '" + ins.op +
                        "' uses the unstructured oslc 1.11 control-flow "
                        "vocabulary; recompile with the pinned 1.15 compiler");
      }

      stmt.kind = Stmt::Kind::kOp;
      stmt.op.op = ins.op;
      stmt.op.line = ins.line;
      if (!resolve_args(ins, &stmt.op.args)) return false;
      out->push_back(std::move(stmt));
      ++i;
    }
    *next = i;
    return true;
  }

  const Program& program_;
  Module* module_;
  IrError* error_;
  std::map<std::string, int> names_;
};

void dump_value(std::ostringstream& out, int index, const Value& value) {
  out << "  value " << index << ' ' << symbol_kind_name(value.kind) << ' '
      << type_text(value.type) << ' ' << value.name;
  if (!value.defaults.empty()) {
    out << " =";
    for (const DefaultValue& def : value.defaults)
      out << ' ' << default_text(def);
  }
  out << '\n';
}

void dump_op(std::ostringstream& out, const Module& module, const Op& op) {
  out << op.op;
  for (int arg : op.args) {
    if (arg >= 0 && arg < static_cast<int>(module.values.size()))
      out << ' ' << module.values[static_cast<size_t>(arg)].name;
    else
      out << " ?" << arg;
  }
  if (op.line > 0) out << " @" << op.line;
}

void dump_stmts(std::ostringstream& out, const Module& module,
                const std::vector<Stmt>& stmts, int indent);

void dump_stmt(std::ostringstream& out, const Module& module, const Stmt& stmt,
               int indent) {
  const std::string pad(static_cast<size_t>(indent) * 2, ' ');
  const std::string at =
      stmt.line > 0 ? " @" + std::to_string(stmt.line) : std::string();
  switch (stmt.kind) {
    case Stmt::Kind::kOp:
      out << pad;
      dump_op(out, module, stmt.op);
      out << '\n';
      break;
    case Stmt::Kind::kIf:
      out << pad << "if "
          << (stmt.cond >= 0 ? module.values[static_cast<size_t>(stmt.cond)].name
                             : "?")
          << at << '\n';
      out << pad << "  then\n";
      dump_stmts(out, module, stmt.then_body, indent + 2);
      if (!stmt.else_body.empty()) {
        out << pad << "  else\n";
        dump_stmts(out, module, stmt.else_body, indent + 2);
      }
      break;
    case Stmt::Kind::kLoop:
      out << pad << loop_kind_name(stmt.loop_kind) << ' '
          << (stmt.cond >= 0 ? module.values[static_cast<size_t>(stmt.cond)].name
                             : "?")
          << at << '\n';
      out << pad << "  init\n";
      dump_stmts(out, module, stmt.init, indent + 2);
      out << pad << "  cond\n";
      dump_stmts(out, module, stmt.cond_body, indent + 2);
      out << pad << "  body\n";
      dump_stmts(out, module, stmt.body, indent + 2);
      out << pad << "  iter\n";
      dump_stmts(out, module, stmt.iter, indent + 2);
      break;
    case Stmt::Kind::kInline:
      out << pad << "inline \"" << stmt.inline_name << "\"\n";
      dump_stmts(out, module, stmt.inline_body, indent + 1);
      break;
    case Stmt::Kind::kBreak:
      out << pad << "break\n";
      break;
    case Stmt::Kind::kContinue:
      out << pad << "continue\n";
      break;
    case Stmt::Kind::kReturn:
      out << pad << "return\n";
      break;
    case Stmt::Kind::kEnd:
      out << pad << "end\n";
      break;
  }
}

void dump_stmts(std::ostringstream& out, const Module& module,
                const std::vector<Stmt>& stmts, int indent) {
  for (const Stmt& stmt : stmts) dump_stmt(out, module, stmt, indent);
}

}  // namespace

bool build_ir(const Program& program, Module* out, IrError* err) {
  if (!out) return false;
  *out = Module();
  IrError local;
  Builder builder(program, out, err ? err : &local);
  if (!builder.build()) {
    *out = Module();
    return false;
  }
  return true;
}

std::string dump_ir(const Module& module) {
  std::ostringstream out;
  out << "module " << module.shader_name << '\n';
  out << "spec " << module.spec << ' ' << module.version_major << '.'
      << (module.version_minor < 10 ? "0" : "") << module.version_minor << '\n';
  out << "type " << module.shader_type << '\n';
  out << "ops " << module.source_ops << '\n';
  out << "closures " << module.closure_count << '\n';
  for (size_t i = 0; i < module.values.size(); ++i)
    dump_value(out, static_cast<int>(i), module.values[i]);
  for (const Function& function : module.functions) {
    out << "function " << function.name << '\n';
    dump_stmts(out, module, function.body, 1);
  }
  return out.str();
}

uint64_t hash_ir(const Module& module) {
  // The module name is diagnostic metadata, not code. Skip the first dump
  // line (`module <name>`) so two identical programs share generated code and
  // cache identity even if the author renames the shader.
  const std::string dump = dump_ir(module);
  const size_t body = dump.find('\n');
  const size_t start = body == std::string::npos ? 0 : body + 1;
  uint64_t hash = 1469598103934665603ull;
  for (size_t i = start; i < dump.size(); ++i) {
    hash ^= static_cast<unsigned char>(dump[i]);
    hash *= 1099511628211ull;
  }
  return hash;
}

bool has_closure_type(const TypeSpec& type) {
  return type.closure || type.base == BaseType::kClosure;
}

bool is_struct_container(const Module& module, int index) {
  if (index < 0 || index >= static_cast<int>(module.values.size()))
    return false;
  const Value& value = module.values[static_cast<size_t>(index)];
  if (!value.is_input_param || value.type.closure ||
      value.type.base != BaseType::kStruct || value.type.array_len != 0 ||
      value.name.empty())
    return false;
  // A container is a struct param with at least one dotted field param
  // declared in the same symbol table (`Cin` + `Cin.rgb`). A struct param
  // without fields stays an unsupported whole-struct value, not an empty
  // container.
  const std::string prefix = value.name + ".";
  for (int other : module.params) {
    if (other == index) continue;
    const Value& field = module.values[static_cast<size_t>(other)];
    if (field.name.rfind(prefix, 0) == 0) return true;
  }
  return false;
}

const char* stmt_kind_name(Stmt::Kind kind) {
  switch (kind) {
    case Stmt::Kind::kOp: return "op";
    case Stmt::Kind::kIf: return "if";
    case Stmt::Kind::kLoop: return "loop";
    case Stmt::Kind::kInline: return "inline";
    case Stmt::Kind::kBreak: return "break";
    case Stmt::Kind::kContinue: return "continue";
    case Stmt::Kind::kReturn: return "return";
    case Stmt::Kind::kEnd: return "end";
  }
  return "unknown";
}

const char* loop_kind_name(LoopKind kind) {
  switch (kind) {
    case LoopKind::kFor: return "for";
    case LoopKind::kWhile: return "while";
    case LoopKind::kDoWhile: return "dowhile";
  }
  return "unknown";
}

}  // namespace tetopath::osl::ir
