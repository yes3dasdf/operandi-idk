# 24 — Bottom text-button bar (Spectral-style)

**Status:** landed 2026-10-28 (P0 + the Materials palette). P1 keyboard
shortcuts and P2 (AOV display behind `Passes`) remain proposed. The row is now
six buttons: `Beauty Kernel Camera Passes Materials Log`; `Materials` opens the
transient thumbnail palette, not a settings section.
**Sources:** structural read of `the analysis workspace/plugin/Configs/` (label
vocabulary and placement only — no XML is copied), string xrefs in
`the analysis workspace/analysis/xrefs_lx.csv`, and our own
`01-ui.md` §4 (app surface), `../architecture/01-standalone-shell.md` §2
(shell layers), `10-supervisor.md` (status/lifecycle), `09-live-pass.md`
(fingerprint boundary).

This page proposes one small GUI slice: a **text-only button strip along the
bottom of the main window** that mimics the reference plugin's section bar.
It is a view over existing state, not a new render path.

## 1. What the dump actually shows

The reference has **two** bars, and only one of them is text-only.

| Surface | Placement | Layout | Contents |
|---|---|---|---|
| Section bar | top of the Rendertarget settings sheet | horizontal toolbar, justified, **text mode**, small | 5 entries: `Kernel/Resolution`, `Camera/Imager/Postproc`, `Environment`, `Visible Environment`, `Render Passes` |
| Viewport control bar | bottom of the viewport frame; also a 608×48 palette | horizontal toolbar, **icon mode**, small | 26 labeled controls: transport (preview/lock/resume/pause/refresh/stop), five pick tools, clay mode, save image, no-live-geometry, export, `Kernel`, `Camera`, `Environment`, `Visible Environment`, `Render Passes`, `Log`, `Devices`, `Images`, `Texturemaps`, `Animate`, `Show Setup Window`, `Select Render Pass` |

So the literal bottom row in the reference is icon-based, while the text-only
row lives at the top of the settings sheet. What we want is the reference's
**text vocabulary in the reference's bottom position** — a deliberate blend,
not a literal copy. The icon bar is out of scope (no vendor assets, and our
pane already owns the controls it exposes).

### 1.1 Where "Beauty" lives

`Beauty` is **not** a fixed section button anywhere in the dump. It appears in
three other roles:

| Role | Evidence (label vocabulary) |
|---|---|
| Render-pass panel tab | `Beauty and Post Proc` tab, with a `Beauty Passes` sub-block |
| Render-pass inventory | `Beauty` is the implicit main pass; `Beauty - surfaces`, `Beauty - volumes`, `Beauty AOVs` are families |
| Viewport readout | `Beauty`, `Info`, `Denoiser` groups with `s/px` and `Ms/sec` counters |
| Viewport pass selector | one command that chooses the displayed pass; `Beauty` is one value |

Likewise there is no `Beauty Camera` pair in the dump. `Camera` is a *section*
(the reference groups `Camera/Imager/Postproc`), and `Beauty` is a *pass*. The
plan below keeps that split: `Beauty` is a display action, the other buttons
are section switches.

Other text rows in the dump, useful as precedent:

- Render Passes panel tabs: `Beauty and Post Proc`, `Layer and Light`,
  `Cryptomatte`, `Info Passes`, `Render Layer`.
- The viewport status readout is plain text drawn over the image, not buttons.

## 2. Proposal

Put a **30 pt full-width strip at the bottom of the window**, below the render
view, node graph, and settings pane. Text only. Five buttons on the left, a
condensed render status on the right.

```
┌───────────────────────────────────────────────┬──────────────┐
│                 render (beauty)               │  settings    │
│                                               │  (scrolling) │
├───────────────────────────────────────────────┤              │
│  node graph                                   │              │
├───────────────────────────────────────────────┴──────────────┤
│ Beauty  Kernel  Camera  Passes  Materials  Log   spp 64 · metal    │
└──────────────────────────────────────────────────────────────┘
```

First-slice buttons:

| id | Label | Action | Enabled when |
|---|---|---|---|
| `beauty` | `Beauty` | return the viewport to the beauty buffer; clear section focus | always |
| `kernel` | `Kernel` | select the Kernel tab (Transport/Sampling/GI) in the right pane | a `KernelSettings` item exists |
| `camera` | `Camera` | select the Camera tab (selection, framing, lens, DOF) | a `KernelSettings` item exists |
| `passes` | `Passes` | reveal the Render/resolution row; P2 adds the AOV list | a `KernelSettings` item exists |
| `materials` | `Materials` | open/close the transient thumbnail palette over the bottom bar | always |
| `log` | `Log` | expand the status detail line | always |

### 2.1 Materials palette

`Materials` is a transient popover, not a sixth settings tab. It shows the
catalog imported through **File → Import Shader Library…** (`.orbx`, `.mtlx`,
or a library `.json`) as a grid of rendered material balls plus names. Clicking
a tile applies that entry to the selected shapes; dragging a tile drops it on
one shape, using the same `assign_library_entry_to_shape` path as the Library
tab (doc 26 §3.1). The palette never writes the document on open, hovering, or
filtering. Its thumbnails come from `build_library_preview_scene` and the
normal Metal supervisor, cached by catalog content (doc 26 §4.1); with no
Metal device the tiles show the neutral placeholder rather than a fake
preview.

Deliberate omissions, consistent with `01-ui.md` §2 ("reserved knobs are
absent rather than hidden"):

- no `Environment` / `Visible Environment` until the scene has an environment
  item;
- no `Devices`, `Images`, `Texturemaps`, `Animate`, pick tools, Save/Export —
  File menu or future slices own those;
- no icons, no vendor assets; the only popover is the Materials palette in
  §2.1

The reference's labels are longer (`Kernel/Resolution`,
`Camera/Imager/Postproc`). We shorten them for a 30 pt strip and keep the full
role in the tooltip; rename after the first screenshot if the short form reads
poorly.

## 3. Visual and interaction spec

| Property | Value |
|---|---|
| Height | 30 pt (matches the node-graph title strip; 32 pt if it feels tight) |
| Background | 0.115 grey, same as the node-editor scroll background |
| Top rule | 1 px at 0.06 grey |
| Insets | 12 pt left/right, 10 pt between buttons, vertically centred |
| Type | system font 10.5 pt, text only, no bezel/border |
| Idle | 0.62 white |
| Hover | 0.82 white |
| Pressed | 0.45 white |
| Active | 1.0 white plus a 2 pt accent underline |
| Focus | keyboard focus ring only (no ring on mouse-down) |
| Status | 10 pt, 0.55 white, right aligned, truncating tail |
| Disabled | 0.3 white; tooltip explains why |
| Accessibility | role button; label = title; help = tooltip |

Notes:

- The row is a **section switcher**, so at most one button is active. `Beauty`
  is active on launch and whenever no section is focused.
- Clicking a section button only selects the matching right-pane tab (or
  scrolls within it). It does not rebuild the pane, write a channel, or
  restart the render.
- The bar stays visible with no scene; section buttons dim, `Beauty` and `Log`
  stay live.
- The existing cyan key hint drawn inside the image (`+/- exposure · [ ]
  adaptive · d display · space pause · l live · r restart`) moves into the
  bar's tooltip/status so there is one status surface, not two.

## 4. Model and contract

A tiny, headless catalog in the same spirit as the kernel knob catalog. The
shell renders the catalog; it does not invent buttons.

`include/tetopath/actionbar.h` + `src/core/actionbar.cpp`:

```cpp
enum class BarAction { kBeauty, kKernel, kCamera, kPasses, kMaterials, kLog };

struct BarContext {
  bool has_kernel_item = false;
  bool has_render = false;
  bool has_log = false;
  size_t pass_count = 0;
};

struct BarItem {
  BarAction action;
  const char* id;
  const char* label;
  const char* tooltip;
  bool (*enabled)(const BarContext&);
};

const std::vector<BarItem>& action_bar();          // fixed order
const BarItem* find_bar_item(std::string_view id); // null if unknown
bool bar_enabled(BarAction action, const BarContext& ctx);
```

Rules:

1. Actions are **intents**, not renderer calls. They never write the scene,
   never touch the supervisor, and are not folded into the live fingerprint.
2. Section focus is view state (`AppState::section`), not document state. A
   document change must not move the bar's selection.
3. `kBeauty` means "show the beauty buffer"; in P0 that is the only buffer the
   app can display, so the action also clears the section focus and keeps the
   image in front.
4. Enablement is recomputed from the same status/scene refresh that feeds
   `SettingsPanel::syncFromScene`; the shell does not poll the engine.
5. Labels are short enough for the strip (target ≤ 10 characters); the
   full role lives in the tooltip.
6. `kMaterials` toggles a transient palette; it does not change the active
   section or the selected settings tab, and closing it leaves focus on the
   viewport.

## 5. Wiring

| File | Change |
|---|---|
| `src/app/shell.mm` | new `BottomBarView` (six borderless buttons + status `NSTextField`); place it at the container bottom; reduce the render view, graph, and pane heights by 30 pt; dispatch clicks to `AppDelegate` |
| `src/app/shell.mm` | `SettingsPanel` gains `-revealSection:`; `buildForm` records each section header's y so the scroll view can land it just below the top; add a short highlight pulse |
| `src/app/shell.mm` | right pane is an `NSTabView` with `Kernel` and `Camera` tabs; the bar's `Kernel`/`Camera` actions select them, and selecting a tab updates the bar |
| `src/app/shell.mm` | remove the in-image key hint; move its text into the bar's tooltip/status |
| `include/tetopath/actionbar.h`, `src/core/actionbar.cpp` | catalog + enablement + lookup |
| `src/app/shell.mm` (`AppDelegate`) | build the bar at launch, refresh it on supervisor status ticks, keep window-title status as-is |
| `tests/actionbar_smoke.cpp` | headless gate (below) |
| `build.sh` / test list | add the new test binary |

Keyboard: `1`–`5` activate the buttons; `Tab` moves focus, `Space`
activates. The shortcuts are view-only and must not collide with the render
keys already handled by `RenderView` (`space`, `l`, `r`, `d`, `[`, `]`, `+`,
`-`). `l` already means live, so no letter aliases in P0; audit the key map
before adding any.

## 6. Gates

`tests/actionbar_smoke.cpp` (CPU-only, headless):

- exactly six items, fixed order, unique ids, non-empty labels/tooltips;
- every `BarAction` resolves; unknown id returns null;
- no `Environment` entry (reserved features stay absent);
- label budget: each label fits the 30 pt strip at 10.5 pt (character count
  proxy in the test, not font measurement);
- enablement matrix: no item → only `Beauty`, `Materials`, and `Log`;
  with item → all six;
- resolving and "invoking" an action in the model leaves the scene fingerprint
  unchanged (the shell's handler is the only side effect);
- repeated `action_bar()` calls return the same order.

Manual gate:

1. Launch `tetopath.app`; the bar reads `Beauty Kernel Camera Passes Materials Log` in
   order and the status shows resolution/backend/spp.
2. Click `Kernel`, `Camera`, `Passes`: the matching tab is selected (Passes
   keeps the Kernel tab); the active underline moves; the image does not
   restart. Click `Materials`: the palette opens above the bar and the active
   section does not move.
3. Click `Beauty`: focus clears and the image stays on the beauty buffer.
4. Import an empty document: section buttons dim, `Beauty`/`Log` stay live.
5. Resize to 800×500: bar stays 30 pt, no label clips, status truncates.
6. Accessibility dump (`System Events`): five buttons in order plus the status
   field; labels and help match the catalog.
7. With live on, edit a kernel knob: the image still restarts with `· item#1`
   and the bar does not move.

## 7. Phases

| Phase | Scope |
|---|---|
| P0 (landed) | catalog + bottom strip + `Beauty`/`Kernel`/`Camera`/`Passes`/`Log` focus actions + status text; remove the in-image hint |
| P1 (proposed) | keyboard `1`–`6`, accessibility polish |
| P1.5 (landed 2026-10-28) | `Materials` button + transient thumbnail palette (doc 26 §4.1) |
| P2 | real AOV display behind `Passes` (`Beauty`, `Normal`, `Depth`, `Material`, `Albedo`) using the supervisor's `aov_mask`; `Beauty` becomes the first entry of a pass picker |
| P3 | an `Environment` tab once an environment item exists; never add placeholder buttons before |
| Out | icons, vendor layout/assets, pick tools, Save/Export (File menu), cloning the reference config |

P2 is where the row earns its keep: once the app can show a data pass, the
`Beauty` button is a real pass selector and the reference's `Select Render
Pass` command has a native equivalent.

## 8. Open questions

- **Placement:** full-window bottom (proposed) vs bottom of the render view
  only. Full width gives the graph and pane the same baseline and leaves room
  for status; a render-only strip hugs the image like the reference.
- **`Beauty` semantics:** "clear focus / show beauty" (P0) or a real pass
  selector from day one? Doing it now would make P2 smaller.
- **Label set:** `Camera` vs `Film` vs `Camera/Imager`. Our current knobs are
  exposure/display/dither, i.e. imager/post, not a camera. Pick after the
  first screenshot; the catalog keeps the mapping in one place.
- **Log button:** there is no log pane yet. Does `Log` expand a one-line status
  detail (P0), or wait for a real log surface?
- **Status duplication:** window title already shows supervisor state. Keep
  both (title = lifecycle, bar = resolution/backend/spp) or drop the title
  updates?
- **Test depth:** the catalog is headless, but section scrolling and the
  highlight pulse remain manual until the app has a view harness
  (`01-ui.md` §7 already names this gap).
