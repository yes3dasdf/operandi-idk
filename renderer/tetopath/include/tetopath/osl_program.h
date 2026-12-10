// tetopath — plan-time OSL program (Stage A surface, Stage B closure;
// docs/design/29 §8.3, docs/design/29-osl-gpu-compiler.md O4/O5, design/65 F6).
//
// An `OslShader` item names one program: committed `.oso` bytecode or `.osl`
// source. Plan resolution reads the source (`.osl` runs the in-repo front
// end, `.oso` the bytecode reader), builds the typed `ir::Module`, emits the
// MSL artifact, reflects the parameter block, and packs the authored/default
// values into the exact layout the generated `constant` struct expects. The
// result is immutable and shared between plan materials, so two materials
// that name the same program and the same values dedupe.
//
// The transport consumes this record; the plan itself never emits a backend
// selector. An OSL program is Metal-only (design/29 §8.3): the CPU oracle has
// no OSL interpreter and refuses it by name.
//
// Stage A (`role = surface`) writes `OslSurface` slots. Stage B
// (`role = closure`) writes a 400-byte `OslClosurePacket`; its plan record
// carries the packet contract for the runtime dispatch. The generic
// `role = pattern` writes a per-program `osl_result_<hash>` struct and
// reflects its authored outputs. All three roles expose the uniform
// `osl_link_<hash>` transport wrapper.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "tetopath/image.h"
#include "tetopath/osl_print.h"
#include "tetopath/scene.h"

namespace tetopath {

// One reflected input parameter. `type` uses the manifest spelling
// (`float`, `color`, `point`, ...); `offset`/`bytes` are the MSL layout.
// A `string` parameter is a plan-time constant used as a texture/environment
// filename: it has no constant-block lane, so its offset/bytes stay zero and
// `default_text` is the `.oso` default (the authored `param.<name>` wins).
struct PlanOslParam {
  std::string name;
  std::string type;
  std::string default_text;  // .oso default, empty when the program has none
  int offset = 0;
  int bytes = 0;
};

// One reflected pattern-role output. `field` is the mangled member in the
// per-program `osl_result_<hash>` struct; `components` is 1 for int/float and
// 3 for color/point/vector/normal. The transport reads the result by field
// name from the compiled artifact, so the plan only reflects the authored
// contract.
struct PlanOslOutput {
  std::string name;   // authored OSL name
  std::string field;  // mangled MSL result member
  std::string type;   // OSL type text
  int components = 1; // 1 or 3
  bool is_int = false;
};

// One image resolved from a `texture`/`texture3d`/`environment` call. The
// emitter records the kind/wrap/colour-space; plan resolution loads the pixels
// so the transport can upload an `MTLTexture` without touching the filesystem
// at dispatch. `kind` matches `MslTexture`: 0 = 2D, 1 = 3D, 2 = environment
// (sampled through a 2D texture).
struct PlanOslTexture {
  int kind = 0;
  int wrap = 0;  // 0 repeat, 1 clamp, 2 mirror, 3 black
  int srgb = 0;  // 0 linear, 1 decode sRGB after filtering
  // Empty for a compile-time filename. Otherwise the string input parameter
  // whose authored `param.<name>` (or `.oso` default) produced `path`.
  std::string param;
  std::string path;  // resolved path after base_dir fallback
  PlanImage image;
};

// A compiled OSL program plus the per-material parameter block. Programs are
// content-addressed by `source_hash`; two records with the same hash and equal
// `param_block` are the same plan program.
struct PlanOslProgram {
  std::string source_path;   // resolved .oso/.osl path; empty for inline source
  std::string source_hash;   // 16-hex cache identity; for "oso" also the MSL
                             // entry suffix, for "osl" the entry suffix is the
                             // IR hash (see osl_program.cpp F6 comment)
  std::string shader_name;   // declaration name from the source
  std::string role = "surface";
  std::string source_kind;   // "oso" bytecode reader / "osl" source front end
  std::string frontend_version;  // front-end version for "osl"; empty for "oso"
  std::string entry_name;    // osl_shade_<hash> / osl_closure_<hash> /
                             // osl_pattern_<hash>
  std::string link_entry;    // osl_link_<hash> (function-table signature)
  std::string params_struct; // osl_params_<hash>
  std::string result_struct; // OslSurface / OslClosurePacket /
                             // osl_result_<hash> (pattern)
  std::string token;         // <hash>, for the GPU probe/pipeline cache key
  std::string msl_source;    // emitter artifact, Metal-only
  std::string manifest_json;
  uint32_t slot_mask = 0;    // Stage A bits actually written
  int param_block_bytes = 0; // aligned `constant` struct size
  std::vector<uint8_t> param_block;
  std::vector<PlanOslParam> params;
  // Resolved plan-time string input parameters (name, value) in declaration
  // order. They do not enter `param_block` or the MSL, so two materials with
  // different filenames would otherwise share one program record and one
  // texture table; plan dedupe compares this vector as well.
  std::vector<std::pair<std::string, std::string>> string_params;
  std::vector<std::string> slots;  // emitted slot field names, output order
  // Pattern role only: the authored outputs in result-struct order. Empty for
  // surface and closure programs, whose result ABIs are fixed.
  std::vector<PlanOslOutput> pattern_outputs;
  // Stage B closure role only: the authored closure output name and the fixed
  // packet size the runtime must allocate (400 B). Zero/empty for surface
  // programs. The typed entry writes the packet to a `device` buffer; the
  // uniform `link_entry` wrapper is the transport dispatch signature.
  std::string closure_output;
  int closure_packet_bytes = 0;
  // Compile-time set of `OslClosureSlot::type` values the program can emit
  // (bit N = type N, see `tetopath/osl_closure.h`). The runtime checks this
  // against the lobe set it can integrate before dispatching, so an
  // unhandleable program fails at plan time rather than per hit. Zero for
  // surface programs and for a closure program that writes no slot.
  uint32_t closure_type_mask = 0;
  // OR of every emitted slot's flag bits (`tetopath/osl_closure.h`). Delta
  // refraction needs a different integrator from a thin-wall pass-through, so
  // the plan gates on this as well as the type set.
  uint32_t closure_flag_mask = 0;
  // Unique image bindings in entry-parameter order, with pixels loaded at plan
  // time. The transport uploads one RGBA32Float MTLTexture per record and
  // passes the per-program table to the link wrapper. Empty for programs with
  // no texture lookups.
  std::vector<PlanOslTexture> textures;
  // O2 `printf` call sites in source order (empty when the program has no
  // `printf`). The GPU records only a site id and raw scalar slots; the host
  // formats the line from this metadata after the dispatch. Nothing writes
  // stdout.
  std::vector<OslPrintSite> print_sites;
};

// Compile/reflect one `OslShader` item. `role = surface` (Stage A),
// `role = closure` (Stage B) and `role = pattern` (arbitrary outputs) are
// implemented; volume/displacement/sdf are named refusals. `base_dir` is tried
// after the authored path for a relative `.oso` source, matching image
// resolution. Errors name the item/channel and the unsupported construct; they
// never fall back to the fixed Material path.
bool build_osl_program(const Scene& scene, const Item& shader_item,
                       const std::string& base_dir,
                       std::shared_ptr<const PlanOslProgram>* out,
                       std::string* err);

}  // namespace tetopath
