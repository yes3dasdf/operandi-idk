// tetopath — render-camera form model (docs/design/25-render-camera.md).
//
// The camera is the scene's render camera, not a host viewport: every edit is
// a document channel write, and the live fingerprint restarts the render. The
// catalog is portable C++ so the CLI and the AppKit shell share one contract.
// A form range is a subset of the plan's accepted range; the plan stays the
// authority and fails loudly on a channel it cannot render.
#pragma once
#include <string>
#include <vector>

#include "tetopath/scene.h"
#include "tetopath/settings.h"  // KnobEdit

namespace tetopath {

enum class CameraKnobKind { kBool, kInt, kFloat, kPercent, kEnum, kVec3 };

struct CameraKnobDef {
  std::string channel;  // Camera channel name
  std::string label;    // our UI label
  std::string section;  // display grouping
  CameraKnobKind kind = CameraKnobKind::kFloat;
  double min = 0.0;
  double max = 1.0;
  double step = 0.01;
  std::vector<std::string> options;  // kEnum: canonical spellings
  bool read_only = false;
  Channel default_value;
  std::string help;
};

// Catalog in display order. Selector and reset are shell-level actions and are
// not part of this table.
const std::vector<CameraKnobDef>& camera_knob_defs();
const CameraKnobDef* find_camera_knob(const std::string& channel);

// A form bound to one scene. The selected camera is resolved per call:
// `KernelSettings.camera` empty means the first `Camera` item in document
// order (the pre-selector behavior); a non-empty value matches by name.
class CameraForm {
 public:
  explicit CameraForm(Scene* scene) : scene_(scene) {}

  bool bound() const { return camera() != nullptr; }
  const Item* kernel() const;
  const Item* camera() const;
  const std::vector<const Item*> cameras() const;
  // Current selector value ("" = first camera).
  std::string selector() const;

  bool linked(const std::string& channel) const;
  bool read(const CameraKnobDef& def, Channel* out) const;
  bool read(const std::string& channel, Channel* out) const;

  KnobEdit write(const std::string& channel, const Channel& value,
                 Channel* stored = nullptr);
  KnobEdit write_bool(const std::string& channel, bool value,
                      Channel* stored = nullptr);
  KnobEdit write_number(const std::string& channel, double value,
                        Channel* stored = nullptr);
  KnobEdit write_string(const std::string& channel, const std::string& value,
                        Channel* stored = nullptr);
  KnobEdit write_vec3(const std::string& channel, const Vec3& value,
                      Channel* stored = nullptr);

  // Writes `KernelSettings.camera`. An empty name means "first camera".
  KnobEdit select(const std::string& name, Channel* stored = nullptr);

  KnobEdit reset(const std::string& channel, Channel* stored = nullptr);
  int reset_all();

  // Derived display values, using the same rule as the plan.
  double vertical_fov(double aspect) const;
  double aperture_diameter_mm() const;

 private:
  Scene* scene_ = nullptr;
};

}  // namespace tetopath
