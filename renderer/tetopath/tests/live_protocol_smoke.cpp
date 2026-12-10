// tetopath — Phase 1 live sidecar gate.
//
// Speaks the real framed protocol over a socketpair against an in-process
// `run_live_server`: handshake, load, progressive frames, camera restart,
// shading restart, post republish, pause/resume, stale-generation monotonicity,
// stop and shutdown.
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/gpu.h"
#include "tetopath/json.h"
#include "tetopath/live_server.h"
#include "tetopath/scene.h"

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

void put_u32(std::string* out, std::uint32_t v) {
  out->push_back(static_cast<char>(v & 0xff));
  out->push_back(static_cast<char>((v >> 8) & 0xff));
  out->push_back(static_cast<char>((v >> 16) & 0xff));
  out->push_back(static_cast<char>((v >> 24) & 0xff));
}

std::uint32_t get_u32(const unsigned char* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

bool read_exact(int fd, void* data, size_t size, int timeout_ms) {
  unsigned char* p = static_cast<unsigned char*>(data);
  size_t got = 0;
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeout_ms);
  while (got < size) {
    auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                         deadline - std::chrono::steady_clock::now())
                         .count();
    if (remaining <= 0) return false;
    pollfd pfd{fd, POLLIN, 0};
    const int ready = ::poll(&pfd, 1, static_cast<int>(remaining));
    if (ready <= 0) return false;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
      // A peer can close after writing; still drain the requested bytes.
      if (pfd.revents & (POLLERR | POLLNVAL)) return false;
    }
    const ssize_t n = ::read(fd, p + got, size - got);
    if (n < 0) return false;
    if (n == 0) return false;
    got += static_cast<size_t>(n);
  }
  return true;
}

bool send_json(int fd, const std::string& json) {
  std::string record;
  put_u32(&record, static_cast<std::uint32_t>(json.size()));
  record += json;
  size_t sent = 0;
  while (sent < record.size()) {
    const ssize_t n = ::write(fd, record.data() + sent, record.size() - sent);
    if (n <= 0) return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

struct Record {
  json::ValuePtr value;
  std::string json;
  std::vector<unsigned char> payload;
  bool is_frame = false;
  int width = 0;
  int height = 0;
};

bool read_record(int fd, Record* record, int timeout_ms) {
  unsigned char len_bytes[4];
  if (!read_exact(fd, len_bytes, 4, timeout_ms)) return false;
  const std::uint32_t len = get_u32(len_bytes);
  if (len > 8u * 1024u * 1024u) return false;
  std::string text(len, '\0');
  if (!read_exact(fd, text.data(), len, timeout_ms)) return false;
  std::string err;
  json::ValuePtr value = json::parse(text, &err);
  if (!value || !value->is_object()) return false;
  record->value = value;
  record->json = std::move(text);
  record->payload.clear();
  record->is_frame = !value->has("event");
  if (record->is_frame) {
    const int w = static_cast<int>(value->d("width"));
    const int h = static_cast<int>(value->d("height"));
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return false;
    record->width = w;
    record->height = h;
    record->payload.resize(size_t(w) * size_t(h) * 4);
    if (!read_exact(fd, record->payload.data(), record->payload.size(),
                    timeout_ms))
      return false;
  }
  return true;
}

bool event_is(const Record& record, const char* name) {
  return !record.is_frame && record.value->s("event") == name;
}

bool write_text(const std::string& path, const std::string& text) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  std::fclose(f);
  return ok;
}

bool load_text_scene(const std::string& path, Scene* scene) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  std::string text;
  char buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
  std::fclose(f);
  std::string err;
  return scene->parse_from_text(text, &err);
}

}  // namespace

int main() {
  const GpuInfo gpu = gpu_info();
  if (!gpu.available) {
    std::printf("SKIP live_protocol_smoke: Metal is unavailable\n");
    return 0;
  }

  char cwd[4096];
  ok(::getcwd(cwd, sizeof cwd) != nullptr, "getcwd");
  const std::string scene_path =
      std::string(cwd) + "/build/live_protocol_smoke.mrx";
  {
    Scene scene = make_demo_scene();
    // The demo kernel converges in ~64 spp with adaptive sampling on, which
    // ends a generation before the late protocol commands arrive. This gate
    // needs a generation that stays open, so disable the per-pixel gate and
    // rely on the explicit sample budget below.
    if (Item* kernel = scene.find_first("KernelSettings")) {
      kernel->channel("adaptive").type = Channel::kBool;
      kernel->channel("adaptive").b = false;
    }
    ok(write_text(scene_path, scene.dump_to_text() + "\n"),
       "write the live fixture scene");
  }

  int fds[2];
  ok(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "socketpair");
  const int server_fd = fds[0];
  const int client_fd = fds[1];

  LiveServerOptions options;
  options.input_fd = server_fd;
  options.output_fd = server_fd;
  options.resolution = "48x36";
  // A long finite budget at 48x36: late commands (camera/post/pause) must still
  // find a running generation. There is no infinite profile to hold it open.
  options.quality = "high";
  options.spp = 16384;
  options.slider = 0.25;
  options.publish_interval_ms = 10;
  options.frame_limit = 0;

  int server_result = -1;
  std::thread server([&] { server_result = run_live_server(options); });

  // ── handshake ───────────────────────────────────────────────────────────
  ok(send_json(client_fd,
               "{\"cmd\":\"hello\",\"version\":1,\"client\":\"live_protocol_smoke\"}"),
     "send hello");
  {
    Record record;
    ok(read_record(client_fd, &record, 10000), "read ready");
    ok(event_is(record, "ready"), "handshake replies ready");
    ok(static_cast<int>(record.value->d("version")) == 1, "ready version is 1");
    ok(record.value->s("backend") == "metal", "ready names the metal backend");
  }

  // ── load + progressive frames ───────────────────────────────────────────
  ok(send_json(client_fd,
               "{\"cmd\":\"load_scene\",\"id\":1,\"path\":\"" + scene_path +
                   "\",\"reason\":\"startup\","
                   "\"change\":{\"bits\":[\"force\"],\"reason\":\"startup\"}}"),
     "send load_scene");

  int frames = 0;
  int generation = 0;
  int samples_seen = 0;
  bool saw_ok = false;
  std::vector<int> frame_generations;
  while (frames < 4 && checks < 1000) {
    Record record;
    ok(read_record(client_fd, &record, 15000), "read load frames");
    if (event_is(record, "ok")) {
      ok(static_cast<int>(record.value->d("id")) == 1, "load ok echoes id");
      saw_ok = true;
      continue;
    }
    if (record.is_frame) {
      ++frames;
      const int g = static_cast<int>(record.value->d("generation"));
      const int s = static_cast<int>(record.value->d("samples"));
      ok(g > 0, "frame names a generation");
      ok(static_cast<int>(record.payload.size()) ==
             record.width * record.height * 4,
         "frame payload is width*height*RGBA");
      ok(record.value->s("display") == "sRGB", "frame names the display space");
      generation = g;
      samples_seen = s;
      frame_generations.push_back(g);
    }
  }
  ok(saw_ok, "load_scene acknowledged");
  ok(frames >= 4, "at least four progressive frames");
  ok(samples_seen > 0, "progressive frames carry a sample count");

  // ── camera-only restart (no scene reload) ───────────────────────────────
  const int before_camera = generation;
  ok(send_json(client_fd,
               "{\"cmd\":\"set_camera\",\"id\":2,"
               "\"position\":[2.5,1.8,5.0],\"target\":[0,0.6,0],"
               "\"up\":[0,1,0],\"fov\":38.0,\"preview\":false}"),
     "send set_camera");
  bool camera_frame = false;
  bool camera_status_seen = false;
  for (int i = 0; i < 200 && !camera_frame; ++i) {
    Record record;
    ok(read_record(client_fd, &record, 15000), "read camera restart");
    if (!record.is_frame && event_is(record, "status")) {
      const int g = static_cast<int>(record.value->d("generation"));
      if (g > before_camera) {
        camera_status_seen = true;
        ok(record.value->boolean_of("scene_reused"),
           "camera restart reuses the retained scene");
        const json::ValuePtr change = record.value->at("change");
        ok(change && change->is_object(), "camera status carries change");
        const json::ValuePtr bits = change->at("bits");
        bool has_camera = false;
        if (bits && bits->kind == json::Value::kArray) {
          for (const json::ValuePtr& bit : bits->arr)
            if (bit->kind == json::Value::kString && bit->str == "camera")
              has_camera = true;
        }
        ok(has_camera, "camera restart is classified as a camera change");
        ok(record.value->has("update_bits"),
           "status carries the raw classifier mask");
        ok(record.value->has("full_update_reason"),
           "status carries the full-update reason");
        const json::ValuePtr update = record.value->at("update");
        bool update_camera = false;
        if (update && update->kind == json::Value::kArray) {
          for (const json::ValuePtr& bit : update->arr)
            if (bit->kind == json::Value::kString &&
                (bit->str == "camera" || bit->str == "navigation"))
              update_camera = true;
        }
        ok(update_camera, "classifier update names the camera domain");
      }
    } else if (record.is_frame) {
      const int g = static_cast<int>(record.value->d("generation"));
      if (g > before_camera) {
        camera_frame = true;
        generation = g;
        frame_generations.push_back(g);
      }
    }
  }
  ok(camera_status_seen, "camera restart published a status");
  ok(camera_frame, "camera restart published a frame");
  ok(generation > before_camera, "camera restart advanced the generation");

  // ── shading edit: full restart with a new film ──────────────────────────
  {
    Scene edited;
    ok(load_text_scene(scene_path, &edited), "reload the fixture");
    Item* sphere = edited.find_first("Sphere");
    ok(sphere != nullptr, "fixture has a sphere");
    Channel& color = sphere->channel("color");
    color.type = Channel::kColor;
    color.v = Vec3{0.15, 0.75, 0.25};
    ok(write_text(scene_path, edited.dump_to_text() + "\n"),
       "write the shading edit");
  }
  const int before_shading = generation;
  ok(send_json(client_fd,
               "{\"cmd\":\"load_scene\",\"id\":3,\"path\":\"" + scene_path +
                   "\",\"reason\":\"material Sphere\"}"),
     "send shading load_scene");
  bool shading_status = false;
  bool shading_frame = false;
  for (int i = 0; i < 300 && !shading_frame; ++i) {
    Record record;
    ok(read_record(client_fd, &record, 15000), "read shading restart");
    if (!record.is_frame && event_is(record, "status")) {
      const int g = static_cast<int>(record.value->d("generation"));
      if (g > before_shading) {
        const json::ValuePtr change = record.value->at("change");
        const json::ValuePtr bits =
            change && change->is_object() ? change->at("bits") : nullptr;
        bool has_shading = false;
        if (bits && bits->kind == json::Value::kArray) {
          for (const json::ValuePtr& bit : bits->arr)
            if (bit->kind == json::Value::kString && bit->str == "shading")
              has_shading = true;
        }
        if (has_shading) {
          shading_status = true;
          ok(!record.value->boolean_of("scene_reused"),
             "shading restart clones the scene");
        }
      }
    } else if (record.is_frame) {
      const int g = static_cast<int>(record.value->d("generation"));
      if (g > before_shading) {
        shading_frame = true;
        generation = g;
        frame_generations.push_back(g);
      }
    }
  }
  ok(shading_status, "shading edit classified as a shading restart");
  ok(shading_frame, "shading edit published a frame");
  ok(generation > before_shading, "shading edit advanced the generation");

  // ── post republish: same generation, new blend key ──────────────────────
  const int before_post = generation;
  ok(send_json(client_fd,
               "{\"cmd\":\"set_post\",\"id\":4,\"display\":\"ACES\","
               "\"exposure\":1.1}"),
     "send set_post");
  bool post_frame = false;
  double post_blend = 0;
  for (int i = 0; i < 300 && !post_frame; ++i) {
    Record record;
    ok(read_record(client_fd, &record, 15000), "read post republish");
    if (record.is_frame) {
      const int g = static_cast<int>(record.value->d("generation"));
      ok(g <= before_post, "post republish does not start a new generation");
      post_frame = true;
      generation = g;
      post_blend = record.value->d("blend_key");
      ok(record.value->s("display") == "ACES",
         "post frame uses the new display transform");
    }
  }
  ok(post_frame, "post edit republished a frame");
  ok(post_blend > 0, "post republish carries a blend key");

  // ── pause / resume ──────────────────────────────────────────────────────
  ok(send_json(client_fd, "{\"cmd\":\"pause\",\"id\":5}"), "send pause");
  bool paused = false;
  for (int i = 0; i < 200 && !paused; ++i) {
    Record record;
    ok(read_record(client_fd, &record, 15000), "read pause");
    if (!record.is_frame && event_is(record, "status") &&
        record.value->s("state") == "paused")
      paused = true;
  }
  ok(paused, "pause reports the paused state");
  ok(send_json(client_fd, "{\"cmd\":\"resume\",\"id\":6}"), "send resume");
  ok(send_json(client_fd, "{\"cmd\":\"ping\",\"id\":7}"), "send ping");
  bool resumed = false;
  bool pong = false;
  for (int i = 0; i < 200 && (!resumed || !pong); ++i) {
    Record record;
    ok(read_record(client_fd, &record, 15000), "read resume/ping");
    if (!record.is_frame && event_is(record, "pong")) pong = true;
    if (!record.is_frame && event_is(record, "status") &&
        record.value->s("state") == "rendering")
      resumed = true;
  }
  ok(resumed, "resume reports rendering");
  ok(pong, "ping replies pong");

  // ── no stale generation after the newest restart ─────────────────────────
  int max_generation = 0;
  for (int g : frame_generations) {
    ok(g >= max_generation, "frame generations never go backwards");
    max_generation = g;
  }

  // ── snapshot: resolve the live film and write EXR + PNG ─────────────────
  const std::string snapshot_base =
      std::string(cwd) + "/build/live_protocol_snapshot";
  ok(send_json(client_fd,
               "{\"cmd\":\"snapshot\",\"id\":8,\"path\":\"" + snapshot_base +
                   ".exr\",\"format\":\"exr+png\"}"),
     "send snapshot");
  bool saved = false;
  std::vector<std::string> saved_paths;
  for (int i = 0; i < 300 && !saved; ++i) {
    Record record;
    ok(read_record(client_fd, &record, 15000), "read snapshot");
    if (!record.is_frame && event_is(record, "saved")) {
      saved = true;
      const json::ValuePtr paths = record.value->at("paths");
      ok(paths && paths->kind == json::Value::kArray, "saved lists paths");
      for (const json::ValuePtr& path : paths->arr)
        if (path && path->kind == json::Value::kString)
          saved_paths.push_back(path->str);
    }
  }
  ok(saved, "snapshot reports saved");
  ok(saved_paths.size() == 2, "snapshot writes EXR and PNG");
  for (const std::string& path : saved_paths) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    ok(f != nullptr, "snapshot output exists");
    std::fclose(f);
    ::unlink(path.c_str());
  }

  // ── stop + shutdown ─────────────────────────────────────────────────────
  ok(send_json(client_fd, "{\"cmd\":\"stop\",\"id\":9}"), "send stop");
  bool stopped = false;
  for (int i = 0; i < 300 && !stopped; ++i) {
    Record record;
    ok(read_record(client_fd, &record, 15000), "read stop");
    if (!record.is_frame && event_is(record, "status") &&
        record.value->s("state") == "stopped")
      stopped = true;
  }
  ok(stopped, "stop reports the stopped state");

  ok(send_json(client_fd, "{\"cmd\":\"shutdown\",\"id\":10}"), "send shutdown");
  bool shutdown_ok = false;
  for (int i = 0; i < 100 && !shutdown_ok; ++i) {
    Record record;
    if (!read_record(client_fd, &record, 5000)) break;
    if (event_is(record, "ok") && static_cast<int>(record.value->d("id")) == 10)
      shutdown_ok = true;
  }
  ok(shutdown_ok, "shutdown acknowledged");

  server.join();
  ::close(client_fd);
  ok(server_result == 2, "sidecar exits cleanly after shutdown");
  ::unlink(scene_path.c_str());

  std::printf("live_protocol_smoke: %d checks passed (%d frames observed)\n",
              checks, frames);
  return 0;
}
