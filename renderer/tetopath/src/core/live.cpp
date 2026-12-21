#include "tetopath/live.h"

#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>

namespace tetopath {

namespace {

// Domain tags keep the folds of different structures from colliding when the
// same bytes appear in different roles.
enum Domain : uint8_t {
  kDomainItem = 1,
  kDomainScene = 2,
  kDomainVersion = 3,
  kDomainLinks = 4,
  kDomainOutputs = 5,
  kDomainLink = 6,
  kDomainOutput = 7,
  kDomainOutputPass = 8,
  kDomainChannel = 9,
  // LM1 category folds (docs/design/59 §4.2).
  kDomainGeometry = 10,
  kDomainPlacement = 11,
  kDomainShading = 12,
  kDomainCamera = 13,
  kDomainLights = 14,
  kDomainSettings = 15,
  kDomainPost = 16,
  kDomainResolution = 17,
  kDomainUnknown = 18,
  // Folded MaterialX document contents (not their per-export locator).
  kDomainDocument = 19,
};

class Hash {
 public:
  void byte(uint8_t b) {
    h_ ^= b;
    h_ *= 1099511628211ull;  // FNV-1a 64
  }
  void u64(uint64_t v) {
    for (int i = 0; i < 8; ++i) byte(uint8_t(v >> (8 * i)));
  }
  void i64(int64_t v) { u64(static_cast<uint64_t>(v)); }
  void dbl(double v) {
    uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(v), "double is 64-bit");
    std::memcpy(&bits, &v, sizeof(bits));
    u64(bits);
  }
  void str(const std::string& s) {
    u64(s.size());
    for (unsigned char c : s) byte(c);
  }
  void tag(uint8_t t) { byte(t); }
  uint64_t value() const { return h_; }

 private:
  uint64_t h_ = 1469598103934665603ull;  // FNV offset basis
};

// A referenced document is a locator whose target moves between live exports
// (each export runs in its own directory). Fold the document's contents so an
// unchanged graph hashes identically while any real edit still changes the
// shading fold. Unreadable paths fall back to the locator itself.
std::string fold_document_text(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return path;
  std::ostringstream buffer;
  buffer << file.rdbuf();
  return buffer.str();
}

void fold_channel_value(Hash* h, const std::string& name, const Channel& c) {
  h->u64(uint64_t(c.type));
  if (c.type == Channel::kString && name == "materialxDocument") {
    h->tag(kDomainDocument);
    h->str(fold_document_text(c.s));
    return;
  }
  switch (c.type) {
    case Channel::kNull:
      break;
    case Channel::kBool:
      h->byte(c.b ? 1 : 0);
      break;
    case Channel::kInt:
      h->i64(c.i);
      break;
    case Channel::kFloat:
    case Channel::kPercent:
      h->dbl(c.f);
      break;
    case Channel::kString:
      h->str(c.s);
      break;
    case Channel::kColor:
    case Channel::kVec3:
      h->dbl(c.v.x);
      h->dbl(c.v.y);
      h->dbl(c.v.z);
      break;
  }
}

void fold_channel(Hash* h, const std::string& name, const Channel& c) {
  h->tag(kDomainChannel);
  h->str(name);
  fold_channel_value(h, name, c);
}

uint64_t fold_links(const std::vector<Link>& links) {
  Hash h;
  h.tag(kDomainLinks);
  h.u64(links.size());
  for (const Link& l : links) {
    h.tag(kDomainLink);
    h.u64(l.from.id);
    h.str(l.from.ch);
    h.u64(l.to.id);
    h.str(l.to.ch);
  }
  return h.value();
}

uint64_t fold_outputs(const std::vector<Output>& outputs) {
  Hash h;
  h.tag(kDomainOutputs);
  h.u64(outputs.size());
  for (const Output& o : outputs) {
    h.tag(kDomainOutput);
    h.str(o.name);
    h.str(o.file_path);
    h.byte(o.has_passes ? 1 : 0);
    h.u64(o.passes.size());
    for (const OutputPass& p : o.passes) {
      h.tag(kDomainOutputPass);
      h.str(p.channel);
      h.str(p.file_path);
      h.i64(p.samples);
    }
  }
  return h.value();
}

// LM1 category folding. A domain fold is a stream over item headers and the
// channels that belong to that domain, tagged so it cannot alias a different
// structure. A changed header (add/remove/rename) dirties every domain the
// item contributes to; that is deliberate over-invalidation, never under.
class DomainFold {
 public:
  explicit DomainFold(uint8_t tag) { h_.tag(tag); }

  void header(const Item& item) {
    h_.tag(kDomainItem);
    h_.u64(item.id);
    h_.str(item.type);
    h_.str(item.name);
  }

  void channel(const Item& item, const std::string& name, const Channel& c) {
    h_.tag(kDomainChannel);
    h_.u64(item.id);
    h_.str(name);
    fold_channel_value(&h_, name, c);
  }

  uint64_t value() const { return h_.value(); }

 private:
  Hash h_;
};

enum class ItemClass : uint8_t {
  kCamera,
  kShape,        // Sphere/Plane/MeshRef: geometry + placement + shading channels
  kVolume,       // render item with a payload, but no shape and no material
  kKernel,       // KernelSettings: settings + post + resolution channels
  kShading,      // material and shader-graph nodes
  kGeometryNode, // displacement-only nodes
  kLights,
  kPost,
  kUnknown,
};

enum class DomainId : uint8_t {
  kGeometry,
  kPlacement,
  kShading,
  kCamera,
  kLights,
  kSettings,
  kPost,
  kResolution,
  kUnknown,
};

ItemClass classify_item_class(const std::string& type) {
  if (type == "Camera" || type == "CameraRig") return ItemClass::kCamera;
  if (type == "KernelSettings") return ItemClass::kKernel;
  if (type == "Sphere" || type == "Plane" || type == "MeshRef" ||
      type == "OslSdf")
    return ItemClass::kShape;
  // A Volume is renderable but is neither a shape nor a material consumer:
  // it stays out of the shape predicates in library/material/nodegraph.
  if (type == "Volume") return ItemClass::kVolume;
  if (type == "SunLight" || type == "SkyLight" || type == "AreaLight" ||
      type == "PointLight" || type == "SpotLight" ||
      type == "DirectionalLight" || type == "EmissiveObject" ||
      type == "LightGroup" || type == "LightBlocker" ||
      type == "Environment") {
    return ItemClass::kLights;
  }
  // Every item the post stack consumes (`build_post_settings`): an edit to
  // any of them is a post-only republish over the retained film. WarpRgb and
  // the PC1/PC2/PC3/PC4 layers joined after this list was first written and
  // fell to kUnknown, which forces a full rebuild (kForce) for what should
  // be a display-only update.
  if (type == "Denoise" || type == "HotPixels" || type == "Clamp" ||
      type == "WarpRgb" || type == "Lut" || type == "Blur" ||
      type == "Sharpen" || type == "WhiteBalance" || type == "Curve" ||
      type == "Fog" || type == "Bloom" || type == "Glare" ||
      type == "ChromaAberration" || type == "Vignette" ||
      type == "LensFlare" || type == "Dither") {
    return ItemClass::kPost;
  }
  if (type == "Displacement") return ItemClass::kGeometryNode;
  if (type == "Material" || type == "MaterialOverride" ||
      type == "OslShader" || type.rfind("Tex", 0) == 0 ||
      type.rfind("Shader", 0) == 0 ||
      type == "FloatValue" || type == "IntValue" || type == "ColorValue" ||
      type == "Vec3Value" || type == "TransformValue" || type == "UvwProj" ||
      type == "RoundEdges" || type == "Emission" ||
      type == "MaterialOutput") {
    return ItemClass::kShading;
  }
  return ItemClass::kUnknown;
}

bool is_placement_channel(const std::string& name) {
  return name == "position" || name == "rotation" || name == "scale" ||
         name == "transform" || name == "translate" || name == "pivot" ||
         name == "worldMatrix";
}

bool is_geometry_channel(const std::string& name) {
  return name == "meshFile" || name == "subdivisionLevel" ||
         name == "smoothShading" || name == "radius" || name == "center" ||
         name == "y" || name == "z" || name == "size" || name == "width" ||
         name == "height" || name == "depth" || name == "shape" ||
         name == "segments" || name == "cage" || name == "cageRevision" ||
         name == "displacement" || name == "displacementHeight" ||
         name == "displacementMap" || name == "uvScale" ||
         name == "uvOffset" || name == "uvRotation" ||
         name == "projection" || name == "bounds" || name == "topology" ||
         name == "enabled" || name == "castShadows";
}

// OslSdf (the teto Vertigon export) carries the PlanSdf field schema: every
// one of these feeds the shape plan directly. `center` is shared with the
// analytic shapes; the rest are OslSdf-only.
bool is_sdf_field_channel(const std::string& name) {
  return name == "boundsMin" || name == "boundsMax" ||
         name == "epsilon" || name == "maxSteps" ||
         name == "maxDistance" || name == "power" ||
         name == "iterations" || name == "bailout" ||
         name == "juliaC" || name == "juliaW" || name == "foldScale" ||
         name == "minRadius" || name == "fixedRadius" ||
         name == "inversionRadius" || name == "similarityScale" ||
         name == "boxLimit" || name == "boxRotation" ||
         name == "boxRotationAngle" || name == "boxRotationOn" ||
         name == "variant" || name == "stepScale";
}

bool is_shading_channel(const std::string& name) {
  return name == "model" || name == "albedo" || name == "roughness" ||
         name == "specular" || name == "ior" || name == "transmission" ||
         name == "emissionColor" || name == "emissionWeight" ||
         name == "metal" || name == "color" || name == "material" ||
         name == "materialTag" || name == "materialId" ||
         name == "materialxDocument" || name == "materialxMaterial" ||
         name == "opacity" || name == "bump" || name == "normal" ||
         name == "normalMap" || name == "metallic" || name == "emission" ||
         name == "shader" || name == "osl" || name == "surface" ||
         name == "texture" || name == "map";
}

// R4 non-restarting pin class (docs/design/59 §4.1 table, external observation 10):
// the Film section plus the denoise layer. An edit touching only these
// channels never restarts the engine: the adapter re-applies post to the
// retained film (LM2). Every *other* KernelSettings channel — spp, depth
// budgets, adaptive family, giClamp/giClampValue, the NRC and caustic notes
// — is in the restart class by policy; giClamp only joins the pins after a
// measured continuation-parity run (deferred half of upgradesplan R4).
bool is_post_channel(const std::string& name) {
  return name == "exposure" || name == "display" || name == "dither" ||
         name == "ditherStrength" || name == "gamma" || name == "toneMap" ||
         name == "denoise" || name == "denoiseStrength" || name == "bloom" ||
         name == "vignette";
}

DomainId classify_channel(ItemClass item, const std::string& type,
                          const std::string& name) {
  switch (item) {
    case ItemClass::kCamera:
      return DomainId::kCamera;
    case ItemClass::kLights:
      return DomainId::kLights;
    case ItemClass::kPost:
      return DomainId::kPost;
    case ItemClass::kShading:
      return DomainId::kShading;
    case ItemClass::kGeometryNode:
      return DomainId::kGeometry;
    case ItemClass::kKernel:
      if (name == "resolution") return DomainId::kResolution;
      if (is_post_channel(name)) return DomainId::kPost;
      return DomainId::kSettings;
    case ItemClass::kVolume:
      // Volume channels all rebuild the geometry domain; there is no shading
      // or placement fold for a medium in TV0.
      return DomainId::kGeometry;
    case ItemClass::kShape:
      // Placement first: a transform is never allowed to masquerade as a
      // shading edit. Geometry next, because a baked shape channel cannot be
      // rebound by a placement update.
      //
      // OslSdf (teto's Vertigon export) has no transform: its `scale` is the
      // SDF field scale, a shape-plan parameter, and the remaining PlanSdf
      // field names below feed the plan directly.
      if (type == "OslSdf" && name == "scale") return DomainId::kGeometry;
      if (type == "OslSdf" && is_sdf_field_channel(name))
        return DomainId::kGeometry;
      if (is_placement_channel(name)) return DomainId::kPlacement;
      if (is_geometry_channel(name)) return DomainId::kGeometry;
      if (is_shading_channel(name)) return DomainId::kShading;
      return DomainId::kUnknown;
    case ItemClass::kUnknown:
      break;
  }
  return DomainId::kUnknown;
}

struct DomainFolds {
  DomainFold geometry{kDomainGeometry};
  DomainFold placement{kDomainPlacement};
  DomainFold shading{kDomainShading};
  DomainFold camera{kDomainCamera};
  DomainFold lights{kDomainLights};
  DomainFold settings{kDomainSettings};
  DomainFold post{kDomainPost};
  DomainFold resolution{kDomainResolution};
  DomainFold unknown{kDomainUnknown};

  DomainFold& get(DomainId id) {
    switch (id) {
      case DomainId::kGeometry:
        return geometry;
      case DomainId::kPlacement:
        return placement;
      case DomainId::kShading:
        return shading;
      case DomainId::kCamera:
        return camera;
      case DomainId::kLights:
        return lights;
      case DomainId::kSettings:
        return settings;
      case DomainId::kPost:
        return post;
      case DomainId::kResolution:
        return resolution;
      case DomainId::kUnknown:
        break;
    }
    return unknown;
  }
};

void fold_item_categories(DomainFolds* folds, const Item& item) {
  const ItemClass cls = classify_item_class(item.type);
  switch (cls) {
    case ItemClass::kCamera:
      folds->camera.header(item);
      break;
    case ItemClass::kShape:
      folds->geometry.header(item);
      folds->placement.header(item);
      folds->shading.header(item);
      break;
    case ItemClass::kVolume:
      folds->geometry.header(item);
      break;
    case ItemClass::kKernel:
      folds->settings.header(item);
      folds->post.header(item);
      folds->resolution.header(item);
      break;
    case ItemClass::kShading:
      folds->shading.header(item);
      break;
    case ItemClass::kGeometryNode:
      folds->geometry.header(item);
      break;
    case ItemClass::kLights:
      folds->lights.header(item);
      break;
    case ItemClass::kPost:
      folds->post.header(item);
      break;
    case ItemClass::kUnknown:
      folds->unknown.header(item);
      break;
  }

  for (const auto& entry : item.channels) {
    const DomainId id = classify_channel(cls, item.type, entry.first);
    folds->get(id).channel(item, entry.first, entry.second);
  }
}

std::unordered_map<uint64_t, const ItemFingerprint*> index_items(
    const std::vector<ItemFingerprint>& items) {
  std::unordered_map<uint64_t, const ItemFingerprint*> out;
  out.reserve(items.size() * 2 + 1);
  for (const ItemFingerprint& it : items) out[it.id] = &it;
  return out;
}

bool same_id_sequence(const std::vector<ItemFingerprint>& a,
                      const std::vector<ItemFingerprint>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i].id != b[i].id) return false;
  return true;
}

}  // namespace

uint64_t fingerprint_item(const Item& item) {
  Hash h;
  h.tag(kDomainItem);
  h.u64(item.id);
  h.str(item.type);
  h.str(item.name);
  h.u64(item.channels.size());
  for (const auto& entry : item.channels) fold_channel(&h, entry.first, entry.second);
  return h.value();
}

SceneFingerprint fingerprint_scene(const Scene& scene) {
  SceneFingerprint f;

  Hash version_hash;
  version_hash.tag(kDomainVersion);
  version_hash.i64(scene.version);
  f.version_hash = version_hash.value();

  f.items.reserve(scene.items.size());
  DomainFolds folds;
  for (const Item& item : scene.items) {
    ItemFingerprint entry;
    entry.id = item.id;
    entry.type = item.type;
    entry.hash = fingerprint_item(item);
    f.items.push_back(std::move(entry));
    fold_item_categories(&folds, item);
  }

  f.links_hash = fold_links(scene.links);
  f.outputs_hash = fold_outputs(scene.outputs);

  f.geometry_hash = folds.geometry.value();
  f.placement_hash = folds.placement.value();
  f.shading_hash = folds.shading.value();
  f.camera_hash = folds.camera.value();
  f.lights_hash = folds.lights.value();
  f.settings_hash = folds.settings.value();
  f.post_hash = folds.post.value();
  f.resolution_hash = folds.resolution.value();
  f.unknown_hash = folds.unknown.value();

  Hash h;
  h.tag(kDomainScene);
  h.u64(f.version_hash);
  h.u64(f.items.size());
  for (const ItemFingerprint& it : f.items) {
    h.u64(it.id);
    h.u64(it.hash);
  }
  h.u64(f.links_hash);
  h.u64(f.outputs_hash);
  f.hash = h.value();
  return f;
}

const char* live_bit_name(LiveBit bit) {
  switch (bit) {
    case LiveBit::kNone:
      return "none";
    case LiveBit::kGeometry:
      return "geometry";
    case LiveBit::kPlacement:
      return "placement";
    case LiveBit::kShading:
      return "shading";
    case LiveBit::kCamera:
      return "camera";
    case LiveBit::kNavigation:
      return "navigation";
    case LiveBit::kLight:
      return "light";
    case LiveBit::kPost:
      return "post";
    case LiveBit::kSettings:
      return "settings";
    case LiveBit::kOutput:
      return "output";
    case LiveBit::kResolution:
      return "resolution";
    case LiveBit::kForce:
      return "force";
  }
  return "unknown";
}

std::string live_bits_name(LiveBit bits) {
  if (bits == LiveBit::kNone) return "none";
  static const LiveBit order[] = {
      LiveBit::kGeometry,  LiveBit::kPlacement, LiveBit::kShading,
      LiveBit::kCamera,    LiveBit::kNavigation, LiveBit::kLight,
      LiveBit::kPost,      LiveBit::kSettings,  LiveBit::kOutput,
      LiveBit::kResolution, LiveBit::kForce,
  };
  std::string out;
  for (LiveBit bit : order) {
    if (!has_live_bit(bits, bit)) continue;
    if (!out.empty()) out += "|";
    out += live_bit_name(bit);
  }
  return out.empty() ? "none" : out;
}

const char* plan_scope_name(PlanScope scope) {
  switch (scope) {
    case PlanScope::kNone:
      return "none";
    case PlanScope::kCamera:
      return "camera";
    case PlanScope::kPlacement:
      return "placement";
    case PlanScope::kShading:
      return "shading";
    case PlanScope::kLights:
      return "lights";
    case PlanScope::kGeometry:
      return "geometry";
    case PlanScope::kResolution:
      return "resolution";
    case PlanScope::kFull:
      return "full";
  }
  return "full";
}

const char* film_scope_name(FilmScope scope) {
  switch (scope) {
    case FilmScope::kKeep:
      return "keep";
    case FilmScope::kReset:
      return "reset";
    case FilmScope::kContinue:
      return "continue";
  }
  return "reset";
}

LiveDecision classify_live_update(const SceneFingerprint& before,
                                  const SceneFingerprint& after,
                                  const LiveOptions& options) {
  LiveDecision d;
  if (options.force) {
    d.bits = LiveBit::kForce;
    d.plan = PlanScope::kFull;
    d.film = FilmScope::kReset;
    d.full_reason = "explicit full rebuild";
    return d;
  }

  const bool version_changed = before.version_hash != after.version_hash;
  const bool links_changed = before.links_hash != after.links_hash;
  const bool outputs_changed = before.outputs_hash != after.outputs_hash;
  const bool geometry_changed = before.geometry_hash != after.geometry_hash;
  const bool placement_changed = before.placement_hash != after.placement_hash;
  const bool shading_changed = before.shading_hash != after.shading_hash;
  const bool lights_changed = before.lights_hash != after.lights_hash;
  const bool camera_changed = before.camera_hash != after.camera_hash;
  const bool settings_changed = before.settings_hash != after.settings_hash;
  const bool post_changed = before.post_hash != after.post_hash;
  const bool unknown_changed = before.unknown_hash != after.unknown_hash;

  if (geometry_changed) d.bits |= LiveBit::kGeometry;
  if (placement_changed) d.bits |= LiveBit::kPlacement;
  if (shading_changed) d.bits |= LiveBit::kShading;
  if (lights_changed) d.bits |= LiveBit::kLight;
  if (settings_changed) d.bits |= LiveBit::kSettings;
  if (post_changed) d.bits |= LiveBit::kPost;
  if (camera_changed || options.camera_only) {
    d.bits |= options.navigation ? LiveBit::kNavigation : LiveBit::kCamera;
  }
  if (outputs_changed) d.bits |= LiveBit::kOutput;
  if (version_changed || links_changed || unknown_changed)
    d.bits |= LiveBit::kForce;

  bool resolution_changed = before.resolution_hash != after.resolution_hash;
  if (options.before_extent.width > 0 && options.before_extent.height > 0 &&
      options.after_extent.width > 0 && options.after_extent.height > 0 &&
      (options.before_extent.width != options.after_extent.width ||
       options.before_extent.height != options.after_extent.height)) {
    resolution_changed = true;
  }
  if (resolution_changed) d.bits |= LiveBit::kResolution;

  // Safety net: the combined fold is the contract of record. A changed
  // document with no recognized category must never look like a no-op.
  if (before.hash != after.hash && d.bits == LiveBit::kNone) {
    d.bits = LiveBit::kForce;
    d.plan = PlanScope::kFull;
    d.film = FilmScope::kReset;
    d.full_reason = "unclassified document change";
    return d;
  }

  const auto has = [&](LiveBit bit) { return has_live_bit(d.bits, bit); };

  // Output-only and no-op edits never start a generation and never touch the
  // film. Output is deliberately excluded from the image decision.
  if (d.bits == LiveBit::kNone || d.bits == LiveBit::kOutput) {
    d.plan = PlanScope::kNone;
    d.film = FilmScope::kKeep;
    return d;
  }

  if (has(LiveBit::kForce)) {
    d.plan = PlanScope::kFull;
    d.film = FilmScope::kReset;
    if (version_changed) {
      d.full_reason = "document version changed";
    } else if (links_changed) {
      d.full_reason = "link topology changed";
    } else if (unknown_changed) {
      d.full_reason = "unclassified item or channel";
    } else {
      d.full_reason = "explicit full rebuild";
    }
    return d;
  }

  // Geometry and resolution are full at first (docs/design/59 §3 rule 2).
  if (has(LiveBit::kGeometry)) {
    d.plan = PlanScope::kFull;
    d.film = FilmScope::kReset;
    d.full_reason = "geometry rebuild (full until LM5d)";
    return d;
  }
  if (has(LiveBit::kResolution)) {
    d.plan = PlanScope::kFull;
    d.film = FilmScope::kReset;
    d.full_reason = "resolution changed";
    return d;
  }
  if (has(LiveBit::kSettings)) {
    d.plan = PlanScope::kFull;
    d.film = FilmScope::kReset;
    d.full_reason = "kernel settings changed transport";
    return d;
  }

  // A camera edit may carry a post change: the transport still needs a new
  // generation, and post re-applies to that generation.
  if (has(LiveBit::kCamera) || has(LiveBit::kNavigation)) {
    const uint32_t other =
        static_cast<uint32_t>(d.bits) &
        ~(static_cast<uint32_t>(LiveBit::kCamera) |
          static_cast<uint32_t>(LiveBit::kNavigation) |
          static_cast<uint32_t>(LiveBit::kPost) |
          static_cast<uint32_t>(LiveBit::kOutput));
    if (other == 0) {
      d.plan = PlanScope::kCamera;
      d.film = FilmScope::kReset;
      return d;
    }
  }

  if (d.bits == LiveBit::kPost ||
      d.bits == (LiveBit::kPost | LiveBit::kOutput)) {
    d.plan = PlanScope::kNone;
    d.film = FilmScope::kKeep;
    return d;
  }

  if (d.bits == LiveBit::kPlacement) {
    d.plan = PlanScope::kPlacement;
    d.film = FilmScope::kReset;
    return d;
  }
  if (d.bits == LiveBit::kShading) {
    d.plan = PlanScope::kShading;
    d.film = FilmScope::kReset;
    // LM3 gates this path against a full rebuild in pathtracer_smoke. The
    // backend still falls back to full if a domain key or structural count
    // does not match.
    d.partial_eligible = true;
    return d;
  }
  if (d.bits == LiveBit::kLight) {
    d.plan = PlanScope::kLights;
    d.film = FilmScope::kReset;
    d.partial_eligible = true;
    return d;
  }

  d.plan = PlanScope::kFull;
  d.film = FilmScope::kReset;
  d.full_reason = "multiple plan domains changed";
  return d;
}

LiveDiff diff_fingerprint(const SceneFingerprint& before,
                          const SceneFingerprint& after) {
  LiveDiff d;
  d.changed = before.hash != after.hash;
  if (!d.changed) return d;

  d.version_changed = before.version_hash != after.version_hash;
  d.links_changed = before.links_hash != after.links_hash;
  d.outputs_changed = before.outputs_hash != after.outputs_hash;

  const auto before_by_id = index_items(before.items);
  const auto after_by_id = index_items(after.items);

  // A pure reorder changes the fold but no item hash. Report it separately so
  // the summary does not claim an item was edited.
  if (!same_id_sequence(before.items, after.items) &&
      before.items.size() == after.items.size()) {
    bool every_old_id_present = true;
    for (const ItemFingerprint& it : before.items) {
      if (!after_by_id.count(it.id)) {
        every_old_id_present = false;
        break;
      }
    }
    d.items_reordered = every_old_id_present;
  }

  for (const ItemFingerprint& it : after.items) {
    if (!before_by_id.count(it.id)) d.added.push_back(it.id);
  }
  for (const ItemFingerprint& it : before.items) {
    auto found = after_by_id.find(it.id);
    if (found == after_by_id.end()) {
      d.removed.push_back(it.id);
    } else if (found->second->hash != it.hash) {
      d.modified.push_back(it.id);
    }
  }

  d.decision = classify_live_update(before, after, LiveOptions{});
  d.bits = d.decision.bits;
  return d;
}

std::string LiveDiff::summary() const {
  if (!changed) return {};

  std::vector<std::string> parts;
  if (version_changed) parts.push_back("version");
  if (items_reordered) parts.push_back("order");

  // Labels need the fingerprints, which the diff does not retain; expose only
  // ids here and let callers that need types keep their own fingerprint pair.
  for (uint64_t id : modified) {
    parts.push_back("item#" + std::to_string(id));
  }
  for (uint64_t id : added) parts.push_back("+item#" + std::to_string(id));
  for (uint64_t id : removed) parts.push_back("-item#" + std::to_string(id));
  if (links_changed) parts.push_back("links");
  if (outputs_changed) parts.push_back("outputs");

  if (parts.empty()) return "document";

  const size_t kMax = 4;
  std::string out;
  for (size_t i = 0; i < parts.size() && i < kMax; ++i) {
    if (i) out += ", ";
    out += parts[i];
  }
  if (parts.size() > kMax) {
    out += ", +";
    out += std::to_string(parts.size() - kMax);
    out += " more";
  }
  return out;
}

LiveDiff LiveWatch::poll(const Scene& scene) {
  if (!primed_) {
    reset(scene);
    return LiveDiff{};
  }
  SceneFingerprint next = fingerprint_scene(scene);
  LiveDiff d = diff_fingerprint(last_, next);
  if (d.changed) last_ = std::move(next);
  return d;
}

}  // namespace tetopath
