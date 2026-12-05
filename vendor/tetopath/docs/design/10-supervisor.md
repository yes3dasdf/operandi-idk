# 10 — Render supervisor

**Status:** implemented 2026-10-27 (Phase 5b).
**Sources:** `../architecture/01-standalone-shell.md` §2.2 (supervisor
lifecycle) and §2.4 (progressive publish); `09-live-pass.md` §4 (restart and
cancellation); `../design/03-kernelplan.md` for the transport boundary.

This slice moves the render lifecycle out of the AppKit seam into portable C++.
The app keeps the window, view, live timer, and main-queue marshalling; it no
longer knows how a generation is cloned, cancelled, joined, or restarted.

## 1. Why a core supervisor

Until 5a the shell owned a `std::thread`, a generation counter, a cancel flag,
the scene clone, the post stack, and the backend fallback. That made the app
path untestable headlessly and duplicated lifecycle rules the CLI also needs.
The supervisor fixes the boundary:

```
UI thread                    supervisor worker              transport
---------                    -----------------              ---------
start(scene,cfg)  ────────►  clone + post + select
                             gpu_render / render_core  ───►  checkpoints
pause/resume      ────────►  RenderControl gate
stop              ────────►  cancel + join
                             on_frame(display bytes)
                             on_status(state changes)  ◄───  done/failed
```

The supervisor is the one place that decides "Metal or CPU", "publish this
frame", and "this generation is over". The transports stay unaware of threads,
scenes, or the UI.

## 2. States

| State | Meaning |
|---|---|
| `kIdle` | no generation is running (initial state or after `stop`) |
| `kRendering` | a worker is dispatching samples |
| `kPaused` | the worker is blocked at a checkpoint |
| `kDone` | the last generation completed (`stats` is valid) |
| `kFailed` | the last generation failed (`error` is non-empty) |

`SupervisorStatus` also carries the generation counter, the caller's opaque
`token`, the last pass/passes, the backend (`metal`/`cpu`), the config label,
and a copy of `RenderStats` on completion. Status is passed **by value** so an
embedder can enqueue it (for example into an Objective-C block) without
capturing a dead reference.

The LM0/LM1/LM2 live-update observations (docs/design/59 §4.3) are additive
`RenderStats` fields filled at completion: `plan_scope`, `film_scope`,
`film_reused`/`film_age_ms`, the per-domain rebuild times,
`full_update_reason`, `update_bits`, `avg_samples`/`max_samples`,
`samples_per_sec`, `mouse_updates`/`non_mouse_samples`, and
`generation_wall_ms`. `plan_scope` reports the restart decision class
(`camera` from `start_camera`, `none` when the retained plan matched or a
post-only republish ran, otherwise `full`), while `plan_reused` remains the
backend reuse fact.

LM2 adds one narrow entry beside `start`/`start_camera`:
`republish_post(scene, config, width, height)`. It re-runs only the display
stack over the linear film retained by the last successful generation and
publishes one frame under the same generation. It is not a lifecycle restart:
the worker, plan, film, and generation stay put. It returns false (and the
caller starts a normal generation) when the generation is unfinished, no film
was retained, the extent or plan key differs, or the new post settings are
invalid. The retained scene/fingerprint/config are updated on success so the
next restart classifies against the post-updated document.

LM4 adds film continuation to the same config/options contract:
`continue_film`, `sample_offset`, `preview_low_samples`,
`preview_high_samples`, and `convergence_target` on `SupervisorConfig`;
`continue_film` and `film_samples` on `RenderOptions`. `spp` stays the total
target and `film_samples` is the already-accumulated count, so a Metal
generation with a retained plan runs `[film_samples, spp)` and resolves by the
total. A miss (plan/worker backend mismatch) is a normal full generation and is
named in `full_update_reason`; the CPU oracle has no retained accumulator and
reports `film continuation requires the Metal backend`. The publish callback
samples the film on a 32 px tile grid, reports the sampled global delta and the
95th-percentile tile delta, and may request a stop only when
`samples >= preview_low_samples`, `samples < spp`, and
`convergence_p95 <= convergence_target` (0 disables). The supervisor gets the
target from the caller; the app passes 0 for a final render so a final still
reaches `spp`. `start` still means a new film; `start_camera` still resets it.

## 3. Lifecycle

### start

1. Cancel any current generation's control. The persistent worker returns at
   its next checkpoint, then picks up the new job; it is not joined.
2. Clone the scene with `clone_scene` (the supervisor owns the copy; the caller
   may keep editing its document). `start_camera` skips this clone and reuses
   the previous scene (design/57 LV1).
3. Create a fresh `RenderControl`, paused if `start_paused` is set.
4. Allocate a generation and capture the config (`spp`, resolution, backend,
   fallback policy, label, token).
5. Emit the initial status, then post the job to the worker (spawning the
   thread only on the first start). Only `stop()` joins the worker.

`start` returns the generation. `restart()` calls `start` again from the last
scene/config; the scene is cloned again, so a restart never shares mutable
state with the previous generation.

### Backend selection

| Config | Behavior |
|---|---|
| `kCpu` | CPU oracle only; tests and the CLI's hidden `--cpu` flag |
| `kMetal` | default; requires a device; missing device is `kFailed` |
| `kAuto` | test-only: Metal when available, CPU otherwise |

The app and CLI never select `kAuto` (docs/design/29 §0.3). The fallback is
opt-in: `allow_cpu_fallback` defaults to false, and only the `kAuto` selection
test turns it on. When `kAuto` is used and `gpu_render` fails after a device was
found, the supervisor falls back to the CPU reference unless the flag is false.
Cancellation is not a failure and never triggers a fallback. The fallback reason
is reported in `SupervisorStatus.warning` (`metal: …`) while the generation
still succeeds; a missing device under `kAuto` is not a warning, and `kMetal`
failures stay `kFailed` (Phase 5e, `11-cli-output.md`).

The supervisor always uses the progressive transport path (it passes a
progress callback), so pause and cancel have a between-pass checkpoint. The
one-shot path remains a CLI/test concern.

### pause / resume

`RenderControl` is a shared gate:

- `cancel()` is terminal: it clears pause and wakes every waiter;
- `pause()`/`resume()` toggle a flag and notify;
- `checkpoint()` returns false when cancelled and blocks while paused.

The CPU reference calls `checkpoint()` before the render and between pixels.
The Metal path calls it before each four-sample batch. A pause therefore stops
*new* work at a batch boundary; the last completed frame is already published,
and the accumulated buffers are preserved until resume.

Pause is reversible and keeps the generation alive. `stop()` while paused
cancels the blocked worker, joins it, and returns to `kIdle`.

### publish and finish

The supervisor applies the host post stack to each published frame, so display
bytes are the only image the app receives. Post settings are rebuilt from the
scene for every generation; a live edit to exposure/display is a restart in
this slice (the post-only fast path remains an open item from doc 09).

Publishing is wall-clock gated (`SupervisorConfig.publish_interval_ms`, `0` =
every transport callback). A per-generation `PublishGate` always takes the first
and last frames, suppresses an unchanged `(generation, samples)` key, and
coalesces intermediate batches. The transport inherits the same interval, so it
encodes batches without waiting and resolves the film only at a boundary
(`23-progressive-publish.md`). The display byte buffer and `PostWorkspace` are
reused by size; the publish lambda does no file I/O, path building, or scene
evaluation.

On success the worker emits `kDone` with the transport stats. On a plan,
device, shader, or post error it emits `kFailed` with the message. A cancelled
generation emits neither; `stop()` owns the return to `kIdle`.

### result handoff (Phase 5e)

An optional `ResultFn` receives the *final linear* frame once per successful
generation, after the last display frame is published and before `kDone`:

```cpp
struct RenderResult {
  const float* linear;     // width*height*3 HDR, callback-only lifetime
  int width, height;
  const AovBuffers* aovs;  // null unless config.aov_mask requested data
  RenderStats stats;
  std::string backend;
};
```

The pointers are borrowed exactly like the display frame. A result callback may
block (the CLI writes files synchronously) but must not call back into the
supervisor. `SupervisorConfig.aov_mask` makes the transport allocate and resolve
those buffers; the supervisor still never chooses paths or writes files — that
is the file stage's job (`11-cli-output.md`). Failed and cancelled generations
call it zero times; an empty `ResultFn` is valid and is what the app uses.

## 4. Threading rules

- Control calls (`start`, `restart`, `pause`, `resume`, `stop`, `wait`) must be
  serialized by the embedder; the app calls them on the main thread.
- One persistent worker thread serves every generation. `start`/`restart`/
  `start_camera` cancel the active control and post a job; only `stop()` joins.
  A restart therefore does not spawn a thread (design/57 LV1b).
- `wait()` waits for the current generation to finish without cancelling; the
  persistent worker thread stays alive. It does not resume a paused generation,
  so calling it while paused blocks until another thread resumes or stops.
- Callbacks may run on the worker (`on_frame`, `on_status` from the render) or
  on the control caller (`on_status` from pause/resume/stop). They must be
  cheap and must not call back into the supervisor.
- `on_frame` runs at publish boundaries (the first and last batch plus the
  configured interval), not once per transport batch. `on_status` still sees
  the completed sample count at each boundary.
- The frame pointer is valid only during the callback; copy the pixels.
- A frame's bytes and status describe the generation that produced them. The
  app pairs them with a `token` set before `start` and drops stale queued
  blocks. The supervisor's own generation counter is the restart identity.

## 5. Gate

`tests/supervisor_smoke.cpp` — **89 checks**, linked against both backends:

- CPU start → done: generation, token, label, backend, stats dimensions,
  adaptive per-pixel counts, sample total, idle state;
- one final CPU frame with the right size, non-empty pixels, and echoed token;
- `kRendering` and `kDone` status transitions;
- a new start uses the new scene (frame checksum changes), and `restart`
  reuses it (same checksum);
- `start_paused` blocks the worker, survives a delay, then resumes to done;
- `stop` on a paused generation reaches idle and emits no late status;
- `stop` on an active CPU render cancels and joins;
- an empty scene fails with `no renderable shapes`;
- `kAuto` completes and reports the same backend in status and stats (Metal
  when a device exists, CPU otherwise);
- the Phase 5e result handoff: one call per successful generation, before
  `kDone`, with linear pixels, stats, backend, and the requested resolved AOV
  planes; `aovs` is null for a beauty-only run; a cancelled generation calls
  the result zero times; a supervisor without a result callback stays valid;
- publish cadence (doc 23): `PublishGate` unit checks for first frame, duplicate
  content, interval, forced last, zero/negative interval, and a new generation;
  interval 0 publishes every batch; a 1 s interval coalesces to first + last;
  final pixels are byte-identical to interval 0; the pass counter still reaches
  the budget;
- repeated `stop` is safe.

The always-on suites accompany it: `live_smoke` (50 checks) covers the
`RenderControl` pause/cancel semantics directly, and `gpu_parity` (642 checks)
adds Metal renders that must block at a paused gate and resume, plus the P2
transport-cadence and adaptive count-map gates. The app path is still verified
manually with System Events (pause at `17/64`, resume to done; live
exposure/display restarts).

## 6. Gaps and open questions

- **One result sink.** The final-frame handoff is a single callback, not a
  sink list; an app preview plus file output in the same generation would need
  a fan-out (recorded in `11-cli-output.md` §6).
- **Pause resolution is per checkpoint.** CPU pauses at a pixel, Metal at a
  four-sample batch. A finer-grained GPU pause would need sample-level dispatch.
- **Adaptive convergence is checked at publish boundaries.** A converged render
  may dispatch up to the in-flight cap (8) or one interval of no-op batches
  before the host sees it. The per-pixel count map is unchanged (doc 23).
- **Display cadence is a supervisor config.** No settings-pane preference yet;
  the reference's user-visible refresh interval (`07 VP-01`) is a later surface.
- **Cancelled generations publish partial state.** The app discards it by
  token; a non-UI consumer must do the same.
- **Restart is not resumable.** `restart()` begins a new accumulation rather
  than resuming the old sample stream. Resuming would be a different feature
  with its own seed/ordering contract.
- **No tile streaming.** Frames are full-image callbacks, matching the current
  view. Tiled delivery is the progressive-view optimization left for later.
- **Post-only edits still restart.** Same open item as doc 09: retaining the
  linear HDR frame would let exposure/display re-resolve without re-rendering.
- **Single worker.** One generation at a time; no render queue or background
  farm. That matches the app and keeps cancellation ordering simple.
