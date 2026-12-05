// tetopath — multires sculpt-layer gate (docs/design/47).
//
// Exercises the portable model: cage/level invariants, layer CRUD, delta
// capture, brush falloff, opacity/enable, merge/apply, deterministic
// evaluation, BVH validity, and the native serialization envelope.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "tetopath/multires.h"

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

bool same_vec(const Vec3& a, const Vec3& b) {
  return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool near_vec(const Vec3& a, const Vec3& b, double eps = 1e-12) {
  return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps &&
         std::fabs(a.z - b.z) <= eps;
}

PolyMesh cube_cage() {
  PolyMesh cage;
  for (int i = 0; i < 8; ++i) {
    cage.points.push_back(Vec3{(i & 1) ? 1.0 : -1.0,
                               (i & 2) ? 1.0 : -1.0,
                               (i & 4) ? 1.0 : -1.0});
  }
  // Six quads with consistent winding.
  const int faces[6][4] = {
      {0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4},
      {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5},
  };
  for (const auto& face : faces) {
    PolyFace out;
    out.points.assign(face, face + 4);
    cage.faces.push_back(out);
  }
  return cage;
}

int find_rest(const std::vector<Vec3>& rest, const Vec3& point) {
  for (size_t i = 0; i < rest.size(); ++i)
    if (same_vec(rest[i], point)) return int(i);
  return -1;
}

bool same_mesh(const Mesh& a, const Mesh& b) {
  if (a.tris.size() != b.tris.size()) return false;
  for (size_t i = 0; i < a.tris.size(); ++i) {
    if (!same_vec(a.tris[i].v0, b.tris[i].v0) ||
        !same_vec(a.tris[i].v1, b.tris[i].v1) ||
        !same_vec(a.tris[i].v2, b.tris[i].v2))
      return false;
  }
  return true;
}

// Rebuild the expected triangle positions from the rest points and the model's
// own displacement function, so the test checks mapping as well as math.
void expect_mesh(const MultiResMesh& mesh, Mesh* out) {
  *out = mesh.baseline();
  const std::vector<Vec3>& rest = mesh.rest_points();
  for (Tri& tri : out->tris) {
    Vec3* corners[3] = {&tri.v0, &tri.v1, &tri.v2};
    for (Vec3* corner : corners) {
      const int index = find_rest(rest, *corner);
      if (index < 0) {
        std::printf("FAIL: baseline corner is not in the rest set\n");
        std::exit(1);
      }
      const Vec3 d = mesh.displacement_at(index);
      *corner = rest[size_t(index)] + d;
    }
  }
  return;
}

}  // namespace

int main() {
  const PolyMesh cage = cube_cage();
  std::string err;

  // 1 — base/level invariants.
  MultiResMesh mesh;
  ok(!mesh.evaluate(&err).tris.empty() == false,
     "an unset mesh evaluates empty (and reports it)");
  ok(mesh.set_base(cage, 2, &err), "set cube cage at level 2");
  ok(err.empty(), "set_base leaves no error");
  ok(mesh.level() == 2, "level is recorded");
  ok(mesh.vertex_count() == mesh.rest_points().size(),
     "rest-point count matches the evaluated vertex count");
  ok(mesh.vertex_count() > 8, "subdivision increases the vertex count");
  ok(!mesh.baseline().tris.empty(), "baseline has triangles");
  const size_t base_tris = mesh.baseline().tris.size();
  ok(base_tris == 6u * 4u * 4u * 2u, "level-2 cube has 192 triangles");
  MultiResStats stats = mesh.stats();
  ok(stats.level == 2 && stats.cage_points == 8 && stats.cage_faces == 6,
     "stats describe the cage");
  ok(stats.eval_triangles == int(base_tris), "stats describe the triangles");
  ok(stats.layers == 0 && stats.active_layer == -1, "no layers initially");
  ok(stats.bytes > 0, "stats report nonzero memory");
  ok(mesh.set_level(3, &err), "level change with no state is allowed");
  ok(mesh.set_level(2, &err), "and back to level 2");
  ok(!mesh.set_level(9, &err), "level 9 is rejected");

  // 2 — layer CRUD and naming.
  const int first = mesh.add_layer("Sculpt", &err);
  ok(first == 0, "first layer is index 0");
  ok(mesh.active_layer() == 0, "new layer becomes active");
  ok(mesh.layer(0) != nullptr, "layer is readable");
  ok(mesh.layer(0)->name == "Sculpt", "layer name is kept");
  ok(mesh.layer(0)->opacity == 1.0 && mesh.layer(0)->enabled,
     "layer defaults are opaque and enabled");
  ok(mesh.layer(0)->delta.size() == mesh.vertex_count(),
     "delta has one entry per vertex");
  const int second = mesh.add_layer("Sculpt", &err);
  ok(second == 1, "second layer is index 1");
  ok(mesh.layer(1)->name == "Sculpt.1", "duplicate names get a .N suffix");
  ok(mesh.rename_layer(1, "Detail", &err), "rename works");
  ok(!mesh.rename_layer(1, "Sculpt", &err), "duplicate rename is refused");
  ok(mesh.set_opacity(1, 2.5, &err) && mesh.layer(1)->opacity == 1.0,
     "opacity is clamped to 1");
  ok(mesh.set_opacity(1, -1.0, &err) && mesh.layer(1)->opacity == 0.0,
     "opacity is clamped to 0");
  ok(mesh.set_opacity(1, 0.5, &err), "opacity 0.5 is accepted");
  ok(mesh.set_enabled(1, false, &err) && !mesh.layer(1)->enabled,
     "enable flag is writable");
  ok(mesh.set_enabled(1, true, &err), "and re-enabled");
  ok(!mesh.set_opacity(9, 0.5, &err), "unknown layer index is refused");
  ok(!mesh.set_opacity(0, std::nan(""), &err), "non-finite opacity is refused");

  // 3 — delta math: one vertex, opacity, enable, add.
  const int v = 0;
  const Vec3 rest0 = mesh.rest_points()[size_t(v)];
  ok(mesh.set_delta(0, v, Vec3{1, 0, 0}, &err), "set a delta");
  ok(same_vec(mesh.displacement_at(v), Vec3{1, 0, 0}), "displacement sees layer 0");
  ok(same_vec(mesh.displacement_at(v + 1), Vec3{}), "other vertices stay untouched");
  ok(!mesh.set_delta(0, -1, Vec3{}, &err), "negative vertex is refused");
  ok(!mesh.set_delta(0, v, Vec3{std::nan(""), 0, 0}, &err),
     "non-finite delta is refused");

  Mesh eval = mesh.evaluate(&err);
  ok(err.empty(), "evaluation succeeds");
  ok(audit_bvh(eval).ok(), "evaluated mesh has a clean BVH");
  const std::vector<Vec3> rest = mesh.rest_points();
  for (size_t t = 0; t < eval.tris.size(); ++t) {
    const Tri& base = mesh.baseline().tris[t];
    const Tri& now = eval.tris[t];
    const Vec3* base_corners[3] = {&base.v0, &base.v1, &base.v2};
    const Vec3* now_corners[3] = {&now.v0, &now.v1, &now.v2};
    for (int c = 0; c < 3; ++c) {
      const int index = find_rest(rest, *base_corners[c]);
      if (index == v) {
        ok(near_vec(*now_corners[c], rest0 + Vec3{1, 0, 0}),
           "sculpted vertex moved by the layer delta");
      } else if (index >= 0) {
        ok(near_vec(*now_corners[c], rest[size_t(index)]),
           "unsculpted vertex stayed at rest");
      }
    }
  }
  ok(mesh.set_opacity(0, 0.5, &err), "half opacity");
  eval = mesh.evaluate(&err);
  for (size_t t = 0; t < eval.tris.size(); ++t) {
    const Tri& base = mesh.baseline().tris[t];
    const Tri& now = eval.tris[t];
    const Vec3* base_corners[3] = {&base.v0, &base.v1, &base.v2};
    const Vec3* now_corners[3] = {&now.v0, &now.v1, &now.v2};
    for (int c = 0; c < 3; ++c)
      if (find_rest(rest, *base_corners[c]) == v)
        ok(near_vec(*now_corners[c], rest0 + Vec3{0.5, 0, 0}),
           "opacity scales the delta");
  }
  ok(mesh.set_enabled(0, false, &err), "disable the layer");
  eval = mesh.evaluate(&err);
  ok(same_mesh(eval, mesh.baseline()), "a disabled layer evaluates as rest");
  ok(mesh.set_enabled(0, true, &err) && mesh.set_opacity(0, 1.0, &err),
     "re-enable and restore opacity");

  ok(mesh.add_delta(0, v, Vec3{0, 2, 0}, &err), "add_delta accumulates");
  ok(near_vec(mesh.displacement_at(v), Vec3{1, 2, 0}),
     "add_delta adds to the existing delta");
  ok(mesh.set_delta(0, v, Vec3{1, 0, 0}, &err), "reset the delta");

  // 4 — two layers compose, duplicate, merge.
  ok(mesh.set_delta(1, v, Vec3{-2, 0, 0}, &err), "layer 1 gets a delta");
  ok(near_vec(mesh.displacement_at(v), Vec3{0, 0, 0}),
     "1 + 0.5 * -2 = 0");
  const int copy = mesh.duplicate_layer(0, &err);
  ok(copy == 1 && mesh.layer_count() == 3, "duplicate inserts after source");
  ok(mesh.layer(1)->name == "Sculpt Copy", "duplicate name is unique");
  ok(mesh.clear_layer(1, &err),
     "clear zeroes the copy");
  ok(same_vec(mesh.displacement_at(v), Vec3{0, 0, 0}),
     "cleared copy contributes nothing");
  ok(mesh.remove_layer(1, &err), "remove the copy");
  ok(mesh.layer_count() == 2, "two layers remain");

  ok(mesh.merge_layers(0, 1, &err), "merge layer 1 into layer 0");
  ok(mesh.layer_count() == 1, "merge removes the source");
  ok(near_vec(mesh.layer(0)->delta[size_t(v)], Vec3{0, 0, 0}),
     "merge adds source * source opacity");
  ok(!mesh.merge_layers(0, 0, &err), "a layer cannot merge into itself");

  // 5 — brush falloff and capture.
  ok(mesh.clear_layer(0, &err), "clear before brush");
  const Vec3 center = rest[0];
  const int touched = mesh.add_brush_delta(0, center, 0.5, 1.0,
                                           Vec3{0, 1, 0}, &err);
  ok(touched > 0, "brush touches at least one vertex");
  ok(mesh.displacement_at(0).y > 0.0, "the nearest vertex moves");
  for (size_t i = 0; i < rest.size(); ++i) {
    if ((rest[i] - center).len() >= 0.5)
      ok(same_vec(mesh.displacement_at(int(i)), Vec3{}),
         "vertices outside the radius are untouched");
  }
  ok(mesh.add_brush_delta(0, center, 0.0, 1.0, Vec3{0, 1, 0}, &err) == -1,
     "zero radius is refused");

  std::vector<Vec3> target = rest;
  for (Vec3& point : target) point = point + Vec3{0, 0, 0.25};
  ok(mesh.capture_delta(0, target, &err), "capture a uniform offset");
  eval = mesh.evaluate(&err);
  for (size_t t = 0; t < eval.tris.size(); ++t) {
    const Tri& base = mesh.baseline().tris[t];
    const Tri& now = eval.tris[t];
    const Vec3* base_corners[3] = {&base.v0, &base.v1, &base.v2};
    const Vec3* now_corners[3] = {&now.v0, &now.v1, &now.v2};
    for (int c = 0; c < 3; ++c) {
      const int index = find_rest(rest, *base_corners[c]);
      if (index >= 0)
        ok(near_vec(*now_corners[c], rest[size_t(index)] + Vec3{0, 0, 0.25}),
           "capture applies to every vertex");
    }
  }
  ok(!mesh.capture_delta(0, std::vector<Vec3>(3), &err),
     "capture of the wrong size is refused");

  // 6 — apply bakes at the current level, then refuses a level change.
  ok(mesh.apply_layer(0, &err), "apply the layer into the baked state");
  ok(mesh.layer_count() == 0, "apply removes the layer");
  ok(mesh.active_layer() == -1, "apply clears the active layer");
  eval = mesh.evaluate(&err);
  for (size_t t = 0; t < eval.tris.size(); ++t) {
    const Tri& base = mesh.baseline().tris[t];
    const Tri& now = eval.tris[t];
    const Vec3* base_corners[3] = {&base.v0, &base.v1, &base.v2};
    const Vec3* now_corners[3] = {&now.v0, &now.v1, &now.v2};
    for (int c = 0; c < 3; ++c)
      ok(near_vec(*now_corners[c], *base_corners[c] + Vec3{0, 0, 0.25}),
         "baked displacement survives evaluation");
  }
  ok(!mesh.set_level(3, &err), "level change is refused while baked state exists");
  mesh.clear_layers();
  ok(mesh.set_level(3, &err), "clear_layers unlocks the level change");
  ok(mesh.set_level(2, &err), "back to level 2");
  ok(mesh.set_base(cage, 2, &err), "the same base is still accepted");

  // 7 — deterministic native serialization.
  MultiResMesh authored;
  ok(authored.set_base(cage, 2, &err), "authored mesh set_base");
  ok(authored.add_layer("Base", &err) == 0, "authored layer 0");
  ok(authored.set_delta(0, 3, Vec3{0.1, 0.2, 0.3}, &err), "authored delta");
  ok(authored.add_layer("Detail", &err) == 1, "authored layer 1");
  ok(authored.set_opacity(1, 0.25, &err), "authored opacity");
  ok(authored.set_delta(1, 4, Vec3{-0.4, 0.0, 0.5}, &err), "authored delta 2");
  const std::string blob_a = authored.serialize();
  const std::string blob_b = authored.serialize();
  ok(blob_a == blob_b, "serialization is deterministic");
  ok(blob_a.find("tetopath-multires") != std::string::npos,
     "serialization declares the native format");
  ok(blob_a.find("MRES") == std::string::npos,
     "no vendor magic is emitted");

  MultiResMesh reloaded;
  if (!reloaded.deserialize(blob_a, &err)) { std::printf("deserialize error: %s\n", err.c_str()); std::exit(1); }
  ++checks;
  ok(reloaded.level() == authored.level(), "level survives the round-trip");
  ok(reloaded.layer_count() == 2, "layers survive the round-trip");
  ok(reloaded.layer(0)->name == "Base" && reloaded.layer(1)->name == "Detail",
     "layer names survive the round-trip");
  ok(reloaded.layer(1)->opacity == 0.25, "opacity survives the round-trip");
  ok(reloaded.active_layer() == authored.active_layer(),
     "active layer survives the round-trip");
  ok(same_mesh(reloaded.evaluate(&err), authored.evaluate(&err)),
     "evaluated positions survive the round-trip");
  ok(reloaded.serialize() == blob_a, "re-serialization is byte-identical");

  // Creases are part of the authored cage, so the envelope must carry them;
  // dropping them would silently reload a smoother surface than the one that
  // was saved.
  MultiResMesh creased_mesh;
  PolyMesh creased_cage = cage;
  creased_cage.edge_creases = {{0, 2, 1.3}, {1, 5, 10.0}};
  creased_cage.vertex_creases = {{7, 0.7}};
  ok(creased_mesh.set_base(creased_cage, 2, &err), "creased mesh set_base");
  ok(creased_mesh.add_layer("Creased", &err) == 0, "creased mesh layer");
  ok(creased_mesh.set_delta(0, 2, Vec3{0.2, -0.1, 0.05}, &err),
     "creased mesh delta");
  const std::string creased_blob = creased_mesh.serialize();
  MultiResMesh creased_reloaded;
  ok(creased_reloaded.deserialize(creased_blob, &err),
     "creased envelope deserializes");
  ok(creased_reloaded.cage().edge_creases.size() == 2 &&
         creased_reloaded.cage().vertex_creases.size() == 1,
     "crease tables survive the round-trip");
  ok(creased_reloaded.cage().edge_creases[0].a == 0 &&
         creased_reloaded.cage().edge_creases[0].b == 2 &&
         creased_reloaded.cage().edge_creases[0].sharpness == 1.3 &&
         creased_reloaded.cage().edge_creases[1].sharpness == 10.0 &&
         creased_reloaded.cage().vertex_creases[0].vertex == 7 &&
         creased_reloaded.cage().vertex_creases[0].sharpness == 0.7,
     "crease values survive the round-trip");
  ok(same_mesh(creased_reloaded.evaluate(&err), creased_mesh.evaluate(&err)),
     "creased evaluation survives the round-trip");

  MultiResMesh bad;
  ok(!bad.deserialize("{}", &err), "an empty object is refused");
  ok(!bad.deserialize(
         "{\"format\":\"tetopath-multires\",\"version\":9}", &err),
     "an unknown version is refused");
  std::string truncated = blob_a;
  const size_t layer_pos = truncated.find("\"delta\"");
  ok(layer_pos != std::string::npos, "serialized delta block is present");
  truncated.insert(layer_pos + 7, "[]");
  ok(!bad.deserialize(truncated, &err),
     "a malformed delta block is refused");
  std::string bad_crease = creased_blob;
  const size_t crease_pos = bad_crease.find("\"edgeCreases\"");
  ok(crease_pos != std::string::npos, "serialized crease block is present");
  bad_crease.insert(crease_pos + 14, "[]");
  ok(!bad.deserialize(bad_crease, &err),
     "a malformed crease block is refused");

  // 8 — the base/level guard with layers present.
  MultiResMesh guarded;
  ok(guarded.set_base(cage, 1, &err), "guard mesh set_base");
  ok(guarded.add_layer("Keep", &err) == 0, "guard layer");
  ok(!guarded.set_level(2, &err), "level change with a layer is refused");
  ok(guarded.level() == 1, "the refused level change left the level alone");
  PolyMesh other = cage;
  other.points[0] = Vec3{3, 3, 3};
  ok(!guarded.set_base(other, 1, &err), "base change with a layer is refused");
  PolyMesh creased = cage;
  creased.edge_creases.push_back({0, 2, 2.0});
  ok(!guarded.set_base(creased, 1, &err),
     "crease change with a layer is refused");
  ok(guarded.cage().edge_creases.empty(),
     "the refused crease change left the cage alone");

  std::printf("multires_smoke: %d checks\n", checks);
  return 0;
}
