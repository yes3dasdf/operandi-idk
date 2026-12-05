# 23 — Progressive publish: wall-clock cadence, no per-pass host sync

**Status:** landed 2026-10-28 (P0–P4). Gates green; this page records the
cadence contract and the measured delta.
**Sources:** `the external observation archive (06-progressive-pipeline.md)` §1.1 (device-resident
film), §1.2 (async display), §2.2–§2.3 (region/cadence), §3 items 2 and 6;
`the external observation archive (07-live-save.md)` §4–§5 and rows `NP-01`…`NP-06`, `VP-01`…`VP-10`;
`../architecture/01-standalone-shell.md` §2.4 (progressive publish);
`09-live-pass.md` §4 (restart/cancel); `10-supervisor.md` §3 (publish and
finish); `22-pre-denoise-quality.md` §2 (measurement point).

This slice changes **when and how often a progressive frame reaches the
display**. It does not change the sample stream, the transport, the film, the
AOV set, the post stack, or file output.

## 1. Problem

Before this slice, the Metal progressive path did this once per four-sample batch:

```
encode transport -> encode film resolve -> commit -> waitUntilCompleted
  -> read adaptive count/converged state for the whole frame
  -> memcpy the whole film
  -> host post to 8-bit
  -> supervisor callback -> AppKit copy -> main-queue upload
```

Both observations identify the same defect from opposite ends:

| Evidence | Consequence |
|---|---|
| 06 §1.1: the reference's per-pass delta is upload camera → launch → extract display bytes; the film, sample state, and QMC state stay on device | no host copy of the film or adaptive state is needed per pass |
| 06 §2.3: viewport refresh is a user preference in **milliseconds** (30 ms default, 200 ms fallback), and the stats overlay reports FPS/ms-per-frame | display cadence is wall-clock, not one publish per sample batch |
| 07 §4/§5 and `NP-02`: our progress callback publishes unconditionally; the reference pulls on a timer and gates on a cheap content key | publish cost currently scales with pass count instead of with time |
| 07 `VP-06`: the host pixel buffer is reused when the size matches | publish should allocate zero bytes in steady state |
| 07 `VP-08` and `NP-01`: the live path never touches the filesystem; saving is a separate consumer | file output must stay out of publish |
| 07 `NP-11` (unverified): host publish was 61–76 % of wall time, per-pass sync/copy near 40 % at 640×360 | measure before and after; this page does not assume the number |

The current app is 320×240 at 64 spp, so the frame is small and the defect is
less visible than at the sizes `NP-11` describes. The design still targets the
seam, not a particular window size.

## 2. Decision

1. **Cadence is wall-clock and configurable.** `SupervisorConfig` gains
   `publish_interval_ms`. `0` means "publish every completed batch", which is
   the struct default and stays the test/CLI behavior; the app sets 30 ms.
2. **The transport does not synchronize per pass.** It encodes passes and waits
   only when a publish is due and once after the final pass. The film resolve is
   enqueued only at those boundaries; intermediate resolved films are never
   observed.
3. **The supervisor owns the gate.** It publishes at most once per interval,
   always publishes the first completed batch and the last, and suppresses a
   publish whose content key did not change. An optional `min_display_samples`
   floor withholds intermediate publishes until the film reaches that count;
   the transport applies the same floor so it does not resolve frames it will
   not show. The content key is
   `(generation, samples_completed)`; the display token remains the UI-side
   staleness guard.
4. **Adaptive convergence is still device-evaluated.** The host reads the
   adaptive state only at publish boundaries. A converged render may therefore
   dispatch up to one interval of extra no-op batches; the per-pixel count map
   is unchanged, which is the categorical parity rule.
5. **The display transform stays on the host for host post layers.** The
   `KernelSettings` tail (exposure + Linear/sRGB/ACES + dither + quantize) can
   run in the shell command buffer from a device snapshot (§3.5, OV6/R1). A
   publish with a host post layer (denoise, hot pixels, clamp, chroma
   aberration, lens flare) or a region blend keeps the host `apply_post` path,
   so those pixels are unchanged. This page does not move post layers into the
   transport.
6. **Saving stays separate.** Publish is file-free. The CLI result handoff
   remains after the final publish. Progressive on-disk saving is explicitly
   **not** adopted from external observation 07.
7. **State is engagement-scoped.** Publish interval, last-publish time, content
   key, and staging buffers live on the supervisor generation, never in a
   process global.

## 3. Contract

### 3.1 Public options

```cpp
// include/tetopath/render.h
struct RenderOptions {
  // ...
  // Display cadence inside the progressive transport. 0 = publish every
  // completed batch (historical behavior, used by gates and CLI). A positive
  // value is a wall-clock minimum between publishes. This is a view cadence,
  // not a look control, and it never changes the sample stream.
  int publish_interval_ms = 0;
  // Do not resolve an intermediate frame below this per-pixel sample count.
  // 0 disables the floor. First and last boundaries always resolve.
  int min_display_samples = 0;
};
```

```cpp
// include/tetopath/supervisor.h
struct SupervisorConfig {
  // ...
  // Wall-clock minimum between display publishes. 0 = every transport
  // callback (the struct default, used by the CLI and every gate). The app
  // sets 30 ms. The first and last frames always publish.
  int publish_interval_ms = 0;
  // R3 display floor: suppress intermediate publishes until the film has at
  // least this many per-pixel samples. 0 keeps the historical cadence; the
  // first and last frames always publish.
  int min_display_samples = 0;
};
```

### 3.2 Transport behavior

For a progressive render with `spp` and four samples per batch:

1. Encode the transport dispatch for batch *n*, commit it, and **do not wait**.
   Keep the command buffer handle until it is either waited on or superseded.
2. Before encoding the next batch, call `RenderControl::checkpoint()` as today.
   Pause blocks at this boundary; cancellation stops encoding.
3. When a publish is due (first batch, interval elapsed, sample floor met, or
   final batch):
   - encode the film resolve into the latest command buffer (or a new one),
   - `commit` and `waitUntilCompleted` on that last command buffer; an
     in-order queue guarantees every earlier buffer on the same queue finished,
   - read the film and the adaptive state,
   - call `progress(film, w, h, completed_samples, spp)`.
4. If the adaptive gate is active, evaluate "every pixel converged" at the same
   boundary and stop after it, exactly as today.
5. After the loop, one final wait covers the last command buffer before reading
   AOV buffers and the final film.

The default `publish_interval_ms = 0` reduces to "wait and publish after every
batch", so every existing gate keeps its callback count and pass values.

**In-flight bound.** The loop caps un-waited command buffers at
`kMaxInFlight` (proposed 8). Reaching the cap forces a publish boundary even if
the interval has not elapsed. This bounds driver memory and failure latency
without putting the host back on the per-pass critical path.

**Failure reporting.** Command-buffer status is inspected only after a wait. A
failed buffer fails the render with its Metal error; earlier buffers on the same
queue have already completed, so no partial state is published after the error.

**Pause/cancel latency.** A pause or cancel takes effect at the next batch
boundary, not at the next sample. With a 30 ms interval and small scenes this is
bounded by one batch, not one interval, because the checkpoint is per batch.

### 3.3 Supervisor behavior

`publish(frame, w, h)` becomes:

```
now = steady_clock::now()
key = (generation, samples_completed)
if (key == last_key) return                       // content gate
if (!first && !last && now - last_publish < interval) return
post into reused byte buffer                      // no allocation after warmup
on_frame(bytes, w, h, status)
last_publish = now; last_key = key
```

- The supervisor already rebuilds `PostSettings` once per generation.
- The display byte vector is reused when `w*h*3` matches and reallocated only on
  a size change (07 `VP-06`).
- The AppKit seam keeps copying into `state->rgb` because the frame pointer is
  callback-only. A later slice may hand ownership of the buffer over; that is
  not required for this one.

### 3.4 Statistics

`RenderStats` gains:

```cpp
int publishes = 0;        // completed display publishes
double publish_seconds = 0;  // host post + copy + callback time
double wait_seconds = 0;     // command-buffer waits inside the transport
```

`TETOPATH_PUBLISH_STATS=1` prints one line per generation. The CLI and tests may
read the fields directly. The fields are additive and default to zero, so no
existing consumer changes.

### 3.5 Device display handoff (OV6/R1, landed 2026-11-03)

At a publish boundary the transport already has the resolved linear film in a
device buffer. When the supervisor has a GPU display sink and the generation's
display tail is exactly the `KernelSettings` block, it hands that snapshot to
the embedder instead of copying the film to the host and running `apply_post`:

```
resolve into a fresh shared MTLBuffer        // one per publish, owner retained
snapshot(buffer, w, h, pass, owner)
supervisor -> GpuFrameFn(frame, status)
adapter: display_film + blit in the shell command buffer
```

- The snapshot buffer is fresh per publish, so the next transport batch cannot
  overwrite a frame the shell has not consumed. Without a sink the historical
  single `film_buf` is reused.
- Eligibility is decided once per generation: no denoise/hot-pixels/clamp/
  chroma-aberration/lens-flare and a full-frame region. A declined sink, a
  region publish, or a host post layer falls back to `apply_post` for that
  publish.
- A display encode failure disables the sink; the next publish uses the host
  RGB path. A headless caller (`render(nullptr)`) runs the same tail on the
  host from the shared snapshot, so it does not drop the frame.
- `RenderStats::gpu_display_frames` counts handoffs. The shell encode is not
  part of `publish_seconds`; `film_copy_seconds` remains for the convergence
  sample and the CPU film read.
- Pixel identity: the kernel is float and the host tail is double, so the gate
  admits at most a 1 LSB difference. With the tail disabled the host path is
  byte-identical to before.
- F4 output upsampling composes with this handoff: `GpuDisplayFrame` carries
  the display extent, while `snapshot` and the film stay at the transport
  extent. `params.upsampler` selects `none`/`linear`/`metalfx`; an equal extent
  forces `none`, and `GpuDisplayInfo` names the backend that actually ran. The
  host fallback resizes the linear film with `resize_bilinear_rgb` and reports
  `"linear (host)"`. See `design/34` §4.0j.

Measured with `supervisor_smoke --bench` (`materials`, 64 spp, 12 ms, 3
publishes, two runs): at 1920x1080 the host tail spent 0.620-0.624 s in publish
(0.585-0.589 s post) and the GPU tail spends timing noise; wall falls from
0.967-0.969 s to 0.285-0.289 s. At 640x360 wall falls from 0.108-0.114 s to
0.0338 s. The handoff is justified at the 1080p target, not as a preview-extent
win (transport dominates there).

## 4. Phases

Ordered so every phase is independently shippable and measurable. P0 is the
gate for P1; P2 is the transport change; P3 is the allocation/content polish.

### P0 — Baseline and instrumentation

**State:** landed 2026-10-28.

- [x] Add `publishes`, `publish_seconds`, `wait_seconds` to `RenderStats` and
      fill them in the supervisor and the Metal progressive loop.
- [x] Add `TETOPATH_PUBLISH_STATS=1` output (label, backend, size, spp,
      wall time, publishes, wait share, publish share).
- [x] Reuse the display staging buffer by size in `publish` (the first P3 item,
      taken here because it is one line and makes the baseline honest).
- [x] Record the current per-pass numbers at 320×240 and 640×360, 64 spp, CPU
      and Metal. Re-test `NP-11` rather than inheriting its number.
- [x] Extend the baseline table below.

Baseline (2026-10-28, Apple M4, `materials` scene at fixed 64 spp — the demo
builder opts into adaptive sampling — two runs each; wall is supervisor
generation time, shares are relative to it):

| Size | Backend | Wall | Publishes | Wait | Publish |
|---|---|---:|---:|---:|---:|
| 320×240 | CPU | 0.497–0.523 s | 1 | 0.0 % | 0.3 % |
| 320×240 | Metal | 0.058–0.067 s | 16 | 35.7–38.6 % | 29.2–34.0 % |
| 640×360 | CPU | 1.442–1.445 s | 1 | 0.0 % | 0.3 % |
| 640×360 | Metal | 0.113–0.115 s | 16 | 28.3–31.1 % | 52.9–54.3 % |

**Reading.** The CPU path publishes once at the end, so `NP-02` is a Metal-path
cost only. At both preview sizes the Metal path spends roughly two-thirds to
five-sixths of its wall time in per-batch waits plus host publish, and the
publish share grows with resolution while the wait share shrinks. `NP-11`'s
"per-pass sync and copy ovtetoad near 40 %" is the right order of magnitude;
the publish share is larger than that row suggested, so P1 is the first lever
and P2 is the second.

A demo run at 640×360 (adaptive on) measured 0.105 s wall, 16 publishes, 20.9 %
wait, 56.5 % publish — the same shape.

**Exit:** numbers are recorded; no pixels change. The measured share is not
negligible, so P1 and P2 are greenlit.

### P1 — Supervisor cadence gate (host side)

**State:** landed 2026-10-28.

- [x] `SupervisorConfig.publish_interval_ms` (`0` = every callback; the struct
      default keeps CLI/gates unchanged, the app sets 30 ms).
- [x] Per-generation `PublishGate`: monotonic clock, `(samples)` content key,
      first and last frame rules.
- [x] Reuse the display byte buffer by size.
- [x] Wire the app's `start_render` (30 ms) and leave CLI/tests at 0.
- [x] `supervisor_smoke`: gate unit checks (first, duplicate content, interval,
      forced last, zero/negative interval); interval 0 publishes every batch; a
      1 s interval coalesces to first+last; final pixels are byte-identical to
      interval 0; pass values still advance to the budget.
- [x] App launches with the 30 ms config; the pass/title update still advances
      (publishes are throttled, `update_progress` is not).

Measured with `supervisor_smoke --bench` (app-like sink that copies the frame,
`materials`, 64 spp, Metal, two runs):

| Size | Interval | Wall | Publishes | Wait | Publish |
|---|---:|---:|---:|---:|---:|
| 320×240 | 0 | 0.040–0.050 s | 16 | 36–40 % | 40–54 % |
| 320×240 | 30 | 0.015–0.020 s | 2 | 57–78 % | 13–17 % |
| 640×360 | 0 | 0.089–0.106 s | 16 | 28–31 % | 69–71 % |
| 640×360 | 30 | 0.034–0.045 s | 2–3 | 66–72 % | 22–25 % |

**Reading.** Coalescing cuts wall time ~2.5× at both sizes and removes ~90 % of
host publish time. The wait share now *rises* as a fraction because the fixed
per-batch waits dominate the smaller total; that is exactly what P2 targets.

**Exit:** the app publishes on a timer, the final pixels are unchanged, and the
host-side gate is covered headlessly. P2 is greenlit.

### P2 — Remove per-pass GPU synchronization

**State:** landed 2026-10-28.

- [x] Split `dispatch_pass` into `encode_batch` and a publish boundary; the
      former commits without waiting, the latter adds the film resolve to the
      resolving batch, waits, checks every queued buffer, and reads.
- [x] Move `read_counts()` / `all_converged()` to publish boundaries.
- [x] Implement the `kMaxInFlight = 8` cap and error-after-wait handling.
- [x] Keep `publish_interval_ms = 0` exactly equivalent to today's per-batch
      callback sequence (one resolve+wait per batch, same pass values).
- [x] `gpu_parity`: all existing progressive cases unchanged at interval 0; one
      10 s interval case asserts 16→3 callbacks, monotone pass values, first
      callback at the first batch, final pass == spp, and final pixels equal to
      interval 0 (exactly equal).
- [x] `gpu_parity`: adaptive interval case still matches the one-shot count map;
      a throttled cancel returns at the next batch boundary.
- [x] Re-run the P0/P1 measurement and record the delta.

`RenderOptions.publish_interval_ms` is the transport-side cadence. The
supervisor passes its configured interval through, so the transport resolves
and reads adaptive state only when a publish is due. With `0` the transport
waits after every batch, so the CLI, every existing gate, and the quality
harness keep their historical callback sequence.

Measured with `supervisor_smoke --bench` after a warmup render (app-like sink,
`materials`, 64 spp, Metal, three warm runs):

| Size | Interval | Wall | Publishes | Wait | Publish |
|---|---:|---:|---:|---:|---:|
| 320×240 | 0 | 0.037–0.044 s | 16 | 40–44 % | 53–65 % |
| 320×240 | 30 | 0.010–0.013 s | 2 | 65–69 % | 19–24 % |
| 640×360 | 0 | 0.088–0.104 s | 16 | 28–32 % | 65–69 % |
| 640×360 | 30 | 0.025–0.027 s | 2 | 66–68 % | 29–30 % |

**Reading.** Versus the P1 30 ms rows (0.015–0.020 s and 0.034–0.045 s), P2 is
another ~30–35 % at both sizes, or ~3.6× versus the interval-0 path
(0.037 → 0.010 s at 320×240; 0.094 → 0.026 s at 640×360). Host publish is now
~8 ms at 640×360 instead of ~62 ms. The wait share stays high because the GPU
must still execute every transport batch; the win is that the host encodes
ahead instead of serializing commit→wait→post on every batch. Absolute wall
time is now close to the transport's own GPU time, so further gains need a
different transport, not more host tuning.

**Exit:** `wait_seconds` and `publish_seconds` left the per-pass path; the
measured wall time wins at both sizes, so P2 stays.

### P3 — Content gate and allocation-free steady state

**State:** landed 2026-10-28.

- [x] Suppress a publish whose `(generation, samples)` key is unchanged. The
      per-generation `PublishGate` already did this; P3 adds the explicit
      generation test so a new engagement republishes the same sample count.
- [x] Add `PostWorkspace` (working copy, layer snapshot, flare low/scratch) so
      `apply_post`/`apply_post_float` allocate only on the first frame at a
      given size; the existing one-shot overloads remain and create a local
      workspace.
- [x] Re-check the publish lambda: it only copies, applies the prebuilt
      `PostSettings`, and calls the sink. No file I/O, path building, or scene
      evaluation.
- [x] `post_smoke` (37 → 44 checks): post-off and post-on bytes match the
      one-shot overload; a reused workspace produces identical bytes; capacity
      is unchanged after a repeat frame and after a smaller frame.
      `supervisor_smoke` (88 → 89 checks): new-generation content key.
- [x] UI sink polish not needed: the supervisor gate never hands the sink an
      unchanged `(generation, samples)` frame, so the AppKit copy is already
      content-gated.

**Measurement.** At 640×360 / 30 ms the publish share is unchanged
(0.0076–0.0080 s in three runs; P2 measured 0.0077–0.0078 s). The default
preview scene has no heavy layers, so the allocation saving is below timing
noise at this size. The win is the steady-state contract: after the first frame
the publish path reuses fixed storage and never re-uploads an identical frame.
The gate is the capacity check in `post_smoke`, not a wall-clock threshold.

**Exit:** steady-state publish allocates zero bytes after the first frame and
never re-uploads an identical frame.

### P4 — Record, ratchet, and close

**State:** landed 2026-10-28.

- [x] Recorded the measured before/after table and the accepted interval default.
- [x] Updated `09-live-pass.md` §4/§7, `10-supervisor.md` §3, and
      `22-pre-denoise-quality.md` (the quality harness stays interval 0).
- [x] Added the cadence-contract and no-per-pass-sync decision rows to
      `PROJECT.md`.
- [x] Updated `docs/README.md` and `PROJECT.md` next actions.
- [x] Re-ran every gate, including `progressive_quality` and the app launch
      check.

**Accepted defaults.** The app sets `SupervisorConfig.publish_interval_ms = 30`
and the transport inherits it. The CLI, every gate, and the quality harness keep
`0`, which is the structural default and preserves the historical per-batch
callback sequence. The 30 ms is a *display* cadence, not the 100 ms document-edit
poll: the poll decides when to restart, the publish interval decides when to
upload. They stay separate because a fast edit poll and a slow display cadence
are different requirements.

**Final measurement** (Apple M4, `materials`, 64 spp, Metal, app-like sink,
warm; three runs):

| Stage | 320×240 | 640×360 | Publishes |
|---|---:|---:|---:|
| P0 interval 0 (per-batch sync + post) | 0.037–0.050 s | 0.088–0.106 s | 16 |
| P1 host gate only | 0.015–0.020 s | 0.034–0.045 s | 2 |
| P2 transport boundary | 0.010–0.013 s | 0.025–0.027 s | 2 |
| P3 (+ workspace) | 0.010–0.017 s | 0.025–0.033 s | 2 |

**Reading.** The slice is ~3.6× at both preview sizes. Host publish at 640×360
falls from ~62 ms to ~7.7 ms; the remainder is transport GPU time. P3 is within
timing noise of P2 — its win is the steady-state allocation/capacity contract,
not wall time. At 320×240 a full render is now ~10–17 ms, so the 30 ms interval
usually produces the first frame and the final frame only.

**Exit:** the slice is documented with numbers, the gates are green, and later
live features can rely on the publish seam.

## 5. Gates

| Gate | What it proves | Where |
|---|---|---|
| `publish_interval_zero_identity` | interval 0 keeps every callback and every pixel | `gpu_parity` |
| `publish_cadence` | interval > 0 publishes fewer frames, first/last present | `supervisor_smoke`, `gpu_parity` |
| `publish_min_samples` | a sample floor suppresses intermediate frames, first/last present | `supervisor_smoke` |
| `publish_content_gate` | an unchanged content key does not republish | `supervisor_smoke` |
| `publish_cancel` | cancellation/pause publishes no stale frame | `supervisor_smoke`, `gpu_parity` |
| `adaptive_count_map` | host-side check cadence does not change samples | `gpu_parity` |
| `progressive_quality` | interval 0 has no quality change | unchanged harness |
| `publish_allocation` | zero steady-state publish allocation | `post_smoke` capacity reuse |
| `display_handoff` | kernel tail within 1 LSB of `apply_post`, snapshot identity, GPU/host routing | `display_hook_smoke` |
| `display_upsample` | display extent may exceed the film; identity is byte-identical; linear/host tails agree; MetalFX backend/fallback is reported; region and below-floor terminal frames stay at film resolution | `display_hook_smoke` |

A cadence test must not assert exact wall-clock counts. It asserts
`0 < publishes < batches`, monotone pass values, and a final frame equal to the
interval-0 run. Timing-dependent exact counts would be flaky.

## 6. Explicitly deferred

- **GPU tonemap / async display pass** (06 §1.2): the `KernelSettings` tail
  landed as OV6/R1 (§3.5). Moving the host post layers, region blending, or
  AOV resolve to the GPU still needs its own decision and measurement.
- **Interactive region + feather** (06 §2.2): a later `Frame` scope, built on
  this publish seam.
- **Resume-after-done / film preservation** (06 §1.5): needs a persistent
  transport session, not just a cadence change.
- **Work ID / blend-key tokens** (06 §2.1): the generation + content key is
  enough for one engagement; a queue of engagements can add the split later.
- **Progressive file saving** (07 §5 item 1): rejected as negative evidence.
- **Adaptive device-side done flag**: a possible follow-up that removes the
  remaining per-interval host probe; the count map is the gate for it.

## 7. Risks

| Risk | Mitigation |
|---|---|
| Unbounded queued command buffers | `kMaxInFlight` forces a boundary; buffers are shared, not copied |
| Errors surface later | inspect status only after a wait; fail the generation, never publish partial state |
| Adaptive overshoot | check at publish boundaries only; bounded by one interval, count map unchanged |
| Pause/cancel latency | checkpoint remains per batch, not per interval |
| Timing tests flake | interval 0 in parity/quality; cadence tests assert ranges, not exact counts |
| Short renders publish once | first and final batches always publish; a <30 ms render is one visible frame |
| Post edits still restart | unchanged; the post-only fast path remains a separate item (`09-live-pass.md` §7) |

## 8. Open questions

Resolved by P4:

- **30 ms app default.** Accepted. It matches the reference's default and keeps
  the preview responsive without publishing more often than the transport can
  produce a frame. The 100 ms document-edit poll stays a separate timer: it
  decides when to restart, not when to upload.
- **Settings-pane preference.** Not adopted in this slice. The interval stays a
  supervisor config until a user-visible need or a statistics overlay appears
  (07 `VP-01` remains the reference for that future surface).
- **AppKit content key.** Not needed. The supervisor suppresses duplicate
  `(generation, samples)` publishes before the sink, so the display token plus
  the supervisor gate are sufficient.
- **Final publish value.** Keeps the requested cap, as the existing callback
  contract does; `kDone` still reports the actual adaptive range in the title.

Still open:

- Do we need a device-side convergence flag before region rendering, where the
  host check would otherwise read a large partial film per interval?
- Should a post-only edit reapply the retained linear frame instead of
  restarting? That remains `09-live-pass.md` §7, not a publish-cadence item.
