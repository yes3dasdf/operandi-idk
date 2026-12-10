// tetopath — R5 region/staleness gate (docs/design/59 §4.6,
// docs/upgradesplan.md R5).
//
// This is a CPU-only gate. The supervisor still renders the full transport
// frame; R5's first half limits the *display* update to a region and blends it
// over the previous display with a publish-time feather. The test covers:
//
//   - the named delivery guard (`live_result_is_stale`) for each token role;
//   - full-frame parity when the requested region covers the frame;
//   - a sub-rect publish that keeps outside pixels from the previous display;
//   - the feather ramp between the previous and new frames;
//   - a stale post-only republish dropped before it can overwrite the display.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "tetopath/demo.h"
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

struct FrameCapture {
  std::mutex mu;
  std::vector<std::vector<unsigned char>> frames;
  std::vector<SupervisorStatus> statuses;
  int w = 0;
  int h = 0;

  void on_frame(const unsigned char* rgb, int fw, int fh,
                const SupervisorStatus& st) {
    std::lock_guard<std::mutex> lock(mu);
    frames.emplace_back(rgb, rgb + size_t(fw) * size_t(fh) * 3);
    statuses.push_back(st);
    w = fw;
    h = fh;
  }

  size_t count() {
    std::lock_guard<std::mutex> lock(mu);
    return frames.size();
  }

  std::vector<unsigned char> frame(size_t index) {
    std::lock_guard<std::mutex> lock(mu);
    if (index >= frames.size()) return {};
    return frames[index];
  }

  SupervisorStatus status(size_t index) {
    std::lock_guard<std::mutex> lock(mu);
    if (index >= statuses.size()) return SupervisorStatus{};
    return statuses[index];
  }
};

SupervisorConfig config(const char* resolution, uint64_t token) {
  SupervisorConfig c;
  c.spp = 4;
  c.resolution = resolution;
  c.backend = SupervisorBackend::kCpu;
  c.token = token;
  c.label = "region";
  return c;
}

Scene with_exposure(const Scene& source, float exposure) {
  Scene scene = clone_scene(source);
  Channel channel;
  channel.type = Channel::kFloat;
  channel.f = exposure;
  scene.find_first("KernelSettings")->channel("exposure") = channel;
  return scene;
}

bool same_pixel(const std::vector<unsigned char>& a,
                const std::vector<unsigned char>& b, size_t index) {
  return a[index] == b[index] && a[index + 1] == b[index + 1] &&
         a[index + 2] == b[index + 2];
}

bool between(unsigned char value, unsigned char a, unsigned char b) {
  const int lo = a < b ? a : b;
  const int hi = a < b ? b : a;
  return value > lo && value < hi;
}

}  // namespace

int main() {
  const Scene base = make_demo_scene();
  const int width = 32;
  const int height = 24;
  const RenderRegion rect{8, 6, 16, 12, 0.0f};

  // 0 — the delivery guard is a pure token check. Pin each named reason so the
  // observation's "wipe count or blend key is outdated" string is testable
  // without racing a worker.
  {
    std::string reason;
    ok(live_result_is_stale(40, 42, 43, 41, 42, 43, &reason) &&
           reason == "wipe count outdated",
       "R5 guard names an outdated wipe count");
    ok(live_result_is_stale(41, 41, 43, 41, 42, 43, &reason) &&
           reason == "work id outdated",
       "R5 guard names an outdated work id");
    ok(live_result_is_stale(41, 42, 42, 41, 42, 43, &reason) &&
           reason == "blend key outdated",
       "R5 guard names an outdated blend key");
    ok(!live_result_is_stale(41, 42, 43, 41, 42, 43, &reason) &&
           reason.empty(),
       "R5 guard accepts a current result");
  }

  // 1 — a region that covers the frame is the historical full publish,
  // byte-for-byte. The region is clamped to the frame and treated as full.
  FrameCapture full_cap;
  RenderSupervisor full_sup(
      [&](const unsigned char* rgb, int w, int h,
          const SupervisorStatus& st) { full_cap.on_frame(rgb, w, h, st); },
      [](const SupervisorStatus&) {});
  full_sup.start(base, config("32x24", 1));
  full_sup.wait();
  ok(full_cap.count() == 1, "full reference publishes one frame");
  const std::vector<unsigned char> full = full_cap.frame(0);
  ok(full.size() == size_t(width) * size_t(height) * 3,
     "full reference frame has the expected extent");

  FrameCapture cover_cap;
  RenderSupervisor cover_sup(
      [&](const unsigned char* rgb, int w, int h,
          const SupervisorStatus& st) { cover_cap.on_frame(rgb, w, h, st); },
      [](const SupervisorStatus&) {});
  SupervisorConfig cover_cfg = config("32x24", 2);
  cover_cfg.region = RenderRegion{0, 0, width, height, 0.4f};
  cover_sup.start(base, cover_cfg);
  cover_sup.wait();
  ok(cover_cap.count() == 1, "covering region publishes one frame");
  ok(cover_cap.frame(0) == full,
     "region covering the frame matches the full-frame render");
  const SupervisorStatus cover_status = cover_cap.status(0);
  ok(cover_status.region_scope == "full",
     "covering region reports the full display scope");
  ok(cover_sup.status().stats.region_scope == "full",
     "covering region stats report the full display scope");

  // 2 — the first sub-rect request after a full frame cannot blend; it
  // publishes full and seeds the previous-display copy. The next region render
  // then keeps every outside pixel from that seed.
  FrameCapture seed_cap;
  RenderSupervisor blend_sup(
      [&](const unsigned char* rgb, int w, int h,
          const SupervisorStatus& st) { seed_cap.on_frame(rgb, w, h, st); },
      [](const SupervisorStatus&) {});
  SupervisorConfig seed_cfg = config("32x24", 3);
  seed_cfg.region = rect;
  blend_sup.start(base, seed_cfg);
  blend_sup.wait();
  ok(seed_cap.count() == 1, "first region request publishes one frame");
  ok(seed_cap.frame(0) == full,
     "first region request after a full frame seeds from a full publish");
  ok(seed_cap.status(0).region_scope == "full",
     "seed publish reports the full display scope");
  const std::vector<unsigned char> previous = seed_cap.frame(0);

  const Scene changed = with_exposure(base, 2.0f);
  SupervisorConfig region_cfg = config("32x24", 4);
  region_cfg.region = rect;
  blend_sup.start(changed, region_cfg);
  blend_sup.wait();
  ok(seed_cap.count() == 2, "region render publishes a second frame");
  const std::vector<unsigned char> blended = seed_cap.frame(1);
  const SupervisorStatus region_status = seed_cap.status(1);
  ok(region_status.region_scope == "blend",
     "sub-rect render reports the blend display scope");
  ok(region_status.region_x == rect.x && region_status.region_y == rect.y &&
         region_status.region_width == rect.width &&
         region_status.region_height == rect.height,
     "blend status reports the normalized region");
  const SupervisorStatus blend_done = blend_sup.status();
  ok(blend_done.stats.region_scope == "blend" &&
         blend_done.stats.region_x == rect.x &&
         blend_done.stats.region_width == rect.width,
     "blend stats report the normalized region");
  ok(blend_done.wipe_count != 0 && blend_done.work_id != 0 &&
         blend_done.blend_key != 0,
     "blend generation reports its token triple");

  // A separate full render of the changed scene is the "new" pixel oracle.
  FrameCapture fresh_cap;
  RenderSupervisor fresh_sup(
      [&](const unsigned char* rgb, int w, int h,
          const SupervisorStatus& st) { fresh_cap.on_frame(rgb, w, h, st); },
      [](const SupervisorStatus&) {});
  fresh_sup.start(changed, config("32x24", 5));
  fresh_sup.wait();
  ok(fresh_cap.count() == 1, "fresh changed-scene oracle publishes one frame");
  const std::vector<unsigned char> fresh = fresh_cap.frame(0);
  ok(fresh != previous, "changed scene actually changes the display");

  bool outside_kept = true;
  bool inside_replaced = true;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const size_t p = (size_t(y) * size_t(width) + size_t(x)) * 3;
      const bool inside = x >= rect.x && x < rect.x + rect.width &&
                          y >= rect.y && y < rect.y + rect.height;
      if (inside) {
        inside_replaced &= same_pixel(blended, fresh, p);
      } else {
        outside_kept &= same_pixel(blended, previous, p);
      }
    }
  }
  ok(outside_kept, "blend keeps every pixel outside the region");
  ok(inside_replaced, "feather 0 replaces the whole region");

  // 3 — feather is a publish-time smoothstep ramp. At the region edge the
  // displayed pixel is the previous frame; in the interior it is the new
  // frame; in between it is strictly between the two.
  FrameCapture feather_cap;
  RenderSupervisor feather_sup(
      [&](const unsigned char* rgb, int w, int h,
          const SupervisorStatus& st) { feather_cap.on_frame(rgb, w, h, st); },
      [](const SupervisorStatus&) {});
  SupervisorConfig feather_seed = config("32x24", 6);
  feather_seed.region = rect;
  feather_sup.start(base, feather_seed);
  feather_sup.wait();
  ok(feather_cap.count() == 1, "feather seed publishes one frame");
  const std::vector<unsigned char> feather_previous = feather_cap.frame(0);

  SupervisorConfig feather_cfg = config("32x24", 7);
  feather_cfg.region = RenderRegion{rect.x, rect.y, rect.width, rect.height,
                                    0.25f};
  feather_sup.start(changed, feather_cfg);
  feather_sup.wait();
  ok(feather_cap.count() == 2, "feather render publishes a second frame");
  const std::vector<unsigned char> feathered = feather_cap.frame(1);
  ok(feather_cap.status(1).region_scope == "blend",
     "feather render reports the blend display scope");

  const size_t edge =
      (size_t(rect.y) * size_t(width) + size_t(rect.x)) * 3;
  ok(same_pixel(feathered, feather_previous, edge),
     "feather edge keeps the previous frame");
  const int cx = rect.x + rect.width / 2;
  const int cy = rect.y + rect.height / 2;
  const size_t center = (size_t(cy) * size_t(width) + size_t(cx)) * 3;
  ok(same_pixel(feathered, fresh, center),
     "feather interior reaches the new frame");

  // Find a pixel in the ramp band where the two frames differ, then require a
  // strict blend. `band = feather * short_edge = 0.25 * 12 = 3`.
  bool ramp_found = false;
  bool ramp_ok = true;
  const int band = 3;
  for (int y = rect.y; y < rect.y + rect.height && !ramp_found; ++y) {
    for (int x = rect.x; x < rect.x + rect.width && !ramp_found; ++x) {
      const int d = std::min(std::min(x - rect.x,
                                      rect.x + rect.width - 1 - x),
                             std::min(y - rect.y,
                                      rect.y + rect.height - 1 - y));
      if (d <= 0 || d >= band) continue;
      const size_t p = (size_t(y) * size_t(width) + size_t(x)) * 3;
      if (same_pixel(feather_previous, fresh, p)) continue;
      ramp_found = true;
      for (int c = 0; c < 3; ++c) {
        ramp_ok &= between(feathered[p + c], feather_previous[p + c],
                           fresh[p + c]);
      }
    }
  }
  ok(ramp_found, "feather band has a pixel where old and new differ");
  ok(ramp_ok, "feather band is strictly between the old and new frames");

  // 4 — a stale post-only republish is dropped at delivery by name and never
  // reaches the frame callback. Each token role is exercised in turn.
  FrameCapture stale_cap;
  RenderSupervisor stale_sup(
      [&](const unsigned char* rgb, int w, int h,
          const SupervisorStatus& st) { stale_cap.on_frame(rgb, w, h, st); },
      [](const SupervisorStatus&) {});
  SupervisorConfig stale_base = config("32x24", 8);
  stale_base.wipe_count = 10;
  stale_base.work_id = 20;
  stale_base.blend_key = 30;
  stale_sup.start(base, stale_base);
  stale_sup.wait();
  ok(stale_sup.status().state == SupervisorState::kDone,
     "stale base generation completes");
  const size_t stale_frames = stale_cap.count();

  SupervisorConfig stale = stale_base;
  stale.wipe_count = 9;
  ok(!stale_sup.republish_post(base, stale, width, height),
     "stale wipe count is refused");
  ok(stale_sup.status().stale_dropped == 1 &&
         stale_sup.status().stale_reason == "wipe count outdated",
     "stale wipe count is dropped by name");
  ok(stale_cap.count() == stale_frames,
     "stale wipe result never reaches the display");

  stale = stale_base;
  stale.work_id = 19;
  ok(!stale_sup.republish_post(base, stale, width, height),
     "stale work id is refused");
  ok(stale_sup.status().stale_dropped == 2 &&
         stale_sup.status().stale_reason == "work id outdated",
     "stale work id is dropped by name");

  stale = stale_base;
  stale.blend_key = 29;
  ok(!stale_sup.republish_post(base, stale, width, height),
     "stale blend key is refused");
  ok(stale_sup.status().stale_dropped == 3 &&
         stale_sup.status().stale_reason == "blend key outdated",
     "stale blend key is dropped by name");
  ok(stale_cap.count() == stale_frames,
     "stale results never reach the display");

  stale = stale_base;
  ok(stale_sup.republish_post(base, stale, width, height),
     "current tokens are accepted");
  ok(stale_sup.status().stale_dropped == 3,
     "a current republish does not count as a drop");
  ok(stale_cap.count() == stale_frames + 1,
     "current republish reaches the display");

  std::printf("region_smoke: PASS (%d checks)\n", checks);
  return 0;
}
