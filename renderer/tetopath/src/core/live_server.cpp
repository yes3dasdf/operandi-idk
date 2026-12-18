// tetopath — Phase 1 live sidecar implementation.
//
// See include/tetopath/live_server.h and docs/live-render-protocol.md.
#include "tetopath/live_server.h"

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/demo.h"
#include "tetopath/exr.h"
#include "tetopath/gpu.h"
#include "tetopath/image.h"
#include "tetopath/json.h"
#include "tetopath/live.h"
#include "tetopath/outstage.h"
#include "tetopath/post.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
#include "tetopath/supervisor.h"

namespace tetopath {
namespace {

using json::Value;
using json::ValuePtr;
using Clock = std::chrono::steady_clock;

constexpr size_t kMaxControlBytes = 8u * 1024u * 1024u;
constexpr int kFrameWriteTimeoutMs = 250;
constexpr int kControlWriteTimeoutMs = 5000;
constexpr int kLoopPollMs = 100;
constexpr int kDisconnectGraceMs = 2000;

// ── JSON builders ──────────────────────────────────────────────────────────

ValuePtr jnull() { return std::make_shared<Value>(); }

ValuePtr jbool(bool b) {
  auto v = std::make_shared<Value>();
  v->kind = Value::kBool;
  v->b = b;
  return v;
}

ValuePtr jnum(double n) {
  auto v = std::make_shared<Value>();
  v->kind = Value::kNumber;
  v->num = n;
  return v;
}

ValuePtr jstr(const std::string& s) {
  auto v = std::make_shared<Value>();
  v->kind = Value::kString;
  v->str = s;
  return v;
}

ValuePtr jarr(std::vector<ValuePtr> values) {
  auto v = std::make_shared<Value>();
  v->kind = Value::kArray;
  v->arr = std::move(values);
  return v;
}

ValuePtr jobj(std::vector<std::pair<std::string, ValuePtr>> fields) {
  auto v = std::make_shared<Value>();
  v->kind = Value::kObject;
  v->obj = std::move(fields);
  return v;
}

std::string dump_json(const ValuePtr& v) { return json::dump(*v); }

// ── framing ────────────────────────────────────────────────────────────────

void append_u32_le(std::string* out, std::uint32_t v) {
  out->push_back(static_cast<char>(v & 0xff));
  out->push_back(static_cast<char>((v >> 8) & 0xff));
  out->push_back(static_cast<char>((v >> 16) & 0xff));
  out->push_back(static_cast<char>((v >> 24) & 0xff));
}

std::uint32_t read_u32_le(const unsigned char* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

bool write_all(int fd, const void* data, size_t size, int timeout_ms) {
  const unsigned char* p = static_cast<const unsigned char*>(data);
  size_t sent = 0;
  const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  while (sent < size) {
    auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                         deadline - Clock::now())
                         .count();
    if (remaining < 0) return false;
    pollfd pfd{fd, POLLOUT, 0};
    const int ready = ::poll(&pfd, 1, static_cast<int>(remaining));
    if (ready <= 0) return false;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
    const ssize_t n = ::write(fd, p + sent, size - sent);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
      return false;
    }
    if (n == 0) return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

// Reads one length-prefixed control record without blocking forever. A partial
// record is retained between calls so the main loop can service frame limits
// and disconnect checks.
class ControlReader {
 public:
  enum Status { kMessage, kTimeout, kClosed, kTooLarge, kError };

  explicit ControlReader(int fd) : fd_(fd) {}

  Status next(std::string* message, int timeout_ms) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
      if (buffer_.size() >= 4) {
        const std::uint32_t len = read_u32_le(buffer_.data());
        if (len > kMaxControlBytes) return kTooLarge;
        if (buffer_.size() >= 4 + len) {
          message->assign(buffer_.begin() + 4, buffer_.begin() + 4 + len);
          buffer_.erase(buffer_.begin(), buffer_.begin() + 4 + len);
          return kMessage;
        }
      }
      const size_t need = buffer_.size() < 4
                              ? 4 - buffer_.size()
                              : 4 + read_u32_le(buffer_.data()) - buffer_.size();
      auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                           deadline - Clock::now())
                           .count();
      if (remaining <= 0) return kTimeout;
      pollfd pfd{fd_, POLLIN, 0};
      const int ready = ::poll(&pfd, 1, static_cast<int>(remaining));
      if (ready == 0) return kTimeout;
      if (ready < 0) {
        if (errno == EINTR) continue;
        return kError;
      }
      if (pfd.revents & (POLLERR | POLLNVAL)) return kError;
      if (pfd.revents & POLLHUP) {
        // Drain what is already in the buffer; a peer that wrote then closed
        // still delivers a complete message.
        if (buffer_.size() < need) return kClosed;
      }
      unsigned char chunk[4096];
      const size_t want = std::min(need, sizeof chunk);
      const ssize_t n = ::read(fd_, chunk, want);
      if (n < 0) {
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
        return kError;
      }
      if (n == 0) return kClosed;
      buffer_.insert(buffer_.end(), chunk, chunk + static_cast<size_t>(n));
      if (buffer_.size() > 4 + kMaxControlBytes) return kTooLarge;
    }
  }

 private:
  int fd_ = -1;
  std::vector<unsigned char> buffer_;
};

// ── latest-wins publisher ──────────────────────────────────────────────────

class Publisher {
 public:
  explicit Publisher(int fd) : fd_(fd) {}

  ~Publisher() { stop(); }

  void start() {
    std::lock_guard<std::mutex> lock(mu_);
    if (started_) return;
    started_ = true;
    thread_ = std::thread([this] { loop(); });
  }

  void stop() {
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!started_ || stopping_) return;
      stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
  }

  void send_control(std::string record) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (broken_) return;
      control_.push_back(std::move(record));
    }
    cv_.notify_all();
  }

  void send_frame(std::string header, std::vector<unsigned char> payload) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (broken_) return;
      // Latest wins: an unconsumed frame is replaced, never queued.
      if (pending_.valid) ++replaced_;
      pending_.header = std::move(header);
      pending_.payload = std::move(payload);
      pending_.valid = true;
    }
    cv_.notify_all();
  }

  std::uint64_t frames_written() const {
    std::lock_guard<std::mutex> lock(mu_);
    return frames_written_;
  }

  std::uint64_t frames_dropped() const {
    std::lock_guard<std::mutex> lock(mu_);
    return frames_dropped_;
  }

 private:
  struct Frame {
    std::string header;
    std::vector<unsigned char> payload;
    bool valid = false;
  };

  bool write_control(const std::string& json) {
    std::string record;
    record.reserve(4 + json.size());
    append_u32_le(&record, static_cast<std::uint32_t>(json.size()));
    record += json;
    return write_all(fd_, record.data(), record.size(),
                     kControlWriteTimeoutMs);
  }

  bool write_frame(const Frame& frame) {
    std::string record;
    record.reserve(4 + frame.header.size() + frame.payload.size());
    append_u32_le(&record, static_cast<std::uint32_t>(frame.header.size()));
    record += frame.header;
    record.append(reinterpret_cast<const char*>(frame.payload.data()),
                  frame.payload.size());
    return write_all(fd_, record.data(), record.size(), kFrameWriteTimeoutMs);
  }

  void loop() {
    std::unique_lock<std::mutex> lock(mu_);
    for (;;) {
      cv_.wait(lock, [&] {
        return stopping_ || broken_ || !control_.empty() || pending_.valid;
      });
      if (broken_) {
        control_.clear();
        pending_ = Frame{};
        if (stopping_) break;
        cv_.wait(lock, [&] { return stopping_; });
        break;
      }
      if (stopping_ && control_.empty() && !pending_.valid) break;

      std::deque<std::string> controls;
      controls.swap(control_);
      Frame frame = std::move(pending_);
      pending_ = Frame{};
      lock.unlock();

      bool ok = true;
      for (const std::string& control : controls) {
        if (!write_control(control)) {
          ok = false;
          break;
        }
      }
      if (ok && frame.valid) {
        if (write_frame(frame)) {
          ++frames_written_local_;
        } else {
          ++frames_dropped_;
          // A timed-out frame may have written only part of its record, so the
          // stream can no longer be framed. Drop the connection instead of
          // letting the client parse payload bytes as a control record.
          ok = false;
        }
      }

      lock.lock();
      frames_written_ = frames_written_local_;
      if (!ok) broken_ = true;
    }
  }

  int fd_ = -1;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::thread thread_;
  bool started_ = false;
  bool stopping_ = false;
  bool broken_ = false;
  std::deque<std::string> control_;
  Frame pending_;
  std::uint64_t replaced_ = 0;
  std::uint64_t frames_written_ = 0;
  std::uint64_t frames_written_local_ = 0;
  std::uint64_t frames_dropped_ = 0;
};

// ── quality profiles ───────────────────────────────────────────────────────

struct LiveProfile {
  int spp = 64;
  int resolution_percent = 100;
  int film_scale = 1;
  int publish_interval_ms = 30;
  int min_display_samples = 0;
  int preview_low_samples = 16;
  int preview_high_samples = 64;
  int denoise_min_samples = 16;
  double denoise_max_interval = 1.0;
  bool denoise_once = false;
};

const char* quality_name(int stop) {
  switch (stop) {
    case 0: return "draft";
    case 1: return "normal";
    case 2: return "extended";
    case 3: return "high";
  }
  return "normal";
}

int quality_stop(double slider) {
  if (!(slider > 0.0)) return 0;
  // Four stops spread across 0..1, matching the live control surface's slider.
  return std::min(3, static_cast<int>(slider * 3.0 + 0.5));
}

int quality_stop_from_name(const std::string& name) {
  if (name == "draft") return 0;
  if (name == "normal") return 1;
  if (name == "extended") return 2;
  if (name == "high") return 3;
  return -1;
}

LiveProfile profile_for_stop(int stop) {
  LiveProfile p;
  switch (stop) {
    case 0:
      p.spp = 8;
      p.resolution_percent = 50;
      p.publish_interval_ms = 12;
      p.min_display_samples = 0;
      p.preview_low_samples = 8;
      p.preview_high_samples = 8;
      p.denoise_min_samples = 8;
      p.denoise_max_interval = 1.0;
      break;
    case 1:
      p.spp = 64;
      p.publish_interval_ms = 30;
      p.preview_low_samples = 16;
      p.preview_high_samples = 64;
      break;
    case 2:
      p.spp = 256;
      p.publish_interval_ms = 50;
      p.preview_low_samples = 32;
      p.preview_high_samples = 256;
      p.denoise_min_samples = 32;
      break;
    case 3:
      p.spp = 1024;
      p.film_scale = 2;
      p.publish_interval_ms = 100;
      p.preview_low_samples = 64;
      p.preview_high_samples = 1024;
      p.denoise_min_samples = 64;
      p.denoise_max_interval = 2.0;
      break;
    default:
      return profile_for_stop(1);
  }
  return p;
}

// The interaction override always uses the Draft stop.
LiveProfile draft_profile() { return profile_for_stop(0); }

// A quality change may extend the retained film only when the display and
// internal film identity are unchanged. Publish cadence and denoise pacing are
// display-side settings and may change; a proxy or film-scale change restarts.
bool same_film_identity(const LiveProfile& a, const LiveProfile& b) {
  return a.resolution_percent == b.resolution_percent &&
         a.film_scale == b.film_scale;
}

int completed_film_samples(const SupervisorStatus& status) {
  // A convergence stop reports the requested `spp` in `pass` but leaves a
  // shorter resolved film; the stats carry the actual per-pixel count.
  if (status.stats.completed_samples > 0) return status.stats.completed_samples;
  return status.pass;
}

bool can_continue_quality(const LiveProfile& previous, const LiveProfile& next,
                          const SupervisorStatus& status, bool metal_ok) {
  if (!metal_ok) return false;
  if (!same_film_identity(previous, next)) return false;
  if (status.state != SupervisorState::kDone || status.generation == 0) {
    return false;
  }
  const int completed = completed_film_samples(status);
  if (completed <= 0 || completed >= next.spp) return false;
  return next.spp > previous.spp;
}

std::string scale_resolution(const std::string& base, int percent) {
  int w = 0, h = 0;
  if (!parse_resolution(base, &w, &h) || w <= 0 || h <= 0) return "320x240";
  if (percent == 100) return std::to_string(w) + "x" + std::to_string(h);
  const int sw = std::max(1, (w * percent + 50) / 100);
  const int sh = std::max(1, (h * percent + 50) / 100);
  return std::to_string(sw) + "x" + std::to_string(sh);
}

std::uint64_t mix_hash(std::uint64_t h, std::uint64_t v) {
  return (h ^ v) * 1099511628211ull;
}

std::uint64_t plan_key_for(const SceneFingerprint& fp) {
  std::uint64_t h = 1469598103934665603ull;
  h = mix_hash(h, fp.geometry_hash);
  h = mix_hash(h, fp.placement_hash);
  h = mix_hash(h, fp.shading_hash);
  h = mix_hash(h, fp.lights_hash);
  h = mix_hash(h, fp.settings_hash);
  h = mix_hash(h, fp.resolution_hash);
  return h != 0 ? h : 1;
}

std::string directory_with_slash(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) return "";
  return path.substr(0, slash + 1);
}

bool path_has_parent_escape(const std::string& path) {
  size_t start = 0;
  while (start <= path.size()) {
    const size_t slash = path.find('/', start);
    const std::string part =
        path.substr(start, slash == std::string::npos ? std::string::npos
                                                      : slash - start);
    if (part == "..") return true;
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  return false;
}

bool load_scene_file(const std::string& path, Scene* scene, std::string* err) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) {
    if (err) *err = "cannot open " + path;
    return false;
  }
  std::string text;
  char buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
  std::fclose(f);
  if (!scene->parse_from_text(text, err)) return false;
  return true;
}

uint32_t bit_value(LiveBit bit) { return static_cast<uint32_t>(bit); }

uint32_t bits_from_names(const ValuePtr& value) {
  uint32_t bits = 0;
  if (!value || value->kind != Value::kArray) return bits;
  for (const ValuePtr& e : value->arr) {
    if (!e || e->kind != Value::kString) continue;
    const std::string& name = e->str;
    if (name == "geometry") bits |= bit_value(LiveBit::kGeometry);
    else if (name == "placement") bits |= bit_value(LiveBit::kPlacement);
    else if (name == "shading") bits |= bit_value(LiveBit::kShading);
    else if (name == "camera") bits |= bit_value(LiveBit::kCamera);
    else if (name == "navigation") bits |= bit_value(LiveBit::kNavigation);
    else if (name == "light" || name == "lights")
      bits |= bit_value(LiveBit::kLight);
    else if (name == "post") bits |= bit_value(LiveBit::kPost);
    else if (name == "settings") bits |= bit_value(LiveBit::kSettings);
    else if (name == "output") bits |= bit_value(LiveBit::kOutput);
    else if (name == "resolution") bits |= bit_value(LiveBit::kResolution);
    else if (name == "force") bits |= bit_value(LiveBit::kForce);
  }
  return bits;
}

std::string bits_label(uint32_t bits) {
  // Stable protocol order: camera, settings, resolution, shading, lights,
  // geometry, placement, post.
  static const LiveBit order[] = {
      LiveBit::kCamera,     LiveBit::kSettings, LiveBit::kResolution,
      LiveBit::kShading,    LiveBit::kLight,    LiveBit::kGeometry,
      LiveBit::kPlacement,  LiveBit::kPost,     LiveBit::kNavigation,
      LiveBit::kOutput,     LiveBit::kForce,
  };
  std::string out;
  for (LiveBit bit : order) {
    if (((bits & bit_value(bit)) == 0)) continue;
    if (!out.empty()) out += ",";
    out += live_bit_name(bit);
  }
  return out;
}

std::vector<ValuePtr> bits_array(uint32_t bits) {
  static const LiveBit order[] = {
      LiveBit::kCamera,     LiveBit::kSettings, LiveBit::kResolution,
      LiveBit::kShading,    LiveBit::kLight,    LiveBit::kGeometry,
      LiveBit::kPlacement,  LiveBit::kPost,     LiveBit::kNavigation,
      LiveBit::kOutput,     LiveBit::kForce,
  };
  std::vector<ValuePtr> out;
  for (LiveBit bit : order)
    if ((bits & bit_value(bit)) != 0) out.push_back(jstr(live_bit_name(bit)));
  return out;
}

const char* state_name(SupervisorState state) {
  switch (state) {
    case SupervisorState::kIdle: return "idle";
    case SupervisorState::kRendering: return "rendering";
    case SupervisorState::kPaused: return "paused";
    case SupervisorState::kDone: return "stopped";
    case SupervisorState::kFailed: return "error";
  }
  return "idle";
}

bool vec3_from(const ValuePtr& value, Vec3* out) {
  if (!value || value->kind != Value::kArray || value->arr.size() < 3)
    return false;
  for (size_t i = 0; i < 3; ++i)
    if (!value->arr[i] || value->arr[i]->kind != Value::kNumber) return false;
  *out = Vec3{value->arr[0]->num, value->arr[1]->num, value->arr[2]->num};
  return true;
}

Item* kernel_settings(Scene* scene) {
  if (Item* existing = scene->find_first("KernelSettings")) return existing;
  uint64_t next = 1;
  for (const Item& item : scene->items) next = std::max(next, item.id + 1);
  auto& added = scene->add(next, "KernelSettings", "kernelSettings");
  scene->rebuild_index();
  return &added;
}

Channel channel_string(const std::string& value) {
  Channel c;
  c.type = Channel::kString;
  c.s = value;
  return c;
}

Channel channel_float(double value) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = value;
  return c;
}

// ── session ────────────────────────────────────────────────────────────────

class LiveSession {
 public:
  LiveSession(const LiveServerOptions& options, int in_fd, int out_fd)
      : options_(options),
        reader_(in_fd),
        publisher_(out_fd),
        base_resolution_(options.resolution),
        slider_(options.slider) {
    std::string name = options.quality;
    if (name.empty()) name = quality_name(quality_stop(slider_));
    int stop = quality_stop_from_name(name);
    if (stop < 0) stop = quality_stop(slider_);
    slider_ = static_cast<double>(stop) / 3.0;
    set_profile(profile_for_stop(stop));
    if (options.spp > 0) {
      profile_.spp = options.spp;
      active_profile_.spp = options.spp;
    }
    supervisor_ = std::make_unique<RenderSupervisor>(
        [this](const unsigned char* rgb, int w, int h, SupervisorStatus st) {
          on_frame(rgb, w, h, std::move(st));
        },
        [this](SupervisorStatus st) { on_status(std::move(st)); });
    preload_scene();
  }

  ~LiveSession() { shutdown_renderer(); }

  int run() {
    publisher_.start();
    bool quit = false;
    while (!quit) {
      std::string message;
      const ControlReader::Status status =
          reader_.next(&message, kLoopPollMs);
      if (status == ControlReader::kMessage) {
        if (!dispatch(message, &quit)) break;
      } else if (status == ControlReader::kTooLarge) {
        publisher_.send_control(dump_json(jobj({
            {"event", jstr("error")},
            {"code", jstr("message_too_large")},
            {"message", jstr("control record exceeds 8 MiB")},
        })));
        break;
      } else if (status == ControlReader::kClosed ||
                 status == ControlReader::kError) {
        break;
      } else {
        maybe_finish_frame_limit();
      }
    }
    shutdown_renderer();
    publisher_.stop();
    return shutdown_requested_ ? 2 : 0;
  }

 private:
  // ── startup ──────────────────────────────────────────────────────────────
  void preload_scene() {
    if (options_.scene_path.empty()) return;
    std::string err;
    Scene scene;
    if (options_.scene_path == "demo") {
      scene = make_demo_scene();
      base_dir_.clear();
    } else if (options_.scene_path == "materials") {
      scene = make_material_scene();
      base_dir_.clear();
    } else if (!load_scene_file(options_.scene_path, &scene, &err)) {
      preload_error_ = err;
      return;
    } else {
      base_dir_ = directory_with_slash(options_.scene_path);
    }
    scene_ = clone_scene(scene);
    have_scene_ = true;
    fingerprint_ = fingerprint_scene(scene_);
    have_fingerprint_ = true;
    scene_path_ = options_.scene_path;
  }

  void shutdown_renderer() {
    if (!supervisor_) return;
    supervisor_->stop();
  }

  // ── state helpers ────────────────────────────────────────────────────────
  std::string resolved_resolution(const LiveProfile& profile) const {
    return scale_resolution(base_resolution_, profile.resolution_percent);
  }

  SupervisorConfig make_config(const LiveProfile& profile,
                               const std::string& label) {
    SupervisorConfig config;
    config.spp = std::max(1, profile.spp);
    config.resolution = resolved_resolution(profile);
    config.film_scale = profile.film_scale;
    config.publish_interval_ms =
        options_.publish_interval_ms >= 0
            ? options_.publish_interval_ms
            : profile.publish_interval_ms;
    config.min_display_samples = profile.min_display_samples;
    config.preview_low_samples = profile.preview_low_samples;
    config.preview_high_samples = profile.preview_high_samples;
    config.convergence_target = 0.0;
    config.denoise_min_samples = profile.denoise_min_samples;
    config.denoise_max_interval = profile.denoise_max_interval;
    config.denoise_once = profile.denoise_once;
    config.base_dir = base_dir_;
    config.backend = options_.use_cpu ? SupervisorBackend::kCpu
                                      : SupervisorBackend::kMetal;
    // Live sessions opt into environment importance sampling (docs/design/66
    // §6.2): it is unbiased and only changes variance, and the live status
    // names the estimator. The CLI/golden path keeps the historical uniform
    // sphere unless it passes `--environment-is`.
    config.environment_is = true;
    config.allow_cpu_fallback = false;
    config.label = label;
    config.blend_key = ++blend_key_;
    config.start_paused = paused_;
    if (have_fingerprint_) {
      config.plan_key = plan_key_for(fingerprint_);
      config.retain_plan = true;
      config.geometry_key = fingerprint_.geometry_hash;
      config.placement_key = fingerprint_.placement_hash;
      config.shading_key = fingerprint_.shading_hash;
      config.light_key = fingerprint_.lights_hash;
    }
    if (camera_enabled_) {
      config.camera_override = camera_;
      config.camera_override.enabled = true;
    }
    return config;
  }

  void mark_timing() {
    std::lock_guard<std::mutex> lock(mu_);
    generation_started_ = Clock::now();
  }

  void note_start(unsigned generation) {
    std::lock_guard<std::mutex> lock(mu_);
    requested_generation_ =
        std::max<std::uint64_t>(requested_generation_, generation);
    status_generation_ = generation;
  }

  void set_change(uint32_t bits, const std::string& reason) {
    std::lock_guard<std::mutex> lock(mu_);
    change_bits_ = bits;
    change_reason_ = reason;
  }

  void set_display_name(const std::string& name) {
    std::lock_guard<std::mutex> lock(mu_);
    display_name_ = name;
  }

  void set_profile(const LiveProfile& profile) {
    std::lock_guard<std::mutex> lock(mu_);
    profile_ = profile;
    active_profile_ = profile;
  }

  // The slider profile is the user's selection; `active_profile_` describes
  // the generation actually running. A camera preview temporarily swaps in
  // Draft and the settle restores the slider profile without losing it.
  void set_active_profile(const LiveProfile& profile) {
    std::lock_guard<std::mutex> lock(mu_);
    active_profile_ = profile;
  }

  // ── supervisor callbacks ─────────────────────────────────────────────────
  void on_frame(const unsigned char* rgb, int w, int h, SupervisorStatus st) {
    if (!rgb || w <= 0 || h <= 0) return;
    bool accept = false;
    int profile_spp = 64;
    std::string display;
    std::string reason;
    {
      std::lock_guard<std::mutex> lock(mu_);
      // A stale generation can race the request that superseded it: the
      // worker may already be mid-publish when `start`/`start_camera` cancels
      // it, before the caller has observed the new generation number. Never
      // let a frame go backwards on the wire.
      accept = st.generation >= requested_generation_ &&
               st.generation >= delivered_generation_;
      if (accept) {
        delivered_generation_ = st.generation;
        ++frames_published_;
        if (options_.frame_limit > 0 &&
            frames_published_ >= options_.frame_limit) {
          frame_limit_reached_ = true;
        }
      }
      profile_spp = active_profile_.spp;
      display = display_name_;
      reason = change_reason_;
    }
    if (!accept) return;

    const std::string status_json = status_record(st, /*frame=*/true);
    publisher_.send_control(status_json);

    std::vector<unsigned char> rgba(size_t(w) * size_t(h) * 4);
    for (size_t i = 0, n = size_t(w) * size_t(h); i < n; ++i) {
      rgba[i * 4 + 0] = rgb[i * 3 + 0];
      rgba[i * 4 + 1] = rgb[i * 3 + 1];
      rgba[i * 4 + 2] = rgb[i * 3 + 2];
      rgba[i * 4 + 3] = 255;
    }
    std::string header = dump_json(jobj({
        {"generation", jnum(st.generation)},
        {"wipe_count", jnum(static_cast<double>(st.wipe_count))},
        {"blend_key", jnum(static_cast<double>(st.blend_key))},
        {"samples", jnum(st.pass)},
        {"spp", jnum(st.passes > 0 ? st.passes : profile_spp)},
        {"width", jnum(w)},
        {"height", jnum(h)},
        {"display", jstr(display)},
        {"label", jstr(st.label.empty() ? reason : st.label)},
    }));
    publisher_.send_frame(std::move(header), std::move(rgba));
  }

  void on_status(SupervisorStatus st) {
    publisher_.send_control(status_record(st, /*frame=*/false));
  }

  std::string status_record(const SupervisorStatus& st, bool frame) {
    uint32_t bits = 0;
    std::string reason;
    std::uint64_t requested = 0;
    std::uint64_t frames = 0;
    int profile_spp = 64;
    Clock::time_point started{};
    {
      std::lock_guard<std::mutex> lock(mu_);
      bits = change_bits_;
      reason = change_reason_;
      requested = requested_generation_;
      profile_spp = active_profile_.spp;
      started = generation_started_;
    }
    frames = publisher_.frames_dropped();

    const double elapsed_ms =
        st.state == SupervisorState::kIdle
            ? 0.0
            : std::chrono::duration<double, std::milli>(Clock::now() - started)
                  .count();
    double rate = st.stats.samples_per_sec;
    if (rate <= 0.0 && elapsed_ms > 0.0)
      rate = static_cast<double>(st.pass) / (elapsed_ms / 1000.0);
    std::string backend = st.backend;
    if (backend.empty()) backend = options_.use_cpu ? "cpu" : "metal";

    std::vector<std::pair<std::string, ValuePtr>> fields = {
        {"event", jstr("status")},
        {"state", jstr(state_name(st.state))},
        {"generation", jnum(st.generation)},
        {"samples", jnum(st.pass)},
        {"spp", jnum(st.passes > 0 ? st.passes : profile_spp)},
        {"elapsed_ms", jnum(elapsed_ms)},
        {"samples_per_sec", jnum(rate)},
        {"backend", jstr(backend)},
        {"environment", jstr(st.environment)},
        {"label", jstr(st.label.empty() ? reason : st.label)},
        {"change", jobj({
                       {"bits", jarr(bits_array(bits))},
                       {"reason", jstr(reason)},
                   })},
        // Phase 9: classifier output for the running generation. `update_bits`
        // is the raw `LiveBit` mask; `update` names the same domains with the
        // stable protocol labels. `full_update_reason` explains a rejected
        // partial path.
        {"update_bits", jnum(static_cast<double>(st.stats.update_bits))},
        {"update", jarr(bits_array(st.stats.update_bits))},
        {"full_update_reason", st.stats.full_update_reason.empty()
                                   ? jnull()
                                   : jstr(st.stats.full_update_reason)},
        // Phase 4: "continue" names a quality change that extended the retained
        // film; "reset" is a fresh generation.
        {"film_scope", jstr(film_scope_)},
        {"warning", st.warning.empty() ? jnull() : jstr(st.warning)},
        {"error", st.error.empty() ? jnull() : jstr(st.error)},
        // Additive observations used by the headless tests; clients ignore
        // unknown fields (protocol §15).
        {"scene_reused", jbool(st.scene_reused)},
        {"plan_reused", jbool(st.plan_reused)},
        {"wipe_count", jnum(static_cast<double>(st.wipe_count))},
        {"blend_key", jnum(static_cast<double>(st.blend_key))},
        {"requested_generation", jnum(static_cast<double>(requested))},
        {"frames_dropped", jnum(static_cast<double>(frames))},
        {"frame", jbool(frame)},
    };
    return dump_json(jobj(std::move(fields)));
  }

  void maybe_finish_frame_limit() {
    bool reached = false;
    {
      std::lock_guard<std::mutex> lock(mu_);
      reached = frame_limit_reached_;
    }
    if (reached && supervisor_ && supervisor_->running())
      supervisor_->request_stop();
  }

  // ── requests ─────────────────────────────────────────────────────────────
  bool send_ok(const ValuePtr& request) {
    if (!request->has("id")) return true;
    publisher_.send_control(dump_json(jobj({
        {"event", jstr("ok")},
        {"id", request->at("id")},
    })));
    return true;
  }

  void send_error(const ValuePtr& request, const std::string& code,
                  const std::string& message) {
    std::vector<std::pair<std::string, ValuePtr>> fields = {
        {"event", jstr("error")},
        {"code", jstr(code)},
        {"message", jstr(message)},
    };
    if (request && request->has("id"))
      fields.push_back({"id", request->at("id")});
    publisher_.send_control(dump_json(jobj(std::move(fields))));
  }

  bool require_ready(const ValuePtr& request) {
    if (ready_) return true;
    send_error(request, "not_ready", "send hello before any other command");
    return false;
  }

  bool dispatch(const std::string& text, bool* quit) {
    std::string err;
    ValuePtr request = json::parse(text, &err);
    if (!request || !request->is_object()) {
      send_error(nullptr, "bad_message", err.empty() ? "invalid JSON" : err);
      return true;
    }
    const std::string cmd = request->s("cmd");
    if (cmd.empty()) {
      send_error(request, "bad_message", "missing cmd");
      return true;
    }
    if (cmd == "hello") return handle_hello(request);
    if (cmd == "shutdown") {
      send_ok(request);
      shutdown_requested_ = true;
      *quit = true;
      return true;
    }
    if (!require_ready(request)) return true;
    if (cmd == "ping") {
      std::vector<std::pair<std::string, ValuePtr>> fields = {
          {"event", jstr("pong")},
      };
      if (request->has("id")) fields.push_back({"id", request->at("id")});
      publisher_.send_control(dump_json(jobj(std::move(fields))));
      return true;
    }
    if (cmd == "load_scene") return handle_load_scene(request);
    if (cmd == "set_camera") return handle_set_camera(request);
    if (cmd == "set_quality") return handle_set_quality(request);
    if (cmd == "set_post") return handle_set_post(request);
    if (cmd == "pause") {
      if (supervisor_->running()) {
        paused_ = true;
        supervisor_->pause();
      }
      send_ok(request);
      return true;
    }
    if (cmd == "resume") {
      paused_ = false;
      if (supervisor_) supervisor_->resume();
      send_ok(request);
      return true;
    }
    if (cmd == "stop") {
      paused_ = false;
      if (supervisor_->running()) {
        if (supervisor_->status().state == SupervisorState::kPaused)
          supervisor_->resume();
        supervisor_->request_stop();
        supervisor_->wait();
      }
      send_ok(request);
      // The generation may already have been done when `stop` arrived, in
      // which case no worker status follows. Always report the retained
      // terminal state so clients can release their stop latch.
      on_status(supervisor_->status());
      return true;
    }
    if (cmd == "snapshot") return handle_snapshot(request);
    send_error(request, "bad_message", "unknown command '" + cmd + "'");
    return true;
  }

  bool handle_hello(const ValuePtr& request) {
    const int version = static_cast<int>(request->d("version"));
    if (version != 1) {
      send_error(request, "unsupported_version",
                 "protocol version " + std::to_string(version) +
                     " is not supported (expects 1)");
      return true;
    }
    if (!preload_error_.empty()) {
      const std::string err = preload_error_;
      preload_error_.clear();
      send_error(request, "scene_parse_failed", err);
    }

    if (!options_.use_cpu) {
      const GpuInfo info = gpu_info();
      metal_ok_ = info.available;
    } else {
      metal_ok_ = true;
    }
    const std::string backend =
        options_.use_cpu ? "cpu" : (metal_ok_ ? "metal" : "unavailable");
    if (!options_.use_cpu && !metal_ok_)
      send_error(request, "metal_unavailable",
                 "no Metal device; the CPU oracle is not a live backend");
    ready_ = true;
    publisher_.send_control(dump_json(jobj({
        {"event", jstr("ready")},
        {"version", jnum(1)},
        {"backend", jstr(backend)},
        {"pid", jnum(static_cast<double>(::getpid()))},
    })));

    if (have_scene_ && metal_ok_) {
      if (scene_.find_first("KernelSettings")) {
        set_display_name(post_display_name());
      }
      start_scene(bit_value(LiveBit::kForce), "startup");
    }
    return true;
  }

  std::string post_display_name() {
    PostSettings post;
    std::string err;
    if (build_post_settings(scene_, &post, &err)) return post.display;
    return "sRGB";
  }

  void start_scene(uint32_t bits, const std::string& reason) {
    if (!have_scene_) return;
    set_display_name(post_display_name());
    set_change(bits, reason);
    set_active_profile(profile_);
    film_scope_ = "reset";
    const SupervisorConfig config = make_config(profile_, reason);
    mark_timing();
    const unsigned generation = supervisor_->start(scene_, config);
    note_start(generation);
  }

  bool handle_load_scene(const ValuePtr& request) {
    const std::string path = request->s("path");
    if (path.empty()) {
      send_error(request, "bad_message", "load_scene needs path");
      return true;
    }
    if (path_has_parent_escape(path)) {
      send_error(request, "bad_message",
                 "scene path escapes the session directory");
      return true;
    }
    Scene next;
    std::string err;
    if (!load_scene_file(path, &next, &err)) {
      const bool missing = err.find("cannot open") == 0;
      send_error(request, missing ? "scene_not_found" : "scene_parse_failed",
                 err);
      return true;
    }

    const SceneFingerprint next_fp = fingerprint_scene(next);
    const bool reset_film = request->boolean_of("reset_film");
    const std::string reason = request->s("reason");
    uint32_t bits = 0;
    if (request->has("change")) {
      const ValuePtr change = request->at("change");
      if (change && change->is_object()) bits = bits_from_names(change->at("bits"));
    }
    if (bits == 0 && have_fingerprint_) {
      LiveOptions options;
      options.before_extent = last_extent_;
      options.after_extent = parse_extent(config_resolution());
      const LiveDecision decision =
          classify_live_update(fingerprint_, next_fp, options);
      bits = bit_value(decision.bits);
      if (decision.plan == PlanScope::kFull && bits == 0)
        bits = bit_value(LiveBit::kForce);
    } else if (bits == 0) {
      bits = bit_value(LiveBit::kForce);
    }

    const bool same = have_fingerprint_ && next_fp.hash == fingerprint_.hash;
    if (same && !reset_film && bits == 0) {
      send_ok(request);
      return true;
    }

    // Commit the new document before starting so callbacks name the right
    // change and the next classification uses the new baseline.
    scene_ = clone_scene(next);
    have_scene_ = true;
    fingerprint_ = next_fp;
    have_fingerprint_ = true;
    base_dir_ = directory_with_slash(path);
    scene_path_ = path;
    last_extent_ = parse_extent(config_resolution());
    send_ok(request);

    if (reset_film) bits |= bit_value(LiveBit::kForce);
    const std::string label = reason.empty() ? "scene" : reason;
    std::string effective_reason = reason;
    if (effective_reason.empty()) effective_reason = bits_label(bits);

    if (bits == 0) {
      start_scene(bit_value(LiveBit::kForce), effective_reason);
      return true;
    }
    if (bits & bit_value(LiveBit::kForce)) {
      start_scene(bits, effective_reason);
    } else if (bits &
               (bit_value(LiveBit::kGeometry) | bit_value(LiveBit::kPlacement) |
                bit_value(LiveBit::kShading) | bit_value(LiveBit::kLight))) {
      start_scene(bits, effective_reason);
    } else if (bits & (bit_value(LiveBit::kSettings) |
                       bit_value(LiveBit::kResolution))) {
      start_scene(bits, effective_reason);
    } else if (bits & (bit_value(LiveBit::kCamera) |
                       bit_value(LiveBit::kNavigation))) {
      set_change(bits, effective_reason.empty() ? "camera" : effective_reason);
      set_active_profile(profile_);
      film_scope_ = "reset";
      const SupervisorConfig config = make_config(profile_, label);
      mark_timing();
      supervisor_->update_retained_scene(scene_);
      const unsigned generation = supervisor_->start_camera(config);
      note_start(generation);
    } else if (bits & bit_value(LiveBit::kPost)) {
      set_change(bits, effective_reason);
      apply_post_only(effective_reason);
    } else {
      start_scene(bits, effective_reason);
    }
    return true;
  }

  void apply_post_only(const std::string& reason) {
    set_display_name(post_display_name());
    const SupervisorConfig config = make_config(profile_, reason);
    const bool updated = supervisor_->update_post(scene_, config, ++blend_key_);
    if (updated) {
      return;
    }
    int w = 0, h = 0;
    parse_resolution(config.resolution, &w, &h);
    const bool republished = supervisor_->republish_post(scene_, config, w, h);
    if (republished) {
      return;
    }
    // A post-only edit before the first film exists is a normal first render.
    start_scene(bit_value(LiveBit::kPost), reason);
  }

  bool handle_set_camera(const ValuePtr& request) {
    if (!have_scene_) {
      send_error(request, "scene_not_found", "no scene loaded");
      return true;
    }
    Vec3 position = camera_.position;
    Vec3 target = camera_.target;
    Vec3 up = camera_.up;
    const bool has_position = vec3_from(request->at("position"), &position);
    const bool has_target = vec3_from(request->at("target"), &target);
    const bool has_up = vec3_from(request->at("up"), &up);
    if (!has_position || !has_target) {
      send_error(request, "bad_message", "set_camera needs position and target");
      return true;
    }
    camera_.position = position;
    camera_.target = target;
    if (has_up) camera_.up = up;
    if (request->has("fov")) camera_.fov = request->d("fov");
    camera_.enabled = true;
    camera_enabled_ = true;
    const bool preview = request->boolean_of("preview");
    previewing_ = preview;
    const LiveProfile profile = preview ? draft_profile() : profile_;
    send_ok(request);
    set_change(bit_value(LiveBit::kCamera) |
                   (preview ? bit_value(LiveBit::kNavigation) : 0),
               preview ? "camera preview" : "camera");
    set_active_profile(profile);
    film_scope_ = "reset";
    const SupervisorConfig config =
        make_config(profile, preview ? "navigate" : "camera");
    mark_timing();
    const unsigned generation = supervisor_->start_camera(config);
    if (generation == 0) {
      send_error(request, "busy", "no retained scene for a camera restart");
      return true;
    }
    note_start(generation);
    return true;
  }

  bool handle_set_quality(const ValuePtr& request) {
    int stop = quality_stop(slider_);
    if (request->has("quality")) {
      const int named = quality_stop_from_name(request->s("quality"));
      if (named < 0) {
        send_error(request, "bad_message",
                   "unknown quality '" + request->s("quality") + "'");
        return true;
      }
      stop = named;
    } else if (request->has("slider")) {
      stop = quality_stop(request->d("slider"));
    }
    const std::string previous_resolution = base_resolution_;
    if (request->has("resolution")) {
      int w = 0, h = 0;
      if (!parse_resolution(request->s("resolution"), &w, &h)) {
        send_error(request, "bad_message",
                   "invalid resolution '" + request->s("resolution") + "'");
        return true;
      }
      base_resolution_ = request->s("resolution");
    }
    slider_ = static_cast<double>(stop) / 3.0;
    const LiveProfile previous_profile = active_profile_;
    LiveProfile profile = profile_for_stop(stop);
    if (options_.spp > 0) profile.spp = options_.spp;
    const SupervisorStatus before = supervisor_->status();
    const bool continuing =
        have_scene_ && previous_resolution == base_resolution_ &&
        can_continue_quality(previous_profile, profile, before, metal_ok_);
    set_profile(profile);
    if (have_scene_) set_display_name(post_display_name());
    send_ok(request);
    if (!have_scene_ || !metal_ok_) return true;
    const std::string label = std::string("quality ") + quality_name(stop);
    set_change(bit_value(LiveBit::kSettings), label);
    film_scope_ = continuing ? "continue" : "reset";
    SupervisorConfig config = make_config(profile_, label);
    if (continuing) {
      config.continue_film = true;
      config.sample_offset = static_cast<unsigned long long>(
          completed_film_samples(before));
    }
    mark_timing();
    const unsigned generation = supervisor_->start(scene_, config);
    note_start(generation);
    return true;
  }

  bool handle_set_post(const ValuePtr& request) {
    if (!have_scene_) {
      send_error(request, "scene_not_found", "no scene loaded");
      return true;
    }
    Item* kernel = kernel_settings(&scene_);
    if (request->has("display"))
      kernel->channel("display") = channel_string(request->s("display"));
    if (request->has("exposure"))
      kernel->channel("exposure") = channel_float(request->d("exposure"));
    scene_.rebuild_index();
    fingerprint_ = fingerprint_scene(scene_);
    have_fingerprint_ = true;
    set_display_name(post_display_name());
    last_extent_ = parse_extent(config_resolution());
    send_ok(request);
    set_change(bit_value(LiveBit::kPost),
               request->s("reason").empty() ? "post" : request->s("reason"));
    apply_post_only("post");
    return true;
  }

  bool handle_snapshot(const ValuePtr& request) {
    if (!have_scene_) {
      send_error(request, "no_film", "snapshot before a scene was loaded");
      return true;
    }
    const std::string path = request->s("path");
    if (path.empty()) {
      send_error(request, "bad_message", "snapshot needs path");
      return true;
    }
    const bool stop_after = request->boolean_of("stop_after");
    const SupervisorStatus status = supervisor_->status();
    if (status.generation == 0 || status.pass <= 0) {
      send_error(request, "no_film", "snapshot before the first frame");
      return true;
    }

    std::vector<float> linear;
    int w = 0, h = 0;
    std::string err;
    if (!supervisor_->snapshot_film(status.generation, 5000, &linear, &w, &h,
                                    &err)) {
      send_error(request, "no_film", err.empty() ? "no film" : err);
      return true;
    }
    // The copy is taken at a publish boundary, so name the output after the
    // film that was actually copied rather than the pre-copy status.
    const int current_pass = supervisor_->status().pass;
    const int samples =
        current_pass > 0 ? current_pass : std::max(1, status.pass);
    std::string stem = path;
    const char* extensions[] = {".exr", ".png", ".tga"};
    for (const char* ext : extensions) {
      const size_t len = std::strlen(ext);
      if (stem.size() >= len &&
          stem.compare(stem.size() - len, len, ext) == 0) {
        stem.resize(stem.size() - len);
        break;
      }
    }
    // Honor a caller-provided `_<samples>spp` suffix; otherwise append the
    // resolved sample count so repeated saves do not overwrite each other.
    bool has_samples_suffix = false;
    if (stem.size() > 5 && stem.compare(stem.size() - 3, 3, "spp") == 0) {
      size_t i = stem.size() - 3;
      bool digits = false;
      while (i > 0 && stem[i - 1] >= '0' && stem[i - 1] <= '9') {
        digits = true;
        --i;
      }
      has_samples_suffix = digits && i > 0 && stem[i - 1] == '_';
    }
    const std::string base =
        has_samples_suffix ? stem
                           : stem + "_" + std::to_string(samples) + "spp";

    std::vector<std::string> paths;
    const std::string format =
        request->s("format").empty() ? "exr+png" : request->s("format");
    auto wants = [&](const std::string& name) {
      return format.find(name) != std::string::npos;
    };
    if (wants("exr")) {
      const std::string out = base + ".exr";
      AovPlan plan;
      plan.beauty_path = out;
      plan.passes.push_back({kAovBeauty, out});
      RenderFrame frame;
      frame.linear = linear.data();
      frame.width = w;
      frame.height = h;
      std::string note;
      if (!write_render_files(scene_, plan, frame, &note, &err)) {
        send_error(request, "save_failed", err);
        return true;
      }
      paths.push_back(out);
    }
    if (wants("png") || wants("tga")) {
      PostSettings post;
      if (!build_post_settings(scene_, &post, &err)) {
        send_error(request, "save_failed", err);
        return true;
      }
      if (post_requires_depth(post)) {
        send_error(request, "save_failed",
                   "Fog requires the depth pass, which the control-socket "
                   "snapshot does not retain; save through the render "
                   "supervisor or disable Fog");
        return true;
      }
      std::vector<unsigned char> bytes(size_t(w) * size_t(h) * 3);
      apply_post(linear.data(), w, h, post, bytes.data());
      if (wants("png")) {
        const std::string out = base + ".png";
        if (!write_png(out, w, h, bytes.data(), &err)) {
          send_error(request, "save_failed", err);
          return true;
        }
        paths.push_back(out);
      }
      if (wants("tga")) {
        const std::string out = base + ".tga";
        if (!write_tga(out, w, h, bytes.data(), &err)) {
          send_error(request, "save_failed", err);
          return true;
        }
        paths.push_back(out);
      }
    }
    if (paths.empty()) {
      send_error(request, "bad_message", "unknown snapshot format '" + format +
                                             "'");
      return true;
    }

    if (stop_after) {
      // `Save Render` is a clean end: let the worker finish the current batch
      // so the retained film and the terminal status describe the same
      // generation. This mirrors the `stop` command rather than tearing the
      // worker down mid-publish.
      paused_ = false;
      if (supervisor_->running()) {
        if (supervisor_->status().state == SupervisorState::kPaused)
          supervisor_->resume();
        supervisor_->request_stop();
        supervisor_->wait();
        on_status(supervisor_->status());
      }
    }

    std::vector<ValuePtr> path_values;
    for (const std::string& p : paths) path_values.push_back(jstr(p));
    std::vector<std::pair<std::string, ValuePtr>> fields = {
        {"event", jstr("saved")},
        {"samples", jnum(samples)},
        {"paths", jarr(std::move(path_values))},
        {"stopped", jbool(stop_after)},
    };
    if (request->has("id")) fields.push_back({"id", request->at("id")});
    publisher_.send_control(dump_json(jobj(std::move(fields))));
    return true;
  }

  LiveExtent parse_extent(const std::string& text) const {
    LiveExtent extent;
    parse_resolution(text, &extent.width, &extent.height);
    return extent;
  }

  std::string config_resolution() const {
    return resolved_resolution(profile_);
  }

  LiveServerOptions options_;
  ControlReader reader_;
  Publisher publisher_;
  std::unique_ptr<RenderSupervisor> supervisor_;

  Scene scene_;
  bool have_scene_ = false;
  SceneFingerprint fingerprint_;
  bool have_fingerprint_ = false;
  std::string base_dir_;
  std::string scene_path_;
  LiveExtent last_extent_;
  std::string preload_error_;

  std::string base_resolution_;
  LiveProfile profile_;
  LiveProfile active_profile_;
  double slider_ = 1.0 / 3.0;
  bool ready_ = false;
  bool metal_ok_ = false;
  bool paused_ = false;
  bool previewing_ = false;
  bool shutdown_requested_ = false;
  CameraOverride camera_;
  bool camera_enabled_ = false;
  std::string display_name_ = "sRGB";
  // "continue" when the current generation extended a retained film.
  std::string film_scope_ = "reset";
  std::uint64_t blend_key_ = 0;

  mutable std::mutex mu_;
  std::uint64_t requested_generation_ = 0;
  std::uint64_t status_generation_ = 0;
  std::uint64_t delivered_generation_ = 0;
  Clock::time_point generation_started_{};
  uint32_t change_bits_ = 0;
  std::string change_reason_;
  int frames_published_ = 0;
  bool frame_limit_reached_ = false;
};

// ── transport setup ────────────────────────────────────────────────────────

int accept_with_timeout(int listen_fd, int timeout_ms, std::string* err) {
  pollfd pfd{listen_fd, POLLIN, 0};
  const int ready = ::poll(&pfd, 1, timeout_ms);
  if (ready <= 0) {
    if (err) *err = ready == 0 ? "timeout" : "poll failed";
    return -1;
  }
  if (pfd.revents & (POLLERR | POLLNVAL)) {
    if (err) *err = "listen socket error";
    return -1;
  }
  return ::accept(listen_fd, nullptr, nullptr);
}

int make_listener(const std::string& path, std::string* err) {
  ::unlink(path.c_str());
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    if (err) *err = std::string("socket: ") + std::strerror(errno);
    return -1;
  }
  sockaddr_un addr;
  std::memset(&addr, 0, sizeof addr);
  addr.sun_family = AF_UNIX;
  if (path.size() >= sizeof addr.sun_path) {
    if (err) *err = "socket path is too long";
    ::close(fd);
    return -1;
  }
  std::strcpy(addr.sun_path, path.c_str());
  if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
    if (err) *err = "bind: " + std::string(std::strerror(errno));
    ::close(fd);
    return -1;
  }
  ::chmod(path.c_str(), 0600);
  if (::listen(fd, 1) != 0) {
    if (err) *err = "listen: " + std::string(std::strerror(errno));
    ::close(fd);
    return -1;
  }
  return fd;
}

}  // namespace

int run_live_server(const LiveServerOptions& options) {
  ::signal(SIGPIPE, SIG_IGN);

  LiveServerOptions opts = options;
  if (opts.frame_limit == 0) {
    if (const char* env = std::getenv("TETOPATH_LIVE_FRAME_LIMIT")) {
      const int value = std::atoi(env);
      if (value > 0) opts.frame_limit = value;
    }
  }
  if (opts.publish_interval_ms < 0) {
    if (const char* env = std::getenv("TETOPATH_LIVE_PUBLISH_MS")) {
      const int value = std::atoi(env);
      if (value >= 0) opts.publish_interval_ms = value;
    }
  }

  if (opts.input_fd >= 0 && opts.output_fd >= 0) {
    LiveSession session(opts, opts.input_fd, opts.output_fd);
    return session.run();
  }
  if (opts.socket_path.empty()) {
    std::fprintf(stderr, "error: live needs --socket or --stdio\n");
    return 2;
  }
  std::string err;
  const int listen_fd = make_listener(opts.socket_path, &err);
  if (listen_fd < 0) {
    std::fprintf(stderr, "error: %s\n", err.c_str());
    return 1;
  }
  int client_fd = accept_with_timeout(listen_fd, 10000, &err);
  if (client_fd < 0) {
    std::fprintf(stderr, "error: accept: %s\n", err.c_str());
    ::close(listen_fd);
    ::unlink(opts.socket_path.c_str());
    return 1;
  }
  for (;;) {
    int result = 0;
    {
      LiveSession session(opts, client_fd, client_fd);
      result = session.run();
    }
    ::close(client_fd);
    // A clean shutdown ends the process. A disconnect keeps the listener open
    // for the protocol's 2 s reconnect grace; a new connection starts a fresh
    // session (the retained film belongs to the old transport).
    if (result == 2) break;
    client_fd = accept_with_timeout(listen_fd, kDisconnectGraceMs, &err);
    if (client_fd < 0) break;
  }
  ::close(listen_fd);
  ::unlink(opts.socket_path.c_str());
  return 0;
}

}  // namespace tetopath
