// tetopath — portable viewport draw backend. See docs/design/50.
#include "tetopath/gl_viewport.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <string>
#include <tuple>
#include <utility>

#include "tetopath/layer.h"

namespace tetopath {

namespace {

struct Id_pair {
  const char* id;
  int value;
};

constexpr std::array<Id_pair, 10> c_draw_types = {{
    {"wire", int(ViewDrawType::kWire)},
    {"sket", int(ViewDrawType::kSketch)},
    {"vmap", int(ViewDrawType::kVertexMap)},
    {"shaded", int(ViewDrawType::kShaded)},
    {"texture", int(ViewDrawType::kTexture)},
    {"advgl", int(ViewDrawType::kAdvancedGl)},
    {"gnzgl", int(ViewDrawType::kGnzGl)},
    {"shd1", int(ViewDrawType::kShader1)},
    {"shd2", int(ViewDrawType::kShader2)},
    {"shd3", int(ViewDrawType::kShader3)},
}};

constexpr std::array<Id_pair, 10> c_draw_styles = {{
    {"advanced_gl", int(ViewDrawStyle::kAdvancedGl)},
    {"xRay", int(ViewDrawStyle::kXray)},
    {"shade_flat", int(ViewDrawStyle::kShadeFlat)},
    {"shade_smooth", int(ViewDrawStyle::kShadeSmooth)},
    {"shade_smooth_tex", int(ViewDrawStyle::kShadeSmoothTextured)},
    {"shade_vcolor", int(ViewDrawStyle::kShadeVertexColor)},
    {"shade_flat_tex", int(ViewDrawStyle::kShadeFlatTextured)},
    {"shade_solid", int(ViewDrawStyle::kShadeSolid)},
    {"textured_modulate", int(ViewDrawStyle::kTexturedModulate)},
    {"textured_modulate_flat", int(ViewDrawStyle::kTexturedModulateFlat)},
}};

constexpr std::array<Id_pair, 3> c_qualities = {{
    {"agl_hot", int(GlQuality::kHot)},
    {"agl_fast", int(GlQuality::kFast)},
    {"agl_full", int(GlQuality::kFull)},
}};

constexpr std::array<Id_pair, 15> c_preferences = {{
    {"vboMode", int(GlPreferenceKey::kVboMode)},
    {"glTopologyTrans", int(GlPreferenceKey::kTopologyTransparency)},
    {"topoVertCulling", int(GlPreferenceKey::kTopologyVertexCulling)},
    {"glProcDrawing", int(GlPreferenceKey::kProceduralDrawing)},
    {"glVerticalSync", int(GlPreferenceKey::kVerticalSync)},
    {"glAppSync", int(GlPreferenceKey::kApplicationSync)},
    {"glMaxGLCount", int(GlPreferenceKey::kMaxDrawItems)},
    {"glOCIOcorrection", int(GlPreferenceKey::kOcioCorrection)},
    {"ghostMeshOpacity", int(GlPreferenceKey::kGhostMeshOpacity)},
    {"glBoundingBoxTheshold", int(GlPreferenceKey::kBoundingBoxThreshold)},
    {"glBoundingBoxDrawingInAnimation", int(GlPreferenceKey::kBoundingBoxInAnimation)},
    {"glPointSize", int(GlPreferenceKey::kPointSize)},
    {"glSelPointScale", int(GlPreferenceKey::kSelectedPointScale)},
    {"glXraySel", int(GlPreferenceKey::kXraySelection)},
    {"glXrayVModel", int(GlPreferenceKey::kXrayVertexModel)},
}};

struct Extension_pair {
  const char* id;
  GlCapability capability;
};

constexpr std::array<Extension_pair, 8> c_extensions = {{
    {"GL_ARB_vertex_buffer_object", kGlVbo},
    {"GL_ARB_texture_float", kGlTextureFloat},
    {"GL_ATI_texture_float", kGlAtiTextureFloat},
    {"GL_ARB_texture_non_power_of_two", kGlTextureNpot},
    {"GL_ARB_texture_filter_anisotropic", kGlTextureFilterAnisotropic},
    {"GL_EXT_texture_filter_anisotropic", kGlExtTextureFilterAnisotropic},
    {"GL_APPLE_fence", kGlAppleFence},
    {"GL_ARB_framebuffer_object", kGlFramebufferObject},
}};

template <typename T, std::size_t N>
bool lookup_id(const std::array<Id_pair, N>& table, std::string_view id, T* out) {
  for (const Id_pair& pair : table) {
    if (id == pair.id) {
      *out = static_cast<T>(pair.value);
      return true;
    }
  }
  return false;
}

double clamp01(double value) {
  if (!std::isfinite(value)) return 0.0;
  return std::max(0.0, std::min(1.0, value));
}

bool style_needs_texture(ViewDrawStyle style) {
  switch (style) {
    case ViewDrawStyle::kShadeSmoothTextured:
    case ViewDrawStyle::kShadeFlatTextured:
    case ViewDrawStyle::kTexturedModulate:
    case ViewDrawStyle::kTexturedModulateFlat:
      return true;
    default:
      return false;
  }
}

bool style_needs_shader(ViewDrawStyle style) {
  switch (style) {
    case ViewDrawStyle::kAdvancedGl:
    case ViewDrawStyle::kShadeSmooth:
    case ViewDrawStyle::kShadeSmoothTextured:
    case ViewDrawStyle::kShadeVertexColor:
    case ViewDrawStyle::kShadeFlatTextured:
    case ViewDrawStyle::kTexturedModulate:
    case ViewDrawStyle::kTexturedModulateFlat:
      return true;
    default:
      return false;
  }
}

bool style_needs_lighting(ViewDrawStyle style) {
  switch (style) {
    case ViewDrawStyle::kAdvancedGl:
    case ViewDrawStyle::kShadeFlat:
    case ViewDrawStyle::kShadeSmooth:
    case ViewDrawStyle::kShadeSmoothTextured:
    case ViewDrawStyle::kShadeVertexColor:
    case ViewDrawStyle::kShadeFlatTextured:
      return true;
    default:
      return false;
  }
}

bool modern_draw_type(ViewDrawType type) {
  return type == ViewDrawType::kGnzGl || type == ViewDrawType::kShader1 ||
         type == ViewDrawType::kShader2 || type == ViewDrawType::kShader3;
}

// AGL only binds a shader texture when the surface samples one; a constant
// color is a uniform, not a sampler.
bool sampled_texture(const PlanTexture& texture) {
  return texture.kind != kTextureNone && texture.kind != kTextureConstant;
}

constexpr double c_xray_opacity = 0.35;

}  // namespace

const char* view_draw_type_id(ViewDrawType type) {
  for (const Id_pair& pair : c_draw_types)
    if (pair.value == int(type)) return pair.id;
  return "wire";
}

const char* view_draw_type_label(ViewDrawType type) {
  switch (type) {
    case ViewDrawType::kWire: return "Wire";
    case ViewDrawType::kSketch: return "Sketch";
    case ViewDrawType::kVertexMap: return "Vertex Map";
    case ViewDrawType::kShaded: return "Shaded";
    case ViewDrawType::kTexture: return "Texture";
    case ViewDrawType::kAdvancedGl: return "Advanced GL";
    case ViewDrawType::kGnzGl: return "Gnz GL";
    case ViewDrawType::kShader1: return "Shader 1";
    case ViewDrawType::kShader2: return "Shader 2";
    case ViewDrawType::kShader3: return "Shader 3";
  }
  return "Wire";
}

bool view_draw_type_from_id(std::string_view id, ViewDrawType* out) {
  return lookup_id(c_draw_types, id, out);
}

const char* view_draw_style_id(ViewDrawStyle style) {
  for (const Id_pair& pair : c_draw_styles)
    if (pair.value == int(style)) return pair.id;
  return "advanced_gl";
}

const char* view_draw_style_label(ViewDrawStyle style) {
  switch (style) {
    case ViewDrawStyle::kAdvancedGl: return "Advanced GL";
    case ViewDrawStyle::kXray: return "X-Ray";
    case ViewDrawStyle::kShadeFlat: return "Flat";
    case ViewDrawStyle::kShadeSmooth: return "Smooth";
    case ViewDrawStyle::kShadeSmoothTextured: return "Smooth Textured";
    case ViewDrawStyle::kShadeVertexColor: return "Vertex Color";
    case ViewDrawStyle::kShadeFlatTextured: return "Flat Textured";
    case ViewDrawStyle::kShadeSolid: return "Solid";
    case ViewDrawStyle::kTexturedModulate: return "Textured Modulate";
    case ViewDrawStyle::kTexturedModulateFlat: return "Textured Modulate Flat";
  }
  return "Advanced GL";
}

bool view_draw_style_from_id(std::string_view id, ViewDrawStyle* out) {
  return lookup_id(c_draw_styles, id, out);
}

const char* gl_quality_id(GlQuality quality) {
  for (const Id_pair& pair : c_qualities)
    if (pair.value == int(quality)) return pair.id;
  return "agl_full";
}

bool gl_quality_from_id(std::string_view id, GlQuality* out) {
  return lookup_id(c_qualities, id, out);
}

GlCapabilities parse_gl_capabilities(const std::vector<std::string>& extensions,
                                     int major, int minor,
                                     std::string glsl_version) {
  GlCapabilities caps;
  caps.major = std::max(1, major);
  caps.minor = std::max(0, minor);
  caps.glsl_version = std::move(glsl_version);
  for (const std::string& extension : extensions) {
    for (const Extension_pair& pair : c_extensions) {
      if (extension == pair.id) {
        caps.extensions |= static_cast<unsigned>(pair.capability);
        break;
      }
    }
  }
  return caps;
}

std::vector<std::string> known_gl_extension_ids() {
  std::vector<std::string> out;
  out.reserve(c_extensions.size());
  for (const Extension_pair& pair : c_extensions) out.emplace_back(pair.id);
  return out;
}

GlStartupProbe probe_gl_startup(const GlCapabilities& capabilities,
                                bool context_ready, bool vbo_allowed,
                                bool framebuffer_created) {
  GlStartupProbe probe;
  probe.capabilities = capabilities;
  probe.context_ready = context_ready;
  probe.vbo_allowed = vbo_allowed;
  probe.framebuffer_created = framebuffer_created;
  if (!context_ready) probe.missing.emplace_back("no OpenGL context");
  if (!vbo_allowed) probe.missing.emplace_back("VBO path blocked by preference");
  if (!capabilities.has_vbo())
    probe.missing.emplace_back("GL_ARB_vertex_buffer_object");
  if (!capabilities.has_framebuffer())
    probe.missing.emplace_back("GL_ARB_framebuffer_object");
  if (!framebuffer_created)
    probe.missing.emplace_back("framebuffer incomplete");
  return probe;
}

const char* gl_preference_id(GlPreferenceKey key) {
  for (const Id_pair& pair : c_preferences)
    if (pair.value == int(key)) return pair.id;
  return "vboMode";
}

const char* gl_preference_label(GlPreferenceKey key) {
  switch (key) {
    case GlPreferenceKey::kVboMode: return "VBO Mode";
    case GlPreferenceKey::kTopologyTransparency: return "Topology Transparency";
    case GlPreferenceKey::kTopologyVertexCulling: return "Topology Vertex Culling";
    case GlPreferenceKey::kProceduralDrawing: return "Procedural Drawing";
    case GlPreferenceKey::kVerticalSync: return "Vertical Sync";
    case GlPreferenceKey::kApplicationSync: return "Application Sync";
    case GlPreferenceKey::kMaxDrawItems: return "Maximum Draw Items";
    case GlPreferenceKey::kOcioCorrection: return "OCIO Correction";
    case GlPreferenceKey::kGhostMeshOpacity: return "Ghost Mesh Opacity";
    case GlPreferenceKey::kBoundingBoxThreshold: return "Bounding Box Threshold";
    case GlPreferenceKey::kBoundingBoxInAnimation: return "Bounding Box In Animation";
    case GlPreferenceKey::kPointSize: return "Point Size";
    case GlPreferenceKey::kSelectedPointScale: return "Selected Point Scale";
    case GlPreferenceKey::kXraySelection: return "X-Ray Selection";
    case GlPreferenceKey::kXrayVertexModel: return "X-Ray Vertex Model";
  }
  return "VBO Mode";
}

bool gl_preference_from_id(std::string_view id, GlPreferenceKey* out) {
  return lookup_id(c_preferences, id, out);
}

double GlPreferences::value(GlPreferenceKey key) const {
  switch (key) {
    case GlPreferenceKey::kVboMode: return vbo_mode ? 1.0 : 0.0;
    case GlPreferenceKey::kTopologyTransparency: return topology_transparency ? 1.0 : 0.0;
    case GlPreferenceKey::kTopologyVertexCulling: return topology_vertex_culling ? 1.0 : 0.0;
    case GlPreferenceKey::kProceduralDrawing: return procedural_drawing ? 1.0 : 0.0;
    case GlPreferenceKey::kVerticalSync: return vertical_sync ? 1.0 : 0.0;
    case GlPreferenceKey::kApplicationSync: return application_sync ? 1.0 : 0.0;
    case GlPreferenceKey::kMaxDrawItems: return double(max_draw_items);
    case GlPreferenceKey::kOcioCorrection: return ocio_correction ? 1.0 : 0.0;
    case GlPreferenceKey::kGhostMeshOpacity: return ghost_mesh_opacity;
    case GlPreferenceKey::kBoundingBoxThreshold: return double(bounding_box_threshold);
    case GlPreferenceKey::kBoundingBoxInAnimation: return bounding_box_in_animation ? 1.0 : 0.0;
    case GlPreferenceKey::kPointSize: return point_size;
    case GlPreferenceKey::kSelectedPointScale: return selected_point_scale;
    case GlPreferenceKey::kXraySelection: return xray_selection ? 1.0 : 0.0;
    case GlPreferenceKey::kXrayVertexModel: return xray_vertex_model ? 1.0 : 0.0;
  }
  return 0.0;
}

bool GlPreferences::set_value(GlPreferenceKey key, double value) {
  if (!std::isfinite(value)) return false;
  const bool flag = value >= 0.5;
  switch (key) {
    case GlPreferenceKey::kVboMode: vbo_mode = flag; return true;
    case GlPreferenceKey::kTopologyTransparency: topology_transparency = flag; return true;
    case GlPreferenceKey::kTopologyVertexCulling: topology_vertex_culling = flag; return true;
    case GlPreferenceKey::kProceduralDrawing: procedural_drawing = flag; return true;
    case GlPreferenceKey::kVerticalSync: vertical_sync = flag; return true;
    case GlPreferenceKey::kApplicationSync: application_sync = flag; return true;
    case GlPreferenceKey::kMaxDrawItems:
      max_draw_items = int(std::max(1.0, std::round(value)));
      return true;
    case GlPreferenceKey::kOcioCorrection: ocio_correction = flag; return true;
    case GlPreferenceKey::kGhostMeshOpacity:
      ghost_mesh_opacity = clamp01(value);
      return true;
    case GlPreferenceKey::kBoundingBoxThreshold:
      bounding_box_threshold = int(std::max(0.0, std::round(value)));
      return true;
    case GlPreferenceKey::kBoundingBoxInAnimation: bounding_box_in_animation = flag; return true;
    case GlPreferenceKey::kPointSize:
      if (value <= 0.0) return false;
      point_size = value;
      return true;
    case GlPreferenceKey::kSelectedPointScale:
      if (value <= 0.0) return false;
      selected_point_scale = value;
      return true;
    case GlPreferenceKey::kXraySelection: xray_selection = flag; return true;
    case GlPreferenceKey::kXrayVertexModel: xray_vertex_model = flag; return true;
  }
  return false;
}

const char* gl_draw_path_id(GlDrawPath path) {
  switch (path) {
    case GlDrawPath::kNone: return "none";
    case GlDrawPath::kClientArrays: return "client_arrays";
    case GlDrawPath::kVboClientArrays: return "vbo_client_arrays";
    case GlDrawPath::kVao: return "vao";
  }
  return "none";
}

const char* gl_primitive_id(GlPrimitive primitive) {
  switch (primitive) {
    case GlPrimitive::kPoints: return "points";
    case GlPrimitive::kLines: return "lines";
    case GlPrimitive::kTriangles: return "triangles";
  }
  return "triangles";
}

const char* gl_shader_language_id(GlShaderLanguage language) {
  switch (language) {
    case GlShaderLanguage::kArb: return "arb";
    case GlShaderLanguage::kGlsl: return "glsl";
  }
  return "glsl";
}

const char* gl_texture_semantic_id(GlTextureSemantic semantic) {
  switch (semantic) {
    case GlTextureSemantic::kAlbedo: return "albedo";
    case GlTextureSemantic::kRoughness: return "roughness";
    case GlTextureSemantic::kSpecular: return "specular";
    case GlTextureSemantic::kBump: return "bump";
    case GlTextureSemantic::kNormal: return "normal";
    case GlTextureSemantic::kCoatBump: return "coat_bump";
    case GlTextureSemantic::kCoatNormal: return "coat_normal";
  }
  return "albedo";
}

const char* gl_texture_semantic_label(GlTextureSemantic semantic) {
  switch (semantic) {
    case GlTextureSemantic::kAlbedo: return "Albedo";
    case GlTextureSemantic::kRoughness: return "Roughness";
    case GlTextureSemantic::kSpecular: return "Specular";
    case GlTextureSemantic::kBump: return "Bump";
    case GlTextureSemantic::kNormal: return "Normal";
    case GlTextureSemantic::kCoatBump: return "Coat Bump";
    case GlTextureSemantic::kCoatNormal: return "Coat Normal";
  }
  return "Albedo";
}

const char* gl_material_program_id(ViewDrawStyle style) {
  // The program token is the observed draw-style token: AGL selected the
  // material program from the same closed style list.
  return view_draw_style_id(style);
}

GlMaterialPlan plan_gl_material(const PlanMaterial& source,
                                ViewDrawStyle style, GlDrawPath path,
                                const GlPreferences& preferences,
                                const GlCapabilities& capabilities,
                                bool reflection_available,
                                int max_texture_units) {
  // The viewport has no per-hit layer evaluator; consume the plan-time flatten
  // so plan-time effects and the top normal layer are visible.
  const PlanMaterial& material =
      source.layers ? source.layers->flattened : source;
  GlMaterialPlan plan;
  plan.has_material = true;
  plan.program = gl_material_program_id(style);
  plan.language = path == GlDrawPath::kVao ? GlShaderLanguage::kGlsl
                                           : GlShaderLanguage::kArb;
  plan.generated_program = style == ViewDrawStyle::kAdvancedGl;
  plan.ocio = preferences.ocio_correction;
  plan.specular = material.specular > 0.0 ||
                  sampled_texture(material.specular_texture);
  plan.emission = material.emission_weight > 0.0;
  plan.bump = (material.bump_strength > 0.0 &&
               sampled_texture(material.bump_texture)) ||
              sampled_texture(material.normal_texture);
  plan.reflection = reflection_available;
  plan.transparent = material.transmission > 0.0;

  if (path == GlDrawPath::kVao && !capabilities.has_modern_context()) {
    plan.error = "the material GLSL path requires an OpenGL 3.2+ context";
    return plan;
  }
  if (max_texture_units < 0) {
    plan.error = "texture unit limit cannot be negative";
    return plan;
  }

  struct Slot {
    const PlanTexture* texture;
    GlTextureSemantic semantic;
    const char* uniform;
  };
  const Slot slots[] = {
      {&material.texture, GlTextureSemantic::kAlbedo, "uAlbedo"},
      {&material.roughness_texture, GlTextureSemantic::kRoughness, "uRoughness"},
      {&material.specular_texture, GlTextureSemantic::kSpecular, "uSpecular"},
      {&material.bump_texture, GlTextureSemantic::kBump, "uBump"},
      {&material.normal_texture, GlTextureSemantic::kNormal, "uNormal"},
      {&material.coat_bump_texture, GlTextureSemantic::kCoatBump, "uCoatBump"},
      {&material.coat_normal_texture, GlTextureSemantic::kCoatNormal,
       "uCoatNormal"},
  };
  for (const Slot& slot : slots) {
    const PlanTexture& texture = *slot.texture;
    // A constant texture is a uniform, not a sampler; AGL only binds a shader
    // texture when the surface actually samples one.
    if (texture.kind == kTextureNone || texture.kind == kTextureConstant)
      continue;
    if (plan.texture_units >= max_texture_units) {
      plan.error = "material needs more than " +
                   std::to_string(max_texture_units) + " texture units";
      return plan;
    }
    GlTextureBinding binding;
    binding.semantic = slot.semantic;
    binding.unit = plan.texture_units++;
    binding.image = texture.kind == kTextureImage ? texture.image : -1;
    binding.procedural = texture.kind != kTextureImage;
    binding.srgb = texture.color_space == kColorSpaceSRGB;
    binding.repeat = texture.wrap == kWrapRepeat;
    binding.uniform = slot.uniform;
    plan.textures.push_back(std::move(binding));
  }

  plan.textured = style_needs_texture(style) || !plan.textures.empty();
  plan.needs_texcoords = plan.textured;
  return plan;
}

GlDrawPlan plan_gl_draw(const GlDrawRequest& request,
                        const GlPreferences& preferences,
                        const GlCapabilities& capabilities) {
  GlDrawPlan plan;
  if (request.index_count <= 0) {
    plan.error = "nothing to draw: the index buffer is empty";
    return plan;
  }
  if (request.instance_count < 1) {
    plan.error = "instance count must be at least one";
    return plan;
  }

  const bool modern = modern_draw_type(request.draw_type);
  if (modern && !capabilities.has_modern_context()) {
    plan.error = "gnz/shd draw types require an OpenGL 3.2+ context";
    return plan;
  }

  plan.path = modern ? GlDrawPath::kVao
                     : ((preferences.vbo_mode && capabilities.has_vbo())
                            ? GlDrawPath::kVboClientArrays
                            : GlDrawPath::kClientArrays);

  if (request.material) {
    plan.material = plan_gl_material(*request.material, request.draw_style,
                                     plan.path, preferences, capabilities,
                                     request.reflection_available);
    if (!plan.material.ok()) {
      plan.error = plan.material.error;
      return plan;
    }
  } else {
    plan.material.program = gl_material_program_id(request.draw_style);
    plan.material.language = plan.path == GlDrawPath::kVao
                                ? GlShaderLanguage::kGlsl
                                : GlShaderLanguage::kArb;
    plan.material.generated_program =
        request.draw_style == ViewDrawStyle::kAdvancedGl;
    plan.material.ocio = preferences.ocio_correction;
    plan.material.textured = style_needs_texture(request.draw_style);
    plan.material.needs_texcoords = plan.material.textured;
  }

  switch (request.draw_type) {
    case ViewDrawType::kWire:
    case ViewDrawType::kSketch:
      plan.primitive = GlPrimitive::kLines;
      break;
    case ViewDrawType::kVertexMap:
      plan.primitive = GlPrimitive::kPoints;
      break;
    default:
      plan.primitive = GlPrimitive::kTriangles;
      break;
  }

  if (request.draw_style == ViewDrawStyle::kXray) plan.xray = true;
  if (request.selected && preferences.xray_selection) plan.xray = true;
  if (request.draw_type == ViewDrawType::kVertexMap && request.selected &&
      preferences.xray_vertex_model) {
    plan.xray = true;
  }

  plan.texture = request.draw_type == ViewDrawType::kTexture ||
                 plan.material.textured;
  if (plan.texture && !request.has_texcoords) {
    plan.error = "a textured draw style requires texture coordinates";
    return plan;
  }

  plan.lighting = style_needs_lighting(request.draw_style);
  plan.shader = modern || style_needs_shader(request.draw_style) ||
                plan.material.has_material;
  if (modern) {
    // The modern path always goes through its shader programs.
    plan.shader = true;
    plan.texture = plan.texture || request.draw_type == ViewDrawType::kTexture;
  }

  if (request.draw_style == ViewDrawStyle::kShadeVertexColor &&
      !request.has_vertex_colors) {
    plan.error = "the vertex-color draw style requires vertex colors";
    return plan;
  }

  const int triangles = request.index_count / 3;
  plan.bounding_box =
      request.animated && preferences.bounding_box_in_animation;
  if (request.draw_type != ViewDrawType::kVertexMap &&
      !plan.bounding_box && triangles > preferences.max_draw_items) {
    plan.bounding_box = true;
  }
  if (!plan.bounding_box && triangles > preferences.bounding_box_threshold) {
    plan.bounding_box = true;
  }

  if (plan.bounding_box) {
    plan.primitive = GlPrimitive::kLines;
    plan.buffers = 0;
    plan.indexed = false;
    plan.shader = false;
    plan.texture = false;
    plan.lighting = false;
    plan.generate_normals = false;
    plan.procedural = false;
    plan.topology = false;
    plan.draw_calls = 1;
    plan.opacity = 1.0;
    plan.mesh_index_count = 0;
    plan.material = GlMaterialPlan{};
    return plan;
  }

  plan.buffers = kGlVertexBuffer;
  if (plan.lighting && !request.has_normals) {
    plan.generate_normals = true;
  }
  if (plan.lighting || request.has_normals) plan.buffers |= kGlNormalBuffer;
  if (plan.texture) plan.buffers |= kGlTexCoordBuffer;
  if (request.has_vertex_colors || request.draw_style == ViewDrawStyle::kShadeVertexColor) {
    plan.buffers |= kGlColorBuffer;
  }

  plan.indexed = true;
  plan.instanced = request.instance_count > 1;
  plan.draw_calls = plan.instanced ? 2 : 1;
  plan.topology = request.topology_overlay && preferences.topology_transparency;
  plan.procedural = preferences.procedural_drawing;
  plan.transparent_pass = plan.xray || request.ghosted ||
                          request.draw_style == ViewDrawStyle::kXray ||
                          plan.material.transparent;
  plan.opacity = request.ghosted ? clamp01(preferences.ghost_mesh_opacity)
                                 : (plan.xray ? c_xray_opacity : 1.0);
  plan.point_size = plan.primitive == GlPrimitive::kPoints
                        ? preferences.point_size *
                              (request.selected ? preferences.selected_point_scale : 1.0)
                        : 1.0;
  plan.mesh_index_count = request.index_count;
  return plan;
}

const char* mesh_bin_update_id(MeshBinUpdate update) {
  switch (update) {
    case kMeshBinShading: return "shading";
    case kMeshBinTexCoords: return "texcoords";
    case kMeshBinDisplacement: return "displacement";
    case kMeshBinVertices: return "vertices";
    case kMeshBinFur: return "fur";
    default: return "all";
  }
}

std::string mesh_bin_update_names(unsigned updates) {
  std::string out;
  const std::array<MeshBinUpdate, 5> order = {
      kMeshBinShading, kMeshBinTexCoords, kMeshBinDisplacement,
      kMeshBinVertices, kMeshBinFur};
  for (MeshBinUpdate update : order) {
    if ((updates & static_cast<unsigned>(update)) == 0) continue;
    if (!out.empty()) out += ", ";
    out += mesh_bin_update_id(update);
  }
  return out;
}

bool validate_mesh_bin(const MeshBinState& state,
                       const MeshBinValidation& validation,
                       std::string* err) {
  if (!validation.gl_initialized) {
    if (err) *err = "mesh bin cannot draw before OpenGL is initialized";
    return false;
  }
  if (validation.required_context >= 0 &&
      validation.gl_context != validation.required_context) {
    if (err) *err = "mesh bin belongs to a different GL context";
    return false;
  }
  if (!validation.has_draw_layers) {
    if (err) *err = "mesh bin has no draw layers";
    return false;
  }
  if (!state.valid()) {
    if (err) {
      *err = "mesh bin is dirty: " + mesh_bin_update_names(state.dirty());
    }
    return false;
  }
  if (err) err->clear();
  return true;
}

SelectionBufferCounts selection_buffer_counts(const Mesh& mesh) {
  SelectionBufferCounts counts;
  counts.faces = int(mesh.tris.size());
  counts.triangles = int(mesh.tris.size());

  std::map<std::tuple<double, double, double>, int> vertices;
  std::map<std::pair<int, int>, int> edges;
  auto vertex_index = [&](const Vec3& point) {
    const auto key = std::make_tuple(point.x, point.y, point.z);
    const auto found = vertices.find(key);
    if (found != vertices.end()) return found->second;
    const int index = int(vertices.size());
    vertices.emplace(key, index);
    return index;
  };
  auto add_edge = [&](int a, int b) {
    if (a > b) std::swap(a, b);
    if (a == b) return;
    edges.emplace(std::make_pair(a, b), 1);
  };

  for (const Tri& tri : mesh.tris) {
    const int a = vertex_index(tri.v0);
    const int b = vertex_index(tri.v1);
    const int c = vertex_index(tri.v2);
    add_edge(a, b);
    add_edge(b, c);
    add_edge(c, a);
  }
  counts.vertices = int(vertices.size());
  counts.edges = int(edges.size());
  return counts;
}

}  // namespace tetopath
