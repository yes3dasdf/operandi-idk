// tetopath — render-camera form model. See docs/design/25-render-camera.md.
#include "tetopath/camera.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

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
  c.type = Channel::kColor;
  c.v = v;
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

double clamp_number(double v, const CameraKnobDef& def) {
  return std::min(def.max, std::max(def.min, v));
}

bool is_vector(const Channel& c) {
  return c.type == Channel::kColor || c.type == Channel::kVec3;
}

const std::vector<CameraKnobDef>& build_catalog() {
  static const std::vector<CameraKnobDef> catalog = [] {
    std::vector<CameraKnobDef> v;
    auto add = [&](const char* channel, const char* label, const char* section,
                   CameraKnobKind kind) -> CameraKnobDef& {
      CameraKnobDef d;
      d.channel = channel;
      d.label = label;
      d.section = section;
      d.kind = kind;
      v.push_back(std::move(d));
      return v.back();
    };

    CameraKnobDef& projection =
        add("projection", "Projection", "Camera", CameraKnobKind::kEnum);
    projection.options = {"Perspective", "Orthographic"};
    projection.default_value = cstring("Perspective");
    projection.help =
        "Perspective uses focal length + sensor; orthographic uses orthoWidth "
        "and ignores depth of field.";

    CameraKnobDef& pos = add("position", "Position", "Framing",
                             CameraKnobKind::kVec3);
    pos.min = -10000.0;
    pos.max = 10000.0;
    pos.step = 0.1;
    pos.default_value = cvec3({0.0, 1.2, 4.5});
    pos.help = "World-space eye position (metres).";

    CameraKnobDef& target = add("target", "Target", "Framing",
                                CameraKnobKind::kVec3);
    target.min = -10000.0;
    target.max = 10000.0;
    target.step = 0.1;
    target.default_value = cvec3({0.0, 0.5, 0.0});
    target.help = "World-space aim point; must differ from position.";

    CameraKnobDef& up = add("up", "Up hint", "Framing", CameraKnobKind::kVec3);
    up.min = -1.0;
    up.max = 1.0;
    up.step = 0.05;
    up.default_value = cvec3({0.0, 1.0, 0.0});
    up.help =
        "Up hint, not required to be unit or perpendicular. A hint parallel "
        "to the view is a plan error (no silent NaN basis).";

    CameraKnobDef& focal = add("focalLength", "Focal length", "Lens",
                               CameraKnobKind::kFloat);
    focal.min = 1.0;
    focal.max = 2000.0;
    focal.step = 1.0;
    focal.default_value = cfloat(35.0);
    focal.help =
        "Physical focal length in millimetres. Authoritative with filmWidth.";

    CameraKnobDef& film = add("filmWidth", "Film width", "Lens",
                              CameraKnobKind::kFloat);
    film.min = 1.0;
    film.max = 100.0;
    film.step = 0.5;
    film.default_value = cfloat(36.0);
    film.help =
        "Sensor width in millimetres. Vertical FOV is derived with the image "
        "aspect ratio.";

    CameraKnobDef& pixel_aspect =
        add("pixelAspectRatio", "Pixel aspect", "Lens", CameraKnobKind::kFloat);
    pixel_aspect.min = 0.01;
    pixel_aspect.max = 100.0;
    pixel_aspect.step = 0.01;
    pixel_aspect.default_value = cfloat(1.0);
    pixel_aspect.help =
        "X:Y ratio of a single pixel. Values above 1 stretch the horizontal "
        "film coverage; the vertical FOV stays fixed.";

    CameraKnobDef& fstop = add("fStop", "F-stop", "Lens",
                               CameraKnobKind::kFloat);
    fstop.min = 0.0;
    fstop.max = 256.0;
    fstop.step = 0.1;
    fstop.default_value = cfloat(0.0);
    fstop.help = "0 = pinhole; > 0 enables the thin-lens aperture.";

    CameraKnobDef& focus = add("focusDistance", "Focus distance", "Lens",
                               CameraKnobKind::kFloat);
    focus.min = 0.001;
    focus.max = 10000.0;
    focus.step = 0.1;
    focus.default_value = cfloat(4.5);
    focus.help = "Distance along the view axis to the focus plane, in metres.";

    CameraKnobDef& distortion = add("lensDistortion", "Lens distortion",
                                    "Lens", CameraKnobKind::kFloat);
    distortion.min = -1.0;
    distortion.max = 1.0;
    distortion.step = 0.01;
    distortion.default_value = cfloat(0.0);
    distortion.help =
        "Radial film-plane warp: positive = barrel, negative = pincushion, "
        "0 = rectilinear.";

    CameraKnobDef& near_clip = add("nearClipDepth", "Near clip depth",
                                   "Clipping", CameraKnobKind::kFloat);
    near_clip.min = 0.0;
    near_clip.max = 1.0e6;
    near_clip.step = 0.01;
    near_clip.default_value = cfloat(0.0);
    near_clip.help =
        "Distance along the view axis to the near clipping plane, in metres. "
        "0 disables near clipping.";

    CameraKnobDef& far_clip = add("farClipDepth", "Far clip depth", "Clipping",
                                  CameraKnobKind::kFloat);
    far_clip.min = 0.0;
    far_clip.max = 1.0e9;
    far_clip.step = 1.0;
    far_clip.default_value = cfloat(0.0);
    far_clip.help =
        "Distance along the view axis to the far clipping plane, in metres. "
        "0 disables far clipping.";

    CameraKnobDef& vig_distance =
        add("opticalVignetteDistance", "Optical vignette distance", "Clipping",
            CameraKnobKind::kFloat);
    vig_distance.min = 0.0;
    vig_distance.max = 1.0e6;
    vig_distance.step = 0.01;
    vig_distance.default_value = cfloat(0.0);
    vig_distance.help =
        "Distance from the lens to the barrel opening, in metres. 0 with "
        "scale 1 disables the vignette.";

    CameraKnobDef& vig_scale =
        add("opticalVignetteScale", "Optical vignette scale", "Clipping",
            CameraKnobKind::kFloat);
    vig_scale.min = 0.0;
    vig_scale.max = 100.0;
    vig_scale.step = 0.01;
    vig_scale.default_value = cfloat(1.0);
    vig_scale.help =
        "Barrel opening radius relative to the aperture radius (1 = same "
        "size).";

    CameraKnobDef& seidel = add("seidelAberrations", "Seidel aberrations",
                                "Aberrations", CameraKnobKind::kBool);
    seidel.default_value = cbool(false);
    seidel.help =
        "Master switch for the third-order aberration set (spherical, coma, "
        "astigmatism, field curvature). Requires depth of field.";

    auto add_aberration = [&](const char* channel, const char* label,
                              const char* help) {
      CameraKnobDef& d =
          add(channel, label, "Aberrations", CameraKnobKind::kFloat);
      d.min = -1.0;
      d.max = 1.0;
      d.step = 0.01;
      d.default_value = cfloat(0.0);
      d.help = help;
      return d;
    };
    add_aberration("sphericalAberration", "Spherical aberration",
                   "On-axis halo: marginal rays focus closer to the lens. "
                   "0 = neutral.");
    add_aberration("coma", "Coma",
                   "Comet-shaped off-axis bokeh growing with field radius. "
                   "0 = neutral.");
    add_aberration("astigmatism", "Astigmatism",
                   "Tangential and sagittal rays focus at different "
                   "distances (elliptical bokeh). 0 = neutral.");
    add_aberration("fieldCurvature", "Field curvature",
                   "Petzval-like focus shift; +1 pulls the image corner to "
                   "half the axial focus distance. 0 = neutral.");

    CameraKnobDef& shift_x = add("lensShiftX", "Lens shift X", "Framing",
                                 CameraKnobKind::kFloat);
    shift_x.min = -2.0;
    shift_x.max = 2.0;
    shift_x.step = 0.01;
    shift_x.default_value = cfloat(0.0);
    shift_x.help = "Horizontal framing offset as a fraction of image width.";

    CameraKnobDef& shift_y = add("lensShiftY", "Lens shift Y", "Framing",
                                 CameraKnobKind::kFloat);
    shift_y.min = -2.0;
    shift_y.max = 2.0;
    shift_y.step = 0.01;
    shift_y.default_value = cfloat(0.0);
    shift_y.help = "Vertical framing offset as a fraction of image height.";

    CameraKnobDef& perspective =
        add("perspectiveCorrection", "Perspective correction", "Framing",
            CameraKnobKind::kBool);
    perspective.default_value = cbool(false);
    perspective.help =
        "Levels the projection axis against the up hint so vertical lines "
        "stay parallel, then shifts vertically to keep the target centered. "
        "Ignored in Orthographic mode.";

    CameraKnobDef& ortho = add("orthoWidth", "Ortho width", "Framing",
                               CameraKnobKind::kFloat);
    ortho.min = 0.01;
    ortho.max = 10000.0;
    ortho.step = 0.1;
    ortho.default_value = cfloat(5.0);
    ortho.help = "World units across the image width in Orthographic mode.";

    CameraKnobDef& ap_aspect = add("apertureAspect", "Aperture aspect",
                                   "Aperture shape", CameraKnobKind::kFloat);
    ap_aspect.min = 0.1;
    ap_aspect.max = 10.0;
    ap_aspect.step = 0.05;
    ap_aspect.default_value = cfloat(1.0);
    ap_aspect.help = "X:Y lens-disc ratio (anamorphic bokeh).";

    CameraKnobDef& ap_blades = add("apertureBlades", "Blades",
                                   "Aperture shape", CameraKnobKind::kInt);
    ap_blades.min = 0.0;
    ap_blades.max = 64.0;
    ap_blades.step = 3.0;
    ap_blades.default_value = cint(0);
    ap_blades.help = "0 = circular aperture; 3..64 = regular polygon.";

    CameraKnobDef& ap_rot = add("apertureRotation", "Blade rotation",
                                "Aperture shape", CameraKnobKind::kFloat);
    ap_rot.min = 0.0;
    ap_rot.max = 360.0;
    ap_rot.step = 1.0;
    ap_rot.default_value = cfloat(0.0);
    ap_rot.help = "Polygon rotation in degrees.";

    CameraKnobDef& ap_round = add("apertureRoundedness", "Roundedness",
                                  "Aperture shape", CameraKnobKind::kPercent);
    ap_round.min = 0.0;
    ap_round.max = 1.0;
    ap_round.step = 0.01;
    ap_round.default_value = cpercent(0.0);
    ap_round.help = "Blend the polygon toward a circle (0 = polygon, 1 = circle).";

    CameraKnobDef& ap_edge = add("apertureEdge", "Edge softness",
                                 "Aperture shape", CameraKnobKind::kFloat);
    ap_edge.min = 0.0;
    ap_edge.max = 1.0;
    ap_edge.step = 0.01;
    ap_edge.default_value = cfloat(0.0);
    ap_edge.help = "Softens the aperture rim (0 = hard edge, 1 = fully soft).";

    CameraKnobDef& ap_obstruct =
        add("centralObstruction", "Central obstruction", "Aperture shape",
            CameraKnobKind::kFloat);
    ap_obstruct.min = 0.0;
    ap_obstruct.max = 0.99;
    ap_obstruct.step = 0.01;
    ap_obstruct.default_value = cfloat(0.0);
    ap_obstruct.help =
        "Catadioptric central mirror as a fraction of the aperture radius "
        "(donut bokeh). Only available on a circular aperture.";

    CameraKnobDef& realistic =
        add("realisticLens", "Realistic lens", "Realistic lens",
            CameraKnobKind::kBool);
    realistic.default_value = cbool(false);
    realistic.help =
        "Trace the primary rays through a real glass prescription. The lens "
        "supplies distortion, aberrations, and mechanical vignetting; the "
        "synthetic lensDistortion, Seidel set, and optical vignette must be "
        "off. Focal length comes from the prescription, not focalLength.";

    CameraKnobDef& preset =
        add("lensPreset", "Lens preset", "Realistic lens", CameraKnobKind::kEnum);
    preset.options = {"Off", "Petzval 100mm", "Petzval 85mm"};
    preset.default_value = cstring("Petzval 100mm");
    preset.help =
        "Glass prescription used when Realistic lens is on. The Petzval "
        "presets are 100 mm f/2.4 and its 85 mm scale; Off is a loud error "
        "while Realistic lens is on.";

    return v;
  }();
  return catalog;
}

}  // namespace

const std::vector<CameraKnobDef>& camera_knob_defs() { return build_catalog(); }

const CameraKnobDef* find_camera_knob(const std::string& channel) {
  for (const CameraKnobDef& def : camera_knob_defs())
    if (def.channel == channel) return &def;
  return nullptr;
}

const Item* CameraForm::kernel() const {
  return scene_ ? scene_->find_first("KernelSettings") : nullptr;
}

const Item* CameraForm::camera() const {
  if (!scene_) return nullptr;
  const Item* ks = kernel();
  const std::string wanted = ks ? scene_->eval_string(*ks, "camera", "") : "";
  if (wanted.empty()) return scene_->find_first("Camera");
  for (const Item& it : scene_->items)
    if (it.type == "Camera" && it.name == wanted) return &it;
  return nullptr;
}

const std::vector<const Item*> CameraForm::cameras() const {
  std::vector<const Item*> out;
  if (!scene_) return out;
  for (const Item& it : scene_->items)
    if (it.type == "Camera") out.push_back(&it);
  return out;
}

std::string CameraForm::selector() const {
  if (!scene_) return "";
  const Item* ks = kernel();
  return ks ? scene_->eval_string(*ks, "camera", "") : "";
}

bool CameraForm::linked(const std::string& channel) const {
  const Item* it = camera();
  return it && scene_->link_into(OutRef{it->id, channel}) != nullptr;
}

bool CameraForm::read(const CameraKnobDef& def, Channel* out) const {
  const Item* it = camera();
  if (!it || !out) return false;
  Channel value;
  switch (def.kind) {
    case CameraKnobKind::kBool:
      value.type = Channel::kBool;
      value.b = scene_->eval_bool(*it, def.channel, def.default_value.b);
      break;
    case CameraKnobKind::kInt:
      value.type = Channel::kInt;
      value.i = scene_->eval_int(*it, def.channel, def.default_value.i);
      break;
    case CameraKnobKind::kFloat:
      value.type = Channel::kFloat;
      value.f = scene_->eval_float(*it, def.channel, def.default_value.f);
      break;
    case CameraKnobKind::kPercent:
      value.type = Channel::kPercent;
      value.f = scene_->eval_float(*it, def.channel, def.default_value.f);
      break;
    case CameraKnobKind::kEnum: {
      const std::string raw =
          scene_->eval_string(*it, def.channel, def.default_value.s);
      const std::string wanted = trim_lower(raw);
      int index = -1;
      for (size_t i = 0; i < def.options.size(); ++i)
        if (trim_lower(def.options[i]) == wanted) index = int(i);
      value.type = Channel::kString;
      value.s = index >= 0 ? def.options[size_t(index)] : raw;
      break;
    }
    case CameraKnobKind::kVec3:
      value.type = Channel::kColor;
      value.v = scene_->eval_vec3(*it, def.channel, def.default_value.v);
      break;
  }
  *out = value;
  return true;
}

bool CameraForm::read(const std::string& channel, Channel* out) const {
  const CameraKnobDef* def = find_camera_knob(channel);
  return def ? read(*def, out) : false;
}

KnobEdit CameraForm::write(const std::string& channel, const Channel& value,
                           Channel* stored) {
  const CameraKnobDef* def = find_camera_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  if (!scene_) return KnobEdit::kNoScene;
  Item* it = const_cast<Item*>(camera());
  if (!it) return KnobEdit::kNoScene;
  if (def->read_only) return KnobEdit::kReadOnly;
  if (scene_->link_into(OutRef{it->id, channel}) != nullptr)
    return KnobEdit::kLinked;

  Channel out;
  switch (def->kind) {
    case CameraKnobKind::kBool:
      out.type = Channel::kBool;
      out.b = value.type == Channel::kBool
                  ? value.b
                  : (value.type == Channel::kInt ? value.i != 0 : value.f != 0.0);
      break;
    case CameraKnobKind::kInt: {
      const double raw =
          value.type == Channel::kInt ? double(value.i) : value.f;
      if (!std::isfinite(raw)) return KnobEdit::kOutOfRange;
      const double clamped = clamp_number(raw, *def);
      const long long rounded = static_cast<long long>(std::llround(clamped));
      if (channel == "apertureBlades" && (rounded == 1 || rounded == 2))
        return KnobEdit::kOutOfRange;
      out.type = Channel::kInt;
      out.i = rounded;
      break;
    }
    case CameraKnobKind::kFloat:
    case CameraKnobKind::kPercent: {
      const double raw =
          value.type == Channel::kInt ? double(value.i) : value.f;
      if (!std::isfinite(raw)) return KnobEdit::kOutOfRange;
      out.type = def->kind == CameraKnobKind::kPercent ? Channel::kPercent
                                                       : Channel::kFloat;
      out.f = clamp_number(raw, *def);
      break;
    }
    case CameraKnobKind::kEnum: {
      const std::string wanted = trim_lower(value.s);
      int index = -1;
      for (size_t i = 0; i < def->options.size(); ++i)
        if (trim_lower(def->options[i]) == wanted) index = int(i);
      if (index < 0) return KnobEdit::kOutOfRange;
      out.type = Channel::kString;
      out.s = def->options[size_t(index)];
      break;
    }
    case CameraKnobKind::kVec3: {
      if (is_vector(value)) {
        out.type = Channel::kColor;
        out.v = value.v;
      } else {
        out.type = Channel::kColor;
        out.v = Vec3{value.f, value.f, value.f};
      }
      out.v.x = clamp_number(out.v.x, *def);
      out.v.y = clamp_number(out.v.y, *def);
      out.v.z = clamp_number(out.v.z, *def);
      break;
    }
  }

  it->channel(channel) = out;
  if (stored) *stored = out;
  return KnobEdit::kOk;
}

KnobEdit CameraForm::write_bool(const std::string& channel, bool value,
                                Channel* stored) {
  Channel c;
  c.type = Channel::kBool;
  c.b = value;
  return write(channel, c, stored);
}

KnobEdit CameraForm::write_number(const std::string& channel, double value,
                                  Channel* stored) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = value;
  return write(channel, c, stored);
}

KnobEdit CameraForm::write_string(const std::string& channel,
                                  const std::string& value, Channel* stored) {
  Channel c;
  c.type = Channel::kString;
  c.s = value;
  return write(channel, c, stored);
}

KnobEdit CameraForm::write_vec3(const std::string& channel, const Vec3& value,
                                Channel* stored) {
  Channel c;
  c.type = Channel::kColor;
  c.v = value;
  return write(channel, c, stored);
}

KnobEdit CameraForm::select(const std::string& name, Channel* stored) {
  if (!scene_) return KnobEdit::kNoScene;
  Item* ks = scene_->find_first("KernelSettings");
  if (!ks) return KnobEdit::kNoScene;
  if (!name.empty()) {
    bool found = false;
    for (const Item& it : scene_->items)
      if (it.type == "Camera" && it.name == name) found = true;
    if (!found) return KnobEdit::kOutOfRange;
  }
  Channel c;
  c.type = Channel::kString;
  c.s = name;
  ks->channel("camera") = c;
  if (stored) *stored = c;
  return KnobEdit::kOk;
}

KnobEdit CameraForm::reset(const std::string& channel, Channel* stored) {
  const CameraKnobDef* def = find_camera_knob(channel);
  if (!def) return KnobEdit::kUnknownChannel;
  return write(channel, def->default_value, stored);
}

int CameraForm::reset_all() {
  int written = 0;
  for (const CameraKnobDef& def : camera_knob_defs()) {
    if (def.read_only || linked(def.channel)) continue;
    if (write(def.channel, def.default_value) == KnobEdit::kOk) ++written;
  }
  return written;
}

double CameraForm::vertical_fov(double aspect) const {
  Channel focal, film, fov;
  double focal_mm = 35.0, film_mm = 36.0;
  if (read("focalLength", &focal) &&
      (focal.type == Channel::kFloat || focal.type == Channel::kPercent))
    focal_mm = focal.f;
  if (read("filmWidth", &film) &&
      (film.type == Channel::kFloat || film.type == Channel::kPercent))
    film_mm = film.f;
  if (aspect <= 0.0) aspect = 1.0;
  if (focal_mm > 0.0 && film_mm > 0.0)
    return 2.0 * std::atan(film_mm / (2.0 * focal_mm) / aspect) * 180.0 /
           M_PI;
  if (read("fov", &fov)) return fov.f;
  return 39.0;
}

double CameraForm::aperture_diameter_mm() const {
  Channel focal, fstop;
  if (!read("focalLength", &focal) || !read("fStop", &fstop)) return 0.0;
  if (fstop.f <= 0.0 || focal.f <= 0.0) return 0.0;
  return focal.f / fstop.f;
}

}  // namespace tetopath
