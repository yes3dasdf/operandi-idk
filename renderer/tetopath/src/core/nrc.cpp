// tetopath -- CPU neural radiance cache (docs/design/43 section 5).
#include "tetopath/nrc.h"

#include <algorithm>
#include <cmath>

namespace tetopath {

namespace {

constexpr double kAdamBeta1 = 0.9;
constexpr double kAdamBeta2 = 0.999;
constexpr double kAdamEpsilon = 1e-8;
constexpr double kLearningRate = 0.002;
constexpr double kGradientClip = 5.0;
constexpr double kTargetClip = 1.0e4;

float finite_or_zero(double value) {
  return std::isfinite(value) ? static_cast<float>(value) : 0.0f;
}

}  // namespace

NrcCache::NrcCache(const Vec3& bounds_center, double bounds_radius,
                   const int hidden_width, const std::uint64_t seed)
    : center_{bounds_center},
      radius_{bounds_radius > 1e-9 ? bounds_radius : 1.0},
      hidden_width_{std::max(1, std::min(64, hidden_width))} {
  const int h = hidden_width_;
  const int count = h * kInputs + h + h * h + h + kOutputs * h + kOutputs;
  params_.assign(static_cast<std::size_t>(count), 0.0f);
  grad_.assign(static_cast<std::size_t>(count), 0.0f);
  adam_m_.assign(static_cast<std::size_t>(count), 0.0f);
  adam_v_.assign(static_cast<std::size_t>(count), 0.0f);

  Rng rng(seed);
  auto init = [&](float* weights, const int fan_in, const int fan_out) {
    const double scale = std::sqrt(2.0 / std::max(1, fan_in));
    for (int i = 0; i < fan_in * fan_out; ++i) {
      weights[i] = static_cast<float>((rng.unit() * 2.0 - 1.0) * scale);
    }
  };

  const int o1 = 0;
  const int o2 = o1 + h * kInputs;
  const int o3 = o2 + h;
  const int o4 = o3 + h * h;
  const int o5 = o4 + h;
  const int o6 = o5 + kOutputs * h;
  init(params_.data() + o1, kInputs, h);
  init(params_.data() + o3, h, h);
  init(params_.data() + o5, h, kOutputs);
  // Biases stay at zero; `params_` was zero-initialised.
  (void)o2;
  (void)o4;
  (void)o6;
}

void NrcCache::encode(const NrcFeatures& features, float* out) const {
  const double inv_radius = 1.0 / radius_;
  const Vec3 p = (features.position - center_) * inv_radius;
  out[0] = finite_or_zero(std::max(-2.0, std::min(2.0, p.x)));
  out[1] = finite_or_zero(std::max(-2.0, std::min(2.0, p.y)));
  out[2] = finite_or_zero(std::max(-2.0, std::min(2.0, p.z)));

  const Vec3 n = features.normal.normalize();
  out[3] = finite_or_zero(n.x);
  out[4] = finite_or_zero(n.y);
  out[5] = finite_or_zero(n.z);

  const Vec3 d = features.direction.normalize();
  out[6] = finite_or_zero(d.x);
  out[7] = finite_or_zero(d.y);
  out[8] = finite_or_zero(d.z);

  out[9] = finite_or_zero(std::max(0.0, std::min(1.0, features.roughness)));
}

void NrcCache::forward(const float* input, float* hidden1, float* hidden2,
                       float* output) const {
  const int h = hidden_width_;
  const float* w1 = params_.data();
  const float* b1 = w1 + h * kInputs;
  const float* w2 = b1 + h;
  const float* b2 = w2 + h * h;
  const float* w3 = b2 + h;
  const float* b3 = w3 + kOutputs * h;

  for (int j = 0; j < h; ++j) {
    float sum = b1[j];
    const float* row = w1 + j * kInputs;
    for (int i = 0; i < kInputs; ++i) sum += row[i] * input[i];
    hidden1[j] = sum > 0.0f ? sum : 0.0f;
  }
  for (int j = 0; j < h; ++j) {
    float sum = b2[j];
    const float* row = w2 + j * h;
    for (int i = 0; i < h; ++i) sum += row[i] * hidden1[i];
    hidden2[j] = sum > 0.0f ? sum : 0.0f;
  }
  for (int o = 0; o < kOutputs; ++o) {
    float sum = b3[o];
    const float* row = w3 + o * h;
    for (int j = 0; j < h; ++j) sum += row[j] * hidden2[j];
    output[o] = sum;
  }
}

Vec3 NrcCache::eval(const NrcFeatures& features) const {
  if (!ready()) return Vec3{0, 0, 0};
  float input[kInputs];
  float hidden1[64];
  float hidden2[64];
  float output[kOutputs];
  if (hidden_width_ > 64) return Vec3{0, 0, 0};
  encode(features, input);
  forward(input, hidden1, hidden2, output);
  return Vec3{std::max(0.0, double(output[0])),
              std::max(0.0, double(output[1])),
              std::max(0.0, double(output[2]))};
}

bool NrcCache::observe(const NrcFeatures& features, const Vec3& target) {
  if (!ready()) return false;
  if (!std::isfinite(target.x) || !std::isfinite(target.y) ||
      !std::isfinite(target.z)) {
    return false;
  }
  Sample sample;
  encode(features, sample.input);
  sample.target[0] = static_cast<float>(
      std::max(-kTargetClip, std::min(kTargetClip, target.x)));
  sample.target[1] = static_cast<float>(
      std::max(-kTargetClip, std::min(kTargetClip, target.y)));
  sample.target[2] = static_cast<float>(
      std::max(-kTargetClip, std::min(kTargetClip, target.z)));
  batch_.push_back(sample);
  ++samples_seen_;
  if (static_cast<int>(batch_.size()) < kBatch) return false;
  train_batch();
  return true;
}

bool NrcCache::flush() {
  if (!ready() || batch_.empty()) return false;
  train_batch();
  return true;
}

void NrcCache::train_batch() {
  const int h = hidden_width_;
  const int o1 = 0;
  const int o2 = o1 + h * kInputs;
  const int o3 = o2 + h;
  const int o4 = o3 + h * h;
  const int o5 = o4 + h;
  const int o6 = o5 + kOutputs * h;

  float* gw1 = grad_.data() + o1;
  float* gb1 = grad_.data() + o2;
  float* gw2 = grad_.data() + o3;
  float* gb2 = grad_.data() + o4;
  float* gw3 = grad_.data() + o5;
  float* gb3 = grad_.data() + o6;
  std::fill(grad_.begin(), grad_.end(), 0.0f);

  const float* w2 = params_.data() + o3;
  const float* w3 = params_.data() + o5;
  const float inv_batch = 1.0f / static_cast<float>(batch_.size());

  float hidden1[64];
  float hidden2[64];
  float output[kOutputs];
  float dout[kOutputs];
  float dh2[64];
  float dh1[64];

  for (const Sample& sample : batch_) {
    forward(sample.input, hidden1, hidden2, output);
    for (int o = 0; o < kOutputs; ++o) {
      dout[o] = 2.0f * (output[o] - sample.target[o]) * inv_batch;
    }
    for (int o = 0; o < kOutputs; ++o) {
      gb3[o] += dout[o];
      float* row = gw3 + o * h;
      for (int j = 0; j < h; ++j) row[j] += dout[o] * hidden2[j];
    }
    for (int j = 0; j < h; ++j) {
      float sum = 0.0f;
      for (int o = 0; o < kOutputs; ++o) sum += w3[o * h + j] * dout[o];
      dh2[j] = hidden2[j] > 0.0f ? sum : 0.0f;
      gb2[j] += dh2[j];
      float* row = gw2 + j * h;
      for (int k = 0; k < h; ++k) row[k] += dh2[j] * hidden1[k];
    }
    for (int k = 0; k < h; ++k) {
      float sum = 0.0f;
      for (int j = 0; j < h; ++j) sum += w2[j * h + k] * dh2[j];
      dh1[k] = hidden1[k] > 0.0f ? sum : 0.0f;
      gb1[k] += dh1[k];
      float* row = gw1 + k * kInputs;
      for (int i = 0; i < kInputs; ++i) row[i] += dh1[k] * sample.input[i];
    }
  }

  ++adam_step_;
  const double bias1 = 1.0 - std::pow(kAdamBeta1, adam_step_);
  const double bias2 = 1.0 - std::pow(kAdamBeta2, adam_step_);
  for (std::size_t i = 0; i < params_.size(); ++i) {
    double g = std::max(-kGradientClip, std::min(kGradientClip,
                                                 double(grad_[i])));
    adam_m_[i] = static_cast<float>(kAdamBeta1 * adam_m_[i] +
                                    (1.0 - kAdamBeta1) * g);
    adam_v_[i] = static_cast<float>(kAdamBeta2 * adam_v_[i] +
                                    (1.0 - kAdamBeta2) * g * g);
    const double m = adam_m_[i] / bias1;
    const double v = adam_v_[i] / bias2;
    params_[i] = static_cast<float>(
        double(params_[i]) -
        kLearningRate * m / (std::sqrt(v) + kAdamEpsilon));
  }
  batch_.clear();
  ++training_steps_;
}

}  // namespace tetopath
