// tetopath — Phase 5e file stage.
//
// The supervisor owns backend selection, transport, post, and lifecycle. This
// stage owns only the last handoff: final linear frame + data passes -> files.
// It is portable, does not print, and does not select a backend, so the CLI and
// a future batch path share one output policy.
//
// Contract: docs/design/11-cli-output.md §3.
#pragma once
#include <string>

#include "tetopath/aov.h"
#include "tetopath/scene.h"

namespace tetopath {

// Final linear frame from a completed generation. The pointers are borrowed
// and must stay alive for the duration of `write_render_files`.
struct RenderFrame {
  const float* linear = nullptr;  // width*height*3 interleaved HDR
  int width = 0;
  int height = 0;
  const AovBuffers* aovs = nullptr;  // null when no data passes were requested
};

// Writes the beauty output and every data pass named by `plan`.
//
// - beauty `.exr` is the raw linear HDR result; post is never applied.
// - any other beauty suffix resolves post from the scene and writes a 24-bit
//   display-referred TGA.
// - data passes are always linear float EXR at the plan's path; depth uses the
//   channel name `Z`, material uses `material`.
//
// `display` receives "linear EXR" or "display <name>" for the CLI summary.
// Returns false with `err` set; files written by earlier passes remain (the
// stage is deliberately not atomic).
bool write_render_files(const Scene& scene, const AovPlan& plan,
                        const RenderFrame& frame, std::string* display,
                        std::string* err);

}  // namespace tetopath
