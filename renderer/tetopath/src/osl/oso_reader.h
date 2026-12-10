// tetopath — .oso reader (docs/design/29 §2, docs/design/29-osl-gpu-compiler.md O0).
//
// `.oso` is the serialized OSL IR emitted by `oslc`. It is a line-oriented,
// assembly-like text format: a header, a shader declaration, a symbol table,
// and one or more `code` sections of instructions. This reader is deliberately
// independent of OSL, LLVM, and Metal: it produces a plain C++ model that the
// SSA IR and MSL emitter consume later.
//
// The parser follows OSL 1.15's `osogram.y`/`osolex.l` grammar, but it does not
// link or copy OSL. Unknown opcodes are errors, not skipped: a golden corpus is
// the contract, and a compiler upgrade must be a deliberate change.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tetopath::osl {

enum class SymbolKind {
  kParam,
  kOutputParam,
  kGlobal,
  kLocal,
  kTemp,
  kConst,
};

enum class BaseType {
  kVoid,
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
};

struct TypeSpec {
  BaseType base = BaseType::kVoid;
  std::string struct_name;  // set when base == kStruct
  bool closure = false;     // `closure color`, `closure struct`, ...
  int array_len = 0;        // 0 = scalar, -1 = unsized, >0 = fixed length
};

// A default value in the symbol table. The writer emits integral floats as
// integers (`float x = 1` becomes `1`), so keep the literal kind and the text;
// consumers interpret it against TypeSpec.
struct DefaultValue {
  enum class Kind { kInt, kFloat, kString } kind = Kind::kInt;
  std::string text;  // unescaped string content for kString, literal otherwise
};

struct Hint {
  std::string name;   // without '%', e.g. "read", "argrw", "meta"
  std::string value;  // raw text inside {...}, if present
  bool has_value = false;
};

struct Symbol {
  SymbolKind kind = SymbolKind::kParam;
  TypeSpec type;
  std::string name;
  std::vector<DefaultValue> defaults;
  std::vector<Hint> hints;
  int read_first = 0;
  int read_last = 0;
  int write_first = 0;
  int write_last = 0;
  bool has_read = false;
  bool has_write = false;
  bool has_derivs = false;
};

struct Instruction {
  int label = -1;
  std::string section;
  std::string op;
  std::vector<std::string> args;
  std::vector<int> jumps;
  std::vector<Hint> hints;
  int line = 0;
  std::string argrw;
};

struct Program {
  std::string spec;  // "OpenShadingLanguage"
  int version_major = 0;
  int version_minor = 0;
  std::string shader_type;  // "shader", "surface", "displacement", ...
  std::string name;
  std::vector<Symbol> symbols;
  std::vector<std::string> sections;
  std::vector<Instruction> instructions;
};

struct ParseError {
  int line = 0;
  std::string message;

  std::string format() const {
    if (line > 0)
      return "line " + std::to_string(line) + ": " + message;
    return message;
  }
};

// Parse `.oso` text or a file. Returns false and fills `*err` on malformed
// input or an unknown opcode.
bool parse_oso(const std::string& text, Program* out, ParseError* err);
bool parse_oso_file(const std::string& path, Program* out, ParseError* err);

// True for OSL 1.15 opcodes plus the loop/goto vocabulary used by older
// compilers (1.11). This is a vocabulary check, not a lowering promise.
bool is_known_opcode(const std::string& op);

// Stable, machine-independent text form used by the golden corpus. Absolute
// `%filename` hints are omitted; `%line`, `%argrw`, defaults, and read/write
// ranges are retained.
std::string canonical_dump(const Program& program);

// FNV-1a 64 over canonical_dump(); the corpus stores this hex value.
uint64_t canonical_hash(const Program& program);

// Convenience for diagnostics: "param", "oparam", "global", ...
const char* symbol_kind_name(SymbolKind kind);
const char* base_type_name(BaseType type);

}  // namespace tetopath::osl
