# 45 - Add Node catalog and library assets

**Status:** landed 2026-10-30.
**Scope owner:** `include/tetopath/node_catalog.h`,
`src/core/node_catalog.cpp`, `library/nodes/teto_node_catalog.xml`,
`src/teto/tetopath/tetopath_nodes_window.cpp`,
`src/teto/tetopath/tetopath_render_window.cpp`.
**Tests:** `tests/node_catalog_smoke.cpp`, `tests/nodegraph_smoke.cpp`,
`tests/meshio_smoke.cpp`, `tests/library_smoke.cpp`.

The Teto Nodes pane is a view over the render snapshot, not a second scene
store. Add Node therefore has to answer a different question from the canvas:
*what can be appended to the document right now?* This document covers the
catalog that answers it, the authored overlay it writes into, and how the real
meshes and shaders under `library/` become renderable subchains.

---

## 1. Catalog is authoring data, not document data

`library/nodes/teto_node_catalog.xml` is a small, strict XML file. It is not
part of a saved scene and it never names a live scene id.

```xml
<node-catalog format="tetopath-node-catalog" version="1" label="Add Node">
  <group id="geometry" label="Geometry">
    <entry id="prim-sphere" label="Sphere">
      <node id="sphere" type="Sphere" name="Sphere">
        <channel name="center" type="vec3" value="0 1 0"/>
        <channel name="radius" type="float" value="1"/>
      </node>
    </entry>
    <chain id="chain-metal-noise" label="Metal + Noise Roughness">
      <node id="noise" type="TexNoise" name="Noise Roughness"/>
      <node id="material" type="Material" name="Noisy Metal"/>
      <link from="noise" to="material" to-channel="roughness"/>
    </chain>
  </group>
</node-catalog>
```

* `group` nests arbitrarily; the label is the ImGui menu label.
* `entry` creates one node, or routes a specialised action through `command`
  (for example `command="import-mesh"`, `accept=".obj,.gltf,.glb"`,
  `subdivision="2"`, `smooth="false"`).
* `chain` creates several nodes plus the links between them. `local_id` values
  are chain-local and are remapped to fresh scene ids on instantiation.
* `enabled="false"` entries stay visible with a `reason`. A family the renderer
  cannot evaluate is never an enabled placebo control.
* `source` is provenance shown in the tooltip.

`NodeCatalog::parse_from_text` is strict on purpose: wrong format/version,
unknown elements, duplicate ids, dangling link endpoints, malformed channel
values, and an enabled entry with neither nodes nor a command all fail with a
line number. `dump_to_text` is deterministic so the round-trip is a gate.

`library/nodes/teto_node_catalog.xml` documents the static vocabulary. The real
library assets are **not** duplicated there; they are generated at runtime (see
section 4), so the XML does not have to know absolute repository paths and the two
sources cannot drift into duplicate Add Node menus.

---

## 2. Instantiating a catalog entry

`TetopathNodesWindow::draw_add_node_menu` walks the loaded catalog. Picking an
enabled node/chain calls `TetopathRenderWindow::add_catalog_entry`:

1. Every template becomes a `tetopath::Item` with a fresh id above the bridge
   range.
2. Channels are copied by name and type. Every authored item gets
   `authored = true`.
3. Chain links are resolved by local id into live ids.
4. The batch goes through `commit_authored_nodes`.

`commit_authored_nodes` appends the items and links to the live snapshot,
rebuilds the index, and validates **every** link with `tetopath::can_link`. If
one link is refused (type mismatch, unknown endpoint, nested texture, cycle,
inert import channel) the whole edit is rolled back: a half-created chain can
never stay in the document. On success the batch is copied into the authored
overlay, `graph_generation_` advances, and the render restarts when it is
already running.

---

## 3. Authored overlay

The bridge rebuild remains authoritative. Authored items live in
`authored_items_` / `authored_links_` and are replayed by `apply_authored_nodes`
on every bridge rebuild. Their ids start at `0x8000000000000000`, above the
bridge range, so a rebuild can never collide with one. The overlay survives
lighting/material rebuilds and is cleared only when the active scene root is
replaced (`adopt_scene_root` -> `clear_authored_nodes`).

This is why Add Node can use the normal render path: the pane, the plan, and
the image all consume the same snapshot. There is no parallel node document to
keep in sync.

---

## 4. Library assets become concrete subchains

`TetopathNodesWindow::load_library_assets` scans the library once:

* **Shaders** -- `library/example2.json` (the committed Spectral/Procedural
  translation) plus the material documents under `library/matx`. Test suites
  and light documents are skipped. MaterialX documents are merged with
  `merge_library`, keyed by entry id.
* **Objects** -- every `.obj`, `.gltf`, and `.glb` under
  `library/scene-mesh`, excluding the generated `exports` tree.

All paths are made absolute at scan time. The app therefore resolves the same
assets whether it runs from the repository root, the build directory, or the
app bundle.

`build_library_catalog` then projects those assets into a generated catalog
shown under **Add Node > Integrations**:

| Group | Chain | Wired nodes |
|---|---|---|
| `Mesh IO (library)` | one per mesh file | `MeshFile -> MeshRef.meshFile`, plus a default `Material -> MeshRef.material`; OBJ files also get a Catmull-Clark level 2 variant |
| `Shaders (library) > Spectral / Procedural` | one per `example2.json` entry | the imported material subgraph and a preview `Sphere` linked from the root material |
| `Shaders (library) > MaterialX` | one per MaterialX entry | same shape, imported from `library/matx` |

Generated chains copy the library entry's items and links and remap its local
ids in the same way the authored overlay does. Preview spheres are offset in a
row so adding several shaders does not stack them at the origin.

The **Library** menu is the per-asset action view of the same data:

* **Shaders** -- apply to the selected `Sphere`/`Plane`/`MeshRef`, add with a
  preview sphere, or add on the library shader ball.
* **Objects** -- add a mesh subchain at level 0 or (for OBJ) level 2, or add the
  mesh with a chosen library shader in one atomic edit.

`TetopathRenderWindow::add_library_mesh` validates the file through
`tetopath::load_mesh` before anything touches the document, then authors
`MeshFile -> MeshRef`. When a material is supplied,
`append_library_material` copies that entry and links its root
`Material.output` to the new `MeshRef.material` in the same commit. Object and
shader arrive as one graph generation and one restart instead of two partial
edits. Shader-only assignment uses the same helper, so the two paths cannot
drift.

Shader entries can still be refused as a whole when their imported graph
contains a link the closed port table does not accept (for example an inert
Standard Surface channel). That is the intended honesty rule: the UI reports
the refusal instead of creating a chain the plan would ignore.

---

## 5. Gates

| Gate | What it pins |
|---|---|
| `node_catalog_smoke` | parser contract, round-trip, and the committed catalog: enabled entries have nodes/commands, chain links resolve, shipped chains and mesh IO are present |
| `nodegraph_smoke` | the closed port table (including `MeshFile -> MeshRef.meshFile`), link validation/replacement, unlink, and shape assignment |
| `meshio_smoke` | `MeshRef` plan resolution, transforms, subdivision, and glTF import |
| `library_smoke` | library JSON/TX strict readers, instantiation, and shape assignment |

`node_catalog_smoke` is linked and run by `./build.sh --test`.

---

## 6. Boundaries

* The static XML is vocabulary; runtime library content is generated. Adding an
  `Integrations` group to the XML would produce a second menu and is
  deliberately avoided.
* Add Node authors snapshot items, not teto scene objects. A library mesh is
  renderable because the plan resolves `MeshRef.meshFile`; it is not a host
  hierarchy edit.
* The overlay is cleared on scene replacement. Persisting an authored graph
  across documents is a document-format feature, not part of this slice.
