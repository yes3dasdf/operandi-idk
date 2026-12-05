// tetopath — MSL emitter implementation (O1).
#include "osl/msl_emitter.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "tetopath/json.h"
#include "tetopath/osl_closure.h"
#include "tetopath/osl_surface.h"
#include "tetopath/shader_name.h"
#include "osl/msl_color_runtime.h"
#include "osl/msl_matrix_runtime.h"
#include "osl/msl_noise_runtime.h"
#include "osl/msl_printf_runtime.h"
#include "osl/msl_spline_runtime.h"
#include "osl/msl_texture_runtime.h"
#include "osl/oso_reader.h"

namespace tetopath::osl {

std::string osl_wave_token(const TypeSpec& type) {
  char token[8];
  if (type.closure || type.base == BaseType::kClosure) {
    // The closure abstraction stands in for the closure packet regardless of
    // the width it wraps; width 3 for `closure color`, else 1.
    std::snprintf(token, sizeof(token), "x%d",
                  type.base == BaseType::kColor ? 3 : 1);
  } else {
    switch (type.base) {
      case BaseType::kVoid: std::snprintf(token, sizeof(token), "v0"); break;
      case BaseType::kInt: std::snprintf(token, sizeof(token), "i1"); break;
      case BaseType::kFloat: std::snprintf(token, sizeof(token), "f1"); break;
      case BaseType::kColor: std::snprintf(token, sizeof(token), "c3"); break;
      case BaseType::kPoint: std::snprintf(token, sizeof(token), "p3"); break;
      case BaseType::kVector: std::snprintf(token, sizeof(token), "v3"); break;
      case BaseType::kNormal: std::snprintf(token, sizeof(token), "n3"); break;
      case BaseType::kMatrix: std::snprintf(token, sizeof(token), "m1"); break;
      case BaseType::kString: std::snprintf(token, sizeof(token), "s1"); break;
      case BaseType::kClosure: std::snprintf(token, sizeof(token), "x1"); break;
      case BaseType::kStruct: std::snprintf(token, sizeof(token), "t1"); break;
    }
  }
  std::string out = token;
  if (type.base == BaseType::kStruct && !type.struct_name.empty()) {
    out = "t_";
    for (char c : type.struct_name)
      out += (std::isalnum(static_cast<unsigned char>(c)) || c == '_') ? c : '_';
  }
  if (type.array_len == -1)
    out += "a0";  // unsized array: same ABI as a buffer reference
  else if (type.array_len > 0)
    out += "a" + std::to_string(type.array_len);
  return out;
}

namespace {

const char* const kReserved[] = {
    "auto",   "break",  "case",   "char",   "const",  "continue", "default",
    "do",     "double", "else",   "enum",   "extern", "false",    "float",
    "for",    "if",     "inline", "int",    "long",   "namespace", "noexcept",
    "nullptr","private","public", "return", "short",  "signed",   "sizeof",
    "static", "struct", "switch", "template","this",  "thread",   "true",
    "typedef","union",  "unsigned","using", "virtual","void",     "volatile",
    "while",  "bool",   "class",  "device", "constant","threadgroup",
    "kernel", "vertex", "fragment", "visible",
};

bool is_reserved(const std::string& name) {
  for (const char* word : kReserved)
    if (name == word) return true;
  return false;
}

std::string mangle(const std::string& name) {
  std::string out;
  out.reserve(name.size() + 2);
  for (char c : name) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
      out.push_back(c);
    else if (c == '$')
      out += "v";
    else
      out.push_back('_');
  }
  if (out.empty()) out = "v";
  if (std::isdigit(static_cast<unsigned char>(out[0]))) out.insert(out.begin(), '_');
  if (is_reserved(out)) out = "osl_" + out;
  return out;
}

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

bool is_vector_like(BaseType base) {
  return base == BaseType::kColor || base == BaseType::kPoint ||
         base == BaseType::kVector || base == BaseType::kNormal;
}

bool msl_type(const TypeSpec& type, std::string* out) {
  if (type.closure || type.base == BaseType::kClosure) {
    // Stage B values are packets by value until they are written to the
    // device buffer. The wrapper type hides the slot width (closure color is
    // still one packet, not three floats).
    *out = "OslClosurePacket";
    return true;
  }
  switch (type.base) {
    case BaseType::kInt: *out = "int"; return true;
    case BaseType::kFloat: *out = "float"; return true;
    case BaseType::kColor:
    case BaseType::kPoint:
    case BaseType::kVector:
    case BaseType::kNormal: *out = "float3"; return true;
    case BaseType::kMatrix: *out = "float4x4"; return true;
    default: return false;
  }
}

std::string float_literal(const std::string& text) {
  if (text.empty()) return "0.0f";
  std::string out = text;
  if (out.back() == 'f' || out.back() == 'F') return out;
  if (out.find('.') == std::string::npos && out.find('e') == std::string::npos &&
      out.find('E') == std::string::npos) {
    out += ".0";
  }
  out += 'f';
  return out;
}

bool constant_int(const ir::Module& module, int value_index, int* out) {
  if (value_index < 0 || value_index >= static_cast<int>(module.values.size()))
    return false;
  const ir::Value& value = module.values[static_cast<size_t>(value_index)];
  if (!value.is_constant || value.defaults.size() != 1) return false;
  if (value.defaults[0].kind != DefaultValue::Kind::kInt) return false;
  char* end = nullptr;
  const long long parsed = std::strtoll(value.defaults[0].text.c_str(), &end, 10);
  if (end == value.defaults[0].text.c_str()) return false;
  *out = static_cast<int>(parsed);
  return true;
}

std::string quote(const std::string& text) {
  std::string out;
  json::write_string(text, &out);
  return out;
}

// ABI tail over a params/outputs value index list: tokens joined by `_`,
// in ABI order. Empty list ⇒ empty tail.
std::string type_tail(const ir::Module& module, const std::vector<int>& ids) {
  std::string out;
  for (size_t i = 0; i < ids.size(); ++i) {
    if (i) out += "_";
    out += osl_wave_token(module.values[static_cast<size_t>(ids[i])].type);
  }
  return out;
}

bool is_triple(const TypeSpec& type) {
  return type.base == BaseType::kColor || type.base == BaseType::kPoint ||
         type.base == BaseType::kVector || type.base == BaseType::kNormal;
}

// The Stage A probe and the future argument-buffer binding both need a fixed
// upper bound. Eight covers the committed OSL library and keeps the generated
// entry signature small; a shader over the cap is a named error, never a
// truncation.
constexpr int kMaxTextures = 8;

// Stage B closure packet (docs/design/29 §5.2). One slot is 48 B; the packet
// header is 16 B, so an 8-slot packet is 400 B. The design's "384 B" figure
// counted only the slot array. Overflow is recorded in the header instead of
// silently dropping lobes; the transport decides the policy. The shared
// `tetopath/osl_closure.h` contract owns the ids/flags/sizes so the emitter,
// the plan record and the GPU host mirrors cannot drift.
constexpr uint32_t kClosureSlots = kOslClosureSlotCount;
constexpr uint32_t kClosureSlotBytes = kOslClosureSlotBytes;
constexpr uint32_t kClosurePacketBytes = kOslClosurePacketBytes;
static_assert(kClosureSlotBytes == 48, "closure slot is 48 B");
static_assert(kClosurePacketBytes == 400, "closure packet is 400 B");

constexpr uint32_t kClosureDiffuse = kOslClosureDiffuse;
constexpr uint32_t kClosureMicrofacet = kOslClosureMicrofacet;
constexpr uint32_t kClosureTransmission = kOslClosureTransmission;
constexpr uint32_t kClosureEmission = kOslClosureEmission;
constexpr uint32_t kClosureSheen = kOslClosureSheen;
constexpr uint32_t kClosureCoat = kOslClosureCoat;
constexpr uint32_t kClosureHoldout = kOslClosureHoldout;

// Flags. Only the three the compiler can decide statically are set today; the
// integrator owns the rest of the vocabulary.
constexpr uint32_t kClosureFlagThinWall = kOslClosureThinWall;
constexpr uint32_t kClosureFlagDelta = kOslClosureDelta;
constexpr uint32_t kClosureFlagOrenNayar = kOslClosureOrenNayar;

bool is_closure_type(const TypeSpec& type) {
  return type.closure || type.base == BaseType::kClosure;
}

// Pattern outputs are the value types the generic result struct and probe can
// transport without a second reflection contract. Arrays, matrices, strings,
// closures and structs are named refusals at `check_module`.
bool is_pattern_output_type(const TypeSpec& type) {
  if (type.closure || type.array_len != 0) return false;
  switch (type.base) {
    case BaseType::kInt:
    case BaseType::kFloat:
    case BaseType::kColor:
    case BaseType::kPoint:
    case BaseType::kVector:
    case BaseType::kNormal: return true;
    default: return false;
  }
}

std::string closure_vec4(const std::string& x, const std::string& y,
                         const std::string& z, const std::string& w) {
  return "float4(" + x + ", " + y + ", " + z + ", " + w + ")";
}

std::string closure_white() { return "float4(1.0f, 1.0f, 1.0f, 0.0f)"; }
std::string closure_zero4() { return "float4(0.0f)"; }

bool is_noise_op(const std::string& name) {
  return name == "noise" || name == "pnoise" || name == "snoise" ||
         name == "psnoise" || name == "cellnoise" || name == "pcellnoise" ||
         name == "hashnoise" || name == "phashnoise" || name == "simplexnoise" ||
         name == "usimplexnoise" || name == "genericnoise" ||
         name == "genericpnoise" || name == "gabornoise" || name == "gaborpnoise";
}

bool stmts_use_noise(const std::vector<ir::Stmt>& stmts) {
  for (const ir::Stmt& stmt : stmts) {
    if (stmt.kind == ir::Stmt::Kind::kOp && is_noise_op(stmt.op.op))
      return true;
    if (stmt.kind == ir::Stmt::Kind::kIf) {
      if (stmts_use_noise(stmt.then_body) || stmts_use_noise(stmt.else_body))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kLoop) {
      if (stmts_use_noise(stmt.init) || stmts_use_noise(stmt.cond_body) ||
          stmts_use_noise(stmt.body) || stmts_use_noise(stmt.iter))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kInline &&
        stmts_use_noise(stmt.inline_body))
      return true;
  }
  return false;
}

bool module_uses_noise(const ir::Module& module) {
  for (const ir::Function& function : module.functions)
    if (stmts_use_noise(function.body)) return true;
  return false;
}

bool is_matrix_op(const std::string& name) {
  return name == "transform" || name == "transformv" || name == "transformn" ||
         name == "transpose" || name == "determinant";
}

bool stmts_use_matrix(const std::vector<ir::Stmt>& stmts) {
  for (const ir::Stmt& stmt : stmts) {
    if (stmt.kind == ir::Stmt::Kind::kOp && is_matrix_op(stmt.op.op))
      return true;
    if (stmt.kind == ir::Stmt::Kind::kIf) {
      if (stmts_use_matrix(stmt.then_body) || stmts_use_matrix(stmt.else_body))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kLoop) {
      if (stmts_use_matrix(stmt.init) || stmts_use_matrix(stmt.cond_body) ||
          stmts_use_matrix(stmt.body) || stmts_use_matrix(stmt.iter))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kInline &&
        stmts_use_matrix(stmt.inline_body))
      return true;
  }
  return false;
}

bool module_uses_matrix(const ir::Module& module) {
  for (const ir::Function& function : module.functions)
    if (stmts_use_matrix(function.body)) return true;
  return false;
}

bool is_spline_op(const std::string& name) {
  return name == "spline" || name == "splineinverse";
}

bool stmts_use_spline(const std::vector<ir::Stmt>& stmts) {
  for (const ir::Stmt& stmt : stmts) {
    if (stmt.kind == ir::Stmt::Kind::kOp && is_spline_op(stmt.op.op))
      return true;
    if (stmt.kind == ir::Stmt::Kind::kIf) {
      if (stmts_use_spline(stmt.then_body) || stmts_use_spline(stmt.else_body))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kLoop) {
      if (stmts_use_spline(stmt.init) || stmts_use_spline(stmt.cond_body) ||
          stmts_use_spline(stmt.body) || stmts_use_spline(stmt.iter))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kInline &&
        stmts_use_spline(stmt.inline_body))
      return true;
  }
  return false;
}

bool module_uses_spline(const ir::Module& module) {
  for (const ir::Function& function : module.functions)
    if (stmts_use_spline(function.body)) return true;
  return false;
}

bool stmts_use_color_space(const std::vector<ir::Stmt>& stmts) {
  for (const ir::Stmt& stmt : stmts) {
    // `color("hsv", h, s, v)` is the only five-operand colour constructor
    // (destination + four operands); a plain colour constructor has four.
    if (stmt.kind == ir::Stmt::Kind::kOp && stmt.op.op == "color" &&
        stmt.op.args.size() == 5)
      return true;
    if (stmt.kind == ir::Stmt::Kind::kIf) {
      if (stmts_use_color_space(stmt.then_body) ||
          stmts_use_color_space(stmt.else_body))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kLoop) {
      if (stmts_use_color_space(stmt.init) ||
          stmts_use_color_space(stmt.cond_body) ||
          stmts_use_color_space(stmt.body) ||
          stmts_use_color_space(stmt.iter))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kInline &&
        stmts_use_color_space(stmt.inline_body))
      return true;
  }
  return false;
}

bool module_uses_color_space(const ir::Module& module) {
  for (const ir::Function& function : module.functions)
    if (stmts_use_color_space(function.body)) return true;
  return false;
}

bool stmts_reference_value(const std::vector<ir::Stmt>& stmts, int index) {
  for (const ir::Stmt& stmt : stmts) {
    if (stmt.kind == ir::Stmt::Kind::kOp) {
      for (int arg : stmt.op.args)
        if (arg == index) return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kIf) {
      if (stmts_reference_value(stmt.then_body, index) ||
          stmts_reference_value(stmt.else_body, index))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kLoop) {
      if (stmts_reference_value(stmt.init, index) ||
          stmts_reference_value(stmt.cond_body, index) ||
          stmts_reference_value(stmt.body, index) ||
          stmts_reference_value(stmt.iter, index))
        return true;
    }
    if (stmt.kind == ir::Stmt::Kind::kInline &&
        stmts_reference_value(stmt.inline_body, index))
      return true;
  }
  return false;
}

bool module_references_value(const ir::Module& module, int index) {
  for (const ir::Function& function : module.functions)
    if (stmts_reference_value(function.body, index)) return true;
  return false;
}

class Emitter {
 public:
  Emitter(const ir::Module& module, const MslEmitOptions& options,
          MslArtifact* artifact, MslError* error)
      : module_(module), options_(options), artifact_(artifact), error_(error) {}

  bool emit() {
    if (!check_module()) return false;
    next_loop_id_ = 0;
    next_inline_id_ = 0;
    build_defs();

    std::ostringstream out;
    out << "// Generated by tetopath from OSL content "
        << shader_hash_token(ir::hash_ir(module_)) << ".\n";
    out << "// .oso format " << module_.version_major << '.'
        << (module_.version_minor < 10 ? "0" : "") << module_.version_minor
        << ", " << module_.source_ops << " ops, IR "
        << hex_hash(ir::hash_ir(module_)) << ".\n";
    out << "// Do not edit; the emitter is the source of truth (design/29 §7).\n";
    out << "#include <metal_stdlib>\n";
    out << "using namespace metal;\n\n";

    uses_noise_ = module_uses_noise(module_);
    if (uses_noise_) out << msl_noise_runtime() << "\n";
    uses_matrix_ = module_uses_matrix(module_);
    if (uses_matrix_) out << msl_matrix_runtime() << "\n";
    uses_color_space_ = module_uses_color_space(module_);
    if (uses_color_space_) out << msl_color_runtime() << "\n";
    uses_spline_ = module_uses_spline(module_);
    if (uses_spline_) out << msl_spline_runtime() << "\n";
    // Every hit-role entry takes the ring pointer so a role's visible-function
    // table has one uniform signature. The helper/struct are inert for a
    // program without `printf`.
    if (is_hit_role()) out << msl_printf_runtime() << "\n";

    if (!emit_structs(&out)) return false;
    if (!emit_entry(&out)) return false;
    artifact_->textures = textures_;
    artifact_->print_sites = print_sites_;

    artifact_->source = out.str();
    artifact_->manifest_json = manifest();
    artifact_->params.clear();
    const std::vector<ParamOffset> layout = param_layout();
    for (size_t i = 0; i < transport_params_.size(); ++i) {
      const ir::Value& value =
          module_.values[static_cast<size_t>(transport_params_[i])];
      MslParamLayout param;
      param.name = value.name;
      param.type = type_text(value.type);
      param.offset = layout[i].offset;
      param.bytes = layout[i].bytes;
      artifact_->params.push_back(std::move(param));
    }
    artifact_->param_block_bytes = param_block_bytes();
    artifact_->slot_mask = surface_mask_;
    artifact_->surface_slots.clear();
    for (const SurfaceSlot& slot : surface_slots_)
      artifact_->surface_slots.push_back(slot.field);
    artifact_->closure_output.clear();
    artifact_->closure_packet_bytes = 0;
    artifact_->closure_type_mask = 0;
    artifact_->closure_flag_mask = 0;
    if (is_closure()) {
      artifact_->closure_output = closure_output_;
      artifact_->closure_packet_bytes = kClosurePacketBytes;
      artifact_->closure_type_mask = closure_type_mask_;
      artifact_->closure_flag_mask = closure_flag_mask_;
    }
    artifact_->pattern_outputs.clear();
    if (is_pattern()) {
      for (int index : module_.outputs) {
        const ir::Value& value = module_.values[static_cast<size_t>(index)];
        MslOutputLayout output;
        output.name = value.name;
        output.field = mangle(value.name);
        output.type = type_text(value.type);
        msl_type(value.type, &output.msl);
        output.components = is_vector_like(value.type.base) ? 3 : 1;
        output.is_int = value.type.base == BaseType::kInt;
        artifact_->pattern_outputs.push_back(std::move(output));
      }
    }
    return true;
  }

 private:
  bool fail(int line, const std::string& op, const std::string& message) {
    if (error_) {
      error_->line = line;
      error_->op = op;
      error_->message = message;
    }
    return false;
  }

  static std::string hex_hash(uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%016llx",
                  static_cast<unsigned long long>(value));
    return buffer;
  }

  // O3 differential slice: the emitter differentiates a straight-line value
  // tree on demand instead of carrying dual-number temporaries through the
  // whole program. `defs_` records the single defining op for each value in
  // the main body; a value assigned more than once (a loop-carried local or a
  // branch merge) has no single derivative expression and is refused by name.
  struct Def {
    const ir::Op* op = nullptr;
    bool nested = false;
  };
  std::vector<std::vector<Def>> defs_;
  std::map<int, std::string> dx_cache_;
  std::map<int, std::string> dy_cache_;
  std::set<int> dx_visiting_;
  std::set<int> dy_visiting_;

  void collect_defs(const std::vector<ir::Stmt>& stmts, bool nested) {
    for (const ir::Stmt& stmt : stmts) {
      switch (stmt.kind) {
        case ir::Stmt::Kind::kOp:
          if (stmt.op.args.empty() || stmt.op.op == "useparam") break;
          if (stmt.op.args[0] < 0 ||
              stmt.op.args[0] >= static_cast<int>(defs_.size()))
            break;
          defs_[static_cast<size_t>(stmt.op.args[0])].push_back(
              Def{&stmt.op, nested});
          break;
        case ir::Stmt::Kind::kIf:
          collect_defs(stmt.then_body, true);
          collect_defs(stmt.else_body, true);
          break;
        case ir::Stmt::Kind::kLoop:
          // The init runs once at the loop entry; body/condition/iterator can
          // run many times, so their definitions have no single value.
          collect_defs(stmt.init, nested);
          collect_defs(stmt.cond_body, true);
          collect_defs(stmt.body, true);
          collect_defs(stmt.iter, true);
          break;
        case ir::Stmt::Kind::kInline:
          collect_defs(stmt.inline_body, nested);
          break;
        default:
          break;
      }
    }
  }

  void build_defs() {
    defs_.assign(module_.values.size(), {});
    dx_cache_.clear();
    dy_cache_.clear();
    dx_visiting_.clear();
    dy_visiting_.clear();
    if (module_.main_function < 0) return;
    const ir::Function& main =
        module_.functions[static_cast<size_t>(module_.main_function)];
    collect_defs(main.body, false);
  }

  static bool is_derivable_type(const TypeSpec& type) {
    if (type.array_len != 0 || type.closure) return false;
    return type.base == BaseType::kFloat || type.base == BaseType::kColor ||
           type.base == BaseType::kPoint || type.base == BaseType::kVector ||
           type.base == BaseType::kNormal;
  }

  std::string deriv_zero(const TypeSpec& type) const {
    return type.base == BaseType::kFloat ? "0.0f" : "float3(0.0f)";
  }

  std::string deriv_ref(int index) const {
    return float_arg(module_, index);
  }

  // Builds the d/dx (axis 0) or d/dy (axis 1) expression for one value. The
  // derivative is expressed over the emitted variable names, so it stays
  // valid wherever the Dx/Dy op appears in straight-line code. Returns false
  // with a named reason when the value has no supported derivative.
  bool derivative_expr(int index, int axis, const std::string& op_name,
                       int line, std::string* out) {
    if (index < 0 || index >= static_cast<int>(module_.values.size()))
      return fail(line, op_name, "derivative operand is out of range");
    const ir::Value& value = module_.values[static_cast<size_t>(index)];
    if (!is_derivable_type(value.type))
      return fail(line, op_name,
                  "derivative of '" + value.name + "' has unsupported type '" +
                      type_text(value.type) + "' (float or triple expected)");
    if (value.is_constant || value.is_input_param) {
      *out = deriv_zero(value.type);
      return true;
    }
    if (value.is_global) {
      if (value.name == "P") {
        *out = axis == 0 ? "hit.dPdx" : "hit.dPdy";
        return true;
      }
      if (value.name == "u") {
        *out = axis == 0 ? "hit.dudx" : "hit.dudy";
        return true;
      }
      if (value.name == "v") {
        *out = axis == 0 ? "hit.dvdx" : "hit.dvdy";
        return true;
      }
      return fail(line, op_name,
                  "global '" + value.name +
                      "' has no differential in the Stage A hit block");
    }

    std::map<int, std::string>& cache = axis == 0 ? dx_cache_ : dy_cache_;
    const auto cached = cache.find(index);
    if (cached != cache.end()) {
      *out = cached->second;
      return true;
    }
    std::set<int>& visiting = axis == 0 ? dx_visiting_ : dy_visiting_;
    if (!visiting.insert(index).second)
      return fail(line, op_name,
                  "derivative of '" + value.name +
                      "' is cyclic; mutable loop-carried values have no "
                      "straight-line derivative");
    struct VisitGuard {
      std::set<int>* set;
      int index;
      ~VisitGuard() { set->erase(index); }
    } guard{&visiting, index};

    if (index >= static_cast<int>(defs_.size()) ||
        defs_[static_cast<size_t>(index)].empty())
      return fail(line, op_name,
                  "derivative of '" + value.name +
                      "' has no defining operation in the main body");
    if (defs_[static_cast<size_t>(index)].size() > 1)
      return fail(line, op_name,
                  "derivative of '" + value.name +
                      "' is assigned more than once; derivative propagation "
                      "across control flow is not in the O3 slice");
    const Def& def = defs_[static_cast<size_t>(index)][0];
    if (def.nested)
      return fail(line, op_name,
                  "derivative of '" + value.name +
                      "' is defined inside control flow; only straight-line "
                      "derivative expressions are in the O3 slice");
    if (!def.op)
      return fail(line, op_name, "internal: missing defining op");

    const ir::Op& op = *def.op;
    const auto& args = op.args;
    auto deriv = [&](int arg_index, std::string* result) {
      return derivative_expr(arg_index, axis, op_name, line, result);
    };
    auto arg_text = [&](size_t i) { return deriv_ref(args[i]); };
    auto arg_type = [&](size_t i) -> const TypeSpec& {
      return module_.values[static_cast<size_t>(args[i])].type;
    };

    if (op.op == "assign") {
      if (args.size() < 2) return fail(line, op_name, "malformed assign");
      if (!deriv(args[1], out)) return false;
    } else if (op.op == "compref") {
      if (args.size() < 3) return fail(line, op_name, "malformed compref");
      if (arg_type(1).base == BaseType::kFloat)
        return fail(line, op_name, "component reference on a scalar");
      int component = 0;
      if (!constant_int(module_, args[2], &component))
        return fail(line, op_name, "component index must be a constant int");
      if (component < 0 || component > 2)
        return fail(line, op_name, "component index " +
                                       std::to_string(component) +
                                       " is outside a 3-vector");
      std::string inner;
      if (!deriv(args[1], &inner)) return false;
      const char* field = component == 0 ? "x" : component == 1 ? "y" : "z";
      *out = "(" + inner + ")." + field;
    } else if (op.op == "vector" || op.op == "point" || op.op == "color" ||
               op.op == "normal") {
      if (args.size() < 2) return fail(line, op_name, "malformed constructor");
      std::string components;
      for (size_t i = 1; i < args.size(); ++i) {
        std::string component;
        if (!deriv(args[i], &component)) return false;
        if (i > 1) components += ", ";
        components += component;
      }
      *out = "float3(" + components + ")";
    } else if (op.op == "neg") {
      if (args.size() < 2) return fail(line, op_name, "malformed neg");
      std::string inner;
      if (!deriv(args[1], &inner)) return false;
      *out = "-(" + inner + ")";
    } else if (op.op == "add" || op.op == "sub") {
      if (args.size() < 3) return fail(line, op_name, "malformed arithmetic");
      std::string a, b;
      if (!deriv(args[1], &a) || !deriv(args[2], &b)) return false;
      *out = "(" + a + ") " + (op.op == "add" ? "+" : "-") + " (" + b + ")";
    } else if (op.op == "mul") {
      if (args.size() < 3) return fail(line, op_name, "malformed mul");
      std::string da, db;
      if (!deriv(args[1], &da) || !deriv(args[2], &db)) return false;
      *out = "((" + da + ") * (" + arg_text(2) + ") + (" + arg_text(1) +
             ") * (" + db + "))";
    } else if (op.op == "div") {
      if (args.size() < 3) return fail(line, op_name, "malformed div");
      std::string da, db;
      if (!deriv(args[1], &da) || !deriv(args[2], &db)) return false;
      *out = "(((" + da + ") * (" + arg_text(2) + ") - (" + arg_text(1) +
             ") * (" + db + ")) / ((" + arg_text(2) + ") * (" + arg_text(2) +
             ")))";
    } else if (op.op == "sqr") {
      if (args.size() < 2) return fail(line, op_name, "malformed sqr");
      std::string da;
      if (!deriv(args[1], &da)) return false;
      *out = "(2.0f * (" + arg_text(1) + ") * (" + da + "))";
    } else if (op.op == "abs" || op.op == "fabs") {
      if (args.size() < 2) return fail(line, op_name, "malformed abs");
      std::string da;
      if (!deriv(args[1], &da)) return false;
      *out = "(sign(" + arg_text(1) + ") * (" + da + "))";
    } else if (op.op == "min" || op.op == "max") {
      if (args.size() != 3)
        return fail(line, op_name,
                    "derivative of " + op.op + " supports two operands");
      std::string da, db;
      if (!deriv(args[1], &da) || !deriv(args[2], &db)) return false;
      const char* cmp = op.op == "min" ? "<" : ">";
      *out = "(((" + arg_text(1) + ") " + cmp + " (" + arg_text(2) +
             ")) ? (" + da + ") : (" + db + "))";
    } else if (op.op == "clamp") {
      if (args.size() != 4)
        return fail(line, op_name, "derivative of clamp expects three operands");
      std::string da, dlo, dhi;
      if (!deriv(args[1], &da) || !deriv(args[2], &dlo) ||
          !deriv(args[3], &dhi))
        return false;
      // Branch-local derivative: the clamp result is a, lo or hi depending on
      // the operand order, so its derivative is the selected branch's.
      *out = "(((" + arg_text(1) + ") < (" + arg_text(2) + ")) ? (" + dlo +
             ") : (((" + arg_text(1) + ") > (" + arg_text(3) + ")) ? (" + dhi +
             ") : (" + da + ")))";
    } else if (op.op == "mix") {
      if (args.size() != 4)
        return fail(line, op_name, "derivative of mix expects three operands");
      std::string da, db, dt;
      if (!deriv(args[1], &da) || !deriv(args[2], &db) ||
          !deriv(args[3], &dt))
        return false;
      *out = "(mix(" + da + ", " + db + ", " + arg_text(3) + ") + ((" +
             arg_text(2) + ") - (" + arg_text(1) + ")) * (" + dt + "))";
    } else if (op.op == "select") {
      if (args.size() != 4) return fail(line, op_name, "malformed select");
      std::string da, db;
      if (!deriv(args[2], &da) || !deriv(args[3], &db)) return false;
      *out = "(((" + arg_text(1) + ") != 0) ? (" + da + ") : (" + db + "))";
    } else if (op.op == "dot") {
      if (args.size() != 3) return fail(line, op_name, "malformed dot");
      std::string da, db;
      if (!deriv(args[1], &da) || !deriv(args[2], &db)) return false;
      *out = "(dot(" + da + ", " + arg_text(2) + ") + dot(" + arg_text(1) +
             ", " + db + "))";
    } else if (op.op == "cross") {
      if (args.size() != 3) return fail(line, op_name, "malformed cross");
      std::string da, db;
      if (!deriv(args[1], &da) || !deriv(args[2], &db)) return false;
      *out = "(cross(" + da + ", " + arg_text(2) + ") + cross(" + arg_text(1) +
             ", " + db + "))";
    } else if (op.op == "length") {
      if (args.size() != 2) return fail(line, op_name, "malformed length");
      std::string da;
      if (!deriv(args[1], &da)) return false;
      *out = "(dot(" + arg_text(1) + ", " + da + ") / length(" + arg_text(1) +
             "))";
    } else if (op.op == "distance") {
      if (args.size() != 3) return fail(line, op_name, "malformed distance");
      std::string da, db;
      if (!deriv(args[1], &da) || !deriv(args[2], &db)) return false;
      *out = "(dot((" + arg_text(1) + ") - (" + arg_text(2) + "), (" + da +
             ") - (" + db + ")) / distance(" + arg_text(1) + ", " +
             arg_text(2) + "))";
    } else if (op.op == "normalize") {
      if (args.size() != 2) return fail(line, op_name, "malformed normalize");
      std::string da;
      if (!deriv(args[1], &da)) return false;
      *out = "(((" + da + ") - normalize(" + arg_text(1) + ") * dot(normalize(" +
             arg_text(1) + "), (" + da + "))) / length(" + arg_text(1) + "))";
    } else if (op.op == "hypot") {
      if (args.size() != 3) return fail(line, op_name, "malformed hypot");
      std::string da, db;
      if (!deriv(args[1], &da) || !deriv(args[2], &db)) return false;
      // d hypot(x,y) = (x*dx + y*dy) / hypot(x,y); MSL has no `hypot`, so the
      // denominator spells stdosl's sqrt(x*x + y*y).
      *out = "(((" + arg_text(1) + ") * (" + da + ") + (" + arg_text(2) +
             ") * (" + db + ")) / sqrt((" + arg_text(1) + ") * (" +
             arg_text(1) + ") + (" + arg_text(2) + ") * (" + arg_text(2) +
             ")))";
    } else if (op.op == "atan2") {
      if (args.size() != 3) return fail(line, op_name, "malformed atan2");
      std::string da, db;
      if (!deriv(args[1], &da) || !deriv(args[2], &db)) return false;
      *out = "(((" + arg_text(2) + ") * (" + da + ") - (" + arg_text(1) +
             ") * (" + db + ")) / ((" + arg_text(1) + ") * (" + arg_text(1) +
             ") + (" + arg_text(2) + ") * (" + arg_text(2) + ")))";
    } else if (op.op == "pow") {
      if (args.size() != 3) return fail(line, op_name, "malformed pow");
      std::string da, db;
      if (!deriv(args[1], &da) || !deriv(args[2], &db)) return false;
      if (db == "0.0f" || db == "float3(0.0f)") {
        // Constant/uniform exponent: skip the log(a) term so pow(x, 2) stays
        // finite at x <= 0 exactly as the un-differentiated expression does.
        *out = "((" + arg_text(2) + ") * pow(" + arg_text(1) + ", (" +
               arg_text(2) + ") - 1.0f) * (" + da + "))";
      } else {
        *out = "(pow(" + arg_text(1) + ", " + arg_text(2) + ") * ((" +
               arg_text(2) + ") * (" + da + ") / (" + arg_text(1) +
               ") + log(" + arg_text(1) + ") * (" + db + ")))";
      }
    } else if (op.op == "sin" || op.op == "cos" || op.op == "tan" ||
               op.op == "asin" || op.op == "acos" || op.op == "atan" ||
               op.op == "sinh" || op.op == "cosh" || op.op == "tanh" ||
               op.op == "sqrt" || op.op == "inversesqrt" || op.op == "cbrt" ||
               op.op == "exp" || op.op == "exp2" || op.op == "log" ||
               op.op == "log2" || op.op == "log10") {
      if (args.size() != 2) return fail(line, op_name, "malformed " + op.op);
      std::string da;
      if (!deriv(args[1], &da)) return false;
      const std::string a = arg_text(1);
      if (op.op == "sin") *out = "(cos(" + a + ") * (" + da + "))";
      else if (op.op == "cos") *out = "(-sin(" + a + ") * (" + da + "))";
      else if (op.op == "tan") *out = "((" + da + ") / (cos(" + a + ") * cos(" + a + ")))";
      else if (op.op == "asin") *out = "((" + da + ") / sqrt(1.0f - (" + a + ") * (" + a + ")))";
      else if (op.op == "acos") *out = "(-(" + da + ") / sqrt(1.0f - (" + a + ") * (" + a + ")))";
      else if (op.op == "atan") *out = "((" + da + ") / (1.0f + (" + a + ") * (" + a + ")))";
      else if (op.op == "sinh") *out = "(cosh(" + a + ") * (" + da + "))";
      else if (op.op == "cosh") *out = "(sinh(" + a + ") * (" + da + "))";
      else if (op.op == "tanh") *out = "((" + da + ") * (1.0f - tanh(" + a + ") * tanh(" + a + ")))";
      else if (op.op == "sqrt") *out = "((" + da + ") / (2.0f * sqrt(" + a + ")))";
      else if (op.op == "inversesqrt") *out = "(-0.5f * rsqrt(" + a + ") * (" + da + ") / (" + a + "))";
      else if (op.op == "cbrt") *out = "((" + da + ") / (3.0f * cbrt(" + a + ") * cbrt(" + a + ")))";
      else if (op.op == "exp") *out = "(exp(" + a + ") * (" + da + "))";
      else if (op.op == "exp2") *out = "(exp2(" + a + ") * 0.69314718056f * (" + da + "))";
      else if (op.op == "log") *out = "((" + da + ") / (" + a + "))";
      else if (op.op == "log2") *out = "((" + da + ") / ((" + a + ") * 0.69314718056f))";
      else *out = "((" + da + ") / ((" + a + ") * 2.30258509299f))";
    } else if (op.op == "floor" || op.op == "ceil" || op.op == "round" ||
               op.op == "trunc" || op.op == "sign") {
      if (args.size() < 2) return fail(line, op_name, "malformed " + op.op);
      *out = deriv_zero(value.type);
    } else if (op.op == "degrees" || op.op == "radians") {
      if (args.size() < 2) return fail(line, op_name, "malformed " + op.op);
      std::string da;
      if (!deriv(args[1], &da)) return false;
      const char* scale = op.op == "degrees" ? "57.2957795131f" : "0.01745329252f";
      *out = "((" + da + ") * " + scale + ")";
    } else {
      return fail(line, op_name,
                  "derivative of '" + value.name + "' from op '" + op.op +
                      "' is not in the O3 differential slice");
    }

    cache[index] = *out;
    return true;
  }

  bool check_module() {
    if (options_.role != "sdf" && options_.role != "surface" &&
        options_.role != "closure" && options_.role != "pattern")
      return fail(0, "", "unsupported OSL role '" + options_.role +
                             "' (the emitter provides sdf, surface Stage A, "
                             "closure Stage B and pattern)");
    if (options_.role != "closure" && module_.closure_count > 0)
      return fail(0, "", "shader uses closures; the '" + options_.role +
                             "' role is the parameter contract and requires "
                             "closure_count == 0 (Stage B programs use the "
                             "closure role)");
    if (module_.main_function < 0)
      return fail(0, "", "shader has no main code section");
    for (const ir::Value& value : module_.values) {
      if (is_closure_type(value.type) && value.type.array_len != 0)
        return fail(0, "", "symbol '" + value.name +
                               "' is a closure array; closure arrays are not "
                               "in the Stage B closure-packet slice");
    }
    for (int index : module_.outputs) {
      const ir::Value& value = module_.values[static_cast<size_t>(index)];
      if (value.type.base == BaseType::kString)
        return fail(0, "", "output '" + value.name +
                               "' is a string; string outputs are not in the "
                               "texture-filename slice");
    }
    transport_params_.clear();
    string_params_.clear();
    for (int index : module_.params) {
      const ir::Value& value = module_.values[static_cast<size_t>(index)];
      if (is_closure_type(value.type)) {
        // A closure input parameter is one 400-byte packet in the constant
        // block. The closure role copies it by value (e.g. `Ci = Cin`); the
        // plan leaves it empty unless a shader group connects it. Other roles
        // already refused above because `closure_count` includes this
        // parameter.
        if (!is_closure()) return fail(0, "", "parameter '" + value.name +
                               "' is a closure; closure parameters are only in "
                               "the Stage B closure role");
        if (value.type.base != BaseType::kColor || value.type.array_len != 0)
          return fail(0, "", "closure parameter '" + value.name +
                                 "' must be `closure color`, got '" +
                                 type_text(value.type) + "'");
        transport_params_.push_back(index);
        continue;
      }
      if (ir::is_struct_container(module_, index)) {
        // A struct parameter is only a name for its dotted fields. Transport
        // the fields; refuse a program that uses the aggregate as a value,
        // because MSL would need a generated struct type this slice does not
        // emit.
        if (module_references_value(module_, index))
          return fail(0, "", "struct parameter '" + value.name +
                                 "' is used as a whole value; the OSL "
                                 "parameter slice transports dotted fields "
                                 "only ('" + value.name + ".<field>')");
        continue;
      }
      if (value.type.base == BaseType::kString) {
        // A string parameter is a plan-time constant, not a constant-block
        // lane. It is accepted only as a texture/environment filename; a
        // non-filename use fails by name at the operand (see arg_expr), and
        // the plan resolves the authored `param.<name>` or `.oso` default.
        if (value.type.array_len != 0)
          return fail(0, "", "string parameter '" + value.name +
                                 "' is an array; string arrays are not in the "
                                 "texture-filename slice");
        string_params_.push_back(index);
        continue;
      }
      std::string msl;
      if (!msl_type(value.type, &msl)) {
        return fail(0, "", "parameter '" + value.name + "' has type '" +
                               type_text(value.type) +
                               "', unsupported in O1 (string parameters "
                               "arrive with the O2 texture role)");
      }
      if (value.type.array_len == -1)
        return fail(0, "", "parameter '" + value.name +
                               "' is an unsized array, which has no constant "
                               "parameter-block layout");
      transport_params_.push_back(index);
    }
    if (options_.role == "closure") {
      // Standard OSL surface shaders write the global `Ci`. Older Stage B
      // fixtures declared an explicit `output closure color` parameter, so
      // accept either form; anything else is a named refusal.
      if (module_.outputs.empty()) {
        const ir::Value* ci = find_global("Ci");
        if (!ci)
          return fail(0, "", "closure role requires one `closure color` "
                             "output parameter or the global `Ci`");
        if (!is_closure_type(ci->type) || ci->type.base != BaseType::kColor ||
            ci->type.array_len != 0)
          return fail(0, "", "closure global 'Ci' must be `closure color`, got '"
                                 + type_text(ci->type) + "'");
        closure_output_ = "Ci";
        closure_global_output_ = true;
        return true;
      }
      if (module_.outputs.size() != 1)
        return fail(0, "", "closure role requires exactly one output, found " +
                               std::to_string(module_.outputs.size()) +
                               " (expected one `closure color`)");
      const ir::Value& value =
          module_.values[static_cast<size_t>(module_.outputs[0])];
      if (!is_closure_type(value.type) || value.type.base != BaseType::kColor ||
          value.type.array_len != 0)
        return fail(0, "", "closure output '" + value.name + "' must be "
                               "`closure color`, got '" +
                               type_text(value.type) + "'");
      closure_output_ = value.name;
      return true;
    }
    if (options_.role == "surface") {
      surface_slots_.clear();
      surface_mask_ = 0;
      if (module_.outputs.empty())
        return fail(0, "", "surface shader declares no Stage A Material slot "
                               "(expected albedo, roughness, f0, transmission, "
                               "emissionColor or emissionWeight)");
      for (int index : module_.outputs) {
        const ir::Value& value = module_.values[static_cast<size_t>(index)];
        if (!map_surface_output(value, index)) return false;
      }
      return true;
    }
    if (options_.role == "pattern") {
      // A pattern shader exists to produce values, so an empty output list is
      // a mistake rather than a parameter-only program. The supported output
      // set is the value subset the probe/plan can read back; everything else
      // is a named refusal instead of an opaque generated struct member.
      if (module_.outputs.empty())
        return fail(0, "", "pattern shader declares no output parameter");
      for (int index : module_.outputs) {
        const ir::Value& value = module_.values[static_cast<size_t>(index)];
        if (!is_pattern_output_type(value.type))
          return fail(0, "", "pattern output '" + value.name + "' has type '" +
                                 type_text(value.type) +
                                 "'; pattern outputs are scalar int, float, "
                                 "color, point, vector or normal");
      }
      return true;
    }
    for (int index : module_.outputs) {
      const ir::Value& value = module_.values[static_cast<size_t>(index)];
      std::string msl;
      if (!msl_type(value.type, &msl)) {
        return fail(0, "", "output '" + value.name + "' has type '" +
                               type_text(value.type) +
                               "', unsupported in O1");
      }
    }
    return true;
  }

  struct SurfaceSlot {
    int value_index = -1;
    uint32_t bit = 0;
    std::string output_name;
    std::string field;
    bool scalar_f0 = false;
  };

  // Maps one OSL output name to a closed Stage A slot. Names follow the
  // Material channel spelling, with snake_case aliases for OSL authors.
  // Unknown names are a plan error: a surface program must not believe it
  // wrote a slot the host will never read.
  bool map_surface_output(const ir::Value& value, int value_index) {
    const BaseType base = value.type.base;
    const std::string& name = value.name;
    if (value.type.array_len != 0)
      return fail(0, "", "surface output '" + name +
                             "' is an array; Stage A slots are scalar");
    uint32_t bit = 0;
    std::string field;
    bool scalar_f0 = false;
    if (name == "albedo") {
      if (base != BaseType::kColor)
        return fail(0, "", "surface output 'albedo' must be color, got '" +
                               type_text(value.type) + "'");
      bit = kOslSurfaceAlbedo;
      field = "albedo";
    } else if (name == "roughness") {
      if (base != BaseType::kFloat)
        return fail(0, "", "surface output 'roughness' must be float, got '" +
                               type_text(value.type) + "'");
      bit = kOslSurfaceRoughness;
      field = "roughness";
    } else if (name == "f0" || name == "specular" || name == "specularColor" ||
               name == "specular_color") {
      if (base == BaseType::kFloat) {
        scalar_f0 = true;
      } else if (base != BaseType::kColor) {
        return fail(0, "", "surface output '" + name +
                               "' must be color or float, got '" +
                               type_text(value.type) + "'");
      }
      bit = kOslSurfaceF0;
      field = "f0";
    } else if (name == "transmission") {
      if (base != BaseType::kFloat)
        return fail(0, "", "surface output 'transmission' must be float, got '" +
                               type_text(value.type) + "'");
      bit = kOslSurfaceTransmission;
      field = "transmission";
    } else if (name == "emissionColor" || name == "emission_color" ||
               name == "emission") {
      if (base == BaseType::kFloat) {
        bit = kOslSurfaceEmissionWeight;
        field = "emission_weight";
      } else if (base == BaseType::kColor) {
        bit = kOslSurfaceEmissionColor;
        field = "emission_color";
      } else {
        return fail(0, "", "surface output '" + name +
                               "' must be color or float, got '" +
                               type_text(value.type) + "'");
      }
    } else if (name == "emissionWeight" || name == "emission_weight") {
      if (base != BaseType::kFloat)
        return fail(0, "", "surface output '" + name +
                               "' must be float, got '" +
                               type_text(value.type) + "'");
      bit = kOslSurfaceEmissionWeight;
      field = "emission_weight";
    } else {
      return fail(0, "", "surface output '" + name +
                             "' has no Stage A Material slot (expected albedo, "
                             "roughness, f0/specular, transmission, "
                             "emissionColor or emissionWeight)");
    }
    if (surface_mask_ & bit)
      return fail(0, "", "surface output '" + name +
                             "' maps to a Stage A slot that another output "
                             "already claims");
    surface_mask_ |= bit;
    SurfaceSlot slot;
    slot.value_index = value_index;
    slot.bit = bit;
    slot.output_name = name;
    slot.field = field;
    slot.scalar_f0 = scalar_f0;
    surface_slots_.push_back(std::move(slot));
    return true;
  }

  bool is_surface() const { return options_.role == "surface"; }
  bool is_closure() const { return options_.role == "closure"; }
  bool is_pattern() const { return options_.role == "pattern"; }
  // Roles whose entry receives the shared `OslHit` payload. SDF keeps its
  // P-shaped signature.
  bool is_hit_role() const { return is_surface() || is_closure() || is_pattern(); }

  // MSL layout for the `constant` parameter block. The plan layer packs by
  // these offsets instead of duplicating the alignment rules; the manifest
  // records the same numbers (docs/design/29 §8.3).
  static int type_align(const TypeSpec& type) {
    if (type.array_len != 0) {
      TypeSpec element = type;
      element.array_len = 0;
      return type_align(element);
    }
    if (is_closure_type(type)) return 16;  // packet header + `float4` slots
    switch (type.base) {
      case BaseType::kInt:
      case BaseType::kFloat: return 4;
      case BaseType::kColor:
      case BaseType::kPoint:
      case BaseType::kVector:
      case BaseType::kNormal:
      case BaseType::kMatrix: return 16;
      default: return 4;
    }
  }

  static int type_size(const TypeSpec& type) {
    if (type.array_len > 0) {
      TypeSpec element = type;
      element.array_len = 0;
      const int stride = round_up(type_size(element), type_align(element));
      return stride * type.array_len;
    }
    if (is_closure_type(type)) return kClosurePacketBytes;
    switch (type.base) {
      case BaseType::kInt:
      case BaseType::kFloat: return 4;
      case BaseType::kColor:
      case BaseType::kPoint:
      case BaseType::kVector:
      case BaseType::kNormal: return 16;
      case BaseType::kMatrix: return 64;
      default: return 4;
    }
  }

  static int round_up(int value, int align) {
    return align > 0 ? ((value + align - 1) / align) * align : value;
  }

  struct ParamOffset {
    int offset = 0;
    int bytes = 0;
  };

  std::vector<ParamOffset> param_layout() const {
    std::vector<ParamOffset> out;
    int cursor = 0;
    for (int index : transport_params_) {
      const ir::Value& value = module_.values[static_cast<size_t>(index)];
      cursor = round_up(cursor, type_align(value.type));
      out.push_back(ParamOffset{cursor, type_size(value.type)});
      cursor += out.back().bytes;
    }
    return out;
  }

  int param_block_bytes() const {
    if (transport_params_.empty()) return 4;  // the inert `osl_pad` member
    const std::vector<ParamOffset> layout = param_layout();
    int cursor = 0;
    int align = 4;
    for (size_t i = 0; i < layout.size(); ++i) {
      cursor = layout[i].offset + layout[i].bytes;
      align = std::max(align, type_align(
                                  module_.values[static_cast<size_t>(
                                      transport_params_[i])].type));
    }
    return round_up(cursor, align);
  }

  bool is_bound_global(const std::string& name) const {
    if (name == "P") return true;
    // `Ci` is the writable Stage B output; it is bound only when the closure
    // role selected the global form (surface/SDF roles do not expose it).
    if (name == "Ci") return closure_global_output_;
    if (!is_hit_role()) return false;
    return name == "N" || name == "Ng" || name == "I" || name == "u" ||
           name == "v" || name == "time" || name == "dPdu" || name == "dPdv";
  }

  std::string name_token() const {
    return shader_hash_token(ir::hash_ir(module_));
  }

  std::string params_name() const {
    return options_.prefix + "_params_" + name_token();
  }

  std::string result_name() const {
    // Stage A has one closed result ABI shared by every surface program; the
    // transport can mirror `OslSurface` without regenerating a struct per
    // content hash. Stage B writes the shared closure packet to a device
    // buffer. SDF keeps its per-program result struct.
    if (is_surface()) return "OslSurface";
    if (is_closure()) return "OslClosurePacket";
    return options_.prefix + "_result_" + name_token();
  }

  std::string entry_name() const {
    if (is_surface())
      return options_.prefix + "_shade_" + name_token();
    return shader_internal_name(options_.prefix, options_.role,
                                ir::hash_ir(module_));
  }

  // Uniform visible-function entry used by the transport's function table.
  // Surface, closure and pattern programs share their role's call shape; SDF
  // keeps its per-program ABI.
  std::string link_entry_name() const {
    return options_.prefix + "_link_" + name_token();
  }

  // Packet helpers emitted once per Stage B program. `a.rgb` carries the
  // closure's colour: for classic diffuse/emission it is the multiplicative
  // weight colour (OSL's albedo/emission), for sheen/translucent it is the
  // constructor colour, and for microfacet it is a tint/F0. `weight` carries
  // scalar `*` factors only, so a colour weight is never collapsed to luma.
  void emit_closure_runtime(std::ostringstream* out) {
    *out << "static inline OslClosurePacket osl_closure_empty() {\n";
    *out << "  OslClosurePacket p = {};\n";
    *out << "  return p;\n";
    *out << "}\n\n";
    *out << "static inline OslClosurePacket osl_closure_add(OslClosurePacket a, OslClosurePacket b) {\n";
    *out << "  for (uint i = 0u; i < b.count; ++i) {\n";
    *out << "    if (a.count < " << kClosureSlots << "u) {\n";
    *out << "      a.slots[a.count] = b.slots[i];\n";
    *out << "      a.count += 1u;\n";
    *out << "    } else {\n";
    *out << "      a.overflow += 1u;\n";
    *out << "    }\n";
    *out << "  }\n";
    *out << "  return a;\n";
    *out << "}\n\n";
    *out << "static inline OslClosurePacket osl_closure_scale(OslClosurePacket a, float w) {\n";
    *out << "  for (uint i = 0u; i < a.count; ++i) a.slots[i].weight *= w;\n";
    *out << "  return a;\n";
    *out << "}\n\n";
    *out << "static inline OslClosurePacket osl_closure_tint(OslClosurePacket a, float3 c) {\n";
    *out << "  for (uint i = 0u; i < a.count; ++i) {\n";
    *out << "    a.slots[i].a.x *= c.x;\n";
    *out << "    a.slots[i].a.y *= c.y;\n";
    *out << "    a.slots[i].a.z *= c.z;\n";
    *out << "  }\n";
    *out << "  return a;\n";
    *out << "}\n\n";
    *out << "static inline OslClosurePacket osl_closure_divide(OslClosurePacket a, float w) {\n";
    *out << "  for (uint i = 0u; i < a.count; ++i) a.slots[i].weight /= w;\n";
    *out << "  return a;\n";
    *out << "}\n\n";
    *out << "static inline OslClosurePacket osl_closure_divide_color(OslClosurePacket a, float3 c) {\n";
    *out << "  for (uint i = 0u; i < a.count; ++i) {\n";
    *out << "    a.slots[i].a.x /= c.x;\n";
    *out << "    a.slots[i].a.y /= c.y;\n";
    *out << "    a.slots[i].a.z /= c.z;\n";
    *out << "  }\n";
    *out << "  return a;\n";
    *out << "}\n\n";
    // B2b13: the anisotropic tangent azimuth rides in `slot.a.w`. The 400-byte
    // packet has no third lane, and the tangent only needs one angle once the
    // frame is fixed: the hit's UV tangent when it has one, the Duff frame
    // otherwise. The transport rebuilds the identical frame from the same hit
    // normal and world-space dPdu.
    *out << "static inline void osl_closure_aniso_frame(float3 n_in, float3 dPdu, thread float3 &t, thread float3 &b) {\n";
    *out << "  const float3 n = normalize(n_in);\n";
    *out << "  const float3 x = dPdu - n * dot(n, dPdu);\n";
    *out << "  const float xl = length(x);\n";
    *out << "  if (xl > 1e-12f) {\n";
    *out << "    t = x * (1.0f / xl);\n";
    *out << "    b = cross(n, t);\n";
    *out << "    return;\n";
    *out << "  }\n";
    *out << "  const float sign = n.z >= 0.0f ? 1.0f : -1.0f;\n";
    *out << "  const float a = -1.0f / (sign + n.z);\n";
    *out << "  const float c = n.x * n.y * a;\n";
    *out << "  t = float3(1.0f + sign * n.x * n.x * a, sign * c, -sign * n.x);\n";
    *out << "  b = float3(c, sign + n.y * n.y * a, -n.y);\n";
    *out << "}\n\n";
    *out << "static inline float osl_closure_aniso_angle(float3 n_in, float3 u_in, float3 dPdu) {\n";
    *out << "  const float3 n = normalize(n_in);\n";
    *out << "  const float3 u = u_in - n * dot(u_in, n);\n";
    *out << "  const float ul = length(u);\n";
    *out << "  if (!(ul > 1e-12f)) return 0.0f;\n";
    // Initialize the frame outputs: Metal's pipeline compiler (the linked
    // function path) crashes on an early return that leaves a `thread`
    // reference output unwritten. The values are dead on that path, but the
    // initializer keeps the compiler out of that hole.
    *out << "  float3 t = float3(0.0f);\n";
    *out << "  float3 b = float3(0.0f);\n";
    *out << "  osl_closure_aniso_frame(n, dPdu, t, b);\n";
    *out << "  const float3 un = u * (1.0f / ul);\n";
    *out << "  return atan2(dot(un, b), dot(un, t));\n";
    *out << "}\n\n";
  }

  bool emit_structs(std::ostringstream* out) {
    if (is_hit_role()) {
      // Shared Stage A/B/pattern hit ABI (design/29 §5.1/§5.2): the hit
      // payload the transport already has.
      *out << "struct OslHit {\n";
      *out << "  float3 P;\n";
      *out << "  float3 N;\n";
      *out << "  float3 Ng;\n";
      *out << "  float3 I;\n";
      *out << "  float u;\n";
      *out << "  float v;\n";
      *out << "  float time;\n";
      // O3 differential block (design/29 §3.1). The transport approximates the
      // screen-x/screen-y footprint from the triangle UV frame and the primary
      // ray cone; zero means no differential is available for this hit.
      *out << "  float3 dPdx;\n";
      *out << "  float3 dPdy;\n";
      *out << "  float dudx;\n";
      *out << "  float dudy;\n";
      *out << "  float dvdx;\n";
      *out << "  float dvdy;\n";
      // O3b geometric tangents (design/29 §3.1): object-space dP/du and dP/dv.
      // Zero when the hit has no UV parameterization.
      *out << "  float3 dPdu;\n";
      *out << "  float3 dPdv;\n";
      // O4 ray-type bit mask (OSL `raytype`). The transport sets the camera
      // bit for primary rays; secondary ray types are a later service slice,
      // so `raytype()` names other than "camera" are refused at emit time.
      *out << "  uint raytype;\n";
      // O2 named-space projections: world→object and world→camera affine rows
      // in `Mat3x4` layout (row j maps output coordinate j, `w` is the
      // translation). Analytic shapes carry identity object rows; camera rows
      // come from the frame.
      *out << "  float4 w2o0;\n";
      *out << "  float4 w2o1;\n";
      *out << "  float4 w2o2;\n";
      *out << "  float4 w2c0;\n";
      *out << "  float4 w2c1;\n";
      *out << "  float4 w2c2;\n";
      *out << "};\n\n";
    }
    if (is_surface()) {
      *out << "struct OslSurface {\n";
      *out << "  uint mask;\n";
      *out << "  float3 albedo;\n";
      *out << "  float roughness;\n";
      *out << "  float3 f0;\n";
      *out << "  float transmission;\n";
      *out << "  float3 emission_color;\n";
      *out << "  float emission_weight;\n";
      *out << "};\n\n";
    }
    if (is_closure()) {
      // Stage B closure packet (docs/design/29 §5.2). `float4` members force
      // 16-byte alignment; the header's `overflow` records dropped lobes
      // instead of silently truncating them.
      *out << "struct OslClosureSlot {\n";
      *out << "  uint type;\n";
      *out << "  uint flags;\n";
      *out << "  float weight;\n";
      *out << "  uint pad;\n";
      *out << "  float4 a;\n";
      *out << "  float4 b;\n";
      *out << "};\n\n";
      *out << "struct OslClosurePacket {\n";
      *out << "  uint count;\n";
      *out << "  uint overflow;\n";
      *out << "  uint pad[2];\n";
      *out << "  OslClosureSlot slots[" << kClosureSlots << "];\n";
      *out << "};\n\n";
      emit_closure_runtime(out);
    }

    *out << "struct " << params_name() << " {\n";
    if (transport_params_.empty()) {
      // MSL rejects an empty struct; the padding member is ABI-inert and
      // keeps a parameterless program bindable.
      *out << "  int osl_pad;\n";
    }
    for (int index : transport_params_) {
      const ir::Value& value = module_.values[static_cast<size_t>(index)];
      std::string msl;
      msl_type(value.type, &msl);
      if (value.type.array_len > 0)
        *out << "  " << msl << ' ' << mangle(value.name) << '['
             << value.type.array_len << "];\n";
      else
        *out << "  " << msl << ' ' << mangle(value.name) << ";\n";
    }
    *out << "};\n\n";

    if (is_surface() || is_closure()) return true;

    *out << "struct " << result_name() << " {\n";
    for (int index : module_.outputs) {
      const ir::Value& value = module_.values[static_cast<size_t>(index)];
      std::string msl;
      msl_type(value.type, &msl);
      if (value.type.array_len > 0)
        *out << "  " << msl << ' ' << mangle(value.name) << '['
             << value.type.array_len << "];\n";
      else
        *out << "  " << msl << ' ' << mangle(value.name) << ";\n";
    }
    *out << "};\n\n";
    return true;
  }

  bool emit_entry(std::ostringstream* out) {
    const ir::Function& main = module_.functions[static_cast<size_t>(module_.main_function)];

    // Emit the body first: texture lookups discover the image-binding table,
    // and the typed entry signature needs one parameter per unique binding.
    std::ostringstream body;
    if (!emit_declarations(&body)) return false;
    if (!emit_stmts(&body, main.body, 1, loop_context(), inline_context())) return false;

    if (!textures_.empty() && !is_hit_role())
      return fail(0, "", "texture lookups are only in the hit-payload runtimes "
                         "(surface Stage A, closure Stage B and pattern)");

    if (!textures_.empty()) *out << msl_texture_runtime() << "\n";

    // The closure typed entry is `noinline`: Metal's AGX pipeline compiler
    // segfaults (MTLCompilerService SIGSEGV, reported as
    // XPC_ERROR_CONNECTION_INTERRUPTED) when a probe kernel inlines a closure
    // body that stores runtime packet lanes. Keeping the body out of line
    // compiles it as the linked function the dispatch path already links.
    *out << (is_closure() ? "[[visible]] __attribute__((noinline)) "
                          : "[[visible]] ")
         << (is_closure() ? std::string("void") : result_name())
         << ' ' << entry_name() << '(';
    *out << "constant " << params_name() << " &params";
    if (is_hit_role()) {
      *out << ", OslHit hit";
      if (is_closure()) *out << ", device OslClosurePacket *osl_out";
      for (size_t i = 0; i < textures_.size(); ++i)
        *out << ", " << texture_msl_type(textures_[i].kind) << ' '
             << texture_param_name(i);
      // O2 debug ring: present on every hit-role signature so a role's
      // visible-function table stays uniform. `printf` records site ids and raw
      // scalar slots; nothing writes stdout.
      *out << ", device OslPrintRing *osl_print_ring";
    } else {
      const ir::Value* p_global = find_global("P");
      if (p_global) *out << ", float3 " << mangle(options_.prefix + "_P");
    }
    *out << ") {\n";
    *out << body.str();
    *out << "}\n";
    artifact_->link_entry.clear();
    if (is_surface() || is_closure() || is_pattern()) {
      // Transport dispatch ABI (design/29 §5.5): every program of a role
      // exports the same visible-function signature so one
      // MTLVisibleFunctionTable can carry the whole plan program set. The
      // typed entry above stays visible for the probe and direct calls; the
      // linked PSO must link both. The pattern role shares the surface
      // signature: its result struct is per program, but the caller already
      // knows the concrete struct from the artifact/manifest.
      //
      // A textured program takes its images from a nested argument buffer: the
      // transport passes a pointer to the program's table and the wrapper
      // forwards the typed handles in entry-parameter order. Untextured
      // programs ignore the pointer, so the signature is uniform. The member
      // ids/order must match `OslTextureTable` in src/gpu/kernels.metal.
      *out << "\n// Stage A/B texture transport table (docs/design/29 §5.5).\n";
      *out << "struct OslTextureTable {\n";
      *out << "  array<texture2d<float>, " << kMaxTextures
           << "> tex2d [[id(0)]];\n";
      *out << "  array<texture3d<float>, " << kMaxTextures << "> tex3d [[id("
           << kMaxTextures << ")]];\n";
      *out << "};\n";
      *out << "\n[[visible]] "
           << (is_closure() ? std::string("void") : result_name()) << ' '
           << link_entry_name()
           << "(constant void *params, OslHit hit, "
           << (is_closure() ? "device OslClosurePacket *out, " : "")
           << "constant OslTextureTable *textures, "
           << "device OslPrintRing *print_ring) {\n";
      if (is_closure()) {
        *out << "  " << entry_name() << "(*(constant " << params_name()
             << " *)params, hit, out";
      } else {
        *out << "  return " << entry_name() << "(*(constant " << params_name()
             << " *)params, hit";
      }
      for (size_t i = 0; i < textures_.size(); ++i) {
        *out << ", textures->"
             << (textures_[i].kind == 1 ? "tex3d" : "tex2d") << '[' << i
             << ']';
      }
      *out << ", print_ring);\n";
      if (is_closure()) *out << "  return;\n";
      *out << "}\n";
      artifact_->link_entry = link_entry_name();
    }
    artifact_->entry_name = entry_name();
    artifact_->params_struct = params_name();
    artifact_->result_struct = result_name();
    return true;
  }

  static std::string texture_msl_type(int kind) {
    return kind == 1 ? "texture3d<float>" : "texture2d<float>";
  }

  static std::string texture_param_name(size_t index) {
    return "osl_tex" + std::to_string(index);
  }

  // Returns the entry-parameter index for this binding, or -1 when the cap is
  // already reached. Identical name/param/kind/wrap/srgb reuse one parameter.
  // Two different string parameters are distinct even when they happen to
  // resolve to the same file: the emitter is value-independent, and the plan
  // may later author different paths through them.
  int find_or_add_texture(const std::string& name, const std::string& param,
                          int kind, int wrap, int srgb) {
    for (size_t i = 0; i < textures_.size(); ++i) {
      const MslTexture& existing = textures_[i];
      if (existing.name == name && existing.param == param &&
          existing.kind == kind && existing.wrap == wrap &&
          existing.srgb == srgb)
        return int(i);
    }
    if (int(textures_.size()) >= kMaxTextures) return -1;
    MslTexture texture;
    texture.name = name;
    texture.param = param;
    texture.kind = kind;
    texture.wrap = wrap;
    texture.srgb = srgb;
    textures_.push_back(std::move(texture));
    return int(textures_.size()) - 1;
  }

  const ir::Value* find_global(const std::string& name) const {
    for (int index : module_.globals) {
      const ir::Value& value = module_.values[static_cast<size_t>(index)];
      if (value.name == name) return &value;
    }
    return nullptr;
  }

  bool emit_declarations(std::ostringstream* out) {
    for (size_t i = 0; i < module_.values.size(); ++i) {
      const ir::Value& value = module_.values[i];
      if (value.is_constant) {
        if (value.type.base == BaseType::kString || value.type.array_len != 0)
          continue;  // string constants are compile-time names; arrays unsupported
        std::string init;
        if (!constant_expression(value, &init)) continue;
        std::string msl;
        if (!msl_type(value.type, &msl)) continue;
        *out << "  const " << msl << ' ' << mangle(value.name) << " = " << init
             << ";\n";
        continue;
      }

      if (value.is_input_param) {
        if (ir::is_struct_container(module_, static_cast<int>(i))) continue;
        if (value.type.base == BaseType::kString)
          continue;  // plan-time filename; no MSL declaration or block lane
        std::string msl;
        msl_type(value.type, &msl);
        if (value.type.array_len > 0) {
          *out << "  " << msl << ' ' << mangle(value.name) << '['
               << value.type.array_len << "] = {";
          for (int e = 0; e < value.type.array_len; ++e) {
            if (e) *out << ", ";
            *out << "params." << mangle(value.name) << '[' << e << ']';
          }
          *out << "};\n";
        } else if (is_vector_like(value.type.base)) {
          // Point/vector/normal/color params are float3 in MSL; the transport
          // fills the same three floats.
          *out << "  const " << msl << ' ' << mangle(value.name)
               << " = params." << mangle(value.name) << ";\n";
        } else {
          *out << "  const " << msl << ' ' << mangle(value.name)
               << " = params." << mangle(value.name) << ";\n";
        }
        continue;
      }

      if (value.is_output_param) {
        std::string msl;
        msl_type(value.type, &msl);
        *out << "  " << msl << ' ' << mangle(value.name) << " = "
             << zero_value(value.type) << ";\n";
        continue;
      }

      if (value.is_global) {
        if (closure_global_output_ && value.name == "Ci") {
          // `Ci` is the shader's writable closure output, not a bound input.
          *out << "  OslClosurePacket " << mangle(value.name)
               << " = OslClosurePacket{};\n";
        } else if (value.name == "P")
          *out << "  const float3 P = "
               << (is_hit_role() ? "hit.P"
                                 : mangle(options_.prefix + "_P"))
               << ";\n";
        else if (is_hit_role()) {
          if (value.name == "N" || value.name == "Ng" || value.name == "I" ||
              value.name == "dPdu" || value.name == "dPdv")
            *out << "  const float3 " << mangle(value.name) << " = hit."
                 << mangle(value.name) << ";\n";
          else if (value.name == "u" || value.name == "v" ||
                   value.name == "time")
            *out << "  const float " << mangle(value.name) << " = hit."
                 << mangle(value.name) << ";\n";
        }
        continue;
      }

      std::string msl;
      if (!msl_type(value.type, &msl)) continue;
      if (value.type.array_len > 0)
        // OSL zero-initializes locals; MSL leaves an array member without an
        // initializer uninitialized, so spell the empty initializer.
        *out << "  " << msl << ' ' << mangle(value.name) << '['
             << value.type.array_len << "] = {};\n";
      else
        *out << "  " << msl << ' ' << mangle(value.name) << " = "
             << zero_value(value.type) << ";\n";
    }
    return true;
  }

  std::string zero_value(const TypeSpec& type) const {
    if (is_closure_type(type)) return "OslClosurePacket{}";
    switch (type.base) {
      case BaseType::kInt: return "0";
      case BaseType::kFloat: return "0.0f";
      case BaseType::kColor:
      case BaseType::kPoint:
      case BaseType::kVector:
      case BaseType::kNormal: return "float3(0.0f)";
      case BaseType::kMatrix: return "float4x4(0.0f)";
      default: return "{}";
    }
  }

  bool constant_expression(const ir::Value& value, std::string* out) const {
    if (is_closure_type(value.type)) return false;
    const auto& defaults = value.defaults;
    switch (value.type.base) {
      case BaseType::kInt:
        if (defaults.size() == 1) {
          *out = defaults[0].text;
          return true;
        }
        return false;
      case BaseType::kFloat:
        if (defaults.size() == 1) {
          *out = float_literal(defaults[0].text);
          return true;
        }
        return false;
      case BaseType::kColor:
      case BaseType::kPoint:
      case BaseType::kVector:
      case BaseType::kNormal:
        if (defaults.size() == 3) {
          *out = "float3(" + float_literal(defaults[0].text) + ", " +
                 float_literal(defaults[1].text) + ", " +
                 float_literal(defaults[2].text) + ")";
          return true;
        }
        if (defaults.size() == 1) {
          *out = "float3(" + float_literal(defaults[0].text) + ")";
          return true;
        }
        return false;
      case BaseType::kMatrix:
        if (defaults.size() == 16) {
          *out = "float4x4(";
          for (int row = 0; row < 4; ++row) {
            if (row) *out += ", ";
            *out += "float4(";
            for (int col = 0; col < 4; ++col) {
              if (col) *out += ", ";
              *out += float_literal(defaults[static_cast<size_t>(row * 4 + col)].text);
            }
            *out += ")";
          }
          *out += ")";
          return true;
        }
        return false;
      default:
        return false;
    }
  }

  bool arg_expr(const ir::Value& value, std::string* out, int line,
                const std::string& op) {
    if (value.is_constant && value.type.base == BaseType::kString)
      return fail(line, op, "string operand '" + value.name +
                                "' is not available to the O1 runtime");
    if (value.is_input_param && value.type.base == BaseType::kString)
      return fail(line, op,
                  "string parameter '" + value.name +
                      "' is only usable as a texture/environment filename "
                      "in this slice");
    if (value.is_global && !is_bound_global(value.name))
      return fail(line, op, "global '" + value.name +
                                "' is not bound by the " + options_.role +
                                " entry point");
    std::string msl;
    if (!msl_type(value.type, &msl))
      return fail(line, op, "operand '" + value.name + "' has unsupported type '" +
                                type_text(value.type) + "'");
    *out = mangle(value.name);
    return true;
  }

  bool arg_expr(const ir::Module&, int index, std::string* out, int line,
                const std::string& op) {
    if (index < 0 || index >= static_cast<int>(module_.values.size()))
      return fail(line, op, "operand index is out of range");
    return arg_expr(module_.values[static_cast<size_t>(index)], out, line, op);
  }

  std::string float_arg(const ir::Module& module, int index) const {
    const ir::Value& value = module.values[static_cast<size_t>(index)];
    if (value.type.base == BaseType::kInt)
      return "float(" + mangle(value.name) + ")";
    return mangle(value.name);
  }

  struct LoopContext {
    std::string break_flag;
    bool active = false;
  };

  // An inlined OSL function body is emitted as `do { ... } while (0)`. Its
  // `return` writes the destination local first (oslc substitutes the result
  // variable), so the op only has to leave the inline body early. A named flag
  // plus `break` does that without a `goto`, and a loop that contains the
  // return propagates the flag after its own body.
  struct InlineContext {
    std::string return_flag;
    bool active = false;
  };

  LoopContext loop_context() const { return LoopContext(); }
  InlineContext inline_context() const { return InlineContext(); }

  bool emit_stmts(std::ostringstream* out, const std::vector<ir::Stmt>& stmts,
                  int indent, LoopContext loop, InlineContext inline_ctx) {
    const std::string pad(static_cast<size_t>(indent) * 2, ' ');
    for (const ir::Stmt& stmt : stmts) {
      switch (stmt.kind) {
        case ir::Stmt::Kind::kOp:
          if (!emit_op(out, stmt.op, indent)) return false;
          break;
        case ir::Stmt::Kind::kIf: {
          std::string cond;
          if (!arg_expr(module_, stmt.cond, &cond, 0, "if")) return false;
          *out << pad << "if ((" << cond << ") != 0) {\n";
          if (!emit_stmts(out, stmt.then_body, indent + 1, loop, inline_ctx))
            return false;
          *out << pad << "}";
          if (!stmt.else_body.empty()) {
            *out << " else {\n";
            if (!emit_stmts(out, stmt.else_body, indent + 1, loop, inline_ctx))
              return false;
            *out << pad << "}";
          }
          *out << '\n';
          break;
        }
        case ir::Stmt::Kind::kLoop:
          if (!emit_loop(out, stmt, indent, inline_ctx)) return false;
          break;
        case ir::Stmt::Kind::kInline: {
          InlineContext nested;
          nested.active = true;
          nested.return_flag =
              "osl_fnret_" + std::to_string(next_inline_id_++);
          *out << pad << "bool " << nested.return_flag << " = false;\n";
          *out << pad << "do {\n";
          if (!emit_stmts(out, stmt.inline_body, indent + 1, loop, nested))
            return false;
          *out << pad << "} while (0);\n";
          break;
        }
        case ir::Stmt::Kind::kBreak:
          if (!loop.active)
            return fail(0, "break", "break outside a loop");
          *out << pad << loop.break_flag << " = true;\n";
          *out << pad << "break;\n";
          break;
        case ir::Stmt::Kind::kContinue:
          if (!loop.active)
            return fail(0, "continue", "continue outside a loop");
          // The enclosing do{ }while(0) exits the body; the loop then runs its
          // iterator (for/while) or condition (do-while).
          *out << pad << "break;\n";
          break;
        case ir::Stmt::Kind::kReturn:
          if (inline_ctx.active) {
            *out << pad << inline_ctx.return_flag << " = true;\n";
            *out << pad << "break;\n";
            break;
          }
          emit_return(out, indent);
          break;
        case ir::Stmt::Kind::kEnd:
          if (!inline_ctx.active) emit_return(out, indent);
          break;
      }
      // A return inside a nested loop leaves that loop first; stop the rest of
      // the inline body once it surfaces here.
      if (inline_ctx.active)
        *out << pad << "if (" << inline_ctx.return_flag << ") break;\n";
    }
    return true;
  }

  void emit_return(std::ostringstream* out, int indent) {
    const std::string pad(static_cast<size_t>(indent) * 2, ' ');
    if (is_surface()) {
      // Stage A result: the fixed slot struct plus a compile-time presence
      // mask. Unclaimed slots keep whatever the authored Material had.
      *out << pad << "OslSurface result = {};\n";
      *out << pad << "result.mask = " << surface_mask_ << "u;\n";
      for (const SurfaceSlot& slot : surface_slots_) {
        const ir::Value& value =
            module_.values[static_cast<size_t>(slot.value_index)];
        *out << pad << "result." << slot.field << " = "
             << (slot.scalar_f0 ? "float3(" + mangle(value.name) + ")"
                                : mangle(value.name))
             << ";\n";
      }
      *out << pad << "return result;\n";
      return;
    }
    if (is_closure()) {
      // Stage B writes the packet to the device buffer instead of returning a
      // 400-byte aggregate through the linked-function ABI. `closure_output_`
      // is either the explicit output parameter or the `Ci` global.
      *out << pad << "*osl_out = " << mangle(closure_output_) << ";\n";
      *out << pad << "return;\n";
      return;
    }
    if (module_.outputs.empty()) {
      *out << pad << "return;\n";
      return;
    }
    *out << pad << result_name() << " result;\n";
    for (int index : module_.outputs) {
      const ir::Value& value = module_.values[static_cast<size_t>(index)];
      *out << pad << "result." << mangle(value.name) << " = "
           << mangle(value.name) << ";\n";
    }
    *out << pad << "return result;\n";
  }

  bool emit_loop(std::ostringstream* out, const ir::Stmt& stmt, int indent,
                 InlineContext inline_ctx) {
    const std::string pad(static_cast<size_t>(indent) * 2, ' ');
    const std::string brk = "osl_break_" + std::to_string(next_loop_id_++);
    LoopContext inner;
    inner.break_flag = brk;
    inner.active = true;

    *out << pad << "{\n";
    *out << pad << "  bool " << brk << " = false;\n";
    if (stmt.loop_kind != ir::LoopKind::kDoWhile) {
      if (!emit_stmts(out, stmt.init, indent + 1, inner, inline_ctx))
        return false;
    }
    *out << pad << "  while (true) {\n";
    if (stmt.loop_kind == ir::LoopKind::kDoWhile) {
      *out << pad << "    " << brk << " = false;\n";
      *out << pad << "    do {\n";
      if (!emit_stmts(out, stmt.body, indent + 3, inner, inline_ctx))
        return false;
      *out << pad << "    } while (0);\n";
      *out << pad << "    if (" << brk << ") break;\n";
      if (inline_ctx.active)
        *out << pad << "    if (" << inline_ctx.return_flag << ") break;\n";
      if (!emit_stmts(out, stmt.iter, indent + 2, inner, inline_ctx))
        return false;
      if (!emit_stmts(out, stmt.cond_body, indent + 2, inner, inline_ctx))
        return false;
      std::string cond;
      if (!arg_expr(module_, stmt.cond, &cond, 0, "loop")) return false;
      *out << pad << "    if ((" << cond << ") == 0) break;\n";
      *out << pad << "  }\n";
    } else {
      if (!emit_stmts(out, stmt.cond_body, indent + 2, inner, inline_ctx))
        return false;
      std::string cond;
      if (!arg_expr(module_, stmt.cond, &cond, 0, "loop")) return false;
      *out << pad << "    if ((" << cond << ") == 0) break;\n";
      *out << pad << "    " << brk << " = false;\n";
      *out << pad << "    do {\n";
      if (!emit_stmts(out, stmt.body, indent + 3, inner, inline_ctx))
        return false;
      *out << pad << "    } while (0);\n";
      *out << pad << "    if (" << brk << ") break;\n";
      if (inline_ctx.active)
        *out << pad << "    if (" << inline_ctx.return_flag << ") break;\n";
      if (!emit_stmts(out, stmt.iter, indent + 2, inner, inline_ctx))
        return false;
      *out << pad << "  }\n";
    }
    *out << pad << "}\n";
    return true;
  }

  bool require_args(const ir::Op& op, size_t minimum, size_t maximum) {
    if (op.args.size() < minimum || op.args.size() > maximum) {
      return fail(op.line, op.op,
                  "expected " + std::to_string(minimum) +
                      (minimum == maximum ? "" : ".." + std::to_string(maximum)) +
                      " operands, got " + std::to_string(op.args.size()));
    }
    return true;
  }

  bool string_constant_text(int value_index, std::string* out) const {
    if (value_index < 0 || value_index >= static_cast<int>(module_.values.size()))
      return false;
    const ir::Value& value = module_.values[static_cast<size_t>(value_index)];
    if (value.type.base != BaseType::kString || !value.is_constant ||
        value.defaults.size() != 1 ||
        value.defaults[0].kind != DefaultValue::Kind::kString)
      return false;
    *out = value.defaults[0].text;
    return true;
  }

  // A texture filename may name one of the shader's scalar string input
  // parameters. The plan resolves the authored value (or the `.oso` default);
  // only a parameter in `module_.params` qualifies, not a string struct field
  // or local.
  bool string_param_name(int value_index, std::string* out) const {
    if (value_index < 0 || value_index >= static_cast<int>(module_.values.size()))
      return false;
    bool is_param = false;
    for (int index : string_params_) {
      if (index == value_index) {
        is_param = true;
        break;
      }
    }
    if (!is_param) return false;
    const ir::Value& value = module_.values[static_cast<size_t>(value_index)];
    if (value.type.base != BaseType::kString || value.type.array_len != 0 ||
        !value.is_input_param)
      return false;
    *out = value.name;
    return true;
  }

  // O2 noise family. The emitter resolves the optional noise-type string at
  // compile time, folds the dimension and periodicity, and emits one runtime
  // call. Unsupported families are named, never simplified (design/29 §9).
  bool emit_noise(std::ostringstream* out, const ir::Op& op,
                  const std::string& name, const std::string& pad) {
    if (name == "simplexnoise" || name == "usimplexnoise")
      return fail(op.line, name, "simplex noise is not in the O2 slice");
    if (name == "genericnoise" || name == "genericpnoise")
      return fail(op.line, name,
                  "a non-constant noise type is not in the O2 slice "
                  "(generic noise)");

    // `gabornoise`/`gaborpnoise` are the direct opcode forms some older OSL
    // releases emit; the pinned 1.15.3.0 compiler folds them into
    // `noise("gabor", ...)`. Both spellings share the coordinate/option layout,
    // so they lower through the same path once the leading type string is
    // absent.
    const bool gabor_op = name == "gabornoise" || name == "gaborpnoise";

    int kind = 0;
    bool periodic = false;
    bool accepts_name = false;
    if (name == "noise") {
      kind = 0;
      accepts_name = true;
    } else if (name == "pnoise") {
      kind = 0;
      periodic = true;
      accepts_name = true;
    } else if (name == "snoise") {
      kind = 1;
    } else if (name == "psnoise") {
      kind = 1;
      periodic = true;
    } else if (name == "cellnoise") {
      kind = 2;
    } else if (name == "pcellnoise") {
      kind = 2;
      periodic = true;
    } else if (name == "hashnoise") {
      kind = 3;
    } else if (name == "phashnoise") {
      kind = 3;
      periodic = true;
    } else if (gabor_op) {
      periodic = name == "gaborpnoise";
    } else {
      return fail(op.line, name, "internal: not a noise opcode");
    }

    if (op.args.empty()) return fail(op.line, name, "missing destination");
    const ir::Value& dest = module_.values[static_cast<size_t>(op.args[0])];
    const bool vector_result = is_triple(dest.type);
    if (!vector_result && dest.type.base != BaseType::kFloat)
      return fail(op.line, name, "noise result type '" + type_text(dest.type) +
                                     "' is unsupported");
    std::string dst;
    if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;

    size_t next = 1;
    bool gabor = gabor_op;
    if (next < op.args.size() &&
        module_.values[static_cast<size_t>(op.args[next])].type.base ==
            BaseType::kString) {
      if (!accepts_name)
        return fail(op.line, name, "the '" + name +
                                       "' opcode does not take a noise-type "
                                       "name");
      std::string kind_name;
      if (!string_constant_text(op.args[next], &kind_name))
        return fail(op.line, name,
                    "the noise type must be a compile-time string constant "
                    "(generic noise is not in the O2 slice)");
      if (kind_name == "simplex" || kind_name == "usimplex")
        return fail(op.line, name, "simplex noise is not in the O2 slice");
      if (kind_name == "gabor")
        gabor = true;
      else if (kind_name == "perlin" || kind_name == "snoise" ||
               kind_name == "psnoise")
        kind = 1;
      else if (kind_name == "uperlin" || kind_name == "noise" ||
               kind_name == "pnoise")
        kind = 0;
      else if (kind_name == "cell" || kind_name == "cellnoise")
        kind = 2;
      else if (kind_name == "hash" || kind_name == "hashnoise")
        kind = 3;
      else
        return fail(op.line, name,
                    "unknown noise type \"" + kind_name + "\"");
      ++next;
    }

    if (gabor)
      return emit_gabor(out, op, name, next, periodic, vector_result, dst, pad);

    const auto& args = op.args;
    auto type_at = [&](size_t i) -> const TypeSpec& {
      return module_.values[static_cast<size_t>(args[i])].type;
    };
    auto is_float_at = [&](size_t i) {
      return i < args.size() && type_at(i).base == BaseType::kFloat;
    };
    auto is_triple_at = [&](size_t i) {
      return i < args.size() && is_triple(type_at(i));
    };

    std::string coords;
    std::string periods = "float4(0.0f)";
    int dim = 0;

    if (next >= args.size())
      return fail(op.line, name, "missing coordinate operand");

    std::string first;
    if (!arg_expr(module_, args[next], &first, op.line, name)) return false;
    const size_t remaining = args.size() - (next + 1);

    if (!periodic) {
      if (is_triple_at(next)) {
        if (remaining == 0) {
          dim = 3;
          coords = "float4(" + first + ", 0.0f)";
        } else if (remaining == 1 && is_float_at(next + 1)) {
          std::string t;
          if (!arg_expr(module_, args[next + 1], &t, op.line, name))
            return false;
          dim = 4;
          coords = "float4(" + first + ", " + t + ")";
        } else {
          return fail(op.line, name,
                      "a point noise call expects (P) or (P, t)");
        }
      } else if (type_at(next).base == BaseType::kFloat) {
        if (remaining == 0) {
          dim = 1;
          coords = "float4(" + first + ", 0.0f, 0.0f, 0.0f)";
        } else if (remaining == 1 && is_float_at(next + 1)) {
          std::string y;
          if (!arg_expr(module_, args[next + 1], &y, op.line, name))
            return false;
          dim = 2;
          coords = "float4(" + first + ", " + y + ", 0.0f, 0.0f)";
        } else {
          return fail(op.line, name,
                      "a scalar noise call expects (x) or (x, y)");
        }
      } else {
        return fail(op.line, name,
                    "noise coordinate type '" + type_text(type_at(next)) +
                        "' is unsupported");
      }
    } else {
      if (is_triple_at(next)) {
        if (remaining == 1 && is_triple_at(next + 1)) {
          std::string pp;
          if (!arg_expr(module_, args[next + 1], &pp, op.line, name))
            return false;
          dim = 3;
          coords = "float4(" + first + ", 0.0f)";
          periods = "float4(" + pp + ", 0.0f)";
        } else if (remaining == 3 && is_float_at(next + 1) &&
                   is_triple_at(next + 2) && is_float_at(next + 3)) {
          std::string t, pp, pt;
          if (!arg_expr(module_, args[next + 1], &t, op.line, name))
            return false;
          if (!arg_expr(module_, args[next + 2], &pp, op.line, name))
            return false;
          if (!arg_expr(module_, args[next + 3], &pt, op.line, name))
            return false;
          dim = 4;
          coords = "float4(" + first + ", " + t + ")";
          periods = "float4(" + pp + ", " + pt + ")";
        } else {
          return fail(op.line, name,
                      "a periodic point noise call expects (P, Pperiod) or "
                      "(P, t, Pperiod, tperiod)");
        }
      } else if (type_at(next).base == BaseType::kFloat) {
        if (remaining == 1 && is_float_at(next + 1)) {
          std::string px;
          if (!arg_expr(module_, args[next + 1], &px, op.line, name))
            return false;
          dim = 1;
          coords = "float4(" + first + ", 0.0f, 0.0f, 0.0f)";
          periods = "float4(" + px + ", 0.0f, 0.0f, 0.0f)";
        } else if (remaining == 3 && is_float_at(next + 1) &&
                   is_float_at(next + 2) && is_float_at(next + 3)) {
          std::string y, px, py;
          if (!arg_expr(module_, args[next + 1], &y, op.line, name))
            return false;
          if (!arg_expr(module_, args[next + 2], &px, op.line, name))
            return false;
          if (!arg_expr(module_, args[next + 3], &py, op.line, name))
            return false;
          dim = 2;
          coords = "float4(" + first + ", " + y + ", 0.0f, 0.0f)";
          periods = "float4(" + px + ", " + py + ", 0.0f, 0.0f)";
        } else {
          return fail(op.line, name,
                      "a periodic scalar noise call expects (x, xperiod) or "
                      "(x, y, xperiod, yperiod)");
        }
      } else {
        return fail(op.line, name,
                    "noise coordinate type '" + type_text(type_at(next)) +
                        "' is unsupported");
      }
    }

    *out << pad << dst << " = "
         << (vector_result ? "osl_noise_v" : "osl_noise_f") << '(' << kind
         << ", " << dim << ", " << coords << ", " << periods << ", "
         << (periodic ? 1 : 0) << ");\n";
    return true;
  }

  // Gabor (`noise("gabor", ...)` / `pnoise("gabor", ...)`). OSL's gabor always
  // evaluates in 3D: 1D/2D map to Vec3(x[, y]) and the 4D form deliberately
  // ignores t. `do_filter` keeps the OSL default of 1; filtering needs the
  // coordinate's screen derivatives, which are built from the same derivative
  // expressions as the Dx/Dy ops. `do_filter=0` skips that work entirely. The
  // remaining options are ordinary runtime values and reuse OSL's defaults.
  bool emit_gabor(std::ostringstream* out, const ir::Op& op,
                  const std::string& name, size_t next, bool periodic,
                  bool vector_result, const std::string& dst,
                  const std::string& pad) {
    const auto& args = op.args;
    auto type_at = [&](size_t i) -> const TypeSpec& {
      return module_.values[static_cast<size_t>(args[i])].type;
    };
    auto is_float_at = [&](size_t i) {
      return i < args.size() && type_at(i).base == BaseType::kFloat;
    };
    auto is_triple_at = [&](size_t i) {
      return i < args.size() && is_triple(type_at(i));
    };
    auto expr_at = [&](size_t i, std::string* text) {
      return arg_expr(module_, args[i], text, op.line, name);
    };

    // Option pairs begin at the first string operand after the coordinates.
    size_t opt = args.size();
    for (size_t i = next; i < args.size(); ++i) {
      if (type_at(i).base == BaseType::kString) {
        opt = i;
        break;
      }
    }
    if (next >= args.size())
      return fail(op.line, name, "missing gabor coordinate operand");
    const size_t coord_count = opt - next;

    std::string coords;
    std::string periods = "float3(0.0f)";
    std::string a, b, c, d;
    // How to turn the coordinate operands' derivatives into dPdx/dPdy:
    //   1 -> the operand is already a triple derivative
    //   2 -> a scalar operand, extended as (dx, 0, 0)
    //   3 -> two scalar operands, extended as (dx, dy, 0)
    int dcoord0 = -1;
    int dcoord1 = -1;
    int dshape = 0;
    if (!periodic) {
      if (coord_count == 1 && is_triple_at(next)) {
        if (!expr_at(next, &a)) return false;
        coords = "float3(" + a + ")";
        dcoord0 = static_cast<int>(args[next]);
        dshape = 1;
      } else if (coord_count == 1 && is_float_at(next)) {
        if (!expr_at(next, &a)) return false;
        coords = "float3(" + a + ", 0.0f, 0.0f)";
        dcoord0 = static_cast<int>(args[next]);
        dshape = 2;
      } else if (coord_count == 2 && is_triple_at(next) &&
                 is_float_at(next + 1)) {
        // 4D gabor deliberately ignores t, matching OSL's reference.
        if (!expr_at(next, &a)) return false;
        coords = "float3(" + a + ")";
        dcoord0 = static_cast<int>(args[next]);
        dshape = 1;
      } else if (coord_count == 2 && is_float_at(next) &&
                 is_float_at(next + 1)) {
        if (!expr_at(next, &a) || !expr_at(next + 1, &b)) return false;
        coords = "float3(" + a + ", " + b + ", 0.0f)";
        dcoord0 = static_cast<int>(args[next]);
        dcoord1 = static_cast<int>(args[next + 1]);
        dshape = 3;
      } else {
        return fail(op.line, name,
                    "a gabor noise call expects (x), (x, y), (P), or "
                    "(P, t) before its options");
      }
    } else {
      if (coord_count == 2 && is_triple_at(next) &&
          is_triple_at(next + 1)) {
        if (!expr_at(next, &a) || !expr_at(next + 1, &b)) return false;
        coords = "float3(" + a + ")";
        periods = "float3(" + b + ")";
        dcoord0 = static_cast<int>(args[next]);
        dshape = 1;
      } else if (coord_count == 2 && is_float_at(next) &&
                 is_float_at(next + 1)) {
        if (!expr_at(next, &a) || !expr_at(next + 1, &b)) return false;
        coords = "float3(" + a + ", 0.0f, 0.0f)";
        periods = "float3(" + b + ", 0.0f, 0.0f)";
        dcoord0 = static_cast<int>(args[next]);
        dshape = 2;
      } else if (coord_count == 4 && is_triple_at(next) &&
                 is_float_at(next + 1) && is_triple_at(next + 2) &&
                 is_float_at(next + 3)) {
        // 4D gabor deliberately ignores t and tperiod, matching OSL.
        if (!expr_at(next, &a) || !expr_at(next + 2, &c)) return false;
        coords = "float3(" + a + ")";
        periods = "float3(" + c + ")";
        dcoord0 = static_cast<int>(args[next]);
        dshape = 1;
      } else if (coord_count == 4 && is_float_at(next) &&
                 is_float_at(next + 1) && is_float_at(next + 2) &&
                 is_float_at(next + 3)) {
        if (!expr_at(next, &a) || !expr_at(next + 1, &b) ||
            !expr_at(next + 2, &c) || !expr_at(next + 3, &d))
          return false;
        coords = "float3(" + a + ", " + b + ", 0.0f)";
        periods = "float3(" + c + ", " + d + ", 0.0f)";
        dcoord0 = static_cast<int>(args[next]);
        dcoord1 = static_cast<int>(args[next + 1]);
        dshape = 3;
      } else {
        return fail(op.line, name,
                    "a periodic gabor call expects (x, xperiod), "
                    "(x, y, xperiod, yperiod), (P, Pperiod), or "
                    "(P, t, Pperiod, tperiod) before its options");
      }
    }

    // OSL NoiseParams defaults: anisotropic=0, direction=(1,0,0),
    // bandwidth=1, impulses=16, do_filter=1.
    std::string anisotropic = "0";
    std::string direction = "float3(1.0f, 0.0f, 0.0f)";
    std::string bandwidth = "1.0f";
    std::string impulses = "16.0f";
    std::string do_filter = "1";
    for (size_t i = opt; i < args.size(); i += 2) {
      if (i + 1 >= args.size())
        return fail(op.line, name,
                    "gabor noise options must be key/value pairs");
      std::string key;
      if (!string_constant_text(args[i], &key))
        return fail(op.line, name,
                    "gabor noise option names must be compile-time string "
                    "constants");
      const ir::Value& value = module_.values[static_cast<size_t>(args[i + 1])];
      if (key == "anisotropic") {
        if (value.type.base != BaseType::kInt)
          return fail(op.line, name, "gabor option \"anisotropic\" expects int");
        if (!expr_at(i + 1, &anisotropic)) return false;
      } else if (key == "direction") {
        if (!is_triple(value.type))
          return fail(op.line, name,
                      "gabor option \"direction\" expects a vector");
        std::string direction_expr;
        if (!expr_at(i + 1, &direction_expr)) return false;
        direction = "float3(" + direction_expr + ")";
      } else if (key == "bandwidth" || key == "impulses") {
        if (value.type.base != BaseType::kFloat &&
            value.type.base != BaseType::kInt)
          return fail(op.line, name, "gabor option \"" + key +
                                         "\" expects a float");
        const std::string expr = float_arg(module_, args[i + 1]);
        if (key == "bandwidth")
          bandwidth = expr;
        else
          impulses = expr;
      } else if (key == "do_filter") {
        if (value.type.base != BaseType::kInt)
          return fail(op.line, name, "gabor option \"do_filter\" expects int");
        int filter = 0;
        if (constant_int(module_, args[i + 1], &filter)) {
          // The reference stores do_filter in a bool, so any nonzero value
          // enables filtering.
          do_filter = filter == 0 ? "0" : "1";
        } else if (!expr_at(i + 1, &do_filter)) {
          return false;
        }
      } else {
        return fail(op.line, name,
                    "gabor noise option \"" + key + "\" is not in the O2 "
                    "slice");
      }
    }

    // Filtering needs the screen derivatives of the coordinate, expressed over
    // the same emitted variables as the Dx/Dy ops. A constant `do_filter=0`
    // never touches the derivative path.
    std::string dPdx = "float3(0.0f)";
    std::string dPdy = "float3(0.0f)";
    if (do_filter != "0") {
      std::string dx0, dy0, dx1, dy1;
      if (!derivative_expr(dcoord0, 0, name, op.line, &dx0) ||
          !derivative_expr(dcoord0, 1, name, op.line, &dy0))
        return false;
      if (dshape == 3 &&
          (!derivative_expr(dcoord1, 0, name, op.line, &dx1) ||
           !derivative_expr(dcoord1, 1, name, op.line, &dy1)))
        return false;
      if (dshape == 1) {
        dPdx = dx0;
        dPdy = dy0;
      } else if (dshape == 2) {
        dPdx = "float3(" + dx0 + ", 0.0f, 0.0f)";
        dPdy = "float3(" + dy0 + ", 0.0f, 0.0f)";
      } else {
        dPdx = "float3(" + dx0 + ", " + dx1 + ", 0.0f)";
        dPdy = "float3(" + dy0 + ", " + dy1 + ", 0.0f)";
      }
    }

    *out << pad << dst << " = "
         << (vector_result ? "osl_gabor_v" : "osl_gabor_f") << '(' << coords
         << ", " << periods << ", " << (periodic ? 1 : 0) << ", " << do_filter
         << ", " << dPdx << ", " << dPdy << ", " << anisotropic << ", "
         << direction << ", " << bandwidth << ", " << impulses << ");\n";
    return true;
  }

  bool writable_symbol(int value_index) const {
    if (value_index < 0 ||
        value_index >= static_cast<int>(module_.values.size()))
      return false;
    const ir::Value& value = module_.values[static_cast<size_t>(value_index)];
    return !value.is_constant && !value.is_input_param && !value.is_global;
  }

  // O2 projection slice: the matrix form and the named-space form of
  // transform()/transformv()/transformn(). Named spaces resolve through the
  // object/world/camera affine rows carried in `OslHit`. tetopath's P/N/I are
  // object space, so OSL's "common" synonym maps to "object"; a missing
  // from-space therefore means object, matching `transform("world", P)`.
  // Unsupported space names (screen/raster/NDC/shader) stay named refusals
  // rather than silently pretending to be world.
  bool emit_transform(std::ostringstream* out, const ir::Op& op,
                      const std::string& name, const std::string& pad) {
    const size_t count = op.args.size();
    if (count != 3 && count != 4)
      return fail(op.line, name,
                  "expected 3 operands (result, matrix, value) or 4 "
                  "(result, from-space, to-space, value), got " +
                      std::to_string(count));

    const ir::Value& dst = module_.values[static_cast<size_t>(op.args[0])];
    if (!is_triple(dst.type))
      return fail(op.line, name, "transform result type '" +
                                     type_text(dst.type) +
                                     "' is unsupported (point/vector/normal)");

    const ir::Value& first = module_.values[static_cast<size_t>(op.args[1])];
    const bool matrix_form = count == 3 && first.type.base == BaseType::kMatrix;

    std::string dst_expr;
    if (!arg_expr(module_, op.args[0], &dst_expr, op.line, name)) return false;

    if (matrix_form) {
      const ir::Value& value = module_.values[static_cast<size_t>(op.args[2])];
      if (!is_triple(value.type))
        return fail(op.line, name, "the transformed value must be a "
                                   "point/vector/normal, got '" +
                                       type_text(value.type) + "'");
      std::string matrix_expr, value_expr;
      if (!arg_expr(module_, op.args[1], &matrix_expr, op.line, name))
        return false;
      if (!arg_expr(module_, op.args[2], &value_expr, op.line, name))
        return false;
      const char* helper = name == "transformn" ? "osl_transform_normal"
                           : name == "transformv" ? "osl_transform_vector"
                                                  : "osl_transform_point";
      *out << pad << dst_expr << " = " << helper << '(' << matrix_expr << ", "
           << value_expr << ");\n";
      return true;
    }

    // Named-space form. The one-string call is (result, to-space, value) with
    // the OSL "common" from-space; the two-string call names both ends.
    size_t from_index = 0;
    size_t to_index = 0;
    size_t value_index = 0;
    bool has_from = false;
    if (count == 4) {
      has_from = true;
      from_index = 1;
      to_index = 2;
      value_index = 3;
    } else {
      to_index = 1;
      value_index = 2;
    }
    const ir::Value& to_value = module_.values[static_cast<size_t>(op.args[to_index])];
    if (to_value.type.base != BaseType::kString)
      return fail(op.line, name,
                  "the first transform operand must be a matrix (the "
                  "matrix form) or a constant space name");
    const auto space_index = [&](const std::string& space) -> int {
      // OSL's "common" is wherever P/N/I live, which is object space here.
      if (space.empty() || space == "common" || space == "object") return 0;
      if (space == "world") return 1;
      if (space == "camera") return 2;
      return -1;
    };
    std::string from_space = "common";
    if (has_from) {
      if (!string_constant_text(op.args[from_index], &from_space))
        return fail(op.line, name,
                    "the from-space must be a compile-time string constant");
    }
    std::string to_space;
    if (!string_constant_text(op.args[to_index], &to_space))
      return fail(op.line, name,
                  "the to-space must be a compile-time string constant");
    const int from = space_index(from_space);
    const int to = space_index(to_space);
    if (from < 0)
      return fail(op.line, name,
                  "space \"" + from_space +
                      "\" is not transported (object, world and camera are; "
                      "screen/raster/NDC/shader are not)");
    if (to < 0)
      return fail(op.line, name,
                  "space \"" + to_space +
                      "\" is not transported (object, world and camera are; "
                      "screen/raster/NDC/shader are not)");

    const ir::Value& value = module_.values[static_cast<size_t>(op.args[value_index])];
    if (!is_triple(value.type))
      return fail(op.line, name, "the transformed value must be a "
                                 "point/vector/normal, got '" +
                                     type_text(value.type) + "'");
    std::string value_expr;
    if (!arg_expr(module_, op.args[value_index], &value_expr, op.line, name))
      return false;

    if (from == to) {
      *out << pad << dst_expr << " = " << value_expr << ";\n";
      return true;
    }

    const char* helper = name == "transformn" ? "osl_transform_normal"
                         : name == "transformv" ? "osl_transform_vector"
                                                : "osl_transform_point";
    // One affine edge between the two spaces, already in the MSL column-major
    // form (M_msl = M_osl^T). object=0, world=1, camera=2.
    const auto edge = [&](int a, int b) -> std::string {
      if (a == 0 && b == 1)
        return "osl_space_inverse_matrix(hit.w2o0, hit.w2o1, hit.w2o2)";
      if (a == 1 && b == 0)
        return "osl_space_matrix(hit.w2o0, hit.w2o1, hit.w2o2)";
      if (a == 1 && b == 2)
        return "osl_space_matrix(hit.w2c0, hit.w2c1, hit.w2c2)";
      return "osl_space_inverse_matrix(hit.w2c0, hit.w2c1, hit.w2c2)";
    };
    // OSL composes one from→to matrix and applies the point/vector/normal rule
    // once. That matters for normals: the inverse transpose of a product is
    // not the product of the per-edge inverse transposes. Under the row-vector
    // convention the composed map is `first` then `second`, so the transposed
    // MSL matrix is `second * first`.
    std::string matrix_expr;
    if (from == 1 || to == 1) {
      matrix_expr = edge(from, to);
    } else if (from == 0 && to == 2) {
      matrix_expr = edge(1, 2) + " * " + edge(0, 1);
    } else {
      matrix_expr = edge(1, 0) + " * " + edge(2, 1);
    }
    *out << pad << dst_expr << " = " << helper << "(" << matrix_expr << ", "
         << value_expr << ");\n";
    return true;
  }

  // O2 curve slice: spline()/splineinverse(). The reference resolves the basis
  // string, the segment step and the knot count, clamps x to [0,1], selects a
  // four-knot window and evaluates the basis polynomial (or, for the constant
  // basis, picks one knot). The knot window is a fixed-size local or parameter
  // array; MSL passes its address. A partial or dynamic form is a named
  // refusal rather than an implicit linear fallback.
  bool emit_spline(std::ostringstream* out, const ir::Op& op,
                   const std::string& name, const std::string& pad) {
    if (op.args.size() != 5)
      return fail(op.line, name,
                  "expected 5 operands (result, basis, x, knot count, knots), "
                  "got " + std::to_string(op.args.size()));

    const bool inverse = name == "splineinverse";
    const ir::Value& dst = module_.values[static_cast<size_t>(op.args[0])];
    if (inverse) {
      if (dst.type.base != BaseType::kFloat)
        return fail(op.line, name,
                    "splineinverse result type '" + type_text(dst.type) +
                        "' is unsupported (the reference is scalar float)");
    } else if (dst.type.base != BaseType::kFloat && !is_triple(dst.type)) {
      return fail(op.line, name,
                  "spline result type '" + type_text(dst.type) +
                      "' is unsupported (float, color, point, vector or "
                      "normal)");
    }

    std::string basis_name;
    if (!string_constant_text(op.args[1], &basis_name))
      return fail(op.line, name,
                  "the spline basis must be a compile-time string constant");
    int basis = -1;
    if (basis_name.empty() || basis_name == "linear")
      basis = 4;
    else if (basis_name == "catmullrom")
      basis = 0;
    else if (basis_name == "bezier")
      basis = 1;
    else if (basis_name == "bspline")
      basis = 2;
    else if (basis_name == "hermite")
      basis = 3;
    else if (basis_name == "constant")
      basis = 5;
    if (basis < 0)
      return fail(op.line, name,
                  "spline basis \"" + basis_name +
                      "\" is not supported (catmullrom, bezier, bspline, "
                      "hermite, linear, constant)");

    int count = 0;
    if (!constant_int(module_, op.args[3], &count))
      return fail(op.line, name,
                  "the spline knot count must be a compile-time int");
    if (count < 4)
      return fail(op.line, name,
                  "the spline knot count must be at least 4 (got " +
                      std::to_string(count) + ")");

    const ir::Value& knots = module_.values[static_cast<size_t>(op.args[4])];
    if (knots.type.array_len <= 0)
      return fail(op.line, name,
                  "the spline knots must be a fixed-size array, got '" +
                      type_text(knots.type) + "'");
    if (knots.is_constant)
      return fail(op.line, name,
                  "a constant knot array is not in the O2 spline slice; "
                  "assign it to a local array first");
    const bool scalar = dst.type.base == BaseType::kFloat;
    if (scalar) {
      if (knots.type.base != BaseType::kFloat)
        return fail(op.line, name,
                    "float splines need a float knot array, got '" +
                        type_text(knots.type) + "'");
    } else if (!is_triple(knots.type) || knots.type.base != dst.type.base) {
      return fail(op.line, name,
                  "the knot array type '" + type_text(knots.type) +
                      "' does not match the spline result type '" +
                      type_text(dst.type) + "'");
    }
    if (knots.type.array_len < count)
      return fail(op.line, name,
                  "the knot array has " +
                      std::to_string(knots.type.array_len) +
                      " elements but the knot count is " +
                      std::to_string(count));

    const ir::Value& x = module_.values[static_cast<size_t>(op.args[2])];
    if (x.type.base != BaseType::kFloat && x.type.base != BaseType::kInt)
      return fail(op.line, name,
                  "the spline coordinate must be a float, got '" +
                      type_text(x.type) + "'");
    std::string dst_expr, x_expr, knots_expr;
    if (!arg_expr(module_, op.args[0], &dst_expr, op.line, name)) return false;
    if (!arg_expr(module_, op.args[2], &x_expr, op.line, name)) return false;
    if (!arg_expr(module_, op.args[4], &knots_expr, op.line, name)) return false;

    const char* helper = inverse ? "osl_splineinverse_f"
                          : scalar ? "osl_spline_f"
                                   : "osl_spline_v";
    *out << pad << dst_expr << " = " << helper << '(' << basis << ", "
         << (x.type.base == BaseType::kInt ? "float(" + x_expr + ")" : x_expr)
         << ", " << count << ", " << knots_expr << ");\n";
    return true;
  }

  // O2 texture slice: resolve the constant filename/options, append one entry
  // parameter per unique image binding, and emit one sampler call. Unsupported
  // forms (dynamic names, derivatives, filtering/fill options, non-OSL roles,
  // 3D/environment misuse) fail by name; there is no neutral sample. The
  // closure role shares the Stage A runtime and nested `OslTextureTable`.
  bool emit_texture(std::ostringstream* out, const ir::Op& op,
                    const std::string& name, const std::string& pad) {
    if (!is_hit_role())
      return fail(op.line, name,
                  "texture lookup is only in the O2 hit-payload runtimes "
                  "(surface Stage A, closure Stage B and pattern)");

    const bool two_d = name == "texture";
    const int kind = name == "texture3d" ? 1 : (name == "environment" ? 2 : 0);
    const size_t minimum = two_d ? 4u : 3u;
    const size_t first_optional = minimum;
    if (op.args.size() < minimum)
      return fail(op.line, name,
                  "expected at least " + std::to_string(minimum) +
                      " operands, got " + std::to_string(op.args.size()));

    const ir::Value& dest = module_.values[static_cast<size_t>(op.args[0])];
    const bool vector_result = dest.type.base == BaseType::kColor;
    if (!vector_result && dest.type.base != BaseType::kFloat)
      return fail(op.line, name, "texture result type '" +
                                     type_text(dest.type) +
                                     "' is unsupported (color or float)");
    std::string dst;
    if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;

    std::string filename;
    std::string filename_param;
    if (string_param_name(op.args[1], &filename_param)) {
      // Parameter-bound image: the plan resolves `param.<name>` (or the `.oso`
      // default) and loads the pixels. The generated MSL only carries the
      // binding slot, so it stays value-independent and cache-stable.
      filename = filename_param;
    } else if (!string_constant_text(op.args[1], &filename)) {
      return fail(op.line, name,
                  "the texture name must be a compile-time string constant "
                  "or a string input parameter (dynamic image names are not "
                  "in the O2 slice)");
    }
    if (filename_param.empty() && filename.empty())
      return fail(op.line, name, "the texture name is empty");

    if (first_optional < op.args.size()) {
      const TypeSpec& optional_type =
          module_.values[static_cast<size_t>(op.args[first_optional])].type;
      if (optional_type.base == BaseType::kFloat)
        return fail(op.line, name,
                    "explicit texture derivatives are not in the O2 slice "
                    "(there is no differential block yet)");
    }

    std::string s;
    std::string t;
    std::string coords;
    if (two_d) {
      const TypeSpec& s_type =
          module_.values[static_cast<size_t>(op.args[2])].type;
      const TypeSpec& t_type =
          module_.values[static_cast<size_t>(op.args[3])].type;
      if ((s_type.base != BaseType::kFloat &&
           s_type.base != BaseType::kInt) ||
          (t_type.base != BaseType::kFloat &&
           t_type.base != BaseType::kInt))
        return fail(op.line, name,
                    "the 2D texture coordinates must be floats (s, t)");
      if (!arg_expr(module_, op.args[2], &s, op.line, name)) return false;
      if (!arg_expr(module_, op.args[3], &t, op.line, name)) return false;
    } else {
      const TypeSpec& coord_type =
          module_.values[static_cast<size_t>(op.args[2])].type;
      if (!is_triple(coord_type))
        return fail(op.line, name,
                    std::string(name == "environment" ? "the environment "
                                                      : "the 3D texture ") +
                        "coordinate must be a point/vector, got '" +
                        type_text(coord_type) + "'");
      if (!arg_expr(module_, op.args[2], &coords, op.line, name)) return false;
    }

    int wrap = 0;
    int srgb = 0;
    bool has_alpha = false;
    std::string alpha_name;
    auto lower = [](std::string value) {
      for (char& c : value)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return value;
    };

    for (size_t i = first_optional; i < op.args.size();) {
      std::string key;
      if (!string_constant_text(op.args[i], &key))
        return fail(op.line, name,
                    "texture option names must be compile-time string "
                    "constants (got operand type '" +
                        type_text(module_.values[static_cast<size_t>(
                                      op.args[i])]
                                      .type) +
                        "')");
      ++i;
      if (i >= op.args.size())
        return fail(op.line, name,
                    "texture option '" + key + "' is missing its value");
      const int value_index = op.args[i];
      ++i;
      if (key.empty()) continue;

      if (key == "wrap") {
        std::string mode;
        if (!string_constant_text(value_index, &mode))
          return fail(op.line, name,
                      "the 'wrap' option must be a compile-time string "
                      "constant (dynamic wrap modes are not in the O2 slice)");
        const std::string lower_mode = lower(mode);
        if (lower_mode == "repeat" || lower_mode == "periodic" ||
            lower_mode == "default")
          wrap = 0;
        else if (lower_mode == "clamp")
          wrap = 1;
        else if (lower_mode == "mirror")
          wrap = 2;
        else if (lower_mode == "black")
          wrap = 3;
        else
          return fail(op.line, name,
                      "texture wrap mode '" + mode +
                          "' is not in the O2 slice (periodic/repeat/clamp/"
                          "mirror/black only; the reference renderer's "
                          "border/once are texture-registry modes, not OSL "
                          "wrap tokens)");
      } else if (key == "colorspace") {
        std::string space;
        if (!string_constant_text(value_index, &space))
          return fail(op.line, name,
                      "the 'colorspace' option must be a compile-time string "
                      "constant (dynamic color spaces are not in the O2 slice)");
        const std::string lower_space = lower(space);
        if (lower_space == "linear" || lower_space == "lin" ||
            lower_space == "scene_linear" || lower_space == "data")
          srgb = 0;
        else if (lower_space == "srgb" || lower_space == "srgb_texture")
          srgb = 1;
        else
          return fail(op.line, name,
                      "texture color space '" + space +
                          "' is not in the O2 slice (linear/sRGB only)");
      } else if (key == "alpha") {
        if (!writable_symbol(value_index))
          return fail(op.line, name,
                      "the 'alpha' output must be a writable float lvalue, "
                      "not a constant/input/global");
        const ir::Value& alpha =
            module_.values[static_cast<size_t>(value_index)];
        if (alpha.type.base != BaseType::kFloat)
          return fail(op.line, name,
                      "the 'alpha' output must be float, got '" +
                          type_text(alpha.type) + "'");
        if (!arg_expr(module_, value_index, &alpha_name, op.line, name))
          return false;
        has_alpha = true;
      } else if (key == "swrap" || key == "twrap" || key == "rwrap") {
        return fail(op.line, name,
                    "per-axis texture option '" + key +
                        "' is not in the O2 slice (use 'wrap')");
      } else {
        return fail(op.line, name,
                    "texture option '" + key +
                        "' is not in the O2 slice (supported: wrap, "
                        "colorspace, alpha)");
      }
    }

    const int slot =
        find_or_add_texture(filename, filename_param, kind, wrap, srgb);
    if (slot < 0)
      return fail(op.line, name,
                  "more than " + std::to_string(kMaxTextures) +
                      " texture bindings are not in the O2 slice");

    const std::string sample =
        "osl_tex_sample_" + std::to_string(next_texture_sample_++);
    *out << pad << "const float4 " << sample << " = ";
    if (kind == 2) {
      *out << "osl_tex_environment_sample(" << texture_param_name(slot)
           << ", " << coords << ", " << srgb << ");\n";
    } else if (kind == 1) {
      *out << "osl_tex3d_sample(" << texture_param_name(slot) << ", " << coords
           << ", " << wrap << ", " << srgb << ");\n";
    } else {
      *out << "osl_tex2d_sample(" << texture_param_name(slot) << ", " << s
           << ", " << t << ", " << wrap << ", " << srgb << ");\n";
    }
    *out << pad << dst << " = " << sample
         << (vector_result ? ".xyz" : ".x") << ";\n";
    if (has_alpha)
      *out << pad << alpha_name << " = " << sample << ".w;\n";
    return true;
  }

  // O2 image metadata: `gettextureinfo(filename, dataname, data)` for the
  // closed `resolution`/`channels` set. Both strings are compile-time and the
  // resolver owns the plan-time file read, so the result folds to literals and
  // needs no texture binding. The coordinate form is accepted only because OSL
  // ignores s/t for non-UDIM images; UDIM filenames still fail at plan load.
  bool emit_gettextureinfo(std::ostringstream* out, const ir::Op& op,
                           const std::string& pad) {
    const std::string name = "gettextureinfo";
    if (!is_hit_role())
      return fail(op.line, name,
                  "gettextureinfo is only in the hit-payload runtimes "
                  "(surface Stage A, closure Stage B and pattern)");
    if (op.args.size() != 4 && op.args.size() != 6)
      return fail(op.line, name,
                  "expected 4 operands (result, name, dataname, data) or 6 "
                  "with s/t, got " +
                      std::to_string(op.args.size()));
    const bool has_coords = op.args.size() == 6;
    const size_t dataname_index = has_coords ? 4u : 2u;
    const size_t data_index = has_coords ? 5u : 3u;

    const ir::Value& result =
        module_.values[static_cast<size_t>(op.args[0])];
    if (result.type.base != BaseType::kInt || result.type.array_len != 0)
      return fail(op.line, name,
                  "the result must be a scalar int, got '" +
                      type_text(result.type) + "'");

    std::string filename;
    if (!string_constant_text(op.args[1], &filename))
      return fail(op.line, name,
                  "the image name must be a compile-time string constant "
                  "(dynamic names are not in the O2 slice)");
    if (filename.empty())
      return fail(op.line, name, "the image name is empty");

    std::string dataname;
    if (!string_constant_text(op.args[static_cast<int>(dataname_index)],
                              &dataname))
      return fail(op.line, name,
                  "the dataname must be a compile-time string constant "
                  "(dynamic queries are not in the O2 slice)");

    if (has_coords) {
      for (size_t i = 2; i < 4; ++i) {
        const TypeSpec& type =
            module_.values[static_cast<size_t>(op.args[i])].type;
        if (type.base != BaseType::kFloat && type.base != BaseType::kInt)
          return fail(op.line, name,
                      "the s/t coordinates must be floats, got '" +
                          type_text(type) + "'");
      }
    }

    const int data_arg = op.args[data_index];
    if (!writable_symbol(data_arg))
      return fail(op.line, name,
                  "the output must be a writable lvalue, not a "
                  "constant/input/global");
    const ir::Value& data =
        module_.values[static_cast<size_t>(data_arg)];
    std::string data_name;
    if (!arg_expr(module_, data_arg, &data_name, op.line, name)) return false;
    std::string result_name;
    if (!arg_expr(module_, op.args[0], &result_name, op.line, name))
      return false;

    // Validate the dataname and destination type before touching the image,
    // so a malformed query names the construct even when the file is missing.
    const bool is_resolution = dataname == "resolution";
    const bool is_channels = dataname == "channels";
    const bool is_exists = dataname == "exists";
    const bool is_subimages = dataname == "subimages";
    const bool is_miplevels = dataname == "miplevels";
    const bool is_datawindow = dataname == "datawindow";
    const bool is_displaywindow = dataname == "displaywindow";
    if (!is_resolution && !is_channels && !is_exists && !is_subimages &&
        !is_miplevels && !is_datawindow && !is_displaywindow)
      return fail(op.line, name,
                  "dataname '" + dataname +
                      "' is not in the O2 slice (supported: resolution, "
                      "channels, exists, subimages, miplevels, datawindow, "
                      "displaywindow)");
    if (is_resolution && (data.type.base != BaseType::kInt ||
                          (data.type.array_len != 2 &&
                           data.type.array_len != 3)))
      return fail(op.line, name,
                  "'resolution' requires an int[2] or int[3] output, got '" +
                      type_text(data.type) + "'");
    if ((is_channels || is_exists || is_subimages || is_miplevels) &&
        (data.type.base != BaseType::kInt || data.type.array_len != 0))
      return fail(op.line, name,
                  "'" + dataname +
                      "' requires a scalar int output, got '" +
                      type_text(data.type) + "'");
    if ((is_datawindow || is_displaywindow) &&
        (data.type.base != BaseType::kInt ||
         (data.type.array_len != 4 && data.type.array_len != 6)))
      return fail(op.line, name,
                  "'" + dataname +
                      "' requires an int[4] or int[6] output, got '" +
                      type_text(data.type) + "'");

    if (!options_.texture_info)
      return fail(op.line, name,
                  "plan-time image metadata is unavailable (no resolver was "
                  "supplied)");
    MslTextureInfo info;
    std::string info_error;
    const bool readable =
        options_.texture_info(filename, &info, &info_error);

    if (is_exists) {
      // OSL/OIIO's `exists` is the one query that always succeeds: the file
      // being absent or unreadable sets the destination to 0 and returns 1.
      *out << pad << result_name << " = 1;\n";
      *out << pad << data_name << " = " << (readable ? 1 : 0) << ";\n";
      return true;
    }
    if (!readable)
      return fail(op.line, name,
                  "cannot read '" + filename + "': " + info_error);

    if (is_resolution) {
      if (info.width <= 0 || info.height <= 0)
        return fail(op.line, name,
                    "'resolution' resolved to an empty image");
      *out << pad << result_name << " = 1;\n";
      *out << pad << data_name << "[0] = " << info.width << ";\n";
      *out << pad << data_name << "[1] = " << info.height << ";\n";
      if (data.type.array_len == 3)
        *out << pad << data_name << "[2] = " << info.depth << ";\n";
      return true;
    }
    if (is_channels) {
      if (info.channels <= 0)
        return fail(op.line, name,
                    "'channels' resolved to no source channels");
      *out << pad << result_name << " = 1;\n";
      *out << pad << data_name << " = " << info.channels << ";\n";
      return true;
    }
    if (is_subimages || is_miplevels) {
      const int value = is_subimages ? info.subimages : info.miplevels;
      if (value <= 0)
        return fail(op.line, name,
                    "'" + dataname + "' resolved to no " +
                        (is_subimages ? "subimages" : "miplevels"));
      *out << pad << result_name << " = 1;\n";
      *out << pad << data_name << " = " << value << ";\n";
      return true;
    }

    // datawindow/displaywindow: OIIO's int[4] form is (xmin, ymin, xmax,
    // ymax); the int[6] form is (xmin, ymin, zmin, xmax, ymax, zmax). The
    // loaded image starts at the origin, and a 2D image has a zero z range.
    if (info.width <= 0 || info.height <= 0)
      return fail(op.line, name,
                  "'" + dataname + "' resolved to an empty image");
    const int zmax = info.depth > 1 ? info.depth - 1 : 0;
    *out << pad << result_name << " = 1;\n";
    *out << pad << data_name << "[0] = 0;\n";
    *out << pad << data_name << "[1] = 0;\n";
    if (data.type.array_len == 6) {
      *out << pad << data_name << "[2] = 0;\n";
      *out << pad << data_name << "[3] = " << info.width - 1 << ";\n";
      *out << pad << data_name << "[4] = " << info.height - 1 << ";\n";
      *out << pad << data_name << "[5] = " << zmax << ";\n";
    } else {
      *out << pad << data_name << "[2] = " << info.width - 1 << ";\n";
      *out << pad << data_name << "[3] = " << info.height - 1 << ";\n";
    }
    return true;
  }

  // O3 differential slice (docs/design/29-osl-gpu-compiler.md O3, design/29 §3.1). `Dx`/
  // `Dy` return the derivative expression for a straight-line value; the
  // source tree is differentiated on demand, so no dual-number temporaries
  // are emitted for values the shader never differentiates. `filterwidth`
  // follows OSL 1.15's sqrt(dx^2 + dy^2) rule; `calculatenormal` and `area`
  // follow OSL's Dual2 rule cross(Dx, Dy) (unnormalized, flip-handedness off).
  // Anything outside the named slice (noise/texture derivatives, second
  // derivatives, control-flow merges, displacement) is a named error, never a
  // silent zero.
  bool emit_differential(std::ostringstream* out, const ir::Op& op,
                         const std::string& name, const std::string& pad) {
    if (!is_surface())
      return fail(op.line, name,
                  "differentials are only in the surface Stage A runtime "
                  "(O3)");
    if (name == "Dz")
      return fail(op.line, name,
                  "Dz has no dPdz differential in the Stage A hit block");
    if (name == "displace" || name == "bump")
      return fail(op.line, name,
                  name + " moves the surface and needs the displacement role "
                         "(M5); the Stage A surface role cannot move geometry "
                         "and OSL 1.15's reference runtime has no " + name +
                         " opcode");
    if (op.args.size() != 2)
      return fail(op.line, name,
                  "expected a destination and one source operand, got " +
                      std::to_string(op.args.size()));
    const ir::Value& dst = module_.values[static_cast<size_t>(op.args[0])];
    if (!is_derivable_type(dst.type))
      return fail(op.line, name,
                  "result type '" + type_text(dst.type) +
                      "' is not float or triple");
    if (name == "area" && dst.type.base != BaseType::kFloat)
      return fail(op.line, name, "area result must be float");
    if (name == "calculatenormal" && dst.type.base == BaseType::kFloat)
      return fail(op.line, name, "calculatenormal result must be a triple");
    std::string dst_name;
    if (!arg_expr(module_, op.args[0], &dst_name, op.line, name)) return false;

    if (name == "Dx" || name == "Dy") {
      std::string derivative;
      if (!derivative_expr(op.args[1], name == "Dx" ? 0 : 1, name, op.line,
                           &derivative))
        return false;
      *out << pad << dst_name << " = " << derivative << ";\n";
      return true;
    }

    // filterwidth: componentwise sqrt(Dx^2 + Dy^2).
    if (name == "filterwidth") {
      std::string dx, dy;
      if (!derivative_expr(op.args[1], 0, name, op.line, &dx)) return false;
      if (!derivative_expr(op.args[1], 1, name, op.line, &dy)) return false;
      *out << pad << dst_name << " = sqrt((" << dx << ") * (" << dx << ") + ("
           << dy << ") * (" << dy << "));\n";
      return true;
    }

    // calculatenormal/area: OSL's Dual2 rule, cross(Dx(P), Dy(P)). The result
    // is deliberately not normalized, matching `osl_calculatenormal`.
    std::string dx, dy;
    if (!derivative_expr(op.args[1], 0, name, op.line, &dx)) return false;
    if (!derivative_expr(op.args[1], 1, name, op.line, &dy)) return false;
    const std::string normal = "cross(" + dx + ", " + dy + ")";
    if (name == "calculatenormal")
      *out << pad << dst_name << " = " << normal << ";\n";
    else
      *out << pad << dst_name << " = length(" << normal << ");\n";
    return true;
  }

  bool is_closure_value(int index) const {
    if (index < 0 || index >= static_cast<int>(module_.values.size()))
      return false;
    return is_closure_type(module_.values[static_cast<size_t>(index)].type);
  }

  bool zero_int_constant(int index) const {
    int value = 0;
    return constant_int(module_, index, &value) && value == 0;
  }

  // B2b15: the reflection-only dielectric (the coat lobe) needs a
  // compile-time-zero transmission tint. The packet has no lane for a second
  // colour, so a dynamic tint would be a silent drop; refuse it by name
  // instead. A scalar or colour constant is accepted.
  bool zero_color_constant(int index) const {
    if (index < 0 || index >= static_cast<int>(module_.values.size()))
      return false;
    const ir::Value& value = module_.values[static_cast<size_t>(index)];
    if (!value.is_constant || value.type.base != BaseType::kColor)
      return false;
    if (value.defaults.empty() || value.defaults.size() > 3) return false;
    for (const DefaultValue& component : value.defaults) {
      if (component.kind == DefaultValue::Kind::kString) return false;
      char* end = nullptr;
      const double parsed = std::strtod(component.text.c_str(), &end);
      if (end == component.text.c_str() || parsed != 0.0) return false;
    }
    return true;
  }

  bool closure_string(int index, std::string* out) const {
    return string_constant_text(index, out);
  }

  // Trailing key/value strings (`"label", "name"`, ...) are closure metadata,
  // not transport state. They must still be constant strings and must come in
  // pairs, so a malformed constructor is named rather than half-read.
  bool check_closure_labels(const ir::Op& op, size_t start) {
    size_t count = 0;
    for (size_t i = start; i < op.args.size(); ++i, ++count) {
      std::string text;
      if (!closure_string(op.args[i], &text))
        return fail(op.line, op.op,
                    "closure argument " + std::to_string(i) +
                        " is not positional and is not a constant string "
                        "key/value label");
    }
    if (count % 2 != 0)
      return fail(op.line, op.op,
                  "closure labels must be constant string key/value pairs "
                  "(got an odd count)");
    return true;
  }

  bool closure_arg(int index, std::string* out, const ir::Op& op) {
    return arg_expr(module_, index, out, op.line, op.op);
  }

  std::string closure_color_arg(int index, const ir::Op& op,
                                bool* ok) {
    if (index < 0 || index >= static_cast<int>(module_.values.size())) {
      fail(op.line, op.op, "closure argument index is out of range");
      *ok = false;
      return {};
    }
    const TypeSpec& type = module_.values[static_cast<size_t>(index)].type;
    if (type.base != BaseType::kColor && type.base != BaseType::kFloat) {
      fail(op.line, op.op,
           "closure colour argument has type '" + type_text(type) +
               "'; expected color or float");
      *ok = false;
      return {};
    }
    std::string value;
    if (!closure_arg(index, &value, op)) {
      *ok = false;
      return {};
    }
    *ok = true;
    if (type.base == BaseType::kFloat) return "float4(float3(" + value + "), 0.0f)";
    return "float4(" + value + ", 0.0f)";
  }

  std::string closure_vector_arg(int index, const ir::Op& op, bool* ok) {
    if (index < 0 || index >= static_cast<int>(module_.values.size())) {
      fail(op.line, op.op, "closure argument index is out of range");
      *ok = false;
      return {};
    }
    const TypeSpec& type = module_.values[static_cast<size_t>(index)].type;
    if (type.base != BaseType::kPoint && type.base != BaseType::kVector &&
        type.base != BaseType::kNormal) {
      fail(op.line, op.op,
           "closure vector argument has type '" + type_text(type) +
               "'; expected point, vector or normal");
      *ok = false;
      return {};
    }
    std::string value;
    if (!closure_arg(index, &value, op)) {
      *ok = false;
      return {};
    }
    *ok = true;
    return value;
  }

  std::string closure_float_arg(int index, const ir::Op& op, bool* ok) {
    if (index < 0 || index >= static_cast<int>(module_.values.size())) {
      fail(op.line, op.op, "closure argument index is out of range");
      *ok = false;
      return {};
    }
    const TypeSpec& type = module_.values[static_cast<size_t>(index)].type;
    if (type.base != BaseType::kFloat && type.base != BaseType::kInt) {
      fail(op.line, op.op,
           "closure scalar argument has type '" + type_text(type) +
               "'; expected float or int");
      *ok = false;
      return {};
    }
    *ok = true;
    return float_arg(module_, index);
  }

  void emit_closure_slot(std::ostringstream* out, const std::string& pad,
                         const std::string& dst, uint32_t type,
                         uint32_t flags, const std::string& weight,
                         const std::string& a, const std::string& b) {
    // Every packet slot passes here, so this is the complete compile-time set.
    closure_type_mask_ |= osl_closure_type_bit(type);
    closure_flag_mask_ |= flags;
    *out << pad << dst << " = {};\n";
    *out << pad << dst << ".count = 1u;\n";
    *out << pad << dst << ".slots[0].type = " << type << "u;\n";
    *out << pad << dst << ".slots[0].flags = " << flags << "u;\n";
    *out << pad << dst << ".slots[0].weight = " << weight << ";\n";
    *out << pad << dst << ".slots[0].a = " << a << ";\n";
    *out << pad << dst << ".slots[0].b = " << b << ";\n";
  }

  // Stage B closure constructor. `.oso` encodes every builtin as
  // `closure <dst> <"name"> <positional args...>`, with optional trailing
  // string labels. The supported set maps one-to-one onto the ClosureSlot type
  // ids in docs/design/29 §5.2; anything else is refused by name.
  bool emit_closure_constructor(std::ostringstream* out, const ir::Op& op,
                                const std::string& pad) {
    if (!require_args(op, 2, 64)) return false;
    const int dst_index = op.args[0];
    if (!is_closure_value(dst_index))
      return fail(op.line, op.op,
                  "closure destination is not `closure color`");
    std::string ctor;
    if (!closure_string(op.args[1], &ctor))
      return fail(op.line, op.op,
                  "closure constructor name must be a constant string");
    std::string dst;
    if (!closure_arg(dst_index, &dst, op)) return false;

    const size_t first = 2;
    const size_t available = op.args.size() - first;
    // Strip trailing string labels before counting positional arguments.
    size_t positional = available;
    while (positional > 0) {
      std::string ignored;
      if (!closure_string(op.args[first + positional - 1], &ignored)) break;
      --positional;
    }

    if (ctor == "diffuse") {
      if (positional != 1 || !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "diffuse expects (normal N) plus optional string labels");
      emit_closure_slot(out, pad, dst, kClosureDiffuse, 0u, "1.0f",
                        closure_white(), closure_zero4());
      return true;
    }
    if (ctor == "emission") {
      if (positional != 0 || !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "emission expects no positional arguments");
      emit_closure_slot(out, pad, dst, kClosureEmission, 0u, "1.0f",
                        closure_white(), closure_zero4());
      return true;
    }
    if (ctor == "background") {
      // `background()` is the OSL background closure. The Stage B packet has
      // no separate background type, and a background shader's visible
      // radiance is emission, so map it to the emission lobe rather than
      // dropping the constructor. This is the documented envmap.osl path.
      if (positional != 0 || !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "background expects no positional arguments");
      emit_closure_slot(out, pad, dst, kClosureEmission, 0u, "1.0f",
                        closure_white(), closure_zero4());
      return true;
    }
    if (ctor == "uniform_edf") {
      if (positional != 1 || !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "uniform_edf expects (color emittance)");
      bool ok = false;
      const std::string a = closure_color_arg(op.args[first], op, &ok);
      if (!ok) return false;
      emit_closure_slot(out, pad, dst, kClosureEmission, 0u, "1.0f", a,
                        closure_zero4());
      return true;
    }
    if (ctor == "transparent" || ctor == "transparent_bsdf") {
      if (positional != 0 || !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    ctor + " expects no positional arguments");
      emit_closure_slot(out, pad, dst, kClosureTransmission,
                        kClosureFlagThinWall, "1.0f", closure_white(),
                        closure_zero4());
      return true;
    }
    if (ctor == "holdout") {
      if (positional != 0 || !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "holdout expects no positional arguments");
      emit_closure_slot(out, pad, dst, kClosureHoldout, 0u, "1.0f",
                        closure_white(), closure_zero4());
      return true;
    }
    if (ctor == "sheen_bsdf") {
      if (positional != 3 || !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "sheen_bsdf expects (normal N, color albedo, float "
                    "roughness)");
      bool ok = false;
      const std::string a = closure_color_arg(op.args[first + 1], op, &ok);
      if (!ok) return false;
      const std::string rough =
          closure_float_arg(op.args[first + 2], op, &ok);
      if (!ok) return false;
      emit_closure_slot(out, pad, dst, kClosureSheen, 0u, "1.0f", a,
                        closure_vec4(rough, "0.0f", "0.0f", "0.0f"));
      return true;
    }
    if (ctor == "dielectric_bsdf") {
      // B2b15: the coat lobe. OSL's `dielectric_bsdf` carries a reflection
      // and a transmission half; the coat slice transports the reflection
      // half only, so `transmission_tint` must be a compile-time zero. The
      // distribution is the last positional argument (a string), so it is
      // not one of the trailing string labels.
      const size_t required = 8;
      if (available < required)
        return fail(op.line, op.op,
                    "dielectric_bsdf expects (normal N, vector U, color "
                    "reflection_tint, color transmission_tint, float "
                    "roughness_x, float roughness_y, float ior, string "
                    "distribution)");
      if (!check_closure_labels(op, first + required)) return false;
      std::string distribution;
      if (!closure_string(op.args[first + 7], &distribution))
        return fail(op.line, op.op,
                    "dielectric_bsdf distribution must be a constant string");
      if (distribution != "ggx")
        return fail(op.line, op.op,
                    "dielectric_bsdf distribution '" + distribution +
                        "' is not in the Stage B coat slice (ggx only)");
      if (!zero_color_constant(op.args[first + 3]))
        return fail(op.line, op.op,
                    "dielectric_bsdf transmission_tint must be a constant "
                    "zero in the Stage B coat slice (reflection only)");
      bool ok = false;
      const std::string n_expr =
          closure_vector_arg(op.args[first], op, &ok);
      if (!ok) return false;
      const std::string u_expr =
          closure_vector_arg(op.args[first + 1], op, &ok);
      if (!ok) return false;
      const std::string tint =
          closure_color_arg(op.args[first + 2], op, &ok);
      if (!ok) return false;
      const std::string rx =
          closure_float_arg(op.args[first + 4], op, &ok);
      if (!ok) return false;
      const std::string ry =
          closure_float_arg(op.args[first + 5], op, &ok);
      if (!ok) return false;
      const std::string eta =
          closure_float_arg(op.args[first + 6], op, &ok);
      if (!ok) return false;
      // OSL's dielectric roughness is perceptual; the packet stores the
      // distribution alpha (roughness^2) so the finite lobe matches the fixed
      // coat's `a = coat_roughness^2`. The tangent azimuth rides in `a.w` like
      // the B2b13 anisotropic microfacet.
      const std::string angle = "osl_closure_aniso_angle(" + n_expr + ", " +
                                u_expr + ", hit.dPdu)";
      const std::string xalpha = "(" + rx + ") * (" + rx + ")";
      const std::string yalpha = "(" + ry + ") * (" + ry + ")";
      emit_closure_slot(out, pad, dst, kClosureCoat, 0u, "1.0f",
                        "float4((" + tint + ").xyz, " + angle + ")",
                        closure_vec4(xalpha, yalpha, eta, "0.0f"));
      return true;
    }
    if (ctor == "oren_nayar_diffuse_bsdf") {
      if (positional != 3 || !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "oren_nayar_diffuse_bsdf expects (normal N, color albedo, "
                    "float roughness)");
      bool ok = false;
      const std::string a = closure_color_arg(op.args[first + 1], op, &ok);
      if (!ok) return false;
      const std::string rough =
          closure_float_arg(op.args[first + 2], op, &ok);
      if (!ok) return false;
      emit_closure_slot(out, pad, dst, kClosureDiffuse,
                        kClosureFlagOrenNayar, "1.0f", a,
                        closure_vec4(rough, "0.0f", "0.0f", "0.0f"));
      return true;
    }
    if (ctor == "reflection") {
      if ((positional != 1 && positional != 2) ||
          !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "reflection expects (normal N[, float eta])");
      std::string eta = "0.0f";
      if (positional == 2) {
        bool ok = false;
        eta = closure_float_arg(op.args[first + 1], op, &ok);
        if (!ok) return false;
      }
      // `reflection` is the delta (specular) mirror closure in OSL. The delta
      // flag keeps it out of the sampled finite-alpha transport set (B2b3
      // samples it as a delta event); it must not be mistaken for a
      // finite-alpha ggx lobe. A one-argument call defaults eta to 0, OSL's
      // ignore-fresnel perfect mirror.
      emit_closure_slot(out, pad, dst, kClosureMicrofacet, kClosureFlagDelta,
                        "1.0f", closure_white(),
                        closure_vec4("0.0f", "0.0f", eta, "0.0f"));
      return true;
    }
    if (ctor == "refraction") {
      if (positional != 2 || !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "refraction expects (normal N, float eta)");
      bool ok = false;
      const std::string eta = closure_float_arg(op.args[first + 1], op, &ok);
      if (!ok) return false;
      emit_closure_slot(out, pad, dst, kClosureTransmission,
                        kClosureFlagDelta, "1.0f", closure_white(),
                        closure_vec4("0.0f", "0.0f", eta, "0.0f"));
      return true;
    }
    if (ctor == "microfacet") {
      // The first positional argument is the distribution string; the two
      // stdosl overloads then take either (N,U,xalpha,yalpha,eta,refract) or
      // (N,alpha,eta,refract).
      if (positional < 1)
        return fail(op.line, op.op,
                    "microfacet expects a distribution string first");
      std::string distribution;
      if (!closure_string(op.args[first], &distribution))
        return fail(op.line, op.op,
                    "microfacet distribution must be a constant string");
      if (distribution != "ggx")
        return fail(op.line, op.op,
                    "microfacet distribution '" + distribution +
                        "' is not in the Stage B closure-packet slice (ggx "
                        "only)");
      const size_t rest = positional - 1;
      if ((rest != 6 && rest != 4) ||
          !check_closure_labels(op, first + positional))
        return fail(op.line, op.op,
                    "microfacet expects (distribution, N, U, xalpha, yalpha, "
                    "eta, refract) or (distribution, N, alpha, eta, refract)");
      std::string xalpha, yalpha, eta, refract;
      std::string aniso_angle = "0.0f";
      bool ok = false;
      if (rest == 6) {
        // B2b13: the 6-arg form names an explicit tangent U. The packet has
        // no lane for a vector, so store the tangent azimuth in `a.w`
        // relative to the hit's UV frame (Duff frame when there is none).
        const std::string n_expr =
            closure_vector_arg(op.args[first + 1], op, &ok);
        if (!ok) return false;
        const std::string u_expr =
            closure_vector_arg(op.args[first + 2], op, &ok);
        if (!ok) return false;
        aniso_angle = "osl_closure_aniso_angle(" + n_expr + ", " + u_expr +
                      ", hit.dPdu)";
        xalpha = closure_float_arg(op.args[first + 3], op, &ok);
        if (!ok) return false;
        yalpha = closure_float_arg(op.args[first + 4], op, &ok);
        if (!ok) return false;
        eta = closure_float_arg(op.args[first + 5], op, &ok);
        if (!ok) return false;
        refract = closure_float_arg(op.args[first + 6], op, &ok);
        if (!ok) return false;
      } else {
        xalpha = closure_float_arg(op.args[first + 2], op, &ok);
        if (!ok) return false;
        yalpha = xalpha;
        eta = closure_float_arg(op.args[first + 3], op, &ok);
        if (!ok) return false;
        refract = closure_float_arg(op.args[first + 4], op, &ok);
        if (!ok) return false;
      }
      emit_closure_slot(out, pad, dst, kClosureMicrofacet, 0u, "1.0f",
                        "float4(1.0f, 1.0f, 1.0f, " + aniso_angle + ")",
                        closure_vec4(xalpha, yalpha, eta, refract));
      return true;
    }

    return fail(op.line, op.op,
                "closure '" + ctor +
                    "' is not in the Stage B closure-packet slice");
  }

  bool emit_closure_arithmetic(std::ostringstream* out, const ir::Op& op,
                               const std::string& pad) {
    if (!require_args(op, 3, 3)) return false;
    const std::string& name = op.op;
    const int dst_index = op.args[0];
    if (!is_closure_value(dst_index))
      return fail(op.line, name, "closure arithmetic destination must be a "
                                 "`closure color`");
    const bool a_closure = is_closure_value(op.args[1]);
    const bool b_closure = is_closure_value(op.args[2]);
    std::string dst, a;
    if (!closure_arg(dst_index, &dst, op)) return false;

    if (name == "add") {
      if (!a_closure || !b_closure)
        return fail(op.line, name,
                    "closure addition needs two `closure color` operands");
      std::string b;
      if (!closure_arg(op.args[1], &a, op)) return false;
      if (!closure_arg(op.args[2], &b, op)) return false;
      *out << pad << dst << " = osl_closure_add(" << a << ", " << b << ");\n";
      return true;
    }

    if (name != "mul" && name != "div")
      return fail(op.line, name,
                  "operator '" + name +
                      "' is not in the Stage B closure-packet slice (use +, "
                      "*, / and mix)");

    if (a_closure == b_closure)
      return fail(op.line, name,
                  "closure " + name +
                      " needs exactly one closure operand and one scalar or "
                      "colour weight");
    if (name == "div" && !a_closure)
      return fail(op.line, name,
                  "closure division requires the closure as the numerator");
    const int closure_index = a_closure ? op.args[1] : op.args[2];
    const int weight_index = a_closure ? op.args[2] : op.args[1];
    if (!closure_arg(closure_index, &a, op)) return false;

    if (zero_int_constant(weight_index)) {
      *out << pad << dst << " = osl_closure_empty();\n";
      return true;
    }
    const TypeSpec& weight_type =
        module_.values[static_cast<size_t>(weight_index)].type;
    std::string weight;
    if (!closure_arg(weight_index, &weight, op)) return false;
    if (weight_type.base == BaseType::kColor) {
      *out << pad << dst << " = "
           << (name == "div" ? "osl_closure_divide_color(" : "osl_closure_tint(")
           << a << ", " << weight << ");\n";
      return true;
    }
    if (weight_type.base == BaseType::kFloat ||
        weight_type.base == BaseType::kInt) {
      const std::string scalar = float_arg(module_, weight_index);
      *out << pad << dst << " = "
           << (name == "div" ? "osl_closure_divide(" : "osl_closure_scale(")
           << a << ", " << scalar << ");\n";
      return true;
    }
    return fail(op.line, name,
                "closure weight has type '" + type_text(weight_type) +
                    "'; expected float, int or color");
  }

  // O2 `printf` debug-ring lowering. The reference resolves the constant
  // format string, validates it against the argument list, and expands each
  // aggregate argument to one scalar conversion per component (separated by a
  // space) with the same type coercion `llvm_gen_printf` uses. tetopath emits
  // one record per execution instead of formatting on the device: site id plus
  // raw scalar slots. Strings are compile-time text in the site metadata, so
  // they cost no slot. Everything outside that subset is a named refusal.
  bool emit_printf(std::ostringstream* out, const ir::Op& op,
                   const std::string& pad) {
    const std::string name = "printf";
    if (!is_hit_role())
      return fail(op.line, name,
                  "printf() needs the hit-payload roles (surface Stage A, "
                  "closure Stage B or pattern); the sdf role has no debug ring");
    if (op.args.empty())
      return fail(op.line, name, "printf() needs a format string");
    std::string format;
    if (!string_constant_text(op.args[0], &format))
      return fail(op.line, name,
                  "the printf format must be a compile-time string constant; "
                  "dynamic format strings are not in the O2 debug ring");

    OslPrintSite site;
    site.line = op.line;
    std::string expanded;
    std::vector<std::string> slot_exprs;
    std::vector<bool> slot_is_int;
    size_t arg = 1;  // op.args[0] is the format string
    static const char* kKnownConversions = "diouxXeEfFgGaAscmnpv";
    static const char* kUnsupportedConversions = "cmnpv";

    for (size_t i = 0; i < format.size();) {
      if (format[i] != '%') {
        expanded.push_back(format[i++]);
        continue;
      }
      if (i + 1 < format.size() && format[i + 1] == '%') {
        expanded += "%%";
        i += 2;
        continue;
      }
      size_t j = i + 1;
      while (j < format.size() &&
             std::strchr(kKnownConversions, format[j]) == nullptr) {
        if (format[j] == '*')
          return fail(op.line, name,
                      "printf '*' width/precision is not in the debug-ring "
                      "slice (it would consume an extra argument)");
        ++j;
      }
      if (j >= format.size())
        return fail(op.line, name,
                    "printf format string ends inside a conversion");
      const char conversion = format[j];
      if (std::strchr(kUnsupportedConversions, conversion) != nullptr)
        return fail(op.line, name,
                    std::string("printf conversion '%") + conversion +
                        "' is not in the debug-ring slice");
      const std::string body = format.substr(i + 1, j - i - 1);
      i = j + 1;

      if (arg >= op.args.size())
        return fail(op.line, name,
                    "printf format expects more arguments than the " +
                        std::to_string(op.args.size() - 1) + " supplied");
      const int value_index = op.args[arg++];
      const ir::Value& value = module_.values[static_cast<size_t>(value_index)];
      const auto append_conversion = [&](char conv) {
        expanded.push_back('%');
        expanded += body;
        expanded.push_back(conv);
      };
      const auto append_arg = [&](OslPrintArg::Kind kind) {
        OslPrintArg reflected;
        reflected.kind = kind;
        site.args.push_back(std::move(reflected));
      };
      const auto append_slot = [&](const std::string& expr, bool is_int) {
        slot_exprs.push_back(expr);
        slot_is_int.push_back(is_int);
      };

      if (value.type.base == BaseType::kString) {
        std::string text;
        if (!string_constant_text(value_index, &text))
          return fail(op.line, name,
                      "printf string argument '" + value.name +
                          "' must be a compile-time string constant (string "
                          "parameters, locals and closures are not in the "
                          "debug-ring slice)");
        append_conversion('s');
        OslPrintArg reflected;
        reflected.kind = OslPrintArg::Kind::kString;
        reflected.text = text;
        site.args.push_back(std::move(reflected));
      } else if (value.type.base == BaseType::kInt) {
        const char conv =
            (std::strchr("diouxX", conversion) != nullptr) ? conversion : 'd';
        append_conversion(conv);
        std::string expr;
        if (!arg_expr(module_, value_index, &expr, op.line, name)) return false;
        append_arg(OslPrintArg::Kind::kInt);
        append_slot(expr, true);
      } else if (value.type.base == BaseType::kFloat) {
        const char conv =
            (std::strchr("fFeEgGaA", conversion) != nullptr) ? conversion : 'f';
        append_conversion(conv);
        std::string expr;
        if (!arg_expr(module_, value_index, &expr, op.line, name)) return false;
        append_arg(OslPrintArg::Kind::kFloat);
        append_slot(expr, false);
      } else if (is_triple(value.type)) {
        // OSL expands a triple to three components separated by a space and
        // coerces the conversion to a float one.
        const char conv =
            (std::strchr("fFeEgGaA", conversion) != nullptr) ? conversion : 'f';
        std::string expr;
        if (!arg_expr(module_, value_index, &expr, op.line, name)) return false;
        static const char* kComponents[3] = {".x", ".y", ".z"};
        for (int component = 0; component < 3; ++component) {
          if (component != 0) expanded.push_back(' ');
          append_conversion(conv);
          append_arg(OslPrintArg::Kind::kFloat);
          append_slot(expr + kComponents[component], false);
        }
      } else {
        return fail(op.line, name,
                    "printf argument '" + value.name + "' has type '" +
                        type_text(value.type) +
                        "'; the debug ring supports scalar int/float, "
                        "color/point/vector/normal and compile-time strings");
      }
    }
    if (arg != op.args.size())
      return fail(op.line, name,
                  "printf has " + std::to_string(op.args.size() - 1) +
                      " argument(s), but the format string uses " +
                      std::to_string(arg - 1));
    if (slot_exprs.size() > kOslPrintMaxArgs)
      return fail(op.line, name,
                  "printf expands to " + std::to_string(slot_exprs.size()) +
                      " scalar slots; the debug ring caps one call at " +
                      std::to_string(kOslPrintMaxArgs));
    if (print_sites_.size() >= kOslPrintRingCapacity)
      return fail(op.line, name,
                  "the program has more printf sites than the debug ring can "
                  "address");

    site.format = std::move(expanded);
    const int site_id = static_cast<int>(print_sites_.size());
    print_sites_.push_back(std::move(site));

    const std::string slot_name = "osl_print_slot_" + std::to_string(site_id);
    const std::string record_name = "osl_print_rec_" + std::to_string(site_id);
    *out << pad << "const uint " << slot_name
         << " = osl_print_reserve(osl_print_ring);\n";
    *out << pad << "if (" << slot_name << " != 0xffffffffu) {\n";
    *out << pad << "  device OslPrintRecord &" << record_name
         << " = osl_print_ring->records[" << slot_name << "];\n";
    *out << pad << "  " << record_name << ".site = " << site_id << "u;\n";
    *out << pad << "  " << record_name << ".count = " << slot_exprs.size()
         << "u;\n";
    for (size_t slot = 0; slot < slot_exprs.size(); ++slot) {
      *out << pad << "  " << record_name << ".values[" << slot << "] = ";
      if (slot_is_int[slot])
        *out << "uint(" << slot_exprs[slot] << ");\n";
      else
        *out << "as_type<uint>(" << slot_exprs[slot] << ");\n";
    }
    *out << pad << "}\n";
    return true;
  }

  // O4 ray-type service. `raytype(name)` is the same bit test OSL emits
  // (`osl_raytype_bit`): one when the hit's ray-type mask contains the named
  // type. The transport currently carries only the camera bit, so every other
  // name is a named refusal instead of a false result on secondary rays.
  bool emit_raytype(std::ostringstream* out, const ir::Op& op,
                    const std::string& pad) {
    if (!require_args(op, 2, 2)) return false;
    if (!is_hit_role())
      return fail(op.line, "raytype",
                  "raytype() needs the hit payload (surface Stage A, closure "
                  "Stage B or pattern)");
    std::string raytype_name;
    if (!string_constant_text(op.args[1], &raytype_name))
      return fail(op.line, "raytype",
                  "raytype() requires a constant ray-type name");
    unsigned bit = 0u;
    static const struct {
      const char* name;
      unsigned bit;
    } kRayTypes[] = {
        {"camera", 1u},       {"shadow", 2u},       {"reflection", 4u},
        {"refraction", 8u},   {"diffuse", 16u},     {"glossy", 32u},
        {"subsurface", 64u},  {"displacement", 128u},
    };
    for (const auto& entry : kRayTypes)
      if (raytype_name == entry.name) bit = entry.bit;
    if (bit == 0u)
      return fail(op.line, "raytype",
                  "raytype('" + raytype_name + "') is not an OSL ray type");
    if (bit != 1u)
      return fail(op.line, "raytype",
                  "raytype('" + raytype_name +
                      "') is not in the O4 ray-type slice (only 'camera' is "
                      "transported)");
    const int dst_index = op.args[0];
    if (dst_index < 0 ||
        dst_index >= static_cast<int>(module_.values.size()))
      return fail(op.line, "raytype", "raytype() operand index is out of range");
    if (module_.values[static_cast<size_t>(dst_index)].type.base !=
        BaseType::kInt)
      return fail(op.line, "raytype", "raytype() result must be an int");
    std::string target;
    if (!arg_expr(module_, dst_index, &target, op.line, "raytype"))
      return false;
    *out << pad << target << " = int((hit.raytype & 1u) != 0u);\n";
    return true;
  }

  // O2 attribute service: `getattribute(name, data)` with the OSL result
  // protocol (1 found, 0 not found and the destination untouched). The name
  // must be a compile-time string; the emitter owns no value-dependent runtime
  // string lane. Supported names are the ones this transport can answer
  // without inventing renderer state:
  //   osl:version -> the pinned OSL language version (1.15.3 => 11503)
  //   s, t        -> the hit's texture coordinates (standard userdata)
  // Standard namespaces that need camera/object/ray state are named refusals
  // rather than silent zeros. Any other renderer-specific name is a lookup
  // miss (0), which is exactly how OSL's getattribute contract is used.
  bool emit_getattribute(std::ostringstream* out, const ir::Op& op,
                         const std::string& pad) {
    if (!is_hit_role())
      return fail(op.line, "getattribute",
                  "getattribute() needs the hit payload (surface Stage A, "
                  "closure Stage B or pattern)");
    if (op.args.size() != 3)
      return fail(op.line, "getattribute",
                  "the object and array-index getattribute forms are not in "
                  "the O2 attribute slice (use getattribute(name, data))");
    const int ok_index = op.args[0];
    const int data_index = op.args[2];
    const int name_index = op.args[1];
    if (!writable_symbol(ok_index) || !writable_symbol(data_index))
      return fail(op.line, "getattribute",
                  "the result and destination must be writable locals");
    if (module_.values[static_cast<size_t>(ok_index)].type.base !=
        BaseType::kInt)
      return fail(op.line, "getattribute",
                  "the getattribute() result must be an int");

    std::string attr;
    if (!string_constant_text(name_index, &attr)) {
      const ir::Value& name_value =
          module_.values[static_cast<size_t>(name_index)];
      if (name_value.type.base == BaseType::kString)
        return fail(op.line, "getattribute",
                    "the attribute name must be a compile-time string "
                    "constant (parameter/dynamic names are not in the O2 "
                    "attribute slice)");
      return fail(op.line, "getattribute",
                  "the attribute name must be a compile-time string "
                  "constant");
    }

    std::string ok_name;
    std::string data_name;
    if (!arg_expr(module_, ok_index, &ok_name, op.line, "getattribute"))
      return false;
    if (!arg_expr(module_, data_index, &data_name, op.line, "getattribute"))
      return false;
    const ir::Value& data = module_.values[static_cast<size_t>(data_index)];

    if (attr == "osl:version") {
      // OSL's lookup is type-exact; a differently typed destination is a
      // lookup miss, not a cast.
      if (data.type.base == BaseType::kInt) {
        *out << pad << data_name << " = " << kOslLanguageVersion << ";\n";
        *out << pad << ok_name << " = 1;\n";
      } else {
        *out << pad << ok_name << " = 0;\n";
      }
      return true;
    }
    if (attr == "s" || attr == "t") {
      // OSL's standard userdata names are the surface parameters s/t; the hit
      // payload calls the same values u/v.
      if (data.type.base == BaseType::kFloat) {
        *out << pad << data_name << " = hit." << (attr == "s" ? "u" : "v")
             << ";\n";
        *out << pad << ok_name << " = 1;\n";
      } else {
        *out << pad << ok_name << " = 0;\n";
      }
      return true;
    }

    // Merge slice P3b (90 M4): the reference shading-context vocabulary is a
    // closed 26-name set. Answer the names the OslHit payload already carries
    // and refuse the rest by name, so a probe never sees a silent zero where
    // the reference exposed camera/pixel/object state.
    if (attr == "hit:smooth-normal") {
      if (data.type.base == BaseType::kNormal) {
        *out << pad << data_name << " = hit.N;\n";
        *out << pad << ok_name << " = 1;\n";
      } else {
        *out << pad << ok_name << " = 0;\n";
      }
      return true;
    }
    if (attr == "shutter") {
      if (data.type.base == BaseType::kFloat) {
        *out << pad << data_name << " = hit.time;\n";
        *out << pad << ok_name << " = 1;\n";
      } else {
        *out << pad << ok_name << " = 0;\n";
      }
      return true;
    }
    if (attr.rfind("hit:", 0) == 0) {
      return fail(op.line, "getattribute",
                  "hit attribute '" + attr +
                      "' is not in the O2 hit payload (only hit:smooth-normal "
                      "is carried; t/pathlength/uv/object/instance lanes need "
                      "transport fields)");
    }
    if (attr.rfind("shutter_", 0) == 0) {
      return fail(op.line, "getattribute",
                  "shutter phase attribute '" + attr +
                      "' needs a shutter-interval contract that the O2 hit "
                      "payload does not carry");
    }
    if (attr.rfind("pixel:", 0) == 0)
      return fail(op.line, "getattribute",
                  "pixel attribute '" + attr +
                      "' needs film pixel state that is not in the O2 hit "
                      "payload");
    if (attr.rfind("color:", 0) == 0)
      return fail(op.line, "getattribute",
                  "colour attribute '" + attr +
                      "' needs spectral lane state that is not in the O2 hit "
                      "payload");

    if (attr.rfind("camera:", 0) == 0)
      return fail(op.line, "getattribute",
                  "camera attribute '" + attr +
                      "' needs camera state that is not in the O2 hit "
                      "payload");
    if (attr.rfind("shader:", 0) == 0)
      return fail(op.line, "getattribute",
                  "string attribute '" + attr +
                      "' is not in the O2 attribute slice (GPU programs carry "
                      "no string values)");
    if (attr.rfind("geom:", 0) == 0)
      return fail(op.line, "getattribute",
                  "geometry attribute '" + attr +
                      "' needs per-object binding, which is not in the O2 "
                      "attribute slice");
    if (attr.rfind("ray:", 0) == 0)
      return fail(op.line, "getattribute",
                  "ray attribute '" + attr +
                      "' needs the trace() service, which is not in the O2 "
                      "attribute slice");

    // Renderer-specific or user attribute: the attribute is absent from this
    // program's hit payload, so report the documented "not found" result and
    // leave the destination untouched.
    *out << pad << ok_name << " = 0;\n";
    return true;
  }

  // O2 attribute service: `isconnected(parameter)`. Shader-group connections
  // are Tier 2, so no parameter is connected to an earlier or later layer and
  // the result is always 0. `oslc` leaves the op in the IR at `-O0`, so the
  // emitter answers it instead of refusing a construct the runtime can decide.
  bool emit_isconnected(std::ostringstream* out, const ir::Op& op,
                        const std::string& pad) {
    if (!require_args(op, 2, 2)) return false;
    const int dst_index = op.args[0];
    if (!writable_symbol(dst_index) ||
        module_.values[static_cast<size_t>(dst_index)].type.base !=
            BaseType::kInt)
      return fail(op.line, "isconnected",
                  "the isconnected() result must be a writable int local");
    std::string dst;
    if (!arg_expr(module_, dst_index, &dst, op.line, "isconnected"))
      return false;
    *out << pad << dst << " = 0;\n";
    return true;
  }

  // O2 attribute service: `isconstant(expr)`. The straight-line emitter has no
  // constant-propagation pass, so only a value the `.oso` marks as a `const`
  // symbol is known constant. A parameter, global, temp or local is reported
  // as not constant; OSL's runtime optimizer may fold more, and that remains
  // a documented difference rather than a silent claim.
  bool emit_isconstant(std::ostringstream* out, const ir::Op& op,
                       const std::string& pad) {
    if (!require_args(op, 2, 2)) return false;
    const int dst_index = op.args[0];
    if (!writable_symbol(dst_index) ||
        module_.values[static_cast<size_t>(dst_index)].type.base !=
            BaseType::kInt)
      return fail(op.line, "isconstant",
                  "the isconstant() result must be a writable int local");
    const int value_index = op.args[1];
    if (value_index < 0 ||
        value_index >= static_cast<int>(module_.values.size()))
      return fail(op.line, "isconstant",
                  "isconstant() operand is out of range");
    std::string dst;
    if (!arg_expr(module_, dst_index, &dst, op.line, "isconstant"))
      return false;
    *out << pad << dst << " = "
         << (module_.values[static_cast<size_t>(value_index)].is_constant ? 1
                                                                         : 0)
         << ";\n";
    return true;
  }

  bool emit_op(std::ostringstream* out, const ir::Op& op, int indent) {
    const std::string pad(static_cast<size_t>(indent) * 2, ' ');
    const std::string& name = op.op;
    if (op.line > 0) *out << pad << "// @osl " << op.line << '\n';

    if (name == "assign") {
      if (!require_args(op, 2, 2)) return false;
      std::string dst, src;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (is_closure_value(op.args[0]) && zero_int_constant(op.args[1])) {
        *out << pad << dst << " = osl_closure_empty();\n";
        return true;
      }
      if (!arg_expr(module_, op.args[1], &src, op.line, name)) return false;
      // `matrix(f)` lowers to `assign <matrix> <float>`; OSL defines it as the
      // diagonal matrix with f on the diagonal. A plain `dst = f` would not
      // compile as a float4x4.
      const TypeSpec& dst_type =
          module_.values[static_cast<size_t>(op.args[0])].type;
      const TypeSpec& src_type =
          module_.values[static_cast<size_t>(op.args[1])].type;
      if (dst_type.base == BaseType::kMatrix &&
          src_type.base == BaseType::kFloat) {
        *out << pad << dst << " = float4x4("
             << "float4(" << src << ", 0.0f, 0.0f, 0.0f), "
             << "float4(0.0f, " << src << ", 0.0f, 0.0f), "
             << "float4(0.0f, 0.0f, " << src << ", 0.0f), "
             << "float4(0.0f, 0.0f, 0.0f, " << src << "));\n";
        return true;
      }
      // OSL's `assign` converts between scalar int and float (for example
      // `int(Fac * 10.0)` lowers to `assign <int> <float>`); MSL rejects that
      // implicit conversion, so spell the cast.
      if (dst_type.base == BaseType::kInt &&
          src_type.base == BaseType::kFloat) {
        *out << pad << dst << " = int(" << src << ");\n";
        return true;
      }
      if (dst_type.base == BaseType::kFloat &&
          src_type.base == BaseType::kInt) {
        *out << pad << dst << " = float(" << src << ");\n";
        return true;
      }
      // OSL replicates a scalar into a color/point/vector/normal (`vector v =
      // 0`, a float passed to a triple formal). MSL needs the splat spelled.
      if (dst_type.array_len == 0 && is_triple(dst_type) &&
          src_type.array_len == 0 &&
          (src_type.base == BaseType::kInt ||
           src_type.base == BaseType::kFloat)) {
        *out << pad << dst << " = float3(float(" << src << "));\n";
        return true;
      }
      *out << pad << dst << " = " << src << ";\n";
      return true;
    }

    if (name == "closure") return emit_closure_constructor(out, op, pad);

    if (name == "add" || name == "mul" || name == "div" || name == "sub") {
      bool closure_involved = is_closure_value(op.args.empty() ? -1 : op.args[0]);
      for (size_t i = 1; i < op.args.size() && !closure_involved; ++i)
        closure_involved = is_closure_value(op.args[i]);
      if (closure_involved) return emit_closure_arithmetic(out, op, pad);
    }

    if (name == "compref") {
      if (!require_args(op, 3, 3)) return false;
      if (is_closure_value(op.args[1]))
        return fail(op.line, name,
                    "closure values have no components; closure arrays and "
                    "component access are not in the Stage B slice");
      std::string dst, agg;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &agg, op.line, name)) return false;
      int index = 0;
      if (!constant_int(module_, op.args[2], &index))
        return fail(op.line, name, "component index must be a constant int");
      if (index < 0 || index > 2)
        return fail(op.line, name, "component index " + std::to_string(index) +
                                      " is outside a 3-vector");
      const char* component = index == 0 ? "x" : index == 1 ? "y" : "z";
      *out << pad << dst << " = " << agg << '.' << component << ";\n";
      return true;
    }

    if (name == "compassign") {
      if (!require_args(op, 3, 3)) return false;
      if (is_closure_value(op.args[0]))
        return fail(op.line, name,
                    "closure values have no components; closure arrays and "
                    "component assignment are not in the Stage B slice");
      std::string agg, src;
      if (!arg_expr(module_, op.args[0], &agg, op.line, name)) return false;
      int index = 0;
      if (!constant_int(module_, op.args[1], &index))
        return fail(op.line, name, "component index must be a constant int");
      if (index < 0 || index > 2)
        return fail(op.line, name, "component index " + std::to_string(index) +
                                      " is outside a 3-vector");
      if (!arg_expr(module_, op.args[2], &src, op.line, name)) return false;
      const char* component = index == 0 ? "x" : index == 1 ? "y" : "z";
      *out << pad << agg << '.' << component << " = " << src << ";\n";
      return true;
    }

    if (name == "aref") {
      if (!require_args(op, 3, 3)) return false;
      std::string dst, agg, index;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &agg, op.line, name)) return false;
      if (!arg_expr(module_, op.args[2], &index, op.line, name)) return false;
      *out << pad << dst << " = " << agg << '[' << index << "];\n";
      return true;
    }

    if (name == "aassign") {
      // `aassign <array> <index> <value>`: OSL's element-wise array store.
      // oslc lowers `float a[3] = {x, y, z}` to three of these, and the IR
      // keeps fixed-size locals as MSL arrays, so the store is direct.
      if (!require_args(op, 3, 3)) return false;
      std::string agg, index, src;
      if (!arg_expr(module_, op.args[0], &agg, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &index, op.line, name)) return false;
      if (!arg_expr(module_, op.args[2], &src, op.line, name)) return false;
      *out << pad << agg << '[' << index << "] = " << src << ";\n";
      return true;
    }

    if (name == "color" && op.args.size() == 5) {
      // `color("hsv", h, s, v)` is the string colour-space constructor. Only
      // HSV is in this slice; the name is a compile-time string, so another
      // space is a named refusal rather than a silent RGB reinterpretation.
      std::string space;
      if (!string_constant_text(op.args[1], &space))
        return fail(op.line, name,
                    "colour-space name must be a compile-time string");
      if (space != "hsv")
        return fail(op.line, name,
                    "colour space '" + space +
                        "' is not in the O6 slice (only hsv)");
      std::string dst, h, s, v;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[2], &h, op.line, name)) return false;
      if (!arg_expr(module_, op.args[3], &s, op.line, name)) return false;
      if (!arg_expr(module_, op.args[4], &v, op.line, name)) return false;
      *out << pad << dst << " = osl_hsv_to_rgb(float3(" << h << ", " << s
           << ", " << v << "));\n";
      return true;
    }

    if (name == "vector" || name == "point" || name == "color" ||
        name == "normal") {
      if (!require_args(op, 2, 4)) return false;
      std::string dst;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      std::string args;
      for (size_t i = 1; i < op.args.size(); ++i) {
        if (i > 1) args += ", ";
        args += float_arg(module_, op.args[i]);
      }
      *out << pad << dst << " = float3(" << args << ");\n";
      return true;
    }

    if (name == "matrix") {
      if (op.args.size() != 17)
        return fail(op.line, name,
                    "named-space matrix() needs object/world/camera matrices "
                    "in the hit payload; only the 16-scalar and float diagonal "
                    "forms are in the O2 projection slice");
      std::string dst;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      *out << pad << dst << " = float4x4(";
      for (int row = 0; row < 4; ++row) {
        if (row) *out << ", ";
        *out << "float4(";
        for (int col = 0; col < 4; ++col) {
          if (col) *out << ", ";
          *out << float_arg(module_, op.args[static_cast<size_t>(1 + row * 4 + col)]);
        }
        *out << ")";
      }
      *out << ");\n";
      return true;
    }

    if (name == "transpose" || name == "determinant") {
      if (!require_args(op, 2, 2)) return false;
      std::string dst, src;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &src, op.line, name)) return false;
      if (name == "transpose") {
        if (module_.values[static_cast<size_t>(op.args[1])].type.base !=
            BaseType::kMatrix)
          return fail(op.line, name, "transpose() needs a matrix operand");
        *out << pad << dst << " = transpose(" << src << ");\n";
      } else {
        if (module_.values[static_cast<size_t>(op.args[1])].type.base !=
            BaseType::kMatrix)
          return fail(op.line, name, "determinant() needs a matrix operand");
        *out << pad << dst << " = determinant(" << src << ");\n";
      }
      return true;
    }

    if (name == "neg" || name == "not" || name == "compl") {
      if (!require_args(op, 2, 2)) return false;
      if (is_closure_value(op.args[1]))
        return fail(op.line, name,
                    "operator '" + name +
                        "' is not in the Stage B closure-packet slice (scale "
                        "a closure with `*`)");
      std::string dst, src;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &src, op.line, name)) return false;
      if (name == "neg") {
        *out << pad << dst << " = -" << src << ";\n";
      } else if (name == "not") {
        *out << pad << dst << " = ((" << src << ") == 0) ? 1 : 0;\n";
      } else {
        *out << pad << dst << " = ~" << src << ";\n";
      }
      return true;
    }

    if (name == "eq" || name == "neq" || name == "gt" || name == "ge" ||
        name == "lt" || name == "le") {
      if (!require_args(op, 3, 3)) return false;
      if (is_closure_value(op.args[1]) || is_closure_value(op.args[2]))
        return fail(op.line, name,
                    "closure comparison is not in the Stage B closure-packet "
                    "slice");
      std::string dst, a, b;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &a, op.line, name)) return false;
      if (!arg_expr(module_, op.args[2], &b, op.line, name)) return false;
      const char* symbol = name == "eq"   ? "=="
                           : name == "neq" ? "!="
                           : name == "gt"  ? ">"
                           : name == "ge"  ? ">="
                           : name == "lt"  ? "<"
                                           : "<=";
      *out << pad << dst << " = ((" << a << ") " << symbol << " (" << b
           << ")) ? 1 : 0;\n";
      return true;
    }

    struct Binary {
      const char* op;
      const char* symbol;
    };
    static const Binary kBinary[] = {
        {"add", "+"}, {"sub", "-"}, {"mul", "*"}, {"div", "/"},
        {"and", "&&"}, {"or", "||"}, {"bitand", "&"}, {"bitor", "|"},
        {"xor", "^"}, {"shl", "<<"}, {"shr", ">>"},
    };
    for (const Binary& binary : kBinary) {
      if (name == binary.op) {
        for (size_t i = 0; i < op.args.size(); ++i) {
          if (is_closure_value(op.args[i]))
            return fail(op.line, name,
                        "operator '" + name +
                            "' is not in the Stage B closure-packet slice");
        }
      }
    }
    for (const Binary& binary : kBinary) {
      if (name != binary.op) continue;
      if (!require_args(op, 3, 3)) return false;
      std::string dst, a, b;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &a, op.line, name)) return false;
      if (!arg_expr(module_, op.args[2], &b, op.line, name)) return false;
      *out << pad << dst << " = (" << a << ") " << binary.symbol << " (" << b
           << ");\n";
      return true;
    }

    if (name == "mod") {
      if (!require_args(op, 3, 3)) return false;
      std::string dst, a, b;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &a, op.line, name)) return false;
      if (!arg_expr(module_, op.args[2], &b, op.line, name)) return false;
      const bool ints =
          module_.values[static_cast<size_t>(op.args[1])].type.base ==
          BaseType::kInt;
      if (ints)
        *out << pad << dst << " = (" << a << ") % (" << b << ");\n";
      else
        *out << pad << dst << " = fmod(" << a << ", " << b << ");\n";
      return true;
    }

    // OSL's `hypot(x, y)` is stdosl's `sqrt(x*x + y*y)`; MSL has no `hypot`.
    if (name == "hypot") {
      if (!require_args(op, 3, 3)) return false;
      std::string dst, a, b;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &a, op.line, name)) return false;
      if (!arg_expr(module_, op.args[2], &b, op.line, name)) return false;
      *out << pad << dst << " = sqrt((" << a << ") * (" << a << ") + (" << b
           << ") * (" << b << "));\n";
      return true;
    }

    struct Call {
      const char* op;
      const char* msl;
    };
    static const Call kCalls[] = {
        {"min", "min"},
        {"max", "max"},
        {"clamp", "clamp"},
        {"mix", "mix"},
        {"smoothstep", "smoothstep"},
        {"pow", "pow"},
        {"atan2", "atan2"},
        {"fmod", "fmod"},
        {"distance", "distance"},
        {"dot", "dot"},
        {"cross", "cross"},
        {"length", "length"},
        {"normalize", "normalize"},
        {"acos", "acos"},
        {"asin", "asin"},
        {"atan", "atan"},
        {"sin", "sin"},
        {"cos", "cos"},
        {"tan", "tan"},
        {"sinh", "sinh"},
        {"cosh", "cosh"},
        {"tanh", "tanh"},
        {"sqrt", "sqrt"},
        {"inversesqrt", "rsqrt"},
        {"cbrt", "cbrt"},
        {"exp", "exp"},
        {"exp2", "exp2"},
        {"log", "log"},
        {"log2", "log2"},
        {"log10", "log10"},
        {"abs", "abs"},
        {"fabs", "fabs"},
        {"floor", "floor"},
        {"ceil", "ceil"},
        {"round", "round"},
        {"trunc", "trunc"},
        {"sign", "sign"},
        {"degrees", "degrees"},
        {"radians", "radians"},
    };
    for (const Call& call : kCalls) {
      if (name != call.op) continue;
      if (op.args.size() < 2)
        return fail(op.line, name, "missing destination");
      std::string dst;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (name == "length" && op.args.size() == 2 &&
          module_.values[static_cast<size_t>(op.args[1])].type.base ==
              BaseType::kFloat) {
        std::string src;
        if (!arg_expr(module_, op.args[1], &src, op.line, name)) return false;
        *out << pad << dst << " = fabs(" << src << ");\n";
        return true;
      }
      std::string args;
      for (size_t i = 1; i < op.args.size(); ++i) {
        if (i > 1) args += ", ";
        args += float_arg(module_, op.args[i]);
      }
      *out << pad << dst << " = " << call.msl << '(' << args << ");\n";
      return true;
    }

    if (name == "sqr") {
      if (!require_args(op, 2, 2)) return false;
      std::string dst, src;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &src, op.line, name)) return false;
      *out << pad << dst << " = (" << src << ") * (" << src << ");\n";
      return true;
    }

    if (name == "select") {
      if (!require_args(op, 4, 4)) return false;
      std::string dst, cond, a, b;
      if (!arg_expr(module_, op.args[0], &dst, op.line, name)) return false;
      if (!arg_expr(module_, op.args[1], &cond, op.line, name)) return false;
      if (!arg_expr(module_, op.args[2], &a, op.line, name)) return false;
      if (!arg_expr(module_, op.args[3], &b, op.line, name)) return false;
      *out << pad << dst << " = ((" << cond << ") != 0) ? (" << a << ") : ("
           << b << ");\n";
      return true;
    }

    if (name == "useparam") return true;  // structural marker only

    // Textures, rays, messages, closures, differentials, and the noise family
    // are documented Tier 0/1 runtime slices, but they are not part of the O1
    // arithmetic/control-flow core. Name the slice instead of silently
    // miscompiling them.
    if (name == "texture" || name == "texture3d" || name == "environment")
      return emit_texture(out, op, name, pad);
    if (name == "gettextureinfo")
      return emit_gettextureinfo(out, op, pad);
    if (name == "raytype") return emit_raytype(out, op, pad);
    if (name == "getattribute")
      return emit_getattribute(out, op, pad);
    if (name == "isconnected") return emit_isconnected(out, op, pad);
    if (name == "isconstant") return emit_isconstant(out, op, pad);
    if (name == "trace")
      return fail(op.line, name,
                  "trace() needs the device ray query and is not in the O2 "
                  "attribute slice");
    if (name == "Dx" || name == "Dy" || name == "Dz" ||
        name == "filterwidth" || name == "calculatenormal" ||
        name == "displace" || name == "bump" || name == "area")
      return emit_differential(out, op, name, pad);
    if (name == "printf") return emit_printf(out, op, pad);
    if (name == "setmessage" || name == "getmessage" || name == "fprintf" ||
        name == "warning" || name == "error" || name == "format")
      return fail(op.line, name,
                  "messages/formatting are not in the O2 debug ring (only "
                  "printf() is)");
    if (is_noise_op(name))
      return emit_noise(out, op, name, pad);
    if (name == "transform" || name == "transformv" || name == "transformn")
      return emit_transform(out, op, name, pad);
    if (name == "spline" || name == "splineinverse")
      return emit_spline(out, op, name, pad);
    if (name == "transformu" || name == "transformc")
      return fail(op.line, name,
                  "colour-space transformc() and unit-conversion transformu() "
                  "are not in the O2 helpers (spline/splineinverse and the "
                  "matrix and object/world/camera named-space forms of "
                  "transform() are supported)");

    return fail(op.line, name, "opcode is not supported by the O1 emitter");
  }

  std::string source_map_json() const {
    std::ostringstream out;
    out << "[";
    std::istringstream in(artifact_->source);
    std::string line;
    int line_no = 0;
    bool first = true;
    while (std::getline(in, line)) {
      ++line_no;
      const size_t marker = line.find("// @osl ");
      if (marker == std::string::npos) continue;
      const int osl_line = std::atoi(line.c_str() + marker + 8);
      if (osl_line <= 0) continue;
      if (!first) out << ", ";
      first = false;
      // The marker is its own line; the generated statement is the next one.
      out << "{\"msl_line\": " << (line_no + 1) << ", \"osl_line\": " << osl_line
          << "}";
    }
    out << "]";
    return out.str();
  }

  std::string manifest() const {
    std::ostringstream out;
    out << "{\n";
    out << "  \"schema\": 1,\n";
    out << "  \"kind\": \"osl_msl\",\n";
    out << "  \"shader\": " << quote(module_.shader_name) << ",\n";
    out << "  \"role\": " << quote(options_.role) << ",\n";
    // Plan provenance (design/65 F6): which front end produced the program.
    // Keys are omitted when unset so standalone emitter callers' manifests
    // stay byte-identical to the pre-F6 shape.
    if (!options_.source_kind.empty())
      out << "  \"source_kind\": " << quote(options_.source_kind) << ",\n";
    if (!options_.frontend_version.empty())
      out << "  \"frontend_version\": " << quote(options_.frontend_version)
          << ",\n";
    out << "  \"entry\": " << quote(entry_name()) << ",\n";
    if (is_surface() || is_closure() || is_pattern())
      out << "  \"link_entry\": " << quote(link_entry_name()) << ",\n";
    out << "  \"params_struct\": " << quote(params_name()) << ",\n";
    out << "  \"result_struct\": " << quote(result_name()) << ",\n";
    if (is_surface()) {
      out << "  \"stage\": \"A\",\n";
      out << "  \"hit_struct\": \"OslHit\",\n";
      out << "  \"slot_mask\": " << surface_mask_ << ",\n";
      out << "  \"slots\": [";
      for (size_t i = 0; i < surface_slots_.size(); ++i) {
        const SurfaceSlot& slot = surface_slots_[i];
        if (i) out << ",";
        out << "\n    {\"slot\": " << quote(slot.field)
            << ", \"output\": " << quote(slot.output_name)
            << ", \"mask\": " << slot.bit << "}";
      }
      if (!surface_slots_.empty()) out << "\n  ";
      out << "],\n";
    }
    if (is_closure()) {
      out << "  \"stage\": \"B\",\n";
      out << "  \"hit_struct\": \"OslHit\",\n";
      out << "  \"closure_output\": " << quote(closure_output_) << ",\n";
      out << "  \"closure_slots\": " << kClosureSlots << ",\n";
      out << "  \"closure_packet_bytes\": " << kClosurePacketBytes << ",\n";
      out << "  \"closure_type_mask\": " << closure_type_mask_ << ",\n";
      out << "  \"closure_types\": [";
      bool first_type = true;
      for (uint32_t type = 0; type < kOslClosureTypeCount; ++type) {
        if ((closure_type_mask_ & osl_closure_type_bit(type)) == 0) continue;
        if (!first_type) out << ", ";
        first_type = false;
        out << quote(kOslClosureTypeNames[type]);
      }
      out << "],\n";
      out << "  \"closure_flag_mask\": " << closure_flag_mask_ << ",\n";
      out << "  \"closure_flags\": [";
      bool first_flag = true;
      for (uint32_t flag = 0; flag < kOslClosureFlagCount; ++flag) {
        if ((closure_flag_mask_ & (1u << flag)) == 0) continue;
        if (!first_flag) out << ", ";
        first_flag = false;
        out << quote(kOslClosureFlagNames[flag]);
      }
      out << "],\n";
    }
    if (is_pattern()) {
      out << "  \"stage\": \"pattern\",\n";
      out << "  \"hit_struct\": \"OslHit\",\n";
      out << "  \"pattern_outputs\": [";
      for (size_t i = 0; i < module_.outputs.size(); ++i) {
        const ir::Value& value =
            module_.values[static_cast<size_t>(module_.outputs[i])];
        std::string msl;
        msl_type(value.type, &msl);
        if (i) out << ",";
        out << "\n    {\"order\": " << i
            << ", \"name\": " << quote(value.name)
            << ", \"field\": " << quote(mangle(value.name))
            << ", \"type\": " << quote(type_text(value.type))
            << ", \"msl\": " << quote(msl)
            << ", \"components\": "
            << (is_vector_like(value.type.base) ? 3 : 1)
            << ", \"is_int\": "
            << (value.type.base == BaseType::kInt ? "true" : "false")
            << "}";
      }
      if (!module_.outputs.empty()) out << "\n  ";
      out << "],\n";
    }
    out << "  \"closure_count\": " << module_.closure_count << ",\n";
    out << "  \"source_ops\": " << module_.source_ops << ",\n";
    out << "  \"hash\": " << quote(hex_hash(ir::hash_ir(module_))) << ",\n";
    out << "  \"ir_hash\": " << quote(hex_hash(ir::hash_ir(module_))) << ",\n";
    // Specialization wave (design/29 §7.1): ABI-only grouping key for the
    // M2 visible-function-table dispatch. The content hash above stays the
    // per-program function selector inside the table.
    const std::string param_tail = type_tail(module_, transport_params_);
    // Stage A has one closed result ABI (`OslSurface`), so every surface
    // program with the same parameter tail shares a wave regardless of which
    // slots it declares. The slot mask is recorded separately above. Texture
    // bindings are call-ABI facts (one entry parameter per unique image), so
    // they split the wave: `A` for none, `At<n>` for n bindings.
    std::string output_tail;
    if (is_surface())
      output_tail =
          textures_.empty() ? "A" : "At" + std::to_string(textures_.size());
    else if (is_closure())
      output_tail =
          textures_.empty() ? "B" : "Bt" + std::to_string(textures_.size());
    else if (is_pattern()) {
      // Pattern results are per-program structs, so the type tail keeps the
      // value shape; texture bindings are call-ABI facts and split the wave.
      output_tail = type_tail(module_, module_.outputs);
      if (!textures_.empty())
        output_tail += "t" + std::to_string(textures_.size());
    } else
      output_tail = type_tail(module_, module_.outputs);
    out << "  \"param_tail\": " << quote(param_tail) << ",\n";
    out << "  \"output_tail\": " << quote(output_tail) << ",\n";
    out << "  \"wave_key\": "
        << quote(shader_wave_key(options_.prefix,
                                 options_.role,
                                 param_tail + "@" + output_tail))
        << ",\n";
    out << "  \"source_map\": " << source_map_json() << ",\n";
    out << "  \"param_block_bytes\": " << param_block_bytes() << ",\n";
    out << "  \"params\": [";
    const std::vector<ParamOffset> layout = param_layout();
    for (size_t i = 0; i < transport_params_.size(); ++i) {
      const ir::Value& value =
          module_.values[static_cast<size_t>(transport_params_[i])];
      std::string msl;
      msl_type(value.type, &msl);
      if (i) out << ",";
      out << "\n    {\"order\": " << i << ", \"name\": " << quote(value.name)
          << ", \"type\": " << quote(type_text(value.type))
          << ", \"msl\": " << quote(msl)
          << ", \"offset\": " << layout[i].offset
          << ", \"bytes\": " << layout[i].bytes << "}";
    }
    if (!transport_params_.empty()) out << "\n  ";
    out << "],\n";
    out << "  \"outputs\": [";
    for (size_t i = 0; i < module_.outputs.size(); ++i) {
      const ir::Value& value =
          module_.values[static_cast<size_t>(module_.outputs[i])];
      std::string msl;
      msl_type(value.type, &msl);
      if (i) out << ",";
      out << "\n    {\"order\": " << i << ", \"name\": " << quote(value.name)
          << ", \"type\": " << quote(type_text(value.type))
          << ", \"msl\": " << quote(msl) << "}";
    }
    if (!module_.outputs.empty()) out << "\n  ";
    out << "],\n";
    // O2 debug ring: one entry per `printf` call site in source order. The GPU
    // record stores only the site index and raw scalar slots; the host formats
    // the line from this metadata. String arguments carry their compile-time
    // text here and consume no slot.
    out << "  \"print_sites\": [";
    for (size_t i = 0; i < print_sites_.size(); ++i) {
      const OslPrintSite& site = print_sites_[i];
      if (i) out << ",";
      out << "\n    {\"line\": " << site.line << ", \"format\": "
          << quote(site.format) << ", \"args\": [";
      for (size_t a = 0; a < site.args.size(); ++a) {
        if (a) out << ", ";
        out << "{\"kind\": ";
        switch (site.args[a].kind) {
          case OslPrintArg::Kind::kInt: out << "\"int\""; break;
          case OslPrintArg::Kind::kFloat: out << "\"float\""; break;
          case OslPrintArg::Kind::kString:
            out << "\"string\", \"text\": " << quote(site.args[a].text);
            break;
        }
        out << "}";
      }
      out << "]}";
    }
    if (!print_sites_.empty()) out << "\n  ";
    out << "]\n";
    out << "}\n";
    return out.str();
  }

  const ir::Module& module_;
  const MslEmitOptions& options_;
  MslArtifact* artifact_;
  MslError* error_;
  int next_loop_id_ = 0;
  int next_inline_id_ = 0;
  int next_texture_sample_ = 0;
  bool uses_noise_ = false;
  bool uses_matrix_ = false;
  bool uses_color_space_ = false;
  bool uses_spline_ = false;
  // Input parameters that own parameter-block storage. Struct aggregates are
  // containers: only their dotted fields are packed and bound.
  std::vector<int> transport_params_;
  // String input parameters are plan-time constants: they never enter the
  // constant block and are usable only as texture/environment filenames.
  std::vector<int> string_params_;
  std::vector<MslTexture> textures_;
  std::vector<OslPrintSite> print_sites_;
  std::vector<SurfaceSlot> surface_slots_;
  uint32_t surface_mask_ = 0;
  std::string closure_output_;
  // True when `closure_output_` names the writable `Ci` global instead of an
  // explicit `output closure color` parameter.
  bool closure_global_output_ = false;
  // Compile-time set of `OslClosureSlot::type` values the program can emit.
  // Reflected as `closure_type_mask` so the runtime can refuse a program whose
  // lobes it cannot integrate before the first hit.
  uint32_t closure_type_mask_ = 0;
  // OR of `OslClosureSlot::flags` over every emitted slot. A delta lobe needs
  // a different integrator than a thin-wall pass-through, so the plan gates on
  // this too.
  uint32_t closure_flag_mask_ = 0;
};

}  // namespace

bool emit_msl(const ir::Module& module, const MslEmitOptions& options,
              MslArtifact* out, MslError* err) {
  if (!out) return false;
  *out = MslArtifact();
  MslError local;
  Emitter emitter(module, options, out, err ? err : &local);
  if (!emitter.emit()) {
    *out = MslArtifact();
    return false;
  }
  return true;
}

}  // namespace tetopath::osl
