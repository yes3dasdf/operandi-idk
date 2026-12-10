// tetopath — selection model: polygon/edge/vertex ops, paint traversal, sets.
// (docs/design/48-selection-model.md)
//
// The renderer's mesh contract is triangles. `ViewportGeometry::component_meshes()`
// already exposes welded vertices, unique shared edges, and one face per baked
// triangle; this module owns the selection algebra over those components. It
// never invents an n-gon mode the baked mesh does not have.
//
// The command vocabulary follows the Host 17.1 selection analysis:
//
//   select.polygon{Invert,Expand,Contract,Band,Coplanar,Normal,Between,
//                  ByTag,Connect,DeConnect,ShortestPath}
//   growshrink/border/connect/ring/loop/invert selop
//   select.paint (mouse-driven paint selection)
//
// Ops that cannot be honest on a baked triangle mesh (`ByTag`) fail with a
// reason; they are not silently mapped to something else.
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "tetopath/viewport.h"

namespace tetopath {

// How an op combines with the existing mask (inputmap selPick/selAdd/...).
enum class SelectMode {
  kReplace = 0,
  kAdd = 1,
  kSubtract = 2,
  kToggle = 3,
};

const char* select_mode_id(SelectMode mode);
SelectMode select_mode_from_id(const std::string& id);

// The closed op set exposed by the CLI/app. `kNone` is for a bare pick.
enum class SelectOp {
  kNone = 0,
  kInvert,
  kExpand,
  kContract,
  kBand,
  kCoplanar,
  kByNormal,
  kBetween,
  kByTag,
  kConnect,
  kDeconnect,
  kShortestPath,
  kBorder,
  kGrow,
  kShrink,
};

const char* select_op_id(SelectOp op);
SelectOp select_op_from_id(const std::string& id);

// One mask per item + element mode. `bits[i] != 0` means component i is
// selected. Size is the component count of that mode.
struct SelectionMask {
  uint64_t item_id = 0;
  SelectionMode mode = SelectionMode::kFace;
  std::vector<uint8_t> bits;

  size_t size() const { return bits.size(); }
  bool test(int index) const;
  void set(int index, bool selected);
  size_t count() const;
  std::vector<int> indices() const;
};

size_t component_count(const MeshComponents& mesh, SelectionMode mode);
SelectionMask empty_selection(const MeshComponents& mesh, SelectionMode mode);
SelectionMask all_selection(const MeshComponents& mesh, SelectionMode mode);

// Combine `index` into `mask` with `mode`. Invalid indices are ignored.
void selection_apply(SelectionMask* mask, int index, SelectMode mode);
// Combine a whole mask (used by sets, paint, and the op results).
void selection_merge(SelectionMask* target, const SelectionMask& source,
                     SelectMode mode);

// Single-ring ops. `expand` adds every element adjacent to a selected one;
// `contract` removes selected elements that touch an unselected one.
SelectionMask selection_expand(const MeshComponents& mesh,
                               const SelectionMask& input, int rings = 1);
SelectionMask selection_contract(const MeshComponents& mesh,
                                 const SelectionMask& input, int rings = 1);
SelectionMask selection_invert(const SelectionMask& input);
SelectionMask selection_connected(const MeshComponents& mesh,
                                  const SelectionMask& input,
                                  int max_steps = 0);
SelectionMask selection_border(const MeshComponents& mesh,
                               SelectionMode mode);
// Faces whose normals stay within `angle_deg` of the seed faces while flooding
// across shared edges. Seed faces are the selected faces of `input`.
SelectionMask selection_coplanar(const MeshComponents& mesh,
                                 const SelectionMask& input,
                                 double angle_deg);
// Faces whose normal is within `angle_deg` of `direction`.
SelectionMask selection_by_normal(const MeshComponents& mesh,
                                  const Vec3& direction, double angle_deg);
// Shortest adjacency path between two components. `kBetween` and
// `kShortestPath` both use this; path includes both endpoints.
SelectionMask selection_path(const MeshComponents& mesh, SelectionMode mode,
                             int start, int end);
// Boundary edges/vertices of the mesh (ignores `input`).
SelectionMask selection_boundary(const MeshComponents& mesh,
                                 SelectionMode mode);

// Tags are not preserved on the baked triangle mesh, so `select.polygonByTag`
// is refused with a reason instead of selecting everything.
bool selection_by_tag(const MeshComponents& mesh, const SelectionMask& input,
                      const std::string& tag, SelectionMask* out,
                      std::string* err);

// Paint selection: every component whose centroid lies within `radius` of any
// stroke point. The stroke is already in the mesh's object/world space; the
// app converts screen input. `through` is accepted for input-map parity but
// the backend has no visibility graph, so it does not hide back-facing
// components (documented in design 48 §6).
SelectionMask selection_paint(const MeshComponents& mesh, SelectionMode mode,
                              const std::vector<Vec3>& stroke_points,
                              double radius, bool through = false);

// Named selection sets (`useselectionset.selop`) and the previous-selection
// stack. Sets persist as deterministic JSON through `json.h`.
class SelectionHistory {
 public:
  void set_limit(size_t limit);
  bool push(const SelectionMask& mask);
  bool undo(SelectionMask* out);
  bool redo(SelectionMask* out);
  bool can_undo() const { return cursor_ > 0; }
  bool can_redo() const { return cursor_ + 1 < stack_.size(); }
  size_t size() const { return stack_.size(); }
  void clear();

 private:
  std::vector<SelectionMask> stack_;
  size_t cursor_ = 0;
  size_t limit_ = 64;
};

class SelectionSets {
 public:
  bool set(const std::string& name, const SelectionMask& mask);
  const SelectionMask* get(const std::string& name) const;
  bool remove(const std::string& name);
  std::vector<std::string> names() const;
  size_t size() const { return sets_.size(); }

  std::string serialize() const;
  bool parse(const std::string& text, std::string* err);

 private:
  std::map<std::string, SelectionMask> sets_;
};

}  // namespace tetopath
