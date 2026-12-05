# 42 - Render workspace layout

**Status:** in progress 2026-10-31. The Teto product uses the Host application
shell (`49-teto-host-app-shell.md`): the `Render` room below is one of eight
room tabs, and the `TetoEditor` modeling workspace is the stock editor's
first workspace. The render-only product surface described by
`48-teto-milestone.md` Part A was retired the same day. Landed and verified in
isolated runs: the Render workspace layout data, the builder root-leaf fix it
needs, the compact image-first header, the two-way
camera-view wiring, the explicit `KernelSettings.camera` selector with the
scene `render_camera` tag, the `Teto Nodes` material graph in the bottom pane,
the `Render Options` pane beside it, the `Graph` / `Shader Tree` tabs inside
`Teto Nodes` with the top-of-stack render icon, and the `TetoEditor` / `Render`
workspace tabs. The 2026-10-31 redesign retires the raster camera view from the
Render tab: the app has exactly two tabs, `TetoEditor` (the modeling workspace,
with the teto perspective viewport) and `Render` (image, node graph, render
options, item rail). The editable host Camera form/tab is still deferred.
**Sources:** user-supplied reference screenshot of the Spectral standalone
"Render" workspace (layout vocabulary only, no vendor assets copied);
`39-teto-tetogui-application-migration.md` (Teto app, `Teto Render`);
`25-render-camera.md` (explicit render camera, C0);
`39-phase2-teto-render.md` (render window, default layout);
`39-phase4-materials-lights.md` (`Teto Render Settings`);
`40-teto-tetogui-fork-restyle-plan.md` and `41-teto-cpp-style.md` (fork and
style rules).

## 1. Goal

Give Teto a Render workspace that reads like the reference application:

- top: live GPU path-traced render view, with transport controls in a toolbar
  directly beneath the image; the Render tab has no raster camera pane;
- the camera view (the teto perspective viewport looking through the render
  camera) stays in the `TetoEditor` workspace, not in the Render tab;
- bottom: the node graph editor;
- right: the scene item list (hierarchy) with its asset and property tabs;
- the existing Teto dark theme, unchanged: the layout does the work, not a new
  palette.

The reference is inspiration for arrangement and affordances. Teto keeps its
own window titles, commands, and defaults.

## 2. Current state

| Piece | Where | Today |
|---|---|---|
| Dock layout | `third_party/tetogui/config/editor/default_layout.json` | the Render workspace: render fills the top of the main column, node graph bottom, Render Options beside it, right rail full height; no raster camera pane |
| Layout builder | `third_party/tetogui/src/editor/editor_default_layout.cpp` | procedural `DockBuilder`; an empty target follows the current root leaf; selects each dock node's tab from placement order; a persisted ini always wins on startup |
| Workspaces | `third_party/tetogui/src/editor/editor_workspaces.*`; `config/editor/teto_layout.json`, `default_layout.json` | `TetoEditor` and `Render` tabs in the root window; each preset owns the visible window set and rebuilds the dock tree; the active name persists in user state |
| Visibility defaults | `config/editor/desktop_windows.json` | render, settings, render options, viewport, texture graph and palette, hierarchy, asset browser, properties, transform, physics, operations on |
| Live render | `src/teto/tetopath/tetopath_render_window.*` | image-first pane: icon toolbar directly under the image, settings popovers, transport status in the toolbar, diagnostics behind **Details**; no controls overlay the image |
| Render options | `src/teto/tetopath/tetopath_render_options_window.*` | Render / Environment / Shaders / Overrides tabs beside the node graph; resolution and sample budget share the render window state, environment writes the snapshot `SkyLight`, shader tables are read-only, and Overrides lists node-backed `MaterialOverride` cogs |
| Camera view | `windows/viewport_window.cpp` + `scene/viewport_scene_view.*` | raster viewport in the `TetoEditor` workspace; its bound camera is the camera the render view uses when a viewport is open |
| Render camera | `TetopathRenderWindow::camera_view_camera()` / `apply_camera_to_camera_view()` | two-way pane wiring: the render view follows the camera view, and the render window's camera combo changes the camera view |
| Node editors | `geometry_graph/`, `texture_graph/`, `graph/`; `src/teto/tetopath/tetopath_nodes_window.*` | `Teto Nodes` has `Graph` and `Shader Tree` tabs projecting the live render snapshot; `Texture Graph` and `Geometry Graph` are docked beside it and use the `ax::NodeEditor` canvas with a companion palette window |
| Item list | `windows/item_tree_window.cpp` via `Scene_root::make_browser_window` | `Scene Hierarchy [N]`, with `Asset Browser` and `Physics` in the same dock tree |
| Theme | Dear ImGui `StyleColorsDark` default | no Teto color override today |

## 3. Target layout

```text
+----------------------------------------------------+-------------------+-------------------+
| Teto Render (live image)                                               | Item List         |
|                                                                        | Scene Hierarchy   |
|                                                                        | Asset Browser tab |
|                                                                        | Physics tab       |
+------------------------------------------------------------------------+-------------------+
| Teto Nodes [Graph | Shader Tree]                    | Render Options    | Properties        |
| Texture Graph / Geometry Graph tabs                | Render / Env /    | Transform tab     |
|                                                    | Shaders / Overrides | Operations tab  |
+----------------------------------------------------+-------------------+-------------------+
```

The top pane is one render view: the raster camera view is retired from this
tab and lives in the `TetoEditor` workspace instead. The splitter between the
top row and the node graph runs under the render view, so the node graph spans
the main column. The right column runs the full height, matching the
reference's item list rail. The Render Options pane splits the bottom row
beside the node graph, so render size, environment, shader controls, and
overrides sit one glance from the network instead of behind a toolbar popover.

## 4. Panel mapping

| Reference pane | Teto window | Notes |
|---|---|---|
| Render viewport | `Teto Render` | `TetopathRenderWindow`; keep transport controls in the toolbar beneath the image |
| Camera view | `Viewport_window 1` (`$primary_viewport`) in `TetoEditor` | raster viewport through the render camera; not placed in the Render tab |
| Node graph | `Texture Graph` | `Texture_graph_window`; the shading/compositing network is the closest current analog. `Geometry Graph` can be tabbed beside it |
| Render options | `Render Options` | `TetopathRenderOptionsWindow`; Render / Environment / Shaders / Overrides tabs, docked right of `Teto Nodes`. The Shader Tree's top-of-stack render icon opens this pane |
| Node palette | `Texture Graph Palette` | dock as a left strip inside the node graph, or as a tab |
| Item List | `Scene Hierarchy [1]` | `Item_tree_window` |
| Content / asset list | `Asset Browser` | tab with the hierarchy |
| Lower item list | `Properties` + `Transform` | tab in the lower right |
| Command / status | existing status bar | no new window |

`Teto Render Settings` remains a tab in the `Teto Render` pane, so kernel,
camera, imager, and post controls stay one click from the image. Its tabs call
`TetopathRenderWindow::draw_settings_tab()`, the same code the toolbar popover
uses, so the two hosts cannot disagree about ranges or apply rules.

## 5. Changes

### 5.1 Layout data

`default_layout.json` is rewritten to the following placements. An empty
`target` means the current root leaf (the remaining side of the last root
split, which is the root dockspace before any such split); `fraction` is the
share of the root dockspace along the split axis, as the builder documents.

```json
{
    "placements": [
        { "window": "Asset Browser",       "target": "", "direction": "right", "fraction": 0.18 },
        { "window": "Physics",             "target": "Asset Browser" },
        { "window": "Scene Hierarchy [1]", "target": "Asset Browser" },

        { "window": "Teto Nodes",          "target": "", "direction": "down", "fraction": 0.45 },
        { "window": "Texture Graph",       "target": "Teto Nodes" },
        { "window": "Texture Graph Palette","target": "Texture Graph" },
        { "window": "Geometry Graph",      "target": "Teto Nodes" },
        { "window": "Render Options",      "target": "Teto Nodes", "direction": "right", "fraction": 0.22 },

        { "window": "Teto Render",         "target": "" },
        { "window": "Teto Render Settings","target": "Teto Render" },

        { "window": "Transform",           "target": "Asset Browser", "direction": "down", "fraction": 0.45 },
        { "window": "Operations",          "target": "Transform" },
        { "window": "Properties",          "target": "Transform" }
    ]
}
```

Order matters. Splitting the right rail first fixes its width for the whole
height; splitting the node graph next fixes its height. The remaining top leaf
is where `Teto Render` docks with no split, so the render view fills the main
column now that the raster camera view is not in this tab. The rail is built
from `Asset Browser` and `Transform` as the split targets and docks `Scene
Hierarchy [1]` and `Properties` into those same nodes last, which is the order
the verification run showed selecting the item list on the top tab row.

The builder in `editor_default_layout.cpp` gains one fix that this order needs:
an empty target follows the current root leaf (the remaining side of the last
root split) instead of the raw root dock id. `DockBuilderSplitNode` turns the
node it splits into an internal parent, so the old behavior tabbed a later
root placement into the wrong pane; the camera view landed in the render tab
during the first verification run. That bug is historical now: the Render
workspace no longer places the viewport at all.

`desktop_windows.json` must mark the panes the workspace shows as open:
`teto_render`, `teto_nodes`, `teto_render_options`, `Texture_graph_window 1`,
`texture_graph_palette`, `Hierarchy_window 1`, `Viewport_window 1`,
`asset_browser`, `properties`, `transform`, `physics`, `operations`. The
`Render` preset hides every window it does not place, so `Viewport_window 1`
is open for `TetoEditor` and hidden in `Render`. Leave `animation`, `create`,
`fly_camera`, `paint_tool`, `tool_properties` closed.

### 5.2 Render view

`TetopathRenderWindow::draw_frame()` draws only the rendered image. Before the
first frame arrives, the image area stays clear; there is no play button or
click target over it. Start, Pause/Resume, Restart, and Stop are all in the
transport group of the toolbar directly beneath the image.

The controls are a compact toolbar directly under the image, not above it.
`imgui()` reserves the toolbar, status, and optional Details height first, then
`draw_frame()` centers the image in the remaining area, and `draw_toolbar()` is
drawn at the bottom of the pane. The toolbar clusters are:

- transport: Start / Pause / Resume, Restart, Stop;
- settings families: Kernel, Camera, Imager, Post;
- chromatic aberration: an icon toggle that flips the post-layer enable and
  uses the active style while it is on;
- view/actions: Fit (plus zoom when Fit is off), Save, Details;
- the right side shows `state  pass/passes spp  gen N` when it fits.

Icons use teto's Material Design font (`material_design_font()`) with the
active ImGui style colors and `begin_button_style(Item_mode::active)` for
paused, Fit, Details, and the open settings tab. The icon macros are
re-declared in the render window translation unit because
`IconsMaterialDesignIcons.h` also defines non-inline arrays for the icon
browser; including it twice breaks the link (the same pattern as
`animation_window.cpp`).

Each settings button opens one popover on its family. The popover has a fixed
content column and a right-side icon tab rail (Kernel, Camera, Imager, Post).
Rows are a compact two-column layout: right-aligned label in a 150 px column,
control starting at 160 px, 180 px wide. Kernel groups Quality in a collapsible
section; Imager and Post show only knobs with a backend. Quality also exposes
the opt-in ray-cone image filter (`KernelSettings.rayConeFiltering`) and the
OV3 direct-light estimator (`BSDF only` / `NEE only` / `MIS`), which is the
light-experiment switch for the production path tracer. Camera is a selector
plus read-only projection diagnostics in this slice; camera framing stays a
viewport document edit.

The kernel tab uses a capped, scrolling content child so extra rows never push
the popover off screen.

Saving uses the default `teto-render.png` path; the path field stays in the
Details section. Errors and bridge notes render below the toolbar, never
between the image and the toolbar. Normal transport state lives only in the
toolbar; `draw_status_summary()` now prints just failures, skipped/approximated
counts, and action messages.

The render view no longer starts a generation when the scene bridge builds a
snapshot. It sits idle until the user presses Start in the bottom toolbar;
after that first start, scene, lighting, geometry, camera, and settings changes
restart the live render as before. `TetopathRenderWindow::render_started_`
carries the distinction: scene rebuilds restart only while it is set, so an
idle view stays idle.

"Live" here means the existing change-driven behavior: `start_render()` starts
the supervisor; scene, lighting, geometry, and camera changes set the dirty
flags and restart the same generation. A true unbounded progressive render is
not introduced by this layout work.

A camera edit is a stream, not an event: a tumble drag notifies once per
editor frame. Restarting on every notice would restart the path tracer at
frame rate and the image would never converge (verification saw 24
generations in 18 s before the fix). `TetopathRenderWindow` therefore writes
the camera into the snapshot on every notice but defers the restart until the
snapshot has not moved for 200 ms and two frames. A drag then costs one
restart after it settles; the same debounce covers the camera picker.

### 5.3 Camera view and render camera

The camera view is the teto perspective viewport in the `TetoEditor`
workspace; the Render tab has no raster pane. The live render still looks
through the same camera while a viewport is open. The pane-level wiring is
landed:

- `camera_view_camera()` reads the camera bound to the viewport window that
  shows the active scene, so the render follows the camera view even when the
  viewport's camera combo changes it;
- `sync_camera_from_camera_view()` notices such a change on the next editor
  frame and rewrites the snapshot's Camera item;
- `apply_camera_to_camera_view()` makes the render window's camera combo move
  the camera view to the same camera, so the two panes cannot drift apart.

Camera transform updates already call `Scene_host::on_camera_changed`, so
moving the camera view updates the render without polling.

The document-level C0 slice from `25-render-camera.md` now lands in the
snapshot: `TetopathSceneBridge` writes `KernelSettings.camera` to the selected
teto camera's name, names the snapshot `Camera` item with the same name, and
updates both when the camera changes. The scene's authored render camera has
the item tag `render_camera`; the startup scene tags `Camera A`, and a new
scene's sole camera is tagged. When no camera view is open, the render window
uses the tagged camera before the active/first fallback. While a viewport is
open it remains the source of truth, so the live image and the editor viewport
can be compared at one perspective; the two live in different tabs now, so the
comparison is a tab switch rather than a side-by-side pane.

The Details pane and the log expose the comparison: resolved camera item,
`KernelSettings.camera` selector, tag state, camera-view/live vertical FOV,
aspect, position delta, and forward delta. The regression gate parses the
`Teto render camera` and `Teto camera compare` lines and fails on a selector
mismatch or a nonzero FOV/pose delta.

Verified in an isolated run before the toolbar-only start control change:
starting the render built generation 1 through `Camera A` with selector
`Camera A` resolved and the tag present; a
45-degree `set_node_transform` of `Camera A` restarted generation 2, and the
captured frame changed composition. Two captures have different hashes and the
log shows exactly two generations. A second isolated run created `Scene 1`;
its sole camera `Camera` carried `render_camera`, the snapshot selector resolved
to `Camera`, and generation 2 logged the new scene's camera.

### 5.4 Render options pane

`Render Options` (`TetopathRenderOptionsWindow`, ini label
`teto_render_options`) is docked to the right of `Teto Nodes` and owns the
render-adjacent controls that are not scene content:

- **Render** -- resolution and sample budget. Both are the same state the
  `Teto Render` toolbar edits, through `TetopathRenderWindow::resolution_index()`
  / `set_resolution_index()` and `sample_budget()` / `set_sample_budget()`.
  A restart button reuses the current budget.
- **Environment** -- an `.hdr` path, equirect rotation, and intensity. The
  bridge writes them into the snapshot's `SkyLight` item on the next rebuild;
  an unreadable path disables Apply instead of letting the renderer fail
  silently. Empty keeps the bridge's flat ambient sky, which is the only
  environment an teto scene carries.
- **Shaders** -- a read-only table of the snapshot's `Material` items, their
  channel counts and incoming links, plus the selected material's channels.
  Editing stays in `Teto Nodes`; the P5 layer stack compiles into these
  materials.
- **Overrides** -- the node-backed cog override table. It lists every
  `MaterialOverride` in the snapshot with its base material, active/disabled
  state, and authored channels, then the surface table with the assigned
  material or cog chain (for example `Ball (cog) <- Base Metal`). The pane also
  counts surfaces through the override chain; it never claims a plan consumer
  that does not exist. An override replaces only the channels it authors and
  inherits the rest (`design/46-host-shader-tree-integration.md` section 16).

The pane is the home for the Shader Tree's top-of-stack render icon: the icon is
the first row of the stack and calls
`TetopathRenderOptionsWindow::focus_tab(Tab::render)`, which shows the pane,
selects its dock tab, and selects the `Render` tab. The pane is also reached
from its own dock tab and the Window menu; there is no second options store.

### 5.5 Node graph

The bottom pane is `Teto Nodes` (`design/39-phase5-material-node-editor.md`
section 3.2): a read-only projection of the live render snapshot through
`tetopath::layout_graph()`, with selection, inspection, pan/zoom, and link
visibility. `Texture Graph` and `Geometry Graph` are tabbed beside it, so the
existing network editors stay one click away while the material graph remains
read-only. A dedicated render graph (passes, camera, output) is deliberately
not invented here; when it exists it takes the bottom pane and the material,
texture, and geometry graphs become tabs.

The companion palette is docked as a tab in the graph pane in the first slice.
A left strip (`direction: "left"`, fraction 0.15) is the alternative if the
palette is used continuously.

`Teto Nodes` itself has four internal tabs. `Graph` is the default and keeps
the `##teto_nodes_canvas` submission the capture gate expects. `Shader Tree`
(`design/46-host-shader-tree-integration.md` section 8) is a read-only layer
view of the same snapshot: a top-of-stack render row whose icon opens `Render
Options`, the `Material` stack with incoming texture links and its cog
`MaterialOverride` rows, the surfaces each material is assigned to through the
override chain, and a collapsed inert `Source nodes` section. `Source` and
`Coverage` are the P4 report views: the imported source tree with status
badges and a "why?" inspector, and the catalog/report table with an evidence
pane. `Graph` is the first internal tab, so a freshly built layout opens on it
while the other views stay one click away.

### 5.6 Item list

`Scene Hierarchy [1]` is the item list. `Asset Browser` and `Physics` become
tabs in that node, not separate split panes, so the rail stays one column.
`Transform` starts the lower half of the rail and `Properties` tabs with it
(plus `Operations`). The hierarchy's existing header item and content-library
nesting are unchanged.

### 5.7 Theme

No palette change. The reference's neutral dark grays are already close to
Dear ImGui's `StyleColorsDark`; Teto keeps its current colors, fonts, and
spacing. The overlay draws from the active style colors so a future theme
change carries it along.

### 5.8 Workspace tabs

The root window carries a `TetoEditor` / `Render` tab bar
(`Workspace_manager::draw_tab_bar()`) and no third tab. Each workspace is a
named layout preset:

- `config/editor/teto_layout.json` is the `TetoEditor` modeling layout
  (operations rail, scene hierarchy rail, teto perspective viewport);
- `config/editor/default_layout.json` is the Render layout (section 3), which
  is render-only: no raster viewport is placed in this tab;
- the manager shows every window the preset places, hides the rest, and
  rebuilds the dock tree through the same `DockBuilder` path;
- the active workspace is persisted in user state and restored on the next
  launch. A persisted ImGui ini still wins over the preset on startup, because
  it records the user's own arrangement of that workspace;
- `Workspace.Render` / `Workspace.TetoEditor` are the command and MCP entries.
  A persisted `Teto` selection from before the rename falls back to the
  `TetoEditor` workspace.

The applied callback is deferred by one frame through
`queue_dock_operation()`. Rebuilding the tree creates windows that were hidden
in the previous workspace; each one focuses itself as it appears, so a focus
request made during the rebuild is stolen by the last window to submit. The
deferred callback runs after the new dock nodes and tab bars exist, then
requests focus for the workspace's working pane (the material graph after
`Render`). `Imgui_window::begin()` selects the window's dock tab explicitly,
because this ImGui fork no longer routes docked-window focus through the tab
bar's `SelectedTabId`.

## 6. Staging and verification

The bundled `config/` is copied into the support directory only when
`.teto-resources` is missing, and a persisted `desktop_window_imgui_host_imgui.ini`
always wins over `default_layout.json`. To see a new default layout:

1. Back up the live ini (already done in `runtime/ui-layout-backup/2026-10-30/`).
2. Remove `~/Library/Application Support/Teto/config/editor/desktop_window_imgui_host_imgui.ini`.
3. Remove `~/Library/Application Support/Teto/.teto-resources` so the staged
   `config/editor/*.json` is refreshed.
4. Launch `build/teto/bin/Teto.app`.

Verification: `tools/phase2_teto_capture.sh` runs against an isolated support
root, selects the `Render` workspace, clicks `Start` in the bottom toolbar,
waits for generation 1, captures the window, and quits. The 2026-10-30 run showed the old
pane order with the camera view at the top right. The 2026-10-31 redesign
changes what the capture must show: `Teto Render` fills the top of the main
column, no `Viewport_window` is visible in the Render workspace, the node
editor runs across the bottom, `Render Options` sits beside it, and `Scene
Hierarchy [1]` is selected in the item-list rail. `get_imgui_windows` reports
the viewport window as hidden; the right rail 9/10, node graph 5, and
`Render Options` 6 dock ids are unchanged. The checker fails on a visible
`###Viewport_window` window in the Render workspace, so the retired pane cannot
come back silently.

The Shader Tree was checked through the MCP UI driver: selecting the `Shader
Tree` tab lists the snapshot's material stack and texture links; clicking the
top-of-stack render icon focuses `Render Options` and selects its `Render`
tab; the icon tooltip reads "Render options: size, environment, shaders,
overrides". After `Workspace.Render`, `Teto Nodes` is the focused window, so
the working pane is selected rather than whichever newly created window
submitted last.

The camera-view wiring was checked separately: `set_node_transform` rotated
`Camera A` by 45 degrees after a toolbar-started generation 1; the log
reached generation 2 and the before/after captures differ. The log also
reported `Teto render camera: item 'Camera A' selector 'Camera A' resolved`
with the tag present, and `Teto camera compare` reported zero FOV, position,
and forward deltas. A second isolated run created `Scene 1`; the snapshot
resolved its tagged `Camera` as well. The same contract still holds with the
viewport in `TetoEditor`: the render window finds that viewport even while the
Render tab is selected and the viewport is hidden, so the comparison lines and
the tagged-camera fallback are unchanged. A second run of the capture script is
the regression gate for the layout and the camera match.

## 7. Risks and open questions

- **Persisted layouts hide the change.** A user who has ever run the app keeps
  the old ini; the plan therefore ships with the staging steps above and a way
  to reset the layout (Window menu or a Reset Layout command) rather than
  silently rewriting a user's arrangement.
- **Node graph choice.** `Texture Graph` is the best current fit; a future
  render graph may want the pane. Tab placement keeps that swap cheap.
- **Camera wiring depth.** The panes share a camera by reading and writing the
  viewport's bound camera, and the snapshot now carries an explicit
  `KernelSettings.camera` selector plus the `render_camera` scene tag. What is
  still missing is the editable host Camera form/tab and a document-level
  selection that survives without any viewport. The tag fallback covers the
  latter for scenes this app creates.
- **Pane count.** Five right-rail tabs (`Scene Hierarchy`, `Asset Browser`,
  `Physics`, `Properties`/`Transform`/`Operations`) can crowd a narrow rail.
  The reference keeps two lists; Teto may fold `Physics` and `Operations`
  into the Window menu instead after the first screenshot review.
