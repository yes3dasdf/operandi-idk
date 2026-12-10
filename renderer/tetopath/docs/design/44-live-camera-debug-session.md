# 44 - Live render camera updates: debug session and optimization plan

**Status:** plan only, 2026-10-30. No `src/` changes in this session. The output
of this session is a filled observation table (section 5), a named root cause (section 4), and
a ranked optimization list with measured numbers (section 6) - not a patch.
**Scope owner:** `src/teto/tetopath/tetopath_render_window.cpp` (camera change
handling), `src/teto/tetopath/tetopath_scene_bridge.cpp` (`write_camera`,
`update_camera`), `src/core/supervisor.cpp` (restart lifecycle).
**Symptom:** moving the viewport camera with the axis gizmo does not update the
live render. Nothing changes in the render pane until some other edit forces a
rebuild.
**Sources:** `09-live-pass.md` (fingerprint/restart contract),
`10-supervisor.md`, `25-render-camera.md`, `27-viewport-navigation.md`,
`39-phase3-scene-bridge.md`, `42-render-workspace-layout.md`,
`third_party/tetogui/src/editor/ImViewGuizmo.h`,
`third_party/tetogui/src/editor/tools/navigation_gizmo_tool.cpp`,
`third_party/tetogui/src/editor/windows/viewport_window.cpp`,
`third_party/tetogui/src/teto/scene/teto_scene/camera.cpp`,
`third_party/tetogui/src/editor/scene/scene_root.cpp`.

---

## 1. What the thing in the screenshot is called

Two different systems are called "gizmo" in this tree. The one in the
screenshot is the first one.

| On screen | Name in `src` | Where |
|---|---|---|
| X/Y/Z axis tripod with sphere caps, corner of a viewport | **`ImViewGuizmo`** (namespace, "ImViewGuizmo by Marcel Kazemi") | `third_party/tetogui/src/editor/ImViewGuizmo.h` / `.cpp` |
| The drag/click behaviour of that widget | **`Navigation_gizmo_tool`** + `Navigation_gizmo_drag_command` | `third_party/tetogui/src/editor/tools/navigation_gizmo_tool.{hpp,cpp}` |
| Per-viewport gizmo state | `Viewport_scene_view::get_navigation_gizmo()` | `third_party/tetogui/src/editor/windows/viewport_scene_view.*` |
| Where it is drawn | `Viewport_window::imgui()` - `if (viewport_scene_view && viewport_scene_view->get_show_navigation_gizmo() && (node != nullptr))` | `third_party/tetogui/src/editor/windows/viewport_window.cpp` ~L444-490 |
| The two round buttons bottom right | viewport overlay zoom controls (not part of the gizmo) | same file, viewport overlay pass |
| Handles that move/rotate the *selected object* | operation stack (`Node_transform_operation`, `Node_touched_message`), not `ImViewGuizmo` | `third_party/tetogui/src/editor/operations/` |

So when the session notes say "the gizmo", write **`ImViewGuizmo` /
`Navigation_gizmo_tool`**. That matters because the object-transform handles and
the view gizmo take different paths into the scene, and only one of them is
currently wired to the render window.

---

## 2. The chain that is supposed to fire

Traced bottom-up, with the exact hop that has to happen:

```text
mouse drag on ImViewGuizmo
  Navigation_gizmo_tool::on_drag                        navigation_gizmo_tool.cpp ~L122
    node->set_world_from_node(transform)                (the camera node)
    app_message_bus->node_touched.send_message(...)     source = navigation_gizmo
      teto::scene::Camera::handle_transform_update      camera.cpp ~L183
        notify_camera_changed(camera)
          Scene_root::on_camera_changed                 scene_root.cpp ~L1880
            app_message_bus->scene_camera_changed.queue_message(...)
              App_message_bus::update()                 app_message_bus.cpp ~L20
                TetopathRenderWindow lambda             tetopath_render_window.cpp ~L245
                  [filter] message.scene_root == scene_root_
                  [filter] message.camera == camera_    <- weak_ptr compare
                  camera_dirty_ = true
                    imgui() -> apply_pending_changes    ~L587
                      apply_camera_change()             ~L541
                        scene_bridge_->update_camera()  scene_bridge.cpp ~L1577
                          write_camera() writes 6+ channels, sets changed
                        changed && render_started_ ? camera_restart_pending_ = true
                        debounce: 2 quiet frames AND 200 ms since last change
                          start_render()                ~L268
                            engine_service_.start()     supervisor start() -> stop() -> join
                              new generation, new clone, first frame published
```

Every link in that chain exists in the code today. The bug is therefore one of:
a hop never happens, a filter drops it, `changed` is false, `render_started_` is
false, or the restart happens but the published frame looks the same because the
camera that was written is not the camera the renderer uses.

---

## 3. Ranked hypotheses, each with a 30-second check

Ordered by how cheap the check is, not by how likely it feels. Do them in this
order and stop at the first one that fires.

### H1. The live render is not running (`render_started_ == false`)

`apply_camera_change()` sets `camera_restart_pending_` only when
`render_started_` is true, and `apply_pending_changes()` calls `start_render()`
only when `render_started_` is true. A render that was stopped, or that never
started because the play overlay was not pressed, follows the camera in the
document and never redraws.

**Check:** toolbar shows `Start`, not `Pause`. Status line names the state.
Log has no `generation N started` after the move.
**This is the first thing to rule out** - a large share of "nothing happens"
reports end here.

### H2. The camera write does not reach `Camera::handle_transform_update`

`Navigation_gizmo_tool` calls `node->set_world_from_node(transform)` on the
camera node. If that path updates the transform serial without dispatching the
`Camera` override, no message is queued. The gizmo still moves visually because
the viewport camera reads the transform directly.

**Check:** in `logs/log.txt`, look for any `Teto camera compare` line after the
move. `log_camera_debug()` is called from `rebuild_scene()` only, so its absence
proves nothing on its own. The real check is the next hop (H3).

### H3. The message is queued but never delivered, or delivered before the window subscribes

`App_message_bus::update()` runs once per editor frame; the window subscribes in
its constructor. A queued message during shutdown or before scene adoption is
dropped.

**Check:** breakpoint or temporary log at `Scene_root::on_camera_changed`
(scene_root.cpp ~L1880) and at the render window lambda (~L245). Count both.
One without the other localizes the hop.

### H4. The subscription filters reject the message

Two filters, both silent:

```cpp
if ((scene_root == nullptr) || (message.scene_root != scene_root.get())) return;
if ((camera == nullptr) || (message.camera.lock() != camera)) return;
```

`camera_` is set by `choose_camera()` (`~L399`), which **prefers the camera of
the viewport pane** it finds via `camera_view_camera()`. If more than one
viewport is open, or the gizmo is used in a viewport that is not the one the
render window adopts, `camera_` is a *different* camera and every notification
is dropped. `camera.lock()` on an expired weak pointer also fails closed.

**Check:** the log line already prints this - `Teto render camera: item '{}'
selector '{}' ...; view '{}'`. Compare the `view` name against the gizmo's
viewport. If they differ, H4 is the answer.

### H5. `update_camera()` reports `changed == false`

`write_camera()` writes `position`, `target`, `up`, `fov`, `fStop`,
`focusDistance`, `projection` and ORs the `changed` flags. If the channel
setters compare with an epsilon, or if the camera write happens twice per
gesture (the second time with the same values), a real move can still report
unchanged.

**Check:** temporary log of `changed` and the first differing channel inside
`write_camera()`. Cheap and conclusive.

### H6. The debounce never completes

Two conditions are required: `camera_quiet_frames_ >= 2` and 200 ms elapsed
since the last change. `apply_pending_changes()` only runs from
`TetopathRenderWindow::imgui()`, which runs when the render pane draws. A
pane that is collapsed, hidden behind a tab, or in a window that is not drawn
stops driving the restart. A camera that keeps re-notifying (never quiet) also
starves it - but H5 would then also be firing.

**Check:** log `camera_quiet_frames_` and `camera_restart_pending_` per frame
while dragging. If the counter never reaches 2, the pane is not drawing.

### H7. The restart happens but the image looks identical

Perspective/FOV conversion is the suspicious part, and this is the user's own
uncertainty ("uncertain about perspective into tetopath"):

- `camera_fov_degrees()` (scene_bridge ~L1116) derives a **vertical** angle from
  `fov_x` and the aspect ratio; tetopath's `Camera.fov` is a vertical angle.
- `camera_vertical_fov_degrees()` (render window ~L89) mirrors that rule for the
  pane, so the two can agree while both being wrong for an orthographic or
  stale-`fov_x` camera.
- `write_camera()` forces `fStop = 0`, `focusDistance = distance(world)`, and
  maps projection via `camera_projection_name()`.

If fov/aspect are mismatched, the new frame renders with the same framing as the
old one, or with no visible change at low resolution.

**Check:** the existing `Teto camera compare` log prints `fov delta` and
`position delta` between view and live. Non-zero position delta with ~zero
visual change means the camera did update; then compare framing before/after a
single snap.

### H8. The restart is being pruned or superseded

`start_render()` -> `start()` calls `stop()` (cancel + **join**) then spawns a
new generation, and `rebuild_scene()` prunes old generations. A camera move
during a rebuild can produce generation N+1 that is immediately replaced by a
full rebuild (generation N+2) with the same or older camera values, because
`scene_dirty_` wins over `camera_dirty_` in `apply_pending_changes()`.

**Check:** generation numbers in the log. Two starts within one frame, or a
generation with a lower number arriving after a higher one, is the signature.

---

## 4. Session protocol (slow, stepped, no turntable)

The point of the protocol is to make each hop observable and to never let the
system run an unbounded restart loop. A spinning turntable is exactly the
failure mode to avoid: the gizmo notifies every frame, the 200 ms debounce
re-arms on every notification, and each accepted restart runs
`stop()` -> `join()` -> `clone_scene()` -> new worker on the UI thread. At
1080p with the caustic photon map that is a stall per frame and unbounded
generation churn.

### 4.1 Fixed setup

- Resolution `320x180` (first entry in `kResolutions`).
- `spp` low (8-16). Photon kernel off; caustic map off if the UI allows.
- `Details` panel open - it carries the bridge report and status.
- One viewport pane open only. This isolates H4.
- `logs/log.txt` truncated before the run.

### 4.2 Stimulus script - six steps, ~30 s total

One action at a time, then wait for the render to go quiet before the next.
"Quiet" means the generation counter in the status line has not changed for
1 s.

| # | Action | Why this one |
|---|---|---|
| 1 | Click one axis handle on `ImViewGuizmo` (a click, not a drag: below the 6 px threshold it takes the `on_drag_end` snap path) | Exercises the snap branch, produces one clean camera write |
| 2 | Wait 3 s, no input | Lets debounce + restart + first publish complete; establishes the baseline latency |
| 3 | Drag the gizmo ~30 px, release, wait 3 s | Exercises the per-frame `on_drag` path and a single settled restart |
| 4 | Drag again in 4 small segments with 400 ms pauses | Tests whether a long gesture coalesces into 1 restart or produces 4 |
| 5 | Repeat step 1 on a different axis | Confirms the fix (if any) is not axis-specific |
| 6 | Press a fly-camera key for one step, wait | Different writer (`Fly_camera_tool`), same message bus; separates H2/H3 from the gizmo path |

Do **not** add a continuous orbit or a turntable to this list. If a continuous
case must be tested later, it goes in its own session with a hard 10 s cap and
`320x180`.

### 4.3 Abort rules

Stop the session and record it as a finding if any of these happen:

- two consecutive generations take more than 1.5 s from input to first frame;
- resident memory grows by more than ~200 MB across the six steps;
- three consecutive `generation N failed` lines;
- the UI stops accepting input for more than 1 s (join on the main thread).

### 4.4 Record table (fill during the session, one row per step)

| # | t | action | `scene_camera_changed` seen | render window lambda | `changed` | generation after | first frame (ms) | main-thread stall (ms) | notes |
|---|---|---|---|---|---|---|---|---|---|
| 1 | | axis snap | | | | | | | |
| 2 | | idle | | | | | | | |
| 3 | | drag 30 px | | | | | | | |
| 4 | | drag x4 | | | | | | | |
| 5 | | axis snap (other) | | | | | | | |
| 6 | | fly step | | | | | | | |

The "seen" columns are breakpoints or temporary logs, not permanent code.
Everything else is readable today from `logs/log.txt`.

### 4.5 Log lines to read

Already present, no code changes:

```text
Teto render: generation N started at 320x180 (16 spp)
Teto render: bridge generation N built from '<scene>' through camera '<name>' (<reason>): <report>
Teto render camera: item '<name>' selector '<name>' resolved|MISMATCH; view '<name>'; tagged yes|no
Teto camera compare: view '<a>' aspect ... fov_y ...; live ...x... aspect ... fov_y ...;
                     fov delta ... deg; position delta ...; forward delta ... deg
```

The generation line is the oracle for "did a restart happen". The compare line
is the oracle for "did the camera actually move into tetopath". If the
generation does not advance, the bug is upstream (H1-H6). If it advances but the
compare deltas are zero, the bug is H5/H7.

---

## 5. Deliverable of the session

1. The filled table from section 4.4.
2. One root cause from section 3, with the hop where the chain breaks.
3. A measurement of the **current** restart latency (input to first new frame),
   at `320x180` and at `640x360`, three samples each.
4. A ranked list from section 6 with the numbers that justify the order.

No patch lands in this session. The patch gets its own slice after the numbers
exist, so the optimization is measured against a recorded baseline.

---

## 6. Optimization candidates, ranked by expected win per risk

Each item is written so it can be evaluated against the measurement in section 5. The
order is deliberately not the order of ambition.

### O1. Restart without joining on the UI thread (highest value, medium risk)

`RenderSupervisor::start()` calls `stop()` first, and `stop()` cancels and
**joins** the worker on the calling thread. The calling thread here is the ImGui
frame. Every accepted camera restart therefore pays the join as a visible stall.

Direction: cancel the old generation, spawn the new worker, and let the *new*
worker (or a small reaper) join the old one. The generation/token checks in
`supervisor.cpp` already drop stale callbacks, so the invariant survives.

Risk: the prune path assumes the old generation's mesh files are unused once
`start()` returns; that assumption has to move with the join.

### O2. A camera-only generation that reuses camera-independent work (highest value, higher risk)

Today a camera move produces a new generation that rebuilds everything a
generation rebuilds: `clone_scene`, post stack, caustic photon map, environment
photons. None of that depends on the camera except the film resolution and the
camera ray generation.

Direction: split "camera changed" from "scene changed" all the way down, so a
camera move keeps the photon map, the BVH, and the scene clone, and only
regenerates rays. This is the feature the user is actually asking for, and it is
the only candidate that removes the restart instead of making it cheaper.

Risk: the film is accumulated per pixel in camera space; a camera change must
reset accumulation but must not reset world-space caches. That split needs an
explicit contract in `10-supervisor.md` before code.

### O3. Coalesce at the gesture, not on a timer (medium value, low risk)

`kCameraRestartDelayMs = 200` plus "two quiet frames" is a heuristic standing in
for a gesture-end signal that already exists. `node_touched` carries
`Node_touch_source`, and the tool knows when `on_drag_end()` fires.

Direction: restart on gesture end (and on the snap path), keep the timer only as
a safety net for writers that emit single events with no gesture.

Effect: removes up to 200 ms of perceived latency, and makes "4 small drags"
behave like "4 drags" rather than "one re-armed timer".

### O4. Drop resolution during the gesture (medium value, low risk)

The resolution ladder is already user-selectable. Rendering camera-move frames
at `320x180` and returning to the chosen resolution after the gesture cuts the
per-restart cost roughly quadratically with resolution.

Risk: it is a visible quality oscillation; it needs a preference, not a hidden
switch (`TODO.md` cross-cutting rule).

### O5. Reuse the post stack and the scene clone across camera generations (medium value, low risk)

`start()` clones the scene and `run()` rebuilds the post stack per generation.
For a camera-only move both are pure ovtetoad. Follows from O2 but can land
earlier as a smaller change.

### O6. Publish less eagerly during a restart (low value, low risk)

`kPublishIntervalMs = 33` is fine; the cost is the restart, not the publish.
Only revisit if the measurement shows publish-side copies dominating
(`TetopathEngineService::on_frame` copies the whole frame under a mutex).

### O7. Stop rebuilding on camera *notification echoes* (low value, low risk)

Already partly handled (`changed` comparison), but H5 is the same class of bug.
Making `write_camera()` report *which* channel changed turns a silent no-op into
a log line, which is itself the fix for future sessions.

### What not to do

- Do not raise the debounce to hide the stall. That trades a correctness bug for
  a latency bug and makes the turntable case worse, not better.
- Do not make the render pane poll the camera every frame. That is the
  "update each frame" anti-pattern the edge's own `AGENTS.md` forbids, and it
  hides the broken message hop instead of fixing it.
- Do not add a UI toggle for "follow camera" before the chain works. A toggle
  that does nothing is exactly what `32-integration-todo.md` section 7 bans.

---

## 7. Acceptance for the eventual fix

- One gizmo snap produces exactly one new generation, visible in the render
  pane within 250 ms at `320x180`.
- A 4-segment drag produces one restart, not four.
- Moving the camera does not reset world-space caches (O2), proven by the
  caustic map surviving a camera-only restart.
- No main-thread stall above 50 ms during the gesture.
- Stop/pause/start still behave, and no generation is left running.
- `tests/live_smoke.cpp` still passes; the CLI and CPU oracle are untouched.

---

## 8. Instrumentation to add later (not in this session)

Listed so the session does not invent them ad hoc:

1. `SupervisorStatus` gains `bridge_ms`, `join_ms`, `first_frame_ms` - the three
   numbers section 5 asks for, measurable without a profiler.
2. One log line per rejected camera notification, naming the reason
   (`wrong scene`, `wrong camera`, `not started`, `handled elsewhere`). The two
   silent filters in H4 are the kind of thing that costs a session every time.
3. `write_camera()` reports the first changed channel, or `unchanged`.
4. A generation-pair table in the Details panel (generation, reason, spp
   reached, ms to first frame), capped at the last 8.

---

## 9. Open questions

- Does the reference application update the live render during a camera gesture
  at all, or only at gesture end? `09-live-pass.md` describes the fingerprint
  poll, not the gesture policy. This decides whether O3 is a fix or a change of
  intent.
- Is the caustic photon map genuinely camera-independent in the current code
  (`caustic_map_`, `config.caustics`)? If it is, O2 is much cheaper than it
  looks; if it is not, that is a separate bug worth its own page.
- Which camera is authoritative when two viewports are open? `choose_camera()`
  prefers the pane, the scene tag is the fallback, and nothing records the
  decision. H4 suggests this needs a documented rule, not just a fallback order.
- Should `ImViewGuizmo` drags publish one `node_touched` at gesture end instead
  of per frame? That is an teto-side change and belongs in that fork's own doc
  (`third_party/tetogui/AGENTS.md` rules apply there).
