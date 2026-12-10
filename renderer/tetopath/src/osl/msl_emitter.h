// tetopath — MSL emitter for the O1 typed IR (docs/design/29 §2/§3,
// docs/design/29-osl-gpu-compiler.md O1).
//
// The emitter consumes only `osl::ir::Module`; it has no OSL, LLVM, or Metal
// device dependency. Its output is plain MSL with one `[[visible]]` entry and
// a parameter/result struct pair so the transport can bind the program like
// the hand-written M0 kernel. The same source is compiled by `xcrun metal`
// (author/import time) or `newLibraryWithSource:` (design/29 D6).
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "osl/ir.h"
#include "tetopath/osl_print.h"

namespace tetopath::osl {

// OSL language version reported by `getattribute("osl:version")`. It is pinned
// to the vendored compiler (1.15.3 => 1*10000 + 15*100 + 3) that produces the
// `.oso` input; bump it together with the toolchain pin in
// `tools/osl_toolchain.sh`.
inline constexpr int kOslLanguageVersion = 11503;

// Plan-time metadata for one constant image name. `gettextureinfo` is folded
// into literals because the filename and dataname are both compile-time
// strings; the emitter itself never touches the filesystem.
struct MslTextureInfo {
  int width = 0;
  int height = 0;
  int depth = 1;     // 1 for every 2D/environment image
  int channels = 4;  // source channels (1 gray, 3 RGB, 4 RGBA)
  // OIIO's `get_texture_info` reports these from the file header. tetopath
  // reads one image (one subimage, one level) through `load_image` and its
  // `level(0)` sampler never samples a MIP chain, so a resolved file is one
  // subimage at one level. The resolver overwrites them if a future loader
  // learns richer metadata.
  int subimages = 1;
  int miplevels = 1;
};

// Called by the emitter for a `gettextureinfo` dataname it can resolve.
// Returns false with a message when the image cannot be loaded; the emitter
// turns that into a plan error naming the query.
using MslTextureInfoResolver =
    std::function<bool(const std::string&, MslTextureInfo*, std::string*)>;

struct MslEmitOptions {
  // "sdf" emits `osl_sdf_<hash>(constant Params&, float3 P)`. "surface" emits
  // the Stage A parameter shader `osl_shade_<hash>(constant Params&,
  // OslHit)` returning the fixed `OslSurface` slot struct (docs/design/29
  // §5.1, docs/design/29-osl-gpu-compiler.md O4). "closure" emits the Stage B closure
  // program `osl_closure_<hash>(constant Params&, OslHit,
  // device OslClosurePacket*)`, which writes the closure packet to a device
  // buffer (docs/design/29 §5.2). "pattern" emits a generic pattern program
  // `osl_pattern_<hash>(constant Params&, OslHit, textures...)` returning a
  // per-program result struct with one field per authored output; it is the
  // arbitrary-output role for shaders that are neither Stage A Material slots
  // nor closures. Unknown roles are an error, not a silent default. Names are
  // content-addressed through shader_name.h; the source shader name stays in
  // the manifest for diagnostics.
  std::string role = "sdf";
  // Prefix for the generated entry and struct names.
  std::string prefix = "osl";
  // Plan provenance recorded in the manifest (design/65 F6). "oso" marks a
  // program read from committed bytecode, "osl" one lowered by the in-repo
  // source front end. Empty omits the keys, so standalone emitter callers'
  // manifests are unchanged.
  std::string source_kind;
  // Front-end version for source_kind == "osl"; empty omits the key. A `.oso`
  // program has no front-end version.
  std::string frontend_version;
  // Optional plan-time image metadata seam. A `gettextureinfo` query with no
  // resolver is a named error rather than an uninitialised destination, so
  // standalone emitter callers must supply one if their shader queries
  // metadata. Texture sampling does not use it.
  MslTextureInfoResolver texture_info;
};

// One reflected `constant` parameter, with the MSL byte offset/size the plan
// layer must use to pack it. Mirrors the manifest's `params[]` entry.
struct MslParamLayout {
  std::string name;
  std::string type;
  int offset = 0;
  int bytes = 0;
};

// One reflected pattern-role output. The probe/plan reads the result struct by
// field name; `components` is 1 for int/float and 3 for color/point/vector/
// normal. Pattern outputs are scalar values only: arrays, matrices, strings,
// closures and structs are named refusals. Mirrors the manifest's
// `pattern_outputs[]` entry.
struct MslOutputLayout {
  std::string name;   // authored OSL output name
  std::string field;  // mangled MSL member in the result struct
  std::string type;   // OSL type text, e.g. "color"
  std::string msl;    // MSL type, e.g. "float3"
  int components = 1;
  bool is_int = false;
};

// One image referenced by a `texture`/`texture3d`/`environment` call. The
// emitter resolves the constant filename and options; the plan/probe layer
// owns the pixels. The entry takes one sampler parameter per unique texture,
// in this order (design/29 §3, §7.1 "t<n>" wave tail).
struct MslTexture {
  // Authored filename for a constant binding. For a parameter-bound binding
  // this is the string parameter name (also recorded in `param`), because the
  // plan resolves the value.
  std::string name;
  // Empty for a compile-time filename. Otherwise the scalar string input
  // parameter whose authored `param.<name>` (or `.oso` default) the plan
  // resolves to a path before loading pixels.
  std::string param;
  int kind = 0;      // 0 = 2D texture, 1 = 3D texture, 2 = environment
  int wrap = 0;      // 0 repeat, 1 clamp, 2 mirror, 3 black
  int srgb = 0;      // 0 linear, 1 decode sRGB after filtering
};

struct MslArtifact {
  std::string source;
  std::string manifest_json;
  std::string entry_name;
  // Stage A surface, Stage B closure and pattern programs export a second
  // `[[visible]]` entry with the uniform function-table signature
  // (`OslSurface(constant void*, OslHit, constant OslTextureTable*)` for
  // surface/pattern, or the closure packet form). The typed
  // `osl_shade_<hash>` / `osl_closure_<hash>` / `osl_pattern_<hash>` entry
  // stays the probe/direct-call contract; `osl_link_<hash>` is the transport
  // dispatch contract (design/29 §5.5). Textured programs receive their
  // images through the nested argument-buffer pointer and forward the typed
  // handles to the entry.
  std::string link_entry;
  std::string params_struct;
  std::string result_struct;
  // Typed reflection, so plan resolution does not have to re-parse the
  // manifest JSON just to bind parameters.
  std::vector<MslParamLayout> params;
  int param_block_bytes = 0;
  // Pattern role only: the authored outputs in result-struct order. Empty for
  // every other role (Stage A/B have fixed result ABIs and SDF keeps its
  // manifest `outputs[]` list).
  std::vector<MslOutputLayout> pattern_outputs;
  // Stage A surface programs only: the compile-time slot mask and the closed
  // slot field names in output order. Zero/empty for other roles.
  uint32_t slot_mask = 0;
  std::vector<std::string> surface_slots;
  // Unique image bindings in entry-parameter order. Empty for programs with no
  // texture lookups. A textured surface program still exports the uniform
  // `link_entry`; the wrapper reads the handles from its `OslTextureTable`.
  std::vector<MslTexture> textures;
  // O2 `printf` call sites in source order, with the format expanded to one
  // conversion per scalar component and one metadata entry per expanded
  // argument. The GPU record carries only the site id and raw scalar slots; the
  // host formats the line (docs/design/29 §3). Empty when the program has no
  // `printf`; the ring parameter itself is part of the shared hit-role ABI, so
  // every program in a visible-function table has the same signature.
  std::vector<OslPrintSite> print_sites;
  // Stage B closure role only: the authored name of the single closure output
  // and the fixed packet size the probe/transport must allocate. Zero for
  // other roles. The packet is 400 B: a 16-byte header plus 8 x 48-byte slots
  // (the design's "384 B" figure counted only the slots).
  std::string closure_output;
  int closure_packet_bytes = 0;
  // Stage B closure role only: the compile-time set of `OslClosureSlot::type`
  // values the program can emit (bit N = type N). Reflected in the manifest as
  // `closure_type_mask` plus the `closure_types` names. Zero for other roles.
  uint32_t closure_type_mask = 0;
  // Stage B closure role only: the OR of every emitted slot's flag bits
  // (`tetopath/osl_closure.h`). A program that can set `delta` cannot be run
  // by a pass-through-only integrator, so the plan needs this as well as the
  // type set.
  uint32_t closure_flag_mask = 0;
};

struct MslError {
  int line = 0;
  std::string op;
  std::string message;

  std::string format() const {
    std::string out;
    if (line > 0) out = "line " + std::to_string(line) + ": ";
    if (!op.empty()) out += "op '" + op + "': ";
    out += message;
    return out;
  }
};

// Emit MSL and the matching manifest. Returns false and fills `*err` when the
// program uses a construct outside the O1 runtime subset; the error names the
// opcode so the caller can turn it into a plan error.
bool emit_msl(const ir::Module& module, const MslEmitOptions& options,
              MslArtifact* out, MslError* err);

// ABI token for one parameter/output type, the alphabet of the manifest's
// `param_tail`/`output_tail` and therefore of `wave_key` (design/29 §7.1).
// Tokens are built from a size letter (1 = scalar/lone matrix, 3 = float3)
// plus the empty-string array marker: `f1`, `i1`, `c3`, `c3a2` (color[2]),
// `f1a0` (unsized float[]), `m1`, `s1`, `x3` (closure color),
// `t_<shader struct tag>`. Total function; unknown bases never happen.
std::string osl_wave_token(const TypeSpec& type);

}  // namespace tetopath::osl
