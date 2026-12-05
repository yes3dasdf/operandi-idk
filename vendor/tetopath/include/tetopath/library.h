// tetopath — imported material library (Spectral ORBX shader library).
//
// `tools/import_shader_library.py` translates the standalone material graphs
// inside an `.orbx` package into one JSON file. This module is the portable
// consumer: it validates that file and instantiates one entry (a `Material`
// plus its texture/auxiliary items) into the live scene with fresh ids.
//
// A library is *not* a second scene store. It is a catalog of scene-shaped
// subgraphs that the app appends to the document through the normal scene
// edit path; the live fingerprint then restarts the render (docs/design/26).
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "tetopath/scene.h"

namespace tetopath {

inline constexpr const char* kLibraryFormat = "tetopath-material-library";
inline constexpr int kLibraryVersion = 1;

// One named source package folded into a merged library. `file` is the path
// the importer saw; `asset_mode` is the importer's policy ("constant" or
// "reference"). Sources are deduplicated by (file, assetMode).
struct LibrarySource {
  std::string file;
  std::string importer;
  std::string asset_mode;
};

// One importer report row. The library UI shows counts and the first reason;
// the full text stays available for logs/tests.
struct LibraryNote {
  std::string name;
  std::string feature;
  std::string reason;
};

// One material entry: local item ids (the importer's ids, root normally 1)
// and links between those ids. Nothing here references the live scene yet.
struct LibraryEntry {
  std::string id;    // stable "<package>/<material name>" identity
  std::string name;  // display/material name in the source graph
  uint64_t root = 0; // local id of the `Material` item
  std::string source_file;
  std::string source_graph;
  std::string source_graph_name;
  std::string source_root_type;
  // Optional preview image supplied by the source document (docs/design/33
  // "Icons"). Absolute, resolved at import. When empty the app renders a
  // material ball instead; an icon never changes shading or plan resolution.
  std::string icon;
  std::vector<Item> items;
  std::vector<Link> links;
  std::vector<LibraryNote> approximations;
  std::vector<LibraryNote> unsupported;
  std::vector<LibraryNote> unresolved_assets;

  const Item* root_item() const;
};

struct MaterialLibrary {
  std::vector<LibrarySource> sources;
  std::vector<LibraryEntry> entries;

  // Strict reader for the importer's JSON. It rejects a wrong format/version,
  // duplicate ids, missing roots, dangling links, and malformed channel
  // records; a file that passes this can be instantiated without surprises.
  bool parse_from_text(const std::string& text, std::string* err);
  std::string dump_to_text() const;  // deterministic, for tests/export

  const LibraryEntry* find(const std::string& id) const;
  size_t approximation_count() const;
  size_t unsupported_count() const;
  size_t unresolved_asset_count() const;
};

// Reads a library JSON file (the parser above owns validation).
bool load_library_file(const std::string& path, MaterialLibrary* out,
                       std::string* err);

// Merges `incoming` into `dst`: entries are replaced by id, sources are
// deduplicated by (file, assetMode). The result keeps `dst`'s entry order for
// existing ids and appends new ids, so unrelated imports do not reshuffle the
// visible catalog.
void merge_library(MaterialLibrary* dst, const MaterialLibrary& incoming);

struct LibraryInstance {
  // local item id -> live scene item id
  std::map<uint64_t, uint64_t> ids;
  uint64_t root = 0;  // live id of the instantiated Material
};

// Appends every item and link of `entry` to `scene`, remapping the local ids
// to fresh ones (max existing id + 1 in item order). The root material gets a
// unique name (suffix " 2", " 3", ...) and a `libraryEntry` string channel so
// the app can tell which catalog entries are already present. The caller owns
// the document edit: this function does not start a render.
//
// Returns false and leaves the scene untouched on a malformed entry.
bool instantiate_library_entry(Scene* scene, const LibraryEntry& entry,
                               LibraryInstance* out, std::string* err);

// True when an item in `scene` carries `libraryEntry == entry_id`.
bool library_entry_present(const Scene& scene, const std::string& entry_id);

// The live Material root of an already-instantiated entry, or 0. Used by the
// app to reuse a catalog material instead of adding a duplicate (docs/design/32
// §3). When an entry was instantiated more than once, the first root wins.
uint64_t library_root_for_entry(const Scene& scene, const std::string& entry_id);

// Outcome of one drag-and-drop assignment (docs/design/32 §3).
struct LibraryAssignment {
  uint64_t root = 0;          // live id of the assigned Material
  uint64_t shape = 0;         // live id of the receiving shape
  bool instantiated = false;  // the entry was appended on this call
  bool replaced = false;      // a previous link into the shape was removed
};

// Drag-and-drop assignment: link `library[entry_id].output` into
// `{shape_id, "material"}`. The entry is instantiated on first use and reused
// afterwards. A missing entry, a missing/non-shape target, or a link source
// that cannot resolve is a loud error; on failure the scene is untouched.
//
// The shape's inline `material`/`materialId` fallbacks are preserved: linked
// wins, so the new link is authoritative while the authored fallback remains
// available if the link is removed later.
bool assign_library_entry_to_shape(Scene* scene, const MaterialLibrary& library,
                                   const std::string& entry_id,
                                   uint64_t shape_id, LibraryAssignment* out,
                                   std::string* err);

// Studio scene for one catalog entry (docs/design/26 §4.1): camera, key sun,
// sky, one unit sphere at the origin, and the entry's graph linked
// `Material.output → {sphere, "material"}`. Built with the normal instancer,
// so a preview is what assignment would put in the document, not a separate
// shading path. Deterministic and asset-free. On failure `out` is untouched.
bool build_library_preview_scene(const LibraryEntry& entry, Scene* out,
                                 std::string* err);

}  // namespace tetopath
