# 61 — Shader Tree render row and live control popovers

**Status:** landed 2026-11-04. UI-only: no renderer, kernel, scene-format, or
output contract change. The shader tree gains an entry point; render settings
keep one store and one control implementation. The row opens the existing
modal `Render options` popup; an anchored popover remains the open follow-up.

**Q:** Host's Shader Tree puts the render target at the top of the tree and
shows the selected item's live settings in a properties pane below. The teto
MaterialX shader tree has no render item; render settings live only behind the
`Options` button. Can the shader tree expose live render settings at the top,
using popover control panels like the existing `Kernel` settings in teto?

**Sources:** the Host Shader Tree reference screenshots supplied 2026-11-04
(behavior and layout only; no vendor assets copied); design/42 §5.4 and §5.5
(Render workspace, `Shader Tree` tab and top-of-stack render icon); design/46
§8.1 (top-of-stack `Render` row); design/56 Part A (tree order is structure);
design/59 §4.1 (post-only vs plan vs restart edit classes); current code anchors
`src/app/app.mm` (`Render options`, `##render_options_tabs`),
`src/app/materialx_editor.cpp` (`draw_shader_tree`, `##mx_tree`), and
`include/teto/render/pathtracer.h` (`PathTraceSettings`, `PathTraceStatus`).

---

## 1. What the reference does, and what teto does today

The reference pattern is two surfaces in one pane:

1. **The tree is the navigation surface.** A `Render` item sits at the top,
   above the material/light/environment scopes. Selecting a tree item makes it
   the subject of the pane below.
2. **The properties surface is live.** The lower pane shows the selected item's
   controls: `Frame` values for the render item, environment material values for
   an environment item, and so on. Values update while the render is running.

teto has the second half but not the first. `src/app/materialx_editor.cpp`
draws the MaterialX canvas on the left and the shader tree on the right
(`##mx_tree`). That panel contains the material list, the upstream node tree,
and the selected node inspector. It only exists when a MaterialX document is
assigned. Render settings live in the separate `Render options` popover opened
by the render toolbar, with `Kernel` and `Post` tabs. The two surfaces do not
know about each other, so there is no render item in the tree and no live
render summary near the shader document.

The gap is navigation and visibility, not missing settings. Adding a second
render form inside the tree would create a second place to drift; that is
explicitly rejected below.

## 2. Decision

Add a persistent **`Render` row at the top of the shader tree**. The row is an
entry point to the existing tabbed `Render options` popover:

- The row is always present, even when the active item has no MaterialX
  document. It belongs to the tree panel shell, not to the MaterialX document.
- The row shows a live summary: render state, completed/target samples, output
  extent, internal film extent when F3 supersampling is active, and the active
  denoise method/backend.
- Clicking the row (or its gear/render icon) opens the same `Render options`
  popover used by the toolbar `Options` button: the existing `Kernel` and
  `Post` tabs, ranges, tooltips, and apply paths.
- Opening, closing, or hovering the row is a UI-only action. It never marks a
  render setting dirty and never restarts the render.

There is **one settings store** (`render::PathTraceSettings`) and **one control
implementation**. The shader tree adds an entry point and a status projection;
it does not add a second options object, a second set of ranges, or a second
apply path. A value read from the tree row and the same value read from the
toolbar popover must be identical in the same frame.

The first slice covers the render item only. The same row grammar can later
host an `Environment` row (sun/sky controls) and a `Material` row (the existing
node inspector), but those are follow-ups, not part of this slice.

## 3. Surface

### 3.1 The top row

The row is the first item in `##mx_tree`, above `Shader tree` and the material
list. It is drawn with a stable ImGui id (`###shader_tree_render`) so adding or
removing the MaterialX document does not change its identity.

```text
┌ Shader tree ──────────────────────────────┐
│ ▸ Render          Rendering  12 / 64 spp  │  ← new, always first
│   1920×1080 · film 3840×2160 · OIDN       │
│                                           │
│ Shader tree                               │
│   Material …                              │
│   …                                       │
└───────────────────────────────────────────┘
```

- **Label:** `Render`, with the same disclosure/selection affordance as a tree
  item. A small gear or render icon is the click target for the popover; the
  row text itself is also clickable.
- **State badge:** `Live`, `Rendering`, or `Finished`, derived from the same
  `PathTraceStatus` fields the render footer uses (`preview`,
  `completed_samples`, `target_samples`).
- **Frame facts:** authored output extent (`settings.width/height` or the
  status's `render_width/height`), the F6 internal film extent when
  `film_scale > 1`, and the denoise backend label when denoise is on.
- **No document required.** When `snapshot.materials` is empty or no MaterialX
  document is assigned, the row still appears and still opens the popover. The
  rest of the tree keeps its existing empty-state message.
- **No selection side effects.** Opening the popover does not clear the active
  MaterialX node or material selection. Selection state stays owned by the
  MaterialX editor.

### 3.2 The popover

The popover is the existing `Render options` popup. Its content is extracted
into one draw function so the toolbar and the shader-tree row cannot disagree:

- `Kernel` tab: samples, bounces, direct lighting, photon caustics, live
  viewport controls. Unchanged.
- `Post` tab: exposure, denoise, output upsampler, display pacing. Unchanged.
- Optional read-only `Frame` header at the top of the popover: renderer/backend,
  render camera, resolution unit (`Pixels`), authored frame extent, internal
  film extent (F6), display extent when the output upsampler ran. These are
  facts, not new controls. teto has one render camera and square pixels, so the
  reference's camera selector and pixel-aspect field are shown as read-only or
  omitted rather than invented.

The current popup is modal. The first slice keeps that shape and simply opens
it from the row; an anchored popover is a follow-up question (§7). There is
still only one open instance: opening from either entry point uses the same
`open_render_options` request and the same popup id.

## 4. Live-edit mapping

Every editable control keeps the class it already has. The tree does not add a
new update category.

| Control | Existing request | Effect |
|---|---|---|
| Open/close row or popover | none | UI only; no generation, no restart |
| Samples | `samples_edited` | LM4 retained-film continue when extent/camera/content match; otherwise the existing restart path |
| Bounces, direct lighting, photon map, caustic knobs | `render_settings_changed` | Plan-setting restart, same as the popover today |
| Exposure, denoise enable/strength/method/quality/device | `cheap_edit_requested` | Post-only republish over the retained film |
| Output upsampler, upsample-on-completion, min upsampler samples | `cheap_edit_requested` | Display-only republish; film extent unchanged |
| Display hold samples/time | no request | Takes effect on the next generation, as today |
| Live preview, preview samples/scale, quality profile | existing preview-budget path | `set_preview_scene`/retained-film continuation, as today |
| Frame width/height, render camera, pixel aspect | none in this slice | Read-only facts. The frame extent is viewport-driven in the current app; making it editable here would invent a second resolution owner |

If a control is not yet safe to edit without restarting, it does not appear in
the row. The row summary is read-only and can show more than the popover's
first tab.

## 5. Implementation sketch

**Landed 2026-11-04:** `src/app/render_row.cpp` holds the pure status
projection (`summarize_render_row`, title/detail) and the row draw;
`MaterialXEditorOptions::shader_tree_header` hosts it at the top of
`##mx_tree`, and the no-document fallback calls the same helper. Because the
row opens the existing modal, the popover body stayed in one place rather than
being extracted. The read-only frame facts now also appear at the top of the
popup. An anchored popover remains the open follow-up (item 1 below describes
the original extraction route).

1. **Extract the popover body.** Move the body of the existing
   `BeginPopupModal("Render options")` into one internal draw function that
   takes `PathTraceSettings&`, `const PathTraceStatus&`, and an edit-result
   struct (`samples`, `cheap`, `plan`, `preview_budget`). The popup wrapper, the
   toolbar button, and the shader-tree row call the same function. Keep the
   existing ImGui ids and tab order so muscle memory and any UI automation do
   not move.
2. **Give the tree panel a host header hook.** Extend the MaterialX editor draw
   path with an optional header callback invoked at the top of `##mx_tree`
   (for example `MaterialXEditorOptions::shader_tree_header`). The editor stays
   free of render types; `src/app/app.mm` supplies the row because it already
   owns `PathTraceSettings`, `PathTraceStatus`, and the edit flags. A default
   (empty) callback keeps the editor usable on its own.
3. **Draw the row in the app.** The callback draws the `Render` row and sets
   `impl_->open_render_options = true` on activation. It reads status directly
   and never mutates settings.
4. **Draw the popover at the root.** The modal remains in `App::draw_frame`
   after the tree, so the flags it sets are consumed by the existing
   `samples_edited` / `cheap_edit_requested` / `render_settings_changed`
   processing later in the same frame.
5. **Fallback path.** `draw_shader_graph` (the no-MaterialX fallback) gets the
   same row in a follow-up or in the same slice by sharing the row helper. The
   design target is that the render entry point never disappears just because
   the shader backend changed.

No new renderer symbol, scene field, kernel binding, or file format is needed.

## 6. Gates

The change is UI-only, so the engine gates stay as they are, but the following
must hold:

1. **Build:** root `teto` target builds; `TETO_HAS_MATERIALX_EDITOR` on and off
   both compile (the callback is optional).
2. **No-document row:** with no active item or no MaterialX document, the
   `Render` row is present and opens the popover; the empty-state tree message
   is unchanged.
3. **One store:** opening the popover from the row and from the toolbar shows
   the same values in the same frame; editing in one is visible in the other.
4. **No UI side effects:** opening/closing the row or popover leaves
   `generation`, `restart_scope`, `film_scope`, and the image unchanged.
5. **Edit classes:** a samples edit continues the retained film where the
   existing gate does; a bounces edit restarts; exposure and denoise are
   post-only; upsampler changes keep the film. These are the existing
   `pathtracer_smoke`/`supervisor_smoke` contracts, exercised through the new
   entry point rather than duplicated in the engine.
6. **Default-off identity:** no interaction produces the same pixels and the
   same `PathTraceStatus` as before the row existed.
7. **Capture check:** one MCP/control-socket screenshot with the row visible
   during a live preview and one with the popover open, plus a no-document
   screenshot. This is a UI gate, not a golden-image gate.

## 7. Non-goals and open questions

**Non-goals for the first slice**

- No second render-settings store and no duplicate controls; the popover body
  is shared.
- No `Alpha Output` / `Final Color Output` / render-output tree. Those are P6
  work in design/46 and need an output model, not a UI row.
- No environment authoring row yet. The reference's environment material pane
  motivates the row grammar, but the current app exposes only a sun/ambient
  scene and no environment settings panel.
- No editable frame width/height or pixel aspect from the tree. Resolution is
  viewport-driven today; editing it here would create a second owner. The F6
  extent split is shown read-only.
- No change to Kernel/Post ranges, defaults, or tooltips.

**Open questions**

1. Keep the existing modal `Render options`, or make the tree row open an
   anchored popover beside the tree? The modal is the smaller first step and
   preserves one implementation; an anchored popover is closer to the
   reference but needs its own lifetime/focus rules.
2. Does the `Render` row participate in tree selection (highlight, clear the
   MaterialX node selection), or is it only a command row? Recommended: it is
   a command row first; selection is a separate behavior.
3. Should the next peer row be `Environment` (sun/sky) or `Material` (the
   current node inspector promoted to a row)? Environment is closer to the
   supplied reference; Material already exists as the inspector.
4. Should the fallback shader graph share the row immediately, or only after
   the MaterialX editor path lands? Recommended: share the helper from the
   start so there is one row implementation.
5. When frame resolution becomes independent of the viewport, should the
   read-only `Frame` facts become controls in this row, or stay in the full
   Render options popover?
