// tetopath — Phase 5b supervisor gate: start/restart, CPU and Metal selection,
// pause/resume, stop/cancel, failure reporting, token echo, and frame output.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/gpu.h"
#include "tetopath/supervisor.h"

using namespace tetopath;

namespace {

int checks = 0;
void ok(bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

struct Capture {
  std::mutex mu;
  int frames = 0;
  int statuses = 0;
  std::vector<unsigned char> last_frame;
  int w = 0, h = 0;
  SupervisorStatus last_status;
  std::vector<SupervisorState> states;
  std::vector<uint64_t> frame_tokens;
  std::vector<int> frame_passes;
  uint64_t checksum = 0;

  void on_frame(const unsigned char* rgb, int fw, int fh,
                const SupervisorStatus& st) {
    std::lock_guard<std::mutex> lock(mu);
    ++frames;
    last_frame.assign(rgb, rgb + size_t(fw) * size_t(fh) * 3);
    w = fw;
    h = fh;
    frame_tokens.push_back(st.token);
    frame_passes.push_back(st.pass);
    uint64_t sum = 1469598103934665603ull;
    for (unsigned char b : last_frame) sum = (sum ^ b) * 1099511628211ull;
    checksum = sum;
  }

  void on_status(const SupervisorStatus& st) {
    std::lock_guard<std::mutex> lock(mu);
    ++statuses;
    last_status = st;
    states.push_back(st.state);
  }

  bool saw_state(SupervisorState s) {
    std::lock_guard<std::mutex> lock(mu);
    for (SupervisorState v : states)
      if (v == s) return true;
    return false;
  }
};

// Captures the Phase 5e result handoff (final linear frame + AOV buffers).
struct ResultCapture {
  std::mutex mu;
  int calls = 0;
  std::vector<float> linear;
  int w = 0, h = 0;
  AovBuffers aovs;
  bool has_aovs = false;
  RenderStats stats;
  std::string backend;
  bool done_seen = false;
  bool called_after_done = false;

  void on_result(const RenderResult& r) {
    std::lock_guard<std::mutex> lock(mu);
    if (done_seen) called_after_done = true;
    ++calls;
    w = r.width;
    h = r.height;
    linear.assign(r.linear, r.linear + size_t(w) * h * 3);
    has_aovs = r.aovs != nullptr;
    if (r.aovs) aovs = *r.aovs;
    stats = r.stats;
    backend = r.backend;
  }

  void on_status(const SupervisorStatus& st) {
    if (st.state != SupervisorState::kDone) return;
    std::lock_guard<std::mutex> lock(mu);
    done_seen = true;
  }
};

SupervisorConfig config(int spp, const char* res, uint64_t token,
                        SupervisorBackend backend = SupervisorBackend::kCpu) {
  SupervisorConfig c;
  c.spp = spp;
  c.resolution = res;
  c.backend = backend;
  // The fallback policy is opt-in; only the kAuto selection test asks for it.
  c.allow_cpu_fallback = backend == SupervisorBackend::kAuto;
  c.token = token;
  c.label = "test";
  return c;
}

// P0/P1/OV6 measurement: the CLI has no frame sink, so measure the supervisor
// with a sink that copies like the AppKit seam. Run: supervisor_smoke --bench.
// OV6 (docs/design/34 §4.0h) adds the app's target resolutions and preview
// cadence, the host film-copy/post/AOV split, and an all-AOV row so the
// publish-handoff decision is made from measured shares, not the CLI path.
void run_bench() {
  const Scene scene = make_material_scene();
  if (!gpu_info().available) {
    std::printf("bench: no Metal device\n");
    return;
  }
  const char* sizes[] = {"320x240", "640x360", "1280x720", "1920x1080"};
  const int intervals[] = {0, 12, 30};
  // Warm the pipeline (the app prewarms at launch) so the first measured row
  // is not dominated by shader compilation.
  {
    std::vector<float> warm;
    RenderStats warm_stats;
    std::string warm_err;
    RenderOptions warm_opt;
    warm_opt.spp = 1;
    warm_opt.resolution_over = "32x24";
    (void)gpu_render(scene, warm_opt, &warm, &warm_stats, &warm_err);
  }
  auto measure = [&](const char* size, int interval, unsigned aov_mask,
                     bool gpu_display) {
    std::vector<unsigned char> sink;
    RenderSupervisor supervisor(
        [&](const unsigned char* rgb, int w, int h, const SupervisorStatus&) {
          sink.assign(rgb, rgb + size_t(w) * size_t(h) * 3);
        },
        [](const SupervisorStatus&) {});
    if (gpu_display) {
      // OV6/R1: accept the device snapshot. The shell encode itself runs in
      // the app's command buffer; this row measures the supervisor-side
      // publish split that the handoff removes from the host path.
      supervisor.set_gpu_frame_callback(
          [](const GpuDisplayFrame&, SupervisorStatus) { return true; });
    }
    SupervisorConfig cfg = config(64, size, 90, SupervisorBackend::kMetal);
    cfg.publish_interval_ms = interval;
    cfg.aov_mask = aov_mask;
    const auto t0 = std::chrono::steady_clock::now();
    supervisor.start(scene, cfg);
    supervisor.wait();
    const double wall =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
            .count();
    const RenderStats& stats = supervisor.status().stats;
    std::printf(
        "bench: %s interval=%dms aov=%s tail=%s wall=%.4fs publishes=%d "
        "wait=%.4fs publish=%.4fs post=%.4fs film-copy=%.4fs aov-resolve=%.4fs "
        "gpu-display=%d plan=%s film=%s avg=%.1f rate=%.0f/s plan-build=%.3fms\n",
        size, interval, aov_mask ? "all" : "none",
        gpu_display ? "gpu" : "host", wall, stats.publishes,
        stats.wait_seconds, stats.publish_seconds, stats.post_seconds,
        stats.film_copy_seconds, stats.aov_resolve_seconds,
        stats.gpu_display_frames, stats.plan_scope.c_str(),
        stats.film_scope.c_str(), stats.avg_samples, stats.samples_per_sec,
        stats.engine_build_ms);
  };
  const int repeats = 2;
  for (const char* size : sizes) {
    for (int interval : intervals) {
      for (int r = 0; r < repeats; ++r) measure(size, interval, 0, false);
    }
  }
  // OV6/R1 before/after: the two target sizes at the preview cadence.
  for (const char* size : {"640x360", "1920x1080"}) {
    for (int r = 0; r < repeats; ++r) measure(size, 12, 0, true);
  }
  // Item 3 of OV6: the final host AOV unpack + resolve scan at target size.
  for (int r = 0; r < repeats; ++r) measure("1920x1080", 30, kAovBitAll, false);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) {
    run_bench();
    return 0;
  }

  // 0 — the publish gate is a pure cadence contract; test it without a render.
  {
    PublishGate gate(1000, 7);
    ok(gate.due(4, false), "publish gate always takes the first frame");
    ok(!gate.due(4, false), "publish gate suppresses identical content");
    ok(!gate.due(8, false), "publish gate honors the wall-clock interval");
    ok(gate.due(8, true), "publish gate forces the last frame");
    ok(gate.last_samples() == 8 && gate.generation() == 7,
       "publish gate keeps its cursor scoped to the generation");

    PublishGate every(0, 8);
    ok(every.due(4, false) && every.due(8, false),
       "interval 0 publishes every batch");
    PublishGate negative(-5, 9);
    ok(negative.due(4, false) && negative.last_samples() == 4,
       "a negative interval clamps to publish-every-batch");

    // The content key is (generation, samples): a new generation publishes the
    // same sample count, so stale suppression cannot leak across engagements.
    PublishGate next_generation(0, 10);
    ok(next_generation.due(4, false),
       "a new generation republishes the same content key");

    // R3 display floor (docs/design/23 §3.1): intermediate publishes wait for
    // `min_samples`; the first and last frames are exempt.
    PublishGate floored(0, 11, 16);
    ok(floored.due(4, false), "display floor always takes the first frame");
    ok(!floored.due(8, false), "display floor suppresses a below-floor batch");
    ok(!floored.due(12, false),
       "display floor suppresses a later below-floor batch");
    ok(floored.due(16, false), "display floor publishes at the floor");
    ok(floored.due(12, true), "display floor forces the last frame");

    PublishGate floor_off(0, 12, 0);
    ok(floor_off.due(4, false) && floor_off.due(8, false),
       "floor 0 preserves publish-every-batch");
  }

  Scene scene = make_demo_scene();
  Capture cap;
  RenderSupervisor supervisor(
      [&cap](const unsigned char* rgb, int w, int h, const SupervisorStatus& st) {
        cap.on_frame(rgb, w, h, st);
      },
      [&cap](const SupervisorStatus& st) { cap.on_status(st); });

  // 1 — CPU start → done, with adaptive counts and a display frame.
  SupervisorConfig c = config(32, "32x24", 77);
  const unsigned gen1 = supervisor.start(scene, c);
  ok(gen1 == 1, "first generation is 1");
  ok(supervisor.running(), "supervisor reports running after start");
  supervisor.wait();
  SupervisorStatus st = supervisor.status();
  ok(st.state == SupervisorState::kDone, "cpu render reaches done");
  ok(st.generation == gen1, "status reports the generation");
  ok(st.token == 77, "status echoes the token");
  ok(st.label == "test", "status echoes the label");
  ok(st.backend == "cpu", "cpu backend is reported");
  ok(st.stats.width == 32 && st.stats.height == 24, "stats dimensions");
  ok(st.stats.spp == 32, "stats budget");
  // LM0/LM1 (docs/design/59): every completed generation reports the
  // live-update observation table. This is a full first start, so the
  // classifier has no "before" and reports no category bits; the unowned
  // policy fields stay zero/disabled.
  ok(st.stats.plan_scope == "full", "LM0 reports the full plan scope");
  ok(st.stats.film_scope == "reset", "LM0 reports the reset film scope");
  ok(!st.stats.film_reused, "LM0 never claims film reuse");
  ok(st.stats.update_bits == 0,
     "LM1 has no category bits on a full first start");
  ok(st.stats.full_update_reason.empty(),
     "LM0 has no partial-path reason on a first start");
  ok(st.stats.geometry_rebuild_ms == 0.0 && st.stats.shading_rebuild_ms == 0.0 &&
         st.stats.light_rebuild_ms == 0.0,
     "LM0 domain rebuild times are not claimed");
  ok(st.stats.avg_samples > 0.0, "LM0 reports avg_samples");
  ok(st.stats.samples_per_sec > 0.0, "LM0 reports the transport sample rate");
  ok(st.stats.generation_wall_ms > 0.0, "LM0 reports generation wall time");
  ok(st.stats.min_samples >= 1 && st.stats.max_samples <= 32,
     "adaptive counts stay inside the budget");
  ok(st.stats.sample_counts.size() == 32 * 24, "per-pixel counts are reported");
  long long total = 0;
  for (int n : st.stats.sample_counts) total += n;
  ok(total == st.stats.samples, "sample total matches the count map");
  ok(!supervisor.running(), "done is not running");
  ok(cap.frames == 1, "cpu publishes one final frame");
  ok(cap.w == 32 && cap.h == 24, "frame dimensions");
  ok(cap.last_frame.size() == 32 * 24 * 3, "frame byte size");
  ok(cap.checksum != 0, "frame has content");
  ok(cap.frame_tokens.size() == 1 && cap.frame_tokens[0] == 77,
     "frame callback carries the token");
  ok(st.stats.publishes == 1, "publish instrumentation counts the cpu frame");
  ok(st.stats.wait_seconds == 0.0,
     "publish instrumentation reports no command-buffer waits on cpu");
  ok(st.stats.publish_seconds >= 0.0,
     "publish instrumentation records host publish time");
  ok(cap.saw_state(SupervisorState::kRendering), "start emits rendering");
  ok(cap.saw_state(SupervisorState::kDone), "finish emits done");

  // 2 — a new start uses the new scene; restart reuses it (same image).
  const uint64_t original_checksum = cap.checksum;
  Scene moved = clone_scene(scene);
  Item* camera = moved.find_first("Camera");
  Channel pos;
  pos.type = Channel::kColor;
  pos.v = Vec3{2.2, 1.4, 5.0};
  camera->channel("position") = pos;

  c = config(4, "32x24", 78);
  const unsigned gen2 = supervisor.start(moved, c);
  supervisor.wait();
  ok(gen2 == gen1 + 1, "start increments the generation");
  ok(supervisor.status().token == 78, "new start takes the new token");
  const uint64_t moved_checksum = cap.checksum;
  ok(moved_checksum != original_checksum, "camera edit changes the frame");

  const int frames_before_restart = cap.frames;
  const unsigned gen3 = supervisor.restart();
  supervisor.wait();
  ok(gen3 == gen2 + 1, "restart increments the generation");
  ok(supervisor.status().token == 78, "restart keeps the last token");
  ok(cap.frames == frames_before_restart + 1, "restart publishes again");
  ok(cap.checksum == moved_checksum, "restart reuses the last scene");

  // 3 — start_paused blocks the worker until resume, then completes.
  c = config(2, "32x24", 79);
  c.start_paused = true;
  const unsigned gen4 = supervisor.start(scene, c);
  ok(supervisor.status().state == SupervisorState::kPaused,
     "start_paused reports paused");
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  ok(supervisor.status().state == SupervisorState::kPaused,
     "worker stays blocked while paused");
  ok(supervisor.running(), "paused still counts as running");
  supervisor.resume();
  supervisor.wait();
  ok(supervisor.status().state == SupervisorState::kDone,
     "resume lets the generation finish");
  ok(supervisor.status().generation == gen4, "paused generation is unchanged");
  ok(cap.saw_state(SupervisorState::kPaused), "pause transition is reported");

  // 4 — stop returns a paused generation to idle and emits once.
  c = config(2, "32x24", 80);
  c.start_paused = true;
  supervisor.start(scene, c);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  ok(supervisor.status().state == SupervisorState::kPaused, "paused before stop");
  supervisor.stop();
  ok(supervisor.status().state == SupervisorState::kIdle, "stop reaches idle");
  ok(!supervisor.running(), "idle is not running");
  const int statuses_after_stop = cap.statuses;
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  ok(cap.statuses == statuses_after_stop, "stop emits no late statuses");

  // 5 — cancel an actively running CPU render.
  c = config(8, "256x192", 81);
  supervisor.start(scene, c);
  supervisor.stop();
  ok(supervisor.status().state == SupervisorState::kIdle,
     "cancel while running reaches idle");
  supervisor.wait();
  ok(!supervisor.running(), "cancelled work stays stopped");

  // 6 — failures are reported, not swallowed.
  {
    Scene broken;
    broken.add(1, "Camera", "camera");
    broken.rebuild_index();
    c = config(1, "16x16", 82);
    supervisor.start(broken, c);
    supervisor.wait();
    SupervisorStatus failed = supervisor.status();
    ok(failed.state == SupervisorState::kFailed, "empty scene fails");
    ok(!failed.error.empty(), "failure carries an error");
    ok(failed.error.find("no renderable shapes") != std::string::npos,
       "failure names the missing shapes");
  }

  // 6b — the default config is Metal-only (docs/design/29 §0): no user path
  // selects Auto, and a Metal failure is an error rather than a CPU fallback.
  {
    const SupervisorConfig defaults;
    ok(defaults.backend == SupervisorBackend::kMetal,
       "default supervisor backend is Metal");
    ok(!defaults.allow_cpu_fallback,
       "default supervisor config refuses a CPU fallback");
  }

  // 7 — automatic backend selection uses Metal when the device exists.
  {
    const GpuInfo gpu = gpu_info();
    c = config(1, "32x24", 83, SupervisorBackend::kAuto);
    supervisor.start(scene, c);
    supervisor.wait();
    const SupervisorStatus auto_st = supervisor.status();
    ok(auto_st.state == SupervisorState::kDone, "auto backend completes");
    ok(!auto_st.stats.backend.empty() &&
           auto_st.stats.backend == auto_st.backend,
       "stats and status agree on the backend");
    if (gpu.available) {
      ok(auto_st.backend == "metal", "auto selects Metal when available");
    } else {
      ok(auto_st.backend == "cpu", "auto falls back to cpu without Metal");
    }
  }

  // 8 — result callback: one call per successful generation, after the final
  // display frame and before kDone, carrying linear pixels + resolved AOVs.
  {
    ResultCapture rc;
    int display_frames = 0;
    RenderSupervisor with_result(
        [&](const unsigned char*, int, int, const SupervisorStatus&) {
          ++display_frames;
        },
        [&](const SupervisorStatus& st) { rc.on_status(st); },
        [&](const RenderResult& r) { rc.on_result(r); });

    SupervisorConfig rc_cfg = config(4, "32x24", 84);
    rc_cfg.aov_mask = kAovBitNormal | kAovBitDepth | kAovBitMaterial;
    with_result.start(scene, rc_cfg);
    with_result.wait();
    const SupervisorStatus st5 = with_result.status();
    ok(st5.state == SupervisorState::kDone, "result generation is done");
    ok(st5.warning.empty(), "successful auto/cpu run has no warning");
    ok(rc.calls == 1, "result callback runs once");
    ok(!rc.called_after_done, "result arrives before kDone");
    ok(rc.w == 32 && rc.h == 24, "result dimensions");
    ok(rc.linear.size() == 32 * 24 * 3, "result carries linear pixels");
    ok(rc.backend == "cpu" && rc.backend == st5.backend,
       "result backend matches status");
    ok(rc.stats.spp == 4 && rc.stats.width == 32 && rc.stats.height == 24,
       "result carries stats");
    ok(display_frames == 1, "display frame still arrives with a result sink");
    ok(rc.has_aovs, "result carries the requested AOV buffers");
    ok(rc.aovs.width == 32 && rc.aovs.height == 24, "result AOV dimensions");
    ok(rc.aovs.mask == rc_cfg.aov_mask, "result AOV mask");
    ok(rc.aovs.normal.size() == size_t(32) * 24 * 3, "result normal plane");
    ok(rc.aovs.depth.size() == size_t(32) * 24, "result depth plane");
    ok(rc.aovs.material.size() == size_t(32) * 24, "result material plane");
    ok(rc.aovs.albedo.empty(), "unrequested albedo is not allocated");
    int depth_hits = 0;
    for (float d : rc.aovs.depth) {
      if (d > 0.0f) ++depth_hits;
    }
    ok(depth_hits > 0, "resolved depth has hits");

    // Beauty-only generation: the result is still delivered, aovs is null.
    ResultCapture plain;
    RenderSupervisor plain_sup({}, [&](const SupervisorStatus& s) { plain.on_status(s); },
                               [&](const RenderResult& r) { plain.on_result(r); });
    plain_sup.start(scene, config(2, "16x12", 85));
    plain_sup.wait();
    ok(plain.calls == 1, "beauty-only result runs once");
    ok(!plain.has_aovs, "beauty-only result has null aovs");
    ok(plain.w == 16 && plain.h == 12, "beauty-only result dimensions");

    // A cancelled generation never calls the result sink.
    ResultCapture cancelled;
    RenderSupervisor cancel_sup({}, {}, [&](const RenderResult& r) {
      cancelled.on_result(r);
    });
    SupervisorConfig paused_cfg = config(2, "32x24", 86);
    paused_cfg.start_paused = true;
    cancel_sup.start(scene, paused_cfg);
    cancel_sup.stop();
    ok(cancelled.calls == 0, "cancelled generation has no result");
  }

  // PC5 — host-only display variants must never take the device
  // `display_film` handoff: the device only knows Linear/sRGB/ACES and would
  // otherwise silently substitute sRGB for AgX.
  if (gpu_info().available) {
    Scene host_scene = make_demo_scene();
    Channel display;
    display.type = Channel::kString;
    display.s = "AgX";
    host_scene.find_first("KernelSettings")->channel("display") = display;
    std::atomic<int> device_frames{0};
    RenderSupervisor sup({}, {}, {});
    sup.set_gpu_frame_callback([&](const GpuDisplayFrame&, SupervisorStatus) {
      ++device_frames;
      return true;
    });
    sup.start(host_scene, config(2, "32x24", 97, SupervisorBackend::kMetal));
    sup.wait();
    ok(sup.status().state == SupervisorState::kDone,
       "PC5: host-only display generation completes");
    ok(device_frames.load() == 0,
       "PC5: host-only display does not use the device tail");
  }

  // 9 — stop is idempotent and safe with no active generation.
  supervisor.stop();
  supervisor.stop();
  ok(supervisor.status().state == SupervisorState::kIdle ||
         supervisor.status().state == SupervisorState::kDone,
     "repeated stop is safe");

  // 10 — publish cadence: interval 0 keeps every transport batch; a positive
  // interval coalesces, always keeps the first and last frame, and does not
  // change the final pixels. A 1 s interval makes the coalescing deterministic
  // (the app uses 30 ms).
  {
    const Scene cadence_scene = make_material_scene();
    const bool has_metal = gpu_info().available;
    const int spp = 64;
    const int first_pass = has_metal ? 4 : spp;
    Capture every, throttled;

    RenderSupervisor every_sup(
        [&](const unsigned char* rgb, int w, int h,
            const SupervisorStatus& st) { every.on_frame(rgb, w, h, st); },
        [](const SupervisorStatus&) {});
    SupervisorConfig c0 = config(spp, "96x72", 87, SupervisorBackend::kAuto);
    c0.publish_interval_ms = 0;
    every_sup.start(cadence_scene, c0);
    every_sup.wait();
    const SupervisorStatus s0 = every_sup.status();
    ok(s0.state == SupervisorState::kDone, "cadence interval-0 run completes");
    ok(s0.stats.publishes == every.frames,
       "cadence stats count every published frame");
    ok(every.frames == (has_metal ? spp / 4 : 1),
       "interval 0 publishes every transport batch");
    ok(!every.frame_passes.empty() && every.frame_passes.front() == first_pass,
       "interval-0 first frame is the first completed batch");
    ok(!every.frame_passes.empty() && every.frame_passes.back() == spp,
       "interval-0 last frame is the requested budget");
    const uint64_t interval_zero_checksum = every.checksum;

    RenderSupervisor throttled_sup(
        [&](const unsigned char* rgb, int w, int h,
            const SupervisorStatus& st) { throttled.on_frame(rgb, w, h, st); },
        [](const SupervisorStatus&) {});
    SupervisorConfig c1000 = c0;
    c1000.token = 88;
    c1000.publish_interval_ms = 1000;
    throttled_sup.start(cadence_scene, c1000);
    throttled_sup.wait();
    const SupervisorStatus s1 = throttled_sup.status();
    ok(s1.state == SupervisorState::kDone, "throttled run completes");
    ok(s1.stats.publishes == throttled.frames,
       "throttled stats count only published frames");
    ok(!throttled.frame_passes.empty() &&
           throttled.frame_passes.front() == first_pass,
       "throttled run always publishes the first frame");
    ok(!throttled.frame_passes.empty() &&
           throttled.frame_passes.back() == spp,
       "throttled run always publishes the final frame");
    if (has_metal) {
      ok(throttled.frames >= 2 && throttled.frames < every.frames,
         "positive interval coalesces transport batches");
    }
    ok(throttled.checksum == interval_zero_checksum,
       "cadence does not change the final pixels");
  }

  // LM2 — post-only republish (docs/design/59 §5). The retained linear film is
  // re-run through the display stack without a transport generation. A
  // separate supervisor keeps the retained document out of earlier cases.
  {
    Capture pc;
    RenderSupervisor post_sup(
        [&](const unsigned char* rgb, int w, int h,
            const SupervisorStatus& st) { pc.on_frame(rgb, w, h, st); },
        [](const SupervisorStatus&) {});
    const Scene post_scene = make_demo_scene();
    const SupervisorConfig pc_cfg = config(8, "32x24", 89);
    const unsigned pc_gen = post_sup.start(post_scene, pc_cfg);
    post_sup.wait();
    ok(post_sup.status().state == SupervisorState::kDone,
       "LM2 post-only base generation completes");
    const int frames_before = pc.frames;
    const uint64_t checksum_before = pc.checksum;

    Scene exposed = clone_scene(post_scene);
    Channel exp;
    exp.type = Channel::kFloat;
    exp.f = 2.0;
    exposed.find_first("KernelSettings")->channel("exposure") = exp;

    ok(post_sup.republish_post(exposed, pc_cfg, 32, 24),
       "LM2 post-only republish uses the retained film");
    const SupervisorStatus after = post_sup.status();
    ok(after.generation == pc_gen, "LM2 post-only keeps the generation");
    ok(pc.frames == frames_before + 1, "LM2 post-only publishes one frame");
    ok(pc.checksum != checksum_before,
       "LM2 post-only changes the display pixels");
    ok(after.stats.plan_scope == "none" && after.stats.film_scope == "keep",
       "LM2 post-only reports no plan work and a kept film");
    ok(after.stats.film_reused, "LM2 post-only reports film reuse");
    ok(has_live_bit(static_cast<LiveBit>(after.stats.update_bits),
                    LiveBit::kPost),
       "LM2 post-only reports the post bit");
    ok(after.stats.full_update_reason.empty(),
       "LM2 post-only has no full-update reason");
    ok(!post_sup.republish_post(exposed, pc_cfg, 16, 12),
       "LM2 post-only refuses a mismatched extent");
  }

  // Snapshot film (2026-12-21): a host that asked for the post stack's linear
  // film (`post_linear_film`, the Operandi Preview) is served that film by
  // `snapshot_film`, Warp RGB included; without the ask the snapshot stays
  // the raw film. The snapshot copy used to be taken from the raw film
  // before `apply_post`, so progressive Preview frames showed no host post
  // layer at all, only the terminal result did.
  {
    auto snapshot_with_warp = [](bool post_linear) {
      Scene scene = make_demo_scene();
      Item& warp = scene.add(940, "WarpRgb", "warpRgb");
      auto flt = [](double v) {
        Channel c;
        c.type = Channel::kFloat;
        c.f = v;
        return c;
      };
      warp.channel("amount") = flt(1.0);
      warp.channel("warpRed") = flt(1.0);
      warp.channel("warpGreen") = flt(1.0);
      warp.channel("warpBlue") = flt(4.0);
      warp.channel("smoothing") = flt(0.0);
      scene.rebuild_index();
      RenderSupervisor sup({}, {}, {});
      SupervisorConfig cfg = config(32, "64x48", 93);
      cfg.post_linear_film = post_linear;
      const unsigned gen = sup.start(scene, cfg);
      std::vector<float> film;
      int w = 0, h = 0;
      std::string err;
      const bool got = sup.snapshot_film(gen, 30000, &film, &w, &h, &err);
      sup.wait();
      ok(got && w == 64 && h == 48,
         "snapshot_film serves the requested generation");
      return film;
    };
    const std::vector<float> posted = snapshot_with_warp(true);
    const std::vector<float> raw = snapshot_with_warp(false);
    ok(posted.size() == raw.size() && !posted.empty(),
       "snapshot films stay film-sized");
    double diff = 0.0;
    for (size_t i = 0; i < std::min(posted.size(), raw.size()); ++i) {
      diff += std::fabs(double(posted[i]) - double(raw[i]));
    }
    ok(diff / double(std::max<size_t>(1, posted.size())) > 1e-4,
       "post_linear snapshot carries Warp RGB, raw snapshot does not");
  }

  // LM4 — retained film + convergence stop (docs/design/59 §5 LM4). The
  // continuation extends the film retained by the first generation with the
  // missing sample streams; a fresh tracer/supervisor at the same budget is the
  // full-rebuild pixel oracle. Adaptive sampling is off so the stream offset is
  // exactly the requested budget.
  {
    const bool has_metal = gpu_info().available;
    Scene lm4_scene = make_demo_scene();
    Channel adaptive_off;
    adaptive_off.type = Channel::kBool;
    adaptive_off.b = false;
    lm4_scene.find_first("KernelSettings")->channel("adaptive") = adaptive_off;

    if (has_metal) {
      ResultCapture first;
      ResultCapture continued;
      bool after_first = false;
      RenderSupervisor cont_sup(
          {}, {}, [&](const RenderResult& r) {
            if (after_first) continued.on_result(r);
            else first.on_result(r);
          });
      SupervisorConfig base = config(8, "48x36", 90, SupervisorBackend::kMetal);
      // FOSS import replaced the original hex digits with a vocabulary token;
      // any distinct, stable key serves this LM4 retention test.
      base.plan_key = 0x4d913401ull;
      base.retain_plan = true;
      base.publish_interval_ms = 0;
      cont_sup.start(lm4_scene, base);
      cont_sup.wait();
      const SupervisorStatus s8 = cont_sup.status();
      ok(s8.state == SupervisorState::kDone,
         "LM4 base 8-spp generation completes");
      ok(s8.stats.film_scope == "reset" && !s8.stats.film_reused,
         "LM4 base generation starts a fresh film");
      ok(s8.stats.completed_samples == 8,
         "LM4 base generation reports the completed count");
      ok(first.calls == 1, "LM4 base generation hands over a film");

      SupervisorConfig cont = base;
      cont.spp = 16;
      cont.token = 91;
      cont.continue_film = true;
      cont.sample_offset = 8;
      after_first = true;
      cont_sup.start(lm4_scene, cont);
      cont_sup.wait();
      const SupervisorStatus s16 = cont_sup.status();
      ok(s16.state == SupervisorState::kDone,
         "LM4 continuation generation completes");
      ok(s16.stats.film_scope == "continue",
         "LM4 continuation reports the continued film scope");
      ok(s16.stats.film_reused, "LM4 continuation reports film reuse");
      ok(s16.stats.plan_reused, "LM4 continuation reuses the retained plan");
      ok(s16.stats.spp == 16, "LM4 continuation keeps spp as the total target");
      ok(s16.stats.completed_samples == 16,
         "LM4 continuation reaches the total target");
      ok(s16.stats.film_age_ms > 0.0,
         "LM4 continuation reports the retained film age");
      ok(s16.stats.full_update_reason.empty(),
         "LM4 continuation has no full-update reason");

      // Full-rebuild oracle: a distinct plan key forces every buffer and the
      // accumulator to be built from scratch at the same 16-spp budget.
      ResultCapture fresh;
      RenderSupervisor oracle_sup(
          {}, {}, [&](const RenderResult& r) { fresh.on_result(r); });
      SupervisorConfig oracle = config(16, "48x36", 92, SupervisorBackend::kMetal);
      oracle.plan_key = 0x4d913402ull;
      oracle.retain_plan = true;
      oracle.publish_interval_ms = 0;
      oracle_sup.start(lm4_scene, oracle);
      oracle_sup.wait();
      ok(oracle_sup.status().state == SupervisorState::kDone &&
             !oracle_sup.status().stats.plan_reused,
         "LM4 oracle generation rebuilds from scratch");
      ok(continued.calls == 1, "LM4 continuation hands over a film");
      ok(fresh.calls == 1, "LM4 oracle hands over a film");
      ok(continued.linear == fresh.linear,
         "LM4 continuation pixels match a fresh full rebuild");
    }

    if (has_metal) {
      Capture conv;
      RenderSupervisor conv_sup(
          [&](const unsigned char* rgb, int w, int h,
              const SupervisorStatus& st) { conv.on_frame(rgb, w, h, st); },
          [](const SupervisorStatus&) {});
      SupervisorConfig cc = config(64, "48x36", 93, SupervisorBackend::kMetal);
      cc.publish_interval_ms = 0;
      cc.preview_low_samples = 8;
      cc.convergence_target = 100.0;
      conv_sup.start(lm4_scene, cc);
      conv_sup.wait();
      const SupervisorStatus cs = conv_sup.status();
      ok(cs.state == SupervisorState::kDone,
         "LM4 convergence stop completes as a successful generation");
      ok(cs.stats.stopped_converged,
         "LM4 convergence stop fires at the publish boundary");
      ok(cs.stats.completed_samples >= 8 && cs.stats.completed_samples < 64,
         "LM4 convergence stop leaves a measured prefix below the target");
      ok(cs.stats.convergence_pct >= 0.0 && cs.stats.convergence_pct <= 100.0,
         "LM4 convergence reports a bounded percentage");
      ok(cs.stats.convergence_p95 >= 0.0 &&
             cs.stats.convergence_p95 <= 100.0,
         "LM4 convergence reports a bounded p95 tile delta");
      ok(cs.stats.convergence_p95 > 0.0,
         "LM4 p95 tile delta is measured before the stop");
      ok(cs.stats.film_scope == "reset",
         "LM4 convergence stop is not a film continuation");
      ok(conv.frames >= 2,
         "LM4 convergence stop publishes the frames it measured");
    }

    if (has_metal) {
      // R3 item 4 (docs/design/23 §3.1): the display floor suppresses
      // intermediate publishes below the sample count, while the first and
      // last frames always land. The transport batches four samples, so a
      // 16-spp generation with a 16-sample floor shows the first batch and
      // the finished film, not the 8/12-spp intermediates.
      Capture floored;
      RenderSupervisor floor_sup(
          [&](const unsigned char* rgb, int w, int h,
              const SupervisorStatus& st) { floored.on_frame(rgb, w, h, st); },
          [](const SupervisorStatus&) {});
      SupervisorConfig fc = config(16, "48x36", 94, SupervisorBackend::kMetal);
      fc.publish_interval_ms = 0;
      fc.min_display_samples = 16;
      floor_sup.start(lm4_scene, fc);
      floor_sup.wait();
      ok(floor_sup.status().state == SupervisorState::kDone,
         "R3 display floor generation completes");
      ok(!floored.frame_passes.empty(),
         "R3 display floor publishes the first and last frames");
      ok(floored.frame_passes.front() < 16,
         "R3 display floor still shows the first frame");
      ok(floored.frame_passes.back() == 16,
         "R3 display floor lands the finished film");
      bool below_floor_intermediate = false;
      for (size_t i = 1; i + 1 < floored.frame_passes.size(); ++i) {
        if (floored.frame_passes[i] < 16) below_floor_intermediate = true;
      }
      ok(!below_floor_intermediate,
         "R3 display floor suppresses intermediate below-floor publishes");
    }
  }

  // 11 — R5 staleness tokens (docs/design/59 §4.6). A caller-owned triple is
  // echoed by status/stats; the defaults derive wipe/work from the generation
  // and blend from a monotonic supervisor serial. The named delivery guard
  // reports each outdated role.
  {
    Capture tc;
    RenderSupervisor tok_sup(
        [&](const unsigned char* rgb, int w, int h,
            const SupervisorStatus& st) { tc.on_frame(rgb, w, h, st); },
        [&](const SupervisorStatus& st) { tc.on_status(st); });
    SupervisorConfig tk = config(4, "16x12", 94);
    tk.wipe_count = 41;
    tk.work_id = 42;
    tk.blend_key = 43;
    tok_sup.start(scene, tk);
    tok_sup.wait();
    const SupervisorStatus ts = tok_sup.status();
    ok(ts.wipe_count == 41 && ts.work_id == 42 && ts.blend_key == 43,
       "R5 status echoes caller tokens");
    ok(ts.stats.wipe_count == 41 && ts.stats.work_id == 42 &&
           ts.stats.blend_key == 43,
       "R5 stats echo caller tokens");
    ok(ts.region_scope == "full" && ts.stats.region_scope == "full",
       "R5 default publish reports the full frame");
    ok(ts.stale_dropped == 0, "R5 clean generation drops no result");

    SupervisorConfig td = config(4, "16x12", 95);
    const unsigned def_gen = tok_sup.start(scene, td);
    tok_sup.wait();
    const SupervisorStatus ds = tok_sup.status();
    ok(ds.wipe_count == def_gen && ds.work_id == def_gen,
       "R5 defaults wipe/work to the generation");
    ok(ds.blend_key > ts.blend_key,
       "R5 default blend key advances monotonically");

    std::string reason;
    ok(live_result_is_stale(40, 42, 43, 41, 42, 43, &reason) &&
           reason == "wipe count outdated",
       "R5 delivery guard names an outdated wipe count");
    ok(live_result_is_stale(41, 41, 43, 41, 42, 43, &reason) &&
           reason == "work id outdated",
       "R5 delivery guard names an outdated work id");
    ok(live_result_is_stale(41, 42, 42, 41, 42, 43, &reason) &&
           reason == "blend key outdated",
       "R5 delivery guard names an outdated blend key");
    ok(!live_result_is_stale(41, 42, 43, 41, 42, 43, &reason) &&
           reason.empty(),
       "R5 delivery guard accepts a current result");
  }

  // 12 — F6 film/output split in status (docs/TODO.md). A scale-2
  // generation keeps the requested output extent as the publish/display
  // contract while reporting the doubled transport film; a post-only
  // republish would preserve these values because the retained film does.
  {
    Capture fc;
    RenderSupervisor film_sup(
        [&](const unsigned char* rgb, int w, int h,
            const SupervisorStatus& st) { fc.on_frame(rgb, w, h, st); },
        [&](const SupervisorStatus& st) { fc.on_status(st); });
    SupervisorConfig f6 = config(2, "24x18", 96);
    f6.film_scale = 2;
    film_sup.start(scene, f6);
    film_sup.wait();
    const SupervisorStatus fs = film_sup.status();
    ok(fs.state == SupervisorState::kDone, "F6 generation finishes");
    ok(fs.internal_width == 48 && fs.internal_height == 36,
       "F6 status reports the internal film extent");
    ok(fs.film_scale == 2, "F6 status reports film_scale");
    ok(fs.stats.width == 24 && fs.stats.height == 18,
       "F6 output extent stays the requested resolution");
    const FilmExtent extent = fs.stats.internalFilmResolution();
    ok(extent.width == 48 && extent.height == 36,
       "F6 stats accessor matches the status split");
  }

  std::printf("supervisor_smoke: PASS (%d checks)\n", checks);
  return 0;
}
