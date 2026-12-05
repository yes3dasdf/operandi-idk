// tetopath — portable modeling tool and operator backend. See docs/design/50.
#include "tetopath/model_tools.h"

#include <algorithm>
#include <array>
#include <utility>

namespace tetopath {

namespace {

struct IdPair {
  const char* id;
  int value;
};

template <typename T, std::size_t N>
bool lookup_id(const std::array<IdPair, N>& table, std::string_view id,
               T* out) {
  for (const IdPair& pair : table) {
    if (id == pair.id) {
      *out = static_cast<T>(pair.value);
      return true;
    }
  }
  return false;
}

struct ToolRow {
  const char* id;
  const char* label;
  const char* group;
  ModelToolKind kind;
  const char* description;
};

// The 43 tool definitions named in cmdhelptools.cfg, plus the named primitive,
// UV, and sculpt/paint tools from the same observation set. Ids are stable
// Teto command names; labels are the observed user-facing names.
constexpr std::array<ToolRow, 63> c_tools = {{
    {"tool.polygon_bevel", "Polygon Bevel", "poly", ModelToolKind::kPolygon,
     "Interactive bevel tool; a repeatable tool that creates a tool operation."},
    {"tool.polygon_extrude", "Polygon Extrude", "poly", ModelToolKind::kPolygon,
     "Interactive extrude tool."},
    {"tool.polygon_inset", "Polygon Inset", "poly", ModelToolKind::kPolygon,
     "Interactive inset tool."},
    {"tool.polygon_shift", "Polygon Shift", "poly", ModelToolKind::kPolygon,
     "Moves polygons along their normals with a rim."},
    {"tool.polygon_slice", "Polygon Slice", "poly", ModelToolKind::kPolygon,
     "Interactive knife/slice tool."},
    {"tool.loop_slice", "Loop Slice", "edge", ModelToolKind::kEdge,
     "Interactive edge-loop insertion tool."},
    {"tool.polygon_smooth_shift", "Polygon Smooth Shift", "poly",
     ModelToolKind::kPolygon, "Smooth-shift variant of shift."},
    {"tool.contour_tool", "Contour Tool", "gen", ModelToolKind::kPolygon,
     "Draws contour geometry over a surface."},
    {"tool.polygon_axis_slice", "Polygon Axis Slice", "poly",
     ModelToolKind::kPolygon, "Slices along a world/local axis."},
    {"tool.polygon_reduction", "Polygon Reduction", "poly",
     ModelToolKind::kPolygon, "Interactive decimation tool."},
    {"tool.spikey", "Spikey", "poly", ModelToolKind::kPolygon,
     "Spikes or insets polygons."},
    {"tool.polygon_mirror", "Polygon Mirror", "poly", ModelToolKind::kPolygon,
     "Mirrors selected polygons."},
    {"tool.polygon_lathe", "Polygon Lathe", "poly", ModelToolKind::kPolygon,
     "Lathes a profile around an axis."},
    {"tool.sketch_extrude", "Sketch Extrude", "gen", ModelToolKind::kPolygon,
     "Sweeps a profile along a drawn path."},
    {"tool.curve_extrude", "Curve Extrude", "gen", ModelToolKind::kPolygon,
     "Extrudes polygons along a curve."},
    {"tool.curve_clone", "Curve Clone", "gen", ModelToolKind::kPolygon,
     "Clones geometry along a curve."},
    {"tool.polygon_array", "Polygon Array", "poly", ModelToolKind::kPolygon,
     "Arrays polygons."},
    {"tool.polygon_radial_array", "Polygon Radial Array", "poly",
     ModelToolKind::kPolygon, "Radially arrays polygons."},
    {"tool.polygon_clone", "Polygon Clone", "poly", ModelToolKind::kPolygon,
     "Clones polygons."},
    {"tool.bridge", "Bridge", "edge", ModelToolKind::kEdge,
     "Bridges two edge loops with new polygons."},
    {"tool.edge_extend", "Edge Extend", "edge", ModelToolKind::kEdge,
     "Extends edges."},
    {"tool.edge_slice", "Edge Slice", "edge", ModelToolKind::kEdge,
     "Slices edges with a knife."},
    {"tool.add_loop", "Add Loop", "edge", ModelToolKind::kEdge,
     "Adds an edge loop."},
    {"tool.add_point", "Add Point", "edge", ModelToolKind::kEdge,
     "Adds a point on an edge."},
    {"tool.edge_bevel", "Edge Bevel", "edge", ModelToolKind::kEdge,
     "Bevels edges."},
    {"tool.edge_extrude", "Edge Extrude", "edge", ModelToolKind::kEdge,
     "Extrudes edges."},
    {"tool.slide", "Slide", "edge", ModelToolKind::kEdge, "Slides edges."},
    {"tool.vertex_merge", "Vertex Merge", "vert", ModelToolKind::kVertex,
     "Merges vertices within a threshold."},
    {"tool.vertex_bevel", "Vertex Bevel", "vert", ModelToolKind::kVertex,
     "Bevels vertices."},
    {"tool.vertex_extrude", "Vertex Extrude", "vert", ModelToolKind::kVertex,
     "Extrudes vertices."},
    {"tool.move", "Move", "xfrm", ModelToolKind::kTransform,
     "Base transform tool; the transform tools share action center, axis, and "
     "falloff."},
    {"tool.axis_rotate", "Axis Rotate", "xfrm", ModelToolKind::kTransform,
     "Rotates around a chosen action axis."},
    {"tool.scale", "Scale", "xfrm", ModelToolKind::kTransform,
     "Scales around the action center."},
    {"tool.stretch", "Stretch", "xfrm", ModelToolKind::kTransform,
     "Non-uniform stretch tool."},
    {"tool.soft_drag", "Soft Drag", "xfrm", ModelToolKind::kTransform,
     "Drag with falloff-based soft selection."},
    {"tool.transform", "Transform", "xfrm", ModelToolKind::kTransform,
     "Composite move/rotate/scale tool."},
    {"tool.thicken", "Thicken", "gen", ModelToolKind::kSolid,
     "Thickens surfaces into shells."},
    {"tool.solid_sketch", "Solid Sketch", "gen", ModelToolKind::kSolid,
     "Draws closed solids directly."},
    {"tool.topology_pen", "Topology Pen", "topology",
     ModelToolKind::kTopology,
     "Draws polygons and edges in the retopology workflow."},
    {"tool.retopo_sketch", "Retopo Sketch", "retopo",
     ModelToolKind::kTopology,
     "Sketches retopology edges over a reference surface."},
    {"tool.sculpt_push_tool", "Sculpt Push Tool", "sculpt",
     ModelToolKind::kSculptPaint,
     "Sculpt brush implemented as a modeling tool."},
    {"tool.lattice", "Lattice", "util", ModelToolKind::kUtility,
     "Deforms through a lattice cage."},
    {"tool.text_tool", "Text Tool", "util", ModelToolKind::kUtility,
     "Generates polygon text."},
    {"tool.cube_primitive", "Cube Primitive", "prim", ModelToolKind::kPrimitive,
     "Parametric cube source."},
    {"tool.sphere_primitive", "Sphere Primitive", "prim",
     ModelToolKind::kPrimitive, "Parametric sphere source."},
    {"tool.cylinder_primitive", "Cylinder Primitive", "prim",
     ModelToolKind::kPrimitive, "Parametric cylinder source."},
    {"tool.torus_primitive", "Torus Primitive", "prim", ModelToolKind::kPrimitive,
     "Parametric torus source."},
    {"tool.capsule_primitive", "Capsule Primitive", "prim",
     ModelToolKind::kPrimitive, "Parametric capsule source."},
    {"tool.tube_primitive", "Tube Primitive", "prim", ModelToolKind::kPrimitive,
     "Parametric tube source."},
    {"tool.b_spline", "B-Spline", "prim", ModelToolKind::kPrimitive,
     "Spline primitive."},
    {"tool.bezier_curve", "Bezier Curve", "prim", ModelToolKind::kPrimitive,
     "Bezier primitive."},
    {"tool.sketch", "Sketch", "prim", ModelToolKind::kPrimitive,
     "Freehand sketch primitive."},
    {"tool.uv_unwrap", "UV Unwrap", "uv", ModelToolKind::kUv,
     "Automatic UV unwrap tool."},
    {"tool.uv_pelt", "UV Pelt", "uv", ModelToolKind::kUv,
     "Pelt-based unwrap tool."},
    {"tool.uv_relax", "UV Relax", "uv", ModelToolKind::kUv,
     "Relaxes UV distortion."},
    {"tool.uv_peeler", "UV Peeler", "uv", ModelToolKind::kUv,
     "Peels UV islands."},
    {"tool.create_uv", "Create UV", "uv", ModelToolKind::kUv,
     "Projects or creates UVs."},
    {"tool.uv_split_and_sew", "UV Split and Sew", "uv", ModelToolKind::kUv,
     "Cuts and stitches UV seams."},
    {"tool.paint_vertex_map", "Paint Vertex Map", "paint",
     ModelToolKind::kSculptPaint, "Paints vertex map weights."},
    {"tool.airbrush", "Airbrush", "paint", ModelToolKind::kSculptPaint,
     "Paint/airbrush tool."},
    {"tool.paintbrush", "Paintbrush", "paint", ModelToolKind::kSculptPaint,
     "Paint tool."},
    {"tool.mesh_paint", "Mesh Paint", "paint", ModelToolKind::kSculptPaint,
     "Paints directly on mesh surfaces."},
    {"tool.image_ink", "Image Ink", "paint", ModelToolKind::kSculptPaint,
     "Image-based ink for paint."},
}};

struct OperatorRow {
  const char* id;
  const char* label;
  MeshOperatorKind kind;
  const char* description;
};

constexpr std::array<OperatorRow, 57> c_operators = {{
    // ── mesh operators (40) ────────────────────────────────────────────────
    {"meshop.boolean", "Boolean", MeshOperatorKind::kMesh,
     "Boolean operator (union/intersect/subtract) evaluated live."},
    {"meshop.solid_drill", "Solid Drill", MeshOperatorKind::kMesh,
     "Projects a profile through a solid and cuts a tunnel."},
    {"meshop.axis_drill", "Axis Drill", MeshOperatorKind::kMesh,
     "Drills along an axis using a profile."},
    {"meshop.curve_boolean", "Curve Boolean", MeshOperatorKind::kMesh,
     "Boolean on planar curves rather than polygons."},
    {"meshop.curve_winding_aligner", "Curve Winding Aligner",
     MeshOperatorKind::kMesh,
     "Normalizes curve winding so curve booleans and fills are well-defined."},
    {"meshop.detriangulate", "Detriangulate", MeshOperatorKind::kMesh,
     "Merges coplanar triangles back into n-gons and quads."},
    {"meshop.set_polygon_type", "Set Polygon Type", MeshOperatorKind::kMesh,
     "Forces a face type (quad, triangle, n-gon) on operator output."},
    {"meshop.smooth", "Smooth", MeshOperatorKind::kMesh,
     "Live smoothing operator."},
    {"meshop.smooth_shift", "Smooth Shift", MeshOperatorKind::kMesh,
     "Live smooth-shift (bevel-like offset) operator."},
    {"meshop.polygon_bevel", "Polygon Bevel", MeshOperatorKind::kMesh,
     "Live polygon bevel operator."},
    {"meshop.edge_bevel", "Edge Bevel", MeshOperatorKind::kMesh,
     "Live edge bevel operator."},
    {"meshop.vertex_bevel", "Vertex Bevel", MeshOperatorKind::kMesh,
     "Live vertex bevel operator."},
    {"meshop.polygon_extrude", "Polygon Extrude", MeshOperatorKind::kMesh,
     "Live polygon extrude operator."},
    {"meshop.edge_extrude", "Edge Extrude", MeshOperatorKind::kMesh,
     "Live edge extrude operator."},
    {"meshop.vertex_extrude", "Vertex Extrude", MeshOperatorKind::kMesh,
     "Live vertex extrude operator."},
    {"meshop.polygon_reduce", "Polygon Reduce", MeshOperatorKind::kMesh,
     "Live polygon reduction/decimation operator."},
    {"meshop.slice", "Slice", MeshOperatorKind::kMesh,
     "Live polygon slice operator."},
    {"meshop.axis_slice", "Axis Slice", MeshOperatorKind::kMesh,
     "Live axis-aligned slicing operator."},
    {"meshop.slice_effector", "Slice Effector", MeshOperatorKind::kMesh,
     "Effector-based slice that can be animated."},
    {"meshop.sweep_effector", "Sweep Effector", MeshOperatorKind::kMesh,
     "Effector that sweeps a profile along a path."},
    {"meshop.clone_effector", "Clone Effector", MeshOperatorKind::kMesh,
     "Effector that clones geometry over another mesh."},
    {"meshop.subdivide", "Subdivide", MeshOperatorKind::kMesh,
     "Subdivide as a tool operation, preserving the pre-subdivision cage."},
    {"meshop.symmetrize", "Symmetrize", MeshOperatorKind::kMesh,
     "Mirrors and welds topology across a symmetry plane."},
    {"meshop.vertex_merge", "Vertex Merge", MeshOperatorKind::kMesh,
     "Live vertex merge with a distance threshold."},
    {"meshop.vertex_split", "Vertex Split", MeshOperatorKind::kMesh,
     "Splits vertices to create hard edges and discontinuities."},
    {"meshop.hard_edge", "Hard Edge", MeshOperatorKind::kMesh,
     "Marks hard edges as a live operator."},
    {"meshop.hard_edge_convert", "Hard Edge Convert", MeshOperatorKind::kMesh,
     "Converts smoothing-group and hard-edge data between representations."},
    {"meshop.surface_constraint", "Surface Constraint", MeshOperatorKind::kMesh,
     "Constrains geometry to a surface as a live operator."},
    {"meshop.curve_convert", "Curve Convert", MeshOperatorKind::kMesh,
     "Converts between mesh and curve representations."},
    {"meshop.uv_transform", "UV Transform", MeshOperatorKind::kMesh,
     "UV transform as a mesh operation so UVs stay procedural."},
    {"meshop.pack_uvs", "Pack UVs", MeshOperatorKind::kMesh,
     "Live UV packing operator."},
    {"meshop.uv_fit", "UV Fit", MeshOperatorKind::kMesh,
     "Fits UV islands into a region."},
    {"meshop.uv_flip", "UV Flip", MeshOperatorKind::kMesh,
     "Flips UV islands."},
    {"meshop.uv_rectangle", "UV Rectangle", MeshOperatorKind::kMesh,
     "Maps UVs to a rectangle."},
    {"meshop.convert_uv_to_mesh", "Convert UV to Mesh", MeshOperatorKind::kMesh,
     "Turns UVs into mesh geometry."},
    {"meshop.transfer_vertex_map", "Transfer Vertex Map",
     MeshOperatorKind::kMesh, "Transfers a vertex map between meshes."},
    {"meshop.path_segment_generator", "Path Segment Generator",
     MeshOperatorKind::kMesh, "Generates geometry along a path."},
    {"meshop.freeze", "Freeze", MeshOperatorKind::kMesh,
     "Bakes the operator result into the mesh and removes the operator."},
    {"meshop.delete", "Delete", MeshOperatorKind::kMesh,
     "Deletes components inside the operator list."},
    {"meshop.assign_selection_set", "Assign Selection Set",
     MeshOperatorKind::kMesh,
     "Stores a selection set for downstream operators."},

    // ── tool operators (12) ────────────────────────────────────────────────
    {"toolop.edge_relax", "Edge Relax", MeshOperatorKind::kTool,
     "Relaxes edge flow."},
    {"toolop.edge_slide", "Edge Slide", MeshOperatorKind::kTool,
     "Slides edges along adjacent faces."},
    {"toolop.loop_slice", "Loop Slice", MeshOperatorKind::kTool,
     "Inserts edge loops."},
    {"toolop.spikey", "Spikey", MeshOperatorKind::kTool,
     "Spikes or insets polygons."},
    {"toolop.unsubdivide", "Unsubdivide", MeshOperatorKind::kTool,
     "Reverses subdivision, recovering a cage."},
    {"toolop.symmetry", "Symmetry", MeshOperatorKind::kTool,
     "Mirrors edits live across a symmetry plane."},
    {"toolop.create_uv", "Create UV", MeshOperatorKind::kTool,
     "Projects or creates UVs."},
    {"toolop.uv_pelt", "UV Pelt", MeshOperatorKind::kTool,
     "Unwraps by pelt stretching."},
    {"toolop.uv_relax", "UV Relax", MeshOperatorKind::kTool,
     "Relaxes UV distortion."},
    {"toolop.uv_unwrap", "UV Unwrap", MeshOperatorKind::kTool,
     "Unwraps UV islands."},
    {"toolop.jitter", "Jitter", MeshOperatorKind::kTool,
     "Randomly offsets elements."},
    {"toolop.push", "Push", MeshOperatorKind::kTool,
     "Pushes elements along their normals."},

    // ── selection operators (5) ────────────────────────────────────────────
    {"selop.border", "Border", MeshOperatorKind::kSelection,
     "Selects the mesh border; feeds downstream operators."},
    {"selop.hard_edges", "Hard Edges", MeshOperatorKind::kSelection,
     "Selects hard edges; feeds downstream operators."},
    {"selop.index", "Index", MeshOperatorKind::kSelection,
     "Selects by component index; feeds downstream operators."},
    {"selop.selection_set", "Selection Set", MeshOperatorKind::kSelection,
     "Selects a named selection set; feeds downstream operators."},
    {"selop.selection_stack", "Selection Stack", MeshOperatorKind::kSelection,
     "Consumes the result of an earlier selector; selectors stack."},
}};

constexpr std::array<IdPair, 10> c_tool_kinds = {{
    {"polygon", int(ModelToolKind::kPolygon)},
    {"edge", int(ModelToolKind::kEdge)},
    {"vertex", int(ModelToolKind::kVertex)},
    {"transform", int(ModelToolKind::kTransform)},
    {"primitive", int(ModelToolKind::kPrimitive)},
    {"uv", int(ModelToolKind::kUv)},
    {"sculpt_paint", int(ModelToolKind::kSculptPaint)},
    {"topology", int(ModelToolKind::kTopology)},
    {"solid", int(ModelToolKind::kSolid)},
    {"utility", int(ModelToolKind::kUtility)},
}};

constexpr std::array<IdPair, 3> c_operator_kinds = {{
    {"mesh", int(MeshOperatorKind::kMesh)},
    {"tool", int(MeshOperatorKind::kTool)},
    {"selection", int(MeshOperatorKind::kSelection)},
}};

constexpr std::array<IdPair, 16> c_falloffs = {{
    {"linear", int(ToolFalloff::kLinear)},
    {"radial", int(ToolFalloff::kRadial)},
    {"cylinder", int(ToolFalloff::kCylinder)},
    {"airbrush", int(ToolFalloff::kAirbrush)},
    {"element", int(ToolFalloff::kElement)},
    {"noise", int(ToolFalloff::kNoise)},
    {"curvature", int(ToolFalloff::kCurvature)},
    {"screen", int(ToolFalloff::kScreen)},
    {"vertex_map", int(ToolFalloff::kVertexMap)},
    {"lasso", int(ToolFalloff::kLasso)},
    {"path", int(ToolFalloff::kPath)},
    {"soft_selection", int(ToolFalloff::kSoftSelection)},
    {"coplanar", int(ToolFalloff::kCoplanar)},
    {"image", int(ToolFalloff::kImage)},
    {"invert", int(ToolFalloff::kInvert)},
    {"selection", int(ToolFalloff::kSelection)},
}};

constexpr std::array<IdPair, 9> c_action_centers = {{
    {"auto", int(ActionCenter::kAuto)},
    {"selection", int(ActionCenter::kSelection)},
    {"pivot", int(ActionCenter::kPivot)},
    {"parent", int(ActionCenter::kParent)},
    {"origin", int(ActionCenter::kOrigin)},
    {"screen", int(ActionCenter::kScreen)},
    {"element", int(ActionCenter::kElement)},
    {"local", int(ActionCenter::kLocal)},
    {"border", int(ActionCenter::kBorder)},
}};

constexpr std::array<IdPair, 8> c_action_axes = {{
    {"auto", int(ActionAxis::kAuto)},
    {"selection", int(ActionAxis::kSelection)},
    {"element", int(ActionAxis::kElement)},
    {"local", int(ActionAxis::kLocal)},
    {"origin", int(ActionAxis::kOrigin)},
    {"pivot", int(ActionAxis::kPivot)},
    {"parent", int(ActionAxis::kParent)},
    {"screen", int(ActionAxis::kScreen)},
}};

constexpr std::array<IdPair, 4> c_protocols = {{
    {"tool.set", int(ToolProtocol::kSet)},
    {"tool.attr", int(ToolProtocol::kAttribute)},
    {"tool.reset", int(ToolProtocol::kReset)},
    {"notifier.tool.attr", int(ToolProtocol::kAttributeNotification)},
}};

int kind_value(ModelToolKind kind) { return int(kind); }

void set_error(std::string* err, std::string message) {
  if (err) *err = std::move(message);
}

bool valid_action_center(ActionCenter center) {
  const int value = int(center);
  return value >= int(ActionCenter::kAuto) && value <= int(ActionCenter::kBorder);
}

bool valid_action_axis(ActionAxis axis) {
  const int value = int(axis);
  return value >= int(ActionAxis::kAuto) && value <= int(ActionAxis::kScreen);
}

bool valid_falloff(ToolFalloff falloff) {
  const int value = int(falloff);
  return value >= int(ToolFalloff::kLinear) &&
         value <= int(ToolFalloff::kSelection);
}

}  // namespace

const char* model_tool_kind_id(ModelToolKind kind) {
  for (const IdPair& pair : c_tool_kinds)
    if (pair.value == kind_value(kind)) return pair.id;
  return "utility";
}

const char* model_tool_kind_label(ModelToolKind kind) {
  switch (kind) {
    case ModelToolKind::kPolygon: return "Polygon";
    case ModelToolKind::kEdge: return "Edge";
    case ModelToolKind::kVertex: return "Vertex";
    case ModelToolKind::kTransform: return "Transform";
    case ModelToolKind::kPrimitive: return "Primitive";
    case ModelToolKind::kUv: return "UV";
    case ModelToolKind::kSculptPaint: return "Sculpt / Paint";
    case ModelToolKind::kTopology: return "Topology";
    case ModelToolKind::kSolid: return "Solid";
    case ModelToolKind::kUtility: return "Utility";
  }
  return "Utility";
}

bool model_tool_kind_from_id(std::string_view id, ModelToolKind* out) {
  return lookup_id(c_tool_kinds, id, out);
}

const std::vector<ModelToolInfo>& modeling_tools() {
  static const std::vector<ModelToolInfo> tools = [] {
    std::vector<ModelToolInfo> out;
    out.reserve(c_tools.size());
    for (const ToolRow& row : c_tools) {
      out.push_back(ModelToolInfo{row.id, row.label, row.group, row.kind,
                                  row.description});
    }
    return out;
  }();
  return tools;
}

const ModelToolInfo* find_modeling_tool(std::string_view id) {
  for (const ModelToolInfo& tool : modeling_tools()) {
    if (id == tool.id) return &tool;
  }
  return nullptr;
}

const char* mesh_operator_kind_id(MeshOperatorKind kind) {
  for (const IdPair& pair : c_operator_kinds)
    if (pair.value == int(kind)) return pair.id;
  return "mesh";
}

const char* mesh_operator_kind_label(MeshOperatorKind kind) {
  switch (kind) {
    case MeshOperatorKind::kMesh: return "Mesh Operation";
    case MeshOperatorKind::kTool: return "Tool Operation";
    case MeshOperatorKind::kSelection: return "Selection Operation";
  }
  return "Mesh Operation";
}

bool mesh_operator_kind_from_id(std::string_view id, MeshOperatorKind* out) {
  return lookup_id(c_operator_kinds, id, out);
}

const std::vector<MeshOperatorInfo>& mesh_operator_catalog() {
  static const std::vector<MeshOperatorInfo> catalog = [] {
    std::vector<MeshOperatorInfo> out;
    out.reserve(c_operators.size());
    for (const OperatorRow& row : c_operators) {
      out.push_back(
          MeshOperatorInfo{row.id, row.label, row.kind, row.description});
    }
    return out;
  }();
  return catalog;
}

const MeshOperatorInfo* find_mesh_operator(std::string_view id) {
  for (const MeshOperatorInfo& info : mesh_operator_catalog()) {
    if (id == info.id) return &info;
  }
  return nullptr;
}

std::vector<const MeshOperatorInfo*> mesh_operators_of_kind(
    MeshOperatorKind kind) {
  std::vector<const MeshOperatorInfo*> out;
  for (const MeshOperatorInfo& info : mesh_operator_catalog()) {
    if (info.kind == kind) out.push_back(&info);
  }
  return out;
}

const std::string* MeshOperator::attribute(std::string_view name) const {
  const auto found = attributes.find(std::string(name));
  return found == attributes.end() ? nullptr : &found->second;
}

uint64_t MeshOperatorStack::add(MeshOperatorKind kind, std::string_view type,
                                std::string* err) {
  const MeshOperatorInfo* info = find_mesh_operator(type);
  if (!info) {
    set_error(err, "unknown operator type: " + std::string(type));
    return 0;
  }
  if (info->kind != kind) {
    set_error(err, "operator type " + std::string(type) + " is a " +
                       mesh_operator_kind_label(info->kind) +
                       ", not a " + mesh_operator_kind_label(kind));
    return 0;
  }
  MeshOperator op;
  op.id = next_id_++;
  op.kind = kind;
  op.type = std::string(type);
  operators_.push_back(std::move(op));
  ++revision_;
  set_error(err, {});
  return operators_.back().id;
}

const MeshOperator* MeshOperatorStack::find(uint64_t id) const {
  for (const MeshOperator& op : operators_)
    if (op.id == id) return &op;
  return nullptr;
}

bool MeshOperatorStack::remove(uint64_t id) {
  for (auto it = operators_.begin(); it != operators_.end(); ++it) {
    if (it->id != id) continue;
    operators_.erase(it);
    ++revision_;
    return true;
  }
  return false;
}

bool MeshOperatorStack::move(uint64_t id, std::size_t new_index) {
  if (new_index >= operators_.size()) return false;
  for (std::size_t index = 0; index < operators_.size(); ++index) {
    if (operators_[index].id != id) continue;
    if (index == new_index) return true;
    MeshOperator op = std::move(operators_[index]);
    operators_.erase(operators_.begin() + long(index));
    operators_.insert(operators_.begin() + long(new_index), std::move(op));
    ++revision_;
    return true;
  }
  return false;
}

bool MeshOperatorStack::set_enabled(uint64_t id, bool enabled) {
  for (MeshOperator& op : operators_) {
    if (op.id != id) continue;
    if (op.enabled != enabled) {
      op.enabled = enabled;
      ++revision_;
    }
    return true;
  }
  return false;
}

bool MeshOperatorStack::set_attribute(uint64_t id, std::string_view name,
                                      std::string_view value) {
  if (name.empty()) return false;
  for (MeshOperator& op : operators_) {
    if (op.id != id) continue;
    op.attributes[std::string(name)] = std::string(value);
    ++revision_;
    return true;
  }
  return false;
}

bool MeshOperatorStack::erase_attribute(uint64_t id, std::string_view name) {
  for (MeshOperator& op : operators_) {
    if (op.id != id) continue;
    const auto found = op.attributes.find(std::string(name));
    if (found == op.attributes.end()) return false;
    op.attributes.erase(found);
    ++revision_;
    return true;
  }
  return false;
}

void MeshOperatorStack::clear() {
  if (operators_.empty()) return;
  operators_.clear();
  ++revision_;
}

MeshEvaluationPlan MeshOperatorStack::evaluate() const {
  MeshEvaluationPlan plan;
  plan.revision = revision_;
  for (const MeshOperator& op : operators_) {
    if (!op.enabled) continue;
    const MeshOperatorInfo* info = find_mesh_operator(op.type);
    if (!info) {
      plan.error = "operator " + std::to_string(op.id) +
                   " has unknown type: " + op.type;
      return plan;
    }
    if (info->kind != op.kind) {
      plan.error = "operator " + std::to_string(op.id) + " stores " + op.type +
                   " as a " + mesh_operator_kind_label(op.kind) + " but the " +
                   "catalog says " + mesh_operator_kind_label(info->kind);
      return plan;
    }
    MeshEvaluationStep step;
    step.operator_id = op.id;
    step.kind = op.kind;
    step.type = op.type;
    step.selection_source = op.kind == MeshOperatorKind::kSelection;
    plan.steps.push_back(std::move(step));
  }
  return plan;
}

std::vector<MeshOperator> MeshOperatorStack::bake() {
  std::vector<MeshOperator> baked;
  baked.reserve(operators_.size());
  for (MeshOperator& op : operators_) {
    if (op.enabled) baked.push_back(std::move(op));
  }
  if (!operators_.empty()) ++revision_;
  operators_.clear();
  return baked;
}

const char* tool_falloff_id(ToolFalloff falloff) {
  for (const IdPair& pair : c_falloffs)
    if (pair.value == int(falloff)) return pair.id;
  return "linear";
}

const char* tool_falloff_label(ToolFalloff falloff) {
  switch (falloff) {
    case ToolFalloff::kLinear: return "Linear";
    case ToolFalloff::kRadial: return "Radial";
    case ToolFalloff::kCylinder: return "Cylinder";
    case ToolFalloff::kAirbrush: return "Airbrush";
    case ToolFalloff::kElement: return "Element";
    case ToolFalloff::kNoise: return "Noise";
    case ToolFalloff::kCurvature: return "Curvature";
    case ToolFalloff::kScreen: return "Screen";
    case ToolFalloff::kVertexMap: return "Vertex Map";
    case ToolFalloff::kLasso: return "Lasso";
    case ToolFalloff::kPath: return "Path";
    case ToolFalloff::kSoftSelection: return "Soft Selection";
    case ToolFalloff::kCoplanar: return "Coplanar";
    case ToolFalloff::kImage: return "Image";
    case ToolFalloff::kInvert: return "Invert";
    case ToolFalloff::kSelection: return "Selection";
  }
  return "Linear";
}

bool tool_falloff_from_id(std::string_view id, ToolFalloff* out) {
  return lookup_id(c_falloffs, id, out);
}

const char* action_center_id(ActionCenter center) {
  for (const IdPair& pair : c_action_centers)
    if (pair.value == int(center)) return pair.id;
  return "auto";
}

const char* action_center_label(ActionCenter center) {
  switch (center) {
    case ActionCenter::kAuto: return "Auto";
    case ActionCenter::kSelection: return "Selection";
    case ActionCenter::kPivot: return "Pivot";
    case ActionCenter::kParent: return "Parent";
    case ActionCenter::kOrigin: return "Origin";
    case ActionCenter::kScreen: return "Screen";
    case ActionCenter::kElement: return "Element";
    case ActionCenter::kLocal: return "Local";
    case ActionCenter::kBorder: return "Border";
  }
  return "Auto";
}

bool action_center_from_id(std::string_view id, ActionCenter* out) {
  return lookup_id(c_action_centers, id, out);
}

const char* action_axis_id(ActionAxis axis) {
  for (const IdPair& pair : c_action_axes)
    if (pair.value == int(axis)) return pair.id;
  return "auto";
}

const char* action_axis_label(ActionAxis axis) {
  switch (axis) {
    case ActionAxis::kAuto: return "Auto";
    case ActionAxis::kSelection: return "Selection";
    case ActionAxis::kElement: return "Element";
    case ActionAxis::kLocal: return "Local";
    case ActionAxis::kOrigin: return "Origin";
    case ActionAxis::kPivot: return "Pivot";
    case ActionAxis::kParent: return "Parent";
    case ActionAxis::kScreen: return "Screen";
  }
  return "Auto";
}

bool action_axis_from_id(std::string_view id, ActionAxis* out) {
  return lookup_id(c_action_axes, id, out);
}

const char* tool_protocol_id(ToolProtocol protocol) {
  for (const IdPair& pair : c_protocols)
    if (pair.value == int(protocol)) return pair.id;
  return "tool.set";
}

bool tool_protocol_from_id(std::string_view id, ToolProtocol* out) {
  return lookup_id(c_protocols, id, out);
}

std::string tool_set_command(std::string_view tool_id) {
  return "tool.set " + std::string(tool_id);
}

std::string tool_attr_command(std::string_view name, std::string_view value) {
  return "tool.attr " + std::string(name) + " " + std::string(value);
}

std::string tool_reset_command() { return "tool.reset"; }

std::string tool_attr_notification(std::string_view name) {
  return "notifier.tool.attr " + std::string(name);
}

bool ToolState::activate(std::string_view tool_id, std::string* err) {
  const ModelToolInfo* tool = find_modeling_tool(tool_id);
  if (!tool) {
    set_error(err, "unknown modeling tool: " + std::string(tool_id));
    return false;
  }
  if (active_id_ != tool_id) {
    active_id_ = std::string(tool_id);
    attributes_.clear();
  }
  ++revision_;
  set_error(err, {});
  return true;
}

const ModelToolInfo* ToolState::active_tool() const {
  return active_id_.empty() ? nullptr : find_modeling_tool(active_id_);
}

bool ToolState::set_attribute(std::string_view name, std::string_view value,
                              std::string* err) {
  if (!active()) {
    set_error(err, "no active tool");
    return false;
  }
  if (name.empty()) {
    set_error(err, "tool attribute name is empty");
    return false;
  }
  attributes_[std::string(name)] = std::string(value);
  ++revision_;
  set_error(err, {});
  return true;
}

bool ToolState::erase_attribute(std::string_view name) {
  if (!active()) return false;
  const auto found = attributes_.find(std::string(name));
  if (found == attributes_.end()) return false;
  attributes_.erase(found);
  ++revision_;
  return true;
}

bool ToolState::reset(std::string* err) {
  if (!active()) {
    set_error(err, "no active tool");
    return false;
  }
  attributes_.clear();
  ++revision_;
  set_error(err, {});
  return true;
}

std::string ToolState::attribute(std::string_view name) const {
  const auto found = attributes_.find(std::string(name));
  return found == attributes_.end() ? std::string() : found->second;
}

bool ToolState::set_action_center(ActionCenter center) {
  if (!valid_action_center(center)) return false;
  if (action_center_ == center) return true;
  action_center_ = center;
  ++revision_;
  return true;
}

bool ToolState::set_action_axis(ActionAxis axis) {
  if (!valid_action_axis(axis)) return false;
  if (action_axis_ == axis) return true;
  action_axis_ = axis;
  ++revision_;
  return true;
}

bool ToolState::set_falloff(ToolFalloff falloff) {
  if (!valid_falloff(falloff)) return false;
  if (falloff_ == falloff) return true;
  falloff_ = falloff;
  ++revision_;
  return true;
}

}  // namespace tetopath
