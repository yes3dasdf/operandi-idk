# 01 — Standalone app shell

**Sources (read-only spec):** `spectral-re/docs/spectral-map/14-ui-live-render.md`,
`02-api-bridge.md`; kit column of `SRC-KIT` (see
`the external observation archive (00-provenance.md)`). Translation, not transcription.

## 1. What the reference product's architecture teaches

The reference renderer is *engine-hosted*: a thin front end (the Host plugin)
owns nothing but command plumbing + item packages; all real machinery lives in
the engine library (`the reference renderer library`), which translates a node graph into GPU
kernel launches. The front end we can learn from:

| Reference surface | Mechanism (observed pattern) |
|---|---|
| Render viewport | an embedded widget installing its own layout tree into a pane |
| Play/live button | system commands that fire notifiers to refresh dependent UI |
| Live update | an **idle visitor** that fingerprints scene state and restarts the engine on change — not per-channel listeners |
| Camera-change updates | a dedicated camera-monitor category of the same idle diff |
| Panels/forms | external config files, not code — UI strings absent from the binary |
| Pause/continue/menu actions | thin command wrappers over engine calls |

As a standalone app we **keep** the stable ideas and drop the host:

- *Any* front end receives a native pane/widget from its window system;
  for tetopath that pane is our own — no embedding of foreign toolkits.
- Idle-pass live rendering is a very portable idea; tetopath's version is a
  scene-hash diff on an `NSView` timer (throttled rendering instead of
  no-op idling is an intentional desktop-app improvement).
- UI declaratively, in config — tetopath mirrors this with a compiled knob
  catalog first (`src/core/settings.cpp`, Phase 5c) and keeps the declarative
  contract in `../design/01-ui.md`; moving the table to scene-adjacent data is
  the next step, so panels stay data.

## 2. tetopath shell design

Layers, top to bottom:

```
tetopath.app (AppKit shell, Objective-C++ seam only)
├── app shell      window mgmt, file open, menu items, preferences
├── render window  progressive image view, toolbar (run/pause/reset, spp gauge)
├── settings pane  kernel knobs rendered from the catalog (Phase 5c)
├── node editor    computed graph view + link editing (Phase 5d)
├── core (C++)     scene, graph, kernel settings, render supervisor
├── gpu (Metal)    compute pipeline: pass kernels, texture evals, post
└── format         native scene reader/writer (design/00-format.md)
```

Principles:

1. **AppKit is a seam, not the core.** Cocoa calls live in one Objective-C++
   file; the C++ core exposes `AppEvents` callbacks (open, resize, paint,
   interaction). This keeps a headless mode possible: the same core builds as
   the `tetopath` CLI.
2. **Render supervisor.** Owns the render engine lifecycle:
   `start / restart / pause / resume / stop`, receive-tiles from Metal, hand frames to
   the display view. Mirrors the reference's pause/continue/menu-command
   wrappers (`MenuCommand_PauseRendering` et al.) as *methods* instead of
   host commands, which is one honest simplification of going standalone.
   Implemented in Phase 5b as portable `tetopath::RenderSupervisor`
   (`src/core/supervisor.cpp`); the app only marshals callbacks to the main
   queue. Contract: `../design/10-supervisor.md`.
3. **Live pass.** A state fingerprint folded over the scene document (numeric
   and string channels, links, outputs, item order — the same census idea as
   the reference's "camera monitor" + change-manager categories), diffed each
   timer tick; a change triggers `restart` at the supervisor. Including strings
   closes the reference's known fingerprint gap. Implemented in Phase 5a:
   `src/core/live.cpp` + the timer in `src/app/shell.mm`; contract in
   `../design/09-live-pass.md`.
4. **Progressive view.** Accumulated HDR buffer → display transform →
   blitted to the image view. Checkerboard alpha-background display mode is
   kept as a viewport capability.
5. **Failure surfacing.** The reference surfaces engine warnings via dialogs
   / message notifiers. tetopath gets a log pane + status bar sourced the same
   way (render supervisor events).

## 3. File/module plan

| Module | Responsibility |
|---|---|
| `src/app/shell.mm` | AppKit seam: window, render view, settings pane, node canvas, mouse/keyboard feed, live timer |
| `src/app/render_window.cpp` | progressive view state machine: not-started / accumulating / paused / done |
| `src/core/nodegraph.cpp` | deterministic graph layout + the closed port table + link/unlink validation (Phase 5d; headless-tested) |
| `src/core/settings.cpp` | knob catalog + `KernelForm` read/write/clamp/reset (Phase 5c; headless-tested) |
| `src/core/live.cpp` | fingerprint fold + diff (Phase 5a; headless-tested) |
| `src/core/supervisor.cpp` | engine lifecycle + events (Phase 5b; headless-tested; the shell is now only AppKit + marshalling) |
| `src/cli/main.cpp` | headless entry (shares everything above AppKit) |

## Open questions

- Right UI-def format for panels (JSON? our own DSL? decide in design/01).
- Dock/tile updates streaming policy (per-scanline upload vs full-image
  ping-pong buffers).
- Node-editor scope: the Phase 5d pane wires existing items (closed port
  table, computed layout); node creation/deletion, undo, and free positioning
  stay open in `../design/02-node-editor.md` §7.
