// tetopath — viewport draw backend gate (docs/design/50).
//
// Pins the AGL evidence: draw types/styles, capability parsing, the legacy
// client-array vs VBO vs modern VAO decision, the 15 preferences, mesh-bin
// invalidation, procedural selection buffers, and the material program plan
// (texture units, ARB/GLSL language, texcoord refusal, transparency).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "tetopath/gl_viewport.h"

using namespace tetopath;

namespace {

int checks = 0;

void ok(bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

void near(double a, double b, const char* what) {
  ok(std::fabs(a - b) < 1e-9, what);
}

GlCapabilities full_caps() {
  GlCapabilities caps;
  caps.extensions = kGlVbo | kGlTextureFloat | kGlTextureNpot |
                    kGlTextureFilterAnisotropic | kGlAppleFence |
                    kGlFramebufferObject;
  caps.major = 4;
  caps.minor = 1;
  caps.glsl_version = "4.10";
  return caps;
}

PlanMaterial textured_material() {
  PlanMaterial material;
  material.texture.kind = kTextureImage;
  material.texture.image = 7;
  material.roughness_texture.kind = kTextureNoise;
  material.specular_texture.kind = kTextureChecker;
  material.bump_texture.kind = kTextureImage;
  material.bump_texture.image = 8;
  material.bump_strength = 0.5;
  material.normal_texture.kind = kTextureImage;
  material.normal_texture.image = 9;
  material.coat_bump_texture.kind = kTextureNoise;
  material.coat_bump_strength = 0.2;
  material.coat_normal_texture.kind = kTextureChecker;
  material.specular = 0.2;
  material.emission_weight = 1.0;
  return material;
}

}  // namespace

int main() {
  // ── draw types ────────────────────────────────────────────────────────────
  const ViewDrawType types[] = {
      ViewDrawType::kWire,   ViewDrawType::kSketch, ViewDrawType::kVertexMap,
      ViewDrawType::kShaded, ViewDrawType::kTexture, ViewDrawType::kAdvancedGl,
      ViewDrawType::kGnzGl,  ViewDrawType::kShader1, ViewDrawType::kShader2,
      ViewDrawType::kShader3};
  for (ViewDrawType type : types) {
    ViewDrawType parsed = ViewDrawType::kWire;
    ok(view_draw_type_from_id(view_draw_type_id(type), &parsed),
       "draw type id round-trips");
    ok(parsed == type, "draw type value round-trips");
    ok(view_draw_type_label(type) != nullptr, "draw type has a label");
  }
  ok(std::string(view_draw_type_id(ViewDrawType::kAdvancedGl)) == "advgl",
     "advanced GL keeps the observed advgl token");
  ViewDrawType unknown_type = ViewDrawType::kWire;
  ok(!view_draw_type_from_id("wireframe", &unknown_type),
     "unknown draw type rejected");
  ok(unknown_type == ViewDrawType::kWire, "rejected draw type is untouched");

  // ── draw styles ───────────────────────────────────────────────────────────
  const ViewDrawStyle styles[] = {
      ViewDrawStyle::kAdvancedGl,       ViewDrawStyle::kXray,
      ViewDrawStyle::kShadeFlat,        ViewDrawStyle::kShadeSmooth,
      ViewDrawStyle::kShadeSmoothTextured,
      ViewDrawStyle::kShadeVertexColor, ViewDrawStyle::kShadeFlatTextured,
      ViewDrawStyle::kShadeSolid,       ViewDrawStyle::kTexturedModulate,
      ViewDrawStyle::kTexturedModulateFlat};
  for (ViewDrawStyle style : styles) {
    ViewDrawStyle parsed = ViewDrawStyle::kShadeFlat;
    ok(view_draw_style_from_id(view_draw_style_id(style), &parsed),
       "draw style id round-trips");
    ok(parsed == style, "draw style value round-trips");
    ok(gl_material_program_id(style) == view_draw_style_id(style),
       "program token is the draw-style token");
  }
  ok(std::string(view_draw_style_id(ViewDrawStyle::kTexturedModulateFlat)) ==
         "textured_modulate_flat",
     "textured modulate flat keeps its observed spelling");
  ViewDrawStyle unknown_style = ViewDrawStyle::kShadeFlat;
  ok(!view_draw_style_from_id("shade", &unknown_style),
     "unknown draw style rejected");

  // ── quality ───────────────────────────────────────────────────────────────
  for (GlQuality quality :
       {GlQuality::kHot, GlQuality::kFast, GlQuality::kFull}) {
    GlQuality parsed = GlQuality::kHot;
    ok(gl_quality_from_id(gl_quality_id(quality), &parsed), "quality parses");
    ok(parsed == quality, "quality round-trips");
  }

  // ── capabilities and startup ─────────────────────────────────────────────
  const std::vector<std::string> extensions = {
      "GL_ARB_vertex_buffer_object", "GL_ARB_texture_float",
      "GL_ATI_texture_float", "GL_ARB_texture_non_power_of_two",
      "GL_ARB_texture_filter_anisotropic",
      "GL_EXT_texture_filter_anisotropic", "GL_APPLE_fence",
      "GL_ARB_framebuffer_object", "GL_VENDOR_unknown_extension"};
  GlCapabilities caps = parse_gl_capabilities(extensions, 4, 1, "4.10");
  ok(caps.has_vbo(), "VBO extension parsed");
  ok(caps.has_float_textures(), "float texture extension parsed");
  ok(caps.has(kGlAtiTextureFloat), "ATI float texture extension parsed");
  ok(caps.has(kGlTextureNpot), "NPOT extension parsed");
  ok(caps.has(kGlTextureFilterAnisotropic), "ARB anisotropic parsed");
  ok(caps.has(kGlExtTextureFilterAnisotropic), "EXT anisotropic parsed");
  ok(caps.has(kGlAppleFence), "Apple fence parsed");
  ok(caps.has_framebuffer(), "framebuffer parsed");
  ok(caps.has_modern_context(), "4.1 is a modern context");
  ok(caps.glsl_version == "4.10", "GLSL version is kept");
  ok(known_gl_extension_ids().size() == 8, "eight observed extensions");

  GlCapabilities old = parse_gl_capabilities({"GL_ARB_vertex_buffer_object"},
                                              2, 1, "1.20");
  ok(!old.has_modern_context(), "2.1 is not a modern context");
  ok(old.has_vbo(), "2.1 still has VBO support");

  GlStartupProbe probe =
      probe_gl_startup(full_caps(), true, true, true);
  ok(probe.complete(), "full probe completes");
  GlStartupProbe no_context = probe_gl_startup(full_caps(), false, true, true);
  ok(!no_context.complete(), "missing context is incomplete");
  ok(no_context.missing.size() == 1, "missing context has one reason");
  GlStartupProbe no_vbo = probe_gl_startup(old, true, false, true);
  ok(!no_vbo.complete(), "blocked VBO is incomplete");
  ok(!no_vbo.missing.empty(), "blocked VBO has a reason");

  // ── preferences ──────────────────────────────────────────────────────────
  const GlPreferenceKey keys[] = {
      GlPreferenceKey::kVboMode,
      GlPreferenceKey::kTopologyTransparency,
      GlPreferenceKey::kTopologyVertexCulling,
      GlPreferenceKey::kProceduralDrawing,
      GlPreferenceKey::kVerticalSync,
      GlPreferenceKey::kApplicationSync,
      GlPreferenceKey::kMaxDrawItems,
      GlPreferenceKey::kOcioCorrection,
      GlPreferenceKey::kGhostMeshOpacity,
      GlPreferenceKey::kBoundingBoxThreshold,
      GlPreferenceKey::kBoundingBoxInAnimation,
      GlPreferenceKey::kPointSize,
      GlPreferenceKey::kSelectedPointScale,
      GlPreferenceKey::kXraySelection,
      GlPreferenceKey::kXrayVertexModel};
  ok(sizeof(keys) / sizeof(keys[0]) == 15, "fifteen observed preferences");
  for (GlPreferenceKey key : keys) {
    GlPreferenceKey parsed = GlPreferenceKey::kVboMode;
    ok(gl_preference_from_id(gl_preference_id(key), &parsed),
       "preference id parses");
    ok(parsed == key, "preference id round-trips");
    ok(gl_preference_label(key) != nullptr, "preference has a label");
  }
  ok(std::string(gl_preference_id(GlPreferenceKey::kBoundingBoxThreshold)) ==
         "glBoundingBoxTheshold",
     "the observed preference typo is preserved");
  ok(!gl_preference_from_id("glUnknown", nullptr),
     "unknown preference rejected");

  GlPreferences prefs;
  ok(prefs.set_value(GlPreferenceKey::kGhostMeshOpacity, 2.0),
     "opacity clamps");
  near(prefs.ghost_mesh_opacity, 1.0, "opacity clamped to one");
  ok(prefs.set_value(GlPreferenceKey::kGhostMeshOpacity, -1.0),
     "negative opacity accepted as zero");
  near(prefs.ghost_mesh_opacity, 0.0, "opacity clamped to zero");
  ok(!prefs.set_value(GlPreferenceKey::kPointSize, 0.0),
     "zero point size rejected");
  ok(prefs.set_value(GlPreferenceKey::kMaxDrawItems, 12.4),
     "draw limit rounds");
  ok(prefs.max_draw_items == 12, "draw limit rounded");
  ok(!prefs.set_value(GlPreferenceKey::kProceduralDrawing,
                      std::nan("")),
     "non-finite preference rejected");
  near(prefs.value(GlPreferenceKey::kMaxDrawItems), 12.0,
       "value reads back");

  // ── draw plan: legacy paths ──────────────────────────────────────────────
  GlPreferences defaults;
  GlDrawRequest wire;
  wire.draw_type = ViewDrawType::kWire;
  wire.draw_style = ViewDrawStyle::kShadeSolid;
  wire.index_count = 6;
  GlDrawPlan wire_plan = plan_gl_draw(wire, defaults, caps);
  ok(wire_plan.ok(), "wire plan is valid");
  ok(wire_plan.path == GlDrawPath::kVboClientArrays,
     "VBO mode selects the VBO client-array path");
  ok(wire_plan.primitive == GlPrimitive::kLines, "wire draws lines");
  ok(wire_plan.indexed, "wire plan is indexed");
  ok(wire_plan.mesh_index_count == 6, "wire plan keeps the index count");

  GlPreferences no_vbo_prefs = defaults;
  no_vbo_prefs.vbo_mode = false;
  GlDrawPlan client_plan = plan_gl_draw(wire, no_vbo_prefs, caps);
  ok(client_plan.path == GlDrawPath::kClientArrays,
     "VBO preference off selects client arrays");

  GlCapabilities no_vbo_caps = full_caps();
  no_vbo_caps.extensions &= ~unsigned(kGlVbo);
  GlDrawPlan forced_client = plan_gl_draw(wire, defaults, no_vbo_caps);
  ok(forced_client.path == GlDrawPath::kClientArrays,
     "missing VBO extension falls back to client arrays");

  GlDrawRequest advanced;
  advanced.draw_type = ViewDrawType::kAdvancedGl;
  advanced.draw_style = ViewDrawStyle::kAdvancedGl;
  advanced.index_count = 3;
  GlDrawPlan advanced_plan = plan_gl_draw(advanced, defaults, caps);
  ok(advanced_plan.path == GlDrawPath::kVboClientArrays,
     "advanced GL stays on the legacy path");
  ok(advanced_plan.shader, "advanced GL uses a shader");
  ok(advanced_plan.material.language == GlShaderLanguage::kArb,
     "legacy material program is ARB");
  ok(advanced_plan.material.generated_program,
     "advanced GL selects the generated material program");

  // ── draw plan: modern path ───────────────────────────────────────────────
  GlDrawRequest gnz;
  gnz.draw_type = ViewDrawType::kGnzGl;
  gnz.draw_style = ViewDrawStyle::kShadeSmooth;
  gnz.index_count = 3;
  GlDrawPlan gnz_plan = plan_gl_draw(gnz, defaults, caps);
  ok(gnz_plan.ok(), "modern plan is valid with a 3.2+ context");
  ok(gnz_plan.path == GlDrawPath::kVao, "Gnz uses VAO");
  ok(gnz_plan.shader, "Gnz uses a shader");
  ok(gnz_plan.material.language == GlShaderLanguage::kGlsl,
     "modern material program is GLSL");

  GlDrawPlan old_gnz = plan_gl_draw(gnz, defaults, old);
  ok(!old_gnz.ok(), "Gnz refuses a pre-3.2 context");
  ok(old_gnz.path == GlDrawPath::kNone, "refused Gnz has no draw path");

  // ── draw plan: validation and fallback ───────────────────────────────────
  GlDrawRequest empty = wire;
  empty.index_count = 0;
  ok(!plan_gl_draw(empty, defaults, caps).ok(),
     "empty index buffer is refused");

  GlDrawRequest instanced = wire;
  instanced.instance_count = 3;
  GlDrawPlan instanced_plan = plan_gl_draw(instanced, defaults, caps);
  ok(instanced_plan.instanced, "instance count selects instancing");
  ok(instanced_plan.draw_calls == 2, "instanced draw uses two calls");

  GlDrawRequest textured;
  textured.draw_type = ViewDrawType::kTexture;
  textured.draw_style = ViewDrawStyle::kShadeSmoothTextured;
  textured.index_count = 3;
  textured.has_texcoords = false;
  ok(!plan_gl_draw(textured, defaults, caps).ok(),
     "textured draw without texcoords is refused");

  GlDrawRequest texture_type;
  texture_type.draw_type = ViewDrawType::kTexture;
  texture_type.draw_style = ViewDrawStyle::kShadeSolid;
  texture_type.index_count = 3;
  texture_type.has_texcoords = false;
  ok(!plan_gl_draw(texture_type, defaults, caps).ok(),
     "texture draw type without texcoords is refused");

  GlDrawRequest vertex_color;
  vertex_color.draw_type = ViewDrawType::kShaded;
  vertex_color.draw_style = ViewDrawStyle::kShadeVertexColor;
  vertex_color.index_count = 3;
  vertex_color.has_vertex_colors = false;
  ok(!plan_gl_draw(vertex_color, defaults, caps).ok(),
     "vertex color draw without colors is refused");

  GlPreferences box_prefs = defaults;
  box_prefs.bounding_box_threshold = 1;
  GlDrawRequest boxed;
  boxed.draw_type = ViewDrawType::kShaded;
  boxed.draw_style = ViewDrawStyle::kShadeSmooth;
  boxed.index_count = 12;  // four triangles > threshold
  GlDrawPlan box_plan = plan_gl_draw(boxed, box_prefs, caps);
  ok(box_plan.ok(), "bounding-box fallback is a valid plan");
  ok(box_plan.bounding_box, "large mesh selects the bounding box");
  ok(box_plan.primitive == GlPrimitive::kLines, "bounding box draws lines");
  ok(box_plan.buffers == 0, "bounding box binds no mesh buffers");
  ok(box_plan.mesh_index_count == 0, "bounding box consumes no indices");
  ok(!box_plan.material.has_material, "bounding box drops the material");

  GlPreferences points_prefs = defaults;
  points_prefs.point_size = 3.0;
  points_prefs.selected_point_scale = 2.0;
  GlDrawRequest points;
  points.draw_type = ViewDrawType::kVertexMap;
  points.draw_style = ViewDrawStyle::kShadeSolid;
  points.index_count = 1;
  points.selected = true;
  GlDrawPlan point_plan = plan_gl_draw(points, points_prefs, caps);
  ok(point_plan.primitive == GlPrimitive::kPoints, "vertex map draws points");
  near(point_plan.point_size, 6.0, "selected points scale up");

  GlPreferences topology_prefs = defaults;
  topology_prefs.procedural_drawing = false;
  topology_prefs.topology_transparency = true;
  GlDrawRequest topology;
  topology.draw_type = ViewDrawType::kShaded;
  topology.draw_style = ViewDrawStyle::kShadeSmooth;
  topology.index_count = 3;
  topology.topology_overlay = true;
  GlDrawPlan topology_plan = plan_gl_draw(topology, topology_prefs, caps);
  ok(topology_plan.topology, "topology overlay is planned");
  ok(!topology_plan.procedural, "procedural drawing preference is honored");

  // ── material plan ────────────────────────────────────────────────────────
  PlanMaterial material = textured_material();
  GlDrawRequest mat_request;
  mat_request.draw_type = ViewDrawType::kAdvancedGl;
  mat_request.draw_style = ViewDrawStyle::kAdvancedGl;
  mat_request.index_count = 3;
  mat_request.material = &material;
  mat_request.reflection_available = true;
  GlDrawPlan mat_plan = plan_gl_draw(mat_request, defaults, caps);
  ok(mat_plan.ok(), "material plan is valid");
  ok(mat_plan.material.has_material, "material plan marks the material");
  ok(mat_plan.material.texture_units == 7, "seven sampled material textures");
  ok(mat_plan.material.textures.size() == 7, "seven texture bindings");
  ok(mat_plan.material.textures[0].semantic == GlTextureSemantic::kAlbedo,
     "albedo binds first");
  ok(mat_plan.material.textures[0].unit == 0, "albedo binds unit zero");
  ok(mat_plan.material.textures[6].semantic == GlTextureSemantic::kCoatNormal,
     "coat normal binds last");
  ok(mat_plan.material.textures[6].unit == 6, "coat normal binds unit six");
  ok(mat_plan.material.textures[0].uniform == "uAlbedo",
     "albedo sampler uniform is stable");
  ok(mat_plan.material.textures[0].srgb, "sRGB albedo is marked");
  ok(mat_plan.material.specular, "specular channel is planned");
  ok(mat_plan.material.emission, "emission channel is planned");
  ok(mat_plan.material.bump, "bump/normal channel is planned");
  ok(mat_plan.material.reflection, "reflection channel is planned");
  ok(mat_plan.material.needs_texcoords, "material textures need texcoords");
  ok(mat_plan.texture, "material draw binds texture units");
  ok(mat_plan.buffers & kGlTexCoordBuffer, "material draw requests texcoords");
  ok(mat_plan.shader, "material draw uses a shader");

  PlanMaterial transparent = material;
  transparent.transmission = 0.5;
  GlDrawRequest transparent_request = mat_request;
  transparent_request.material = &transparent;
  GlDrawPlan transparent_plan =
      plan_gl_draw(transparent_request, defaults, caps);
  ok(transparent_plan.transparent_pass,
     "transmission enters the transparent pass");
  ok(transparent_plan.material.transparent,
     "material plan marks transmission");

  PlanMaterial constants;
  constants.texture.kind = kTextureConstant;
  constants.roughness_texture.kind = kTextureConstant;
  constants.specular_texture.kind = kTextureConstant;
  constants.specular = 0.0;
  GlDrawRequest constant_request = mat_request;
  constant_request.material = &constants;
  constant_request.reflection_available = false;
  GlDrawPlan constant_plan = plan_gl_draw(constant_request, defaults, caps);
  ok(constant_plan.material.texture_units == 0,
     "constant textures bind no sampler");
  ok(!constant_plan.material.specular, "zero specular needs no channel");
  ok(!constant_plan.material.reflection, "no environment means no reflection");

  GlPreferences ocio = defaults;
  ocio.ocio_correction = true;
  GlDrawPlan ocio_plan = plan_gl_draw(mat_request, ocio, caps);
  ok(ocio_plan.material.ocio, "OCIO correction reaches the material plan");

  GlMaterialPlan too_many =
      plan_gl_material(material, ViewDrawStyle::kAdvancedGl,
                       GlDrawPath::kClientArrays, defaults, caps, true, 3);
  ok(!too_many.ok(), "texture unit overflow is refused");
  ok(too_many.error.find("texture units") != std::string::npos,
     "texture unit overflow has a reason");

  GlDrawRequest no_uv = mat_request;
  no_uv.has_texcoords = false;
  ok(!plan_gl_draw(no_uv, defaults, caps).ok(),
     "material textures without texcoords are refused");

  GlDrawPlan bad_material =
      plan_gl_draw(mat_request, defaults, old);
  ok(bad_material.ok(),
     "legacy material program does not need a 3.2+ context");

  GlMaterialPlan bad_modern =
      plan_gl_material(material, ViewDrawStyle::kAdvancedGl,
                       GlDrawPath::kVao, defaults, old, true);
  ok(!bad_modern.ok(), "material GLSL path refuses a pre-3.2 context");

  // A textured style still needs UVs even when every texture is constant.
  GlDrawRequest textured_constant = constant_request;
  textured_constant.draw_style = ViewDrawStyle::kShadeSmoothTextured;
  textured_constant.has_texcoords = false;
  ok(!plan_gl_draw(textured_constant, defaults, caps).ok(),
     "textured style alone still requires texcoords");

  // ── mesh-bin invalidation ────────────────────────────────────────────────
  MeshBinState bin;
  ok(!bin.valid(), "new mesh bin is dirty");
  ok(bin.dirty() == kMeshBinAll, "new mesh bin needs every layer");
  bin.mark_valid();
  ok(bin.valid(), "mesh bin can be marked valid");
  bin.invalidate(kMeshBinShading | kMeshBinVertices);
  ok(!bin.valid(), "invalidated mesh bin is dirty");
  ok(mesh_bin_update_names(bin.dirty()) == "shading, vertices",
     "dirty reasons are named in order");
  ok(std::string(mesh_bin_update_id(kMeshBinFur)) == "fur",
     "fur update has an id");
  bin.mark_valid();

  MeshBinValidation validation;
  validation.gl_initialized = true;
  validation.has_draw_layers = true;
  validation.gl_context = 1;
  validation.required_context = 1;
  std::string err;
  ok(validate_mesh_bin(bin, validation, &err), "valid bin validates");
  MeshBinState clean;
  clean.mark_valid();
  ok(validate_mesh_bin(clean, validation, &err), "clean bin validates");
  validation.gl_initialized = false;
  ok(!validate_mesh_bin(clean, validation, &err),
     "bin refuses pre-OpenGL draw");
  ok(err.find("OpenGL") != std::string::npos, "pre-OpenGL reason names GL");

  validation.gl_initialized = true;
  validation.gl_context = 2;
  ok(!validate_mesh_bin(clean, validation, &err),
     "bin refuses a foreign GL context");
  validation.gl_context = 1;
  validation.has_draw_layers = false;
  ok(!validate_mesh_bin(clean, validation, &err),
     "bin refuses a missing draw layer");
  validation.has_draw_layers = true;
  bin.invalidate(kMeshBinDisplacement);
  ok(!validate_mesh_bin(bin, validation, &err),
     "dirty bin is refused");
  ok(err.find("displacement") != std::string::npos,
     "dirty reason names the layer");

  // ── procedural selection buffers ─────────────────────────────────────────
  Mesh mesh;
  Tri tri0;
  tri0.v0 = Vec3{0, 0, 0};
  tri0.v1 = Vec3{1, 0, 0};
  tri0.v2 = Vec3{0, 1, 0};
  Tri tri1;
  tri1.v0 = Vec3{1, 0, 0};
  tri1.v1 = Vec3{1, 1, 0};
  tri1.v2 = Vec3{0, 1, 0};
  mesh.tris = {tri0, tri1};
  SelectionBufferCounts counts = selection_buffer_counts(mesh);
  ok(counts.vertices == 4, "welded selection vertices");
  ok(counts.edges == 5, "unique selection edges");
  ok(counts.faces == 2, "baked selection faces");
  ok(counts.triangles == 2, "baked selection triangles");

  std::printf("gl_viewport_smoke: PASS (%d checks)\n", checks);
  return 0;
}
