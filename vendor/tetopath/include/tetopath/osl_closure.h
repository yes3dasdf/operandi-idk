// tetopath — OSL closure role, Stage B packet contract (docs/design/29 §5.2,
// docs/design/29-osl-gpu-compiler.md O5).
//
// A Stage B program writes a fixed 400-byte `OslClosurePacket` to a `device`
// buffer; the transport reads it after the shade call. The packet holds up to
// eight 48-byte slots plus a 16-byte header. This header is the single source
// of truth for the slot type ids, flags and sizes shared by the emitter, the
// plan record and the GPU host mirrors. The MSL structs are emitted with the
// same numbering and `shader_contract_smoke`/`osl_closure_smoke` pin the ABI.
//
// `closure_types` is the compile-time set of slot types a program can emit.
// It is reflected in the manifest and the plan record (`closure_type_mask`)
// so the runtime can reject a program whose lobes it cannot integrate before
// a render starts, rather than discovering an unknown type per hit.
#pragma once

#include <cstdint>

namespace tetopath {

// `OslClosureSlot::type` values (docs/design/29 §5.2 field packing table).
enum OslClosureType : uint32_t {
  kOslClosureDiffuse = 0,
  kOslClosureMicrofacet = 1,
  kOslClosureTransmission = 2,
  kOslClosureEmission = 3,
  kOslClosureSheen = 4,
  kOslClosureCoat = 5,
  kOslClosureHoldout = 6,
};

inline constexpr uint32_t kOslClosureTypeCount = 7;
inline constexpr uint32_t kOslClosureAllTypes =
    (1u << kOslClosureTypeCount) - 1u;

inline constexpr uint32_t osl_closure_type_bit(uint32_t type) {
  return 1u << type;
}

// Type names in id order; the manifest `closure_types` array uses these.
inline constexpr const char* kOslClosureTypeNames[kOslClosureTypeCount] = {
    "diffuse", "microfacet", "transmission", "emission",
    "sheen",   "coat",      "holdout",
};

// `OslClosureSlot::flags` bits.
enum OslClosureFlag : uint32_t {
  kOslClosureThinWall = 1u << 0,
  kOslClosureDelta = 1u << 1,
  kOslClosureOrenNayar = 1u << 2,
};

inline constexpr uint32_t kOslClosureFlagCount = 3;
inline constexpr uint32_t kOslClosureAllFlags =
    (1u << kOslClosureFlagCount) - 1u;
inline constexpr const char* kOslClosureFlagNames[kOslClosureFlagCount] = {
    "thin-wall", "delta", "oren-nayar"};

// Stage B transport capability (docs/design/29-osl-gpu-compiler.md O5). A plan refuses a
// closure program whose reflected type/flag set is outside this contract,
// naming the lobe/flag, instead of discovering an unintegrable slot per hit.
// B2b2a supports the lobes that need no BSDF sampling parity: emission,
// holdout and thin-wall transmission. B2b2b adds diffuse: the summed diffuse
// slots are exactly a Lambert albedo, so the transport reuses the fixed
// cosine-sampled path (and its NEE/MIS weights) instead of a second sampler.
// B2b2c adds a single isotropic ggx microfacet reflection: with no
// transmission and a dielectric Fresnel F0 it is exactly a fixed metal
// material whose albedo is that F0, so the same sampling/NEE path applies.
// B2b3 adds the delta mirror: a microfacet slot carrying the delta flag (what
// `reflection()` emits) is a perfect mirror with a Schlick Fresnel weight, so
// it is sampled as a delta event rather than as a finite-alpha lobe. B2b4 adds
// the delta transmission (`refraction()`), the Fresnel transmission half of
// the same interface: alone it weights by 1 - F, and with a matching delta
// mirror it is sampled as a Fresnel reflect/refract branch. Delta lobes with
// inconsistent iors are a named refusal (reason 9). B2b5 adds the sheen layer:
// `sheen_bsdf` maps onto the fixed additive sheen lobe, so a sheen-only,
// diffuse+sheen or metal+sheen packet reuses the fixed path and its sampling.
// Sheen with a delta lobe or thin-wall transmission has no sampling density
// of its own and is a named refusal. B2b6
// adds the one diffuse + one finite
// microfacet mixture: it is sampled per lane (pick diffuse by luminance, else
// GGX) with the summed BRDF divided by the two-lobe mixture density, and the
// same density is the NEE/emission MIS pdf. A zero-weight half falls back to
// the fixed single-lobe path. B2b7 routes a diffuse + scalar-F0 microfacet +
// sheen packet to the fixed `Specular` model for bit-identical parity. B2b8
// folds the additive sheen term into the B2b6 mixture when F0 is coloured;
// the sheen lobe needs no third strategy because the diffuse+GGX density
// covers the hemisphere. B2b9 lets a closure program sample images through the
// same Stage A texture runtime and nested `OslTextureTable` argument buffer.
// B2b10 generalises the B2b6 estimator to any number of finite
// diffuse/microfacet/sheen lobes: a pick-one selection by relative weight, the
// summed BRDF divided by the summed mixture density, and that density used as
// the NEE/emission MIS pdf. The single-microfacet B2b7/B2b8 fast paths stay.
// B2b11 mixes thin-wall transmission with a finite lobe as one
// discrete/continuous pick-one estimator: the straight-through branch is taken
// with probability `1 - cont_scale`, and `osl_finite_pdf` scales the
// continuous density by `cont_scale` for NEE and the emission gather. B2b12
// extends the same estimator to delta reflection/refraction mixed with a
// finite lobe; the delta branch divides its Fresnel weight by the delta
// selection probability. B2b13 samples the anisotropic ggx microfacet
// (`xalpha != yalpha`) with an anisotropic NDF and height-correlated Smith
// masking-shadowing, joining the finite-lobe estimator; the tangent azimuth
// rides in `slot.a.w` relative to the hit's UV frame (Duff frame when there is
// none), so the 400-byte packet keeps its layout. Isotropic microfacets keep
// the fixed metal path bit-for-bit. B2b14 samples the transmissive ggx
// microfacet (`refract=1`, and the transmission half of `refract=2`) as a
// lower-hemisphere finite lobe: OSL's VNDF micro-normal sampler, anisotropic
// D/Lambda, height-correlated Smith masking-shadowing and the dielectric
// Fresnel transmission term. `refract=2` also adds the reflection half to the
// same estimator; the finite branch is split by `trans_scale` /
// `reflection_scale` and both densities are folded into `osl_finite_pdf`.
// Thin-wall + transmissive microfacet and sheen-only + transmission are named
// refusals (reason 3). B2b15 adds the coat lobe: OSL's `dielectric_bsdf` with
// a compile-time-zero transmission tint is a reflection-only dielectric GGX
// lobe (Schlick Fresnel, `F0 = tint * schlick_f0(ior)`), emitted as a type-5
// coat slot. It joins the finite-lobe estimator as a reflection lobe, so a
// coat-only packet with an isotropic scalar F0 maps onto the fixed metal path
// bit-for-bit and a diffuse+coat packet rides the B2b6/B2b10 mixture. B2b16
// propagates a thin-wall-only type set into shadow-ray transparency. B2b17
// clamps each lane to its own packet count and masks the inactive lanes.
// B2b18 lets thin-wall transmission and a delta reflection/refraction coexist
// with the finite lobes: the non-continuous probability is split between the
// two discrete strategies, and one pick chooses continuous, thin-wall or
// delta.
// The set grows as sampling parity lands.
inline constexpr uint32_t kOslClosureTransportTypes =
    (1u << kOslClosureDiffuse) | (1u << kOslClosureMicrofacet) |
    (1u << kOslClosureEmission) | (1u << kOslClosureHoldout) |
    (1u << kOslClosureTransmission) | (1u << kOslClosureSheen) |
    (1u << kOslClosureCoat);
inline constexpr uint32_t kOslClosureTransportFlags =
    kOslClosureThinWall | kOslClosureDelta;

// B2b16: a closure program whose compile-time type set is exactly thin-wall
// transmission has no opaque lobe, so a shadow ray may pass it. This is the
// same binary semantics as the fixed path's `fakeShadows`; a partial mix
// (diffuse/microfacet/sheen plus transmission) still blocks, which is the
// conservative direction. The shadow pass is deliberately binary: the tint
// attenuation on shadow rays is not propagated in this slice.
inline bool osl_closure_thin_wall_only(uint32_t type_mask,
                                       uint32_t flag_mask) {
  return type_mask == osl_closure_type_bit(kOslClosureTransmission) &&
         (flag_mask & kOslClosureThinWall) != 0u &&
         (flag_mask & kOslClosureDelta) == 0u;
}

inline constexpr uint32_t kOslClosureSlotCount = 8;
inline constexpr uint32_t kOslClosureSlotBytes = 48;
inline constexpr uint32_t kOslClosureHeaderBytes = 16;
inline constexpr uint32_t kOslClosurePacketBytes =
    kOslClosureHeaderBytes + kOslClosureSlotCount * kOslClosureSlotBytes;

}  // namespace tetopath
