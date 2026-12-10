# 47 - Teto polygon editor

> **Status note (2026-11-01).** The tetogui application migration this document was written for was abandoned and removed (see the 2026-11-01 decision in `PROJECT.md`). This page is retained because tetopath core code (`src/core/multires.cpp`, `src/core/selection.cpp`, the supervisor/live work) cites it as its specification. The standalone Teto app now lives at `<analysis-workspace>/project/idk/teto`.


**Status:** P0 landed 2026-10-31. P1 landed 2026-10-31. P3's assignment path
(mode keys, `M` picker, per-polygon primitive groups, undo/redo, item mode,
bridge material tags/links/counts) landed 2026-10-31; per-polygon drag-drop
remains. P2 and P4-P7 are proposed in section 6 and land in order; this page is
the single status record for all of them.
**Sources:** `39-teto-tetogui-application-migration.md` (the Teto/teto
application), `39-phase3-scene-bridge.md` (geometry and material handoff),
`39-phase5-material-node-editor.md` (the `Teto Nodes` graph),
`42-render-workspace-layout.md` (`TetoEditor` and `Render` workspaces),
`46-host-shader-tree-integration.md` (tree status vocabulary, P5 layer stack),
`31-modeling-tools.md` (the AppKit triangle-only surface),
`the external host shader-tree inventory (README.md)` and the Host 17.1
analysis export kept outside the repository (`analysis-Host171`).
**Code anchors:** `third_party/tetogui/src/editor/tools/mesh_component_selection*`,
`third_party/tetogui/src/editor/operations/*` (see section 8);
`src/teto/tetopath/tetopath_scene_bridge.*`, `src/teto/tetopath/tetopath_nodes_window.*`,
`include/tetopath/nodegraph.h`, `src/core/nodegraph.cpp`.

---

## 0. Summary

Teto already ships the teto editor layer and a Metal path tracer. This page
turns that editor layer into a **polygon modeling application**: true n-gon
facet selection, a Host-style mode and tool flow, and a material path that
stays wired to the geometry selection.

The one user-facing loop this effort exists for:

```text
select polygons -> press M -> pick a material
                -> the material is assigned to those polygons
                -> the Shader Tree and the node graph show the assignment
                -> the Metal path tracer re-renders the same scene
```

It must be one undoable step, backed by the teto scene document, and it must
not be a second material store, a UI badge, or a renderer change.

Two facts frame the whole plan:

1. The teto editor already has the polygon machinery (`GEO::Mesh` facets,
   `Edit_mesh`, bevel/inset/knife/loop cut/extrude). This work is product
   integration, identity/selection correctness, and materials, not a new
   geometry kernel.
2. `31-modeling-tools.md` says "no invented polygon mode" because the AppKit
   shell only knows baked triangles. In the teto editor a facet is a real
   n-gon. The two statements describe different surfaces and do not conflict;
   section 3 records the split.

## 1. Baseline

Recorded 2026-10-31 before the first behavior change.

| Gate | Command | Result |
|---|---|---|
| Build commit | `git rev-parse --short HEAD` | `8a1e5d1` plus the working-tree work recorded below |
| Fork guard | `python3 tools/check_teto_fork.py` | green: `src/teto` and `imgui` match the pinned snapshot, 13 license files unchanged |
| Teto core | `./build.sh --test` | see section 1.1 |
| App build | `scripts/build_teto.sh` | see section 1.1 |
| Editor tests | `ctest --test-dir build/teto -R "Mcp_"` | not configured in the default app tree (`TETO_BUILD_TESTS=OFF`); the MCP cases live in `src/editor/mcp/test` and are enabled on demand |
| Modeling verifier | `third_party/tetogui/scripts/mesh_modeling_verify.py` | see section 1.1 |

### 1.1 Recorded results

The working tree carried uncommitted renderer/editor work when this page was
written (the 2026-10-30 axis: node overrides, OV3.5 caustics, render toolbar,
selection sync). That work is the baseline, not this effort; it is not
reverted, reformatted, or committed by this page. The gates above are recorded
against the tree as it stood:

- `build.sh --test`: PASS (all core smoke binaries, goldens unchanged).
- `scripts/build_teto.sh`: PASS (`build/teto/bin/Teto.app` built).
- `mesh_modeling_verify.py`: PASS (selection modes, operations, keys, undo).
- Reference render: unchanged; the task does not touch `src/gpu`,
  `kernels.metal`, `src/core/render.cpp`, or the sampling/BSDF paths.

Screenshots for the `TetoEditor` and `Render` workspaces and the reference
path-traced image are captured with the MCP tools and stored under
`build/captures/polygon-editor-baseline/` (machine-local, not committed).

## 2. Product contract

### 2.1 One document

The **teto scene is the editing document.** The tetopath snapshot is a
projection for rendering and for the graph/tree views.

- A material assignment is stored on the teto mesh/primitive side.
- Shader Tree rows and node-graph edges are projections of that data.
- An edit in the tree or the graph writes through one document service and
  asks the bridge for one rebuild.
- The bridge stays authoritative for the render snapshot.

This is the reading of `46-host-shader-tree-integration.md` section 0: "the
native scene remains the single document" refers to the teto scene, and the
tetopath scene is its render projection. Section 9 amends that page so the two
documents cannot be read as contradictory.

### 2.2 Renderer firewall

The render remains the Metal path tracer (`src/gpu`, `src/core/render.cpp`,
`kernels.metal`, `tetopath_core`). This effort changes editing, selection,
material authoring, document projection, and the bridge only. It does not
change sampling, BSDFs, kernels, tone mapping, AOV behavior, or output. A scene
whose geometry, camera, and materials did not change renders the same image.

### 2.3 Fork firewall

`third_party/tetogui/src/teto` and `imgui` stay byte-identical to the
pinned snapshot; `tools/check_teto_fork.py` stays green. Work stays in
`src/editor/**`, `config/editor/**`, `doc/editor/**`, `src/teto/**`,
`src/core/**` / `include/tetopath/**` only where the material/node contract
requires it, and `docs/**`, `tests/**`, `tools/**`. If a fix genuinely needs an
`teto::*` library, the work stops and a decision note is written before the
patch surface grows.

### 2.4 Per-polygon materials

teto materials are per `Mesh_primitive`, not per facet. The model for the first
slices is:

> **One teto `Mesh`, one `Mesh_primitive` per material group.**

On `M` in a component mode:

1. For each mesh primitive with selected facets, `extract_facets()` splits the
   source Geometry into a kept Geometry and an extracted Geometry.
2. The kept Geometry replaces the source primitive with the source material;
   the extracted Geometry becomes a new `Mesh_primitive` (appended after the
   existing ones) with the chosen material.
3. The component selection is remapped with the existing `Component_remap` /
   `set_after_operation()` machinery, so the moved polygons stay selected.
4. Physics is restored on the new primitive list, as `Separate` does.
5. One operation restores the primitive list and the selection on undo.

Explicitly rejected for these slices:

- a facet-to-material attribute in `src/teto` (fork-wide change);
- silently assigning the whole mesh when the user picked polygons;
- splitting the selection into a separate `Mesh` object (the Separate tool
  does that when the user asks for it).

Known limit: assigning a second, disjoint polygon group to a material that the
same mesh already has produces another primitive with that material. The bridge
still emits one `MeshRef` per primitive with the correct link, so the result is
correct; consolidating same-material primitives is a later slice.

Every translated primitive carries a Host-style `materialTag` naming its
`Material`, and the bridge writes the matching
`Material.output → MeshRef.material` link. A primitive with no authored
material is linked to one shared neutral `Material` named `Default Material`
rather than being left unassigned, so every mesh has a material in the Shader
Tree and the node graph. A multi-material mesh is multiple `MeshRef` items,
one tag and one link per primitive group. The bridge report counts material
items, links, tags, and default assignments; `material_smoke` covers tag
resolution, unknown-tag refusal, default creation/idempotence, and two tags on
two mesh refs.

### 2.5 Key map and undo

| Key | Command | Behavior |
|---|---|---|
| `1` | `Mesh_component_selection.mode_vertex` | Vertex mode (flush) |
| `2` | `Mesh_component_selection.mode_edge` | Edge mode (flush) |
| `3` | `Mesh_component_selection.mode_polygon` | Polygon mode (the teto `face` mode) |
| `4` | `Mesh_component_selection.mode_item` | Item (object) mode |
| `M` | `Material.Set` | Open the Set Material picker for the current selection |
| `Ctrl+M` | `Geometry.Merge.AtCenter` | Merge at center (moved off `M`) |

The mode keys are bound with the **exact modifier mask 0**. That places them in
the masked dispatch group, ahead of the mask-less hotbar slot bindings for the
same digits (`doc/editor/input_bindings.md`, and `Commands`' masked-group
partitioning). Escape is not a mode key: it is the modal-cancel and popup-close
key, and the picker closes on it.

Undo contract: one user gesture is one operation-stack entry. A material
assignment is one entry across every selected mesh; a re-assignment that
changes nothing records no entry; undo restores both geometries, the primitive
list, the materials, and the selection.

### 2.6 The legacy AppKit surface

The teto editor viewport is the one visible modeling surface in `Teto.app`,
and it lives in the `TetoEditor` workspace. The `Render` workspace is
render-only after the 2026-10-31 redesign: its raster camera view is retired
and the path-traced image is the one 3D pane in that tab. The AppKit shell
remains the CLI/headless path (scene setup, renders, tests) and is not extended
with polygon editing. Section 9 records this in `31-modeling-tools.md`, and
`42-render-workspace-layout.md` section 5.8 records the two-tab layout.

## 3. Current state

| Capability | Where | Today | Gap |
|---|---|---|---|
| Polygon topology | `teto::geometry::Geometry`, `GEO::Mesh` | true n-gon facets | keep; only the bridge triangulates |
| Component modes | `src/editor/tools/mesh_component_selection.*` | Object / Vertex / Edge / Face; keys `1/2/3/4`; `polygon` display and MCP name (`face` alias); click, box, paint, loop/ring, grow/shrink, conversion | convert/previous/boundary entries the backend does not yet expose |
| Polygon operations | `src/teto/geometry/teto_geometry/operation/*`, `src/editor/operations/*` | bevel, inset, knife, loop cut, extrude, slide, bridge, fill, dissolve, merge, subdivide, split/rip, separate, normals | surface them as one toolset; some catalog rows remain deferred |
| Material assignment | `Mesh_material_assign_operation`, `Polygon_material_assign_operation`, `Operations::assign_material`, `Material_paint_tool`, Properties | `M` opens the Set Material picker; component mode splits the selected facets into per-material primitive groups in one `Mesh`; item mode assigns every primitive; one undo entry | per-polygon drag-drop; same-material consolidation; bridge-count capture |
| Shader Tree | `tetopath_nodes_window.*` | read-only projection over the snapshot | authoring, write-back, selection persistence |
| Node graph | `nodegraph.h`, `nodegraph.cpp` | closed port table, `can_link()`, read-only | create/connect/delete authoring and undo |
| Bridge | `tetopath_scene_bridge.cpp` | one `MeshRef` per primitive, `Material.output -> MeshRef.material` | multi-primitive coherence and verification |
| Path tracer | `src/gpu`, `src/core` | Metal progressive path tracer | unchanged |
| Workspaces | `tetopath_nodes_window.*` was already Tetopath | `TetoEditor` modeling layout + `Render` layout | Action Center in `TetoEditor` |

## 4. Selection model

Modes are Item / Vertex / Edge / Polygon. The internal enum keeps
`Mesh_component_mode::face`; the UI, status line, docs, and MCP mode string
accept and display `polygon` (with `face` kept as an accepted alias). Mode
changes keep the existing flush/expand conversion semantics. Selection
survives topology edits through the existing element mappings; the material
split uses the extracted-geometry remap so the moved polygons stay selected.

## 5. Change propagation

```text
selection -> material assign (Operation)
          -> teto scene host notification (mesh/material changed)
          -> bridge snapshot rebuild (new generation)
          -> render supervisor restart/refine
          -> Teto Nodes + Shader Tree refresh from the same generation
```

No per-frame rebuild. The graph and tree read the snapshot generation; a tree
or graph edit writes the document and requests one rebuild.

## 6. Phases

| Phase | Scope | Gate |
|---|---|---|
| P0 | this page; baseline; doc 31/46 amendments; decisions above | docs only, reviewer can name every behavior change |
| P1 | mode keys 1/2/3/4; Polygon naming; convert/previous/boundary entries the backend already supports | landed 2026-10-31: `mesh_modeling_verify.py` checks each mode key; MCP accepts `polygon` |
| P2 | Action Center panel in `TetoEditor`: active tool, options, axis/space, snap, apply/cancel; last-used tool; honest disabled reasons | `TetoEditor` capture with the action center; option tests for Move/Extrude, Bevel, Inset, Loop Cut |
| P3 | `M` Set Material; per-polygon primitive groups; picker (search, recent, new material); drag-drop; bridge counts | assignment path landed 2026-10-31: `mesh_modeling_verify.py` covers assign, counts, undo/redo, no-op, item mode, vertex/edge refusal, two materials in one mesh; the bridge report now counts material links, tags, and default assignments, and `material_smoke` covers the tag/default contract. Open: per-polygon drag-drop's own gesture test |
| P4 | Shader Tree authoring: material rows, override cogs, effect/opacity/blend only where the plan consumes them, honest disabled states | `shader_tree_authoring_smoke` |
| P5 | Node graph authoring: create/delete/connect/disconnect, replace incoming, cycle/duplicate/closed-port tests, undo | full link matrix positive and negative tests |
| P6 | native layer stack (doc 46 P5) | only after P0-P5 and an explicit scene-format decision |
| P7 | polish, drag-drop, recents, presets, docs, handoff | final gate run |

### 6.1 Polygon toolset

The existing operations stay the implementation; the product surface is one
toolset (menu, toolbar, action center). Deferred catalog rows (symmetry, grid
fill, knife project, spin/screw) are not part of the first landed slices and
keep their `doc/plans/mesh_modeling.md` score.

### 6.2 Evidence rules

The Host analysis is a role/vocabulary map (subsystem names, command roles,
category relationships). No decompiled body, address, vendor string, icon, or
configuration text enters the repository. Raw CSVs stay outside it.

## 7. Gates

| Area | Test | Proves |
|---|---|---|
| Build | `scripts/build_teto.sh` | app builds and packages |
| Fork | `python3 tools/check_teto_fork.py` | `src/teto` / `imgui` untouched |
| Core | `./build.sh --test` | renderer and modeling regressions |
| Render | existing goldens / `render_smoke` | path tracer output unchanged |
| Selection | `mesh_modeling_verify.py` | modes, keys, gestures, operations, undo |
| Editor MCP | `ctest -R "Mcp_"` (tests-enabled tree) | commands, windows, MCP tools |
| Polygon material | `mesh_modeling_verify.py` (Set Material checks) | selection -> `assign_polygon_material` / `M` -> primitive group -> undo/redo -> item mode |
| Shader tree | `shader_tree_authoring_smoke` (P4) | tree edits are real and undoable |
| Node graph | `nodegraph_smoke` (P5) | link matrix, cycles, duplicates, undo |
| Bridge | bridge report + graph counts | N primitives -> N `MeshRef`s, N links, N tags; an unassigned primitive -> shared `Default Material` |

A visual gate always records the capture path and the MCP command; a UI claim
without a capture or an automated assertion is not a landing claim.

## 8. Code map

| Concern | Start here |
|---|---|
| Component modes and selection | `third_party/tetogui/src/editor/tools/mesh_component_selection.*`, `mesh_component_selection_tool.*` |
| Polygon operations | `third_party/tetogui/src/teto/geometry/teto_geometry/operation/*`, `src/editor/operations/*` |
| Component transform / extrude / slides | `third_party/tetogui/src/editor/transform/mesh_component_transform.*` |
| Material assign | `src/editor/operations/mesh_material_assign_operation.*`, `polygon_material_assign_operation.*`, `operations/operations_window.*` (M command and picker), `tools/material_paint_tool.*` |
| Per-polygon split | `src/editor/operations/polygon_material_assign_operation.*` (P3) |
| Separate selection | `src/editor/operations/separate_operation.*` |
| Input bindings | `src/editor/input_bindings_store.*`, `tools/*.cpp` |
| Workspaces / layout | `src/editor/editor_workspaces.*`, `config/editor/teto_layout.json`, `default_layout.json` |
| Action Center | `src/editor/tools/tool_window.*`, `hotbar.*`, `src/editor/windows/*` (P2) |
| Bridge | `src/teto/tetopath/tetopath_scene_bridge.*` |
| Shader Tree / graph UI | `src/teto/tetopath/tetopath_nodes_window.*` |
| Graph model / port table | `include/tetopath/nodegraph.h`, `src/core/nodegraph.cpp`, `include/tetopath/material.h` |

## 9. Amendments to existing pages

- `46-host-shader-tree-integration.md` section 0: the single document is the
  Teto/teto scene; the tetopath scene is the render projection.
- `31-modeling-tools.md` section 1: the triangle-only rule governs the AppKit
  surface; the teto editor viewport has real n-gon facets and is the one
  visible modeling surface in `Teto.app`.
- `42-render-workspace-layout.md` section 5.8: the root window has exactly two
  tabs, `TetoEditor` and `Render`. The Render tab is render-only; its raster
  camera view is retired and the teto perspective viewport lives in
  `TetoEditor`.

## 10. Open questions

- Same-material primitive consolidation (merge extracted geometry into an
  existing primitive with the target material) is deferred; measure whether
  repeated `M` produces a mesh with many same-material primitives in practice.
- Whether the material picker's "new local material" scope needs a scene
  library versus an asset-manager local item once P3 lands.
- Whether P2's Action Center replaces the Operations window's modal picker
  entry point or wraps it.

---

## Appendix A - What the Host analysis is used for

| Analysis file | Use | Do not conclude |
|---|---|---|
| `polygon_and_paint_selection.csv` | selection command family, SELop roles, per-type filters, previous/selection-stack | exact evaluation order or paint algorithm |
| `tool_pipe_writeup.csv` | action-center concepts: tool order/task/adjust, presets, selection-op pipe | that the tool-pipe implementation should be copied |
| `shader_tree_writeup.csv` | tree commands, effect/opacity/blend, node wire edits, scope | that group opacity/mask math is verified |
| `inputmap_default.csv` | pointer binding context split | that the export is a complete key map |
