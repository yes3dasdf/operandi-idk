// tetopath — Metal render backend (Phase 2). C++-only surface: no Metal or ObjC
// types cross this header, so the core stays portable (doc 05 §2).
#pragma once
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "tetopath/device_config.h"
#include "tetopath/post.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
#include "tetopath/shader_contract.h"

namespace tetopath {

struct GpuInfo {
  bool available = false;
  std::string name;
  std::string error;  // non-empty when the configured device could not be chosen
  unsigned long long memory_bytes = 0;  // recommended working set
  // AG2 host configuration (merge slice P2/M2). The default values are the
  // historical `MTLCreateSystemDefaultDevice()` path.
  DeviceSelection selection = DeviceSelection::kSystemDefault;
  unsigned device_index = 0;
  unsigned long long memory_reserve_bytes = 0;
  unsigned long long working_set_budget_bytes = 0;
  unsigned long long config_fingerprint = 0;
};

// AG2: install the host device descriptor before the first Metal pipeline
// initialization. The default (system default, no reserve) keeps the
// historical device and pixel output. Returns false if a different descriptor
// is installed after the pipeline already exists.
bool gpu_configure_device(const DeviceConfig& config, std::string* err);

// Configured Metal device census (no rendering side effects).
GpuInfo gpu_info();

// Shader load instrumentation (docs/design/21-kernel-shader-load.md §7 K0).
// Populated by the pipeline init: locate -> library open -> manifest check ->
// async prewarm -> first dispatch. Times are milliseconds; 0 = not measured.
struct ShaderLoadStats {
  bool ready = false;
  std::string error;
  std::string metallib_path;
  std::string manifest_path;
  std::string contract_hash;
  int entries = 0;
  int bindings = 0;
  int pso_count = 0;     // live function-constant variants in the registry
  int pso_created = 0;   // pipeline states created this process (archive or compile)
  int pso_compiled = 0;  // pipeline states actually compiled this process
  int variant_count = 0;  // same as pso_count; named for the OV4 gate
  int variant_cap = 0;    // per-entry compile cap (kShaderVariantCap default)
  bool prewarm_joined = false;
  double locate_ms = 0;
  double library_ms = 0;
  double manifest_ms = 0;
  double prewarm_ms = 0;
  double first_dispatch_ms = 0;
  double compile_ms = 0;       // cumulative function-constant PSO compile time
  double last_compile_ms = 0;  // most recent PSO compile
  // H3 binary archive (docs/design/21 K3). `archive_path` is empty when the
  // cache is disabled or unavailable. Hits are archive lookups that avoided a
  // compile; misses are cold compiles that were added back to the archive.
  std::string archive_path;
  bool archive_enabled = false;
  int archive_hits = 0;
  int archive_misses = 0;
  int archive_added = 0;
  bool archive_disabled = false;  // TETOPATH_DISABLE_CACHE set
};

// Forces pipeline init, joins the default-key prewarm, and reports what the
// registry holds. Safe to call before any render.
ShaderLoadStats gpu_shader_stats();

// Validates a key and returns its PSO, creating it on first use. An invalid
// key (unknown entry, unbuilt mode/math, reserved feature bit) fails without
// touching the registry. Exposed for the shader load smoke test.
bool gpu_shader_request(const shader::ShaderKey& key, std::string* err);

// Progressive callback: linear RGB, one entry per pixel (w*h*3), plus the
// 1-based pass that just completed. Called from the render thread.
using GpuProgressFn =
    std::function<void(const float* linear_rgb, int w, int h, int pass, int passes)>;

// OV6/R1 display handoff (docs/design/34 §4.0h). At a publish boundary the
// transport already has the resolved linear film in a device buffer. A snapshot
// hands that buffer to the shell so the exposure/display/dither/quantize tail
// can run in the shell command buffer instead of the host `apply_post`.
//
// `buffer` is an opaque `id<MTLBuffer>` (float RGB, stride 3, shared storage);
// `owner` keeps it alive if the shell consumes it after this callback returns.
// The engine writes a fresh resolve target for each publish, so a snapshot is
// never overwritten by a later pass.
struct GpuFilmSnapshot {
  void* buffer = nullptr;
  int width = 0;
  int height = 0;
  int pass = 0;
  int passes = 0;
  std::shared_ptr<void> owner;
};

using GpuFilmSnapshotFn = std::function<void(const GpuFilmSnapshot&)>;

// Host-side mirror of the kernel-settings tail. `display` is 0 = Linear,
// 1 = sRGB, 2 = ACES. `post` carries the PF6/PF8 energy family (bloom/flare/
// glare), CA (including the procedural mask pin) and Vignette when the
// supervisor classified the publish as device-eligible; the no-layer path stays
// byte-identical to the historical tail. Denoise/hot pixels/clamp stay
// host-only and keep `apply_post`.
struct GpuDisplayParams {
  float exposure = 1.0f;
  int display = 1;
  bool dither = false;
  float dither_strength = 1.0f;
  // F4 output upsampler: 0 = none, 1 = linear, 2 = MetalFX. The destination
  // extent is taken from `out_texture`; when it equals the film extent the
  // scaler is a pass-through (and the historical tail is byte-identical).
  int upsampler = 0;
  // PF6: resolved post settings. `build_post_settings` already validated every
  // knob; the device path mirrors the CPU layer math (docs/design/64 PF6).
  PostSettings post;
};

// What the display pass actually did (F4). The requested type and the
// effective type differ only when a backend is unavailable; `fallback` then
// names why instead of silently claiming the requested backend.
struct GpuDisplayInfo {
  int requested = 0;  // params.upsampler
  int upsampler = 0;  // effective backend: 0 none, 1 linear, 2 metalfx
  bool upsampled = false;  // output extent differed from the film extent
  std::string fallback;    // non-empty when requested != effective
};

// P4 MetalFX temporal-denoise seam (docs/denoise-options.md Appendix A,
// docs/design/90 §M8). This is a display-stage seam: it consumes the resolved
// linear film and optional guide planes and returns a new packed float3
// snapshot. It never touches raw film, AOVs or file output, and `method == 0`
// allocates nothing and dispatches nothing.
//
// `depth` is primary-ray distance (0 = background), `normal` is unit shading
// normal, `albedo` is linear base colour, and `motion` is screen-space pixels.
// Each pointer is an opaque `id<MTLBuffer>` with the stated stride (the same
// convention as `GpuFilmSnapshot::buffer`), shared or private to the same
// device. Null guides are neutral: the prepare kernel substitutes zeros.
struct GpuDenoiseGuides {
  void* normal = nullptr;  // id<MTLBuffer>, w*h*3 float
  void* albedo = nullptr;  // id<MTLBuffer>, w*h*3 float
  void* depth = nullptr;   // id<MTLBuffer>, w*h float
  void* motion = nullptr;  // id<MTLBuffer>, w*h*2 float
};

struct GpuDenoiseParams {
  int method = 0;             // 0 off, 1 MetalFX temporal denoiser
  bool reset_history = true;  // generation / camera cut, and frame 0
  float pre_exposure = 1.0f;  // input scale; MetalFX divides it back out
};

struct GpuDenoiseResult {
  GpuFilmSnapshot film;         // owned float3 snapshot, same extent
  int method = 0;               // effective method
  bool temporal_history = false;  // MetalFX retains history between calls
  std::string fallback;         // named reason when requested != effective
};

// True when this device can run the requested denoise method. `off` and an
// unknown method are named refusals, not silent no-ops.
bool gpu_denoiser_available(int method, std::string* why = nullptr);

// Encodes the prepare dispatch, the MetalFX temporal denoiser and the resolve
// dispatch into `command_buffer`. The caller commits and waits before reading
// `out->film`. The default display path is unchanged when `params.method == 0`.
bool gpu_denoise_encode(void* command_buffer, const GpuFilmSnapshot& film,
                        const GpuDenoiseGuides& guides,
                        const GpuDenoiseParams& params,
                        GpuDenoiseResult* out, std::string* err);

// Host convenience over `gpu_denoise_encode` for callers (the supervisor's
// publish path) whose film lives in host memory: uploads `film_rgb`
// (stride-3 float RGB) and the optional guide planes, runs the denoise on a
// private command queue, and reads the packed float3 result back into
// `out`. `albedo`/`normal` are w*h*3 floats, `depth` w*h, `motion` w*h*2; a
// null guide is a neutral plane (same rule as `gpu_denoise_encode`). Returns
// false with `err` set on any failure (no Metal device, MetalFX unavailable,
// encode or wait failure); `out` is left untouched then. History resets when
// `reset_history` is set (a new generation or a camera cut); the scaler
// itself stays cached across calls.
bool gpu_denoise_host(const float* film_rgb, int width, int height,
                      const float* albedo, const float* normal,
                      const float* depth, const float* motion,
                      bool reset_history, float pre_exposure,
                      std::vector<float>* out, std::string* err);

// Payload for the supervisor's optional GPU frame callback. `snapshot` is the
// resolved film; `width`/`height` are the display extent the sink should
// produce (they can be larger than `snapshot` under F4). `params` is the tail
// to apply. `info` is an output filled by the sink after encoding, so the
// supervisor can report the backend that really ran.
struct GpuDisplayFrame {
  GpuFilmSnapshot snapshot;
  GpuDisplayParams params;
  int width = 0;
  int height = 0;
  mutable GpuDisplayInfo info;
};

// True when this device can run the requested upsampler. `none` and `linear`
// are always available; MetalFX is probed against the live device. `why`
// receives the reason when false.
bool gpu_upsampler_available(int type, std::string* why = nullptr);

// Encodes `display_film` into `command_buffer`, writing packed RGBA8 to
// `out_buffer` (at least out_texture.width*height*4 bytes) and blitting it into
// `out_texture` (RGBA8Unorm). With `params.upsampler == 0` the texture must
// match the snapshot extent (historical behavior). With linear/MetalFX the
// texture may be larger, and the kernel samples the film bilinearly for the
// output extent. The command buffer belongs to the shell queue; the snapshot
// buffer was completed by the engine queue before this call. Returns false with
// `err` set on a device, PSO, or extent mismatch. The caller falls back to the
// host display path. `info` (optional) reports the effective backend.
bool gpu_display_encode(void* command_buffer, const GpuFilmSnapshot& film,
                        const GpuDisplayParams& params, void* out_buffer,
                        size_t out_bytes, void* out_texture, std::string* err,
                        GpuDisplayInfo* info = nullptr);

// Renders `scene` on Metal into linear RGB. With a progress callback the
// renderer dispatches one sample per pass and calls back after each pass;
// without one it dispatches the whole spp budget in a single pass.
// Returns false with `err` set on device/shader/dispatch failure. The optional
// gate cancels between one-sample progressive passes and blocks while paused;
// a cancelled render reports "render cancelled". `snapshot` is called at each
// publish boundary, before the progress callback, and is only used by the
// progressive path.
bool gpu_render(const Scene& scene, RenderOptions opt, std::vector<float>* rgb_out,
                RenderStats* stats, std::string* err,
                const GpuProgressFn& progress = GpuProgressFn(),
                AovBuffers* aov_out = nullptr,
                RenderControl* control = nullptr,
                const GpuFilmSnapshotFn& snapshot = GpuFilmSnapshotFn());

}  // namespace tetopath
