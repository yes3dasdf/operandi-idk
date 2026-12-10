// tetopath — public engine plan: the single scene-walk shared by the CPU path
// and the Metal device (Phase 2 contract-first policy, doc 05 §2).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "tetopath/camera_override.h"
#include "tetopath/material.h"
#include "tetopath/mesh.h"
#include "tetopath/post.h"
#include "tetopath/scene.h"
#include "tetopath/volume.h"

namespace tetopath {

struct PlanSphere {
  Vec3 c{0, 0, 0};
  double r = 1;
  int material = -1;
  uint64_t item_id = 0;  // authoring document item (viewport selection)
  std::string name;
  std::string collection;
};

struct PlanPlane {
  double y = 0;
  int material = -1;
  uint64_t item_id = 0;
  std::string name;
  std::string collection;
};

// Procedural signed-distance shape (docs/design/29 §6.4, M0). `program` is the
// built-in distance estimator (0–10; see tetopath/osl_sdf.h), and the
// parameter block below is its uniform layout.
// The same record is flattened for the Metal transport; see `OslSdf` in
// src/gpu/kernels.metal.
// The fixed warp stack (Phase G / S1). A warp deforms the query point once
// before the base program, in list order; the DE is then multiplied by the
// accumulated distance scale (see osl_sdf.h). The GPU record carries each
// warp as one float4: kind, axis code, amount, amount2.
inline constexpr int kSdfMaxWarps = 16;
inline constexpr int kWarpMirror = 0;
inline constexpr int kWarpRotate = 1;
inline constexpr int kWarpScale = 2;
inline constexpr int kWarpBoxFold = 3;
inline constexpr int kWarpSphereFold = 4;
inline constexpr int kWarpTwist = 5;
inline constexpr int kWarpBend = 6;
inline constexpr int kWarpRepeat = 7;
inline constexpr int kWarpAxisX = 0;
inline constexpr int kWarpAxisY = 1;
inline constexpr int kWarpAxisZ = 2;
inline constexpr int kWarpAxisXY = 3;
inline constexpr int kWarpAxisXZ = 4;
inline constexpr int kWarpAxisYZ = 5;
inline constexpr int kWarpAxisXYZ = 6;

struct PlanWarp {
  int kind = kWarpMirror;
  int axis = kWarpAxisXYZ;
  double amount = 0.0;
  double amount2 = 0.0;
};

struct PlanSdf {
  Vec3 bounds_min{-1.5, -1.5, -1.5};
  Vec3 bounds_max{1.5, 1.5, 1.5};
  int program = 0;  // 0 = Mandelbulb .. 18 = planar escape-time relief (osl_sdf.h)
  double epsilon = 1e-3;
  int max_steps = 128;
  double max_distance = 100.0;
  int material = -1;
  // Built-in program uniforms (animated without a recompile). Program 17
  // (periodic surface) reads `power` as its frequency.
  double power = 8.0;
  int iterations = 10;
  Vec3 center{0, 0, 0};
  double scale = 1.0;
  double bailout = 2.0;
  // Program 2 (quaternion Julia): the constant c = (x, y, z, w). Program 3
  // (Mandelbox): the box fold scale and the sphere fold radii. Program 6
  // (Mandelbulb Julia) reads c.xyz; programs 4 and 10 read w as the slice.
  // Program 1 (Menger sponge) keeps its fold period in c[0].
  // Program 13 (Koch prism) keeps its slab half-thickness in c[0]; program 15
  // (Koch surface) uses the same slot for the shell's half-thickness.
  // Program 14 (polyhedral KIFS) keeps its scale-and-translate offset in
  // c.xyz and reads the scale step from `fold_scale`.
  // Program 16 (bicomplex Julia) reads all four as its fixed constant c; its
  // slice value rides `fixed_radius`, which program 16 does not otherwise use.
  // Program 17 (periodic surface) keeps its shell half-thickness in c[0].
  // Program 18 (planar relief) keeps its slab half-thickness in c[0].
  double julia_c[4] = {-0.2, 0.6, 0.2, 0.2};
  // Program 3 (Mandelbox): the box scale, negative for the classic -1.5.
  // Program 14 (polyhedral KIFS): the scale step S, 1 < S <= 4.
  double fold_scale = -1.5;
  double min_radius = 0.5;
  // Program 3 (Mandelbox): the sphere-fold outer radius, greater than
  // min_radius. Program 16 (bicomplex Julia): the fixed fourth coordinate of
  // the starting point, so a 3D slice of the 4D Julia set.
  double fixed_radius = 1.0;
  // Programs 11 (Kleinian) and 12 (Apollonian): the sphere-inversion radius
  // R (the DE uses R*R), the similarity scale S, and the translation offset
  // in julia_c.xyz. `min_radius` clamps the inversion so the derivative stays
  // finite. Kleinian folds with abs(p); Apollonian folds with the tetrahedral
  // mirror planes (the catalogue's conventions).
  double inversion_radius = 1.0;
  double similarity_scale = 2.0;
  // Program 3 (Mandelbox): the box-fold limit L. 1 is the classic box; a
  // smaller L folds tighter and looks more crystalline.
  double box_limit = 1.0;
  // Programs 2 and 4 (quaternion): the step variant before the power.
  // 0 standard, 1 conjugate (Tricorn/Mandelbar), 2 component-wise abs
  // (Burning Ship flavour), 3 Celtic (abs on the product's real part).
  // Program 17 (periodic surface): the surface kind, 0 gyroid, 1 Schwarz P,
  // 2 Schwarz D. (Same `meta2.x` lane; the frequency is `power`.)
  // Program 18 (planar relief): the set, 0 Mandelbrot, 1 Burning Ship,
  // 2 Tricorn, 3 Celtic, 4 Buffalo.
  int variant = 0;
  // Program 14 (polyhedral KIFS): the fold mode, carried in `meta2.w`.
  // 0 tetrahedron, 1 octahedron, 2 dodecahedron, 3 icosahedron.
  int polyhedron = 0;
  // Program 3 (Mandelbox): rotate z once per iteration, about
  // julia_c.xyz (the axis) by julia_c.w radians. `rotate` keeps an unset
  // julia_c inert, so old scenes render exactly as before.
  bool rotate = false;
  // March step as a fraction of the distance estimate. Estimated DEs that
  // are not exact bounds (the anti-holomorphic and bicomplex families) need
  // a lower value; 0.9 is the historical step for every program.
  double step_scale = 0.9;
  // Phase G / S1: domain warps applied once to the local query point before
  // the base program, in order. Empty keeps every earlier scene's shape.
  std::vector<PlanWarp> warps;
  uint64_t item_id = 0;
  std::string name;
  std::string collection;
};

struct PlanMesh {
  std::shared_ptr<Mesh> mesh;   // baked into world space
  int material = -1;
  uint64_t item_id = 0;         // authoring MeshRef item
  Mat3x4 world_to_object;       // inverse placement, for Object projections
  std::string name;
  std::string collection;
  // Phase B2a (docs/architecture/10 §2): use interpolated smooth shading
  // normals for BRDF evaluation. Ray construction stays geometric.
  bool smooth_shading = false;
  // Phase 4.4 per-face material subsets. When true, `Tri::mat` is a resolved
  // plan material slot per triangle (from the mesh's `usemtl`/MATR names), and
  // shading uses the hit triangle's slot instead of the shape-level `material`.
  // False leaves every mesh exactly on the single-material path.
  bool per_triangle_materials = false;
  // Phase H adaptive displacement (docs/architecture/12 §1). `before` is the
  // baked Catmull-Clark triangle count; `after` includes adaptive edge splits.
  // Keeping the counters on the plan lets tests and diagnostics see whether
  // the tolerance, the depth ceiling, or the triangle budget stopped the pass.
  // All five stay zero when the mesh has no displacement bake.
  size_t displacement_triangles_before = 0;
  size_t displacement_triangles_after = 0;
  int displacement_levels = 0;
  bool displacement_budget_limited = false;
  bool displacement_depth_limited = false;
  // Resolved sampling fields (docs/design/38 §D2–D3, §D8). These record what
  // the bake actually used rather than what the source authored: `lod` 0 means
  // direct procedural sampling, and `filter_radius` is in pixels at `lod`.
  int displacement_uv_set = 1;
  int displacement_lod = 0;
  int displacement_filter = 0;
  double displacement_filter_radius = 0.0;
  int displacement_system = 0;
  bool displacement_clamp = false;
};

// Heterogeneous volume (TV0, docs/design/69 §6). One render item, one loaded
// payload, all roles resolved at plan time so neither transport walks items.
// `frame` is the resolved frame index after the CLI override; `payload_source`
// is the resolved path for reporting. No transport/binding fields land in TV0.
struct PlanVolume {
  int payload = -1;  // index into EnginePlan::volume_payloads
  int density_field = -1;
  int temperature_field = -1;
  int flame_field = -1;
  double extinction = 1.0;
  double scattering_albedo = 0.0;
  double anisotropy = 0.0;
  // TV3: fraction of the single-scatter estimate kept in the image. 1 keeps
  // the full contribution; 0 is the TV1/TV2 emission/absorption look.
  double single_scatter_factor = 1.0;
  int emission_mode = 0;  // 0 blackbody; ramp is reserved and refused
  double temperature_t0 = 300.0;
  double temperature_t1 = 3000.0;
  double emission_scale = 1.0;
  bool flame_gate = true;
  double step_size_voxels = 0.5;
  int max_steps = 1024;
  int shadow_steps = 64;
  unsigned long long seed = 0;
  int frame = 1;
  uint64_t item_id = 0;
  std::string name;
  std::string collection;
  std::string payload_source;
};

// ── Lighting lab plan (docs/design/27-lighting-lab.md) ─────────────────────
//
// One backend-neutral analytic light. `direction` is the direction the light
// travels (scene convention, matching SunLight); both backends convert to the
// vector toward the light at the shading point. Area lights are rectangular
// emitters in the plane spanned by `right`/`up`; emission travels along
// `direction`. The legacy SunLight stays on its own exact path so every
// pre-lighting-lab scene is bit-identical.
enum PlanLightType {
  kPlanLightDirectional = 0,
  kPlanLightPoint = 1,
  kPlanLightSpot = 2,
  kPlanLightArea = 3,
};

struct PlanLight {
  int type = kPlanLightPoint;
  std::string name;
  Vec3 position{0, 2, 0};
  Vec3 direction{0, -1, 0};  // travel direction (normalized at plan time)
  Vec3 right{1, 0, 0};
  Vec3 up{0, 0, 1};
  Vec3 color{1, 1, 1};
  double intensity = 1.0;
  double exposure = 0.0;          // EV; final scale 2^exposure
  double range = 0.0;             // 0 = unbounded (inverse-square only)
  double size_x = 0.5;            // area half-width; point/spot radius proxy
  double size_y = 0.5;            // area half-height
  double radius = 0.05;           // point/spot visible-source radius
  double cone_angle = 45.0;       // outer half-angle, degrees
  double penumbra = 0.2;          // 0 hard edge .. 1 fully soft
  bool shadows = true;
  int shadow_samples = 1;         // 1..16 (area light quality)
  double shadow_softness = 0.0;   // 0..1 angular/position jitter
  double shadow_bias = 0.0;       // metres added to the normal offset
  double diffuse_weight = 1.0;    // 0..1
  double specular_weight = 1.0;   // 0..1
  bool visible = true;            // source visible on primary rays
  bool two_sided = false;         // area light emits from both faces
  bool bounce_card = false;       // helper card, not a primary light
  std::string include;            // comma list of object/collection names
  std::string exclude;            // comma list of object/collection names
  std::string collection;         // light group name
  std::string role;               // Key / Fill / Rim / Practical / Other
};

// A shadow-only occluder (flag / negative fill). It is invisible to camera
// rays but attenuates light visibility by `opacity`.
struct PlanBlocker {
  std::string name;
  Vec3 center{0, 1, 0};
  Vec3 normal{0, 0, 1};
  Vec3 right{1, 0, 0};
  Vec3 up{0, 1, 0};
  double half_x = 1.0;
  double half_y = 1.0;
  double opacity = 1.0;  // 0 = clear, 1 = fully blocks
};

// Resolved environment for one ray class (docs/design/62 §4). `selected` and
// `emits` are separate: a black layer that claims an aspect still masks the
// layers below, but contributes no NEE and no photons. Legacy SkyLight
// behavior is reproduced exactly when `advanced` is false: sky/ground keep
// their historical meaning and `intensity` is the scene-unit multiplier.
struct PlanEnvironment {
  bool present = false;      // legacy mirror: an environment item exists
  bool selected = false;     // a layer claimed this aspect
  bool emits = false;        // the selected layer can contribute radiance
  bool advanced = false;
  bool hdri = false;
  std::string hdri_path;
  int image = -1;              // index into EnginePlan::images
  double rotation_deg = 0.0;
  Vec3 tint{1, 1, 1};
  bool background_visible = true;
  double background_intensity = 1.0;
  Vec3 background_color{0, 0, 0};
  bool procedural = false;
  bool has_horizon = false;
  Vec3 horizon{0, 0, 0};
  Vec3 sky{0, 0, 0};
  Vec3 ground{0, 0, 0};
  double intensity = 1.0;
  double sun_size_deg = 0.5;   // reserved display metadata (sun is a light)
};

// Flattened environment stack: one record per ray class, resolved top-to-bottom
// at plan-build time. The sample path never walks an ordered host list.
struct PlanEnvironmentSet {
  PlanEnvironment aspect[4];   // indexed by EnvironmentAspect bit position
  unsigned selected_mask = 0;
  unsigned emit_mask = 0;
};

// Shadow-ray material gate shared by the CPU oracle and the Metal host. Only a
// transmissive Specular with fakeShadows lets a shadow ray pass; every other
// material blocks, including an invalid slot. The MSL mirror is
// `material_blocks_shadow` in src/gpu/kernels.metal.
inline bool plan_material_blocks_shadow(const PlanMaterial& m) {
  // B2b16: a statically thin-wall-only OSL closure is fully transparent and
  // passes shadow rays, matching the fixed path's binary fake-shadow rule.
  if (m.osl_shadow_transparent) return false;
  return !(m.model == kMaterialSpecular && m.transmission > 0.0 &&
           m.fake_shadows);
}

// N3 opacity v1 alpha test shared by the CPU plan and the Metal host. A
// material whose constant opacity is below its cutoff removes its geometry
// during plan construction; neither backend evaluates coverage per hit. The
// comparison is `>=` so the inert defaults (1.0 vs 0.5) always pass.
inline bool plan_material_visible(const PlanMaterial& m) {
  return m.opacity >= m.opacity_threshold;
}

struct EnginePlan {
  std::string error;
  PlanSphere sphere;
  bool has_sphere = false;
  std::vector<PlanPlane> planes;
  std::vector<PlanSdf> sdfs;
  std::vector<PlanMesh> meshes;
  // Resolved material slots, deduplicated by value. Every shape carries an
  // index into this table (linked-wins resolution in material.cpp).
  std::vector<PlanMaterial> materials;
  // Compiled OSL surface programs (docs/design/29 §8.3). Deduped by content
  // hash and packed parameter block; `PlanMaterial::osl_program` indexes this
  // table and stays -1 on the fixed path.
  std::vector<std::shared_ptr<const PlanOslProgram>> osl_programs;
  // Loaded image payloads referenced by TexImage slots. PlanTexture::image is
  // an index into this table; the table is deduped by authored path.
  std::vector<PlanImage> images;
  // Resolved volume items and their loaded `.tpvol` payloads (TV0, doc 69 §6).
  // Empty for every surface-only scene; `PlanVolume::payload` indexes the
  // payload table. TV0 builds these records but has no transport yet.
  std::vector<PlanVolume> volumes;
  std::vector<PlanVolumePayload> volume_payloads;
  // Kernel-settings block (Phase 4). The transport is still HDR linear; the
  // post stack consumes these values on the host.
  std::string mode = "PathTracing";  // transport program; reserved modes fail
  int bounces = 2;       // maxDepth, 1..8
  // Per-bounce-class budgets (docs/design/58 §1). `-1` inherits `bounces`
  // unchanged; a non-negative value counts events of that class. Defaults off
  // keep the historical image and RNG stream bit-identical.
  int bounce_diffuse = -1;
  int bounce_glossy = -1;
  int bounce_specular = -1;
  // Shaped Russian roulette (docs/design/58 §1). 0 = off and consumes no RNG
  // draw; > 0 replaces the implicit kill with p = clamp(luminance^power, .05, 1).
  double path_termination_power = 0.0;
  int spp = 0;           // 0 = use the CLI/default budget
  bool adaptive = false; // per-pixel variance gate (docs/design/08)
  double adaptive_strength = 0.33;  // target relative standard error
  int adaptive_min_samples = 16;    // floor before the gate may stop a pixel
  bool gi_clamp = false; // clamp indirect radiance per sample
  double gi_clamp_value = 1.0;
  // Ray-cone mip filtering for image textures (apple-silicon CSV item 8,
  // docs/design/13 §2). Opt-in: the CPU oracle samples level 0 only, so this
  // is a bounded GPU filtering delta, not a per-pixel parity claim.
  bool ray_cone = false;
  // Neural radiance cache (docs/design/43 §5). The three public knobs mirror
  // the reference's neuralRadianceCache / *Spp / *OnlineTraining settings.
  // Off by default; the CPU oracle implements the cache and the Metal backend
  // rejects it loudly rather than ignoring it.
  bool nrc_enabled = false;
  int nrc_warmup_spp = 64;
  bool nrc_online_training = false;
  // Render-time subdivision ceiling (Spectral `P_MAX_SUBD_LEVEL`, mapped from
  // the LXOB render item's `oc_MaxsubdLevel`). Meshes whose source asks for
  // render-time refinement (`MeshRef.renderSubdivision`) consume it: an
  // undisplaced mesh bakes Catmull-Clark up to this level (native limit 8),
  // while a displaced mesh keeps the authored level and spends the remaining
  // ceiling on adaptive edge splits. 0 means "not authored", and a mesh that
  // asks for render-time refinement then fails.
  int max_subdivision_level = 0;
  PostSettings post;

  // Unit vector toward the light (`SunLight.direction` is converted from the
  // scene's light-travel convention in build_engine_plan).
  Vec3 sun_dir{0, 1, 0}, sun_color{1, 1, 1};
  double sun_intensity = 1;
  bool sun_present = false;
  bool sun_active = true;      // enabled && (!solo elsewhere)
  bool sun_shadows = true;
  bool sun_visible = true;
  double sun_shadow_softness = 0.0;
  double sun_shadow_bias = 0.0;
  std::string sun_include, sun_exclude, sun_role, sun_group;
  Vec3 sky{0.2, 0.3, 0.5}, ground{0.02, 0.02, 0.02};
  double sky_intensity = 1;
  PlanEnvironment environment;
  // Flattened per-aspect stack (docs/design/62 §4). The transport reads this;
  // `environment` above remains a compatibility mirror for host stats and
  // existing callers.
  PlanEnvironmentSet environments;
  std::vector<PlanLight> lights;
  std::vector<PlanBlocker> blockers;
  int light_count_total = 0;   // every scene light item, including disabled
  // Render camera (docs/design/25-render-camera.md). The camera item is
  // resolved once in build_engine_plan; both transports flatten these fields.
  std::string cam_name;              // selected Camera item name (for status)
  Vec3 cam_pos{0, 1.2, 4.5}, cam_target{0, 0.5, 0}, cam_up{0, 1, 0};
  double fov = 39;                   // legacy fallback when no lens channel
  double focal_len_mm = 35, film_w_mm = 36, fstop = 0, focus_dist = 4.5;
  // Focal length is canonical when the camera carries a positive
  // `focalLength`; otherwise the legacy vertical `fov` channel is used.
  bool focal_canonical = false;
  bool ortho = false;
  double ortho_width = 5.0;          // world units across the image width
  double lens_shift_x = 0, lens_shift_y = 0;  // fractions of width/height
  // Anamorphic pixel shape (design 25 §3.4). `film_aspect = image_aspect *
  // pixel_aspect` widens the horizontal film coverage while the vertical FOV
  // stays fixed. 1 is the historical square pixel.
  double pixel_aspect = 1.0;
  // Architectural keep-verticals correction (design 25 §3.4). Levels the
  // projection axis against the up hint and auto-shifts vertically so the
  // target stays centered. `perspective_shift_y` is the derived offset in
  // normalized half-height film units; both are no-ops in orthographic mode.
  bool perspective_correction = false;
  double perspective_shift_y = 0.0;
  // First-order radial film-plane warp (R6 / design 25 §6b). Positive is
  // barrel, negative pincushion; 0 is the historical rectilinear camera.
  double lens_distortion = 0.0;
  // Near/far clipping planes measured along the camera's forward axis
  // (design 25 §6c). 0 = disabled; both default to 0 so existing scenes keep
  // the historical unbounded camera ray.
  double near_clip = 0.0;
  double far_clip = 0.0;
  // Optical vignette (design 25 §6d). The lens barrel opening is a disc of
  // radius `scale` * aperture radius, `distance` metres in front of the lens
  // plane along the view axis. A primary ray that misses it is clipped to
  // black (not environment). `distance = 0`, `scale = 1` is the historical
  // unbounded lens and an exact no-op.
  double optical_vignette_distance = 0.0;
  double optical_vignette_scale = 1.0;
  // Seidel aberration set (design 25 §6e). One flag gates the four third-order
  // terms; all coefficients default to 0, and the flag defaults to false, so
  // existing scenes keep the historical thin lens bit-for-bit. The terms are
  // transverse offsets applied to the aperture-side convergence point:
  // spherical (on-axis, rho^2), coma (field * rho^2, comet), astigmatism
  // (field^2, elliptical aperture), and field curvature (field^2 focus shift).
  // They are only meaningful with depth of field (fStop > 0).
  bool seidel_aberrations = false;
  double spherical_aberration = 0.0;  // -1..1
  double coma = 0.0;                  // -1..1
  double astigmatism = 0.0;           // -1..1
  double field_curvature = 0.0;       // -1..1
  double aperture_aspect = 1.0;      // X:Y lens disc ratio
  int aperture_blades = 0;           // 0 = circle, >= 3 polygon
  double aperture_rotation_deg = 0;
  double aperture_roundedness = 0;   // 0 = polygon, 1 = circle
  // C3f bokeh shaping (design 25 §6). `aperture_edge` softens the rim
  // (0 = hard, 1 = fully soft); `central_obstruction` blocks a centered disc
  // of this radius fraction (catadioptric donut bokeh). Both default to 0,
  // which keeps the historical aperture bit-identical. The obstruction is
  // only valid on a circular aperture (`aperture_blades == 0`).
  double aperture_edge = 0.0;
  double central_obstruction = 0.0;
  int res_w = 640, res_h = 480;
};

// Stable camera basis shared by the CPU reference and the Metal host.
// `up` is a hint (need not be unit or perpendicular). A degenerate aim or a
// hint parallel to the view is a plan error, not a silent fallback.
inline bool camera_basis(const EnginePlan& p, Vec3* fwd, Vec3* right, Vec3* up,
                         std::string* err) {
  const Vec3 aim = p.cam_target - p.cam_pos;
  if (aim.len() < 1e-9) {
    if (err) *err = "Camera: target coincides with position";
    return false;
  }
  const Vec3 f = aim.normalize();
  // Perspective correction levels the projection axis against the up hint so
  // vertical lines stay parallel. The original aim is preserved only in the
  // auto-shift helper, which keeps the target centered after leveling.
  Vec3 fl = f;
  if (p.perspective_correction && !p.ortho) {
    const Vec3 up_hint = p.cam_up.normalize();
    const Vec3 level = f - up_hint * f.dot(up_hint);
    if (level.len() < 1e-9) {
      if (err) *err = "Camera: up hint is parallel to the view direction";
      return false;
    }
    fl = level.normalize();
  }
  const Vec3 r = cross(fl, p.cam_up);
  if (r.len() < 1e-6) {
    if (err) *err = "Camera: up hint is parallel to the view direction";
    return false;
  }
  const Vec3 rr = r.normalize();
  if (fwd) *fwd = fl;
  if (right) *right = rr;
  if (up) *up = cross(rr, fl);
  return true;
}

// Auto vertical shift for perspective correction, in normalized half-height
// film units. With a leveled forward axis, the document target sits at
// `tan(theta)` above the projection axis; adding that tangent to the film's
// vertical coordinate makes the center pixel look at it again. The caller
// passes the leveled basis from `camera_basis` and the vertical half-tangent it
// will render with. Orthographic projection and the disabled flag return 0
// without touching v.
inline double camera_perspective_shift_y(const EnginePlan& p, const Vec3& fwd,
                                         const Vec3& up, double half_h) {
  if (!p.perspective_correction || p.ortho || !(half_h > 1e-12)) return 0.0;
  const Vec3 aim = p.cam_target - p.cam_pos;
  const double depth = aim.dot(fwd);
  if (!(std::fabs(depth) > 1e-9)) return 0.0;
  return (aim.dot(up) / depth) / half_h;
}

// Vertical half-FOV tangent. Focal length + film width are authoritative for
// scenes that declare a lens; otherwise the legacy vertical `fov` is used.
inline double camera_half_height_tangent(const EnginePlan& p, double aspect) {
  if (p.focal_canonical && p.focal_len_mm > 0 && p.film_w_mm > 0 && aspect > 0)
    return (p.film_w_mm / (2.0 * p.focal_len_mm)) / aspect;
  return std::tan(p.fov * 3.14159265358979323846 / 360.0);
}

// Radial lens warp on the normalized film plane (`u,v` in -1..1, `u` already
// carries the aspect). `k = 0` returns the input unchanged, so every existing
// scene stays bit-identical. Radius is normalized to the image corner, which
// makes `k = 1` double the corner radius and `k = -1` collapse it to zero.
// Positive `k` compresses the edges (barrel); negative `k` stretches them
// (pincushion). CPU render.cpp consumes this; kernels.metal mirrors it.
inline void camera_lens_warp(double u, double v, double aspect,
                             double distortion, double* out_u,
                             double* out_v) {
  if (distortion == 0.0 || !(aspect > 0.0)) {
    *out_u = u;
    *out_v = v;
    return;
  }
  const double x = u * aspect;
  const double r2 = (x * x + v * v) / (aspect * aspect + 1.0);
  const double s = 1.0 + distortion * r2;
  *out_u = x * s / aspect;
  *out_v = v * s;
}

// Near/far clip interval for one normalized camera ray (design 25 §6c).
// `dir_dot_fwd` is the cosine between the ray and the camera's forward axis;
// `near_clip` / `far_clip` are distances along that axis (0 = disabled). The
// returned `near_t` is the ray parameter where the near plane is crossed and
// `far_t` is the remaining upper bound after that offset. The CPU ray loop
// consumes this; kernels.metal mirrors it.
inline void camera_clip_interval(double dir_dot_fwd, double near_clip,
                                 double far_clip, double* near_t,
                                 double* far_t) {
  *near_t = 0.0;
  *far_t = 1e30;
  if (!(dir_dot_fwd > 1e-9)) return;
  if (near_clip > 0.0) *near_t = near_clip / dir_dot_fwd;
  if (far_clip > 0.0) *far_t = far_clip / dir_dot_fwd - *near_t;
}

// Optical-vignette test for one camera ray (design 25 §6d). The aperture
// sample is normalized to the aperture radius (`ap_x`, `ap_y` on the unit
// disc), while `dir_right` / `dir_up` / `dir_fwd` are the ray direction in the
// camera basis. The barrel opening sits `distance` metres along the view axis
// with radius `scale` * `aperture_radius`; a ray that crosses that plane
// outside the opening is clipped. `distance = 0`, `scale = 1` returns false
// before any division, so the historical lens is unaffected. The CPU ray loop
// consumes this; kernels.metal mirrors it.
inline bool camera_barrel_clip(double ap_x, double ap_y, double dir_right,
                               double dir_up, double dir_fwd, double distance,
                               double aperture_radius, double scale) {
  if (!(distance > 0.0) && scale == 1.0) return false;
  if (!(dir_fwd > 1e-9) || !(aperture_radius > 0.0)) return false;
  const double inv = distance / aperture_radius;
  const double qx = ap_x + inv * (dir_right / dir_fwd);
  const double qy = ap_y + inv * (dir_up / dir_fwd);
  return qx * qx + qy * qy > scale * scale;
}

// Normalized squared field radius for the Seidel set (design 25 §6e). `u` is
// the horizontal film coordinate in -1..1 (already aspect-scaled by the caller
// convention) and `v` the vertical one. Dividing by the image-corner radius
// makes the corner `q2 = 1` for any aspect, so the coefficients are
// aspect-independent. CPU render.cpp consumes this; kernels.metal mirrors it.
inline double camera_seidel_field_q2(double u, double v, double aspect) {
  const double corner2 = aspect * aspect + 1.0;
  if (!(corner2 > 0.0)) return 0.0;
  const double hx = u * aspect;
  return (hx * hx + v * v) / corner2;
}

// Petzval-like field curvature as a per-sample focus-distance shift. Positive
// `curvature` pulls the edge focus toward the lens; `curvature = 1` moves the
// image corner to half the axial focus distance. The factor is clamped away
// from zero so the convergence point never collapses onto the lens. CPU
// render.cpp consumes this; kernels.metal mirrors it.
inline double camera_field_curvature_focus(double focus_dist, double u,
                                           double v, double aspect,
                                           double curvature) {
  if (curvature == 0.0) return focus_dist;
  const double q2 = camera_seidel_field_q2(u, v, aspect);
  return focus_dist * (1.0 - 0.5 * curvature * q2);
}

// Third-order Seidel transverse offset in normalized half-height film units
// (design 25 §6e). `ap` is the unit-disc aperture sample, `u`/`v` the warped
// film coordinate, and the three coefficients are spherical, coma, and
// astigmatism. The result is added to the focal point in the camera plane:
// `right * du * half_height + up * dv * half_height`. All zero returns
// (0, 0) before any square root, so the historical lens is untouched. CPU
// render.cpp consumes this; kernels.metal mirrors it.
inline void camera_seidel_offset(double u, double v, double ap_x, double ap_y,
                                 double aspect, double spherical, double coma,
                                 double astigmatism, double* du, double* dv) {
  *du = 0.0;
  *dv = 0.0;
  if (spherical == 0.0 && coma == 0.0 && astigmatism == 0.0) return;
  const double rho2 = ap_x * ap_x + ap_y * ap_y;
  if (spherical != 0.0) {
    *du += spherical * rho2 * ap_x;
    *dv += spherical * rho2 * ap_y;
  }
  const double hx = u * aspect;
  const double hy = v;
  const double hm = std::sqrt(hx * hx + hy * hy);
  if (hm <= 1e-12) return;  // on-axis: coma and astigmatism vanish
  const double ehx = hx / hm, ehy = hy / hm;   // field direction
  const double ephx = -ehy, ephy = ehx;        // field-perpendicular
  const double ch = ap_x * ehx + ap_y * ehy;   // rho * cos(theta)
  const double sh = ap_x * ephx + ap_y * ephy; // rho * sin(theta)
  const double q2 = camera_seidel_field_q2(u, v, aspect);
  if (coma != 0.0) {
    const double q = std::sqrt(q2);
    const double c2 = ch * ch - sh * sh;
    const double s2 = 2.0 * ch * sh;
    *du += coma * q * ((2.0 + c2) * ehx + s2 * ephx);
    *dv += coma * q * ((2.0 + c2) * ehy + s2 * ephy);
  }
  if (astigmatism != 0.0) {
    *du += astigmatism * q2 * (ch * ehx - sh * ephx);
    *dv += astigmatism * q2 * (ch * ehy - sh * ephy);
  }
}

// Append a resolved material, returning its slot (deduplicated by value).
int add_plan_material(EnginePlan* plan, const PlanMaterial& material);

// Scene walk — one place, both backends (was: anonymous-namespace `walk`).
// `camera_override` is optional view state from the viewport navigation layer;
// when enabled it replaces the document camera for this render only.
// `frame_index` overrides `Volume.frame` for this render only (-1 = use the
// scene's own value). It is view state: no scene channel is edited.
void build_engine_plan(const Scene& scene, const std::string& base_dir,
                       EnginePlan* plan, std::string* err,
                       const CameraOverride* camera_override = nullptr,
                       int frame_index = -1);

}  // namespace tetopath
