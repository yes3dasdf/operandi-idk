// tetopath — MaterialX -> ShaderProgram compiler and CPU oracle.
// The GPU path is source generation (`shader_msl_emitter.cpp`), not a VM.
// Contract: docs/design/50-materialx-native-rework.md
#include "tetopath/shader_program.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Element.h>
#include <MaterialXCore/Interface.h>
#include <MaterialXCore/Node.h>
#include <MaterialXCore/Value.h>
#include <MaterialXFormat/File.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>

#include "tetopath/material.h"

namespace tetopath {

namespace {

namespace mx = MaterialX;

constexpr int kMaxStack = 64;
constexpr int kMaxDepth = 64;

std::string lower(std::string text) {
  for (char& c : text)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

std::string trim(const std::string& text) {
  const size_t first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return "";
  const size_t last = text.find_last_not_of(" \t\r\n");
  return text.substr(first, last - first + 1);
}

std::vector<double> parse_numbers(const std::string& text) {
  std::vector<double> values;
  std::string token;
  for (size_t i = 0; i <= text.size(); ++i) {
    const char c = i < text.size() ? text[i] : ',';
    if (c == ',' || c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      const std::string part = trim(token);
      if (!part.empty()) {
        char* end = nullptr;
        const double v = std::strtod(part.c_str(), &end);
        if (end && *end == '\0') values.push_back(v);
      }
      token.clear();
    } else {
      token.push_back(c);
    }
  }
  return values;
}

bool parse_bool(const std::string& text, bool def) {
  const std::string v = lower(trim(text));
  if (v == "true" || v == "1") return true;
  if (v == "false" || v == "0") return false;
  return def;
}

void value_from_string(const std::string& text, float out[4]) {
  out[0] = out[1] = out[2] = out[3] = 0.0f;
  const std::vector<double> values = parse_numbers(text);
  if (values.empty()) return;
  out[0] = static_cast<float>(values[0]);
  out[1] = static_cast<float>(values.size() > 1 ? values[1] : values[0]);
  out[2] = static_cast<float>(values.size() > 2 ? values[2] : values[0]);
  out[3] = static_cast<float>(values.size() > 3 ? values[3] : 1.0);
}

bool connected(const mx::InputPtr& input) {
  if (!input) return false;
  return input->hasNodeName() || input->hasNodeGraphString() ||
         input->hasOutputString() || input->getConnectedNode();
}

mx::NodePtr connected_node(const mx::InputPtr& input, int depth = 0) {
  if (!input || depth > 16) return nullptr;
  if (mx::OutputPtr output = input->getConnectedOutput()) {
    if (mx::NodePtr node = output->getConnectedNode()) return node;
    if (output->hasInterfaceName()) {
      if (mx::ElementPtr parent = output->getParent()) {
        if (mx::NodeGraphPtr graph = parent->asA<mx::NodeGraph>()) {
          if (mx::InputPtr graph_input =
                  graph->getInput(output->getInterfaceName())) {
            if (mx::NodePtr node = connected_node(graph_input, depth + 1))
              return node;
          }
        }
      }
    }
  }
  return input->getConnectedNode();
}

std::string connected_output_name(const mx::InputPtr& input) {
  if (!input) return "";
  if (mx::OutputPtr output = input->getConnectedOutput()) {
    return output->getName();
  }
  return "";
}

std::string input_string(const mx::NodePtr& node, const std::string& name,
                         const std::string& def) {
  if (!node) return def;
  mx::InputPtr input = node->getInput(name);
  if (!input || connected(input)) return def;
  const std::string value = trim(input->getValueString());
  return value.empty() ? def : value;
}

double input_number(const mx::NodePtr& node, const std::string& name,
                    double def) {
  const std::string text = input_string(node, name, "");
  if (text.empty()) return def;
  const std::vector<double> values = parse_numbers(text);
  return values.empty() ? def : values.front();
}

bool input_bool(const mx::NodePtr& node, const std::string& name, bool def) {
  const std::string text = input_string(node, name, "");
  return text.empty() ? def : parse_bool(text, def);
}

std::string normalize_category(const std::string& category) {
  const std::string c = lower(category);
  if (c == "usdpreviewsurface") return "usd_preview_surface";
  return c;
}

int family_from_category(const std::string& category) {
  const std::string c = normalize_category(category);
  if (c == "standard_surface") return kShaderFamilyStandardSurface;
  if (c == "open_pbr_surface") return kShaderFamilyOpenPbr;
  if (c == "gltf_pbr") return kShaderFamilyGltf;
  if (c == "disney_principled") return kShaderFamilyDisney;
  if (c == "usd_preview_surface") return kShaderFamilyUsdPreview;
  return kShaderFamilyUnknown;
}

std::string resolve_asset_path(const std::string& path,
                               const std::string& source_path) {
  if (path.empty()) return path;
  std::filesystem::path p(path);
  if (p.is_absolute()) return p.lexically_normal().string();
  std::error_code ec;
  const std::filesystem::path dir =
      std::filesystem::path(source_path).parent_path();
  const std::filesystem::path candidate = (dir / p).lexically_normal();
  if (std::filesystem::exists(candidate, ec)) return candidate.string();
  return path;
}

class Compiler {
 public:
  Compiler(mx::DocumentPtr document, std::string source_path,
           ShaderProgram* program)
      : document_(std::move(document)),
        source_path_(std::move(source_path)),
        program_(program) {}

  bool compile_surface(const mx::NodePtr& shader, std::string* err) {
    if (!shader) {
      if (err) *err = "MaterialX material has no surface shader";
      return false;
    }
    program_->shader_name = shader->getName();
    program_->family = family_from_category(shader->getCategory());
    if (program_->family == kShaderFamilyUnknown) {
      diagnostic("unsupported surface shader '" + shader->getCategory() +
                 "'; neutral standard_surface defaults are used");
      program_->family = kShaderFamilyStandardSurface;
    }
    switch (program_->family) {
      case kShaderFamilyOpenPbr:
        compile_open_pbr(shader);
        break;
      case kShaderFamilyGltf:
        compile_gltf(shader);
        break;
      case kShaderFamilyDisney:
        compile_disney(shader);
        break;
      case kShaderFamilyUsdPreview:
        compile_usd(shader);
        break;
      default:
        compile_standard_surface(shader);
        break;
    }
    return true;
  }

 private:
  void diagnostic(const std::string& text) {
    if (std::find(program_->diagnostics.begin(), program_->diagnostics.end(),
                  text) == program_->diagnostics.end()) {
      program_->diagnostics.push_back(text);
    }
  }

  int emit(int op) {
    ShaderOpCode code;
    code.op = op;
    program_->ops.push_back(code);
    return int(program_->ops.size()) - 1;
  }

  void emit_const(float r, float g, float b, float a) {
    ShaderOpCode code;
    code.op = kShaderOpConst;
    code.p0[0] = r;
    code.p0[1] = g;
    code.p0[2] = b;
    code.p0[3] = a;
    program_->ops.push_back(code);
  }

  void emit_const(const std::string& text) {
    float v[4];
    value_from_string(text, v);
    emit_const(v[0], v[1], v[2], v[3]);
  }

  void emit_const_default(const float def[4]) {
    emit_const(def[0], def[1], def[2], def[3]);
  }

  void emit_texcoord(int index) {
    ShaderOpCode code;
    code.op = kShaderOpTexCoord;
    code.p0[0] = float(index);
    program_->ops.push_back(code);
  }

  void emit_unary(int op) { emit(op); }

  void emit_binary(int op, const char* a, const char* b,
                   const float def_a[4], const float def_b[4]) {
    compile_input(node_, a, def_a);
    compile_input(node_, b, def_b);
    emit(op);
  }

  void emit_binary_node(const mx::NodePtr& node, int op, const char* a,
                        const char* b, const float def_a[4],
                        const float def_b[4]) {
    compile_input(node, a, def_a);
    compile_input(node, b, def_b);
    emit(op);
  }

  // Appends the expression for one input. Missing inputs use `def`.
  void compile_input(const mx::NodePtr& node, const std::string& name,
                     const float def[4]) {
    if (!node) {
      emit_const_default(def);
      return;
    }
    mx::InputPtr input = node->getInput(name);
    if (!input) {
      emit_const_default(def);
      return;
    }
    if (connected(input)) {
      compile_connected(input);
      return;
    }
    emit_const(trim(input->getValueString()));
  }

  void compile_input(const mx::NodePtr& node, const std::string& name,
                     double def) {
    const float d[4] = {float(def), float(def), float(def), float(def)};
    compile_input(node, name, d);
  }

  void compile_input(const mx::NodePtr& node, const std::string& name,
                     const Vec3& def) {
    const float d[4] = {float(def.x), float(def.y), float(def.z), 1.0f};
    compile_input(node, name, d);
  }

  void compile_connected(const mx::InputPtr& input) {
    const std::string output_name = connected_output_name(input);
    mx::NodePtr node = connected_node(input);
    if (!node) {
      diagnostic("a connected input could not resolve its source node; a "
                 "neutral constant is used");
      emit_const(0, 0, 0, 0);
      return;
    }
    compile_node(node, output_name, 0);
  }

  void compile_node(const mx::NodePtr& node, const std::string& output_name,
                    int depth) {
    if (!node || depth > kMaxDepth) {
      diagnostic("MaterialX graph is too deep or has a cycle; a neutral "
                 "constant is used");
      emit_const(0, 0, 0, 0);
      return;
    }
    const std::string category = normalize_category(node->getCategory());

    if (category == "constant" || category == "float" ||
        category == "integer" || category == "boolean" ||
        category == "color3" || category == "color4" ||
        category == "vector2" || category == "vector3" ||
        category == "vector4") {
      compile_input(node, "value", 0.0);
      return;
    }
    if (category == "image" || category == "tiledimage") {
      compile_image(node, category == "tiledimage", depth);
      return;
    }
    if (category == "texcoord") {
      const int index = int(input_number(node, "index", 0.0));
      if (index != 0) {
        diagnostic("texcoord index " + std::to_string(index) +
                   " is not supported; UV0 is used");
      }
      emit_texcoord(0);
      return;
    }
    if (category == "position") {
      emit(kShaderOpPosition);
      return;
    }
    if (category == "normal") {
      emit(kShaderOpNormal);
      return;
    }
    if (category == "tangent") {
      emit(kShaderOpTangent);
      return;
    }
    if (category == "bitangent") {
      emit(kShaderOpBitangent);
      return;
    }
    if (category == "geomcolor") {
      emit(kShaderOpGeomColor);
      return;
    }
    if (category == "time") {
      emit(kShaderOpTime);
      return;
    }
    if (category == "frame") {
      emit(kShaderOpFrame);
      return;
    }

    static const std::map<std::string, int> binary = {
        {"add", kShaderOpAdd},       {"subtract", kShaderOpSubtract},
        {"multiply", kShaderOpMultiply}, {"divide", kShaderOpDivide},
        {"modulo", kShaderOpModulo}, {"power", kShaderOpPower},
        {"min", kShaderOpMin},       {"max", kShaderOpMax},
        {"dotproduct", kShaderOpDot}, {"dot", kShaderOpDot},
        {"crossproduct", kShaderOpCross}, {"cross", kShaderOpCross},
        {"distance", kShaderOpDistance}, {"reflect", kShaderOpReflect},
        {"refract", kShaderOpRefract},
    };
    auto binary_it = binary.find(category);
    if (binary_it != binary.end()) {
      const char* a = category == "reflect" || category == "refract" ? "in" : "in1";
      const char* b = category == "reflect" || category == "refract"
                          ? "normal"
                          : (category == "distance" ? "in2" : "in2");
      const float zero[4] = {0, 0, 0, 0};
      const float one[4] = {1, 1, 1, 1};
      compile_input(node, a, zero);
      compile_input(node, b, category == "refract" ? one : zero);
      if (category == "refract") {
        // MaterialX refract has an IOR input after the normal.
        compile_input(node, "ior", 1.5);
      }
      emit(binary_it->second);
      return;
    }

    static const std::map<std::string, int> unary = {
        {"abs", kShaderOpAbs},     {"floor", kShaderOpFloor},
        {"ceil", kShaderOpCeil},   {"round", kShaderOpRound},
        {"sign", kShaderOpSign},   {"sqrt", kShaderOpSqrt},
        {"exp", kShaderOpExp},     {"ln", kShaderOpLn},
        {"sin", kShaderOpSin},     {"cos", kShaderOpCos},
        {"tan", kShaderOpTan},     {"asin", kShaderOpAsin},
        {"acos", kShaderOpAcos},   {"atan", kShaderOpAtan},
        {"fract", kShaderOpFract}, {"normalize", kShaderOpNormalize},
        {"length", kShaderOpLength}, {"luminance", kShaderOpLuminance},
        {"invert", kShaderOpInvert},
    };
    auto unary_it = unary.find(category);
    if (unary_it != unary.end()) {
      const float zero[4] = {0, 0, 0, 0};
      compile_input(node, category == "invert" ? "in" : "in", zero);
      if (category == "invert") {
        compile_input(node, "amount", 1.0);
      }
      emit(unary_it->second);
      return;
    }

    if (category == "mix") {
      const float zero[4] = {0, 0, 0, 0};
      compile_input(node, "bg", zero);
      compile_input(node, "fg", zero);
      compile_input(node, "mix", 0.5);
      emit(kShaderOpMix);
      return;
    }
    if (category == "clamp") {
      const float zero[4] = {0, 0, 0, 0};
      const float one[4] = {1, 1, 1, 1};
      compile_input(node, "in", zero);
      compile_input(node, "low", zero);
      compile_input(node, "high", one);
      emit(kShaderOpClamp);
      return;
    }
    if (category == "remap") {
      compile_input(node, "in", 0.0);
      compile_input(node, "inlow", 0.0);
      compile_input(node, "inhigh", 1.0);
      compile_input(node, "outlow", 0.0);
      compile_input(node, "outhigh", 1.0);
      emit(kShaderOpRemap);
      return;
    }
    if (category == "smoothstep") {
      compile_input(node, "in", 0.0);
      compile_input(node, "low", 0.0);
      compile_input(node, "high", 1.0);
      emit(kShaderOpSmoothstep);
      return;
    }
    if (category == "combine2" || category == "combine3" ||
        category == "combine4") {
      const int count = category == "combine2" ? 2
                        : category == "combine3" ? 3
                                                 : 4;
      const char* names[4] = {"in1", "in2", "in3", "in4"};
      if (count == 3) {
        names[0] = "r";
        names[1] = "g";
        names[2] = "b";
      } else if (count == 4) {
        names[0] = "r";
        names[1] = "g";
        names[2] = "b";
        names[3] = "a";
      }
      for (int i = 0; i < count; ++i) compile_input(node, names[i], 0.0);
      emit(count == 2 ? kShaderOpCombine2
                      : count == 3 ? kShaderOpCombine3 : kShaderOpCombine4);
      return;
    }
    if (category == "extract") {
      compile_input(node, "in", 0.0);
      const int index = int(input_number(node, "index", 0.0));
      ShaderOpCode code;
      code.op = kShaderOpExtract;
      code.p0[0] = float(index);
      program_->ops.push_back(code);
      return;
    }
    if (category == "separate2" || category == "separate3" ||
        category == "separate4") {
      compile_input(node, "in", 0.0);
      int index = 0;
      if (!output_name.empty()) {
        const char last = output_name.back();
        if (last == 'y' || last == 'g') index = 1;
        if (last == 'z' || last == 'b') index = 2;
        if (last == 'w' || last == 'a') index = 3;
      }
      ShaderOpCode code;
      code.op = kShaderOpExtract;
      code.p0[0] = float(index);
      program_->ops.push_back(code);
      return;
    }
    if (category == "swizzle") {
      compile_input(node, "in", 0.0);
      const std::string channels = input_string(node, "channels", "x");
      int index = 0;
      if (!channels.empty()) {
        const char c = channels.front();
        if (c == 'y' || c == 'g') index = 1;
        if (c == 'z' || c == 'b') index = 2;
        if (c == 'w' || c == 'a') index = 3;
      }
      ShaderOpCode code;
      code.op = kShaderOpExtract;
      code.p0[0] = float(index);
      program_->ops.push_back(code);
      return;
    }
    if (category == "rotate2d") {
      compile_input(node, "in", 0.0);
      compile_input(node, "amount", 0.0);
      emit(kShaderOpRotate2d);
      return;
    }
    if (category == "place2d") {
      compile_place2d(node);
      return;
    }
    if (category == "normalmap") {
      const float zero[4] = {0, 0, 0, 0};
      compile_input(node, "in", zero);
      compile_input(node, "scale", 1.0);
      emit(kShaderOpNormalMap);
      return;
    }
    if (category == "bump" || category == "heighttonormal") {
      const float zero[4] = {0, 0, 0, 0};
      compile_input(node, category == "bump" ? "height" : "in", zero);
      compile_input(node, "scale", 1.0);
      emit(category == "bump" ? kShaderOpBump : kShaderOpHeightToNormal);
      return;
    }
    if (category == "noise2d" || category == "noise3d" ||
        category == "fractal2d" || category == "fractal3d" ||
        category == "cellnoise2d" || category == "cellnoise3d") {
      compile_noise(node, category);
      return;
    }

    diagnostic("unsupported MaterialX node '" + node->getCategory() +
               "'; a neutral constant is used");
    emit_const(0, 0, 0, 0);
  }

  void compile_image(const mx::NodePtr& node, bool tiled, int depth) {
    std::string file = input_string(node, "file", "");
    const std::string prefix = input_string(node, "fileprefix", "");
    if (!prefix.empty() && !file.empty()) {
      file = prefix + "/" + file;
    }
    ShaderImageRef ref;
    ref.path = file;
    ref.resolved = resolve_asset_path(file, source_path_);
    const std::string uaddress = lower(input_string(node, "uaddressmode", "periodic"));
    const std::string vaddress = lower(input_string(node, "vaddressmode", "periodic"));
    ref.wrap = (uaddress == "clamp" || vaddress == "clamp") ? 1 : 0;
    const std::string colorspace =
        lower(input_string(node, "color_space",
                           input_string(node, "colorspace", "srgb_texture")));
    ref.color_space = (colorspace == "srgb" || colorspace == "srgb_texture")
                          ? 1
                          : 0;
    program_->images.push_back(ref);
    const int image_index = int(program_->images.size()) - 1;

    // UV: an authored texcoord chain, or UV0.
    mx::InputPtr texcoord = node->getInput("texcoord");
    if (texcoord && connected(texcoord)) {
      compile_connected(texcoord);
    } else {
      emit_texcoord(0);
    }
    if (tiled) {
      // MaterialX tiledimage: uv * uvtiling - uvoffset.
      const std::string tiling = input_string(node, "uvtiling", "1, 1");
      const std::string offset = input_string(node, "uvoffset", "0, 0");
      const std::vector<double> t = parse_numbers(tiling);
      const std::vector<double> o = parse_numbers(offset);
      emit_const(float(t.size() > 0 ? t[0] : 1.0),
                 float(t.size() > 1 ? t[1] : 1.0), 0, 1);
      emit(kShaderOpMultiply);
      emit_const(float(o.size() > 0 ? o[0] : 0.0),
                 float(o.size() > 1 ? o[1] : 0.0), 0, 1);
      emit(kShaderOpSubtract);
    }

    ShaderOpCode code;
    code.op = kShaderOpImage;
    code.image = image_index;
    code.flags = (ref.wrap ? kShaderImageClamp : 0) |
                 (ref.color_space ? kShaderImageSRGB : 0);
    program_->ops.push_back(code);
  }

  void compile_place2d(const mx::NodePtr& node) {
    compile_input(node, "texcoord", 0.0);
    compile_input(node, "pivot", 0.0);
    compile_input(node, "scale", 1.0);
    compile_input(node, "rotate", 0.0);
    compile_input(node, "offset", 0.0);
    const int order = int(input_number(node, "operationorder", 0.0));
    ShaderOpCode code;
    code.op = kShaderOpPlace2d;
    code.p0[0] = float(order);
    program_->ops.push_back(code);
  }

  void compile_noise(const mx::NodePtr& node, const std::string& category) {
    const bool three_d = category.find("3d") != std::string::npos;
    const float zero[4] = {0, 0, 0, 0};
    compile_input(node, three_d ? "p" : "amplitude", zero);
    if (!three_d) {
      // noise2d uses amplitude/pivot; the RPN evaluator reads the position
      // from the stack. Keep the amplitude as a scale parameter.
    }
    const int octaves = int(input_number(node, "octaves", 3.0));
    const double lacunarity = input_number(node, "lacunarity", 2.0);
    const double gain = input_number(node, "gain", 0.5);
    ShaderOpCode code;
    code.op = category.find("fractal") != std::string::npos
                  ? (three_d ? kShaderOpFractal3d : kShaderOpFractal2d)
                  : category.find("cellnoise") != std::string::npos
                        ? (three_d ? kShaderOpCellNoise3d : kShaderOpCellNoise2d)
                        : (three_d ? kShaderOpNoise3d : kShaderOpNoise2d);
    code.p0[0] = float(octaves);
    code.p0[1] = float(lacunarity);
    code.p0[2] = float(gain);
    code.p1[0] = float(input_number(node, "freq", 1.0));
    program_->ops.push_back(code);
  }

  ShaderChannel channel_for(const mx::NodePtr& shader, const std::string& name,
                            const float def[4]) {
    ShaderChannel channel;
    channel.first = int(program_->ops.size());
    compile_input(shader, name, def);
    channel.count = int(program_->ops.size()) - channel.first;
    return channel;
  }

  ShaderChannel channel_for(const mx::NodePtr& shader, const std::string& name,
                            double def) {
    const float d[4] = {float(def), float(def), float(def), float(def)};
    return channel_for(shader, name, d);
  }

  ShaderChannel channel_for(const mx::NodePtr& shader, const std::string& name,
                            const Vec3& def) {
    const float d[4] = {float(def.x), float(def.y), float(def.z), 1.0f};
    return channel_for(shader, name, d);
  }

  void compile_standard_surface(const mx::NodePtr& shader) {
    const Vec3 base{0.8, 0.8, 0.8};
    program_->base_color = channel_for(shader, "base_color", base);
    program_->base_weight = channel_for(shader, "base", 1.0);
    program_->metalness = channel_for(shader, "metalness", 0.0);
    program_->specular_roughness =
        channel_for(shader, "specular_roughness", 0.2);
    program_->specular_ior = channel_for(shader, "specular_IOR", 1.5);
    program_->specular_weight = channel_for(shader, "specular", 1.0);
    program_->specular_color = channel_for(shader, "specular_color", Vec3{1, 1, 1});
    program_->transmission_weight = channel_for(shader, "transmission", 0.0);
    program_->transmission_color =
        channel_for(shader, "transmission_color", Vec3{1, 1, 1});
    program_->transmission_depth =
        channel_for(shader, "transmission_depth", 0.0);
    program_->emission_weight = channel_for(shader, "emission", 0.0);
    program_->emission_color =
        channel_for(shader, "emission_color", Vec3{0, 0, 0});
    program_->normal = channel_for(shader, "normal", Vec3{0, 0, 0});
    program_->coat_weight = channel_for(shader, "coat", 0.0);
    program_->coat_roughness = channel_for(shader, "coat_roughness", 0.1);
    program_->coat_ior = channel_for(shader, "coat_IOR", 1.5);
    program_->sheen_weight = channel_for(shader, "sheen", 0.0);
    program_->sheen_color = channel_for(shader, "sheen_color", Vec3{1, 1, 1});
    program_->sheen_roughness =
        channel_for(shader, "sheen_roughness", 0.5);
    program_->opacity = channel_for(shader, "opacity", 1.0);
  }

  void compile_open_pbr(const mx::NodePtr& shader) {
    program_->base_color = channel_for(shader, "base_color", Vec3{0.8, 0.8, 0.8});
    program_->base_weight = channel_for(shader, "base_weight", 1.0);
    program_->metalness = channel_for(shader, "base_metalness", 0.0);
    program_->specular_roughness =
        channel_for(shader, "specular_roughness", 0.3);
    program_->specular_ior = channel_for(shader, "specular_ior", 1.5);
    program_->specular_weight = channel_for(shader, "specular_weight", 1.0);
    program_->specular_color =
        channel_for(shader, "specular_color", Vec3{1, 1, 1});
    program_->transmission_weight =
        channel_for(shader, "transmission_weight", 0.0);
    program_->transmission_color =
        channel_for(shader, "transmission_color", Vec3{1, 1, 1});
    program_->transmission_depth =
        channel_for(shader, "transmission_depth", 0.0);
    program_->emission_weight =
        channel_for(shader, "emission_luminance", 0.0);
    program_->emission_color =
        channel_for(shader, "emission_color", Vec3{1, 1, 1});
    program_->normal = channel_for(shader, "geometry_normal", Vec3{0, 0, 0});
    program_->coat_weight = channel_for(shader, "coat_weight", 0.0);
    program_->coat_roughness =
        channel_for(shader, "coat_roughness", 0.0);
    program_->coat_ior = channel_for(shader, "coat_ior", 1.5);
    program_->sheen_weight = channel_for(shader, "fuzz_weight", 0.0);
    program_->sheen_color = channel_for(shader, "fuzz_color", Vec3{1, 1, 1});
    program_->sheen_roughness =
        channel_for(shader, "fuzz_roughness", 0.5);
    program_->opacity = channel_for(shader, "geometry_opacity", 1.0);
  }

  void compile_gltf(const mx::NodePtr& shader) {
    program_->base_color = channel_for(shader, "base_color", Vec3{1, 1, 1});
    program_->base_weight = channel_for(shader, "base_weight", 1.0);
    program_->metalness = channel_for(shader, "metallic", 1.0);
    program_->specular_roughness = channel_for(shader, "roughness", 1.0);
    program_->specular_ior = channel_for(shader, "ior", 1.5);
    program_->specular_weight = channel_for(shader, "specular", 1.0);
    program_->specular_color =
        channel_for(shader, "specular_color", Vec3{1, 1, 1});
    program_->transmission_weight = channel_for(shader, "transmission", 0.0);
    program_->transmission_color =
        channel_for(shader, "attenuation_color", Vec3{1, 1, 1});
    program_->transmission_depth =
        channel_for(shader, "attenuation_distance", 0.0);
    program_->emission_weight =
        channel_for(shader, "emissive_strength", 1.0);
    program_->emission_color =
        channel_for(shader, "emissive", Vec3{0, 0, 0});
    program_->normal = channel_for(shader, "normal", Vec3{0, 0, 0});
    program_->coat_weight = channel_for(shader, "clearcoat", 0.0);
    program_->coat_roughness =
        channel_for(shader, "clearcoat_roughness", 0.0);
    program_->sheen_weight = channel_for(shader, "sheen", 0.0);
    program_->sheen_color = channel_for(shader, "sheen_color", Vec3{0, 0, 0});
    program_->sheen_roughness =
        channel_for(shader, "sheen_roughness", 0.5);
    program_->opacity = channel_for(shader, "opacity", 1.0);
  }

  void compile_disney(const mx::NodePtr& shader) {
    program_->base_color = channel_for(shader, "baseColor", Vec3{1, 1, 1});
    program_->metalness = channel_for(shader, "metallic", 0.0);
    program_->specular_roughness = channel_for(shader, "roughness", 0.5);
    program_->specular_ior = channel_for(shader, "ior", 1.5);
    program_->specular_weight = channel_for(shader, "specular", 0.5);
    program_->specular_color =
        channel_for(shader, "specularTint", Vec3{1, 1, 1});
    program_->transmission_weight = channel_for(shader, "specTrans", 0.0);
    program_->emission_color =
        channel_for(shader, "emissiveColor", Vec3{0, 0, 0});
    program_->normal = channel_for(shader, "normal", Vec3{0, 0, 0});
    program_->coat_weight = channel_for(shader, "clearcoat", 0.0);
    program_->coat_roughness = channel_for(shader, "coatRoughness", 0.0);
    program_->sheen_weight = channel_for(shader, "sheen", 0.0);
    program_->sheen_color = channel_for(shader, "sheenTint", Vec3{1, 1, 1});
    program_->opacity = channel_for(shader, "opacity", 1.0);
  }

  void compile_usd(const mx::NodePtr& shader) {
    program_->base_color =
        channel_for(shader, "diffuseColor", Vec3{0.18, 0.18, 0.18});
    program_->metalness = channel_for(shader, "metallic", 0.0);
    program_->specular_roughness = channel_for(shader, "roughness", 0.5);
    program_->specular_ior = channel_for(shader, "ior", 1.5);
    program_->specular_weight = channel_for(shader, "useSpecularWorkflow", 0.0);
    program_->specular_color =
        channel_for(shader, "specularColor", Vec3{1, 1, 1});
    program_->emission_color =
        channel_for(shader, "emissiveColor", Vec3{0, 0, 0});
    program_->normal = channel_for(shader, "normal", Vec3{0, 0, 0});
    program_->coat_weight = channel_for(shader, "clearcoat", 0.0);
    program_->coat_roughness =
        channel_for(shader, "clearcoatRoughness", 0.0);
    program_->opacity = channel_for(shader, "opacity", 1.0);
  }

  mx::DocumentPtr document_;
  std::string source_path_;
  ShaderProgram* program_;
  mx::NodePtr node_;
};

// ── evaluator ──────────────────────────────────────────────────────────────

float srgb_to_linear(float s) {
  if (s <= 0.04045f) return s / 12.92f;
  return std::pow((s + 0.055f) / 1.055f, 2.4f);
}

int wrap_index(int i, int n, bool clamp) {
  if (n <= 1) return 0;
  if (clamp) return std::max(0, std::min(n - 1, i));
  i %= n;
  return i < 0 ? i + n : i;
}

Vec3 sample_image(const PlanImage& image, float u, float v, bool clamp) {
  if (image.width <= 0 || image.height <= 0 ||
      image.rgba.size() < size_t(image.width) * size_t(image.height) * 4) {
    return {1, 0, 1};
  }
  const float x = u * float(image.width) - 0.5f;
  const float y = v * float(image.height) - 0.5f;
  const int x0 = int(std::floor(x));
  const int y0 = int(std::floor(y));
  const float fx = x - float(x0);
  const float fy = y - float(y0);
  auto texel = [&](int ix, int iy) -> Vec3 {
    const int px = wrap_index(ix, image.width, clamp);
    const int py = wrap_index(iy, image.height, clamp);
    const size_t i = (size_t(py) * size_t(image.width) + size_t(px)) * 4;
    return {double(image.rgba[i]), double(image.rgba[i + 1]),
            double(image.rgba[i + 2])};
  };
  const Vec3 c00 = texel(x0, y0);
  const Vec3 c10 = texel(x0 + 1, y0);
  const Vec3 c01 = texel(x0, y0 + 1);
  const Vec3 c11 = texel(x0 + 1, y0 + 1);
  const Vec3 top = c00 + (c10 - c00) * fx;
  const Vec3 bottom = c01 + (c11 - c01) * fx;
  return top + (bottom - top) * fy;
}

struct StackValue {
  float v[4] = {0, 0, 0, 0};
};

inline float mixf(float a, float b, float t) { return a + (b - a) * t; }

float hash_noise(float x, float y, float z, int seed) {
  uint32_t h = uint32_t(seed) * 747796405u + 2891336453u;
  h = (h ^ uint32_t(int(std::floor(x)))) * 1664525u + 1013904223u;
  h = (h ^ uint32_t(int(std::floor(y)))) * 1664525u + 1013904223u;
  h = (h ^ uint32_t(int(std::floor(z)))) * 1664525u + 1013904223u;
  return float((h >> 8) & 0xFFFFFFu) / 16777215.0f;
}

float value_noise(float x, float y, float z, int seed) {
  const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
  const float tx = x - fx, ty = y - fy, tz = z - fz;
  const float sx = tx * tx * (3 - 2 * tx);
  const float sy = ty * ty * (3 - 2 * ty);
  const float sz = tz * tz * (3 - 2 * tz);
  auto at = [&](int dx, int dy, int dz) {
    return hash_noise(fx + dx, fy + dy, fz + dz, seed);
  };
  const float c00 = mixf(at(0, 0, 0), at(1, 0, 0), sx);
  const float c10 = mixf(at(0, 1, 0), at(1, 1, 0), sx);
  const float c01 = mixf(at(0, 0, 1), at(1, 0, 1), sx);
  const float c11 = mixf(at(0, 1, 1), at(1, 1, 1), sx);
  return mixf(mixf(c00, c10, sy), mixf(c01, c11, sy), sz);
}

}  // namespace

bool eval_shader_channel(const ShaderProgram& program,
                         const ShaderChannel& channel,
                         const ShaderEvalContext& ctx, float out[4]) {
  if (!channel.present()) return false;
  StackValue stack[kMaxStack];
  int sp = 0;
  auto push = [&](float x, float y, float z, float w) {
    if (sp >= kMaxStack) return;
    stack[sp].v[0] = x;
    stack[sp].v[1] = y;
    stack[sp].v[2] = z;
    stack[sp].v[3] = w;
    ++sp;
  };
  auto pop = [&]() -> StackValue {
    if (sp <= 0) return StackValue{};
    return stack[--sp];
  };
  auto top = [&](int back) -> StackValue {
    const int i = sp - 1 - back;
    if (i < 0 || i >= kMaxStack) return StackValue{};
    return stack[i];
  };

  const int end = channel.first + channel.count;
  for (int i = channel.first; i < end; ++i) {
    const ShaderOpCode& op = program.ops[size_t(i)];
    switch (op.op) {
      case kShaderOpConst:
        push(op.p0[0], op.p0[1], op.p0[2], op.p0[3]);
        break;
      case kShaderOpTexCoord:
        push(float(ctx.uv.x), float(ctx.uv.y), 0, 1);
        break;
      case kShaderOpPosition:
        push(float(ctx.object_p.x), float(ctx.object_p.y), float(ctx.object_p.z), 1);
        break;
      case kShaderOpNormal:
        push(float(ctx.normal.x), float(ctx.normal.y), float(ctx.normal.z), 0);
        break;
      case kShaderOpTangent:
        push(float(ctx.tangent.x), float(ctx.tangent.y), float(ctx.tangent.z), 0);
        break;
      case kShaderOpBitangent:
        push(float(ctx.bitangent.x), float(ctx.bitangent.y),
             float(ctx.bitangent.z), 0);
        break;
      case kShaderOpGeomColor:
        push(float(ctx.geom_color.x), float(ctx.geom_color.y),
             float(ctx.geom_color.z), 1);
        break;
      case kShaderOpTime:
        push(float(ctx.time), 0, 0, 1);
        break;
      case kShaderOpFrame:
        push(float(ctx.frame), 0, 0, 1);
        break;
      case kShaderOpImage: {
        const StackValue uv = pop();
        float r = 0, g = 0, b = 0;
        int slot = op.image;
        if (ctx.image_slots && slot >= 0 &&
            slot < int(ctx.image_slots->size())) {
          slot = (*ctx.image_slots)[size_t(slot)];
        }
        if (ctx.images && slot >= 0 && slot < int(ctx.images->size())) {
          const Vec3 c = sample_image((*ctx.images)[size_t(slot)], uv.v[0],
                                      uv.v[1],
                                      (op.flags & kShaderImageClamp) != 0);
          if (op.flags & kShaderImageSRGB) {
            r = srgb_to_linear(float(c.x));
            g = srgb_to_linear(float(c.y));
            b = srgb_to_linear(float(c.z));
          } else {
            r = float(c.x);
            g = float(c.y);
            b = float(c.z);
          }
        }
        push(r, g, b, 1);
        break;
      }
      case kShaderOpAdd: {
        const StackValue b = pop(), a = pop();
        push(a.v[0] + b.v[0], a.v[1] + b.v[1], a.v[2] + b.v[2], a.v[3] + b.v[3]);
        break;
      }
      case kShaderOpSubtract: {
        const StackValue b = pop(), a = pop();
        push(a.v[0] - b.v[0], a.v[1] - b.v[1], a.v[2] - b.v[2], a.v[3] - b.v[3]);
        break;
      }
      case kShaderOpMultiply: {
        const StackValue b = pop(), a = pop();
        push(a.v[0] * b.v[0], a.v[1] * b.v[1], a.v[2] * b.v[2], a.v[3] * b.v[3]);
        break;
      }
      case kShaderOpDivide: {
        const StackValue b = pop(), a = pop();
        push(b.v[0] != 0 ? a.v[0] / b.v[0] : 0,
             b.v[1] != 0 ? a.v[1] / b.v[1] : 0,
             b.v[2] != 0 ? a.v[2] / b.v[2] : 0,
             b.v[3] != 0 ? a.v[3] / b.v[3] : 0);
        break;
      }
      case kShaderOpModulo: {
        const StackValue b = pop(), a = pop();
        push(b.v[0] != 0 ? std::fmod(a.v[0], b.v[0]) : 0,
             b.v[1] != 0 ? std::fmod(a.v[1], b.v[1]) : 0,
             b.v[2] != 0 ? std::fmod(a.v[2], b.v[2]) : 0,
             b.v[3] != 0 ? std::fmod(a.v[3], b.v[3]) : 0);
        break;
      }
      case kShaderOpPower: {
        const StackValue b = pop(), a = pop();
        push(std::pow(a.v[0], b.v[0]), std::pow(a.v[1], b.v[1]),
             std::pow(a.v[2], b.v[2]), std::pow(a.v[3], b.v[3]));
        break;
      }
      case kShaderOpMin: {
        const StackValue b = pop(), a = pop();
        push(std::min(a.v[0], b.v[0]), std::min(a.v[1], b.v[1]),
             std::min(a.v[2], b.v[2]), std::min(a.v[3], b.v[3]));
        break;
      }
      case kShaderOpMax: {
        const StackValue b = pop(), a = pop();
        push(std::max(a.v[0], b.v[0]), std::max(a.v[1], b.v[1]),
             std::max(a.v[2], b.v[2]), std::max(a.v[3], b.v[3]));
        break;
      }
      case kShaderOpMix: {
        const StackValue t = pop(), b = pop(), a = pop();
        push(mixf(a.v[0], b.v[0], t.v[0]), mixf(a.v[1], b.v[1], t.v[1]),
             mixf(a.v[2], b.v[2], t.v[2]), mixf(a.v[3], b.v[3], t.v[3]));
        break;
      }
      case kShaderOpClamp: {
        const StackValue hi = pop(), lo = pop(), a = pop();
        push(std::max(lo.v[0], std::min(hi.v[0], a.v[0])),
             std::max(lo.v[1], std::min(hi.v[1], a.v[1])),
             std::max(lo.v[2], std::min(hi.v[2], a.v[2])),
             std::max(lo.v[3], std::min(hi.v[3], a.v[3])));
        break;
      }
      case kShaderOpRemap: {
        const StackValue hi2 = pop(), lo2 = pop(), hi1 = pop(), lo1 = pop(), a = pop();
        auto remap = [](float v, float a0, float a1, float b0, float b1) {
          const float t = a1 != a0 ? (v - a0) / (a1 - a0) : 0.0f;
          return b0 + (b1 - b0) * t;
        };
        push(remap(a.v[0], lo1.v[0], hi1.v[0], lo2.v[0], hi2.v[0]),
             remap(a.v[1], lo1.v[1], hi1.v[1], lo2.v[1], hi2.v[1]),
             remap(a.v[2], lo1.v[2], hi1.v[2], lo2.v[2], hi2.v[2]),
             remap(a.v[3], lo1.v[3], hi1.v[3], lo2.v[3], hi2.v[3]));
        break;
      }
      case kShaderOpSmoothstep: {
        const StackValue hi = pop(), lo = pop(), a = pop();
        auto smooth = [](float v, float l, float h) {
          const float t = h != l ? std::max(0.0f, std::min(1.0f, (v - l) / (h - l))) : 0.0f;
          return t * t * (3 - 2 * t);
        };
        push(smooth(a.v[0], lo.v[0], hi.v[0]), smooth(a.v[1], lo.v[1], hi.v[1]),
             smooth(a.v[2], lo.v[2], hi.v[2]), smooth(a.v[3], lo.v[3], hi.v[3]));
        break;
      }
      case kShaderOpInvert: {
        const StackValue amount = pop(), a = pop();
        push(a.v[0] * (1 - amount.v[0]) + (1 - a.v[0]) * amount.v[0],
             a.v[1] * (1 - amount.v[1]) + (1 - a.v[1]) * amount.v[1],
             a.v[2] * (1 - amount.v[2]) + (1 - a.v[2]) * amount.v[2],
             a.v[3] * (1 - amount.v[3]) + (1 - a.v[3]) * amount.v[3]);
        break;
      }
      case kShaderOpAbs: {
        const StackValue a = pop();
        push(std::fabs(a.v[0]), std::fabs(a.v[1]), std::fabs(a.v[2]), std::fabs(a.v[3]));
        break;
      }
      case kShaderOpFloor: {
        const StackValue a = pop();
        push(std::floor(a.v[0]), std::floor(a.v[1]), std::floor(a.v[2]), std::floor(a.v[3]));
        break;
      }
      case kShaderOpCeil: {
        const StackValue a = pop();
        push(std::ceil(a.v[0]), std::ceil(a.v[1]), std::ceil(a.v[2]), std::ceil(a.v[3]));
        break;
      }
      case kShaderOpRound: {
        const StackValue a = pop();
        push(std::round(a.v[0]), std::round(a.v[1]), std::round(a.v[2]), std::round(a.v[3]));
        break;
      }
      case kShaderOpSign: {
        const StackValue a = pop();
        auto sign = [](float v) { return v < 0 ? -1.0f : (v > 0 ? 1.0f : 0.0f); };
        push(sign(a.v[0]), sign(a.v[1]), sign(a.v[2]), sign(a.v[3]));
        break;
      }
      case kShaderOpSqrt: {
        const StackValue a = pop();
        push(std::sqrt(std::max(0.0f, a.v[0])), std::sqrt(std::max(0.0f, a.v[1])),
             std::sqrt(std::max(0.0f, a.v[2])), std::sqrt(std::max(0.0f, a.v[3])));
        break;
      }
      case kShaderOpExp: {
        const StackValue a = pop();
        push(std::exp(a.v[0]), std::exp(a.v[1]), std::exp(a.v[2]), std::exp(a.v[3]));
        break;
      }
      case kShaderOpLn: {
        const StackValue a = pop();
        push(a.v[0] > 0 ? std::log(a.v[0]) : 0, a.v[1] > 0 ? std::log(a.v[1]) : 0,
             a.v[2] > 0 ? std::log(a.v[2]) : 0, a.v[3] > 0 ? std::log(a.v[3]) : 0);
        break;
      }
      case kShaderOpSin: {
        const StackValue a = pop();
        push(std::sin(a.v[0]), std::sin(a.v[1]), std::sin(a.v[2]), std::sin(a.v[3]));
        break;
      }
      case kShaderOpCos: {
        const StackValue a = pop();
        push(std::cos(a.v[0]), std::cos(a.v[1]), std::cos(a.v[2]), std::cos(a.v[3]));
        break;
      }
      case kShaderOpTan: {
        const StackValue a = pop();
        push(std::tan(a.v[0]), std::tan(a.v[1]), std::tan(a.v[2]), std::tan(a.v[3]));
        break;
      }
      case kShaderOpAsin: {
        const StackValue a = pop();
        auto f = [](float v) { return std::asin(std::max(-1.0f, std::min(1.0f, v))); };
        push(f(a.v[0]), f(a.v[1]), f(a.v[2]), f(a.v[3]));
        break;
      }
      case kShaderOpAcos: {
        const StackValue a = pop();
        auto f = [](float v) { return std::acos(std::max(-1.0f, std::min(1.0f, v))); };
        push(f(a.v[0]), f(a.v[1]), f(a.v[2]), f(a.v[3]));
        break;
      }
      case kShaderOpAtan: {
        const StackValue a = pop();
        push(std::atan(a.v[0]), std::atan(a.v[1]), std::atan(a.v[2]), std::atan(a.v[3]));
        break;
      }
      case kShaderOpFract: {
        const StackValue a = pop();
        auto f = [](float v) { return v - std::floor(v); };
        push(f(a.v[0]), f(a.v[1]), f(a.v[2]), f(a.v[3]));
        break;
      }
      case kShaderOpDot: {
        const StackValue b = pop(), a = pop();
        const float d = a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2];
        push(d, d, d, 1);
        break;
      }
      case kShaderOpCross: {
        const StackValue b = pop(), a = pop();
        push(a.v[1] * b.v[2] - a.v[2] * b.v[1],
             a.v[2] * b.v[0] - a.v[0] * b.v[2],
             a.v[0] * b.v[1] - a.v[1] * b.v[0], 1);
        break;
      }
      case kShaderOpNormalize: {
        const StackValue a = pop();
        const float l = std::sqrt(a.v[0] * a.v[0] + a.v[1] * a.v[1] + a.v[2] * a.v[2]);
        if (l > 0) push(a.v[0] / l, a.v[1] / l, a.v[2] / l, a.v[3]);
        else push(0, 0, 0, a.v[3]);
        break;
      }
      case kShaderOpLength: {
        const StackValue a = pop();
        const float l = std::sqrt(a.v[0] * a.v[0] + a.v[1] * a.v[1] + a.v[2] * a.v[2]);
        push(l, l, l, 1);
        break;
      }
      case kShaderOpDistance: {
        const StackValue b = pop(), a = pop();
        const float dx = a.v[0] - b.v[0], dy = a.v[1] - b.v[1], dz = a.v[2] - b.v[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        push(d, d, d, 1);
        break;
      }
      case kShaderOpReflect: {
        const StackValue n = pop(), i = pop();
        const float d = i.v[0] * n.v[0] + i.v[1] * n.v[1] + i.v[2] * n.v[2];
        push(i.v[0] - 2 * d * n.v[0], i.v[1] - 2 * d * n.v[1],
             i.v[2] - 2 * d * n.v[2], 1);
        break;
      }
      case kShaderOpRefract: {
        const StackValue ior = pop(), n = pop(), i = pop();
        const float eta = ior.v[0] != 0 ? 1.0f / ior.v[0] : 1.0f;
        const float d = i.v[0] * n.v[0] + i.v[1] * n.v[1] + i.v[2] * n.v[2];
        const float k = 1.0f - eta * eta * (1.0f - d * d);
        if (k < 0) push(0, 0, 0, 0);
        else push(eta * i.v[0] - (eta * d + std::sqrt(k)) * n.v[0],
                  eta * i.v[1] - (eta * d + std::sqrt(k)) * n.v[1],
                  eta * i.v[2] - (eta * d + std::sqrt(k)) * n.v[2], 1);
        break;
      }
      case kShaderOpCombine2: {
        const StackValue b = pop(), a = pop();
        push(a.v[0], b.v[0], 0, 1);
        break;
      }
      case kShaderOpCombine3: {
        const StackValue c = pop(), b = pop(), a = pop();
        push(a.v[0], b.v[0], c.v[0], 1);
        break;
      }
      case kShaderOpCombine4: {
        const StackValue d = pop(), c = pop(), b = pop(), a = pop();
        push(a.v[0], b.v[0], c.v[0], d.v[0]);
        break;
      }
      case kShaderOpExtract: {
        const StackValue a = pop();
        const int index = int(op.p0[0]);
        push(a.v[std::max(0, std::min(3, index))], 0, 0, 1);
        break;
      }
      case kShaderOpLuminance: {
        const StackValue a = pop();
        const float l = 0.2126f * a.v[0] + 0.7152f * a.v[1] + 0.0722f * a.v[2];
        push(l, l, l, 1);
        break;
      }
      case kShaderOpRotate2d: {
        const StackValue amount = pop(), a = pop();
        const float r = amount.v[0] * float(M_PI / 180.0);
        const float c = std::cos(r), s = std::sin(r);
        push(c * a.v[0] + s * a.v[1], -s * a.v[0] + c * a.v[1], 0, 1);
        break;
      }
      case kShaderOpPlace2d: {
        const StackValue offset = pop(), rotate = pop(), scale = pop(),
                          pivot = pop(), uv = pop();
        const float r = rotate.v[0] * float(M_PI / 180.0);
        const float c = std::cos(r), s = std::sin(r);
        float x = uv.v[0] - pivot.v[0];
        float y = uv.v[1] - pivot.v[1];
        if (int(op.p0[0]) == 0) {
          x /= (scale.v[0] != 0 ? scale.v[0] : 1.0f);
          y /= (scale.v[1] != 0 ? scale.v[1] : 1.0f);
          const float rx = c * x + s * y;
          const float ry = -s * x + c * y;
          x = rx - offset.v[0];
          y = ry - offset.v[1];
        } else {
          x -= offset.v[0];
          y -= offset.v[1];
          const float rx = c * x + s * y;
          const float ry = -s * x + c * y;
          x = rx / (scale.v[0] != 0 ? scale.v[0] : 1.0f);
          y = ry / (scale.v[1] != 0 ? scale.v[1] : 1.0f);
        }
        push(x + pivot.v[0], y + pivot.v[1], 0, 1);
        break;
      }
      case kShaderOpNormalMap: {
        const StackValue scale = pop(), a = pop();
        push((2 * a.v[0] - 1) * scale.v[0], (2 * a.v[1] - 1) * scale.v[0],
             2 * a.v[2] - 1, 1);
        break;
      }
      case kShaderOpBump:
      case kShaderOpHeightToNormal: {
        const StackValue scale = pop(), a = pop();
        // A single height sample cannot produce a tangent-space normal without
        // derivatives. The host applies the same height as a bump map; here the
        // height is returned in x so the normal path can use it.
        push(a.v[0] * scale.v[0], 0, 0, 1);
        break;
      }
      case kShaderOpNoise2d:
      case kShaderOpNoise3d:
      case kShaderOpFractal2d:
      case kShaderOpFractal3d:
      case kShaderOpCellNoise2d:
      case kShaderOpCellNoise3d: {
        const StackValue a = pop();
        const bool three_d = op.op == kShaderOpNoise3d ||
                             op.op == kShaderOpFractal3d ||
                             op.op == kShaderOpCellNoise3d;
        float x = three_d ? a.v[0] : float(ctx.uv.x);
        float y = three_d ? a.v[1] : float(ctx.uv.y);
        float z = three_d ? a.v[2] : 0.0f;
        const int octaves = std::max(1, std::min(8, int(op.p0[0])));
        const float lacunarity = op.p0[1] > 0 ? op.p0[1] : 2.0f;
        const float gain = op.p0[2] > 0 ? op.p0[2] : 0.5f;
        float sum = 0, norm = 0, amp = 1;
        for (int o = 0; o < octaves; ++o) {
          sum += value_noise(x, y, z, o * 1013) * amp;
          norm += amp;
          amp *= gain;
          x *= lacunarity;
          y *= lacunarity;
          z *= lacunarity;
        }
        const float n = norm > 0 ? sum / norm : 0;
        push(n, n, n, 1);
        break;
      }
      default:
        push(0, 0, 0, 0);
        break;
    }
  }
  if (sp <= 0) return false;
  const StackValue result = top(0);
  out[0] = result.v[0];
  out[1] = result.v[1];
  out[2] = result.v[2];
  out[3] = result.v[3];
  return true;
}

void eval_shader_surface(const ShaderProgram& program,
                         const ShaderEvalContext& ctx, ShaderSurfaceValues* out) {
  if (!out) return;
  float v[4];
  auto scalar = [&](const ShaderChannel& c, double def) {
    return eval_shader_channel(program, c, ctx, v) ? double(v[0]) : def;
  };
  auto color = [&](const ShaderChannel& c, const Vec3& def) {
    if (!eval_shader_channel(program, c, ctx, v)) return def;
    return Vec3{v[0], v[1], v[2]};
  };

  const Vec3 base = color(program.base_color, out->base_color);
  const double weight = scalar(program.base_weight, out->base_weight);
  out->base_color = {base.x * weight, base.y * weight, base.z * weight};
  out->base_weight = weight;
  out->metalness = scalar(program.metalness, out->metalness);
  out->roughness = scalar(program.specular_roughness, out->roughness);
  out->specular_ior = scalar(program.specular_ior, out->specular_ior);
  out->specular_weight = scalar(program.specular_weight, out->specular_weight);
  out->specular_color = color(program.specular_color, out->specular_color);
  out->transmission = scalar(program.transmission_weight, out->transmission);
  out->transmission_color =
      color(program.transmission_color, out->transmission_color);
  out->transmission_depth =
      scalar(program.transmission_depth, out->transmission_depth);
  out->emission_color = color(program.emission_color, out->emission_color);
  out->emission_weight = scalar(program.emission_weight, out->emission_weight);
  if (eval_shader_channel(program, program.normal, ctx, v)) {
    out->normal = {v[0], v[1], v[2]};
  }
  out->coat = scalar(program.coat_weight, out->coat);
  out->coat_roughness = scalar(program.coat_roughness, out->coat_roughness);
  out->coat_ior = scalar(program.coat_ior, out->coat_ior);
  out->sheen = scalar(program.sheen_weight, out->sheen);
  out->sheen_color = color(program.sheen_color, out->sheen_color);
  out->sheen_roughness = scalar(program.sheen_roughness, out->sheen_roughness);
  out->opacity = scalar(program.opacity, out->opacity);
}

const char* shader_family_name(int family) {
  switch (family) {
    case kShaderFamilyStandardSurface: return "standard_surface";
    case kShaderFamilyOpenPbr: return "open_pbr_surface";
    case kShaderFamilyGltf: return "gltf_pbr";
    case kShaderFamilyDisney: return "disney_principled";
    case kShaderFamilyUsdPreview: return "usd_preview_surface";
    default: return "unknown";
  }
}

bool compile_materialx_shader_text(const std::string& xml,
                                   const std::string& source_path,
                                   const std::string& material_name,
                                   ShaderProgram* out, std::string* err) {
  if (!out) return false;
  ShaderProgram program;
  program.document = source_path;
  program.material_name = material_name;
  try {
    mx::DocumentPtr document = mx::createDocument();
    mx::FileSearchPath search_path;
    const std::filesystem::path dir =
        std::filesystem::path(source_path).parent_path();
    if (!dir.empty()) search_path.append(mx::FilePath(dir.string()));
    mx::readFromXmlString(document, xml, search_path);
    if (!document) {
      if (err) *err = "MaterialX document could not be read";
      return false;
    }

    std::vector<mx::NodePtr> materials = document->getMaterialNodes();
    mx::NodePtr material;
    if (material_name.empty()) {
      if (!materials.empty()) material = materials.front();
    } else {
      for (const mx::NodePtr& candidate : materials) {
        if (candidate->getName() == material_name) {
          material = candidate;
          break;
        }
      }
    }
    if (!material) {
      if (err) {
        *err = material_name.empty()
                   ? "MaterialX document has no material nodes"
                   : "MaterialX material '" + material_name + "' was not found";
      }
      return false;
    }
    program.material_name = material->getName();
    mx::InputPtr surface_input = material->getInput("surfaceshader");
    mx::NodePtr shader;
    if (surface_input) {
      shader = connected_node(surface_input);
    }
    if (!shader) {
      for (const mx::NodePtr& node : material->getChildrenOfType<mx::Node>()) {
        if (node->getType() == "surfaceshader") {
          shader = node;
          break;
        }
      }
    }
    if (!shader) {
      if (err) *err = "MaterialX material has no connected surface shader";
      return false;
    }

    Compiler compiler(document, source_path, &program);
    std::string compile_error;
    if (!compiler.compile_surface(shader, &compile_error)) {
      if (err) *err = compile_error;
      return false;
    }
    *out = std::move(program);
    return true;
  } catch (const std::exception& e) {
    if (err) *err = std::string("MaterialX: ") + e.what();
    return false;
  }
}

bool compile_materialx_shader_file(const std::string& path,
                                   const std::string& material_name,
                                   ShaderProgram* out, std::string* err) {
  std::ifstream file(path);
  if (!file) {
    if (err) *err = "cannot read MaterialX document '" + path + "'";
    return false;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  return compile_materialx_shader_text(buffer.str(), path, material_name, out,
                                       err);
}

}  // namespace tetopath
