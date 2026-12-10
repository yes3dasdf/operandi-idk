// tetopath — mesh intake gate: extension dispatch, Wavefront OBJ triangulation,
// index rules, malformed-input honesty, and a real-geometry render using the
// Utah teapot fixture.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/gltf.h"
#include "tetopath/material.h"
#include "tetopath/mesh.h"
#include "tetopath/meshio.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"
#include "tetopath/subdiv.h"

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

bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

// Catmull-Clark backend parity (docs/design/18-section 4). OpenSubdiv and the
// in-tree evaluator are free to order child faces/triangles differently, so a
// triangle is compared as an unordered set of (position, UV) corners.
struct Corner {
  double x, y, z, u, v;
};

// Bucket coordinates before sorting. The two evaluators agree to roughly
// 1e-16, but a value can land at +2.7e-18 on one path and exactly 0 on the
// other; an exact sort would then line up different corners inside the same
// triangle. 1e-9 is the parity tolerance, so anything closer is "the same
// corner" for this gate.
long long parity_bucket(double value) {
  return static_cast<long long>(std::llround(value / 1e-9));
}

bool corner_less(const Corner& a, const Corner& b) {
  const long long ax = parity_bucket(a.x), bx = parity_bucket(b.x);
  if (ax != bx) return ax < bx;
  const long long ay = parity_bucket(a.y), by = parity_bucket(b.y);
  if (ay != by) return ay < by;
  const long long az = parity_bucket(a.z), bz = parity_bucket(b.z);
  if (az != bz) return az < bz;
  const long long au = parity_bucket(a.u), bu = parity_bucket(b.u);
  if (au != bu) return au < bu;
  return parity_bucket(a.v) < parity_bucket(b.v);
}

std::vector<Corner> sorted_corners(const Tri& t) {
  std::vector<Corner> c = {
      {t.v0.x, t.v0.y, t.v0.z, t.uv0.x, t.uv0.y},
      {t.v1.x, t.v1.y, t.v1.z, t.uv1.x, t.uv1.y},
      {t.v2.x, t.v2.y, t.v2.z, t.uv2.x, t.uv2.y},
  };
  std::stable_sort(c.begin(), c.end(), corner_less);
  return c;
}

bool same_triangle(const Tri& a, const Tri& b, double eps) {
  const std::vector<Corner> ca = sorted_corners(a);
  const std::vector<Corner> cb = sorted_corners(b);
  for (size_t i = 0; i < ca.size(); ++i) {
    if (!near(ca[i].x, cb[i].x, eps) || !near(ca[i].y, cb[i].y, eps) ||
        !near(ca[i].z, cb[i].z, eps) || !near(ca[i].u, cb[i].u, eps) ||
        !near(ca[i].v, cb[i].v, eps))
      return false;
  }
  return true;
}

bool same_mesh_unordered(const Mesh& a, const Mesh& b, double eps) {
  if (a.tris.size() != b.tris.size()) return false;
  std::vector<bool> used(b.tris.size(), false);
  for (const Tri& ta : a.tris) {
    bool found = false;
    for (size_t j = 0; j < b.tris.size(); ++j) {
      if (used[j] || !same_triangle(ta, b.tris[j], eps)) continue;
      used[j] = true;
      found = true;
      break;
    }
    if (!found) return false;
  }
  return true;
}

bool mesh_has_point(const Mesh& mesh, const Vec3& point, double eps) {
  for (const Tri& t : mesh.tris)
    for (const Vec3& v : {t.v0, t.v1, t.v2})
      if (near(v.x, point.x, eps) && near(v.y, point.y, eps) &&
          near(v.z, point.z, eps))
        return true;
  return false;
}

bool file_exists(const char* path) {
  std::FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  std::fclose(f);
  return true;
}

Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

Channel ccol(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}

Channel cstr(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}

Channel cint(long long v) {
  Channel c;
  c.type = Channel::kInt;
  c.i = v;
  return c;
}

Channel cbool_v(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}

std::string read_text(const char* path) {
  std::FILE* f = std::fopen(path, "rb");
  if (!f) return "";
  std::string text;
  char buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
  std::fclose(f);
  return text;
}

void write_text(const char* path, const char* text) {
  std::FILE* f = std::fopen(path, "wb");
  if (!f) {
    std::printf("FAIL: cannot write %s\n", path);
    std::exit(1);
  }
  std::fputs(text, f);
  std::fclose(f);
}

void write_binary(const char* path, const void* data, size_t size) {
  std::FILE* f = std::fopen(path, "wb");
  if (!f) {
    std::printf("FAIL: cannot write %s\n", path);
    std::exit(1);
  }
  std::fwrite(data, 1, size, f);
  std::fclose(f);
}

Scene make_teapot_scene() {
  Scene s;
  auto& ks = s.add(1, "KernelSettings", "kernelSettings");
  ks.channel("mode") = cstr("PathTracer");
  ks.channel("display") = cstr("sRGB");

  auto& cam = s.add(2, "Camera", "camera");
  cam.channel("position") = ccol({0.22, 1.7, 9.0});
  cam.channel("target") = ccol({0.22, 1.5, 0.0});
  cam.channel("fov") = cflt(39.0);
  cam.channel("fStop") = cflt(0.0);

  auto& sun = s.add(3, "SunLight", "sun");
  sun.channel("direction") = ccol({-0.4, -1.0, -0.5});
  sun.channel("color") = ccol({1.0, 0.97, 0.92});
  sun.channel("intensity") = cflt(2.4);

  auto& sky = s.add(4, "SkyLight", "sky");
  sky.channel("skyColor") = ccol({0.25, 0.35, 0.55});
  sky.channel("groundColor") = ccol({0.03, 0.03, 0.035});
  sky.channel("intensity") = cflt(0.6);

  auto& mesh = s.add(5, "MeshRef", "teapot");
  mesh.channel("meshFile") = cstr("tests/utah_teapot.obj");
  mesh.channel("color") = ccol({0.78, 0.74, 0.66});
  mesh.channel("roughness") = cflt(0.45);

  auto& floor = s.add(6, "Plane", "floor");
  floor.channel("y") = cflt(0.0);
  floor.channel("color") = ccol({0.42, 0.44, 0.46});
  floor.channel("roughness") = cflt(0.7);

  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
  return s;
}

}  // namespace

int main() {
  // 1 — extension dispatch is explicit: unsupported/missing files fail with a
  // reason instead of being parsed as glTF.
  {
    std::vector<Mesh> meshes;
    std::string err;
    ok(!load_mesh("tests/does_not_exist.obj", &meshes, &err), "missing obj fails");
    ok(err.find("cannot open") != std::string::npos, "missing obj error");

    err.clear();
    ok(!load_mesh("tests/utah_teapot.stl", &meshes, &err),
       "unsupported extension fails");
    ok(err.find("unsupported mesh format") != std::string::npos,
       "unsupported extension error");
  }

  // 2 — OBJ polygon fan triangulation, negative indices, v/vt/vn tokens, and
  // object/group splitting.
  {
    write_text("build/meshio_mixed.obj",
               "# mixed fixture\n"
               "v 0 0 0\n"
               "v 1 0 0\n"
               "v 1 1 0\n"
               "v 0 1 0\n"
               "vt 0 0\n"
               "vn 0 0 1\n"
               "o first\n"
               "f 1/1/1 2/1/1 3/1/1 4/1/1\n"
               "g second\n"
               "v 0 0 1\n"
               "v 1 0 1\n"
               "v 0 1 1\n"
               "f -3//1 -2//1 -1//1\n");
    std::vector<Mesh> meshes;
    std::string err;
    ok(load_mesh("build/meshio_mixed.obj", &meshes, &err), "mixed obj loads");
    ok(err.empty(), "mixed obj has no error");
    ok(meshes.size() == 2, "o/g split produces two meshes");
    ok(meshes[0].tris.size() == 2, "quad fan-triangulates to two triangles");
    ok(meshes[1].tris.size() == 1, "negative indices resolve");
    ok(meshes[0].nodes.size() >= 1 && meshes[0].tri_order.size() == 2,
       "obj mesh builds a BVH");
    ok(near(meshes[0].tris[0].n.z, 1.0, 1e-9), "geometric triangle normal");
    ok(near(meshes[1].tris[0].v0.z, 1.0, 1e-9), "negative index points at the right vertex");
  }

  // 2b — OBJ texture coordinates: v/vt faces keep the UV indices, the v axis
  // is flipped to the renderer's top-left convention, and bad vt indices fail.
  {
    write_text("build/meshio_uv.obj",
               "v 0 0 0\n"
               "v 1 0 0\n"
               "v 1 1 0\n"
               "vt 0 0\n"
               "vt 1 0\n"
               "vt 1 1\n"
               "f 1/1 2/2 3/3\n");
    std::vector<Mesh> meshes;
    std::string err;
    ok(load_obj("build/meshio_uv.obj", &meshes, &err), "uv obj loads");
    ok(meshes.size() == 1 && meshes[0].tris.size() == 1, "uv obj triangle");
    const Tri& t = meshes[0].tris[0];
    ok(near(t.uv0.x, 0.0, 1e-12) && near(t.uv0.y, 1.0, 1e-12),
       "OBJ vt v is flipped on the first vertex");
    ok(near(t.uv1.x, 1.0, 1e-12) && near(t.uv1.y, 1.0, 1e-12),
       "OBJ vt v is flipped on the second vertex");
    ok(near(t.uv2.x, 1.0, 1e-12) && near(t.uv2.y, 0.0, 1e-12),
       "OBJ vt v is flipped on the third vertex");

    write_text("build/meshio_bad_uv.obj",
               "v 0 0 0\nv 1 0 0\nv 1 1 0\nvt 0 0\nf 1/9 2/1 3/1\n");
    err.clear();
    ok(!load_obj("build/meshio_bad_uv.obj", &meshes, &err),
       "out-of-range vt fails");
    ok(err.find("invalid face index") != std::string::npos, "vt error is loud");
  }

  // 2b2 — glTF NORMAL is a shading normal like OBJ `vn`: it must survive
  // intake even when it disagrees with the geometric face normal.
  {
    const float positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    const float normals[9] = {0, 1, 0, 0, 1, 0, 0, 1, 0};
    const unsigned short indices[3] = {0, 1, 2};
    std::vector<unsigned char> bin;
    const auto append = [&](const void* data, size_t size) {
      const unsigned char* bytes =
          static_cast<const unsigned char*>(data);
      bin.insert(bin.end(), bytes, bytes + size);
    };
    append(positions, sizeof positions);
    append(normals, sizeof normals);
    append(indices, sizeof indices);
    write_binary("build/meshio_normals.bin", bin.data(), bin.size());
    write_text(
        "build/meshio_normals.gltf",
        "{"
        "\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"meshio_normals.bin\",\"byteLength\":78}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":72,\"byteLength\":6}],"
        "\"accessors\":["
        "{\"bufferView\":0,\"componentType\":5126,\"count\":3,"
        "\"type\":\"VEC3\"},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":3,"
        "\"type\":\"VEC3\"},"
        "{\"bufferView\":2,\"componentType\":5123,\"count\":3,"
        "\"type\":\"SCALAR\"}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":"
        "{\"POSITION\":0,\"NORMAL\":1},\"indices\":2}]}]"
        "}");
    std::vector<Mesh> meshes;
    std::string err;
    const bool normal_ok = load_gltf("build/meshio_normals.gltf", &meshes, &err);
    if (!normal_ok) std::printf("glTF NORMAL error: %s\n", err.c_str());
    ok(normal_ok, "glTF with NORMAL loads");
    ok(meshes.size() == 1 && meshes[0].tris.size() == 1,
       "glTF NORMAL keeps one triangle");
    const Tri& t = meshes[0].tris[0];
    ok(near(t.sn0.y, 1.0, 1e-9) && near(t.sn1.y, 1.0, 1e-9) &&
           near(t.sn2.y, 1.0, 1e-9),
       "glTF NORMAL wins over the geometric face normal");
  }

  // 2c — affine placement bakes into the mesh and the inverse maps world hits
  // back to object space for Object-projected textures.
  {
    write_text("build/meshio_transform.obj",
               "v 0 0 0\nv 1 0 0\nv 1 1 0\nf 1 2 3\n");
    std::vector<Mesh> meshes;
    std::string err;
    ok(load_mesh("build/meshio_transform.obj", &meshes, &err),
       "transform fixture loads");
    const double h = M_PI / 2.0;
    const Mat3x4 x = Mat3x4::from_trs({10, 0, 0}, {0, 0, h}, {2, 2, 2});
    const Mesh moved = transform_mesh(meshes[0], x);
    ok(near(moved.tris[0].v0.x, 10.0, 1e-9) &&
           near(moved.tris[0].v0.y, 0.0, 1e-9),
       "transform translates the first vertex");
    ok(near(moved.tris[0].v1.x, 10.0, 1e-9) &&
           near(moved.tris[0].v1.y, 2.0, 1e-9),
       "transform scales and rotates the second vertex");
    ok(near(moved.tris[0].v2.x, 8.0, 1e-9) &&
           near(moved.tris[0].v2.y, 2.0, 1e-9),
       "transform scales and rotates the third vertex");
    const Vec3 back = x.inverse().point(moved.tris[0].v2);
    ok(near(back.x, 1.0, 1e-9) && near(back.y, 1.0, 1e-9),
       "inverse maps world back to object space");

    Scene s;
    auto& cam = s.add(1, "Camera", "camera");
    cam.channel("position") = ccol({0, 0, 3});
    auto& mesh = s.add(2, "MeshRef", "moved");
    mesh.channel("meshFile") = cstr("build/meshio_transform.obj");
    mesh.channel("position") = ccol({0, 1, 0});
    mesh.channel("rotation") = cflt(90.0);
    mesh.channel("scale") = ccol({2, 2, 2});
    s.by_id.clear();
    for (auto& it : s.items) s.by_id[it.id] = &it;
    EnginePlan p;
    err.clear();
    build_engine_plan(s, "", &p, &err);
    ok(err.empty() && p.error.empty(), "transformed MeshRef plan builds");
    ok(p.meshes.size() == 1, "transformed MeshRef emits one mesh");
    const Mesh& baked = *p.meshes[0].mesh;
    const Vec3 obj = p.meshes[0].world_to_object.point(baked.tris[0].v1);
    ok(near(obj.x, 1.0, 1e-6) && near(obj.y, 0.0, 1e-6),
       "plan carries the world-to-object inverse");

    Scene zero = s;
    zero.by_id.clear();
    for (auto& it : zero.items) zero.by_id[it.id] = &it;
    zero.get(2)->channel("scale") = ccol({0, 1, 1});
    err.clear();
    build_engine_plan(zero, "", &p, &err);
    ok(!err.empty(), "zero scale is rejected");
    ok(err.find("not invertible") != std::string::npos,
       "zero-scale error names the transform");
  }

  // 3 — malformed faces are refused by line.
  {
    write_text("build/meshio_bad.obj", "v 0 0 0\nv 1 0 0\nf 1 2 9\n");
    std::vector<Mesh> meshes;
    std::string err;
    ok(!load_obj("build/meshio_bad.obj", &meshes, &err), "out-of-range face fails");
    ok(err.find("line 3") != std::string::npos, "face error names the line");

    write_text("build/meshio_nofaces.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\n");
    err.clear();
    ok(!load_obj("build/meshio_nofaces.obj", &meshes, &err),
       "vertex-only obj fails");
    ok(err.find("no faces") != std::string::npos, "no-faces error");
  }

  // 3b — Spectral's OBJ contract: `vn` is retained per corner, `s` splits smooth
  // groups (`off` = hard), and `usemtl` names survive intake without stealing
  // the scene material slot.
  {
    write_text("build/meshio_spectral_obj.obj",
               "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
               "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
               "vn 0 0 1\ns 4\nusemtl Red\n"
               "f 1/1/1 2/2/1 3/3/1\n"
               "s off\nusemtl Blue\n"
               "f 1/1/1 3/3/1 4/4/1\n");
    std::vector<Mesh> meshes;
    std::string err;
    ok(load_obj("build/meshio_spectral_obj.obj", &meshes, &err),
       "spectral OBJ accents load");
    ok(meshes.size() == 1 && meshes[0].tris.size() == 2,
       "spectral OBJ keeps both triangles in one group");
    const Mesh& m = meshes[0];
    ok(m.material_names.size() == 2 && m.material_names[0] == "Red" &&
           m.material_names[1] == "Blue",
       "usemtl names are collected in order");
    ok(m.tri_material.size() == 2 && m.tri_material[0] == 0 &&
           m.tri_material[1] == 1,
       "triangles retain their usemtl slot");
    ok(m.tri_smooth_group.size() == 2 && m.tri_smooth_group[0] == 4 &&
           m.tri_smooth_group[1] == -1,
       "s 4 and s off map to positive/negative groups");
    ok(near(m.tris[0].sn0.z, 1.0, 1e-9) &&
           near(m.tris[0].sn1.z, 1.0, 1e-9) &&
           near(m.tris[0].sn2.z, 1.0, 1e-9),
       "supplied vn becomes the corner shading normal");

    write_text("build/meshio_s_off.obj",
               "v 0 0 0\nv 1 0 0\nv 0.5 1 0\nv 0.5 0 1\ns off\n"
               "f 1 2 3\nf 1 2 4\n");
    std::vector<Mesh> hard;
    err.clear();
    ok(load_obj("build/meshio_s_off.obj", &hard, &err),
       "s-off fold loads");
    for (const Tri& t : hard[0].tris) {
      ok(near(t.sn0.dot(t.n), 1.0, 1e-9) &&
             near(t.sn1.dot(t.n), 1.0, 1e-9) &&
             near(t.sn2.dot(t.n), 1.0, 1e-9),
         "s off keeps every corner hard");
    }
  }

  // 4 — the Utah teapot fixture: 35,634 triangles, expected bounds and BVH.
  {
    std::vector<Mesh> meshes;
    std::string err;
    ok(load_mesh("tests/utah_teapot.obj", &meshes, &err), "teapot loads");
    ok(meshes.size() == 1, "teapot is one mesh");
    ok(meshes[0].tris.size() == 35634, "teapot triangle count");

    Vec3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
    for (const Tri& t : meshes[0].tris) {
      for (const Vec3& v : {t.v0, t.v1, t.v2}) {
        lo.x = std::fmin(lo.x, v.x);
        lo.y = std::fmin(lo.y, v.y);
        lo.z = std::fmin(lo.z, v.z);
        hi.x = std::fmax(hi.x, v.x);
        hi.y = std::fmax(hi.y, v.y);
        hi.z = std::fmax(hi.z, v.z);
      }
    }
    ok(near(lo.x, -3.0, 1e-4) && near(hi.x, 3.444643, 1e-4), "teapot x bounds");
    ok(near(lo.y, 0.0, 1e-4) && near(hi.y, 3.15, 1e-4), "teapot y bounds");
    ok(near(lo.z, -2.0, 1e-4) && near(hi.z, 2.0, 1e-4), "teapot z bounds");

    ok(!meshes[0].nodes.empty() && meshes[0].nodes.size() < meshes[0].tris.size() * 2,
       "teapot BVH node count is plausible");

    // A ray down the middle hits the body, not the BVH bounds.
    Ray r;
    r.o = Vec3{0.22, 1.5, 10.0};
    r.d = Vec3{0, 0, -1};
    MeshHit hit;
    ok(ray_mesh(r, meshes[0], &hit), "teapot center ray hits");
    ok(hit.t > 6.0 && hit.t < 10.0, "teapot hit distance is inside the bounds");
    ok(near(hit.n.len(), 1.0, 1e-6), "hit normal is unit length");
    ok(near(hit.sn.len(), 1.0, 1e-6), "hit shading normal is a unit vector");
  }

  // 4a — Phase B2a smooth shading normals (docs/architecture/10 §2): welded
  // corners agree across adjacent triangles, unshared corners carry the face
  // normal, and mirrored transforms stay unit and flipped consistently.
  {
    // Two triangles sharing edge AB with a 90-degree fold: a welded shared
    // vertex must produce one accumulated normal for both corners.
    std::vector<Mesh> meshes;
    std::string err;
    write_text("build/meshio_smooth.obj",
               "v 0 0 0\nv 1 0 0\nv 0.5 1 0\nv 0.5 0 1\n"
               "f 1 2 3\nf 1 2 4\n");
    ok(load_mesh("build/meshio_smooth.obj", &meshes, &err), "smooth obj loads");
    ok(meshes.size() == 1, "smooth obj is one mesh");
    const Mesh& m = meshes[0];
    ok(m.tris.size() == 2, "two triangles");
    for (const Tri& t : m.tris) {
      for (const Vec3* snp : {&t.sn0, &t.sn1, &t.sn2})
        ok(near(snp->len(), 1.0, 1e-9), "corner shading normal is unit");
    }
    const Tri* t0 = &m.tris[0];
    const Tri* t1 = &m.tris[1];
    const Vec3* pv[3] = {&t0->v0, &t0->v1, &t0->v2};
    const Vec3* pw[3] = {&t1->v0, &t1->v1, &t1->v2};
    const Vec3* snv[3] = {&t0->sn0, &t0->sn1, &t0->sn2};
    const Vec3* snw[3] = {&t1->sn0, &t1->sn1, &t1->sn2};
    int a0 = 0, a1 = 0;
    for (int c = 0; c < 3; ++c) {
      if (near(pv[c]->x, 0, 1e-12) && near(pv[c]->y, 0, 1e-12) &&
          near(pv[c]->z, 0, 1e-12))
        a0 = c;
      if (near(pw[c]->x, 0, 1e-12) && near(pw[c]->y, 0, 1e-12) &&
          near(pw[c]->z, 0, 1e-12))
        a1 = c;
    }
    ok(near(snv[a0]->x, snw[a1]->x, 1e-12) &&
           near(snv[a0]->y, snw[a1]->y, 1e-12) &&
           near(snv[a0]->z, snw[a1]->z, 1e-12),
       "adjacent corners weld to one accumulated normal");
    ok(near(snv[a0]->dot(t0->n), 0.7071067811865476, 1e-6),
       "folded shared corner averages the two faces");
    int b0 = -1;
    for (int c = 0; c < 3; ++c) {
      if (near(pv[c]->y, 1.0, 1e-12) && near(pv[c]->x, 0.5, 1e-12)) b0 = c;
    }
    ok(b0 >= 0 && near(snv[b0]->dot(t0->n), 1.0, 1e-9),
       "unshared corner carries the face normal");

    // A hit on the fold interpolates to a unit shading normal within the
    // shared hemisphere (no self-intersecting terminator by construction).
    MeshHit mh;
    Ray r;
    r.o = Vec3{0.5, 0.5, 5.0};
    r.d = Vec3{0, 0, -1};
    ok(ray_mesh(r, m, &mh), "fold ray hits");
    ok(near(mh.sn.len(), 1.0, 1e-6), "interpolated shading normal is unit");
    ok(mh.n.z > 0 && mh.sn.z > 0, "both normals face +z on the fold");

    // Mirrored placement: welded smooth normals stay unit and flip together
    // with the geometric normals (angle weighting is orientation-safe).
    Mat3x4 mirror = Mat3x4::from_trs(Vec3{0, 0, 0}, Vec3{0, 0, 0},
                                     Vec3{-1, 1, 1});
    const Mesh flipped = transform_mesh(m, mirror);
    for (const Tri& t : flipped.tris) {
      bool weld_tracked = false;
      for (const Vec3* snp : {&t.sn0, &t.sn1, &t.sn2}) {
        ok(near(snp->len(), 1.0, 1e-9), "mirrored corner stays unit");
        if (near(snp->dot(t.n), 0.7071067811865476, 1e-6)) weld_tracked = true;
      }
      ok(weld_tracked, "mirrored weld corners track the face normal sign");
    }
  }

  // 4b — Catmull-Clark control cages (docs/design/12 §6): the cage keeps its
  // n-gons, each level quadruples the quad count, and the plan evaluates the
  // authored level before either backend sees the triangles.
  {
    write_text("build/subdiv_cube.obj",
               "v -0.5 -0.5 0.5\n"
               "v 0.5 -0.5 0.5\n"
               "v 0.5 -0.5 -0.5\n"
               "v -0.5 -0.5 -0.5\n"
               "v -0.5 0.5 0.5\n"
               "v 0.5 0.5 0.5\n"
               "v 0.5 0.5 -0.5\n"
               "v -0.5 0.5 -0.5\n"
               "f 1 4 3 2\n"
               "f 5 1 2 6\n"
               "f 6 2 3 7\n"
               "f 7 3 4 8\n"
               "f 8 4 1 5\n"
               "f 5 6 7 8\n");
    std::vector<PolyMesh> cages;
    std::string err;
    ok(load_obj_cage("build/subdiv_cube.obj", &cages, &err),
       "subdivision cage loads");
    ok(cages.size() == 1, "cube cage is one mesh");
    ok(cages[0].points.size() == 8, "cube cage keeps 8 control points");
    ok(cages[0].faces.size() == 6, "cube cage keeps 6 n-gons");
    ok(cages[0].faces[0].points.size() == 4, "cube cage faces stay quads");

    const Mesh cage = catmull_clark(cages[0], 0);
    ok(cage.tris.size() == 12, "level 0 fan-triangulates the cage");
    const Mesh one = catmull_clark(cages[0], 1);
    ok(one.tris.size() == 48, "level 1 emits 24 quads / 48 triangles");
    const Mesh two = catmull_clark(cages[0], 2);
    ok(two.tris.size() == 192, "level 2 emits 96 quads / 192 triangles");
    ok(!two.nodes.empty() && two.tri_order.size() == two.tris.size(),
       "subdivided mesh builds a BVH");

    // Backend parity: the OpenSubdiv path and the in-tree evaluator implement
    // the same scheme and must agree to double precision on a manifold cage.
    const Mesh native_one = catmull_clark_native(cages[0], 1);
    ok(native_one.tris.size() == one.tris.size(),
       "OpenSubdiv and native agree on the level-1 triangle count");
    ok(same_mesh_unordered(native_one, one, 1e-9),
       "OpenSubdiv matches the native evaluator at level 1");
    const Mesh native_two = catmull_clark_native(cages[0], 2);
    ok(same_mesh_unordered(native_two, two, 1e-9),
       "OpenSubdiv matches the native evaluator at level 2");

    // Limit-surface projection is the default: the level-N cage is refined,
    // then its vertices are projected with the same limit stencils OpenSubdiv
    // uses. The unprojected refinement is still available for callers that
    // need the polygonal cage (and is what the older parity fixtures pinned).
    SubdivisionOptions cage_only;
    cage_only.limit_surface = false;
    const Mesh cage_one = catmull_clark(cages[0], 1, cage_only);
    ok(!same_mesh_unordered(cage_one, one, 1e-9),
       "default subdivision projects vertices onto the limit surface");
    ok(same_mesh_unordered(
           cage_one, catmull_clark_native(cages[0], 1, cage_only), 1e-9),
       "unprojected OpenSubdiv refinement matches native");

    // An infinitely sharp edge keeps its midpoint; a smooth edge uses the
    // four-point mask instead. This is the per-feature behavior the crease
    // tables add on top of the uniform scheme.
    PolyMesh creased = cages[0];
    creased.edge_creases.push_back({0, 3, 10.0});
    const Mesh creased_one = catmull_clark(creased, 1, cage_only);
    ok(mesh_has_point(creased_one, Vec3{0.0, -0.5, 0.5}, 1e-12),
       "infinitely sharp edge keeps its midpoint");
    ok(!mesh_has_point(cage_one, Vec3{0.0, -0.5, 0.5}, 1e-12),
       "smooth edge point is not the midpoint");
    ok(same_mesh_unordered(
           creased_one, catmull_clark_native(creased, 1, cage_only), 1e-9),
       "OpenSubdiv matches native on an infinitely sharp edge");
    const Mesh creased_limit = catmull_clark(creased, 2);
    ok(same_mesh_unordered(
           creased_limit, catmull_clark_native(creased, 2), 1e-9),
       "OpenSubdiv matches native on a creased limit surface");

    // A sharp vertex is a corner: it stays on the control point while the
    // smooth rule would pull it inward. Semi-sharp values are covered by the
    // same parity path because both evaluators decay them one level at a time.
    PolyMesh corner = cages[0];
    corner.vertex_creases.push_back({7, 10.0});
    const Mesh corner_one = catmull_clark(corner, 1, cage_only);
    ok(mesh_has_point(corner_one, cages[0].points[7], 1e-12),
       "infinitely sharp vertex stays at the cage corner");
    ok(same_mesh_unordered(
           corner_one, catmull_clark_native(corner, 1, cage_only), 1e-9),
       "OpenSubdiv matches native on a sharp vertex");

    PolyMesh semi = cages[0];
    semi.edge_creases.push_back({0, 1, 2.0});
    SubdivisionOptions semi_opts;
    semi_opts.limit_surface = false;
    ok(same_mesh_unordered(catmull_clark(semi, 2, semi_opts),
                           catmull_clark_native(semi, 2, semi_opts), 1e-9),
       "OpenSubdiv matches native on a semi-sharp crease");
    SubdivisionOptions no_creases = semi_opts;
    no_creases.creases = false;
    ok(same_mesh_unordered(catmull_clark(semi, 2, no_creases),
                           catmull_clark_native(semi, 2, no_creases), 1e-9),
       "the crease opt-out matches native");

    // Malformed crease entries are ignored by both backends instead of
    // reaching the topology tables with an out-of-range vertex.
    PolyMesh bad_creases = cages[0];
    bad_creases.edge_creases.push_back({0, 99, 10.0});
    bad_creases.edge_creases.push_back({1, 1, 10.0});
    bad_creases.edge_creases.push_back({0, 2, -1.0});
    bad_creases.vertex_creases.push_back({-1, 10.0});
    bad_creases.vertex_creases.push_back({99, 10.0});
    ok(same_mesh_unordered(catmull_clark(bad_creases, 1),
                           catmull_clark_native(bad_creases, 1), 1e-9) &&
           same_mesh_unordered(catmull_clark(bad_creases, 1), one, 1e-9),
       "out-of-range crease entries are ignored by both backends");

    // Crease-table sanitation (docs/design/18 §2.2): duplicate features
    // collapse to the strongest sharpness, a reversed pair names the same
    // edge, an entry on a non-existent edge is inert, and NaN/zero/negative
    // values are inactive. Both backends must agree with the single-crease
    // cage (and with the plain cage where the entry is inert).
    {
      PolyMesh dup_edge = cages[0];
      dup_edge.edge_creases = {{0, 1, 2.0}, {1, 0, 6.0}};
      PolyMesh max_edge = cages[0];
      max_edge.edge_creases = {{0, 1, 6.0}};
      ok(same_mesh_unordered(catmull_clark(dup_edge, 2, cage_only),
                             catmull_clark(max_edge, 2, cage_only), 1e-9) &&
             same_mesh_unordered(
                 catmull_clark(dup_edge, 2, cage_only),
                 catmull_clark_native(dup_edge, 2, cage_only), 1e-9),
         "duplicate edge creases collapse to the strongest value");

      PolyMesh dup_vertex = cages[0];
      dup_vertex.vertex_creases = {{7, 2.0}, {7, 6.0}};
      PolyMesh max_vertex = cages[0];
      max_vertex.vertex_creases = {{7, 6.0}};
      ok(same_mesh_unordered(catmull_clark(dup_vertex, 2, cage_only),
                             catmull_clark(max_vertex, 2, cage_only), 1e-9) &&
             same_mesh_unordered(
                 catmull_clark(dup_vertex, 2, cage_only),
                 catmull_clark_native(dup_vertex, 2, cage_only), 1e-9),
         "duplicate vertex creases collapse to the strongest value");

      PolyMesh inert = cages[0];
      inert.edge_creases = {{0, 2, 10.0}};  // 0 and 2 are not neighbours
      inert.edge_creases.push_back({0, 1, NAN});
      inert.edge_creases.push_back({0, 1, 0.0});
      inert.edge_creases.push_back({0, 1, -3.0});
      inert.vertex_creases.push_back({7, NAN});
      inert.vertex_creases.push_back({7, 0.0});
      inert.vertex_creases.push_back({7, -2.0});
      ok(same_mesh_unordered(catmull_clark(inert, 1, cage_only), cage_one,
                             1e-9),
         "inert or non-existent crease entries change nothing");
      ok(same_mesh_unordered(catmull_clark(inert, 1, cage_only),
                             catmull_clark_native(inert, 1, cage_only),
                             1e-9),
         "OpenSubdiv matches native on inert crease entries");
    }

    // OpenSubdiv stores crease sharpness as `float` and decays it in `float`
    // even though the primvar refiner evaluates in `double`. The oracle has
    // to use the same precision through every level; otherwise values such as
    // 1.3 diverge by more than the parity tolerance after one decay.
    for (double sharpness : {0.7, 1.1, 1.3, 2.3, 3.7, 5.9}) {
      for (int limit = 0; limit < 2; ++limit) {
        SubdivisionOptions sharp_opts;
        sharp_opts.limit_surface = limit != 0;
        PolyMesh edge_sharp = cages[0];
        edge_sharp.edge_creases = {{0, 1, sharpness}};
        PolyMesh vertex_sharp = cages[0];
        vertex_sharp.vertex_creases = {{7, sharpness}};
        for (int level = 1; level <= 3; ++level) {
          ok(same_mesh_unordered(
                 catmull_clark(edge_sharp, level, sharp_opts),
                 catmull_clark_native(edge_sharp, level, sharp_opts),
                 1e-9),
             "OpenSubdiv matches native on a non-exact edge sharpness");
          ok(same_mesh_unordered(
                 catmull_clark(vertex_sharp, level, sharp_opts),
                 catmull_clark_native(vertex_sharp, level, sharp_opts),
                 1e-9),
             "OpenSubdiv matches native on a non-exact vertex sharpness");
        }
      }
    }

    // A UV seam is a face-varying boundary, independent of the position
    // boundary mode and of position creases. Build a 2x1 strip with a split
    // UV column on the shared edge and check every boundary mode with and
    // without limit projection.
    PolyMesh seam;
    seam.points = {Vec3{0, 0, 0}, Vec3{1, 0, 0}, Vec3{2, 0, 0},
                   Vec3{2, 1, 0}, Vec3{1, 1, 0}, Vec3{0, 1, 0}};
    seam.uvs = {Vec2{0, 0},     Vec2{0.5, 0}, Vec2{0.5, 0}, Vec2{1, 0},
                Vec2{1, 1},     Vec2{0.5, 1}, Vec2{0.5, 1}, Vec2{0, 1}};
    PolyFace seam_left;
    seam_left.points = {0, 1, 4, 5};
    seam_left.uvs = {0, 1, 5, 7};
    PolyFace seam_right;
    seam_right.points = {1, 2, 3, 4};
    seam_right.uvs = {2, 3, 4, 6};
    seam.faces = {seam_left, seam_right};
    for (int mode = 0; mode < 3; ++mode) {
      for (int limit = 0; limit < 2; ++limit) {
        SubdivisionOptions seam_opts;
        seam_opts.boundary = SubdivisionOptions::VertexBoundary(mode);
        seam_opts.limit_surface = limit != 0;
        ok(same_mesh_unordered(catmull_clark(seam, 2, seam_opts),
                               catmull_clark_native(seam, 2, seam_opts),
                               1e-9),
           "OpenSubdiv matches native across a UV seam in every boundary mode");
      }
    }

    // The UV chart is its own surface: a position vertex crease must not pin
    // the corresponding UV value (an FVar channel whose topology matches the
    // position cage would inherit the position corner rule and do exactly
    // that).
    PolyMesh seam_creased = seam;
    seam_creased.vertex_creases.push_back({0, 10.0});
    const Mesh seam_creased_one = catmull_clark(seam_creased, 1, cage_only);
    bool uv_corner_pinned = false;
    for (const Tri& t : seam_creased_one.tris) {
      const Vec3 positions[3] = {t.v0, t.v1, t.v2};
      const Vec2 chart[3] = {t.uv0, t.uv1, t.uv2};
      for (int i = 0; i < 3; ++i) {
        if (near(positions[i].x, 0.0, 1e-12) &&
            near(positions[i].y, 0.0, 1e-12) &&
            near(chart[i].x, 0.0, 1e-12) && near(chart[i].y, 0.0, 1e-12))
          uv_corner_pinned = true;
      }
    }
    ok(!uv_corner_pinned,
       "a position vertex crease does not pin the UV chart corner");
    ok(same_mesh_unordered(
           seam_creased_one,
           catmull_clark_native(seam_creased, 1, cage_only), 1e-9),
       "OpenSubdiv matches native when a position crease meets a UV seam");

    // Boundary modes: edge-only sharpens boundary edges and moves a boundary
    // corner with the crease rule; edge-and-corner treats the vertex itself as
    // a corner and leaves it fixed.
    PolyMesh quad;
    quad.points = {Vec3{0, 0, 0}, Vec3{1, 0, 0}, Vec3{1, 1, 0}, Vec3{0, 1, 0}};
    PolyFace quad_face;
    quad_face.points = {0, 1, 2, 3};
    quad.faces.push_back(quad_face);
    SubdivisionOptions edge_only;
    edge_only.limit_surface = false;
    const Mesh boundary_crease = catmull_clark(quad, 1, edge_only);
    ok(!mesh_has_point(boundary_crease, Vec3{0, 0, 0}, 1e-12),
       "edge-only boundary follows the crease rule");
    ok(same_mesh_unordered(boundary_crease,
                           catmull_clark_native(quad, 1, edge_only), 1e-9),
       "OpenSubdiv matches native for edge-only boundaries");
    SubdivisionOptions edge_corner = edge_only;
    edge_corner.boundary = SubdivisionOptions::kBoundaryEdgeAndCorner;
    const Mesh fixed_corner = catmull_clark(quad, 1, edge_corner);
    ok(mesh_has_point(fixed_corner, Vec3{0, 0, 0}, 1e-12),
       "edge-and-corner keeps a boundary corner fixed");
    ok(same_mesh_unordered(fixed_corner,
                           catmull_clark_native(quad, 1, edge_corner), 1e-9),
       "OpenSubdiv matches native for edge-and-corner boundaries");

    bool smooth_unit = true;
    for (const Tri& t : two.tris)
      for (const Vec3* snp : {&t.sn0, &t.sn1, &t.sn2})
        if (!near(snp->len(), 1.0, 1e-9)) smooth_unit = false;
    ok(smooth_unit, "subdivided mesh carries unit smooth normals");

    Vec3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
    for (const Tri& t : two.tris) {
      for (const Vec3& v : {t.v0, t.v1, t.v2}) {
        lo.x = std::fmin(lo.x, v.x); lo.y = std::fmin(lo.y, v.y);
        lo.z = std::fmin(lo.z, v.z);
        hi.x = std::fmax(hi.x, v.x); hi.y = std::fmax(hi.y, v.y);
        hi.z = std::fmax(hi.z, v.z);
      }
    }
    ok(hi.x < 0.5 && lo.x > -0.5, "subdivision pulls the cube inside its cage");
    ok(near(hi.x, -lo.x, 1e-9) && near(hi.y, -lo.y, 1e-9) &&
           near(hi.z, -lo.z, 1e-9),
       "subdivided cube stays symmetric");

    // Per-corner UVs live in their own topology: a single quad at level 1
    // keeps every UV inside the unit chart and introduces the face center.
    write_text("build/subdiv_uv_quad.obj",
               "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
               "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
               "f 1/1 2/2 3/3 4/4\n");
    std::vector<PolyMesh> uv_cages;
    err.clear();
    ok(load_obj_cage("build/subdiv_uv_quad.obj", &uv_cages, &err),
       "UV cage loads");
    ok(uv_cages.size() == 1 && uv_cages[0].faces[0].uvs.size() == 4,
       "UV cage keeps per-corner indices");
    const Mesh uv = catmull_clark(uv_cages[0], 1);
    ok(uv.tris.size() == 8, "UV quad subdivides to four quads");
    bool uv_in_chart = true;
    bool uv_center = false;
    for (const Tri& t : uv.tris) {
      for (const Vec2& c : {t.uv0, t.uv1, t.uv2}) {
        if (c.x < -1e-9 || c.x > 1.0 + 1e-9 || c.y < -1e-9 ||
            c.y > 1.0 + 1e-9)
          uv_in_chart = false;
        if (near(c.x, 0.5, 1e-9) && near(c.y, 0.5, 1e-9)) uv_center = true;
      }
    }
    ok(uv_in_chart, "subdivided UVs stay inside the chart");
    ok(uv_center, "UV face point is the chart centre");
    const Mesh native_uv = catmull_clark_native(uv_cages[0], 1);
    ok(same_mesh_unordered(native_uv, uv, 1e-9),
       "OpenSubdiv matches native UV subdivision");

    // A shared UV topology (one value per position vertex) is the case where
    // an FVar channel would inherit *both* the position vertex crease and the
    // edge-and-corner boundary rule. The independent UV refiner must keep the
    // chart corner smooth.
    PolyMesh uv_creased = uv_cages[0];
    uv_creased.vertex_creases.push_back({0, 10.0});
    SubdivisionOptions uv_creased_opts;
    uv_creased_opts.limit_surface = false;
    uv_creased_opts.boundary = SubdivisionOptions::kBoundaryEdgeAndCorner;
    const Mesh uv_creased_one =
        catmull_clark(uv_creased, 1, uv_creased_opts);
    bool chart_corner_pinned = false;
    for (const Tri& t : uv_creased_one.tris) {
      const Vec3 positions[3] = {t.v0, t.v1, t.v2};
      const Vec2 chart[3] = {t.uv0, t.uv1, t.uv2};
      for (int i = 0; i < 3; ++i) {
        if (near(positions[i].x, 0.0, 1e-12) &&
            near(positions[i].y, 0.0, 1e-12) &&
            near(chart[i].x, 0.0, 1e-12) && near(chart[i].y, 0.0, 1e-12))
          chart_corner_pinned = true;
      }
    }
    ok(!chart_corner_pinned,
       "position crease and boundary mode do not pin a shared UV corner");
    ok(same_mesh_unordered(
           uv_creased_one,
           catmull_clark_native(uv_creased, 1, uv_creased_opts), 1e-9),
       "OpenSubdiv matches native on a shared UV chart with a crease");

    write_text("build/subdiv_degenerate.obj",
               "v 0 0 0\nv 1 0 0\nv 1 1 0\nf 1 2 2 3\n");
    std::vector<PolyMesh> bad_cages;
    err.clear();
    ok(!load_obj_cage("build/subdiv_degenerate.obj", &bad_cages, &err),
       "degenerate cage face fails");
    ok(err.find("degenerate") != std::string::npos,
       "degenerate cage error is named");

    // Plan integration: subdivisionLevel drives the OBJ cage path, defaults
    // smooth shading on, and rejects levels a caller cannot have meant.
    Scene s;
    auto& cam = s.add(1, "Camera", "camera");
    cam.channel("position") = ccol({0, 0, 3});
    auto& mesh = s.add(2, "MeshRef", "subdiv cube");
    mesh.channel("meshFile") = cstr("build/subdiv_cube.obj");
    mesh.channel("subdivisionLevel") = cint(2);
    s.by_id.clear();
    for (auto& it : s.items) s.by_id[it.id] = &it;

    EnginePlan p;
    err.clear();
    build_engine_plan(s, "", &p, &err);
    ok(err.empty() && p.error.empty(), "subdivision MeshRef plan builds");
    ok(p.meshes.size() == 1, "subdivision MeshRef emits one mesh");
    ok(p.meshes[0].mesh->tris.size() == 192, "plan bakes level 2");
    ok(p.meshes[0].smooth_shading, "subdivision defaults smooth shading on");

    Scene bad = s;
    bad.by_id.clear();
    for (auto& it : bad.items) bad.by_id[it.id] = &it;
    bad.get(2)->channel("subdivisionLevel") = cint(9);
    EnginePlan bad_plan;
    err.clear();
    build_engine_plan(bad, "", &bad_plan, &err);
    ok(!err.empty() && err.find("subdivisionLevel") != std::string::npos,
       "level above 8 is rejected by name");

    write_text("build/subdiv_cube.gltf", "{}");
    Scene gltf = s;
    gltf.by_id.clear();
    for (auto& it : gltf.items) gltf.by_id[it.id] = &it;
    gltf.get(2)->channel("meshFile") = cstr("build/subdiv_cube.gltf");
    gltf.get(2)->channel("subdivisionLevel") = cint(1);
    EnginePlan gltf_plan;
    err.clear();
    build_engine_plan(gltf, "", &gltf_plan, &err);
    ok(!err.empty() && err.find("unsupported control cage format") !=
           std::string::npos,
       "non-OBJ/LXO cage is refused with the reason");

    // Render-time subdivision (docs/architecture/12 §1): the bridge switch
    // refines to the kernel's ceiling, which the plan consumes instead of
    // carrying only as a diagnostic. The authored level stays the floor.
    {
      auto with_ceiling = [&](long long ceiling, bool switch_on, EnginePlan* out,
                              std::string* error) {
        Scene rt = s;
        Item& kernel = rt.add(3, "KernelSettings", "kernel");
        kernel.channel("maxSubdivisionLevel") = cint(ceiling);
        rt.rebuild_index();
        rt.get(2)->channel("renderSubdivision") = cbool_v(switch_on);
        rt.rebuild_index();
        error->clear();
        build_engine_plan(rt, "", out, error);
      };
      EnginePlan rt;
      std::string rterr;
      with_ceiling(3, true, &rt, &rterr);
      ok(rterr.empty() && rt.meshes.size() == 1 &&
             rt.meshes[0].mesh->tris.size() == 768,
         "renderSubdivision bakes to the kernel ceiling");
      ok(rt.max_subdivision_level == 3, "kernel ceiling is carried in the plan");

      EnginePlan floor;
      with_ceiling(1, true, &floor, &rterr);
      ok(rterr.empty() && floor.meshes.size() == 1 &&
             floor.meshes[0].mesh->tris.size() == 192,
         "a ceiling below the authored level is not a downgrade");

      EnginePlan off;
      with_ceiling(3, false, &off, &rterr);
      ok(rterr.empty() && off.meshes.size() == 1 &&
             off.meshes[0].mesh->tris.size() == 192,
         "renderSubdivision off keeps the authored level");

      EnginePlan unset;
      with_ceiling(0, true, &unset, &rterr);
      ok(!rterr.empty() && rterr.find("maxSubdivisionLevel") != std::string::npos,
         "renderSubdivision without a ceiling fails by name");

      EnginePlan too_high;
      with_ceiling(10, true, &too_high, &rterr);
      ok(!rterr.empty() && rterr.find("limit 8") != std::string::npos,
         "a ceiling beyond the native evaluator is a loud error");
    }
  }

  // 5 — CPU render of the fixture, including a depth pass through the BVH.
  {
    Scene scene = make_teapot_scene();
    RenderOptions opt;
    opt.spp = 1;
    opt.resolution_over = "48x36";
    opt.aov_mask = kAovBitDepth | kAovBitNormal;
    AovBuffers aovs;
    std::vector<float> img;
    RenderStats stats;
    std::string err;
    ok(render_core(scene, opt, &img, &stats, &err, &aovs),
       "teapot render completes");

    int hits = 0, background = 0;
    bool depth_ok = true;
    for (int i = 0; i < stats.width * stats.height; ++i) {
      if (aovs.depth[size_t(i)] > 0.0)
        ++hits;
      else
        ++background;
      if (!std::isfinite(aovs.depth[size_t(i)]) || aovs.depth[size_t(i)] < 0.0)
        depth_ok = false;
      for (int c = 0; c < 3; ++c) {
        if (!std::isfinite(aovs.normal[size_t(i) * 3 + c]))
          depth_ok = false;
      }
    }
    ok(depth_ok, "teapot data passes are finite");
    ok(hits > 200 && background > 20, "teapot covers the frame with background");

    // The saved scene is also the manual CLI fixture.
    std::FILE* f = std::fopen("build/teapot.mrx", "wb");
    ok(f != nullptr, "teapot scene file opens");
    if (f) {
      const std::string text = scene.dump_to_text();
      std::fwrite(text.data(), 1, text.size(), f);
      std::fclose(f);
    }
  }

  // 6 — CLI end-to-end over the OBJ fixture (supervisor + file stage).
  if (file_exists("build/tetopath")) {
    const int rc = std::system(
        "./build/tetopath render build/teapot.mrx --cpu --res 32x24 --spp 1 "
        "-o build/teapot.tga --aovs beauty,depth --aov-dir build "
        "> build/teapot_cli.log 2>&1");
    ok(rc == 0, "teapot cli render exits zero");
    ok(file_exists("build/teapot.tga"), "teapot beauty exists");
    ok(file_exists("build/teapot_depth.exr"), "teapot depth pass exists");

    // The backend flag is gone: Metal is the only render backend
    // (docs/design/29 §0). --cpu remains as the hidden oracle switch above.
    const int gpu_rc = std::system(
        "./build/tetopath render build/teapot.mrx --gpu --res 8x8 --spp 1 "
        "-o build/gpu_flag.tga > build/gpu_flag.log 2>&1");
    ok(gpu_rc != 0, "--gpu is rejected");
    ok(!file_exists("build/gpu_flag.tga"), "--gpu writes no image");
  }

  // 6a — direct LXOB geometry intake: a `MeshRef` can point at the Host scene
  // instead of the importer's sidecar OBJ. The document's `Cube` layer is the
  // wrapped cube with seven VMAD seam overrides, so the UV checks below fail if
  // the parser drops the override (a seam corner reads the per-point value) or
  // forgets the bottom-left → top-left flip.
  const char* lxo_geometry_fixture = nullptr;
  if (file_exists("example1.lxo")) {
    lxo_geometry_fixture = "example1.lxo";
  } else if (file_exists("library/scene-mesh/imports/example1.lxo")) {
    lxo_geometry_fixture = "library/scene-mesh/imports/example1.lxo";
  }
  if (lxo_geometry_fixture) {
    std::vector<Mesh> lxo_baked;
    std::string lxo_err;
    ok(load_mesh(lxo_geometry_fixture, &lxo_baked, &lxo_err),
       "lxo dispatch loads geometry");
    ok(lxo_baked.size() == 1 && lxo_baked[0].tris.size() == 12,
       "lxo bakes 6 quads to 12 triangles");
    ok(!lxo_baked[0].nodes.empty() &&
           lxo_baked[0].tri_order.size() == lxo_baked[0].tris.size(),
       "lxo mesh builds its BVH");
    ok(near(lxo_baked[0].tris[0].uv0.x, 0.25, 1e-6) &&
           near(lxo_baked[0].tris[0].uv0.y, 1.0, 1e-6),
       "lxo flips VMAP V into the top-left convention");
    // Polygon 1 is [4,0,1,5]; its second fan triangle has point 0 at corner 1,
    // where VMAD overrides the point map with (1.0, 1/3).
    ok(near(lxo_baked[0].tris[2].uv1.x, 1.0, 1e-6) &&
           near(lxo_baked[0].tris[2].uv1.y, 2.0 / 3.0, 1e-5),
       "lxo keeps the VMAD seam override");

    std::vector<PolyMesh> lxo_cages;
    ok(load_mesh_cage(lxo_geometry_fixture, &lxo_cages, &lxo_err),
       "lxo cage dispatch loads the n-gon layer");
    ok(lxo_cages.size() == 1 && lxo_cages[0].points.size() == 8 &&
           lxo_cages[0].faces.size() == 6,
       "lxo cage keeps 8 points and 6 quads");
    if (!lxo_cages.empty()) {
      const PolyMesh& cage = lxo_cages[0];
      ok(cage.uvs.size() == 14, "lxo cage dedups VMAP + VMAD to 14 UVs");
      ok(cage.faces[0].points == std::vector<int>({0, 3, 2, 1}) &&
             cage.faces[1].points == std::vector<int>({4, 0, 1, 5}) &&
             cage.faces[5].points == std::vector<int>({4, 5, 6, 7}),
         "lxo cage keeps polygon order");
      ok(cage.faces[0].uvs.size() == 4, "lxo cage keeps corner UVs");
      ok(near(cage.points[0].x, -0.5, 1e-6) &&
             near(cage.points[0].y, -0.5, 1e-6) &&
             near(cage.points[0].z, 0.5, 1e-6),
         "lxo cage reads PNTS coordinates");
      const Vec2 first = cage.uvs[size_t(cage.faces[0].uvs[0])];
      ok(near(first.x, 0.25, 1e-6) && near(first.y, 1.0, 1e-6),
         "lxo cage flips V into the top-left convention");
      const Mesh refined = catmull_clark(cage, 2);
      ok(refined.tris.size() == 192, "lxo cage bakes to 192 triangles");
    }

    // Plan integration: a MeshRef can name the `.lxo` directly, both baked and
    // through the Catmull-Clark cage at `subdivisionLevel`.
    Scene lxo_scene;
    auto& lxo_cam = lxo_scene.add(1, "Camera", "camera");
    lxo_cam.channel("position") = ccol({0, 0, 3});
    auto& lxo_mesh = lxo_scene.add(2, "MeshRef", "lxo cube");
    lxo_mesh.channel("meshFile") = cstr(lxo_geometry_fixture);
    lxo_scene.by_id.clear();
    for (auto& it : lxo_scene.items) lxo_scene.by_id[it.id] = &it;

    EnginePlan lxo_plan;
    std::string lxo_plan_err;
    build_engine_plan(lxo_scene, "", &lxo_plan, &lxo_plan_err);
    ok(lxo_plan_err.empty() && lxo_plan.error.empty(),
       "lxo MeshRef plan builds");
    ok(lxo_plan.meshes.size() == 1 &&
           lxo_plan.meshes[0].mesh->tris.size() == 12,
       "plan bakes the lxo geometry");

    lxo_scene.get(2)->channel("subdivisionLevel") = cint(2);
    EnginePlan lxo_subdiv;
    lxo_plan_err.clear();
    build_engine_plan(lxo_scene, "", &lxo_subdiv, &lxo_plan_err);
    ok(lxo_plan_err.empty() && lxo_subdiv.error.empty(),
       "lxo subdivision plan builds");
    ok(lxo_subdiv.meshes.size() == 1 &&
           lxo_subdiv.meshes[0].mesh->tris.size() == 192,
       "plan subdivides the lxo cage at level 2");

    std::vector<Mesh> missing;
    lxo_err.clear();
    ok(!load_mesh("tests/does_not_exist.lxo", &missing, &lxo_err),
       "missing lxo fails");
    ok(lxo_err.find("cannot open") != std::string::npos,
       "missing lxo error");

    write_text("build/meshio_bad.lxo", "FORM but not LXOB\n");
    lxo_err.clear();
    ok(!load_mesh("build/meshio_bad.lxo", &missing, &lxo_err),
       "non-LXOB payload fails");
    ok(lxo_err.find("not an LXOB file") != std::string::npos,
       "non-LXOB payload error");
  }

  // 6b — the LXOB importer + native subdivision, end to end: the fixture's
  // PSUB layer becomes a MeshRef with LAYR's refinement level 2, and both the
  // sidecar cage and the renderer agree on it. The vendor fixture is ignored by
  // git, so the block is skipped when it is absent; look in the library first
  // and keep the repo-root spelling for local checkouts.
  const char* lxo_fixture = nullptr;
  if (file_exists("example1.lxo")) {
    lxo_fixture = "example1.lxo";
  } else if (file_exists("library/scene-mesh/imports/example1.lxo")) {
    lxo_fixture = "library/scene-mesh/imports/example1.lxo";
  }
  if (file_exists("tools/import_lxo.py") && lxo_fixture &&
      file_exists("build/tetopath")) {
    // The library path contains `&`; single-quote it for the shell.
    const std::string import_cmd =
        "python3 tools/import_lxo.py '" + std::string(lxo_fixture) +
        "' build/imported_subdiv.mrx > build/imported_subdiv.log 2>&1";
    const int rc = std::system(import_cmd.c_str());
    ok(rc == 0, "lxo importer exits zero");
    ok(file_exists("build/imported_subdiv.obj"), "importer writes the OBJ cage");
    ok(file_exists("build/imported_subdiv.import.json"),
       "importer writes the report");

    Scene imported;
    std::string perr;
    ok(imported.parse_from_text(read_text("build/imported_subdiv.mrx"), &perr),
       "imported scene parses");
    const Item* cube = imported.find_first("MeshRef");
    ok(cube != nullptr, "imported scene has a MeshRef");
    if (cube) {
      const Channel* level = cube->find("subdivisionLevel");
      ok(level != nullptr && level->type == Channel::kInt && level->i == 2,
         "imported MeshRef carries level 2");
      const Channel* smooth = cube->find("smoothShading");
      ok(smooth != nullptr && smooth->type == Channel::kBool && smooth->b,
         "imported MeshRef enables smooth shading");
      // The fixture has `oc_octaneSubd = 0`: the LAYR surface is the render
      // surface, so no render-time refinement switch is emitted.
      const Channel* render_sub = cube->find("renderSubdivision");
      ok(render_sub == nullptr,
         "imported MeshRef omits renderSubdivision when the source disables it");
    }

    std::vector<PolyMesh> cages;
    std::string cerr;
    ok(load_obj_cage("build/imported_subdiv.obj", &cages, &cerr),
       "imported OBJ is a control cage");
    ok(cages.size() == 1 && cages[0].faces.size() == 6 &&
           cages[0].uvs.size() > cages[0].points.size(),
       "imported cage keeps 6 quads and VMAD seam UVs");

    // Direct `.lxo` intake and the importer's sidecar OBJ must describe the same
    // cage. The two loaders number points/UVs differently (OBJ compacts by
    // first use, LXOB keeps source indices), so compare each face as a canonical
    // set of (position, UV) corners instead of raw index tables.
    std::vector<PolyMesh> direct;
    if (load_mesh_cage(lxo_fixture, &direct, &cerr) && direct.size() == 1 &&
        cages.size() == 1) {
      const PolyMesh& from_obj = cages[0];
      const PolyMesh& from_lxo = direct[0];
      auto corners_of = [](const PolyMesh& mesh, size_t face) {
        std::vector<Corner> corners;
        const PolyFace& poly = mesh.faces[face];
        for (size_t i = 0; i < poly.points.size(); ++i) {
          const Vec3& p = mesh.points[size_t(poly.points[i])];
          Vec2 uv;
          if (i < poly.uvs.size() && poly.uvs[i] >= 0)
            uv = mesh.uvs[size_t(poly.uvs[i])];
          corners.push_back(Corner{p.x, p.y, p.z, uv.x, uv.y});
        }
        std::sort(corners.begin(), corners.end(), corner_less);
        return corners;
      };
      bool same = from_obj.points.size() == from_lxo.points.size() &&
                  from_obj.uvs.size() == from_lxo.uvs.size() &&
                  from_obj.faces.size() == from_lxo.faces.size();
      for (size_t f = 0; same && f < from_obj.faces.size(); ++f) {
        const std::vector<Corner> a = corners_of(from_obj, f);
        const std::vector<Corner> b = corners_of(from_lxo, f);
        same = a.size() == b.size();
        for (size_t i = 0; same && i < a.size(); ++i)
          same = near(a[i].x, b[i].x, 1e-6) &&
                 near(a[i].y, b[i].y, 1e-6) &&
                 near(a[i].z, b[i].z, 1e-6) &&
                 near(a[i].u, b[i].u, 1e-6) &&
                 near(a[i].v, b[i].v, 1e-6);
      }
      ok(same, "direct lxo cage matches the importer's OBJ cage");
    }
    const Mesh baked = catmull_clark(cages[0], 2);
    ok(baked.tris.size() == 192, "imported cage bakes to 192 triangles");

    // The fixture's displacement chain is native now: the graph keeps the
    // scratches/transform/UVW nodes and the material resolves the baked
    // displacement plus shading-only round edges.
    const Item* imported_disp = imported.find_first("Displacement");
    ok(imported_disp != nullptr,
       "imported scene has a Displacement node");
    if (imported_disp) {
      // D2/D3/D8: the source's nested chain resolves UV set identity and the
      // sampling fields on the native displacement node.
      const Channel* uv_set = imported_disp->find("uvSet");
      ok(uv_set && uv_set->type == Channel::kInt && uv_set->i == 1,
         "imported Displacement carries UV set 1 from the UvwProj chain");
      const Channel* lod = imported_disp->find("lod");
      ok(lod && lod->type == Channel::kInt && lod->i == 4096,
         "imported Displacement carries LOD 4096 from a4096x4096");
      const Channel* filter = imported_disp->find("filter");
      ok(filter && filter->type == Channel::kString &&
             filter->s == "Gaussian",
         "imported Displacement carries the Gaussian filter");
      const Channel* radius = imported_disp->find("filterRadius");
      ok(radius && radius->type == Channel::kFloat && radius->f == 12.0,
         "imported Displacement carries the 12-pixel filter radius");
      const Channel* system = imported_disp->find("system");
      ok(system && system->type == Channel::kString &&
             system->s == "High",
         "imported Displacement carries the High-quality system");
    }
    ok(imported.find_first("TexScratches") != nullptr,
       "imported scene has a TexScratches node");
    ok(imported.find_first("TransformValue") != nullptr,
       "imported scene has a TransformValue node");
    ok(imported.find_first("UvwProj") != nullptr,
       "imported scene has a UvwProj node");
    ok(imported.find_first("RoundEdges") != nullptr,
       "imported scene has a RoundEdges node");
    ok(imported.find_first("FloatValue") != nullptr,
       "imported scene has FloatValue scalar nodes");
    // The free-standing Standard Surface graph is native too: its material
    // becomes a second Material and every RGB constant is a TexConstant.
    int material_nodes = 0;
    int texconstant_nodes = 0;
    int source_nodes = 0;
    for (const Item& item : imported.items) {
      if (item.type == "Material") ++material_nodes;
      if (item.type == "TexConstant") ++texconstant_nodes;
      if (item.type == "SourceNode") ++source_nodes;
    }
    ok(material_nodes == 2,
       "imported scene has Universal and Standard Surface materials");
    ok(texconstant_nodes >= 12,
       "every Spectral RGB constant is a native TexConstant");
    ok(source_nodes == 2,
       "only the area light and duplicate mesh wrapper remain placeholders");
    // The Standard Surface material has native consumers for its displacement
    // and round-edges links, plus roughnessExtra folded into roughness.
    const Item* standard_surface = nullptr;
    for (const Item& item : imported.items) {
      if (item.type == "Material" &&
          item.name == "Spectral Standard Surface Material")
        standard_surface = &item;
    }
    ok(standard_surface != nullptr,
       "imported scene has the Standard Surface material");
    if (standard_surface) {
      PlanMaterial ssmat;
      std::string ssmerr;
      ok(resolve_material(imported, *standard_surface, &ssmat, &ssmerr),
         "Standard Surface material resolves");
      ok(near(ssmat.roughness, 0.2, 1e-6),
         "Standard Surface roughness survives translation");
      ok(ssmat.dispersion_mode == 0,
         "Standard Surface dispersion stays off without a coefficient");
      ok(ssmat.emission_weight == 0.0 && near(ssmat.emission_color.x, 1.0, 1e-6),
         "Standard Surface emission is folded inline, not linked");
    }
    const Item* imported_material = imported.find_first("Material");
    ok(imported_material != nullptr,
       "imported scene has the translated Material");
    if (imported_material) {
      PlanMaterial mat;
      std::string merr;
      ok(resolve_material(imported, *imported_material, &mat, &merr),
         "imported material resolves");
      ok(near(mat.displacement_amount, 0.281, 1e-4) &&
             near(mat.displacement_zero, 0.5, 1e-6),
         "displacement amount/black level survive translation");
      ok(mat.displacement_texture.kind == kTextureScratches,
         "displacement texture is the native scratches field");
      ok(mat.displacement_uv_set == 1 && mat.displacement_lod == 4096 &&
             mat.displacement_filter == kDisplacementFilterGaussian &&
             mat.displacement_filter_radius == 12.0 &&
             mat.displacement_system == kDisplacementSystemHigh,
         "displacement sampling fields survive translation");
      ok(mat.emission_weight == 0.0 && near(mat.emission_color.x, 1.0, 1e-6),
         "Universal emission is folded inline, not linked");
      ok(near(mat.round_edges, 0.028, 1e-4) &&
             near(mat.round_edges_roundness, 1.0, 1e-6),
         "round edges radius/roundness survive translation");
    }

    EnginePlan displaced;
    std::string derr;
    build_engine_plan(imported, "build/", &displaced, &derr);
    if (!displaced.error.empty())
      std::printf("displacement plan error: %s\n", displaced.error.c_str());
    ok(displaced.error.empty(), "imported displacement plan builds");
    ok(displaced.meshes.size() == 1 &&
           displaced.meshes[0].mesh->tris.size() == 192,
       "displacement bake keeps the subdivided triangle count");
    if (displaced.meshes.size() == 1) {
      const PlanMesh& pm = displaced.meshes[0];
      ok(pm.displacement_lod == 4096 &&
             pm.displacement_filter == kDisplacementFilterGaussian &&
             pm.displacement_filter_radius == 12.0 &&
             pm.displacement_uv_set == 1,
         "the plan reports the resolved displacement sampling fields");
    }

    const std::string report_text =
        read_text("build/imported_subdiv.import.json");
    ok(report_text.find("\"levelSource\": \"LAYR refinement 2\"") !=
           std::string::npos,
       "import report records which subdivision level source won");
    ok(report_text.find("\"renderSubdivision\": false") != std::string::npos &&
           report_text.find("\"loadCage\": false") != std::string::npos,
       "import report records the mesh-item subdivision switches");
    ok(report_text.find("\"maxSubdivisionLevel\"") != std::string::npos,
       "import report carries the kernel subdivision ceiling");
    ok(report_text.find("\"roundEdges.mode\"") != std::string::npos,
       "import report records the round-edges simplification");
    ok(report_text.find("\"displacement.sampling\"") != std::string::npos &&
           report_text.find("does not build an internal displacement map") !=
               std::string::npos,
       "import report records the resolved-but-direct displacement sampling");
    ok(report_text.find("\"standardSurface.inputs\"") != std::string::npos,
       "import report records the Standard Surface input simplification");
    ok(report_text.find("source channels with no native consumer: "
                        "coatingAnisotropy, coatingRotation, "
                        "filmIor, filmwidth, scatteringAnisotropy, "
                        "sheenBrdf, subsurface, subsurfaceAnisotropy, "
                        "thinWall") != std::string::npos,
       "report names only the remaining blocked channels");
    ok(report_text.find("roughnessExtra") == std::string::npos,
       "roughnessExtra is consumed into native roughness");
    ok(report_text.find("\"placeholderItems\": 2") != std::string::npos,
       "import report leaves only the area light and mesh wrapper inert");

    const int rrc = std::system(
        "./build/tetopath render build/imported_subdiv.mrx --cpu --res 48x36 "
        "--spp 1 -o build/imported_subdiv.tga "
        "> build/imported_subdiv_render.log 2>&1");
    ok(rrc == 0, "imported subdivision scene renders");
    ok(file_exists("build/imported_subdiv.tga"),
       "imported subdivision beauty exists");
  }

  std::printf("meshio_smoke: PASS (%d checks)\n", checks);
  return 0;
}
