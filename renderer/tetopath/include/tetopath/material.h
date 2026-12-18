// tetopath — Phase 3 materials and the texture evaluator seam.
//
// A material is resolved once from the scene graph (linked-wins) into a
// backend-neutral PlanMaterial. The CPU reference evaluates it directly; the
// Metal host flattens it into the kernel's Material/Texture tables. Design:
// docs/design/04-materials.md
#pragma once
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "tetopath/image.h"
#include "tetopath/mesh.h"
#include "tetopath/scene.h"
#include "tetopath/shader_program.h"
#include "tetopath/vec.h"

namespace tetopath {

struct LayerProgram;
struct PlanOslProgram;

enum MaterialModel {
  kMaterialDiffuse = 0,
  kMaterialMetal = 1,
  kMaterialSpecular = 2,
};

enum TextureKind {
  kTextureNone = -1,
  kTextureConstant = 0,
  kTextureChecker = 1,
  kTextureNoise = 2,
  kTextureImage = 3,
  kTextureScratches = 4,
};

enum TextureProjection {
  kProjectionObject = 0,
  kProjectionUV = 1,
};

enum TextureWrap {
  kWrapRepeat = 0,
  kWrapClamp = 1,
};

enum TextureColorSpace {
  kColorSpaceSRGB = 0,
  kColorSpaceLinear = 1,
};

// Displacement direction (docs/architecture/12 §1). The source node names the
// normal the height offset follows; the plan-time bake implements all three:
//   vertex   — the mesh's angle-weighted shading normals (crease-aware)
//   geometric — each triangle's face normal, so corners are not welded
//   smoothed — the unweighted average of the incident face normals
enum DisplacementDirection {
  kDisplacementVertexNormal = 0,
  kDisplacementGeometricNormal = 1,
  kDisplacementSmoothedNormal = 2,
};

// Displacement sampling fields (docs/design/38-nested-displacement-levels.md
// §D2–D3). These describe how the height field is reconstructed; they do not
// change the triangle count. `lod` is the source's internal map resolution
// bound, and `filter`/`filter_radius` are applied as a post-sampling
// approximation over the baked height field because tetopath has no internal
// displacement map.
enum DisplacementFilter {
  kDisplacementFilterNone = 0,
  kDisplacementFilterGaussian = 1,
};

// The only displacement system tetopath implements: high quality, which works
// with procedural textures and requires mesh UVs. The source's legacy "Normal"
// system is image-only and is a loud plan error.
enum DisplacementSystem {
  kDisplacementSystemHigh = 0,
};

// The only map semantic tetopath implements: a scalar height field in object
// space along the selected normal. Vector/tangent-space maps are refused.
enum DisplacementMapType {
  kDisplacementMapHeight = 0,
};

// Noise modules are layered in two closed ids. `NoiseType` names the *contract
// group*: one id per distinct mangled argument tail in the Procedural kernel family.
// The 35 authored names share nine Procedural tails (plus tetopath's own `kNoiseValue`),
// so several families dispatch through one group. `NoiseFamily` names the
// authored shader inside that group; the family id selects the kernel and its
// per-family constants. An unknown name is a plan error and a recognized but
// unfitted family fails with "recognized but not fitted yet"
// (docs/design/04-materials.md §TexNoise,
// the external procedural-noise research notes (plan.md) §3).
enum NoiseType {
  kNoiseValue = 0,        // tetopath's own quintic value/fBm family
  kNoiseProceduralCore3d = 1,    // _i1_vf2_f1_f1_b1_f1_    3D core
  kNoiseProceduralCore4d = 2,    // _i1_vf4_f1_f1_b1_f1_    4D core
  kNoiseProceduralDents = 3,     // _i1_vf4_f1_f1_b1_f1_b1_ core + trailing bool
  kNoiseProceduralFbm = 4,       // _i1_vf4_f1_b1_f1_b1_f1_f1_ fBm stack
  kNoiseProceduralBoolCore = 5,  // _i1_vf4_f1_b1_f1_b1_    bool-core (no trailing pair)
  kNoiseProceduralVoronoi = 6,   // _i1_vf4_f1_b1_f1_b1_i1_ bool-core + trailing int
  kNoiseProceduralRamp = 7,      // _i1_vf4_f1_b1_f1_b1_vf4_vf4_ bool-core + ramp pair
  kNoiseProceduralRampExtra = 8, // _i1_vf4_f1_b1_f1_b1_vf4_vf4_f1_f1_ ramp pair + two floats
  kNoiseProceduralRaw = 9,       // _vf4_f1_f1_             no leading octave/seed slot
};

// The authored shader inside a contract group. Values are stable ids for the
// kernel switch; `kNoiseFamilyValue` is tetopath's own family. Ids 1 and 2 are
// the only fitted Procedural families in this slice and are mirrored literally in
// kernels.metal.
enum NoiseFamily {
  kNoiseFamilyValue = 0,
  // _i1_vf2_f1_f1_b1_f1_ (core 3D)
  kNoiseFamilyBoxNoise3d = 1,
  kNoiseFamilyCellNoise3d = 2,
  kNoiseFamilyModNoise3d = 3,
  kNoiseFamilyVlNoise3d = 4,
  // _i1_vf4_f1_f1_b1_f1_ (core 4D)
  kNoiseFamilyBoxNoise4d = 5,
  kNoiseFamilyCellNoise4d = 6,
  kNoiseFamilyModNoise4d = 7,
  kNoiseFamilyVlNoise4d = 8,
  // _i1_vf4_f1_f1_b1_f1_b1_ (dents)
  kNoiseFamilyDentsNoise = 9,
  // _i1_vf4_f1_b1_f1_b1_f1_f1_ (fBm stack)
  kNoiseFamilyFbmNoise = 10,
  kNoiseFamilyBuyaNoise = 11,
  kNoiseFamilyRidgedMultifractalNoise = 12,
  kNoiseFamilyDisplacedVoronoi3d = 13,
  kNoiseFamilyDisplacedVoronoi4d = 14,
  // _i1_vf4_f1_b1_f1_b1_ (bool-core)
  kNoiseFamilyCellVoronoi = 15,
  kNoiseFamilyNoiseNoise = 16,
  kNoiseFamilyTurbulenceNoise = 17,
  // _i1_vf4_f1_b1_f1_b1_i1_ (voronoi)
  kNoiseFamilyVoronoi = 18,
  // _i1_vf4_f1_b1_f1_b1_vf4_vf4_ (ramp pair)
  kNoiseFamilyBlisteredTurbulence = 19,
  kNoiseFamilyWavyTurbulence = 20,
  kNoiseFamilyCranalNoise = 21,
  kNoiseFamilyFireNoise = 22,
  kNoiseFamilyHamaNoise = 23,
  kNoiseFamilyLukaNoise = 24,
  kNoiseFamilyNakiNoise = 25,
  kNoiseFamilyNutousNoise = 26,
  kNoiseFamilyPezoNoise = 27,
  kNoiseFamilyPoxoNoise = 28,
  kNoiseFamilySemaNoise = 29,
  kNoiseFamilyStuplNoise = 30,
  kNoiseFamilyDisplacedTurbulence = 31,
  // _i1_vf4_f1_b1_f1_b1_vf4_vf4_f1_f1_ (ramp pair + two floats)
  kNoiseFamilyOberNoise = 32,
  kNoiseFamilyZadaNoise = 33,
  // _vf4_f1_f1_ (raw; no leading octave/seed slot)
  kNoiseFamilyElectricNoise = 34,
  kNoiseFamilyGaseousNoise = 35,
  kNoiseFamilyCount = 36,
};

// The authored name → (contract group, family, fitted) table. It is the single
// source for plan parsing, the exhaustive mapping test, and the CSV drift
// audit (`tools/check_procedural_noise_contract.py`). Names are lowercase because the
// plan resolves `noiseType` case-insensitively. `fitted` is the honesty gate:
// false means the parser must reject the name with "recognized but not fitted
// yet" instead of evaluating an approximation.
struct NoiseFamilySpec {
  const char* name;
  NoiseType group;
  NoiseFamily family;
  bool fitted;
};

inline constexpr NoiseFamilySpec kNoiseFamilies[] = {
    {"value", kNoiseValue, kNoiseFamilyValue, true},
    // _i1_vf2_f1_f1_b1_f1_ (core 3D)
    {"boxnoise3d", kNoiseProceduralCore3d, kNoiseFamilyBoxNoise3d, true},
    {"cellnoise3d", kNoiseProceduralCore3d, kNoiseFamilyCellNoise3d, true},
    {"modnoise3d", kNoiseProceduralCore3d, kNoiseFamilyModNoise3d, false},
    {"vlnoise3d", kNoiseProceduralCore3d, kNoiseFamilyVlNoise3d, false},
    // _i1_vf4_f1_f1_b1_f1_ (core 4D)
    {"boxnoise4d", kNoiseProceduralCore4d, kNoiseFamilyBoxNoise4d, false},
    {"cellnoise4d", kNoiseProceduralCore4d, kNoiseFamilyCellNoise4d, false},
    {"modnoise4d", kNoiseProceduralCore4d, kNoiseFamilyModNoise4d, false},
    {"vlnoise4d", kNoiseProceduralCore4d, kNoiseFamilyVlNoise4d, false},
    // _i1_vf4_f1_f1_b1_f1_b1_ (dents)
    {"dentsnoise", kNoiseProceduralDents, kNoiseFamilyDentsNoise, false},
    // _i1_vf4_f1_b1_f1_b1_f1_f1_ (fBm stack)
    {"fbmnoise", kNoiseProceduralFbm, kNoiseFamilyFbmNoise, false},
    {"buyanoise", kNoiseProceduralFbm, kNoiseFamilyBuyaNoise, false},
    {"ridgedmultifractalnoise", kNoiseProceduralFbm,
     kNoiseFamilyRidgedMultifractalNoise, false},
    {"displacedvoronoi3d", kNoiseProceduralFbm, kNoiseFamilyDisplacedVoronoi3d, false},
    {"displacedvoronoi4d", kNoiseProceduralFbm, kNoiseFamilyDisplacedVoronoi4d, false},
    // _i1_vf4_f1_b1_f1_b1_ (bool-core)
    {"cellvoronoi", kNoiseProceduralBoolCore, kNoiseFamilyCellVoronoi, false},
    {"noisenoise", kNoiseProceduralBoolCore, kNoiseFamilyNoiseNoise, false},
    {"turbulencenoise", kNoiseProceduralBoolCore, kNoiseFamilyTurbulenceNoise, false},
    // _i1_vf4_f1_b1_f1_b1_i1_ (voronoi)
    {"voronoi", kNoiseProceduralVoronoi, kNoiseFamilyVoronoi, false},
    // _i1_vf4_f1_b1_f1_b1_vf4_vf4_ (ramp pair)
    {"blisteredturbulence", kNoiseProceduralRamp, kNoiseFamilyBlisteredTurbulence,
     false},
    {"wavyturbulence", kNoiseProceduralRamp, kNoiseFamilyWavyTurbulence, false},
    {"cranalnoise", kNoiseProceduralRamp, kNoiseFamilyCranalNoise, false},
    {"firenoise", kNoiseProceduralRamp, kNoiseFamilyFireNoise, false},
    {"hamanoise", kNoiseProceduralRamp, kNoiseFamilyHamaNoise, false},
    {"lukanoise", kNoiseProceduralRamp, kNoiseFamilyLukaNoise, false},
    {"nakinoise", kNoiseProceduralRamp, kNoiseFamilyNakiNoise, false},
    {"nutousnoise", kNoiseProceduralRamp, kNoiseFamilyNutousNoise, false},
    {"pezonoise", kNoiseProceduralRamp, kNoiseFamilyPezoNoise, false},
    {"poxonoise", kNoiseProceduralRamp, kNoiseFamilyPoxoNoise, false},
    {"semanoise", kNoiseProceduralRamp, kNoiseFamilySemaNoise, false},
    {"stuplnoise", kNoiseProceduralRamp, kNoiseFamilyStuplNoise, false},
    {"displacedturbulence", kNoiseProceduralRamp, kNoiseFamilyDisplacedTurbulence,
     false},
    // _i1_vf4_f1_b1_f1_b1_vf4_vf4_f1_f1_ (ramp pair + two floats)
    {"obernoise", kNoiseProceduralRampExtra, kNoiseFamilyOberNoise, false},
    {"zadanoise", kNoiseProceduralRampExtra, kNoiseFamilyZadaNoise, false},
    // _vf4_f1_f1_ (raw; no leading octave/seed slot)
    {"electricnoise", kNoiseProceduralRaw, kNoiseFamilyElectricNoise, false},
    {"gaseousnoise", kNoiseProceduralRaw, kNoiseFamilyGaseousNoise, false},
};
inline constexpr std::size_t kNoiseFamilySpecCount =
    sizeof(kNoiseFamilies) / sizeof(kNoiseFamilies[0]);

// kernels.metal's `noise_kernel` pins the two fitted Procedural family ids as
// literals (MSL cannot include this header). Keep the enum and the kernel in
// lockstep; the Procedural parity cases exercise the same dispatch.
static_assert(kNoiseFamilyBoxNoise3d == 1 && kNoiseFamilyCellNoise3d == 2,
              "kernels.metal noise_kernel expects family ids 1 (box) and 2 (cell)");

struct PlanTexture {
  int kind = kTextureNone;
  Vec3 color_a{1, 1, 1};   // constant value, checker even, or noise-low color
  Vec3 color_b{0, 0, 0};   // checker odd or noise-high color
  Vec3 scale{1, 1, 1};     // applied before rotation
  Vec3 offset{0, 0, 0};    // applied after rotation
  Vec3 rotation{0, 0, 0};  // Euler XYZ, radians (scene files use degrees)
  int noise_type = kNoiseValue;          // contract group (NoiseType)
  int noise_family = kNoiseFamilyValue;  // authored shader (NoiseFamily)
  int octaves = 4;         // 1..8
  double lacunarity = 2.0;
  double gain = 0.5;
  int seed = 0;
  // The two per-group parameter blocks and the b1 cyclic slot. Their component
  // meanings are deliberately unresolved until the parity fit binds slots
  // (plan.md §2/§5); the carrier exists now so CPU and GPU share one layout.
  Vec4 noise_params_a{0, 0, 0, 0};
  Vec4 noise_params_b{0, 0, 0, 0};
  bool noise_cyclic = false;
  int projection = kProjectionObject;  // Object uses per-mesh object space
  int uv_set = 1;          // face-varying UV set selected by UvwProj
  int wrap = kWrapRepeat;              // image sampling only
  int color_space = kColorSpaceSRGB;   // image sampling only
  int image = -1;          // index into EnginePlan::images, -1 = not loaded
  std::string image_path;  // authored path (resolved relative to the scene)
  // TexScratches (docs/architecture/12 §2): tetopath's own layered groove
  // pattern. color_a is the source's "Scratch color" (the pattern is scratch
  // color over black); the remaining fields are resolved from the node's
  // scalar links (FloatValue) before evaluation. `steps` is the per-layer
  // frequency increase, matching the source attribute's meaning.
  int scratches_layers = 4;        // 1..8
  double scratches_frequency = 0.5;
  double scratches_steps = 0.25;   // per-layer frequency increase, 0..1
  double scratches_curvature = 0.1;
  double scratches_rotation = 0.0; // pattern rotation in radians
};

struct PlanMaterial {
  MaterialModel model = kMaterialDiffuse;
  Vec3 albedo{0.8, 0.8, 0.8};
  double roughness = 0.5;
  double specular = 0.05;  // dielectric F0; ignored by Diffuse/Metal
  // Specular Tint: colours the dielectric F0 (1,1,1 = neutral). Multiplied
  // into `specular` at shading time so the scalar texture path is unchanged.
  Vec3 specular_color{1, 1, 1};
  // Phase B1a transmission (docs/architecture/08-materials-transmission.md).
  // Inline-only channels; a link into any of them is a plan error.
  double ior = 1.5;                 // interior index of refraction, clamped [1, 4]
  double transmission = 0.0;        // weight 0..1; 0 = legacy behavior
  Vec3 transmission_color{1, 1, 1}; // Beer target color, clamped [0, 1]
  double transmission_depth = 0.0;  // Beer distance; 0 = constant tint
  bool fake_shadows = false;        // shadow rays pass through, ignoring refraction
  // Phase B1b dispersion (docs/architecture/09-material-dispersion.md).
  // Inline-only channels; a link into any of them is a plan error. The mode
  // is resolved to a Cauchy pair at plan time so both backends evaluate one
  // formula: n_used(l) = ior + dispersion_scale * (a + b/l^2 - ior).
  int dispersion_mode = 0;          // 0 Off, 1 Abbe, 2 Cauchy
  double dispersion = 0.0;          // Abbe number V, or Cauchy B in nm^2
  double dispersion_scale = 1.0;    // multiplier on the IOR deviation
  double dispersion_a = 0.0;        // derived Cauchy A (valid when dispersive)
  double dispersion_b = 0.0;        // derived Cauchy B (0 when Off)
  // Phase B2a diffuse model (docs/architecture/10 §1): 0 Lambert, 1 OrenNayar.
  // Inline-only; a link attempt fails the plan like the dispersion channels.
  int diffuse_model = 0;
  // Oren-Nayar's own roughness. -1 means "not authored": the model keeps its
  // historical fallback to the glossy `roughness`, so scenes written before
  // the channel existed render exactly as they did. A value in 0..1 drives
  // sigma independently of the specular lobe.
  double diffuse_roughness = -1.0;
  // Phase B2b sheen + coat layers (docs/architecture/11). Inline-only in this
  // slice; defaults are fully inert (0 weight) and keep legacy output exact.
  double sheen = 0.0;                 // weight 0..1
  Vec3 sheen_color{1, 1, 1};          // reflectance, components 0..1
  double sheen_roughness = 0.5;       // 0 tight grazing .. 1 broad
  double coat = 0.0;                  // weight 0..1
  double coat_roughness = 0.1;        // 0..1
  double coat_ior = 1.5;              // 1..4
  double coat_darkening = 0.0;        // linear base attenuation 0..1
  PlanTexture texture;            // albedo
  PlanTexture roughness_texture;  // scalar (red component)
  PlanTexture specular_texture;   // scalar (red component)
  // Phase B3 bump/normal maps (docs/design/19 §3). Tangent-space only: the
  // plan rejects a non-UV projection, and the shading normal is perturbed with
  // a frame built from the hit triangle's UV derivatives. A missing texture
  // leaves the normal exactly unchanged, so the defaults are inert.
  PlanTexture bump_texture;         // height (red), base layer
  double bump_strength = 0.0;       // height scale; 0 disables the bump
  PlanTexture normal_texture;       // tangent-space RGB, base layer
  double normal_scale = 1.0;        // x/y perturbation scale
  PlanTexture coat_bump_texture;    // height (red), coating layer
  double coat_bump_strength = 0.0;  // height scale; 0 disables the bump
  PlanTexture coat_normal_texture;  // tangent-space RGB, coating layer
  double coat_normal_scale = 1.0;   // x/y perturbation scale
  // Phase H displacement (docs/architecture/12 §1). Baked into the mesh at
  // plan time, so both backends trace the same displaced triangles. amount is
  // in object-space units; value `zero` is the height that does not move.
  PlanTexture displacement_texture;
  double displacement_amount = 0.0;  // 0 disables displacement
  double displacement_zero = 0.0;    // black level / rest height
  int displacement_direction = kDisplacementVertexNormal;  // DisplacementDirection
  // Sampling fields from the source displacement node (docs/design/38 §D2–D3).
  // `displacement_uv_set` is validated against the one mesh UV set; `lod` and
  // the filter fields bound/reconstruct the height field without adding
  // triangles; `system` names the only supported displacement path; `clamp`
  // stores the high-quality UV-edge rule.
  int displacement_uv_set = 1;
  int displacement_lod = 0;  // 0 = direct procedural sampling, else 256..16384
  int displacement_filter = kDisplacementFilterNone;
  double displacement_filter_radius = 0.0;  // pixels at `displacement_lod`
  int displacement_system = kDisplacementSystemHigh;
  int displacement_map_type = kDisplacementMapHeight;
  bool displacement_clamp = false;
  // Phase H round edges (docs/architecture/12 §3). A shading-only normal
  // rounding; radius is in object-space units, roundness in [0, 1]. 0 radius
  // disables the feature and keeps every previous image exact.
  double round_edges = 0.0;
  double round_edges_roundness = 1.0;
  // N2 emission (docs/design/19 §4). Inline-only in this slice: a linked
  // emission texture is a loud plan error. `emission_weight` is a multiplier,
  // `emission_color` is linear RGB; there is no physical-watt claim.
  Vec3 emission_color{0, 0, 0};
  double emission_weight = 0.0;
  bool emission_two_sided = false;  // NEE may sample either face
  // N3 opacity v1 (docs/design/19 §5). Constant alpha-tested coverage: the
  // plan drops geometry whose opacity is below `opacity_threshold`, so both
  // transports keep their binary hit contract. Defaults are fully inert:
  // opacity 1 always passes a 0.5 cutoff and keeps every previous image exact.
  // A texture link into `opacity` is a loud plan error in this slice.
  double opacity = 1.0;           // coverage 0..1; 1 = legacy behavior
  double opacity_threshold = 0.5; // alpha-test cutoff
  // Native MaterialX program (docs/design/50). When present the per-hit
  // evaluator overrides the flat channels above; legacy scene materials leave
  // this null and keep their exact previous behavior.
  std::shared_ptr<const ShaderProgram> shader;
  // ShaderProgram image index -> EnginePlan::images index. Filled by the plan
  // image loader; empty until then.
  std::vector<int> shader_image_slots;
  // Metalness for the shared dielectric/metal BRDF mix. Legacy materials keep
  // 0 (Diffuse/Metal use `model` exactly as before); MaterialX standard
  // surface feeds this per hit.
  double metalness = 0.0;
  // Tangent-space normal from the shader program (0,0,0 = absent). Applied by
  // eval_material_shading_normal before any legacy bump/normal textures.
  bool has_shader_normal = false;
  Vec3 shader_normal{0, 0, 0};
  // P5 native layer stack (docs/design/46 §9). Null for every legacy material
  // and for an empty tree, so existing plans are unchanged. The CPU evaluates
  // the program per hit for diffuseColor/roughness/specular; the plan-time
  // fields on this struct stay the base values.
  std::shared_ptr<const LayerProgram> layers;
  // OSL surface Stage A (docs/design/29 §8.3). `osl_item` is the authoring
  // `OslShader` item reached through the `osl` link; the plan post-pass compiles
  // it into `osl` and assigns `osl_program` (an index into
  // `EnginePlan::osl_programs`). All three stay inert for the fixed path, so a
  // material without an OSL program is unchanged.
  uint64_t osl_item = 0;
  std::shared_ptr<const PlanOslProgram> osl;
  int osl_program = -1;
  // B2b16: a closure program that can emit only thin-wall transmission is
  // fully transparent, so shadow rays pass it (binary, like `fake_shadows`).
  // Set by the plan post-pass from the program's compile-time type/flag masks.
  bool osl_shadow_transparent = false;
};

const char* material_model_name(MaterialModel model);

// Resolve a `Material` item: parse `model`, apply linked-wins to `albedo`
// (constant/checker/noise texture), and resolve the scalar channels the same
// way. Unsupported node kinds, noise families, or models are plan errors.
bool resolve_material(const Scene& scene, const Item& item, PlanMaterial* out,
                      std::string* err);

// Resolve one texture link for a layer item (`texture`/`mask`). The target name
// is used only in the error message. This is the public seam over the material
// texture resolver so `layer.cpp` keeps one texture contract.
bool resolve_layer_texture_link(const Scene& scene, const Item& owner,
                                const Link& link, const std::string& target,
                                PlanTexture* out, std::string* err);

// Resolve a post-layer `mask` texture link (PF5). Same texture contract as a
// layer mask, with post-layer wording in diagnostics; the post stack samples
// it in screen UV.
bool resolve_post_texture_link(const Scene& scene, const Item& owner,
                               const Link& link, const std::string& target,
                               PlanTexture* out, std::string* err);

// Resolve a material node: either a `Material` item or a `MaterialOverride`
// node (docs/design/46 §16). An override must link a base material into its
// `material` input and replaces only the channels it authors; every other
// channel is inherited from the base. A disabled override is a pass-through.
// The chain is loop-guarded and errors when the base link is missing.
bool resolve_material_node(const Scene& scene, const Item& item,
                           PlanMaterial* out, std::string* err);

// Resolve the material assigned to a shape. Precedence: linked
// Material/MaterialOverride.output → inline `materialId` → inline
// `materialTag` name → inline `material` name → inline legacy channels
// (`color`, `roughness`, `metal`, optional `specular`). Missing explicit
// references are errors.
bool resolve_shape_material(const Scene& scene, const Item& shape,
                            const Vec3& fallback_color, PlanMaterial* out,
                            std::string* err);

// The Host-style material tag every unassigned renderable shape receives. It
// is a real neutral Material item, not a missing binding: the Shader Tree, the
// node graph, and the plan all see the same assignment.
inline constexpr const char* kDefaultMaterialName = "Default Material";

// Ensures every renderable shape (Sphere/Plane/MeshRef) has a material tag and
// an assignment. A shape that already has a `material` link, a `materialId`,
// a `materialTag`, or a `material` name is left as authored; the tag is filled
// from the resolved material name when it is missing. A shape with none of
// those is linked to one shared neutral Material named `kDefaultMaterialName`
// (created at *next_id when it does not exist) and tagged with that name.
// Returns the number of shapes that received the default. `next_id` is
// advanced past every id the function allocates.
std::size_t ensure_shape_materials(Scene* scene, uint64_t* next_id);

// Per-hit texture evaluation. `object_p` is the hit in the owning mesh's
// object space (scene space for analytic shapes); `uv` is the interpolated
// mesh texture coordinate. Constant/checker/noise/image are mirrored in MSL.
// The two-argument forms keep the Phase 3 call sites working and use a zero
// UV / no image table.
Vec3 eval_texture_color(const PlanTexture& texture, const Vec3& object_p);
Vec3 eval_texture_color(const PlanTexture& texture, const Vec3& object_p,
                        const Vec2& uv, const std::vector<PlanImage>* images);
double eval_texture_scalar(const PlanTexture& texture, const Vec3& object_p);
double eval_texture_scalar(const PlanTexture& texture, const Vec3& object_p,
                           const Vec2& uv,
                           const std::vector<PlanImage>* images);

// Plan-time displacement bake (docs/architecture/12 §1). `mesh` is in its
// owning object space; every vertex is moved along the normal chosen by
// `direction` (a DisplacementDirection) by `(height - zero) * amount`, then the
// BVH (and therefore smooth normals / edge adjacency) is rebuilt.
//
// Heights are sampled at each triangle corner with that corner's own UV, then
// averaged per welded vertex (vertex/smoothed directions) or used directly
// (geometric direction, which does not weld across faces). Averaging heights
// instead of UVs keeps a UV seam watertight instead of sampling a coordinate
// that exists on neither side of the seam.
//
// Image heights are loaded into the plan's image table before the bake
// (render.cpp), so image displacement bakes like a procedural height.
//
// Adaptive displacement tessellation (docs/architecture/12 §1, §6). A
// displaced surface needs vertices between the Catmull-Clark samples to carry
// the texture's detail; the source renderer calls this "adaptive subdivision".
// tetopath specializes it to displacement: an edge is split when the displaced
// midpoint deviates from the midpoint of the displaced endpoints by more than
// `tolerance`. Splits are marked on the global (position-welded) edge, so both
// triangles touching an edge split it the same number of times and the result
// has no T-junctions. Passing nullptr disables refinement and keeps the
// authored Catmull-Clark tessellation exactly.
struct DisplacementTessellation {
  // Extra refinement passes on top of the baked Catmull-Clark level
  // (`KernelSettings.maxSubdivisionLevel - MeshRef.subdivisionLevel`).
  int max_depth = 0;
  // Hard triangle ceiling after refinement; 0 disables the ceiling. A pass
  // that would cross it is skipped whole, so the mesh stays crack-free.
  size_t triangle_budget = 0;
  // Object-space deviation allowed between the displaced midpoint and the
  // midpoint of the displaced endpoints. Must be positive to refine.
  double tolerance = 0.0;
};

// Outcome of one `displace_mesh` call, for plan diagnostics and tests.
struct DisplacementStats {
  size_t triangles_before = 0;  // baked Catmull-Clark triangles
  size_t triangles_after = 0;   // after adaptive splits (before displacement)
  int levels = 0;               // adaptive passes that split at least one edge
  bool budget_limited = false;  // a pass was skipped by `triangle_budget`
  bool depth_limited = false;   // `max_depth` was reached with edges still marked
};

// Sampling settings for the displacement bake (docs/design/38 §D3, §D8).
// `lod` is only a bound: the bake samples the procedural texture at the final
// corner UV. A Gaussian filter is approximated by a small weighted tap pattern
// in UV space with radius `filter_radius / lod`; it smooths the sampled height
// field, never the geometry budget.
struct DisplacementSampling {
  int uv_set = 1;              // face-varying set; 1 is the only supported one
  int lod = 0;                 // 0 = direct sampling, else 256..16384
  int filter = kDisplacementFilterNone;
  double filter_radius = 0.0;  // pixels at `lod`
  bool clamp = false;          // clamp UV to [0, 1] at the map edges
};

void displace_mesh(Mesh* mesh, const PlanTexture& texture, double amount,
                   double zero, int direction,
                   const std::vector<PlanImage>* images,
                   const DisplacementTessellation* tessellation = nullptr,
                   DisplacementStats* stats = nullptr,
                   const DisplacementSampling* sampling = nullptr);

// Evaluates the material's native MaterialX program at one shading point and
// writes the resulting surface parameters into `material` (a per-hit copy).
// Returns false when the material has no program. `tri` supplies the UV
// tangent frame for the program's normal channel; pass nullptr for analytic
// shapes. This is the CPU oracle for the generated MSL.
bool apply_materialx_surface(PlanMaterial* material, const Vec3& object_p,
                             const Vec2& uv, const Vec3& shading_normal,
                             const Tri* tri,
                             const std::vector<PlanImage>* images);

// Per-hit material channels. A missing texture returns the inline value.
Vec3 eval_material_albedo(const PlanMaterial& material, const Vec3& object_p);Vec3 eval_material_albedo(const PlanMaterial& material, const Vec3& object_p,
                          const Vec2& uv,
                          const std::vector<PlanImage>* images);
double eval_material_roughness(const PlanMaterial& material,
                               const Vec3& object_p);
double eval_material_roughness(const PlanMaterial& material,
                               const Vec3& object_p, const Vec2& uv,
                               const std::vector<PlanImage>* images);
double eval_material_specular(const PlanMaterial& material,
                              const Vec3& object_p);
double eval_material_specular(const PlanMaterial& material,
                              const Vec3& object_p, const Vec2& uv,
                              const std::vector<PlanImage>* images);

// Phase B3 (docs/design/19 §3): perturb a shading normal with the material's
// tangent-space bump/normal maps. `coat` selects the coating slots; `tri`
// supplies the UV tangent frame (pass nullptr for analytic shapes or a UV-less
// mesh, which leaves the normal exactly unchanged). Bump is applied first,
// then the normal map, so a material that links both keeps both effects.
Vec3 eval_material_shading_normal(const PlanMaterial& material, bool coat,
                                  const Vec3& n, const Tri* tri,
                                  const Vec3& object_p, const Vec2& uv,
                                  const std::vector<PlanImage>* images);

bool same_texture(const PlanTexture& a, const PlanTexture& b);
bool same_material(const PlanMaterial& a, const PlanMaterial& b);

}  // namespace tetopath
