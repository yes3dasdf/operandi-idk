// tetopath — Metal render kernels (Phase 2).
//
// Contract-first policy (docs/architecture/05 §2): the argument structs below
// are mirrored exactly by the host in src/gpu/device.mm. Sizes/offsets are
// asserted on both sides; change both files together.
//
// This kernel is a scalar mirror of the CPU reference loop in
// src/core/render.cpp: camera rays → analytic/BVH intersection → sun + sky
// shading → two-bounce path → film accumulation.

#include <metal_stdlib>
using namespace metal;
using namespace metal::raytracing;

#define TETOPATH_PI 3.14159265358979323846f
// Phase G / S1: the fixed warp stack in `OslSdf.warp`; one float4 per warp
// (kind, axis code, amount, amount2). The host parser caps a plan at 16.
#define TETOPATH_MAX_SDF_WARPS 16
#define TETOPATH_WARP_MIRROR 0
#define TETOPATH_WARP_ROTATE 1
#define TETOPATH_WARP_SCALE 2
#define TETOPATH_WARP_BOX 3
#define TETOPATH_WARP_SPHERE 4
#define TETOPATH_WARP_TWIST 5
#define TETOPATH_WARP_BEND 6
#define TETOPATH_WARP_REPEAT 7
#define TETOPATH_WARP_AXIS_X 0
#define TETOPATH_WARP_AXIS_Y 1
#define TETOPATH_WARP_AXIS_Z 2
#define TETOPATH_WARP_AXIS_XY 3
#define TETOPATH_WARP_AXIS_XZ 4
#define TETOPATH_WARP_AXIS_YZ 5
#define TETOPATH_WARP_AXIS_XYZ 6
// OV4b: the hardware image array size, shared with
// shader_contract.h::kMaxImageTextures. shader_contract_smoke parses this
// define; a plan with more images is a loud host error, never a truncation.
#define TETOPATH_MAX_IMAGES 64
// O4 Stage A texture transport (docs/design/29 §5.5): emitter texture cap and
// the per-program nested-table slots in the `OslResources` argument buffer.
// Host mirrors live in shader_contract.h; the contract gate pins the literals.
#define TETOPATH_MAX_OSL_TEXTURES 8
#define TETOPATH_MAX_OSL_PROGRAMS 64
// Realistic-lens prescription cap (design 25 §6g). The Petzval presets carry
// nine surfaces; the host mirrors this number in shader_contract.h and fails
// loudly on a longer preset instead of truncating.
#define TETOPATH_MAX_LENS_SURFACES 10
// O2 `printf` debug ring (docs/design/29-osl-gpu-compiler.md O2, docs/design/29 §3). The
// generated MSL mirrors this layout; shader `printf` appends a record of
// compile-time site id plus raw scalar slots and the host formats it. Host
// mirrors live in shader_contract.h and shader_contract_smoke pins the
// literals.
#define TETOPATH_OSL_PRINT_RING_CAPACITY 4096
#define TETOPATH_OSL_PRINT_MAX_ARGS 16

// ── OV4 function constants ──────────────────────────────────────────────────
//
// Indices are the shared index space in include/tetopath/shader_contract.h
// (kFc*). src/gpu/entries.json declares which entry declares which constant;
// device.mm sets the value from ShaderKey.features before building the PSO.
// Each gate below stays a runtime check as well, so a host/kernel mismatch can
// never read an unbound buffer: the constant only lets the compiler remove the
// path when the feature is off.
constant bool np_fc_aov_geometry [[function_constant(0)]];
constant bool np_fc_aov_surface [[function_constant(1)]];
constant bool np_fc_adaptive [[function_constant(2)]];
constant bool np_fc_images [[function_constant(3)]];
constant bool np_fc_mesh_bvh [[function_constant(4)]];

// ── shared layout (must match src/gpu/device.mm) ────────────────────────────

struct Sphere {
  float4 center;   // xyz center, w radius
  int material;    // index into the material buffer
  int pad0, pad1, pad2;
};

struct Plane {
  float y;
  int material;
  int pad0, pad1;
};

// Procedural signed-distance shape (docs/design/29 §6.4, M0). Mirrors
// tetopath::PlanSdf. The built-in programs all share the record: 0 the
// Mandelbulb, 1 the Menger sponge, 2 the quaternion Julia set, 3 the
// Mandelbox, 4 the quaternion Mandelbrot, 5 the Sierpinski tetrahedron,
// 6 the Mandelbulb Julia, 7 the Burning Ship, 8 the Mandelbar, 9 the
// Celtic, 10 the bicomplex Mandelbrot, 11 the Kleinian limit set,
// 12 the Apollonian gasket, 13 the Koch snowflake prism, 14 the
// polyhedral KIFS, 15 the true 3D Koch surface, 16 the bicomplex Julia set,
// 17 the periodic surfaces (gyroid, Schwarz P/D) and 18 the planar
// escape-time reliefs (Mandelbrot, Burning Ship, Tricorn, Celtic, Buffalo).
// `meta.w` selects the
// distance estimator; animation updates the uniforms with setBytes and never
// recompiles.
struct OslSdf {
  float4 bounds_min;   // xyz
  float4 bounds_max;   // xyz
  float4 center_scale; // xyz center, w scale
  float4 params;       // x power (or periodic-surface frequency), y bailout, z epsilon, w max_distance
  float4 params2;      // x fold scale, y min radius, z fixed radius (or the bicomplex Julia slice), w step scale
  float4 julia_c;      // quaternion constant / Kleinian+Apollonian+polyhedral offset / Koch+periodic+planar half-thickness x
  int4 meta;           // x iterations, y max_steps, z material, w program
  float4 params3;      // x inversion radius, y similarity scale, z min radius, w Mandelbox box limit
  int4 meta2;          // x quaternion variant (or periodic-surface/planar kind), y Mandelbox rotation on, z warp count, w polyhedral fold mode
  float4 warp[TETOPATH_MAX_SDF_WARPS];  // Phase G: kind, axis code, amount, amount2
};

// OV1 compact geometry split (docs/design/34 §4 OV1): traversal reads only the
// 48 B position record; the 128 B shading record is read once per accepted
// hit. Buffers are emitted in BVH leaf order, so a leaf is one contiguous
// range and no `order[]` indirection is needed.
struct TriGeom {
  float4 v0, v1, v2;
};

struct TriShade {
  float4 sn0, sn1, sn2;  // per-corner smooth shading normals
  float2 uv0, uv1, uv2;  // per-vertex UV, top-left origin
  int material;          // index into the material buffer
  int mesh;              // owning PlanMesh index (object-space shading)
  float4 e0, e1, e2;     // xyz rounded edge normal, w altitude (Phase H)
};

// Resolved texture slot (mirrors tetopath::PlanTexture). Kind dispatch happens on
// integers; the host already flattened the graph and deduped by value.
struct Texture {
  float4 a;       // rgb color A, w kind (-1 none, 0 constant, 1 checker, 2 noise, 3 image)
  float4 b;       // rgb color B, w noise contract group (0 value, 1..9 Procedural)
  float4 scale;   // xyz scale
  float4 offset;  // xyz offset
  float4 rot;     // xyz Euler radians
  float4 params;  // x octaves, y lacunarity, z gain, w seed
  float4 extra;   // x image index, y wrap, z color space, w projection
  float4 noise_a; // per-group parameter block A (meaning fitted in Phase 2)
  float4 noise_b; // per-group parameter block B (ramp pair / fBm extras)
  float4 noise_meta;  // x family id, y cyclic flag, zw reserved
};

// Flattened image table: one descriptor per EnginePlan::images entry. `offset`
// is reserved (the OV4b pixel stream was replaced by MTLTexture handles).
struct ImageDesc {
  int width;
  int height;
  int offset;
  int pad;
};

// OV4b hardware image sampling (docs/design/34 §4 OV4 item 3). One
// `texture2d<float>` handle per plan image; the host encodes this argument
// buffer at binding 14 (transport) / 11 (caustic). Filtering and address modes
// are compile-time `constexpr sampler`s in `sample_image` (a host sampler in
// the same argument buffer is tier-dependent to index on Metal). The manual
// bilinear path in src/core/material.cpp stays the CPU oracle and the
// filtering-delta reference.
struct ImageTextures {
  texture2d<float> tex[TETOPATH_MAX_IMAGES];
};

// Resolved material slot (mirrors tetopath::PlanMaterial). No graph lookups at
// shading time: linked-wins evaluation already happened on the host.
struct Material {
  float4 albedo;      // rgb albedo, w inline roughness
  float4 specular;    // rgb dielectric F0, w model (0 diffuse, 1 metal, 2 specular)
  float4 transmission;// rgb Beer tint color, w transmission weight
  float4 media;       // x ior, y transmissionDepth, z fakeShadows (0/1),
                      // w diffuse model (0 Lambert, 1 OrenNayar)
  float4 dispersion;  // x Cauchy A, y Cauchy B (nm^2), z scale,
                      // w sheen roughness (B2b)
  float4 sheen;       // rgb sheen color, w sheen weight (B2b)
  float4 coat;        // x roughness, y ior, z darkening, w weight (B2b)
  float4 surface;     // x round edges radius, y roundness,
                      // z diffuse roughness (-1 = glossy fallback),
                      // w metalness (MaterialX mix; 0 legacy)
  float4 emission;    // rgb emitted radiance, w weight (N2/OV3)
  float4 detail;      // x bump strength, y normal scale,
                      // z coat bump strength, w coat normal scale (B3)
  int albedo_tex;     // indices into the texture buffer, -1 = inline
  int roughness_tex;
  int specular_tex;
  int bump_tex;
  int normal_tex;
  int coat_bump_tex;
  int coat_normal_tex;
  int pad;
  // Generated-program slot (docs/design/29 §2.4, §5.5). x = OSL program index
  // into the visible-function table (`-1` = legacy flat material), y = byte
  // offset of this material's `constant` block in the plan's `osl_params`
  // buffer, z = role (0 Stage A surface, 1 Stage B closure), w = statically
  // shadow-transparent closure (B2b16, binary pass like fakeShadows). The
  // node graph and OSL Stage A share this slot; the kernel consults it once per
  // hit and then runs the fixed path or the closure packet path.
  int4 shader;
  // P5 per-hit Shader Tree program (docs/design/46 §9.5). x = first LayerOp
  // index, y = op count, zw reserved. A count of zero leaves every historical
  // material on the exact base path.
  int4 layers;
};

// Stage A OSL hit/result ABI (docs/design/29 §5.1, §5.5). The generated
// `osl_shade_<hash>`/`osl_link_<hash>` entries declare the same layouts, and
// `osl_surface_smoke` pins the slot bit order to include/tetopath/osl_surface.h.
struct OslHit {
  float3 P;   // object-space shading point (world for un-transformed shapes)
  float3 N;   // shading normal
  float3 Ng;  // geometric normal
  float3 I;   // incident ray direction (towards the shading point)
  float u;
  float v;
  float time;
  // O3 differential block (docs/design/29 §3.1). Screen-x/screen-y are
  // approximated by the triangle UV tangent frame scaled by the primary ray
  // cone; zero means no differential is available for this hit.
  float3 dPdx;
  float3 dPdy;
  float dudx;
  float dudy;
  float dvdx;
  float dvdy;
  // O3b geometric tangents (design/29 §3.1): object-space dP/du and dP/dv,
  // zero when the hit has no UV parameterization.
  float3 dPdu;
  float3 dPdv;
  // O4 ray-type bit mask (OSL `raytype`). The transport sets the camera bit on
  // primary rays; every secondary path has no bit set yet, so `raytype("camera")`
  // is false there and other names remain emitter refusals.
  uint raytype;
  // O2 named-space projections: world→object and world→camera affine rows in
  // `Mat3x4` layout (row j maps output coordinate j, `w` is the translation).
  // Analytic shapes carry identity object rows; `world_to_camera` is the
  // camera view map.
  float4 w2o0;
  float4 w2o1;
  float4 w2o2;
  float4 w2c0;
  float4 w2c1;
  float4 w2c2;
};

// The probe itself packs the hit as 56 field lanes (`kOslHitFloats` in
// device.mm) and writes them one by one, so this is the by-value struct layout
// the transport and the generated entry share, not a memcpy image of that
// pack: `float3` is 16 B in MSL, so the six trailing float4 rows land at 176.
static_assert(sizeof(OslHit) == 272, "OslHit layout");

struct OslSurface {
  uint mask;          // OslSurfaceSlot bits; unset slots keep the material
  float3 albedo;
  float roughness;
  float3 f0;          // RGB dielectric F0; the transport reduces it to luma
  float transmission;
  float3 emission_color;
  float emission_weight;
};

// Stage B closure packet (docs/design/29 §5.2). The generated program declares
// the same layout; `osl_closure_smoke` pins both sides to the shared
// tetopath/osl_closure.h sizes (48-byte slot, 400-byte packet).
struct OslClosureSlot {
  uint type;
  uint flags;
  float weight;
  uint pad;
  float4 a;
  float4 b;
};

struct OslClosurePacket {
  uint count;
  uint overflow;
  uint pad[2];
  OslClosureSlot slots[8];
};

// Stage B packet -> transport terms. Emission adds radiance, thin-wall
// transmission multiplies the throughput and continues straight, a diffuse
// lobe is the summed Lambert albedo (B2b2b), a single isotropic ggx
// microfacet reflection is a GGX conductor with F0 from the Fresnel term
// (B2b2c), a delta-flagged microfacet is a perfect mirror with a Schlick
// Fresnel weight (B2b3), a delta-flagged transmission is Snell refraction with
// the Fresnel transmission weight (B2b4), a sheen slot is the fixed additive
// grazing layer (B2b5), and holdout adds nothing (a black lobe). A delta
// mirror and delta refraction with the same ior are the two
// halves of one dielectric interface, so they are sampled as a Fresnel branch.
// Any other type/flag is unsupported and must not be silently approximated.
// Finite diffuse/microfacet/sheen lobes are sampled as one pick-one mixture
// (B2b6/B2b8/B2b10): sheen is an additive term, and any number of finite
// microfacet slots contributes its own BRDF and density. With a scalar F0 and
// one microfacet the packet reduces to the fixed `Specular` model (B2b7). The
// remaining sampled mixtures (a finite and a delta lobe, or a sampled lobe with
// thin-wall transmission) still need per-lobe sampling and are reported as
// unsupported. A diffuse+sheen or metal+sheen packet is not a mixture: the
// fixed path has that layered form.
struct OslClosureTerms {
  float3 emission;
  float3 transmission;
  float3 diffuse;
  float3 microfacet;          // F0 (weight * tint * Fresnel(eta))
  float microfacet_roughness;  // perceptual roughness = sqrt(ggx alpha)
  // B2b5: the fixed path has one additive sheen layer with a single
  // perceptual roughness. Additive sheen slots with the same roughness sum
  // their colours; a second roughness needs per-lobe sampling.
  float3 sheen;
  float sheen_roughness;
  bool has_sheen;
  // A delta mirror accumulates two sums so several additive mirrors stay
  // exact under the linear Schlick form: sum(tint) and sum(tint * f0).
  float3 delta_reflection_tint;
  float3 delta_reflection_f0;
  float delta_reflection_eta;  // ior of the first mirror, for the pair
  bool delta_reflection_eta_mixed;
  // A delta transmission (`refraction`) is the Fresnel transmission half of
  // the interface. Additive slots with one ior sum their tints.
  float3 delta_refraction_tint;
  float delta_refraction_eta;
  bool delta_refraction_eta_mixed;
  bool has_diffuse;
  bool has_transmission;
  bool has_microfacet;
  bool has_delta_reflection;
  bool has_delta_refraction;
  uint microfacet_count;
  // B2b10: each finite microfacet keeps its own F0 and perceptual roughness so
  // several slots can be sampled as one pick-one mixture. The packet holds at
  // most eight slots, so eight entries are enough. The summed `microfacet`
  // fields above stay for the single-lobe, B2b7 and B2b8 paths.
  float3 microfacet_lobe_f0[8];
  float microfacet_lobe_roughness[8];
  // B2b13: an anisotropic ggx keeps its two distribution alphas and the
  // tangent azimuth the emitter encoded in `a.w` (radians, measured in the
  // hit's UV frame, or the Duff frame when the hit has no UV tangent).
  float microfacet_lobe_ax[8];
  float microfacet_lobe_ay[8];
  float microfacet_lobe_angle[8];
  uint anisotropic_count;
  // B2b14: a transmissive microfacet (`microfacet(..., refract=1)`, and the
  // transmission half of refract=2) is a rough dielectric lobe. It keeps the
  // slot tint, the ior and its ggx alphas/tangent; the transport turns it into
  // the finite-lobe estimator's transmission branch.
  float3 trans_lobe_tint[8];
  float trans_lobe_eta[8];
  float trans_lobe_ax[8];
  float trans_lobe_ay[8];
  float trans_lobe_angle[8];
  uint transmissive_count;
  bool has_transmission_lobe;
  uint failure;  // 0 = ok; otherwise the closure_status reason code
  bool overflow;
};

// Closure status reason codes shared with device.mm. They are one byte in
// `closure_status`, so a new lobe failure must extend this table.
//   1 dropped lobe (packet overflow)
//   2 unsupported type/flag
//   3 mixture of sampled lobes (needs per-lobe sampling)
//   4 reserved (anisotropic ggx is sampled since B2b13)
//   5 zero-alpha microfacet without the delta flag (use reflection())
//   6 reserved (transmissive microfacet is sampled since B2b14)
//   7 invalid ior (negative microfacet, non-positive refraction)
//   8 reserved
//   9 inconsistent delta ior (mirror/refraction pair or several refractions)

// True when all three components are equal within a tolerance. A closure
// microfacet with no colour tint yields a scalar dielectric F0, which the
// fixed `Specular` model can represent; a tinted F0 is coloured and cannot.
inline bool osl_scalar_color(const float3 c) {
  return fabs(c.x - c.y) <= 1e-6f && fabs(c.y - c.z) <= 1e-6f;
}

// B2b14/B2b15: the reflection half of a ggx microfacet and the coat
// (`dielectric_bsdf` reflection-only) lobe. The fixed path stores a
// perceptual roughness and squares it, so invert that square. An anisotropic
// slot (`xalpha != yalpha`) also keeps its alphas and tangent azimuth; an
// isotropic one still maps onto the fixed metal path bit-for-bit because the
// transport only takes the aniso sampler when the two alphas differ.
inline void osl_add_reflection_lobe(thread OslClosureTerms &terms,
                                    const float3 color, const float xalpha,
                                    const float yalpha, const float eta,
                                    const float angle) {
  const float r = (eta - 1.0f) / (eta + 1.0f);
  const float3 f0 = color * (r * r);
  terms.microfacet += f0;
  terms.microfacet_roughness = sqrt(max(xalpha, yalpha));
  terms.has_microfacet = true;
  if (terms.microfacet_count < 8u) {
    terms.microfacet_lobe_f0[terms.microfacet_count] = f0;
    terms.microfacet_lobe_roughness[terms.microfacet_count] =
        sqrt(max(xalpha, yalpha));
    terms.microfacet_lobe_ax[terms.microfacet_count] = xalpha;
    terms.microfacet_lobe_ay[terms.microfacet_count] = yalpha;
    terms.microfacet_lobe_angle[terms.microfacet_count] = angle;
    if (xalpha != yalpha) terms.anisotropic_count += 1u;
  }
  terms.microfacet_count += 1u;
}

// B2b14: the transmission half of a ggx microfacet. OSL weights it by
// `1 - Fresnel` at the sampled micro-normal; the transport samples it as a
// continuous lower-hemisphere branch of the finite-lobe estimator.
inline void osl_add_transmission_lobe(thread OslClosureTerms &terms,
                                      const float3 color, const float xalpha,
                                      const float yalpha, const float eta,
                                      const float angle) {
  if (terms.transmissive_count < 8u) {
    terms.trans_lobe_tint[terms.transmissive_count] = color;
    terms.trans_lobe_eta[terms.transmissive_count] = eta;
    terms.trans_lobe_ax[terms.transmissive_count] = xalpha;
    terms.trans_lobe_ay[terms.transmissive_count] = yalpha;
    terms.trans_lobe_angle[terms.transmissive_count] = angle;
  }
  terms.transmissive_count += 1u;
  terms.has_transmission_lobe = true;
}

inline OslClosureTerms integrate_osl_closure(
    device const OslClosurePacket &packet) {
  OslClosureTerms terms;
  terms.emission = float3(0.0f);
  terms.transmission = float3(0.0f);
  terms.diffuse = float3(0.0f);
  terms.microfacet = float3(0.0f);
  terms.microfacet_roughness = 0.0f;
  terms.sheen = float3(0.0f);
  terms.sheen_roughness = 0.0f;
  terms.has_sheen = false;
  terms.delta_reflection_tint = float3(0.0f);
  terms.delta_reflection_f0 = float3(0.0f);
  terms.delta_reflection_eta = 0.0f;
  terms.delta_reflection_eta_mixed = false;
  terms.delta_refraction_tint = float3(0.0f);
  terms.delta_refraction_eta = 0.0f;
  terms.delta_refraction_eta_mixed = false;
  terms.has_diffuse = false;
  terms.has_transmission = false;
  terms.has_microfacet = false;
  terms.has_delta_reflection = false;
  terms.has_delta_refraction = false;
  terms.microfacet_count = 0u;
  for (uint i = 0; i < 8u; ++i) {
    terms.microfacet_lobe_f0[i] = float3(0.0f);
    terms.microfacet_lobe_roughness[i] = 0.0f;
    terms.microfacet_lobe_ax[i] = 0.0f;
    terms.microfacet_lobe_ay[i] = 0.0f;
    terms.microfacet_lobe_angle[i] = 0.0f;
  }
  terms.anisotropic_count = 0u;
  terms.transmissive_count = 0u;
  terms.has_transmission_lobe = false;
  for (uint i = 0; i < 8u; ++i) {
    terms.trans_lobe_tint[i] = float3(0.0f);
    terms.trans_lobe_eta[i] = 0.0f;
    terms.trans_lobe_ax[i] = 0.0f;
    terms.trans_lobe_ay[i] = 0.0f;
    terms.trans_lobe_angle[i] = 0.0f;
  }
  terms.failure = 0u;
  terms.overflow = packet.overflow != 0u;
  // B2b17: `packet.count` is per lane. A closure program may emit a different
  // number of slots per hit (a data-dependent branch), so each lane iterates
  // only its own count and the SIMD hardware masks the inactive lanes. A
  // group-wide count would leak a neighbour's lobes into a single-lobe lane.
  // Clamp to the packet cap so a corrupt header cannot read past the array.
  const uint count = min(packet.count, 8u);
  for (uint i = 0; i < count; ++i) {
    device const OslClosureSlot &slot = packet.slots[i];
    const float3 color = slot.weight * slot.a.xyz;
    if (slot.type == 0u) {  // diffuse (Oren-Nayar is refused by the plan)
      if ((slot.flags & 4u) != 0u) {
        terms.failure = 2u;
      } else {
        // Additive diffuse lobes share the cosine density, so the mixture is
        // Lambert with the summed albedo. `b.x` (roughness) does not affect
        // the classic Lambert lobe.
        terms.diffuse += color;
        terms.has_diffuse = true;
      }
    } else if (slot.type == 1u) {  // microfacet, ggx (B2b2c/B2b3/B2b13/B2b14)
      // b = (xalpha, yalpha, eta, refract). `refract` selects the lobe set:
      // 0 reflection only, 1 transmission only, 2 both. The fixed path is an
      // isotropic scalar-roughness GGX conductor, so only a single isotropic,
      // reflection-only lobe maps onto it exactly; every other case joins the
      // finite-lobe estimator (reflection) or its B2b14 transmission branch.
      const float xalpha = slot.b.x;
      const float yalpha = slot.b.y;
      const float eta = slot.b.z;
      const float refract = slot.b.w;
      const bool delta = (slot.flags & 2u) != 0u;
      const bool wants_reflection = refract == 0.0f || refract == 2.0f;
      const bool wants_transmission = refract == 1.0f || refract == 2.0f;
      if (delta && refract != 0.0f) {
        // `reflection()` is the delta mirror; a delta flag on a transmissive
        // microfacet is not a construct the emitter produces.
        terms.failure = 2u;
      } else if (!(refract == 0.0f || refract == 1.0f || refract == 2.0f)) {
        terms.failure = 2u;
      } else if (delta) {
        // B2b3: `reflection()` is a delta mirror. Its weight is the Schlick
        // Fresnel reflectance, so accumulate the two linear sums the
        // transport needs and keep alpha out of it. OSL defines
        // `reflection(N)` as `reflection(N, 0)`, the ignore-fresnel mirror,
        // so eta == 0 is a perfect reflector (f0 = 1) exactly as
        // `fresnel_dielectric` special-cases it.
        if (eta < 0.0f) {
          terms.failure = 7u;
        } else {
          const float r = (eta - 1.0f) / (eta + 1.0f);
          const float f0 = eta == 0.0f ? 1.0f : r * r;
          if (!terms.has_delta_reflection) {
            terms.delta_reflection_eta = eta;
          } else if (terms.delta_reflection_eta != eta) {
            terms.delta_reflection_eta_mixed = true;
          }
          terms.delta_reflection_tint += color;
          terms.delta_reflection_f0 += color * f0;
          terms.has_delta_reflection = true;
        }
      } else if (!(eta > 0.0f)) {
        terms.failure = 7u;
      } else if (!(xalpha > 0.0f) || !(yalpha > 0.0f)) {
        // A zero-alpha microfacet is degenerate. `reflection()` is the
        // supported delta mirror, so refuse this rather than guess.
        terms.failure = 5u;
      } else {
        // OSL's ggx alpha is the distribution alpha; the fixed path stores a
        // perceptual roughness and squares it, so invert that square. The
        // dielectric Fresnel F0 becomes the conductor F0. B2b13: an
        // anisotropic reflection keeps its alphas and tangent azimuth.
        // B2b14: `refract` 1/2 adds the rough dielectric transmission lobe.
        const float angle = slot.a.w;
        if (wants_reflection)
          osl_add_reflection_lobe(terms, color, xalpha, yalpha, eta, angle);
        if (wants_transmission)
          osl_add_transmission_lobe(terms, color, xalpha, yalpha, eta, angle);
      }
    } else if (slot.type == 3u) {  // emission
      terms.emission += color;
    } else if (slot.type == 6u) {  // holdout
      // A holdout is the black term. Its weight does not transmit light.
    } else if (slot.type == 2u) {  // transmission
      const bool delta = (slot.flags & 2u) != 0u;
      const bool thin = (slot.flags & 1u) != 0u;
      if (delta) {
        // B2b4: a delta transmission is `refraction`, the Fresnel
        // transmission half of the interface. It needs Snell/TIR and a
        // positive ior; the thin-wall flag is a different lobe.
        const float eta = slot.b.z;
        if (thin) {
          terms.failure = 2u;
        } else if (!(eta > 0.0f)) {
          terms.failure = 7u;
        } else {
          if (!terms.has_delta_refraction) {
            terms.delta_refraction_eta = eta;
          } else if (terms.delta_refraction_eta != eta) {
            terms.delta_refraction_eta_mixed = true;
          }
          terms.delta_refraction_tint += color;
          terms.has_delta_refraction = true;
        }
      } else {
        terms.transmission += color;
        terms.has_transmission = true;
      }
    } else if (slot.type == 4u) {  // sheen (B2b5)
      // `sheen_bsdf(N, albedo, roughness)` is an additive grazing layer in
      // the fixed path. The fixed layer has one roughness, so a second sheen
      // slot with a different roughness is a mixture that needs per-lobe
      // sampling. The material parser clamps roughness to [0, 1]; do the same
      // here so the closure and a fixed material agree.
      const float rough = clamp(slot.b.x, 0.0f, 1.0f);
      if (terms.has_sheen && terms.sheen_roughness != rough) {
        terms.failure = 3u;
      } else {
        terms.sheen += color;
        terms.sheen_roughness = rough;
        terms.has_sheen = true;
      }
    } else if (slot.type == 5u) {  // coat (B2b15)
      // `dielectric_bsdf(N, U, reflection_tint, 0, rx, ry, ior, "ggx")` is a
      // reflection-only dielectric GGX lobe. `b = (xalpha, yalpha, ior, 0)`
      // already holds the distribution alphas, so it is the same finite
      // reflection lobe as a `refract == 0` microfacet: Schlick Fresnel with
      // `F0 = tint * schlick_f0(ior)`, isotropic or B2b13 anisotropic.
      const float xalpha = slot.b.x;
      const float yalpha = slot.b.y;
      const float eta = slot.b.z;
      if (!(eta > 0.0f)) {
        terms.failure = 7u;
      } else if (!(xalpha > 0.0f) || !(yalpha > 0.0f)) {
        terms.failure = 5u;
      } else {
        osl_add_reflection_lobe(terms, color, xalpha, yalpha, eta, slot.a.w);
      }
    } else {
      terms.failure = 2u;
    }
  }
  // Additive delta mirrors share the mirror direction, so they sum exactly
  // and are not a mixture. A delta mirror plus a delta refraction with the
  // same ior is one dielectric interface and is sampled as a Fresnel branch,
  // not a mixture. Finite diffuse/microfacet/sheen lobes are sampled as one
  // pick-one mixture (B2b6/B2b8/B2b10): sheen is additive and needs no
  // strategy, and any number of finite microfacet slots is a summed BRDF over
  // a summed density. With a scalar F0 and one microfacet the packet instead
  // maps exactly onto the fixed `Specular` model (B2b7), which keeps its
  // bit-identical control. B2b11 mixes thin-wall transmission with the finite
  // lobes as one discrete/continuous pick-one estimator, and B2b12 does the
  // same for delta reflection/refraction. B2b18 lets the thin-wall
  // pass-through and a delta branch coexist, splitting the non-continuous
  // probability between them. B2b14 makes a rough transmissive microfacet a
  // finite lobe with its own lower-hemisphere branch. Sheen alone has no
  // sampling density, so thin-wall/delta/rough-transmission + sheen-only stays
  // refused. Thin-wall mixed with a rough transmissive microfacet is two
  // transmission strategies and is refused too.
  const bool discrete =
      terms.has_delta_reflection || terms.has_delta_refraction;
  const bool mixed =
      (terms.has_transmission && terms.has_transmission_lobe) ||
      ((terms.has_transmission || terms.has_transmission_lobe || discrete) &&
       terms.has_sheen && !terms.has_diffuse && !terms.has_microfacet);
  if (mixed && terms.failure == 0u) terms.failure = 3u;
  // The dielectric pair needs one shared ior: Fresnel decides the reflect vs
  // refract branch. Several refractions with different iors are not one
  // interface either.
  if (terms.failure == 0u &&
      (terms.delta_refraction_eta_mixed ||
       (terms.has_delta_reflection && terms.has_delta_refraction &&
        (terms.delta_reflection_eta_mixed ||
         terms.delta_reflection_eta != terms.delta_refraction_eta))))
    terms.failure = 9u;
  return terms;
}

// Uniform visible-function signature shared by every compiled surface program.
// `params` points at that material's `constant` block in `osl_params`.
typedef OslSurface (*OslShadeFn)(constant void *, OslHit);

inline float3 normalize_or(float3 v, float3 fallback) {
  const float len2 = dot(v, v);
  return len2 > 1e-16f ? v * rsqrt(len2) : fallback;
}

// One pre-order operation in a flattened ShaderTree program. Group begin/end
// ops carry the group's blend/opacity/mask and optional leaf; layer ops carry
// one effect. `jump` is the absolute index of the matching end for a begin op.
// Host and MSL must agree on the 64-byte layout.
struct LayerOp {
  int kind;        // 0 = group begin, 1 = group end, 2 = layer
  int effect;      // LayerEffect (0 diffuseColor, 1 roughness, 2 specular)
  int blend;       // LayerBlend (0 normal, 1 multiply, 2 add, 3 screen)
  int mask;        // texture buffer index or -1
  int texture;     // effect texture index or -1
  int jump;        // begin: absolute matching end; otherwise -1
  int has_effect;  // group may carry an effect too
  int has_value;   // reserved (the host bakes the default scalar)
  float opacity;   // 0..1 node opacity
  float value;     // scalar fallback for roughness/specular
  int pad0;
  int pad1;
  float4 color;    // diffuseColor fallback rgb
};

// O4 consolidated resource argument buffer (docs/design/29 §5.5). Metal caps
// direct buffer arguments at 31 (indices 0..30), and the fixed transport set
// already uses every slot; the per-hit OSL param block, visible-function table,
// and per-program texture tables therefore travel together with the layer
// program instead of taking more bindings. Host and MSL must agree on the
// member ids and order.
//
// A textured program's nested table is a separate argument buffer pointed to
// by `textures[program]`; untextured programs may carry a null pointer because
// their link wrapper ignores it. Every table has the same closed shape, so the
// emitter and transport share one `OslTextureTable` layout.
struct OslTextureTable {
  array<texture2d<float>, TETOPATH_MAX_OSL_TEXTURES> tex2d [[id(0)]];
  array<texture3d<float>, TETOPATH_MAX_OSL_TEXTURES> tex3d [[id(8)]];
};

// O2 `printf` debug ring. Shader `printf` never writes stdout: the generated
// entry appends a record with its compile-time site id and raw scalar slots
// (float bits via `as_type<uint>`, ints as `uint`), and the host formats the
// line from the emitter's site metadata. Bounded, with an explicit overflow
// count; a full ring never grows or blocks. The emitter emits the same struct
// into every hit-role artifact.
struct OslPrintRecord {
  uint site;
  uint count;
  uint reserved[2];
  uint values[TETOPATH_OSL_PRINT_MAX_ARGS];
};

struct OslPrintRing {
  atomic_uint head;
  atomic_uint overflow;
  uint reserved[2];
  OslPrintRecord records[TETOPATH_OSL_PRINT_RING_CAPACITY];
};

// S1b vote observation (docs/design/43 §4): the same 8-byte integer record the
// portable core uses, so the host can fold the ring without a conversion.
struct LightVoteObs {
  uint light;
  uint qlum;  // observed contribution luminance * 1024
};

struct OslResources {
  device const LayerOp *layer_ops [[id(0)]];
  constant uchar *params [[id(1)]];
  visible_function_table<OslSurface(
      constant void *, OslHit, constant OslTextureTable *,
      device OslPrintRing *)> programs [[id(2)]];
  array<constant OslTextureTable *, TETOPATH_MAX_OSL_PROGRAMS> textures
      [[id(3)]];
  // Stage B closure role (docs/design/29 §5.5): the surface and closure ABIs
  // differ, so each role owns a visible-function table. `shader.z` selects the
  // role. `closure_packets` is one 400-byte scratch packet per transport
  // thread (pixel); `closure_status` is a host-read diagnostic word that turns
  // a dropped or unsupported lobe into a named render error instead of a
  // silently simplified image. Ids jump to 67: Metal reserves 4..66 of an
  // argument buffer for the pipeline's own visible-function-table handles and
  // rejects a user member there. Id 70 is the shared `printf` debug ring.
  visible_function_table<void(
      constant void *, OslHit, device OslClosurePacket *,
      constant OslTextureTable *, device OslPrintRing *)> closures [[id(67)]];
  device OslClosurePacket *closure_packets [[id(68)]];
  device uint *closure_status [[id(69)]];
  device OslPrintRing *print_ring [[id(70)]];
  // S1b per-light importance votes (docs/design/43 §4). The direct binding
  // table is full, so the vote state rides this consolidated argument buffer.
  // `light_vote_obs` is an append-only ring of observed NEE contributions and
  // `light_vote_cursor` is its atomic count; `Frame.sdf.y` carries the ring
  // capacity (0 = uniform sampling, so the branch is host-selected and small
  // scenes stay bit-identical).
  device LightVoteObs *light_vote_obs [[id(71)]];
  device atomic_uint *light_vote_cursor [[id(72)]];
};

struct Node {
  packed_float3 lo;  // xyz bounds
  packed_float3 hi;  // xyz bounds
  int left;          // internal: left child (right = left + 1); -1 = leaf
  // Leaf: low 24 bits = first triangle, high 8 bits = count. Internal: 0.
  uint start_count;
};

inline int node_tri_start(const Node nd) { return int(nd.start_count & 0xFFFFFFu); }
inline int node_tri_count(const Node nd) { return int(nd.start_count >> 24); }

struct MeshRef {
  int root;
  int smooth_shading;  // Phase B2a flag (0/1)
  int material;        // mesh material slot, for the shadow-ray gate
  int pad2;
  float4 i0, i1, i2;  // world -> object affine rows
};

// Analytic lighting-lab light (must match GFrame::GLight in device.mm).
struct Light {
  float4 position_range;    // xyz position, w range (0 = unbounded)
  float4 direction_type;    // xyz travel direction, w type
  float4 color_intensity;   // rgb color, w intensity
  float4 right_samples;     // xyz right axis, w shadow samples
  float4 up_softness;       // xyz up axis, w shadow softness
  float4 size_cone;         // x sizeX, y sizeY, z cone radians, w penumbra
  float4 weights_bias;      // x diffuse, y specular, z bias, w reserved
  float4 two_sided;         // x two-sided, y bounce card, z reserved, w reserved
  float4 sample;            // x CDF upper bound, y area, z triangle index, w kind
};

// One flattened environment per ray class (docs/design/62 §4). The kernel
// selects by aspect index; the four records are always bound so the default
// plan has one code path. `sky.w` carries intensity for advanced records; a
// basic record has intensity pre-folded into `sky`/`ground` by the host to
// preserve the historical float sequence exactly.
struct EnvRecord {
  float4 sky;         // rgb radiance; advanced: raw sky (4-color horizon), w intensity
  float4 ground;      // rgb radiance; basic: pre-folded ground (4-color horizon)
  float4 tint;        // rgb tint, w rotation radians
  float4 horizon;     // rgb horizon color, w has_horizon
  float4 background;  // rgb background color, w background intensity
  int4 advance;       // x advanced, y image index, z procedural, w background visible
  int4 flags;         // x selected, y emits, z four_color, w reserved
  float4 zenith;      // 4-color: rgb zenith, w sky exponent
  float4 nadir;       // 4-color: rgb nadir, w ground exponent
};

struct Frame {
  float4 cam_pos, cam_fwd, cam_right, cam_up;
  float4 sun_dir;    // xyz unit vector toward the light
  float4 sun_color;  // rgb color, w intensity
  float4 sky;        // rgb color, w intensity
  float4 ground;     // rgb color
  float half_h;      // tan(fov/2)
  float aspect;
  float focus_dist;
  float focal_len_mm;
  float fstop;
  float gi_clamp_value;
  uint aov_mask;  // bit 0 normal, 1 depth, 2 material, 3 albedo
  int image_count;
  int width, height, bounces;
  int has_sphere, sphere_count, plane_count, tri_count;
  int node_count, order_count, mesh_count, pass_index;
  // `gi_clamp` is a bit field: bit 0 clamps indirect radiance, bit 1 enables
  // ray-cone image filtering, bit 2 means no mesh material can pass a shadow
  // ray (a visibility query may then use any-hit). Packing the opt-in
  // switches here avoids widening the Frame for host-only state.
  int spp_per_pass, material_count, texture_count, gi_clamp;
  int traversal;    // 0 = software BVH, 1 = hardware acceleration structure
  float2 inv_res;   // 1/width, 1/height (removes two divisions per sample)
  ulong sample_offset;  // first global sample-stream index (fills the pad)
  float4 adaptive;  // x enable, y strength, z min samples, w direct mode
  float4 lens;      // x aperture aspect, y blades, z rotation rad, w roundedness
  float4 camera2;   // x ortho, y ortho width, z shift x, w shift y
  float4 camera3;   // x lens distortion, y near clip, z far clip, w pixel aspect
  float4 camera4;   // x optical vignette distance (m), y scale, z Seidel
                    // flag, w perspective shift y
  // C3e Seidel set (design 25 §6e): x spherical, y coma, z astigmatism,
  // w field curvature. Gated by `camera4.z`; all zero is an exact no-op.
  float4 camera5;
  // Lighting lab. `env0` = (light_count, indirect_emits, selected_mask,
  // emit_mask). The per-aspect records live in the EnvRecord buffer; the
  // retired env1..env5 lanes stay reserved.
  int4 env0;
  float4 env1;      // reserved (was rotation radians, tint)
  float4 env2;      // reserved (was background/procedural/horizon)
  float4 env3;      // reserved (was horizon color)
  float4 env4;      // reserved (was ground color)
  float4 env5;      // reserved (was independent background color)
  // LT1 path budget (docs/design/58 §1). Budgets -1 inherit f.bounces.
  int4 budgets;     // x diffuse, y glossy, z specular, w reserved
  float4 transport; // x RR power, y volume-light NEE gate, z sun shadows,
                    // w firefly clamp (0 = off, design/14 §5)
  // M0 procedural SDF count (docs/design/29 §6.4). The records live at binding
  // 28; a zero count keeps every existing image bit-identical.
  int4 sdf;         // x count, yzw reserved
  // C3f bokeh shaping (design 25 §6). x aperture edge softness, y central
  // obstruction radius fraction; zw reserved. Appended so earlier offsets
  // stay stable.
  float4 lens2;
  // Realistic lens (design 25 §6g). `lens_surf` carries the prescription in
  // film→object trace order (front vertex first): x radius mm (0 = plane),
  // y vertex distance from the front vertex (mm), z index after the surface,
  // w clear-aperture radius (mm). `lens_meta` x = surface count, y = stop
  // index, z = active, w = pinhole. `lens_meta2` x = front vertex → film
  // (mm), y = film height → stop height, z = launch slope per stop height,
  // w = iris radius (m). `lens_meta3` x/y = film half-width/height (m).
  float4 lens_surf[TETOPATH_MAX_LENS_SURFACES];
  int4 lens_meta;
  float4 lens_meta2;
  float4 lens_meta3;
};

// OV3.5 caustic photon map (docs/design/36). One record per deposited photon.
// The transport gather reads position and flux only; the incoming direction is
// not needed, so the hot record is 32 B. `p.w` carries the dispersion band for
// diagnostics.
struct Photon {
  float4 p;     // xyz receiver position, w band (-1 = none)
  float4 flux;  // rgb spectral power, w unused
};

// Camera-independent map parameters. `v0` packs radius/bucket_count/
// photon_count/max_bounces; `v1` packs the scene-bounds center and the
// directional emission margin. `v2` is the LT2 vote feedback (docs/design/58
// §2): x vote strength (0 = off), y expected aimed-share cap, z vote capacity
// in slots, w reserved. The seed is derived from the batch's first global
// sample index (`Frame.sample_offset + pass_index * spp_per_pass`).
struct CausticParams {
  float4 v0;  // x radius, y bucket count, z photon count, w max bounces
  float4 v1;  // xyz scene center, w directional emission margin
  float4 v2;  // x vote strength, y aimed cap, z vote capacity, w reserved
};

// LT2 vote ring (docs/design/58 §2). The path kernel appends unresolved
// caustic receiver positions; the photon kernel aims parallel beams at them.
// `seq` names the map generation that should consume the vote, so a vote left
// over from an earlier batch is skipped rather than mis-aimed. The record is
// 16-byte aligned (float4), hence 32 B rather than the 24 B a packed C struct
// would take.
struct PhotonVote {
  float4 p;     // xyz voted receiver position, w unused
  uint seq;     // batch generation that may consume this vote
  uint pad0;
  uint pad1;
  uint pad2;
};

// Layout guards: these are the host's compiled expectations. A mismatch here
// means the two struct definitions drifted.
static_assert(sizeof(Sphere) == 32, "Sphere layout");
static_assert(sizeof(Plane) == 16, "Plane layout");
static_assert(sizeof(OslSdf) == 400, "OslSdf layout");
static_assert(sizeof(TriGeom) == 48, "TriGeom layout");
static_assert(sizeof(TriShade) == 128, "TriShade layout");
static_assert(sizeof(Texture) == 160, "Texture layout");
static_assert(sizeof(ImageDesc) == 16, "ImageDesc layout");
static_assert(sizeof(Material) == 224, "Material layout");
static_assert(sizeof(LayerOp) == 64, "LayerOp layout");
static_assert(sizeof(Light) == 144, "Light layout");
static_assert(sizeof(Node) == 32, "Node layout");
static_assert(sizeof(MeshRef) == 64, "MeshRef layout");
static_assert(sizeof(Frame) == 704, "Frame layout");
static_assert(sizeof(Photon) == 32, "Photon layout");
static_assert(sizeof(CausticParams) == 48, "CausticParams layout");
static_assert(sizeof(PhotonVote) == 32, "PhotonVote layout");

// ── deterministic RNG (xoroshiro128+, mirrors tetopath::Rng) ────────────────────

struct Rng {
  ulong s0, s1;
  Rng(ulong seed) {
    s0 = seed;
    s1 = 0x9E3779B97F4A7C15ul;
  }
  inline ulong next() {
    ulong r = rotl(s0 + s1, 31) + s1;
    s1 ^= s0;
    s0 = rotl(s0, 24) ^ s1 ^ (s1 << 27);
    s1 = rotl(s1, 45);
    return r;
  }
  static inline ulong rotl(ulong x, int k) {
    return (x << k) | (x >> (64 - k));
  }
  inline float unit() {
    return float(next() >> 11) * (1.0f / 9007199254740992.0f);
  }
};

// Lens aperture sample in normalized units (x scaled by the anamorphic
// aspect). Mirrors the CPU sampler. The circular historical lens is
// special-cased by the caller so DOF images without shaping stay unchanged.
// C3f adds an opt-in soft rim and a central obstruction; zero defaults keep
// the historical draw order.
static float2 sample_aperture(thread Rng& rng, float aspect, int blades,
                              float rotation, float roundedness, float edge,
                              float obstruction) {
  edge = clamp(edge, 0.0f, 1.0f);
  obstruction = clamp(obstruction, 0.0f, 0.99f);
  if (blades < 3 && (edge > 0.0f || obstruction > 0.0f)) {
    const float c2 = obstruction * obstruction;
    const float span = 1.0f - obstruction;
    for (int attempt = 0; attempt < 64; ++attempt) {
      const float a = rng.unit() * 2.0f * TETOPATH_PI;
      const float u = rng.unit();
      const float r = sqrt(c2 + u * (1.0f - c2));
      if (edge > 0.0f) {
        const float width = edge * span;
        const float t =
            width > 0.0f ? clamp((1.0f - r) / width, 0.0f, 1.0f) : 1.0f;
        const float weight = t * t * (3.0f - 2.0f * t);
        if (rng.unit() > weight) continue;
      }
      return float2(cos(a) * r * aspect, sin(a) * r);
    }
    return float2(0.0f);
  }
  for (int attempt = 0; attempt < 64; ++attempt) {
    float px = rng.unit() * 2.0f - 1.0f;
    float py = rng.unit() * 2.0f - 1.0f;
    float radius = 1.0f;
    if (blades >= 3) {
      float seg = 2.0f * TETOPATH_PI / float(blades);
      float a = fmod(atan2(py, px) - rotation, seg);
      if (a < 0.0f) a += seg;
      float poly = cos(TETOPATH_PI / float(blades)) /
                   cos(a - TETOPATH_PI / float(blades));
      radius = poly + (1.0f - poly) * roundedness;
    }
    float r2 = px * px + py * py;
    if (r2 <= radius * radius) {
      float r = sqrt(r2);
      if (obstruction > 0.0f && r < obstruction) continue;
      if (edge > 0.0f) {
        float radial = radius > 0.0f ? r / radius : 0.0f;
        float t = clamp((1.0f - radial) / edge, 0.0f, 1.0f);
        float weight = t * t * (3.0f - 2.0f * t);
        if (rng.unit() > weight) continue;
      }
      return float2(px * aspect, py);
    }
  }
  return float2(0.0f);
}

// Normalized squared field radius for the Seidel set (design 25 §6e),
// mirroring camera_seidel_field_q2 in plan.h. The image corner is `q2 = 1`
// for any aspect.
static float seidel_field_q2(float u, float v, float aspect) {
  float corner2 = aspect * aspect + 1.0f;
  if (corner2 <= 0.0f) return 0.0f;
  float hx = u * aspect;
  return (hx * hx + v * v) / corner2;
}

// Petzval-like field curvature focus shift, mirroring
// camera_field_curvature_focus in plan.h.
static float field_curvature_focus(float focus_dist, float u, float v,
                                   float aspect, float curvature) {
  if (curvature == 0.0f) return focus_dist;
  float q2 = seidel_field_q2(u, v, aspect);
  return focus_dist * (1.0f - 0.5f * curvature * q2);
}

// Third-order Seidel transverse offset in normalized half-height film units,
// mirroring camera_seidel_offset in plan.h. All zero returns without a square
// root so the historical lens stays bit-identical.
static float2 seidel_offset(float u, float v, float2 ap, float aspect,
                            float spherical, float coma, float astigmatism) {
  float2 d = float2(0.0f);
  if (spherical == 0.0f && coma == 0.0f && astigmatism == 0.0f) return d;
  float rho2 = ap.x * ap.x + ap.y * ap.y;
  if (spherical != 0.0f) {
    d += spherical * rho2 * ap;
  }
  float hx = u * aspect;
  float hy = v;
  float hm = sqrt(hx * hx + hy * hy);
  if (hm <= 1e-12f) return d;
  float ehx = hx / hm, ehy = hy / hm;
  float ephx = -ehy, ephy = ehx;
  float ch = ap.x * ehx + ap.y * ehy;
  float sh = ap.x * ephx + ap.y * ephy;
  float q2 = seidel_field_q2(u, v, aspect);
  if (coma != 0.0f) {
    float q = sqrt(q2);
    float c2 = ch * ch - sh * sh;
    float s2 = 2.0f * ch * sh;
    d += coma * q * float2((2.0f + c2) * ehx + s2 * ephx,
                           (2.0f + c2) * ehy + s2 * ephy);
  }
  if (astigmatism != 0.0f) {
    d += astigmatism * q2 * float2(ch * ehx - sh * ephx,
                                   ch * ehy - sh * ephy);
  }
  return d;
}

// ── Realistic lens trace (design 25 §6g, mirrors plan.h) ───────────────────
// Local coordinates: film at z = 0, +z toward the object; surface vertices
// and signed radii come from the prescription. Every routine keeps the same
// early-out order as the CPU reference so a blocked sample is blocked on both
// transports.
static bool lens_intersect(float z_vertex, float radius_mm, float3 o, float3 d,
                           thread float3 &p, thread float3 &n) {
  if (radius_mm == 0.0f) {  // plane
    if (fabs(d.z) < 1e-15f) return false;
    const float t = (z_vertex - o.z) / d.z;
    if (!(t > 1e-9f)) return false;
    p = o + d * t;
    n = float3(0.0f, 0.0f, -1.0f);
    return true;
  }
  const float R = -radius_mm / 1000.0f;
  const float3 c = float3(0.0f, 0.0f, z_vertex + R);
  const float3 oc = o - c;
  const float b = 2.0f * dot(oc, d);
  const float cc = dot(oc, oc) - R * R;
  const float disc = b * b - 4.0f * cc;
  if (!(disc >= 0.0f)) return false;
  const float sq = sqrt(disc);
  float t = (-b - sq) * 0.5f;
  if (!(t > 1e-9f)) t = (-b + sq) * 0.5f;
  if (!(t > 1e-9f)) return false;
  p = o + d * t;
  n = (p - c) * (1.0f / R);
  if (dot(n, d) > 0.0f) n = -n;
  return true;
}

static bool lens_refract(float3 d, float3 n, float n1, float n2,
                         thread float3 &out) {
  const float cosi = -dot(d, n);
  const float eta = n1 / n2;
  const float k = 1.0f - eta * eta * (1.0f - cosi * cosi);
  if (!(k >= 0.0f)) return false;
  const float s = eta * cosi - sqrt(k);
  out = normalize(d * eta + n * s);
  return true;
}

// Trace only to the stop plane; the fixed-Jacobian solve in the camera block
// calls this three times per sample.
static bool lens_stop_point(constant const Frame &f, float3 film_point,
                            float ux, float uy, thread float2 &hit) {
  float3 d = normalize(float3(ux, uy, 1.0f));
  float3 o = film_point;
  const int stop = f.lens_meta.y;
  for (int i = f.lens_meta.x - 1; i >= stop; --i) {
    const float4 s = f.lens_surf[i];
    const float zv = (f.lens_meta2.x - s.y) / 1000.0f;
    float3 p, n;
    if (!lens_intersect(zv, s.x, o, d, p, n)) return false;
    if (i == stop) {
      hit = float2(p.x, p.y);
      return true;
    }
    const float n_from = s.z;
    const float n_to = (i > 0) ? f.lens_surf[i - 1].z : 1.0f;
    if (!lens_refract(d, n, n_from, n_to, d)) return false;
    o = p;
  }
  return false;
}

// Full film→object trace. Returns false when the sample is blocked by the
// iris or an element clear aperture, which the caller turns into black.
static bool lens_trace(constant const Frame &f, float3 film_point, float ux,
                       float uy, thread float3 &origin, thread float3 &dir) {
  float3 d = normalize(float3(ux, uy, 1.0f));
  float3 o = film_point;
  const int stop = f.lens_meta.y;
  const bool pinhole = f.lens_meta.w != 0;
  const float stop_radius = f.lens_meta2.w;
  for (int i = f.lens_meta.x - 1; i >= 0; --i) {
    const float4 s = f.lens_surf[i];
    const float zv = (f.lens_meta2.x - s.y) / 1000.0f;
    float3 p, n;
    if (!lens_intersect(zv, s.x, o, d, p, n)) return false;
    const float r = length(p.xy);
    if (i == stop) {
      if (!pinhole && r > stop_radius + 1e-9f) return false;
    } else if (s.w > 0.0f && r > s.w * 0.001f + 1e-9f) {
      return false;
    }
    const float n_from = s.z;
    const float n_to = (i > 0) ? f.lens_surf[i - 1].z : 1.0f;
    if (!lens_refract(d, n, n_from, n_to, d)) return false;
    o = p;
  }
  origin = o;
  dir = d;
  return true;
}

// ── intersection ────────────────────────────────────────────────────────────

struct Ray {
  float3 o, d;  // d normalized
};

// OV2 compact live state (docs/design/34 §4 OV2). The hit record keeps only
// what the next shading step cannot cheaply re-derive: the hit distance, the
// barycentrics, the interpolated UV/normals, and the owning slot indices.
// Position, object-space position, and the rounded-edge normal are derived on
// demand instead of being carried (and initialized) on every bounce.
struct Hit {
  int hit;
  int material;
  int mesh;         // mesh index, -1 for analytic shapes
  int tri;          // hit triangle for the UV tangent frame, -1 for analytic
  float t;
  float u, v;       // triangle barycentrics (0 for analytic shapes)
  float2 uv;        // interpolated mesh UV (0,0 for analytic shapes)
  float3 n;
  float3 sn;        // interpolated smooth shading normal (degenerates to n)
};

inline Hit make_hit() {
  Hit h;
  h.hit = 0;
  h.t = 1e30f;
  return h;
}

// OV2: 112 B before the state shrink; positions and crease data are derived.
static_assert(sizeof(Hit) == 80, "Hit layout");

inline float3 hit_point(const Ray r, thread const Hit &h) {
  float3 p = r.o + r.d * h.t;
  // Analytic planes keep the exact on-plane coordinate (checker parity at
  // y = 0). The plane's y is parked in `u` because barycentrics are mesh-only.
  if (h.tri == -2) p.y = h.u;
  return p;
}

// Shared hit filler (defined with the hardware path below; declared here so
// the software BVH leaf loop can use the same record fill).
inline void set_mesh_hit(const Ray r, device const TriGeom *geom,
                         device const TriShade *shade, int ti,
                         int mesh_index, float t, float u, float v,
                         thread Hit &best);

inline void ray_plane(const Ray r, const Plane p, thread Hit &best) {
  if (fabs(r.d.y) < 1e-9f) return;
  float t = (p.y - r.o.y) / r.d.y;
  if (t < 1e-3f || t >= best.t) return;
  best.hit = 1;
  best.t = t;
  best.n = float3(0.0f, r.d.y > 0.0f ? -1.0f : 1.0f, 0.0f);
  best.sn = best.n;
  // tri = -2 marks an analytic plane; `u` carries its exact y coordinate.
  best.u = p.y;
  best.v = 0.0f;
  best.uv = float2(0.0f);
  best.material = p.material;
  best.mesh = -1;
  best.tri = -2;
}

inline void ray_sphere(const Ray r, const Sphere sp, thread Hit &best) {
  float3 oc = r.o - sp.center.xyz;
  float b = dot(oc, r.d);
  float c = dot(oc, oc) - sp.center.w * sp.center.w;
  float disc = b * b - c;
  if (disc < 0.0f) return;
  float sd = sqrt(disc);
  float t = -b - sd;
  if (t < 1e-3f) t = -b + sd;
  if (t < 1e-3f || t >= best.t) return;
  best.hit = 1;
  best.t = t;
  const float3 hp = r.o + r.d * t;
  best.n = normalize(hp - sp.center.xyz);
  best.sn = best.n;
  best.u = 0.0f;
  best.v = 0.0f;
  best.uv = float2(0.0f);
  best.material = sp.material;
  best.mesh = -1;
  best.tri = -1;
}

// M0 Mandelbulb distance estimator (docs/design/29 §6.1). Formula-for-formula
// with mandelbulb_distance() in include/tetopath/osl_sdf.h; the smoke test
// gates the CPU half and gpu_parity gates the image.
inline float sdf_mandelbulb_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 c = (p - s.center_scale.xyz) / scale;
  float3 z = c;
  float dr = 1.0f;
  float zr = length(z);
  const int iterations = clamp(s.meta.x, 1, 64);
  const float power = s.params.x;
  const float bailout = max(s.params.y, 1e-9f);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    if (zr < 1e-12f) break;
    const float theta = acos(clamp(z.z / zr, -1.0f, 1.0f)) * power;
    const float phi = atan2(z.y, z.x) * power;
    const float rp = pow(zr, power - 1.0f) * power;
    dr = rp * dr + 1.0f;
    const float zr_pow = pow(zr, power);
    z = float3(sin(theta) * cos(phi), sin(theta) * sin(phi), cos(theta)) *
            zr_pow +
        c;
    zr = length(z);
  }
  return 0.5f * log(max(zr, 1e-9f)) * zr / dr * scale;
}

// Menger sponge distance estimator: the unit cube cut by the three
// orthogonal square tunnels at every scale. `meta.x` is the recursion depth;
// `julia_c.x` is the fold period (2 is the classic sponge); power and
// bailout are Mandelbulb-only. Mirrors menger_sponge_distance().
inline float sdf_menger_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 local = (p - s.center_scale.xyz) / scale;
  const float3 q = fabs(local) - float3(1.0f);
  const float d_box =
      length(max(q, float3(0.0f))) + min(max(q.x, max(q.y, q.z)), 0.0f);
  float d = d_box;
  // 1.6..2.4 is the hole-free span at the 0.9 step; an unset older plan
  // keeps the classic 2.
  const float period = (s.julia_c.x >= 1.6f && s.julia_c.x <= 2.4f)
                           ? s.julia_c.x
                           : 2.0f;
  const float half_period = period * 0.5f;
  float fold = 1.0f;
  const int iterations = clamp(s.meta.x, 1, 64);
  for (int m = 0; m < iterations; ++m) {
    const float3 scaled = local * fold;
    // GLSL-style mod(x, period) centred on zero, which stays periodic for
    // negative coordinates too; `fmod` would keep the sign instead.
    const float3 a = scaled - period * floor(scaled / period) - float3(half_period);
    fold *= 3.0f;
    const float3 r = fabs(float3(1.0f) - 3.0f * fabs(a));
    const float da = max(r.x, r.y);
    const float db = max(r.y, r.z);
    const float dc = max(r.z, r.x);
    const float c = (min(da, min(db, dc)) - 1.0f) / fold;
    d = max(d, c);
  }
  return d * scale;
}

// Rodrigues rotation about `axis`; a zero axis or angle is the identity.
inline float3 sdf_rotate_axis(const float3 v, const float3 axis,
                              const float angle) {
  const float len = length(axis);
  if (len < 1e-12f || angle == 0.0f) return v;
  const float3 k = axis / len;
  const float c = cos(angle);
  const float s = sin(angle);
  return v * c + cross(k, v) * s + k * (dot(k, v) * (1.0f - c));
}

// Mandelbox distance estimator: box fold, sphere fold, then the
// scale-and-offset step. Mirrors mandelbox_distance() in osl_sdf.h.
inline float sdf_mandelbox_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 c = (p - s.center_scale.xyz) / scale;
  float3 z = c;
  float dr = 1.0f;
  const float fold_scale = s.params2.x;
  const float min_radius = s.params2.y;
  const float fixed_radius = s.params2.z;
  const float limit = s.params3.w > 0.0f ? s.params3.w : 1.0f;
  const float min2 = min_radius * min_radius;
  const float fixed2 = fixed_radius * fixed_radius;
  const int iterations = clamp(s.meta.x, 1, 64);
  for (int i = 0; i < iterations; ++i) {
    z = clamp(z, float3(-limit), float3(limit)) * 2.0f - z;
    const float r2 = dot(z, z);
    if (r2 < min2) {
      const float k = fixed2 / max(min2, 1e-12f);
      z *= k;
      dr *= k;
    } else if (r2 < fixed2) {
      const float k = fixed2 / max(r2, 1e-12f);
      z *= k;
      dr *= k;
    }
    if (s.meta2.y != 0) z = sdf_rotate_axis(z, s.julia_c.xyz, s.julia_c.w);
    z = z * fold_scale + c;
    dr = dr * fabs(fold_scale) + 1.0f;
  }
  return length(z) / max(fabs(dr), 1e-12f) * scale;
}

// The quaternion step variant's pre-power map. Celtic (3) leaves z alone and
// folds the product's real part in the estimator loop.
inline float4 sdf_quat_variant(const float4 z, const int variant) {
  if (variant == 1) return float4(z.w, -z.x, -z.y, -z.z);
  if (variant == 2)
    return float4(fabs(z.w), fabs(z.x), fabs(z.y), fabs(z.z));
  return z;
}

// Quaternion product for the Julia program; layout is (w, x, y, z), matching
// the CPU SdfQuat.
inline float4 sdf_quat_mul(const float4 a, const float4 b) {
  return float4(a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
                a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w);
}

// Quaternion Julia distance estimator (program 2). Mirrors
// quaternion_julia_distance() in osl_sdf.h.
inline float sdf_julia_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 local = (p - s.center_scale.xyz) / scale;
  const float4 c = s.julia_c;
  float4 z = float4(0.0f, local.x, local.y, local.z);
  float dr = 1.0f;
  float zr = length(z);
  const int iterations = clamp(s.meta.x, 1, 64);
  const float bailout = max(s.params.y, 1e-9f);
  const int power = clamp(int(round(s.params.x)), 2, 8);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = float(power) * pow(max(zr, 1e-12f), float(power - 1)) * dr;
    const float4 base = sdf_quat_variant(z, s.meta2.x);
    float4 zn = base;
    for (int k = 1; k < power; ++k) zn = sdf_quat_mul(zn, base);
    if (s.meta2.x == 3) zn.w = fabs(zn.w);
    z = float4(zn.w + c.w, zn.x + c.x, zn.y + c.y, zn.z + c.z);
    zr = length(z);
  }
  const float estimate = 0.5f * log(max(zr, 1e-9f)) * zr / max(dr, 1e-12f);
  return max(0.0f, estimate) * scale;
}

// Quaternion Mandelbrot distance estimator (program 4): c is the query point
// with a fixed w slice; the derivative carries the +1 term. Mirrors
// quaternion_mandelbrot_distance() in osl_sdf.h.
inline float sdf_quaternion_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 local = (p - s.center_scale.xyz) / scale;
  const float4 c = float4(s.julia_c.w, local.x, local.y, local.z);
  float4 z = float4(0.0f, 0.0f, 0.0f, 0.0f);
  float dr = 1.0f;
  float zr = 0.0f;
  const int iterations = clamp(s.meta.x, 1, 64);
  const float bailout = max(s.params.y, 1e-9f);
  const int power = clamp(int(round(s.params.x)), 2, 8);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = float(power) * pow(max(zr, 1e-12f), float(power - 1)) * dr + 1.0f;
    const float4 base = sdf_quat_variant(z, s.meta2.x);
    float4 zn = base;
    for (int k = 1; k < power; ++k) zn = sdf_quat_mul(zn, base);
    if (s.meta2.x == 3) zn.w = fabs(zn.w);
    z = float4(zn.w + c.w, zn.x + c.x, zn.y + c.y, zn.z + c.z);
    zr = length(z);
  }
  const float estimate = 0.5f * log(max(zr, 1e-9f)) * zr / max(dr, 1e-12f);
  return max(0.0f, estimate) * scale;
}

// Triplex power shared by programs 6..9. Mirrors sdf_triplex_pow().
inline float3 sdf_triplex_pow(const float3 z, const float power) {
  const float r = length(z);
  if (r < 1e-12f) return float3(0.0f);
  const float theta = acos(clamp(z.z / r, -1.0f, 1.0f)) * power;
  const float phi = atan2(z.y, z.x) * power;
  const float rp = pow(r, power);
  return float3(sin(theta) * cos(phi), sin(theta) * sin(phi), cos(theta)) * rp;
}

// Mandelbulb Julia distance estimator (program 6): the triplex step with the
// fixed constant c = julia_c.xyz. Mirrors bulb_julia_distance().
inline float sdf_bulb_julia_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 c = s.julia_c.xyz;
  float3 z = (p - s.center_scale.xyz) / scale;
  const float power = s.params.x;
  float dr = 1.0f;
  float zr = length(z);
  const int iterations = clamp(s.meta.x, 1, 64);
  const float bailout = max(s.params.y, 1e-9f);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    if (zr < 1e-12f) break;
    dr = pow(zr, power - 1.0f) * power * dr;
    z = sdf_triplex_pow(z, power) + c;
    zr = length(z);
  }
  const float estimate = 0.5f * log(max(zr, 1e-9f)) * zr / max(dr, 1e-12f);
  return max(0.0f, estimate) * scale;
}

// Triplex Burning Ship distance estimator (program 7): absolute value before
// the triplex step, c = the query point. Mirrors burning_ship_distance().
inline float sdf_burning_ship_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 c = (p - s.center_scale.xyz) / scale;
  float3 z = float3(0.0f);
  const float power = s.params.x;
  float dr = 1.0f;
  float zr = 0.0f;
  const int iterations = clamp(s.meta.x, 1, 64);
  const float bailout = max(s.params.y, 1e-9f);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = pow(max(zr, 1e-12f), power - 1.0f) * power * dr + 1.0f;
    const float3 a = fabs(z);
    z = sdf_triplex_pow(a, power) + c;
    zr = length(z);
  }
  const float estimate = 0.5f * log(max(zr, 1e-9f)) * zr / max(dr, 1e-12f);
  return max(0.0f, estimate) * scale;
}

// Triplex Mandelbar (Tricorn) distance estimator (program 8): conjugate the
// y and z parts before the triplex step. Mirrors mandelbar_distance().
inline float sdf_mandelbar_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 c = (p - s.center_scale.xyz) / scale;
  float3 z = float3(0.0f);
  const float power = s.params.x;
  float dr = 1.0f;
  float zr = 0.0f;
  const int iterations = clamp(s.meta.x, 1, 64);
  const float bailout = max(s.params.y, 1e-9f);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = pow(max(zr, 1e-12f), power - 1.0f) * power * dr + 1.0f;
    z = sdf_triplex_pow(float3(z.x, -z.y, -z.z), power) + c;
    zr = length(z);
  }
  const float estimate = 0.5f * log(max(zr, 1e-9f)) * zr / max(dr, 1e-12f);
  return max(0.0f, estimate) * scale;
}

// Triplex Celtic distance estimator (program 9): absolute value of the
// power's x component before adding c. Mirrors celtic_distance().
inline float sdf_celtic_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 c = (p - s.center_scale.xyz) / scale;
  float3 z = float3(0.0f);
  const float power = s.params.x;
  float dr = 1.0f;
  float zr = 0.0f;
  const int iterations = clamp(s.meta.x, 1, 64);
  const float bailout = max(s.params.y, 1e-9f);
  for (int i = 0; i < iterations && zr < bailout; ++i) {
    dr = pow(max(zr, 1e-12f), power - 1.0f) * power * dr + 1.0f;
    float3 zn = sdf_triplex_pow(z, power);
    zn.x = fabs(zn.x);
    z = zn + c;
    zr = length(z);
  }
  const float estimate = 0.5f * log(max(zr, 1e-9f)) * zr / max(dr, 1e-12f);
  return max(0.0f, estimate) * scale;
}

// Bicomplex Mandelbrot distance estimator (program 10): k^2 = +1 in the
// bicomplex algebra, and the second imaginary part is the fixed slice w.
// Mirrors bicomplex_distance().
inline float sdf_bicomplex_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 local = (p - s.center_scale.xyz) / scale;
  const float x = local.x;
  const float y = local.y;
  const float z = local.z;
  const float w = s.julia_c.w;
  float a = 0.0f, b = 0.0f, c = 0.0f, d = 0.0f;
  float dr = 1.0f;
  float r = 0.0f;
  const int iterations = clamp(s.meta.x, 1, 64);
  const float bailout = max(s.params.y, 1e-9f);
  for (int i = 0; i < iterations && r < bailout; ++i) {
    dr = 2.0f * r * dr + 1.0f;
    const float a2 = a * a - b * b - c * c + d * d;
    const float b2 = 2.0f * a * b - 2.0f * c * d;
    const float c2 = 2.0f * a * c - 2.0f * b * d;
    const float d2 = 2.0f * a * d + 2.0f * b * c;
    a = a2 + x;
    b = b2 + y;
    c = c2 + z;
    d = d2 + w;
    r = sqrt(a * a + b * b + c * c + d * d);
  }
  const float estimate = 0.5f * log(max(r, 1e-9f)) * r / max(dr, 1e-12f);
  return max(0.0f, estimate) * scale;
}

// Bicomplex Julia distance estimator (program 16): the bicomplex square with
// a fixed c = julia_c, starting from (x, y, z, slice). The slice rides
// `params2.z` (the Fixed Radius slot, which the program does not otherwise
// use). The constant does not move, so there is no Mandelbrot +1 term.
// Mirrors bicomplex_julia_distance().
inline float sdf_bicomplex_julia_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 local = (p - s.center_scale.xyz) / scale;
  float a = local.x;
  float b = local.y;
  float c = local.z;
  float d = isfinite(s.params2.z) ? s.params2.z : 0.0f;
  const float ca = s.julia_c.x;
  const float cb = s.julia_c.y;
  const float cc = s.julia_c.z;
  const float cd = s.julia_c.w;
  float dr = 1.0f;
  float r = sqrt(a * a + b * b + c * c + d * d);
  const int iterations = clamp(s.meta.x, 1, 64);
  const float bailout = max(s.params.y, 1e-9f);
  for (int i = 0; i < iterations && r < bailout; ++i) {
    if (r < 1e-12f) break;
    dr = 2.0f * r * dr;
    const float a2 = a * a - b * b - c * c + d * d;
    const float b2 = 2.0f * a * b - 2.0f * c * d;
    const float c2 = 2.0f * a * c - 2.0f * b * d;
    const float d2 = 2.0f * a * d + 2.0f * b * c;
    a = a2 + ca;
    b = b2 + cb;
    c = c2 + cc;
    d = d2 + cd;
    r = sqrt(a * a + b * b + c * c + d * d);
  }
  const float estimate = 0.5f * log(max(r, 1e-9f)) * r / max(dr, 1e-12f);
  return max(0.0f, estimate) * scale;
}

// Sierpinski tetrahedron distance estimator (program 5): the tetrahedral
// mirrors x+y=0, x+z=0 and y+z=0 fold into the chamber nearest (1,1,1), then
// the scale-2 step inverts the four corner maps. Mirrors
// sierpinski_tetrahedron_distance() in osl_sdf.h.
inline float sdf_sierpinski_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  float3 z = (p - s.center_scale.xyz) / scale;
  float fold = 1.0f;
  const int iterations = clamp(s.meta.x, 1, 64);
  for (int i = 0; i < iterations; ++i) {
    if (z.x + z.y < 0.0f) {
      const float x = -z.y;
      z.y = -z.x;
      z.x = x;
    }
    if (z.x + z.z < 0.0f) {
      const float x = -z.z;
      z.z = -z.x;
      z.x = x;
    }
    if (z.y + z.z < 0.0f) {
      const float y = -z.z;
      z.z = -z.y;
      z.y = y;
    }
    z = z * 2.0f - float3(1.0f);
    fold *= 2.0f;
  }
  return length(z) / fold * scale;
}

// Kleinian limit set distance estimator (program 11). Mirrors
// kleinian_distance() in osl_sdf.h: abs fold, sphere inversion, similarity.
// `params3.x` is the inversion radius, `params3.y` the similarity scale,
// `params3.z` the inversion clamp radius, and `julia_c.xyz` the offset.
inline float sdf_kleinian_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  float3 z = (p - s.center_scale.xyz) / scale;
  const float r = max(s.params3.x, 1e-9f);
  const float r2 = r * r;
  const float sim = max(s.params3.y, 1e-9f);
  const float min_r = max(s.params3.z, 1e-9f);
  const float min_r2 = min_r * min_r;
  const float3 offset = s.julia_c.xyz;
  float dr = 1.0f;
  const int iterations = clamp(s.meta.x, 1, 64);
  for (int i = 0; i < iterations; ++i) {
    z = fabs(z);
    const float z2 = max(dot(z, z), min_r2);
    const float k = r2 / z2;
    z = z * k;
    z = z * sim - offset;
    dr *= sim * k;
    if (!isfinite(dr) || dr > 1e30f) {
      dr = 1e30f;
      break;
    }
    if (dot(z, z) > 1e12f) break;
  }
  return length(z) / max(dr, 1e-12f) * scale;
}

// Apollonian gasket distance estimator (program 12). Mirrors
// apollonian_distance() in osl_sdf.h: the tetrahedral mirror swaps followed
// by the shared sphere inversion and similarity. `params3.x` is the inversion
// radius, `params3.y` the similarity scale, `params3.z` the inversion clamp
// radius, and `julia_c.xyz` the offset.
inline float sdf_apollonian_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  float3 z = (p - s.center_scale.xyz) / scale;
  const float r = max(s.params3.x, 1e-9f);
  const float r2 = r * r;
  const float sim = max(s.params3.y, 1e-9f);
  const float min_r = max(s.params3.z, 1e-9f);
  const float min_r2 = min_r * min_r;
  const float3 offset = s.julia_c.xyz;
  float dr = 1.0f;
  const int iterations = clamp(s.meta.x, 1, 64);
  for (int i = 0; i < iterations; ++i) {
    if (z.x + z.y < 0.0f) {
      const float x = -z.y;
      z.y = -z.x;
      z.x = x;
    }
    if (z.x + z.z < 0.0f) {
      const float x = -z.z;
      z.z = -z.x;
      z.x = x;
    }
    if (z.y + z.z < 0.0f) {
      const float y = -z.z;
      z.z = -z.y;
      z.y = y;
    }
    const float z2 = max(dot(z, z), min_r2);
    const float k = r2 / z2;
    z = z * k;
    z = z * sim - offset;
    dr *= sim * k;
    if (!isfinite(dr) || dr > 1e30f) {
      dr = 1e30f;
      break;
    }
    if (dot(z, z) > 1e12f) break;
  }
  return length(z) / max(dr, 1e-12f) * scale;
}

// Koch snowflake prism distance estimator (program 13). Mirrors
// koch_prism_distance() in osl_sdf.h: the published fold-based 2D Koch SDF
// divided by the 3x safety scale, extruded along z. `julia_c.x` is the slab
// half-thickness.
inline float sdf_koch_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 q = (p - s.center_scale.xyz) / scale;
  const float slab_half = max(s.julia_c.x, 1e-6f);
  const float r3 = sqrt(3.0f);
  float x = fabs(3.0f * q.x);
  float y = fabs(3.0f * q.y);
  {
    const float nx = x - r3 * y;
    const float ny = y + r3 * x;
    x = nx;
    y = ny;
  }
  y -= 1.0f;
  float w = 0.5f;
  const int iterations = clamp(s.meta.x, 1, 64);
  for (int i = 0; i < iterations; ++i) {
    const float ax = fabs(x);
    const float mx = 0.5f * (r3 * y - 3.0f * ax);
    const float my = 0.5f * (3.0f * y + r3 * ax);
    x = -0.5f * r3 - mx;
    y = 1.5f - my;
    w /= r3;
  }
  const float ex = fabs(x) - r3;
  const float edge = max(0.0f, ex);
  const float cross = (y < 0.0f ? -1.0f : 1.0f) * sqrt(y * y + edge * edge) *
                      w / 3.0f;
  const float slab = fabs(q.z) - slab_half;
  return max(cross, slab) * scale;
}

// True 3D Koch surface (program 15). Mirrors koch_surface_distance() in
// osl_sdf.h: the tetrahedral mirror fold sends a point on the attractor to
// the piece at v0, whose base triangle is x,y,z >= 0 with x+y+z = 1/sqrt(3).
// Peeling the half-scale map back with z -> 2z - v0 divides the distance by
// 2 each level; the minimum over levels and the 0.5 safety factor keep the
// estimate conservative at the standard 0.9 step. julia_c.x is the shell's
// half-thickness.
inline float sdf_koch_surface_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 q = (p - s.center_scale.xyz) / scale;
  const float shell_half = max(s.julia_c.x, 1e-6f);
  const float inv_sqrt3 = 1.0f / sqrt(3.0f);
  const float3 v0 = float3(inv_sqrt3);
  float3 z = q;
  float dr = 1.0f;
  float best = 1e30f;
  const int iterations = clamp(s.meta.x, 1, 64);
  for (int i = 0; i < iterations; ++i) {
    if (z.x + z.y < 0.0f) {
      const float x = -z.y;
      z.y = -z.x;
      z.x = x;
    }
    if (z.x + z.z < 0.0f) {
      const float x = -z.z;
      z.z = -z.x;
      z.x = x;
    }
    if (z.y + z.z < 0.0f) {
      const float y = -z.z;
      z.z = -z.y;
      z.y = y;
    }
    const float t = (z.x + z.y + z.z) * inv_sqrt3 - 1.0f / 3.0f;
    const float3 projected = z - t * v0;
    const float lateral = max(max(0.0f, -projected.x),
                              max(-projected.y, -projected.z)) *
                          sqrt(1.5f);
    best = min(best, sqrt(t * t + lateral * lateral) / dr);
    z = z * 2.0f - v0;
    dr *= 2.0f;
    if (!isfinite(z.x) || !isfinite(z.y) || !isfinite(z.z) || dr > 1e30f)
      break;
  }
  return (best * 0.5f - shell_half) * scale;
}

// Polyhedral KIFS distance estimator (program 14). Mirrors
// polyhedral_kifs_distance() in osl_sdf.h: reflect across the face planes of
// the chosen solid, then scale and offset. A plane and its negative cut the
// same plane, so the table keeps one of each antipodal pair: tetrahedron 4,
// octahedron 4, dodecahedron 6, icosahedron 10. `meta2.w` is the fold mode,
// `params2.x` the scale step and `julia_c.xyz` the offset.
inline int sdf_polyhedron_planes(const int mode, thread float3* planes) {
  constexpr float kPhi = 1.618033988749895f;
  const float inv_sqrt3 = 1.0f / sqrt(3.0f);
  const float inv_dodeca = 1.0f / sqrt(1.0f + kPhi * kPhi);
  if (mode == 1) {  // octahedron
    planes[0] = float3(1.0f, 1.0f, 1.0f) * inv_sqrt3;
    planes[1] = float3(1.0f, 1.0f, -1.0f) * inv_sqrt3;
    planes[2] = float3(1.0f, -1.0f, 1.0f) * inv_sqrt3;
    planes[3] = float3(-1.0f, 1.0f, 1.0f) * inv_sqrt3;
    return 4;
  }
  if (mode == 2) {  // dodecahedron
    planes[0] = float3(0.0f, 1.0f, kPhi) * inv_dodeca;
    planes[1] = float3(0.0f, 1.0f, -kPhi) * inv_dodeca;
    planes[2] = float3(1.0f, kPhi, 0.0f) * inv_dodeca;
    planes[3] = float3(1.0f, -kPhi, 0.0f) * inv_dodeca;
    planes[4] = float3(kPhi, 0.0f, 1.0f) * inv_dodeca;
    planes[5] = float3(kPhi, 0.0f, -1.0f) * inv_dodeca;
    return 6;
  }
  if (mode == 3) {  // icosahedron
    planes[0] = float3(1.0f, 1.0f, 1.0f) * inv_sqrt3;
    planes[1] = float3(1.0f, 1.0f, -1.0f) * inv_sqrt3;
    planes[2] = float3(1.0f, -1.0f, 1.0f) * inv_sqrt3;
    planes[3] = float3(-1.0f, 1.0f, 1.0f) * inv_sqrt3;
    planes[4] = float3(0.0f, 1.0f / kPhi, kPhi) * inv_sqrt3;
    planes[5] = float3(0.0f, 1.0f / kPhi, -kPhi) * inv_sqrt3;
    planes[6] = float3(1.0f / kPhi, kPhi, 0.0f) * inv_sqrt3;
    planes[7] = float3(1.0f / kPhi, -kPhi, 0.0f) * inv_sqrt3;
    planes[8] = float3(kPhi, 0.0f, 1.0f / kPhi) * inv_sqrt3;
    planes[9] = float3(kPhi, 0.0f, -1.0f / kPhi) * inv_sqrt3;
    return 10;
  }
  planes[0] = float3(1.0f, 1.0f, 1.0f) * inv_sqrt3;
  planes[1] = float3(1.0f, -1.0f, -1.0f) * inv_sqrt3;
  planes[2] = float3(-1.0f, 1.0f, -1.0f) * inv_sqrt3;
  planes[3] = float3(-1.0f, -1.0f, 1.0f) * inv_sqrt3;
  return 4;
}

inline float sdf_polyhedral_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  float3 z = (p - s.center_scale.xyz) / scale;
  const float3 offset = s.julia_c.xyz;
  float3 planes[10];
  const int plane_count = sdf_polyhedron_planes(s.meta2.w, planes);
  const int iterations = clamp(s.meta.x, 1, 64);
  const float step = s.params2.x;
  float fold = 1.0f;
  for (int i = 0; i < iterations; ++i) {
    for (int j = 0; j < plane_count; ++j) {
      const float d = dot(z, planes[j]);
      if (d < 0.0f) z = z - planes[j] * (2.0f * d);
    }
    z = z * step - offset;
    fold *= step;
  }
  return length(z) / max(fabs(fold), 1e-12f) * scale;
}

// Periodic minimal surfaces (program 17): gyroid, Schwarz P and Schwarz D.
// Mirrors periodic_surface_distance() in osl_sdf.h. `params.x` is the
// frequency and `julia_c.x` the shell's half-thickness; `meta2.x` selects the
// surface (0 gyroid, 1 Schwarz P, 2 Schwarz D).
inline float sdf_periodic_surface_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 q = (p - s.center_scale.xyz) / scale;
  const float frequency = s.params.x > 0.0f ? s.params.x : 1.0f;
  const float x = q.x * frequency;
  const float y = q.y * frequency;
  const float z = q.z * frequency;
  const float sx = sin(x), cx = cos(x);
  const float sy = sin(y), cy = cos(y);
  const float sz = sin(z), cz = cos(z);
  float g = 0.0f;
  float3 grad = float3(0.0f);
  if (s.meta2.x == 1) {
    // cos x + cos y + cos z.
    g = cx + cy + cz;
    grad = float3(-sx, -sy, -sz);
  } else if (s.meta2.x == 2) {
    // cos x cos y cos z - sin x sin y sin z.
    g = cx * cy * cz - sx * sy * sz;
    grad = float3(-sx * cy * cz - cx * sy * sz,
                  -cx * sy * cz - sx * cy * sz,
                  -cx * cy * sz - sx * sy * cz);
  } else {
    // sin x cos y + sin y cos z + sin z cos x.
    g = sx * cy + sy * cz + sz * cx;
    grad = float3(cx * cy - sz * sx, -sx * sy + cy * cz, -sy * sz + cz * cx);
  }
  const float grad_len = length(grad) * frequency;
  const float distance = fabs(g) / max(grad_len, 1e-9f);
  const float shell = max(1e-6f, s.julia_c.x);
  return (distance - shell) * scale;
}

// Planar escape-time reliefs (program 18): a 2D set in (x, y) extruded into a
// slab along z. Mirrors planar_relief_distance() in osl_sdf.h. `meta2.x`
// selects the set (0 Mandelbrot, 1 Burning Ship, 2 Tricorn, 3 Celtic,
// 4 Buffalo) and `julia_c.x` is the slab half-thickness.
inline float sdf_planar_relief_distance(const OslSdf s, const float3 p) {
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  const float3 q = (p - s.center_scale.xyz) / scale;
  const float cx = q.x;
  const float cy = q.y;
  float zx = 0.0f, zy = 0.0f;
  float dx = 0.0f, dy = 0.0f;
  float r2 = 0.0f;
  const float bailout = max(1e-9f, s.params.y);
  const float bailout2 = bailout * bailout;
  const int iterations = clamp(s.meta.x, 1, 64);
  const int kind = s.meta2.x;
  for (int i = 0; i < iterations; ++i) {
    if (r2 > bailout2) break;
    float nx = 0.0f, ny = 0.0f;
    float ndx = 0.0f, ndy = 0.0f;
    if (kind == 1) {
      // Burning Ship: (|Re z| + i |Im z|)^2 + c.
      const float ax = fabs(zx), ay = fabs(zy);
      const float sx = zx < 0.0f ? -1.0f : 1.0f;
      const float sy = zy < 0.0f ? -1.0f : 1.0f;
      const float adx = sx * dx, ady = sy * dy;
      nx = ax * ax - ay * ay + cx;
      ny = 2.0f * ax * ay + cy;
      ndx = 2.0f * (ax * adx - ay * ady) + 1.0f;
      ndy = 2.0f * (ax * ady + ay * adx);
    } else if (kind == 2) {
      // Tricorn: conj(z)^2 + c.
      nx = zx * zx - zy * zy + cx;
      ny = -2.0f * zx * zy + cy;
      ndx = 2.0f * (zx * dx - zy * dy) + 1.0f;
      ndy = -2.0f * (zx * dy + zy * dx);
    } else if (kind == 3) {
      // Celtic: (|Re(z^2)| + i Im(z^2)) + c.
      const float wx = zx * zx - zy * zy;
      const float wy = 2.0f * zx * zy;
      const float dwx = 2.0f * (zx * dx - zy * dy);
      const float dwy = 2.0f * (zx * dy + zy * dx);
      const float sw = wx < 0.0f ? -1.0f : 1.0f;
      nx = fabs(wx) + cx;
      ny = wy + cy;
      ndx = sw * dwx + 1.0f;
      ndy = dwy;
    } else if (kind == 4) {
      // Buffalo: (|Re z| - i |Im z|)^2 + c.
      const float ax = fabs(zx), ay = -fabs(zy);
      const float sx = zx < 0.0f ? -1.0f : 1.0f;
      const float sy = zy < 0.0f ? -1.0f : 1.0f;
      const float adx = sx * dx, ady = -sy * dy;
      nx = ax * ax - ay * ay + cx;
      ny = 2.0f * ax * ay + cy;
      ndx = 2.0f * (ax * adx - ay * ady) + 1.0f;
      ndy = 2.0f * (ax * ady + ay * adx);
    } else {
      // Mandelbrot: z^2 + c.
      nx = zx * zx - zy * zy + cx;
      ny = 2.0f * zx * zy + cy;
      ndx = 2.0f * (zx * dx - zy * dy) + 1.0f;
      ndy = 2.0f * (zx * dy + zy * dx);
    }
    zx = nx;
    zy = ny;
    dx = ndx;
    dy = ndy;
    r2 = zx * zx + zy * zy;
  }
  const float r = sqrt(r2);
  const float rr = max(r, 1.0f);
  const float dlen = sqrt(dx * dx + dy * dy);
  const float estimate =
      0.5f * log(rr) * rr / max(dlen, 1e-9f);
  const bool escaped = r2 > bailout2;
  const float d2 = escaped ? estimate : -max(estimate, 1e-4f);
  const float shell = max(1e-6f, s.julia_c.x);
  const float slab = fabs(q.z) - shell;
  const float d = (d2 > 0.0f && slab > 0.0f)
                      ? sqrt(d2 * d2 + slab * slab)
                      : max(d2, slab);
  return d * scale;
}

// One dispatch for every built-in program: meta.w 0 is the Mandelbulb,
// 1 the Menger sponge, 2 the quaternion Julia, 3 the Mandelbox, 4 the
// quaternion Mandelbrot, 5 the Sierpinski tetrahedron, 6 the Mandelbulb
// Julia, 7 the triplex Burning Ship, 8 the triplex Mandelbar, 9 the triplex
// Celtic, 10 the bicomplex Mandelbrot, 11 the Kleinian limit set, 12 the
// Apollonian gasket, 13 the Koch snowflake prism, 14 the polyhedral KIFS,
// 15 the true 3D Koch surface, 16 the bicomplex Julia, 17 the periodic
// surfaces and 18 the planar escape-time reliefs.
// The plan reader refuses anything else.
inline float sdf_program_distance(const OslSdf s, const float3 p) {
  if (s.meta.w == 1) return sdf_menger_distance(s, p);
  if (s.meta.w == 2) return sdf_julia_distance(s, p);
  if (s.meta.w == 3) return sdf_mandelbox_distance(s, p);
  if (s.meta.w == 4) return sdf_quaternion_distance(s, p);
  if (s.meta.w == 5) return sdf_sierpinski_distance(s, p);
  if (s.meta.w == 6) return sdf_bulb_julia_distance(s, p);
  if (s.meta.w == 7) return sdf_burning_ship_distance(s, p);
  if (s.meta.w == 8) return sdf_mandelbar_distance(s, p);
  if (s.meta.w == 9) return sdf_celtic_distance(s, p);
  if (s.meta.w == 10) return sdf_bicomplex_distance(s, p);
  if (s.meta.w == 11) return sdf_kleinian_distance(s, p);
  if (s.meta.w == 12) return sdf_apollonian_distance(s, p);
  if (s.meta.w == 13) return sdf_koch_distance(s, p);
  if (s.meta.w == 14) return sdf_polyhedral_distance(s, p);
  if (s.meta.w == 15) return sdf_koch_surface_distance(s, p);
  if (s.meta.w == 16) return sdf_bicomplex_julia_distance(s, p);
  if (s.meta.w == 17) return sdf_periodic_surface_distance(s, p);
  if (s.meta.w == 18) return sdf_planar_relief_distance(s, p);
  return sdf_mandelbulb_distance(s, p);
}

// Warp axis code -> direction. Mirrors sdf_warp_axis() in osl_sdf.h.
inline float3 sdf_warp_axis(const int code) {
  if (code == TETOPATH_WARP_AXIS_X) return float3(1.0f, 0.0f, 0.0f);
  if (code == TETOPATH_WARP_AXIS_Y) return float3(0.0f, 1.0f, 0.0f);
  if (code == TETOPATH_WARP_AXIS_Z) return float3(0.0f, 0.0f, 1.0f);
  if (code == TETOPATH_WARP_AXIS_XY) return normalize(float3(1.0f, 1.0f, 0.0f));
  if (code == TETOPATH_WARP_AXIS_XZ) return normalize(float3(1.0f, 0.0f, 1.0f));
  if (code == TETOPATH_WARP_AXIS_YZ) return normalize(float3(0.0f, 1.0f, 1.0f));
  return normalize(float3(1.0f, 1.0f, 1.0f));
}

// Warp axis code -> component mask for mirror/repeat. Mirrors
// sdf_warp_mask() in osl_sdf.h.
inline float3 sdf_warp_mask(const int code) {
  if (code == TETOPATH_WARP_AXIS_X) return float3(1.0f, 0.0f, 0.0f);
  if (code == TETOPATH_WARP_AXIS_Y) return float3(0.0f, 1.0f, 0.0f);
  if (code == TETOPATH_WARP_AXIS_Z) return float3(0.0f, 0.0f, 1.0f);
  if (code == TETOPATH_WARP_AXIS_XY) return float3(1.0f, 1.0f, 0.0f);
  if (code == TETOPATH_WARP_AXIS_XZ) return float3(1.0f, 0.0f, 1.0f);
  if (code == TETOPATH_WARP_AXIS_YZ) return float3(0.0f, 1.0f, 1.0f);
  return float3(1.0f, 1.0f, 1.0f);
}

// Phase G / S1: apply the fixed warp stack to a local query point in order.
// `de_scale` accumulates the distance factor back to unwarped space; a warp
// that magnifies the point by k contributes 1/k. Mirrors sdf_apply_warps()
// in osl_sdf.h, including the order and the box/sphere folds.
inline float3 sdf_apply_warps(const OslSdf s, float3 q,
                              thread float &de_scale) {
  const int count = clamp(s.meta2.z, 0, TETOPATH_MAX_SDF_WARPS);
  for (int i = 0; i < count; ++i) {
    const float4 w = s.warp[i];
    const int kind = int(round(w.x));
    const int axis = int(round(w.y));
    if (kind == TETOPATH_WARP_MIRROR) {
      const float3 mask = sdf_warp_mask(axis);
      if (mask.x > 0.5f) q.x = fabs(q.x);
      if (mask.y > 0.5f) q.y = fabs(q.y);
      if (mask.z > 0.5f) q.z = fabs(q.z);
    } else if (kind == TETOPATH_WARP_ROTATE) {
      q = sdf_rotate_axis(q, sdf_warp_axis(axis), w.z);
    } else if (kind == TETOPATH_WARP_SCALE) {
      const float factor = w.z > 0.0f ? w.z : 1.0f;
      q /= factor;
      de_scale *= factor;
    } else if (kind == TETOPATH_WARP_BOX) {
      const float limit = w.z > 0.0f ? w.z : 1.0f;
      q = clamp(q, float3(-limit), float3(limit)) * 2.0f - q;
    } else if (kind == TETOPATH_WARP_SPHERE) {
      const float min_radius = w.z > 0.0f ? w.z : 1.0f;
      const float fixed_radius =
          w.w > min_radius ? w.w : min_radius + 1.0f;
      const float min2 = min_radius * min_radius;
      const float fixed2 = fixed_radius * fixed_radius;
      const float r2 = dot(q, q);
      float k = 1.0f;
      if (r2 < min2) {
        k = fixed2 / max(min2, 1e-12f);
      } else if (r2 < fixed2) {
        k = fixed2 / max(r2, 1e-12f);
      }
      q *= k;
      de_scale /= k;
    } else if (kind == TETOPATH_WARP_TWIST) {
      const float3 a = sdf_warp_axis(axis);
      q = sdf_rotate_axis(q, a, w.z * dot(q, a));
    } else if (kind == TETOPATH_WARP_BEND) {
      const float3 a = sdf_warp_axis(axis);
      const float radius = w.z > 0.0f ? w.z : 1.0f;
      const float along = dot(q, a);
      const float3 across = q - a * along;
      q = a * along + sdf_rotate_axis(across, a, along / radius);
    } else if (kind == TETOPATH_WARP_REPEAT) {
      const float3 mask = sdf_warp_mask(axis);
      const float spacing = w.z > 0.0f ? w.z : 1.0f;
      if (mask.x > 0.5f) q.x -= spacing * round(q.x / spacing);
      if (mask.y > 0.5f) q.y -= spacing * round(q.y / spacing);
      if (mask.z > 0.5f) q.z -= spacing * round(q.z / spacing);
    }
  }
  return q;
}

// The program's DE behind the optional warp stack. A plan with no warps takes
// the old path exactly. Mirrors sdf_shape_distance() in osl_sdf.h.
inline float sdf_shape_distance(const OslSdf s, const float3 p) {
  if (s.meta2.z <= 0) return sdf_program_distance(s, p);
  const float scale = s.center_scale.w > 0.0f ? s.center_scale.w : 1.0f;
  float3 local = (p - s.center_scale.xyz) / scale;
  float de_scale = 1.0f;
  local = sdf_apply_warps(s, local, de_scale);
  const float3 warped = s.center_scale.xyz + local * scale;
  return sdf_program_distance(s, warped) * de_scale;
}

// Slab test against the shape's bound box; returns the ray interval. Unrolled
// per axis: MSL vector subscripting is not used in the transport, and this is
// the one place where a dynamic axis index would be tempting.
inline int sdf_bounds_interval(const OslSdf s, const Ray r, thread float &t0,
                               thread float &t1) {
  float lo = -1e30f, hi = 1e30f;
  const float3 o = r.o;
  const float3 d = r.d;
  const float3 bmin = s.bounds_min.xyz;
  const float3 bmax = s.bounds_max.xyz;

  if (fabs(d.x) < 1e-12f) {
    if (o.x < bmin.x || o.x > bmax.x) return 0;
  } else {
    float a = (bmin.x - o.x) / d.x;
    float b = (bmax.x - o.x) / d.x;
    if (a > b) {
      const float tmp = a;
      a = b;
      b = tmp;
    }
    lo = max(lo, a);
    hi = min(hi, b);
    if (lo > hi) return 0;
  }

  if (fabs(d.y) < 1e-12f) {
    if (o.y < bmin.y || o.y > bmax.y) return 0;
  } else {
    float a = (bmin.y - o.y) / d.y;
    float b = (bmax.y - o.y) / d.y;
    if (a > b) {
      const float tmp = a;
      a = b;
      b = tmp;
    }
    lo = max(lo, a);
    hi = min(hi, b);
    if (lo > hi) return 0;
  }

  if (fabs(d.z) < 1e-12f) {
    if (o.z < bmin.z || o.z > bmax.z) return 0;
  } else {
    float a = (bmin.z - o.z) / d.z;
    float b = (bmax.z - o.z) / d.z;
    if (a > b) {
      const float tmp = a;
      a = b;
      b = tmp;
    }
    lo = max(lo, a);
    hi = min(hi, b);
    if (lo > hi) return 0;
  }

  t0 = lo;
  t1 = hi;
  return 1;
}

// Fused sphere-trace march: t += max(dist * step, epsilon), stop at
// dist < epsilon * t, at max_steps, or past the bound box. `params2.w` is
// the plan's per-item step scale, clamped to the same 0.1..1 range as the
// CPU march.
inline int sdf_march(const OslSdf s, const Ray r, const float t_min,
                     const float t_max, thread float &t_hit) {
  float box0 = 0.0f, box1 = 0.0f;
  if (!sdf_bounds_interval(s, r, box0, box1)) return 0;
  const float start = max(max(t_min, box0), 1e-4f);
  const float end = min(min(t_max, box1), s.params.w);
  if (start > end) return 0;
  const float epsilon = max(s.params.z, 1e-9f);
  float step = clamp(s.params2.w, 0.1f, 1.0f);
  // The non-standard quaternion steps are not holomorphic; cap their step.
  if ((s.meta.w == 2 || s.meta.w == 4) && s.meta2.x != 0)
    step = min(step, 0.75f);
  // The periodic-surface estimate is only a local bound; cap its step too.
  if (s.meta.w == 17) step = min(step, 0.5f);
  // The planar relief's interior sign is heuristic, so cap its step too.
  if (s.meta.w == 18) step = min(step, 0.5f);
  const int steps = clamp(s.meta.y, 1, 4096);
  float t = start;
  for (int i = 0; i < steps; ++i) {
    const float3 p = r.o + r.d * t;
    const float dist = sdf_shape_distance(s, p);
    if (dist < epsilon * max(1.0f, t)) {
      t_hit = t;
      return 1;
    }
    t += max(dist * step, epsilon);
    if (t > end) return 0;
  }
  return 0;
}

// Tetrahedron normal: four extra distance evaluations (docs/design/29 §6.4).
inline float3 sdf_normal(const OslSdf s, const float3 p) {
  const float h = max(s.params.z, 1e-5f);
  const float3 k0 = float3(1.0f, -1.0f, -1.0f);
  const float3 k1 = float3(-1.0f, -1.0f, 1.0f);
  const float3 k2 = float3(-1.0f, 1.0f, -1.0f);
  const float3 k3 = float3(1.0f, 1.0f, 1.0f);
  const float3 n = k0 * sdf_shape_distance(s, p + k0 * h) +
                   k1 * sdf_shape_distance(s, p + k1 * h) +
                   k2 * sdf_shape_distance(s, p + k2 * h) +
                   k3 * sdf_shape_distance(s, p + k3 * h);
  const float len = length(n);
  return len > 1e-12f ? n / len : float3(0.0f, 1.0f, 0.0f);
}

inline void ray_sdf(const Ray r, const OslSdf s, thread Hit &best) {
  float t = 0.0f;
  if (!sdf_march(s, r, 1e-3f, best.t, t)) return;
  best.hit = 1;
  best.t = t;
  const float3 hp = r.o + r.d * t;
  best.n = sdf_normal(s, hp);
  best.sn = best.n;
  best.u = 0.0f;
  best.v = 0.0f;
  best.uv = float2(0.0f);
  best.material = s.meta.z;
  best.mesh = -1;
  best.tri = -3;  // procedural SDF (hit_point leaves the position as-is)
}

inline int ray_tri(const Ray r, const TriGeom tr, thread float &t_out,
                   thread float &u_out, thread float &v_out) {
  float3 e1 = tr.v1.xyz - tr.v0.xyz;
  float3 e2 = tr.v2.xyz - tr.v0.xyz;
  float3 pv = cross(r.d, e2);
  float det = dot(e1, pv);
  if (fabs(det) < 1e-12f) return 0;
  float inv = 1.0f / det;
  float3 tv = r.o - tr.v0.xyz;
  float u = dot(tv, pv) * inv;
  if (u < 0.0f || u > 1.0f) return 0;
  float3 qv = cross(tv, e1);
  float v = dot(r.d, qv) * inv;
  if (v < 0.0f || u + v > 1.0f) return 0;
  float t = dot(e2, qv) * inv;
  if (t <= 1e-6f) return 0;
  t_out = t;
  u_out = u;
  v_out = v;
  return 1;
}

inline void ray_mesh(const Ray r, device const TriGeom *geom,
                     device const TriShade *shade, device const Node *nodes,
                     int root, int mesh_index, thread Hit &best) {
  int stack[64];
  int sp = 0;
  stack[sp++] = root;
  while (sp > 0) {
    int ni = stack[--sp];
    Node nd = nodes[ni];
    float t0 = -1e30f, t1 = 1e30f;
    for (int d = 0; d < 3; ++d) {
      float o = d == 0 ? r.o.x : d == 1 ? r.o.y : r.o.z;
      float dd = d == 0 ? r.d.x : d == 1 ? r.d.y : r.d.z;
      if (dd == 0.0f) dd = 1e-30f;
      float lo = (nd.lo[d] - o) / dd;
      float hi = (nd.hi[d] - o) / dd;
      if (lo > hi) {
        float tmp = lo;
        lo = hi;
        hi = tmp;
      }
      t0 = max(t0, lo);
      t1 = min(t1, hi);
      if (t0 > t1) break;
    }
    if (t0 > t1 || t0 > best.t) continue;
    const int tri_start = node_tri_start(nd);
    const int tri_count = node_tri_count(nd);
    if (tri_count > 0) {
      for (int i = tri_start; i < tri_start + tri_count; ++i) {
        float t, u, v;
        if (ray_tri(r, geom[i], t, u, v) && t < best.t && t > 1e-4f) {
          set_mesh_hit(r, geom, shade, i, mesh_index, t, u, v, best);
        }
      }
    } else {
      if (sp + 2 <= 64) {
        stack[sp++] = nd.left + 1;
        stack[sp++] = nd.left;
      }
    }
  }
}

// Shadow rays only need a boolean; skip normal/UV interpolation and stop at
// the first hit inside the BVH.
inline int ray_tri_any(const Ray r, const TriGeom tr, float max_t) {
  float3 e1 = tr.v1.xyz - tr.v0.xyz;
  float3 e2 = tr.v2.xyz - tr.v0.xyz;
  float3 pv = cross(r.d, e2);
  float det = dot(e1, pv);
  if (fabs(det) < 1e-12f) return 0;
  float inv = 1.0f / det;
  float3 tv = r.o - tr.v0.xyz;
  float u = dot(tv, pv) * inv;
  if (u < 0.0f || u > 1.0f) return 0;
  float3 qv = cross(tv, e1);
  float v = dot(r.d, qv) * inv;
  if (v < 0.0f || u + v > 1.0f) return 0;
  float t = dot(e2, qv) * inv;
  return (t > 1e-4f && t < max_t) ? 1 : 0;
}

inline int ray_mesh_any(const Ray r, device const TriGeom *geom,
                        device const Node *nodes, int root, float max_t) {
  int stack[64];
  int sp = 0;
  stack[sp++] = root;
  while (sp > 0) {
    int ni = stack[--sp];
    Node nd = nodes[ni];
    float t0 = -1e30f, t1 = 1e30f;
    for (int d = 0; d < 3; ++d) {
      float o = d == 0 ? r.o.x : d == 1 ? r.o.y : r.o.z;
      float dd = d == 0 ? r.d.x : d == 1 ? r.d.y : r.d.z;
      if (dd == 0.0f) dd = 1e-30f;
      float lo = (nd.lo[d] - o) / dd;
      float hi = (nd.hi[d] - o) / dd;
      if (lo > hi) {
        float tmp = lo;
        lo = hi;
        hi = tmp;
      }
      t0 = max(t0, lo);
      t1 = min(t1, hi);
      if (t0 > t1) break;
    }
    if (t0 > t1 || t0 > max_t) continue;
    const int tri_start = node_tri_start(nd);
    const int tri_count = node_tri_count(nd);
    if (tri_count > 0) {
      for (int i = tri_start; i < tri_start + tri_count; ++i) {
        if (ray_tri_any(r, geom[i], max_t)) return 1;
      }
    } else {
      if (sp + 2 <= 64) {
        stack[sp++] = nd.left + 1;
        stack[sp++] = nd.left;
      }
    }
  }
  return 0;
}

// Shared closest-hit payload for software and hardware traversal. Keeping one
// filler is what makes the HW-vs-SW parity gate meaningful: only the
// intersection backend differs, never the shading record.
inline void set_mesh_hit(const Ray r, device const TriGeom *geom,
                         device const TriShade *shade, int ti,
                         int mesh_index, float t, float u, float v,
                         thread Hit &best) {
  device const TriGeom &g = geom[ti];
  device const TriShade &s = shade[ti];
  best.hit = 1;
  best.t = t;
  best.u = u;
  best.v = v;
  // Geometric normal is derived from the compact position record; the stored
  // shading record only carries data that interpolation needs. Match the CPU
  // builder's degenerate fallback so a zero-area hit can never produce NaN.
  const float3 gn = cross(g.v1.xyz - g.v0.xyz, g.v2.xyz - g.v0.xyz);
  best.n = length(gn) > 0.0f ? normalize(gn) : float3(0.0f, 1.0f, 0.0f);
  // Interpolated smooth shading normal (docs/architecture/10 §2), degenerate
  // to the face normal when the weld accumulation did.
  const float wsn = 1.0f - u - v;
  const float3 smooth =
      normalize(s.sn0.xyz * wsn + s.sn1.xyz * u + s.sn2.xyz * v);
  best.sn = length(smooth) > 0.9f ? smooth : best.n;
  best.uv = s.uv0 * wsn + s.uv1 * u + s.uv2 * v;
  best.material = s.material;
  best.mesh = mesh_index;
  best.tri = ti;
}

// Rounded-edge bend (Phase H), derived on demand from the hit triangle's
// crease edges. Returns the shading normal unchanged when the material does
// not ask for rounding. OV2: this used to be carried on every Hit.
inline float3 rounded_edge_normal(device const TriShade *shade, int tri,
                                  float u, float v, float radius,
                                  float roundness, float3 n) {
  if (tri < 0 || radius <= 0.0f) return n;
  device const TriShade &s = shade[tri];
  const float wsn = 1.0f - u - v;
  const float bary[3] = {wsn, u, v};
  const float4 edges[3] = {s.e0, s.e1, s.e2};
  float rd = 1e30f;
  float3 rn = float3(0.0f);
  for (int c = 0; c < 3; ++c) {
    const float alt = edges[c].w;
    if (alt <= 0.0f || length(edges[c].xyz) < 0.5f) continue;
    const float d = bary[c] * alt;
    if (d < rd) {
      rd = d;
      rn = edges[c].xyz;
    }
  }
  if (rd >= radius || length(rn) <= 0.5f) return n;
  float k = 1.0f - rd / radius;
  k = clamp(k, 0.0f, 1.0f);
  k = k * k * (3.0f - 2.0f * k) * clamp(roundness, 0.0f, 1.0f);
  return normalize(n + (rn - n) * k);
}

// Hardware closest-hit (OV1). The acceleration structure is built from the
// same leaf order as TriGeom/TriShade, so primitive_id is the shading index and
// no indirection is needed.
inline void ray_mesh_hw(
    const Ray r, device const TriGeom *geom, device const TriShade *shade,
    primitive_acceleration_structure accel,
    thread Hit &best) {
  intersector<triangle_data> isect;
  isect.assume_geometry_type(geometry_type::triangle);
  ray q;
  q.origin = r.o;
  q.direction = r.d;
  q.min_distance = 1e-4f;
  q.max_distance = best.t;
  const auto result = isect.intersect(q, accel);
  if (result.type != intersection_type::triangle) return;
  if (result.distance <= 1e-4f || result.distance >= best.t) return;
  const int ti = int(result.primitive_id);
  const float u = result.triangle_barycentric_coord.x;
  const float v = result.triangle_barycentric_coord.y;
  set_mesh_hit(r, geom, shade, ti, shade[ti].mesh, result.distance, u, v, best);
}

// ── shading (mirrors src/core/render.cpp) ───────────────────────────────────

inline float3 sky_color(const float3 dir, constant const Frame &f) {
  float up = max(0.0f, dir.y * 0.5f + 0.5f);
  // f.sky/f.ground are already multiplied by the intensity on the host.
  return f.sky.xyz * up + f.ground.xyz * (1.0f - up);
}

// GI clamp: indirect contributions are bounded per sample when enabled.
inline float3 clamp_gi(float3 c, constant const Frame &f) {
  if (!(f.gi_clamp & 1)) return c;
  return min(c, float3(f.gi_clamp_value));
}

// Firefly clamp (design/14 §5): bound one completed sample's Rec.709 luminance
// and scale RGB by the same factor, preserving hue. `transport.w <= 0` is off,
// which keeps the default image bit-identical.
inline float3 clamp_firefly(float3 c, constant const Frame &f) {
  if (!(f.transport.w > 0.0f)) return c;
  const float lum = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
  if (!(lum > f.transport.w)) return c;
  return c * (f.transport.w / lum);
}

// Non-finite transport values (an extreme HDR texel, a degenerate normal, an
// overflowing throughput product) must never reach the accumulator: `accum` is
// summed in place, so one NaN survives every later pass and its pixel stays
// black forever. Every check below is a no-op on finite paths.
inline bool finite3(float3 v) { return all(isfinite(v)); }

// Shadow-ray material gate: only a transmissive Specular with fakeShadows
// lets the ray pass. Everything else blocks, including an invalid slot.
inline int material_blocks_shadow(device const Material *materials,
                                  int material_count, int index) {
  if (index < 0 || index >= material_count) return 1;
  device const Material &m = materials[index];
  // Stage A OSL evaluates the material slots in the path kernel only. Until
  // shadow queries carry the same dispatch, an OSL material blocks: this is
  // the conservative direction (no light leaks through an OSL glass shader).
  // B2b16: `shader.w` marks a closure program whose compile-time type set is
  // exactly thin-wall transmission. It has no opaque lobe, so shadow rays
  // pass it with the fixed path's binary fake-shadow semantics; a partial
  // mix leaves `shader.w == 0` and still blocks.
  if (m.shader.x >= 0) return m.shader.w != 0 ? 0 : 1;
  const int fake =
      int(m.specular.w) == 2 && m.transmission.w > 0.0f && m.media.z > 0.5f;
  return fake ? 0 : 1;
}

// Hardware shadow any-hit. Fake-shadow materials must pass, so a blocking hit
// is not enough: advance the ray past a transmissive primitive and continue.
// This preserves the per-material gate the software path applies by skipping
// whole fake-shadow meshes. `guard` bounds pathological overlap.
//
// `any_hit_ok` (Frame.gi_clamp bit 2) is set by the host when no material can
// pass a shadow ray. The first hit then always blocks, so one any-hit query
// replaces the pass-through loop: Metal stops at the first candidate instead
// of returning the closest primitive and its payload. The boolean answer is
// identical, because the closest-hit loop would report occlusion on that same
// primitive.
inline int occluded_hw(
    Ray r, device const TriShade *shade, device const Material *materials,
    int material_count,
    primitive_acceleration_structure accel,
    float max_t, bool any_hit_ok) {
  float remaining = max_t;
  for (int guard = 0; guard < 64; ++guard) {
    intersector<triangle_data> isect;
    isect.assume_geometry_type(geometry_type::triangle);
    // Visibility only; the payload (id, distance, barycentrics) is unused.
    isect.accept_any_intersection(any_hit_ok);
    ray q;
    q.origin = r.o;
    q.direction = r.d;
    q.min_distance = 1e-4f;
    q.max_distance = remaining;
    const auto result = isect.intersect(q, accel);
    if (result.type != intersection_type::triangle) return 0;
    if (any_hit_ok) return 1;
    const int ti = int(result.primitive_id);
    if (material_blocks_shadow(materials, material_count, shade[ti].material))
      return 1;
    const float advance = result.distance + 1e-3f;
    if (advance >= remaining) return 0;
    r.o = r.o + r.d * advance;
    remaining -= advance;
  }
  // Too many pass-through primitives: report occlusion rather than leaking
  // light through an ambiguous stack.
  return 1;
}

// Any-hit query for direct-light visibility. An opaque hit anywhere along the
// ray blocks the sun, so fake-shadow meshes are skipped entirely and opaque
// meshes use the BVH any-hit traversal (early exit). Mirrors the CPU path.
inline int occluded(const Ray r, constant const Frame &f,
                    device const Sphere *spheres, device const Plane *planes,
                    device const OslSdf *sdfs, device const TriGeom *geom,
                    device const Node *nodes, device const TriShade *shade,
                    device const MeshRef *meshes,
                    device const Material *materials, int material_count,
                    float max_t,
                    primitive_acceleration_structure
                        accel) {
  if (f.has_sphere &&
      material_blocks_shadow(materials, material_count, spheres[0].material)) {
    Hit h = make_hit();
    ray_sphere(r, spheres[0], h);
    if (h.hit && h.t < max_t) return 1;
  }
  for (int i = 0; i < f.plane_count; ++i) {
    if (!material_blocks_shadow(materials, material_count, planes[i].material))
      continue;
    Hit h = make_hit();
    ray_plane(r, planes[i], h);
    if (h.hit && h.t < max_t) return 1;
  }
  for (int i = 0; i < f.sdf.x; ++i) {
    if (!material_blocks_shadow(materials, material_count, sdfs[i].meta.z))
      continue;
    float th = 0.0f;
    if (sdf_march(sdfs[i], r, 1e-3f, max_t, th)) return 1;
  }
  if (np_fc_mesh_bvh) {
    if (f.traversal != 0) {
      // Frame.gi_clamp bit 2: every shadow-blocking material is opaque, so the
      // first candidate blocks and one any-hit query is enough.
      const bool any_hit_ok = (f.gi_clamp & 4) != 0;
      if (occluded_hw(r, shade, materials, material_count, accel, max_t,
                      any_hit_ok))
        return 1;
    } else {
      for (int i = 0; i < f.mesh_count; ++i) {
        if (!material_blocks_shadow(materials, material_count, meshes[i].material))
          continue;
        if (ray_mesh_any(r, geom, nodes, meshes[i].root, max_t)) return 1;
      }
    }
  }
  return 0;
}

// ── Phase B1a transmission math (mirrors src/core/render.cpp) ───────────────

inline float schlick_f0(float ior) {
  const float r = (ior - 1.0f) / (ior + 1.0f);
  return r * r;
}

inline float pow5(float x) {
  const float x2 = x * x;
  return x2 * x2 * x;
}

inline float schlick(float f0, float cos_) {
  const float c = clamp(cos_, 0.0f, 1.0f);
  return f0 + (1.0f - f0) * pow5(1.0f - c);
}

// Refract d about n_eff (n_eff must oppose d). Returns false on TIR.
inline bool refract_dir(const float3 d, const float3 n_eff, float eta,
                        thread float3 *out) {
  const float cos_i = max(0.0f, -dot(d, n_eff));
  const float k = 1.0f - eta * eta * (1.0f - cos_i * cos_i);
  if (k < 0.0f) return false;
  *out = normalize(d * eta + n_eff * (eta * cos_i - sqrt(k)));
  return true;
}

inline float3 reflect_dir(const float3 d, const float3 n_eff) {
  return normalize(d + n_eff * (-2.0f * dot(d, n_eff)));
}

// Beer's law with the observed zero rule: depth > 0 tints by color^(t/depth)
// per channel; depth == 0 applies the tint constantly.
inline float3 beer_tint(const float3 color, float depth, float dist) {
  if (depth <= 0.0f) return color;
  return float3(pow(color.x, dist / depth), pow(color.y, dist / depth),
                pow(color.z, dist / depth));
}

inline bool is_transmissive(device const Material &m) {
  return int(m.specular.w) == 2 && m.transmission.w > 0.0f;
}

// ── Phase B1b dispersion (mirrors src/core/render.cpp) ─────────────────────
// 8 fixed wavelength bands over 380-720 nm; centers 380 + (j + 0.5) * 42.5.
// The gain table is tetopath's own approximate visible-spectrum ramp, normalized
// per channel so the mean across all 8 bands is exactly white.

constant float3 kBandGain[8] = {
    float3(1.12821f, 0.00000f, 2.00000f), float3(0.30769f, 0.37500f, 2.23529f),
    float3(0.10256f, 1.12500f, 2.00000f), float3(0.10256f, 2.00000f, 1.05882f),
    float3(0.92308f, 2.12500f, 0.23529f), float3(1.84615f, 1.50000f, 0.11765f),
    float3(1.94872f, 0.62500f, 0.11765f), float3(1.64103f, 0.25000f, 0.23529f)};

inline bool is_dispersive(device const Material &m) {
  return m.dispersion.y > 0.0f;
}

// n_used(lambda_band) = n_d + scale * (A + B/lambda^2 - n_d).
inline float dispersion_ior(device const Material &m, int band) {
  const float lambda = 380.0f + (float(band) + 0.5f) * 42.5f;
  const float n = m.dispersion.x + m.dispersion.y / (lambda * lambda);
  return m.media.x + m.dispersion.z * (n - m.media.x);
}

// ── deterministic texture evaluator (mirrors src/core/material.cpp) ─────────

inline uint pcg_hash(uint v) {
  const uint state = v * 747796405u + 2891336453u;
  const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}

inline float lattice_value(int x, int y, int z, uint seed) {
  uint h = pcg_hash(seed);
  h = pcg_hash(h ^ uint(x));
  h = pcg_hash(h ^ uint(y));
  h = pcg_hash(h ^ uint(z));
  return float(h) * (1.0f / 4294967295.0f);
}

inline float quintic(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

inline float value_noise(float x, float y, float z, uint seed) {
  const float fx = floor(x), fy = floor(y), fz = floor(z);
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
  const float c00 = mix(c000, c100, tx);
  const float c10 = mix(c010, c110, tx);
  const float c01 = mix(c001, c101, tx);
  const float c11 = mix(c011, c111, tx);
  return mix(mix(c00, c10, ty), mix(c01, c11, ty), tz);
}

// Procedural BoxNoise3d: same lattice, linear (box) interpolation instead of quintic.
inline float box_noise(float x, float y, float z, uint seed) {
  const float fx = floor(x), fy = floor(y), fz = floor(z);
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
  const float c00 = mix(c000, c100, tx);
  const float c10 = mix(c010, c110, tx);
  const float c01 = mix(c001, c101, tx);
  const float c11 = mix(c011, c111, tx);
  return mix(mix(c00, c10, ty), mix(c01, c11, ty), tz);
}

// Procedural CellNoise3d: one hash value per integer cell, constant inside the cell.
inline float cell_noise(float x, float y, float z, uint seed) {
  return lattice_value(int(floor(x)), int(floor(y)), int(floor(z)), seed);
}

// Family ids mirror tetopath::NoiseFamily. 0 is value, 1 box 3D, 2 cell 3D;
// every other Procedural family is rejected at plan time until fitted.
inline float noise_kernel(int family, float x, float y, float z, uint seed) {
  if (family == 1) return box_noise(x, y, z, seed);
  if (family == 2) return cell_noise(x, y, z, seed);
  return value_noise(x, y, z, seed);
}

inline float eval_noise_family(device const Texture &t, float3 q) {
  int octaves = int(t.params.x);
  if (octaves < 1) octaves = 1;
  if (octaves > 8) octaves = 8;
  const float lacunarity = t.params.y;
  const float gain = t.params.z;
  const uint seed = uint(t.params.w);
  const int family = int(t.noise_meta.x + 0.5f);
  float sum = 0.0f, norm = 0.0f, amp = 1.0f;
  for (int i = 0; i < octaves; ++i) {
    sum += noise_kernel(family, q.x, q.y, q.z, seed + uint(i) * 1013u) * amp;
    norm += amp;
    amp *= gain;
    q *= lacunarity;
  }
  return norm > 0.0f ? sum / norm : 0.0f;
}

inline float srgb_to_linear(float s) {
  if (s <= 0.04045f) return s / 12.92f;
  return pow((s + 0.055f) / 1.055f, 2.4f);
}

// Hardware image sample with the same top-left texel convention and wrap
// semantics as tetopath::sample_image (src/core/material.cpp). The sampler is
// linear with mip filtering; LOD is explicit because implicit derivatives are
// undefined in this divergent kernel (rays in a threadgroup take different
// paths).
//
// Ray-cone mip selection (docs/deep-dive/apple-silicon-kernel, item 8).
// `tex_fp` is the texture-space footprint of the pixel in texels per unit of
// normalized coordinate: 0 means "no cone" and keeps the historical level 0
// (the CPU oracle's manual bilinear path). Otherwise the explicit LOD is
// log2(footprint * longest_side), clamped to the chain. M4 evaluates mip
// gradients in the sampler for free; this host-side footprint is what the
// sampler needs in a divergent path-tracing kernel.
inline float3 sample_image(device const ImageDesc *descs,
                           constant ImageTextures &textures, int idx, int count,
                           float u, float v, int wrap, float tex_fp = 0.0f) {
  if (idx < 0 || idx >= count || idx >= TETOPATH_MAX_IMAGES)
    return float3(1.0f, 0.0f, 1.0f);
  const ImageDesc d = descs[idx];
  if (d.width <= 0 || d.height <= 0) return float3(1.0f, 0.0f, 1.0f);
  // Compile-time samplers: linear filtering with a mip chain, repeat or
  // clamp-to-edge. They are constants, so no sampler argument-buffer indexing
  // (tier-dependent) and no host sampler state is involved.
  constexpr sampler repeat_sampler(coord::normalized, address::repeat,
                                   filter::linear, mip_filter::linear);
  constexpr sampler clamp_sampler(coord::normalized, address::clamp_to_edge,
                                  filter::linear, mip_filter::linear);
  const sampler s = wrap == 1 ? clamp_sampler : repeat_sampler;
  float lod = 0.0f;
  if (tex_fp > 0.0f) {
    const float longest = float(max(d.width, d.height));
    // The chain ends at 1x1, so that is the coarsest legal level.
    lod = min(max(0.0f, log2(tex_fp * longest)), log2(longest));
  }
  // TEMP DIAG removed: the diagnostic colour stood in for every image sample
  // and broke the CPU/Metal texture gate (left over from the 97133cc cone-LOD
  // checkpoint).
  return textures.tex[idx].sample(s, float2(u, v), level(lod)).xyz;
}

// q = Rz(rot.z) * Ry(rot.y) * Rx(rot.x) * (p * scale) + offset.
inline float3 texture_space(device const Texture &t, float3 p) {
  float3 q = p * t.scale.xyz;
  float rx = t.rot.x, ry = t.rot.y, rz = t.rot.z;
  float c = cos(rx), s = sin(rx);
  float ty = q.y * c - q.z * s;
  float tz = q.y * s + q.z * c;
  q.y = ty;
  q.z = tz;
  c = cos(ry);
  s = sin(ry);
  float tx = q.x * c + q.z * s;
  tz = -q.x * s + q.z * c;
  q.x = tx;
  q.z = tz;
  c = cos(rz);
  s = sin(rz);
  tx = q.x * c - q.y * s;
  ty = q.x * s + q.y * c;
  q.x = tx;
  q.y = ty;
  return q + t.offset.xyz;
}

inline float scratch_hash(uint v) {
  return float(pcg_hash(v)) * (1.0f / 4294967295.0f);
}

// TexScratches (mirrors eval_scratches_color in src/core/material.cpp).
inline float3 eval_scratches(device const Texture &t, float2 p) {
  const float rot = t.b.w;
  const float cr = cos(rot), sr = sin(rot);
  float x = p.x * cr + p.y * sr;
  float y = -p.x * sr + p.y * cr;
  int layers = int(t.params.x);
  if (layers < 1) layers = 1;
  if (layers > 8) layers = 8;
  float freq = t.params.y;
  if (!(freq > 1e-4f)) freq = 1e-4f;
  float steps = t.params.z;
  if (steps < 1e-3f) steps = 1e-3f;
  if (steps > 1.0f) steps = 1.0f;
  const float curvature = t.b.x;
  const uint seed = uint(t.params.w);
  float mask = 0.0f;
  for (int i = 0; i < layers; ++i) {
    const float fi = float(i);
    const float a = fi * 0.37f;
    const float ca = cos(a), sa = sin(a);
    const float lx = x * ca + y * sa;
    const float ly = -x * sa + y * ca;
    const float f = freq * (1.0f + fi * steps);
    const float yy = ly * f + fi * 0.618f;
    const float row = floor(yy);
    const float ry = yy - row;
    const uint row_key = uint(int(row) & 0x7fffffff) * 7919u + uint(i) * 1013u;
    const float center = scratch_hash(seed + row_key);
    const float bend =
        curvature * (2.0f * scratch_hash(seed + row_key * 3u + 17u) - 1.0f);
    const float d = fabs(ry - (0.2f + 0.6f * center + 0.1f * bend));
    const float half_width = 0.03f;
    float line = (half_width - d) / (half_width * 0.5f);
    line = max(0.0f, min(1.0f, line));
    line = line * line * (3.0f - 2.0f * line);
    const float seg = floor(lx * f * 3.0f);
    const uint seg_key = uint(int(seg) & 0x7fffffff) * 131u + uint(i) * 3571u;
    if (scratch_hash(seed + seg_key) < 0.25f) line = 0.0f;
    mask += line;
  }
  mask = max(0.0f, min(1.0f, mask / float(layers)));
  return t.a.xyz * mask;
}

// Texture space is object space for meshes (the host bakes placement and
// carries the inverse in MeshRef) and scene space for analytic shapes. An
// invalid texture index means the channel is inline.
//
// `uv_fp` is the pixel footprint in UV units and `obj_fp` the same footprint
// in object units, both from the transport's ray cone. They are 0 when no
// cone is available (analytic hits, caustic/photon kernels), which keeps the
// historical level-0 sampling.
inline float3 eval_texture(device const Texture *textures, int idx, int count,
                           float3 object_p, float2 uv,
                           device const ImageDesc *images,
                           constant ImageTextures &image_textures,
                           int image_count, float3 inline_value,
                           float uv_fp = 0.0f, float obj_fp = 0.0f) {
  if (idx < 0 || idx >= count) return inline_value;
  device const Texture &t = textures[idx];
  const int kind = int(t.a.w);
  if (kind < 0) return inline_value;
  if (kind == 0) return t.a.xyz;

  const int projection = int(t.extra.w + 0.5f);
  const float3 p = projection == 1 ? float3(uv.x, uv.y, 0.0f) : object_p;
  const float3 q = texture_space(t, p);
  if (kind == 1) {
    int parity = int(floor(q.x)) + int(floor(q.y)) + int(floor(q.z));
    return (parity & 1) ? t.b.xyz : t.a.xyz;
  }
  if (kind == 3) {
    const int image = int(t.extra.x + 0.5f);
    if (image < 0 || image >= image_count) return t.a.xyz;
    const int wrap = int(t.extra.y + 0.5f);
    // Map the pixel footprint into q. UV projection is already normalized;
    // object projection is scaled in x/y (the rotation is orthonormal).
    const float tex_fp =
        projection == 1
            ? uv_fp
            : obj_fp * max(fabs(t.scale.x), fabs(t.scale.y));
    float3 c = sample_image(images, image_textures, image, image_count, q.x,
                            q.y, wrap, tex_fp);
    if (int(t.extra.z + 0.5f) == 0) {
      c = float3(srgb_to_linear(c.x), srgb_to_linear(c.y),
                 srgb_to_linear(c.z));
    }
    return c;
  }
  if (kind == 4) return eval_scratches(t, q.xy);
  const float n = eval_noise_family(t, q);
  return mix(t.a.xyz, t.b.xyz, n);
}

inline float eval_texture_scalar(device const Texture *textures, int idx, int count,
                                 float3 object_p, float2 uv,
                                 device const ImageDesc *images,
                                 constant ImageTextures &image_textures,
                                 int image_count, float inline_value,
                                 float uv_fp = 0.0f, float obj_fp = 0.0f) {
  return eval_texture(textures, idx, count, object_p, uv, images, image_textures,
                      image_count, float3(inline_value), uv_fp, obj_fp).x;
}

// ── P5 Shader Tree layer evaluation (docs/design/46 §9.5) ─────────────────
//
// Mirrors tetopath::eval_layer_color/eval_layer_scalar exactly. The host emits
// one pre-order stream per material; group begin/end ops expose the recursive
// structure (normal groups multiply inherited coverage, non-normal groups
// evaluate children from the blend's neutral value then compose). A scalar
// effect is evaluated through the same float3 path with a broadcast leaf,
// because every blend is linear per component.
#define TETOPATH_MAX_LAYER_FRAMES 66

struct LayerFrame {
  float3 saved;
  float3 color;
  float value;
  float cov;
  float inherited;
  int blend;
  int effect;
  int texture;
  int has_effect;
  int normal;
  int saved_resolved;
  int level_end;
};

inline float3 layer_blend_value(float3 base, float3 v, int blend, float cov) {
  if (blend == 0) return base * (1.0f - cov) + v * cov;
  if (blend == 1) return base * (1.0f + (v - 1.0f) * cov);
  if (blend == 2) return base + v * cov;
  return 1.0f - (1.0f - base) * (1.0f - v * cov);
}

inline float3 layer_neutral_value(int blend, float3 base) {
  if (blend == 1) return float3(1.0f);
  if (blend == 2 || blend == 3) return float3(0.0f);
  return base;
}

inline float layer_mask_coverage(device const Texture *textures, int mask,
                                 int texture_count, float3 object_p, float2 uv,
                                 device const ImageDesc *images,
                                 constant ImageTextures &image_textures,
                                 int image_count, float uv_fp, float obj_fp) {
  if (mask < 0) return 1.0f;
  const float v = eval_texture_scalar(textures, mask, texture_count, object_p,
                                      uv, images, image_textures, image_count,
                                      1.0f, uv_fp, obj_fp);
  return clamp(v, 0.0f, 1.0f);
}

inline float3 layer_leaf_value(int effect, int texture, float3 color,
                               float value, device const Texture *textures,
                               int texture_count, float3 object_p, float2 uv,
                               device const ImageDesc *images,
                               constant ImageTextures &image_textures,
                               int image_count, float uv_fp, float obj_fp) {
  if (texture >= 0) {
    if (effect == 0) {
      return eval_texture(textures, texture, texture_count, object_p, uv,
                          images, image_textures, image_count, color, uv_fp,
                          obj_fp);
    }
    return float3(eval_texture_scalar(textures, texture, texture_count,
                                      object_p, uv, images, image_textures,
                                      image_count, value, uv_fp, obj_fp));
  }
  return effect == 0 ? color : float3(value);
}

inline float3 eval_layer_ops(device const LayerOp *ops, int offset, int count,
                             int effect, float3 base,
                             device const Texture *textures, int texture_count,
                             float3 object_p, float2 uv,
                             device const ImageDesc *images,
                             constant ImageTextures &image_textures,
                             int image_count, float uv_fp, float obj_fp) {
  float3 value = base;
  int resolved = 0;
  float inherited = 1.0f;
  thread LayerFrame frames[TETOPATH_MAX_LAYER_FRAMES];
  int depth = 0;
  int i = offset;
  const int end = offset + count;
  while (i < end) {
    device const LayerOp &op = ops[i];
    if (op.kind == 1) {
      --depth;
      thread LayerFrame &fr = frames[depth];
      if (!fr.normal) {
        value = layer_blend_value(fr.saved, value, fr.blend, fr.cov);
        resolved = fr.saved_resolved;
      }
      if (fr.has_effect && fr.effect == effect) {
        const float3 leaf =
            layer_leaf_value(fr.effect, fr.texture, fr.color, fr.value,
                             textures, texture_count, object_p, uv, images,
                             image_textures, image_count, uv_fp, obj_fp);
        value = layer_blend_value(value, leaf, fr.blend, fr.cov);
        if (fr.blend == 0 && fr.cov >= 1.0f - 1e-7f) resolved = 1;
      }
      inherited = fr.inherited;
      ++i;
      continue;
    }
    if (resolved) {
      // A full-coverage normal layer resolves this effect: skip the rest of
      // the current sibling level, exactly like the CPU recursion returning.
      if (op.kind == 0) {
        i = op.jump + 1;
      } else {
        i = (depth == 0) ? end : frames[depth - 1].level_end;
      }
      continue;
    }
    const float cov = inherited * clamp(op.opacity, 0.0f, 1.0f) *
                      layer_mask_coverage(textures, op.mask, texture_count,
                                          object_p, uv, images, image_textures,
                                          image_count, uv_fp, obj_fp);
    if (!(cov > 0.0f)) {
      i = (op.kind == 0) ? op.jump + 1 : i + 1;
      continue;
    }
    if (op.kind == 0) {
      thread LayerFrame &fr = frames[depth];
      fr.saved = value;
      fr.color = op.color.xyz;
      fr.value = op.value;
      fr.cov = cov;
      fr.inherited = inherited;
      fr.blend = op.blend;
      fr.effect = op.effect;
      fr.texture = op.texture;
      fr.has_effect = op.has_effect;
      fr.normal = op.blend == 0 ? 1 : 0;
      fr.saved_resolved = resolved;
      fr.level_end = op.jump;
      ++depth;
      if (fr.normal) {
        inherited = cov;
      } else {
        value = layer_neutral_value(op.blend, value);
        resolved = 0;
        inherited = 1.0f;
      }
      ++i;
      continue;
    }
    if (op.has_effect && op.effect == effect) {
      const float3 leaf =
          layer_leaf_value(op.effect, op.texture, op.color.xyz, op.value,
                           textures, texture_count, object_p, uv, images,
                           image_textures, image_count, uv_fp, obj_fp);
      value = layer_blend_value(value, leaf, op.blend, cov);
      if (op.blend == 0 && cov >= 1.0f - 1e-7f) resolved = 1;
    }
    ++i;
  }
  return clamp(value, 0.0f, 1.0f);
}

// ── Phase B3 bump/normal maps (docs/design/19 §3) ──────────────────────────
// Tangent frame from the hit triangle's UV derivatives, the same construction
// as tetopath::detail_tangent_frame. `n` is the shading normal the frame is
// orthonormalized against; lu/lv are |dP/du|/|dP/dv|.
inline bool detail_tangent_frame(device const TriGeom &g,
                                 device const TriShade &s, float3 n,
                                 thread float3 &t_out, thread float3 &b_out,
                                 thread float &lu_out, thread float &lv_out) {
  const float3 e1 = g.v1.xyz - g.v0.xyz;
  const float3 e2 = g.v2.xyz - g.v0.xyz;
  const float2 d1 = s.uv1 - s.uv0;
  const float2 d2 = s.uv2 - s.uv0;
  const float det = d1.x * d2.y - d2.x * d1.y;
  if (fabs(det) < 1e-12f) return false;
  const float3 t = (e1 * d2.y - e2 * d1.y) * (1.0f / det);
  const float3 b = (e2 * d1.x - e1 * d2.x) * (1.0f / det);
  const float lu = length(t);
  const float lv = length(b);
  if (!(lu > 1e-12f) || !(lv > 1e-12f)) return false;
  const float3 tn = t - n * dot(n, t);
  const float3 bn = b - n * dot(n, b);
  const float tn_len = length(tn);
  const float bn_len = length(bn);
  if (!(tn_len > 1e-12f) || !(bn_len > 1e-12f)) return false;
  t_out = tn * (1.0f / tn_len);
  b_out = bn * (1.0f / bn_len);
  lu_out = lu;
  lv_out = lv;
  return true;
}

// UV units per object unit for a hit triangle: the larger of |dUV/dP| on the
// two tangent axes. Used by the ray-cone footprint (item 8); 0 when the
// triangle has a degenerate UV parameterization.
inline bool uv_gradient(device const TriGeom &g, device const TriShade &s,
                        thread float3 *dPdu, thread float3 *dPdv) {
  const float3 e1 = g.v1.xyz - g.v0.xyz;
  const float3 e2 = g.v2.xyz - g.v0.xyz;
  const float2 d1 = s.uv1 - s.uv0;
  const float2 d2 = s.uv2 - s.uv0;
  const float det = d1.x * d2.y - d2.x * d1.y;
  if (fabs(det) < 1e-12f) return false;
  *dPdu = (e1 * d2.y - e2 * d1.y) * (1.0f / det);
  *dPdv = (e2 * d1.x - e1 * d2.x) * (1.0f / det);
  return length(*dPdu) > 1e-12f && length(*dPdv) > 1e-12f;
}

inline float uv_footprint_scale(device const TriGeom &g,
                                device const TriShade &s) {
  float3 tpu, tpv;
  if (!uv_gradient(g, s, &tpu, &tpv)) return 0.0f;
  return max(1.0f / length(tpu), 1.0f / length(tpv));
}

// OSL hit payload shared by the Stage A and Stage B dispatch paths. Kept out
// of the transport loop so a closure program and a surface program receive the
// exact same object-space globals and differential block.
inline OslHit make_osl_hit(Hit best, float3 object_p, float3 ray_d,
                           device const MeshRef *meshes, int mesh_count,
                           device const TriGeom *tri_geom,
                           device const TriShade *tri_shade, float cone,
                           float half_h, float inv_res_y, uint raytype,
                           float4 cam_pos, float4 cam_fwd, float4 cam_right,
                           float4 cam_up) {
  OslHit oh;
  float3 n_world = best.n;
  if (best.mesh >= 0 && best.mesh < mesh_count &&
      meshes[best.mesh].smooth_shading != 0)
    n_world = best.sn;
  float3 n_obj = n_world;
  float3 ng_obj = best.n;
  float3 i_obj = ray_d;
  if (best.mesh >= 0 && best.mesh < mesh_count) {
    device const MeshRef &mr = meshes[best.mesh];
    n_obj = float3(dot(mr.i0.xyz, n_world), dot(mr.i1.xyz, n_world),
                   dot(mr.i2.xyz, n_world));
    ng_obj = float3(dot(mr.i0.xyz, best.n), dot(mr.i1.xyz, best.n),
                    dot(mr.i2.xyz, best.n));
    i_obj = float3(dot(mr.i0.xyz, ray_d), dot(mr.i1.xyz, ray_d),
                   dot(mr.i2.xyz, ray_d));
  }
  oh.P = object_p;
  oh.N = normalize_or(n_obj, float3(0.0f, 0.0f, 1.0f));
  oh.Ng = normalize_or(ng_obj, oh.N);
  oh.I = normalize_or(i_obj, float3(0.0f, 0.0f, -1.0f));
  oh.u = best.uv.x;
  oh.v = best.uv.y;
  oh.time = 0.0f;
  oh.dPdx = float3(0.0f);
  oh.dPdy = float3(0.0f);
  oh.dudx = 0.0f;
  oh.dudy = 0.0f;
  oh.dvdx = 0.0f;
  oh.dvdy = 0.0f;
  oh.dPdu = float3(0.0f);
  oh.dPdv = float3(0.0f);
  oh.raytype = raytype;
  // O2 named-space projections. Mesh hits carry the inverse scene transform in
  // MeshRef (world→object); analytic shapes are already in world space, so
  // their object rows are identity. Camera space looks down -z.
  oh.w2o0 = float4(1.0f, 0.0f, 0.0f, 0.0f);
  oh.w2o1 = float4(0.0f, 1.0f, 0.0f, 0.0f);
  oh.w2o2 = float4(0.0f, 0.0f, 1.0f, 0.0f);
  if (best.mesh >= 0 && best.mesh < mesh_count) {
    device const MeshRef &mr = meshes[best.mesh];
    oh.w2o0 = mr.i0;
    oh.w2o1 = mr.i1;
    oh.w2o2 = mr.i2;
  }
  const float3 cam_p = cam_pos.xyz;
  const float3 cam_r = cam_right.xyz;
  const float3 cam_u = cam_up.xyz;
  const float3 cam_f = cam_fwd.xyz;
  oh.w2c0 = float4(cam_r, -dot(cam_r, cam_p));
  oh.w2c1 = float4(cam_u, -dot(cam_u, cam_p));
  oh.w2c2 = float4(-cam_f, dot(cam_f, cam_p));
  if (best.tri >= 0 && best.mesh >= 0 && best.mesh < mesh_count) {
    float3 dPdu, dPdv;
    if (uv_gradient(tri_geom[best.tri], tri_shade[best.tri], &dPdu, &dPdv)) {
      oh.dPdu = dPdu;
      oh.dPdv = dPdv;
      const float osl_cone = cone > 0.0f ? cone : 2.0f * half_h * inv_res_y;
      const float cos_theta = max(fabs(dot(ray_d, best.n)), 0.125f);
      const float world_fp = osl_cone * best.t / cos_theta;
      device const MeshRef &mr = meshes[best.mesh];
      const float obj_scale = max(
          length(mr.i0.xyz), max(length(mr.i1.xyz), length(mr.i2.xyz)));
      const float obj_fp = world_fp * obj_scale;
      const float lu = length(dPdu);
      const float lv = length(dPdv);
      const float3 t = dPdu * (1.0f / lu);
      const float3 b = dPdv * (1.0f / lv);
      oh.dPdx = t * obj_fp;
      oh.dPdy = b * obj_fp;
      oh.dudx = obj_fp * dot(t, dPdu) / (lu * lu);
      oh.dudy = obj_fp * dot(b, dPdu) / (lu * lu);
      oh.dvdx = obj_fp * dot(t, dPdv) / (lv * lv);
      oh.dvdy = obj_fp * dot(b, dPdv) / (lv * lv);
    }
  }
  return oh;
}

// Half a texel for image maps, a fixed UV fraction for procedurals; mirrors
// tetopath::detail_epsilon.
inline float detail_epsilon(device const Texture &t,
                            device const ImageDesc *images, int image_count) {
  const int image = int(t.extra.x + 0.5f);
  if (int(t.a.w + 0.5f) == 3 && image >= 0 && image < image_count) {
    const int longest = max(images[image].width, images[image].height);
    if (longest > 0) return 0.5f / float(longest);
  }
  return 1.0f / 1024.0f;
}

inline float3 eval_shading_normal(
    device const Material &mat, bool coat, float3 n,
    device const TriGeom *geom, device const TriShade *shade, int tri_index,
    float3 object_p, float2 uv, device const Texture *textures,
    int texture_count, device const ImageDesc *images,
    constant ImageTextures &image_textures, int image_count,
    float uv_fp = 0.0f, float obj_fp = 0.0f) {
  const int bump_idx = coat ? mat.coat_bump_tex : mat.bump_tex;
  const int normal_idx = coat ? mat.coat_normal_tex : mat.normal_tex;
  const float strength = coat ? mat.detail.z : mat.detail.x;
  const float normal_scale = coat ? mat.detail.w : mat.detail.y;
  const bool use_bump =
      bump_idx >= 0 && bump_idx < texture_count && strength != 0.0f;
  const bool use_normal = normal_idx >= 0 && normal_idx < texture_count;
  if ((!use_bump && !use_normal) || tri_index < 0) return n;

  device const TriGeom &g = geom[tri_index];
  device const TriShade &s = shade[tri_index];
  float3 t, b;
  float lu, lv;
  if (!detail_tangent_frame(g, s, n, t, b, lu, lv)) return n;

  float3 result = n;
  if (use_bump) {
    device const Texture &bt = textures[bump_idx];
    const float eps = detail_epsilon(bt, images, image_count);
    const float h_u_plus = eval_texture_scalar(
        textures, bump_idx, texture_count, object_p,
        float2(uv.x + eps, uv.y), images, image_textures, image_count, 0.0f,
        uv_fp, obj_fp);
    const float h_u_minus = eval_texture_scalar(
        textures, bump_idx, texture_count, object_p,
        float2(uv.x - eps, uv.y), images, image_textures, image_count, 0.0f,
        uv_fp, obj_fp);
    const float h_v_plus = eval_texture_scalar(
        textures, bump_idx, texture_count, object_p,
        float2(uv.x, uv.y + eps), images, image_textures, image_count, 0.0f,
        uv_fp, obj_fp);
    const float h_v_minus = eval_texture_scalar(
        textures, bump_idx, texture_count, object_p,
        float2(uv.x, uv.y - eps), images, image_textures, image_count, 0.0f,
        uv_fp, obj_fp);
    const float gu =
        (h_u_plus - h_u_minus) / (2.0f * eps) * strength / lu;
    const float gv =
        (h_v_plus - h_v_minus) / (2.0f * eps) * strength / lv;
    result = normalize(n - t * gu - b * gv);
  }

  if (use_normal) {
    const float3 c = eval_texture(textures, normal_idx, texture_count,
                                  object_p, uv, images, image_textures,
                                  image_count, float3(0.5f, 0.5f, 1.0f),
                                  uv_fp, obj_fp);
    const float x = (2.0f * c.x - 1.0f) * normal_scale;
    const float y = (2.0f * c.y - 1.0f) * normal_scale;
    const float z = 2.0f * c.z - 1.0f;
    if (x == 0.0f && y == 0.0f) return result;
    result = normalize(t * x + b * y + result * z);
  }
  return result;
}

inline float3 sun_brdf(const float3 n, const float3 l, const float3 v,
                       int model, float metalness, const float3 albedo,
                       float roughness,
                       const float3 specular, float diffuse_scale,
                       int diffuse_model, float diffuse_roughness,
                       const float3 sheen_color, float sheen,
                       float sheen_roughness, float coat, float coat_roughness,
                       float coat_ior, float coat_darkening,
                       const float3 coat_n) {
  const float ndl = max(0.0f, dot(n, l));
  if (ndl <= 0.0f) return float3(0.0f);
  const float ndv = clamp(dot(n, v), 0.0f, 1.0f);
  // MaterialX metalness blends a dielectric and a metal lobe. Legacy
  // Diffuse/Metal materials keep metalness 0 and are bit-for-bit unchanged.
  const float metal = model == 1 ? 1.0f : clamp(metalness, 0.0f, 1.0f);
  // Coat darkening: linear attenuation of the layers under the coat. Exactly
  // 1.0 at the default coat = 0 (docs/architecture/11 §4).
  const float base_scale = 1.0f - coat * coat_darkening;

  // Fast path: the common Lambert-only hit skips microfacet setup, the
  // half-vector normalize, and every layer branch.
  if (model == 0 && diffuse_model == 0 && sheen <= 0.0f && coat <= 0.0f) {
    return albedo * (ndl / TETOPATH_PI) * diffuse_scale * base_scale;
  }

  float3 base = float3(0.0f);
  if (model != 1) {
    const float3 diffuse_albedo = albedo * (1.0f - metal);
    if (diffuse_model == 1 && diffuse_roughness > 0.0f) {
      // Oren-Nayar (Phase B2a, docs/architecture/10 §4): the standard A+B
      // simplification with tetopath's sigma mapping, mirrored from the CPU.
      const float sigma = diffuse_roughness * (TETOPATH_PI / 2.0f);
      const float sigma2 = sigma * sigma;
      const float A = 1.0f - sigma2 / (2.0f * (sigma2 + 0.33f));
      const float B = 0.45f * sigma2 / (sigma2 + 0.09f);
      const float3 lp = l - n * ndl;
      const float3 vp = v - n * ndv;
      const float lp_len = length(lp);
      const float vp_len = length(vp);
      const float cos_phi =
          (lp_len > 0.0f && vp_len > 0.0f)
              ? max(0.0f, dot(lp, vp) / (lp_len * vp_len))
              : 0.0f;
      const float sin_tan = sqrt(1.0f - ndl * ndl) *
                            sqrt(1.0f - ndv * ndv) / max(ndl, ndv);
      base = diffuse_albedo * (1.0f / TETOPATH_PI) *
             (A + B * cos_phi * sin_tan) * ndl * diffuse_scale;
    } else {
      base = diffuse_albedo * (ndl / TETOPATH_PI) * diffuse_scale;
    }
  }

  // The base specular lobe and the coat share the same half vector when the
  // coat normal is unperturbed (the default). A mapped coat has its own terms.
  const bool has_spec = model != 0 || metal > 0.0f;
  const bool has_coat = coat > 0.0f;
  const bool coat_same =
      coat_n.x == n.x && coat_n.y == n.y && coat_n.z == n.z;
  float3 hv = float3(0.0f);
  float ndh = 0.0f, vdh = 0.0f;
  if (has_spec || has_coat) {
    hv = normalize(v + l);
    ndh = max(0.0f, dot(n, hv));
    vdh = max(0.0f, dot(v, hv));
  }

  if (has_spec) {
    float a = max(1e-3f, roughness * roughness);
    float a2 = a * a;
    float dt = (ndh * ndh) * (a2 - 1.0f) + 1.0f;
    float D = a2 / (TETOPATH_PI * dt * dt);
    float G = 2.0f * ndh / (vdh + a2 * (1.0f - vdh * vdh) + 1e-9f);
    float3 F0 = model == 1 ? albedo : specular;
    if (model == 2 && metal > 0.0f) {
      F0 = F0 + (albedo - F0) * metal;
    }
    float3 F = F0 + (float3(1.0f) - F0) * pow5(1.0f - vdh);
    base += F * (D * G * ndl);
  }
  base *= base_scale;

  // Sheen (docs/architecture/11 §3): bounded grazing lobe; p maps rough 1 to
  // a broad wash and smooth 0 to a tight rim. fast::pow is shading-only; the
  // intersection/transport math stays precise.
  if (sheen > 0.0f) {
    const float p = 1.0f + 4.0f * (1.0f - sheen_roughness);
    const float g_v = fast::pow(1.0f - ndv, p);
    base += sheen_color * (sheen * g_v * (ndl / TETOPATH_PI) * base_scale);
  }

  // Coat (docs/architecture/11 §4, docs/design/19 §3): dielectric GGX with its
  // own roughness and IOR, additive on top of the base. The unperturbed case
  // reuses the shared half-vector terms exactly.
  if (has_coat) {
    float coat_ndl = ndl;
    float coat_ndh = ndh;
    float coat_vdh = vdh;
    if (!coat_same) {
      coat_ndl = max(0.0f, dot(coat_n, l));
      if (coat_ndl <= 0.0f) return base;
      const float3 coat_hv = normalize(v + l);
      coat_ndh = max(0.0f, dot(coat_n, coat_hv));
      coat_vdh = max(0.0f, dot(v, coat_hv));
    }
    float a = max(1e-3f, coat_roughness * coat_roughness);
    float a2 = a * a;
    float dt = (coat_ndh * coat_ndh) * (a2 - 1.0f) + 1.0f;
    float D = a2 / (TETOPATH_PI * dt * dt);
    float G = 2.0f * coat_ndh /
              (coat_vdh + a2 * (1.0f - coat_vdh * coat_vdh) + 1e-9f);
    const float F = schlick(schlick_f0(coat_ior), coat_vdh);
    const float lobe = coat * F * D * G * coat_ndl;
    base += float3(lobe);
  }
  return base;
}

// Diffuse/specular separated BRDF for the lighting lab. Mirrors
// direct_brdf_parts in src/core/render.cpp.
inline void direct_brdf_parts(const float3 n, const float3 l, const float3 v,
                              int model, float metalness, const float3 albedo,
                              float roughness,
                              const float3 specular, float diffuse_scale,
                              int diffuse_model, float diffuse_roughness,
                              const float3 sheen_color, float sheen,
                              float sheen_roughness, float coat,
                              float coat_roughness, float coat_ior,
                              float coat_darkening, const float3 coat_n,
                              thread float3 &diffuse,
                              thread float3 &specular_out) {
  float3 diff = float3(0.0f);
  float3 spec = float3(0.0f);
  const float ndl = max(0.0f, dot(n, l));
  if (ndl > 0.0f) {
    const float ndv = max(0.0f, min(1.0f, dot(n, v)));
    const float base_scale = 1.0f - coat * coat_darkening;
    const float metal = model == 1 ? 1.0f : clamp(metalness, 0.0f, 1.0f);
    if (model != 1) {
      const float3 diffuse_albedo = albedo * (1.0f - metal);
      if (diffuse_model == 1 && diffuse_roughness > 0.0f) {
        const float sigma = diffuse_roughness * (TETOPATH_PI / 2.0f);
        const float sigma2 = sigma * sigma;
        const float A = 1.0f - sigma2 / (2.0f * (sigma2 + 0.33f));
        const float B = 0.45f * sigma2 / (sigma2 + 0.09f);
        const float3 lp = l - n * ndl;
        const float3 vp = v - n * ndv;
        const float lp_len = length(lp), vp_len = length(vp);
        const float cos_phi =
            (lp_len > 0.0f && vp_len > 0.0f)
                ? max(0.0f, dot(lp, vp) / (lp_len * vp_len))
                : 0.0f;
        const float sin_tan = sqrt(1.0f - ndl * ndl) *
                              sqrt(1.0f - ndv * ndv) / max(ndl, ndv);
        diff = diffuse_albedo * (1.0f / TETOPATH_PI) *
               (A + B * cos_phi * sin_tan) * ndl * diffuse_scale;
      } else {
        diff = diffuse_albedo * (ndl / TETOPATH_PI) * diffuse_scale;
      }
    }
    if (model != 0 || metal > 0.0f || coat > 0.0f) {
      const float3 hv = normalize(v + l);
      const float ndh = max(0.0f, dot(n, hv));
      const float vdh = max(0.0f, dot(v, hv));
      if (model != 0 || metal > 0.0f) {
        const float a = max(1e-3f, roughness * roughness);
        const float a2 = a * a;
        const float dt = (ndh * ndh) * (a2 - 1.0f) + 1.0f;
        const float D = a2 / (TETOPATH_PI * dt * dt);
        const float G =
            2.0f * ndh / (vdh + a2 * (1.0f - vdh * vdh) + 1e-9f);
        float3 F0 =
            model == 1 ? albedo : specular;
        if (model == 2 && metal > 0.0f) {
          F0 = F0 + (albedo - F0) * metal;
        }
        const float3 F = F0 + (float3(1.0f) - F0) * pow5(1.0f - vdh);
        spec = F * (D * G * ndl);
      }
      if (coat > 0.0f) {
        const float coat_ndl = max(0.0f, dot(coat_n, l));
        if (coat_ndl > 0.0f) {
          const float3 coat_hv = normalize(v + l);
          const float coat_ndh = max(0.0f, dot(coat_n, coat_hv));
          const float coat_vdh = max(0.0f, dot(v, coat_hv));
          const float a = max(1e-3f, coat_roughness * coat_roughness);
          const float a2 = a * a;
          const float dt = (coat_ndh * coat_ndh) * (a2 - 1.0f) + 1.0f;
          const float D = a2 / (TETOPATH_PI * dt * dt);
          const float G = 2.0f * coat_ndh /
                          (coat_vdh + a2 * (1.0f - coat_vdh * coat_vdh) +
                           1e-9f);
          const float F = schlick(schlick_f0(coat_ior), coat_vdh);
          const float lobe = coat * F * D * G * coat_ndl;
          spec += float3(lobe);
        }
      }
    }
    if (sheen > 0.0f) {
      const float p = 1.0f + 4.0f * (1.0f - sheen_roughness);
      const float g_v = pow(1.0f - ndv, p);
      diff += sheen_color * (sheen * g_v * (ndl / TETOPATH_PI));
    }
    diff *= base_scale;
    spec *= base_scale;
  }
  diffuse = diff;
  specular_out = spec;
}

// The fixed path's dielectric F0. MaterialX's Specular Tint lives in
// `specular.rgb`; a texture, P5 layer or OSL program supplies a scalar, and a
// transmissive hit uses the IOR-derived Fresnel value. The tint (relative to
// the brightest channel) scales either scalar source.
inline float3 fixed_specular_f0(device const Material &mat, float specular,
                                bool trans) {
  const float brightest =
      max(max(mat.specular.x, mat.specular.y), max(mat.specular.z, 1e-6f));
  const float3 tint = mat.specular.xyz / brightest;
  if (trans) return float3(schlick_f0(mat.media.x)) * tint;
  const bool scalar =
      mat.specular_tex >= 0 || mat.layers.y > 0 || mat.shader.x >= 0;
  return scalar ? float3(specular) : mat.specular.xyz;
}

// ── B2b6: OSL diffuse+microfacet per-lobe mixture ───────────────────────────//
// The fixed path samples a metal lobe with a legacy jittered gather and has no
// explicit density, so a packet with both a diffuse and a microfacet lobe
// cannot reuse it. B2b6 samples the two lobes per lane: pick diffuse with
// probability p from their luminance, sample cosine or GGX, evaluate the
// *summed* BRDF at the chosen direction, and divide by the mixture density
// p*cos/pi + (1-p)*pdf_ggx. The same density is the MIS pdf for NEE and the
// emission gather, so the estimator stays consistent without a second path.
inline float osl_ggx_d(float ndh, float a2) {
  const float dt = (ndh * ndh) * (a2 - 1.0f) + 1.0f;
  return a2 / (TETOPATH_PI * dt * dt);
}

inline float osl_ggx_g(float ndh, float vdh, float a2) {
  return 2.0f * ndh / (vdh + a2 * (1.0f - vdh * vdh) + 1e-9f);
}

// f * (n·l) for the fixed path's metal lobe, mirrored from sun_brdf model 1.
inline float3 osl_metal_brdf_ndl(const float3 n, const float3 l,
                                 const float3 v, const float3 f0,
                                 float roughness) {
  const float ndl = max(0.0f, dot(n, l));
  if (ndl <= 0.0f) return float3(0.0f);
  const float3 hv_raw = v + l;
  if (length(hv_raw) < 1e-6f) return float3(0.0f);
  const float3 hv = normalize(hv_raw);
  const float ndh = max(0.0f, dot(n, hv));
  const float vdh = max(0.0f, dot(v, hv));
  const float a = max(1e-3f, roughness * roughness);
  const float a2 = a * a;
  const float D = osl_ggx_d(ndh, a2);
  const float G = osl_ggx_g(ndh, vdh, a2);
  const float3 F = f0 + (float3(1.0f) - f0) * pow5(1.0f - vdh);
  return F * (D * G * ndl);
}

// f * (n·l) for the fixed additive sheen layer (B2b5/B2b8), mirrored from
// `sun_brdf`'s sheen term. The lobe is independent of the light direction
// except for n·l, so it can ride along with any sampled base lobe.
inline float3 osl_sheen_brdf_ndl(const float3 n, const float3 l, const float3 v,
                                 const float3 sheen, float sheen_roughness) {
  const float ndl = max(0.0f, dot(n, l));
  if (ndl <= 0.0f) return float3(0.0f);
  const float ndv = clamp(dot(n, v), 0.0f, 1.0f);
  const float p = 1.0f + 4.0f * (1.0f - sheen_roughness);
  const float g_v = fast::pow(1.0f - ndv, p);
  return sheen * (g_v * (ndl / TETOPATH_PI));
}

// f * (n·l) for the two-lobe mixture: Lambert diffuse + metal GGX, plus the
// additive sheen layer when the packet carries one (B2b8, coloured F0). The
// sheen term is additive and needs no third sampling strategy because the
// diffuse+GGX mixture density covers the whole hemisphere.
inline float3 osl_mix_brdf_ndl(const float3 n, const float3 l, const float3 v,
                               const float3 diffuse, const float3 f0,
                               float roughness, const float3 sheen,
                               float sheen_roughness) {
  const float ndl = max(0.0f, dot(n, l));
  if (ndl <= 0.0f) return float3(0.0f);
  return diffuse * (ndl / TETOPATH_PI) +
         osl_metal_brdf_ndl(n, l, v, f0, roughness) +
         osl_sheen_brdf_ndl(n, l, v, sheen, sheen_roughness);
}

// Solid-angle density of the GGX NDF sampler (same D as sun_brdf model 1).
inline float osl_ggx_pdf(const float3 n, const float3 l, const float3 v,
                         float roughness) {
  const float ndl = dot(n, l);
  if (!(ndl > 0.0f)) return 0.0f;
  const float3 hv_raw = v + l;
  if (length(hv_raw) < 1e-6f) return 0.0f;
  const float3 hv = normalize(hv_raw);
  const float ndh = max(0.0f, dot(n, hv));
  const float vdh = max(0.0f, dot(v, hv));
  if (!(ndh > 0.0f) || !(vdh > 0.0f)) return 0.0f;
  const float a = max(1e-3f, roughness * roughness);
  const float a2 = a * a;
  return osl_ggx_d(ndh, a2) * ndh / (4.0f * vdh);
}

inline float osl_mix_pdf(const float3 n, const float3 l, const float3 v,
                         float p_diffuse, float roughness) {
  const float ndl = max(0.0f, dot(n, l));
  return p_diffuse * (ndl / TETOPATH_PI) +
         (1.0f - p_diffuse) * osl_ggx_pdf(n, l, v, roughness);
}

// Sample the GGX reflection direction and return its solid-angle density.
inline float3 osl_sample_ggx(const float3 n, const float3 v, float roughness,
                             float u1, float u2, thread float &pdf) {
  const float a = max(1e-3f, roughness * roughness);
  const float a2 = a * a;
  const float phi = 2.0f * TETOPATH_PI * u1;
  const float cos_t =
      sqrt(max(0.0f, (1.0f - u2) / (1.0f + (a2 - 1.0f) * u2)));
  const float sin_t = sqrt(max(0.0f, 1.0f - cos_t * cos_t));
  const float3 helper = fabs(n.x) > 0.9f ? float3(0.0f, 1.0f, 0.0f)
                                         : float3(1.0f, 0.0f, 0.0f);
  const float3 t = normalize(cross(helper, n));
  const float3 b = cross(n, t);
  const float3 h = normalize(t * (sin_t * cos(phi)) + b * (sin_t * sin(phi)) +
                             n * cos_t);
  // `v` points away from the surface; reflecting it about h would give the
  // incident direction, so reflect -v to get the outgoing light direction.
  const float3 l = reflect_dir(-v, h);
  pdf = osl_ggx_pdf(n, l, v, roughness);
  return l;
}

// ── B2b13: anisotropic ggx ──────────────────────────────────────────────────
//
// The OSL `microfacet("ggx", N, U, xalpha, yalpha, eta, 0)` lobe is an
// anisotropic GGX conductor. `microfacet`'s 4-arg form keeps the isotropic
// fixed path bit-identical; only `xalpha != yalpha` reaches this model, which
// mirrors OSL's reference renderer: anisotropic D, height-correlated Smith
// masking-shadowing and a Schlick Fresnel consistent with the rest of the
// transport. The tangent azimuth rides in `slot.a.w` so the 400-byte packet
// keeps its layout.
inline void osl_aniso_frame(const float3 n_in, const float3 dPdu,
                            thread float3 &t, thread float3 &b) {
  const float3 n = normalize(n_in);
  const float3 x = dPdu - n * dot(n, dPdu);
  const float xl = length(x);
  if (xl > 1e-12f) {
    t = x * (1.0f / xl);
    b = cross(n, t);
    return;
  }
  // Duff et al. 2017, the same fallback OSL's TangentFrame uses. Analytic
  // planes have no UV tangent, so this is their frame.
  const float sign = n.z >= 0.0f ? 1.0f : -1.0f;
  const float a = -1.0f / (sign + n.z);
  const float c = n.x * n.y * a;
  t = float3(1.0f + sign * n.x * n.x * a, sign * c, -sign * n.x);
  b = float3(c, sign + n.y * n.y * a, -n.y);
}

inline float3 osl_aniso_tangent(const float3 n, const float3 dPdu,
                                const float angle) {
  // Initialized for the same reason as the emitter helper: the transport
  // kernel is pipeline-compiled, and an uninitialized `thread` output can
  // trip the Metal compiler.
  float3 t = float3(0.0f);
  float3 b = float3(0.0f);
  osl_aniso_frame(n, dPdu, t, b);
  return t * cos(angle) + b * sin(angle);
}

inline float3 osl_aniso_local(const float3 n, const float3 t, const float3 w) {
  return float3(dot(w, t), dot(w, cross(n, t)), dot(w, n));
}

inline float3 osl_aniso_world(const float3 n, const float3 t,
                              const float3 local) {
  return t * local.x + cross(n, t) * local.y + n * local.z;
}

inline float osl_aniso_d(const float3 m, const float ax, const float ay) {
  const float c2 = m.z * m.z;
  const float sx = m.x / ax;
  const float sy = m.y / ay;
  const float s2 = sx * sx + sy * sy;
  const float denom = c2 + s2;
  return 1.0f / (TETOPATH_PI * ax * ay * denom * denom + 1e-20f);
}

inline float osl_aniso_lambda(const float3 w, const float ax,
                              const float ay) {
  const float c2 = w.z * w.z;
  const float sx = w.x * ax;
  const float sy = w.y * ay;
  const float s2 = sx * sx + sy * sy;
  const float a2 = c2 / max(s2, 1e-20f);
  return 0.5f * (sqrt(1.0f + 1.0f / max(a2, 1e-20f)) - 1.0f);
}

// f * (n·l) for the anisotropic conductor lobe.
inline float3 osl_aniso_brdf_ndl(const float3 n, const float3 l,
                                 const float3 v, const float3 f0,
                                 const float3 t, const float ax,
                                 const float ay) {
  const float ndl = dot(n, l);
  const float ndv = dot(n, v);
  if (!(ndl > 0.0f) || !(ndv > 0.0f)) return float3(0.0f);
  const float3 hv_raw = v + l;
  if (length(hv_raw) < 1e-6f) return float3(0.0f);
  const float3 vl = osl_aniso_local(n, t, v);
  const float3 ll = osl_aniso_local(n, t, l);
  const float3 hl = osl_aniso_local(n, t, normalize(hv_raw));
  if (!(hl.z > 0.0f)) return float3(0.0f);
  const float D = osl_aniso_d(hl, ax, ay);
  const float lo = osl_aniso_lambda(vl, ax, ay);
  const float li = osl_aniso_lambda(ll, ax, ay);
  const float G2 = 1.0f / (lo + li + 1.0f);
  const float vdh = max(0.0f, dot(vl, hl));
  const float3 F = f0 + (float3(1.0f) - f0) * pow5(1.0f - vdh);
  return F * (D * G2 / (4.0f * max(vl.z, 1e-9f) * max(ll.z, 1e-9f))) * ndl;
}

// Solid-angle density of the anisotropic NDF sampler.
inline float osl_aniso_pdf(const float3 n, const float3 l, const float3 v,
                           const float3 t, const float ax, const float ay) {
  const float ndl = dot(n, l);
  const float ndv = dot(n, v);
  if (!(ndl > 0.0f) || !(ndv > 0.0f)) return 0.0f;
  const float3 hv_raw = v + l;
  if (length(hv_raw) < 1e-6f) return 0.0f;
  const float3 hl = osl_aniso_local(n, t, normalize(hv_raw));
  const float3 vl = osl_aniso_local(n, t, v);
  const float vdh = dot(vl, hl);
  if (!(hl.z > 0.0f) || !(vdh > 0.0f)) return 0.0f;
  return osl_aniso_d(hl, ax, ay) * hl.z / (4.0f * vdh);
}

// Sample the anisotropic NDF (stretch a unit-alpha GGX half-vector), reflect
// the view direction and return the solid-angle density.
inline float3 osl_sample_aniso(const float3 n, const float3 t, const float3 v,
                               const float ax, const float ay, const float u1,
                               const float u2, thread float &pdf) {
  const float phi = 2.0f * TETOPATH_PI * u1;
  const float r = sqrt(max(0.0f, u2));
  const float z = sqrt(max(0.0f, 1.0f - u2));
  const float3 m_local =
      normalize(float3(ax * r * cos(phi), ay * r * sin(phi), z));
  const float3 m = osl_aniso_world(n, t, m_local);
  const float3 l = reflect_dir(-v, m);
  pdf = osl_aniso_pdf(n, l, v, t, ax, ay);
  return l;
}

// ── B2b14: rough dielectric transmission ────────────────────────────────────
//
// `microfacet(..., refract=1)` is OSL's transmissive ggx lobe: the same
// anisotropic D and height-correlated Smith masking-shadowing as the B2b13
// reflection, a dielectric Fresnel term at the sampled micro-normal, and the
// VNDF micro-normal sampler from d'Eon & Heitz. The reference renderer's
// formulas are:
//   ht = -(eta * wi + wo)                 (flip when eta < 1 to keep ht.z > 0)
//   Ft = 1 - fresnel_dielectric(ht·wo, eta)
//   pdf = |cosHI cosHO| eta^2 G1 D / (ht·ht wo.z)
//   f * cos = Ft G2 |cosHI cosHO| eta^2 D / (ht·ht wo.z)
// with G2 = 1/(1+Lambda_o+Lambda_i), G1 = 1/(1+Lambda_o). `eta` is the
// packet's material ior (n_t/n_i on entry); the transport inverts it when the
// ray exits the tracked medium.
inline float osl_copysign(float magnitude, float sign) {
  return sign < 0.0f ? -fabs(magnitude) : fabs(magnitude);
}

// GGX visible-normal slope sample (the compact form used by OSL's GGXDist).
inline float osl_ggx_sample_slope_x(float cos_theta, float randu) {
  const float c = cos_theta < 1e-6f ? 1e-6f : cos_theta;
  const float Q = (1.0f + c) * randu - c;
  const float num = c * sqrt(max(0.0f, (1.0f - c) * (1.0f + c))) -
                    Q * sqrt(max(0.0f, (1.0f - Q) * (1.0f + Q)));
  float den = (Q - c) * (Q + c);
  const float eps = 1.0f / 4294967296.0f;
  if (fabs(den) < eps) den = osl_copysign(eps, den);
  return num / den;
}

// Sample a visible micro-normal in local space, exactly like
// Microfacet::sampleMicronormal in the OSL reference renderer.
inline float3 osl_sample_micronormal(const float3 v_local, const float ax,
                                     const float ay, float u1, float u2) {
  float3 swo = float3(v_local.x * ax, v_local.y * ay, v_local.z);
  const float sl = length(swo);
  swo = sl > 1e-12f ? swo / sl : float3(0.0f, 0.0f, 1.0f);
  const float cos_theta = max(swo.z, 0.0f);
  float cos_phi = 1.0f;
  float sin_phi = 0.0f;
  if (cos_theta < 0.99999f) {
    const float invnorm =
        1.0f / max(sqrt(swo.x * swo.x + swo.y * swo.y), 1e-12f);
    cos_phi = swo.x * invnorm;
    sin_phi = swo.y * invnorm;
  }
  const float sx = osl_ggx_sample_slope_x(cos_theta, u1);
  const float Ru = 1.0f - 2.0f * u2;
  const float u2a = fabs(Ru);
  const float z =
      (u2a * (u2a * (u2a * 0.27385f - 0.73369f) + 0.46341f)) /
      (u2a * (u2a * (u2a * 0.093073f + 0.309420f) - 1.0f) + 0.597999f);
  const float sy = osl_copysign(1.0f, Ru) * z * sqrt(1.0f + sx * sx);
  const float rx = cos_phi * sx - sin_phi * sy;
  const float ry = sin_phi * sx + cos_phi * sy;
  const float mx = rx * ax;
  const float my = ry * ay;
  const float mlen = sqrt(mx * mx + my * my + 1.0f);
  return float3(fabs(mx) < mlen ? -mx / mlen : 1.0f,
                fabs(my) < mlen ? -my / mlen : 1.0f, 1.0f / mlen);
}

// OSL's fresnel_dielectric: reflectance for eta = n_t/n_i, TIR returns 1.
inline float osl_fresnel_dielectric(float cosi, float eta) {
  if (eta == 0.0f) return 1.0f;
  if (cosi < 0.0f) eta = 1.0f / eta;
  const float c = fabs(cosi);
  float g = eta * eta - 1.0f + c * c;
  if (g > 0.0f) {
    g = sqrt(g);
    const float A = (g - c) / (g + c);
    const float B = (c * (g + c) - 1.0f) / (c * (g - c) + 1.0f);
    return 0.5f * A * A * (1.0f + B * B);
  }
  return 1.0f;
}

// Local-space transmission density. `vl` is above the surface, `ll` below.
inline float osl_trans_pdf_local(const float3 vl, const float3 ll,
                                 const float ax, const float ay,
                                 const float eta) {
  if (!(vl.z > 0.0f) || !(ll.z < 0.0f) || !(eta > 0.0f)) return 0.0f;
  const float3 ht_raw = -(eta * ll + vl);
  const float3 ht = eta < 1.0f ? -ht_raw : ht_raw;
  const float hlen2 = dot(ht, ht);
  if (!(hlen2 > 1e-20f)) return 0.0f;
  const float3 Ht = ht * rsqrt(hlen2);
  if (!(Ht.z > 0.0f)) return 0.0f;
  const float cosHO = dot(Ht, vl);
  const float cosHI = dot(Ht, ll);
  const float D = osl_aniso_d(Ht, ax, ay);
  const float lo = osl_aniso_lambda(vl, ax, ay);
  const float G1 = 1.0f / (1.0f + lo);
  return fabs(cosHI * cosHO) * eta * eta * G1 * D / hlen2 / vl.z;
}

// Local-space transmission f * (n·l). `tint` is the closure weight colour.
inline float3 osl_trans_brdf_ndl_local(const float3 vl, const float3 ll,
                                       const float ax, const float ay,
                                       const float eta, const float3 tint) {
  if (!(vl.z > 0.0f) || !(ll.z < 0.0f) || !(eta > 0.0f))
    return float3(0.0f);
  const float3 ht_raw = -(eta * ll + vl);
  const float3 ht = eta < 1.0f ? -ht_raw : ht_raw;
  const float hlen2 = dot(ht, ht);
  if (!(hlen2 > 1e-20f)) return float3(0.0f);
  const float3 Ht = ht * rsqrt(hlen2);
  if (!(Ht.z > 0.0f)) return float3(0.0f);
  const float cosHO = dot(Ht, vl);
  const float Ft = 1.0f - osl_fresnel_dielectric(cosHO, eta);
  if (!(Ft > 0.0f)) return float3(0.0f);
  const float cosHI = dot(Ht, ll);
  const float D = osl_aniso_d(Ht, ax, ay);
  const float lo = osl_aniso_lambda(vl, ax, ay);
  const float li = osl_aniso_lambda(ll, ax, ay);
  const float G2 = 1.0f / (1.0f + lo + li);
  return tint * (Ft * G2 * fabs(cosHI * cosHO) * eta * eta * D / hlen2 / vl.z);
}

inline float osl_trans_pdf(const float3 n, const float3 l, const float3 v,
                           const float3 t, const float ax, const float ay,
                           const float eta) {
  return osl_trans_pdf_local(osl_aniso_local(n, t, v),
                             osl_aniso_local(n, t, l), ax, ay, eta);
}

inline float3 osl_trans_brdf_ndl(const float3 n, const float3 l,
                                 const float3 v, const float3 t, const float ax,
                                 const float ay, const float eta,
                                 const float3 tint) {
  return osl_trans_brdf_ndl_local(osl_aniso_local(n, t, v),
                                  osl_aniso_local(n, t, l), ax, ay, eta, tint);
}

// Sample a transmission direction and return its solid-angle density. False
// on TIR (the transmission half then drops, as documented for exiting rays).
inline bool osl_sample_trans(const float3 n, const float3 t, const float3 v,
                             const float ax, const float ay, const float eta,
                             const float u1, const float u2, thread float3 &l,
                             thread float &pdf) {
  const float3 vl = osl_aniso_local(n, t, v);
  if (!(vl.z > 0.0f) || !(eta > 0.0f)) return false;
  const float3 ml = osl_sample_micronormal(vl, ax, ay, u1, u2);
  if (!(ml.z > 0.0f)) return false;
  const float cosi = dot(vl, ml);
  if (!(cosi > 0.0f)) return false;
  const float neta = 1.0f / eta;
  const float arg = 1.0f - neta * neta * (1.0f - cosi * cosi);
  if (arg < 0.0f) return false;  // TIR
  const float nK = neta * cosi - sqrt(arg);
  const float3 ll = -vl * neta + ml * nK;
  if (!(ll.z < 0.0f)) return false;
  l = osl_aniso_world(n, t, ll);
  pdf = osl_trans_pdf_local(vl, ll, ax, ay, eta);
  return pdf > 0.0f;
}

// B2b10: the finite-lobe mixture state. Any number of finite microfacet slots
// (each with its own F0/roughness), the summed Lambert diffuse base and the
// additive sheen layer are evaluated as one pick-one estimator: the selection
// probability of each GGX lobe is `select[i]` (absolute, so the diffuse and
// metal probabilities sum to one) and the mixture density is the matching sum
// of cos/pi and GGX densities. `select` already folds in `1 - p_diffuse`.
struct OslFiniteLobes {
  float3 diffuse;
  float3 sheen;
  float sheen_roughness;
  float p_diffuse;
  // B2b11: the finite lobes are conditional on the continuous branch, so the
  // mixture density is `cont_scale * (diffuse + GGX sum)`. A thin-wall packet
  // sets `cont_scale = 1 - p_transmission`; a purely finite packet keeps 1.
  float cont_scale;
  int count;
  float3 f0[8];
  float roughness[8];
  float select[8];
  // B2b13: an anisotropic lobe carries its own alphas and tangent. `aniso[i]`
  // is 1 for those slots; the isotropic ones keep `roughness[i]`.
  float ax[8];
  float ay[8];
  float3 tangent[8];
  float aniso[8];
  // B2b14: the rough dielectric transmission lobes. `trans_select[j]` is the
  // lobe's probability within the transmission side, `trans_scale` is the
  // probability of that side inside the finite branch and `reflection_scale`
  // is `1 - trans_scale`. The transmission density is scaled by
  // `cont_scale * trans_scale`; the reflection density by
  // `cont_scale * reflection_scale`.
  int trans_count;
  float trans_scale;
  float reflection_scale;
  float3 trans_tint[8];
  float trans_eta[8];
  float trans_ax[8];
  float trans_ay[8];
  float3 trans_tangent[8];
  float trans_select[8];
};

// Summed f * (n·l): every finite lobe plus the additive sheen term. B2b14
// adds the lower-hemisphere transmission lobes (the reflection-side terms are
// zero below the surface, and vice versa).
inline float3 osl_finite_brdf_ndl(thread const OslFiniteLobes &lobes,
                                  const float3 n, const float3 l,
                                  const float3 v) {
  const float ndl = dot(n, l);
  if (ndl > 0.0f) {
    float3 result = lobes.diffuse * (ndl / TETOPATH_PI) +
                    osl_sheen_brdf_ndl(n, l, v, lobes.sheen,
                                       lobes.sheen_roughness);
    for (int i = 0; i < lobes.count; ++i)
      result += lobes.aniso[i] > 0.5f
                    ? osl_aniso_brdf_ndl(n, l, v, lobes.f0[i],
                                         lobes.tangent[i], lobes.ax[i],
                                         lobes.ay[i])
                    : osl_metal_brdf_ndl(n, l, v, lobes.f0[i],
                                         lobes.roughness[i]);
    return result;
  }
  if (ndl < 0.0f) {
    float3 result = float3(0.0f);
    for (int j = 0; j < lobes.trans_count; ++j)
      result += osl_trans_brdf_ndl(n, l, v, lobes.trans_tangent[j],
                                   lobes.trans_ax[j], lobes.trans_ay[j],
                                   lobes.trans_eta[j], lobes.trans_tint[j]);
    return result;
  }
  return float3(0.0f);
}

// Mixture solid-angle density for the same estimator.
inline float osl_finite_pdf(thread const OslFiniteLobes &lobes, const float3 n,
                            const float3 l, const float3 v) {
  const float ndl = dot(n, l);
  if (ndl > 0.0f) {
    if (!(lobes.cont_scale > 0.0f) || !(lobes.reflection_scale > 0.0f))
      return 0.0f;
    float pdf = lobes.p_diffuse * (ndl / TETOPATH_PI);
    for (int i = 0; i < lobes.count; ++i)
      pdf += lobes.select[i] *
             (lobes.aniso[i] > 0.5f
                  ? osl_aniso_pdf(n, l, v, lobes.tangent[i], lobes.ax[i],
                                  lobes.ay[i])
                  : osl_ggx_pdf(n, l, v, lobes.roughness[i]));
    return lobes.cont_scale * lobes.reflection_scale * pdf;
  }
  if (ndl < 0.0f) {
    if (!(lobes.cont_scale > 0.0f) || !(lobes.trans_scale > 0.0f) ||
        !(dot(n, v) > 0.0f))
      return 0.0f;
    float pdf = 0.0f;
    for (int j = 0; j < lobes.trans_count; ++j)
      pdf += lobes.trans_select[j] *
             osl_trans_pdf(n, l, v, lobes.trans_tangent[j], lobes.trans_ax[j],
                           lobes.trans_ay[j], lobes.trans_eta[j]);
    return lobes.cont_scale * lobes.trans_scale * pdf;
  }
  return 0.0f;
}

inline float3 rotate_y(const float3 v, float radians) {
  const float c = cos(radians), s = sin(radians);
  return float3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

// Equirectangular environment with rotation/tint. `aspect` selects the
// flattened record (0 camera, 1 indirect, 2 reflection, 3 refraction). An
// unclaimed aspect is black. The camera aspect owns the background override;
// indirect/reflection/refraction never apply it.
inline float3 environment_color(const float3 direction, int aspect,
                                device const EnvRecord *env_records,
                                device const ImageDesc *images,
                                constant ImageTextures &image_textures,
                                int image_count) {
  const EnvRecord e = env_records[aspect];
  if (e.flags.x == 0) return float3(0.0f);
  if (aspect == 0 && e.advance.w == 0)
    return e.background.xyz * e.background.w;
  if (e.advance.x == 0) {
    float up = max(0.0f, direction.y * 0.5f + 0.5f);
    return e.sky.xyz * up + e.ground.xyz * (1.0f - up);
  }
  const float3 dir = rotate_y(direction, -e.tint.w);
  float3 base = float3(0.0f);
  if (e.advance.y >= 0) {
    const float u = atan2(dir.z, dir.x) / (2.0f * TETOPATH_PI) + 0.5f;
    const float v = acos(max(-1.0f, min(1.0f, dir.y))) / TETOPATH_PI;
    base = sample_image(images, image_textures, e.advance.y, image_count, u, v,
                        1);
  } else if (e.flags.z != 0) {
    // ENV §4 4 Color Gradient: sky.w/nadir.w hold the exponents, sky/ground
    // the two horizon colours, zenith/nadir the poles. s >= 0 is the upper
    // half, so the horizon is hard when sky != ground.
    const float s = max(-1.0f, min(1.0f, direction.y));
    if (s >= 0.0f) {
      const float t = pow(max(0.0f, 1.0f - s), e.zenith.w);
      base = e.zenith.xyz * (1.0f - t) + e.sky.xyz * t;
    } else {
      const float t = pow(max(0.0f, 1.0f + s), e.nadir.w);
      base = e.nadir.xyz * (1.0f - t) + e.ground.xyz * t;
    }
  } else if (e.horizon.w > 0.5f) {
    const float up = max(0.0f, min(1.0f, direction.y));
    if (direction.y >= 0.0f)
      base = e.horizon.xyz * (1.0f - up) + e.sky.xyz * up;
    else
      base = e.ground.xyz * (1.0f + direction.y) +
             e.horizon.xyz * (-direction.y);
  } else {
    base = e.sky.xyz * max(0.0f, direction.y * 0.5f + 0.5f) +
           e.ground.xyz * (1.0f - max(0.0f, direction.y * 0.5f + 0.5f));
  }
  return base * e.sky.w * e.tint.xyz;
}

// ── OV3 light table / MIS helpers ───────────────────────────────────────────

struct LightSample {
  bool valid;
  bool delta;
  int index;
  int taps;
  float3 p;
  float3 n;
  float3 le;
  float3 wi;
  float dist;
  float pdf_sa;
  float p_select;
};

inline int select_light(device const Light *lights, int count, float u) {
  int lo = 0;
  int hi = count - 1;
  while (lo < hi) {
    const int mid = (lo + hi) >> 1;
    if (u < lights[mid].sample.x)
      hi = mid;
    else
      lo = mid + 1;
  }
  return lo;
}

// S1b: quantize one observed contribution luminance at the shared 1/1024
// scale. Non-positive and non-finite samples carry no vote.
inline uint light_vote_quantize(float luminance) {
  if (!(luminance > 0.0f) || !isfinite(luminance)) return 0u;
  const float q = round(luminance * 1024.0f);
  if (q >= 4294967295.0f) return 4294967295u;
  return uint(q);
}

inline float light_select_pdf(device const Light *lights, int i) {
  const float prev = i > 0 ? lights[i - 1].sample.x : 0.0f;
  return max(1e-8f, lights[i].sample.x - prev);
}

inline float3 light_triangle_normal(device const TriGeom *geom, int tri) {
  device const TriGeom &g = geom[tri];
  return normalize(cross(g.v1.xyz - g.v0.xyz, g.v2.xyz - g.v0.xyz));
}

// One sample of an already-selected light. `taps` is the number of independent
// samples of this light in this bounce; the area pdf includes 1/taps so the
// caller can average the taps without changing the estimator.
inline LightSample sample_light_at(device const Light *lights, int i,
                                   device const TriGeom *geom, float3 ref,
                                   thread Rng &rng) {
  LightSample ls;
  ls.valid = false;
  ls.delta = false;
  ls.index = i;
  ls.taps = 1;
  ls.p = ref;
  ls.n = float3(0.0f, 1.0f, 0.0f);
  ls.le = float3(0.0f);
  ls.wi = float3(0.0f, 1.0f, 0.0f);
  ls.dist = 1e30f;
  ls.pdf_sa = 0.0f;
  ls.p_select = light_select_pdf(lights, i);
  device const Light &L = lights[i];
  const int kind = int(L.sample.w + 0.5f);
  const int ltype = int(L.direction_type.w + 0.5f);

  if (kind == 0 && ltype != 3) {
    // Directional/point/spot: a delta light. The selection probability is a
    // discrete weight; no solid-angle pdf and no MIS.
    ls.delta = true;
    ls.taps = max(1, int(L.right_samples.w + 0.5f));
    ls.le = L.color_intensity.xyz * L.color_intensity.w;
    if (ltype == 0) {
      float3 to_light = -L.direction_type.xyz;
      if (L.up_softness.w > 0.0f) {
        const float k = L.up_softness.w * 0.25f;
        to_light = normalize(to_light +
                             float3(rng.unit() * 2.0f - 1.0f,
                                    rng.unit() * 2.0f - 1.0f,
                                    rng.unit() * 2.0f - 1.0f) * k);
      }
      ls.wi = to_light;
      ls.p = ref + to_light;
      ls.n = -to_light;
      ls.dist = 1e30f;
      ls.valid = true;
      return ls;
    }
    float3 lp = L.position_range.xyz;
    if (L.up_softness.w > 0.0f && ls.taps > 1) {
      const float k = L.up_softness.w * 0.05f;
      lp += float3(rng.unit() * 2.0f - 1.0f, rng.unit() * 2.0f - 1.0f,
                   rng.unit() * 2.0f - 1.0f) * k;
    }
    const float3 dvec = lp - ref;
    const float dist2 = max(1e-6f, dot(dvec, dvec));
    ls.dist = sqrt(dist2);
    ls.wi = dvec * (1.0f / ls.dist);
    ls.p = lp;
    ls.n = -ls.wi;
    ls.valid = true;
    return ls;
  }

  if (kind == 0 && ltype == 3) {
    ls.taps = max(1, int(L.right_samples.w + 0.5f));
    ls.le = L.color_intensity.xyz * L.color_intensity.w;
    const float u = rng.unit() * 2.0f - 1.0f;
    const float v = rng.unit() * 2.0f - 1.0f;
    const float3 lp = L.position_range.xyz +
                      L.right_samples.xyz * (u * L.size_cone.x) +
                      L.up_softness.xyz * (v * L.size_cone.y);
    const float3 dvec = lp - ref;
    const float dist2 = max(1e-6f, dot(dvec, dvec));
    ls.dist = sqrt(dist2);
    ls.wi = dvec * (1.0f / ls.dist);
    ls.p = lp;
    ls.n = L.direction_type.xyz;
    float cos_l = dot(ls.n, -ls.wi);
    if (L.two_sided.x > 0.5f) cos_l = fabs(cos_l);
    if (cos_l <= 1e-6f) return ls;
    ls.pdf_sa = ls.p_select * (1.0f / max(L.sample.y, 1e-6f)) *
                dist2 / cos_l;
    ls.valid = true;
    return ls;
  }

  if (kind == 1) {
    const int tri = int(L.sample.z + 0.5f);
    if (tri < 0) return ls;
    device const TriGeom &g = geom[tri];
    float u1 = rng.unit();
    float u2 = rng.unit();
    if (u1 + u2 > 1.0f) {
      u1 = 1.0f - u1;
      u2 = 1.0f - u2;
    }
    ls.p = g.v0.xyz + (g.v1.xyz - g.v0.xyz) * u1 +
           (g.v2.xyz - g.v0.xyz) * u2;
    const float3 dvec = ls.p - ref;
    const float dist2 = max(1e-6f, dot(dvec, dvec));
    ls.dist = sqrt(dist2);
    ls.wi = dvec * (1.0f / ls.dist);
    ls.n = light_triangle_normal(geom, tri);
    float cos_l = dot(ls.n, -ls.wi);
    if (L.two_sided.x <= 0.5f && cos_l <= 1e-6f) return ls;
    cos_l = fabs(cos_l);
    if (cos_l <= 1e-6f) return ls;
    ls.le = L.color_intensity.xyz * L.color_intensity.w;
    ls.pdf_sa = ls.p_select * (1.0f / max(L.sample.y, 1e-6f)) * dist2 / cos_l;
    ls.valid = true;
    return ls;
  }
  return ls;
}

inline float light_pdf_sa(device const Light *lights,
                          device const TriGeom *geom, int i, float3 ref,
                          float3 hit) {
  device const Light &L = lights[i];
  if (int(L.sample.w + 0.5f) != 1) return 0.0f;
  const int tri = int(L.sample.z + 0.5f);
  if (tri < 0) return 0.0f;
  const float3 dvec = hit - ref;
  const float dist2 = dot(dvec, dvec);
  if (dist2 < 1e-12f) return 0.0f;
  const float3 wi = dvec * rsqrt(dist2);
  const float3 n = light_triangle_normal(geom, tri);
  float cos_l = dot(n, -wi);
  if (L.two_sided.x <= 0.5f && cos_l <= 1e-6f) return 0.0f;
  cos_l = fabs(cos_l);
  if (cos_l <= 1e-6f) return 0.0f;
  return light_select_pdf(lights, i) * (1.0f / max(L.sample.y, 1e-6f)) *
         dist2 / cos_l;
}

// ── Environment importance sampling (docs/design/66 §6.2) ──────────────────
//
// The host appends a luminance CDF after the four EnvRecords in the same
// buffer (no new binding). Header mirror of EnvironmentCdfHeader.
struct EnvCdfHeader {
  uint width;
  uint height;
  uint valid;
  uint reserved;
  float scale;
  float total;
  float pad0;
  float pad1;
};

struct EnvCdfView {
  device const EnvCdfHeader *header;
  device const float *row_cdf;
  device const float *col_cdf;
  device const float *luminance;
};

inline EnvCdfView env_cdf_view(device const EnvRecord *env_records) {
  device const char *base =
      reinterpret_cast<device const char *>(env_records) + 4u * 144u;
  EnvCdfView view;
  view.header = reinterpret_cast<device const EnvCdfHeader *>(base);
  device const char *row = base + sizeof(EnvCdfHeader);
  view.row_cdf = reinterpret_cast<device const float *>(row);
  device const char *col = row + view.header->height * 4u;
  view.col_cdf = reinterpret_cast<device const float *>(col);
  device const char *lum = col + view.header->width * view.header->height * 4u;
  view.luminance = reinterpret_cast<device const float *>(lum);
  return view;
}

// First index whose cumulative value is strictly greater than `u`, matching
// std::lower_bound on the host CDF. A zero-weight prefix (black rows) is
// skipped.
inline uint env_cdf_lower_bound(device const float *cdf, uint n, float u) {
  uint lo = 0;
  uint hi = n - 1;
  while (lo < hi) {
    const uint mid = (lo + hi) >> 1;
    if (u < cdf[mid])
      hi = mid;
    else
      lo = mid + 1;
  }
  return lo;
}

inline float3 sample_environment_direction(device const EnvRecord *env_records,
                                           float u1, float u2,
                                           thread float &pdf_sa) {
  const EnvCdfView view = env_cdf_view(env_records);
  if (view.header->valid != 0 && view.header->width > 0 &&
      view.header->height > 0) {
    const uint w = view.header->width;
    const uint h = view.header->height;
    uint j = env_cdf_lower_bound(view.row_cdf, h, u1);
    if (j >= h) j = h - 1;
    const float jlo = j > 0 ? view.row_cdf[j - 1] : 0.0f;
    const float jhi = view.row_cdf[j];
    const float fj =
        jhi > jlo ? clamp((u1 - jlo) / (jhi - jlo), 0.0f, 1.0f) : 0.5f;
    device const float *col = view.col_cdf + j * w;
    uint i = env_cdf_lower_bound(col, w, u2);
    if (i >= w) i = w - 1;
    const float ilo = i > 0 ? col[i - 1] : 0.0f;
    const float ihi = col[i];
    const float fi =
        ihi > ilo ? clamp((u2 - ilo) / (ihi - ilo), 0.0f, 1.0f) : 0.5f;
    const float u = (float(i) + fi) / float(w);
    const float v = (float(j) + fj) / float(h);
    const float theta = v * TETOPATH_PI;
    const float phi = u * 2.0f * TETOPATH_PI - TETOPATH_PI;
    const float st = sin(theta);
    pdf_sa = max(1e-12f, view.luminance[j * w + i] * view.header->scale);
    return float3(st * cos(phi), cos(theta), st * sin(phi));
  }
  // Historical uniform sphere: the same two uniforms and the same
  // z-then-phi mapping, so disabling importance sampling keeps the stream.
  const float z = u1 * 2.0f - 1.0f;
  const float r = sqrt(max(0.0f, 1.0f - z * z));
  const float phi = u2 * 2.0f * TETOPATH_PI;
  pdf_sa = 1.0f / (4.0f * TETOPATH_PI);
  return float3(r * cos(phi), z, r * sin(phi));
}

// Solid-angle pdf of the same discrete distribution, for the BSDF gather's
// balance-heuristic weight. Falls back to the uniform sphere when the CDF is
// absent.
inline float environment_pdf(float3 dir, device const EnvRecord *env_records) {
  const EnvCdfView view = env_cdf_view(env_records);
  if (view.header->valid == 0 || view.header->width == 0 ||
      view.header->height == 0)
    return 1.0f / (4.0f * TETOPATH_PI);
  const uint w = view.header->width;
  const uint h = view.header->height;
  const float u = atan2(dir.z, dir.x) / (2.0f * TETOPATH_PI) + 0.5f;
  const float v =
      acos(clamp(dir.y, -1.0f, 1.0f)) / TETOPATH_PI;
  int i = int(u * float(w));
  int j = int(v * float(h));
  i = clamp(i, 0, int(w) - 1);
  j = clamp(j, 0, int(h) - 1);
  return max(1e-12f, view.luminance[j * w + i] * view.header->scale);
}

// Cosine-weighted hemisphere around `n`; pdf = cos / pi. The OV3 bounce uses
// this so NEE/MIS has one explicit BSDF density to combine with.
inline float3 sample_cosine_hemisphere(float3 n, float u1, float u2,
                                       thread float &pdf) {
  const float r = sqrt(max(0.0f, u1));
  const float phi = 2.0f * TETOPATH_PI * u2;
  const float3 helper = fabs(n.x) > 0.9f ? float3(0.0f, 1.0f, 0.0f)
                                         : float3(1.0f, 0.0f, 0.0f);
  const float3 t = normalize(cross(helper, n));
  const float3 b = cross(n, t);
  const float3 d = normalize(n * sqrt(max(0.0f, 1.0f - u1)) +
                             t * (r * cos(phi)) + b * (r * sin(phi)));
  pdf = max(0.0f, dot(d, n)) / TETOPATH_PI;
  return d;
}

// ── OV3.5 caustic photon map (docs/design/36) ───────────────────────────────

inline uint caustic_hash(int x, int y, int z) {
  uint h = uint(x) * 0x9E3779B1u;
  h ^= uint(y) * 0x85EBCA77u;
  h ^= uint(z) * 0xC2B2AE3Du;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  return h;
}

// Exactly the OV3 `use_mis` receiver set: a Lambert lobe with no coat/sheen
// and no transmission. The gather evaluates only albedo/pi, so widening this
// without widening the BRDF would be a silent bias.
inline bool caustic_receiver(device const Material &m,
                             float diffuse_roughness) {
  return int(m.specular.w + 0.5f) == 0 &&
         (int(m.media.w + 0.5f) == 0 || !(diffuse_roughness > 0.0f)) &&
         !is_transmissive(m) && m.sheen.w <= 0.0f && m.coat.w <= 0.0f;
}

inline float3 caustic_gather(constant const CausticParams &cp,
                             device const Photon *photons,
                             device const int *heads, device const int *next,
                             float3 p, float3 n, float3 albedo) {
  const float radius = cp.v0.x;
  const int buckets = int(cp.v0.y + 0.5f);
  if (radius <= 0.0f || buckets <= 0) return float3(0.0f);
  const float inv_r = 1.0f / radius;
  const int cx = int(floor(p.x * inv_r));
  const int cy = int(floor(p.y * inv_r));
  const int cz = int(floor(p.z * inv_r));
  const float r2 = radius * radius;
  float3 sum = float3(0.0f);
  for (int dz = -1; dz <= 1; ++dz) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        const uint key =
            caustic_hash(cx + dx, cy + dy, cz + dz) & uint(buckets - 1);
        for (int i = heads[key]; i >= 0; i = next[i]) {
          const float3 delta = photons[i].p.xyz - p;
          if (dot(delta, delta) > r2) continue;
          // Both sides of a thin receiver collect; the cosine is part of the
          // irradiance estimate, not an extra factor in the BRDF. The normal
          // test only rejects photons beyond the gather radius along the
          // normal, so a receiver's own tangent photons are kept.
          if (fabs(dot(delta, n)) > radius) continue;
          sum += photons[i].flux.xyz;
        }
      }
    }
  }
  return albedo * (sum * (1.0f / (TETOPATH_PI * TETOPATH_PI * radius * radius)));
}

// ── LT2 voted photon focus (docs/design/58 §2) ─────────────────────────────
//
// The path kernel appends a receiver position it could not resolve with the
// photon map; the photon kernel turns the next batch's parallel beams toward a
// sampled vote. Votes carry the generation that may consume them, so a stale
// slot is skipped instead of aiming at last batch's caustic. The aim
// probability is min(strength, cap), an expected-share cap rather than a hard
// per-batch counter. The vote changes where a beam starts, never its flux:
// brightness stays a transport property, the vote redistributes the same
// photons toward unresolved receivers (a documented importance-refocus bias).
//
// `cursor` points at two words: [0] is the per-batch slot cursor (reset by the
// host before each transport batch) and [1] is a render-lifetime total that is
// never reset. The total makes vote production observable even when the last
// batch consumed the previous queue and resolved every receiver.

inline void photon_vote_push(device PhotonVote *votes,
                             device atomic_uint *cursor, int capacity,
                             uint seq, float3 p) {
  if (!votes || !cursor || capacity <= 0) return;
  const uint slot =
      atomic_fetch_add_explicit(cursor, 1u, memory_order_relaxed);
  atomic_fetch_add_explicit(cursor + 1, 1u, memory_order_relaxed);
  if (slot >= uint(capacity)) return;  // early-out, never a wrap
  votes[slot].p = float4(p, 0.0f);
  votes[slot].seq = seq;
}

// Aim a parallel beam's origin at a voted receiver. `dir` is the travel
// direction; the origin is placed one emission margin upstream of the vote,
// with a tangential jitter bounded by the gather radius so the vote is a focus
// rather than a pinpoint. Returns false when the beam keeps its default origin.
inline bool photon_vote_aim(device const PhotonVote *votes,
                            device atomic_uint *cursor,
                            constant const CausticParams &cp, uint seq,
                            thread Rng &rng, float3 dir,
                            thread float3 *origin) {
  const float strength = min(1.0f, max(0.0f, cp.v2.x));
  const float cap = min(1.0f, max(0.0f, cp.v2.y));
  const float p_aim = min(strength, cap);
  const int capacity = int(cp.v2.z + 0.5f);
  if (!(p_aim > 0.0f) || !votes || !cursor || capacity <= 0) return false;
  if (rng.unit() >= p_aim) return false;
  const uint count = atomic_load_explicit(cursor, memory_order_relaxed);
  if (count == 0u) return false;
  const uint n = min(count, uint(capacity));
  const uint slot = min(n - 1u, uint(rng.unit() * float(n)));
  const PhotonVote v = votes[slot];
  if (v.seq != seq) return false;
  const float radius = max(0.0f, cp.v0.x);
  const float3 right = fabs(dir.y) > 0.9f
                           ? float3(1.0f, 0.0f, 0.0f)
                           : normalize(cross(float3(0.0f, 1.0f, 0.0f), dir));
  const float3 up = normalize(cross(dir, right));
  const float jr = radius * 0.5f * sqrt(rng.unit());
  const float ja = 2.0f * TETOPATH_PI * rng.unit();
  const float along = radius * rng.unit();
  *origin = v.p.xyz - dir * (cp.v1.w + along) +
            right * (cos(ja) * jr) + up * (sin(ja) * jr);
  return true;
}

// ── TV2 volume transport (docs/design/69 §7, §9) ────────────────────────────
//
// The volume is described entirely by reserved Frame lanes so the binding
// table is unchanged:
//   env1 = (extinction < 0 means absent, emissionScale, T0, T1)
//   env2 = (flameGate, stepSizeVoxels, maxSteps, shadowSteps)
//   env3 = (origin.xyz, voxel.x)
//   env4 = (voxel.y, voxel.z, dims.x, dims.y)
//   env5 = (dims.z, scatteringAlbedo, anisotropy, singleScatterFactor)
// The three role fields share that grid and are packed consecutively into the
// float buffer at binding 23 (the NRC weights slot; NRC is CPU-only). Binding
// 24 (NRC samples slot) carries the per-pixel volume AOV sums. Analytic-light
// NEE reuses the existing binding-16 light table and the surface any-hit query;
// `Frame.transport.y/z` gate the table and carry SunLight.shadows.

struct VolumeMarchResult {
  float3 radiance;
  float transmittance;
  float optical_depth;
  float depth;
  float temperature;
  float flame;
  int shadow_steps;
};

static inline float volume_sample_gpu(device const float *values, float3 origin,
                                      float3 voxel, int3 dims, float3 p) {
  const float3 g = (p - origin) / voxel;
  const float3 hi = float3(dims - int3(1));
  if (any(g < float3(0.0f)) || any(g > hi)) return 0.0f;
  const int3 i0 = min(int3(floor(g)), dims - int3(1));
  const int3 i1 = min(i0 + int3(1), dims - int3(1));
  const float3 fr = g - float3(i0);
  const int stride = dims.x * dims.y;
  auto at = [&](int x, int y, int z) -> float {
    return values[z * stride + y * dims.x + x];
  };
  const float c00 = mix(at(i0.x, i0.y, i0.z), at(i1.x, i0.y, i0.z), fr.x);
  const float c10 = mix(at(i0.x, i1.y, i0.z), at(i1.x, i1.y, i0.z), fr.x);
  const float c01 = mix(at(i0.x, i0.y, i1.z), at(i1.x, i0.y, i1.z), fr.x);
  const float c11 = mix(at(i0.x, i1.y, i1.z), at(i1.x, i1.y, i1.z), fr.x);
  return mix(mix(c00, c10, fr.y), mix(c01, c11, fr.y), fr.z);
}

static inline bool volume_ray_box_gpu(float3 o, float3 d, float3 lo, float3 hi,
                                      thread float *t0, thread float *t1) {
  float tn = -1e30f, tf = 1e30f;
  for (int axis = 0; axis < 3; ++axis) {
    const float oa = axis == 0 ? o.x : (axis == 1 ? o.y : o.z);
    const float da = axis == 0 ? d.x : (axis == 1 ? d.y : d.z);
    const float la = axis == 0 ? lo.x : (axis == 1 ? lo.y : lo.z);
    const float ha = axis == 0 ? hi.x : (axis == 1 ? hi.y : hi.z);
    if (fabs(da) < 1e-15f) {
      if (oa < la || oa > ha) return false;
      continue;
    }
    float ta = (la - oa) / da;
    float tb = (ha - oa) / da;
    if (ta > tb) {
      const float tmp = ta;
      ta = tb;
      tb = tmp;
    }
    tn = max(tn, ta);
    tf = min(tf, tb);
    if (tn > tf) return false;
  }
  if (tf <= 0.0f) return false;
  *t0 = tn;
  *t1 = tf;
  return true;
}

static inline float3 volume_planckian_gpu(float kelvin) {
  const float k = clamp(kelvin, 1000.0f, 40000.0f) / 100.0f;
  auto channel = [&](int which) -> float {
    float v = 0.0f;
    if (which == 0)
      v = k <= 66.0f
              ? 255.0f
              : 329.698727446f * pow(max(k - 60.0f, 1e-6f), -0.1332047592f);
    else if (which == 1)
      v = k <= 66.0f
              ? 99.4708025861f * log(max(k, 1e-6f)) - 161.1195681661f
              : 288.1221695283f * pow(max(k - 60.0f, 1e-6f), -0.0755148492f);
    else
      v = k >= 66.0f
              ? 255.0f
              : (k <= 19.0f
                     ? 0.0f
                     : 138.5177312231f * log(max(k - 10.0f, 1e-6f)) -
                           305.0447927307f);
    return clamp(v, 0.0f, 255.0f) / 255.0f;
  };
  float3 srgb = float3(channel(0), channel(1), channel(2));
  auto linear = [](float c) {
    return c <= 0.04045f ? c / 12.92f : pow((c + 0.055f) / 1.055f, 2.4f);
  };
  return float3(linear(srgb.x) / 1.0f, linear(srgb.y) / 0.979f,
                linear(srgb.z) / 0.968f);
}

static inline float hg_cosine_gpu(float g, float u) {
  g = clamp(g, -0.999999f, 0.999999f);
  if (fabs(g) < 1.0e-3f) return 2.0f * u - 1.0f;
  const float sq = (1.0f - g * g) / (1.0f - g + 2.0f * g * u);
  return (1.0f + g * g - sq * sq) / (2.0f * g);
}

// Standard Henyey–Greenstein phase function (integrates to 1). The environment
// estimator samples this distribution, so it must not apply the phase again;
// light NEE uses this value directly. Mirrors render.cpp.
static inline float hg_phase_gpu(float g, float cosine) {
  g = clamp(g, -0.999999f, 0.999999f);
  const float den = 1.0f + g * g - 2.0f * g * cosine;
  return (1.0f - g * g) /
         (4.0f * 3.14159265358979323846f * max(1e-6f, den * sqrt(den)));
}

static inline float3 hg_direction_gpu(float3 forward, float g, float u1,
                                      float u2) {
  const float3 anchor = fabs(forward.x) < 0.9f ? float3(1.0f, 0.0f, 0.0f)
                                               : float3(0.0f, 1.0f, 0.0f);
  const float3 right = normalize(cross(anchor, forward));
  const float3 up = cross(forward, right);
  const float cos_theta = hg_cosine_gpu(g, u1);
  const float sin_theta = sqrt(max(0.0f, 1.0f - cos_theta * cos_theta));
  const float phi = 2.0f * 3.14159265358979323846f * u2;
  return normalize(forward * cos_theta + right * (cos(phi) * sin_theta) +
                   up * (sin(phi) * sin_theta));
}

static inline float3 volume_environment_gpu(
    float3 dir, int aspect, device const EnvRecord *env_records,
    device const ImageDesc *images, constant ImageTextures &image_textures,
    int image_count) {
  const EnvRecord e = env_records[aspect];
  if (e.flags.x == 0) return float3(0.0f);
  if (e.advance.x == 0) {
    const float up = max(0.0f, dir.y * 0.5f + 0.5f);
    // Non-advanced radiance is pre-folded with intensity by the host.
    return e.sky.xyz * up + e.ground.xyz * (1.0f - up);
  }
  return environment_color(dir, aspect, env_records, images, image_textures,
                           image_count);
}

struct ShadowMarchGpu {
  float transmittance;
  int steps;
};

static inline ShadowMarchGpu volume_shadow_march_gpu(
    device const float *values, float3 origin, float3 voxel, int3 dims,
    float3 ray_o, float3 dir, float jitter, float extinction, int shadow_steps,
    float max_t) {
  ShadowMarchGpu out;
  out.transmittance = 1.0f;
  out.steps = 0;
  const float3 lo = origin - 0.5f * voxel;
  const float3 hi = origin + (float3(dims) - 0.5f) * voxel;
  float ta = 0.0f, tb = 0.0f;
  if (!volume_ray_box_gpu(ray_o, dir, lo, hi, &ta, &tb)) return out;
  ta = max(0.0f, ta);
  tb = min(tb, max_t);
  if (!(tb > ta)) return out;
  const int steps = clamp(shadow_steps, 1, 65536);
  const float dt = max(1e-12f, (tb - ta) / float(steps));
  const float first = clamp(jitter, 0.0f, 1.0f) * min(dt, tb - ta);
  float t = ta;
  auto step = [&](float at, float length) {
    if (!(length > 0.0f) || out.steps >= steps) return;
    const float3 p = ray_o + dir * (at + 0.5f * length);
    const float sigma_t = max(0.0f, volume_sample_gpu(values, origin, voxel,
                                                      dims, p)) * extinction;
    out.transmittance *= exp(-sigma_t * length);
    ++out.steps;
  };
  if (first > 1e-15f) {
    step(t, first);
    t += first;
  }
  while (t < tb && out.steps < steps) {
    const float length = min(dt, tb - t);
    step(t, length);
    t += length;
  }
  return out;
}

// TV3 volume NEE. One analytic-light sample per scatter event; the camera
// transmittance is the caller's `T`. Surface geometry uses the same any-hit
// query as the surface path, and the volume's own transmittance is a separate
// jittered march. Mirrors volume_sun_scatter/volume_light_scatter in render.cpp.
static inline float3 volume_sun_scatter_gpu(
    thread Rng &rng, float3 p, float3 forward, float T_step, float albedo,
    float anisotropy, float scatter_factor, float extinction, int shadow_steps,
    device const float *values, float3 origin, float3 voxel, int3 dims,
    float3 sun_dir, float3 sun_radiance, bool sun_shadows,
    constant const Frame &f, device const Sphere *spheres,
    device const Plane *planes, device const OslSdf *sdfs,
    device const TriGeom *geom, device const Node *nodes,
    device const TriShade *shade, device const MeshRef *meshes,
    device const Material *materials, int material_count,
    primitive_acceleration_structure accel) {
  if (dot(sun_radiance, sun_radiance) <= 0.0f) return float3(0.0f);
  const float3 wi = sun_dir;
  if (sun_shadows) {
    const int shadowed = occluded(Ray{p, wi}, f, spheres, planes, sdfs, geom,
                                  nodes, shade, meshes, materials,
                                  material_count, 1e30f, accel);
    if (shadowed != 0) return float3(0.0f);
  }
  const float u = rng.unit();
  const ShadowMarchGpu shadow = volume_shadow_march_gpu(
      values, origin, voxel, dims, p, wi, u, extinction, shadow_steps, 1e30f);
  const float phase = hg_phase_gpu(anisotropy, dot(wi, forward));
  const float weight = (1.0f - T_step) * albedo * phase * scatter_factor;
  return sun_radiance * shadow.transmittance * weight;
}

static inline float3 volume_light_scatter_gpu(
    thread Rng &rng, float3 p, float3 forward, float T_step, float albedo,
    float anisotropy, float scatter_factor, float extinction, int shadow_steps,
    device const float *values, float3 origin, float3 voxel, int3 dims,
    int light_count, device const Light *lights, device const TriGeom *geom,
    constant const Frame &f, device const Sphere *spheres,
    device const Plane *planes, device const OslSdf *sdfs,
    device const Node *nodes, device const TriShade *shade,
    device const MeshRef *meshes, device const Material *materials,
    int material_count, primitive_acceleration_structure accel) {
  if (light_count <= 0) return float3(0.0f);
  const int li = select_light(lights, light_count, rng.unit());
  device const Light &light = lights[li];
  const int kind = int(light.sample.w + 0.5f);
  const int ltype = int(light.direction_type.w + 0.5f);
  LightSample ls = sample_light_at(lights, li, geom, p, rng);
  if (!ls.valid) return float3(0.0f);

  float attenuation = 1.0f;
  if (kind == 0 && ltype == 2) {
    const float3 from_light = normalize(p - light.position_range.xyz);
    const float cosang = dot(light.direction_type.xyz, from_light);
    const float outer = cos(light.size_cone.z);
    const float inner = cos(light.size_cone.z * (1.0f - light.size_cone.w));
    if (cosang <= outer) return float3(0.0f);
    if (inner > outer) {
      float t = (cosang - outer) / (inner - outer);
      t = max(0.0f, min(1.0f, t));
      attenuation *= t * t * (3.0f - 2.0f * t);
    }
  }
  if (kind == 0 && ltype != 0 && ltype != 3) {
    attenuation *= 1.0f / max(ls.dist * ls.dist, 1e-6f);
    if (light.position_range.w > 0.0f) {
      const float x = ls.dist / light.position_range.w;
      if (x >= 1.0f) return float3(0.0f);
      const float w = 1.0f - x * x * x * x;
      attenuation *= w * w;
    }
  }

  const float3 shadow_origin = p;
  float3 shadow_dir = ls.wi;
  float max_t = 1e30f;
  if (!ls.delta) {
    const float3 to_light = ls.p - shadow_origin;
    const float t_light = length(to_light);
    if (t_light <= 1e-3f) return float3(0.0f);
    max_t = max(1e-3f, t_light - 1e-4f);
    if (t_light > 1e-9f) shadow_dir = to_light * (1.0f / t_light);
  }
  const bool light_shadows = light.two_sided.z > 0.5f;
  if (light_shadows) {
    const int shadowed = occluded(Ray{shadow_origin, shadow_dir}, f, spheres,
                                  planes, sdfs, geom, nodes, shade, meshes,
                                  materials, material_count, max_t, accel);
    if (shadowed != 0) return float3(0.0f);
  }
  const float u = rng.unit();
  const ShadowMarchGpu shadow = volume_shadow_march_gpu(
      values, origin, voxel, dims, shadow_origin, shadow_dir, u, extinction,
      shadow_steps, max_t);

  const float phase = hg_phase_gpu(anisotropy, dot(ls.wi, forward));
  float3 le = ls.le;
  if (ls.delta) {
    le *= 1.0f / max(ls.p_select, 1e-8f);
  } else {
    if (!(ls.pdf_sa > 0.0f)) return float3(0.0f);
    le *= 1.0f / ls.pdf_sa;
  }
  const float weight = (1.0f - T_step) * albedo * phase * scatter_factor;
  return le * (attenuation * shadow.transmittance) * weight;
}

static inline VolumeMarchResult march_volume_gpu(
    thread const Ray &ray, float max_t, float clip_near, thread Rng &rng,
    device const float *values, float3 origin, float3 voxel, int3 dims,
    float extinction, float emission_scale, float t0_kelvin, float t1_kelvin,
    float flame_gate, float step_voxels, int max_steps, int shadow_steps,
    float albedo, float anisotropy, float scatter_factor, int light_count,
    float3 sun_dir, float3 sun_radiance, bool sun_shadows,
    device const EnvRecord *env_records, device const ImageDesc *images,
    constant ImageTextures &image_textures, int image_count,
    device const Light *lights, device const TriGeom *geom,
    constant const Frame &f, device const Sphere *spheres,
    device const Plane *planes, device const OslSdf *sdfs,
    device const Node *nodes, device const TriShade *shade,
    device const MeshRef *meshes, device const Material *materials,
    int material_count, primitive_acceleration_structure accel) {
  VolumeMarchResult out;
  out.radiance = float3(0.0f);
  out.transmittance = 1.0f;
  out.optical_depth = 0.0f;
  out.depth = 0.0f;
  out.temperature = 0.0f;
  out.flame = 0.0f;
  out.shadow_steps = 0;
  const float3 lo = origin - 0.5f * voxel;
  const float3 hi = origin + (float3(dims) - 0.5f) * voxel;
  float ta = 0.0f, tb = 0.0f;
  if (!volume_ray_box_gpu(ray.o, ray.d, lo, hi, &ta, &tb)) return out;
  ta = max(0.0f, ta);
  tb = min(tb, max_t);
  if (!(tb > ta)) return out;

  const float h = min(voxel.x, min(voxel.y, voxel.z));
  const float dt = max(1e-12f, step_voxels * h);
  const float ju = rng.unit();
  const float3 forward = -ray.d;
  const int env_aspect = env_records[1].flags.x != 0 ? 1 : 0;
  const int samples = dims.x * dims.y * dims.z;
  auto sample_field = [&](int index, float3 p) -> float {
    return volume_sample_gpu(values + index * samples, origin, voxel, dims, p);
  };

  float T = 1.0f;
  float3 L = float3(0.0f);
  float optical = 0.0f;
  float depth = 0.0f;
  float temp_weighted = 0.0f, flame_weighted = 0.0f, weight_sum = 0.0f;
  int steps = 0;
  auto segment = [&](float t, float length) {
    if (!(length > 0.0f) || steps >= max_steps || T < 1e-4f) return;
    const float3 p = ray.o + ray.d * (t + 0.5f * length);
    const float dval = max(0.0f, sample_field(0, p));
    const float sigma_t = dval * extinction;
    const float T_step = exp(-sigma_t * length);
    const float tn = clamp(sample_field(1, p), 0.0f, 1.0f);
    const float kelvin = t0_kelvin + tn * (t1_kelvin - t0_kelvin);
    float gate = 1.0f;
    if (flame_gate > 0.5f) gate = clamp(sample_field(2, p), 0.0f, 1.0f);
    const float3 Le = volume_planckian_gpu(kelvin) * (emission_scale * gate);
    const float3 term = sigma_t > 1e-12f
                            ? Le * ((1.0f - T_step) / sigma_t)
                            : Le * length;
    L = L + term * T;

    // TV3: one scatter event. RNG order mirrors the CPU oracle: HG cosine,
    // HG azimuth, environment shadow jitter, sun jitter, light selection/
    // sample/jitter.
    if (albedo > 0.0f && sigma_t > 1e-12f && scatter_factor > 0.0f) {
      const float u1 = rng.unit();
      const float u2 = rng.unit();
      const float u3 = rng.unit();
      const float3 wi = hg_direction_gpu(forward, anisotropy, u1, u2);
      const ShadowMarchGpu shadow = volume_shadow_march_gpu(
          values, origin, voxel, dims, p, wi, u3, extinction, shadow_steps,
          1e30f);
      // Sampling the phase function cancels it: the environment estimator is
      // the incident radiance at the sampled direction.
      const float weight = (1.0f - T_step) * albedo * scatter_factor;
      L = L + volume_environment_gpu(wi, env_aspect, env_records, images,
                                     image_textures, image_count) *
                  shadow.transmittance * weight * T;
      out.shadow_steps += shadow.steps;

      L = L + volume_sun_scatter_gpu(
                  rng, p, forward, T_step, albedo, anisotropy, scatter_factor,
                  extinction, shadow_steps, values, origin, voxel, dims,
                  sun_dir, sun_radiance, sun_shadows, f, spheres, planes,
                  sdfs, geom, nodes, shade, meshes, materials, material_count,
                  accel) *
                  T;
      L = L + volume_light_scatter_gpu(
                  rng, p, forward, T_step, albedo, anisotropy, scatter_factor,
                  extinction, shadow_steps, values, origin, voxel, dims,
                  light_count, lights, geom, f, spheres, planes, sdfs, nodes,
                  shade, meshes, materials, material_count, accel) *
                  T;
    }

    const float w = dval * length;
    temp_weighted += w * tn;
    flame_weighted += w * gate;
    weight_sum += w;
    optical += sigma_t * length;
    T *= T_step;
    ++steps;
    if (depth == 0.0f && T < 0.5f) depth = clip_near + t + length;
  };

  float t = ta;
  const float first = ju * min(dt, tb - ta);
  if (first > 1e-15f) {
    segment(t, first);
    t += first;
  }
  while (t < tb && steps < max_steps && T >= 1e-4f) {
    const float length = min(dt, tb - t);
    segment(t, length);
    t += length;
  }
  out.radiance = L;
  out.transmittance = T;
  out.optical_depth = optical;
  out.depth = depth;
  out.temperature = weight_sum > 0.0f ? temp_weighted / weight_sum : 0.0f;
  out.flame = weight_sum > 0.0f ? flame_weighted / weight_sum : 0.0f;
  return out;
}

// ── entry point ─────────────────────────────────────────────────────────────

kernel void render_sample(constant const Frame &f [[buffer(0)]],
                          device const Sphere *spheres [[buffer(1)]],
                          device const Plane *planes [[buffer(2)]],
                          device const TriGeom *tri_geom [[buffer(3)]],
                          device const Node *nodes [[buffer(4)]],
                          device const TriShade *tri_shade [[buffer(5)]],
                          device const MeshRef *meshes [[buffer(6)]],
                          device float *accum [[buffer(7)]],
                          device const Material *materials [[buffer(8)]],
                          device const Texture *textures [[buffer(9)]],
                          device float4 *aov_geometry [[buffer(10)]],
                          device float4 *aov_surface [[buffer(11)]],
                          device float4 *adaptive_state [[buffer(12)]],
                          device const ImageDesc *images [[buffer(13)]],
                          constant ImageTextures &image_textures [[buffer(14)]],
                          primitive_acceleration_structure
                              accel [[buffer(15)]],
                          device const Light *lights [[buffer(16)]],
                          device const int *tri_light [[buffer(17)]],
                          constant const CausticParams &caustic_params
                              [[buffer(18)]],
                          device const Photon *caustic_photons [[buffer(19)]],
                          device const int *caustic_heads [[buffer(20)]],
                          device const int *caustic_next [[buffer(21)]],
                          // TV2 volume transport. Slots 23/24 are the NRC
                          // buffers in the manifest; NRC is CPU-only, so on the
                          // Metal transport they carry volume samples and AOVs.
                          device const float *volume_values [[buffer(23)]],
                          device float4 *volume_aov [[buffer(24)]],
                          device PhotonVote *photon_votes [[buffer(26)]],
                          device atomic_uint *photon_vote_count [[buffer(27)]],
                          device const OslSdf *sdfs [[buffer(28)]],
                          device const EnvRecord *env_records [[buffer(29)]],
                          constant OslResources &osl [[buffer(30)]],
                          uint2 gid [[thread_position_in_grid]]) {
  int x = int(gid.x);
  int y = int(gid.y);
  if (x >= f.width || y >= f.height) return;
  const ulong pixel = ulong(y) * ulong(f.width) + ulong(x);

  // OV4 function-constant gates. When a feature is off the literal collapses
  // to zero/false and the compiler removes the path; when it is on the runtime
  // check remains, so the key and the Frame fields must agree. device.mm
  // derives both from the same RenderOptions/scene in transport_key().
  const bool adaptive_on = np_fc_adaptive && f.adaptive.x > 0.0f;
  const int image_count = np_fc_images ? f.image_count : 0;
  const int mesh_count = np_fc_mesh_bvh ? f.mesh_count : 0;
  const uint aov_geometry_mask = np_fc_aov_geometry ? (f.aov_mask & 3u) : 0u;
  const uint aov_surface_mask = np_fc_aov_surface ? (f.aov_mask & 12u) : 0u;

  // Adaptive state (docs/design/08 §5): x sum(L), y sum(L^2), z count,
  // w converged. Disabled means the dummy binding is never read or written.
  float sum_lum = 0.0f, sumsq_lum = 0.0f;
  int adaptive_count = 0;
  int converged = 0;
  if (adaptive_on) {
    float4 st = adaptive_state[pixel];
    sum_lum = st.x;
    sumsq_lum = st.y;
    adaptive_count = int(st.z);
    converged = int(st.w);
  }

  float3 col = float3(0.0f);
  for (int si = 0; si < f.spp_per_pass; ++si) {
    if (adaptive_on && converged != 0) break;
    ulong si_global = ulong(f.pass_index) * ulong(f.spp_per_pass) + ulong(si);
    ulong stream = f.sample_offset + si_global;
    ulong seed = ulong(y) * 73856093ul ^ ulong(x) * 19349663ul ^
                 (stream * 83492791ul + 1ul);
    Rng rng(seed);

    float u = (float(x) + rng.unit()) * f.inv_res.x * 2.0f - 1.0f +
              2.0f * f.camera2.z;
    float v = 1.0f - (float(y) + rng.unit()) * f.inv_res.y * 2.0f +
              2.0f * f.camera2.w + f.camera4.w;
    // Pixel aspect (camera3.w) widens the horizontal film coverage while the
    // vertical half-tangent stays fixed; 1 is the historical square pixel.
    float film_aspect = f.aspect * f.camera3.w;
    // R6 radial lens warp; mirrors camera_lens_warp in plan.h. Zero keeps the
    // historical rectilinear path bit-identical.
    if (f.camera3.x != 0.0f) {
      float x = u * film_aspect;
      float r2 = (x * x + v * v) / (film_aspect * film_aspect + 1.0f);
      float s = 1.0f + f.camera3.x * r2;
      u = x * s / film_aspect;
      v = v * s;
    }
    bool ortho = f.camera2.x > 0.5f;
    Ray r;
    if (ortho) {
      float half_w = f.camera2.y * 0.5f * f.camera3.w;
      float half_h_world = half_w / film_aspect;
      r.o = f.cam_pos.xyz + f.cam_right.xyz * (u * half_w) +
            f.cam_up.xyz * (v * half_h_world);
      r.d = f.cam_fwd.xyz;
    } else {
      r.o = f.cam_pos.xyz;
      r.d = normalize(f.cam_fwd.xyz +
                      f.cam_right.xyz * (u * film_aspect * f.half_h) +
                      f.cam_up.xyz * (v * f.half_h));
    }

    // `ap` keeps the normalized aperture sample for the optical-vignette clip
    // below; both samplers keep their historical draw order.
    float2 ap = float2(0.0f);
    bool vignetted = false;
    const bool lens_on = f.lens_meta.z != 0;
    if (lens_on) {
      // Realistic lens (design 25 §6g): sample the physical stop (or its
      // centre for a pinhole), then trace the film point backwards through
      // the prescription. The shaped-aperture sampler keeps blades, aspect,
      // roundedness, softness, and the central obstruction in the bokeh.
      if (f.fstop > 0.0f) {
        const bool circular = f.lens.x == 1.0f && f.lens.y < 0.5f &&
                              f.lens.w == 0.0f && f.lens2.x == 0.0f &&
                              f.lens2.y == 0.0f;
        if (circular) {
          const float a = rng.unit() * 2.0f * TETOPATH_PI;
          const float u_ap = rng.unit();
          ap = float2(cos(a) * u_ap, sin(a) * u_ap);
        } else {
          ap = sample_aperture(rng, f.lens.x, int(f.lens.y), f.lens.z,
                               f.lens.w, f.lens2.x, f.lens2.y);
        }
      }
      const float2 q = ap * f.lens_meta2.w;
      // The optics invert the image, so the reverse trace starts from the
      // negated film coordinate; pixel +x then leaves the front element
      // toward world +right.
      const float3 film_point =
          float3(-u * f.lens_meta3.x, -v * f.lens_meta3.y, 0.0f);
      float ux = f.lens_meta2.z * q.x + f.lens_meta2.y * film_point.x;
      float uy = f.lens_meta2.z * q.y + f.lens_meta2.y * film_point.y;
      // Fixed-Jacobian pupil solve; three exact stop-plane traces.
      for (int it = 0; it < 3; ++it) {
        float2 hit;
        if (!lens_stop_point(f, film_point, ux, uy, hit)) break;
        ux -= (hit.x - q.x) * f.lens_meta2.z;
        uy -= (hit.y - q.y) * f.lens_meta2.z;
      }
      float3 origin, dir;
      if (!lens_trace(f, film_point, ux, uy, origin, dir)) {
        vignetted = true;
      } else {
        r.o = f.cam_pos.xyz + f.cam_right.xyz * origin.x +
              f.cam_up.xyz * origin.y + f.cam_fwd.xyz * origin.z;
        r.d = normalize(f.cam_right.xyz * dir.x + f.cam_up.xyz * dir.y +
                        f.cam_fwd.xyz * dir.z);
      }
    } else if (f.fstop > 0.0f && !ortho) {
      // C3e field curvature (design 25 §6e): per-sample focus shift by the
      // normalized field radius. The flag-off path is the historical plane.
      float focus_eff =
          (f.camera4.z > 0.5f)
              ? field_curvature_focus(f.focus_dist, u, v, film_aspect,
                                      f.camera5.w)
              : f.focus_dist;
      float3 focal_pt = r.o + r.d * (focus_eff / dot(r.d, f.cam_fwd.xyz));
      float rr = f.focal_len_mm / (2.0f * f.fstop) / 1000.0f;
      bool circular = f.lens.x == 1.0f && f.lens.y < 0.5f &&
                      f.lens.w == 0.0f && f.lens2.x == 0.0f &&
                      f.lens2.y == 0.0f;
      if (circular) {
        float a = rng.unit() * 2.0f * TETOPATH_PI;
        float u = rng.unit();
        float rad = rr * u;
        r.o = r.o + f.cam_right.xyz * (cos(a) * rad) +
              f.cam_up.xyz * (sin(a) * rad);
        ap = float2(cos(a) * u, sin(a) * u);
      } else {
        ap = sample_aperture(rng, f.lens.x, int(f.lens.y), f.lens.z,
                             f.lens.w, f.lens2.x, f.lens2.y);
        r.o = r.o + f.cam_right.xyz * (ap.x * rr) +
              f.cam_up.xyz * (ap.y * rr);
      }
      // C3e Seidel set (design 25 §6e): displace the convergence point by the
      // third-order transverse offset. Flag-off and all-zero skip the helper,
      // so the historical lens is bit-identical.
      if (f.camera4.z > 0.5f &&
          (f.camera5.x != 0.0f || f.camera5.y != 0.0f ||
           f.camera5.z != 0.0f)) {
        float2 sd = seidel_offset(u, v, ap, film_aspect, f.camera5.x,
                                  f.camera5.y, f.camera5.z);
        focal_pt += f.cam_right.xyz * (sd.x * f.half_h) +
                    f.cam_up.xyz * (sd.y * f.half_h);
      }
      r.d = normalize(focal_pt - r.o);
    }

    // C3d optical vignette (design 25 §6d), mirroring camera_barrel_clip in
    // plan.h. Disabled defaults return false without touching the ray; a
    // clipped sample contributes black and skips the bounce loop.
    if (f.camera4.x > 0.0f || f.camera4.y != 1.0f) {
      const float dir_fwd = dot(r.d, f.cam_fwd.xyz);
      const float aperture_radius =
          f.fstop > 0.0f ? f.focal_len_mm / (2.0f * f.fstop) / 1000.0f : 0.0f;
      if (dir_fwd > 1e-9f && aperture_radius > 0.0f) {
        const float inv = f.camera4.x / aperture_radius;
        const float qx =
            ap.x + inv * (dot(r.d, f.cam_right.xyz) / dir_fwd);
        const float qy =
            ap.y + inv * (dot(r.d, f.cam_up.xyz) / dir_fwd);
        vignetted = vignetted || qx * qx + qy * qy > f.camera4.y * f.camera4.y;
      }
    }

    // C3c near/far clip (design 25 §6c), mirroring camera_clip_interval in
    // plan.h. Both channels default to 0 = disabled, so the historical ray is
    // unbounded. The near plane offsets the origin; the far plane bounds the
    // primary hit search (best.t starts there for b == 0).
    float clip_near = 0.0f;
    float clip_far = 1e30f;
    if (f.camera3.y > 0.0f || f.camera3.z > 0.0f) {
      const float dir_fwd = dot(r.d, f.cam_fwd.xyz);
      if (dir_fwd > 1e-9f) {
        if (f.camera3.y > 0.0f) clip_near = f.camera3.y / dir_fwd;
        if (f.camera3.z > 0.0f)
          clip_far = f.camera3.z / dir_fwd - clip_near;
        r.o = r.o + r.d * clip_near;
      }
    }
    // TV2: later bounces mutate `r`; the medium occupies only the camera
    // segment. Keep the clipped primary ray and its hit distance here.
    const Ray primary_ray = r;
    float primary_hit_t = clip_far;

    // Ray-cone spread (tan of the half-angle) of this sample's footprint.
    // One pixel of the primary image is the narrowest cone the transport can
    // have; orthographic rays are parallel, so they carry no cone and keep
    // level 0. The cone widens by the lobe roughness of every BSDF bounce it
    // survives (item 8, docs/deep-dive/apple-silicon-kernel). The gate is
    // opt-in (`KernelSettings.rayConeFiltering`): the CPU oracle samples level
    // 0 only, so enabling it is a bounded GPU filtering delta, not a parity
    // claim (docs/design/13 §2).
    float cone = ((f.gi_clamp & 2) != 0 && !ortho)
                     ? 2.0f * f.half_h * f.inv_res.y
                     : 0.0f;

    float3 path = float3(0.0f);
    float3 through = float3(1.0f);
    // B1a medium tracking: material index of the interior the ray is in,
    // or -1. Single level (no nested dielectrics in this slice). B1b: the
    // wavelength band chosen at entry rides with the medium (-1 when the
    // medium is not dispersive).
    int inside = -1;
    int inside_band = -1;
    // Primary-hit AOV payload for this sample. Background is the default.
    float3 aov_normal = float3(0.0f);
    float3 aov_albedo = float3(0.0f);
    float aov_depth = 0.0f;
    float aov_material = -1.0f;
    // OV3 MIS state carried from the previous BSDF sample.
    const int direct_mode = int(f.adaptive.w + 0.5f);
    const bool caustics_run = caustic_params.v0.x > 0.0f &&
                              int(caustic_params.v0.z + 0.5f) > 0 &&
                              direct_mode == 2;
    // OV3.5b: the map owns the environment transport only when it emitted
    // environment photons (docs/design/36 §5.3). Without them the camera path
    // keeps its env gather, or a diffuse -> glass -> sky path would lose light.
    const bool caustic_map_has_environment =
        caustics_run && f.env0.y != 0;
    float3 prev_pos = r.o;
    float prev_pdf = 0.0f;
    bool prev_specular = true;
    bool prev_use_mis = false;
    // Ray-class tag for the next environment miss (docs/design/62 §5.1).
    // 0 camera, 1 indirect, 2 reflection, 3 refraction.
    int next_aspect = 0;
    // OV3.5 de-duplication state (docs/design/36 §5.3).
    bool after_diffuse = false;
    bool delta_since_diffuse = false;
    // LT1 per-bounce-class counters (docs/design/58 §1).
    int diffuse_events = 0;
    int glossy_events = 0;
    int specular_events = 0;
    const int sample_bounces = vignetted ? 0 : f.bounces;
    for (int b = 0; b < sample_bounces; ++b) {
      Hit best = make_hit();
      if (b == 0) best.t = clip_far;  // far clip bounds the primary hit
      if (f.has_sphere) ray_sphere(r, spheres[0], best);
      for (int i = 0; i < f.plane_count; ++i) ray_plane(r, planes[i], best);
      for (int i = 0; i < f.sdf.x; ++i) ray_sdf(r, sdfs[i], best);
      if (f.traversal != 0) {
        if (mesh_count > 0)
          ray_mesh_hw(r, tri_geom, tri_shade, accel, best);
      } else {
        for (int i = 0; i < mesh_count; ++i)
          ray_mesh(r, tri_geom, tri_shade, nodes, meshes[i].root, i, best);
      }

      if (!best.hit) {
        const int aspect = (b == 0) ? 0 : next_aspect;
        float3 sky = environment_color(r.d, aspect, env_records,
                                       images, image_textures, image_count);
        float w = 1.0f;
        const bool mis_gather =
            b > 0 && direct_mode == 2 && prev_use_mis && !prev_specular &&
            prev_pdf > 0.0f && f.env0.y != 0;
        if (mis_gather) {
          // The gather's balance-heuristic density is the same environment
          // distribution NEE sampled: the CDF pdf when environment IS is on.
          const float p_light = environment_pdf(r.d, env_records);
          w = prev_pdf / (prev_pdf + p_light);
        }
        // Mode 0 gathers every bounce (BSDF-only reference). Mode 1 stops
        // gathering light-carrier paths once a MIS-eligible sample exists
        // (NEE-only). Mode 2 gathers with the balance heuristic.
        const bool gather = (b == 0) || !prev_use_mis || direct_mode == 0 ||
                            direct_mode == 2;
        // The map owns this environment transport only when it actually
        // emitted environment photons; otherwise gathering it here is the
        // only estimate of a diffuse -> glass -> sky path (docs/design/36
        // §5.3, OV3.5b).
        const bool caustic_owns = caustics_run &&
                                  caustic_map_has_environment &&
                                  after_diffuse && delta_since_diffuse;
        if (gather && !caustic_owns) {
          float3 contrib = through * sky * w;
          path += (b > 0) ? clamp_gi(contrib, f) : contrib;
        }
        break;
      }
      if (b == 0 && best.hit) primary_hit_t = best.t;
      if (b == 0) {
        aov_normal = best.n;
        // Report depth from the camera, not from the clipped ray origin.
        aov_depth = best.t + clip_near;
        aov_material = float(best.material);
      }
      if (f.material_count <= 0) break;
      const float3 hp = hit_point(r, best);
      int mi = (best.material >= 0 && best.material < f.material_count)
                   ? best.material
                   : 0;
      device const Material &mat = materials[mi];
      float3 object_p = hp;
      if (best.mesh >= 0 && best.mesh < mesh_count) {
        device const MeshRef &mr = meshes[best.mesh];
        object_p = float3(dot(mr.i0.xyz, hp) + mr.i0.w,
                          dot(mr.i1.xyz, hp) + mr.i1.w,
                          dot(mr.i2.xyz, hp) + mr.i2.w);
      }
      // Ray-cone footprint at this hit (item 8). The world footprint grows
      // with ray distance and grazing angle; the triangle's UV gradient and
      // the world->object rows carry it into texture space. Zero means no
      // cone (filtering off, analytic hit, or a mesh without UVs), which
      // keeps level-0 sampling exactly as the CPU oracle does.
      float uv_fp = 0.0f;
      float obj_fp = 0.0f;
      if (cone > 0.0f && best.tri >= 0 && best.mesh >= 0 &&
          best.mesh < mesh_count) {
        const float cos_theta = max(fabs(dot(r.d, best.n)), 0.125f);
        const float world_fp = cone * best.t / cos_theta;
        device const MeshRef &mr = meshes[best.mesh];
        const float obj_scale =
            max(length(mr.i0.xyz), max(length(mr.i1.xyz), length(mr.i2.xyz)));
        obj_fp = world_fp * obj_scale;
        uv_fp = obj_fp * uv_footprint_scale(tri_geom[best.tri],
                                            tri_shade[best.tri]);
      }
      float3 albedo = eval_texture(textures, mat.albedo_tex, f.texture_count,
                                   object_p, best.uv, images, image_textures,
                                   image_count, mat.albedo.xyz, uv_fp, obj_fp);
      float roughness = eval_texture_scalar(
          textures, mat.roughness_tex, f.texture_count, object_p, best.uv,
          images, image_textures, image_count, mat.albedo.w, uv_fp, obj_fp);
      float specular = eval_texture_scalar(
          textures, mat.specular_tex, f.texture_count, object_p, best.uv,
          images, image_textures, image_count, mat.specular.x, uv_fp, obj_fp);
      // P5 live Shader Tree layers (docs/design/46 §9.5). The base values
      // above come from the unflattened material; plan-time effects already
      // use the flattened copy on the host. A zero op count is inert.
      if (mat.layers.y > 0) {
        albedo = eval_layer_ops(osl.layer_ops, mat.layers.x, mat.layers.y, 0,
                                albedo, textures, f.texture_count, object_p,
                                best.uv, images, image_textures, image_count,
                                uv_fp, obj_fp);
        roughness = eval_layer_ops(osl.layer_ops, mat.layers.x, mat.layers.y, 1,
                                   float3(roughness), textures, f.texture_count,
                                   object_p, best.uv, images, image_textures,
                                   image_count, uv_fp, obj_fp).x;
        specular = eval_layer_ops(osl.layer_ops, mat.layers.x, mat.layers.y, 2,
                                  float3(specular), textures, f.texture_count,
                                  object_p, best.uv, images, image_textures,
                                  image_count, uv_fp, obj_fp).x;
      }
      int model = int(mat.specular.w);
      // Stage A OSL surface dispatch (docs/design/29 §5.5). The program runs
      // once per hit after the authored texture/layer evaluation, writes only
      // its declared slots, and every BRDF below stays the fixed path. The
      // object-space hit payload matches the shader-space `P` contract (§6.6).
      float transmission_weight = mat.transmission.w;
      float3 emission_color = mat.emission.xyz;
      float emission_weight = mat.emission.w;
      // B2b5: the closure packet can own the additive sheen layer. Keep the
      // authored layer in locals so the closure branch can replace it without
      // mutating the material record.
      float3 sheen_color = mat.sheen.xyz;
      float sheen_weight = mat.sheen.w;
      float sheen_roughness = mat.dispersion.w;
      // B2b3/B2b4: a delta lobe owns the vertex's continuation. The closure
      // branch sets these and the sampling section reflects/refracts; the
      // fixed BRDF/NEE path is skipped for that vertex.
      bool delta_reflect = false;
      bool delta_refract = false;
      bool delta_pair = false;
      float3 delta_reflect_tint = float3(0.0f);
      float3 delta_reflect_f0 = float3(0.0f);
      float3 delta_refract_tint = float3(0.0f);
      float delta_eta = 0.0f;
      // B2b6: a packet with one diffuse and one finite microfacet lobe is
      // sampled as a two-lobe mixture. `mix_p_diffuse` is the pick-one
      // probability; the remaining probability selects the GGX lobe.
      bool osl_mixture = false;
      float3 mix_diffuse = float3(0.0f);
      float3 mix_metal_f0 = float3(0.0f);
      float mix_metal_roughness = 0.0f;
      float mix_p_diffuse = 0.5f;
      // B2b10: two or more finite microfacets (with optional diffuse/sheen) use
      // the generalized pick-one mixture. B2b11 also routes a thin-wall
      // transmission mixed with a finite lobe through it as one
      // discrete/continuous pick-one estimator.
      bool osl_multi = false;
      // B2b12: a delta reflection/refraction mixed with a finite lobe uses the
      // same discrete/continuous estimator as thin-wall transmission.
      bool osl_delta_mix = false;
      float3 osl_thin_transmission = float3(0.0f);
      // B2b18: explicit pick-one probabilities for the two discrete
      // strategies. `cont_scale` is the continuous finite branch; the thin-wall
      // pass-through and the delta reflection/refraction split the remainder.
      // They stay zero unless the packet carries that lobe.
      float osl_thin_prob = 0.0f;
      float osl_delta_prob = 0.0f;
      OslFiniteLobes multi_lobes;
      multi_lobes.count = 0;
      multi_lobes.p_diffuse = 0.0f;
      multi_lobes.cont_scale = 1.0f;
      multi_lobes.diffuse = float3(0.0f);
      multi_lobes.sheen = float3(0.0f);
      multi_lobes.sheen_roughness = 0.0f;
      multi_lobes.trans_count = 0;
      multi_lobes.trans_scale = 0.0f;
      multi_lobes.reflection_scale = 1.0f;
      for (int i = 0; i < 8; ++i) {
        multi_lobes.trans_tint[i] = float3(0.0f);
        multi_lobes.trans_eta[i] = 0.0f;
        multi_lobes.trans_ax[i] = 0.0f;
        multi_lobes.trans_ay[i] = 0.0f;
        multi_lobes.trans_tangent[i] = float3(0.0f);
        multi_lobes.trans_select[i] = 0.0f;
      }
      const bool osl_closure = mat.shader.x >= 0 && mat.shader.z == 1;
      if (mat.shader.x >= 0) {
        // O4 ray type: bounce zero is the camera path. Secondary ray types
        // (shadow/reflection/refraction/...) are a later service slice, so
        // they carry an empty mask and `raytype("camera")` is false there.
        const uint raytype_bits = (b == 0) ? 1u : 0u;
        const OslHit oh =
            make_osl_hit(best, object_p, r.d, meshes, mesh_count, tri_geom,
                         tri_shade, cone, f.half_h, f.inv_res.y, raytype_bits,
                         f.cam_pos, f.cam_fwd, f.cam_right, f.cam_up);
        if (osl_closure) {
          // Stage B closure dispatch (docs/design/29 §5.5). The transport
          // integrates emission, holdout, thin-wall transmission, diffuse
          // (B2b2b), a single isotropic microfacet reflection (B2b2c), the
          // delta mirror/refraction interface (B2b3/B2b4), the additive
          // sheen layer (B2b5) and the reflection-only dielectric coat
          // (B2b15). A dropped, unsupported or not-yet-sampled
          // lobe mix is reported through
          // `closure_status` and fails the render on the host by name.
          const int program = int(mat.shader.x);
          device OslClosurePacket &packet = osl.closure_packets[pixel];
          osl.closures[program](osl.params + int(mat.shader.y), oh, &packet,
                                osl.textures[program], osl.print_ring);
          const OslClosureTerms terms = integrate_osl_closure(packet);
          // A mixture of sampled lobes, a dropped lobe or an unrepresentable
          // lobe is reported instead of collapsing the packet.
          if (terms.overflow || terms.failure != 0u) {
            // Host-readable diagnostic: [program index + 1][reason]. The host
            // names the program and fails instead of publishing a simplified
            // image.
            osl.closure_status[0] =
                (uint(program) + 1u) * 256u +
                (terms.overflow ? 1u : terms.failure);
            break;
          }
          const float3 emitted = through * terms.emission;
          path += (b > 0) ? clamp_gi(emitted, f) : emitted;
          const bool delta_present =
              terms.has_delta_reflection || terms.has_delta_refraction;
          const bool finite_present =
              terms.has_diffuse || terms.has_microfacet || terms.has_sheen ||
              terms.has_transmission_lobe;
          if (finite_present) {
            // B2b2b/B2b2c/B2b5: the fixed path has a diffuse base, a GGX
            // metal base and one additive sheen layer. Map the packet onto
            // those fields so sampling, PDF and NEE/MIS parity are the same
            // code; a diffuse+sheen or metal+sheen packet is a real layered
            // material, not a per-lobe mixture. The packet owns the shading
            // description, so the fixed extension layers are not applied.
            // B2b6: one diffuse plus one finite microfacet lobe has no fixed
            // model (model 2's specular F0 is scalar), so it is kept as a
            // two-lobe mixture and sampled per lane below. A zero-weight
            // half falls back to the corresponding single-lobe fixed path.
            // B2b7: adding the additive sheen layer to a diffuse + scalar-F0
            // microfacet packet is exactly the fixed `Specular` model (model
            // 2), so route it there for bit-identical parity. B2b8: a coloured
            // F0 has no fixed model, so the same packet rides the two-lobe
            // mixture with the sheen term folded into the summed BRDF. B2b10:
            // two or more finite microfacets use the generalized pick-one
            // mixture, with the diffuse base and sheen riding along.
            const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
            const float diffuse_lum = dot(terms.diffuse, luma);
            const float metal_lum = dot(terms.microfacet, luma);
            const float sheen_lum = dot(terms.sheen, luma);
            // B2b14: the rough dielectric transmission lobes are finite lobes
            // on the lower hemisphere. Their weight colour is the lobe tint.
            float rough_trans_lum = 0.0f;
            for (uint j = 0; j < min(terms.transmissive_count, 8u); ++j)
              rough_trans_lum += dot(terms.trans_lobe_tint[j], luma);
            // B2b11: thin-wall transmission mixed with a finite lobe is one
            // discrete/continuous pick-one estimator. Sheen alone has no
            // sampling density, so that combination stays a named refusal.
            const bool thin_mix =
                terms.has_transmission &&
                (terms.has_diffuse || terms.has_microfacet);
            if (thin_mix && !(diffuse_lum > 0.0f || metal_lum > 0.0f)) {
              osl.closure_status[0] = (uint(program) + 1u) * 256u + 3u;
              break;
            }
            const bool multi_lobe =
                delta_present || thin_mix || terms.has_transmission_lobe ||
                terms.anisotropic_count > 0u ||
                (terms.microfacet_count > 1u && metal_lum > 0.0f);
            const bool layered_specular =
                terms.anisotropic_count == 0u && !delta_present &&
                !thin_mix && !terms.has_transmission_lobe &&
                terms.microfacet_count == 1u &&
                terms.has_diffuse && terms.has_microfacet &&
                terms.has_sheen && diffuse_lum > 0.0f && metal_lum > 0.0f &&
                sheen_lum > 0.0f && osl_scalar_color(terms.microfacet);
            osl_mixture = terms.anisotropic_count == 0u && !delta_present &&
                          !thin_mix && !terms.has_transmission_lobe &&
                          terms.microfacet_count == 1u &&
                          terms.has_diffuse && terms.has_microfacet &&
                          !layered_specular && diffuse_lum > 0.0f &&
                          metal_lum > 0.0f;
            if (layered_specular) {
              albedo = terms.diffuse;
              model = 2;
              specular = terms.microfacet.x;
              roughness = terms.microfacet_roughness;
            } else if (multi_lobe) {
              osl_multi = true;
              multi_lobes.count = int(min(terms.microfacet_count, 8u));
              multi_lobes.diffuse = terms.diffuse;
              multi_lobes.sheen = terms.sheen;
              multi_lobes.sheen_roughness = terms.sheen_roughness;
              // B2b13: the anisotropic tangent is rebuilt from the same hit
              // normal and world-space UV tangent the closure program saw.
              // Analytic planes have no UV tangent, so both sides fall back to
              // the Duff frame.
              const float3 aniso_n =
                  (best.mesh >= 0 && best.mesh < mesh_count &&
                   meshes[best.mesh].smooth_shading != 0)
                      ? best.sn
                      : best.n;
              float metal_total = 0.0f;
              float widest = 0.0f;
              for (int i = 0; i < multi_lobes.count; ++i) {
                multi_lobes.f0[i] = terms.microfacet_lobe_f0[i];
                multi_lobes.roughness[i] =
                    terms.microfacet_lobe_roughness[i];
                multi_lobes.ax[i] = terms.microfacet_lobe_ax[i];
                multi_lobes.ay[i] = terms.microfacet_lobe_ay[i];
                multi_lobes.aniso[i] =
                    terms.microfacet_lobe_ax[i] !=
                            terms.microfacet_lobe_ay[i]
                        ? 1.0f
                        : 0.0f;
                multi_lobes.tangent[i] =
                    multi_lobes.aniso[i] > 0.5f
                        ? osl_aniso_tangent(
                              aniso_n, oh.dPdu,
                              terms.microfacet_lobe_angle[i])
                        : float3(0.0f);
                metal_total += dot(multi_lobes.f0[i], luma);
                widest = max(widest, multi_lobes.roughness[i]);
              }
              const float p_diffuse =
                  (diffuse_lum > 0.0f && metal_total > 0.0f)
                      ? diffuse_lum / (diffuse_lum + metal_total)
                      : (diffuse_lum > 0.0f ? 1.0f : 0.0f);
              multi_lobes.p_diffuse = p_diffuse;
              for (int i = 0; i < multi_lobes.count; ++i) {
                multi_lobes.select[i] =
                    metal_total > 0.0f
                        ? (1.0f - p_diffuse) *
                              dot(multi_lobes.f0[i], luma) / metal_total
                        : 0.0f;
              }
              // B2b14: the transmission side of the finite branch. The packet
              // stores the material ior; on the interior side of the tracked
              // boundary the ratio is inverted (TIR then drops the lobe).
              const bool exiting_lobe =
                  inside >= 0 && best.material == inside;
              multi_lobes.trans_count =
                  int(min(terms.transmissive_count, 8u));
              for (int j = 0; j < multi_lobes.trans_count; ++j) {
                const float packet_eta = terms.trans_lobe_eta[j];
                multi_lobes.trans_tint[j] = terms.trans_lobe_tint[j];
                multi_lobes.trans_eta[j] =
                    exiting_lobe ? 1.0f / packet_eta : packet_eta;
                multi_lobes.trans_ax[j] = terms.trans_lobe_ax[j];
                multi_lobes.trans_ay[j] = terms.trans_lobe_ay[j];
                multi_lobes.trans_tangent[j] = osl_aniso_tangent(
                    aniso_n, oh.dPdu, terms.trans_lobe_angle[j]);
                multi_lobes.trans_select[j] =
                    rough_trans_lum > 0.0f
                        ? dot(multi_lobes.trans_tint[j], luma) /
                              rough_trans_lum
                        : 0.0f;
                widest = max(widest, sqrt(max(terms.trans_lobe_ax[j],
                                              terms.trans_lobe_ay[j])));
              }
              const float finite_total =
                  diffuse_lum + metal_total + rough_trans_lum;
              multi_lobes.trans_scale =
                  multi_lobes.trans_count > 0
                      ? (finite_total > 0.0f
                             ? rough_trans_lum / finite_total
                             : 1.0f)
                      : 0.0f;
              multi_lobes.reflection_scale = 1.0f - multi_lobes.trans_scale;
              // B2b18: thin-wall transmission is a discrete pass-through and
              // shares the pick-one estimator. A packet with only thin-wall
              // plus finite lobes keeps the B2b11 split; a thin+delta packet
              // gets explicit probabilities in the delta overlay below.
              if (terms.has_transmission) {
                const float thin_trans_lum = dot(terms.transmission, luma);
                const float total = thin_trans_lum + finite_total;
                multi_lobes.cont_scale =
                    total > 0.0f ? finite_total / total : 1.0f;
                osl_thin_prob =
                    total > 0.0f ? thin_trans_lum / total : 0.0f;
                osl_thin_transmission = terms.transmission;
              }
              albedo = (terms.has_diffuse && diffuse_lum > 0.0f)
                           ? terms.diffuse
                           : terms.microfacet;
              model = 0;
              // The cone footprint follows the widest glossy lobe.
              roughness = widest;
            } else if (osl_mixture) {
              mix_diffuse = terms.diffuse;
              mix_metal_f0 = terms.microfacet;
              mix_metal_roughness = terms.microfacet_roughness;
              mix_p_diffuse = diffuse_lum / (diffuse_lum + metal_lum);
              albedo = terms.diffuse;
              model = 0;
              // The cone footprint follows the glossy half of the mixture.
              roughness = terms.microfacet_roughness;
            } else if (terms.has_microfacet && metal_lum > 0.0f) {
              albedo = terms.microfacet;
              model = 1;
              roughness = terms.microfacet_roughness;
            } else {
              albedo = terms.has_diffuse ? terms.diffuse : float3(0.0f);
              model = 0;
              roughness = 0.0f;
            }
            if (!layered_specular) specular = 0.0f;
            transmission_weight = 0.0f;
            emission_color = float3(0.0f);
            emission_weight = 0.0f;
            sheen_color = terms.has_sheen ? terms.sheen : float3(0.0f);
            sheen_weight = terms.has_sheen ? 1.0f : 0.0f;
            sheen_roughness = terms.has_sheen ? terms.sheen_roughness : 0.0f;
            if (delta_present) {
              // B2b12: overlay the discrete delta state on the finite mapping.
              // The finite branch keeps its albedo/cone and supplies the
              // continuous density; `cont_scale` is the probability of that
              // branch, so the delta branch is taken with `1 - cont_scale`.
              delta_reflect = terms.has_delta_reflection;
              delta_refract = terms.has_delta_refraction;
              delta_pair = delta_reflect && delta_refract;
              delta_reflect_tint = terms.delta_reflection_tint;
              delta_reflect_f0 = terms.delta_reflection_f0;
              delta_refract_tint = terms.delta_refraction_tint;
              delta_eta = delta_refract ? terms.delta_refraction_eta
                                        : terms.delta_reflection_eta;
              osl_delta_mix = true;
              model = 0;
              specular = 0.0f;
              transmission_weight = 0.0f;
              emission_color = float3(0.0f);
              emission_weight = 0.0f;
              const float delta_lum =
                  delta_pair
                      ? max(dot(delta_reflect_tint, luma),
                            dot(delta_refract_tint, luma))
                      : (delta_refract ? dot(delta_refract_tint, luma)
                                       : dot(delta_reflect_tint, luma));
              const float finite_total =
                  diffuse_lum + metal_lum + rough_trans_lum;
              // B2b18: the discrete strategies split the non-continuous
              // probability. A thin-wall pass-through and a delta branch can
              // both coexist with the finite lobes.
              const float thin_trans_lum =
                  terms.has_transmission ? dot(terms.transmission, luma)
                                         : 0.0f;
              const float total = finite_total + thin_trans_lum + delta_lum;
              multi_lobes.cont_scale =
                  total > 0.0f ? finite_total / total : 0.0f;
              osl_thin_prob = total > 0.0f ? thin_trans_lum / total : 0.0f;
              osl_delta_prob = total > 0.0f ? delta_lum / total : 0.0f;
              if (terms.has_transmission)
                osl_thin_transmission = terms.transmission;
            }
          } else if (delta_present) {
            // B2b3/B2b4: `reflection()` is a delta mirror and `refraction()`
            // its Fresnel transmission half. A pair with one ior is a single
            // dielectric interface sampled as a Fresnel branch in the
            // sampling section. Keep the accumulated tints and ior; the packet
            // owns the shading description, so the fixed extension layers are
            // not applied.
            delta_reflect = terms.has_delta_reflection;
            delta_refract = terms.has_delta_refraction;
            delta_pair = delta_reflect && delta_refract;
            delta_reflect_tint = terms.delta_reflection_tint;
            delta_reflect_f0 = terms.delta_reflection_f0;
            delta_refract_tint = terms.delta_refraction_tint;
            delta_eta = delta_refract ? terms.delta_refraction_eta
                                      : terms.delta_reflection_eta;
            albedo = terms.delta_reflection_f0;
            model = 0;
            roughness = 0.0f;
            specular = 0.0f;
            transmission_weight = 0.0f;
            emission_color = float3(0.0f);
            emission_weight = 0.0f;
            sheen_weight = 0.0f;  // sheen+delta is a mixture refusal
            if (terms.has_transmission) {
              // B2b18: thin-wall transmission mixed with a delta branch and
              // no continuous lobe. Both are discrete events, so pick one by
              // its luminance share and divide the chosen weight by that
              // share; the other branch is skipped. The pick is drawn once in
              // the continuation below, exactly like the finite mixture.
              const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
              const float thin_trans_lum = dot(terms.transmission, luma);
              const float delta_lum =
                  delta_pair
                      ? max(dot(delta_reflect_tint, luma),
                            dot(delta_refract_tint, luma))
                      : (delta_refract ? dot(delta_refract_tint, luma)
                                       : dot(delta_reflect_tint, luma));
              const float total = thin_trans_lum + delta_lum;
              osl_multi = true;
              osl_delta_mix = true;
              osl_thin_transmission = terms.transmission;
              multi_lobes.cont_scale = 0.0f;
              osl_thin_prob = total > 0.0f ? thin_trans_lum / total : 1.0f;
              osl_delta_prob = total > 0.0f ? delta_lum / total : 0.0f;
            }
          } else {
            through *= terms.transmission;
            if (!finite3(through)) break;
            if (b == 0)
              aov_albedo = clamp(terms.emission + terms.transmission,
                                 float3(0.0f), float3(1.0f));
            // Thin-wall pass-through: keep the direction, consume the lobe
            // weight as throughput, and skip the fixed BRDF/NEE path.
            if (!terms.has_transmission) break;
            sheen_weight = 0.0f;  // sheen+transmission is a mixture refusal
            prev_pos = hp;
            prev_pdf = 0.0f;
            prev_specular = true;
            prev_use_mis = false;
            delta_since_diffuse = true;
            next_aspect = 3;
            r.o = hp + r.d * 1e-3f;
            continue;
          }
        }
        // Stage A surface dispatch. A closure program owns the shading
        // description and has no surface-table entry; its branch above either
        // continues or falls through to the fixed BRDF with the packet values.
        if (!osl_closure) {
          const OslSurface values = osl.programs[int(mat.shader.x)](
              osl.params + int(mat.shader.y), oh,
              osl.textures[int(mat.shader.x)], osl.print_ring);
          const uint mask = values.mask;
          if (mask & 1u) albedo = values.albedo;
          if (mask & 2u) roughness = clamp(values.roughness, 0.0f, 1.0f);
          if (mask & 4u)
            specular = clamp(dot(values.f0, float3(0.2126f, 0.7152f, 0.0722f)),
                             0.0f, 1.0f);
          if (mask & 8u)
            transmission_weight = clamp(values.transmission, 0.0f, 1.0f);
          if (mask & 16u) emission_color = values.emission_color;
          if (mask & 32u) emission_weight = max(0.0f, values.emission_weight);
        }
      }
      // Oren-Nayar's sigma uses the material's own roughness (mirrors
      // effective_diffuse_roughness in render.cpp); -1 keeps the historical
      // fallback to the glossy roughness, measured after any shader override.
      const float diffuse_roughness =
          mat.surface.z >= 0.0f ? mat.surface.z : roughness;
      // A delta mirror/refraction owns the continuation: no NEE and no MIS.
      // B2b12: a delta mixed with a finite lobe keeps NEE/BSDF MIS for the
      // continuous branch; only a pure delta owns the whole vertex.
      const bool delta_event =
          (delta_reflect || delta_refract) && !osl_delta_mix;
      const bool trans = model == 2 && transmission_weight > 0.0f;
      if (b == 0) aov_albedo = albedo;

      // Beer absorption for the segment just traveled inside a medium.
      if (inside >= 0 && inside < f.material_count) {
        device const Material &m = materials[inside];
        through *= beer_tint(m.transmission.xyz, m.media.y, best.t);
        if (!finite3(through)) break;
      }
      const bool same_boundary = inside >= 0 && best.material == inside;
      if (inside >= 0 && !same_boundary) {
        // A hit on any other surface ends the tracked medium (the
        // documented B1 simplification standing in for nested media).
        inside = -1;
        inside_band = -1;
      }

      // Direct sun with a full-visibility shadow ray. Skipped on the
      // interior side of the tracked boundary. Terminator policy
      // (docs/architecture/10 §3): BRDF evaluation uses the shading normal
      // when the mesh opts into smooth shading; ray construction and the
      // visibility gate stay geometric.
      float3 brdf_n = best.n;
      if (best.mesh >= 0 && best.mesh < mesh_count &&
          meshes[best.mesh].smooth_shading != 0) {
        brdf_n = best.sn;
      }
      // Phase H round edges (mirrors src/core/render.cpp). Derived from the
      // hit triangle on demand; no crease payload rides on the Hit record.
      if (best.mesh >= 0) {
        brdf_n = rounded_edge_normal(tri_shade, best.tri, best.u, best.v,
                                     mat.surface.x, mat.surface.y, brdf_n);
      }
      // Phase B3 bump/normal maps (mirrors src/core/render.cpp). The coating
      // maps are relative to the base perturbed normal.
      brdf_n = eval_shading_normal(mat, false, brdf_n, tri_geom, tri_shade,
                                   best.tri, object_p, best.uv, textures,
                                   f.texture_count, images, image_textures,
                                   image_count, uv_fp, obj_fp);
      float3 coat_n = brdf_n;
      if (mat.coat.w > 0.0f) {
        coat_n = eval_shading_normal(mat, true, brdf_n, tri_geom, tri_shade,
                                     best.tri, object_p, best.uv,
                                     textures, f.texture_count, images,
                                     image_textures, image_count, uv_fp, obj_fp);
      }
      // OV3: only cosine-sampled diffuse lobes have a validated BSDF density
      // (cos/pi). Oren-Nayar at roughness 0 is the Lambert fast path exactly;
      // at nonzero roughness the sampling density is still cosine but the
      // albedo-only throughput used here would not match f*cos/pdf, so it
      // stays on the legacy gather. Metal/glass/coat/sheen stay there too.
      // B2b6/B2b10's finite-lobe mixture has its own explicit density, so it
      // is a MIS receiver even though it is not the fixed cosine path.
      const bool use_mis =
          !delta_event && model == 0 && !osl_mixture && !osl_multi &&
          (int(mat.media.w) == 0 || !(diffuse_roughness > 0.0f)) && !trans &&
          sheen_weight <= 0.0f && mat.coat.w <= 0.0f;
      const bool mis_receiver = use_mis || osl_mixture || osl_multi;
      const float3 emitted = emission_color * emission_weight;
      const bool emissive =
          dot(emitted, float3(0.2126f, 0.7152f, 0.0722f)) > 0.0f;
      int hit_light = -1;
      if (best.mesh >= 0 && best.tri >= 0 && best.tri < f.tri_count)
        hit_light = tri_light[best.tri];
      bool emissive_front = best.mesh < 0 || dot(best.n, -r.d) > 0.0f;
      if (hit_light >= 0 && lights[hit_light].two_sided.x > 0.5f)
        emissive_front = true;

      // Emitted radiance is visible on the camera hit and gathered from
      // BSDF-sampled hits. In MIS mode the gather is balanced against the
      // light-table NEE that already sampled the same triangle. When the
      // caustic map owns a diffuse -> glass -> emitter path, skip it here.
      const bool caustic_owns_emitter =
          caustics_run && after_diffuse && delta_since_diffuse;
      if (!same_boundary && emissive && emissive_front &&
          !caustic_owns_emitter) {
        if (b == 0) {
          path += through * emitted;
        } else if (!prev_use_mis) {
          path += clamp_gi(through * emitted, f);
        } else if (direct_mode != 1) {
          float w = 1.0f;
          if (direct_mode == 2 && !prev_specular && prev_pdf > 0.0f &&
              hit_light >= 0) {
            const float p_light =
                light_pdf_sa(lights, tri_geom, hit_light, prev_pos, hp);
            if (p_light > 0.0f) w = prev_pdf / (prev_pdf + p_light);
          }
          path += clamp_gi(through * emitted * w, f);
        }
      }

      // OV3.5: add the photon-map estimate at every eligible Lambert vertex,
      // including the primary hit and the final gather-only bounce.
      if (caustics_run && use_mis) {
        const float3 caustic = caustic_gather(caustic_params, caustic_photons,
                                              caustic_heads, caustic_next, hp,
                                              brdf_n, albedo);
        const float3 term = through * caustic;
        path += (b > 0) ? clamp_gi(term, f) : term;
        // LT2 (docs/design/58 §2): a receiver that the map cannot resolve
        // votes its position for the next batch. The vote partition matches
        // the map's deposit partition (post-delta Lambert), so only the
        // transport the map owns is proposed.
        if (caustic_params.v2.x > 0.0f && after_diffuse &&
            delta_since_diffuse && dot(caustic, caustic) == 0.0f) {
          photon_vote_push(photon_votes, photon_vote_count,
                           int(caustic_params.v2.z + 0.5f),
                           uint(f.pass_index) + 1u, hp);
        }
      }

      // The final indirect vertex is gather-only: no NEE and no BSDF sample.
      // The primary hit is always directly lit even when the depth budget is
      // one, so `maxDepth = 1` stays a lit image.
      if (b + 1 >= f.bounces && b > 0) break;

      if (!delta_event && !same_boundary && direct_mode != 0) {
        float3 l_dir = f.sun_dir.xyz;
        float3 bias = hp + best.n * 1e-3f;
        int shadowed = 0;
        if (dot(l_dir, best.n) > 0.0f)
          shadowed = occluded(Ray{bias, l_dir}, f, spheres, planes, sdfs,
                              tri_geom, nodes, tri_shade, meshes, materials,
                              f.material_count, 1e30f, accel);
        if (shadowed == 0) {
          const float3 f0 = fixed_specular_f0(mat, specular, trans);
          const float diffuse_scale =
              trans ? (1.0f - transmission_weight) : 1.0f;
          const float3 sun_brdf_value =
              osl_multi
                  ? osl_finite_brdf_ndl(multi_lobes, brdf_n, l_dir, -r.d)
                  : (osl_mixture
                         ? osl_mix_brdf_ndl(brdf_n, l_dir, -r.d, mix_diffuse,
                                            mix_metal_f0, mix_metal_roughness,
                                            sheen_color, sheen_roughness)
                         : sun_brdf(brdf_n, l_dir, -r.d, model, mat.surface.w,
                                    albedo,
                                    roughness, f0, diffuse_scale,
                                    int(mat.media.w), diffuse_roughness,
                                    sheen_color, sheen_weight, sheen_roughness,
                                    mat.coat.w, mat.coat.x, mat.coat.y,
                                    mat.coat.z, coat_n));
          float3 sun = through * sun_brdf_value * f.sun_color.xyz;
          path += (b > 0) ? clamp_gi(sun, f) : sun;
        }

        // OV3: one CDF-selected light per bounce, then `taps` independent
        // samples of that light. Delta lights divide by the discrete
        // selection probability; area/emissive lights use the area->solid
        // angle pdf and combine with the BSDF sample through MIS.
        if (f.env0.x > 0) {
          const int li = select_light(lights, f.env0.x, rng.unit());
          device const Light &light = lights[li];
          const int ltype = int(light.direction_type.w + 0.5f);
          const int kind = int(light.sample.w + 0.5f);
          // Emissive triangles are also seen by the BSDF gather. Without a
          // MIS weight (non-Lambert lobes) the gather is the estimator, so the
          // NEE sample is skipped rather than counted twice. Analytic lights
          // have no geometry and stay NEE-only at every lobe.
          const bool skip_tri_nee = kind == 1 && !mis_receiver;
          const bool light_shadows = light.two_sided.z > 0.5f;
          int taps = max(1, int(light.right_samples.w + 0.5f));
          // Mirrors light_taps() in render.cpp: shadow samples are only
          // meaningful when the light casts shadows. A delta light with no
          // softness also re-samples the identical point on every tap (the
          // jitter is gated by softness), so extra taps are N copies of one
          // shadow ray. Area and emissive triangles stay multi-tap when
          // shadows are on: each tap is an independent area sample.
          if (!light_shadows ||
              (kind == 0 && ltype != 3 && light.up_softness.w <= 0.0f))
            taps = 1;
          float3 sum = float3(0.0f);
          float vote_lum = 0.0f;
          if (!skip_tri_nee) {
          for (int tap = 0; tap < taps; ++tap) {
            LightSample ls = sample_light_at(lights, li, tri_geom, hp, rng);
            if (!ls.valid) continue;
            float attenuation = 1.0f;
            if (kind == 0 && ltype == 2) {
              const float3 from_light =
                  normalize(hp - light.position_range.xyz);
              const float cosang = dot(light.direction_type.xyz, from_light);
              const float outer = cos(light.size_cone.z);
              const float inner = cos(light.size_cone.z *
                                      (1.0f - light.size_cone.w));
              if (cosang <= outer) continue;
              if (inner > outer) {
                float t = (cosang - outer) / (inner - outer);
                t = max(0.0f, min(1.0f, t));
                attenuation *= t * t * (3.0f - 2.0f * t);
              }
            }
            if (kind == 0 && ltype != 0 && ltype != 3) {
              attenuation *= 1.0f / max(ls.dist * ls.dist, 1e-6f);
              if (light.position_range.w > 0.0f) {
                const float x = ls.dist / light.position_range.w;
                if (x >= 1.0f) continue;
                const float w = 1.0f - x * x * x * x;
                attenuation *= w * w;
              }
            }
            if (dot(ls.wi, best.n) <= 0.0f) continue;
            // Measure the shadow distance from the normal-offset origin so
            // an emissive sample never hits its own triangle at grazing
            // angles. Mirrors the CPU oracle.
            const float3 shadow_origin =
                hp + best.n * (1e-3f + light.weights_bias.z);
            float3 shadow_dir = ls.wi;
            float max_t = 1e30f;
            if (!ls.delta) {
              const float3 to_light = ls.p - shadow_origin;
              const float t_light = length(to_light);
              if (t_light <= 1e-3f) continue;
              max_t = max(1e-3f, t_light - 1e-4f);
              if (t_light > 1e-9f) shadow_dir = to_light * (1.0f / t_light);
            }
            if (light_shadows) {
              const int shadowed_light =
                  occluded(Ray{shadow_origin, shadow_dir}, f, spheres, planes,
                           sdfs, tri_geom, nodes, tri_shade, meshes, materials,
                           f.material_count, max_t, accel);
              if (shadowed_light != 0) continue;
            }
            float3 brdf;
            if (osl_multi) {
              brdf = osl_finite_brdf_ndl(multi_lobes, brdf_n, ls.wi, -r.d);
            } else if (osl_mixture) {
              brdf = osl_mix_brdf_ndl(brdf_n, ls.wi, -r.d, mix_diffuse,
                                      mix_metal_f0, mix_metal_roughness,
                                      sheen_color, sheen_roughness);
            } else {
              float3 diff_part, spec_part;
              direct_brdf_parts(
                  brdf_n, ls.wi, -r.d, model, mat.surface.w, albedo, roughness,
                  fixed_specular_f0(mat, specular, trans),
                  trans ? (1.0f - transmission_weight) : 1.0f,
                  int(mat.media.w), diffuse_roughness, sheen_color,
                  sheen_weight, sheen_roughness, mat.coat.w, mat.coat.x,
                  mat.coat.y, mat.coat.z, coat_n, diff_part, spec_part);
              brdf = kind == 1
                         ? diff_part + spec_part
                         : diff_part * light.weights_bias.x +
                               spec_part * light.weights_bias.y;
            }
            // S1b vote: the geometry/visibility-weighted contribution before
            // any Monte Carlo pdf division, exactly like the CPU oracle. Using
            // the final `sum` instead would reward a light merely because it
            // was picked rarely (the 1/p feedback loop).
            if (f.sdf.y > 0)
              vote_lum += dot(brdf * ls.le * attenuation,
                              float3(0.2126f, 0.7152f, 0.0722f));
            if (ls.delta) {
              sum += brdf * ls.le * attenuation / ls.p_select;
            } else {
              // Only MIS mode balances NEE against the BSDF sample.
              const bool mis_weight = mis_receiver && direct_mode == 2;
              const float p_bsdf =
                  mis_weight
                      ? (osl_multi
                             ? osl_finite_pdf(multi_lobes, brdf_n, ls.wi, -r.d)
                             : (osl_mixture
                                    ? osl_mix_pdf(brdf_n, ls.wi, -r.d,
                                                  mix_p_diffuse,
                                                  mix_metal_roughness)
                                    : max(0.0f, dot(brdf_n, ls.wi)) /
                                          TETOPATH_PI))
                      : 0.0f;
              const float mis =
                  mis_weight ? ls.pdf_sa / (ls.pdf_sa + p_bsdf) : 1.0f;
              sum += brdf * ls.le * (mis / ls.pdf_sa);
            }
          }
          if (f.sdf.y > 0 && taps > 0) {
            const uint q = light_vote_quantize(vote_lum / float(taps));
            if (q != 0u) {
              const uint slot = atomic_fetch_add_explicit(
                  osl.light_vote_cursor, 1u, memory_order_relaxed);
              if (slot < uint(f.sdf.y))
                osl.light_vote_obs[slot] = LightVoteObs{uint(li), q};
            }
          }
          if (taps > 1) sum *= (1.0f / float(taps));
          const float3 lit = through * sum;
          path += (b > 0) ? clamp_gi(lit, f) : lit;
          }
        }

        // Environment NEE: uniform sphere sampling, balanced against the
        // BSDF sample. HDRI importance sampling is a later slice. The infinite
        // environment is also seen by the BSDF gather, so this runs only where
        // the balance heuristic can weight the gather (Lambert or the B2b6
        // two-lobe mixture, both of which have an explicit density).
        if (mis_receiver && f.env0.y != 0) {
          float p_light = 0.0f;
          // Draw both uniforms before the call so the branch order is fixed;
          // with the CDF disabled this is the historical z-then-phi stream.
          const float env_u1 = rng.unit();
          const float env_u2 = rng.unit();
          const float3 wi = sample_environment_direction(
              env_records, env_u1, env_u2, p_light);
          // Environment NEE is occluded by local geometry exactly like an
          // analytic light. Mirrors the CPU oracle.
          const float3 env_origin = hp + best.n * 1e-3f;
          const bool env_visible =
              dot(wi, best.n) > 0.0f &&
              occluded(Ray{env_origin, wi}, f, spheres, planes, sdfs, tri_geom,
                       nodes, tri_shade, meshes, materials, f.material_count,
                       1e30f, accel) == 0;
          if (env_visible) {
            const float3 env = environment_color(wi, 1, env_records, images,
                                                 image_textures, image_count);
            float3 brdf;
            if (osl_multi) {
              brdf = osl_finite_brdf_ndl(multi_lobes, brdf_n, wi, -r.d);
            } else if (osl_mixture) {
              brdf = osl_mix_brdf_ndl(brdf_n, wi, -r.d, mix_diffuse,
                                      mix_metal_f0, mix_metal_roughness,
                                      sheen_color, sheen_roughness);
            } else {
              float3 diff_part, spec_part;
              direct_brdf_parts(
                  brdf_n, wi, -r.d, model, mat.surface.w, albedo, roughness,
                  fixed_specular_f0(mat, specular, trans),
                  trans ? (1.0f - transmission_weight) : 1.0f,
                  int(mat.media.w), diffuse_roughness, sheen_color,
                  sheen_weight, sheen_roughness, mat.coat.w, mat.coat.x,
                  mat.coat.y, mat.coat.z, coat_n, diff_part, spec_part);
              brdf = diff_part + spec_part;
            }
            const bool mis_weight = mis_receiver && direct_mode == 2;
            const float p_bsdf =
                mis_weight
                    ? (osl_multi
                           ? osl_finite_pdf(multi_lobes, brdf_n, wi, -r.d)
                           : (osl_mixture
                                  ? osl_mix_pdf(brdf_n, wi, -r.d,
                                                mix_p_diffuse,
                                                mix_metal_roughness)
                                  : max(0.0f, dot(brdf_n, wi)) / TETOPATH_PI))
                    : 0.0f;
            const float mis =
                mis_weight ? p_light / (p_light + p_bsdf) : 1.0f;
            const float3 lit = through * brdf * env * (mis / p_light);
            path += (b > 0) ? clamp_gi(lit, f) : lit;
          }
        }
      }
      // No BSDF sample when this was the last scheduled vertex.
      if (b + 1 >= f.bounces) break;

      // LT1 shaped Russian roulette. Off takes no draw, so the historical
      // sample stream stays bit-identical. On: continue with probability
      // p = clamp(luminance^power, 0.05, 1) and divide the throughput by p so
      // termination redistributes variance instead of darkening.
      if (f.transport.x > 0.0f) {
        const float lum = dot(through, float3(0.2126f, 0.7152f, 0.0722f));
        if (!(lum > 0.0f)) break;
        float p = pow(lum, f.transport.x);
        p = clamp(p, 0.05f, 1.0f);
        if (!(rng.unit() < p)) break;
        through *= 1.0f / p;
        if (!finite3(through)) break;
      }

      Ray rr;
      // B2b12/B2b18: choose the discrete branch or the finite branch once, so
      // the delta branches below are skipped on the continuous path and the
      // delta throughput is divided by its selection probability. When a
      // thin-wall pass-through and a delta branch coexist, one draw picks
      // among continuous, thin and delta in that order.
      bool delta_take_continuous = false;
      float delta_mixed_scale = 1.0f;
      const bool osl_thin_delta_mix =
          osl_delta_mix && osl_thin_prob > 0.0f;
      bool osl_take_thin = false;
      if (osl_delta_mix) {
        if (osl_thin_delta_mix) {
          const float u = rng.unit();
          if (u < multi_lobes.cont_scale) {
            delta_take_continuous = true;
          } else if (u < multi_lobes.cont_scale + osl_thin_prob) {
            delta_take_continuous = true;
            osl_take_thin = true;
          } else {
            delta_mixed_scale = 1.0f / max(osl_delta_prob, 1e-9f);
          }
        } else if (rng.unit() < multi_lobes.cont_scale) {
          delta_take_continuous = true;
        } else {
          delta_mixed_scale =
              1.0f / max(1.0f - multi_lobes.cont_scale, 1e-9f);
        }
      }
      if (delta_pair && !delta_take_continuous) {
        // B2b4 dielectric interface: `reflection` + `refraction` with one ior.
        // Sample the Fresnel branch (reflect with probability F, refract with
        // 1-F) and keep the lobe tints; TIR always reflects. This is the same
        // estimator as the fixed glass path, so no weight is divided by the
        // branch probability.
        if (f.budgets.z >= 0 && specular_events >= f.budgets.z) break;
        ++specular_events;
        const float eta = delta_eta;
        const bool exiting = same_boundary;
        float3 n_eff = best.n;
        if (dot(r.d, n_eff) > 0.0f) n_eff = -n_eff;
        const float cos_i = max(0.0f, -dot(r.d, n_eff));
        const float ratio = exiting ? eta : 1.0f / eta;
        const float k = 1.0f - ratio * ratio * (1.0f - cos_i * cos_i);
        const float f = (k < 0.0f) ? 1.0f : schlick(schlick_f0(eta), cos_i);
        const float u = rng.unit();
        if (u < f) {
          through *= delta_reflect_tint * delta_mixed_scale;
          rr.o = hp + n_eff * 1e-3f;
          rr.d = reflect_dir(r.d, n_eff);
          next_aspect = 2;
        } else {
          float3 rd;
          refract_dir(r.d, n_eff, ratio, &rd);
          through *= delta_refract_tint * delta_mixed_scale;
          rr.o = hp - n_eff * 1e-3f;
          rr.d = rd;
          if (exiting) {
            inside = -1;
            inside_band = -1;
          } else {
            inside = best.material;
            inside_band = -1;
          }
          next_aspect = 3;
        }
        if (!finite3(through)) break;
        prev_pos = hp;
        prev_pdf = 0.0f;
        prev_specular = true;
        prev_use_mis = false;
        delta_since_diffuse = true;
        r = rr;
        continue;
      }
      if (delta_refract && !delta_take_continuous) {
        // B2b4 standalone `refraction`: pure Fresnel transmission (weight
        // 1 - F). TIR transmits nothing, matching OSL's transmission-only
        // closure when no reflection lobe is present.
        if (f.budgets.z >= 0 && specular_events >= f.budgets.z) break;
        ++specular_events;
        const float eta = delta_eta;
        const bool exiting = same_boundary;
        float3 n_eff = best.n;
        if (dot(r.d, n_eff) > 0.0f) n_eff = -n_eff;
        const float cos_i = max(0.0f, -dot(r.d, n_eff));
        const float ratio = exiting ? eta : 1.0f / eta;
        const float k = 1.0f - ratio * ratio * (1.0f - cos_i * cos_i);
        const float f = (k < 0.0f) ? 1.0f : schlick(schlick_f0(eta), cos_i);
        through *= delta_refract_tint * (1.0f - f) * delta_mixed_scale;
        if (!finite3(through)) break;
        float3 rd;
        if (!refract_dir(r.d, n_eff, ratio, &rd)) break;  // TIR: weight 0
        rr.o = hp - n_eff * 1e-3f;
        rr.d = rd;
        if (exiting) {
          inside = -1;
          inside_band = -1;
        } else {
          inside = best.material;
          inside_band = -1;
        }
        prev_pos = hp;
        prev_pdf = 0.0f;
        prev_specular = true;
        prev_use_mis = false;
        delta_since_diffuse = true;
        next_aspect = 3;
        r = rr;
        continue;
      }
      if (delta_reflect && !delta_take_continuous) {
        // B2b3 delta mirror. The mirror direction is the only one possible, so
        // it is a delta event: no NEE, no PDF, and the Schlick Fresnel weight
        // is applied to the throughput. Two linear sums keep additive mirrors
        // exact under Schlick: F = s*sum(tint) + (1-s)*sum(tint*f0).
        if (f.budgets.z >= 0 && specular_events >= f.budgets.z) break;
        ++specular_events;
        float3 n_eff = best.n;
        if (dot(r.d, n_eff) > 0.0f) n_eff = -n_eff;
        const float cos_i = max(0.0f, -dot(r.d, n_eff));
        const float s = pow5(1.0f - cos_i);
        through *=
            (delta_reflect_tint * s + delta_reflect_f0 * (1.0f - s)) *
            delta_mixed_scale;
        if (!finite3(through)) break;
        rr.o = hp + n_eff * 1e-3f;
        rr.d = reflect_dir(r.d, n_eff);
        prev_pos = hp;
        prev_pdf = 0.0f;
        prev_specular = true;
        prev_use_mis = false;
        delta_since_diffuse = true;
        next_aspect = 2;
        r = rr;
        continue;
      }
      if (same_boundary && !osl_delta_mix && !osl_closure) {
        if (f.budgets.z >= 0 && specular_events >= f.budgets.z) break;
        ++specular_events;
        // Interior side of the tracked boundary: Fresnel-exit or TIR.
        // Draw order: one Fresnel draw. B1b: the exit uses the entry
        // band's wavelength IOR.
        float3 n_eff = best.n;
        if (dot(r.d, n_eff) > 0.0f) n_eff = -n_eff;
        const float n_use = (inside_band >= 0)
                                ? dispersion_ior(mat, inside_band)
                                : mat.media.x;
        const float f0 = schlick_f0(n_use);
        const float cos_i = max(0.0f, -dot(r.d, n_eff));
        const float k = 1.0f - n_use * n_use * (1.0f - cos_i * cos_i);
        const float u = rng.unit();
        // Fresnel reflectance uses the incident angle, not cos_t = sqrt(k).
        const float f_exit = (k < 0.0f) ? 1.0f : schlick(f0, cos_i);
        if (u < f_exit) {
          rr.o = hp + n_eff * 1e-3f;
          rr.d = reflect_dir(r.d, n_eff);
          next_aspect = 2;
        } else {
          float3 rd;
          refract_dir(r.d, n_eff, n_use, &rd);
          rr.o = hp - n_eff * 1e-3f;
          rr.d = rd;
          inside = -1;
          inside_band = -1;
          next_aspect = 3;
        }
        prev_pos = hp;
        prev_pdf = 0.0f;
        prev_specular = true;
        prev_use_mis = false;
        delta_since_diffuse = true;
        r = rr;
        continue;
      }
      if (trans) {
        // Exterior side: weight-blend the glass lobe (Fresnel reflect /
        // Snell refract) with the legacy bounce so `transmission` keeps a
        // continuous meaning.
        const float w = rng.unit();
        if (w < transmission_weight) {
          if (f.budgets.z >= 0 && specular_events >= f.budgets.z) break;
          ++specular_events;
          float3 n_eff = best.n;
          if (dot(r.d, n_eff) > 0.0f) n_eff = -n_eff;
          // B1b draw order: weight, band (dispersive only), Fresnel.
          int band = -1;
          float n_use = mat.media.x;
          if (is_dispersive(mat)) {
            band = int(rng.unit() * 8);
            if (band >= 8) band = 7;
            n_use = dispersion_ior(mat, band);
          }
          const float f0 = schlick_f0(n_use);
          const float fres = schlick(f0, max(0.0f, -dot(r.d, n_eff)));
          const float u = rng.unit();
          if (u < fres) {
            rr.o = hp + n_eff * 1e-3f;
            rr.d = reflect_dir(r.d, n_eff);
            next_aspect = 2;
          } else {
            float3 rd;
            if (!refract_dir(r.d, n_eff, 1.0f / n_use, &rd)) {
              rr.o = hp + n_eff * 1e-3f;
              rr.d = reflect_dir(r.d, n_eff);
              next_aspect = 2;
            } else {
              rr.o = hp - n_eff * 1e-3f;
              rr.d = rd;
              inside = best.material;
              inside_band = band;
              if (band >= 0) through *= kBandGain[band];
              next_aspect = 3;
            }
          }
          if (!finite3(through)) break;
          prev_pos = hp;
          prev_pdf = 0.0f;
          prev_specular = true;
          prev_use_mis = false;
          delta_since_diffuse = true;
          r = rr;
          continue;
        }
        // falls through to the legacy bounce below
      }

      // LT1 class budget: the class of the event we are about to sample. The
      // current vertex has already contributed NEE, emission and the caustic
      // gather, so exhausting a budget stops only the continuation.
      if (use_mis) {
        if (f.budgets.x >= 0 && diffuse_events >= f.budgets.x) break;
        ++diffuse_events;
      } else {
        if (f.budgets.y >= 0 && glossy_events >= f.budgets.y) break;
        ++glossy_events;
      }

      // Coat darkening attenuates every layer under the coat, including
      // secondary bounces (docs/architecture/11 §4); exactly 1 at coat = 0.
      const float base_scale = 1.0f - mat.coat.w * mat.coat.z;
      prev_pos = hp;
      rr.o = hp + best.n * 1e-3f;
      if (osl_multi) {
        // B2b11/B2b18: a thin-wall transmission shares the pick-one estimator
        // with the finite lobes. The combined thin+delta draw already chose
        // the thin branch; a thin-only packet draws here with probability
        // `1 - cont_scale`. Either way the straight-through weight is divided
        // by its selection probability, while the finite branch keeps the
        // conditional lobe weights and divides by `cont_scale * continuous_pdf`
        // (already folded into `osl_finite_pdf`).
        float thin_pick = 0.0f;
        bool take_thin = false;
        if (osl_thin_delta_mix) {
          take_thin = osl_take_thin;
          thin_pick = osl_thin_prob;
        } else if (!osl_delta_mix && multi_lobes.cont_scale < 1.0f) {
          take_thin = rng.unit() >= multi_lobes.cont_scale;
          thin_pick = 1.0f - multi_lobes.cont_scale;
        }
        if (take_thin) {
          through *= osl_thin_transmission / max(thin_pick, 1e-9f);
          if (!finite3(through)) break;
          prev_pos = hp;
          prev_pdf = 0.0f;
          prev_specular = true;
          prev_use_mis = false;
          delta_since_diffuse = true;
          next_aspect = 3;
          r.o = hp + r.d * 1e-3f;
          continue;
        }
        // B2b14: pick the rough transmission side of the finite branch. The
        // reflection-side density is scaled by `reflection_scale` and the
        // transmission side by `trans_scale`; `osl_finite_pdf` folds both in,
        // so the throughput is `f*cos / pdf` exactly like the reflection
        // lobes. A TIR on an exiting ray drops the transmission half.
        if (multi_lobes.trans_count > 0 && multi_lobes.trans_scale > 0.0f &&
            rng.unit() < multi_lobes.trans_scale) {
          const float pick_t = rng.unit();
          const float u1 = rng.unit();
          const float u2 = rng.unit();
          int pick_lobe = -1;
          float acc = 0.0f;
          for (int j = 0; j < multi_lobes.trans_count; ++j) {
            if (pick_t < acc + multi_lobes.trans_select[j]) {
              pick_lobe = j;
              break;
            }
            acc += multi_lobes.trans_select[j];
          }
          if (pick_lobe < 0) pick_lobe = multi_lobes.trans_count - 1;
          float pdf = 0.0f;
          float3 l = float3(0.0f);
          if (!osl_sample_trans(brdf_n, multi_lobes.trans_tangent[pick_lobe],
                                -r.d, multi_lobes.trans_ax[pick_lobe],
                                multi_lobes.trans_ay[pick_lobe],
                                multi_lobes.trans_eta[pick_lobe], u1, u2, l,
                                pdf))
            break;  // TIR on the exiting side
          const float p = osl_finite_pdf(multi_lobes, brdf_n, l, -r.d);
          if (!(p > 0.0f) || !(dot(l, brdf_n) < 0.0f)) break;
          through *= osl_finite_brdf_ndl(multi_lobes, brdf_n, l, -r.d) / p;
          if (!finite3(through)) break;
          prev_pdf = p;
          prev_specular = true;
          prev_use_mis = false;
          delta_since_diffuse = true;
          next_aspect = 3;
          if (same_boundary) {
            inside = -1;
            inside_band = -1;
          } else {
            inside = best.material;
            inside_band = -1;
          }
          cone = min(cone + roughness * roughness, 1.5f);
          rr.o = hp - best.n * 1e-3f;
          rr.d = l;
          r = rr;
          continue;
        }
        // B2b10: pick the diffuse base or one GGX lobe by the mixture weights,
        // sample it, then divide the summed BRDF by the mixture density. The
        // same density is `prev_pdf`, so emission gather and NEE share one MIS
        // pdf.
        const float pick = rng.unit();
        const float u1 = rng.unit();
        const float u2 = rng.unit();
        float pdf = 0.0f;
        const bool pick_diffuse = pick < multi_lobes.p_diffuse;
        if (pick_diffuse) {
          rr.d = sample_cosine_hemisphere(brdf_n, u1, u2, pdf);
        } else {
          int pick_lobe = -1;
          float acc = multi_lobes.p_diffuse;
          for (int i = 0; i < multi_lobes.count; ++i) {
            if (pick < acc + multi_lobes.select[i]) {
              pick_lobe = i;
              break;
            }
            acc += multi_lobes.select[i];
          }
          if (pick_lobe < 0) pick_lobe = multi_lobes.count - 1;
          if (multi_lobes.aniso[pick_lobe] > 0.5f) {
            rr.d = osl_sample_aniso(brdf_n, multi_lobes.tangent[pick_lobe],
                                    -r.d, multi_lobes.ax[pick_lobe],
                                    multi_lobes.ay[pick_lobe], u1, u2, pdf);
          } else {
            rr.d = osl_sample_ggx(brdf_n, -r.d,
                                  multi_lobes.roughness[pick_lobe], u1, u2,
                                  pdf);
          }
        }
        const float p = osl_finite_pdf(multi_lobes, brdf_n, rr.d, -r.d);
        if (!(p > 0.0f) || !(dot(rr.d, brdf_n) > 0.0f)) break;
        through *= osl_finite_brdf_ndl(multi_lobes, brdf_n, rr.d, -r.d) / p;
        if (!finite3(through)) break;
        prev_pdf = p;
        prev_specular = false;
        prev_use_mis = true;
        next_aspect = pick_diffuse ? 1 : 2;
      } else if (osl_mixture) {
        // B2b6: pick one lobe, sample it, evaluate the summed BRDF at that
        // direction and divide by the two-lobe mixture density. `prev_pdf` is
        // that density, so the emission gather and NEE share one MIS pdf.
        const bool pick_diffuse = rng.unit() < mix_p_diffuse;
        const float u1 = rng.unit();
        const float u2 = rng.unit();
        float pdf = 0.0f;
        if (pick_diffuse) {
          rr.d = sample_cosine_hemisphere(brdf_n, u1, u2, pdf);
        } else {
          rr.d = osl_sample_ggx(brdf_n, -r.d, mix_metal_roughness, u1, u2, pdf);
        }
        const float p = osl_mix_pdf(brdf_n, rr.d, -r.d, mix_p_diffuse,
                                    mix_metal_roughness);
        if (!(p > 0.0f) || !(dot(rr.d, brdf_n) > 0.0f)) break;
        through *= osl_mix_brdf_ndl(brdf_n, rr.d, -r.d, mix_diffuse,
                                    mix_metal_f0, mix_metal_roughness,
                                    sheen_color, sheen_roughness) /
                   p;
        if (!finite3(through)) break;
        prev_pdf = p;
        prev_specular = false;
        prev_use_mis = true;
        next_aspect = pick_diffuse ? 1 : 2;
      } else if (use_mis) {
        // OV3: cosine-sampled Lambert bounce. f * cos / pdf = albedo, so the
        // transport through is the albedo alone and `pdf` is exact for MIS.
        float pdf = 0.0f;
        const float u1 = rng.unit();
        const float u2 = rng.unit();
        rr.d = sample_cosine_hemisphere(brdf_n, u1, u2, pdf);
        through *= albedo * base_scale;
        if (!finite3(through)) break;
        prev_pdf = pdf;
        prev_specular = false;
        prev_use_mis = true;
        next_aspect = 1;
      } else {
        // Legacy gather for lobes without a validated sampling density
        // (metal/glass/coat/sheen). Its draws stay in the historical order so
        // the CPU and GPU sample streams agree.
        through *= (model == 1) ? (albedo * base_scale)
                                : (albedo * 0.3f * base_scale);
        if (!finite3(through)) break;
        float jx = rng.unit() * 2.0f - 1.0f;
        float jy = rng.unit() * 2.0f - 1.0f;
        float jz = rng.unit() * 2.0f - 1.0f;
        rr.d = normalize(brdf_n + float3(jx, jy, jz) * 0.8f);
        if (dot(rr.d, brdf_n) < 0.0f) rr.d = -rr.d;
        prev_pdf = 0.0f;
        prev_specular = false;
        prev_use_mis = false;
        // Metal and non-transmissive Specular are reflective lobes for
        // environment selection; rough diffuse/coat/sheen stay indirect
        // (design/62 §5.1).
        next_aspect = (model == 1 || (model == 2 && !trans)) ? 2 : 1;
      }
      // A BSDF sample widens the cone by the lobe's spread. GGX alpha is
      // roughness^2, so a smooth surface keeps the incident cone while a
      // rough one approaches a hemisphere. The cosine lobe's own spread is
      // deliberately not modeled: under-filtering is safe, over-blurring is
      // not, and distant hits already grow the footprint with distance.
      cone = min(cone + roughness * roughness, 1.5f);
      after_diffuse = true;
      delta_since_diffuse = false;
      r = rr;
    }

    // TV2 volume composite (docs/design/69 §7.5). The CPU oracle draws the
    // jitter here too, after the bounce loop, so a scene without a volume keeps
    // its historical RNG stream bit-for-bit.
    float volume_depth = 0.0f;
    float volume_optical = 0.0f;
    float volume_temperature = 0.0f;
    float volume_flame = 0.0f;
    if (f.env1.x >= 0.0f && !vignetted) {
      const float3 v_origin = float3(f.env3.x, f.env3.y, f.env3.z);
      const float3 v_voxel = float3(f.env3.w, f.env4.x, f.env4.y);
      const int3 v_dims =
          int3(int(f.env4.z + 0.5f), int(f.env4.w + 0.5f),
               int(f.env5.x + 0.5f));
      // `transport.y` is the host's "some light has power" gate; it keeps an
      // all-dark light table from paying for a shadow ray. `transport.z`
      // carries SunLight.shadows for the volume NEE path (the surface path
      // still uses its historical always-shadow behavior).
      const int volume_light_count =
          f.transport.y > 0.5f ? f.env0.x : 0;
      const VolumeMarchResult vm = march_volume_gpu(
          primary_ray, primary_hit_t, clip_near, rng, volume_values,
          v_origin, v_voxel, v_dims, f.env1.x, f.env1.y, f.env1.z, f.env1.w,
          f.env2.x, f.env2.y, int(f.env2.z + 0.5f), int(f.env2.w + 0.5f),
          f.env5.y, f.env5.z, f.env5.w, volume_light_count, f.sun_dir.xyz,
          f.sun_color.xyz, f.transport.z > 0.5f, env_records, images,
          image_textures, image_count, lights, tri_geom, f, spheres, planes,
          sdfs, nodes, tri_shade, meshes, materials, f.material_count, accel);
      path = vm.radiance + path * vm.transmittance;
      volume_depth = vm.depth;
      volume_optical = vm.optical_depth;
      volume_temperature = vm.temperature;
      volume_flame = vm.flame;
    }
    // The firefly clamp is the last transport operation: it bounds the sample
    // the film actually sees, after every surface, NEE, caustic and volume
    // contribution has been summed.
    path = clamp_firefly(path, f);
    if (f.env1.x >= 0.0f &&
        (f.aov_mask & ((1u << 5) | (1u << 6) | (1u << 7) | (1u << 8))) != 0u) {
      float4 v = volume_aov[pixel];
      if ((f.aov_mask & (1u << 5)) != 0u) v.x += volume_depth;
      if ((f.aov_mask & (1u << 6)) != 0u) v.y += volume_optical;
      if ((f.aov_mask & (1u << 7)) != 0u) v.z += volume_temperature;
      if ((f.aov_mask & (1u << 8)) != 0u) v.w += volume_flame;
      volume_aov[pixel] = v;
    }

    // Material ID is categorical: only the first global sample may write it.
    if ((aov_surface_mask & 4u) != 0u && si_global == 0ul)
      aov_surface[pixel].w = aov_material;

    // Normal/depth share a float4; accumulate sums and let the host resolve.
    if (aov_geometry_mask != 0u) {
      float4 g = aov_geometry[pixel];
      if ((aov_geometry_mask & 1u) != 0u) g.xyz += aov_normal;
      if ((aov_geometry_mask & 2u) != 0u) g.w += aov_depth;
      aov_geometry[pixel] = g;
    }
    if ((aov_surface_mask & 8u) != 0u)
      aov_surface[pixel].xyz += aov_albedo;

    // A non-finite sample is dropped rather than accumulated: one NaN in the
    // in-place film would survive every later pass.
    if (!finite3(path)) path = float3(0.0f);
    col += path;

    if (adaptive_on) {
      // Luminance variance gate, identical to the CPU reference.
      const float lum = dot(path, float3(0.2126f, 0.7152f, 0.0722f));
      sum_lum += lum;
      sumsq_lum += lum * lum;
      ++adaptive_count;
      if (adaptive_count >= int(f.adaptive.z)) {
        const float mean = sum_lum / float(adaptive_count);
        const float var =
            max(0.0f, sumsq_lum / float(adaptive_count) - mean * mean);
        const bool ok =
            mean > 0.0f
                ? sqrt(var / float(adaptive_count)) <= f.adaptive.y * mean
                : var == 0.0f;
        if (ok) converged = 1;
      }
    }
  }

  if (adaptive_on) {
    adaptive_state[pixel] =
        float4(sum_lum, sumsq_lum, float(adaptive_count), float(converged));
  }

  // One thread owns one pixel: plain accumulation, no atomics needed.
  ulong idx = pixel * 3ul;
  accum[idx + 0] += col.x;
  accum[idx + 1] += col.y;
  accum[idx + 2] += col.z;
}

// ── OV3.5 caustic photon transport (docs/design/36) ─────────────────────────
//
// Camera-independent light subpaths. At least one glass/Fresnel event must
// precede a Lambert deposit; direct light is still NEE's job. The state machine
// mirrors `render_sample` field for field so both transports agree on optics.
// Bindings: 0 CausticParams, 1 Frame, 2 Sphere, 3 Plane, 4 TriGeom, 5 Node,
// 6 TriShade, 7 MeshRef, 8 Material, 9 Texture, 10 ImageDesc, 11 ImageTextures,
// 12 Light, 13 Photon, 14 heads, 15 next, 16 deposited counter.

inline float photon_light_weight(device const Light &L) {
  const float3 le = L.color_intensity.xyz * L.color_intensity.w;
  const float lum = dot(le, float3(0.2126f, 0.7152f, 0.0722f));
  if (!(lum > 0.0f)) return 0.0f;
  const int kind = int(L.sample.w + 0.5f);
  const int ltype = int(L.direction_type.w + 0.5f);
  if (kind == 1 || ltype == 3) return lum * max(L.sample.y, 0.0f);
  return lum;
}

kernel void trace_caustic_photons(
    constant const CausticParams &cp [[buffer(0)]],
    constant const Frame &f [[buffer(1)]],
    device const Sphere *spheres [[buffer(2)]],
    device const Plane *planes [[buffer(3)]],
    device const TriGeom *tri_geom [[buffer(4)]],
    device const Node *nodes [[buffer(5)]],
    device const TriShade *tri_shade [[buffer(6)]],
    device const MeshRef *meshes [[buffer(7)]],
    device const Material *materials [[buffer(8)]],
    device const Texture *textures [[buffer(9)]],
    device const ImageDesc *images [[buffer(10)]],
    constant ImageTextures &image_textures [[buffer(11)]],
    device const Light *lights [[buffer(12)]],
    device Photon *photons [[buffer(13)]],
    device atomic_int *heads [[buffer(14)]],
    device int *next [[buffer(15)]],
    device atomic_int *deposited [[buffer(16)]],
    device const PhotonVote *photon_votes [[buffer(17)]],
    device atomic_uint *photon_vote_count [[buffer(18)]],
    device const EnvRecord *env_records [[buffer(19)]],
    device const LayerOp *layer_ops [[buffer(20)]],
    uint gid [[thread_position_in_grid]]) {
  const int photon_count = int(cp.v0.z + 0.5f);
  if (int(gid) >= photon_count) return;
  const float radius = cp.v0.x;
  const int bucket_count = int(cp.v0.y + 0.5f);
  const int max_bounces = int(cp.v0.w + 0.5f);
  if (radius <= 0.0f || bucket_count <= 0 || max_bounces <= 0) return;

  // OV4 gates shared with render_sample; the caustic key carries only the
  // images/mesh bits, so AOV and adaptive paths stay out of this binary.
  const int image_count = np_fc_images ? f.image_count : 0;
  const int mesh_count = np_fc_mesh_bvh ? f.mesh_count : 0;

  const float3 center = cp.v1.xyz;
  const float margin = cp.v1.w;
  const float sun_area = 4.0f * margin * margin;
  const float3 sun_le = f.sun_color.xyz * f.sun_color.w;
  const float sun_w = dot(sun_le, float3(0.2126f, 0.7152f, 0.0722f));

  // Same weighted CDF policy as the beauty table, with the legacy sun prepended
  // because the OV3 table excludes it.
  float table_total = 0.0f;
  for (int i = 0; i < f.env0.x; ++i)
    table_total += photon_light_weight(lights[i]);
  const float total_w = max(0.0f, sun_w) + table_total;
  const bool env_emits = f.env0.y != 0;
  if (!(total_w > 0.0f) && !env_emits) return;

  // Per-batch map lifetime (docs/design/36 §7.2): the batch's first global
  // sample index seeds the map. The CPU oracle's single batch is pass 0, so
  // its seed expression is unchanged and one-batch CPU/Metal parity holds.
  const ulong batch_start =
      f.sample_offset + ulong(f.pass_index) * ulong(max(f.spp_per_pass, 1));
  ulong seed = 0xC0A5A11CE5EEDul ^
               (batch_start * 0x9E3779B97F4A7C15ul) ^
               (ulong(gid) * 0xD1B54A32D192ED03ul);
  Rng rng(seed);
  // LT2: votes written by the previous transport pass name this map batch.
  const uint vote_seq = uint(f.pass_index);

  // OV3.5b: fixed share of the budget emitted from the environment, mirroring
  // the CPU split. N_env + N_table stays the requested count.
  const int env_count = env_emits
                            ? ((total_w > 0.0f)
                                   ? int(float(photon_count) * 0.25f)
                                   : photon_count)
                            : 0;
  const int table_count = photon_count - env_count;

  float3 flux = float3(0.0f);
  Ray r;
  r.o = center;
  r.d = float3(0.0f, -1.0f, 0.0f);

  if (int(gid) < env_count) {
    // Environment: sample a sky direction (luminance CDF when enabled) and
    // send a parallel beam through the scene from a square on the
    // scene-bounds plane. `environment_color` is the same function the camera
    // path gathers. The beam origin stays uniform, so only the directional
    // weight changes: `4*pi*L` becomes `L/pdfs`. Radial rays from the bounds
    // sphere would be a point source at the scene center (a 1/r^2 field), so
    // they cannot replace the environment the beauty pass suppresses.
    const float env_u1 = rng.unit();
    const float env_u2 = rng.unit();
    float p_env = 1.0f / (4.0f * TETOPATH_PI);
    const float3 toward =
        sample_environment_direction(env_records, env_u1, env_u2, p_env);
    const float3 right = fabs(toward.y) > 0.9f
                             ? float3(1.0f, 0.0f, 0.0f)
                             : normalize(cross(float3(0.0f, 1.0f, 0.0f), toward));
    const float3 up = normalize(cross(toward, right));
    const float u = rng.unit() * 2.0f - 1.0f;
    const float v = rng.unit() * 2.0f - 1.0f;
    r.o = center + toward * margin + right * (u * margin) + up * (v * margin);
    r.d = -toward;
    float3 aim_o;
    if (photon_vote_aim(photon_votes, photon_vote_count, cp, vote_seq, rng,
                        r.d, &aim_o))
      r.o = aim_o;
    // Scale the OV3 directional weight by the (2*margin)^2 start square and
    // divide by the sampling density. With the uniform fallback
    // `p_env = 1/(4*pi)` this is the historical `4*pi*L` term exactly.
    flux = environment_color(toward, 1, env_records, images, image_textures,
                             image_count) *
           ((4.0f * margin * margin) / (float(env_count) * p_env));
  } else {
    if ((table_count <= 0) || !(total_w > 0.0f)) return;
    const float pick = rng.unit() * total_w;
    int selected = -1;  // -1 = legacy sun, otherwise a light-table index
    float p_select = 0.0f;
    if (sun_w > 0.0f && pick < sun_w) {
      selected = -1;
      p_select = sun_w / total_w;
    } else {
      float target = pick - max(0.0f, sun_w);
      float acc = 0.0f;
      for (int i = 0; i < f.env0.x; ++i) {
        const float w = photon_light_weight(lights[i]);
        acc += w;
        if (target < acc) {
          selected = i;
          p_select = w / total_w;
          break;
        }
      }
    }
    if (p_select <= 0.0f) return;
    const float inv_count = 1.0f / (float(table_count) * p_select);

    if (selected < 0) {
    // `sun_dir` points toward the light; photons travel the other way and
    // start on the sun side of the scene.
    const float3 toward = normalize(f.sun_dir.xyz);
    const float3 dir = -toward;
    const float3 right = fabs(toward.y) > 0.9f
                             ? float3(1.0f, 0.0f, 0.0f)
                             : normalize(cross(float3(0.0f, 1.0f, 0.0f), toward));
    const float3 up = normalize(cross(toward, right));
    r.o = center + toward * margin +
          right * ((rng.unit() * 2.0f - 1.0f) * margin) +
          up * ((rng.unit() * 2.0f - 1.0f) * margin);
    r.d = dir;
    float3 aim_o;
    if (photon_vote_aim(photon_votes, photon_vote_count, cp, vote_seq, rng,
                        r.d, &aim_o))
      r.o = aim_o;
    flux = sun_le * (sun_area * inv_count);
  } else {
    device const Light &L = lights[selected];
    const int kind = int(L.sample.w + 0.5f);
    const int ltype = int(L.direction_type.w + 0.5f);
    const float3 le = L.color_intensity.xyz * L.color_intensity.w;
    if (kind == 0 && ltype == 0) {
      // Directional analytic light: same wide emission plane as the sun.
      const float3 dir = normalize(L.direction_type.xyz);
      const float3 toward = -dir;
      const float3 right = fabs(toward.y) > 0.9f
                               ? float3(1.0f, 0.0f, 0.0f)
                               : normalize(cross(float3(0.0f, 1.0f, 0.0f), toward));
      const float3 up = normalize(cross(toward, right));
      r.o = center + toward * margin +
            right * ((rng.unit() * 2.0f - 1.0f) * margin) +
            up * ((rng.unit() * 2.0f - 1.0f) * margin);
      r.d = dir;
      float3 aim_o;
      if (photon_vote_aim(photon_votes, photon_vote_count, cp, vote_seq, rng,
                          r.d, &aim_o))
        r.o = aim_o;
      flux = le * (sun_area * inv_count);
    } else if (kind == 0 && ltype == 3) {
      // Analytic area light: uniform area point, cosine-weighted normal.
      r.o = L.position_range.xyz +
            L.right_samples.xyz * ((rng.unit() * 2.0f - 1.0f) * L.size_cone.x) +
            L.up_softness.xyz * ((rng.unit() * 2.0f - 1.0f) * L.size_cone.y);
      float3 n = normalize(L.direction_type.xyz);
      if (L.two_sided.x > 0.5f && rng.unit() < 0.5f) n = -n;
      float pdf = 0.0f;
      r.d = sample_cosine_hemisphere(n, rng.unit(), rng.unit(), pdf);
      flux = le * (TETOPATH_PI * L.sample.y * inv_count);
    } else if (kind == 1) {
      // Emissive triangle: uniform area point, cosine-weighted normal.
      const int tri = int(L.sample.z + 0.5f);
      if (tri < 0 || tri >= f.tri_count) return;
      device const TriGeom &g = tri_geom[tri];
      float u1 = rng.unit();
      float u2 = rng.unit();
      if (u1 + u2 > 1.0f) {
        u1 = 1.0f - u1;
        u2 = 1.0f - u2;
      }
      r.o = g.v0.xyz + (g.v1.xyz - g.v0.xyz) * u1 +
            (g.v2.xyz - g.v0.xyz) * u2;
      float3 n = light_triangle_normal(tri_geom, tri);
      if (L.two_sided.x > 0.5f && rng.unit() < 0.5f) n = -n;
      float pdf = 0.0f;
      r.d = sample_cosine_hemisphere(n, rng.unit(), rng.unit(), pdf);
      flux = le * (TETOPATH_PI * L.sample.y * inv_count);
    } else if (kind == 0 && ltype == 2) {
      // Spot: cone-uniform direction; penumbra smoothstep matches NEE.
      const float3 axis = normalize(L.direction_type.xyz);
      const float3 right = fabs(axis.y) > 0.9f
                               ? float3(1.0f, 0.0f, 0.0f)
                               : normalize(cross(float3(0.0f, 1.0f, 0.0f), axis));
      const float3 up = normalize(cross(axis, right));
      const float outer = cos(max(0.0f, L.size_cone.z));
      const float cos_t = outer + (1.0f - outer) * rng.unit();
      const float sin_t = sqrt(max(0.0f, 1.0f - cos_t * cos_t));
      const float phi = 2.0f * TETOPATH_PI * rng.unit();
      r.o = L.position_range.xyz;
      r.d = normalize(axis * cos_t + right * (sin_t * cos(phi)) +
                      up * (sin_t * sin(phi)));
      const float omega = 2.0f * TETOPATH_PI * (1.0f - max(-1.0f, min(1.0f, outer)));
      flux = le * (omega * inv_count);
      const float inner = cos(max(0.0f, L.size_cone.z) *
                              (1.0f - L.size_cone.w));
      if (inner > outer) {
        float t = (dot(axis, r.d) - outer) / (inner - outer);
        t = max(0.0f, min(1.0f, t));
        flux *= t * t * (3.0f - 2.0f * t);
      }
    } else {
      // Point: isotropic emission.
      r.o = L.position_range.xyz;
      const float z = rng.unit() * 2.0f - 1.0f;
      const float rr = sqrt(max(0.0f, 1.0f - z * z));
      const float phi = 2.0f * TETOPATH_PI * rng.unit();
      r.d = float3(rr * cos(phi), z, rr * sin(phi));
      flux = le * (4.0f * TETOPATH_PI * inv_count);
    }
  }
}

  int inside = -1;
  int inside_band = -1;
  int specular_events = 0;
  r.o += r.d * 1e-4f;
  for (int b = 0; b < max_bounces; ++b) {
    Hit best = make_hit();
    if (f.has_sphere) ray_sphere(r, spheres[0], best);
    for (int i = 0; i < f.plane_count; ++i) ray_plane(r, planes[i], best);
    for (int i = 0; i < mesh_count; ++i)
      ray_mesh(r, tri_geom, tri_shade, nodes, meshes[i].root, i, best);
    if (!best.hit) break;
    if (best.material < 0 || best.material >= f.material_count) break;
    device const Material &mat = materials[best.material];
    const float3 hp = hit_point(r, best);

    if (inside >= 0 && inside < f.material_count) {
      device const Material &m = materials[inside];
      flux *= beer_tint(m.transmission.xyz, m.media.y, best.t);
    }
    const bool same_boundary = inside >= 0 && best.material == inside;
    if (inside >= 0 && !same_boundary) {
      inside = -1;
      inside_band = -1;
    }
    if (same_boundary) {
      float3 n_eff = best.n;
      if (dot(r.d, n_eff) > 0.0f) n_eff = -n_eff;
      const float n_use = (inside_band >= 0)
                              ? dispersion_ior(mat, inside_band)
                              : mat.media.x;
      const float f0 = schlick_f0(n_use);
      const float cos_i = max(0.0f, -dot(r.d, n_eff));
      const float k = 1.0f - n_use * n_use * (1.0f - cos_i * cos_i);
      const float f_exit = (k < 0.0f) ? 1.0f : schlick(f0, cos_i);
      if (rng.unit() < f_exit) {
        r.o = hp + n_eff * 1e-3f;
        r.d = reflect_dir(r.d, n_eff);
      } else {
        float3 rd;
        refract_dir(r.d, n_eff, n_use, &rd);
        r.o = hp - n_eff * 1e-3f;
        r.d = rd;
        inside = -1;
        inside_band = -1;
      }
      ++specular_events;
      continue;
    }
    if (is_transmissive(mat)) {
      const float w = rng.unit();
      if (w < mat.transmission.w) {
        float3 n_eff = best.n;
        if (dot(r.d, n_eff) > 0.0f) n_eff = -n_eff;
        int band = -1;
        float n_use = mat.media.x;
        if (is_dispersive(mat)) {
          band = int(rng.unit() * 8.0f);
          if (band >= 8) band = 7;
          n_use = dispersion_ior(mat, band);
        }
        const float f0 = schlick_f0(n_use);
        const float fres = schlick(f0, max(0.0f, -dot(r.d, n_eff)));
        if (rng.unit() < fres) {
          r.o = hp + n_eff * 1e-3f;
          r.d = reflect_dir(r.d, n_eff);
        } else {
          float3 rd;
          if (!refract_dir(r.d, n_eff, 1.0f / n_use, &rd)) {
            r.o = hp + n_eff * 1e-3f;
            r.d = reflect_dir(r.d, n_eff);
          } else {
            r.o = hp - n_eff * 1e-3f;
            r.d = rd;
            inside = best.material;
            inside_band = band;
            if (band >= 0) flux *= kBandGain[band];
          }
        }
        ++specular_events;
        continue;
      }
      break;
    }
    if (int(mat.specular.w + 0.5f) != 0) break;
    float3 object_p = hp;
    if (best.mesh >= 0 && best.mesh < mesh_count) {
      device const MeshRef &mr = meshes[best.mesh];
      object_p = float3(dot(mr.i0.xyz, hp) + mr.i0.w,
                        dot(mr.i1.xyz, hp) + mr.i1.w,
                        dot(mr.i2.xyz, hp) + mr.i2.w);
    }
    float roughness = eval_texture_scalar(
        textures, mat.roughness_tex, f.texture_count, object_p, best.uv,
        images, image_textures, image_count, mat.albedo.w);
    if (mat.layers.y > 0) {
      roughness = eval_layer_ops(layer_ops, mat.layers.x, mat.layers.y, 1,
                                 float3(roughness), textures, f.texture_count,
                                 object_p, best.uv, images, image_textures,
                                 image_count, 0.0f, 0.0f).x;
    }
    const bool emissive =
        dot(mat.emission.xyz * mat.emission.w,
            float3(0.2126f, 0.7152f, 0.0722f)) > 0.0f;
    // The receiver gate follows Oren-Nayar's own roughness, mirroring
    // effective_diffuse_roughness in render.cpp.
    const float diffuse_roughness =
        mat.surface.z >= 0.0f ? mat.surface.z : roughness;
    if (inside < 0 && specular_events > 0 &&
        caustic_receiver(mat, diffuse_roughness) && !emissive) {
      photons[gid] = Photon{float4(hp, float(inside_band)),
                            float4(flux, 0.0f)};
      const int key = int(caustic_hash(int(floor(hp.x / radius)),
                                       int(floor(hp.y / radius)),
                                       int(floor(hp.z / radius))) &
                          uint(bucket_count - 1));
      const int old = atomic_exchange_explicit(heads + key, int(gid),
                                               memory_order_relaxed);
      next[gid] = old;
      atomic_fetch_add_explicit(deposited, 1, memory_order_relaxed);
    }
    break;
  }
}

// ── film resolve (native MSL) ───────────────────────────────────────────────
//
// Mirrors tetopath::resolve_film: the accumulated RGB sample buffer and the
// per-pixel adaptive state are explicit inputs, and the resolved linear film
// is an explicit output. Nothing is normalized in place.
//
// Binding indices are the direct MSL indices in
// include/tetopath/shader_contract.h (FilmBinding): Frame 0, Counts 1,
// Film 2, Samples 3. `counts` is a float4 per pixel (x sum luminance, y sum
// squared, z sample count, w converged); the host binds a 16-byte dummy when
// adaptive sampling is off, and `frame.adaptive` is then 0.
//
// This is the archived SPIR-V kernel's contract, re-authored in MSL after the
// SPIR-V seam was retired (archive/spv/README.md).

struct FilmFrame {
  uint width;         // output/display extent
  uint height;        // output/display extent
  uint sample_count;  // uniform count when adaptive == 0
  uint adaptive;      // 0 = sample_count, otherwise counts[pixel].z
  uint film_stride;   // 3 (rgb)
  uint scale;         // F3 internal multiplier: 1, 2, or 4
  uint pad0, pad1;
};
static_assert(sizeof(FilmFrame) == 32, "FilmFrame layout");

// F3 internal film resolution (docs/design/34 §4.0i). The transport accumulates
// at `width*scale × height*scale`; this entry box-resolves each scale×scale
// block to one output pixel. Scale 1 is the historical one-to-one resolve and
// keeps the same float operations.
kernel void resolve_film(constant const FilmFrame &frame [[buffer(0)]],
                         device const float4 *counts [[buffer(1)]],
                         device float *film [[buffer(2)]],
                         device const float *samples [[buffer(3)]],
                         uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= frame.width || gid.y >= frame.height) return;

  const uint scale = max(frame.scale, 1u);
  const uint internal_width = frame.width * scale;
  const uint out_pixel = gid.y * frame.width + gid.x;
  float3 sum = float3(0.0f);
  for (uint sy = 0u; sy < scale; ++sy) {
    for (uint sx = 0u; sx < scale; ++sx) {
      const uint internal_pixel =
          (gid.y * scale + sy) * internal_width + (gid.x * scale + sx);
      uint n = frame.sample_count;
      if (np_fc_adaptive && frame.adaptive != 0u)
        n = uint(max(1.0f, counts[internal_pixel].z));
      n = max(n, 1u);
      const float inv = 1.0f / float(n);
      const uint base = internal_pixel * frame.film_stride;
      sum += float3(samples[base + 0u] * inv, samples[base + 1u] * inv,
                    samples[base + 2u] * inv);
    }
  }
  const float block_inv = 1.0f / float(scale * scale);
  const uint out_base = out_pixel * frame.film_stride;
  film[out_base + 0u] = sum.x * block_inv;
  film[out_base + 1u] = sum.y * block_inv;
  film[out_base + 2u] = sum.z * block_inv;
}

// ── OV6/R1 display tail (native MSL) ────────────────────────────────────────
//
// Mirrors the kernel-settings tail of tetopath::apply_post: exposure, the
// selected display transform (Linear / sRGB / ACES), optional Bayer8 dither,
// and the 8-bit quantization. Host-only post layers (denoise, hot pixels,
// clamp) and region blending never reach this entry; the supervisor keeps them
// on the host path. PF6/PF8 chain entries pass their result through this tail.
struct DisplayFrame {
  uint width;          // output extent (display texture)
  uint height;
  uint film_width;     // resolved source film extent
  uint film_height;
  float exposure;
  uint display;        // 0 = Linear, 1 = sRGB, 2 = ACES
  uint flags;          // bit 0 = dither
  float dither_strength;
  uint film_stride;    // 3 (linear RGB)
  uint out_stride;     // 4 (packed RGBA8)

  // PF6 post chain (docs/design/64 §4.PF6). The tail reads only the fields
  // above; the chain entries use the rest.
  uint bloom_levels;
  uint glare_levels;
  uint mip_count;
  uint stage_flags;
  float stage_gate;
  float bloom_power;
  float glare_power;
  float flare_strength;
  float flare_extent;
  float chroma_shift;
  float chroma_mask;
  float bloom_spectral_intensity;
  float bloom_spectral_shift;
  float glare_spectral_intensity;
  float glare_spectral_shift;
  uint bloom_blur_radius;
  uint glare_ray_amount;
  uint glare_fan;
  float glare_angle_deg;
  float glare_blur_deg;
  float flare_aspect;
  uint flare_blades;
  float flare_rotation;
  float flare_roundedness;
  uint current_level;
  uint current_ray;
  uint seed_offset;
  uint low_offset;
  uint scratch_offset;
  uint sources_offset;
  uint acc_offset;
  uint work_offset;
  uint ca_offset;
  float vignette_strength;  // PF8: 0 = identity, floored at the 1/255 gain
  uint mip_offset[12];
  uint mip_width[12];
  uint mip_height[12];
};
static_assert(sizeof(DisplayFrame) == 320, "DisplayFrame layout");

// Same 8x8 matrix as src/core/post.cpp `kBayer8`.
constant int kDisplayBayer8[64] = {
     0, 32,  8, 40,  2, 34, 10, 42,
    48, 16, 56, 24, 50, 18, 58, 26,
    12, 44,  4, 36, 14, 46,  6, 38,
    60, 28, 52, 20, 62, 30, 54, 22,
     3, 35, 11, 43,  1, 33,  9, 41,
    51, 19, 59, 27, 49, 17, 57, 25,
    15, 47,  7, 39, 13, 45,  5, 37,
    63, 31, 55, 23, 61, 29, 53, 21,
};

static inline float display_encode(float x, uint display) {
  x = max(x, 0.0f);
  if (display == 0u) return x;
  if (display == 2u) {
    // Narkowicz ACES fit, matching tetopath::aces_tonemap.
    const float num = x * (2.51f * x + 0.03f);
    const float den = x * (2.43f * x + 0.59f) + 0.14f;
    return clamp(num / den, 0.0f, 1.0f);
  }
  return pow(x, 1.0f / 2.2f);
}

// Bilinear film fetch for the output upsampler. The source extent is clamped
// to the edge. When source and output extents are equal the sample lands
// exactly on a texel (fx = fy = 0), so the historical scale-1 tail is
// bit-identical.
static inline float3 display_sample_film(device const float *film, uint fw,
                                         uint fh, uint stride, float sx,
                                         float sy) {
  sx = clamp(sx, 0.0f, float(fw - 1u));
  sy = clamp(sy, 0.0f, float(fh - 1u));
  const uint x0 = uint(sx);
  const uint y0 = uint(sy);
  const uint x1 = min(x0 + 1u, fw - 1u);
  const uint y1 = min(y0 + 1u, fh - 1u);
  const float fx = sx - float(x0);
  const float fy = sy - float(y0);
  const uint i00 = (y0 * fw + x0) * stride;
  const uint i10 = (y0 * fw + x1) * stride;
  const uint i01 = (y1 * fw + x0) * stride;
  const uint i11 = (y1 * fw + x1) * stride;
  const float3 c00 = float3(film[i00], film[i00 + 1u], film[i00 + 2u]);
  const float3 c10 = float3(film[i10], film[i10 + 1u], film[i10 + 2u]);
  const float3 c01 = float3(film[i01], film[i01 + 1u], film[i01 + 2u]);
  const float3 c11 = float3(film[i11], film[i11 + 1u], film[i11 + 2u]);
  return mix(mix(c00, c10, fx), mix(c01, c11, fx), fy);
}

kernel void display_film(constant const DisplayFrame &frame [[buffer(0)]],
                         device const float *film [[buffer(1)]],
                         device uchar *out [[buffer(2)]],
                         uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= frame.width || gid.y >= frame.height) return;

  // Map the output pixel centre into the source film (F4 upsampler). With
  // equal extents this is exactly `gid`.
  const float sx =
      (float(gid.x) + 0.5f) * (float(frame.film_width) / float(frame.width)) -
      0.5f;
  const float sy =
      (float(gid.y) + 0.5f) * (float(frame.film_height) / float(frame.height)) -
      0.5f;
  const float3 rgb = display_sample_film(film, frame.film_width,
                                         frame.film_height, frame.film_stride,
                                         sx, sy);
  const float channels[3] = {rgb.x, rgb.y, rgb.z};

  const uint pixel = gid.y * frame.width + gid.x;
  const uint dst = pixel * frame.out_stride;
  const float bayer =
      (float(kDisplayBayer8[(gid.y & 7u) * 8u + (gid.x & 7u)]) + 0.5f) / 64.0f;
  const float jitter =
      (frame.flags & 1u) != 0u
          ? (bayer - 0.5f) * (1.0f / 255.0f) * frame.dither_strength
          : 0.0f;
  for (uint c = 0; c < 3u; ++c) {
    const float v =
        clamp(display_encode(channels[c] * frame.exposure, frame.display) +
                  jitter,
              0.0f, 1.0f);
    out[dst + c] = uchar(v * 255.0f + 0.5f);
  }
  if (frame.out_stride >= 4u) out[dst + 3u] = 255u;
}

// ── P4 MetalFX temporal-denoise seam (docs/denoise-options.md Appendix A) ───
//
// The host hands the resolved linear film and optional guide planes to the
// prepare entry, which writes the texture formats MetalFX consumes. After the
// scaler encodes, the resolve entry packs the denoised RGBA16F result back into
// the same float3 layout the display tail and snapshots already use. Both
// entries are display-stage only; `method == 0` never dispatches them.
struct DenoiseFrame {
  uint width;
  uint height;
  uint flags;        // bit 0 albedo, 1 normal, 2 depth, 3 motion
  float pre_exposure;
};
static_assert(sizeof(DenoiseFrame) == 16, "DenoiseFrame layout");

kernel void denoise_prepare(constant const DenoiseFrame &frame [[buffer(0)]],
                            device const float *film [[buffer(1)]],
                            device const float *albedo [[buffer(2)]],
                            device const float *normal [[buffer(3)]],
                            device const float *depth [[buffer(4)]],
                            device const float *motion [[buffer(5)]],
                            texture2d<half, access::write> color_out
                                [[texture(0)]],
                            texture2d<half, access::write> albedo_out
                                [[texture(1)]],
                            texture2d<half, access::write> normal_out
                                [[texture(2)]],
                            texture2d<float, access::write> depth_out
                                [[texture(3)]],
                            texture2d<half, access::write> motion_out
                                [[texture(4)]],
                            uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= frame.width || gid.y >= frame.height) return;
  const uint pixel = gid.y * frame.width + gid.x;
  const uint base = pixel * 3u;

  const float scale = max(frame.pre_exposure, 0.0f);
  const half3 color =
      half3(film[base + 0u], film[base + 1u], film[base + 2u]) * half(scale);
  color_out.write(half4(color, half(1.0h)), gid);

  if ((frame.flags & 1u) != 0u) {
    albedo_out.write(
        half4(half3(albedo[base + 0u], albedo[base + 1u], albedo[base + 2u]),
              half(1.0h)),
        gid);
  } else {
    albedo_out.write(half4(0.0h, 0.0h, 0.0h, half(1.0h)), gid);
  }

  if ((frame.flags & 2u) != 0u) {
    normal_out.write(
        half4(half3(normal[base + 0u], normal[base + 1u], normal[base + 2u]),
              half(1.0h)),
        gid);
  } else {
    normal_out.write(half4(0.0h, 0.0h, 0.0h, half(1.0h)), gid);
  }

  // Reversed depth: 1 = near, 0 = background/far. The AOV depth is a primary
  // ray distance, so `1 / (1 + d)` is monotonic and keeps 0 at the background.
  // This is the documented provisional mapping; a camera near/far projection
  // replaces it when real depth is carried.
  float reversed = 0.0f;
  if ((frame.flags & 4u) != 0u && depth[pixel] > 0.0f)
    reversed = 1.0f / (1.0f + depth[pixel]);
  depth_out.write(float4(reversed, 0.0f, 0.0f, 1.0f), gid);

  if ((frame.flags & 8u) != 0u) {
    motion_out.write(
        half4(half(motion[pixel * 2u + 0u]),
              half(motion[pixel * 2u + 1u]), 0.0h, 1.0h),
        gid);
  } else {
    motion_out.write(half4(0.0h, 0.0h, 0.0h, 1.0h), gid);
  }
}

kernel void denoise_resolve(constant const DenoiseFrame &frame [[buffer(0)]],
                            device float *out [[buffer(1)]],
                            texture2d<half, access::read> denoised
                                [[texture(0)]],
                            uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= frame.width || gid.y >= frame.height) return;
  const half4 rgba = denoised.read(gid);
  const uint base = (gid.y * frame.width + gid.x) * 3u;
  out[base + 0u] = float(rgba.x);
  out[base + 1u] = float(rgba.y);
  out[base + 2u] = float(rgba.z);
}

// ── PF6/PF8 post-fx residency (docs/design/64 §4.PF6, §4.PF8) ──────────────
//
// The energy family, CA and Vignette run on the shared chain buffer before the
// tail above. This is a float mirror of the CPU layers in src/core/post.cpp;
// the CPU stays the parity oracle and the host-only layers (denoise/hot pixels/
// clamp) keep the host path. Math and pass shape are ours (the observed device
// chain fixes only the order; design/63 §7).
//
// PF8: the CA mask pin is a single procedural Texture record bound at
// PostBinding::Mask; image masks remain a loud host-side build error.
constant float kPfDisplayFloor = 1.0f / 255.0f;

static inline float pf_luminance(float3 c) {
  return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
}

// Mirrors tetopath::eval_texture_scalar for the procedural CA mask kinds the
// plan accepts (constant/checker/noise/scratches). Image masks never reach the
// device: build_post_settings rejects them (design/05 §3, PF5).
static inline float pf_mask_scalar(device const Texture &t, float2 uv) {
  const int kind = int(t.a.w);
  if (kind <= 0) return t.a.x;
  const float3 q = texture_space(t, float3(uv.x, uv.y, 0.0f));
  if (kind == 1) {
    const int parity = int(floor(q.x)) + int(floor(q.y)) + int(floor(q.z));
    return (parity & 1) ? t.b.x : t.a.x;
  }
  if (kind == 4) return eval_scratches(t, q.xy).x;
  if (kind == 3) return t.a.x;
  return mix(t.a.x, t.b.x, eval_noise_family(t, q));
}

static inline float3 pf_fetch3(device const float *p, uint i) {
  return float3(p[i], p[i + 1u], p[i + 2u]);
}

static inline void pf_store3(device float *p, uint i, float3 c) {
  p[i] = c.x;
  p[i + 1u] = c.y;
  p[i + 2u] = c.z;
}

static inline float3 pf_hue(float hue) {
  hue -= floor(hue);
  const float h = hue * 6.0f;
  const int sector = int(floor(h)) % 6;
  const float f = h - floor(h);
  const float q = 1.0f - f;
  const float t = f;
  switch (sector) {
    case 0: return float3(1.0f, t, 0.0f);
    case 1: return float3(q, 1.0f, 0.0f);
    case 2: return float3(0.0f, 1.0f, t);
    case 3: return float3(0.0f, q, 1.0f);
    case 4: return float3(t, 0.0f, 1.0f);
    default: return float3(1.0f, 0.0f, q);
  }
}

static inline float3 pf_tint(uint level, float intensity, float shift) {
  const float3 rainbow = pf_hue(shift + float(level) * (1.0f / 6.0f));
  return float3(1.0f) + (rainbow - float3(1.0f)) * intensity;
}

// Bilinear tap on a tightly packed RGB image. Clamps exactly like the CPU
// `sample_level`/`sample_rgb` helpers.
static inline float3 pf_sample3(device const float *buf, uint bw, uint bh,
                                float u, float v) {
  u = clamp(u, 0.0f, float(bw - 1u));
  v = clamp(v, 0.0f, float(bh - 1u));
  const uint x0 = uint(floor(u));
  const uint y0 = uint(floor(v));
  const uint x1 = min(x0 + 1u, bw - 1u);
  const uint y1 = min(y0 + 1u, bh - 1u);
  const float fx = u - float(x0);
  const float fy = v - float(y0);
  const float3 a = pf_fetch3(buf, (y0 * bw + x0) * 3u);
  const float3 b = pf_fetch3(buf, (y0 * bw + x1) * 3u);
  const float3 d = pf_fetch3(buf, (y1 * bw + x0) * 3u);
  const float3 e = pf_fetch3(buf, (y1 * bw + x1) * 3u);
  const float3 ab = a + (b - a) * fx;
  const float3 de = d + (e - d) * fx;
  return ab + (de - ab) * fy;
}

// One source texel for the glare ladder: the bright seed at level 0, or the
// 2x2 average of the previous level otherwise.
static inline float3 pf_level_source(constant const DisplayFrame &f,
                                     device const float *chain, uint level,
                                     uint x, uint y) {
  if (level == 0u) {
    const uint bw = f.mip_width[0];
    return pf_fetch3(chain, f.seed_offset + (y * bw + x) * 3u);
  }
  const uint prev = level - 1u;
  const uint pw = f.mip_width[prev];
  const uint ph = f.mip_height[prev];
  const int x0 = min(int(pw) - 1, int(x) * 2);
  const int x1 = min(int(pw) - 1, int(x) * 2 + 1);
  const int y0 = min(int(ph) - 1, int(y) * 2);
  const int y1 = min(int(ph) - 1, int(y) * 2 + 1);
  float3 sum = pf_fetch3(chain, f.mip_offset[prev] + (uint(y0) * pw + uint(x0)) * 3u);
  sum += pf_fetch3(chain, f.mip_offset[prev] + (uint(y0) * pw + uint(x1)) * 3u);
  sum += pf_fetch3(chain, f.mip_offset[prev] + (uint(y1) * pw + uint(x0)) * 3u);
  sum += pf_fetch3(chain, f.mip_offset[prev] + (uint(y1) * pw + uint(x1)) * 3u);
  return sum * 0.25f;
}

static inline float3 pf_cur_sample(constant const DisplayFrame &f,
                                   device const float *chain, uint level,
                                   float u, float v) {
  const uint lw = f.mip_width[level];
  const uint lh = f.mip_height[level];
  u = clamp(u, 0.0f, float(lw - 1u));
  v = clamp(v, 0.0f, float(lh - 1u));
  const uint x0 = uint(floor(u));
  const uint y0 = uint(floor(v));
  const uint x1 = min(x0 + 1u, lw - 1u);
  const uint y1 = min(y0 + 1u, lh - 1u);
  const float fx = u - float(x0);
  const float fy = v - float(y0);
  const float3 a = pf_level_source(f, chain, level, x0, y0);
  const float3 b = pf_level_source(f, chain, level, x1, y0);
  const float3 d = pf_level_source(f, chain, level, x0, y1);
  const float3 e = pf_level_source(f, chain, level, x1, y1);
  const float3 ab = a + (b - a) * fx;
  const float3 de = d + (e - d) * fx;
  return ab + (de - ab) * fy;
}

static inline float pf_aperture_weight(float nx, float ny, float aspect,
                                       uint blades, float rotation_deg,
                                       float roundedness) {
  if (!(aspect > 0.0f)) aspect = 1.0f;
  roundedness = clamp(roundedness, 0.0f, 1.0f);
  const float x = nx / aspect;
  const float y = ny;
  const float r = sqrt(x * x + y * y);
  if (!(r > 0.0f)) return 1.0f;
  float boundary = 1.0f;
  if (blades >= 3u) {
    const float pi = 3.14159265358979323846f;
    const float sector = 2.0f * pi / float(blades);
    const float rotation = rotation_deg * pi / 180.0f;
    float local = fmod(atan2(y, x) - rotation, sector);
    if (local < 0.0f) local += sector;
    const float polygon =
        cos(pi / float(blades)) / cos(local - pi / float(blades));
    boundary = polygon * (1.0f - roundedness) + roundedness;
  }
  const float t = r / max(boundary, 1e-6f);
  constexpr float kRim = 0.9f;
  if (t <= kRim) return 1.0f;
  if (t >= 1.0f) return 0.0f;
  const float s = (t - kRim) / (1.0f - kRim);
  return 1.0f - s * s * (3.0f - 2.0f * s);
}

static inline float pf_glare_angle(float angle_deg, uint ray,
                                   uint ray_amount) {
  if (ray_amount == 0u) return angle_deg;
  float angle = angle_deg + 180.0f * float(ray) / float(ray_amount);
  angle = fmod(angle, 360.0f);
  if (angle < 0.0f) angle += 360.0f;
  return angle;
}

// Bright pass for bloom/flare/glare. `stage_gate` is the layer's
// post-exposure luminance floor; the 4x4 average is the quarter-res seed.
kernel void post_seed(constant const DisplayFrame &f [[buffer(0)]],
                      device float *chain [[buffer(1)]],
                      uint2 gid [[thread_position_in_grid]]) {
  const uint bw = max(1u, f.film_width / 4u);
  const uint bh = max(1u, f.film_height / 4u);
  if (gid.x >= bw || gid.y >= bh) return;
  float3 sum = float3(0.0f);
  uint n = 0u;
  for (uint yy = gid.y * 4u; yy < min(f.film_height, gid.y * 4u + 4u); ++yy) {
    for (uint xx = gid.x * 4u; xx < min(f.film_width, gid.x * 4u + 4u); ++xx) {
      sum += pf_fetch3(chain, f.work_offset + (yy * f.film_width + xx) * 3u);
      ++n;
    }
  }
  if (n == 0u) return;
  sum /= float(n);
  const float lit = pf_luminance(sum) * f.exposure;
  if (!(lit > f.stage_gate)) return;
  const float scale = (lit - f.stage_gate) / max(lit, 1e-6f);
  pf_store3(chain, f.seed_offset + (gid.y * bw + gid.x) * 3u, sum * scale);
}

kernel void post_bloom_level(constant const DisplayFrame &f [[buffer(0)]],
                             device float *chain [[buffer(1)]],
                             uint2 gid [[thread_position_in_grid]]) {
  const uint level = f.current_level;
  const uint lw = f.mip_width[level];
  const uint lh = f.mip_height[level];
  if (gid.x >= lw || gid.y >= lh) return;
  const int r = int(f.bloom_blur_radius);
  const int taps = r * 2 + 1;
  const float inv = 1.0f / float(taps);
  float3 vsum = float3(0.0f);
  for (int dy = -r; dy <= r; ++dy) {
    const int yy = min(max(int(gid.y) + dy, 0), int(lh) - 1);
    float3 hsum = float3(0.0f);
    for (int dx = -r; dx <= r; ++dx) {
      const int xx = min(max(int(gid.x) + dx, 0), int(lw) - 1);
      hsum += pf_level_source(f, chain, level, uint(xx), uint(yy));
    }
    vsum += hsum * inv;
  }
  pf_store3(chain, f.mip_offset[level] + (gid.y * lw + gid.x) * 3u,
            vsum * inv);
}

kernel void post_bloom_add(constant const DisplayFrame &f [[buffer(0)]],
                           device float *chain [[buffer(1)]],
                           uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= f.film_width || gid.y >= f.film_height) return;
  const float weight = f.bloom_power / float(f.bloom_levels);
  float3 acc = float3(0.0f);
  for (uint level = 0u; level < f.bloom_levels; ++level) {
    const uint lw = f.mip_width[level];
    const uint lh = f.mip_height[level];
    const float u =
        ((float(gid.x) + 0.5f) * float(lw) / float(f.film_width)) - 0.5f;
    const float v =
        ((float(gid.y) + 0.5f) * float(lh) / float(f.film_height)) - 0.5f;
    const float3 c = pf_sample3(chain + f.mip_offset[level], lw, lh, u, v);
    acc += weight *
           pf_tint(level, f.bloom_spectral_intensity, f.bloom_spectral_shift) *
           c;
  }
  const uint i = f.work_offset + (gid.y * f.film_width + gid.x) * 3u;
  chain[i] += acc.x;
  chain[i + 1u] += acc.y;
  chain[i + 2u] += acc.z;
}

kernel void post_box3(constant const DisplayFrame &f [[buffer(0)]],
                      device float *chain [[buffer(1)]],
                      uint2 gid [[thread_position_in_grid]]) {
  const uint bw = max(1u, f.film_width / 4u);
  const uint bh = max(1u, f.film_height / 4u);
  if (gid.x >= bw || gid.y >= bh) return;
  const bool low_to_scratch = (f.stage_flags & 1u) != 0u;
  const uint src = low_to_scratch ? f.low_offset : f.scratch_offset;
  const uint dst = low_to_scratch ? f.scratch_offset : f.low_offset;
  float3 sum = float3(0.0f);
  for (int dy = -1; dy <= 1; ++dy) {
    const int yy = min(max(int(gid.y) + dy, 0), int(bh) - 1);
    for (int dx = -1; dx <= 1; ++dx) {
      const int xx = min(max(int(gid.x) + dx, 0), int(bw) - 1);
      sum += pf_fetch3(chain, src + (uint(yy) * bw + uint(xx)) * 3u);
    }
  }
  pf_store3(chain, dst + (gid.y * bw + gid.x) * 3u, sum * (1.0f / 9.0f));
}

// One thread builds the capped bright-source list, exactly in block order.
// The primary footprint weight sums are precomputed here so the full-res add
// is a pure per-pixel loop.
kernel void post_flare_sources(constant const DisplayFrame &f [[buffer(0)]],
                               device float *chain [[buffer(1)]],
                               uint2 gid [[thread_position_in_grid]]) {
  if (gid.x != 0u || gid.y != 0u) return;
  const uint fw = max(1u, f.film_width / 4u);
  const uint fh = max(1u, f.film_height / 4u);
  const uint sw = max(1u, (fw + 3u) / 4u);
  const uint sh = max(1u, (fh + 3u) / 4u);
  device float *sources = chain + f.sources_offset;
  for (uint i = 0u; i < 8u * 6u + 1u; ++i) sources[i] = 0.0f;
  int source_count = 0;
  for (uint by = 0u; by < sh; ++by) {
    for (uint bx = 0u; bx < sw; ++bx) {
      float sr = 0.0f, sg = 0.0f, sb = 0.0f, swt = 0.0f;
      float sx = 0.0f, sy = 0.0f;
      for (uint y = by * 4u; y < min(fh, by * 4u + 4u); ++y) {
        for (uint x = bx * 4u; x < min(fw, bx * 4u + 4u); ++x) {
          const uint i = f.low_offset + (y * fw + x) * 3u;
          const float r = chain[i], g = chain[i + 1u], b = chain[i + 2u];
          const float weight = r + g + b;
          if (!(weight > 0.0f)) continue;
          sr += r;
          sg += g;
          sb += b;
          swt += weight;
          sx += weight * (float(x) + 0.5f);
          sy += weight * (float(y) + 0.5f);
        }
      }
      if (!(swt > 0.0f)) continue;
      const float energy = sr + sg + sb;
      int slot = -1;
      if (source_count < 8) {
        slot = source_count++;
      } else {
        int weakest = 0;
        float weakest_energy = sources[0 * 6 + 2] + sources[0 * 6 + 3] +
                               sources[0 * 6 + 4];
        for (int i = 1; i < 8; ++i) {
          const float e = sources[uint(i) * 6u + 2u] +
                          sources[uint(i) * 6u + 3u] +
                          sources[uint(i) * 6u + 4u];
          if (e < weakest_energy) {
            weakest_energy = e;
            weakest = i;
          }
        }
        if (energy <= weakest_energy) continue;
        slot = weakest;
      }
      const uint base = uint(slot) * 6u;
      sources[base + 0u] = sx / swt;
      sources[base + 1u] = sy / swt;
      sources[base + 2u] = sr;
      sources[base + 3u] = sg;
      sources[base + 4u] = sb;
      sources[base + 5u] = 0.0f;
    }
  }
  const float radius_px = (1.5f + 1.5f * f.flare_extent) * 4.0f;
  const float aspect = max(1.0f, f.flare_aspect);
  const float half_x = radius_px * aspect;
  const float half_y = radius_px;
  for (int s = 0; s < source_count; ++s) {
    const uint base = uint(s) * 6u;
    const float cx = (sources[base + 0u] + 0.5f) * 4.0f;
    const float cy = (sources[base + 1u] + 0.5f) * 4.0f;
    const int x0 = max(0, int(floor(cx - half_x)));
    const int x1 = min(int(f.film_width) - 1, int(ceil(cx + half_x)));
    const int y0 = max(0, int(floor(cy - half_y)));
    const int y1 = min(int(f.film_height) - 1, int(ceil(cy + half_y)));
    float weight_sum = 0.0f;
    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        weight_sum += pf_aperture_weight(
            (float(x) + 0.5f - cx) / radius_px,
            (float(y) + 0.5f - cy) / radius_px, aspect, f.flare_blades,
            f.flare_rotation, f.flare_roundedness);
      }
    }
    sources[base + 5u] = weight_sum;
  }
  sources[8u * 6u] = float(source_count);
}

kernel void post_flare_add(constant const DisplayFrame &f [[buffer(0)]],
                           device float *chain [[buffer(1)]],
                           uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= f.film_width || gid.y >= f.film_height) return;
  const uint fw = max(1u, f.film_width / 4u);
  const uint fh = max(1u, f.film_height / 4u);
  const float cxq = (float(fw) - 1.0f) * 0.5f;
  const float cyq = (float(fh) - 1.0f) * 0.5f;
  const float px = (float(gid.x) + 0.5f) / 4.0f - 0.5f;
  const float py = (float(gid.y) + 0.5f) / 4.0f - 0.5f;
  float3 add = float3(0.0f);
  for (uint k = 1u; k <= 4u; ++k) {
    const float step = float(k) / 5.0f;
    const float m = ((k & 1u) != 0u ? -1.0f : 1.0f) * f.flare_extent * step;
    if (fabs(m) < 0.05f) continue;
    const float3 tint = pf_hue(0.08f + 0.21f * float(k));
    const float weight = f.flare_strength * 0.4f / 4.0f / (m * m);
    const float u = cxq + (px - cxq) / m;
    const float v = cyq + (py - cyq) / m;
    float3 c = float3(0.0f);
    if (u >= 0.0f && v >= 0.0f && u <= float(fw) - 1.0f &&
        v <= float(fh) - 1.0f) {
      c = pf_sample3(chain + f.low_offset, fw, fh, u, v);
    }
    add += weight * tint * c;
  }
  device const float *sources = chain + f.sources_offset;
  const uint count = uint(sources[8u * 6u]);
  const float radius_px = (1.5f + 1.5f * f.flare_extent) * 4.0f;
  const float aspect = max(1.0f, f.flare_aspect);
  const float half_x = radius_px * aspect;
  const float half_y = radius_px;
  const float scale_energy = f.flare_strength * 0.6f * 16.0f;
  for (uint s = 0u; s < count; ++s) {
    const uint base = s * 6u;
    const float sxq = sources[base + 0u];
    const float syq = sources[base + 1u];
    const float sr = sources[base + 2u];
    const float sg = sources[base + 3u];
    const float sb = sources[base + 4u];
    const float weight_sum = sources[base + 5u];
    if (!(weight_sum > 0.0f)) continue;
    const float cx = (sxq + 0.5f) * 4.0f;
    const float cy = (syq + 0.5f) * 4.0f;
    const int x0 = max(0, int(floor(cx - half_x)));
    const int x1 = min(int(f.film_width) - 1, int(ceil(cx + half_x)));
    const int y0 = max(0, int(floor(cy - half_y)));
    const int y1 = min(int(f.film_height) - 1, int(ceil(cy + half_y)));
    if (int(gid.x) < x0 || int(gid.x) > x1 || int(gid.y) < y0 ||
        int(gid.y) > y1)
      continue;
    const float shape = pf_aperture_weight(
        (float(gid.x) + 0.5f - cx) / radius_px,
        (float(gid.y) + 0.5f - cy) / radius_px, aspect, f.flare_blades,
        f.flare_rotation, f.flare_roundedness);
    if (!(shape > 0.0f)) continue;
    const float scale = scale_energy / weight_sum;
    add += scale * shape * float3(sr, sg, sb);
  }
  const uint i = f.work_offset + (gid.y * f.film_width + gid.x) * 3u;
  chain[i] += add.x;
  chain[i + 1u] += add.y;
  chain[i + 2u] += add.z;
}

kernel void post_glare_level(constant const DisplayFrame &f [[buffer(0)]],
                             device float *chain [[buffer(1)]],
                             uint2 gid [[thread_position_in_grid]]) {
  const uint level = f.current_level;
  const uint lw = f.mip_width[level];
  const uint lh = f.mip_height[level];
  if (gid.x >= lw || gid.y >= lh) return;
  const uint fan = max(1u, f.glare_fan);
  const float blur = f.glare_blur_deg;
  const float ray_deg =
      pf_glare_angle(f.glare_angle_deg, f.current_ray, f.glare_ray_amount);
  float3 accum = float3(0.0f);
  for (uint sample = 0u; sample < fan; ++sample) {
    const float fan_offset =
        fan == 1u
            ? 0.0f
            : -blur * 0.5f + blur * float(sample) / float(fan - 1u);
    const float angle_rad = (ray_deg + fan_offset) * 3.14159265358979323846f /
                            180.0f;
    const float dx = cos(angle_rad);
    const float dy = sin(angle_rad);
    float3 sum = float3(0.0f);
    for (int t = -8; t <= 8; ++t) {
      sum += pf_cur_sample(f, chain, level, float(gid.x) + float(t) * dx,
                           float(gid.y) + float(t) * dy);
    }
    accum += sum / 17.0f;
  }
  accum /= float(fan);
  pf_store3(chain, f.mip_offset[level] + (gid.y * lw + gid.x) * 3u, accum);
}

kernel void post_glare_accumulate(
    constant const DisplayFrame &f [[buffer(0)]],
    device float *chain [[buffer(1)]],
    uint2 gid [[thread_position_in_grid]]) {
  const uint bw = max(1u, f.film_width / 4u);
  const uint bh = max(1u, f.film_height / 4u);
  if (gid.x >= bw || gid.y >= bh) return;
  const uint level = f.current_level;
  const uint lw = f.mip_width[level];
  const uint lh = f.mip_height[level];
  const float u = ((float(gid.x) + 0.5f) * float(lw) / float(bw)) - 0.5f;
  const float v = ((float(gid.y) + 0.5f) * float(lh) / float(bh)) - 0.5f;
  const float3 c = pf_sample3(chain + f.mip_offset[level], lw, lh, u, v);
  const float weight =
      f.glare_power / float(f.glare_levels * f.glare_ray_amount);
  const float3 add =
      weight *
      pf_tint(level, f.glare_spectral_intensity, f.glare_spectral_shift) * c;
  const uint i = f.acc_offset + (gid.y * bw + gid.x) * 3u;
  chain[i] += add.x;
  chain[i + 1u] += add.y;
  chain[i + 2u] += add.z;
}

kernel void post_glare_add(constant const DisplayFrame &f [[buffer(0)]],
                           device float *chain [[buffer(1)]],
                           uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= f.film_width || gid.y >= f.film_height) return;
  const uint bw = max(1u, f.film_width / 4u);
  const uint bh = max(1u, f.film_height / 4u);
  const float u =
      ((float(gid.x) + 0.5f) * float(bw) / float(f.film_width)) - 0.5f;
  const float v =
      ((float(gid.y) + 0.5f) * float(bh) / float(f.film_height)) - 0.5f;
  const float3 c = pf_sample3(chain + f.acc_offset, bw, bh, u, v);
  const uint i = f.work_offset + (gid.y * f.film_width + gid.x) * 3u;
  chain[i] += c.x;
  chain[i + 1u] += c.y;
  chain[i + 2u] += c.z;
}

kernel void post_chroma(constant const DisplayFrame &f [[buffer(0)]],
                        device float *chain [[buffer(1)]],
                        device const Texture *masks [[buffer(2)]],
                        uint2 gid [[thread_position_in_grid]]) {
  const uint w = f.film_width;
  const uint h = f.film_height;
  if (gid.x >= w || gid.y >= h) return;
  const uint i = f.work_offset + (gid.y * w + gid.x) * 3u;
  const float cx = (float(w) - 1.0f) * 0.5f;
  const float cy = (float(h) - 1.0f) * 0.5f;
  const float max_r = sqrt(cx * cx + cy * cy);
  if (!(max_r > 0.0f)) return;
  float mask = f.chroma_mask;
  if ((f.stage_flags & 2u) != 0u) {
    // PF8: per-pixel procedural mask, screen UV (0..1 across the frame), the
    // same coordinate the CPU oracle samples.
    const float inv_w = w > 1u ? 1.0f / float(w - 1u) : 0.0f;
    const float inv_h = h > 1u ? 1.0f / float(h - 1u) : 0.0f;
    mask = pf_mask_scalar(masks[0], float2(float(gid.x) * inv_w,
                                           float(gid.y) * inv_h));
  }
  mask = clamp(mask, 0.0f, 1.0f);
  const float shift = f.chroma_shift * mask;
  const float nx = (float(gid.x) - cx) / max_r;
  const float ny = (float(gid.y) - cy) / max_r;
  const device float *src = chain + f.ca_offset;
  const float3 r = pf_sample3(src, w, h, float(gid.x) + nx * shift,
                              float(gid.y) + ny * shift);
  const float3 b = pf_sample3(src, w, h, float(gid.x) - nx * shift,
                              float(gid.y) - ny * shift);
  const float3 src_rgb = pf_fetch3(src, (gid.y * w + gid.x) * 3u);
  chain[i] = r.x;
  chain[i + 1u] = src_rgb.y;
  chain[i + 2u] = b.z;
}

// PF8: the CA-adjacent Vignette gain, applied in place after CA and before the
// exposure/display tail. Mirrors `vignette_gain` in src/core/post.cpp: the
// falloff shape and the 1/255 display floor are ours (design/05 §3, PF7).
kernel void post_vignette(constant const DisplayFrame &f [[buffer(0)]],
                          device float *chain [[buffer(1)]],
                          uint2 gid [[thread_position_in_grid]]) {
  const uint w = f.film_width;
  const uint h = f.film_height;
  if (gid.x >= w || gid.y >= h) return;
  const float cx = (float(w) - 1.0f) * 0.5f;
  const float cy = (float(h) - 1.0f) * 0.5f;
  const float nx = cx > 0.0f ? (float(gid.x) - cx) / cx : 0.0f;
  const float ny = cy > 0.0f ? (float(gid.y) - cy) / cy : 0.0f;
  const float r = clamp(sqrt((nx * nx + ny * ny) * 0.5f), 0.0f, 1.0f);
  const float falloff = r * r * (3.0f - 2.0f * r);
  const float gain =
      clamp(1.0f - f.vignette_strength * falloff, kPfDisplayFloor, 1.0f);
  const uint i = f.work_offset + (gid.y * w + gid.x) * 3u;
  pf_store3(chain, i, pf_fetch3(chain, i) * gain);
}
