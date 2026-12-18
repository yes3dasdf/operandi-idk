// tetopath — kernel-settings form model (Phase 5c). See docs/design/01-ui.md.
#include "tetopath/settings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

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

std::string trim_lower(const std::string& s) {
  size_t begin = 0, end = s.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(s[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
  std::string out;
  out.reserve(end - begin);
  for (size_t i = begin; i < end; ++i)
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(s[i]))));
  return out;
}

double clamp_number(double v, const KnobDef& def) {
  return std::min(def.max, std::max(def.min, v));
}

const std::vector<KnobDef>& build_catalog() {
  static const std::vector<KnobDef> catalog = [] {
    std::vector<KnobDef> v;
    auto add = [&](const char* channel, const char* label, const char* section,
                   KnobKind kind) -> KnobDef& {
      KnobDef d;
      d.channel = channel;
      d.label = label;
      d.section = section;
      d.kind = kind;
      v.push_back(std::move(d));
      return v.back();
    };

    KnobDef& mode = add("mode", "Mode", "Transport", KnobKind::kEnum);
    mode.read_only = true;
    mode.options = {"PathTracing"};
    mode.default_value = cstring("PathTracing");
    mode.help =
        "Transport program. PathTracing only; DirectLighting and InfoChannel "
        "are reserved and fail loudly.";

    KnobDef& spp = add("spp", "Samples per pixel", "Sampling", KnobKind::kInt);
    spp.min = 0.0;
    spp.max = 1000000.0;
    spp.step = 1.0;
    spp.default_value = cint(0);
    spp.help = "Per-pixel sample cap; 0 uses the CLI/default budget (4).";

    KnobDef& depth = add("maxDepth", "Max depth", "Sampling", KnobKind::kInt);
    depth.min = 1.0;
    depth.max = 8.0;
    depth.step = 1.0;
    depth.default_value = cint(2);
    depth.help = "Primary path bounce budget (1..8).";

    auto add_depth_budget = [&](const char* channel, const char* label,
                                const char* help) {
      KnobDef& d = add(channel, label, "Sampling", KnobKind::kInt);
      d.min = -1.0;
      d.max = 8.0;
      d.step = 1.0;
      d.default_value = cint(-1);
      d.help = help;
    };
    add_depth_budget(
        "maxDiffuseDepth", "Max diffuse depth",
        "Diffuse-bounce budget. -1 inherits maxDepth; 0 keeps the primary "
        "hit lit but stops diffuse continuations.");
    add_depth_budget(
        "maxGlossyDepth", "Max glossy depth",
        "Glossy (rough non-delta) bounce budget. -1 inherits maxDepth.");
    add_depth_budget(
        "maxSpecularDepth", "Max specular depth",
        "Delta specular/refraction budget, including the glass interior "
        "exit. -1 inherits maxDepth.");
    KnobDef& rr_power =
        add("pathTerminationPower", "Path termination power", "Sampling",
            KnobKind::kFloat);
    rr_power.min = 0.0;
    rr_power.max = 4.0;
    rr_power.step = 0.05;
    rr_power.default_value = cfloat(0.0);
    rr_power.help =
        "Shaped Russian-roulette exponent: continuation probability is "
        "clamp(luminance^power, 0.05, 1). 0 disables it and consumes no RNG "
        "draw, so the historical sample stream stays bit-identical.";

    KnobDef& adaptive =
        add("adaptive", "Adaptive sampling", "Sampling", KnobKind::kBool);
    adaptive.default_value = cbool(false);
    adaptive.help = "Per-pixel luminance variance gate.";

    KnobDef& strength = add("adaptiveStrength", "Adaptive strength",
                            "Sampling", KnobKind::kPercent);
    strength.min = 0.02;
    strength.max = 1.0;
    strength.step = 0.01;
    strength.default_value = cpercent(0.33);
    strength.help = "Target relative standard error of luminance.";

    KnobDef& min_samples = add("adaptiveMinSamples", "Min samples", "Sampling",
                               KnobKind::kInt);
    min_samples.min = 2.0;
    min_samples.max = 1000000.0;
    min_samples.step = 1.0;
    min_samples.default_value = cint(16);
    min_samples.help = "Samples a pixel receives before the gate may stop it.";

    KnobDef& cone = add("rayConeFiltering", "Ray-cone filtering", "Sampling",
                        KnobKind::kBool);
    cone.default_value = cbool(false);
    cone.help =
        "Filter minified image textures with the ray footprint's mip level. "
        "GPU-only: the CPU oracle samples level 0, so enabling it is a "
        "bounded filtering delta.";

    // Neural radiance cache (docs/design/43 §5). The three channels mirror the
    // reference product's public knobs. The CPU oracle implements them; the
    // Metal backend rejects an enabled cache loudly, so this is not a placebo.
    KnobDef& nrc =
        add("nrc.enabled", "Neural radiance cache", "Neural", KnobKind::kBool);
    nrc.default_value = cbool(false);
    nrc.help =
        "Train a small MLP from path suffixes and query it at diffuse "
        "bounces. CPU oracle only in this build; off keeps every image "
        "bit-identical.";

    KnobDef& nrc_spp =
        add("nrc.warmup_spp", "NRC warm-up spp", "Neural", KnobKind::kInt);
    nrc_spp.min = 1.0;
    nrc_spp.max = 1000000.0;
    nrc_spp.step = 1.0;
    nrc_spp.default_value = cint(64);
    nrc_spp.help =
        "Samples per pixel traced completely to train the cache before it is "
        "queried. At least one when the cache is enabled.";

    KnobDef& nrc_online = add("nrc.online_training", "NRC online training",
                              "Neural", KnobKind::kBool);
    nrc_online.default_value = cbool(false);
    nrc_online.help =
        "Keep training after warm-up. The reference product defaults this off "
        "because online updates are unstable and can shift colour.";

    // Light importance sampling (docs/design/43 §4, S1). The "AI light" half
    // is statistics, not a network: observed per-light contribution luminance
    // feeds an EMA and the sampling CDF. `uniform` keeps the historical power
    // table and is the default; below kLightVoteMinLights both modes are
    // byte-identical.
    KnobDef& light_sampling = add("light.sampling", "Light sampling",
                                  "Lighting", KnobKind::kEnum);
    light_sampling.options = {"uniform", "ai"};
    light_sampling.default_value = cstring("uniform");
    light_sampling.help =
        "uniform keeps the power CDF; ai folds observed per-light contribution "
        "luminance into the sampling CDF. Below 16 lights the two modes are "
        "byte-identical.";

    KnobDef& light_update = add("light.ai_update", "AI light updates",
                                "Lighting", KnobKind::kBool);
    light_update.default_value = cbool(true);
    light_update.help =
        "Keep rebuilding the ai vote CDF from each batch after the warm-up; "
        "off freezes it after the first rebuild. Inert when light.sampling "
        "is uniform.";

    KnobDef& light_strength = add("light.ai_update_strength",
                                  "AI light update strength", "Lighting",
                                  KnobKind::kPercent);
    light_strength.min = 0.01;
    light_strength.max = 1.0;
    light_strength.step = 0.01;
    light_strength.default_value = cpercent(0.25);
    light_strength.help =
        "EMA weight of one batch's observations; smaller is more stable.";

    KnobDef& gi = add("giClamp", "GI clamp", "GI", KnobKind::kBool);
    gi.default_value = cbool(false);
    gi.help = "Clamp indirect radiance per sample.";

    KnobDef& gi_value =
        add("giClampValue", "GI clamp value", "GI", KnobKind::kFloat);
    gi_value.min = 0.01;
    gi_value.max = 100.0;
    gi_value.step = 0.01;
    gi_value.default_value = cfloat(1.0);
    gi_value.help = "Indirect radiance clamp magnitude.";

    KnobDef& firefly =
        add("clampFirefly", "Firefly clamp", "GI", KnobKind::kFloat);
    firefly.min = 0.0;
    firefly.max = 1000.0;
    firefly.step = 0.1;
    firefly.default_value = cfloat(0.0);
    firefly.help =
        "Absolute linear luminance ceiling per path sample; 0 disables it. "
        "Distinct from the indirect-only GI clamp.";

    KnobDef& exposure =
        add("exposure", "Exposure", "Film", KnobKind::kFloat);
    exposure.min = 0.05;
    exposure.max = 20.0;
    exposure.step = 0.05;
    exposure.default_value = cfloat(1.0);
    exposure.help = "Linear multiplier before display.";

    KnobDef& display = add("display", "Display", "Film", KnobKind::kEnum);
    display.options = {"sRGB", "ACES", "Linear", "sRGB709", "Filmic", "AgX"};
    display.default_value = cstring("sRGB");
    display.help = "Display transform applied to the beauty pass.";

    KnobDef& dither = add("dither", "Dither", "Film", KnobKind::kBool);
    dither.default_value = cbool(false);
    dither.help = "Ordered dither gate at display quantization.";

    KnobDef& dither_strength =
        add("ditherStrength", "Dither strength", "Film", KnobKind::kFloat);
    dither_strength.min = 0.0;
    dither_strength.max = 1.0;
    dither_strength.step = 0.01;
    dither_strength.default_value = cfloat(1.0);
    dither_strength.help = "Dither amount when enabled (0..1).";

    return v;
  }();
  return catalog;
}

}  // namespace

const std::vector<KnobDef>& kernel_knob_defs() { return build_catalog(); }

const KnobDef* find_knob(const std::string& channel) {
  for (const KnobDef& def : kernel_knob_defs())
    if (def.channel == channel) return &def;
  return nullptr;
}

int knob_option_index(const KnobDef& def, const std::string& value) {
  const std::string wanted = trim_lower(value);
  for (size_t i = 0; i < def.options.size(); ++i)
    if (trim_lower(def.options[i]) == wanted) return int(i);
  return -1;
}

const Item* KernelForm::item() const {
  return scene_ ? scene_->find_first("KernelSettings") : nullptr;
}

bool KernelForm::linked(const std::string& channel) const {
  const Item* it = item();
  return it && scene_->link_into(OutRef{it->id, channel}) != nullptr;
}

bool KernelForm::read(const KnobDef& def, Channel* out) const {
  const Item* it = item();
  if (!it || !out) return false;
  Channel value;
  switch (def.kind) {
    case KnobKind::kBool:
      value.type = Channel::kBool;
      value.b = scene_->eval_bool(*it, def.channel, def.default_value.b);
      break;
    case KnobKind::kInt:
      value.type = Channel::kInt;
      value.i = scene_->eval_int(*it, def.channel, def.default_value.i);
      break;
    case KnobKind::kFloat:
      value.type = Channel::kFloat;
      value.f = scene_->eval_float(*it, def.channel, def.default_value.f);
      break;
    case KnobKind::kPercent:
      value.type = Channel::kPercent;
      value.f = scene_->eval_float(*it, def.channel, def.default_value.f);
      break;
    case KnobKind::kEnum: {
      const std::string raw =
          scene_->eval_string(*it, def.channel, def.default_value.s);
      const int index = knob_option_index(def, raw);
      value.type = Channel::kString;
      value.s = index >= 0 ? def.options[size_t(index)] : raw;
      break;
    }
  }
  *out = value;
  return true;
}

bool KernelForm::read(const std::string& channel, Channel* out) const {
  const KnobDef* def = find_knob(channel);
  return def ? read(*def, out) : false;
}

KnobEdit KernelForm::write(const std::string& channel, const Channel& value,
                           Channel* stored) {
  const KnobDef* def = find_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  if (!scene_) return KnobEdit::kNoScene;
  Item* it = scene_->find_first("KernelSettings");
  if (!it) return KnobEdit::kNoScene;
  if (def->read_only) return KnobEdit::kReadOnly;
  if (scene_->link_into(OutRef{it->id, channel}) != nullptr)
    return KnobEdit::kLinked;

  Channel out;
  switch (def->kind) {
    case KnobKind::kBool:
      out.type = Channel::kBool;
      out.b = value.type == Channel::kBool
                  ? value.b
                  : (value.type == Channel::kInt ? value.i != 0 : value.f != 0.0);
      break;
    case KnobKind::kInt: {
      const double raw =
          value.type == Channel::kInt ? double(value.i) : value.f;
      if (!std::isfinite(raw)) return KnobEdit::kOutOfRange;
      const double clamped = clamp_number(raw, *def);
      out.type = Channel::kInt;
      out.i = static_cast<long long>(std::llround(clamped));
      out.i = std::min(static_cast<long long>(std::llround(def->max)),
                       std::max(static_cast<long long>(std::llround(def->min)),
                                out.i));
      break;
    }
    case KnobKind::kFloat:
    case KnobKind::kPercent: {
      const double raw =
          value.type == Channel::kInt ? double(value.i) : value.f;
      if (!std::isfinite(raw)) return KnobEdit::kOutOfRange;
      out.type = def->kind == KnobKind::kPercent ? Channel::kPercent
                                                 : Channel::kFloat;
      out.f = clamp_number(raw, *def);
      break;
    }
    case KnobKind::kEnum: {
      const int index = knob_option_index(*def, value.s);
      if (index < 0) return KnobEdit::kOutOfRange;
      out.type = Channel::kString;
      out.s = def->options[size_t(index)];
      break;
    }
  }

  it->channel(channel) = out;
  if (stored) *stored = out;
  return KnobEdit::kOk;
}

KnobEdit KernelForm::write_bool(const std::string& channel, bool value,
                                Channel* stored) {
  Channel c;
  c.type = Channel::kBool;
  c.b = value;
  return write(channel, c, stored);
}

KnobEdit KernelForm::write_number(const std::string& channel, double value,
                                  Channel* stored) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = value;
  return write(channel, c, stored);
}

KnobEdit KernelForm::write_string(const std::string& channel,
                                  const std::string& value, Channel* stored) {
  Channel c;
  c.type = Channel::kString;
  c.s = value;
  return write(channel, c, stored);
}

KnobEdit KernelForm::reset(const std::string& channel, Channel* stored) {
  const KnobDef* def = find_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(channel, def->default_value, stored);
}

int KernelForm::reset_all() {
  int written = 0;
  for (const KnobDef& def : kernel_knob_defs()) {
    if (def.read_only || linked(def.channel)) continue;
    if (write(def.channel, def.default_value) == KnobEdit::kOk) ++written;
  }
  return written;
}

}  // namespace tetopath
