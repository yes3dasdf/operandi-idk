// tetopath — MaterialX standard_surface importer.
// Contract: docs/design/33-materialx-import.md
#include "tetopath/materialx.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Element.h>
#include <MaterialXCore/Interface.h>
#include <MaterialXCore/Node.h>
#include <MaterialXCore/Value.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>

namespace tetopath {

namespace {

namespace mx = MaterialX;

constexpr double kDefaultBase = 1.0;
const Vec3 kDefaultBaseColor{0.8, 0.8, 0.8};
const Vec3 kDefaultWhite{1.0, 1.0, 1.0};

double clamp01(double v) { return std::max(0.0, std::min(1.0, v)); }

std::string trim(const std::string& text) {
  const size_t first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return "";
  const size_t last = text.find_last_not_of(" \t\r\n");
  return text.substr(first, last - first + 1);
}

std::string lower(std::string text) {
  for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

std::string file_stem(const std::string& path) {
  std::filesystem::path p(path);
  std::string stem = p.stem().string();
  return stem.empty() ? "materialx" : stem;
}

std::vector<double> parse_numbers(const std::string& text) {
  std::vector<double> values;
  std::string token;
  for (size_t i = 0; i <= text.size(); ++i) {
    const char c = i < text.size() ? text[i] : ',';
    if (c == ',' || c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      const std::string trimmed = trim(token);
      if (!trimmed.empty()) {
        char* end = nullptr;
        const double v = std::strtod(trimmed.c_str(), &end);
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

Vec3 parse_color(const std::string& text, const Vec3& def) {
  const std::vector<double> v = parse_numbers(text);
  if (v.size() >= 3) return {v[0], v[1], v[2]};
  if (v.size() == 1) return {v[0], v[0], v[0]};
  return def;
}

bool connected(const mx::InputPtr& input) {
  if (!input) return false;
  return input->hasNodeName() || input->hasNodeGraphString() ||
         input->hasOutputString() || input->getConnectedNode();
}

bool has_connection(const mx::NodePtr& node, const std::string& name) {
  return node && connected(node->getInput(name));
}

// Follows a connection through an output in another node graph. MaterialX's
// `getConnectedNode` only looks in the current graph, while the output element
// resolves both `nodegraph` and `interfacename` links.
mx::NodePtr connected_node(const mx::InputPtr& input, int depth = 0) {
  if (!input || depth > 8) return nullptr;
  if (mx::OutputPtr output = input->getConnectedOutput()) {
    if (mx::NodePtr node = output->getConnectedNode()) return node;
    if (output->hasInterfaceName()) {
      if (mx::ElementPtr parent = output->getParent()) {
        if (mx::NodeGraphPtr graph = parent->asA<mx::NodeGraph>()) {
          if (mx::InputPtr graph_input = graph->getInput(output->getInterfaceName())) {
            if (mx::NodePtr node = connected_node(graph_input, depth + 1)) return node;
          }
        }
      }
    }
  }
  return input->getConnectedNode();
}

// MaterialX graph values are evaluated only when they fold to constants.
// This keeps the importer a one-way data bridge: a procedural chain reduces to
// an inline channel when every leaf is a constant, and otherwise falls back to
// the shader default with a report row. `constant`, arithmetic, mix, clamp,
// combine/extract, and the common unary math nodes cover the constant idioms
// used by the downloaded MaterialX packages; texture-producing graphs are
// handled separately by `resolve_texture_node`.
bool eval_scalar_node(const mx::NodePtr& node, double* out, int depth);
bool eval_color_node(const mx::NodePtr& node, Vec3* out, int depth);

bool eval_scalar_input(const mx::NodePtr& node, const std::string& name,
                       double* out, int depth) {
  if (!node || depth > 32) return false;
  mx::InputPtr input = node->getInput(name);
  if (!input) return false;
  if (connected(input)) {
    return eval_scalar_node(connected_node(input), out, depth + 1);
  }
  const std::vector<double> values = parse_numbers(input->getValueString());
  if (values.empty()) return false;
  *out = values.front();
  return true;
}

bool eval_color_input(const mx::NodePtr& node, const std::string& name,
                      Vec3* out, int depth) {
  if (!node || depth > 32) return false;
  mx::InputPtr input = node->getInput(name);
  if (!input) return false;
  if (connected(input)) {
    return eval_color_node(connected_node(input), out, depth + 1);
  }
  const std::vector<double> values = parse_numbers(input->getValueString());
  if (values.empty()) return false;
  if (values.size() >= 3) {
    *out = {values[0], values[1], values[2]};
  } else {
    *out = {values[0], values[0], values[0]};
  }
  return true;
}

bool eval_scalar_node(const mx::NodePtr& node, double* out, int depth) {
  if (!node || depth > 32) return false;
  const std::string category = node->getCategory();
  auto input = [&](const char* name, double* value) {
    return eval_scalar_input(node, name, value, depth + 1);
  };
  auto binary = [&](auto op) {
    double a = 0.0, b = 0.0;
    if (!input("in1", &a) || !input("in2", &b)) return false;
    *out = op(a, b);
    return true;
  };
  auto unary = [&](auto op) {
    double a = 0.0;
    if (!input("in", &a)) return false;
    *out = op(a);
    return true;
  };

  if (category == "constant" || category == "float") {
    return input("value", out);
  }
  if (category == "add") return binary([](double a, double b) { return a + b; });
  if (category == "subtract")
    return binary([](double a, double b) { return a - b; });
  if (category == "multiply")
    return binary([](double a, double b) { return a * b; });
  if (category == "divide")
    return binary([](double a, double b) { return b != 0.0 ? a / b : 0.0; });
  if (category == "min")
    return binary([](double a, double b) { return std::min(a, b); });
  if (category == "max")
    return binary([](double a, double b) { return std::max(a, b); });
  if (category == "power")
    return binary([](double a, double b) { return std::pow(a, b); });
  if (category == "modulo")
    return binary([](double a, double b) { return b != 0.0 ? std::fmod(a, b) : 0.0; });
  if (category == "abs") return unary([](double a) { return std::fabs(a); });
  if (category == "floor") return unary([](double a) { return std::floor(a); });
  if (category == "ceil") return unary([](double a) { return std::ceil(a); });
  if (category == "round") return unary([](double a) { return std::round(a); });
  if (category == "sign") return unary([](double a) { return a < 0 ? -1.0 : (a > 0 ? 1.0 : 0.0); });
  if (category == "sqrt") return unary([](double a) { return std::sqrt(std::max(0.0, a)); });
  if (category == "exp") return unary([](double a) { return std::exp(a); });
  if (category == "ln") return unary([](double a) { return a > 0 ? std::log(a) : 0.0; });
  if (category == "sin") return unary([](double a) { return std::sin(a); });
  if (category == "cos") return unary([](double a) { return std::cos(a); });
  if (category == "tan") return unary([](double a) { return std::tan(a); });
  if (category == "asin") return unary([](double a) { return std::asin(std::max(-1.0, std::min(1.0, a))); });
  if (category == "acos") return unary([](double a) { return std::acos(std::max(-1.0, std::min(1.0, a))); });
  if (category == "atan") return unary([](double a) { return std::atan(a); });
  if (category == "fract") return unary([](double a) { return a - std::floor(a); });
  if (category == "clamp") {
    double value = 0.0, low = 0.0, high = 1.0;
    if (!input("in", &value)) return false;
    input("low", &low);
    input("high", &high);
    *out = std::max(low, std::min(high, value));
    return true;
  }
  if (category == "mix") {
    double bg = 0.0, fg = 0.0, factor = 0.5;
    if (!input("bg", &bg) || !input("fg", &fg)) return false;
    if (!input("mix", &factor)) input("weight", &factor);
    *out = bg * (1.0 - factor) + fg * factor;
    return true;
  }
  if (category == "invert") {
    double value = 0.0, amount = 1.0;
    if (!input("in", &value)) return false;
    input("amount", &amount);
    *out = value * (1.0 - amount) + (1.0 - value) * amount;
    return true;
  }
  if (category == "smoothstep") {
    double value = 0.0, low = 0.0, high = 1.0;
    if (!input("in", &value)) return false;
    input("low", &low);
    input("high", &high);
    const double t = high != low ? std::max(0.0, std::min(1.0, (value - low) / (high - low))) : 0.0;
    *out = t * t * (3.0 - 2.0 * t);
    return true;
  }
  if (category == "remap") {
    double value = 0.0, low1 = 0.0, high1 = 1.0, low2 = 0.0, high2 = 1.0;
    if (!input("in", &value)) return false;
    input("low1", &low1);
    input("high1", &high1);
    input("low2", &low2);
    input("high2", &high2);
    const double t = high1 != low1 ? (value - low1) / (high1 - low1) : 0.0;
    *out = low2 + (high2 - low2) * t;
    return true;
  }
  if (category == "luminance") {
    Vec3 color{0, 0, 0};
    if (!eval_color_input(node, "in", &color, depth + 1)) return false;
    *out = 0.2126 * color.x + 0.7152 * color.y + 0.0722 * color.z;
    return true;
  }
  if (category == "extract") {
    Vec3 color{0, 0, 0};
    if (!eval_color_input(node, "in", &color, depth + 1)) return false;
    double index = 0.0;
    input("index", &index);
    const int i = static_cast<int>(index);
    *out = i == 1 ? color.y : (i == 2 ? color.z : color.x);
    return true;
  }
  if (category == "dotproduct" || category == "dot") {
    Vec3 a{0, 0, 0}, b{0, 0, 0};
    if (!eval_color_input(node, "in1", &a, depth + 1) ||
        !eval_color_input(node, "in2", &b, depth + 1)) {
      return false;
    }
    *out = a.x * b.x + a.y * b.y + a.z * b.z;
    return true;
  }
  return false;
}

bool eval_color_node(const mx::NodePtr& node, Vec3* out, int depth) {
  if (!node || depth > 32) return false;
  const std::string category = node->getCategory();
  auto input = [&](const char* name, Vec3* value) {
    return eval_color_input(node, name, value, depth + 1);
  };
  auto binary = [&](auto op) {
    Vec3 a{}, b{};
    if (!input("in1", &a) || !input("in2", &b)) return false;
    *out = op(a, b);
    return true;
  };

  if (category == "constant" || category == "color3" || category == "vector3") {
    return input("value", out);
  }
  if (category == "add")
    return binary([](const Vec3& a, const Vec3& b) { return Vec3{a.x + b.x, a.y + b.y, a.z + b.z}; });
  if (category == "subtract")
    return binary([](const Vec3& a, const Vec3& b) { return Vec3{a.x - b.x, a.y - b.y, a.z - b.z}; });
  if (category == "multiply")
    return binary([](const Vec3& a, const Vec3& b) { return Vec3{a.x * b.x, a.y * b.y, a.z * b.z}; });
  if (category == "divide")
    return binary([](const Vec3& a, const Vec3& b) {
      return Vec3{b.x != 0 ? a.x / b.x : 0.0, b.y != 0 ? a.y / b.y : 0.0,
                  b.z != 0 ? a.z / b.z : 0.0};
    });
  if (category == "mix") {
    Vec3 bg{}, fg{};
    double factor = 0.5;
    if (!input("bg", &bg) || !input("fg", &fg)) return false;
    if (!eval_scalar_input(node, "mix", &factor, depth + 1))
      eval_scalar_input(node, "weight", &factor, depth + 1);
    *out = {bg.x * (1 - factor) + fg.x * factor,
            bg.y * (1 - factor) + fg.y * factor,
            bg.z * (1 - factor) + fg.z * factor};
    return true;
  }
  if (category == "clamp") {
    Vec3 value{}, low{0, 0, 0}, high{1, 1, 1};
    if (!input("in", &value)) return false;
    input("low", &low);
    input("high", &high);
    *out = {std::max(low.x, std::min(high.x, value.x)),
            std::max(low.y, std::min(high.y, value.y)),
            std::max(low.z, std::min(high.z, value.z))};
    return true;
  }
  if (category == "invert") {
    Vec3 value{};
    double amount = 1.0;
    if (!input("in", &value)) return false;
    eval_scalar_input(node, "amount", &amount, depth + 1);
    *out = {value.x * (1 - amount) + (1 - value.x) * amount,
            value.y * (1 - amount) + (1 - value.y) * amount,
            value.z * (1 - amount) + (1 - value.z) * amount};
    return true;
  }
  if (category == "combine3") {
    double r = 0.0, g = 0.0, b = 0.0;
    if (!eval_scalar_input(node, "r", &r, depth + 1) ||
        !eval_scalar_input(node, "g", &g, depth + 1) ||
        !eval_scalar_input(node, "b", &b, depth + 1)) {
      return false;
    }
    *out = {r, g, b};
    return true;
  }
  if (category == "convert" || category == "normalize") {
    return input("in", out);
  }
  return false;
}

// Reads a numeric input, following a `constant` node so the common
// `<constant><input name="value" .../></constant>` idiom imports inline.
// Constant arithmetic (`multiply`, `mix`, ...) folds too; a non-constant source
// returns the fallback so the caller can keep the shader default.
double scalar_input(const mx::NodePtr& node, const std::string& name, double def,
                    int depth = 0) {
  double value = def;
  if (eval_scalar_input(node, name, &value, depth)) return value;
  return def;
}

Vec3 color_input(const mx::NodePtr& node, const std::string& name,
                 const Vec3& def, int depth = 0) {
  Vec3 value = def;
  if (eval_color_input(node, name, &value, depth)) return value;
  return def;
}

bool eval_vec2_input(const mx::NodePtr& node, const std::string& name,
                     Vec2* out) {
  if (!node) return false;
  mx::InputPtr input = node->getInput(name);
  if (!input) return false;
  if (connected(input)) {
    mx::NodePtr source = connected_node(input);
    if (source && (source->getCategory() == "constant" ||
                   source->getCategory() == "vector2")) {
      return eval_vec2_input(source, "value", out);
    }
    return false;
  }
  const std::vector<double> values = parse_numbers(input->getValueString());
  if (values.size() >= 2) {
    *out = {values[0], values[1]};
  } else if (values.size() == 1) {
    *out = {values[0], values[0]};
  } else {
    return false;
  }
  return true;
}

bool is_texcoord_source(const mx::NodePtr& node, int depth) {
  if (!node || depth > 16) return false;
  const std::string category = node->getCategory();
  if (category == "texcoord") return true;
  if (category == "multiply" || category == "add" ||
      category == "subtract" || category == "divide" ||
      category == "place2d" || category == "convert" ||
      category == "rotate2d") {
    for (const char* name : {"in1", "in2", "in", "texcoord"}) {
      if (is_texcoord_source(connected_node(node->getInput(name)), depth + 1))
        return true;
    }
  }
  return false;
}

// Extracts the constant part of a UV chain. tetopath applies scale, then
// rotation, then offset (`q = Rz * (p * scale) + offset`). MaterialX composes
// UV nodes as functions of the incoming UV, so the supported forms can be
// folded into that one transform. A chain that cannot be represented keeps the
// texture and reports the approximation (doc 33 §5).
struct TextureTransform {
  Vec3 scale{1, 1, 1};
  Vec3 offset{0, 0, 0};
  double rotation_degrees = 0.0;
  std::vector<std::string> notes;
};

Vec2 rotate_uv(Vec2 value, double degrees) {
  const double radians = degrees * M_PI / 180.0;
  const double c = std::cos(radians);
  const double s = std::sin(radians);
  return {c * value.x - s * value.y, s * value.x + c * value.y};
}

// MaterialX's rotate2d is the inverse of the native Rz used by TexImage, so an
// amount of +90 degrees becomes a native -90 degree rotation.
bool parse_uv_chain(const mx::NodePtr& node, TextureTransform* out, int depth) {
  if (!node || depth > 16) {
    out->notes.push_back("texcoord chain is unresolved; UV0 is used");
    return false;
  }
  const std::string category = node->getCategory();
  if (category == "texcoord") {
    if (static_cast<int>(scalar_input(node, "index", 0)) != 0) {
      out->notes.push_back("only UV0 is supported; texture uses UV0");
    }
    return true;
  }
  if (category == "convert") {
    return parse_uv_chain(connected_node(node->getInput("in")), out, depth + 1);
  }
  if (category == "rotate2d") {
    double amount = 0.0;
    if (!eval_scalar_input(node, "amount", &amount, depth + 1)) {
      out->notes.push_back("rotate2d amount is not constant; UV0 is used");
      return false;
    }
    if (!parse_uv_chain(connected_node(node->getInput("in")), out, depth + 1)) {
      return false;
    }
    const Vec2 rotated = rotate_uv({out->offset.x, out->offset.y}, -amount);
    out->offset = {rotated.x, rotated.y, out->offset.z};
    out->rotation_degrees -= amount;
    return true;
  }
  if (category == "multiply" || category == "divide") {
    mx::NodePtr in1 = connected_node(node->getInput("in1"));
    mx::NodePtr in2 = connected_node(node->getInput("in2"));
    mx::NodePtr chain = nullptr;
    Vec2 constant{1, 1};
    bool constant_first = false;
    if (in1 && is_texcoord_source(in1, 0) &&
        eval_vec2_input(node, "in2", &constant)) {
      chain = in1;
    } else if (in2 && is_texcoord_source(in2, 0) &&
               eval_vec2_input(node, "in1", &constant)) {
      chain = in2;
      constant_first = true;
    } else {
      out->notes.push_back(category +
                           " UV chain is not constant; UV0 is used");
      return false;
    }
    if (category == "divide" && constant_first) {
      out->notes.push_back("divide with a UV denominator is not representable");
      return false;
    }
    if (category == "divide") {
      if (std::fabs(constant.x) < 1e-12 || std::fabs(constant.y) < 1e-12) {
        out->notes.push_back("divide by zero in the UV chain; UV0 is used");
        return false;
      }
      constant = {1.0 / constant.x, 1.0 / constant.y};
    }
    if (!parse_uv_chain(chain, out, depth + 1)) return false;
    // A non-uniform multiply commutes with the native rotation only when the
    // chain has no rotation yet (the common `texcoord * tiling` form).
    if (std::fabs(out->rotation_degrees) > 1e-9 &&
        std::fabs(constant.x - constant.y) > 1e-12) {
      out->notes.push_back(
          "non-uniform UV scale after rotation is not representable");
      return false;
    }
    out->scale.x *= constant.x;
    out->scale.y *= constant.y;
    out->offset.x *= constant.x;
    out->offset.y *= constant.y;
    return true;
  }
  if (category == "add" || category == "subtract") {
    mx::NodePtr in1 = connected_node(node->getInput("in1"));
    mx::NodePtr in2 = connected_node(node->getInput("in2"));
    mx::NodePtr chain = nullptr;
    Vec2 constant{0, 0};
    bool constant_first = false;
    if (in1 && is_texcoord_source(in1, 0) &&
        eval_vec2_input(node, "in2", &constant)) {
      chain = in1;
    } else if (in2 && is_texcoord_source(in2, 0) &&
               eval_vec2_input(node, "in1", &constant)) {
      chain = in2;
      constant_first = true;
    } else {
      out->notes.push_back(category +
                           " UV chain is not constant; UV0 is used");
      return false;
    }
    if (category == "subtract" && constant_first) {
      out->notes.push_back(
          "subtract with a UV subtrahend is not representable");
      return false;
    }
    if (!parse_uv_chain(chain, out, depth + 1)) return false;
    const double sign = category == "add" ? 1.0 : -1.0;
    out->offset.x += sign * constant.x;
    out->offset.y += sign * constant.y;
    return true;
  }
  if (category == "place2d") {
    Vec2 pivot{0, 0};
    Vec2 scale{1, 1};
    Vec2 offset{0, 0};
    eval_vec2_input(node, "pivot", &pivot);
    eval_vec2_input(node, "scale", &scale);
    eval_vec2_input(node, "offset", &offset);
    double rotate = 0.0;
    double operation_order = 0.0;
    eval_scalar_input(node, "rotate", &rotate, depth + 1);
    eval_scalar_input(node, "operationorder", &operation_order, depth + 1);
    const bool no_pivot = std::fabs(pivot.x) < 1e-12 &&
                          std::fabs(pivot.y) < 1e-12;
    if (!no_pivot || static_cast<int>(operation_order) != 0 ||
        std::fabs(scale.x) < 1e-12 || std::fabs(scale.y) < 1e-12) {
      out->notes.push_back(
          "place2d pivot/operationorder is not representable; UV0 is used");
      return false;
    }
    if (!parse_uv_chain(connected_node(node->getInput("texcoord")), out,
                        depth + 1)) {
      return false;
    }
    if (std::fabs(out->rotation_degrees) > 1e-9 &&
        std::fabs(scale.x - scale.y) > 1e-12) {
      out->notes.push_back(
          "non-uniform place2d scale after rotation is not representable");
      return false;
    }
    // MaterialX divides by `scale` and subtracts `offset`; the native
    // transform multiplies by `scale` and adds `offset`.
    out->scale.x /= scale.x;
    out->scale.y /= scale.y;
    out->offset.x /= scale.x;
    out->offset.y /= scale.y;
    const Vec2 rotated = rotate_uv({out->offset.x, out->offset.y}, -rotate);
    out->offset = {rotated.x - offset.x, rotated.y - offset.y, out->offset.z};
    out->rotation_degrees -= rotate;
    return true;
  }
  out->notes.push_back(category + " UV chain is not representable; UV0 is used");
  return false;
}

TextureTransform uv_transform_for(const mx::NodePtr& image) {
  TextureTransform transform;
  if (!image) return transform;
  const std::string category = image->getCategory();

  TextureTransform parsed;
  mx::InputPtr texcoord = image->getInput("texcoord");
  if (texcoord && connected(texcoord)) {
    if (!parse_uv_chain(connected_node(texcoord), &parsed, 0)) {
      // Keep the report rows but fall back to UV0 rather than applying a
      // partially parsed transform.
      const std::vector<std::string> notes = parsed.notes;
      parsed = TextureTransform{};
      parsed.notes = notes;
    }
  }
  transform = parsed;

  if (category == "tiledimage") {
    Vec2 tiling{1, 1};
    Vec2 offset{0, 0};
    if (eval_vec2_input(image, "uvtiling", &tiling)) {
      if (std::fabs(transform.rotation_degrees) > 1e-9 &&
          std::fabs(tiling.x - tiling.y) > 1e-12) {
        transform.notes.push_back(
            "non-uniform uvtiling after rotation is not representable");
        TextureTransform identity;
        identity.notes = transform.notes;
        return identity;
      }
      // tiledimage multiplies by uvtiling before subtracting uvoffset.
      transform.scale.x *= tiling.x;
      transform.scale.y *= tiling.y;
      transform.offset.x *= tiling.x;
      transform.offset.y *= tiling.y;
      if (tiling.x != 1.0 || tiling.y != 1.0) {
        transform.notes.push_back("uvtiling maps to texture scale");
      }
    }
    if (eval_vec2_input(image, "uvoffset", &offset)) {
      transform.offset.x -= offset.x;
      transform.offset.y -= offset.y;
      if (offset.x != 0.0 || offset.y != 0.0) {
        transform.notes.push_back(
            "uvoffset maps to texture offset (MaterialX subtracts it)");
      }
    }
    Vec2 image_size{1, 1};
    Vec2 tile_size{1, 1};
    const bool has_image_size =
        eval_vec2_input(image, "realworldimagesize", &image_size);
    const bool has_tile_size =
        eval_vec2_input(image, "realworldtilesize", &tile_size);
    if ((has_image_size &&
         (image_size.x != 1.0 || image_size.y != 1.0)) ||
        (has_tile_size && (tile_size.x != 1.0 || tile_size.y != 1.0))) {
      transform.notes.push_back(
          "realworldimagesize/realworldtilesize are not representable; "
          "the texture keeps the UV0 transform");
      TextureTransform identity;
      identity.notes = transform.notes;
      return identity;
    }
  }
  return transform;
}

std::string string_input(const mx::NodePtr& node, const std::string& name,
                         const std::string& def) {
  if (!node) return def;
  mx::InputPtr input = node->getInput(name);
  if (!input) return def;
  const std::string value = trim(input->getValueString());
  return value.empty() ? def : value;
}

bool bool_input(const mx::NodePtr& node, const std::string& name, bool def) {
  if (!node) return def;
  mx::InputPtr input = node->getInput(name);
  if (!input || connected(input)) return def;
  return parse_bool(input->getValueString(), def);
}

std::string node_name(const mx::NodePtr& node) {
  if (!node) return "";
  const std::string name = node->getName();
  return name.empty() ? node->getCategory() : name;
}

struct Report {
  std::vector<LibraryNote> approximations;
  std::vector<LibraryNote> unsupported;
  std::vector<LibraryNote> unresolved_assets;

  void approximation(const std::string& name, const std::string& feature,
                     const std::string& reason) {
    approximations.push_back({name, feature, reason});
  }
  void unsupported_feature(const std::string& name, const std::string& feature,
                           const std::string& reason) {
    unsupported.push_back({name, feature, reason});
  }
  void unresolved(const std::string& name, const std::string& path) {
    unresolved_assets.push_back({name, "asset", path});
  }
};

bool near_zero(double value) { return std::fabs(value) < 1e-6; }
bool near_one(double value) { return std::fabs(value - 1.0) < 1e-6; }

// A mapped scalar/colour channel with no texture slot must not silently keep
// its default when the author connected a graph. Constant graphs fold (so the
// value is real); anything else is recorded so the catalog stays honest.
void report_unfolded_inputs(const mx::NodePtr& shader,
                            const std::vector<std::string>& names,
                            const std::string& material_name,
                            const std::string& category, Report* report) {
  if (!shader) return;
  for (const std::string& name : names) {
    mx::InputPtr input = shader->getInput(name);
    if (!input || !connected(input)) continue;
    double scalar = 0.0;
    Vec3 color{};
    if (eval_scalar_input(shader, name, &scalar, 0) ||
        eval_color_input(shader, name, &color, 0)) {
      continue;
    }
    report->unsupported_feature(
        material_name, category + "." + name,
        "connected graph is neither a reducible constant nor a supported "
        "texture; the channel keeps its default");
  }
}

// True when every connected emission input folds to a constant. A texture or
// procedural graph is not representable in the inline N2 channels, so the
// mapper must keep the default rather than emit the fallback colour.
bool emission_foldable(const mx::NodePtr& shader,
                       const std::vector<std::string>& names) {
  if (!shader) return true;
  for (const std::string& name : names) {
    mx::InputPtr input = shader->getInput(name);
    if (!input || !connected(input)) continue;
    double scalar = 0.0;
    Vec3 color{};
    if (!eval_scalar_input(shader, name, &scalar, 0) &&
        !eval_color_input(shader, name, &color, 0)) {
      return false;
    }
  }
  return true;
}

// Emission is inline-only in the native N2 slice. A connected emission graph
// that folds to a constant is mapped; a texture or procedural graph has no
// native emission slot and must be reported instead of silently dropped.
void report_unfolded_emission(const mx::NodePtr& shader,
                              const std::string& category,
                              const std::vector<std::string>& names,
                              const std::string& material_name, Report* report) {
  if (!shader) return;
  for (const std::string& name : names) {
    mx::InputPtr input = shader->getInput(name);
    if (!input || !connected(input)) continue;
    double scalar = 0.0;
    Vec3 color{};
    if (eval_scalar_input(shader, name, &scalar, 0) ||
        eval_color_input(shader, name, &color, 0)) {
      continue;
    }
    report->unsupported_feature(
        material_name, category + "." + name,
        "emission is inline-only; a texture or non-constant emission graph "
        "has no native slot (N2)");
  }
}

// The material node, not just its surface shader, can carry shader slots. The
// surface mapping path only looks at `surfaceshader`; without this check a
// MaterialX document's displacement and back-surface shaders would vanish from
// the catalog without a report row.
//
// There is no native consumer for either slot. tetopath displacement is
// procedural-only and rejects image height fields at plan time, so even a
// conventional MaterialX height texture cannot become a native displacement
// chain (docs/architecture/12 section 1). Displacement mixing is likewise not
// implemented. The surface itself still imports; only the extra slot is
// reported.
void report_material_slots(const mx::NodePtr& material, LibraryEntry* entry) {
  if (!material || !entry) return;
  auto connected_slot = [&](const char* name) -> mx::NodePtr {
    mx::InputPtr input = material->getInput(name);
    if (!input || !connected(input)) return nullptr;
    return connected_node(input);
  };

  if (mx::NodePtr displacement = connected_slot("displacementshader")) {
    const std::string category = displacement->getCategory();
    std::string reason;
    if (category == "displacement") {
      reason = has_connection(displacement, "displacement")
                   ? "MaterialX scalar/height displacement has no native "
                     "consumer: tetopath displacement is procedural-only and "
                     "rejects image height fields, so the surface imports "
                     "without displacement"
                   : "a constant displacement shader has no native consumer; "
                     "the surface imports without displacement";
    } else if (category == "mix") {
      reason = "displacement mixing is not implemented; the surface imports "
               "without displacement";
    } else {
      reason = "displacement shader '" + category +
               "' has no native consumer; the surface imports without "
               "displacement";
    }
    entry->unsupported.push_back(
        {entry->name, "material.displacementshader", reason});
  }

  if (mx::NodePtr back = connected_slot("backsurfaceshader")) {
    entry->unsupported.push_back(
        {entry->name, "material.backsurfaceshader",
         "back-surface shader '" + back->getCategory() +
             "' has no native consumer; only the front surface is imported"});
  }
}

std::string join_notes(const std::vector<std::string>& notes) {
  std::string out;
  for (const std::string& note : notes) {
    if (!out.empty()) out += "; ";
    out += note;
  }
  return out;
}

// The image that actually feeds a channel, after reducing the constant
// arithmetic around it. A graph with two competing textures is not reducible:
// tetopath has one texture slot per channel, so the caller reports it instead
// of silently choosing one.
struct TextureCandidate {
  mx::NodePtr image;
  double normal_scale = 1.0;
  bool normal_map = false;
  // A `bump`/`heighttonormal` chain produces a scalar height field, not a
  // tangent-space normal texture. The native consumer is `bump` + `bumpHeight`
  // (N1), so the role has to survive the reduction.
  bool bump_map = false;
  double bump_scale = 1.0;
  bool exact = true;
  std::vector<std::string> notes;
};

bool resolve_texture_node(const mx::NodePtr& node, TextureCandidate* out,
                          int depth) {
  if (!node || !out || depth > 32) return false;
  const std::string category = node->getCategory();
  if (category == "image" || category == "tiledimage") {
    out->image = node;
    return true;
  }
  if (category == "normalmap") {
    TextureCandidate inner;
    if (!resolve_texture_node(connected_node(node->getInput("in")), &inner,
                              depth + 1)) {
      return false;
    }
    *out = inner;
    out->normal_map = true;
    out->normal_scale = scalar_input(node, "scale", 1.0);
    out->exact = false;
    out->notes.push_back(
        "normalmap is folded into the tangent-space normal texture; its "
        "texture-space inputs are approximated");
    return true;
  }
  // MaterialX `bump` and `heighttonormal` both turn a scalar height field into
  // a perturbed normal. tetopath has a native bump slot (N1) that samples the
  // height map and builds the tangent frame from the hit triangle, so the
  // height texture and its scale survive; the exact height-to-normal formula
  // differs and is reported.
  if (category == "bump" || category == "heighttonormal") {
    const char* height_input = category == "bump" ? "height" : "in";
    TextureCandidate inner;
    if (!resolve_texture_node(connected_node(node->getInput(height_input)),
                              &inner, depth + 1)) {
      return false;
    }
    *out = inner;
    out->bump_map = true;
    out->bump_scale = scalar_input(node, "scale", 1.0);
    out->exact = false;
    out->notes.push_back(
        category +
        " height map is mapped to the native bump texture; the "
        "height-to-normal conversion is approximated");
    return true;
  }
  if (category == "mix") {
    double factor = 0.5;
    const bool has_factor =
        eval_scalar_input(node, "mix", &factor, depth + 1) ||
        eval_scalar_input(node, "weight", &factor, depth + 1);
    if (!has_factor) {
      TextureCandidate bg, fg;
      const bool has_bg =
          resolve_texture_node(connected_node(node->getInput("bg")), &bg,
                               depth + 1);
      const bool has_fg =
          resolve_texture_node(connected_node(node->getInput("fg")), &fg,
                               depth + 1);
      if (has_bg == has_fg) return false;
      *out = has_bg ? bg : fg;
      out->exact = false;
      out->notes.push_back(
          "mix factor is not constant; the textured branch is sampled directly");
      return true;
    }
    if (near_zero(factor)) {
      return resolve_texture_node(connected_node(node->getInput("bg")), out,
                                  depth + 1);
    }
    if (near_one(factor)) {
      return resolve_texture_node(connected_node(node->getInput("fg")), out,
                                  depth + 1);
    }
    TextureCandidate bg, fg;
    const bool has_bg =
        resolve_texture_node(connected_node(node->getInput("bg")), &bg,
                             depth + 1);
    const bool has_fg =
        resolve_texture_node(connected_node(node->getInput("fg")), &fg,
                             depth + 1);
    if (has_bg == has_fg) return false;
    *out = has_bg ? bg : fg;
    out->exact = false;
    out->notes.push_back(
        "mix blend factor " + std::to_string(factor) +
        " is not representable; the textured branch is sampled directly");
    return true;
  }
  if (category == "multiply" || category == "add" || category == "subtract" ||
      category == "divide") {
    const mx::NodePtr first = connected_node(node->getInput("in1"));
    const mx::NodePtr second = connected_node(node->getInput("in2"));
    TextureCandidate a, b;
    const bool has_a = resolve_texture_node(first, &a, depth + 1);
    const bool has_b = resolve_texture_node(second, &b, depth + 1);
    if (has_a == has_b) return false;  // no texture, or two textures
    const bool texture_is_first = has_a;
    *out = texture_is_first ? a : b;
    double other = 0.0;
    const bool has_other =
        eval_scalar_input(node, texture_is_first ? "in2" : "in1", &other,
                          depth + 1);
    bool neutral = false;
    if (has_other) {
      if (category == "multiply" || category == "divide") {
        neutral = near_one(other) && texture_is_first;
      } else {
        neutral = near_zero(other) && texture_is_first;
      }
    }
    if (!neutral) {
      out->exact = false;
      out->notes.push_back(
          category + " modulation around the texture is approximated");
    }
    return true;
  }
  if (category == "clamp" || category == "remap" || category == "smoothstep" ||
      category == "invert" || category == "convert" ||
      category == "normalize" || category == "saturate") {
    TextureCandidate inner;
    if (!resolve_texture_node(connected_node(node->getInput("in")), &inner,
                              depth + 1)) {
      return false;
    }
    *out = inner;
    out->exact = false;
    out->notes.push_back(category + " around the texture is approximated");
    return true;
  }
  if (category == "extract" || category == "separate3" ||
      category == "separate2") {
    double index = 0.0;
    if (category == "extract") {
      eval_scalar_input(node, "index", &index, depth + 1);
    }
    if (!near_zero(index)) return false;
    TextureCandidate inner;
    if (!resolve_texture_node(connected_node(node->getInput("in")), &inner,
                              depth + 1)) {
      return false;
    }
    *out = inner;
    out->exact = false;
    out->notes.push_back(category + " channel selection is approximated");
    return true;
  }
  return false;
}

// One material entry under construction. Local ids start at 1 for the root
// Material; every texture node gets the next id.
class EntryBuilder {
 public:
  EntryBuilder(LibraryEntry entry, std::string source_dir, Report* report)
      : entry_(std::move(entry)),
        source_dir_(std::move(source_dir)),
        report_(report) {
    root_ = add_item("Material", entry_.name);
    entry_.root = root_->id;
  }

  Item* add_item(const std::string& type, const std::string& name) {
    auto item = std::make_unique<Item>();
    item->id = next_id_++;
    item->type = type;
    item->name = name.empty() ? type + " " + std::to_string(item->id) : name;
    Item* raw = item.get();
    items_.push_back(std::move(item));
    return raw;
  }

  static void set_bool(Item* item, const std::string& name, bool value) {
    item->channel(name).type = Channel::kBool;
    item->channel(name).b = value;
  }
  static void set_int(Item* item, const std::string& name, long long value) {
    item->channel(name).type = Channel::kInt;
    item->channel(name).i = value;
  }
  static void set_float(Item* item, const std::string& name, double value) {
    item->channel(name).type = Channel::kFloat;
    item->channel(name).f = value;
  }
  static void set_string(Item* item, const std::string& name,
                         const std::string& value) {
    item->channel(name).type = Channel::kString;
    item->channel(name).s = value;
  }
  static void set_color(Item* item, const std::string& name, const Vec3& value) {
    item->channel(name).type = Channel::kColor;
    item->channel(name).v = value;
  }

  void link(uint64_t from, const std::string& from_channel, uint64_t to,
            const std::string& to_channel) {
    Link link;
    link.from.id = from;
    link.from.ch = from_channel;
    link.to.id = to;
    link.to.ch = to_channel;
    entry_.links.push_back(std::move(link));
  }

  // MaterialX's `image` node becomes a tetopath `TexImage`. The path is
  // resolved against the source document so a catalog entry works after it is
  // instantiated into a scene stored elsewhere.
  Item* image_item(const mx::NodePtr& image, bool color_texture) {
    if (!image || (image->getCategory() != "image" &&
                   image->getCategory() != "tiledimage")) {
      return nullptr;
    }
    const std::string category = image->getCategory();
    const std::string key = node_name(image) + (color_texture ? "|color" : "|data");
    if (auto it = texture_cache_.find(key); it != texture_cache_.end()) {
      return find_item(it->second);
    }

    mx::InputPtr file_input = image->getInput("file");
    if (!file_input) {
      report_->approximation(node_name(image), "image.file",
                             "image has no file input; texture skipped");
      return nullptr;
    }
    std::string file = trim(file_input->getValueString());
    if (file.empty() || file.find('<') != std::string::npos) {
      report_->unresolved(node_name(image), file);
      report_->approximation(node_name(image), "image.file",
                             "file token is unresolved; texture skipped");
      return nullptr;
    }
    std::filesystem::path path(file);
    if (path.is_relative()) path = std::filesystem::path(source_dir_) / path;
    path = path.lexically_normal();
    const std::string resolved = path.string();
    if (!std::filesystem::exists(path)) {
      report_->unresolved(node_name(image), file);
    }

    const std::string address_u =
        lower(string_input(image, "uaddressmode", "periodic"));
    const std::string address_v =
        lower(string_input(image, "vaddressmode", "periodic"));
    std::string wrap = "Repeat";
    if (category == "image") {
      if (address_u == "clamp" && address_v == "clamp") {
        wrap = "Clamp";
      } else if (address_u != "periodic" || address_v != "periodic") {
        report_->approximation(
            node_name(image), "image.addressmode",
            "address modes " + address_u + "/" + address_v +
                " are approximated as Repeat (Clamp is used when both axes clamp)");
      }
    }

    std::string colorspace = trim(file_input->getAttribute("colorspace"));
    if (colorspace.empty()) colorspace = trim(image->getAttribute("colorspace"));
    const std::string cs = lower(colorspace);
    const bool srgb = cs == "srgb" || cs == "srgb_texture";
    if (color_texture && cs.empty()) {
      report_->approximation(node_name(image), category + ".colorspace",
                             "no colorspace on the image; sampled as linear");
    }

    const TextureTransform transform = uv_transform_for(image);
    for (const std::string& note : transform.notes) {
      report_->approximation(node_name(image), category + ".uv", note);
    }

    Item* tex = add_item("TexImage", node_name(image));
    set_string(tex, "file", resolved);
    set_string(tex, "projection", "UV");
    set_string(tex, "wrap", wrap);
    set_string(tex, "colorSpace", srgb ? "sRGB" : "Linear");
    if (transform.scale.x != 1.0 || transform.scale.y != 1.0 ||
        transform.scale.z != 1.0) {
      set_color(tex, "scale", transform.scale);
    }
    if (transform.offset.x != 0.0 || transform.offset.y != 0.0 ||
        transform.offset.z != 0.0) {
      set_color(tex, "offset", transform.offset);
    }
    if (transform.rotation_degrees != 0.0) {
      set_color(tex, "rotation", {0.0, 0.0, transform.rotation_degrees});
    }
    texture_cache_[key] = tex->id;
    return tex;
  }

  Item* find_item(uint64_t id) {
    for (const auto& item : items_)
      if (item->id == id) return item.get();
    return nullptr;
  }

  // Returns a texture item when the input carries an image (directly or
  // through a normal/bump map), otherwise null. Unsupported procedural graphs
  // are reported and fall back to the inline value. `allow_bump` is set for
  // the detail channels: a `bump`/`heighttonormal` source then keeps its height
  // texture and scale instead of being refused as a normal map.
  Item* texture_input(const mx::NodePtr& shader, const std::string& input_name,
                      bool color_texture, double* normal_scale,
                      const std::string& material_name, bool allow_bump = false,
                      bool* is_bump = nullptr, double* bump_scale = nullptr) {
    mx::InputPtr input = shader ? shader->getInput(input_name) : nullptr;
    if (!input || !connected(input)) return nullptr;
    const std::string feature =
        (shader ? shader->getCategory() : std::string("surface")) + "." +
        input_name;
    mx::NodePtr source = connected_node(input);
    if (!source) {
      report_->approximation(material_name, feature,
                             "connection target is unresolved; inline fallback");
      return nullptr;
    }

    TextureCandidate candidate;
    if (!resolve_texture_node(source, &candidate, 0)) {
      // A fully constant graph is not a texture; the inline channel path folds
      // it, so it must not be reported as unsupported.
      double scalar = 0.0;
      Vec3 color{};
      if (eval_scalar_node(source, &scalar, 0) ||
          eval_color_node(source, &color, 0)) {
        return nullptr;
      }
      report_->unsupported_feature(
          material_name, feature,
          "source node '" + source->getCategory() +
              "' has no native tetopath consumer; inline fallback");
      return nullptr;
    }

    if (candidate.bump_map && !allow_bump) {
      report_->unsupported_feature(
          material_name, feature,
          "a bump/height graph feeds a channel that has no bump slot; the "
          "inline value is used");
      return nullptr;
    }

    Item* texture = image_item(candidate.image, color_texture);
    if (!texture) return nullptr;
    if (candidate.bump_map) {
      if (is_bump) *is_bump = true;
      if (bump_scale) *bump_scale = candidate.bump_scale;
    } else if (normal_scale) {
      *normal_scale = candidate.normal_scale;
    }
    if (!candidate.exact) {
      report_->approximation(material_name, feature,
                             join_notes(candidate.notes));
    }
    return texture;
  }

  LibraryEntry take() {
    entry_.approximations = report_->approximations;
    entry_.unsupported = report_->unsupported;
    entry_.unresolved_assets = report_->unresolved_assets;
    entry_.items.clear();
    for (auto& item : items_) entry_.items.push_back(std::move(*item));
    return std::move(entry_);
  }
  Item* root() { return root_; }

 private:
  LibraryEntry entry_;
  std::vector<std::unique_ptr<Item>> items_;
  std::string source_dir_;
  Report* report_;
  Item* root_ = nullptr;
  uint64_t next_id_ = 1;
  std::map<std::string, uint64_t> texture_cache_;
};

void set_model(Item* material, const std::string& model) {
  EntryBuilder::set_string(material, "model", model);
}

// Checks a curated set of standard_surface inputs that tetopath has no native
// consumer for. Only meaningful (connected or non-default) values are noted.
void report_unsupported_inputs(const mx::NodePtr& shader,
                               const std::string& material_name,
                               Report* report) {
  auto scalar_nonzero = [&](const char* name) {
    return has_connection(shader, name) ||
           std::fabs(scalar_input(shader, name, 0.0)) > 1e-9;
  };
  auto bool_true = [&](const char* name) {
    return has_connection(shader, name) || bool_input(shader, name, false);
  };
  auto color_not_white = [&](const char* name) {
    if (has_connection(shader, name)) return true;
    const Vec3 c = color_input(shader, name, kDefaultWhite);
    return c.x < 0.999 || c.y < 0.999 || c.z < 0.999;
  };

  struct Blocked {
    const char* input;
    const char* feature;
    const char* reason;
  };
  const Blocked blocked[] = {
      {"opacity", "opacity", "opacity/coverage is inline-only in the native plan (N3 v1); MaterialX opacity folding is not implemented"},
      {"thin_walled", "thin_walled",
       "thin-wall transmission is not a native transmission mode (N4)"},
      {"subsurface", "subsurface",
       "subsurface scattering is not implemented (N7)"},
      {"subsurface_color", "subsurface_color",
       "subsurface scattering is not implemented (N7)"},
      {"subsurface_radius", "subsurface_radius",
       "subsurface scattering is not implemented (N7)"},
      {"subsurface_scale", "subsurface_scale",
       "subsurface scattering is not implemented (N7)"},
      {"subsurface_anisotropy", "subsurface_anisotropy",
       "subsurface scattering is not implemented (N7)"},
      {"transmission_scatter", "transmission_scatter",
       "participating media are not implemented (N7)"},
      {"transmission_scatter_anisotropy", "transmission_scatter_anisotropy",
       "participating media are not implemented (N7)"},
      {"transmission_dispersion", "transmission_dispersion",
       "MaterialX dispersion has no equivalent tetopath Cauchy/Abbe mode"},
      {"specular_anisotropy", "specular_anisotropy",
       "anisotropic specular is not implemented (N6)"},
      {"specular_rotation", "specular_rotation",
       "anisotropic specular is not implemented (N6)"},
      {"coat_anisotropy", "coat_anisotropy",
       "anisotropic coat is not implemented (N6)"},
      {"coat_rotation", "coat_rotation",
       "anisotropic coat is not implemented (N6)"},
      {"coat_affect_color", "coat_affect_color",
       "coat colour coupling is not implemented"},
      {"coat_affect_roughness", "coat_affect_roughness",
       "coat roughness coupling is not implemented"},
      {"thin_film_thickness", "thin_film_thickness",
       "thin-film interference is not implemented (N5)"},
      {"thin_film_IOR", "thin_film_IOR",
       "thin-film interference is not implemented (N5)"},
  };
  for (const Blocked& row : blocked) {
    bool meaningful = false;
    const std::string name = row.input;
    if (name == "thin_walled") {
      meaningful = bool_true(row.input);
    } else if (name == "opacity" || name == "subsurface_color" ||
               name == "subsurface_radius" || name == "transmission_scatter") {
      meaningful = color_not_white(row.input);
    } else {
      meaningful = scalar_nonzero(row.input);
    }
    if (meaningful) {
      report->unsupported_feature(material_name, std::string("standard_surface.") + row.feature,
                                  row.reason);
    }
  }
}

// The non-standard surface families share one mapping path. Each family names
// the inputs that correspond to the native Material channels; the value rules
// stay here so the four schemas cannot drift (docs/design/33 §4.2).
struct SurfaceNames {
  const char* base = nullptr;
  const char* base_color = nullptr;
  const char* metalness = nullptr;
  const char* specular = nullptr;
  const char* specular_color = nullptr;
  const char* specular_tint = nullptr;
  const char* roughness = nullptr;
  const char* ior = nullptr;
  const char* transmission = nullptr;
  const char* transmission_color = nullptr;
  const char* transmission_depth = nullptr;
  const char* sheen = nullptr;
  const char* sheen_color = nullptr;
  const char* sheen_roughness = nullptr;
  const char* sheen_tint = nullptr;
  const char* coat = nullptr;
  const char* coat_color = nullptr;
  const char* coat_roughness = nullptr;
  const char* coat_gloss = nullptr;
  const char* coat_ior = nullptr;
  const char* diffuse_roughness = nullptr;
  const char* normal = nullptr;
  const char* coat_normal = nullptr;
  const char* dispersion_scale = nullptr;
  const char* dispersion_abbe = nullptr;
  const char* attenuation_color = nullptr;
  const char* attenuation_distance = nullptr;
  const char* specular_workflow = nullptr;
  // N2 emission. `emission` is a weight; `emission_color` is the linear tint.
  // glTF splits them into `emissive` (colour) and `emissive_strength` (weight),
  // and UsdPreviewSurface has only `emissiveColor`.
  const char* emission = nullptr;
  const char* emission_color = nullptr;
  const char* emission_strength = nullptr;
  bool derive_sheen_from_color = false;
  bool coat_roughness_from_gloss = false;
};

struct SurfaceDefaults {
  double base = 1.0;
  Vec3 base_color{0.8, 0.8, 0.8};
  double metalness = 0.0;
  double specular = 1.0;
  Vec3 specular_color{1, 1, 1};
  double roughness = 0.2;
  double ior = 1.5;
  double transmission = 0.0;
  Vec3 transmission_color{1, 1, 1};
  double transmission_depth = 0.0;
  double sheen = 0.0;
  Vec3 sheen_color{1, 1, 1};
  double sheen_roughness = 0.3;
  double coat = 0.0;
  Vec3 coat_color{1, 1, 1};
  double coat_roughness = 0.1;
  double coat_ior = 1.5;
  double diffuse_roughness = 0.0;
};

SurfaceNames surface_names(const std::string& category, SurfaceDefaults* defaults) {
  SurfaceNames names;
  if (category == "open_pbr_surface") {
    names.base = "base_weight";
    names.base_color = "base_color";
    names.metalness = "base_metalness";
    names.specular = "specular_weight";
    names.specular_color = "specular_color";
    names.roughness = "specular_roughness";
    names.ior = "specular_ior";
    names.transmission = "transmission_weight";
    names.transmission_color = "transmission_color";
    names.transmission_depth = "transmission_depth";
    names.sheen = "fuzz_weight";
    names.sheen_color = "fuzz_color";
    names.sheen_roughness = "fuzz_roughness";
    names.coat = "coat_weight";
    names.coat_color = "coat_color";
    names.coat_roughness = "coat_roughness";
    names.coat_ior = "coat_ior";
    names.diffuse_roughness = "base_diffuse_roughness";
    names.normal = "geometry_normal";
    names.coat_normal = "geometry_coat_normal";
    names.dispersion_scale = "transmission_dispersion_scale";
    names.dispersion_abbe = "transmission_dispersion_abbe_number";
    names.emission = "emission_luminance";
    names.emission_color = "emission_color";
    *defaults = SurfaceDefaults{};
    defaults->roughness = 0.3;
    defaults->sheen_roughness = 0.5;
    defaults->coat_roughness = 0.0;
    defaults->coat_ior = 1.6;
  } else if (category == "gltf_pbr") {
    names.base_color = "base_color";
    names.metalness = "metallic";
    names.specular = "specular";
    names.specular_color = "specular_color";
    names.roughness = "roughness";
    names.ior = "ior";
    names.transmission = "transmission";
    names.sheen_color = "sheen_color";
    names.sheen_roughness = "sheen_roughness";
    names.coat = "clearcoat";
    names.coat_roughness = "clearcoat_roughness";
    names.normal = "normal";
    names.coat_normal = "clearcoat_normal";
    names.attenuation_color = "attenuation_color";
    names.attenuation_distance = "attenuation_distance";
    names.emission_color = "emissive";
    names.emission_strength = "emissive_strength";
    names.derive_sheen_from_color = true;
    *defaults = SurfaceDefaults{};
    defaults->base_color = {1, 1, 1};
    defaults->metalness = 1.0;
    defaults->roughness = 1.0;
    defaults->sheen_color = {0, 0, 0};
    defaults->sheen_roughness = 0.0;
    defaults->coat_roughness = 0.0;
  } else if (category == "disney_principled") {
    names.base_color = "baseColor";
    names.metalness = "metallic";
    names.specular = "specular";
    names.specular_tint = "specularTint";
    names.roughness = "roughness";
    names.ior = "ior";
    names.transmission = "specTrans";
    names.sheen = "sheen";
    names.sheen_tint = "sheenTint";
    names.coat = "clearcoat";
    names.coat_gloss = "clearcoatGloss";
    names.derive_sheen_from_color = false;
    names.coat_roughness_from_gloss = true;
    *defaults = SurfaceDefaults{};
    defaults->base_color = {0.16, 0.16, 0.16};
    defaults->specular = 0.5;
    defaults->roughness = 0.5;
    defaults->sheen_roughness = 0.3;
    defaults->coat_roughness = 0.0;
  } else if (category == "usd_preview_surface") {
    names.base_color = "diffuseColor";
    names.metalness = "metallic";
    names.specular_color = "specularColor";
    names.roughness = "roughness";
    names.ior = "ior";
    names.coat = "clearcoat";
    names.coat_roughness = "clearcoatRoughness";
    names.normal = "normal";
    names.specular_workflow = "useSpecularWorkflow";
    names.emission_color = "emissiveColor";
    *defaults = SurfaceDefaults{};
    defaults->base_color = {0.18, 0.18, 0.18};
    defaults->specular = 0.0;
    defaults->roughness = 0.5;
    defaults->coat_roughness = 0.01;
  }
  return names;
}

// The MaterialX USD library spells the node category `UsdPreviewSurface`,
// while the shader-definition id is lower-case. Accept both spellings so the
// real example materials and the documented id cannot drift.
std::string normalized_surface_category(const std::string& category) {
  if (category == "UsdPreviewSurface") return "usd_preview_surface";
  return category;
}

bool supported_surface(const std::string& category) {
  const std::string normalized = normalized_surface_category(category);
  return normalized == "open_pbr_surface" || normalized == "gltf_pbr" ||
         normalized == "disney_principled" ||
         normalized == "usd_preview_surface";
}

void report_surface_unsupported(const mx::NodePtr& shader,
                                const std::string& category,
                                const std::string& material_name, Report* report) {
  auto scalar_nonzero = [&](const char* name) {
    return has_connection(shader, name) ||
           std::fabs(scalar_input(shader, name, 0.0)) > 1e-9;
  };
  auto bool_true = [&](const char* name) {
    return has_connection(shader, name) || bool_input(shader, name, false);
  };
  auto color_not_white = [&](const char* name) {
    if (has_connection(shader, name)) return true;
    const Vec3 c = color_input(shader, name, kDefaultWhite);
    return c.x < 0.999 || c.y < 0.999 || c.z < 0.999;
  };
  auto color_nonzero = [&](const char* name) {
    if (has_connection(shader, name)) return true;
    const Vec3 c = color_input(shader, name, {0, 0, 0});
    return std::fabs(c.x) > 1e-9 || std::fabs(c.y) > 1e-9 ||
           std::fabs(c.z) > 1e-9;
  };
  struct Row {
    const char* input;
    const char* feature;
    const char* reason;
    // 0 scalar-nonzero, 1 colour-not-white, 2 colour-nonzero, 3 bool,
    // 4 scalar-differs-from-def (`def`), 5 colour-differs-from-def
    // (`def_color`).
    int kind;
    double def = 0.0;
    Vec3 def_color{1, 1, 1};
  };
  const std::vector<Row> rows = [&]() {
    std::vector<Row> out;
    if (category == "open_pbr_surface") {
      out = {
          {"geometry_opacity", "geometry_opacity",
           "opacity/coverage is inline-only in the native plan (N3 v1); MaterialX opacity folding is not implemented", 0},
          {"geometry_thin_walled", "geometry_thin_walled",
           "thin-wall transmission is not a native transmission mode (N4)", 3},
          {"subsurface_weight", "subsurface_weight",
           "subsurface scattering is not implemented (N7)", 0},
          {"subsurface_color", "subsurface_color",
           "subsurface scattering is not implemented (N7)", 1},
          {"subsurface_radius", "subsurface_radius",
           "subsurface scattering is not implemented (N7)", 0},
          {"subsurface_radius_scale", "subsurface_radius_scale",
           "subsurface scattering is not implemented (N7)", 1},
          {"subsurface_scatter_anisotropy", "subsurface_scatter_anisotropy",
           "subsurface scattering is not implemented (N7)", 0},
          {"transmission_scatter", "transmission_scatter",
           "participating media are not implemented (N7)", 2},
          {"transmission_scatter_anisotropy", "transmission_scatter_anisotropy",
           "participating media are not implemented (N7)", 0},
          {"specular_roughness_anisotropy", "specular_roughness_anisotropy",
           "anisotropic specular is not implemented (N6)", 0},
          {"coat_roughness_anisotropy", "coat_roughness_anisotropy",
           "anisotropic coat is not implemented (N6)", 0},
          {"coat_darkening", "coat_darkening",
           "coat_darkening has no direct coupling here; only coat_color "
           "tint maps to coatDarkening", 4, 1.0},
          {"thin_film_weight", "thin_film_weight",
           "thin-film interference is not implemented (N5)", 0},
          {"thin_film_thickness", "thin_film_thickness",
           "thin-film interference is not implemented (N5)", 0},
          {"thin_film_ior", "thin_film_ior",
           "thin-film interference is not implemented (N5)", 0},
      };
    } else if (category == "gltf_pbr") {
      out = {
          {"alpha", "alpha",
           "opacity/coverage is inline-only in the native plan (N3 v1); MaterialX opacity folding is not implemented", 4, 1.0},
          {"alpha_mode", "alpha_mode",
           "opacity/coverage is inline-only in the native plan (N3 v1); MaterialX opacity folding is not implemented", 0},
          {"alpha_cutoff", "alpha_cutoff",
           "opacity/coverage is inline-only in the native plan (N3 v1); MaterialX opacity folding is not implemented", 4, 0.5},
          {"occlusion", "occlusion",
           "ambient occlusion is not a native Material channel", 0},
          {"iridescence", "iridescence",
           "thin-film interference is not implemented (N5)", 0},
          {"iridescence_ior", "iridescence_ior",
           "thin-film interference is not implemented (N5)", 0},
          {"iridescence_thickness", "iridescence_thickness",
           "thin-film interference is not implemented (N5)", 0},
          {"anisotropy_strength", "anisotropy_strength",
           "anisotropic specular is not implemented (N6)", 0},
          {"anisotropy_rotation", "anisotropy_rotation",
           "anisotropic specular is not implemented (N6)", 0},
          {"dispersion", "dispersion",
           "glTF dispersion has no equivalent tetopath Cauchy/Abbe mode", 0},
          {"thickness", "thickness",
           "participating media are not implemented (N7)", 0},
      };
    } else if (category == "disney_principled") {
      out = {
          {"anisotropic", "anisotropic",
           "anisotropic specular is not implemented (N6)", 0},
          {"subsurface", "subsurface",
           "subsurface scattering is not implemented (N7)", 0},
          {"subsurfaceDistance", "subsurfaceDistance",
           "subsurface scattering is not implemented (N7)", 1},
      };
    } else if (category == "usd_preview_surface") {
      out = {
          {"opacity", "opacity",
           "opacity/coverage is inline-only in the native plan (N3 v1); MaterialX opacity folding is not implemented", 4, 1.0},
          {"opacityMode", "opacityMode",
           "opacity/coverage is inline-only in the native plan (N3 v1); MaterialX opacity folding is not implemented", 0},
          {"opacityThreshold", "opacityThreshold",
           "opacity/coverage is inline-only in the native plan (N3 v1); MaterialX opacity folding is not implemented", 0},
          {"occlusion", "occlusion",
           "ambient occlusion is not a native Material channel", 0},
          {"displacement", "displacement",
           "UsdPreviewSurface displacement is not a native Material channel", 0},
      };
    }
    return out;
  }();

  for (const Row& row : rows) {
    bool meaningful = false;
    if (row.kind == 0) {
      meaningful = scalar_nonzero(row.input);
    } else if (row.kind == 1) {
      meaningful = color_not_white(row.input);
    } else if (row.kind == 2) {
      meaningful = color_nonzero(row.input);
    } else if (row.kind == 4) {
      meaningful = has_connection(shader, row.input) ||
                  std::fabs(scalar_input(shader, row.input, row.def) -
                            row.def) > 1e-9;
    } else if (row.kind == 5) {
      const Vec3 color = color_input(shader, row.input, row.def_color);
      meaningful = has_connection(shader, row.input) ||
                  std::fabs(color.x - row.def_color.x) > 1e-9 ||
                  std::fabs(color.y - row.def_color.y) > 1e-9 ||
                  std::fabs(color.z - row.def_color.z) > 1e-9;
    } else {
      meaningful = bool_true(row.input);
    }
    if (meaningful) {
      report->unsupported_feature(
          material_name, category + "." + row.feature, row.reason);
    }
  }
}

bool map_pbr_surface(const mx::NodePtr& shader,
                     const std::string& material_name,
                     const std::string& source_file,
                     const std::string& source_dir, LibraryEntry* entry,
                     std::string* err) {
  Report report;
  LibraryEntry base;
  base.id = entry->id;
  base.name = material_name;
  base.source_file = source_file;
  base.source_graph = node_name(shader);
  base.source_graph_name = material_name;
  base.source_root_type = shader->getCategory();
  EntryBuilder builder(base, source_dir, &report);
  Item* material = builder.root();
  set_model(material, "Specular");

  const std::string category =
      normalized_surface_category(shader->getCategory());
  SurfaceDefaults defaults;
  const SurfaceNames names = surface_names(category, &defaults);
  auto scalar = [&](const char* name, double fallback) {
    return name ? scalar_input(shader, name, fallback) : fallback;
  };
  auto color = [&](const char* name, const Vec3& fallback) {
    return name ? color_input(shader, name, fallback) : fallback;
  };

  const double base_weight = scalar(names.base, defaults.base);
  Vec3 base_color = color(names.base_color, defaults.base_color);
  const double metalness = clamp01(scalar(names.metalness, defaults.metalness));
  const double specular = clamp01(scalar(names.specular, defaults.specular));
  Vec3 specular_color = color(names.specular_color, defaults.specular_color);
  const double roughness = clamp01(scalar(names.roughness, defaults.roughness));
  const double ior = scalar(names.ior, defaults.ior);
  const double transmission =
      clamp01(scalar(names.transmission, defaults.transmission));
  Vec3 transmission_color =
      color(names.transmission_color, defaults.transmission_color);
  double transmission_depth =
      std::max(0.0, scalar(names.transmission_depth, defaults.transmission_depth));
  const double sheen = clamp01(scalar(names.sheen, defaults.sheen));
  Vec3 sheen_color = color(names.sheen_color, defaults.sheen_color);
  const double sheen_roughness =
      clamp01(scalar(names.sheen_roughness, defaults.sheen_roughness));
  const double coat = clamp01(scalar(names.coat, defaults.coat));
  Vec3 coat_color = color(names.coat_color, defaults.coat_color);
  double coat_roughness =
      clamp01(scalar(names.coat_roughness, defaults.coat_roughness));
  const double coat_ior = scalar(names.coat_ior, defaults.coat_ior);
  const double diffuse_roughness =
      clamp01(scalar(names.diffuse_roughness, defaults.diffuse_roughness));

  // N2 emission. OpenPBR and Standard Surface carry an explicit weight plus a
  // colour; glTF splits them into emissive colour and emissive strength; the
  // USD preview surface has only a colour and emits at unit weight.
  double emission_weight =
      names.emission ? std::max(0.0, scalar(names.emission, 0.0)) : 0.0;
  Vec3 emission_color =
      names.emission_color ? color(names.emission_color, kDefaultWhite)
                           : kDefaultWhite;
  if (names.emission_strength) {
    emission_weight =
        std::max(0.0, scalar(names.emission_strength, 1.0));
  } else if (!names.emission && names.emission_color) {
    const bool nonzero = emission_color.x > 1e-9 || emission_color.y > 1e-9 ||
                         emission_color.z > 1e-9;
    emission_weight = nonzero ? 1.0 : 0.0;
  }
  std::vector<std::string> emission_inputs;
  for (const char* name : {names.emission, names.emission_color,
                           names.emission_strength}) {
    if (name) emission_inputs.emplace_back(name);
  }
  const bool emission_ok = emission_foldable(shader, emission_inputs);

  // Model selection has to see the same effective F0 the plan will use. The
  // UsdPreviewSurface workflow switches between a dielectric F0 and an
  // explicit specularColor, so a null specular weight is not "no specular".
  const double dielectric_nd = std::max(1.0, std::min(4.0, ior));
  const double dielectric_f0_raw =
      ((dielectric_nd - 1.0) / (dielectric_nd + 1.0)) *
      ((dielectric_nd - 1.0) / (dielectric_nd + 1.0));
  const bool usd_specular_workflow =
      names.specular_workflow &&
      scalar_input(shader, names.specular_workflow, 0.0) >= 0.5;
  const double specular_color_luma =
      (specular_color.x + specular_color.y + specular_color.z) / 3.0;
  double effective_specular = dielectric_f0_raw * specular;
  if (names.specular_workflow) {
    effective_specular =
        usd_specular_workflow ? specular_color_luma : dielectric_f0_raw;
  } else if (specular_color_luma < 0.999) {
    effective_specular *= specular_color_luma;
  }
  effective_specular = clamp01(effective_specular);

  // Disney's gloss is the inverse of roughness; tint channels blend white with
  // the base colour in the reference model.
  double sheen_weight = sheen;
  if (names.derive_sheen_from_color) {
    const double amount = std::max({sheen_color.x, sheen_color.y, sheen_color.z});
    if (amount > 1e-6) {
      sheen_weight = clamp01(amount);
      report.approximation(
          material_name, category + ".sheen_color",
          "sheen weight derived from the largest sheen_color component");
    }
  }
  if (names.sheen_tint) {
    const double tint = clamp01(scalar(names.sheen_tint, 0.0));
    sheen_color = {1.0 * (1.0 - tint) + base_color.x * tint,
                   1.0 * (1.0 - tint) + base_color.y * tint,
                   1.0 * (1.0 - tint) + base_color.z * tint};
    if (sheen_weight > 1e-6 && tint > 1e-6) {
      report.approximation(material_name, category + ".sheenTint",
                           "sheen tint is folded into sheenColor");
    }
  }
  if (names.specular_tint) {
    const double tint = clamp01(scalar(names.specular_tint, 0.0));
    specular_color = {1.0 * (1.0 - tint) + base_color.x * tint,
                      1.0 * (1.0 - tint) + base_color.y * tint,
                      1.0 * (1.0 - tint) + base_color.z * tint};
    if (tint > 1e-6) {
      report.approximation(material_name, category + ".specularTint",
                           "specular tint is folded into a scalar dielectric F0");
    }
  }
  if (names.coat_roughness_from_gloss) {
    coat_roughness = clamp01(1.0 - scalar(names.coat_gloss, 1.0));
    report.approximation(material_name, category + ".clearcoatGloss",
                          "gloss is mapped as 1 - roughness");
  }
  if (names.attenuation_color && names.attenuation_distance &&
      transmission > 1e-6) {
    const Vec3 attenuation =
        color(names.attenuation_color, {1, 1, 1});
    const double distance =
        std::max(0.0, scalar(names.attenuation_distance, 0.0));
    if (distance > 1e-6) {
      transmission_color = attenuation;
      transmission_depth = distance;
      report.approximation(
          material_name, category + ".attenuation",
          "volume attenuation distance/colour map to transmissionDepth/"
          "transmissionColor Beer parameters");
    }
  }

  if (metalness >= 0.5) {
    set_model(material, "Metal");
  } else if (transmission > 1e-6 || effective_specular > 1e-6) {
    set_model(material, "Specular");
  } else {
    set_model(material, "Diffuse");
  }
  if (metalness > 1e-3 && metalness < 0.5) {
    report.approximation(
        material_name, category + ".metalness",
        "intermediate metalness " + std::to_string(metalness) +
            " is approximated as a dielectric (threshold 0.5 selects Metal)");
  }

  if (base_weight != 1.0) {
    if (names.base && has_connection(shader, names.base)) {
      report.approximation(material_name, category + ".base_weight",
                           "linked base weight is not representable; ignored");
    } else {
      base_color = {base_color.x * base_weight, base_color.y * base_weight,
                    base_color.z * base_weight};
    }
  }

  if (const char* base_channel = names.base_color) {
    if (Item* texture =
            builder.texture_input(shader, base_channel, true, nullptr,
                                  material_name)) {
      builder.link(texture->id, "output", material->id, "albedo");
    } else {
      EntryBuilder::set_color(material, "albedo", base_color);
    }
  } else {
    EntryBuilder::set_color(material, "albedo", base_color);
  }

  if (const char* rough_channel = names.roughness) {
    if (Item* texture =
            builder.texture_input(shader, rough_channel, false, nullptr,
                                  material_name)) {
      builder.link(texture->id, "output", material->id, "roughness");
    } else {
      EntryBuilder::set_float(material, "roughness", roughness);
    }
  } else {
    EntryBuilder::set_float(material, "roughness", roughness);
  }

  bool specular_linked = false;
  if (const char* specular_channel = names.specular) {
    if (Item* texture =
            builder.texture_input(shader, specular_channel, false, nullptr,
                                  material_name)) {
      builder.link(texture->id, "output", material->id, "specular");
      specular_linked = true;
      report.approximation(
          material_name, category + ".specular",
          "specular texture is sampled directly as dielectric F0; the "
          "weight/colour scaling is approximated");
    }
  }
  if (!specular_linked) {
    if (names.specular_workflow && usd_specular_workflow) {
      report.approximation(
          material_name, category + ".useSpecularWorkflow",
          "specular workflow is mapped to a scalar dielectric F0 from "
          "specularColor");
    } else if (specular_color_luma < 0.999) {
      report.approximation(
          material_name, category + ".specular_color",
          "specular tint is folded into a scalar dielectric F0");
    }
    EntryBuilder::set_float(material, "specular", effective_specular);
  }

  EntryBuilder::set_float(material, "ior", std::max(1.0, std::min(4.0, ior)));
  EntryBuilder::set_float(material, "transmission", transmission);
  EntryBuilder::set_color(material, "transmissionColor", transmission_color);
  EntryBuilder::set_float(material, "transmissionDepth", transmission_depth);
  EntryBuilder::set_float(material, "sheen", sheen_weight);
  EntryBuilder::set_color(material, "sheenColor", sheen_color);
  EntryBuilder::set_float(material, "sheenRoughness", sheen_roughness);
  EntryBuilder::set_float(material, "coat", coat);
  EntryBuilder::set_float(material, "coatRoughness", coat_roughness);
  EntryBuilder::set_float(material, "coatIor",
                          std::max(1.0, std::min(4.0, coat_ior)));
  const double coat_luma = (coat_color.x + coat_color.y + coat_color.z) / 3.0;
  if (coat > 0.0 && coat_luma < 0.999) {
    EntryBuilder::set_float(material, "coatDarkening", clamp01(1.0 - coat_luma));
    report.approximation(material_name, category + ".coat_color",
                         "coat tint is folded into coatDarkening");
  }
  if (diffuse_roughness > 1e-6) {
    EntryBuilder::set_string(material, "diffuseModel", "OrenNayar");
    report.approximation(
        material_name, category + ".diffuse_roughness",
        "mapped to the OrenNayar diffuse model; the magnitude is not carried");
  }
  if (emission_weight > 1e-9 && emission_ok) {
    EntryBuilder::set_float(material, "emissionWeight", emission_weight);
    EntryBuilder::set_color(material, "emissionColor", emission_color);
  }
  if (names.dispersion_scale && names.dispersion_abbe) {
    const double scale = scalar(names.dispersion_scale, 0.0);
    const double abbe = scalar(names.dispersion_abbe, 20.0);
    if (scale > 1e-6 && abbe > 0.0) {
      EntryBuilder::set_string(material, "dispersionMode", "Abbe");
      EntryBuilder::set_float(material, "dispersion", abbe);
      EntryBuilder::set_float(material, "dispersionScale", scale);
    }
  }

  double normal_scale = 1.0;
  bool normal_is_bump = false;
  double normal_bump_scale = 1.0;
  if (names.normal) {
    if (Item* normal_tex = builder.texture_input(
            shader, names.normal, false, &normal_scale, material_name, true,
            &normal_is_bump, &normal_bump_scale)) {
      if (normal_is_bump) {
        builder.link(normal_tex->id, "output", material->id, "bump");
        EntryBuilder::set_float(material, "bumpHeight", normal_bump_scale);
      } else {
        builder.link(normal_tex->id, "output", material->id, "normal");
        EntryBuilder::set_float(material, "normalScale", normal_scale);
      }
    }
  }
  double coat_normal_scale = 1.0;
  bool coat_normal_is_bump = false;
  double coat_normal_bump_scale = 1.0;
  if (names.coat_normal) {
    if (Item* coat_normal_tex = builder.texture_input(
            shader, names.coat_normal, false, &coat_normal_scale, material_name,
            true, &coat_normal_is_bump, &coat_normal_bump_scale)) {
      if (coat_normal_is_bump) {
        builder.link(coat_normal_tex->id, "output", material->id,
                     "coatingBump");
        EntryBuilder::set_float(material, "coatingBumpHeight",
                                coat_normal_bump_scale);
      } else {
        builder.link(coat_normal_tex->id, "output", material->id,
                     "coatingNormal");
        EntryBuilder::set_float(material, "coatingNormalScale",
                                coat_normal_scale);
      }
    }
  }

  std::vector<std::string> scalar_inputs;
  for (const char* name : {names.base, names.metalness, names.ior,
                           names.transmission, names.transmission_color,
                           names.transmission_depth, names.sheen,
                           names.sheen_color, names.sheen_roughness,
                           names.coat, names.coat_color, names.coat_roughness,
                           names.coat_ior, names.diffuse_roughness,
                           names.dispersion_scale, names.dispersion_abbe,
                           names.specular_color, names.specular_workflow,
                           names.sheen_tint, names.specular_tint,
                           names.coat_gloss}) {
    if (name) scalar_inputs.emplace_back(name);
  }
  if (transmission > 1e-6) {
    if (names.attenuation_color) {
      scalar_inputs.emplace_back(names.attenuation_color);
    }
    if (names.attenuation_distance) {
      scalar_inputs.emplace_back(names.attenuation_distance);
    }
  }
  report_unfolded_inputs(shader, scalar_inputs, material_name, category,
                         &report);

  report_unfolded_emission(shader, category, emission_inputs, material_name,
                           &report);

  report_surface_unsupported(shader, category, material_name, &report);
  (void)err;
  *entry = builder.take();
  return true;
}

// Maps one standard_surface shader. Returns false only when the entry could
// not be built at all (no material root); all channel approximations are
// recorded instead of failing the whole document.
bool map_standard_surface(const mx::NodePtr& shader,
                          const std::string& material_name,
                          const std::string& source_file,
                          const std::string& source_dir,
                          LibraryEntry* entry, std::string* err) {
  Report report;
  LibraryEntry base;
  base.id = entry->id;
  base.name = material_name;
  base.source_file = source_file;
  base.source_graph = node_name(shader);
  base.source_graph_name = material_name;
  base.source_root_type = shader ? shader->getCategory() : "material";
  EntryBuilder builder(base, source_dir, &report);
  Item* material = builder.root();
  set_model(material, "Specular");

  if (!shader || shader->getCategory() != "standard_surface") {
    set_model(material, "Diffuse");
    EntryBuilder::set_color(material, "albedo", {0.5, 0.5, 0.5});
    EntryBuilder::set_float(material, "roughness", 0.5);
    report.unsupported_feature(
        material_name, "surfaceshader",
        "surface shader '" + (shader ? shader->getCategory() : std::string("none")) +
            "' is outside the standard_surface slice; neutral diffuse fallback");
    *entry = builder.take();
    return true;
  }

  const double base_weight = scalar_input(shader, "base", kDefaultBase);
  Vec3 base_color = color_input(shader, "base_color", kDefaultBaseColor);
  const double metalness = clamp01(scalar_input(shader, "metalness", 0.0));
  const double specular = clamp01(scalar_input(shader, "specular", 1.0));
  const Vec3 specular_color =
      color_input(shader, "specular_color", kDefaultWhite);
  const double specular_roughness =
      clamp01(scalar_input(shader, "specular_roughness", 0.2));
  const double ior = scalar_input(shader, "specular_IOR", 1.5);
  const double transmission = clamp01(scalar_input(shader, "transmission", 0.0));
  const Vec3 transmission_color =
      color_input(shader, "transmission_color", kDefaultWhite);
  const double transmission_depth =
      std::max(0.0, scalar_input(shader, "transmission_depth", 0.0));
  const double extra_roughness =
      scalar_input(shader, "transmission_extra_roughness", 0.0);
  const double sheen = clamp01(scalar_input(shader, "sheen", 0.0));
  const Vec3 sheen_color = color_input(shader, "sheen_color", kDefaultWhite);
  const double sheen_roughness =
      clamp01(scalar_input(shader, "sheen_roughness", 0.3));
  const double coat = clamp01(scalar_input(shader, "coat", 0.0));
  const Vec3 coat_color = color_input(shader, "coat_color", kDefaultWhite);
  const double coat_roughness =
      clamp01(scalar_input(shader, "coat_roughness", 0.1));
  const double coat_ior = scalar_input(shader, "coat_IOR", 1.5);
  const double diffuse_roughness =
      clamp01(scalar_input(shader, "diffuse_roughness", 0.0));
  const double emission =
      std::max(0.0, scalar_input(shader, "emission", 0.0));
  const Vec3 emission_color =
      color_input(shader, "emission_color", kDefaultWhite);

  if (metalness >= 0.5) {
    set_model(material, "Metal");
  } else if (transmission > 1e-6 || specular > 1e-6) {
    set_model(material, "Specular");
  } else {
    set_model(material, "Diffuse");
  }
  if (metalness > 1e-3 && metalness < 0.5) {
    report.approximation(
        material_name, "standard_surface.metalness",
        "intermediate metalness " + std::to_string(metalness) +
            " is approximated as a dielectric (threshold 0.5 selects Metal)");
  }

  if (base_weight != 1.0) {
    if (has_connection(shader, "base")) {
      report.approximation(material_name, "standard_surface.base",
                           "linked base weight is not representable; ignored");
    } else {
      base_color = {base_color.x * base_weight, base_color.y * base_weight,
                    base_color.z * base_weight};
    }
  }

  Item* albedo_tex =
      builder.texture_input(shader, "base_color", true, nullptr, material_name);
  if (albedo_tex) {
    builder.link(albedo_tex->id, "output", material->id, "albedo");
  } else {
    EntryBuilder::set_color(material, "albedo", base_color);
  }

  Item* roughness_tex =
      builder.texture_input(shader, "specular_roughness", false, nullptr,
                            material_name);
  if (roughness_tex) {
    builder.link(roughness_tex->id, "output", material->id, "roughness");
  } else {
    double roughness = specular_roughness;
    if (std::fabs(extra_roughness) > 1e-9) {
      roughness = clamp01(roughness + extra_roughness);
      report.approximation(
          material_name, "standard_surface.transmission_extra_roughness",
          "extra transmission roughness is folded into the shared roughness");
    }
    EntryBuilder::set_float(material, "roughness", roughness);
  }

  Item* specular_tex =
      builder.texture_input(shader, "specular", false, nullptr, material_name);
  if (specular_tex) {
    builder.link(specular_tex->id, "output", material->id, "specular");
    report.approximation(
        material_name, "standard_surface.specular",
        "specular texture is sampled directly as dielectric F0; "
        "the standard-surface weight/colour scaling is approximated");
  } else {
    const double nd = std::max(1.0, std::min(4.0, ior));
    const double f0 = ((nd - 1.0) / (nd + 1.0));
    double weight = f0 * f0 * specular;
    if (specular_color.x < 0.999 || specular_color.y < 0.999 ||
        specular_color.z < 0.999) {
      const double tint = (specular_color.x + specular_color.y + specular_color.z) /
                          3.0;
      weight *= tint;
      report.approximation(
          material_name, "standard_surface.specular_color",
          "specular tint is folded into a scalar dielectric F0");
    }
    EntryBuilder::set_float(material, "specular", clamp01(weight));
  }

  EntryBuilder::set_float(material, "ior", std::max(1.0, std::min(4.0, ior)));
  EntryBuilder::set_float(material, "transmission", transmission);
  EntryBuilder::set_color(material, "transmissionColor", transmission_color);
  EntryBuilder::set_float(material, "transmissionDepth", transmission_depth);
  EntryBuilder::set_float(material, "sheen", sheen);
  EntryBuilder::set_color(material, "sheenColor", sheen_color);
  EntryBuilder::set_float(material, "sheenRoughness", sheen_roughness);
  EntryBuilder::set_float(material, "coat", coat);
  EntryBuilder::set_float(material, "coatRoughness", coat_roughness);
  EntryBuilder::set_float(material, "coatIor",
                          std::max(1.0, std::min(4.0, coat_ior)));
  const double coat_luma =
      (coat_color.x + coat_color.y + coat_color.z) / 3.0;
  if (coat > 0.0 && coat_luma < 0.999) {
    EntryBuilder::set_float(material, "coatDarkening", clamp01(1.0 - coat_luma));
    report.approximation(
        material_name, "standard_surface.coat_color",
        "coat tint is folded into coatDarkening");
  }
  if (diffuse_roughness > 1e-6) {
    EntryBuilder::set_string(material, "diffuseModel", "OrenNayar");
    report.approximation(
        material_name, "standard_surface.diffuse_roughness",
        "mapped to the OrenNayar diffuse model; roughness magnitude is not "
        "carried because tetopath's diffuse model has no separate parameter");
  }
  const bool emission_ok =
      emission_foldable(shader, {"emission", "emission_color"});
  if (emission > 1e-9 && emission_ok) {
    EntryBuilder::set_float(material, "emissionWeight", emission);
    EntryBuilder::set_color(material, "emissionColor", emission_color);
  }

  double normal_scale = 1.0;
  bool normal_is_bump = false;
  double normal_bump_scale = 1.0;
  if (Item* normal_tex = builder.texture_input(
          shader, "normal", false, &normal_scale, material_name, true,
          &normal_is_bump, &normal_bump_scale)) {
    if (normal_is_bump) {
      builder.link(normal_tex->id, "output", material->id, "bump");
      EntryBuilder::set_float(material, "bumpHeight", normal_bump_scale);
    } else {
      builder.link(normal_tex->id, "output", material->id, "normal");
      EntryBuilder::set_float(material, "normalScale", normal_scale);
    }
  }
  double coat_normal_scale = 1.0;
  bool coat_normal_is_bump = false;
  double coat_normal_bump_scale = 1.0;
  if (Item* coat_normal_tex = builder.texture_input(
          shader, "coat_normal", false, &coat_normal_scale, material_name, true,
          &coat_normal_is_bump, &coat_normal_bump_scale)) {
    if (coat_normal_is_bump) {
      builder.link(coat_normal_tex->id, "output", material->id, "coatingBump");
      EntryBuilder::set_float(material, "coatingBumpHeight",
                              coat_normal_bump_scale);
    } else {
      builder.link(coat_normal_tex->id, "output", material->id,
                   "coatingNormal");
      EntryBuilder::set_float(material, "coatingNormalScale",
                              coat_normal_scale);
    }
  }

  report_unfolded_inputs(
      shader,
      {"base", "metalness", "specular_IOR", "transmission",
       "transmission_color", "transmission_depth",
       "transmission_extra_roughness", "sheen", "sheen_color",
       "sheen_roughness", "coat", "coat_color", "coat_roughness", "coat_IOR",
       "diffuse_roughness", "specular_color"},
      material_name, "standard_surface", &report);

  report_unfolded_emission(shader, "standard_surface",
                           {"emission", "emission_color"}, material_name,
                           &report);

  report_unsupported_inputs(shader, material_name, &report);
  (void)err;
  *entry = builder.take();
  return true;
}

// One dispatch point for the supported surface families. Anything outside the
// slice still returns true from `map_standard_surface` with a reported neutral
// fallback, so a catalogue never silently drops a material.
bool map_surface_shader(const mx::NodePtr& shader,
                        const std::string& material_name,
                        const std::string& source_file,
                        const std::string& source_dir, LibraryEntry* entry,
                        std::string* err) {
  if (shader && supported_surface(shader->getCategory())) {
    return map_pbr_surface(shader, material_name, source_file, source_dir,
                           entry, err);
  }
  return map_standard_surface(shader, material_name, source_file, source_dir,
                              entry, err);
}

bool material_name_for(const mx::NodePtr& material, const mx::NodePtr& shader,
                       std::string* out) {
  if (!material) return false;
  std::string name = trim(material->getName());
  if (name.empty()) name = trim(shader ? shader->getName() : "");
  if (name.empty()) name = "Material";
  *out = name;
  return true;
}

mx::NodePtr surface_shader(const mx::NodePtr& material) {
  if (!material) return nullptr;
  mx::InputPtr input = material->getInput("surfaceshader");
  if (!input) return nullptr;
  return connected_node(input);
}

// Optional preview icon for the shader library (docs/design/33 "Icons").
// tetopath reads the first present spelling:
//   <surfacematerial icon="...">, thumbnail="...", or
//   <input name="icon" type="filename" value="...">
// A relative path resolves against the .mtlx document. A missing file is
// reported and the entry keeps no icon, so the app falls back to its rendered
// material ball instead of showing a broken image.
struct IconRef {
  std::string path;
  std::string raw;
  bool missing = false;
};

IconRef material_icon(const mx::NodePtr& material,
                      const std::string& source_dir) {
  if (!material) return {};
  std::string raw = trim(material->getAttribute("icon"));
  if (raw.empty()) raw = trim(material->getAttribute("thumbnail"));
  if (raw.empty()) {
    mx::InputPtr input = material->getInput("icon");
    if (input && !connected(input)) raw = trim(input->getValueString());
  }
  if (raw.empty()) return {};

  std::filesystem::path path(raw);
  if (path.is_relative())
    path = std::filesystem::path(source_dir) / path;
  path = path.lexically_normal();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec))
    return {"", raw, true};
  return {path.string(), raw, false};
}

void append_entry(MaterialLibrary* library, LibraryEntry entry,
                  std::set<std::string>* ids) {
  std::string base = entry.id;
  if (base.empty()) base = "materialx/" + entry.name;
  std::string id = base;
  for (int i = 2; ids->count(id); ++i) {
    id = base + " #" + std::to_string(i);
  }
  entry.id = id;
  ids->insert(id);
  library->entries.push_back(std::move(entry));
}

}  // namespace

bool import_materialx_text(const std::string& xml,
                           const std::string& source_path,
                           MaterialLibrary* out, std::string* err) {
  if (!out) return false;
  mx::DocumentPtr doc = mx::createDocument();
  // The search path and the catalog's source directory must be absolute:
  // flattenFilenames keeps the search path's own relativity, and a relative
  // result would then be resolved against the source directory a second time.
  std::filesystem::path source(source_path);
  std::filesystem::path source_parent = source.parent_path();
  if (source_parent.empty()) source_parent = ".";
  std::error_code path_error;
  const std::filesystem::path absolute_parent =
      std::filesystem::absolute(source_parent, path_error);
  if (!path_error) source_parent = absolute_parent;
  source_parent = source_parent.lexically_normal();
  try {
    mx::FileSearchPath search_path;
    search_path.append(mx::FilePath(source_parent.string()));
    mx::readFromXmlString(doc, xml, search_path);
    // Apply `fileprefix` (and any other filename resolver) at the element's
    // scope, and make existing files absolute under the document search path.
    // Without this, example documents that put `fileprefix="../../../Images/"`
    // on a nodegraph lose every texture path.
    mx::flattenFilenames(doc, search_path);
  } catch (const std::exception& e) {
    if (err) *err = std::string("MaterialX parse error: ") + e.what();
    return false;
  }

  const std::vector<mx::NodePtr> materials = doc->getMaterialNodes();
  if (materials.empty()) {
    if (err) *err = "MaterialX document has no material nodes";
    return false;
  }

  const std::string source_dir = source_parent.string();
  const std::string source_file =
      source.filename().empty() ? source_path : source.filename().string();
  const std::string prefix = file_stem(source_path);

  MaterialLibrary library;
  library.sources.push_back(
      {source_file, kMaterialXImporter, kMaterialXAssetMode});

  std::set<std::string> ids;
  size_t imported = 0;
  for (const mx::NodePtr& material : materials) {
    mx::NodePtr shader = surface_shader(material);
    std::string name;
    if (!material_name_for(material, shader, &name)) continue;
    LibraryEntry entry;
    entry.id = prefix + "/" + name;
    const IconRef icon = material_icon(material, source_dir);
    if (!map_surface_shader(shader, name, source_file, source_dir, &entry,
                            nullptr)) {
      continue;
    }
    // Preserve the native document/material identity on the instantiated
    // Material so resolve_material can compile and evaluate the MaterialX
    // graph per hit instead of only consuming the flattened catalog channels.
    for (Item& root : entry.items) {
      if (root.id != entry.root) continue;
      EntryBuilder::set_string(
          &root, "materialxDocument",
          (std::filesystem::path(source_dir) / source_file)
              .lexically_normal()
              .string());
      EntryBuilder::set_string(&root, "materialxMaterial",
                               material->getName());
      break;
    }
    // Slots on the material node itself (displacement, back surface) are
    // outside the surface-shader mapping and must still be reported.
    report_material_slots(material, &entry);
    if (!icon.path.empty()) entry.icon = icon.path;
    if (icon.missing)
      entry.unresolved_assets.push_back({name, "asset", icon.raw});
    append_entry(&library, std::move(entry), &ids);
    ++imported;
  }

  if (imported == 0) {
    if (err) *err = "MaterialX document produced no importable materials";
    return false;
  }

  // Re-parse the serialized catalog through the strict reader so the importer
  // cannot emit a shape the Library tab would later reject.
  MaterialLibrary checked;
  std::string serialized_error;
  if (!checked.parse_from_text(library.dump_to_text(), &serialized_error)) {
    if (err) *err = "MaterialX catalog validation failed: " + serialized_error;
    return false;
  }
  *out = std::move(checked);
  return true;
}

bool import_materialx_file(const std::string& path, MaterialLibrary* out,
                           std::string* err) {
  if (!out) return false;
  mx::DocumentPtr doc = mx::createDocument();
  try {
    mx::FileSearchPath search_path;
    std::filesystem::path p(path);
    std::filesystem::path parent = p.parent_path();
    if (parent.empty()) parent = ".";
    std::error_code path_error;
    const std::filesystem::path absolute_parent =
        std::filesystem::absolute(parent, path_error);
    if (!path_error) parent = absolute_parent;
    search_path.append(mx::FilePath(parent.lexically_normal().string()));
    mx::readFromXmlFile(doc, mx::FilePath(path), search_path);
    mx::flattenFilenames(doc, search_path);
  } catch (const std::exception& e) {
    if (err) *err = std::string("MaterialX read error: ") + e.what();
    return false;
  }

  // Reuse the text path for one implementation of mapping/validation. Writing
  // the document back to XML keeps includes already resolved by the reader.
  std::string xml;
  try {
    std::ostringstream stream;
    mx::writeToXmlStream(doc, stream);
    xml = stream.str();
  } catch (const std::exception& e) {
    if (err) *err = std::string("MaterialX serialization error: ") + e.what();
    return false;
  }
  return import_materialx_text(xml, path, out, err);
}

}  // namespace tetopath
