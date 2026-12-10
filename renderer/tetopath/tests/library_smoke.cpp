// tetopath — imported shader-library gate: strict JSON parsing, report
// preservation, deterministic dump/round-trip, merge, and scene instancing.
// Contract: docs/design/26-material-library.md
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "tetopath/demo.h"
#include "tetopath/library.h"
#include "tetopath/live.h"
#include "tetopath/material.h"
#include "tetopath/plan.h"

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

bool parses(const std::string& text, MaterialLibrary* out, std::string* err) {
  return out->parse_from_text(text, err);
}

bool rejects(const std::string& text, const char* what) {
  MaterialLibrary library;
  std::string err;
  if (library.parse_from_text(text, &err)) {
    std::printf("FAIL: accepted malformed library: %s\n", what);
    std::exit(1);
  }
  ok(!err.empty(), "malformed library reports an error");
  return true;
}

std::string synthetic_library() {
  return R"({
  "format": "tetopath-material-library",
  "version": 1,
  "source": {
    "file": "synthetic.orbx",
    "importer": "tetopath-import-shader-library",
    "assetMode": "constant"
  },
  "entries": [
    {
      "id": "synthetic/Mat",
      "name": "Mat",
      "root": 1,
      "source": {
        "file": "synthetic.orbx",
        "graph": "7",
        "graphName": "Mat",
        "rootType": "UniversalMaterial"
      },
      "items": [
        {
          "id": 1,
          "name": "Mat",
          "type": "Material",
          "channels": {
            "model": {"type": "string", "v": "Specular"},
            "albedo": {"type": "color", "v": [0.5, 0.4, 0.3]},
            "roughness": {"type": "float", "v": 0.25},
            "ior": {"type": "float", "v": 1.5},
            "transmission": {"type": "float", "v": 0.0}
          }
        },
        {
          "id": 2,
          "name": "Tint",
          "type": "TexConstant",
          "channels": {
            "value": {"type": "color", "v": [0.2, 0.3, 0.4]},
            "projection": {"type": "string", "v": "UV"}
          }
        }
      ],
      "links": [
        {"from": {"node": 2, "channel": "output"},
         "to": {"item": 1, "channel": "albedo"}}
      ],
      "report": {
        "approximations": [
          {"name": "Tint", "feature": "test", "reason": "kept as a constant"}
        ],
        "unsupported": [],
        "unresolvedAssets": [
          {"name": "Tint", "path": "assets/tint.tif"}
        ]
      }
    }
  ]
})";
}

}  // namespace

int main() {
  // 1 — the committed example library parses and keeps its report truth.
  MaterialLibrary library;
  std::string err;
  ok(load_library_file("library/example2.json", &library, &err),
     "example2 material library loads");
  ok(library.entries.size() == 22, "example2 has 22 material entries");
  ok(library.sources.size() == 1, "example2 has one source package");
  ok(library.sources[0].file == "example2.orbx", "source file is example2.orbx");
  ok(library.sources[0].asset_mode == "constant",
     "committed library uses constant asset fallbacks");
  ok(library.approximation_count() > 0, "approximations are preserved");
  ok(library.unsupported_count() == 1, "one unsupported source channel remains");
  ok(library.unresolved_asset_count() == 21,
     "21 embedded image references are recorded");

  std::set<std::string> ids;
  for (const LibraryEntry& entry : library.entries) {
    ok(!entry.id.empty() && !entry.name.empty(), "entry id and name are set");
    ok(ids.insert(entry.id).second, "entry ids are unique");
    const Item* root = entry.root_item();
    ok(root && root->type == "Material", "entry root is a Material");
    ok(root->find("model") != nullptr, "entry root carries a model");
    for (const Link& link : entry.links) {
      ok(entry.root_item() != nullptr, "entry has a root before checking links");
      bool from_found = false, to_found = false;
      for (const Item& item : entry.items) {
        from_found = from_found || item.id == link.from.id;
        to_found = to_found || item.id == link.to.id;
      }
      ok(from_found && to_found, "entry links stay inside its item set");
    }
  }
  ok(library.find("example2/Aluminum") != nullptr, "entry lookup by id works");
  ok(library.find("example2/Missing") == nullptr, "unknown entry lookup is null");

  // 2 — instantiate every entry into a real scene and resolve each material.
  Scene scene = make_material_scene();
  const uint64_t before_hash = fingerprint_scene(scene).hash;
  const size_t before_items = scene.items.size();
  const size_t before_links = scene.links.size();
  size_t added_items = 0, added_links = 0;
  std::set<std::string> material_names;
  for (const LibraryEntry& entry : library.entries) {
    LibraryInstance instance;
    ok(instantiate_library_entry(&scene, entry, &instance, &err),
       "library entry instantiates into the scene");
    ok(instance.root != 0 && scene.get(instance.root) != nullptr,
       "instance reports a live root id");
    const Item* root = scene.get(instance.root);
    ok(root->type == "Material", "instance root is a Material");
    ok(material_names.insert(root->name).second,
       "instanced material names are unique");
    const Channel* source = root->find("libraryEntry");
    ok(source && source->type == Channel::kString && source->s == entry.id,
       "instanced root records its library entry id");
    ok(library_entry_present(scene, entry.id),
       "presence helper finds the instantiated entry");

    PlanMaterial material;
    ok(resolve_material(scene, *root, &material, &err),
       "instanced material resolves through the plan");
    added_items += entry.items.size();
    added_links += entry.links.size();
  }
  ok(scene.items.size() == before_items + added_items,
     "every entry item is appended");
  ok(scene.links.size() == before_links + added_links,
     "every entry link is remapped and appended");
  ok(fingerprint_scene(scene).hash != before_hash,
     "instancing changes the live fingerprint");

  // 3 — a second copy gets a unique name and keeps the same entry identity.
  const LibraryEntry* aluminum = library.find("example2/Aluminum");
  ok(aluminum != nullptr, "Aluminum entry is available");
  LibraryInstance second;
  ok(instantiate_library_entry(&scene, *aluminum, &second, &err),
     "the same entry can be instantiated twice");
  const Item* second_root = scene.get(second.root);
  ok(second_root->name != "Aluminum" &&
         second_root->name.rfind("Aluminum ", 0) == 0,
     "duplicate material names get a numeric suffix");
  PlanMaterial duplicate_material;
  ok(resolve_material(scene, *second_root, &duplicate_material, &err),
     "the uniquely named duplicate still resolves");

  // 4 — deterministic dump and round-trip preserve the catalog and types.
  {
    MaterialLibrary round;
    const std::string dumped = library.dump_to_text();
    ok(round.parse_from_text(dumped, &err), "dumped library parses back");
    ok(round.entries.size() == library.entries.size(),
       "round-trip keeps the entry count");
    ok(round.sources.size() == library.sources.size(),
       "round-trip keeps the source count");
    ok(round.approximation_count() == library.approximation_count(),
       "round-trip keeps approximation rows");
    ok(round.unsupported_count() == library.unsupported_count(),
       "round-trip keeps unsupported rows");
    ok(round.unresolved_asset_count() == library.unresolved_asset_count(),
       "round-trip keeps unresolved asset rows");
    ok(round.dump_to_text() == dumped, "dump is deterministic");

    const LibraryEntry* before = library.find("example2/Car_Paint_Clear_Coat");
    const LibraryEntry* after = round.find("example2/Car_Paint_Clear_Coat");
    ok(before && after, "multi-item entry survives round-trip");
    ok(before->items.size() == after->items.size(), "item count survives");
    ok(before->links.size() == after->links.size(), "link count survives");
    const Item* noise = nullptr;
    for (const Item& item : after->items)
      if (item.id == 2) noise = &item;
    ok(noise && noise->type == "TexNoise", "texture item type survives");
    const Channel* projection = noise->find("projection");
    ok(projection && projection->type == Channel::kString &&
           projection->s == "UV",
       "detail-texture projection survives round-trip");
    const Channel* gain = noise->find("gain");
    ok(gain && gain->type == Channel::kFloat && std::fabs(gain->f - 0.5) < 1e-9,
       "float channel type and value survive");
    const Channel* octaves = noise->find("octaves");
    ok(octaves && octaves->type == Channel::kInt && octaves->i >= 1,
       "int channel type survives");
  }

  // 5 — strict parsing and typed channels.
  {
    MaterialLibrary synthetic;
    ok(parses(synthetic_library(), &synthetic, &err),
       "synthetic library parses");
    ok(synthetic.entries.size() == 1, "synthetic has one entry");
    ok(synthetic.entries[0].approximations.size() == 1,
       "synthetic approximation row is kept");
    ok(synthetic.entries[0].unresolved_assets.size() == 1,
       "synthetic asset row is kept");
    ok(synthetic.entries[0].unresolved_assets[0].reason == "assets/tint.tif",
       "asset path is preserved as the note reason");
    const Channel* model = synthetic.entries[0].root_item()->find("model");
    ok(model && model->type == Channel::kString && model->s == "Specular",
       "root channels keep their types");

    Scene target;
    LibraryInstance instance;
    ok(instantiate_library_entry(&target, synthetic.entries[0], &instance, &err),
       "synthetic entry instantiates into an empty scene");
    ok(target.items.size() == 2 && target.links.size() == 1,
       "instancing appends items and the remapped link");
    PlanMaterial material;
    ok(resolve_material(target, *target.get(instance.root), &material, &err),
       "synthetic material resolves");
    ok(material.texture.kind == kTextureConstant &&
           std::fabs(material.texture.color_a.x - 0.2) < 1e-9 &&
           std::fabs(material.texture.color_a.z - 0.4) < 1e-9,
       "linked constant albedo resolves through the instance");
    ok(material.roughness == 0.25, "inline roughness survives instancing");

    // Merge replaces an existing id and deduplicates the source package.
    MaterialLibrary merged = synthetic;
    MaterialLibrary incoming = synthetic;
    incoming.entries[0].name = "Renamed";
    merge_library(&merged, incoming);
    ok(merged.entries.size() == 1, "merge replaces an entry by id");
    ok(merged.entries[0].name == "Renamed", "merge keeps the incoming entry");
    ok(merged.sources.size() == 1, "merge deduplicates the source package");
  }

  // 6 — malformed libraries fail with a diagnostic, never a partial scene.
  {
    std::string text = synthetic_library();
    auto replace_once = [](std::string value, const std::string& from,
                           const std::string& to) {
      const size_t at = value.find(from);
      if (at != std::string::npos) value.replace(at, from.size(), to);
      return value;
    };
    rejects("{}", "empty object");
    rejects(replace_once(text, "tetopath-material-library", "wrong-format"),
            "wrong format tag");
    rejects(replace_once(text, "\"version\": 1", "\"version\": 2"),
            "unsupported version");
    rejects(replace_once(text, "\"entries\": [", "\"entries\": 3, \"x\": ["),
            "entries is not an array");
    rejects(replace_once(text, "\"id\": \"synthetic/Mat\"", "\"id\": \"\""),
            "empty entry id");
    rejects(replace_once(text, "\"root\": 1", "\"root\": 9"),
            "root item is missing");
    rejects(replace_once(text, "\"type\": \"Material\"",
                         "\"type\": \"TexNoise\""),
            "root item is not a Material");
    rejects(replace_once(text, "\"id\": 2,\n          \"name\": \"Tint\"",
                         "\"id\": 1,\n          \"name\": \"Tint\""),
            "duplicate item id");
    rejects(replace_once(text, "\"node\": 2", "\"node\": 8"),
            "link source does not exist");
    rejects(replace_once(text, "\"item\": 1", "\"item\": 8"),
            "link target does not exist");
    rejects(replace_once(text, "\"type\": \"float\"", "\"type\": \"double\""),
            "unknown channel type");
    rejects(replace_once(text, "[0.2, 0.3, 0.4]", "[0.2, 0.3]"),
            "color with the wrong component count");
    rejects(replace_once(text, "\"v\": \"Specular\"", "\"v\": 1"),
            "string channel with a numeric value");
    std::string duplicate = text;
    const size_t entries_at = duplicate.find("\"entries\": [");
    const size_t entries_end = duplicate.rfind("  ]\n}");
    if (entries_at != std::string::npos && entries_end != std::string::npos) {
      const size_t content_at = entries_at + std::string("\"entries\": [").size();
      const std::string content =
          duplicate.substr(content_at, entries_end - content_at);
      duplicate = duplicate.substr(0, entries_end) + "," + content +
                  duplicate.substr(entries_end);
    }
    rejects(duplicate, "duplicate entry id");

    MaterialLibrary missing;
    ok(!load_library_file("library/does_not_exist.json", &missing, &err),
       "missing library file fails");
    ok(!err.empty(), "missing file reports an error");

    Scene target = make_material_scene();
    const size_t items_before = target.items.size();
    const uint64_t hash_before = fingerprint_scene(target).hash;
    MaterialLibrary broken_library;
    ok(parses(synthetic_library(), &broken_library, &err),
       "synthetic library reparses for the atomicity check");
    LibraryEntry broken = broken_library.entries[0];
    broken.root = 99;
    LibraryInstance instance;
    ok(!instantiate_library_entry(&target, broken, &instance, &err),
       "malformed hand-built entry is refused");
    ok(target.items.size() == items_before, "refused instantiation is atomic");
    ok(fingerprint_scene(target).hash == hash_before,
       "refused instantiation leaves the fingerprint unchanged");
  }

  // 7 — drag-and-drop assignment (docs/design/32 §3).
  {
    Scene target;
    target.add(1, "Sphere", "sphere");
    target.add(2, "Plane", "floor");
    target.add(3, "Material", "inline");
    target.rebuild_index();
    const uint64_t shape_id = 1;
    target.get(shape_id)->channel("material").type = Channel::kString;
    target.get(shape_id)->channel("material").s = "gold";
    ok(target.link_into({shape_id, "material"}) == nullptr,
       "shape starts without a material link");

    LibraryAssignment first;
    ok(assign_library_entry_to_shape(&target, library, "example2/Aluminum",
                                     shape_id, &first, &err),
       "a library entry assigns to a shape");
    ok(first.instantiated && !first.replaced && first.root != 0,
       "first assignment instantiates the entry");
    ok(first.shape == shape_id, "assignment reports the receiving shape");
    ok(library_root_for_entry(target, "example2/Aluminum") == first.root,
       "the live root is discoverable by entry id");

    const Link* link = target.link_into({shape_id, "material"});
    ok(link && link->from.id == first.root && link->from.ch == "output",
       "the drop adds Material.output -> shape.material");
    const Channel* fallback = target.get(shape_id)->find("material");
    ok(fallback && fallback->type == Channel::kString && fallback->s == "gold",
       "the inline fallback is preserved under the link");

    PlanMaterial expected;
    ok(resolve_material(target, *target.get(first.root), &expected, &err),
       "the assigned material resolves");
    PlanMaterial assigned;
    ok(resolve_shape_material(target, *target.get(shape_id), Vec3{}, &assigned,
                              &err),
       "the shape resolves through the assigned link");
    ok(assigned.model == expected.model &&
           std::fabs(assigned.albedo.x - expected.albedo.x) < 1e-12 &&
           std::fabs(assigned.roughness - expected.roughness) < 1e-12,
       "the shape plan matches the assigned material");

    // A second drop replaces the assignment instead of stacking links.
    LibraryAssignment second;
    ok(assign_library_entry_to_shape(&target, library,
                                     "example2/Car_Paint_Clear_Coat",
                                     shape_id, &second, &err),
       "a second entry assigns to the same shape");
    ok(second.instantiated && second.replaced,
       "the second drop instantiates and replaces");
    size_t material_links = 0;
    for (const Link& candidate : target.links)
      if (candidate.to.id == shape_id && candidate.to.ch == "material")
        ++material_links;
    ok(material_links == 1, "a shape keeps exactly one material link");
    const Link* replaced_link = target.link_into({shape_id, "material"});
    ok(replaced_link && replaced_link->from.id == second.root,
       "the replacement points at the new entry");

    // Reusing an entry does not duplicate it.
    const size_t items_before = target.items.size();
    LibraryAssignment reuse;
    ok(assign_library_entry_to_shape(&target, library, "example2/Aluminum",
                                     2, &reuse, &err),
       "an already-present entry assigns to another shape");
    ok(!reuse.instantiated && !reuse.replaced && reuse.root == first.root,
       "reuse keeps the existing root and adds no items");
    ok(target.items.size() == items_before, "reuse does not append items");
    ok(target.link_into({2, "material"}) != nullptr,
       "the second shape gets its own link");

    // Invalid targets fail loudly and atomically.
    const uint64_t hash_before = fingerprint_scene(target).hash;
    const size_t links_before = target.links.size();
    LibraryAssignment refused;
    ok(!assign_library_entry_to_shape(&target, library, "example2/Aluminum", 3,
                                      &refused, &err),
       "a Material item is refused as a drop target");
    ok(!err.empty(), "the non-shape refusal explains itself");
    ok(!assign_library_entry_to_shape(&target, library, "example2/Missing",
                                      shape_id, &refused, &err),
       "an unknown entry is refused");
    ok(!assign_library_entry_to_shape(&target, library, "example2/Aluminum",
                                      999, &refused, &err),
       "an unknown shape is refused");
    ok(fingerprint_scene(target).hash == hash_before &&
           target.links.size() == links_before,
       "refused assignments leave the document untouched");
  }

  // 8 — thumbnail preview scene (docs/design/26 §4.1).
  {
    const LibraryEntry* aluminum = library.find("example2/Aluminum");
    ok(aluminum != nullptr, "preview entry exists");
    const size_t entry_items = aluminum ? aluminum->items.size() : 0;

    Scene preview;
    ok(build_library_preview_scene(*aluminum, &preview, &err),
       "preview scene builds");
    const Item* ball = preview.find_first("Sphere");
    ok(ball && ball->name == "materialBall",
       "preview has the material ball");
    ok(ball && ball->find("center") && ball->find("radius"),
       "the ball has a center and radius");
    ok(preview.find_first("Camera") && preview.find_first("SunLight") &&
           preview.find_first("SkyLight"),
       "preview is a lit studio scene");
    ok(preview.items.size() == entry_items + 5,
       "preview adds only the studio items");

    const Link* link = ball ? preview.link_into({ball->id, "material"}) : nullptr;
    ok(link != nullptr, "the ball is linked to the entry material");
    const Item* root = link ? preview.get(link->from.id) : nullptr;
    ok(root && root->type == "Material", "the link points at a Material");
    ok(root && root->find("libraryEntry") &&
           root->find("libraryEntry")->s == "example2/Aluminum",
       "the preview uses the catalog entry");

    PlanMaterial shaded;
    ok(ball && resolve_shape_material(preview, *ball, Vec3{}, &shaded, &err),
       "the preview ball resolves through the normal plan");
    ok(std::fabs(shaded.roughness - 0.893706) < 1e-9,
       "the preview shades the entry's material");

    Scene again;
    ok(build_library_preview_scene(*aluminum, &again, &err),
       "preview scene rebuilds");
    ok(fingerprint_scene(preview).hash == fingerprint_scene(again).hash,
       "preview scene is deterministic");
    ok(aluminum->items.size() == entry_items,
       "building a preview does not mutate the entry");
  }

  std::printf("library_smoke: %d checks\n", checks);
  return 0;
}
