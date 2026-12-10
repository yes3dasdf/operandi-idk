// tetopath — OSL corpus lowering probe (docs/design/29-osl-gpu-compiler.md O6,
// docs/design/osomsl.md §8 / §12 item 3).
//
// This is the compiled half of the corpus classification. It reads one or more
// `.oso` files, builds the structured IR, and tries the roles the emitter
// exposes (`surface`, `pattern`, `closure`, `sdf`), printing one tab-separated
// line per file:
//
//   ok       <file>  <role>  <entry>   the program lowers in that role
//   refused  <file>  <role>  <error>   the preferred role named a refusal
//   parse    <file>  -       <error>   the reader rejected the file
//
// It never compiles MSL and never invokes Metal; corpus classification is
// about the compiler surface, not the device. `tools/osl_compat.py` drives it
// when the pinned `oslc` is available and falls back to the source inventory
// otherwise. The probe supplies fixed `gettextureinfo` metadata so a query is
// classified by the emitter's support, not by whether the corpus image happens
// to be checked in.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "osl/ir.h"
#include "osl/msl_emitter.h"
#include "osl/oso_reader.h"

using namespace tetopath;
using namespace tetopath::osl;

namespace {

std::string one_line(std::string text) {
  for (char& c : text) {
    if (c == '\t' || c == '\n' || c == '\r') c = ' ';
  }
  return text;
}

bool fixed_texture_info(const std::string& name, MslTextureInfo* out,
                        std::string* err) {
  // Classification only: the query is supported when the emitter can fold a
  // constant filename, so report a canonical image instead of loading pixels.
  (void)name;
  (void)err;
  out->width = 1024;
  out->height = 1024;
  out->depth = 1;
  out->channels = 4;
  return true;
}

std::vector<std::string> roles_for(const ir::Module& module) {
  if (module.closure_count > 0) return {"closure", "surface", "sdf"};
  return {"surface", "pattern", "closure", "sdf"};
}

bool try_role(const ir::Module& module, const std::string& role,
              std::string* entry, std::string* error) {
  MslEmitOptions options;
  options.role = role;
  options.texture_info = fixed_texture_info;
  MslArtifact artifact;
  MslError emit_error;
  if (emit_msl(module, options, &artifact, &emit_error)) {
    *entry = artifact.entry_name;
    return true;
  }
  *error = emit_error.format();
  return false;
}

void probe_file(const char* path) {
  Program program;
  ParseError parse_error;
  if (!parse_oso_file(path, &program, &parse_error)) {
    std::printf("parse\t%s\t-\t%s\n", path,
                one_line(parse_error.format()).c_str());
    return;
  }
  ir::Module module;
  ir::IrError ir_error;
  if (!ir::build_ir(program, &module, &ir_error)) {
    std::printf("refused\t%s\tir\t%s\n", path,
                one_line(ir_error.format()).c_str());
    return;
  }
  const std::vector<std::string> roles = roles_for(module);
  std::string first_error;
  for (const std::string& role : roles) {
    std::string entry;
    std::string error;
    if (try_role(module, role, &entry, &error)) {
      std::printf("ok\t%s\t%s\t%s\n", path, role.c_str(), entry.c_str());
      return;
    }
    // Report the preferred role's refusal; the alternatives only matter when
    // the program actually lowers in one of them.
    if (role == roles.front()) first_error = error;
  }
  std::printf("refused\t%s\t%s\t%s\n", path, roles.front().c_str(),
              one_line(first_error).c_str());
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s FILE.oso...\n", argv[0]);
    return 2;
  }
  for (int i = 1; i < argc; ++i) probe_file(argv[i]);
  return 0;
}
