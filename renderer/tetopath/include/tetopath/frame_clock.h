// tetopath — frame-discrete animation clock (docs/design/29 §6.6, M0b).
//
// One tick is one frame and one supervisor generation. The clock does not run
// renders itself: the app or CLI owns the timer, calls `tick(elapsed_seconds)`
// when the frame boundary is due, and starts a fresh generation for an
// `advanced` tick. Accumulation never crosses a frame:
//
//   - the per-frame sample stream is `frame * spp + sample`, so the stream key
//     is `(frame_index, pixel, sample)` and two frames cannot share samples;
//   - the caller starts a full generation (`continue_film` stays false), so the
//     film is reset at every frame boundary;
//   - a late timer callback jumps to the current frame instead of replaying the
//     skipped frames, because frame-discrete animation has no shutter or
//     catch-up queue in this slice.
//
// The clock is deterministic and has no wall-clock dependency: pass elapsed
// seconds from any monotonic source. The same frame always yields the same
// time and sample offset. Configure `fps`/`spp` once per sequence: changing
// `spp` mid-sequence changes the stream key of later frames.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tetopath {

struct FrameTick {
  uint64_t frame = 0;
  double time = 0.0;           // seconds since frame 0: frame / fps
  uint64_t sample_offset = 0;  // frame * spp, the first stream of this frame
  bool advanced = false;       // true on the first tick and every new frame
};

class FrameClock {
 public:
  FrameClock() = default;
  explicit FrameClock(double fps, int spp = 16) { configure(fps, spp); }

  void configure(double fps, int spp) {
    set_fps(fps);
    set_spp(spp);
  }

  void set_fps(double fps) { fps_ = fps > 0.0 ? fps : 1.0; }
  void set_spp(int spp) { spp_ = spp > 0 ? spp : 1; }
  double fps() const { return fps_; }
  int spp() const { return spp_; }

  // Frame index at an elapsed time. Negative times clamp to frame 0; the
  // mapping is floor(elapsed * fps), so a time inside frame N returns N.
  uint64_t frame_at(double elapsed_seconds) const {
    const double frames =
        std::floor(std::max(0.0, elapsed_seconds) * fps_);
    // Keep the sample-offset multiply representable for absurd inputs.
    const double cap = 9.0e18 / double(spp_);
    if (!(frames < cap)) return uint64_t(cap);
    return uint64_t(frames);
  }

  double time_for_frame(uint64_t frame) const {
    return double(frame) / fps_;
  }

  uint64_t sample_offset_for_frame(uint64_t frame) const {
    return frame * uint64_t(spp_);
  }

  // The current frame without advancing. `advanced` is always false; a caller
  // that has not ticked yet sees frame 0.
  FrameTick current() const { return make_tick(frame_, false); }

  // Advances to the frame containing `elapsed_seconds`. Repeated calls inside
  // one frame return `advanced == false` and the same tick. Time moving
  // backwards never rewinds the frame.
  FrameTick tick(double elapsed_seconds) {
    const uint64_t target = frame_at(elapsed_seconds);
    const bool advanced = !started_ || target > frame_;
    if (advanced) {
      frame_ = target;
      started_ = true;
    }
    return make_tick(frame_, advanced);
  }

  // Returns to the first frame. The next tick is advanced even at time zero,
  // so a new sequence always starts with a generation.
  void reset() {
    frame_ = 0;
    started_ = false;
  }

 private:
  FrameTick make_tick(uint64_t frame, bool advanced) const {
    FrameTick t;
    t.frame = frame;
    t.time = time_for_frame(frame);
    t.sample_offset = sample_offset_for_frame(frame);
    t.advanced = advanced;
    return t;
  }

  double fps_ = 24.0;
  int spp_ = 16;
  uint64_t frame_ = 0;
  bool started_ = false;
};

}  // namespace tetopath
