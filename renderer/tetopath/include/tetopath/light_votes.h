// tetopath — per-light importance votes (design/43 S1).
//
// The "AI light" half of neural lights is statistics, not a network: the path
// transport records the luminance it actually gathers per light, an exponential
// moving average turns those observations into per-light weights, and the
// sampling CDF is rebuilt from the weights. Nothing here is learned off-device
// and no vendor model is involved.
//
// This module is the portable core shared by the CPU oracle and the Metal
// transport (S1b). Observations are quantized `(light id, luminance)` pairs
// so the collected state is integer and order-independent. The CPU keeps exact
// per-light sums; the append-only ring is the bounded contract the Metal
// transport fills, and its overflow is counted rather than hidden. The host
// folds each batch's ring into the EMA and rebuilds the CDF between batches
// (S1b); an `ai` Metal render serializes its batches, so the fold never races
// a dispatch in flight.
//
// `light.sampling = uniform` (the default) never touches this state, so the
// historical power CDF and every existing image are unchanged.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "tetopath/light_table.h"

namespace tetopath {

// Below this count the flat-vote CDF is not worth a pass-boundary update and
// the two sampling modes must stay byte-identical (design/43 §4.4).
inline constexpr int kLightVoteMinLights = 16;

// Samples per pixel traced with the power CDF before the first vote update.
// Both transports use the same boundary so an `ai` CPU/GPU pair rebuilds the
// CDF at the same sample index and their images stay comparable.
inline constexpr int kLightVoteWarmupSpp = 4;

// Samples per pixel between later vote-CDF rebuilds while `light.ai_update`
// is on. Matches the Metal transport's per-pass cap for `ai` renders, so the
// two transports rebuild at the same sample indices by default.
inline constexpr int kLightVoteBatchSpp = 4;

// Bound the per-batch observation ring. The CPU keeps exact sums; the Metal
// transport (S1b) records ring overflow in stats rather than hiding it. The
// capacity covers a 96x72 multi-bounce pass with headroom.
inline constexpr uint32_t kLightVoteRingCapacity = 1u << 18;

// Luminance is quantized to 1/1024 units before entering the ring. The scale is
// a fixed contract shared with the Metal kernel so both transports feed the EMA
// the same integers.
inline constexpr double kLightVoteQuantScale = 1024.0;

struct LightVoteObservation {
  uint32_t light = 0;
  uint32_t qlum = 0;  // observed contribution luminance * kLightVoteQuantScale
};

struct LightVoteState {
  // EMA of the mean observed contribution luminance per light.
  std::vector<float> votes;
  // Normalized prefix sum rebuilt from `votes`; size == light count.
  std::vector<float> cdf;
  // Exact per-batch sums on the host, so a large CPU rendering never loses a
  // vote to ring pressure. `sum` holds quantized luminance, `count` the number
  // of accepted observations.
  std::vector<uint64_t> sum;
  std::vector<uint32_t> count;
  // Bounded append-only observations. The CPU path keeps exact sums above;
  // this ring is the portable contract the Metal transport (S1b) fills.
  std::vector<LightVoteObservation> ring;
  uint32_t cursor = 0;   // next free ring slot (also the observed count)
  uint32_t dropped = 0;  // ring appends refused because the ring was full
};

// Quantize one luminance observation. Non-finite or non-positive values vote
// zero (and are not appended): a dark sample carries no importance.
inline uint32_t light_vote_quantize(double luminance) {
  if (!(luminance > 0.0) || !std::isfinite(luminance)) return 0;
  const double q = std::round(luminance * kLightVoteQuantScale);
  if (q >= 4294967295.0) return 4294967295u;
  return uint32_t(q);
}

inline bool light_votes_enabled(int light_count) {
  return light_count >= kLightVoteMinLights;
}

// Allocate state for `light_count` lights. Votes start at zero: the first
// update turns the observations into the CDF, so the pre-update sampling keeps
// using the host power table.
inline void light_votes_reset(LightVoteState* state, size_t light_count) {
  if (!state) return;
  state->votes.assign(light_count, 0.0f);
  state->cdf.assign(light_count, 0.0f);
  state->sum.assign(light_count, 0);
  state->count.assign(light_count, 0);
  state->ring.clear();
  state->cursor = 0;
  state->dropped = 0;
}

// Append one observation. The return value reports whether the vote was
// counted; the bounded ring may refuse the append while the exact host sum
// still absorbs it.
inline bool light_vote_observe(LightVoteState* state, int light,
                               double luminance) {
  if (!state || light < 0 || size_t(light) >= state->votes.size()) return false;
  const uint32_t qlum = light_vote_quantize(luminance);
  if (qlum == 0) return false;  // dark sample: no vote, not a drop
  state->sum[size_t(light)] += qlum;
  ++state->count[size_t(light)];
  if (state->ring.size() < size_t(kLightVoteRingCapacity))
    state->ring.resize(size_t(kLightVoteRingCapacity));
  if (state->cursor >= kLightVoteRingCapacity) {
    ++state->dropped;
  } else {
    state->ring[size_t(state->cursor)] =
        LightVoteObservation{uint32_t(light), qlum};
    ++state->cursor;
  }
  return true;
}

// Fold the batch of observations into the EMA and rebuild the CDF. Returns
// false when there is nothing to update or every vote is dark; in that case
// the caller keeps the current (power) CDF. The batch sums are consumed on
// success.
inline bool light_votes_update(LightVoteState* state, float strength) {
  if (!state || state->votes.empty()) return false;

  const float s = std::min(1.0f, std::max(0.0f, strength));
  bool any = false;
  for (size_t i = 0; i < state->votes.size(); ++i) {
    if (state->count[i] == 0) continue;
    any = true;
    const double mean =
        double(state->sum[i]) / (double(state->count[i]) * kLightVoteQuantScale);
    const float observed = std::isfinite(mean) ? float(mean) : 0.0f;
    state->votes[i] = state->votes[i] * (1.0f - s) + observed * s;
  }
  if (!any) return false;

  double total = 0.0;
  for (float v : state->votes)
    if (v > 0.0f && std::isfinite(v)) total += double(v);
  if (!(total > 0.0)) return false;  // all-dark: keep the power CDF

  double acc = 0.0;
  for (size_t i = 0; i < state->votes.size(); ++i) {
    const float v = state->votes[i];
    if (v > 0.0f && std::isfinite(v)) acc += double(v);
    state->cdf[i] = float(acc / total);
  }
  if (!state->cdf.empty()) state->cdf.back() = 1.0f;

  std::fill(state->sum.begin(), state->sum.end(), 0);
  std::fill(state->count.begin(), state->count.end(), 0);
  state->cursor = 0;
  return true;
}

// Copy a rebuilt vote CDF onto the light table. A size mismatch is refused so
// a stale CDF can never be paired with a different light set.
inline bool light_votes_apply(const LightVoteState& state,
                              std::vector<LightTableEntry>* table) {
  if (!table || state.cdf.size() != table->size()) return false;
  for (size_t i = 0; i < table->size(); ++i)
    (*table)[i].cdf = state.cdf[i];
  return true;
}

}  // namespace tetopath
