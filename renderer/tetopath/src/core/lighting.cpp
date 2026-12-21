// tetopath — lighting lab model. See docs/design/27-lighting-lab.md.
#include "tetopath/lighting.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <utility>

#include "tetopath/json.h"

namespace tetopath {

namespace {

Channel cbool(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}

Channel cint(long long v) {
  Channel c;
  c.type = Channel::kInt;
  c.i = v;
  return c;
}

Channel cfloat(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

Channel cpercent(double v) {
  Channel c;
  c.type = Channel::kPercent;
  c.f = v;
  return c;
}

Channel cstring(std::string v) {
  Channel c;
  c.type = Channel::kString;
  c.s = std::move(v);
  return c;
}

Channel cvec3(Vec3 v) {
  Channel c;
  c.type = Channel::kVec3;
  c.v = v;
  return c;
}

Channel ccolor(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}

std::string trimmed_copy(const std::string& s) {
  size_t begin = 0, end = s.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(s[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
  return s.substr(begin, end - begin);
}

std::string lower_trim(const std::string& s) {
  size_t begin = 0, end = s.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(s[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
  std::string out;
  out.reserve(end - begin);
  for (size_t i = begin; i < end; ++i)
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(s[i]))));
  return out;
}

bool same_name(const std::string& a, const std::string& b) {
  return lower_trim(a) == lower_trim(b);
}

std::vector<std::string> split_link_names(const std::string& text) {
  std::vector<std::string> out;
  size_t begin = 0;
  while (begin <= text.size()) {
    size_t end = text.find(',', begin);
    if (end == std::string::npos) end = text.size();
    size_t a = begin, b = end;
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    if (b > a) out.push_back(text.substr(a, b - a));
    if (end == text.size()) break;
    begin = end + 1;
  }
  return out;
}

std::string unique_name(const Scene& scene, const std::string& base) {
  std::string stem = base.empty() ? "Light" : base;
  auto taken = [&](const std::string& candidate) {
    for (const Item& it : scene.items)
      if (same_name(it.name, candidate)) return true;
    return false;
  };
  if (!taken(stem)) return stem;
  for (int i = 2; i < 100000; ++i) {
    const std::string candidate = stem + " " + std::to_string(i);
    if (!taken(candidate)) return candidate;
  }
  return stem + " " + std::to_string(scene.items.size() + 1);
}

uint64_t next_item_id(const Scene& scene) {
  uint64_t next = 1;
  for (const Item& item : scene.items) next = std::max(next, item.id + 1);
  return next;
}

void set_channel(Item* item, const std::string& name, Channel value) {
  item->channel(name) = std::move(value);
}

LightKind kind_of(const std::string& type) {
  if (type == "SpotLight") return LightKind::kSpot;
  if (type == "DirectionalLight") return LightKind::kDirectional;
  if (type == "AreaLight") return LightKind::kArea;
  if (type == "EmissiveObject") return LightKind::kEmissive;
  if (type == "SunLight") return LightKind::kSun;
  return LightKind::kPoint;
}

bool is_color_channel(const std::string& channel) {
  return channel == "color" || channel == "tint" || channel == "skyColor" ||
         channel == "groundColor" || channel == "horizonColor" ||
         channel == "backgroundColor";
}

LightKnobDef make_knob(const char* channel, const char* label,
                       const char* section, LightKnobKind kind,
                       unsigned types) {
  LightKnobDef d;
  d.channel = channel;
  d.label = label;
  d.section = section;
  d.kind = kind;
  d.types = types;
  d.color = is_color_channel(channel);
  return d;
}

constexpr unsigned kAllTypes = 0;
const unsigned kPoint = light_kind_bit(LightKind::kPoint);
const unsigned kSpot = light_kind_bit(LightKind::kSpot);
const unsigned kDirectional = light_kind_bit(LightKind::kDirectional);
const unsigned kArea = light_kind_bit(LightKind::kArea);
const unsigned kEmissive = light_kind_bit(LightKind::kEmissive);
const unsigned kSun = light_kind_bit(LightKind::kSun);

std::vector<LightKnobDef> build_light_catalog() {
  std::vector<LightKnobDef> v;
  auto add = [&](const char* channel, const char* label, const char* section,
                 LightKnobKind kind, unsigned types) -> LightKnobDef& {
    v.push_back(make_knob(channel, label, section, kind, types));
    return v.back();
  };
  auto number = [](LightKnobDef& d, double min, double max, double step,
                   Channel def) {
    d.min = min;
    d.max = max;
    d.step = step;
    d.default_value = std::move(def);
  };

  LightKnobDef& position =
      add("position", "Position", "Transform", LightKnobKind::kVec3,
          kPoint | kSpot | kArea | kEmissive);
  number(position, -10000.0, 10000.0, 0.1, cvec3({0.0, 2.0, 3.0}));
  position.help = "World-space emitter position (metres).";

  LightKnobDef& direction =
      add("direction", "Direction", "Transform", LightKnobKind::kVec3,
          kSpot | kDirectional | kArea | kEmissive | kSun);
  number(direction, -1.0, 1.0, 0.05, cvec3({0.0, -1.0, 0.0}));
  direction.help =
      "Travel direction. The renderer normalizes it; a degenerate vector is a "
      "plan error rather than a silent fallback.";

  LightKnobDef& parent =
      add("parent", "Parent", "Transform", LightKnobKind::kString,
          kPoint | kSpot | kDirectional | kArea | kEmissive);
  parent.default_value = cstring("");
  parent.help =
      "Optional object or camera-rig name. The light transform rides the "
      "parent's matrix without editing either item.";

  LightKnobDef& color =
      add("color", "Color", "Emission", LightKnobKind::kVec3, kAllTypes);
  number(color, 0.0, 100.0, 0.01, ccolor({1.0, 1.0, 1.0}));
  color.help = "Linear RGB filter multiplied with the intensity.";

  LightKnobDef& temperature =
      add("temperature", "Kelvin", "Emission", LightKnobKind::kFloat, kAllTypes);
  number(temperature, 0.0, 40000.0, 50.0, cfloat(0.0));
  temperature.help =
      "Black-body tint in kelvin; 0 leaves the authored color untouched.";

  LightKnobDef& intensity =
      add("intensity", "Intensity", "Emission", LightKnobKind::kFloat, kAllTypes);
  number(intensity, 0.0, 1000.0, 0.05, cfloat(1.0));
  intensity.help = "Light intensity before exposure and group scaling.";

  LightKnobDef& exposure =
      add("exposure", "Exposure", "Emission", LightKnobKind::kFloat, kAllTypes);
  number(exposure, -20.0, 20.0, 0.1, cfloat(0.0));
  exposure.help = "EV applied as 2^exposure on top of the intensity.";

  LightKnobDef& radius =
      add("radius", "Source radius", "Shape", LightKnobKind::kFloat, kPoint | kSpot);
  number(radius, 0.001, 10.0, 0.005, cfloat(0.05));
  radius.help = "Visible point/spot source radius in metres.";

  LightKnobDef& size_x =
      add("sizeX", "Width", "Shape", LightKnobKind::kFloat, kArea | kEmissive);
  number(size_x, 0.01, 1000.0, 0.05, cfloat(2.0));
  size_x.help = "Area emitter width in metres.";

  LightKnobDef& size_y =
      add("sizeY", "Height", "Shape", LightKnobKind::kFloat, kArea | kEmissive);
  number(size_y, 0.01, 1000.0, 0.05, cfloat(2.0));
  size_y.help = "Area emitter height in metres.";

  LightKnobDef& cone =
      add("coneAngle", "Cone angle", "Shape", LightKnobKind::kFloat, kSpot);
  number(cone, 1.0, 179.0, 1.0, cfloat(45.0));
  cone.help = "Outer half-angle in degrees.";

  LightKnobDef& penumbra =
      add("penumbra", "Penumbra", "Shape", LightKnobKind::kPercent, kSpot);
  number(penumbra, 0.0, 1.0, 0.01, cpercent(0.2));
  penumbra.help = "0 = hard cone edge, 1 = fully soft falloff.";

  LightKnobDef& range =
      add("range", "Range", "Shape", LightKnobKind::kFloat, kPoint | kSpot | kArea | kEmissive);
  number(range, 0.0, 10000.0, 0.1, cfloat(0.0));
  range.help = "0 = inverse-square only; otherwise a finite attenuation radius.";

  LightKnobDef& two_sided =
      add("twoSided", "Two-sided", "Shape", LightKnobKind::kBool, kArea | kEmissive);
  two_sided.default_value = cbool(false);
  two_sided.help = "Emit from both faces of the rectangle.";

  LightKnobDef& shadows =
      add("shadows", "Shadows", "Shadows", LightKnobKind::kBool, kAllTypes);
  shadows.default_value = cbool(true);

  LightKnobDef& samples =
      add("shadowSamples", "Shadow samples", "Shadows", LightKnobKind::kInt, kAllTypes);
  number(samples, 1.0, 16.0, 1.0, cint(1));
  samples.help =
      "Soft-shadow rays per hit for area emitters (1..16). This is a ray-traced "
      "control; there is no shadow map.";

  LightKnobDef& softness =
      add("shadowSoftness", "Softness", "Shadows", LightKnobKind::kPercent, kAllTypes);
  number(softness, 0.0, 1.0, 0.01, cpercent(0.0));
  softness.help = "Angular/position jitter of the shadow ray.";

  LightKnobDef& bias =
      add("shadowBias", "Bias (m)", "Shadows", LightKnobKind::kFloat, kAllTypes);
  number(bias, 0.0, 1.0, 0.0005, cfloat(0.0));
  bias.help = "Normal offset added before the shadow ray (metres).";

  LightKnobDef& diffuse =
      add("diffuse", "Diffuse", "Contribution", LightKnobKind::kPercent, kAllTypes);
  number(diffuse, 0.0, 1.0, 0.01, cpercent(1.0));
  diffuse.help = "Alpha on the diffuse lobe of this light.";

  LightKnobDef& specular =
      add("specular", "Specular", "Contribution", LightKnobKind::kPercent, kAllTypes);
  number(specular, 0.0, 1.0, 0.01, cpercent(1.0));
  specular.help = "Alpha on the specular lobe of this light.";

  LightKnobDef& visible =
      add("visible", "Visible to camera", "Contribution", LightKnobKind::kBool, kAllTypes);
  visible.default_value = cbool(true);

  LightKnobDef& bounce =
      add("bounceCard", "Bounce card", "Contribution", LightKnobKind::kBool,
          kArea | kEmissive);
  bounce.default_value = cbool(false);
  bounce.help = "Marks a helper card; it still emits unless disabled.";

  LightKnobDef& role =
      add("role", "Role", "Linking", LightKnobKind::kEnum, kAllTypes);
  role.options = {"Key", "Fill", "Rim", "Practical", "Other", "Sun"};
  role.default_value = cstring("Other");

  LightKnobDef& group =
      add("group", "Light group", "Linking", LightKnobKind::kString, kAllTypes);
  group.default_value = cstring("");
  group.help = "Matches a LightGroup item name; its intensity/enabled scale this light.";

  LightKnobDef& include =
      add("include", "Include", "Linking", LightKnobKind::kString, kAllTypes);
  include.default_value = cstring("");
  include.help =
      "Comma list of object/collection names. Empty = every object. CPU only; "
      "Metal falls back to CPU.";

  LightKnobDef& exclude =
      add("exclude", "Exclude", "Linking", LightKnobKind::kString, kAllTypes);
  exclude.default_value = cstring("");
  exclude.help = "Comma list of object/collection names (wins over include).";

  LightKnobDef& enabled =
      add("enabled", "Enabled", "Workspace", LightKnobKind::kBool, kAllTypes);
  enabled.default_value = cbool(true);
  enabled.help = "Turns transport contribution on or off without losing settings.";

  LightKnobDef& locked =
      add("locked", "Lock properties", "Workspace", LightKnobKind::kBool,
          kAllTypes);
  locked.default_value = cbool(false);
  locked.help =
      "Freezes this light's channels while other lights and objects stay "
      "editable. Only the lock itself can still be written.";

  return v;
}

std::vector<LightKnobDef> build_environment_catalog() {
  std::vector<LightKnobDef> v;
  auto add = [&](const char* channel, const char* label, const char* section,
                 LightKnobKind kind) -> LightKnobDef& {
    v.push_back(make_knob(channel, label, section, kind, kAllTypes));
    return v.back();
  };
  auto number = [](LightKnobDef& d, double min, double max, double step,
                   Channel def) {
    d.min = min;
    d.max = max;
    d.step = step;
    d.default_value = std::move(def);
  };

  LightKnobDef& intensity =
      add("intensity", "Sky intensity", "Environment", LightKnobKind::kFloat);
  number(intensity, 0.0, 100.0, 0.05, cfloat(1.0));

  LightKnobDef& sky =
      add("skyColor", "Sky color", "Environment", LightKnobKind::kVec3);
  number(sky, 0.0, 100.0, 0.01, ccolor({0.2, 0.3, 0.5}));

  LightKnobDef& ground =
      add("groundColor", "Ground color", "Environment", LightKnobKind::kVec3);
  number(ground, 0.0, 100.0, 0.01, ccolor({0.02, 0.02, 0.02}));

  LightKnobDef& horizon =
      add("horizonColor", "Horizon color", "Environment", LightKnobKind::kVec3);
  number(horizon, 0.0, 100.0, 0.01, ccolor({0.2, 0.3, 0.5}));
  horizon.help =
      "Authored horizon tint. Removing the channel restores the legacy "
      "two-lobe sky exactly.";

  LightKnobDef& tint =
      add("tint", "Tint", "Environment", LightKnobKind::kVec3);
  number(tint, 0.0, 100.0, 0.01, ccolor({1.0, 1.0, 1.0}));
  tint.help = "Multiplies the HDRI/sky radiance without moving the background.";

  LightKnobDef& rotation =
      add("rotation", "Rotation", "HDRI", LightKnobKind::kFloat);
  number(rotation, -360.0, 360.0, 1.0, cfloat(0.0));
  rotation.help = "Equirect longitude rotation in degrees.";

  LightKnobDef& hdri =
      add("environment", "HDRI path", "HDRI", LightKnobKind::kString);
  hdri.default_value = cstring("");
  hdri.help =
      "Radiance .hdr file, resolved relative to the document. Empty = procedural sky.";

  LightKnobDef& procedural =
      add("proceduralSky", "Procedural sky", "HDRI", LightKnobKind::kBool);
  procedural.default_value = cbool(false);

  LightKnobDef& background =
      add("backgroundVisible", "Show background", "Background", LightKnobKind::kBool);
  background.default_value = cbool(true);

  LightKnobDef& bg_intensity =
      add("backgroundIntensity", "Background intensity", "Background",
          LightKnobKind::kFloat);
  number(bg_intensity, 0.0, 100.0, 0.05, cfloat(1.0));

  LightKnobDef& bg_color =
      add("backgroundColor", "Background color", "Background", LightKnobKind::kVec3);
  number(bg_color, 0.0, 100.0, 0.01, ccolor({0.0, 0.0, 0.0}));

  LightKnobDef& sun_size =
      add("sunSize", "Sun size", "Environment", LightKnobKind::kFloat);
  number(sun_size, 0.01, 30.0, 0.05, cfloat(0.5));
  sun_size.help = "Display metadata reserved for the sun disc; the sun is a light item.";

  return v;
}

template <typename Defs>
const typename Defs::value_type* find_def(const Defs& defs,
                                          const std::string& channel) {
  for (const auto& def : defs)
    if (def.channel == channel) return &def;
  return nullptr;
}

bool resolve_read(const Scene& scene, const Item& item, const LightKnobDef& def,
                  Channel* out) {
  const bool linked = scene.link_into({item.id, def.channel}) != nullptr;
  const Channel* stored = item.find(def.channel);
  if (!stored && !linked) {
    if (out) *out = def.default_value;
    return true;
  }
  Channel value;
  switch (def.kind) {
    case LightKnobKind::kBool:
      value.type = Channel::kBool;
      value.b = scene.eval_bool(item, def.channel,
                                def.default_value.type == Channel::kBool
                                    ? def.default_value.b
                                    : false);
      break;
    case LightKnobKind::kInt:
      value.type = Channel::kInt;
      value.i = scene.eval_int(item, def.channel,
                               def.default_value.type == Channel::kInt
                                   ? def.default_value.i
                                   : 0);
      break;
    case LightKnobKind::kFloat:
    case LightKnobKind::kPercent:
      value.type = def.kind == LightKnobKind::kPercent ? Channel::kPercent
                                                       : Channel::kFloat;
      value.f = scene.eval_float(item, def.channel,
                                 def.default_value.type == Channel::kFloat ||
                                         def.default_value.type == Channel::kPercent
                                     ? def.default_value.f
                                     : 0.0);
      break;
    case LightKnobKind::kEnum:
    case LightKnobKind::kString:
      value.type = Channel::kString;
      value.s = scene.eval_string(item, def.channel, def.default_value.s);
      break;
    case LightKnobKind::kVec3:
      value.type = def.color ? Channel::kColor : Channel::kVec3;
      value.v = scene.eval_vec3(item, def.channel, def.default_value.v);
      break;
  }
  if (out) *out = value;
  return true;
}

double raw_number(const Channel& c) {
  if (c.type == Channel::kInt) return double(c.i);
  if (c.type == Channel::kFloat || c.type == Channel::kPercent) return c.f;
  if (c.type == Channel::kBool) return c.b ? 1.0 : 0.0;
  return 0.0;
}

std::string raw_string(const Channel& c) {
  if (c.type == Channel::kString) return c.s;
  return {};
}

Vec3 raw_vec3(const Channel& c) {
  if (c.type == Channel::kColor || c.type == Channel::kVec3) return c.v;
  return {};
}

KnobEdit write_def(Item* item, const LightKnobDef& def, const Channel& value,
                   Channel* stored) {
  if (!item) return KnobEdit::kNoScene;
  switch (def.kind) {
    case LightKnobKind::kBool: {
      if (value.type != Channel::kBool) return KnobEdit::kOutOfRange;
      *(&item->channel(def.channel)) = cbool(value.b);
      if (stored) *stored = cbool(value.b);
      return KnobEdit::kOk;
    }
    case LightKnobKind::kInt: {
      const double v = std::min(def.max, std::max(def.min, raw_number(value)));
      const long long iv = static_cast<long long>(std::llround(v));
      *(&item->channel(def.channel)) = cint(iv);
      if (stored) *stored = cint(iv);
      return KnobEdit::kOk;
    }
    case LightKnobKind::kFloat:
    case LightKnobKind::kPercent: {
      const double v = std::min(def.max, std::max(def.min, raw_number(value)));
      Channel c = def.kind == LightKnobKind::kPercent ? cpercent(v) : cfloat(v);
      *(&item->channel(def.channel)) = c;
      if (stored) *stored = c;
      return KnobEdit::kOk;
    }
    case LightKnobKind::kEnum:
    case LightKnobKind::kString: {
      std::string s = raw_string(value);
      if (def.kind == LightKnobKind::kEnum && !def.options.empty()) {
        int found = -1;
        for (size_t i = 0; i < def.options.size(); ++i)
          if (same_name(def.options[i], s)) { found = int(i); break; }
        if (found < 0) return KnobEdit::kOutOfRange;
        s = def.options[size_t(found)];
      }
      Channel c = cstring(s);
      *(&item->channel(def.channel)) = c;
      if (stored) *stored = c;
      return KnobEdit::kOk;
    }
    case LightKnobKind::kVec3: {
      Vec3 v = raw_vec3(value);
      v.x = std::min(def.max, std::max(def.min, v.x));
      v.y = std::min(def.max, std::max(def.min, v.y));
      v.z = std::min(def.max, std::max(def.min, v.z));
      Channel c = def.color ? ccolor(v) : cvec3(v);
      *(&item->channel(def.channel)) = c;
      if (stored) *stored = c;
      return KnobEdit::kOk;
    }
  }
  return KnobEdit::kOutOfRange;
}

void remove_links_for(Scene* scene, uint64_t id) {
  scene->links.erase(
      std::remove_if(scene->links.begin(), scene->links.end(),
                     [id](const Link& l) { return l.from.id == id || l.to.id == id; }),
      scene->links.end());
}

void remove_lighting_items(Scene* scene) {
  std::set<uint64_t> removed;
  for (const Item& item : scene->items)
    if (is_lighting_item(item.type)) removed.insert(item.id);
  if (removed.empty()) return;
  scene->items.erase(
      std::remove_if(scene->items.begin(), scene->items.end(),
                     [&removed](const Item& item) { return removed.count(item.id) > 0; }),
      scene->items.end());
  scene->links.erase(
      std::remove_if(scene->links.begin(), scene->links.end(),
                     [&removed](const Link& l) {
                       return removed.count(l.from.id) > 0 ||
                              removed.count(l.to.id) > 0;
                     }),
      scene->links.end());
  scene->rebuild_index();
}

void add_common_light_channels(Item* item, LightKind kind) {
  set_channel(item, "enabled", cbool(true));
  set_channel(item, "solo", cbool(false));
  set_channel(item, "locked", cbool(false));
  set_channel(item, "visible", cbool(true));
  set_channel(item, "shadows", cbool(true));
  set_channel(item, "shadowSamples",
              cint(kind == LightKind::kArea || kind == LightKind::kEmissive ? 4 : 1));
  set_channel(item, "shadowSoftness", cpercent(0.0));
  set_channel(item, "shadowBias", cfloat(0.0));
  set_channel(item, "diffuse", cpercent(1.0));
  set_channel(item, "specular", cpercent(1.0));
  set_channel(item, "color", ccolor({1.0, 1.0, 1.0}));
  set_channel(item, "temperature", cfloat(0.0));
  set_channel(item, "intensity", cfloat(
      kind == LightKind::kSpot ? 8.0
      : kind == LightKind::kDirectional ? 2.0
      : kind == LightKind::kArea ? 5.0
      : kind == LightKind::kEmissive ? 3.0
      : kind == LightKind::kSun ? 3.0
      : 5.0));
  set_channel(item, "exposure", cfloat(0.0));
  set_channel(item, "role", cstring(kind == LightKind::kSun ? "Sun" : "Other"));
  set_channel(item, "group", cstring(""));
  set_channel(item, "include", cstring(""));
  set_channel(item, "exclude", cstring(""));
  set_channel(item, "bounceCard", cbool(false));
  set_channel(item, "twoSided", cbool(false));
  set_channel(item, "radius", cfloat(0.05));
  set_channel(item, "coneAngle", cfloat(45.0));
  set_channel(item, "penumbra", cpercent(0.2));
  set_channel(item, "range", cfloat(0.0));

  switch (kind) {
    case LightKind::kPoint:
      set_channel(item, "position", cvec3({0.0, 2.0, 3.0}));
      set_channel(item, "direction", cvec3({0.0, 0.0, -1.0}));
      break;
    case LightKind::kSpot:
      set_channel(item, "position", cvec3({0.0, 3.0, 3.0}));
      set_channel(item, "direction", cvec3({0.0, -1.0, -1.0}));
      break;
    case LightKind::kDirectional:
      set_channel(item, "position", cvec3({0.0, 3.0, 0.0}));
      set_channel(item, "direction", cvec3({0.0, -1.0, 0.0}));
      break;
    case LightKind::kArea:
      set_channel(item, "position", cvec3({-2.0, 2.0, 3.0}));
      set_channel(item, "direction", cvec3({2.0, -2.0, -3.0}));
      set_channel(item, "sizeX", cfloat(2.0));
      set_channel(item, "sizeY", cfloat(2.0));
      break;
    case LightKind::kEmissive:
      set_channel(item, "position", cvec3({0.0, 1.0, -2.0}));
      set_channel(item, "direction", cvec3({0.0, 0.0, 1.0}));
      set_channel(item, "sizeX", cfloat(1.0));
      set_channel(item, "sizeY", cfloat(1.0));
      set_channel(item, "twoSided", cbool(true));
      break;
    case LightKind::kSun:
      set_channel(item, "direction", cvec3({0.0, -1.0, 0.0}));
      break;
  }
}

void add_sun_channels(Item* item) {
  add_common_light_channels(item, LightKind::kSun);
}

void add_sky_defaults(Item* item) {
  set_channel(item, "skyColor", ccolor({0.2, 0.3, 0.5}));
  set_channel(item, "groundColor", ccolor({0.02, 0.02, 0.02}));
  set_channel(item, "intensity", cfloat(1.0));
  set_channel(item, "tint", ccolor({1.0, 1.0, 1.0}));
  set_channel(item, "rotation", cfloat(0.0));
  set_channel(item, "backgroundVisible", cbool(true));
  set_channel(item, "backgroundIntensity", cfloat(1.0));
  set_channel(item, "backgroundColor", ccolor({0.0, 0.0, 0.0}));
  set_channel(item, "proceduralSky", cbool(false));
  set_channel(item, "environment", cstring(""));
  set_channel(item, "sunSize", cfloat(0.5));
}

Item* add_item(Scene* scene, const std::string& type, const std::string& name) {
  Item& item = scene->add(next_item_id(*scene), type, unique_name(*scene, name));
  scene->rebuild_index();
  return &item;
}

void set_vec(Item* item, const char* ch, Vec3 v, bool color = false) {
  set_channel(item, ch, color ? ccolor(v) : cvec3(v));
}
void set_num(Item* item, const char* ch, double v) {
  set_channel(item, ch, cfloat(v));
}
void set_percent(Item* item, const char* ch, double v) {
  set_channel(item, ch, cpercent(v));
}
void set_flag(Item* item, const char* ch, bool v) {
  set_channel(item, ch, cbool(v));
}
void set_text(Item* item, const char* ch, const std::string& v) {
  set_channel(item, ch, cstring(v));
}

Item* preset_light(Scene* scene, const char* type, const char* name,
                   const char* role, Vec3 position, Vec3 direction, Vec3 color,
                   double intensity) {
  std::string err;
  Item* item = add_scene_light(scene, type, name, &err);
  if (!item) return nullptr;
  set_vec(item, "position", position);
  if (direction.len() > 1e-9) set_vec(item, "direction", direction.normalize());
  set_vec(item, "color", color, true);
  set_num(item, "intensity", intensity);
  set_text(item, "role", role);
  return item;
}

Item* preset_environment(Scene* scene) {
  std::string err;
  return ensure_sky_light(scene, &err);
}

}  // namespace

// ── Type catalog ───────────────────────────────────────────────────────────

unsigned light_kind_bit(LightKind kind) {
  return 1u << static_cast<unsigned>(kind);
}

const std::vector<LightTypeInfo>& light_type_catalog() {
  static const std::vector<LightTypeInfo> catalog = {
      {"PointLight", "Point", LightKind::kPoint,
       "Point emitter with inverse-square falloff and an optional finite range."},
      {"SpotLight", "Spot", LightKind::kSpot,
       "Cone emitter with penumbra; the cone is part of the direct-light integral."},
      {"DirectionalLight", "Directional", LightKind::kDirectional,
       "Parallel light with no inverse-square falloff."},
      {"AreaLight", "Area", LightKind::kArea,
       "Rectangular softbox emitting along its direction; sampled for soft shadows."},
      {"EmissiveObject", "Emissive object", LightKind::kEmissive,
       "Rectangular emitter used as a practical or bounce card."},
      {"SunLight", "Sun", LightKind::kSun,
       "Legacy-exact directional sun; kept on its own path so old scenes stay bit-identical."},
  };
  return catalog;
}

const LightTypeInfo* find_light_type(const std::string& type) {
  for (const LightTypeInfo& info : light_type_catalog())
    if (info.type == type) return &info;
  return nullptr;
}

bool is_light_type(const std::string& type) {
  return find_light_type(type) != nullptr;
}

bool is_lighting_item(const std::string& type) {
  return is_light_type(type) || type == "LightGroup" || type == "LightBlocker" ||
         type == "SkyLight";
}

std::vector<Item*> scene_lights(Scene* scene) {
  std::vector<Item*> out;
  if (!scene) return out;
  for (Item& item : scene->items)
    if (is_light_type(item.type)) out.push_back(&item);
  return out;
}

std::vector<const Item*> scene_lights(const Scene& scene) {
  std::vector<const Item*> out;
  for (const Item& item : scene.items)
    if (is_light_type(item.type)) out.push_back(&item);
  return out;
}

std::vector<Item*> scene_blockers(Scene* scene) {
  std::vector<Item*> out;
  if (!scene) return out;
  for (Item& item : scene->items)
    if (item.type == "LightBlocker") out.push_back(&item);
  return out;
}

std::vector<Item*> scene_light_groups(Scene* scene) {
  std::vector<Item*> out;
  if (!scene) return out;
  for (Item& item : scene->items)
    if (item.type == "LightGroup") out.push_back(&item);
  return out;
}

Item* find_scene_light(Scene* scene, uint64_t id) {
  Item* item = scene ? scene->get(id) : nullptr;
  return item && is_light_type(item->type) ? item : nullptr;
}

const Item* find_scene_light(const Scene& scene, uint64_t id) {
  const Item* item = scene.get(id);
  return item && is_light_type(item->type) ? item : nullptr;
}

Item* find_lighting_item(Scene* scene, uint64_t id) {
  Item* item = scene ? scene->get(id) : nullptr;
  return item && is_lighting_item(item->type) ? item : nullptr;
}

const Item* find_lighting_item(const Scene& scene, uint64_t id) {
  const Item* item = scene.get(id);
  return item && is_lighting_item(item->type) ? item : nullptr;
}

Item* find_sky_light(Scene* scene) {
  return scene ? scene->find_first("SkyLight") : nullptr;
}

const Item* find_sky_light(const Scene& scene) {
  return scene.find_first("SkyLight");
}

Item* find_sun_light(Scene* scene) {
  return scene ? scene->find_first("SunLight") : nullptr;
}

// ── Create / edit ──────────────────────────────────────────────────────────

Item* add_scene_light(Scene* scene, const std::string& type,
                      const std::string& desired_name, std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return nullptr;
  }
  const LightTypeInfo* info = find_light_type(type);
  if (!info) {
    if (err) *err = "unknown light type '" + type + "'";
    return nullptr;
  }
  const std::string base = desired_name.empty() ? info->label : desired_name;
  Item* item = add_item(scene, type, base);
  add_common_light_channels(item, info->kind);
  set_text(item, "role", info->kind == LightKind::kSun ? "Sun" : "Other");
  if (info->kind == LightKind::kSun) add_sun_channels(item);
  return item;
}

Item* duplicate_scene_light(Scene* scene, uint64_t id, std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return nullptr;
  }
  Item* source = scene->get(id);
  if (!source || !is_light_type(source->type)) {
    if (err) *err = "item is not a light";
    return nullptr;
  }
  Item copy = *source;
  copy.id = next_item_id(*scene);
  copy.name = unique_name(*scene, source->name + " Copy");
  scene->items.push_back(std::move(copy));
  scene->rebuild_index();
  return &scene->items.back();
}

bool delete_scene_light(Scene* scene, uint64_t id) {
  if (!scene) return false;
  Item* item = scene->get(id);
  if (!item || !is_lighting_item(item->type)) return false;
  scene->items.erase(
      std::remove_if(scene->items.begin(), scene->items.end(),
                     [id](const Item& it) { return it.id == id; }),
      scene->items.end());
  remove_links_for(scene, id);
  scene->rebuild_index();
  return true;
}

bool rename_lighting_item(Scene* scene, uint64_t id, const std::string& name,
                          std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return false;
  }
  Item* item = scene->get(id);
  if (!item || !is_lighting_item(item->type)) {
    if (err) *err = "item is not a lighting item";
    return false;
  }
  const std::string trimmed = lower_trim(name);
  if (trimmed.empty()) {
    if (err) *err = "name must not be empty";
    return false;
  }
  for (const Item& other : scene->items) {
    if (other.id != id && same_name(other.name, name)) {
      if (err) *err = "name '" + name + "' is already used";
      return false;
    }
  }
  item->name = name;
  return true;
}

Item* add_light_blocker(Scene* scene, const std::string& desired_name,
                        const Vec3& center, const Vec3& direction,
                        double width, double height, double opacity,
                        std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return nullptr;
  }
  if (!(width > 0.0) || !(height > 0.0)) {
    if (err) *err = "blocker size must be > 0";
    return nullptr;
  }
  Vec3 normal = direction.len() > 1e-9 ? direction.normalize() : Vec3{0, 0, 1};
  Item* item = add_item(scene, "LightBlocker",
                        desired_name.empty() ? "Blocker" : desired_name);
  set_vec(item, "position", center);
  set_vec(item, "direction", normal);
  set_vec(item, "up", {0, 1, 0});
  set_num(item, "width", width);
  set_num(item, "height", height);
  set_num(item, "opacity", std::min(1.0, std::max(0.0, opacity)));
  return item;
}

Item* add_light_group(Scene* scene, const std::string& desired_name,
                      std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return nullptr;
  }
  const std::string name = desired_name.empty() ? "Light Group" : desired_name;
  for (Item* existing : scene_light_groups(scene))
    if (same_name(existing->name, name)) return existing;
  Item* item = add_item(scene, "LightGroup", name);
  set_num(item, "intensity", 1.0);
  set_flag(item, "enabled", true);
  return item;
}

Item* ensure_sky_light(Scene* scene, std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return nullptr;
  }
  if (Item* existing = find_sky_light(scene)) return existing;
  Item* item = add_item(scene, "SkyLight", "Environment");
  add_sky_defaults(item);
  return item;
}

Item* ensure_sun_light(Scene* scene, std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return nullptr;
  }
  if (Item* existing = find_sun_light(scene)) return existing;
  return add_scene_light(scene, "SunLight", "Sun", err);
}

bool set_light_enabled(Scene* scene, uint64_t id, bool enabled) {
  Item* item = find_scene_light(scene, id);
  if (!item) return false;
  set_channel(item, "enabled", cbool(enabled));
  return true;
}

bool set_light_solo(Scene* scene, uint64_t id, bool solo) {
  Item* item = find_scene_light(scene, id);
  if (!item) return false;
  set_channel(item, "solo", cbool(solo));
  return true;
}

bool set_light_visible(Scene* scene, uint64_t id, bool visible) {
  Item* item = find_scene_light(scene, id);
  if (!item) return false;
  set_channel(item, "visible", cbool(visible));
  return true;
}

bool set_light_locked(Scene* scene, uint64_t id, bool locked) {
  Item* item = find_scene_light(scene, id);
  if (!item) return false;
  set_channel(item, "locked", cbool(locked));
  return true;
}

bool toggle_light_solo(Scene* scene, uint64_t id) {
  Item* item = find_scene_light(scene, id);
  if (!item) return false;
  set_channel(item, "solo", cbool(!scene->eval_bool(*item, "solo", false)));
  return true;
}

int set_all_lights_enabled(Scene* scene, bool enabled) {
  if (!scene) return 0;
  int changed = 0;
  for (Item* item : scene_lights(scene)) {
    set_channel(item, "enabled", cbool(enabled));
    ++changed;
  }
  return changed;
}

int clear_light_solo(Scene* scene) {
  if (!scene) return 0;
  int changed = 0;
  for (Item* item : scene_lights(scene)) {
    if (scene->eval_bool(*item, "solo", false)) {
      set_channel(item, "solo", cbool(false));
      ++changed;
    }
  }
  return changed;
}

int enabled_light_count(const Scene& scene) {
  int count = 0;
  for (const Item* item : scene_lights(scene))
    if (scene.eval_bool(*item, "enabled", true)) ++count;
  return count;
}

int solo_light_count(const Scene& scene) {
  int count = 0;
  for (const Item* item : scene_lights(scene))
    if (scene.eval_bool(*item, "solo", false)) ++count;
  return count;
}

int apply_light_role_ratios(Scene* scene, double fill_ratio, double rim_ratio) {
  if (!scene) return 0;
  double key = 0.0;
  bool found_key = false;
  for (const Item* item : scene_lights(scene)) {
    if (!scene->eval_bool(*item, "enabled", true)) continue;
    const std::string role = scene->eval_string(*item, "role", "");
    if (role != "Key") continue;
    const double scale =
        scene->eval_float(*item, "intensity", 1.0) *
        std::pow(2.0, scene->eval_float(*item, "exposure", 0.0));
    if (!found_key || scale > key) key = scale;
    found_key = true;
  }
  if (!found_key) {
    // No role labels yet: the brightest enabled light becomes the reference
    // and is not rewritten. This keeps the command useful on an unlabeled rig.
    for (const Item* item : scene_lights(scene)) {
      if (!scene->eval_bool(*item, "enabled", true)) continue;
      const double scale =
          scene->eval_float(*item, "intensity", 1.0) *
          std::pow(2.0, scene->eval_float(*item, "exposure", 0.0));
      if (scale > key) key = scale;
    }
  }
  if (!(key > 0.0)) return 0;
  fill_ratio = std::max(0.0, fill_ratio);
  rim_ratio = std::max(0.0, rim_ratio);
  int written = 0;
  for (Item* item : scene_lights(scene)) {
    const std::string role = scene->eval_string(*item, "role", "");
    if (role != "Fill" && role != "Rim") continue;
    if (scene->eval_bool(*item, "locked", false)) continue;
    const double ratio = role == "Fill" ? fill_ratio : rim_ratio;
    const double exposure =
        std::pow(2.0, scene->eval_float(*item, "exposure", 0.0));
    set_channel(item, "intensity",
                cfloat(std::max(0.0, key * ratio / std::max(1e-9, exposure))));
    ++written;
  }
  return written;
}

int reset_scene_environment(Scene* scene) {
  if (!scene) return 0;
  Item* sky = find_sky_light(scene);
  if (!sky) return 0;
  int changed = 0;
  for (const LightKnobDef& def : environment_knob_defs()) {
    if (def.channel == "horizonColor") {
      sky->channels.erase(
          std::remove_if(sky->channels.begin(), sky->channels.end(),
                         [](const std::pair<std::string, Channel>& ch) {
                           const std::string& name = ch.first;
                           return name == "horizonColor" ||
                                  name == "zenithColor" ||
                                  name == "nadirColor" ||
                                  name == "skyExponent" ||
                                  name == "groundExponent";
                         }),
          sky->channels.end());
      ++changed;
      continue;
    }
    set_channel(sky, def.channel, def.default_value);
    ++changed;
  }
  return changed;
}

int reset_scene_lighting(Scene* scene) {
  if (!scene) return 0;
  int changed = 0;
  for (Item& item : scene->items) {
    if (is_light_type(item.type)) {
      const LightKind kind = kind_of(item.type);
      for (const LightKnobDef& def : light_knob_defs()) {
        if (def.types != 0 && !(def.types & light_kind_bit(kind))) continue;
        if (def.channel == "role") {
          set_channel(&item, "role", cstring(kind == LightKind::kSun ? "Sun" : "Other"));
        } else {
          set_channel(&item, def.channel, def.default_value);
        }
        ++changed;
      }
    } else if (item.type == "LightBlocker") {
      set_vec(&item, "position", {0.0, 1.0, 0.0});
      set_vec(&item, "direction", {0.0, 0.0, 1.0});
      set_num(&item, "width", 2.0);
      set_num(&item, "height", 2.0);
      set_num(&item, "opacity", 1.0);
      changed += 5;
    } else if (item.type == "LightGroup") {
      set_num(&item, "intensity", 1.0);
      set_flag(&item, "enabled", true);
      changed += 2;
    } else if (item.type == "SkyLight") {
      changed += reset_scene_environment(scene);
    }
  }
  return changed;
}

// ── Catalog / forms ────────────────────────────────────────────────────────

const std::vector<LightKnobDef>& light_knob_defs() {
  static const std::vector<LightKnobDef> defs = build_light_catalog();
  return defs;
}

const LightKnobDef* find_light_knob(const std::string& channel) {
  return find_def(light_knob_defs(), channel);
}

bool light_knob_applies(const LightKnobDef& def, const Item& item) {
  if (!is_light_type(item.type)) return false;
  if (def.types == 0) return true;
  return (def.types & light_kind_bit(kind_of(item.type))) != 0;
}

const std::vector<LightKnobDef>& environment_knob_defs() {
  static const std::vector<LightKnobDef> defs = build_environment_catalog();
  return defs;
}

const LightKnobDef* find_environment_knob(const std::string& channel) {
  return find_def(environment_knob_defs(), channel);
}

std::vector<std::string> split_light_link_list(const std::string& list) {
  return split_link_names(list);
}

bool light_link_matches(const std::string& list, const std::string& object,
                        const std::string& collection) {
  for (const std::string& token : split_link_names(list)) {
    if (token == object || (!collection.empty() && token == collection))
      return true;
  }
  return false;
}

std::string toggle_light_link_token(const std::string& list,
                                    const std::string& token, bool present) {
  const std::string wanted = trimmed_copy(token);
  if (wanted.empty()) return list;
  std::vector<std::string> tokens = split_link_names(list);
  std::vector<std::string> out;
  bool found = false;
  for (const std::string& existing : tokens) {
    if (same_name(existing, wanted)) {
      found = true;
      if (present) out.push_back(existing);
      continue;
    }
    out.push_back(existing);
  }
  if (present && !found) out.push_back(wanted);
  std::string text;
  for (size_t i = 0; i < out.size(); ++i) {
    if (i) text += ", ";
    text += out[i];
  }
  return text;
}

const Item* LightForm::item() const { return scene_ ? find_scene_light(scene_, id_) : nullptr; }

const LightTypeInfo* LightForm::type_info() const {
  const Item* it = item();
  return it ? find_light_type(it->type) : nullptr;
}

bool LightForm::linked(const std::string& channel) const {
  const Item* it = item();
  return it && scene_->link_into({it->id, channel}) != nullptr;
}

bool LightForm::read(const LightKnobDef& def, Channel* out) const {
  const Item* it = item();
  if (!it) return false;
  return resolve_read(*scene_, *it, def, out);
}

bool LightForm::read(const std::string& channel, Channel* out) const {
  if (const LightKnobDef* def = find_light_knob(channel)) return read(*def, out);
  const Item* it = item();
  if (!it) return false;
  if (const Channel* c = it->find(channel)) {
    if (out) *out = *c;
    return true;
  }
  return false;
}

KnobEdit LightForm::write(const LightKnobDef& def, const Channel& value,
                          Channel* stored) {
  Item* it = scene_ ? find_scene_light(scene_, id_) : nullptr;
  if (!it) return KnobEdit::kNoScene;
  if (def.channel != "locked" && scene_->eval_bool(*it, "locked", false))
    return KnobEdit::kLocked;
  if (scene_->link_into({it->id, def.channel})) return KnobEdit::kLinked;
  return write_def(it, def, value, stored);
}

KnobEdit LightForm::write_bool(const std::string& channel, bool value,
                               Channel* stored) {
  const LightKnobDef* def = find_light_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(*def, cbool(value), stored);
}

KnobEdit LightForm::write_number(const std::string& channel, double value,
                                 Channel* stored) {
  const LightKnobDef* def = find_light_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(*def, cfloat(value), stored);
}

KnobEdit LightForm::write_string(const std::string& channel,
                                 const std::string& value, Channel* stored) {
  const LightKnobDef* def = find_light_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(*def, cstring(value), stored);
}

KnobEdit LightForm::write_vec3(const std::string& channel, const Vec3& value,
                               Channel* stored) {
  const LightKnobDef* def = find_light_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(*def, cvec3(value), stored);
}

KnobEdit LightForm::reset(const std::string& channel, Channel* stored) {
  const LightKnobDef* def = find_light_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  Item* it = item() ? scene_->get(id_) : nullptr;
  if (!it) return KnobEdit::kNoScene;
  if (channel != "locked" && scene_->eval_bool(*it, "locked", false))
    return KnobEdit::kLocked;
  if (scene_->link_into({it->id, channel})) return KnobEdit::kLinked;
  Channel value = def->default_value;
  if (channel == "role") {
    const LightTypeInfo* info = find_light_type(it->type);
    value = cstring(info && info->kind == LightKind::kSun ? "Sun" : "Other");
  }
  *(&it->channel(channel)) = value;
  if (stored) *stored = value;
  return KnobEdit::kOk;
}

int LightForm::reset_all() {
  Item* it = item() ? scene_->get(id_) : nullptr;
  if (!it) return 0;
  int changed = 0;
  for (const LightKnobDef& def : light_knob_defs()) {
    if (!light_knob_applies(def, *it)) continue;
    if (reset(def.channel) == KnobEdit::kOk) ++changed;
  }
  return changed;
}

int write_light_channel(Scene* scene, const std::vector<uint64_t>& ids,
                        const std::string& channel, const Channel& value,
                        KnobEdit* first) {
  KnobEdit result = KnobEdit::kOk;
  int written = 0;
  for (uint64_t id : ids) {
    LightForm form(scene, id);
    const Item* item = form.item();
    if (!item) {
      if (result == KnobEdit::kOk) result = KnobEdit::kNoScene;
      continue;
    }
    const LightKnobDef* def = find_light_knob(channel);
    if (!def) {
      result = KnobEdit::kUnknownChannel;
      continue;
    }
    if (!light_knob_applies(*def, *item)) continue;
    const KnobEdit edit = form.write(*def, value);
    if (edit == KnobEdit::kOk)
      ++written;
    else if (result == KnobEdit::kOk)
      result = edit;
  }
  if (first) *first = result;
  return written;
}

const Item* EnvironmentForm::item() const {
  return scene_ ? find_sky_light(scene_) : nullptr;
}

bool EnvironmentForm::linked(const std::string& channel) const {
  const Item* it = item();
  return it && scene_->link_into({it->id, channel}) != nullptr;
}

bool EnvironmentForm::read(const LightKnobDef& def, Channel* out) const {
  const Item* it = item();
  if (!it) return false;
  return resolve_read(*scene_, *it, def, out);
}

bool EnvironmentForm::read(const std::string& channel, Channel* out) const {
  if (const LightKnobDef* def = find_environment_knob(channel)) return read(*def, out);
  const Item* it = item();
  if (!it) return false;
  if (const Channel* c = it->find(channel)) {
    if (out) *out = *c;
    return true;
  }
  return false;
}

KnobEdit EnvironmentForm::write(const LightKnobDef& def, const Channel& value,
                                Channel* stored) {
  Item* it = scene_ ? find_sky_light(scene_) : nullptr;
  if (!it) return KnobEdit::kNoScene;
  if (scene_->link_into({it->id, def.channel})) return KnobEdit::kLinked;
  return write_def(it, def, value, stored);
}

KnobEdit EnvironmentForm::write_bool(const std::string& channel, bool value,
                                     Channel* stored) {
  const LightKnobDef* def = find_environment_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(*def, cbool(value), stored);
}

KnobEdit EnvironmentForm::write_number(const std::string& channel, double value,
                                       Channel* stored) {
  const LightKnobDef* def = find_environment_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(*def, cfloat(value), stored);
}

KnobEdit EnvironmentForm::write_string(const std::string& channel,
                                       const std::string& value,
                                       Channel* stored) {
  const LightKnobDef* def = find_environment_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(*def, cstring(value), stored);
}

KnobEdit EnvironmentForm::write_vec3(const std::string& channel,
                                     const Vec3& value, Channel* stored) {
  const LightKnobDef* def = find_environment_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(*def, cvec3(value), stored);
}

KnobEdit EnvironmentForm::set_hdri(const std::string& path, Channel* stored) {
  return write_string("environment", path, stored);
}

KnobEdit EnvironmentForm::reset(const std::string& channel, Channel* stored) {
  const LightKnobDef* def = find_environment_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  Item* it = scene_ ? find_sky_light(scene_) : nullptr;
  if (!it) return KnobEdit::kNoScene;
  if (scene_->link_into({it->id, channel})) return KnobEdit::kLinked;
  if (channel == "horizonColor") {
    it->channels.erase(
        std::remove_if(it->channels.begin(), it->channels.end(),
                       [](const std::pair<std::string, Channel>& ch) {
                         return ch.first == "horizonColor";
                       }),
        it->channels.end());
    if (stored) *stored = def->default_value;
    return KnobEdit::kOk;
  }
  *(&it->channel(channel)) = def->default_value;
  if (stored) *stored = def->default_value;
  return KnobEdit::kOk;
}

int EnvironmentForm::reset_all() {
  if (!item()) return 0;
  int changed = 0;
  for (const LightKnobDef& def : environment_knob_defs())
    if (reset(def.channel) == KnobEdit::kOk) ++changed;
  return changed;
}

// ── Presets ────────────────────────────────────────────────────────────────

const std::vector<LightPreset>& light_presets() {
  static const std::vector<LightPreset> presets = {
      {"three_point_studio", "Three-point studio", "Studio",
       "Soft key, broad fill, and a rim spot. The reference studio rig."},
      {"cinematic", "Cinematic", "Cinematic",
       "Hard warm key, cool ambient fill, and a saturated back rim."},
      {"product", "Product", "Studio",
       "Large top/front softboxes with a cool fill and a clean background."},
      {"soft_portrait", "Soft portrait", "Portrait",
       "Large close key, gentle fill, and a hair rim."},
      {"golden_hour", "Golden hour", "Outdoor",
       "Low warm sun, warm bounce, and a graded sky/horizon."},
      {"overcast", "Overcast", "Outdoor",
       "Broad ovtetoad dome plus a soft front fill; near-shadowless."},
      {"night", "Night", "Cinematic",
       "Faint moon, warm practical, and a cold rim."},
      {"interior_architectural", "Interior architectural", "Architectural",
       "Window light, ceiling practical, and a wall wash."},
      {"neon", "Neon", "Cinematic",
       "Magenta/cyan practicals with a violet backdrop."},
      {"rim_lit", "Rim-lit", "Portrait",
       "Low frontal fill with opposing warm/cool rim spots."},
      {"high_key", "High key", "Studio",
       "Broad white sources and a bright background."},
      {"low_key", "Low key", "Cinematic",
       "Tight key spot, a negative-fill flag, and a cool rim."},
  };
  return presets;
}

const LightPreset* find_light_preset(const std::string& id) {
  for (const LightPreset& preset : light_presets())
    if (preset.id == id) return &preset;
  return nullptr;
}

bool apply_light_preset(Scene* scene, const std::string& id, std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return false;
  }
  const LightPreset* preset = find_light_preset(id);
  if (!preset) {
    if (err) *err = "unknown lighting preset '" + id + "'";
    return false;
  }

  remove_lighting_items(scene);
  Item* env = preset_environment(scene);
  if (!env) {
    if (err) *err = "could not create the environment";
    return false;
  }

  auto area = [&](const char* name, const char* role, Vec3 pos, Vec3 dir,
                  Vec3 color, double intensity, double sx, double sy,
                  int samples, double softness) -> Item* {
    Item* l = preset_light(scene, "AreaLight", name, role, pos, dir, color, intensity);
    if (!l) return nullptr;
    set_num(l, "sizeX", sx);
    set_num(l, "sizeY", sy);
    set_channel(l, "shadowSamples", cint(samples));
    set_percent(l, "shadowSoftness", softness);
    return l;
  };
  auto spot = [&](const char* name, const char* role, Vec3 pos, Vec3 dir,
                  Vec3 color, double intensity, double cone, double penumbra,
                  double softness) -> Item* {
    Item* l = preset_light(scene, "SpotLight", name, role, pos, dir, color, intensity);
    if (!l) return nullptr;
    set_num(l, "coneAngle", cone);
    set_percent(l, "penumbra", penumbra);
    set_percent(l, "shadowSoftness", softness);
    return l;
  };
  auto point = [&](const char* name, const char* role, Vec3 pos, Vec3 color,
                   double intensity, double range, double temperature) -> Item* {
    Item* l = preset_light(scene, "PointLight", name, role, pos, {0, -1, 0},
                           color, intensity);
    if (!l) return nullptr;
    set_num(l, "range", range);
    set_num(l, "temperature", temperature);
    return l;
  };
  auto sun = [&](const char* name, Vec3 dir, Vec3 color, double intensity,
                 double softness) -> Item* {
    Item* l = preset_light(scene, "SunLight", name, "Sun", {0, 3, 0}, dir,
                           color, intensity);
    if (!l) return nullptr;
    set_percent(l, "shadowSoftness", softness);
    return l;
  };
  auto environment = [&](Vec3 sky, Vec3 ground, double intensity, Vec3 background,
                         double background_intensity, bool show_background) {
    set_vec(env, "skyColor", sky, true);
    set_vec(env, "groundColor", ground, true);
    set_num(env, "intensity", intensity);
    set_vec(env, "backgroundColor", background, true);
    set_num(env, "backgroundIntensity", background_intensity);
    set_flag(env, "backgroundVisible", show_background);
    set_flag(env, "proceduralSky", false);
    set_text(env, "environment", "");
  };

  bool ok = true;
  if (id == "three_point_studio") {
    ok = area("Key Softbox", "Key", {-3, 3, 3}, {3, -2.5, -3},
              {1.0, 0.96, 0.9}, 8.0, 3.0, 2.0, 8, 0.3) &&
         area("Fill Panel", "Fill", {3.5, 1.8, 2.5}, {-3.5, -1.5, -2.5},
              {0.85, 0.92, 1.0}, 2.2, 4.0, 3.0, 4, 0.35) &&
         spot("Rim Spot", "Rim", {2.5, 3, -3}, {-2.5, -2, 3},
              {1.0, 1.0, 1.0}, 6.0, 45, 0.4, 0.2);
    environment({0.16, 0.2, 0.28}, {0.02, 0.02, 0.02}, 0.35,
                {0.02, 0.02, 0.025}, 1.0, true);
  } else if (id == "cinematic") {
    ok = spot("Key Spot", "Key", {-4, 4, 2}, {4, -3, -2},
              {1.0, 0.82, 0.65}, 12.0, 32, 0.25, 0.3) &&
         area("Cool Fill", "Fill", {4, 1.8, 2}, {-4, -1, -2},
              {0.6, 0.75, 1.0}, 0.8, 5.0, 4.0, 4, 0.5) &&
         area("Rim Strip", "Rim", {0, 4, -4}, {0, -3, 4},
              {1.0, 0.5, 0.35}, 5.0, 4.0, 1.0, 4, 0.3);
    environment({0.02, 0.03, 0.06}, {0.005, 0.005, 0.008}, 0.08,
                {0.01, 0.01, 0.015}, 1.0, false);
  } else if (id == "product") {
    ok = area("Product Key", "Key", {0, 4, 3}, {0, -3, -3},
              {1, 1, 1}, 10.0, 3.0, 2.0, 8, 0.2) &&
         area("Left Fill", "Fill", {-3.5, 1.5, 2}, {3.5, -0.5, -2},
              {0.9, 0.95, 1.0}, 3.0, 4.0, 4.0, 4, 0.4) &&
         area("Top Light", "Rim", {0, 5, 0}, {0, -1, 0},
              {1, 1, 1}, 4.0, 5.0, 3.0, 4, 0.3);
    environment({0.08, 0.09, 0.1}, {0.03, 0.03, 0.03}, 0.3,
                {0.03, 0.03, 0.035}, 1.0, true);
  } else if (id == "soft_portrait") {
    ok = area("Portrait Key", "Key", {-2.5, 2.6, 3}, {2.5, -1.6, -3},
              {1.0, 0.96, 0.92}, 6.0, 4.0, 4.0, 8, 0.5) &&
         area("Portrait Fill", "Fill", {2.8, 1.8, 2.5}, {-2.8, -0.8, -2.5},
              {0.85, 0.9, 1.0}, 2.0, 3.0, 3.0, 4, 0.45) &&
         spot("Hair Rim", "Rim", {1.5, 3.2, -2.5}, {-1.5, -2.2, 2.5},
              {1.0, 0.9, 0.8}, 4.0, 50, 0.6, 0.3);
    environment({0.18, 0.2, 0.25}, {0.03, 0.03, 0.03}, 0.25,
                {0.04, 0.04, 0.05}, 1.0, true);
  } else if (id == "golden_hour") {
    ok = sun("Golden Sun", {0.5, -0.35, -1}, {1.0, 0.72, 0.45}, 4.0, 0.2);
    if (ok) {
      Item* bounce = preset_light(scene, "AreaLight", "Warm Bounce", "Fill",
                                  {0, 0.4, 2.5}, {0, 1, -1},
                                  {1.0, 0.6, 0.3}, 0.6);
      ok = bounce != nullptr;
      if (bounce) {
        set_num(bounce, "sizeX", 3.0);
        set_num(bounce, "sizeY", 2.0);
        set_flag(bounce, "bounceCard", true);
      }
    }
    environment({0.35, 0.28, 0.22}, {0.12, 0.08, 0.05}, 0.6,
                {0.5, 0.32, 0.18}, 0.8, true);
    set_vec(env, "horizonColor", {0.9, 0.55, 0.3}, true);
  } else if (id == "overcast") {
    ok = area("Overcast Dome", "Key", {0, 6, 0}, {0, -1, 0},
              {0.85, 0.9, 1.0}, 2.5, 8.0, 8.0, 8, 0.7) &&
         area("Overcast Fill", "Fill", {0, 2, 5}, {0, -0.3, -1},
              {0.8, 0.85, 0.95}, 1.0, 8.0, 6.0, 6, 0.6);
    environment({0.55, 0.62, 0.72}, {0.12, 0.13, 0.14}, 1.2,
                {0.55, 0.62, 0.72}, 1.0, true);
    set_flag(env, "proceduralSky", true);
  } else if (id == "night") {
    ok = preset_light(scene, "DirectionalLight", "Moon", "Rim", {0, 4, 0},
                      {0.25, -0.6, -1}, {0.6, 0.72, 1.0}, 0.15) != nullptr;
    if (ok) ok = point("Practical Lamp", "Key", {2, 1.6, 0},
                       {1.0, 0.62, 0.3}, 3.0, 7.0, 2700.0) != nullptr;
    if (ok) ok = point("Cold Rim", "Rim", {-2.2, 1.4, -1.5},
                       {0.35, 0.5, 1.0}, 1.2, 5.0, 0.0) != nullptr;
    environment({0.01, 0.015, 0.03}, {0.005, 0.005, 0.006}, 0.03,
                {0.002, 0.003, 0.006}, 1.0, true);
  } else if (id == "interior_architectural") {
    ok = area("Window Light", "Key", {-4, 2.5, 1}, {1, -0.15, -0.6},
              {0.75, 0.85, 1.0}, 7.0, 4.0, 4.0, 8, 0.2) &&
         point("Ceiling Practical", "Fill", {0, 3.2, 0},
               {1.0, 0.82, 0.6}, 2.0, 8.0, 3000.0) != nullptr;
    if (ok) ok = spot("Wall Wash", "Rim", {2.5, 2.8, 2}, {-0.5, -1, -1.2},
                      {1.0, 0.9, 0.75}, 4.0, 55, 0.5, 0.2) != nullptr;
    environment({0.05, 0.06, 0.08}, {0.02, 0.02, 0.02}, 0.12,
                {0.01, 0.01, 0.012}, 1.0, true);
  } else if (id == "neon") {
    ok = point("Neon Magenta", "Key", {-2, 1.6, 1.5},
               {0.95, 0.08, 0.55}, 4.0, 6.0, 0.0) != nullptr;
    if (ok) ok = point("Neon Cyan", "Fill", {2.2, 1.3, -1},
                       {0.05, 0.8, 1.0}, 4.0, 6.0, 0.0) != nullptr;
    if (ok) ok = area("Neon Backdrop", "Rim", {0, 2, -3}, {0, 0, 1},
                      {0.45, 0.1, 1.0}, 3.0, 4.0, 2.0, 4, 0.3) != nullptr;
    environment({0.005, 0.004, 0.01}, {0.002, 0.002, 0.003}, 0.02,
                {0.001, 0.001, 0.002}, 1.0, true);
  } else if (id == "rim_lit") {
    ok = area("Low Key Fill", "Key", {0, 1.2, 3.5}, {0, -0.1, -1},
              {0.8, 0.85, 1.0}, 1.5, 3.0, 2.0, 4, 0.5) &&
         spot("Cool Rim L", "Rim", {-2.5, 2.2, -2}, {2.5, -1.4, 2},
              {0.5, 0.7, 1.0}, 6.0, 35, 0.35, 0.25) &&
         spot("Warm Rim R", "Rim", {2.5, 2.2, -2}, {-2.5, -1.4, 2},
              {1.0, 0.6, 0.35}, 6.0, 35, 0.35, 0.25);
    environment({0.01, 0.012, 0.02}, {0.005, 0.005, 0.006}, 0.04,
                {0.002, 0.002, 0.003}, 1.0, false);
  } else if (id == "high_key") {
    ok = area("High Key Main", "Key", {0, 3.5, 4}, {0, -2.5, -4},
              {1, 1, 1}, 8.0, 6.0, 4.0, 8, 0.6) &&
         area("High Key Fill L", "Fill", {-3, 2, 3}, {3, -1, -3},
              {0.9, 0.95, 1.0}, 4.0, 4.0, 4.0, 4, 0.5) &&
         area("High Key Fill R", "Fill", {3, 2, 3}, {-3, -1, -3},
              {0.9, 0.95, 1.0}, 4.0, 4.0, 4.0, 4, 0.5) &&
         area("High Key Top", "Fill", {0, 5, 0}, {0, -1, 0},
              {1, 1, 1}, 3.0, 6.0, 6.0, 4, 0.5);
    environment({0.9, 0.93, 1.0}, {0.55, 0.55, 0.55}, 1.0,
                {0.92, 0.93, 0.96}, 1.0, true);
  } else if (id == "low_key") {
    ok = spot("Low Key Spot", "Key", {-2.5, 3.5, 2.5}, {2.5, -2.5, -2.5},
              {1.0, 0.9, 0.75}, 10.0, 24, 0.15, 0.15) &&
         spot("Low Key Rim", "Rim", {1.8, 2.5, -2.5}, {-1.8, -1.5, 2.5},
              {0.7, 0.8, 1.0}, 2.5, 40, 0.3, 0.2);
    std::string blocker_err;
    ok = ok && add_light_blocker(scene, "Negative Fill Flag", {2.2, 1.2, 1.2},
                                 {-1, 0, -0.3}, 3.0, 2.5, 0.75,
                                 &blocker_err) != nullptr;
    environment({0.008, 0.009, 0.012}, {0.003, 0.003, 0.004}, 0.02,
                {0.0, 0.0, 0.0}, 1.0, false);
  }

  scene->rebuild_index();
  if (!ok) {
    if (err) *err = "preset '" + id + "' could not create its lights";
    return false;
  }
  return true;
}

// ── Rigs ───────────────────────────────────────────────────────────────────

Scene capture_lighting_state(const Scene& scene) {
  Scene out;
  out.version = scene.version;
  std::set<uint64_t> kept;
  for (const Item& item : scene.items) {
    if (!is_lighting_item(item.type)) continue;
    out.items.push_back(item);
    kept.insert(item.id);
  }
  for (const Link& link : scene.links) {
    if (kept.count(link.from.id) && kept.count(link.to.id))
      out.links.push_back(link);
  }
  out.rebuild_index();
  return out;
}

bool restore_lighting_state(Scene* scene, const Scene& state, std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return false;
  }
  for (const Item& item : state.items) {
    if (!is_lighting_item(item.type)) {
      if (err) *err = "state contains non-lighting item '" + item.name + "'";
      return false;
    }
  }
  for (const Link& link : state.links) {
    if (!state.get(link.from.id) || !state.get(link.to.id)) {
      if (err) *err = "state link references an item outside the subset";
      return false;
    }
  }

  std::set<uint64_t> removed;
  for (const Item& item : scene->items)
    if (is_lighting_item(item.type)) removed.insert(item.id);
  scene->items.erase(
      std::remove_if(scene->items.begin(), scene->items.end(),
                     [&removed](const Item& item) {
                       return removed.count(item.id) > 0;
                     }),
      scene->items.end());
  scene->links.erase(
      std::remove_if(scene->links.begin(), scene->links.end(),
                     [&removed](const Link& l) {
                       return removed.count(l.from.id) > 0 ||
                              removed.count(l.to.id) > 0;
                     }),
      scene->links.end());
  scene->rebuild_index();

  std::set<uint64_t> used;
  for (const Item& item : scene->items) used.insert(item.id);
  std::map<uint64_t, uint64_t> remap;
  uint64_t next = next_item_id(*scene);
  for (const Item& item : state.items) {
    uint64_t id = item.id;
    if (used.count(id)) id = next++;
    used.insert(id);
    remap[item.id] = id;
    Item copy = item;
    copy.id = id;
    scene->items.push_back(std::move(copy));
  }
  for (const Link& link : state.links) {
    Link copy = link;
    copy.from.id = remap[link.from.id];
    copy.to.id = remap[link.to.id];
    scene->links.push_back(copy);
  }
  scene->rebuild_index();
  return true;
}

bool capture_light_rig(const Scene& scene, const std::string& name, LightRig* out,
                       std::string* err) {
  Scene subset = capture_lighting_state(scene);
  if (subset.items.empty()) {
    if (err) *err = "the scene has no lighting items to capture";
    return false;
  }
  if (out) {
    out->name = name.empty() ? "Lighting rig" : name;
    out->description.clear();
    out->scene_text = subset.dump_to_text();
  }
  return true;
}

namespace {

bool validate_rig_scene(const Scene& subset, std::string* err) {
  for (const Item& item : subset.items) {
    if (!is_lighting_item(item.type)) {
      if (err) *err = "rig contains non-lighting item '" + item.name + "' (" +
                      item.type + ")";
      return false;
    }
  }
  for (const Link& link : subset.links) {
    if (!subset.get(link.from.id) || !subset.get(link.to.id)) {
      if (err) *err = "rig link references an item outside the rig";
      return false;
    }
  }
  return true;
}

}  // namespace

bool apply_light_rig(Scene* scene, const LightRig& rig, std::string* err) {
  if (!scene) {
    if (err) *err = "no scene";
    return false;
  }
  Scene parsed;
  std::string parse_error;
  if (!parsed.parse_from_text(rig.scene_text, &parse_error)) {
    if (err) *err = "rig parse error: " + parse_error;
    return false;
  }
  if (!validate_rig_scene(parsed, err)) return false;
  return restore_lighting_state(scene, parsed, err);
}

std::string rig_dump_text(const LightRig& rig) {
  json::Value root;
  root.kind = json::Value::kObject;
  auto str = [](const std::string& s) {
    auto v = std::make_shared<json::Value>();
    v->kind = json::Value::kString;
    v->str = s;
    return v;
  };
  auto num = [](double n) {
    auto v = std::make_shared<json::Value>();
    v->kind = json::Value::kNumber;
    v->num = n;
    return v;
  };
  root.obj.emplace_back("format", str("tetopath-light-rig"));
  root.obj.emplace_back("version", num(1));
  root.obj.emplace_back("name", str(rig.name));
  if (!rig.description.empty())
    root.obj.emplace_back("description", str(rig.description));

  std::string scene_error;
  auto parsed = json::parse(rig.scene_text, &scene_error);
  if (parsed && parsed->kind == json::Value::kObject) {
    root.obj.emplace_back("scene", parsed);
  } else {
    // Preserve a malformed payload verbatim so the failure is visible on load
    // instead of silently writing an empty rig.
    root.obj.emplace_back("sceneText", str(rig.scene_text));
  }
  return json::dump(root);
}

bool rig_parse_text(const std::string& text, LightRig* out, std::string* err) {
  std::string parse_error;
  auto root = json::parse(text, &parse_error);
  if (!root || root->kind != json::Value::kObject) {
    if (err) *err = parse_error.empty() ? "not a JSON object" : parse_error;
    return false;
  }
  const std::string format = root->s("format");
  LightRig rig;
  if (format == "tetopath-light-rig") {
    rig.name = root->s("name");
    rig.description = root->s("description");
    auto scene = root->at("scene");
    if (!scene || scene->kind != json::Value::kObject) {
      if (err) *err = "rig has no scene object";
      return false;
    }
    rig.scene_text = json::dump(*scene);
  } else if (format == "tetopath-scene") {
    rig.scene_text = text;
    rig.name = "Imported rig";
  } else {
    if (err) *err = "wrong format tag '" + format + "'";
    return false;
  }

  Scene parsed;
  std::string scene_error;
  if (!parsed.parse_from_text(rig.scene_text, &scene_error)) {
    if (err) *err = "rig scene parse error: " + scene_error;
    return false;
  }
  if (!validate_rig_scene(parsed, err)) return false;
  if (parsed.items.empty()) {
    if (err) *err = "rig has no lighting items";
    return false;
  }
  if (rig.name.empty()) rig.name = "Imported rig";
  if (out) *out = std::move(rig);
  return true;
}

bool save_light_rig(const LightRig& rig, const std::string& path,
                    std::string* err) {
  if (path.empty()) {
    if (err) *err = "empty rig path";
    return false;
  }
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    if (err) *err = "could not open '" + path + "' for writing";
    return false;
  }
  const std::string text = rig_dump_text(rig);
  file.write(text.data(), std::streamsize(text.size()));
  if (!file) {
    if (err) *err = "could not write '" + path + "'";
    return false;
  }
  return true;
}

bool load_light_rig(const std::string& path, LightRig* out, std::string* err) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    if (err) *err = "could not open '" + path + "'";
    return false;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  return rig_parse_text(buffer.str(), out, err);
}

// ── History ────────────────────────────────────────────────────────────────

LightingHistory::LightingHistory(const Scene* scene) {
  if (scene) reset(*scene);
}

void LightingHistory::reset(const Scene& scene) {
  stack_.clear();
  stack_.push_back(capture_lighting_state(scene));
  index_ = 0;
}

void LightingHistory::set_limit(size_t limit) {
  limit_ = std::max<size_t>(2, limit);
  while (stack_.size() > limit_) {
    stack_.erase(stack_.begin());
    if (index_ > 0) --index_;
  }
}

bool LightingHistory::record(const Scene& scene) {
  if (stack_.empty()) {
    reset(scene);
    return true;
  }
  Scene snapshot = capture_lighting_state(scene);
  const std::string text = snapshot.dump_to_text();
  if (index_ < stack_.size() &&
      stack_[index_].dump_to_text() == text)
    return false;
  stack_.erase(stack_.begin() + std::ptrdiff_t(index_ + 1), stack_.end());
  stack_.push_back(std::move(snapshot));
  index_ = stack_.size() - 1;
  if (stack_.size() > limit_) {
    stack_.erase(stack_.begin());
    --index_;
  }
  return true;
}

bool LightingHistory::undo(Scene* scene) {
  if (!scene || stack_.empty()) return false;
  Scene now = capture_lighting_state(*scene);
  if (stack_[index_].dump_to_text() != now.dump_to_text()) {
    stack_.erase(stack_.begin() + std::ptrdiff_t(index_ + 1), stack_.end());
    stack_.push_back(std::move(now));
    if (stack_.size() > limit_) {
      stack_.erase(stack_.begin());
    }
    index_ = stack_.size() - 1;
  }
  if (index_ == 0) return false;
  std::string err;
  if (!restore_lighting_state(scene, stack_[index_ - 1], &err)) return false;
  --index_;
  return true;
}

bool LightingHistory::redo(Scene* scene) {
  if (!scene || index_ + 1 >= stack_.size()) return false;
  std::string err;
  if (!restore_lighting_state(scene, stack_[index_ + 1], &err)) return false;
  ++index_;
  return true;
}

// ── Diagnostics ────────────────────────────────────────────────────────────

const std::vector<std::string>& unsupported_lighting_features() {
  static const std::vector<std::string> features = {
      "Shadow-map resolution/quality: this renderer is a ray tracer. "
      "Shadow samples and softness are real controls; there is no shadow map "
      "whose resolution could be set.",
      "Contact shadows: not implemented. Screen-space contact shadows are a "
      "separate pass and no control pretends to have them.",
      "Per-light indirect attribution: global illumination is path-traced and "
      "not attributed to individual lights; debug views show direct/indirect, "
      "not per-light indirect.",
      "Negative radiometric fill: blockers model flags by visibility. There is "
      "no subtractive light that removes energy.",
      "Metal light linking and blockers: CPU-only today. The Auto backend "
      "falls back to CPU instead of rendering a different image.",
      "Metal analytic-light ceiling: 16 lights in one frame. Scenes above the "
      "ceiling fail loudly on Metal and render on the CPU.",
  };
  return features;
}

LightingReport inspect_lighting(const Scene& scene, bool metal_backend) {
  LightingReport report;
  int include_exclude = 0;
  int analytic = 0;
  for (const Item& item : scene.items) {
    if (is_light_type(item.type)) {
      ++report.light_items;
      const LightKind kind = kind_of(item.type);
      switch (kind) {
        case LightKind::kPoint: ++report.point; ++analytic; break;
        case LightKind::kSpot: ++report.spot; ++analytic; break;
        case LightKind::kDirectional: ++report.directional; ++analytic; break;
        case LightKind::kArea: ++report.area; ++analytic; break;
        case LightKind::kEmissive: ++report.emissive; ++analytic; break;
        case LightKind::kSun: ++report.sun; break;
      }
      if (scene.eval_bool(item, "enabled", true)) ++report.enabled;
      else ++report.disabled;
      if (scene.eval_bool(item, "solo", false)) ++report.solo;
      if (!scene.eval_string(item, "include", "").empty() ||
          !scene.eval_string(item, "exclude", "").empty())
        ++include_exclude;
    } else if (item.type == "LightBlocker") {
      ++report.blockers;
    } else if (item.type == "LightGroup") {
      ++report.groups;
    } else if (item.type == "SkyLight") {
      report.has_environment = true;
      report.has_hdri = !scene.eval_string(item, "environment", "").empty();
      const Channel* horizon = item.find("horizonColor");
      const bool four_color = item.find("zenithColor") != nullptr ||
                              item.find("nadirColor") != nullptr;
      const Vec3 tint = scene.eval_vec3(item, "tint", {1, 1, 1});
      report.environment_advanced =
          report.has_hdri || scene.eval_bool(item, "proceduralSky", false) ||
          scene.eval_float(item, "rotation", 0.0) != 0.0 ||
          tint.x != 1.0 || tint.y != 1.0 || tint.z != 1.0 ||
          !scene.eval_bool(item, "backgroundVisible", true) ||
          scene.eval_float(item, "backgroundIntensity", 1.0) != 1.0 ||
          horizon != nullptr || four_color;
    }
  }

  if (report.enabled == 0 && report.light_items > 0)
    report.warnings.push_back(
        "All lights are disabled; only the environment contributes illumination.");
  if (report.solo > 0)
    report.warnings.push_back(
        "Solo is active: only soloed lights contribute (the environment stays on).");
  if (metal_backend && analytic > 16)
    report.warnings.push_back(
        "Metal supports at most 16 analytic lights; this scene has " +
        std::to_string(analytic) + ". Auto falls back to the CPU backend.");
  if (metal_backend && include_exclude > 0)
    report.warnings.push_back(
        "Light linking is CPU-only; Metal rejects linked lights so Auto falls "
        "back to the CPU backend.");
  if (metal_backend && report.blockers > 0)
    report.warnings.push_back(
        "Shadow blockers are CPU-only; Metal rejects them so Auto falls back "
        "to the CPU backend.");
  report.unsupported = unsupported_lighting_features();
  return report;
}

int analytic_light_count(const EnginePlan& plan) {
  return int(plan.lights.size());
}

}  // namespace tetopath
