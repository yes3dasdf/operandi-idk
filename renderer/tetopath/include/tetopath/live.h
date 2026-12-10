// tetopath — Phase 5 live pass: scene fingerprint, diff, and restart trigger.
//
// The reference shell fingerprints scene state on an idle visitor and restarts
// the engine when the fingerprint changes (docs/architecture/01 §2.3). tetopath
// keeps the idea and polls from the app's run-loop timer: fold the document,
// diff against the last fold, and hand a changed scene to the render
// supervisor for a restart.
//
// The fold includes *string* channels as well as numbers. That closes the
// observed string-channel gap in the reference fingerprint instead of copying
// it. Over-restarting on an ignored channel is safe; missing a change is not.
//
// Contract: docs/design/09-live-pass.md.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "tetopath/scene.h"

namespace tetopath {

// LM1 update categories (docs/design/59 §4.2). A bit means "this domain may
// have changed"; it is not a claim that a partial path ran. The supervisor
// reports the bits, and the adapter uses the post/output bits for LM2's safe
// fast paths. Every other bit still falls back to a full generation.
enum class LiveBit : uint32_t {
  kNone = 0,
  kGeometry = 1u << 0,    // topology, vertices, cage, displacement
  kPlacement = 1u << 1,   // object transform only
  kShading = 1u << 2,     // materials, shader graph, textures
  kCamera = 1u << 3,      // document camera
  kNavigation = 1u << 4,  // transient view camera
  kLight = 1u << 5,       // sun, lamps, environment
  kPost = 1u << 6,        // display/pin edits: exposure, display transform,
                          // dither, denoise layer (R4 non-restarting class)
  kSettings = 1u << 7,    // kernel settings that shape the transport
                          // (spp family, depth budgets, adaptive, giClamp)
                          // — restart by policy, film reset
  kOutput = 1u << 8,      // output files/passes; no image effect
  kResolution = 1u << 9,  // width/height/full-res switch
  kForce = 1u << 10,      // explicit full rebuild
};

constexpr LiveBit operator|(LiveBit a, LiveBit b) {
  return static_cast<LiveBit>(static_cast<uint32_t>(a) |
                              static_cast<uint32_t>(b));
}
constexpr LiveBit operator&(LiveBit a, LiveBit b) {
  return static_cast<LiveBit>(static_cast<uint32_t>(a) &
                              static_cast<uint32_t>(b));
}
inline LiveBit& operator|=(LiveBit& a, LiveBit b) {
  a = a | b;
  return a;
}
constexpr bool has_live_bit(LiveBit bits, LiveBit bit) {
  return (static_cast<uint32_t>(bits) & static_cast<uint32_t>(bit)) != 0;
}

// Residency verdicts (docs/design/59 §4.1). They are independent: a post-only
// edit keeps both the plan and the film, a camera edit keeps the plan and
// resets the film, and a geometry edit rebuilds the plan and resets the film.
enum class PlanScope : uint8_t {
  kNone = 0,     // no plan work (post-only, output-only, no-op)
  kCamera,       // camera uniform only
  kPlacement,    // instance transforms
  kShading,      // material/texture graph
  kLights,       // light records + CDF
  kGeometry,     // geometry + acceleration structure
  kResolution,   // extent/film/AOV storage
  kFull,         // whole plan
};

enum class FilmScope : uint8_t {
  kKeep = 0,  // retained radiance is still valid (post/output)
  kReset,     // transport inputs changed
  kContinue,  // same inputs, larger sample budget (LM4)
};

struct LiveExtent {
  int width = 0;   // 0 = unknown
  int height = 0;
};

// Inputs the classifier cannot see in the document fold: whether the job came
// from the camera-only path (and whether that was transient navigation), an
// explicit full-rebuild request, and the resolved render extents (the kernel
// resolution channel covers document-level extents, but host preview scaling
// is not part of the scene).
struct LiveOptions {
  bool camera_only = false;
  bool navigation = false;
  bool force = false;
  LiveExtent before_extent;
  LiveExtent after_extent;
};

// Deterministic classifier output. `full_reason` is a static string and is
// non-null exactly when `plan == PlanScope::kFull`. `partial_eligible` is true
// only for the domains whose partial path has a measured full-rebuild parity
// gate. LM3 proves shading and lights; placement and geometry stay false until
// LM5.
struct LiveDecision {
  LiveBit bits = LiveBit::kNone;
  PlanScope plan = PlanScope::kNone;
  FilmScope film = FilmScope::kKeep;
  const char* full_reason = nullptr;
  bool partial_eligible = false;
};

// One item's fold. `type` is carried so a UI caller can label a changed item
// without re-reading the scene; it is part of the hash as well.
struct ItemFingerprint {
  uint64_t id = 0;
  uint64_t hash = 0;
  std::string type;
};

// Fold of the whole document. Item order is part of the hash because the
// scene's `find_first` queries depend on it.
//
// LM1 domain folds (docs/design/59 §4.2) partition the same item/channel
// bytes into plan categories. They are change keys, not a second document:
// `hash` remains the combined key and keeps its historical value. A channel
// the classifier does not recognize is folded into `unknown_hash`, which
// classifies to `kForce` rather than guessing.
struct SceneFingerprint {
  uint64_t hash = 0;
  uint64_t version_hash = 0;
  uint64_t links_hash = 0;
  uint64_t outputs_hash = 0;
  uint64_t geometry_hash = 0;
  uint64_t placement_hash = 0;
  uint64_t shading_hash = 0;
  uint64_t lights_hash = 0;
  uint64_t camera_hash = 0;
  uint64_t settings_hash = 0;
  uint64_t post_hash = 0;
  uint64_t resolution_hash = 0;
  uint64_t unknown_hash = 0;
  std::vector<ItemFingerprint> items;
};

// Deterministic FNV-1a fold of one item: id, type, name, and every channel
// (name, type, and the value of its active field). Floats are folded as their
// exact IEEE-754 bits, so even a one-ulp edit is a change.
uint64_t fingerprint_item(const Item& item);

// Fold of version, items (in document order), links, and outputs.
SceneFingerprint fingerprint_scene(const Scene& scene);

// Classify the difference between two fingerprints. The combined hash is not
// consulted for the category decision; it is only the final safety net: if the
// document changed but no domain did, the decision is `kForce`.
LiveDecision classify_live_update(const SceneFingerprint& before,
                                  const SceneFingerprint& after,
                                  const LiveOptions& options = LiveOptions{});

// Stable names for status and tests.
const char* live_bit_name(LiveBit bit);
std::string live_bits_name(LiveBit bits);  // "geometry|placement", "none"
const char* plan_scope_name(PlanScope scope);
const char* film_scope_name(FilmScope scope);

// Human-readable, deterministic description of what changed. Empty when the
// fingerprints are equal.
struct LiveDiff {
  bool changed = false;
  bool version_changed = false;
  bool items_reordered = false;
  bool links_changed = false;
  bool outputs_changed = false;
  std::vector<uint64_t> added;     // ids, document order of the new scene
  std::vector<uint64_t> removed;   // ids, document order of the old scene
  std::vector<uint64_t> modified;  // ids, document order of the old scene

  // LM1 additive classification. `decision` uses empty LiveOptions (no host
  // extents, no camera-only hint); callers that need the full policy call
  // `classify_live_update` with their options.
  LiveBit bits = LiveBit::kNone;
  LiveDecision decision;

  std::string summary() const;  // "", "item#2", "+item#7, links", ...
};

LiveDiff diff_fingerprint(const SceneFingerprint& before,
                          const SceneFingerprint& after);

// Poll-time helper with the previous fingerprint as baseline. The first poll
// after construction/reset primes the baseline and reports no change.
class LiveWatch {
 public:
  LiveWatch() = default;
  explicit LiveWatch(const Scene& scene) { reset(scene); }

  void reset(const Scene& scene) {
    last_ = fingerprint_scene(scene);
    primed_ = true;
  }

  // Returns the diff since the previous poll and advances the baseline only
  // when something changed.
  LiveDiff poll(const Scene& scene);

  const SceneFingerprint& last() const { return last_; }

 private:
  SceneFingerprint last_;
  bool primed_ = false;
};

}  // namespace tetopath
