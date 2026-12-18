# 09 — Live pass: fingerprint, diff, restart

**Status:** implemented 2026-10-27 (Phase 5a); lifecycle extraction to the
supervisor followed in Phase 5b (`10-supervisor.md`).
**Sources:** `../architecture/01-standalone-shell.md` §1 (idle-visitor live
update, camera-monitor category, known string-channel fingerprint gap) and
§2.3 (tetopath's fingerprint decision); `the external observation archive (00-provenance.md)` for the
`spectral-map/14-ui-live-render.md` lineage. This page is tetopath's own contract.

This slice implements the standing live pass only: fold the scene, diff it on
a timer, and restart the render when it changes. The node editor and the
kernel-settings form landed afterwards (Phase 5c/5d) and write the same
document; the live pass never learned about panels, only about fingerprints.
The keyboard surface in the app remains as an alternate way to exercise the
pass.

## 1. Why a fingerprint, not listeners

The reference shell does not attach per-channel listeners. It fingerprints
scene state on an idle visitor and restarts the engine on change; camera edits
are a category of the same idle diff (`../architecture/01` §1). tetopath keeps
that shape for three reasons:

1. **One code path.** Every mutation — keyboard, file open, editor —
   is seen by the same fold. No subsystem has to remember to emit a notifier.
2. **No stale subscriptions.** The scene is a document, not a live object
   graph with observer lifetimes. Items, links, and outputs can be added or
   removed without subscription bookkeeping.
3. **A testable oracle.** The fold and diff are pure C++ (`src/core/live.cpp`);
   the AppKit timer is a thin caller.

The observed reference gap — string channels not affecting its fingerprint —
is **not** copied. Strings are part of tetopath's fold, so a display-mode or mode
change restarts the render. Over-restarting on an ignored channel is safe;
missing a change is not.

## 2. Fold

FNV-1a 64 over a tagged byte stream. Tags keep structures that contain the
same bytes from colliding in different roles.

### Per item

`fingerprint_item` folds, in document order:

```
id, type, name, channel count,
for each channel: name, channel type, active value
```

The active value by type:

| Type | Folded value |
|---|---|
| `bool` | one byte (`0`/`1`) |
| `int` | signed 64-bit |
| `float`, `percent` | exact IEEE-754 bits of the double |
| `string` | length-prefixed bytes |
| `color`, `vec3` | three doubles |
| `null` | type tag only |

Floats are folded as bits, not as epsilon-compared numbers. A one-ulp edit is
a change. This is deliberate: the live pass must never decide that two
different scenes are close enough.

### Whole document

`fingerprint_scene` returns separate folds for version, links, and outputs,
plus one entry per item, and a combined hash:

```
version
item count, then (id, item hash) in document order
links: count, then (from id, from channel, to id, to channel)
outputs: count, then (name, file path, has_passes, passes...
                      each: channel, file path, samples)
```

Item order is included because scene queries such as `find_first` depend on
it. A reorder is a real change, not cosmetic.

The fold covers *stored* channels, not resolved values. Changing a channel on
an item whose channel is overridden by a link still restarts the render. That
is an intentional safe-direction trade: resolving the whole graph inside the
fingerprint would duplicate the engine plan and add a second evaluation path.

## 3. Diff

`diff_fingerprint(before, after)` classifies the change:

| Field | Meaning |
|---|---|
| `version_changed` | document version fold differs |
| `items_reordered` | same ids, different order |
| `links_changed` | link fold differs |
| `outputs_changed` | output/pass fold differs |
| `modified` | ids present in both with a different item hash |
| `added` / `removed` | ids only on one side |
| `changed` | combined hash differs |

The lists are deterministic: removed/modified follow the old document order,
added follows the new order. `summary()` produces a short title string
(`item#2`, `+item#9`, `-item#4`, `order`, `links`, `outputs`, `version`),
capped at four components. The summary names ids, not types: the diff is
detached from the fingerprints so it can be copied to a UI thread. A richer
label (type + name) can be built by a caller holding both fingerprints; it is
not needed for the restart decision.

`LiveWatch` owns the baseline: the first poll primes without reporting a
change, subsequent polls return the diff, and the baseline advances only when
something changed. A quiet scene therefore costs one fold per tick.

## 4. Restart and cancellation

A stale render must not publish over a newer one. The supervisor rule is
(Phase 5b moved this lifecycle into `RenderSupervisor`; see
`10-supervisor.md`):

1. `start()` cancels the current generation through its shared
   `RenderControl` and joins the worker.
2. The CPU reference checks the gate between pixels; the Metal path checks it
   before each four-sample batch. The display cadence does not add checkpoints,
   so a pause or cancel takes effect at the next batch, not at the next
   published frame. A cancelled transport returns `err = "render cancelled"`.
3. The supervisor allocates a new generation, clones the scene
   (`clone_scene`, which rebuilds the `id → item` index), captures the config,
   and spawns a new worker with the clone and a rebuilt post stack.
4. Every progressive callback and every publish checks the generation; stale
   callbacks return without touching the view. `publish` rechecks under the
   frame mutex so a late block cannot overwrite a newer frame.
5. The app sets a fresh display `token` before `start` and drops any queued
   callback whose token differs, so a joined worker's in-flight block cannot
   update the title or image.

Cancellation is cooperative, not preemptive. A four-sample batch at the app's
320×240 preview is short enough that the main-thread join is not visible.
`gpu_render` and `render_core` take an optional `RenderControl*`; CLI and test
callers pass nothing and are unchanged.

The display path is wall-clock gated (doc 23): the transport encodes batches
without waiting and resolves the film only at a publish boundary, so the
supervisor may display fewer frames than there are batches. The 30 ms publish
interval is independent of the 100 ms document-edit poll in §5: the poll decides
when to restart, the publish interval decides when to upload.

The render worker owns a scene clone, so the main thread may mutate the scene
while a render is in flight. This is the reason `clone_scene` exists: `Scene`
stores raw item pointers in `by_id`, and an implicit copy would leave them
pointing at the source.

## 5. App surface

`src/app/shell.mm` owns the AppKit side; the lifecycle itself is the portable
supervisor:

- a 0.1 s `NSTimer` on the main run loop calls `LiveWatch::poll`;
- display publishes are wall-clock gated at 30 ms
  (`SupervisorConfig.publish_interval_ms`), independent of the 0.1 s document
  poll; the title still tracks the completed sample count at each boundary;
- a changed diff calls `start_render` (which sets the display token and calls
  `RenderSupervisor::start`) and the status label carries the diff reason;
- the graph canvas and the settings form re-sync from the same scene in the
  same tick, so panels never render stale document state;
- the render title carries a `· <reason>` suffix, so a restarted frame is
  distinguishable from the initial one (`item#1`, `links`, `manual`, …);
- `live` can be toggled off to inspect a frame while editing state. Graph
  edits still write the document and say so in the canvas status line.

Keys (alternate surface; the Phase 5c settings pane writes the same channels
through `KernelForm`, and the Phase 5d canvas writes links through
`link_nodes`/`unlink_input`; both re-sync after a key edit):

| Key | Effect |
|---|---|
| `+` / `-` | KernelSettings exposure ×1.25 / ×0.8 (0.05..20) |
| `[` / `]` | adaptive strength ×0.8 / ×1.25 (0.02..1) |
| `d` | display cycle `sRGB` → `ACES` → `Linear` → `sRGB709` → `Filmic` → `AgX` (string channel; PC5) |
| `space` | pause/resume the current generation |
| `l` | live pass on/off |
| `r` | manual restart |

The exposure/display keys also verify that the post stack is rebuilt for each
generation: the post settings are derived from the scene inside the worker.

## 6. Gates

`tests/live_smoke.cpp` — **50 checks**, CPU-only:

- fold stability, non-zero, one entry per item, order preserved;
- first poll quiet, quiet poll quiet, baseline advances after a change;
- camera edit is a modified item and not a links/outputs/version change;
- one-ulp float edit is detected;
- string-channel edit is detected (the gap the reference has);
- bool edit detected, item add/remove ids classified, links/outputs separate;
- item reorder reported as order, not as an item edit;
- combined links+outputs keeps both flags and names both in the summary;
- `dump_to_text` → `parse_from_text` preserves the fingerprint;
- `clone_scene` detaches items, rebuilds the id index, and mutations do not
  leak back;
- the `RenderControl` gate: a fresh gate passes; pause blocks a checkpoint
  thread until resume; cancel wakes a paused checkpoint with `false`; a
  pre-cancelled gate aborts `render_core` with `"render cancelled"`; an
  uncancelled gate renders normally.

`tests/gpu_parity.cpp` adds the same contract on Metal: a pre-cancelled gate
fails before dispatch, and a paused render blocks between passes then resumes
after `resume()`. Suite total is now **314 checks** for this slice; the
current full `gpu_parity` total is **642 checks**.

The live loop and window title are app code, not covered by the headless
suites; they were verified live with System Events (window title reports the
restart reason, pause at `17/64`, resume to done, live exposure/display
restarts). That verification is a manual gate, not a CI substitute.

## 7. Gaps and open questions

- **Coarse restart.** Any change re-renders, including post-only knobs such as
  exposure or display that could be re-applied to a retained linear frame.
  The design is honest but not yet cheap; a post-only fast path would need the
  diff to distinguish transport inputs from post inputs and a retained HDR
  frame. It is a separate, visible change.
- **Whole-document fold.** Overridden channels and channels the current plan
  ignores still restart. Narrowing the fold needs a resolved-dependency graph.
- **No camera-monitor split.** The reference separates camera updates from
  general scene state. tetopath currently treats both as item edits.
- **No editor events.** The fingerprint is polled; there is no explicit
  "document dirty" flag. At 10 Hz with a few dozen items this is cheap, but a
  large graph may want a dirty bit that short-circuits the fold.
- **Manual-only app gate.** The app path is verified with System Events; the
  lifecycle itself is now headless under `tests/supervisor_smoke.cpp`
  (`10-supervisor.md`). A main-queue marshalling test would need an app-level
  harness and remains open.
- **GPU resource reuse.** Pipelines are cached, but each `gpu_render` still
  builds transport/AOV buffers and command buffers per engagement. The publish
  side now reuses its storage (`PostWorkspace`, display staging) and caps
  in-flight command buffers at 8 (doc 23), but restart frequency is low, so the
  transport allocation is not a bottleneck yet.
