#include "tetopath/supervisor.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/denoise.h"
#include "tetopath/denoise_film.h"
#include "tetopath/gpu.h"
#include "tetopath/film_layout.h"
#include "tetopath/log.h"
#include "tetopath/post.h"

namespace tetopath {

namespace {

// R5 region update (docs/design/59 §4.6). Clamp a requested region to the
// frame and decide whether it is actually a partial update. Returns false when
// the request is (or normalizes to) the full frame: full extent, an empty
// rect, or a rect that covers the whole extent. A true result fills `out` with
// a non-negative origin, a positive extent, and a feather clamped to [0, 0.5].
bool normalize_region(const RenderRegion& in, int w, int h, RenderRegion* out) {
  if (!out || w <= 0 || h <= 0) return false;
  if (in.full_extent()) return false;
  const int width = in.width > 0 ? in.width : w;
  const int height = in.height > 0 ? in.height : h;
  const int x0 = std::max(0, std::min(in.x, w));
  const int y0 = std::max(0, std::min(in.y, h));
  const int x1 = std::max(x0, std::min(w, in.x + width));
  const int y1 = std::max(y0, std::min(h, in.y + height));
  if (x1 <= x0 || y1 <= y0) return false;
  if (x0 == 0 && y0 == 0 && x1 == w && y1 == h) return false;
  out->x = x0;
  out->y = y0;
  out->width = x1 - x0;
  out->height = y1 - y0;
  out->feather = std::max(0.0f, std::min(in.feather, 0.5f));
  return true;
}

// F5 AOV-shaped denoise channels (docs/design/37 §6). Fill the display-stage
// guide view from the generation's resolved AOV set in the same channel order
// the denoiser uploads (`denoise_film.h`). Beauty is the filtered plane, so it
// is not a guide; every present AOV slot is. `aov:normal`/`aov:albedo` are the
// OIDN RT feature pair, depth/material are à-trous-only edge signals, and the
// host-derived variance plane follows the same AOV mask.
void fill_denoise_guides(const AovBuffers& aovs, AtrousGuides* guides) {
  if (!guides) return;
  guides->width = aovs.width;
  guides->height = aovs.height;
  const FilmLayout layout =
      compute_film_layout(aovs.width, aovs.height, aovs.mask);
  const DenoiseFilmPlan plan = compute_denoise_film_plan(layout);
  for (int i = 0; i < plan.count; ++i) {
    const DenoiseFilmChannel& channel = plan.channels[i];
    if (channel.role == DenoiseChannelRole::kBeauty) continue;
    if (std::strcmp(channel.slot, "aov:normal") == 0) {
      guides->normal = aovs.normal.data();
    } else if (std::strcmp(channel.slot, "aov:depth") == 0) {
      guides->depth = aovs.depth.data();
    } else if (std::strcmp(channel.slot, "aov:material") == 0) {
      guides->material = aovs.material.data();
    } else if (std::strcmp(channel.slot, "aov:albedo") == 0) {
      guides->albedo = aovs.albedo.data();
    }
  }
  // `noise` is not a film slot (it is derived from the adaptive estimator),
  // but it is the variance guide when the request included it.
  if (aovs.wants(kAovNoise)) guides->variance = aovs.noise.data();
  // PC7: `position` is host-resolved from the depth plane, so it is not a film
  // slot either. Fog height falloff consumes its world Y.
  if (aovs.wants(kAovPosition)) guides->position = aovs.position.data();
}

// F4 display upsampler decision. Returns true when this publish should produce
// a display frame larger than the film, and fills the output extent. `kNone`
// and an identity extent keep the historical path. `upsample_on_completion`
// limits the upsampler to the terminal publish; `min_upsampler_samples` is an
// independent quality floor, so a terminal publish below the floor still shows
// film resolution. A display extent smaller than the film is not an upsampler
// request and stays on the identity path.
bool display_upscale_now(const SupervisorConfig& config, int film_w, int film_h,
                         int display_w, int display_h, int samples, bool last,
                         int* out_w, int* out_h) {
  if (!out_w || !out_h) return false;
  *out_w = film_w;
  *out_h = film_h;
  if (config.upsampler == DisplayUpsampler::kNone) return false;
  if (display_w <= 0 || display_h <= 0) return false;
  if (display_w == film_w && display_h == film_h) return false;
  if (display_w < film_w || display_h < film_h) return false;
  if (config.upsample_on_completion && !last) return false;
  if (samples < std::max(0, config.min_upsampler_samples)) return false;
  *out_w = display_w;
  *out_h = display_h;
  return true;
}

// Human-readable backend token for the report, including a named fallback.
std::string upsampler_report(int effective, bool upsampled,
                             const std::string& fallback) {
  if (!upsampled) return "none";
  std::string name = display_upsampler_name(effective);
  if (!fallback.empty()) {
    name += " (";
    name += fallback;
    name += ")";
  }
  return name;
}

// Compose `src` over `prev` inside `region`. Pixels outside the region keep
// `prev`; inside, a smoothstep ramp of width `feather * short_edge` blends from
// `prev` at the edge to `src` in the interior. Feather 0 is a hard edge.
void blend_region_display(const unsigned char* src, const unsigned char* prev,
                          int w, int h, const RenderRegion& region,
                          unsigned char* out) {
  const size_t bytes = size_t(w) * size_t(h) * 3;
  std::memcpy(out, prev, bytes);
  const int x0 = region.x;
  const int y0 = region.y;
  const int x1 = x0 + region.width;
  const int y1 = y0 + region.height;
  const int short_edge = std::min(region.width, region.height);
  const int band = static_cast<int>(region.feather * short_edge + 0.5f);
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      float weight = 1.0f;
      if (band > 0) {
        const int d = std::min(std::min(x - x0, x1 - 1 - x),
                               std::min(y - y0, y1 - 1 - y));
        const float t =
            std::max(0.0f, std::min(1.0f, float(d) / float(band)));
        weight = t * t * (3.0f - 2.0f * t);
      }
      if (weight <= 0.0f) continue;  // `out` already holds `prev`
      const size_t p = (size_t(y) * size_t(w) + size_t(x)) * 3;
      if (weight >= 1.0f) {
        out[p] = src[p];
        out[p + 1] = src[p + 1];
        out[p + 2] = src[p + 2];
      } else {
        for (int c = 0; c < 3; ++c) {
          const float a = float(src[p + c]);
          const float b = float(prev[p + c]);
          out[p + c] = static_cast<unsigned char>(
              a * weight + b * (1.0f - weight) + 0.5f);
        }
      }
    }
  }
}

// PF1/PF4–PF8 display handoff eligibility. The device command buffer owns the
// kernel-settings tail (exposure + display transform + dither + quantize)
// and, since PF6/PF8, the energy family (bloom/lens flare/glare), chromatic
// aberration (uniform or procedural-texture mask) and Vignette. Denoise,
// hot-pixel repair, clamp, Warp RGB, and the PC1/PC2/PC3/PC4 host-only layers
// (Blur, Sharpen, WhiteBalance, Curve, Lut, Fog) stay on `apply_post`, so any
// of those keeps the historical path and therefore identical pixels. Warp RGB
// joined the host-only list with PFX-3 but was missing here, so a warp-on
// generation handed to the device tail silently lost the layer.
bool gpu_display_eligible(const PostSettings& post) {
  // PC5: the device `display_film` tail only knows indices 0/1/2 (Linear,
  // sRGB, ACES). The new host transforms must never be handed to it —
  // `display_transform_index` would otherwise silently fall back to sRGB.
  const bool device_display = post.display == "Linear" ||
                              post.display == "sRGB" ||
                              post.display == "ACES";
  return device_display && !post.denoise && !post.hot_pixels && !post.clamp &&
         !post.warp_rgb && !post.blur && !post.sharpen && !post.white_balance &&
         !post.curve && !post.lut && !post.fog;
}

// `build_post_settings` canonicalizes the display name, so the fallback branch
// is the documented sRGB default rather than an unvalidated value.
int display_transform_index(const std::string& display) {
  if (display == "Linear") return 0;
  if (display == "ACES") return 2;
  return 1;
}

}  // namespace

RenderSupervisor::RenderSupervisor(FrameFn on_frame, StatusFn on_status,
                                   ResultFn on_result)
    : on_frame_(std::move(on_frame)),
      on_status_(std::move(on_status)),
      on_result_(std::move(on_result)) {}

RenderSupervisor::~RenderSupervisor() { stop(); }

void RenderSupervisor::set_gpu_frame_callback(GpuFrameFn on_gpu_frame) {
  std::lock_guard<std::mutex> lock(mu_);
  on_gpu_frame_ = std::move(on_gpu_frame);
}

SupervisorStatus RenderSupervisor::snapshot() const {
  std::lock_guard<std::mutex> lock(mu_);
  return status_;
}

unsigned RenderSupervisor::start(const Scene& scene,
                                 const SupervisorConfig& config) {
  auto clone = std::make_shared<Scene>(clone_scene(scene));
  return begin(std::move(clone), config, false);
}

unsigned RenderSupervisor::start_camera(const SupervisorConfig& config) {
  std::shared_ptr<Scene> scene;
  {
    std::lock_guard<std::mutex> lock(mu_);
    scene = last_scene_;
  }
  if (!scene) return 0;
  return begin(std::move(scene), config, true);
}

unsigned RenderSupervisor::begin(std::shared_ptr<Scene> scene,
                                 const SupervisorConfig& config,
                                 bool scene_reused) {
  auto control = std::make_shared<RenderControl>();
  if (config.start_paused) control->pause();

  // LM1/LM2: classify this job against the previous one before moving the
  // scene into the mailbox. The camera-only path reuses the same scene, so its
  // document fold is identical; `camera_only` tells the classifier that the
  // view camera changed. This decision is reported by `finalize_stats`; the
  // adapter runs the same classifier earlier to decide whether to call
  // `republish_post` instead of `start`.
  const SceneFingerprint after = fingerprint_scene(*scene);
  LiveExtent after_extent;
  parse_resolution(config.resolution, &after_extent.width, &after_extent.height);

  unsigned generation = 0;
  SupervisorStatus initial;
  LiveDecision decision;
  bool have_decision = false;
  bool spawn_worker = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (have_last_fingerprint_) {
      LiveOptions options;
      options.camera_only = scene_reused;
      options.navigation = scene_reused && config.navigation;
      options.before_extent = last_extent_;
      options.after_extent = after_extent;
      decision = classify_live_update(last_fingerprint_, after, options);
      have_decision = true;
    }
    last_fingerprint_ = after;
    have_last_fingerprint_ = true;
    last_extent_ = after_extent;

    // LV1b: keep the worker thread alive across generations. Cancelling the
    // active control makes the running generation return at its next
    // checkpoint; the worker then takes this job. Only `stop()` joins.
    if (control_) control_->cancel();
    generation = ++generation_;
    // R5: resolve the token triple. `generation` stays the compatibility alias
    // for `wipe_count`; a caller-supplied value wins. The blend key defaults to
    // a monotonic supervisor serial so it orders publishes even when the caller
    // does not own a display clock.
    const std::uint64_t wipe =
        config.wipe_count != 0 ? config.wipe_count : generation;
    const std::uint64_t work =
        config.work_id != 0 ? config.work_id : generation;
    std::uint64_t blend = config.blend_key;
    if (blend != 0) {
      blend_serial_ = std::max(blend_serial_, blend);
    } else {
      blend = ++blend_serial_;
    }
    job_wipe_ = wipe;
    job_work_ = work;
    job_blend_ = blend;
    last_scene_ = scene;
    last_config_ = config;
    control_ = control;
    job_scene_ = std::move(scene);
    job_config_ = config;
    job_control_ = control;
    job_generation_ = generation;
    job_camera_restart_ = scene_reused;
    job_decision_ = decision;
    job_have_decision_ = have_decision;
    // Publish the job only after the initial status callback, so a fast render
    // cannot report kDone before the caller has seen kRendering.
    job_pending_ = false;
    worker_stop_ = false;
    initial.state = config.start_paused ? SupervisorState::kPaused
                                        : SupervisorState::kRendering;
    initial.generation = generation;
    initial.token = config.token;
    initial.passes = config.spp;
    initial.label = config.label;
    initial.environment = config.environment_is ? "luminance CDF" : "uniform sphere";
    initial.scene_reused = scene_reused;
    // Phase 9: expose the classifier immediately, not only after the
    // generation finalizes. The live status strip can then name the running
    // domain while samples are still accumulating.
    if (have_decision) {
      initial.stats.update_bits = static_cast<unsigned>(decision.bits);
      if (decision.full_reason) {
        initial.stats.full_update_reason = decision.full_reason;
      }
    }
    initial.wipe_count = wipe;
    initial.work_id = work;
    initial.blend_key = blend;
    // The delivery-drop counter is cumulative across generations; the reason
    // names the last stale result.
    initial.stale_dropped = status_.stale_dropped;
    initial.stale_reason = status_.stale_reason;
    status_ = initial;
    // A new engagement invalidates any pending snapshot copy. Waiters wake and
    // see the generation mismatch instead of blocking until timeout.
    snapshot_requested_ = false;
    snapshot_ready_ = false;
    snapshot_generation_ = generation;
    snapshot_cv_.notify_all();
    // The post override belongs to the superseded generation; the new job
    // carries the scene/config that describe the current display settings.
    live_post_.reset();
    live_post_blend_ = 0;
    spawn_worker = !worker_.joinable();
  }
  if (on_status_) on_status_(initial);
  {
    std::lock_guard<std::mutex> lock(mu_);
    job_pending_ = true;
    if (spawn_worker && !worker_.joinable())
      worker_ = std::thread([this] { worker_loop(); });
  }
  job_cv_.notify_all();
  return generation;
}

void RenderSupervisor::worker_loop() {
  for (;;) {
    std::shared_ptr<Scene> scene;
    std::shared_ptr<RenderControl> control;
    SupervisorConfig config;
    unsigned generation = 0;
    bool camera_restart = false;
    LiveDecision decision;
    bool have_decision = false;
    std::uint64_t wipe = 0, work = 0, blend = 0;
    {
      std::unique_lock<std::mutex> lock(mu_);
      job_cv_.wait(lock, [this] { return worker_stop_ || job_pending_; });
      if (worker_stop_) break;
      scene = job_scene_;
      control = job_control_;
      config = job_config_;
      generation = job_generation_;
      camera_restart = job_camera_restart_;
      decision = job_decision_;
      have_decision = job_have_decision_;
      wipe = job_wipe_;
      work = job_work_;
      blend = job_blend_;
      job_pending_ = false;
    }
    run(generation, scene, control, config, camera_restart, decision,
        have_decision, wipe, work, blend);
    {
      std::lock_guard<std::mutex> lock(mu_);
      // A newer job already superseded this generation; its owner is waiting
      // for that one, not for this one.
      if (!job_pending_) done_cv_.notify_all();
    }
  }
  // Wake a waiter blocked in wait() when the thread is being torn down.
  std::lock_guard<std::mutex> lock(mu_);
  done_cv_.notify_all();
}

bool RenderSupervisor::republish_post(const Scene& scene,
                                      const SupervisorConfig& config,
                                      int width, int height) {
  std::vector<float> film;
  AovBuffers retained_guides;
  bool have_retained_guides = false;
  unsigned generation = 0;
  int retained_samples = 0;
  std::uint64_t wipe = 0, work = 0, blend = 0;
  {
    std::lock_guard<std::mutex> lock(mu_);
    // A post-only republish is display work over a *finished* film. While a
    // generation is running the retained copy belongs to the previous
    // engagement, so the caller must take the full restart path instead.
    if (status_.state != SupervisorState::kDone) return false;
    if (!have_last_linear_ || width <= 0 || height <= 0) return false;
    if (last_linear_width_ != width || last_linear_height_ != height)
      return false;
    if (last_linear_.size() != size_t(width) * size_t(height) * 3) return false;
    // The retained film is only valid for the plan it was rendered with. The
    // adapter already guards this with the same key; refuse a mismatched
    // direct call rather than silently reusing the wrong film.
    if (last_config_.plan_key != 0 && config.plan_key != 0 &&
        last_config_.plan_key != config.plan_key) {
      return false;
    }
    // R5: a post-only request carries its own tokens when the caller supplies
    // them; otherwise it inherits the committed engagement. A request older
    // than the committed status is dropped here, before any display work, and
    // named in the status.
    wipe = config.wipe_count != 0 ? config.wipe_count : status_.wipe_count;
    work = config.work_id != 0 ? config.work_id : status_.work_id;
    blend = config.blend_key != 0 ? config.blend_key : status_.blend_key;
    std::string stale_reason;
    if (live_result_is_stale(wipe, work, blend, status_.wipe_count,
                             status_.work_id, status_.blend_key,
                             &stale_reason)) {
      ++status_.stale_dropped;
      status_.stale_reason = stale_reason;
      return false;
    }
    // Keep the default blend serial above any caller-supplied order, so the
    // next generation without a blend key still sorts after this publish.
    blend_serial_ = std::max(blend_serial_, blend);
    film = last_linear_;
    if (have_last_guides_ && last_guides_.width == width &&
        last_guides_.height == height) {
      retained_guides = last_guides_;
      have_retained_guides = true;
    }
    generation = status_.generation;
    // The retained film's authored budget is the sample count the quality
    // floor sees; a finished film below `min_upsampler_samples` stays at film
    // resolution just like a live publish would.
    retained_samples = status_.stats.spp;
  }

  PostSettings post;
  std::string post_err;
  if (!build_post_settings(scene, &post, &post_err)) return false;

  // F4: a post-only republish is display work over a finished film, so the
  // upsampler is treated as terminal here. The retained film itself is never
  // resampled; only the display copy is.
  int display_w = 0;
  int display_h = 0;
  if (!config.display_resolution.empty() &&
      !parse_resolution(config.display_resolution, &display_w, &display_h)) {
    return false;
  }
  int out_w = width;
  int out_h = height;
  // A region publish addresses film-extent coordinates; keep it on the
  // identity path so the region never has to be rescaled.
  bool upscaled =
      config.region.full_extent() &&
      display_upscale_now(config, width, height, display_w, display_h,
                          retained_samples, /*last=*/true, &out_w, &out_h);
  // PC4/PC7: a fogged republish stays at film extent for the same reason as a
  // live publish — its depth and position guides are film-extent.
  const bool want_fog_depth = post_requires_depth(post);
  const bool want_fog_position = post_requires_position(post);
  if (upscaled && want_fog_depth) {
    upscaled = false;
    out_w = width;
    out_h = height;
  }

  PostWorkspace workspace;
  AtrousGuides republish_guides;
  const AtrousGuides* guides = nullptr;
  // Both guided backends read the retained planes here: à-trous consumes all
  // of them, OIDN takes the albedo/normal pair, and PC4 fog needs depth. The
  // retained set is only present when the generation resolved guide AOVs, so
  // this check is enough to distinguish a guided republish from a plain one.
  if (!upscaled &&
      ((post.denoise && post.denoise_guides != "off") || want_fog_depth) &&
      have_retained_guides) {
    fill_denoise_guides(retained_guides, &republish_guides);
    const bool any_guide =
        republish_guides.normal || republish_guides.depth ||
        republish_guides.material || republish_guides.albedo ||
        republish_guides.variance || republish_guides.position;
    // Fog cannot run without depth; height falloff also needs position.
    // Denoise keeps its any-subset behavior.
    const bool fog_ready =
        want_fog_position
            ? (republish_guides.depth != nullptr &&
               republish_guides.position != nullptr)
            : republish_guides.depth != nullptr;
    if (want_fog_depth ? fog_ready : any_guide) guides = &republish_guides;
  }
  std::vector<float> upscaled_linear;
  std::vector<unsigned char> display(size_t(out_w) * size_t(out_h) * 3);
  const auto t_post = std::chrono::steady_clock::now();
  if (upscaled) {
    upscaled_linear.resize(size_t(out_w) * size_t(out_h) * 3);
    resize_bilinear_rgb(film.data(), width, height, upscaled_linear.data(),
                        out_w, out_h);
    apply_post(upscaled_linear.data(), out_w, out_h, post, guides,
               display.data(), &workspace);
  } else {
    apply_post(film.data(), width, height, post, guides, display.data(),
               &workspace);
  }
  const double post_seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t_post)
          .count();

  // The retained document/config must describe the post settings that were
  // just applied, so the next camera or content restart does not re-apply an
  // older exposure and so the classifier's "before" side is current.
  auto updated_scene = std::make_shared<Scene>(clone_scene(scene));
  const SceneFingerprint updated_fingerprint = fingerprint_scene(scene);

  SupervisorStatus published;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (status_.generation != generation || status_.state != SupervisorState::kDone)
      return false;
    last_scene_ = std::move(updated_scene);
    last_config_ = config;
    last_fingerprint_ = updated_fingerprint;
    have_last_fingerprint_ = true;
    // The retained frame now carries these display settings; a pending live
    // override is superseded by the republish.
    live_post_.reset();
    live_post_blend_ = 0;

    // Update in place: RenderStats carries the per-pixel sample map, so a
    // local copy would duplicate it twice per republish.
    RenderStats& stats = status_.stats;
    stats.publish_seconds += post_seconds;
    stats.post_seconds = post_seconds;
    stats.plan_scope = "none";
    stats.film_scope = "keep";
    stats.film_reused = true;
    stats.film_age_ms =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - last_linear_time_)
            .count();
    stats.update_bits = static_cast<unsigned>(LiveBit::kPost);
    stats.full_update_reason.clear();
    // A post-only publish is not pointer-driven transport; the retained film
    // was produced by the previous (non-mouse or settled) generation.
    stats.mouse_updates = 0;
    stats.non_mouse_samples = stats.spp;
    // A validated republish may advance the display order; wipe/work are equal
    // by construction. Commit the request's triple so the delivery guard sees
    // this frame as current.
    status_.wipe_count = wipe;
    status_.work_id = work;
    status_.blend_key = blend;
    status_.plan_reused = true;  // the retained plan is still the render plan
    status_.denoise = workspace.denoise_status;
    status_.fog = workspace.fog_status;
    status_.upsampler = upscaled ? "linear (host)" : "none";
    status_.display_width = out_w;
    status_.display_height = out_h;
    published = status_;
  }
  published.denoise = workspace.denoise_status;
  published.fog = workspace.fog_status;
  published.upsampler = upscaled ? "linear (host)" : "none";
  published.display_width = out_w;
  published.display_height = out_h;
  const std::string upsampler_token = published.upsampler;
  bool delivered = deliver_display(display.data(), out_w, out_h, config.region,
                                   std::move(published), &status_.stats);
  if (delivered) {
    std::lock_guard<std::mutex> lock(mu_);
    if (status_.generation == generation) {
      status_.stats.upsampler = upsampler_token;
      status_.stats.display_width = out_w;
      status_.stats.display_height = out_h;
      if (upscaled) ++status_.stats.upsampled_frames;
    }
  }
  return delivered;
}

bool RenderSupervisor::update_post(const Scene& scene,
                                   const SupervisorConfig& config,
                                   std::uint64_t blend_key) {
  PostSettings post;
  std::string post_err;
  if (!build_post_settings(scene, &post, &post_err)) return false;
  auto clone = std::make_shared<Scene>(clone_scene(scene));
  const SceneFingerprint fingerprint = fingerprint_scene(scene);

  std::lock_guard<std::mutex> lock(mu_);
  // A finished film takes the synchronous `republish_post` path, which also
  // emits the replacement frame. A running or paused generation consumes the
  // override at its next publish boundary.
  if (status_.state != SupervisorState::kRendering &&
      status_.state != SupervisorState::kPaused)
    return false;
  if (status_.generation == 0) return false;
  last_scene_ = std::move(clone);
  last_config_ = config;
  last_fingerprint_ = fingerprint;
  have_last_fingerprint_ = true;
  live_post_ = std::make_shared<const PostSettings>(std::move(post));
  live_post_blend_ = blend_key != 0 ? blend_key : ++blend_serial_;
  return true;
}

void RenderSupervisor::report_display_backend(unsigned generation,
                                              const GpuDisplayInfo& info,
                                              int width, int height) {
  if (generation == 0 || width <= 0 || height <= 0) return;
  const std::string name =
      upsampler_report(info.upsampler, info.upsampled, info.fallback);
  std::lock_guard<std::mutex> lock(mu_);
  if (status_.generation != generation) return;
  status_.upsampler = name;
  status_.display_width = width;
  status_.display_height = height;
  status_.stats.upsampler = name;
  status_.stats.display_width = width;
  status_.stats.display_height = height;
  // The sink reports once per encoded frame. The synchronous path in
  // `deliver_gpu_display` cannot count an async frame because `info` is not
  // filled yet, so this is the only increment for the shell's frame.
  if (info.upsampled) ++status_.stats.upsampled_frames;
}

unsigned RenderSupervisor::restart() {
  std::shared_ptr<Scene> scene;
  SupervisorConfig config;
  {
    std::lock_guard<std::mutex> lock(mu_);
    scene = last_scene_;
    config = last_config_;
  }
  if (!scene) return 0;
  return start(*scene, config);
}

void RenderSupervisor::pause() {
  std::shared_ptr<RenderControl> control;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!control_ || status_.state == SupervisorState::kPaused) return;
    if (status_.state != SupervisorState::kRendering) return;
    control = control_;
    control->pause();
    status_.state = SupervisorState::kPaused;
    snapshot_cv_.notify_all();
  }
  if (on_status_) on_status_(snapshot());
}

void RenderSupervisor::resume() {
  std::shared_ptr<RenderControl> control;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!control_ || status_.state != SupervisorState::kPaused) return;
    control = control_;
    control->resume();
    status_.state = SupervisorState::kRendering;
  }
  if (on_status_) on_status_(snapshot());
}

void RenderSupervisor::stop() {
  std::shared_ptr<RenderControl> control;
  bool active = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    control = control_;
    active = status_.state == SupervisorState::kRendering ||
             status_.state == SupervisorState::kPaused;
    worker_stop_ = true;
    job_pending_ = false;
  }
  if (control) control->cancel();
  job_cv_.notify_all();
  if (worker_.joinable()) worker_.join();

  {
    std::lock_guard<std::mutex> lock(mu_);
    control_.reset();
    job_scene_.reset();
    job_control_.reset();
    // LM2: a stopped supervisor has no retained film to republish. Dropping it
    // here also releases the largest buffer the supervisor owns.
    last_linear_.clear();
    last_linear_.shrink_to_fit();
    last_linear_width_ = 0;
    last_linear_height_ = 0;
    have_last_linear_ = false;
    last_linear_generation_ = 0;
    last_guides_.clear();
    have_last_guides_ = false;
    // On-demand snapshot copies belong to the stopped engagement.
    snapshot_requested_ = false;
    snapshot_ready_ = false;
    snapshot_linear_.clear();
    snapshot_linear_.shrink_to_fit();
    snapshot_width_ = 0;
    snapshot_height_ = 0;
    snapshot_cv_.notify_all();
    live_post_.reset();
    live_post_blend_ = 0;
    // R5: the display blend state belongs to the stopped engagement too.
    last_display_.clear();
    last_display_.shrink_to_fit();
    last_display_width_ = 0;
    last_display_height_ = 0;
    have_last_display_ = false;
    job_pending_ = false;
    worker_stop_ = false;
    if (active) {
      status_.state = SupervisorState::kIdle;
      status_.pass = 0;
      status_.passes = 0;
      status_.backend.clear();
      status_.error.clear();
      status_.warning.clear();
      status_.plan_reused = false;
      status_.internal_width = 0;
      status_.internal_height = 0;
      status_.film_scale = 1;
      status_.stats = RenderStats{};
    }
  }
  if (active && on_status_) on_status_(snapshot());
}

void RenderSupervisor::wait() {
  std::unique_lock<std::mutex> lock(mu_);
  done_cv_.wait(lock, [this] {
    return !job_pending_ && (status_.state == SupervisorState::kDone ||
                             status_.state == SupervisorState::kFailed ||
                             status_.state == SupervisorState::kIdle);
  });
}

bool RenderSupervisor::running() const {
  const SupervisorStatus s = snapshot();
  return s.state == SupervisorState::kRendering || s.state == SupervisorState::kPaused;
}

void RenderSupervisor::request_stop() {
  std::lock_guard<std::mutex> lock(mu_);
  if (control_) control_->request_stop();
}

void RenderSupervisor::update_retained_scene(const Scene& scene) {
  auto clone = std::make_shared<Scene>(clone_scene(scene));
  std::lock_guard<std::mutex> lock(mu_);
  last_scene_ = std::move(clone);
}

SupervisorStatus RenderSupervisor::status() const { return snapshot(); }

bool RenderSupervisor::snapshot_film(unsigned generation, int timeout_ms,
                                     std::vector<float>* linear, int* width,
                                     int* height, std::string* error) {
  if (error) error->clear();
  if (!linear || !width || !height) {
    if (error) *error = "invalid snapshot output";
    return false;
  }
  std::unique_lock<std::mutex> lock(mu_);
  if (generation == 0) generation = status_.generation;
  if (generation != status_.generation) {
    if (error) *error = "stale generation";
    return false;
  }
  auto deliver_retained = [&]() {
    *linear = last_linear_;
    *width = last_linear_width_;
    *height = last_linear_height_;
    return true;
  };
  // A request served at a publish boundary wins; it is the film of the exact
  // generation the caller asked for.
  if (snapshot_ready_ && snapshot_generation_ == generation &&
      !snapshot_linear_.empty()) {
    *linear = snapshot_linear_;
    *width = snapshot_width_;
    *height = snapshot_height_;
    return true;
  }
  // A finished generation retains its final film (LM2). A paused generation
  // may still have the previous engagement's film, so the retained copy is
  // only valid when it names this generation.
  if (status_.state == SupervisorState::kDone && have_last_linear_ &&
      last_linear_generation_ == generation)
    return deliver_retained();
  if (status_.state == SupervisorState::kPaused && have_last_linear_ &&
      last_linear_generation_ == generation)
    return deliver_retained();
  if (status_.state != SupervisorState::kRendering) {
    if (error)
      *error = status_.state == SupervisorState::kPaused
                   ? "no film at this pause point"
                   : "no film";
    return false;
  }
  snapshot_requested_ = true;
  snapshot_ready_ = false;
  snapshot_generation_ = generation;
  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(std::max(0, timeout_ms));
  snapshot_cv_.wait_until(lock, deadline, [&] {
    return (snapshot_ready_ && snapshot_generation_ == generation) ||
           status_.generation != generation ||
           status_.state == SupervisorState::kDone ||
           status_.state == SupervisorState::kFailed ||
           status_.state == SupervisorState::kIdle;
  });
  if (snapshot_ready_ && snapshot_generation_ == generation &&
      !snapshot_linear_.empty()) {
    *linear = snapshot_linear_;
    *width = snapshot_width_;
    *height = snapshot_height_;
    return true;
  }
  if (status_.generation == generation && status_.state == SupervisorState::kDone &&
      have_last_linear_ && last_linear_generation_ == generation) {
    return deliver_retained();
  }
  if (error)
    *error = status_.generation != generation ? "stale generation"
                                              : "snapshot timed out";
  return false;
}

void RenderSupervisor::update_progress(unsigned generation, int pass, int passes,
                                       const std::string& backend) {
  std::lock_guard<std::mutex> lock(mu_);
  if (status_.generation != generation) return;
  status_.pass = pass;
  status_.passes = passes;
  status_.backend = backend;
}

void RenderSupervisor::finish(unsigned generation, const RenderStats& stats,
                              const std::string& backend) {
  SupervisorStatus done;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (status_.generation != generation) return;
    status_.state = SupervisorState::kDone;
    status_.backend = backend;
    status_.stats = stats;
    status_.plan_reused = stats.plan_reused;
    // F6: report the film/output split alongside the publish extent. The
    // accessor falls back to width/height for a transport that did not fill
    // the internal fields.
    const FilmExtent film_extent = stats.internalFilmResolution();
    status_.internal_width = film_extent.width;
    status_.internal_height = film_extent.height;
    status_.film_scale = stats.film_scale > 0 ? stats.film_scale : 1;
    // Report the samples the film actually holds. A generation usually matches
    // its target, but adaptive convergence can stop on a measured prefix.
    status_.pass = stats.completed_samples > 0
                       ? static_cast<unsigned>(stats.completed_samples)
                       : stats.spp;
    status_.passes = stats.spp;
    done = status_;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    snapshot_cv_.notify_all();
  }
  if (on_status_) on_status_(done);
}

void RenderSupervisor::fail(unsigned generation, const std::string& error) {
  SupervisorStatus failed;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (status_.generation != generation) return;
    status_.state = SupervisorState::kFailed;
    status_.error = error;
    failed = status_;
    snapshot_cv_.notify_all();
  }
  if (on_status_) on_status_(failed);
}

bool RenderSupervisor::deliver_display(const unsigned char* rgb, int w, int h,
                                       const RenderRegion& region,
                                       SupervisorStatus status,
                                       RenderStats* stats) {
  if (!rgb || w <= 0 || h <= 0) return false;

  RenderRegion normalized;
  const bool want_region = normalize_region(region, w, h, &normalized);

  std::vector<unsigned char> composed;
  const unsigned char* out = rgb;
  bool blended = false;
  {
    std::lock_guard<std::mutex> lock(mu_);

    // R5 delivery guard: a superseded generation may have been safe to let
    // finish, but its result must not overwrite a newer display. Compare the
    // result's own tokens (carried with the job) against the committed
    // status, and drop by name.
    std::string stale_reason;
    if (live_result_is_stale(status.wipe_count, status.work_id,
                             status.blend_key, status_.wipe_count,
                             status_.work_id, status_.blend_key,
                             &stale_reason)) {
      ++status_.stale_dropped;
      status_.stale_reason = stale_reason;
      return false;
    }

    const size_t bytes = size_t(w) * size_t(h) * 3;
    const bool can_blend =
        want_region && have_last_display_ && last_display_width_ == w &&
        last_display_height_ == h && last_display_.size() == bytes;
    if (can_blend) {
      composed.resize(bytes);
      blend_region_display(rgb, last_display_.data(), w, h, normalized,
                           composed.data());
      out = composed.data();
      blended = true;
    }

    // Retain exactly the frame the display shows. A plain full-frame publish
    // drops the copy so the historical path stays copy-free; a region request
    // seeds it so the next region can blend.
    if (blended || want_region) {
      last_display_.assign(out, out + bytes);
      last_display_width_ = w;
      last_display_height_ = h;
      have_last_display_ = true;
    } else {
      last_display_.clear();
      last_display_.shrink_to_fit();
      last_display_width_ = 0;
      last_display_height_ = 0;
      have_last_display_ = false;
    }

    status.region_scope = blended ? "blend" : "full";
    if (blended) {
      status.region_x = normalized.x;
      status.region_y = normalized.y;
      status.region_width = normalized.width;
      status.region_height = normalized.height;
    } else {
      status.region_x = 0;
      status.region_y = 0;
      status.region_width = w;
      status.region_height = h;
    }
    status.stale_dropped = status_.stale_dropped;
    status.stale_reason = status_.stale_reason;
    status_.region_scope = status.region_scope;
    status_.region_x = status.region_x;
    status_.region_y = status.region_y;
    status_.region_width = status.region_width;
    status_.region_height = status.region_height;

    if (stats) {
      stats->wipe_count = status.wipe_count;
      stats->work_id = status.work_id;
      stats->blend_key = status.blend_key;
      stats->region_scope = status.region_scope;
      stats->region_x = status.region_x;
      stats->region_y = status.region_y;
      stats->region_width = status.region_width;
      stats->region_height = status.region_height;
      ++stats->publishes;
    }
  }

  if (on_frame_) on_frame_(out, w, h, std::move(status));
  return true;
}

bool RenderSupervisor::deliver_gpu_display(const GpuDisplayFrame& frame,
                                           SupervisorStatus status,
                                           RenderStats* stats) {
  if (!frame.snapshot.buffer || frame.width <= 0 || frame.height <= 0)
    return false;

  GpuFrameFn fn;
  std::string stale_reason;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (live_result_is_stale(status.wipe_count, status.work_id,
                             status.blend_key, status_.wipe_count,
                             status_.work_id, status_.blend_key,
                             &stale_reason)) {
      ++status_.stale_dropped;
      status_.stale_reason = stale_reason;
      return false;
    }
    fn = on_gpu_frame_;
    status.stale_dropped = status_.stale_dropped;
    status.stale_reason = status_.stale_reason;
    status.region_scope = "full";
    status.region_x = 0;
    status.region_y = 0;
    status.region_width = frame.width;
    status.region_height = frame.height;
    status.upsampler =
        upsampler_report(frame.info.upsampler, frame.info.upsampled,
                         frame.info.fallback);
    status.display_width = frame.width;
    status.display_height = frame.height;
  }
  if (!fn || !fn(frame, status)) return false;
  // The sink fills `info` while encoding. Recompute the report after the call
  // so a MetalFX-to-linear downgrade or a host fallback is named, not guessed.
  status.upsampler = upsampler_report(frame.info.upsampler,
                                      frame.info.upsampled,
                                      frame.info.fallback);

  {
    std::lock_guard<std::mutex> lock(mu_);
    // A newer generation may have committed while the callback ran. Drop the
    // bookkeeping rather than overwriting the newer display state.
    if (live_result_is_stale(status.wipe_count, status.work_id,
                             status.blend_key, status_.wipe_count,
                             status_.work_id, status_.blend_key)) {
      return false;
    }
    status_.region_scope = status.region_scope;
    status_.region_x = status.region_x;
    status_.region_y = status.region_y;
    status_.region_width = status.region_width;
    status_.region_height = status.region_height;
    status_.upsampler = status.upsampler;
    status_.display_width = status.display_width;
    status_.display_height = status.display_height;
    // A full-frame GPU publish is not a region blend; the next region request
    // publishes full and seeds the blend from this frame.
    last_display_.clear();
    last_display_width_ = 0;
    last_display_height_ = 0;
    have_last_display_ = false;
    if (stats) {
      stats->wipe_count = status.wipe_count;
      stats->work_id = status.work_id;
      stats->blend_key = status.blend_key;
      stats->region_scope = status.region_scope;
      stats->region_x = status.region_x;
      stats->region_y = status.region_y;
      stats->region_width = status.region_width;
      stats->region_height = status.region_height;
      stats->upsampler = status.upsampler;
      stats->display_width = status.display_width;
      stats->display_height = status.display_height;
      if (frame.info.upsampled) ++stats->upsampled_frames;
      ++stats->publishes;
      ++stats->gpu_display_frames;
    }
  }
  return true;
}

void RenderSupervisor::run(unsigned generation,
                           const std::shared_ptr<Scene>& scene,
                           const std::shared_ptr<RenderControl>& control,
                           const SupervisorConfig& config,
                           bool camera_restart,
                           const LiveDecision& decision,
                           bool have_decision,
                           std::uint64_t wipe_count,
                           std::uint64_t work_id,
                           std::uint64_t blend_key) {
  if (control->cancelled()) return;

  const auto run_start = std::chrono::steady_clock::now();
  RenderStats stats;
  // R5: the result carries the tokens of the job that produced it, not the
  // current committed status, so a superseded generation is identifiable at
  // the publish boundary.
  stats.wipe_count = wipe_count;
  stats.work_id = work_id;
  stats.blend_key = blend_key;
  std::vector<unsigned char> display_bytes;
  // F4 host fallback: the linear film resampled to the display extent before
  // the post tail runs, so exposure/tonemap happen at the shown resolution.
  std::vector<float> upscaled_linear;
  // LM4 session convergence: compare consecutive resolved films at the publish
  // boundary. The metric is only collected when the caller enables a target.
  // It is sampled on a 32 px tile grid (4 points per tile) so the per-publish
  // cost is bounded at 4K instead of scanning the whole film; the stop rule
  // uses the 95th percentile tile delta so one noisy region is not averaged
  // away by the rest of the frame. Only sampled RGB is retained, not the film.
  std::vector<float> convergence_prev;   // 3 values per sampled point
  std::vector<int> convergence_pixels;   // RGB base index per sampled point
  std::vector<float> convergence_tile_diff;
  std::vector<float> convergence_tile_base;
  std::vector<float> convergence_tile_pct;
  int convergence_width = 0;
  int convergence_height = 0;
  bool have_convergence_prev = false;
  // Age of the film this generation may extend, captured before the new
  // generation's `remember_film` updates the LM2 timestamp.
  double continued_film_age_ms = 0.0;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (have_last_linear_) {
      continued_film_age_ms =
          std::chrono::duration<double, std::milli>(
              std::chrono::steady_clock::now() - last_linear_time_)
              .count();
    }
  }

  // Fill the observation counters immediately before the generation is
  // reported. LM0 measured today's behavior; LM1 adds the classifier's bits
  // and explains why the full path still ran. No policy flag below changes
  // the transport or the pixels.
  auto finalize_stats = [&]() {
    const double wall = std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - run_start)
                            .count();
    stats.generation_wall_ms = wall * 1000.0;
    stats.samples_per_sec =
        stats.seconds > 0.0 ? double(stats.samples) / stats.seconds : 0.0;
    // F1 film-slot report (docs/design/60): what this generation's transport
    // actually covered, from the recorded width/height and the data-pass bits
    // the backend wrote (`stats.aov_mask`), not the requested config.
    {
      const FilmLayout film =
          compute_film_layout(stats.width, stats.height, stats.aov_mask);
      stats.film_slots = summarize_film_layout(film);
      stats.film_present_bytes =
          static_cast<long long>(film.present_bytes);
    }
    if (!stats.sample_counts.empty()) {
      long long total = 0;
      for (int n : stats.sample_counts) total += n;
      stats.avg_samples = double(total) / double(stats.sample_counts.size());
    } else {
      stats.avg_samples = double(stats.spp);
    }
    // Decision class, not a reuse claim: `plan_reused` remains the backend
    // fact. A camera-only restart asks for the camera scope even on the CPU
    // oracle, which has no retained plan.
    //
    // LM3: the backend reports the partial domain it actually reused
    // ("shading"/"lights"/"none"/"full"). Preserve that verdict; the
    // supervisor only overrides it for the camera path (a view change that
    // reuses the whole plan). An empty value is the CPU/no-claim default.
    const bool partial_plan =
        stats.plan_scope == "shading" || stats.plan_scope == "lights" ||
        stats.plan_scope == "placement" || stats.plan_scope == "geometry";
    if (camera_restart) {
      stats.plan_scope = "camera";
    } else if (stats.plan_scope.empty()) {
      stats.plan_scope = stats.plan_reused ? "none" : "full";
    }
    // LM4: the backend reports "continue" when it extended the retained film.
    // Every other transport generation resets it. A post-only republish never
    // reaches this function and keeps its own "keep" scope.
    if (stats.film_scope == "continue") {
      stats.film_reused = true;
      stats.film_age_ms = continued_film_age_ms;
    } else {
      stats.film_scope = "reset";
      if (!stats.film_reused) stats.film_age_ms = 0.0;
    }
    // LM2 pointer-policy observations. A camera-only job is the navigation
    // path; every other generation refines outside pointer motion. The counts
    // are per generation, not per sample, and are deliberately additive.
    stats.mouse_updates = camera_restart ? 1 : 0;
    stats.non_mouse_samples = camera_restart ? 0 : int(stats.avg_samples);

    // LM1/LM2 report. The classifier ran in `begin`; these fields say what it
    // saw and, when a safe fast path was available but not taken, why the full
    // path ran.
    if (have_decision) {
      stats.update_bits = static_cast<unsigned>(decision.bits);
      if (decision.plan == PlanScope::kFull) {
        if (decision.full_reason) stats.full_update_reason = decision.full_reason;
      } else if (!camera_restart && decision.bits != LiveBit::kNone &&
                 !partial_plan) {
        // The classifier found a cheaper path (or no plan work at all). A
        // post-only decision normally becomes a `republish_post` and never
        // reaches this function; when it does, this start/restart path ran a
        // full generation, so name that instead of the old shadow message.
        // LM3: when the backend actually reused a domain (`partial_plan`), its
        // own verdict is the truth and no rejection reason is reported. A
        // backend that attempted a domain match and failed may already have
        // named the fallback; keep that reason.
        if (stats.full_update_reason.empty()) {
          const char* candidate = plan_scope_name(decision.plan);
          if (decision.plan == PlanScope::kNone) {
            candidate = has_live_bit(decision.bits, LiveBit::kPost)
                            ? "post-only"
                            : (has_live_bit(decision.bits, LiveBit::kOutput)
                                   ? "output-only"
                                   : "no-op");
          }
          if (decision.plan == PlanScope::kNone &&
              has_live_bit(decision.bits, LiveBit::kPost)) {
            // The supervisor's start path cannot republish; the adapter owns
            // that decision. Name the executed path rather than guessing why
            // the caller did not use `republish_post`.
            stats.full_update_reason =
                "post-only candidate not applied (full restart)";
          } else {
            stats.full_update_reason = "LM1 shadow: ";
            stats.full_update_reason += candidate;
            stats.full_update_reason += " candidate not enabled";
          }
        }
      }
    }
  };

  PostSettings post;
  std::string post_err;
  if (!build_post_settings(*scene, &post, &post_err)) {
    fail(generation, "post: " + post_err);
    return;
  }
  // OV6/R1: a generation whose display tail is exactly the kernel-settings
  // block can hand its resolved film to the shell. Host post layers and region
  // blends keep the `apply_post` path; both are decided once per generation.
  GpuFrameFn gpu_frame;
  {
    std::lock_guard<std::mutex> lock(mu_);
    gpu_frame = on_gpu_frame_;
  }
  const bool gpu_display_enabled =
      gpu_frame && gpu_display_eligible(post) && config.region.full_extent();
  // F4: the display extent is explicit config, not inferred from the transport
  // film. Empty keeps the historical identity path. A requested extent smaller
  // than the film is a named error rather than a silent downscale.
  int display_w = 0;
  int display_h = 0;
  if (!config.display_resolution.empty()) {
    if (!parse_resolution(config.display_resolution, &display_w, &display_h)) {
      fail(generation, "display resolution: invalid '" +
                           config.display_resolution + "'");
      return;
    }
    int film_w = 0;
    int film_h = 0;
    if (parse_resolution(config.resolution, &film_w, &film_h) &&
        (display_w < film_w || display_h < film_h)) {
      fail(generation, "display resolution must be at least the film "
                       "resolution");
      return;
    }
  }
  GpuFilmSnapshot latest_snapshot;
  // One workspace per generation: the publish lambda only copies, applies the
  // prebuilt stack, and calls the sink. No file I/O, path building, or scene
  // evaluation happens per frame (docs/design/23 §3.3, P3).
  PostWorkspace post_workspace;
  post_workspace.keep_post_linear = config.post_linear_film;
  // The post-processed linear film captured at the last full-res publish when
  // `post_linear_film` is on. `effective_film()` serves it to snapshots and
  // the result callback; empty means the raw (or MetalFX) film.
  std::vector<float> post_film;
  // Denoiser pacing state (the reference's oc_minDenoiserSamples family):
  // time of this generation's last denoise pass, default-constructed until
  // one runs.
  std::chrono::steady_clock::time_point denoised_at_{};

  RenderOptions opt;
  opt.spp = config.spp;
  opt.resolution_over = config.resolution;
  opt.film_scale = config.film_scale;
  opt.base_dir = config.base_dir;
  opt.frame_index = config.frame_index;
  // Denoise guides are requested, not assumed (docs/design/37 §4.3,
  // docs/denoise-options.md §5.4). An à-trous layer needs normal/depth/
  // material/albedo plus the noise estimate; OIDN's RT filter consumes the
  // clean albedo/normal pair. OR the relevant bits into the transport mask
  // even when the caller asked for no AOV files. The output plan is untouched
  // (outstage writes only the requested passes), and the display filter is the
  // only consumer. `aov_per_publish` is the progressive half: the Metal
  // transport resolves these planes at each publish so refinement frames are
  // filtered with the current guides rather than the final-only AOV resolve.
  const bool atrous_denoise =
      post.denoise && post.denoise_method == "atrous";
  // The MetalFX temporal denoiser reads normal/albedo/depth (+motion for its
  // reprojection). It never uses the material/noise planes, so don't ask for
  // them. "off" stays the colour-only A/B arm for every method.
  const bool metalfx_denoise =
      post.denoise && post.denoise_method == "metalfx";
  // Only ask for OIDN guides when the backend is actually compiled in; the
  // bilateral fallback ignores them. "auto" and "oidn" share the RT knobs.
  const bool oidn_denoise =
      post.denoise && !atrous_denoise && !metalfx_denoise &&
      denoise_available();
  // F5 guide policy. "off" is the color-only A/B arm: no guide AOVs are
  // requested or consumed. "on" and "auto" keep the same request selection;
  // "on" only changes the post-layer status when a guide plane is missing.
  const bool guides_off = post.denoise && post.denoise_guides == "off";
  // PC4 fog needs the same depth plane even when denoise is off; one guide
  // request serves both consumers. PC7 height falloff additionally needs the
  // host-resolved world-position plane.
  const bool fog_depth = post_requires_depth(post);
  const bool fog_position = post_requires_position(post);
  const unsigned kGuideAovMask =
      kAovBitNormal | kAovBitDepth | kAovBitMaterial | kAovBitAlbedo |
      kAovBitNoise;
  const unsigned kOidnGuideMask = kAovBitNormal | kAovBitAlbedo;
  const unsigned kMetalfxGuideMask =
      kAovBitNormal | kAovBitDepth | kAovBitAlbedo | kAovBitMotion;
  unsigned guide_mask =
      guides_off ? 0u
                 : (metalfx_denoise ? kMetalfxGuideMask
                                    : (atrous_denoise ? kGuideAovMask
                                                      : (oidn_denoise ? kOidnGuideMask : 0u)));
  if (fog_depth) guide_mask |= kAovBitDepth;
  if (fog_position) guide_mask |= kAovBitPosition;
  opt.aov_mask = config.aov_mask | guide_mask;
  opt.aov_per_publish = guide_mask != 0;
  opt.previous_camera = config.previous_camera;
  opt.has_previous_camera = config.has_previous_camera;
  // The transport uses the same cadence as the display gate, so it only
  // resolves the film and reads adaptive state when a publish is due. The
  // supervisor still re-checks the gate (content suppression, first/last).
  opt.publish_interval_ms = config.publish_interval_ms;
  opt.min_display_samples = config.min_display_samples;
  opt.camera_override = config.camera_override;
  opt.plan_key = config.plan_key;
  opt.retain_plan = config.retain_plan;
  // LM4: carry the continuation request now; the backend decides whether the
  // retained plan and film are actually usable and names a fallback otherwise.
  // `spp` stays the total target; `film_samples` is the already-accumulated
  // count, so a plan-key miss renders the full target rather than a prefix.
  const bool continuation_requested =
      config.continue_film && config.stream_offset == 0 &&
      config.sample_offset > 0 &&
      config.sample_offset < static_cast<unsigned long long>(config.spp);
  opt.continue_film = continuation_requested;
  opt.film_samples = continuation_requested ? config.sample_offset : 0;
  // FrameClock (docs/design/29 §6.6): a fresh generation starts at the frame's
  // global stream index. LM4 continuation and frame animation are mutually
  // exclusive, so a non-zero stream offset disables continuation above.
  opt.sample_offset = config.stream_offset;
  // LM3 domain keys. The backend decides whether the combined-key miss is a
  // shading/light domain reuse or a full rebuild.
  opt.geometry_key = config.geometry_key;
  opt.placement_key = config.placement_key;
  opt.shading_key = config.shading_key;
  opt.light_key = config.light_key;
  opt.allow_partial_plan = config.allow_partial_plan;
  // OV3.5 caustic photon map (docs/design/36).
  opt.environment_is = config.environment_is;
  opt.caustics = config.caustics;
  opt.caustic_photons = config.caustic_photons;
  opt.caustic_radius_scale = config.caustic_radius_scale;
  opt.caustic_max_bounces = config.caustic_max_bounces;
  opt.caustic_vote_strength = config.caustic_vote_strength;
  opt.caustic_vote_cap = config.caustic_vote_cap;
  opt.direct_mode = config.direct_mode;

  // The transport allocates and resolves exactly this many data buffers; the
  // supervisor never chooses paths or writes files.
  AovBuffers aov_buffers;
  AovBuffers* aov_out = opt.aov_mask ? &aov_buffers : nullptr;
  // MetalFX temporal denoise state for this generation. Publishing denoised
  // frames requires history continuity across a generation's publishes, so
  // the reset decision lives for exactly one run() call: every run() starts
  // with history reset, then the scaler is left alone across publishes.
  std::vector<float> metalfx_film;
  bool metalfx_reset = true;
  bool metalfx_applied = false;
  bool metalfx_fallback = false;
  std::string metalfx_note;

  auto set_backend = [&](const std::string& backend) {
    std::lock_guard<std::mutex> lock(mu_);
    if (status_.generation == generation) status_.backend = backend;
  };

  // LM2: retain the transport film so a post-only edit can re-run only the
  // display stack. The copy is taken once per successful generation, after the
  // final resolve and before any post is applied. It is deliberately not
  // retained for cancelled or failed generations.
  auto remember_film = [&](const float* data, int w, int h,
                           const AovBuffers* aovs) {
    if (!data || w <= 0 || h <= 0) return;
    const size_t count = size_t(w) * size_t(h) * 3;
    std::lock_guard<std::mutex> lock(mu_);
    last_linear_.assign(data, data + count);
    last_linear_width_ = w;
    last_linear_height_ = h;
    have_last_linear_ = true;
    last_linear_generation_ = generation;
    if (aovs && aovs->width == w && aovs->height == h &&
        (aovs->mask & kGuideAovMask) != 0) {
      last_guides_ = *aovs;
      have_last_guides_ = true;
    } else {
      last_guides_.clear();
      have_last_guides_ = false;
    }
    last_linear_time_ = std::chrono::steady_clock::now();
  };

  // Display order for this generation. A live post update (`update_post`)
  // advances it between publishes without starting a new generation.
  std::uint64_t live_blend = blend_key;
  auto publish = [&](const float* linear, int w, int h, int samples,
                     bool generation_last) {
    // Consume a live post override at this boundary. `post` is the generation
    // baseline; an override rebuilds the display stack while the film and the
    // generation are retained. The committed status advances with it so the
    // delivery guard accepts the frame as current.
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (status_.generation == generation && live_post_ &&
          live_post_blend_ > live_blend) {
        post = *live_post_;
        live_blend = live_post_blend_;
        status_.blend_key = live_blend;
      }
    }
    // LM4 convergence metric, sampled on a 32 px tile grid (2x2 points per
    // tile). `convergence_pct` is the sampled global delta; the stop uses the
    // 95th percentile tile delta so one noisy region is not hidden by the
    // rest. Only the sampled RGB is retained (a few hundred KB at 4K); the
    // full film is never copied. The first publish has no predecessor, the
    // floor is the caller's low-sample rung, and target 0 disables the metric.
    if (linear && w > 0 && h > 0 && config.convergence_target > 0.0) {
      if (w != convergence_width || h != convergence_height) {
        constexpr int kTile = 32;
        const int cols = (w + kTile - 1) / kTile;
        const int rows = (h + kTile - 1) / kTile;
        convergence_pixels.clear();
        convergence_pixels.reserve(size_t(cols) * size_t(rows) * 4);
        for (int ty = 0; ty < rows; ++ty) {
          for (int tx = 0; tx < cols; ++tx) {
            for (int sy = 0; sy < 2; ++sy) {
              for (int sx = 0; sx < 2; ++sx) {
                const int x = std::min(
                    w - 1, tx * kTile + (sx * 2 + 1) * kTile / 4);
                const int y = std::min(
                    h - 1, ty * kTile + (sy * 2 + 1) * kTile / 4);
                convergence_pixels.push_back((y * w + x) * 3);
              }
            }
          }
        }
        convergence_prev.clear();
        have_convergence_prev = false;
        convergence_width = w;
        convergence_height = h;
      }
      const size_t points = convergence_pixels.size();
      const size_t tiles = points / 4;
      if (tiles > 0) {
        convergence_tile_diff.assign(tiles, 0.0f);
        convergence_tile_base.assign(tiles, 0.0f);
        double diff = 0.0;
        double base = 0.0;
        const bool compare =
            have_convergence_prev && convergence_prev.size() == points * 3;
        for (size_t t = 0; t < tiles; ++t) {
          double tile_diff = 0.0;
          double tile_base = 0.0;
          for (size_t k = 0; k < 4; ++k) {
            const size_t point = t * 4 + k;
            const size_t p = static_cast<size_t>(convergence_pixels[point]);
            const double nr = linear[p];
            const double ng = linear[p + 1];
            const double nb = linear[p + 2];
            tile_base += std::fabs(nr) + std::fabs(ng) + std::fabs(nb);
            if (compare) {
              const double pr = convergence_prev[point * 3];
              const double pg = convergence_prev[point * 3 + 1];
              const double pb = convergence_prev[point * 3 + 2];
              tile_diff += std::fabs(nr - pr) + std::fabs(ng - pg) +
                           std::fabs(nb - pb);
            }
          }
          convergence_tile_diff[t] = static_cast<float>(tile_diff);
          convergence_tile_base[t] = static_cast<float>(tile_base);
          diff += tile_diff;
          base += tile_base;
        }
        if (compare) {
          double pct = base > 0.0 ? 100.0 * diff / base : 0.0;
          pct = std::max(0.0, std::min(100.0, pct));
          convergence_tile_pct.resize(tiles);
          for (size_t t = 0; t < tiles; ++t) {
            const double tile_base = convergence_tile_base[t];
            double tile_pct =
                tile_base > 0.0
                    ? 100.0 * convergence_tile_diff[t] / tile_base
                    : 0.0;
            convergence_tile_pct[t] = static_cast<float>(
                std::max(0.0, std::min(100.0, tile_pct)));
          }
          const size_t p95_index = (tiles - 1) * 95 / 100;
          std::nth_element(convergence_tile_pct.begin(),
                           convergence_tile_pct.begin() + p95_index,
                           convergence_tile_pct.end());
          const double p95 = convergence_tile_pct[p95_index];
          // The stop verdict is the metric measured at the stop boundary. A
          // publish that follows the stop (a batch that ran out before the
          // cancel landed, or the terminal flush) re-compares the unchanged
          // film and would overwrite the verdict with a zero delta, so the
          // reported metric freezes once the stop has fired.
          if (!stats.stopped_converged) {
            stats.convergence_pct = pct;
            stats.convergence_p95 = p95;
          }
          const int floor = std::max(1, config.preview_low_samples);
          // A stop on the last batch would save nothing and would report a
          // convergence verdict for a completed budget; keep it for a prefix.
          if (samples >= floor && samples < config.spp &&
              p95 <= config.convergence_target && !stats.stopped_converged) {
            stats.stopped_converged = true;
            control->request_stop();
          }
        }
        convergence_prev.resize(points * 3);
        for (size_t point = 0; point < points; ++point) {
          const size_t p = static_cast<size_t>(convergence_pixels[point]);
          convergence_prev[point * 3] = linear[p];
          convergence_prev[point * 3 + 1] = linear[p + 1];
          convergence_prev[point * 3 + 2] = linear[p + 2];
        }
        have_convergence_prev = true;
      }
    }
    const auto t_publish = std::chrono::steady_clock::now();
    // Denoiser pacing (the reference's `oc_minDenoiserSamples` /
    // `oc_maxDenoiserInterval` / `oc_denoiserOnce`). The publish shows the raw
    // film through the remaining post layers when the pacing declines the
    // denoise; the terminal publish always denoises, so a finished film is
    // filtered and the pacing only shapes integration frames. With every
    // knob neutral this reduces to the historical every-publish behavior.
    bool denoise_now = false;
    if (post.denoise) {
      const int denoise_floor = std::max(0, config.denoise_min_samples);
      const bool denoise_ran = denoised_at_.time_since_epoch().count() > 0;
      if (config.denoise_once) {
        // One denoise per generation, on the terminal publish.
        denoise_now = generation_last;
      } else if (
          generation_last ||
          (samples >= denoise_floor &&
           (config.denoise_max_interval <= 0.0 || !denoise_ran ||
            std::chrono::duration<double>(
                std::chrono::steady_clock::now() - denoised_at_)
                    .count() >= config.denoise_max_interval))) {
        denoise_now = true;
      }
      if (denoise_now) {
        denoised_at_ = std::chrono::steady_clock::now();
      }
    }
    // MetalFX temporal denoise (opt-in via the Denoise post layer's
    // `method = metalfx`). Unlike the other methods it runs on the raw film
    // itself, because MetalFX keeps temporal history keyed to the frame
    // sequence: the denoised film becomes the film for everything downstream
    // (display, snapshots, the retained film) while AOVs and the raw
    // accumulator stay untouched. A failed run falls back to the regular
    // post denoise (`auto`) on the raw film and says so in the status.
    const float* film_in = linear;
    metalfx_applied = false;
    metalfx_note.clear();
    metalfx_fallback = false;
    if (metalfx_denoise && denoise_now && linear && w > 0 && h > 0) {
      const float* albedo = nullptr;
      const float* normal = nullptr;
      const float* depth = nullptr;
      const float* motion = nullptr;
      if (aov_out && aov_buffers.width == w && aov_buffers.height == h &&
          post.denoise_guides != "off") {
        if (aov_buffers.mask & kAovBitAlbedo) albedo = aov_buffers.albedo.data();
        if (aov_buffers.mask & kAovBitNormal) normal = aov_buffers.normal.data();
        if (aov_buffers.mask & kAovBitDepth) depth = aov_buffers.depth.data();
        if (aov_buffers.mask & kAovBitMotion) motion = aov_buffers.motion.data();
      }
      std::string err;
      if (gpu_denoise_host(linear, w, h, albedo, normal, depth, motion,
                           metalfx_reset, 1.0f, &metalfx_film, &err)) {
        film_in = metalfx_film.data();
        metalfx_applied = true;
        metalfx_reset = false;
        metalfx_note = "metalfx";
      } else {
        metalfx_note = "metalfx unavailable: " + err;
        metalfx_fallback = true;
      }
    }
    // On-demand linear-film snapshot (Phase 1 live sidecar). The copy is taken
    // only when a request is pending for this generation, so a session that
    // never saves pays nothing. Serving happens through `serve_snapshot`:
    // after `apply_post` below, from the post stack's linear film when the
    // host asked for it (`post_linear_film`, so the Preview sees Warp RGB,
    // denoise and the other host layers as they accumulate instead of only
    // on the terminal frame), and from the raw (or MetalFX-denoised) film
    // everywhere else, including the GPU-display branch, whose device tail
    // has no host linear film to serve. The copy happens at the first
    // publish boundary after the request arrives.
    auto serve_snapshot = [&](const float* src, int sw, int sh) {
      if (!src || sw <= 0 || sh <= 0) return;
      bool requested = false;
      {
        std::lock_guard<std::mutex> lock(mu_);
        requested = snapshot_requested_ && snapshot_generation_ == generation &&
                    !snapshot_ready_;
      }
      if (!requested) return;
      std::vector<float> copy(src, src + size_t(sw) * size_t(sh) * 3);
      std::lock_guard<std::mutex> lock(mu_);
      if (snapshot_requested_ && snapshot_generation_ == generation) {
        snapshot_linear_ = std::move(copy);
        snapshot_width_ = sw;
        snapshot_height_ = sh;
        snapshot_ready_ = true;
        snapshot_requested_ = false;
        snapshot_cv_.notify_all();
      }
    };
    PostSettings publish_post = post;
    publish_post.denoise = denoise_now;
    if (metalfx_fallback) {
      // Named fallback, never a silent one: the raw film goes through the
      // regular post stack (OIDN or the bilateral floor) instead.
      publish_post.denoise_method = "auto";
    }
    // F4 output upsampler: decide the display extent for this publish before
    // choosing the GPU or host path. The film itself is never resampled.
    int out_w = w;
    int out_h = h;
    // Region publishes carry film-extent coordinates and stay on the identity
    // path; only a full-frame publish can show a larger display extent.
    bool upscaled =
        config.region.full_extent() &&
        display_upscale_now(config, w, h, display_w, display_h, samples,
                            generation_last, &out_w, &out_h);
    // PC4/PC7: fog reads film-extent depth and world-position guides.
    // Upsampling would need guide resampling, so a fogged publish stays at
    // film extent rather than silently dropping the layer.
    const bool want_fog_depth = post_requires_depth(post);
    const bool want_fog_position = post_requires_position(post);
    if (upscaled && want_fog_depth) {
      upscaled = false;
      out_w = w;
      out_h = h;
    }
    // Guide planes for the display-stage filter. `opt.aov_per_publish` makes
    // the Metal transport resolve these at every publish boundary; the CPU
    // oracle (single terminal publish) resolves them at the end. Guided OIDN
    // consumes the same planes (its albedo/normal subset), so both guided
    // methods share this path; `republish_post` uses the retained copy.
    AtrousGuides publish_guides;
    bool guides_ready = false;
    const bool guided_denoise = atrous_denoise || oidn_denoise;
    if (((guided_denoise && denoise_now) || want_fog_depth) &&
        (want_fog_depth || post.denoise_guides != "off") && aov_out &&
        !upscaled && aov_buffers.width == w && aov_buffers.height == h) {
      fill_denoise_guides(aov_buffers, &publish_guides);
      // Fog needs depth, and height falloff also needs position; the
      // denoisers accept any guide subset.
      guides_ready =
          want_fog_position
              ? (publish_guides.depth != nullptr &&
                 publish_guides.position != nullptr)
              : (want_fog_depth
                     ? publish_guides.depth != nullptr
                     : (publish_guides.normal || publish_guides.depth ||
                        publish_guides.material || publish_guides.albedo ||
                        publish_guides.variance));
    }
    const AtrousGuides* guides = guides_ready ? &publish_guides : nullptr;
    // OV6/R1: hand the resolved film to the shell and let `display_film` own
    // the exposure/display/dither/quantize tail. The snapshot is valid only
    // for the pass it was resolved at; a mismatch falls back to the host.
    if (gpu_display_enabled && latest_snapshot.buffer &&
        latest_snapshot.width == w && latest_snapshot.height == h &&
        latest_snapshot.pass == samples) {
      post_workspace.denoise_status = "off";
      post_workspace.fog_status = "off";
      {
        std::lock_guard<std::mutex> lock(mu_);
        if (status_.generation == generation) status_.denoise = "off";
        if (status_.generation == generation) status_.fog = "off";
      }
      SupervisorStatus st = snapshot();
      st.wipe_count = wipe_count;
      st.work_id = work_id;
      st.blend_key = live_blend;
      st.denoise = post_workspace.denoise_status;
      st.fog = post_workspace.fog_status;
      GpuDisplayFrame frame;
      frame.snapshot = latest_snapshot;
      frame.params.exposure = float(post.exposure);
      frame.params.display = display_transform_index(post.display);
      frame.params.dither = post.dither;
      frame.params.dither_strength = float(post.dither_strength);
      frame.params.upsampler = upscaled ? int(config.upsampler) : 0;
      frame.params.post = post;
      frame.width = out_w;
      frame.height = out_h;
      if (deliver_gpu_display(frame, std::move(st), &stats)) {
        // The device tail owns the display pixels; a pending snapshot gets
        // the raw film here (the host path below serves the post film).
        serve_snapshot(film_in, w, h);
        stats.publish_seconds += std::chrono::duration<double>(
                                     std::chrono::steady_clock::now() - t_publish)
                                     .count();
        return;
      }
    }
    // Reuse the display staging buffer; a size change is the only reallocation
    // (external observation 07 `VP-06`, docs/design/23 §3.3). Under F4 the staging
    // buffer is the display extent, and the linear film is resampled first so
    // the post tail runs at the shown resolution.
    const size_t bytes_needed = size_t(out_w) * size_t(out_h) * 3;
    if (display_bytes.size() != bytes_needed) display_bytes.resize(bytes_needed);
    const auto t_post = std::chrono::steady_clock::now();
    if (upscaled) {
      upscaled_linear.resize(size_t(out_w) * size_t(out_h) * 3);
      resize_bilinear_rgb(film_in, w, h, upscaled_linear.data(), out_w, out_h);
      apply_post(upscaled_linear.data(), out_w, out_h, publish_post, guides,
                 display_bytes.data(), &post_workspace);
    } else {
      apply_post(film_in, w, h, publish_post, guides, display_bytes.data(),
                 &post_workspace);
    }
    // A host that asked for the post-processed linear film gets the stack's
    // output at film resolution. An upscaled publish ran the stack at the
    // display extent, so it cannot serve film-res data; the raw film is used
    // for that generation rather than a stale copy.
    if (config.post_linear_film) {
      if (!upscaled &&
          post_workspace.post_linear.size() == size_t(w) * size_t(h) * 3) {
        post_film = post_workspace.post_linear;
      } else {
        post_film.clear();
      }
    }
    // Serve a pending snapshot now that the post stack has run: the host
    // that asked for the post-processed linear film gets it (post_film),
    // every other snapshot keeps the raw film it always got. Serving the
    // raw copy before `apply_post` (the old order) meant progressive
    // Preview frames never showed any host post layer — Warp RGB included —
    // only the terminal result callback did.
    if (!post_film.empty()) {
      serve_snapshot(post_film.data(), w, h);
    } else {
      serve_snapshot(film_in, w, h);
    }
    if (!metalfx_note.empty()) {
      // Either the film was already denoised ("metalfx") or the fallback
      // ran the regular post stack; name what actually happened.
      post_workspace.denoise_status =
          metalfx_fallback ? (metalfx_note + " -> " + post_workspace.denoise_status)
                           : metalfx_note;
    }
    if (post.denoise && !denoise_now) {
      // A declined denoise publish must not leave the previous frame's "oidn …"
      // label on a raw frame: name why the denoise was deferred.
      post_workspace.denoise_status =
          config.denoise_once
              ? "deferred to the terminal publish"
              : (samples < std::max(0, config.denoise_min_samples)
                     ? "deferred (raw below " +
                           std::to_string(std::max(0, config.denoise_min_samples)) +
                           " spp)"
                     : "deferred (denoise interval)");
    }
    stats.post_seconds += std::chrono::duration<double>(
                              std::chrono::steady_clock::now() - t_post)
                              .count();
    {
      // Keep the denoise label on the generation status, not just the frame
      // callback: a mode switch or a final `finish()` snapshot must not erase
      // which backend processed the last published frame.
      std::lock_guard<std::mutex> lock(mu_);
      if (status_.generation == generation) {
        status_.denoise = post_workspace.denoise_status;
        status_.fog = post_workspace.fog_status;
      }
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (status_.generation == generation) {
        status_.upsampler = upscaled ? "linear (host)" : "none";
        status_.display_width = out_w;
        status_.display_height = out_h;
      }
    }
    SupervisorStatus st = snapshot();
    // The callback reports the job's own tokens, not a newer committed status;
    // the delivery guard compares them to detect a superseded generation.
    st.wipe_count = wipe_count;
    st.work_id = work_id;
    st.blend_key = live_blend;
    st.denoise = post_workspace.denoise_status;
    st.fog = post_workspace.fog_status;
    st.upsampler = upscaled ? "linear (host)" : "none";
    st.display_width = out_w;
    st.display_height = out_h;
    if (deliver_display(display_bytes.data(), out_w, out_h, config.region, st,
                        &stats)) {
      stats.upsampler = st.upsampler;
      stats.display_width = out_w;
      stats.display_height = out_h;
      if (upscaled) ++stats.upsampled_frames;
    }
    stats.publish_seconds += std::chrono::duration<double>(
                                 std::chrono::steady_clock::now() - t_publish)
                                 .count();
  };

  auto report_publish_stats = [&](const char* backend) {
    const char* enabled = std::getenv("TETOPATH_PUBLISH_STATS");
    if (!enabled || !*enabled || std::strcmp(enabled, "0") == 0) return;
    const double wall = std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - run_start)
                            .count();
    const double wait_share = wall > 0.0 ? 100.0 * stats.wait_seconds / wall : 0.0;
    const double publish_share =
        wall > 0.0 ? 100.0 * stats.publish_seconds / wall : 0.0;
    // F6: report the split so a scale-2/4 log names both extents explicitly.
    const FilmExtent film_extent = stats.internalFilmResolution();
    log_line("publish.stats: label=%s backend=%s %dx%d spp=%d "
                 "internal=%dx%d scale=%d wall=%.3fs "
                 "publishes=%d wait=%.3fs (%.1f%%) publish=%.3fs (%.1f%%) "
                 "post=%.3fs film-copy=%.3fs aov-resolve=%.3fs "
                 "gpu-display=%d "
                 "upsampler=%s display=%dx%d upsampled-frames=%d "
                 "plan=%s film=%s avg-samples=%.1f samples/sec=%.0f "
                 "bits=%s reason=%s film-bytes=%lld",
                 config.label.c_str(), backend, stats.width, stats.height,
                 stats.spp, film_extent.width, film_extent.height,
                 stats.film_scale, wall, stats.publishes, stats.wait_seconds,
                 wait_share, stats.publish_seconds, publish_share,
                 stats.post_seconds, stats.film_copy_seconds,
                 stats.aov_resolve_seconds, stats.gpu_display_frames,
                 stats.upsampler.c_str(),
                 stats.display_width > 0 ? stats.display_width : stats.width,
                 stats.display_height > 0 ? stats.display_height : stats.height,
                 stats.upsampled_frames, stats.plan_scope.c_str(),
                 stats.film_scope.c_str(), stats.avg_samples,
                 stats.samples_per_sec,
                 live_bits_name(static_cast<LiveBit>(stats.update_bits)).c_str(),
                 stats.full_update_reason.empty()
                     ? "-"
                     : stats.full_update_reason.c_str(),
                 stats.film_present_bytes);
  };

  std::vector<float> linear;
  // The film downstream consumers should see: the post-processed linear film
  // when the host asked for it, else the film MetalFX denoised, else the raw
  // accumulator.
  auto effective_film = [&]() -> const float* {
    if (!post_film.empty()) return post_film.data();
    return metalfx_applied ? metalfx_film.data() : linear.data();
  };

  const GpuInfo gpu = config.backend == SupervisorBackend::kCpu ? GpuInfo{}
                                                               : gpu_info();
  const bool want_metal = config.backend != SupervisorBackend::kCpu;
  if (config.backend == SupervisorBackend::kMetal && !gpu.available) {
    fail(generation, "no Metal device");
    return;
  }
  // The CPU oracle has no retained accumulator across calls. Turning the
  // request into a normal full generation is correct, but it must be named.
  bool film_continuation =
      continuation_requested && want_metal && gpu.available;
  if (!film_continuation && continuation_requested) {
    opt.continue_film = false;
    opt.film_samples = 0;
  }

  if (want_metal && gpu.available) {
    set_backend("metal");
    std::string gpu_err;
    PublishGate gate(config.publish_interval_ms, generation,
                     config.min_display_samples);
    int last_pass = -1;
    auto progress = [&](const float* frame, int w, int h, int pass, int passes) {
      if (control->cancelled()) return;
      // The pass counter advances for every completed batch even when the
      // frame itself is throttled, so the title/gauge never look stuck.
      update_progress(generation, pass, passes, "metal");
      if (pass > last_pass) last_pass = pass;
      if (gate.due(pass, pass >= passes))
        publish(frame, w, h, pass, pass >= passes);
    };
    GpuFilmSnapshotFn snapshot_fn;
    if (gpu_display_enabled) {
      snapshot_fn = [&](const GpuFilmSnapshot& snapshot) {
        latest_snapshot = snapshot;
      };
    }
    if (gpu_render(*scene, opt, &linear, &stats, &gpu_err, progress, aov_out,
                   control.get(), snapshot_fn)) {
      if (control->cancelled()) return;
      // The last callback can fall inside the throttle window, and an adaptive
      // early stop never sets `pass >= passes`. Publish the final resolved
      // film once if the transport's last batch was not already displayed.
      if (last_pass < 0 || gate.last_samples() != last_pass)
        publish(linear.data(), stats.width, stats.height, stats.spp, true);
      remember_film(effective_film(), stats.width, stats.height, aov_out);
      finalize_stats();
      report_publish_stats("metal");
      if (on_result_)
        on_result_(RenderResult{effective_film(), stats.width, stats.height,
                                aov_out, stats, "metal"});
      finish(generation, stats, "metal");
      return;
    }
    if (control->cancelled()) return;
    if (config.backend == SupervisorBackend::kMetal ||
        !config.allow_cpu_fallback) {
      fail(generation, "metal: " + gpu_err);
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (status_.generation == generation)
        status_.warning = "metal: " + gpu_err;
    }
    set_backend("cpu");
    // The failed Metal attempt may have published partial frames; the CPU
    // generation starts its own stats and reuses the staging buffer. Its
    // accumulator is one-shot, so an LM4 continuation request becomes a full
    // generation and is named below. Any partial snapshot is not a CPU film.
    latest_snapshot = GpuFilmSnapshot{};
    stats = RenderStats{};
    film_continuation = false;
    opt.continue_film = false;
    opt.film_samples = 0;
  } else {
    set_backend("cpu");
  }

  std::string cpu_err;
  if (!render_core(*scene, opt, &linear, &stats, &cpu_err, aov_out,
                   control.get())) {
    if (control->cancelled()) return;
    fail(generation, cpu_err);
    return;
  }
  if (control->cancelled()) return;
  if (continuation_requested && !film_continuation &&
      stats.full_update_reason.empty()) {
    stats.full_update_reason =
        "film continuation requires the Metal backend";
  }

  publish(linear.data(), stats.width, stats.height, stats.spp, true);
  remember_film(effective_film(), stats.width, stats.height, aov_out);
  update_progress(generation, stats.spp, stats.spp, "cpu");
  finalize_stats();
  report_publish_stats("cpu");
  if (on_result_)
    on_result_(RenderResult{effective_film(), stats.width, stats.height,
                            aov_out, stats, "cpu"});
  finish(generation, stats, "cpu");
}

// ---------------------------------------------------------------------------
// C API Implementation for Blender Integration
// ---------------------------------------------------------------------------

namespace {

// Opaque session handle. Deliberately named differently from the global
// forward-declared `TetopathProgressiveSession` in supervisor.h: an
// anonymous-namespace definition of that name would hide the global tag
// inside namespace tetopath and break the C API's handle casts.
struct ProgressiveSession {
  std::unique_ptr<RenderSupervisor> supervisor;
  TetopathProgressiveConfig config;
  void* user_data = nullptr;
  TetopathProgressiveFrameFn on_frame = nullptr;
  TetopathProgressiveStatusFn on_status = nullptr;
  TetopathProgressiveResultFn on_result = nullptr;
};

// Convert SupervisorState to C int
int state_to_int(SupervisorState s) {
  switch (s) {
    case SupervisorState::kIdle: return 0;
    case SupervisorState::kRendering: return 1;
    case SupervisorState::kPaused: return 2;
    case SupervisorState::kDone: return 3;
    case SupervisorState::kFailed: return 4;
  }
  return 0;
}

// C-compatible status struct (must match header documentation)
struct CStatus {
  int state;
  unsigned generation;
  uint64_t token;
  int pass;
  int passes;
  const char* backend;
  const char* label;
  const char* error;
  const char* warning;
  float stats[8];
};

}  // anonymous namespace

// ---------------------------------------------------------------------------
// C API Functions
// ---------------------------------------------------------------------------

extern "C" {

TetopathProgressiveSessionHandle tetopath_progressive_start(
    const void* scene,
    const TetopathProgressiveConfig* config,
    void* user_data,
    TetopathProgressiveFrameFn on_frame,
    TetopathProgressiveStatusFn on_status,
    TetopathProgressiveResultFn on_result
) {
  if (!scene || !config) return nullptr;
  
  auto session = std::make_unique<ProgressiveSession>();
  session->config = *config;
  session->user_data = user_data;
  session->on_frame = on_frame;
  session->on_status = on_status;
  session->on_result = on_result;
  
  // Build SupervisorConfig from TetopathProgressiveConfig
  SupervisorConfig scfg;
  scfg.spp = config->target_spp;
  scfg.resolution = std::to_string(config->width) + "x" + std::to_string(config->height);
  scfg.base_dir = config->base_dir ? config->base_dir : "";
  scfg.backend = static_cast<SupervisorBackend>(config->backend);
  scfg.allow_cpu_fallback = config->allow_cpu_fallback;
  scfg.aov_mask = config->aov_mask;
  scfg.publish_interval_ms = config->publish_interval_ms;
  scfg.token = config->token;
  scfg.label = config->label ? config->label : "";
  
  // Wrap C callbacks in C++ callbacks
  auto frame_cb = [session = session.get()](const unsigned char* display_rgb, int w, int h,
                            SupervisorStatus status) {
    if (session->on_frame) {
      // Pack stats into float array
      float stats[8] = {
        float(status.stats.spp),
        float(status.stats.seconds),
        float(status.stats.wait_seconds * 1000.0),
        float(status.stats.publish_seconds * 1000.0),
        0.0f  /* unavailable: RenderStats has no memory accounting */,
        0.0f  /* unavailable: RenderStats has no memory accounting */,
        float(status.stats.publishes),
        status.backend == "metal" ? 1.0f : (status.backend == "cpu" ? 2.0f : 3.0f)
      };
      session->on_frame(session->user_data, display_rgb, w, h,
                        status.pass, status.passes, stats);
    }
  };
  
  auto status_cb = [session = session.get()](SupervisorStatus status) {
    if (session->on_status) {
      static thread_local CStatus cstatus;
      cstatus.state = state_to_int(status.state);
      cstatus.generation = status.generation;
      cstatus.token = status.token;
      cstatus.pass = status.pass;
      cstatus.passes = status.passes;
      cstatus.backend = status.backend.c_str();
      cstatus.label = status.label.c_str();
      cstatus.error = status.error.c_str();
      cstatus.warning = status.warning.c_str();
      cstatus.stats[0] = float(status.stats.spp);
      cstatus.stats[1] = float(status.stats.seconds);
      cstatus.stats[2] = float(status.stats.wait_seconds * 1000.0);
      cstatus.stats[3] = float(status.stats.publish_seconds * 1000.0);
      cstatus.stats[4] = 0.0f  /* unavailable: RenderStats has no memory accounting */;
      cstatus.stats[5] = 0.0f  /* unavailable: RenderStats has no memory accounting */;
      cstatus.stats[6] = float(status.stats.publishes);
      cstatus.stats[7] = status.backend == "metal" ? 1.0f : (status.backend == "cpu" ? 2.0f : 3.0f);
      session->on_status(session->user_data, &cstatus);
    }
  };
  
  auto result_cb = [session = session.get()](const RenderResult& result) {
    if (session->on_result) {
      float stats[8] = {
        float(result.stats.spp),
        float(result.stats.seconds),
        float(result.stats.wait_seconds * 1000.0),
        float(result.stats.publish_seconds * 1000.0),
        0.0f  /* unavailable: RenderStats has no memory accounting */,
        0.0f  /* unavailable: RenderStats has no memory accounting */,
        float(result.stats.publishes),
        result.backend == "metal" ? 1.0f : (result.backend == "cpu" ? 2.0f : 3.0f)
      };
      session->on_result(session->user_data,
                         result.linear, result.width, result.height,
                         stats, result.backend.c_str(),
                         result.aovs);
    }
  };
  
  session->supervisor = std::make_unique<RenderSupervisor>(frame_cb, status_cb, result_cb);
  
  const Scene* scn = static_cast<const Scene*>(scene);
  unsigned gen = session->supervisor->start(*scn, scfg);
  if (gen == 0) return nullptr;
  
  return reinterpret_cast<TetopathProgressiveSessionHandle>(session.release());
}

unsigned int tetopath_progressive_restart(TetopathProgressiveSessionHandle handle) {
  if (!handle) return 0;
  auto* session = reinterpret_cast<ProgressiveSession*>(handle);
  return session->supervisor->restart();
}

void tetopath_progressive_pause(TetopathProgressiveSessionHandle handle) {
  if (!handle) return;
  reinterpret_cast<ProgressiveSession*>(handle)->supervisor->pause();
}

void tetopath_progressive_resume(TetopathProgressiveSessionHandle handle) {
  if (!handle) return;
  reinterpret_cast<ProgressiveSession*>(handle)->supervisor->resume();
}

void tetopath_progressive_stop(TetopathProgressiveSessionHandle handle) {
  if (!handle) return;
  reinterpret_cast<ProgressiveSession*>(handle)->supervisor->stop();
}

void tetopath_progressive_wait(TetopathProgressiveSessionHandle handle) {
  if (!handle) return;
  reinterpret_cast<ProgressiveSession*>(handle)->supervisor->wait();
}

int tetopath_progressive_running(TetopathProgressiveSessionHandle handle) {
  if (!handle) return 0;
  return reinterpret_cast<ProgressiveSession*>(handle)->supervisor->running() ? 1 : 0;
}

void tetopath_progressive_free(TetopathProgressiveSessionHandle handle) {
  if (!handle) return;
  auto* session = reinterpret_cast<ProgressiveSession*>(handle);
  session->supervisor->stop();
  delete session;
}

}  // extern "C"

}  // namespace tetopath
