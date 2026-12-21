// tetopath — Metal device harness + Phase 2 render backend.
//
// Contract-first policy (docs/architecture/05 §2): the structs below mirror
// src/gpu/kernels.metal exactly. Static asserts guard sizes; change both
// files together. The kernel is a scalar parity mirror of the CPU reference
// loop in src/core/render.cpp.

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>

#include <mach-o/dyld.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <limits.h>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unistd.h>
#include <vector>

#include "tetopath/environment.h"
#include "tetopath/gpu.h"
#include "tetopath/json.h"
#include "tetopath/layer.h"
#include "tetopath/light_table.h"
#include "tetopath/light_votes.h"
#include "tetopath/log.h"
#include "tetopath/osl_print.h"
#include "tetopath/osl_program.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/shader_contract.h"
#include "tetopath/shader_gpu.h"
#include "tetopath/shader_msl_emitter.h"
#include "tetopath/vec.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace tetopath {
namespace {

// ── shared layout (must match src/gpu/kernels.metal) ────────────────────────

struct alignas(16) F4 {
  float x = 0, y = 0, z = 0, w = 0;
};

struct alignas(8) F2 {
  float x = 0, y = 0;
};

struct alignas(16) I4 {
  int x = 0, y = 0, z = 0, w = 0;
};

// Mirrors TETOPATH_MAX_LENS_SURFACES in kernels.metal (via the contract
// header); a longer prescription is a loud host error, never a truncation.
constexpr int kMaxLensSurfaces = int(shader::kMaxLensSurfaces);

struct GSphere {
  F4 center;  // xyz center, w radius
  int material = 0;
  int pad0 = 0, pad1 = 0, pad2 = 0;
};

struct GPlane {
  float y = 0;
  int material = 0;
  int pad0 = 0, pad1 = 0;
};

// M0 procedural SDF (docs/design/29 §6.4), mirroring kernels.metal `OslSdf`.
struct GOslSdf {
  F4 bounds_min;
  F4 bounds_max;
  F4 center_scale;  // xyz center, w scale
  F4 params;        // x power, y bailout, z epsilon, w max_distance
  F4 params2;       // x fold scale, y min radius, z fixed radius (or the bicomplex Julia slice), w step scale
  F4 julia_c;       // quaternion constant / Kleinian and Apollonian offset / Koch half-thickness x
  I4 meta;          // x iterations, y max_steps, z material, w program
  F4 params3;       // x inversion radius, y similarity scale, z min radius, w box limit
  I4 meta2;         // x quaternion variant, y Mandelbox rotation on, z warp count, w polyhedral fold mode
  F4 warp[16];      // Phase G: kind, axis code, amount, amount2
};
static_assert(sizeof(GOslSdf) == 400, "OslSdf layout drifted from kernels.metal");

struct GTexture {
  F4 a;       // rgb color A, w kind
  F4 b;       // rgb color B, w noise contract group (0 value, 1..9 Procedural)
  F4 scale;   // xyz scale
  F4 offset;  // xyz offset
  F4 rot;     // xyz Euler radians
  F4 params;  // x octaves, y lacunarity, z gain, w seed
  F4 extra;   // x image index, y wrap, z color space, w projection
  F4 noise_a;     // per-group parameter block A
  F4 noise_b;     // per-group parameter block B
  F4 noise_meta;  // x family, y cyclic, zw reserved
};

struct GImage {
  int width = 0;
  int height = 0;
  int offset = 0;  // reserved; OV4b samples MTLTexture, not a pixel stream
  int pad = 0;
};

// P4 MetalFX seam frame (mirrors kernels.metal `DenoiseFrame`). `flags` names
// which optional guide buffers were supplied: bit 0 albedo, 1 normal, 2 depth,
// 3 motion.
struct GDenoiseFrame {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t flags = 0;
  float pre_exposure = 1.0f;
};
static_assert(sizeof(GDenoiseFrame) == 16, "DenoiseFrame layout drifted");

// P5 per-hit Shader Tree op (mirrors kernels.metal `LayerOp`).
struct GLayerOp {
  int kind = 0;        // 0 begin, 1 end, 2 layer
  int effect = 0;      // LayerEffect
  int blend = 0;       // LayerBlend
  int mask = -1;       // texture index or -1
  int texture = -1;    // effect texture index or -1
  int jump = -1;       // begin: absolute matching end
  int has_effect = 0;
  int has_value = 0;
  float opacity = 1.0f;
  float value = 0.0f;
  int pad0 = 0;
  int pad1 = 0;
  F4 color;
};
static_assert(sizeof(GLayerOp) == 64, "LayerOp layout drifted from kernels.metal");

struct GMaterial {
  F4 albedo;   // rgb albedo, w inline roughness
  F4 specular; // rgb dielectric F0, w model
  F4 transmission; // rgb Beer tint color, w transmission weight
  F4 media;        // x ior, y transmissionDepth, z fakeShadows (0/1),
                   // w diffuse model (0 Lambert, 1 OrenNayar)
  F4 dispersion;   // x Cauchy A, y Cauchy B (nm^2), z scale,
                   // w sheen roughness (B2b)
  F4 sheen;        // rgb sheen color, w sheen weight (B2b)
  F4 coat;         // x roughness, y ior, z darkening, w weight (B2b)
  F4 surface;      // x round edges radius, y roundness (Phase H),
                   // z diffuse roughness (-1 = glossy fallback),
                   // w metalness (MaterialX mix; 0 legacy)
  F4 emission;     // rgb emission color, w weight (N2/OV3)
  F4 detail;       // x bump strength, y normal scale,
                   // z coat bump strength, w coat normal scale (B3)
  int albedo_tex = -1;
  int roughness_tex = -1;
  int specular_tex = -1;
  int bump_tex = -1;
  int normal_tex = -1;
  int coat_bump_tex = -1;
  int coat_normal_tex = -1;
  int pad = 0;
  // Generated MaterialX program (mirrors kernels.metal `Material.shader`):
  // x = index into the linked visible-entry table, -1 = legacy flat material.
  // The kernel ignores it today, but the field is part of the record;
  // omitting it shifts every material slot after the first.
  I4 shader{-1, -1, -1, -1};
  // P5 per-hit layer program (mirrors `Material.layers`): x = first LayerOp,
  // y = count, zw reserved. A count of zero is the historical path.
  I4 layers{-1, 0, 0, 0};
};

// OV1 compact geometry split (docs/design/34 §4 OV1): traversal reads 48 B of
// positions; shading reads the 128 B record once per hit. Buffers are emitted
// in BVH leaf order, so a leaf is one contiguous range and `order[]` is gone.
struct GTriGeom {
  F4 v0, v1, v2;
};

struct GTriShade {
  F4 sn0, sn1, sn2;
  F2 uv0, uv1, uv2;
  int material = 0;
  int mesh = 0;
  F4 e0, e1, e2;
};

struct GNode {
  float lo[3];           // xyz bounds
  float hi[3];           // xyz bounds
  int left = -1;         // internal: left child (right = left + 1); -1 = leaf
  // Leaf: low 24 bits = first triangle, high 8 bits = count. Internal: 0.
  uint32_t start_count = 0;
};

inline uint32_t node_start_count(int tri_start, int tri_count) {
  return (uint32_t(tri_start) & 0xFFFFFFu) |
         ((uint32_t(tri_count) & 0xFFu) << 24);
}

struct GMeshRef {
  int root = 0;
  int smooth_shading = 0;  // Phase B2a flag (0/1)
  int material = 0;        // mesh material slot, for the shadow-ray gate
  int pad2 = 0;
  F4 i0, i1, i2;  // world -> object affine rows
};

// Mirrors kernels.metal `Light`: nine float4 = 144 bytes. OV3 moved the light
// records out of the frame into one device buffer selected through the CDF in
// `sample.x`; there is no fixed count.
struct GLight {
  F4 position_range;
  F4 direction_type;
  F4 color_intensity;
  F4 right_samples;   // xyz sample basis, w taps (shadow samples)
  F4 up_softness;     // xyz sample basis, w shadow softness
  F4 size_cone;
  F4 weights_bias;    // x diffuse, y specular, z shadow bias
  F4 two_sided;       // x two-sided, y bounce card, z shadows
  F4 sample;          // x CDF upper bound, y area, z triangle id, w kind
};
static_assert(sizeof(GLight) == 144, "Light layout drifted from kernels.metal");

// S1b per-light vote observation. Mirrors `LightVoteObs` in kernels.metal and
// `LightVoteObservation` in light_votes.h (8 B: light id + quantized lum).
struct GLightVoteObs {
  uint32_t light;
  uint32_t qlum;
};
static_assert(sizeof(GLightVoteObs) == 8,
              "LightVoteObs layout drifted from light_votes.h");

// OV3.5 caustic photon map (docs/design/36). Mirrors kernels.metal `Photon`
// and `CausticParams`. The gather reads position and flux; direction is not
// stored.
struct GPhoton {
  F4 p;     // xyz receiver position, w band
  F4 flux;  // rgb spectral power
};
static_assert(sizeof(GPhoton) == 32, "Photon layout drifted from kernels.metal");

struct GCausticParams {
  F4 v0;  // x radius, y bucket count, z photon count, w max bounces
  F4 v1;  // xyz scene center, w directional margin
  F4 v2;  // x vote strength, y aimed cap, z vote capacity, w reserved
};
static_assert(sizeof(GCausticParams) == 48,
              "CausticParams layout drifted from kernels.metal");

// LT2 vote ring (docs/design/58 §2), mirroring kernels.metal `PhotonVote`.
// The record is 16-byte aligned, so it is 32 B; the atomic cursor lives in its
// own binding so the vote records stay a plain copyable type.
struct GPhotonVote {
  F4 p;     // xyz voted receiver position, w unused
  uint32_t seq;
  uint32_t pad0;
  uint32_t pad1;
  uint32_t pad2;
};
static_assert(sizeof(GPhotonVote) == 32,
              "PhotonVote layout drifted from kernels.metal");

struct GEnvRecord {
  F4 sky;         // rgb radiance; advanced: raw sky (4-color horizon), w intensity
  F4 ground;      // rgb radiance; basic: pre-folded ground (4-color horizon)
  F4 tint;        // rgb tint, w rotation radians
  F4 horizon;     // rgb horizon, w has_horizon
  F4 background;  // rgb background color, w background intensity
  I4 advance;     // x advanced, y image index, z procedural, w background visible
  I4 flags;       // x selected, y emits, z four_color, w reserved
  F4 zenith;      // 4-color: rgb zenith, w sky exponent
  F4 nadir;       // 4-color: rgb nadir, w ground exponent
};
static_assert(sizeof(GEnvRecord) == 144,
              "EnvRecord layout drifted from kernels.metal");

// Environment-IS CDF header appended after the four EnvRecords in `env_buf`
// (docs/design/66 §6.2). Mirrors `EnvCdfHeader` in kernels.metal.
struct GEnvCdfHeader {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t valid = 0;
  uint32_t reserved = 0;
  float scale = 0.0f;
  float total = 0.0f;
  float pad0 = 0.0f;
  float pad1 = 0.0f;
};
static_assert(sizeof(GEnvCdfHeader) == 32,
              "EnvCdfHeader layout drifted from kernels.metal");
static_assert(sizeof(GEnvCdfHeader) == sizeof(EnvironmentCdfHeader),
              "host CDF header drifted from the upload mirror");

struct GFrame {
  F4 cam_pos, cam_fwd, cam_right, cam_up;
  F4 sun_dir;    // xyz direction
  F4 sun_color;  // rgb color, w intensity
  F4 sky;        // rgb color, w intensity
  F4 ground;     // rgb color
  float half_h = 0;
  float aspect = 1;
  float focus_dist = 0;
  float focal_len_mm = 35;
  float fstop = 0;
  float gi_clamp_value = 1;
  unsigned aov_mask = 0;  // bit 0 normal, 1 depth, 2 material, 3 albedo
  int image_count = 0;
  int width = 0, height = 0, bounces = 2;
  int has_sphere = 0, sphere_count = 0, plane_count = 0, tri_count = 0;
  int node_count = 0, order_count = 0, mesh_count = 0, pass_index = 0;
  int spp_per_pass = 1, material_count = 0, texture_count = 0, gi_clamp = 0;
  int traversal = 0;  // 0 = software BVH, 1 = hardware acceleration structure
  F2 inv_res;   // 1/width, 1/height
  unsigned long long sample_offset = 0;  // first global sample-stream index
  F4 adaptive;  // x enable, y strength, z min samples, w reserved
  F4 lens;      // x aperture aspect, y blades, z rotation rad, w roundedness
  F4 camera2;   // x ortho, y ortho width, z shift x, w shift y
  F4 camera3;   // x lens distortion, y near clip, z far clip, w pixel aspect
  F4 camera4;   // x optical vignette distance (m), y scale, z Seidel flag, w
                // perspective shift y (normalized half-height film units)
  F4 camera5;   // x spherical, y coma, z astigmatism, w field curvature
  I4 env0;    // x lights, y indirect emits, z selected mask, w emit mask
  F4 env1;      // reserved (was rotation, tint)
  F4 env2;      // reserved (was background/procedural/horizon)
  F4 env3;      // reserved (was horizon)
  F4 env4;      // reserved (was ground)
  F4 env5;      // reserved (was background color)
  I4 budgets;     // LT1: x diffuse, y glossy, z specular, w reserved
  F4 transport;   // LT1: x Russian-roulette power, y/z gates, w firefly clamp
  I4 sdf;         // M0: x procedural SDF count, yzw reserved
  F4 lens2;       // C3f: x aperture edge, y central obstruction, zw reserved
  // Realistic lens (design 25 §6g). Mirrors `Frame.lens_surf/lens_meta*`:
  // surfaces in film→object order, prepared focus/pupil scalars, film extent.
  F4 lens_surf[kMaxLensSurfaces];
  I4 lens_meta;
  F4 lens_meta2;
  F4 lens_meta3;
};

static_assert(sizeof(GSphere) == 32, "Sphere layout drifted from kernels.metal");
static_assert(sizeof(GPlane) == 16, "Plane layout drifted from kernels.metal");
static_assert(sizeof(GTriGeom) == 48, "TriGeom layout drifted from kernels.metal");
static_assert(sizeof(GTriShade) == 128, "TriShade layout drifted from kernels.metal");
static_assert(sizeof(GTexture) == 160, "Texture layout drifted from kernels.metal");
static_assert(sizeof(GImage) == 16, "ImageDesc layout drifted from kernels.metal");
static_assert(sizeof(GMaterial) == 224, "Material layout drifted from kernels.metal");
static_assert(sizeof(GNode) == 32, "Node layout drifted from kernels.metal");
static_assert(sizeof(GMeshRef) == 64, "MeshRef layout drifted from kernels.metal");
static_assert(sizeof(GFrame) == 704, "Frame layout drifted from kernels.metal");

// Film resolve frame (native MSL entry `resolve_film` in kernels.metal). This
// is a separate, smaller contract from the transport Frame; it is not a
// subset of the same buffer.
struct GFilmFrame {
  uint32_t width = 0;   // output/display extent
  uint32_t height = 0;  // output/display extent
  uint32_t sample_count = 0;  // uniform count when adaptive == 0
  uint32_t adaptive = 0;      // 0 = uniform count, 1 = counts[idx].z
  uint32_t film_stride = 3;
  uint32_t scale = 1;  // F3 internal multiplier: 1, 2, or 4
  uint32_t pad0 = 0, pad1 = 0;
};
static_assert(sizeof(GFilmFrame) == 32, "Film frame layout drifted from kernels.metal");

// OV6/R1 display tail (native MSL entry `display_film` in kernels.metal).
// `flags` bit 0 is dither; `out_stride` is 4 for the RGBA8 blit source the
// shell consumes. PF6 grows the struct with the post chain layout and effect
// knobs; the tail ignores everything after `out_stride`. Mirrors the MSL
// `DisplayFrame` layout.
struct GDisplayFrame {
  uint32_t width = 0;        // output/display extent
  uint32_t height = 0;
  uint32_t film_width = 0;   // resolved source film extent
  uint32_t film_height = 0;
  float exposure = 1.0f;
  uint32_t display = 1;  // 0 = Linear, 1 = sRGB, 2 = ACES
  uint32_t flags = 0;
  float dither_strength = 1.0f;
  uint32_t film_stride = 3;
  uint32_t out_stride = 4;

  // PF6 chain layout (float offsets into the shared chain buffer).
  uint32_t bloom_levels = 0;
  uint32_t glare_levels = 0;
  uint32_t mip_count = 0;
  uint32_t stage_flags = 0;
  float stage_gate = 0.0f;
  float bloom_power = 0.0f;
  float glare_power = 0.0f;
  float flare_strength = 0.0f;
  float flare_extent = 1.0f;
  float chroma_shift = 0.0f;
  float chroma_mask = 1.0f;
  float bloom_spectral_intensity = 0.0f;
  float bloom_spectral_shift = 0.0f;
  float glare_spectral_intensity = 0.0f;
  float glare_spectral_shift = 0.0f;
  uint32_t bloom_blur_radius = 1;
  uint32_t glare_ray_amount = 1;
  uint32_t glare_fan = 1;
  float glare_angle_deg = 0.0f;
  float glare_blur_deg = 0.0f;
  float flare_aspect = 1.0f;
  uint32_t flare_blades = 0;
  float flare_rotation = 0.0f;
  float flare_roundedness = 0.0f;
  uint32_t current_level = 0;
  uint32_t current_ray = 0;
  uint32_t seed_offset = 0;
  uint32_t low_offset = 0;
  uint32_t scratch_offset = 0;
  uint32_t sources_offset = 0;
  uint32_t acc_offset = 0;
  uint32_t work_offset = 0;
  uint32_t ca_offset = 0;
  float vignette_strength = 0.0f;  // PF8: 0 = identity, floored at 1/255
  uint32_t mip_offset[shader::kDisplayMaxMips] = {};
  uint32_t mip_width[shader::kDisplayMaxMips] = {};
  uint32_t mip_height[shader::kDisplayMaxMips] = {};
};
static_assert(sizeof(GDisplayFrame) == shader::kDisplayFrameBytes,
              "Display frame layout drifted from kernels.metal");

// ── shader manifest (build/shader_manifest.json) ────────────────────────────
//
// The manifest is generated by tools/gen_metal_manifest.py from the
// Metal-native contract in src/gpu/entries.json. device.mm validates the
// entries it dispatches against include/tetopath/shader_contract.h at init; a
// mismatch is a hard error before any buffer is bound.

struct ShaderBinding {
  uint32_t set = 0;
  uint32_t binding = 0;
  uint32_t msl_index = 0;
  std::string type;
  std::string role;
  bool optional = false;
  uint32_t dummy_bytes = 0;
};

struct ShaderFunctionConstant {
  uint32_t index = 0;
  std::string name;
  std::string type;
};

struct ShaderEntry {
  std::string name;
  std::string role;
  std::string origin;
  uint32_t workgroup[3] = {0, 0, 0};
  std::vector<ShaderBinding> bindings;
  std::vector<std::pair<std::string, uint32_t>> structs;
  std::vector<ShaderFunctionConstant> function_constants;
};

struct ShaderManifest {
  uint32_t schema = 0;
  uint32_t contract_version = 0;
  std::string contract_hash;
  std::vector<ShaderEntry> entries;
};

const ShaderEntry* manifest_entry(const ShaderManifest& m, const char* name) {
  for (const auto& e : m.entries)
    if (e.name == name) return &e;
  return nullptr;
}

uint32_t entry_struct_size(const ShaderEntry& e, const char* name) {
  for (const auto& kv : e.structs)
    if (kv.first == name) return kv.second;
  return 0;
}

bool read_text_file(const std::string& path, std::string* out, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (err) *err = "cannot read " + path;
    return false;
  }
  std::ostringstream ss;
  ss << f.rdbuf();
  *out = ss.str();
  return true;
}

bool load_shader_manifest(const std::string& path, ShaderManifest* out,
                          std::string* err) {
  std::string text;
  if (!read_text_file(path, &text, err)) return false;
  std::string parse_err;
  json::ValuePtr root = json::parse(text, &parse_err);
  if (!root || !root->is_object()) {
    if (err) *err = "not a JSON object" + (parse_err.empty() ? "" : ": " + parse_err);
    return false;
  }
  out->schema = uint32_t(root->d("schema"));
  out->contract_version = uint32_t(root->d("contract_version"));
  out->contract_hash = root->s("contract_hash");
  json::ValuePtr entries = root->at("entries");
  if (!entries || entries->kind != json::Value::kArray) {
    if (err) *err = "missing entries[]";
    return false;
  }
  for (const auto& ev : entries->arr) {
    if (!ev || !ev->is_object()) {
      if (err) *err = "entries[] contains a non-object";
      return false;
    }
    ShaderEntry e;
    e.name = ev->s("name");
    e.role = ev->s("role");
    e.origin = ev->s("origin");
    if (e.name.empty()) {
      if (err) *err = "entry with empty name";
      return false;
    }
    json::ValuePtr wg = ev->at("workgroup_size");
    if (wg && wg->kind == json::Value::kArray) {
      for (size_t i = 0; i < 3 && i < wg->arr.size(); ++i)
        e.workgroup[i] = uint32_t(wg->arr[i]->num);
    }
    json::ValuePtr st = ev->at("structs");
    if (st && st->is_object()) {
      for (const auto& kv : st->obj)
        e.structs.emplace_back(kv.first, uint32_t(kv.second->num));
    }
    json::ValuePtr bs = ev->at("bindings");
    if (!bs || bs->kind != json::Value::kArray) {
      if (err) *err = e.name + ": missing bindings[]";
      return false;
    }
    for (const auto& bv : bs->arr) {
      if (!bv || !bv->is_object()) {
        if (err) *err = e.name + ": bindings[] contains a non-object";
        return false;
      }
      ShaderBinding b;
      b.set = uint32_t(bv->d("set"));
      b.binding = uint32_t(bv->d("binding"));
      b.msl_index = uint32_t(bv->d("msl_index"));
      b.type = bv->s("type");
      b.role = bv->s("role");
      b.optional = bv->boolean_of("optional");
      b.dummy_bytes = uint32_t(bv->d("dummy_bytes"));
      e.bindings.push_back(std::move(b));
    }
    json::ValuePtr fcs = ev->at("function_constants");
    if (!fcs || fcs->kind != json::Value::kArray) {
      if (err) *err = e.name + ": missing function_constants[]";
      return false;
    }
    for (const auto& fv : fcs->arr) {
      if (!fv || !fv->is_object()) {
        if (err) *err = e.name + ": function_constants[] contains a non-object";
        return false;
      }
      ShaderFunctionConstant fc;
      fc.index = uint32_t(fv->d("index"));
      fc.name = fv->s("name");
      fc.type = fv->s("type");
      e.function_constants.push_back(std::move(fc));
    }
    out->entries.push_back(std::move(e));
  }
  return true;
}

bool check_binding_table(const ShaderEntry& e, const shader::BindingSpec* specs,
                         size_t count, std::string* err) {
  if (e.bindings.size() != count) {
    if (err)
      *err = "manifest: " + e.name + " has " + std::to_string(e.bindings.size()) +
             " bindings, contract says " + std::to_string(count);
    return false;
  }
  for (size_t i = 0; i < count; ++i) {
    const shader::BindingSpec& s = specs[i];
    const ShaderBinding* found = nullptr;
    for (const auto& b : e.bindings) {
      if (b.set == s.set && b.binding == s.binding) {
        found = &b;
        break;
      }
    }
    if (!found) {
      if (err)
        *err = "manifest: " + e.name + " missing set " + std::to_string(s.set) +
               " binding " + std::to_string(s.binding) + " (" + s.role + ")";
      return false;
    }
    if (found->msl_index != s.msl_index || found->type != s.type ||
        found->role != s.role || found->optional != s.optional ||
        found->dummy_bytes != s.dummy_bytes) {
      if (err)
        *err = "manifest: " + e.name + " set " + std::to_string(s.set) +
               " binding " + std::to_string(s.binding) + " (" + s.role +
               ") disagrees with shader_contract.h";
      return false;
    }
  }
  return true;
}

bool check_function_constants(const ShaderEntry& e,
                              const std::vector<uint32_t>& expected,
                              std::string* err) {
  if (e.function_constants.size() != expected.size()) {
    if (err)
      *err = "manifest: " + e.name + " has " +
             std::to_string(e.function_constants.size()) +
             " function constants, contract says " +
             std::to_string(expected.size());
    return false;
  }
  for (const auto& fc : e.function_constants) {
    if (fc.index >= shader::kFunctionConstantCount) {
      if (err)
        *err = "manifest: " + e.name + " function constant index " +
               std::to_string(fc.index) + " is outside the contract";
      return false;
    }
    if (fc.type != "bool" ||
        fc.name != shader::kFunctionConstantNames[fc.index]) {
      if (err)
        *err = "manifest: " + e.name + " function constant " + fc.name +
               " (index " + std::to_string(fc.index) +
               ") disagrees with shader_contract.h";
      return false;
    }
    bool listed = false;
    for (uint32_t index : expected) listed = listed || index == fc.index;
    if (!listed) {
      if (err)
        *err = "manifest: " + e.name + " declares function constant " +
               fc.name + " that this entry does not consume";
      return false;
    }
  }
  for (uint32_t index : expected) {
    bool found = false;
    for (const auto& fc : e.function_constants)
      found = found || fc.index == index;
    if (!found) {
      if (err)
        *err = "manifest: " + e.name + " is missing function constant " +
               shader::kFunctionConstantNames[index];
      return false;
    }
  }
  return true;
}

bool validate_shader_manifest(const ShaderManifest& m, std::string* err) {
  if (m.schema != shader::kContractSchema) {
    if (err)
      *err = "schema " + std::to_string(m.schema) + ", expected " +
             std::to_string(shader::kContractSchema);
    return false;
  }
  if (m.contract_version != shader::kContractVersion) {
    if (err)
      *err = "contract_version " + std::to_string(m.contract_version) +
             ", expected " + std::to_string(shader::kContractVersion);
    return false;
  }
  const ShaderEntry* transport = manifest_entry(m, shader::kTransportEntry);
  if (!transport) {
    if (err) *err = std::string("entry ") + shader::kTransportEntry + " missing";
    return false;
  }
  if (!check_binding_table(*transport, shader::kTransportBindings,
                           shader::kTransportBindingCount, err))
    return false;
  {
    std::vector<uint32_t> all;
    for (uint32_t i = 0; i < shader::kFunctionConstantCount; ++i)
      all.push_back(i);
    if (!check_function_constants(*transport, all, err)) return false;
  }
  if (entry_struct_size(*transport, "Frame") != shader::kTransportFrameBytes ||
      entry_struct_size(*transport, "TriGeom") != shader::kTriGeomBytes ||
      entry_struct_size(*transport, "TriShade") != shader::kTriShadeBytes ||
      entry_struct_size(*transport, "Node") != shader::kNodeBytes ||
      entry_struct_size(*transport, "Material") != shader::kMaterialBytes ||
      entry_struct_size(*transport, "Texture") != shader::kTextureBytes ||
      entry_struct_size(*transport, "OslSdf") != shader::kSdfBytes ||
      entry_struct_size(*transport, "Light") != shader::kLightBytes) {
    if (err) *err = "manifest: transport struct sizes disagree with shader_contract.h";
    return false;
  }
  if (transport->workgroup[0] != shader::kWorkgroupX ||
      transport->workgroup[1] != shader::kWorkgroupY ||
      transport->workgroup[2] != 1) {
    if (err) *err = "manifest: transport workgroup size disagrees with shader_contract.h";
    return false;
  }

  const ShaderEntry* film = manifest_entry(m, shader::kFilmEntry);
  if (!film) {
    if (err) *err = std::string("entry ") + shader::kFilmEntry + " missing";
    return false;
  }
  if (!check_binding_table(*film, shader::kFilmBindings,
                           shader::kFilmBindingCount, err))
    return false;
  if (!check_function_constants(*film, {shader::kFcAdaptive}, err))
    return false;
  if (entry_struct_size(*film, "FilmFrame") != shader::kFilmFrameBytes) {
    if (err) *err = "manifest: film FilmFrame size disagrees with shader_contract.h";
    return false;
  }
  if (film->workgroup[0] != shader::kWorkgroupX ||
      film->workgroup[1] != shader::kWorkgroupY ||
      film->workgroup[2] != 1) {
    if (err) *err = "manifest: film workgroup size disagrees with shader_contract.h";
    return false;
  }

  const ShaderEntry* caustic = manifest_entry(m, shader::kCausticTraceEntry);
  if (caustic &&
      !check_function_constants(
          *caustic, {shader::kFcImages, shader::kFcMeshBvh}, err))
    return false;

  return true;
}

F4 f4(const Vec3& v, float w = 0.0f) {
  return F4{float(v.x), float(v.y), float(v.z), w};
}

F4 f4(const Vec4& v) {
  return F4{float(v.x), float(v.y), float(v.z), float(v.w)};
}

// Flatten one plan texture into the shared GPU record. Used by the transport
// texture table and, since PF8, by the CA mask pin's single-record binding.
GTexture plan_to_gtexture(const PlanTexture& pt) {
  GTexture g;
  g.a = f4(pt.color_a, float(int(pt.kind)));
  if (pt.kind == kTextureScratches) {
    // Scratches reuse the noise/color payload: b.x curvature, b.w pattern
    // rotation; params = layers, frequency, steps, seed (docs/architecture/12
    // §2). Mirrored by eval_scratches in kernels.metal.
    g.b = F4{float(pt.scratches_curvature), 0.0f, 0.0f,
             float(pt.scratches_rotation)};
    g.params = F4{float(pt.scratches_layers), float(pt.scratches_frequency),
                  float(pt.scratches_steps), float(pt.seed)};
  } else {
    g.b = f4(pt.color_b, float(int(pt.noise_type)));
    g.params = F4{float(pt.octaves), float(pt.lacunarity), float(pt.gain),
                  float(pt.seed)};
  }
  g.scale = f4(pt.scale);
  g.offset = f4(pt.offset);
  g.rot = f4(pt.rotation);
  g.extra = F4{float(pt.image), float(pt.wrap), float(pt.color_space),
               float(pt.projection)};
  g.noise_a = f4(pt.noise_params_a);
  g.noise_b = f4(pt.noise_params_b);
  g.noise_meta = F4{float(pt.noise_family), pt.noise_cyclic ? 1.0f : 0.0f,
                    0.0f, 0.0f};
  return g;
}

// Camera-only view of a plan (docs/design/57 LV1b). A retained plan keeps the
// camera it was translated with; a camera restart applies the transient
// viewport override here instead of rebuilding the plan. Only the scalar camera
// fields are copied, so this never walks the mesh/material tables.
EnginePlan camera_view_plan(const EnginePlan& plan,
                            const CameraOverride& override) {
  EnginePlan view;
  view.cam_name = plan.cam_name;
  view.cam_pos = plan.cam_pos;
  view.cam_target = plan.cam_target;
  view.cam_up = plan.cam_up;
  view.fov = plan.fov;
  view.focal_len_mm = plan.focal_len_mm;
  view.film_w_mm = plan.film_w_mm;
  view.fstop = plan.fstop;
  view.focus_dist = plan.focus_dist;
  view.focal_canonical = plan.focal_canonical;
  view.ortho = plan.ortho;
  view.ortho_width = plan.ortho_width;
  view.lens_shift_x = plan.lens_shift_x;
  view.lens_shift_y = plan.lens_shift_y;
  view.pixel_aspect = plan.pixel_aspect;
  view.perspective_correction = plan.perspective_correction;
  view.lens_distortion = plan.lens_distortion;
  view.near_clip = plan.near_clip;
  view.far_clip = plan.far_clip;
  view.optical_vignette_distance = plan.optical_vignette_distance;
  view.optical_vignette_scale = plan.optical_vignette_scale;
  view.seidel_aberrations = plan.seidel_aberrations;
  view.spherical_aberration = plan.spherical_aberration;
  view.coma = plan.coma;
  view.astigmatism = plan.astigmatism;
  view.field_curvature = plan.field_curvature;
  view.aperture_aspect = plan.aperture_aspect;
  view.aperture_blades = plan.aperture_blades;
  view.aperture_rotation_deg = plan.aperture_rotation_deg;
  view.aperture_roundedness = plan.aperture_roundedness;
  view.aperture_edge = plan.aperture_edge;
  view.central_obstruction = plan.central_obstruction;
  view.realistic_lens = plan.realistic_lens;
  view.lens_name = plan.lens_name;
  view.lens = plan.lens;
  view.lens_film_mm = plan.lens_film_mm;
  view.lens_k_chief = plan.lens_k_chief;
  view.lens_k_pupil = plan.lens_k_pupil;
  view.lens_stop_radius_m = plan.lens_stop_radius_m;
  view.lens_pinhole = plan.lens_pinhole;
  if (!override.enabled) return view;
  // Mirrors build_engine_plan's viewport override: position/target/up/fov and
  // orthographic shape replace the document camera, while DOF, lens shift, lens
  // distortion, and the canonical focal-length path are disabled for
  // navigation.
  view.cam_name = "viewport";
  view.cam_pos = override.position;
  view.cam_target = override.target;
  view.cam_up = override.up;
  view.ortho = override.ortho;
  view.fov = override.fov;
  view.ortho_width = override.ortho_width;
  view.focal_canonical = false;
  view.fstop = 0.0;
  view.lens_shift_x = 0.0;
  view.lens_shift_y = 0.0;
  view.pixel_aspect = 1.0;
  view.perspective_correction = false;
  view.perspective_shift_y = 0.0;
  view.lens_distortion = 0.0;
  view.near_clip = 0.0;
  view.far_clip = 0.0;
  view.optical_vignette_distance = 0.0;
  view.optical_vignette_scale = 1.0;
  view.seidel_aberrations = false;
  view.spherical_aberration = 0.0;
  view.coma = 0.0;
  view.astigmatism = 0.0;
  view.field_curvature = 0.0;
  view.aperture_edge = 0.0;
  view.central_obstruction = 0.0;
  view.realistic_lens = false;
  view.lens = LensPrescription{};
  view.lens_name = "Off";
  view.lens_film_mm = 0.0;
  view.lens_k_chief = 0.0;
  view.lens_k_pupil = 0.0;
  view.lens_stop_radius_m = 1e-7;
  view.lens_pinhole = true;
  return view;
}

// ── device + pipeline bootstrap ─────────────────────────────────────────────

// LV1b (docs/design/57 §4 LV1): everything a render needs that depends on the
// scene content but not on the camera. One state is retained under
// `RenderOptions::plan_key`; a camera-only restart reuses the translated plan,
// every flattened GPU buffer, the acceleration structure, and the AOV/accum
// storage, then zeroes the accumulation buffers. `key == 0` means no retention.
struct GpuSceneState {
  unsigned long long key = 0;
  // LM3 (docs/design/59 §4.3): per-domain identities. `key` remains the
  // all-or-nothing identity; these let a shading/light edit rebind only the
  // changed domain. `light_stream_key` hashes the flattened light table (sun +
  // emissive triangles), so an emission edit rebuilds lights even though the
  // document's `lights` hash only covers the sun.
  unsigned long long geometry_key = 0;
  unsigned long long placement_key = 0;
  unsigned long long shading_key = 0;
  unsigned long long light_key = 0;
  unsigned long long light_stream_key = 0;
  EnginePlan plan;
  int width = 0;
  int height = 0;
  int scale = 1;  // F3 internal film multiplier
  unsigned aov_mask = 0;
  bool adaptive = false;
  bool want_hw = false;
  bool want_geometry = false;
  bool want_surface = false;
  size_t pixel_count = 0;
  int sphere_count = 0;
  int plane_count = 0;
  int sdf_count = 0;
  int tri_count = 0;
  int node_count = 0;
  int mesh_count = 0;
  int material_count = 0;
  int texture_count = 0;
  int layer_op_count = 0;
  int image_count = 0;
  int light_count = 0;
  long long as_primitives = 0;
  long long image_bytes = 0;

  id<MTLBuffer> sphere_buf = nil;
  id<MTLBuffer> plane_buf = nil;
  id<MTLBuffer> sdf_buf = nil;
  id<MTLBuffer> tri_geom_buf = nil;
  id<MTLBuffer> node_buf = nil;
  id<MTLBuffer> tri_shade_buf = nil;
  id<MTLBuffer> mesh_buf = nil;
  id<MTLBuffer> material_buf = nil;
  id<MTLBuffer> layer_op_buf = nil;
  // O4 Stage A OSL dispatch: the plan-wide concatenation of each program's
  // `constant` block. `Material.shader.y` is the byte offset. Null on the
  // fixed path, where no material names a program.
  id<MTLBuffer> osl_param_buf = nil;
  // Stage B closure transport (docs/design/29 §5.5): one 400-byte packet per
  // internal pixel for the duration of a dispatch, and a host-read diagnostic
  // word. Both remain nil when the plan has no closure program, so the fixed
  // and Stage A paths allocate nothing.
  id<MTLBuffer> osl_closure_packets = nil;
  id<MTLBuffer> osl_closure_status = nil;
  size_t osl_closure_pixels = 0;
  // O2 `printf` debug ring (docs/design/29 §3): shared, host-readable records.
  // Reset per dispatch; the transport kernel never writes stdout. Allocated
  // once per device and rebound through `OslResources` id 70.
  id<MTLBuffer> osl_print_ring = nil;
  // O4 Stage A texture transport (docs/design/29 §5.5): one nested argument
  // table per plan program (same index as `plan.osl_programs`; nil when the
  // program has no texture bindings) and the MTLTextures those tables own.
  // `osl_texture_set_hash` covers the program set plus the decoded pixels so a
  // progressive/retained render does not re-upload an unchanged image set.
  std::vector<id<MTLBuffer>> osl_texture_tables;
  std::vector<id<MTLTexture>> osl_textures;
  uint64_t osl_texture_set_hash = 0;
  id<MTLBuffer> light_buf = nil;
  id<MTLBuffer> tri_light_buf = nil;
  id<MTLBuffer> env_buf = nil;
  id<MTLBuffer> texture_buf = nil;
  id<MTLBuffer> image_buf = nil;
  id<MTLBuffer> image_arg_buf = nil;
  id<MTLBuffer> accum = nil;
  id<MTLBuffer> film_buf = nil;
  id<MTLBuffer> adaptive_state = nil;
  id<MTLBuffer> aov_geometry = nil;
  id<MTLBuffer> aov_surface = nil;
  // TV2: volume samples (binding 23/NRC slot) and volume AOV sums (binding
  // 24/NRC slot). The payload blob is cached so a retained plan can reuse the
  // buffers instead of re-uploading a plume every progressive pass.
  bool volume_active = false;
  std::vector<float> volume_blob;
  id<MTLBuffer> volume_values = nil;
  id<MTLBuffer> volume_aov = nil;
  id<MTLAccelerationStructure> acceleration = nil;
  std::vector<id<MTLTexture>> bound_textures;

  // OV3.5 caustic map storage. The map itself is rebuilt per batch; the
  // buffers are content-sized and survive a camera restart.
  bool caustics_run = false;
  long long caustic_requested_count = 0;
  int caustic_bucket_count = 0;
  id<MTLBuffer> caustic_photon_buf = nil;
  id<MTLBuffer> caustic_head_buf = nil;
  id<MTLBuffer> caustic_next_buf = nil;
  id<MTLBuffer> caustic_counter_buf = nil;
  // LT2 (docs/design/58 §2): vote ring and its atomic write cursor.
  id<MTLBuffer> caustic_vote_buf = nil;
  id<MTLBuffer> caustic_vote_count_buf = nil;
};

struct Pipeline {
  id<MTLDevice> device = nil;
  id<MTLCommandQueue> queue = nil;
  id<MTLLibrary> library = nil;
  // Keyed by ShaderKey::hash(): OV4 compiles one function-constant variant per
  // valid key, so the entry name is no longer a unique PSO identity.
  NSMutableDictionary<NSNumber*, id<MTLComputePipelineState>>* psos = nil;
  ShaderManifest manifest;
  std::string metallib_path;
  std::string manifest_path;
  std::string error;
  bool ready = false;

  // K2 load path: the library and manifest are synchronous (their contents
  // define the contract), the default PSO is prewarmed off the init thread and
  // joined before the first dispatch. Every registry mutation takes pso_mutex.
  std::mutex pso_mutex;
  std::future<void> prewarm;
  std::once_flag prewarm_join;
  std::atomic<bool> prewarm_done{false};
  std::string prewarm_error;
  std::atomic<int> pso_created{0};
  std::atomic<int> pso_compiled{0};
  std::atomic<bool> first_dispatch_seen{false};

  // OV4 variant accounting. variant_created is indexed by Entry and guarded by
  // pso_mutex; the cap rejects a new compile, never a cached lookup.
  uint32_t variant_cap = shader::kShaderVariantCap;
  int variant_created[shader::kEntryCount] = {};
  double compile_ms = 0;
  double last_compile_ms = 0;

  // H3 binary archive (docs/design/21 K3). The file is keyed by the toolchain
  // identity + contract hash + metallib fingerprint, so a version bump starts
  // cold instead of reading a stale artifact. Every mutation is under
  // pso_mutex.
  id<MTLBinaryArchive> archive = nil;
  std::string archive_path;
  std::string archive_key;
  std::atomic<int> archive_hits{0};
  std::atomic<int> archive_misses{0};
  std::atomic<int> archive_added{0};
  std::atomic<bool> archive_warned{false};
  std::atomic<bool> archive_disabled{false};

  // OV1: one retained primitive acceleration structure. Progressive publishes
  // and benchmark runs reuse it while the position stream is unchanged; a
  // geometry edit changes the key and rebuilds. Guarded because a live view and
  // a still render may share the pipeline.
  std::mutex accel_mutex;
  uint64_t accel_key = 0;
  id<MTLAccelerationStructure> accel = nil;
  id<MTLBuffer> accel_vertices = nil;
  long long accel_primitives = 0;

  // OV4b: uploaded image textures plus the argument-buffer encoder.
  // `image_key` covers every image's dimensions and pixels; a changed image
  // rebuilds the mip chain. Guarded like the acceleration structure because a
  // live view and a still render may share the pipeline.
  std::mutex image_mutex;
  uint64_t image_key = 0;
  NSArray<id<MTLTexture>>* image_textures = nil;
  id<MTLArgumentEncoder> image_encoder = nil;

  // LV1b: one retained content state (plan + flattened buffers + AOV/accum
  // storage). Guarded because a live view and a still render may share the
  // pipeline; each render keeps its own shared_ptr for the duration, so a
  // competing render can replace the slot without invalidating this one.
  std::mutex scene_mutex;
  std::shared_ptr<GpuSceneState> retained_scene;

  // F4 output upsampler (docs/design/34 §4.0j). MetalFX needs private input
  // and output textures plus a scaler configured for exact extents, so retain
  // the last one. Guarded because a live view and a still render may share the
  // pipeline; the scaler is stateless between frames.
  std::mutex upscale_mutex;
  id<MTLFXSpatialScaler> fx_scaler = nil;
  id<MTLTexture> fx_input = nil;
  id<MTLTexture> fx_output = nil;
  int fx_in_w = 0;
  int fx_in_h = 0;
  int fx_out_w = 0;
  int fx_out_h = 0;
  int fx_mode = -1;

  // P4 MetalFX temporal-denoise seam (docs/denoise-options.md Appendix A).
  // One cached scaler and its guide/output textures, rebuilt only when the
  // extent changes. The seam is display-only and opt-in; the default path
  // never touches this state.
  std::mutex denoise_mutex;
  id<MTLFXTemporalDenoisedScaler> dn_scaler = nil;
  id<MTLTexture> dn_color = nil;
  id<MTLTexture> dn_albedo = nil;
  id<MTLTexture> dn_normal = nil;
  id<MTLTexture> dn_depth = nil;
  id<MTLTexture> dn_motion = nil;
  id<MTLTexture> dn_output = nil;
  int dn_w = 0;
  int dn_h = 0;

  // Instrumentation (milliseconds). Written before ready / before the future
  // completes, read after join.
  double locate_ms = 0;
  double library_ms = 0;
  double manifest_ms = 0;
  double prewarm_ms = 0;
  double first_dispatch_ms = 0;

  // AG2 host device configuration (merge slice P2/M2). The descriptor never
  // reaches the kernels; `working_set_budget` is the recommended working set
  // minus the requested reserve, checked before large film allocations.
  DeviceConfig device_config;
  unsigned long long working_set_budget = 0;
};

Pipeline g_pipeline;
std::once_flag g_pipeline_once;

// macOS 26/27 MetalFX teardown quirk: the temporal denoiser's MPSGraph/ANE
// objects deallocate in a framework static destructor that can run after its
// own mutex. Releasing the cached scaler from an atexit handler (registered
// after the framework, so it runs before the framework's destructors) keeps a
// one-shot CLI or gate process from aborting after the last frame. The handler
// is a no-op when the seam never ran.
void release_denoise_resources_at_exit() {
  @autoreleasepool {
    Pipeline& p = g_pipeline;
    std::lock_guard<std::mutex> lock(p.denoise_mutex);
    p.dn_scaler = nil;
    p.dn_color = p.dn_albedo = p.dn_normal = nil;
    p.dn_depth = p.dn_motion = p.dn_output = nil;
    p.dn_w = p.dn_h = 0;
  }
}

// One descriptor per process, installed before the first pipeline init. Reads
// take the mutex so a live view and a still render cannot observe a torn
// config; writes after initialization are refused unless they are identical.
std::mutex g_device_config_mutex;
DeviceConfig g_device_config;
bool g_device_pipeline_started = false;

DeviceConfig device_config_snapshot() {
  std::lock_guard<std::mutex> lock(g_device_config_mutex);
  return g_device_config;
}

// Resolves the descriptor to a real device. The default branch is still
// `MTLCreateSystemDefaultDevice()`, so the no-flag path is unchanged.
id<MTLDevice> select_device_for(const DeviceConfig& config, std::string* err) {
  @autoreleasepool {
    if (config.selection == DeviceSelection::kSystemDefault)
      return MTLCreateSystemDefaultDevice();
    NSArray<id<MTLDevice>>* devices = MTLCopyAllDevices();
    if (!devices || config.device_index >= devices.count) {
      if (err)
        *err = "device index " + std::to_string(config.device_index) +
               " not found (" +
               std::to_string(devices ? devices.count : 0) + " device(s))";
      return nil;
    }
    return devices[config.device_index];
  }
}

id<MTLDevice> current_device(std::string* err) {
  return select_device_for(device_config_snapshot(), err);
}

double ms_since(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now() - start)
      .count();
}

// FNV-1a over an exact byte stream. Used by the LM3 light-domain check: the
// document's light hash covers the sun, but emissive materials also become
// light-table entries. Hashing the flattened records catches that coupling
// without trusting a partial key.
void hash_stream_bytes(std::uint64_t* hash, const void* data, size_t size) {
  const auto* bytes = static_cast<const unsigned char*>(data);
  for (size_t i = 0; i < size; ++i) {
    *hash ^= bytes[i];
    *hash *= 0x100000001B3ull;
  }
}

template <typename T>
std::uint64_t hash_stream(const std::vector<T>& values) {
  std::uint64_t hash = 0xCBF29CE484222325ull;
  const std::size_t count = values.size();
  hash_stream_bytes(&hash, values.data(), count * sizeof(T));
  hash_stream_bytes(&hash, &count, sizeof(count));
  return hash == 0 ? 1 : hash;
}

bool shader_stats_enabled() {
  const char* v = std::getenv("TETOPATH_SHADER_STATS");
  return v && *v && std::strcmp(v, "0") != 0;
}

std::string ns_error(NSError* e) {
  if (!e) return "unknown Metal error";
  return std::string([[e localizedDescription] UTF8String]);
}

std::string executable_dir() {
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  if (size == 0) return {};
  std::vector<char> buf(size + 1, '\0');
  if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
  char resolved[PATH_MAX];
  const char* path = realpath(buf.data(), resolved) ? resolved : buf.data();
  std::string p(path);
  size_t slash = p.find_last_of('/');
  return slash == std::string::npos ? std::string(".") : p.substr(0, slash);
}

// tetopath.metallib is produced by build.sh next to the executable; the app
// bundle keeps it in Contents/Resources. Override with TETOPATH_METALLIB.
std::string find_metallib() {
  // An explicit override is authoritative: if it is wrong, fail instead of
  // silently loading a different library from the search path.
  if (const char* env = std::getenv("TETOPATH_METALLIB")) return env;
  std::vector<std::string> candidates;
  const std::string dir = executable_dir();
  if (!dir.empty()) {
    candidates.push_back(dir + "/tetopath.metallib");
    candidates.push_back(dir + "/../Resources/tetopath.metallib");
  }
  candidates.emplace_back("tetopath.metallib");
  candidates.emplace_back("build/tetopath.metallib");
  for (const auto& c : candidates) {
    if (access(c.c_str(), R_OK) == 0) return c;
  }
  return {};
}

std::string find_shader_manifest() {
  // An explicit override is authoritative; a missing manifest must not fall
  // back to a different one.
  if (const char* env = std::getenv("TETOPATH_SHADER_MANIFEST")) return env;
  std::vector<std::string> candidates;
  const std::string dir = executable_dir();
  if (!dir.empty()) {
    candidates.push_back(dir + "/shader_manifest.json");
    candidates.push_back(dir + "/../Resources/shader_manifest.json");
  }
  candidates.emplace_back("shader_manifest.json");
  candidates.emplace_back("build/shader_manifest.json");
  for (const auto& c : candidates) {
    if (access(c.c_str(), R_OK) == 0) return c;
  }
  return {};
}

// ── H3 binary archive (docs/design/21 §7 K3) ───────────────────────────────
//
// The archive persists function-constant PSO variants across processes. It is
// keyed by the machine/toolchain identity, the manifest contract hash, and a
// fingerprint of the exact metallib, so a toolchain or shader change starts
// cold instead of loading a stale artifact. The cache is an optimization: a
// missing, corrupt, or read-only location warns once and falls back to a
// normal compile. `TETOPATH_DISABLE_CACHE=1` turns the whole path off.

constexpr std::uint64_t kArchiveMaxBytes = 64ull * 1024ull * 1024ull;
constexpr int kArchiveKeepDays = 14;

bool archive_env_disabled() {
  const char* v = std::getenv("TETOPATH_DISABLE_CACHE");
  return v && *v && std::strcmp(v, "0") != 0;
}

bool file_fingerprint(const std::string& path, std::uint64_t* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::uint64_t hash = 0xCBF29CE484222325ull;
  char buf[65536];
  while (f) {
    f.read(buf, sizeof buf);
    const std::streamsize n = f.gcount();
    if (n > 0) hash_stream_bytes(&hash, buf, size_t(n));
  }
  *out = hash == 0 ? 1 : hash;
  return true;
}

std::string archive_default_dir() {
  if (const char* d = std::getenv("TETOPATH_PIPELINE_ARCHIVE_DIR")) {
    if (*d) return d;
  }
  const char* home = std::getenv("HOME");
  if (!home || !*home) return {};
  return std::string(home) + "/Library/Caches/tetopath/pipelines";
}

std::string archive_epoch() {
  const char* v = std::getenv("TETOPATH_PIPELINE_ARCHIVE_EPOCH");
  return v && *v ? std::string(v) : std::string("1");
}

std::string archive_toolchain_identity(id<MTLDevice> device) {
  std::string s;
  const char* name = [[device name] UTF8String];
  s += name ? name : "unknown-gpu";
  s += "|";
  const char* os =
      [[[NSProcessInfo processInfo] operatingSystemVersionString] UTF8String];
  s += os ? os : "unknown-os";
  return s;
}

void archive_warn(Pipeline& p, const std::string& msg) {
  if (p.archive_warned.exchange(true)) return;
  log_line("shader.load: binary archive: %s", msg.c_str());
}

// Delete old archives from this directory. Only the current key is retained
// unconditionally; stale epoch/toolchain files age out so the cache cannot grow
// without bound.
void prune_archives(const std::string& dir, const std::string& keep) {
  std::error_code ec;
  const auto now = std::filesystem::file_time_type::clock::now();
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (ec) return;
    const std::string path = entry.path().string();
    if (path == keep) continue;
    const std::string name = entry.path().filename().string();
    if (name.rfind("pipeline-", 0) != 0) continue;
    if (entry.path().extension() != ".metallibarchive") continue;
    const auto mtime = entry.last_write_time(ec);
    if (ec) continue;
    if (now - mtime > std::chrono::hours(24 * kArchiveKeepDays)) {
      std::filesystem::remove(entry.path(), ec);
    }
  }
}

// Atomic write: serialize beside the target, cap the size, then rename. A
// failed write leaves the previous archive intact.
void persist_archive(Pipeline& p) {
  if (!p.archive || p.archive_path.empty()) return;
  const std::string tmp = p.archive_path + ".tmp";
  NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:tmp.c_str()]];
  NSError* e = nil;
  if (![p.archive serializeToURL:url error:&e]) {
    archive_warn(p, "cannot serialize " + p.archive_path + ": " + ns_error(e));
    std::remove(tmp.c_str());
    return;
  }
  struct stat st {};
  if (stat(tmp.c_str(), &st) == 0 &&
      std::uint64_t(st.st_size) > kArchiveMaxBytes) {
    archive_warn(p, "archive exceeds the 64 MiB cap; keeping the cold path");
    std::remove(tmp.c_str());
    return;
  }
  if (std::rename(tmp.c_str(), p.archive_path.c_str()) != 0) {
    archive_warn(p, "cannot replace " + p.archive_path);
    std::remove(tmp.c_str());
  }
}

void init_archive(Pipeline& p, const std::string& lib_path) {
  if (archive_env_disabled()) {
    p.archive_disabled.store(true, std::memory_order_relaxed);
    return;
  }
  std::uint64_t metallib_fp = 0;
  if (!file_fingerprint(lib_path, &metallib_fp)) {
    archive_warn(p, "cannot fingerprint " + lib_path + "; cache off");
    return;
  }

  char key_input[512];
  const int key_len =
      std::snprintf(key_input, sizeof key_input, "%s|%s|%016llx|%s",
                    archive_toolchain_identity(p.device).c_str(),
                    p.manifest.contract_hash.c_str(),
                    (unsigned long long)metallib_fp, archive_epoch().c_str());
  if (key_len < 0 || size_t(key_len) >= sizeof key_input) {
    archive_warn(p, "archive key is too long; cache off");
    return;
  }
  std::uint64_t key_hash = 0xCBF29CE484222325ull;
  hash_stream_bytes(&key_hash, key_input, std::strlen(key_input));
  char key_hex[32];
  std::snprintf(key_hex, sizeof key_hex, "%016llx", (unsigned long long)key_hash);
  p.archive_key = key_hex;

  std::string path;
  if (const char* file = std::getenv("TETOPATH_PIPELINE_ARCHIVE");
      file && *file) {
    path = file;
  } else {
    const std::string dir = archive_default_dir();
    if (dir.empty()) {
      archive_warn(p, "no cache directory; set TETOPATH_PIPELINE_ARCHIVE_DIR");
      return;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      archive_warn(p, "cannot create " + dir + ": " + ec.message());
      return;
    }
    path = dir + "/pipeline-" + p.archive_key + ".metallibarchive";
    prune_archives(dir, path);
  }

  const bool exists = access(path.c_str(), R_OK) == 0;
  NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
  MTLBinaryArchiveDescriptor* desc = [[MTLBinaryArchiveDescriptor alloc] init];
  desc.url = exists ? url : nil;
  NSError* e = nil;
  id<MTLBinaryArchive> archive =
      [p.device newBinaryArchiveWithDescriptor:desc error:&e];
  if (!archive && exists) {
    // Corrupt or version-skewed artifact: discard it and start a fresh archive
    // rather than failing the launch.
    archive_warn(p, "ignoring unreadable archive " + path + ": " + ns_error(e));
    std::remove(path.c_str());
    desc.url = nil;
    e = nil;
    archive = [p.device newBinaryArchiveWithDescriptor:desc error:&e];
  }
  if (!archive) {
    archive_warn(p, "cannot open " + path + ": " + ns_error(e));
    return;
  }
  p.archive = archive;
  p.archive_path = path;
}

// Raw registry lookup/create. Never joins the prewarm future, so the prewarm
// task itself can call it. OV4: the cache key is the ShaderKey hash and the
// function-constant values come from the manifest entry, so one PSO exists per
// (entry, feature subset). The variant cap is checked before compiling a new
// key; a cached key never counts against it.
id<MTLComputePipelineState> pso_for_raw(const shader::ShaderKey& key,
                                        std::string* err) {
  Pipeline& p = g_pipeline;
  if (!p.psos) {
    if (err) *err = "pipeline registry is not initialized";
    return nil;
  }
  const char* entry_name = key.name();
  if (!entry_name) {
    if (err) *err = "shader key names no entry";
    return nil;
  }
  NSString* name = [NSString stringWithUTF8String:entry_name];

  std::lock_guard<std::mutex> lock(p.pso_mutex);
  NSNumber* cache_key = [NSNumber numberWithUnsignedLongLong:key.hash()];
  id<MTLComputePipelineState> cached = p.psos[cache_key];
  if (cached) return cached;

  const ShaderEntry* entry = manifest_entry(p.manifest, entry_name);
  if (!entry) {
    if (err)
      *err = "manifest: entry " + std::string(entry_name) + " is not declared";
    return nil;
  }
  if (key.entry >= shader::kEntryCount) {
    if (err) *err = "shader key entry is outside the contract";
    return nil;
  }
  char key_hex[32];
  std::snprintf(key_hex, sizeof key_hex, "0x%016llx",
                (unsigned long long)key.hash());
  if (p.variant_created[key.entry] >= int(p.variant_cap)) {
    if (err)
      *err = "shader variant cap " + std::to_string(p.variant_cap) +
             " reached for " + entry_name + " (key " + key_hex +
             "); refusing to compile another variant";
    return nil;
  }

  // Set exactly the constants the manifest says this entry declares. A feature
  // bit outside the entry's mask cannot reach here: pso_for() validates the
  // key first, and the manifest/header sets are checked at init.
  MTLFunctionConstantValues* values =
      [[MTLFunctionConstantValues alloc] init];
  for (const auto& fc : entry->function_constants) {
    const bool on =
        (key.features & shader::kFunctionConstantFeatures[fc.index]) != 0;
    [values setConstantValue:&on type:MTLDataTypeBool atIndex:fc.index];
  }

  NSError* e = nil;
  id<MTLFunction> fn = [p.library newFunctionWithName:name
                                       constantValues:values
                                                error:&e];
  if (!fn) {
    if (err)
      *err = "kernel " + std::string(entry_name) + " missing from " +
             p.metallib_path + ": " + ns_error(e);
    return nil;
  }

  // Probe the binary archive first. A hit avoids the pipeline compile; a miss
  // (or no archive) falls through to the normal path and the result is added
  // back so the next process starts warm.
  id<MTLComputePipelineState> pso = nil;
  bool from_archive = false;
  if (p.archive) {
    MTLComputePipelineDescriptor* probe =
        [[MTLComputePipelineDescriptor alloc] init];
    probe.computeFunction = fn;
    probe.binaryArchives = @[ p.archive ];
    e = nil;
    pso = [p.device newComputePipelineStateWithDescriptor:probe
                                                  options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                               reflection:nil
                                                    error:&e];
    if (pso) {
      from_archive = true;
      p.archive_hits.fetch_add(1, std::memory_order_relaxed);
    } else {
      p.archive_misses.fetch_add(1, std::memory_order_relaxed);
      e = nil;
    }
  }

  double compiled_ms = 0.0;
  if (!pso) {
    const auto t_compile_only = std::chrono::steady_clock::now();
    pso = [p.device newComputePipelineStateWithFunction:fn error:&e];
    compiled_ms = ms_since(t_compile_only);
    if (!pso) {
      if (err)
        *err = "pipeline " + std::string(entry_name) + " (key " + key_hex +
               "): " + ns_error(e);
      return nil;
    }
    p.pso_compiled.fetch_add(1, std::memory_order_relaxed);
    p.compile_ms += compiled_ms;
    p.last_compile_ms = compiled_ms;
    if (p.archive) {
      MTLComputePipelineDescriptor* added =
          [[MTLComputePipelineDescriptor alloc] init];
      added.computeFunction = fn;
      NSError* add_err = nil;
      if ([p.archive addComputePipelineFunctionsWithDescriptor:added
                                                         error:&add_err]) {
        p.archive_added.fetch_add(1, std::memory_order_relaxed);
        persist_archive(p);
      } else {
        archive_warn(p, "cannot add " + std::string(entry_name) + ": " +
                            ns_error(add_err));
      }
    }
  }
  p.psos[cache_key] = pso;
  ++p.variant_created[key.entry];
  p.pso_created.fetch_add(1, std::memory_order_relaxed);
  if (shader_stats_enabled()) {
    log_line("shader.load: pso key=%s entry=%s features=0x%04x "
             "source=%s compile=%.2f ms variants=%d/%u",
                 key_hex, entry_name, unsigned(key.features),
                 from_archive ? "archive" : "compile", compiled_ms,
                 p.variant_created[key.entry], p.variant_cap);
  }
  return pso;
}

void join_prewarm() {
  Pipeline& p = g_pipeline;
  std::call_once(p.prewarm_join, [] {
    if (g_pipeline.prewarm.valid()) {
      g_pipeline.prewarm.get();
      g_pipeline.prewarm_done.store(true, std::memory_order_release);
    }
  });
}

// Validate before touching the registry: an unknown key is a loud error, never
// a fallback to the default variant (D3, §4.7).
id<MTLComputePipelineState> pso_for(const shader::ShaderKey& key,
                                    std::string* err) {
  if (const char* why = key.invalid_reason()) {
    if (err) {
      char buf[64];
      std::snprintf(buf, sizeof buf, "0x%016llx", (unsigned long long)key.hash());
      *err = std::string("shader key ") + buf + " (" + (key.name() ? key.name() : "?") +
             "): " + why;
    }
    return nil;
  }
  join_prewarm();
  return pso_for_raw(key, err);
}

// OV4: threadgroup geometry is a per-PSO property, not a global constant. The
// manifest entry's workgroup size is the preferred shape (16x16 transport and
// film, 64x1 caustic); shrink it (y first) until this PSO accepts it. An
// explicit bench override is applied by the caller.
struct ThreadgroupShape {
  uint32_t x = 1;
  uint32_t y = 1;
};

// ── O4 Stage A OSL transport dispatch (docs/design/29 §5.5) ────────────────
//
// Each plan program compiles to its own MTLLibrary, cached by content hash for
// the process (the same rule as the Stage A probe). The transport PSO links
// every program's typed `osl_shade_<hash>` entry plus its uniform
// `osl_link_<hash>` wrapper; a visible-function table then maps
// `Material.shader.x` to that wrapper. Only the link/table are per program set,
// and both are cached by (transport key, program set), so a relink never
// recompiles the transport body.

struct OslDispatchPso {
  id<MTLComputePipelineState> pso;
  id<MTLVisibleFunctionTable> table;
  // Stage B closure ABI. Surface and closure wrappers have different
  // signatures, so they cannot share one visible-function table; both are
  // indexed by the same plan-program index and `Material.shader.z` chooses.
  id<MTLVisibleFunctionTable> closure_table;
};

static std::mutex g_osl_library_mutex;
static std::unordered_map<std::string, id<MTLLibrary>> g_osl_library_cache;
static std::mutex g_osl_dispatch_mutex;
static std::unordered_map<std::string, OslDispatchPso> g_osl_dispatch_cache;

uint64_t osl_set_hash(const EnginePlan& plan) {
  uint64_t hash = 0xCBF29CE484222325ull;
  auto mix = [&hash](uint64_t value) {
    hash ^= value;
    hash *= 0x100000001B3ull;
  };
  mix(uint64_t(plan.osl_programs.size()));
  for (const auto& program : plan.osl_programs) {
    for (const std::string* text :
         {&program->source_hash, &program->role, &program->link_entry}) {
      mix(uint64_t(text->size()));
      for (char c : *text) mix(uint8_t(c));
    }
  }
  return hash;
}

// Content identity for the Stage A texture tables: program set, resolved
// binding metadata, and the decoded pixels. A progressive or retained render
// reuses the uploaded MTLTextures while this matches; an image edit or a new
// program set rebuilds them.
uint64_t osl_texture_hash(const EnginePlan& plan) {
  uint64_t hash = 0xCBF29CE484222325ull;
  auto mix = [&hash](uint64_t value) {
    hash ^= value;
    hash *= 0x100000001B3ull;
  };
  mix(uint64_t(plan.osl_programs.size()));
  for (const auto& program : plan.osl_programs) {
    mix(uint64_t(program->source_hash.size()));
    for (char c : program->source_hash) mix(uint8_t(c));
    mix(uint64_t(program->textures.size()));
    for (const PlanOslTexture& texture : program->textures) {
      mix(uint64_t(uint32_t(texture.kind)));
      mix(uint64_t(uint32_t(texture.wrap)));
      mix(uint64_t(uint32_t(texture.srgb)));
      mix(uint64_t(texture.path.size()));
      for (char c : texture.path) mix(uint8_t(c));
      mix(uint64_t(uint32_t(texture.image.width)));
      mix(uint64_t(uint32_t(texture.image.height)));
      mix(uint64_t(uint32_t(texture.image.depth)));
      mix(uint64_t(texture.image.rgba.size()));
      hash_stream_bytes(&hash, texture.image.rgba.data(),
                        texture.image.rgba.size() * sizeof(float));
    }
  }
  return hash == 0 ? 1 : hash;
}

id<MTLLibrary> compile_osl_library(id<MTLDevice> dev,
                                   const PlanOslProgram& program,
                                   std::string* err) {
  {
    std::lock_guard<std::mutex> lock(g_osl_library_mutex);
    const auto it = g_osl_library_cache.find(program.source_hash);
    if (it != g_osl_library_cache.end()) return it->second;
  }
  NSError* e = nil;
  NSString* source = [NSString stringWithUTF8String:program.msl_source.c_str()];
  id<MTLLibrary> library = [dev newLibraryWithSource:source options:nil error:&e];
  if (!library) {
    if (err)
      *err = "OSL program " + program.entry_name + ": failed to compile: " +
             ns_error(e);
    return nil;
  }
  std::lock_guard<std::mutex> lock(g_osl_library_mutex);
  // Role is part of the identity: a surface and a closure program can share
  // the source hash but not the generated entry/library.
  const std::string key = program.source_hash + ":" + program.role;
  const auto inserted = g_osl_library_cache.emplace(key, library);
  return inserted.second ? library : inserted.first->second;
}

bool build_osl_dispatch(const shader::ShaderKey& key, const EnginePlan& plan,
                        id<MTLComputePipelineState>* out_pso,
                        id<MTLVisibleFunctionTable>* out_table,
                        id<MTLVisibleFunctionTable>* out_closure_table,
                        std::string* err) {
  if (!out_pso || !out_table || !out_closure_table) {
    if (err) *err = "OSL dispatch: null output";
    return false;
  }
  *out_pso = nil;
  *out_table = nil;
  *out_closure_table = nil;
  if (plan.osl_programs.empty()) {
    if (err) *err = "OSL dispatch: plan has no programs";
    return false;
  }
  Pipeline& p = g_pipeline;
  if (!p.ready || !p.device || !p.library) {
    if (err) *err = "OSL dispatch: Metal pipeline is not initialized";
    return false;
  }
  const char* key_name = key.name();
  const ShaderEntry* entry_desc = manifest_entry(p.manifest, key_name);
  if (!entry_desc) {
    if (err)
      *err = "OSL dispatch: entry " + std::string(key_name ? key_name : "?") +
             " is not declared";
    return false;
  }
  char key_text[64];
  std::snprintf(key_text, sizeof key_text, "%016llx:%016llx",
                static_cast<unsigned long long>(key.hash()),
                static_cast<unsigned long long>(osl_set_hash(plan)));
  const std::string cache_key(key_text);
  {
    std::lock_guard<std::mutex> lock(g_osl_dispatch_mutex);
    const auto it = g_osl_dispatch_cache.find(cache_key);
    if (it != g_osl_dispatch_cache.end()) {
      *out_pso = it->second.pso;
      *out_table = it->second.table;
      *out_closure_table = it->second.closure_table;
      return true;
    }
  }

  NSMutableArray<id<MTLFunction>>* linked = [NSMutableArray array];
  std::vector<id<MTLFunction>> wrappers;
  wrappers.reserve(plan.osl_programs.size());
  for (const auto& program : plan.osl_programs) {
    id<MTLLibrary> library = compile_osl_library(p.device, *program, err);
    if (!library) return false;
    id<MTLFunction> shade = [library
        newFunctionWithName:[NSString
                                stringWithUTF8String:program->entry_name.c_str()]];
    id<MTLFunction> link = [library
        newFunctionWithName:[NSString
                                stringWithUTF8String:program->link_entry.c_str()]];
    if (!shade || !link) {
      if (err)
        *err = "OSL program " + program->entry_name +
               ": compiled library is missing its shade/link entry";
      return false;
    }
    [linked addObject:shade];
    [linked addObject:link];
    wrappers.push_back(link);
  }

  MTLFunctionConstantValues* values = [[MTLFunctionConstantValues alloc] init];
  for (const auto& fc : entry_desc->function_constants) {
    const bool on =
        (key.features & shader::kFunctionConstantFeatures[fc.index]) != 0;
    [values setConstantValue:&on type:MTLDataTypeBool atIndex:fc.index];
  }
  NSError* e = nil;
  id<MTLFunction> entry_fn = [p.library
      newFunctionWithName:[NSString stringWithUTF8String:key_name]
           constantValues:values
                    error:&e];
  if (!entry_fn) {
    if (err)
      *err = "OSL dispatch: transport kernel " + std::string(key_name) +
             " is missing: " + ns_error(e);
    return false;
  }
  MTLComputePipelineDescriptor* desc = [MTLComputePipelineDescriptor new];
  desc.computeFunction = entry_fn;
  MTLLinkedFunctions* links = [MTLLinkedFunctions linkedFunctions];
  links.functions = linked;
  desc.linkedFunctions = links;
  e = nil;
  id<MTLComputePipelineState> pso =
      [p.device newComputePipelineStateWithDescriptor:desc
                                              options:0
                                           reflection:nil
                                                error:&e];
  if (!pso) {
    if (err)
      *err = "OSL dispatch: linked pipeline " + std::string(key_name) +
             ": " + ns_error(e);
    return false;
  }

  MTLVisibleFunctionTableDescriptor* table_desc =
      [MTLVisibleFunctionTableDescriptor new];
  table_desc.functionCount = NSUInteger(wrappers.size());
  id<MTLVisibleFunctionTable> table =
      [pso newVisibleFunctionTableWithDescriptor:table_desc];
  id<MTLVisibleFunctionTable> closure_table =
      [pso newVisibleFunctionTableWithDescriptor:table_desc];
  if (!table || !closure_table) {
    if (err)
      *err = "OSL dispatch: could not create the visible-function tables";
    return false;
  }
  for (size_t i = 0; i < wrappers.size(); ++i) {
    id<MTLFunctionHandle> handle = [pso functionHandleWithFunction:wrappers[i]];
    if (!handle) {
      if (err)
        *err = "OSL dispatch: no function handle for program " +
               plan.osl_programs[i]->entry_name;
      return false;
    }
    // Each role's table stays sparse at the other role's indices; the kernel
    // selects the table from `Material.shader.z`, so a null entry is never
    // called.
    id<MTLVisibleFunctionTable> target =
        plan.osl_programs[i]->role == "closure" ? closure_table : table;
    [target setFunction:handle atIndex:NSUInteger(i)];
  }

  {
    std::lock_guard<std::mutex> lock(g_osl_dispatch_mutex);
    const auto inserted = g_osl_dispatch_cache.emplace(
        cache_key, OslDispatchPso{pso, table, closure_table});
    *out_pso = inserted.first->second.pso;
    *out_table = inserted.first->second.table;
    *out_closure_table = inserted.first->second.closure_table;
  }
  return true;
}

// The consolidated transport argument buffer mirror of `OslResources`
// (kernels.metal): [0] layer program, [1] OSL params block, [2] surface
// visible-function table, [3..] per-program nested texture tables, [4] closure
// table, [5] packet scratch, [6] closure status. The encoder is device-global;
// only the encoded resource-id buffer is per dispatch.
static std::mutex g_osl_arg_encoder_mutex;
static id<MTLArgumentEncoder> g_osl_arg_encoder = nil;

static id<MTLArgumentEncoder> osl_argument_encoder(id<MTLDevice> dev) {
  std::lock_guard<std::mutex> lock(g_osl_arg_encoder_mutex);
  if (g_osl_arg_encoder) return g_osl_arg_encoder;
  MTLArgumentDescriptor* layer_ops = [MTLArgumentDescriptor argumentDescriptor];
  layer_ops.index = 0;
  layer_ops.dataType = MTLDataTypePointer;
  layer_ops.access = MTLBindingAccessReadOnly;
  MTLArgumentDescriptor* params = [MTLArgumentDescriptor argumentDescriptor];
  params.index = 1;
  params.dataType = MTLDataTypePointer;
  params.access = MTLBindingAccessReadOnly;
  MTLArgumentDescriptor* programs = [MTLArgumentDescriptor argumentDescriptor];
  programs.index = 2;
  programs.dataType = MTLDataTypeVisibleFunctionTable;
  programs.access = MTLBindingAccessReadOnly;
  // `array<constant OslTextureTable *, kMaxOslPrograms>`: one pointer slot per
  // plan program, starting at id 3. `setBuffer` writes element `index - 3`.
  MTLArgumentDescriptor* textures = [MTLArgumentDescriptor argumentDescriptor];
  textures.index = 3;
  textures.dataType = MTLDataTypePointer;
  textures.access = MTLBindingAccessReadOnly;
  textures.arrayLength = NSUInteger(shader::kMaxOslPrograms);
  // Ids 3..66 are the program pointer array, so the closure members start at
  // 67 (the kernel's `OslResources` ids must match exactly).
  MTLArgumentDescriptor* closures = [MTLArgumentDescriptor argumentDescriptor];
  closures.index = 67;
  closures.dataType = MTLDataTypeVisibleFunctionTable;
  closures.access = MTLBindingAccessReadOnly;
  MTLArgumentDescriptor* packets = [MTLArgumentDescriptor argumentDescriptor];
  packets.index = 68;
  packets.dataType = MTLDataTypePointer;
  packets.access = MTLBindingAccessReadWrite;
  MTLArgumentDescriptor* status = [MTLArgumentDescriptor argumentDescriptor];
  status.index = 69;
  status.dataType = MTLDataTypePointer;
  status.access = MTLBindingAccessReadWrite;
  MTLArgumentDescriptor* print_ring = [MTLArgumentDescriptor argumentDescriptor];
  print_ring.index = 70;
  print_ring.dataType = MTLDataTypePointer;
  print_ring.access = MTLBindingAccessReadWrite;
  // S1b vote ring (docs/design/43 §4): the transport appends observations and
  // an atomic cursor; the host reads both between batches.
  MTLArgumentDescriptor* vote_obs = [MTLArgumentDescriptor argumentDescriptor];
  vote_obs.index = 71;
  vote_obs.dataType = MTLDataTypePointer;
  vote_obs.access = MTLBindingAccessReadWrite;
  MTLArgumentDescriptor* vote_cursor = [MTLArgumentDescriptor argumentDescriptor];
  vote_cursor.index = 72;
  vote_cursor.dataType = MTLDataTypePointer;
  vote_cursor.access = MTLBindingAccessReadWrite;
  g_osl_arg_encoder = [dev newArgumentEncoderWithArguments:@[
    layer_ops, params, programs, textures, closures, packets, status, print_ring,
    vote_obs, vote_cursor
  ]];
  return g_osl_arg_encoder;
}

static id<MTLBuffer> encode_osl_resources(
    id<MTLDevice> dev, id<MTLArgumentEncoder> encoder,
    id<MTLBuffer> layer_ops, id<MTLBuffer> params,
    id<MTLVisibleFunctionTable> programs,
    const std::vector<id<MTLBuffer>>& texture_tables,
    id<MTLVisibleFunctionTable> closures, id<MTLBuffer> closure_packets,
    id<MTLBuffer> closure_status, id<MTLBuffer> print_ring,
    id<MTLBuffer> vote_obs, id<MTLBuffer> vote_cursor) {
  if (!dev || !encoder || !layer_ops || !params) return nil;
  if (texture_tables.size() > size_t(shader::kMaxOslPrograms)) return nil;
  id<MTLBuffer> buffer =
      [dev newBufferWithLength:encoder.encodedLength
                       options:MTLResourceStorageModeShared];
  if (!buffer) return nil;
  // Zero first so unused pointer slots and padding are null resources rather
  // than uninitialized bytes.
  std::memset([buffer contents], 0, encoder.encodedLength);
  [encoder setArgumentBuffer:buffer offset:0];
  [encoder setBuffer:layer_ops offset:0 atIndex:0];
  [encoder setBuffer:params offset:0 atIndex:1];
  [encoder setVisibleFunctionTable:programs atIndex:2];
  for (size_t i = 0; i < texture_tables.size(); ++i)
    [encoder setBuffer:texture_tables[i] offset:0 atIndex:NSUInteger(3 + i)];
  [encoder setVisibleFunctionTable:closures atIndex:67];
  [encoder setBuffer:closure_packets offset:0 atIndex:68];
  [encoder setBuffer:closure_status offset:0 atIndex:69];
  [encoder setBuffer:print_ring offset:0 atIndex:70];
  [encoder setBuffer:vote_obs offset:0 atIndex:71];
  [encoder setBuffer:vote_cursor offset:0 atIndex:72];
  return buffer;
}

// ── O4 Stage A texture transport upload (docs/design/29 §5.5) ──────────────
//
// The nested tables are themselves argument buffers: 8 `texture2d` ids then 8
// `texture3d` ids. Unused slots are bound to a 1x1 dummy so a table is always
// fully resident; the emitter's typed entry only reads the slots its program
// declared. 2D images and environments share the 2D array; kind 1 (3D) is a
// `.tvox` volume uploaded as `MTLTextureType3D`, and the plan has already
// refused any 2D/3D slot mismatch.
struct OslTextureResources {
  std::vector<id<MTLBuffer>> tables;
  std::vector<id<MTLTexture>> textures;
};

static std::mutex g_osl_texture_encoder_mutex;
static id<MTLArgumentEncoder> g_osl_texture_encoder = nil;

static id<MTLArgumentEncoder> osl_texture_table_encoder(id<MTLDevice> dev) {
  std::lock_guard<std::mutex> lock(g_osl_texture_encoder_mutex);
  if (g_osl_texture_encoder) return g_osl_texture_encoder;
  NSMutableArray<MTLArgumentDescriptor*>* args = [NSMutableArray array];
  for (NSUInteger i = 0; i < NSUInteger(shader::kMaxOslTextures * 2); ++i) {
    MTLArgumentDescriptor* texture = [MTLArgumentDescriptor argumentDescriptor];
    texture.index = i;
    texture.dataType = MTLDataTypeTexture;
    texture.access = MTLBindingAccessReadOnly;
    [args addObject:texture];
  }
  g_osl_texture_encoder = [dev newArgumentEncoderWithArguments:args];
  return g_osl_texture_encoder;
}

static id<MTLTexture> make_osl_dummy_texture(id<MTLDevice> dev, bool is_3d) {
  MTLTextureDescriptor* td = [MTLTextureDescriptor new];
  td.pixelFormat = MTLPixelFormatRGBA32Float;
  td.textureType = is_3d ? MTLTextureType3D : MTLTextureType2D;
  td.width = 1;
  td.height = 1;
  td.depth = is_3d ? 2 : 1;
  td.usage = MTLTextureUsageShaderRead;
  td.storageMode = MTLStorageModeShared;
  id<MTLTexture> texture = [dev newTextureWithDescriptor:td];
  if (!texture) return nil;
  const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  if (is_3d) {
    const float volume[8] = {0.0f, 0.0f, 0.0f, 1.0f,
                             0.0f, 0.0f, 0.0f, 1.0f};
    [texture replaceRegion:MTLRegionMake3D(0, 0, 0, 1, 1, 2)
                mipmapLevel:0
                      slice:0
                  withBytes:volume
                bytesPerRow:sizeof(float) * 4
              bytesPerImage:sizeof(float) * 4];
  } else {
    [texture replaceRegion:MTLRegionMake2D(0, 0, 1, 1)
                mipmapLevel:0
                  withBytes:black
                bytesPerRow:sizeof(float) * 4];
  }
  return texture;
}

static bool build_osl_texture_resources(id<MTLDevice> dev,
                                        const EnginePlan& plan,
                                        OslTextureResources* out,
                                        std::string* err) {
  auto fail = [&](const std::string& message) -> bool {
    if (err) *err = message;
    return false;
  };
  out->tables.assign(plan.osl_programs.size(), nil);
  if (plan.osl_programs.size() > shader::kMaxOslPrograms)
    return fail("metal: plan has " +
                std::to_string(plan.osl_programs.size()) +
                " OSL programs (cap " +
                std::to_string(shader::kMaxOslPrograms) + ")");
  id<MTLArgumentEncoder> encoder = osl_texture_table_encoder(dev);
  if (!encoder) return fail("metal: cannot create the OSL texture encoder");
  id<MTLTexture> dummy2d = nil;
  id<MTLTexture> dummy3d = nil;
  for (size_t p = 0; p < plan.osl_programs.size(); ++p) {
    const PlanOslProgram& program = *plan.osl_programs[p];
    if (program.textures.empty()) continue;
    if (program.textures.size() > shader::kMaxOslTextures)
      return fail("metal: OSL program " + program.entry_name + " has " +
                  std::to_string(program.textures.size()) +
                  " texture bindings (cap " +
                  std::to_string(shader::kMaxOslTextures) + ")");
    id<MTLBuffer> table =
        [dev newBufferWithLength:encoder.encodedLength
                         options:MTLResourceStorageModeShared];
    if (!table)
      return fail("metal: cannot allocate the OSL texture table for " +
                  program.entry_name);
    [encoder setArgumentBuffer:table offset:0];

    std::vector<id<MTLTexture>> uploaded(program.textures.size(), nil);
    for (size_t i = 0; i < program.textures.size(); ++i) {
      const PlanOslTexture& image = program.textures[i];
      const bool is_3d = image.kind == 1;
      const int width = image.image.width;
      const int height = image.image.height;
      const int depth = is_3d ? image.image.depth : 1;
      if (width <= 0 || height <= 0 || depth <= 0 ||
          image.image.rgba.size() <
              size_t(width) * size_t(height) * size_t(depth) * 4)
        return fail("metal: OSL texture '" + image.path +
                    "' has an invalid pixel payload");
      if (is_3d && depth <= 1)
        return fail("metal: OSL texture3d '" + image.path +
                    "' needs depth > 1");
      MTLTextureDescriptor* td = [MTLTextureDescriptor new];
      td.pixelFormat = MTLPixelFormatRGBA32Float;
      td.textureType = is_3d ? MTLTextureType3D : MTLTextureType2D;
      td.width = NSUInteger(width);
      td.height = NSUInteger(height);
      td.depth = NSUInteger(depth);
      td.usage = MTLTextureUsageShaderRead;
      td.storageMode = MTLStorageModeShared;
      id<MTLTexture> texture = [dev newTextureWithDescriptor:td];
      if (!texture)
        return fail("metal: cannot allocate OSL texture '" + image.path + "'");
      const size_t row_bytes = size_t(width) * 4 * sizeof(float);
      if (is_3d) {
        [texture replaceRegion:MTLRegionMake3D(0, 0, 0, NSUInteger(width),
                                               NSUInteger(height),
                                               NSUInteger(depth))
                   mipmapLevel:0
                         slice:0
                     withBytes:image.image.rgba.data()
                   bytesPerRow:row_bytes
                 bytesPerImage:row_bytes * size_t(height)];
      } else {
        [texture replaceRegion:MTLRegionMake2D(0, 0, NSUInteger(width),
                                               NSUInteger(height))
                   mipmapLevel:0
                     withBytes:image.image.rgba.data()
                   bytesPerRow:row_bytes];
      }
      uploaded[i] = texture;
      out->textures.push_back(texture);
    }
    if (!dummy2d) {
      dummy2d = make_osl_dummy_texture(dev, false);
      if (dummy2d) out->textures.push_back(dummy2d);
    }
    if (!dummy3d) {
      dummy3d = make_osl_dummy_texture(dev, true);
      if (dummy3d) out->textures.push_back(dummy3d);
    }
    if (!dummy2d || !dummy3d)
      return fail("metal: cannot allocate the OSL dummy textures");
    for (size_t i = 0; i < shader::kMaxOslTextures; ++i) {
      id<MTLTexture> texture =
          i < uploaded.size() && program.textures[i].kind != 1
              ? uploaded[i]
              : dummy2d;
      [encoder setTexture:texture atIndex:NSUInteger(i)];
    }
    for (size_t i = 0; i < shader::kMaxOslTextures; ++i) {
      id<MTLTexture> texture =
          i < uploaded.size() && program.textures[i].kind == 1
              ? uploaded[i]
              : dummy3d;
      [encoder setTexture:texture
                  atIndex:NSUInteger(shader::kMaxOslTextures + i)];
    }
    out->tables[p] = table;
  }
  return true;
}

ThreadgroupShape pso_threadgroup(const shader::ShaderKey& key,
                                 id<MTLComputePipelineState> pso) {
  ThreadgroupShape s{shader::kWorkgroupX, shader::kWorkgroupY};
  const ShaderEntry* e = manifest_entry(g_pipeline.manifest, key.name());
  if (e && e->workgroup[0] > 0 && e->workgroup[1] > 0)
    s = ThreadgroupShape{e->workgroup[0], e->workgroup[1]};
  if (!pso) return s;
  const uint64_t max_threads = [pso maxTotalThreadsPerThreadgroup];
  while (uint64_t(s.x) * s.y > max_threads) {
    if (s.y > 1) {
      s.y = (s.y + 1) / 2;
    } else if (s.x > 1) {
      s.x = (s.x + 1) / 2;
    } else {
      break;
    }
  }
  return s;
}


void init_pipeline() {
  @autoreleasepool {
    Pipeline& p = g_pipeline;
    const auto t_locate = std::chrono::steady_clock::now();
    {
      std::lock_guard<std::mutex> lock(g_device_config_mutex);
      p.device_config = g_device_config;
      g_device_pipeline_started = true;
    }
    std::string device_error;
    p.device = select_device_for(p.device_config, &device_error);
    if (!p.device) {
      p.error = device_error.empty() ? "no Metal device available"
                                     : device_error;
      return;
    }
    p.working_set_budget = p.device_config.working_set_budget(
        static_cast<unsigned long long>([p.device recommendedMaxWorkingSetSize]));
    p.queue = [p.device newCommandQueue];
    if (!p.queue) {
      p.error = "could not create a Metal command queue";
      return;
    }

    const std::string lib_path = find_metallib();
    if (lib_path.empty()) {
      p.error =
          "tetopath.metallib not found (build it with ./build.sh, or set "
          "TETOPATH_METALLIB)";
      return;
    }
    const std::string manifest_path = find_shader_manifest();
    if (manifest_path.empty()) {
      p.error =
          "shader_manifest.json not found (build it with ./build.sh, or set "
          "TETOPATH_SHADER_MANIFEST)";
      return;
    }
    p.locate_ms = ms_since(t_locate);

    p.psos = [[NSMutableDictionary alloc] init];
    // Harness hook for the variant-cap gate: the default is the contract cap.
    if (const char* cap = std::getenv("TETOPATH_SHADER_VARIANT_CAP")) {
      char* end = nullptr;
      const unsigned long v = std::strtoul(cap, &end, 10);
      if (!end || *end != '\0' || v == 0 || v > 4096) {
        p.error = "TETOPATH_SHADER_VARIANT_CAP must be 1..4096, got '" +
                  std::string(cap) + "'";
        return;
      }
      p.variant_cap = uint32_t(v);
    }
    const auto t_library = std::chrono::steady_clock::now();
    NSError* e = nil;
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:lib_path.c_str()]];
    id<MTLLibrary> lib = [p.device newLibraryWithURL:url error:&e];
    if (!lib) {
      p.error = "load " + lib_path + ": " + ns_error(e);
      return;
    }
    p.library = lib;
    p.metallib_path = lib_path;
    p.library_ms = ms_since(t_library);

    // OV4b: one argument encoder serves every image variant. It comes from the
    // base transport function; the caustic entry declares the same
    // ImageTextures struct at its own binding index, so the encoded buffer is
    // reusable there.
    id<MTLFunction> base_fn =
        [lib newFunctionWithName:[NSString stringWithUTF8String:
                                             shader::kTransportEntry]];
    if (!base_fn) {
      p.error = "OV4b: transport entry " + std::string(shader::kTransportEntry) +
                " missing from " + lib_path + ": " + ns_error(e);
      return;
    }
    p.image_encoder = [base_fn
        newArgumentEncoderWithBufferIndex:NSUInteger(
                                            shader::TransportBinding::ImageTextures)];
    if (!p.image_encoder) {
      p.error = "OV4b: cannot encode the ImageTextures argument buffer";
      return;
    }

    const auto t_manifest = std::chrono::steady_clock::now();
    std::string m_err;
    if (!load_shader_manifest(manifest_path, &p.manifest, &m_err) ||
        !validate_shader_manifest(p.manifest, &m_err)) {
      p.error = "manifest " + manifest_path + ": " + m_err;
      return;
    }
    p.manifest_path = manifest_path;
    p.manifest_ms = ms_since(t_manifest);

    // H3: open the binary archive after the manifest establishes the contract
    // hash and before the prewarm can touch the registry.
    init_archive(p, lib_path);

    // Prewarm the default transport key off this thread. The first dispatch
    // joins; until then the render thread can flatten the scene. Film stays
    // lazy, so a beauty-only run compiles exactly one PSO at startup.
    p.prewarm = std::async(std::launch::async, [] {
      @autoreleasepool {
        const auto t_prewarm = std::chrono::steady_clock::now();
        std::string p_err;
        const shader::ShaderKey key =
            shader::default_key(shader::Entry::Transport);
        if (!pso_for_raw(key, &p_err)) {
          std::lock_guard<std::mutex> lock(g_pipeline.pso_mutex);
          g_pipeline.prewarm_error = p_err;
        } else {
          std::lock_guard<std::mutex> lock(g_pipeline.pso_mutex);
          g_pipeline.prewarm_error.clear();
        }
        g_pipeline.prewarm_ms = ms_since(t_prewarm);
      }
    });
    p.ready = true;
    if (shader_stats_enabled()) {
      log_line("shader.load: library=%s (%.1f ms) manifest=%s (%.1f ms, "
               "%zu entries, hash %s) locate=%.1f ms prewarm=async",
                   lib_path.c_str(), p.library_ms, manifest_path.c_str(),
                   p.manifest_ms, p.manifest.entries.size(),
                   p.manifest.contract_hash.c_str(), p.locate_ms);
      if (p.archive) {
        log_line("shader.load: archive=%s key=%s",
                 p.archive_path.c_str(), p.archive_key.c_str());
      } else {
        log_line("shader.load: archive=%s",
                     p.archive_disabled.load(std::memory_order_relaxed)
                         ? "disabled"
                         : "off");
      }
    }
  }
}

Pipeline& pipeline() {
  std::call_once(g_pipeline_once, init_pipeline);
  return g_pipeline;
}

id<MTLBuffer> make_buffer(id<MTLDevice> dev, const void* bytes, size_t len) {
  static const unsigned char kDummy[16] = {0};
  if (!bytes || len == 0) {
    bytes = kDummy;
    len = sizeof(kDummy);
  }
  return [dev newBufferWithBytes:bytes length:len options:MTLResourceStorageModeShared];
}

// OV4b: content key for the uploaded image set. Hashing the decoded floats (not
// the authored paths) means an edited file on disk or a different plan with the
// same dimensions still rebuilds, and a retained chain is never stale.
uint64_t image_stream_key(const std::vector<PlanImage>& images) {
  uint64_t h = 0xCBF29CE484222325ull;
  auto mix = [&h](uint64_t v) {
    h ^= v;
    h *= 0x100000001B3ull;
  };
  mix(images.size());
  for (const auto& img : images) {
    mix((uint64_t(uint32_t(img.width)) << 32) | uint64_t(uint32_t(img.height)));
    mix(img.rgba.size());
    for (float f : img.rgba) {
      uint32_t bits = 0;
      std::memcpy(&bits, &f, sizeof(bits));
      h ^= bits;
      h *= 0x100000001B3ull;
    }
  }
  return h;
}

// The one place feature bits are derived from render options (K2). Keep this
// aligned with the manifest's closed bit set; a feature without a consumer
// must not be set here.
shader::ShaderKey transport_key(const RenderOptions& opt, bool adaptive,
                                size_t image_count, size_t mesh_count) {
  shader::ShaderKey key = shader::default_key(shader::Entry::Transport);
  // Motion and position reuse the geometry plane's depth slot; request the
  // geometry feature so the kernel writes the depth the host resolves them
  // from.
  if (opt.aov_mask &
      (kAovBitNormal | kAovBitDepth | kAovBitMotion | kAovBitPosition))
    key.features |= shader::kFeatureAovGeometry;
  if (opt.aov_mask & (kAovBitMaterial | kAovBitAlbedo))
    key.features |= shader::kFeatureAovSurface;
  if (adaptive) key.features |= shader::kFeatureAdaptive;
  if (image_count > 0) key.features |= shader::kFeatureImages;
  if (mesh_count > 0) key.features |= shader::kFeatureMeshBvh;
  return key;
}

// Scene extent for the caustic radius and the directional emission plane.
// Mirrors `scene_diagonal` in src/core/render.cpp: analytic sphere plus mesh
// triangles, planes ignored, deterministic fallback for an empty extent.
void caustic_bounds_add(const Vec3& p, Vec3* lo, Vec3* hi) {
  lo->x = std::min(lo->x, p.x);
  lo->y = std::min(lo->y, p.y);
  lo->z = std::min(lo->z, p.z);
  hi->x = std::max(hi->x, p.x);
  hi->y = std::max(hi->y, p.y);
  hi->z = std::max(hi->z, p.z);
}

double caustic_scene_diagonal(const EnginePlan& plan, Vec3* center) {
  Vec3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
  if (plan.has_sphere) {
    caustic_bounds_add(plan.sphere.c - Vec3{plan.sphere.r, plan.sphere.r,
                                            plan.sphere.r},
                       &lo, &hi);
    caustic_bounds_add(plan.sphere.c + Vec3{plan.sphere.r, plan.sphere.r,
                                            plan.sphere.r},
                       &lo, &hi);
  }
  for (const PlanMesh& m : plan.meshes) {
    if (!m.mesh) continue;
    for (const Tri& t : m.mesh->tris) {
      caustic_bounds_add(t.v0, &lo, &hi);
      caustic_bounds_add(t.v1, &lo, &hi);
      caustic_bounds_add(t.v2, &lo, &hi);
    }
  }
  if (lo.x > hi.x) {
    if (center) *center = Vec3{0, 0, 0};
    return 10.0;
  }
  if (center) *center = (lo + hi) * 0.5;
  const double diag = (hi - lo).len();
  return diag > 1e-6 ? diag : 1.0;
}

}  // namespace

// ── public API ──────────────────────────────────────────────────────────────

GpuInfo gpu_info() {
  GpuInfo out;
  @autoreleasepool {
    const DeviceConfig config = device_config_snapshot();
    std::string device_error;
    id<MTLDevice> dev = select_device_for(config, &device_error);
    out.selection = config.selection;
    out.device_index = config.device_index;
    out.memory_reserve_bytes = config.memory_reserve_bytes;
    out.config_fingerprint = config.fingerprint();
    if (dev) {
      out.available = true;
      out.name = [[dev name] UTF8String];
      out.memory_bytes =
          static_cast<unsigned long long>([dev recommendedMaxWorkingSetSize]);
      out.working_set_budget_bytes =
          config.working_set_budget(out.memory_bytes);
    } else {
      out.error = device_error.empty() ? "no Metal device available"
                                       : device_error;
    }
  }
  return out;
}

bool gpu_configure_device(const DeviceConfig& config, std::string* err) {
  if (err) err->clear();
  std::lock_guard<std::mutex> lock(g_device_config_mutex);
  if (g_device_pipeline_started &&
      config.fingerprint() != g_device_config.fingerprint()) {
    if (err)
      *err = "device configuration must be set before the first Metal render";
    return false;
  }
  g_device_config = config;
  return true;
}

ShaderLoadStats gpu_shader_stats() {
  ShaderLoadStats s;
  Pipeline& p = pipeline();
  s.ready = p.ready;
  s.error = p.error;
  s.metallib_path = p.metallib_path;
  s.manifest_path = p.manifest_path;
  s.contract_hash = p.manifest.contract_hash;
  s.entries = int(p.manifest.entries.size());
  for (const auto& e : p.manifest.entries)
    s.bindings += int(e.bindings.size());
  s.locate_ms = p.locate_ms;
  s.library_ms = p.library_ms;
  s.manifest_ms = p.manifest_ms;
  s.pso_created = p.pso_created.load(std::memory_order_relaxed);
  s.pso_compiled = p.pso_compiled.load(std::memory_order_relaxed);
  s.archive_path = p.archive_path;
  s.archive_enabled = p.archive != nil;
  s.archive_hits = p.archive_hits.load(std::memory_order_relaxed);
  s.archive_misses = p.archive_misses.load(std::memory_order_relaxed);
  s.archive_added = p.archive_added.load(std::memory_order_relaxed);
  s.archive_disabled = p.archive_disabled.load(std::memory_order_relaxed);
  s.prewarm_joined = p.prewarm_done.load(std::memory_order_acquire);
  s.first_dispatch_ms = p.first_dispatch_ms;
  if (!p.ready) {
    if (s.error.empty()) s.error = "pipeline not ready";
    return s;
  }
  join_prewarm();
  {
    std::lock_guard<std::mutex> lock(p.pso_mutex);
    s.pso_count = p.psos ? int([p.psos count]) : 0;
    s.variant_count = s.pso_count;
    s.variant_cap = int(p.variant_cap);
    s.compile_ms = p.compile_ms;
    s.last_compile_ms = p.last_compile_ms;
    if (s.error.empty()) s.error = p.prewarm_error;
  }
  s.prewarm_joined = p.prewarm_done.load(std::memory_order_acquire);
  s.prewarm_ms = p.prewarm_ms;
  s.pso_created = p.pso_created.load(std::memory_order_relaxed);
  return s;
}

bool gpu_shader_request(const shader::ShaderKey& key, std::string* err) {
  Pipeline& p = pipeline();
  if (!p.ready) {
    if (err) *err = p.error.empty() ? "pipeline not ready" : p.error;
    return false;
  }
  return pso_for(key, err) != nil;
}

bool gpu_upsampler_available(int type, std::string* why) {
  if (why) why->clear();
  if (type < 0 || type > 2) {
    if (why) *why = "unknown upsampler type";
    return false;
  }
  if (type != 2) return true;
  // The device and its MetalFX capability do not change over a process
  // lifetime; cache the probe so a per-publish call is free.
  static const std::string unsupported = [] {
    @autoreleasepool {
      id<MTLDevice> device = current_device(nullptr);
      if (!device) return std::string("no Metal device");
      if (![MTLFXSpatialScalerDescriptor supportsDevice:device]) {
        return std::string(
            "MetalFX spatial scaling is unsupported on this device");
      }
    }
    return std::string();
  }();
  if (!unsupported.empty()) {
    if (why) *why = unsupported;
    return false;
  }
  return true;
}

bool gpu_denoiser_available(int method, std::string* why) {
  if (why) why->clear();
  if (method == 0) {
    if (why) *why = "denoiser is off";
    return false;
  }
  if (method != 1) {
    if (why) *why = "unknown denoiser method";
    return false;
  }
  // The device and its MetalFX capability do not change over a process
  // lifetime; cache the probe so a per-publish call is free.
  static const std::string unsupported = [] {
    @autoreleasepool {
      if (@available(macOS 26.0, *)) {
        id<MTLDevice> device = current_device(nullptr);
        if (!device) return std::string("no Metal device");
        if (![MTLFXTemporalDenoisedScalerDescriptor supportsDevice:device])
          return std::string(
              "MetalFX temporal denoising is unsupported on this device");
      } else {
        return std::string("MetalFX temporal denoising requires macOS 26");
      }
    }
    return std::string();
  }();
  if (!unsupported.empty()) {
    if (why) *why = unsupported;
    return false;
  }
  return true;
}

namespace {

id<MTLTexture> make_upscale_texture(id<MTLDevice> device, int w, int h) {
  MTLTextureDescriptor* td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                   width:NSUInteger(w)
                                  height:NSUInteger(h)
                               mipmapped:NO];
  td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  td.storageMode = MTLStorageModePrivate;
  return [device newTextureWithDescriptor:td];
}

id<MTLTexture> make_denoise_texture(id<MTLDevice> device, int w, int h,
                                    MTLPixelFormat format,
                                    MTLTextureUsage usage) {
  MTLTextureDescriptor* td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:format
                                   width:NSUInteger(w)
                                  height:NSUInteger(h)
                               mipmapped:NO];
  // The prepare kernel writes every input texture, and the resolve kernel
  // reads the denoised output; keep both bits on all of them so one helper
  // covers the whole seam.
  td.usage = usage | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  td.storageMode = MTLStorageModePrivate;
  return [device newTextureWithDescriptor:td];
}

}  // namespace

bool gpu_display_encode(void* command_buffer, const GpuFilmSnapshot& film,
                        const GpuDisplayParams& params, void* out_buffer,
                        size_t out_bytes, void* out_texture, std::string* err,
                        GpuDisplayInfo* info) {
  if (err) err->clear();
  if (info) *info = GpuDisplayInfo{};
  if (!command_buffer || !film.buffer || !out_buffer || !out_texture) {
    if (err) *err = "display: missing command buffer, film, output, or texture";
    return false;
  }
  if (film.width <= 0 || film.height <= 0) {
    if (err) *err = "display: empty film extent";
    return false;
  }
  if (params.display < 0 || params.display > 2) {
    if (err) *err = "display: unknown transform index";
    return false;
  }
  if (params.upsampler < 0 || params.upsampler > 2) {
    if (err) *err = "display: unknown upsampler type";
    return false;
  }

  Pipeline& p = pipeline();
  if (!p.ready) {
    if (err) *err = p.error.empty() ? "pipeline not ready" : p.error;
    return false;
  }
  id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)command_buffer;
  id<MTLBuffer> film_buf = (__bridge id<MTLBuffer>)film.buffer;
  id<MTLBuffer> out_buf = (__bridge id<MTLBuffer>)out_buffer;
  id<MTLTexture> texture = (__bridge id<MTLTexture>)out_texture;
  if ([cb device] != p.device) {
    if (err) *err = "display: command buffer belongs to a different device";
    return false;
  }
  if (texture.pixelFormat != MTLPixelFormatRGBA8Unorm) {
    if (err) *err = "display: texture format disagrees with the display tail";
    return false;
  }
  const int out_w = int(texture.width);
  const int out_h = int(texture.height);
  if (out_w <= 0 || out_h <= 0) {
    if (err) *err = "display: empty output extent";
    return false;
  }
  const size_t needed = size_t(out_w) * size_t(out_h) * 4;
  if (out_bytes < needed) {
    if (err) *err = "display: output buffer is smaller than the frame";
    return false;
  }

  // The output extent may differ from the film only when an upsampler was
  // requested. Equal extents force the historical identity path, so a
  // "metalfx" request on a full-resolution film is byte-identical to "none".
  const bool extent_differs = out_w != film.width || out_h != film.height;
  if (extent_differs && params.upsampler == 0) {
    if (err)
      *err = "display: output extent differs from the film without an upsampler";
    return false;
  }
  // An upsampler only grows the display; a smaller extent would silently be a
  // downscale and MetalFX does not define that contract.
  if (extent_differs &&
      (out_w < film.width || out_h < film.height)) {
    if (err) *err = "display: upsampler output is smaller than the film";
    return false;
  }
  int effective = extent_differs ? params.upsampler : 0;
  std::string fallback;
  if (effective == 2 && !gpu_upsampler_available(2, &fallback)) {
    effective = 1;
    if (fallback.empty()) fallback = "MetalFX spatial scaling is unavailable";
  }

  const shader::ShaderKey key = shader::default_key(shader::Entry::Display);
  id<MTLComputePipelineState> pso = pso_for(key, err);
  if (!pso) return false;
  const ThreadgroupShape tg = pso_threadgroup(key, pso);

  // ── PF6 post chain (docs/design/64 §4.PF6) ───────────────────────────────
  //
  // The energy family, CA and Vignette are a float mirror of the CPU layers,
  // encoded on one shared chain buffer in the display command buffer before the
  // tail. The CPU stays the parity oracle; denoise/hot pixels/clamp never reach
  // this path (the supervisor keeps them on `apply_post`). When no stage is
  // active the historical tail runs unchanged on the raw film buffer.
  const PostSettings& post = params.post;
  const int fw = film.width;
  const int fh = film.height;
  const int bw = std::max(1, fw / 4);
  const int bh = std::max(1, fh / 4);
  const size_t base_floats = size_t(bw) * size_t(bh) * 3;
  const size_t frame_floats = size_t(fw) * size_t(fh) * 3;

  const bool bloom_active =
      post.bloom && post.bloom_power > 0.0 && fw >= 2 && fh >= 2;
  const bool flare_active = post.lens_flare && post.flare_strength > 0.0;
  const bool glare_active =
      post.glare && post.glare_power > 0.0 && fw >= 2 && fh >= 2;
  const bool ca_active = post.chroma_aberration && post.chroma_amount > 0.0 &&
                         fw >= 2 && fh >= 2;
  // PF8: the linked procedural mask rides the device chain as one Texture
  // record; the CPU build path already rejects image masks.
  const bool ca_masked =
      ca_active && post.chroma_mask_texture.kind != kTextureNone;
  const bool vignette_active =
      post.vignette && post.vignette_strength > 0.0 && fw >= 2 && fh >= 2;
  const bool chain_active = bloom_active || flare_active || glare_active ||
                            ca_active || vignette_active;

  // Mip ladders reuse one region: bloom accumulates before flare/glare, and
  // glare rewrites the same offsets after bloom is done.
  int bloom_levels = 0;
  int glare_levels = 0;
  std::vector<int> bloom_lw, bloom_lh, glare_lw, glare_lh;
  size_t bloom_mip_floats = 0;
  size_t glare_mip_floats = 0;
  auto build_ladder = [&](double start, double end, int* levels,
                          std::vector<int>* lw, std::vector<int>* lh,
                          size_t* total) {
    const int capacity = bloom_mip_capacity(fw, fh);
    *levels = bloom_level_count(start, end, capacity);
    const int base_w = std::max(1, fw / 4);
    const int base_h = std::max(1, fh / 4);
    lw->assign(size_t(*levels), 1);
    lh->assign(size_t(*levels), 1);
    *total = 0;
    for (int i = 0; i < *levels; ++i) {
      const int shift = std::min(i, 30);
      (*lw)[size_t(i)] = std::max(1, base_w >> shift);
      (*lh)[size_t(i)] = std::max(1, base_h >> shift);
      *total += size_t((*lw)[size_t(i)]) * size_t((*lh)[size_t(i)]) * 3;
    }
  };
  if (bloom_active) {
    build_ladder(post.bloom_spread_start, post.bloom_spread_end, &bloom_levels,
                 &bloom_lw, &bloom_lh, &bloom_mip_floats);
  }
  if (glare_active) {
    build_ladder(post.glare_spread_start, post.glare_spread_end, &glare_levels,
                 &glare_lw, &glare_lh, &glare_mip_floats);
  }
  const int bloom_blur_radius =
      std::max(1, int(std::lround(
                        bloom_spread_px(post.bloom_spread_start, fw, fh,
                                        post.bloom_scale_with_film_size) /
                        4.0)));
  const int glare_ray_amount = std::max(1, post.glare_ray_amount);
  const int glare_fan = glare_fan_sample_count(post.glare_angle_blur);

  id<MTLBuffer> tail_source = film_buf;
  if (chain_active) {
    // Align every slot to 16 bytes (4 floats) so the blit offsets stay inside
    // Metal's buffer-offset rules. Work is first; the tail binds offset 0.
    size_t cursor = 0;
    auto take = [&](size_t count) -> uint32_t {
      const uint32_t at = uint32_t(cursor);
      cursor = (cursor + count + 3u) & ~size_t(3u);
      return at;
    };
    const uint32_t work_offset = take(frame_floats);
    const bool need_seed = bloom_active || glare_active;
    uint32_t seed_offset = 0;
    uint32_t low_offset = 0;
    uint32_t scratch_offset = 0;
    uint32_t sources_offset = 0;
    uint32_t acc_offset = 0;
    uint32_t ca_offset = 0;
    if (need_seed) seed_offset = take(base_floats);
    if (flare_active) {
      low_offset = take(base_floats);
      scratch_offset = take(base_floats);
      // Eight (x, y, r, g, b, footprint-weight) records plus the count.
      sources_offset = take(size_t(8 * 6 + 1));
    }
    if (glare_active) acc_offset = take(base_floats);
    if (ca_active) ca_offset = take(frame_floats);
    const uint32_t mip_base = uint32_t(cursor);
    const size_t max_mip = std::max(bloom_mip_floats, glare_mip_floats);
    cursor = (cursor + max_mip + 3u) & ~size_t(3u);
    if (cursor == 0) {
      if (err) *err = "display: empty post chain";
      return false;
    }

    id<MTLBuffer> chain_buf =
        [p.device newBufferWithLength:cursor * sizeof(float)
                              options:MTLResourceStorageModePrivate];
    if (!chain_buf) {
      if (err) *err = "display: could not allocate the post chain";
      return false;
    }
    tail_source = chain_buf;

    // PF8: the CA mask pin is one procedural Texture record. A small shared
    // buffer is bound at PostBinding::Mask for every post entry; kernels that
    // do not read it ignore the binding. Non-textured CA keeps the uniform
    // `chroma_mask` channel and never allocates this buffer.
    id<MTLBuffer> mask_buf = nil;
    if (ca_masked) {
      const GTexture mask = plan_to_gtexture(post.chroma_mask_texture);
      mask_buf = [p.device newBufferWithBytes:&mask
                                       length:sizeof(mask)
                                      options:MTLResourceStorageModeShared];
      if (!mask_buf) {
        if (err) *err = "display: could not allocate the CA mask record";
        return false;
      }
    }

    auto fill_zero = [&](uint32_t off, size_t count) -> bool {
      if (count == 0) return true;
      id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
      if (!blit) {
        if (err) *err = "display: could not create a blit encoder";
        return false;
      }
      [blit fillBuffer:chain_buf
                 range:NSMakeRange(size_t(off) * sizeof(float),
                                   count * sizeof(float))
                 value:0];
      [blit endEncoding];
      return true;
    };

    auto dispatch_post = [&](shader::Entry entry, const GDisplayFrame& frame,
                             int width, int height) -> bool {
      const shader::ShaderKey pkey = shader::default_key(entry);
      id<MTLComputePipelineState> ps = pso_for(pkey, err);
      if (!ps) return false;
      const ThreadgroupShape ptg = pso_threadgroup(pkey, ps);
      id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
      if (!enc) {
        if (err) *err = "display: could not create a post encoder";
        return false;
      }
      [enc setComputePipelineState:ps];
      [enc setBytes:&frame length:sizeof(frame)
            atIndex:NSUInteger(shader::PostBinding::Frame)];
      [enc setBuffer:chain_buf offset:0
              atIndex:NSUInteger(shader::PostBinding::Chain)];
      [enc setBuffer:(mask_buf ? mask_buf : chain_buf)
              offset:0
              atIndex:NSUInteger(shader::PostBinding::Mask)];
      [enc dispatchThreads:MTLSizeMake(NSUInteger(std::max(width, 1)),
                                       NSUInteger(std::max(height, 1)), 1)
          threadsPerThreadgroup:MTLSizeMake(NSUInteger(ptg.x),
                                            NSUInteger(ptg.y), 1)];
      [enc endEncoding];
      return true;
    };

    // Stage 1: copy the resolved film into the chain work image.
    {
      id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
      if (!blit) {
        if (err) *err = "display: could not create a blit encoder";
        return false;
      }
      [blit copyFromBuffer:film_buf
              sourceOffset:0
                  toBuffer:chain_buf
         destinationOffset:size_t(work_offset) * sizeof(float)
                      size:frame_floats * sizeof(float)];
      [blit endEncoding];
    }

    GDisplayFrame df;
    df.film_width = uint32_t(fw);
    df.film_height = uint32_t(fh);
    df.film_stride = 3;
    df.out_stride = 4;
    df.exposure = params.exposure;
    df.display = uint32_t(params.display);
    df.flags = params.dither ? 1u : 0u;
    df.dither_strength = params.dither_strength;
    df.work_offset = work_offset;
    df.seed_offset = seed_offset;
    df.low_offset = low_offset;
    df.scratch_offset = scratch_offset;
    df.sources_offset = sources_offset;
    df.acc_offset = acc_offset;
    df.ca_offset = ca_offset;
    df.vignette_strength = float(post.vignette_strength);

    // Stage 2: bloom ladder + power-normalized add.
    if (bloom_active) {
      if (!fill_zero(seed_offset, base_floats)) return false;
      df.seed_offset = seed_offset;
      df.stage_gate = float(post.bloom_min_brightness);
      df.bloom_levels = uint32_t(bloom_levels);
      df.mip_count = uint32_t(bloom_levels);
      size_t rel = 0;
      for (int i = 0; i < bloom_levels; ++i) {
        df.mip_offset[i] = mip_base + uint32_t(rel);
        df.mip_width[i] = uint32_t(bloom_lw[size_t(i)]);
        df.mip_height[i] = uint32_t(bloom_lh[size_t(i)]);
        rel += size_t(bloom_lw[size_t(i)]) * size_t(bloom_lh[size_t(i)]) * 3;
      }
      df.bloom_blur_radius = uint32_t(bloom_blur_radius);
      if (!dispatch_post(shader::Entry::PostSeed, df, bw, bh)) return false;
      for (int i = 0; i < bloom_levels; ++i) {
        df.current_level = uint32_t(i);
        if (!dispatch_post(shader::Entry::PostBloomLevel, df,
                           bloom_lw[size_t(i)], bloom_lh[size_t(i)]))
          return false;
      }
      df.bloom_power = float(post.bloom_power);
      df.bloom_spectral_intensity = float(post.bloom_spectral_intensity);
      // PF7: the kernel keeps its per-level hue step; the host folds the
      // film-size compensation and the mip-unit phase into hue turns so the
      // device chain mirrors the CPU `spectral_phase_mips` contract.
      const double bloom_phase =
          spectral_phase_mips(post.bloom_spectral_shift, fw, fh,
                              post.bloom_scale_with_film_size);
      df.bloom_spectral_shift = float(bloom_phase * (1.0 / 6.0));
      if (!dispatch_post(shader::Entry::PostBloomAdd, df, fw, fh))
        return false;
    }

    // Stage 3: flare (bright pass -> capped source list -> ghosts/primary).
    if (flare_active) {
      if (!fill_zero(low_offset, base_floats)) return false;
      df.seed_offset = low_offset;
      df.stage_gate = float(post.flare_min_brightness);
      // PostFlareSources precomputes the primary footprint weight sums from
      // the aperture shape; every flare field must be staged before it runs.
      df.flare_strength = float(post.flare_strength);
      df.flare_extent = float(post.flare_extent);
      df.flare_aspect = float(post.flare_aperture_aspect);
      df.flare_blades = uint32_t(std::max(0, post.flare_aperture_blades));
      df.flare_rotation = float(post.flare_aperture_rotation);
      df.flare_roundedness = float(post.flare_aperture_roundedness);
      if (!dispatch_post(shader::Entry::PostSeed, df, bw, bh)) return false;
      if (!dispatch_post(shader::Entry::PostFlareSources, df, 1, 1))
        return false;
      df.stage_flags = 1u;  // low -> scratch
      if (!dispatch_post(shader::Entry::PostBox3, df, bw, bh)) return false;
      df.stage_flags = 0u;  // scratch -> low
      if (!dispatch_post(shader::Entry::PostBox3, df, bw, bh)) return false;
      if (!dispatch_post(shader::Entry::PostFlareAdd, df, fw, fh))
        return false;
    }

    // Stage 4: glare streaks, per ray and per ladder level.
    if (glare_active) {
      if (!fill_zero(seed_offset, base_floats)) return false;
      if (!fill_zero(acc_offset, base_floats)) return false;
      df.seed_offset = seed_offset;
      df.stage_gate = float(post.glare_min_brightness);
      df.glare_levels = uint32_t(glare_levels);
      df.mip_count = uint32_t(glare_levels);
      df.glare_ray_amount = uint32_t(glare_ray_amount);
      df.glare_fan = uint32_t(glare_fan);
      df.glare_angle_deg = float(post.glare_angle);
      df.glare_blur_deg = float(post.glare_angle_blur);
      df.glare_power = float(post.glare_power);
      df.glare_spectral_intensity = float(post.glare_spectral_intensity);
      const double glare_phase =
          spectral_phase_mips(post.glare_spectral_shift, fw, fh,
                              post.glare_scale_with_film_size);
      df.glare_spectral_shift = float(glare_phase * (1.0 / 6.0));
      size_t rel = 0;
      for (int i = 0; i < glare_levels; ++i) {
        df.mip_offset[i] = mip_base + uint32_t(rel);
        df.mip_width[i] = uint32_t(glare_lw[size_t(i)]);
        df.mip_height[i] = uint32_t(glare_lh[size_t(i)]);
        rel += size_t(glare_lw[size_t(i)]) * size_t(glare_lh[size_t(i)]) * 3;
      }
      if (!dispatch_post(shader::Entry::PostSeed, df, bw, bh)) return false;
      for (int ray = 0; ray < glare_ray_amount; ++ray) {
        df.current_ray = uint32_t(ray);
        for (int level = 0; level < glare_levels; ++level) {
          df.current_level = uint32_t(level);
          if (!dispatch_post(shader::Entry::PostGlareLevel, df,
                             glare_lw[size_t(level)], glare_lh[size_t(level)]))
            return false;
          if (!dispatch_post(shader::Entry::PostGlareAccumulate, df, bw, bh))
            return false;
        }
      }
      if (!dispatch_post(shader::Entry::PostGlareAdd, df, fw, fh))
        return false;
    }

    // Stage 5: chromatic aberration reads the pre-CA snapshot and writes work.
    // PF8 sets stage_flags bit 1 when the mask pin is a procedural texture.
    if (ca_active) {
      {
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        if (!blit) {
          if (err) *err = "display: could not create a blit encoder";
          return false;
        }
        [blit copyFromBuffer:chain_buf
                sourceOffset:size_t(work_offset) * sizeof(float)
                    toBuffer:chain_buf
           destinationOffset:size_t(ca_offset) * sizeof(float)
                        size:frame_floats * sizeof(float)];
        [blit endEncoding];
      }
      df.stage_flags = ca_masked ? 2u : 0u;
      df.chroma_shift = float(chroma_shift_px(post.chroma_amount, fw, fh));
      df.chroma_mask = float(post.chroma_mask);
      if (!dispatch_post(shader::Entry::PostChroma, df, fw, fh))
        return false;
    }

    // Stage 6: PF8 vignette gain, in place after CA and before the tail.
    if (vignette_active) {
      df.stage_flags = 0u;
      df.vignette_strength = float(post.vignette_strength);
      if (!dispatch_post(shader::Entry::PostVignette, df, fw, fh))
        return false;
    }
  }

  // Emits the display tail at `out_w`x`out_h`, sampling the source film. For
  // the MetalFX input this runs at the film extent (identity).
  auto encode_tail = [&](int width, int height) -> bool {
    GDisplayFrame df;
    df.width = uint32_t(width);
    df.height = uint32_t(height);
    df.film_width = uint32_t(film.width);
    df.film_height = uint32_t(film.height);
    df.exposure = params.exposure;
    df.display = uint32_t(params.display);
    df.flags = params.dither ? 1u : 0u;
    df.dither_strength = params.dither_strength;
    df.film_stride = 3;
    df.out_stride = 4;

    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    if (!enc) {
      if (err) *err = "display: could not create a compute encoder";
      return false;
    }
    [enc setComputePipelineState:pso];
    [enc setBytes:&df length:sizeof(df)
          atIndex:NSUInteger(shader::DisplayBinding::Frame)];
    [enc setBuffer:tail_source offset:0
            atIndex:NSUInteger(shader::DisplayBinding::Film)];
    [enc setBuffer:out_buf offset:0
            atIndex:NSUInteger(shader::DisplayBinding::Out)];
    [enc dispatchThreads:MTLSizeMake(NSUInteger(width), NSUInteger(height), 1)
        threadsPerThreadgroup:MTLSizeMake(NSUInteger(tg.x), NSUInteger(tg.y), 1)];
    [enc endEncoding];
    return true;
  };

  auto blit_buffer_to_texture = [&](id<MTLTexture> dst, int width,
                                    int height) -> bool {
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    if (!blit) {
      if (err) *err = "display: could not create a blit encoder";
      return false;
    }
    const size_t bytes = size_t(width) * size_t(height) * 4;
    [blit copyFromBuffer:out_buf
            sourceOffset:0
       sourceBytesPerRow:NSUInteger(width) * 4
     sourceBytesPerImage:bytes
              sourceSize:MTLSizeMake(NSUInteger(width), NSUInteger(height), 1)
               toTexture:dst
        destinationSlice:0
        destinationLevel:0
       destinationOrigin:MTLOriginMake(0, 0, 0)];
    [blit endEncoding];
    return true;
  };

  auto blit_texture_to_texture = [&](id<MTLTexture> src,
                                     id<MTLTexture> dst) -> bool {
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    if (!blit) {
      if (err) *err = "display: could not create a blit encoder";
      return false;
    }
    [blit copyFromTexture:src
              sourceSlice:0
              sourceLevel:0
             sourceOrigin:MTLOriginMake(0, 0, 0)
               sourceSize:MTLSizeMake(src.width, src.height, 1)
                toTexture:dst
         destinationSlice:0
         destinationLevel:0
        destinationOrigin:MTLOriginMake(0, 0, 0)];
    [blit endEncoding];
    return true;
  };

  // The API contract says `out_buffer` always holds the final packed RGBA8
  // frame. MetalFX writes its own private output, so copy it back before the
  // texture blit; callers that read the shared buffer still see the display.
  auto blit_texture_to_buffer = [&](id<MTLTexture> src, id<MTLBuffer> dst,
                                    int width, int height) -> bool {
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    if (!blit) {
      if (err) *err = "display: could not create a blit encoder";
      return false;
    }
    const size_t bytes = size_t(width) * size_t(height) * 4;
    [blit copyFromTexture:src
              sourceSlice:0
              sourceLevel:0
             sourceOrigin:MTLOriginMake(0, 0, 0)
               sourceSize:MTLSizeMake(NSUInteger(width), NSUInteger(height), 1)
                 toBuffer:dst
        destinationOffset:0
   destinationBytesPerRow:NSUInteger(width) * 4
 destinationBytesPerImage:bytes];
    [blit endEncoding];
    return true;
  };

  bool encoded = false;
  if (effective == 2) {
    // The scaler and its private textures are device-wide; reconfigure only
    // when the extent or color-space mode changes.
    std::lock_guard<std::mutex> lock(p.upscale_mutex);
    const int mode =
        params.display == 0
            ? int(MTLFXSpatialScalerColorProcessingModeLinear)
            : int(MTLFXSpatialScalerColorProcessingModePerceptual);
    if (!p.fx_scaler || p.fx_in_w != film.width ||
        p.fx_in_h != film.height || p.fx_out_w != out_w ||
        p.fx_out_h != out_h || p.fx_mode != mode) {
      MTLFXSpatialScalerDescriptor* descriptor =
          [MTLFXSpatialScalerDescriptor new];
      descriptor.colorTextureFormat = MTLPixelFormatRGBA8Unorm;
      descriptor.outputTextureFormat = MTLPixelFormatRGBA8Unorm;
      descriptor.inputWidth = NSUInteger(film.width);
      descriptor.inputHeight = NSUInteger(film.height);
      descriptor.outputWidth = NSUInteger(out_w);
      descriptor.outputHeight = NSUInteger(out_h);
      descriptor.colorProcessingMode =
          (MTLFXSpatialScalerColorProcessingMode)mode;
      p.fx_scaler = [descriptor newSpatialScalerWithDevice:p.device];
      p.fx_input = make_upscale_texture(p.device, film.width, film.height);
      p.fx_output = make_upscale_texture(p.device, out_w, out_h);
      p.fx_in_w = film.width;
      p.fx_in_h = film.height;
      p.fx_out_w = out_w;
      p.fx_out_h = out_h;
      p.fx_mode = mode;
    }
    if (p.fx_scaler && p.fx_input && p.fx_output) {
      if (!encode_tail(film.width, film.height)) return false;
      if (!blit_buffer_to_texture(p.fx_input, film.width, film.height))
        return false;
      p.fx_scaler.colorTexture = p.fx_input;
      p.fx_scaler.inputContentWidth = NSUInteger(film.width);
      p.fx_scaler.inputContentHeight = NSUInteger(film.height);
      p.fx_scaler.outputTexture = p.fx_output;
      [p.fx_scaler encodeToCommandBuffer:cb];
      if (!blit_texture_to_buffer(p.fx_output, out_buf, out_w, out_h))
        return false;
      if (!blit_texture_to_texture(p.fx_output, texture)) return false;
      encoded = true;
    } else {
      // A scaler creation failure is named and downgraded to the linear path
      // instead of failing the whole display handoff.
      effective = 1;
      fallback = "MetalFX scaler creation failed";
      p.fx_scaler = nil;
      p.fx_input = nil;
      p.fx_output = nil;
    }
  }

  if (effective != 2) {
    if (!encode_tail(out_w, out_h)) return false;
    if (!blit_buffer_to_texture(texture, out_w, out_h)) return false;
    encoded = true;
  }
  if (!encoded) {
    if (err) *err = "display: no display path was encoded";
    return false;
  }

  if (info) {
    info->requested = params.upsampler;
    info->upsampler = effective;
    info->upsampled = extent_differs;
    info->fallback = fallback;
  }
  return true;
}

bool gpu_denoise_encode(void* command_buffer, const GpuFilmSnapshot& film,
                        const GpuDenoiseGuides& guides,
                        const GpuDenoiseParams& params,
                        GpuDenoiseResult* out, std::string* err) {
  if (err) err->clear();
  if (out) *out = GpuDenoiseResult{};
  if (!out) {
    if (err) *err = "denoise: missing result";
    return false;
  }
  std::string why;
  if (!gpu_denoiser_available(params.method, &why)) {
    if (err) *err = "denoise: " + why;
    return false;
  }
  if (!command_buffer || !film.buffer) {
    if (err) *err = "denoise: missing command buffer or film";
    return false;
  }
  if (film.width <= 0 || film.height <= 0) {
    if (err) *err = "denoise: empty film extent";
    return false;
  }
  // MetalFX divides the input color by `preExposure`, so a non-positive value
  // would produce Inf; refuse it instead of writing a bad snapshot.
  if (!(params.pre_exposure > 0.0f) || !std::isfinite(params.pre_exposure)) {
    if (err) *err = "denoise: pre_exposure must be positive and finite";
    return false;
  }
  Pipeline& p = pipeline();
  if (!p.ready) {
    if (err) *err = p.error.empty() ? "pipeline not ready" : p.error;
    return false;
  }
  id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)command_buffer;
  id<MTLBuffer> film_buf = (__bridge id<MTLBuffer>)film.buffer;
  if ([cb device] != p.device) {
    if (err) *err = "denoise: command buffer belongs to a different device";
    return false;
  }

  const shader::ShaderKey prepare_key =
      shader::default_key(shader::Entry::DenoisePrepare);
  const shader::ShaderKey resolve_key =
      shader::default_key(shader::Entry::DenoiseResolve);
  id<MTLComputePipelineState> prepare_pso = pso_for(prepare_key, err);
  if (!prepare_pso) return false;
  id<MTLComputePipelineState> resolve_pso = pso_for(resolve_key, err);
  if (!resolve_pso) return false;
  const ThreadgroupShape prepare_tg = pso_threadgroup(prepare_key, prepare_pso);
  const ThreadgroupShape resolve_tg = pso_threadgroup(resolve_key, resolve_pso);

  // The scaler, its guide textures and its private output are device-wide.
  // Reconfigure only on an extent change; history lives in the scaler.
  std::lock_guard<std::mutex> lock(p.denoise_mutex);
  if (!p.dn_scaler || p.dn_w != film.width || p.dn_h != film.height) {
    @autoreleasepool {
      MTLFXTemporalDenoisedScalerDescriptor* descriptor =
          [[MTLFXTemporalDenoisedScalerDescriptor alloc] init];
      descriptor.inputWidth = NSUInteger(film.width);
      descriptor.inputHeight = NSUInteger(film.height);
      descriptor.outputWidth = NSUInteger(film.width);
      descriptor.outputHeight = NSUInteger(film.height);
      descriptor.colorTextureFormat = MTLPixelFormatRGBA16Float;
      descriptor.depthTextureFormat = MTLPixelFormatR32Float;
      descriptor.motionTextureFormat = MTLPixelFormatRG16Float;
      descriptor.diffuseAlbedoTextureFormat = MTLPixelFormatRGBA16Float;
      descriptor.normalTextureFormat = MTLPixelFormatRGBA16Float;
      descriptor.outputTextureFormat = MTLPixelFormatRGBA16Float;
      // The first slice does not consume denoise-strength or reactive masks;
      // leaving them off keeps the contract free of the undefined
      // `denoise-strength` numeric semantics (docs/design/90 open question 6).
      descriptor.denoiseStrengthMaskTextureEnabled = NO;
      descriptor.reactiveMaskTextureEnabled = NO;
      // Compile the underlying effect during creation. The default (async)
      // path leaves a Metal compiler worker running after the last command
      // buffer completes; a short-lived host that exits immediately then
      // races the framework's own teardown. Synchronous init makes the seam
      // deterministic for the gate and for one-shot CLI renders.
      descriptor.requiresSynchronousInitialization = YES;

      p.dn_scaler = [descriptor newTemporalDenoisedScalerWithDevice:p.device];
      if (!p.dn_scaler) {
        if (err) *err = "denoise: MetalFX scaler creation failed";
        p.dn_color = p.dn_albedo = p.dn_normal = nil;
        p.dn_depth = p.dn_motion = p.dn_output = nil;
        p.dn_w = p.dn_h = 0;
        return false;
      }
      p.dn_color = make_denoise_texture(
          p.device, film.width, film.height, MTLPixelFormatRGBA16Float,
          [p.dn_scaler colorTextureUsage]);
      p.dn_albedo = make_denoise_texture(
          p.device, film.width, film.height, MTLPixelFormatRGBA16Float,
          [p.dn_scaler diffuseAlbedoTextureUsage]);
      p.dn_normal = make_denoise_texture(
          p.device, film.width, film.height, MTLPixelFormatRGBA16Float,
          [p.dn_scaler normalTextureUsage]);
      p.dn_depth = make_denoise_texture(
          p.device, film.width, film.height, MTLPixelFormatR32Float,
          [p.dn_scaler depthTextureUsage]);
      p.dn_motion = make_denoise_texture(
          p.device, film.width, film.height, MTLPixelFormatRG16Float,
          [p.dn_scaler motionTextureUsage]);
      p.dn_output = make_denoise_texture(
          p.device, film.width, film.height, MTLPixelFormatRGBA16Float,
          [p.dn_scaler outputTextureUsage]);
      if (!p.dn_color || !p.dn_albedo || !p.dn_normal || !p.dn_depth ||
          !p.dn_motion || !p.dn_output) {
        if (err) *err = "denoise: MetalFX guide/output texture creation failed";
        p.dn_scaler = nil;
        p.dn_color = p.dn_albedo = p.dn_normal = nil;
        p.dn_depth = p.dn_motion = p.dn_output = nil;
        p.dn_w = p.dn_h = 0;
        return false;
      }
      p.dn_w = film.width;
      p.dn_h = film.height;
      static std::once_flag denoise_exit_once;
      std::call_once(denoise_exit_once,
                     [] { std::atexit(release_denoise_resources_at_exit); });
    }
  }

  const size_t out_count =
      size_t(film.width) * size_t(film.height) * size_t(3);
  id<MTLBuffer> out_buf = [p.device
      newBufferWithLength:out_count * sizeof(float)
                  options:MTLResourceStorageModeShared];
  if (!out_buf) {
    if (err) *err = "denoise: cannot allocate the packed float3 result";
    return false;
  }

  // Guide buffers are bound unconditionally; the frame flags gate every read.
  // A missing guide aliases the film buffer so the prepare kernel's unused
  // branch never dereferences a null resource.
  id<MTLBuffer> albedo_buf =
      guides.albedo ? (__bridge id<MTLBuffer>)guides.albedo : film_buf;
  id<MTLBuffer> normal_buf =
      guides.normal ? (__bridge id<MTLBuffer>)guides.normal : film_buf;
  id<MTLBuffer> depth_buf =
      guides.depth ? (__bridge id<MTLBuffer>)guides.depth : film_buf;
  id<MTLBuffer> motion_buf =
      guides.motion ? (__bridge id<MTLBuffer>)guides.motion : film_buf;

  GDenoiseFrame frame;
  frame.width = uint32_t(film.width);
  frame.height = uint32_t(film.height);
  frame.flags = (guides.albedo ? 1u : 0u) | (guides.normal ? 2u : 0u) |
                (guides.depth ? 4u : 0u) | (guides.motion ? 8u : 0u);
  frame.pre_exposure = params.pre_exposure;

  {
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    if (!enc) {
      if (err) *err = "denoise: could not create the prepare encoder";
      return false;
    }
    [enc setComputePipelineState:prepare_pso];
    [enc setBytes:&frame length:sizeof(frame)
          atIndex:NSUInteger(shader::DenoisePrepareBinding::Frame)];
    [enc setBuffer:film_buf offset:0
           atIndex:NSUInteger(shader::DenoisePrepareBinding::Film)];
    [enc setBuffer:albedo_buf offset:0
           atIndex:NSUInteger(shader::DenoisePrepareBinding::Albedo)];
    [enc setBuffer:normal_buf offset:0
           atIndex:NSUInteger(shader::DenoisePrepareBinding::Normal)];
    [enc setBuffer:depth_buf offset:0
           atIndex:NSUInteger(shader::DenoisePrepareBinding::Depth)];
    [enc setBuffer:motion_buf offset:0
           atIndex:NSUInteger(shader::DenoisePrepareBinding::Motion)];
    [enc setTexture:p.dn_color atIndex:0];
    [enc setTexture:p.dn_albedo atIndex:1];
    [enc setTexture:p.dn_normal atIndex:2];
    [enc setTexture:p.dn_depth atIndex:3];
    [enc setTexture:p.dn_motion atIndex:4];
    [enc dispatchThreads:MTLSizeMake(NSUInteger(film.width),
                                     NSUInteger(film.height), 1)
        threadsPerThreadgroup:MTLSizeMake(NSUInteger(prepare_tg.x),
                                          NSUInteger(prepare_tg.y), 1)];
    [enc endEncoding];
  }

  @autoreleasepool {
    p.dn_scaler.colorTexture = p.dn_color;
    p.dn_scaler.diffuseAlbedoTexture = p.dn_albedo;
    p.dn_scaler.normalTexture = p.dn_normal;
    p.dn_scaler.depthTexture = p.dn_depth;
    p.dn_scaler.motionTexture = p.dn_motion;
    p.dn_scaler.outputTexture = p.dn_output;
    p.dn_scaler.jitterOffsetX = 0.0f;
    p.dn_scaler.jitterOffsetY = 0.0f;
    p.dn_scaler.motionVectorScaleX = 1.0f;
    p.dn_scaler.motionVectorScaleY = 1.0f;
    p.dn_scaler.preExposure = params.pre_exposure;
    p.dn_scaler.shouldResetHistory = params.reset_history ? YES : NO;
    // `denoise_prepare` writes reversed depth (1 near, 0 far/background).
    p.dn_scaler.depthReversed = YES;
    p.dn_scaler.worldToViewMatrix = matrix_identity_float4x4;
    p.dn_scaler.viewToClipMatrix = matrix_identity_float4x4;
    [p.dn_scaler encodeToCommandBuffer:cb];
  }

  {
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    if (!enc) {
      if (err) *err = "denoise: could not create the resolve encoder";
      return false;
    }
    [enc setComputePipelineState:resolve_pso];
    [enc setBytes:&frame length:sizeof(frame)
          atIndex:NSUInteger(shader::DenoiseResolveBinding::Frame)];
    [enc setBuffer:out_buf offset:0
           atIndex:NSUInteger(shader::DenoiseResolveBinding::Out)];
    [enc setTexture:p.dn_output atIndex:0];
    [enc dispatchThreads:MTLSizeMake(NSUInteger(film.width),
                                     NSUInteger(film.height), 1)
        threadsPerThreadgroup:MTLSizeMake(NSUInteger(resolve_tg.x),
                                          NSUInteger(resolve_tg.y), 1)];
    [enc endEncoding];
  }

  std::shared_ptr<void> owner((__bridge_retained void*)out_buf,
                              [](void* ptr) { (void)CFBridgingRelease(ptr); });
  out->film.buffer = (__bridge void*)out_buf;
  out->film.width = film.width;
  out->film.height = film.height;
  out->film.pass = film.pass;
  out->film.passes = film.passes;
  out->film.owner = std::move(owner);
  out->method = params.method;
  out->temporal_history = true;
  out->fallback.clear();
  return true;
}

bool gpu_denoise_host(const float* film_rgb, int width, int height,
                      const float* albedo, const float* normal,
                      const float* depth, const float* motion,
                      bool reset_history, float pre_exposure,
                      std::vector<float>* out, std::string* err) {
  if (err) err->clear();
  if (!film_rgb || width <= 0 || height <= 0 || !out) {
    if (err) *err = "metalfx: missing film or extent";
    return false;
  }
  if (!(pre_exposure > 0.0f) || !std::isfinite(pre_exposure)) {
    if (err) *err = "metalfx: pre_exposure must be positive and finite";
    return false;
  }
  @autoreleasepool {
    std::string device_err;
    id<MTLDevice> device = current_device(&device_err);
    if (!device) {
      if (err) *err = device_err.empty() ? std::string("no Metal device")
                                        : device_err;
      return false;
    }
    static id<MTLCommandQueue> queue;
    if (!queue) queue = [device newCommandQueue];
    if (!queue) {
      if (err) *err = "metalfx: cannot create a command queue";
      return false;
    }
    auto upload = [&](const float* src, size_t count) -> id<MTLBuffer> {
      if (!src) return nil;
      return [device newBufferWithBytes:src
                                 length:count * sizeof(float)
                                options:MTLResourceStorageModeShared];
    };
    const size_t pixels = size_t(width) * size_t(height);
    id<MTLBuffer> film_buf = upload(film_rgb, pixels * 3);
    id<MTLBuffer> albedo_buf = upload(albedo, albedo ? pixels * 3 : 0);
    id<MTLBuffer> normal_buf = upload(normal, normal ? pixels * 3 : 0);
    id<MTLBuffer> depth_buf = upload(depth, depth ? pixels : 0);
    id<MTLBuffer> motion_buf = upload(motion, motion ? pixels * 2 : 0);
    if (!film_buf) {
      if (err) *err = "metalfx: film upload failed";
      return false;
    }

    GpuFilmSnapshot snapshot;
    snapshot.buffer = (__bridge void*)film_buf;
    snapshot.width = width;
    snapshot.height = height;
    snapshot.pass = 1;
    snapshot.passes = 1;

    GpuDenoiseGuides guides;
    guides.albedo = albedo ? (__bridge void*)albedo_buf : nullptr;
    guides.normal = normal ? (__bridge void*)normal_buf : nullptr;
    guides.depth = depth ? (__bridge void*)depth_buf : nullptr;
    guides.motion = motion ? (__bridge void*)motion_buf : nullptr;

    GpuDenoiseParams params;
    params.method = 1;  // MetalFX temporal denoiser
    params.reset_history = reset_history;
    params.pre_exposure = pre_exposure;

    id<MTLCommandBuffer> cb = [queue commandBuffer];
    if (!cb) {
      if (err) *err = "metalfx: cannot create a command buffer";
      return false;
    }
    GpuDenoiseResult result;
    std::string encode_err;
    if (!gpu_denoise_encode((__bridge void*)cb, snapshot, guides, params,
                            &result, &encode_err)) {
      if (err) *err = encode_err.empty() ? "metalfx: encode failed" : encode_err;
      return false;
    }
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted) {
      if (err) *err = "metalfx: denoise command buffer did not complete";
      return false;
    }
    id<MTLBuffer> out_buf = (__bridge id<MTLBuffer>)result.film.buffer;
    if (!out_buf) {
      if (err) *err = "metalfx: missing output buffer";
      return false;
    }
    const float* src = reinterpret_cast<const float*>([out_buf contents]);
    if (!src) {
      if (err) *err = "metalfx: output buffer is not shared";
      return false;
    }
    out->assign(src, src + pixels * 3);
    return true;
  }
}

// ── TV2 volume upload ───────────────────────────────────────────────────────
//
// TV2 mirrors the CPU oracle's TV1 march. All three role fields share one grid
// and are packed into a single float stream (density, temperature, flame) in
// x-fastest order. A missing temperature disables emission; a missing flame
// becomes an all-ones gate, matching march_volume's `gate = 1` fallback.
struct VolumeUpload {
  bool active = false;
  std::vector<float> values;
  F4 origin{0, 0, 0, 0};
  F4 voxel{1, 1, 1, 0};
  int dims[3] = {0, 0, 0};
  float extinction = 1.0f;
  float emission_scale = 1.0f;
  float t0 = 300.0f, t1 = 3000.0f;
  float flame_gate = 1.0f;
  float step_voxels = 0.5f;
  int max_steps = 1024;
  int shadow_steps = 64;
  float scattering_albedo = 0.0f;
  float anisotropy = 0.0f;
  float single_scatter_factor = 1.0f;
};

static VolumeUpload build_volume_upload(const EnginePlan& plan, std::string* err) {
  if (err) err->clear();
  VolumeUpload up;
  if (plan.volumes.empty()) return up;
  const PlanVolume& v = plan.volumes.front();
  if (v.payload < 0 ||
      size_t(v.payload) >= plan.volume_payloads.size() ||
      v.density_field < 0) {
    if (err) *err = "metal: volume plan has no density payload";
    return up;
  }
  const PlanVolumePayload& payload = plan.volume_payloads[size_t(v.payload)];
  if (size_t(v.density_field) >= payload.fields.size()) {
    if (err) *err = "metal: volume density field is out of range";
    return up;
  }
  const VolumeField& density = payload.fields[size_t(v.density_field)];
  if (density.sampling != kVolumeSamplingCenter) {
    if (err) *err = "metal: TV2 needs a center-sampled density field";
    return up;
  }
  const VolumeField* temperature =
      v.temperature_field >= 0 &&
              size_t(v.temperature_field) < payload.fields.size()
          ? &payload.fields[size_t(v.temperature_field)]
          : nullptr;
  const VolumeField* flame =
      v.flame_field >= 0 && size_t(v.flame_field) < payload.fields.size()
          ? &payload.fields[size_t(v.flame_field)]
          : nullptr;
  auto same_grid = [&](const VolumeField& f) {
    return f.sampling == kVolumeSamplingCenter && f.dims[0] == density.dims[0] &&
           f.dims[1] == density.dims[1] && f.dims[2] == density.dims[2] &&
           f.origin.x == density.origin.x && f.origin.y == density.origin.y &&
           f.origin.z == density.origin.z &&
           f.voxel_size.x == density.voxel_size.x &&
           f.voxel_size.y == density.voxel_size.y &&
           f.voxel_size.z == density.voxel_size.z &&
           f.values.size() == density.values.size();
  };
  if ((temperature && !same_grid(*temperature)) ||
      (flame && !same_grid(*flame))) {
    if (err)
      *err = "metal: TV2 needs density/temperature/flame on the same grid; "
             "the CPU oracle can be used for mixed payloads";
    return up;
  }

  up.active = true;
  up.origin = f4(density.origin);
  up.voxel = f4(density.voxel_size);
  up.dims[0] = density.dims[0];
  up.dims[1] = density.dims[1];
  up.dims[2] = density.dims[2];
  up.extinction = float(v.extinction);
  up.emission_scale = temperature ? float(v.emission_scale) : 0.0f;
  up.t0 = float(v.temperature_t0);
  up.t1 = float(v.temperature_t1);
  up.flame_gate = v.flame_gate ? 1.0f : 0.0f;
  up.step_voxels = float(v.step_size_voxels);
  up.max_steps = v.max_steps;
  up.shadow_steps = v.shadow_steps;
  up.scattering_albedo = float(v.scattering_albedo);
  up.anisotropy = float(v.anisotropy);
  up.single_scatter_factor = float(v.single_scatter_factor);

  const size_t n = density.values.size();
  up.values.resize(n * 3);
  std::memcpy(up.values.data(), density.values.data(), n * sizeof(float));
  if (temperature) {
    std::memcpy(up.values.data() + n, temperature->values.data(),
                n * sizeof(float));
  } else {
    std::fill(up.values.begin() + n, up.values.begin() + 2 * n, 0.0f);
  }
  if (flame) {
    std::memcpy(up.values.data() + 2 * n, flame->values.data(),
                n * sizeof(float));
  } else {
    std::fill(up.values.begin() + 2 * n, up.values.end(), 1.0f);
  }
  return up;
}

bool gpu_render(const Scene& scene, RenderOptions opt, std::vector<float>* rgb_out,
                RenderStats* stats, std::string* err,
                const GpuProgressFn& progress, AovBuffers* aov_out,
                RenderControl* control, const GpuFilmSnapshotFn& snapshot) {
  auto t0 = std::chrono::steady_clock::now();
  if (err) err->clear();
  if (control && !control->checkpoint()) {
    if (err) *err = "render cancelled";
    return false;
  }
  if (!rgb_out) {
    if (err) *err = "gpu_render: null output";
    return false;
  }
  if (opt.aov_mask & ~unsigned(kAovBitAllKnown)) {
    if (err) *err = "aov mask has unknown bits";
    return false;
  }
  if (opt.aov_mask && !aov_out) {
    if (err) *err = "AOVs requested without output buffers";
    return false;
  }
  // TV2 (docs/design/69): Volume scenes are rendered by the Metal transport
  // with the same emission/absorption march as the CPU oracle. Unsupported
  // payloads are refused by build_volume_upload, never rendered as empty space.

  Pipeline& p = pipeline();
  if (!p.ready) {
    if (err) *err = p.error;
    return false;
  }

  // LV1b (docs/design/57 §4 LV1): a matching retained state skips the scene
  // translation and every GPU buffer allocation. The camera is not part of the
  // key; the caller sets `retain_plan` for camera-only restarts.
  //
  // LM3 (docs/design/59 §4.3): a classified shading/light edit sets
  // `allow_partial_plan`. The combined key then misses (the content hash
  // changed), but the retained state is still a reuse candidate: the allocation
  // block below rebinds the domains whose keys and structural counts match and
  // rebuilds only the changed domain. `plan_reused` stays the full-plan fact.
  const auto t_engine = std::chrono::steady_clock::now();
  std::shared_ptr<GpuSceneState> previous;
  bool full_key_match = false;
  if (opt.retain_plan && opt.plan_key != 0) {
    std::lock_guard<std::mutex> lock(p.scene_mutex);
    // use_count()==1 means only the global slot owns the state. A competing
    // render would share the accumulator and AOV buffers, so it rebuilds
    // instead; the slot can still be replaced without invalidating the other
    // render's shared_ptr.
    if (p.retained_scene && p.retained_scene.use_count() == 1) {
      full_key_match = p.retained_scene->key == opt.plan_key;
      const bool domain_candidate =
          opt.allow_partial_plan && opt.geometry_key != 0 &&
          opt.placement_key != 0 && opt.shading_key != 0 && opt.light_key != 0;
      if (full_key_match || domain_candidate) previous = p.retained_scene;
    }
  }
  auto build_plan_into = [&](GpuSceneState* target) -> bool {
    std::string plan_err;
    build_engine_plan(scene, opt.base_dir, &target->plan, &plan_err,
                      opt.camera_override.enabled ? &opt.camera_override
                                                  : nullptr,
                      opt.frame_index);
    if (!target->plan.error.empty()) {
      if (err) *err = target->plan.error;
      return false;
    }
    if (!plan_err.empty()) {
      if (err) *err = plan_err;
      return false;
    }
    return true;
  };

  // A full-key match reuses the retained state object in place. Anything else
  // (including a partial candidate) translates into a fresh state, so a failed
  // or partial build never mutates the retained one.
  bool plan_reused = full_key_match && previous != nullptr;
  std::shared_ptr<GpuSceneState> gpu_state;
  if (plan_reused) {
    gpu_state = previous;
  } else {
    gpu_state = std::make_shared<GpuSceneState>();
    if (!build_plan_into(gpu_state.get())) return false;
  }

  auto resolve_extent = [&](int* w, int* h) -> bool {
    *w = gpu_state->plan.res_w;
    *h = gpu_state->plan.res_h;
    if (!opt.resolution_over.empty()) {
      const size_t x = opt.resolution_over.find('x');
      if (x == std::string::npos) {
        if (err) *err = "resolution must be WxH";
        return false;
      }
      *w = std::atoi(opt.resolution_over.substr(0, x).c_str());
      *h = std::atoi(opt.resolution_over.substr(x + 1).c_str());
    }
    if (*w <= 0 || *h <= 0 || *w > 16384 || *h > 16384) {
      if (err) *err = "bad resolution";
      return false;
    }
    return true;
  };
  int W = 0, H = 0;
  if (!resolve_extent(&W, &H)) return false;
  // F3 internal film resolution (docs/design/34 §4.0i). The display/readback
  // extent stays W×H; accumulation happens at IW×IH and resolve_film box-averages
  // it down. Scale 1 is the historical one-to-one path.
  const int film_scale = opt.film_scale;
  if (film_scale != 1 && film_scale != 2 && film_scale != 4) {
    if (err) *err = "film_scale must be 1, 2, or 4";
    return false;
  }
  const long long IW64 = static_cast<long long>(W) * film_scale;
  const long long IH64 = static_cast<long long>(H) * film_scale;
  if (IW64 * IH64 > 67108864) {
    if (err)
      *err = "film_scale makes the internal film exceed 67,108,864 pixels";
    return false;
  }
  const int IW = static_cast<int>(IW64);
  const int IH = static_cast<int>(IH64);
  // A retained state is only valid for the shape it was built for. The caller
  // folds these into `plan_key`; verify anyway so a bad key rebuilds instead of
  // binding mismatched buffers. LM3 keeps the design rule that an extent change
  // is always a full rebuild.
  if (plan_reused &&
      (gpu_state->width != W || gpu_state->height != H ||
       gpu_state->scale != film_scale ||
       gpu_state->aov_mask != (opt.aov_mask & unsigned(kAovBitAllKnown)))) {
    gpu_state = std::make_shared<GpuSceneState>();
    if (!build_plan_into(gpu_state.get())) return false;
    plan_reused = false;
    previous.reset();
    if (!resolve_extent(&W, &H)) return false;
  }
  const EnginePlan& plan = gpu_state->plan;
  GpuSceneState& built = *gpu_state;
  const double engine_build_ms = plan_reused ? 0.0 : ms_since(t_engine);
  // The neural radiance cache is implemented by the CPU oracle in this slice
  // (docs/design/43 §5.2). Ignoring the knob here would be a placebo toggle,
  // so the Metal backend names the limitation instead.
  if (plan.nrc_enabled) {
    if (err)
      *err = "metal: the neural radiance cache is not implemented on this "
             "backend; render with the CPU oracle (docs/design/43 §5.2)";
    return false;
  }
  // Per-light importance votes (docs/design/43 §4, S1b). The vote ring rides
  // the consolidated OSL argument buffer (ids 71/72) because the direct table
  // is full. `vote_table` is rebuilt from the plan so the host can restore the
  // power CDF and fold each batch's observations without another GPU pass.
  std::vector<LightTableEntry> vote_table = build_light_table(plan);
  const bool ai_lights = plan.light_sampling == kPlanLightSamplingAi &&
                         !opt.debug_sample &&
                         light_votes_enabled(int(vote_table.size()));
  LightVoteState gpu_votes;
  bool light_votes_applied = false;
  long long light_vote_observations = 0;
  int light_vote_updates = 0;
  long long light_vote_dropped = 0;
  id<MTLBuffer> light_vote_obs_buf = nil;
  id<MTLBuffer> light_vote_cursor_buf = nil;
  if (ai_lights) {
    light_vote_obs_buf =
        [p.device newBufferWithLength:NSUInteger(kLightVoteRingCapacity) *
                                      sizeof(GLightVoteObs)
                              options:MTLResourceStorageModeShared];
    light_vote_cursor_buf =
        [p.device newBufferWithLength:sizeof(uint32_t)
                              options:MTLResourceStorageModeShared];
    if (!light_vote_obs_buf || !light_vote_cursor_buf) {
      if (err) *err = "metal: could not allocate the light vote ring";
      return false;
    }
    std::memset([light_vote_obs_buf contents], 0,
                NSUInteger(kLightVoteRingCapacity) * sizeof(GLightVoteObs));
    std::memset([light_vote_cursor_buf contents], 0, sizeof(uint32_t));
    light_votes_reset(&gpu_votes, vote_table.size());
  } else {
    // The kernel gates every vote access on `Frame.sdf.y`, but Metal still
    // wants a resident resource for each argument-buffer pointer.
    light_vote_obs_buf = make_buffer(p.device, nullptr, 0);
    light_vote_cursor_buf = make_buffer(p.device, nullptr, 0);
  }

  int spp = opt.spp <= 0 ? (plan.spp > 0 ? plan.spp : 4) : opt.spp;
  // LM4 retained-film continuation. `spp` is the total target; when the
  // retained plan matches and the caller supplies a lower accumulated count,
  // the batch loop runs only the missing samples and resolves by the total.
  // A miss keeps the full `spp` path and is named in `full_update_reason`.
  const bool film_continued =
      plan_reused && opt.continue_film && opt.sample_offset == 0 &&
      opt.film_samples > 0 &&
      opt.film_samples < static_cast<unsigned long long>(spp);
  const int accumulated_samples = film_continued ? int(opt.film_samples) : 0;
  const int pending_samples = spp - accumulated_samples;
  // LM4: per-pixel count actually represented by the resolved film at the last
  // publish boundary. It equals `spp` for a complete render and can be lower
  // when the supervisor's convergence rule stopped the batch loop early, so a
  // later continuation resumes from the real offset instead of the target.
  int completed_samples = accumulated_samples;
  // OV2 dispatch-shape overrides. One thread still owns one pixel, so the
  // threadgroup geometry only changes scheduling; OV4 makes the default a
  // per-PSO choice (manifest workgroup, clamped to the pipeline limit) and
  // treats these values as an explicit override for the transport dispatch.
  const unsigned override_tgx =
      opt.threadgroup_x > 0 ? unsigned(opt.threadgroup_x) : 0u;
  const unsigned override_tgy =
      opt.threadgroup_y > 0 ? unsigned(opt.threadgroup_y) : 0u;
  if (override_tgx > 1024 || override_tgy > 1024 ||
      uint64_t(override_tgx ? override_tgx : 1) *
              (override_tgy ? override_tgy : 1) >
          1024) {
    if (err) *err = "metal: threadgroup must be 1..1024 threads per group";
    return false;
  }
  const int spp_per_pass_override =
      opt.spp_per_pass > 0 ? std::min(opt.spp_per_pass, spp) : 0;
  const unsigned aov_mask = opt.aov_mask & unsigned(kAovBitAllKnown);
  if (aov_out) init_aov_buffers(aov_out, W, H, aov_mask);

  // Traversal selection (OV1). The environment hook is for harnesses and
  // tests; it only overrides `kAuto`, never an explicit request.
  TraversalMode traversal = opt.traversal;
  if (traversal == TraversalMode::kAuto) {
    const char* env = std::getenv("TETOPATH_TRAVERSE");
    if (env && *env) {
      if (std::strcmp(env, "sw") == 0 || std::strcmp(env, "software") == 0) {
        traversal = TraversalMode::kSoftware;
      } else if (std::strcmp(env, "hw") == 0 ||
                 std::strcmp(env, "hardware") == 0) {
        traversal = TraversalMode::kHardware;
      } else {
        if (err)
          *err = "TETOPATH_TRAVERSE expects 'sw' or 'hw', got '" +
                 std::string(env) + "'";
        return false;
      }
    }
  }
  const bool hw_supported = [p.device supportsRaytracing];

  // ── flatten the engine plan into GPU buffers ─────────────────────────────
  std::vector<PlanTexture> plan_textures;
  std::vector<GTexture> textures;
  auto texture_slot = [&](const PlanTexture& pt) -> int {
    if (pt.kind == kTextureNone) return -1;
    for (size_t i = 0; i < plan_textures.size(); ++i)
      if (same_texture(plan_textures[i], pt)) return int(i);
    GTexture g = plan_to_gtexture(pt);
    plan_textures.push_back(pt);
    textures.push_back(g);
    return int(textures.size()) - 1;
  };

  std::vector<GMaterial> materials;
  std::vector<GLayerOp> layer_ops;
  materials.reserve(plan.materials.size());
  auto layer_scalar_default = [](LayerEffect effect) {
    if (effect == LayerEffect::kRoughness) return 0.5;
    if (effect == LayerEffect::kSpecular) return 0.05;
    return 0.0;
  };
  auto append_layer_op = [&](const LayerNode& node, int kind) {
    GLayerOp op;
    op.kind = kind;
    op.effect = int(node.effect);
    op.blend = int(node.blend);
    op.mask = node.has_mask ? texture_slot(node.mask) : -1;
    op.texture = node.has_texture ? texture_slot(node.texture) : -1;
    op.has_effect = node.has_effect ? 1 : 0;
    op.has_value = node.has_value ? 1 : 0;
    op.opacity = float(node.opacity);
    op.value = float(node.has_value ? node.value
                                    : layer_scalar_default(node.effect));
    op.color = f4(node.color, 0.0f);
    layer_ops.push_back(op);
    return int(layer_ops.size()) - 1;
  };
  std::function<void(const std::vector<LayerNode>&)> append_layer_nodes =
      [&](const std::vector<LayerNode>& nodes) {
        for (const LayerNode& node : nodes) {
          if (node.group) {
            const int begin = append_layer_op(node, 0);
            append_layer_nodes(node.children);
            const int end = append_layer_op(node, 1);
            layer_ops[begin].jump = end;
            continue;
          }
          if (!node.has_effect || !layer_effect_per_hit(node.effect)) continue;
          append_layer_op(node, 2);
        }
      };
  // O4 Stage A: one plan-wide parameter buffer. Every program's block keeps
  // its emitted MSL layout; concatenate with 16-byte alignment so a table
  // entry's `constant void*` stays aligned for float4 members.
  std::vector<int> osl_offsets(plan.osl_programs.size(), 0);
  std::vector<uint8_t> osl_param_bytes;
  for (size_t i = 0; i < plan.osl_programs.size(); ++i) {
    while (osl_param_bytes.size() % 16 != 0) osl_param_bytes.push_back(0);
    osl_offsets[i] = int(osl_param_bytes.size());
    const auto& block = plan.osl_programs[i]->param_block;
    osl_param_bytes.insert(osl_param_bytes.end(), block.begin(), block.end());
  }
  built.osl_param_buf =
      make_buffer(p.device, osl_param_bytes.data(), osl_param_bytes.size());

  // Stage B closure scratch. One packet per internal pixel keeps the dispatch
  // index trivial; the buffer is private (the host never reads it) and only
  // allocated when the plan actually contains a closure program. The status
  // word is shared because the host turns a dropped/unsupported lobe into a
  // named render error after completion.
  bool has_closure = false;
  for (const auto& program : plan.osl_programs)
    if (program->role == "closure") has_closure = true;
  if (has_closure) {
    const size_t closure_pixels = size_t(IW) * size_t(IH);
    if (!built.osl_closure_packets ||
        built.osl_closure_pixels != closure_pixels) {
      const size_t packet_bytes =
          closure_pixels * size_t(kOslClosurePacketBytes);
      built.osl_closure_packets =
          [p.device newBufferWithLength:packet_bytes
                                options:MTLResourceStorageModePrivate];
      built.osl_closure_status =
          [p.device newBufferWithLength:sizeof(uint32_t)
                                options:MTLResourceStorageModeShared];
      built.osl_closure_pixels = closure_pixels;
      if (!built.osl_closure_packets || !built.osl_closure_status) {
        if (err)
          *err = "Stage B closure transport: could not allocate " +
                 std::to_string(packet_bytes) +
                 " B of packet scratch for " + std::to_string(closure_pixels) +
                 " pixels";
        return false;
      }
      std::memset([built.osl_closure_status contents], 0, sizeof(uint32_t));
    }
  } else {
    // No closure program: bind valid dummy resources so the consolidated
    // argument buffer is always fully populated. The kernel never enters the
    // closure branch without `shader.z == 1`.
    built.osl_closure_packets = make_buffer(p.device, nullptr, 0);
    built.osl_closure_status = [p.device
        newBufferWithLength:sizeof(uint32_t)
                    options:MTLResourceStorageModeShared];
    built.osl_closure_pixels = 0;
    if (!built.osl_closure_packets || !built.osl_closure_status) {
      if (err) *err = "metal: could not allocate the OSL closure dummies";
      return false;
    }
    std::memset([built.osl_closure_status contents], 0, sizeof(uint32_t));
  }

  // O2 `printf` debug ring. Always bound (the link-wrapper signature takes a
  // pointer even when the program prints nothing), reset before each dispatch
  // so the host reads exactly that dispatch's records.
  if (!built.osl_print_ring) {
    built.osl_print_ring =
        [p.device newBufferWithLength:sizeof(OslPrintRingValues)
                              options:MTLResourceStorageModeShared];
    if (!built.osl_print_ring) {
      if (err) *err = "metal: could not allocate the OSL printf debug ring";
      return false;
    }
    std::memset([built.osl_print_ring contents], 0,
                sizeof(OslPrintRingValues));
  }

  // O4 Stage A texture transport: build the per-program nested tables once
  // per content set. The hash covers the decoded pixels, so a retained or
  // progressive render reuses the uploads while an image/program edit rebuilds
  // them.
  const uint64_t texture_hash = osl_texture_hash(plan);
  if (built.osl_texture_set_hash != texture_hash ||
      built.osl_texture_tables.size() != plan.osl_programs.size()) {
    OslTextureResources resources;
    std::string texture_err;
    if (!build_osl_texture_resources(p.device, plan, &resources,
                                     &texture_err)) {
      if (err) *err = texture_err;
      return false;
    }
    built.osl_texture_tables = std::move(resources.tables);
    built.osl_textures = std::move(resources.textures);
    built.osl_texture_set_hash = texture_hash;
  }

  for (const auto& source : plan.materials) {
    // Per-hit effects read the unflattened base; plan-time effects consume the
    // compiler's flatten, because the kernel evaluates only the live ops.
    const PlanMaterial& base = source;
    const PlanMaterial& flat = source.layers ? source.layers->flattened : source;
    GMaterial g;
    g.albedo = f4(base.albedo, float(base.roughness));
    const float f0 = float(base.specular);
    g.specular = F4{float(f0 * base.specular_color.x),
                    float(f0 * base.specular_color.y),
                    float(f0 * base.specular_color.z), float(int(flat.model))};
    g.transmission = F4{float(flat.transmission_color.x),
                        float(flat.transmission_color.y),
                        float(flat.transmission_color.z),
                        float(flat.transmission)};
    g.media = F4{float(flat.ior), float(flat.transmission_depth),
                 flat.fake_shadows ? 1.0f : 0.0f, float(flat.diffuse_model)};
    g.dispersion = F4{float(flat.dispersion_a), float(flat.dispersion_b),
                      float(flat.dispersion_scale), float(flat.sheen_roughness)};
    g.sheen = f4(flat.sheen_color, float(flat.sheen));
    g.coat = F4{float(flat.coat_roughness), float(flat.coat_ior),
                float(flat.coat_darkening), float(flat.coat)};
    g.surface = F4{float(flat.round_edges), float(flat.round_edges_roundness),
                   float(flat.diffuse_roughness), float(flat.metalness)};
    g.emission = f4(flat.emission_color, float(flat.emission_weight));
    g.detail = F4{float(flat.bump_strength), float(flat.normal_scale),
                  float(flat.coat_bump_strength), float(flat.coat_normal_scale)};
    g.albedo_tex = texture_slot(base.texture);
    g.roughness_tex = texture_slot(base.roughness_texture);
    g.specular_tex = texture_slot(base.specular_texture);
    g.bump_tex = texture_slot(flat.bump_texture);
    g.normal_tex = texture_slot(flat.normal_texture);
    g.coat_bump_tex = texture_slot(flat.coat_bump_texture);
    g.coat_normal_tex = texture_slot(flat.coat_normal_texture);
    if (source.osl_program >= 0 &&
        size_t(source.osl_program) < osl_offsets.size()) {
      // z selects the visible-function table: 0 = Stage A surface, 1 = Stage
      // B closure. The fixed path leaves x = -1 and never consults it.
      const int role = source.osl && source.osl->role == "closure" ? 1 : 0;
      // B2b16: `shader.w` marks a fully transparent closure program so the
      // shadow gate lets the ray pass (binary, like fakeShadows).
      const int shadow_transparent = source.osl_shadow_transparent ? 1 : 0;
      g.shader = I4{source.osl_program, osl_offsets[size_t(source.osl_program)],
                    role, shadow_transparent};
    }
    if (source.layers) {
      const int begin = int(layer_ops.size());
      append_layer_nodes(source.layers->nodes);
      g.layers = I4{begin, int(layer_ops.size()) - begin, 0, 0};
    }
    materials.push_back(g);
  }

  std::vector<GSphere> spheres;
  if (plan.has_sphere) {
    GSphere s;
    s.center = f4(plan.sphere.c, float(plan.sphere.r));
    s.material = plan.sphere.material;
    spheres.push_back(s);
  }

  std::vector<GPlane> planes;
  planes.reserve(plan.planes.size());
  for (const auto& pp : plan.planes) {
    GPlane g;
    g.y = float(pp.y);
    g.material = pp.material;
    planes.push_back(g);
  }

  std::vector<GOslSdf> sdfs;
  sdfs.reserve(plan.sdfs.size());
  for (const auto& ps : plan.sdfs) {
    GOslSdf g;
    g.bounds_min = f4(ps.bounds_min);
    g.bounds_max = f4(ps.bounds_max);
    g.center_scale = F4{float(ps.center.x), float(ps.center.y),
                        float(ps.center.z), float(ps.scale)};
    g.params = F4{float(ps.power), float(ps.bailout), float(ps.epsilon),
                  float(ps.max_distance)};
    g.params2 = F4{float(ps.fold_scale), float(ps.min_radius),
                   float(ps.fixed_radius), float(ps.step_scale)};
    g.julia_c = F4{float(ps.julia_c[0]), float(ps.julia_c[1]),
                   float(ps.julia_c[2]), float(ps.julia_c[3])};
    g.meta = I4{ps.iterations, ps.max_steps, ps.material, ps.program};
    g.params3 = F4{float(ps.inversion_radius), float(ps.similarity_scale),
                   float(ps.min_radius), float(ps.box_limit)};
    g.meta2 = I4{ps.variant, ps.rotate ? 1 : 0, int(ps.warps.size()),
                 ps.polyhedron};
    for (int i = 0; i < 16; ++i) {
      if (size_t(i) < ps.warps.size()) {
        const PlanWarp& w = ps.warps[size_t(i)];
        g.warp[i] = F4{float(w.kind), float(w.axis), float(w.amount),
                       float(w.amount2)};
      } else {
        g.warp[i] = F4{0.0f, 0.0f, 0.0f, 0.0f};
      }
    }
    sdfs.push_back(g);
  }

  std::vector<GTriGeom> tri_geom;
  std::vector<GTriShade> tri_shade;
  std::vector<GNode> nodes;
  std::vector<GMeshRef> meshes;
  uint64_t geometry_hash = 0xCBF29CE484222325ull;
  for (size_t mesh_index = 0; mesh_index < plan.meshes.size(); ++mesh_index) {
    const auto& pm = plan.meshes[mesh_index];
    if (!pm.mesh || pm.mesh->tris.empty() || pm.mesh->nodes.empty()) continue;
    const int tri_base = static_cast<int>(tri_geom.size());
    const int node_base = static_cast<int>(nodes.size());
    const int mesh_slot = static_cast<int>(meshes.size());

    // Emit triangles in BVH leaf order. The CPU `tri_order` already defines a
    // contiguous leaf range, so appending in that order removes the GPU-side
    // indirection and makes the acceleration-structure primitive id equal to
    // the shading record index.
    for (int idx : pm.mesh->tri_order) {
      const Tri& t = pm.mesh->tris[size_t(idx)];
      GTriGeom geom;
      geom.v0 = f4(t.v0);
      geom.v1 = f4(t.v1);
      geom.v2 = f4(t.v2);
      GTriShade shade;
      shade.sn0 = f4(t.sn0);
      shade.sn1 = f4(t.sn1);
      shade.sn2 = f4(t.sn2);
      shade.uv0 = F2{float(t.uv0.x), float(t.uv0.y)};
      shade.uv1 = F2{float(t.uv1.x), float(t.uv1.y)};
      shade.uv2 = F2{float(t.uv2.x), float(t.uv2.y)};
      shade.e0 = F4{float(t.edge[0].rn.x), float(t.edge[0].rn.y),
                    float(t.edge[0].rn.z), float(t.edge[0].alt)};
      shade.e1 = F4{float(t.edge[1].rn.x), float(t.edge[1].rn.y),
                    float(t.edge[1].rn.z), float(t.edge[1].alt)};
      shade.e2 = F4{float(t.edge[2].rn.x), float(t.edge[2].rn.y),
                    float(t.edge[2].rn.z), float(t.edge[2].alt)};
      // Phase 4.4: subset meshes carry a resolved plan slot per triangle; the
      // single-material path stays on the shape slot exactly as before.
      shade.material = pm.per_triangle_materials ? t.mat : pm.material;
      shade.mesh = mesh_slot;
      // Hash the position stream while copying: the AS is rebuilt only when
      // this key changes, so progressive publishes reuse it for free.
      const F4 words[3] = {geom.v0, geom.v1, geom.v2};
      for (const F4& w : words) {
        const float v[4] = {w.x, w.y, w.z, w.w};
        for (float f : v) {
          uint32_t bits;
          std::memcpy(&bits, &f, sizeof(bits));
          geometry_hash ^= bits;
          geometry_hash *= 0x100000001B3ull;
        }
      }
      tri_geom.push_back(geom);
      tri_shade.push_back(shade);
    }
    for (const auto& n : pm.mesh->nodes) {
      GNode g;
      g.lo[0] = n.lo[0];
      g.lo[1] = n.lo[1];
      g.lo[2] = n.lo[2];
      g.hi[0] = n.hi[0];
      g.hi[1] = n.hi[1];
      g.hi[2] = n.hi[2];
      g.left = n.left < 0 ? -1 : n.left + node_base;
      if (n.tri_count > 0) {
        const int start = tri_base + n.tri_start;
        if (start > 0xFFFFFF || n.tri_count > 0xFF) {
          if (err) *err = "metal: compact BVH node exceeds 24-bit/8-bit packing";
          return false;
        }
        g.start_count = node_start_count(start, n.tri_count);
      } else {
        g.start_count = 0;
      }
      nodes.push_back(g);
    }

    GMeshRef m;
    m.root = node_base;
    m.smooth_shading = pm.smooth_shading ? 1 : 0;
    m.material = pm.material;
    const Mat3x4& inv = pm.world_to_object;
    m.i0 = F4{float(inv.m[0]), float(inv.m[1]), float(inv.m[2]), float(inv.m[3])};
    m.i1 = F4{float(inv.m[4]), float(inv.m[5]), float(inv.m[6]), float(inv.m[7])};
    m.i2 = F4{float(inv.m[8]), float(inv.m[9]), float(inv.m[10]), float(inv.m[11])};
    meshes.push_back(m);
  }

  // Descriptor table for every plan image. Texture.extra.x indexes this table;
  // the pixels themselves are uploaded as MTLTexture handles (OV4b).
  std::vector<GImage> images;
  images.reserve(plan.images.size());
  for (const auto& img : plan.images) {
    GImage g;
    g.width = img.width;
    g.height = img.height;
    images.push_back(g);
  }
  if (images.size() > size_t(shader::kMaxImageTextures)) {
    if (err)
      *err = "metal: " + std::to_string(images.size()) +
             " images exceed the contract cap of " +
             std::to_string(shader::kMaxImageTextures) +
             " (TETOPATH_MAX_IMAGES)";
    return false;
  }

  // ── camera basis (same construction as the CPU reference) ────────────────
  // A retained plan carries the camera it was translated with; the transient
  // viewport override is applied here so a camera restart never rebuilds it.
  const EnginePlan view = camera_view_plan(plan, opt.camera_override);
  Vec3 fwd, right, up;
  std::string basis_error;
  if (!camera_basis(view, &fwd, &right, &up, &basis_error)) {
    if (err) *err = basis_error;
    return false;
  }
  const double image_aspect = double(W) / double(H);
  // Mirrors render_cpu: the realistic lens's EFL replaces the thin-lens focal
  // length for the perspective-correction shift; the ray branch is separate.
  const double half_h =
      (view.realistic_lens && view.lens.efl_mm > 0.0)
          ? (view.film_w_mm / (2.0 * view.lens.efl_mm)) / image_aspect
          : camera_half_height_tangent(view, image_aspect);
  // Motion resolve needs the same film/aspect basis the transport uses.
  const double film_aspect = image_aspect * view.pixel_aspect;
  const double ortho_half_w = view.ortho_width * 0.5 * view.pixel_aspect;
  const double ortho_half_h = ortho_half_w / film_aspect;
  // `view` is shadowed by the readback staging vector later in this function;
  // keep an alias for the AOV-resolve lambda's camera basis.
  const EnginePlan& motion_view = view;
  const double perspective_shift_y =
      camera_perspective_shift_y(view, fwd, up, half_h);

  // Traversal backend for this dispatch (OV1). A hardware request on an
  // unsupported device is a loud error, not a silent software fallback.
  const bool want_hw = !tri_geom.empty() && hw_supported &&
                       traversal != TraversalMode::kSoftware;
  if (traversal == TraversalMode::kHardware && !hw_supported) {
    if (err)
      *err = "metal: hardware ray tracing was requested but this device does "
             "not support it";
    return false;
  }

  GFrame f{};
  const VolumeUpload volume = build_volume_upload(plan, err);
  if (err && !err->empty()) return false;
  // A negative extinction is the MSL "no volume" sentinel. Zero is a valid
  // extinction (pure emission), so the absent case cannot use the zero default.
  if (volume.active) {
    f.env1 = F4{volume.extinction, volume.emission_scale, volume.t0, volume.t1};
    f.env2 = F4{volume.flame_gate, volume.step_voxels, float(volume.max_steps),
                float(volume.shadow_steps)};
    f.env3 = F4{volume.origin.x, volume.origin.y, volume.origin.z,
                volume.voxel.x};
    f.env4 = F4{volume.voxel.y, volume.voxel.z, float(volume.dims[0]),
                float(volume.dims[1])};
    f.env5 = F4{float(volume.dims[2]), volume.scattering_albedo,
                volume.anisotropy, volume.single_scatter_factor};
  } else {
    f.env1 = F4{-1.0f, 0.0f, 0.0f, 0.0f};
  }
  f.cam_pos = f4(view.cam_pos);
  f.cam_fwd = f4(fwd);
  f.cam_right = f4(right);
  f.cam_up = f4(up);
  f.sun_dir = f4(plan.sun_dir);
  // Fold the intensity knobs into the radiance once on the host; the kernel
  // no longer multiplies them per hit.
  f.sun_color = f4(plan.sun_color * ((plan.sun_present && plan.sun_active)
                                         ? plan.sun_intensity
                                         : 0.0),
                   1.0f);
  if (plan.environment.advanced) {
    // Advanced environment: keep raw colors and carry intensity in .w so the
    // kernel applies tint/rotation once.
    f.sky = f4(plan.sky);
    f.sky.w = float(plan.sky_intensity);
    f.ground = f4(plan.ground);
  } else {
    f.sky = f4(plan.sky * plan.sky_intensity);
    f.ground = f4(plan.ground * plan.sky_intensity);
  }
  f.half_h = float(half_h);
  f.aspect = float(image_aspect);
  f.focus_dist = float(view.focus_dist);
  f.focal_len_mm = float(view.focal_len_mm);
  f.fstop = float(view.fstop);
  f.gi_clamp_value = float(plan.gi_clamp_value);
  // Bit field (kernels.metal Frame): bit 0 GI clamp, bit 1 ray-cone filter,
  // bit 2 any-hit shadow query. Bit 2 is safe only when no uploaded mesh can
  // pass a shadow ray (fakeShadows); otherwise the kernel must keep the
  // advance-and-continue loop to find the next blocking primitive. Spheres and
  // planes are tested separately and keep their own material gate, so only the
  // mesh set matters here. Mirrors `material_blocks_shadow`.
  bool any_hit_shadow = true;
  for (const auto& pm : plan.meshes) {
    if (pm.material < 0 || pm.material >= int(plan.materials.size())) continue;
    // An OSL material can change transmission per hit, so the plan-time
    // material gate is not authoritative: keep the advance-and-continue loop.
    if (plan.materials[size_t(pm.material)].osl_program >= 0) {
      any_hit_shadow = false;
      break;
    }
    if (!plan_material_blocks_shadow(plan.materials[size_t(pm.material)])) {
      any_hit_shadow = false;
      break;
    }
  }
  f.gi_clamp = (plan.gi_clamp ? 1 : 0) | (plan.ray_cone ? 2 : 0) |
               (any_hit_shadow ? 4 : 0);
  if (plan.ray_cone) log_line("DBG ray_cone=1 half_h=%.5f ortho=%d W=%d H=%d gi=%d", f.half_h, int(plan.ortho), W, H, f.gi_clamp);
  // The host and kernel must agree on whether the gate is active: a budget
  // below the minimum makes it inert, so the kernel must not touch the dummy
  // state binding.
  f.adaptive = F4{(plan.adaptive && spp >= plan.adaptive_min_samples) ? 1.0f
                                                                     : 0.0f,
                  float(plan.adaptive_strength),
                  float(plan.adaptive_min_samples),
                  float(opt.direct_mode)};
  f.lens = F4{float(view.aperture_aspect), float(view.aperture_blades),
              float(view.aperture_rotation_deg * M_PI / 180.0),
              float(view.aperture_roundedness)};
  f.camera2 = F4{view.ortho ? 1.0f : 0.0f, float(view.ortho_width),
                 float(view.lens_shift_x), float(view.lens_shift_y)};
  f.camera3 = F4{float(view.lens_distortion), float(view.near_clip),
                 float(view.far_clip), float(view.pixel_aspect)};
  f.camera4 = F4{float(view.optical_vignette_distance),
                 float(view.optical_vignette_scale),
                 view.seidel_aberrations ? 1.0f : 0.0f,
                 float(perspective_shift_y)};
  f.camera5 = F4{float(view.spherical_aberration), float(view.coma),
                 float(view.astigmatism), float(view.field_curvature)};
  f.lens2 = F4{float(view.aperture_edge), float(view.central_obstruction),
               0.0f, 0.0f};
  // Realistic lens (design 25 §6g). Inactive plans leave the whole block
  // zeroed, so the kernel's `lens_meta.z` gate keeps the thin lens
  // bit-identical. The prescription is flattened here because the kernel
  // cannot see the C++ vectors.
  if (view.realistic_lens && !view.lens.surfaces.empty()) {
    if (view.lens.surfaces.size() > size_t(kMaxLensSurfaces) ||
        view.lens.vertex_mm.size() != view.lens.surfaces.size()) {
      if (err)
        *err = "metal: realistic lens has " +
               std::to_string(view.lens.surfaces.size()) +
               " surfaces; the contract cap is " +
               std::to_string(kMaxLensSurfaces);
      return false;
    }
    f.lens_meta = I4{int(view.lens.surfaces.size()), view.lens.stop_index, 1,
                     view.lens_pinhole ? 1 : 0};
    f.lens_meta2 = F4{float(view.lens_film_mm), float(view.lens_k_chief),
                      float(view.lens_k_pupil),
                      float(view.lens_stop_radius_m)};
    f.lens_meta3 = F4{
        float(0.5 * view.film_w_mm * view.pixel_aspect / 1000.0),
        float(0.5 * view.film_w_mm / image_aspect / 1000.0), 0.0f, 0.0f};
    for (size_t i = 0; i < view.lens.surfaces.size(); ++i) {
      const LensSurface& s = view.lens.surfaces[i];
      f.lens_surf[i] = F4{float(s.radius_mm), float(view.lens.vertex_mm[i]),
                          float(s.ior_after), float(s.clear_radius_mm)};
    }
  }
  // Lighting lab. The Metal transport supports the analytic emitters and the
  // environment exactly; object-linking and blocker helpers are CPU-only in
  // this slice, so asking for them on this backend is a loud fallback rather
  // than a silently different image.
  if (!plan.blockers.empty()) {
    if (err)
      *err = "metal: LightBlocker helpers are not supported by the Metal "
             "transport (use the CPU backend)";
    return false;
  }
  for (const PlanLight& l : plan.lights) {
    if (!l.include.empty() || !l.exclude.empty()) {
      if (err)
        *err = "metal: light linking is not supported by the Metal transport "
               "(use the CPU backend)";
      return false;
    }
  }
  // Flattened per-aspect environment records (docs/design/62 §4). The host
  // packs four records, always bound, so the default and stack paths share one
  // kernel branch. Basic records pre-fold intensity into sky/ground exactly
  // like the historical single-environment upload.
  std::vector<GEnvRecord> env_records;
  env_records.reserve(4);
  for (int aspect = 0; aspect < 4; ++aspect) {
    const PlanEnvironment& env = plan.environments.aspect[aspect];
    GEnvRecord g{};
    if (env.advanced) {
      g.sky = F4{float(env.sky.x), float(env.sky.y), float(env.sky.z),
                 float(env.intensity)};
      g.ground = f4(env.ground);
    } else {
      g.sky = f4(env.sky * env.intensity);
      g.ground = f4(env.ground * env.intensity);
    }
    g.tint = F4{float(env.tint.x), float(env.tint.y), float(env.tint.z),
                float(env.rotation_deg * M_PI / 180.0)};
    g.horizon = F4{float(env.horizon.x), float(env.horizon.y),
                   float(env.horizon.z), env.has_horizon ? 1.0f : 0.0f};
    g.background = F4{float(env.background_color.x),
                      float(env.background_color.y),
                      float(env.background_color.z),
                      float(env.background_intensity)};
    g.advance = I4{env.advanced ? 1 : 0, env.image, env.procedural ? 1 : 0,
                   env.background_visible ? 1 : 0};
    g.flags = I4{env.selected ? 1 : 0, env.emits ? 1 : 0,
                 env.four_color ? 1 : 0, 0};
    g.zenith = F4{float(env.zenith.x), float(env.zenith.y),
                  float(env.zenith.z), float(env.sky_exponent)};
    g.nadir = F4{float(env.nadir.x), float(env.nadir.y), float(env.nadir.z),
                 float(env.ground_exponent)};
    env_records.push_back(g);
  }
  const PlanEnvironment& indirect_env = plan.environments.aspect[1];
  const bool indirect_emits = indirect_env.selected && indirect_env.emits;
  // Environment importance sampling (docs/design/66 §6.2). The CDF is appended
  // after the four EnvRecords so no transport binding is added; the kernel
  // derives its pointer from the record base. Even when disabled we append a
  // zero-valid header so the kernel read is always in bounds and falls back to
  // the historical uniform sphere.
  EnvironmentCdf env_cdf;
  const bool env_cdf_ready =
      opt.environment_is && indirect_emits &&
      build_environment_cdf(indirect_env, plan.images, &env_cdf);
  std::vector<uint8_t> env_blob(size_t(4) * sizeof(GEnvRecord), 0);
  std::memcpy(env_blob.data(), env_records.data(), env_blob.size());
  GEnvCdfHeader env_cdf_header{};
  if (env_cdf_ready) {
    env_cdf_header.width = env_cdf.header.width;
    env_cdf_header.height = env_cdf.header.height;
    env_cdf_header.valid = env_cdf.header.valid;
    env_cdf_header.scale = env_cdf.header.scale;
    env_cdf_header.total = env_cdf.header.total;
  }
  const size_t env_cdf_offset = env_blob.size();
  env_blob.resize(env_blob.size() + sizeof(GEnvCdfHeader));
  std::memcpy(env_blob.data() + env_cdf_offset, &env_cdf_header,
              sizeof(GEnvCdfHeader));
  if (env_cdf_ready) {
    const size_t row_bytes = env_cdf.row_cdf.size() * sizeof(float);
    const size_t col_bytes = env_cdf.col_cdf.size() * sizeof(float);
    const size_t lum_bytes = env_cdf.luminance.size() * sizeof(float);
    env_blob.resize(env_blob.size() + row_bytes + col_bytes + lum_bytes);
    uint8_t* dst = env_blob.data() + env_cdf_offset + sizeof(GEnvCdfHeader);
    std::memcpy(dst, env_cdf.row_cdf.data(), row_bytes);
    dst += row_bytes;
    std::memcpy(dst, env_cdf.col_cdf.data(), col_bytes);
    dst += col_bytes;
    std::memcpy(dst, env_cdf.luminance.data(), lum_bytes);
  }
  // `env0.x` is filled with the light-table count below. `env0.y` is the
  // indirect-emits gate the caustic map shares; z/w expose the flattened masks
  // for diagnostics.
  f.env0 = I4{0, indirect_emits ? 1 : 0,
              int(plan.environments.selected_mask),
              int(plan.environments.emit_mask)};
  std::vector<LightTableEntry> light_table = build_light_table(plan);
  f.env0.x = int(light_table.size());
  const std::vector<int> tri_light =
      build_tri_light(light_table, int(tri_geom.size()));
  std::vector<GLight> gpu_lights;
  gpu_lights.reserve(light_table.size());
  for (const LightTableEntry& e : light_table) {
    GLight g;
    g.position_range = F4{float(e.position.x), float(e.position.y),
                          float(e.position.z), float(e.range)};
    g.direction_type = F4{float(e.direction.x), float(e.direction.y),
                          float(e.direction.z), float(e.type)};
    g.color_intensity = F4{float(e.color.x), float(e.color.y),
                           float(e.color.z), float(e.intensity)};
    const int taps = e.shadows ? std::max(1, e.shadow_samples) : 1;
    g.right_samples = F4{float(e.right.x), float(e.right.y), float(e.right.z),
                         float(taps)};
    g.up_softness = F4{float(e.up.x), float(e.up.y), float(e.up.z),
                       float(e.shadow_softness)};
    g.size_cone = F4{float(e.size_x), float(e.size_y),
                     float(e.cone_angle * M_PI / 180.0), float(e.penumbra)};
    g.weights_bias = F4{float(e.diffuse_weight), float(e.specular_weight),
                        float(e.shadow_bias), 0.0f};
    g.two_sided = F4{e.two_sided ? 1.0f : 0.0f,
                     e.bounce_card ? 1.0f : 0.0f,
                     e.shadows ? 1.0f : 0.0f, 0.0f};
    g.sample = F4{e.cdf, float(e.area), float(e.tri_global),
                  float(e.kind)};
    gpu_lights.push_back(g);
  }
  // The light domain includes emissive triangles, so the document's `lights`
  // hash alone cannot decide GPU light-buffer reuse. Fold both flattened
  // streams: a shading edit that does not touch emission keeps this key, and an
  // emission edit changes it even when the sun did not move.
  std::uint64_t light_stream_key = hash_stream(gpu_lights);
  light_stream_key ^= hash_stream(tri_light);
  if (light_stream_key == 0) light_stream_key = 1;
  // Motion and position are host-resolved from the depth plane, so force the
  // depth write bit into the kernel mask even when the user did not request
  // the depth pass.
  f.aov_mask =
      aov_mask | ((aov_mask & (kAovBitMotion | kAovBitPosition))
                      ? unsigned(kAovBitDepth)
                      : 0u);
  f.width = IW;
  f.height = IH;
  f.inv_res = F2{1.0f / float(IW), 1.0f / float(IH)};
  f.sample_offset = opt.sample_offset + accumulated_samples;
  f.bounces = plan.bounces;
  f.budgets = I4{plan.bounce_diffuse, plan.bounce_glossy,
                 plan.bounce_specular, 0};
  // x is Russian-roulette power; y gates volume light NEE (a table of only
  // dark entries would otherwise pay for a shadow ray); z carries
  // SunLight.shadows for the volume path; w is the firefly clamp (0 = off,
  // design/14 §5), so the reserved lane widens instead of the Frame.
  f.transport = F4{float(plan.path_termination_power),
                   light_table_has_power(light_table) ? 1.0f : 0.0f,
                   plan.sun_shadows ? 1.0f : 0.0f,
                   float(plan.clamp_firefly)};
  f.has_sphere = plan.has_sphere ? 1 : 0;
  f.sphere_count = int(spheres.size());
  f.plane_count = int(planes.size());
  f.sdf = I4{int(sdfs.size()),
             ai_lights ? int(kLightVoteRingCapacity) : 0, 0, 0};
  f.tri_count = int(tri_geom.size());
  f.node_count = int(nodes.size());
  f.order_count = 0;  // OV1: leaf-contiguous buffers replaced order[]
  f.traversal = want_hw ? 1 : 0;
  f.mesh_count = int(meshes.size());
  f.material_count = int(materials.size());
  f.texture_count = int(textures.size());
  f.image_count = int(images.size());

  std::vector<int> final_counts;
  double wait_seconds = 0;
  // OV6 publish-handoff instrumentation (docs/design/34 §4.0h).
  double film_copy_seconds = 0.0;
  double aov_resolve_seconds = 0.0;
  double as_build_ms = 0.0;
  long long as_primitives = 0;
  bool as_reused = false;
  // OV4b image upload stats survive the autorelease pool.
  double image_upload_ms = 0.0;
  bool images_reused = false;
  long long image_bytes = 0;
  // OV3.5 stats survive the autorelease pool.
  bool caustics_run = false;
  std::string caustic_state = "off";
  long long caustic_requested_count = 0;
  long long caustic_environment_count = 0;
  long long caustic_deposited = 0;
  long long caustic_votes = 0;
  long long caustic_votes_total = 0;
  double caustic_build_ms = 0.0;
  int caustic_bucket_count = 0;
  // LM3 domain residency facts (docs/design/59 §4.3).
  double geometry_rebuild_ms = 0.0;
  double shading_rebuild_ms = 0.0;
  double light_rebuild_ms = 0.0;
  std::string plan_scope = "full";
  bool partial_plan_used = false;

  @autoreleasepool {
    id<MTLDevice> dev = p.device;
    // `pixel_count` is the internal transport film; the output/display film is
    // `output_pixel_count`. They differ only for F3 scale 2/4.
    const size_t output_pixel_count = size_t(W) * size_t(H);
    const size_t pixel_count = size_t(IW) * size_t(IH);
    const NSUInteger accum_bytes = NSUInteger(pixel_count * 3 * sizeof(float));
    const NSUInteger film_bytes = NSUInteger(output_pixel_count * 3 * sizeof(float));
    // Adaptive state: x sum(L), y sum(L^2), z count, w converged. The buffer
    // is allocated only for an active gate; otherwise a dummy is bound and the
    // kernel's enable flag keeps it untouched (docs/design/08 §5).
    const bool adaptive = plan.adaptive && spp >= plan.adaptive_min_samples;
    // AOV buffers are allocated only for requested passes. Bindings 10/11 are
    // always bound; the kernel gates every write on Frame.aov_mask, so the
    // dummy buffers are never dereferenced.
    const bool want_motion = (aov_mask & kAovBitMotion) != 0;
    const bool want_position = (aov_mask & kAovBitPosition) != 0;
    const bool want_geometry =
        (aov_mask & (kAovBitNormal | kAovBitDepth)) != 0 || want_motion ||
        want_position;
    const bool want_surface =
        (aov_mask & (kAovBitMaterial | kAovBitAlbedo)) != 0;
    const bool want_noise = (aov_mask & kAovBitNoise) != 0;

    id<MTLBuffer> sphere_buf = nil;
    id<MTLBuffer> plane_buf = nil;
    id<MTLBuffer> sdf_buf = nil;
    id<MTLBuffer> tri_shade_buf = nil;
    id<MTLBuffer> node_buf = nil;
    id<MTLBuffer> mesh_buf = nil;
    id<MTLBuffer> material_buf = nil;
    id<MTLBuffer> layer_op_buf = nil;
    id<MTLBuffer> light_buf = nil;
    id<MTLBuffer> tri_light_buf = nil;
    id<MTLBuffer> env_buf = nil;
    id<MTLBuffer> texture_buf = nil;
    id<MTLBuffer> image_buf = nil;
    id<MTLBuffer> image_arg_buf = nil;
    id<MTLAccelerationStructure> acceleration = nil;
    id<MTLBuffer> tri_geom_buf = nil;
    id<MTLBuffer> accum = nil;
    id<MTLBuffer> film_buf = nil;
    id<MTLBuffer> adaptive_state = nil;
    id<MTLBuffer> aov_geometry = nil;
    id<MTLBuffer> aov_surface = nil;
    id<MTLBuffer> volume_values = nil;
    id<MTLBuffer> volume_aov = nil;
    std::vector<id<MTLTexture>> bound_textures;
    std::string dispatch_err;
    GCausticParams caustic_params{};
    shader::ShaderKey caustic_key{};
    id<MTLComputePipelineState> caustic_pso = nil;
    int caustic_tg_x = 1;
    id<MTLBuffer> caustic_photon_buf = nil;
    id<MTLBuffer> caustic_head_buf = nil;
    id<MTLBuffer> caustic_next_buf = nil;
    id<MTLBuffer> caustic_counter_buf = nil;
    id<MTLBuffer> caustic_vote_buf = nil;
    id<MTLBuffer> caustic_vote_count_buf = nil;

    // OV4b: resolve/upload every plan image as a mipmapped RGBA32Float texture.
    // Shared by the full build and the LM3 shading-domain rebuild so a material
    // edit with image textures takes the same upload path (and the retained
    // chain is reused when the pixels are unchanged).
    auto bind_images = [&]() -> bool {
      if (!plan.images.empty()) {
        if (![dev supports32BitFloatFiltering]) {
          if (err)
            *err =
                "metal: this device cannot filter RGBA32Float image textures "
                "(OV4b requires 32-bit float filtering for oracle parity)";
          return false;
        }
        const uint64_t key = image_stream_key(plan.images);
        {
          std::lock_guard<std::mutex> lock(p.image_mutex);
          if (p.image_textures && p.image_key == key) {
            images_reused = true;
          } else {
            const auto t_tex = std::chrono::steady_clock::now();
            @autoreleasepool {
              NSMutableArray<id<MTLTexture>>* texs =
                  [NSMutableArray arrayWithCapacity:plan.images.size()];
              id<MTLCommandBuffer> upload_cb = [p.queue commandBuffer];
              id<MTLBlitCommandEncoder> blit = [upload_cb blitCommandEncoder];
              if (!upload_cb || !blit) {
                if (err) *err = "metal: cannot create the image upload encoder";
                return false;
              }
              for (const auto& img : plan.images) {
                if (img.width <= 0 || img.height <= 0 ||
                    img.rgba.size() <
                        size_t(img.width) * size_t(img.height) * 4) {
                  if (err)
                    *err = "metal: plan image has an invalid pixel payload";
                  return false;
                }
                MTLTextureDescriptor* td = [MTLTextureDescriptor
                    texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                 width:NSUInteger(img.width)
                                                height:NSUInteger(img.height)
                                              mipmapped:YES];
                td.usage = MTLTextureUsageShaderRead;
                td.storageMode = MTLStorageModeShared;
                id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
                if (!tex) {
                  if (err) *err = "metal: cannot allocate an image texture";
                  return false;
                }
                [tex replaceRegion:MTLRegionMake2D(0, 0, NSUInteger(img.width),
                                                   NSUInteger(img.height))
                       mipmapLevel:0
                         withBytes:img.rgba.data()
                       bytesPerRow:NSUInteger(img.width) * 16];
                [blit generateMipmapsForTexture:tex];
                [texs addObject:tex];
              }
              [blit endEncoding];
              [upload_cb commit];
              [upload_cb waitUntilCompleted];
              if (upload_cb.status == MTLCommandBufferStatusError ||
                  upload_cb.error != nil) {
                if (err)
                  *err = "metal: image upload failed: " +
                         ns_error(upload_cb.error);
                return false;
              }
              p.image_textures = texs;
              p.image_key = key;
            }
            image_upload_ms = ms_since(t_tex);
          }
          for (id<MTLTexture> tex in p.image_textures) {
            bound_textures.push_back(tex);
            image_bytes +=
                (long long)tex.width * (long long)tex.height * 16;
          }
          image_arg_buf = [dev
              newBufferWithLength:[p.image_encoder encodedLength]
                          options:MTLResourceStorageModeShared];
          if (!image_arg_buf) {
            if (err)
              *err = "metal: cannot allocate the ImageTextures argument buffer";
            return false;
          }
          [p.image_encoder setArgumentBuffer:image_arg_buf offset:0];
          for (NSUInteger i = 0; i < p.image_textures.count; ++i) {
            [p.image_encoder setTexture:p.image_textures[i] atIndex:i];
          }
        }
      }
      if (!image_arg_buf) image_arg_buf = make_buffer(dev, nullptr, 0);
      return true;
    };

    // LM3 domain residency decision. A partial candidate is usable only when
    // the derived storage shape (extent, AOV mask, adaptive gate) is identical;
    // the design rule keeps an extent change as a full rebuild.
    const bool can_reuse_domains =
        !plan_reused && opt.allow_partial_plan && previous &&
        previous->width == W && previous->height == H &&
        previous->scale == film_scale &&
        previous->aov_mask == aov_mask &&
        previous->adaptive == adaptive &&
        previous->want_geometry == want_geometry &&
        previous->want_surface == want_surface &&
        previous->pixel_count == pixel_count;
    const bool geometry_match =
        can_reuse_domains && previous->geometry_key == opt.geometry_key &&
        previous->placement_key == opt.placement_key &&
        previous->sphere_count == int(spheres.size()) &&
        previous->plane_count == int(planes.size()) &&
        previous->sdf_count == int(sdfs.size()) &&
        previous->tri_count == int(tri_geom.size()) &&
        previous->node_count == int(nodes.size()) &&
        previous->mesh_count == int(meshes.size());
    const bool shading_match =
        can_reuse_domains && previous->shading_key == opt.shading_key &&
        previous->material_count == int(materials.size()) &&
        previous->texture_count == int(textures.size()) &&
        previous->layer_op_count == int(layer_ops.size()) &&
        previous->image_count == int(images.size());
    // The flattened light table also carries emissive triangles, so compare the
    // stream, not just the document's sun hash.
    const bool light_match =
        can_reuse_domains && previous->light_key == opt.light_key &&
        previous->light_stream_key == light_stream_key &&
        previous->light_count == int(gpu_lights.size()) &&
        previous->tri_count == int(tri_geom.size());
    const bool partial_shading =
        can_reuse_domains && geometry_match && light_match && !shading_match;
    const bool partial_lights =
        can_reuse_domains && geometry_match && shading_match && !light_match;
    const bool partial_none =
        can_reuse_domains && geometry_match && shading_match && light_match;
    partial_plan_used = partial_shading || partial_lights || partial_none;
    const bool reuse_geometry =
        plan_reused || (partial_plan_used && geometry_match);
    const bool reuse_shading =
        plan_reused || (partial_plan_used && shading_match);
    const bool reuse_lights =
        plan_reused || (partial_plan_used && light_match);
    GpuSceneState* source =
        plan_reused ? &built : (partial_plan_used ? previous.get() : nullptr);
    if (plan_reused) {
      plan_scope = "none";
    } else if (partial_shading) {
      plan_scope = "shading";
    } else if (partial_lights) {
      plan_scope = "lights";
    } else if (partial_plan_used) {
      plan_scope = "none";
    } else {
      plan_scope = "full";
    }

    if (!partial_plan_used && !plan_reused) {
    const auto t_geometry_alloc = std::chrono::steady_clock::now();
    sphere_buf = make_buffer(dev, spheres.data(), spheres.size() * sizeof(GSphere));
    plane_buf = make_buffer(dev, planes.data(), planes.size() * sizeof(GPlane));
    sdf_buf = make_buffer(dev, sdfs.data(), sdfs.size() * sizeof(GOslSdf));
    node_buf = make_buffer(dev, nodes.data(), nodes.size() * sizeof(GNode));
    mesh_buf = make_buffer(dev, meshes.data(), meshes.size() * sizeof(GMeshRef));
    geometry_rebuild_ms = ms_since(t_geometry_alloc);

    const auto t_shading_alloc = std::chrono::steady_clock::now();
    tri_shade_buf =
        make_buffer(dev, tri_shade.data(), tri_shade.size() * sizeof(GTriShade));
    material_buf =
        make_buffer(dev, materials.data(), materials.size() * sizeof(GMaterial));
    layer_op_buf = make_buffer(dev, layer_ops.data(),
                               layer_ops.size() * sizeof(GLayerOp));
    texture_buf =
        make_buffer(dev, textures.data(), textures.size() * sizeof(GTexture));
    image_buf =
        make_buffer(dev, images.data(), images.size() * sizeof(GImage));

    // OV4b image chain (shared with the LM3 shading rebuild below).
    if (!bind_images()) return false;
    shading_rebuild_ms = ms_since(t_shading_alloc);

    const auto t_light_alloc = std::chrono::steady_clock::now();
    light_buf =
        make_buffer(dev, gpu_lights.data(), gpu_lights.size() * sizeof(GLight));
    tri_light_buf =
        make_buffer(dev, tri_light.data(), tri_light.size() * sizeof(int));
    env_buf = make_buffer(dev, env_blob.data(), env_blob.size());
    light_rebuild_ms = ms_since(t_light_alloc);

    // OV1: one primitive acceleration structure over the same baked world-space
    // triangles. `TriGeom` is already three consecutive 16 B corners per
    // triangle, so it is the AS vertex stream directly: no index buffer, and
    // primitive_id is the shading record index.
    const auto t_as = std::chrono::steady_clock::now();
    if (want_hw) {
      geometry_hash ^= uint64_t(tri_geom.size());
      geometry_hash *= 0x100000001B3ull;
      {
        std::lock_guard<std::mutex> lock(p.accel_mutex);
        if (p.accel && p.accel_key == geometry_hash) {
          acceleration = p.accel;
          tri_geom_buf = p.accel_vertices;
          as_primitives = p.accel_primitives;
          as_reused = true;
        }
      }
    }
    if (!tri_geom_buf) {
      tri_geom_buf =
          make_buffer(dev, tri_geom.data(), tri_geom.size() * sizeof(GTriGeom));
    }
    if (want_hw && !acceleration) {
      MTLAccelerationStructureTriangleGeometryDescriptor* geometry =
          [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
      geometry.vertexBuffer = tri_geom_buf;
      geometry.vertexBufferOffset = 0;
      geometry.vertexStride = sizeof(F4);
      geometry.triangleCount = tri_geom.size();
      geometry.opaque = YES;

      MTLPrimitiveAccelerationStructureDescriptor* descriptor =
          [MTLPrimitiveAccelerationStructureDescriptor descriptor];
      descriptor.geometryDescriptors = @[ geometry ];

      const MTLAccelerationStructureSizes sizes =
          [dev accelerationStructureSizesWithDescriptor:descriptor];
      id<MTLBuffer> scratch = [dev newBufferWithLength:sizes.buildScratchBufferSize
                                              options:MTLResourceStorageModePrivate];
      acceleration = [dev newAccelerationStructureWithSize:sizes.accelerationStructureSize];
      if (!tri_geom_buf || !scratch || !acceleration) {
        if (err) *err = "metal: could not allocate the acceleration structure";
        return false;
      }

      @autoreleasepool {
        const auto t_build = std::chrono::steady_clock::now();
        id<MTLCommandBuffer> build_cb = [p.queue commandBuffer];
        id<MTLAccelerationStructureCommandEncoder> build_enc =
            [build_cb accelerationStructureCommandEncoder];
        if (!build_cb || !build_enc) {
          if (err) *err = "metal: could not create the AS build encoder";
          return false;
        }
        [build_enc buildAccelerationStructure:acceleration
                                   descriptor:descriptor
                                scratchBuffer:scratch
                          scratchBufferOffset:0];
        [build_enc endEncoding];
        [build_cb commit];
        [build_cb waitUntilCompleted];
        as_build_ms = ms_since(t_build);
        if (build_cb.status == MTLCommandBufferStatusError ||
            build_cb.error != nil) {
          if (err)
            *err = "metal: acceleration structure build failed: " +
                   ns_error(build_cb.error);
          return false;
        }
      }
      as_primitives = static_cast<long long>(tri_geom.size());
      {
        std::lock_guard<std::mutex> lock(p.accel_mutex);
        p.accel_key = geometry_hash;
        p.accel = acceleration;
        p.accel_vertices = tri_geom_buf;
        p.accel_primitives = as_primitives;
      }
    }
    geometry_rebuild_ms += ms_since(t_as);

    // AG2 working-set budget (merge slice P2/M2). The default descriptor has a
    // zero reserve, so the budget equals the recommended working set and the
    // historical allocation path is unchanged. An explicit reserve is enforced
    // here, before the two largest buffers are created.
    const unsigned long long requested_film_bytes =
        static_cast<unsigned long long>(accum_bytes) +
        static_cast<unsigned long long>(film_bytes);
    if (p.working_set_budget > 0 &&
        requested_film_bytes > p.working_set_budget) {
      if (err)
        *err = "device memory budget exceeded: " +
               std::to_string(requested_film_bytes) + " bytes needed, " +
               std::to_string(p.working_set_budget) + " available (reserve " +
               std::to_string(p.device_config.memory_reserve_bytes /
                              (1024ull * 1024ull)) +
               " MiB)";
      return false;
    }

    accum =
        [dev newBufferWithLength:accum_bytes options:MTLResourceStorageModeShared];
    if (!accum) {
      if (err) *err = "could not allocate the film accumulation buffer";
      return false;
    }
    std::memset([accum contents], 0, accum_bytes);

    // Resolved film is a distinct output written by the native MSL
    // `resolve_film` entry; the host never divides the accumulation buffer
    // itself.
    film_buf =
        [dev newBufferWithLength:film_bytes options:MTLResourceStorageModeShared];
    if (!film_buf) {
      if (err) *err = "could not allocate the resolved film buffer";
      return false;
    }
    std::memset([film_buf contents], 0, film_bytes);

    // Adaptive state: x sum(L), y sum(L^2), z count, w converged. The buffer
    // is allocated only for an active gate; otherwise a dummy is bound and the
    // kernel's enable flag keeps it untouched (docs/design/08 §5).
    if (adaptive) {
      std::vector<F4> init(pixel_count);
      adaptive_state = make_buffer(dev, init.data(), init.size() * sizeof(F4));
    } else {
      adaptive_state = make_buffer(dev, nullptr, 0);
    }

    // AOV buffers are allocated only for requested passes. Bindings 10/11 are
    // always bound; the kernel gates every write on Frame.aov_mask, so the
    // dummy buffers are never dereferenced.
    std::vector<float> geometry_init, surface_init;
    if (want_geometry) {
      geometry_init.assign(pixel_count * 4, 0.0f);
      aov_geometry = make_buffer(dev, geometry_init.data(),
                                 geometry_init.size() * sizeof(float));
    } else {
      aov_geometry = make_buffer(dev, nullptr, 0);
    }
    if (want_surface) {
      surface_init.assign(pixel_count * 4, 0.0f);
      if (aov_mask & kAovBitMaterial) {
        for (size_t i = 0; i < pixel_count; ++i) surface_init[i * 4 + 3] = -1.0f;
      }
      aov_surface = make_buffer(dev, surface_init.data(),
                                surface_init.size() * sizeof(float));
    } else {
      aov_surface = make_buffer(dev, nullptr, 0);
    }
    if (!aov_geometry || !aov_surface) {
      if (err) *err = "could not allocate the AOV buffers";
      return false;
    }
    } else if (plan_reused) {
      // LV1b: bind the retained buffers. A camera restart resets derived state
      // (accumulation, adaptive counts, AOVs, caustic deposit counter) but does
      // not rebuild or re-upload any content buffer.
      sphere_buf = built.sphere_buf;
      plane_buf = built.plane_buf;
      sdf_buf = built.sdf_buf;
      tri_geom_buf = built.tri_geom_buf;
      node_buf = built.node_buf;
      tri_shade_buf = built.tri_shade_buf;
      mesh_buf = built.mesh_buf;
      material_buf = built.material_buf;
      layer_op_buf = built.layer_op_buf;
      light_buf = built.light_buf;
      tri_light_buf = built.tri_light_buf;
      env_buf = built.env_buf;
      texture_buf = built.texture_buf;
      image_buf = built.image_buf;
      image_arg_buf = built.image_arg_buf;
      acceleration = built.acceleration;
      accum = built.accum;
      film_buf = built.film_buf;
      adaptive_state = built.adaptive_state;
      aov_geometry = built.aov_geometry;
      aov_surface = built.aov_surface;
      bound_textures = built.bound_textures;
      as_primitives = built.as_primitives;
      as_reused = true;
      image_bytes = built.image_bytes;
      images_reused = true;

      // LM4: a continued film keeps the accumulated samples, adaptive counts,
      // and AOV sums. Resetting any of them would either lose the retained
      // work or make the first continuation frame divide a partial sum.
      if (!film_continued) {
        std::memset([accum contents], 0, accum_bytes);
        std::memset([film_buf contents], 0, film_bytes);
        if (adaptive) {
          std::memset([adaptive_state contents], 0, pixel_count * sizeof(F4));
        }
        if (want_geometry) {
          std::memset([aov_geometry contents], 0,
                      pixel_count * 4 * sizeof(float));
        }
        if (want_surface) {
          std::memset([aov_surface contents], 0,
                      pixel_count * 4 * sizeof(float));
          if (aov_mask & kAovBitMaterial) {
            float* surface = static_cast<float*>([aov_surface contents]);
            for (size_t i = 0; i < pixel_count; ++i) surface[i * 4 + 3] = -1.0f;
          }
        }
      }
    } else {
      // LM3: bind the domains whose keys, counts, and (for lights) flattened
      // stream matched; rebuild only the changed domain. Geometry reuse carries
      // the acceleration structure. Film/accum/AOV storage is retained but
      // reset: a partial plan change is still a transport generation
      // (`FilmScope::reset`).
      if (!reuse_geometry || !source) {
        if (err) *err = "metal: partial plan without a reusable geometry domain";
        return false;
      }
      sphere_buf = source->sphere_buf;
      plane_buf = source->plane_buf;
      sdf_buf = source->sdf_buf;
      tri_geom_buf = source->tri_geom_buf;
      node_buf = source->node_buf;
      mesh_buf = source->mesh_buf;
      acceleration = source->acceleration;
      as_primitives = source->as_primitives;
      as_reused = true;

      if (reuse_shading) {
        tri_shade_buf = source->tri_shade_buf;
        material_buf = source->material_buf;
        layer_op_buf = source->layer_op_buf;
        texture_buf = source->texture_buf;
        image_buf = source->image_buf;
        image_arg_buf = source->image_arg_buf;
        bound_textures = source->bound_textures;
        image_bytes = source->image_bytes;
        images_reused = true;
      } else {
        const auto t_shading_partial = std::chrono::steady_clock::now();
        tri_shade_buf =
            make_buffer(dev, tri_shade.data(), tri_shade.size() * sizeof(GTriShade));
        material_buf =
            make_buffer(dev, materials.data(), materials.size() * sizeof(GMaterial));
        layer_op_buf = make_buffer(dev, layer_ops.data(),
                                   layer_ops.size() * sizeof(GLayerOp));
        texture_buf =
            make_buffer(dev, textures.data(), textures.size() * sizeof(GTexture));
        image_buf =
            make_buffer(dev, images.data(), images.size() * sizeof(GImage));
        if (!bind_images()) return false;
        shading_rebuild_ms = ms_since(t_shading_partial);
      }

      if (reuse_lights) {
        light_buf = source->light_buf;
        tri_light_buf = source->tri_light_buf;
        env_buf = source->env_buf;
      } else {
        const auto t_light_partial = std::chrono::steady_clock::now();
        light_buf =
            make_buffer(dev, gpu_lights.data(), gpu_lights.size() * sizeof(GLight));
        tri_light_buf =
            make_buffer(dev, tri_light.data(), tri_light.size() * sizeof(int));
        env_buf = make_buffer(dev, env_blob.data(), env_blob.size());
        light_rebuild_ms = ms_since(t_light_partial);
      }

      accum = source->accum;
      film_buf = source->film_buf;
      adaptive_state = source->adaptive_state;
      aov_geometry = source->aov_geometry;
      aov_surface = source->aov_surface;
      std::memset([accum contents], 0, accum_bytes);
      std::memset([film_buf contents], 0, film_bytes);
      if (adaptive) {
        std::memset([adaptive_state contents], 0, pixel_count * sizeof(F4));
      }
      if (want_geometry) {
        std::memset([aov_geometry contents], 0,
                    pixel_count * 4 * sizeof(float));
      }
      if (want_surface) {
        std::memset([aov_surface contents], 0,
                    pixel_count * 4 * sizeof(float));
        if (aov_mask & kAovBitMaterial) {
          float* surface = static_cast<float*>([aov_surface contents]);
          for (size_t i = 0; i < pixel_count; ++i) surface[i * 4 + 3] = -1.0f;
        }
      }
    }

    // ── OV3.5 caustic photon map (docs/design/36) ─────────────────────────
    // Rebuilt per progressive batch (design §7.2). The map is camera
    // independent; each batch traces a fresh map from a batch-derived seed and
    // every camera sample in that batch gathers it. The CPU oracle renders one
    // batch, so its single map remains the parity reference.
    const bool caustics_requested = opt.caustics != 0;
    if (caustics_requested) {
      caustic_requested_count =
          std::max(1024, std::min(8388608, opt.caustic_photons));
      bool any_linking = !plan.blockers.empty();
      for (const PlanLight& l : plan.lights)
        if (!l.include.empty() || !l.exclude.empty()) any_linking = true;
      // The photon kernel has no OSL dispatch, and a per-hit transmission slot
      // would change which surfaces the map must pass. Refuse rather than trace
      // a map that disagrees with the path kernel.
      const bool any_osl = !plan.osl_programs.empty();
      const int caustic_bounces =
          std::max(1, std::min(32, opt.caustic_max_bounces));
      const double radius_scale =
          std::max(1e-5, std::min(0.1, opt.caustic_radius_scale));
      double sun_weight = 0.0;
      if (plan.sun_present && plan.sun_active) {
        const Vec3 sun_radiance = plan.sun_color * plan.sun_intensity;
        sun_weight = light_luminance(sun_radiance);
      }
      double table_weight = 0.0;
      for (const LightTableEntry& e : light_table)
        table_weight += light_table_weight(e);
      if (opt.direct_mode != 2) {
        caustic_state = "disabled: direct_mode != 2";
      } else if (any_linking) {
        caustic_state = "disabled: light linking or blocker";
      } else if (!plan.sdfs.empty()) {
        // The photon kernel has no SDF binding in M0; refuse the combination
        // rather than tracing a map that cannot see the procedural shape.
        caustic_state = "disabled: procedural OslSdf";
      } else if (any_osl) {
        caustic_state = "disabled: OSL surface program";
      } else if (!(sun_weight + table_weight > 0.0) && !indirect_emits) {
        caustic_state = "disabled: no emitter";
      } else {
        caustics_run = true;
        caustic_state = "on";
        // Same deterministic split as the CPU oracle: 25% of the budget is
        // environment photons when the indirect environment emits, and the
        // whole budget when it is the only emitter. The camera/reflection
        // slots never feed the map (design/62 §5.5).
        if (indirect_emits) {
          caustic_environment_count =
              (sun_weight + table_weight > 0.0)
                  ? static_cast<long long>(
                        double(caustic_requested_count) * 0.25)
                  : caustic_requested_count;
        }
        Vec3 center{0, 0, 0};
        const double raw_diag = caustic_scene_diagonal(plan, &center);
        const double diag = std::max(1.0, raw_diag);
        const double radius = std::max(1e-6, raw_diag * radius_scale);
        caustic_bucket_count = 1024;
        const long long want = caustic_requested_count * 2;
        while (caustic_bucket_count < want && caustic_bucket_count < (1 << 22))
          caustic_bucket_count <<= 1;
        caustic_params.v0 = F4{float(radius), float(caustic_bucket_count),
                               float(caustic_requested_count),
                               float(caustic_bounces)};
        caustic_params.v1 = F4{float(center.x), float(center.y),
                               float(center.z), float(diag)};
        // LT2: the vote ring is allocated with the map; a zero strength makes
        // both the producer and the consumer no-ops, so default-off behavior
        // is unchanged. Strength and cap are sanitized here so the kernel never
        // sees a value outside [0, 1].
        const double vote_strength =
            std::max(0.0, std::min(1.0, opt.caustic_vote_strength));
        const double vote_cap =
            std::max(0.0, std::min(1.0, opt.caustic_vote_cap));
        const long long vote_capacity = shader::kPhotonVoteCapacity;
        caustic_params.v2 = F4{float(vote_strength), float(vote_cap),
                               float(vote_capacity), 0.0f};

        // LV1b: the map buffers are content-sized, so a camera restart can
        // bind the retained ones. The map itself is still rebuilt per batch;
        // only the allocation and the deposit counter are reset here.
        const bool caustic_buffers_reused =
            plan_reused && built.caustics_run &&
            built.caustic_requested_count == caustic_requested_count &&
            built.caustic_bucket_count == caustic_bucket_count &&
            built.caustic_photon_buf && built.caustic_head_buf &&
            built.caustic_next_buf && built.caustic_counter_buf &&
            built.caustic_vote_buf && built.caustic_vote_count_buf;
        if (caustic_buffers_reused) {
          caustic_photon_buf = built.caustic_photon_buf;
          caustic_head_buf = built.caustic_head_buf;
          caustic_next_buf = built.caustic_next_buf;
          caustic_counter_buf = built.caustic_counter_buf;
          caustic_vote_buf = built.caustic_vote_buf;
          caustic_vote_count_buf = built.caustic_vote_count_buf;
          std::memset([caustic_counter_buf contents], 0, sizeof(int));
          std::memset([caustic_vote_count_buf contents], 0,
                      2 * sizeof(uint32_t));
        } else {
          caustic_photon_buf = [dev
              newBufferWithLength:NSUInteger(caustic_requested_count) *
                                   sizeof(GPhoton)
                             options:MTLResourceStorageModePrivate];
          caustic_head_buf = [dev
              newBufferWithLength:NSUInteger(caustic_bucket_count) * sizeof(int)
                             options:MTLResourceStorageModeShared];
          caustic_next_buf = [dev
              newBufferWithLength:NSUInteger(caustic_requested_count) * sizeof(int)
                             options:MTLResourceStorageModePrivate];
          caustic_counter_buf =
              [dev newBufferWithLength:sizeof(int)
                                options:MTLResourceStorageModeShared];
          caustic_vote_buf = [dev
              newBufferWithLength:NSUInteger(vote_capacity) *
                                   sizeof(GPhotonVote)
                             options:MTLResourceStorageModePrivate];
          // Two words: [0] per-batch slot cursor, [1] render-lifetime total.
          caustic_vote_count_buf =
              [dev newBufferWithLength:2 * sizeof(uint32_t)
                                options:MTLResourceStorageModeShared];
          if (!caustic_photon_buf || !caustic_head_buf || !caustic_next_buf ||
              !caustic_counter_buf || !caustic_vote_buf ||
              !caustic_vote_count_buf) {
            if (err) *err = "metal: could not allocate the caustic photon map";
            return false;
          }
          std::memset([caustic_counter_buf contents], 0, sizeof(int));
          std::memset([caustic_vote_count_buf contents], 0,
                      2 * sizeof(uint32_t));
        }

        caustic_key = shader::default_key(shader::Entry::CausticTrace);
        if (!images.empty()) caustic_key.features |= shader::kFeatureImages;
        if (!meshes.empty()) caustic_key.features |= shader::kFeatureMeshBvh;
        caustic_pso = pso_for(caustic_key, &dispatch_err);
        if (!caustic_pso) {
          if (err) *err = dispatch_err;
          return false;
        }
        caustic_tg_x = int(pso_threadgroup(caustic_key, caustic_pso).x);
      }
    }
    if (!caustics_run) {
      // Always bind valid slots. `v0.x == 0` makes the gather a no-op.
      caustic_photon_buf = make_buffer(dev, nullptr, 0);
      caustic_head_buf = make_buffer(dev, nullptr, 0);
      caustic_next_buf = make_buffer(dev, nullptr, 0);
      caustic_counter_buf = make_buffer(dev, nullptr, 0);
      caustic_vote_buf = make_buffer(dev, nullptr, 0);
      caustic_vote_count_buf = make_buffer(dev, nullptr, 0);
      caustic_params = GCausticParams{};
    }

    // TV2 volume buffers. The sample stream is content state and is reused
    // unchanged when the retained plan already holds the same blob; the AOV
    // sums are per-generation state and are reset unless the film continues.
    if (volume.active) {
      if (built.volume_active && built.volume_blob == volume.values &&
          built.volume_values) {
        volume_values = built.volume_values;
      } else {
        volume_values = make_buffer(dev, volume.values.data(),
                                    volume.values.size() * sizeof(float));
      }
      if (built.volume_aov && built.pixel_count == pixel_count) {
        volume_aov = built.volume_aov;
        if (!film_continued) {
          std::memset([volume_aov contents], 0, pixel_count * sizeof(F4));
        }
      } else {
        std::vector<F4> volume_aov_init(pixel_count);
        volume_aov = make_buffer(dev, volume_aov_init.data(),
                                 volume_aov_init.size() * sizeof(F4));
      }
    } else {
      volume_values = make_buffer(dev, nullptr, 0);
      volume_aov = make_buffer(dev, nullptr, 0);
    }
    if (!volume_values || !volume_aov) {
      if (err) *err = "metal: could not allocate the volume buffers";
      return false;
    }

    // LV1b: publish the camera-independent content state. Everything above is
    // either derived from the scene content or sized by the caller's key, so a
    // later camera restart can bind it instead of translating again.
    built.key = opt.plan_key;
    built.geometry_key = opt.geometry_key;
    built.placement_key = opt.placement_key;
    built.shading_key = opt.shading_key;
    built.light_key = opt.light_key;
    built.light_stream_key = light_stream_key;
    built.width = W;
    built.height = H;
    built.scale = film_scale;
    built.aov_mask = aov_mask;
    built.adaptive = adaptive;
    built.want_hw = want_hw;
    built.want_geometry = want_geometry;
    built.want_surface = want_surface;
    built.pixel_count = pixel_count;
    built.sphere_count = int(spheres.size());
    built.plane_count = int(planes.size());
    built.sdf_count = int(sdfs.size());
    built.tri_count = int(tri_geom.size());
    built.node_count = int(nodes.size());
    built.mesh_count = int(meshes.size());
    built.material_count = int(materials.size());
    built.texture_count = int(textures.size());
    built.layer_op_count = int(layer_ops.size());
    built.image_count = int(images.size());
    built.light_count = int(gpu_lights.size());
    built.as_primitives = as_primitives;
    built.image_bytes = image_bytes;
    built.sphere_buf = sphere_buf;
    built.plane_buf = plane_buf;
    built.sdf_buf = sdf_buf;
    built.tri_geom_buf = tri_geom_buf;
    built.node_buf = node_buf;
    built.tri_shade_buf = tri_shade_buf;
    built.mesh_buf = mesh_buf;
    built.material_buf = material_buf;
    built.layer_op_buf = layer_op_buf;
    built.light_buf = light_buf;
    built.tri_light_buf = tri_light_buf;
    built.env_buf = env_buf;
    built.texture_buf = texture_buf;
    built.image_buf = image_buf;
    built.image_arg_buf = image_arg_buf;
    built.accum = accum;
    built.film_buf = film_buf;
    built.adaptive_state = adaptive_state;
    built.aov_geometry = aov_geometry;
    built.aov_surface = aov_surface;
    built.volume_active = volume.active;
    built.volume_blob = volume.values;
    built.volume_values = volume_values;
    built.volume_aov = volume_aov;
    built.acceleration = acceleration;
    built.bound_textures = bound_textures;
    built.caustics_run = caustics_run;
    built.caustic_requested_count = caustic_requested_count;
    built.caustic_bucket_count = caustic_bucket_count;
    built.caustic_photon_buf = caustic_photon_buf;
    built.caustic_head_buf = caustic_head_buf;
    built.caustic_next_buf = caustic_next_buf;
    built.caustic_counter_buf = caustic_counter_buf;
    built.caustic_vote_buf = caustic_vote_buf;
    built.caustic_vote_count_buf = caustic_vote_count_buf;

    const shader::ShaderKey transport_mode = transport_key(
        opt, adaptive, images.size(), meshes.size());
    shader::ShaderKey film_mode = shader::default_key(shader::Entry::Film);
    if (adaptive) film_mode.features |= shader::kFeatureAdaptive;

    const auto t_first = std::chrono::steady_clock::now();
    id<MTLComputePipelineState> transport_pso = nil;
    id<MTLVisibleFunctionTable> osl_table = nil;
    id<MTLVisibleFunctionTable> osl_closure_table = nil;
    if (!plan.osl_programs.empty()) {
      if (!build_osl_dispatch(transport_mode, plan, &transport_pso, &osl_table,
                              &osl_closure_table, &dispatch_err)) {
        if (err) *err = dispatch_err;
        return false;
      }
    } else {
      transport_pso = pso_for(transport_mode, &dispatch_err);
      MTLVisibleFunctionTableDescriptor* empty_table =
          [MTLVisibleFunctionTableDescriptor new];
      empty_table.functionCount = 1;
      osl_table = transport_pso
                      ? [transport_pso
                            newVisibleFunctionTableWithDescriptor:empty_table]
                      : nil;
      osl_closure_table =
          transport_pso
              ? [transport_pso
                    newVisibleFunctionTableWithDescriptor:empty_table]
              : nil;
    }
    id<MTLComputePipelineState> film_pso =
        pso_for(film_mode, &dispatch_err);
    if (!transport_pso || !film_pso || !osl_table || !osl_closure_table) {
      if (err) *err = dispatch_err.empty()
                          ? "metal: could not create the transport dispatch table"
                          : dispatch_err;
      return false;
    }
    // OV4: each PSO dispatches with its own threadgroup shape. The bench
    // override still applies to transport so OV2 sweeps remain comparable.
    ThreadgroupShape transport_tg = pso_threadgroup(transport_mode, transport_pso);
    ThreadgroupShape film_tg = pso_threadgroup(film_mode, film_pso);
    if (override_tgx) transport_tg.x = override_tgx;
    if (override_tgy) transport_tg.y = override_tgy;
    if (uint64_t(transport_tg.x) * transport_tg.y >
        [transport_pso maxTotalThreadsPerThreadgroup]) {
      if (err)
        *err = "metal: threadgroup " + std::to_string(transport_tg.x) + "x" +
               std::to_string(transport_tg.y) +
               " exceeds the transport pipeline limit";
      return false;
    }
    if (uint64_t(film_tg.x) * film_tg.y >
        [film_pso maxTotalThreadsPerThreadgroup]) {
      if (err)
        *err = "metal: threadgroup " + std::to_string(film_tg.x) + "x" +
               std::to_string(film_tg.y) +
               " exceeds the film pipeline limit";
      return false;
    }
    if (!p.first_dispatch_seen.exchange(true, std::memory_order_relaxed)) {
      p.first_dispatch_ms = ms_since(t_first);
      if (shader_stats_enabled()) {
        log_line("shader.load: first dispatch key=0x%016llx features=0x%04x "
                 "tg=%ux%u film_tg=%ux%u %.1f ms (prewarm joined)",
                     (unsigned long long)transport_mode.hash(),
                     unsigned(transport_mode.features), transport_tg.x,
                     transport_tg.y, film_tg.x, film_tg.y, p.first_dispatch_ms);
      }
    }

    // Un-waited command buffers. A publish boundary waits on one buffer that
    // also contains the resolving batch; the in-order queue then guarantees
    // every earlier batch finished. The cap forces a boundary before driver
    // memory or error latency grows without bound (docs/design/23 §3.2).
    constexpr int kMaxInFlight = 8;
    std::vector<id<MTLCommandBuffer>> in_flight;

    auto check_buffer = [&](id<MTLCommandBuffer> cb) -> bool {
      if (cb.status == MTLCommandBufferStatusError || cb.error != nil) {
        dispatch_err = ns_error(cb.error);
        return false;
      }
      return true;
    };

    // Per-batch caustic map build (docs/design/36 §7.2). A separate command
    // buffer is committed before the transport batch; the in-order queue makes
    // the map finish before its gather reads it, without a host wait. The map
    // buffers are shared across batches and the queue orders write-after-read.
    std::vector<id<MTLCommandBuffer>> caustic_map_in_flight;
    double caustic_map_gpu_ms = 0.0;

    auto encode_caustic_map = [&]() -> bool {
      if (!caustics_run) return true;
      id<MTLCommandBuffer> map_cb = [p.queue commandBuffer];
      if (!map_cb) {
        dispatch_err = "could not create the caustic map command buffer";
        return false;
      }
      id<MTLBlitCommandEncoder> blit = [map_cb blitCommandEncoder];
      if (!blit) {
        dispatch_err = "could not create the caustic map blit encoder";
        return false;
      }
      [blit fillBuffer:built.caustic_head_buf
                 range:NSMakeRange(0, NSUInteger(caustic_bucket_count) *
                                         sizeof(int))
                 value:0xFF];
      [blit fillBuffer:built.caustic_counter_buf
                 range:NSMakeRange(0, sizeof(int))
                 value:0];
      [blit endEncoding];
      id<MTLComputeCommandEncoder> menc = [map_cb computeCommandEncoder];
      if (!menc) {
        dispatch_err = "could not create the caustic map compute encoder";
        return false;
      }
      [menc setComputePipelineState:caustic_pso];
      [menc setBytes:&caustic_params
               length:sizeof(GCausticParams)
              atIndex:NSUInteger(shader::CausticTraceBinding::Params)];
      [menc setBytes:&f
               length:sizeof(GFrame)
              atIndex:NSUInteger(shader::CausticTraceBinding::Frame)];
      [menc setBuffer:sphere_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Spheres)];
      [menc setBuffer:plane_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Planes)];
      [menc setBuffer:tri_geom_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::TriGeom)];
      [menc setBuffer:node_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Nodes)];
      [menc setBuffer:tri_shade_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::TriShade)];
      [menc setBuffer:mesh_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Meshes)];
      [menc setBuffer:material_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Materials)];
      [menc setBuffer:layer_op_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::LayerOps)];
      [menc setBuffer:texture_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Textures)];
      [menc setBuffer:image_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Images)];
      [menc setBuffer:image_arg_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::ImageTextures)];
      for (size_t ti = 0; ti < bound_textures.size(); ++ti) {
        [menc useResource:bound_textures[ti] usage:MTLResourceUsageRead];
      }
      [menc setBuffer:light_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Lights)];
      [menc setBuffer:env_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::EnvRecords)];
      [menc setBuffer:built.caustic_photon_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Photons)];
      [menc setBuffer:built.caustic_head_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Heads)];
      [menc setBuffer:built.caustic_next_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Next)];
      [menc setBuffer:built.caustic_counter_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::Deposited)];
      [menc setBuffer:built.caustic_vote_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::PhotonVotes)];
      [menc setBuffer:built.caustic_vote_count_buf
               offset:0
              atIndex:NSUInteger(shader::CausticTraceBinding::PhotonVoteCount)];
      [menc dispatchThreads:MTLSizeMake(NSUInteger(caustic_requested_count), 1,
                                        1)
          threadsPerThreadgroup:MTLSizeMake(NSUInteger(caustic_tg_x), 1, 1)];
      [menc endEncoding];
      [map_cb commit];
      caustic_map_in_flight.push_back(map_cb);
      return true;
    };

    // A retained light buffer may have been left with voted weights by a
    // previous ai generation. Restore the host power CDF before this render so
    // uniform sampling is bit-identical even after a plan-reusing ai run.
    if (light_buf && !vote_table.empty()) {
      GLight* lights_host = static_cast<GLight*>([light_buf contents]);
      if (lights_host)
        for (size_t i = 0; i < vote_table.size(); ++i)
          lights_host[i].sample.x = vote_table[i].cdf;
    }

    // S1b: fold the votes collected by the batch that just completed. The ring
    // is host-visible because every ai batch resolves and waits. `apply`
    // rebuilds the CDF in place: the first apply is the shared warm-up
    // boundary, and with `light.ai_update` on each later batch applies too;
    // with it off the kernel gate (`f.sdf.y`) is cleared after the first
    // apply so the CDF freezes and later batches skip the ring traffic.
    // (No GPU update kernel or double buffer: the serialized batches are
    // the synchronization point, so the host fold cannot race a dispatch.
    // design/43 §4.2's `light_update_votes` kernel is future work only if
    // ai batches ever pipeline.)
    auto fold_light_votes = [&](bool apply) {
      if (!light_vote_obs_buf || !light_vote_cursor_buf) return;
      const uint32_t cursor =
          *static_cast<const uint32_t*>([light_vote_cursor_buf contents]);
      const uint32_t count =
          std::min<uint32_t>(cursor, kLightVoteRingCapacity);
      const GLightVoteObs* obs =
          static_cast<const GLightVoteObs*>([light_vote_obs_buf contents]);
      for (uint32_t i = 0; i < count; ++i)
        if (light_vote_observe(&gpu_votes, int(obs[i].light),
                               double(obs[i].qlum) / kLightVoteQuantScale))
          ++light_vote_observations;
      if (cursor > kLightVoteRingCapacity)
        light_vote_dropped +=
            static_cast<long long>(cursor - kLightVoteRingCapacity);
      std::memset([light_vote_cursor_buf contents], 0, sizeof(uint32_t));
      if (!apply) return;
      if (!light_votes_update(&gpu_votes, plan.light_ai_update_strength))
        return;  // no votes or every vote dark: keep the power CDF
      ++light_vote_updates;
      GLight* lights_host = static_cast<GLight*>([light_buf contents]);
      if (!lights_host) return;
      for (size_t i = 0; i < vote_table.size(); ++i)
        lights_host[i].sample.x = gpu_votes.cdf[i];
    };

    // Encode one transport batch. `resolve` adds the film resolve to the same
    // command buffer and commits a publish boundary: commit, wait, and check
    // every queued buffer. Without `resolve` the batch is committed and left
    // in flight; nothing on the host touches the film or adaptive state.
    auto encode_batch = [&](int pass_index, int spp_per_pass, int resolved_samples,
                            bool resolve, id<MTLBuffer> film_target) -> bool {
      f.pass_index = pass_index;
      f.spp_per_pass = spp_per_pass;

      if (!encode_caustic_map()) return false;

      id<MTLCommandBuffer> cb = [p.queue commandBuffer];
      if (!cb) {
        dispatch_err = "could not create a command buffer/encoder";
        return false;
      }
      // LT2: the map build above consumed the previous batch's votes. Now that
      // it is behind us in queue order, reset the cursor so this batch's
      // votes (tagged pass_index + 1) are the only ones the next map sees.
      if (caustics_run) {
        id<MTLBlitCommandEncoder> vote_blit = [cb blitCommandEncoder];
        if (!vote_blit) {
          dispatch_err = "could not create the vote ring blit encoder";
          return false;
        }
        [vote_blit fillBuffer:built.caustic_vote_count_buf
                        range:NSMakeRange(0, sizeof(uint32_t))
                        value:0];
        [vote_blit endEncoding];
      }
      id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
      if (!enc) {
        dispatch_err = "could not create a command buffer/encoder";
        return false;
      }

      // Transport (hand-written MSL): one thread per pixel, accumulating.
      [enc setComputePipelineState:transport_pso];
      [enc setBytes:&f length:sizeof(GFrame)
            atIndex:NSUInteger(shader::TransportBinding::Frame)];
      [enc setBuffer:sphere_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::Spheres)];
      [enc setBuffer:plane_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::Planes)];
      [enc setBuffer:sdf_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::Sdf)];
      [enc setBuffer:tri_geom_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::TriGeom)];
      [enc setBuffer:node_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::Nodes)];
      [enc setBuffer:tri_shade_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::TriShade)];
      [enc setBuffer:mesh_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::Meshes)];
      [enc setBuffer:accum offset:0 atIndex:NSUInteger(shader::TransportBinding::Accum)];
      [enc setBuffer:material_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::Materials)];
      // O4: layer program + OSL params + OSL function table share one
      // argument buffer (Metal's direct-binding cap is 31). The encoder writes
      // resource ids; the command encoder must make the referenced resources
      // resident for the duration of the dispatch.
      {
        id<MTLArgumentEncoder> arg_encoder = osl_argument_encoder(p.device);
        id<MTLBuffer> osl_args = nil;
        if (built.osl_closure_status)
          std::memset([built.osl_closure_status contents], 0,
                      sizeof(uint32_t));
        if (built.osl_print_ring)
          std::memset([built.osl_print_ring contents], 0, 16);
        if (!arg_encoder ||
            !(osl_args = encode_osl_resources(
                  p.device, arg_encoder, layer_op_buf, built.osl_param_buf,
                  osl_table, built.osl_texture_tables, osl_closure_table,
                  built.osl_closure_packets, built.osl_closure_status,
                  built.osl_print_ring, light_vote_obs_buf,
                  light_vote_cursor_buf))) {
          dispatch_err = "metal: could not encode the OSL resource argument buffer";
          return false;
        }
        [enc setBuffer:osl_args
                offset:0
               atIndex:NSUInteger(shader::TransportBinding::OslResources)];
        [enc useResource:layer_op_buf usage:MTLResourceUsageRead];
        [enc useResource:built.osl_param_buf usage:MTLResourceUsageRead];
        [enc useResource:osl_table usage:MTLResourceUsageRead];
        [enc useResource:osl_closure_table usage:MTLResourceUsageRead];
        [enc useResource:built.osl_closure_packets
                   usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        [enc useResource:built.osl_closure_status
                   usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        [enc useResource:built.osl_print_ring
                   usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        [enc useResource:light_vote_obs_buf
                   usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        [enc useResource:light_vote_cursor_buf
                   usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        for (id<MTLBuffer> table : built.osl_texture_tables) {
          if (table) [enc useResource:table usage:MTLResourceUsageRead];
        }
        for (id<MTLTexture> texture : built.osl_textures) {
          if (texture) [enc useResource:texture usage:MTLResourceUsageRead];
        }
      }
      [enc setBuffer:light_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::Lights)];
      [enc setBuffer:tri_light_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::TriLight)];
      [enc setBuffer:env_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::EnvRecords)];
      [enc setBytes:&caustic_params
             length:sizeof(GCausticParams)
            atIndex:NSUInteger(shader::TransportBinding::CausticParams)];
      [enc setBuffer:built.caustic_photon_buf
              offset:0
             atIndex:NSUInteger(shader::TransportBinding::CausticPhotons)];
      [enc setBuffer:built.caustic_head_buf
              offset:0
             atIndex:NSUInteger(shader::TransportBinding::CausticHeads)];
      [enc setBuffer:built.caustic_next_buf
              offset:0
             atIndex:NSUInteger(shader::TransportBinding::CausticNext)];
      [enc setBuffer:built.caustic_vote_buf
              offset:0
             atIndex:NSUInteger(shader::TransportBinding::PhotonVotes)];
      [enc setBuffer:built.caustic_vote_count_buf
              offset:0
             atIndex:NSUInteger(shader::TransportBinding::PhotonVoteCount)];
      [enc setBuffer:texture_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::Textures)];
      [enc setBuffer:aov_geometry offset:0 atIndex:NSUInteger(shader::TransportBinding::AovGeometry)];
      [enc setBuffer:aov_surface offset:0 atIndex:NSUInteger(shader::TransportBinding::AovSurface)];
      // TV2 reuses the CPU-only NRC slots for volume storage (see the contract
      // note in shader_contract.h). Both are always bound, dummy when absent.
      [enc setBuffer:volume_values offset:0 atIndex:NSUInteger(shader::TransportBinding::NrcWeights)];
      [enc setBuffer:volume_aov offset:0 atIndex:NSUInteger(shader::TransportBinding::NrcSamples)];
      [enc setBuffer:adaptive_state offset:0 atIndex:NSUInteger(shader::TransportBinding::Adaptive)];
      [enc setBuffer:image_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::Images)];
      [enc setBuffer:image_arg_buf offset:0 atIndex:NSUInteger(shader::TransportBinding::ImageTextures)];
      for (size_t ti = 0; ti < bound_textures.size(); ++ti) {
        [enc useResource:bound_textures[ti] usage:MTLResourceUsageRead];
      }
      if (acceleration) {
        [enc setAccelerationStructure:acceleration
                      atBufferIndex:NSUInteger(shader::TransportBinding::Acceleration)];
      } else {
        // Software traversal never reads this argument; bind a valid buffer so
        // the encoder does not report an unbound slot.
        [enc setBuffer:tri_geom_buf
                offset:0
               atIndex:NSUInteger(shader::TransportBinding::Acceleration)];
      }
      [enc dispatchThreads:MTLSizeMake(NSUInteger(IW), NSUInteger(IH), 1)
          threadsPerThreadgroup:MTLSizeMake(NSUInteger(transport_tg.x),
                                            NSUInteger(transport_tg.y), 1)];

      if (resolve) {
        // Film resolve (native MSL): samples / count -> linear film. The
        // barrier makes the transport writes visible to the resolve dispatch
        // in this command buffer. Sample_count is the total represented by
        // `accum` after this pass. The dispatch is the output extent; the
        // kernel box-averages the internal scale×scale block.
        GFilmFrame ff{};
        ff.width = uint32_t(W);
        ff.height = uint32_t(H);
        ff.sample_count = uint32_t(std::max(1, resolved_samples));
        ff.adaptive = adaptive ? 1u : 0u;
        ff.film_stride = 3;
        ff.scale = uint32_t(film_scale);
        [enc memoryBarrierWithScope:MTLBarrierScopeBuffers];
        [enc setComputePipelineState:film_pso];
        [enc setBytes:&ff length:sizeof(GFilmFrame)
              atIndex:NSUInteger(shader::FilmBinding::Frame)];
        [enc setBuffer:adaptive_state offset:0 atIndex:NSUInteger(shader::FilmBinding::Counts)];
        [enc setBuffer:film_target offset:0
                atIndex:NSUInteger(shader::FilmBinding::Film)];
        [enc setBuffer:accum offset:0 atIndex:NSUInteger(shader::FilmBinding::Samples)];
        [enc dispatchThreads:MTLSizeMake(NSUInteger(W), NSUInteger(H), 1)
            threadsPerThreadgroup:MTLSizeMake(NSUInteger(film_tg.x),
                                              NSUInteger(film_tg.y), 1)];
      }

      [enc endEncoding];
      [cb commit];
      if (!resolve) {
        in_flight.push_back(cb);
        return true;
      }

      const auto t_wait = std::chrono::steady_clock::now();
      [cb waitUntilCompleted];
      wait_seconds += ms_since(t_wait) / 1000.0;
      if (!check_buffer(cb)) return false;
      if (built.osl_closure_status) {
        const uint32_t status =
            *static_cast<const uint32_t*>([built.osl_closure_status contents]);
        if (status != 0) {
          const uint32_t code = status & 0xffu;
          const size_t index = size_t((status >> 8) - 1u);
          std::string program = "?";
          if (index < plan.osl_programs.size()) {
            const PlanOslProgram& p = *plan.osl_programs[index];
            program = p.source_path.empty() ? p.shader_name : p.source_path;
          }
          dispatch_err =
              "Stage B closure program '" + program + "' " +
              (code == 1u
                   ? "dropped lobes (packet overflow)"
                   : (code == 3u
                          ? "mixed sampled lobes (two sheen roughnesses, "
                            "thin-wall+transmissive microfacet, or sheen-only "
                            "with a thin-wall/delta/transmission lobe), which "
                            "need per-lobe sampling"
                          : (code == 4u
                                 ? "reserved closure reason (anisotropic "
                                   "microfacet is supported since B2b13)"
                                 : (code == 5u
                                        ? "emitted a zero-alpha microfacet "
                                          "without the delta flag; use "
                                          "reflection() for a mirror"
                                        : (code == 6u
                                               ? "reserved closure reason "
                                                 "(transmissive microfacet is "
                                                 "supported since B2b14)"
                                               : (code == 7u
                                                      ? "emitted a lobe with an "
                                                        "invalid ior"
                                                      : (code == 9u
                                                             ? "emitted delta "
                                                               "reflection/"
                                                               "refraction lobes "
                                                               "with inconsistent "
                                                               "iors"
                                                             : "emitted an "
                                                               "unsupported "
                                                               "lobe or "
                                                               "flag")))))));
          if (err) *err = dispatch_err;
          return false;
        }
      }
      // Every earlier buffer on the same in-order queue has completed. A
      // failure there also fails the generation; no partial frame is published.
      for (id<MTLCommandBuffer> earlier : in_flight) {
        if (!check_buffer(earlier)) return false;
      }
      in_flight.clear();
      // The per-batch map buffers are ordered before this transport buffer, so
      // they are complete here and their GPU timestamps are valid. Report the
      // last batch's map build, matching the stats contract.
      for (id<MTLCommandBuffer> map_cb : caustic_map_in_flight) {
        if (!check_buffer(map_cb)) return false;
        const double start = map_cb.GPUStartTime;
        const double end = map_cb.GPUEndTime;
        if (start > 0.0 && end >= start)
          caustic_map_gpu_ms = (end - start) * 1000.0;
      }
      caustic_map_in_flight.clear();
      if (ai_lights) {
        // Apply only at boundaries with samples still behind them, mirroring
        // the CPU segment rule: a rebuild after the final batch would serve
        // no samples (the short-render fold below covers spp <= warm-up).
        const bool apply_now =
            resolved_samples >= kLightVoteWarmupSpp &&
            resolved_samples < spp &&
            (!light_votes_applied || plan.light_ai_update);
        fold_light_votes(apply_now);
        if (apply_now) {
          light_votes_applied = true;
          if (!plan.light_ai_update) {
            // Frozen CDF: stop collecting so later batches skip the ring.
            f.sdf.y = 0;
          }
        }
      }
      return true;
    };

    const bool progressive = static_cast<bool>(progress);
    // Batch four samples per dispatch in the progressive path: fewer command
    // buffers and better GPU utilization. One thread still owns one pixel, so
    // no atomics are needed. OV2 lets the benchmark harness override the batch
    // size; the global sample index is `pass * per_pass + si`, so the stream is
    // unchanged.
    const int per_pass =
        ai_lights
            ? std::max(1, std::min(kLightVoteBatchSpp,
                                   spp_per_pass_override > 0
                                       ? spp_per_pass_override
                                       : pending_samples))
            : (spp_per_pass_override > 0
                   ? std::min(spp_per_pass_override, pending_samples)
                   : (progressive ? std::min(4, pending_samples)
                                  : pending_samples));
    const int passes = (pending_samples + per_pass - 1) / per_pass;
    std::vector<float> view;
    if (progressive) view.resize(output_pixel_count * 3);
    const int interval_ms = std::max(0, opt.publish_interval_ms);
    const int min_display_samples = std::max(0, opt.min_display_samples);
    auto last_publish = std::chrono::steady_clock::now();
    bool published_any = false;
    // OV6/R1: when a snapshot sink is installed, each publish resolves into a
    // fresh buffer so the shell can read it after the next transport batch has
    // started. Without a sink the historical single `film_buf` is reused.
    id<MTLBuffer> last_film_buf = film_buf;

    const float* adaptive_data =
        adaptive ? static_cast<const float*>([adaptive_state contents]) : nullptr;
    std::vector<int> counts;
    auto read_counts = [&]() {
      if (!adaptive) return;
      counts.resize(pixel_count);
      for (size_t i = 0; i < pixel_count; ++i)
        counts[i] = int(adaptive_data[i * 4 + 2]);
    };
    auto all_converged = [&]() {
      if (!adaptive) return false;
      for (size_t i = 0; i < pixel_count; ++i) {
        if (adaptive_data[i * 4 + 3] == 0.0f &&
            int(adaptive_data[i * 4 + 2]) < spp)
          return false;
      }
      return true;
    };
    // Resolve the AOV planes into the caller's buffers. `samples_count` is the
    // film's current per-pixel count (uniform when `per_pixel_counts` is null).
    // The end-of-render path and the per-publish guide path share this so the
    // CPU-visible guides cannot drift from the final AOV image.
    auto resolve_aovs_now = [&](int samples_count,
                                const int* per_pixel_counts) {
      if (!aov_out || !aov_mask) return;
      const auto t_aov = std::chrono::steady_clock::now();
      const float* geometry =
          want_geometry ? static_cast<const float*>([aov_geometry contents])
                        : nullptr;
      const float* surface =
          want_surface ? static_cast<const float*>([aov_surface contents])
                       : nullptr;
      const F4* volume_pixels =
          (volume.active && volume_aov)
              ? static_cast<const F4*>([volume_aov contents])
              : nullptr;
      // F3: the GPU AOV buffers are internal-sized. Resolve them there and
      // box-downsample into the caller's output-sized buffers; scale 1 keeps
      // the direct write path.
      AovBuffers internal_aov;
      AovBuffers* aov_dst = aov_out;
      if (film_scale > 1) {
        init_aov_buffers(&internal_aov, IW, IH, aov_mask);
        aov_dst = &internal_aov;
      }
      for (size_t i = 0; i < pixel_count; ++i) {
        if (aov_mask & kAovBitNormal) {
          aov_dst->normal[i * 3 + 0] = geometry[i * 4 + 0];
          aov_dst->normal[i * 3 + 1] = geometry[i * 4 + 1];
          aov_dst->normal[i * 3 + 2] = geometry[i * 4 + 2];
        }
        if (aov_mask & kAovBitDepth) aov_dst->depth[i] = geometry[i * 4 + 3];
        if (aov_mask & kAovBitAlbedo) {
          aov_dst->albedo[i * 3 + 0] = surface[i * 4 + 0];
          aov_dst->albedo[i * 3 + 1] = surface[i * 4 + 1];
          aov_dst->albedo[i * 3 + 2] = surface[i * 4 + 2];
        }
        if (aov_mask & kAovBitMaterial) aov_dst->material[i] = surface[i * 4 + 3];
        if (volume_pixels && (aov_mask & kAovBitVolumeDepth))
          aov_dst->volume_depth[i] = volume_pixels[i].x;
        if (volume_pixels && (aov_mask & kAovBitDensity))
          aov_dst->density[i] = volume_pixels[i].y;
        if (volume_pixels && (aov_mask & kAovBitTemperature))
          aov_dst->temperature[i] = volume_pixels[i].z;
        if (volume_pixels && (aov_mask & kAovBitFlame))
          aov_dst->flame[i] = volume_pixels[i].w;
        if (want_noise) {
          // Same statistic as the CPU reference: relative standard error of
          // the mean luminance from the adaptive state, 0 when the gate is
          // off or the pixel is black.
          double rel = 0.0;
          if (adaptive) {
            const double n = double(adaptive_data[i * 4 + 2]);
            if (n > 0.0) {
              const double mean = double(adaptive_data[i * 4 + 0]) / n;
              const double var = std::max(
                  0.0, double(adaptive_data[i * 4 + 1]) / n - mean * mean);
              if (mean > 0.0) rel = std::sqrt(var / n) / mean;
            }
          }
          aov_dst->noise[i] =
              std::isfinite(rel) ? float(std::max(0.0, rel)) : 0.0f;
        }
      }
      resolve_aovs(aov_dst, samples_count, per_pixel_counts);
      if ((aov_mask & (kAovBitMotion | kAovBitPosition)) && geometry) {
        // P4/PC7 motion and position guides: resolve the host-side planes from
        // the accumulated primary-ray depth (geometry.w). The un-jittered
        // pixel-centre ray is reconstructed in the resolve helpers, so no RNG
        // is consumed.
        AovCamera cam;
        cam.position = motion_view.cam_pos;
        cam.forward = fwd;
        cam.right = right;
        cam.up = up;
        cam.half_h = half_h;
        cam.film_aspect = film_aspect;
        cam.shift_x = motion_view.lens_shift_x * 2.0;
        cam.shift_y = motion_view.lens_shift_y * 2.0 + perspective_shift_y;
        cam.orthographic = motion_view.ortho;
        cam.ortho_half_w = ortho_half_w;
        cam.ortho_half_h = ortho_half_h;
        std::vector<float> resolved_depth(pixel_count, 0.0f);
        for (size_t i = 0; i < pixel_count; ++i) {
          const double n = per_pixel_counts ? double(per_pixel_counts[i])
                                            : double(samples_count);
          resolved_depth[i] =
              n > 0.0 ? float(double(geometry[i * 4 + 3]) / n) : 0.0f;
        }
        if (aov_mask & kAovBitMotion) {
          const Vec3 previous = opt.has_previous_camera
                                    ? opt.previous_camera
                                    : motion_view.cam_pos;
          resolve_motion_aov(IW, IH, resolved_depth, cam, previous,
                             &aov_dst->motion);
        }
        if (aov_mask & kAovBitPosition)
          resolve_position_aov(IW, IH, resolved_depth, cam,
                               &aov_dst->position);
      }
      if (aov_dst != aov_out) downsample_aovs(*aov_dst, aov_out);
      aov_resolve_seconds += ms_since(t_aov) / 1000.0;
    };

    for (int pass = 0; pass < passes; ++pass) {
      if (control && !control->checkpoint()) {
        if (err) *err = "render cancelled";
        return false;
      }
      // LM4 convergence stop: finish after the last published batch instead of
      // discarding the accumulated film as a cancellation.
      if (control && control->stop_requested()) break;

      const int done = std::min((pass + 1) * per_pass, pending_samples);
      const bool last = pass + 1 == passes;
      // A non-progressive render has one batch and no display cadence. In the
      // progressive path the first batch and the last batch always publish;
      // between them only the wall-clock interval or the in-flight cap does.
      // `publish_interval_ms == 0` therefore reduces to one wait per batch,
      // which is the historical sequence.
      bool resolve = !progressive;
      if (!progressive) {
        // Multi-batch non-progressive renders only resolve at the end, unless
        // the in-flight cap forces an intermediate boundary.
        resolve = last || int(in_flight.size()) >= kMaxInFlight;
      } else {
        const auto now = std::chrono::steady_clock::now();
        // R3 display floor: below `min_display_samples` an intermediate batch
        // does not resolve unless the in-flight cap forces a boundary. The
        // first and last batches always resolve, so the display is never blank
        // and the finished film always lands.
        const bool floor_met =
            min_display_samples <= 0 ||
            accumulated_samples + done >= min_display_samples;
        resolve = last || !published_any ||
                  int(in_flight.size()) >= kMaxInFlight ||
                  (floor_met &&
                   (interval_ms == 0 ||
                    now - last_publish >=
                        std::chrono::milliseconds(interval_ms)));
      }
      // S1b needs the vote ring visible on the host between batches, so an ai
      // render commits and waits after every pass. Uniform keeps the historical
      // publish cadence and bit-identical schedule.
      if (ai_lights) resolve = true;

      // OV6/R1: a publish that will be handed to the shell resolves into a
      // dedicated buffer. The buffer is retained by the snapshot owner until
      // the shell command buffer completes, so the next batch can resolve into
      // a different target without clobbering the display.
      id<MTLBuffer> resolve_target = film_buf;
      if (resolve && snapshot) {
        resolve_target =
            [dev newBufferWithLength:film_bytes
                             options:MTLResourceStorageModeShared];
        if (!resolve_target) {
          if (err) *err = "could not allocate the display film snapshot";
          return false;
        }
      }

      if (!encode_batch(pass, per_pass, accumulated_samples + done, resolve,
                        resolve_target)) {
        if (err) *err = "dispatch: " + dispatch_err;
        return false;
      }
      if (!resolve) continue;
      last_film_buf = resolve_target;

      // Publish boundary: the film and adaptive state are valid only here.
      // The per-pixel counts are only needed for the final AOV/stats path
      // (read after the loop); copying them on every publish was pure host
      // traffic and the external observation archive (06) §1.1 named it as the per-pass gap.
      completed_samples = accumulated_samples + done;
      if (progressive) {
        const float* film =
            static_cast<const float*>([resolve_target contents]);
        const auto t_copy = std::chrono::steady_clock::now();
        for (size_t i = 0; i < output_pixel_count * 3; ++i) view[i] = film[i];
        film_copy_seconds += ms_since(t_copy) / 1000.0;
        if (snapshot) {
          GpuFilmSnapshot s;
          s.buffer = (__bridge void*)resolve_target;
          s.width = W;
          s.height = H;
          s.pass = accumulated_samples + done;
          s.passes = spp;
          // The shared_ptr keeps the MTLBuffer alive after this scope. The
          // command buffer also retains it while the shell uses it.
          s.owner = std::shared_ptr<void>(
              (__bridge_retained void*)resolve_target,
              [](void* p) { (void)(__bridge_transfer id<MTLBuffer>)p; });
          snapshot(s);
        }
        // Progressive denoise guides (docs/design/37 §4.3): when the
        // supervisor may run the display-stage filter on this publish, the
        // guide AOVs must describe the same film. The final resolve after the
        // loop still runs; this only adds publish-boundary copies.
        if (opt.aov_per_publish && aov_out && aov_mask) {
          if (adaptive) read_counts();
          resolve_aovs_now(completed_samples,
                           adaptive ? counts.data() : nullptr);
        }
        progress(view.data(), W, H, accumulated_samples + done, spp);
        last_publish = std::chrono::steady_clock::now();
        published_any = true;
        // Every pixel has hit the gate or the budget: later passes are no-ops.
        if (control && control->stop_requested()) break;
        if (adaptive && all_converged()) break;
      }
    }
    // A render shorter than the warm-up (e.g. spp < 4) has collected votes but
    // never crossed the boundary. Fold them now so stats and the EMA agree with
    // the CPU oracle; no samples remain, so the image is unaffected.
    if (ai_lights && !light_votes_applied) {
      fold_light_votes(true);
      light_votes_applied = true;
    }
    read_counts();

    // Defensive flush: the last batch always resolves, but a future early
    // break must not read the shared deposit counter while a map is in flight.
    if (!caustic_map_in_flight.empty()) {
      for (id<MTLCommandBuffer> map_cb : caustic_map_in_flight) {
        [map_cb waitUntilCompleted];
        if (!check_buffer(map_cb)) {
          if (err) *err = dispatch_err;
          return false;
        }
        const double start = map_cb.GPUStartTime;
        const double end = map_cb.GPUEndTime;
        if (start > 0.0 && end >= start)
          caustic_map_gpu_ms = (end - start) * 1000.0;
      }
      caustic_map_in_flight.clear();
    }
    if (caustics_run) {
      caustic_build_ms = caustic_map_gpu_ms;
      caustic_deposited =
          *static_cast<const int*>([built.caustic_counter_buf contents]);
      // LT2: word 0 is the per-batch cursor and word 1 the render-lifetime
      // total. Clamp the per-batch readback to the ring capacity (the atomic
      // keeps counting past the cap so producers can early-out without a
      // wrap); the total intentionally keeps the unclamped attempt count.
      const uint32_t* vote_words =
          static_cast<const uint32_t*>([built.caustic_vote_count_buf contents]);
      caustic_votes =
          std::min<long long>(vote_words[0], shader::kPhotonVoteCapacity);
      caustic_votes_total = vote_words[1];
    }

    const float* film = static_cast<const float*>([last_film_buf contents]);
    rgb_out->resize(output_pixel_count * 3);
    std::memcpy(rgb_out->data(), film,
                output_pixel_count * 3 * sizeof(float));
    final_counts = counts;

    resolve_aovs_now(spp, adaptive ? counts.data() : nullptr);
  }

  // Retain the finished content state for the next generation. Only a
  // successful render publishes it, so a failed build never poisons the slot.
  if (opt.plan_key != 0 && gpu_state->key == opt.plan_key) {
    std::lock_guard<std::mutex> lock(p.scene_mutex);
    p.retained_scene = gpu_state;
  }

  if (stats) {
    stats->width = W;
    stats->height = H;
    stats->internal_width = IW;
    stats->internal_height = IH;
    stats->film_scale = film_scale;
    stats->spp = spp;
    stats->completed_samples = completed_samples;
    stats->aov_mask = aov_mask;
    if (final_counts.empty()) {
      stats->min_samples = spp;
      stats->max_samples = spp;
      stats->samples = (long long)IW * (long long)IH * spp;
      stats->sample_counts.clear();
    } else {
      int lo = spp, hi = 0;
      long long total = 0;
      for (int n : final_counts) {
        lo = std::min(lo, n);
        hi = std::max(hi, n);
        total += n;
      }
      stats->samples = total;
      if (film_scale == 1) {
        stats->min_samples = lo;
        stats->max_samples = hi;
        stats->sample_counts = final_counts;
      } else {
        // Report per-output-pixel counts: average the scale×scale internal
        // block. The transport still budgets `spp` per internal pixel.
        std::vector<int> output_counts(size_t(W) * size_t(H), 0);
        int out_lo = spp, out_hi = 0;
        const int s = film_scale;
        for (int oy = 0; oy < H; ++oy) {
          for (int ox = 0; ox < W; ++ox) {
            long long sum = 0;
            for (int sy = 0; sy < s; ++sy)
              for (int sx = 0; sx < s; ++sx)
                sum += final_counts[size_t(oy * s + sy) * size_t(IW) +
                                    size_t(ox * s + sx)];
            const int n = int(sum / (s * s));
            output_counts[size_t(oy) * size_t(W) + size_t(ox)] = n;
            out_lo = std::min(out_lo, n);
            out_hi = std::max(out_hi, n);
          }
        }
        stats->min_samples = out_lo;
        stats->max_samples = out_hi;
        stats->sample_counts = std::move(output_counts);
      }
    }
    stats->paths = stats->samples;
    stats->plan_reused = plan_reused;
    stats->engine_build_ms = engine_build_ms;
    // LM3: the backend's domain verdict survives supervisor finalization unless
    // the job was a camera restart (which reports "camera"). Reused domains
    // report zero rebuild time, so a test can prove the untouched buffers were
    // not rewritten.
    stats->plan_scope = plan_scope;
    stats->film_scope = film_continued ? "continue" : "reset";
    stats->film_reused = film_continued;
    stats->geometry_rebuild_ms = plan_reused ? 0.0 : geometry_rebuild_ms;
    stats->shading_rebuild_ms = plan_reused ? 0.0 : shading_rebuild_ms;
    stats->light_rebuild_ms = plan_reused ? 0.0 : light_rebuild_ms;
    if (opt.allow_partial_plan && !plan_reused && !partial_plan_used) {
      stats->full_update_reason = "domain key mismatch (full rebuild)";
    }
    if (opt.continue_film && !film_continued &&
        stats->full_update_reason.empty()) {
      stats->full_update_reason =
          "film continuation needs a retained plan with a lower sample offset";
    }
    stats->backend = "metal";
    stats->light_sampling = ai_lights ? "ai" : "uniform";
    stats->light_vote_updates = light_vote_updates;
    stats->light_vote_observations = light_vote_observations;
    stats->light_vote_dropped = light_vote_dropped;
    stats->traversal = want_hw ? "hw" : "sw";
    stats->as_build_ms = as_build_ms;
    stats->as_primitives = as_primitives;
    stats->as_reused = as_reused;
    stats->image_upload_ms = image_upload_ms;
    stats->image_bytes = image_bytes;
    stats->images_reused = images_reused;
    stats->wait_seconds = wait_seconds;
    stats->film_copy_seconds = film_copy_seconds;
    stats->aov_resolve_seconds = aov_resolve_seconds;
    stats->caustics =
        caustics_run ? caustic_state
                     : (opt.caustics != 0 ? caustic_state : std::string("off"));
    stats->caustic_photons = opt.caustics != 0 ? caustic_requested_count : 0;
    stats->caustic_environment_photons =
        caustics_run ? caustic_environment_count : 0;
    stats->caustic_deposited = caustics_run ? caustic_deposited : 0;
    stats->caustic_votes = caustics_run ? caustic_votes : 0;
    stats->caustic_votes_total = caustics_run ? caustic_votes_total : 0;
    stats->caustic_build_ms = caustic_build_ms;
    stats->caustic_reused = false;
    stats->caustic_grid_buckets = caustics_run ? caustic_bucket_count : 0;
    stats->seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  }
  return true;
}

// ── node-graph generated-program runtime seam (docs/design/29 §2.4) ─────────
//
// The source-generation contract: lower the compiled node graph to MSL
// (`emit_shader_program_msl`), and only then compile — here in-process with
// `newLibraryWithSource:` per design decision D6, cached by content hash for
// the process. This mirrors the Spectral shipping evidence (observation
// 10-mtlb-carve): vendor programs are precompiled MTLB function-table blobs
// dispatched by stable name/hash, never a render-loop compiler. The
// transport-linked dispatch (`Material.shader`, MTLLinkedFunctions /
// MTLVisibleFunctionTable) is the M2 slice and stays unwired.

// Packed ABI sizes. The probe kernel unpacks exact field counts, so these are
// also stated as literals in build_probe_source(); keep the three in step.
constexpr int kTpProbeCtxFloats = 19;      // TpCtx_<hash> field scalars
constexpr int kTpProbeSurfaceFloats = 32;  // TpSurface_<hash> field scalars

static_assert(19 * sizeof(float) == sizeof(GpuShaderSample),
              "ctx ABI is 19 floats");

static void gpu_pack_surface(const ShaderSurfaceValues& s, float* p) {
  p[0] = float(s.base_color.x);
  p[1] = float(s.base_color.y);
  p[2] = float(s.base_color.z);
  p[3] = float(s.base_weight);
  p[4] = float(s.metalness);
  p[5] = float(s.roughness);
  p[6] = float(s.specular_ior);
  p[7] = float(s.specular_weight);
  p[8] = float(s.specular_color.x);
  p[9] = float(s.specular_color.y);
  p[10] = float(s.specular_color.z);
  p[11] = float(s.transmission);
  p[12] = float(s.transmission_color.x);
  p[13] = float(s.transmission_color.y);
  p[14] = float(s.transmission_color.z);
  p[15] = float(s.transmission_depth);
  p[16] = float(s.emission_color.x);
  p[17] = float(s.emission_color.y);
  p[18] = float(s.emission_color.z);
  p[19] = float(s.emission_weight);
  p[20] = float(s.normal.x);
  p[21] = float(s.normal.y);
  p[22] = float(s.normal.z);
  p[23] = float(s.coat);
  p[24] = float(s.coat_roughness);
  p[25] = float(s.coat_ior);
  p[26] = float(s.sheen);
  p[27] = float(s.sheen_color.x);
  p[28] = float(s.sheen_color.y);
  p[29] = float(s.sheen_color.z);
  p[30] = float(s.sheen_roughness);
  p[31] = float(s.opacity);
}

static void gpu_unpack_surface(const float* p, ShaderSurfaceValues* s) {
  s->base_color = {double(p[0]), double(p[1]), double(p[2])};
  s->base_weight = double(p[3]);
  s->metalness = double(p[4]);
  s->roughness = double(p[5]);
  s->specular_ior = double(p[6]);
  s->specular_weight = double(p[7]);
  s->specular_color = {double(p[8]), double(p[9]), double(p[10])};
  s->transmission = double(p[11]);
  s->transmission_color = {double(p[12]), double(p[13]), double(p[14])};
  s->transmission_depth = double(p[15]);
  s->emission_color = {double(p[16]), double(p[17]), double(p[18])};
  s->emission_weight = double(p[19]);
  s->normal = {double(p[20]), double(p[21]), double(p[22])};
  s->coat = double(p[23]);
  s->coat_roughness = double(p[24]);
  s->coat_ior = double(p[25]);
  s->sheen = double(p[26]);
  s->sheen_color = {double(p[27]), double(p[28]), double(p[29])};
  s->sheen_roughness = double(p[30]);
  s->opacity = double(p[31]);
}

// Appends the per-program probe driver to the generated artifact. The driver
// lives OUTSIDE the emitter artifact: the emitter's contract is the shared
// entry/struct text, the probe host packs and unpacks the same ABI.
static std::string build_probe_source(const std::string& base_source,
                               const std::string& token) {
  const std::string ctx = "TpCtx_" + token;
  const std::string surf = "TpSurface_" + token;
  const std::string entry = "tp_surface_" + token;
  std::string out = base_source;
  out += "\n// Probe driver generated at runtime by device.mm (shader_gpu.h);\n";
  out += "// not part of the emitter artifact. Packs/unpacks the same 19-float\n";
  out += "// context and 32-float surface ABI.\n";
  out += "kernel void tp_probe_" + token + "(\n";
  out += "    device const float* ctx_pack [[buffer(0)]],\n";
  out += "    device const float* surface_pack [[buffer(1)]],\n";
  out += "    device float* out_pack [[buffer(2)]],\n";
  out += "    device const uint* meta [[buffer(3)]],\n";
  out += "    uint id [[thread_position_in_grid]]) {\n";
  out += "  if (id >= meta[0]) return;\n";
  out += "  const uint ci = id * " + std::to_string(kTpProbeCtxFloats) + "u;\n";
  out += "  " + ctx + " c;\n";
  out += "  c.object_p = float3(ctx_pack[ci + 0u], ctx_pack[ci + 1u], ctx_pack[ci + 2u]);\n";
  out += "  c.uv = float2(ctx_pack[ci + 3u], ctx_pack[ci + 4u]);\n";
  out += "  c.n = float3(ctx_pack[ci + 5u], ctx_pack[ci + 6u], ctx_pack[ci + 7u]);\n";
  out += "  c.t = float3(ctx_pack[ci + 8u], ctx_pack[ci + 9u], ctx_pack[ci + 10u]);\n";
  out += "  c.b = float3(ctx_pack[ci + 11u], ctx_pack[ci + 12u], ctx_pack[ci + 13u]);\n";
  out += "  c.geom_color = float3(ctx_pack[ci + 14u], ctx_pack[ci + 15u], ctx_pack[ci + 16u]);\n";
  out += "  c.time = ctx_pack[ci + 17u];\n";
  out += "  c.frame = ctx_pack[ci + 18u];\n";
  out += "  const uint si = id * " + std::to_string(kTpProbeSurfaceFloats) + "u;\n";
  out += "  " + surf + " s;\n";
  out += "  s.base_color = float3(surface_pack[si + 0u], surface_pack[si + 1u], surface_pack[si + 2u]);\n";
  out += "  s.base_weight = surface_pack[si + 3u];\n";
  out += "  s.metalness = surface_pack[si + 4u];\n";
  out += "  s.roughness = surface_pack[si + 5u];\n";
  out += "  s.specular_ior = surface_pack[si + 6u];\n";
  out += "  s.specular_weight = surface_pack[si + 7u];\n";
  out += "  s.specular_color = float3(surface_pack[si + 8u], surface_pack[si + 9u], surface_pack[si + 10u]);\n";
  out += "  s.transmission = surface_pack[si + 11u];\n";
  out += "  s.transmission_color = float3(surface_pack[si + 12u], surface_pack[si + 13u], surface_pack[si + 14u]);\n";
  out += "  s.transmission_depth = surface_pack[si + 15u];\n";
  out += "  s.emission_color = float3(surface_pack[si + 16u], surface_pack[si + 17u], surface_pack[si + 18u]);\n";
  out += "  s.emission_weight = surface_pack[si + 19u];\n";
  out += "  s.normal = float3(surface_pack[si + 20u], surface_pack[si + 21u], surface_pack[si + 22u]);\n";
  out += "  s.coat = surface_pack[si + 23u];\n";
  out += "  s.coat_roughness = surface_pack[si + 24u];\n";
  out += "  s.coat_ior = surface_pack[si + 25u];\n";
  out += "  s.sheen = surface_pack[si + 26u];\n";
  out += "  s.sheen_color = float3(surface_pack[si + 27u], surface_pack[si + 28u], surface_pack[si + 29u]);\n";
  out += "  s.sheen_roughness = surface_pack[si + 30u];\n";
  out += "  s.opacity = surface_pack[si + 31u];\n";
  out += "  " + surf + " r = " + entry + "(c, s);\n";
  out += "  device float* o = out_pack + si;\n";
  out += "  o[0] = r.base_color.x;   o[1] = r.base_color.y;  o[2] = r.base_color.z;\n";
  out += "  o[3] = r.base_weight;    o[4] = r.metalness;       o[5] = r.roughness;\n";
  out += "  o[6] = r.specular_ior;   o[7] = r.specular_weight;\n";
  out += "  o[8] = r.specular_color.x; o[9] = r.specular_color.y; o[10] = r.specular_color.z;\n";
  out += "  o[11] = r.transmission;\n";
  out += "  o[12] = r.transmission_color.x; o[13] = r.transmission_color.y; o[14] = r.transmission_color.z;\n";
  out += "  o[15] = r.transmission_depth;\n";
  out += "  o[16] = r.emission_color.x; o[17] = r.emission_color.y; o[18] = r.emission_color.z;\n";
  out += "  o[19] = r.emission_weight;  o[20] = r.normal.x; o[21] = r.normal.y; o[22] = r.normal.z;\n";
  out += "  o[23] = r.coat; o[24] = r.coat_roughness; o[25] = r.coat_ior; o[26] = r.sheen;\n";
  out += "  o[27] = r.sheen_color.x; o[28] = r.sheen_color.y; o[29] = r.sheen_color.z;\n";
  out += "  o[30] = r.sheen_roughness; o[31] = r.opacity;\n";
  out += "}\n";
  return out;
}

// Process-wide compiled-library + PSO cache keyed by the content hash token.
// Compiled artifacts follow the source-generation rule (docs/design/29 §2.3):
// one compile per content identity, shared across materials/documents.
struct ProbePso {
  id<MTLLibrary> library;
  id<MTLComputePipelineState> pso;
};
static std::mutex g_probe_mutex;
static std::unordered_map<std::string, ProbePso> g_probe_cache;

bool gpu_shader_program_eval(const ShaderProgram& program,
                             const GpuShaderSample* samples, int count,
                             const ShaderSurfaceValues* seed,
                             ShaderSurfaceValues* out,
                             GpuShaderEvalTiming* timing, std::string* err) {
  auto fail = [&](const std::string& message) -> bool {
    if (err) *err = message;
    return false;
  };
  if (count <= 0 || !samples) return fail("gpu shader probe: count must be positive");
  if (!out) return fail("gpu shader probe: out is null");

  if (!program.images.empty())
    return fail("gpu shader probe: program uses " +
                std::to_string(program.images.size()) +
                " image lookup(s); texture binding is not wired into dispatch "
                "yet (deferred slice after M1)");

  std::string device_error;
  id<MTLDevice> dev = current_device(&device_error);
  if (!dev)
    return fail(std::string("gpu shader probe: no Metal device") +
                (device_error.empty() ? "" : ": " + device_error));

  ShaderMslArtifact artifact;
  ShaderMslError emit_error;
  if (!emit_shader_program_msl(program, ShaderMslOptions(), &artifact,
                               &emit_error)) {
    return fail("source generation: " + emit_error.format());
  }

  const std::string token = artifact.hash;
  const std::string probe_name = "tp_probe_" + token;
  const std::string driver = build_probe_source(artifact.source, token);

  // Compile once per content identity.
  id<MTLLibrary> library = nil;
  id<MTLComputePipelineState> pso = nil;
  bool compiled_now = false;
  {
    std::lock_guard<std::mutex> lock(g_probe_mutex);
    const auto it = g_probe_cache.find(token);
    if (it != g_probe_cache.end()) {
      library = it->second.library;
      pso = it->second.pso;
    }
    if (!library) {
      const auto t0 = std::chrono::steady_clock::now();
      NSError* e = nil;
      NSString* src = [NSString stringWithUTF8String:driver.c_str()];
      library = [dev newLibraryWithSource:src options:nil error:&e];
      const double ms =
          std::chrono::duration<double, std::milli>(
              std::chrono::steady_clock::now() - t0)
              .count();
      if (timing) timing->library_ms = ms;
      if (!library)
        return fail("gpu shader probe: failed to compile generated program " +
                    artifact.entry_name + ": " + ns_error(e));
      compiled_now = true;
    }
  }
  if (timing) timing->library_cached = !compiled_now;
  if (timing) timing->entry_name = artifact.entry_name;
  if (timing) timing->probe_kernel = probe_name;

  if (!pso) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    id<MTLFunction> fn =
        [library newFunctionWithName:[NSString stringWithUTF8String:probe_name.c_str()]];
    if (!fn)
      return fail("gpu shader probe: generated library has no kernel " +
                  probe_name + ": " + ns_error(e));
    // The generated entry is [[visible]] (the source-generation contract), so
    // the PSO must link it — this is the same function-table mechanism the
    // M2 transport dispatch will use (MTLLinkedFunctions +
    // MTLVisibleFunctionTable); here the probe self-links its own library.
    id<MTLFunction> entry = [library newFunctionWithName:[
        NSString stringWithUTF8String:artifact.entry_name.c_str()]];
    if (!entry)
      return fail("gpu shader probe: generated library has no entry " +
                  artifact.entry_name + ": " + ns_error(e));
    MTLComputePipelineDescriptor* pso_desc = [MTLComputePipelineDescriptor new];
    pso_desc.computeFunction = fn;
    MTLLinkedFunctions* links = [MTLLinkedFunctions linkedFunctions];
    links.functions = @[ entry ];
    pso_desc.linkedFunctions = links;
    pso = [dev newComputePipelineStateWithDescriptor:pso_desc
                                             options:0
                                          reflection:nil
                                               error:&e];
    if (!pso)
      return fail("gpu shader probe: pipeline " + probe_name + ": " +
                  ns_error(e));
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->pso_ms = ms;
    std::lock_guard<std::mutex> lock(g_probe_mutex);
    g_probe_cache[token] = ProbePso{library, pso};
  }

  // Pack buffers: ctx floats + seed surface floats.
  std::vector<float> ctx_pack(size_t(count) * kTpProbeCtxFloats);
  std::vector<float> seed_pack(size_t(count) * kTpProbeSurfaceFloats);
  ShaderSurfaceValues defaults;
  if (!seed) defaults = ShaderSurfaceValues{};
  for (int i = 0; i < count; ++i) {
    const GpuShaderSample& s = samples[i];
    float* c = ctx_pack.data() + size_t(i) * kTpProbeCtxFloats;
    std::memcpy(c, &s, sizeof(s));
    gpu_pack_surface(seed ? *seed : defaults,
                     seed_pack.data() + size_t(i) * kTpProbeSurfaceFloats);
  }
  const size_t ctx_bytes = ctx_pack.size() * sizeof(float);
  const size_t seed_bytes = seed_pack.size() * sizeof(float);
  const size_t out_bytes = seed_bytes;

  id<MTLBuffer> ctx_buf = [dev newBufferWithBytes:ctx_pack.data()
                                          length:ctx_bytes
                                         options:MTLResourceStorageModeShared];
  id<MTLBuffer> seed_buf = [dev newBufferWithBytes:seed_pack.data()
                                           length:seed_bytes
                                          options:MTLResourceStorageModeShared];
  id<MTLBuffer> out_buf = [dev newBufferWithLength:out_bytes
                                          options:MTLResourceStorageModeShared];
  uint packed_count = uint(count);
  id<MTLBuffer> meta_buf = [dev newBufferWithBytes:&packed_count
                                           length:sizeof(packed_count)
                                          options:MTLResourceStorageModeShared];
  if (!ctx_buf || !seed_buf || !out_buf || !meta_buf)
    return fail("gpu shader probe: buffer creation failed");

  const auto t_d0 = std::chrono::steady_clock::now();
  id<MTLCommandQueue> queue = [dev newCommandQueue];
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
  [enc setComputePipelineState:pso];
  [enc setBuffer:ctx_buf offset:0 atIndex:0];
  [enc setBuffer:seed_buf offset:0 atIndex:1];
  [enc setBuffer:out_buf offset:0 atIndex:2];
  [enc setBuffer:meta_buf offset:0 atIndex:3];
  NSUInteger tg_w = 64;
  [enc dispatchThreads:MTLSizeMake(NSUInteger(count), 1, 1)
             threadsPerThreadgroup:MTLSizeMake(tg_w, 1, 1)];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  const double dispatch_ms =
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - t_d0)
          .count();
  if (timing) timing->dispatch_ms = dispatch_ms;

  const float* host = (const float*)out_buf.contents;
  if (!host) return fail("gpu shader probe: cannot read result buffer");
  for (int i = 0; i < count; ++i) {
    gpu_unpack_surface(host + size_t(i) * kTpProbeSurfaceFloats, &out[i]);
  }
  return true;
}

// ── OSL surface Stage A probe (docs/design/29 §5.1, docs/design/29-osl-gpu-compiler.md O4)
//
// Same shape as the node-graph probe above, but for the emitter's standalone
// `osl_shade_<hash>` artifact. The Stage A ABI is fixed: a `constant` params
// block, an `OslHit` by value, and the `OslSurface` slot struct. The probe
// driver is generated here, outside the emitter artifact, so the emitter stays
// free of probe-only code.

constexpr int kOslHitFloats = 56;
constexpr int kOslSurfaceFloats = 13;

// O2 `printf` debug ring for the probes. A fresh shared buffer per dispatch is
// cheap (a few hundred KB) and keeps concurrent probes independent. The host
// formats the records after completion; nothing in the GPU path writes text or
// stdout.
static id<MTLBuffer> make_osl_print_ring(id<MTLDevice> dev) {
  if (!dev) return nil;
  id<MTLBuffer> buffer =
      [dev newBufferWithLength:sizeof(OslPrintRingValues)
                       options:MTLResourceStorageModeShared];
  if (buffer)
    std::memset([buffer contents], 0, sizeof(OslPrintRingValues));
  return buffer;
}

static bool read_osl_print_ring(id<MTLBuffer> buffer,
                                const std::vector<OslPrintSite>& sites,
                                GpuOslPrintResult* prints, std::string* err) {
  if (!prints) return true;
  prints->lines.clear();
  prints->overflow = 0;
  if (!buffer) {
    if (err) *err = "osl printf: the probe has no debug ring";
    return false;
  }
  const OslPrintRingValues* ring =
      (const OslPrintRingValues*)[buffer contents];
  if (!ring) {
    if (err) *err = "osl printf: cannot read the probe debug ring";
    return false;
  }
  std::string format_error;
  if (!format_osl_print_ring(*ring, sites, &prints->lines, &prints->overflow,
                             &format_error)) {
    if (err) *err = "osl printf readback: " + format_error;
    return false;
  }
  return true;
}

static std::string build_osl_surface_probe(
    const std::string& base, const std::string& token,
    const std::string& params, const std::string& entry,
    const std::vector<GpuOslTexture>& textures) {
  std::string out = base;
  out += "\n// Probe driver generated at runtime by device.mm (shader_gpu.h);\n";
  out += "// not part of the emitter artifact.\n";
  out += "kernel void osl_probe_" + token + "(\n";
  out += "    constant const " + params + " &params [[buffer(0)]],\n";
  out += "    device const float *hit_pack [[buffer(1)]],\n";
  out += "    device float *out_pack [[buffer(2)]],\n";
  out += "    device const uint *meta [[buffer(3)]],\n";
  out += "    device OslPrintRing *osl_print_ring [[buffer(4)]],\n";
  std::string entry_args;
  for (size_t i = 0; i < textures.size(); ++i) {
    const std::string type =
        textures[i].kind == 1 ? "texture3d<float>" : "texture2d<float>";
    out += "    " + type + " osl_tex" + std::to_string(i) + " [[texture(" +
           std::to_string(i) + ")]],\n";
    entry_args += ", osl_tex" + std::to_string(i);
  }
  out += "    uint id [[thread_position_in_grid]]) {\n";
  out += "  if (id >= meta[0]) return;\n";
  out += "  const uint hi = id * " + std::to_string(kOslHitFloats) + "u;\n";
  out += "  OslHit h;\n";
  out += "  h.P = float3(hit_pack[hi + 0u], hit_pack[hi + 1u], hit_pack[hi + 2u]);\n";
  out += "  h.N = float3(hit_pack[hi + 3u], hit_pack[hi + 4u], hit_pack[hi + 5u]);\n";
  out += "  h.Ng = float3(hit_pack[hi + 6u], hit_pack[hi + 7u], hit_pack[hi + 8u]);\n";
  out += "  h.I = float3(hit_pack[hi + 9u], hit_pack[hi + 10u], hit_pack[hi + 11u]);\n";
  out += "  h.u = hit_pack[hi + 12u];\n";
  out += "  h.v = hit_pack[hi + 13u];\n";
  out += "  h.time = hit_pack[hi + 14u];\n";
  out += "  h.dPdx = float3(hit_pack[hi + 15u], hit_pack[hi + 16u], hit_pack[hi + 17u]);\n";
  out += "  h.dPdy = float3(hit_pack[hi + 18u], hit_pack[hi + 19u], hit_pack[hi + 20u]);\n";
  out += "  h.dudx = hit_pack[hi + 21u];\n";
  out += "  h.dudy = hit_pack[hi + 22u];\n";
  out += "  h.dvdx = hit_pack[hi + 23u];\n";
  out += "  h.dvdy = hit_pack[hi + 24u];\n";
  out += "  h.dPdu = float3(hit_pack[hi + 25u], hit_pack[hi + 26u], hit_pack[hi + 27u]);\n";
  out += "  h.dPdv = float3(hit_pack[hi + 28u], hit_pack[hi + 29u], hit_pack[hi + 30u]);\n";
  out += "  h.raytype = uint(hit_pack[hi + 31u]);\n";
  out += "  h.w2o0 = float4(hit_pack[hi + 32u], hit_pack[hi + 33u], hit_pack[hi + 34u], hit_pack[hi + 35u]);\n";
  out += "  h.w2o1 = float4(hit_pack[hi + 36u], hit_pack[hi + 37u], hit_pack[hi + 38u], hit_pack[hi + 39u]);\n";
  out += "  h.w2o2 = float4(hit_pack[hi + 40u], hit_pack[hi + 41u], hit_pack[hi + 42u], hit_pack[hi + 43u]);\n";
  out += "  h.w2c0 = float4(hit_pack[hi + 44u], hit_pack[hi + 45u], hit_pack[hi + 46u], hit_pack[hi + 47u]);\n";
  out += "  h.w2c1 = float4(hit_pack[hi + 48u], hit_pack[hi + 49u], hit_pack[hi + 50u], hit_pack[hi + 51u]);\n";
  out += "  h.w2c2 = float4(hit_pack[hi + 52u], hit_pack[hi + 53u], hit_pack[hi + 54u], hit_pack[hi + 55u]);\n";
  out += "  OslSurface r = " + entry + "(params, h" + entry_args +
         ", osl_print_ring);\n";
  out += "  device float *o = out_pack + id * " +
         std::to_string(kOslSurfaceFloats) + "u;\n";
  out += "  o[0] = float(r.mask);\n";
  out += "  o[1] = r.albedo.x; o[2] = r.albedo.y; o[3] = r.albedo.z;\n";
  out += "  o[4] = r.roughness;\n";
  out += "  o[5] = r.f0.x; o[6] = r.f0.y; o[7] = r.f0.z;\n";
  out += "  o[8] = r.transmission;\n";
  out += "  o[9] = r.emission_color.x; o[10] = r.emission_color.y; o[11] = r.emission_color.z;\n";
  out += "  o[12] = r.emission_weight;\n";
  out += "}\n";
  return out;
}

struct OslProbePso {
  id<MTLLibrary> library;
  id<MTLComputePipelineState> pso;
};
static std::mutex g_osl_probe_mutex;
static std::unordered_map<std::string, OslProbePso> g_osl_probe_cache;

bool gpu_osl_surface_eval(const GpuOslSurfaceProgram& program,
                          const void* params_bytes, size_t params_size,
                          const GpuOslSurfaceSample* samples, int count,
                          OslSurfaceValues* out, GpuOslSurfaceTiming* timing,
                          std::string* err, GpuOslPrintResult* prints) {
  auto fail = [&](const std::string& message) -> bool {
    if (err) *err = message;
    return false;
  };
  if (count <= 0 || !samples) return fail("osl surface probe: count must be positive");
  if (!out) return fail("osl surface probe: out is null");
  if (program.source.empty() || program.entry_name.empty() ||
      program.params_struct.empty() || program.token.empty())
    return fail("osl surface probe: incomplete emitter artifact");

  std::string device_error;
  id<MTLDevice> dev = current_device(&device_error);
  if (!dev)
    return fail(std::string("osl surface probe: no Metal device") +
                (device_error.empty() ? "" : ": " + device_error));

  const std::string probe_name = "osl_probe_" + program.token;
  const std::string driver = build_osl_surface_probe(
      program.source, program.token, program.params_struct, program.entry_name,
      program.textures);

  id<MTLLibrary> library = nil;
  id<MTLComputePipelineState> pso = nil;
  bool compiled_now = false;
  {
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    const auto it = g_osl_probe_cache.find(program.token);
    if (it != g_osl_probe_cache.end()) {
      library = it->second.library;
      pso = it->second.pso;
    }
  }
  if (!library) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    NSString* src = [NSString stringWithUTF8String:driver.c_str()];
    library = [dev newLibraryWithSource:src options:nil error:&e];
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->library_ms = ms;
    if (!library)
      return fail("osl surface probe: failed to compile " + program.entry_name +
                  ": " + ns_error(e));
    compiled_now = true;
  }
  if (timing) timing->library_cached = !compiled_now;
  if (timing) timing->probe_kernel = probe_name;

  if (!pso) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    id<MTLFunction> fn = [library
        newFunctionWithName:[NSString stringWithUTF8String:probe_name.c_str()]];
    if (!fn)
      return fail("osl surface probe: library has no kernel " + probe_name +
                  ": " + ns_error(e));
    id<MTLFunction> entry = [library newFunctionWithName:[
        NSString stringWithUTF8String:program.entry_name.c_str()]];
    if (!entry)
      return fail("osl surface probe: library has no entry " +
                  program.entry_name + ": " + ns_error(e));
    MTLComputePipelineDescriptor* desc = [MTLComputePipelineDescriptor new];
    desc.computeFunction = fn;
    MTLLinkedFunctions* links = [MTLLinkedFunctions linkedFunctions];
    links.functions = @[ entry ];
    desc.linkedFunctions = links;
    pso = [dev newComputePipelineStateWithDescriptor:desc
                                             options:0
                                          reflection:nil
                                               error:&e];
    if (!pso)
      return fail("osl surface probe: pipeline " + probe_name + ": " +
                  ns_error(e));
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->pso_ms = ms;
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    g_osl_probe_cache[program.token] = OslProbePso{library, pso};
  }

  std::vector<float> hit_pack(size_t(count) * kOslHitFloats);
  for (int i = 0; i < count; ++i) {
    float* h = hit_pack.data() + size_t(i) * kOslHitFloats;
    for (int c = 0; c < 3; ++c) {
      h[c] = samples[i].P[c];
      h[3 + c] = samples[i].N[c];
      h[6 + c] = samples[i].Ng[c];
      h[9 + c] = samples[i].I[c];
    }
    h[12] = samples[i].u;
    h[13] = samples[i].v;
    h[14] = samples[i].time;
    for (int c = 0; c < 3; ++c) {
      h[15 + c] = samples[i].dPdx[c];
      h[18 + c] = samples[i].dPdy[c];
    }
    h[21] = samples[i].dudx;
    h[22] = samples[i].dudy;
    h[23] = samples[i].dvdx;
    h[24] = samples[i].dvdy;
    for (int c = 0; c < 3; ++c) {
      h[25 + c] = samples[i].dPdu[c];
      h[28 + c] = samples[i].dPdv[c];
    }
    h[31] = float(samples[i].raytype);
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 4; ++c) {
        h[32 + r * 4 + c] = samples[i].world_to_object[r][c];
        h[44 + r * 4 + c] = samples[i].world_to_camera[r][c];
      }
    }
  }

  const size_t hit_bytes = hit_pack.size() * sizeof(float);
  const size_t out_bytes = size_t(count) * kOslSurfaceFloats * sizeof(float);
  // A parameterless program still emits one inert pad member; keep the
  // `constant` binding non-empty for the same reason.
  const size_t param_bytes = params_bytes ? params_size : 0;
  std::vector<char> empty_params(param_bytes ? 0 : sizeof(uint32_t), 0);
  const void* param_src = param_bytes ? params_bytes : empty_params.data();
  const size_t param_len = param_bytes ? param_bytes : empty_params.size();

  id<MTLBuffer> hit_buf = [dev newBufferWithBytes:hit_pack.data()
                                           length:hit_bytes
                                          options:MTLResourceStorageModeShared];
  id<MTLBuffer> param_buf = [dev newBufferWithBytes:param_src
                                             length:param_len
                                            options:MTLResourceStorageModeShared];
  id<MTLBuffer> out_buf = [dev newBufferWithLength:out_bytes
                                           options:MTLResourceStorageModeShared];
  uint packed_count = uint(count);
  id<MTLBuffer> meta_buf = [dev newBufferWithBytes:&packed_count
                                            length:sizeof(packed_count)
                                           options:MTLResourceStorageModeShared];
  id<MTLBuffer> print_ring_buf = make_osl_print_ring(dev);
  if (!hit_buf || !param_buf || !out_buf || !meta_buf || !print_ring_buf)
    return fail("osl surface probe: buffer creation failed");

  // Texture bindings are recreated per call: the PSO cache is keyed by the
  // program token (source hash), while pixel data may change without changing
  // the compiled program. The count/type come from the emitter artifact.
  std::vector<id<MTLTexture>> textures;
  textures.reserve(program.textures.size());
  for (const GpuOslTexture& image : program.textures) {
    const bool is_3d = image.kind == 1;
    const int depth = is_3d ? image.depth : 1;
    if (image.width <= 0 || image.height <= 0 || depth <= 0)
      return fail("osl surface probe: texture has an empty extent");
    if (is_3d && depth <= 1)
      return fail("osl surface probe: 3D texture needs depth > 1");
    const size_t pixels =
        size_t(image.width) * size_t(image.height) * size_t(depth);
    if (image.rgba.size() < pixels * 4)
      return fail("osl surface probe: texture data is smaller than its extent");
    MTLTextureDescriptor* td = [MTLTextureDescriptor new];
    td.pixelFormat = MTLPixelFormatRGBA32Float;
    td.textureType = is_3d ? MTLTextureType3D : MTLTextureType2D;
    td.width = NSUInteger(image.width);
    td.height = NSUInteger(image.height);
    td.depth = NSUInteger(depth);
    td.usage = MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModeShared;
    id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
    if (!tex) return fail("osl surface probe: texture allocation failed");
    const size_t row_bytes = size_t(image.width) * 4 * sizeof(float);
    if (is_3d) {
      // A 3D texture has one slice; the region's depth addresses the volume,
      // so the whole block goes in one call. `bytesPerImage` is the stride
      // between z slices.
      const size_t slice_bytes = row_bytes * size_t(image.height);
      [tex replaceRegion:MTLRegionMake3D(0, 0, 0, NSUInteger(image.width),
                                         NSUInteger(image.height),
                                         NSUInteger(depth))
             mipmapLevel:0
                   slice:0
               withBytes:image.rgba.data()
             bytesPerRow:row_bytes
           bytesPerImage:slice_bytes];
    } else {
      [tex replaceRegion:MTLRegionMake2D(0, 0, NSUInteger(image.width),
                                         NSUInteger(image.height))
             mipmapLevel:0
               withBytes:image.rgba.data()
             bytesPerRow:row_bytes];
    }
    textures.push_back(tex);
  }

  const auto t_d0 = std::chrono::steady_clock::now();
  id<MTLCommandQueue> queue = [dev newCommandQueue];
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
  [enc setComputePipelineState:pso];
  [enc setBuffer:param_buf offset:0 atIndex:0];
  [enc setBuffer:hit_buf offset:0 atIndex:1];
  [enc setBuffer:out_buf offset:0 atIndex:2];
  [enc setBuffer:meta_buf offset:0 atIndex:3];
  [enc setBuffer:print_ring_buf offset:0 atIndex:4];
  for (size_t i = 0; i < textures.size(); ++i) {
    [enc setTexture:textures[i] atIndex:i];
    [enc useResource:textures[i] usage:MTLResourceUsageRead];
  }
  [enc dispatchThreads:MTLSizeMake(NSUInteger(count), 1, 1)
      threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  if (timing)
    timing->dispatch_ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t_d0)
                              .count();

  const float* host = (const float*)out_buf.contents;
  if (!host) return fail("osl surface probe: cannot read result buffer");
  for (int i = 0; i < count; ++i) {
    const float* p = host + size_t(i) * kOslSurfaceFloats;
    OslSurfaceValues& v = out[i];
    v.mask = uint32_t(p[0]);
    v.albedo = {double(p[1]), double(p[2]), double(p[3])};
    v.roughness = double(p[4]);
    v.f0 = {double(p[5]), double(p[6]), double(p[7])};
    v.transmission = double(p[8]);
    v.emission_color = {double(p[9]), double(p[10]), double(p[11])};
    v.emission_weight = double(p[12]);
  }
  if (!read_osl_print_ring(print_ring_buf, program.print_sites, prints, err))
    return false;
  return true;
}

// ── OSL pattern role probe
//
// A pattern program takes the same `OslHit` and optional textures as Stage A
// but returns a per-program result struct. The probe driver is generated from
// the reflected output list: one float lane per output component. Int outputs
// are converted to float (pattern ints are counts/flags well inside the exact
// float range). The host reads the lanes in `GpuOslPatternOutput` order.
static std::string build_osl_pattern_probe(
    const std::string& base, const std::string& token,
    const std::string& params, const std::string& entry,
    const std::string& result,
    const std::vector<GpuOslPatternOutput>& outputs,
    const std::vector<GpuOslTexture>& textures) {
  int lanes = 0;
  for (const GpuOslPatternOutput& output : outputs)
    lanes += output.components;
  std::string out = base;
  out += "\n// Probe driver generated at runtime by device.mm (shader_gpu.h);\n";
  out += "// not part of the emitter artifact.\n";
  out += "kernel void osl_pattern_probe_" + token + "(\n";
  out += "    constant const " + params + " &params [[buffer(0)]],\n";
  out += "    device const float *hit_pack [[buffer(1)]],\n";
  out += "    device float *out_pack [[buffer(2)]],\n";
  out += "    device const uint *meta [[buffer(3)]],\n";
  out += "    device OslPrintRing *osl_print_ring [[buffer(4)]],\n";
  std::string entry_args;
  for (size_t i = 0; i < textures.size(); ++i) {
    const std::string type =
        textures[i].kind == 1 ? "texture3d<float>" : "texture2d<float>";
    out += "    " + type + " osl_tex" + std::to_string(i) + " [[texture(" +
           std::to_string(i) + ")]],\n";
    entry_args += ", osl_tex" + std::to_string(i);
  }
  out += "    uint id [[thread_position_in_grid]]) {\n";
  out += "  if (id >= meta[0]) return;\n";
  out += "  const uint hi = id * " + std::to_string(kOslHitFloats) + "u;\n";
  out += "  OslHit h;\n";
  out += "  h.P = float3(hit_pack[hi + 0u], hit_pack[hi + 1u], hit_pack[hi + 2u]);\n";
  out += "  h.N = float3(hit_pack[hi + 3u], hit_pack[hi + 4u], hit_pack[hi + 5u]);\n";
  out += "  h.Ng = float3(hit_pack[hi + 6u], hit_pack[hi + 7u], hit_pack[hi + 8u]);\n";
  out += "  h.I = float3(hit_pack[hi + 9u], hit_pack[hi + 10u], hit_pack[hi + 11u]);\n";
  out += "  h.u = hit_pack[hi + 12u];\n";
  out += "  h.v = hit_pack[hi + 13u];\n";
  out += "  h.time = hit_pack[hi + 14u];\n";
  out += "  h.dPdx = float3(hit_pack[hi + 15u], hit_pack[hi + 16u], hit_pack[hi + 17u]);\n";
  out += "  h.dPdy = float3(hit_pack[hi + 18u], hit_pack[hi + 19u], hit_pack[hi + 20u]);\n";
  out += "  h.dudx = hit_pack[hi + 21u];\n";
  out += "  h.dudy = hit_pack[hi + 22u];\n";
  out += "  h.dvdx = hit_pack[hi + 23u];\n";
  out += "  h.dvdy = hit_pack[hi + 24u];\n";
  out += "  h.dPdu = float3(hit_pack[hi + 25u], hit_pack[hi + 26u], hit_pack[hi + 27u]);\n";
  out += "  h.dPdv = float3(hit_pack[hi + 28u], hit_pack[hi + 29u], hit_pack[hi + 30u]);\n";
  out += "  h.raytype = uint(hit_pack[hi + 31u]);\n";
  out += "  h.w2o0 = float4(hit_pack[hi + 32u], hit_pack[hi + 33u], hit_pack[hi + 34u], hit_pack[hi + 35u]);\n";
  out += "  h.w2o1 = float4(hit_pack[hi + 36u], hit_pack[hi + 37u], hit_pack[hi + 38u], hit_pack[hi + 39u]);\n";
  out += "  h.w2o2 = float4(hit_pack[hi + 40u], hit_pack[hi + 41u], hit_pack[hi + 42u], hit_pack[hi + 43u]);\n";
  out += "  h.w2c0 = float4(hit_pack[hi + 44u], hit_pack[hi + 45u], hit_pack[hi + 46u], hit_pack[hi + 47u]);\n";
  out += "  h.w2c1 = float4(hit_pack[hi + 48u], hit_pack[hi + 49u], hit_pack[hi + 50u], hit_pack[hi + 51u]);\n";
  out += "  h.w2c2 = float4(hit_pack[hi + 52u], hit_pack[hi + 53u], hit_pack[hi + 54u], hit_pack[hi + 55u]);\n";
  out += "  " + result + " r = " + entry + "(params, h" + entry_args +
         ", osl_print_ring);\n";
  out += "  device float *o = out_pack + id * " +
         std::to_string(lanes) + "u;\n";
  int lane = 0;
  for (const GpuOslPatternOutput& output : outputs) {
    if (output.components == 3) {
      out += "  o[" + std::to_string(lane) + "] = r." + output.field + ".x;\n";
      out += "  o[" + std::to_string(lane + 1) + "] = r." + output.field + ".y;\n";
      out += "  o[" + std::to_string(lane + 2) + "] = r." + output.field + ".z;\n";
    } else if (output.is_int) {
      out += "  o[" + std::to_string(lane) + "] = float(r." + output.field + ");\n";
    } else {
      out += "  o[" + std::to_string(lane) + "] = r." + output.field + ";\n";
    }
    lane += output.components;
  }
  out += "}\n";
  return out;
}

bool gpu_osl_pattern_eval(const GpuOslPatternProgram& program,
                          const void* params_bytes, size_t params_size,
                          const GpuOslSurfaceSample* samples, int count,
                          GpuOslPatternResult* out,
                          GpuOslSurfaceTiming* timing, std::string* err,
                          GpuOslPrintResult* prints) {
  auto fail = [&](const std::string& message) -> bool {
    if (err) *err = message;
    return false;
  };
  if (count <= 0 || !samples)
    return fail("osl pattern probe: count must be positive");
  if (!out) return fail("osl pattern probe: out is null");
  if (program.source.empty() || program.entry_name.empty() ||
      program.params_struct.empty() || program.result_struct.empty() ||
      program.token.empty() || program.outputs.empty())
    return fail("osl pattern probe: incomplete emitter artifact");
  int lanes = 0;
  for (const GpuOslPatternOutput& output : program.outputs) {
    if (output.field.empty() || (output.components != 1 && output.components != 3))
      return fail("osl pattern probe: malformed output reflection");
    lanes += output.components;
  }

  std::string device_error;
  id<MTLDevice> dev = current_device(&device_error);
  if (!dev)
    return fail(std::string("osl pattern probe: no Metal device") +
                (device_error.empty() ? "" : ": " + device_error));

  const std::string probe_name = "osl_pattern_probe_" + program.token;
  const std::string cache_key = "pattern:" + program.token;
  const std::string driver = build_osl_pattern_probe(
      program.source, program.token, program.params_struct, program.entry_name,
      program.result_struct, program.outputs, program.textures);

  id<MTLLibrary> library = nil;
  id<MTLComputePipelineState> pso = nil;
  bool compiled_now = false;
  {
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    const auto it = g_osl_probe_cache.find(cache_key);
    if (it != g_osl_probe_cache.end()) {
      library = it->second.library;
      pso = it->second.pso;
    }
  }
  if (!library) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    NSString* src = [NSString stringWithUTF8String:driver.c_str()];
    library = [dev newLibraryWithSource:src options:nil error:&e];
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->library_ms = ms;
    if (!library)
      return fail("osl pattern probe: failed to compile " + program.entry_name +
                  ": " + ns_error(e));
    compiled_now = true;
  }
  if (timing) timing->library_cached = !compiled_now;
  if (timing) timing->probe_kernel = probe_name;

  if (!pso) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    id<MTLFunction> fn = [library
        newFunctionWithName:[NSString stringWithUTF8String:probe_name.c_str()]];
    if (!fn)
      return fail("osl pattern probe: library has no kernel " + probe_name +
                  ": " + ns_error(e));
    id<MTLFunction> entry = [library newFunctionWithName:[
        NSString stringWithUTF8String:program.entry_name.c_str()]];
    if (!entry)
      return fail("osl pattern probe: library has no entry " +
                  program.entry_name + ": " + ns_error(e));
    MTLComputePipelineDescriptor* desc = [MTLComputePipelineDescriptor new];
    desc.computeFunction = fn;
    MTLLinkedFunctions* links = [MTLLinkedFunctions linkedFunctions];
    links.functions = @[ entry ];
    desc.linkedFunctions = links;
    pso = [dev newComputePipelineStateWithDescriptor:desc
                                             options:0
                                          reflection:nil
                                               error:&e];
    if (!pso)
      return fail("osl pattern probe: pipeline " + probe_name + ": " +
                  ns_error(e));
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->pso_ms = ms;
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    g_osl_probe_cache[cache_key] = OslProbePso{library, pso};
  }

  std::vector<float> hit_pack(size_t(count) * kOslHitFloats);
  for (int i = 0; i < count; ++i) {
    float* h = hit_pack.data() + size_t(i) * kOslHitFloats;
    for (int c = 0; c < 3; ++c) {
      h[c] = samples[i].P[c];
      h[3 + c] = samples[i].N[c];
      h[6 + c] = samples[i].Ng[c];
      h[9 + c] = samples[i].I[c];
    }
    h[12] = samples[i].u;
    h[13] = samples[i].v;
    h[14] = samples[i].time;
    for (int c = 0; c < 3; ++c) {
      h[15 + c] = samples[i].dPdx[c];
      h[18 + c] = samples[i].dPdy[c];
    }
    h[21] = samples[i].dudx;
    h[22] = samples[i].dudy;
    h[23] = samples[i].dvdx;
    h[24] = samples[i].dvdy;
    for (int c = 0; c < 3; ++c) {
      h[25 + c] = samples[i].dPdu[c];
      h[28 + c] = samples[i].dPdv[c];
    }
    h[31] = float(samples[i].raytype);
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 4; ++c) {
        h[32 + r * 4 + c] = samples[i].world_to_object[r][c];
        h[44 + r * 4 + c] = samples[i].world_to_camera[r][c];
      }
    }
  }

  const size_t hit_bytes = hit_pack.size() * sizeof(float);
  const size_t out_bytes = size_t(count) * size_t(lanes) * sizeof(float);
  const size_t param_bytes = params_bytes ? params_size : 0;
  std::vector<char> empty_params(param_bytes ? 0 : sizeof(uint32_t), 0);
  const void* param_src = param_bytes ? params_bytes : empty_params.data();
  const size_t param_len = param_bytes ? param_bytes : empty_params.size();

  id<MTLBuffer> hit_buf = [dev newBufferWithBytes:hit_pack.data()
                                           length:hit_bytes
                                          options:MTLResourceStorageModeShared];
  id<MTLBuffer> param_buf = [dev newBufferWithBytes:param_src
                                             length:param_len
                                            options:MTLResourceStorageModeShared];
  id<MTLBuffer> out_buf = [dev newBufferWithLength:out_bytes
                                           options:MTLResourceStorageModeShared];
  uint packed_count = uint(count);
  id<MTLBuffer> meta_buf = [dev newBufferWithBytes:&packed_count
                                            length:sizeof(packed_count)
                                           options:MTLResourceStorageModeShared];
  id<MTLBuffer> print_ring_buf = make_osl_print_ring(dev);
  if (!hit_buf || !param_buf || !out_buf || !meta_buf || !print_ring_buf)
    return fail("osl pattern probe: buffer creation failed");

  std::vector<id<MTLTexture>> textures;
  textures.reserve(program.textures.size());
  for (const GpuOslTexture& image : program.textures) {
    const bool is_3d = image.kind == 1;
    const int depth = is_3d ? image.depth : 1;
    if (image.width <= 0 || image.height <= 0 || depth <= 0)
      return fail("osl pattern probe: texture has an empty extent");
    if (is_3d && depth <= 1)
      return fail("osl pattern probe: 3D texture needs depth > 1");
    const size_t pixels =
        size_t(image.width) * size_t(image.height) * size_t(depth);
    if (image.rgba.size() < pixels * 4)
      return fail("osl pattern probe: texture data is smaller than its extent");
    MTLTextureDescriptor* td = [MTLTextureDescriptor new];
    td.pixelFormat = MTLPixelFormatRGBA32Float;
    td.textureType = is_3d ? MTLTextureType3D : MTLTextureType2D;
    td.width = NSUInteger(image.width);
    td.height = NSUInteger(image.height);
    td.depth = NSUInteger(depth);
    td.usage = MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModeShared;
    id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
    if (!tex) return fail("osl pattern probe: texture allocation failed");
    const size_t row_bytes = size_t(image.width) * 4 * sizeof(float);
    if (is_3d) {
      const size_t slice_bytes = row_bytes * size_t(image.height);
      [tex replaceRegion:MTLRegionMake3D(0, 0, 0, NSUInteger(image.width),
                                         NSUInteger(image.height),
                                         NSUInteger(depth))
             mipmapLevel:0
                   slice:0
               withBytes:image.rgba.data()
             bytesPerRow:row_bytes
           bytesPerImage:slice_bytes];
    } else {
      [tex replaceRegion:MTLRegionMake2D(0, 0, NSUInteger(image.width),
                                         NSUInteger(image.height))
             mipmapLevel:0
               withBytes:image.rgba.data()
             bytesPerRow:row_bytes];
    }
    textures.push_back(tex);
  }

  const auto t_d0 = std::chrono::steady_clock::now();
  id<MTLCommandQueue> queue = [dev newCommandQueue];
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
  [enc setComputePipelineState:pso];
  [enc setBuffer:param_buf offset:0 atIndex:0];
  [enc setBuffer:hit_buf offset:0 atIndex:1];
  [enc setBuffer:out_buf offset:0 atIndex:2];
  [enc setBuffer:meta_buf offset:0 atIndex:3];
  [enc setBuffer:print_ring_buf offset:0 atIndex:4];
  for (size_t i = 0; i < textures.size(); ++i) {
    [enc setTexture:textures[i] atIndex:i];
    [enc useResource:textures[i] usage:MTLResourceUsageRead];
  }
  [enc dispatchThreads:MTLSizeMake(NSUInteger(count), 1, 1)
      threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  if (timing)
    timing->dispatch_ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t_d0)
                              .count();

  const float* host = (const float*)out_buf.contents;
  if (!host) return fail("osl pattern probe: cannot read result buffer");
  out->count = count;
  out->lanes = lanes;
  out->values.assign(host, host + size_t(count) * size_t(lanes));
  if (!read_osl_print_ring(print_ring_buf, program.print_sites, prints, err))
    return false;
  return true;
}

// ── OSL pattern transport dispatch probe (docs/design/29 §5.5)
//
// Same artifact as the direct pattern probe, but the driver calls the uniform
// `osl_link_<hash>` wrapper through a one-entry visible-function table. The
// wrapper is the transport ABI
// (`<result>(constant void*, OslHit, constant OslTextureTable*)`), so parity
// with `gpu_osl_pattern_eval` pins the function-table dispatch before a
// material can consume pattern outputs. Textured programs are refused here:
// their wrapper needs the transport's nested `OslTextureTable` argument
// buffer, which this probe does not build.

static std::string build_osl_pattern_dispatch_probe(
    const std::string& base, const std::string& token,
    const std::string& result,
    const std::vector<GpuOslPatternOutput>& outputs) {
  int lanes = 0;
  for (const GpuOslPatternOutput& output : outputs)
    lanes += output.components;
  std::string out = base;
  out += "\n// Transport dispatch probe generated at runtime by device.mm;\n";
  out += "// not part of the emitter artifact.\n";
  out += "kernel void osl_pattern_dispatch_probe_" + token + "(\n";
  out += "    constant uchar *params [[buffer(0)]],\n";
  out += "    device const float *hit_pack [[buffer(1)]],\n";
  out += "    device float *out_pack [[buffer(2)]],\n";
  out += "    device const uint *meta [[buffer(3)]],\n";
  out += "    visible_function_table<" + result +
         "(constant void *, OslHit, constant OslTextureTable *, "
         "device OslPrintRing *)> programs [[buffer(4)]],\n";
  out += "    device OslPrintRing *osl_print_ring [[buffer(5)]],\n";
  out += "    uint id [[thread_position_in_grid]]) {\n";
  out += "  if (id >= meta[0]) return;\n";
  out += "  const uint hi = id * " + std::to_string(kOslHitFloats) + "u;\n";
  out += "  OslHit h;\n";
  out += "  h.P = float3(hit_pack[hi + 0u], hit_pack[hi + 1u], hit_pack[hi + 2u]);\n";
  out += "  h.N = float3(hit_pack[hi + 3u], hit_pack[hi + 4u], hit_pack[hi + 5u]);\n";
  out += "  h.Ng = float3(hit_pack[hi + 6u], hit_pack[hi + 7u], hit_pack[hi + 8u]);\n";
  out += "  h.I = float3(hit_pack[hi + 9u], hit_pack[hi + 10u], hit_pack[hi + 11u]);\n";
  out += "  h.u = hit_pack[hi + 12u];\n";
  out += "  h.v = hit_pack[hi + 13u];\n";
  out += "  h.time = hit_pack[hi + 14u];\n";
  out += "  h.dPdx = float3(hit_pack[hi + 15u], hit_pack[hi + 16u], hit_pack[hi + 17u]);\n";
  out += "  h.dPdy = float3(hit_pack[hi + 18u], hit_pack[hi + 19u], hit_pack[hi + 20u]);\n";
  out += "  h.dudx = hit_pack[hi + 21u];\n";
  out += "  h.dudy = hit_pack[hi + 22u];\n";
  out += "  h.dvdx = hit_pack[hi + 23u];\n";
  out += "  h.dvdy = hit_pack[hi + 24u];\n";
  out += "  h.dPdu = float3(hit_pack[hi + 25u], hit_pack[hi + 26u], hit_pack[hi + 27u]);\n";
  out += "  h.dPdv = float3(hit_pack[hi + 28u], hit_pack[hi + 29u], hit_pack[hi + 30u]);\n";
  out += "  h.raytype = uint(hit_pack[hi + 31u]);\n";
  out += "  h.w2o0 = float4(hit_pack[hi + 32u], hit_pack[hi + 33u], hit_pack[hi + 34u], hit_pack[hi + 35u]);\n";
  out += "  h.w2o1 = float4(hit_pack[hi + 36u], hit_pack[hi + 37u], hit_pack[hi + 38u], hit_pack[hi + 39u]);\n";
  out += "  h.w2o2 = float4(hit_pack[hi + 40u], hit_pack[hi + 41u], hit_pack[hi + 42u], hit_pack[hi + 43u]);\n";
  out += "  h.w2c0 = float4(hit_pack[hi + 44u], hit_pack[hi + 45u], hit_pack[hi + 46u], hit_pack[hi + 47u]);\n";
  out += "  h.w2c1 = float4(hit_pack[hi + 48u], hit_pack[hi + 49u], hit_pack[hi + 50u], hit_pack[hi + 51u]);\n";
  out += "  h.w2c2 = float4(hit_pack[hi + 52u], hit_pack[hi + 53u], hit_pack[hi + 54u], hit_pack[hi + 55u]);\n";
  out += "  " + result +
         " r = programs[0](params, h, nullptr, osl_print_ring);\n";
  out += "  device float *o = out_pack + id * " +
         std::to_string(lanes) + "u;\n";
  int lane = 0;
  for (const GpuOslPatternOutput& output : outputs) {
    if (output.components == 3) {
      out += "  o[" + std::to_string(lane) + "] = r." + output.field + ".x;\n";
      out += "  o[" + std::to_string(lane + 1) + "] = r." + output.field + ".y;\n";
      out += "  o[" + std::to_string(lane + 2) + "] = r." + output.field + ".z;\n";
    } else if (output.is_int) {
      out += "  o[" + std::to_string(lane) + "] = float(r." + output.field + ");\n";
    } else {
      out += "  o[" + std::to_string(lane) + "] = r." + output.field + ";\n";
    }
    lane += output.components;
  }
  out += "}\n";
  return out;
}

bool gpu_osl_pattern_dispatch_eval(const GpuOslPatternProgram& program,
                                   const void* params_bytes, size_t params_size,
                                   const GpuOslSurfaceSample* samples,
                                   int count, GpuOslPatternResult* out,
                                   GpuOslSurfaceTiming* timing,
                                   std::string* err, GpuOslPrintResult* prints) {
  auto fail = [&](const std::string& message) -> bool {
    if (err) *err = message;
    return false;
  };
  if (count <= 0 || !samples)
    return fail("osl pattern dispatch probe: count must be positive");
  if (!out) return fail("osl pattern dispatch probe: out is null");
  if (program.source.empty() || program.entry_name.empty() ||
      program.link_entry.empty() || program.result_struct.empty() ||
      program.token.empty() || program.outputs.empty())
    return fail("osl pattern dispatch probe: incomplete emitter artifact "
                "(source/entry/link entry/result/token/outputs)");
  if (!program.textures.empty())
    return fail("osl pattern dispatch probe: textured pattern programs need "
                "the transport texture-table argument buffer (next slice)");
  int lanes = 0;
  for (const GpuOslPatternOutput& output : program.outputs) {
    if (output.field.empty() || (output.components != 1 && output.components != 3))
      return fail("osl pattern dispatch probe: malformed output reflection");
    lanes += output.components;
  }

  std::string device_error;
  id<MTLDevice> dev = current_device(&device_error);
  if (!dev)
    return fail(std::string("osl pattern dispatch probe: no Metal device") +
                (device_error.empty() ? "" : ": " + device_error));

  const std::string probe_name =
      "osl_pattern_dispatch_probe_" + program.token;
  const std::string cache_key = "pattern_dispatch:" + program.token;
  const std::string driver = build_osl_pattern_dispatch_probe(
      program.source, program.token, program.result_struct, program.outputs);

  id<MTLLibrary> library = nil;
  id<MTLComputePipelineState> pso = nil;
  bool compiled_now = false;
  {
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    const auto it = g_osl_probe_cache.find(cache_key);
    if (it != g_osl_probe_cache.end()) {
      library = it->second.library;
      pso = it->second.pso;
    }
  }
  if (!library) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    NSString* src = [NSString stringWithUTF8String:driver.c_str()];
    library = [dev newLibraryWithSource:src options:nil error:&e];
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->library_ms = ms;
    if (!library)
      return fail("osl pattern dispatch probe: failed to compile " +
                  program.link_entry + ": " + ns_error(e));
    compiled_now = true;
  }
  if (timing) timing->library_cached = !compiled_now;
  if (timing) timing->probe_kernel = probe_name;

  if (!pso) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    id<MTLFunction> fn = [library
        newFunctionWithName:[NSString stringWithUTF8String:probe_name.c_str()]];
    if (!fn)
      return fail("osl pattern dispatch probe: library has no kernel " +
                  probe_name + ": " + ns_error(e));
    id<MTLFunction> link = [library newFunctionWithName:[
        NSString stringWithUTF8String:program.link_entry.c_str()]];
    if (!link)
      return fail("osl pattern dispatch probe: library has no link entry " +
                  program.link_entry + ": " + ns_error(e));
    // The link wrapper calls the typed `[[visible]]` entry inside the same
    // library; Metal resolves that call as a visible-function reference, so
    // both must be linked even though only the wrapper is in the table.
    id<MTLFunction> typed = [library newFunctionWithName:[
        NSString stringWithUTF8String:program.entry_name.c_str()]];
    if (!typed)
      return fail("osl pattern dispatch probe: library has no typed entry " +
                  program.entry_name + ": " + ns_error(e));
    MTLComputePipelineDescriptor* desc = [MTLComputePipelineDescriptor new];
    desc.computeFunction = fn;
    MTLLinkedFunctions* links = [MTLLinkedFunctions linkedFunctions];
    links.functions = @[ typed, link ];
    desc.linkedFunctions = links;
    pso = [dev newComputePipelineStateWithDescriptor:desc
                                             options:0
                                          reflection:nil
                                               error:&e];
    if (!pso)
      return fail("osl pattern dispatch probe: pipeline " + probe_name + ": " +
                  ns_error(e));
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->pso_ms = ms;
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    g_osl_probe_cache[cache_key] = OslProbePso{library, pso};
  }

  id<MTLFunction> link = [library newFunctionWithName:[
      NSString stringWithUTF8String:program.link_entry.c_str()]];
  if (!link)
    return fail("osl pattern dispatch probe: library has no link entry " +
                program.link_entry);
  id<MTLFunctionHandle> handle = [pso functionHandleWithFunction:link];
  if (!handle)
    return fail("osl pattern dispatch probe: no function handle for " +
                program.link_entry);
  MTLVisibleFunctionTableDescriptor* table_desc =
      [MTLVisibleFunctionTableDescriptor new];
  table_desc.functionCount = 1;
  id<MTLVisibleFunctionTable> table =
      [pso newVisibleFunctionTableWithDescriptor:table_desc];
  if (!table)
    return fail("osl pattern dispatch probe: could not create the "
                "visible-function table");
  [table setFunction:handle atIndex:0];

  std::vector<float> hit_pack(size_t(count) * kOslHitFloats);
  for (int i = 0; i < count; ++i) {
    float* h = hit_pack.data() + size_t(i) * kOslHitFloats;
    for (int c = 0; c < 3; ++c) {
      h[c] = samples[i].P[c];
      h[3 + c] = samples[i].N[c];
      h[6 + c] = samples[i].Ng[c];
      h[9 + c] = samples[i].I[c];
    }
    h[12] = samples[i].u;
    h[13] = samples[i].v;
    h[14] = samples[i].time;
    for (int c = 0; c < 3; ++c) {
      h[15 + c] = samples[i].dPdx[c];
      h[18 + c] = samples[i].dPdy[c];
    }
    h[21] = samples[i].dudx;
    h[22] = samples[i].dudy;
    h[23] = samples[i].dvdx;
    h[24] = samples[i].dvdy;
    for (int c = 0; c < 3; ++c) {
      h[25 + c] = samples[i].dPdu[c];
      h[28 + c] = samples[i].dPdv[c];
    }
    h[31] = float(samples[i].raytype);
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 4; ++c) {
        h[32 + r * 4 + c] = samples[i].world_to_object[r][c];
        h[44 + r * 4 + c] = samples[i].world_to_camera[r][c];
      }
    }
  }

  const size_t hit_bytes = hit_pack.size() * sizeof(float);
  const size_t out_bytes = size_t(count) * size_t(lanes) * sizeof(float);
  const size_t param_bytes = params_bytes ? params_size : 0;
  std::vector<char> empty_params(param_bytes ? 0 : sizeof(uint32_t), 0);
  const void* param_src = param_bytes ? params_bytes : empty_params.data();
  const size_t param_len = param_bytes ? param_bytes : empty_params.size();

  id<MTLBuffer> hit_buf = [dev newBufferWithBytes:hit_pack.data()
                                           length:hit_bytes
                                          options:MTLResourceStorageModeShared];
  id<MTLBuffer> param_buf = [dev newBufferWithBytes:param_src
                                             length:param_len
                                            options:MTLResourceStorageModeShared];
  id<MTLBuffer> out_buf = [dev newBufferWithLength:out_bytes
                                           options:MTLResourceStorageModeShared];
  uint packed_count = uint(count);
  id<MTLBuffer> meta_buf = [dev newBufferWithBytes:&packed_count
                                            length:sizeof(packed_count)
                                           options:MTLResourceStorageModeShared];
  id<MTLBuffer> print_ring_buf = make_osl_print_ring(dev);
  if (!hit_buf || !param_buf || !out_buf || !meta_buf || !print_ring_buf)
    return fail("osl pattern dispatch probe: buffer creation failed");

  const auto t_d0 = std::chrono::steady_clock::now();
  id<MTLCommandQueue> queue = [dev newCommandQueue];
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
  [enc setComputePipelineState:pso];
  [enc setBuffer:param_buf offset:0 atIndex:0];
  [enc setBuffer:hit_buf offset:0 atIndex:1];
  [enc setBuffer:out_buf offset:0 atIndex:2];
  [enc setBuffer:meta_buf offset:0 atIndex:3];
  [enc setVisibleFunctionTable:table atBufferIndex:4];
  [enc setBuffer:print_ring_buf offset:0 atIndex:5];
  [enc dispatchThreads:MTLSizeMake(NSUInteger(count), 1, 1)
      threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  if (timing)
    timing->dispatch_ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t_d0)
                              .count();

  const float* host = (const float*)out_buf.contents;
  if (!host)
    return fail("osl pattern dispatch probe: cannot read result buffer");
  out->count = count;
  out->lanes = lanes;
  out->values.assign(host, host + size_t(count) * size_t(lanes));
  if (!read_osl_print_ring(print_ring_buf, program.print_sites, prints, err))
    return false;
  return true;
}

// ── OSL closure Stage B probe (docs/design/29 §5.2, docs/design/29-osl-gpu-compiler.md O5)
//
// The closure entry writes its packet to a `device` buffer. The driver is
// generated outside the emitter artifact, like the Stage A probe. `OslHit`
// packing is shared with the surface probe (56 floats; the trailing 24 are
// the O2 world→object/world→camera affine rows). The packet size is the
// shared `tetopath/osl_closure.h` contract (`kOslClosurePacketBytes`).

static std::string build_osl_closure_probe(
    const std::string& base, const std::string& token,
    const std::string& params, const std::string& entry,
    const std::vector<GpuOslTexture>& textures) {
  std::string out = base;
  out += "\n// Probe driver generated at runtime by device.mm (shader_gpu.h);\n";
  out += "// not part of the emitter artifact.\n";
  out += "kernel void osl_closure_probe_" + token + "(\n";
  out += "    constant const " + params + " &params [[buffer(0)]],\n";
  out += "    device const float *hit_pack [[buffer(1)]],\n";
  out += "    device OslClosurePacket *out_pack [[buffer(2)]],\n";
  out += "    device const uint *meta [[buffer(3)]],\n";
  out += "    device OslPrintRing *osl_print_ring [[buffer(4)]],\n";
  std::string entry_args;
  for (size_t i = 0; i < textures.size(); ++i) {
    const std::string type =
        textures[i].kind == 1 ? "texture3d<float>" : "texture2d<float>";
    out += "    " + type + " osl_tex" + std::to_string(i) + " [[texture(" +
           std::to_string(i) + ")]],\n";
    entry_args += ", osl_tex" + std::to_string(i);
  }
  out += "    uint id [[thread_position_in_grid]]) {\n";
  out += "  if (id >= meta[0]) return;\n";
  out += "  const uint hi = id * " + std::to_string(kOslHitFloats) + "u;\n";
  out += "  OslHit h;\n";
  out += "  h.P = float3(hit_pack[hi + 0u], hit_pack[hi + 1u], hit_pack[hi + 2u]);\n";
  out += "  h.N = float3(hit_pack[hi + 3u], hit_pack[hi + 4u], hit_pack[hi + 5u]);\n";
  out += "  h.Ng = float3(hit_pack[hi + 6u], hit_pack[hi + 7u], hit_pack[hi + 8u]);\n";
  out += "  h.I = float3(hit_pack[hi + 9u], hit_pack[hi + 10u], hit_pack[hi + 11u]);\n";
  out += "  h.u = hit_pack[hi + 12u];\n";
  out += "  h.v = hit_pack[hi + 13u];\n";
  out += "  h.time = hit_pack[hi + 14u];\n";
  out += "  h.dPdx = float3(hit_pack[hi + 15u], hit_pack[hi + 16u], hit_pack[hi + 17u]);\n";
  out += "  h.dPdy = float3(hit_pack[hi + 18u], hit_pack[hi + 19u], hit_pack[hi + 20u]);\n";
  out += "  h.dudx = hit_pack[hi + 21u];\n";
  out += "  h.dudy = hit_pack[hi + 22u];\n";
  out += "  h.dvdx = hit_pack[hi + 23u];\n";
  out += "  h.dvdy = hit_pack[hi + 24u];\n";
  out += "  h.dPdu = float3(hit_pack[hi + 25u], hit_pack[hi + 26u], hit_pack[hi + 27u]);\n";
  out += "  h.dPdv = float3(hit_pack[hi + 28u], hit_pack[hi + 29u], hit_pack[hi + 30u]);\n";
  out += "  h.raytype = uint(hit_pack[hi + 31u]);\n";
  out += "  h.w2o0 = float4(hit_pack[hi + 32u], hit_pack[hi + 33u], hit_pack[hi + 34u], hit_pack[hi + 35u]);\n";
  out += "  h.w2o1 = float4(hit_pack[hi + 36u], hit_pack[hi + 37u], hit_pack[hi + 38u], hit_pack[hi + 39u]);\n";
  out += "  h.w2o2 = float4(hit_pack[hi + 40u], hit_pack[hi + 41u], hit_pack[hi + 42u], hit_pack[hi + 43u]);\n";
  out += "  h.w2c0 = float4(hit_pack[hi + 44u], hit_pack[hi + 45u], hit_pack[hi + 46u], hit_pack[hi + 47u]);\n";
  out += "  h.w2c1 = float4(hit_pack[hi + 48u], hit_pack[hi + 49u], hit_pack[hi + 50u], hit_pack[hi + 51u]);\n";
  out += "  h.w2c2 = float4(hit_pack[hi + 52u], hit_pack[hi + 53u], hit_pack[hi + 54u], hit_pack[hi + 55u]);\n";
  out += "  " + entry + "(params, h, &out_pack[id]" + entry_args +
         ", osl_print_ring);\n";
  out += "}\n";
  return out;
}

bool gpu_osl_closure_eval(const GpuOslSurfaceProgram& program,
                          const void* params_bytes, size_t params_size,
                          const GpuOslSurfaceSample* samples, int count,
                          GpuOslClosurePacketValues* out,
                          GpuOslSurfaceTiming* timing, std::string* err,
                          GpuOslPrintResult* prints) {
  auto fail = [&](const std::string& message) -> bool {
    if (err) *err = message;
    return false;
  };
  if (count <= 0 || !samples) return fail("osl closure probe: count must be positive");
  if (!out) return fail("osl closure probe: out is null");
  if (program.source.empty() || program.entry_name.empty() ||
      program.params_struct.empty() || program.token.empty())
    return fail("osl closure probe: incomplete emitter artifact");

  std::string device_error;
  id<MTLDevice> dev = current_device(&device_error);
  if (!dev)
    return fail(std::string("osl closure probe: no Metal device") +
                (device_error.empty() ? "" : ": " + device_error));

  const std::string probe_name = "osl_closure_probe_" + program.token;
  const std::string cache_key = "closure:" + program.token;
  const std::string driver = build_osl_closure_probe(
      program.source, program.token, program.params_struct, program.entry_name,
      program.textures);

  id<MTLLibrary> library = nil;
  id<MTLComputePipelineState> pso = nil;
  bool compiled_now = false;
  {
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    const auto it = g_osl_probe_cache.find(cache_key);
    if (it != g_osl_probe_cache.end()) {
      library = it->second.library;
      pso = it->second.pso;
    }
  }
  if (!library) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    NSString* src = [NSString stringWithUTF8String:driver.c_str()];
    library = [dev newLibraryWithSource:src options:nil error:&e];
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->library_ms = ms;
    if (!library)
      return fail("osl closure probe: failed to compile " + program.entry_name +
                  ": " + ns_error(e));
    compiled_now = true;
  }
  if (timing) timing->library_cached = !compiled_now;
  if (timing) timing->probe_kernel = probe_name;

  if (!pso) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    id<MTLFunction> fn = [library
        newFunctionWithName:[NSString stringWithUTF8String:probe_name.c_str()]];
    if (!fn)
      return fail("osl closure probe: library has no kernel " + probe_name +
                  ": " + ns_error(e));
    id<MTLFunction> entry = [library newFunctionWithName:[
        NSString stringWithUTF8String:program.entry_name.c_str()]];
    if (!entry)
      return fail("osl closure probe: library has no entry " +
                  program.entry_name + ": " + ns_error(e));
    MTLComputePipelineDescriptor* desc = [MTLComputePipelineDescriptor new];
    desc.computeFunction = fn;
    MTLLinkedFunctions* links = [MTLLinkedFunctions linkedFunctions];
    links.functions = @[ entry ];
    desc.linkedFunctions = links;
    pso = [dev newComputePipelineStateWithDescriptor:desc
                                             options:0
                                          reflection:nil
                                               error:&e];
    if (!pso)
      return fail("osl closure probe: pipeline " + probe_name + ": " +
                  ns_error(e));
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->pso_ms = ms;
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    g_osl_probe_cache[cache_key] = OslProbePso{library, pso};
  }

  std::vector<float> hit_pack(size_t(count) * kOslHitFloats);
  for (int i = 0; i < count; ++i) {
    float* h = hit_pack.data() + size_t(i) * kOslHitFloats;
    for (int c = 0; c < 3; ++c) {
      h[c] = samples[i].P[c];
      h[3 + c] = samples[i].N[c];
      h[6 + c] = samples[i].Ng[c];
      h[9 + c] = samples[i].I[c];
    }
    h[12] = samples[i].u;
    h[13] = samples[i].v;
    h[14] = samples[i].time;
    for (int c = 0; c < 3; ++c) {
      h[15 + c] = samples[i].dPdx[c];
      h[18 + c] = samples[i].dPdy[c];
    }
    h[21] = samples[i].dudx;
    h[22] = samples[i].dudy;
    h[23] = samples[i].dvdx;
    h[24] = samples[i].dvdy;
    for (int c = 0; c < 3; ++c) {
      h[25 + c] = samples[i].dPdu[c];
      h[28 + c] = samples[i].dPdv[c];
    }
    h[31] = float(samples[i].raytype);
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 4; ++c) {
        h[32 + r * 4 + c] = samples[i].world_to_object[r][c];
        h[44 + r * 4 + c] = samples[i].world_to_camera[r][c];
      }
    }
  }

  const size_t hit_bytes = hit_pack.size() * sizeof(float);
  const size_t out_bytes = size_t(count) * kOslClosurePacketBytes;
  const size_t param_bytes = params_bytes ? params_size : 0;
  std::vector<char> empty_params(param_bytes ? 0 : sizeof(uint32_t), 0);
  const void* param_src = param_bytes ? params_bytes : empty_params.data();
  const size_t param_len = param_bytes ? param_bytes : empty_params.size();

  id<MTLBuffer> hit_buf = [dev newBufferWithBytes:hit_pack.data()
                                           length:hit_bytes
                                          options:MTLResourceStorageModeShared];
  id<MTLBuffer> param_buf = [dev newBufferWithBytes:param_src
                                             length:param_len
                                            options:MTLResourceStorageModeShared];
  id<MTLBuffer> out_buf = [dev newBufferWithLength:out_bytes
                                           options:MTLResourceStorageModeShared];
  uint packed_count = uint(count);
  id<MTLBuffer> meta_buf = [dev newBufferWithBytes:&packed_count
                                            length:sizeof(packed_count)
                                           options:MTLResourceStorageModeShared];
  id<MTLBuffer> print_ring_buf = make_osl_print_ring(dev);
  if (!hit_buf || !param_buf || !out_buf || !meta_buf || !print_ring_buf)
    return fail("osl closure probe: buffer creation failed");

  std::vector<id<MTLTexture>> textures;
  textures.reserve(program.textures.size());
  for (const GpuOslTexture& image : program.textures) {
    const bool is_3d = image.kind == 1;
    const int depth = is_3d ? image.depth : 1;
    if (image.width <= 0 || image.height <= 0 || depth <= 0)
      return fail("osl closure probe: texture has an empty extent");
    if (is_3d && depth <= 1)
      return fail("osl closure probe: 3D texture needs depth > 1");
    const size_t pixels =
        size_t(image.width) * size_t(image.height) * size_t(depth);
    if (image.rgba.size() < pixels * 4)
      return fail("osl closure probe: texture data is smaller than its extent");
    MTLTextureDescriptor* td = [MTLTextureDescriptor new];
    td.pixelFormat = MTLPixelFormatRGBA32Float;
    td.textureType = is_3d ? MTLTextureType3D : MTLTextureType2D;
    td.width = NSUInteger(image.width);
    td.height = NSUInteger(image.height);
    td.depth = NSUInteger(depth);
    td.usage = MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModeShared;
    id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
    if (!tex) return fail("osl closure probe: texture allocation failed");
    const size_t row_bytes = size_t(image.width) * 4 * sizeof(float);
    if (is_3d) {
      const size_t slice_bytes = row_bytes * size_t(image.height);
      [tex replaceRegion:MTLRegionMake3D(0, 0, 0, NSUInteger(image.width),
                                         NSUInteger(image.height),
                                         NSUInteger(depth))
             mipmapLevel:0
                   slice:0
               withBytes:image.rgba.data()
             bytesPerRow:row_bytes
           bytesPerImage:slice_bytes];
    } else {
      [tex replaceRegion:MTLRegionMake2D(0, 0, NSUInteger(image.width),
                                         NSUInteger(image.height))
             mipmapLevel:0
               withBytes:image.rgba.data()
             bytesPerRow:row_bytes];
    }
    textures.push_back(tex);
  }

  const auto t_d0 = std::chrono::steady_clock::now();
  id<MTLCommandQueue> queue = [dev newCommandQueue];
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
  [enc setComputePipelineState:pso];
  [enc setBuffer:param_buf offset:0 atIndex:0];
  [enc setBuffer:hit_buf offset:0 atIndex:1];
  [enc setBuffer:out_buf offset:0 atIndex:2];
  [enc setBuffer:meta_buf offset:0 atIndex:3];
  [enc setBuffer:print_ring_buf offset:0 atIndex:4];
  for (size_t i = 0; i < textures.size(); ++i) {
    [enc setTexture:textures[i] atIndex:i];
    [enc useResource:textures[i] usage:MTLResourceUsageRead];
  }
  [enc dispatchThreads:MTLSizeMake(NSUInteger(count), 1, 1)
      threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  if (timing)
    timing->dispatch_ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t_d0)
                              .count();

  const void* host = out_buf.contents;
  if (!host) return fail("osl closure probe: cannot read result buffer");
  std::memcpy(out, host, out_bytes);
  if (!read_osl_print_ring(print_ring_buf, program.print_sites, prints, err))
    return false;
  return true;
}

// ── OSL closure Stage B transport dispatch probe (docs/design/29 §5.5) ─────
//
// Same artifact and packet as the direct probe above, but the driver calls the
// uniform `osl_link_<hash>` wrapper through a one-entry visible-function
// table. The link wrapper is the exact transport ABI
// (`void(constant void*, OslHit, device OslClosurePacket*,
// constant OslTextureTable*)`), so parity with `gpu_osl_closure_eval` pins the
// function-table dispatch before the integrator lands.

static std::string build_osl_closure_dispatch_probe(
    const std::string& base, const std::string& token) {
  std::string out = base;
  out += "\n// Transport dispatch probe generated at runtime by device.mm;\n";
  out += "// not part of the emitter artifact.\n";
  out += "kernel void osl_closure_dispatch_probe_" + token + "(\n";
  out += "    constant uchar *params [[buffer(0)]],\n";
  out += "    device const float *hit_pack [[buffer(1)]],\n";
  out += "    device OslClosurePacket *out_pack [[buffer(2)]],\n";
  out += "    device const uint *meta [[buffer(3)]],\n";
  out += "    visible_function_table<void(constant void *, OslHit, "
         "device OslClosurePacket *, constant OslTextureTable *, "
         "device OslPrintRing *)> programs [[buffer(4)]],\n";
  out += "    device OslPrintRing *osl_print_ring [[buffer(5)]],\n";
  out += "    uint id [[thread_position_in_grid]]) {\n";
  out += "  if (id >= meta[0]) return;\n";
  out += "  const uint hi = id * " + std::to_string(kOslHitFloats) + "u;\n";
  out += "  OslHit h;\n";
  out += "  h.P = float3(hit_pack[hi + 0u], hit_pack[hi + 1u], hit_pack[hi + 2u]);\n";
  out += "  h.N = float3(hit_pack[hi + 3u], hit_pack[hi + 4u], hit_pack[hi + 5u]);\n";
  out += "  h.Ng = float3(hit_pack[hi + 6u], hit_pack[hi + 7u], hit_pack[hi + 8u]);\n";
  out += "  h.I = float3(hit_pack[hi + 9u], hit_pack[hi + 10u], hit_pack[hi + 11u]);\n";
  out += "  h.u = hit_pack[hi + 12u];\n";
  out += "  h.v = hit_pack[hi + 13u];\n";
  out += "  h.time = hit_pack[hi + 14u];\n";
  out += "  h.dPdx = float3(hit_pack[hi + 15u], hit_pack[hi + 16u], hit_pack[hi + 17u]);\n";
  out += "  h.dPdy = float3(hit_pack[hi + 18u], hit_pack[hi + 19u], hit_pack[hi + 20u]);\n";
  out += "  h.dudx = hit_pack[hi + 21u];\n";
  out += "  h.dudy = hit_pack[hi + 22u];\n";
  out += "  h.dvdx = hit_pack[hi + 23u];\n";
  out += "  h.dvdy = hit_pack[hi + 24u];\n";
  out += "  h.dPdu = float3(hit_pack[hi + 25u], hit_pack[hi + 26u], hit_pack[hi + 27u]);\n";
  out += "  h.dPdv = float3(hit_pack[hi + 28u], hit_pack[hi + 29u], hit_pack[hi + 30u]);\n";
  out += "  h.raytype = uint(hit_pack[hi + 31u]);\n";
  out += "  h.w2o0 = float4(hit_pack[hi + 32u], hit_pack[hi + 33u], hit_pack[hi + 34u], hit_pack[hi + 35u]);\n";
  out += "  h.w2o1 = float4(hit_pack[hi + 36u], hit_pack[hi + 37u], hit_pack[hi + 38u], hit_pack[hi + 39u]);\n";
  out += "  h.w2o2 = float4(hit_pack[hi + 40u], hit_pack[hi + 41u], hit_pack[hi + 42u], hit_pack[hi + 43u]);\n";
  out += "  h.w2c0 = float4(hit_pack[hi + 44u], hit_pack[hi + 45u], hit_pack[hi + 46u], hit_pack[hi + 47u]);\n";
  out += "  h.w2c1 = float4(hit_pack[hi + 48u], hit_pack[hi + 49u], hit_pack[hi + 50u], hit_pack[hi + 51u]);\n";
  out += "  h.w2c2 = float4(hit_pack[hi + 52u], hit_pack[hi + 53u], hit_pack[hi + 54u], hit_pack[hi + 55u]);\n";
  out += "  programs[0](params, h, &out_pack[id], nullptr, osl_print_ring);\n";
  out += "}\n";
  return out;
}

bool gpu_osl_closure_dispatch_eval(
    const GpuOslSurfaceProgram& program, const void* params_bytes,
    size_t params_size, const GpuOslSurfaceSample* samples, int count,
    GpuOslClosurePacketValues* out, GpuOslSurfaceTiming* timing,
    std::string* err, GpuOslPrintResult* prints) {
  auto fail = [&](const std::string& message) -> bool {
    if (err) *err = message;
    return false;
  };
  if (count <= 0 || !samples)
    return fail("osl closure dispatch probe: count must be positive");
  if (!out) return fail("osl closure dispatch probe: out is null");
  if (program.source.empty() || program.entry_name.empty() ||
      program.link_entry.empty() || program.token.empty())
    return fail("osl closure dispatch probe: incomplete emitter artifact "
                "(source/entry/link entry/token)");
  if (!program.textures.empty())
    return fail("osl closure dispatch probe: textured closure programs need "
                "the transport texture-table argument buffer (next slice)");

  std::string device_error;
  id<MTLDevice> dev = current_device(&device_error);
  if (!dev)
    return fail(std::string("osl closure dispatch probe: no Metal device") +
                (device_error.empty() ? "" : ": " + device_error));

  const std::string probe_name = "osl_closure_dispatch_probe_" + program.token;
  const std::string cache_key = "closure_dispatch:" + program.token;
  const std::string driver =
      build_osl_closure_dispatch_probe(program.source, program.token);

  id<MTLLibrary> library = nil;
  id<MTLComputePipelineState> pso = nil;
  bool compiled_now = false;
  {
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    const auto it = g_osl_probe_cache.find(cache_key);
    if (it != g_osl_probe_cache.end()) {
      library = it->second.library;
      pso = it->second.pso;
    }
  }
  if (!library) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    NSString* src = [NSString stringWithUTF8String:driver.c_str()];
    library = [dev newLibraryWithSource:src options:nil error:&e];
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->library_ms = ms;
    if (!library)
      return fail("osl closure dispatch probe: failed to compile " +
                  program.link_entry + ": " + ns_error(e));
    compiled_now = true;
  }
  if (timing) timing->library_cached = !compiled_now;
  if (timing) timing->probe_kernel = probe_name;

  if (!pso) {
    const auto t0 = std::chrono::steady_clock::now();
    NSError* e = nil;
    id<MTLFunction> fn = [library
        newFunctionWithName:[NSString stringWithUTF8String:probe_name.c_str()]];
    if (!fn)
      return fail("osl closure dispatch probe: library has no kernel " +
                  probe_name + ": " + ns_error(e));
    id<MTLFunction> link = [library newFunctionWithName:[
        NSString stringWithUTF8String:program.link_entry.c_str()]];
    if (!link)
      return fail("osl closure dispatch probe: library has no link entry " +
                  program.link_entry + ": " + ns_error(e));
    // The link wrapper calls the typed `[[visible]]` entry inside the same
    // library; Metal resolves that call as a visible-function reference, so
    // both must be linked even though only the wrapper is in the table.
    id<MTLFunction> typed = [library newFunctionWithName:[
        NSString stringWithUTF8String:program.entry_name.c_str()]];
    if (!typed)
      return fail("osl closure dispatch probe: library has no typed entry " +
                  program.entry_name + ": " + ns_error(e));
    MTLComputePipelineDescriptor* desc = [MTLComputePipelineDescriptor new];
    desc.computeFunction = fn;
    MTLLinkedFunctions* links = [MTLLinkedFunctions linkedFunctions];
    links.functions = @[ typed, link ];
    desc.linkedFunctions = links;
    pso = [dev newComputePipelineStateWithDescriptor:desc
                                             options:0
                                          reflection:nil
                                               error:&e];
    if (!pso)
      return fail("osl closure dispatch probe: pipeline " + probe_name + ": " +
                  ns_error(e));
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (timing) timing->pso_ms = ms;
    std::lock_guard<std::mutex> lock(g_osl_probe_mutex);
    g_osl_probe_cache[cache_key] = OslProbePso{library, pso};
  }

  id<MTLFunction> link = [library newFunctionWithName:[
      NSString stringWithUTF8String:program.link_entry.c_str()]];
  if (!link)
    return fail("osl closure dispatch probe: library has no link entry " +
                program.link_entry);
  id<MTLFunctionHandle> handle = [pso functionHandleWithFunction:link];
  if (!handle)
    return fail("osl closure dispatch probe: no function handle for " +
                program.link_entry);
  MTLVisibleFunctionTableDescriptor* table_desc =
      [MTLVisibleFunctionTableDescriptor new];
  table_desc.functionCount = 1;
  id<MTLVisibleFunctionTable> table =
      [pso newVisibleFunctionTableWithDescriptor:table_desc];
  if (!table)
    return fail("osl closure dispatch probe: could not create the "
                "visible-function table");
  [table setFunction:handle atIndex:0];

  std::vector<float> hit_pack(size_t(count) * kOslHitFloats);
  for (int i = 0; i < count; ++i) {
    float* h = hit_pack.data() + size_t(i) * kOslHitFloats;
    for (int c = 0; c < 3; ++c) {
      h[c] = samples[i].P[c];
      h[3 + c] = samples[i].N[c];
      h[6 + c] = samples[i].Ng[c];
      h[9 + c] = samples[i].I[c];
    }
    h[12] = samples[i].u;
    h[13] = samples[i].v;
    h[14] = samples[i].time;
    for (int c = 0; c < 3; ++c) {
      h[15 + c] = samples[i].dPdx[c];
      h[18 + c] = samples[i].dPdy[c];
    }
    h[21] = samples[i].dudx;
    h[22] = samples[i].dudy;
    h[23] = samples[i].dvdx;
    h[24] = samples[i].dvdy;
    for (int c = 0; c < 3; ++c) {
      h[25 + c] = samples[i].dPdu[c];
      h[28 + c] = samples[i].dPdv[c];
    }
    h[31] = float(samples[i].raytype);
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 4; ++c) {
        h[32 + r * 4 + c] = samples[i].world_to_object[r][c];
        h[44 + r * 4 + c] = samples[i].world_to_camera[r][c];
      }
    }
  }

  const size_t hit_bytes = hit_pack.size() * sizeof(float);
  const size_t out_bytes = size_t(count) * kOslClosurePacketBytes;
  const size_t param_bytes = params_bytes ? params_size : 0;
  std::vector<char> empty_params(param_bytes ? 0 : sizeof(uint32_t), 0);
  const void* param_src = param_bytes ? params_bytes : empty_params.data();
  const size_t param_len = param_bytes ? param_bytes : empty_params.size();

  id<MTLBuffer> hit_buf = [dev newBufferWithBytes:hit_pack.data()
                                           length:hit_bytes
                                          options:MTLResourceStorageModeShared];
  id<MTLBuffer> param_buf = [dev newBufferWithBytes:param_src
                                             length:param_len
                                            options:MTLResourceStorageModeShared];
  id<MTLBuffer> out_buf = [dev newBufferWithLength:out_bytes
                                           options:MTLResourceStorageModeShared];
  uint packed_count = uint(count);
  id<MTLBuffer> meta_buf = [dev newBufferWithBytes:&packed_count
                                            length:sizeof(packed_count)
                                           options:MTLResourceStorageModeShared];
  id<MTLBuffer> print_ring_buf = make_osl_print_ring(dev);
  if (!hit_buf || !param_buf || !out_buf || !meta_buf || !print_ring_buf)
    return fail("osl closure dispatch probe: buffer creation failed");

  const auto t_d0 = std::chrono::steady_clock::now();
  id<MTLCommandQueue> queue = [dev newCommandQueue];
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
  [enc setComputePipelineState:pso];
  [enc setBuffer:param_buf offset:0 atIndex:0];
  [enc setBuffer:hit_buf offset:0 atIndex:1];
  [enc setBuffer:out_buf offset:0 atIndex:2];
  [enc setBuffer:meta_buf offset:0 atIndex:3];
  [enc setVisibleFunctionTable:table atBufferIndex:4];
  [enc setBuffer:print_ring_buf offset:0 atIndex:5];
  [enc dispatchThreads:MTLSizeMake(NSUInteger(count), 1, 1)
      threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  if (timing)
    timing->dispatch_ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t_d0)
                              .count();

  const void* host = out_buf.contents;
  if (!host)
    return fail("osl closure dispatch probe: cannot read result buffer");
  std::memcpy(out, host, out_bytes);
  if (!read_osl_print_ring(print_ring_buf, program.print_sites, prints, err))
    return false;
  return true;
}

}  // namespace tetopath
