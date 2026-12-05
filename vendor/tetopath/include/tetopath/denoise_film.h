// tetopath — F5 AOV-shaped denoise film channels (docs/design/37 §6).
//
// The reference denoiser uploads the film per `DenoiseFilmParams::ChannelsOffset`:
// the filter consumes an ordered channel table rather than one opaque beauty
// image. This module is teto's portable version of that table. It maps the F1
// film layout (`docs/design/60`) onto the planes the display-stage denoiser
// reads, assigns each plane its fp32 offset in the packed film, and names the
// role the filter gives it:
//
//   beauty                  filtered output
//   aov:normal, aov:albedo  feature guides (OIDN `RT` + à-trous)
//   aov:depth, aov:material edge guides (à-trous only)
//
// R3's interval probe (`SupervisorConfig::denoise_min_samples` /
// `denoise_max_interval` / `denoise_once`, gated by `denoise_pacing_smoke`) is
// the "sequenced by interval" half; this table is the channel-offset half.
// `noise` is host-derived adaptive state, not a transport film slot, so it
// stays out of the table (the variance guide is documented in design/37 §8).
//
// This is a fixed-capacity value: no kernel binding and no transport
// allocation participate. The supervisor builds it from the generation's
// FilmLayout when it assigns guide planes.
#pragma once

#include <cstddef>
#include <string>

#include "tetopath/film_layout.h"

namespace tetopath {

enum class DenoiseChannelRole {
  kBeauty = 0,        // the only filtered plane in v1
  kFeatureGuide = 1,  // OIDN albedo/normal pair and à-trous edge signal
  kEdgeGuide = 2,     // à-trous-only edge signal
};

struct DenoiseFilmChannel {
  const char* slot = nullptr;  // FilmLayout slot name; never freed
  long long offset = 0;        // fp32 component offset in the packed film
  int components = 0;          // per-pixel fp32 components (1 or 3)
  DenoiseChannelRole role = DenoiseChannelRole::kEdgeGuide;
  bool filtered = false;
};

struct DenoiseFilmPlan {
  static constexpr int kMaxChannels = 8;
  int width = 0;
  int height = 0;
  int count = 0;
  long long present_floats = 0;  // sum of the table's components × pixels
  DenoiseFilmChannel channels[kMaxChannels];

  const DenoiseFilmChannel* find(const char* slot) const;
  int filtered_count() const;
  int guide_count() const;
};

// Walk `layout` in its fixed F1 order. Present slots become channels; declared-
// absent targets (deep family, cryptomatte, photon votes) are skipped. Beauty is
// the only filtered channel in v1; every AOV slot is a guide.
DenoiseFilmPlan compute_denoise_film_plan(const FilmLayout& layout);

// Compact report token: `slot@offset:components[f]` joined by spaces, in table
// order. Pinned verbatim by denoise_film_smoke.
std::string summarize_denoise_film_plan(const DenoiseFilmPlan& plan);

}  // namespace tetopath
