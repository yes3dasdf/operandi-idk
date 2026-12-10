// tetopath — OSL surface role, Stage A parameter shader (docs/design/29 §5.1,
// docs/design/29-osl-gpu-compiler.md O4).
//
// Stage A is the narrow contract between a compiled OSL `surface` program and
// the existing fixed `Material` path: the program writes named output slots and
// the renderer copies those slots onto a `PlanMaterial`. It does not return
// closures (Stage B) and it does not change the integrator or the 224 B
// `Material` record. Unwritten slots keep their authored Material values.
//
// The slot set is closed. The emitter maps OSL output names to these slots
// (`albedo`, `roughness`, `f0`/`specular`, `transmission`, `emissionColor`,
// `emissionWeight`) and refuses any other output by name, so a surface program
// cannot silently write a slot the host would ignore. `mask` is a compile-time
// constant: bit N set means the program declares that slot.
#pragma once

#include <cstdint>

#include "tetopath/vec.h"

namespace tetopath {

struct PlanMaterial;

// One bit per Stage A slot. Appended in ABI order; the generated MSL result
// struct and the manifest `slot_mask` use the same numbering.
enum OslSurfaceSlot : uint32_t {
  kOslSurfaceAlbedo = 1u << 0,
  kOslSurfaceRoughness = 1u << 1,
  kOslSurfaceF0 = 1u << 2,
  kOslSurfaceTransmission = 1u << 3,
  kOslSurfaceEmissionColor = 1u << 4,
  kOslSurfaceEmissionWeight = 1u << 5,
};

inline constexpr uint32_t kOslSurfaceSlotCount = 6;
inline constexpr uint32_t kOslSurfaceAllSlots =
    (1u << kOslSurfaceSlotCount) - 1u;

// Slot values returned by `osl_shade_<hash>`. Fields whose mask bit is clear
// are inert; the defaults are only there so a misbehaving caller never copies
// uninitialised memory.
struct OslSurfaceValues {
  uint32_t mask = 0;
  Vec3 albedo{0.8, 0.8, 0.8};
  double roughness = 0.5;
  // Stage A carries RGB F0 (a dielectric tint); `PlanMaterial` stores a scalar
  // F0, so the apply helper reduces this with Rec. 709 luma.
  Vec3 f0{0.0, 0.0, 0.0};
  double transmission = 0.0;
  Vec3 emission_color{0.0, 0.0, 0.0};
  double emission_weight = 0.0;
};

// Copies the claimed slots onto a resolved material. `model` and every other
// channel stay as authored: Stage A writes values, it does not pick a BRDF
// family. Transmission therefore only takes effect on a Specular material,
// exactly as it does for an authored transmission channel today.
void apply_osl_surface(const OslSurfaceValues& values, PlanMaterial* material);

}  // namespace tetopath
