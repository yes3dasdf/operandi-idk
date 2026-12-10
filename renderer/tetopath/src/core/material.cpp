// tetopath — material resolution and the Phase 3 texture evaluator seam.
#include "tetopath/material.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "tetopath/plan.h"

#include "tetopath/layer.h"
#include "tetopath/osl_surface.h"

namespace tetopath {

namespace {

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

std::string lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool read_color(const Item& item, const std::string& ch, const std::string& owner,
                const Vec3& def, Vec3* out, std::string* err) {
  const Channel* c = item.find(ch);
  if (!c) {
    *out = def;
    return true;
  }
  switch (c->type) {
    case Channel::kColor:
    case Channel::kVec3:
      *out = c->v;
      return true;
    case Channel::kFloat:
    case Channel::kPercent:
      *out = {c->f, c->f, c->f};
      return true;
    case Channel::kInt:
      *out = {double(c->i), double(c->i), double(c->i)};
      return true;
    default:
      break;
  }
  if (err) {
    *err = owner + "." + ch + ": expected color/vec3/float, got a different channel type";
  }
  return false;
}

bool read_vec3(const Item& item, const std::string& ch, const std::string& owner,
               const Vec3& def, Vec3* out, std::string* err) {
  const Channel* c = item.find(ch);
  if (!c) {
    *out = def;
    return true;
  }
  switch (c->type) {
    case Channel::kColor:
    case Channel::kVec3:
      *out = c->v;
      return true;
    case Channel::kFloat:
    case Channel::kPercent:
      *out = {c->f, c->f, c->f};
      return true;
    case Channel::kInt:
      *out = {double(c->i), double(c->i), double(c->i)};
      return true;
    default:
      break;
  }
  if (err) {
    *err = owner + "." + ch + ": expected vec3/float, got a different channel type";
  }
  return false;
}

bool read_rotation(const Item& item, const std::string& owner, Vec3* degrees,
                   std::string* err) {
  const Channel* c = item.find("rotation");
  if (!c) {
    *degrees = {0, 0, 0};
    return true;
  }
  if (c->type == Channel::kColor || c->type == Channel::kVec3) {
    *degrees = c->v;
    return true;
  }
  // A scalar rotates around +Y, matching the "one angle" shorthand.
  if (c->type == Channel::kFloat || c->type == Channel::kPercent) {
    *degrees = {0, c->f, 0};
    return true;
  }
  if (c->type == Channel::kInt) {
    *degrees = {0, double(c->i), 0};
    return true;
  }
  if (err) *err = owner + ".rotation: expected vec3/float (degrees)";
  return false;
}

// ── deterministic noise core (mirrored formula-for-formula in MSL) ──────────
// PCG's public u32 mixer gives bit-identical lattice values on CPU and GPU.
// Value noise + fBm is tetopath's own family, not a transcription of the vendor's
// Procedural noise set (docs/architecture/06-texture-evals.md §2).

inline uint32_t pcg_hash(uint32_t v) {
  const uint32_t state = v * 747796405u + 2891336453u;
  const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}

inline float lattice_value(int x, int y, int z, uint32_t seed) {
  uint32_t h = pcg_hash(seed);
  h = pcg_hash(h ^ uint32_t(x));
  h = pcg_hash(h ^ uint32_t(y));
  h = pcg_hash(h ^ uint32_t(z));
  return float(h) * (1.0f / 4294967295.0f);
}

inline float quintic(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
inline float mixf(float a, float b, float t) { return a + (b - a) * t; }

float value_noise(float x, float y, float z, uint32_t seed) {
  const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
  const int ix = int(fx), iy = int(fy), iz = int(fz);
  const float tx = quintic(x - fx), ty = quintic(y - fy), tz = quintic(z - fz);
  const float c000 = lattice_value(ix, iy, iz, seed);
  const float c100 = lattice_value(ix + 1, iy, iz, seed);
  const float c010 = lattice_value(ix, iy + 1, iz, seed);
  const float c110 = lattice_value(ix + 1, iy + 1, iz, seed);
  const float c001 = lattice_value(ix, iy, iz + 1, seed);
  const float c101 = lattice_value(ix + 1, iy, iz + 1, seed);
  const float c011 = lattice_value(ix, iy + 1, iz + 1, seed);
  const float c111 = lattice_value(ix + 1, iy + 1, iz + 1, seed);
  const float c00 = mixf(c000, c100, tx);
  const float c10 = mixf(c010, c110, tx);
  const float c01 = mixf(c001, c101, tx);
  const float c11 = mixf(c011, c111, tx);
  return mixf(mixf(c00, c10, ty), mixf(c01, c11, ty), tz);
}

// Procedural BoxNoise3d: the same PCG lattice as kNoiseValue with linear (box)
// interpolation. The linear kernel is the whole distinction — it keeps the
// lattice values bit-identical to value noise while producing the creased,
// box-shaped field the family name describes. Reimplemented, not transcribed
// (docs/design/04-materials.md §TexNoise).
float box_noise(float x, float y, float z, uint32_t seed) {
  const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
  const int ix = int(fx), iy = int(fy), iz = int(fz);
  const float tx = x - fx, ty = y - fy, tz = z - fz;
  const float c000 = lattice_value(ix, iy, iz, seed);
  const float c100 = lattice_value(ix + 1, iy, iz, seed);
  const float c010 = lattice_value(ix, iy + 1, iz, seed);
  const float c110 = lattice_value(ix + 1, iy + 1, iz, seed);
  const float c001 = lattice_value(ix, iy, iz + 1, seed);
  const float c101 = lattice_value(ix + 1, iy, iz + 1, seed);
  const float c011 = lattice_value(ix, iy + 1, iz + 1, seed);
  const float c111 = lattice_value(ix + 1, iy + 1, iz + 1, seed);
  const float c00 = mixf(c000, c100, tx);
  const float c10 = mixf(c010, c110, tx);
  const float c01 = mixf(c001, c101, tx);
  const float c11 = mixf(c011, c111, tx);
  return mixf(mixf(c00, c10, ty), mixf(c01, c11, ty), tz);
}

// Procedural CellNoise3d: one hash value per integer cell, constant inside the cell
// (the standard cellnoise definition; the plan's "worley-style" note is not a
// contract). Octaves re-sample the cell at each frequency.
float cell_noise(float x, float y, float z, uint32_t seed) {
  return lattice_value(int(std::floor(x)), int(std::floor(y)),
                       int(std::floor(z)), seed);
}

inline float noise_kernel(int family, float x, float y, float z, uint32_t seed) {
  if (family == kNoiseFamilyBoxNoise3d) return box_noise(x, y, z, seed);
  if (family == kNoiseFamilyCellNoise3d) return cell_noise(x, y, z, seed);
  return value_noise(x, y, z, seed);
}

// One fBm loop for every family: the contract group's octaves/lacunarity/gain/
// seed slots are shared, and only the per-octave kernel changes.
float eval_noise_family(const PlanTexture& t, float x, float y, float z) {
  int octaves = t.octaves;
  if (octaves < 1) octaves = 1;
  if (octaves > 8) octaves = 8;
  const float lacunarity = float(t.lacunarity);
  const float gain = float(t.gain);
  const uint32_t seed = uint32_t(t.seed);
  const int family = t.noise_family;
  float sum = 0, norm = 0, amp = 1;
  for (int i = 0; i < octaves; ++i) {
    sum += noise_kernel(family, x, y, z, seed + uint32_t(i) * 1013u) * amp;
    norm += amp;
    amp *= gain;
    x *= lacunarity;
    y *= lacunarity;
    z *= lacunarity;
  }
  return norm > 0 ? sum / norm : 0;
}

double srgb_to_linear(double s) {
  if (s <= 0.04045) return s / 12.92;
  return std::pow((s + 0.055) / 1.055, 2.4);
}

int wrap_index(int i, int n, int wrap) {
  if (n <= 1) return 0;
  if (wrap == kWrapClamp) return std::max(0, std::min(n - 1, i));
  i %= n;
  return i < 0 ? i + n : i;
}

Vec3 sample_image(const PlanImage& image, double u, double v, int wrap) {
  if (image.width <= 0 || image.height <= 0 ||
      image.rgba.size() < size_t(image.width) * size_t(image.height) * 4)
    return {1, 0, 1};  // magenta: an unloaded image must be visible, not black
  const double x = u * double(image.width) - 0.5;
  const double y = v * double(image.height) - 0.5;
  const int x0 = int(std::floor(x));
  const int y0 = int(std::floor(y));
  const double fx = x - double(x0);
  const double fy = y - double(y0);
  auto texel = [&](int ix, int iy) -> Vec3 {
    const int px = wrap_index(ix, image.width, wrap);
    const int py = wrap_index(iy, image.height, wrap);
    const size_t i = (size_t(py) * size_t(image.width) + size_t(px)) * 4;
    return {double(image.rgba[i + 0]), double(image.rgba[i + 1]),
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

// q = Rz(rot.z) * Ry(rot.y) * Rx(rot.x) * (p * scale) + offset, exactly as
// documented and mirrored in the kernel.
Vec3 texture_space(const PlanTexture& t, const Vec3& p) {
  float x = float(p.x * t.scale.x);
  float y = float(p.y * t.scale.y);
  float z = float(p.z * t.scale.z);
  const float rx = float(t.rotation.x), ry = float(t.rotation.y), rz = float(t.rotation.z);
  float c = std::cos(rx), s = std::sin(rx);
  float ty = y * c - z * s, tz = y * s + z * c;
  y = ty;
  z = tz;
  c = std::cos(ry);
  s = std::sin(ry);
  float tx = x * c + z * s;
  tz = -x * s + z * c;
  x = tx;
  z = tz;
  c = std::cos(rz);
  s = std::sin(rz);
  tx = x * c - y * s;
  ty = x * s + y * c;
  x = tx;
  y = ty;
  return {x + float(t.offset.x), y + float(t.offset.y), z + float(t.offset.z)};
}

inline float scratch_hash(uint32_t v) {
  return float(pcg_hash(v)) * (1.0f / 4294967295.0f);
}

// TexScratches (docs/architecture/12 §2). Tetopath's own layered groove
// field: each layer is a set of jittered, slightly curved rows in texture
// space. `color_a` is the source's "Scratch color"; the output is that color
// where scratches cover the surface and black elsewhere, the convention the
// displacement chain expects. This is deliberately not a transcription of any
// vendor scratches node.
Vec3 eval_scratches_color(const PlanTexture& t, float px, float py) {
  const float rot = float(t.scratches_rotation);
  const float cr = std::cos(rot), sr = std::sin(rot);
  float x = px * cr + py * sr;
  float y = -px * sr + py * cr;

  int layers = t.scratches_layers;
  if (layers < 1) layers = 1;
  if (layers > 8) layers = 8;
  float freq = float(t.scratches_frequency);
  if (!(freq > 1e-4f)) freq = 1e-4f;
  float steps = float(t.scratches_steps);
  if (steps < 1e-3f) steps = 1e-3f;
  if (steps > 1.0f) steps = 1.0f;
  float curvature = float(t.scratches_curvature);
  const uint32_t seed = uint32_t(t.seed);

  float mask = 0.0f;
  for (int i = 0; i < layers; ++i) {
    const float fi = float(i);
    // Layer direction offset, matching the layer index in MSL.
    const float a = fi * 0.37f;
    const float ca = std::cos(a), sa = std::sin(a);
    const float lx = x * ca + y * sa;
    const float ly = -x * sa + y * ca;
    const float f = freq * (1.0f + fi * steps);
    const float yy = ly * f + fi * 0.618f;
    const float row = std::floor(yy);
    const float ry = yy - row;
    const uint32_t row_key =
        uint32_t(int(row) & 0x7fffffff) * 7919u + uint32_t(i) * 1013u;
    const float center = scratch_hash(seed + row_key);
    const float bend = curvature * (2.0f * scratch_hash(seed + row_key * 3u + 17u) - 1.0f);
    const float d = std::fabs(ry - (0.2f + 0.6f * center + 0.1f * bend));
    const float half_width = 0.03f;
    float line = (half_width - d) / (half_width * 0.5f);
    line = std::fmax(0.0f, std::fmin(1.0f, line));
    line = line * line * (3.0f - 2.0f * line);
    // Scratch segments break along the groove direction.
    const float seg = std::floor(lx * f * 3.0f);
    const uint32_t seg_key =
        uint32_t(int(seg) & 0x7fffffff) * 131u + uint32_t(i) * 3571u;
    if (scratch_hash(seed + seg_key) < 0.25f) line = 0.0f;
    mask += line;
  }
  mask = std::fmax(0.0f, std::fmin(1.0f, mask / float(layers)));
  return {float(t.color_a.x) * mask, float(t.color_a.y) * mask,
          float(t.color_a.z) * mask};
}

// ── auxiliary node resolution (TransformValue / UvwProj / FloatValue) ──────
// These nodes only exist to carry parameters into a texture or displacement
// node. Unlike the texture evaluator they are not mirrored in MSL: the host
// resolves them into the flat PlanTexture/PlanMaterial tables.

bool is_texture_type(const std::string& type) {
  return type == "TexConstant" || type == "TexChecker" || type == "TexNoise" ||
         type == "TexImage" || type == "TexScratches";
}

bool channel_number(const Item& item, const std::string& ch, double* out) {
  const Channel* c = item.find(ch);
  if (!c) return false;
  if (c->type == Channel::kFloat || c->type == Channel::kPercent) {
    *out = c->f;
    return true;
  }
  if (c->type == Channel::kInt) {
    *out = double(c->i);
    return true;
  }
  return false;
}

bool resolve_scalar_node(const Scene& scene, const Item& node, double* out,
                         std::string* err, int depth);

bool resolve_float_input(const Scene& scene, const Item& node,
                         const std::string& ch, double def, double* out,
                         std::string* err, int depth = 0) {
  const std::string where = node.type + " '" + node.name + "'." + ch;
  if (const Link* l = scene.link_into({node.id, ch})) {
    const Item* src = scene.get(l->from.id);
    if (!src) {
      if (err) *err = where + ": link source does not exist";
      return false;
    }
    if (l->from.ch != "output") {
      if (err) *err = where + ": parameter links must come from 'output'";
      return false;
    }
    return resolve_scalar_node(scene, *src, out, err, depth + 1);
  }
  const Channel* c = node.find(ch);
  if (!c) {
    *out = def;
    return true;
  }
  if (c->type == Channel::kFloat || c->type == Channel::kPercent) {
    *out = c->f;
    return true;
  }
  if (c->type == Channel::kInt) {
    *out = double(c->i);
    return true;
  }
  if (err) *err = where + ": expected a numeric channel";
  return false;
}

// F8a scalar graph lowering (docs/design/65 §F8a). Value and Density are scalar
// sources; the math nodes fold at plan time. A pattern-valued input stays a
// loud refusal until F8b wires the pattern transport table, so a math node can
// never silently read an unlinked fallback. Depth is the cycle guard: links are
// cycle-checked by the editor, but a hand-written scene is still data.
bool is_scalar_math_type(const std::string& type) {
  return type == "Add" || type == "Subtract" || type == "Multiply" ||
         type == "Divide" || type == "Maximum" || type == "Minimum" ||
         type == "Mix";
}

bool resolve_scalar_node(const Scene& scene, const Item& node, double* out,
                         std::string* err, int depth) {
  const std::string where = node.type + " '" + node.name + "'";
  if (depth > 32) {
    if (err) *err = where + ": scalar graph is deeper than 32 links";
    return false;
  }
  if (node.type == "Value" || node.type == "Density") {
    if (!channel_number(node, "value", out)) {
      if (err) *err = where + " has no numeric 'value'";
      return false;
    }
    return true;
  }
  if (node.type == "FloatValue") {
    if (!channel_number(node, "value", out)) {
      if (err) *err = where + " has no numeric 'value'";
      return false;
    }
    return true;
  }
  if (node.type == "TexConstant") {
    const Channel* c = node.find("value");
    if (c && (c->type == Channel::kColor || c->type == Channel::kVec3)) {
      *out = c->v.x;
      return true;
    }
    if (c && channel_number(node, "value", out)) return true;
    if (err) *err = where + " has no numeric 'value'";
    return false;
  }
  if (node.type == "Relay") {
    return resolve_float_input(scene, node, "input", 0.0, out, err,
                               depth + 1);
  }
  if (is_scalar_math_type(node.type)) {
    double a = 0.0;
    double b = 0.0;
    if (!resolve_float_input(scene, node, "a", 0.0, &a, err, depth + 1))
      return false;
    if (!resolve_float_input(scene, node, "b", 0.0, &b, err, depth + 1))
      return false;
    if (node.type == "Mix") {
      double factor = 0.5;
      if (!resolve_float_input(scene, node, "factor", 0.5, &factor, err,
                               depth + 1))
        return false;
      *out = a + (b - a) * factor;
      return true;
    }
    if (node.type == "Add") {
      *out = a + b;
    } else if (node.type == "Subtract") {
      *out = a - b;
    } else if (node.type == "Multiply") {
      *out = a * b;
    } else if (node.type == "Divide") {
      *out = a / b;
    } else if (node.type == "Maximum") {
      *out = a > b ? a : b;
    } else {
      *out = a < b ? a : b;  // Minimum
    }
    return true;
  }
  if (err) {
    *err = where + ": scalar links accept FloatValue, TexConstant, Value, "
                   "Density, Relay or a math node, got '" + node.type + "'";
  }
  return false;
}

bool resolve_texture(const Scene& scene, const Item& material,
                     const Link& link, const std::string& target, PlanTexture* tex,
                     std::string* err,
                     const std::string& owner_kind = "material") {
  const std::string owner =
      owner_kind + " '" + material.name + "." + target + "'";
  const Item* node = scene.get(link.from.id);
  if (!node) {
    if (err) *err = owner + ": link source item " + std::to_string(link.from.id) + " does not exist";
    return false;
  }
  if (link.from.ch != "output") {
    if (err) *err = owner + ": texture links must come from the node's 'output' channel";
    return false;
  }
  // Phase 3 texture parameters are inline. The TexScratches slice adds four
  // real parameter inputs (constant color, scalar FloatValue links, a
  // TransformValue and a UvwProj); every other nested link stays a loud plan
  // error instead of silently reading the unlinked fallback.
  for (const auto& nested : scene.links) {
    if (nested.to.id != node->id) continue;
    const std::string& ch = nested.to.ch;
    const bool allowed =
        node->type == "TexScratches" &&
        (ch == "texture" || ch == "frequency" || ch == "steps" ||
         ch == "transform" || ch == "projection");
    if (!allowed) {
      if (err) {
        *err = owner + ": texture parameter '" + ch + "' is linked; nested " +
               "texture inputs are not supported for this node";
      }
      return false;
    }
  }

  const std::string tex_owner = node->type + " '" + node->name + "'";
  auto read_transform = [&]() -> bool {
    if (!read_vec3(*node, "scale", tex_owner, {1, 1, 1}, &tex->scale, err))
      return false;
    if (!read_vec3(*node, "offset", tex_owner, {0, 0, 0}, &tex->offset, err))
      return false;
    Vec3 degrees{0, 0, 0};
    if (!read_rotation(*node, tex_owner, &degrees, err)) return false;
    tex->rotation = degrees * (M_PI / 180.0);
    if (const Link* l = scene.link_into({node->id, "transform"})) {
      const Item* xf = scene.get(l->from.id);
      if (!xf) {
        if (err) *err = tex_owner + ".transform: link source does not exist";
        return false;
      }
      if (xf->type != "TransformValue") {
        if (err) {
          *err = tex_owner + ".transform: link source must be a TransformValue, got '" +
                 xf->type + "'";
        }
        return false;
      }
      if (l->from.ch != "output") {
        if (err) *err = tex_owner + ".transform: link must come from 'output'";
        return false;
      }
      if (!read_vec3(*xf, "scale", "TransformValue '" + xf->name + "'",
                     {1, 1, 1}, &tex->scale, err))
        return false;
      if (!read_vec3(*xf, "translation", "TransformValue '" + xf->name + "'",
                     {0, 0, 0}, &tex->offset, err))
        return false;
      Vec3 xf_degrees{0, 0, 0};
      if (!read_rotation(*xf, "TransformValue '" + xf->name + "'", &xf_degrees,
                         err))
        return false;
      const std::string order = lower(scene.eval_string(*xf, "order", "XYZ"));
      const bool rotated = xf_degrees.x != 0.0 || xf_degrees.y != 0.0 ||
                           xf_degrees.z != 0.0;
      if (rotated && order != "xyz") {
        if (err) {
          *err = tex_owner + ".transform: rotation order '" + order +
                 "' is not supported (tetopath uses XYZ); the linked "
                 "TransformValue must use XYZ or an identity rotation";
        }
        return false;
      }
      tex->rotation = xf_degrees * (M_PI / 180.0);
    }
    return true;
  };
  auto read_projection = [&](int def) -> bool {
    if (const Link* l = scene.link_into({node->id, "projection"})) {
      const Item* proj = scene.get(l->from.id);
      if (!proj) {
        if (err) *err = tex_owner + ".projection: link source does not exist";
        return false;
      }
      if (proj->type != "UvwProj") {
        if (err) {
          *err = tex_owner + ".projection: link source must be a UvwProj, got '" +
                 proj->type + "'";
        }
        return false;
      }
      if (l->from.ch != "output") {
        if (err) *err = tex_owner + ".projection: link must come from 'output'";
        return false;
      }
      const long long uv_set = scene.eval_int(*proj, "uvSet", 1);
      if (uv_set != 1) {
        if (err) {
          *err = tex_owner + ".projection: UV set " + std::to_string(uv_set) +
                 " is not supported (tetopath meshes carry one UV set)";
        }
        return false;
      }
      tex->uv_set = int(uv_set);
      tex->projection = kProjectionUV;
      return true;
    }
    const std::string p = lower(scene.eval_string(
        *node, "projection", def == kProjectionUV ? "UV" : "Object"));
    if (p == "object") {
      tex->projection = kProjectionObject;
      return true;
    }
    if (p == "uv") {
      tex->projection = kProjectionUV;
      return true;
    }
    if (err)
      *err = tex_owner + ".projection: '" +
             scene.eval_string(*node, "projection", "") +
             "' is unsupported (expected Object or UV)";
    return false;
  };

  if (node->type == "TexConstant") {
    tex->kind = kTextureConstant;
    tex->color_a = {1, 1, 1};
    if (!read_color(*node, "value", tex_owner, {1, 1, 1}, &tex->color_a, err))
      return false;
    return true;
  }

  if (node->type == "TexImage") {
    tex->kind = kTextureImage;
    tex->image_path = scene.eval_string(*node, "file", "");
    if (tex->image_path.empty()) {
      if (err) *err = tex_owner + ".file: expected an image path";
      return false;
    }
    if (!read_transform()) return false;
    if (!read_projection(kProjectionUV)) return false;
    const std::string wrap =
        lower(scene.eval_string(*node, "wrap", "Repeat"));
    if (wrap == "repeat") {
      tex->wrap = kWrapRepeat;
    } else if (wrap == "clamp") {
      tex->wrap = kWrapClamp;
    } else {
      if (err)
        *err = tex_owner + ".wrap: '" +
               scene.eval_string(*node, "wrap", "") +
               "' is unsupported (expected Repeat or Clamp)";
      return false;
    }
    const std::string cs =
        lower(scene.eval_string(*node, "colorSpace", "sRGB"));
    if (cs == "srgb") {
      tex->color_space = kColorSpaceSRGB;
    } else if (cs == "linear") {
      tex->color_space = kColorSpaceLinear;
    } else {
      if (err)
        *err = tex_owner + ".colorSpace: '" +
               scene.eval_string(*node, "colorSpace", "") +
               "' is unsupported (expected sRGB or Linear)";
      return false;
    }
    return true;
  }

  if (node->type == "TexChecker" || node->type == "TexNoise") {
    const bool noise = node->type == "TexNoise";
    tex->kind = noise ? kTextureNoise : kTextureChecker;
    const Vec3 def_a = noise ? Vec3{0, 0, 0} : Vec3{1, 1, 1};
    const Vec3 def_b = noise ? Vec3{1, 1, 1} : Vec3{0, 0, 0};
    if (!read_color(*node, "colorA", tex_owner, def_a, &tex->color_a, err))
      return false;
    if (!read_color(*node, "colorB", tex_owner, def_b, &tex->color_b, err))
      return false;

    if (noise) {
      const std::string noise_name =
          lower(scene.eval_string(*node, "noiseType", "Value"));
      // `kNoiseFamilies` (material.h) is the single name→group+family table, so
      // a name can never silently fall through to `Value`. `fitted` is the
      // honest capability gate: only a family whose math is implemented may
      // build (plan.md §3 and §5).
      const NoiseFamilySpec* spec = nullptr;
      for (const NoiseFamilySpec& candidate : kNoiseFamilies) {
        if (noise_name == candidate.name) {
          spec = &candidate;
          break;
        }
      }
      if (!spec) {
        if (err) {
          *err = tex_owner + ".noiseType: '" +
                 scene.eval_string(*node, "noiseType", "") + "' is " +
                 "unsupported (docs/design/04-materials.md §TexNoise)";
        }
        return false;
      }
      if (!spec->fitted) {
        if (err) {
          *err = tex_owner + ".noiseType: '" +
                 scene.eval_string(*node, "noiseType", "") +
                 "' is recognized but not fitted yet "
                 "(docs/design/04-materials.md §TexNoise)";
        }
        return false;
      }
      if (scene.eval_bool(*node, "cyclic", false)) {
        if (err) {
          *err = tex_owner +
                 ".cyclic: recognized but not implemented for this family";
        }
        return false;
      }
      tex->noise_type = spec->group;
      tex->noise_family = spec->family;
      const long long octaves = scene.eval_int(*node, "octaves", 4);
      if (octaves < 1 || octaves > 8) {
        if (err) *err = tex_owner + ".octaves: expected 1..8";
        return false;
      }
      tex->octaves = int(octaves);
      const double lacunarity = scene.eval_float(*node, "lacunarity", 2.0);
      if (!(lacunarity > 0.0)) {
        if (err) *err = tex_owner + ".lacunarity: expected a positive value";
        return false;
      }
      const double gain = scene.eval_float(*node, "gain", 0.5);
      if (gain < 0.0 || gain > 1.0) {
        if (err) *err = tex_owner + ".gain: expected 0..1";
        return false;
      }
      tex->lacunarity = lacunarity;
      tex->gain = gain;
      tex->seed = int(scene.eval_int(*node, "seed", 0));
    }

    if (!read_transform()) return false;
    return read_projection(kProjectionObject);
  }

  if (node->type == "TexScratches") {
    tex->kind = kTextureScratches;
    tex->color_a = {1, 1, 1};
    if (const Link* l = scene.link_into({node->id, "texture"})) {
      const Item* base = scene.get(l->from.id);
      if (!base) {
        if (err) *err = tex_owner + ".texture: link source does not exist";
        return false;
      }
      if (l->from.ch != "output") {
        if (err) *err = tex_owner + ".texture: link must come from 'output'";
        return false;
      }
      if (base->type != "TexConstant") {
        if (err) {
          *err = tex_owner + ".texture: only a constant color texture is "
                 "supported as the base color (got '" + base->type + "')";
        }
        return false;
      }
      if (!read_color(*base, "value", "TexConstant '" + base->name + "'",
                      {1, 1, 1}, &tex->color_a, err))
        return false;
    } else if (!read_color(*node, "texture", tex_owner, {1, 1, 1},
                           &tex->color_a, err)) {
      return false;
    }
    if (!read_transform()) return false;
    if (!read_projection(kProjectionUV)) return false;

    double frequency = 0.5, steps = 0.25, curvature = 0.1, rotation = 0.0;
    if (!resolve_float_input(scene, *node, "frequency", 0.5, &frequency, err))
      return false;
    if (!resolve_float_input(scene, *node, "steps", 0.25, &steps, err))
      return false;
    if (!resolve_float_input(scene, *node, "curvature", 0.1, &curvature, err))
      return false;
    if (!resolve_float_input(scene, *node, "patternRotation", 0.0, &rotation,
                             err))
      return false;
    if (!(frequency > 0.0)) {
      if (err) *err = tex_owner + ".frequency: expected a positive value";
      return false;
    }
    if (!(steps > 0.0) || steps > 1.0) {
      if (err) *err = tex_owner + ".steps: expected a value in (0, 1]";
      return false;
    }
    const long long layers = scene.eval_int(*node, "layers", 4);
    if (layers < 1 || layers > 8) {
      if (err) *err = tex_owner + ".layers: expected 1..8";
      return false;
    }
    tex->scratches_layers = int(layers);
    tex->scratches_frequency = frequency;
    tex->scratches_steps = steps;
    tex->scratches_curvature = std::max(0.0, std::min(1.0, curvature));
    tex->scratches_rotation = rotation * (M_PI / 180.0);
    tex->seed = int(scene.eval_int(*node, "seed", 0));
    return true;
  }

  if (err) {
    *err = owner + ": unsupported texture node type '" + node->type +
           "' (supports TexConstant, TexChecker, TexNoise, TexImage, and "
           "TexScratches)";
  }
  return false;
}

// Phase B3 detail maps (docs/design/19 §3). They are tangent-space data, so a
// non-constant texture must be UV-projected: there is no object/world normal
// space in this slice. Data textures are sampled linearly; an authored sRGB
// flag is not meaningful for a height or normal value and would otherwise
// gamma-decode the map.
bool resolve_detail_texture(const Scene& scene, const Item& material,
                            const std::string& channel, PlanTexture* tex,
                            std::string* err) {
  *tex = PlanTexture{};
  const Link* l = scene.link_into({material.id, channel});
  if (!l) return true;
  if (!resolve_texture(scene, material, *l, channel, tex, err)) return false;
  if (tex->kind != kTextureConstant && tex->projection != kProjectionUV) {
    if (err) {
      *err = "Material '" + material.name + "'." + channel +
             ": a bump/normal map must use a UV projection (tangent-space "
             "only; object/world normal spaces are not implemented)";
    }
    return false;
  }
  tex->color_space = kColorSpaceLinear;
  return true;
}

// Tangent frame for one mesh hit, from the triangle's UV derivatives. `n` is
// the shading normal the frame is orthonormalized against. The returned
// lengths are |dP/du| and |dP/dv| so a height derivative in UV units can be
// converted to a surface-space gradient.
bool detail_tangent_frame(const Tri& tri, const Vec3& n, Vec3* t_out,
                          Vec3* b_out, double* len_u, double* len_v) {
  const Vec3 e1 = tri.v1 - tri.v0;
  const Vec3 e2 = tri.v2 - tri.v0;
  const Vec2 d1 = tri.uv1 - tri.uv0;
  const Vec2 d2 = tri.uv2 - tri.uv0;
  const double det = d1.x * d2.y - d2.x * d1.y;
  if (std::fabs(det) < 1e-12) return false;
  const Vec3 t = (e1 * d2.y - e2 * d1.y) * (1.0 / det);
  const Vec3 b = (e2 * d1.x - e1 * d2.x) * (1.0 / det);
  const double lu = t.len();
  const double lv = b.len();
  if (!(lu > 1e-12) || !(lv > 1e-12)) return false;
  Vec3 tn = t - n * n.dot(t);
  Vec3 bn = b - n * n.dot(b);
  const double tn_len = tn.len();
  const double bn_len = bn.len();
  if (!(tn_len > 1e-12) || !(bn_len > 1e-12)) return false;
  *t_out = tn * (1.0 / tn_len);
  *b_out = bn * (1.0 / bn_len);
  *len_u = lu;
  *len_v = lv;
  return true;
}

// UV step for the finite-difference height gradient: half a texel for image
// maps, a fixed fraction of UV space for procedurals. Mirrored in MSL.
double detail_epsilon(const PlanTexture& tex, const std::vector<PlanImage>* images) {
  if (tex.kind == kTextureImage && images && tex.image >= 0 &&
      tex.image < int(images->size())) {
    const PlanImage& image = (*images)[size_t(tex.image)];
    const int longest = std::max(image.width, image.height);
    if (longest > 0) return 0.5 / double(longest);
  }
  return 1.0 / 1024.0;
}

}  // namespace

const char* material_model_name(MaterialModel model) {
  switch (model) {
    case kMaterialDiffuse: return "Diffuse";
    case kMaterialMetal: return "Metal";
    case kMaterialSpecular: return "Specular";
  }
  return "Diffuse";
}

namespace {

// One compiled MaterialX program per (document, material). Programs are
// immutable and shared between plan materials, so resolving the same catalog
// entry for many shapes parses the document once per process.
std::shared_ptr<const ShaderProgram> compiled_materialx_program(
    const std::string& document, const std::string& material_name,
    std::string* err) {
  static std::mutex mutex;
  static std::map<std::string, std::shared_ptr<const ShaderProgram>> cache;
  const std::string key = document + "\n" + material_name;
  {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
  }
  auto program = std::make_shared<ShaderProgram>();
  std::string compile_error;
  if (!compile_materialx_shader_file(document, material_name, program.get(),
                                     &compile_error)) {
    if (err) *err = compile_error;
    return nullptr;
  }
  std::shared_ptr<const ShaderProgram> shared = std::move(program);
  {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = cache.emplace(key, shared).first;
    return it->second;
  }
}

}  // namespace

bool resolve_layer_texture_link(const Scene& scene, const Item& owner,
                                const Link& link, const std::string& target,
                                PlanTexture* out, std::string* err) {
  if (!out) return false;
  return resolve_texture(scene, owner, link, target, out, err);
}

bool resolve_post_texture_link(const Scene& scene, const Item& owner,
                               const Link& link, const std::string& target,
                               PlanTexture* out, std::string* err) {
  if (!out) return false;
  return resolve_texture(scene, owner, link, target, out, err, "post layer");
}

bool resolve_material(const Scene& scene, const Item& item, PlanMaterial* out,
                      std::string* err) {
  if (item.type != "Material") {
    if (err) *err = "item '" + item.name + "' is not a Material";
    return false;
  }
  out->shader.reset();
  out->shader_image_slots.clear();
  out->metalness = 0.0;
  out->has_shader_normal = false;
  out->shader_normal = {0, 0, 0};
  out->layers.reset();
  out->osl_item = 0;
  out->osl.reset();
  out->osl_program = -1;
  // N3 opacity v1 defaults stay inert (`plan_material_visible` passes).
  out->opacity = 1.0;
  out->opacity_threshold = 0.5;
  if (const Channel* document = item.find("materialxDocument")) {
    if (document->type == Channel::kString && !document->s.empty()) {
      std::string material_name;
      if (const Channel* name = item.find("materialxMaterial")) {
        if (name->type == Channel::kString) material_name = name->s;
      }
      std::string compile_error;
      out->shader = compiled_materialx_program(document->s, material_name,
                                               &compile_error);
      if (!out->shader) {
        if (err) {
          *err = "Material '" + item.name + "': " + compile_error;
        }
        return false;
      }
    }
  }
  // OSL surface Stage A (docs/design/29 §8.1). `Material.osl` is one link into
  // an `OslShader` item; the two shading programs are mutually exclusive and
  // the plan rejects a mix instead of picking one.
  if (const Link* link = scene.link_into({item.id, "osl"})) {
    if (out->shader) {
      if (err) {
        *err = "Material '" + item.name +
               "': MaterialX and OSL surface programs are mutually exclusive";
      }
      return false;
    }
    const Item* source = scene.get(link->from.id);
    if (!source) {
      if (err) *err = "Material '" + item.name + ".osl': broken link";
      return false;
    }
    if (source->type != "OslShader") {
      if (err) {
        *err = "Material '" + item.name +
               ".osl': link source must be an OslShader item, got '" +
               source->type + "'";
      }
      return false;
    }
    if (link->from.ch != "output") {
      if (err) {
        *err = "Material '" + item.name +
               ".osl': link must come from the OslShader item's 'output' "
               "channel";
      }
      return false;
    }
    // `closure` is a valid OSL role (Stage B plan), but binding it to a
    // Material still needs the transport dispatch; the plan compile stage
    // refuses it by name (src/core/render.cpp). `pattern` is likewise a valid
    // program role but not a shading description, so the same stage refuses a
    // pattern link with a more specific message.
    const std::string role =
        lower(scene.eval_string(*source, "role", "surface"));
    if (role != "surface" && role != "closure" && role != "pattern") {
      if (err) {
        *err = "OslShader '" + source->name + "'.role: '" + role +
               "' is not implemented (supported roles: 'surface', "
               "'closure', 'pattern')";
      }
      return false;
    }
    out->osl_item = source->id;
  }
  const std::string model_s = lower(scene.eval_string(item, "model", "Diffuse"));
  if (model_s == "diffuse") {
    out->model = kMaterialDiffuse;
  } else if (model_s == "metal") {
    out->model = kMaterialMetal;
  } else if (model_s == "specular") {
    out->model = kMaterialSpecular;
  } else {
    if (err) {
      *err = "material '" + item.name + "': unknown model '" +
             scene.eval_string(item, "model", "Diffuse") +
             "' (supported: Diffuse, Metal, Specular)";
    }
    return false;
  }

  const std::string owner = "Material '" + item.name + "'";

  out->texture = PlanTexture{};
  if (const Link* l = scene.link_into({item.id, "albedo"})) {
    if (!resolve_texture(scene, item, *l, "albedo", &out->texture, err)) return false;
  } else if (!read_color(item, "albedo", "Material '" + item.name + "'", {0.8, 0.8, 0.8},
                         &out->albedo, err)) {
    return false;
  }

  out->roughness_texture = PlanTexture{};
  if (const Link* l = scene.link_into({item.id, "roughness"})) {
    if (!resolve_texture(scene, item, *l, "roughness", &out->roughness_texture, err))
      return false;
  } else {
    out->roughness = scene.eval_float(item, "roughness", 0.5);
  }

  out->specular_texture = PlanTexture{};
  if (const Link* l = scene.link_into({item.id, "specular"})) {
    if (!resolve_texture(scene, item, *l, "specular", &out->specular_texture, err))
      return false;
  } else {
    out->specular = scene.eval_float(item, "specular", 0.05);
  }

  // MaterialX metalness (0 = dielectric, 1 = metal). The plain plan path keeps
  // its Diffuse/Metal/Specular models for legacy scenes; a Specular material
  // with a nonzero metalness blends the metal F0 (albedo) into the dielectric
  // one inside the BRDF, matching the generated-shader path.
  out->metalness = scene.eval_float(item, "metalness", 0.0);
  if (out->metalness < 0.0) out->metalness = 0.0;
  if (out->metalness > 1.0) out->metalness = 1.0;
  // Specular Tint: a colour on the dielectric F0 (1,1,1 = neutral).
  Vec3 specular_color{1, 1, 1};
  if (!read_color(item, "specularColor", "Material '" + item.name + "'",
                  {1, 1, 1}, &specular_color, err)) {
    return false;
  }
  out->specular_color = {std::max(0.0, std::min(1.0, specular_color.x)),
                         std::max(0.0, std::min(1.0, specular_color.y)),
                         std::max(0.0, std::min(1.0, specular_color.z))};

  // Phase B3 bump/normal maps (docs/design/19 §3). Bump height is the source's
  // "height represented by a normalized 1.0" (docs/design/15 §3.2); a negative
  // value inverts the map, so it is not clamped. The coating layer has no
  // separate source height attribute, so it shares `bumpHeight` unless a
  // native `coatingBumpHeight` is authored.
  if (!resolve_detail_texture(scene, item, "bump", &out->bump_texture, err))
    return false;
  if (!resolve_detail_texture(scene, item, "normal", &out->normal_texture, err))
    return false;
  if (!resolve_detail_texture(scene, item, "coatingBump",
                              &out->coat_bump_texture, err))
    return false;
  if (!resolve_detail_texture(scene, item, "coatingNormal",
                              &out->coat_normal_texture, err))
    return false;
  out->bump_strength = scene.eval_float(item, "bumpHeight", 0.0);
  out->normal_scale = scene.eval_float(item, "normalScale", 1.0);
  out->coat_bump_strength =
      scene.eval_float(item, "coatingBumpHeight", out->bump_strength);
  out->coat_normal_scale = scene.eval_float(item, "coatingNormalScale", 1.0);
  if (!std::isfinite(out->bump_strength) ||
      !std::isfinite(out->coat_bump_strength) ||
      !std::isfinite(out->normal_scale) ||
      !std::isfinite(out->coat_normal_scale)) {
    if (err) *err = owner + ": bump/normal strengths and scales must be finite";
    return false;
  }

  // Phase H displacement (docs/architecture/12 §1). `displacement` is a node
  // input: either a Displacement wrapper (amount/zero/direction + texture) or
  // a texture with the amount/zero inline on the Material.
  //
  // Docs/design/38 §D5: `Scene::link_into` returns the first matching link, so
  // two chains wired into one displacement input would silently render the
  // first. Displacement mixing is not implemented; reject the ambiguity.
  int displacement_links = 0;
  for (const Link& link : scene.links) {
    if (link.to.id == item.id && link.to.ch == "displacement")
      ++displacement_links;
  }
  if (displacement_links > 1) {
    if (err) {
      *err = owner + ".displacement: more than one link; displacement mixing "
             "is not implemented, wire exactly one chain";
    }
    return false;
  }

  out->displacement_texture = PlanTexture{};
  out->displacement_amount = 0.0;
  out->displacement_zero = 0.0;
  out->displacement_direction = kDisplacementVertexNormal;
  out->displacement_uv_set = 1;
  out->displacement_lod = 0;
  out->displacement_filter = kDisplacementFilterNone;
  out->displacement_filter_radius = 0.0;
  out->displacement_system = kDisplacementSystemHigh;
  out->displacement_map_type = kDisplacementMapHeight;
  out->displacement_clamp = false;
  if (const Link* l = scene.link_into({item.id, "displacement"})) {
    const Item* src = scene.get(l->from.id);
    if (!src) {
      if (err) *err = owner + ".displacement: link source does not exist";
      return false;
    }
    if (l->from.ch != "output") {
      if (err) *err = owner + ".displacement: link must come from 'output'";
      return false;
    }
    if (src->type == "Displacement") {
      if (!resolve_float_input(scene, *src, "amount", 0.0,
                               &out->displacement_amount, err))
        return false;
      if (!resolve_float_input(scene, *src, "zero", 0.5,
                               &out->displacement_zero, err))
        return false;
      const std::string dir = lower(scene.eval_string(
          *src, "direction", "FollowVertexNormals"));
      if (dir == "followvertexnormals" || dir == "followvertexnormal") {
        out->displacement_direction = kDisplacementVertexNormal;
      } else if (dir == "followgeometricnormal" ||
                 dir == "followgeometricnormals") {
        out->displacement_direction = kDisplacementGeometricNormal;
      } else if (dir == "followsmoothednormal" ||
                 dir == "followsmoothednormals") {
        out->displacement_direction = kDisplacementSmoothedNormal;
      } else {
        if (err) {
          *err = "Displacement '" + src->name + "'.direction: '" +
                 scene.eval_string(*src, "direction", "") +
                 "' is unsupported (expected FollowVertexNormals, "
                 "FollowGeometricNormal, or FollowSmoothedNormal)";
        }
        return false;
      }

      // D2 — UV-set identity. The texture chain's UvwProj is checked by
      // resolve_texture; the displacement node can also name the set directly.
      const long long uv_set = scene.eval_int(*src, "uvSet", 1);
      if (uv_set != 1) {
        if (err) {
          *err = "Displacement '" + src->name + "'.uvSet: UV set " +
                 std::to_string(uv_set) +
                 " is not supported (tetopath meshes carry one UV set)";
        }
        return false;
      }
      out->displacement_uv_set = int(uv_set);

      // D3 — LOD/filter are sampling, not geometry. The LOD enum is closed;
      // an unrecognised authored value is a loud plan error.
      const long long lod = scene.eval_int(*src, "lod", 0);
      const bool valid_lod =
          lod == 0 || lod == 256 || lod == 512 || lod == 1024 ||
          lod == 2048 || lod == 4096 || lod == 8192 || lod == 16384;
      if (!valid_lod) {
        if (err) {
          *err = "Displacement '" + src->name + "'.lod: " +
                 std::to_string(lod) +
                 " is unsupported (expected 256, 512, 1024, 2048, 4096, "
                 "8192, 16384, or 0 for direct sampling)";
        }
        return false;
      }
      out->displacement_lod = int(lod);

      const std::string filter =
          lower(scene.eval_string(*src, "filter", "None"));
      if (filter.empty() || filter == "none" || filter == "off") {
        out->displacement_filter = kDisplacementFilterNone;
      } else if (filter == "gaussian") {
        out->displacement_filter = kDisplacementFilterGaussian;
      } else {
        if (err) {
          *err = "Displacement '" + src->name + "'.filter: '" +
                 scene.eval_string(*src, "filter", "") +
                 "' is unsupported (expected None or Gaussian)";
        }
        return false;
      }
      const double filter_radius =
          scene.eval_float(*src, "filterRadius", 0.0);
      if (!std::isfinite(filter_radius) || filter_radius < 0.0) {
        if (err) {
          *err = "Displacement '" + src->name +
                 "'.filterRadius: expected a non-negative pixel radius";
        }
        return false;
      }
      out->displacement_filter_radius = filter_radius;

      // D8 — name the displacement system. Only the high-quality path is
      // implemented; the source's legacy Normal path is image-only.
      const std::string system = lower(scene.eval_string(*src, "system", "High"));
      if (system.empty() || system == "high") {
        out->displacement_system = kDisplacementSystemHigh;
      } else if (system == "normal" || system == "legacy") {
        if (err) {
          *err = "Displacement '" + src->name + "'.system: '" +
                 scene.eval_string(*src, "system", "") +
                 "' is the legacy image-only displacement system, which "
                 "tetopath does not implement; use High (procedural height "
                 "fields with mesh UVs)";
        }
        return false;
      } else {
        if (err) {
          *err = "Displacement '" + src->name + "'.system: '" +
                 scene.eval_string(*src, "system", "") +
                 "' is unsupported (expected High)";
        }
        return false;
      }

      const std::string map_type =
          lower(scene.eval_string(*src, "mapType", "Height"));
      if (map_type.empty() || map_type == "height") {
        out->displacement_map_type = kDisplacementMapHeight;
      } else if (map_type == "vector") {
        if (err) {
          *err = "Displacement '" + src->name +
                 "'.mapType: vector displacement maps are not implemented "
                 "(height-field object-space only)";
        }
        return false;
      } else {
        if (err) {
          *err = "Displacement '" + src->name + "'.mapType: '" +
                 scene.eval_string(*src, "mapType", "") +
                 "' is unsupported (expected Height)";
        }
        return false;
      }
      out->displacement_clamp = scene.eval_bool(*src, "clamp", false);

      const Link* t = scene.link_into({src->id, "texture"});
      if (!t) {
        if (err) *err = "Displacement '" + src->name +
                        "'.texture: expected a texture link";
        return false;
      }
      if (!resolve_texture(scene, item, *t, "displacement",
                           &out->displacement_texture, err))
        return false;
    } else if (is_texture_type(src->type)) {
      if (!resolve_texture(scene, item, *l, "displacement",
                           &out->displacement_texture, err))
        return false;
      out->displacement_amount = scene.eval_float(item, "displacementAmount", 0.0);
      out->displacement_zero = scene.eval_float(item, "displacementZero", 0.0);
    } else {
      if (err) {
        *err = owner + ".displacement: source must be a Displacement node or a "
               "texture, got '" + src->type + "'";
      }
      return false;
    }
  }
  // The chain's projection selects the UV set; both sides must agree.
  out->displacement_uv_set = out->displacement_texture.uv_set;
  if (!std::isfinite(out->displacement_amount) ||
      !std::isfinite(out->displacement_zero)) {
    if (err) *err = owner + ".displacement: amount/zero must be finite";
    return false;
  }
  if (out->displacement_amount != 0.0) {
    if (out->displacement_texture.kind == kTextureNone) {
      if (err) *err = owner + ".displacementAmount: a displacement texture is required";
      return false;
    }
    if (out->displacement_texture.kind == kTextureImage) {
      if (err) {
        *err = owner + ".displacement: image displacement is not supported "
               "(plan images load after mesh construction; use a procedural "
               "texture)";
      }
      return false;
    }
  }

  // Phase H round edges (docs/architecture/12 §3). A RoundEdges node wins over
  // the inline radius; only tetopath's shading-only mode is accepted here.
  out->round_edges = 0.0;
  out->round_edges_roundness = 1.0;
  if (const Link* l = scene.link_into({item.id, "roundEdges"})) {
    const Item* src = scene.get(l->from.id);
    if (!src) {
      if (err) *err = owner + ".roundEdges: link source does not exist";
      return false;
    }
    if (src->type != "RoundEdges") {
      if (err) {
        *err = owner + ".roundEdges: source must be a RoundEdges node, got '" +
               src->type + "'";
      }
      return false;
    }
    if (l->from.ch != "output") {
      if (err) *err = owner + ".roundEdges: link must come from 'output'";
      return false;
    }
    const std::string mode = lower(scene.eval_string(*src, "mode", "Shading"));
    if (mode != "shading") {
      if (err) {
        *err = "RoundEdges '" + src->name + "'.mode: '" +
               scene.eval_string(*src, "mode", "") +
               "' is unsupported (tetopath implements shading-only rounding)";
      }
      return false;
    }
    if (!resolve_float_input(scene, *src, "radius", 0.0, &out->round_edges, err))
      return false;
    if (!resolve_float_input(scene, *src, "roundness", 1.0,
                             &out->round_edges_roundness, err))
      return false;
  } else {
    out->round_edges = scene.eval_float(item, "roundEdges", 0.0);
    out->round_edges_roundness = scene.eval_float(item, "roundEdgesRoundness", 1.0);
  }
  if (out->round_edges < 0.0) out->round_edges = 0.0;
  out->round_edges_roundness =
      std::max(0.0, std::min(1.0, out->round_edges_roundness));

  // N2 emission (docs/design/19 §4). `emissionWeight` is the native channel;
  // `emission` is accepted as the importer's older weight spelling. The
  // color is linear RGB and the weight is only a multiplier (no watt claim).
  out->emission_color = {0, 0, 0};
  out->emission_weight = 0.0;
  out->emission_two_sided = scene.eval_bool(item, "emissionTwoSided", false);
  {
    const double legacy = scene.eval_float(item, "emission", 0.0);
    const double weight = scene.eval_float(item, "emissionWeight", legacy);
    if (!std::isfinite(weight) || weight < 0.0) {
      if (err) *err = owner + ".emissionWeight: expected a finite value >= 0";
      return false;
    }
    Vec3 emission_color{1, 1, 1};
    if (!read_color(item, "emissionColor", owner, {1, 1, 1},
                    &emission_color, err)) {
      return false;
    }
    out->emission_color = {std::max(0.0, emission_color.x),
                           std::max(0.0, emission_color.y),
                           std::max(0.0, emission_color.z)};
    out->emission_weight = weight;
  }

  // Phase B1a transmission channels (docs/architecture/08 §1/§2). Inline
  // only: a link into any of them is a loud plan error, not a fallback.
  for (const char* ch : {"ior", "transmission", "transmissionColor",
                         "transmissionDepth", "fakeShadows", "dispersionMode",
                         "dispersion", "dispersionScale", "diffuseModel",
                         "diffuseRoughness", "sheen", "sheenColor",
                         "sheenRoughness", "coat",
                         "coatRoughness", "coatIor", "coatDarkening",
                         "bumpHeight", "normalScale", "coatingBumpHeight",
                         "coatingNormalScale", "emission", "emissionColor",
                         "emissionWeight", "emissionTwoSided", "opacity",
                         "opacityThreshold", "metalness", "specularColor"}) {
    if (scene.link_into({item.id, ch})) {
      if (err) {
        *err = owner + "." + ch + ": texture links into these channels " +
               "are not supported in this slice (inline values only)";
      }
      return false;
    }
  }

  // N3 opacity v1 (docs/design/19 §5). Constant alpha-tested coverage only:
  // the plan removes geometry below the cutoff instead of blending. Both
  // values are clamped so the plan and the Metal host compare one range.
  const double opacity = scene.eval_float(item, "opacity", 1.0);
  if (!std::isfinite(opacity)) {
    if (err) *err = owner + ".opacity: expected a finite value";
    return false;
  }
  out->opacity = std::max(0.0, std::min(1.0, opacity));
  const double opacity_threshold =
      scene.eval_float(item, "opacityThreshold", 0.5);
  if (!std::isfinite(opacity_threshold)) {
    if (err) *err = owner + ".opacityThreshold: expected a finite value";
    return false;
  }
  out->opacity_threshold = std::max(0.0, std::min(1.0, opacity_threshold));

  out->ior = scene.eval_float(item, "ior", 1.5);
  if (out->ior < 1.0) out->ior = 1.0;
  if (out->ior > 4.0) out->ior = 4.0;
  out->transmission = scene.eval_float(item, "transmission", 0.0);
  if (out->transmission < 0.0) out->transmission = 0.0;
  if (out->transmission > 1.0) out->transmission = 1.0;
  Vec3 tint{1, 1, 1};
  if (!read_color(item, "transmissionColor", owner, {1, 1, 1}, &tint, err))
    return false;
  out->transmission_color = {std::max(0.0, std::min(1.0, tint.x)),
                             std::max(0.0, std::min(1.0, tint.y)),
                             std::max(0.0, std::min(1.0, tint.z))};
  out->transmission_depth = scene.eval_float(item, "transmissionDepth", 0.0);
  if (out->transmission_depth < 0.0) out->transmission_depth = 0.0;
  out->fake_shadows = scene.eval_bool(item, "fakeShadows", false);

  // Phase B1b dispersion (docs/architecture/09 §1/§2). Inline only; the
  // mode resolves to a Cauchy pair here so the transport evaluates one
  // formula. The IOR channel keeps its meaning (n_d at the d-line) in both
  // dispersive modes.
  const std::string dispersion_mode =
      lower(scene.eval_string(item, "dispersionMode", "Off"));
  if (dispersion_mode == "off") {
    out->dispersion_mode = 0;
  } else if (dispersion_mode == "abbe") {
    out->dispersion_mode = 1;
  } else if (dispersion_mode == "cauchy") {
    out->dispersion_mode = 2;
  } else {
    if (err) {
      *err = owner + ".dispersionMode: '" +
             scene.eval_string(item, "dispersionMode", "Off") +
             "' is unsupported (expected Off, Abbe, or Cauchy)";
    }
    return false;
  }
  out->dispersion = scene.eval_float(item, "dispersion", 0.0);
  out->dispersion_scale = scene.eval_float(item, "dispersionScale", 1.0);
  if (out->dispersion_scale < 0.0) out->dispersion_scale = 0.0;
  if (out->dispersion_scale > 10.0) out->dispersion_scale = 10.0;

  // Phase B2a diffuse model (docs/architecture/10 §1). Inline-only enum
  // channel, like dispersionMode; unknown values fail the plan.
  const std::string diffuse_model =
      lower(scene.eval_string(item, "diffuseModel", "Lambert"));
  if (diffuse_model == "lambert") {
    out->diffuse_model = 0;
  } else if (diffuse_model == "orennayar") {
    out->diffuse_model = 1;
  } else {
    if (err) {
      *err = owner + ".diffuseModel: '" +
             scene.eval_string(item, "diffuseModel", "Lambert") +
             "' is unsupported (expected Lambert or OrenNayar)";
    }
    return false;
  }
  // Oren-Nayar's own roughness (docs/architecture/10 §4). Inline-only like
  // the model enum; -1 (the scene default) means "not authored" and keeps
  // the old fallback to the glossy roughness. A present value is clamped to
  // 0..1 so both backends receive one resolved plan value.
  const double diffuse_roughness =
      scene.eval_float(item, "diffuseRoughness", -1.0);
  if (!std::isfinite(diffuse_roughness)) {
    if (err) *err = owner + ".diffuseRoughness: expected a finite value";
    return false;
  }
  out->diffuse_roughness =
      diffuse_roughness < 0.0 ? -1.0 : std::min(1.0, diffuse_roughness);

  // Phase B2b sheen + coat layers (docs/architecture/11 §1). Inline-only;
  // every weight/scale is clamped to its documented range so both backends
  // receive a resolved plan value.
  const double sheen = scene.eval_float(item, "sheen", 0.0);
  out->sheen = std::max(0.0, std::min(1.0, sheen));
  Vec3 sheen_color{1, 1, 1};
  if (!read_color(item, "sheenColor", owner, {1, 1, 1}, &sheen_color, err))
    return false;
  out->sheen_color = {std::max(0.0, std::min(1.0, sheen_color.x)),
                      std::max(0.0, std::min(1.0, sheen_color.y)),
                      std::max(0.0, std::min(1.0, sheen_color.z))};
  const double sheen_roughness = scene.eval_float(item, "sheenRoughness", 0.5);
  out->sheen_roughness = std::max(0.0, std::min(1.0, sheen_roughness));
  const double coat = scene.eval_float(item, "coat", 0.0);
  out->coat = std::max(0.0, std::min(1.0, coat));
  const double coat_roughness = scene.eval_float(item, "coatRoughness", 0.1);
  out->coat_roughness = std::max(0.0, std::min(1.0, coat_roughness));
  const double coat_ior = scene.eval_float(item, "coatIor", 1.5);
  out->coat_ior = std::max(1.0, std::min(4.0, coat_ior));
  const double coat_darkening = scene.eval_float(item, "coatDarkening", 0.0);
  out->coat_darkening = std::max(0.0, std::min(1.0, coat_darkening));

  // Fraunhofer anchors (nm): d-line 587.56, F 486.13, C 656.27.
  const double kLambdaD = 587.56, kLambdaF = 486.13, kLambdaC = 656.27;
  const double nd = out->ior;
  double b = 0.0;
  if (out->dispersion_mode == 1) {
    const double v = out->dispersion;
    if (v < 1.0) out->dispersion = 1.0;
    if (v > 1000.0) out->dispersion = 1000.0;
    b = (nd - 1.0) /
        (out->dispersion * (1.0 / (kLambdaF * kLambdaF) -
                            1.0 / (kLambdaC * kLambdaC)));
  } else if (out->dispersion_mode == 2) {
    if (out->dispersion < 0.0) out->dispersion = 0.0;
    if (out->dispersion > 100000.0) out->dispersion = 100000.0;
    b = out->dispersion;
  }
  out->dispersion_b = b;
  out->dispersion_a = nd - b / (kLambdaD * kLambdaD);
  return true;
}

namespace {

bool apply_override_model(const Scene& scene, const Item& item,
                          const std::string& owner, PlanMaterial* out,
                          std::string* err) {
  if (!item.find("model")) return true;
  const std::string model_s = lower(scene.eval_string(item, "model", "Diffuse"));
  if (model_s == "diffuse") {
    out->model = kMaterialDiffuse;
  } else if (model_s == "metal") {
    out->model = kMaterialMetal;
  } else if (model_s == "specular") {
    out->model = kMaterialSpecular;
  } else {
    if (err) {
      *err = owner + ".model: unknown model '" +
             scene.eval_string(item, "model", "Diffuse") +
             "' (supported: Diffuse, Metal, Specular)";
    }
    return false;
  }
  return true;
}

// Resolve one MaterialOverride on top of an already-resolved base plan. Only
// channels authored on the override replace the inherited value; everything
// else passes through. The base link is mandatory and is resolved first, so a
// disabled override is an exact pass-through.
bool resolve_override_chain(const Scene& scene, const Item& item,
                            PlanMaterial* out, std::string* err, int depth) {
  if (depth > 32) {
    if (err) {
      *err = "MaterialOverride '" + item.name +
             "': chain is deeper than 32 levels (or contains a cycle)";
    }
    return false;
  }
  const std::string owner = "MaterialOverride '" + item.name + "'";

  const Link* base = scene.link_into({item.id, "material"});
  if (!base) {
    if (err) {
      *err = owner + ".material: expected a base Material or MaterialOverride " +
             "link (an override without a base has nothing to inherit)";
    }
    return false;
  }
  if (base->from.ch != "output") {
    if (err) {
      *err = owner + ".material: link must come from Material.output or " +
             "MaterialOverride.output";
    }
    return false;
  }
  const Item* src = scene.get(base->from.id);
  if (!src) {
    if (err) *err = owner + ".material: broken link";
    return false;
  }
  if (src->type != "Material" && src->type != "MaterialOverride" &&
      src->type != kShaderTreeRootType) {
    if (err) {
      *err = owner + ".material: link source must be a Material, " +
             "MaterialOverride, or ShaderTreeRoot, got '" + src->type + "'";
    }
    return false;
  }
  if (src->type == "Material") {
    if (!resolve_material(scene, *src, out, err)) return false;
  } else if (src->type == kShaderTreeRootType) {
    if (!compile_layer_tree(scene, *src, out, err)) return false;
  } else if (!resolve_override_chain(scene, *src, out, err, depth + 1)) {
    return false;
  }

  if (!scene.eval_bool(item, "enabled", true)) return true;

  if (!apply_override_model(scene, item, owner, out, err)) return false;

  // Albedo / roughness / specular: a texture link replaces the inherited
  // texture; an inline value replaces the inherited scalar and removes the
  // inherited texture so the base pattern does not leak through.
  if (const Link* l = scene.link_into({item.id, "albedo"})) {
    PlanTexture tex;
    if (!resolve_texture(scene, item, *l, "albedo", &tex, err)) return false;
    out->texture = tex;
  } else if (item.find("albedo")) {
    Vec3 albedo;
    if (!read_color(item, "albedo", owner, out->albedo, &albedo, err))
      return false;
    out->albedo = albedo;
    out->texture = PlanTexture{};
  }
  if (const Link* l = scene.link_into({item.id, "roughness"})) {
    PlanTexture tex;
    if (!resolve_texture(scene, item, *l, "roughness", &tex, err)) return false;
    out->roughness_texture = tex;
  } else if (item.find("roughness")) {
    out->roughness = scene.eval_float(item, "roughness", out->roughness);
    out->roughness_texture = PlanTexture{};
  }
  if (const Link* l = scene.link_into({item.id, "specular"})) {
    PlanTexture tex;
    if (!resolve_texture(scene, item, *l, "specular", &tex, err)) return false;
    out->specular_texture = tex;
  } else if (item.find("specular")) {
    out->specular = scene.eval_float(item, "specular", out->specular);
    out->specular_texture = PlanTexture{};
  }
  if (item.find("metalness")) {
    out->metalness =
        std::max(0.0, std::min(1.0, scene.eval_float(item, "metalness",
                                                     out->metalness)));
  }
  if (item.find("specularColor")) {
    Vec3 specular_color;
    if (!read_color(item, "specularColor", owner, out->specular_color,
                    &specular_color, err))
      return false;
    out->specular_color = {std::max(0.0, std::min(1.0, specular_color.x)),
                           std::max(0.0, std::min(1.0, specular_color.y)),
                           std::max(0.0, std::min(1.0, specular_color.z))};
  }

  // Round edges: a node link wins over the inline radius. Inherited values
  // stay when the override authors neither.
  bool round_authored = false;
  if (const Link* l = scene.link_into({item.id, "roundEdges"})) {
    const Item* round = scene.get(l->from.id);
    if (!round) {
      if (err) *err = owner + ".roundEdges: link source does not exist";
      return false;
    }
    if (round->type != "RoundEdges") {
      if (err) {
        *err = owner + ".roundEdges: source must be a RoundEdges node, got '" +
               round->type + "'";
      }
      return false;
    }
    if (l->from.ch != "output") {
      if (err) *err = owner + ".roundEdges: link must come from 'output'";
      return false;
    }
    const std::string mode = lower(scene.eval_string(*round, "mode", "Shading"));
    if (mode != "shading") {
      if (err) {
        *err = "RoundEdges '" + round->name + "'.mode: '" +
               scene.eval_string(*round, "mode", "") +
               "' is unsupported (tetopath implements shading-only rounding)";
      }
      return false;
    }
    if (!resolve_float_input(scene, *round, "radius", 0.0,
                             &out->round_edges, err))
      return false;
    if (!resolve_float_input(scene, *round, "roundness", 1.0,
                             &out->round_edges_roundness, err))
      return false;
    round_authored = true;
  } else if (item.find("roundEdges")) {
    out->round_edges =
        scene.eval_float(item, "roundEdges", out->round_edges);
    round_authored = true;
  }
  if (item.find("roundEdgesRoundness")) {
    out->round_edges_roundness =
        scene.eval_float(item, "roundEdgesRoundness", out->round_edges_roundness);
    round_authored = true;
  }
  if (round_authored) {
    if (out->round_edges < 0.0) out->round_edges = 0.0;
    out->round_edges_roundness =
        std::max(0.0, std::min(1.0, out->round_edges_roundness));
  }

  // Emission: authoring any emission channel replaces that channel; the rest
  // (colour vs weight) stays inherited.
  if (item.find("emission") || item.find("emissionWeight")) {
    const double legacy = scene.eval_float(item, "emission", 0.0);
    const double weight = scene.eval_float(item, "emissionWeight", legacy);
    if (!std::isfinite(weight) || weight < 0.0) {
      if (err) *err = owner + ".emissionWeight: expected a finite value >= 0";
      return false;
    }
    out->emission_weight = weight;
  }
  if (item.find("emissionColor")) {
    Vec3 color{1, 1, 1};
    if (!read_color(item, "emissionColor", owner, {1, 1, 1}, &color, err))
      return false;
    out->emission_color = {std::max(0.0, color.x), std::max(0.0, color.y),
                           std::max(0.0, color.z)};
  }
  if (item.find("emissionTwoSided")) {
    out->emission_two_sided = scene.eval_bool(item, "emissionTwoSided", false);
  }

  // N3 opacity v1: an authored override replaces either constant; defaults
  // pass through from the base. Values stay clamped to the plan range.
  if (item.find("opacity")) {
    const double opacity = scene.eval_float(item, "opacity", out->opacity);
    if (!std::isfinite(opacity)) {
      if (err) *err = owner + ".opacity: expected a finite value";
      return false;
    }
    out->opacity = std::max(0.0, std::min(1.0, opacity));
  }
  if (item.find("opacityThreshold")) {
    const double threshold =
        scene.eval_float(item, "opacityThreshold", out->opacity_threshold);
    if (!std::isfinite(threshold)) {
      if (err) *err = owner + ".opacityThreshold: expected a finite value";
      return false;
    }
    out->opacity_threshold = std::max(0.0, std::min(1.0, threshold));
  }

  // Transmission and fake shadows.
  if (item.find("ior")) {
    out->ior = scene.eval_float(item, "ior", out->ior);
    out->ior = std::max(1.0, std::min(4.0, out->ior));
  }
  if (item.find("transmission")) {
    out->transmission = scene.eval_float(item, "transmission", out->transmission);
    out->transmission = std::max(0.0, std::min(1.0, out->transmission));
  }
  if (item.find("transmissionColor")) {
    Vec3 tint{1, 1, 1};
    if (!read_color(item, "transmissionColor", owner, {1, 1, 1}, &tint, err))
      return false;
    out->transmission_color = {std::max(0.0, std::min(1.0, tint.x)),
                               std::max(0.0, std::min(1.0, tint.y)),
                               std::max(0.0, std::min(1.0, tint.z))};
  }
  if (item.find("transmissionDepth")) {
    out->transmission_depth =
        scene.eval_float(item, "transmissionDepth", out->transmission_depth);
    if (out->transmission_depth < 0.0) out->transmission_depth = 0.0;
  }
  if (item.find("fakeShadows")) {
    out->fake_shadows = scene.eval_bool(item, "fakeShadows", false);
  }

  // Inline-only channels keep the same honesty rule as Material: a texture
  // link into any of them fails the plan instead of being ignored.
  for (const char* ch : {"ior", "transmission", "transmissionColor",
                         "transmissionDepth", "fakeShadows", "emission",
                         "emissionColor", "emissionWeight",
                         "emissionTwoSided", "roundEdgesRoundness", "opacity",
                         "opacityThreshold"}) {
    if (scene.link_into({item.id, ch})) {
      if (err) {
        *err = owner + "." + ch +
               ": texture links into these channels are not supported in this "
               "slice (inline values only)";
      }
      return false;
    }
  }
  return true;
}

}  // namespace

namespace {

bool is_renderable_shape_type(const std::string& type) {
  return type == "Sphere" || type == "Plane" || type == "MeshRef" ||
         type == "OslSdf";
}

void set_string_channel(Item& item, const char* name, const std::string& value) {
  Channel& channel = item.channel(name);
  channel.type = Channel::kString;
  channel.s = value;
}

// `materialTag` and `material` are two spellings of the same name lookup. The
// channel name is kept in the error so a rejected tag points at the channel the
// scene author wrote.
bool resolve_named_material(const Scene& scene, const Item& shape,
                            const char* channel, const std::string& name,
                            PlanMaterial* out, std::string* err) {
  const Item* found = nullptr;
  int matches = 0;
  for (const auto& candidate : scene.items) {
    if (candidate.type == "Material" && candidate.name == name) {
      found = &candidate;
      ++matches;
    }
  }
  if (matches == 0) {
    if (err) {
      *err = "shape '" + shape.name + "." + channel + "': no Material named '" +
             name + "'";
    }
    return false;
  }
  if (matches > 1) {
    if (err) {
      *err = "shape '" + shape.name + "." + channel + "': material name '" +
             name + "' is ambiguous";
    }
    return false;
  }
  return resolve_material(scene, *found, out, err);
}

}  // namespace

bool resolve_material_node(const Scene& scene, const Item& item,
                           PlanMaterial* out, std::string* err) {
  if (item.type == "Material") return resolve_material(scene, item, out, err);
  if (item.type == kShaderTreeRootType)
    return compile_layer_tree(scene, item, out, err);
  if (item.type != "MaterialOverride") {
    if (err) {
      *err = "item '" + item.name +
             "' is not a Material, MaterialOverride, or ShaderTreeRoot";
    }
    return false;
  }
  return resolve_override_chain(scene, item, out, err, 0);
}

bool resolve_shape_material(const Scene& scene, const Item& shape,
                            const Vec3& fallback_color, PlanMaterial* out,
                            std::string* err) {
  if (const Link* l = scene.link_into({shape.id, "material"})) {
    const Item* src = scene.get(l->from.id);
    if (!src) {
      if (err) *err = "shape '" + shape.name + ".material': broken link";
      return false;
    }
    if (src->type != "Material" && src->type != "MaterialOverride" &&
        src->type != kShaderTreeRootType) {
      if (err) {
        *err = "shape '" + shape.name +
               ".material': link source must be a Material, MaterialOverride, "
               "or ShaderTreeRoot item, got '" + src->type + "'";
      }
      return false;
    }
    if (l->from.ch != "output") {
      if (err) *err = "shape '" + shape.name +
                      ".material': link must come from the node's 'output' "
                      "channel";
      return false;
    }
    return resolve_material_node(scene, *src, out, err);
  }

  const long long material_id = scene.eval_int(shape, "materialId", 0);
  if (material_id != 0) {
    const Item* mat = scene.get(static_cast<uint64_t>(material_id));
    if (!mat || (mat->type != "Material" && mat->type != "MaterialOverride" &&
                 mat->type != kShaderTreeRootType)) {
      if (err) {
        *err = "shape '" + shape.name +
               ".materialId': no Material, MaterialOverride, or ShaderTreeRoot "
               "item with id " +
               std::to_string(material_id);
      }
      return false;
    }
    return resolve_material_node(scene, *mat, out, err);
  }

  // The Host-style material tag is the name the mesh primitive carries. It
  // resolves exactly like the older `material` name channel, but it is the
  // spelling the Teto bridge writes for every MeshRef.
  const std::string material_tag = scene.eval_string(shape, "materialTag", "");
  if (!material_tag.empty()) {
    return resolve_named_material(scene, shape, "materialTag", material_tag, out,
                                  err);
  }

  const std::string material_name = scene.eval_string(shape, "material", "");
  if (!material_name.empty()) {
    return resolve_named_material(scene, shape, "material", material_name, out,
                                  err);
  }

  // Legacy inline fallback, preserving the Phase 1/2 look.
  out->texture = PlanTexture{};
  out->roughness_texture = PlanTexture{};
  out->specular_texture = PlanTexture{};
  out->albedo = scene.eval_vec3(shape, "color", fallback_color);
  out->roughness = scene.eval_float(shape, "roughness", 1.0);
  out->specular = scene.eval_float(shape, "specular", 0.05);
  const bool metal = scene.eval_bool(shape, "metal", false);
  if (metal) {
    out->model = kMaterialMetal;
  } else if (out->roughness >= 1.0) {
    out->model = kMaterialDiffuse;
  } else {
    out->model = kMaterialSpecular;
  }
  return true;
}

std::size_t ensure_shape_materials(Scene* scene, uint64_t* next_id) {
  if (!scene || !next_id) return 0;

  scene->rebuild_index();
  std::vector<uint64_t> shape_ids;
  bool needs_default = false;
  for (const Item& item : scene->items) {
    if (!is_renderable_shape_type(item.type)) continue;
    shape_ids.push_back(item.id);
    const bool has_link = scene->link_into({item.id, "material"}) != nullptr;
    const bool has_id = scene->eval_int(item, "materialId", 0) != 0;
    const bool has_tag = !scene->eval_string(item, "materialTag", "").empty();
    const bool has_name = !scene->eval_string(item, "material", "").empty();
    if (!has_link && !has_id && !has_tag && !has_name) needs_default = true;
  }
  if (shape_ids.empty()) return 0;

  uint64_t default_id = 0;
  for (const Item& item : scene->items) {
    if (item.type == "Material" && item.name == kDefaultMaterialName) {
      default_id = item.id;
      break;
    }
  }
  if (needs_default && default_id == 0) {
    if (*next_id == 0) *next_id = 1;
    while (scene->get(*next_id) != nullptr) ++(*next_id);
    default_id = (*next_id)++;
    Item& material = scene->add(default_id, "Material", kDefaultMaterialName);
    Channel model;
    model.type = Channel::kString;
    model.s = "Diffuse";
    material.channel("model") = model;
    Channel albedo;
    albedo.type = Channel::kColor;
    albedo.v = Vec3{0.8, 0.8, 0.8};
    material.channel("albedo") = albedo;
    Channel roughness;
    roughness.type = Channel::kFloat;
    roughness.f = 0.5;
    material.channel("roughness") = roughness;
    scene->rebuild_index();
  }

  std::size_t assigned = 0;
  for (const uint64_t id : shape_ids) {
    Item* const item = scene->get(id);
    if (!item) continue;

    // A linked assignment already names its material; only the display tag can
    // be missing.
    if (const Link* link = scene->link_into({id, "material"})) {
      if (const Item* source = scene->get(link->from.id)) {
        if (scene->eval_string(*item, "materialTag", "").empty()) {
          set_string_channel(*item, "materialTag", source->name);
        }
      }
      continue;
    }

    // An inline id is the same assignment with an older spelling.
    if (const long long material_id = scene->eval_int(*item, "materialId", 0)) {
      if (const Item* material =
              scene->get(static_cast<uint64_t>(material_id))) {
        if (scene->eval_string(*item, "materialTag", "").empty()) {
          set_string_channel(*item, "materialTag", material->name);
        }
      }
      continue;
    }

    // An authored tag or name resolves through the plan; do not replace it.
    if (!scene->eval_string(*item, "materialTag", "").empty()) continue;
    const std::string material_name = scene->eval_string(*item, "material", "");
    if (!material_name.empty()) {
      set_string_channel(*item, "materialTag", material_name);
      continue;
    }

    // No assignment at all: link the shared neutral default.
    if (default_id == 0) continue;
    Channel material_id_channel;
    material_id_channel.type = Channel::kInt;
    material_id_channel.i = static_cast<long long>(default_id);
    item->channel("materialId") = material_id_channel;
    set_string_channel(*item, "materialTag", kDefaultMaterialName);
    Link link;
    link.from = {default_id, "output"};
    link.to = {id, "material"};
    scene->links.push_back(link);
    ++assigned;
  }
  scene->rebuild_index();
  return assigned;
}

Vec3 eval_texture_color(const PlanTexture& texture, const Vec3& object_p,
                        const Vec2& uv,
                        const std::vector<PlanImage>* images) {
  if (texture.kind == kTextureConstant || texture.kind == kTextureNone)
    return texture.color_a;

  const Vec3 base = texture.projection == kProjectionUV
                        ? Vec3{uv.x, uv.y, 0.0}
                        : object_p;
  const Vec3 q = texture_space(texture, base);
  if (texture.kind == kTextureChecker) {
    const int parity = int(std::floor(float(q.x))) + int(std::floor(float(q.y))) +
                       int(std::floor(float(q.z)));
    return (parity & 1) ? texture.color_b : texture.color_a;
  }

  if (texture.kind == kTextureImage) {
    if (!images || texture.image < 0 ||
        texture.image >= int(images->size()))
      return texture.color_a;
    Vec3 c = sample_image((*images)[size_t(texture.image)], q.x, q.y,
                          texture.wrap);
    if (texture.color_space == kColorSpaceSRGB) {
      c = {srgb_to_linear(c.x), srgb_to_linear(c.y), srgb_to_linear(c.z)};
    }
    return c;
  }

  if (texture.kind == kTextureScratches) {
    return eval_scratches_color(texture, float(q.x), float(q.y));
  }

  // kTextureNoise: the selected family drives a two-color ramp.
  const float n = eval_noise_family(texture, float(q.x), float(q.y), float(q.z));
  return {mixf(float(texture.color_a.x), float(texture.color_b.x), n),
          mixf(float(texture.color_a.y), float(texture.color_b.y), n),
          mixf(float(texture.color_a.z), float(texture.color_b.z), n)};
}

Vec3 eval_texture_color(const PlanTexture& texture, const Vec3& object_p) {
  return eval_texture_color(texture, object_p, Vec2{}, nullptr);
}

double eval_texture_scalar(const PlanTexture& texture, const Vec3& object_p,
                           const Vec2& uv,
                           const std::vector<PlanImage>* images) {
  return eval_texture_color(texture, object_p, uv, images).x;
}

double eval_texture_scalar(const PlanTexture& texture, const Vec3& object_p) {
  return eval_texture_color(texture, object_p, Vec2{}, nullptr).x;
}

Vec3 eval_material_albedo(const PlanMaterial& material, const Vec3& object_p,
                          const Vec2& uv,
                          const std::vector<PlanImage>* images) {
  Vec3 base = material.texture.kind == kTextureNone
                  ? material.albedo
                  : eval_texture_color(material.texture, object_p, uv, images);
  if (material.layers) {
    base = eval_layer_color(*material.layers, LayerEffect::kDiffuseColor, base,
                            object_p, uv, images);
  }
  return base;
}

Vec3 eval_material_albedo(const PlanMaterial& material, const Vec3& object_p) {
  return eval_material_albedo(material, object_p, Vec2{}, nullptr);
}

double eval_material_roughness(const PlanMaterial& material,
                               const Vec3& object_p, const Vec2& uv,
                               const std::vector<PlanImage>* images) {
  double base = material.roughness_texture.kind == kTextureNone
                    ? material.roughness
                    : eval_texture_scalar(material.roughness_texture, object_p,
                                          uv, images);
  if (material.layers) {
    base = eval_layer_scalar(*material.layers, LayerEffect::kRoughness, base,
                             object_p, uv, images);
  }
  return base;
}

double eval_material_roughness(const PlanMaterial& material,
                               const Vec3& object_p) {
  return eval_material_roughness(material, object_p, Vec2{}, nullptr);
}

double eval_material_specular(const PlanMaterial& material,
                              const Vec3& object_p, const Vec2& uv,
                              const std::vector<PlanImage>* images) {
  double base = material.specular_texture.kind == kTextureNone
                    ? material.specular
                    : eval_texture_scalar(material.specular_texture, object_p,
                                          uv, images);
  if (material.layers) {
    base = eval_layer_scalar(*material.layers, LayerEffect::kSpecular, base,
                             object_p, uv, images);
  }
  return base;
}

double eval_material_specular(const PlanMaterial& material,
                              const Vec3& object_p) {
  return eval_material_specular(material, object_p, Vec2{}, nullptr);
}

bool apply_materialx_surface(PlanMaterial* material, const Vec3& object_p,
                             const Vec2& uv, const Vec3& shading_normal,
                             const Tri* tri,
                             const std::vector<PlanImage>* images) {
  if (!material || !material->shader) return false;
  const ShaderProgram& program = *material->shader;

  ShaderEvalContext ctx;
  ctx.object_p = object_p;
  ctx.uv = uv;
  ctx.normal = shading_normal;
  ctx.images = images;
  ctx.image_slots = material->shader_image_slots.empty()
                        ? nullptr
                        : &material->shader_image_slots;
  if (tri) {
    Vec3 t, b;
    double len_u = 0.0, len_v = 0.0;
    if (detail_tangent_frame(*tri, shading_normal, &t, &b, &len_u, &len_v)) {
      ctx.tangent = t;
      ctx.bitangent = b;
    }
  }

  ShaderSurfaceValues values;
  eval_shader_surface(program, ctx, &values);

  const double metalness =
      std::max(0.0, std::min(1.0, values.metalness));
  const double specular_weight =
      std::max(0.0, std::min(1.0, values.specular_weight));
  const double transmission =
      std::max(0.0, std::min(1.0, values.transmission));
  const double ior = std::max(1.0, std::min(4.0, values.specular_ior));
  const double f0_raw = ((ior - 1.0) / (ior + 1.0));
  const double f0 = f0_raw * f0_raw;
  const double specular_luma =
      0.2126 * values.specular_color.x + 0.7152 * values.specular_color.y +
      0.0722 * values.specular_color.z;
  const double specular =
      std::max(0.0, std::min(1.0, f0 * specular_weight *
                                      std::max(0.0, specular_luma)));

  if (transmission > 0.0 || metalness > 0.0 || specular_weight > 0.0) {
    material->model = kMaterialSpecular;
  } else {
    material->model = kMaterialDiffuse;
  }
  material->metalness = metalness;
  material->albedo = values.base_color;
  material->texture = PlanTexture{};
  material->roughness = std::max(0.0, std::min(1.0, values.roughness));
  material->roughness_texture = PlanTexture{};
  material->specular = specular;
  material->specular_texture = PlanTexture{};
  material->ior = ior;
  material->transmission = transmission;
  material->transmission_color = values.transmission_color;
  material->transmission_depth =
      std::max(0.0, values.transmission_depth);
  material->emission_color = values.emission_color;
  material->emission_weight = std::max(0.0, values.emission_weight);
  material->sheen = std::max(0.0, std::min(1.0, values.sheen));
  material->sheen_color = values.sheen_color;
  material->sheen_roughness =
      std::max(0.0, std::min(1.0, values.sheen_roughness));
  material->coat = std::max(0.0, std::min(1.0, values.coat));
  material->coat_roughness =
      std::max(0.0, std::min(1.0, values.coat_roughness));
  material->coat_ior = std::max(1.0, std::min(4.0, values.coat_ior));
  material->bump_texture = PlanTexture{};
  material->bump_strength = 0.0;
  material->normal_texture = PlanTexture{};
  material->coat_bump_texture = PlanTexture{};
  material->coat_bump_strength = 0.0;
  material->coat_normal_texture = PlanTexture{};

  const Vec3 tangent_normal = values.normal;
  material->has_shader_normal =
      tangent_normal.x != 0.0 || tangent_normal.y != 0.0 ||
      tangent_normal.z != 0.0;
  material->shader_normal = tangent_normal;
  return true;
}

void apply_osl_surface(const OslSurfaceValues& values, PlanMaterial* material) {
  if (!material) return;
  const uint32_t mask = values.mask & kOslSurfaceAllSlots;
  if (mask & kOslSurfaceAlbedo) {
    // Stage A supplies the final albedo value; drop any authored texture so
    // the two paths cannot multiply twice.
    material->albedo = values.albedo;
    material->texture = PlanTexture{};
  }
  if (mask & kOslSurfaceRoughness) {
    material->roughness = std::max(0.0, std::min(1.0, values.roughness));
    material->roughness_texture = PlanTexture{};
  }
  if (mask & kOslSurfaceF0) {
    // PlanMaterial stores the scalar dielectric F0; the shader's RGB tint is
    // reduced exactly like the MaterialX surface bridge does.
    const double luma = 0.2126 * values.f0.x + 0.7152 * values.f0.y +
                        0.0722 * values.f0.z;
    material->specular = std::max(0.0, std::min(1.0, luma));
    material->specular_texture = PlanTexture{};
  }
  if (mask & kOslSurfaceTransmission) {
    material->transmission = std::max(0.0, std::min(1.0, values.transmission));
  }
  if (mask & kOslSurfaceEmissionColor)
    material->emission_color = values.emission_color;
  if (mask & kOslSurfaceEmissionWeight)
    material->emission_weight = std::max(0.0, values.emission_weight);
}

Vec3 eval_material_shading_normal(const PlanMaterial& material, bool coat,
                                  const Vec3& n, const Tri* tri,
                                  const Vec3& object_p, const Vec2& uv,
                                  const std::vector<PlanImage>* images) {
  const PlanTexture& bump =
      coat ? material.coat_bump_texture : material.bump_texture;
  const double strength =
      coat ? material.coat_bump_strength : material.bump_strength;
  const PlanTexture& normal =
      coat ? material.coat_normal_texture : material.normal_texture;
  const double normal_scale =
      coat ? material.coat_normal_scale : material.normal_scale;

  const bool use_bump = bump.kind != kTextureNone && strength != 0.0;
  const bool use_normal = normal.kind != kTextureNone;
  // The program's normal channel is tangent-space and belongs to the base
  // layer; a coat layer keeps its own legacy maps.
  const bool use_shader_normal =
      !coat && material.has_shader_normal &&
      (material.shader_normal.x != 0.0 || material.shader_normal.y != 0.0 ||
       material.shader_normal.z != 0.0);
  if ((!use_bump && !use_normal && !use_shader_normal) || tri == nullptr)
    return n;

  Vec3 t, b;
  double len_u = 0.0, len_v = 0.0;
  if (!detail_tangent_frame(*tri, n, &t, &b, &len_u, &len_v)) return n;

  Vec3 result = n;
  if (use_shader_normal) {
    const Vec3& tn = material.shader_normal;
    const Vec3 world = t * tn.x + b * tn.y + result * tn.z;
    if (world.len() > 1e-12) result = world.normalize();
  }
  if (use_bump) {
    // Height in surface units is `bump_strength * h(uv)`. A central difference
    // in UV space divided by |dP/du| / |dP/dv| gives the two tangent-plane
    // gradient components; the perturbed normal is n - gradient.
    const double eps = detail_epsilon(bump, images);
    const double h_u_plus =
        eval_texture_scalar(bump, object_p, Vec2{uv.x + eps, uv.y}, images);
    const double h_u_minus =
        eval_texture_scalar(bump, object_p, Vec2{uv.x - eps, uv.y}, images);
    const double h_v_plus =
        eval_texture_scalar(bump, object_p, Vec2{uv.x, uv.y + eps}, images);
    const double h_v_minus =
        eval_texture_scalar(bump, object_p, Vec2{uv.x, uv.y - eps}, images);
    const double gu = (h_u_plus - h_u_minus) / (2.0 * eps) * strength / len_u;
    const double gv = (h_v_plus - h_v_minus) / (2.0 * eps) * strength / len_v;
    result = (n - t * gu - b * gv).normalize();
  }

  if (use_normal) {
    const Vec3 c = eval_texture_color(normal, object_p, uv, images);
    const double x = (2.0 * c.x - 1.0) * normal_scale;
    const double y = (2.0 * c.y - 1.0) * normal_scale;
    const double z = 2.0 * c.z - 1.0;
    // Flat tangent-space normal: preserve the (possibly bumped) normal
    // bit-for-bit instead of round-tripping through the frame.
    if (x == 0.0 && y == 0.0) return result;
    const Vec3 tangent_normal{x, y, z};
    const Vec3 world = t * tangent_normal.x + b * tangent_normal.y +
                       result * tangent_normal.z;
    result = world.normalize();
  }
  return result;
}

namespace {

// Adaptive displacement tessellation (docs/architecture/12 §1). The pass runs
// before the displacement bake so both backends receive the same refined
// triangles. Edge marks are keyed by the unordered pair of *base* positions
// (not by face or UV), which is what keeps a seam or a sharp crease from
// producing a T-junction: two faces that share an edge either both split it or
// neither does.
struct DisplacedCorner {
  Vec3 p;
  Vec3 n_acc{0, 0, 0};
  double height_sum = 0.0;
  int count = 0;
  Vec3 displaced;
};

using PositionKey = std::tuple<double, double, double>;
using WeldKey = std::tuple<double, double, double, size_t>;
using EdgeKey = std::pair<PositionKey, PositionKey>;

PositionKey position_key(const Vec3& p) {
  return std::make_tuple(p.x, p.y, p.z);
}

EdgeKey edge_key(const Vec3& a, const Vec3& b) {
  const PositionKey ka = position_key(a);
  const PositionKey kb = position_key(b);
  return ka < kb ? EdgeKey{ka, kb} : EdgeKey{kb, ka};
}

Vec3 triangle_face_normal(const Tri& tr) {
  Vec3 n = tr.n;
  if (n.len() < 1e-12) n = cross(tr.v1 - tr.v0, tr.v2 - tr.v0);
  const double len = n.len();
  return len > 1e-12 ? n * (1.0 / len) : Vec3{0, 1, 0};
}

Vec3 corner_normal(const Tri& tr, int c, int direction, const Vec3& face_n) {
  if (direction == kDisplacementVertexNormal) {
    const Vec3* sn[3] = {&tr.sn0, &tr.sn1, &tr.sn2};
    if (sn[c]->len() > 1e-12) return *sn[c];
  }
  return face_n;
}

struct DisplacementField {
  std::map<WeldKey, int> weld;
  std::vector<DisplacedCorner> verts;

  int add(const Vec3& p, size_t face, bool weld_across_faces) {
    const WeldKey key =
        std::make_tuple(p.x, p.y, p.z, weld_across_faces ? size_t(0) : face);
    const auto it = weld.find(key);
    if (it != weld.end()) return it->second;
    const int idx = int(verts.size());
    weld.emplace(key, idx);
    DisplacedCorner v;
    v.p = p;
    verts.push_back(v);
    return idx;
  }

  void accumulate(int idx, const Vec3& n, double height) {
    DisplacedCorner& v = verts[size_t(idx)];
    v.n_acc = v.n_acc + n;
    v.height_sum += height;
    v.count += 1;
  }

  void resolve(double amount, double zero) {
    for (DisplacedCorner& v : verts) {
      Vec3 n = v.n_acc.normalize();
      if (n.len() < 1e-12) n = {0, 1, 0};
      const double height = v.count > 0 ? v.height_sum / double(v.count) : 0.0;
      v.displaced = v.p + n * ((height - zero) * amount);
    }
  }
};

struct RefineCorner {
  Vec3 p, sn;
  Vec2 uv;
};

RefineCorner refine_corner(const Tri& tr, int c) {
  const Vec3* p[3] = {&tr.v0, &tr.v1, &tr.v2};
  const Vec3* sn[3] = {&tr.sn0, &tr.sn1, &tr.sn2};
  const Vec2* uv[3] = {&tr.uv0, &tr.uv1, &tr.uv2};
  return {*p[c], *sn[c], *uv[c]};
}

// Midpoint of the edge opposite corner `edge` (i.e. between the other two
// corners). Attributes interpolate linearly; the shading normal is the
// normalized average, matching what the next `build_bvh()` would derive for a
// vertex inserted there.
RefineCorner refine_midpoint(const Tri& tr, int edge) {
  const int i = (edge + 1) % 3;
  const int j = (edge + 2) % 3;
  const RefineCorner a = refine_corner(tr, i);
  const RefineCorner b = refine_corner(tr, j);
  RefineCorner m;
  m.p = (a.p + b.p) * 0.5;
  m.uv = (a.uv + b.uv) * 0.5;
  m.sn = (a.sn + b.sn).normalize();
  if (m.sn.len() < 1e-12) m.sn = triangle_face_normal(tr);
  return m;
}

Tri make_triangle(const RefineCorner& a, const RefineCorner& b,
                  const RefineCorner& c, int mat) {
  Tri t;
  t.v0 = a.p;
  t.v1 = b.p;
  t.v2 = c.p;
  t.sn0 = a.sn;
  t.sn1 = b.sn;
  t.sn2 = c.sn;
  t.uv0 = a.uv;
  t.uv1 = b.uv;
  t.uv2 = c.uv;
  t.mat = mat;
  Vec3 n = cross(t.v1 - t.v0, t.v2 - t.v0);
  const double len = n.len();
  t.n = len > 1e-12 ? n * (1.0 / len) : Vec3{0, 1, 0};
  return t;
}

// D3 — sample the height field at a corner UV. When the source asks for a
// Gaussian filter, approximate the internal map's reconstruction with a small
// separable tap pattern in UV space; the radius is in pixels at `lod`. This
// smooths the sampled heights, never the triangle budget.
double sample_displacement_height(const PlanTexture& texture, const Vec3& p,
                                  const Vec2& uv,
                                  const std::vector<PlanImage>* images,
                                  const DisplacementSampling* sampling) {
  auto sample = [&](const Vec2& coord) {
    Vec2 c = coord;
    if (sampling && sampling->clamp) {
      c.x = std::min(1.0, std::max(0.0, c.x));
      c.y = std::min(1.0, std::max(0.0, c.y));
    }
    return eval_texture_scalar(texture, p, c, images);
  };
  if (!sampling || sampling->filter != kDisplacementFilterGaussian ||
      !(sampling->filter_radius > 0.0) || sampling->lod <= 0) {
    return sample(uv);
  }
  const double r = sampling->filter_radius / double(sampling->lod);
  static const double w[3] = {1.0, 2.0, 1.0};
  double sum = 0.0;
  double wsum = 0.0;
  for (int j = 0; j < 3; ++j) {
    for (int i = 0; i < 3; ++i) {
      const Vec2 o{(double(i) - 1.0) * r, (double(j) - 1.0) * r};
      sum += w[i] * w[j] * sample(uv + o);
      wsum += w[i] * w[j];
    }
  }
  return wsum > 0.0 ? sum / wsum : sample(uv);
}

void adaptive_refine(Mesh* mesh, const PlanTexture& texture, double amount,
                     double zero, int direction,
                     const std::vector<PlanImage>* images,
                     const DisplacementSampling* sampling,
                     const DisplacementTessellation& cfg,
                     DisplacementStats* stats) {
  const bool weld_across_faces = direction != kDisplacementGeometricNormal;
  for (int level = 0; level < cfg.max_depth; ++level) {
    if (mesh->tris.empty()) break;

    // Evaluate the displacement field on the current corners *and* on every
    // potential edge midpoint. The midpoint value is what the next level would
    // bake at that vertex, so the deviation test compares reality with the
    // linear interpolation the current triangles already provide.
    DisplacementField field;
    std::vector<int> corner_idx(mesh->tris.size() * 3, -1);
    std::vector<int> mid_idx(mesh->tris.size() * 3, -1);
    for (size_t t = 0; t < mesh->tris.size(); ++t) {
      const Tri& tr = mesh->tris[t];
      const Vec3 face_n = triangle_face_normal(tr);
      const Vec3* p[3] = {&tr.v0, &tr.v1, &tr.v2};
      const Vec2* uv[3] = {&tr.uv0, &tr.uv1, &tr.uv2};
      for (int c = 0; c < 3; ++c) {
        const Vec3 n = corner_normal(tr, c, direction, face_n);
        const int idx = field.add(*p[c], t, weld_across_faces);
        field.accumulate(idx, n,
                         sample_displacement_height(texture, *p[c], *uv[c],
                                                    images, sampling));
        corner_idx[t * 3 + size_t(c)] = idx;
      }
      for (int c = 0; c < 3; ++c) {
        const int i = (c + 1) % 3;
        const int j = (c + 2) % 3;
        const Vec3 mid = (*p[i] + *p[j]) * 0.5;
        const Vec2 mid_uv = (*uv[i] + *uv[j]) * 0.5;
        Vec3 n = (corner_normal(tr, i, direction, face_n) +
                  corner_normal(tr, j, direction, face_n))
                     .normalize();
        if (n.len() < 1e-12) n = face_n;
        const int idx = field.add(mid, t, weld_across_faces);
        field.accumulate(idx, n,
                         sample_displacement_height(texture, mid, mid_uv,
                                                    images, sampling));
        mid_idx[t * 3 + size_t(c)] = idx;
      }
    }
    field.resolve(amount, zero);

    // Mark edges globally. `weld_across_faces` deliberately does not affect
    // the key: geometric displacement moves each face independently, but the
    // split decision must still agree across the shared edge or the two sides
    // would crack.
    std::map<EdgeKey, bool> marked;
    for (size_t t = 0; t < mesh->tris.size(); ++t) {
      const Tri& tr = mesh->tris[t];
      const Vec3* p[3] = {&tr.v0, &tr.v1, &tr.v2};
      for (int c = 0; c < 3; ++c) {
        const int i = (c + 1) % 3;
        const int j = (c + 2) % 3;
        const EdgeKey key = edge_key(*p[i], *p[j]);
        const Vec3 a = field.verts[size_t(corner_idx[t * 3 + size_t(i)])].displaced;
        const Vec3 b = field.verts[size_t(corner_idx[t * 3 + size_t(j)])].displaced;
        const Vec3 m = field.verts[size_t(mid_idx[t * 3 + size_t(c)])].displaced;
        const bool split = (m - (a + b) * 0.5).len() > cfg.tolerance;
        const auto ins = marked.emplace(key, split);
        if (!ins.second && split) ins.first->second = true;
      }
    }

    // A face splits into 1 + (marked edges) triangles: 1/2/3/4 for 0/1/2/3
    // marked edges. Counting first lets the budget reject a whole pass instead
    // of leaving part of the mesh refined and part of it not.
    size_t next_count = 0;
    bool any_mark = false;
    std::vector<int> mark_count(mesh->tris.size(), 0);
    for (size_t t = 0; t < mesh->tris.size(); ++t) {
      const Tri& tr = mesh->tris[t];
      const Vec3* p[3] = {&tr.v0, &tr.v1, &tr.v2};
      int m = 0;
      for (int c = 0; c < 3; ++c) {
        const int i = (c + 1) % 3;
        const int j = (c + 2) % 3;
        if (marked.at(edge_key(*p[i], *p[j]))) ++m;
      }
      mark_count[t] = m;
      any_mark = any_mark || m > 0;
      next_count += size_t(1 + m);
    }
    if (!any_mark) break;
    if (cfg.triangle_budget != 0 && next_count > cfg.triangle_budget) {
      if (stats) stats->budget_limited = true;
      break;
    }
    // The depth cap is only honest when edges still wanted a split. Record it
    // before splitting so the caller can report an approximation rather than
    // claiming the tolerance was met.
    if (level + 1 >= cfg.max_depth && stats) stats->depth_limited = true;

    std::vector<Tri> next;
    next.reserve(next_count);
    for (size_t t = 0; t < mesh->tris.size(); ++t) {
      const Tri& tr = mesh->tris[t];
      const int m = mark_count[t];
      if (m == 0) {
        next.push_back(tr);
        continue;
      }
      const RefineCorner v[3] = {refine_corner(tr, 0), refine_corner(tr, 1),
                                 refine_corner(tr, 2)};
      const RefineCorner mid[3] = {refine_midpoint(tr, 0),
                                   refine_midpoint(tr, 1),
                                   refine_midpoint(tr, 2)};
      const Vec3* p[3] = {&tr.v0, &tr.v1, &tr.v2};
      auto is_marked = [&](int c) {
        const int i = (c + 1) % 3;
        const int j = (c + 2) % 3;
        return marked.at(edge_key(*p[i], *p[j]));
      };
      if (m == 3) {
        // Corner triangles plus the central triangle (mid0, mid1, mid2).
        next.push_back(make_triangle(v[0], mid[2], mid[1], tr.mat));
        next.push_back(make_triangle(v[1], mid[0], mid[2], tr.mat));
        next.push_back(make_triangle(v[2], mid[1], mid[0], tr.mat));
        next.push_back(make_triangle(mid[0], mid[1], mid[2], tr.mat));
      } else if (m == 1) {
        int c = 0;
        while (c < 3 && !is_marked(c)) ++c;
        next.push_back(make_triangle(v[c], v[(c + 1) % 3], mid[c], tr.mat));
        next.push_back(make_triangle(v[c], mid[c], v[(c + 2) % 3], tr.mat));
      } else {
        // Two adjacent marked edges: one corner triangle plus a quad split by
        // the midpoint-to-midpoint diagonal. Winding follows the parent: the
        // corner is reached from the two midpoints in reverse edge order, and
        // the quad is v[i] -> v[j] -> mid[i] -> mid[j] (the unmarked edge is
        // opposite the corner `s`, so it joins v[i] and v[j]).
        int i = 0;
        while (i < 3 && !(is_marked(i) && is_marked((i + 1) % 3))) ++i;
        const int j = (i + 1) % 3;
        const int s = (i + 2) % 3;
        next.push_back(make_triangle(v[s], mid[j], mid[i], tr.mat));
        next.push_back(make_triangle(v[i], v[j], mid[i], tr.mat));
        next.push_back(make_triangle(v[i], mid[i], mid[j], tr.mat));
      }
    }
    mesh->tris = std::move(next);
    if (stats) stats->levels += 1;
  }
}

}  // namespace

void displace_mesh(Mesh* mesh, const PlanTexture& texture, double amount,
                   double zero, int direction,
                   const std::vector<PlanImage>* images,
                   const DisplacementTessellation* tessellation,
                   DisplacementStats* stats,
                   const DisplacementSampling* sampling) {
  if (stats) *stats = DisplacementStats{};
  if (stats && mesh) stats->triangles_before = mesh->tris.size();
  if (!mesh || mesh->tris.empty() || amount == 0.0 ||
      texture.kind == kTextureNone) {
    if (stats) stats->triangles_after = stats->triangles_before;
    return;
  }

  if (tessellation && tessellation->max_depth > 0 &&
      tessellation->tolerance > 0.0) {
    adaptive_refine(mesh, texture, amount, zero, direction, images, sampling,
                    *tessellation, stats);
  }
  if (stats) stats->triangles_after = mesh->tris.size();

  // Geometric displacement follows each face normal, so a shared position
  // must not be welded across faces: welding would force one normal onto a
  // corner that belongs to several faces. Vertex/smoothed displacement weld by
  // position and average the corner heights.
  const bool weld_across_faces = direction != kDisplacementGeometricNormal;

  struct Vertex {
    Vec3 p;
    Vec3 n{0, 0, 0};
    double height_sum = 0.0;
    int count = 0;
    Vec3 displaced;
  };
  struct Corner {
    int idx[3] = {0, 0, 0};
  };

  std::map<std::tuple<double, double, double, size_t>, int> weld;
  std::vector<Vertex> vertices;
  std::vector<Corner> corners(mesh->tris.size());
  auto weld_idx = [&](const Vec3& p, size_t face) {
    const auto key = std::make_tuple(p.x, p.y, p.z,
                                     weld_across_faces ? size_t(0) : face);
    const auto it = weld.find(key);
    if (it != weld.end()) return it->second;
    const int idx = int(vertices.size());
    weld.emplace(key, idx);
    Vertex v;
    v.p = p;
    vertices.push_back(v);
    return idx;
  };

  for (size_t t = 0; t < mesh->tris.size(); ++t) {
    const Tri& tr = mesh->tris[t];
    const Vec3* p[3] = {&tr.v0, &tr.v1, &tr.v2};
    const Vec3* sn[3] = {&tr.sn0, &tr.sn1, &tr.sn2};
    const Vec2* uv[3] = {&tr.uv0, &tr.uv1, &tr.uv2};
    Vec3 face_n = tr.n;
    if (face_n.len() < 1e-12) face_n = cross(tr.v1 - tr.v0, tr.v2 - tr.v0);
    for (int c = 0; c < 3; ++c) {
      const int idx = weld_idx(*p[c], t);
      corners[t].idx[c] = idx;
      Vertex& v = vertices[size_t(idx)];
      // vertex: the loader's angle-weighted, crease-aware shading normal.
      // geometric: this triangle's face normal (no welding, so one corner).
      // smoothed: the incident face normals, averaged without weighting.
      Vec3 n = face_n;
      if (direction == kDisplacementVertexNormal && sn[c]->len() > 1e-12)
        n = *sn[c];
      v.n = v.n + n;
      // Sample this corner with its own UV. Averaging UVs first would sample a
      // coordinate that lies on neither side of a seam.
      v.height_sum += sample_displacement_height(texture, *p[c], *uv[c],
                                                 images, sampling);
      v.count += 1;
    }
  }

  for (Vertex& v : vertices) {
    Vec3 n = v.n.normalize();
    if (n.len() < 1e-12) n = {0, 1, 0};
    const double height =
        v.count > 0 ? v.height_sum / double(v.count) : 0.0;
    const double offset = (height - zero) * amount;
    v.displaced = v.p + n * offset;
  }

  for (size_t t = 0; t < mesh->tris.size(); ++t) {
    Tri& tr = mesh->tris[t];
    tr.v0 = vertices[size_t(corners[t].idx[0])].displaced;
    tr.v1 = vertices[size_t(corners[t].idx[1])].displaced;
    tr.v2 = vertices[size_t(corners[t].idx[2])].displaced;
    // Positions moved, so the face normal (and everything derived from it:
    // smooth normals, crease detection, edge rounding) must be recomputed.
    // build_bvh() rebuilds the derived data but trusts Tri::n, which the
    // loaders set once at intake.
    Vec3 n = cross(tr.v1 - tr.v0, tr.v2 - tr.v0);
    const double len = n.len();
    tr.n = len > 0 ? n * (1.0 / len) : Vec3{0, 1, 0};
  }
  // Rebuild the BVH and the derived shading/edge data from the displaced
  // positions; the UVs and material slot are carried through.
  mesh->build_bvh();
}

bool same_texture(const PlanTexture& a, const PlanTexture& b) {
  return a.kind == b.kind && a.color_a.x == b.color_a.x && a.color_a.y == b.color_a.y &&
         a.color_a.z == b.color_a.z && a.color_b.x == b.color_b.x &&
         a.color_b.y == b.color_b.y && a.color_b.z == b.color_b.z &&
         a.scale.x == b.scale.x && a.scale.y == b.scale.y && a.scale.z == b.scale.z &&
         a.offset.x == b.offset.x && a.offset.y == b.offset.y &&
         a.offset.z == b.offset.z && a.rotation.x == b.rotation.x &&
         a.rotation.y == b.rotation.y && a.rotation.z == b.rotation.z &&
         a.noise_type == b.noise_type && a.noise_family == b.noise_family &&
         a.octaves == b.octaves &&
         a.lacunarity == b.lacunarity && a.gain == b.gain && a.seed == b.seed &&
         a.noise_params_a.x == b.noise_params_a.x &&
         a.noise_params_a.y == b.noise_params_a.y &&
         a.noise_params_a.z == b.noise_params_a.z &&
         a.noise_params_a.w == b.noise_params_a.w &&
         a.noise_params_b.x == b.noise_params_b.x &&
         a.noise_params_b.y == b.noise_params_b.y &&
         a.noise_params_b.z == b.noise_params_b.z &&
         a.noise_params_b.w == b.noise_params_b.w &&
         a.noise_cyclic == b.noise_cyclic &&
         a.projection == b.projection && a.uv_set == b.uv_set &&
         a.wrap == b.wrap &&
         a.color_space == b.color_space && a.image == b.image &&
         a.image_path == b.image_path &&
         a.scratches_layers == b.scratches_layers &&
         a.scratches_frequency == b.scratches_frequency &&
         a.scratches_steps == b.scratches_steps &&
         a.scratches_curvature == b.scratches_curvature &&
         a.scratches_rotation == b.scratches_rotation;
}

bool same_material(const PlanMaterial& a, const PlanMaterial& b) {
  const bool same_layers =
      (!a.layers && !b.layers) ||
      (a.layers && b.layers && layer_program_equal(*a.layers, *b.layers));
  return same_layers && a.osl_item == b.osl_item && a.osl == b.osl &&
         a.osl_program == b.osl_program &&
         a.model == b.model && a.albedo.x == b.albedo.x && a.albedo.y == b.albedo.y &&
         a.albedo.z == b.albedo.z && a.roughness == b.roughness &&
         a.specular == b.specular && a.ior == b.ior &&
         a.transmission == b.transmission &&
         a.transmission_color.x == b.transmission_color.x &&
         a.transmission_color.y == b.transmission_color.y &&
         a.transmission_color.z == b.transmission_color.z &&
         a.transmission_depth == b.transmission_depth &&
         a.fake_shadows == b.fake_shadows &&
         a.dispersion_mode == b.dispersion_mode &&
         a.dispersion == b.dispersion &&
         a.dispersion_scale == b.dispersion_scale &&
         a.dispersion_a == b.dispersion_a && a.dispersion_b == b.dispersion_b &&
         a.diffuse_model == b.diffuse_model &&
         a.diffuse_roughness == b.diffuse_roughness &&
         a.sheen == b.sheen && a.sheen_color.x == b.sheen_color.x &&
         a.sheen_color.y == b.sheen_color.y &&
         a.sheen_color.z == b.sheen_color.z &&
         a.sheen_roughness == b.sheen_roughness && a.coat == b.coat &&
         a.coat_roughness == b.coat_roughness && a.coat_ior == b.coat_ior &&
         a.coat_darkening == b.coat_darkening &&
         a.bump_strength == b.bump_strength &&
         a.normal_scale == b.normal_scale &&
         a.coat_bump_strength == b.coat_bump_strength &&
         a.coat_normal_scale == b.coat_normal_scale &&
         a.displacement_amount == b.displacement_amount &&
         a.displacement_zero == b.displacement_zero &&
         a.displacement_direction == b.displacement_direction &&
         a.displacement_uv_set == b.displacement_uv_set &&
         a.displacement_lod == b.displacement_lod &&
         a.displacement_filter == b.displacement_filter &&
         a.displacement_filter_radius == b.displacement_filter_radius &&
         a.displacement_system == b.displacement_system &&
         a.displacement_map_type == b.displacement_map_type &&
         a.displacement_clamp == b.displacement_clamp &&
         a.round_edges == b.round_edges &&
         a.round_edges_roundness == b.round_edges_roundness &&
         a.metalness == b.metalness &&
         a.specular_color.x == b.specular_color.x &&
         a.specular_color.y == b.specular_color.y &&
         a.specular_color.z == b.specular_color.z &&
         a.emission_color.x == b.emission_color.x &&
         a.emission_color.y == b.emission_color.y &&
         a.emission_color.z == b.emission_color.z &&
         a.emission_weight == b.emission_weight &&
         a.emission_two_sided == b.emission_two_sided &&
         a.opacity == b.opacity &&
         a.opacity_threshold == b.opacity_threshold &&
         a.has_shader_normal == b.has_shader_normal &&
         a.shader_normal.x == b.shader_normal.x &&
         a.shader_normal.y == b.shader_normal.y &&
         a.shader_normal.z == b.shader_normal.z &&
         a.shader == b.shader &&
         same_texture(a.texture, b.texture) &&
         same_texture(a.roughness_texture, b.roughness_texture) &&
         same_texture(a.specular_texture, b.specular_texture) &&
         same_texture(a.bump_texture, b.bump_texture) &&
         same_texture(a.normal_texture, b.normal_texture) &&
         same_texture(a.coat_bump_texture, b.coat_bump_texture) &&
         same_texture(a.coat_normal_texture, b.coat_normal_texture) &&
         same_texture(a.displacement_texture, b.displacement_texture);
}

int add_plan_material(EnginePlan* plan, const PlanMaterial& material) {
  for (size_t i = 0; i < plan->materials.size(); ++i) {
    if (same_material(plan->materials[i], material)) return int(i);
  }
  plan->materials.push_back(material);
  return int(plan->materials.size() - 1);
}

}  // namespace tetopath
