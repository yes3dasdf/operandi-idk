# 02 — Node editor

**Status:** implemented 2026-10-27 (Phase 5d, completing the Phase 5 UI slice).
**Sources:** `../architecture/02-scene-and-graph.md` (one graph store, synthetic
`output`, linked-wins); `04-materials.md` §1–3 (the link families the Phase 3
plan actually consumes); `../architecture/01-standalone-shell.md` §2 (node
editor pane) and its open question on window layout; `09-live-pass.md`
(document fingerprint → restart); `01-ui.md` (pane/table split).

This slice adds the node editor: a deterministic graph view of the scene
document and the two link edits the current engine consumes. It is a *graph
editor over the existing document*, not a second store (architecture/02 §2),
and it does not start renders: every edit is a document edit that the live
fingerprint pass turns into a restart.

## 1. Why a restricted editor

The renderer reads only two link families today:

| Family | Source | Target channels | Engine rule |
|---|---|---|---|
| material assignment | `Material` / `MaterialOverride` `.output` | `Sphere/Plane/MeshRef.material`, `MaterialOverride.material` | source must be a `Material` or `MaterialOverride` (`04-materials.md` §3) |
| texture input | `TexConstant/TexChecker/TexNoise/TexImage/TexScratches.output` | `Material.albedo`, `roughness`, `specular`, `bump`, `normal`, `coatingBump`, `coatingNormal`; `MaterialOverride.albedo`, `roughness`, `specular`; `TexScratches.texture`, `Displacement.texture` | source must be a texture node; nested texture inputs are rejected |
| displacement input | `Displacement.output` | `Material.displacement` | source must be a `Displacement` |
| round-edges input | `RoundEdges.output` | `Material.roundEdges`, `MaterialOverride.roundEdges` | source must be a `RoundEdges` |
| layer tree | `ShaderTreeGroup/Layer.output` (layer), `Texture.output` (texture) | `ShaderTreeRoot.root`, `ShaderTreeGroup/Layer.parent`, `.mask`; `ShaderTreeLayer.texture` | tree edges are layer kind; masks/textures are texture kind (`46-host-shader-tree-integration.md` §9.3) |
| layer material | `ShaderTreeRoot.output` (material) | shape `.material`, `MaterialOverride.material` | a root compiles to a material (`46` §9) |

Offering every channel as a pin would let the UI author links the plan refuses
— exactly the silent-failure surface the honesty contract forbids. The editor
therefore exposes a **closed port table** with only those pairs. Adding a
family later means extending the table and its gate, not loosening validation.

The editor also never creates or deletes items. Node creation/duplication is a
separate command surface (architecture/02 §3) and is not in this slice. The
material library (doc 26) is the first such command: the Library tab appends a
`Material` and its texture items through the core instancer, then the canvas
shows them as ordinary nodes. Library-added roots carry a `libraryEntry`
channel, but the port table and link rules do not change.

## 2. Ports

| Item type | Inputs | Output |
|---|---|---|
| `Material` | `albedo`, `roughness`, `specular`, `bump`, `normal`, `coatingBump`, `coatingNormal` (texture); `displacement` (displacement); `roundEdges` (round-edges) | `output` (material) |
| `MaterialOverride` | `material` (material); `albedo`, `roughness`, `specular` (texture); `roundEdges` (round-edges) | `output` (material) |
| `TexConstant`, `TexChecker`, `TexNoise`, `TexImage` | — | `output` (texture) |
| `TexScratches` | `texture` (texture), `frequency`, `steps` (scalar), `transform` (transform), `projection` (projection) | `output` (texture) |
| `Displacement` | `texture` (texture), `amount`, `zero` (scalar) | `output` (displacement) |
| `RoundEdges` | `radius`, `roundness` (scalar) | `output` (round-edges) |
| `ShaderTreeRoot` | `material` (material), `root` (layer) | `output` (material) |
| `ShaderTreeGroup` | `parent` (layer), `mask` (texture) | `output` (layer) |
| `ShaderTreeLayer` | `parent` (layer), `mask`, `texture` (texture) | `output` (layer) |
| `Sphere`, `Plane`, `MeshRef` | `material` (material) | — |
| everything else (`KernelSettings`, `Camera`, `SunLight`, `SkyLight`, …) | — | — |

Inputs are ordered as listed; outputs are the synthetic `output` channel.

## 3. Link rules

`link_nodes(from, to)` validates before mutating, so a refused edit leaves the
document untouched:

| Check | Result on failure |
|---|---|
| source and target items exist | `kUnknownSource` / `kUnknownTarget` |
| source is a producer and the channel is `output` | `kNotAnOutput` |
| target channel is a declared input | `kNotAnInput` |
| source and target differ | `kSameNode` |
| source kind matches the target's expected kind | `kTypeMismatch` |
| a texture source has no incoming links | `kNestedTexture` |
| the link would close a cycle | `kCycle` |

A target channel has at most one incoming link. Linking to a connected input
**replaces** the existing link (the document already treats the first link as
the winner; replacement is the visible, predictable edit). Replacement removes
the old link only after validation succeeds.

The classic texture → material/override chain → shape path is a DAG by
construction, but layer `parent` links are editable tree edges, so a public
edit can close a cycle. `can_link` therefore walks the target's reachable
graph and refuses a link that would reach its own source (`kCycle`). Nested
texture inputs are rejected because the plan rejects them
(`04-materials.md` §6).

`unlink_input(target, channel)` removes the incoming link, if any:
`kOk`, `kNoLink`, `kNotAnInput`, or `kUnknownTarget`.

## 4. Layout (UI state, not document state)

Node positions are computed, not stored. The native format v1 has no layout
fields, and adding them would change the document, its fingerprint, and the
live-pass behavior for a purely presentational choice. Layout is therefore
deterministic from item type and document order:

| Column | Families |
|---:|---|
| 0 | settings/lighting/camera/unknown items |
| 1 | texture nodes |
| 2 | `Material` |
| 3 | shapes |

Within a column, nodes follow document order. A node's height covers its pin
rows; columns stack with a fixed gap. Linking and unlinking therefore never
move a node, which keeps the view stable while editing. Free positioning, pan,
and zoom stay out of scope; the canvas scrolls when the layout exceeds the
pane.

Geometry constants (`nodegraph.h`) are shared by the layout and the drawing
code so a hit test and a drawn pin cannot disagree.

## 5. App surface

The window becomes three regions:

```
┌───────────────────────────────┬──────────────────┐
│ progressive render            │ kernel settings  │
├───────────────────────────────┤ (280 pt)         │
│ node graph (fixed height)     │                  │
└───────────────────────────────┴──────────────────┘
```

The left column is a manual split: the graph keeps a fixed height at the
bottom (320 pt, including its 26 pt header) and the render takes the remaining
space, so window resizing grows the image rather than the graph. The app opens
at 1120×740 — wide enough for the four computed columns, tall enough for the
material showcase at the default graph height.

The graph canvas is a flipped custom view inside a scrolling pane:

- nodes are rounded cards with a family accent, name, and type; pins are
  labelled circles (inputs left, `output` right; filled when connected);
- links are cubic curves drawn under the nodes;
- clicking a node selects it; clicking an empty area clears the selection;
- click an **output** pin to start a link, then an **input** pin to complete
  it; the status line reports the link or the validation error;
- Option-click an input pin removes its incoming link; `Delete`/`Backspace`
  removes the link on the selected input pin; `Esc` cancels a pending link;
- the status line always states the current selection, a pending link, or the
  last edit result.

Edits write the scene and reload the canvas; the live timer sees the changed
fingerprint and restarts with the `links` summary in the title. With live off,
the graph still edits the document and the status line says so
(`· live off (press l in the render view)`) instead of implying a render.

**Default scene.** The app now opens the material showcase
(`make_material_scene`) instead of the analytic demo, because the demo has no
graph links. The demo remains available through the CLI (`tetopath demo`). A scene
menu/open path is the next shell slice.

## 6. Gate

`tests/nodegraph_smoke.cpp` is CPU-only — **263 checks**. It gates:

- layout on the material showcase: one node per item, type columns, no
  overlaps, deterministic geometry, bounds enclosing every node;
- pin tables for materials, textures, shapes, layer items, and scene items;
- connected flags and one edge per document link, with endpoints on real pins;
- the default showcase plan still builds;
- every valid link pair: texture → the material texture channels, displacement/
  round-edges → their material inputs, material → shape, layer → parent/root,
  root → shape, and texture → mask, including replacement of a connected input
  (one link, old one gone);
- every refusal: unknown endpoints, same node, non-output source, non-input
  target, material/texture/layer mismatch, nested texture, and a parent cycle;
- unlink success, no-link, non-input, and unknown-target cases;
- refused edits leave the document and fingerprint unchanged;
- a successful link/unlink changes the fingerprint;
- layout and links survive `clone_scene` (the worker's detached copy);
- a linked texture resolves through `resolve_material`/`build_engine_plan`.

The pane is a manual gate: launch, inspect the three regions, click pins to
link/unlink, watch the title suffix become `links` and the render restart.
Verified live on 2026-10-27 with the accessibility tree plus coordinate clicks
(the canvas is custom-drawn and has no AX children):

- status/selection: node click selects, pin click reports its source or shows
  the unlinked hint; empty click restores the hint;
- link: `TexNoise grain.output → Material tiles.specular` created a link and
  the title restarted as `· links`; re-linking a connected input reported
  `(replaced)`;
- material family: `Material tiles.output → Sphere sphere.material` replaced
  the assignment, and linking `gold` back restored it;
- refusals: `TexChecker → Sphere.material` reported
  `texture cannot drive material`, kept the pending source, and `Esc`
  cancelled;
- unlink: Option-click and `Delete` on a selected input both removed the link
  and restarted;
- live off: the edit status carried the live-off note and no restart ran;
- resize to 1200×800 kept the graph at 320 pt, grew the render, and left the
  settings pane full height.

## 7. Gaps and open questions

- **Node creation/deletion.** The graph shows and wires existing items; it
  does not add `Material`/`Tex*` nodes, duplicate them, or delete them.
- **Free layout and zoom.** Positions are computed; no drag-to-move, pan, or
  zoom. Selecting a node does not yet open a channel inspector.
- **Link labels.** Only channel names are shown; no hover text or edge
  selection beyond Option-click/Delete on an input pin.
- **Undo.** Graph edits are immediate and untracked (same as the settings
  form); architecture/02's undo question stays open.
- **Nested textures.** Still rejected by the plan and hidden by the port
  table; supporting them needs the evaluator and the plan to grow together.
- **Scene switching.** The app is pinned to the material showcase; open/menu
  handling is a separate slice.
- **No UI automation.** The canvas is custom-drawn, so only the model is
  headless; the pane is verified with the accessibility tree and click
  injection.
