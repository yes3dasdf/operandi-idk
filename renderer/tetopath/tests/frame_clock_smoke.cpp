// tetopath — M0b frame-clock gate (docs/design/29 §6.6).
//
// Proves the animation lifecycle without a motion-blur or sequence protocol:
// one tick is one supervisor generation, every frame starts a fresh film, and
// the sample stream is keyed by (frame_index, pixel, sample) through
// `stream_offset = frame * spp`.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "tetopath/frame_clock.h"
#include "tetopath/osl_sdf.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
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

Channel flt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

Channel integer(long long v) {
  Channel c;
  c.type = Channel::kInt;
  c.i = v;
  return c;
}

Channel str(std::string v) {
  Channel c;
  c.type = Channel::kString;
  c.s = std::move(v);
  return c;
}

Channel boolean(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}

Channel vec(double x, double y, double z) {
  Channel c;
  c.type = Channel::kColor;
  c.v = {x, y, z};
  return c;
}

void index(Scene* s) {
  s->by_id.clear();
  for (auto& it : s->items) s->by_id[it.id] = &it;
}

// A tiny animated Mandelbulb: power changes with the frame, so a stale film or
// a reused stream is visible in the image as well as in the sample counts.
Scene make_scene(double power) {
  Scene s;
  auto& kern = s.add(1, "KernelSettings", "kernelSettings");
  kern.channel("mode") = str("PathTracer");
  kern.channel("resolution") = str("24x18");
  kern.channel("maxDepth") = integer(2);
  kern.channel("adaptive") = boolean(false);

  auto& cam = s.add(2, "Camera", "camera");
  cam.channel("position") = vec(0.0, 0.0, 4.0);
  cam.channel("target") = vec(0.0, 0.0, 0.0);
  cam.channel("up") = vec(0.0, 1.0, 0.0);
  cam.channel("fov") = flt(40.0);
  cam.channel("fStop") = flt(0.0);

  auto& sun = s.add(3, "SunLight", "sun");
  sun.channel("direction") = vec(-0.4, -1.0, -0.5);
  sun.channel("color") = vec(1.0, 0.96, 0.9);
  sun.channel("intensity") = flt(3.0);

  auto& sky = s.add(4, "SkyLight", "sky");
  sky.channel("skyColor") = vec(0.0, 0.0, 0.0);
  sky.channel("groundColor") = vec(0.0, 0.0, 0.0);
  sky.channel("intensity") = flt(0.0);

  auto& sdf = s.add(5, "OslSdf", "mandelbulb");
  sdf.channel("program") = integer(kSdfMandelbulbProgram);
  sdf.channel("boundsMin") = vec(-1.5, -1.5, -1.5);
  sdf.channel("boundsMax") = vec(1.5, 1.5, 1.5);
  sdf.channel("epsilon") = flt(1e-3);
  sdf.channel("maxSteps") = integer(256);
  sdf.channel("maxDistance") = flt(20.0);
  sdf.channel("power") = flt(power);
  sdf.channel("iterations") = integer(10);
  sdf.channel("center") = vec(0.0, 0.0, 0.0);
  sdf.channel("scale") = flt(1.0);
  sdf.channel("bailout") = flt(2.0);
  sdf.channel("color") = vec(0.55, 0.6, 0.72);
  sdf.channel("roughness") = flt(0.7);
  index(&s);
  return s;
}

struct Capture {
  std::mutex mu;
  int results = 0;
  std::vector<float> linear;
  RenderStats stats;

  void on_result(const RenderResult& r) {
    std::lock_guard<std::mutex> lock(mu);
    ++results;
    linear.assign(r.linear, r.linear + size_t(r.width) * size_t(r.height) * 3);
    stats = r.stats;
  }
};

bool same_image(const std::vector<float>& a, const std::vector<float>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i] != b[i]) return false;
  return true;
}

double image_delta(const std::vector<float>& a, const std::vector<float>& b) {
  if (a.size() != b.size()) return 1e30;
  double delta = 0.0;
  for (size_t i = 0; i < a.size(); ++i)
    delta += std::fabs(double(a[i]) - double(b[i]));
  return delta;
}

}  // namespace

int main() {
  // ── clock math ─────────────────────────────────────────────────────────
  {
    FrameClock c(24.0, 16);
    ok(c.fps() == 24.0 && c.spp() == 16, "clock keeps fps and spp");
    ok(c.frame_at(0.0) == 0, "time zero is frame zero");
    ok(c.frame_at(0.5 / 24.0) == 0, "inside frame zero");
    ok(c.frame_at(1.5 / 24.0) == 1, "inside frame one");
    ok(c.frame_at(5.5 / 24.0) == 5, "frame five");
    ok(c.time_for_frame(24) == 1.0, "frame 24 is one second at 24 fps");
    ok(c.sample_offset_for_frame(3) == 48, "sample offset is frame * spp");

    const FrameTick idle = c.current();
    ok(!idle.advanced && idle.frame == 0 && idle.sample_offset == 0,
       "current() before the first tick is frame zero without advancing");

    const FrameTick first = c.tick(0.0);
    ok(first.advanced && first.frame == 0 && first.sample_offset == 0,
       "the first tick starts frame zero");
    const FrameTick repeat = c.tick(0.01);
    ok(!repeat.advanced && repeat.frame == 0 && repeat.sample_offset == 0,
       "a tick inside the frame does not restart it");
    const FrameTick second = c.tick(1.5 / 24.0);
    ok(second.advanced && second.frame == 1 && second.sample_offset == 16,
       "the next frame advances the stream by spp");
    const FrameTick backwards = c.tick(0.0);
    ok(!backwards.advanced && backwards.frame == 1,
       "time moving backwards never rewinds the frame");
    const FrameTick jumped = c.tick(5.5 / 24.0);
    ok(jumped.advanced && jumped.frame == 5 && jumped.sample_offset == 80,
       "a late tick jumps to the current frame");

    c.reset();
    const FrameTick restarted = c.tick(0.0);
    ok(restarted.advanced && restarted.frame == 0,
       "reset makes the next tick a new frame");

    FrameClock clamped(-4.0, 0);
    ok(clamped.fps() == 1.0 && clamped.spp() == 1,
       "invalid fps/spp clamp to a usable clock");

    FrameClock a(30.0, 8), b(30.0, 8);
    for (int i = 0; i < 8; ++i) {
      const double t = double(i) * 0.04 + 0.001;
      const FrameTick ta = a.tick(t);
      const FrameTick tb = b.tick(t);
      ok(ta.frame == tb.frame && ta.time == tb.time &&
             ta.sample_offset == tb.sample_offset &&
             ta.advanced == tb.advanced,
         "the clock is deterministic");
    }
  }

  // ── one generation per frame, fresh film, frame-keyed stream ───────────
  {
    const int W = 24, H = 18, SPP = 4;
    FrameClock clock(8.0, SPP);
    Capture cap;
    RenderSupervisor supervisor(
        [](const unsigned char*, int, int, const SupervisorStatus&) {},
        [](const SupervisorStatus&) {},
        [&cap](const RenderResult& r) { cap.on_result(r); });

    std::vector<std::vector<float>> frames;
    unsigned first_generation = 0;
    for (int i = 0; i < 3; ++i) {
      const FrameTick tick = clock.tick(double(i) / 8.0 + 0.001);
      ok(tick.advanced && tick.frame == uint64_t(i),
         "each rendered frame is a clock tick");

      Scene scene = make_scene(8.0 + 0.5 * double(i));
      SupervisorConfig cfg;
      cfg.spp = SPP;
      cfg.resolution = "24x18";
      cfg.backend = SupervisorBackend::kCpu;
      cfg.stream_offset = tick.sample_offset;
      cfg.continue_film = false;
      cfg.publish_interval_ms = 0;

      const unsigned gen = supervisor.start(scene, cfg);
      ok(gen != 0, "the frame starts a generation");
      if (i == 0) {
        first_generation = gen;
      } else {
        ok(gen == first_generation + unsigned(i),
           "every frame is exactly one generation");
      }
      supervisor.wait();
      const SupervisorStatus st = supervisor.status();
      ok(st.state == SupervisorState::kDone, "the frame generation finishes");
      ok(st.generation == gen, "status carries the frame generation");
      ok(st.stats.completed_samples == SPP,
         "the frame resolves only its own spp (film reset)");
      ok(st.stats.samples == (long long)SPP * W * H,
         "the frame traces only its own samples");
      ok(st.stats.film_scope == "reset", "the frame film scope is reset");

      std::vector<float> captured;
      {
        std::lock_guard<std::mutex> lock(cap.mu);
        ok(cap.results == i + 1, "one result per frame generation");
        captured = cap.linear;
      }
      ok(captured.size() == size_t(W) * H * 3, "the frame image has extent");

      RenderOptions opt;
      opt.spp = SPP;
      opt.resolution_over = "24x18";
      opt.sample_offset = tick.sample_offset;
      std::vector<float> direct;
      RenderStats direct_stats;
      std::string err;
      ok(render_core(scene, opt, &direct, &direct_stats, &err),
         "the direct oracle frame renders");
      ok(same_image(captured, direct),
         "the frame image matches a direct render at its stream offset");
      ok(direct_stats.samples == (long long)SPP * W * H,
         "the direct frame traces the same sample count");
      frames.push_back(std::move(captured));
    }

    ok(image_delta(frames[0], frames[1]) > 1e-3,
       "an animated uniform changes the next frame");
    ok(image_delta(frames[1], frames[2]) > 1e-3,
       "the third frame is its own image");

    // A repeated tick inside the same frame must not start another generation
    // and must not append samples to the previous film.
    const int results_before = cap.results;
    const unsigned generation_before = supervisor.status().generation;
    const FrameTick repeat = clock.tick(2.0 / 8.0 + 0.002);
    ok(!repeat.advanced && repeat.frame == 2,
       "a repeated tick inside the last frame does not advance");
    ok(supervisor.status().generation == generation_before &&
           cap.results == results_before,
       "a repeated tick starts no generation and emits no result");
  }

  std::printf("frame_clock_smoke: PASS (%d checks)\n", checks);
  return 0;
}
