// tetopath — Phase 4b render passes / AOVs.
//
// The pass set is closed and deliberately small:
//
//   beauty | normal | depth | material | albedo | noise
//   volumeDepth | density                       (TV1, docs/design/69 §8)
//   temperature | flame                         (TV3)
//   motion                                      (P4, TetoRender merge)
//   position                                    (PC7, host-resolved guide)
//
// `beauty` is always produced. The others are opt-in linear data passes.
// `noise` is a diagnostic derived from the adaptive estimator's luminance
// variance rather than from the primary hit; the hit-based passes use the same
// samples, camera rays, primary hit, and material evaluation as beauty. Only
// beauty enters the host post stack.
//
// Contract: docs/architecture/07-render-passes.md and
// docs/design/06-aov-pass-plan.md.
#pragma once
#include <string>
#include <vector>

#include "tetopath/scene.h"

namespace tetopath {

enum AovChannel {
  kAovBeauty = 0,
  kAovNormal = 1,
  kAovDepth = 2,
  kAovMaterial = 3,
  kAovAlbedo = 4,
  // R3 diagnostic: relative standard error of the luminance estimate, the
  // same statistic the adaptive gate compares against `adaptiveStrength`.
  // Host-resolved from the adaptive state; 0 when the gate is off.
  kAovNoise = 5,
  // TV1 volume passes (docs/design/69 §8). `volumeDepth` is the camera-ray
  // distance where transmittance first drops below 0.5 (0 = never); `density`
  // is the integrated sigma_t (optical depth) along the camera segment. Both
  // are 0 when the primary ray misses the volume. `temperature`/`flame` are
  // reserved for TV3 and are not in the closed set yet.
  kAovVolumeDepth = 6,
  kAovDensity = 7,
  // TV3: density-weighted mean normalized temperature / flame gate.
  kAovTemperature = 8,
  kAovFlame = 9,
  // P4 (TetoRender AOV motion guide): screen-space motion in pixels,
  // resolved on the host from the primary-hit depth plane against a previous
  // camera position. The camera orientation is assumed unchanged (translation-
  // only reprojection, the TetoRender contract). With no previous camera the
  // plane is exactly zero, so the default image is untouched.
  kAovMotion = 10,
  // PC7 world-position guide: the camera-ray primary hit in world space,
  // resolved on the host from the primary-hit depth plane and the camera basis
  // (the same reconstruction `motion` uses). A background pixel (depth 0) is
  // exactly (0,0,0). It is a post guide and an output pass, but not a transport
  // film slot, so `kAovBitAll` keeps its historical meaning.
  kAovPosition = 11,
  kAovCount = 12,
};

// Bits 0..4 select normal/depth/material/albedo/noise; bits 5..6 select the
// TV1 volume passes; bits 7..8 select TV3's temperature/flame passes; bit 9
// selects the P4 host-resolved motion guide. Beauty has no bit because it is
// always produced by the transport.
enum AovMaskBit {
  kAovBitNormal = 1u << 0,
  kAovBitDepth = 1u << 1,
  kAovBitMaterial = 1u << 2,
  kAovBitAlbedo = 1u << 3,
  kAovBitNoise = 1u << 4,
  kAovBitVolumeDepth = 1u << 5,
  kAovBitDensity = 1u << 6,
  kAovBitTemperature = 1u << 7,
  kAovBitFlame = 1u << 8,
  kAovBitMotion = 1u << 9,
  kAovBitPosition = 1u << 10,
  // The historical transport bit set. `kAovBitAll` deliberately stays at the
  // nine transport-written passes so the design/60 film-slot table and the
  // existing `kAovBitAll` gates keep their meaning; `motion` and `position` are
  // host-resolved from the depth plane and are not transport film slots.
  kAovBitAll = kAovBitNormal | kAovBitDepth | kAovBitMaterial |
               kAovBitAlbedo | kAovBitNoise | kAovBitVolumeDepth |
               kAovBitDensity | kAovBitTemperature | kAovBitFlame,
  // Every known bit, including host-resolved passes. Use this for mask
  // validation and buffer allocation, not for film-slot budgeting.
  kAovBitAllKnown = kAovBitAll | kAovBitMotion | kAovBitPosition,
};

// Canonical lower-case name, or nullptr for an unknown channel.
const char* aov_channel_name(int channel);
// -1 for an unknown name. Case-insensitive; `beauty` is 0.
int aov_channel_from_name(const std::string& name);

// Host-side resolved pass data. Only vectors selected by `mask` are allocated.
// Normal/albedo are interleaved RGB; depth/material are scalar.
struct AovBuffers {
  int width = 0;
  int height = 0;
  unsigned mask = 0;
  std::vector<float> normal;    // w*h*3, unit shading normal (0,0,0 background)
  std::vector<float> depth;     // w*h, primary ray distance (0 background)
  std::vector<float> material;  // w*h, categorical material slot (-1 background)
  std::vector<float> albedo;    // w*h*3, linear base color (0,0,0 background)
  std::vector<float> noise;     // w*h, relative standard error (0 gate off)
  std::vector<float> volume_depth;  // w*h, TV1: 0 when the volume is absent
  std::vector<float> density;       // w*h, TV1: integrated sigma_t, 0 background
  std::vector<float> temperature;   // w*h, TV3: density-weighted mean t
  std::vector<float> flame;         // w*h, TV3: density-weighted mean gate
  std::vector<float> motion;        // w*h*2, screen-space pixels (x, y)
  std::vector<float> position;      // w*h*3, primary hit in world space (0 bg)

  bool wants(int channel) const {
    if (channel == kAovBeauty) return true;
    return (mask & (1u << (channel - 1))) != 0;
  }
  void clear() {
    width = height = 0;
    mask = 0;
    normal.clear();
    depth.clear();
    material.clear();
    albedo.clear();
    noise.clear();
    volume_depth.clear();
    density.clear();
    temperature.clear();
    flame.clear();
    motion.clear();
    position.clear();
  }
};

// Camera basis used by the host-side motion resolve. The transport writes the
// primary-ray depth plane; the resolve reconstructs the un-jittered pixel-centre
// hit and reprojects it through the previous camera position. Orientation is
// shared (translation-only), matching TetoRender's `projectUV` contract.
struct AovCamera {
  Vec3 position{0, 0, 0};
  Vec3 forward{0, 0, -1};
  Vec3 right{1, 0, 0};
  Vec3 up{0, 1, 0};
  double half_h = 1.0;          // tan(vertical fov / 2)
  double film_aspect = 1.0;     // image aspect × pixel aspect
  // Normalized film-plane offset added to the pixel-centre u/v before the ray
  // is formed (lens shift plus the vertical perspective shift). Lens
  // distortion and depth of field are not folded into the guide.
  double shift_x = 0.0;
  double shift_y = 0.0;
  bool orthographic = false;
  double ortho_half_w = 1.0;    // world half-width for orthographic rays
  double ortho_half_h = 1.0;    // ortho_half_w / film_aspect
};

// One pass selected for output. `path` is resolved and non-empty for every
// entry; `channel` is a canonical AovChannel value.
struct AovPass {
  int channel = kAovBeauty;
  std::string path;
};

// Resolved pass plan for a render invocation.
struct AovPlan {
  unsigned mask = 0;             // data-pass bits; beauty is implicit
  std::string beauty_path;       // TGA (display-referred) or EXR (linear HDR)
  std::vector<AovPass> passes;   // requested passes in output order
};

// Allocate and zero the host accumulation buffers selected by `mask`. Material
// starts at -1 (background); the first sample overwrites it. Unknown mask bits
// are ignored.
void init_aov_buffers(AovBuffers* buffers, int width, int height, unsigned mask);

// Build the pass plan from the scene's `outputs[]` and CLI overrides.
//
// - `cli_aovs` is a comma-separated channel list; empty means "use the scene".
// - `beauty_out` overrides the scene beauty path; empty means "use the scene
//   output filePath, else beauty.tga".
// - `aov_dir` is the default directory for data passes without an explicit
//   filePath.
//
// Unknown/duplicate channels, a non-zero per-pass sample budget, a data pass
// with a TGA path, multiple outputs, and an empty `passes` list are errors.
bool build_aov_plan(const Scene& scene, const std::string& beauty_out,
                    const std::string& cli_aovs, const std::string& aov_dir,
                    AovPlan* plan, std::string* err);

// Resolve host accumulation buffers in place:
//   normal: divide by samples, normalize (zero stays zero);
//   depth/albedo: divide by samples;
//   material: already first-sample categorical;
//   noise: pre-filled by the render from the adaptive state (0 gate off).
//
// `per_pixel_counts`, when non-null, supplies one actual sample count per
// pixel (adaptive sampling). A null pointer means the uniform `samples` count.
void resolve_aovs(AovBuffers* buffers, int samples,
                  const int* per_pixel_counts = nullptr);

// Resolve the `position` plane (w*h*3, world space) from a per-pixel
// primary-ray depth plane (`depth`, w*h, already averaged). The un-jittered
// pixel-centre ray is reconstructed from the camera basis (including the
// film-plane lens/perspective shift), exactly like `resolve_motion_aov`, and
// the hit is `origin + direction * depth`. A non-positive or non-finite depth
// (background) leaves (0,0,0). Radial lens warp and depth of field are not
// folded in, so a camera with neither is exact. Consumes no RNG.
void resolve_position_aov(int width, int height, const std::vector<float>& depth,
                          const AovCamera& camera,
                          std::vector<float>* position);

// Resolve the `motion` plane (w*h*2, screen-space pixels) from a per-pixel
// primary-ray depth plane (`depth`, w*h, already averaged). The host
// reconstructs the pixel-centre primary hit at that depth and reprojects it
// through the previous camera position; motion is
// `(previousUV - currentUV) * (width, height)`. The previous camera is the
// same basis translated to `previous_camera_position`. A non-positive or
// non-finite depth (background) leaves zero motion. The guide uses the
// un-jittered pixel-centre ray and consumes no RNG, so it cannot perturb the
// beauty image. Radial lens warp and depth of field are not folded in.
void resolve_motion_aov(int width, int height, const std::vector<float>& depth,
                        const AovCamera& camera,
                        const Vec3& previous_camera_position,
                        std::vector<float>* motion);

// F3 internal film resolution (docs/design/34 §4.0i): box-downsample an
// already-resolved internal AOV set to the output extent. `src` must have
// integer width/height multiples of `dst` (2×2 or 4×4 in this slice).
// Normal/albedo/depth/noise are averaged; material stays categorical by
// taking the top-left internal sample. `dst` must already be initialized to the
// output extent and the same mask. Returns false on a non-integer or empty
// ratio.
bool downsample_aovs(const AovBuffers& src, AovBuffers* dst);

}  // namespace tetopath
