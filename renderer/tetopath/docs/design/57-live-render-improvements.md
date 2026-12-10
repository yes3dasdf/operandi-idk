# 57 - Live rendering improvements: the Ghidra decompiler pattern dive

**Status:** written 2026-11-02, proposed. **LV1a and LV1b landed 2026-11-02**:
the camera-only live restart (`Scene::content_hash`,
`PathTracer::set_preview_camera`, `RenderSupervisor::start_camera`,
`restart_scope`/`scene_reused` status, and the extended
`scene_smoke`/`pathtracer_smoke` gates), then the persistent worker and
retained plan/GPU buffers (`plan_key`/`retain_plan`/`plan_reused`). **LV2
(retained film) and LV3 (convergence gate) landed 2026-11-02 as `design/59`
LM4**, validated 2026-11-03; LV4-LV8 remain a plan or are re-homed by `59`
§7.1. No other `src/` changes in this session.
**Ordering update (2026-11-02):** `design/59` is now the execution plan for the
Host/Spectral observational round. This page stays the Ghidra-source mechanism
catalog and records LV1a/LV1b; where `59` and this page disagree on order, `59`
wins. `59` §7.1 maps each remaining LV item to its new phase or its measured
deferral.
The output is a read of an external codebase's scheduling/budget/incremental
machinery, a diagnosis of the app's live loop against it (section 2), and
eight ranked recommendations with seams named (section 4) - not a patch.
**Scope owner:** `src/app/app.mm` (camera consumption, debounce, control
dispatch), `src/render/pathtracer.mm` (`start_render`, publish handoff),
`src/tetopath/src/core/supervisor.cpp` (generation lifecycle),
`src/tetopath/src/gpu/device.mm` (batch loop), `src/app/control_server.cpp`
+ `tools/teto_mcp.py` (agent surface).
**Sources:** Ghidra 12.2's own open-source decompiler C++ tree
(`SRC-GHIDRA-DECOMP`, below) — a different body of evidence from
`the external observation archive (08-ghidra-workspace.md)`, which seeds the vendor-browser
workspace (`SRC-GHIDRA-12.2/examine/…`). The vendor decomp directories
remain non-citable; nothing below touches them. Also:
`design/09` (fingerprint/restart contract), `design/10` (supervisor),
`design/23` (publish cadence), `design/34` (overhaul), `design/53` (live
session grammar, written for the retired Blender line; the grammar is
engine-agnostic and this page ports it), `the external observation archive (00-provenance.md)`
(the distilled doc-06 progressive-pipeline summary and the loss of the
`spectral-map` blueprint), `the external observation archive (08-ghidra-workspace.md)` §3 notes
(`reference-renderer-api-surface.md` film/work/wipe contract,
`host_live_preview_progressive_analysis.md` partial vs full update).

---

## 0. Source ID and clean-room note

This session read Ghidra's *own* source code — the tool's native decompiler —
at:

```text
SRC-GHIDRA-DECOMP = the analysis workspace's Ghidra decompiler source tree
```

That tree is Ghidra's public source (license terms in the Ghidra install's
`LICENSE` files); reading it is not the vendor-binary work governed by
`the external observation archive (08)`.
The borrow below is nevertheless behavioral: patterns, protocols, and
budget shapes — paraphrased, with file/line citations — no code moves
into `src/` without being rewritten against the teto contracts in
`design/09`/`10`/`23`. Ghidra itself is Apache-2.0/GPL upstream; treat
`SRC-GHIDRA-DECOMP` citations the way `SRC-GHIDRA-12.2` citations are
treated: name the file and the snapshot read (2026-11-02).

Note the string collision to avoid in future pages: `SRC-GHIDRA-12.2`
(ref `the external observation archive (08)`) means the *renderer/plugin RE workspace* in
`examine/`; `SRC-GHIDRA-DECOMP` means the *decompiler's own source*. They
are different evidence kinds.

---

## 1. Why a decompiler

A function decompiler is the closest published-at-source analog of the
problem teto's live pass has: it turns a large immutable input (a binary)
into a progressively better structured output (an AST-like artifact), under
a per-work budget, with interruption, restarts, caching across client
commands, and a partial-view consumer that can ask for a rendering ("print
C flat") of *not yet converged* internal state at any time. The decompiler
also answers the two questions the 2026-10-27 live pass deliberately left
coarse (`design/09` §7): *how small can a restart be*, and *how does one
make an unbounded refinement computable and stoppable*.

The `spectral-map` blueprint (docs 06 and `14-ui-live-render.md`) is lost —
`<analysis-workspace>/` no longer exists as of 2026-11-02
(`00-provenance.md` anticipates exactly this). Its distilled summary
survives in `00-provenance.md`
line 76: **device-resident film/sample/QMC state, async tonemap display,
adaptive variance gate, mid-render denoiser schedule, film work/discard
protocol, interactive region, viewport cadence/priority**. That one line,
plus the `SRC-GHIDRA-12.2` notes' film/work/wipe contract and Host's
partial-vs-full preview split, is the Spectral/Host target this page designs
toward. Ghidra supplies the *mechanisms* those products behave like.

---

## 2. Diagnosis: what the app currently does

Today every state change rides one coarse path (`PathTracer::start_render`
→ `RenderSupervisor::start`), which cancels + joins the old worker, clones
the scene, rebuilds `engine_scene` and GPU buffers, and spawns a fresh
thread:

| Trigger | Throttle | Effect | Path |
|---|---|---|---|
| Camera drag orbit/pan/zoom/button | 30 Hz cap | full restart at preview budget (scale + `preview_samples`, default 1 spp, ≤640 px long edge) | `app.mm` `handle_camera_navigation` → consumption block → `set_preview_scene` |
| Scene document edit (`scene.touch()`) | 200 ms debounce | full restart at full budget (`settings.samples`, default 64 spp, viewport res) | `app.mm` debounce → `set_scene` |
| `refine` MCP verb | none | full restart at full budget | `app.mm` → `set_scene` |
| Resize | 200 ms debounce | full restart | `app.mm` |

Already incremental **within** one generation (`design/23`): ≤4-sample
batches, `PublishGate` wall-clock cadence, `kMaxInFlight = 8` command
buffers in flight, reused `PostWorkspace` + display staging,
per-pixel adaptive sampling with `all_converged()` early exit, and the
`RenderControl` pause/cancel checkpoints checked before each batch.
Not incremental **across** generations: nothing survives a restart except
the PSO cache, the post workspace, and the display texture. The kernel
further already has the resume geometry for a live model —
`RenderOptions::sample_offset` (first global sample index of the stream,
`include/tetopath/render.h`) feeding sequential per-sample RNG streams in
`kernels.metal` — but the app sets `sample_offset = 0` always.

Consequences named honestly in `design/09` §7: coarse restart (post-only
knobs re-render transport), whole-document fold, no camera/content split,
GPU resources rebuilt per engagement. All four are addressed below.

The agent surface mirrors the coarseness: `set_preview {auto_refine:false}`
holds a low-res frame, `refine` restarts from zero, and `wait` is a
20 ms client-side poll in `teto_mcp.py` over `status` fields
(`generation`, `frame_serial`, `completed_samples`, `preview`).

---

## 3. What the decompiler actually does (the mechanism inventory)

Read at `SRC-GHIDRA-DECOMP` on 2026-11-02; the four idioms the
recommendations use:

- **Narrow, typed invalidation.** `clearAnalysis` is per-object ×
  per-derivation-level: it clears derived facts (ops, blocks, unlocked
  symbols, warning comments) and *keeps* locked input data (overrides,
  locked prototypes) — `architecture.cc:335-341`, `funcdata.cc:84-112`
  ("Do not clear overrides"). A restart's blast radius is a parameter of
  the invalidation, not a property of the whole state.
- **Counter-and-abate refinement.** Every refinement unit is
  interruptible and resumable: `Action::perform` loops `apply()` until a
  change counter stalls (`rule_repeatapply`), and a breakpoint suspends by
  saving `status = status_mid` so the *next* `perform()` resumes exactly
  within the unit (`action.cc:298-362`, `action.hh:64-78`). Escalation is
  a budget shape: cheap widening first, escalation only if the cheap pass
  proved insufficient (`heritage.cc:870-894`, `rangeutil.cc:2524-2538`);
  a plateau counter flips a global "don't try harder" flag consumed
  everywhere downstream (`coreaction.cc:5747-5770`); per-run restarts of
  a stage are budgeted (`maxrestarts`, `action.cc:553-582`) and requested
  explicitly (`setRestartPending`, i.e., "the first pass discovered it
  needed a stronger interpretation; rerun the stage").
- **Budgets that truncate with verdicts, never abort.** Over-budget work
  yields an artifact plus a visible degraded marker (an artificial halt op
  + a recorded warning) — `flow.cc:385-407` — and "fatal vs truncate"
  is a first-class option (`options.cc:763-812`).
- **Merged consensus from repeated cheap passes.** The parameter-recovery
  idiom: register every candidate as a *trial* on the first sweep; later
  sweeps re-check only unchecked trials plus new evidence; per-pass
  verdicts are memoized, the pass count is budgeted (`maxpass` = 3), and
  the result is *committed once* then scratch discarded
  (`fspec.cc:5518-5586`, `fspec.hh:204-260`, `coreaction.cc:1821-1865`).

Two smaller ones used in section 4: print-vs-transform separation (the
output "view" can render not-yet-converged internal state at any pipeline
depth — `printlanguage.cc`, `ifacedecomp.cc:921-933`); the per-opcode
dispatch table, so refinement rules only touch regions that declared
interest and cascade in-place without re-scan (`action.cc:740-751`,
`822-888`); the client-visible two-stream split (`optr` for interactive
response vs `fileoptr` for bulk output, `interface.cc:554-610`); and an
explicit "invalidate everything below cost X" client lever
(`FlushNative`, `ghidra_process.cc:255-266`) used when implicit
invalidation tracking is provably more expensive than a wipe.

---

## 4. Recommendations (ranked; LV1–LV8)

Each item names: the teto seam, the pattern source, and the Spectral/Host
behavior it replicates. LV1, LV2, and LV5 are one refactor shaped the
same way — "make generation restarts narrow" — and should be cut
together.

### LV1 — Camera-only restart path (content stays resident)

A `camera_dirty` tick currently rebuilds the world to change a matrix.
Add `RenderSupervisor::update_camera(...)` (or keep the worker alive and
route a camera uniform update through the existing mutex): keep the
resident `engine_scene` (geometry, acceleration structure, textures, post
stack), replace the camera buffer, reset the `accum` buffer, keep the
worker thread and command buffers in flight, and assign a new generation
so the stale-callback grammar in `design/09` §4 still holds: the
generation number tickets invalidation, not thread identity. `scene`
cloning costs stay reserved for content edits.

- **Seam:** `app.mm` consumption block (camera branch distinguishes
  `camera_dirty` from document revision — feed the doc-09 diff a
  camera/content split), `supervisor.cpp` `start` vs the new narrow
  entry, `device.mm` gets a camera-buffer update path that skips
  re-`set_scene` re-allocation.
- **Pattern:** `SRC-GHIDRA-DECOMP` narrow typed invalidation
  (`architecture.cc:335-341`, `funcdata.cc:84-112`) — camera pose is
  locked input; accumulation is derived state.
- **Spectral/Host:** device-resident geometry + film, camera nav resets
  sampling only (doc-06 distillation; Host's partial-vs-full preview
  split — `SRC-GHIDRA-12.2/examine/host_live_rework/notes/
  host_live_preview_progressive_analysis.md`, note name split across
  lines only here). Closes `design/09` §7 "no camera-monitor split"
  and "GPU resource reuse".

**Landed slice (LV1a, 2026-11-02).** The narrow invalidation is in:

- `core::Scene::content_hash()` folds everything the path tracer reads except
  the camera (sun, instances, materials, shader graphs, mesh identity,
  subdivision, cage revision) — viewport-only display fields are excluded.
- `PathTracer::set_preview_camera()` compares that hash against the engine
  scene's cached hash. On a match it reuses `engine_scene`, forwards the view
  camera through `SupervisorConfig::camera_override`, and calls the new
  `RenderSupervisor::start_camera()`, which replaces the config but reuses the
  previous **scene clone**. On a mismatch it falls back to the content path;
  if `start_camera()` has no retained clone it falls back to a normal start and
  relabels the restart `content`, so the verdict never overstates reuse. The
  cache key also folds the bridged kernel options (spp, max depth, exposure,
  denoise), since those are embedded in the engine scene.
- `PathTraceStatus::restart_scope` (`"camera" | "content" | "full" | "none"`)
  and `scene_reused` make the path observable in `status`, not implied.
- `app.mm`'s camera branch calls `set_preview_camera()`; settle/refine still
  call `set_scene()`.

Gates: `scene_smoke` pins that a camera move does not change the content hash
while sun/material edits do; `pathtracer_smoke` pins that a camera restart
reports `camera` + `scene_reused`, publishes *different pixels* for the moved
camera (proving the override reaches the transport), and that a content edit or
a kernel-settings change reports `content` without reuse. Measured on the
default scene with
`TETO_TRACE=1`: the bridge step drops from 0.25–0.32 ms to 0.000 ms per camera
restart; the saving scales with scene size.

**Landed slice (LV1b, 2026-11-02).** The remaining LV1 costs are gone:

- `RenderSupervisor` owns one persistent worker thread with a job mailbox.
  `begin()` cancels the active control and posts the newest job; the worker
  finishes the cancelled generation at its next checkpoint and picks up the
  next one. Only `stop()` joins, so a camera restart no longer spawns a thread.
- `SupervisorConfig`/`RenderOptions` carry `plan_key` + `retain_plan`.
  `PathTracer` builds the key from the content hash, bridged kernel options,
  resolution, base dir, AOV mask, and caustic settings; the camera is excluded.
- `device.mm` retains one `GpuSceneState` under `plan_key`: the translated
  `EnginePlan`, every flattened content buffer, the acceleration structure,
  image textures, accum/film, adaptive state, AOV buffers, and caustic map
  buffers. A matching camera restart rebinds them, applies the transient
  camera through `camera_view_plan()`, resets accum/film/adaptive/AOV state and
  the caustic deposit counter, and skips `build_engine_plan` plus buffer
  allocation. A key or shape mismatch rebuilds instead of binding mismatched
  storage.
- `RenderStats::plan_reused`/`engine_build_ms` and
  `PathTraceStatus::plan_reused` make reuse observable. `gpu_parity`,
  `supervisor_smoke`, and `pathtracer_smoke` gate the path.

Still open from LV1: the accumulator still starts at zero on every camera
restart; LV2 adds retained-film continuation.

### LV2 — Retained film + ladder continuation (don't discard the preview)

On settle (200 ms debounce, no `camera_dirty`), continue instead of
restart: keep the accumulated preview film and, for same-resolution
continuation, feed the next batch a new chunk at
`sample_offset = completed_samples`. Keep the kernel's sequential
per-sample RNG streams so each chunk is statistically independent (the
same property `design/53` proves for its `live_spp` chunks) — no fork
code needed; this is a teto-kernel capability already landed, currently
dormant. Where preview and final differ in resolution, decide the policy
up front (or run live preview at `preview_scale: 1` so continuation is
pixel-aligned); do not silently reuse counters across resolutions (see
§6, open question). `set_preview` keeps its meaning as a budget setter,
not a restart trigger; the bookkeeping that must adapt is
`start_render(bool preview)`'s unconditional pending-frame clear, which
must not fire when the film is being continued.

- **Seam:** `pathtracer.mm` `start_render` (distinguish "re-target" from
  "re-target with retained film"), supervisor config gets
  `sample_offset` plumbing, `device.mm` batch loop unchanged (the
  incremental machinery exists: `progressive`, `per_pass`, adaptive
  counts, `all_converged`).
- **Pattern:** the trial/consensus idiom — sweeps accumulate verdicts
  against one evolving artifact, then commit once
  (`fspec.cc:5518-5586`, `coreaction.cc:1821-1865`).
- **Spectral/Host:** film work/discard protocol (doc-06 distillation;
  `reference-renderer-api-surface.md` film/work/wipe contract,
  `SRC-GHIDRA-12.2/examine/host_live_rework/notes/`); Host preview's
  refine-on-idle-with-denoise.

### LV3 — Convergence-gated refinement with a global plateau flag

Compute a frame-delta convergence metric on a fixed cadence — the BL6
session's measured form (`design/53` L3):
    convergence_pct = 100 · Σ|film_new − film_old| / Σ|film_new|
reported per chunk, plus a session-level stop rule: stop when
`convergence_pct ≤ target` **and** `completed_samples ≥ the low-sample
floor`, never below the floor. On repeated non-improving chunks (the
Ghidra idiom is 7) flip a single *don't escalate* flag that every
expensive downstream channel (refine-to-full-spp, the mid-render denoise
schedule, photon-splat refresh) consults and degrades gracefully — a
held escalations reports "held: plateau" in status instead of erroring.

- **Seam:** `supervisor.cpp` publish boundary (metric computed from the
  resolved film already produced per publish), new `status` body fields
  (§5), the internal "escalate decisions" site (refine path, denoiser
  child path in `design/37`).
- **Pattern:** plateau counter — global flag consumed by all
  downstream expensive passes (`coreaction.cc:5747-5770` "type
  propagation algorithm not settling"); cheap-then-escalate widener
  (`heritage.cc:870-894`).
- **Spectral/Host:** adaptive variance gate + viewport progress stats
  (doc-06 distillation). Teto already has per-pixel variance adaptive
  (`design/08`); this is the *session-level* gate above it.

### LV4 — Time budgets that truncate with a verdict, not abort

During interactive navigation, cap preview work by wall clock per publish
(the OSOT-style budget the doc-06 summary names). On budget end: publish
the partial frame with a marker (`budget_truncated: true`), which the
MCP surface reports verbatim; no error state, no lost frame. Give the
MCP/profile layers the fatal-vs-truncate choice the way
`options.cc:763-812` does — default truncate for a live pass, fatal for
a golden/batch render.

- **Seam:** `supervisor.cpp` + `device.mm` checkpoint loop (budget check
  beside the existing cancel/pause checkpoints), status body (§5).
- **Pattern:** budget → truncate with recorded warning, never exception
  (`flow.cc:385-407`); truncation as option (`options.cc:763-812`).
- **Spectral/Host:** on-screen-time render scheduling (doc-06
  distillation; named "OSOT" cadence in the 2026-10-27 shell notes).

### LV5 — Post-only fast path (no restart for display knobs)

Exposure, display transform (`sRGB`/`ACES`/`Linear`), dither, and
denoise-blend (`denoise_strength`) changes re-run the post stack over the
retained linear frame and publish; no transport restart. The precondition
is a *retained linear film* — which LV2's film retention already produces
for camera-only(edit) restarts; the post-only path extends it to knob
turns. The classifying diff needs one bit: transport input vs post input
(the fingerprint change class the restart-reason already renders in the
title bar, `design/09` §5).

- **Seam:** supervisor keeps the last resolved linear film at final
  resolution; the diff split lives at `design/09`'s fingerprint level
  (fold post channels separately or tag them in the item fold);
  `apply_post` becomes callable on the retained film on the main thread
  path (or hands to the worker as a micro-generation).
- **Pattern:** print-vs-transform separation — the "read view" renders
  current state independently of how far the analysis has gotten
  (`printlanguage.cc`, `ifacedecomp.cc:921-933`).
- **Spectral/Host:** imager/post operations apply to the live buffer
  without re-render (Spectral realtime imagers; Host preview tone options).
  Closes `design/09` §7 first gap ("Coarse restart").

### LV6 — Control-socket verbs: reset scopes, wait semantics, two streams

- `reset { scope: film | work | wipe }` — explicit invalidation grammar
  modeled on the `SRC-GHIDRA-12.2` digest of the film/work/wipe contract
  (`reference-renderer-api-surface.md`): film = publish retained film, work =
  discard work-in-progress accumulation but keep committed film, wipe =
  full discard (what `refine` already implies). One opinionated lever
  beats fragile implicit tracking when the automation layer knows what
  changed — the same trade Ghidra accepted for `FlushNative` instead of
  perfect fine-grained tracking.
- **`wait` server-side with one-shot conditions.** A `wait` request
  installs a named condition — a predicate evaluated at the supervisor's
  existing checkpoints (for example: reply after the first publish where
  `preview` is `false` and `completed_samples` ≥ S) — and the server
  answers once; the condition then auto-clears (the `tmpbreak` analog).
  The current client-side 20 ms poll collapses into one request. The
  decompiler's suspend/resume model is saved-state + continue, not
  restart, and `wait` should resolve the same way: the worker keeps its
  position while the MCP caller is blocked.
- **Two output channels (the `optr`/`fileoptr` split).** Keep small
  interactive frames (status, convergence, generation/serial
  heartbeat) on the existing per-frame-response path; carry bulk
  transfers (image data retried at app resolution, capture frames) on
  a second logical channel the client opts into — e.g. a `capture`
  reply with a bulk payload versus a status-only reply with a
  `frame_serial` handle — so agents poll heartbeats cheaply and
  pull images only when they ask.
- **Per-stage stats (the `actionstats` analog).** Surface
  batch/publish cost counters (batches since start, publishes, map
  dispatch counts, convergence samples) in `status`, split host/GPU if
  cheap; singular per-generation counters (`action.cc:91-97`,
  `ifacedecomp.cc:3279-3303`).
- **Seam:** `src/app/control_server.cpp` (one JSON per newline is kept),
  `tools/teto_mcp.py` (verbs + wait), `app.mm` dispatch table.

### LV7 — Profile grammar as filtered pipelines (Draft/Extended/Final)

Define the Draft profile exactly as BL6 defined it, ported
engine-agnostically (`design/53` L3: bounce cap 2, adaptive-strength
bump, caustics disabled — BL6 implemented it for the fork's engines; the
semantics translate because they touch only `RenderOptions`, which teto
already models). Express profiles as filtered derivations of one
pipeline (the Ghidra idiom: one universal action tree, clones pruned by
named group membership): the Draft derivation shortens the
`transport`/`post` retain boundary, lowers the adaptive floor, skips the
photon-splat refresh, and holds the denoiser off — so Final is "the same
pipeline with fewer stages shortened", not a parallel config. MCP
surface: `set_preview {quality: draft|extended|final}` over
`preview_samples/scale/max_dimension`.

- **Seam:** supervisor config + `app.mm` (`set_preview`), RenderOptions
  derivation site (`scene_bridge`/`engine_scene` build).
- **Pattern:** named-group pipeline derivation by membership
  (`coreaction.cc:5792-5830`, `action.cc:1145-1160`); within one
  profile, per-channel refinement budgets like the decompiler's
  per-model complexity caps (`jumptable.cc:1505-1547`).
- **Spectral/Host:** Spectral Live-vs-Final (PT vs PMC kernel profiles, denoise
  schedule), Host Preview-vs-Final — an established product shape here.

### LV8 — Suspend-and-interview for agent debugging

The pause gate (`RenderControl`, `design/09` §6) currently supports
pause/resume. Extend to *interview* semantics: pause at a named
checkpoint (before next batch, at publish N), query a small state dump
(scene revision, camera revision, accum sample count, AOV buffer fill,
kernel-specific counters — the `list actionstats` shape), then continue
the same worker from its saved position. `status` returns checkpoint
data only while paused; no frames flow while paused.

- **Seam:** `supervisor.cpp` pause/resume gate + a debug/inspect reply;
  `tools/teto_mcp.py` grows `pause`, `resume`, `inspect`.
- **Pattern:** suspend-and-interview REPL over an existing control
  channel, checked *inside* the iteration, not by polling externally
  (`interface.cc:44-120` `RemoteSocket`; `ifacedecomp.cc:3568-3615`
  nested REPL at a breakpoint).
- **Spectral/Host:** none directly — "pause the live render and inspect"
  is a debugger workflow, not an Spectral/Host behavior; this item
  inherits its value from Ghidra's own tooling shape and is the lowest
  priority of the set.

---

## 5. New status/verdict vocabulary (additive)

All additive JSON keys; `status` carries them beside the existing
`generation` / `frame_serial` / `completed_samples` heartbeat
(`pathtracer.h` doc blocks remain the contract):

| Field | Meaning |
|---|---|
| `convergence_pct` | measured frame-delta metric from LV3; changes per chunk |
| `stopped_converged` | true when LV3's stop rule fired this generation |
| `budget_truncated` | true when LV4's clock budget cut this publish short |
| `profile` | `draft | extended | final` active profile (LV7) |
| `retained_film` | true when this generation continues a committed film (LV2) |
| `scene_reused` | true when the supervisor reused the previous scene clone (LV1a; landed) |
| `plan_reused` | true when the backend reused the retained engine plan and GPU buffers (LV1b; landed) |
| `last_restart_scope` | `camera | work | wipe | post` — the invalidation class of the last restart, per spirit of `design/09`'s restart-reason title suffix |

The MCP `wait` conditions (LV6) read these fields server-side.

---

## 6. Open questions (kept honest)

1. **Resolution-bridge question (LV2).** Whether settle continuation
   re-targets at full resolution with the sample ladder re-seeded from
   scratch (clean, but discards preview accumulation), or whether live
   preview defaults to `preview_scale: 1` at low spp so continuation is
   pixel-aligned (cheap reuse, but costlier navigation at large
   viewports). Measure; do not assume — `design/53` kept chunks
   intra-resolution for a reason.
2. **Where post re-application runs.** `apply_post` on the main thread
   risks the hand-off bottleneck the OV6 "publish handoff" slot tracks
   (`TODO.md`, `design/34`); the micro-generation-via-worker option
   avoids it but pays a thread hop per knob turn. Decide after measuring
   the host-bound path.
3. **Fingerprint split vs fold tags.** LV5's transport/post split needs
   either two folds for one scene or per-item tagged folds. The doc-09
   author's position (one fold, safe direction) should be preserved
   unless the two-fold change is measured on a large scene.
4. **`maxrestart`-style escalation on discovery.** The decompiler budgets
   stage-restarts after an anomaly ("this generation needs a stronger
   interpretation"). The renderer analog is scarce; park until LV2/LV3 are
   landed and a real case (e.g. adaptive counts thrashing between tiles)
   justifies it.

## 7. Suggested order and gates

1. **LV1 + LV2 + LV5** (one supervisor refactor: narrow restart +
   retained film) — measure restart cost (worker join, engine rebuild,
   GPU alloc) before/after at 320×240 and 1920×1080 presets.
   **LV1a landed 2026-11-02** (content hash, bridge skip, scene-clone reuse,
   `restart_scope`/`scene_reused`, gates); **LV1b landed 2026-11-02**
   (persistent worker, retained plan/GPU buffers, `plan_reused`); LV2/LV5
   remain.
2. **LV6** (`reset` scopes + server-side wait) — unblocks agent-driven
   testing of everything after; cheap relative to 1.
3. **LV3 + LV4** (convergence gate + truncation budget) — verify on the
   existing `tests/live_smoke.cpp` shape (fold/diff, control gates) with
   new metric/stop-rule checks; keep the CPU oracle the reference.
4. **LV7 + LV8** (profile grammar, suspend/interview).
Existing suites to extend: `tests/live_smoke.cpp` (50 checks,
fingerprint/diff/control contract), `tests/supervisor_smoke.cpp`
(lifecycle), `gpu_parity` (cancel/pause between batches). New gates:
a restart-scope smoke testing that camera-dirty restarts proceed
*without* an engine rebuild (observable via supervisor counters), a
retained-film continuation test proving sample-stream independence at
`sample_offset`, and a post-only knob test proving a publish lands with
no new generation — all three assertable headless because
LV1/LV2/LV5 live under the supervisor, as the guards were arranged in
`design/09` §6 to allow.

---

## 8. What Ghidra does not teach

Two Spectral behaviors from the doc-06 distillation have no analog in the
Ghidra source and stay future scope: **mid-render denoiser scheduling**
(Spectral re-denoises while the transport keeps running; teto's denoiser is
a display toggle evaluated at publish boundaries, `design/37`) and
**interactive region rendering** (teto's canvas accepts no drawn crop
yet; the live pass has none). A third, **async tonemap display**, is
half-landed: teto's publish already decouples transport from display
cadence and keeps post on retained workspace (`design/23`), with GPU
post (OV6, `design/34`) still queued. These arrive as their own slices
with their own gates; they are named here only so the page's claim —
"source read by this read" — stays honest about what was and was not
borrowed.
