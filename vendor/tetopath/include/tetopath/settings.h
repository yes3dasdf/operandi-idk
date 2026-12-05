// tetopath — kernel-settings form model (Phase 5c).
//
// The reference shell ships panels/forms as external config, not code
// (docs/architecture/01 §1). tetopath keeps the layer split: this catalog is plain
// C++ (no AppKit), and the shell renders it with native controls. Edits write
// scene channels only; the live fingerprint pass turns them into a supervisor
// restart (docs/design/09-live-pass.md, 10-supervisor.md).
//
// A form range is a subset of the plan's accepted range, so every value the
// form can produce renders without a plan/post error. The plan remains the
// authority; the form never silently repairs a scene.
//
// Contract: docs/design/01-ui.md.
#pragma once
#include <string>
#include <vector>

#include "tetopath/scene.h"

namespace tetopath {

enum class KnobKind { kBool, kInt, kFloat, kPercent, kEnum };

struct KnobDef {
  std::string channel;  // KernelSettings channel name
  std::string label;    // our UI label (never a vendor label)
  std::string section;  // display grouping ("Transport", "Sampling", ...)
  KnobKind kind = KnobKind::kFloat;
  double min = 0.0;  // inclusive form range (a subset of the plan's rule)
  double max = 1.0;
  double step = 0.01;               // slider/stepper increment
  std::vector<std::string> options;  // kEnum: canonical spellings
  bool read_only = false;
  Channel default_value;  // documented default (design/05-kernel-post.md §1)
  std::string help;
};

enum class KnobEdit {
  kOk,              // accepted and stored
  kNoScene,         // no KernelSettings item to bind
  kUnknownChannel,  // not in the catalog
  kReadOnly,        // mode: the transport is not a user knob yet
  kLinked,          // linked-wins: the form does not fight the graph
  kLocked,          // the item is pinned by the lighting workspace
  kOutOfRange,      // enum spelling not in the catalog (numbers clamp)
};

// Catalog in display order. One table for the form and the gate.
const std::vector<KnobDef>& kernel_knob_defs();
const KnobDef* find_knob(const std::string& channel);

// Case-insensitive match against `options`; -1 when the spelling is unknown.
int knob_option_index(const KnobDef& def, const std::string& value);

// A form bound to one scene's first KernelSettings item. The binding is
// resolved per call, so the scene may be replaced between edits.
class KernelForm {
 public:
  explicit KernelForm(Scene* scene) : scene_(scene) {}

  bool bound() const { return item() != nullptr; }
  const Item* item() const;
  bool linked(const std::string& channel) const;

  // Linked-wins effective value, or the documented default when the channel
  // is absent. Enum reads prefer the canonical spelling. False with no item.
  bool read(const KnobDef& def, Channel* out) const;
  bool read(const std::string& channel, Channel* out) const;

  // Coerce to the knob's channel type and clamp numbers to [min, max]. Enum
  // spellings are matched ignoring case and stored canonically.
  KnobEdit write(const std::string& channel, const Channel& value,
                 Channel* stored = nullptr);
  KnobEdit write_bool(const std::string& channel, bool value,
                      Channel* stored = nullptr);
  KnobEdit write_number(const std::string& channel, double value,
                        Channel* stored = nullptr);
  KnobEdit write_string(const std::string& channel, const std::string& value,
                        Channel* stored = nullptr);

  // Documented default for one knob. `reset_all` skips read-only and linked
  // knobs and returns how many knobs it wrote.
  KnobEdit reset(const std::string& channel, Channel* stored = nullptr);
  int reset_all();

 private:
  Scene* scene_ = nullptr;
};

}  // namespace tetopath
