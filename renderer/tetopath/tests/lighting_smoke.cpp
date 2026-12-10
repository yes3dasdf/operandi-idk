// tetopath — lighting-lab smoke gate.
//
// Covers the portable lighting model (catalog, forms, workspace state), the
// plan hand-off to the CPU renderer, presets, rig round-trips, lighting-only
// history, and the environment/HDRI path. Rendering checks use the reference
// CPU transport; GPU parity for the same channels lives in gpu_parity.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/lighting.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"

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

Channel cbool(bool v) { Channel c; c.type = Channel::kBool; c.b = v; return c; }
Channel cfloat(double v) { Channel c; c.type = Channel::kFloat; c.f = v; return c; }
Channel cstring(std::string v) { Channel c; c.type = Channel::kString; c.s = v; return c; }
Channel cint(long long v) { Channel c; c.type = Channel::kInt; c.i = v; return c; }
Channel ccolor(Vec3 v) { Channel c; c.type = Channel::kColor; c.v = v; return c; }

Item* light_named(Scene* scene, const std::string& name) {
  for (Item& item : scene->items)
    if (item.name == name) return &item;
  return nullptr;
}

size_t shape_count(const Scene& scene) {
  size_t count = 0;
  for (const Item& item : scene.items)
    if (item.type == "Sphere" || item.type == "Plane" || item.type == "MeshRef")
      ++count;
  return count;
}

void set_channel(Item* item, const char* name, Channel value) {
  item->channel(name) = std::move(value);
}

double image_mean(const std::vector<float>& rgb) {
  if (rgb.empty()) return 0.0;
  double sum = 0.0;
  for (float v : rgb) sum += v;
  return sum / double(rgb.size());
}

double image_mean_red(const std::vector<float>& rgb) {
  double sum = 0.0;
  size_t count = 0;
  for (size_t i = 0; i + 2 < rgb.size(); i += 3) {
    sum += rgb[i];
    ++count;
  }
  return count ? sum / double(count) : 0.0;
}

double image_mean_blue(const std::vector<float>& rgb) {
  double sum = 0.0;
  size_t count = 0;
  for (size_t i = 2; i < rgb.size(); i += 3) {
    sum += rgb[i];
    ++count;
  }
  return count ? sum / double(count) : 0.0;
}

double mean_abs_diff(const std::vector<float>& a, const std::vector<float>& b) {
  const size_t n = std::min(a.size(), b.size());
  if (!n) return 0.0;
  double sum = 0.0;
  for (size_t i = 0; i < n; ++i) sum += std::fabs(double(a[i]) - double(b[i]));
  return sum / double(n);
}

bool render_scene(const Scene& scene, const std::string& base_dir, int spp,
                  std::vector<float>* out, std::string* err) {
  RenderOptions opt;
  opt.spp = spp;
  opt.resolution_over = "48x36";
  opt.base_dir = base_dir;
  RenderStats stats;
  return render_core(scene, opt, out, &stats, err);
}

// A dark scene: the demo geometry with the legacy sun disabled and the sky at
// zero. Every subsequent radiance difference is caused by the new lights.
Scene dark_demo() {
  Scene scene = make_demo_scene();
  Item* sun = find_sun_light(&scene);
  ok(sun != nullptr, "demo has a sun");
  set_light_enabled(&scene, sun->id, false);
  Item* sky = find_sky_light(&scene);
  ok(sky != nullptr, "demo has an environment");
  set_channel(sky, "intensity", cfloat(0.0));
  return scene;
}

void write_test_hdr(const std::string& path) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 2 +X 4\n";
  for (int y = 0; y < 2; ++y) {
    for (int x = 0; x < 4; ++x) {
      // Left half red, right half blue; exponent 128 means 1/256 scale.
      const unsigned char r = x < 2 ? 255 : 24;
      const unsigned char g = 20;
      const unsigned char b = x < 2 ? 24 : 255;
      file.put(char(r));
      file.put(char(g));
      file.put(char(b));
      file.put(char(128));
    }
  }
}

}  // namespace

int main() {
  std::string err;

  // ── Type catalog ────────────────────────────────────────────────────────
  ok(light_type_catalog().size() == 6, "six light types");
  ok(is_light_type("PointLight") && is_light_type("SunLight"),
     "light type lookup");
  ok(!is_light_type("SkyLight") && is_lighting_item("SkyLight"),
     "environment is lighting but not a light");
  ok(light_type_catalog()[0].type == "PointLight", "catalog order is stable");

  // ── Create / duplicate / rename / delete ────────────────────────────────
  {
    Scene scene = make_demo_scene();
    Item* point = add_scene_light(&scene, "PointLight", "Key", &err);
    ok(point != nullptr && err.empty(), "add point light");
    ok(point->name == "Key", "requested name kept");
    const uint64_t point_id = point->id;
    ok(find_light_knob("temperature") != nullptr, "knob catalog present");

    Item* copy = duplicate_scene_light(&scene, point_id, &err);
    ok(copy != nullptr && copy->name == "Key Copy", "duplicate gets unique name");
    ok(copy->find("intensity") != nullptr, "duplicate keeps channels");

    ok(rename_lighting_item(&scene, copy->id, "Fill", &err), "rename light");
    ok(!rename_lighting_item(&scene, point_id, "Fill", &err),
       "rename rejects duplicates");

    const uint64_t copy_id = copy->id;
    const size_t before = scene.items.size();
    ok(delete_scene_light(&scene, copy_id), "delete light");
    ok(scene.items.size() == before - 1, "delete removes the item");

    ok(add_scene_light(&scene, "NotALight", "", &err) == nullptr &&
           !err.empty(),
       "unknown type fails loudly");
    ok(add_light_blocker(&scene, "Flag", {0, 1, 0}, {0, 0, 1}, 0.0, 1.0, 1.0,
                         &err) == nullptr,
       "zero-size blocker fails");
  }

  // ── Plan hand-off: defaults, spot, area, range, sun ─────────────────────
  {
    Scene scene = dark_demo();
    EnginePlan plan;
    err.clear();
    build_engine_plan(scene, "", &plan, &err);
    ok(err.empty() && plan.lights.empty(), "dark scene has no analytic lights");

    Item* point = add_scene_light(&scene, "PointLight", "Point", &err);
    ok(point != nullptr, "add point");
    const uint64_t point_id = point->id;
    set_channel(point, "intensity", cfloat(4.0));
    set_channel(point, "range", cfloat(3.5));
    Item* spot = add_scene_light(&scene, "SpotLight", "Spot", &err);
    ok(spot != nullptr, "add spot");
    set_channel(spot, "coneAngle", cfloat(32.0));
    set_channel(spot, "penumbra", cfloat(0.4));
    Item* area = add_scene_light(&scene, "AreaLight", "Area", &err);
    ok(area != nullptr, "add area");
    set_channel(area, "sizeX", cfloat(3.0));
    set_channel(area, "sizeY", cfloat(2.0));
    Item* dir = add_scene_light(&scene, "DirectionalLight", "Dir", &err);
    ok(dir != nullptr, "add directional");

    EnginePlan lit;
    err.clear();
    build_engine_plan(scene, "", &lit, &err);
    ok(err.empty(), "lighting plan builds");
    ok(lit.lights.size() == 4, "four analytic lights");
    ok(lit.light_count_total >= 5, "total counts the disabled legacy sun");
    ok(analytic_light_count(lit) == 4, "analytic count mirrors the plan");
    bool saw_spot = false, saw_area = false, saw_range = false,
         saw_dir = false;
    for (const PlanLight& l : lit.lights) {
      if (l.name == "Spot") {
        saw_spot = std::fabs(l.cone_angle - 32.0) < 1e-9 &&
                   std::fabs(l.penumbra - 0.4) < 1e-9;
      } else if (l.name == "Area") {
        saw_area = std::fabs(l.size_x - 3.0) < 1e-9 &&
                   std::fabs(l.size_y - 2.0) < 1e-9;
      } else if (l.name == "Point") {
        saw_range = std::fabs(l.range - 3.5) < 1e-9;
      } else if (l.name == "Dir") {
        saw_dir = l.type == kPlanLightDirectional &&
                  std::fabs(l.direction.y + 1.0) < 1e-9;
      }
    }
    ok(saw_spot && saw_area && saw_range && saw_dir, "knobs reach the plan");

    // Solo / enabled workspace state.
    ok(set_light_solo(&scene, point_id, true), "solo point");
    EnginePlan solo;
    err.clear();
    build_engine_plan(scene, "", &solo, &err);
    ok(err.empty() && solo.lights.size() == 1, "solo limits the active set");
    ok(solo.lights[0].name == "Point", "solo keeps the right light");
    ok(clear_light_solo(&scene) == 1, "clear solo");
    ok(set_all_lights_enabled(&scene, false) == 5, "all-off");
    ok(enabled_light_count(scene) == 0, "no enabled lights");
    ok(set_light_enabled(&scene, point_id, true), "re-enable one light");
    ok(set_light_visible(&scene, point_id, false), "hide source");
    EnginePlan hidden;
    err.clear();
    build_engine_plan(scene, "", &hidden, &err);
    ok(err.empty() && hidden.lights.size() == 1, "visibility does not disable light");

    // Sun addition / disable.
    Item* sun = ensure_sun_light(&scene, &err);
    ok(sun != nullptr, "ensure sun");
    set_channel(sun, "intensity", cfloat(2.0));
    set_light_enabled(&scene, sun->id, true);
    EnginePlan with_sun;
    err.clear();
    build_engine_plan(scene, "", &with_sun, &err);
    ok(err.empty() && with_sun.sun_present && with_sun.sun_active,
       "sun reaches the legacy path");
    set_light_enabled(&scene, sun->id, false);
    EnginePlan no_sun;
    err.clear();
    build_engine_plan(scene, "", &no_sun, &err);
    ok(err.empty() && no_sun.sun_present && !no_sun.sun_active,
       "disabled sun stays present but inactive");
  }

  // ── Linking, blockers, report ───────────────────────────────────────────
  {
    Scene scene = dark_demo();
    Item* point = add_scene_light(&scene, "PointLight", "Linked", &err);
    set_channel(point, "include", cstring("floor"));
    set_channel(point, "exclude", cstring("sphere"));
    Item* blocker = add_light_blocker(&scene, "Flag", {0, 2, 1.5}, {0, 0, 1},
                                      4.0, 4.0, 0.75, &err);
    ok(blocker != nullptr, "add blocker");
    EnginePlan plan;
    err.clear();
    build_engine_plan(scene, "", &plan, &err);
    ok(err.empty(), "linked scene builds");
    ok(plan.lights.size() == 1, "linked light active");
    ok(plan.lights[0].include == "floor" && plan.lights[0].exclude == "sphere",
       "linking text reaches the plan");
    ok(plan.blockers.size() == 1 && std::fabs(plan.blockers[0].opacity - 0.75) < 1e-9,
       "blocker reaches the plan");

    LightingReport report = inspect_lighting(scene, true);
    ok(report.light_items == 2 && report.enabled == 1, "report counts lights");
    ok(report.blockers == 1, "report counts blockers");
    ok(report.has_environment, "report sees the environment");
    ok(!report.unsupported.empty(), "unsupported features are listed");
    bool mentions_metal_linking = false;
    for (const std::string& warning : report.warnings)
      if (warning.find("linking") != std::string::npos)
        mentions_metal_linking = true;
    ok(mentions_metal_linking, "metal linking warning is honest");
  }

  // ── Invalid raw values fail in the plan (the form only offers safe ranges) ─
  {
    Scene scene = dark_demo();
    Item* point = add_scene_light(&scene, "PointLight", "Bad", &err);
    set_channel(point, "intensity", cfloat(-1.0));
    EnginePlan plan;
    err.clear();
    build_engine_plan(scene, "", &plan, &err);
    ok(!err.empty() && err.find("intensity") != std::string::npos,
       "negative intensity is a plan error");

    set_channel(point, "intensity", cfloat(1.0));
    set_channel(point, "coneAngle", cfloat(180.0));
    EnginePlan cone_plan;
    std::string cone_err;
    build_engine_plan(scene, "", &cone_plan, &cone_err);
    ok(!cone_err.empty() && cone_err.find("coneAngle") != std::string::npos,
       "out-of-range cone is a plan error");

    // The form clamps instead of writing an unrenderable value.
    LightForm form(&scene, point->id);
    Channel stored;
    ok(form.write_number("intensity", -5.0, &stored) == KnobEdit::kOk,
       "form accepts a clamped number");
    ok(stored.type == Channel::kFloat && stored.f == 0.0,
       "form clamps to the catalog range");
    ok(form.write_string("role", "Nope") == KnobEdit::kOutOfRange,
       "enum rejects an unknown spelling");
    ok(form.write_number("missing", 1.0) == KnobEdit::kUnknownChannel,
       "unknown channel is rejected");
  }

  // ── Multi-light edit ────────────────────────────────────────────────────
  {
    Scene scene = dark_demo();
    Item* a = add_scene_light(&scene, "PointLight", "A", &err);
    const uint64_t a_id = a->id;
    Item* b = add_scene_light(&scene, "SpotLight", "B", &err);
    const uint64_t b_id = b->id;
    KnobEdit first = KnobEdit::kOutOfRange;
    const int written = write_light_channel(&scene, {a_id, b_id}, "diffuse",
                                            cfloat(0.5), &first);
    ok(written == 2 && first == KnobEdit::kOk, "multi-light edit writes both");
    ok(scene.eval_float(*a, "diffuse", 1.0) == 0.5 &&
           scene.eval_float(*b, "diffuse", 1.0) == 0.5,
       "multi-light values stored");
    // A point-only knob skips the spot instead of inventing a channel.
    const int radius_written = write_light_channel(
        &scene, {a_id, b_id}, "radius", cfloat(0.2), &first);
    ok(radius_written == 2, "radius applies to point and spot");
  }

  // ── Workspace helpers: lock, groups, linking, role ratios ───────────────
  {
    Scene scene = dark_demo();
    Item* key = add_scene_light(&scene, "PointLight", "Key", &err);
    const uint64_t key_id = key->id;
    Item* fill = add_scene_light(&scene, "PointLight", "Fill", &err);
    const uint64_t fill_id = fill->id;
    Item* rim = add_scene_light(&scene, "SpotLight", "Rim", &err);
    const uint64_t rim_id = rim->id;
    key = scene.get(key_id);
    fill = scene.get(fill_id);
    rim = scene.get(rim_id);

    ok(find_lighting_item(&scene, key_id) == key &&
           find_lighting_item(&scene, 999999) == nullptr,
       "lighting item lookup covers analytic lights");

    // Per-light lock freezes every channel except the lock itself.
    ok(set_light_locked(&scene, key_id, true), "lock a light");
    ok(scene.eval_bool(*key, "locked", false), "lock channel stored");
    LightForm locked(&scene, key_id);
    ok(locked.write_number("intensity", 2.0) == KnobEdit::kLocked,
       "locked light refuses a property write");
    ok(locked.write_bool("locked", false) == KnobEdit::kOk,
       "the lock itself remains writable");
    ok(locked.write_number("intensity", 2.0) == KnobEdit::kOk,
       "unlocking restores edits");
    ok(!set_light_locked(&scene, 999999, true), "unknown light cannot lock");

    Item* group = add_light_group(&scene, "Key Group", &err);
    ok(group != nullptr && group->type == "LightGroup", "add light group");
    ok(add_light_group(&scene, "Key Group", &err) == group,
       "existing group is reused by name");
    ok(find_lighting_item(&scene, group->id) == group,
       "group is a selectable lighting item");
    set_channel(key, "group", cstring("Key Group"));
    ok(scene.eval_string(*key, "group", "") == "Key Group", "group membership");

    // Link-list parsing and toggling use the same token rules as transport.
    const std::vector<std::string> tokens = split_light_link_list(" Wall, Floor ,,");
    ok(tokens.size() == 2 && tokens[0] == "Wall" && tokens[1] == "Floor",
       "link list trims and drops empty tokens");
    ok(light_link_matches("Wall,Floor", "Floor", ""),
       "link predicate matches an object");
    ok(light_link_matches("Stage", "Wall", "Stage"),
       "link predicate matches a collection");
    const std::string added =
        toggle_light_link_token("Wall", "Floor", true);
    ok(added == "Wall, Floor", "toggle adds a canonical token");
    ok(toggle_light_link_token(added, "Wall", false) == "Floor",
       "toggle removes a token");

    // Role ratios scale Fill/Rim against the strongest Key and skip locks.
    key = scene.get(key_id);
    fill = scene.get(fill_id);
    rim = scene.get(rim_id);
    set_channel(key, "role", cstring("Key"));
    set_channel(fill, "role", cstring("Fill"));
    set_channel(rim, "role", cstring("Rim"));
    set_channel(key, "intensity", cfloat(4.0));
    set_channel(fill, "intensity", cfloat(1.0));
    set_channel(rim, "intensity", cfloat(1.0));
    ok(apply_light_role_ratios(&scene, 0.5, 2.0) == 2,
       "ratios write fill and rim");
    ok(std::fabs(scene.eval_float(*fill, "intensity", 0.0) - 2.0) < 1e-9,
       "fill ratio scales against the key");
    ok(std::fabs(scene.eval_float(*rim, "intensity", 0.0) - 8.0) < 1e-9,
       "rim ratio scales against the key");
    ok(std::fabs(scene.eval_float(*key, "intensity", 0.0) - 4.0) < 1e-9,
       "the key is not rewritten");
    set_light_locked(&scene, fill_id, true);
    fill = scene.get(fill_id);
    set_channel(fill, "intensity", cfloat(1.0));
    ok(apply_light_role_ratios(&scene, 0.25, 2.0) == 1,
       "ratios skip a locked fill");
    fill = scene.get(fill_id);
    ok(std::fabs(scene.eval_float(*fill, "intensity", 0.0) - 1.0) < 1e-9,
       "locked fill keeps its value");
  }

  // ── Presets ─────────────────────────────────────────────────────────────
  {
    const Vec3 camera_before =
        make_demo_scene().find_first("Camera")->channel("position").v;
    for (const LightPreset& preset : light_presets()) {
      Scene scene = make_demo_scene();
      const size_t shapes_before = shape_count(scene);
      std::string preset_err;
      ok(apply_light_preset(&scene, preset.id, &preset_err),
         "preset applies");
      ok(preset_err.empty(), "preset leaves no error");
      ok(!scene_lights(scene).empty(), "preset creates lights");
      ok(find_sky_light(&scene) != nullptr, "preset creates an environment");
      const Item* camera = scene.find_first("Camera");
      const Channel* camera_position =
          camera ? camera->find("position") : nullptr;
      ok(camera_position != nullptr && camera_position->v.x == camera_before.x,
         "preset does not move the camera");
      ok(shape_count(scene) == shapes_before,
         "preset leaves geometry in place");

      EnginePlan plan;
      std::string plan_err;
      build_engine_plan(scene, "", &plan, &plan_err);
      ok(plan_err.empty(), "preset scene renders through the plan");
      ok(!plan.lights.empty(), "preset analytic lights reach the plan");
      ok(plan.environment.present, "preset environment reaches the plan");
      if (preset.id == "low_key")
        ok(!plan.blockers.empty(), "low-key preset has a negative-fill flag");
    }
    ok(light_presets().size() >= 12, "twelve named presets");
    ok(find_light_preset("golden_hour") != nullptr, "preset lookup");
    Scene scene = make_demo_scene();
    std::string preset_err;
    ok(!apply_light_preset(&scene, "missing", &preset_err),
       "unknown preset fails");
  }

  // ── Rig capture / apply / file round-trip ───────────────────────────────
  {
    Scene source = make_demo_scene();
    ok(apply_light_preset(&source, "cinematic", &err), "rig source preset");
    const size_t source_geometry = source.items.size() -
        (scene_lights(source).size() + (find_sky_light(&source) ? 1 : 0));

    LightRig rig;
    ok(capture_light_rig(source, "Cinematic Rig", &rig, &err), "capture rig");
    ok(rig.name == "Cinematic Rig" && !rig.scene_text.empty(), "rig payload");

    Scene target = make_demo_scene();
    ok(apply_light_rig(&target, rig, &err), "apply rig");
    ok(scene_lights(target).size() == scene_lights(source).size(),
       "rig restores the light count");
    ok(find_sky_light(&target) != nullptr, "rig restores the environment");
    const size_t target_geometry = target.items.size() -
        (scene_lights(target).size() + (find_sky_light(&target) ? 1 : 0));
    ok(target_geometry == source_geometry, "rig does not touch geometry");

    const std::string path = "build/lighting_test/rig.json";
    ok(save_light_rig(rig, path, &err), "save rig");
    LightRig loaded;
    ok(load_light_rig(path, &loaded, &err), "load rig");
    ok(loaded.name == "Cinematic Rig", "rig name survives the file");
    Scene from_file = make_demo_scene();
    ok(apply_light_rig(&from_file, loaded, &err), "apply loaded rig");

    // A whole-scene document is not a rig.
    Scene document = make_demo_scene();
    LightRig rejected;
    std::string reject_err;
    ok(!rig_parse_text(document.dump_to_text(), &rejected, &reject_err),
       "non-lighting document is rejected as a rig");
    ok(reject_err.find("non-lighting") != std::string::npos,
       "rig rejection explains why");

    Scene empty;
    LightRig empty_rig;
    ok(!capture_light_rig(empty, "Empty", &empty_rig, &err),
       "empty scene cannot capture a rig");
  }

  // ── Lighting-only undo / redo ───────────────────────────────────────────
  {
    Scene scene = make_demo_scene();
    LightingHistory history(&scene);
    ok(!history.can_undo() && !history.can_redo(), "history starts clean");

    Item* point = add_scene_light(&scene, "PointLight", "History Point", &err);
    ok(point != nullptr, "history add");
    const uint64_t point_id = point->id;
    ok(history.record(scene), "record add");
    ok(history.undo_depth() == 1, "one undo step");

    LightForm form(&scene, point_id);
    ok(form.write_number("intensity", 42.0) == KnobEdit::kOk,
       "history edit");
    ok(history.record(scene), "record edit");

    ok(history.undo(&scene), "undo edit");
    Item* undone = light_named(&scene, "History Point");
    ok(undone != nullptr, "undo keeps the light");
    ok(scene.eval_float(*undone, "intensity", 0.0) == 5.0,
       "undo restores the default intensity");

    ok(history.undo(&scene), "undo add");
    ok(light_named(&scene, "History Point") == nullptr, "undo removes the light");
    ok(!history.can_undo(), "history bottom reached");

    ok(history.redo(&scene), "redo add");
    Item* redone = light_named(&scene, "History Point");
    ok(redone != nullptr, "redo restores the light");
    ok(history.redo(&scene), "redo edit");
    redone = light_named(&scene, "History Point");
    ok(redone != nullptr &&
           scene.eval_float(*redone, "intensity", 0.0) == 42.0,
       "redo restores the edit");

    // A new edit after an undo truncates the redo branch.
    ok(history.undo(&scene), "undo before branching");
    Item* branch = add_scene_light(&scene, "PointLight", "Branch", &err);
    ok(branch != nullptr, "branch add");
    ok(history.record(scene), "record branch");
    ok(!history.can_redo(), "redo branch truncated");
  }

  // ── Rendering: analytic light, range, linking, blocker, soft shadows ─────
  {
    std::string render_err;
    std::vector<float> baseline;
    Scene scene = dark_demo();
    ok(render_scene(scene, "", 8, &baseline, &render_err), "dark baseline renders");
    ok(image_mean(baseline) < 1e-5, "dark baseline is black");

    Item* point = add_scene_light(&scene, "PointLight", "Point", &err);
    const uint64_t point_id = point->id;
    set_channel(point, "position", ccolor({0.0, 3.0, 3.0}));
    set_channel(point, "intensity", cfloat(30.0));
    std::vector<float> lit;
    ok(render_scene(scene, "", 8, &lit, &render_err), "point light renders");
    ok(image_mean(lit) > image_mean(baseline) + 0.01, "point light adds radiance");

    // Finite range attenuates the same light.
    set_channel(point, "range", cfloat(1.0));
    std::vector<float> ranged;
    ok(render_scene(scene, "", 8, &ranged, &render_err), "ranged light renders");
    ok(image_mean(ranged) < image_mean(lit), "range cuts the contribution");
    set_channel(point, "range", cfloat(0.0));

    // Solo isolates one of two lights.
    Item* second = add_scene_light(&scene, "PointLight", "Second", &err);
    const uint64_t second_id = second->id;
    set_channel(second, "position", ccolor({2.0, 2.0, 2.0}));
    set_channel(second, "intensity", cfloat(20.0));
    set_light_solo(&scene, second_id, true);
    std::vector<float> solo;
    ok(render_scene(scene, "", 8, &solo, &render_err), "solo renders");
    ok(mean_abs_diff(lit, solo) > 0.001, "solo changes the image");
    clear_light_solo(&scene);

    // Linking changes which object receives the light.
    set_channel(point, "include", cstring("floor"));
    std::vector<float> floor_only;
    ok(render_scene(scene, "", 8, &floor_only, &render_err),
       "linked light renders");
    set_channel(point, "include", cstring("sphere"));
    std::vector<float> sphere_only;
    ok(render_scene(scene, "", 8, &sphere_only, &render_err),
       "linked light renders (sphere)");
    ok(mean_abs_diff(floor_only, sphere_only) > 0.001,
       "light linking changes the image");
    set_channel(point, "include", cstring(""));

    // A blocker removes energy without appearing on camera rays.
    std::vector<float> unblocked;
    ok(render_scene(scene, "", 8, &unblocked, &render_err), "unblocked renders");
    Item* blocker = add_light_blocker(&scene, "Flag", {0.0, 2.5, 1.5},
                                      {0, 0, 1}, 4.0, 4.0, 1.0, &err);
    ok(blocker != nullptr, "render blocker");
    std::vector<float> blocked;
    ok(render_scene(scene, "", 8, &blocked, &render_err), "blocked renders");
    ok(image_mean(blocked) < image_mean(unblocked), "blocker removes energy");

    // Area source: more shadow samples change the soft-shadow estimate.
    Scene area_scene = dark_demo();
    Item* area = add_scene_light(&area_scene, "AreaLight", "Softbox", &err);
    set_channel(area, "position", ccolor({0.0, 3.5, 1.5}));
    set_channel(area, "direction", ccolor({0.0, -1.0, -0.4}));
    set_channel(area, "sizeX", cfloat(2.5));
    set_channel(area, "sizeY", cfloat(2.5));
    set_channel(area, "intensity", cfloat(15.0));
    set_channel(area, "shadowSamples", cint(1));
    std::vector<float> soft1;
    ok(render_scene(area_scene, "", 12, &soft1, &render_err),
       "single-sample area renders");
    set_channel(area, "shadowSamples", cint(8));
    std::vector<float> soft8;
    ok(render_scene(area_scene, "", 12, &soft8, &render_err),
       "multi-sample area renders");
    ok(mean_abs_diff(soft1, soft8) > 1e-4,
       "shadow samples change the soft-shadow estimate");
    for (float v : soft8) ok(std::isfinite(v), "soft-shadow pixels are finite");
  }

  // ── Environment: tint, background independence, HDRI rotation ───────────
  {
    std::string mkdir_cmd = "mkdir -p build/lighting_test";
    ok(std::system(mkdir_cmd.c_str()) == 0, "test directory");
    const std::string hdr_path = "build/lighting_test/sky.hdr";
    write_test_hdr(hdr_path);

    Scene scene = dark_demo();
    Item* sky = find_sky_light(&scene);
    set_channel(sky, "intensity", cfloat(1.0));
    set_channel(sky, "tint", ccolor({2.0, 0.5, 0.5}));
    std::vector<float> red_tint;
    std::string render_err;
    ok(render_scene(scene, "", 8, &red_tint, &render_err), "tinted sky renders");
    ok(image_mean_red(red_tint) > image_mean_blue(red_tint),
       "environment tint reaches the render");

    // Background can be independent of illumination.
    set_channel(sky, "backgroundVisible", cbool(false));
    set_channel(sky, "backgroundColor", ccolor({0.0, 1.0, 0.0}));
    set_channel(sky, "backgroundIntensity", cfloat(1.0));
    std::vector<float> green_bg;
    ok(render_scene(scene, "", 4, &green_bg, &render_err), "background renders");
    ok(green_bg.size() >= 3, "background image has pixels");
    ok(green_bg[1] > green_bg[0] && green_bg[1] > green_bg[2],
       "primary background uses the independent color");

    // HDRI sampling and rotation.
    set_channel(sky, "backgroundVisible", cbool(true));
    set_channel(sky, "tint", ccolor({1.0, 1.0, 1.0}));
    set_channel(sky, "environment", cstring("sky.hdr"));
    set_channel(sky, "rotation", cfloat(0.0));
    set_channel(sky, "skyColor", ccolor({0.0, 0.0, 0.0}));
    set_channel(sky, "groundColor", ccolor({0.0, 0.0, 0.0}));
    std::vector<float> hdri0;
    ok(render_scene(scene, "build/lighting_test/", 8, &hdri0, &render_err),
       "HDRI renders");
    ok(image_mean(hdri0) > 0.0, "HDRI contributes");
    set_channel(sky, "rotation", cfloat(90.0));
    std::vector<float> hdri90;
    ok(render_scene(scene, "build/lighting_test/", 8, &hdri90, &render_err),
       "rotated HDRI renders");
    ok(mean_abs_diff(hdri0, hdri90) > 0.001,
       "HDRI rotation changes the environment");
    for (float v : hdri90) ok(std::isfinite(v), "HDRI pixels are finite");

    // The environment form binds to the same channels the plan reads.
    EnvironmentForm env(&scene);
    ok(env.bound(), "environment form binds");
    Channel read;
    ok(env.read("rotation", &read) && read.f == 90.0,
       "environment form reads the rotation");
    ok(env.set_hdri("") == KnobEdit::kOk, "clear HDRI");
    ok(scene.eval_string(*sky, "environment", "x").empty(),
       "cleared HDRI is empty");
  }

  std::printf("lighting_smoke: PASS (%d checks)\n", g_checks);
  return 0;
}
