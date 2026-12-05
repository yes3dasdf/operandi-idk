# 26 — Imported material library

**Status:** landed 2026-10-28. Importer + committed `library/example2.json`;
core reader/instancer; CLI census; File → Import Shader Library… and the
Library tab.
**Sources:** `15-lxo-node-import.md` (the scene translation contract and the
File-menu pattern), `../architecture/02-scene-and-graph.md` (one graph store),
`01-ui.md` (pane model), `02-node-editor.md` (the closed port table), and the
Spectral OCS2 graphs in `example2.orbx`.

An `.orbx` package usually carries standalone material graphs beside the
scene: the shader library. `tools/import_shader_library.py` translates those
graphs into one JSON file. This page defines the consumer contract: strict
validation, deterministic merge, and instantiation of one entry into the live
document.

## 1. Why a catalog, not a second store

The scene document remains the only graph store (`architecture/02` §2). A
library is a **read-only catalog of scene-shaped subgraphs**:

- the importer writes local item ids and links; nothing references the live
  scene;
- adding an entry copies its items/links into the scene with fresh ids;
- the live fingerprint sees an ordinary document edit, so the standing timer
  restarts the render through the same path as a graph link edit;
- the catalog itself is app state, not document state. It survives scene
  imports in the session but is not serialized into `.mrx`.

This is deliberately not an asset browser or a second material system. It
turns an `.orbx` shader library into the same `Material`/texture/auxiliary
items the plan already evaluates.

## 2. Data contract

Fresh importer output (`library/example2.json`) has this shape:

```json
{
  "format": "tetopath-material-library",
  "version": 1,
  "source": {
    "file": "example2.orbx",
    "importer": "tetopath-import-shader-library",
    "assetMode": "constant"
  },
  "entries": [
    {
      "id": "example2/Aluminum",
      "name": "Aluminum",
      "root": 1,
      "source": {
        "file": "example2.orbx",
        "graph": "165",
        "graphName": "Aluminum",
        "rootType": "UniversalMaterial"
      },
      "items": [
        {
          "id": 1,
          "name": "Aluminum",
          "type": "Material",
          "channels": {
            "model": {"type": "string", "v": "Metal"},
            "albedo": {"type": "color", "v": [0.5, 0.5, 0.5]},
            "roughness": {"type": "float", "v": 0.893706},
            "specular": {"type": "float", "v": 1.0},
            "ior": {"type": "float", "v": 1.0},
            "transmission": {"type": "float", "v": 0.0}
          }
        }
      ],
      "links": [],
      "report": {
        "translated": [],
        "approximations": [],
        "unsupported": [],
        "unresolvedAssets": []
      }
    }
  ]
}
```

Rules enforced by `MaterialLibrary::parse_from_text`:

| Check | Failure |
|---|---|
| top level is an object, `format` is `tetopath-material-library` | wrong format |
| `version == 1` | unsupported version |
| `entries` is an array; entry `id`/`name` are non-empty; ids are unique | malformed catalog |
| entry `root` exists and is a `Material` | no material root |
| item ids are positive, unique within the entry; item `type` is non-empty | malformed item |
| each channel has `type` and `v`, and `v` matches the type | malformed channel |
| every link endpoint exists inside the entry; channels are non-empty | dangling link |
| `report` rows are objects; `unresolvedAssets` keeps `path` | malformed report |

Channel types are the scene set: `bool`, `int`, `float`, `percent`, `string`,
`color` (three numbers), and `vec3` (three numbers). Unknown names are a hard
error, not a silently dropped channel. `preview` and `translated` rows are
informational and may be ignored by the reader.

A merged file uses a `sources` array instead of the singular `source`. Sources
are deduplicated by `(file, assetMode)`; entries are keyed by `id`. An entry may
also carry an optional `icon` string: an absolute preview-image path supplied by
the importer (doc 33 §3.1). It is display metadata only and is not consulted by
instancing or plan resolution.

### 2.1 Assets

`--assets constant` (the default, and what the app uses) folds embedded images
to representative constants and records each source path under
`report.unresolvedAssets`. Every entry is then renderable without decoding the
vendor archive. `--assets reference` keeps `TexImage.file` pointing at the
package path and is only useful once an asset-extraction layer exists; a
`TexImage` with a path that cannot be resolved is a loud plan error.

### 2.2 Detail maps

B3 requires tangent-space detail maps to sample UVs. Spectral `bump`/`normal`
inputs without a projection pin use UV; an explicit object/XYZ projection has
no native detail-space equivalent, so the importer folds it to `UV` and records
a `projection` approximation. Color/roughness textures keep their object/UV
projection as before. This is why `Car_Paint_Clear_Coat`'s turbulence bump
instantiates and resolves instead of failing the plan.

## 3. Instancing

`instantiate_library_entry(scene, entry, out, err)`:

1. validates the entry and every link before touching the document;
2. allocates `max(existing item id) + 1` upward in item order;
3. copies each item with the new id, replacing the root's name with a unique
   material name (`Aluminum`, `Aluminum 2`, …);
4. adds `libraryEntry = entry.id` and `librarySource = entry.source_file` to
   the root so the app can label an entry as already present;
5. remaps and appends the links, then rebuilds the scene index.

A failure leaves the scene and its fingerprint untouched. The function does
not start a render; the caller/environment owns the document edit. The app
reloads the canvas and lets the live pass restart, matching a link edit.

`library_entry_present(scene, id)` is the UI's "Added" predicate. It scans the
root's `libraryEntry` channel, so renaming or copying a material node does not
invent a new catalog identity.

Adding the same entry twice is allowed (the second name gets a suffix): the
catalog is a source of graph fragments, not a uniqueness constraint on the
document.

### 3.1 Assignment (docs/design/32 §3)

`assign_library_entry_to_shape(scene, library, entry_id, shape_id, out, err)`
is the one-call path behind drag-and-drop:

1. rejects a missing entry, a missing target, or a target whose type is not
   `Sphere`/`Plane`/`MeshRef` before touching the document;
2. reuses the live root when `library_root_for_entry()` finds one, otherwise
   instantiates the entry and reports `instantiated = true`;
3. removes every existing link into `{shape, "material"}` and reports
   `replaced = true` when one existed, so a drop replaces the assignment
   instead of stacking links;
4. appends `Material.output → {shape, "material"}`.

The shape's inline `material`/`materialId` fallbacks are left in place: linked
wins, so the drop is authoritative, but removing it would destroy the authored
fallback. `library_root_for_entry()` returns the first live root for
an entry id (0 when absent) and is also the app's "reuse, do not duplicate"
query.

## 4. App surface

The right pane gains a third tab beside Kernel and Camera:

```
┌───────────────────────────────┬──────────────────┐
│ progressive render            │ Kernel │ Camera │
│                               │ Library          │
├───────────────────────────────┤                  │
│ node graph                    │ material list    │
└───────────────────────────────┴──────────────────┘
```

**File → Import Shader Library…** (`⌘⇧L`) opens an Spectral `.orbx` package, a
MaterialX `.mtlx` document, or an existing library `.json`:

- `.orbx` runs the bundled `tools/import_shader_library.py` in a background
  `NSTask` with `-o <staging> --assets constant`, then loads the result;
- `.mtlx` runs `import_materialx_file` through the pinned MaterialX 1.39.5
  Core/Format libraries and maps the `standard_surface` slice (doc 33);
- `.json` is read directly;
- the translated file lands under
  `~/Library/Application Support/tetopath/libraries/`, so a read-only source
  directory never blocks the menu;
- the Library tab is selected and its header reports material, approximation,
  unsupported, and unresolved-asset counts.

The tab lists one row per entry: name, model, item count, report counts, and
**Add** (or **Assign** once the entry is in the document). **Add all missing**
appends every catalog entry not already in the document. The tab's **Import
Library…** button is the same path as the menu.

Rows are drag sources (`com.tetopath.library-entry`): dropping one on a shape
in the 3D view calls `assign_library_entry_to_shape`, so the material is
instantiated on first use and linked to that shape. A drop on empty space or a
non-shape is refused with status text; the target is never guessed.

**Add** and **Assign** use the same target rule as a drop: when exactly one
shape is selected, the button links the material to it (Add instantiates on
first use, Assign reuses the live root and replaces the shape's `material`
link). Without a single selected shape, Add appends the graph fragment and the
status line asks for a shape; Assign reports the same requirement. The row
never becomes a dead disabled "Added" button — an entry already in the document
stays assignable.

Selecting Library leaves the bar's focused section unchanged; the Library tab
itself is not a bar item.

The bottom bar has a **Materials** button (doc 24 §2.1) that opens a transient
thumbnail palette: one tile per catalog entry, rendered as a material ball with
the name underneath. Tiles are click-to-apply and drag sources on the same
assignment path as a Library row. The palette does not change the active
settings section.

### 4.1 Rendered previews

Previews are real renders, not a second shading path. Each missing thumbnail
builds a deterministic studio scene with `build_library_preview_scene`
(`include/tetopath/library.h`): camera, key sun, sky, one unit sphere, and the
entry's own graph linked to the sphere. A background `RenderSupervisor` renders
it at 128×128/16 spp on Metal; a `Metal` failure leaves the tile on its neutral
placeholder and never substitutes a CPU image or a fake shading swatch.

A catalog entry may instead carry a document-supplied `icon` (MaterialX
import, doc 33 §3.1). That image is loaded directly and the entry is skipped by
the preview job; a missing icon was already reported at import, so the entry
falls back to the rendered ball.

Each finished PNG is published to both catalog views — the Library tab's rows
and the transient Materials palette — as it lands. The final pass reconciles the
list once more so a row created mid-render cannot stay on the neutral
placeholder until the next manual reload.

The cache lives under
`~/Library/Application Support/tetopath/library-thumbs/<catalog-hash>/`, where
`<catalog-hash>` is FNV-1a over the library file bytes. Re-importing a changed
catalog therefore gets a fresh directory; an unchanged catalog reuses the PNGs.
The **Previews** toggle in the Library header defaults on and persists as
`tetopath.library.previews`.

## 5. CLI

The headless path uses the same core reader:

```sh
tetopath library library/example2.json
tetopath library library/example2.json --add scene.mrx -o scene-with-materials.mrx
```

The first form prints one line per entry (id, model, item/report counts). The
second parses the scene, appends every entry not already present, and writes
the result through the normal deterministic scene writer. This is the
scriptable form of **Add all missing**.

The translator itself remains:

```sh
python3 tools/import_shader_library.py example2.orbx
python3 tools/import_shader_library.py example2.orbx --assets reference
python3 tools/import_shader_library.py example2.orbx --merge --list
```

## 6. Gates

`tests/library_smoke.cpp` — **348 checks**:

- loads the committed `library/example2.json`: 22 entries, one source, 90+
  approximation rows, one unsupported row, 21 unresolved image paths;
- every entry has a unique id/name, a `Material` root, and internal links;
- instantiates all 22 entries into the material showcase, checks appended item
  and link counts, unique material names, the `libraryEntry` provenance
  channel, presence lookup, fingerprint change, and plan resolution for every
  root;
- instantiates one entry twice and resolves the suffixed duplicate;
- dumps and reparses the whole library, including item types, integer/float
  channels, multi-item links, and the UV detail projection;
- parses a synthetic library with typed channels and verifies a linked constant
  albedo resolves through the instance;
- merges a library and checks id replacement and source deduplication;
- rejects wrong format/version, missing/duplicate roots and items, dangling
  links, empty ids/channels, unknown channel types, wrong color arity, wrong
  value kinds, and duplicate entry ids;
- verifies a refused instantiation is atomic (no items, no fingerprint change);
- assigns an entry to a shape, checks the link direction and plan resolution,
  replaces the assignment with a second entry (exactly one material link),
  reuses an existing root for another shape without appending items, preserves
  the inline fallback, and refuses non-shape/unknown targets atomically.

The importer, the committed JSON, and the app are also exercised by
`sh build.sh --test` (the library gate runs with the shader gates) and by the
CLI census above. The Library tab itself is a manual gate: import
`example2.orbx`, add one material, link it to a shape, and confirm the live
title restarts; repeat with live off and confirm the status says so. Drag a row
onto a shape and confirm the same restart plus exactly one `material` link.

## 7. Limits

- The catalog is in-memory for the session; it is not written into `.mrx` and
  does not reload at launch.
- Embedded images are not decoded. The default constant policy keeps entries
  renderable but loses the source texture; `--assets reference` is an explicit
  future-assets path, not a working image import.
- No node deletion, duplication, or undo. Add is append-only; removing an
  added material still requires a future delete command.
- Previews are cached PNGs keyed by catalog bytes; a material edit outside the
  importer does not invalidate them, and a failed Metal preview stays a neutral
  placeholder. Preview cost is one 128×128 render per missing entry, run in the
  background, not part of the scene render.
- Assignment targets an object, not a component: vertex/edge/face selection
  does not create a per-face material override.
- A drop is not yet one undo step (docs/design/32 I1.1), and dragging over a
  target does not highlight the object (I1.2).
- The importer's approximations remain approximations (gradient ramps, falloff,
  turbulence, folded multiply/mix inputs). The report is the truth; the UI
  surfaces the first reason in the row tooltip.
