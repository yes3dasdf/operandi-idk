// tetopath — F5 AOV-shaped denoise film channels (docs/design/37 §6).
#include "tetopath/denoise_film.h"

#include <cstdio>
#include <cstring>

namespace tetopath {

namespace {

DenoiseChannelRole role_for(const char* slot) {
  if (std::strcmp(slot, "beauty") == 0) return DenoiseChannelRole::kBeauty;
  if (std::strcmp(slot, "aov:normal") == 0 ||
      std::strcmp(slot, "aov:albedo") == 0) {
    return DenoiseChannelRole::kFeatureGuide;
  }
  return DenoiseChannelRole::kEdgeGuide;
}

}  // namespace

const DenoiseFilmChannel* DenoiseFilmPlan::find(const char* slot) const {
  if (!slot) return nullptr;
  for (int i = 0; i < count; ++i) {
    if (std::strcmp(channels[i].slot, slot) == 0) return &channels[i];
  }
  return nullptr;
}

int DenoiseFilmPlan::filtered_count() const {
  int filtered = 0;
  for (int i = 0; i < count; ++i) {
    if (channels[i].filtered) ++filtered;
  }
  return filtered;
}

int DenoiseFilmPlan::guide_count() const {
  int guides = 0;
  for (int i = 0; i < count; ++i) {
    if (channels[i].role != DenoiseChannelRole::kBeauty) ++guides;
  }
  return guides;
}

DenoiseFilmPlan compute_denoise_film_plan(const FilmLayout& layout) {
  DenoiseFilmPlan plan;
  plan.width = layout.width;
  plan.height = layout.height;
  const long long pixels =
      static_cast<long long>(layout.width) * static_cast<long long>(layout.height);
  if (pixels <= 0) return plan;

  for (const FilmSlot& slot : layout.slots) {
    if (!slot.present || slot.bytes == 0) continue;
    if (plan.count >= DenoiseFilmPlan::kMaxChannels) break;

    const long long floats =
        static_cast<long long>(slot.bytes / sizeof(float));
    const long long components = floats / pixels;
    if (components <= 0 || floats % pixels != 0) continue;

    DenoiseFilmChannel& channel = plan.channels[plan.count++];
    channel.slot = slot.name;
    channel.offset = plan.present_floats;
    channel.components = static_cast<int>(components);
    channel.role = role_for(slot.name);
    channel.filtered = channel.role == DenoiseChannelRole::kBeauty;
    plan.present_floats += floats;
  }
  return plan;
}

std::string summarize_denoise_film_plan(const DenoiseFilmPlan& plan) {
  std::string out;
  out.reserve(24 * std::size_t(plan.count));
  char buf[80];
  for (int i = 0; i < plan.count; ++i) {
    const DenoiseFilmChannel& channel = plan.channels[i];
    if (i) out += ' ';
    std::snprintf(buf, sizeof(buf), "%s@%lld:%d%s", channel.slot,
                  channel.offset, channel.components,
                  channel.filtered ? "f" : "");
    out += buf;
  }
  return out;
}

}  // namespace tetopath
