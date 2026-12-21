// tetopath — Phase 1 render pass: analytic sphere/planes, sun + sky lighting,
// thin-lens camera (pinhole while fStop=0), deterministic accumulation, TGA out.
#include "tetopath/render.h"

#include <chrono>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/environment.h"
#include "tetopath/mesh.h"
#include "tetopath/meshio.h"
#include "tetopath/light_table.h"
#include "tetopath/light_votes.h"
#include "tetopath/nrc.h"
#include "tetopath/osl_closure.h"
#include "tetopath/osl_program.h"
#include "tetopath/osl_sdf.h"
#include "tetopath/plan.h"
#include "tetopath/post.h"
#include "tetopath/vec.h"
#include "tetopath/volume.h"

namespace tetopath {

// Defined after the OV3 light-table helpers, which they use. Declared here so
// the camera march (inside the file's anonymous namespace) can call them
// without moving the whole transport block.
Vec3 volume_sun_scatter(const EnginePlan& d, const PlanVolume& v,
                        const VolumeField& density, const Vec3& p,
                        const Vec3& forward, double T_step, Rng& rng,
                        long long* shadow_steps);
Vec3 volume_light_scatter(const EnginePlan& d,
                          const std::vector<LightTableEntry>& light_table,
                          const PlanVolume& v, const VolumeField& density,
                          const Vec3& p, const Vec3& forward, double T_step,
                          bool lights_enabled, Rng& rng,
                          long long* shadow_steps);

namespace {

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Accept the spellings a user is likely to type for the one implemented
// transport, and reject every other mode by name. Separators and case are not
// semantic; the mode itself is.
std::string normalize_mode(std::string mode) {
  std::string out;
  for (char c : mode) {
    if (c == ' ' || c == '_' || c == '-' || c == '\t') continue;
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

// Sample the lens aperture in normalized units (x already scaled by the
// anamorphic aspect). The shape is a regular polygon blended toward a circle by
// `roundedness`; rejection keeps the area distribution uniform. The caller
// special-cases the historical circular lens so existing DOF images stay
// bit-identical.
//
// C3f adds two opt-in shaping terms. `edge` softens the rim by rejecting
// samples inside the last `edge` fraction of the radial span with a smoothstep
// weight, so the surviving density fades to zero at the boundary. `obstruction`
// blocks a centered disc (catadioptric donut bokeh); circular apertures sample
// the annulus directly so a large obstruction cannot exhaust the rejection
// budget. Zero defaults run the historical loop unchanged.
void aperture_sample(Rng& rng, double aspect, int blades, double rotation_deg,
                     double roundedness, double edge, double obstruction,
                     double* x, double* y) {
  edge = std::min(1.0, std::max(0.0, edge));
  obstruction = std::min(0.99, std::max(0.0, obstruction));
  if (blades < 3 && (edge > 0.0 || obstruction > 0.0)) {
    const double c2 = obstruction * obstruction;
    const double span = 1.0 - obstruction;
    for (int attempt = 0; attempt < 64; ++attempt) {
      const double a = rng.unit() * 2.0 * M_PI;
      const double u = rng.unit();
      const double r = std::sqrt(c2 + u * (1.0 - c2));
      if (edge > 0.0) {
        const double width = edge * span;
        const double t =
            width > 0.0
                ? std::min(1.0, std::max(0.0, (1.0 - r) / width))
                : 1.0;
        const double weight = t * t * (3.0 - 2.0 * t);
        if (rng.unit() > weight) continue;
      }
      *x = std::cos(a) * r * aspect;
      *y = std::sin(a) * r;
      return;
    }
    *x = 0.0;
    *y = 0.0;
    return;
  }
  const double rot = rotation_deg * M_PI / 180.0;
  for (int attempt = 0; attempt < 64; ++attempt) {
    const double px = rng.unit() * 2.0 - 1.0;
    const double py = rng.unit() * 2.0 - 1.0;
    double radius = 1.0;
    if (blades >= 3) {
      const double seg = 2.0 * M_PI / blades;
      double a = std::fmod(std::atan2(py, px) - rot, seg);
      if (a < 0.0) a += seg;
      const double poly =
          std::cos(M_PI / blades) / std::cos(a - M_PI / blades);
      radius = poly + (1.0 - poly) * roundedness;
    }
    const double r2 = px * px + py * py;
    if (r2 <= radius * radius) {
      const double r = std::sqrt(r2);
      if (obstruction > 0.0 && r < obstruction) continue;
      if (edge > 0.0) {
        const double radial = radius > 0.0 ? r / radius : 0.0;
        const double t =
            std::min(1.0, std::max(0.0, (1.0 - radial) / edge));
        const double weight = t * t * (3.0 - 2.0 * t);
        if (rng.unit() > weight) continue;
      }
      *x = px * aspect;
      *y = py;
      return;
    }
  }
  *x = 0.0;
  *y = 0.0;
}

bool file_readable(const std::string& path) {
  if (FILE* f = std::fopen(path.c_str(), "rb")) {
    std::fclose(f);
    return true;
  }
  return false;
}

// Object-space bounding-box diagonal. Adaptive displacement scales its
// tolerance to the mesh so a scene in millimetres and one in metres refine
// alike; a hardcoded absolute epsilon would either over- or under-tessellate.
double mesh_diagonal(const Mesh& mesh) {
  if (mesh.tris.empty()) return 0.0;
  Vec3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
  for (const Tri& t : mesh.tris) {
    for (const Vec3& v : {t.v0, t.v1, t.v2}) {
      lo.x = std::min(lo.x, v.x);
      lo.y = std::min(lo.y, v.y);
      lo.z = std::min(lo.z, v.z);
      hi.x = std::max(hi.x, v.x);
      hi.y = std::max(hi.y, v.y);
      hi.z = std::max(hi.z, v.z);
    }
  }
  return (hi - lo).len();
}

// Native safety ceiling for adaptive displacement (docs/architecture/12 §1).
// The source exposes a per-device displacement-triangle count; tetopath is not
// a device driver, so it bounds the bake with a fixed budget and reports when
// the budget (rather than the tolerance or the depth ceiling) stopped the
// refinement. The value keeps a pathological scene from exhausting memory
// while leaving ordinary cages far below it.
constexpr size_t kDisplacementTriangleBudget = 200000;

bool parse_resolution_impl(const std::string& text, int* width, int* height) {
  if (!width || !height) return false;
  size_t begin = 0, end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
  size_t x = text.find_first_of("xX\u00d7", begin);
  if (x == std::string::npos || x >= end) return false;
  const std::string left = text.substr(begin, x - begin);
  size_t right_begin = x + 1;
  // U+00D7 is two UTF-8 bytes; skip the second byte of the multiplication
  // sign so a pasted `1280 × 720` still parses.
  if (text[x] != 'x' && text[x] != 'X' && right_begin < text.size()) ++right_begin;
  const std::string right = text.substr(right_begin, end - right_begin);
  auto number = [](const std::string& s, int* out) {
    if (s.empty()) return false;
    char* stop = nullptr;
    const long v = std::strtol(s.c_str(), &stop, 10);
    if (!stop || *stop != '\0' || v <= 0 || v > 16384) return false;
    *out = int(v);
    return true;
  };
  return number(left, width) && number(right, height);
}

// Mesh placement uses the same Euler order as texture transforms. A scalar
// `rotation` is the Y-angle shorthand used by the texture nodes.
bool read_mesh_transform(const Scene& s, const Item& item, Mat3x4* xform,
                         std::string* err) {
  const Vec3 position = s.eval_vec3(item, "position", {0, 0, 0});
  const Vec3 scale = s.eval_vec3(item, "scale", {1, 1, 1});
  Vec3 degrees{0, 0, 0};
  if (s.link_into({item.id, "rotation"})) {
    degrees = s.eval_vec3(item, "rotation", {0, 0, 0});
  } else if (const Channel* c = item.find("rotation")) {
    if (c->type == Channel::kColor || c->type == Channel::kVec3) {
      degrees = c->v;
    } else if (c->type == Channel::kFloat || c->type == Channel::kPercent) {
      degrees = {0, c->f, 0};
    } else if (c->type == Channel::kInt) {
      degrees = {0, double(c->i), 0};
    } else {
      if (err)
        *err = "MeshRef '" + item.name +
               "'.rotation: expected vec3/float (degrees)";
      return false;
    }
  }
  *xform = Mat3x4::from_trs(position, degrees * (M_PI / 180.0), scale);
  if (!xform->invertible()) {
    if (err)
      *err = "MeshRef '" + item.name +
             "'.scale: transform is not invertible (zero scale)";
    return false;
  }
  return true;
}

// Compile every material's `OslShader` link into the plan table once the item
// walk has resolved all materials (docs/design/29 §8.3). Programs are deduped
// by content hash and packed parameter block; the material keeps only the
// table index. An OSL material never silently falls back to the fixed path.
std::string closure_type_list(uint32_t mask) {
  std::string names;
  for (uint32_t type = 0; type < kOslClosureTypeCount; ++type) {
    if ((mask & osl_closure_type_bit(type)) == 0) continue;
    if (!names.empty()) names += ", ";
    names += kOslClosureTypeNames[type];
  }
  return names.empty() ? "none" : names;
}

std::string closure_flag_list(uint32_t mask) {
  std::string names;
  for (uint32_t flag = 0; flag < kOslClosureFlagCount; ++flag) {
    if ((mask & (1u << flag)) == 0) continue;
    if (!names.empty()) names += ", ";
    names += kOslClosureFlagNames[flag];
  }
  return names.empty() ? "none" : names;
}

bool compile_plan_osl_programs(const Scene& scene, const std::string& base_dir,
                               EnginePlan* plan, std::string* err) {
  // Parameter values live on the OslShader item, so one item compiles once
  // even when several Material items link it.
  std::unordered_map<uint64_t, std::shared_ptr<const PlanOslProgram>> compiled;
  for (PlanMaterial& material : plan->materials) {
    if (material.osl_item == 0) continue;
    const Item* item = scene.get(material.osl_item);
    if (!item) {
      if (err) *err = "OSL material: broken OslShader item link";
      return false;
    }
    std::shared_ptr<const PlanOslProgram> program;
    const auto cached = compiled.find(material.osl_item);
    if (cached != compiled.end()) {
      program = cached->second;
    } else {
      std::string build_error;
      if (!build_osl_program(scene, *item, base_dir, &program,
                             &build_error)) {
        if (err) *err = build_error;
        return false;
      }
      // A pattern program computes values; it is not a shading description.
      // Until shader groups/connections (Tier 2) can feed those outputs into a
      // surface or closure, linking one as a Material's `osl` program is a
      // named plan error rather than a surface dispatch with the wrong ABI.
      if (program->role == "pattern") {
        if (err)
          *err = "OslShader '" + item->name +
                 "': a pattern program produces outputs but is not a "
                 "shading description; shader-group connections are not "
                 "implemented yet";
        return false;
      }
      // Stage B closure programs compile and reflect (build_osl_program). The
      // first transport slice integrates emission, holdout and thin-wall
      // transmission; anything outside that reflected set is a named plan
      // error, never a per-hit silent simplification
      // (docs/design/29-osl-gpu-compiler.md O5).
      if (program->role == "closure") {
        const uint32_t unsupported_types =
            program->closure_type_mask & ~kOslClosureTransportTypes;
        if (unsupported_types != 0) {
          if (err)
            *err = "OslShader '" + item->name +
                   "': Stage B transport cannot integrate closure type(s) '" +
                   closure_type_list(unsupported_types) +
                   "' yet; supported types are '" +
                   closure_type_list(kOslClosureTransportTypes) + "'";
          return false;
        }
        const uint32_t unsupported_flags =
            program->closure_flag_mask & ~kOslClosureTransportFlags;
        if (unsupported_flags != 0) {
          if (err)
            *err = "OslShader '" + item->name +
                   "': Stage B transport cannot integrate closure flag(s) '" +
                   closure_flag_list(unsupported_flags) +
                   "' yet; supported flags are '" +
                   closure_flag_list(kOslClosureTransportFlags) + "'";
          return false;
        }
        // B2b3/B2b4 support the delta flag: a microfacet is the `reflection()`
        // mirror and a transmission is `refraction()`, the Fresnel
        // transmission half of the same interface. A pair with one ior is
        // sampled as a dielectric Fresnel branch; mixed iors are a named
        // per-hit refusal (reason 9).
      }
      compiled.emplace(material.osl_item, program);
    }
    // A closure program is the whole shading description. The fixed material
    // extension layers are not evaluated on that path, so an authored layer is
    // a named plan error rather than a silently dropped effect. (Stage A keeps
    // them as the fallback values its slots may or may not override.)
    if (program->role == "closure" &&
        (material.transmission > 0.0 || material.sheen > 0.0 ||
         material.coat > 0.0 || material.emission_weight > 0.0)) {
      if (err)
        *err = "OslShader '" + item->name +
               "': a closure program owns the shading description; fixed "
               "material transmission/sheen/coat/emission are not applied";
      return false;
    }
    int slot = -1;
    for (size_t i = 0; i < plan->osl_programs.size(); ++i) {
      const PlanOslProgram& existing = *plan->osl_programs[i];
      if (existing.source_hash == program->source_hash &&
          existing.role == program->role &&
          existing.param_block == program->param_block &&
          existing.string_params == program->string_params) {
        slot = int(i);
        program = plan->osl_programs[i];
        break;
      }
    }
    if (slot < 0) {
      plan->osl_programs.push_back(program);
      slot = int(plan->osl_programs.size()) - 1;
    }
    material.osl = std::move(program);
    material.osl_program = slot;
    // B2b16: a closure program that can emit only thin-wall transmission has
    // no opaque lobe, so shadow rays pass it. Partial mixes keep blocking.
    material.osl_shadow_transparent =
        material.osl->role == "closure" &&
        osl_closure_thin_wall_only(material.osl->closure_type_mask,
                                   material.osl->closure_flag_mask);
  }
  return true;
}

// Load one texture's image into the plan table, deduped by authored path
// against everything already there (including an image loaded early for the
// displacement bake, whose `PlanImage.path` records where it came from).
// Sets `tex->image`; a non-image texture is a no-op success.
bool load_plan_texture_image(EnginePlan* plan, const std::string& base_dir,
                             PlanTexture* tex, std::string* err) {
  if (tex->kind != kTextureImage) return true;
  if (!tex->image_path.empty()) {
    for (size_t i = 0; i < plan->images.size(); ++i) {
      if (plan->images[i].path == tex->image_path) {
        tex->image = int(i);
        return true;
      }
    }
  }
  std::string path = tex->image_path;
  if (!file_readable(path)) {
    const std::string alt = base_dir + path;
    if (file_readable(alt)) path = alt;
  }
  PlanImage image;
  std::string image_err;
  if (!load_image(path, &image, &image_err)) {
    if (err) *err = "image load: " + image_err;
    return false;
  }
  image.path = tex->image_path;
  plan->images.push_back(std::move(image));
  tex->image = int(plan->images.size()) - 1;
  return true;
}

// Load every image referenced by a resolved material exactly once. Authored
// paths are the dedupe key; the plan's image table is what both backends
// flatten/sample.
bool load_plan_images(EnginePlan* plan, const std::string& base_dir,
                      std::string* err) {
  auto load_one = [&](PlanTexture* tex) -> bool {
    return load_plan_texture_image(plan, base_dir, tex, err);
  };
  for (auto& material : plan->materials) {
    if (!load_one(&material.texture)) return false;
    if (!load_one(&material.roughness_texture)) return false;
    if (!load_one(&material.specular_texture)) return false;
    if (!load_one(&material.bump_texture)) return false;
    if (!load_one(&material.normal_texture)) return false;
    if (!load_one(&material.coat_bump_texture)) return false;
    if (!load_one(&material.coat_normal_texture)) return false;
    if (!load_one(&material.displacement_texture)) return false;
    if (material.shader) {
      material.shader_image_slots.assign(material.shader->images.size(), -1);
      for (size_t i = 0; i < material.shader->images.size(); ++i) {
        const ShaderImageRef& ref = material.shader->images[i];
        const std::string path = ref.resolved.empty() ? ref.path : ref.resolved;
        if (path.empty()) continue;
        PlanTexture tex;
        tex.kind = kTextureImage;
        tex.image_path = path;
        if (!load_one(&tex)) return false;
        material.shader_image_slots[i] = tex.image;
      }
    }
  }
  // Environment HDRIs share the same image table; the CPU and Metal backends
  // both sample them as equirectangular maps (docs/design/27). Every aspect
  // record can name a different layer, so load each selected record.
  auto load_environment = [&](PlanEnvironment* env) -> bool {
    if (!env->hdri || env->hdri_path.empty()) return true;
    PlanTexture tex;
    tex.kind = kTextureImage;
    tex.image_path = env->hdri_path;
    if (!load_one(&tex)) return false;
    env->image = tex.image;
    return true;
  };
  for (PlanEnvironment& env : plan->environments.aspect)
    if (!load_environment(&env)) return false;
  // Compatibility mirror: keep its image index valid for legacy callers.
  if (!load_environment(&plan->environment)) return false;
  return true;
}

// TV0 (docs/design/69 §4/§6): resolve one `Volume` item into the backend-neutral
// plan. The payload is loaded here, once, exactly like images; nothing in the
// walk below needs to know a field name or a frame template. Errors are loud
// and located by item + channel.
bool resolve_plan_volume(const Scene& s, const Item& it,
                         const std::string& base_dir, int frame_index,
                         EnginePlan* d, std::string* err) {
  const std::string item_name = "Volume '" + it.name + "'";
  auto refuse = [&](const std::string& msg) {
    if (err) *err = msg;
    return false;
  };
  PlanVolume v;
  v.item_id = it.id;
  v.name = it.name;
  v.collection = s.eval_string(it, "collection", "");

  const long long frame =
      frame_index >= 0 ? static_cast<long long>(frame_index)
                       : s.eval_int(it, "frame", 1);
  if (frame < 0 || frame > 1000000)
    return refuse(item_name +
                  ": frame/--frame-index must be in 0..1000000");
  v.frame = int(frame);

  const std::string templ = s.eval_string(it, "payload", "");
  if (templ.empty())
    return refuse(item_name + ".payload: a .tpvol path is required");
  std::string relative;
  std::string path_err;
  if (!resolve_volume_frame_path(templ, v.frame, &relative, &path_err))
    return refuse(item_name + ".payload: " + path_err);
  std::string path = relative;
  if (!file_readable(path)) {
    const std::string alt = base_dir + path;
    if (file_readable(alt)) path = alt;
  }
  PlanVolumePayload payload;
  std::string load_err;
  if (!load_volume_payload(path, &payload, &load_err))
    return refuse(item_name + ".payload: " + load_err);

  auto need_finite = [&](const char* channel, double value, bool positive) {
    if (!std::isfinite(value) || (positive ? !(value > 0.0) : !(value >= 0.0))) {
      refuse(item_name + "." + channel +
             (positive ? ": expected a finite value > 0"
                       : ": expected a finite value >= 0"));
      return false;
    }
    return true;
  };
  v.extinction = s.eval_float(it, "extinction", v.extinction);
  if (!need_finite("extinction", v.extinction, false)) return false;
  v.scattering_albedo =
      s.eval_float(it, "scatteringAlbedo", v.scattering_albedo);
  if (!std::isfinite(v.scattering_albedo) || v.scattering_albedo < 0.0 ||
      v.scattering_albedo > 1.0)
    return refuse(item_name +
                  ".scatteringAlbedo: expected a finite value in 0..1");
  v.anisotropy = s.eval_float(it, "anisotropy", v.anisotropy);
  if (!std::isfinite(v.anisotropy) || v.anisotropy < -1.0 ||
      v.anisotropy > 1.0)
    return refuse(item_name + ".anisotropy: expected a finite value in -1..1");
  v.single_scatter_factor =
      s.eval_float(it, "singleScatterFactor", v.single_scatter_factor);
  if (!std::isfinite(v.single_scatter_factor) || v.single_scatter_factor < 0.0 ||
      v.single_scatter_factor > 1.0)
    return refuse(item_name +
                  ".singleScatterFactor: expected a finite value in 0..1");
  const std::string emission_mode =
      s.eval_string(it, "emissionMode", "blackbody");
  if (emission_mode != "blackbody")
    return refuse(item_name + ".emissionMode: '" + emission_mode +
                  "' is reserved; only 'blackbody' is available");
  v.temperature_t0 = s.eval_float(it, "temperatureT0", v.temperature_t0);
  v.temperature_t1 = s.eval_float(it, "temperatureT1", v.temperature_t1);
  if (!need_finite("temperatureT0", v.temperature_t0, false) ||
      !need_finite("temperatureT1", v.temperature_t1, true) ||
      !(v.temperature_t1 > v.temperature_t0))
    return refuse(item_name +
                  ": temperatureT1 must be finite and > temperatureT0");
  v.emission_scale = s.eval_float(it, "emissionScale", v.emission_scale);
  if (!need_finite("emissionScale", v.emission_scale, false)) return false;
  v.flame_gate = s.eval_bool(it, "flameGate", v.flame_gate);
  v.step_size_voxels =
      s.eval_float(it, "stepSizeVoxels", v.step_size_voxels);
  if (!need_finite("stepSizeVoxels", v.step_size_voxels, true)) return false;
  const long long max_steps = s.eval_int(it, "maxSteps", v.max_steps);
  const long long shadow_steps =
      s.eval_int(it, "shadowSteps", v.shadow_steps);
  if (max_steps < 1 || max_steps > 65536)
    return refuse(item_name + ".maxSteps: expected 1..65536");
  if (shadow_steps < 1 || shadow_steps > 65536)
    return refuse(item_name + ".shadowSteps: expected 1..65536");
  v.max_steps = int(max_steps);
  v.shadow_steps = int(shadow_steps);
  const long long seed = s.eval_int(it, "seed", 0);
  if (seed < 0 || seed > 2147483647LL)
    return refuse(item_name + ".seed: expected 0..2147483647");
  v.seed = uint64_t(seed);

  // A role may be disabled with an empty name; an active role must name a
  // center-sampled field that actually exists in the payload. Density is the
  // one indispensable role (extinction needs it in every later slice).
  auto bind_role = [&](const char* channel, const std::string& fallback,
                       int* out) -> bool {
    const std::string name = s.eval_string(it, channel, fallback);
    if (name.empty()) {
      *out = -1;
      return true;
    }
    const int index = payload.find_field(name);
    if (index < 0)
      return refuse(item_name + "." + channel + ": payload has no field '" +
                    name + "'");
    if (payload.fields[size_t(index)].sampling != kVolumeSamplingCenter)
      return refuse(item_name + "." + channel + ": field '" + name +
                    "' must use center sampling");
    *out = index;
    return true;
  };
  if (!bind_role("densityField", "density", &v.density_field) ||
      !bind_role("temperatureField", "temperature", &v.temperature_field) ||
      !bind_role("flameField", "flame", &v.flame_field))
    return false;
  if (v.density_field < 0)
    return refuse(item_name +
                  ".densityField: a density field is required by the volume");

  v.payload_source = path;
  v.payload = int(d->volume_payloads.size());
  d->volume_payloads.push_back(std::move(payload));
  d->volumes.push_back(std::move(v));
  return true;
}

// ── volume transport (docs/design/69 §7, TV1–TV3) ────────────────────────────
//
// Emission/absorption plus TV3's one-scatter estimate. The march composites
// with the surface/environment path by `L = L_volume + T_volume * L_path`.
// Stepping is a fixed jittered schedule with an exact first-step prefix, so a
// constant field telescopes to the analytic line integral for any jitter and
// step size. TV2/TV3 mirror this loop (and its RNG draw order) in MSL.
//
// Scattering has two estimators per segment: a phase-sampled environment
// direction (the phase cancels against its sampling density) and explicit
// next-event estimation for the sun and the light table. The light path uses
// the standard HG phase function, because its direction comes from the light,
// not from the phase distribution.
struct VolumeMarch {
  Vec3 radiance{0, 0, 0};
  double transmittance = 1.0;
  double depth = 0.0;        // camera distance where T first drops below 0.5
  double optical_depth = 0.0;  // integrated sigma_t along the marched segment
  double temperature = 0.0;    // density-weighted mean normalized temperature
  double flame = 0.0;          // density-weighted mean flame gate
  long long steps = 0;
  long long shadow_steps = 0;
};

namespace {

Vec3 volume_incident_radiance(const EnginePlan& d, const Vec3& dir) {
  // Indirect aspect carries no camera-background override and is the light
  // source for volume scattering. A scene that only claims the camera aspect
  // still uses its sky/ground record through the same helper.
  const int aspect = d.environments.aspect[1].selected ? 1 : 0;
  return environment_radiance(d.environments.aspect[aspect], dir, d.images);
}

double hg_cosine(double g, double u) {
  // A perfect forward/backward lobe is a delta that the inverse-CDF form cannot
  // represent. Clamp the sampling parameter; the stored value keeps its sign.
  g = std::max(-0.999999, std::min(0.999999, g));
  if (std::fabs(g) < 1.0e-3) return 2.0 * u - 1.0;
  const double sq = (1.0 - g * g) / (1.0 - g + 2.0 * g * u);
  return (1.0 + g * g - sq * sq) / (2.0 * g);
}

// Standard Henyey–Greenstein phase function: integrates to 1 over the sphere.
// The environment estimator samples this distribution, so it must not apply
// the phase again; light NEE uses this value directly.
double hg_phase(double g, double cosine) {
  g = std::max(-0.999999, std::min(0.999999, g));
  const double den = 1.0 + g * g - 2.0 * g * cosine;
  return (1.0 - g * g) /
         (4.0 * M_PI * std::max(1e-9, den * std::sqrt(den)));
}

Vec3 hg_direction(const Vec3& forward, double g, double u1, double u2) {
  const Vec3 anchor = std::fabs(forward.x) < 0.9 ? Vec3(1, 0, 0)
                                                 : Vec3(0, 1, 0);
  const Vec3 right = cross(anchor, forward).normalize();
  const Vec3 up = cross(forward, right);
  const double cos_theta = hg_cosine(g, u1);
  const double sin_theta = std::sqrt(std::max(0.0, 1.0 - cos_theta * cos_theta));
  const double phi = 2.0 * M_PI * u2;
  return (forward * cos_theta + right * (std::cos(phi) * sin_theta) +
          up * (std::sin(phi) * sin_theta))
      .normalize();
}

struct ShadowMarch {
  double transmittance = 1.0;
  long long steps = 0;
};

ShadowMarch volume_shadow_march(const EnginePlan& d, const PlanVolume& v,
                                const VolumeField& density, const Vec3& origin,
                                const Vec3& dir, double jitter, double max_t) {
  ShadowMarch out;
  Vec3 lo, hi;
  volume_field_bounds(density, &lo, &hi);
  double t0 = 0.0, t1 = 0.0;
  if (!volume_ray_box(origin, dir, lo, hi, &t0, &t1)) return out;
  t0 = std::max(0.0, t0);
  t1 = std::min(t1, max_t);
  if (!(t1 > t0)) return out;
  // Divide the clipped segment by shadowSteps: deterministic coverage even
  // when the camera and shadow step sizes differ.
  const int steps = std::max(1, std::min(v.shadow_steps, 65536));
  const double dt = std::max(1e-12, (t1 - t0) / double(steps));
  const double first = std::max(0.0, std::min(1.0, jitter)) *
                       std::min(dt, t1 - t0);
  double t = t0;
  auto step = [&](double at, double length) {
    if (!(length > 0.0) || out.steps >= steps) return;
    const Vec3 p = origin + dir * (at + 0.5 * length);
    const double sigma_t =
        std::max(0.0, double(volume_sample(density, p))) * v.extinction;
    out.transmittance *= std::exp(-sigma_t * length);
    ++out.steps;
  };
  if (first > 1e-15) {
    step(t, first);
    t += first;
  }
  while (t < t1 && out.steps < steps) {
    const double length = std::min(dt, t1 - t);
    step(t, length);
    t += length;
  }
  return out;
}

}  // namespace

VolumeMarch march_volume(const EnginePlan& d, const PlanVolume& v,
                         const Ray& ray, double max_t, double clip_near,
                         const std::vector<LightTableEntry>& light_table,
                         bool lights_enabled, Rng& rng) {
  VolumeMarch out;
  if (v.payload < 0 || size_t(v.payload) >= d.volume_payloads.size()) return out;
  const PlanVolumePayload& payload = d.volume_payloads[size_t(v.payload)];
  if (v.density_field < 0 ||
      size_t(v.density_field) >= payload.fields.size())
    return out;
  const VolumeField& density = payload.fields[size_t(v.density_field)];
  const VolumeField* temperature =
      v.temperature_field >= 0 &&
              size_t(v.temperature_field) < payload.fields.size()
          ? &payload.fields[size_t(v.temperature_field)]
          : nullptr;
  const VolumeField* flame =
      v.flame_field >= 0 && size_t(v.flame_field) < payload.fields.size()
          ? &payload.fields[size_t(v.flame_field)]
          : nullptr;

  Vec3 lo, hi;
  volume_field_bounds(density, &lo, &hi);
  double t0 = 0.0, t1 = 0.0;
  if (!volume_ray_box(ray.o, ray.d, lo, hi, &t0, &t1)) return out;
  t0 = std::max(0.0, t0);
  t1 = std::min(t1, max_t);
  if (!(t1 > t0)) return out;

  const double h = std::min(density.voxel_size.x,
                            std::min(density.voxel_size.y,
                                     density.voxel_size.z));
  const double dt = std::max(1e-12, v.step_size_voxels * h);
  const double jitter_u = rng.unit();
  const Vec3 forward = ray.d * -1.0;

  double T = 1.0;
  Vec3 L{0, 0, 0};
  double optical = 0.0;
  double depth = 0.0;
  double temp_weighted = 0.0, flame_weighted = 0.0, weight_sum = 0.0;
  long long steps = 0;
  auto segment = [&](double t, double length) {
    if (!(length > 0.0) || steps >= v.max_steps || T < 1e-4) return;
    const double mid = t + 0.5 * length;
    const Vec3 p = ray.o + ray.d * mid;
    const double dval = std::max(0.0, double(volume_sample(density, p)));
    const double sigma_t = dval * v.extinction;
    const double T_step = std::exp(-sigma_t * length);
    const double tn = temperature
                          ? std::max(0.0, std::min(1.0,
                                double(volume_sample(*temperature, p))))
                          : 0.0;
    double gate = 1.0;
    if (v.flame_gate && flame)
      gate = std::max(0.0, std::min(1.0, double(volume_sample(*flame, p))));

    if (temperature) {
      const double kelvin =
          v.temperature_t0 + tn * (v.temperature_t1 - v.temperature_t0);
      const Vec3 Le = volume_planckian_rgb(kelvin) * (v.emission_scale * gate);
      const double weight = sigma_t > 1e-12 ? (1.0 - T_step) / sigma_t : length;
      L = L + (Le * weight * T);
    }

    // TV3: one scatter event at this segment. RNG order (HG cosine, HG
    // azimuth, environment shadow jitter, sun jitter, light selection/sample/
    // jitter) is mirrored in MSL.
    if (v.scattering_albedo > 0.0 && sigma_t > 1e-12 &&
        v.single_scatter_factor > 0.0) {
      const double u1 = rng.unit();
      const double u2 = rng.unit();
      const double u3 = rng.unit();
      const Vec3 wi = hg_direction(forward, v.anisotropy, u1, u2);
      const ShadowMarch shadow =
          volume_shadow_march(d, v, density, p, wi, u3, 1e30);
      // Sampling the phase function cancels it: the environment estimator is
      // the incident radiance at the sampled direction.
      const double weight = (1.0 - T_step) * v.scattering_albedo *
                            v.single_scatter_factor;
      L = L + volume_incident_radiance(d, wi) * shadow.transmittance *
                  weight * T;
      out.shadow_steps += shadow.steps;

      L = L + volume_sun_scatter(d, v, density, p, forward, T_step, rng,
                                 &out.shadow_steps) * T;
      L = L + volume_light_scatter(d, light_table, v, density, p, forward,
                                   T_step, lights_enabled, rng,
                                   &out.shadow_steps) * T;
    }

    const double w = dval * length;
    temp_weighted += w * tn;
    flame_weighted += w * gate;
    weight_sum += w;
    optical += sigma_t * length;
    T *= T_step;
    ++steps;
    if (depth == 0.0 && T < 0.5) depth = clip_near + t + length;
  };

  double t = t0;
  const double first = jitter_u * std::min(dt, t1 - t0);
  if (first > 1e-15) {
    segment(t, first);
    t += first;
  }
  while (t < t1 && steps < v.max_steps && T >= 1e-4) {
    const double length = std::min(dt, t1 - t);
    segment(t, length);
    t += length;
  }

  out.radiance = L;
  out.transmittance = T;
  out.depth = depth;
  out.optical_depth = optical;
  out.temperature = weight_sum > 0.0 ? temp_weighted / weight_sum : 0.0;
  out.flame = weight_sum > 0.0 ? flame_weighted / weight_sum : 0.0;
  out.steps = steps;
  return out;
}

}  // anonymous namespace

bool parse_resolution(const std::string& text, int* width, int* height) {
  return parse_resolution_impl(text, width, height);
}

std::string scene_resolution(const Scene& scene) {
  const Item* kernel = scene.find_first("KernelSettings");
  if (!kernel) return "";
  int w = 0, h = 0;
  if (!parse_resolution_impl(scene.eval_string(*kernel, "resolution", ""), &w, &h))
    return "";
  return std::to_string(w) + "x" + std::to_string(h);
}

// ── lighting-lab helpers ───────────────────────────────────────────────────
//
// Color temperature is a display-authored convenience, not a spectral render:
// we map Kelvin to a normalized linear RGB chromaticity (6500 K = white) and
// multiply the authored tint. The path tracer remains RGB.

std::string lower_ascii(std::string v) {
  for (char& c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
  return v;
}

// Light temperature and volume emission share one Planckian curve; the helper
// lives in `volume.cpp` and is mirrored in MSL at TV2.
Vec3 kelvin_rgb(double kelvin) { return volume_planckian_rgb(kelvin); }

// Comma-separated object/collection names. Whitespace around tokens is
// ignored; an empty token is not a name.
std::vector<std::string> split_names(const std::string& text) {
  std::vector<std::string> out;
  size_t begin = 0;
  while (begin <= text.size()) {
    size_t end = text.find(',', begin);
    if (end == std::string::npos) end = text.size();
    size_t a = begin, b = end;
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    if (b > a) out.push_back(text.substr(a, b - a));
    if (end == text.size()) break;
    begin = end + 1;
  }
  return out;
}

// One token list for the warp string and its fields. Whitespace around a
// token is ignored; an empty token is kept so `v1;;` is an error, not a
// silent gap.
std::vector<std::string> split_tokens(const std::string& text, char sep) {
  std::vector<std::string> out;
  size_t begin = 0;
  while (begin <= text.size()) {
    size_t end = text.find(sep, begin);
    if (end == std::string::npos) end = text.size();
    size_t a = begin, b = end;
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    out.push_back(text.substr(a, b - a));
    if (end == text.size()) break;
    begin = end + 1;
  }
  return out;
}

bool parse_warp_axis(const std::string& text, int* axis) {
  if (text == "x") *axis = kWarpAxisX;
  else if (text == "y") *axis = kWarpAxisY;
  else if (text == "z") *axis = kWarpAxisZ;
  else if (text == "xy") *axis = kWarpAxisXY;
  else if (text == "xz") *axis = kWarpAxisXZ;
  else if (text == "yz") *axis = kWarpAxisYZ;
  else if (text == "xyz") *axis = kWarpAxisXYZ;
  else return false;
  return true;
}

bool parse_warp_number(const std::string& text, double* value) {
  if (text.empty()) return false;
  char* end = nullptr;
  errno = 0;
  const double parsed = std::strtod(text.c_str(), &end);
  if (errno != 0 || end == text.c_str() || *end != '\0' ||
      !std::isfinite(parsed)) {
    return false;
  }
  *value = parsed;
  return true;
}

// `warps` is a versioned, ordered stack: `v1;mirror:xy;rotate:z:30;...`.
// The plan keeps the parsed list; the arithmetic lives in osl_sdf.h. Angles
// are authored in degrees and stored in radians, matching boxRotationAngle.
bool parse_sdf_warps(const std::string& text, const std::string& item_name,
                     std::vector<PlanWarp>* out, std::string* err) {
  out->clear();
  if (text.empty()) return true;
  const std::vector<std::string> tokens = split_tokens(text, ';');
  if (tokens.empty() || tokens[0] != "v1") {
    *err = "OslSdf '" + item_name +
           "'.warps: expected a versioned stack starting with 'v1'";
    return false;
  }
  for (size_t i = 1; i < tokens.size(); ++i) {
    const std::string& token = tokens[i];
    const std::string where =
        "OslSdf '" + item_name + "'.warps: bad token '" + token + "'";
    if (token.empty()) {
      *err = where + " (empty token)";
      return false;
    }
    const std::vector<std::string> parts = split_tokens(token, ':');
    PlanWarp w;
    const std::string& kind = parts[0];
    auto fail_token = [&](const std::string& why) {
      *err = where + " (" + why + ")";
      return false;
    };
    if (kind == "mirror") {
      w.kind = kWarpMirror;
      if (parts.size() != 2) return fail_token("expected mirror:<axis>");
      if (!parse_warp_axis(parts[1], &w.axis))
        return fail_token("axis must be x, y, z, xy, xz, yz or xyz");
    } else if (kind == "rotate" || kind == "twist" || kind == "bend" ||
               kind == "repeat") {
      if (kind == "rotate") w.kind = kWarpRotate;
      if (kind == "twist") w.kind = kWarpTwist;
      if (kind == "bend") w.kind = kWarpBend;
      if (kind == "repeat") w.kind = kWarpRepeat;
      if (parts.size() != 3)
        return fail_token("expected " + kind + ":<axis>:<amount>");
      if (!parse_warp_axis(parts[1], &w.axis))
        return fail_token("axis must be x, y, z, xy, xz, yz or xyz");
      if (!parse_warp_number(parts[2], &w.amount))
        return fail_token("amount must be a finite number");
      if ((w.kind == kWarpRotate || w.kind == kWarpTwist))
        w.amount *= M_PI / 180.0;
      if (w.kind == kWarpBend && !(w.amount > 0.0))
        return fail_token("bend radius must be greater than 0");
      if (w.kind == kWarpRepeat && !(w.amount > 0.0))
        return fail_token("repeat spacing must be greater than 0");
    } else if (kind == "scale") {
      w.kind = kWarpScale;
      if (parts.size() != 2) return fail_token("expected scale:<factor>");
      if (!parse_warp_number(parts[1], &w.amount))
        return fail_token("factor must be a finite number");
      if (!(w.amount > 0.0))
        return fail_token("factor must be greater than 0");
    } else if (kind == "box") {
      w.kind = kWarpBoxFold;
      if (parts.size() != 2) return fail_token("expected box:<limit>");
      if (!parse_warp_number(parts[1], &w.amount))
        return fail_token("limit must be a finite number");
      if (!(w.amount > 0.0))
        return fail_token("limit must be greater than 0");
    } else if (kind == "sphere") {
      w.kind = kWarpSphereFold;
      if (parts.size() != 3)
        return fail_token("expected sphere:<min radius>:<fixed radius>");
      if (!parse_warp_number(parts[1], &w.amount) ||
          !parse_warp_number(parts[2], &w.amount2))
        return fail_token("radii must be finite numbers");
      if (!(w.amount > 0.0) || !(w.amount2 > w.amount))
        return fail_token("radii must satisfy 0 < min < fixed");
    } else {
      return fail_token("kind must be mirror, rotate, scale, box, sphere, "
                        "twist, bend or repeat");
    }
    if (out->size() >= size_t(kSdfMaxWarps)) {
      *err = "OslSdf '" + item_name + "'.warps: at most " +
             std::to_string(kSdfMaxWarps) + " warps";
      return false;
    }
    out->push_back(w);
  }
  return true;
}


bool name_in_list(const std::vector<std::string>& names, const std::string& object,
                  const std::string& collection) {
  for (const auto& n : names)
    if (n == object || (!collection.empty() && n == collection)) return true;
  return false;
}

bool light_receives(const PlanLight& l, const std::string& object,
                    const std::string& collection) {
  const std::vector<std::string> inc = split_names(l.include);
  const std::vector<std::string> exc = split_names(l.exclude);
  if (!exc.empty() && name_in_list(exc, object, collection)) return false;
  if (!inc.empty() && !name_in_list(inc, object, collection)) return false;
  return true;
}

bool sun_receives(const EnginePlan& d, const std::string& object,
                  const std::string& collection) {
  const std::vector<std::string> inc = split_names(d.sun_include);
  const std::vector<std::string> exc = split_names(d.sun_exclude);
  if (!exc.empty() && name_in_list(exc, object, collection)) return false;
  if (!inc.empty() && !name_in_list(inc, object, collection)) return false;
  return true;
}

Mat3x4 camera_rig_matrix(const EnginePlan& d) {
  Vec3 fwd, right, up;
  std::string e;
  if (!camera_basis(d, &fwd, &right, &up, &e))
    return Mat3x4::from_trs(d.cam_pos, {0, 0, 0}, {1, 1, 1});
  Mat3x4 m;
  m.m[0] = right.x; m.m[1] = up.x; m.m[2] = -fwd.x; m.m[3] = d.cam_pos.x;
  m.m[4] = right.y; m.m[5] = up.y; m.m[6] = -fwd.y; m.m[7] = d.cam_pos.y;
  m.m[8] = right.z; m.m[9] = up.z; m.m[10] = -fwd.z; m.m[11] = d.cam_pos.z;
  return m;
}

void build_engine_plan(const Scene& s, const std::string& base_dir,
                       EnginePlan* plan, std::string* err,
                       const CameraOverride* camera_override,
                       int frame_index) {
  EnginePlan& d = *plan;
  d.error.clear();
  auto fail = [&](const std::string& msg) {
    d.error = msg;
    if (err) *err = msg;
  };
  // The viewport's transient view camera overrides the document camera after
  // its channels are read. It is view state: no scene channel is touched.
  // DOF belongs to the production lens and is disabled for the navigation
  // view so orthographic toggling and rapid drags cannot fail the plan.
  auto apply_view_override = [&]() {
    if (!camera_override || !camera_override->enabled) return;
    d.cam_name = "viewport";
    d.cam_pos = camera_override->position;
    d.cam_target = camera_override->target;
    d.cam_up = camera_override->up;
    d.ortho = camera_override->ortho;
    d.fov = camera_override->fov;
    d.ortho_width = camera_override->ortho_width;
    d.focal_canonical = false;
    d.fstop = 0.0;
    d.lens_shift_x = 0.0;
    d.lens_shift_y = 0.0;
    d.pixel_aspect = 1.0;
    d.perspective_correction = false;
    d.perspective_shift_y = 0.0;
    d.lens_distortion = 0.0;
    d.near_clip = 0.0;
    d.far_clip = 0.0;
    d.optical_vignette_distance = 0.0;
    d.optical_vignette_scale = 1.0;
    d.seidel_aberrations = false;
    d.spherical_aberration = 0.0;
    d.coma = 0.0;
    d.astigmatism = 0.0;
    d.field_curvature = 0.0;
    d.aperture_edge = 0.0;
    d.central_obstruction = 0.0;
    d.realistic_lens = false;
    d.lens = LensPrescription{};
    d.lens_name = "Off";
    d.lens_film_mm = 0.0;
    d.lens_k_chief = 0.0;
    d.lens_k_pupil = 0.0;
    d.lens_stop_radius_m = 1e-7;
    d.lens_pinhole = true;
  };
  auto resolve_slot = [&](const Item& item, const Vec3& fallback_color, int* slot) {
    PlanMaterial mat;
    std::string e;
    if (!resolve_shape_material(s, item, fallback_color, &mat, &e)) {
      fail(e);
      return false;
    }
    if (mat.displacement_amount != 0.0 && item.type != "MeshRef") {
      fail("shape '" + item.name +
           "': displacement requires a MeshRef (analytic shapes have no "
           "baked vertices)");
      return false;
    }
    if (mat.round_edges > 0.0 && item.type != "MeshRef") {
      fail("shape '" + item.name +
           "': round edges requires a MeshRef (analytic shapes have no edges)");
      return false;
    }
    *slot = add_plan_material(&d, mat);
    return true;
  };
  // Phase 4.4: a mesh's per-face material names resolve to scene Material
  // items by name (the same global lookup `materialTag` uses). The cache keeps
  // a large mesh's repeated `usemtl` names to one resolve. An unknown or
  // ambiguous name returns -1 and the caller keeps the shape material, so
  // historical single-material scenes are byte-identical.
  std::unordered_map<std::string, int> named_material_slots;
  auto resolve_named_slot = [&](const std::string& name) -> int {
    if (name.empty()) return -1;
    const auto cached = named_material_slots.find(name);
    if (cached != named_material_slots.end()) return cached->second;
    const Item* found = nullptr;
    int matches = 0;
    for (const Item& candidate : s.items) {
      if (candidate.type == "Material" && candidate.name == name) {
        found = &candidate;
        ++matches;
      }
    }
    int slot = -1;
    if (found && matches == 1) {
      PlanMaterial mat;
      std::string resolve_error;
      if (resolve_material_node(s, *found, &mat, &resolve_error)) {
        slot = add_plan_material(&d, mat);
      }
    }
    named_material_slots.emplace(name, slot);
    return slot;
  };
  const Item* kernel_item = s.find_first("KernelSettings");
  std::string selected;
  if (kernel_item)
    selected = s.eval_string(*kernel_item, "camera", "");

  // Resolve the render camera before the item walk: the selector may name a
  // camera that appears later in the document, and duplicate names are a
  // loud error rather than an order-dependent guess.
  const Item* camera_item = nullptr;
  if (selected.empty()) {
    camera_item = s.find_first("Camera");
  } else {
    int matches = 0;
    for (const Item& it : s.items) {
      if (it.type == "Camera" && it.name == selected) {
        ++matches;
        if (!camera_item) camera_item = &it;
      }
    }
    if (matches == 0) {
      fail("KernelSettings.camera: no Camera item named '" + selected + "'");
      return;
    }
    if (matches > 1) {
      fail("KernelSettings.camera: Camera name '" + selected +
           "' is ambiguous; rename the duplicates");
      return;
    }
  }

  if (camera_item) {
    const Item& cam = *camera_item;
    d.cam_name = cam.name;
    d.cam_pos = s.eval_vec3(cam, "position", d.cam_pos);
    d.cam_target = s.eval_vec3(cam, "target", d.cam_target);
    d.cam_up = s.eval_vec3(cam, "up", {0, 1, 0});
    d.fov = s.eval_float(cam, "fov", 39.0);
    d.focal_len_mm = s.eval_float(cam, "focalLength", 35.0);
    d.film_w_mm = s.eval_float(cam, "filmWidth", 36.0);
    d.fstop = s.eval_float(cam, "fStop", 0.0);
    d.focus_dist = s.eval_float(cam, "focusDistance", 4.5);
    d.lens_shift_x = s.eval_float(cam, "lensShiftX", 0.0);
    d.lens_shift_y = s.eval_float(cam, "lensShiftY", 0.0);
    d.pixel_aspect = s.eval_float(cam, "pixelAspectRatio", 1.0);
    d.perspective_correction =
        s.eval_bool(cam, "perspectiveCorrection", false);
    d.lens_distortion = s.eval_float(cam, "lensDistortion", 0.0);
    d.near_clip = s.eval_float(cam, "nearClipDepth", 0.0);
    d.far_clip = s.eval_float(cam, "farClipDepth", 0.0);
    d.optical_vignette_distance =
        s.eval_float(cam, "opticalVignetteDistance", 0.0);
    d.optical_vignette_scale =
        s.eval_float(cam, "opticalVignetteScale", 1.0);
    d.seidel_aberrations = s.eval_bool(cam, "seidelAberrations", false);
    d.spherical_aberration = s.eval_float(cam, "sphericalAberration", 0.0);
    d.coma = s.eval_float(cam, "coma", 0.0);
    d.astigmatism = s.eval_float(cam, "astigmatism", 0.0);
    d.field_curvature = s.eval_float(cam, "fieldCurvature", 0.0);
    d.ortho_width = s.eval_float(cam, "orthoWidth", 5.0);
    d.aperture_aspect = s.eval_float(cam, "apertureAspect", 1.0);
    d.aperture_blades = int(s.eval_int(cam, "apertureBlades", 0));
    d.aperture_rotation_deg = s.eval_float(cam, "apertureRotation", 0.0);
    d.aperture_roundedness = s.eval_float(cam, "apertureRoundedness", 0.0);
    d.aperture_edge = s.eval_float(cam, "apertureEdge", 0.0);
    d.central_obstruction = s.eval_float(cam, "centralObstruction", 0.0);
    // Realistic lens (design 25 §6g). The preset is resolved even when the
    // master switch is off so an unknown name is a loud error, not a silent
    // ignore. `realisticLens` stays false by default, keeping the thin-lens
    // path bit-identical.
    d.realistic_lens = s.eval_bool(cam, "realisticLens", false);
    {
      const std::string preset =
          s.eval_string(cam, "lensPreset", "Petzval 100mm");
      std::string lens_error;
      if (!lens_preset(preset, &d.lens, &lens_error)) {
        fail("Camera '" + cam.name + "'.lensPreset: " + lens_error);
        return;
      }
      d.lens_name = d.lens.name;
    }

    // Focal length is authoritative only when the camera declares it. Scenes
    // that predate the lens contract keep the vertical `fov` channel.
    d.focal_canonical =
        cam.find("focalLength") != nullptr && d.focal_len_mm > 0.0;

    const std::string projection =
        normalize_mode(s.eval_string(cam, "projection", "Perspective"));
    if (projection == "perspective") {
      d.ortho = false;
    } else if (projection == "orthographic") {
      d.ortho = true;
    } else {
      fail("Camera '" + cam.name + "'.projection: unknown projection '" +
           s.eval_string(cam, "projection", "Perspective") +
           "' (expected Perspective or Orthographic)");
      return;
    }
    if (d.focal_canonical && !(d.film_w_mm > 0.0)) {
      fail("Camera '" + cam.name +
           "'.filmWidth: expected a positive sensor width");
      return;
    }
    if (!(d.fov > 0.0 && d.fov < 179.0) && !d.focal_canonical) {
      fail("Camera '" + cam.name + "'.fov: expected 0..179 degrees");
      return;
    }
    if (!(d.ortho_width > 0.0)) {
      fail("Camera '" + cam.name +
           "'.orthoWidth: expected a positive world width");
      return;
    }
    if (!std::isfinite(d.pixel_aspect) || !(d.pixel_aspect > 0.0)) {
      fail("Camera '" + cam.name +
           "'.pixelAspectRatio: expected a positive ratio");
      return;
    }
    if (!std::isfinite(d.lens_distortion) ||
        d.lens_distortion < -1.0 || d.lens_distortion > 1.0) {
      fail("Camera '" + cam.name +
           "'.lensDistortion: expected -1..1 (0 = rectilinear)");
      return;
    }
    if (!std::isfinite(d.near_clip) || d.near_clip < 0.0) {
      fail("Camera '" + cam.name +
           "'.nearClipDepth: expected >= 0 (0 = disabled)");
      return;
    }
    if (!std::isfinite(d.far_clip) || d.far_clip < 0.0) {
      fail("Camera '" + cam.name +
           "'.farClipDepth: expected >= 0 (0 = disabled)");
      return;
    }
    if (d.near_clip > 0.0 && d.far_clip > 0.0 &&
        !(d.far_clip > d.near_clip)) {
      fail("Camera '" + cam.name +
           "'.farClipDepth: expected > nearClipDepth");
      return;
    }
    if (!(d.aperture_aspect > 0.0)) {
      fail("Camera '" + cam.name +
           "'.apertureAspect: expected a positive ratio");
      return;
    }
    if (d.aperture_blades != 0 &&
        (d.aperture_blades < 3 || d.aperture_blades > 64)) {
      fail("Camera '" + cam.name +
           "'.apertureBlades: expected 0 or 3..64");
      return;
    }
    if (!(d.aperture_roundedness >= 0.0 && d.aperture_roundedness <= 1.0)) {
      fail("Camera '" + cam.name +
           "'.apertureRoundedness: expected 0..1");
      return;
    }
    if (!std::isfinite(d.aperture_edge) || d.aperture_edge < 0.0 ||
        d.aperture_edge > 1.0) {
      fail("Camera '" + cam.name +
           "'.apertureEdge: expected 0..1 (0 = hard edge)");
      return;
    }
    if (!std::isfinite(d.central_obstruction) ||
        d.central_obstruction < 0.0 || d.central_obstruction > 0.99) {
      fail("Camera '" + cam.name +
           "'.centralObstruction: expected 0..0.99");
      return;
    }
    if (d.central_obstruction > 0.0 && d.aperture_blades != 0) {
      fail("Camera '" + cam.name +
           "'.centralObstruction: only supported on a circular aperture "
           "(set apertureBlades = 0)");
      return;
    }
    if (d.fstop < 0.0) {
      fail("Camera '" + cam.name + "'.fStop: expected >= 0");
      return;
    }
    if (d.fstop > 0.0) {
      if (!(d.focal_len_mm > 0.0)) {
        fail("Camera '" + cam.name +
             "'.focalLength: expected > 0 when fStop > 0");
        return;
      }
      if (!(d.focus_dist > 0.0)) {
        fail("Camera '" + cam.name +
             "'.focusDistance: expected > 0 when fStop > 0");
        return;
      }
      if (d.ortho) {
        fail("Camera '" + cam.name +
             "': orthographic projection does not support depth of field "
             "(set fStop = 0)");
        return;
      }
    }
    if (!std::isfinite(d.optical_vignette_distance) ||
        d.optical_vignette_distance < 0.0) {
      fail("Camera '" + cam.name +
           "'.opticalVignetteDistance: expected >= 0 (0 = disabled)");
      return;
    }
    if (!std::isfinite(d.optical_vignette_scale) ||
        d.optical_vignette_scale < 0.0) {
      fail("Camera '" + cam.name +
           "'.opticalVignetteScale: expected >= 0");
      return;
    }
    const bool vignette_active = d.optical_vignette_distance > 0.0 ||
                                 d.optical_vignette_scale != 1.0;
    if (vignette_active && d.ortho) {
      fail("Camera '" + cam.name +
           "': orthographic projection does not support optical vignette");
      return;
    }
    if (vignette_active && !(d.fstop > 0.0)) {
      fail("Camera '" + cam.name +
           "': optical vignette requires depth of field (set fStop > 0)");
      return;
    }
    auto seidel_coefficient = [](double value) {
      return std::isfinite(value) && value >= -1.0 && value <= 1.0;
    };
    if (!seidel_coefficient(d.spherical_aberration)) {
      fail("Camera '" + cam.name +
           "'.sphericalAberration: expected -1..1 (0 = neutral)");
      return;
    }
    if (!seidel_coefficient(d.coma)) {
      fail("Camera '" + cam.name +
           "'.coma: expected -1..1 (0 = neutral)");
      return;
    }
    if (!seidel_coefficient(d.astigmatism)) {
      fail("Camera '" + cam.name +
           "'.astigmatism: expected -1..1 (0 = neutral)");
      return;
    }
    if (!seidel_coefficient(d.field_curvature)) {
      fail("Camera '" + cam.name +
           "'.fieldCurvature: expected -1..1 (0 = neutral)");
      return;
    }
    const bool seidel_active =
        d.seidel_aberrations &&
        (d.spherical_aberration != 0.0 || d.coma != 0.0 ||
         d.astigmatism != 0.0 || d.field_curvature != 0.0);
    if (seidel_active && d.ortho) {
      fail("Camera '" + cam.name +
           "': orthographic projection does not support Seidel aberrations");
      return;
    }
    if (seidel_active && !(d.fstop > 0.0)) {
      fail("Camera '" + cam.name +
           "': Seidel aberrations require depth of field (set fStop > 0)");
      return;
    }
    // Realistic lens (design 25 §6g). The glass trace owns distortion,
    // aberrations, and mechanical vignetting, so the synthetic models are
    // mutually exclusive rather than silently composed.
    if (d.realistic_lens) {
      if (d.lens.surfaces.empty()) {
        fail("Camera '" + cam.name +
             "'.lensPreset: realisticLens requires a lens preset other than "
             "Off");
        return;
      }
      if (d.ortho) {
        fail("Camera '" + cam.name +
             "': orthographic projection does not support a realistic lens");
        return;
      }
      if (d.lens_distortion != 0.0) {
        fail("Camera '" + cam.name +
             "'.lensDistortion: must be 0 with a realistic lens (the glass "
             "supplies distortion)");
        return;
      }
      if (vignette_active) {
        fail("Camera '" + cam.name +
             "': optical vignette must be disabled with a realistic lens (the "
             "glass supplies mechanical vignetting)");
        return;
      }
      if (seidel_active) {
        fail("Camera '" + cam.name +
             "': Seidel aberrations must be disabled with a realistic lens "
             "(the glass supplies aberrations)");
        return;
      }
      if (!(d.focus_dist > 0.0)) {
        fail("Camera '" + cam.name +
             "'.focusDistance: expected > 0 with a realistic lens");
        return;
      }
      LensSetup setup;
      std::string lens_error;
      if (!lens_setup(d.lens, d.fstop, d.focus_dist, &setup, &lens_error)) {
        fail("Camera '" + cam.name + "'.focusDistance: " + lens_error);
        return;
      }
      d.lens_film_mm = setup.film_from_front_mm;
      d.lens_k_chief = setup.k_chief;
      d.lens_k_pupil = setup.k_pupil;
      d.lens_stop_radius_m = setup.stop_radius_m;
      d.lens_pinhole = setup.pinhole;
    }
    Vec3 bf, br, bu;
    std::string basis_error;
    if (!camera_basis(d, &bf, &br, &bu, &basis_error)) {
      fail("Camera '" + cam.name + "': " + basis_error);
      return;
    }
  }
  // The transient view camera wins over every document camera channel, and it
  // also applies when the scene has no Camera item at all. Apply it only after
  // the document camera has been read and validated so projection, lens and
  // DOF channels cannot overwrite the navigation view. The geometry/light walk
  // below is independent of the camera item.
  if (camera_override && camera_override->enabled) {
    apply_view_override();
    if (!(d.fov > 0.0 && d.fov < 179.0)) {
      fail("View camera: fov expected 0..179 degrees");
      return;
    }
    if (!(d.ortho_width > 0.0)) {
      fail("View camera: orthoWidth expected > 0");
      return;
    }
    Vec3 bf, br, bu;
    std::string basis_error;
    if (!camera_basis(d, &bf, &br, &bu, &basis_error)) {
      fail("View camera: " + basis_error);
      return;
    }
  }
  // Parent transforms come from the same placement channels the shapes use,
  // plus a camera-rig matrix for lights parented to the render camera.
  std::map<std::string, Mat3x4> parent_xform;
  std::map<std::string, double> group_scale;
  std::map<std::string, bool> group_enabled;
  bool any_solo = false;
  auto is_light_type = [](const std::string& t) {
    return t == "SunLight" || t == "PointLight" || t == "SpotLight" ||
           t == "DirectionalLight" || t == "AreaLight" ||
           t == "EmissiveObject";
  };
  for (const Item& it : s.items) {
    if (it.type == "MeshRef") {
      Mat3x4 x;
      std::string e;
      if (read_mesh_transform(s, it, &x, &e)) parent_xform[it.name] = x;
    } else if (it.type == "Sphere") {
      const Vec3 c = s.eval_vec3(it, "center", {0, 1, 0});
      parent_xform[it.name] = Mat3x4::from_trs(c, {0, 0, 0}, {1, 1, 1});
    } else if (it.type == "CameraRig") {
      const Vec3 p = s.eval_vec3(it, "position", {0, 0, 0});
      const Vec3 t = s.eval_vec3(it, "target", {0, 0, -1});
      const Vec3 aim = (t - p).normalize();
      const Mat3x4 m = Mat3x4::from_trs(p, {0, 0, 0}, {1, 1, 1});
      parent_xform[it.name] = m;
      (void)aim;
    } else if (it.type == "LightGroup") {
      group_scale[it.name] =
          std::max(0.0, s.eval_float(it, "intensity", 1.0));
      group_enabled[it.name] = s.eval_bool(it, "enabled", true);
    }
    if (is_light_type(it.type) && s.eval_bool(it, "solo", false)) any_solo = true;
  }
  if (camera_item) {
    const Mat3x4 rig = camera_rig_matrix(d);
    parent_xform[camera_item->name] = rig;
    parent_xform["CameraRig"] = rig;
    parent_xform["camera"] = rig;
  }

  auto active_light = [&](const Item& it) {
    const bool enabled = s.eval_bool(it, "enabled", true);
    const bool solo = s.eval_bool(it, "solo", false);
    if (!enabled) return false;
    if (any_solo && !solo) return false;
    const std::string group = s.eval_string(it, "group", "");
    if (!group.empty()) {
      auto ge = group_enabled.find(group);
      if (ge != group_enabled.end() && !ge->second) return false;
    }
    return true;
  };
  auto group_multiplier = [&](const Item& it) {
    const std::string group = s.eval_string(it, "group", "");
    if (group.empty()) return 1.0;
    auto gs = group_scale.find(group);
    return gs == group_scale.end() ? 1.0 : gs->second;
  };
  auto add_plan_light = [&](const Item& it, int type) {
    d.light_count_total += 1;
    if (!active_light(it)) return;
    PlanLight l;
    l.type = type;
    l.name = it.name;
    l.collection = s.eval_string(it, "group", "");
    l.role = s.eval_string(it, "role", "");
    l.position = s.eval_vec3(it, "position", {0, 2, 0});
    Vec3 dir = s.eval_vec3(it, "direction", {0, -1, 0});
    if (const Channel* target = it.find("target")) {
      if (target->type == Channel::kColor || target->type == Channel::kVec3) {
        const Vec3 t = target->v;
        if ((t - l.position).len() > 1e-9) dir = t - l.position;
      }
    }
    if (dir.len() < 1e-9) {
      fail("Light '" + it.name + "': direction is degenerate");
      return;
    }
    dir = dir.normalize();
    const std::string parent = s.eval_string(it, "parent", "");
    if (!parent.empty()) {
      auto p = parent_xform.find(parent);
      if (p == parent_xform.end()) {
        fail("Light '" + it.name + "': parent '" + parent + "' was not found");
        return;
      }
      l.position = p->second.point(l.position);
      dir = p->second.vector(dir).normalize();
    }
    l.direction = dir;
    Vec3 up_hint = s.eval_vec3(it, "up", {0, 1, 0});
    if (std::fabs(dir.dot(up_hint.normalize())) > 0.999) up_hint = {0, 0, 1};
    l.right = cross(dir, up_hint).normalize();
    l.up = cross(l.right, dir).normalize();

    l.color = s.eval_vec3(it, "color", {1, 1, 1});
    const double temperature = s.eval_float(it, "temperature", 0.0);
    if (temperature > 0.0)
      l.color = l.color * kelvin_rgb(temperature);
    l.intensity = s.eval_float(it, "intensity", 1.0);
    const double exposure = s.eval_float(it, "exposure", 0.0);
    l.exposure = std::max(-20.0, std::min(20.0, exposure));
    l.intensity *= std::pow(2.0, l.exposure);
    l.range = s.eval_float(it, "range", 0.0);
    l.size_x = s.eval_float(it, "width", 1.0);
    l.size_y = s.eval_float(it, "height", 1.0);
    if (type == kPlanLightArea) {
      l.size_x = s.eval_float(it, "sizeX", l.size_x);
      l.size_y = s.eval_float(it, "sizeY", l.size_y);
    }
    l.radius = s.eval_float(it, "radius", 0.05);
    l.cone_angle = s.eval_float(it, "coneAngle", 45.0);
    l.penumbra = s.eval_float(it, "penumbra", 0.2);
    l.shadows = s.eval_bool(it, "shadows", true);
    l.shadow_samples = int(std::max(1LL, std::min(16LL, s.eval_int(it, "shadowSamples", 1))));
    l.shadow_softness = s.eval_float(it, "shadowSoftness", 0.0);
    l.shadow_bias = s.eval_float(it, "shadowBias", 0.0);
    l.diffuse_weight = s.eval_float(it, "diffuse", 1.0);
    l.specular_weight = s.eval_float(it, "specular", 1.0);
    l.visible = s.eval_bool(it, "visible", true);
    l.two_sided = s.eval_bool(it, "twoSided", false);
    l.bounce_card = s.eval_bool(it, "bounceCard", false);
    l.include = s.eval_string(it, "include", "");
    l.exclude = s.eval_string(it, "exclude", "");
    l.intensity *= group_multiplier(it);

    if (!(l.intensity >= 0.0) || !std::isfinite(l.intensity)) {
      fail("Light '" + it.name + "': intensity must be finite and >= 0");
      return;
    }
    if (l.range < 0.0) {
      fail("Light '" + it.name + "': range must be >= 0");
      return;
    }
    if (!(l.size_x > 0.0) || !(l.size_y > 0.0)) {
      fail("Light '" + it.name + "': size must be > 0");
      return;
    }
    if (!(l.cone_angle > 0.0 && l.cone_angle < 180.0)) {
      fail("Light '" + it.name + "': coneAngle must be 0..180 degrees");
      return;
    }
    if (l.penumbra < 0.0 || l.penumbra > 1.0) {
      fail("Light '" + it.name + "': penumbra must be 0..1");
      return;
    }
    if (l.shadow_softness < 0.0 || l.shadow_softness > 1.0) {
      fail("Light '" + it.name + "': shadowSoftness must be 0..1");
      return;
    }
    if (l.shadow_bias < 0.0) {
      fail("Light '" + it.name + "': shadowBias must be >= 0");
      return;
    }
    if (l.diffuse_weight < 0.0 || l.diffuse_weight > 1.0 ||
        l.specular_weight < 0.0 || l.specular_weight > 1.0) {
      fail("Light '" + it.name + "': diffuse/specular must be 0..1");
      return;
    }
    d.lights.push_back(std::move(l));
  };

  // Ordered stack input (docs/design/62). Collected in document order, then
  // flattened from the top down after the walk. Item order is structure.
  struct RawEnvironmentLayer {
    PlanEnvironment env;
    unsigned aspects = 0xFu;
  };
  std::vector<RawEnvironmentLayer> raw_environments;
  bool saw_environment_item = false;

  for (auto& it : s.items) {
    if (it.type == "Camera") {
      // Resolved by name above; the document order no longer selects.
    } else if (it.type == "KernelSettings") {
      std::string r = s.eval_string(it, "resolution", "0x0");
      if (r.compare(0, 2, "0x") != 0) {
        size_t x = r.find('x');
        if (x != std::string::npos) {
          d.res_w = std::atoi(r.substr(0, x).c_str());
          d.res_h = std::atoi(r.substr(x + 1).c_str());
        }
      }

      const std::string mode = s.eval_string(it, "mode", "PathTracing");
      const std::string normalized = normalize_mode(mode);
      if (normalized == "pathtracing" || normalized == "pathtracer") {
        d.mode = "PathTracing";
      } else if (normalized == "directlighting") {
        fail(
            "KernelSettings.mode: DirectLighting is reserved and not "
            "implemented");
        return;
      } else if (normalized == "infochannel") {
        fail(
            "KernelSettings.mode: InfoChannel is reserved and not implemented");
        return;
      } else {
        fail("KernelSettings.mode: unknown mode '" + mode +
             "' (expected PathTracing)");
        return;
      }

      const long long max_depth = s.eval_int(it, "maxDepth", 2);
      if (max_depth < 1 || max_depth > 8) {
        fail("KernelSettings.maxDepth: expected 1..8");
        return;
      }
      d.bounces = int(max_depth);

      // Per-bounce-class budgets (docs/design/58 §1). -1 inherits maxDepth;
      // the defaults leave every pre-LT1 image and RNG stream unchanged.
      auto read_depth_budget = [&](const char* channel, int* out) -> bool {
        const long long value = s.eval_int(it, channel, -1);
        if (value < -1 || value > 8) {
          fail(std::string("KernelSettings.") + channel +
               ": expected -1 (inherit) or 0..8");
          return false;
        }
        *out = int(value);
        return true;
      };
      if (!read_depth_budget("maxDiffuseDepth", &d.bounce_diffuse) ||
          !read_depth_budget("maxGlossyDepth", &d.bounce_glossy) ||
          !read_depth_budget("maxSpecularDepth", &d.bounce_specular))
        return;
      d.path_termination_power =
          s.eval_float(it, "pathTerminationPower", 0.0);
      if (!(d.path_termination_power >= 0.0) ||
          d.path_termination_power > 4.0) {
        fail("KernelSettings.pathTerminationPower: expected 0..4");
        return;
      }

      const long long spp = s.eval_int(it, "spp", 0);
      if (spp < 0 || spp > 1000000) {
        fail("KernelSettings.spp: expected a non-negative sample budget");
        return;
      }
      d.spp = int(spp);

      // Adaptive sampling is a transport-scheduling knob (docs/design/08).
      // Default off keeps every pre-Phase-4c image and gate unchanged.
      d.adaptive = s.eval_bool(it, "adaptive", false);
      d.adaptive_strength = s.eval_float(it, "adaptiveStrength", 0.33);
      if (!(d.adaptive_strength > 0.0) || d.adaptive_strength > 1.0) {
        fail("KernelSettings.adaptiveStrength: expected a value in (0, 1]");
        return;
      }
      const long long adaptive_min =
          s.eval_int(it, "adaptiveMinSamples", 16);
      if (adaptive_min < 2 || adaptive_min > 1000000) {
        fail(
            "KernelSettings.adaptiveMinSamples: expected 2..1,000,000 "
            "(a variance estimate needs at least two samples)");
        return;
      }
      d.adaptive_min_samples = int(adaptive_min);

      d.gi_clamp = s.eval_bool(it, "giClamp", false);
      d.gi_clamp_value = s.eval_float(it, "giClampValue", 1.0);
      if (!(d.gi_clamp_value > 0.0)) {
        fail("KernelSettings.giClampValue: expected a positive radiance clamp");
        return;
      }

      // Transport-side firefly clamp (design/14 §5, design/22). An absolute
      // Rec.709 luminance ceiling for each completed path sample, applied after
      // the volume composite; the sample is scaled so its hue is preserved.
      // This is deliberately distinct from giClamp, which bounds each indirect
      // per-channel contribution instead. 0 disables it and keeps every image
      // bit-identical; the knob is opt-in until the doc-22 measurement lands.
      d.clamp_firefly = s.eval_float(it, "clampFirefly", 0.0);
      if (!std::isfinite(d.clamp_firefly) || d.clamp_firefly < 0.0) {
        fail("KernelSettings.clampFirefly: expected 0 (off) or a positive "
             "luminance ceiling");
        return;
      }

      // Ray-cone mip filtering (apple-silicon CSV item 8). Opt-in so every
      // existing image and parity gate keeps level-0 sampling; the GPU filter
      // delta is bounded and gate-covered in tests/gpu_parity.cpp.
      d.ray_cone = s.eval_bool(it, "rayConeFiltering", false);

      // Neural radiance cache (docs/design/43 §5). The three channels match
      // the reference product's public knobs. Off is the default, so every
      // existing image and golden stays bit-identical. The CPU oracle owns the
      // implementation; the Metal backend rejects an enabled cache loudly.
      d.nrc_enabled = s.eval_bool(it, "nrc.enabled", false);
      const long long nrc_warmup = s.eval_int(it, "nrc.warmup_spp", 64);
      if (nrc_warmup < 0 || nrc_warmup > 1000000) {
        fail("KernelSettings.nrc.warmup_spp: expected 0..1,000,000");
        return;
      }
      d.nrc_warmup_spp = int(nrc_warmup);
      if (d.nrc_enabled && d.nrc_warmup_spp < 1) {
        fail("KernelSettings.nrc.warmup_spp: an enabled cache needs at least "
             "one warm-up sample per pixel");
        return;
      }
      d.nrc_online_training = s.eval_bool(it, "nrc.online_training", false);
      if (d.nrc_online_training && !d.nrc_enabled) {
        fail("KernelSettings.nrc.online_training: requires nrc.enabled");
        return;
      }

      // Light importance sampling (docs/design/43 §4, S1). `uniform` is the
      // historical power CDF and stays the default, so every existing image is
      // bit-identical. `ai` is the CPU oracle in S1a; the Metal backend names
      // it as unsupported rather than silently rendering uniform.
      const std::string sampling =
          s.eval_string(it, "light.sampling", "uniform");
      if (sampling == "uniform") {
        d.light_sampling = kPlanLightSamplingUniform;
      } else if (sampling == "ai") {
        d.light_sampling = kPlanLightSamplingAi;
      } else {
        fail("KernelSettings.light.sampling: expected uniform or ai");
        return;
      }
      d.light_ai_update = s.eval_bool(it, "light.ai_update", true);
      d.light_ai_update_strength =
          s.eval_float(it, "light.ai_update_strength", 0.25);
      if (!(d.light_ai_update_strength > 0.0) ||
          d.light_ai_update_strength > 1.0) {
        fail("KernelSettings.light.ai_update_strength: expected a value in "
             "(0, 1]");
        return;
      }

      // Spectral's render-time subdivision ceiling. Meshes that opt into
      // render-time refinement are baked up to this level (docs/architecture/
      // 12 §1); a mesh without that switch keeps its authored level.
      const long long max_subd =
          s.eval_int(it, "maxSubdivisionLevel", 0);
      if (max_subd < 0 || max_subd > 16) {
        fail("KernelSettings.maxSubdivisionLevel: expected 0..16");
        return;
      }
      d.max_subdivision_level = int(max_subd);
    } else if (it.type == "Sphere") {
      d.has_sphere = true;
      d.sphere.c = s.eval_vec3(it, "center", {0, 1, 0});
      d.sphere.r = s.eval_float(it, "radius", 1.0);
      d.sphere.item_id = it.id;
      d.sphere.name = it.name;
      d.sphere.collection = s.eval_string(it, "collection", "");
      if (!resolve_slot(it, {0.8, 0.8, 0.8}, &d.sphere.material)) return;
    } else if (it.type == "Plane") {
      PlanPlane p;
      p.y = s.eval_float(it, "y", 0.0);
      p.item_id = it.id;
      p.name = it.name;
      p.collection = s.eval_string(it, "collection", "");
      if (!resolve_slot(it, {0.5, 0.5, 0.5}, &p.material)) return;
      d.planes.push_back(p);
    } else if (it.type == "OslSdf") {
      PlanSdf sdf;
      sdf.item_id = it.id;
      sdf.name = it.name;
      sdf.collection = s.eval_string(it, "collection", "");
      sdf.program = int(s.eval_int(it, "program", kSdfMandelbulbProgram));
      if (!sdf_program_supported(sdf.program)) {
        fail("OslSdf '" + it.name + "'.program: program " +
             std::to_string(sdf.program) +
             " is not available (built-in programs: 0 Mandelbulb, 1 Menger "
             "sponge, 2 Julia, 3 Mandelbox, 4 Quaternion, 5 Sierpinski, "
             "6 Bulb Julia, 7 Burning Ship, 8 Mandelbar, 9 Celtic, "
             "10 Bicomplex, 11 Kleinian, 12 Apollonian, 13 Koch, "
             "14 Polyhedral KIFS, 15 Koch Surface, 16 Bicomplex Julia, "
             "17 Periodic Surface, 18 Planar Relief)");
        return;
      }
      // Every OslSdf field the parser accepts must be finite: NaN/inf can
      // reach the CPU and Metal march maths through a hand-built packet, and
      // the host-side `RenderSdf::validate` refuses them too.
      auto finite = [&](const char* channel, double value) {
        if (!std::isfinite(value)) {
          fail("OslSdf '" + it.name + "'." + channel +
               ": expected a finite number");
          return false;
        }
        return true;
      };
      auto positive_finite = [&](const char* channel, double value) {
        if (!std::isfinite(value) || !(value > 0.0)) {
          fail("OslSdf '" + it.name + "'." + channel +
               ": expected a finite value > 0");
          return false;
        }
        return true;
      };
      auto finite_vec = [&](const char* channel, const Vec3& v) {
        return finite(channel, v.x) && finite(channel, v.y) &&
               finite(channel, v.z);
      };
      sdf.bounds_min = s.eval_vec3(it, "boundsMin", sdf.bounds_min);
      sdf.bounds_max = s.eval_vec3(it, "boundsMax", sdf.bounds_max);
      if (!finite_vec("boundsMin", sdf.bounds_min) ||
          !finite_vec("boundsMax", sdf.bounds_max)) {
        return;
      }
      if (!(sdf.bounds_min.x < sdf.bounds_max.x &&
            sdf.bounds_min.y < sdf.bounds_max.y &&
            sdf.bounds_min.z < sdf.bounds_max.z)) {
        fail("OslSdf '" + it.name +
             "': boundsMin must be strictly less than boundsMax on every axis");
        return;
      }
      sdf.epsilon = s.eval_float(it, "epsilon", sdf.epsilon);
      if (!positive_finite("epsilon", sdf.epsilon)) return;
      const long long max_steps = s.eval_int(it, "maxSteps", sdf.max_steps);
      if (max_steps < 1 || max_steps > kSdfMaxSteps) {
        fail("OslSdf '" + it.name + "'.maxSteps: expected 1.." +
             std::to_string(kSdfMaxSteps));
        return;
      }
      sdf.max_steps = int(max_steps);
      sdf.max_distance = s.eval_float(it, "maxDistance", sdf.max_distance);
      if (!positive_finite("maxDistance", sdf.max_distance)) return;
      sdf.power = s.eval_float(it, "power", sdf.power);
      if (!positive_finite("power", sdf.power)) return;
      const long long iterations = s.eval_int(it, "iterations", sdf.iterations);
      if (iterations < 1 || iterations > kSdfMaxIterations) {
        fail("OslSdf '" + it.name + "'.iterations: expected 1.." +
             std::to_string(kSdfMaxIterations));
        return;
      }
      sdf.iterations = int(iterations);
      sdf.center = s.eval_vec3(it, "center", sdf.center);
      if (!finite_vec("center", sdf.center)) return;
      sdf.scale = s.eval_float(it, "scale", sdf.scale);
      if (!positive_finite("scale", sdf.scale)) return;
      sdf.bailout = s.eval_float(it, "bailout", sdf.bailout);
      if (!positive_finite("bailout", sdf.bailout)) return;
      const Vec3 julia =
          s.eval_vec3(it, "juliaC",
                      Vec3{sdf.julia_c[0], sdf.julia_c[1], sdf.julia_c[2]});
      sdf.julia_c[0] = julia.x;
      sdf.julia_c[1] = julia.y;
      sdf.julia_c[2] = julia.z;
      sdf.julia_c[3] = s.eval_float(it, "juliaW", sdf.julia_c[3]);
      // The Koch prism keeps its slab half-thickness in julia_c[0] and the
      // Koch surface its shell half-thickness there (neither program uses
      // the slot otherwise); the dedicated channel wins over the generic
      // juliaC colour the packet also sends. The Menger sponge does the same
      // with its fold period (the catalogue's "fold offset"); an older plan
      // without the channel keeps the classic 2.
      if (sdf.program == kSdfKochProgram ||
          sdf.program == kSdfKochSurfaceProgram ||
          sdf.program == kSdfPeriodicSurfaceProgram ||
          sdf.program == kSdfPlanarReliefProgram) {
        sdf.julia_c[0] =
            s.eval_float(it, "halfThickness", sdf.julia_c[0]);
      } else if (sdf.program == kSdfMengerProgram) {
        sdf.julia_c[0] = s.eval_float(it, "foldOffset", 2.0);
      }
      for (double value : sdf.julia_c) {
        if (!finite("juliaC", value)) return;
      }
      sdf.fold_scale = s.eval_float(it, "foldScale", sdf.fold_scale);
      sdf.min_radius = s.eval_float(it, "minRadius", sdf.min_radius);
      sdf.fixed_radius = s.eval_float(it, "fixedRadius", sdf.fixed_radius);
      sdf.step_scale = s.eval_float(it, "stepScale", sdf.step_scale);
      sdf.inversion_radius =
          s.eval_float(it, "inversionRadius", sdf.inversion_radius);
      sdf.similarity_scale =
          s.eval_float(it, "similarityScale", sdf.similarity_scale);
      sdf.box_limit = s.eval_float(it, "boxLimit", sdf.box_limit);
      if (!finite("foldScale", sdf.fold_scale) ||
          !finite("minRadius", sdf.min_radius) ||
          !finite("fixedRadius", sdf.fixed_radius) ||
          !finite("stepScale", sdf.step_scale) ||
          !finite("inversionRadius", sdf.inversion_radius) ||
          !finite("similarityScale", sdf.similarity_scale) ||
          !finite("boxLimit", sdf.box_limit)) {
        return;
      }
      const long long variant = s.eval_int(it, "variant", sdf.variant);
      if (variant < 0 || variant >= kSdfQuatVariantCount) {
        fail("OslSdf '" + it.name + "'.variant: expected 0.." +
             std::to_string(kSdfQuatVariantCount - 1));
        return;
      }
      sdf.variant = int(variant);
      // The periodic surfaces reuse the variant lane for their surface kind
      // (gyroid, Schwarz P/D), a program-specific channel so the quaternion
      // `variant` stays its own thing in the packet.
      if (sdf.program == kSdfPeriodicSurfaceProgram) {
        const long long surface =
            s.eval_int(it, "surfaceKind", kSdfPeriodicGyroid);
        if (surface < 0 || surface >= kSdfPeriodicSurfaceCount) {
          fail("OslSdf '" + it.name + "'.surfaceKind: expected 0.." +
               std::to_string(kSdfPeriodicSurfaceCount - 1) +
               " (0 gyroid, 1 Schwarz P, 2 Schwarz D)");
          return;
        }
        sdf.variant = int(surface);
      }
      // The planar reliefs reuse the same lane for their set (Mandelbrot,
      // Burning Ship, Tricorn, Celtic, Buffalo), again a program-specific
      // channel so the quaternion `variant` stays its own thing.
      if (sdf.program == kSdfPlanarReliefProgram) {
        const long long planar =
            s.eval_int(it, "planarKind", kSdfPlanarMandelbrot);
        if (planar < 0 || planar >= kSdfPlanarCount) {
          fail("OslSdf '" + it.name + "'.planarKind: expected 0.." +
               std::to_string(kSdfPlanarCount - 1) +
               " (0 Mandelbrot, 1 Burning Ship, 2 Tricorn, 3 Celtic, "
               "4 Buffalo)");
          return;
        }
        sdf.variant = int(planar);
      }
      const long long polyhedron =
          s.eval_int(it, "polyhedron", sdf.polyhedron);
      if (polyhedron < 0 || polyhedron >= kSdfPolyhedronCount) {
        fail("OslSdf '" + it.name + "'.polyhedron: expected 0.." +
             std::to_string(kSdfPolyhedronCount - 1));
        return;
      }
      sdf.polyhedron = int(polyhedron);
      // The Mandelbox's optional per-iteration rotation rides julia_c, which
      // the program does not otherwise use: xyz is the axis, w the angle in
      // radians. `boxRotation` carries the axis and `boxRotationAngle` the
      // angle in degrees, so an unset pair stays inert.
      if (sdf.program == kSdfMandelboxProgram) {
        sdf.rotate = s.eval_bool(it, "boxRotationOn", false);
        const Vec3 box_axis = s.eval_vec3(it, "boxRotation", {0, 0, 1});
        const double box_angle =
            s.eval_float(it, "boxRotationAngle", 0.0) * (M_PI / 180.0);
        if (!finite_vec("boxRotation", box_axis) ||
            !finite("boxRotationAngle", box_angle)) {
          return;
        }
        sdf.julia_c[0] = box_axis.x;
        sdf.julia_c[1] = box_axis.y;
        sdf.julia_c[2] = box_axis.z;
        sdf.julia_c[3] = box_angle;
      }
      // Phase G / S1: the optional domain warp stack, in application order.
      if (!parse_sdf_warps(s.eval_string(it, "warps", ""), it.name,
                           &sdf.warps, &d.error)) {
        if (err) *err = d.error;
        return;
      }
      if (!(sdf.step_scale >= kSdfStepScaleMin &&
            sdf.step_scale <= kSdfStepScaleMax)) {
        fail("OslSdf '" + it.name +
             "'.stepScale: expected 0.1..1 (a fraction of the distance "
             "estimate)");
        return;
      }
      if (sdf.program == kSdfMengerProgram) {
        if (!std::isfinite(sdf.julia_c[0]) ||
            sdf.julia_c[0] < kSdfMengerFoldOffsetMin ||
            sdf.julia_c[0] > kSdfMengerFoldOffsetMax) {
          fail("OslSdf '" + it.name + "'.foldOffset: expected 1.6..2.4");
          return;
        }
      }
      if (sdf.program == kSdfPeriodicSurfaceProgram) {
        // The frequency rides `power`; the shell half-thickness `julia_c[0]`.
        if (!(sdf.power >= kSdfPeriodicFrequencyMin &&
              sdf.power <= kSdfPeriodicFrequencyMax)) {
          fail("OslSdf '" + it.name +
               "'.frequency: expected 0.25..8 for the periodic surface");
          return;
        }
        if (!std::isfinite(sdf.julia_c[0]) || !(sdf.julia_c[0] > 0.0)) {
          fail("OslSdf '" + it.name + "'.halfThickness: expected > 0");
          return;
        }
      }
      if (sdf.program == kSdfPlanarReliefProgram) {
        // The slab half-thickness rides julia_c[0]; iterations and bailout
        // already passed their generic checks above.
        if (!std::isfinite(sdf.julia_c[0]) || !(sdf.julia_c[0] > 0.0)) {
          fail("OslSdf '" + it.name + "'.halfThickness: expected > 0");
          return;
        }
      }
      if (sdf.program == kSdfJuliaProgram ||
          sdf.program == kSdfQuaternionProgram) {
        if (!std::isfinite(sdf.julia_c[3])) {
          fail("OslSdf '" + it.name + "'.juliaW: expected a finite slice");
          return;
        }
        if (sdf.power < 2.0 || sdf.power > 8.0 ||
            std::fabs(sdf.power - std::round(sdf.power)) > 1e-9) {
          fail("OslSdf '" + it.name +
               "'.power: expected an integer 2..8 for the quaternion "
               "programs");
          return;
        }
      }
      if (sdf.program == kSdfBulbJuliaProgram) {
        if (!std::isfinite(sdf.julia_c[0]) ||
            !std::isfinite(sdf.julia_c[1]) ||
            !std::isfinite(sdf.julia_c[2])) {
          fail("OslSdf '" + it.name + "'.juliaC: expected finite numbers");
          return;
        }
      }
      if (sdf.program == kSdfBicomplexProgram &&
          !std::isfinite(sdf.julia_c[3])) {
        fail("OslSdf '" + it.name + "'.juliaW: expected a finite slice");
        return;
      }
      if (sdf.program == kSdfBicomplexJuliaProgram) {
        // The bicomplex Julia's slice rides `fixedRadius`, which the program
        // does not otherwise use; `julia_c` is its full four-part constant.
        if (!std::isfinite(sdf.fixed_radius)) {
          fail("OslSdf '" + it.name + "'.fixedRadius: expected a finite slice");
          return;
        }
        for (double v : sdf.julia_c) {
          if (!std::isfinite(v)) {
            fail("OslSdf '" + it.name + "'.juliaC: expected finite numbers");
            return;
          }
        }
      }
      if (sdf.program == kSdfJuliaProgram) {
        for (double v : sdf.julia_c) {
          if (!std::isfinite(v)) {
            fail("OslSdf '" + it.name + "'.juliaC: expected finite numbers");
            return;
          }
        }
      }
      if (sdf.program == kSdfMandelboxProgram) {
        if (!std::isfinite(sdf.fold_scale) ||
            std::fabs(sdf.fold_scale) < 1.0) {
          fail("OslSdf '" + it.name +
               "'.foldScale: expected |foldScale| >= 1");
          return;
        }
        if (!(sdf.min_radius > 0.0)) {
          fail("OslSdf '" + it.name + "'.minRadius: expected > 0");
          return;
        }
        if (!(sdf.fixed_radius > sdf.min_radius)) {
          fail("OslSdf '" + it.name +
               "'.fixedRadius: expected greater than minRadius");
          return;
        }
        if (!(sdf.box_limit > 0.0) || !std::isfinite(sdf.box_limit)) {
          fail("OslSdf '" + it.name + "'.boxLimit: expected > 0");
          return;
        }
        if (sdf.rotate) {
          if (!std::isfinite(sdf.julia_c[0]) ||
              !std::isfinite(sdf.julia_c[1]) ||
              !std::isfinite(sdf.julia_c[2]) ||
              !std::isfinite(sdf.julia_c[3])) {
            fail("OslSdf '" + it.name +
                 "'.boxRotation: expected finite numbers");
            return;
          }
        }
      }
      if (sdf.program == kSdfKleinianProgram ||
          sdf.program == kSdfApollonianProgram) {
        if (!(sdf.inversion_radius > 0.0)) {
          fail("OslSdf '" + it.name + "'.inversionRadius: expected > 0");
          return;
        }
        if (!(sdf.similarity_scale > 0.0)) {
          fail("OslSdf '" + it.name + "'.similarityScale: expected > 0");
          return;
        }
        if (!(sdf.min_radius > 0.0)) {
          fail("OslSdf '" + it.name + "'.minRadius: expected > 0");
          return;
        }
        if (!std::isfinite(sdf.julia_c[0]) ||
            !std::isfinite(sdf.julia_c[1]) ||
            !std::isfinite(sdf.julia_c[2])) {
          fail("OslSdf '" + it.name + "'.juliaC: expected finite numbers");
          return;
        }
      }
      if (sdf.program == kSdfKochProgram ||
          sdf.program == kSdfKochSurfaceProgram) {
        if (!std::isfinite(sdf.julia_c[0]) || !(sdf.julia_c[0] > 0.0)) {
          fail("OslSdf '" + it.name + "'.halfThickness: expected > 0");
          return;
        }
      }
      if (sdf.program == kSdfPolyhedralProgram) {
        if (!(sdf.fold_scale > kSdfKifsScaleMin) ||
            !(sdf.fold_scale <= kSdfKifsScaleMax)) {
          fail("OslSdf '" + it.name +
               "'.foldScale: expected > 1 and <= 4 for the polyhedral KIFS");
          return;
        }
        if (!std::isfinite(sdf.julia_c[0]) ||
            !std::isfinite(sdf.julia_c[1]) ||
            !std::isfinite(sdf.julia_c[2])) {
          fail("OslSdf '" + it.name + "'.juliaC: expected finite numbers");
          return;
        }
      }
      if (!resolve_slot(it, {0.55, 0.6, 0.72}, &sdf.material)) return;
      d.sdfs.push_back(sdf);
    } else if (it.type == "MeshRef") {
      int slot = -1;
      if (!resolve_slot(it, {0.7, 0.7, 0.72}, &slot)) return;
      PlanMaterial displacement_mat = d.materials[size_t(slot)];
      // "Displaced" means the bake will actually move vertices: an amount with
      // no texture is a no-op and must not unlock the adaptive ceiling.
      const bool displaced =
          displacement_mat.displacement_amount != 0.0 &&
          displacement_mat.displacement_texture.kind != kTextureNone;
      // The bake samples the height texture now, before the full image load
      // at the end of the plan walk, so an image height loads here (deduped
      // by path when the full load reaches it).
      if (displaced &&
          displacement_mat.displacement_texture.kind == kTextureImage) {
        std::string image_err;
        if (!load_plan_texture_image(
                &d, base_dir, &displacement_mat.displacement_texture,
                &image_err)) {
          fail(image_err);
          return;
        }
      }
      Mat3x4 xform;
      if (!read_mesh_transform(s, it, &xform, &d.error)) {
        if (err) *err = d.error;
        return;
      }
      const Mat3x4 inverse = xform.inverse();
      const bool identity = xform.is_identity();
      const std::string mesh_file = s.eval_string(it, "meshFile", "");
      // Catmull-Clark is evaluated at plan time from the OBJ control cage, so
      // the CPU and Metal backends receive the same baked triangles. A
      // subdivision surface is smooth by default; an explicit
      // `smoothShading` channel still wins.
      const long long subdivision = s.eval_int(it, "subdivisionLevel", 0);
      if (subdivision < 0 || subdivision > 8) {
        fail("MeshRef '" + it.name +
             "'.subdivisionLevel: expected 0..8 (got " +
             std::to_string(subdivision) + ")");
        return;
      }
      // Spectral render-time subdivision (docs/architecture/12 §1). The bridge
      // can hand the frozen LAYR surface to the renderer and ask for further
      // refinement up to the kernel's `P_MAX_SUBD_LEVEL` ceiling. A plain
      // surface is refined uniformly to that ceiling. A *displaced* surface is
      // refined adaptively instead: the baked level stays at the authored
      // Catmull-Clark level, and the remaining ceiling becomes the depth
      // budget for edge splits that the displacement tolerance asks for.
      const bool render_subdivision =
          s.eval_bool(it, "renderSubdivision", false);
      long long bake_level = subdivision;
      int adaptive_depth = 0;
      if (render_subdivision) {
        const Item* ceiling_item = s.find_first("KernelSettings");
        const long long ceiling =
            ceiling_item ? s.eval_int(*ceiling_item, "maxSubdivisionLevel", 0)
                         : 0;
        if (ceiling <= 0) {
          fail("MeshRef '" + it.name +
               "'.renderSubdivision: requires KernelSettings."
               "maxSubdivisionLevel (the render-time subdivision ceiling)");
          return;
        }
        if (ceiling > 8 && !displaced) {
          fail("MeshRef '" + it.name +
               "'.renderSubdivision: KernelSettings.maxSubdivisionLevel " +
               std::to_string(ceiling) +
               " exceeds the native Catmull-Clark limit 8; only a displaced "
               "surface can use the higher adaptive ceiling");
          return;
        }
        if (displaced) {
          // Catmull-Clark stays at the authored level; the rest of the
          // ceiling is spent on adaptive displacement triangles.
          adaptive_depth = int(std::max(0LL, ceiling - subdivision));
        } else if (ceiling > bake_level) {
          bake_level = ceiling;
        }
      }
      // Name the channel that actually raised the level so a rejected cage
      // points at the switch the scene author can change.
      const char* level_channel =
          (render_subdivision && (bake_level > subdivision || adaptive_depth > 0))
              ? "renderSubdivision"
              : "subdivisionLevel";
      const bool smooth =
          s.eval_bool(it, "smoothShading", bake_level > 0);
      if (!mesh_file.empty()) {
        std::string path = mesh_file;
        // resolve: as-given first (cwd-relative), else relative to the scene
        if (FILE* t = std::fopen(path.c_str(), "rb")) {
          std::fclose(t);
        } else {
          std::string alt = base_dir + path;
          if (FILE* t2 = std::fopen(alt.c_str(), "rb")) { path = alt; std::fclose(t2); }
        }
        std::vector<tetopath::Mesh> loaded;
        std::string gerr;
        if (bake_level > 0) {
          std::vector<PolyMesh> cages;
          if (!tetopath::load_mesh_cage(path, &cages, &gerr)) {
            fail("MeshRef '" + it.name + "'." + level_channel + ": " + gerr);
            return;
          }
          for (const PolyMesh& cage : cages) {
            Mesh subdivided = catmull_clark(cage, int(bake_level));
            if (!subdivided.tris.empty()) loaded.push_back(std::move(subdivided));
          }
        } else if (!tetopath::load_mesh(path, &loaded, &gerr)) {
          fail("mesh load: " + gerr);
          return;
        }
        // Phase H texture displacement (docs/architecture/12 §1) is baked
        // here, in object space, before any placement transform. Both
        // backends therefore receive the same displaced triangles. When
        // `renderSubdivision` raised the ceiling, the remaining depth is spent
        // on adaptive split passes; the authored Catmull-Clark level stays the
        // uniform base so the cage's smooth shape is unchanged.
        std::vector<DisplacementStats> loaded_stats(loaded.size());
        // D2/D3/D8 — the resolved sampling fields travel with the bake. They
        // do not change the triangle count; they select the UV set, bound the
        // intended detail, and reconstruct the height field.
        DisplacementSampling sampling;
        sampling.uv_set = displacement_mat.displacement_uv_set;
        sampling.lod = displacement_mat.displacement_lod;
        sampling.filter = displacement_mat.displacement_filter;
        sampling.filter_radius = displacement_mat.displacement_filter_radius;
        sampling.clamp = displacement_mat.displacement_clamp;
        if (displaced) {
          if (loaded.empty()) {
            fail("MeshRef '" + it.name +
                 "': displacement requires a loaded mesh");
            return;
          }
          for (size_t mi = 0; mi < loaded.size(); ++mi) {
            Mesh& m = loaded[mi];
            DisplacementTessellation tess;
            const DisplacementTessellation* tess_ptr = nullptr;
            if (adaptive_depth > 0) {
              tess.max_depth = adaptive_depth;
              tess.triangle_budget = kDisplacementTriangleBudget;
              // Match the mesh's scale, with a floor tied to the displacement
              // amount so a nearly flat displacement still gets some detail.
              tess.tolerance = std::max(
                  0.01 * std::fabs(displacement_mat.displacement_amount),
                  1e-4 * mesh_diagonal(m));
              tess_ptr = &tess;
            }
            displace_mesh(&m, displacement_mat.displacement_texture,
                          displacement_mat.displacement_amount,
                          displacement_mat.displacement_zero,
                          displacement_mat.displacement_direction, &d.images,
                          tess_ptr, &loaded_stats[mi], &sampling);
          }
        }
        for (size_t mi = 0; mi < loaded.size(); ++mi) {
          Mesh& m = loaded[mi];
          PlanMesh pm;
          if (identity) {
            pm.mesh = std::make_shared<Mesh>(std::move(m));
          } else {
            pm.mesh = std::make_shared<Mesh>(transform_mesh(m, xform));
          }
          pm.material = slot;
          pm.item_id = it.id;
          pm.name = it.name;
          pm.collection = s.eval_string(it, "collection", "");
          pm.world_to_object = inverse;
          pm.smooth_shading = smooth;
          pm.displacement_triangles_before = loaded_stats[mi].triangles_before;
          pm.displacement_triangles_after = loaded_stats[mi].triangles_after;
          pm.displacement_levels = loaded_stats[mi].levels;
          pm.displacement_budget_limited = loaded_stats[mi].budget_limited;
          pm.displacement_depth_limited = loaded_stats[mi].depth_limited;
          pm.displacement_uv_set = sampling.uv_set;
          pm.displacement_lod = sampling.lod;
          pm.displacement_filter = sampling.filter;
          pm.displacement_filter_radius = sampling.filter_radius;
          pm.displacement_system = displacement_mat.displacement_system;
          pm.displacement_clamp = sampling.clamp;
          // Phase 4.4: rewrite the loaded mesh's `usemtl`/MATR name slots into
          // resolved plan material slots. Every triangle keeps the shape
          // material unless its own name resolves, so the flag is only raised
          // once at least one face actually selected a different surface.
          if (!pm.mesh->tri_material.empty() &&
              !pm.mesh->material_names.empty()) {
            bool any_resolved = false;
            for (size_t t = 0; t < pm.mesh->tris.size(); ++t) {
              int tri_slot = pm.material;
              if (t < pm.mesh->tri_material.size()) {
                const int name_slot = pm.mesh->tri_material[t];
                if (name_slot >= 0 &&
                    static_cast<size_t>(name_slot) <
                        pm.mesh->material_names.size()) {
                  const int resolved = resolve_named_slot(
                      pm.mesh->material_names[static_cast<size_t>(name_slot)]);
                  if (resolved >= 0) {
                    tri_slot = resolved;
                    any_resolved = true;
                  }
                }
              }
              pm.mesh->tris[t].mat = tri_slot;
            }
            pm.per_triangle_materials = any_resolved;
          }
          d.meshes.push_back(std::move(pm));
        }
      }
    } else if (it.type == "Volume") {
      // TV0: one render item, no material, no surface placement. A second
      // volume is a loud plan error (overlap semantics are a later slice).
      if (!d.volumes.empty()) {
        fail("scene has more than one Volume item ('" + d.volumes.front().name +
             "' and '" + it.name + "'); only one is supported");
        return;
      }
      std::string volume_err;
      if (!resolve_plan_volume(s, it, base_dir, frame_index, &d,
                               &volume_err)) {
        fail(volume_err);
        return;
      }
    } else if (it.type == "SunLight") {
      // Scene convention: `direction` is the direction the light travels (a
      // directional-light vector, usually pointing down). The transport code
      // wants the vector toward the light, so invert it once here; both
      // backends consume EnginePlan::sun_dir as "to light".
      d.sun_present = true;
      d.light_count_total += 1;
      d.sun_dir = (s.eval_vec3(it, "direction", {0, -1, 0}) * -1.0).normalize();
      Vec3 color = s.eval_vec3(it, "color", {1, 1, 1});
      const double temp = s.eval_float(it, "temperature", 0.0);
      if (temp > 0.0) color = color * kelvin_rgb(temp);
      d.sun_color = color;
      d.sun_intensity = s.eval_float(it, "intensity", 1.0) *
                        std::pow(2.0, std::max(-20.0, std::min(20.0,
                            s.eval_float(it, "exposure", 0.0)))) *
                        group_multiplier(it);
      d.sun_active = active_light(it);
      d.sun_shadows = s.eval_bool(it, "shadows", true);
      d.sun_visible = s.eval_bool(it, "visible", true);
      d.sun_shadow_softness = s.eval_float(it, "shadowSoftness", 0.0);
      d.sun_shadow_bias = s.eval_float(it, "shadowBias", 0.0);
      d.sun_include = s.eval_string(it, "include", "");
      d.sun_exclude = s.eval_string(it, "exclude", "");
      d.sun_role = s.eval_string(it, "role", "Sun");
      d.sun_group = s.eval_string(it, "group", "");
    } else if (it.type == "SkyLight") {
      saw_environment_item = true;
      RawEnvironmentLayer layer;
      PlanEnvironment& env = layer.env;
      env.present = true;
      env.sky = s.eval_vec3(it, "skyColor", {0.2, 0.3, 0.5});
      env.ground = s.eval_vec3(it, "groundColor", {0.02, 0.02, 0.02});
      env.intensity = s.eval_float(it, "intensity", 1.0);
      env.tint = s.eval_vec3(it, "tint", {1, 1, 1});
      env.rotation_deg = s.eval_float(it, "rotation", 0.0);
      env.background_visible = s.eval_bool(it, "backgroundVisible", true);
      env.background_intensity = s.eval_float(it, "backgroundIntensity", 1.0);
      env.background_color = s.eval_vec3(it, "backgroundColor", {0, 0, 0});
      env.procedural = s.eval_bool(it, "proceduralSky", false);
      env.sun_size_deg = s.eval_float(it, "sunSize", 0.5);
      if (const Channel* horizon = it.find("horizonColor")) {
        env.has_horizon = true;
        env.horizon = horizon->type == Channel::kColor ||
                              horizon->type == Channel::kVec3
                          ? horizon->v
                          : s.eval_vec3(it, "horizonColor", env.sky);
      }
      if (it.find("zenithColor") != nullptr || it.find("nadirColor") != nullptr) {
        env.four_color = true;
        env.zenith = s.eval_vec3(it, "zenithColor", env.sky);
        env.nadir = s.eval_vec3(it, "nadirColor", env.ground);
        env.sky_exponent =
            std::max(0.0, s.eval_float(it, "skyExponent", 4.0));
        env.ground_exponent =
            std::max(0.0, s.eval_float(it, "groundExponent", 4.0));
      }
      const std::string hdri = s.eval_string(it, "environment", "");
      if (!hdri.empty()) {
        env.hdri = true;
        env.hdri_path = hdri;
      }
      env.advanced = env.hdri || env.procedural ||
                     std::fabs(env.rotation_deg) > 1e-12 ||
                     env.tint.x != 1.0 || env.tint.y != 1.0 ||
                     env.tint.z != 1.0 || !env.background_visible ||
                     env.background_intensity != 1.0 || env.has_horizon ||
                     env.four_color;
      const long long aspects = s.eval_int(it, "aspects", 0xF);
      layer.aspects = static_cast<unsigned>(aspects) & 0xFu;
      // The legacy mirror keeps the topmost layer's values (last item before
      // the stack walk is the bottom; the first is the top). It is used only
      // by host stats and legacy callers, never by transport selection.
      if (raw_environments.empty()) {
        d.environment = env;
        d.sky = env.sky;
        d.ground = env.ground;
        d.sky_intensity = env.intensity;
      }
      if (s.eval_bool(it, "enabled", true))
        raw_environments.push_back(std::move(layer));
      else {
        // A disabled layer masks nothing, but it still marks the legacy
        // environment as present for callers that only ask whether a stack
        // item exists.
        d.environment.present = true;
      }
    } else if (it.type == "PointLight") {
      add_plan_light(it, kPlanLightPoint);
    } else if (it.type == "SpotLight") {
      add_plan_light(it, kPlanLightSpot);
    } else if (it.type == "DirectionalLight") {
      add_plan_light(it, kPlanLightDirectional);
    } else if (it.type == "AreaLight" || it.type == "EmissiveObject") {
      add_plan_light(it, kPlanLightArea);
    } else if (it.type == "LightGroup") {
      // Consumed by the prepass; it contributes no geometry.
    } else if (it.type == "LightBlocker") {
      PlanBlocker b;
      b.name = it.name;
      b.center = s.eval_vec3(it, "position", {0, 1, 0});
      Vec3 dir = s.eval_vec3(it, "direction", {0, 0, 1});
      if (dir.len() < 1e-9) dir = {0, 0, 1};
      b.normal = dir.normalize();
      Vec3 up_hint = s.eval_vec3(it, "up", {0, 1, 0});
      if (std::fabs(b.normal.dot(up_hint.normalize())) > 0.999) up_hint = {1, 0, 0};
      b.right = cross(b.normal, up_hint).normalize();
      b.up = cross(b.right, b.normal).normalize();
      b.half_x = std::max(0.0, s.eval_float(it, "width", 1.0)) * 0.5;
      b.half_y = std::max(0.0, s.eval_float(it, "height", 1.0)) * 0.5;
      b.opacity = std::max(0.0, std::min(1.0, s.eval_float(it, "opacity", 1.0)));
      d.blockers.push_back(std::move(b));
    }
  }
  // Flatten the stack once (docs/design/62 §4). For each aspect independently,
  // the first enabled layer that claims it wins; later layers cannot fall
  // through a claimed bit, even when the winning record is black.
  {
    PlanEnvironmentSet& set = d.environments;
    if (!saw_environment_item) {
      // No SkyLight item at all: preserve the historical engine default
      // environment (all aspects, basic sky/ground from EnginePlan).
      PlanEnvironment legacy;
      legacy.present = false;
      legacy.selected = true;
      legacy.emits = true;
      legacy.sky = d.sky;
      legacy.ground = d.ground;
      legacy.intensity = d.sky_intensity;
      for (PlanEnvironment& slot : set.aspect) slot = legacy;
      set.selected_mask = 0xFu;
      set.emit_mask = 0xFu;
      d.environment = legacy;
      d.environment.present = false;
    } else {
      for (const RawEnvironmentLayer& layer : raw_environments) {
        const bool emits = plan_environment_has_radiance(layer.env);
        for (int aspect = 0; aspect < 4; ++aspect) {
          const unsigned bit = 1u << unsigned(aspect);
          if ((layer.aspects & bit) == 0) continue;
          PlanEnvironment& slot = set.aspect[aspect];
          if (slot.selected) continue;
          slot = layer.env;
          slot.selected = true;
          slot.emits = emits;
          set.selected_mask |= bit;
          if (emits) set.emit_mask |= bit;
        }
      }
      // With no enabled layer, every slot stays unselected: all aspects are
      // black (a mask, not a fall-through).
    }
  }
  if (d.error.empty()) {
    std::string osl_err;
    if (!compile_plan_osl_programs(s, base_dir, &d, &osl_err)) fail(osl_err);
  }
  if (d.error.empty()) {
    std::string post_err;
    if (!build_post_settings(s, &d.post, &post_err)) fail(post_err);
  }
  if (d.error.empty()) {
    std::string image_err;
    if (!load_plan_images(&d, base_dir, &image_err)) fail(image_err);
  }
  // N3 opacity v1 (docs/design/19 §5): constant alpha-tested coverage. Drop
  // geometry whose resolved material is below its cutoff here, before the
  // light table, BVH, and acceleration structures are built. Both backends
  // therefore keep a binary hit path, and an invisible mesh contributes no
  // emissive-triangle light. Per-triangle subset meshes cull by `Tri::mat`;
  // single-material meshes use the shape slot.
  if (d.error.empty()) {
    auto visible_slot = [&](int slot) {
      return slot >= 0 && slot < int(d.materials.size()) &&
             plan_material_visible(d.materials[size_t(slot)]);
    };
    if (d.has_sphere) d.has_sphere = visible_slot(d.sphere.material);
    d.planes.erase(
        std::remove_if(d.planes.begin(), d.planes.end(),
                       [&](const PlanPlane& p) {
                         return !visible_slot(p.material);
                       }),
        d.planes.end());
    d.sdfs.erase(std::remove_if(d.sdfs.begin(), d.sdfs.end(),
                                [&](const PlanSdf& s) {
                                  return !visible_slot(s.material);
                                }),
                 d.sdfs.end());
    for (auto it = d.meshes.begin(); it != d.meshes.end();) {
      PlanMesh& pm = *it;
      if (pm.per_triangle_materials) {
        std::vector<Tri>& tris = pm.mesh->tris;
        tris.erase(std::remove_if(tris.begin(), tris.end(),
                                  [&](const Tri& t) {
                                    return !visible_slot(t.mat);
                                  }),
                   tris.end());
        if (tris.empty()) {
          it = d.meshes.erase(it);
          continue;
        }
      } else if (!visible_slot(pm.material)) {
        it = d.meshes.erase(it);
        continue;
      }
      ++it;
    }
  }
  // A volume is a renderable item even though TV0 has no transport for it:
  // plan-build gates must accept it so payload/field validation can be
  // exercised. The render entry points refuse to trace it until TV1.
  if (!d.has_sphere && d.planes.empty() && d.sdfs.empty() && d.meshes.empty() &&
      d.volumes.empty() && !d.environment.present && !d.sun_present)
    fail("scene has no renderable shapes");
}

// ── intersect ───────────────────────────────────────────────────────────────

struct Hit {
  bool hit = false;
  double t = 1e30;
  Vec3 p, n;        // scene-space position and geometric normal
  Vec3 sn;          // smooth shading normal (mesh only, docs/architecture/10 §2)
  Vec3 rn;          // nearest crease-edge rounded normal (mesh only, zero = none)
  double rd = 1e30; // distance to that crease edge
  Vec3 object_p;    // hit in the owning mesh's object space (scene for analytic)
  Vec2 uv;          // interpolated mesh UV (0,0 for analytic shapes)
  const Tri* tri = nullptr;  // hit triangle for the UV tangent frame (mesh only)
  int material = -1;
  int mesh = -1;    // PlanMesh index, -1 for analytic shapes
  const std::string* object_name = nullptr;
  const std::string* object_collection = nullptr;
};

void ray_plane(const Ray& r, const PlanPlane& p, Hit* best) {
  if (std::fabs(r.d.y) < 1e-9) return;
  double t = (p.y - r.o.y) / r.d.y;
  if (t < 1e-3 || t >= best->t) return;
  best->hit = true;
  best->t = t;
  best->p = r.o + r.d * t;
  best->p.y = p.y;  // exact on-plane coordinate (checker parity at y=0)
  best->n = {0, r.d.y > 0 ? -1.0 : 1.0, 0};
  best->object_p = best->p;
  best->uv = {};
  best->tri = nullptr;
  best->material = p.material;
  best->mesh = -1;
  best->object_name = &p.name;
  best->object_collection = &p.collection;
}

void ray_sphere(const Ray& r, const PlanSphere& sp, Hit* best) {
  Vec3 oc = r.o - sp.c;
  double b = oc.dot(r.d);
  double c = oc.dot(oc) - sp.r * sp.r;
  double disc = b * b - c;
  if (disc < 0) return;
  double sd = std::sqrt(disc);
  double t = -b - sd;
  if (t < 1e-3) t = -b + sd;
  if (t < 1e-3 || t >= best->t) return;
  best->hit = true;
  best->t = t;
  best->p = r.o + r.d * t;
  best->n = (best->p - sp.c).normalize();
  best->object_p = best->p;
  best->uv = {};
  best->tri = nullptr;
  best->material = sp.material;
  best->mesh = -1;
  best->object_name = &sp.name;
  best->object_collection = &sp.collection;
}

// Procedural SDF hit (M0). The bound box is tested first; the march, normal,
// and shadow query live in osl_sdf.h so the smoke test can gate the same math
// the transport uses.
void ray_sdf(const Ray& r, const PlanSdf& s, Hit* best) {
  double t = 0.0;
  if (!sdf_march(s, r, 1e-3, best->t, &t)) return;
  best->hit = true;
  best->t = t;
  best->p = r.o + r.d * t;
  best->n = sdf_normal(s, best->p);
  best->sn = best->n;
  best->object_p = best->p;
  best->uv = {};
  best->tri = nullptr;
  best->material = s.material;
  best->mesh = -1;
  best->object_name = &s.name;
  best->object_collection = &s.collection;
}

void ray_mesh_ref(const Ray& r, const PlanMesh& m, int mesh_index, Hit* best) {
  MeshHit mh;
  if (!ray_mesh(r, *m.mesh, &mh)) return;
  if (mh.t >= best->t) return;
  best->hit = true;
  best->t = mh.t;
  best->p = r.o + r.d * mh.t;
  best->n = mh.n;
  best->sn = mh.sn;
  best->rn = mh.rn;
  best->rd = mh.rd;
  best->object_p = m.world_to_object.point(best->p);
  best->uv = mh.uv;
  best->tri = mh.tri_idx >= 0 && mh.tri_idx < int(m.mesh->tris.size())
                  ? &m.mesh->tris[size_t(mh.tri_idx)]
                  : nullptr;
  // Phase 4.4: a subset mesh shades with the hit triangle's resolved slot;
  // everything else keeps the shape-level material.
  best->material = m.per_triangle_materials ? mh.mat : m.material;
  best->mesh = mesh_index;
  best->object_name = &m.name;
  best->object_collection = &m.collection;
}

// Shadow-ray material gate: only a transmissive Specular with fakeShadows
// lets the ray pass. Everything else blocks, including an invalid slot.
bool material_blocks_shadow(const EnginePlan& d, int index) {
  if (index < 0 || index >= int(d.materials.size())) return true;
  return plan_material_blocks_shadow(d.materials[size_t(index)]);
}

// Any-hit query for direct-light visibility. An opaque hit anywhere along the
// ray blocks the sun, so the old closest-hit + bounded re-trace is replaced by
// a per-shape early-out: fake-shadow meshes are skipped entirely and opaque
// meshes use the BVH any-hit traversal. This is equivalent to the documented
// binary fake-shadow semantics and avoids the four full scene walks.
bool occluded(const EnginePlan& d, const Ray& r, double max_t = 1e30) {
  if (d.has_sphere && material_blocks_shadow(d, d.sphere.material)) {
    Hit h;
    ray_sphere(r, d.sphere, &h);
    if (h.hit && h.t < max_t) return true;
  }
  for (const auto& p : d.planes) {
    if (!material_blocks_shadow(d, p.material)) continue;
    Hit h;
    ray_plane(r, p, &h);
    if (h.hit && h.t < max_t) return true;
  }
  for (const auto& s : d.sdfs) {
    if (!material_blocks_shadow(d, s.material)) continue;
    if (sdf_occluded(s, r, max_t)) return true;
  }
  for (const auto& m : d.meshes) {
    if (!material_blocks_shadow(d, m.material)) continue;
    if (ray_mesh_any(r, *m.mesh, max_t)) return true;
  }
  return false;
}

// Oriented rectangular blocker (flag / negative fill). Returns the hit
// distance on a front or back face; blockers are one-sided in appearance but
// block from either side.
bool ray_blocker(const Ray& r, const PlanBlocker& b, double* t_out) {
  const double denom = r.d.dot(b.normal);
  if (std::fabs(denom) < 1e-9) return false;
  const double t = (b.center - r.o).dot(b.normal) / denom;
  if (t <= 1e-4) return false;
  const Vec3 p = r.o + r.d * t - b.center;
  if (std::fabs(p.dot(b.right)) > b.half_x) return false;
  if (std::fabs(p.dot(b.up)) > b.half_y) return false;
  *t_out = t;
  return true;
}

// Visibility in 0..1: shadow-casting geometry plus partial blockers. A
// blocker with opacity 0.4 leaves 60% of the light. This is a deterministic
// transmittance, not a stochastic shadow sample.
double light_visibility(const EnginePlan& d, const Ray& ray, double max_t) {
  if (occluded(d, ray, max_t)) return 0.0;
  double transmittance = 1.0;
  for (const PlanBlocker& b : d.blockers) {
    double t = 0.0;
    if (ray_blocker(ray, b, &t)) {
      if (t > max_t) continue;
      transmittance *= 1.0 - b.opacity;
      if (transmittance <= 1e-6) return 0.0;
    }
  }
  return transmittance;
}

// ── Phase B1a transmission math (docs/architecture/08 §3) ──────────────────
// One formula set, mirrored formula-for-formula in MSL.

double schlick_f0(double ior) {
  const double r = (ior - 1.0) / (ior + 1.0);
  return r * r;
}

// A transmissive surface derives its dielectric F0 from the interior IOR
// instead of the specular amount; Specular Tint colours that F0 the same way
// it colours the constant path.
Vec3 dielectric_f0_colored(const PlanMaterial& mat) {
  const double f0 = schlick_f0(mat.ior);
  return Vec3{f0 * mat.specular_color.x, f0 * mat.specular_color.y,
              f0 * mat.specular_color.z};
}

// x^5 without a libm call: the Schlick term is on every shaded hit.
inline double pow5(double x) {
  const double x2 = x * x;
  return x2 * x2 * x;
}

double schlick(double f0, double cos_) {
  const double c = std::max(0.0, std::min(1.0, cos_));
  return f0 + (1.0 - f0) * pow5(1.0 - c);
}

// Refract d about n_eff (n_eff must oppose d). Returns false on total
// internal reflection.
bool refract_dir(const Vec3& d, const Vec3& n_eff, double eta, Vec3* out) {
  const double cos_i = std::max(0.0, -d.dot(n_eff));
  const double k = 1.0 - eta * eta * (1.0 - cos_i * cos_i);
  if (k < 0.0) return false;
  *out = (d * eta + n_eff * (eta * cos_i - std::sqrt(k))).normalize();
  return true;
}

Vec3 reflect_dir(const Vec3& d, const Vec3& n_eff) {
  return (d + n_eff * (-2.0 * d.dot(n_eff))).normalize();
}

// Beer's law with the observed zero rule: depth > 0 tints by color^(t/depth)
// per channel; depth == 0 applies the tint constantly.
Vec3 beer_tint(const Vec3& color, double depth, double dist) {
  if (depth <= 0.0) return color;
  return {std::pow(color.x, dist / depth), std::pow(color.y, dist / depth),
          std::pow(color.z, dist / depth)};
}

bool is_transmissive(const PlanMaterial& m) {
  return m.model == kMaterialSpecular && m.transmission > 0.0;
}

// Mirrors finite3() in src/gpu/kernels.metal. Non-finite transport values
// must never reach the accumulator; every check is a no-op on finite paths.
inline bool finite3(const Vec3& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// ── Phase B1b dispersion (docs/architecture/09 §2/§3) ──────────────────────
// 8 fixed wavelength bands uniformly covering 380-720 nm; band centers are
// 380 + (j + 0.5) * 42.5 nm. The gain table is tetopath's own approximate
// visible-spectrum ramp, normalized per channel so the mean across all 8
// bands is exactly white.

constexpr int kDispersionBands = 8;

Vec3 band_gain(int band) {
  static const Vec3 kGain[kDispersionBands] = {
      {1.12821, 0.00000, 2.00000}, {0.30769, 0.37500, 2.23529},
      {0.10256, 1.12500, 2.00000}, {0.10256, 2.00000, 1.05882},
      {0.92308, 2.12500, 0.23529}, {1.84615, 1.50000, 0.11765},
      {1.94872, 0.62500, 0.11765}, {1.64103, 0.25000, 0.23529}};
  return kGain[band];
}

bool is_dispersive(const PlanMaterial& m) {
  return m.dispersion_mode != 0 && m.dispersion_b > 0.0;
}

// n_used(lambda_band) = n_d + scale * (A + B/lambda^2 - n_d).
double dispersion_ior(const PlanMaterial& m, int band) {
  const double lambda = 380.0 + (band + 0.5) * 42.5;
  const double n = m.dispersion_a + m.dispersion_b / (lambda * lambda);
  return m.ior + m.dispersion_scale * (n - m.ior);
}

Vec3 sky_color(const Vec3& dir, const Vec3& sky, const Vec3& ground) {
  const double up = std::max(0.0, dir.y * 0.5 + 0.5);
  return sky * up + ground * (1.0 - up);
}

// Oren-Nayar's sigma (docs/architecture/10 §4). The channel has its own
// roughness; -1 means it was not authored, and the model keeps the historical
// fallback to the glossy roughness so older scenes are unchanged.
static double effective_diffuse_roughness(const PlanMaterial& material,
                                          double glossy_roughness) {
  return material.diffuse_roughness >= 0.0 ? material.diffuse_roughness
                                           : glossy_roughness;
}

// GGX specular (Smith-Schlick style proxy) for glossy lobe; diffuse is either
// Lambert or Oren-Nayar (Phase B2a, docs/architecture/10 §4; the standard
// A+B simplification, tetopath's own sigma mapping). Roughness and F0 arrive per
// hit so scalar textures can drive them.
// `diffuse_scale` weights the diffuse term only (B1a: transmissive
// materials scale diffuse by 1 - transmission; the GGX lobe is unscaled).
// Phase B2b (docs/architecture/11): a sheen grazing lobe and a coat dielectric
// lobe are added here (direct sun only, like the base GGX lobe); coat
// darkening scales every underlying layer.
Vec3 sun_brdf(const Vec3& n, const Vec3& l, const Vec3& v, MaterialModel model,
              double metalness, const Vec3& albedo, double roughness,
              const Vec3& specular, double diffuse_scale, int diffuse_model,
              double diffuse_roughness, const Vec3& sheen_color, double sheen,
              double sheen_roughness, double coat, double coat_roughness,
              double coat_ior, double coat_darkening, const Vec3& coat_n) {
  const double ndl = std::max(0.0, n.dot(l));
  if (ndl <= 0) return {0, 0, 0};
  const double ndv = std::max(0.0, std::min(1.0, n.dot(v)));
  // MaterialX metalness blends a dielectric and a metal lobe. Legacy
  // Diffuse/Metal materials keep metalness 0 and are bit-for-bit unchanged.
  const double metal = model == kMaterialMetal
                           ? 1.0
                           : std::max(0.0, std::min(1.0, metalness));
  // Coat darkening is a linear attenuation of the layers under the coat. At
  // coat = 0 (the default) this is exactly 1.0.
  const double base_scale = 1.0 - coat * coat_darkening;

  // Fast path: the overwhelmingly common Lambert-only hit. Skip the
  // microfacet setup, half-vector normalize, and all layer branches.
  if (model == kMaterialDiffuse && diffuse_model == 0 && sheen <= 0.0 &&
      coat <= 0.0) {
    return albedo * (ndl / M_PI) * diffuse_scale * base_scale;
  }

  Vec3 base{0, 0, 0};
  if (model != kMaterialMetal) {
    const Vec3 diffuse_albedo = albedo * (1.0 - metal);
    if (diffuse_model == 1 && diffuse_roughness > 0.0) {
      // Oren-Nayar: sigma = diffuse_roughness * pi/2; the geometric term stays
      // in its stable algebraic form (denominator > 0 because ndl > 0 above).
      const double sigma = diffuse_roughness * (M_PI / 2.0);
      const double sigma2 = sigma * sigma;
      const double A = 1.0 - sigma2 / (2.0 * (sigma2 + 0.33));
      const double B = 0.45 * sigma2 / (sigma2 + 0.09);
      const Vec3 lp = l - n * ndl;
      const Vec3 vp = v - n * ndv;
      const double lp_len = lp.len(), vp_len = vp.len();
      const double cos_phi =
          (lp_len > 0 && vp_len > 0)
              ? std::max(0.0, lp.dot(vp) / (lp_len * vp_len))
              : 0.0;
      const double sin_tan = std::sqrt(1.0 - ndl * ndl) *
                             std::sqrt(1.0 - ndv * ndv) /
                             std::max(ndl, ndv);
      base = diffuse_albedo * (1.0 / M_PI) *
             (A + B * cos_phi * sin_tan) * ndl * diffuse_scale;
    } else {
      base = diffuse_albedo * (ndl / M_PI) * diffuse_scale;
    }
  }

  // The base specular lobe and the coat share the same half vector when the
  // coat normal is unperturbed (the default). A bump/normal-mapped coat needs
  // its own ndl/ndh/vdh terms computed from the coat normal, while the base
  // lobe keeps the base shading normal.
  const bool has_spec = model != kMaterialDiffuse || metal > 0.0;
  const bool has_coat = coat > 0.0;
  const bool coat_same = coat_n.x == n.x && coat_n.y == n.y &&
                         coat_n.z == n.z;
  Vec3 hv;
  double ndh = 0.0, vdh = 0.0;
  if (has_spec || has_coat) {
    hv = (v + l).normalize();
    ndh = std::max(0.0, n.dot(hv));
    vdh = std::max(0.0, v.dot(hv));
  }

  if (has_spec) {
    double a = std::max(1e-3, roughness * roughness);
    double a2 = a * a;
    double dt = (ndh * ndh) * (a2 - 1) + 1;
    double D = a2 / (M_PI * dt * dt);
    double G = 2.0 * ndh / (vdh + a2 * (1.0 - vdh * vdh) + 1e-9);  // schlick-proxy
    Vec3 F0 = model == kMaterialMetal
                  ? albedo
                  : specular;
    if (model == kMaterialSpecular && metal > 0.0) {
      F0 = F0 + (albedo - F0) * metal;
    }
    Vec3 F = F0 + (Vec3{1, 1, 1} - F0) * pow5(1.0 - vdh);
    base = base + F * (D * G * ndl);
  }
  base = base * base_scale;

  // Sheen (docs/architecture/11 §3): a bounded grazing lobe. p maps rough 1
  // to a broad wash (1) and smooth 0 to a tight rim (5).
  if (sheen > 0.0) {
    const double p = 1.0 + 4.0 * (1.0 - sheen_roughness);
    const double g_v = std::pow(1.0 - ndv, p);
    base = base + sheen_color * (sheen * g_v * (ndl / M_PI) * base_scale);
  }

  // Coat (docs/architecture/11 §4, docs/design/19 §3): dielectric GGX with its
  // own roughness and IOR, additive on top of the base. When the coat normal
  // is unperturbed this reuses the shared half-vector terms bit-for-bit.
  if (has_coat) {
    double coat_ndl = ndl;
    double coat_ndh = ndh;
    double coat_vdh = vdh;
    if (!coat_same) {
      coat_ndl = std::max(0.0, coat_n.dot(l));
      if (coat_ndl <= 0.0) return base;
      const Vec3 coat_hv = (v + l).normalize();
      coat_ndh = std::max(0.0, coat_n.dot(coat_hv));
      coat_vdh = std::max(0.0, v.dot(coat_hv));
    }
    double a = std::max(1e-3, coat_roughness * coat_roughness);
    double a2 = a * a;
    double dt = (coat_ndh * coat_ndh) * (a2 - 1) + 1;
    double D = a2 / (M_PI * dt * dt);
    double G = 2.0 * coat_ndh /
               (coat_vdh + a2 * (1.0 - coat_vdh * coat_vdh) + 1e-9);
    const double F = schlick(schlick_f0(coat_ior), coat_vdh);
    const double lobe = coat * F * D * G * coat_ndl;
    base = base + Vec3{lobe, lobe, lobe};
  }
  return base;
}

// Diffuse/specular separated BRDF for the analytic lighting lab. The legacy
// SunLight keeps `sun_brdf` so pre-lab images stay exact. The two lobes here
// use the same formulas as `sun_brdf`; only the weighting differs.
void direct_brdf_parts(const Vec3& n, const Vec3& l, const Vec3& v,
                       MaterialModel model, double metalness,
                       const Vec3& albedo, double roughness,
                       const Vec3& specular, double diffuse_scale,
                       int diffuse_model,
                       double diffuse_roughness, const Vec3& sheen_color,
                       double sheen, double sheen_roughness, double coat,
                       double coat_roughness, double coat_ior,
                       double coat_darkening, const Vec3& coat_n, Vec3* diffuse,
                       Vec3* specular_out) {
  Vec3 diff{0, 0, 0}, spec{0, 0, 0};
  const double ndl = std::max(0.0, n.dot(l));
  if (ndl > 0.0) {
    const double ndv = std::max(0.0, std::min(1.0, n.dot(v)));
    const double base_scale = 1.0 - coat * coat_darkening;
    const double metal = model == kMaterialMetal
                             ? 1.0
                             : std::max(0.0, std::min(1.0, metalness));
    if (model != kMaterialMetal) {
      const Vec3 diffuse_albedo = albedo * (1.0 - metal);
      if (diffuse_model == 1 && diffuse_roughness > 0.0) {
        const double sigma = diffuse_roughness * (M_PI / 2.0);
        const double sigma2 = sigma * sigma;
        const double A = 1.0 - sigma2 / (2.0 * (sigma2 + 0.33));
        const double B = 0.45 * sigma2 / (sigma2 + 0.09);
        const Vec3 lp = l - n * ndl;
        const Vec3 vp = v - n * ndv;
        const double lp_len = lp.len(), vp_len = vp.len();
        const double cos_phi = (lp_len > 0 && vp_len > 0)
                                   ? std::max(0.0, lp.dot(vp) / (lp_len * vp_len))
                                   : 0.0;
        const double sin_tan = std::sqrt(1.0 - ndl * ndl) *
                               std::sqrt(1.0 - ndv * ndv) /
                               std::max(ndl, ndv);
        diff = diffuse_albedo * (1.0 / M_PI) * (A + B * cos_phi * sin_tan) *
               ndl * diffuse_scale;
      } else {
        diff = diffuse_albedo * (ndl / M_PI) * diffuse_scale;
      }
    }
    if (model != kMaterialDiffuse || metal > 0.0 || coat > 0.0) {
      const Vec3 hv = (v + l).normalize();
      const double ndh = std::max(0.0, n.dot(hv));
      const double vdh = std::max(0.0, v.dot(hv));
      if (model != kMaterialDiffuse || metal > 0.0) {
        const double a = std::max(1e-3, roughness * roughness);
        const double a2 = a * a;
        const double dt = (ndh * ndh) * (a2 - 1) + 1;
        const double D = a2 / (M_PI * dt * dt);
        const double G = 2.0 * ndh /
                         (vdh + a2 * (1.0 - vdh * vdh) + 1e-9);
        Vec3 F0 = model == kMaterialMetal
                      ? albedo
                      : specular;
        if (model == kMaterialSpecular && metal > 0.0) {
          F0 = F0 + (albedo - F0) * metal;
        }
        const Vec3 F = F0 + (Vec3{1, 1, 1} - F0) * pow5(1.0 - vdh);
        spec = F * (D * G * ndl);
      }
      if (coat > 0.0) {
        const double coat_ndl = std::max(0.0, coat_n.dot(l));
        if (coat_ndl > 0.0) {
          const Vec3 coat_hv = (v + l).normalize();
          const double coat_ndh = std::max(0.0, coat_n.dot(coat_hv));
          const double coat_vdh = std::max(0.0, v.dot(coat_hv));
          const double a = std::max(1e-3, coat_roughness * coat_roughness);
          const double a2 = a * a;
          const double dt = (coat_ndh * coat_ndh) * (a2 - 1) + 1;
          const double D = a2 / (M_PI * dt * dt);
          const double G = 2.0 * coat_ndh /
                           (coat_vdh + a2 * (1.0 - coat_vdh * coat_vdh) + 1e-9);
          const double F = schlick(schlick_f0(coat_ior), coat_vdh);
          const double lobe = coat * F * D * G * coat_ndl;
          spec = spec + Vec3{lobe, lobe, lobe};
        }
      }
    }
    if (sheen > 0.0) {
      const double p = 1.0 + 4.0 * (1.0 - sheen_roughness);
      const double g_v = std::pow(1.0 - ndv, p);
      diff = diff + sheen_color * (sheen * g_v * (ndl / M_PI));
    }
    diff = diff * base_scale;
    spec = spec * base_scale;
  }
  if (diffuse) *diffuse = diff;
  if (specular_out) *specular_out = spec;
}

// ── OV3 light-table sampling (mirrors kernels.metal) ───────────────────────
//
// The CPU oracle and the kernel select from the same float32 CDF, in the same
// draw order, so a parity run sees the same light and the same sample. Keep
// this block and the MSL helpers in `kernels.metal` in lockstep.

struct CpuLightSample {
  bool valid = false;
  bool delta = false;
  int index = -1;
  Vec3 p, n, le, wi;
  double dist = 1e30;
  double pdf_sa = 0.0;
  double p_select = 0.0;
};

int light_taps(const LightTableEntry& e) {
  if (!e.shadows) return 1;
  // A delta light with no softness re-samples the identical point on every
  // tap, so extra taps are duplicate shadow rays. Mirrors the MSL gate in
  // kernels.metal; area/emissive lights keep independent area samples.
  if (e.kind == 0 && e.type != kPlanLightArea && e.shadow_softness <= 0.0)
    return 1;
  return std::max(1, e.shadow_samples);
}

CpuLightSample cpu_sample_light_at(const std::vector<LightTableEntry>& table,
                                   int i, double p_select, const Vec3& ref,
                                   Rng& rng) {
  CpuLightSample ls;
  ls.index = i;
  ls.p_select = p_select;
  if (i < 0 || size_t(i) >= table.size()) return ls;
  const LightTableEntry& L = table[size_t(i)];
  const int taps = light_taps(L);
  ls.le = L.color * L.intensity;

  if (L.kind == 0 && L.type != kPlanLightArea) {
    ls.delta = true;
    if (L.type == kPlanLightDirectional) {
      Vec3 to_light = L.direction * -1.0;
      if (L.shadow_softness > 0.0) {
        const double k = L.shadow_softness * 0.25;
        to_light = (to_light + Vec3{rng.unit() * 2 - 1, rng.unit() * 2 - 1,
                                    rng.unit() * 2 - 1} * k)
                       .normalize();
      }
      ls.wi = to_light;
      ls.p = ref + to_light;
      ls.n = to_light * -1.0;
      ls.dist = 1e30;
      ls.valid = true;
      return ls;
    }
    Vec3 lp = L.position;
    if (L.shadow_softness > 0.0 && taps > 1) {
      const double k = L.shadow_softness * 0.05;
      lp = lp + Vec3{rng.unit() * 2 - 1, rng.unit() * 2 - 1,
                     rng.unit() * 2 - 1} * k;
    }
    const Vec3 dvec = lp - ref;
    ls.dist = std::sqrt(std::max(1e-6, dvec.dot(dvec)));
    ls.wi = dvec * (1.0 / ls.dist);
    ls.p = lp;
    ls.n = ls.wi * -1.0;
    ls.valid = true;
    return ls;
  }

  if (L.kind == 0 && L.type == kPlanLightArea) {
    const double u = rng.unit() * 2.0 - 1.0;
    const double v = rng.unit() * 2.0 - 1.0;
    const Vec3 lp = L.position + L.right * (u * L.size_x) +
                    L.up * (v * L.size_y);
    const Vec3 dvec = lp - ref;
    const double dist2 = std::max(1e-6, dvec.dot(dvec));
    ls.dist = std::sqrt(dist2);
    ls.wi = dvec * (1.0 / ls.dist);
    ls.p = lp;
    ls.n = L.direction;
    double cos_l = ls.n.dot(ls.wi * -1.0);
    if (L.two_sided) cos_l = std::fabs(cos_l);
    if (cos_l <= 1e-6) return ls;
    ls.pdf_sa = p_select * (1.0 / std::max(L.area, 1e-6)) * dist2 / cos_l;
    ls.valid = true;
    return ls;
  }

  if (L.kind == 1) {
    double u1 = rng.unit();
    double u2 = rng.unit();
    if (u1 + u2 > 1.0) {
      u1 = 1.0 - u1;
      u2 = 1.0 - u2;
    }
    ls.p = L.v0 + (L.v1 - L.v0) * u1 + (L.v2 - L.v0) * u2;
    const Vec3 dvec = ls.p - ref;
    const double dist2 = std::max(1e-6, dvec.dot(dvec));
    ls.dist = std::sqrt(dist2);
    ls.wi = dvec * (1.0 / ls.dist);
    const Vec3 n = cross(L.v1 - L.v0, L.v2 - L.v0);
    const double len = n.len();
    ls.n = len > 1e-12 ? n * (1.0 / len) : Vec3{0, 1, 0};
    double cos_l = ls.n.dot(ls.wi * -1.0);
    if (!L.two_sided && cos_l <= 1e-6) return ls;
    cos_l = std::fabs(cos_l);
    if (cos_l <= 1e-6) return ls;
    ls.pdf_sa = p_select * (1.0 / std::max(L.area, 1e-6)) * dist2 / cos_l;
    ls.valid = true;
    return ls;
  }
  return ls;
}

double cpu_light_pdf_sa(const std::vector<LightTableEntry>& table, int i,
                        double p_select, const Vec3& ref, const Vec3& hit) {
  if (i < 0 || size_t(i) >= table.size()) return 0.0;
  const LightTableEntry& L = table[size_t(i)];
  if (L.kind != 1) return 0.0;
  const Vec3 dvec = hit - ref;
  const double dist2 = dvec.dot(dvec);
  if (dist2 < 1e-12) return 0.0;
  const Vec3 wi = dvec * (1.0 / std::sqrt(dist2));
  const Vec3 n = cross(L.v1 - L.v0, L.v2 - L.v0);
  const double len = n.len();
  const Vec3 nl = len > 1e-12 ? n * (1.0 / len) : Vec3{0, 1, 0};
  double cos_l = nl.dot(wi * -1.0);
  if (!L.two_sided && cos_l <= 1e-6) return 0.0;
  cos_l = std::fabs(cos_l);
  if (cos_l <= 1e-6) return 0.0;
  return p_select * (1.0 / std::max(L.area, 1e-6)) * dist2 / cos_l;
}

// ── TV3 volume NEE (docs/design/69 §7.6) ────────────────────────────────────
//
// One analytic-light sample per scatter event. The camera transmittance is the
// caller's `T`; these helpers return the in-scattered radiance before it. The
// volume's own transmittance toward the light is a separate jittered march, and
// surface geometry is tested with the same any-hit query as the surface path.
// One light tap is deliberate: the segment already pays for the environment
// march, so `shadowSteps` is the volume quality knob, not `shadowSamples`.

Vec3 volume_sun_scatter(const EnginePlan& d, const PlanVolume& v,
                        const VolumeField& density, const Vec3& p,
                        const Vec3& forward, double T_step, Rng& rng,
                        long long* shadow_steps) {
  if (!d.sun_present || !d.sun_active) return Vec3{0, 0, 0};
  const Vec3 le = d.sun_color * d.sun_intensity;
  if (le.x == 0.0 && le.y == 0.0 && le.z == 0.0) return Vec3{0, 0, 0};
  const Vec3 wi = d.sun_dir;
  const double vis = d.sun_shadows
                         ? light_visibility(d, Ray{p, wi}, 1e30)
                         : 1.0;
  if (vis <= 0.0) return Vec3{0, 0, 0};
  const double u = rng.unit();
  const ShadowMarch shadow =
      volume_shadow_march(d, v, density, p, wi, u, 1e30);
  if (shadow_steps) *shadow_steps += shadow.steps;
  const double phase = hg_phase(v.anisotropy, wi.dot(forward));
  const double weight = (1.0 - T_step) * v.scattering_albedo * phase *
                        v.single_scatter_factor;
  return le * (vis * shadow.transmittance) * weight;
}

Vec3 volume_light_scatter(const EnginePlan& d,
                          const std::vector<LightTableEntry>& light_table,
                          const PlanVolume& v, const VolumeField& density,
                          const Vec3& p, const Vec3& forward, double T_step,
                          bool lights_enabled, Rng& rng,
                          long long* shadow_steps) {
  if (!lights_enabled || light_table.empty()) return Vec3{0, 0, 0};
  const double u_sel = rng.unit();
  const int li = light_table_select(light_table, float(u_sel));
  if (li < 0 || size_t(li) >= light_table.size()) return Vec3{0, 0, 0};
  const LightTableEntry& light = light_table[size_t(li)];
  const double p_select = double(light_table_select_pdf(light_table, li));
  CpuLightSample ls = cpu_sample_light_at(light_table, li, p_select, p, rng);
  if (!ls.valid) return Vec3{0, 0, 0};

  double attenuation = 1.0;
  if (light.kind == 0 && light.type == kPlanLightSpot) {
    const Vec3 from_light = (p - light.position).normalize();
    const double cosang = light.direction.dot(from_light);
    const double outer = std::cos(light.cone_angle * M_PI / 180.0);
    const double inner = std::cos(
        light.cone_angle * (1.0 - light.penumbra) * M_PI / 180.0);
    if (cosang <= outer) return Vec3{0, 0, 0};
    if (inner > outer) {
      double t = (cosang - outer) / (inner - outer);
      t = std::max(0.0, std::min(1.0, t));
      attenuation *= t * t * (3.0 - 2.0 * t);
    }
  }
  if (light.kind == 0 && light.type != kPlanLightDirectional &&
      light.type != kPlanLightArea) {
    attenuation *= 1.0 / std::max(ls.dist * ls.dist, 1e-6);
    if (light.range > 0.0) {
      const double x = ls.dist / light.range;
      if (x >= 1.0) return Vec3{0, 0, 0};
      const double w = 1.0 - x * x * x * x;
      attenuation *= w * w;
    }
  }

  const Vec3 shadow_origin = p;
  Vec3 shadow_dir = ls.wi;
  double max_t = 1e30;
  if (!ls.delta) {
    const Vec3 to_light = ls.p - shadow_origin;
    const double t_light = to_light.len();
    if (t_light <= 1e-3) return Vec3{0, 0, 0};
    max_t = std::max(1e-3, t_light - 1e-4);
    if (t_light > 1e-9) shadow_dir = to_light * (1.0 / t_light);
  }
  const double vis = light.shadows
                         ? light_visibility(d,
                                            Ray{shadow_origin, shadow_dir},
                                            max_t)
                         : 1.0;
  if (vis <= 0.0) return Vec3{0, 0, 0};
  const double u = rng.unit();
  const ShadowMarch shadow =
      volume_shadow_march(d, v, density, shadow_origin, shadow_dir, u, max_t);
  if (shadow_steps) *shadow_steps += shadow.steps;

  const double phase = hg_phase(v.anisotropy, ls.wi.dot(forward));
  Vec3 le = ls.le;
  if (ls.delta) {
    le = le * (1.0 / std::max(p_select, 1e-8));
  } else {
    if (!(ls.pdf_sa > 0.0)) return Vec3{0, 0, 0};
    le = le * (1.0 / ls.pdf_sa);
  }
  const double weight = (1.0 - T_step) * v.scattering_albedo * phase *
                        v.single_scatter_factor;
  return le * (attenuation * vis * shadow.transmittance) * weight;
}

Vec3 cpu_sample_environment_direction(Rng& rng, const EnvironmentCdf* cdf,
                                      double* pdf_sa) {
  // Draw both uniforms before branching so the uniform-sphere stream is
  // bit-identical when importance sampling is disabled.
  const double u1 = rng.unit();
  const double u2 = rng.unit();
  if (cdf) return cdf->sample(u1, u2, pdf_sa);
  const double z = u1 * 2.0 - 1.0;
  const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
  const double phi = u2 * 2.0 * M_PI;
  *pdf_sa = 1.0 / (4.0 * M_PI);
  return {r * std::cos(phi), z, r * std::sin(phi)};
}

Vec3 cpu_sample_cosine_hemisphere(const Vec3& n, double u1, double u2,
                                  double* pdf) {
  const double r = std::sqrt(std::max(0.0, u1));
  const double phi = 2.0 * M_PI * u2;
  const Vec3 helper = std::fabs(n.x) > 0.9 ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
  const Vec3 t = cross(helper, n).normalize();
  const Vec3 b = cross(n, t);
  const Vec3 d =
      (n * std::sqrt(std::max(0.0, 1.0 - u1)) + t * (r * std::cos(phi)) +
       b * (r * std::sin(phi)))
          .normalize();
  *pdf = std::max(0.0, d.dot(n)) / M_PI;
  return d;
}

Vec3 rotate_y(const Vec3& v, double radians) {
  const double c = std::cos(radians), s = std::sin(radians);
  return {c * v.x + s * v.z, v.y, -s * v.x + c * v.z};
}

// Bilinear equirectangular lookup. The image table stores rows top-left first,
// so v=0 is +Y (zenith). The map is rotated before sampling, which rotates the
// environment without moving the scene.
Vec3 sample_equirect(const PlanImage& img, const Vec3& dir) {
  if (img.width <= 0 || img.height <= 0 || img.rgba.empty()) return {};
  const double u = std::atan2(dir.z, dir.x) / (2.0 * M_PI) + 0.5;
  const double v = std::acos(std::max(-1.0, std::min(1.0, dir.y))) / M_PI;
  double fx = u * img.width - 0.5;
  double fy = v * (img.height - 1);
  if (fx < 0.0) fx += img.width;
  const int x0 = int(std::floor(fx)) % img.width;
  const int x1 = (x0 + 1) % img.width;
  const int y0 = std::max(0, std::min(img.height - 1, int(std::floor(fy))));
  const int y1 = std::max(0, std::min(img.height - 1, y0 + 1));
  const double tx = fx - std::floor(fx);
  const double ty = fy - std::floor(fy);
  auto px = [&](int x, int y) {
    const size_t i = (size_t(y) * size_t(img.width) + size_t(x)) * 4;
    return Vec3{img.rgba[i], img.rgba[i + 1], img.rgba[i + 2]};
  };
  const Vec3 a = px(x0, y0) * (1.0 - tx) + px(x1, y0) * tx;
  const Vec3 b = px(x0, y1) * (1.0 - tx) + px(x1, y1) * tx;
  return a * (1.0 - ty) + b * ty;
}

Vec3 environment_radiance(const PlanEnvironment& e, const Vec3& direction,
                          const std::vector<PlanImage>& images) {
  if (!e.advanced) {
    // Historical sky contract, bit-for-bit. `sky`/`ground` are raw colors and
    // `intensity` is folded here exactly like the single-environment path.
    const double up = std::max(0.0, direction.y * 0.5 + 0.5);
    return e.sky * e.intensity * up + e.ground * e.intensity * (1.0 - up);
  }
  const Vec3 dir = rotate_y(direction, -e.rotation_deg * M_PI / 180.0);
  Vec3 base{0, 0, 0};
  if (e.hdri && e.image >= 0 && e.image < int(images.size())) {
    base = sample_equirect(images[size_t(e.image)], dir);
  } else if (e.four_color) {
    // ENV §4, matching EnvironmentMaterial::color_at_height: s is sin of the
    // elevation. The horizon is hard when sky != ground (s >= 0 is the upper
    // half). pow(0, 0) is 1 in both Rust and C++, so zero exponents keep the
    // same pole colours as the reference.
    const double s = std::max(-1.0, std::min(1.0, direction.y));
    if (s >= 0.0) {
      const double t = std::pow(1.0 - s, e.sky_exponent);
      base = e.zenith * (1.0 - t) + e.sky * t;
    } else {
      const double t = std::pow(1.0 + s, e.ground_exponent);
      base = e.nadir * (1.0 - t) + e.ground * t;
    }
  } else if (e.has_horizon) {
    const double up = std::max(0.0, std::min(1.0, direction.y));
    if (direction.y >= 0.0)
      base = e.horizon * (1.0 - up) + e.sky * up;
    else
      base = e.ground * (1.0 + direction.y) + e.horizon * (-direction.y);
  } else {
    base = e.sky * std::max(0.0, direction.y * 0.5 + 0.5) +
           e.ground * (1.0 - std::max(0.0, direction.y * 0.5 + 0.5));
  }
  return base * e.intensity * e.tint;
}

// ── Environment importance sampling (docs/design/66 §6.2, §13) ──────────────
//
// The CDF is built in world space with the same `environment_radiance` the
// transport gathers, so rotation/tint/horizon are already applied. A cell's
// solid angle is `2*pi^2*sin(theta)/(W*H)`; sampling a cell proportional to
// luminance * solid angle therefore yields the constant solid-angle density
// `luminance / total` inside the cell. This is the only place the equirect
// Jacobian is handled; the GPU mirror consumes the flattened table.

Vec3 EnvironmentCdf::sample(double u1, double u2, double* pdf_sa) const {
  if (!valid()) {
    const double z = u1 * 2.0 - 1.0;
    const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
    const double phi = u2 * 2.0 * M_PI;
    if (pdf_sa) *pdf_sa = 1.0 / (4.0 * M_PI);
    return {r * std::cos(phi), z, r * std::sin(phi)};
  }
  const uint32_t w = header.width;
  const uint32_t h = header.height;
  uint32_t j = uint32_t(std::lower_bound(row_cdf.begin(), row_cdf.end(),
                                         float(u1)) -
                        row_cdf.begin());
  if (j >= h) j = h - 1;
  const double jlo = j > 0 ? double(row_cdf[j - 1]) : 0.0;
  const double jhi = double(row_cdf[j]);
  const double fj = jhi > jlo ? std::min(1.0, std::max(0.0, (u1 - jlo) / (jhi - jlo)))
                              : 0.5;
  const float* col = &col_cdf[size_t(j) * w];
  uint32_t i = uint32_t(std::lower_bound(col, col + w, float(u2)) - col);
  if (i >= w) i = w - 1;
  const double ilo = i > 0 ? double(col[i - 1]) : 0.0;
  const double ihi = double(col[i]);
  const double fi = ihi > ilo ? std::min(1.0, std::max(0.0, (u2 - ilo) / (ihi - ilo)))
                              : 0.5;
  const double u = (double(i) + fi) / double(w);
  const double v = (double(j) + fj) / double(h);
  const double theta = v * M_PI;
  const double phi = u * 2.0 * M_PI - M_PI;
  const double st = std::sin(theta);
  const double lum = double(luminance[size_t(j) * w + i]);
  if (pdf_sa) *pdf_sa = std::max(1e-12, lum * double(header.scale));
  return {st * std::cos(phi), std::cos(theta), st * std::sin(phi)};
}

double EnvironmentCdf::pdf(const Vec3& dir) const {
  if (!valid()) return 1.0 / (4.0 * M_PI);
  const uint32_t w = header.width;
  const uint32_t h = header.height;
  const double u = std::atan2(dir.z, dir.x) / (2.0 * M_PI) + 0.5;
  const double v = std::acos(std::max(-1.0, std::min(1.0, dir.y))) / M_PI;
  int i = int(u * double(w));
  int j = int(v * double(h));
  if (i < 0) i = 0;
  if (i >= int(w)) i = int(w) - 1;
  if (j < 0) j = 0;
  if (j >= int(h)) j = int(h) - 1;
  const double lum = double(luminance[size_t(j) * w + size_t(i)]);
  return std::max(1e-12, lum * double(header.scale));
}

size_t EnvironmentCdf::byte_size() const {
  return sizeof(EnvironmentCdfHeader) + row_cdf.size() * sizeof(float) +
         col_cdf.size() * sizeof(float) + luminance.size() * sizeof(float);
}

bool build_environment_cdf(const PlanEnvironment& env,
                           const std::vector<PlanImage>& images,
                           EnvironmentCdf* out) {
  if (!out) return false;
  *out = EnvironmentCdf{};
  if (!env.selected || !env.emits) return false;
  const uint32_t w = kEnvironmentCdfWidth;
  const uint32_t h = kEnvironmentCdfHeight;
  const size_t cells = size_t(w) * size_t(h);
  out->row_cdf.assign(h, 0.0f);
  out->col_cdf.assign(cells, 0.0f);
  out->luminance.assign(cells, 0.0f);

  std::vector<double> row_weight(h, 0.0);
  double total_weight = 0.0;
  for (uint32_t j = 0; j < h; ++j) {
    const double theta = M_PI * (double(j) + 0.5) / double(h);
    const double sin_theta = std::sin(theta);
    double row_sum = 0.0;
    for (uint32_t i = 0; i < w; ++i) {
      const double u = (double(i) + 0.5) / double(w);
      const double phi = u * 2.0 * M_PI - M_PI;
      const double st = sin_theta;
      const Vec3 dir{st * std::cos(phi), std::cos(theta), st * std::sin(phi)};
      const Vec3 radiance = environment_radiance(env, dir, images);
      double lum = light_luminance(radiance);
      if (!(lum > 0.0) || !std::isfinite(lum)) lum = 0.0;
      out->luminance[size_t(j) * w + i] = float(lum);
      row_sum += lum;
    }
    row_weight[j] = row_sum * sin_theta;
    total_weight += row_weight[j];
  }
  if (!(total_weight > 0.0) || !std::isfinite(total_weight)) {
    out->luminance.clear();
    out->col_cdf.clear();
    out->row_cdf.clear();
    return false;
  }

  out->header.width = w;
  out->header.height = h;
  out->header.valid = 1;
  // pdf_sa = luminance / total(radiance * solid angle):
  // total = (2*pi^2 / (w*h)) * sum(sin(theta) * row_sum).
  out->header.scale =
      float(double(w) * double(h) / (2.0 * M_PI * M_PI * total_weight));
  out->header.total = float(total_weight);

  double acc = 0.0;
  for (uint32_t j = 0; j < h; ++j) {
    acc += row_weight[j];
    out->row_cdf[j] = float(acc / total_weight);
  }
  out->row_cdf[h - 1] = 1.0f;
  for (uint32_t j = 0; j < h; ++j) {
    const float* row = &out->luminance[size_t(j) * w];
    float* col = &out->col_cdf[size_t(j) * w];
    double row_sum = 0.0;
    for (uint32_t i = 0; i < w; ++i) row_sum += double(row[i]);
    if (!(row_sum > 0.0)) continue;
    double c = 0.0;
    for (uint32_t i = 0; i < w; ++i) {
      c += double(row[i]);
      col[i] = float(c / row_sum);
    }
    col[w - 1] = 1.0f;
  }
  return true;
}

// ── OV3.5 caustic photon map (docs/design/36) ───────────────────────────────
//
// The camera pass cannot connect a diffuse vertex to a light through the glass
// lobe (the shadow ray is blocked and a BSDF sample has vanishing density).
// The map traces light subpaths through the same glass/Fresnel/Abbe state
// machine, deposits them on Lambert receivers reached after at least one
// specular event, and lets the camera pass gather them. It is camera
// independent. The Metal path rebuilds it per progressive batch (design §7.2);
// this CPU oracle renders one batch, so its single build is pass 0.

struct CausticPhoton {
  Vec3 p;     // receiver position
  Vec3 flux;  // RGB spectral power
  int band = -1;
};

struct CausticMap {
  bool active = false;
  std::string state = "off";
  // True when the map emitted environment photons for this generation. The
  // camera path may suppress its own environment gather only then (OV3.5b).
  bool has_environment = false;
  double radius = 0.0;
  int bucket_count = 0;
  std::vector<int> heads;
  std::vector<int> next;
  std::vector<CausticPhoton> photons;
  int deposited = 0;
  int environment_photons = 0;
  double build_ms = 0.0;
};

// OV3.5b: fixed share of the requested photon budget emitted from the
// environment (docs/design/36 §4.1). The remaining budget keeps the analytic
// and emissive table distribution. The share is fixed so N_env and N_table are
// exact and the flux normalization in §4.1 is the one the map uses.
constexpr double kCausticEnvironmentFraction = 0.25;

bool caustic_receiver(const PlanMaterial& m, double diffuse_roughness) {
  // Exactly the OV3 `use_mis` set: a Lambert receiver with no coat/sheen and
  // no transmission. The gather evaluates only albedo/pi, so widening this
  // without widening the BRDF would be a silent bias.
  return m.model == kMaterialDiffuse &&
         (m.diffuse_model == 0 || !(diffuse_roughness > 0.0)) &&
         !is_transmissive(m) && m.sheen <= 0.0 && m.coat <= 0.0;
}

uint32_t caustic_hash(int x, int y, int z) {
  uint32_t h = uint32_t(x) * 0x9E3779B1u;
  h ^= uint32_t(y) * 0x85EBCA77u;
  h ^= uint32_t(z) * 0xC2B2AE3Du;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  return h;
}

void bounds_add(const Vec3& p, Vec3* lo, Vec3* hi) {
  lo->x = std::min(lo->x, p.x);
  lo->y = std::min(lo->y, p.y);
  lo->z = std::min(lo->z, p.z);
  hi->x = std::max(hi->x, p.x);
  hi->y = std::max(hi->y, p.y);
  hi->z = std::max(hi->z, p.z);
}

double scene_diagonal(const EnginePlan& d, Vec3* center_out = nullptr) {
  Vec3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
  if (d.has_sphere) {
    bounds_add(d.sphere.c - Vec3{d.sphere.r, d.sphere.r, d.sphere.r}, &lo, &hi);
    bounds_add(d.sphere.c + Vec3{d.sphere.r, d.sphere.r, d.sphere.r}, &lo, &hi);
  }
  for (const PlanSdf& s : d.sdfs) {
    bounds_add(s.bounds_min, &lo, &hi);
    bounds_add(s.bounds_max, &lo, &hi);
  }
  for (const PlanMesh& m : d.meshes) {
    if (!m.mesh) continue;
    for (const Tri& t : m.mesh->tris) {
      bounds_add(t.v0, &lo, &hi);
      bounds_add(t.v1, &lo, &hi);
      bounds_add(t.v2, &lo, &hi);
    }
  }
  if (lo.x > hi.x) {
    // Planes are infinite and carry no useful extent. A deterministic default
    // keeps the radius finite for an analytic-plane-only scene.
    if (center_out) *center_out = Vec3{0, 0, 0};
    return 10.0;
  }
  if (center_out) *center_out = (lo + hi) * 0.5;
  const double diag = (hi - lo).len();
  return diag > 1e-6 ? diag : 1.0;
}

struct CausticEmitter {
  int kind = 0;   // 0 = legacy sun, 1 = light-table entry
  int index = -1; // light-table index for kind 1
  float cdf = 0.0f;
};

// The OV3 table excludes the legacy sun, so the caustic emitter list prepends
// it with the same luminance weight policy. The environment is not a table
// entry: `build_caustic_map` splits a fixed share of the budget off for it
// (OV3.5b, docs/design/36 §4.1).
std::vector<CausticEmitter> build_caustic_emitters(
    const EnginePlan& d, const std::vector<LightTableEntry>& table,
    const Vec3& sun_radiance) {
  std::vector<CausticEmitter> out;
  std::vector<double> weights;
  const double sun_w = light_luminance(sun_radiance);
  if (sun_w > 0.0) {
    out.push_back(CausticEmitter{0, -1, 0.0f});
    weights.push_back(sun_w);
  }
  for (size_t i = 0; i < table.size(); ++i) {
    const double w = light_table_weight(table[i]);
    if (!(w > 0.0)) continue;
    out.push_back(CausticEmitter{1, int(i), 0.0f});
    weights.push_back(w);
  }
  double total = 0.0;
  for (double w : weights) total += w;
  if (total > 0.0) {
    double acc = 0.0;
    for (size_t i = 0; i < out.size(); ++i) {
      acc += weights[i];
      out[i].cdf = float(acc / total);
    }
    if (!out.empty()) out.back().cdf = 1.0f;
  } else {
    for (size_t i = 0; i < out.size(); ++i)
      out[i].cdf = float(double(i + 1) / double(out.size()));
  }
  return out;
}

int select_caustic_emitter(const std::vector<CausticEmitter>& emitters,
                           double u) {
  if (emitters.empty()) return -1;
  int lo = 0, hi = int(emitters.size()) - 1;
  const float uf = float(u);
  while (lo < hi) {
    const int mid = (lo + hi) >> 1;
    if (uf < emitters[size_t(mid)].cdf)
      hi = mid;
    else
      lo = mid + 1;
  }
  return lo;
}

Vec3 caustic_emitter_flux(const CausticEmitter& e,
                          const std::vector<LightTableEntry>& table,
                          const Vec3& sun_radiance, double sun_area,
                          double p_select, double count) {
  if (count <= 0.0) return Vec3{0, 0, 0};
  if (e.kind == 0) {
    // Directional: NEE treats `sun_radiance` as irradiance. The photon flux
    // through the sampled emission area is radiance * area / N.
    return sun_radiance * (sun_area / (count * p_select));
  }
  if (e.index < 0 || size_t(e.index) >= table.size()) return Vec3{0, 0, 0};
  const LightTableEntry& L = table[size_t(e.index)];
  const Vec3 le = L.color * L.intensity;
  if (L.kind == 0 && L.type == kPlanLightDirectional) {
    return le * (sun_area / (count * p_select));
  }
  if (L.kind == 0 && L.type == kPlanLightArea) {
    return le * (M_PI * L.area / (count * p_select));
  }
  if (L.kind == 1) {
    return le * (M_PI * L.area / (count * p_select));
  }
  if (L.kind == 0 && L.type == kPlanLightSpot) {
    const double outer = std::cos(L.cone_angle * M_PI / 180.0);
    const double omega = 2.0 * M_PI * (1.0 - std::max(-1.0, std::min(1.0, outer)));
    return le * (omega / (count * p_select));
  }
  // Point: isotropic, total power 4*pi*I.
  return le * (4.0 * M_PI / (count * p_select));
}

CausticMap build_caustic_map(const EnginePlan& d,
                             const std::vector<LightTableEntry>& table,
                             const Vec3& sun_radiance, bool sun_active,
                             double radius, int photon_count, int max_bounces,
                             const EnvironmentCdf* env_cdf, uint64_t seed) {
  CausticMap map;
  map.radius = radius;
  const auto t0 = std::chrono::steady_clock::now();
  // The map is lighting: it reads only the `indirect` aspect (design/62 §5.5).
  const PlanEnvironment& indirect_env = d.environments.aspect[1];
  const bool env_emits = indirect_env.selected && indirect_env.emits;
  const std::vector<CausticEmitter> emitters =
      build_caustic_emitters(d, table, sun_active ? sun_radiance : Vec3{0, 0, 0});
  if ((emitters.empty() && !env_emits) || photon_count <= 0 || radius <= 0.0) {
    map.state = "disabled: no emitter";
    return map;
  }

  Vec3 center{0, 0, 0};
  const double diag = std::max(1.0, scene_diagonal(d, &center));
  const double margin = diag;
  const double sun_area = 4.0 * margin * margin;

  // Split the budget deterministically: N_env + N_table stays the requested
  // count, so both flux formulas use an exact denominator. When only the
  // environment can emit, the whole budget goes to it (and vice versa).
  int env_count = 0;
  int table_count = photon_count;
  if (env_emits) {
    env_count = emitters.empty()
                    ? photon_count
                    : int(double(photon_count) * kCausticEnvironmentFraction);
    table_count = photon_count - env_count;
  }
  map.has_environment = env_count > 0;
  map.environment_photons = env_count;

  map.photons.reserve(size_t(photon_count));
  for (int pi = 0; pi < photon_count; ++pi) {
    // One independent stream per photon, seeded exactly like the Metal
    // kernel, so the two backends trace the same light subpaths and the
    // parity gate sees estimator agreement rather than two noise fields.
    Rng rng(seed ^ (uint64_t(pi) * 0xD1B54A32D192ED03ull));
    Ray r;
    r.o = Vec3{0, 0, 0};
    r.d = Vec3{0, -1, 0};
    Vec3 flux{0, 0, 0};

    if (pi < env_count) {
      // Environment (docs/design/36 §4.1): sample a sky direction and send a
      // parallel beam through the scene from a square on the scene-bounds
      // plane. `environment_radiance` is the same function the camera path
      // gathers, so the two transports cannot disagree about the sky. With
      // environment importance sampling the direction follows the luminance
      // CDF and the photon carries `L/pdf`; the beam origin stays uniform on
      // the square, so the area normalization is unchanged. A radial ray from
      // the bounds sphere would be a point source at the scene center (the
      // field falls off as 1/r^2), so it cannot replace the environment it
      // suppresses.
      double p_env = 1.0 / (4.0 * M_PI);
      Vec3 toward = cpu_sample_environment_direction(rng, env_cdf, &p_env);
      const Vec3 right = std::fabs(toward.y) > 0.9
                             ? Vec3{1, 0, 0}
                             : cross(Vec3{0, 1, 0}, toward).normalize();
      const Vec3 up = cross(toward, right).normalize();
      const double u = rng.unit() * 2.0 - 1.0;
      const double v = rng.unit() * 2.0 - 1.0;
      r.o = center + toward * margin + right * (u * margin) +
            up * (v * margin);
      r.d = toward * -1.0;
      // The beam starts on a square of area (2*margin)^2. Scaling the OV3
      // directional weight by that area makes the irradiance pi*L_e at every
      // receiver, independent of the bounds radius. Under importance sampling
      // `4*pi*L` becomes `L/p`: the same flux estimator with the uniform
      // density substituted back in.
      flux = environment_radiance(indirect_env, toward, d.images) *
             ((4.0 * margin * margin) / (double(env_count) * p_env));
    } else {
      if (emitters.empty() || table_count <= 0) continue;
      const int ei = select_caustic_emitter(emitters, rng.unit());
      if (ei < 0) continue;
      const CausticEmitter& e = emitters[size_t(ei)];
      const double p_select =
          ei == 0 ? emitters[0].cdf
                  : double(emitters[size_t(ei)].cdf -
                           emitters[size_t(ei - 1)].cdf);
      const double p = std::max(1e-8, p_select);
      flux = caustic_emitter_flux(e, table, sun_radiance, sun_area, p,
                                  double(table_count));

      if (e.kind == 0) {
        // `plan.sun_dir` points toward the light (NEE uses it as the shadow-ray
        // direction), so photons travel the opposite way and start on the sun
        // side of the scene.
        const Vec3 toward = sun_radiance.len() > 0.0 ? d.sun_dir.normalize()
                                                      : Vec3{0, 1, 0};
        const Vec3 dir = toward * -1.0;
        const Vec3 right = std::fabs(toward.y) > 0.9
                               ? Vec3{1, 0, 0}
                               : cross(Vec3{0, 1, 0}, toward).normalize();
        const Vec3 up = cross(toward, right).normalize();
        r.o = center + toward * margin +
              right * ((rng.unit() * 2.0 - 1.0) * margin) +
              up * ((rng.unit() * 2.0 - 1.0) * margin);
        r.d = dir;
      } else if (e.index >= 0 && size_t(e.index) < table.size()) {
        const LightTableEntry& L = table[size_t(e.index)];
        if (L.kind == 0 && L.type == kPlanLightDirectional) {
          const Vec3 dir = L.direction.normalize();
          const Vec3 right = std::fabs(dir.y) > 0.9
                                 ? Vec3{1, 0, 0}
                                 : cross(Vec3{0, 1, 0}, dir).normalize();
          const Vec3 up = cross(dir, right).normalize();
          r.o = center - dir * margin +
                right * ((rng.unit() * 2.0 - 1.0) * margin) +
                up * ((rng.unit() * 2.0 - 1.0) * margin);
          r.d = dir;
        } else if (L.kind == 0 && L.type == kPlanLightArea) {
          const double u = rng.unit() * 2.0 - 1.0;
          const double v = rng.unit() * 2.0 - 1.0;
          r.o = L.position + L.right * (u * L.size_x) + L.up * (v * L.size_y);
          Vec3 n = L.direction.normalize();
          if (L.two_sided && rng.unit() < 0.5) n = n * -1.0;
          double pdf = 0.0;
          r.d = cpu_sample_cosine_hemisphere(n, rng.unit(), rng.unit(), &pdf);
        } else if (L.kind == 1) {
          const double u1 = rng.unit();
          const double u2 = rng.unit();
          const double su1 = u1 + u2 > 1.0 ? 1.0 - u1 : u1;
          const double su2 = u1 + u2 > 1.0 ? 1.0 - u2 : u2;
          r.o = L.v0 + (L.v1 - L.v0) * su1 + (L.v2 - L.v0) * su2;
          Vec3 n = L.normal;
          if (L.two_sided && rng.unit() < 0.5) n = n * -1.0;
          double pdf = 0.0;
          r.d = cpu_sample_cosine_hemisphere(n, rng.unit(), rng.unit(), &pdf);
        } else if (L.kind == 0 && L.type == kPlanLightSpot) {
          const Vec3 axis = L.direction.normalize();
          const Vec3 right = std::fabs(axis.y) > 0.9
                                 ? Vec3{1, 0, 0}
                                 : cross(Vec3{0, 1, 0}, axis).normalize();
          const Vec3 up = cross(axis, right).normalize();
          const double outer =
              std::cos(L.cone_angle * M_PI / 180.0);
          const double cos_t = outer + (1.0 - outer) * rng.unit();
          const double sin_t = std::sqrt(std::max(0.0, 1.0 - cos_t * cos_t));
          const double phi = 2.0 * M_PI * rng.unit();
          r.o = L.position;
          r.d = (axis * cos_t + right * (sin_t * std::cos(phi)) +
                 up * (sin_t * std::sin(phi)))
                    .normalize();
          const double cosang = axis.dot(r.d);
          const double inner =
              std::cos(L.cone_angle * (1.0 - L.penumbra) * M_PI / 180.0);
          if (inner > outer) {
            double t = (cosang - outer) / (inner - outer);
            t = std::max(0.0, std::min(1.0, t));
            flux = flux * (t * t * (3.0 - 2.0 * t));
          }
        } else {
          // Point light: isotropic emission.
          r.o = L.position;
          const double z = rng.unit() * 2.0 - 1.0;
          const double rr = std::sqrt(std::max(0.0, 1.0 - z * z));
          const double phi = 2.0 * M_PI * rng.unit();
          r.d = Vec3{rr * std::cos(phi), z, rr * std::sin(phi)};
        }
      } else {
        continue;
      }
    }

    int inside = -1;
    int inside_band = -1;
    int specular_events = 0;
    r.o = r.o + r.d * 1e-4;
    for (int b = 0; b < max_bounces; ++b) {
      Hit best;
      if (d.has_sphere) ray_sphere(r, d.sphere, &best);
      for (const PlanPlane& pl : d.planes) ray_plane(r, pl, &best);
      for (const PlanSdf& sdf : d.sdfs) ray_sdf(r, sdf, &best);
      for (size_t i = 0; i < d.meshes.size(); ++i)
        ray_mesh_ref(r, d.meshes[i], int(i), &best);
      if (!best.hit) break;
      if (best.material < 0 || best.material >= int(d.materials.size())) break;
      PlanMaterial shader_material;
      const PlanMaterial* material_ptr = &d.materials[size_t(best.material)];
      if (material_ptr->shader) {
        shader_material = *material_ptr;
        apply_materialx_surface(&shader_material, best.object_p, best.uv,
                                best.tri ? best.sn : best.n,
                                best.tri, &d.images);
        material_ptr = &shader_material;
      }
      const PlanMaterial& mat = *material_ptr;
      if (inside >= 0 && inside < int(d.materials.size())) {
        const PlanMaterial& m = d.materials[size_t(inside)];
        flux = flux * beer_tint(m.transmission_color, m.transmission_depth,
                                best.t);
      }
      const bool same_boundary = inside >= 0 && best.material == inside;
      if (inside >= 0 && !same_boundary) {
        inside = -1;
        inside_band = -1;
      }
      if (same_boundary) {
        // Interior side of the tracked glass boundary: exit Fresnel/TIR with
        // the entry band's IOR, exactly like the camera path.
        Vec3 n_eff = best.n;
        if (r.d.dot(n_eff) > 0) n_eff = n_eff * -1.0;
        const double n_use =
            inside_band >= 0 ? dispersion_ior(mat, inside_band) : mat.ior;
        const double f0 = schlick_f0(n_use);
        const double cos_i = std::max(0.0, -r.d.dot(n_eff));
        const double k = 1.0 - n_use * n_use * (1.0 - cos_i * cos_i);
        const double f_exit = k < 0.0 ? 1.0 : schlick(f0, cos_i);
        if (rng.unit() < f_exit) {
          r.o = best.p + n_eff * 1e-3;
          r.d = reflect_dir(r.d, n_eff);
        } else {
          Vec3 rd;
          refract_dir(r.d, n_eff, n_use, &rd);
          r.o = best.p - n_eff * 1e-3;
          r.d = rd;
          inside = -1;
          inside_band = -1;
        }
        ++specular_events;
        continue;
      }
      if (is_transmissive(mat)) {
        const double w = rng.unit();
        if (w < mat.transmission) {
          Vec3 n_eff = best.n;
          if (r.d.dot(n_eff) > 0) n_eff = n_eff * -1.0;
          int band = -1;
          double n_use = mat.ior;
          if (is_dispersive(mat)) {
            band = int(rng.unit() * kDispersionBands);
            if (band >= kDispersionBands) band = kDispersionBands - 1;
            n_use = dispersion_ior(mat, band);
          }
          const double f0 = schlick_f0(n_use);
          const double f = schlick(f0, std::max(0.0, -r.d.dot(n_eff)));
          if (rng.unit() < f) {
            r.o = best.p + n_eff * 1e-3;
            r.d = reflect_dir(r.d, n_eff);
          } else {
            Vec3 rd;
            if (!refract_dir(r.d, n_eff, 1.0 / n_use, &rd)) {
              r.o = best.p + n_eff * 1e-3;
              r.d = reflect_dir(r.d, n_eff);
            } else {
              r.o = best.p - n_eff * 1e-3;
              r.d = rd;
              inside = best.material;
              inside_band = band;
              if (band >= 0) flux = flux * band_gain(band);
            }
          }
          ++specular_events;
          continue;
        }
        // The non-glass leg is the legacy diffuse bounce, not a delta event and
        // not a receiver for the map.
        break;
      }
      if (mat.model != kMaterialDiffuse) break;
      const double roughness = eval_material_roughness(
          mat, best.object_p, best.uv, &d.images);
      const double diffuse_roughness =
          effective_diffuse_roughness(mat, roughness);
      const bool emissive =
          light_luminance(mat.emission_color * mat.emission_weight) > 0.0;
      if (inside < 0 && specular_events > 0 &&
          caustic_receiver(mat, diffuse_roughness) && !emissive) {
        map.photons.push_back(CausticPhoton{best.p, flux, inside_band});
      }
      break;
    }
  }

  const int n = int(map.photons.size());
  map.deposited = n;
  int buckets = 1024;
  const int want = photon_count * 2;
  while (buckets < want && buckets < (1 << 22)) buckets <<= 1;
  map.bucket_count = buckets;
  if (n <= 0) {
    // The map ran but nothing reached a receiver. Keep an empty grid active so
    // the de-duplication state matches the GPU path (which also suppresses the
    // caustic-owned emitter path when the map is enabled).
    map.heads.assign(size_t(map.bucket_count), -1);
    map.active = true;
    map.state = "on";
    map.build_ms =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0)
            .count();
    return map;
  }
  map.heads.assign(size_t(buckets), -1);
  map.next.assign(size_t(n), -1);
  const double inv_r = 1.0 / map.radius;
  for (int i = 0; i < n; ++i) {
    const Vec3& p = map.photons[size_t(i)].p;
    const uint32_t key =
        caustic_hash(int(std::floor(p.x * inv_r)), int(std::floor(p.y * inv_r)),
                     int(std::floor(p.z * inv_r))) &
        uint32_t(buckets - 1);
    map.next[size_t(i)] = map.heads[key];
    map.heads[key] = i;
  }
  map.active = true;
  map.state = "on";
  map.build_ms = std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - t0)
                     .count();
  return map;
}

Vec3 caustic_gather(const CausticMap& map, const Vec3& p, const Vec3& n,
                    const Vec3& albedo) {
  if (!map.active || map.bucket_count <= 0 || map.radius <= 0.0)
    return Vec3{0, 0, 0};
  const double inv_r = 1.0 / map.radius;
  const int cx = int(std::floor(p.x * inv_r));
  const int cy = int(std::floor(p.y * inv_r));
  const int cz = int(std::floor(p.z * inv_r));
  const double r2 = map.radius * map.radius;
  Vec3 sum{0, 0, 0};
  for (int dz = -1; dz <= 1; ++dz) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        const uint32_t key =
            caustic_hash(cx + dx, cy + dy, cz + dz) &
            uint32_t(map.bucket_count - 1);
        for (int i = map.heads[key]; i >= 0; i = map.next[size_t(i)]) {
          const CausticPhoton& ph = map.photons[size_t(i)];
          const Vec3 delta = ph.p - p;
          if (delta.dot(delta) > r2) continue;
          // Both sides of a thin receiver collect; the cosine is part of the
          // irradiance estimate, not an extra factor in the BRDF. The normal
          // test only rejects photons beyond the gather radius along the
          // normal, so a receiver's own tangent photons are kept.
          if (std::fabs(delta.dot(n)) > map.radius) continue;
          sum = sum + ph.flux;
        }
      }
    }
  }
  return albedo * (sum * (1.0 / (M_PI * M_PI * map.radius * map.radius)));
}

bool render_core(const Scene& scene, RenderOptions opt, std::vector<float>* rgb_out,  // interleaved [0..1]
                 RenderStats* stats, std::string* err, AovBuffers* aov_out,
                 RenderControl* control) {
  auto t0 = std::chrono::steady_clock::now();
  if (err) *err = "";
  if (control && !control->checkpoint()) {
    if (err) *err = "render cancelled";
    return false;
  }
  EnginePlan d;
  build_engine_plan(scene, opt.base_dir, &d, err,
                    opt.camera_override.enabled ? &opt.camera_override : nullptr,
                    opt.frame_index);
  if (!d.error.empty()) {
    if (err) *err = d.error;
    return false;
  }
  if (err && !err->empty()) return false;
  // TV3 (docs/design/69 §7.6): scatteringAlbedo > 0 is now supported by the
  // one-scatter path with a jittered transmittance march to the environment.
  if (stats) {
    stats->frame_index =
        d.volumes.empty() ? opt.frame_index : d.volumes.front().frame;
    stats->volume_steps = 0;
    stats->volume_shadow_steps = 0;
    stats->volume_fields = 0;
    stats->volume_bytes = 0;
    if (!d.volumes.empty()) {
      const PlanVolume& v = d.volumes.front();
      if (v.payload >= 0 && size_t(v.payload) < d.volume_payloads.size()) {
        const PlanVolumePayload& payload = d.volume_payloads[size_t(v.payload)];
        stats->volume_fields = int(payload.fields.size());
        long long bytes = 0;
        for (const VolumeField& f : payload.fields)
          bytes += static_cast<long long>(f.values.size()) * 4;
        stats->volume_bytes = bytes;
      }
    }
  }
  // OSL surface programs are Metal-only (design/29 §0): the CPU transport is
  // the numeric oracle and has no OSL interpreter. Refuse loudly rather than
  // silently shading with the authored fallback slots.
  if (!d.osl_programs.empty()) {
    if (err) {
      *err = "OSL surface programs are Metal-only; the CPU oracle has no OSL "
             "interpreter (docs/design/29 §0)";
    }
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

  int W = d.res_w, H = d.res_h;
  if (!opt.resolution_over.empty()) {
    if (!parse_resolution_impl(opt.resolution_over, &W, &H)) {
      if (err) *err = "resolution must be WxH with 1..16384 per axis";
      return false;
    }
  }
  int spp = opt.spp <= 0 ? (d.spp > 0 ? d.spp : 4) : opt.spp;
  if (W <= 0 || H <= 0 || W > 16384 || H > 16384) {
    if (err) *err = "bad resolution";
    return false;
  }
  // F3 internal film resolution (docs/design/34 §4.0i). The output/display
  // extent stays W×H; the transport accumulates at IW×IH and box-resolves down.
  // Scale 1 is the historical path and keeps the sample stream untouched.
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

  // Right-handed look-at basis (shared contract with the Metal host) and the
  // vertical half-FOV tangent. Focal length is canonical for scenes that
  // declare a lens; the legacy vertical `fov` remains the fallback.
  Vec3 fwd, right, up;
  std::string basis_error;
  if (!camera_basis(d, &fwd, &right, &up, &basis_error)) {
    if (err) *err = basis_error;
    return false;
  }
  const double aspect = double(IW) / double(IH);
  // Pixel aspect stretches the horizontal film coverage only; the vertical
  // half-tangent (and therefore the vertical FOV) is unchanged.
  const double film_aspect = aspect * d.pixel_aspect;
  // The realistic lens's EFL replaces the thin-lens focal length for the
  // vertical half-tangent. Only the perspective-correction shift consumes it
  // (the glass trace forms its own rays); a mismatch would misplace a leveled
  // camera's shift.
  const double half_h =
      (d.realistic_lens && d.lens.efl_mm > 0.0)
          ? (d.film_w_mm / (2.0 * d.lens.efl_mm)) / aspect
          : camera_half_height_tangent(d, aspect);
  const Vec3 right_tan = right * (half_h * film_aspect);
  const Vec3 up_tan = up * half_h;
  const double shift_x = d.lens_shift_x * 2.0;
  d.perspective_shift_y =
      camera_perspective_shift_y(d, fwd, up, half_h);
  const double shift_y = d.lens_shift_y * 2.0 + d.perspective_shift_y;
  const double ortho_half_w = d.ortho_width * 0.5 * d.pixel_aspect;
  const double ortho_half_h = ortho_half_w / film_aspect;
  const bool circular_lens =
      d.aperture_aspect == 1.0 && d.aperture_blades == 0 &&
      d.aperture_roundedness == 0.0 && d.aperture_edge == 0.0 &&
      d.central_obstruction == 0.0;
  double px_per_m_per_px = half_h;  // phase-1: fov only, film width in phase 2.

  rgb_out->assign(size_t(W) * H * 3, 0.0f);
  const unsigned aov_mask = opt.aov_mask & unsigned(kAovBitAllKnown);
  const bool want_normal = (aov_mask & kAovBitNormal) != 0;
  const bool want_depth = (aov_mask & kAovBitDepth) != 0;
  const bool want_material = (aov_mask & kAovBitMaterial) != 0;
  const bool want_albedo = (aov_mask & kAovBitAlbedo) != 0;
  const bool want_noise = (aov_mask & kAovBitNoise) != 0;
  const bool want_volume_depth = (aov_mask & kAovBitVolumeDepth) != 0;
  const bool want_density = (aov_mask & kAovBitDensity) != 0;
  const bool want_temperature = (aov_mask & kAovBitTemperature) != 0;
  const bool want_flame = (aov_mask & kAovBitFlame) != 0;
  const bool want_motion = (aov_mask & kAovBitMotion) != 0;
  const bool want_position = (aov_mask & kAovBitPosition) != 0;
  // The transport accumulates AOVs at the internal film extent; the caller's
  // buffers stay at the output extent and receive a box downsample. Scale 1
  // writes the caller's buffers directly, preserving the historical path.
  AovBuffers internal_aov;
  AovBuffers* aov_target = aov_out;
  if (aov_out) {
    init_aov_buffers(aov_out, W, H, aov_mask);
    if (film_scale > 1) {
      init_aov_buffers(&internal_aov, IW, IH, aov_mask);
      aov_target = &internal_aov;
    }
  }
  // P4/PC7 motion and position guides: the transport only accumulates the
  // primary-ray depth plane; the host resolves both planes after the
  // per-sample average.
  std::vector<float> guide_depth;
  if (aov_target && (want_motion || want_position))
    guide_depth.assign(size_t(IW) * size_t(IH), 0.0f);
  const int bounces = d.bounces;
  // Fold the intensity knobs into the radiance once instead of on every hit.
  const Vec3 sun_radiance = (d.sun_present && d.sun_active)
                                ? d.sun_color * d.sun_intensity
                                : Vec3{0, 0, 0};
  auto environment = [&](const Vec3& dir, int aspect) {
    const PlanEnvironmentSet& set = d.environments;
    const PlanEnvironment& record = set.aspect[aspect];
    // An unclaimed aspect is black. A claimed camera aspect owns the
    // background override; indirect/reflection/refraction never apply it.
    if (!record.selected) return Vec3{0, 0, 0};
    if (aspect == 0 && !record.background_visible)
      return record.background_color * record.background_intensity;
    return environment_radiance(record, dir, d.images);
  };
  auto clamp_gi = [&](const Vec3& c) {
    if (!d.gi_clamp) return c;
    return Vec3{std::min(c.x, d.gi_clamp_value), std::min(c.y, d.gi_clamp_value),
                std::min(c.z, d.gi_clamp_value)};
  };
  // Firefly clamp: bound one completed sample's Rec.709 luminance and scale RGB
  // by the same factor, so the hue is untouched and only the tail moves.
  auto clamp_firefly_sample = [&](const Vec3& c) {
    if (!(d.clamp_firefly > 0.0)) return c;
    const double lum = 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
    if (!(lum > d.clamp_firefly)) return c;
    return c * (d.clamp_firefly / lum);
  };
  // OV3 light table (docs/design/34 §4 OV3). One host-built table feeds both
  // backends: analytic lights first, then emissive triangles in geometry
  // order. Linking/blockers keep the legacy per-light NEE below because the
  // table's selection probability is global.
  //
  // S1 AI light sampling owns the table when `light.sampling = ai` and the
  // scene is above the vote threshold. Samples before `vote_collect_end`
  // always feed the vote ring, so the first CDF rebuild lands at the warm-up
  // boundary; `light.ai_update` then decides whether later batches keep
  // rebuilding (on) or the CDF freezes (off). `uniform` leaves the table
  // const-in-use and byte-identical to OV3.
  std::vector<LightTableEntry> light_table = build_light_table(d);
  const bool ai_lights = d.light_sampling == kPlanLightSamplingAi &&
                         !opt.debug_sample &&
                         light_votes_enabled(int(light_table.size()));
  LightVoteState light_votes;
  if (ai_lights) light_votes_reset(&light_votes, light_table.size());
  long long light_vote_observations = 0;
  int light_vote_updates = 0;
  const bool volume_lights = light_table_has_power(light_table);
  const std::vector<std::vector<int>> tri_light_local =
      build_tri_light_local(d, light_table);
  const int direct_mode = std::max(0, std::min(2, opt.direct_mode));
  bool any_linking = !d.blockers.empty();
  for (const PlanLight& l : d.lights)
    if (!l.include.empty() || !l.exclude.empty()) any_linking = true;
  const bool mis_ok = !any_linking;
  const bool env_emits =
      d.environments.aspect[1].selected && d.environments.aspect[1].emits;
  // Environment importance sampling (docs/design/66 §6.2). Opt-in: it changes
  // the estimator's sampling distribution (and therefore the RNG stream), so
  // default renders stay byte-identical. The same table feeds environment NEE,
  // the BSDF-gather MIS weight, and the caustic map's environment photons.
  EnvironmentCdf env_cdf;
  if (opt.environment_is && env_emits)
    build_environment_cdf(d.environments.aspect[1], d.images, &env_cdf);
  const EnvironmentCdf* env_cdf_ptr = env_cdf.valid() ? &env_cdf : nullptr;
  // OV3.5 caustic photon map (docs/design/36). Opt-in; off allocates nothing
  // and consumes no RNG draws, so the camera stream and the golden hashes stay
  // unchanged. The CPU oracle builds one deterministic map for its single
  // batch (pass 0) before the camera pass; the Metal path rebuilds per batch.
  CausticMap caustic_map;
  long long caustic_requested = 0;
  if (opt.caustics != 0) {
    caustic_requested = std::max(1024, std::min(8388608, opt.caustic_photons));
    const int caustic_bounces = std::max(1, std::min(32, opt.caustic_max_bounces));
    const double radius_scale =
        std::max(1e-5, std::min(0.1, opt.caustic_radius_scale));
    if (direct_mode != 2) {
      caustic_map.state = "disabled: direct_mode != 2";
    } else if (any_linking) {
      caustic_map.state = "disabled: light linking or blocker";
    } else if (!d.sdfs.empty()) {
      // The photon kernel has no SDF binding in M0; refuse the combination on
      // both transports so the oracle cannot report a CPU-only caustic.
      caustic_map.state = "disabled: procedural OslSdf";
    } else {
      Vec3 center{0, 0, 0};
      const double diag = scene_diagonal(d, &center);
      const double radius = std::max(1e-6, diag * radius_scale);
      const uint64_t seed =
          0xC0A5A11CE5EEDull ^
          (uint64_t(opt.sample_offset) * 0x9E3779B97F4A7C15ull);
      caustic_map = build_caustic_map(d, light_table, sun_radiance,
                                      d.sun_present && d.sun_active, radius,
                                      int(caustic_requested), caustic_bounces,
                                      env_cdf_ptr, seed);
    }
  }
  const bool caustics_run = caustic_map.active;
  // OV3.5b: the map owns the environment transport only when it actually
  // emitted environment photons. Without them the camera path keeps its env
  // gather, or a diffuse -> glass -> sky path would lose light.
  const bool caustic_map_has_environment =
      caustics_run && caustic_map.has_environment;
  // Neural radiance cache (docs/design/43 §5). One cache per render, trained
  // from fully traced suffixes and queried at the first diffuse bounce after
  // warm-up. Off by default, so nothing below consumes RNG or changes pixels
  // unless the scene opts in. Diagnostic debug traces bypass it so every
  // requested sample is fully traced.
  const bool debug_mode = static_cast<bool>(opt.debug_sample);
  const bool nrc_on = d.nrc_enabled && !debug_mode;
  constexpr int kNrcOnlineTrainPeriod = 8;
  NrcCache nrc;
  long long nrc_queries = 0;
  if (nrc_on) {
    Vec3 nrc_center{0, 0, 0};
    const double nrc_diagonal = scene_diagonal(d, &nrc_center);
    nrc = NrcCache(nrc_center, nrc_diagonal * 0.5);
  }
  // Adaptive sampling (docs/design/08): the gate is inert when the budget is
  // below the minimum. `counts` is only populated for an active gate.
  const bool adaptive = !debug_mode && d.adaptive && spp >= d.adaptive_min_samples;
  const int adaptive_min = std::min(d.adaptive_min_samples, spp);
  const double adaptive_strength = d.adaptive_strength;
  std::vector<int> sample_counts;
  if (adaptive) sample_counts.assign(size_t(IW) * IH, 0);
  int actual_min = spp, actual_max = spp;
  long long total = 0;
  // The camera pass accumulates per pixel across two phases so the NRC
  // warm-up is global: every pixel's warm-up samples are traced and trained
  // before any pixel queries the cache (docs/design/43 §10). With the cache
  // off the first phase is empty and the second covers 0..spp, so the loop
  // stays pixel-major and cache-off images remain bit-identical.
  std::vector<Vec3> pixel_color(size_t(IW) * IH, Vec3{0, 0, 0});
  std::vector<int> pixel_count(size_t(IW) * IH, 0);
  std::vector<double> pixel_sum_lum(adaptive ? size_t(IW) * IH : 0, 0.0);
  std::vector<double> pixel_sumsq_lum(adaptive ? size_t(IW) * IH : 0, 0.0);
  const int warmup_end = nrc_on ? std::min(spp, d.nrc_warmup_spp) : 0;
  // First vote-CDF rebuild boundary (S1): warm-up samples feed the ring on
  // the power CDF, then the CDF is rebuilt. Declared before `trace_pixel`
  // because the sampling loop reads it to gate later observations.
  const int vote_collect_end =
      ai_lights ? std::min(spp, std::max(warmup_end, kLightVoteWarmupSpp)) : 0;
  auto trace_pixel = [&](const int x, const int y, const int si_begin,
                         const int si_end, const bool allow_adaptive_stop,
                         const bool skip_if_converged = false) {
    const size_t pidx = size_t(y) * IW + x;
    Vec3& col = pixel_color[pidx];
    int& count = pixel_count[pidx];
    double sum_lum = adaptive ? pixel_sum_lum[pidx] : 0.0;
    double sumsq_lum = adaptive ? pixel_sumsq_lum[pidx] : 0.0;
    // Batched vote updates re-enter a pixel per batch; a pixel that already
    // converged must not resume. (One-shot phases never re-enter, so the
    // historical first-query-sample behavior is unchanged there.)
    if (skip_if_converged && adaptive && count >= adaptive_min) {
      const double mean = sum_lum / double(count);
      const double var =
          std::max(0.0, sumsq_lum / double(count) - mean * mean);
      const bool converged =
          mean > 0.0
              ? std::sqrt(var / double(count)) <= adaptive_strength * mean
              : var == 0.0;
      if (converged) return;
    }
    for (int si = si_begin; si < si_end; ++si) {
      const uint64_t stream = opt.sample_offset + uint64_t(si);
      Rng rng(uint64_t(y) * 73856093ull ^ uint64_t(x) * 19349663ull ^ (stream * 83492791ull + 1));
      double u = (x + rng.unit()) / IW * 2 - 1 + shift_x;
      double v = 1 - (y + rng.unit()) / IH * 2 + shift_y;
      // R6: radial lens warp on the film plane, before the ray is formed.
      // `k = 0` is the historical path and keeps the sample stream identical.
      camera_lens_warp(u, v, film_aspect, d.lens_distortion, &u, &v);
      Ray r;
      if (d.ortho) {
        r.o = d.cam_pos + right * (u * ortho_half_w) +
              up * (v * ortho_half_h);
        r.d = fwd;
      } else {
        r.o = d.cam_pos;
        r.d = (fwd + right_tan * u + up_tan * v).normalize();
      }
      // Thin-lens DOF disc (fStop > 0): jitter the origin on the lens disc
      // and aim at the focus plane. The historical circular lens keeps its
      // original sampler; shaped lenses use uniform-area rejection. `ap_x` /
      // `ap_y` retain the normalized aperture sample for the optical-vignette
      // clip below without disturbing either sampler's draw order.
      double ap_x = 0.0, ap_y = 0.0;
      bool vignetted = false;
      if (d.realistic_lens) {
        // Realistic lens (design 25 §6g): sample the physical stop (or its
        // centre for a pinhole), then trace the film point backwards through
        // the prescription. Reusing the shaped-aperture sampler keeps blades,
        // aspect, roundedness, edge softness, and the central obstruction in
        // the bokeh.
        if (d.fstop > 0) {
          if (circular_lens) {
            const double a = rng.unit() * 2 * M_PI;
            const double u_ap = rng.unit();
            ap_x = std::cos(a) * u_ap;
            ap_y = std::sin(a) * u_ap;
          } else {
            aperture_sample(rng, d.aperture_aspect, d.aperture_blades,
                            d.aperture_rotation_deg, d.aperture_roundedness,
                            d.aperture_edge, d.central_obstruction, &ap_x,
                            &ap_y);
          }
        }
        const double qx = ap_x * d.lens_stop_radius_m;
        const double qy = ap_y * d.lens_stop_radius_m;
        // Pixel → film point. The optics invert the image, so the reverse
        // trace starts from the negated film coordinate; pixel +x then leaves
        // the front element toward world +right.
        const double film_x =
            u * 0.5 * d.film_w_mm * d.pixel_aspect / 1000.0;
        const double film_y = v * 0.5 * d.film_w_mm / aspect / 1000.0;
        const Vec3 film_point{-film_x, -film_y, 0.0};
        double ux = d.lens_k_pupil * qx + d.lens_k_chief * film_point.x;
        double uy = d.lens_k_pupil * qy + d.lens_k_chief * film_point.y;
        // Fixed-Jacobian pupil solve. The rear-group paraxial map starts the
        // launch slope; three exact stop-plane traces land the ray on the
        // requested iris sample well inside a micrometre.
        for (int it = 0; it < 3; ++it) {
          double sx = 0.0, sy = 0.0;
          if (!lens_stop_point(d.lens, d.lens_film_mm, film_point, ux, uy,
                               &sx, &sy))
            break;
          ux -= (sx - qx) * d.lens_k_pupil;
          uy -= (sy - qy) * d.lens_k_pupil;
        }
        const LensTrace trace =
            lens_trace(d.lens, d.lens_film_mm, film_point, ux, uy,
                       d.lens_stop_radius_m, d.lens_pinhole);
        if (!trace.valid) {
          // Blocked by the iris or an element clear aperture. The blocked
          // sample contributes black, which is the mechanical vignette of a
          // real prescription (and the source of its cat's-eye pupil).
          vignetted = true;
        } else {
          r.o = d.cam_pos + right * trace.origin.x +
                up * trace.origin.y + fwd * trace.origin.z;
          r.d = (right * trace.dir.x + up * trace.dir.y +
                 fwd * trace.dir.z)
                    .normalize();
        }
      } else if (d.fstop > 0 && !d.ortho) {
        // C3e field curvature (design 25 §6e): shift the per-sample focus
        // distance by the normalized field radius. `0` leaves the historical
        // axial focus plane untouched.
        const double focus_eff = d.seidel_aberrations
                                     ? camera_field_curvature_focus(
                                           d.focus_dist, u, v, film_aspect,
                                           d.field_curvature)
                                     : d.focus_dist;
        Vec3 focal_pt = d.cam_pos + r.d * (focus_eff / r.d.dot(fwd));
        const double rr = d.focal_len_mm / (2 * d.fstop) / 1000.0;
        if (circular_lens) {
          double a = rng.unit() * 2 * M_PI;
          const double u = rng.unit();
          const double rad = rr * u;
          r.o = r.o + right * (std::cos(a) * rad) + up * (std::sin(a) * rad);
          ap_x = std::cos(a) * u;
          ap_y = std::sin(a) * u;
        } else {
          double ax = 0.0, ay = 0.0;
          aperture_sample(rng, d.aperture_aspect, d.aperture_blades,
                          d.aperture_rotation_deg, d.aperture_roundedness,
                          d.aperture_edge, d.central_obstruction, &ax, &ay);
          r.o = r.o + right * (ax * rr) + up * (ay * rr);
          ap_x = ax;
          ap_y = ay;
        }
        // C3e Seidel set (design 25 §6e): displace the convergence point by
        // the third-order transverse offset. The flag-off and all-zero paths
        // skip the helper, so the historical lens is bit-identical.
        if (d.seidel_aberrations &&
            (d.spherical_aberration != 0.0 || d.coma != 0.0 ||
             d.astigmatism != 0.0)) {
          double du = 0.0, dv = 0.0;
          camera_seidel_offset(u, v, ap_x, ap_y, film_aspect,
                               d.spherical_aberration, d.coma,
                               d.astigmatism, &du, &dv);
          focal_pt = focal_pt + right * (du * half_h) + up * (dv * half_h);
        }
        r.d = (focal_pt - r.o).normalize();
      }
      // C3d optical vignette (design 25 §6d): clip the primary sample against
      // the barrel opening. Disabled defaults return false without touching
      // the ray, so every existing image stays bit-identical. A clipped
      // sample contributes black, so it skips the bounce loop entirely.
      const double vignette_radius =
          d.fstop > 0 ? d.focal_len_mm / (2 * d.fstop) / 1000.0 : 0.0;
      vignetted =
          vignetted || camera_barrel_clip(
                           ap_x, ap_y, r.d.dot(right), r.d.dot(up),
                           r.d.dot(fwd), d.optical_vignette_distance,
                           vignette_radius, d.optical_vignette_scale);
      // C3c near/far clip (design 25 §6c). The planes are perpendicular to the
      // view axis, so the ray parameter is `depth / dot(dir, fwd)`. The near
      // plane offsets the origin; the far plane caps the primary hit search.
      // Both channels default to 0 = disabled, keeping historical rays
      // unbounded and bit-identical.
      double clip_near = 0.0, clip_far = 1e30;
      camera_clip_interval(r.d.dot(fwd), d.near_clip, d.far_clip, &clip_near,
                           &clip_far);
      if (clip_near > 0.0) r.o = r.o + r.d * clip_near;
      Vec3 path{0, 0, 0};
      Vec3 through{1, 1, 1};
      // B1a medium tracking: index of the material whose interior the ray
      // is in, or -1. Single level (no nested dielectrics in this slice).
      // B1b: the wavelength band chosen at entry rides with the medium
      // (-1 when the medium is not dispersive).
      int inside = -1;
      int inside_band = -1;
      // Primary-hit AOV payload for this sample. Background is the default;
      // a primary hit overwrites it. Material stays categorical.
      Vec3 aov_normal{0, 0, 0};
      Vec3 aov_albedo{0, 0, 0};
      double aov_depth = 0.0;
      float aov_material = -1.0f;
      // OV3 MIS state carried from the previous BSDF sample.
      Vec3 prev_pos = r.o;
      double prev_pdf = 0.0;
      bool prev_specular = true;
      bool prev_use_mis = false;
      // Ray-class tag for the next environment miss (docs/design/62 §5.1).
      // 0 camera, 1 indirect, 2 reflection, 3 refraction. Set where the
      // scatter branch is chosen; never inferred from prev_specular, because
      // a glass Fresnel exit sets that for both reflect and refract.
      int next_aspect = 0;
      // OV3.5 de-duplication state (docs/design/36 §5.3): `after_diffuse`
      // marks a non-delta scatter already on the camera path, and
      // `delta_since_diffuse` marks a glass event since that scatter. Light
      // that arrives through that sequence belongs to the photon map, so the
      // path must not gather it again from an emitter/environment hit.
      bool after_diffuse = false;
      bool delta_since_diffuse = false;
      // LT1 per-bounce-class counters (docs/design/58 §1). They count the
      // events this path actually took; -1 budget never consults them.
      int diffuse_events = 0;
      int glossy_events = 0;
      int specular_events = 0;
      // NRC sample policy. During warm-up every path is traced completely
      // and its suffix is a training target. After warm-up a frozen cache
      // only queries; online training keeps tracing every Nth path so the
      // cache can follow animation without a precomputation pass.
      const bool nrc_warmup = nrc_on && si < d.nrc_warmup_spp;
      const bool nrc_training_sample =
          nrc_on && (nrc_warmup ||
                     (d.nrc_online_training &&
                      (si % kNrcOnlineTrainPeriod == 0)));
      // Never query before the first optimizer step: an untrained cache
      // would return near-zero radiance and darken the first pixels.
      const bool nrc_ready = nrc_on && nrc.training_steps() > 0;
      const bool nrc_query_sample =
          nrc_on && nrc_ready && !nrc_training_sample;
      bool nrc_probe = false;
      NrcFeatures nrc_features;
      Vec3 nrc_path_before{0, 0, 0};
      Vec3 nrc_through{1, 1, 1};
      const int sample_bounces = vignetted ? 0 : bounces;
      // TV1: keep the camera ray and the primary-hit distance for the volume
      // composite. Later bounces mutate `r`; the medium only occupies the
      // camera segment and its transmittance attenuates the whole path.
      const Ray primary_ray = r;
      double primary_hit_t = clip_far;
      for (int b = 0; b < sample_bounces; ++b) {
        Hit best;
        if (b == 0) best.t = clip_far;  // far clip bounds the primary hit
        if (d.has_sphere) ray_sphere(r, d.sphere, &best);
        for (auto& p : d.planes) ray_plane(r, p, &best);
        for (const PlanSdf& sdf : d.sdfs) ray_sdf(r, sdf, &best);
        for (size_t i = 0; i < d.meshes.size(); ++i)
          ray_mesh_ref(r, d.meshes[i], int(i), &best);
        if (b == 0 && best.hit) primary_hit_t = best.t;
        if (!best.hit) {
          const int aspect = (b == 0) ? 0 : next_aspect;
          const Vec3 sky = environment(r.d, aspect);
          double w = 1.0;
          const bool mis_gather =
              b > 0 && direct_mode == 2 && prev_use_mis && !prev_specular &&
              prev_pdf > 0.0 && env_emits;
          if (mis_gather) {
            const double p_light =
                env_cdf_ptr ? env_cdf_ptr->pdf(r.d) : 1.0 / (4.0 * M_PI);
            w = prev_pdf / (prev_pdf + p_light);
          }
          const bool gather =
              (b == 0) || !prev_use_mis || direct_mode == 0 ||
              direct_mode == 2;
          // OV3.5: a diffuse -> glass -> environment path is the caustic the
          // map already owns at the last diffuse vertex. Gathering it here
          // would count the same light twice.
          const bool caustic_owns =
              caustics_run && caustic_map_has_environment && after_diffuse &&
              delta_since_diffuse;
          if (gather && !caustic_owns) {
            const Vec3 contrib = through * sky * w;
            path = path + (b > 0 ? clamp_gi(contrib) : contrib);
          }
          break;
        }
        if (b == 0) {
          aov_normal = best.n;
          // Report depth from the camera, not from the clipped ray origin.
          aov_depth = best.t + clip_near;
          aov_material = float(best.material);
        }
        const PlanMaterial fallback;
        const PlanMaterial* material_ptr =
            (best.material >= 0 && best.material < int(d.materials.size()))
                ? &d.materials[best.material]
                : &fallback;
        // Direct sun with a full-visibility shadow ray. Skipped on the
        // interior side of the tracked boundary (no direct light through
        // glass in this slice). Terminator policy (docs/architecture/10
        // §3): BRDF evaluation uses the shading normal when the mesh opts
        // into smooth shading; ray construction and the visibility gate
        // stay geometric.
        Vec3 brdf_n = best.n;
        if (best.mesh >= 0 && d.meshes[size_t(best.mesh)].smooth_shading) {
          brdf_n = best.sn;
        }
        // Native MaterialX: evaluate the compiled graph at this hit and
        // replace the plan-time flat channels with the per-hit values.
        PlanMaterial shader_material;
        if (material_ptr->shader) {
          shader_material = *material_ptr;
          apply_materialx_surface(&shader_material, best.object_p, best.uv,
                                  brdf_n, best.tri, &d.images);
          material_ptr = &shader_material;
        }
        const PlanMaterial& mat = *material_ptr;
        // Beer absorption for the segment just traveled inside a medium.
        if (inside >= 0 && inside < int(d.materials.size())) {
          const PlanMaterial& m = d.materials[size_t(inside)];
          through = through * beer_tint(m.transmission_color,
                                        m.transmission_depth, best.t);
          if (!finite3(through)) break;
        }
        const bool same_boundary = inside >= 0 && best.material == inside;
        if (inside >= 0 && !same_boundary) {
          // A hit on any other surface ends the tracked medium (the
          // documented B1 simplification standing in for nested media).
          inside = -1;
          inside_band = -1;
        }
        const Vec3 albedo =
            eval_material_albedo(mat, best.object_p, best.uv, &d.images);
        if (b == 0) aov_albedo = albedo;
        const double roughness =
            eval_material_roughness(mat, best.object_p, best.uv, &d.images);
        const double diffuse_roughness =
            effective_diffuse_roughness(mat, roughness);
        const double specular =
            eval_material_specular(mat, best.object_p, best.uv, &d.images);
        // Specular Tint colours the dielectric F0 (tetopath's specularColor).
        const Vec3 specular_f0 =
            Vec3{specular, specular, specular} * mat.specular_color;
        // Phase H round edges (docs/architecture/12 §3): near a crease,
        // bend the shading normal toward the two-face bisector. This is a
        // shading-only effect; positions and the AOV geometric normal do
        // not change.
        if (best.mesh >= 0 && mat.round_edges > 0.0 &&
            best.rd < mat.round_edges && best.rn.len() > 0.5) {
          double k = 1.0 - best.rd / mat.round_edges;
          k = std::max(0.0, std::min(1.0, k));
          k = k * k * (3.0 - 2.0 * k) * mat.round_edges_roundness;
          brdf_n = (brdf_n + (best.rn - brdf_n) * k).normalize();
        }
        // Phase B3 bump/normal maps (docs/design/19 §3). The base maps
        // perturb the shading normal; the coating maps are relative to it.
        // Both are tangent-space data and require the hit triangle's UV
        // frame, so analytic shapes keep their unperturbed normal.
        brdf_n = eval_material_shading_normal(mat, false, brdf_n, best.tri,
                                              best.object_p, best.uv,
                                              &d.images);
        Vec3 coat_n = brdf_n;
        if (mat.coat > 0.0) {
          coat_n = eval_material_shading_normal(mat, true, brdf_n, best.tri,
                                                best.object_p, best.uv,
                                                &d.images);
        }
        const std::string object_name =
            (best.object_name && !best.object_name->empty())
                ? *best.object_name
                : (best.mesh >= 0 ? d.meshes[size_t(best.mesh)].name
                                  : (d.has_sphere ? d.sphere.name : std::string()));
        const std::string object_collection =
            (best.object_collection && !best.object_collection->empty())
                ? *best.object_collection
                : (best.mesh >= 0
                       ? d.meshes[size_t(best.mesh)].collection
                       : (d.has_sphere ? d.sphere.collection : std::string()));
        // OV3: only cosine-sampled diffuse lobes have a validated BSDF
        // density (cos/pi). Oren-Nayar at roughness 0 is the Lambert fast
        // path exactly; at nonzero roughness its BRDF is denser/darker but
        // the sampling density is still cosine, so the MIS weight would be
        // valid only if the throughput were f*cos/pdf instead of albedo.
        // Keep it on the legacy gather for now. Metal/glass/coat/sheen stay
        // there too.
        const bool use_mis =
            mat.model == kMaterialDiffuse &&
            (mat.diffuse_model == 0 || !(diffuse_roughness > 0.0)) &&
            !is_transmissive(mat) && mat.sheen <= 0.0 && mat.coat <= 0.0 &&
            mis_ok;
        const Vec3 emitted = mat.emission_color * mat.emission_weight;
        const bool emissive = light_luminance(emitted) > 0.0;
        int hit_light = -1;
        if (best.mesh >= 0 && best.tri) {
          const PlanMesh& pm = d.meshes[size_t(best.mesh)];
          const int local = int(best.tri - pm.mesh->tris.data());
          if (local >= 0 &&
              local < int(tri_light_local[size_t(best.mesh)].size())) {
            hit_light = tri_light_local[size_t(best.mesh)][size_t(local)];
          }
        }
        bool emissive_front =
            best.mesh < 0 || best.n.dot(r.d * -1.0) > 0.0;
        if (hit_light >= 0 && light_table[size_t(hit_light)].two_sided)
          emissive_front = true;

        // Emitted radiance is visible on the camera hit and gathered from
        // BSDF-sampled hits. In MIS mode the gather is balanced against the
        // light-table NEE that sampled the same triangle. When the caustic
        // map owns a diffuse -> glass -> emitter path, skip the gather here
        // (docs/design/36 §5.3); directly visible emission on the primary
        // hit has `after_diffuse == false` and stays intact.
        const bool caustic_owns_emitter =
            caustics_run && after_diffuse && delta_since_diffuse;
        if (!same_boundary && emissive && emissive_front &&
            !caustic_owns_emitter) {
          if (b == 0) {
            path = path + through * emitted;
          } else if (!prev_use_mis) {
            path = path + clamp_gi(through * emitted);
          } else if (direct_mode != 1) {
            double w = 1.0;
            if (direct_mode == 2 && !prev_specular && prev_pdf > 0.0 &&
                hit_light >= 0) {
              const double p_select = double(
                  light_table_select_pdf(light_table, hit_light));
              const double p_light = cpu_light_pdf_sa(
                  light_table, hit_light, p_select, prev_pos, best.p);
              if (p_light > 0.0) w = prev_pdf / (prev_pdf + p_light);
            }
            path = path + clamp_gi(through * emitted * w);
          }
        }

        // OV3.5: add the photon-map estimate at every eligible Lambert
        // vertex, including the primary hit and the final gather-only
        // bounce. `use_mis` is exactly the receiver set the photon pass
        // deposits on. Below the primary hit the term is indirect and goes
        // through the same clamp as the other indirect terms.
        if (caustics_run && use_mis) {
          const Vec3 caustic =
              caustic_gather(caustic_map, best.p, brdf_n, albedo);
          const Vec3 term = through * caustic;
          path = path + (b > 0 ? clamp_gi(term) : term);
        }

        // The final indirect vertex is gather-only: no NEE and no BSDF
        // sample. The primary hit is always directly lit even when the
        // depth budget is one, so `maxDepth = 1` stays a lit image.
        if (b + 1 >= bounces && b > 0) break;

        if (!same_boundary && direct_mode != 0) {
          Vec3 l_dir = d.sun_dir;
          Vec3 bias = best.p + best.n * (1e-3 + d.sun_shadow_bias);
          // Smooth terminator (docs/architecture/10 §3): the visibility
          // test stays on the geometric normal so the shadow ray cannot
          // start inside the polygon, but the band where the facet faces
          // away while the interpolated normal faces the light is not
          // traced. The BRDF still uses the shading normal, so the sun
          // fades smoothly instead of ending on a facet edge.
          const bool sun_reaches =
              sun_receives(d, object_name, object_collection);
          const double sun_vis =
              !sun_reaches || l_dir.dot(best.n) <= 0.0
                  ? 0.0
                  : (!d.sun_shadows
                         ? 1.0
                         : light_visibility(d, Ray{bias, l_dir}, 1e30));
          if (sun_vis > 0.0) {
            const Vec3 f0 = is_transmissive(mat)
                                ? dielectric_f0_colored(mat)
                                : specular_f0;
            const double diffuse_scale =
                is_transmissive(mat) ? (1.0 - mat.transmission) : 1.0;
            const Vec3 sun = through *
                            sun_brdf(brdf_n, l_dir, (r.d * -1.0), mat.model,
                                     mat.metalness, albedo, roughness, f0,
                                     diffuse_scale,
                                     mat.diffuse_model, diffuse_roughness,
                                     mat.sheen_color, mat.sheen,
                                     mat.sheen_roughness,
                                     mat.coat, mat.coat_roughness,
                                     mat.coat_ior, mat.coat_darkening,
                                     coat_n) *
                            sun_radiance * sun_vis;
            path = path + (b > 0 ? clamp_gi(sun) : sun);
          }

          // OV3: one CDF-selected light per bounce, then `taps`
          // independent samples of that light. Delta lights divide by the
          // discrete selection probability; area/emissive lights use the
          // area->solid-angle pdf and combine with the BSDF sample.
          if (!light_table.empty()) {
            int li = -1;
            double p_select = 0.0;
            const float u_sel = float(rng.unit());
            if (any_linking) {
              // CPU-only linking: filter the candidates and rebuild the
              // selection mass for this hit. MIS is disabled in this case.
              double total_w = 0.0;
              for (size_t k = 0; k < light_table.size(); ++k) {
                const LightTableEntry& e = light_table[k];
                if (e.kind == 0 && k < d.lights.size() &&
                    !light_receives(d.lights[k], object_name,
                                    object_collection))
                  continue;
                total_w += light_table_weight(e);
              }
              if (total_w > 0.0) {
                double target = double(u_sel) * total_w;
                double acc = 0.0;
                for (size_t k = 0; k < light_table.size(); ++k) {
                  const LightTableEntry& e = light_table[k];
                  if (e.kind == 0 && k < d.lights.size() &&
                      !light_receives(d.lights[k], object_name,
                                      object_collection))
                    continue;
                  const double w = light_table_weight(e);
                  acc += w;
                  if (target < acc) {
                    li = int(k);
                    p_select = w / total_w;
                    break;
                  }
                }
              }
            } else {
              li = light_table_select(light_table, u_sel);
              p_select = double(
                  light_table_select_pdf(light_table, li));
            }
            // Emissive triangles are also seen by the BSDF gather. Without
            // a MIS weight (non-Lambert lobes) the gather is the estimator,
            // so the NEE sample is skipped rather than counted twice.
            // Analytic lights have no geometry and stay NEE-only at every
            // lobe.
            if (li >= 0 && light_table[size_t(li)].kind == 1 && !use_mis)
              li = -1;
            if (li >= 0) {
              const LightTableEntry& light = light_table[size_t(li)];
              const int kind = light.kind;
              const int taps = light_taps(light);
              Vec3 sum{0, 0, 0};
              double vote_lum = 0.0;
              for (int tap = 0; tap < taps; ++tap) {
                CpuLightSample ls = cpu_sample_light_at(
                    light_table, li, p_select, best.p, rng);
                if (!ls.valid) continue;
                double attenuation = 1.0;
                if (kind == 0 && light.type == kPlanLightSpot) {
                  const Vec3 from_light =
                      (best.p - light.position).normalize();
                  const double cosang = light.direction.dot(from_light);
                  const double outer =
                      std::cos(light.cone_angle * M_PI / 180.0);
                  const double inner = std::cos(
                      light.cone_angle * (1.0 - light.penumbra) * M_PI /
                      180.0);
                  if (cosang <= outer) continue;
                  if (inner > outer) {
                    double t = (cosang - outer) / (inner - outer);
                    t = std::max(0.0, std::min(1.0, t));
                    attenuation *= t * t * (3.0 - 2.0 * t);
                  }
                }
                if (kind == 0 && light.type != kPlanLightDirectional &&
                    light.type != kPlanLightArea) {
                  attenuation *= 1.0 / std::max(ls.dist * ls.dist, 1e-6);
                  if (light.range > 0.0) {
                    const double x = ls.dist / light.range;
                    if (x >= 1.0) continue;
                    const double w = 1.0 - x * x * x * x;
                    attenuation *= w * w;
                  }
                }
                if (ls.wi.dot(best.n) <= 0.0) continue;
                // The shadow ray starts on a normal-offset origin. For an
                // area/emissive sample the endpoint is a point on the
                // emitter, so the distance must be measured from that
                // origin, not from the shading point: the old
                // `dist - 1e-3` test let the ray hit the emitter's own
                // triangle at grazing angles. Both backends use this form.
                const Vec3 shadow_origin =
                    best.p + best.n * (1e-3 + light.shadow_bias);
                Vec3 shadow_dir = ls.wi;
                double max_t = 1e30;
                if (!ls.delta) {
                  const Vec3 to_light = ls.p - shadow_origin;
                  const double t_light = to_light.len();
                  if (t_light <= 1e-3) continue;
                  max_t = std::max(1e-3, t_light - 1e-4);
                  if (t_light > 1e-9)
                    shadow_dir = to_light * (1.0 / t_light);
                }
                const double vis =
                    light.shadows
                        ? light_visibility(d,
                                           Ray{shadow_origin, shadow_dir},
                                           max_t)
                        : 1.0;
                if (vis <= 0.0) continue;
                Vec3 diff_part, spec_part;
                direct_brdf_parts(
                    brdf_n, ls.wi, (r.d * -1.0), mat.model, mat.metalness,
                    albedo, roughness,
                    is_transmissive(mat)
                        ? dielectric_f0_colored(mat)
                        : specular_f0,
                    is_transmissive(mat) ? (1.0 - mat.transmission) : 1.0,
                    mat.diffuse_model, diffuse_roughness, mat.sheen_color,
                    mat.sheen, mat.sheen_roughness, mat.coat,
                    mat.coat_roughness, mat.coat_ior, mat.coat_darkening,
                    coat_n, &diff_part, &spec_part);
                const Vec3 brdf =
                    kind == 1 ? diff_part + spec_part
                              : diff_part * light.diffuse_weight +
                                    spec_part * light.specular_weight;
                // S1a vote: the geometry/visibility-weighted contribution
                // before any Monte Carlo pdf division. Voting with `sum`
                // instead would reward lights only because we sampled them
                // rarely (the 1/p feedback loop); this quantity is the light's
                // actual delivered radiance at this hit.
                if (ai_lights)
                  vote_lum += light_luminance(brdf * ls.le * (attenuation * vis));
                if (ls.delta) {
                  sum = sum + brdf * ls.le * (attenuation * vis / p_select);
                } else {
                  // Only MIS mode balances the NEE sample against the
                  // cosine gather. NEE-only (mode 1) has no gather, so its
                  // estimator must stay at full weight.
                  const bool mis_weight = use_mis && direct_mode == 2;
                  const double p_bsdf =
                      mis_weight ? std::max(0.0, brdf_n.dot(ls.wi)) / M_PI
                                 : 0.0;
                  const double mis =
                      mis_weight ? ls.pdf_sa / (ls.pdf_sa + p_bsdf) : 1.0;
                  sum = sum + brdf * ls.le * (vis * mis / ls.pdf_sa);
                }
              }
              if (taps > 1) sum = sum * (1.0 / double(taps));
              // Vote collection stops at the first rebuild when updates are
              // frozen (`light.ai_update` off); with updates on every sample
              // past the warm-up keeps feeding the next batch's EMA.
              if (ai_lights && taps > 0 &&
                  (d.light_ai_update || si < vote_collect_end) &&
                  light_vote_observe(&light_votes, li,
                                     vote_lum / double(taps)))
                ++light_vote_observations;
              const Vec3 lit = through * sum;
              path = path + (b > 0 ? clamp_gi(lit) : lit);
            }
          }

          // Environment NEE: luminance-CDF sampling when enabled (uniform
          // sphere otherwise), balanced against the cosine BSDF sample. The
          // infinite environment is also seen by the BSDF gather, so this
          // runs only where the balance heuristic can weight the gather
          // (Lambert). The escape branch above uses the same CDF density.
          if (use_mis && env_emits) {
            double p_light = 0.0;
            const Vec3 wi =
                cpu_sample_environment_direction(rng, env_cdf_ptr, &p_light);
            // An environment sample is direct light like any other: local
            // geometry occludes it. Without this trace the sky leaks
            // through the sphere and NEE overestimates the gather.
            const Vec3 shadow_origin = best.p + best.n * 1e-3;
            if (wi.dot(best.n) > 0.0 &&
                light_visibility(d, Ray{shadow_origin, wi}, 1e30) > 0.0) {
              const Vec3 env = environment(wi, 1);
              Vec3 diff_part, spec_part;
              direct_brdf_parts(
                  brdf_n, wi, (r.d * -1.0), mat.model, mat.metalness, albedo,
                  roughness,
                  is_transmissive(mat)
                      ? dielectric_f0_colored(mat)
                      : specular_f0,
                  is_transmissive(mat) ? (1.0 - mat.transmission) : 1.0,
                  mat.diffuse_model, diffuse_roughness, mat.sheen_color,
                  mat.sheen, mat.sheen_roughness, mat.coat,
                  mat.coat_roughness, mat.coat_ior, mat.coat_darkening,
                  coat_n, &diff_part, &spec_part);
              const Vec3 brdf = diff_part + spec_part;
              const bool mis_weight = use_mis && direct_mode == 2;
              const double p_bsdf =
                  mis_weight ? std::max(0.0, brdf_n.dot(wi)) / M_PI : 0.0;
              const double mis =
                  mis_weight ? p_light / (p_light + p_bsdf) : 1.0;
              const Vec3 lit = through * brdf * env * (mis / p_light);
              path = path + (b > 0 ? clamp_gi(lit) : lit);
            }
          }
        }
        // No BSDF sample when this was the last scheduled vertex.
        if (b + 1 >= bounces) break;
        // LT1 shaped Russian roulette. Off takes no draw, so the historical
        // sample stream stays bit-identical. On: continue with probability
        // p = clamp(luminance^power, 0.05, 1) and divide the throughput by p
        // so termination redistributes variance instead of darkening.
        if (d.path_termination_power > 0.0) {
          const double lum = light_luminance(through);
          if (!(lum > 0.0)) break;
          double p = std::pow(lum, d.path_termination_power);
          p = std::min(1.0, std::max(0.05, p));
          if (!(rng.unit() < p)) break;
          through = through * (1.0 / p);
          if (!finite3(through)) break;
        }
        Ray rr;
        if (same_boundary) {
          if (d.bounce_specular >= 0 &&
              specular_events >= d.bounce_specular)
            break;
          ++specular_events;
          // Interior side of the tracked boundary: Beer was applied above;
          // Fresnel-exit or TIR-reflect. Draw order: one Fresnel draw.
          // B1b: the exit uses the entry band's wavelength IOR.
          Vec3 n_eff = best.n;
          if (r.d.dot(n_eff) > 0) n_eff = n_eff * -1.0;
          const double n_use =
              inside_band >= 0 ? dispersion_ior(mat, inside_band) : mat.ior;
          const double f0 = schlick_f0(n_use);
          const double cos_i = std::max(0.0, -r.d.dot(n_eff));
          const double k = 1.0 - n_use * n_use * (1.0 - cos_i * cos_i);
          const double u = rng.unit();
          // Fresnel reflectance is a function of the incident angle, not
          // the transmitted angle: use cos_i, not sqrt(k) (cos_t).
          const double f_exit = k < 0.0 ? 1.0 : schlick(f0, cos_i);
          if (u < f_exit) {
            rr.o = best.p + n_eff * 1e-3;
            rr.d = reflect_dir(r.d, n_eff);
            next_aspect = 2;
          } else {
            Vec3 rd;
            refract_dir(r.d, n_eff, n_use, &rd);
            rr.o = best.p - n_eff * 1e-3;
            rr.d = rd;
            inside = -1;
            inside_band = -1;
            next_aspect = 3;
          }
          prev_pos = best.p;
          prev_pdf = 0.0;
          prev_specular = true;
          prev_use_mis = false;
          // OV3.5: Fresnel exit/TIR is a delta event since the last diffuse
          // scatter (docs/design/36 §5.3).
          delta_since_diffuse = true;
          r = rr;
          continue;
        }
        if (is_transmissive(mat)) {
          // Exterior side of a transmissive Specular: weight-blend the
          // glass lobe (Fresnel reflect / Snell refract) with the legacy
          // bounce so `transmission` keeps a continuous meaning.
          const double w = rng.unit();
          if (w < mat.transmission) {
            if (d.bounce_specular >= 0 &&
                specular_events >= d.bounce_specular)
              break;
            ++specular_events;
            Vec3 n_eff = best.n;
            if (r.d.dot(n_eff) > 0) n_eff = n_eff * -1.0;
            // B1b draw order: weight, band (dispersive only), Fresnel.
            int band = -1;
            double n_use = mat.ior;
            if (is_dispersive(mat)) {
              band = int(rng.unit() * kDispersionBands);
              if (band >= kDispersionBands) band = kDispersionBands - 1;
              n_use = dispersion_ior(mat, band);
            }
            const double f0 = schlick_f0(n_use);
            const double f = schlick(f0, std::max(0.0, -r.d.dot(n_eff)));
            const double u = rng.unit();
            if (u < f) {
              rr.o = best.p + n_eff * 1e-3;
              rr.d = reflect_dir(r.d, n_eff);
              next_aspect = 2;
            } else {
              Vec3 rd;
              if (!refract_dir(r.d, n_eff, 1.0 / n_use, &rd)) {
                rr.o = best.p + n_eff * 1e-3;
                rr.d = reflect_dir(r.d, n_eff);
                next_aspect = 2;
              } else {
                rr.o = best.p - n_eff * 1e-3;
                rr.d = rd;
                inside = best.material;
                inside_band = band;
                if (band >= 0) through = through * band_gain(band);
                next_aspect = 3;
              }
            }
            if (!finite3(through)) break;
            prev_pos = best.p;
            prev_pdf = 0.0;
            prev_specular = true;
            prev_use_mis = false;
            // OV3.5: glass reflect/refract is a delta event (docs/design/36
            // §5.3).
            delta_since_diffuse = true;
            r = rr;
            continue;
          }
          // falls through to the legacy bounce below
        }
        // LT1 class budget: the class of the event we are about to sample.
        // The current vertex has already contributed NEE, emission and the
        // caustic gather, so exhausting a budget stops only the continuation.
        if (use_mis) {
          if (d.bounce_diffuse >= 0 && diffuse_events >= d.bounce_diffuse)
            break;
          ++diffuse_events;
        } else {
          if (d.bounce_glossy >= 0 && glossy_events >= d.bounce_glossy)
            break;
          ++glossy_events;
        }
        // NRC probe at the primary diffuse hit, after direct light, emission
        // and the caustic gather. The cache owns only the indirect
        // continuation, so direct lighting stays crisp and is never cached.
        // A query replaces the rest of the path; a training sample records
        // the vertex and the suffix is measured after the loop.
        if (nrc_on && b == 0 && use_mis) {
          const NrcFeatures probe{best.p, brdf_n, r.d * -1.0, roughness};
          if (nrc_query_sample) {
            path = path + clamp_gi(through * nrc.eval(probe));
            ++nrc_queries;
            break;
          }
          nrc_probe = true;
          nrc_features = probe;
          nrc_path_before = path;
          nrc_through = through;
        }
        // Sky ambient approx + bounce continue (legacy path). Coat darkening
        // attenuates every layer under the coat, including secondary bounces
        // (docs/architecture/11 §4); at coat = 0 this factor is exactly 1.
        const double base_scale = 1.0 - mat.coat * mat.coat_darkening;
        prev_pos = best.p;
        Vec3 bias = best.p + best.n * 1e-3;
        rr.o = bias;
        if (use_mis) {
          // OV3: cosine-sampled Lambert bounce. f * cos / pdf = albedo, so
          // the transport through is the albedo alone and `pdf` is exact
          // for MIS. Draw order matches the MSL kernel.
          double pdf = 0.0;
          const double u1 = rng.unit();
          const double u2 = rng.unit();
          rr.d = cpu_sample_cosine_hemisphere(brdf_n, u1, u2, &pdf);
          through = through * (albedo * base_scale);
          if (!finite3(through)) break;
          prev_pdf = pdf;
          prev_specular = false;
          prev_use_mis = true;
          next_aspect = 1;
        } else {
          // Legacy gather for lobes without a validated sampling density
          // (metal/glass/coat/sheen). Its draws stay in the historical order
          // so the CPU and GPU sample streams agree.
          through = through *
                    ((mat.model == kMaterialMetal ? albedo : albedo * 0.3) *
                     base_scale);
          if (!finite3(through)) break;
          // Smooth-shaded meshes sample the bounce hemisphere around the
          // interpolated shading normal, so the sky/indirect term follows
          // the limit surface instead of the tessellation facets
          // (docs/architecture/10 §3). The origin offset stays geometric.
          rr.d = (brdf_n + Vec3{rng.unit() * 2 - 1, rng.unit() * 2 - 1,
                                rng.unit() * 2 - 1} *
                                 0.8)
                     .normalize();
          if (rr.d.dot(brdf_n) < 0) rr.d = rr.d * -1;
          prev_pdf = 0.0;
          prev_specular = false;
          prev_use_mis = false;
          // Metal and non-transmissive Specular are reflective lobes for
          // environment selection; rough diffuse/coat/sheen stay indirect
          // (design/62 §5.1).
          next_aspect = (mat.model == kMaterialMetal ||
                         (mat.model == kMaterialSpecular &&
                          !is_transmissive(mat)))
                            ? 2
                            : 1;
        }
        // OV3.5: a non-delta scatter resets the de-dup partition.
        after_diffuse = true;
        delta_since_diffuse = false;
        r = rr;
      }
      // The suffix target is the radiance that arrived after the probe,
      // divided by the throughput at the probe. Only fully traced samples
      // reach here with a probe recorded.
      if (nrc_probe) {
        const Vec3 suffix = path - nrc_path_before;
        if (nrc_through.x > 1e-9 && nrc_through.y > 1e-9 &&
            nrc_through.z > 1e-9) {
          const Vec3 target{suffix.x / nrc_through.x,
                            suffix.y / nrc_through.y,
                            suffix.z / nrc_through.z};
          nrc.observe(nrc_features, target);
        }
      }
      // TV1 volume composite (docs/design/69 §7.5). The march covers the
      // camera segment up to `min(primary surface, volume exit)`; the surface
      // and everything behind it are attenuated by the accumulated
      // transmittance. With no surface the same transmittance attenuates the
      // environment. Drawing the jitter here keeps the no-volume RNG stream
      // bit-identical.
      double volume_depth = 0.0;
      double volume_optical = 0.0;
      double volume_temperature = 0.0;
      double volume_flame = 0.0;
      if (!d.volumes.empty() && !vignetted) {
        const PlanVolume& v = d.volumes.front();
        const VolumeMarch vm = march_volume(d, v, primary_ray, primary_hit_t,
                                            clip_near, light_table,
                                            volume_lights, rng);
        path = vm.radiance + (path * vm.transmittance);
        volume_depth = vm.depth;
        volume_optical = vm.optical_depth;
        volume_temperature = vm.temperature;
        volume_flame = vm.flame;
        if (stats) {
          stats->volume_steps += vm.steps;
          stats->volume_shadow_steps += vm.shadow_steps;
        }
      }
      if (aov_target) {
        const size_t pidx = size_t(y) * IW + x;
        if (want_volume_depth)
          aov_target->volume_depth[pidx] += float(volume_depth);
        if (want_density)
          aov_target->density[pidx] += float(volume_optical);
        if (want_temperature)
          aov_target->temperature[pidx] += float(volume_temperature);
        if (want_flame) aov_target->flame[pidx] += float(volume_flame);
        if (want_normal) {
          aov_target->normal[pidx * 3 + 0] += float(aov_normal.x);
          aov_target->normal[pidx * 3 + 1] += float(aov_normal.y);
          aov_target->normal[pidx * 3 + 2] += float(aov_normal.z);
        }
        if (want_depth) aov_target->depth[pidx] += float(aov_depth);
        if (want_motion || want_position)
          guide_depth[pidx] += float(aov_depth);
        if (want_albedo) {
          aov_target->albedo[pidx * 3 + 0] += float(aov_albedo.x);
          aov_target->albedo[pidx * 3 + 1] += float(aov_albedo.y);
          aov_target->albedo[pidx * 3 + 2] += float(aov_albedo.z);
        }
        // Material is categorical: only the first sample may set it.
        if (want_material && si == 0) aov_target->material[pidx] = aov_material;
      }
      // The firefly clamp is the last transport operation: it bounds the
      // sample the film actually sees, after every surface, NEE, caustic and
      // volume contribution has been summed.
      path = clamp_firefly_sample(path);
      // A non-finite sample is dropped rather than accumulated, matching the
      // Metal kernel. `col` is summed in place, so one NaN would poison the
      // pixel for every later pass.
      if (!finite3(path)) path = Vec3{0, 0, 0};
      col = col + path;
      ++total;
      ++count;
      if (debug_mode) {
        DebugSample sample;
        sample.x = x;
        sample.y = y;
        sample.sample = si;
        sample.radiance = path;
        sample.rng_state0 = rng.s[0];
        sample.rng_state1 = rng.s[1];
        opt.debug_sample(sample);
      }
      if (adaptive) {
        // Luminance variance gate: stop when the standard error of the mean
        // luminance is within the requested relative target.
        const double lum = 0.2126 * path.x + 0.7152 * path.y + 0.0722 * path.z;
        sum_lum += lum;
        sumsq_lum += lum * lum;
        if (count >= adaptive_min && count < spp) {
          const double mean = sum_lum / double(count);
          const double var =
              std::max(0.0, sumsq_lum / double(count) - mean * mean);
          const bool converged =
              mean > 0.0
                  ? std::sqrt(var / double(count)) <= adaptive_strength * mean
                  : var == 0.0;
          if (allow_adaptive_stop && converged) break;
        }
      }
    }
    if (adaptive) {
      pixel_sum_lum[pidx] = sum_lum;
      pixel_sumsq_lum[pidx] = sumsq_lum;
    }
  };
  // S1 vote warm-up: the first `kLightVoteWarmupSpp` samples per pixel
  // (and, if NRC is on, its whole warm-up) are traced with the power CDF
  // while feeding the vote ring. The CDF is then rebuilt and the remaining
  // samples use it. With `ai` off or fewer than kLightVoteMinLights lights,
  // `phase0_end` is the historical `warmup_end`, so the loop and its RNG
  // stream are unchanged. With `light.ai_update` on, the query samples are
  // traced in `kLightVoteBatchSpp`-wide batches and the CDF is rebuilt at
  // every batch boundary that still has samples behind it; with it off the
  // CDF freezes after the first rebuild.
  const int vote_end = vote_collect_end;
  const int phase0_end = vote_end > 0 ? vote_end : warmup_end;
  const bool vote_batches = ai_lights && d.light_ai_update && spp > phase0_end;
  struct TraceSegment {
    int begin;
    int end;
    bool allow_stop;
    bool skip_converged;
  };
  std::vector<TraceSegment> trace_segments;
  trace_segments.push_back({0, phase0_end, false, false});
  if (vote_batches) {
    for (int begin = phase0_end; begin < spp;) {
      const int end = std::min(spp, begin + kLightVoteBatchSpp);
      // The first query batch keeps the historical "at least one query
      // sample" behavior; later batches skip converged pixels outright.
      trace_segments.push_back({begin, end, true, trace_segments.size() > 1});
      begin = end;
    }
  } else {
    trace_segments.push_back({phase0_end, spp, true, false});
  }
  bool first_segment = true;
  for (const TraceSegment& segment : trace_segments) {
    if (segment.begin >= segment.end) continue;
    for (int y = 0; y < IH; ++y) {
      if (control && !control->checkpoint()) {
        if (err) *err = "render cancelled";
        return false;
      }
      for (int x = 0; x < IW; ++x) {
        if (control && !control->checkpoint()) {
          if (err) *err = "render cancelled";
          return false;
        }
        // Debug traces one pixel; every other pixel stays black and consumes
        // no RNG so the reported sample stream matches a normal render of
        // that pixel.
        if (debug_mode && (x != opt.debug_x || y != opt.debug_y)) continue;
        // Warm-up samples must be fully traced even when adaptive sampling
        // would already have stopped the pixel, because they are the cache's
        // training targets.
        trace_pixel(x, y, segment.begin, segment.end, segment.allow_stop,
                    segment.skip_converged);
      }
    }
    // Train the observations that did not fill a whole batch, so the query
    // phase starts from every warm-up sample instead of dropping the tail.
    // A failed update (no votes, or every vote dark) keeps the power CDF,
    // which is the same table `uniform` would have used.
    const bool rebuild_here =
        (first_segment && vote_end > 0) ||
        (vote_batches && segment.end < spp);
    if (first_segment) nrc.flush();
    if (rebuild_here &&
        light_votes_update(&light_votes,
                           float(d.light_ai_update_strength))) {
      light_votes_apply(light_votes, &light_table);
      ++light_vote_updates;
    }
    first_segment = false;
  }
  // Resolve the internal film to the output extent. Scale 1 keeps the
  // historical pixel-major loop (and its exact float rounding); scale 2/4
  // averages the s×s internal pixels after each one has been resolved by its
  // own sample count.
  std::vector<int> output_counts;
  if (film_scale == 1) {
    for (int y = 0; y < H; ++y) {
      for (int x = 0; x < W; ++x) {
        const size_t pidx = size_t(y) * IW + x;
        const int count = pixel_count[pidx];
        const Vec3 col = count > 0
                             ? pixel_color[pidx] * (1.0 / double(count))
                             : Vec3{0, 0, 0};
        if (adaptive) {
          sample_counts[pidx] = count;
          actual_min = std::min(actual_min, count);
          actual_max = std::max(actual_max, count);
        }
        (*rgb_out)[pidx * 3 + 0] = float(col.x);
        (*rgb_out)[pidx * 3 + 1] = float(col.y);
        (*rgb_out)[pidx * 3 + 2] = float(col.z);
      }
    }
  } else {
    const int s = film_scale;
    const double block_inv = 1.0 / double(s * s);
    if (adaptive) output_counts.assign(size_t(W) * H, 0);
    for (int oy = 0; oy < H; ++oy) {
      for (int ox = 0; ox < W; ++ox) {
        double r = 0.0, g = 0.0, b = 0.0;
        long long count_sum = 0;
        for (int sy = 0; sy < s; ++sy) {
          for (int sx = 0; sx < s; ++sx) {
            const size_t ip =
                size_t(oy * s + sy) * size_t(IW) + size_t(ox * s + sx);
            const int count = pixel_count[ip];
            const Vec3 col = count > 0
                                 ? pixel_color[ip] * (1.0 / double(count))
                                 : Vec3{0, 0, 0};
            r += col.x;
            g += col.y;
            b += col.z;
            count_sum += count;
          }
        }
        const size_t op = size_t(oy) * size_t(W) + size_t(ox);
        (*rgb_out)[op * 3 + 0] = float(r * block_inv);
        (*rgb_out)[op * 3 + 1] = float(g * block_inv);
        (*rgb_out)[op * 3 + 2] = float(b * block_inv);
        if (adaptive) {
          const int oc = int(double(count_sum) * block_inv);
          output_counts[op] = oc;
          actual_min = std::min(actual_min, oc);
          actual_max = std::max(actual_max, oc);
        }
      }
    }
  }
  (void)px_per_m_per_px;
  // R3 noise-estimate AOV: the relative standard error of the mean luminance,
  // the same statistic the adaptive gate compares to `adaptiveStrength`
  // (docs/design/06 §5). It is derived from the estimator state rather than
  // accumulated per sample, and stays 0 when the gate is off (including
  // `spp < adaptive_min_samples`).
  if (aov_target && want_noise) {
    for (size_t pidx = 0; pidx < size_t(IW) * IH; ++pidx) {
      double rel = 0.0;
      if (adaptive) {
        const double n = double(pixel_count[pidx]);
        if (n > 0.0) {
          const double mean = pixel_sum_lum[pidx] / n;
          const double var =
              std::max(0.0, pixel_sumsq_lum[pidx] / n - mean * mean);
          if (mean > 0.0) rel = std::sqrt(var / n) / mean;
        }
      }
      aov_target->noise[pidx] =
          std::isfinite(rel) ? float(std::max(0.0, rel)) : 0.0f;
    }
  }
  if (aov_target) {
    resolve_aovs(aov_target, spp,
                 sample_counts.empty() ? nullptr : sample_counts.data());
    if (want_motion || want_position) {
      AovCamera cam;
      cam.position = d.cam_pos;
      cam.forward = fwd;
      cam.right = right;
      cam.up = up;
      cam.half_h = half_h;
      cam.film_aspect = film_aspect;
      cam.shift_x = shift_x;
      cam.shift_y = shift_y;
      cam.orthographic = d.ortho;
      cam.ortho_half_w = ortho_half_w;
      cam.ortho_half_h = ortho_half_h;
      // Average the depth plane with the actual per-pixel sample count, so
      // adaptive stops and the internal film scale both stay correct.
      std::vector<float> resolved_depth(guide_depth.size(), 0.0f);
      for (size_t i = 0; i < resolved_depth.size(); ++i) {
        const double n = double(pixel_count[i]);
        resolved_depth[i] =
            n > 0.0 ? float(double(guide_depth[i]) / n) : 0.0f;
      }
      if (want_motion) {
        const Vec3 previous =
            opt.has_previous_camera ? opt.previous_camera : d.cam_pos;
        resolve_motion_aov(IW, IH, resolved_depth, cam, previous,
                           &aov_target->motion);
      }
      if (want_position)
        resolve_position_aov(IW, IH, resolved_depth, cam,
                             &aov_target->position);
    }
    if (aov_target != aov_out) downsample_aovs(*aov_target, aov_out);
  }
  if (stats) {
    stats->width = W;
    stats->height = H;
    stats->internal_width = IW;
    stats->internal_height = IH;
    stats->film_scale = film_scale;
    stats->spp = spp;
    stats->completed_samples = actual_max;
    stats->min_samples = actual_min;
    stats->max_samples = actual_max;
    stats->aov_mask = aov_mask;
    stats->samples = total;
    stats->paths = total;
    if (film_scale == 1) {
      stats->sample_counts = std::move(sample_counts);
    } else {
      stats->sample_counts = std::move(output_counts);
    }
    stats->backend = "cpu";
    stats->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    stats->caustics =
        caustics_run ? caustic_map.state
                     : (opt.caustics != 0 ? caustic_map.state : std::string("off"));
    stats->caustic_photons = opt.caustics != 0 ? caustic_requested : 0;
    stats->caustic_environment_photons =
        caustics_run ? caustic_map.environment_photons : 0;
    stats->caustic_deposited = caustics_run ? caustic_map.deposited : 0;
    stats->caustic_build_ms = caustic_map.build_ms;
    stats->caustic_reused = false;
    stats->caustic_grid_buckets =
        caustics_run ? caustic_map.bucket_count : 0;
    stats->nrc = nrc_on ? (d.nrc_online_training ? "online" : "warmup")
                        : std::string("off");
    stats->nrc_queries = nrc_queries;
    stats->nrc_training_samples = nrc.samples_seen();
    stats->nrc_training_steps = nrc.training_steps();
    stats->light_sampling = ai_lights ? "ai" : "uniform";
    stats->light_vote_updates = light_vote_updates;
    stats->light_vote_observations = light_vote_observations;
    stats->light_vote_dropped = static_cast<long long>(light_votes.dropped);
  }
  return true;
}

void linear_to_srgb8(const float* linear, size_t count, unsigned char* out) {
  for (size_t i = 0; i < count; ++i) {
    double v = std::isfinite(linear[i]) ? double(linear[i]) : 0.0;
    v = std::max(0.0, v);
    out[i] = static_cast<unsigned char>(std::min(1.0, std::pow(v, 1.0 / 2.2)) * 255.0 + 0.5);
  }
}

bool render_cpu(const Scene& scene, const std::string& out_path, int spp,
                const std::string& resolution_over, RenderStats* stats, std::string* err) {
  PostSettings post;
  std::string post_err;
  if (!build_post_settings(scene, &post, &post_err)) {
    if (err) *err = post_err;
    return false;
  }
  RenderOptions opt;
  opt.spp = spp;
  opt.resolution_over = resolution_over;
  // PC4/PC7: the simple CPU path resolves the depth plane (and the world
  // position guide when height falloff needs it), so the layer is never a
  // silent no-op here.
  const bool fog_depth = post_requires_depth(post);
  const bool fog_position = post_requires_position(post);
  if (fog_depth) opt.aov_mask |= kAovBitDepth;
  if (fog_position) opt.aov_mask |= kAovBitPosition;
  std::vector<float> img;
  AovBuffers aovs;
  if (!render_core(scene, opt, &img, stats, err,
                   (fog_depth || fog_position) ? &aovs : nullptr))
    return false;
  AtrousGuides guides;
  const AtrousGuides* guide_view = nullptr;
  if (fog_depth && (aovs.mask & kAovBitDepth) && aovs.width == stats->width &&
      aovs.height == stats->height) {
    guides.depth = aovs.depth.data();
    guides.width = aovs.width;
    guides.height = aovs.height;
    if (fog_position && (aovs.mask & kAovBitPosition))
      guides.position = aovs.position.data();
    guide_view = &guides;
  }
  std::vector<unsigned char> bytes(size_t(stats->width) * stats->height * 3);
  apply_post(img.data(), stats->width, stats->height, post, guide_view,
             bytes.data());
  return write_tga(out_path, stats->width, stats->height, bytes.data(), err);
}

bool write_tga_from_linear(const std::string& path, int w, int h,
                           const std::vector<float>& linear_rgb, std::string* err) {
  if (linear_rgb.size() < size_t(w) * size_t(h) * 3) {
    if (err) *err = "linear image is smaller than w*h*3";
    return false;
  }
  std::vector<unsigned char> rgb(size_t(w) * h * 3);
  linear_to_srgb8(linear_rgb.data(), rgb.size(), rgb.data());
  return write_tga(path, w, h, rgb.data(), err);
}

bool write_tga(const std::string& path, int w, int h, const unsigned char* rgb, std::string* err) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    if (err) *err = "cannot open out file " + path;
    return false;
  }
  unsigned char hdr[18] = {0};
  hdr[2] = 2;  // uncompressed RGB
  hdr[12] = w & 0xFF;
  hdr[13] = (w >> 8) & 0xFF;
  hdr[14] = h & 0xFF;
  hdr[15] = (h >> 8) & 0xFF;
  hdr[16] = 24;
  hdr[17] = 0x20;  // top-left origin: rows are written top-down
  std::fwrite(hdr, 1, 18, f);
  std::vector<unsigned char> bgr(size_t(w) * h * 3);
  for (long long i = 0; i < (long long)w * h; ++i) {
    bgr[i * 3 + 0] = rgb[i * 3 + 2];
    bgr[i * 3 + 1] = rgb[i * 3 + 1];
    bgr[i * 3 + 2] = rgb[i * 3 + 0];
  }
  std::fwrite(bgr.data(), 1, bgr.size(), f);
  std::fclose(f);
  return true;
}

}  // namespace tetopath
