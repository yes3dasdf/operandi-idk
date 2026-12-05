// tetopath — P4 MetalFX temporal-denoise seam gate.
//
// The seam is display-only and opt-in (docs/denoise-options.md Appendix A).
// This gate proves the contract the merge plan records:
//   - `off` and an unknown method are named refusals, not silent no-ops;
//   - the device availability probe is stable and specific;
//   - prepare + MetalFX + resolve complete on one command buffer;
//   - the packed float3 result has the same extent and is finite;
//   - reset-twice is deterministic;
//   - repeated history frames reduce synthetic speckle variance.
//
// It never runs the renderer, never touches raw film or AOV files, and is not
// part of the default display path.

#import <Metal/Metal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/gpu.h"
#include "tetopath/vec.h"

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

double luminance(const std::vector<float>& rgb, size_t pixel) {
  return 0.2126 * double(rgb[pixel * 3 + 0]) +
         0.7152 * double(rgb[pixel * 3 + 1]) +
         0.0722 * double(rgb[pixel * 3 + 2]);
}

double mean_luma(const std::vector<float>& rgb) {
  const size_t pixels = rgb.size() / 3;
  double sum = 0.0;
  for (size_t i = 0; i < pixels; ++i) sum += luminance(rgb, i);
  return sum / double(pixels);
}

double variance_luma(const std::vector<float>& rgb) {
  const size_t pixels = rgb.size() / 3;
  const double mean = mean_luma(rgb);
  double sum = 0.0;
  for (size_t i = 0; i < pixels; ++i) {
    const double d = luminance(rgb, i) - mean;
    sum += d * d;
  }
  return sum / double(pixels);
}

uint32_t hash32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

struct FrameData {
  int width = 0;
  int height = 0;
  std::vector<float> color;
  std::vector<float> albedo;
  std::vector<float> normal;
  std::vector<float> depth;
  std::vector<float> motion;
};

FrameData make_frame(int w, int h) {
  FrameData f;
  f.width = w;
  f.height = h;
  const size_t pixels = size_t(w) * size_t(h);
  f.color.resize(pixels * 3);
  f.albedo.resize(pixels * 3);
  f.normal.resize(pixels * 3);
  f.depth.resize(pixels);
  f.motion.resize(pixels * 2);
  for (size_t i = 0; i < pixels; ++i) {
    const float speckle =
        (float((hash32(uint32_t(i) + 17u) & 0xffffu) / 65535.0) - 0.5f) * 0.4f;
    const float base = 0.35f;
    f.color[i * 3 + 0] = base + speckle;
    f.color[i * 3 + 1] = base + speckle;
    f.color[i * 3 + 2] = base + speckle;
    f.albedo[i * 3 + 0] = 0.55f;
    f.albedo[i * 3 + 1] = 0.45f;
    f.albedo[i * 3 + 2] = 0.35f;
    f.normal[i * 3 + 0] = 0.0f;
    f.normal[i * 3 + 1] = 0.0f;
    f.normal[i * 3 + 2] = 1.0f;
    f.depth[i] = 1.0f + 4.0f * float(i % size_t(w)) / float(w - 1);
    f.motion[i * 2 + 0] = 0.0f;
    f.motion[i * 2 + 1] = 0.0f;
  }
  return f;
}

id<MTLBuffer> make_buffer(id<MTLDevice> device, const void* data,
                          size_t bytes) {
  return [device newBufferWithBytes:data
                             length:bytes
                            options:MTLResourceStorageModeShared];
}

std::vector<float> read_result(const GpuDenoiseResult& result) {
  id<MTLBuffer> buffer = (__bridge id<MTLBuffer>)result.film.buffer;
  const size_t count =
      size_t(result.film.width) * size_t(result.film.height) * 3;
  const float* src = static_cast<const float*>([buffer contents]);
  return std::vector<float>(src, src + count);
}

bool all_finite(const std::vector<float>& values) {
  for (float v : values) {
    if (!std::isfinite(v)) return false;
  }
  return true;
}

double max_abs_diff(const std::vector<float>& a,
                    const std::vector<float>& b) {
  if (a.size() != b.size()) return 1e30;
  double m = 0.0;
  for (size_t i = 0; i < a.size(); ++i)
    m = std::max(m, std::abs(double(a[i]) - double(b[i])));
  return m;
}

struct Resources {
  id<MTLDevice> device = nil;
  id<MTLCommandQueue> queue = nil;
  id<MTLBuffer> film = nil;
  id<MTLBuffer> albedo = nil;
  id<MTLBuffer> normal = nil;
  id<MTLBuffer> depth = nil;
  id<MTLBuffer> motion = nil;
};

GpuDenoiseResult run_once(Resources& r, const FrameData& frame, bool reset,
                          int method = 1) {
  GpuFilmSnapshot snapshot;
  snapshot.buffer = (__bridge void*)r.film;
  snapshot.width = frame.width;
  snapshot.height = frame.height;
  snapshot.pass = 1;
  snapshot.passes = 1;

  GpuDenoiseGuides guides;
  guides.albedo = (__bridge void*)r.albedo;
  guides.normal = (__bridge void*)r.normal;
  guides.depth = (__bridge void*)r.depth;
  guides.motion = (__bridge void*)r.motion;

  GpuDenoiseParams params;
  params.method = method;
  params.reset_history = reset;
  params.pre_exposure = 1.0f;

  GpuDenoiseResult result;
  std::string err;
  id<MTLCommandBuffer> cb = [r.queue commandBuffer];
  const bool encoded = gpu_denoise_encode((__bridge void*)cb, snapshot, guides,
                                          params, &result, &err);
  if (!encoded) {
    std::printf("encode refused: %s\n", err.c_str());
    return result;
  }
  [cb commit];
  [cb waitUntilCompleted];
  ok(cb.status == MTLCommandBufferStatusCompleted,
     "MetalFX: command buffer completed");
  return result;
}

}  // namespace

int main() {
  @autoreleasepool {
    std::string why;
    ok(!gpu_denoiser_available(0, &why) && why == "denoiser is off",
       "method off is a named refusal");
    ok(!gpu_denoiser_available(2, &why) && why == "unknown denoiser method",
       "unknown method is a named refusal");
    ok(gpu_denoiser_available(1, &why), "MetalFX temporal denoising is available");
    ok(gpu_denoiser_available(1, &why), "availability probe is stable");

    const int w = 64;
    const int h = 48;
    FrameData frame = make_frame(w, h);

    Resources r;
    r.device = MTLCreateSystemDefaultDevice();
    ok(r.device != nil, "Metal device is available");
    r.queue = [r.device newCommandQueue];
    ok(r.queue != nil, "command queue is available");
    r.film = make_buffer(r.device, frame.color.data(),
                         frame.color.size() * sizeof(float));
    r.albedo = make_buffer(r.device, frame.albedo.data(),
                           frame.albedo.size() * sizeof(float));
    r.normal = make_buffer(r.device, frame.normal.data(),
                           frame.normal.size() * sizeof(float));
    r.depth = make_buffer(r.device, frame.depth.data(),
                          frame.depth.size() * sizeof(float));
    r.motion = make_buffer(r.device, frame.motion.data(),
                           frame.motion.size() * sizeof(float));
    ok(r.film && r.albedo && r.normal && r.depth && r.motion,
       "film and guide buffers are allocated");

    // Off/unknown methods are refused before any resource is touched.
    GpuDenoiseResult refused = run_once(r, frame, true, 0);
    ok(refused.film.buffer == nullptr && refused.method == 0,
       "method off never produces a snapshot");

    GpuFilmSnapshot snapshot;
    snapshot.buffer = (__bridge void*)r.film;
    snapshot.width = w;
    snapshot.height = h;
    snapshot.pass = 1;
    snapshot.passes = 1;
    GpuDenoiseParams params;
    params.method = 1;
    params.reset_history = true;

    // A non-positive pre_exposure would divide by zero inside MetalFX; it is
    // refused by name before any texture or command encoder is touched.
    {
      GpuDenoiseGuides guides;
      params.pre_exposure = 0.0f;
      GpuDenoiseResult result;
      std::string err;
      id<MTLCommandBuffer> cb = [r.queue commandBuffer];
      ok(!gpu_denoise_encode((__bridge void*)cb, snapshot, guides, params,
                             &result, &err) &&
             err.find("pre_exposure") != std::string::npos,
         "zero pre_exposure is a named refusal");
      ok(result.film.buffer == nullptr,
         "invalid pre_exposure never produces a snapshot");
    }

    // All guides absent: the prepare kernel substitutes neutral data and the
    // seam still produces a finite, same-extent snapshot.
    {
      params.pre_exposure = 1.0f;
      GpuDenoiseGuides guides;
      GpuDenoiseResult result;
      std::string err;
      id<MTLCommandBuffer> cb = [r.queue commandBuffer];
      ok(gpu_denoise_encode((__bridge void*)cb, snapshot, guides, params,
                            &result, &err),
         "neutral guides encode");
      [cb commit];
      [cb waitUntilCompleted];
      ok(cb.status == MTLCommandBufferStatusCompleted,
         "neutral guides command buffer completed");
      ok(result.film.width == w && result.film.height == h,
         "neutral guides keep the film extent");
      ok(all_finite(read_result(result)), "neutral guides output is finite");
    }

    // Reset-twice determinism: two isolated frames with the same input.
    GpuDenoiseResult first = run_once(r, frame, true);
    ok(first.film.buffer != nullptr, "first denoise produced a snapshot");
    ok(first.film.width == w && first.film.height == h,
       "denoised snapshot keeps the film extent");
    ok(first.method == 1 && first.temporal_history,
       "effective method is MetalFX temporal");
    ok(first.film.owner != nullptr, "snapshot owns its buffer");
    std::vector<float> first_pixels = read_result(first);
    ok(first_pixels.size() == size_t(w) * size_t(h) * 3,
       "packed float3 result has the expected size");
    ok(all_finite(first_pixels), "denoised output is finite");

    GpuDenoiseResult second = run_once(r, frame, true);
    std::vector<float> second_pixels = read_result(second);
    ok(max_abs_diff(first_pixels, second_pixels) <= 1e-4,
       "reset-twice is deterministic");

    // History path: the same noisy input accumulates over frames, so speckle
    // variance must fall relative to the raw input.
    const double raw_variance = variance_luma(frame.color);
    std::vector<float> temporal;
    for (int i = 0; i < 4; ++i) {
      GpuDenoiseResult r_frame = run_once(r, frame, i == 0);
      ok(r_frame.film.buffer != nullptr, "temporal frame produced a snapshot");
      temporal = read_result(r_frame);
    }
    const double denoised_variance = variance_luma(temporal);
    std::printf("MetalFX variance: raw=%.6f denoised=%.6f (%.1f%%)\n",
                raw_variance, denoised_variance,
                100.0 * (1.0 - denoised_variance / raw_variance));
    ok(denoised_variance < raw_variance * 0.8,
       "temporal history reduces speckle variance by at least 20%");

    std::printf("denoise_metalfx_smoke: PASS (%d checks)\n", checks);
  }
  return 0;
}
