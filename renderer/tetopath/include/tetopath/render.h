// tetopath — Phase 1 render pass: analyic sphere/plane, sun + sky, thin-lens
// camera, deterministic accumulation, writing RGB TGA.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>

#include "tetopath/aov.h"
#include "tetopath/camera_override.h"
#include "tetopath/scene.h"

namespace tetopath {

// Cooperative transport gate shared by the CPU reference and the Metal path.
//
// `cancel()` is terminal; `pause()`/`resume()` are reversible. `checkpoint()`
// is the only call the transports make: it returns false when cancelled and
// blocks while paused, so a paused progressive render publishes the pass it
// just finished and stops dispatching new ones. The supervisor owns the gate;
// the transports never create one.
class RenderControl {
 public:
  bool cancelled() const { return cancelled_.load(std::memory_order_relaxed); }
  bool paused() const { return paused_.load(std::memory_order_relaxed); }

  void cancel() {
    cancelled_.store(true, std::memory_order_relaxed);
    paused_.store(false, std::memory_order_relaxed);
    cv_.notify_all();
  }

  void pause() { paused_.store(true, std::memory_order_relaxed); }

  void resume() {
    paused_.store(false, std::memory_order_relaxed);
    cv_.notify_all();
  }

  // LM4 convergence stop. Unlike `cancel()`, this asks the transport to finish
  // the current batch/publish boundary and return the accumulated film as a
  // successful generation. The supervisor sets it when the session convergence
  // target is met; cancellation remains a separate verdict.
  void request_stop() { stop_.store(true, std::memory_order_relaxed); }
  bool stop_requested() const {
    return stop_.load(std::memory_order_relaxed);
  }

  // false = stop the render. Blocks while paused (and wakes on resume/cancel).
  bool checkpoint() {
    if (cancelled_.load(std::memory_order_relaxed)) return false;
    if (!paused_.load(std::memory_order_relaxed)) return true;
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait(lock, [this] {
      return cancelled_.load(std::memory_order_relaxed) ||
             !paused_.load(std::memory_order_relaxed);
    });
    return !cancelled_.load(std::memory_order_relaxed);
  }

 private:
  std::atomic<bool> cancelled_{false};
  std::atomic<bool> paused_{false};
  std::atomic<bool> stop_{false};
  std::mutex mu_;
  std::condition_variable cv_;
};

// F6 film/output split (docs/TODO.md). `width/height` are the transport
// accumulation extent; the published film and display remain `RenderStats::
// width/height`. `FilmExtent` keeps the two values together so callers do not
// re-derive them from `film_scale`.
struct FilmExtent {
  int width = 0;
  int height = 0;
};

struct RenderStats {
  int width = 0;
  int height = 0;
  // F3 internal film resolution (docs/design/34 §4.0i). `width`/`height` stay
  // the output/display extent; these describe the transport film that was
  // box-resolved down to it. `film_scale == 1` means they equal the output
  // extent and the historical image is unchanged.
  int internal_width = 0;
  int internal_height = 0;
  int film_scale = 1;

  // F6: the transport film extent in one call. A stats object that predates
  // F3, or one not filled by a transport, reports the output extent rather
  // than 0x0; a real generation reports the internal extent.
  FilmExtent internalFilmResolution() const {
    return FilmExtent{internal_width > 0 ? internal_width : width,
                      internal_height > 0 ? internal_height : height};
  }
  int spp = 0;              // requested per-pixel budget (cap)
  int completed_samples = 0;  // per-pixel samples actually resolved (LM4)
  // Traversal backend actually used (OV1). "hw" = Metal primitive
  // acceleration structure, "sw" = the software BVH oracle. A device without
  // hardware ray tracing reports "sw"; asking for "hw" there is an error, not
  // a silent fallback.
  std::string traversal = "sw";
  double as_build_ms = 0;   // acceleration-structure build + upload, if any
  long long as_primitives = 0;
  // True when the retained primitive acceleration structure matched the
  // current position stream and no build ran (OV1). Progressive publishes reuse
  // it; a geometry edit reports false and a nonzero as_build_ms.
  bool as_reused = false;
  // OV4b hardware image textures. `image_upload_ms` covers texture creation,
  // level-0 upload, and mip generation; `image_bytes` is the decoded level-0
  // payload. A retained chain (same decoded pixels) reports `images_reused`
  // and a zero upload time.
  double image_upload_ms = 0;
  long long image_bytes = 0;
  bool images_reused = false;
  int min_samples = 0;      // actual minimum per-pixel count
  int max_samples = 0;      // actual maximum per-pixel count
  unsigned aov_mask = 0;    // data-pass bits actually written
  long long samples = 0;    // actual paths traced (not width*height*spp)
  long long paths = 0;
  // TV1 volume observations (docs/design/69 §10.2). Additive: a surface-only
  // render leaves all four at their inert defaults. `volume_steps` counts the
  // camera-ray samples actually marched; `volume_shadow_steps` is reserved for
  // TV3 and stays 0 in this slice.
  int frame_index = -1;
  long long volume_steps = 0;
  long long volume_shadow_steps = 0;
  int volume_fields = 0;
  long long volume_bytes = 0;
  double seconds = 0;
  // Publish instrumentation (P0, docs/design/23-progressive-publish.md §3.4).
  // `publishes`/`publish_seconds` are filled by the supervisor (display post +
  // copy + callback). `wait_seconds` is filled by the transport (command-buffer
  // waits). Additive: a direct render leaves publishes/publish_seconds at 0.
  int publishes = 0;
  double publish_seconds = 0;
  double wait_seconds = 0;
  // OV6 publish-handoff instrumentation (docs/design/34 §4.0h). These split the
  // non-kernel part of a progressive frame so a host/GPU decision is measured,
  // not guessed:
  //   `film_copy_seconds` — transport host copy of the resolved linear film
  //                         into the callback view at each publish boundary;
  //   `post_seconds`      — supervisor `apply_post` (host display stack) only,
  //                         included in `publish_seconds`;
  //   `aov_resolve_seconds` — final host AOV unpack + `resolve_aovs` scan.
  double film_copy_seconds = 0;
  double post_seconds = 0;
  double aov_resolve_seconds = 0;
  // OV6/R1: publishes whose display tail ran in the shell command buffer via
  // `display_film` instead of the host `apply_post`. Zero keeps the historical
  // host path and is the CPU-oracle value.
  int gpu_display_frames = 0;
  // F4 output upsampler (docs/design/34 §4.0j). `display_width/height` is the
  // extent the display pipeline produced; it differs from `width/height` (the
  // rendered output extent) only when an upsampler frame was shown.
  // `upsampler` names the backend that actually ran for the last display
  // frame ("none", "linear", "metalfx", or the host fallback "linear
  // (host)"), and `upsampled_frames` counts frames whose display extent
  // differed from the film extent. Additive: the default path reports "none"
  // with zero frames and the historical extent.
  int display_width = 0;
  int display_height = 0;
  std::string upsampler = "none";
  int upsampled_frames = 0;
  std::string backend = "cpu";
  // LV1b retained engine plan (docs/design/57 §4 LV1). True when this render
  // reused the plan/GPU buffers retained by a previous render with the same
  // `RenderOptions::plan_key`; `engine_build_ms` is 0 in that case. The camera
  // is not part of the key, so a camera-only restart reuses everything and
  // only resets the accumulator.
  bool plan_reused = false;
  double engine_build_ms = 0;
  // Live-update instrumentation (docs/design/59 LM0). These are observations,
  // not controls: a completed generation always fills them so the fixture
  // table can compare a policy change against today's behavior.
  //
  //   `plan_scope`  — invalidation class of this restart: "camera" for a
  //                   camera-only restart, "none" when the retained plan
  //                   matched or a post-only republish ran, "full" when the
  //                   whole plan was rebuilt. LM3 renames the rebuilt case into
  //                   placement/shading/lights/geometry domains.
  //   `film_scope`  — "reset" for transport generations; "keep" for a
  //                   post-only republish (LM2); "continue" when LM4 retained
  //                   and extended the accumulated film.
  //   `film_reused` / `film_age_ms` — true/age when the film was kept: a
  //                   post-only republish or an LM4 continuation.
  //   `stopped_converged` — true when the LM4 session stop rule fired.
  //   `geometry_rebuild_ms` / `shading_rebuild_ms` / `light_rebuild_ms` — 0
  //                   until LM5; `engine_build_ms` is the whole-plan time.
  //   `full_update_reason` — non-empty when a partial path was available and
  //                   was rejected (for example a post-only decision with no
  //                   retained film), or when a domain forced a full rebuild.
  //   `update_bits` — classifier output (LM1); 0 only on a first start or a
  //                   job the classifier did not see.
  //   `avg_samples` — mean per-pixel count; `max_samples` already exists.
  //   `samples_per_sec` — `samples / seconds`, 0 when the transport did not
  //                   report a duration.
  //   `generation_wall_ms` — worker wall time for this generation. The scene
  //                   bridge runs before `start`, so it is measured by the
  //                   caller and is not part of this value.
  //   `non_mouse_samples` / `mouse_updates` — LM2 pointer-policy counters: a
  //                   camera-only (navigation) generation reports one mouse
  //                   update and zero non-mouse samples; every other
  //                   generation reports zero updates and its sample budget as
  //                   non-mouse refinement.
  //   `convergence_pct` — sampled global session delta; 0 = disabled (LM4).
  //   `convergence_p95` — 95th percentile of the 32 px tile deltas; the stop
  //                      rule uses this so one noisy region is not averaged
  //                      away by the rest of the frame.
  std::string plan_scope = "full";
  std::string film_scope = "reset";
  bool film_reused = false;
  // F1 film-slot report (docs/design/60). `film_slots` is the compact
  // `name=bytes` token string in design/60's slot order; `film_present_bytes`
  // sums the covered slots only. Filled by the supervisor at finalize from the
  // generation's actual width/height + aov_mask; additive, no image change.
  std::string film_slots;
  long long film_present_bytes = 0;
  // R5 staleness/region report (docs/design/59 §4.6). The token triple is
  // echoed from the generation; `region_scope` is "full" or "blend" (the
  // display update was limited to `region_*`). Additive; the default full
  // frame leaves `region_scope == "full"`.
  std::uint64_t wipe_count = 0;
  std::uint64_t work_id = 0;
  std::uint64_t blend_key = 0;
  std::string region_scope = "full";
  int region_x = 0;
  int region_y = 0;
  int region_width = 0;
  int region_height = 0;
  double film_age_ms = 0;
  bool stopped_converged = false;
  double geometry_rebuild_ms = 0;
  double shading_rebuild_ms = 0;
  double light_rebuild_ms = 0;
  std::string full_update_reason;
  unsigned update_bits = 0;
  double avg_samples = 0;
  double samples_per_sec = 0;
  double generation_wall_ms = 0;
  int non_mouse_samples = 0;
  int mouse_updates = 0;
  double convergence_pct = 0;
  double convergence_p95 = 0;
  // Per-pixel actual sample counts when the adaptive gate is enabled; empty
  // for a fixed render (every pixel then received `spp` samples).
  std::vector<int> sample_counts;
  // OV3.5 caustic photon map (docs/design/36). `caustics` is "off", "on", or
  // "disabled: <reason>". A disabled request never silently renders the
  // beauty-only image while claiming caustics ran.
  std::string caustics = "off";
  long long caustic_photons = 0;    // requested photons per generation
  long long caustic_environment_photons = 0;  // share emitted from the sky
  long long caustic_deposited = 0;  // photons that reached a receiver
  // LT2 (docs/design/58 §2): votes queued by the last transport batch for the
  // next map generation. Zero when voting is off or no receiver missed. Because
  // a batch that consumes the previous votes can resolve every receiver, the
  // last batch is often empty even while voting is active; `caustic_votes_total`
  // sums every attempted push over the render and is the production signal.
  long long caustic_votes = 0;
  long long caustic_votes_total = 0;
  double caustic_build_ms = 0;      // emission + trace + grid build
  bool caustic_reused = false;      // generation reused a retained map
  long long caustic_grid_buckets = 0;
  // Neural radiance cache (docs/design/43 §5). "off" unless the scene enabled
  // it; otherwise "warmup" (frozen after the budget) or "online". The counters
  // make the toggle observable instead of a silent no-op.
  std::string nrc = "off";
  long long nrc_queries = 0;
  int nrc_training_samples = 0;
  int nrc_training_steps = 0;
  // Light importance sampling (docs/design/43 §4, S1). "uniform" is the
  // historical power CDF; "ai" is the observed-vote path. The counters are
  // additive and stay zero for uniform or a scene below the vote threshold.
  // `light_vote_dropped` is nonzero only when the bounded observation ring
  // overflowed; the estimate keeps the earlier observations rather than
  // silently rewriting them.
  std::string light_sampling = "uniform";
  int light_vote_updates = 0;
  long long light_vote_observations = 0;
  long long light_vote_dropped = 0;
};

// Renders `scene`. Path options: spp/resolution override is empty-string=use
// the scene/defaults. Returns false on error (err set).
bool render_cpu(const Scene& scene, const std::string& out_path, int spp,
                const std::string& resolution_over, RenderStats* stats,
                std::string* err);

// Resolution strings are `WxH` (also accepts `W X H` and surrounding spaces)
// with 1..16384 per axis. The scene's KernelSettings.resolution is normalised
// through the same parser; `scene_resolution` returns "" when the item is
// absent or still carries the importer's `0x0` placeholder, which is the
// "source format did not declare a resolution" condition the shell warns on.
bool parse_resolution(const std::string& text, int* width, int* height);
std::string scene_resolution(const Scene& scene);

// Traversal selection (OV1, docs/design/34 §4). `kAuto` uses the hardware
// primitive acceleration structure when the device supports ray tracing and
// the scene has mesh geometry, otherwise the software BVH. `kSoftware` and
// `kHardware` are explicit test/benchmark hooks; requesting hardware on an
// unsupported device is a loud error.
enum class TraversalMode {
  kAuto = 0,
  kSoftware,
  kHardware,
};

// F4 output upsampler (docs/design/34 §4.0j). This is the display-stage
// upsampler, distinct from F3's internal film resolution: the transport film
// stays at its rendered extent and only the display texture is produced at a
// larger extent. Values match the reference's `oc_upsampling*` ladder where it
// is meaningful on this device. The local-only hardware scope makes MetalFX a
// first-class choice rather than a device-family negotiation.
enum class DisplayUpsampler {
  kNone = 0,   // historical: display extent == film extent, byte-identical
  kLinear = 1, // bilinear film fetch in `display_film`
  kMetalFX = 2, // MTLFXSpatialScaler; falls back to linear when unavailable
};

// Stable token for reports and the publish stats line. Unknown values are
// reported as "none" rather than silently claiming a backend.
inline const char* display_upsampler_name(int type) {
  switch (type) {
    case 1:
      return "linear";
    case 2:
      return "metalfx";
    default:
      return "none";
  }
}

// R5 region update (docs/design/59 §4.6, external observation 06 §2.1-§2.2). A region
// names the part of the film a publish may replace. `width`/`height` of 0 mean
// "full extent"; `feather` is a fraction of the region's short edge (0..0.5)
// and is applied at publish time as a smoothstep blend against the previous
// display frame, not in the transport. The supervisor currently renders the
// full transport frame and limits the *display* update to the region; the
// transport-side offset/size slice is the follow-up half of R5.
struct RenderRegion {
  int x = 0;
  int y = 0;
  int width = 0;   // 0 = full width
  int height = 0;  // 0 = full height
  float feather = 0.0f;

  bool full_extent() const { return width <= 0 && height <= 0; }
};

// Diagnostic per-sample trace (merge slice P2/M9 `debug`). The callback is
// invoked once per camera sample for `debug_x`/`debug_y`, with the sample's
// linear radiance and the RNG state after the path finished. When a callback
// is installed the CPU transport traces only that pixel, disables adaptive
// early stop, and leaves every other pixel black; no default path uses it.
struct DebugSample {
  int x = 0;
  int y = 0;
  int sample = 0;
  Vec3 radiance{0, 0, 0};
  std::uint64_t rng_state0 = 0;
  std::uint64_t rng_state1 = 0;
};
using DebugSampleFn = std::function<void(const DebugSample&)>;

struct RenderOptions {
  int spp = 4;
  std::string resolution_over;  // "WxH", empty = scene/defaults
  // F3 internal film resolution (docs/design/34 §4.0i): render the transport
  // film at `film_scale` × the output extent and box-resolve it down. Accepted
  // values are 1 (historical behavior), 2, and 4. The display extent, region
  // rect, and published film stay at `resolution_over`; `spp` is still the
  // per-internal-pixel budget, so scale 2 traces four times as many paths.
  // 1 keeps every existing image and sample stream bit-identical.
  int film_scale = 1;
  std::string base_dir;         // resolve payload paths against
  // Volume frame selector (TV0, docs/design/69 §10.1). -1 leaves `Volume.frame`
  // untouched; a non-negative value overrides it for this render only. This is
  // distinct from `--frames` (the live publish limit) and from LM4 film
  // continuation. No scene channel is edited.
  int frame_index = -1;
  unsigned aov_mask = 0;        // kAovBit* data passes; beauty is implicit
  // P4 motion guide (TetoRender AOV guides). When `motion` is requested,
  // the host resolves screen-space motion from the primary-hit depth plane
  // against this previous camera position. Orientation is assumed unchanged
  // (translation-only reprojection). With no previous camera the guide is
  // exactly zero, so the default path is untouched.
  Vec3 previous_camera{0, 0, 0};
  bool has_previous_camera = false;
  // Display-stage denoise guides (docs/design/37 §4.3). When the supervisor
  // asks for guide AOVs and the denoiser may run on every progressive publish,
  // the Metal transport resolves the requested AOV planes at each publish
  // boundary (not just at the end) so the filter sees the current film. The
  // CPU oracle has one publish and ignores this. False is the historical
  // end-of-render resolve and leaves every existing image identical.
  bool aov_per_publish = false;
  // Retained engine plan (docs/design/57 LV1b). A non-zero `plan_key` lets the
  // backend retain the translated plan, flattened GPU buffers, and AOV/accum
  // storage under that key. `retain_plan` requests reuse when the key matches;
  // a miss builds and stores a fresh state. The camera is not part of the key:
  // camera-only restarts reuse the retained state and reset accumulation.
  // 0 disables retention, preserving the historical one-shot behavior.
  unsigned long long plan_key = 0;
  bool retain_plan = false;
  // LM3 domain keys (docs/design/59 §4.3). `plan_key` remains the full-reuse
  // identity; these keys let the backend rebind an unchanged domain's GPU
  // buffers when the combined key differs. 0 = unknown -> full rebuild. When
  // `allow_partial_plan` is false, a combined-key miss still rebuilds
  // everything.
  unsigned long long geometry_key = 0;
  unsigned long long placement_key = 0;
  unsigned long long shading_key = 0;
  unsigned long long light_key = 0;
  bool allow_partial_plan = false;
  // First sample-stream index. The sample at index `sample_offset + i` uses
  // the same RNG seed as global sample `i` would at offset 0, so disjoint
  // ranges give independent estimates and offset 0 is bit-identical to the
  // historical default. Quality references use this to avoid prefix overlap
  // with progressive checkpoints (docs/design/22-pre-denoise-quality.md).
  unsigned long long sample_offset = 0;
  // LM4 retained-film continuation. When `continue_film` is set, `film_samples`
  // is the number of per-pixel samples already represented by the retained
  // accumulator and `spp` remains the total target count (not the delta). The
  // backend extends the existing film with streams
  // [film_samples, spp) and resolves by the accumulated count. A plan-key miss
  // or an unsupported configuration rebuilds the full `spp` samples and records
  // why, so a continuation request never publishes a prefix-only image.
  bool continue_film = false;
  unsigned long long film_samples = 0;
  // Display cadence inside the progressive transport. 0 = wait and publish
  // after every completed batch, which is the historical behavior and the
  // gate/CLI default. A positive value is a wall-clock minimum between
  // publishes: intermediate batches are encoded and committed without a host
  // wait, and only a boundary resolves the film and reads adaptive state. This
  // is a view cadence, never a look control: the sample stream is unchanged
  // (docs/design/23-progressive-publish.md §3.2).
  int publish_interval_ms = 0;
  // R3 display floor: do not resolve/publish an intermediate frame until the
  // film has at least this many per-pixel samples. 0 disables the floor. The
  // first and last boundaries always resolve, so the display is never blank
  // and the finished film always lands.
  int min_display_samples = 0;
  // Transient viewport camera (docs/design/27-viewport-navigation.md). When
  // enabled the renderer uses these values instead of the document Camera;
  // the scene is never edited. DOF is disabled for this view.
  CameraOverride camera_override;
  // Mesh traversal backend. The CPU oracle always uses its own software BVH;
  // this only selects the Metal path. `TETOPATH_TRAVERSE=sw|hw` overrides
  // `kAuto` for harnesses that cannot pass options (named, never silent).
  TraversalMode traversal = TraversalMode::kAuto;
  // OV2 scheduling overrides (docs/design/34 §4 OV2). 0 keeps the transport
  // default. They change dispatch shape and batching only; the global sample
  // stream is unchanged, so the final image is the same at a fixed spp.
  // The benchmark harness sets these; production callers leave them at 0.
  int spp_per_pass = 0;
  int threadgroup_x = 0;
  int threadgroup_y = 0;
  // OV3 direct-light estimator (docs/design/34 §4 OV3):
  //   0 = BSDF-only (legacy gather; reference for the convergence gate)
  //   1 = NEE-only (no MIS-weighted BSDF gather of emitters/environment)
  //   2 = MIS (default; balance heuristic between NEE and the BSDF sample)
  // Non-diffuse lobes keep the gather at full weight because no valid BSDF
  // density is available for them yet.
  int direct_mode = 2;
  // Environment luminance-CDF importance sampling (docs/design/66 §6.2).
  // Off by default so the historical uniform-sphere estimator, RNG stream, and
  // golden images stay byte-identical. When on, environment NEE, the BSDF
  // gather's MIS weight, and the caustic map's environment photons all use the
  // same host-built CDF with the exact equirect solid-angle pdf. It is
  // unbiased at any strength; the win is lower sky/caustic variance.
  bool environment_is = false;
  // OV3.5 caustic photon map (docs/design/36). Off by default: the map adds a
  // light-subpath pass and changes pixels, so it is opt-in until a measured
  // default exists. `caustic_photons` is per map generation, not per pixel.
  int caustics = 0;
  int caustic_photons = 1048576;
  double caustic_radius_scale = 0.004;
  int caustic_max_bounces = 8;
  // LT2 voted photon focus (docs/design/58 §2). Off by default. The path
  // kernel votes for post-delta Lambert receivers the map still misses; the
  // photon kernel aims its parallel beams (sun/directional/environment only)
  // at sampled votes with probability min(`caustic_vote_strength`,
  // `caustic_vote_cap`). The cap is an expected-share gate, not a hard
  // per-batch counter. Flux normalization is unchanged: this redistributes
  // photons, it does not add light. The CPU oracle ignores votes, so enabling
  // it is a bounded GPU variance delta.
  double caustic_vote_strength = 0.0;
  double caustic_vote_cap = 0.25;
  // `debug` verb plumbing (M9): see DebugSample above. `debug_sample` empty is
  // the historical full-image path.
  int debug_x = 0;
  int debug_y = 0;
  DebugSampleFn debug_sample;
};

// `aov_out` is required when `opt.aov_mask` is non-zero. The buffers receive
// raw accumulation data and are resolved in place (normal normalize, depth and
// albedo divide, material first-sample categorical).
//
// `control`, when non-null, is polled between pixels. Cancellation aborts the
// render with err "render cancelled" (the output is then unspecified); a pause
// blocks at the next checkpoint. The live supervisor owns the gate.
bool render_core(const Scene& scene, RenderOptions opt, std::vector<float>* rgb_out,
                 RenderStats* stats, std::string* err,
                 AovBuffers* aov_out = nullptr,
                 RenderControl* control = nullptr);

// Display encoding shared by the CLI and the app view: linear HDR float RGB
// -> 8-bit sRGB-ish bytes (Phase 4 replaces this with the post tonemap stack).
void linear_to_srgb8(const float* linear, size_t count, unsigned char* out);

// TGA (24-bit uncompressed) writer — Phase 1 output target. The `_from_linear`
// variant applies the display encode above.
bool write_tga(const std::string& path, int w, int h, const unsigned char* rgb /* w*h*3 */,
               std::string* err);
bool write_tga_from_linear(const std::string& path, int w, int h,
                           const std::vector<float>& linear_rgb, std::string* err);

}  // namespace tetopath
