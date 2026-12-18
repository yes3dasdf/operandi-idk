// tetopath — Phase 3 material graph smoke: linked-wins, color/scalar texture
// evaluator (constant/checker/noise), inline fallback, dedupe, and the
// honesty (loud-failure) contract.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/image.h"
#include "tetopath/material.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"

using namespace tetopath;

namespace {

int g_checks = 0;
void ok(bool condition, const char* what) {
  ++g_checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", g_checks, what);
    std::exit(1);
  }
}

void rebuild(Scene& s) {
  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
}

void remove_links_to(Scene& s, uint64_t id, const std::string& ch) {
  for (auto it = s.links.begin(); it != s.links.end();) {
    if (it->to.id == id && it->to.ch == ch) {
      it = s.links.erase(it);
    } else {
      ++it;
    }
  }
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

Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

Channel ccolor(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}

Channel cbool_v(bool v) {
  Channel c;
  c.type = Channel::kBool;
  c.b = v;
  return c;
}

bool build(const Scene& scene, EnginePlan* plan, std::string* err) {
  err->clear();
  build_engine_plan(scene, "", plan, err);
  return err->empty() && plan->error.empty();
}

void expect_fail(const Scene& scene, const char* needle, const char* what) {
  EnginePlan plan;
  std::string err;
  const bool built = build(scene, &plan, &err);
  if (built) {
    std::printf("expected-fail-check '' built ok; err='%s'\n", err.c_str());
  } else if (err.find(needle) == std::string::npos) {
    std::printf("expected-fail-check '%s' missing from err='%s'\n", needle,
                err.c_str());
  }
  ok(!built, what);
  ok(err.find(needle) != std::string::npos, what);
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

// Unit cube with 12 outward triangles, used by the adaptive-tessellation gate.
Mesh adaptive_cube() {
  const Vec3 c[8] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
                     {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};
  const int f[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
                        {0, 1, 5}, {0, 5, 4}, {3, 7, 6}, {3, 6, 2},
                        {0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5}};
  Mesh m;
  for (const auto& idx : f) {
    Tri t;
    t.v0 = c[idx[0]];
    t.v1 = c[idx[1]];
    t.v2 = c[idx[2]];
    t.n = cross(t.v1 - t.v0, t.v2 - t.v0).normalize();
    t.sn0 = t.sn1 = t.sn2 = t.n;
    t.uv0 = {t.v0.x, t.v0.y};
    t.uv1 = {t.v1.x, t.v1.y};
    t.uv2 = {t.v2.x, t.v2.y};
    m.tris.push_back(t);
  }
  return m;
}

}  // namespace

int main() {
  // 1 — material scene: graph links resolve two slots, checker is linked-wins.
  {
    Scene s = make_material_scene();
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "material scene builds");
    ok(s.links.size() == 5, "material scene has five links");
    ok(p.materials.size() == 2, "two resolved materials (deduped)");
    ok(p.sphere.material >= 0 && p.sphere.material < int(p.materials.size()),
       "sphere material slot");
    ok(p.planes.size() == 1 && p.planes[0].material >= 0, "plane material slot");
    const PlanMaterial& gold = p.materials[p.sphere.material];
    ok(gold.model == kMaterialMetal, "gold is Metal");
    ok(std::fabs(gold.albedo.x - 0.95) < 1e-12 && gold.albedo.y == 0.65,
       "gold albedo");
    ok(gold.roughness_texture.kind == kTextureNoise,
       "gold roughness linked to noise");
    const PlanMaterial& tiles = p.materials[p.planes[0].material];
    ok(tiles.model == kMaterialDiffuse, "tiles are Diffuse");
    ok(tiles.texture.kind == kTextureChecker, "tiles albedo linked to checker");
    ok(tiles.roughness_texture.kind == kTextureChecker,
       "tiles roughness linked to checker");
    ok(tiles.texture.scale.x == 2.0 && tiles.texture.scale.y == 2.0,
       "checker scale");
    // p=(0.25...)*2 -> 0.5 -> even; p=(0.75...)*2 -> 1.5 -> odd.
    const Vec3 a = eval_material_albedo(tiles, {0.25, 0.25, 0.25});
    const Vec3 b = eval_material_albedo(tiles, {0.75, 0.25, 0.25});
    ok(a.x == 0.85 && a.z == 0.8, "checker even color");
    ok(b.x == 0.12 && b.z == 0.5, "checker odd color");
    const double rough_a = eval_material_roughness(tiles, {0.25, 0.0, 0.25});
    const double rough_b = eval_material_roughness(tiles, {0.75, 0.0, 0.25});
    ok(rough_a == 0.35 && rough_b == 0.9, "scalar checker roughness");
    const double grain = eval_material_roughness(gold, {1.2, 2.3, 0.4});
    ok(grain >= 0.15 && grain <= 0.45, "noise roughness stays in its ramp");

    // Round-trip the graph, then rebuild the plan.
    const std::string text = s.dump_to_text();
    Scene reloaded;
    std::string rerr;
    ok(reloaded.parse_from_text(text, &rerr), "material scene round-trip");
    EnginePlan p2;
    ok(build(reloaded, &p2, &rerr), "reloaded material plan builds");
    ok(p2.materials.size() == 2, "reloaded material count");
    ok(p2.materials[p2.planes[0].material].texture.kind == kTextureChecker,
       "reloaded checker survives");
  }

  // 2 — inline fallback keeps the Phase 1/2 demo behavior.
  {
    Scene s = make_demo_scene();
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "demo builds");
    ok(p.materials.size() == 2, "demo inline materials dedupe to two");
    ok(p.materials[p.sphere.material].model == kMaterialDiffuse,
       "roughness 1 inline -> Diffuse");
    ok(p.materials[p.sphere.material].albedo.x == 0.8, "sphere inline color");
    ok(p.materials[p.planes[0].material].model == kMaterialSpecular,
       "glossy inline -> Specular");
    ok(std::fabs(p.materials[p.planes[0].material].specular - 0.05) < 1e-12,
       "inline dielectric F0");
  }

  // 2c — material tags: a shape can name its material with the Host-style
  // `materialTag` channel; it resolves exactly like the `material` name.
  {
    Scene s;
    auto& mesh = s.add(1, "MeshRef", "tagged");
    mesh.channel("meshFile") = cstr("tests/utah_teapot.obj");
    mesh.channel("materialTag") = cstr("tagged material");
    auto& mat = s.add(2, "Material", "tagged material");
    mat.channel("model") = cstr("Diffuse");
    mat.channel("albedo") = ccolor({0.1, 0.2, 0.3});
    mat.channel("roughness") = cflt(1.0);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "materialTag scene builds");
    ok(p.meshes.size() == 1, "materialTag emits one mesh");
    const PlanMaterial& m = p.materials[p.meshes[0].material];
    ok(m.albedo.x == 0.1 && m.albedo.y == 0.2 && m.albedo.z == 0.3,
       "materialTag resolves the named material");
  }
  {
    Scene s;
    auto& mesh = s.add(1, "MeshRef", "tagged");
    mesh.channel("meshFile") = cstr("tests/utah_teapot.obj");
    mesh.channel("materialTag") = cstr("missing tag");
    rebuild(s);
    expect_fail(s, "no Material named 'missing tag'",
                "an unknown material tag fails loudly");
  }

  // 2d — every renderable shape gets a material: ensure_shape_materials links
  // the shared neutral default and writes the tag.
  {
    Scene s;
    auto& mesh = s.add(1, "MeshRef", "untagged");
    mesh.channel("meshFile") = cstr("tests/utah_teapot.obj");
    uint64_t next_id = 2;
    const std::size_t assigned = ensure_shape_materials(&s, &next_id);
    ok(assigned == 1, "one shape receives the default material");
    ok(next_id == 3, "the default material consumes one id");
    const Item* default_mat = s.find_first("Material");
    ok(default_mat && default_mat->name == kDefaultMaterialName,
       "the default material item exists");
    ok(s.link_into({1, "material"}) != nullptr,
       "the shape is linked to the default");
    const Item* shape = s.get(1);
    ok(shape && shape->find("materialTag") &&
           shape->find("materialTag")->s == kDefaultMaterialName,
       "the shape carries the default material tag");
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "default-material scene builds");
    ok(p.meshes.size() == 1 && p.meshes[0].material >= 0,
       "the default material resolves for the mesh");
    // Idempotent: a second pass changes nothing.
    const std::size_t again = ensure_shape_materials(&s, &next_id);
    ok(again == 0 && next_id == 3,
       "ensure_shape_materials is idempotent on an assigned scene");
  }

  // 2e — two material tags on one mesh stay two assignments: the bridge emits
  // one MeshRef per primitive group, each with its own tag and material.
  {
    Scene s;
    auto& first = s.add(1, "MeshRef", "tagged 0");
    first.channel("meshFile") = cstr("tests/utah_teapot.obj");
    first.channel("materialTag") = cstr("red");
    auto& second = s.add(2, "MeshRef", "tagged 1");
    second.channel("meshFile") = cstr("tests/utah_teapot.obj");
    second.channel("materialTag") = cstr("blue");
    auto& red = s.add(3, "Material", "red");
    red.channel("model") = cstr("Diffuse");
    red.channel("albedo") = ccolor({1.0, 0.0, 0.0});
    red.channel("roughness") = cflt(1.0);
    auto& blue = s.add(4, "Material", "blue");
    blue.channel("model") = cstr("Diffuse");
    blue.channel("albedo") = ccolor({0.0, 0.0, 1.0});
    blue.channel("roughness") = cflt(1.0);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "two-tag scene builds");
    ok(p.meshes.size() == 2, "two tags emit two meshes");
    ok(p.materials[p.meshes[0].material].albedo.x == 1.0 &&
           p.materials[p.meshes[1].material].albedo.z == 1.0,
       "each mesh keeps its own material tag");
  }

  // 2b — N2 emission: inline color/weight/two-sided resolve; texture links
  // into an emission channel stay a loud plan error (inline-only slice).
  {
    Scene s;
    auto& sphere = s.add(1, "Sphere", "sphere");
    sphere.channel("center") = ccolor({0, 0, 0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("emit");
    auto& mat = s.add(2, "Material", "emit");
    mat.channel("model") = cstr("Diffuse");
    mat.channel("albedo") = ccolor({0, 0, 0});
    mat.channel("roughness") = cflt(1.0);
    mat.channel("emissionColor") = ccolor({1.0, 0.5, 0.25});
    mat.channel("emissionWeight") = cflt(3.0);
    mat.channel("emissionTwoSided") = cbool_v(true);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "emissive material scene builds");
    const PlanMaterial& m = p.materials[p.sphere.material];
    ok(m.emission_color.x == 1.0 && m.emission_color.y == 0.5 &&
           m.emission_color.z == 0.25 && m.emission_weight == 3.0 &&
           m.emission_two_sided,
       "emission color/weight/two-sided resolve");
  }
  {
    // The source's older `emission` spelling is the weight fallback.
    Scene s;
    auto& sphere = s.add(1, "Sphere", "sphere");
    sphere.channel("center") = ccolor({0, 0, 0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("emit");
    auto& mat = s.add(2, "Material", "emit");
    mat.channel("model") = cstr("Diffuse");
    mat.channel("albedo") = ccolor({0, 0, 0});
    mat.channel("roughness") = cflt(1.0);
    mat.channel("emission") = cflt(2.0);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err) && p.materials[p.sphere.material].emission_weight == 2.0,
       "legacy emission weight spelling resolves");
  }
  {
    Scene s;
    auto& sphere = s.add(1, "Sphere", "sphere");
    sphere.channel("center") = ccolor({0, 0, 0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("emit");
    auto& mat = s.add(2, "Material", "emit");
    mat.channel("model") = cstr("Diffuse");
    mat.channel("albedo") = ccolor({0, 0, 0});
    mat.channel("roughness") = cflt(1.0);
    auto& tex = s.add(3, "TexConstant", "red");
    tex.channel("value") = ccolor({1, 0, 0});
    Link l;
    l.from = {3, "output"};
    l.to = {2, "emissionColor"};
    s.links.push_back(l);
    rebuild(s);
    expect_fail(s, "texture links into these channels",
                "emission texture links are refused");
  }

  // 2f — N3 opacity v1 (docs/design/19 §5): inline constant alpha-tested
  // coverage. Defaults are inert, values clamp, texture links are refused,
  // dedupe distinguishes coverage, and geometry below the cutoff is culled.
  {
    Scene s;
    auto& sphere = s.add(1, "Sphere", "sphere");
    sphere.channel("center") = ccolor({0, 0, 0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("cover");
    auto& mat = s.add(2, "Material", "cover");
    mat.channel("model") = cstr("Diffuse");
    mat.channel("albedo") = ccolor({0.5, 0.5, 0.5});
    mat.channel("roughness") = cflt(1.0);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "opacity default scene builds");
    const PlanMaterial& m = p.materials[p.sphere.material];
    ok(m.opacity == 1.0 && m.opacity_threshold == 0.5 &&
           plan_material_visible(m),
       "opacity defaults are inert");
  }
  {
    Scene s;
    auto& sphere = s.add(1, "Sphere", "sphere");
    sphere.channel("center") = ccolor({0, 0, 0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("cover");
    auto& mat = s.add(2, "Material", "cover");
    mat.channel("model") = cstr("Diffuse");
    mat.channel("albedo") = ccolor({0.5, 0.5, 0.5});
    mat.channel("roughness") = cflt(1.0);
    mat.channel("opacity") = cflt(2.5);
    mat.channel("opacityThreshold") = cflt(-1.0);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "opacity clamp scene builds");
    const PlanMaterial& m = p.materials[p.sphere.material];
    ok(m.opacity == 1.0, "opacity clamps to one");
    ok(m.opacity_threshold == 0.0, "opacity threshold clamps to zero");
    ok(plan_material_visible(m), "a clamped opacity stays visible");
  }
  {
    // Two visible materials that differ only in opacity must not dedupe;
    // identical coverage still shares one slot.
    Scene s;
    for (uint64_t i = 0; i < 2; ++i) {
      auto& sphere = s.add(1 + i * 2, "Sphere", "sphere");
      sphere.channel("center") = ccolor({double(i) * 2.0, 0, 0});
      sphere.channel("radius") = cflt(1.0);
      sphere.channel("material") = cstr(i == 0 ? "a" : "b");
      auto& mat = s.add(2 + i * 2, "Material", i == 0 ? "a" : "b");
      mat.channel("model") = cstr("Diffuse");
      mat.channel("albedo") = ccolor({0.5, 0.5, 0.5});
      mat.channel("roughness") = cflt(1.0);
      mat.channel("opacity") = cflt(i == 0 ? 0.8 : 0.9);
    }
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "opacity dedupe scene builds");
    ok(p.materials.size() == 2,
       "dedupe keeps materials with different opacity distinct");

    for (auto& item : s.items) {
      if (item.type == "Material") item.channel("opacity") = cflt(0.8);
    }
    EnginePlan same;
    std::string same_err;
    ok(build(s, &same, &same_err), "equal-opacity scene builds");
    ok(same.materials.size() == 1,
       "dedupe folds materials with equal opacity");
  }
  {
    Scene s;
    auto& sphere = s.add(1, "Sphere", "sphere");
    sphere.channel("center") = ccolor({0, 0, 0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("hidden");
    auto& floor = s.add(2, "Plane", "floor");
    floor.channel("y") = cflt(0.0);
    floor.channel("material") = cstr("floor");
    auto& hidden = s.add(3, "Material", "hidden");
    hidden.channel("model") = cstr("Diffuse");
    hidden.channel("albedo") = ccolor({1.0, 0.0, 0.0});
    hidden.channel("roughness") = cflt(1.0);
    hidden.channel("opacity") = cflt(0.25);
    hidden.channel("opacityThreshold") = cflt(0.5);
    auto& floor_mat = s.add(4, "Material", "floor");
    floor_mat.channel("model") = cstr("Diffuse");
    floor_mat.channel("albedo") = ccolor({0.5, 0.5, 0.5});
    floor_mat.channel("roughness") = cflt(1.0);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "opacity culling scene builds");
    ok(!p.has_sphere, "opacity below the cutoff culls the sphere");
    ok(p.planes.size() == 1, "a visible plane survives the cull");
  }
  {
    Scene s;
    auto& sphere = s.add(1, "Sphere", "sphere");
    sphere.channel("center") = ccolor({0, 0, 0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("cover");
    auto& mat = s.add(2, "Material", "cover");
    mat.channel("model") = cstr("Diffuse");
    mat.channel("albedo") = ccolor({0.5, 0.5, 0.5});
    mat.channel("roughness") = cflt(1.0);
    auto& tex = s.add(3, "TexConstant", "alpha");
    tex.channel("value") = ccolor({1, 1, 1});
    Link l;
    l.from = {3, "output"};
    l.to = {2, "opacity"};
    s.links.push_back(l);
    rebuild(s);
    expect_fail(s, "texture links into these channels",
                "opacity texture links are refused");
  }

  // 3 — value dedupe: two shapes with identical inline materials share a slot.
  {
    Scene s;
    auto& a = s.add(1, "Plane", "a");
    a.channel("y") = cflt(0.0);
    a.channel("color") = ccolor({0.4, 0.5, 0.6});
    a.channel("roughness") = cflt(1.0);
    auto& b = s.add(2, "Plane", "b");
    b.channel("y") = cflt(2.0);
    b.channel("color") = ccolor({0.4, 0.5, 0.6});
    b.channel("roughness") = cflt(1.0);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "dedupe scene builds");
    ok(p.materials.size() == 1, "identical inline materials dedupe");
    ok(p.planes[0].material == p.planes[1].material, "same slot index");
  }

  // 4 — TexConstant: linked-wins albedo and scalar roughness.
  {
    Scene s;
    auto& sphere = s.add(1, "Sphere", "sphere");
    sphere.channel("center") = ccolor({0, 0, 0});
    sphere.channel("radius") = cflt(1.0);
    sphere.channel("material") = cstr("paint");
    auto& mat = s.add(2, "Material", "paint");
    mat.channel("model") = cstr("Specular");
    mat.channel("albedo") = ccolor({0, 0, 0});  // linked value must win
    mat.channel("roughness") = cflt(1.0);
    auto& tex = s.add(3, "TexConstant", "tint");
    tex.channel("value") = ccolor({0.1, 0.9, 0.4});
    auto& rough = s.add(4, "TexConstant", "rough");
    rough.channel("value") = cflt(0.22);
    Link l1;
    l1.from = {3, "output"};
    l1.to = {2, "albedo"};
    Link l2;
    l2.from = {4, "output"};
    l2.to = {2, "roughness"};
    s.links = {l1, l2};
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "constant texture scene builds");
    const PlanMaterial& m = p.materials[p.sphere.material];
    ok(m.texture.kind == kTextureConstant, "constant texture kind");
    const Vec3 c = eval_material_albedo(m, {5, 5, 5});
    ok(c.x == 0.1 && c.y == 0.9 && c.z == 0.4, "constant value wins over inline");
    ok(m.roughness_texture.kind == kTextureConstant,
       "TexConstant scalar roughness kind");
    ok(std::fabs(eval_material_roughness(m, {5, 5, 5}) - 0.22) < 1e-12,
       "TexConstant scalar roughness");
  }

  // 5 — checker transform: scale, offset, and Y rotation.
  {
    PlanMaterial m;
    m.texture.kind = kTextureChecker;
    m.texture.color_a = {1, 0, 0};
    m.texture.color_b = {0, 1, 0};
    m.texture.scale = {2, 2, 2};
    Vec3 a = eval_material_albedo(m, {0.25, 0.25, 0.25});
    Vec3 b = eval_material_albedo(m, {0.75, 0.25, 0.25});
    ok(a.y == 0 && b.x == 0, "checker scale parity");

    m.texture.scale = {1, 1, 1};
    m.texture.offset = {1, 0, 0};
    a = eval_material_albedo(m, {0.25, 0.25, 0.25});
    ok(a.x == 0 && a.y == 1, "checker offset parity");

    m.texture.offset = {0, 0, 0};
    m.texture.rotation = {0, M_PI / 2, 0};
    b = eval_material_albedo(m, {0.75, 0.25, 0.25});
    ok(b.x == 0 && b.y == 1, "checker Y rotation parity");
  }

  // 6 — honesty: unsupported models/textures/projections and bad references
  // fail the plan instead of silently falling back.
  {
    Scene s = make_material_scene();
    s.get(7)->channel("model") = cstr("Toon");
    expect_fail(s, "unknown model", "unknown material model fails");
  }
  {
    Scene s = make_material_scene();
    s.get(9)->type = "TexVoronoi";
    expect_fail(s, "unsupported texture node type", "unsupported texture fails");
  }
  {
    Scene s = make_material_scene();
    s.get(9)->channel("projection") = cstr("Triplanar");
    expect_fail(s, "unsupported", "unsupported projection fails");
  }
  {
    // TexImage is supported, but its authored path is mandatory and image
    // loading is a plan-time gate (docs/design/13-image-textures.md).
    Scene s = make_material_scene();
    s.get(9)->type = "TexImage";
    expect_fail(s, "file: expected an image path", "TexImage needs a file");
  }
  {
    Scene s = make_material_scene();
    s.get(10)->channel("noiseType") = cstr("Fractal");
    expect_fail(s, "unsupported", "unknown noise family fails");
  }
  {
    // The public table is the single name→group+family source. The expected
    // mapping below is an independent copy of
    // procedural_shader_inventory.csv's contract_group column, so a drifted table is
    // caught here even though unfitted families never reach a plan.
    struct Expected {
      const char* name;
      NoiseType group;
    };
    static const Expected kExpected[] = {
        {"value", kNoiseValue},
        {"boxnoise3d", kNoiseProceduralCore3d},
        {"cellnoise3d", kNoiseProceduralCore3d},
        {"modnoise3d", kNoiseProceduralCore3d},
        {"vlnoise3d", kNoiseProceduralCore3d},
        {"boxnoise4d", kNoiseProceduralCore4d},
        {"cellnoise4d", kNoiseProceduralCore4d},
        {"modnoise4d", kNoiseProceduralCore4d},
        {"vlnoise4d", kNoiseProceduralCore4d},
        {"dentsnoise", kNoiseProceduralDents},
        {"fbmnoise", kNoiseProceduralFbm},
        {"buyanoise", kNoiseProceduralFbm},
        {"ridgedmultifractalnoise", kNoiseProceduralFbm},
        {"displacedvoronoi3d", kNoiseProceduralFbm},
        {"displacedvoronoi4d", kNoiseProceduralFbm},
        {"cellvoronoi", kNoiseProceduralBoolCore},
        {"noisenoise", kNoiseProceduralBoolCore},
        {"turbulencenoise", kNoiseProceduralBoolCore},
        {"voronoi", kNoiseProceduralVoronoi},
        {"blisteredturbulence", kNoiseProceduralRamp},
        {"wavyturbulence", kNoiseProceduralRamp},
        {"cranalnoise", kNoiseProceduralRamp},
        {"firenoise", kNoiseProceduralRamp},
        {"hamanoise", kNoiseProceduralRamp},
        {"lukanoise", kNoiseProceduralRamp},
        {"nakinoise", kNoiseProceduralRamp},
        {"nutousnoise", kNoiseProceduralRamp},
        {"pezonoise", kNoiseProceduralRamp},
        {"poxonoise", kNoiseProceduralRamp},
        {"semanoise", kNoiseProceduralRamp},
        {"stuplnoise", kNoiseProceduralRamp},
        {"displacedturbulence", kNoiseProceduralRamp},
        {"obernoise", kNoiseProceduralRampExtra},
        {"zadanoise", kNoiseProceduralRampExtra},
        {"electricnoise", kNoiseProceduralRaw},
        {"gaseousnoise", kNoiseProceduralRaw},
    };
    ok(kNoiseFamilySpecCount == 36, "noise family table has 36 entries");
    ok(sizeof(kExpected) / sizeof(kExpected[0]) == kNoiseFamilySpecCount,
       "expected mapping covers every table entry");
    for (const Expected& expected : kExpected) {
      const NoiseFamilySpec* found = nullptr;
      for (const NoiseFamilySpec& spec : kNoiseFamilies)
        if (std::string(spec.name) == expected.name) found = &spec;
      ok(found != nullptr,
         (std::string("noise family table has ") + expected.name).c_str());
      if (!found) continue;
      ok(found->group == expected.group,
         (std::string(expected.name) +
          " has the documented contract group").c_str());
      const bool should_fit = std::string(expected.name) == "value" ||
                              std::string(expected.name) == "boxnoise3d" ||
                              std::string(expected.name) == "cellnoise3d";
      ok(found->fitted == should_fit,
         (std::string(expected.name) +
          " has the documented fitted flag").c_str());
    }

    // Every unfitted family fails by name through the plan, never by silent
    // approximation (plan.md §3/§5).
    for (const NoiseFamilySpec& spec : kNoiseFamilies) {
      if (spec.fitted) continue;
      Scene s = make_material_scene();
      s.get(10)->channel("noiseType") = cstr(spec.name);
      expect_fail(s, "recognized but not fitted yet",
                  "unfitted Procedural family fails loudly");
    }
  }
  {
    Scene s = make_material_scene();
    s.get(10)->channel("noiseType") = cstr("BoxNoise3d");
    s.get(10)->channel("cyclic") = cbool_v(true);
    expect_fail(s, "cyclic: recognized but not implemented",
                "cyclic noise is refused, not ignored");
  }
  {
    // The two fitted families resolve into the plan texture slot.
    Scene s = make_material_scene();
    s.get(10)->channel("noiseType") = cstr("BoxNoise3d");
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "BoxNoise3d plan builds");
    bool box = false;
    for (const auto& m : p.materials)
      if (m.roughness_texture.kind == kTextureNoise &&
          m.roughness_texture.noise_type == kNoiseProceduralCore3d &&
          m.roughness_texture.noise_family == kNoiseFamilyBoxNoise3d)
        box = true;
    ok(box, "BoxNoise3d reaches the plan texture slot with group+family");
    s.get(10)->channel("noiseType") = cstr("CellNoise3d");
    ok(build(s, &p, &err), "CellNoise3d plan builds");
    bool cell = false;
    for (const auto& m : p.materials)
      if (m.roughness_texture.kind == kTextureNoise &&
          m.roughness_texture.noise_type == kNoiseProceduralCore3d &&
          m.roughness_texture.noise_family == kNoiseFamilyCellNoise3d)
        cell = true;
    ok(cell, "CellNoise3d reaches the plan texture slot with group+family");

    // The family is a plain string channel, so it must survive a scene dump.
    const std::string text = s.dump_to_text();
    Scene reloaded;
    std::string rerr;
    ok(reloaded.parse_from_text(text, &rerr), "Procedural family scene round-trips");
    EnginePlan p2;
    ok(build(reloaded, &p2, &rerr), "reloaded Procedural family plan builds");
    bool survived = false;
    for (const auto& m : p2.materials)
      if (m.roughness_texture.kind == kTextureNoise &&
          m.roughness_texture.noise_type == kNoiseProceduralCore3d &&
          m.roughness_texture.noise_family == kNoiseFamilyCellNoise3d)
        survived = true;
    ok(survived, "CellNoise3d survives the scene round-trip");
  }
  {
    Scene s = make_material_scene();
    s.get(10)->channel("octaves") = cint(12);
    expect_fail(s, "octaves: expected 1..8", "noise octave budget is gate-kept");
  }
  {
    Scene s = make_material_scene();
    s.get(10)->channel("gain") = cflt(2.0);
    expect_fail(s, "gain: expected 0..1", "noise gain is gate-kept");
  }
  {
    Scene s = make_material_scene();
    remove_links_to(s, 5, "material");
    s.get(5)->channel("material") = cstr("missing");
    expect_fail(s, "no Material named 'missing'", "unknown material name fails");
  }
  {
    Scene s = make_material_scene();
    remove_links_to(s, 5, "material");
    s.get(5)->channel("materialId") = cint(999);
    expect_fail(s, "no Material, MaterialOverride, or ShaderTreeRoot item with id 999",
                "unknown material id fails");
  }
  {
    Scene s = make_material_scene();
    remove_links_to(s, 5, "material");
    Link bad;
    bad.from = {9, "output"};
    bad.to = {5, "material"};
    s.links.push_back(bad);
    expect_fail(s, "link source must be a Material",
                "non-material assignment fails");
  }
  {
    Scene s = make_material_scene();
    auto& tint = s.add(12, "TexConstant", "tint");
    tint.channel("value") = ccolor({1, 1, 1});
    Link nested;
    nested.from = {12, "output"};
    nested.to = {9, "colorA"};
    s.links.push_back(nested);
    rebuild(s);
    expect_fail(s, "nested texture inputs", "texture parameter link fails");
  }
  {
    Scene s = make_material_scene();
    remove_links_to(s, 5, "material");
    Link bad;
    bad.from = {999, "output"};
    bad.to = {5, "material"};
    s.links.push_back(bad);
    expect_fail(s, "broken link", "broken material link fails");
  }

  // 7 — noise evaluator: deterministic, in range, and seed/scale sensitive.
  {
    PlanTexture t;
    t.kind = kTextureNoise;
    t.color_a = {0, 0, 0};
    t.color_b = {1, 1, 1};
    t.scale = {2.0, 2.0, 2.0};
    const double a = eval_texture_scalar(t, {0.3, 0.4, 0.5});
    const double again = eval_texture_scalar(t, {0.3, 0.4, 0.5});
    const double other = eval_texture_scalar(t, {1.3, 0.4, 0.5});
    ok(a == again, "noise is deterministic at a point");
    ok(a >= 0.0 && a <= 1.0, "noise value is normalized");
    ok(a != other, "noise varies across space");
    t.seed = 99;
    ok(eval_texture_scalar(t, {0.3, 0.4, 0.5}) != a, "noise seed changes the field");

    // Procedural core 3D group (plan.md §3): Box/Cell share the group's
    // octaves/lacunarity/gain/seed slots; the family id selects the kernel.
    PlanTexture box;
    box.kind = kTextureNoise;
    box.noise_type = kNoiseProceduralCore3d;
    box.noise_family = kNoiseFamilyBoxNoise3d;
    box.color_a = {0, 0, 0};
    box.color_b = {1, 1, 1};
    box.scale = {2.0, 2.0, 2.0};
    const double box_a = eval_texture_scalar(box, {0.3, 0.4, 0.5});
    ok(box_a == eval_texture_scalar(box, {0.3, 0.4, 0.5}),
       "box noise is deterministic at a point");
    ok(box_a >= 0.0 && box_a <= 1.0, "box noise is normalized");
    ok(box_a != a, "box and value dispatch to different kernels");
    ok(box_a != eval_texture_scalar(box, {0.45, 0.1, 0.8}),
       "box noise varies inside a lattice cell");

    PlanTexture cell = box;
    cell.noise_type = kNoiseProceduralCore3d;
    cell.noise_family = kNoiseFamilyCellNoise3d;
    cell.scale = {1.0, 1.0, 1.0};
    cell.octaves = 1;  // one cell per point; octaves re-sample at each frequency
    const double cell_a = eval_texture_scalar(cell, {0.3, 0.4, 0.5});
    ok(cell_a == eval_texture_scalar(cell, {0.3, 0.4, 0.5}),
       "cell noise is deterministic at a point");
    ok(cell_a >= 0.0 && cell_a <= 1.0, "cell noise is normalized");
    ok(cell_a != box_a, "cell and box dispatch to different kernels");
    ok(cell_a == eval_texture_scalar(cell, {0.9, 0.9, 0.9}),
       "cell noise is constant inside one integer cell");
    cell.seed = 99;
    ok(eval_texture_scalar(cell, {0.3, 0.4, 0.5}) != cell_a,
       "cell noise seed changes the field");
    box.seed = 99;
    ok(eval_texture_scalar(box, {0.3, 0.4, 0.5}) != box_a,
       "box noise seed changes the field");

    // The Phase 1 carrier is part of texture identity, so the GPU dedupe
    // cannot merge two textures that differ only in family, parameter block,
    // or the cyclic flag.
    PlanTexture carrier;
    carrier.kind = kTextureNoise;
    PlanTexture carrier_b = carrier;
    ok(same_texture(carrier, carrier_b), "identical noise carriers dedupe");
    carrier_b.noise_family = kNoiseFamilyCellNoise3d;
    ok(!same_texture(carrier, carrier_b), "noise family is part of identity");
    carrier_b = carrier;
    carrier_b.noise_params_a.x = 1.5;
    ok(!same_texture(carrier, carrier_b),
       "noise parameter block A is part of identity");
    carrier_b = carrier;
    carrier_b.noise_params_b.w = 2.5;
    ok(!same_texture(carrier, carrier_b),
       "noise parameter block B is part of identity");
    carrier_b = carrier;
    carrier_b.noise_cyclic = true;
    ok(!same_texture(carrier, carrier_b), "cyclic flag is part of identity");

    PlanMaterial m;
    m.roughness = 0.7;
    m.roughness_texture.kind = kTextureChecker;
    m.roughness_texture.color_a = {0.2, 0.2, 0.2};
    m.roughness_texture.color_b = {0.8, 0.8, 0.8};
    m.roughness_texture.scale = {2.0, 2.0, 2.0};
    ok(eval_material_roughness(m, {0.25, 0.25, 0.25}) == 0.2,
       "scalar checker even branch");
    ok(eval_material_roughness(m, {0.75, 0.25, 0.25}) == 0.8,
       "scalar checker odd branch");
    m.roughness_texture.kind = kTextureNone;
    ok(eval_material_roughness(m, {0.75, 0.25, 0.25}) == 0.7,
       "inline scalar is used without a texture");
  }

  // 8 — the showcase scene renders on the CPU reference path.
  {
    RenderOptions opt;
    opt.spp = 2;
    opt.resolution_over = "64x48";
    std::vector<float> img;
    RenderStats st;
    std::string err;
    ok(render_core(make_material_scene(), opt, &img, &st, &err), "material scene renders");
    ok(err.empty(), "material render error empty");
    ok(img.size() == 64u * 48u * 3u, "material render size");
  }

  // 9 — Phase B1a transmission (docs/architecture/08-materials-transmission.md):
  // channel parsing, clamping, honesty, dedupe, and legacy invariance.
  {
    Scene s;
    auto& sphere = s.add(1, "Sphere", "orb");
    sphere.channel("center") = ccolor({0, 0.9, 0});
    sphere.channel("radius") = cflt(0.9);
    sphere.channel("material") = cstr("glass");
    auto& mat = s.add(2, "Material", "glass");
    mat.channel("model") = cstr("Specular");
    mat.channel("ior") = cflt(1.45);
    mat.channel("transmission") = cflt(0.9);
    mat.channel("transmissionColor") = ccolor({0.9, 0.96, 0.98});
    mat.channel("transmissionDepth") = cflt(1.2);
    mat.channel("fakeShadows") = cbool_v(true);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "glass scene builds");
    const PlanMaterial& m = p.materials[p.sphere.material];
    ok(m.model == kMaterialSpecular, "glass model");
    ok(m.ior == 1.45, "ior parsed");
    ok(m.transmission == 0.9, "transmission weight parsed");
    ok(m.transmission_color.x == 0.9 && m.transmission_color.z == 0.98,
       "transmission color parsed");
    ok(m.transmission_depth == 1.2, "transmission depth parsed");
    ok(m.fake_shadows, "fakeShadows parsed");

    // Clamps: ior into [1, 4], transmission into [0, 1], depth >= 0, tint
    // into [0, 1] per channel.
    mat.channel("ior") = cflt(9.0);
    mat.channel("transmission") = cflt(2.0);
    mat.channel("transmissionDepth") = cflt(-1.0);
    mat.channel("transmissionColor") = ccolor({1.5, -0.2, 0.5});
    rebuild(s);
    ok(build(s, &p, &err), "clamped glass scene builds");
    ok(p.materials[p.sphere.material].ior == 4.0, "ior clamped to 4");
    ok(p.materials[p.sphere.material].transmission == 1.0,
       "transmission clamped to 1");
    ok(p.materials[p.sphere.material].transmission_depth == 0.0,
       "negative depth clamped to 0");
    ok(p.materials[p.sphere.material].transmission_color.y == 0.0,
       "tint clamped into [0, 1]");

    // Honesty: links into the new channels fail the plan loudly.
    for (const char* ch : {"ior", "transmission", "transmissionColor",
                           "transmissionDepth", "fakeShadows"}) {
      Scene bad;
      auto& sp = bad.add(1, "Sphere", "orb");
      sp.channel("material") = cstr("glass");
      auto& mt = bad.add(2, "Material", "glass");
      mt.channel("model") = cstr("Specular");
      auto& tex = bad.add(3, "TexConstant", "t");
      tex.channel("value") = cflt(0.5);
      Link l;
      l.from = {3, "output"};
      l.to = {2, ch};
      bad.links.push_back(l);
      rebuild(bad);
      expect_fail(bad, "inline values only",
                  "link into a transmission channel fails");
    }

    // Dedupe respects the new fields.
    {
      Scene dd;
      auto& pa = dd.add(1, "Plane", "a");
      pa.channel("y") = cflt(0.0);
      pa.channel("material") = cstr("glass");
      auto& pb = dd.add(2, "Plane", "b");
      pb.channel("y") = cflt(1.0);
      pb.channel("material") = cstr("glass2");
      auto& m1 = dd.add(3, "Material", "glass");
      m1.channel("model") = cstr("Specular");
      m1.channel("transmission") = cflt(1.0);
      auto& m2 = dd.add(4, "Material", "glass2");
      m2.channel("model") = cstr("Specular");
      m2.channel("transmission") = cflt(1.0);
      rebuild(dd);
      EnginePlan pp;
      std::string err2;
      ok(build(dd, &pp, &err2), "dedupe glass scene builds");
      ok(pp.materials.size() == 1, "identical glass materials dedupe");
      dd.get(4)->channel("ior") = cflt(1.9);
      rebuild(dd);
      EnginePlan pp2;
      ok(build(dd, &pp2, &err2), "differing ior scene builds");
      ok(pp2.materials.size() == 2, "differing ior does not dedupe");
    }

    // Legacy invariance: a Specular material with transmission = 0 renders
    // bit-identically with and without the new channels present.
    {
      Scene legacy = make_material_scene();
      Scene explicit_defaults = make_material_scene();
      Item* m = explicit_defaults.get(7);  // the Metal material item
      m->channel("ior") = cflt(1.5);
      m->channel("transmission") = cflt(0.0);
      m->channel("transmissionColor") = ccolor({1, 1, 1});
      m->channel("transmissionDepth") = cflt(0.0);
      m->channel("fakeShadows") = cbool_v(false);
      RenderOptions opt;
      opt.spp = 3;
      opt.resolution_over = "48x36";
      std::vector<float> a, b;
      RenderStats st;
      std::string err3;
      ok(render_core(legacy, opt, &a, &st, &err3), "legacy render");
      ok(render_core(explicit_defaults, opt, &b, &st, &err3), "defaults render");
      ok(a == b, "transmission=0 is bit-identical to the legacy path");
    }
  }

  // 10 — Phase B1b dispersion (docs/architecture/09): mode parsing, clamps,
  // Cauchy derivation, dedupe, and legacy invariance.
  {
    Scene s;
    auto& sphere = s.add(1, "Sphere", "orb");
    sphere.channel("center") = ccolor({0, 0.9, 0});
    sphere.channel("radius") = cflt(0.9);
    sphere.channel("material") = cstr("glass");
    auto& mat = s.add(2, "Material", "glass");
    mat.channel("model") = cstr("Specular");
    mat.channel("ior") = cflt(1.5);
    mat.channel("transmission") = cflt(1.0);
    mat.channel("dispersionMode") = cstr("Abbe");
    mat.channel("dispersion") = cflt(60.0);
    mat.channel("dispersionScale") = cflt(1.0);
    rebuild(s);
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "dispersive glass scene builds");
    const PlanMaterial& m = p.materials[p.sphere.material];
    ok(m.dispersion_mode == 1, "Abbe mode parsed");
    // Derivation spot-check against architecture/09 §2: n(lambda_d) = n_d
    // exactly and n_F - n_C = (n_d - 1) / V.
    const double ld = 587.56, lf = 486.13, lc = 656.27;
    const double n_d = m.dispersion_a + m.dispersion_b / (ld * ld);
    const double n_f = m.dispersion_a + m.dispersion_b / (lf * lf);
    const double n_c = m.dispersion_a + m.dispersion_b / (lc * lc);
    ok(std::fabs(n_d - 1.5) < 1e-12, "Cauchy fit hits n_d at the d-line");
    ok(std::fabs((n_f - n_c) - (1.5 - 1.0) / 60.0) < 1e-12,
       "Cauchy fit reproduces the Abbe number across F-C");

    // Cauchy mode: the coefficient is B directly; ior keeps its meaning.
    mat.channel("dispersionMode") = cstr("Cauchy");
    mat.channel("dispersion") = cflt(4000.0);
    rebuild(s);
    ok(build(s, &p, &err), "Cauchy-mode scene builds");
    ok(p.materials[p.sphere.material].dispersion_mode == 2, "Cauchy mode parsed");
    ok(p.materials[p.sphere.material].dispersion_b == 4000.0, "Cauchy B stored");
    ok(std::fabs(p.materials[p.sphere.material].dispersion_a +
                 4000.0 / (587.56 * 587.56) - 1.5) < 1e-9,
       "Cauchy A derived from n_d");

    // Clamps: V into [1, 1000], B into [0, 100000], scale into [0, 10].
    mat.channel("dispersionMode") = cstr("Abbe");
    mat.channel("dispersion") = cflt(0.1);
    mat.channel("dispersionScale") = cflt(99.0);
    rebuild(s);
    ok(build(s, &p, &err), "clamped dispersion scene builds");
    ok(p.materials[p.sphere.material].dispersion == 1.0, "Abbe number clamped");
    ok(p.materials[p.sphere.material].dispersion_scale == 10.0,
       "dispersion scale clamped");
    mat.channel("dispersionMode") = cstr("Cauchy");
    mat.channel("dispersion") = cflt(-5.0);
    rebuild(s);
    ok(build(s, &p, &err), "negative Cauchy B clamps");
    ok(p.materials[p.sphere.material].dispersion_b == 0.0,
       "negative Cauchy B clamped to 0");

    // Honesty: unknown mode fails the plan.
    mat.channel("dispersionMode") = cstr("Sellmeier");
    rebuild(s);
    expect_fail(s, "dispersionMode", "unknown dispersion mode fails");

    // Legacy invariance: explicit Off channels render bit-identically to a
    // scene without them.
    Scene with_off = make_material_scene();
    Item* mm = with_off.get(7);
    mm->channel("dispersionMode") = cstr("Off");
    mm->channel("dispersion") = cflt(42.0);
    mm->channel("dispersionScale") = cflt(2.0);
    RenderOptions opt;
    opt.spp = 3;
    opt.resolution_over = "48x36";
    std::vector<float> a, b;
    RenderStats st;
    std::string err3;
    ok(render_core(make_material_scene(), opt, &a, &st, &err3), "dispersion legacy render");
    ok(render_core(with_off, opt, &b, &st, &err3), "dispersion Off render");
    ok(a == b, "dispersionMode=Off is bit-identical to the legacy path");
  }

  // 11 — glass renders and is visibly transmissive (CPU reference).
  {
    Scene s;
    auto& cam = s.add(1, "Camera", "camera");
    cam.channel("position") = ccolor({0, 1.2, 4.0});
    cam.channel("target") = ccolor({0, 0.8, 0});
    auto& sun = s.add(2, "SunLight", "sun");
    sun.channel("direction") = ccolor({-0.4, -1.0, -0.3});
    sun.channel("intensity") = cflt(3.0);
    auto& sphere = s.add(4, "Sphere", "orb");
    sphere.channel("center") = ccolor({0, 0.9, 0});
    sphere.channel("radius") = cflt(0.9);
    sphere.channel("material") = cstr("glass");
    auto& mat = s.add(5, "Material", "glass");
    mat.channel("model") = cstr("Specular");
    mat.channel("ior") = cflt(1.5);
    mat.channel("transmission") = cflt(1.0);
    mat.channel("transmissionColor") = ccolor({0.85, 0.95, 0.98});
    mat.channel("transmissionDepth") = cflt(1.0);
    mat.channel("fakeShadows") = cbool_v(true);
    auto& floor = s.add(6, "Plane", "floor");
    floor.channel("y") = cflt(0.0);
    floor.channel("color") = ccolor({0.5, 0.5, 0.5});
    // OV3 makes the final scheduled bounce gather-only (no NEE, no BSDF
    // sample). A camera ray that refracts into the glass needs three bounces
    // to exit and reach the receiving floor, so this probe opts in explicitly
    // instead of relying on the default maxDepth = 2.
    auto& kernel = s.add(7, "KernelSettings", "kernelSettings");
    kernel.channel("maxDepth") = cint(3);
    rebuild(s);
    RenderOptions opt;
    opt.spp = 64;
    opt.resolution_over = "64x48";
    std::vector<float> img;
    RenderStats st;
    std::string err;
    ok(render_core(s, opt, &img, &st, &err), "glass scene renders");
    ok(err.empty(), "glass render error empty");
    double center_mean = 0;
    for (int y = 20; y <= 27; ++y)
      for (int x = 28; x <= 35; ++x)
        for (int c = 0; c < 3; ++c)
          center_mean += img[(size_t(y) * 64 + x) * 3 + c];
    center_mean /= double(8 * 8 * 3);
    ok(center_mean > 0.02,
       "light reaches the floor through the fake-shadow glass");
  }

  // 12 — Phase B2a diffuse model (docs/architecture/10): parsing, dedupe,
  // bit-identity at roughness = 0, and a visible On-vs-Lambert delta.
  {
    auto make_diffuse_scene = [] {
      Scene s;
      auto& cam = s.add(1, "Camera", "camera");
      cam.channel("position") = ccolor({0, 1.2, 4.0});
      cam.channel("target") = ccolor({0, 0.6, 0});
      auto& sun = s.add(2, "SunLight", "sun");
      sun.channel("direction") = ccolor({-0.4, -1.0, -0.3});
      sun.channel("intensity") = cflt(3.0);
      auto& sphere = s.add(3, "Sphere", "orb");
      sphere.channel("center") = ccolor({0, 0.6, 0});
      sphere.channel("radius") = cflt(0.9);
      sphere.channel("material") = cstr("mat");
      auto& mat = s.add(4, "Material", "mat");
      mat.channel("model") = cstr("Diffuse");
      rebuild(s);
      return s;
    };
    Scene s0 = make_diffuse_scene();
    Scene& s = s0;
    // Add the texture before taking a reference into `items`: Scene::add can
    // reallocate the vector and invalidate an earlier reference.
    auto& tex = s.add(5, "TexConstant", "t");
    tex.channel("value") = cflt(0.5);
    rebuild(s);  // Scene::add reallocated items; refresh the id index
    auto& mat = *s.get(4);

    // Parsing: defaults and both spellings (case-insensitive).
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "Lambert default parses");
    ok(p.materials[p.sphere.material].diffuse_model == 0, "default Lambert");
    mat.channel("diffuseModel") = cstr("OrenNayar");
    rebuild(s);
    ok(build(s, &p, &err), "OrenNayar parses");
    ok(p.materials[p.sphere.material].diffuse_model == 1, "OrenNayar parsed");
    mat.channel("diffuseModel") = cstr("orennayar");
    rebuild(s);
    ok(build(s, &p, &err), "spelling is case-insensitive");
    ok(p.materials[p.sphere.material].diffuse_model == 1, "lowercase parsed");

    // Oren-Nayar's own roughness: absent keeps the legacy glossy fallback, a
    // present value clamps to 0..1, and a negative value means "not authored".
    ok(p.materials[p.sphere.material].diffuse_roughness < 0.0,
       "diffuse roughness defaults to the glossy fallback");
    mat.channel("diffuseRoughness") = cflt(0.4);
    rebuild(s);
    ok(build(s, &p, &err), "diffuseRoughness parses");
    ok(std::fabs(p.materials[p.sphere.material].diffuse_roughness - 0.4) <
           1e-9,
       "diffuseRoughness parsed");
    mat.channel("diffuseRoughness") = cflt(1.7);
    rebuild(s);
    ok(build(s, &p, &err), "diffuseRoughness clamps");
    ok(p.materials[p.sphere.material].diffuse_roughness == 1.0,
       "diffuseRoughness clamps to 1");
    mat.channel("diffuseRoughness") = cflt(-0.5);
    rebuild(s);
    ok(build(s, &p, &err), "negative diffuseRoughness means the legacy path");
    ok(p.materials[p.sphere.material].diffuse_roughness < 0.0,
       "negative diffuseRoughness keeps the fallback");
    mat.channel("diffuseRoughness") = cflt(0.4);
    rebuild(s);

    // Honesty: unknown model and links fail loudly.
    mat.channel("diffuseModel") = cstr("Schlick");
    rebuild(s);
    expect_fail(s, "diffuseModel", "unknown diffuse model fails");
    mat.channel("diffuseModel") = cstr("OrenNayar");
    rebuild(s);
    Link l;
    l.from = {5, "output"};
    l.to = {4, "diffuseModel"};
    s.links.push_back(l);
    rebuild(s);
    expect_fail(s, "inline values only", "link into diffuseModel fails");
    s.links.clear();
    rebuild(s);
    l.to = {4, "diffuseRoughness"};
    s.links.push_back(l);
    rebuild(s);
    expect_fail(s, "inline values only", "link into diffuseRoughness fails");
    s.links.clear();
    rebuild(s);

    // Dedupe respects the model.
    mat.channel("diffuseModel") = cstr("Lambert");
    rebuild(s);
    Scene dd = make_diffuse_scene();
    dd.add(5, "Plane", "floor").channel("material") = cstr("mat2");
    auto& m2 = dd.add(6, "Material", "mat2");
    m2.channel("model") = cstr("Diffuse");
    m2.channel("diffuseModel") = cstr("OrenNayar");
    rebuild(dd);
    // A fresh plan: `build` dedupes against the materials already in it, and
    // the parse checks above left their own variants in `p`.
    EnginePlan dd_plan;
    std::string dd_err;
    ok(build(dd, &dd_plan, &dd_err), "dedupe scene builds");
    ok(dd_plan.materials.size() == 2,
       "diffuse model participates in dedupe");

    // Dedupe respects the separate diffuse roughness too.
    Scene dr = make_diffuse_scene();
    dr.add(5, "Plane", "floor").channel("material") = cstr("mat2");
    auto& dm2 = dr.add(6, "Material", "mat2");
    dm2.channel("model") = cstr("Diffuse");
    dm2.channel("diffuseModel") = cstr("OrenNayar");
    dm2.channel("diffuseRoughness") = cflt(0.7);
    rebuild(dr);
    dr.get(4)->channel("diffuseModel") = cstr("OrenNayar");
    dr.get(4)->channel("diffuseRoughness") = cflt(0.3);
    rebuild(dr);
    EnginePlan dr_plan;
    std::string dr_err;
    ok(build(dr, &dr_plan, &dr_err), "diffuse roughness dedupe scene builds");
    ok(dr_plan.materials.size() == 2,
       "diffuse roughness participates in dedupe");

    // roughness = 0: OrenNayar must render bit-identically to Lambert.
    {
      Scene a = make_diffuse_scene(), b = make_diffuse_scene();
      a.get(4)->channel("roughness") = cflt(0.0);
      a.get(4)->channel("diffuseModel") = cstr("Lambert");
      b.get(4)->channel("roughness") = cflt(0.0);
      b.get(4)->channel("diffuseModel") = cstr("OrenNayar");
      RenderOptions opt;
      opt.spp = 4;
      opt.resolution_over = "64x48";
      std::vector<float> la, ob;
      RenderStats st;
      std::string rerr;
      ok(render_core(a, opt, &la, &st, &rerr), "lambert r0 render");
      ok(render_core(b, opt, &ob, &st, &rerr), "oren-nayar r0 render");
      auto* a1 = a.get(4);
      (void)a1;
      ok(la == ob, "OrenNayar at roughness 0 is bit-identical to Lambert");
      // A visible delta at roughness > 0 (guards a silently ignored model).
      a.get(4)->channel("roughness") = cflt(0.7);
      b.get(4)->channel("roughness") = cflt(0.7);
      std::vector<float> la7, ob7;
      ok(render_core(a, opt, &la7, &st, &rerr), "lambert r0.7 render");
      ok(render_core(b, opt, &ob7, &st, &rerr), "oren-nayar r0.7 render");
      double delta = 0;
      for (size_t i = 0; i < la7.size(); ++i)
        delta += std::fabs(double(la7[i]) - double(ob7[i]));
      ok(delta > 0.001, "OrenNayar at roughness 0.7 differs from Lambert");

      // The authored channel drives sigma on its own: at glossy roughness 0
      // the old fallback would be Lambert, so any delta proves it is read.
      Scene c = make_diffuse_scene(), d = make_diffuse_scene();
      c.get(4)->channel("roughness") = cflt(0.0);
      c.get(4)->channel("diffuseModel") = cstr("Lambert");
      d.get(4)->channel("roughness") = cflt(0.0);
      d.get(4)->channel("diffuseModel") = cstr("OrenNayar");
      d.get(4)->channel("diffuseRoughness") = cflt(0.7);
      std::vector<float> la0, ob0;
      ok(render_core(c, opt, &la0, &st, &rerr),
         "lambert glossy-r0 control render");
      ok(render_core(d, opt, &ob0, &st, &rerr),
         "oren-nayar diffuse-r0.7 render");
      double dr_delta = 0;
      for (size_t i = 0; i < la0.size(); ++i)
        dr_delta += std::fabs(double(la0[i]) - double(ob0[i]));
      ok(dr_delta > 0.001,
         "diffuseRoughness drives Oren-Nayar at glossy roughness 0");

      // The explicit value 0.7 is the same picture as the legacy fallback to
      // a glossy roughness of 0.7, so older scenes render exactly as before.
      Scene e = make_diffuse_scene();
      e.get(4)->channel("roughness") = cflt(0.7);
      e.get(4)->channel("diffuseModel") = cstr("OrenNayar");
      e.get(4)->channel("diffuseRoughness") = cflt(0.7);
      std::vector<float> ob7b;
      ok(render_core(e, opt, &ob7b, &st, &rerr),
         "explicit diffuseRoughness 0.7 render");
      ok(ob7 == ob7b,
         "an absent diffuseRoughness keeps the glossy fallback bit-for-bit");
    }
  }

  // 12b — MaterialX metalness and Specular Tint: parsing, clamps, link
  // refusal, dedupe, and visible CPU deltas (the CPU/Metal parity cases live
  // in gpu_parity.cpp).
  {
    auto make_specular_scene = [] {
      Scene s;
      auto& cam = s.add(1, "Camera", "camera");
      cam.channel("position") = ccolor({0, 1.2, 4.0});
      cam.channel("target") = ccolor({0, 0.6, 0});
      auto& sun = s.add(2, "SunLight", "sun");
      sun.channel("direction") = ccolor({-0.4, -1.0, -0.3});
      sun.channel("intensity") = cflt(3.0);
      auto& sphere = s.add(3, "Sphere", "orb");
      sphere.channel("center") = ccolor({0, 0.6, 0});
      sphere.channel("radius") = cflt(0.9);
      sphere.channel("material") = cstr("mat");
      auto& mat = s.add(4, "Material", "mat");
      mat.channel("model") = cstr("Specular");
      mat.channel("albedo") = ccolor({0.9, 0.7, 0.3});
      mat.channel("roughness") = cflt(0.2);
      mat.channel("specular") = cflt(0.5);
      rebuild(s);
      return s;
    };

    Scene s = make_specular_scene();
    auto& tex = s.add(5, "TexConstant", "t");
    tex.channel("value") = cflt(0.5);
    rebuild(s);
    auto& mat = *s.get(4);

    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "specular defaults parse");
    ok(p.materials[p.sphere.material].metalness == 0.0,
       "metalness defaults to 0");
    ok(p.materials[p.sphere.material].specular_color.x == 1.0 &&
           p.materials[p.sphere.material].specular_color.y == 1.0 &&
           p.materials[p.sphere.material].specular_color.z == 1.0,
       "specularColor defaults to neutral");

    mat.channel("metalness") = cflt(0.4);
    rebuild(s);
    ok(build(s, &p, &err), "metalness parses");
    ok(std::fabs(p.materials[p.sphere.material].metalness - 0.4) < 1e-9,
       "metalness parsed");
    mat.channel("metalness") = cflt(1.7);
    rebuild(s);
    ok(build(s, &p, &err), "metalness above 1 parses");
    ok(p.materials[p.sphere.material].metalness == 1.0,
       "metalness clamps to 1");
    mat.channel("metalness") = cflt(-0.5);
    rebuild(s);
    ok(build(s, &p, &err), "negative metalness parses");
    ok(p.materials[p.sphere.material].metalness == 0.0,
       "metalness clamps to 0");

    mat.channel("metalness") = cflt(0.4);
    mat.channel("specularColor") = ccolor({0.2, 0.5, 0.8});
    rebuild(s);
    ok(build(s, &p, &err), "specularColor parses");
    ok(std::fabs(p.materials[p.sphere.material].specular_color.x - 0.2) <
               1e-9 &&
           std::fabs(p.materials[p.sphere.material].specular_color.y - 0.5) <
               1e-9 &&
           std::fabs(p.materials[p.sphere.material].specular_color.z - 0.8) <
               1e-9,
       "specularColor parsed");
    mat.channel("specularColor") = ccolor({1.4, -0.2, 2.0});
    rebuild(s);
    ok(build(s, &p, &err), "out-of-range specularColor parses");
    ok(p.materials[p.sphere.material].specular_color.x == 1.0 &&
           p.materials[p.sphere.material].specular_color.y == 0.0 &&
           p.materials[p.sphere.material].specular_color.z == 1.0,
       "specularColor clamps each channel to 0..1");

    // Honesty: a texture link is refused like the other inline-only channels.
    mat.channel("specularColor") = ccolor({1, 1, 1});
    mat.channel("metalness") = cflt(0.4);
    rebuild(s);
    Link l;
    l.from = {5, "output"};
    l.to = {4, "metalness"};
    s.links.push_back(l);
    rebuild(s);
    expect_fail(s, "inline values only", "link into metalness fails");
    s.links.clear();
    l.to = {4, "specularColor"};
    s.links.push_back(l);
    rebuild(s);
    expect_fail(s, "inline values only", "link into specularColor fails");
    s.links.clear();
    rebuild(s);

    // Dedupe: two otherwise identical materials that differ only in the blend
    // or the tint stay separate.
    Scene d = make_specular_scene();
    d.add(5, "Plane", "floor").channel("material") = cstr("mat2");
    auto& m2 = d.add(6, "Material", "mat2");
    m2.channel("model") = cstr("Specular");
    m2.channel("albedo") = ccolor({0.9, 0.7, 0.3});
    m2.channel("roughness") = cflt(0.2);
    m2.channel("specular") = cflt(0.5);
    m2.channel("metalness") = cflt(0.6);
    rebuild(d);
    d.get(4)->channel("metalness") = cflt(0.2);
    EnginePlan dp;
    std::string derr;
    ok(build(d, &dp, &derr), "metalness dedupe scene builds");
    ok(dp.materials.size() == 2, "metalness participates in dedupe");

    Scene dt = make_specular_scene();
    dt.add(5, "Plane", "floor").channel("material") = cstr("mat2");
    auto& t2 = dt.add(6, "Material", "mat2");
    t2.channel("model") = cstr("Specular");
    t2.channel("albedo") = ccolor({0.9, 0.7, 0.3});
    t2.channel("roughness") = cflt(0.2);
    t2.channel("specular") = cflt(0.5);
    t2.channel("specularColor") = ccolor({0.4, 0.8, 1.0});
    rebuild(dt);
    EnginePlan dtp;
    std::string dterr;
    ok(build(dt, &dtp, &dterr), "specularColor dedupe scene builds");
    ok(dtp.materials.size() == 2, "specularColor participates in dedupe");

    // Visible deltas: a silently ignored channel must not pass.
    RenderOptions opt;
    opt.spp = 4;
    opt.resolution_over = "64x48";
    RenderStats st;
    std::string rerr;
    auto mean_delta = [](const std::vector<float>& x,
                         const std::vector<float>& y) {
      double d = 0;
      for (size_t i = 0; i < x.size(); ++i)
        d += std::fabs(double(x[i]) - double(y[i]));
      return d / double(x.empty() ? 1 : x.size());
    };
    std::vector<float> dielectric, half_metal, full_metal;
    Scene a = make_specular_scene();
    ok(render_core(a, opt, &dielectric, &st, &rerr), "dielectric render");
    a.get(4)->channel("metalness") = cflt(0.5);
    ok(render_core(a, opt, &half_metal, &st, &rerr), "half-metal render");
    a.get(4)->channel("metalness") = cflt(1.0);
    ok(render_core(a, opt, &full_metal, &st, &rerr), "full-metal render");
    ok(mean_delta(dielectric, half_metal) > 0.002,
       "metalness 0.5 changes the Specular picture");
    ok(mean_delta(half_metal, full_metal) > 0.002,
       "metalness 1.0 changes the half-metal picture");

    Scene tint = make_specular_scene();
    tint.get(4)->channel("specularColor") = ccolor({0.2, 0.5, 1.0});
    std::vector<float> tinted;
    ok(render_core(tint, opt, &tinted, &st, &rerr), "specular-tint render");
    ok(mean_delta(dielectric, tinted) > 0.002,
       "specularColor changes the dielectric picture");
  }

  // 13 — Phase B2b sheen + coat (docs/architecture/11): parsing, clamps,
  // link refusal, dedupe, default identity, and visible render deltas.
  {
    auto make_layer_scene = [] {
      Scene s;
      auto& cam = s.add(1, "Camera", "camera");
      cam.channel("position") = ccolor({0, 1.2, 4.0});
      cam.channel("target") = ccolor({0, 0.6, 0});
      auto& sun = s.add(2, "SunLight", "sun");
      sun.channel("direction") = ccolor({-0.4, -1.0, -0.3});
      sun.channel("intensity") = cflt(3.0);
      auto& sphere = s.add(3, "Sphere", "orb");
      sphere.channel("center") = ccolor({0, 0.6, 0});
      sphere.channel("radius") = cflt(0.9);
      sphere.channel("material") = cstr("mat");
      auto& mat = s.add(4, "Material", "mat");
      mat.channel("model") = cstr("Diffuse");
      mat.channel("albedo") = ccolor({0.6, 0.6, 0.6});
      mat.channel("roughness") = cflt(0.7);
      rebuild(s);
      return s;
    };

    Scene s = make_layer_scene();
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "layer defaults parse");
    {
      const PlanMaterial& m = p.materials[p.sphere.material];
      ok(m.sheen == 0.0 && m.coat == 0.0, "sheen/coat default off");
      ok(m.sheen_color.x == 1.0 && m.sheen_roughness == 0.5, "sheen defaults");
      ok(m.coat_roughness == 0.1 && m.coat_ior == 1.5 &&
             m.coat_darkening == 0.0,
         "coat defaults");
    }

    auto& mat = *s.get(4);
    mat.channel("sheen") = cflt(0.6);
    mat.channel("sheenColor") = ccolor({0.9, 0.4, 0.2});
    mat.channel("sheenRoughness") = cflt(0.25);
    mat.channel("coat") = cflt(0.7);
    mat.channel("coatRoughness") = cflt(0.2);
    mat.channel("coatIor") = cflt(1.8);
    mat.channel("coatDarkening") = cflt(0.4);
    rebuild(s);
    ok(build(s, &p, &err), "layer channels parse");
    {
      const PlanMaterial& m = p.materials[p.sphere.material];
      ok(m.sheen == 0.6 && m.sheen_color.y == 0.4 &&
             m.sheen_roughness == 0.25,
         "sheen parsed");
      ok(m.coat == 0.7 && m.coat_roughness == 0.2 && m.coat_ior == 1.8 &&
             m.coat_darkening == 0.4,
         "coat parsed");
    }

    // Clamps: weights/roughness/darkening into [0, 1], IOR into [1, 4].
    mat.channel("sheen") = cflt(2.0);
    mat.channel("sheenColor") = ccolor({1.5, -0.2, 0.5});
    mat.channel("sheenRoughness") = cflt(-1.0);
    mat.channel("coat") = cflt(-3.0);
    mat.channel("coatRoughness") = cflt(2.0);
    mat.channel("coatIor") = cflt(9.0);
    mat.channel("coatDarkening") = cflt(2.0);
    rebuild(s);
    ok(build(s, &p, &err), "layer clamps parse");
    {
      const PlanMaterial& m = p.materials[p.sphere.material];
      ok(m.sheen == 1.0 && m.sheen_color.x == 1.0 &&
             m.sheen_color.y == 0.0 && m.sheen_roughness == 0.0,
         "sheen clamped");
      ok(m.coat == 0.0 && m.coat_roughness == 1.0 && m.coat_ior == 4.0 &&
             m.coat_darkening == 1.0,
         "coat clamped");
    }

    // Honesty: links into any layer channel fail loudly.
    for (const char* ch : {"sheen", "sheenColor", "sheenRoughness", "coat",
                           "coatRoughness", "coatIor", "coatDarkening"}) {
      Scene bad = make_layer_scene();
      auto& tex = bad.add(5, "TexConstant", "t");
      tex.channel("value") = cflt(0.5);
      Link l;
      l.from = {5, "output"};
      l.to = {4, ch};
      bad.links.push_back(l);
      rebuild(bad);
      expect_fail(bad, "inline values only",
                  "link into a sheen/coat channel fails");
    }

    // Dedupe respects the layer values.
    {
      Scene dd = make_layer_scene();
      dd.add(7, "Plane", "floor2").channel("material") = cstr("mat2");
      auto& m2 = dd.add(8, "Material", "mat2");
      m2.channel("model") = cstr("Diffuse");
      m2.channel("albedo") = ccolor({0.6, 0.6, 0.6});
      m2.channel("roughness") = cflt(0.7);
      m2.channel("sheen") = cflt(1.0);
      rebuild(dd);
      EnginePlan dp;
      ok(build(dd, &dp, &err), "layer dedupe scene builds");
      ok(dp.materials.size() == 2, "sheen participates in dedupe");
    }

    // Default identity + visible deltas.
    {
      Scene a = make_layer_scene(), b = make_layer_scene();
      b.get(4)->channel("sheen") = cflt(0.0);
      b.get(4)->channel("coat") = cflt(0.0);
      b.get(4)->channel("coatDarkening") = cflt(1.0);  // inert while coat = 0
      RenderOptions opt;
      opt.spp = 4;
      opt.resolution_over = "64x48";
      std::vector<float> ia, ib;
      RenderStats st;
      std::string rerr;
      ok(render_core(a, opt, &ia, &st, &rerr), "plain layer render");
      ok(render_core(b, opt, &ib, &st, &rerr), "zero layer render");
      ok(ia == ib, "sheen/coat defaults are bit-identical");

      auto delta_from_plain = [&](const std::vector<float>& img) {
        double d = 0;
        for (size_t i = 0; i < ia.size(); ++i)
          d += std::fabs(double(ia[i]) - double(img[i]));
        return d;
      };

      b.get(4)->channel("sheen") = cflt(1.0);
      b.get(4)->channel("sheenColor") = ccolor({0.9, 0.5, 0.2});
      b.get(4)->channel("coatDarkening") = cflt(0.0);
      std::vector<float> is;
      ok(render_core(b, opt, &is, &st, &rerr), "sheen render");
      ok(delta_from_plain(is) > 0.001, "sheen changes the render");

      b.get(4)->channel("sheen") = cflt(0.0);
      b.get(4)->channel("coat") = cflt(1.0);
      b.get(4)->channel("coatRoughness") = cflt(0.15);
      b.get(4)->channel("coatIor") = cflt(1.5);
      b.get(4)->channel("coatDarkening") = cflt(0.0);
      std::vector<float> ic;
      ok(render_core(b, opt, &ic, &st, &rerr), "coat render");
      ok(delta_from_plain(ic) > 0.001, "coat changes the render");

      b.get(4)->channel("coatDarkening") = cflt(1.0);
      std::vector<float> id;
      ok(render_core(b, opt, &id, &st, &rerr), "coat darkening render");
      double light = 0, dark = 0;
      for (size_t i = 0; i < ic.size(); ++i) {
        light += ic[i];
        dark += id[i];
      }
      ok(dark < light, "coatDarkening attenuates the base layer");
    }
  }

  // 14 — Phase H displacement / scratches / round edges
  // (docs/architecture/12): auxiliary-node resolution, the scratch field's
  // black-elsewhere output, the plan-time bake, and loud rejection of the
  // modes tetopath does not implement.
  {
    auto make_h_scene = [] {
      Scene s;
      auto& cam = s.add(1, "Camera", "camera");
      cam.channel("position") = ccolor({0.0, 1.6, 8.0});
      cam.channel("target") = ccolor({0.0, 1.4, 0.0});
      cam.channel("fov") = cflt(39.0);
      auto& sun = s.add(2, "SunLight", "sun");
      sun.channel("direction") = ccolor({-0.4, -1.0, -0.5});
      sun.channel("intensity") = cflt(2.4);
      auto& sky = s.add(3, "SkyLight", "sky");
      sky.channel("skyColor") = ccolor({0.25, 0.35, 0.55});
      sky.channel("intensity") = cflt(0.6);

      auto& mesh = s.add(4, "MeshRef", "teapot");
      mesh.channel("meshFile") = cstr("tests/utah_teapot.obj");
      mesh.channel("material") = cstr("hmat");
      mesh.channel("smoothShading") = cbool_v(true);

      auto& mat = s.add(5, "Material", "hmat");
      mat.channel("model") = cstr("Specular");
      mat.channel("albedo") = ccolor({0.72, 0.68, 0.6});
      mat.channel("roughness") = cflt(0.4);

      auto& scratch = s.add(6, "TexScratches", "scratch");
      scratch.channel("layers") = cint(5);
      scratch.channel("curvature") = cflt(0.2);
      scratch.channel("patternRotation") = cflt(45.0);
      scratch.channel("seed") = cint(7);

      auto& rgb = s.add(7, "TexConstant", "scratchColor");
      rgb.channel("value") = ccolor({1.0, 0.85, 0.6});
      auto& freq = s.add(8, "FloatValue", "freq");
      freq.channel("value") = cflt(0.8);
      auto& steps = s.add(9, "FloatValue", "steps");
      steps.channel("value") = cflt(0.3);
      auto& xf = s.add(10, "TransformValue", "xf");
      xf.channel("scale") = ccolor({2.0, 2.0, 2.0});
      xf.channel("translation") = ccolor({0.1, 0.2, 0.0});
      xf.channel("rotation") = ccolor({0.0, 0.0, 0.0});
      xf.channel("order") = cstr("YXZ");  // identity rotation may use any order
      auto& uvw = s.add(11, "UvwProj", "uvw");
      uvw.channel("uvSet") = cint(1);

      auto& disp = s.add(12, "Displacement", "disp");
      disp.channel("amount") = cflt(0.05);
      disp.channel("zero") = cflt(0.5);
      disp.channel("direction") = cstr("FollowVertexNormals");
      // D2/D3/D8 sampling fields: UV-set identity, LOD/filter, system, and
      // the high-quality edge clamp. None of these change the triangle count.
      disp.channel("uvSet") = cint(1);
      disp.channel("lod") = cint(4096);
      disp.channel("filter") = cstr("Gaussian");
      disp.channel("filterRadius") = cflt(12.0);
      disp.channel("system") = cstr("High");
      disp.channel("mapType") = cstr("Height");
      disp.channel("clamp") = cbool_v(false);

      auto& rounds = s.add(13, "RoundEdges", "rounds");
      rounds.channel("radius") = cflt(0.05);
      rounds.channel("roundness") = cflt(1.0);
      rounds.channel("mode") = cstr("Shading");

      Link l;
      l.from = {7, "output"};
      l.to = {6, "texture"};
      s.links.push_back(l);
      l.from = {8, "output"};
      l.to = {6, "frequency"};
      s.links.push_back(l);
      l.from = {9, "output"};
      l.to = {6, "steps"};
      s.links.push_back(l);
      l.from = {10, "output"};
      l.to = {6, "transform"};
      s.links.push_back(l);
      l.from = {11, "output"};
      l.to = {6, "projection"};
      s.links.push_back(l);
      l.from = {6, "output"};
      l.to = {12, "texture"};
      s.links.push_back(l);
      l.from = {12, "output"};
      l.to = {5, "displacement"};
      s.links.push_back(l);
      l.from = {13, "output"};
      l.to = {5, "roundEdges"};
      s.links.push_back(l);
      rebuild(s);
      return s;
    };

    Scene s = make_h_scene();
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "Phase H scene builds");
    ok(p.meshes.size() == 1, "Phase H mesh loads");
    const PlanMaterial& m = p.materials[p.meshes[0].material];
    ok(m.displacement_amount == 0.05 && m.displacement_zero == 0.5,
       "Displacement amount/zero resolve");
    ok(m.displacement_texture.kind == kTextureScratches,
       "Displacement texture is TexScratches");
    ok(m.displacement_texture.color_a.x == 1.0 &&
           m.displacement_texture.color_a.y == 0.85,
       "scratch color resolves through the constant texture");
    ok(m.displacement_texture.scratches_layers == 5 &&
           m.displacement_texture.scratches_curvature == 0.2,
       "scratch layer count/curl resolve");
    ok(std::fabs(m.displacement_texture.scratches_frequency - 0.8) < 1e-12 &&
           std::fabs(m.displacement_texture.scratches_steps - 0.3) < 1e-12,
       "scratch frequency/steps resolve from FloatValue links");
    ok(std::fabs(m.displacement_texture.scratches_rotation -
                 45.0 * 3.14159265358979323846 / 180.0) < 1e-12,
       "scratch rotation resolves in radians");
    ok(m.displacement_texture.scale.x == 2.0 &&
           std::fabs(m.displacement_texture.offset.x - 0.1) < 1e-12,
       "TransformValue scale/translation resolve");
    ok(m.displacement_texture.projection == kProjectionUV,
       "UvwProj selects UV projection");
    ok(m.displacement_texture.uv_set == 1 && m.displacement_uv_set == 1,
       "the displacement chain carries UV set 1");
    ok(m.displacement_lod == 4096 &&
           m.displacement_filter == kDisplacementFilterGaussian &&
           m.displacement_filter_radius == 12.0,
       "displacement LOD/filter resolve as sampling fields");
    ok(m.displacement_system == kDisplacementSystemHigh &&
           m.displacement_map_type == kDisplacementMapHeight &&
           !m.displacement_clamp,
       "displacement system/map type/clamp resolve");
    ok(p.meshes[0].displacement_lod == 4096 &&
           p.meshes[0].displacement_filter == kDisplacementFilterGaussian &&
           p.meshes[0].displacement_filter_radius == 12.0 &&
           p.meshes[0].displacement_uv_set == 1,
       "PlanMesh reports the resolved sampling fields");
    {
      // D3 gate: LOD is sampling. A lower source map resolution must change
      // neither the baked triangle count nor the subdivision level.
      Scene low = make_h_scene();
      low.get(12)->channel("lod") = cint(256);
      EnginePlan p_low;
      std::string low_err;
      ok(build(low, &p_low, &low_err) && p_low.meshes.size() == 1,
         "a lower displacement LOD still builds");
      ok(p_low.meshes[0].mesh->tris.size() == p.meshes[0].mesh->tris.size() &&
             p_low.meshes[0].displacement_levels ==
                 p.meshes[0].displacement_levels &&
             p_low.meshes[0].displacement_lod == 256,
         "LOD is sampling: it changes neither triangle count nor subdivision level");
    }
    ok(m.round_edges == 0.05 && m.round_edges_roundness == 1.0,
       "RoundEdges radius/roundness resolve");
    {
      // Roundness picks the profile independently of the radius: 0 is the
      // chamfer, 1 the full round, and an authored value is clamped to 0..1.
      Scene r = make_h_scene();
      r.get(13)->channel("roundness") = cflt(0.4);
      rebuild(r);
      EnginePlan rp;
      std::string rperr;
      ok(build(r, &rp, &rperr), "RoundEdges roundness parses");
      const PlanMaterial& rm = rp.materials[rp.meshes[0].material];
      ok(rm.round_edges == 0.05 && std::fabs(rm.round_edges_roundness - 0.4) <
                                       1e-9,
         "RoundEdges roundness resolves");
      r.get(13)->channel("roundness") = cflt(1.7);
      rebuild(r);
      EnginePlan rp_clamped;
      std::string clamped_err;
      ok(build(r, &rp_clamped, &clamped_err), "out-of-range roundness parses");
      ok(rp_clamped.materials[rp_clamped.meshes[0].material]
                 .round_edges_roundness == 1.0,
         "roundness clamps to 1");
    }

    // The field is scratch color over black and deterministic.
    int lit = 0, black = 0;
    bool ramped = true;
    for (int iy = 0; iy < 64; ++iy) {
      for (int ix = 0; ix < 64; ++ix) {
        const Vec3 c = eval_texture_color(
            m.displacement_texture, {},
            Vec2{0.013 * ix, 0.011 * iy}, nullptr);
        if (c.x > 1e-6) ++lit;
        if (c.x == 0.0 && c.y == 0.0 && c.z == 0.0) ++black;
        if (c.x > 1.0 + 1e-6 || c.y < -1e-6 ||
            std::fabs(c.y - 0.85 * c.x) > 1e-6)
          ramped = false;
      }
    }
    ok(lit > 0 && black > 0, "scratches are nonzero grooves on black");
    ok(ramped, "scratches stay on the scratch-color ramp");
    const Vec3 scratch_a =
        eval_texture_color(m.displacement_texture, {}, Vec2{0.31, 0.47}, nullptr);
    const Vec3 scratch_b =
        eval_texture_color(m.displacement_texture, {}, Vec2{0.31, 0.47}, nullptr);
    ok(scratch_a.x == scratch_b.x && scratch_a.y == scratch_b.y &&
           scratch_a.z == scratch_b.z,
       "scratches are deterministic");

    // The plan bakes the displaced surface: same mesh without the displacement
    // link must differ.
    {
      Scene plain = make_h_scene();
      for (size_t i = 0; i < plain.links.size();) {
        if (plain.links[i].to.id == 5 && plain.links[i].to.ch == "displacement")
          plain.links.erase(plain.links.begin() + long(i));
        else
          ++i;
      }
      rebuild(plain);
      EnginePlan pp;
      std::string perr;
      ok(build(plain, &pp, &perr), "undisplaced control builds");
      ok(pp.meshes.size() == 1 &&
             pp.meshes[0].mesh->tris.size() == p.meshes[0].mesh->tris.size(),
         "displacement keeps the triangle count");
      double moved = 0.0;
      for (size_t i = 0; i < p.meshes[0].mesh->tris.size(); ++i)
        moved += (p.meshes[0].mesh->tris[i].v0 -
                  pp.meshes[0].mesh->tris[i].v0)
                     .len();
      ok(moved > 1e-4, "displacement moves the baked vertices");
    }

    // Image displacement: a TexImage height linked straight into
    // `displacement` resolves, its image loads into the plan table before
    // the bake, and the baked vertices move like a procedural height's.
    {
      const char* height_path = "tests/displacement_height_tmp.ppm";
      unsigned char white[4 * 4 * 3];
      for (auto& byte : white) byte = 255;
      std::string write_err;
      ok(write_ppm(height_path, 4, 4, white, &write_err),
         "image displacement heightmap writes");
      Scene img = make_h_scene();
      remove_links_to(img, 5, "displacement");
      auto& tex = img.add(14, "TexImage", "height");
      tex.channel("file") = cstr(height_path);
      tex.channel("wrap") = cstr("Repeat");
      tex.channel("colorSpace") = cstr("Linear");
      tex.channel("projection") = cstr("UV");
      Link il;
      il.from = {14, "output"};
      il.to = {5, "displacement"};
      img.links.push_back(il);
      img.get(5)->channel("displacementAmount") = cflt(0.05);
      img.get(5)->channel("displacementZero") = cflt(0.5);
      rebuild(img);
      EnginePlan ip;
      std::string ierr;
      ok(build(img, &ip, &ierr), "image displacement builds");
      ok(ip.meshes.size() == 1, "image displacement mesh loads");
      const PlanMaterial& im = ip.materials[ip.meshes[0].material];
      ok(im.displacement_texture.kind == kTextureImage,
         "displacement texture is TexImage");
      ok(im.displacement_texture.image >= 0 &&
             im.displacement_texture.image < int(ip.images.size()),
         "the displacement image is in the plan table");
      ok(ip.images[im.displacement_texture.image].path == height_path,
         "the plan image records its authored path");
      // Undisplaced control: the same scene with no displacement link.
      Scene plain = make_h_scene();
      remove_links_to(plain, 5, "displacement");
      rebuild(plain);
      EnginePlan pp;
      std::string perr;
      ok(build(plain, &pp, &perr), "undisplaced control builds again");
      ok(ip.meshes[0].mesh->tris.size() == pp.meshes[0].mesh->tris.size(),
         "image displacement keeps the triangle count");
      double moved = 0.0;
      for (size_t i = 0; i < ip.meshes[0].mesh->tris.size(); ++i)
        moved += (ip.meshes[0].mesh->tris[i].v0 -
                  pp.meshes[0].mesh->tris[i].v0)
                     .len();
      // Height 1.0, zero 0.5, amount 0.05: every vertex moves 0.025 m.
      ok(moved > 1e-4, "image displacement moves the baked vertices");
      std::remove(height_path);
    }

    // Seam regression: the bake samples each corner with its own UV and
    // averages the heights. Sampling the averaged UV instead would pick a
    // point that exists on neither side of the seam.
    {
      Tri a;
      a.v0 = {0, 0, 0};
      a.v1 = {0, 1, 0};
      a.v2 = {1, 0, 0};
      a.n = {0, 0, 1};
      a.sn0 = a.sn1 = a.sn2 = a.n;
      // Position (0,0,0) is UV (0.1, 0.1) here and (1.1, 0.1) in `b`.
      a.uv0 = {0.1, 0.1};
      a.uv1 = {0.1, 0.2};
      a.uv2 = {0.2, 0.1};
      Tri b = a;
      b.v0 = {0, 1, 0};
      b.v1 = {0, 0, 0};
      b.v2 = {1, 1, 0};
      b.uv0 = {1.1, 0.9};
      // (1.1, 0.1) is one checker cell over from (0.1, 0.1): the two corners
      // carry different heights, so averaging the UVs would give a third one.
      b.uv1 = {1.1, 0.1};
      b.uv2 = {1.1, 0.9};

      PlanTexture checker;
      checker.kind = kTextureChecker;
      checker.color_a = {1, 1, 1};
      checker.color_b = {0, 0, 0};
      checker.projection = kProjectionUV;

      Mesh seam;
      seam.tris = {a, b};
      const Vec3 shared{0, 0, 0};
      const double h_a =
          eval_texture_scalar(checker, shared, a.uv0, nullptr);
      const double h_b =
          eval_texture_scalar(checker, shared, b.uv1, nullptr);
      displace_mesh(&seam, checker, 1.0, 0.0,
                    kDisplacementVertexNormal, nullptr);
      const Vec3 want = shared + Vec3{0, 0, (h_a + h_b) * 0.5};
      ok((seam.tris[0].v0 - want).len() < 1e-12 &&
             (seam.tris[1].v1 - want).len() < 1e-12,
         "seam corners average their own heights, not their averaged UV");

      // D3 — a Gaussian filter reconstructs the height field with a UV-space
      // tap pattern. It must change the sampled heights without changing the
      // triangle count.
      PlanTexture stripes;
      stripes.kind = kTextureChecker;
      stripes.color_a = {1, 1, 1};
      stripes.color_b = {0, 0, 0};
      stripes.scale = {8, 8, 8};
      stripes.projection = kProjectionUV;
      Mesh unfiltered = adaptive_cube();
      Mesh filtered = adaptive_cube();
      DisplacementSampling sampling;
      sampling.lod = 4096;
      sampling.filter = kDisplacementFilterGaussian;
      // 256 px at 4096 is half of the checker's UV period.
      sampling.filter_radius = 256.0;
      displace_mesh(&unfiltered, stripes, 0.1, 0.0,
                    kDisplacementVertexNormal, nullptr);
      displace_mesh(&filtered, stripes, 0.1, 0.0,
                    kDisplacementVertexNormal, nullptr, nullptr, nullptr,
                    &sampling);
      bool filter_moved = false;
      for (size_t i = 0; i < filtered.tris.size(); ++i) {
        if ((filtered.tris[i].v0 - unfiltered.tris[i].v0).len() > 1e-9)
          filter_moved = true;
      }
      ok(filter_moved && filtered.tris.size() == unfiltered.tris.size(),
         "Gaussian sampling smooths heights without changing the triangle count");
    }

    // Adaptive displacement tessellation (docs/architecture/12 §1): only the
    // edges whose displaced midpoint deviates from the displaced endpoints
    // split. The split is global, so a closed surface stays watertight, has no
    // T-junctions, and every child keeps the parent winding.
    {
      PlanTexture noise;
      noise.kind = kTextureNoise;
      noise.color_a = {0, 0, 0};
      noise.color_b = {1, 1, 1};
      noise.scale = {3, 3, 3};
      noise.octaves = 3;
      noise.seed = 4;

      DisplacementTessellation tess;
      tess.max_depth = 3;
      tess.tolerance = 1e-5;
      tess.triangle_budget = 200000;

      Mesh cube = adaptive_cube();
      DisplacementStats stats;
      displace_mesh(&cube, noise, 0.1, 0.0, kDisplacementVertexNormal,
                    nullptr, &tess, &stats);
      ok(stats.triangles_before == 12 &&
             stats.triangles_after == cube.tris.size() &&
             stats.triangles_after > stats.triangles_before,
         "adaptive tessellation splits the displaced surface");
      ok(stats.levels == 3 && stats.depth_limited && !stats.budget_limited,
         "adaptive tessellation reports the depth ceiling");

      // Edge incidence: a closed cube must stay two-manifold after splitting.
      using Key = std::tuple<double, double, double>;
      auto key = [](const Vec3& p) {
        return std::make_tuple(p.x, p.y, p.z);
      };
      std::map<std::pair<Key, Key>, int> edges;
      std::set<Key> verts;
      for (const Tri& t : cube.tris) {
        const Vec3 v[3] = {t.v0, t.v1, t.v2};
        for (int i = 0; i < 3; ++i) {
          verts.insert(key(v[i]));
          Key a = key(v[i]);
          Key b = key(v[(i + 1) % 3]);
          if (b < a) std::swap(a, b);
          ++edges[{a, b}];
        }
      }
      bool closed = true;
      for (const auto& e : edges) closed = closed && e.second == 2;
      ok(closed, "adaptive split keeps the closed surface watertight");

      // A vertex strictly inside another triangle's edge would be a T-junction.
      int tjunctions = 0;
      for (const auto& e : edges) {
        const Key& ka = e.first.first;
        const Key& kb = e.first.second;
        const Vec3 a{std::get<0>(ka), std::get<1>(ka), std::get<2>(ka)};
        const Vec3 b{std::get<0>(kb), std::get<1>(kb), std::get<2>(kb)};
        const Vec3 ab = b - a;
        const double len2 = ab.dot(ab);
        for (const Key& k : verts) {
          if (k == ka || k == kb) continue;
          const Vec3 p{std::get<0>(k), std::get<1>(k), std::get<2>(k)};
          const double u = (p - a).dot(ab) / len2;
          if (u <= 1e-9 || u >= 1.0 - 1e-9) continue;
          if ((p - (a + ab * u)).len() < 1e-9) ++tjunctions;
        }
      }
      ok(tjunctions == 0, "adaptive split introduces no T-junctions");

      bool outward = true;
      for (const Tri& t : cube.tris) {
        const Vec3 center = (t.v0 + t.v1 + t.v2) * (1.0 / 3.0);
        outward = outward &&
                  t.n.dot(center - Vec3{0.5, 0.5, 0.5}) > 0.0;
      }
      ok(outward, "adaptive split preserves the parent winding");

      // A pass that would cross the budget is skipped whole; no partial split.
      Mesh capped = adaptive_cube();
      tess.triangle_budget = 12;
      DisplacementStats capped_stats;
      displace_mesh(&capped, noise, 0.1, 0.0, kDisplacementVertexNormal,
                    nullptr, &tess, &capped_stats);
      ok(capped_stats.budget_limited && capped_stats.levels == 0 &&
             capped_stats.triangles_after == 12 && capped.tris.size() == 12,
         "triangle budget skips the whole refinement pass");

      // Tolerance 0 disables the pass even when a depth is supplied.
      Mesh unchanged = adaptive_cube();
      tess.tolerance = 0.0;
      tess.triangle_budget = 0;
      DisplacementStats unchanged_stats;
      displace_mesh(&unchanged, noise, 0.1, 0.0, kDisplacementVertexNormal,
                    nullptr, &tess, &unchanged_stats);
      ok(unchanged_stats.levels == 0 && unchanged.tris.size() == 12,
         "a zero tolerance keeps the authored tessellation");
    }

    // Plan integration: renderSubdivision on a *displaced* MeshRef spends the
    // remaining kernel ceiling on adaptive passes, while an undisplaced mesh
    // still refines uniformly.
    {
      write_text("build/adaptive_grid.obj",
                 "v 0 0 0\nv 1 0 0\nv 2 0 0\n"
                 "v 0 1 0\nv 1 1 0\nv 2 1 0\n"
                 "f 1 2 5 4\nf 2 3 6 5\n");
      Scene a;
      auto& acam = a.add(1, "Camera", "camera");
      acam.channel("position") = ccolor({0.0, 1.5, 4.0});
      auto& asun = a.add(2, "SunLight", "sun");
      asun.channel("direction") = ccolor({0.0, -1.0, 0.0});
      auto& asky = a.add(3, "SkyLight", "sky");
      asky.channel("intensity") = cflt(0.5);
      auto& akernel = a.add(4, "KernelSettings", "kernel");
      akernel.channel("maxSubdivisionLevel") = cint(3);
      auto& amesh = a.add(5, "MeshRef", "grid");
      amesh.channel("meshFile") = cstr("build/adaptive_grid.obj");
      amesh.channel("material") = cstr("dmat");
      amesh.channel("renderSubdivision") = cbool_v(true);
      auto& amat = a.add(6, "Material", "dmat");
      amat.channel("displacementAmount") = cflt(0.05);
      amat.channel("displacementZero") = cflt(0.5);
      auto& ache = a.add(7, "TexChecker", "checker");
      ache.channel("scale") = ccolor({3.0, 3.0, 3.0});
      ache.channel("colorA") = ccolor({1.0, 1.0, 1.0});
      ache.channel("colorB") = ccolor({0.0, 0.0, 0.0});
      Link al;
      al.from = {7, "output"};
      al.to = {6, "displacement"};
      a.links.push_back(al);
      rebuild(a);

      EnginePlan ap;
      std::string aerr;
      ok(build(a, &ap, &aerr), "adaptive renderSubdivision plan builds");
      ok(ap.meshes.size() == 1 &&
             ap.meshes[0].displacement_triangles_before == 4,
         "the authored cage stays the base tessellation");
      ok(ap.meshes[0].displacement_triangles_after > 4 &&
             ap.meshes[0].displacement_levels > 0,
         "the render-time ceiling is spent on adaptive displacement splits");
      ok(ap.meshes[0].mesh->tris.size() ==
             ap.meshes[0].displacement_triangles_after,
         "plan stats match the baked mesh");

      Scene plain = a;
      rebuild(plain);  // the copied index still points at the original items
      plain.get(5)->channel("renderSubdivision") = cbool_v(false);
      EnginePlan pp;
      std::string perr;
      ok(build(plain, &pp, &perr) && pp.meshes.size() == 1 &&
             pp.meshes[0].displacement_triangles_after == 4 &&
             pp.meshes[0].displacement_levels == 0,
         "without renderSubdivision the bake keeps the authored tessellation");
    }

    // Honesty: the modes tetopath does not implement are loud plan errors.
    {
      Scene bad = make_h_scene();
      bad.get(13)->channel("mode") = cstr("Accurate");
      rebuild(bad);
      expect_fail(bad, "shading-only rounding",
                  "Accurate round-edges mode is rejected");
    }
    {
      Scene bad = make_h_scene();
      bad.get(11)->channel("uvSet") = cint(2);
      rebuild(bad);
      expect_fail(bad, "UV set 2", "a second UV set is rejected");
    }
    {
      // D2 — the displacement node itself names the UV set too.
      Scene bad = make_h_scene();
      bad.get(12)->channel("uvSet") = cint(2);
      rebuild(bad);
      expect_fail(bad, "UV set 2",
                  "a second UV set on the displacement node is rejected");
    }
    {
      // D5 — two chains into one displacement input are ambiguous.
      Scene bad = make_h_scene();
      Link extra;
      extra.from = {7, "output"};
      extra.to = {5, "displacement"};
      bad.links.push_back(extra);
      rebuild(bad);
      expect_fail(bad, "more than one link",
                  "duplicate displacement links are rejected");
    }
    {
      // D3 — LOD is a closed enum, not a free integer.
      Scene bad = make_h_scene();
      bad.get(12)->channel("lod") = cint(3000);
      rebuild(bad);
      expect_fail(bad, "expected 256", "an unknown displacement LOD is rejected");
    }
    {
      // D3 — filter names are a closed enum too.
      Scene bad = make_h_scene();
      bad.get(12)->channel("filter") = cstr("Box");
      rebuild(bad);
      expect_fail(bad, "None or Gaussian",
                  "an unknown displacement filter is rejected");
    }
    {
      // D8 — the legacy image-only system is not silently treated as High.
      Scene bad = make_h_scene();
      bad.get(12)->channel("system") = cstr("Normal");
      rebuild(bad);
      expect_fail(bad, "legacy image-only",
                  "the legacy displacement system is rejected");
    }
    {
      // L8 — vector maps need a tangent basis and are refused.
      Scene bad = make_h_scene();
      bad.get(12)->channel("mapType") = cstr("Vector");
      rebuild(bad);
      expect_fail(bad, "vector displacement maps",
                  "vector displacement maps are rejected");
    }
    // Direction is a real plan channel now: all three source spellings resolve
    // and are carried into the bake; an unknown one stays a loud error.
    {
      ok(m.displacement_direction == kDisplacementVertexNormal,
         "vertex-normal displacement is the default");
      for (const char* dir : {"FollowGeometricNormal", "FollowSmoothedNormal"}) {
        Scene directed = make_h_scene();
        directed.get(12)->channel("direction") = cstr(dir);
        rebuild(directed);
        EnginePlan dp;
        std::string derr;
        ok(build(directed, &dp, &derr),
           "non-vertex displacement direction builds");
        const PlanMaterial& dm = dp.materials[dp.meshes[0].material];
        const int want = std::string(dir) == "FollowGeometricNormal"
                             ? kDisplacementGeometricNormal
                             : kDisplacementSmoothedNormal;
        ok(dm.displacement_direction == want,
           "displacement direction resolves to the requested normal");
      }
      Scene bad = make_h_scene();
      bad.get(12)->channel("direction") = cstr("FollowWobbleNormal");
      rebuild(bad);
      expect_fail(bad, "FollowGeometricNormal",
                  "unknown displacement direction is rejected");
    }
    {
      Scene bad = make_h_scene();
      bad.get(9)->channel("value") = cflt(0.0);
      rebuild(bad);
      expect_fail(bad, "steps", "out-of-range scratch steps is rejected");
    }
    {
      Scene bad = make_h_scene();
      bad.get(10)->channel("order") = cstr("ZXY");
      bad.get(10)->channel("rotation") = ccolor({10.0, 0.0, 0.0});
      rebuild(bad);
      expect_fail(bad, "rotation order", "non-XYZ rotation is rejected");
    }
  }

  // 15 — Phase B3 bump/normal maps (docs/design/19 §3): plan resolution,
  // UV-tangent requirement, flat-normal exactness, tangent-frame perturbation
  // and the base/coat slot split.
  {
    auto make_n1_scene = [] {
      Scene s;
      auto& cam = s.add(1, "Camera", "camera");
      cam.channel("position") = ccolor({0.0, 1.6, 8.0});
      cam.channel("target") = ccolor({0.0, 1.4, 0.0});
      cam.channel("fov") = cflt(39.0);
      auto& sun = s.add(2, "SunLight", "sun");
      sun.channel("direction") = ccolor({-0.4, -1.0, -0.5});
      sun.channel("intensity") = cflt(2.4);
      auto& sky = s.add(3, "SkyLight", "sky");
      sky.channel("skyColor") = ccolor({0.25, 0.35, 0.55});
      sky.channel("intensity") = cflt(0.6);

      auto& mesh = s.add(4, "MeshRef", "teapot");
      mesh.channel("meshFile") = cstr("tests/utah_teapot.obj");
      mesh.channel("material") = cstr("n1");
      mesh.channel("smoothShading") = cbool_v(true);

      auto& mat = s.add(5, "Material", "n1");
      mat.channel("model") = cstr("Specular");
      mat.channel("albedo") = ccolor({0.72, 0.68, 0.6});
      mat.channel("roughness") = cflt(0.4);
      mat.channel("coat") = cflt(0.6);
      mat.channel("coatRoughness") = cflt(0.2);
      mat.channel("bumpHeight") = cflt(0.03);

      auto& bump = s.add(6, "TexNoise", "bump");
      bump.channel("colorA") = cflt(0.0);
      bump.channel("colorB") = cflt(1.0);
      bump.channel("scale") = ccolor({8.0, 8.0, 8.0});
      bump.channel("octaves") = cint(3);
      bump.channel("projection") = cstr("UV");

      auto& normal = s.add(7, "TexConstant", "normal");
      normal.channel("value") = ccolor({0.8, 0.2, 1.0});

      Link l;
      l.from = {6, "output"};
      l.to = {5, "bump"};
      s.links.push_back(l);
      l.from = {6, "output"};
      l.to = {5, "coatingBump"};
      s.links.push_back(l);
      l.from = {7, "output"};
      l.to = {5, "normal"};
      s.links.push_back(l);
      l.from = {7, "output"};
      l.to = {5, "coatingNormal"};
      s.links.push_back(l);
      rebuild(s);
      return s;
    };

    Scene s = make_n1_scene();
    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "N1 scene builds");
    ok(p.meshes.size() == 1, "N1 mesh loads");
    const PlanMaterial& m = p.materials[p.meshes[0].material];
    ok(m.bump_texture.kind == kTextureNoise &&
           m.bump_texture.projection == kProjectionUV,
       "base bump resolves as a UV texture");
    ok(m.bump_texture.color_space == kColorSpaceLinear,
       "detail maps are sampled linearly");
    ok(m.bump_strength == 0.03, "bumpHeight resolves to the bump strength");
    ok(m.normal_texture.kind == kTextureConstant &&
           m.normal_scale == 1.0,
       "base normal resolves with the default scale");
    ok(m.coat_bump_texture.kind == kTextureNoise &&
           m.coat_bump_strength == 0.03,
       "coating bump shares bumpHeight when no coating height is authored");
    ok(m.coat_normal_texture.kind == kTextureConstant &&
           m.coat_normal_scale == 1.0,
       "coating normal resolves with the default scale");

    // A synthetic right triangle with a simple UV chart gives a known frame.
    Tri tri;
    tri.v0 = {0, 0, 0};
    tri.v1 = {1, 0, 0};
    tri.v2 = {0, 1, 0};
    tri.n = {0, 0, 1};
    tri.uv0 = {0, 0};
    tri.uv1 = {1, 0};
    tri.uv2 = {0, 1};
    const Vec3 n{0, 0, 1};
    const Vec3 perturbed = eval_material_shading_normal(
        m, false, n, &tri, {0.2, 0.3, 0.0}, {0.37, 0.42}, nullptr);
    ok(perturbed.len() > 0.99 && perturbed.len() < 1.01,
       "perturbed normal is unit length");
    ok(std::fabs(perturbed.x - n.x) > 1e-6 ||
           std::fabs(perturbed.y - n.y) > 1e-6,
       "bump + normal map bend the shading normal");
    const Vec3 coat_perturbed = eval_material_shading_normal(
        m, true, n, &tri, {0.2, 0.3, 0.0}, {0.37, 0.42}, nullptr);
    ok(coat_perturbed.len() > 0.99 && coat_perturbed.len() < 1.01,
       "coating normal is unit length");

    // No tangent frame (analytic shape) and no detail maps both return the
    // input normal bit-for-bit.
    ok(eval_material_shading_normal(m, false, n, nullptr, {0.2, 0.3, 0.0},
                                    {0.37, 0.42}, nullptr)
               .x == n.x &&
           eval_material_shading_normal(m, false, n, nullptr, {0.2, 0.3, 0.0},
                                        {0.37, 0.42}, nullptr)
                   .z == n.z,
       "a missing tangent frame leaves the normal unchanged");
    PlanMaterial plain_material;
    const Vec3 untouched = eval_material_shading_normal(
        plain_material, false, n, &tri, {}, {0.37, 0.42}, nullptr);
    ok(untouched.x == n.x && untouched.y == n.y && untouched.z == n.z,
       "missing detail maps leave the normal bit-identical");

    // A flat tangent-space normal is exactly inert even with the frame.
    PlanMaterial flat = plain_material;
    flat.normal_texture.kind = kTextureConstant;
    flat.normal_texture.color_a = {0.5, 0.5, 1.0};
    flat.normal_texture.projection = kProjectionUV;
    const Vec3 flat_n = eval_material_shading_normal(
        flat, false, n, &tri, {0.2, 0.3, 0.0}, {0.37, 0.42}, nullptr);
    ok(flat_n.x == n.x && flat_n.y == n.y && flat_n.z == n.z,
       "a flat normal map is bit-identically inert");

    // A non-UV detail texture is a loud plan error (tangent-space only).
    {
      Scene bad = make_n1_scene();
      bad.get(6)->channel("projection") = cstr("Object");
      rebuild(bad);
      expect_fail(bad, "UV projection", "object-space bump is rejected");
    }
    // Height and scale are inline-only channels.
    {
      Scene bad = make_n1_scene();
      Link l;
      l.from = {7, "output"};
      l.to = {5, "bumpHeight"};
      bad.links.push_back(l);
      rebuild(bad);
      expect_fail(bad, "inline values only",
                  "a link into bumpHeight is rejected");
    }
    // Negative bumpHeight inverts rather than clamps (CSV semantics).
    {
      Scene neg = make_n1_scene();
      neg.get(5)->channel("bumpHeight") = cflt(-0.03);
      rebuild(neg);
      EnginePlan np;
      std::string nerr;
      ok(build(neg, &np, &nerr), "negative bumpHeight builds");
      const PlanMaterial& nm = np.materials[np.meshes[0].material];
      ok(nm.bump_strength == -0.03 && nm.coat_bump_strength == -0.03,
         "negative bumpHeight inverts instead of clamping");
    }

    // Defaults and a flat normal map are bit-identical to the undetailed
    // render. The control removes both detail links from the same scene.
    {
      RenderOptions opt;
      opt.spp = 1;
      opt.resolution_over = "48x36";
      std::vector<float> detailed, control, flat_img;
      RenderStats st;
      std::string rerr;
      Scene flat_scene = make_n1_scene();
      for (size_t i = 0; i < flat_scene.links.size();) {
        const Link& l = flat_scene.links[i];
        if (l.to.id == 5) {
          flat_scene.links.erase(flat_scene.links.begin() + long(i));
        } else {
          ++i;
        }
      }
      Link l;
      l.from = {7, "output"};
      l.to = {5, "normal"};
      flat_scene.links.push_back(l);
      rebuild(flat_scene);
      flat_scene.get(7)->channel("value") = ccolor({0.5, 0.5, 1.0});

      Scene control_scene = make_n1_scene();
      for (size_t i = 0; i < control_scene.links.size();) {
        if (control_scene.links[i].to.id == 5) {
          control_scene.links.erase(control_scene.links.begin() + long(i));
        } else {
          ++i;
        }
      }
      rebuild(control_scene);

      ok(render_core(s, opt, &detailed, &st, &rerr), "N1 detail render");
      ok(render_core(control_scene, opt, &control, &st, &rerr),
         "N1 control render");
      ok(render_core(flat_scene, opt, &flat_img, &st, &rerr),
         "N1 flat-normal render");
      double delta = 0.0;
      for (size_t i = 0; i < detailed.size(); ++i)
        delta += std::fabs(double(detailed[i]) - double(control[i]));
      delta /= double(detailed.size() ? detailed.size() : 1);
      ok(delta > 1e-5, "bump/normal maps change the render");
      bool identical = detailed.size() == flat_img.size();
      for (size_t i = 0; identical && i < flat_img.size(); ++i)
        identical = flat_img[i] == control[i];
      ok(identical, "a flat normal map is bit-identical to no detail maps");
    }
  }

  std::printf("material_smoke: PASS (%d checks)\n", g_checks);
  return 0;
}
