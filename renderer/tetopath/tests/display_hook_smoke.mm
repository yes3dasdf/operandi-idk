// tetopath — OV6/R1 display-handoff gate.
//
// Three seams:
//   1. `display_film` vs the host `apply_post` kernel-settings tail, byte for
//      byte within one LSB (float vs double rounding), for every display
//      transform with dither on/off.
//   2. `gpu_render`'s publish snapshot is the same resolved film as the CPU
//      result and owns a buffer that survives the render call.
//   3. `RenderSupervisor` routes a default full-frame tail to the GPU sink and
//      falls back to the host frame callback for regions or a declined sink.

#import <Metal/Metal.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/gpu.h"
#include "tetopath/post.h"
#include "tetopath/supervisor.h"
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

struct Diff {
  int max_delta = 0;
  int differing = 0;
  int alpha_bad = 0;
};

Diff compare_rgb(const std::vector<unsigned char>& cpu,
                 const unsigned char* gpu, int w, int h) {
  Diff d;
  const size_t pixels = size_t(w) * size_t(h);
  for (size_t i = 0; i < pixels; ++i) {
    for (int c = 0; c < 3; ++c) {
      const int a = cpu[i * 3 + c];
      const int b = gpu[i * 4 + c];
      const int delta = std::abs(a - b);
      if (delta != 0) ++d.differing;
      if (delta > d.max_delta) d.max_delta = delta;
    }
    if (gpu[i * 4 + 3] != 255) ++d.alpha_bad;
  }
  return d;
}

void check_display_tail(id<MTLDevice> device, id<MTLCommandQueue> queue,
                        const std::vector<float>& film, int w, int h,
                        const char* display, bool dither) {
  PostSettings post;
  post.exposure = 1.3;
  post.display = display;
  post.dither = dither;
  post.dither_strength = 1.0;

  std::vector<unsigned char> cpu(size_t(w) * size_t(h) * 3);
  apply_post(film.data(), w, h, post, cpu.data());

  id<MTLBuffer> film_buf =
      [device newBufferWithBytes:film.data()
                          length:film.size() * sizeof(float)
                         options:MTLResourceStorageModeShared];
  id<MTLBuffer> out_buf =
      [device newBufferWithLength:size_t(w) * size_t(h) * 4
                          options:MTLResourceStorageModeShared];
  MTLTextureDescriptor* td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                   width:NSUInteger(w)
                                  height:NSUInteger(h)
                               mipmapped:NO];
  td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  td.storageMode = MTLStorageModeShared;
  id<MTLTexture> texture = [device newTextureWithDescriptor:td];
  ok(film_buf && out_buf && texture, "display: resources allocated");

  GpuFilmSnapshot snapshot;
  snapshot.buffer = (__bridge void*)film_buf;
  snapshot.width = w;
  snapshot.height = h;
  snapshot.pass = 1;
  snapshot.passes = 1;

  GpuDisplayParams params;
  params.exposure = 1.3f;
  params.display = display == std::string("Linear")
                       ? 0
                       : (display == std::string("ACES") ? 2 : 1);
  params.dither = dither;
  params.dither_strength = 1.0f;

  id<MTLCommandBuffer> cb = [queue commandBuffer];
  std::string err;
  ok(gpu_display_encode((__bridge void*)cb, snapshot, params,
                        (__bridge void*)out_buf,
                        size_t(w) * size_t(h) * 4,
                        (__bridge void*)texture, &err),
     "display: encode accepted");
  [cb commit];
  [cb waitUntilCompleted];
  ok(cb.status == MTLCommandBufferStatusCompleted,
     "display: command buffer completed");

  const unsigned char* gpu = static_cast<const unsigned char*>([out_buf contents]);
  const Diff d = compare_rgb(cpu, gpu, w, h);
  std::printf("display[%s dither=%d]: max-delta=%d differing=%d/%zu\n", display,
              dither ? 1 : 0, d.max_delta, d.differing,
              size_t(w) * size_t(h) * 3);
  ok(d.alpha_bad == 0, "display: alpha is opaque");
  // The kernel is float; the host tail is double. A one-LSB rounding flip is
  // the only admissible difference.
  ok(d.max_delta <= 1, "display: host/kernel tail agrees within 1 LSB");

  // Extent/format rejection is a named error, not a partial dispatch.
  id<MTLTexture> wrong = [device newTextureWithDescriptor:td];
  std::string bad_err;
  ok(!gpu_display_encode((__bridge void*)cb, snapshot, params,
                         (__bridge void*)out_buf, 4,
                         (__bridge void*)wrong, &bad_err) &&
         !bad_err.empty(),
     "display: undersized output is rejected");
}

int display_index(const std::string& display) {
  if (display == "Linear") return 0;
  if (display == "ACES") return 2;
  return 1;
}

// Run one display handoff and return the packed RGBA8 output. Used by the PF6
// chain parity and no-pyramid byte-identity gates.
std::vector<unsigned char> run_display(id<MTLDevice> device,
                                       id<MTLCommandQueue> queue,
                                       const std::vector<float>& film, int w,
                                       int h, const GpuDisplayParams& params,
                                       bool* ok_out) {
  std::vector<unsigned char> rgba(size_t(w) * size_t(h) * 4);
  id<MTLBuffer> film_buf =
      [device newBufferWithBytes:film.data()
                          length:film.size() * sizeof(float)
                         options:MTLResourceStorageModeShared];
  id<MTLBuffer> out_buf =
      [device newBufferWithLength:rgba.size()
                          options:MTLResourceStorageModeShared];
  MTLTextureDescriptor* td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                   width:NSUInteger(w)
                                  height:NSUInteger(h)
                               mipmapped:NO];
  td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  td.storageMode = MTLStorageModeShared;
  id<MTLTexture> texture = [device newTextureWithDescriptor:td];

  GpuFilmSnapshot snapshot;
  snapshot.buffer = (__bridge void*)film_buf;
  snapshot.width = w;
  snapshot.height = h;
  snapshot.pass = 1;
  snapshot.passes = 1;

  bool ok_run = film_buf && out_buf && texture;
  if (ok_run) {
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    std::string err;
    ok_run = gpu_display_encode((__bridge void*)cb, snapshot, params,
                                (__bridge void*)out_buf, rgba.size(),
                                (__bridge void*)texture, &err) &&
             cb != nil;
    if (ok_run) {
      [cb commit];
      [cb waitUntilCompleted];
      ok_run = cb.status == MTLCommandBufferStatusCompleted;
    }
    if (!ok_run) std::printf("display chain: encode failed: %s\n", err.c_str());
  }
  if (ok_run) {
    std::memcpy(rgba.data(), [out_buf contents], rgba.size());
  }
  if (ok_out) *ok_out = ok_run;
  return rgba;
}

// PF6/PF8: the device chain (bloom -> flare -> glare -> CA -> vignette) must
// mirror the CPU oracle within one LSB, and the no-pyramid path must stay
// byte-identical to the historical tail.
void check_post_chain(id<MTLDevice> device, id<MTLCommandQueue> queue,
                      const std::vector<float>& film, int w, int h) {
  PostSettings post;
  post.exposure = 1.25;
  post.display = "sRGB";
  post.dither = true;
  post.dither_strength = 1.0;
  post.bloom = true;
  post.bloom_power = 0.8;
  post.bloom_min_brightness = 0.5;
  post.bloom_spectral_intensity = 0.3;
  post.bloom_spectral_shift = 0.12;
  post.lens_flare = true;
  post.flare_strength = 0.3;
  post.flare_extent = 1.2;
  post.flare_min_brightness = 0.5;
  post.flare_aperture_aspect = 1.2;
  post.flare_aperture_blades = 5;
  post.flare_aperture_rotation = 12.0;
  post.flare_aperture_roundedness = 0.4;
  post.glare = true;
  post.glare_power = 0.5;
  post.glare_min_brightness = 0.5;
  post.glare_ray_amount = 5;
  post.glare_angle = 15.0;
  post.glare_angle_blur = 4.0;
  post.glare_spectral_intensity = 0.2;
  post.glare_spectral_shift = 0.3;
  post.chroma_aberration = true;
  post.chroma_amount = 0.2;
  post.chroma_mask = 0.7;
  post.vignette = true;
  post.vignette_strength = 0.8;

  std::vector<unsigned char> cpu(size_t(w) * size_t(h) * 3);
  apply_post(film.data(), w, h, post, cpu.data());

  GpuDisplayParams params;
  params.exposure = float(post.exposure);
  params.display = display_index(post.display);
  params.dither = post.dither;
  params.dither_strength = float(post.dither_strength);
  params.post = post;

  bool ok_run = false;
  const std::vector<unsigned char> gpu = run_display(device, queue, film, w, h,
                                                     params, &ok_run);
  ok(ok_run, "post chain: device encode completed");

  const Diff d = compare_rgb(cpu, gpu.data(), w, h);
  std::printf("post-chain: max-delta=%d differing=%d/%zu\n", d.max_delta,
              d.differing, size_t(w) * size_t(h) * 3);
  ok(d.alpha_bad == 0, "post chain: alpha is opaque");
  ok(d.max_delta <= 1, "post chain: device mirrors the CPU stack within 1 LSB");

  // Disabling every energy/CA layer must take the untouched tail path and be
  // byte-identical to the same params with no post settings at all.
  PostSettings none = post;
  none.bloom = false;
  none.lens_flare = false;
  none.glare = false;
  none.chroma_aberration = false;
  none.vignette = false;
  GpuDisplayParams none_params = params;
  none_params.post = none;

  GpuDisplayParams default_params;
  default_params.exposure = params.exposure;
  default_params.display = params.display;
  default_params.dither = params.dither;
  default_params.dither_strength = params.dither_strength;

  bool ok_none = false, ok_default = false;
  const std::vector<unsigned char> gpu_none =
      run_display(device, queue, film, w, h, none_params, &ok_none);
  const std::vector<unsigned char> gpu_default =
      run_display(device, queue, film, w, h, default_params, &ok_default);
  ok(ok_none && ok_default, "no-pyramid: both device encodes completed");
  ok(gpu_none.size() == gpu_default.size() &&
         std::memcmp(gpu_none.data(), gpu_default.data(), gpu_none.size()) == 0,
     "no-pyramid: disabled layers are byte-identical to the historical tail");

  // PF6 finite-difference gate: the enabled chain must actually move the
  // device output. A silent no-op would still pass the CPU-mirror check if the
  // oracle also did nothing, so compare the chain against the tail-only path
  // directly. Every channel stays in range (alpha opaque) and the delta is a
  // non-zero finite change.
  std::vector<unsigned char> none_rgb(size_t(w) * size_t(h) * 3);
  for (size_t i = 0; i < size_t(w) * size_t(h); ++i) {
    for (int c = 0; c < 3; ++c) none_rgb[i * 3 + c] = gpu_none[i * 4 + c];
  }
  const Diff fd = compare_rgb(none_rgb, gpu.data(), w, h);
  std::printf("post-chain[finite-diff]: max-delta=%d differing=%d/%zu\n",
              fd.max_delta, fd.differing, size_t(w) * size_t(h) * 3);
  ok(fd.alpha_bad == 0, "post chain finite difference: alpha is opaque");
  ok(fd.differing > 0 && fd.max_delta > 0,
     "post chain finite difference: enabled layers change the tail output");
}

// PF8: the CA texture pin rides the device chain as one procedural Texture
// record. A constant mask exercises the binding/eval path with exact CPU
// agreement; a value-noise mask proves the per-pixel path and must change the
// frame relative to the constant case.
// PF4: the aperture shape and extent feed the bright-source footprint sums
// that normalize the primary highlight. A dark frame with a few bright
// emitters keeps the flare visible in LDR, so a frame of clipped values cannot
// hide a device/CPU disagreement.
void check_lens_flare_aperture(id<MTLDevice> device, id<MTLCommandQueue> queue) {
  const int w = 64, h = 48;
  std::vector<float> film(size_t(w) * size_t(h) * 3, 0.02f);
  const int seeds[2][2] = {{18, 14}, {46, 32}};
  for (const auto& at : seeds) {
    const size_t i = (size_t(at[1]) * w + size_t(at[0])) * 3;
    film[i] = 24.0f;
    film[i + 1] = 20.0f;
    film[i + 2] = 12.0f;
  }
  PostSettings post;
  post.exposure = 1.0;
  post.display = "sRGB";
  post.dither = false;
  post.lens_flare = true;
  post.flare_strength = 0.6;
  post.flare_extent = 1.2;
  post.flare_min_brightness = 0.5;
  post.flare_aperture_aspect = 1.4;
  post.flare_aperture_blades = 5;
  post.flare_aperture_rotation = 17.0;
  post.flare_aperture_roundedness = 0.35;

  std::vector<unsigned char> cpu(size_t(w) * size_t(h) * 3);
  apply_post(film.data(), w, h, post, cpu.data());

  GpuDisplayParams params;
  params.exposure = float(post.exposure);
  params.display = display_index(post.display);
  params.dither = post.dither;
  params.dither_strength = float(post.dither_strength);
  params.post = post;
  bool ok_run = false;
  const std::vector<unsigned char> gpu =
      run_display(device, queue, film, w, h, params, &ok_run);
  ok(ok_run, "flare aperture: device encode completed");
  const Diff d = compare_rgb(cpu, gpu.data(), w, h);
  std::printf("flare[aperture-parity]: max-delta=%d differing=%d/%zu\n",
              d.max_delta, d.differing, size_t(w) * size_t(h) * 3);
  ok(d.max_delta <= 1,
     "flare aperture: device matches the CPU primary footprint");

  // The shaped aperture must actually differ from a round default one; an
  // implementation that ignores these fields would otherwise still match.
  PostSettings round = post;
  round.flare_aperture_aspect = 1.0;
  round.flare_aperture_blades = 0;
  round.flare_aperture_rotation = 0.0;
  round.flare_aperture_roundedness = 0.0;
  GpuDisplayParams round_params = params;
  round_params.post = round;
  bool ok_round = false;
  const std::vector<unsigned char> gpu_round =
      run_display(device, queue, film, w, h, round_params, &ok_round);
  ok(ok_round, "flare aperture: round-aperture encode completed");
  const Diff shaped = compare_rgb(gpu_round, gpu.data(), w, h);
  std::printf("flare[aperture-shape]: max-delta=%d differing=%d/%zu\n",
              shaped.max_delta, shaped.differing, size_t(w) * size_t(h) * 3);
  ok(shaped.differing > 0 && shaped.max_delta > 1,
     "flare aperture: aperture shape changes the primary highlight");
}

void check_post_chain_mask(id<MTLDevice> device, id<MTLCommandQueue> queue,
                           const std::vector<float>& film, int w, int h) {
  auto run_mask = [&](const PlanTexture& mask, const char* label) {
    PostSettings post;
    post.exposure = 1.1f;
    post.display = "sRGB";
    post.dither = true;
    post.dither_strength = 1.0;
    post.chroma_aberration = true;
    post.chroma_amount = 0.25;
    post.chroma_mask = 1.0;
    post.chroma_mask_texture = mask;

    std::vector<unsigned char> cpu(size_t(w) * size_t(h) * 3);
    apply_post(film.data(), w, h, post, cpu.data());

    GpuDisplayParams params;
    params.exposure = float(post.exposure);
    params.display = display_index(post.display);
    params.dither = post.dither;
    params.dither_strength = float(post.dither_strength);
    params.post = post;

    bool ok_run = false;
    const std::vector<unsigned char> gpu =
        run_display(device, queue, film, w, h, params, &ok_run);
    ok(ok_run, "post chain mask: device encode completed");

    const Diff d = compare_rgb(cpu, gpu.data(), w, h);
    std::printf("post-chain[%s]: max-delta=%d differing=%d/%zu\n", label,
                d.max_delta, d.differing, size_t(w) * size_t(h) * 3);
    ok(d.alpha_bad == 0, "post chain mask: alpha is opaque");
    ok(d.max_delta <= 1, "post chain mask: device mirrors the CPU stack");
    return gpu;
  };

  PlanTexture constant;
  constant.kind = kTextureConstant;
  constant.color_a = Vec3{0.35, 0.35, 0.35};
  const std::vector<unsigned char> gpu_constant =
      run_mask(constant, "mask-constant");

  PlanTexture noise;
  noise.kind = kTextureNoise;
  noise.color_a = Vec3{0.15, 0.15, 0.15};
  noise.color_b = Vec3{0.95, 0.95, 0.95};
  noise.scale = Vec3{3.0, 3.0, 1.0};
  noise.projection = kProjectionUV;
  noise.noise_family = kNoiseFamilyValue;
  noise.octaves = 3;
  noise.lacunarity = 2.0;
  noise.gain = 0.5;
  noise.seed = 11;
  const std::vector<unsigned char> gpu_noise = run_mask(noise, "mask-noise");

  int changed = 0;
  for (size_t i = 0; i < size_t(w) * size_t(h); ++i)
    for (int c = 0; c < 3; ++c)
      if (gpu_noise[i * 4 + size_t(c)] != gpu_constant[i * 4 + size_t(c)])
        ++changed;
  std::printf("post-chain[mask-variation]: differing=%d/%zu\n", changed,
              size_t(w) * size_t(h) * 3);
  ok(changed > 0, "post chain mask: the procedural mask changes the frame");
}

void check_resize_bilinear() {
  const float src[] = {0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f};
  float dst[4 * 3] = {};
  resize_bilinear_rgb(src, 2, 1, dst, 4, 1);
  const float want[] = {0.0f, 0.0f, 0.0f, 0.25f, 0.25f, 0.25f,
                        0.75f, 0.75f, 0.75f, 1.0f, 1.0f, 1.0f};
  for (int i = 0; i < 12; ++i) {
    ok(std::abs(dst[i] - want[i]) < 1e-6f,
       "upsampler: bilinear sample mapping matches the kernel");
  }
}

// F4 output upsampler: the display texture may be larger than the film. The
// linear path must agree with (bilinear resize + host tail); an identity
// extent must be byte-identical to the historical tail; MetalFX must report
// the backend that really ran.
void check_upsampler_tail(id<MTLDevice> device, id<MTLCommandQueue> queue,
                          const std::vector<float>& film, int w, int h) {
  const int ow = w * 2;
  const int oh = h * 2;
  PostSettings post;
  post.exposure = 1.3;
  post.display = "sRGB";
  post.dither = true;
  post.dither_strength = 1.0;

  std::vector<float> upscaled(size_t(ow) * size_t(oh) * 3);
  resize_bilinear_rgb(film.data(), w, h, upscaled.data(), ow, oh);
  std::vector<unsigned char> cpu(size_t(ow) * size_t(oh) * 3);
  apply_post(upscaled.data(), ow, oh, post, cpu.data());

  id<MTLBuffer> film_buf =
      [device newBufferWithBytes:film.data()
                          length:film.size() * sizeof(float)
                         options:MTLResourceStorageModeShared];
  id<MTLBuffer> out_buf =
      [device newBufferWithLength:size_t(ow) * size_t(oh) * 4
                          options:MTLResourceStorageModeShared];
  MTLTextureDescriptor* td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                   width:NSUInteger(ow)
                                  height:NSUInteger(oh)
                               mipmapped:NO];
  td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  td.storageMode = MTLStorageModeShared;
  id<MTLTexture> texture = [device newTextureWithDescriptor:td];
  ok(film_buf && out_buf && texture, "upsampler: resources allocated");

  GpuFilmSnapshot snapshot;
  snapshot.buffer = (__bridge void*)film_buf;
  snapshot.width = w;
  snapshot.height = h;
  snapshot.pass = 1;
  snapshot.passes = 1;

  GpuDisplayParams params;
  params.exposure = 1.3f;
  params.display = 1;
  params.dither = true;
  params.dither_strength = 1.0f;
  params.upsampler = 1;  // linear

  std::vector<float> film_before = film;
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  std::string err;
  GpuDisplayInfo info;
  ok(gpu_display_encode((__bridge void*)cb, snapshot, params,
                        (__bridge void*)out_buf,
                        size_t(ow) * size_t(oh) * 4, (__bridge void*)texture,
                        &err, &info),
     "upsampler: linear encode accepted");
  [cb commit];
  [cb waitUntilCompleted];
  ok(cb.status == MTLCommandBufferStatusCompleted,
     "upsampler: linear command buffer completed");

  const unsigned char* gpu =
      static_cast<const unsigned char*>([out_buf contents]);
  const Diff d = compare_rgb(cpu, gpu, ow, oh);
  std::printf("upsampler[linear]: max-delta=%d differing=%d/%zu\n",
              d.max_delta, d.differing, size_t(ow) * size_t(oh) * 3);
  ok(d.alpha_bad == 0, "upsampler: linear alpha is opaque");
  ok(d.max_delta <= 1,
     "upsampler: linear display matches host resize + tail within 1 LSB");
  ok(info.requested == 1 && info.upsampler == 1 && info.upsampled,
     "upsampler: linear metadata reports the effective backend");
  ok(info.fallback.empty(), "upsampler: linear has no fallback reason");
  // The transport film is display-only input; upsampling must not rewrite it.
  ok(std::memcmp(film_before.data(), film.data(),
                 film.size() * sizeof(float)) == 0,
     "upsampler: raw film is untouched");

  // A smaller display extent is a downscale, not an upsampler request.
  {
    MTLTextureDescriptor* small_td = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                     width:NSUInteger(w / 2)
                                    height:NSUInteger(h / 2)
                                 mipmapped:NO];
    small_td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    small_td.storageMode = MTLStorageModeShared;
    id<MTLTexture> small_tex = [device newTextureWithDescriptor:small_td];
    id<MTLBuffer> small_buf =
        [device newBufferWithLength:size_t(w / 2) * size_t(h / 2) * 4
                            options:MTLResourceStorageModeShared];
    GpuDisplayParams small_params = params;
    small_params.upsampler = 1;
    std::string small_err;
    ok(!gpu_display_encode((__bridge void*)queue.commandBuffer, snapshot,
                           small_params, (__bridge void*)small_buf,
                           size_t(w / 2) * size_t(h / 2) * 4,
                           (__bridge void*)small_tex, &small_err) &&
           !small_err.empty(),
       "upsampler: a downscale is rejected");
  }

  // Identity extent: a MetalFX request must collapse to the historical tail
  // and be byte-identical to the "none" request.
  MTLTextureDescriptor* ident_td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                   width:NSUInteger(w)
                                  height:NSUInteger(h)
                               mipmapped:NO];
  ident_td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  ident_td.storageMode = MTLStorageModeShared;
  id<MTLTexture> ident_texture = [device newTextureWithDescriptor:ident_td];
  id<MTLBuffer> ident_none =
      [device newBufferWithLength:size_t(w) * size_t(h) * 4
                          options:MTLResourceStorageModeShared];
  id<MTLBuffer> ident_fx =
      [device newBufferWithLength:size_t(w) * size_t(h) * 4
                          options:MTLResourceStorageModeShared];
  GpuDisplayParams ident_params = params;
  ident_params.upsampler = 0;
  {
    id<MTLCommandBuffer> c0 = [queue commandBuffer];
    GpuDisplayInfo i0;
    ok(gpu_display_encode((__bridge void*)c0, snapshot, ident_params,
                          (__bridge void*)ident_none,
                          size_t(w) * size_t(h) * 4,
                          (__bridge void*)ident_texture, &err, &i0),
       "upsampler: identity none accepted");
    [c0 commit];
    [c0 waitUntilCompleted];
    std::vector<unsigned char> none_bytes(size_t(w) * size_t(h) * 4);
    std::memcpy(none_bytes.data(), [ident_none contents], none_bytes.size());
    ok(!i0.upsampled && i0.upsampler == 0,
       "upsampler: identity none metadata is upright");

    ident_params.upsampler = 2;
    id<MTLCommandBuffer> c1 = [queue commandBuffer];
    GpuDisplayInfo i1;
    ok(gpu_display_encode((__bridge void*)c1, snapshot, ident_params,
                          (__bridge void*)ident_fx,
                          size_t(w) * size_t(h) * 4,
                          (__bridge void*)ident_texture, &err, &i1),
       "upsampler: identity MetalFX accepted");
    [c1 commit];
    [c1 waitUntilCompleted];
    ok(std::memcmp(none_bytes.data(), [ident_fx contents],
                   none_bytes.size()) == 0,
       "upsampler: identity MetalFX is byte-identical to none");
    ok(!i1.upsampled && i1.upsampler == 0,
       "upsampler: identity extent forces the effective backend to none");
  }

  // MetalFX at a larger extent. It cannot match bilinear, but the report must
  // name what ran and the fallback must be explicit when it did not.
  params.dither = false;
  params.upsampler = 2;
  id<MTLBuffer> fx_buf =
      [device newBufferWithLength:size_t(ow) * size_t(oh) * 4
                          options:MTLResourceStorageModeShared];
  id<MTLCommandBuffer> fx_cb = [queue commandBuffer];
  GpuDisplayInfo fx_info;
  ok(gpu_display_encode((__bridge void*)fx_cb, snapshot, params,
                        (__bridge void*)fx_buf,
                        size_t(ow) * size_t(oh) * 4, (__bridge void*)texture,
                        &err, &fx_info),
     "upsampler: MetalFX request accepted");
  [fx_cb commit];
  [fx_cb waitUntilCompleted];
  ok(fx_cb.status == MTLCommandBufferStatusCompleted,
     "upsampler: MetalFX command buffer completed");
  ok(fx_info.requested == 2 && fx_info.upsampled,
     "upsampler: MetalFX metadata reports the request and extent");
  std::string why;
  const bool fx_available = gpu_upsampler_available(2, &why);
  if (fx_available) {
    ok(fx_info.upsampler == 2 && fx_info.fallback.empty(),
       "upsampler: MetalFX reports the real backend");
  } else {
    ok(fx_info.upsampler == 1 && !fx_info.fallback.empty(),
       "upsampler: unavailable MetalFX falls back with a named reason");
  }
  bool fx_opaque = true;
  bool fx_varied = false;
  // The scaler writes its private output straight into the display texture;
  // `fx_buf` holds the film-extent scaler input.
  std::vector<unsigned char> fx_display(size_t(ow) * size_t(oh) * 4);
  [texture getBytes:fx_display.data()
        bytesPerRow:NSUInteger(ow) * 4
         fromRegion:MTLRegionMake2D(0, 0, NSUInteger(ow), NSUInteger(oh))
        mipmapLevel:0];
  const unsigned char* fx = fx_display.data();
  ok(std::memcmp(fx, [fx_buf contents], fx_display.size()) == 0,
     "upsampler: MetalFX shared buffer matches the display texture");
  for (size_t i = 0; i < size_t(ow) * size_t(oh); ++i) {
    if (fx[i * 4 + 3] != 255) fx_opaque = false;
    if (i > 0 && std::memcmp(fx + i * 4, fx, 4) != 0) fx_varied = true;
  }
  ok(fx_opaque, "upsampler: MetalFX output is opaque");
  ok(fx_varied, "upsampler: MetalFX wrote a non-constant image");
}

struct SnapshotCapture {
  GpuFilmSnapshot last;
  int calls = 0;
};

bool check_snapshot(id<MTLDevice> device) {
  (void)device;
  Scene scene = make_demo_scene();
  RenderOptions opt;
  opt.spp = 4;
  opt.resolution_over = "32x24";
  opt.publish_interval_ms = 0;

  SnapshotCapture capture;
  GpuProgressFn progress = [](const float*, int, int, int, int) {};
  GpuFilmSnapshotFn snapshot = [&](const GpuFilmSnapshot& s) {
    capture.last = s;
    ++capture.calls;
  };

  std::vector<float> image;
  RenderStats stats;
  std::string err;
  ok(gpu_render(scene, opt, &image, &stats, &err, progress, nullptr, nullptr,
                snapshot),
     "snapshot: render succeeded");
  ok(capture.calls > 0, "snapshot: publish callback ran");
  ok(capture.last.buffer != nullptr && capture.last.owner != nullptr,
     "snapshot: buffer and owner are live");
  ok(capture.last.width == stats.width && capture.last.height == stats.height,
     "snapshot: extent matches the render");
  ok(capture.last.pass == stats.completed_samples,
     "snapshot: pass matches the resolved film");

  const float* film = static_cast<const float*>(
      [(__bridge id<MTLBuffer>)capture.last.buffer contents]);
  const size_t count = size_t(stats.width) * size_t(stats.height) * 3;
  bool equal = image.size() == count;
  for (size_t i = 0; equal && i < count; ++i) {
    if (std::memcmp(&image[i], &film[i], sizeof(float)) != 0) equal = false;
  }
  ok(equal, "snapshot: device film matches the CPU result bit for bit");
  return true;
}

struct RouteCapture {
  std::atomic<int> cpu_frames{0};
  std::atomic<int> gpu_frames{0};
};

void check_supervisor_route(const Scene& scene, bool accept_gpu, bool region,
                            RouteCapture* out) {
  SupervisorConfig config;
  config.spp = 4;
  config.resolution = "32x24";
  config.backend = SupervisorBackend::kMetal;
  config.publish_interval_ms = 0;
  config.label = "display-hook";
  if (region) {
    config.region.x = 0;
    config.region.y = 0;
    config.region.width = 8;
    config.region.height = 8;
    config.region.feather = 0.0f;
  }

  RenderSupervisor supervisor(
      [out](const unsigned char*, int, int, SupervisorStatus) {
        out->cpu_frames.fetch_add(1, std::memory_order_relaxed);
      },
      [](SupervisorStatus) {});
  supervisor.set_gpu_frame_callback(
      [out, accept_gpu](const GpuDisplayFrame&, SupervisorStatus) {
        out->gpu_frames.fetch_add(1, std::memory_order_relaxed);
        return accept_gpu;
      });
  supervisor.start(scene, config);
  supervisor.wait();
  supervisor.stop();
}

struct UpsampleCapture {
  std::atomic<int> frames{0};
  std::atomic<int> upsampled{0};
  std::atomic<int> below_floor_upsampled{0};
  std::atomic<int> above_floor_skipped{0};
  std::atomic<int> terminal{0};
  std::atomic<int> terminal_upsampled{0};
  std::atomic<int> bad_extent{0};
  std::atomic<int> info_upsampled{0};
  std::atomic<int> host_frames{0};
  std::atomic<int> host_bad_extent{0};
};

void check_supervisor_upsample(const Scene& scene, bool on_completion,
                               int min_samples, int floor,
                               UpsampleCapture* out,
                               RenderRegion region = {}) {
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  id<MTLCommandQueue> queue = [device newCommandQueue];
  ok(device && queue, "supervisor upsampler: Metal device and queue");

  SupervisorConfig config;
  config.spp = 8;
  config.resolution = "32x24";
  config.backend = SupervisorBackend::kMetal;
  config.publish_interval_ms = 0;
  config.label = "upsampler";
  config.upsampler = DisplayUpsampler::kLinear;
  config.display_resolution = "64x48";
  config.upsample_on_completion = on_completion;
  config.min_upsampler_samples = min_samples;
  config.region = region;

  void* device_ptr = (__bridge void*)device;
  void* queue_ptr = (__bridge void*)queue;
  RenderSupervisor supervisor(
      [out](const unsigned char* rgb, int w, int h, SupervisorStatus) {
        out->host_frames.fetch_add(1, std::memory_order_relaxed);
        if (!rgb || w != 32 || h != 24)
          out->host_bad_extent.fetch_add(1, std::memory_order_relaxed);
      },
      [](SupervisorStatus) {});
  supervisor.set_gpu_frame_callback(
      [out, device_ptr, queue_ptr, floor](const GpuDisplayFrame& frame,
                                          SupervisorStatus) -> bool {
        const int pass = frame.snapshot.pass;
        const bool last = pass >= frame.snapshot.passes;
        const bool up = frame.params.upsampler != 0;
        out->frames.fetch_add(1, std::memory_order_relaxed);
        if (up) out->upsampled.fetch_add(1, std::memory_order_relaxed);
        if (pass < floor && up)
          out->below_floor_upsampled.fetch_add(1, std::memory_order_relaxed);
        if (pass >= floor && !up && !last)
          out->above_floor_skipped.fetch_add(1, std::memory_order_relaxed);
        if (last) {
          out->terminal.fetch_add(1, std::memory_order_relaxed);
          if (up) out->terminal_upsampled.fetch_add(1,
                                                    std::memory_order_relaxed);
        }
        if (frame.width != (up ? 64 : 32) ||
            frame.height != (up ? 48 : 24)) {
          out->bad_extent.fetch_add(1, std::memory_order_relaxed);
        }

        // Encode like the adapter so `info` reports what really ran.
        id<MTLDevice> dev = (__bridge id<MTLDevice>)device_ptr;
        id<MTLCommandQueue> q = (__bridge id<MTLCommandQueue>)queue_ptr;
        MTLTextureDescriptor* td = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                         width:NSUInteger(frame.width)
                                        height:NSUInteger(frame.height)
                                     mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        td.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
        const size_t bytes =
            size_t(frame.width) * size_t(frame.height) * 4;
        id<MTLBuffer> buf =
            [dev newBufferWithLength:bytes
                             options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = [q commandBuffer];
        std::string err;
        if (tex && buf &&
            gpu_display_encode((__bridge void*)cb, frame.snapshot,
                               frame.params, (__bridge void*)buf, bytes,
                               (__bridge void*)tex, &err, &frame.info)) {
          [cb commit];
          [cb waitUntilCompleted];
        }
        if (frame.info.upsampled)
          out->info_upsampled.fetch_add(1, std::memory_order_relaxed);
        return true;
      });
  supervisor.start(scene, config);
  supervisor.wait();
  const SupervisorStatus status = supervisor.status();
  supervisor.stop();
  const bool expect_up = out->terminal_upsampled.load() > 0;
  ok(status.upsampler == (expect_up ? "linear" : "none") &&
         status.display_width == (expect_up ? 64 : 32) &&
         status.display_height == (expect_up ? 48 : 24),
     "supervisor upsampler: status names the final backend and display extent");
  ok(status.stats.upsampler == (expect_up ? "linear" : "none") &&
         (expect_up ? status.stats.upsampled_frames > 0
                    : status.stats.upsampled_frames == 0),
     "supervisor upsampler: stats record the final upsampled frame");
}

struct HostUpsampleCapture {
  std::atomic<int> frames{0};
  std::atomic<int> bad_extent{0};
  std::atomic<int> named{0};
};

void check_supervisor_host_upsample(const Scene& scene,
                                    HostUpsampleCapture* out) {
  SupervisorConfig config;
  config.spp = 2;
  config.resolution = "32x24";
  config.backend = SupervisorBackend::kCpu;
  config.publish_interval_ms = 0;
  config.label = "upsampler-host";
  config.upsampler = DisplayUpsampler::kLinear;
  config.display_resolution = "64x48";

  RenderSupervisor supervisor(
      [out](const unsigned char* rgb, int w, int h, SupervisorStatus st) {
        out->frames.fetch_add(1, std::memory_order_relaxed);
        if (!rgb || w != 64 || h != 48)
          out->bad_extent.fetch_add(1, std::memory_order_relaxed);
        if (st.upsampler == "linear (host)" && st.display_width == 64 &&
            st.display_height == 48) {
          out->named.fetch_add(1, std::memory_order_relaxed);
        }
      },
      [](SupervisorStatus) {});
  const unsigned generation = supervisor.start(scene, config);
  ok(generation != 0, "supervisor host upsampler: generation started");
  supervisor.wait();
  const SupervisorStatus status = supervisor.status();
  supervisor.stop();

  ok(out->frames.load() > 0, "supervisor host upsampler: frames published");
  ok(out->bad_extent.load() == 0,
     "supervisor host upsampler: display extent is the upsampled size");
  ok(out->named.load() == out->frames.load(),
     "supervisor host upsampler: every frame names the host backend");
  ok(status.stats.upsampler == "linear (host)",
     "supervisor host upsampler: stats name the host backend");
  ok(status.stats.display_width == 64 && status.stats.display_height == 48,
     "supervisor host upsampler: stats record the display extent");
  ok(status.stats.upsampled_frames > 0,
     "supervisor host upsampler: upsampled frames are counted");
}

}  // namespace

int main() {
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
      std::printf("display_hook_smoke: SKIP (no Metal device)\n");
      return 77;
    }
    id<MTLCommandQueue> queue = [device newCommandQueue];
    ok(queue != nil, "metal queue");

    const int W = 64, H = 48;
    std::vector<float> film(size_t(W) * size_t(H) * 3);
    for (size_t i = 0; i < film.size(); ++i) {
      // A spread across the display range, including clipped values.
      film[i] = float((int(i * 37) % 1000) / 120.0) - 0.25f;
    }
    for (const char* display : {"Linear", "sRGB", "ACES"}) {
      check_display_tail(device, queue, film, W, H, display, false);
      check_display_tail(device, queue, film, W, H, display, true);
    }
    check_resize_bilinear();
    check_upsampler_tail(device, queue, film, W, H);
    check_post_chain(device, queue, film, W, H);
    check_lens_flare_aperture(device, queue);
    check_post_chain_mask(device, queue, film, W, H);

    check_snapshot(device);

    const Scene scene = make_demo_scene();
    {
      UpsampleCapture capture;
      check_supervisor_upsample(scene, false, 0, 0, &capture);
      std::printf("upsample[always]: frames=%d up=%d bad-extent=%d\n",
                  capture.frames.load(), capture.upsampled.load(),
                  capture.bad_extent.load());
      ok(capture.frames.load() > 0, "upsample[always]: frames published");
      ok(capture.upsampled.load() == capture.frames.load(),
         "upsample[always]: every frame is upsampled");
      ok(capture.bad_extent.load() == 0,
         "upsample[always]: upsampled frames use the display extent");
      ok(capture.info_upsampled.load() == capture.frames.load(),
         "upsample[always]: info reports every upsampled frame");
    }
    {
      UpsampleCapture capture;
      check_supervisor_upsample(scene, true, 0, 0, &capture);
      std::printf("upsample[completion]: frames=%d up=%d terminal=%d\n",
                  capture.frames.load(), capture.upsampled.load(),
                  capture.terminal.load());
      ok(capture.terminal.load() > 0,
         "upsample[completion]: a terminal frame was published");
      ok(capture.terminal_upsampled.load() == capture.terminal.load(),
         "upsample[completion]: the terminal frame is upsampled");
      ok(capture.upsampled.load() == capture.terminal.load(),
         "upsample[completion]: only the terminal frame is upsampled");
      ok(capture.bad_extent.load() == 0,
         "upsample[completion]: film frames keep the film extent");
    }
    {
      UpsampleCapture capture;
      check_supervisor_upsample(scene, false, 8, 8, &capture);
      std::printf("upsample[floor]: frames=%d up=%d below-floor-up=%d\n",
                  capture.frames.load(), capture.upsampled.load(),
                  capture.below_floor_upsampled.load());
      ok(capture.frames.load() > capture.upsampled.load(),
         "upsample[floor]: early frames are suppressed");
      ok(capture.below_floor_upsampled.load() == 0,
         "upsample[floor]: no frame below the floor is upsampled");
      ok(capture.above_floor_skipped.load() == 0,
         "upsample[floor]: frames at or above the floor are upsampled");
      ok(capture.upsampled.load() > 0,
         "upsample[floor]: the floor eventually releases");
    }
    {
      // The floor is independent of completion: a terminal frame below it
      // still shows the film resolution.
      UpsampleCapture capture;
      check_supervisor_upsample(scene, true, 16, 0, &capture);
      std::printf("upsample[completion-floor]: frames=%d up=%d terminal=%d\n",
                  capture.frames.load(), capture.upsampled.load(),
                  capture.terminal.load());
      ok(capture.terminal.load() > 0,
         "upsample[completion-floor]: a terminal frame was published");
      ok(capture.upsampled.load() == 0,
         "upsample[completion-floor]: the floor suppresses the terminal frame");
      ok(capture.bad_extent.load() == 0,
         "upsample[completion-floor]: frames keep the film extent");
    }
    {
      // A region addresses film-extent coordinates, so it must not be
      // upsampled even when the config requests it.
      UpsampleCapture capture;
      RenderRegion region;
      region.x = 8;
      region.y = 6;
      region.width = 16;
      region.height = 12;
      check_supervisor_upsample(scene, false, 0, 0, &capture, region);
      std::printf("upsample[region]: gpu=%d host=%d up=%d bad-extent=%d\n",
                  capture.frames.load(), capture.host_frames.load(),
                  capture.upsampled.load(), capture.host_bad_extent.load());
      ok(capture.host_frames.load() > 0,
         "upsample[region]: region publishes on the host path");
      ok(capture.frames.load() == 0,
         "upsample[region]: a region never reaches the GPU sink");
      ok(capture.upsampled.load() == 0,
         "upsample[region]: region publishes stay at the film extent");
      ok(capture.host_bad_extent.load() == 0,
         "upsample[region]: region frames keep the film extent");
    }
    {
      // The shell sink queues the frame and encodes later, so it reports the
      // backend after the encode. The supervisor must adopt that report rather
      // than keep the pre-encode "none".
      SupervisorConfig config;
      config.spp = 2;
      config.resolution = "32x24";
      config.backend = SupervisorBackend::kMetal;
      config.publish_interval_ms = 0;
      config.upsampler = DisplayUpsampler::kMetalFX;
      config.display_resolution = "64x48";
      RenderSupervisor supervisor(
          [](const unsigned char*, int, int, SupervisorStatus) {},
          [](SupervisorStatus) {});
      supervisor.set_gpu_frame_callback(
          [](const GpuDisplayFrame&, SupervisorStatus) { return true; });
      const unsigned generation = supervisor.start(scene, config);
      ok(generation != 0, "upsample[async]: generation started");
      supervisor.wait();
      GpuDisplayInfo info;
      info.requested = 2;
      info.upsampler = 2;
      info.upsampled = true;
      supervisor.report_display_backend(generation, info, 64, 48);
      const SupervisorStatus reported = supervisor.status();
      supervisor.stop();
      ok(reported.upsampler == "metalfx",
         "upsample[async]: the deferred report names the real backend");
      ok(reported.display_width == 64 && reported.display_height == 48,
         "upsample[async]: the deferred report carries the display extent");
      ok(reported.stats.upsampler == "metalfx" &&
             reported.stats.upsampled_frames >= 1,
         "upsample[async]: stats adopt the deferred report");
    }
    {
      HostUpsampleCapture capture;
      check_supervisor_host_upsample(scene, &capture);
      std::printf("upsample[host]: frames=%d named=%d\n",
                  capture.frames.load(), capture.named.load());
    }
    {
      RouteCapture route;
      check_supervisor_route(scene, true, false, &route);
      std::printf("route[gpu]: cpu=%d gpu=%d\n", route.cpu_frames.load(),
                  route.gpu_frames.load());
      ok(route.gpu_frames.load() > 0, "route: default tail uses the GPU sink");
      ok(route.cpu_frames.load() == 0,
         "route: accepted GPU frames skip the host frame callback");
    }
    {
      RouteCapture route;
      check_supervisor_route(scene, false, false, &route);
      std::printf("route[declined]: cpu=%d gpu=%d\n",
                  route.cpu_frames.load(), route.gpu_frames.load());
      ok(route.cpu_frames.load() > 0,
         "route: a declined sink falls back to the host frame callback");
    }
    {
      RouteCapture route;
      check_supervisor_route(scene, true, true, &route);
      std::printf("route[region]: cpu=%d gpu=%d\n", route.cpu_frames.load(),
                  route.gpu_frames.load());
      ok(route.cpu_frames.load() > 0,
         "route: a region publish stays on the host path");
      ok(route.gpu_frames.load() == 0,
         "route: a region publish never calls the GPU sink");
    }

    std::printf("display_hook_smoke: PASS (%d checks)\n", checks);
    return 0;
  }
}
