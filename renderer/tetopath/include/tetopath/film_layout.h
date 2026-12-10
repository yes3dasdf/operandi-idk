// tetopath — F1 film-slot model (docs/design/60).
//
// One portable layout function returns the generation's named film targets in
// the carved allocation order (`beauty, deep, deepBins, deepCounts,
// cryptomatte, photonvote` — external observation 10 §2); teto's AOV passes are its
// named info slots. Slots that exist by name but stay empty (deep family,
// cryptomatte, photon votes) are the honesty surface design/60 §2 pins: F2
// and deep/cryptomatte work adopt these exact names. No kernel binding
// participates; the model allocates nothing.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace tetopath {

// One named film target for a generation. `bytes` is 0 for a declared-absent
// slot; `present` says whether the transport covers it today.
struct FilmSlot {
  const char* name;  // static name; never freed
  size_t bytes;      // fp32 components × pixels × sizeof(float)
  bool present;
};

struct FilmLayout {
  int width = 0;
  int height = 0;
  std::vector<FilmSlot> slots;  // fixed design/60 order
  size_t present_bytes = 0;     // sum over present slots

  const FilmSlot* find(const char* name) const;
};

// Canonical order (docs/design/60 §1). Named absent slots are in the list too,
// so a later slot flip is a documented budget change, not a new field.
FilmLayout compute_film_layout(int width, int height, unsigned aov_mask);

// Compact stats token string: space-separated `name=bytes` in the same order.
// Pinned verbatim by film_layout_smoke.
std::string summarize_film_layout(const FilmLayout& layout);

}  // namespace tetopath
