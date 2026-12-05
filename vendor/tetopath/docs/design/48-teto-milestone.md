# 48 - Teto render-only milestone and map blueprint

> **Status note (2026-11-01).** The tetogui application migration this document was written for was abandoned and removed (see the 2026-11-01 decision in `PROJECT.md`). This page is retained because tetopath core code (`src/core/multires.cpp`, `src/core/selection.cpp`, the supervisor/live work) cites it as its specification. The standalone Teto app now lives at `<analysis-workspace>/project/idk/teto`.


**Status:** in progress 2026-10-31. Part A (render-only app surface) M0-M1
landed. Part A is superseded by `49-teto-host-app-shell.md`: the Teto app is
now the full teto editor with a Host 17.1-style shell. Part B (map layers)
M2-M6 proposed. The milestone is one document on
purpose: the app cut and the map model share one gate list and one file map.

**Sources:** `42-render-workspace-layout.md` (the two-tab layout this page
retires for the product), `47-teto-polygon-editor.md` (multires and the
P-series phase vocabulary), `46-host-shader-tree-integration.md` (one document,
tree/graph projections), `include/tetopath/multires.h` and
`src/core/multires.cpp` (the layer model the map blueprint follows), the
external decompilation workspace (`<decomp>/MAPPING.md`,
`<decomp>/analysis/functions_lx_demangled.csv`,
`<decomp>/analysis/xrefs_lx.csv`) for map vocabulary only.

---

# Part A - Render-only app surface

## 1. Goal

The Teto app is a renderer with a render workspace, not the full stock teto
editor. It keeps the pieces added for the Teto product:

- the workspace tab bar;
- `Teto Render` with `Teto Render Settings` as a tab;
- `Teto Nodes` with its `Graph` and `Shader Tree` tabs;
- `Render Options`;
- the `Physics` window, reserved for its own workspace tab.

Every other stock tetogui window (Hierarchy, Asset Browser, Properties,
Transform, Operations, viewport, texture/geometry graph, palettes, and the
remainder of the window list) is not part of the product surface: it is not
placed in a layout, not listed in the Window menu, and not restored at
startup. The stock window classes remain compiled because the renderer and
scene services still reference some of their shared state; deleting that
construction is M2.

## 2. Product contract

### 2.1 Visible surface

| Surface | Window label | Source |
|---|---|---|
| Workspace tabs | none (host tab bar) | `src/editor/editor_workspaces.cpp` |
| Render image and transport | `teto_render` | `src/teto/tetopath/tetopath_render_window.*` |
| Kernel/camera/imager/post settings | `teto_render_settings` | `src/teto/tetopath/tetopath_settings_window.*` |
| Material graph and Shader Tree | `teto_nodes` | `src/teto/tetopath/tetopath_nodes_window.*` |
| Render / Environment / Shaders / Overrides | `teto_render_options` | `src/teto/tetopath/tetopath_render_options_window.*` |
| Physics (reserved tab) | `physics` | `src/editor/physics/physics_window.*` |

### 2.2 Removed from the surface

`Hierarchy_window N`, `Viewport_window N`, `Texture_graph_window N`,
`Geometry_graph_window N`, `asset_browser`, `operations`, `properties`,
`transform`, `texture_graph_palette`, and the remaining stock labels in
`config/editor/desktop_windows.json`.

They are absent from:

- `config/editor/default_layout.json`;
- `config/editor/desktop_windows.json` (all stock labels are `false`);
- the `Window` and `Developer` menus;
- viewport restoration at startup;
- the scene-create path that used to build the Hierarchy window and the
  raster viewport window.

### 2.3 Physics tab

`physics` stays in the product window set so the tab lands without reopening
the window plumbing. It is closed today (`"physics": false`) and is not placed
in the Render layout. M3 adds the workspace preset and the layout.

## 3. Changes landed

| Change | File |
|---|---|
| Product window predicate and build scope | `src/editor/editor_product_scope.hpp`, `.cpp` |
| Hide + unmenu every non-product window after startup | `src/editor/editor.cpp` (`apply_product_window_scope`) |
| Load only the `Render` workspace in the product build | `src/editor/editor_workspaces.cpp` |
| Window/Developer menus list product windows only; no Open All/Four View in the product | `src/editor/app_windows.cpp` |
| Render layout with render, nodes, options, settings | `config/editor/default_layout.json` |
| Stock visibility defaults all closed | `config/editor/desktop_windows.json` |
| No Hierarchy window from the default scene | `src/editor/editor.cpp` (`create_default_scene`) |
| No viewport window from scene resources or scene create | `src/editor/operations/scene_builder_viewport_resources_operation.cpp`, `src/editor/scene/scene_commands.cpp` |
| No viewport restore at startup | `src/editor/editor.cpp` |

The stock editor build (`TETO_APP` off) keeps the two workspaces and the full
window set: `editor_product_scope.cpp` returns `true` for every label when
`c_render_only_app` is false.

## 4. Part A gates

| Gate | Command | Proves |
|---|---|---|
| App build | `scripts/build_teto.sh` | `Teto.app` builds with the product scope |
| Fork | `python3 tools/check_teto_fork.py` | `src/teto` and `imgui` untouched |
| Docs | `python3 third_party/tetogui/scripts/check_doc_links.py` | every doc reference resolves |
| Core | `./build.sh --test` | no renderer or CLI regression |
| Manual | launch `Teto.app` | only the Render tab and the Teto panes appear; Window menu lists five labels; Physics is closed |
| Layout | inspect `desktop_windows.json` | every stock label is `false` |

A UI claim without a launch or an automated assertion is not a landing claim.

## 5. Part A milestones

| Milestone | Scope | State |
|---|---|---|
| A0 | Product predicate, window hide/menu filter, render-only layout and visibility config | landed 2026-10-31 |
| A1 | Suppress Hierarchy and viewport creation in the product scene path | landed 2026-10-31 |
| A2 | Delete dormant stock window construction and decouple the remaining services (`m_operations`, `m_properties`, `m_editor_windows`, graph windows) from `App_context` | proposed |
| A3 | Physics workspace preset, layout, and visibility | proposed |
| A4 | Remove `teto_layout.json` and the TetoEditor loader from the product build | proposed |
| A5 | Final launch capture, no-stock-window assertion, handoff | proposed |

A2 is the only step that removes code rather than hiding it. It lands only
when every `App_context` consumer has an explicit null policy; a null pointer
that happens to be unused is not a decoupling.

---

# Part B - Map layer blueprint

## 6. What "map" means here

A map is per-element authored data attached to a mesh: a scalar, vector,
colour, or UV value on vertices, corners, or faces. The blueprint covers the
model, the portable API, the native file envelope, and the editor surface. It
does not copy a vendor format or a decompiled implementation.

The model follows `MultiResMesh` deliberately:

```text
value(element) = base(element)
               + baked(element)
               + sum(enabled layer(element) * opacity)
```

The same rules apply:

- layers are not a second document;
- all layers of a set live at one domain and one element count;
- a domain or topology change with layers present is refused, never silently
  resampled;
- `bake` folds a layer into the baked accumulator; inverse projection into the
  base is not claimed;
- the native envelope is `tetopath-map` version 1, deterministic JSON;
- no vendor import (`.mul`, `.mres`, `.vmap`, or equivalent) in the first
  slices.

## 7. Decomp evidence (vocabulary only)

The external decompilation workspace maps the Host plugin. Only role and
vocabulary are used; no decompiled body, address, vendor string, icon, or
configuration text enters this repository.

| Evidence | Role in the blueprint |
|---|---|
| `CLxUser_MeshMap` | a mesh exposes a map collection that can be enumerated and selected |
| `CLxVertexMapSelection` with nested `MapInfo`, `Include`, `GetList`, `First` | named map selection: a list of map entries, filtered by include rules |
| `CLxUser_VMapPacketTranslation` | map packet read/write on a mesh element stream |
| `CLxLoc_TableauVertex` | map values are bound to vertex attributes for rendering |
| string xrefs `vmap`, `uvMap`, `imageMap`, `vmapTexture`, `displacementMapType`, `vertexmaptransfer.graph` | confirms the map families and the transfer operation as user-facing vocabulary |

What the evidence does **not** establish: exact packet layout, default values,
interpolation rules, or the evaluation order. Those are Teto decisions below,
tested by the CPU oracle.

## 8. Map model

### 8.1 Domains and kinds

```cpp
enum class Map_domain { vertex, corner, face };
enum class Map_kind   { scalar, vector, color, uv };
```

- `vertex`: one value per evaluation vertex (weights, masks, displacement
  magnitude).
- `corner`: one value per face corner (UVs, corner colours).
- `face`: one value per face (material group id, selection tags).

`uv` is a `corner` map with two components. `color` is four components. A set
holds one domain and one kind; mixing them is a caller error, not a silent
conversion.

### 8.2 Layer

```cpp
struct Map_layer {
  std::string       name;
  double            opacity = 1.0;
  bool              enabled = true;
  std::vector<float> value;  // element_count * component_count
};
```

The value count is derived from the set's domain, element count, and kind. A
layer whose size does not match is rejected by `set_layer` and by
`deserialize`.

### 8.3 Set

```cpp
class Map_set {
 public:
  bool set_base(Map_domain domain, Map_kind kind, size_t element_count,
                std::string* err = nullptr);
  void clear_layers();

  int  add_layer(const std::string& name = {}, std::string* err = nullptr);
  bool remove_layer(int index, std::string* err = nullptr);
  int  duplicate_layer(int index, std::string* err = nullptr);
  bool rename_layer(int index, const std::string& name,
                    std::string* err = nullptr);
  bool set_opacity(int index, double opacity, std::string* err = nullptr);
  bool set_enabled(int index, bool enabled, std::string* err = nullptr);
  bool set_value(int index, size_t element, const float* value,
                 std::string* err = nullptr);
  bool apply_layer(int index, std::string* err = nullptr);
  bool merge_layers(int target, int source, std::string* err = nullptr);

  float value_at(size_t element, int component) const;
  std::vector<float> evaluate() const;

  std::string serialize() const;
  bool deserialize(const std::string& text, std::string* err = nullptr);
};
```

Names are made unique with a `.N` suffix, empty names become `Layer N`, and
the active index is persisted. The API is independent of `Scene`, `Material`,
and the graphics device, exactly like `MultiResMesh`, so the CLI and the tests
can exercise it headlessly.

### 8.4 Evaluation order

1. start from `base`;
2. add `baked`;
3. walk layers in index order; skip disabled; add `value * opacity`.

The order is part of the format. Reordering layers changes the result when
values are not commutative (for example integer face tags); the UI shows the
order and the file stores it.

### 8.5 Envelope

```json
{
  "format": "tetopath-map",
  "version": 1,
  "domain": "vertex",
  "kind": "scalar",
  "element_count": 1024,
  "components": 1,
  "base": [0.0, 0.0],
  "baked": [0.0, 0.0],
  "layers": [
    { "name": "Mask", "opacity": 1.0, "enabled": true, "value": [0.0, 1.0] }
  ],
  "active_layer": 0
}
```

Floats are serialized with the shared deterministic writer. The format has no
vendor magic, no compression, and no binary sidecar.

## 9. Part B milestones

| Milestone | Scope | Gate |
|---|---|---|
| B0 | this blueprint; domain/kind decision; no vendor import | reviewer can name every behavior and every refusal |
| B1 | `Map_set` model + `map_smoke` CPU oracle: add/remove/duplicate/rename, opacity/enable, set value, evaluate, bake/merge, refusal on size and domain change | `map_smoke` |
| B2 | `tetopath-map` serialize/deserialize round-trip, deterministic bytes, version refusal | `map_smoke` round-trip and byte-stability cases |
| B3 | CLI commands `map.create`, `map.add_layer`, `map.set_value`, `map.evaluate`, `map.save`, `map.load` | `cli_smoke` additions |
| B4 | Editor surface: a map panel in the modeling workspace only, list + active layer + opacity/enable, numeric read-out | launch capture + panel smoke |
| B5 | Multires bridge: a vertex `scalar` displacement map samples into `MultiResMesh::add_delta`; the map stays the authored document and the multires layer is the bake | `multires_smoke` extension |
| B6 | Polish: recents, rename, presets, docs, handoff | final gate run |

B4 is the only editor-surface milestone, and it belongs to the modeling
workspace, not the render-only product. It lands after A2/A3 so the two
surfaces do not compete for the same window plumbing.

## 10. Combined gate list

| Area | Test | Proves |
|---|---|---|
| Build | `scripts/build_teto.sh` | product app builds and packages |
| Fork | `python3 tools/check_teto_fork.py` | `src/teto` and `imgui` untouched |
| Core | `./build.sh --test` | renderer, CLI, and modeling regressions |
| Docs | `python3 third_party/tetogui/scripts/check_doc_links.py` | links and header lines |
| Map model | `map_smoke` | layers, evaluation, refusal rules |
| Map IO | `map_smoke` | `tetopath-map` round-trip, determinism |
| Route | `cli_smoke` | `map.*` commands |
| Multires | `multires_smoke` | displacement map -> layer bake |
| Product surface | launch capture | only five product labels are reachable |

## 11. File map

| Concern | Start here |
|---|---|
| Product window predicate | `third_party/tetogui/src/editor/editor_product_scope.*` |
| Window hide + menu filter | `third_party/tetogui/src/editor/editor.cpp`, `app_windows.cpp` |
| Workspaces | `third_party/tetogui/src/editor/editor_workspaces.*` |
| Render layout | `third_party/tetogui/config/editor/default_layout.json` |
| Visibility defaults | `third_party/tetogui/config/editor/desktop_windows.json` |
| Teto panes | `src/teto/tetopath/tetopath_*_window.*` |
| Multires reference model | `include/tetopath/multires.h`, `src/core/multires.cpp`, `tests/multires_smoke.cpp` |
| Map model (B1) | `include/tetopath/map.h`, `src/core/map.cpp`, `tests/map_smoke.cpp` |
| Map CLI (B3) | `src/cli/`, `tests/cli_smoke` |
| Decomp evidence | external workspace; cite reports and CSV rows only |

## 12. Risks and open questions

- **Dormant window cost.** A2 is deferred because several stock windows own
  shared services. Hiding them is safe; deleting them needs an owner-by-owner
  audit. Do not delete a window whose `App_context` pointer another subsystem
  dereferences without a null check.
- **Physics tab scope.** The window label is reserved, but the tab needs a
  layout and a visible default. It is not part of A0/A1.
- **Map domain changes.** Refusing a change with layers present is deliberate,
  but the editor must explain it in the UI rather than fail silently.
- **Face maps and material groups.** A face map is not a replacement for the
  per-polygon primitive-group material model in design 47; the first slices
  keep the two separate.
- **Float determinism.** The envelope must reuse the project's deterministic
  float writer; a decimal round-trip that is not bit-exact is not a map format.

## 13. Amendments

- `42-render-workspace-layout.md`: the two-tab layout describes the stock
  editor. The Teto product is render-only (this page, Part A); the modeling
  workspace and its panes stay available in the stock build.
- `47-teto-polygon-editor.md`: the multires layer model is the direct template
  for `Map_set`; the polygon editor remains the modeling surface and the map
  panel lands there (B4).
