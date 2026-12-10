# 46 -- Host Shader Tree integration path

**Status:** P0-P4 landed 2026-10-30; P5 first slice landed 2026-11-04;
P5 Metal parity and layered golden landed 2026-11-04/05; P6-P7 proposed. P0-P3
are the evidence inventory, source IR, strict mapping catalog,
placeholder-free CLI, and the bundled importer path. P4 is the complete
read-only surface in `Teto Nodes`: `Graph`, `Shader Tree`, `Source`, and
`Coverage` tabs over the live snapshot, with report-backed status badges, the
"why inert?" inspector, evidence, and filters. P5 adds the native layer model
and compiler, scene format v2, the closed graph ports, the Metal per-hit layer
buffer, and a layered software golden; the layer-editor UI remains proposed.
**Sources:** the Host 17.1 Shader Tree analysis export
`analysis-Host171/shader_tree_writeup.csv` (57 structural rows; Host 17.1.1,
build 251515; kept outside the repository);
`the external host shader-tree inventory (README.md)` and its distilled
inventory; `15-lxo-node-import.md`, `17-lxo-node-integration.md`,
`19-proposed-integrations.md`, `45-add-node-catalog.md`.
**Code anchors:** `tools/import_lxo.py`, `include/tetopath/scene.h`,
`include/tetopath/nodegraph.h`, `include/tetopath/material.h`,
`include/tetopath/node_catalog.h`,
`src/teto/tetopath/tetopath_nodes_window.*`.

---

## 0. Summary

The Host Shader Tree is a **layer stack** (groups, layers, masks, blend,
opacity, effect assignment, shared-vs-local scope). tetopath is a **node graph**
with a flat scene document. The current importer flattens the first into the
second with a 1,980-line Python monolith and hardcoded translation tables. That
works for the fixture, but it loses the tree structure and cannot explain its
own gaps.

This page proposes a staged redesign with one invariant:

> **The native scene remains the single document.** The Shader Tree is a
> *source model* plus a *projection/compiler*, never a second editable store.
> In `Teto.app` the single document is the **Teto/teto scene**; the tetopath
> scene is its render projection (`47-teto-polygon-editor.md` section 2.1).

The path has five layers:

```
the external host shader-tree inventory/   evidence (P0)
        v
tools/host/shader_tree.py                       SourceTree IR (P1)
        v
library/host/shader_tree_map.json               source -> native catalog (P2)
        v
tools/host/translate.py                         IR + catalog -> .mrx + report (P2)
        v
src/teto/tetopath/                              Tree / Graph / Source / Coverage (P4)
```

P1-P4 are import and inspection work; they do not change the renderer. P5 adds
a native layer stack; P6 adds scope, light groups, and render outputs; P7 is
parity and quality.

---

## 1. Current state

### 1.1 Importer

`tools/import_lxo.py` reads LXOB, translates the node families the renderer can
consume, and emits an `.mrx` plus `<stem>.import.json`. The translation is
spread across module-level tables and branches:

- `NATIVE_NODE_TYPES`, `NATIVE_NODE_INPUTS`, `NATIVE_INPUT_CHANNELS`;
- `MATERIAL_LINK_CHANNELS`, `MATERIAL_INLINE_ONLY_CHANNELS`,
  `MATERIAL_INERT_CHANNELS`;
- `UNSUPPORTED_TYPES`, `PLACEHOLDER_ROLES`;
- `native_node_channels()`, `standard_surface_channels()`, `translate()`.

The importer preserves unsupported nodes as inert `SourceNode` placeholders
with their real edges (`docs/design/15` section 3.5). That is the right honesty rule.
What is missing is the **source-side structure** and a **machine-readable
mapping**: the report names what was translated, but not which source role,
which evidence row, or which future slice would unblock an inert node.

### 1.2 Document and graph

`Scene` is a flat list of `Item`s with typed channels and `Link`s
(`include/tetopath/scene.h`). `layout_graph()` projects it into a deterministic
canvas with a **closed port table** (`include/tetopath/nodegraph.h`).
`resolve_material()` turns a `Material` item into a backend-neutral
`PlanMaterial` (`include/tetopath/material.h`). There is no layer item, no
group item, and no tree-order channel.

### 1.3 Teto app

`TetopathNodesWindow` draws the graph, the Add Node catalog, and the Library
menu (`src/teto/tetopath/tetopath_nodes_window.*`). It is a view over the live
snapshot, not a second store. There is no Tree view, no Source view, and no
coverage report.

### 1.4 Evidence

The Shader Tree CSV lives outside the repo. The mapping in `import_lxo.py` and
the evidence in the CSV can drift, and nothing checks that every source family
has a stated status.

---

## 2. What the CSV is, and what it is not

The CSV is a **structural map**, not a decompiled body. It gives categories
(Core system, Commands, Node graph, Texture layers, Render outputs, Surface,
Presets/drop, UI, Runtime metrics, Pipeline, Viewport GL, Materials, Anim
graph), element names, command/symbol keys, addresses, and short string/structure
observations.

It is **not** a statement of Host's exact evaluation math. Group opacity, blend
order, mask compositing, and tree-order semantics remain **unverified** until a
fixture and a reference render pin them.

It is also not one feature. The rows split into four kinds:

| Kind | Belongs in | Never |
|---|---|---|
| Render semantics (`setEffect`, `setOpacity`, `setBlend`, `textureLayer`, `projType`) | native layer/texture model and `PlanMaterial` | a UI-only toggle |
| Editor commands (`new`, `group`, `rename`, `selectInstances`, `localize`) | Teto pane and document actions | `src/core` |
| View state (`useShaderTree`, `orgMode`, `viewport.shader`, `ShaderSelFilter`) | pane state | a scene channel |
| Pipeline/diagnostics (`imported shaders`, `numShaderEvals`, `PassPathTraceShaderTime`) | importer, coverage, diagnostics | the render plan |

The full role split is in
`the external host shader-tree inventory (host_shader_tree_inventory.csv)`.

---

## 3. Redesign thesis

Three rules drive every slice:

1. **One document.** The native scene is the only editable graph. The source
   tree is an import artifact and a view. If the app later edits a layer stack,
   those layers are native items that compile to `PlanMaterial`; they are not a
   parallel scene.
2. **Mapping is data.** Source type/channel -> native type/channel, support
   status, evidence, and simplification text live in one strict catalog. Code
   reads the catalog; it does not grow another `if type == ...` ladder.
3. **Every gap is named.** A source node is either `native`, `folded`, `inert`,
   `unsupported`, or `unverified`. The report, the CLI, and the app all read
   that one status. No silent approximation.

---

## 4. Layer 1 -- Evidence (P0)

**Status:** written 2026-10-30.

The observation folder contains:

- `README.md` -- what the CSV covers, the four-way classification, what is
  unverified, and the open questions.
- `host_shader_tree_inventory.csv` -- one row per role, with `teto_surface`,
  `support`, `slice`, and `notes`. It deliberately omits the external CSV's raw
  addresses and string-evidence columns; those stay in the read-only analysis
  workspace.

**Rule:** the inventory is structural evidence. It may name subsystem roles and
command vocabulary. It may not contain decompiled bodies, disassembly, vendor
assets, or a copied vendor identifier table.

**Gate:** every CSV category appears in the inventory; every inventory row has
a support status and a slice (or `defer`).

---

## 5. Layer 2 -- Source IR (P1)

Extract the parser and the translation model from `import_lxo.py` without
changing output.

```
tools/host/
  __init__.py
  lxob.py          container walk: IFF, chunks, CHNM, ITEM, geometry block
  shader_tree.py   SourceTree / SourceNode dataclasses + JSON
  translate.py     IR + catalog -> native scene
  report.py        report assembly
tools/import_lxo.py   thin CLI wrapper (keeps the app's existing path)
```

### 5.1 IR shape

```json
{
  "format": "tetopath-source-tree",
  "version": 1,
  "source": {"file": "example1.lxo", "format": "lxob", "ordinalBase": 1},
  "roots": [
    {
      "id": "n61",
      "type": "cmOctaneUniversalmat",
      "name": "Spectral Universal Material",
      "ordinal": 61,
      "parent": null,
      "order": 0,
      "scope": "scene",
      "role": "material",
      "channels": {"metallic": 0.0, "roughness": 0.4},
      "links": [
        {"from": "n57", "fromChannel": "output", "toChannel": "albedo"}
      ],
      "children": [],
      "provenance": {"csvRow": "Surface/Override structures"}
    }
  ]
}
```

Field rules:

- `id` is stable inside the file (`n<ordinal>` in v1).
- `ordinal` is the source item ordinal; `null` for synthesized nodes.
- `parent` / `order` / `children` carry the tree structure when the source has
  it. The fixture's flat graph is legal (`parent: null`, `order` = document
  order).
- `scope` is `scene`, `item`, or `local`; v1 defaults to `scene`.
- `role` is a closed set used by the app columns: `material`, `texture`,
  `group`, `mask`, `renderOutput`, `light`, `camera`, `geometry`, `other`.
- `channels` are source values, not native values.
- `links` are source edges, not native links.
- `provenance` is optional; it names the inventory row, never a decompiled body.

The importer writes `<stem>.tree.json` beside the `.mrx`. The app can open it
even when most of the tree is inert.

### 5.2 Invariants

- Parsing never invents a node or an edge.
- Every link endpoint exists in the IR or is reported.
- Every source item has exactly one IR node (or one explicit "consumed by"
  record).
- The IR dump is deterministic: stable ids, stable order, stable JSON keys.

### 5.3 Gate

- `python3 tools/import_lxo.py example1.lxo runtime/imported1.mrx` produces a
  byte-identical `.mrx` to the pre-refactor binary.
- `<stem>.tree.json` round-trips through the IR reader.
- `meshio_smoke` stays green with its current census.
- The refactor adds no new renderer behavior.

---

## 6. Layer 3 -- Mapping catalog (P2)

Replace the hardcoded tables with one strict data file.

```json
{
  "format": "tetopath-host-shader-map",
  "version": 1,
  "entries": [
    {
      "sourceType": "cmOctaneTexScratches",
      "targetType": "TexScratches",
      "status": "native",
      "channels": {
        "layerCount": "layers",
        "curvature": "curvature",
        "rotation": "patternRotation",
        "steps": "steps",
        "randomSeed": "seed",
        "frequency": "frequency"
      },
      "inputs": ["texture", "frequency", "steps", "transform", "projection"],
      "evidence": ["host-shader-tree/Texture layers"],
      "simplification": "tetopath's own layered-groove field; not a pixel-exact pattern",
      "slice": "landed"
    }
  ]
}
```

### 6.1 Status vocabulary

| Status | Meaning | Report |
|---|---|---|
| `native` | direct native consumer | `translated` |
| `folded` | value folded into an inline native channel; source edge preserved as an inert pin | `translated` + `simplifications` |
| `inert` | real source node/edge preserved, plan never evaluates it | `unsupported` or inert placeholder |
| `unsupported` | no native consumer and no useful placeholder | `unsupported` |
| `unverified` | behavior claimed by the source but not yet observed | `warnings` |

### 6.2 Catalog rules

- Every entry cites an inventory row (`evidence`).
- Every inventory row with a render role has an entry or an explicit
  `unsupported`/`deferred` entry.
- Unknown source type at import time fails loudly or becomes an inert
  `SourceNode` with a named reason; it is never skipped.
- The catalog is data under `library/host/`; `src/core` never sees source-type
  strings.
- `status` and `slice` are the single source for the report and the app badge.

### 6.3 Gate

- `shader_tree_map_smoke`: strict parse, duplicate/unknown keys fail, every
  evidence id resolves, every inventory row has a status.
- The fixture's `.mrx` and report are unchanged except for added provenance
  fields.
- Removing a mapping entry makes the importer report a named gap, not a crash.

---

## 7. Layer 4 -- Compiler (P2, extended in P5)

`translate.py` walks the IR and emits native items and links:

1. resolve each source node through the catalog;
2. emit `native` and `folded` nodes;
3. preserve `inert`/`unsupported` nodes as `SourceNode` placeholders;
4. emit a link only when both ends are native and the target port is in the
   closed port table;
5. write the report from the same status values the app will read.

The report gains a source section:

```json
{
  "sourceTree": {
    "file": "example1.lxo",
    "nodes": 66,
    "byStatus": {"native": 24, "folded": 5, "inert": 2,
                 "unsupported": 2, "unverified": 0}
  },
  "mapping": [
    {"source": "cmOctaneTexScratches", "target": "TexScratches",
     "status": "native", "evidence": "host-shader-tree/Texture layers"}
  ]
}
```

The report stays deterministic and is written beside the `.mrx` (CLI) or under
`~/Library/Application Support/tetopath/imports/` (app).

**Gate:** the report is a pure function of the IR + catalog; two runs produce
identical bytes; the app shows the same counts as the CLI.

---

## 8. Layer 5 -- App redesign (P4, P5)

### 8.1 Workspace

The Render workspace keeps its image-first layout. The bottom pane becomes a
four-mode view instead of a single graph:

```
+----------------------------------------------------------------------------------+
|  Render workspace      [Tree] [Graph] [Source] [Coverage]        Import v        |
+----------------------+-------------------------------------------+---------------+
| Scene / Shader Tree  |  Tree: layer stack with groups/masks      | Inspector     |
|  > Scene Tree        |  Graph: existing node canvas              |  Layer/Node   |
|  > Item Shaders      |  Source: imported decomp tree + badges    |  Mapping      |
|  > Local Shaders     |  Coverage: filterable report table        |  Evidence     |
|  > Render Outputs    |                                           |  Status       |
+----------------------+-------------------------------------------+---------------+
|  66 source nodes, 24 native, 5 folded, 2 inert, 0 warnings                  |
+----------------------------------------------------------------------------------+
```

- **Tree** -- the layer stack. Read-only in P4; editable in P5.
- **Graph** -- the existing `TetopathNodesWindow` canvas, unchanged.
- **Source** -- the IR tree with status badges. It is the "decomp" view: source
  role, mapping status, evidence row, simplification reason, and the slice that
  would unblock an inert node.
- **Coverage** -- a filterable table over the report. No render change.
- **Inspector** -- the selected layer/node: source channels, native channels,
  mapping entry, evidence, and status.

The existing `Teto Nodes` graph stays the same widget; the new modes are tabs
over the same snapshot/report.

The landed slice puts two internal tabs inside `Teto Nodes`: `Graph` (the
existing canvas, still the default and still the `##teto_nodes_canvas` capture
target) and `Shader Tree`. `Shader Tree` projects the live snapshot and the
imported shader library:

- a top-of-stack `Render` row whose icon opens the `Render Options` pane
  (`design/42-render-workspace-layout.md` section 5.4) and selects its `Render`
  tab; the row also shows the current resolution, sample budget, and
  environment;
- one expandable entry per snapshot `Material`, with incoming texture links
  (`source -> channel`) and the surfaces the material is assigned to; a
  material that came from the library also names its `libraryEntry` and
  `librarySource` channels, so a MaterialX material stays identifiable in the
  tree;
- a `Shader library (presets)` section over `library_.entries` (the same catalog
  the `Graph` tab's Add Node menu uses), filterable by name and by
  `MaterialX` / `Spectral / Procedural`. Each preset can be applied to the selected
  shape or added on a preview sphere (and on the library shader ball when it
  exists); a preset already in the snapshot is marked `in scene` and offers
  `Reveal in Graph`. An expanded preset names its source surface category and
  its importer report (unsupported, approximated, and missing-asset rows), so a
  lossy MaterialX preset is visible at the point of use, not only as a Library
  badge;
- a collapsed `Source nodes (inert)` section that lists the snapshot's source
  nodes without any action.

Selecting a material selects the scene items it feeds and reveals it in
`Graph`. The live rows are filled from `layout_graph()` over the bridge
snapshot, not from a second parse, so they cannot drift from the canvas. The
preset section maps the Host `Presets/Drop` rows (`dropShader`,
`shaderPresetDestination`) and `item.addItemShader` / `item.addLocalShader` to
the one document edit this slice can perform: appending a catalog subgraph
through `append_library_material`. Host's `shaderPacket.thumbnail` /
`ShaderThumbnailSize` / `ShaderThumbnailMesh` preview is not wired into this
ImGui view yet; the thumbnails the app renders for the Library tab are not GPU
textures in this window, so the preset rows carry text metadata until a texture
loader is reachable here.

P4 is complete. The landed surface adds two tabs beside `Graph` and
`Shader Tree`:

- **Source** -- the imported `<stem>.tree.json` as a filterable tree, with a
  status badge on every node, a search/status filter, and an inspector that
  shows the mapping target, slice, evidence, and a "why?" popup. The inspector
  can reveal an inert placeholder in `Graph` (matched by the importer ordinal)
  and any source type in `Coverage`.
- **Coverage** -- the catalog plus the report rows in one table (`Source`,
  `Status`, `Report`, `Target`, `Slice`, `Evidence`) with status/search
  filters and an evidence pane. Rows come from the shipped catalog when no
  report is loaded; the `Report` column then stays empty rather than guessing.

Both views load `<stem>.import.json` + `<stem>.tree.json` automatically when a
scene is adopted, and offer an explicit report path plus
`TETOPATH_SHADER_REPORT` for review outside an import. The catalog is loaded
once at startup from `library/host/shader_tree_map.json` or the bundle copy
(`TETOPATH_SHADER_MAP` overrides). A missing sibling is named in the UI, never
silently treated as zero rows. See section 17.

### 8.2 Status badges

| Badge | Meaning | Action |
|---|---|---|
| `native` | direct native consumer | edit in Graph/Tree |
| `folded` | value folded inline; source edge preserved | show the inert pin |
| `inert` | placeholder; plan ignores it | "why inert?" |
| `unsupported` | no native consumer | "why unsupported?" |
| `unverified` | behavior not yet pinned | "what is missing?" |

No badge is decorative. Clicking one must reveal the catalog entry and the
evidence row.

### 8.3 Import flow

One `File -> Import...` dialog with three cards:

- **Scene + Shader Tree** (`.lxo`, `.orbx`, `.mrx`) -- existing scene import,
  now also writes/loads `<stem>.tree.json`.
- **Shader Library** (`.orbx`, `.json`, `.mtlx`) -- existing library import.
- **MaterialX** -- existing `.mtlx` path.

The Shader Tree view is filled from the import report, not from a second parse
of the `.lxo`.

### 8.4 Command surface

P4 ships only commands that already have a backend:

- reveal node in Graph;
- reveal source in Source;
- select the scene item(s) a node feeds;
- filter by status;
- open the report;
- add a supported node/layer from the Add Node catalog;
- apply a shader-library preset (MaterialX or Spectral) from the Shader Tree to
  the selected shape, or add it on a preview sphere.

P5/P6 add the tree commands: create, rename, group, set effect/opacity/blend,
visible/lock, localize, select sources/instances, set camera, light group,
render output.

`shader.new`-style commands that create a node the plan cannot evaluate stay
disabled with a reason. `lock`/`visible` are editor state and never become plan
channels.

### 8.5 Evidence drawer

A dev-only drawer can load the normalized inventory and show the role, support,
slice, and notes for the selected node. It must not ship vendor addresses or
string dumps in the app bundle; it reads the repo file in a developer build.

**Gate:** MCP screenshot + accessibility capture; the pane opens with the
expected tabs; the status line matches the CLI report; no disabled control
without a reason.

---

## 9. Native layer model (P5)

P4 is read-only. P5 is the actual app redesign: a native layer stack that
compiles to `PlanMaterial`.

### 9.1 Items

Add three item types (or one `ShaderTreeLayer` with a `kind` channel; the
former is easier to validate):

```
ShaderTreeRoot   root: <item id>            # scope root
ShaderTreeGroup  parent, order, blend, opacity, mask, effect,
                 visible, locked
ShaderTreeLayer  parent, order, effect, opacity, blend, mask,
                 texture, scope
```

`effect` is a closed enum: `diffuseColor`, `roughness`, `specular`,
`transmission`, `emission`, `bump`, `normal`, `displacement`, `roundEdges`.
`blend` is `normal`, `multiply`, `add`, `screen` (v1 set). `mask` is a texture
link. `scope` is `scene`, `item`, `local`.

### 9.2 Compile rules

- Evaluate top-down; the first unmasked layer for an effect wins in `normal`
  mode.
- `multiply`/`add`/`screen` compose with the accumulated value.
- Group `opacity` multiplies child coverage; group `blend` composes the group
  result.
- A mask is a scalar texture evaluated at the hit; `mask = 0` removes the layer.
- A missing mask is coverage 1.
- An unknown effect/blend is a loud plan error.
- The result is a `PlanMaterial`; the kernel still sees one material per shape.

### 9.3 Graph contract

Grow the closed port table:

- `ShaderTreeRoot.root` (tree -> root)
- `ShaderTreeGroup.parent` / `.mask`
- `ShaderTreeLayer.parent` / `.mask` / `.texture`
- `ShaderTreeLayer.effect` (a channel, not a link, in v1)

The existing `Material` item remains the low-level target. A tree compiles to a
`Material`; it does not replace it. The graph view can show both: the tree root
compiles into a material node, and the material's links are the flattened
result.

### 9.4 Scene format

This is a scene-format v2 feature. v1 readers must reject a v2 document loudly,
not silently ignore layer items. The writer stays deterministic; the layer
order is explicit, never derived from item order.

### 9.5 Gate

- `layer_smoke` (landed, 112 checks): parse/validate, effect enum, mask
  coverage, blend math, top-down order, group opacity/blend, texture-valued
  layers, cycles, scene v2, empty-tree identity, and plan-time effects.
- `nodegraph_smoke` (landed): the new ports, layer family, and the read-only
  refusal rules.
- `gpu_parity` (landed): `shader-tree-layer-masked-diffuse`,
  `shader-tree-layer-multiply-group`, and `shader-tree-layer-texture-roughness`
  isolate each path (plus a combined `shader-tree-layers` case) on CPU and
  Metal, and check every Metal image differs from the empty-tree identity
  control. The Metal transport evaluates the per-hit `LayerOp` stream; the GL
  viewport still consumes the flattened fallback.
- Layered golden (landed): `tests/fixtures/layered-tree.mrx` pins the software
  oracle hash in `golden_smoke.sh`/`golden_software.json` with the same masked
  diffuseColor, multiply group, and texture-valued roughness tree. The existing
  material goldens stay unchanged because the default tree is empty. This is a
  regression baseline, not a hardware pixel-parity claim.

---

## 10. Scope, outputs, and light groups (P6)

- **Scope.** `scene` / `item` / `local`; `localizeShaders` copies a shared tree
  into an item tree. `selectInstances`/`selectSources` are navigation commands,
  not render features.
- **Render outputs.** `shader.create renderOutput` and its filename/format
  channels map to the existing `Output` struct. This is a small, honest win:
  the scene already writes passes, so the tree can create/edit an output item.
- **Light groups.** `shader.lightGroup` maps to the existing lighting
  groups/roles (`28-lighting-lab.md`). No new light type.
- **Camera assignment.** `shader.setCamera` selects the existing
  `KernelSettings.camera`; no new camera path.

**Gate:** CLI + app smoke for scope/localize, output creation, and light-group
assignment; `lighting_smoke` unchanged.

---

## 11. Phases, files, gates

| Phase | Scope | Main files | Gate |
|---|---|---|---|
| **P0** | Evidence folder + inventory + this page | `the external host shader-tree inventory/`, this page | every CSV category classified; every row has support/slice |
| **P1** | Extract SourceTree IR; behavior-preserving | `tools/host/lxob.py`, `shader_tree.py`, `translate.py`, `report.py`; `tools/import_lxo.py` wrapper | byte-identical `.mrx` on `example1.lxo`; IR round-trip; `meshio_smoke` green |
| **P2** | Data-driven mapping catalog + report provenance | `library/host/shader_tree_map.json`, `tools/host/catalog.py`, `report.py` | `shader_tree_map_smoke`; unchanged output; named gap on a removed entry |
| **P3** | CLI `shader-tree` verbs | `tools/host/cli.py`; later `src/cli/main.cpp` | deterministic `inspect`/`translate`/`diff`/`catalog`; negative tests |
| **P4** | Read-only Tree/Source/Coverage in Teto (first slice landed: `Graph` + `Shader Tree` tabs) | `src/teto/tetopath/tetopath_nodes_window.*` (tabs) or a new pane; report access in `tetopath_render_window.*` | MCP capture; counts match CLI; no unexplained disabled control |
| **P5** | Native layer stack + compile rules (landed 2026-11-04: items, compiler, masks/blend/opacity, scene v2, closed ports, Metal per-hit buffer, layered golden) | `include/tetopath/layer.h`, `src/core/layer.cpp`, `material.h`, `nodegraph.h`, scene v2, `src/gpu/{kernels.metal,device.mm}` | `layer_smoke`, `nodegraph_smoke`, `gpu_parity`, `golden_smoke` landed |
| **P6** | Scope, localize, outputs, light groups | layer/scene actions, `Output`, lighting mapping | CLI/app smoke; `lighting_smoke` unchanged |
| **P7** | Parity/quality | fixtures, reference images, `quality_scenes.h` | perceptual comparison; no pixel-parity claim |

### 11.1 Recommended order

1. **P0 + P1** -- evidence and IR extraction. No renderer change, immediate
   maintainability win, and the gate is byte-identical output.
2. **P2** -- catalog. Makes the mapping reviewable and gives the app its status
   data.
3. **P4** -- read-only view. This is the visible "new way to handle shaders
   decomp" without touching the plan. The first slice (material stack, texture
   links, surfaces, inert source list, render-options icon) has landed; the
   report-backed views wait for P1-P3.
4. **P5** -- layer stack. The real product differentiator; only after the
   evidence and IR are stable.
5. **P6/P7** -- scope/outputs and parity.

Do **not** start with P5. A layer editor built on an unverified layer model
would encode guesses into the document format.

---

## 12. Honesty and clean-room rules

1. **Structural evidence only.** The inventory cites roles and vocabulary. It
   does not copy decompiled bodies, disassembly, vendor assets, or a raw vendor
   identifier table.
2. **Source strings stay in the import layer.** `cmOctane*`/`shader.*` keys are
   file-format vocabulary used by `tools/` and `library/host/`; `src/core`
   never matches on them.
3. **No placebo controls.** A tree command either changes the document/plan or
   is disabled with a reason. `lock`/`visible` are editor state; they are not
   plan channels.
4. **Unverified is a status.** Group/blend/mask math without a reference render
   is `unverified`, not "implemented".
5. **One document.** The tree view and graph view are projections. If both were
   editable stores, they would disagree; the existing live fingerprint path
   would restart on one and miss the other.

---

## 13. Out of scope

- Reproducing Host's exact layer math or UI artwork.
- Host scene round-trip/export.
- `cmShaderRaycast`/`cmShaderLighting`/`cmShaderRayType` ray-type shaders in
  the first slices.
- `shader.illuminate`/`shader.switch` illumination graphs.
- AxF material parameters and the animation graph.
- Viewport GLSL/ARB shader programs.
- Bake-cache and GL texture-refresh hooks.

---

## 14. Decisions and open questions

### Decisions needed before P5

- **Layer model:** one `ShaderTreeLayer` with a `kind` channel, or three item
  types (`Root`/`Group`/`Layer`)? Recommendation: three types; the validator
  and the port table stay simpler.
- **Blend set:** `normal`/`multiply`/`add`/`screen`, or only `normal` in v1?
  Recommendation: the four, with `normal` as the default and a loud error for
  anything else.
- **Mask model:** a scalar texture link only, or also a group mask item?
  Recommendation: a texture link first; group masks are the same seam.
- **Tree order:** explicit `order` channel, or document order? Recommendation:
  explicit; the source may reorder without rewriting item order.

### Open questions

- Does a Host group's opacity affect child coverage or only the group's own
  effect? Needs a fixture.
- Does the topmost layer always win, or does the tree use a different
  precedence for material vs texture layers? Needs a reference render.
- Are render-output layers evaluated by the shader tree or only authored in the
  same form? The CSV suggests a shared UI, not a shared evaluation path.
- Which `cmShader*` families have a path-tracer consumer, and which are
  viewport/ray-type branches that should stay inert?
- Should the source IR be written for every `.lxo` import, or only when a
  Shader Tree is present? Recommendation: every import; it is cheap and makes
  the view deterministic.

---

## 15. Landed P1-P3 (2026-10-30)

The backend is split along the section 5 module boundaries:

| Module | Owns |
|---|---|
| `tools/host/lxob.py` | IFF/chunk walk, channel decoding, geometry block, sidecar OBJ |
| `tools/host/shader_tree.py` | `SourceTree` / `SourceNode` IR and deterministic JSON |
| `tools/host/translate.py` | source records -> native items, links, and report |
| `tools/host/report.py` | `<stem>.tree.json` assembly, catalog coverage, report provenance |
| `tools/host/catalog.py` | strict `library/host/shader_tree_map.json` reader and coverage |
| `tools/host/cli.py` | `catalog`, `inspect`, `coverage`, `diff`, `translate` verbs |
| `tools/import_lxo.py` | stable CLI entry point; re-exports the parser and translator |

The importer writes `<stem>.tree.json` beside the `.mrx`, and the report gains
`sourceTree`, `mapping`, and per-placeholder `mappingStatus`/`mappingSlice`.
The catalog remains the reviewable status/evidence layer; the executable
channel mapping stays in `translate.py` until P5 owns a native layer stack.

**Bundle wiring.** Both app bundles now ship the package and the catalog:
`build.sh` copies `tools/host/` and `library/host/shader_tree_map.json` into
`tetopath.app/Contents/Resources`, and `src/teto/app/package_bundle.cmake` does
the same for `Teto.app`. The catalog resolver checks the repository path, the
package parent, the package directory, and the script directory, so the same
code works from the repo and from either bundle. The macOS import summary also
reports the source-tree census and catalog statuses from the same report.

**Gates.** `tests/shader_tree_smoke.py` (483 checks) covers the IR invariants,
catalog validation, coverage, the two output paths, the CLI verbs, and a
bundle-layout run that asserts `<stem>.tree.json` is written with the package
and catalog beside the importer. `example1.lxo` still produces a byte-identical
`.mrx` and `.import.json` to the pre-split importer; `meshio_smoke` stays at
162 checks.

---

## 16. Node-level overrides (cog items)

The Shader Tree and the node network share one document, so an override is a
node on the material chain rather than a parallel per-surface table:

```
Material.output        -> MaterialOverride.material
MaterialOverride.output -> shape.material   (or another MaterialOverride)
```

`MaterialOverride` is the cog item in the Shader Tree stack. Its `material`
input is mandatory; an override with no base is a loud plan error because there
is nothing to inherit. `enabled = false` is an exact pass-through, so a
disabled cog stays visible and reviewable without changing the plan.

The v1 replacement set is closed:

| Channel | Authored as |
|---|---|
| `model` | inline string (`Diffuse`, `Metal`, `Specular`) |
| `albedo` | inline colour, or a texture link |
| `roughness` | inline scalar, or a texture link |
| `specular` | inline scalar, or a texture link |
| `roundEdges` | inline radius, or a `RoundEdges` link |
| emission | `emission`, `emissionColor`, `emissionWeight`, `emissionTwoSided` |
| transmission | `ior`, `transmission`, `transmissionColor`, `transmissionDepth`, `fakeShadows` |

Resolution (`resolve_material_node`) walks the chain downstream, resolves the
base first, then applies only the authored channels. An authored inline value
clears the inherited texture for that channel; an authored texture link
replaces the inherited texture. Un-authored channels keep the base value. The
chain is loop-guarded at 32 levels, and the same inline-only honesty rule as
`Material` rejects a texture link into a scalar-only channel.

**Graph contract.** `MaterialOverride` lives in the material column, has one
`material` output, and exposes `material`, `albedo`, `roughness`, `specular`,
and `roundEdges` inputs in the closed port table. `can_link` accepts
`Material.output -> MaterialOverride.material`, texture links into its three
texture channels, and `MaterialOverride.output -> shape.material`.

**Shader Tree.** Overrides are not separate materials. The base material row
reports `N layer(s), M cog(s), K surface(s)`, renders each override as a cog
row in its stack, and counts surfaces through the whole chain. A nested
override renders under its parent cog. Selecting a cog selects the shapes it
feeds and reveals the node in `Graph`.

**Overrides tab.** `Render Options` lists every `MaterialOverride` with its base,
active/disabled state, and authored channels, then the per-surface assigned
node (for example `Ball (cog) <- Base Metal`). It no longer claims
`SurfaceOverrides::shaderMods` has no consumer.

**Gate.** `tests/material_override_smoke.cpp` covers pass-through inheritance,
partial replacement, disabled pass-through, texture replacement, two-level
chains, transmission/emission, the missing-base error, and the node-graph port
and link contract.


---

## 17. Landed P4 (2026-10-30)

P4 turns the import artefacts into read-only app views without touching the
plan or the renderer:

| Module | Owns |
|---|---|
| `include/tetopath/shader_report.h` / `src/core/shader_report.cpp` | strict readers for `library/host/shader_tree_map.json` (`tetopath-host-shader-map`, version 1), `<stem>.tree.json` (`tetopath-source-tree`, version 1), and `<stem>.import.json`; sibling discovery, mapping/status joins, summary counts, and named errors |
| `TetopathRenderWindow` | loads the catalog once from the repo/bundle (or `TETOPATH_SHADER_MAP`), discovers the report beside the adopted scene's source path, and exposes an explicit `load_shader_report()` (or `TETOPATH_SHADER_REPORT`) |
| `src/teto/app/teto_bootstrap.cpp` | stages the bundle's `shader_tree_map.json` beside `config/` and `res/` in the Teto support directory, so the packaged app finds the catalog after its working directory moves |
| `TetopathNodesWindow` | `Source` and `Coverage` tabs, status badges, source tree + inspector, coverage table + evidence pane, "why?" popup, status/search filters, and reveal actions |
| `include/tetopath/nodegraph.h` / `src/core/nodegraph.cpp` | `GraphNode::source_ordinal` carries the importer ordinal for inert `SourceNode` placeholders, so Source can reveal the exact graph node instead of matching names |

**Status source.** The report row wins when present because it records what
the import actually did; otherwise the shipped catalog supplies the expectation
and the view says so. A type with neither is `unverified`, never silently
`native`. Clicking a badge opens the same catalog entry, target, slice,
evidence, simplification, and reviewer notes used by the Coverage pane.

**Filters and actions.** Source and Coverage each have a status filter and a
text filter. `Reveal in Graph` is offered only for inert placeholders that
exist in the snapshot (joined by ordinal); a translated node states that it
compiled to a native item instead of offering a dead button. `Reveal in
Source` / `Reveal in Coverage` switch tabs and keep the selection.

**Honest limits.** P4 reads the report; it does not write documents, evaluate
layers, or claim a plan consumer for inert nodes. The evidence drawer is the
catalog/report text, not a live reader of the external analysis CSV (the
clean-room rule keeps vendor data out of the bundle). P5 is still the first
slice that adds native `ShaderTreeRoot`/`Group`/`Layer` items.

**Gate.** `tests/shader_report_smoke.cpp` covers catalog and report parsing,
missing siblings, report/catalog status precedence, summary counts, roots and
role/scope/status maps, ordinal joins, and deterministic re-reads. The Teto
build (`scripts/build_teto.sh`) packages the bundle; the app-side MCP capture
gate still owns the visual tab check.

---

## 18. Landed P5 (2026-11-04)

P5 adds the native layer tree and its compiler. The document model, plan, CPU
and Metal per-hit evaluation, closed graph ports, and a layered software golden
landed; the layer editor is the remaining follow-on.

| Module | Owns |
|---|---|
| `include/tetopath/layer.h` / `src/core/layer.cpp` | `LayerNode`/`LayerProgram`, `LayerEffect`/`LayerBlend`/`LayerScope`, `parse_layer_item`, `compile_layer_tree`, structural equality, and per-hit CPU evaluation |
| `include/tetopath/material.h` / `src/core/material.cpp` | `PlanMaterial::layers`, `resolve_layer_texture_link`; `resolve_material_node`/`resolve_shape_material`/`materialId`/override chains accept `ShaderTreeRoot`; albedo/roughness/specular apply the program per hit; `same_material` compares programs |
| `include/tetopath/scene.h` / `src/core/scene.cpp` | `kFormatVersion = 2`: readers accept `<= 2`, reject newer; a v1 document containing layer items is rejected; the writer bumps to 2 only when layer items are present |
| `include/tetopath/nodegraph.h` / `src/core/nodegraph.cpp` | `PortKind::kLayer`; root/group/layer output and input pins (`material`, `root`, `parent`, `mask`, `texture`); layer family/column/layout |

**Item model.** `ShaderTreeRoot.material` names the base `Material` or
`MaterialOverride`; `ShaderTreeRoot.root` optionally names one top-level node
(other parentless nodes are top-level so documents can be edited without the
link). `ShaderTreeGroup`/`ShaderTreeLayer` carry `parent`, explicit `order`,
`blend`, `opacity`, `mask`, and `scope`; layers also carry `effect` and
`texture`. Children are sorted by `order`, then id — never document order. An
empty tree returns the base material verbatim and attaches no `LayerProgram`,
so default scenes stay byte-identical.

**Per-hit vs plan-time.** This slice evaluates `diffuseColor`, `roughness`, and
`specular` per hit on the CPU, including texture-valued layers, opacity, masks,
groups, and all four blends (`normal`, `multiply`, `add`, `screen`).
`transmission`, `emission`, `bump`, `normal`, `displacement`, and `roundEdges`
are flattened into the `PlanMaterial` at plan time. A mask on a plan-time
effect is a loud error; a mask on a live effect stays live on the CPU. Texture
effects accept only the `normal` blend in this slice.

**Backend behavior.** The CPU oracle and the Metal transport both evaluate the
per-hit layer nodes. `device.mm` emits one pre-order `LayerOp` stream per plan
and every material indexes its slice through `Material.layers`; the kernel
mirrors the CPU recursion (masks, opacity, group coverage, all four blends, and
texture-valued leaves). The caustic photon kernel applies the live roughness
layer too, so a texture-valued roughness affects the map and the beauty pass
consistently. The GL viewport still consumes `LayerProgram::flattened`; masked
or blended live layers there remain a documented viewport approximation.
Plan-time effects are live on every backend.

**Gate.** `layer_smoke` is 112 checks: enums and names, scene v2 round-trip and
rejection paths, empty-tree identity, explicit ordering, all blends, opacity,
mask coverage, group opacity and group blend, texture-valued layers, plan-time
effects, loud mask errors, cycles, the closed ports, and shape resolution.
`nodegraph_smoke` covers the new pins and layer family/column. `gpu_parity`
adds `shader-tree-layers` with a masked diffuseColor layer, a multiply group,
and a texture-valued roughness layer, plus a layer-vs-empty-tree delta check
that fails if Metal only consumes the flattened material.
