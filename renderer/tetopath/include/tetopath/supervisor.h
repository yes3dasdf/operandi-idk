// tetopath — render supervisor (Phase 5b).
//
// Owns the render lifecycle that used to live in the AppKit seam:
//
//   start / restart / pause / resume / stop
//
// The supervisor is portable C++: it clones the scene, chooses Metal or the
// CPU reference, runs one generation on a worker thread, applies the host post
// stack per published frame, and reports status through callbacks. Cocoa stays
// outside; the app only marshals callbacks to the main queue.
//
// Contract: docs/design/10-supervisor.md and docs/architecture/01 §2.2.
#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "tetopath/gpu.h"
#include "tetopath/live.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"

namespace tetopath {

struct PostSettings;

enum class SupervisorState {
  kIdle,       // no generation is running
  kRendering,  // a worker is dispatching samples
  kPaused,     // the worker is blocked at a checkpoint
  kDone,       // the last generation completed
  kFailed,     // the last generation failed (see `error`)
};

enum class SupervisorBackend {
  // Test-only selection policy: Metal when available, otherwise the CPU
  // reference. No app or CLI path selects it (docs/design/29 §0).
  kAuto,
  kMetal,  // require Metal; an unavailable device is an error (the default)
  kCpu,    // the CPU oracle: tests and the CLI's hidden --cpu flag only
};

struct SupervisorConfig {
  int spp = 64;
  std::string resolution = "320x240";
  // F3 internal film resolution (docs/design/34 §4.0i): 1 = historical output-
  // extent film, 2/4 = render the transport film at that multiple and box-
  // resolve down. Display/region/readback extents stay `resolution`.
  int film_scale = 1;
  // F4 output upsampler (docs/design/34 §4.0j). The display-stage upsampler:
  // the transport film stays at `resolution` and the display texture is
  // produced at `display_resolution` (empty = same as the film). `kNone`
  // preserves the historical extent and image byte for byte. `upsampler`
  // applies per publish; `upsample_on_completion` defers it to the terminal
  // frame, and `min_upsampler_samples` suppresses it below that sample floor.
  DisplayUpsampler upsampler = DisplayUpsampler::kNone;
  std::string display_resolution;
  bool upsample_on_completion = false;
  int min_upsampler_samples = 0;
  std::string base_dir;             // payload paths relative to this
  // TV0 volume frame selector: -1 uses the scene's `Volume.frame`, otherwise
  // it overrides that channel for this generation only (docs/design/69 §10).
  int frame_index = -1;
  SupervisorBackend backend = SupervisorBackend::kMetal;
  // Test-only: kAuto's fallback policy, ignored by kMetal/kCpu. The app and
  // CLI never select kAuto; supervisor_smoke exercises it deliberately
  // (the external reference archive (pinned-device-audit) §2).
  bool allow_cpu_fallback = false;
  bool start_paused = false;       // begin blocked at the first checkpoint
  unsigned aov_mask = 0;           // kAovBit* data passes; beauty is implicit
  // P4 motion guide: previous camera position for translation-only
  // reprojection. Ignored unless `motion` is in `aov_mask`.
  Vec3 previous_camera{0, 0, 0};
  bool has_previous_camera = false;
  // OV3.5 production caustic photon map (docs/design/36). Off by default.
  int caustics = 0;
  int caustic_photons = 1048576;
  double caustic_radius_scale = 0.004;
  int caustic_max_bounces = 8;
  // LT2 voted photon focus (docs/design/58 §2). Off by default; ignored by the
  // CPU oracle. The consumer aims with probability
  // min(`caustic_vote_strength`, `caustic_vote_cap`), so the cap is an
  // expected-share gate on the parallel-beam budget.
  double caustic_vote_strength = 0.0;
  double caustic_vote_cap = 0.25;
  // OV3 direct-light estimator: 0 = BSDF-only, 1 = NEE-only, 2 = MIS.
  int direct_mode = 2;
  // Environment luminance-CDF importance sampling (docs/design/66 §6.2).
  // Off for the historical uniform-sphere estimator; the live profiles turn
  // it on because it is unbiased and only reduces sky/caustic variance.
  bool environment_is = false;
  // Wall-clock minimum between display publishes. 0 = publish every transport
  // callback, which is the CLI/test behavior and preserves the historical
  // callback count. The app sets 30 ms (docs/design/23 §3.1/§3.3). The first
  // and last frames always publish.
  int publish_interval_ms = 0;
  // R3 display cadence floor (docs/design/23 §3.1, upgradesplan R3 item 4).
  // Intermediate publishes are suppressed until the film has at least this
  // many per-pixel samples. 0 disables the floor and preserves the historical
  // cadence. The first and last frames always publish, so the display is never
  // blank and the finished film always lands.
  int min_display_samples = 0;
  // When true, the film retained for snapshots and handed to the result
  // callback is the post stack's linear output (after the linear-light
  // layers, before exposure and the display encode), so a host draws it with
  // its own view transform. Off keeps the raw film. AOVs are unaffected.
  bool post_linear_film = false;
  std::string label;               // UI reason ("item#1", "manual", ...)
  uint64_t token = 0;              // opaque UI correlation token
  // Transient viewport camera; the supervisor forwards it to the transport.
  CameraOverride camera_override;
  // True when the camera change is transient viewport navigation rather than a
  // document camera edit (docs/design/59 §4.2). Classification only: both are
  // a camera-only restart and reuse the retained plan.
  bool navigation = false;
  // Retained engine plan identity (docs/design/57 LV1b). A non-zero key lets
  // the backend keep the translated plan, GPU buffers, and accumulator storage
  // alive across generations. `retain_plan` asks the backend to reuse a
  // matching state instead of rebuilding it; the camera is not part of the key.
  unsigned long long plan_key = 0;
  bool retain_plan = false;
  // LM3 domain keys (docs/design/59 §4.3). `plan_key` stays the all-or-nothing
  // verdict; these identify which GPU domain buffers may be rebound when the
  // combined key changed. 0 = unknown -> full rebuild. The camera is absent
  // from every key.
  unsigned long long geometry_key = 0;
  unsigned long long placement_key = 0;
  unsigned long long shading_key = 0;
  unsigned long long light_key = 0;
  // Only a classified shading- or light-only edit may reuse domains in LM3;
  // placement and geometry stay full until LM5.
  bool allow_partial_plan = false;
  // LM4 retained-film continuation. `continue_film` asks the backend to extend
  // the film retained under `plan_key` instead of resetting it. `sample_offset`
  // is the per-pixel sample count already in that film (a value >= `spp` is a
  // no-op request and falls back to a full generation); `spp` stays the total
  // target, not the delta. The backend verifies extent/AOV/adaptive/plan-key
  // identity and names the fallback when it cannot continue.
  bool continue_film = false;
  unsigned long long sample_offset = 0;
  // First global sample-stream index for a fresh generation (docs/design/29
  // §6.6). The sample at index `stream_offset + i` uses the same RNG seed as
  // global sample `i` at offset 0, so a frame clock sets this to
  // `frame * spp` and the stream key becomes `(frame_index, pixel, sample)`.
  // This is not the LM4 continuation offset above: it never extends a
  // retained film, and a continuation request is ignored when it is non-zero.
  // 0 preserves the historical first-frame stream.
  unsigned long long stream_offset = 0;
  // R5 staleness tokens (docs/design/59 §4.6). `generation` remains the
  // compatibility alias for `wipe_count`. A caller that owns a scene mutation
  // counter / engagement id / display order may pass it; 0 means the
  // supervisor derives the value from the generation (wipe/work) or from its
  // monotonic publish order (blend). A result whose tokens are older than the
  // committed status is dropped at delivery instead of being displayed.
  std::uint64_t wipe_count = 0;
  std::uint64_t work_id = 0;
  std::uint64_t blend_key = 0;
  // R5 region update. The supervisor renders the full transport frame for now
  // and limits the display update to this rect (feather is a publish-time
  // blend); the transport-side offset/size slice is the follow-up half.
  RenderRegion region;
  // LM4 session policy. The stop rule fires only after `preview_low_samples`
  // per-pixel samples and only when the publish-boundary frame delta is at or
  // below `convergence_target` percent. 0 disables the target. The low/high
  // pair is carried for the profile ladder; LM4 only consumes the low floor
  // and convergence target.
  int preview_low_samples = 0;
  int preview_high_samples = 0;
  double convergence_target = 0.0;
  // Denoiser pacing (the reference's `oc_minDenoiserSamples`,
  // `oc_maxDenoiserInterval`, `oc_denoiserOnce`). The denoise layer is the
  // most expensive post pass, and denoising every progressive publish
  // alternates raw and filtered output at low spp. While a generation runs:
  // publishes below `denoise_min_samples` carry the raw film through the
  // remaining layers, at most one denoise runs per `denoise_max_interval`
  // seconds, and `denoise_once` defers the denoise to the terminal publish.
  // The terminal publish always denoises, so a finished film is filtered.
  // 0 / 0 / false keep the historical every-publish behavior.
  int denoise_min_samples = 0;
  double denoise_max_interval = 0.0;
  bool denoise_once = false;
};

// Per-generation display gate (docs/design/23 §3.3). `due(samples, last)`
// returns true at most once per distinct sample count and no more often than
// the configured wall-clock interval. `min_samples` is an R3 cadence floor:
// intermediate publishes wait until the film reaches that sample count, while
// the first and last frames always publish. The first call always publishes;
// `last` forces the final frame. The gate is constructed per generation, so a
// stale engagement cannot leak its cursor into a new one.
class PublishGate {
 public:
  PublishGate(int interval_ms, unsigned generation, int min_samples = 0)
      : interval_ms_(interval_ms < 0 ? 0 : interval_ms),
        generation_(generation),
        min_samples_(min_samples < 0 ? 0 : min_samples) {}

  bool due(int samples, bool last) {
    if (published_ && samples == last_samples_) return false;
    const auto now = std::chrono::steady_clock::now();
    if (!published_ || last) {
      mark(samples, now);
      return true;
    }
    if (samples < min_samples_) return false;
    if (interval_ms_ == 0) {
      mark(samples, now);
      return true;
    }
    if (now - last_time_ >= std::chrono::milliseconds(interval_ms_)) {
      mark(samples, now);
      return true;
    }
    return false;
  }

  int last_samples() const { return published_ ? last_samples_ : -1; }
  unsigned generation() const { return generation_; }

 private:
  void mark(int samples, std::chrono::steady_clock::time_point now) {
    published_ = true;
    last_samples_ = samples;
    last_time_ = now;
  }

  int interval_ms_ = 0;
  unsigned generation_ = 0;
  int min_samples_ = 0;
  bool published_ = false;
  int last_samples_ = -1;
  std::chrono::steady_clock::time_point last_time_{};
};

struct SupervisorStatus {
  SupervisorState state = SupervisorState::kIdle;
  unsigned generation = 0;
  uint64_t token = 0;
  int pass = 0;
  int passes = 0;
  std::string backend;  // "", "metal", or "cpu"
  std::string label;
  std::string error;    // non-empty when state == kFailed
  std::string warning;  // kAuto fallback reason (test-only policy)
  std::string denoise;  // last post-denoise status ("off", "oidn ...")
  // Last PC4 fog status: "off", "identity (density 0)", "identity (depth
  // guide unavailable)", or "depth". A missing guide is named, never silent.
  std::string fog;
  // Environment sampling strategy for this generation: "luminance CDF" when
  // environment importance sampling is on, otherwise "uniform sphere". Named
  // so a live status strip never silently switches estimators (doc 66).
  std::string environment = "uniform sphere";
  // F4 display upsampler report. `upsampler` names the backend that produced
  // the last display frame ("none", "linear", "metalfx", or a named host
  // fallback); `display_width/height` is that frame's extent (the film extent
  // when no upsampling ran). Additive; the default path reports "none".
  std::string upsampler = "none";
  int display_width = 0;
  int display_height = 0;
  // F6 film/output split. `internal_width/height` and `film_scale` describe the
  // transport film (F3); `display_width/height` above describe the frame after
  // an optional F4 upsampler. They stay stable across a post-only republish
  // because the retained film does.
  int internal_width = 0;
  int internal_height = 0;
  int film_scale = 1;
  // True when this generation reused the previous scene clone instead of
  // cloning again (camera-only restarts, design/57 LV1). Observable so the
  // narrow-invalidation seam is testable rather than implied.
  bool scene_reused = false;
  // True when the backend reused the retained engine plan/GPU buffers instead
  // of rebuilding them (design/57 LV1b). Set when the generation finishes.
  bool plan_reused = false;
  // R5 staleness tokens (docs/design/59 §4.6). `generation` is the
  // compatibility alias for `wipe_count`; `work_id` names the engagement and
  // `blend_key` orders publishes when work is re-assigned. A publish whose
  // tokens are older than these is dropped at delivery.
  std::uint64_t wipe_count = 0;
  std::uint64_t work_id = 0;
  std::uint64_t blend_key = 0;
  // R5 region report: "full" or "blend". A `blend` publish replaced only
  // `region_*` in the displayed frame; the rest is the previous display.
  std::string region_scope = "full";
  int region_x = 0;
  int region_y = 0;
  int region_width = 0;
  int region_height = 0;
  // Delivery-side discard counter/reason (the observation's "skipping render
  // result … since its wipe count or blend key is outdated"). Incremented on
  // the worker when a superseded result reaches the publish boundary.
  std::uint64_t stale_dropped = 0;
  std::string stale_reason;
  RenderStats stats;    // filled on kDone; empty while running
};

// R5 delivery guard (docs/design/59 §4.6). A result is stale when a newer
// wipe count or work id has been committed, or when its blend key is older
// than the current display order. This is the named check the supervisor runs
// at the publish boundary; exposing it lets the gate pin the exact verdict
// without racing a worker. `reason` receives the observation-style name.
inline bool live_result_is_stale(std::uint64_t result_wipe,
                                 std::uint64_t result_work,
                                 std::uint64_t result_blend,
                                 std::uint64_t current_wipe,
                                 std::uint64_t current_work,
                                 std::uint64_t current_blend,
                                 std::string* reason = nullptr) {
  const char* why = nullptr;
  if (result_wipe != current_wipe) {
    why = "wipe count outdated";
  } else if (result_work != current_work) {
    why = "work id outdated";
  } else if (result_blend < current_blend) {
    why = "blend key outdated";
  }
  if (reason) *reason = why ? why : "";
  return why != nullptr;
}

// Final linear frame handed to the optional result callback. The pointers are
// valid only during the callback (like the display frame): consume or copy
// them synchronously. `aovs` is null unless the config requested data passes.
struct RenderResult {
  const float* linear = nullptr;
  int width = 0;
  int height = 0;
  const AovBuffers* aovs = nullptr;
  RenderStats stats;
  std::string backend;
};
using ResultFn = std::function<void(const RenderResult&)>;

// Callbacks run on the worker thread (frame/status) or on the caller of
// pause/resume/stop (status). The status is passed by value so an embedder can
// copy it into a block/task without capturing a dead reference. Callbacks must
// be cheap and must not call back into the supervisor; the app marshals them
// to the main queue.
class RenderSupervisor {
 public:
  using FrameFn = std::function<void(const unsigned char* display_rgb, int w,
                                     int h, SupervisorStatus status)>;
  using StatusFn = std::function<void(SupervisorStatus status)>;
  // OV6/R1: optional device display sink. Returning true accepts the snapshot
  // and suppresses the host `apply_post` for this publish; returning false
  // (or leaving the callback unset) keeps the historical host path. Called on
  // the worker thread before the frame callback.
  using GpuFrameFn =
      std::function<bool(const GpuDisplayFrame&, SupervisorStatus status)>;

  // `on_result` is optional. It runs once per successful generation, after the
  // final display frame is published and before `kDone`; failed or cancelled
  // generations never call it.
  RenderSupervisor(FrameFn on_frame, StatusFn on_status,
                   ResultFn on_result = ResultFn());
  ~RenderSupervisor();

  // Installs the optional device display sink. Call before `start`; the
  // supervisor copies the callback under its mutex at the start of each
  // generation, so a later change applies to the next generation.
  void set_gpu_frame_callback(GpuFrameFn on_gpu_frame);

  RenderSupervisor(const RenderSupervisor&) = delete;
  RenderSupervisor& operator=(const RenderSupervisor&) = delete;

  // Cancels any current generation, clones `scene`, and posts a new generation
  // to the persistent worker. Returns the new generation (0 only if a scene
  // clone failed).
  unsigned start(const Scene& scene, const SupervisorConfig& config);

  // Starts again from the last `start` scene/config. Returns 0 if no start has
  // happened yet.
  unsigned restart();

  // Camera-only restart (design/57 LV1): replaces the config (including
  // `camera_override`) but reuses the previous scene clone instead of cloning
  // again. The persistent worker keeps running and the backend resets the
  // accumulator; only the scene copy is skipped. Returns 0 if no scene has been
  // started.
  unsigned start_camera(const SupervisorConfig& config);

  // LM2 post-only republish (docs/design/59 §5). Re-applies the display stack
  // to the retained linear film without starting a transport generation.
  //
  // The caller must already know the edit is post-only (the classifier's
  // `plan == none` + `film == keep` decision). The supervisor checks the
  // remaining facts it owns: a finished generation, a retained film with the
  // requested extent, a matching plan key when both sides carry one, and
  // valid post settings. On success it publishes one new
  // display frame under the same generation and updates the retained scene and
  // config so the next restart classifies against the post-updated document.
  // Returns false when the fast path is not safe; the caller must then start a
  // normal generation.
  bool republish_post(const Scene& scene, const SupervisorConfig& config,
                      int width, int height);

  // Live post update (Phase 1 live sidecar). Applies `scene`'s display/post
  // settings at the next publish boundary while retaining the generation and
  // the film. Unlike `republish_post` this works while a generation is
  // running; it returns false when no generation is active (a finished film
  // should use the synchronous `republish_post` path) or when the post
  // settings are invalid. `blend_key` is the new display order and must be
  // greater than the current one so the delivery guard accepts the frame.
  bool update_post(const Scene& scene, const SupervisorConfig& config,
                   std::uint64_t blend_key);

  // F4: an asynchronous GPU sink encodes the display tail after the frame
  // callback returns, so it reports the backend that actually ran here. The
  // report is ignored when `generation` is no longer current. Updates the
  // committed status and the publish stats so a later `status()` poll does not
  // regress to the pre-encode "none".
  void report_display_backend(unsigned generation,
                              const GpuDisplayInfo& info, int width, int height);

  // Reversible gate. `pause` is a no-op unless a render is running; `resume`
  // is a no-op unless paused. Status callbacks report the transition.
  void pause();
  void resume();

  // Terminal: cancels the worker, joins it, and returns to kIdle when a
  // generation was active. Safe to call repeatedly.
  void stop();

  // Waits for the current generation to finish without cancelling; the
  // persistent worker thread stays alive. Does not resume a paused render, so
  // calling it while paused blocks until another thread resumes or stops.
  void wait();

  bool running() const;
  SupervisorStatus status() const;

  // Stops sampling at the next batch boundary but keeps the accumulated film
  // and reports kDone through the normal finish path. Unlike `stop()`, this
  // does not cancel or join the worker. Used by the live sidecar for a clean
  // end of the current session (snapshot and `stop`).
  void request_stop();

  // Replaces the scene clone used by the next `start_camera` without starting
  // a generation. A post-only edit keeps the film but must not be lost when a
  // later camera restart reuses the retained scene.
  void update_retained_scene(const Scene& scene);

  // Copies the current linear film for a snapshot. When the generation is
  // running, the copy is taken at the next publish boundary; when it has
  // finished (or was paused after a publish), the retained film is returned.
  // Returns false with `error` when no film exists or the generation changed.
  bool snapshot_film(unsigned generation, int timeout_ms,
                     std::vector<float>* linear, int* width, int* height,
                     std::string* error = nullptr);

 private:
  unsigned begin(std::shared_ptr<Scene> scene, const SupervisorConfig& config,
                 bool scene_reused);
  void worker_loop();
  void run(unsigned generation, const std::shared_ptr<Scene>& scene,
           const std::shared_ptr<RenderControl>& control,
           const SupervisorConfig& config, bool camera_restart,
           const LiveDecision& decision, bool have_decision,
           std::uint64_t wipe_count, std::uint64_t work_id,
           std::uint64_t blend_key);
  void update_progress(unsigned generation, int pass, int passes,
                       const std::string& backend);
  void finish(unsigned generation, const RenderStats& stats,
              const std::string& backend);
  void fail(unsigned generation, const std::string& error);
  // R5: apply the region/feather display blend and deliver one frame. Call
  // without holding mu_; the callback runs outside the lock. Returns false
  // when the delivery guard drops the frame as stale. `stats` (optional)
  // receives the token/region report and the delivered-publish count.
  bool deliver_display(const unsigned char* rgb, int w, int h,
                       const RenderRegion& region, SupervisorStatus status,
                       RenderStats* stats);
  // OV6/R1: full-frame device delivery. Region blends and host-only post
  // layers never reach this path. The callback runs outside `mu_`.
  bool deliver_gpu_display(const GpuDisplayFrame& frame,
                           SupervisorStatus status, RenderStats* stats);
  SupervisorStatus snapshot() const;

  FrameFn on_frame_;
  StatusFn on_status_;
  ResultFn on_result_;
  GpuFrameFn on_gpu_frame_;

  mutable std::mutex mu_;
  SupervisorStatus status_;
  std::shared_ptr<RenderControl> control_;
  std::shared_ptr<Scene> last_scene_;
  SupervisorConfig last_config_;
  unsigned generation_ = 0;
  // LV1b: one worker thread survives camera/content generations. `begin`
  // cancels the active control and posts a job; the worker finishes the
  // cancelled generation at its next checkpoint, then picks up the newest job.
  // Explicit `stop()` is the only operation that ends the thread.
  std::thread worker_;
  std::condition_variable job_cv_;
  std::condition_variable done_cv_;
  bool worker_stop_ = false;
  bool job_pending_ = false;
  unsigned job_generation_ = 0;
  // True when the job came from `start_camera` (docs/design/59 LM0 reports it
  // as `plan_scope = "camera"`). Carried with the job so a superseded
  // generation cannot read the next job's flag.
  bool job_camera_restart_ = false;
  // LM1 classifier output carried with the job. The supervisor's own
  // start/restart path still executes the full/camera generation; LM2's
  // post-only path is `republish_post` and the adapter decides when to call it.
  LiveDecision job_decision_;
  bool job_have_decision_ = false;
  std::shared_ptr<Scene> job_scene_;
  // LM1: the previous job's fingerprint and extent are the "before" side of
  // the classification. They are updated in `begin`, not `run`, so a
  // superseded generation cannot corrupt the next comparison.
  SceneFingerprint last_fingerprint_;
  bool have_last_fingerprint_ = false;
  LiveExtent last_extent_;
  // R5 staleness tokens carried with the job. The publish boundary compares
  // these against the committed status; a mismatch is dropped by name.
  std::uint64_t job_wipe_ = 0;
  std::uint64_t job_work_ = 0;
  std::uint64_t job_blend_ = 0;
  // Monotonic publish order when the caller does not supply a blend key.
  std::uint64_t blend_serial_ = 0;
  // R5 region blend: the previous *display* frame, retained only while a
  // sub-rect region is in use. A full-frame publish clears it (no extra copy
  // on the historical path); the first region request after a full frame
  // therefore publishes full and seeds the next blend.
  std::vector<unsigned char> last_display_;
  int last_display_width_ = 0;
  int last_display_height_ = 0;
  bool have_last_display_ = false;
  // LM2 retained linear film for post-only republish. The copy is the
  // transport output before the display stack, so a post edit can re-run only
  // `apply_post`. Cleared by `stop()` and replaced by every successful
  // generation; never read while a generation is running.
  std::vector<float> last_linear_;
  int last_linear_width_ = 0;
  int last_linear_height_ = 0;
  bool have_last_linear_ = false;
  unsigned last_linear_generation_ = 0;
  // Live post override (Phase 1 live sidecar). Installed by `update_post` and
  // consumed by the running generation at its next publish boundary. Cleared
  // by `begin`, `stop` and a successful `republish_post`.
  std::shared_ptr<const PostSettings> live_post_;
  std::uint64_t live_post_blend_ = 0;
  // Denoise guides resolved alongside the retained film, so a post-only
  // republish (LM2) can run `method=atrous` with the same guide planes the
  // final generation saw. Empty when no guided filter ran.
  AovBuffers last_guides_;
  bool have_last_guides_ = false;
  std::chrono::steady_clock::time_point last_linear_time_{};
  std::shared_ptr<RenderControl> job_control_;
  SupervisorConfig job_config_;
  // On-demand linear-film snapshot (Phase 1 live sidecar). The worker copies
  // the film at the next publish boundary only when a request is pending, so
  // the historical path stays copy-free.
  std::condition_variable snapshot_cv_;
  bool snapshot_requested_ = false;
  bool snapshot_ready_ = false;
  unsigned snapshot_generation_ = 0;
  std::vector<float> snapshot_linear_;
  int snapshot_width_ = 0;
  int snapshot_height_ = 0;
};

}  // namespace tetopath

// ---------------------------------------------------------------------------
// C-compatible API for Blender integration (via ctypes / Cython / FFI).
// These functions are exported with C linkage and opaque handles.
// ---------------------------------------------------------------------------

#ifdef __cplusplus
extern "C" {
#endif

// Opaque handle for a progressive render session.
typedef struct TetopathProgressiveSession* TetopathProgressiveSessionHandle;

// Configuration for Blender progressive rendering.
// All values are copied; strings must be null-terminated.
typedef struct {
  int target_spp;
  int start_spp;
  int width;
  int height;
  const char* base_dir;              // MeshRef/image paths relative to this (optional)
  int backend;                       // 0=Auto, 1=Metal, 2=CPU
  bool allow_cpu_fallback;
  unsigned aov_mask;
  int publish_interval_ms;           // 0 = every batch, >0 = wall-clock ms
  uint64_t token;                    // UI correlation token
  const char* label;                 // UI reason ("item#1", "manual", ...)
  
  // Optional AOVs to request (bitmask matching RenderOptions::aov_mask)
  // Beauty is always included.
} TetopathProgressiveConfig;

// Callback signatures (run on worker thread).
// `user_data` is the opaque pointer passed to tetopath_progressive_start.
// 
// Display frame (tonemapped, 8-bit sRGB): w*h*3 bytes, valid only during callback.
typedef void (*TetopathProgressiveFrameFn)(
    void* user_data,
    const unsigned char* display_rgb,
    int w, int h,
    int completed_spp, int target_spp,
    const float* stats  // 8 floats: [spp, time, wait_ms, publish_ms, mem_mb, peak_mb, publishes, backend_id]
);

// Denoise is a post layer (docs/design/37): add a `Denoise` item to the scene
// and the published display frame is filtered after the render. There is no
// separate denoised callback; the raw film and AOVs are unchanged.

// Status callback (run on worker thread or control caller thread).
// `status` is a pointer to a struct with fields:
//   int state;           // 0=Idle, 1=Rendering, 2=Paused, 3=Done, 4=Failed
//   unsigned generation;
//   uint64_t token;
//   int pass, passes;
//   const char* backend; // "metal", "cpu", or ""
//   const char* label;
//   const char* error;   // non-empty if state==Failed
//   const char* warning; // fallback reason
//   float stats[8];      // same as above
typedef void (*TetopathProgressiveStatusFn)(
    void* user_data,
    const void* status
);

// Result callback (run once per successful generation, after final display frame).
// `linear` is w*h*3 floats (linear HDR). `aovs` is null unless aov_mask requested data.
// `stats` is 8 floats as above. `backend` is "metal" or "cpu".
// Pointers valid only during callback.
typedef void (*TetopathProgressiveResultFn)(
    void* user_data,
    const float* linear, int w, int h,
    const float* stats, const char* backend,
    const void* aovs  // opaque, currently unused
);

// Start a new progressive render session.
// Returns session handle, or NULL on failure (scene clone failed).
// The scene pointer is borrowed; the supervisor clones it internally.
// Callbacks are invoked on the worker thread; they must be fast and not
// call back into the supervisor.
TetopathProgressiveSessionHandle tetopath_progressive_start(
    const void* scene,               // const Scene*
    const TetopathProgressiveConfig* config,
    void* user_data,
    TetopathProgressiveFrameFn on_frame,
    TetopathProgressiveStatusFn on_status,
    TetopathProgressiveResultFn on_result
);

// Restart the session with the last scene/config.
// Returns new generation, or 0 if no previous start.
unsigned int tetopath_progressive_restart(TetopathProgressiveSessionHandle handle);

// Pause the current generation (reversible).
void tetopath_progressive_pause(TetopathProgressiveSessionHandle handle);

// Resume a paused generation.
void tetopath_progressive_resume(TetopathProgressiveSessionHandle handle);

// Stop and join the worker. Terminal operation.
void tetopath_progressive_stop(TetopathProgressiveSessionHandle handle);

// Wait for completion without cancelling. Does not resume if paused.
void tetopath_progressive_wait(TetopathProgressiveSessionHandle handle);

// Query current status. Returns 0 if not running, 1 if running.
int tetopath_progressive_running(TetopathProgressiveSessionHandle handle);

// Free the session handle (must call stop first).
void tetopath_progressive_free(TetopathProgressiveSessionHandle handle);

#ifdef __cplusplus
}
#endif
