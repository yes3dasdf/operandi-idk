// tetopath — guided à-trous denoiser (clean-room, CPU oracle). See
// tetopath/atrous.h for the contract this file implements (design/37 §4–§7,
// docs/denoise-options.md arm E1).
#include "tetopath/atrous.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tetopath {

namespace {

// Chroma-normalisation epsilon, depth epsilon, and the noise clamp from
// design/37 §5.2. Background values match the AOV conventions in
// include/tetopath/aov.h (depth 0, material -1; design/37 §4.2).
constexpr double kChromaEps = 1e-3;
constexpr double kDepthEps = 1e-3;
constexpr double kNoiseMin = 0.25;
constexpr double kNoiseMax = 4.0;

// 5×5 B3 spline kernel, separable (design/37 §5.1): h = [1,4,6,4,1]/16.
constexpr double kKernel[5] = {1.0, 4.0, 6.0, 4.0, 1.0};

// Plane slots in AtrousWorkspace::planes.
enum Plane {
  kPlaneLcur = 0,
  kPlaneLdst = 1,
  kPlaneCocur = 2,
  kPlaneCodst = 3,
  kPlaneCgcur = 4,
  kPlaneCgdst = 5,
};

// A pixel is background when depth says 0 (no primary hit) or the material
// slot is -1. Background pixels copy raw and are never neighbour sources.
bool background_of(const AtrousGuides& g, size_t i) {
  if (g.depth && !(g.depth[i] > 0.0f)) return true;
  if (g.material && g.material[i] < 0.0f) return true;
  return false;
}

}  // namespace

// ── workspace ───────────────────────────────────────────────────────────────

bool AtrousWorkspace::reserve(int w, int h) {
  if (w <= 0 || h <= 0) return false;
  const size_t count = size_t(w) * size_t(h);
  bool sized = true;
  for (int p = 0; p < 6; ++p) sized = sized && planes[p].size() >= count;
  sized = sized && noise.size() >= count && background.size() >= count;
  if (sized) return true;
  for (int p = 0; p < 6; ++p) planes[p].assign(count, 0.0f);
  noise.assign(count, 0.0f);
  background.assign(count, uint8_t(0));
  median_scratch.assign(9, 0.0f);
  return false;
}

// ── persistent worker pool ──────────────────────────────────────────────────
//
// One process-wide pool, created on first use (documented deviation from
// design/37 §7, which had the pool owned by the workspace: one pool, shared,
// serialized by the mutex between concurrent callers). The dispatching thread
// participates in the pass and then waits for the spawned workers. Row claims
// are atomic; every output pixel is computed entirely inside one claim, so the
// claim order never changes a result (§7 determinism).

namespace {

class RowPool {
 public:
  static RowPool& get() {
    static RowPool pool;
    return pool;
  }

  // Runs `body(row)` for every row in [0, row_count). `body` must not outlive
  // this call. Concurrent callers are serialized on busy_ for the whole
  // dispatch (the header's determinism contract depends on one dispatch at a
  // time).
  void run(const std::function<void(int)>* body_fn, int row_count) {
    if (row_count <= 0) return;
    std::lock_guard<std::mutex> busy(busy_);
    std::unique_lock<std::mutex> L(mu_);
    body_ = body_fn;
    rows_ = row_count;
    next_row_.store(0);
    pending_ = int(workers_.size());
    ++generation_;  // workers wake once; a spawned worker must see this pass,
                    // so it is born with the previous generation in hand
    if (int(workers_.size()) < max_threads_) {
      const long seen = generation_ - 1;
      workers_.emplace_back([this, seen] { worker_loop(seen); });
      ++pending_;
    }
    L.unlock();
    work_cv_.notify_all();

    // Chief participates as worker 0.
    for (int row = next_row_.fetch_add(1); row < row_count;
         row = next_row_.fetch_add(1)) {
      (*body_fn)(row);
    }

    L.lock();
    done_cv_.wait(L, [this] { return pending_ == 0; });
    body_ = nullptr;
  }

 private:
  RowPool() {
    const unsigned hw = std::thread::hardware_concurrency();
    // Cap the pool: this is a display-stage process, not a render.
    max_threads_ = int(hw > 0 ? size_t(hw) : size_t(1));
    max_threads_ = std::min(max_threads_, 8);
  }

  ~RowPool() {
    {
      std::lock_guard<std::mutex> L(mu_);
      quit_ = true;
    }
    work_cv_.notify_all();
    for (std::thread& t : workers_) t.join();
  }

  void worker_loop(long seen) {
    while (true) {
      std::unique_lock<std::mutex> L(mu_);
      work_cv_.wait(L, [&] { return quit_ || generation_ != seen; });
      if (quit_) return;
      seen = generation_;
      const std::function<void(int)>* b = body_;
      const int row_count = rows_;
      L.unlock();
      for (int row = next_row_.fetch_add(1); row < row_count;
           row = next_row_.fetch_add(1)) {
        (*b)(row);
      }
      L.lock();
      if (--pending_ == 0) done_cv_.notify_all();
    }
  }

  std::mutex mu_;
  std::mutex busy_;  // serializes concurrent run() callers (header contract)
  std::condition_variable work_cv_, done_cv_;
  long generation_ = 0;
  int rows_ = 0;
  int pending_ = 0;
  int max_threads_ = 1;
  bool quit_ = false;
  std::atomic<int> next_row_{0};
  const std::function<void(int)>* body_ = nullptr;
  std::vector<std::thread> workers_;
};

}  // namespace

// ── settings guards ─────────────────────────────────────────────────────────

namespace {

bool settings_valid(const AtrousSettings& s, std::string* err) {
  if (s.scales < 1 || s.scales > 5) {
    if (err) *err = "atrous: scales must be 1..5";
    return false;
  }
  const double sigmas[5] = {s.sigma_lum, s.sigma_chroma, s.sigma_normal,
                            s.sigma_depth, s.sigma_albedo};
  for (int i = 0; i < 5; ++i) {
    if (!std::isfinite(sigmas[i]) || sigmas[i] <= 0.0) {
      if (err) *err = "atrous: sigmas must be finite and positive";
      return false;
    }
  }
  if (!std::isfinite(s.firefly_k) || s.firefly_k < 1.0) {
    if (err) *err = "atrous: firefly_k must be finite and >= 1";
    return false;
  }
  if (s.prefilter_guides) {
    if (err) *err = "atrous: guide prefilter is not implemented in v1";
    return false;
  }
  return true;
}

}  // namespace

// ── the filter ──────────────────────────────────────────────────────────────

bool atrous_apply(const float* raw, const AtrousGuides& guides,
                  const AtrousSettings& settings, float* out,
                  AtrousWorkspace* ws, AtrousStatus* status,
                  std::string* err) {
  if (err) err->clear();
  if (status) *status = AtrousStatus{};
  if (!raw || !out || !ws) {
    if (err) *err = "atrous: missing raw film, output, or workspace";
    return false;
  }
  if (out == raw) {
    if (err) *err = "atrous: output must not alias the raw film";
    return false;
  }
  const int w = guides.width;
  const int h = guides.height;
  if (w <= 0 || h <= 0) {
    if (err) *err = "atrous: empty extent";
    return false;
  }
  if (!settings_valid(settings, err)) return false;
  ws->reserve(w, h);

  const float* depth = guides.depth;
  const float* material = guides.material;
  const float* normal = guides.normal;
  const float* albedo = guides.albedo;
  const float* variance = guides.variance;
  const int* samples = guides.samples;

  const auto fail = [&](const char* message) {
    if (err) *err = message;
    return false;
  };

  const auto t0 = std::chrono::steady_clock::now();
  const size_t count = size_t(w) * size_t(h);
  float* Lcur = ws->planes[kPlaneLcur].data();
  float* Ldst = ws->planes[kPlaneLdst].data();
  float* cocur = ws->planes[kPlaneCocur].data();
  float* codst = ws->planes[kPlaneCodst].data();
  float* cgcur = ws->planes[kPlaneCgcur].data();
  float* cgdst = ws->planes[kPlaneCgdst].data();
  float* noise_plane = ws->noise.data();
  uint8_t* bg = ws->background.data();

  // ── 1. transform into luma/chroma (§4.1); background mask (§4.2) ────────
  int background_pixels = 0;
  for (size_t i = 0; i < count; ++i) {
    const double r = double(raw[i * 3 + 0]);
    const double g = double(raw[i * 3 + 1]);
    const double b = double(raw[i * 3 + 2]);
    if (!(r >= 0.0) || !(g >= 0.0) || !(b >= 0.0)) {
      return fail("atrous: non-finite or negative input");
    }
    const double Y = 0.25 * r + 0.5 * g + 0.25 * b;
    const double Co = 0.5 * r - 0.5 * b;
    const double Cg = -0.25 * r + 0.5 * g - 0.25 * b;
    const double Yc = std::max(Y, 0.0);
    Lcur[i] = float(std::log1p(Yc));
    cocur[i] = float(Co / (Yc + kChromaEps));
    cgcur[i] = float(Cg / (Yc + kChromaEps));
    bg[i] = uint8_t(background_of(guides, i) ? 1 : 0);
    background_pixels += int(bg[i]);
    noise_plane[i] = 0.0f;
  }

  // ── 2. noise scale plane (§4.3) ─────────────────────────────────────────
  // The `variance` guide (relative standard error of mean luminance) is used
  // where it is positive; missing pixels get the local high-pass estimate.
  bool saw_rel = false;
  if (variance) {
    for (size_t i = 0; i < count; ++i) {
      if (bg[i]) continue;
      const double v = double(variance[i]);
      if (!std::isfinite(v) || !(v > 0.0)) continue;  // 0 = gate off pixel
      saw_rel = true;
      noise_plane[i] = float(std::min(kNoiseMax, std::max(kNoiseMin, v)));
    }
  }
  for (size_t i = 0; i < count; ++i) {
    if (bg[i] || noise_plane[i] > 0.0f) continue;
    const int x = int(i % size_t(w));
    const int y = int(i / size_t(w));
    // Local fallback: |L - mean(L of 3×3 neighbours)| vs 1/sqrt(n), take the
    // max, then clamp to the same [0.25, 4] window (§4.3).
    double neighbour_sum = 0.0;
    double neighbours = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
      const int yy = std::max(0, std::min(h - 1, y + dy));
      for (int dx = -1; dx <= 1; ++dx) {
        if (dx == 0 && dy == 0) continue;
        const int xx = std::max(0, std::min(w - 1, x + dx));
        neighbour_sum += double(Lcur[size_t(yy) * size_t(w) + size_t(xx)]);
        neighbours += 1.0;
      }
    }
    const double mean = neighbours > 0.0 ? neighbour_sum / neighbours : 0.0;
    const double highpass = std::fabs(double(Lcur[i]) - mean);
    const double n = samples ? std::max(1, samples[i]) : 1;
    const double local = std::max(highpass, 1.0 / std::sqrt(double(n)));
    noise_plane[i] = float(std::min(kNoiseMax, std::max(kNoiseMin, local)));
  }

  // ── 3. firefly clamp (off by default, §5.3) ─────────────────────────────
  // Median of the 3×3 L neighbourhood via nth_element; strictly clamp L above
  // k · median. Single-threaded, fixed iteration order.
  if (settings.firefly_clamp) {
    std::vector<float>& med = ws->median_scratch;
    for (size_t i = 0; i < count; ++i) {
      if (bg[i]) continue;
      const int x = int(i % size_t(w));
      const int y = int(i / size_t(w));
      int c = 0;
      for (int dy = -1; dy <= 1; ++dy) {
        const int yy = std::max(0, std::min(h - 1, y + dy));
        for (int dx = -1; dx <= 1; ++dx) {
          const int xx = std::max(0, std::min(w - 1, x + dx));
          med[c++] = Lcur[size_t(yy) * size_t(w) + size_t(xx)];
        }
      }
      std::nth_element(med.begin(), med.begin() + 4, med.end());
      const double m = double(med[4]);
      if (double(Lcur[i]) > settings.firefly_k * m) {
        Lcur[i] = float(settings.firefly_k * m);
      }
    }
  }

  // ── 4. the multi-scale separable passes (§5.1, §5.2) ────────────────────
  //
  // For each scale s (tap offsets k·2^s), the L plane runs first (tight w_L +
  // guides), then the chroma planes run together (wider w_C + guides, no
  // w_L), each as a horizontal then a vertical one-dimensional pass. Each
  // pass reads its source plane and writes the destination plane, then the
  // roles swap, so after the two passes per scale the filtered data is back
  // in the *cur slots. Chroma passes apply one shared weight to both planes
  // so co and cg cannot desaturate relative to each other.
  std::atomic<int> unfiltered{0};

  const auto separable_pass = [&](bool luma_group, bool vertical, int step,
                                  float* const src[2], float* const dst[2]) {
    // Geometry: a horizontal pass dispatches h line jobs (one per image row,
    // taps moving along x); a vertical pass dispatches w line jobs (one per
    // column, taps moving along y). Line length equals the along-axis length.
    const int line_count = vertical ? w : h;
    const int axis_len = vertical ? h : w;
    const double sigma_lum = settings.sigma_lum;
    const double sigma_chroma = settings.sigma_chroma;
    const double sigma_normal = settings.sigma_normal;
    const double sigma_depth = settings.sigma_depth;
    const double sigma_albedo = settings.sigma_albedo;

    std::function<void(int)> body = [&](int line) {
      const auto idx = [&](int along) -> size_t {
        return vertical ? size_t(along) * size_t(w) + size_t(line)
                        : size_t(line) * size_t(w) + size_t(along);
      };
      for (int across = 0; across < axis_len; ++across) {
        const size_t p = idx(across);
        if (bg[p]) {  // background: copy through, never filtered
          dst[0][p] = src[0][p];
          if (!luma_group) dst[1][p] = src[1][p];
          continue;
        }
        double wsum = 0.0;
        double acc0 = 0.0;
        double acc1 = 0.0;
        for (int k = -2; k <= 2; ++k) {
          const int along = across + k * step;
          if (along < 0 || along >= axis_len) continue;
          const size_t q = idx(along);
          if (bg[q]) continue;  // background is never a neighbour source

          // Guide-stopping terms (§5.2). Every absent guide contributes 1.
          double gw = 1.0;
          if (normal) {
            const float* np = normal + p * 3;
            const float* nq = normal + q * 3;
            double nd = double(np[0]) * double(nq[0]) +
                        double(np[1]) * double(nq[1]) +
                        double(np[2]) * double(nq[2]);
            nd = std::max(0.0, std::min(1.0, nd));
            gw *= std::exp(-(1.0 - nd) / sigma_normal);
          }
          if (depth) {
            const double zp = double(depth[p]);
            const double zq = double(depth[q]);
            gw *= std::exp(-std::fabs(zp - zq) /
                           (sigma_depth * (std::min(zp, zq) + kDepthEps)));
          }
          if (albedo) {
            const float* ap = albedo + p * 3;
            const float* aq = albedo + q * 3;
            const double d = std::fabs(double(ap[0]) - double(aq[0])) +
                             std::fabs(double(ap[1]) - double(aq[1])) +
                             std::fabs(double(ap[2]) - double(aq[2]));
            gw *= std::exp(-d / sigma_albedo);
          }
          if (material && material[p] != material[q]) gw = 0.0;
          if (samples) {
            const double sp = double(samples[p]);
            const double sq = double(samples[q]);
            const double hi = std::max(sp, sq);
            gw *= hi > 0.0 ? std::sqrt(std::min(sp, sq) / hi) : 1.0;
          }

          // Range term: tight w_L on the luma pass, wider w_C shared across
          // both chroma planes (§5.2 — chroma never carries w_L).
          double rw;
          if (luma_group) {
            rw = std::exp(-std::fabs(double(src[0][q]) - double(src[0][p])) /
                          (sigma_lum * double(noise_plane[p])));
          } else {
            const double d = std::fabs(double(src[0][q]) - double(src[0][p])) +
                             std::fabs(double(src[1][q]) - double(src[1][p]));
            rw = std::exp(-d / sigma_chroma);
          }

          const double wk = (kKernel[k + 2] / 16.0) * gw * rw;
          if (!(wk > 0.0)) continue;  // exact 0 (material cut) or NaN guard
          wsum += wk;
          acc0 += wk * double(src[0][q]);
          if (!luma_group) acc1 += wk * double(src[1][q]);
        }
        if (!(wsum > 0.0)) {  // structurally unreachable (centre w > 0);
                              // counted for honesty if it ever happens
          dst[0][p] = src[0][p];
          if (!luma_group) dst[1][p] = src[1][p];
          unfiltered.fetch_add(1);
          continue;
        }
        dst[0][p] = float(acc0 / wsum);
        if (!luma_group) dst[1][p] = float(acc1 / wsum);
      }
    };
    RowPool::get().run(&body, line_count);
  };

  const int scales = settings.scales;
  for (int s = 0; s < scales; ++s) {
    const int step = 1 << s;
    // Luma: H then V.
    {
      float* const src[2] = {Lcur, nullptr};
      float* const dst[2] = {Ldst, nullptr};
      separable_pass(true, false, step, src, dst);
    }
    {
      float* const src[2] = {Ldst, nullptr};
      float* const dst[2] = {Lcur, nullptr};
      separable_pass(true, true, step, src, dst);
    }
    // Chroma (co, cg together): H then V.
    {
      float* const src[2] = {cocur, cgcur};
      float* const dst[2] = {codst, cgdst};
      separable_pass(false, false, step, src, dst);
    }
    {
      float* const src[2] = {codst, cgdst};
      float* const dst[2] = {cocur, cgcur};
      separable_pass(false, true, step, src, dst);
    }
  }

  // ── 5. reconstruct linear RGB (§4.1 inverse) ────────────────────────────
  for (size_t i = 0; i < count; ++i) {
    double r, g, b;
    if (bg[i]) {
      r = double(raw[i * 3 + 0]);
      g = double(raw[i * 3 + 1]);
      b = double(raw[i * 3 + 2]);
    } else {
      const double Y = std::expm1(std::max(double(Lcur[i]), 0.0));
      const double Co = double(cocur[i]) * (Y + kChromaEps);
      const double Cg = double(cgcur[i]) * (Y + kChromaEps);
      r = std::max(0.0, Y + Co - Cg);
      g = std::max(0.0, Y + Cg);
      b = std::max(0.0, Y - Co - Cg);
    }
    if (!(r >= 0.0) || !(g >= 0.0) || !(b >= 0.0)) {
      return fail("atrous: reconstruction produced a non-finite value");
    }
    out[i * 3 + 0] = float(r);
    out[i * 3 + 1] = float(g);
    out[i * 3 + 2] = float(b);
  }

  if (status) {
    status->variance = saw_rel ? std::string("rel-stderr") : std::string("local");
    status->scales = scales;
    status->unfiltered = unfiltered.load();
    status->background = background_pixels;
    status->ms = std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - t0)
                     .count();
  }
  return true;
}

}  // namespace tetopath
