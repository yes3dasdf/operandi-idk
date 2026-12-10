// tetopath — selection gate (docs/design/48).
//
// Grid topology exercises the closed selection-op set, border/connect/path,
// normal filtering, paint traversal, history, and named-set persistence.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "tetopath/selection.h"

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

MeshComponents make_grid(int cells) {
  MeshComponents mesh;
  mesh.item_id = 1;
  mesh.name = "grid";
  const int row = cells + 1;
  for (int y = 0; y <= cells; ++y)
    for (int x = 0; x <= cells; ++x)
      mesh.vertices.push_back(
          Vec3{double(x) / cells, double(y) / cells, 0.0});

  std::map<std::pair<int, int>, int> edge_ids;
  auto edge_id = [&](int a, int b) {
    if (a > b) std::swap(a, b);
    auto key = std::make_pair(a, b);
    auto it = edge_ids.find(key);
    if (it != edge_ids.end()) return it->second;
    const int id = int(mesh.edges.size());
    mesh.edges.push_back(MeshComponentEdge{a, b});
    edge_ids.emplace(key, id);
    return id;
  };

  for (int y = 0; y < cells; ++y) {
    for (int x = 0; x < cells; ++x) {
      const int a = y * row + x;
      const int b = a + 1;
      const int c = a + row + 1;
      const int d = a + row;
      const int tris[2][3] = {{a, b, c}, {a, c, d}};
      for (const auto& tri : tris) {
        const int face = int(mesh.faces.size());
        mesh.faces.push_back(MeshComponentFace{tri[0], tri[1], tri[2], face});
        for (int corner = 0; corner < 3; ++corner)
          mesh.tri_vertices.push_back(tri[corner]);
        for (int corner = 0; corner < 3; ++corner)
          mesh.tri_edges.push_back(
              edge_id(tri[corner], tri[(corner + 1) % 3]));
      }
    }
  }
  return mesh;
}

void check_modes(const MeshComponents& mesh) {
  SelectionMask mask = empty_selection(mesh, SelectionMode::kFace);
  ok(mask.size() == mesh.faces.size(), "empty mask sizes to the face count");
  ok(mask.count() == 0, "empty mask selects nothing");

  selection_apply(&mask, 0, SelectMode::kReplace);
  ok(mask.count() == 1 && mask.test(0), "replace selects one face");
  selection_apply(&mask, 1, SelectMode::kAdd);
  ok(mask.count() == 2 && mask.test(1), "add keeps the first face");
  selection_apply(&mask, 0, SelectMode::kSubtract);
  ok(mask.count() == 1 && !mask.test(0), "subtract removes the first face");
  selection_apply(&mask, 1, SelectMode::kToggle);
  ok(mask.count() == 0, "toggle clears an already-selected face");
  selection_apply(&mask, 1, SelectMode::kToggle);
  ok(mask.count() == 1, "toggle selects an unselected face");
  selection_apply(&mask, 999, SelectMode::kAdd);
  selection_apply(&mask, -1, SelectMode::kAdd);
  ok(mask.count() == 1, "invalid indices are ignored");

  SelectionMask other = empty_selection(mesh, SelectionMode::kFace);
  other.set(2, true);
  other.set(3, true);
  selection_merge(&mask, other, SelectMode::kAdd);
  ok(mask.count() == 3, "merge add unions masks");
  selection_merge(&mask, other, SelectMode::kSubtract);
  ok(mask.count() == 1 && mask.test(1), "merge subtract removes a set");
  selection_merge(&mask, other, SelectMode::kToggle);
  ok(mask.count() == 3, "merge toggle flips the set");
  selection_merge(&mask, other, SelectMode::kReplace);
  ok(mask.count() == 2 && mask.test(2), "merge replace copies the set");

  SelectionMask all = all_selection(mesh, SelectionMode::kFace);
  ok(all.count() == mesh.faces.size(), "all selects every face");
  SelectionMask inverted = selection_invert(all);
  ok(inverted.count() == 0, "inverting all yields none");
  ok(selection_invert(inverted).count() == mesh.faces.size(),
     "double invert is identity");
}

}  // namespace

int main() {
  const MeshComponents mesh = make_grid(3);
  ok(mesh.vertices.size() == 16, "3x3 grid has 16 vertices");
  ok(mesh.faces.size() == 18, "3x3 grid has 18 triangles");
  ok(mesh.edges.size() == 33, "3x3 grid has 33 unique edges");
  ok(component_count(mesh, SelectionMode::kVertex) == 16,
     "component_count matches vertices");
  ok(component_count(mesh, SelectionMode::kEdge) == 33,
     "component_count matches edges");
  ok(component_count(mesh, SelectionMode::kFace) == 18,
     "component_count matches faces");

  check_modes(mesh);

  // 1 — grow/shrink.
  SelectionMask seed = empty_selection(mesh, SelectionMode::kFace);
  seed.set(0, true);
  SelectionMask expanded = selection_expand(mesh, seed);
  ok(expanded.count() > 1, "expand grows the face selection");
  ok(expanded.test(0) && expanded.test(1),
     "expand keeps the seed and adds its edge neighbour");
  SelectionMask twice = selection_expand(mesh, seed, 2);
  ok(twice.count() >= expanded.count(), "expand rings are monotonic");
  SelectionMask block = empty_selection(mesh, SelectionMode::kFace);
  for (int face : {5, 6, 7, 8}) block.set(face, true);
  SelectionMask contracted = selection_contract(mesh, block);
  ok(contracted.count() < block.count(), "contract removes the outer ring");
  ok(!contracted.test(5), "a boundary face is removed");
  SelectionMask all = all_selection(mesh, SelectionMode::kFace);
  ok(selection_contract(mesh, all).count() == all.count(),
     "a fully selected closed component cannot contract further");

  // 2 — border: a 3x3 grid has 12 boundary edges, 12 boundary vertices.
  SelectionMask border_edges = selection_border(mesh, SelectionMode::kEdge);
  ok(border_edges.count() == 12, "grid has 12 boundary edges");
  SelectionMask border_vertices =
      selection_border(mesh, SelectionMode::kVertex);
  ok(border_vertices.count() == 12, "grid has 12 boundary vertices");
  SelectionMask border_faces = selection_border(mesh, SelectionMode::kFace);
  ok(border_faces.count() == 10, "10 grid faces touch the boundary");

  // 3 — connect flood-fills one component.
  SelectionMask connected = selection_connected(mesh, seed);
  ok(connected.count() == mesh.faces.size(),
     "connect reaches the whole edge-connected grid");
  ok(selection_connected(mesh, seed, 1).count() < connected.count(),
     "max_steps limits the flood");

  // 4 — coplanar and normal filtering.
  SelectionMask coplanar = selection_coplanar(mesh, seed, 0.5);
  ok(coplanar.count() == mesh.faces.size(),
     "a flat grid is coplanar from any seed");
  SelectionMask up = selection_by_normal(mesh, Vec3{0, 0, 1}, 1.0);
  ok(up.count() == mesh.faces.size(), "all grid faces point up");
  SelectionMask down = selection_by_normal(mesh, Vec3{0, 0, -1}, 1.0);
  ok(down.count() == 0, "no grid face points down");
  SelectionMask zero_dir = selection_by_normal(mesh, Vec3{}, 10.0);
  ok(zero_dir.count() == 0, "a zero normal direction selects nothing");

  // 5 — shortest path / between.
  SelectionMask path = selection_path(mesh, SelectionMode::kFace, 0, 17);
  ok(path.count() >= 2 && path.test(0) && path.test(17),
     "face path includes both endpoints");
  SelectionMask vertex_path =
      selection_path(mesh, SelectionMode::kVertex, 0, 15);
  ok(vertex_path.test(0) && vertex_path.test(15),
     "vertex path includes both endpoints");
  SelectionMask edge_path = selection_path(mesh, SelectionMode::kEdge, 0, 20);
  ok(edge_path.test(0) && edge_path.test(20), "edge path includes endpoints");
  ok(selection_path(mesh, SelectionMode::kFace, -1, 2).count() == 0,
     "invalid path endpoints are refused");
  ok(selection_path(mesh, SelectionMode::kFace, 0, 999).count() == 0,
     "out-of-range path endpoints are refused");

  // 6 — unsupported tag op is a named failure.
  SelectionMask tag_out;
  std::string err;
  ok(!selection_by_tag(mesh, seed, "part", &tag_out, &err),
     "by-tag is refused on the baked mesh");
  ok(!err.empty(), "by-tag explains why");
  err.clear();

  // 7 — paint selection.
  const MeshComponentFace& target = mesh.faces[8];
  const Vec3 centroid = (mesh.vertices[target.a] + mesh.vertices[target.b] +
                         mesh.vertices[target.c]) *
                        (1.0 / 3.0);
  SelectionMask painted = selection_paint(mesh, SelectionMode::kFace, {centroid},
                                          0.01);
  ok(painted.count() == 1 && painted.test(8),
     "paint selects the face under the stroke point");
  SelectionMask painted_vertices =
      selection_paint(mesh, SelectionMode::kVertex,
                      {mesh.vertices[0]}, 0.01);
  ok(painted_vertices.count() == 1 && painted_vertices.test(0),
     "paint selects the vertex under the stroke point");
  ok(selection_paint(mesh, SelectionMode::kFace, {}, 0.1).count() == 0,
     "an empty stroke selects nothing");
  ok(selection_paint(mesh, SelectionMode::kFace, {centroid}, 0.0).count() == 0,
     "a zero radius selects nothing");
  selection_merge(&seed, painted, SelectMode::kAdd);
  ok(seed.test(8), "paint results merge through the normal select modes");

  // 8 — history stack.
  SelectionHistory history;
  SelectionMask first = empty_selection(mesh, SelectionMode::kFace);
  first.set(0, true);
  SelectionMask second = first;
  second.set(1, true);
  ok(!history.can_undo(), "empty history cannot undo");
  ok(history.push(first), "push first state");
  ok(history.push(second), "push second state");
  ok(history.can_undo(), "history can undo after two pushes");
  SelectionMask out;
  ok(history.undo(&out) && out.test(0) && !out.test(1),
     "undo restores the first state");
  ok(history.redo(&out) && out.test(1), "redo restores the second state");
  ok(!history.redo(&out), "redo at the end is refused");
  ok(history.undo(&out), "undo again");
  SelectionMask third = out;
  third.set(2, true);
  ok(history.push(third), "a new push truncates the redo branch");
  ok(!history.can_redo(), "redo branch is gone");
  history.set_limit(1);
  ok(history.size() == 1, "history limit trims old states");
  history.clear();
  ok(history.size() == 0, "history clears");

  // 9 — named sets persist deterministically.
  SelectionSets sets;
  ok(sets.set("Bottom", first), "store a named set");
  ok(sets.set("Ring", second), "store a second set");
  ok(!sets.set("", first), "an empty set name is refused");
  ok(sets.size() == 2, "set count matches");
  ok(sets.get("Bottom") != nullptr && sets.get("Bottom")->test(0),
     "named set keeps its mask");
  const std::string blob = sets.serialize();
  ok(blob == sets.serialize(), "set serialization is deterministic");
  SelectionSets reloaded;
  ok(reloaded.parse(blob, &err), "set serialization round-trips");
  ok(reloaded.names() == sets.names(), "set names survive the round-trip");
  ok(reloaded.serialize() == blob, "re-serialization is byte-identical");
  ok(sets.remove("Ring"), "remove a named set");
  ok(!sets.remove("Ring"), "removing twice reports failure");
  SelectionSets bad;
  ok(!bad.parse("{}", &err), "an empty object is refused");
  ok(!bad.parse(
         "{\"format\":\"tetopath-selection-sets\",\"version\":2}", &err),
     "an unknown set version is refused");

  // 10 — op and mode ids are a closed round-trip.
  for (SelectOp op : {SelectOp::kInvert, SelectOp::kExpand,
                      SelectOp::kContract, SelectOp::kBand,
                      SelectOp::kCoplanar, SelectOp::kByNormal,
                      SelectOp::kBetween, SelectOp::kByTag,
                      SelectOp::kConnect, SelectOp::kDeconnect,
                      SelectOp::kShortestPath, SelectOp::kBorder}) {
    ok(select_op_from_id(select_op_id(op)) == op,
       "selection op id round-trips");
  }
  for (SelectMode mode : {SelectMode::kReplace, SelectMode::kAdd,
                          SelectMode::kSubtract, SelectMode::kToggle}) {
    ok(select_mode_from_id(select_mode_id(mode)) == mode,
       "select mode id round-trips");
  }

  std::printf("selection_smoke: %d checks\n", checks);
  return 0;
}
