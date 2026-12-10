// tetopath — OSL shading-context / texture / procedural conformance tables
// (implementation; merge slices P3b–P3d).
//
// See include/tetopath/osl_conformance.h for the contract. Every probe is
// ordinary OSL whose only inputs are literal-valued locals, so a row never
// depends on the renderer, an image or a device. The selftest runs the same
// `compile_osl_source` -> `emit_msl` path the P3a stdlib table uses.
#include "tetopath/osl_conformance.h"

#include <iterator>
#include <string>

#include "osl/osl_probe_runner.h"

namespace tetopath {
namespace {

// Fixed literal inputs shared by every probe. Names end in `_` so a probe can
// never collide with an OSL keyword or a function name.
const char kPreamble[] =
    "    float a_ = 0.5;\n"
    "    float b_ = 0.25;\n"
    "    float c_ = 0.75;\n"
    "    int i_ = 2;\n"
    "    int j_ = 3;\n"
    "    color ca_ = color(0.25, 0.5, 0.75);\n"
    "    color cb_ = color(0.5, 0.25, 0.125);\n"
    "    point pa_ = point(0.1, 0.2, 0.3);\n"
    "    point pb_ = point(0.4, 0.5, 0.6);\n"
    "    vector va_ = vector(1.0, 0.0, 0.0);\n"
    "    vector vb_ = vector(0.0, 1.0, 0.0);\n"
    "    normal na_ = normal(0.0, 0.0, 1.0);\n"
    "    normal nb_ = normal(0.0, 1.0, 0.0);\n";

// Probe shapes reused by the procedural map. These exercise the shared
// primitive, not the reference wrapper name (which is not an OSL builtin).
const char kNoiseProbe[] = "result = noise(pa_);";
const char kSnoiseProbe[] = "result = snoise(pa_);";
const char kCellProbe[] = "result = cellnoise(pa_);";
const char kTrigProbe[] = "result = atan2(a_, b_) + sin(c_) + cos(a_);";
const char kFractProbe[] = "result = a_ - floor(a_);";
const char kPaletteProbe[] =
    "result = 0.5 + 0.5 * cos(6.2831853 * (a_ + ca_[0]));";

// ── P3b: the 26-key shading context, in reference ABI order ────────────────
const OslConformanceRow kContextRows[] = {
    {"camera:resolution", "point", "output point res",
     "point v_ = point(0.0); int got_ = getattribute(\"camera:resolution\", v_);"
     " result = float(got_) + v_[0];",
     "camera film state is not in OslHit", false},
    {"camera:pixelaspect", "float", "output float aspect",
     "float v_ = 0.0; int got_ = getattribute(\"camera:pixelaspect\", v_);"
     " result = float(got_) + v_;",
     "camera film state is not in OslHit", false},
    {"camera:clip_near", "float", "output float near",
     "float v_ = 0.0; int got_ = getattribute(\"camera:clip_near\", v_);"
     " result = float(got_) + v_;",
     "camera film state is not in OslHit", false},
    {"camera:clip_far", "float", "output float far",
     "float v_ = 0.0; int got_ = getattribute(\"camera:clip_far\", v_);"
     " result = float(got_) + v_;",
     "camera film state is not in OslHit", false},
    {"camera:clip", "point", "output point clip",
     "point v_ = point(0.0); int got_ = getattribute(\"camera:clip\", v_);"
     " result = float(got_) + v_[0];",
     "camera film state is not in OslHit", false},
    {"camera:dofrandom", "float", "output float r",
     "float v_ = 0.0; int got_ = getattribute(\"camera:dofrandom\", v_);"
     " result = float(got_) + v_;",
     "depth-of-field lens state is not in OslHit", false},
    {"camera:fov", "float", "output float fov",
     "float v_ = 0.0; int got_ = getattribute(\"camera:fov\", v_);"
     " result = float(got_) + v_;",
     "camera film state is not in OslHit", false},
    {"camera:projection", "int", "output int projection",
     "int v_ = 0; int got_ = getattribute(\"camera:projection\", v_);"
     " result = float(got_) + float(v_);",
     "perspective/orthographic state is not in OslHit", false},
    {"camera:distortion", "float", "output float distortion",
     "float v_ = 0.0; int got_ = getattribute(\"camera:distortion\", v_);"
     " result = float(got_) + v_;",
     "camera lens state is not in OslHit", false},
    {"shutter", "float", "output float shutter",
     "float v_ = 0.0; int got_ = getattribute(\"shutter\", v_);"
     " result = float(got_) + v_;",
     "OslHit.time", false},
    {"shutter_open", "float", "output float open",
     "float v_ = 0.0; int got_ = getattribute(\"shutter_open\", v_);"
     " result = float(got_) + v_;",
     "shutter interval is not in OslHit", false},
    {"shutter_close", "float", "output float close",
     "float v_ = 0.0; int got_ = getattribute(\"shutter_close\", v_);"
     " result = float(got_) + v_;",
     "shutter interval is not in OslHit", false},
    {"shutter_reltime", "float", "output float rel",
     "float v_ = 0.0; int got_ = getattribute(\"shutter_reltime\", v_);"
     " result = float(got_) + v_;",
     "shutter interval is not in OslHit", false},
    {"hit:offset", "float", "output float offset",
     "float v_ = 0.0; int got_ = getattribute(\"hit:offset\", v_);"
     " result = float(got_) + v_;",
     "self-intersection offset is not in OslHit", false},
    {"hit:t", "float", "output float t",
     "float v_ = 0.0; int got_ = getattribute(\"hit:t\", v_);"
     " result = float(got_) + v_;",
     "primary-ray depth is not in OslHit", false},
    {"hit:pathlength", "float", "output float len",
     "float v_ = 0.0; int got_ = getattribute(\"hit:pathlength\", v_);"
     " result = float(got_) + v_;",
     "path length is not in OslHit", false},
    {"hit:obj-color", "color", "output color c",
     "color v_ = color(0.0); int got_ = getattribute(\"hit:obj-color\", v_);"
     " result = float(got_) + v_[0];",
     "object colour is not in OslHit", false},
    {"hit:obj-seed", "float", "output float seed",
     "float v_ = 0.0; int got_ = getattribute(\"hit:obj-seed\", v_);"
     " result = float(got_) + v_;",
     "object seed is not in OslHit", false},
    {"hit:instance-id", "float", "output float id",
     "float v_ = 0.0; int got_ = getattribute(\"hit:instance-id\", v_);"
     " result = float(got_) + v_;",
     "instance id is not in OslHit", false},
    {"hit:uv", "point", "output point uv",
     "point v_ = point(0.0); int got_ = getattribute(\"hit:uv\", v_);"
     " result = float(got_) + v_[0];",
     "u/v are separate scalars; no float2 destination", false},
    {"hit:smooth-normal", "normal", "output normal n",
     "normal v_ = normal(0.0); int got_ = getattribute(\"hit:smooth-normal\","
     " v_); result = float(got_) + v_[0];",
     "OslHit.N", false},
    {"hit:w", "float", "output float w",
     "float v_ = 0.0; int got_ = getattribute(\"hit:w\", v_);"
     " result = float(got_) + v_;",
     "surface w coordinate is not in OslHit", false},
    {"hit:local-shader-dir", "vector", "output vector dir",
     "vector v_ = vector(0.0); int got_ ="
     " getattribute(\"hit:local-shader-dir\", v_);"
     " result = float(got_) + v_[0];",
     "shader-space ray direction is not in OslHit", false},
    {"pixel:pos", "point", "output point pos",
     "point v_ = point(0.0); int got_ = getattribute(\"pixel:pos\", v_);"
     " result = float(got_) + v_[0];",
     "film pixel state is not in OslHit", false},
    {"color:wavelengths", "color", "output color wavelengths",
     "color v_ = color(0.0); int got_ ="
     " getattribute(\"color:wavelengths\", v_);"
     " result = float(got_) + v_[0];",
     "spectral lane state is not in OslHit", false},
    {"osl:version", "int", "output int version",
     "int v_ = 0; int got_ = getattribute(\"osl:version\", v_);"
     " result = float(got_) + float(v_);",
     "pinned OSL language version", false},
};

static_assert(sizeof(kContextRows) / sizeof(kContextRows[0]) == 26,
              "the reference shading context is 26 keys; update the plan and "
              "the smoke test when it changes");

// ── P3c: the 22 texture/UV rows, in reference catalog order ────────────────
// The names are the reference renderer's internal wrappers, not OSL builtins.
// Each probe exercises the native `texture`/`texture3d` operation the wrapper
// implements, including the P3c `mirror`/`black` wrap modes.
const OslConformanceRow kTextureRows[] = {
    {"_applyUvAddressModes", "int",
     "output float uOut, output float vOut, output float texelOut, float u, "
     "float v, int sizeU, int sizeV, string borderModeU, string borderModeV",
     "result = texture(\"probe.png\", a_, b_, \"wrap\", \"mirror\");",
     "native wrap modes: periodic/clamp/mirror/black", true},
    {"_texture_1d_float", "float",
     "string filename, string borderModeX, float x",
     "result = texture(\"probe.png\", a_, 0.0, \"wrap\", \"periodic\");",
     "2D sampler with a constant second axis", true},
    {"_texture_1d_float4", "color",
     "output float A, string filename, string borderModeX, float x",
     "float av_ = 0.0; color cv_ = texture(\"probe.png\", a_, 0.0, \"wrap\", \"periodic\", \"alpha\", av_); result = cv_[0] + av_;",
     "colour + alpha from the 2D sampler", true},
    {"_texture_2d_float", "float",
     "string filename, string borderModeX, string borderModeY, float x, "
     "float y",
     "result = texture(\"probe.png\", a_, b_, \"wrap\", \"periodic\");",
     "native 2D texture()", true},
    {"_texture_2d_float4", "color",
     "output float A, string filename, string borderModeX, string borderModeY,"
     " float x, float y",
     "float av_ = 0.0; color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"periodic\", \"alpha\", av_); result = cv_[0] + av_;",
     "native 2D texture() with alpha", true},
    {"_texture_3d_float", "float",
     "string filename, string borderModeX, string borderModeY, string "
     "borderModeZ, float x, float y, float z",
     "result = texture3d(\"probe.tex\", pa_, \"wrap\", \"periodic\");",
     "native texture3d()", true},
    {"_texture_3d_float4", "color",
     "output float A, string filename, string borderModeX, string borderModeY,"
     " string borderModeZ, float x, float y, float z",
     "float av_ = 0.0; color cv_ = texture3d(\"probe.tex\", pa_, \"wrap\", \"periodic\", \"alpha\", av_); result = cv_[0] + av_;",
     "native texture3d() with alpha", true},
    {"_texture_F16_MONO", "float",
     "string filename, string borderModeU, string borderModeV, float u, "
     "float v",
     "result = texture(\"probe.png\", a_, b_, \"wrap\", \"clamp\");",
     "mono sampler (source texels are already linear)", true},
    {"_texture_F16_RGBA", "color",
     "output float A, string filename, string borderModeU, string borderModeV,"
     " float u, float v",
     "float av_ = 0.0; color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"clamp\", \"alpha\", av_); result = cv_[0] + av_;",
     "RGBA sampler with alpha", true},
    {"_texture_F32_MONO", "float",
     "string filename, string borderModeU, string borderModeV, float u, "
     "float v",
     "result = texture(\"probe.png\", a_, b_, \"wrap\", \"clamp\");",
     "mono sampler (F32 shares the float path)", true},
    {"_texture_F32_RGBA", "color",
     "output float A, string filename, string borderModeU, string borderModeV,"
     " float u, float v",
     "float av_ = 0.0; color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"clamp\", \"alpha\", av_); result = cv_[0] + av_;",
     "RGBA sampler with alpha", true},
    {"_texture_U8_MONO", "float",
     "string filename, string borderModeU, string borderModeV, float u, "
     "float v",
     "result = texture(\"probe.png\", a_, b_, \"wrap\", \"clamp\");",
     "mono sampler (U8 shares the float path)", true},
    {"_texture_U8_RGBA", "color",
     "output float A, string filename, string borderModeU, string borderModeV,"
     " float u, float v",
     "float av_ = 0.0; color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"clamp\", \"alpha\", av_); result = cv_[0] + av_;",
     "RGBA sampler with alpha", true},
    {"_texture_dirt", "float", "int dirtIndex",
     "result = texture(\"probe.png\", a_, b_, \"wrap\", \"clamp\");",
     "logical label; the registry index is a plan binding", true},
    {"_virtualTextureRGBA", "color",
     "output float A, string filename, string borderModeU, string borderModeV,"
     " float u, float v",
     "float av_ = 0.0; color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"periodic\", \"alpha\", av_); result = cv_[0] + av_;",
     "single-layer fold: virtual texture -> 2D sampler", true},
    {"_virtualTextureY", "float",
     "string filename, string borderModeU, string borderModeV, float u, "
     "float v",
     "result = texture(\"probe.png\", a_, b_, \"wrap\", \"periodic\");",
     "single-layer fold: virtual texture -> 2D sampler", true},
    {"mx_image_color3", "void",
     "textureresource file, string layer, color default_value, vector2 "
     "texcoord, string uaddressmode, string vaddressmode, string filtertype, "
     "string framerange, int frameoffset, string frameendaction, output color "
     "out",
     "color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"black\"); result = cv_[0];",
     "native texture() with black fill", true},
    {"mx_image_color4", "void",
     "textureresource file, string layer, color4 default_value, vector2 "
     "texcoord, string uaddressmode, string vaddressmode, string filtertype, "
     "string framerange, int frameoffset, string frameendaction, output color4 "
     "out",
     "float av_ = 0.0; color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"black\", \"alpha\", av_); result = cv_[0] + av_;",
     "colour + alpha (no color4 type in the OSL slice)", true},
    {"mx_image_float", "void",
     "textureresource file, string layer, float default_value, vector2 "
     "texcoord, string uaddressmode, string vaddressmode, string filtertype, "
     "string framerange, int frameoffset, string frameendaction, output float "
     "out",
     "result = texture(\"probe.png\", a_, b_, \"wrap\", \"black\");",
     "native texture() with black fill", true},
    {"mx_image_vector2", "void",
     "textureresource file, string layer, vector2 default_value, vector2 "
     "texcoord, string uaddressmode, string vaddressmode, string filtertype, "
     "string framerange, int frameoffset, string frameendaction, output "
     "vector2 out",
     "color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"black\"); result = cv_[0] + cv_[1];",
     "two lanes of the colour result (no vector2 type)", true},
    {"mx_image_vector3", "void",
     "textureresource file, string layer, vector default_value, vector2 "
     "texcoord, string uaddressmode, string vaddressmode, string filtertype, "
     "string framerange, int frameoffset, string frameendaction, output "
     "vector out",
     "color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"black\"); result = cv_[0] + cv_[1] + cv_[2];",
     "three lanes of the colour result", true},
    {"mx_image_vector4", "void",
     "textureresource file, string layer, vector4 default_value, vector2 "
     "texcoord, string uaddressmode, string vaddressmode, string filtertype, "
     "string framerange, int frameoffset, string frameendaction, output "
     "vector4 out",
     "float av_ = 0.0; color cv_ = texture(\"probe.png\", a_, b_, \"wrap\", \"black\", \"alpha\", av_); result = cv_[0] + av_;",
     "three lanes + alpha (no vector4 type)", true},
};

static_assert(sizeof(kTextureRows) / sizeof(kTextureRows[0]) == 22,
              "the reference texture surface is 22 rows; update the plan and "
              "the smoke test when it changes");

// ── P3d: the 62 procedural/noise rows, in reference catalog order ──────────
// These are renderer effect wrappers, not OSL builtins. Each row maps to the
// shared primitive it is built from; the probe exercises that primitive. The
// report marks every row `reference_only` so coverage is never mistaken for a
// ported wrapper.
const OslConformanceRow kProceduralRows[] = {
    {"blaschkeProduct", "color", "point uv, float timestamp", kPaletteProbe,
     "complex arithmetic + cosine palette", true},
    {"blaschkeProductB", "vector", "vector a, vector z", kPaletteProbe,
     "complex arithmetic + cosine palette", true},
    {"blaschkeProductCD", "vector", "vector a, vector b", kPaletteProbe,
     "complex arithmetic + cosine palette", true},
    {"blaschkeProductCM", "vector", "vector a, vector b", kPaletteProbe,
     "complex arithmetic + cosine palette", true},
    {"blaschkeProductPalette", "vector", "float v", kPaletteProbe,
     "cosine palette", true},
    {"blaschkeProductPosition", "vector", "float t", kPaletteProbe,
     "complex arithmetic + cosine palette", true},
    {"candleFlame", "color", "point uv, float timestamp", kNoiseProbe,
     "perlin/value noise + palette", true},
    {"combustibleVoronoi", "color", "point uv, float timestamp", kCellProbe,
     "cell noise (Worley family)", true},
    {"fireEmitter", "color", "point uv, float timestamp", kNoiseProbe,
     "perlin/value noise", true},
    {"fireEmitterSnoise", "float", "vector Uv, float res", kSnoiseProbe,
     "snoise", true},
    {"fract", "vector", "vector x", kFractProbe, "floor/fract arithmetic",
     true},
    {"fract", "float", "float x", kFractProbe, "floor/fract arithmetic", true},
    {"fractal", "color", "point uv, float timestamp", kNoiseProbe,
     "fBm over value noise", true},
    {"fractal2", "color", "point uv, float timestamp", kNoiseProbe,
     "fBm over value noise", true},
    {"fractal2N", "float", "output vector p, int j", kNoiseProbe,
     "fBm over value noise", true},
    {"fractal3", "color", "point uv, float timestamp", kNoiseProbe,
     "fBm over value noise", true},
    {"fractal3B", "point", "point a", kNoiseProbe, "fBm over value noise",
     true},
    {"fractal3F", "vector", "vector E, float Time", kNoiseProbe,
     "fBm over value noise", true},
    {"fractalField", "float", "vector pos, float s, float timestamp",
     kNoiseProbe, "fBm over value noise", true},
    {"fractalRaymarch", "vector",
     "vector ro, vector rd, vector tminmax, float timestamp", kNoiseProbe,
     "fBm over value noise", true},
    {"kaleidoscope", "color", "point uv, float timestamp", kTrigProbe,
     "polar fold (atan2/sin/cos)", true},
    {"kaleidoscopeChannel", "float", "vector tx, float timestamp", kTrigProbe,
     "polar fold (atan2/sin/cos)", true},
    {"kaleidoscopeCoordToHex", "vector",
     "vector coord, float scale, float angle", kTrigProbe,
     "polar fold (atan2/sin/cos)", true},
    {"kaleidoscopeHexToCell", "vector", "vector hex, float m", kTrigProbe,
     "polar fold (atan2/sin/cos)", true},
    {"kaleidoscopeHexToFloat", "float", "vector hex, float amt", kTrigProbe,
     "polar fold (atan2/sin/cos)", true},
    {"mist", "color", "point uv, float timestamp", kNoiseProbe,
     "value noise + fBm", true},
    {"mistPerlinNoise", "float", "vector uvw", kNoiseProbe,
     "perlin noise", true},
    {"mistSmoothNoise", "float", "vector uv", kNoiseProbe,
     "smooth value noise", true},
    {"neonStripes", "color", "point uv, float timestamp", kTrigProbe,
     "sin/cos stripes", true},
    {"noiseSmokeFlow", "color", "point uv, float timestamp", kNoiseProbe,
     "fBm domain warp", true},
    {"noiseSmokeFlowFbm", "float", "vector Pos", kNoiseProbe,
     "fBm domain warp", true},
    {"noiseSmokeFlowNoise", "float", "vector pos", kNoiseProbe,
     "fBm domain warp", true},
    {"nsin", "float", "float value", kTrigProbe, "sin", true},
    {"paintColors", "color", "point uv, float timestamp", kPaletteProbe,
     "noise + cosine palette", true},
    {"paintColors2", "color", "point uv, float timestamp", kPaletteProbe,
     "noise + cosine palette", true},
    {"particles", "color", "point uv, float timestamp", kCellProbe,
     "cell noise (Worley family)", true},
    {"portal", "color", "point uv, float timestamp", kCellProbe,
     "value noise + Worley", true},
    {"portalColor", "color", "float Grad", kPaletteProbe,
     "cosine palette", true},
    {"portalFire", "float", "point n", kCellProbe, "value noise + Worley",
     true},
    {"portalNoise", "float", "point n", kCellProbe, "value noise + Worley",
     true},
    {"portalPolarMap", "point", "point uv, float shift, float inner",
     kTrigProbe, "polar map (atan2/sin/cos)", true},
    {"portalRamp", "vector", "float t", kPaletteProbe, "cosine palette", true},
    {"portalShade", "float", "point uv, float t", kCellProbe,
     "value noise + Worley", true},
    {"radial", "float", "vector p, float offset, float repeat", kTrigProbe,
     "radial atan2/sqrt", true},
    {"skinner", "color", "point uv, float timestamp", kTrigProbe,
     "parametric sine waves", true},
    {"skinnerGetWaves", "float", "vector pos", kTrigProbe,
     "parametric sine waves", true},
    {"skinnerWave", "float",
     "vector uv, vector emitter, float speed, float phase, float timeshift",
     kTrigProbe, "parametric sine waves", true},
    {"skinnerWaveDrag", "vector", "vector uv, vector emitter", kTrigProbe,
     "parametric sine waves", true},
    {"spiral", "color", "point uv, float timestamp", kTrigProbe,
     "polar spiral (atan2/sin/cos)", true},
    {"starScroller", "color", "point uv, float timestamp", kCellProbe,
     "cell noise star field", true},
    {"sunSurface", "color", "point uv, float timestamp", kNoiseProbe,
     "fBm + Worley", true},
    {"sunSurfaceFbm4", "float", "vector pos", kNoiseProbe,
     "4-octave fBm", true},
    {"sunSurfaceFbm6", "float", "vector pos", kNoiseProbe,
     "6-octave fBm", true},
    {"sunSurfaceGetColor", "vector", "vector p, float Time", kNoiseProbe,
     "fBm + Worley palette", true},
    {"sunSurfaceGetFBM", "float",
     "vector q, float Time, output vector ron", kNoiseProbe, "fBm", true},
    {"sunSurfaceSquareNoise", "float", "vector x", kNoiseProbe,
     "squared value noise", true},
    {"sunSurfaceVoronoi2D", "float", "vector n", kCellProbe,
     "Worley cell noise", true},
    {"tunnel", "color", "point uv, float timestamp", kNoiseProbe,
     "fBm tunnel", true},
    {"voronoi", "float", "vector pos", kCellProbe, "Worley cell noise", true},
    {"voronoiFirePalette", "vector", "float i", kPaletteProbe,
     "cosine palette", true},
    {"voronoiNoiseLayers", "float", "vector pos, float timestamp", kCellProbe,
     "Worley cell noise", true},
    {"waveyColors", "color", "point uv, float timestamp", kTrigProbe,
     "sine waves + palette", true},
};

static_assert(sizeof(kProceduralRows) / sizeof(kProceduralRows[0]) == 62,
              "the reference procedural surface is 62 rows; update the plan "
              "and the smoke test when it changes");

std::string probe_source(const char* probe) {
  std::string source = "shader osl_probe(output float result = 0.0)\n{\n";
  source += kPreamble;
  source += "    ";
  source += probe;
  source += "\n}\n";
  return source;
}

OslConformanceResult probe_row(const OslConformanceRow& row) {
  OslConformanceResult result;
  result.row = &row;

  const osl::probe_runner::Outcome outcome = osl::probe_runner::run(
      probe_source(row.probe), std::string(row.name));
  switch (outcome.status) {
    case osl::probe_runner::Status::kSupported:
      result.status = OslStdlibStatus::kSupported;
      break;
    case osl::probe_runner::Status::kRefused:
      result.status = OslStdlibStatus::kRefused;
      break;
    case osl::probe_runner::Status::kMissing:
      result.status = OslStdlibStatus::kMissing;
      break;
  }
  result.detail = outcome.detail;
  result.frontend_ok = outcome.frontend_ok;
  result.emitter_ok = outcome.emitter_ok;
  return result;
}

std::string one_line(std::string text) {
  for (char& c : text) {
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  }
  return text;
}

}  // namespace

const char* osl_conformance_area_name(OslConformanceArea area) {
  switch (area) {
    case OslConformanceArea::kContext: return "context";
    case OslConformanceArea::kTexture: return "texture";
    case OslConformanceArea::kProcedural: return "procedural";
  }
  return "unknown";
}

const std::vector<OslConformanceRow>& osl_conformance_rows(
    OslConformanceArea area) {
  static const std::vector<OslConformanceRow> context(
      std::begin(kContextRows), std::end(kContextRows));
  static const std::vector<OslConformanceRow> texture(
      std::begin(kTextureRows), std::end(kTextureRows));
  static const std::vector<OslConformanceRow> procedural(
      std::begin(kProceduralRows), std::end(kProceduralRows));
  switch (area) {
    case OslConformanceArea::kContext: return context;
    case OslConformanceArea::kTexture: return texture;
    case OslConformanceArea::kProcedural: return procedural;
  }
  return context;
}

std::vector<OslConformanceResult> run_osl_conformance_selftest(
    OslConformanceArea area) {
  const std::vector<OslConformanceRow>& rows = osl_conformance_rows(area);
  std::vector<OslConformanceResult> results;
  results.reserve(rows.size());
  for (const OslConformanceRow& row : rows) results.push_back(probe_row(row));
  return results;
}

std::size_t print_osl_conformance_selftest(OslConformanceArea area,
                                           std::FILE* out) {
  if (out == nullptr) out = stdout;
  const std::vector<OslConformanceResult> results =
      run_osl_conformance_selftest(area);

  std::fprintf(out,
               "osl %s conformance: %zu rows "
               "(front end -> IR -> MSL; no device)\n",
               osl_conformance_area_name(area), results.size());
  std::fprintf(out, "  %-3s %-9s %-30s %-8s %s\n", "#", "status", "name",
               "return", "mapping / refusal");

  std::size_t supported = 0;
  std::size_t refused = 0;
  std::size_t missing = 0;
  std::size_t reference_only = 0;
  for (std::size_t index = 0; index < results.size(); ++index) {
    const OslConformanceResult& result = results[index];
    const OslConformanceRow& row = *result.row;
    switch (result.status) {
      case OslStdlibStatus::kSupported: ++supported; break;
      case OslStdlibStatus::kRefused: ++refused; break;
      case OslStdlibStatus::kMissing: ++missing; break;
    }
    if (row.reference_only) ++reference_only;

    std::string tail = row.note;
    if (result.status == OslStdlibStatus::kSupported) {
      if (row.reference_only) tail += "  [reference-only row]";
    } else {
      tail = one_line(result.detail);
    }
    std::fprintf(out, "  %-3zu %-9s %-30s %-8s %s\n", index + 1,
                 osl_stdlib_status_name(result.status), row.name,
                 row.return_type, tail.c_str());
  }

  std::fprintf(out,
               "osl %s: %zu supported, %zu refused, %zu missing "
               "(%zu reference-only rows)\n",
               osl_conformance_area_name(area), supported, refused, missing,
               reference_only);
  return refused + missing;
}

std::size_t print_osl_conformance_all(std::FILE* out) {
  if (out == nullptr) out = stdout;
  std::size_t unsupported = 0;
  unsupported += print_osl_conformance_selftest(
      OslConformanceArea::kContext, out);
  unsupported += print_osl_conformance_selftest(
      OslConformanceArea::kTexture, out);
  unsupported += print_osl_conformance_selftest(
      OslConformanceArea::kProcedural, out);
  return unsupported;
}

}  // namespace tetopath
