// tetopath — guided à-trous denoiser (clean-room, CPU oracle).
//
// This implements the filter specified in ``docs/design/37-denoise-algorithm.md``
// as a display-stage post process (docs/denoise-options.md, arm E1). The
// algorithm is the classical edge-avoiding à-trous wavelet filter from the
// published literature (B3 kernel, guide-stopped weights, per-pixel noise
// scale), written from the formulas in `design/37`; no vendor code, kernels,
// weights, or model files were consulted or copied.
//
// Contract highlights (design/37 sections in brackets):
//
// - Input is raw *linear RGB* film, before exposure/tonemap/dither (§4.1).
//   Negative or non-finite input is a named error, never clamped (§4.1).
// - The filter works in luma/chroma space: ``L = log(1+Y)``,
//   ``co = Co/(Y+eps)``, ``cg = Cg/(Y+eps)`` (§4.1).
// - Guides are optional and per-pixel independent (§4.2):
//     `normal` w*h*3 unit, `depth` w*h primary hit distance (0 = background),
//     `material` w*h categorical (-1 = background), `albedo` w*h*3 linear,
//     `variance` w*h relative noise scale (the `noise` AOV: relative standard
//     error of mean luminance; an exact-variance plane can be labeled the
//     same way once the transport exposes one), `samples` w*h counts.
//     A pixel with depth 0 or material -1 is background: it is copied raw and
//     never used as a neighbour source (§4.2).
// - Noise scale per pixel (§4.3): the `variance` guide clamped to [0.25, 4]
//   where it is positive; a 3×3 local high-pass of L plus 1/sqrt(samples)
//   fallback elsewhere, reported as `variance: local`.
// - Edge-stopping weights (§5.2): w_L · w_C · w_N · w_Z · w_A · w_M · w_S.
//   The Luma pass uses the tight w_L; the chroma passes use the wider w_C
//   (§4.1 says to filter chroma with wider sigma).
// - Å-trous with the 5×5 B3 separable kernel ``h = [1,4,6,4,1]/16`` and taps
//   at offsets`` k·2^s``, k∈[-2,2] per axis, two dispatches per scale (§5.1).
// - Determinism: fixed row/scale/tap order, double-precision accumulation,
//   row-parallel only where the partition does not affect arithmetic order
//   (§7).
// - No history: the filter runs from scratch on the current frame (§6.5).
//
// Threading deviation from design/37 §7 for the v1 oracle: the worker pool is
// process-wide rather than owned by the workspace (one pool, shared). Row
// results are independent, so determinism is unaffected; the pool serializes
// concurrent callers. Workspace members below only hold per-frame buffers.
//
// The blend is NOT part of this module: `post.cpp` owns
// ``out = raw·(1-s) + denoised·s`` (§5.4). Background and unfiltered pixels
// are already the raw value, so they stay raw under any blend.
//
// Not implemented in this slice (documented gaps, named errors when enabled):
// guide prefilter (§5.3) and any learned/demodulated stage. A firefly clamp
// exists per §5.3 but is off by default.

#ifndef TETOPATH_ATROUS_H
#define TETOPATH_ATROUS_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tetopath {

struct AtrousSettings {
  int scales = 5;               // five scales = 31-pixel support (§5.1)
  double sigma_lum = 0.25;      // relative to noise_p (§5.2)
  double sigma_chroma = 0.5;    // wider chroma sigma (§4.1)
  double sigma_normal = 0.1;    // 1 - cos(angle) scale (§5.2)
  double sigma_depth = 0.02;    // relative to min(z_p, z_q)
  double sigma_albedo = 0.1;    // L1 albedo difference
  double firefly_k = 8.0;       // clamp L above this multiple of local median
  bool firefly_clamp = false;   // off by default (§5.3)
  bool prefilter_guides = false;  // not implemented: named error when true (§5.3)
};

struct AtrousGuides {
  const float* normal = nullptr;    // w*h*3 unit (optional)
  const float* depth = nullptr;     // w*h primary distance; 0 = background
  const float* material = nullptr;  // w*h categorical; -1 = background
  const float* albedo = nullptr;    // w*h*3 linear (optional)
  const float* position = nullptr;  // w*h*3 primary hit world space (optional)
  const float* variance = nullptr;  // w*h relative noise scale (optional; 0 = unknown per pixel)
  const int* samples = nullptr;     // w*h per-pixel counts (optional)
  int width = 0, height = 0;
};

// Observability, per design/37 §8 (`variance` names the guide source; the
// `unfiltered`/`background` counters keep the boundary honest).
struct AtrousStatus {
  std::string variance;  // "rel-stderr" | "local"
  int scales = 0;        // settings.scales actually run
  int unfiltered = 0;    // pixels whose Σw = 0 (they copy raw)
  int background = 0;    // pixels copied raw as background
  double ms = 0.0;
};

// Per-size scratch for the filter: six luma/chroma planes, the noise plane, the
// background mask, and the median scratch for the firefly clamp. Sized once
// per frame size; a repeat size allocates nothing. A size change reallocates.
// Not thread-safe; belongs to one render generation.
struct AtrousWorkspace {
  std::vector<float> planes[6];  // [Lcur, Ldst, cocur, codst, cgcur, cgdst]
  std::vector<float> noise;      // w*h relative noise scale
  std::vector<uint8_t> background;  // w*h, 1 = pixel is copied raw
  std::vector<float> median_scratch;  // 9 floats; firefly clamp (single-threaded)

  bool reserve(int w, int h);
};

// Filters the linear RGB film into `out` (`w*h*3`, may not alias `raw`).
// Guides may be absent individually; with no guide at all the filter still runs
// on luminance edges alone. Returns false with `err` on non-finite input, a
// size mismatch, an invalid settings combination, or a workspace failure; the
// caller must not treat `out` as valid in that case.
bool atrous_apply(const float* raw, const AtrousGuides& guides,
                  const AtrousSettings& settings, float* out,
                  AtrousWorkspace* workspace, AtrousStatus* status,
                  std::string* err);

}  // namespace tetopath

#endif  // TETOPATH_ATROUS_H
