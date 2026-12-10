// tetopath — native MaterialX shader program.
//
// A `.mtlx` material is compiled into a closed, renderer-owned node-graph
// program. The CPU oracle evaluates it directly; the GPU path is source
// generation, not interpretation: `emit_shader_program_msl()` lowers the same
// ops to straight-line MSL with a content-addressed entry. A MaterialX graph
// is therefore evaluated per shading point instead of being flattened into one
// value at import time.
//
// The program is deliberately not a second MaterialX runtime: the compiler
// reads the document with MaterialXCore, resolves the surface shader, and
// lowers every reachable node to one of the ops below. Unsupported nodes become
// an explicit diagnostic and a neutral constant, never a silent approximation.
//
// Contract: docs/design/50-materialx-native-rework.md
#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "tetopath/vec.h"

namespace tetopath {

struct PlanImage;

// Closed opcode set. Values are part of the host/kernel contract; append new
// ops at the end of their family and bump the program schema.
enum ShaderOp : int {
  kShaderOpConst = 0,
  kShaderOpImage = 1,
  kShaderOpTexCoord = 2,
  kShaderOpPosition = 3,
  kShaderOpNormal = 4,
  kShaderOpTangent = 5,
  kShaderOpBitangent = 6,
  kShaderOpGeomColor = 7,
  kShaderOpTime = 8,
  kShaderOpFrame = 9,

  kShaderOpAdd = 16,
  kShaderOpSubtract = 17,
  kShaderOpMultiply = 18,
  kShaderOpDivide = 19,
  kShaderOpModulo = 20,
  kShaderOpPower = 21,
  kShaderOpMin = 22,
  kShaderOpMax = 23,

  kShaderOpMix = 24,
  kShaderOpClamp = 25,
  kShaderOpRemap = 26,
  kShaderOpSmoothstep = 27,
  kShaderOpInvert = 28,

  kShaderOpAbs = 32,
  kShaderOpFloor = 33,
  kShaderOpCeil = 34,
  kShaderOpRound = 35,
  kShaderOpSign = 36,
  kShaderOpSqrt = 37,
  kShaderOpExp = 38,
  kShaderOpLn = 39,
  kShaderOpSin = 40,
  kShaderOpCos = 41,
  kShaderOpTan = 42,
  kShaderOpAsin = 43,
  kShaderOpAcos = 44,
  kShaderOpAtan = 45,
  kShaderOpFract = 46,

  kShaderOpDot = 48,
  kShaderOpCross = 49,
  kShaderOpNormalize = 50,
  kShaderOpLength = 51,
  kShaderOpDistance = 52,
  kShaderOpReflect = 53,
  kShaderOpRefract = 54,

  kShaderOpCombine2 = 56,
  kShaderOpCombine3 = 57,
  kShaderOpCombine4 = 58,
  kShaderOpExtract = 59,
  kShaderOpLuminance = 60,
  kShaderOpRotate2d = 61,
  kShaderOpPlace2d = 62,

  kShaderOpNormalMap = 64,
  kShaderOpBump = 65,
  kShaderOpHeightToNormal = 66,

  kShaderOpNoise2d = 72,
  kShaderOpNoise3d = 73,
  kShaderOpFractal2d = 74,
  kShaderOpFractal3d = 75,
  kShaderOpCellNoise2d = 76,
  kShaderOpCellNoise3d = 77,
};

// Image address flags stored in ShaderOpCode::flags.
enum ShaderImageFlags : int {
  kShaderImageClamp = 1 << 0,
  kShaderImageSRGB = 1 << 1,
  kShaderImageObject = 1 << 2,
  kShaderImageUVSetShift = 8,
};

// One RPN instruction. `p0`/`p1` are op parameters. The CPU oracle evaluates
// the stream; the MSL emitter consumes it at generation time and the shipped
// kernel never sees it.
struct ShaderOpCode {
  int op = kShaderOpConst;
  int image = -1;
  int flags = 0;
  int pad = 0;
  float p0[4] = {0, 0, 0, 0};
  float p1[4] = {0, 0, 0, 0};
};

// A contiguous range in ShaderProgram::ops. `count == 0` means the surface
// input was absent and the family default applies.
struct ShaderChannel {
  int first = 0;
  int count = 0;
  bool present() const { return count > 0; }
};

enum ShaderSurfaceFamily : int {
  kShaderFamilyStandardSurface = 0,
  kShaderFamilyOpenPbr = 1,
  kShaderFamilyGltf = 2,
  kShaderFamilyDisney = 3,
  kShaderFamilyUsdPreview = 4,
  kShaderFamilyUnknown = 5,
};

struct ShaderImageRef {
  std::string path;         // authored path, resolved against the document
  std::string resolved;     // absolute path after search-path resolution
  int wrap = 0;             // 0 repeat, 1 clamp
  int color_space = 0;      // 0 linear, 1 sRGB
};

// A compiled MaterialX material. Immutable after compilation; safe to share
// between plan snapshots.
struct ShaderProgram {
  int schema = 1;
  int family = kShaderFamilyStandardSurface;
  std::vector<ShaderOpCode> ops;
  std::vector<ShaderImageRef> images;
  std::vector<std::string> diagnostics;

  ShaderChannel base_color;
  ShaderChannel base_weight;
  ShaderChannel metalness;
  ShaderChannel specular_roughness;
  ShaderChannel specular_ior;
  ShaderChannel specular_weight;
  ShaderChannel specular_color;
  ShaderChannel transmission_weight;
  ShaderChannel transmission_color;
  ShaderChannel transmission_depth;
  ShaderChannel emission_color;
  ShaderChannel emission_weight;
  ShaderChannel normal;
  ShaderChannel coat_weight;
  ShaderChannel coat_roughness;
  ShaderChannel coat_ior;
  ShaderChannel sheen_weight;
  ShaderChannel sheen_color;
  ShaderChannel sheen_roughness;
  ShaderChannel opacity;

  std::string document;       // .mtlx path (identity / diagnostics)
  std::string material_name;  // source material node
  std::string shader_name;    // source surface shader node
};

// Per-hit evaluation inputs. `object_p` is object space for meshes and scene
// space for analytic shapes; `uv` is the interpolated UV0.
struct ShaderEvalContext {
  Vec3 object_p;
  Vec2 uv;
  Vec3 normal{0, 1, 0};
  Vec3 tangent{1, 0, 0};
  Vec3 bitangent{0, 0, 1};
  Vec3 geom_color{1, 1, 1};
  double time = 0.0;
  double frame = 0.0;
  const std::vector<PlanImage>* images = nullptr;
  // Local ShaderProgram image index -> plan image table index. When null,
  // `images` is indexed directly by the program's image index.
  const std::vector<int>* image_slots = nullptr;
};

// Evaluated surface parameters. Defaults are the MaterialX family defaults.
struct ShaderSurfaceValues {
  Vec3 base_color{0.8, 0.8, 0.8};
  double base_weight = 1.0;
  double metalness = 0.0;
  double roughness = 0.5;
  double specular_ior = 1.5;
  double specular_weight = 0.0;
  Vec3 specular_color{1, 1, 1};
  double transmission = 0.0;
  Vec3 transmission_color{1, 1, 1};
  double transmission_depth = 0.0;
  Vec3 emission_color{0, 0, 0};
  double emission_weight = 0.0;
  // Tangent-space normal. x/y/z all zero means "no normal map".
  Vec3 normal{0, 0, 0};
  double coat = 0.0;
  double coat_roughness = 0.1;
  double coat_ior = 1.5;
  double sheen = 0.0;
  Vec3 sheen_color{1, 1, 1};
  double sheen_roughness = 0.5;
  double opacity = 1.0;
};

// Evaluates one channel. Returns false when the channel is absent.
bool eval_shader_channel(const ShaderProgram& program, const ShaderChannel& channel,
                         const ShaderEvalContext& ctx, float out[4]);

// Evaluates every surface channel into `out`. Missing channels keep the
// family defaults already present in `out`.
void eval_shader_surface(const ShaderProgram& program,
                         const ShaderEvalContext& ctx, ShaderSurfaceValues* out);

// Compiles one material from an in-memory document. `source_path` is used for
// identity and relative texture resolution; it does not need to exist.
// `material_name` selects a material node; empty selects the first one.
bool compile_materialx_shader_text(const std::string& xml,
                                   const std::string& source_path,
                                   const std::string& material_name,
                                   ShaderProgram* out, std::string* err);

// Compiles one material from a `.mtlx` file (includes resolved relative to it).
bool compile_materialx_shader_file(const std::string& path,
                                   const std::string& material_name,
                                   ShaderProgram* out, std::string* err);

// Human-readable family name for diagnostics/UI.
const char* shader_family_name(int family);

}  // namespace tetopath
