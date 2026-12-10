// tetopath -- neural radiance cache (NRC) reference backend.
//
// A small fully connected MLP trained online from path suffixes. The contract
// is docs/design/43-neural-lights-ane.md section 5: probe at a diffuse bounce, return
// the radiance leaving that vertex, and train on the suffix of paths that are
// traced completely. This is the CPU oracle implementation; the Metal backend
// is a later slice and must fail loudly rather than ignore the knob.
//
// The public knobs match the reference product's three documented settings
// (the external observation archive (ai-lights)/ai_light_evidence.csv rows 7-8):
//
//   nrc.enabled         bool   off by default
//   nrc.warmup_spp      int    samples per pixel traced fully before queries
//   nrc.online_training bool   keep adapting after warm-up (unstable; opt-in)
//
// No vendor code, weights, or buffer names are used. Weights are generated at
// runtime from a deterministic seed, so a render is reproducible and the repo
// never carries a model file.
#pragma once

#include <cstdint>
#include <vector>

#include "tetopath/vec.h"

namespace tetopath {

// One probe. Position is normalised by the scene bounds inside the cache; the
// remaining values are already in a scale-free range.
struct NrcFeatures {
  Vec3 position;
  Vec3 normal;
  Vec3 direction;  // outgoing direction, away from the surface
  double roughness = 0.0;
};

// A 10 -> 64 -> 64 -> 3 fp32 MLP with Adam. One cache per render generation;
// it is not thread-safe (the CPU oracle traces serially).
class NrcCache {
 public:
  NrcCache() = default;
  NrcCache(const Vec3& bounds_center, double bounds_radius,
           int hidden_width = 64, std::uint64_t seed = 0x4E52435F5631ull);

  bool ready() const { return hidden_width_ > 0; }

  // Cache estimate of the radiance leaving the probe. Non-finite values are
  // clamped to zero; negative radiance is impossible and is clamped too.
  Vec3 eval(const NrcFeatures& features) const;

  // Add one fully traced suffix target. Returns true when the batch filled and
  // an optimizer step ran. Targets that are non-finite are ignored.
  bool observe(const NrcFeatures& features, const Vec3& target);

  // Train the observations that did not fill a whole batch. Warm-up calls this
  // so the query phase starts from every sample instead of dropping the tail.
  // Returns true when a partial batch was trained.
  bool flush();

  int samples_seen() const { return samples_seen_; }
  int training_steps() const { return training_steps_; }

  // Host-side GPU mirror: the Metal backend uploads the same deterministic
  // initial weights the CPU oracle would use, so the two backends start from
  // one definition (docs/design/43 section 5.2).
  int hidden_width() const { return hidden_width_; }
  const std::vector<float>& params() const { return params_; }

 private:
  static constexpr int kInputs = 10;
  static constexpr int kOutputs = 3;
  static constexpr int kBatch = 32;

  struct Sample {
    float input[kInputs] = {};
    float target[kOutputs] = {};
  };

  void encode(const NrcFeatures& features, float* out) const;
  void forward(const float* input, float* hidden1, float* hidden2,
               float* output) const;
  void train_batch();

  Vec3 center_{0, 0, 0};
  double radius_ = 1.0;
  int hidden_width_ = 0;

  // Flattened parameters in layer order, each layer row-major [output][input]
  // followed by its bias. Adam keeps the matching first/second moments.
  std::vector<float> params_;
  std::vector<float> grad_;
  std::vector<float> adam_m_;
  std::vector<float> adam_v_;
  int adam_step_ = 0;

  std::vector<Sample> batch_;
  int samples_seen_ = 0;
  int training_steps_ = 0;
};

}  // namespace tetopath
