// tetopath — lighting lab: portable lighting model, catalog, presets, rigs,
// and lighting-only history (docs/design/27-lighting-lab.md).
//
// The document stays the single source of truth. Every helper here performs a
// normal scene edit (channels, items, links) and leaves the undo/redo policy
// and live restart to the caller: the AppKit shell records a lighting-only
// snapshot and the live fingerprint turns the channel write into a supervisor
// restart (docs/design/09-live-pass.md, 10-supervisor.md).
//
// Lighting items are the analytic lights plus the environment, groups, and
// shadow blockers. A preset or rig replaces exactly that set: geometry,
// materials, and the render camera are never touched.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "tetopath/plan.h"
#include "tetopath/scene.h"
#include "tetopath/settings.h"  // KnobEdit

namespace tetopath {

// ── Light types ────────────────────────────────────────────────────────────
enum class LightKind {
  kPoint = 0,
  kSpot = 1,
  kDirectional = 2,
  kArea = 3,
  kEmissive = 4,
  kSun = 5,
};

struct LightTypeInfo {
  std::string type;   // scene item type ("PointLight", ...)
  std::string label;  // UI/menu label
  LightKind kind = LightKind::kPoint;
  std::string help;
};

const std::vector<LightTypeInfo>& light_type_catalog();
const LightTypeInfo* find_light_type(const std::string& type);
bool is_light_type(const std::string& type);
// Lights plus LightGroup, LightBlocker and SkyLight. Presets/rigs/history own
// exactly this set.
bool is_lighting_item(const std::string& type);

unsigned light_kind_bit(LightKind kind);

// Document-order views. `scene_lights` returns only light items; the
// environment/group/blocker helpers are separate queries.
std::vector<Item*> scene_lights(Scene* scene);
std::vector<const Item*> scene_lights(const Scene& scene);
std::vector<Item*> scene_blockers(Scene* scene);
std::vector<Item*> scene_light_groups(Scene* scene);
Item* find_scene_light(Scene* scene, uint64_t id);
const Item* find_scene_light(const Scene& scene, uint64_t id);
// Any lighting item: light, environment, group, or blocker. Used by the
// explorer so helpers are selectable without becoming analytic lights.
Item* find_lighting_item(Scene* scene, uint64_t id);
const Item* find_lighting_item(const Scene& scene, uint64_t id);
Item* find_sky_light(Scene* scene);
const Item* find_sky_light(const Scene& scene);
Item* find_sun_light(Scene* scene);

// ── Create / duplicate / delete ────────────────────────────────────────────
// Every add creates a plan-valid set of defaults and a unique name. An empty
// `desired_name` uses the type label. Returns the new item or nullptr with
// `err` set; a failure leaves the document untouched.
Item* add_scene_light(Scene* scene, const std::string& type,
                      const std::string& desired_name, std::string* err);
Item* duplicate_scene_light(Scene* scene, uint64_t id, std::string* err);
bool delete_scene_light(Scene* scene, uint64_t id);
// Renames any lighting item (lights, groups, blockers, environment). The name
// must be non-empty and unique; false leaves the document untouched.
bool rename_lighting_item(Scene* scene, uint64_t id, const std::string& name,
                          std::string* err);

// A shadow-only flag / negative-fill card. `direction` is the card normal.
Item* add_light_blocker(Scene* scene, const std::string& desired_name,
                        const Vec3& center, const Vec3& direction,
                        double width, double height, double opacity,
                        std::string* err);
// A LightGroup item scales every member light (channel `group` = group name)
// by its intensity and enabled flag. Existing groups are returned by name.
Item* add_light_group(Scene* scene, const std::string& desired_name,
                      std::string* err);
// Environment and sun are singleton helpers; existing items are returned.
Item* ensure_sky_light(Scene* scene, std::string* err);
Item* ensure_sun_light(Scene* scene, std::string* err);

// ── Live workspace state ───────────────────────────────────────────────────
bool set_light_enabled(Scene* scene, uint64_t id, bool enabled);
bool set_light_solo(Scene* scene, uint64_t id, bool solo);
bool set_light_visible(Scene* scene, uint64_t id, bool visible);
bool set_light_locked(Scene* scene, uint64_t id, bool locked);
bool toggle_light_solo(Scene* scene, uint64_t id);
int set_all_lights_enabled(Scene* scene, bool enabled);
int clear_light_solo(Scene* scene);
int enabled_light_count(const Scene& scene);
int solo_light_count(const Scene& scene);

// Restores catalog defaults on every lighting item and the environment, while
// keeping the items themselves. Names/type/group membership survive; a rig is
// a scene edit, not a reset target.
int reset_scene_lighting(Scene* scene);
int reset_scene_environment(Scene* scene);

// ── Knob catalog / form ────────────────────────────────────────────────────
enum class LightKnobKind { kBool, kInt, kFloat, kPercent, kEnum, kVec3, kString };

struct LightKnobDef {
  std::string channel;
  std::string label;
  std::string section;
  LightKnobKind kind = LightKnobKind::kFloat;
  double min = 0.0;
  double max = 1.0;
  double step = 0.01;
  std::vector<std::string> options;  // kEnum (empty = free-form string)
  Channel default_value;
  std::string help;
  unsigned types = 0;   // bitmask of light_kind_bit(...); 0 = every type
  bool color = false;   // kVec3 stored as a color channel
};

const std::vector<LightKnobDef>& light_knob_defs();
const LightKnobDef* find_light_knob(const std::string& channel);
bool light_knob_applies(const LightKnobDef& def, const Item& item);

// Environment catalog (SkyLight channels). Kept separate because the
// environment is not a light in the transport: it is the sky/HDRI term.
const std::vector<LightKnobDef>& environment_knob_defs();
const LightKnobDef* find_environment_knob(const std::string& channel);

// Comma-separated object/collection lists used by `include`/`exclude`.
// `light_link_matches` is the same predicate the CPU transport applies;
// `toggle_light_link` adds/removes one token and returns the canonical list.
std::vector<std::string> split_light_link_list(const std::string& list);
bool light_link_matches(const std::string& list, const std::string& object,
                        const std::string& collection);
std::string toggle_light_link_token(const std::string& list,
                                    const std::string& token, bool present);

// Photographic role balance: sets every Fill/Rim light's intensity to the
// strongest Key light times the requested ratio (1.0 = equal). Exposure is
// folded in before the ratio, so lights with different EV still balance. The
// environment is untouched. Returns the number of lights written.
int apply_light_role_ratios(Scene* scene, double fill_ratio, double rim_ratio);

class LightForm {
 public:
  LightForm(Scene* scene, uint64_t id) : scene_(scene), id_(id) {}

  bool bound() const { return item() != nullptr; }
  const Item* item() const;
  uint64_t id() const { return id_; }
  const LightTypeInfo* type_info() const;

  bool linked(const std::string& channel) const;
  bool read(const LightKnobDef& def, Channel* out) const;
  bool read(const std::string& channel, Channel* out) const;

  KnobEdit write(const LightKnobDef& def, const Channel& value,
                 Channel* stored = nullptr);
  KnobEdit write_bool(const std::string& channel, bool value,
                      Channel* stored = nullptr);
  KnobEdit write_number(const std::string& channel, double value,
                        Channel* stored = nullptr);
  KnobEdit write_string(const std::string& channel, const std::string& value,
                        Channel* stored = nullptr);
  KnobEdit write_vec3(const std::string& channel, const Vec3& value,
                      Channel* stored = nullptr);
  KnobEdit reset(const std::string& channel, Channel* stored = nullptr);
  int reset_all();

 private:
  Scene* scene_ = nullptr;
  uint64_t id_ = 0;
};

// Writes one channel to every selected light, skipping types the knob does
// not apply to. Returns the number of lights written and the first failure in
// `first` (kOk when every applicable light accepted the value).
int write_light_channel(Scene* scene, const std::vector<uint64_t>& ids,
                        const std::string& channel, const Channel& value,
                        KnobEdit* first = nullptr);

class EnvironmentForm {
 public:
  explicit EnvironmentForm(Scene* scene) : scene_(scene) {}

  bool bound() const { return item() != nullptr; }
  const Item* item() const;

  bool linked(const std::string& channel) const;
  bool read(const LightKnobDef& def, Channel* out) const;
  bool read(const std::string& channel, Channel* out) const;

  KnobEdit write(const LightKnobDef& def, const Channel& value,
                 Channel* stored = nullptr);
  KnobEdit write_bool(const std::string& channel, bool value,
                      Channel* stored = nullptr);
  KnobEdit write_number(const std::string& channel, double value,
                        Channel* stored = nullptr);
  KnobEdit write_string(const std::string& channel, const std::string& value,
                        Channel* stored = nullptr);
  KnobEdit write_vec3(const std::string& channel, const Vec3& value,
                      Channel* stored = nullptr);
  // Sets the HDRI path and keeps the legacy sky path untouched when cleared.
  KnobEdit set_hdri(const std::string& path, Channel* stored = nullptr);
  KnobEdit reset(const std::string& channel, Channel* stored = nullptr);
  int reset_all();

 private:
  Scene* scene_ = nullptr;
};

// ── Presets ────────────────────────────────────────────────────────────────
struct LightPreset {
  std::string id;
  std::string name;
  std::string category;
  std::string description;
};

const std::vector<LightPreset>& light_presets();
const LightPreset* find_light_preset(const std::string& id);

// Replaces every lighting item with the preset's editable lights and
// environment. Geometry, materials, and the camera are untouched. The caller
// records the lighting snapshot for undo.
bool apply_light_preset(Scene* scene, const std::string& id, std::string* err);

// ── Rigs ───────────────────────────────────────────────────────────────────
struct LightRig {
  std::string name;
  std::string description;
  // A tetopath-scene JSON document containing only lighting items.
  std::string scene_text;
};

// Captures the current lighting subset. Fails when the scene has no lighting
// items, so an empty rig is never saved.
bool capture_light_rig(const Scene& scene, const std::string& name,
                       LightRig* out, std::string* err);
// Validates and instantiates a rig, replacing the current lighting subset.
// Links are remapped to fresh document ids; rig item names are preserved.
bool apply_light_rig(Scene* scene, const LightRig& rig, std::string* err);

// File form: {"format":"tetopath-light-rig","version":1,"name":...,
// "description":...,"scene":<tetopath-scene>}. `rig_parse_text` also accepts
// a bare tetopath-scene document for hand-authored imports.
std::string rig_dump_text(const LightRig& rig);
bool rig_parse_text(const std::string& text, LightRig* out, std::string* err);
bool save_light_rig(const LightRig& rig, const std::string& path,
                    std::string* err);
bool load_light_rig(const std::string& path, LightRig* out, std::string* err);

// Lighting-only subset copy. Used by history and rig capture; the result owns
// valid pointers and contains only lighting items plus links between them.
Scene capture_lighting_state(const Scene& scene);
// Replaces the document's lighting subset with `state`, keeping every
// non-lighting item. Ids are remapped only when they would collide.
bool restore_lighting_state(Scene* scene, const Scene& state, std::string* err);

// Snapshot undo/redo. Recording is explicit (call after an edit), so one
// slider release is one step. Snapshots cover lighting items only; camera,
// geometry, and material edits are never rewound by a lighting undo.
class LightingHistory {
 public:
  explicit LightingHistory(const Scene* scene = nullptr);
  void reset(const Scene& scene);
  // Returns true when the state differs from the current snapshot and was
  // appended (a redo branch is truncated).
  bool record(const Scene& scene);
  bool undo(Scene* scene);
  bool redo(Scene* scene);
  bool can_undo() const { return index_ > 0; }
  bool can_redo() const { return index_ + 1 < stack_.size(); }
  size_t undo_depth() const { return index_; }
  size_t redo_depth() const { return stack_.empty() ? 0 : stack_.size() - index_ - 1; }
  size_t limit() const { return limit_; }
  void set_limit(size_t limit);

 private:
  std::vector<Scene> stack_;
  size_t index_ = 0;
  size_t limit_ = 64;
};

// ── Diagnostics ────────────────────────────────────────────────────────────
struct LightingReport {
  int light_items = 0;
  int enabled = 0;
  int disabled = 0;
  int solo = 0;
  int point = 0;
  int spot = 0;
  int directional = 0;
  int area = 0;
  int emissive = 0;
  int sun = 0;
  int blockers = 0;
  int groups = 0;
  bool has_environment = false;
  bool has_hdri = false;
  bool environment_advanced = false;
  std::vector<std::string> warnings;
  std::vector<std::string> unsupported;
};

// `metal_backend` adds the 16-analytic-light and CPU-only-linking warnings the
// Metal device raises, so the UI can explain a fallback before it happens.
LightingReport inspect_lighting(const Scene& scene, bool metal_backend = false);
// Honest capability list: features this renderer does not implement, worded
// so the UI can show them as unsupported instead of faking a control.
const std::vector<std::string>& unsupported_lighting_features();

// Resolves the analytic-light count the Metal transport would flatten.
int analytic_light_count(const EnginePlan& plan);

}  // namespace tetopath
