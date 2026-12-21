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
#include "tetopath/light_votes.h"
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

    // Reset Environment removes the optional 4 Color Gradient channels too,
    // returning the sky to the legacy two-lobe default.
    set_channel(sky, "zenithColor", ccolor({0.9, 0.9, 1.0}));
    set_channel(sky, "nadirColor", ccolor({0.01, 0.01, 0.01}));
    set_channel(sky, "skyExponent", cfloat(2.0));
    set_channel(sky, "groundExponent", cfloat(1.0));
    ok(reset_scene_environment(&scene) > 0, "reset environment");
    ok(sky->find("zenithColor") == nullptr &&
           sky->find("nadirColor") == nullptr &&
           sky->find("skyExponent") == nullptr &&
           sky->find("groundExponent") == nullptr,
       "reset environment clears 4 Color Gradient channels");
  }

  // ── S1a per-light importance votes (deterministic, no GPU) ──────────────
  {
    ok(!light_votes_enabled(kLightVoteMinLights - 1) &&
           light_votes_enabled(kLightVoteMinLights),
       "vote path starts at the documented light threshold");
    ok(light_vote_quantize(-1.0) == 0 &&
           light_vote_quantize(0.0) == 0,
       "dark samples carry no vote");
    ok(light_vote_quantize(std::nan("")) == 0 &&
           light_vote_quantize(INFINITY) == 0,
       "non-finite samples carry no vote");
    ok(light_vote_quantize(2.5) ==
           uint32_t(2.5 * kLightVoteQuantScale),
       "luminance is quantized at the shared scale");
    ok(light_vote_quantize(1e30) == 4294967295u,
       "quantization saturates instead of overflowing");

    LightVoteState votes;
    light_votes_reset(&votes, 3);
    ok(votes.votes.size() == 3 && votes.cdf.size() == 3 &&
           votes.cursor == 0,
       "reset sizes the vote and CDF arrays");
    ok(!light_votes_update(&votes, 0.5f),
       "an empty ring cannot update the votes");

    ok(light_vote_observe(&votes, 0, 4.0) &&
           light_vote_observe(&votes, 1, 2.0) &&
           light_vote_observe(&votes, 1, 2.0) &&
           light_vote_observe(&votes, 2, 0.5),
       "valid observations enter the ring");
    ok(!light_vote_observe(&votes, 2, 0.0) &&
           !light_vote_observe(&votes, 99, 1.0),
       "dark and out-of-range observations are refused");
    ok(votes.cursor == 4, "refused observations are not appended");
    ok(light_votes_update(&votes, 0.5f), "the first batch builds the CDF");
    ok(std::fabs(votes.votes[0] - 2.0f) < 1e-5f &&
           std::fabs(votes.votes[1] - 1.0f) < 1e-5f &&
           std::fabs(votes.votes[2] - 0.25f) < 1e-5f,
       "EMA blends the observed mean luminance");
    ok(std::fabs(votes.cdf[0] - 2.0f / 3.25f) < 1e-5f &&
           std::fabs(votes.cdf[1] - 3.0f / 3.25f) < 1e-5f &&
           votes.cdf[2] == 1.0f,
       "the CDF is the normalized prefix sum of the votes");
    ok(votes.cursor == 0, "a successful update consumes the ring");

    // A light that was dark in the first batch keeps its previous EMA until it
    // is observed again; the second batch moves only light 1.
    ok(light_vote_observe(&votes, 1, 5.0) &&
           light_votes_update(&votes, 0.5f),
       "a later batch updates the EMA");
    ok(std::fabs(votes.votes[0] - 2.0f) < 1e-5f &&
           std::fabs(votes.votes[1] - 3.0f) < 1e-5f &&
           std::fabs(votes.votes[2] - 0.25f) < 1e-5f,
       "unobserved lights keep their vote");
    ok(std::fabs(votes.cdf[1] - 5.0f / 5.25f) < 1e-5f,
       "the rebuilt CDF follows the new votes");

    // Strength is clamped and a zero strength still rebuilds the CDF.
    const float before0 = votes.votes[0];
    ok(light_vote_observe(&votes, 0, 10.0) &&
           light_votes_update(&votes, 0.0f),
       "zero strength is a CDF rebuild, not a failure");
    ok(votes.votes[0] == before0, "zero strength keeps every vote");
    ok(light_vote_observe(&votes, 0, 10.0) &&
           light_votes_update(&votes, 2.0f),
       "strength above one is clamped");
    ok(std::fabs(votes.votes[0] - 10.0f) < 1e-5f,
       "strength one adopts the observed mean");

    // All-dark state keeps the caller's CDF (the power table).
    LightVoteState dark;
    light_votes_reset(&dark, 2);
    ok(!light_vote_observe(&dark, 0, -3.0) && !light_votes_update(&dark, 1.0f),
       "an all-dark batch cannot replace the power CDF");

    // The ring is bounded and counts what it refused, while the exact host
    // sum still counts every vote.
    LightVoteState bounded;
    light_votes_reset(&bounded, 2);
    bool accepted = true;
    for (uint32_t i = 0; i < kLightVoteRingCapacity; ++i)
      accepted = light_vote_observe(&bounded, 0, 1.0) && accepted;
    ok(accepted, "ring accepts within capacity");
    ok(light_vote_observe(&bounded, 0, 1.0) &&
           light_vote_observe(&bounded, 1, 1.0),
       "a full ring still counts the host vote");
    ok(bounded.dropped == 2, "ring pressure is counted, not hidden");
    ok(light_votes_update(&bounded, 1.0f) &&
           std::fabs(bounded.votes[0] - 1.0f) < 1e-5f &&
           std::fabs(bounded.votes[1] - 1.0f) < 1e-5f,
       "the bounded batch still produces exact votes");

    // Applying a CDF never crosses light sets.
    std::vector<LightTableEntry> table(3);
    table[0].cdf = table[1].cdf = table[2].cdf = 0.0f;
    ok(light_votes_apply(votes, &table) &&
           table[0].cdf == votes.cdf[0] && table[2].cdf == 1.0f,
       "apply copies the rebuilt CDF");
    std::vector<LightTableEntry> wrong_size(2);
    ok(!light_votes_apply(votes, &wrong_size),
       "a mismatched light set is refused");
  }

  // ── S1a renders: small scenes are byte-identical, 16 lights vote ────────
  {
    Scene small = dark_demo();
    Item* a = add_scene_light(&small, "PointLight", "Small A", &err);
    set_channel(a, "position", ccolor({0.0, 3.0, 3.0}));
    set_channel(a, "intensity", cfloat(30.0));
    Item* b = add_scene_light(&small, "PointLight", "Small B", &err);
    set_channel(b, "position", ccolor({2.0, 2.0, 2.0}));
    set_channel(b, "intensity", cfloat(20.0));

    std::vector<float> uniform_img;
    ok(render_scene(small, "", 4, &uniform_img, &err),
       "uniform small scene renders");
    Item* kern = small.find_first("KernelSettings");
    ok(kern != nullptr, "small scene has kernel settings");
    set_channel(kern, "light.sampling", cstring("ai"));
    std::vector<float> ai_small;
    ok(render_scene(small, "", 4, &ai_small, &err),
       "ai small scene renders");
    ok(ai_small == uniform_img,
       "below the vote threshold ai and uniform are byte-identical");

    // 16-light vote scene (dark_demo carries a sun, so the vote table has
    // 17 entries and clears the threshold). Built fresh per render because
    // Scene's id index points into its own items.
    auto make_vote_scene = [&]() {
      Scene scene = dark_demo();
      for (int i = 0; i < kLightVoteMinLights; ++i) {
        Item* light = add_scene_light(&scene, "PointLight",
                                      "Vote " + std::to_string(i), &err);
        ok(light != nullptr, "vote scene light");
        const double a_ring = double(i) * 0.61803398875 * 2.0 * M_PI;
        set_channel(light, "position",
                    ccolor({std::cos(a_ring) * 2.5, 2.5 + 0.15 * i,
                            std::sin(a_ring) * 2.5}));
        set_channel(light, "intensity", cfloat(20.0));
      }
      set_channel(scene.find_first("KernelSettings"), "light.sampling",
                  cstring("ai"));
      return scene;
    };
    Scene big = make_vote_scene();
    RenderOptions opt;
    opt.spp = 8;
    opt.resolution_over = "32x24";
    std::vector<float> ai_big;
    RenderStats stats;
    ok(render_core(big, opt, &ai_big, &stats, &err), "16-light vote render");
    ok(stats.light_sampling == "ai", "stats name the vote path");
    ok(stats.light_vote_updates == 1, "one CDF rebuild between phases");
    ok(stats.light_vote_observations > 0, "the vote ring saw observations");
    ok(stats.light_vote_dropped == 0, "a small batch does not overflow");
    for (float v : ai_big) ok(std::isfinite(v), "vote pixels are finite");

    // Repeated updates (S1b): a 16-spp render rebuilds the CDF at the
    // 4-spp warm-up boundary and at each later 4-spp batch boundary that
    // still has samples behind it (samples 8 and 12; the final batch end
    // at 16 has no query samples left to serve).
    {
      Scene rep = make_vote_scene();
      RenderOptions ropt;
      ropt.spp = 16;
      ropt.resolution_over = "32x24";
      std::vector<float> rep_img;
      RenderStats rep_stats;
      ok(render_core(rep, ropt, &rep_img, &rep_stats, &err),
         "16-light repeated vote render");
      ok(err.empty(), "repeated vote render error empty");
      ok(rep_stats.light_sampling == "ai", "repeated stats name the vote path");
      ok(rep_stats.light_vote_updates == 3,
         "one CDF rebuild per batch boundary");
      ok(rep_stats.light_vote_observations > 0,
         "repeated batches keep voting");
      for (float v : rep_img) ok(std::isfinite(v), "repeated vote pixels finite");
    }

    // Frozen updates: `light.ai_update` off still rebuilds once at the
    // warm-up boundary (the ai CDF is not the uniform power table), then
    // stops collecting, so a longer render reports exactly one update.
    {
      Scene frozen = make_vote_scene();
      set_channel(frozen.find_first("KernelSettings"), "light.ai_update",
                  cbool(false));
      RenderOptions ropt;
      ropt.spp = 16;
      ropt.resolution_over = "32x24";
      std::vector<float> frozen_img;
      RenderStats frozen_stats;
      ok(render_core(frozen, ropt, &frozen_img, &frozen_stats, &err),
         "16-light frozen vote render");
      ok(err.empty(), "frozen vote render error empty");
      ok(frozen_stats.light_sampling == "ai",
         "frozen stats still name the vote path");
      ok(frozen_stats.light_vote_updates == 1,
         "frozen CDF rebuilds only at the warm-up boundary");
      Scene uniform_big = make_vote_scene();
      set_channel(uniform_big.find_first("KernelSettings"), "light.sampling",
                  cstring("uniform"));
      std::vector<float> uniform_big_img;
      RenderStats uniform_stats;
      ok(render_core(uniform_big, ropt, &uniform_big_img, &uniform_stats, &err),
         "16-light uniform reference renders");
      ok(frozen_img != uniform_big_img,
         "the frozen ai CDF still differs from the power table");
    }

    // An unknown mode fails loudly instead of falling back.
    Scene bad = dark_demo();
    set_channel(bad.find_first("KernelSettings"), "light.sampling",
                cstring("bogus"));
    EnginePlan bad_plan;
    std::string bad_err;
    build_engine_plan(bad, "", &bad_plan, &bad_err);
    ok(!bad_err.empty() &&
           bad_err.find("light.sampling") != std::string::npos,
       "an unknown sampling mode is a plan error");

    // An out-of-range update strength fails loudly too.
    Scene bad_strength = dark_demo();
    set_channel(bad_strength.find_first("KernelSettings"),
                "light.ai_update_strength", cfloat(0.0));
    EnginePlan strength_plan;
    std::string strength_err;
    build_engine_plan(bad_strength, "", &strength_plan, &strength_err);
    ok(!strength_err.empty() &&
           strength_err.find("ai_update_strength") != std::string::npos,
       "zero update strength is a plan error");
  }

  std::printf("lighting_smoke: PASS (%d checks)\n", g_checks);
  return 0;
}
