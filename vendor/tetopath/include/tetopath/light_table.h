// tetopath — host-built light sampling table (OV3).
//
// The CPU reference and the Metal host both consume this table. One entry is
// either an analytic light from EnginePlan::lights or one emissive triangle.
// The table is ordered exactly like the GPU geometry stream: analytic lights
// first, then meshes in plan order and triangles in BVH leaf order. `cdf` is a
// normalized cumulative selection probability (float, so both backends make
// the same selection at a boundary).
//
// Power policy: analytic point/spot/directional use luminance(color*intensity);
// analytic area and emissive triangles multiply that by the emitter area. This
// is a sampling weight, not a physical-watt claim. Equal-power fixtures make
// every selection probability 1/N.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "tetopath/plan.h"

namespace tetopath {

struct LightTableEntry {
  int kind = 0;       // 0 = analytic PlanLight, 1 = emissive triangle
  int type = 0;       // PlanLightType for kind 0
  int mesh_index = -1;
  int tri_local = -1;
  int tri_global = -1;
  Vec3 position{0, 0, 0};
  Vec3 direction{0, -1, 0};
  Vec3 right{1, 0, 0};
  Vec3 up{0, 0, 1};
  Vec3 color{1, 1, 1};
  double intensity = 1.0;
  double range = 0.0;
  double size_x = 0.5;
  double size_y = 0.5;
  double cone_angle = 45.0;
  double penumbra = 0.2;
  double diffuse_weight = 1.0;
  double specular_weight = 1.0;
  double shadow_bias = 0.0;
  bool shadows = true;
  bool two_sided = false;
  bool bounce_card = false;
  int shadow_samples = 1;
  double shadow_softness = 0.0;
  // Emissive triangle payload.
  Vec3 v0{0, 0, 0}, v1{0, 0, 0}, v2{0, 0, 0};
  Vec3 normal{0, 1, 0};
  Vec3 emission{0, 0, 0};
  double area = 0.0;
  float cdf = 0.0f;
};

inline double light_luminance(const Vec3& c) {
  return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
}

inline double light_table_weight(const LightTableEntry& e) {
  const double lum = light_luminance(e.color * e.intensity);
  if (!(lum > 0.0) || !std::isfinite(lum)) return 0.0;
  if (e.kind == 1) return lum * e.area;
  if (e.type == kPlanLightArea) return lum * e.area;
  return lum;
}

// Build the table and its normalized CDF. Entries with zero power are kept
// (they can still be selected when every entry is dark) but receive no CDF
// mass; the all-dark case falls back to equal probability.
inline std::vector<LightTableEntry> build_light_table(const EnginePlan& plan) {
  std::vector<LightTableEntry> table;
  table.reserve(plan.lights.size());

  for (const PlanLight& l : plan.lights) {
    LightTableEntry e;
    e.kind = 0;
    e.type = l.type;
    e.position = l.position;
    e.direction = l.direction;
    e.right = l.right;
    e.up = l.up;
    e.color = l.color;
    e.intensity = l.intensity;
    e.range = l.range;
    e.size_x = l.size_x;
    e.size_y = l.size_y;
    e.cone_angle = l.cone_angle;
    e.penumbra = l.penumbra;
    e.diffuse_weight = l.diffuse_weight;
    e.specular_weight = l.specular_weight;
    e.shadow_bias = l.shadow_bias;
    e.shadows = l.shadows;
    e.two_sided = l.two_sided;
    e.bounce_card = l.bounce_card;
    e.shadow_samples = l.shadow_samples;
    e.shadow_softness = l.shadow_softness;
    if (l.type == kPlanLightArea)
      e.area = 4.0 * l.size_x * l.size_y;
    table.push_back(e);
  }

  int tri_global = 0;
  for (size_t mesh_index = 0; mesh_index < plan.meshes.size(); ++mesh_index) {
    const PlanMesh& pm = plan.meshes[mesh_index];
    if (!pm.mesh || pm.mesh->tris.empty() || pm.mesh->nodes.empty()) continue;
    const PlanMaterial* mat =
        (pm.material >= 0 && pm.material < int(plan.materials.size()))
            ? &plan.materials[size_t(pm.material)]
            : nullptr;
    const Vec3 emission =
        mat ? mat->emission_color * mat->emission_weight : Vec3{0, 0, 0};
    const bool emissive = light_luminance(emission) > 0.0;
    for (int idx : pm.mesh->tri_order) {
      if (idx < 0 || idx >= int(pm.mesh->tris.size())) continue;
      if (emissive) {
        const Tri& t = pm.mesh->tris[size_t(idx)];
        const Vec3 e1 = t.v1 - t.v0;
        const Vec3 e2 = t.v2 - t.v0;
        const Vec3 n = cross(e1, e2);
        const double len = n.len();
        LightTableEntry e;
        e.kind = 1;
        e.mesh_index = int(mesh_index);
        e.tri_local = idx;
        e.tri_global = tri_global;
        e.v0 = t.v0;
        e.v1 = t.v1;
        e.v2 = t.v2;
        e.normal = len > 1e-12 ? n * (1.0 / len) : Vec3{0, 1, 0};
        e.emission = emission;
        e.color = mat->emission_color;
        e.intensity = mat->emission_weight;
        e.area = 0.5 * len;
        e.two_sided = mat->emission_two_sided;
        table.push_back(e);
      }
      ++tri_global;
    }
  }

  double total = 0.0;
  for (const LightTableEntry& e : table) total += light_table_weight(e);
  if (!(total > 0.0) || !std::isfinite(total)) {
    for (size_t i = 0; i < table.size(); ++i)
      table[i].cdf = float(double(i + 1) / double(table.size()));
  } else {
    double acc = 0.0;
    for (LightTableEntry& e : table) {
      acc += light_table_weight(e);
      e.cdf = float(acc / total);
    }
    if (!table.empty()) table.back().cdf = 1.0f;
  }
  return table;
}

// True when one resolved environment record can emit radiance. An advanced
// record (HDRI/procedural/horizon) can emit even with black basic colors; a
// basic record emits only when its sky or ground luminance is non-zero. This
// is the per-layer form used by the stack flattener (design/62 §4).
inline bool plan_environment_has_radiance(const PlanEnvironment& env) {
  if (env.present && env.advanced) return true;
  const double sky = light_luminance(env.sky) * env.intensity;
  const double ground = light_luminance(env.ground) * env.intensity;
  return sky > 0.0 || ground > 0.0;
}

// Compatibility predicate for the legacy single-environment mirror. The
// transport uses the per-aspect emit flags instead (design/62 §5.3), but host
// stats and existing callers still read this.
inline bool environment_has_radiance(const EnginePlan& plan) {
  return plan_environment_has_radiance(plan.environment);
}

// `tri_global` -> light-table index for emissive triangles, -1 otherwise. The
// GPU geometry stream numbers triangles exactly like `build_light_table`
// (meshes in plan order, triangles in BVH leaf order), so one array serves the
// kernel; the CPU needs the per-mesh form below because its hit record keeps
// the local triangle index.
inline std::vector<int> build_tri_light(const std::vector<LightTableEntry>& table,
                                        int tri_count) {
  std::vector<int> map(size_t(tri_count < 0 ? 0 : tri_count), -1);
  for (size_t i = 0; i < table.size(); ++i) {
    const LightTableEntry& e = table[i];
    if (e.kind != 1 || e.tri_global < 0) continue;
    if (e.tri_global < int(map.size())) map[size_t(e.tri_global)] = int(i);
  }
  return map;
}

// Per-mesh local-triangle -> light-table index. Sized like `plan.meshes`; a
// mesh with no emissive triangles gets an empty vector.
inline std::vector<std::vector<int>> build_tri_light_local(
    const EnginePlan& plan, const std::vector<LightTableEntry>& table) {
  std::vector<std::vector<int>> map(plan.meshes.size());
  for (size_t i = 0; i < table.size(); ++i) {
    const LightTableEntry& e = table[i];
    if (e.kind != 1 || e.mesh_index < 0) continue;
    if (size_t(e.mesh_index) >= map.size()) continue;
    const PlanMesh& pm = plan.meshes[size_t(e.mesh_index)];
    if (!pm.mesh || e.tri_local < 0 ||
        e.tri_local >= int(pm.mesh->tris.size()))
      continue;
    std::vector<int>& row = map[size_t(e.mesh_index)];
    if (row.empty()) row.assign(pm.mesh->tris.size(), -1);
    row[size_t(e.tri_local)] = int(i);
  }
  return map;
}

// Index of the entry selected by `u` in [0,1). Binary search over the float32
// CDF so the CPU and MSL make the same decision at a bin boundary.
inline int light_table_select(const std::vector<LightTableEntry>& table, float u) {
  int lo = 0;
  int hi = int(table.size()) - 1;
  while (lo < hi) {
    const int mid = (lo + hi) >> 1;
    if (u < table[size_t(mid)].cdf)
      hi = mid;
    else
      lo = mid + 1;
  }
  return lo;
}

inline float light_table_select_pdf(const std::vector<LightTableEntry>& table,
                                    int i) {
  const float prev = i > 0 ? table[size_t(i - 1)].cdf : 0.0f;
  return std::max(1e-8f, table[size_t(i)].cdf - prev);
}

// True when at least one entry can contribute radiance. The all-dark fallback
// still gives every entry a selection probability, so callers use this to skip
// the work entirely (volume scattering NEE, for example).
inline bool light_table_has_power(const std::vector<LightTableEntry>& table) {
  for (const LightTableEntry& e : table)
    if (light_table_weight(e) > 0.0) return true;
  return false;
}

}  // namespace tetopath
