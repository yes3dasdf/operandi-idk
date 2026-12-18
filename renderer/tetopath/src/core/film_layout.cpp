// tetopath — F1 film-slot model implementation (docs/design/60).
#include "tetopath/film_layout.h"

#include "tetopath/aov.h"

#include <cstdlib>

namespace tetopath {

const FilmSlot* FilmLayout::find(const char* name) const {
  for (const FilmSlot& slot : slots) {
    if (std::string(slot.name) == name) return &slot;
  }
  return nullptr;
}

// Component counts per pixel must mirror what the transports actually fill
// (struct AovBuffers in tetopath/aov.h): beauty 3; normal/albedo 3;
// depth/material 1; all fp32. The R3 `noise` plane is host-derived from the
// adaptive state, so it is not a transport film slot and is not budgeted here.
// The P4 `motion` plane is likewise host-resolved from the depth plane, so it
// is excluded for the same reason. The PC7 `position` plane is also
// host-resolved from depth plus the camera basis and is excluded likewise.
// The TV1 `volumeDepth`/`density` masks are likewise host buffers filled by the
// CPU march, not Metal transport film slots; TV2 adds film slots when the
// kernel writes them. `compute_film_layout` drops those bits via kAovBitAll
// masking, so the design/60 slot table stays stable.
namespace {

size_t aov_bytes(int width, int height, unsigned mask, int bit, int comps) {
  if (!(mask & unsigned(bit))) return 0;
  return size_t(width) * size_t(height) * size_t(comps) * sizeof(float);
}

}  // namespace

FilmLayout compute_film_layout(int width, int height, unsigned aov_mask) {
  FilmLayout out;
  out.width = width;
  out.height = height;
  aov_mask &= kAovBitAll;

  auto push = [&](const char* name, size_t bytes, bool present) {
    out.slots.push_back(FilmSlot{name, bytes, present});
    if (present) out.present_bytes += bytes;
  };

  // Beauty: 3 fp32 per pixel, always present (the transport's implicit pass).
  push("beauty", size_t(width) * size_t(height) * 3 * sizeof(float),
       width > 0 && height > 0);

  // Named info slots (design/60 §1): present iff the mask selects them.
  push("aov:normal", aov_bytes(width, height, aov_mask, kAovBitNormal, 3),
       (aov_mask & kAovBitNormal) != 0);
  push("aov:depth", aov_bytes(width, height, aov_mask, kAovBitDepth, 1),
       (aov_mask & kAovBitDepth) != 0);
  push("aov:material", aov_bytes(width, height, aov_mask, kAovBitMaterial, 1),
       (aov_mask & kAovBitMaterial) != 0);
  push("aov:albedo", aov_bytes(width, height, aov_mask, kAovBitAlbedo, 3),
       (aov_mask & kAovBitAlbedo) != 0);

  // Declared-absent targets from the carved allocation contract
  // (external observation 10 §2). Photon votes live in the LT2 side ring today
  // (docs/design/58 §2), not in the film; F2 owns the flip.
  push("deep", 0, false);
  push("deep_bins", 0, false);
  push("deep_counts", 0, false);
  push("cryptomatte", 0, false);
  push("photonvote", 0, false);

  return out;
}

std::string summarize_film_layout(const FilmLayout& layout) {
  std::string out;
  out.reserve(96 + 16 * layout.slots.size());
  char buf[48];
  // Manual integer formatting keeps this allocation-light and C++11-safe.
  for (size_t i = 0; i < layout.slots.size(); ++i) {
    const FilmSlot& slot = layout.slots[i];
    if (i) out += ' ';
    out += slot.name;
    out += '=';
    std::snprintf(buf, sizeof(buf), "%zu", slot.bytes);
    out += buf;
  }
  return out;
}

}  // namespace tetopath
