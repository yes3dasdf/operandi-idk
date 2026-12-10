// tetopath — runtime seam for generated node-graph programs.
//
// The source-generation contract (docs/design/29 §2.4): the host lowers the
// compiled MaterialX node graph to straight-line MSL with
// `emit_shader_program_msl()`, and only then compiles. This header is the
// compile half: it hands the generated source to `newLibraryWithSource:` on
// the live Metal device, caches the library by content hash for the process,
// and evaluates the generated `tp_surface_<hash>` entry over a sample corpus
// so the GPU result can be compared with the CPU oracle
// (`eval_shader_surface`). Spectral shipping evidence (external observation 10: every
// vendor program is a precompiled MTLB function-table blob dispatching by
// stable name/hash, never a render-loop compiler) is what fixes the shape:
// compile once at import/first-use, dedupe by content, and never emit opcodes.
//
// The transport-linked dispatch (`MTLLinkedFunctions` +
// `MTLVisibleFunctionTable` consumed by `Material.shader` in kernels.metal) is
// wired for OSL surface programs in design/29 §5.5; the node-graph role still
// uses this probe seam only.
//
// ABI mirrors (change together, keep in order):
// - context fields  = `ShaderEvalContext` minus the image pointers
//   = `emit_structs` `TpCtx_<hash>` in src/core/shader_msl_emitter.cpp
// - surface fields  = `ShaderSurfaceValues`
//   = `emit_structs` `TpSurface_<hash>` in src/core/shader_msl_emitter.cpp
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tetopath/osl_closure.h"
#include "tetopath/osl_print.h"
#include "tetopath/osl_print.h"
#include "tetopath/osl_surface.h"
#include "tetopath/shader_program.h"

namespace tetopath {

// One hit-point sample, packed for the probe buffer. Field order IS the ABI
// (matches `TpCtx_<hash>`); the host packs these as plain 19 floats.
struct GpuShaderSample {
  float object_p[3];
  float uv[2];
  float normal[3];
  float tangent[3];
  float bitangent[3];
  float geom_color[3];
  float time;
  float frame;
};

static_assert(19 * sizeof(float) == sizeof(GpuShaderSample),
              "GpuShaderSample must pack to 19 floats (ctx ABI)");

// Instrumentation for one evaluate call.
struct GpuShaderEvalTiming {
  double library_ms = 0;    // newLibraryWithSource: on a cache miss; 0 on hit
  double pso_ms = 0;        // MTLComputePipelineState build
  double dispatch_ms = 0;   // encode + commit + wait
  bool library_cached = false;
  std::string entry_name;   // tp_surface_<hash>
  std::string probe_kernel; // tp_probe_<hash>
};

// Evaluates `program` on the GPU for `count` samples. `seed` is the starting
// surface record the oracle also starts from (pass `ShaderSurfaceValues{}`
// or your live defaults); missing channels keep the seed, matching
// `eval_shader_surface`. Returns false with `err` set when there is no
// device, the emitter refuses the graph, the library fails to compile, or
// the program still uses images (texture binding is a later slice — the
// error names the image count, never a silent neutral result).
bool gpu_shader_program_eval(const ShaderProgram& program,
                             const GpuShaderSample* samples, int count,
                             const ShaderSurfaceValues* seed,
                             ShaderSurfaceValues* out,
                             GpuShaderEvalTiming* timing, std::string* err);

// ── OSL surface role, Stage A (docs/design/29 §5.1, docs/design/29-osl-gpu-compiler.md O4)
//
// The OSL emitter produces a standalone MSL artifact; this seam compiles it
// in-process and dispatches `osl_shade_<hash>` over a hit-point corpus. It is
// the same source-generation shape as `gpu_shader_program_eval`: the generated
// entry is `[[visible]]`, the probe self-links it, and the compiled library is
// cached by content hash. The transport-linked dispatch stays the M2 slice.
//
// The hit record is the Stage A subset of the transport hit payload, packed as
// 56 floats. `params` is the program's `constant` parameter block; the caller
// must match the generated layout (declaration order, MSL alignment), which
// the manifest records for the plan layer. The differential fields are the O3
// block (docs/design/29 §3.1); zero means no differential is available. The
// geometric tangents are the O3b block and are zero when the hit has no UV
// parameterization. The trailing affine rows are the O2 named-space
// projections: `world_to_object` is the mesh's world→object map (identity for
// analytic shapes) and `world_to_camera` is the camera view map. Each is a
// 3×4 affine in tetopath's `Mat3x4` layout (row j maps output coordinate j and
// `w` carries the translation), i.e. the transpose of OSL's 4×4 matrix.
struct GpuOslSurfaceSample {
  float P[3];
  float N[3];
  float Ng[3];
  float I[3];
  float u;
  float v;
  float time;
  float dPdx[3];
  float dPdy[3];
  float dudx;
  float dudy;
  float dvdx;
  float dvdy;
  float dPdu[3];
  float dPdv[3];
  // O4 ray-type bit mask (the OSL default raytype ordering; camera = 1). The
  // probe carries it in the 32nd lane, and the generated Stage A/B code tests it
  // with `raytype()`. Only the camera bit is transported today.
  int raytype;
  // O2 named-space projections. Three affine rows in `Mat3x4` layout (row j
  // maps output coordinate j, `w` is the translation). The identity default
  // keeps every pre-existing program (and hand-authored probe sample) on the
  // same object==world behavior the hit payload had before this slice.
  float world_to_object[3][4] = {{1.0f, 0.0f, 0.0f, 0.0f},
                                 {0.0f, 1.0f, 0.0f, 0.0f},
                                 {0.0f, 0.0f, 1.0f, 0.0f}};
  float world_to_camera[3][4] = {{1.0f, 0.0f, 0.0f, 0.0f},
                                 {0.0f, 1.0f, 0.0f, 0.0f},
                                 {0.0f, 0.0f, 1.0f, 0.0f}};
};

static_assert(56 * sizeof(float) == sizeof(GpuOslSurfaceSample),
              "GpuOslSurfaceSample must pack to 56 floats (hit ABI)");

struct GpuOslTexture {
  // 0 = 2D image (`texture`), 1 = 3D image (`texture3d`), 2 = equirect
  // environment (`environment`, sampled through a 2D texture).
  int kind = 0;
  int width = 0;
  int height = 0;
  int depth = 1;              // 1 for 2D/environment
  std::vector<float> rgba;    // width*height*depth*4, row 0 at t = 0
};

// O2 `printf` readback (docs/design/29-osl-gpu-compiler.md O2, docs/design/29 §3). The probe
// runs the generated entry against a device debug ring, then formats each
// committed record on the host from the emitter's site metadata. `overflow` is
// the number of records rejected after the ring filled; a nonzero value means
// the log is truncated and is an explicit error, never a silent drop.
struct GpuOslPrintResult {
  uint32_t overflow = 0;
  std::vector<std::string> lines;
};

struct GpuOslSurfaceProgram {
  std::string source;        // emitter artifact source
  std::string entry_name;    // osl_shade_<hash> / osl_closure_<hash>
  std::string link_entry;    // osl_link_<hash>, Stage B function-table entry
  std::string params_struct; // osl_params_<hash>
  std::string result_struct; // OslSurface / OslClosurePacket
  std::string token;         // <hash>, used for the probe kernel name
  // One entry per unique image binding, in emitter order. Empty for programs
  // without texture lookups. The probe uploads each as RGBA32Float and binds
  // it at [[texture(i)]]; the count must match the emitted entry signature.
  std::vector<GpuOslTexture> textures;
  // O2 `printf` site metadata, copied from the emitter artifact. Empty for a
  // program without `printf`; a program with printf still takes the ring
  // parameter because every hit-role signature is uniform.
  std::vector<OslPrintSite> print_sites;
};

struct GpuOslSurfaceTiming {
  double library_ms = 0;
  double pso_ms = 0;
  double dispatch_ms = 0;
  bool library_cached = false;
  std::string probe_kernel;
};

bool gpu_osl_surface_eval(const GpuOslSurfaceProgram& program,
                          const void* params_bytes, size_t params_size,
                          const GpuOslSurfaceSample* samples, int count,
                          OslSurfaceValues* out,
                          GpuOslSurfaceTiming* timing, std::string* err,
                          GpuOslPrintResult* prints = nullptr);

// ── OSL pattern role (generic outputs)
//
// Pattern shaders are neither Stage A Material slots nor closures: they take
// the same `OslHit` payload and return arbitrary authored outputs (for example
// `Fac`, `Color`, `Transformed`). The emitter reflects those outputs as a
// per-program result struct; this probe compiles the artifact and dispatches
// `osl_pattern_<hash>` over the same hit corpus. Outputs are packed one float
// lane per component in `outputs` order (int outputs are transported as float;
// pattern ints are counts/flags inside the exact float range). Arrays,
// matrices, strings, closures and structs are named emitter refusals.
//
// `gpu_osl_pattern_eval` calls the typed entry directly. The role also emits
// the uniform `osl_link_<hash>` wrapper; `gpu_osl_pattern_dispatch_eval` drives
// that wrapper through a one-entry visible-function table, pinning the
// transport call shape before anything consumes pattern outputs in a material.
struct GpuOslPatternOutput {
  std::string name;   // authored OSL name
  std::string field;  // mangled MSL result member
  std::string type;   // OSL type text
  int components = 1; // 1 for int/float, 3 for color/point/vector/normal
  bool is_int = false;
};

struct GpuOslPatternProgram {
  std::string source;        // emitter artifact source
  std::string entry_name;    // osl_pattern_<hash>
  std::string link_entry;    // osl_link_<hash> (function-table signature)
  std::string params_struct; // osl_params_<hash>
  std::string result_struct; // osl_result_<hash>
  std::string token;         // <hash>, used for the probe kernel name
  std::vector<GpuOslPatternOutput> outputs;
  std::vector<GpuOslTexture> textures;
  std::vector<OslPrintSite> print_sites;
};

struct GpuOslPatternResult {
  int count = 0;
  int lanes = 0;             // float lanes per sample (sum of components)
  std::vector<float> values; // count * lanes, output-major within a sample
};

bool gpu_osl_pattern_eval(const GpuOslPatternProgram& program,
                          const void* params_bytes, size_t params_size,
                          const GpuOslSurfaceSample* samples, int count,
                          GpuOslPatternResult* out,
                          GpuOslSurfaceTiming* timing, std::string* err,
                          GpuOslPrintResult* prints = nullptr);

// Dispatch the same artifact through `osl_link_<hash>` in a
// `MTLVisibleFunctionTable` (the transport call shape). Untextured programs
// only: a textured program needs the nested `OslTextureTable` argument buffer
// that the transport builds, so this probe names that limitation instead of
// silently passing a null table.
bool gpu_osl_pattern_dispatch_eval(const GpuOslPatternProgram& program,
                                   const void* params_bytes, size_t params_size,
                                   const GpuOslSurfaceSample* samples,
                                   int count, GpuOslPatternResult* out,
                                   GpuOslSurfaceTiming* timing,
                                   std::string* err,
                                   GpuOslPrintResult* prints = nullptr);

// ── OSL closure role, Stage B (docs/design/29 §5.2, docs/design/29-osl-gpu-compiler.md O5)
//
// The closure emitter produces `osl_closure_<hash>(constant Params&, OslHit,
// device OslClosurePacket*)`. This probe compiles the artifact, dispatches it
// over the same hit corpus as Stage A, and reads the packet back. The host
// mirror below must match the emitter's MSL struct exactly: a 16-byte header
// (count, overflow, pad[2]) plus eight 48-byte slots = 400 B per point. The
// units/fields are the design §5.2 packet; `a.rgb` is the closure colour and
// `weight` is the scalar multiplier. Slot types/flags are the shared
// `tetopath/osl_closure.h` contract, mirrored by the generated MSL structs.
//
// `GpuOslClosureSlotValues.a`/`b` are the two float4 lanes; the emitter's
// slot field layout is ABI, not a rendering contract. Consumers should use
// the named type/flags/weight/a/b accessors, never reinterpret the bytes.
struct GpuOslClosureSlotValues {
  uint32_t type = 0;
  uint32_t flags = 0;
  float weight = 0.0f;
  uint32_t pad = 0;
  float a[4] = {0, 0, 0, 0};
  float b[4] = {0, 0, 0, 0};
};

struct GpuOslClosurePacketValues {
  uint32_t count = 0;
  uint32_t overflow = 0;  // dropped slots; zero means the packet is complete
  uint32_t pad[2] = {0, 0};
  GpuOslClosureSlotValues slots[kOslClosureSlotCount];
};

static_assert(sizeof(GpuOslClosureSlotValues) == kOslClosureSlotBytes,
              "OslClosureSlot must match the shared 48-byte contract");
static_assert(sizeof(GpuOslClosurePacketValues) == kOslClosurePacketBytes,
              "OslClosurePacket must match the shared 400-byte contract");

bool gpu_osl_closure_eval(const GpuOslSurfaceProgram& program,
                          const void* params_bytes, size_t params_size,
                          const GpuOslSurfaceSample* samples, int count,
                          GpuOslClosurePacketValues* out,
                          GpuOslSurfaceTiming* timing, std::string* err,
                          GpuOslPrintResult* prints = nullptr);

// Stage B transport dispatch probe (docs/design/29 §5.5). Same artifact and
// packet as `gpu_osl_closure_eval`, but the driver calls the uniform
// `osl_link_<hash>` wrapper through a one-entry
// `MTLVisibleFunctionTable`, not the typed entry. That is the exact dispatch
// shape the Stage B integrator will use, so packet parity with the direct
// probe pins the function-table ABI before the runtime lands. `link_entry`
// must be set on the program. Textured programs are refused for now: their
// nested `OslTextureTable` argument buffer belongs to the runtime slice.
bool gpu_osl_closure_dispatch_eval(
    const GpuOslSurfaceProgram& program, const void* params_bytes,
    size_t params_size, const GpuOslSurfaceSample* samples, int count,
    GpuOslClosurePacketValues* out, GpuOslSurfaceTiming* timing,
    std::string* err, GpuOslPrintResult* prints = nullptr);

}  // namespace tetopath
