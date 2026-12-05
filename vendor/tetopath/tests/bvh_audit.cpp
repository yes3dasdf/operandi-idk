// tetopath — BVH integrity gate (OV0, docs/design/34 §4).
//
// The benchmark lab's `--check-bvh` found real structural defects before any
// performance number was trusted. This gate does the same job on the CPU BVH
// that is both the software oracle and the source of the GPU leaf ordering:
// child indices, parent/child bounds, leaf ranges, duplicates, escaped
// triangles, and leaf-bounds containment.
//
// A gate that can pass with the audit disabled is not a gate, so each clean
// case is paired with a deliberately corrupted copy that must fail.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "tetopath/mesh.h"
#include "tetopath/meshio.h"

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

Tri make_tri(const Vec3& v0, const Vec3& v1, const Vec3& v2, double u, double v) {
  Tri t;
  t.v0 = v0;
  t.v1 = v1;
  t.v2 = v2;
  Vec3 n = cross(v1 - v0, v2 - v0);
  const double len = n.len();
  t.n = len > 0 ? n * (1.0 / len) : Vec3{0, 1, 0};
  t.sn0 = t.sn1 = t.sn2 = t.n;
  t.uv0 = Vec2{u, v};
  t.uv1 = Vec2{u + 0.5, v};
  t.uv2 = Vec2{u, v + 0.5};
  return t;
}

// A jittered grid: many triangles, shared edges, unequal sizes, and enough
// leaves that the tree is deeper than one split.
Mesh make_grid(int n) {
  Mesh m;
  m.tris.reserve(size_t(n) * size_t(n) * 2);
  auto pos = [&](int x, int y) {
    const double fx = double(x) / double(n);
    const double fy = double(y) / double(n);
    const double z = 0.15 * std::sin(fx * 9.0) * std::cos(fy * 7.0);
    return Vec3{fx, fy, z};
  };
  for (int y = 0; y < n; ++y) {
    for (int x = 0; x < n; ++x) {
      const Vec3 a = pos(x, y), b = pos(x + 1, y);
      const Vec3 c = pos(x + 1, y + 1), d = pos(x, y + 1);
      m.tris.push_back(make_tri(a, b, c, 0.0, 0.0));
      m.tris.push_back(make_tri(a, c, d, 0.0, 0.0));
    }
  }
  m.build_bvh();
  return m;
}

void expect_clean(const Mesh& m, const char* label) {
  const BvhAudit a = audit_bvh(m);
  if (!a.ok()) {
    std::printf(
        "FAIL: %s: nodes=%d leaves=%d missing=%d dup=%d badChild=%d "
        "badBounds=%d badRange=%d escape=%d\n",
        label, a.nodes, a.leaves, a.missing, a.duplicate, a.bad_child,
        a.bad_bounds, a.bad_range, a.escaped);
  }
  ok(a.ok(), label);
}

int first_leaf(const Mesh& m) {
  for (size_t i = 0; i < m.nodes.size(); ++i)
    if (m.nodes[i].tri_count > 0) return int(i);
  return -1;
}

int first_leaf_with_multiple(const Mesh& m) {
  for (size_t i = 0; i < m.nodes.size(); ++i)
    if (m.nodes[i].tri_count > 1) return int(i);
  return -1;
}

}  // namespace

int main() {
  // Empty mesh: no tree, no claims.
  {
    Mesh empty;
    const BvhAudit a = audit_bvh(empty);
    ok(a.ok(), "empty mesh audits clean");
    ok(a.nodes == 0, "empty mesh has no nodes");
  }

  // Single triangle: root is a leaf.
  {
    Mesh one;
    one.tris.push_back(make_tri({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, 0, 0));
    one.build_bvh();
    const BvhAudit a = audit_bvh(one);
    ok(a.ok(), "single triangle audits clean");
    ok(a.nodes == 1 && a.leaves == 1, "single triangle is one leaf");
    ok(a.max_leaf == 1 && a.max_depth == 0, "single triangle depth/leaf");
  }

  // Multi-level tree.
  const Mesh grid = make_grid(32);
  expect_clean(grid, "32x32 grid audits clean");
  {
    const BvhAudit a = audit_bvh(grid);
    ok(a.nodes > 1, "grid has internal nodes");
    ok(a.leaves > 1, "grid has multiple leaves");
    ok(a.max_depth >= 2, "grid is deeper than one split");
    ok(a.max_leaf <= 8, "grid respects the leaf ceiling");
    ok(a.leaf_triangles == (long long)grid.tris.size(),
       "every triangle appears in exactly one leaf");
  }

  // Corruption 1 — child index outside the node array.
  {
    Mesh bad = grid;
    bad.nodes[0].left = int(bad.nodes.size()) + 3;
    const BvhAudit a = audit_bvh(bad);
    ok(!a.ok() && a.bad_child > 0, "audit catches an out-of-range child");
  }

  // Corruption 2 — duplicated leaf entry.
  {
    Mesh bad = grid;
    const int leaf = first_leaf_with_multiple(bad);
    ok(leaf >= 0, "grid has a multi-triangle leaf to corrupt");
    if (leaf >= 0) {
      const int start = bad.nodes[leaf].tri_start;
      bad.tri_order[size_t(start)] = bad.tri_order[size_t(start) + 1];
    }
    const BvhAudit a = audit_bvh(bad);
    ok(!a.ok() && (a.duplicate > 0 || a.missing > 0),
       "audit catches a duplicated triangle");
  }

  // Corruption 3 — leaf range past the end of the order array.
  {
    Mesh bad = grid;
    const int leaf = first_leaf(bad);
    ok(leaf >= 0, "grid has a leaf for the range test");
    if (leaf >= 0) bad.nodes[leaf].tri_start = int(bad.tri_order.size()) + 1;
    const BvhAudit a = audit_bvh(bad);
    ok(!a.ok() && a.bad_range > 0, "audit catches an out-of-range leaf");
  }

  // Corruption 4 — escaped primitive index.
  {
    Mesh bad = grid;
    const int leaf = first_leaf(bad);
    if (leaf >= 0) bad.tri_order[size_t(bad.nodes[leaf].tri_start)] = -1;
    const BvhAudit a = audit_bvh(bad);
    ok(!a.ok() && a.escaped > 0, "audit catches an escaped primitive");
  }

  // Corruption 5 — parent bounds no longer contain a child.
  {
    Mesh bad = grid;
    bad.nodes[0].hi[0] -= 1000.0;
    const BvhAudit a = audit_bvh(bad);
    ok(!a.ok() && a.bad_bounds > 0, "audit catches child bounds escape");
  }

  // Real geometry: the Utah teapot through the OBJ intake.
  {
    std::vector<Mesh> meshes;
    std::string err;
    ok(load_mesh("tests/utah_teapot.obj", &meshes, &err),
       ("teapot loads: " + err).c_str());
    ok(!meshes.empty(), "teapot produced a mesh");
    for (size_t i = 0; i < meshes.size(); ++i) {
      expect_clean(meshes[i], "teapot mesh audits clean");
      const BvhAudit a = audit_bvh(meshes[i]);
      std::printf(
          "bvh[teapot %zu]: nodes=%d leaves=%d leaf_tris=%lld max_leaf=%d "
          "max_depth=%d\n",
          i, a.nodes, a.leaves, a.leaf_triangles, a.max_leaf, a.max_depth);
    }
  }

  std::printf("bvh_audit: PASS (%d checks)\n", checks);
  return 0;
}
