// tetopath — O2 texture/projection gate (docs/design/29-osl-gpu-compiler.md O2,
// docs/design/29 §3/§9).
//
// Hermetic: hand-authored `.oso` fixtures and generated cases go through the
// real pipeline (reader → IR → MSL → Metal). Pixel data is generated in the
// test, uploaded as RGBA32Float `MTLTexture`s, and sampled through the same
// probe the `osl_surface`/`osl_noise` gates use. Expected values come from a
// direct C++ transcription of the engine sampler (`sample_image` in
// src/core/material.cpp): normalized s/t, row 0 at t = 0, half-texel bilinear,
// repeat/clamp/mirror/black address modes, and sRGB decode after filtering.
//
// This is *not* the `osl_parity` gate: there is no OIIO/liboslexec oracle
// here. Texel-center lookups are checked exactly; general filtered lookups use
// the doc 34 filtering bound (mean < 0.002, max < 0.15) that the hardware
// sampler and the CPU reference already share. docs/design/29 §9 pins the
// slice to a documented approximation until ray differentials land.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "osl/ir.h"
#include "osl/msl_emitter.h"
#include "osl/oso_reader.h"
#include "tetopath/json.h"
#include "tetopath/osl_program.h"
#include "tetopath/scene.h"
#include "tetopath/shader_gpu.h"

using namespace tetopath;
using namespace tetopath::osl;

namespace {

int checks = 0;

void ok(bool condition, const std::string& what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what.c_str());
    std::exit(1);
  }
}

bool field_ok(double a, double b, double tol = 2e-5) {
  if (std::isfinite(a) != std::isfinite(b)) return false;
  if (!std::isfinite(a)) return true;
  return std::fabs(a - b) <=
         tol * std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

std::string fmt_float(float v) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.9g", double(v));
  return buffer;
}

std::string read_text(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return std::string();
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

// ── CPU reference: the engine's image sampler ──────────────────────────────

struct CpuImage {
  int width = 0;
  int height = 0;
  int depth = 1;
  std::vector<float> rgba;
  float at(int x, int y, int z, int channel) const {
    const size_t i = (size_t(z) * size_t(height) * size_t(width) +
                      size_t(y) * size_t(width) + size_t(x)) * 4;
    return rgba[i + size_t(channel)];
  }
};

// P3c wrap modes: 0 repeat, 1 clamp, 2 mirror, 3 black. `mirror` is
// mirrored_repeat (reflect without repeating the edge texel); `black` returns
// -1 outside the extent so the caller can contribute zero to the filter.
int wrap_index(int i, int n, int wrap) {
  if (wrap == 3) return (i < 0 || i >= n) ? -1 : i;
  if (n <= 1) return 0;
  if (wrap == 1) return std::max(0, std::min(n - 1, i));
  if (wrap == 2) {
    i %= 2 * n;
    if (i < 0) i += 2 * n;
    return i >= n ? 2 * n - i - 1 : i;
  }
  i %= n;
  return i < 0 ? i + n : i;
}

float srgb_channel(float c) {
  return c <= 0.04045f ? c / 12.92f
                       : float(std::pow((double(c) + 0.055) / 1.055, 2.4));
}

void decode_srgb(float c[4]) {
  c[0] = srgb_channel(c[0]);
  c[1] = srgb_channel(c[1]);
  c[2] = srgb_channel(c[2]);
}

void bilinear2d(const CpuImage& image, float u, float v, int wrap,
                float out[4]) {
  const double x = double(u) * double(image.width) - 0.5;
  const double y = double(v) * double(image.height) - 0.5;
  const int x0 = int(std::floor(x));
  const int y0 = int(std::floor(y));
  const float fx = float(x - double(x0));
  const float fy = float(y - double(y0));
  float c[2][2][4];
  for (int dy = 0; dy < 2; ++dy) {
    for (int dx = 0; dx < 2; ++dx) {
      const int px = wrap_index(x0 + dx, image.width, wrap);
      const int py = wrap_index(y0 + dy, image.height, wrap);
      for (int k = 0; k < 4; ++k)
        c[dy][dx][k] = (px < 0 || py < 0) ? 0.0f : image.at(px, py, 0, k);
    }
  }
  for (int k = 0; k < 4; ++k) {
    const float top = c[0][0][k] * (1.0f - fx) + c[0][1][k] * fx;
    const float bottom = c[1][0][k] * (1.0f - fx) + c[1][1][k] * fx;
    out[k] = top * (1.0f - fy) + bottom * fy;
  }
}

void trilinear3d(const CpuImage& image, const float p[3], int wrap,
                 float out[4]) {
  const double x = double(p[0]) * double(image.width) - 0.5;
  const double y = double(p[1]) * double(image.height) - 0.5;
  const double z = double(p[2]) * double(image.depth) - 0.5;
  const int x0 = int(std::floor(x));
  const int y0 = int(std::floor(y));
  const int z0 = int(std::floor(z));
  const float fx = float(x - double(x0));
  const float fy = float(y - double(y0));
  const float fz = float(z - double(z0));
  float acc[4] = {0, 0, 0, 0};
  for (int dz = 0; dz < 2; ++dz) {
    for (int dy = 0; dy < 2; ++dy) {
      for (int dx = 0; dx < 2; ++dx) {
        const int px = wrap_index(x0 + dx, image.width, wrap);
        const int py = wrap_index(y0 + dy, image.height, wrap);
        const int pz = wrap_index(z0 + dz, image.depth, wrap);
        const float wx = dx ? fx : 1.0f - fx;
        const float wy = dy ? fy : 1.0f - fy;
        const float wz = dz ? fz : 1.0f - fz;
        const float w = wx * wy * wz;
        if (px < 0 || py < 0 || pz < 0) continue;
        for (int k = 0; k < 4; ++k) acc[k] += w * image.at(px, py, pz, k);
      }
    }
  }
  for (int k = 0; k < 4; ++k) out[k] = acc[k];
}

void environment_uv(const float dir[3], float* u, float* v) {
  const double len2 = double(dir[0]) * dir[0] + double(dir[1]) * dir[1] +
                      double(dir[2]) * dir[2];
  double x = dir[0], y = dir[1], z = dir[2];
  if (len2 > 1e-20) {
    const double inv = 1.0 / std::sqrt(len2);
    x *= inv;
    y *= inv;
    z *= inv;
  } else {
    x = 0.0;
    y = 1.0;
    z = 0.0;
  }
  *u = float(std::atan2(z, x) / (2.0 * M_PI) + 0.5);
  *v = float(std::acos(std::max(-1.0, std::min(1.0, y))) / M_PI);
}

void cpu_lookup(int kind, const CpuImage& image, const GpuOslSurfaceSample& s,
                int wrap, bool srgb, float out[4]) {
  if (kind == 0) {
    bilinear2d(image, s.u, s.v, wrap, out);
  } else if (kind == 1) {
    trilinear3d(image, s.P, wrap, out);
  } else {
    float u = 0.0f, v = 0.0f;
    environment_uv(s.I, &u, &v);
    bilinear2d(image, u, v, 1, out);
  }
  if (srgb) decode_srgb(out);
}

// ── Test images ─────────────────────────────────────────────────────────────

CpuImage make_2d(int w, int h) {
  CpuImage image;
  image.width = w;
  image.height = h;
  image.rgba.resize(size_t(w) * size_t(h) * 4);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t(y) * size_t(w) + size_t(x)) * 4;
      image.rgba[i + 0] = 0.08f + 0.21f * float(x);
      image.rgba[i + 1] = 0.11f + 0.17f * float(y);
      image.rgba[i + 2] = 0.23f + 0.09f * float(x + y);
      image.rgba[i + 3] = 0.5f + 0.1f * float(x + y);
    }
  }
  return image;
}

CpuImage make_3d(int w, int h, int d) {
  CpuImage image;
  image.width = w;
  image.height = h;
  image.depth = d;
  image.rgba.resize(size_t(w) * size_t(h) * size_t(d) * 4);
  for (int z = 0; z < d; ++z) {
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const size_t i =
            (size_t(z) * size_t(h) * size_t(w) + size_t(y) * size_t(w) +
             size_t(x)) * 4;
        image.rgba[i + 0] = 0.09f + 0.13f * float(x + y);
        image.rgba[i + 1] = 0.12f + 0.19f * float(y + z);
        image.rgba[i + 2] = 0.16f + 0.11f * float(x + z);
        image.rgba[i + 3] = 0.7f;
      }
    }
  }
  return image;
}

// Serialize the test's RGBA table as the documented `.tvox` container
// (docs/design/13 §2): magic, extent/channel line, then z/y/x-major float32.
bool write_tvox(const std::string& path, const CpuImage& image) {
  std::error_code mkdir_error;
  std::filesystem::create_directories(
      std::filesystem::path(path).parent_path(), mkdir_error);
  std::vector<unsigned char> bytes;
  const char magic[] = "TETOPATH-VOX 1\n";
  bytes.insert(bytes.end(), magic, magic + sizeof(magic) - 1);
  char header[96];
  const int n = std::snprintf(header, sizeof(header), "%d %d %d 4\n",
                              image.width, image.height, image.depth);
  bytes.insert(bytes.end(), header, header + n);
  for (float value : image.rgba) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    bytes.push_back(static_cast<unsigned char>(bits & 0xffu));
    bytes.push_back(static_cast<unsigned char>((bits >> 8) & 0xffu));
    bytes.push_back(static_cast<unsigned char>((bits >> 16) & 0xffu));
    bytes.push_back(static_cast<unsigned char>((bits >> 24) & 0xffu));
  }
  std::ofstream file(path, std::ios::binary);
  if (!file) return false;
  file.write(reinterpret_cast<const char*>(bytes.data()),
             std::streamsize(bytes.size()));
  return static_cast<bool>(file);
}

std::vector<GpuOslSurfaceSample> make_samples(int count, uint32_t seed) {
  std::vector<GpuOslSurfaceSample> samples(static_cast<size_t>(count));
  uint32_t state = seed;
  auto next = [&]() {
    state = state * 1664525u + 1013904223u;
    return float((state >> 8) & 0xFFFFu) / 65535.0f;
  };
  for (GpuOslSurfaceSample& s : samples) {
    s.u = next() * 1.8f - 0.4f;
    s.v = next() * 1.8f - 0.4f;
    s.P[0] = next() * 1.8f - 0.4f;
    s.P[1] = next() * 1.8f - 0.4f;
    s.P[2] = next() * 1.8f - 0.4f;
    // Unit-ish directions for environment lookups.
    const float theta = next() * 2.0f * float(M_PI);
    const float y = next() * 2.0f - 1.0f;
    const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
    s.I[0] = r * std::cos(theta);
    s.I[1] = y;
    s.I[2] = r * std::sin(theta);
    s.N[0] = 0.0f;
    s.N[1] = 1.0f;
    s.N[2] = 0.0f;
    s.Ng[0] = 0.0f;
    s.Ng[1] = 1.0f;
    s.Ng[2] = 0.0f;
    s.time = 0.0f;
  }
  return samples;
}

// Texel-center samples: these must match the CPU reference exactly (no
// filtering, no mip selection). `kind` picks the coordinate convention.
std::vector<GpuOslSurfaceSample> make_centers(int kind, const CpuImage& image) {
  std::vector<GpuOslSurfaceSample> samples;
  GpuOslSurfaceSample base{};
  base.N[1] = 1.0f;
  base.Ng[1] = 1.0f;
  if (kind == 0) {
    for (int y = 0; y < image.height; ++y)
      for (int x = 0; x < image.width; ++x) {
        GpuOslSurfaceSample s = base;
        s.u = (float(x) + 0.5f) / float(image.width);
        s.v = (float(y) + 0.5f) / float(image.height);
        samples.push_back(s);
      }
  } else if (kind == 1) {
    for (int z = 0; z < image.depth; ++z)
      for (int y = 0; y < image.height; ++y)
        for (int x = 0; x < image.width; ++x) {
          GpuOslSurfaceSample s = base;
          s.P[0] = (float(x) + 0.5f) / float(image.width);
          s.P[1] = (float(y) + 0.5f) / float(image.height);
          s.P[2] = (float(z) + 0.5f) / float(image.depth);
          samples.push_back(s);
        }
  } else {
    for (int y = 0; y < image.height; ++y)
      for (int x = 0; x < image.width; ++x) {
        const float u = (float(x) + 0.5f) / float(image.width);
        const float v = (float(y) + 0.5f) / float(image.height);
        const float theta = v * float(M_PI);
        const float phi = (u - 0.5f) * 2.0f * float(M_PI);
        GpuOslSurfaceSample s = base;
        s.I[0] = std::cos(phi) * std::sin(theta);
        s.I[1] = std::cos(theta);
        s.I[2] = std::sin(phi) * std::sin(theta);
        samples.push_back(s);
      }
  }
  return samples;
}

// ── Emit + dispatch ─────────────────────────────────────────────────────────

bool metal_compile(const std::string& msl, const std::string& air) {
  const char* metal = std::getenv("TETOPATH_OSL_METAL");
  if (metal && std::string(metal) == "0") return true;
  std::string prefix;
  if (!std::getenv("DEVELOPER_DIR") &&
      std::filesystem::exists("/Applications/Xcode.app/Contents/Developer")) {
    prefix = "DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer ";
  }
  const std::string cmd = prefix + "xcrun -sdk macosx metal -x metal -c '" +
                          msl + "' -o '" + air + "'";
  return std::system(cmd.c_str()) == 0;
}

struct Emitted {
  MslArtifact artifact;
  std::string error;
};

// Plan-side metadata for the gettextureinfo tests: the committed grid fixture
// is a 4x4 three-channel image. Unknown names fail like an unreadable file, so
// the emitter's resolver-failure path is exercised too.
bool test_texture_info(const std::string& name, MslTextureInfo* info,
                       std::string* error) {
  if (name == "grid") {
    info->width = 4;
    info->height = 4;
    info->depth = 1;
    info->channels = 3;
    return true;
  }
  if (name == "build/osl_texture/volume.tvox") {
    info->width = 2;
    info->height = 2;
    info->depth = 2;
    info->channels = 4;
    return true;
  }
  if (error) *error = "no image named '" + name + "'";
  return false;
}

Emitted emit_oso(const std::string& text, const std::string& tag,
                 bool with_info = true) {
  Emitted out;
  std::error_code mkdir_error;
  std::filesystem::create_directories("build/osl_texture", mkdir_error);
  const std::string path = "build/osl_texture/" + tag + ".oso";
  {
    std::ofstream file(path, std::ios::binary);
    ok(static_cast<bool>(file), "create " + path);
    file << text;
  }
  Program program;
  ParseError parse_error;
  if (!parse_oso_file(path, &program, &parse_error)) {
    out.error = "parse: " + parse_error.format();
    return out;
  }
  ir::Module module;
  ir::IrError ir_error;
  if (!ir::build_ir(program, &module, &ir_error)) {
    out.error = "IR: " + ir_error.format();
    return out;
  }
  MslEmitOptions options;
  options.role = "surface";
  if (with_info) options.texture_info = test_texture_info;
  MslError emit_error;
  if (!emit_msl(module, options, &out.artifact, &emit_error)) {
    out.error = emit_error.format();
    return out;
  }
  return out;
}

struct Dispatch {
  bool ran = false;
  std::string error;
  std::vector<OslSurfaceValues> values;
};

Dispatch dispatch(const MslArtifact& artifact, const std::string& tag,
                  const std::vector<GpuOslSurfaceSample>& samples,
                  const std::vector<CpuImage>& images) {
  Dispatch out;
  const std::string msl = "build/osl_texture/" + tag + ".msl";
  const std::string air = "build/osl_texture/" + tag + ".air";
  {
    std::ofstream file(msl, std::ios::binary);
    ok(static_cast<bool>(file), "create " + msl);
    file << artifact.source;
  }
  ok(metal_compile(msl, air), "generated texture MSL compiles: " + tag);

  GpuOslSurfaceProgram program;
  program.source = artifact.source;
  program.entry_name = artifact.entry_name;
  program.params_struct = artifact.params_struct;
  program.result_struct = artifact.result_struct;
  program.token = artifact.entry_name.substr(std::string("osl_shade_").size());
  ok(artifact.textures.size() == images.size(),
     tag + ": one image per emitted texture binding");
  for (size_t i = 0; i < artifact.textures.size(); ++i) {
    GpuOslTexture gpu;
    gpu.kind = artifact.textures[i].kind;
    gpu.width = images[i].width;
    gpu.height = images[i].height;
    gpu.depth = images[i].depth;
    gpu.rgba = images[i].rgba;
    program.textures.push_back(std::move(gpu));
  }
  out.values.resize(samples.size());
  GpuOslSurfaceTiming timing;
  out.ran = gpu_osl_surface_eval(program, nullptr, 0, samples.data(),
                                 int(samples.size()), out.values.data(),
                                 &timing, &out.error);
  return out;
}

// ── Generated .oso source ───────────────────────────────────────────────────

struct TexCase {
  std::string tag;
  std::string op = "texture";  // texture / texture3d / environment
  std::string file = "grid";
  int wrap = 0;  // 0 repeat, 1 clamp, 2 mirror, 3 black
  bool srgb = false;
  bool alpha = false;
  bool float_result = false;
};

std::string slot_header(const std::string& name) {
  std::ostringstream out;
  out << "OpenShadingLanguage 1.00\n";
  out << "shader " << name << "\n";
  out << "oparam\tcolor\talbedo\t0 0 0\t\t%read{2147483647,-1} "
         "%write{0,0}\n";
  out << "oparam\tfloat\troughness\t0\t\t%read{2147483647,-1} "
         "%write{0,0}\n";
  out << "oparam\tcolor\tf0\t0 0 0\t\t%read{2147483647,-1} %write{0,0}\n";
  out << "oparam\tfloat\ttransmission\t0\t\t%read{2147483647,-1} "
         "%write{0,0}\n";
  out << "oparam\tcolor\temissionColor\t0 0 0\t\t%read{2147483647,-1} "
         "%write{0,0}\n";
  out << "oparam\tfloat\temissionWeight\t0\t\t%read{2147483647,-1} "
         "%write{0,0}\n";
  out << "global\tpoint\tP\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tvector\tI\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tfloat\tu\t%read{0,0} %write{2147483647,-1}\n";
  out << "global\tfloat\tv\t%read{0,0} %write{2147483647,-1}\n";
  return out.str();
}

std::string const_string(const std::string& name, const std::string& value) {
  return "const\tstring\t" + name + "\t\"" + value +
         "\"\t%read{0,0} %write{2147483647,-1}\n";
}

std::string const_float(const std::string& name, const std::string& value) {
  return "const\tfloat\t" + name + "\t" + value +
         "\t%read{0,0} %write{2147483647,-1}\n";
}

std::string temp_symbol(const std::string& type, const std::string& name) {
  return "temp\t" + type + "\t" + name + "\t%read{0,0} %write{0,0}\n";
}

std::string wrap_name(int wrap) {
  switch (wrap) {
    case 1: return "clamp";
    case 2: return "mirror";
    case 3: return "black";
    default: return "repeat";
  }
}

std::string case_source(const TexCase& c) {
  std::ostringstream out;
  out << slot_header("tex_" + c.tag);
  out << const_string("$file", c.file);
  out << const_string("$wrap", "wrap");
  out << const_string("$wrapval", wrap_name(c.wrap));
  out << const_string("$space", "colorspace");
  out << const_string("$spaceval", c.srgb ? "sRGB" : "linear");
  out << const_string("$alpha", "alpha");
  if (c.alpha) out << temp_symbol("float", "$alphaout");
  if (c.float_result) out << temp_symbol("float", "$f");
  out << "code ___main___\n";
  const std::string dst = c.float_result ? "$f" : "albedo";
  out << '\t' << c.op << '\t' << dst << "\t$file\t"
      << (c.op == "texture" ? "u\tv" : (c.op == "texture3d" ? "P" : "I"))
      << "\t$wrap\t$wrapval\t$space\t$spaceval";
  if (c.alpha) out << "\t$alpha\t$alphaout";
  out << "\n";
  if (c.float_result) {
    out << "\tcolor\talbedo\t$f\t$f\t$f\n";
  }
  if (c.alpha) {
    out << "\tcolor\tf0\t$alphaout\t$alphaout\t$alphaout\n";
  }
  out << "\tend\n";
  return out.str();
}

// ── Checks ──────────────────────────────────────────────────────────────────

void check_centers(int kind, const CpuImage& image, int wrap,
                   bool srgb, bool replicated, const OslSurfaceValues* got,
                   int count, const std::string& tag) {
  for (int i = 0; i < count; ++i) {
    GpuOslSurfaceSample sample{};
    const std::vector<GpuOslSurfaceSample> centers = make_centers(kind, image);
    sample = centers[size_t(i)];
    float want[4] = {0, 0, 0, 0};
    cpu_lookup(kind, image, sample, wrap, srgb, want);
    // A float-result lookup is written to all three albedo channels by the
    // generated shader; compare every channel against the scalar sample.
    const float want_y = replicated ? want[0] : want[1];
    const float want_z = replicated ? want[0] : want[2];
    ok(field_ok(got[i].albedo.x, want[0], 2e-4) &&
           field_ok(got[i].albedo.y, want_y, 2e-4) &&
           field_ok(got[i].albedo.z, want_z, 2e-4),
       tag + " texel " + std::to_string(i) + " (got " +
           fmt_float(float(got[i].albedo.x)) + ", want " +
           fmt_float(want[0]) + ")");
  }
}

void check_filtered(int kind, const CpuImage& image, int wrap,
                    bool srgb, const std::vector<GpuOslSurfaceSample>& samples,
                    const OslSurfaceValues* got, const std::string& tag) {
  double sum = 0.0;
  double worst = 0.0;
  int n = 0;
  for (size_t i = 0; i < samples.size(); ++i) {
    float want[4] = {0, 0, 0, 0};
    cpu_lookup(kind, image, samples[i], wrap, srgb, want);
    const double d = std::fabs(got[i].albedo.x - double(want[0]));
    sum += d;
    worst = std::max(worst, d);
    ++n;
  }
  const double mean = n ? sum / double(n) : 0.0;
  ok(mean < 0.002 && worst < 0.15,
     tag + " filtered within doc 34 bound (mean " + fmt_float(float(mean)) +
         ", max " + fmt_float(float(worst)) + ")");
}

void run_case(const TexCase& c, const CpuImage& image) {
  Emitted emitted = emit_oso(case_source(c), c.tag);
  ok(emitted.error.empty(), c.tag + " emits: " + emitted.error);
  ok(emitted.artifact.textures.size() == 1,
     c.tag + " reflects one texture binding");
  ok(emitted.artifact.textures[0].kind ==
         (c.op == "texture3d" ? 1 : (c.op == "environment" ? 2 : 0)),
     c.tag + " reflects the texture kind");
  ok(emitted.artifact.textures[0].wrap == c.wrap,
     c.tag + " reflects wrap");
  ok(emitted.artifact.textures[0].srgb == (c.srgb ? 1 : 0),
     c.tag + " reflects colorspace");
  ok(!emitted.artifact.link_entry.empty(),
     c.tag + " has the uniform transport link wrapper");

  std::vector<GpuOslSurfaceSample> centers = make_centers(
      c.op == "texture3d" ? 1 : (c.op == "environment" ? 2 : 0), image);
  Dispatch center_run =
      dispatch(emitted.artifact, c.tag + "_centers", centers, {image});
  ok(center_run.ran, c.tag + " center dispatch: " + center_run.error);
  check_centers(c.op == "texture3d" ? 1 : (c.op == "environment" ? 2 : 0),
                image, c.wrap, c.srgb, c.float_result,
                center_run.values.data(), int(centers.size()),
                c.tag + " centers");

  std::vector<GpuOslSurfaceSample> filtered = make_samples(48, 0x51ed270bu);
  Dispatch filtered_run =
      dispatch(emitted.artifact, c.tag + "_filtered", filtered, {image});
  ok(filtered_run.ran, c.tag + " filtered dispatch: " + filtered_run.error);
  check_filtered(c.op == "texture3d" ? 1 : (c.op == "environment" ? 2 : 0),
                 image, c.wrap, c.srgb, filtered, filtered_run.values.data(),
                 c.tag);

  if (c.alpha) {
    // `alpha` must carry the sampled RGBA alpha into the float lvalue; compare
    // it with the CPU reference's alpha, not with the RGB result.
    for (size_t i = 0; i < center_run.values.size() && i < centers.size(); ++i) {
      float want[4] = {0, 0, 0, 0};
      cpu_lookup(c.op == "texture3d" ? 1 : (c.op == "environment" ? 2 : 0),
                 image, centers[i], c.wrap, c.srgb, want);
      ok(field_ok(center_run.values[i].f0.x, want[3], 2e-4),
         c.tag + " alpha output reaches the float lvalue at " +
             std::to_string(i));
    }
  }
  if (c.float_result) {
    bool finite = true;
    for (const OslSurfaceValues& v : center_run.values)
      finite = finite && std::isfinite(v.albedo.x);
    ok(finite, c.tag + " float-result texture is finite");
  }
}

void expect_error(const std::string& source, const std::string& tag,
                  const std::string& needle) {
  Emitted emitted = emit_oso(source, tag);
  ok(!emitted.error.empty(), tag + " is refused");
  ok(emitted.error.find(needle) != std::string::npos,
     tag + " error names '" + needle + "' (got: " + emitted.error + ")");
}

// A minimal surface source with one `texture` op whose tail is caller-supplied.
std::string error_source(const std::string& name, const std::string& tail,
                         const std::string& extra_symbols = "") {
  std::ostringstream out;
  out << slot_header(name);
  out << const_string("$file", "grid");
  out << const_string("$alpha", "alpha");
  out << extra_symbols;
  out << temp_symbol("float", "$f");
  out << "code ___main___\n";
  out << "\ttexture\talbedo\t" << tail << "\n";
  out << "\tend\n";
  return out.str();
}

void error_cases() {
  // Dynamic filename: a string temp, not a constant.
  {
    std::ostringstream extra;
    extra << temp_symbol("string", "$dyn");
    expect_error(error_source("tex_dynamic", "$dyn\tu\tv", extra.str()),
                 "dynamic filename", "compile-time string constant");
  }
  // Explicit derivatives in the `texture` form (four trailing floats).
  expect_error(error_source("tex_derivs", "$file\tu\tv\tu\tv"),
               "explicit derivatives", "derivatives");
  // Unsupported wrap modes are named, not folded to repeat.
  {
    std::ostringstream extra;
    extra << const_string("$wrap", "wrap") << const_string("$border", "border");
    expect_error(error_source("tex_border", "$file\tu\tv\t$wrap\t$border",
                              extra.str()),
                 "border wrap", "border");
  }
  // Per-axis wrap is rejected until the argument-buffer slice.
  {
    std::ostringstream extra;
    extra << const_string("$swrap", "swrap") << const_string("$repeat", "repeat");
    expect_error(error_source("tex_swrap", "$file\tu\tv\t$swrap\t$repeat",
                              extra.str()),
                 "per-axis wrap", "per-axis");
  }
  // Unknown options are named with the supported set.
  {
    std::ostringstream extra;
    extra << const_string("$blur", "blur") << const_float("$blurval", "0.1");
    expect_error(error_source("tex_blur", "$file\tu\tv\t$blur\t$blurval",
                              extra.str()),
                 "blur option", "wrap, colorspace, alpha");
  }
  // A non-constant image name is refused by name.
  {
    std::ostringstream out;
    out << slot_header("tex_info") << temp_symbol("int", "$res")
        << temp_symbol("string", "$name") << const_string("$width", "width");
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$res\t$name\t$width\n";
    out << "\tend\n";
    Emitted emitted = emit_oso(out.str(), "tex_info");
    ok(!emitted.error.empty(), "gettextureinfo is refused");
    ok(emitted.error.find("gettextureinfo") != std::string::npos,
       "gettextureinfo error names the construct (got: " + emitted.error +
           ")");
  }
  // A string input parameter is accepted only as a texture/environment
  // filename. Using it as an arithmetic operand is a named refusal, not an
  // undeclared MSL symbol.
  {
    std::ostringstream out;
    out << "OpenShadingLanguage 1.00\n"
        << "surface string_non_texture\n"
        << "oparam\tcolor\talbedo\t0 0 0\t\t\n"
        << "param\tstring\tfilename\t\"grid\"\t\t\n"
        << "global\tfloat\tu\t\t\n"
        << "global\tfloat\tv\t\t\n"
        << "code ___main___\n"
        << "\ttexture\talbedo\tfilename\tu\tv\t\n"
        << "\tmul\talbedo\talbedo\tfilename\t\n"
        << "\tend\n";
    Emitted emitted = emit_oso(out.str(), "string_non_texture");
    ok(!emitted.error.empty(), "non-filename string parameter is refused");
    ok(emitted.error.find("string parameter 'filename'") !=
               std::string::npos &&
           emitted.error.find("texture/environment filename") !=
               std::string::npos,
       "string refusal names the parameter and the supported role (got: " +
           emitted.error + ")");
  }
  // texture3d needs a point/vector coordinate.
  {
    std::ostringstream out;
    out << slot_header("tex3d_bad_coord") << const_string("$file", "volume");
    out << "code ___main___\n";
    out << "\ttexture3d\talbedo\t$file\tu\n";
    out << "\tend\n";
    expect_error(out.str(), "texture3d float coordinate", "point/vector");
  }
  // A non-surface role cannot use the Stage A texture runtime.
  {
    Emitted emitted = emit_oso(case_source(TexCase{"tex_sdf_role"}),
                               "tex_sdf_role");
    ok(emitted.error.empty(), "surface texture case emits");
    Program program;
    ParseError parse_error;
    const std::string path = "build/osl_texture/tex_sdf_role.oso";
    ok(parse_oso_file(path, &program, &parse_error),
       "reparse texture case: " + parse_error.format());
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error),
       "rebuild texture IR: " + ir_error.format());
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions options;
    options.role = "sdf";
    ok(!emit_msl(module, options, &artifact, &emit_error),
       "texture in an sdf role is refused");
    ok(emit_error.format().find("surface Stage A") != std::string::npos,
       "sdf texture error names the surface runtime (got: " +
           emit_error.format() + ")");
  }
  // More than eight unique bindings is a named error.
  {
    std::ostringstream out;
    out << slot_header("tex_many");
    for (int i = 0; i < 9; ++i) {
      out << const_string("$file" + std::to_string(i),
                          "img" + std::to_string(i));
    }
    out << "code ___main___\n";
    for (int i = 0; i < 9; ++i) {
      out << "\ttexture\talbedo\t$file" << i << "\tu\tv\n";
    }
    out << "\tend\n";
    expect_error(out.str(), "too many bindings", "texture bindings");
  }
}

void metadata_cases() {
  auto resolution_source = [](const std::string& name,
                              const std::string& array_type,
                              const std::string& data) {
    std::ostringstream out;
    out << slot_header(name);
    out << const_string("$file", "grid");
    out << const_string("$resname", "resolution");
    out << temp_symbol("int", "$ok");
    out << "temp\t" << array_type << "\t" << data
        << "\t%read{0,0} %write{0,0}\n";
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$resname\t" << data << "\n";
    out << "\tend\n";
    return out.str();
  };

  // `resolution` is an int[2] query folded to the plan-time extent.
  {
    Emitted emitted = emit_oso(resolution_source("meta_res2", "int[2]", "$res"),
                               "meta_res2");
    ok(emitted.error.empty(), "resolution int[2] emits: " + emitted.error);
    ok(emitted.artifact.textures.empty(),
       "metadata queries add no texture binding");
    ok(emitted.artifact.source.find("vok = 1;") != std::string::npos &&
           emitted.artifact.source.find("vres[0] = 4;") !=
               std::string::npos &&
           emitted.artifact.source.find("vres[1] = 4;") != std::string::npos,
       "resolution folds the width/height literals");
  }

  // `resolution` also supports int[3]; the depth of a 2D image is 1.
  {
    Emitted emitted =
        emit_oso(resolution_source("meta_res3", "int[3]", "$res3"),
                 "meta_res3");
    ok(emitted.error.empty(), "resolution int[3] emits: " + emitted.error);
    ok(emitted.artifact.source.find("vres3[0] = 4;") != std::string::npos &&
           emitted.artifact.source.find("vres3[1] = 4;") !=
               std::string::npos &&
           emitted.artifact.source.find("vres3[2] = 1;") != std::string::npos,
       "resolution int[3] includes the 2D depth of one");
  }

  // `channels` reports the authored channel count, not the RGBA expansion.
  {
    std::ostringstream out;
    out << slot_header("meta_channels");
    out << const_string("$file", "grid");
    out << const_string("$chname", "channels");
    out << temp_symbol("int", "$ok") << temp_symbol("int", "$n");
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$chname\t$n\n";
    out << "\tend\n";
    Emitted emitted = emit_oso(out.str(), "meta_channels");
    ok(emitted.error.empty(), "channels emits: " + emitted.error);
    ok(emitted.artifact.textures.empty(),
       "channels adds no texture binding");
    ok(emitted.artifact.source.find("vn = 3;") != std::string::npos &&
           emitted.artifact.source.find("vok = 1;") != std::string::npos,
       "channels folds the source channel count");
  }

  // `exists` always succeeds: a readable image stores 1, an unreadable one
  // stores 0 without turning the shader into a plan error.
  {
    auto exists_source = [](const std::string& tag, const std::string& file) {
      std::ostringstream out;
      out << slot_header(tag);
      out << const_string("$file", file);
      out << const_string("$name", "exists");
      out << temp_symbol("int", "$ok") << temp_symbol("int", "$x");
      out << "code ___main___\n";
      out << "\tgettextureinfo\t$ok\t$file\t$name\t$x\n";
      out << "\tend\n";
      return out.str();
    };
    Emitted present = emit_oso(exists_source("meta_exists_ok", "grid"),
                               "meta_exists_ok");
    ok(present.error.empty(),
       "exists emits for a readable image: " + present.error);
    ok(present.artifact.source.find("vok = 1;") != std::string::npos &&
           present.artifact.source.find("vx = 1;") != std::string::npos,
       "exists folds 1 for a readable image");
    Emitted absent = emit_oso(exists_source("meta_exists_no", "missing"),
                              "meta_exists_no");
    ok(absent.error.empty(),
       "exists emits for an unreadable image: " + absent.error);
    ok(absent.artifact.source.find("vok = 1;") != std::string::npos &&
           absent.artifact.source.find("vx = 0;") != std::string::npos,
       "exists folds 0 and still succeeds for an unreadable image");
  }

  // Scalar header counts fold to literals.
  {
    auto scalar_source = [](const std::string& tag, const std::string& query) {
      std::ostringstream out;
      out << slot_header(tag);
      out << const_string("$file", "grid");
      out << const_string("$name", query);
      out << temp_symbol("int", "$ok") << temp_symbol("int", "$x");
      out << "code ___main___\n";
      out << "\tgettextureinfo\t$ok\t$file\t$name\t$x\n";
      out << "\tend\n";
      return out.str();
    };
    Emitted subimages =
        emit_oso(scalar_source("meta_subimages", "subimages"),
                 "meta_subimages");
    ok(subimages.error.empty(), "subimages emits: " + subimages.error);
    ok(subimages.artifact.source.find("vx = 1;") != std::string::npos,
       "subimages folds the single loaded subimage");
    Emitted miplevels =
        emit_oso(scalar_source("meta_miplevels", "miplevels"),
                 "meta_miplevels");
    ok(miplevels.error.empty(), "miplevels emits: " + miplevels.error);
    ok(miplevels.artifact.source.find("vx = 1;") != std::string::npos,
       "miplevels folds the single loaded level");
  }

  // datawindow/displaywindow fold the loaded extent; the int[6] form reports
  // a zero z range for 2D images and the volume depth for 3D images.
  {
    auto window_source = [](const std::string& tag, const std::string& file,
                            const std::string& query, int len) {
      std::ostringstream out;
      out << slot_header(tag);
      out << const_string("$file", file);
      out << const_string("$name", query);
      out << temp_symbol("int", "$ok");
      out << "temp\tint[" << len << "]\t$w\t%read{0,0} %write{0,0}\n";
      out << "code ___main___\n";
      out << "\tgettextureinfo\t$ok\t$file\t$name\t$w\n";
      out << "\tend\n";
      return out.str();
    };
    Emitted win4 = emit_oso(
        window_source("meta_datawindow4", "grid", "datawindow", 4),
        "meta_datawindow4");
    ok(win4.error.empty(), "datawindow int[4] emits: " + win4.error);
    ok(win4.artifact.source.find("vw[0] = 0;") != std::string::npos &&
           win4.artifact.source.find("vw[1] = 0;") != std::string::npos &&
           win4.artifact.source.find("vw[2] = 3;") != std::string::npos &&
           win4.artifact.source.find("vw[3] = 3;") != std::string::npos,
       "datawindow int[4] folds (0,0,width-1,height-1)");
    Emitted win6 = emit_oso(
        window_source("meta_datawindow6", "grid", "datawindow", 6),
        "meta_datawindow6");
    ok(win6.error.empty(), "datawindow int[6] emits: " + win6.error);
    ok(win6.artifact.source.find("vw[2] = 0;") != std::string::npos &&
           win6.artifact.source.find("vw[4] = 3;") != std::string::npos &&
           win6.artifact.source.find("vw[5] = 0;") != std::string::npos,
       "datawindow int[6] zeroes the z range for a 2D image");
    Emitted volume = emit_oso(
        window_source("meta_displaywindow3d",
                      "build/osl_texture/volume.tvox", "displaywindow", 6),
        "meta_displaywindow3d");
    ok(volume.error.empty(),
       "displaywindow for a volume emits: " + volume.error);
    ok(volume.artifact.source.find("vw[3] = 1;") != std::string::npos &&
           volume.artifact.source.find("vw[4] = 1;") != std::string::npos &&
           volume.artifact.source.find("vw[5] = 1;") != std::string::npos,
       "displaywindow folds the volume extents");
  }

  // The coordinate form is accepted for non-UDIM images; s/t are ignored and
  // the same folded metadata is emitted.
  {
    std::ostringstream out;
    out << slot_header("meta_coords");
    out << const_string("$file", "grid");
    out << const_string("$resname", "resolution");
    out << temp_symbol("int", "$ok");
    out << "temp\tint[2]\t$res\t%read{0,0} %write{0,0}\n";
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\tu\tv\t$resname\t$res\n";
    out << "\tend\n";
    Emitted emitted = emit_oso(out.str(), "meta_coords");
    ok(emitted.error.empty(),
       "coordinate form emits for a non-UDIM image: " + emitted.error);
    ok(emitted.artifact.source.find("vres[0] = 4;") != std::string::npos,
       "coordinate form folds the same resolution");
  }

  // Without a plan-time resolver the emitter refuses rather than reading the
  // filesystem itself or leaving the destination uninitialised.
  {
    Emitted emitted =
        emit_oso(resolution_source("meta_nores", "int[2]", "$res"),
                 "meta_nores", false);
    ok(!emitted.error.empty(), "metadata without a resolver is refused");
    ok(emitted.error.find("resolver") != std::string::npos,
       "missing-resolver error names the resolver (got: " + emitted.error +
           ")");
  }

  // Unsupported datanames name the supported set.
  {
    std::ostringstream out;
    out << slot_header("meta_unknown");
    out << const_string("$file", "grid");
    out << const_string("$name", "averagecolor");
    out << temp_symbol("int", "$ok") << temp_symbol("int", "$x");
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$name\t$x\n";
    out << "\tend\n";
    expect_error(out.str(), "unknown dataname", "displaywindow");
  }

  // `resolution` needs an int[2]/int[3] destination.
  {
    std::ostringstream out;
    out << slot_header("meta_badres");
    out << const_string("$file", "grid");
    out << const_string("$resname", "resolution");
    out << temp_symbol("int", "$ok") << temp_symbol("int", "$x");
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$resname\t$x\n";
    out << "\tend\n";
    expect_error(out.str(), "scalar resolution", "int[2] or int[3]");
  }

  // `channels` needs a scalar int destination.
  {
    std::ostringstream out;
    out << slot_header("meta_badchan");
    out << const_string("$file", "grid");
    out << const_string("$chname", "channels");
    out << temp_symbol("int", "$ok");
    out << "temp\tint[2]\t$x\t%read{0,0} %write{0,0}\n";
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$chname\t$x\n";
    out << "\tend\n";
    expect_error(out.str(), "array channels", "scalar int");
  }

  // The new scalar queries and window queries check the destination type.
  {
    std::ostringstream out;
    out << slot_header("meta_exists_vec");
    out << const_string("$file", "grid");
    out << const_string("$name", "exists");
    out << temp_symbol("int", "$ok");
    out << "temp\tint[2]\t$x\t%read{0,0} %write{0,0}\n";
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$name\t$x\n";
    out << "\tend\n";
    expect_error(out.str(), "array exists", "scalar int");
  }
  {
    std::ostringstream out;
    out << slot_header("meta_window_vec");
    out << const_string("$file", "grid");
    out << const_string("$name", "datawindow");
    out << temp_symbol("int", "$ok");
    out << "temp\tint[2]\t$x\t%read{0,0} %write{0,0}\n";
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$name\t$x\n";
    out << "\tend\n";
    expect_error(out.str(), "short datawindow", "int[4] or int[6]");
  }

  // A dynamic dataname is refused, matching the constant-name rule.
  {
    std::ostringstream out;
    out << slot_header("meta_dyn");
    out << const_string("$file", "grid");
    out << temp_symbol("string", "$dyn") << temp_symbol("int", "$ok")
        << temp_symbol("int", "$x");
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$dyn\t$x\n";
    out << "\tend\n";
    expect_error(out.str(), "dynamic dataname",
                 "compile-time string constant");
  }

  // A resolver failure is a plan error naming the image.
  {
    std::ostringstream out;
    out << slot_header("meta_missing");
    out << const_string("$file", "missing");
    out << const_string("$resname", "resolution");
    out << temp_symbol("int", "$ok");
    out << "temp\tint[2]\t$res\t%read{0,0} %write{0,0}\n";
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$resname\t$res\n";
    out << "\tend\n";
    Emitted emitted = emit_oso(out.str(), "meta_missing");
    ok(!emitted.error.empty(), "an unreadable image is refused");
    ok(emitted.error.find("cannot read") != std::string::npos &&
           emitted.error.find("missing") != std::string::npos,
       "resolver failure names the image (got: " + emitted.error + ")");
  }

  // Wrong operand count is named, not guessed at.
  {
    std::ostringstream out;
    out << slot_header("meta_args");
    out << const_string("$file", "grid");
    out << const_string("$resname", "resolution");
    out << temp_symbol("int", "$ok");
    out << "temp\tint[2]\t$res\t%read{0,0} %write{0,0}\n";
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\tu\t$resname\t$res\n";
    out << "\tend\n";
    expect_error(out.str(), "five operands", "expected 4 operands");
  }

  // The destination must be writable.
  {
    std::ostringstream out;
    out << slot_header("meta_constout");
    out << const_string("$file", "grid");
    out << const_string("$resname", "resolution");
    out << temp_symbol("int", "$ok");
    out << "const\tint[2]\t$res\t%read{0,0} %write{0,0}\n";
    out << "code ___main___\n";
    out << "\tgettextureinfo\t$ok\t$file\t$resname\t$res\n";
    out << "\tend\n";
    expect_error(out.str(), "constant destination", "writable lvalue");
  }

  // gettextureinfo belongs to the surface Stage A runtime.
  {
    Emitted surface = emit_oso(resolution_source("meta_sdf", "int[2]", "$res"),
                               "meta_sdf");
    ok(surface.error.empty(), "metadata surface source emits");
    Program program;
    ParseError parse_error;
    ok(parse_oso_file("build/osl_texture/meta_sdf.oso", &program, &parse_error),
       "reparse metadata case: " + parse_error.format());
    ir::Module module;
    ir::IrError ir_error;
    ok(ir::build_ir(program, &module, &ir_error),
       "rebuild metadata IR: " + ir_error.format());
    MslArtifact artifact;
    MslError emit_error;
    MslEmitOptions options;
    options.role = "sdf";
    options.texture_info = test_texture_info;
    ok(!emit_msl(module, options, &artifact, &emit_error),
       "gettextureinfo in an sdf role is refused");
    ok(emit_error.format().find("surface Stage A") != std::string::npos,
       "sdf metadata error names the surface runtime (got: " +
           emit_error.format() + ")");
  }
}

void dedupe_case() {
  std::ostringstream out;
  out << slot_header("tex_dedupe");
  out << const_string("$file", "grid");
  out << const_string("$wrap", "wrap");
  out << const_string("$clamp", "clamp");
  out << temp_symbol("color", "$a") << temp_symbol("color", "$b")
      << temp_symbol("color", "$c");
  out << "code ___main___\n";
  // Two identical lookups share one entry parameter; a different wrap mode
  // must add a second.
  out << "\ttexture\t$a\t$file\tu\tv\n";
  out << "\ttexture\t$b\t$file\tu\tv\n";
  out << "\ttexture\t$c\t$file\tu\tv\t$wrap\t$clamp\n";
  out << "\tadd\t$b\t$a\t$b\n";
  out << "\tadd\talbedo\t$b\t$c\n";
  out << "\tend\n";
  Emitted emitted = emit_oso(out.str(), "tex_dedupe");
  ok(emitted.error.empty(), "dedupe case emits: " + emitted.error);
  ok(emitted.artifact.textures.size() == 2,
     "identical image bindings share one entry parameter (got " +
         std::to_string(emitted.artifact.textures.size()) + ")");
  ok(emitted.artifact.textures[0].wrap == 0 &&
         emitted.artifact.textures[1].wrap == 1,
     "dedupe keeps distinct wrap modes separate");
}

void fixture_case() {
  const std::string text = read_text("tests/osl/fixtures/texture_stage_a.oso");
  ok(!text.empty(), "fixture texture_stage_a.oso is readable");
  Emitted emitted = emit_oso(text, "fixture");
  ok(emitted.error.empty(), "fixture emits: " + emitted.error);
  ok(emitted.artifact.textures.size() == 3, "fixture has three bindings");
  ok(emitted.artifact.textures[0].name == "grid.exr" &&
         emitted.artifact.textures[0].kind == 0 &&
         emitted.artifact.textures[0].wrap == 1 &&
         emitted.artifact.textures[0].srgb == 1,
     "fixture 2D binding keeps file/kind/wrap/sRGB");
  ok(emitted.artifact.textures[1].name == "volume.exr" &&
         emitted.artifact.textures[1].kind == 1,
     "fixture 3D binding keeps file/kind");
  ok(emitted.artifact.textures[2].name == "env.hdr" &&
         emitted.artifact.textures[2].kind == 2,
     "fixture environment binding keeps file/kind");
  ok(!emitted.artifact.link_entry.empty(),
     "fixture has the uniform transport link wrapper");

  std::string json_error;
  json::ValuePtr manifest = json::parse(emitted.artifact.manifest_json, &json_error);
  ok(manifest && manifest->s("output_tail") == "At3",
     "fixture wave tail is At3 (got " +
         std::string(manifest ? manifest->s("output_tail") : "null") + ")");

  CpuImage tex2d = make_2d(4, 4);
  CpuImage tex3d = make_3d(2, 2, 2);
  CpuImage env = make_2d(8, 4);

  std::vector<GpuOslSurfaceSample> samples = make_samples(48, 0x2b7e1516u);
  Dispatch run = dispatch(emitted.artifact, "fixture", samples,
                          {tex2d, tex3d, env});
  ok(run.ran, "fixture dispatches: " + run.error);

  double sum = 0.0;
  double worst = 0.0;
  for (size_t i = 0; i < samples.size(); ++i) {
    float a[4] = {0, 0, 0, 0};
    float b[4] = {0, 0, 0, 0};
    float c[4] = {0, 0, 0, 0};
    cpu_lookup(0, tex2d, samples[i], 1, true, a);
    cpu_lookup(1, tex3d, samples[i], 0, false, b);
    cpu_lookup(2, env, samples[i], 1, false, c);
    const double want = double(a[0] + b[0] + c[0]);
    const double d = std::fabs(run.values[i].albedo.x - want);
    sum += d;
    worst = std::max(worst, d);
  }
  const double mean = sum / double(samples.size());
  ok(mean < 0.002 && worst < 0.15,
     "fixture composite within doc 34 bound (mean " +
         fmt_float(float(mean)) + ", max " + fmt_float(float(worst)) + ")");

  // Alpha is written through the 2D lookup's `alpha` option and squared into
  // f0 by the fixture.
  for (size_t i = 0; i < samples.size(); ++i) {
    float a[4] = {0, 0, 0, 0};
    cpu_lookup(0, tex2d, samples[i], 1, true, a);
    if (!field_ok(run.values[i].f0.x, double(a[3]) * double(a[3]), 1e-3))
      std::printf("alpha[%zu] u=%g v=%g got=%g want=%g alpha=%g\n", i,
                  double(samples[i].u), double(samples[i].v),
                  run.values[i].f0.x, double(a[3]) * double(a[3]),
                  double(a[3]));
    ok(field_ok(run.values[i].f0.x, double(a[3]) * double(a[3]), 1e-3),
       "fixture alpha/f0 sample " + std::to_string(i));
  }
}

// Build one OslShader scene from a generated `.oso` path.
std::shared_ptr<const PlanOslProgram> plan_shader(const std::string& source,
                                                  std::string* error) {
  Scene scene;
  auto& shader = scene.add(1, "OslShader", "textured");
  shader.channel("role").type = Channel::kString;
  shader.channel("role").s = "surface";
  shader.channel("source").type = Channel::kString;
  shader.channel("source").s = source;
  scene.rebuild_index();
  std::shared_ptr<const PlanOslProgram> program;
  build_osl_program(scene, *scene.get(1), "", &program, error);
  return program;
}

// Plan texture transport: 2D images and 3D `.tvox` volumes resolve at plan
// time, the kind and depth are retained, and a mismatched lookup is refused
// by name instead of reinterpreting the pixels.
void plan_texture_case() {
  std::shared_ptr<const PlanOslProgram> program;
  std::string error;
  program =
      plan_shader("tests/osl/fixtures/texture_surface_a.oso", &error);
  ok(program != nullptr,
     "plan resolves a 2D textured OslShader: " + error);
  ok(program && program->textures.size() == 1,
     "plan keeps one resolved texture binding");
  ok(program->textures[0].kind == 0 && program->textures[0].wrap == 0 &&
         program->textures[0].srgb == 0,
     "plan keeps kind/wrap/colorspace");
  ok(program->textures[0].image.width == 4 &&
         program->textures[0].image.height == 4 &&
         program->textures[0].image.depth == 1 &&
         program->textures[0].image.rgba.size() == 4u * 4u * 4u,
     "plan loads the 2D image pixels");
  ok(!program->link_entry.empty(),
     "textured program exports the transport link wrapper");

  // 3D volume: a generated surface shader samples the documented `.tvox`.
  const CpuImage volume = make_3d(2, 2, 2);
  ok(write_tvox("build/osl_texture/volume.tvox", volume),
     "write the plan-time .tvox volume");

  std::ostringstream sample;
  sample << slot_header("plan_tex3d")
         << const_string("$file", "build/osl_texture/volume.tvox")
         << "code ___main___\n"
         << "\ttexture3d\talbedo\t$file\tP\n"
         << "\tend\n";
  const Emitted sample_emitted =
      emit_oso(sample.str(), "plan_tex3d", false);
  ok(sample_emitted.error.empty(),
     "3D volume plan case emits: " + sample_emitted.error);
  error.clear();
  program = plan_shader("build/osl_texture/plan_tex3d.oso", &error);
  ok(program != nullptr, "plan resolves a texture3d volume: " + error);
  ok(program && program->textures.size() == 1 &&
         program->textures[0].kind == 1,
     "plan keeps the 3D texture kind");
  ok(program->textures[0].path == "build/osl_texture/volume.tvox",
     "plan keeps the resolved volume path");
  ok(program->textures[0].image.width == 2 &&
         program->textures[0].image.height == 2 &&
         program->textures[0].image.depth == 2 &&
         program->textures[0].image.rgba.size() == 2u * 2u * 2u * 4u,
     "plan loads the volume extent and pixels");
  ok(program->textures[0].image.rgba == volume.rgba,
     "plan volume texels match the authored table");

  // A volume queried through gettextureinfo folds the z extent too.
  std::ostringstream info;
  info << slot_header("plan_tex3d_info")
       << const_string("$file", "build/osl_texture/volume.tvox")
       << const_string("$resname", "resolution")
       << "temp\tint\t$ok\t%read{0,0} %write{0,0}\n"
       << "temp\tint[3]\t$res\t%read{0,0} %write{0,0}\n"
       << "const\tint\t$c0\t0\t%read{0,0} %write{2147483647,-1}\n"
       << "temp\tint\t$rw\t%read{0,0} %write{0,0}\n"
       << "code ___main___\n"
       << "\tgettextureinfo\t$ok\t$file\t$resname\t$res\n"
       << "\taref\t$rw\t$res\t$c0\n"
       << "\tcolor\talbedo\t$rw\t$rw\t$rw\n"
       << "\tend\n";
  const Emitted info_emitted = emit_oso(info.str(), "plan_tex3d_info");
  ok(info_emitted.error.empty(),
     "3D metadata plan case emits: " + info_emitted.error);
  error.clear();
  program = plan_shader("build/osl_texture/plan_tex3d_info.oso", &error);
  ok(program != nullptr, "plan resolves 3D metadata: " + error);
  ok(program && program->textures.empty(),
     "metadata-only 3D query adds no texture binding");
  ok(program && program->msl_source.find("vres[0] = 2;") != std::string::npos &&
         program->msl_source.find("vres[1] = 2;") != std::string::npos &&
         program->msl_source.find("vres[2] = 2;") != std::string::npos,
     "plan folds the volume's x/y/z resolution");

  // A 2D image in a texture3d slot is a named refusal.
  std::ostringstream flat;
  flat << slot_header("plan_tex3d_2d")
       << const_string("$file", "tests/osl/fixtures/texture_grid.ppm")
       << "code ___main___\n"
       << "\ttexture3d\talbedo\t$file\tP\n"
       << "\tend\n";
  const Emitted flat_emitted = emit_oso(flat.str(), "plan_tex3d_2d", false);
  ok(flat_emitted.error.empty(),
     "2D-as-3D plan case emits: " + flat_emitted.error);
  error.clear();
  program = plan_shader("build/osl_texture/plan_tex3d_2d.oso", &error);
  ok(program == nullptr, "plan rejects a 2D image in a texture3d slot");
  ok(error.find("texture3d") != std::string::npos &&
         error.find("volume") != std::string::npos,
     "2D-as-3D refusal names texture3d and the volume requirement (got: " +
         error + ")");

  // A volume in a 2D texture slot is likewise refused.
  std::ostringstream volume2d;
  volume2d << slot_header("plan_tex3d_in_2d")
           << const_string("$file", "build/osl_texture/volume.tvox")
           << "code ___main___\n"
           << "\ttexture\talbedo\t$file\tu\tv\n"
           << "\tend\n";
  const Emitted volume2d_emitted =
      emit_oso(volume2d.str(), "plan_tex3d_in_2d", false);
  ok(volume2d_emitted.error.empty(),
     "volume-as-2D plan case emits: " + volume2d_emitted.error);
  error.clear();
  program = plan_shader("build/osl_texture/plan_tex3d_in_2d.oso", &error);
  ok(program == nullptr, "plan rejects a volume in a 2D texture slot");
  ok(error.find("volume") != std::string::npos &&
         error.find("2D") != std::string::npos,
     "volume-as-2D refusal names the volume and 2D lookup (got: " + error +
         ")");
}

// String filename parameters are plan-time constants. The emitter records a
// parameter-bound binding (no constant-block lane), and the plan resolves the
// authored `param.filename` or the `.oso` default before loading pixels.
void string_param_case() {
  const std::string text =
      read_text("tests/osl/fixtures/string_param_texture.oso");
  ok(!text.empty(), "fixture string_param_texture.oso is readable");
  Emitted emitted = emit_oso(text, "string_param");
  ok(emitted.error.empty(), "string filename parameter emits: " +
                                emitted.error);
  ok(emitted.artifact.textures.size() == 1,
     "string filename parameter creates one binding");
  ok(emitted.artifact.textures[0].param == "filename" &&
         emitted.artifact.textures[0].name == "filename",
     "binding records the string parameter instead of a literal filename");
  ok(emitted.artifact.params.empty() &&
         emitted.artifact.param_block_bytes == 4,
     "string parameter adds no constant-block lane");
  ok(emitted.artifact.source.find("params.filename") == std::string::npos,
     "generated MSL does not bind the string parameter");

  const std::string authored = "build/osl_texture/string_param_2x2.ppm";
  std::error_code mkdir_error;
  std::filesystem::create_directories("build/osl_texture", mkdir_error);
  {
    std::ofstream ppm(authored, std::ios::binary);
    ok(static_cast<bool>(ppm), "create " + authored);
    ppm << "P6\n2 2\n255\n";
    const unsigned char pixels[12] = {
        255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    ppm.write(reinterpret_cast<const char*>(pixels), sizeof(pixels));
  }

  auto make_scene = [&](const std::string& filename) {
    auto scene = std::make_unique<Scene>();
    auto& shader = scene->add(1, "OslShader", "string_param");
    shader.channel("role").type = Channel::kString;
    shader.channel("role").s = "surface";
    shader.channel("source").type = Channel::kString;
    shader.channel("source").s =
        "tests/osl/fixtures/string_param_texture.oso";
    if (!filename.empty()) {
      shader.channel("param.filename").type = Channel::kString;
      shader.channel("param.filename").s = filename;
    }
    scene->rebuild_index();
    return scene;
  };

  auto authored_scene = make_scene(authored);
  std::shared_ptr<const PlanOslProgram> program;
  std::string error;
  ok(build_osl_program(*authored_scene, *authored_scene->get(1), "",
                       &program, &error),
     "plan resolves an authored string filename: " + error);
  ok(program && program->textures.size() == 1 &&
         program->textures[0].param == "filename",
     "plan keeps the parameter binding");
  ok(program && program->textures[0].path == authored,
     "authored param.filename overrides the .oso default (got '" +
         (program ? program->textures[0].path : std::string()) + "')");
  ok(program && program->textures[0].image.width == 2 &&
         program->textures[0].image.height == 2,
     "plan loads the authored image pixels");
  ok(program && program->params.size() == 1 &&
         program->params[0].type == "string" &&
         program->params[0].offset == 0 && program->params[0].bytes == 0,
     "string parameter reflects without a block offset");

  auto default_scene = make_scene("");
  std::shared_ptr<const PlanOslProgram> default_program;
  std::string default_error;
  ok(build_osl_program(*default_scene, *default_scene->get(1), "",
                       &default_program, &default_error),
     "plan resolves the .oso string default: " + default_error);
  ok(default_program &&
         default_program->textures[0].path ==
             "tests/osl/fixtures/texture_grid.ppm",
     "unauthored filename falls back to the .oso default");

  auto empty_scene = make_scene("");
  empty_scene->get(1)->channel("param.filename").type = Channel::kString;
  empty_scene->get(1)->channel("param.filename").s = "";
  empty_scene->rebuild_index();
  std::shared_ptr<const PlanOslProgram> empty_program;
  std::string empty_error;
  ok(!build_osl_program(*empty_scene, *empty_scene->get(1), "",
                        &empty_program, &empty_error),
     "empty resolved filename is a named plan error");
  ok(empty_error.find("parameter 'filename'") != std::string::npos &&
         empty_error.find("empty") != std::string::npos,
     "empty string refusal names the parameter (got: " + empty_error + ")");
}

}  // namespace

int main() {
  fixture_case();
  dedupe_case();

  CpuImage tex2d = make_2d(4, 4);
  CpuImage tex3d = make_3d(2, 2, 2);
  CpuImage env = make_2d(8, 4);

  run_case(TexCase{"t2d_repeat", "texture", "grid", 0, false}, tex2d);
  run_case(TexCase{"t2d_clamp", "texture", "grid", 1, false}, tex2d);
  run_case(TexCase{"t2d_mirror", "texture", "grid", 2, false}, tex2d);
  run_case(TexCase{"t2d_black", "texture", "grid", 3, false}, tex2d);
  run_case(TexCase{"t2d_srgb", "texture", "grid", 0, true}, tex2d);
  run_case(TexCase{"t2d_float", "texture", "grid", 0, false, false, true},
           tex2d);
  run_case(TexCase{"t2d_alpha", "texture", "grid", 0, false, true}, tex2d);
  run_case(TexCase{"t3d", "texture3d", "volume", 0, false}, tex3d);
  run_case(TexCase{"t3d_mirror", "texture3d", "volume", 2, false}, tex3d);
  run_case(TexCase{"t3d_black", "texture3d", "volume", 3, false}, tex3d);
  run_case(TexCase{"tenv", "environment", "env", 0, false}, env);

  error_cases();
  metadata_cases();
  plan_texture_case();
  string_param_case();

  std::printf("osl_texture_smoke: %d checks passed\n", checks);
  return 0;
}
