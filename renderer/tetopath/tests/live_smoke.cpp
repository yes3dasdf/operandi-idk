// tetopath — Phase 5 live-pass gate: fingerprint stability, diff classification,
// string-channel coverage, baseline advance, scene cloning, and cooperative
// render cancellation.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/live.h"
#include "tetopath/render.h"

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

bool has(const std::vector<uint64_t>& ids, uint64_t id) {
  for (uint64_t v : ids)
    if (v == id) return true;
  return false;
}

tetopath::Channel make_string(const std::string& v) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kString;
  c.s = v;
  return c;
}

tetopath::Channel make_float(double v) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kFloat;
  c.f = v;
  return c;
}

tetopath::Channel make_int(long long v) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kInt;
  c.i = v;
  return c;
}

tetopath::Channel make_color(Vec3 v) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kColor;
  c.v = v;
  return c;
}

bool same_domains(const SceneFingerprint& a, const SceneFingerprint& b) {
  return a.geometry_hash == b.geometry_hash &&
         a.placement_hash == b.placement_hash &&
         a.shading_hash == b.shading_hash && a.camera_hash == b.camera_hash &&
         a.lights_hash == b.lights_hash && a.settings_hash == b.settings_hash &&
         a.post_hash == b.post_hash &&
         a.resolution_hash == b.resolution_hash &&
         a.unknown_hash == b.unknown_hash;
}

}  // namespace

int main() {
  Scene scene = make_demo_scene();
  Item* kernel = scene.find_first("KernelSettings");
  Item* camera = scene.find_first("Camera");
  ok(kernel != nullptr, "demo has kernel settings");
  ok(camera != nullptr, "demo has a camera");
  const uint64_t camera_id = camera->id;

  // 1 — the fold is stable and non-trivial.
  const SceneFingerprint base = fingerprint_scene(scene);
  const SceneFingerprint again = fingerprint_scene(scene);
  ok(base.hash != 0, "fingerprint is non-zero");
  ok(base.hash == again.hash, "fingerprint is stable");
  ok(base.items.size() == scene.items.size(), "one item fold per item");
  ok(base.items.front().hash == fingerprint_item(scene.items.front()),
     "item fold matches the per-item API");
  ok(base.items.front().id == scene.items.front().id, "item order is preserved");

  // 2 — LiveWatch primes without reporting the initial state as a change.
  LiveWatch watch(scene);
  LiveDiff d = watch.poll(scene);
  ok(!d.changed, "first poll after construction is quiet");
  ok(d.summary().empty(), "quiet diff has an empty summary");
  d = watch.poll(scene);
  ok(!d.changed, "unchanged scene is quiet");

  // 3 — a numeric camera edit is a modified item, not links/outputs.
  Scene edited = clone_scene(scene);
  camera = edited.find_first("Camera");
  camera->channel("position") = [&] {
    tetopath::Channel c;
    c.type = tetopath::Channel::kColor;
    c.v = Vec3{3.0, 1.2, 4.5};
    return c;
  }();
  d = watch.poll(edited);
  ok(d.changed, "camera edit changes the fingerprint");
  ok(!d.links_changed && !d.outputs_changed && !d.version_changed,
     "camera edit is item-local");
  ok(has(d.modified, camera->id), "camera is reported modified");
  ok(d.added.empty() && d.removed.empty(), "camera edit adds/removes nothing");
  ok(d.summary().find("item#2") != std::string::npos,
     "summary names the camera id");
  ok(!watch.poll(edited).changed, "baseline advances after a change");

  // 4 — one ulp in a float is a change (no epsilon in the live pass).
  Scene ulp = clone_scene(scene);
  kernel = ulp.find_first("KernelSettings");
  Channel& strength = kernel->channel("adaptiveStrength");
  strength.type = Channel::kPercent;
  strength.f = std::nextafter(0.33, 1.0);
  ok(fingerprint_scene(ulp).hash != base.hash, "one-ulp float edit is detected");

  // 5 — string channels are folded (the observed reference gap).
  Scene strings = clone_scene(scene);
  strings.find_first("KernelSettings")->channel("display") = make_string("ACES");
  const SceneFingerprint string_fp = fingerprint_scene(strings);
  ok(string_fp.hash != base.hash, "string-channel edit is detected");
  ok(base.links_hash == string_fp.links_hash, "string edit leaves links untouched");

  // 6 — booleans and ints are folded too.
  Scene flags = clone_scene(scene);
  flags.find_first("KernelSettings")->channel("adaptive") = [&] {
    Channel c;
    c.type = Channel::kBool;
    c.b = false;
    return c;
  }();
  ok(fingerprint_scene(flags).hash != base.hash, "bool edit is detected");

  // 7 — item add/remove are classified by id.
  Scene added = clone_scene(scene);
  added.add(99, "Sphere", "extra");
  added.rebuild_index();
  LiveWatch add_watch(scene);
  d = add_watch.poll(added);
  ok(d.changed && has(d.added, 99), "added item is reported");
  ok(d.modified.empty() && d.removed.empty(), "addition modifies nothing");

  Scene removed = clone_scene(scene);
  const uint64_t removed_id = removed.items.back().id;
  removed.items.pop_back();
  removed.rebuild_index();
  LiveWatch remove_watch(scene);
  d = remove_watch.poll(removed);
  ok(d.changed && has(d.removed, removed_id), "removed item is reported");
  ok(d.added.empty() && d.modified.empty(), "removal adds nothing");

  // 8 — links and outputs are separate components.
  Scene linked = clone_scene(scene);
  Link l;
  l.from = {kernel->id, "spp"};
  l.to = {camera->id, "fov"};
  linked.links.push_back(l);
  d = LiveWatch(scene).poll(linked);
  ok(d.changed && d.links_changed, "link insertion is a links change");
  ok(d.modified.empty() && d.added.empty(), "link insertion modifies no item");

  Scene output = clone_scene(scene);
  Output o;
  o.name = "main";
  o.file_path = "build/live.exr";
  o.has_passes = true;
  OutputPass p;
  p.channel = "normal";
  p.file_path = "build/live_normal.exr";
  o.passes.push_back(p);
  output.outputs.push_back(o);
  d = LiveWatch(scene).poll(output);
  ok(d.changed && d.outputs_changed, "output extension is an outputs change");
  ok(d.summary().find("outputs") != std::string::npos, "summary reports outputs");

  // 9 — item order is part of the fold (find_first depends on it).
  Scene reordered = clone_scene(scene);
  std::swap(reordered.items[0], reordered.items[1]);
  reordered.rebuild_index();
  d = LiveWatch(scene).poll(reordered);
  ok(d.changed && d.items_reordered, "reorder is reported as order");
  ok(d.modified.empty() && d.added.empty() && d.removed.empty(),
     "reorder is not misreported as an item edit");

  // 10 — chained changes summarize without losing a component.
  LiveWatch many(scene);
  Scene both = clone_scene(linked);
  both.outputs.push_back(o);
  d = many.poll(both);
  ok(d.changed && d.links_changed && d.outputs_changed,
     "combined links+outputs change keeps both flags");
  ok(d.summary().find("links") != std::string::npos &&
         d.summary().find("outputs") != std::string::npos,
     "combined summary names both components");

  // 11 — document round-trip preserves the fold (parser order is stable).
  Scene parsed;
  std::string err;
  ok(parsed.parse_from_text(scene.dump_to_text(), &err), "demo parses back");
  ok(fingerprint_scene(parsed).hash == base.hash,
     "dump/parse preserves the fingerprint");

  // 12 — clone_scene detaches storage and rebuilds the id index.
  Scene clone = clone_scene(scene);
  const Item* cloned_cam = clone.get(camera_id);
  ok(cloned_cam != nullptr, "clone index resolves ids");
  ok(cloned_cam == clone.find_first("Camera"), "clone index points into the clone");
  ok(cloned_cam != scene.get(camera_id), "clone owns its items");
  clone.find_first("Camera")->channel("position") = make_float(0.0);
  ok(scene.find_first("Camera")->channel("position").type == Channel::kColor,
     "mutating the clone leaves the source untouched");
  ok(fingerprint_scene(clone).hash != base.hash,
     "clone mutation changes only the clone fingerprint");

  // 13 — LM1 category classification (docs/design/59 §4.2/§5). Every fixture
  // must isolate exactly the domains the edit touched; the classifier must
  // return the expected bit(s), plan candidate, and film verdict.
  {
    Scene live = make_demo_scene();
    Item& mesh = live.add(77, "MeshRef", "mesh");
    mesh.channel("meshFile") = make_string("cube.obj");
    mesh.channel("position") = make_color({0.0, 0.0, 0.0});
    mesh.channel("rotation") = make_color({0.0, 0.0, 0.0});
    mesh.channel("scale") = make_color({1.0, 1.0, 1.0});
    mesh.channel("subdivisionLevel") = make_int(0);
    Item& mystery = live.add(88, "MysteryNode", "mystery");
    mystery.channel("value") = make_float(1.0);
    // An OslSdf (teto's Vertigon export) with the full PlanSdf field schema.
    Item& sdf = live.add(91, "OslSdf", "vertigon");
    sdf.channel("boundsMin") = make_color({-1.2, -1.2, -1.2});
    sdf.channel("boundsMax") = make_color({1.2, 1.2, 1.2});
    sdf.channel("epsilon") = make_float(0.001);
    sdf.channel("maxSteps") = make_int(128);
    sdf.channel("maxDistance") = make_float(100.0);
    sdf.channel("power") = make_float(8.0);
    sdf.channel("iterations") = make_int(10);
    sdf.channel("center") = make_color({0.0, 0.0, 0.0});
    sdf.channel("scale") = make_float(1.0);
    sdf.channel("bailout") = make_float(2.0);
    sdf.channel("materialTag") = make_string("Paint");
    live.rebuild_index();
    const SceneFingerprint fp0 = fingerprint_scene(live);

    auto classify = [&](const Scene& edited) {
      return classify_live_update(fp0, fingerprint_scene(edited));
    };

    // Camera: no geometry, shading, placement, light, settings, or post bit.
    {
      Scene edited = clone_scene(live);
      edited.find_first("Camera")->channel("position") = make_color({1, 2, 3});
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.hash != fp0.hash, "camera edit changes the combined fold");
      ok(fp.camera_hash != fp0.camera_hash, "camera edit sets the camera domain");
      ok(fp.geometry_hash == fp0.geometry_hash &&
             fp.placement_hash == fp0.placement_hash &&
             fp.shading_hash == fp0.shading_hash &&
             fp.lights_hash == fp0.lights_hash &&
             fp.settings_hash == fp0.settings_hash &&
             fp.post_hash == fp0.post_hash,
         "camera edit leaves content domains untouched");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kCamera, "camera edit classifies as camera only");
      ok(d.plan == PlanScope::kCamera && d.film == FilmScope::kReset,
         "camera candidate keeps the plan and resets the film");
      const LiveDiff diff = diff_fingerprint(fp0, fp);
      ok(diff.bits == LiveBit::kCamera && diff.decision.plan == PlanScope::kCamera,
         "LiveDiff carries the camera decision");
    }

    // Camera-only restart with an identical document fold.
    {
      LiveOptions options;
      options.camera_only = true;
      const LiveDecision d = classify_live_update(fp0, fp0, options);
      ok(d.bits == LiveBit::kCamera, "camera-only job sets the camera bit");
      ok(d.plan == PlanScope::kCamera && d.film == FilmScope::kReset,
         "camera-only job keeps the plan and resets the film");
    }

    // Transient navigation is the same plan/film decision but a distinct
    // observation bit, so the status can separate a document camera edit from
    // a viewport drag (docs/design/59 §4.2).
    {
      LiveOptions options;
      options.camera_only = true;
      options.navigation = true;
      const LiveDecision d = classify_live_update(fp0, fp0, options);
      ok(d.bits == LiveBit::kNavigation,
         "navigation job sets the navigation bit");
      ok(d.plan == PlanScope::kCamera && d.film == FilmScope::kReset,
         "navigation job keeps the plan and resets the film");
    }

    // Material edit on a shape's inline channels: shading only.
    {
      Scene edited = clone_scene(live);
      edited.find_first("Sphere")->channel("color") = make_color({0.1, 0.2, 0.3});
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.shading_hash != fp0.shading_hash,
         "material edit sets the shading domain");
      ok(fp.geometry_hash == fp0.geometry_hash &&
             fp.placement_hash == fp0.placement_hash &&
             fp.lights_hash == fp0.lights_hash,
         "material edit leaves geometry/placement/lights untouched");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kShading, "material edit classifies as shading only");
      ok(d.plan == PlanScope::kShading && d.film == FilmScope::kReset,
         "shading candidate resets the film");
    }

    // MaterialX document locators fold by content. Live exports write each
    // export's materials.mtlx into its own directory, so the absolute path
    // changes while the graph does not; that must not dirty shading.
    {
      namespace fs = std::filesystem;
      const std::string stem =
          "tetopath-live-doc-" + std::to_string(::getpid());
      const fs::path doc_a = fs::temp_directory_path() / (stem + "-a.mtlx");
      const fs::path doc_b = fs::temp_directory_path() / (stem + "-b.mtlx");
      {
        std::ofstream out(doc_a);
        out << "<materialx version=\"1.39\"/>\n";
      }
      {
        std::ofstream out(doc_b);
        out << "<materialx version=\"1.39\"/>\n";
      }
      auto with_document = [&](const fs::path& path, uint64_t id) {
        Scene scene = clone_scene(live);
        Item& material = scene.add(id, "Material", "DocMat");
        material.channel("materialxDocument") = make_string(path.string());
        material.channel("model") = make_string("Specular");
        return scene;
      };
      const SceneFingerprint fp_a =
          fingerprint_scene(with_document(doc_a, 900));
      const SceneFingerprint fp_b =
          fingerprint_scene(with_document(doc_b, 900));
      ok(fp_a.shading_hash == fp_b.shading_hash,
         "equal MaterialX contents fold equally across export directories");
      ok(fp_a.hash == fp_b.hash,
         "whole-scene fingerprint ignores the MaterialX locator");

      {
        std::ofstream out(doc_b, std::ios::trunc);
        out << "<materialx version=\"1.39\"><node name=\"rough\"/></materialx>\n";
      }
      const SceneFingerprint fp_changed =
          fingerprint_scene(with_document(doc_b, 900));
      ok(fp_changed.shading_hash != fp_a.shading_hash,
         "MaterialX content edits still dirty shading");

      std::error_code ignored;
      fs::remove(doc_a, ignored);
      fs::remove(doc_b, ignored);
    }

    // Transform-only edit on a MeshRef: placement only.
    {
      Scene edited = clone_scene(live);
      edited.get(77)->channel("position") = make_color({0.5, 0.0, 0.0});
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.placement_hash != fp0.placement_hash,
         "transform edit sets the placement domain");
      ok(fp.geometry_hash == fp0.geometry_hash &&
             fp.shading_hash == fp0.shading_hash,
         "transform edit leaves geometry/shading untouched");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kPlacement,
         "transform edit classifies as placement only");
      ok(d.plan == PlanScope::kPlacement && d.film == FilmScope::kReset,
         "placement candidate resets the film");
    }

    // Geometry edit on a MeshRef: geometry only.
    {
      Scene edited = clone_scene(live);
      edited.get(77)->channel("subdivisionLevel") = make_int(1);
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.geometry_hash != fp0.geometry_hash,
         "subdivision edit sets the geometry domain");
      ok(fp.placement_hash == fp0.placement_hash &&
             fp.shading_hash == fp0.shading_hash,
         "subdivision edit leaves placement/shading untouched");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kGeometry, "geometry edit classifies as geometry");
      ok(d.plan == PlanScope::kFull && d.full_reason != nullptr,
         "geometry is full at first with a reason");
    }

    // Light edit.
    {
      Scene edited = clone_scene(live);
      edited.find_first("SunLight")->channel("intensity") = make_float(9.0);
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.lights_hash != fp0.lights_hash, "sun edit sets the light domain");
      ok(fp.geometry_hash == fp0.geometry_hash &&
             fp.shading_hash == fp0.shading_hash,
         "sun edit leaves geometry/shading untouched");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kLight, "sun edit classifies as light only");
      ok(d.plan == PlanScope::kLights && d.film == FilmScope::kReset,
         "light candidate resets the film");
    }

    // Exposure and display are post, not transport settings.
    {
      Scene exposure = clone_scene(live);
      exposure.find_first("KernelSettings")->channel("exposure") = make_float(2.0);
      const SceneFingerprint fp = fingerprint_scene(exposure);
      ok(fp.post_hash != fp0.post_hash, "exposure sets the post domain");
      ok(fp.settings_hash == fp0.settings_hash,
         "exposure leaves transport settings untouched");
      const LiveDecision d = classify(exposure);
      ok(d.bits == LiveBit::kPost, "exposure classifies as post only");
      ok(d.plan == PlanScope::kNone && d.film == FilmScope::kKeep,
         "post candidate keeps plan and film");

      Scene display = clone_scene(live);
      display.find_first("KernelSettings")->channel("display") = make_string("ACES");
      const LiveDecision d2 = classify(display);
      ok(d2.bits == LiveBit::kPost, "display classifies as post only");
    }

    // WarpRgb is a post item (PFX-3): editing it classifies as post only,
    // not kForce from the unknown bucket it used to fall into.
    {
      Scene warp = clone_scene(live);
      Item& item = warp.add(920, "WarpRgb", "warpRgb");
      item.channel("amount") = make_float(0.4);
      item.channel("warpBlue") = make_float(4.0);
      warp.rebuild_index();
      const SceneFingerprint warp_before = fingerprint_scene(warp);
      Scene warp_edited = clone_scene(warp);
      warp_edited.find_first("WarpRgb")->channel("amount") = make_float(1.0);
      const SceneFingerprint fp = fingerprint_scene(warp_edited);
      ok(fp.post_hash != warp_before.post_hash, "warp edit sets the post domain");
      ok(fp.unknown_hash == warp_before.unknown_hash,
         "warp edit stays out of the unknown domain");
      const LiveDecision d = classify_live_update(warp_before, fp);
      ok(d.bits == LiveBit::kPost, "warp edit classifies as post only");
      ok(d.plan == PlanScope::kNone && d.film == FilmScope::kKeep,
         "warp post candidate keeps plan and film");
    }

    // R4: a cheap (post) edit never downgrades a plan change when co-edited.
    // A shading edit beside an exposure change still restarts via the LM3
    // partial path; the transport settings bit beside a post bit still
    // forces the full path.
    {
      Scene edited = clone_scene(live);
      edited.find_first("KernelSettings")->channel("exposure") =
          make_float(2.0);
      edited.find_first("Sphere")->channel("albedo") =
          make_color({0.9f, 0.2f, 0.2f});
      const LiveDecision d = classify(edited);
      ok((uint32_t(d.bits) & uint32_t(LiveBit::kShading)) != 0,
         "exposure co-edited with shading keeps the shading bit");
      ok(d.plan == PlanScope::kFull && d.film == FilmScope::kReset &&
             std::string(d.full_reason) == "multiple plan domains changed",
         "a cheap co-edit never downgrades a plan change");

      Scene kernel = clone_scene(live);
      kernel.find_first("KernelSettings")->channel("exposure") =
          make_float(2.0);
      kernel.find_first("KernelSettings")->channel("maxDepth") = make_int(4);
      const LiveDecision d2 = classify(kernel);
      ok(d2.plan == PlanScope::kFull &&
             std::string(d2.full_reason) == "kernel settings changed transport",
         "exposure co-edited with a transport knob is a full restart");

      // The honesty table: giClamp is NOT in the pin class until the
      // continuation parity is measured (upgradesplan R4 deferred half).
      // The demo kernel already pins giClamp=true, so the edit flips it.
      Scene clamp = clone_scene(live);
      clamp.find_first("KernelSettings")->channel("giClamp") = [] {
        tetopath::Channel c;
        c.type = tetopath::Channel::kBool;
        c.b = false;
        return c;
      }();
      const LiveDecision d3 = classify(clamp);
      ok(d3.plan == PlanScope::kFull,
         "giClamp stays in the restart class pending measurement");
    }

    // A kernel setting that changes transport is settings, not post.
    {
      Scene edited = clone_scene(live);
      edited.find_first("KernelSettings")->channel("maxDepth") = make_int(4);
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.settings_hash != fp0.settings_hash,
         "kernel transport setting sets the settings domain");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kSettings, "kernel transport setting is settings");
      ok(d.plan == PlanScope::kFull, "settings forces a full plan");
    }

    // Document resolution channel.
    {
      Scene edited = clone_scene(live);
      edited.find_first("KernelSettings")->channel("resolution") =
          make_string("320x200");
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.resolution_hash != fp0.resolution_hash,
         "resolution channel sets the resolution domain");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kResolution, "resolution classifies as resolution");
      ok(d.plan == PlanScope::kFull && d.full_reason != nullptr,
         "resolution is full at first with a reason");
    }

    // Host extent change with an identical document fold.
    {
      LiveOptions options;
      options.before_extent = {48, 36};
      options.after_extent = {64, 48};
      const LiveDecision d = classify_live_update(fp0, fp0, options);
      ok(d.bits == LiveBit::kResolution, "extent change sets the resolution bit");
      ok(d.plan == PlanScope::kFull && d.full_reason != nullptr,
         "extent change is a full update with a reason");
    }

    // Outputs have no image effect: output only, keep the plan and film.
    {
      Scene edited = clone_scene(live);
      Output o;
      o.name = "main";
      o.file_path = "build/live.exr";
      edited.outputs.push_back(o);
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kOutput, "output edit classifies as output only");
      ok(d.plan == PlanScope::kNone && d.film == FilmScope::kKeep,
         "output edit keeps plan and film");
    }

    // Unknown item type or channel forces a full rebuild.
    {
      Scene edited = clone_scene(live);
      edited.get(88)->channel("value") = make_float(2.0);
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.unknown_hash != fp0.unknown_hash,
         "unknown item edit sets the unknown domain");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kForce, "unknown item classifies as force");
      ok(d.plan == PlanScope::kFull && d.full_reason != nullptr,
         "unknown item is full with a reason");
    }

    // OslSdf (Vertigon) field channels are geometry, never unknown, and the
    // field `scale` must not masquerade as a placement transform.
    {
      Scene edited = clone_scene(live);
      edited.get(91)->channel("power") = make_float(6.0);
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.unknown_hash == fp0.unknown_hash,
         "OslSdf field edit stays out of the unknown fold");
      ok(fp.geometry_hash != fp0.geometry_hash,
         "OslSdf field edit sets the geometry domain");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kGeometry, "OslSdf field edit classifies as geometry");
      ok(d.plan == PlanScope::kFull && d.film == FilmScope::kReset,
         "OslSdf geometry edit is a full rebuild with a reason");
    }
    {
      Scene edited = clone_scene(live);
      edited.get(91)->channel("scale") = make_float(1.6);
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kGeometry,
         "OslSdf field scale is geometry, not placement");
    }
    {
      Scene edited = clone_scene(live);
      edited.get(91)->channel("maxSteps") = make_int(192);
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kGeometry, "OslSdf maxSteps classifies as geometry");
    }
    {
      Scene edited = clone_scene(live);
      edited.get(91)->channel("materialTag") = make_string("Default");
      const SceneFingerprint fp = fingerprint_scene(edited);
      ok(fp.shading_hash != fp0.shading_hash &&
             fp.geometry_hash == fp0.geometry_hash,
         "OslSdf materialTag edit sets the shading domain only");
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kShading && d.partial_eligible,
         "OslSdf materialTag edit is shading and partial-eligible");
    }

    // Link topology is conservative until it has its own domain split.
    {
      Scene edited = clone_scene(live);
      Link l;
      l.from = {5, "output"};
      l.to = {6, "roughness"};
      edited.links.push_back(l);
      const LiveDecision d = classify(edited);
      ok(d.bits == LiveBit::kForce, "link change classifies as force");
    }

    // Whole-document comparison: each edit still changes the historical fold.
    {
      auto edit_fold = [&](auto&& edit) {
        Scene edited = clone_scene(live);
        edit(edited);
        return fingerprint_scene(edited);
      };
      const SceneFingerprint camera_fp = edit_fold([](Scene& s) {
        s.find_first("Camera")->channel("position") = make_color({1, 2, 3});
      });
      const SceneFingerprint shading_fp = edit_fold([](Scene& s) {
        s.find_first("Sphere")->channel("color") = make_color({0.1, 0.2, 0.3});
      });
      const SceneFingerprint placement_fp = edit_fold([](Scene& s) {
        s.get(77)->channel("position") = make_color({0.5, 0.0, 0.0});
      });
      const SceneFingerprint light_fp = edit_fold([](Scene& s) {
        s.find_first("SunLight")->channel("intensity") = make_float(9.0);
      });
      const SceneFingerprint* folds[] = {&camera_fp, &shading_fp,
                                         &placement_fp, &light_fp};
      for (const SceneFingerprint* fp : folds) {
        ok(fp->hash != fp0.hash, "legacy whole-document hash still changes");
        ok(!same_domains(*fp, fp0), "each edit touches a domain");
      }
    }

    // Stable names for status/tests.
    ok(std::string(plan_scope_name(PlanScope::kShading)) == "shading",
       "plan scope names are stable");
    ok(std::string(film_scope_name(FilmScope::kKeep)) == "keep",
       "film scope names are stable");
    ok(live_bits_name(LiveBit::kShading | LiveBit::kLight) == "shading|light",
       "bit names are stable and ordered");
  }

  // 13 — the shared control gate: cancel is terminal, pause blocks and wakes.
  {
    RenderControl free_gate;
    ok(free_gate.checkpoint(), "a fresh gate does not block");

    RenderControl paused;
    paused.pause();
    ok(paused.paused(), "pause sets the flag");
    std::atomic<bool> returned{false};
    std::atomic<bool> result{false};
    std::thread waiter([&] {
      result.store(paused.checkpoint());
      returned.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    ok(!returned.load(), "checkpoint blocks while paused");
    paused.resume();
    waiter.join();
    ok(returned.load() && result.load(), "resume releases the checkpoint");

    RenderControl blocked;
    blocked.pause();
    std::atomic<bool> blocked_returned{false};
    std::atomic<bool> blocked_result{true};
    std::thread blocked_waiter([&] {
      blocked_result.store(blocked.checkpoint());
      blocked_returned.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    ok(!blocked_returned.load(), "cancel test starts blocked");
    blocked.cancel();
    blocked_waiter.join();
    ok(blocked_returned.load() && !blocked_result.load(),
       "cancel wakes a paused checkpoint with false");
  }

  // 14 — render cancellation is cooperative and reported, not a crash.
  RenderOptions opt;
  opt.spp = 1;
  opt.resolution_over = "8x8";
  std::vector<float> img;
  RenderStats stats;
  std::string render_err;
  RenderControl cancelled;
  cancelled.cancel();
  ok(!render_core(scene, opt, &img, &stats, &render_err, nullptr, &cancelled),
     "pre-cancelled render fails");
  ok(render_err == "render cancelled", "cancel error is explicit");
  ok(cancelled.cancelled(), "cancel is sticky");
  RenderControl normal;
  ok(render_core(scene, opt, &img, &stats, &render_err, nullptr, &normal),
     "an uncancelled gate renders normally");
  ok(render_err.empty(), "normal render clears the error");

  std::printf("live_smoke: PASS (%d checks)\n", checks);
  return 0;
}
