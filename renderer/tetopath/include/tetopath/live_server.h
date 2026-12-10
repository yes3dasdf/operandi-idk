// tetopath — Phase 1 live sidecar.
//
// A long-lived process that owns one `RenderSupervisor` and one `LiveWatch`
// and speaks the line-framed protocol in docs/live-render-protocol.md:
//
//   control: [u32 LE json_len][json]
//   frames:  [u32 LE header_len][header JSON][RGBA8 payload]
//
// The sidecar is portable C++ (Unix domain socket + poll/write); it does not
// own the UI, scene export or command registry. Those stay in teto-app, which
// sends `load_scene` with an already-exported `.mrx`.
//
// The render worker never waits on the client: frames go through a latest-wins
// publisher thread, control events stay ordered with frames, and a frame write
// that blocks for more than 250 ms is dropped and counted.
#pragma once

#include <string>

namespace tetopath {

struct LiveServerOptions {
  // Socket transport (normal app path). Empty means the caller supplies fds.
  std::string socket_path;
  // Scene preloaded at startup. `demo` or `materials` select the built-in
  // fixture; anything else is parsed as a `.mrx` path.
  std::string scene_path;
  // Base output resolution. Draft scales this by 50%.
  std::string resolution = "320x240";
  // 0 = use the quality slider. An explicit spp overrides the profile budget.
  int spp = 0;
  // Quality slider / named stop (draft, normal, extended, high).
  double slider = 1.0 / 3.0;
  std::string quality;
  // Test-only CPU oracle selection. The app path never selects it: Metal is
  // the only live backend and an unavailable device is a named error.
  bool use_cpu = false;
  // Test hooks (also read from TETOPATH_LIVE_* env when left at 0/-1):
  // finish the generation after N published frames, and override the profile
  // publish interval.
  int frame_limit = 0;
  int publish_interval_ms = -1;
  // In-process transport for tests: use these connected fds instead of a
  // socket listener.
  int input_fd = -1;
  int output_fd = -1;
};

// Runs one live session. Blocks until `shutdown`, a closed connection (after
// the 2 s reconnect grace), or a transport error. Returns 0 on a clean exit and
// a non-zero value when the socket or scene could not be set up.
int run_live_server(const LiveServerOptions& options);

}  // namespace tetopath
