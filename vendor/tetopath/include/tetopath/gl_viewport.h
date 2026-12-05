// tetopath — portable viewport draw backend (docs/design/50).
//
// This is the clean-room backend half of the Host 17.1 viewport observations:
// draw types, draw styles, quality tiers, capability probes, preferences,
// mesh-bin invalidation, and the draw-plan decision between the legacy
// client-array path and the modern VAO/GLSL path. It makes no GL calls and
// owns no window. A shell feeds it the probed capabilities and a mesh summary;
// the plan says which path, which buffers, and which state the draw needs.
//
// The points that are *observable* are catalog data. The points that are
// *policy* (for example what a missing VBO means, or how a style maps to a
// primitive) are Teto decisions, recorded in docs/design/50 and pinned by
// tests/gl_viewport_smoke.cpp.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "tetopath/material.h"
#include "tetopath/mesh.h"

namespace tetopath {

// `=view-drawtype` values. `advgl` is a distinct legacy backend, not an alias
// for `gnzgl`; the shader modes are siblings in the same option table.
enum class ViewDrawType : int {
  kWire = 0,
  kSketch,
  kVertexMap,
  kShaded,
  kTexture,
  kAdvancedGl,
  kGnzGl,
  kShader1,
  kShader2,
  kShader3,
};

const char* view_draw_type_id(ViewDrawType type);
const char* view_draw_type_label(ViewDrawType type);
bool view_draw_type_from_id(std::string_view id, ViewDrawType* out);

// The AGL draw-style tokens. The list is deliberately closed: unknown styles
// are rejected instead of being mapped onto a nearby one.
enum class ViewDrawStyle : int {
  kAdvancedGl = 0,
  kXray,
  kShadeFlat,
  kShadeSmooth,
  kShadeSmoothTextured,
  kShadeVertexColor,
  kShadeFlatTextured,
  kShadeSolid,
  kTexturedModulate,
  kTexturedModulateFlat,
};

const char* view_draw_style_id(ViewDrawStyle style);
const char* view_draw_style_label(ViewDrawStyle style);
bool view_draw_style_from_id(std::string_view id, ViewDrawStyle* out);

enum class GlQuality : int { kHot = 0, kFast, kFull };
const char* gl_quality_id(GlQuality quality);
bool gl_quality_from_id(std::string_view id, GlQuality* out);

// Extension probes observed at startup. The bit values are internal; the
// string ids are the observed extension names.
enum GlCapability : unsigned {
  kGlVbo = 1u << 0,
  kGlTextureFloat = 1u << 1,
  kGlAtiTextureFloat = 1u << 2,
  kGlTextureNpot = 1u << 3,
  kGlTextureFilterAnisotropic = 1u << 4,
  kGlExtTextureFilterAnisotropic = 1u << 5,
  kGlAppleFence = 1u << 6,
  kGlFramebufferObject = 1u << 7,
};

struct GlCapabilities {
  unsigned extensions = 0;
  int major = 2;
  int minor = 1;
  std::string glsl_version;

  bool has(GlCapability capability) const {
    return (extensions & static_cast<unsigned>(capability)) != 0;
  }
  bool has_vbo() const { return has(kGlVbo); }
  bool has_float_textures() const {
    return has(kGlTextureFloat) || has(kGlAtiTextureFloat);
  }
  bool has_framebuffer() const { return has(kGlFramebufferObject); }
  bool has_modern_context() const { return major > 3 || (major == 3 && minor >= 2); }
};

// Parses the extension strings the startup probe queried. Unknown strings are
// ignored; the caller can compare them with the known list for diagnostics.
GlCapabilities parse_gl_capabilities(const std::vector<std::string>& extensions,
                                     int major, int minor,
                                     std::string glsl_version = {});
std::vector<std::string> known_gl_extension_ids();

// The startup report keeps the hardware facts and the failures separate so
// a shell can show "why the viewport did not start" without guessing.
struct GlStartupProbe {
  GlCapabilities capabilities;
  bool context_ready = false;
  bool vbo_allowed = true;
  bool framebuffer_created = false;
  std::vector<std::string> missing;

  bool complete() const {
    return context_ready && vbo_allowed && framebuffer_created && missing.empty();
  }
};

GlStartupProbe probe_gl_startup(const GlCapabilities& capabilities,
                                bool context_ready, bool vbo_allowed,
                                bool framebuffer_created);

// The 15 observed AGL preferences. They are viewport state, never scene data.
enum class GlPreferenceKey : int {
  kVboMode = 0,
  kTopologyTransparency,
  kTopologyVertexCulling,
  kProceduralDrawing,
  kVerticalSync,
  kApplicationSync,
  kMaxDrawItems,
  kOcioCorrection,
  kGhostMeshOpacity,
  kBoundingBoxThreshold,
  kBoundingBoxInAnimation,
  kPointSize,
  kSelectedPointScale,
  kXraySelection,
  kXrayVertexModel,
};

const char* gl_preference_id(GlPreferenceKey key);
const char* gl_preference_label(GlPreferenceKey key);
bool gl_preference_from_id(std::string_view id, GlPreferenceKey* out);

struct GlPreferences {
  bool vbo_mode = true;
  bool topology_transparency = true;
  bool topology_vertex_culling = true;
  bool procedural_drawing = true;
  bool vertical_sync = true;
  bool application_sync = true;
  int max_draw_items = 200000;
  bool ocio_correction = false;
  double ghost_mesh_opacity = 0.35;
  int bounding_box_threshold = 500000;
  bool bounding_box_in_animation = false;
  double point_size = 4.0;
  double selected_point_scale = 1.5;
  bool xray_selection = true;
  bool xray_vertex_model = true;

  double value(GlPreferenceKey key) const;
  bool set_value(GlPreferenceKey key, double value);
};

enum class GlDrawPath : int {
  kNone = 0,
  kClientArrays,
  kVboClientArrays,
  kVao,
};

const char* gl_draw_path_id(GlDrawPath path);
enum class GlPrimitive : int { kPoints = 0, kLines, kTriangles };
const char* gl_primitive_id(GlPrimitive primitive);

enum GlBufferBinding : unsigned {
  kGlVertexBuffer = 1u << 0,
  kGlNormalBuffer = 1u << 1,
  kGlColorBuffer = 1u << 2,
  kGlTexCoordBuffer = 1u << 3,
};

// ── material binding (AGL evidence) ─────────────────────────────────────────
//
// The AGL stage builds one material program per draw style (ARB for the legacy
// client-array path, GLSL for the modern path) and feeds it textures,
// specular, emission, transparency, and reflection. AGL refuses a shader that
// has a texture but no surface texcoords. The plan below is the portable form
// of that contract: deterministic texture units, the program token, and the
// loud error instead of a silently untextured surface.
enum class GlShaderLanguage : int { kArb = 0, kGlsl };
const char* gl_shader_language_id(GlShaderLanguage language);

enum class GlTextureSemantic : int {
  kAlbedo = 0,
  kRoughness,
  kSpecular,
  kBump,
  kNormal,
  kCoatBump,
  kCoatNormal,
};

const char* gl_texture_semantic_id(GlTextureSemantic semantic);
const char* gl_texture_semantic_label(GlTextureSemantic semantic);

struct GlTextureBinding {
  GlTextureSemantic semantic = GlTextureSemantic::kAlbedo;
  int unit = 0;
  int image = -1;  // PlanTexture::image; -1 means procedural
  bool procedural = false;
  bool srgb = false;
  bool repeat = true;
  std::string uniform;  // Teto-owned sampler uniform name
};

// The material half of a draw. `has_material` is false when the caller passed
// no PlanMaterial; the draw then uses the style's solid program.
struct GlMaterialPlan {
  bool has_material = false;
  const char* program = "solid";
  GlShaderLanguage language = GlShaderLanguage::kGlsl;
  bool generated_program = false;  // advanced_gl's generated material program
  bool textured = false;
  bool specular = false;
  bool emission = false;
  bool bump = false;
  bool reflection = false;
  bool transparent = false;
  bool ocio = false;
  bool needs_texcoords = false;
  int texture_units = 0;
  std::vector<GlTextureBinding> textures;
  std::string error;

  bool ok() const { return error.empty(); }
};

// Program token for a draw style. `advanced_gl` selects the generated material
// program; the other tokens are the observed AGL draw-style names.
const char* gl_material_program_id(ViewDrawStyle style);
GlMaterialPlan plan_gl_material(const PlanMaterial& material,
                                ViewDrawStyle style, GlDrawPath path,
                                const GlPreferences& preferences,
                                const GlCapabilities& capabilities,
                                bool reflection_available = false,
                                int max_texture_units = 8);

// The shell supplies only facts it already knows from the mesh snapshot.
struct GlDrawRequest {
  ViewDrawType draw_type = ViewDrawType::kAdvancedGl;
  ViewDrawStyle draw_style = ViewDrawStyle::kShadeSmooth;
  GlQuality quality = GlQuality::kFull;
  bool has_texcoords = true;
  bool has_normals = true;
  bool has_vertex_colors = false;
  bool selected = false;
  bool ghosted = false;
  bool animated = false;
  bool topology_overlay = false;
  int index_count = 0;
  int instance_count = 1;
  // Optional resolved material. The AGL material program is only as honest as
  // the PlanMaterial it binds; passing null keeps the style's solid program.
  const PlanMaterial* material = nullptr;
  bool reflection_available = false;
};

// A plan is data: the shell binds `buffers`, uses `primitive`, and draws
// `index_count` indices. An empty `error` with path `kNone` is not a valid
// plan; callers must check `ok()`.
struct GlDrawPlan {
  GlDrawPath path = GlDrawPath::kNone;
  GlPrimitive primitive = GlPrimitive::kTriangles;
  unsigned buffers = 0;
  bool indexed = false;
  bool instanced = false;
  bool shader = false;
  bool texture = false;
  bool lighting = false;
  bool xray = false;
  bool procedural = false;
  bool topology = false;
  bool bounding_box = false;
  bool generate_normals = false;
  bool transparent_pass = false;
  int draw_calls = 0;
  // Index count consumed by the draw; zero on the bounding-box fallback.
  int mesh_index_count = 0;
  double point_size = 1.0;
  double opacity = 1.0;
  // Material program binding for this draw (AGL evidence). Empty when the
  // draw has no material; `error` is mirrored into the draw's validation.
  GlMaterialPlan material;
  std::string error;

  bool ok() const { return path != GlDrawPath::kNone && error.empty(); }
};

GlDrawPlan plan_gl_draw(const GlDrawRequest& request,
                        const GlPreferences& preferences,
                        const GlCapabilities& capabilities);

// Mesh-bin invalidation reasons observed in the draw path. A dirty bin is not
// drawn; the shell must update the matching layers first.
enum MeshBinUpdate : unsigned {
  kMeshBinShading = 1u << 0,
  kMeshBinTexCoords = 1u << 1,
  kMeshBinDisplacement = 1u << 2,
  kMeshBinVertices = 1u << 3,
  kMeshBinFur = 1u << 4,
  kMeshBinAll = kMeshBinShading | kMeshBinTexCoords | kMeshBinDisplacement |
                kMeshBinVertices | kMeshBinFur,
};

const char* mesh_bin_update_id(MeshBinUpdate update);
std::string mesh_bin_update_names(unsigned updates);

class MeshBinState {
 public:
  explicit MeshBinState(unsigned dirty = kMeshBinAll) : dirty_(dirty) {}

  void invalidate(unsigned updates) { dirty_ |= updates; }
  void mark_valid() { dirty_ = 0; }
  bool valid() const { return dirty_ == 0; }
  unsigned dirty() const { return dirty_; }

 private:
  unsigned dirty_ = kMeshBinAll;
};

struct MeshBinValidation {
  bool gl_initialized = false;
  bool has_draw_layers = false;
  int gl_context = -1;
  int required_context = -1;
};

// Returns false with a human-readable reason when the bin cannot be drawn.
bool validate_mesh_bin(const MeshBinState& state,
                       const MeshBinValidation& validation,
                       std::string* err);

struct SelectionBufferCounts {
  int vertices = 0;
  int edges = 0;
  int faces = 0;
  int triangles = 0;
};

// Counts the procedural selection buffers the viewport would build: welded
// vertices (by exact baked position), unique undirected edges, and baked
// triangle faces.
SelectionBufferCounts selection_buffer_counts(const Mesh& mesh);

}  // namespace tetopath
