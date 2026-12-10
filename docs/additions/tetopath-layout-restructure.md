# tetopath workspace: making tetopath Operandi's centre

**Status:** implemented 2026-12-10. Phases 1–4, 6 and 7 are in; Phase 5's
Shading toolbox set is deferred (the layout's Workspace/Nodes/Status tabs
are in place). Provisional choices are marked *(provisional)*; the
maintainer can overrule any of them.
**Related:** [tetopath-replaces-cycles.md](tetopath-replaces-cycles.md),
[tetopath-render-gui.md](tetopath-render-gui.md),
[tetopath-live-renderer.md](tetopath-live-renderer.md),
[tetopath-integration-todo.md](tetopath-integration-todo.md),
[docs/WORKSPACE_LAYOUT.md](../WORKSPACE_LAYOUT.md),
[docs/UI_BIBLE.md](../UI_BIBLE.md) §14 (UIC-190..201, UIC-300).

This note plans a **Tetopath layout** and the small set of panels it needs,
so the fork's daily workspace is built around the live tetopath render instead
of treating the renderer as a window opened from a modelling layout. It is
UI and workspace work; the renderer itself is already the fork's only engine
(Phases 1–4 of [tetopath-replaces-cycles.md](tetopath-replaces-cycles.md)).

## Where the design comes from

Two sources, both the maintainer's own work:

- A screenshot of Modo 17.1 with the **Tetopath** kit layout
  (`Screenshot 2026-12-10 at 2.01.20 AM.png`).
- The kit's own layout and controls in
  `/Volumes/build/devel/projects/teto3d_cpp/project_merger/tetopath-old/tetopath_modo`
  (the owner's project): `resources/Configs/Tetopath_Layout.cfg`,
  `Tetopath_RenderView.cfg`, `Tetopath_Kernel.cfg`, `Tetopath_Nodes.cfg`, and
  `src/live_controls_view.*`, `src/live_kernel_view.mm`,
  `src/live_stats_view.mm`.

No Modo application, guide or SDK material was read for this plan. The kit's
own code is the reference for workflow intent only: Operandi is one process
with the renderer linked in, so the kit's sidecar, socket protocol,
`.lxo` handoff and "Send to tetopath" export do **not** carry over.

There is no tetopath **Qt** integration to port: the kit's panes are AppKit
custom views written in Objective-C++ (`live_controls_view.mm`,
`live_kernel_view.mm`, `live_stats_view.mm`, `teto_node_pane.mm`). Qt appears
only in unrelated sibling projects (`qt-compositor`, `teto3d_cpp/tools/qt_app`),
not in the tetopath kit. This plan takes the kit's *workflow* as inspiration,
not its toolkit.

### The reference workspace

The kit's `Tetopath_Layout.cfg` describes it as:

```text
+----------------------------------------------------------------------+
| Live Render strip: dot | Live | Sync | Pause | Snapshot |           |
|                     Exposure EV | Quality | status                  |
+------------+-----------------------------------+---------------------+
| Material   |            3D view               | Shader Tree         |
| Tools      |                                   |                     |
| (overrides,|                                   +---------------------+
|  create    +-----------------------------------+ Properties /        |
|  nodes,    | Tetopath Live toolbar (icons)     | Material / Channels |
|  scene)    +-----------------------------------+                     |
|            | Workspace | Nodes | Status        |                     |
+------------+-----------------------------------+---------------------+
| Timeline                                                             |
+----------------------------------------------------------------------+
```

The screenshot shows the same pieces: a top **Live Render** strip (Live,
Sync, Pause, Snapshot, Exposure `0.00 EV`, Quality `Normal`, "not running —
press Live"), **Material Tools** on the left (overrides, create nodes, scene
with "Send to tetopath", Export .lxo, Scene Info, Dump Wiring), the
**3D view** in the middle with a **Tetopath Live Toolbar** and
Workspace/Nodes/Status tabs underneath, and **Shader Tree** over
Properties/Channels on the right.

The kit's live strip is deliberately small and stateful:

- one **Live** button: start the sidecar, sync the scene, turn on auto-sync
  and open the render window; press again to stop;
- **Sync**: re-export, translate and load the scene into the running sidecar;
- **Pause/Resume**: hold sampling without throwing the film away;
- **Snapshot**: write the retained film;
- **Exposure** (EV) and **Quality** (Draft / Normal / Extended / High);
- status dot and status text;
- a pop-over adds **Statistics** and **Kernel**.

The Kernel palette has **Kernel / Environment / Status** tabs and renders
the renderer's own knob table; the Statistics window is a dark overlay over
the film. `tetopath.layout` restores the whole workspace.

## What Operandi already has

- **tetopath is the only engine.** The Preview is progressive Metal (CPU
  oracle in tests), final stills go through
  `operandi_tetopath::still::render_still`, and the engine picker is gone.
- **Preview** (`preview_ui.rs`): its own window or a dockable panel; header
  (activity dot, Options, Effect, Status/Pause, Lock); a render toolbar under
  the picture (Engine: tetopath + capability badge, Camera, Shading, LUT,
  Exposure EV, Kernel); Preview Settings, Kernel palette, Engine
  Capabilities; Options > Save Image; automatic scene updates
  (`options.automatic_updates`) and pause/resume with samples kept.
- **Render window** (F9 / Render Frame Range): final stills, history, Render
  Outputs, Image Processing.
- **Panels**: Shader Tree, Node View, Schematic, Properties, Items, Groups,
  Tool Properties, Render Passes, Statistics (mesh counts), Command History,
  plus the Preview and Render panels. All register in
  `window_layout/panel_registry.rs` (UIC-157).
- **Layouts**: shipped JSON files in `assets/layouts` (`Model`, `UV`,
  `Animate`, `Render`), listed by `build.rs`, switched with
  `layout.restore` (UIC-190, UIC-198). The Layouts menu lists them
  automatically. A layout is data; adding a built-in layout means adding a
  file (UIC-190), not new code.

### The gap

There is no **Tetopath** workspace and no live strip. The `Render` layout
opens the Preview window (`open_command: "preview"`) but keeps the modelling
arrangement: the Preview is separate, the render toolbar belongs to the
Preview window, and there is no one-click Live/Sync/Snapshot/Quality strip in
the main window. Shader Tree, Node View and Schematic are arranged for
modelling, not for a render-first workspace. A user who wants to live-render
has to open the Preview, find its toolbar, and arrange panels by hand.

## Target layout

The first version follows the three-column shape the UI bible requires for
shipped layouts (UIC-196) and the kit's arrangement:

```text
+--------------------------------------------------------------------------+
| Live Render strip: [dot] Live | Sync | Pause | Snapshot |               |
|                    Exposure 0.00 EV | Quality Normal | status/statistics |
+--------------+-------------------------------------+---------------------+
| Toolbox      |  Live Render  |  3D View            | Shader Tree         |
| (Shading set)|  (Preview panel, front tab)         |                     |
|              |                                     +---------------------+
| Tool         +-------------------------------------+ Properties |        |
| Properties   |  Workspace | Nodes | Status          | Node View          |
+--------------+-------------------------------------+---------------------+
| Timeline (optional; keeps the Animate layout's strip when enabled)       |
+--------------------------------------------------------------------------+
```

- **Top:** a new thin **Live Render** panel: the kit's strip, in Operandi
  terms.
- **Left:** the normal toolbox and Tool Properties (UIC-196), with a new
  **Shading** toolbox set whose form holds the kit's "Material Tools"
  actions: New Material, Create Instance, Select Instances, Select Source,
  Layout Schematic, New SDF item, New OSL surface, Sync Live, Scene Info.
  The set is a form (UIC-210) and belongs to the toolbox, not the layout
  (UIC-211), so it is available in every layout.
- **Centre:** a tab group with **Live Render** (the dockable Preview, front)
  and **3D View** (one click away for modelling/navigation), so the live
  picture is the centre without removing the viewport.
- **Right:** **Shader Tree** on top; **Properties** and **Node View** below.
- **Bottom of the centre:** **Workspace** (Schematic) | **Nodes**
  (Node View) | **Status** (Command History and the renderer's notes).
- **Timeline:** only if the animation switch is on; otherwise omitted.

### Mapping the kit to Operandi

| Reference (kit) | Operandi today | Plan |
|---|---|---|
| `tetopathControls` live strip | Preview header + render toolbar | new **Live Render** panel; same operations |
| Live / Stop | Preview open + status | Live opens the Preview and starts; Stop closes it |
| Sync (export + load) | automatic scene updates + `restart_preview` | **Sync Now** restarts the Preview from the current scene; **Auto** toggles `automatic_updates` |
| Pause / Resume | status button | same, in the strip |
| Snapshot | Options > Save Image | one-click **Snapshot** to Pictures + history |
| Exposure EV | render toolbar | same, in the strip |
| Quality Draft/Normal/Extended/High | Samples + Noise Threshold | preview-only **Quality** presets |
| Status dot + text | header dot + status bar | same, in the strip |
| Statistics overlay | Preview status bar (samples) | reuse it; a compact overlay only if it earns its place *(provisional)* |
| Kernel palette | Kernel palette | keep; add Environment/Status tabs only if the separate panels do not suffice *(provisional)* |
| Material Tools | Shader Tree + Node View + Properties | **Shading** toolbox set + Shader Tree |
| Workspace / Nodes / Status tabs | Schematic / Node View / Command History | bottom tab group |
| Shader Tree above Properties | already possible | right column |
| Timeline | Animate layout only | optional strip |
| `Send to tetopath`, Export .lxo | none needed | **Sync Now**; no file handoff, no sidecar |

## Phases

Each phase is shippable on its own and leaves the app working.

### Phase 0 — inventory and decisions (this note)

- Confirm the target above and the provisional choices.
- Read the UI bible sections the work touches: UIC-155..157 (panels),
  UIC-190..201 (layouts), UIC-210..216 (forms), UIC-300 (guide page).
- No code.

### Phase 1 — the shipped Tetopath layout (data only)

Implemented; `order` is `-1` (first and starred), the lead decision for
"recommended".

- Add `crates/operandi-app/assets/layouts/tetopath.json`:
  `name: "Tetopath"`, `order: 4` (after Render; *(provisional)* it could be
  0 if the maintainer wants it first), `starred: true`,
  `open_command: "preview"`, `mode_bar_bottom: true`.
- Three columns: toolbox + Tool Properties left; centre tab group with
  `Preview` in front and `3D View` behind; right Shader Tree above
  Properties/Node View; bottom centre tabs Schematic / Node View / Command
  History.
- No new panel kinds, no code. `build.rs` embeds the file automatically.
- Follow UIC-190/191/196: a shipped layout is data, keeps the three-column
  shape and names panel kinds from the registry.
- Acceptance: the tab appears; every panel draws; switching away and back
  restores it (UIC-198); the layout survives a restart; the shipped-layout
  tests list it.
- Tests: the existing shipped-layout tests (open every file, duplicate
  kinds, menu list) cover it once the file exists.

### Phase 2 — the Live Render strip

Implemented (`render/live_strip.rs`, `render/live_strip_tests.rs`,
`PanelKind::LiveRender`).

- New panel kind `LiveRender` (`PanelKind::LiveRender`, name "Live Render")
  drawn by a new `render/live_strip.rs`; register it in `panel_registry.rs`
  with one sorted line (UIC-157).
- Contents, in the kit's order: status dot, **Live/Stop**, **Sync Now**,
  **Pause/Resume**, **Snapshot**, **Exposure** EV drag, **Quality** combo,
  status text. A gear/overflow may add Statistics and Kernel.
- It draws from the existing `PreviewState` and calls the same methods as
  the Preview header (`preview_status_click`, `restart_preview`, the
  save-image path); it never keeps a second copy of samples, status or
  exposure. No per-frame scene rebuild.
- Feature-off builds (no `tetopath`): the strip shows the same "not
  included" note the Preview uses and disables the controls; it must not
  panic or render a dead window.
- Acceptance: each control works from the strip and the Preview updates;
  pausing from either place updates both; the strip is one row at 1280
  points and wraps at narrow widths; it is absent from layouts that do not
  include it.
- Tests: a lifecycle test (start/pause/resume from the strip), a narrow
  width test, a feature-off test, and a test that no control edits the scene
  except through the existing commands.

### Phase 3 — Quality presets

Implemented: `Quality` in `render/preview.rs` sets `Saved.samples`,
`Saved.threshold` and `Saved.adaptive_min_samples`; Preview Settings shows
the three rows and the preset shows Custom when they are hand-tuned. The
values are preview-only and saved with the Preview settings.

- `Quality` (Draft / Normal / Extended / High) is a preview-only preset for
  `Saved.samples`, the noise threshold and adaptive minimum samples; final
  stills keep their own Render item values. Constants live in one place with
  a comment on where the numbers come from.
- The live strip shows the name; Preview Settings shows the same values
  (choosing a preset sets the three rows; editing a row changes the combo to
  "Custom").
- Persist the last quality in the Preview preferences (not the scene), so a
  restart opens on the same stop.
- Acceptance: each preset sets the expected rows in one gesture; a manual
  change shows Custom; the Render item is unchanged; save/reopen keeps the
  choice.
- Tests: preset table, Custom transition, no Render item write, preferences
  round-trip.

### Phase 4 — Sync Now, Auto and Snapshot

Implemented: the strip's Sync/Auto drive `preview_sync_now` and
`options.automatic_updates`; `preview snapshot` is a registered
side-effect command that saves through the Preview's path and adds the file
to the Render window history; the strip shows a confirmation for five
seconds.

- **Sync Now**: restart the Preview from the current scene, keeping camera,
  exposure, LUT and quality. This is the kit's Sync without the export; it
  runs through the existing preview restart path.
- **Auto**: the strip's toggle for `options.automatic_updates`; when on,
  scene edits rebuild the live scene (already the behaviour); when off, edits
  wait for Sync Now.
- **Snapshot**: one command (e.g. `operandi.preview.snapshot`) that writes
  the current film to the Preview's existing save path (Pictures) and adds
  it to the Render window history, with the current LUT/effect applied. It
  must not restart the render and must not be an undo step (it changes no
  scene data); give it the right command class (side effect).
- Status text shows "synced", "snapshot saved <path>" or the failure for a
  few seconds, then returns to samples/status.
- Acceptance: Auto off holds a scene edit until Sync Now; Auto on shows the
  edit; Snapshot writes exactly one file and one history entry; a failed
  write reports and leaves the picture; cancel/close writes nothing.
- Tests: Auto off/on, Sync Now rebuild, Snapshot file + history, failure
  path, command class/contract coverage.

### Phase 5 — Material Tools and the Workspace strip

*Deferred:* the bottom centre tabs (Schematic / Node View / Command
History) are part of the shipped layout, but the **Shading** toolbox set is
not built yet. It needs its own `Category`, form and command coverage; the
existing Shader Tree, Node View and Properties cover the same work until
then.

- Add a **Shading** toolbox set (a form, UIC-210/211) with the kit's
  "Material Tools" actions that Operandi actually has: New Material, Create
  Instance, Select Instances, Select Source of Instance, Layout Schematic,
  Add SDF item, Add OSL surface, Sync Live, Scene Info. Every button runs a
  registered command (UIC-160/164); no invented commands.
- Bottom centre tabs: **Workspace** = Schematic, **Nodes** = Node View,
  **Status** = Command History plus the Preview's engine notes (capability
  reasons, last render status). Do not reuse the mesh-count Statistics panel
  for render statistics.
- Keep Shader Tree above Properties on the right; selecting a material there
  must not switch the tab out from under the user (UIC-21).
- Acceptance: the set appears in every layout's toolbox; each button runs
  its command; the bottom tabs keep their front tab across a switch; a
  material selected in the tree updates Properties without hiding the tree.
- Tests: form JSON parse and command coverage, toolbox set list, tab
  persistence, no self-switching.

### Phase 6 — recommended by default

Implemented: Tetopath is starred, first in the switcher and the first-run
default (`FIRST_RUN_LAYOUT` in `layouts.rs`); an existing profile keeps its
layout (`launch` writes a Model state file only when none exists).

- Star the layout, and make it the **first-run default** for new installs
  *(provisional)*; existing users keep whatever layout they had. No forced
  switch, no prompt.
- Point the render-facing entry points at it where that is natural: the
  Render menu's "Preview" command may open the Tetopath layout (or the
  Preview window) — decide once and use one command. The layout's
  `open_command` stays `preview` so switching also starts the live view.
- Update the Layouts menu order and the guide index; the tab order is the
  user-visible order, so change it once and test it.
- Acceptance: a fresh profile opens on Tetopath (or the documented choice);
  an existing profile is unchanged; the tab order matches the menu; the
  layout is starred in the switcher.
- Tests: fresh-profile default, existing-profile migration, tab order,
  `layout.restore` from the menu.

### Phase 7 — docs, QA and Cycles leftovers

Implemented: the guide has [The Live Render strip](../guide/src/rendering/live-render.md)
and the layout/QA steps are in [TETOPATH_PREVIEW_GUI_QA.md](../TETOPATH_PREVIEW_GUI_QA.md)
item 35; the Preview's remaining user-facing "Cycles" tooltips and rows
were reworded.

- Guide: a **Tetopath workspace** page under
  `docs/guide/src/rendering/` (or fold it into `preview.md` and
  `render-window.md`); it lists the help ids it covers and spells the UI
  names exactly (UIC-300/301/303). Say "no docs needed" only if the page
  genuinely does not change.
- Add the layout and strip gestures to
  [TETOPATH_PREVIEW_GUI_QA.md](../TETOPATH_PREVIEW_GUI_QA.md): open the
  layout, Live, Sync, Auto off/on, Pause/Resume, Snapshot, Quality, Kernel,
  Shader Tree -> Properties, Workspace/Nodes/Status, narrow window, restart.
- Remove the last user-facing "Cycles" strings from the Preview's Options
  and tooltips while touching them (the hard fork's Phase 6).
- Acceptance: the guide page exists and matches the app; the QA list is
  done in one pass; no user-facing "Cycles" remains in the Preview.

## Whole-plan acceptance criteria

1. A new install can work entirely from the Tetopath layout: live render in
   the centre, material tools on the left, Shader Tree/Properties on the
   right, Workspace/Nodes/Status below.
2. The live strip has Live/Stop, Sync Now, Pause/Resume, Snapshot, Exposure,
   Quality and status, all backed by the existing Preview state; no second
   copy of render state.
3. Scene edits rebuild the live render while Auto is on; with Auto off they
   wait for Sync Now. Pause keeps samples in both cases.
4. Snapshot writes one file and one history entry; a failure changes
   nothing; closing or cancelling writes nothing.
5. Switching away from the layout and back, and quitting and reopening,
   restore the same arrangement and front tabs (UIC-198).
6. Every new control runs a registered command; every visible change has a
   guide page (UIC-160/164, UIC-300).
7. A build without the `tetopath` feature opens the layout with the
   Preview's "not included" state; the strip is disabled, not broken.
8. Full tier green: `cargo fmt --check`, clippy `-D warnings`, workspace
   tests; the speed guard stays green because no tool preview path is
   changed.

## Verification

- Shipped layouts: the existing `layouts_tests` (every file opens, no
  duplicate panel kinds, menu lists every layout).
- New panel: lifecycle, narrow width, feature-off, and "controls edit only
  the Preview" tests beside `live_strip.rs`.
- Commands: `command_contract_tests` covers Snapshot/Sync once registered;
  class each new command (UIC-225).
- Forms: `menu_forms_tests`/`toolbox_form_tests` for the Shading set and
  command coverage.
- Guide: `docs/guide/RULES.md` checks; the page's help ids are the command
  names.

## Risks and open questions

- **UIC-196 vs Material Tools.** Shipped layouts keep toolbox + Tool
  Properties on the left; the kit has Material Tools there. The plan uses a
  Shading toolbox set, which keeps the rule and still gives one-click
  material actions.
- **Preview in the centre.** The Preview is a panel kind and can dock, but
  the shipped layouts have not used it this way. Check its sizing, focus and
  the 3D view's navigation keys before committing; fall back to Preview as a
  tab behind the 3D view if it fights the viewport.
- **Two sources of truth.** The strip must read `PreviewState`; a second
  settings struct will drift (the kit learned this with its tracked
  exposure/quality). Keep the Preview header as the reference implementation.
- **Quality numbers.** Draft/Normal/Extended/High need values tied to
  tetopath's sampling; propose them in the phase, do not guess in the doc.
  Keep final stills on the Render item.
- **Statistics.** Operandi's Statistics panel counts mesh items, not render
  samples; do not overload it. Reuse the Preview status bar first.
- **Default layout.** Making Tetopath the first-run default is the strongest
  statement of "recommended centre"; it also changes every new user's first
  screen. *(provisional)*
- **Feature-off builds.** CI builds without `tetopath`; the layout and strip
  must degrade to the existing "not included" state.
- **Clean room.** This plan uses the owner's kit and screenshot only. Do not
  copy Modo's layout names, icons, colours or code; the guide never names
  another application (UIC-305).

## What this plan deliberately does not do

- No sidecar, socket, scene export, `.lxo` handoff or "Send to tetopath"
  round trip: Operandi owns the scene and the renderer is in-process.
- No second renderer, engine picker or Cycles fallback.
- No new modelling tools; the work is layout, a thin strip and the existing
  Preview controls.
- No changes to the Render window's final-still path; F9 and Render Frame
  Range stay as they are.
