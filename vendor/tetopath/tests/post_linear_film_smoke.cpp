// tetopath — PostWorkspace::keep_post_linear: the post-processed linear film a
// host draws with its own view transform (docs/design/37; the Display Stage
// section in docs/denoise-options.md).
//
// The default publish path produces 8-bit display bytes after exposure and the
// display encode. A host with its own tone map (Operandi's Preview: EV, ACES,
// LUTs) instead needs the linear stack output, otherwise applying its view
// transform to already-encoded bytes double-transforms the image. With
// `keep_post_linear` set, `apply_post` keeps that copy before `apply_display`
// and leaves it empty otherwise, so the default path pays no copy and no
// memory.
//
// Usage:
//   build/post_linear_film_smoke
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "tetopath/post.h"

using namespace tetopath;

namespace {

struct Check {
  int count = 0;
  void ok(bool condition, const char* what) {
    ++count;
    if (!condition) {
      std::printf("FAIL %d: %s\n", count, what);
      std::exit(1);
    }
  }
};

PostSettings denoise_settings(bool on) {
  PostSettings settings;
  settings.denoise = on;
  settings.denoise_method = "auto";  // OIDN when built, bilateral otherwise
  settings.denoise_strength = 1.0;   // blend weight, not sigma
  return settings;
}

// A deterministic noisy ramp with a hard step: the bilateral floor and OIDN
// both change it, so "the filter ran" is observable in the film itself.
std::vector<float> make_film(int w, int h) {
  std::vector<float> film(size_t(w) * size_t(h) * 3);
  unsigned seed = 12345u;
  auto next = [&seed]() {
    seed = seed * 1664525u + 1013904223u;
    return double(seed >> 8) / double(1u << 24);
  };
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const double base = x < w / 2 ? 0.25 : 0.55;
      const size_t i = (size_t(y) * w + x) * 3;
      for (int c = 0; c < 3; ++c) {
        film[i + c] = float(base + 0.12 * next());
      }
    }
  }
  return film;
}

double mean_abs_diff(const std::vector<float>& a, const std::vector<float>& b) {
  double sum = 0.0;
  for (size_t i = 0; i < a.size(); ++i)
    sum += std::fabs(double(a[i]) - double(b[i]));
  return a.empty() ? 0.0 : sum / double(a.size());
}

}  // namespace

int main() {
  const int w = 48;
  const int h = 32;
  const size_t count = size_t(w) * size_t(h) * 3;
  const std::vector<float> src = make_film(w, h);
  std::vector<unsigned char> display(count);
  Check check;

  // Default: nothing is kept, so a host that only wants display bytes pays
  // neither the copy nor the extra film-sized buffer.
  {
    PostWorkspace workspace;
    apply_post(src.data(), w, h, denoise_settings(true), display.data(),
               &workspace);
    check.ok(workspace.post_linear.empty(),
             "the default path keeps no linear copy");
    check.ok(workspace.post_linear.capacity() == 0,
             "the default path does not size the linear buffer");
  }

  // Denoise on: the kept film is the filtered one and is pre-encode. The
  // noise is reduced, and the copy is not the display transform of the input.
  {
    PostWorkspace workspace;
    workspace.keep_post_linear = true;
    apply_post(src.data(), w, h, denoise_settings(true), display.data(),
               &workspace);
    check.ok(workspace.post_linear.size() == count,
             "the kept linear film has one RGB float per pixel");
    check.ok(workspace.sized_for(w, h),
             "a kept linear film stays within the reserved workspace");
    check.ok(mean_abs_diff(workspace.post_linear, src) > 1e-3,
             "denoise changes the kept linear film");
    check.ok(workspace.denoise_status != "off",
             "the denoise status names a filter");
  }

  // Denoise off: the stack is the identity, so the kept film equals the raw
  // film exactly. That is the proof it was copied before exposure and the
  // display encode (which would change every value).
  {
    PostWorkspace workspace;
    workspace.keep_post_linear = true;
    apply_post(src.data(), w, h, denoise_settings(false), display.data(),
               &workspace);
    check.ok(workspace.post_linear.size() == count,
             "the kept film is sized with denoise off");
    check.ok(mean_abs_diff(workspace.post_linear, src) == 0.0,
             "denoise off: the kept film is the raw film, pre-encode");
  }

  // A smaller frame reuses the reservation; a larger one grows it.
  {
    PostWorkspace workspace;
    workspace.keep_post_linear = true;
    apply_post(src.data(), w, h, denoise_settings(false), display.data(),
               &workspace);
    const size_t before = workspace.post_linear.capacity();
    std::vector<unsigned char> small(size_t(24) * size_t(16) * 3);
    apply_post(src.data(), 24, 16, denoise_settings(false), small.data(),
               &workspace);
    check.ok(workspace.post_linear.capacity() >= before,
             "a smaller frame keeps the reservation");
  }

  std::printf("post_linear_film_smoke: PASS (%d checks)\n", check.count);
  return 0;
}
