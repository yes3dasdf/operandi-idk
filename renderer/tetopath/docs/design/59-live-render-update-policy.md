# 59 - Live render v2: update categories, two channels, and retained film

**Status:** proposed 2026-11-02. **LM0 landed 2026-11-02** (measurement only:
`RenderStats`/`PathTraceStatus` live-update counters, the `live` status object,
and the `live_fixtures` baseline table; no policy or pixel change). **LM1 and
LM2 landed 2026-11-02**: the classifier runs on domain folds, and the safe fast
paths (post-only republish, output-only no-op, camera routing, mouse/settle
gating) are enabled with a named full fallback. **LM3 landed 2026-11-02**:
shading-only and light-only edits reuse the matching GPU domains; placement and
geometry still take the full path until LM5. **LM4 landed 2026-11-02, validated
2026-11-03**: retained-film continuation, the low/high floor, the publish-boundary
convergence stop, and the rate/age counters. **LM7a/LM7b landed 2026-11-03**: the
camera/document settle runs one preview-extent refinement at
`preview_high_samples` (continuing the retained camera preview through LM4) and
then the full-extent render, and the Draft/Extended/Final quality mapping is an
overlay on the authored settings (Draft caps bounces at 2 and disables the
caustic map; the final pass always uses the authored values). **LM4c landed
2026-11-03**: the convergence stop is a live-pass policy (the final always
reaches `spp`), it uses a sampled 95th-percentile 32 px tile delta instead of a
full-frame mean, and the low rung and target are exposed in the popup/control
surface. `renderPriority` remains LM7 work; the final render is the named
full-res transition. This page is
the **execution plan** for the live viewport after the Spectral/Host observational
round. It does not replace the landed contracts in `09`, `10`, and `23`; it
replaces the suggested ordering in `57` where the newer evidence changes the
dependency chain. `57` remains the mechanism catalog and records the landed
LV1a/LV1b slices.

**Companion documents**

| Document | Role here |
|---|---|
| `design/09-live-pass.md` | fingerprint, diff, restart/cancel contract |
| `design/10-supervisor.md` | worker lifecycle, pause/resume, result handoff |
| `design/23-progressive-publish.md` | wall-clock publish cadence and content gate |
| `design/34-overhaul-phase-plan.md` | OV6 publish-handoff measurement; this page feeds it |
| `design/56-shader-tree-live-map.md` | the Host/Spectral map, including the Blender-side queue |
| `design/57-live-render-improvements.md` | Ghidra-decompiler mechanism catalog; LV1a/LV1b landed |
| `the external observation archive (06-progressive-pipeline.md)` | film/work/token and region evidence |
| current code | `src/core/live.cpp`, `src/core/supervisor.cpp`, `src/gpu/device.mm`, `src/app/app.mm`, `src/render/pathtracer.mm` |

**Source data.** The requested path `examine/next` does not exist in the
workspace as of 2026-11-02. The live-render evidence used here is the supplied
`examine/host_live_rework` tree:

| ID | Path | Evidence kinds |
|---|---|---|
| `SRC-HOST-LIVE` | `<analysis-workspace>/ghidra_12.2_PUBLIC/examine/host_live_rework` | Host 17.1 host preview notes, targeted decompilations, string/xref CSVs |
| `SRC-SPECTRAL-LIVE` | same tree, `notes/spectral-live-render-connection.md`, `notes/core_program_map.md`, `csv_spectral/` | Spectral-for-Host `.lx` plugin and `the reference renderer library` structure |
| `SRC-TETO` | this repository | current contracts and implementation |

No vendor binary content, decompiled body, or carved source enters this page.
Addresses below are structural evidence pointers, in the same form already used
by `the external observation archive (06)` and `the external observation archive (09)`.

---

## 1. What the observational data adds

The new evidence is not a list of knobs. It is a **shape for deciding what to
invalidate**, and it splits that decision into two independent questions:

1. **What changed?** Host names update categories and tries a partial preview
   update before falling back to a full rebuild.
2. **Which channel carries it?** Spectral-for-Host separates geometry deltas from
   every other scene update. Materials, lights, cameras, kernel, and post do
   not ride the geometry channel; they come through scene listeners and idle
   evaluation.

That second point is the important one for tetopath. A renderer that owns its
own scene does not need Host's IPC, but it does need the same *consequence* of
the split: **geometry residency and film residency are different lifetimes**.
A material edit must not force a BVH rebuild; a camera move must not force a
scene bridge; a post edit must not restart transport at all.

The rest of this page turns that into a phased plan.

---

## 2. Evidence table

Confidence is about the observation, not about whether the behavior is good.

| # | Observation | Evidence | Confidence | Consequence for tetopath |
|---|---|---|---|---|
| E1 | Preview updates are classified as Geometry, Tableau, Shading, Camera, Navigation, Light, Post Buffer, and Force. | `SRC-HOST-LIVE/notes/host_live_preview_progressive_analysis.md` lines 39-45; CSV rows 13-15 (`0x1016c6a5f`); CSV row 38 for `iview.mouseUpdate` | high for the names; medium for exact eligibility | Adopt a typed update bitmask; do not infer the unnamed sides of Host's bitfield |
| E2 | The preview attempts a "partial update" and preserves preview state; on rejection it tears down and rebuilds. | Same note lines 39, 68-72; CSV rows 26-28 (`FUN_100a2dd38`, `0x100a02f28`) | high for the branch; medium for the exact conditions | Every partial path needs an explicit full-update fallback and a visible reason |
| E3 | Full-update reasons include geometry change, resolution change, switching full-res mode, loading a progressive render, and failed incremental update. | Same note line 45; CSV row 14 (`0x1016c81b6..0x1016c8259`) | high for the reason strings | Start conservative: geometry and resolution always full; full-res switch is its own reason |
| E4 | Progressive state is reset separately from preview context creation; `AVPResetProgressive`, `AVPRenderingStart/Stop`, and `SetProgressiveCount` are named. | Same note lines 19-25, 78; CSV rows 4-11 | high for symbols; medium for trigger semantics | Keep "context" and "sample ladder" as separate state, not one `generation` |
| E5 | Preview tracks average samples, non-mouse-update samples, maximum samples, samples/sec, and convergence. | Same note lines 35-37; CSV rows 20-22 (`0x1016c6b45..`) | high for the metrics; unknown stop formula | Add these counters; do not copy an unknown numeric stop rule |
| E6 | `lowSamples`, `highSamples`, `convergence`, `convergenceSlider`, `quality`, `finalQuality`, and `rayGL-quality` (`draft`/`extended`) are real preferences. | Same note lines 35, 43, 88; CSV rows 17-18, 25, 36-37 | high for names; numeric mapping unresolved | A low/high ladder with a convergence stop is evidence-backed; the numbers are ours to set and measure |
| E7 | `mouseUpdate` gates whether pointer/navigation motion triggers preview updates. No cursor-centered refinement or hover-to-refine was found. | Same note lines 47-53; CSV rows 38-42 | high for the toggle; medium for event naming | Add a mouse/update policy, not a magic cursor region |
| E8 | Spectral-for-Host uses `ILxRenderCache`/`GeoCacheSurface` for geometry deltas and `SceneListener` + `IdleVisitor::vis_Evaluate` for materials, lights, cameras, kernel, and post. | `SRC-SPECTRAL-LIVE/notes/spectral-live-render-connection.md` lines 193-245 and Sessions 4-5 (ordered idle pump); `core_program_map.md` lines 30-50, 92-106 | high for the two-channel structure and its ordering | Model two dirty domains in our own scene: geometry payload vs scene-graph evaluation |
| E9 | `rli_GeoCacheSurfaceShaderUpdate` is a no-op; materials are resolved by name/tag via `GetMaterialIndex`, not streamed through the geometry channel. | Same note lines 73-77, 162-181 | high | Shading edits must not invalidate geometry; geometry updates must not rebuild material graphs |
| E10 | Geometry updates are additive/delta (add/remove/geo update/xform update), reconciled against retained pins at `UpdateEnd`; transforms use a placement-node refresh. | Same note lines 55-103, 124-141 | high for the buckets; medium for per-kind identity | Separate topology/vertex edits from placement-only transforms |
| E11 | Spectral film work is named, re-assigned without wiping, and results carry a wipe count, work ID, and blend key; stale results are discarded at delivery. | `the external observation archive (06)` §2.1; `design/56` C.1; `SRC-SPECTRAL-LIVE/notes/reference-renderer-api-surface.md` lines 82-110 | high for the strings; medium for caller flow | Split wipe/work/blend semantics; prefer delivery-side discard over eager cancellation where safe |
| E12 | Viewport refresh is a wall-clock interval; render priority is a High/Medium/Low enum, defaulting low on the API side. | `the external observation archive (06)` §2.3; `design/56` C.4; `SRC-SPECTRAL-LIVE/notes/reference-renderer-api-surface.md` lines 48-75 | high for the enum and strings | Expose cadence and priority; keep the landed intervals (12 ms preview; 30 ms full in the tetopath shell, 40 ms full in the root app) |
| E13 | A finished live render parks in a paused state; continue keeps the film; restart wipes it. | `the external observation archive (06)` §1.5 and §2.4 | high for the contract shape | Retained-film continuation is a first-class operation, not a bug |
| E14 | Region rendering is feathered and has a separable sample budget; mid-render denoise is disabled during interactive-region work. | `the external observation archive (06)` §2.2; `design/56` C.1 | high for the features; no teto region implementation | Keep region as a later phase with its own gate |

### 2.1 What the evidence does *not* establish

- The exact Host update bits that qualify for a partial update. The note names
  the decision but leaves some bitfields unresolved. We must not copy
  `0x21800`, `0x10`, or any other observed mask as if it were a spec.
- Numeric values for `lowSamples`, `highSamples`, or the convergence slider.
  The names are real; the numbers are not recovered.
- That camera navigation preserves or wipes progressive samples in Host. The
  notes establish a counter reset trigger, not which event maps to it. Our
  policy is a design decision, stated below.
- That any shading edit can be applied without a full material-graph rebuild.
  Spectral's channel split proves the *channel* is separate, not that our
  material translation is incrementally updatable.
- A cursor-centered refinement region. The evidence explicitly says it was not
  found.

---

## 3. Current behavior and the gap

| Area | Current teto behavior | Gap against E1-E14 |
|---|---|---|
| Change classification | `tetopath::LiveDiff` reports item add/remove/modify, links, outputs, order; `teto::Scene::content_hash` folds all non-camera content. No category. | Cannot distinguish shading from geometry, post from kernel, or transform from topology. E1 |
| Camera | Root app has `camera_dirty` and a 30 Hz restart debounce (`kLivePreviewInterval`), `set_preview_camera`, `start_camera`, `plan_reused` (LV1a/LV1b). | Good base; the legacy tetopath shell still calls a full `start`. No mouse-update policy. E7 |
| Plan residency | `RenderOptions::plan_key` is one whole-content key; a camera match reuses everything. | A shading edit with unchanged geometry still rebuilds the whole plan. E8-E10 |
| Film residency | Every `start_render` clears the frame, resets `completed_samples`, and starts at sample 0. `sample_offset` exists in `RenderOptions` but is not wired through `SupervisorConfig`. | No continuation, no low/high ladder, no parked film. E5, E6, E13 |
| Post | Exposure/display/denoise are folded into the plan key or scene bridge; they restart transport. | A display change re-renders transport. E1, E5 |
| Geometry | `build_engine_plan` builds the whole scene; retained GPU state is all-or-nothing. | No geometry-vs-shading split, no transform-only placement update. E8-E10 |
| Staleness | One `generation` plus a UI `display_token`; every edit cancels the active worker. | No work ID or blend key; no delivery-side discard. E11 |
| Cadence/priority | `PathTracer` hardcodes `publish_interval_ms = 12` for preview and 40 for full (`src/render/pathtracer.mm`); the app restart debounce is 1/30 s. No priority setting. | No user interval or priority enum. E12 |
| Region | None. | Deferred, but the publish seam is ready. E14 |

The largest conceptual bug is not any one row. It is that **one invalidation
token currently answers two different questions**: "is the plan still valid?"
and "is the accumulated film still valid?" They must separate before retained
film or partial geometry can be safe.

---

## 4. Design

### 4.1 Two residency axes

Every live update gets two independent verdicts:

```text
PlanScope:  none | camera | placement | shading | lights | geometry | resolution | full
FilmScope:  keep | reset | continue
```

- **Plan** is the translated scene, buffers, acceleration structure, image
  textures, material graph, and light table. It can be partially retained.
- **Film** is the accumulated radiance and adaptive state. It can be kept only
  when the transport inputs are unchanged and the camera is unchanged, or
  *continued* when only the sample budget increased (`sample_offset`).
- **Publish** is the display transform. It can run over a retained linear film
  with no new generation.

This yields the policy the products imply:

| Update category | Plan effect | Film effect | Publish / generation |
|---|---|---|---|
| Post buffer / display / denoise blend | none | keep | re-apply post; new frame serial, no transport generation |
| Navigation (transient camera only) | camera rebind | reset | new generation; plan reused |
| Camera item | camera rebind | reset | new generation; plan reused |
| Transform / placement only | placement update | reset | new generation; geometry and AS retained |
| Shading / material / texture | shading graph rebuild | reset | new generation; geometry retained |
| Light | light buffer + CDF rebuild | reset | new generation; geometry and shading retained |
| Geometry / topology / displacement | geometry + AS rebuild | reset | new generation; material library retained where possible |
| Kernel setting that changes transport | affected plan domain | reset | new generation |
| Non-restarting kernel pin (exposure, display, clamp-only if measured) | none or uniform update | keep | post-only or uniform-only publish |
| Outputs / pass file list | none | keep | no render restart |
| Resolution / full-res switch | full rebuild | reset | full update with its own reason |
| Unknown / forced | full | reset | full update; never guess a partial path |

Two rules are non-negotiable:

1. **Unknown is full.** A classification failure, a new item type, a broken
   dependency, or a failed partial upload falls back to the full path with a
   reason in `status`.
2. **Geometry and resolution always full at first.** Host's own reason list puts
   them on the full path. A later phase may add a geometry delta path, but only
   with a pixel-parity gate against a full rebuild.

### 4.2 `LiveUpdate` contract

Extend the pure classification layer, not the render worker:

```cpp
enum class LiveBit : uint32_t {
  kNone = 0,
  kGeometry = 1u << 0,    // topology, vertices, cage, displacement
  kPlacement = 1u << 1,   // object transform only
  kShading = 1u << 2,     // materials, shader graph, textures
  kCamera = 1u << 3,      // document camera
  kNavigation = 1u << 4,  // transient view camera
  kLight = 1u << 5,       // sun, lamps, environment
  kPost = 1u << 6,        // display transform, exposure, denoise blend
  kSettings = 1u << 7,    // kernel settings / non-restarting pins
  kOutput = 1u << 8,      // output files/passes; no image effect
  kResolution = 1u << 9,  // width/height/full-res switch
  kForce = 1u << 10,      // explicit full rebuild
};

struct LiveDecision {
  LiveBit bits = LiveBit::kNone;
  PlanScope plan = PlanScope::kNone;
  FilmScope film = FilmScope::kKeep;
  const char* full_reason = nullptr;  // non-null when plan == kFull
  bool partial_eligible = false;      // conservative until a phase proves it
};

LiveDecision classify_live_update(const SceneFingerprint& before,
                                  const SceneFingerprint& after,
                                  const LiveOptions& options);
```

The classifier is deterministic, allocation-light, and headless-testable. It
does **not** know Metal, the supervisor, or the app. `LiveDiff` keeps its current
fields for compatibility; `bits` and `decision` are additive.

For the root `teto::Scene` adapter, `content_hash()` grows a domain split:

```cpp
struct ContentHashes {
  std::uint64_t geometry;   // mesh identity, cage revision, subdivision, displacement
  std::uint64_t placement;  // instance transform, visibility
  std::uint64_t shading;    // materials, shader graph, texture references
  std::uint64_t lights;     // sun, light instances/environment
  std::uint64_t settings;   // kernel options embedded in the engine scene
};
```

The combined hash stays the reuse key for the current LV1 camera path. The
domain hashes become the new plan-scope keys; they are not a second source of
truth. Channels that name an external document (currently
`materialxDocument`) fold the document's contents rather than its locator, so
two live exports of the same material graph in different directories produce
the same shading fold; an unreadable document falls back to the path.

### 4.3 Supervisor and backend contract

Additive fields, all defaulting to today's behavior:

```cpp
// SupervisorConfig
uint64_t sample_offset = 0;          // continue a retained film
uint64_t wipe_count = 0;             // scene mutation counter
uint64_t work_id = 0;                // this engagement
uint64_t blend_key = 0;              // display ordering
LiveBit update_bits = LiveBit::kNone;
PlanScope plan_scope = PlanScope::kFull;
FilmScope film_scope = FilmScope::kReset;
std::string full_update_reason;      // empty on a full first start
int preview_low_samples = 1;         // live floor
int preview_high_samples = 64;       // settle ceiling
double convergence_target = 0.0;     // 0 = disabled
```

`RenderSupervisor` gets one narrow entry in addition to `start`/`start_camera`:

```cpp
unsigned update(const Scene& scene, const SupervisorConfig& config,
                const LiveDecision& decision);
```

The worker mailbox carries the decision, not just a new scene. `start_camera`
remains as the camera-only shorthand.

The backend retains plan domains independently:

```text
GpuSceneState
  geometry_key     -> mesh buffers + acceleration structure
  placement_key    -> instance matrices
  shading_key      -> material/texture buffers and graph
  light_key        -> light records + CDF
  camera_key       -> camera uniform only
  resolution       -> extent, film, AOV, adaptive buffers
```

A domain whose key matches is rebound, not rebuilt. A domain whose key differs
is rebuilt only for that domain; if the rebuild cannot be proven equivalent, the
whole plan is rebuilt and `plan_scope = full` is reported. The film buffer is
reset or kept by `film_scope`, independently.

`RenderStats` and `PathTraceStatus` gain the observable fields:

| Field | Meaning |
|---|---|
| `plan_scope` | `none/camera/placement/shading/lights/geometry/resolution/full` |
| `film_scope` | `keep/reset/continue` |
| `film_reused` | true when the previous accumulation survived |
| `film_age_ms` | wall age of the retained film |
| `geometry_rebuild_ms` | geometry/AS rebuild only |
| `shading_rebuild_ms` | material/texture rebuild only |
| `light_rebuild_ms` | light/CDF rebuild only |
| `full_update_reason` | why the partial path was rejected |
| `samples_per_sec` | measured transport rate |
| `avg_samples`, `max_samples` | progressive counters |
| `non_mouse_samples` | refinement outside pointer motion (E5) |
| `convergence_pct` | session-level frame delta, not per-pixel variance |
| `mouse_updates` | count of pointer-triggered restarts in this generation |

No existing field changes meaning. `plan_reused` stays as the compatibility
summary; `plan_scope` says *which* parts were reused.

### 4.4 Film continuation and the low/high ladder

The transport already has the necessary sample-stream property:
`RenderOptions::sample_offset` seeds a disjoint sample range, and offset 0 is
bit-identical to today. Wire it through `SupervisorConfig` and use it only on a
`FilmScope::continue`:

1. On a live preview, run the low floor (`preview_low_samples`, default 1).
2. When the pointer settles, do not wipe. If the camera is unchanged and only
   the budget increased, continue at `sample_offset = completed_samples` toward
   `preview_high_samples`.
3. Stop early when `convergence_pct <= target` **and** the low floor is met.
4. On a camera, shading, light, or geometry change, reset the film. The plan may
   still be retained.
5. On a post-only change, keep the film and re-run only the display stack.
6. A "Final Render" is a new engagement with its own work ID; it may continue
   from the live film only when resolution, camera, and transport inputs match.

The low/high names come from Host (E6); the numbers and the convergence formula
are our own, measured design. Start with the existing 1/64 shape and the
frame-delta metric already proposed in `57` LV3, then tune. Do not claim the
reference's values.

### 4.5 Two-channel update, translated to an owned scene

Tetopath owns the document, so it should not build a Host-style IPC. The
portable equivalent is **two dirty domains evaluated in one worker**:

```text
geometry domain: mesh identity, cage revision, subdivision/displacement,
                 flattened triangles, BVH/AS, placement matrices
scene-graph domain: materials, shader links, textures, lights, camera/environment,
                    kernel settings, post settings
```

An edit enters through the existing fingerprint. The classifier decides which
domain changed. The supervisor hands the backend a decision; the backend
re-evaluates only that domain's inputs. This reproduces the observed consequence
without copying the observed transport.

A geometry delta is **not** in the first phase. The first partial path is
**shading-only with retained geometry**, which directly follows E8-E10 and is
much cheaper to prove: the triangle/AS identity is unchanged, so a pixel test
can compare against a full rebuild exactly. Placement-only is second. True
topology-delta streaming is later and may never be needed if retained plan plus
whole-geometry rebuild is already within the frame budget.

### 4.6 Staleness tokens

Adopt the three roles from E11 behind the existing API:

| Token | Meaning | Current analog |
|---|---|---|
| `wipe_count` | increments on any content change that makes old film stale | `Scene::revision()` / content hash |
| `work_id` | identifies one live engagement (navigation, settle, final) | `generation` |
| `blend_key` | orders publishes when work is re-assigned | `frame_serial` |

Keep `generation` as the compatibility alias for `wipe_count` during the
transition, and keep `display_token` as the UI's final guard. The new rule:
**a stale result is dropped at delivery unless it is unsafe to let it finish.**
Eager cancellation remains for resolution/full rebuild and for worker shutdown.
This avoids paying a join on every knob turn and matches the product behavior.

**Landed 2026-11-03 (display/token half).** The three roles are live in
`SupervisorConfig`, `SupervisorStatus`, and `RenderStats`:

- `begin` resolves the triple once per job. A caller-supplied value wins;
  otherwise `wipe_count`/`work_id` default to the generation and `blend_key`
  to a monotonic supervisor serial. The job carries its own copy, so the
  result reports the tokens of the work that produced it, not whatever is
  committed when it finishes.
- `RenderSupervisor::deliver_display` is the single publish gate for both the
  transport path and `republish_post`. It compares the result's triple against
  the committed status with `live_result_is_stale` and names the reason:
  `"wipe count outdated"`, `"work id outdated"`, `"blend key outdated"`. A drop
  increments `stale_dropped`, sets `stale_reason`, and never reaches the frame
  callback. `republish_post` runs the same check before any display work.
- `RenderRegion` (top-left origin; `width`/`height <= 0` means full extent;
  `feather` is a fraction of the short edge clamped to `[0, 0.5]`) is applied
  **at publish time** over the full transport frame. A full or covering rect
  publishes full; the first sub-rect request after a full frame also publishes
  full and seeds the retained display, so the next region can blend. The
  status/stats report `region_scope` (`"full"`/`"blend"`) and the normalized
  rect.
- `stop()` clears the retained display copy with the retained film.

Transport-side subrect rendering (a region-scoped `Frame` offset/size over the
device film) is the deferred half: it needs the `Frame` 432-byte layout,
`FilmFrame`, `kernels.metal`, `device.mm`, `shader_contract.h`, and
`src/gpu/entries.json` to move together. Until then the kernel always renders
the full frame; only the display update is limited. See LM8.

### 4.7 Interaction policy

Add the named policy surface, not just the internal flags:

- `autoUpdate`: live pass on/off (already `live`).
- `mouseUpdate`: whether navigation motion may start live restarts. Off means
  the viewport still moves, but the path tracer waits for settle.
- `refreshIntervalMs`: user cadence, default 30 ms; preview may use the current
  12 ms publish interval. Keep restart debounce and publish interval as separate
  knobs; they are conflated today (`app.mm` 1/30 s vs `pathtracer.mm` 12/40 ms).
- `renderPriority`: 0 high / 1 medium / 2 low, default low (E12). The default
  must not change published pixels; it only orders GPU work.
- `quality`: `draft | extended | final`, mapped to the existing preview budget
  and the low/high ladder. `extended` is the default live mode; `draft` shortens
  bounces and disables caustics; `final` is the normal render.
- `fullRes`: a named mode switch that forces a full update (E3), not a silent
  resolution change.

No cursor-centered sampling. E7 explicitly did not find one, and adding one
would be speculation.

---

## 5. Phases

Each phase is independently shippable. A phase that changes pixels needs its own
baseline and a visible reason; a phase that only changes scheduling must prove
pixel identity at the same sample budget.

### LM0 - Baseline, counters, and fixtures

**Goal:** make the current live path measurable before changing its policy.

- Add the status counters in §4.3 with zero/disabled defaults.
- Add deterministic fixtures for seven edits: camera, placement, shading,
  geometry, light, post, resolution. Each fixture records `plan_scope`,
  `film_scope`, rebuild ms, publish count, and a frame hash at fixed spp.
- Record the current wall time, bridge ms, plan build ms, publish ms, and
  GPU wait for 320x240 and 640x360.

**Gate:** no pixel change; the fixture table is reproducible; every counter is
visible in `status` or `TETO_TRACE`.

**Evidence:** E5; `23` P0 already established the publish counters.

**Landed (2026-11-02).** The counters are additive fields on
`tetopath::RenderStats` and `teto::render::PathTraceStatus`; `status` carries
them under a nested `live` object, and `TETOPATH_PUBLISH_STATS=1` appends
`plan=`, `film=`, `avg-samples=`, and `samples/sec` to the existing trace line.
The supervisor fills them at the end of each generation; the camera job flag is
carried with the job so a superseded generation cannot borrow the next job's
scope.

No transport, plan, post, or bridge code changed. The camera row is the only
one that reports `camera` and `scene_reused`; the CPU oracle cannot retain a
plan, so it reports `plan_reused=0` (Metal reports 1, asserted by
`pathtracer_smoke`). The unowned counters stay at their disabled defaults by
design: `update_bits=0`, `film_reused=false`, all domain rebuild times 0, no
`full_update_reason`.

`live_fixtures` (CPU, 4 spp, one observed run; hashes and scopes are the
asserted values, timings are one sample):

| Fixture | plan | film | reuse (plan/scene/film) | bridge | generation | publish | pub | avg | frame hash |
|---|---|---|---|---|---|---|---|---|---|
| baseline | full | reset | 0/0/0 | 0.091 ms | 16.07 ms | 0.246 ms | 1 | 4.00 | `5eaafed325d97cf3` (48x36) |
| camera | camera | reset | 0/1/0 | 0 ms | 15.36 ms | 0.237 ms | 1 | 4.00 | `8501e37ea8d4ac08` (48x36) |
| placement | full | reset | 0/0/0 | 0.041 ms | 15.54 ms | 0.243 ms | 1 | 4.00 | `4ee19f2ac5e1d257` (48x36) |
| shading | full | reset | 0/0/0 | 0.035 ms | 15.73 ms | 0.236 ms | 1 | 4.00 | `8eea9294a6ea3cc4` (48x36) |
| geometry | full | reset | 0/0/0 | 0.038 ms | 16.03 ms | 0.233 ms | 1 | 4.00 | `7c7a02a890dd41be` (48x36) |
| light | full | reset | 0/0/0 | 0.040 ms | 15.36 ms | 0.235 ms | 1 | 4.00 | `c339fa76480d89cf` (48x36) |
| post | full | reset | 0/0/0 | 0.037 ms | 15.61 ms | 0.232 ms | 1 | 4.00 | `6a0f7b17c302246c` (48x36) |
| resolution | full | reset | 0/0/0 | 0.038 ms | 27.87 ms | 0.422 ms | 1 | 4.00 | `668df24e61f66f49` (64x48) |

This table is today's policy, including its gaps: placement, shading, light,
and post all rebuild the whole plan and reset the film; resolution is the only
row whose cost is visibly different (extent change). LM2-LM5 must change the
scope columns deliberately and reproduce the same pixels at the same sample
budget.

Metal timing rows for the plan's 320x240/640x360 request come from
`supervisor_smoke --bench`, which now prints the same `plan`/`film`/`avg`/rate
fields next to the OV6 publish split. One run at the 12 ms preview cadence
(64 spp, demo material scene):

| Size | wall | publishes | GPU wait | publish | post | film copy | plan build | samples/sec |
|---|---|---|---|---|---|---|---|---|
| 320x240 | 0.042 s | 3 | 0.010 s | 0.025 s | 0.023 s | 0.0008 s | 0.061 ms | 128 M |
| 640x360 | 0.119 s | 3 | 0.027 s | 0.073 s | 0.069 s | 0.0024 s | 0.066 ms | 136 M |

The post stack dominates publish time at both sizes; that is the OV6 handoff
question, not a live-update win, and LM0 does not change it.

**2026-11-03 re-run, same command and scene.** The 640x360 row above does not
reproduce on the current tree (it was recorded at LM0, before LM3/LM4 changed
the device path). At the 12 ms cadence the current binary reports:

| Size | wall | publishes | GPU wait | publish | post | film copy | plan build | samples/sec |
|---|---|---|---|---|---|---|---|---|
| 640x360 | 0.031 s | 3 | 0.019 s | 0.011 s | 0.011 s | 0.0002 s | 0.007 ms | 486 M |
| 1920x1080 | 0.270 s | 3 | 0.157 s | 0.102 s | 0.102 s | 0.0030 s | 0.013 ms | 500 M |

Post is still almost all of `publish`, but at preview extent the transport is
now the larger share of the frame; at 1080p the 12 ms split is 157 ms
transport vs 102 ms post over 3 publishes, so transport is larger there too.
OV6 is a publish-cadence question, not the first live lever, and the
"publish-bound" reading of the original 640x360 row no longer holds. Any OV6
decision must state which size it is optimizing.

**OV6/R1 landed 2026-11-03 at the 1920x1080 target.** The supervisor now hands
the resolved film snapshot to the shell when the display tail is exactly the
`KernelSettings` block and the region is full-frame; `display_film` encodes
exposure/display/dither/quantize in the shell command buffer
(`design/34` §4.0h, `design/23` §3.5). Re-running the same bench with the GPU
tail installed (host rows are the table immediately above):

| Size | Tail | Wall | Wait | Publish | Post | Film copy | GPU frames |
|---|---|---:|---:|---:|---:|---:|---:|
| 640x360 | GPU | 0.0338 s | 0.0224-0.0226 s | ~0 | ~0 | 0.0024 s | 3 |
| 1920x1080 | GPU | 0.285-0.289 s | 0.183-0.184 s | ~0 | ~0 | 0.023-0.025 s | 3 |

At 1080p the handoff removes the 0.59 s host post tail and cuts wall by ~3.4x;
at 640x360 transport already dominated, so the win is smaller (~3.2x wall) and
is not the reason to land it. Host post layers, region blends, and AOV resolve
stay on the host, and the convergence film copy remains (LM4 sampling still
reads it). This does not move post merely because live cadence improved; the
justification is the measured publish share at the target resolution.

**Gate result:** `live_fixtures` passes (8 rows, two full passes byte-identical,
every edit changes the frame, every counter present); `pathtracer_smoke` and
`supervisor_smoke` (100 checks at LM0; 132 at LM4) pass with the new
assertions.

### LM1 - Category classification, shadow mode

**Goal:** classify every edit without acting on it.

- Implement `LiveBit`, `PlanScope`, `FilmScope`, and `classify_live_update`.
- Extend `SceneFingerprint`/`LiveDiff` with category hashes; keep the combined
  hash and all current summary strings.
- Add `ContentHashes` to the root adapter.
- Default policy is still "full for everything" so behavior is unchanged.
- Surface `update_bits` and `full_update_reason` in `status` and the title
  reason; unknown item types classify to `kForce`.

**Gate:** camera does not set geometry/shading; a material edit sets shading;
a transform sets placement; a sun/light edit sets light; exposure/display sets
post; an output edit sets output only; resolution sets resolution; an unknown
type sets force. A whole-document comparison proves the old hash still changes
where it did before.

**Evidence:** E1-E4; `09` fold contract.

**Landed (2026-11-02).** `SceneFingerprint` carries geometry/placement/shading/
camera/lights/settings/post/resolution/unknown folds in addition to the
historical combined hash. `classify_live_update` returns the bit set, the plan
candidate, the film verdict, and a static full reason; `LiveDiff` exposes the
same decision for UI callers. The supervisor classifies each job against the
previous fingerprint and reports `update_bits` plus a `full_update_reason`
while still executing the full/camera path. `teto::Scene::content_hashes()`
adds the root adapter's domain split without changing `content_hash()`.

`live_smoke` covers camera, material/shading, transform/placement,
subdivision/geometry, sun/light, exposure/display/post, kernel settings,
resolution (channel and host extent), outputs, link topology, and an unknown
item type; each case asserts that only its domain changed and that the
legacy whole-document hash still changes. No pixel or transport behavior
changed in this phase.

### LM2 - Enforce the safe fast paths

**Goal:** use the classifier where the result is already provable, without
partial plan rebuilds.

- Post-only: re-apply `apply_post` to the retained linear film; publish with a
  new frame serial and `plan_scope = none`, `film_scope = keep`.
- Output-only: no restart, no publish.
- Camera/navigation: route the existing LV1 camera path through the decision
  record; set `plan_scope = camera`, `film_scope = reset`.
- Everything else: full restart, but with `full_update_reason` set.
- Add `mouseUpdate` gating and a settle policy: while the pointer is active,
  either run the low preview or defer; on release, run the settle budget.

**Gate:** exposure/display changes produce new pixels with no new transport
generation; output edits produce no new frame; camera restarts report
`plan_reused` and `film_scope=reset`; mouse-off defers transport but the viewport
still moves.

**Exit:** the cheapest product behaviors are in and no partial scene rebuild is
claimed yet.

**Evidence:** E1, E5, E7, E12; `57` LV5.

**Landed (2026-11-02).**

- The supervisor retains the last transport film before the display stack.
  `RenderSupervisor::republish_post(scene, config, width, height)` rebuilds
  `PostSettings` from the new scene, re-runs `apply_post` on that film, and
  publishes one frame under the **same generation**. It refuses when the
  generation is not finished, no film was retained, the requested extent or
  plan key differs, or the post settings are invalid; the caller then starts a
  normal generation and the supervisor names the fallback in
  `full_update_reason`.
- `PathTracer::start_render` classifies the new engine scene against the
  previous fold. A `plan=none`/`film=keep` decision with a post bit calls
  `republish_post`; an output-only or no-op decision returns without starting a
  generation or publishing. An explicit `reset()` with no document change still
  starts the generation the user asked for. The fast paths are also blocked
  when the transport plan key changed (sample budget, kernel/photon settings,
  resolution), because those inputs are host config rather than document
  bytes. `restart_scope` reports `post`/`none` and the status carries
  `plan_scope`, `film_scope`, `film_reused`, `film_age_ms`, and the post bit.
- Camera/navigation already route through `start_camera`; the classifier now
  labels that job as a camera plan and the status keeps `plan_scope=camera`
  with `film_scope=reset`. The observation bit distinguishes a transient view
  change (`navigation`) from a document camera edit (`camera`).
- `PathTraceSettings::mouse_update` (default on) gates pointer-driven restarts.
  When off, the modeling viewport still follows the drag but the path tracer
  waits for the controller to release; the `set_preview` control verb and the
  status object expose the same setting. `mouse_updates` and
  `non_mouse_samples` report the policy per generation.
- `supervisor_smoke` covers the post-only path: same generation, one new frame,
  changed display pixels, `plan_scope=none`, `film_scope=keep`,
  `film_reused=true`, the post bit, and a refused mismatched extent. The
  existing camera and content cases still pass; no transport or kernel code
  changed.

### LM3 - Plan/film residency split

**Goal:** make plan reuse and film reuse independent in the backend.

- Replace the all-or-nothing retained `GpuSceneState` key with the domain keys
  in §4.3. Keep the combined key as the fallback.
- Implement `FilmScope::keep` for post and `reset` for camera/content. Do not
  implement `continue` yet.
- Add `plan_scope` and `film_scope` to `RenderStats`; count each rebuild.
- Keep a full rebuild when any domain key is missing or the extent changes.

**Gate:** a camera move reuses geometry/shading/lights and resets only film; a
shading edit reuses geometry and lights, rebuilds shading, and resets film; a
light edit reuses geometry/shading; a post edit reuses everything and only
republishes. Pixel output matches a full rebuild at the same sample budget for
each case.

**Evidence:** E8-E10; `57` LV1b; `the external observation archive (06)` §2.4.

**Landed (2026-11-02).** The backend now keeps a per-domain residency record
next to the combined `plan_key`:

- `SupervisorConfig` and `RenderOptions` carry `geometry_key`, `placement_key`,
  `shading_key`, `light_key`, and `allow_partial_plan` (all default zero/false,
  so callers that do not opt in keep the all-or-nothing policy). The supervisor
  copies the config into the job's render options.
- The root adapter derives the keys from `teto::core::Scene::content_hashes()`
  plus `base_dir`. `geometry_key` folds `placement` because the GPU position
  stream is baked world-space; the standalone `placement_key` is reserved for
  the LM5 placement path. A zero key or an unknown fold forces a full rebuild.
- `LiveDecision::partial_eligible` is true only for a pure `kShading` or `kLight`
  classification. `PathTracer` sets `retain_plan` and `allow_partial_plan` only
  for that decision (and never with photon caustics); every other edit keeps
  today's full path.
- On a combined-key miss the Metal device still treats the retained
  `GpuSceneState` as a candidate when `allow_partial_plan` is set. A candidate
  must match extent, AOV mask, adaptive gate, pixel count, and the structural
  counts for the domain; a mismatch is a full rebuild. Partial candidates build
  a fresh state rather than mutating the retained one, then rebind the matching
  domain buffers (geometry carries the acceleration structure; shading carries
  the bound image argument buffers) and rewrite only the changed domain. Film,
  accumulation, adaptive, and AOV storage is retained but zeroed, so a partial
  plan change is still `film_scope = reset`.
- Light reuse compares a flattened `light_stream_key` in addition to the
  document's lights hash. Emissive materials add light-table entries without
  changing the document sun hash, so the stream is the correct identity. An
  emission edit therefore changes both the shading key and the light stream;
  the single-domain gate refuses it, runs the full path, and records
  `domain key mismatch (full rebuild)`. A combined shading+light partial is
  deferred to LM5 rather than guessed here.
- `plan_reused` remains only the full-plan-key fact. Partial runs report
  `plan_scope = shading` or `lights`, `plan_reused = false`, and zero
  `geometry_rebuild_ms` / `light_rebuild_ms` (shading edit) or zero
  `geometry_rebuild_ms` / `shading_rebuild_ms` (light edit). The backend keeps
  its own scope and reason; the supervisor only overrides scope for a camera
  restart. A requested partial path that cannot be proven sets
  `full_update_reason = "domain key mismatch (full rebuild)"`.

**Gate result.** `pathtracer_smoke` performs a material-only edit and a
sun-only edit on the same retained tracer, then rebuilds the same scene in a
fresh tracer as the full oracle. The shading edit reports `plan_scope=shading`,
zero geometry/light time, positive shading time, `film_scope=reset`,
`plan_reused=false`, the shading bit, and no fallback reason; the light edit
reports `lights` with zero geometry/shading time and positive light time. Both
partial frames are byte-identical to the fresh-tracer frames at the same sample
budget. A third edit adds emission: it changes the shading key and the light
stream at once, so the test requires `plan_scope=full`, an empty
`plan_reused`, a populated fallback reason, the shading bit, and parity against
the same fresh-tracer oracle. `supervisor_smoke` passes 110 checks, `live_smoke`
106, `settings_smoke` 239, `gpu_parity` 990 (including the CPU/GPU and
acceleration-structure lifecycle cases), and the root `ctest` suite passes
12/12; `live_fixtures`/`scene_smoke` are unchanged. Placement and geometry
edits were deliberately left on the full path; their partial gates belong to
LM5.

### LM4 - Retained film and the low/high ladder

**Goal:** stop throwing away the live accumulation on a budget change.

- Plumb `sample_offset`, `preview_low_samples`, `preview_high_samples`, and
  `convergence_target` through `SupervisorConfig`.
- Add `FilmScope::continue` for same-resolution, same-camera, same-transport
  budget increases.
- Implement the session convergence metric at the publish boundary; stop only
  after the low floor and only when the target is met.
- Expose `film_reused`, `film_age_ms`, `samples_per_sec`, `avg_samples`,
  `max_samples`, `non_mouse_samples`, and `convergence_pct`.
- Keep `set_preview` as a budget setter; it must not clear the film unless the
  resolution or transport changed.

**Gate:** a continued run at sample offset N is statistically independent of the
offset-0 run (the existing `sample_offset` contract); final pixels at a fixed
total sample count match a fresh run within the established tolerance; the
convergence stop never fires below the low floor; post-only still keeps the
film; a camera or shading edit still resets it.

**Evidence:** E5, E6, E13; `57` LV2/LV3; `the external observation archive (06)` §1.5.

**Landed 2026-11-02, validated 2026-11-03.** The contract is additive and
default-off:

- `SupervisorConfig` carries `continue_film`, `sample_offset`,
  `preview_low_samples`, `preview_high_samples`, and `convergence_target`;
  `RenderOptions` carries `continue_film` and `film_samples`. `spp` stays the
  total target; `film_samples` is the already-accumulated count.
- The Metal backend seeds the retained film at `film_samples` and runs only
  `[film_samples, spp)`, resolving by the accumulated count. A continuation is
  refused (named in `full_update_reason`) when the plan key, extent, camera, or
  content changed; the CPU oracle has no retained accumulator and names
  `film continuation requires the Metal backend`.
- The publish boundary samples the film on a 32 px tile grid (2×2 points per
  tile; only the sampled RGB is retained, not the full film). It reports the
  sampled global delta as `convergence_pct` and the 95th-percentile tile delta
  as `convergence_p95`, then stops only when `samples >= preview_low_samples`,
  `samples < spp`, and `convergence_p95 <= convergence_target` (0 disables).
  The p95 rule keeps one noisy region from being averaged away; the
  `samples < spp` guard prevents a meaningless "stop" on the last batch. A
  stop is still `film_scope=reset`, not a continuation.
- `convergence_p95` and `stopped_converged` are part of `RenderStats` and
  `status.live`; the Render popup, `set_preview`, and the status settings expose
  `low_samples` (default 1) and `convergence` (default 0 = off). The final
  `set_scene` pass is explicitly configured with target 0: a final render must
  reach its authored `spp` (adaptive sampling is the only early exit it keeps).
- The root adapter signs the continuation identity explicitly: same content
  hash, same camera key (the camera is not in the document fold), same plan key,
  same extent, `spp >= engine_spp`, and a completed count strictly below the
  target. The `>=` matters when a live pass stopped on convergence before its
  target: the settle final continues that prefix to the authored budget. A
  completed film (`completed == spp`) does not continue. A successful
  continuation reports `restart_scope=continue`, `film_scope=continue`, and
  `plan_scope=none`.
- `set_preview` and the Render popup now apply a preview-budget change instead
  of leaving it dormant. At the same extent and camera the adapter continues the
  retained film; a scale change is a new extent and rebuilds it. This path does
  not go through `reset()`, so a budget-only change never clears the film.
- Gates: `pathtracer_smoke` raises `preview_samples` 1 → 4 and requires
  `restart_scope=continue` plus byte-identical pixels against a fresh 4-spp
  render; it also checks that a final render with `convergence_target = 100`
  still completes all 8 spp and reports no live metric. `supervisor_smoke`
  passes **134 checks**, including Metal continuation parity against a fresh
  16-spp rebuild, the early-prefix convergence stop above the low floor, and
  the bounded p95 tile delta. Root `ctest` passes 12/12. An app-level
  control-socket run (`set_preview` samples 4 → 8 → 16 at 337x200) reports
  `film_scope=continue`, `film_reused=true`, `plan_scope=none`, and an empty
  fallback reason for both steps; a settle with `convergence = 100` and
  `low_samples = 8` stops at a 9-spp prefix and the final continues it to 64.

**Reachability.** The continuation can only fire when the extent is unchanged.
A preview-budget change is the direct path (UI or `set_preview`, verified
4→8→16). LM7a adds the settle path: one preview-extent refinement at
`preview_high_samples` before the full-extent render. A camera settle whose
last preview is at the settled camera continues 1→16 (`film_scope=continue`);
a content change or an extent change starts a fresh preview, then the final.
The full-res pass is a new engagement (film reset when the extent changes, or a
prefix→`spp` continuation when the preview extent equals the final extent). The
settle-preview toggle and budget are user settings (§5 LM7), not hidden
policy.

**Follow-up 2026-11-03 (the final-budget path, external observation 10).** The
reference exposes a live spp edit as a non-restarting re-target
(`FinishedSpp`/`SamplesToDo` move on the same film), but the app's Render
options dialog still routed a `Samples` drag through `reset()`: the film
was discarded and the viewport exploded back to 1-spp noise. Lands today:

- The Options dialog treats a `Samples` edit as a cheap edit class and
  calls `PathTracer::set_scene()` instead of `restart_requested`; the
  classifier already excludes `spp` from the plan key, so the retained film
  survives. Everything else still edited together with `Samples` keeps the
  restart path.
- The adapter's film-covered branch now labels the scope: a genuine budget
  change reports `restart_scope=spp` (kept film, only a display
  republish — no generation), while a same-budget covered request keeps the
  LM2 `post` label. The header's `restart_scope` vocabulary documents
  `spp` and `continue`.
- `pathtracer_smoke` pins the final-budget continuation: a finished 4-spp
  final whose budget rises to 8 continues (`restart_scope=continue`,
  `film_scope=continue`, `film_reused`, `completed=8`) instead of
  resetting.

### Follow-up 2026-11-03 — R4 cheap-edit class through the dialog

The final-budget path above left the Options dialog routing half-built:
exposure and every denoise control still routed through
`restart_requested` (a `reset()` + full restart that discarded the film),
even though LM2's covered republish existed underneath. The dialog now
splits its fields into the two classes the policy table defines:

- **Cheap (non-restarting pins):** samples (finished above), exposure/EV,
  and the denoise layer — enable, blend, quality, device. All route
  through `set_scene`/`set_preview_scene`; the adapter covers them from the
  retained film and labels the scope `post`. The toolbar's Denoise toggle
  (outside the popup) shares the same request flag, so enabling denoise
  never resets a film either; the flag is applied after the popups close so
  the toolbar and dialog cannot double-start a request in one frame.
- **Plan changes:** bounces, direct lighting mode, and the caustic family
  stay on `restart_requested`; their plan key rejects the retained
  buffers.

Two classifier-side truths are recorded: a post+shading (or
post+transport-settings) *co-edit* takes the full path ("multiple plan
domains changed") — the cheap class is per-request, not per-field — and the
GI clamp stays in the restart class pending a measured continuation parity
(the "clamp-only if measured" row), as does the material-scalar variant.
`live_smoke` pins all three rows.

A covered request that arrives while a generation integrates is no longer
dropped: `PathTracer` arms `pending_post_apply`, and the next `render()`
poll after the generation completes re-enters `start_render` once, so the
terminal frame is followed by one covered republish (new post, same
budget) or an LM4 continuation (new budget). The armed request carries its
own preview flag and samples override — re-entering with the running
generation's preview flag would re-target the wrong budget if the request
switched preview→final — and a generation that does start clears the
pending edit because its scene already carries the current post and budget.
`pathtracer_smoke` pins the mid-flight case: settle a 16-spp preview,
content-restart at the same budget, expose mid-flight, and require
`post`/`keep`/generation-unchanged plus byte parity against a fresh render
at the new exposure.

### LM5 - Two-channel partial updates

**Goal:** retain the unaffected plan domain across the edits that dominate
interactive work, with a full fallback.

**State (2026-11-03).** Phases 5a (shading-only with retained geometry/AS) and
5c (light-only) landed as LM3; their parity gates are in `pathtracer_smoke`.
The remaining implementation is 5b and 5d, plus the combined shading+light
fallback. Two conditions before starting:

- **5b needs an instancing decision.** The GPU position stream is baked
  world-space and the geometry key folds placement, so an object move is a
  geometry rebuild today. Reusing the acceleration structure across a placement
  change requires per-instance transforms in the kernel (intersection, normals,
  and the light/Hit records all see world space); re-uploading baked positions
  rebuilds the AS and buys nothing. Do 5d first unless instancing is scheduled.
- **Measure the payoff first.** The LM0 fixtures report plan builds of
  0.007-0.07 ms on the demo scene, below publish and transport noise, so a
  partial-domain win is invisible there. The 5d gate needs a heavy, textured
  scene where the geometry/material rebuild is a measurable share of the frame;
  the gate's "within the measured budget" must name that number. Without it,
  LM5 is speculative optimization and LM7's settle/profile work has the higher
  user-visible payoff.

- Phase 5a: shading-only updates with retained geometry/AS. Rebuild material
  graphs and texture bindings; reuse mesh and acceleration data.
- Phase 5b: placement-only updates. Update instance matrices/placement nodes;
  reuse geometry, AS, and material graph.
- Phase 5c: light-only updates. Rebuild the light records and CDF; reuse
  geometry and shading.
- Phase 5d: geometry updates. Rebuild geometry/AS; retain the material library
  and, where valid, textures. This is the first phase allowed to touch topology.
- Any failure, unsupported item type, or parity mismatch falls back to full and
  records `full_update_reason`.

**Gate:** each partial path produces the same pixels as a full rebuild at the
same sample count and camera; the rebuild counters prove the unaffected domain
was not rebuilt; a forced-failure test proves the fallback; the four fixtures
from LM0 land within the measured budget.

**Evidence:** E8-E10; `design/56` Part C; `the external observation archive (06)` §2.4.

**Non-goal in this phase:** streaming per-vertex deltas from an external host.
Tetopath owns the scene, so whole-domain rebuild plus retained unaffected
domains is the correct first target.

### LM6 - Staleness tokens, reset scopes, and server-side wait

**Goal:** make re-assignment cheap and observable.

- Add `wipe_count`, `work_id`, and `blend_key`; keep `generation` as the
  compatibility alias.
- Drop stale results at delivery when the plan/film is still safe to finish;
  keep eager cancel for full rebuilds and shutdown.
- Add `reset { scope: film | work | wipe }` to the control surface:
  `film` re-publishes the retained film, `work` discards in-progress
  accumulation but keeps committed film, `wipe` discards both.
- Add a server-side `wait` predicate evaluated at publish/checkpoint boundaries.
- Surface the token triple in `status`.

**Landed 2026-11-03 (tokens + delivery guard).** The triple is on
`SupervisorConfig`/`SupervisorStatus`/`RenderStats`; `deliver_display` drops a
superseded result by name and `republish_post` validates before display work
(§4.6). Reset scopes and the server-side `wait` predicate remain open.

**Gate:** a result from an older work ID is never displayed; a reset scope does
exactly one of the three things; a blocked `wait` resolves once and does not
restart the worker; the app still drops stale frames by `display_token`.

**Evidence:** E11; `57` LV6; `the external observation archive (06)` §2.1.

### LM7 - Priority, profiles, and full-res mode

**Goal:** match the product's user-facing quality/cadence controls without
changing correctness.

- Add `renderPriority` (0/1/2, default low) and `refreshIntervalMs` as exposed
  settings. The interval remains a display cadence, not a sample cap. Reconcile
  the current split first: `design/23` records a 30 ms app default, the tetopath
  shell sets 12/30 ms (`shell.mm`), and the root app sets 12/40 ms
  (`pathtracer.mm`). LM7 exposes one setting and documents the chosen defaults;
  it does not silently change either tree's cadence before that setting exists.
- Map `quality: draft|extended|final` onto one pipeline with fewer/more stages:
  draft shortens bounces and disables caustics; extended is the live default;
  final is the normal render. Do not build a parallel config.
- Add `fullRes` as a named full-update transition; it must publish the reason and
  must not silently reuse the low-res film.
- Keep `autoUpdate` and `mouseUpdate` independent.

**Gate:** priority changes no pixels; each profile has a recorded quality/cost
point; full-res switch reports a full update; preview/settle profiles converge
to the same final image at the same total sample budget.

**Evidence:** E6, E12; `57` LV7.

**Landed 2026-11-03 (settle preview + quality mapping).** The settle half and
the Draft/Extended/Final mapping are in; `renderPriority` is not, and the final
render is the explicit full-res transition rather than a separate `fullRes`
toggle.

Profile mapping:

- `PathTraceSettings::QualityProfile` is `kDraft | kExtended | kFinal`;
  `settings.quality` stores only `kDraft` or `kExtended` (the live passes), and
  `kFinal` is the effective profile of the full-resolution pass. This is one
  pipeline with an overlay, not a parallel config.
- Draft is a preview-only overlay: `bridge.max_bounces` is capped at 2 and the
  OV3.5 caustic map is forced off (`config.caustics = 0`). Extended uses the
  authored bounces and caustics. The final pass always uses the authored
  values, so a Draft preview never downgrades the final image.
- `PathTraceStatus::quality` (`draft|extended|final`) and `bounces` (the
  effective value) are set before the first frame, so the UI and the control
  socket can label an in-flight generation. The Render popup shows
  "Live quality" (Draft/Extended) and a "Profile ... N bounces" line.
- `set_preview quality=draft|extended` selects the live profile; a change while
  a preview is on screen re-runs that preview, but never interrupts a completed
  final render. `final_render` (alias of `refine`) cancels the settle and runs
  the authored full render; the Render popup's "Final render" button does the
  same.

Settle preview:

- `PathTraceSettings::settle_preview` (default on) and
  `preview_high_samples` (default 16) define the settle refinement.
- On the 200 ms camera/document settle the app starts one preview-extent
  refinement at `preview_high_samples`; when it finishes, the app runs the
  full-extent render. A matching camera preview continues through LM4
  (`film_scope=continue`); a content change is a fresh preview that at least
  shows the edit before the final.
- `set_preview_scene(scene, samples_override)` was added so the settle budget
  is a per-start value and never mutates the interactive `preview_samples`.
- The Render popup exposes "Preview before final" and "Settle samples"; the
  control socket accepts `settle_preview`/`settle_samples` and reports
  `live.settle_phase` (`refine|final|idle`).
- Manual starts cancel the phase: restart, resize, refine/final, a
  preview-budget change, and a new navigation preview.
- Verified on the built app: orbit → 1 spp preview at 337x200 → 16 spp
  continuation (`settle_phase=refine`, `film_scope=continue`) → 64 spp render
  at 673x400 (`settle_phase=final`) → idle. With `settle_preview=false`, the
  same orbit goes 1 spp preview → full render with no refine step.
- With Draft live quality, the same orbit reports `quality=draft`/`bounces=2`
  for both preview passes and `quality=final`/`bounces=6` for the full pass
  (the authored value). `final_render` during a Draft preview immediately
  starts the full render at `quality=final`.
- `pathtracer_smoke` covers the per-start override (4→8 spp continuation,
  `settings().preview_samples` stays 4) and the profile mapping (Draft preview
  bounces 2, final bounces 6, labels set before the first frame).

The final pass is a fresh full-extent render (or an LM4 continuation when the
preview extent equals the final extent), so the displayed final image is the
same 64-spp result as a direct full render; the refine is display-side latency
shaping. The 200 ms settle debounce and the final budget are unchanged.

**Gate status.** Draft/Extended/Final labels, effective bounces, and the
preview-only scope of Draft are verified; the final pass restores the authored
values, and `final_render` is the explicit full-res transition (it reports
`quality=final` and a full-extent render). `renderPriority` is not implemented.
The per-profile quality/cost point is still open: run a caustic/glass fixture
where 2 vs 6 bounces and caustics on/off visibly differ, record image delta and
frame time for Draft/Extended/Final, and publish those numbers before claiming
a profile match.

### LM8 - Interactive region and progressive-load transitions

**Goal:** the remaining product-shaped features, after the update policy is
stable.

- Region scope with pixel coordinates, a feathered edge, and a separable
  sample budget over the retained full-frame film.
- A "load progressive render" transition that is explicitly a full update, not
  an incremental one.
- Mid-render denoise remains out of scope until the region path is proven; if it
  lands, it is display-side and never contaminates the film (E14).

**Landed 2026-11-03 (display half, R5).** Region coordinates and feather are
implemented as a publish-time blend over the previous display (§4.6); the
transport still renders the full frame. The separable sample budget and the
transport-side subrect (`Frame` offset/size over the device film) remain open
and move together with the shader/contract layout.

**Gate:** region pixels match a full-frame render in the region and are
byte-identical outside it; feather has its own visual gate; the transport sample
stream is unchanged; the full-update reason is visible.

**Evidence:** E3, E14; `the external observation archive (06)` §2.2.

---

## 6. Gates and proof obligations

| Gate | Scenario | Assertion |
|---|---|---|
| `live_classify` | seven edit fixtures | exactly the expected `LiveBit`/`PlanScope`/`FilmScope`; unknown -> force |
| `live_no_pixel_drift` | every new path vs full rebuild | same pixels at the same sample count and camera |
| `live_post_only` | exposure/display toggle | new frame, no transport generation, film age preserved |
| `live_camera_reuse` | orbit + settle | plan domains reused; film reset; camera-only path reports `camera` |
| `live_plan_domains` | shading/light/placement/geometry edits | unaffected domain counters stay at zero; affected domain rebuilds |
| `live_partial_fallback` | forced domain failure | full rebuild, reason recorded, no partial publish |
| `live_film_continue` | budget increase at same camera | `sample_offset = completed`; disjoint samples; convergence floor honored |
| `live_mouse_gate` | drag with `mouseUpdate` off | viewport motion continues; no transport restart until settle |
| `live_stale_delivery` | old work result after new edit | dropped; no overwrite; worker not needlessly joined |
| `live_reset_scopes` | `reset film/work/wipe` | one of three outcomes; film/publish counts match |
| `live_priority` | priority changes | pixels unchanged; only scheduling order changes |
| `live_full_res` | toggle full-res | full update reason; no low-res film reuse |
| `live_region` | region + feather | inside region matches, outside unchanged, sample budget separable |

Timing gates must assert ranges and pixel identity, not exact wall-clock counts.
The existing `gpu_parity`, `supervisor_smoke`, `live_smoke`, `pathtracer_smoke`,
and `post_smoke` suites are the homes for these checks; new fixtures should be
headless and CPU-oracle-capable where the path is portable.

---

## 7. Ordering and relationship to existing plans

### 7.1 Relationship to `57`

| `57` item | New home | Why |
|---|---|---|
| LV1a camera-only restart | landed; keep as base | LM2 routes through the decision record |
| LV1b retained worker/plan | landed; keep as base | LM3 splits the all-or-nothing key; shading/lights now use domains, placement/geometry still full |
| LV2 retained film | LM4 | category policy must decide when film may survive |
| LV3 convergence gate | LM4 | the metric is useful only with a ladder |
| LV4 truncate-with-verdict budgets | LM0/LM7 | keep as a measured scheduling option; not the first live lever |
| LV5 post-only fast path | LM2 | cheapest, highest user-visible win |
| LV6 reset/wait/tokens | LM6 | partial updates make work identity necessary |
| LV7 profiles | LM7 | depends on the low/high ladder |
| LV8 suspend/interview | LM0/LM6 optional | instrumentation first; debugger workflow last |

`57`'s mechanism analysis remains valid; this page changes its **order** because
the observational data makes classification and two-axis residency prerequisites
for retained film.

### 7.2 Relationship to `34`

`34` OV6 is the publish-handoff question: whether host post/film copy is still
the bottleneck after the kernel work. LM0 and LM2 feed OV6 with measured
`publish_ms`, `film_copy_ms`, and `post_ms`. Do not use an LM2/LM4 win to claim a
kernel win, and do not move post to GPU merely because the live cadence improves.
**OV6/R1 (2026-11-03)** moved only the `KernelSettings` tail to the shell command
buffer at the measured 1920x1080 target; the decision and split are in §5 LM0
and `design/34` §4.0h. Host post layers and the convergence film copy are
unchanged, so this is not an LM2/LM4 claim.

### 7.3 Relationship to `56`

`design/56` Part D is the Blender-side queue. Its items map onto this page but
are not the same implementation: Blender's export cache (D1) is LM5's geometry
retention on the fork side; three tokens (D2) is LM6; cadence/priority (D3) is
LM7; full-res (D4) is LM8; region (D6) is LM8. Do not duplicate the work in two
trees without a shared contract.

---

## 8. Contract changes, all additive

| Surface | Change | Default |
|---|---|---|
| `LiveDiff` | add `bits`, `decision`, `full_update_reason` | zero/none; existing fields unchanged |
| `SceneFingerprint` | add domain hashes | combined hash unchanged |
| `ContentHashes` | new root-adapter query | no behavior change until used |
| `SupervisorConfig` | `sample_offset`, `wipe_count`, `work_id`, `blend_key`, `update_bits`, `plan_scope`, `film_scope`, low/high, convergence, domain keys, `allow_partial_plan` | offset 0, full/reset, convergence off, keys 0/false |
| `RenderSupervisor` | `update(scene, config, decision)` | `start`/`start_camera` keep current semantics |
| `RenderStats` | scope, rebuild, film, rate, convergence counters | zero |
| `PathTraceStatus` | same public fields plus `update_bits`, `full_update_reason` | empty/none |
| Control socket | `reset`, server-side `wait` | verbs absent until LM6 |
| App settings | `mouseUpdate`, `autoUpdate`, interval, priority, quality, fullRes | match today's behavior |

The first three phases must be bit-identical to the current renderer at the same
sample budget. Any pixel change belongs to LM5+ and gets its own baseline.

---

## 9. Non-goals

- Copying Host's update bitfield, sample numbers, or quality mapping. The names
  and categories are evidence; the values are not.
- A host-style IPC or GeoCacheSurface emulation inside tetopath. We own the
  scene; the two-channel model is a dirty-domain policy, not a wire protocol.
- Cursor-centered or hover-to-refine sampling. The evidence does not support it.
- Streaming per-vertex deltas from an external DCC in LM1-LM5.
- Progressive save during a live run. `design/23` already rejects it; the
  evidence does not overturn the file-free publish contract.
- Mid-render denoise before LM8. The denoiser stays display-side and off the
  quality measure path (`design/22`).
- Replacing the landed publish cadence or per-pixel adaptive gate. They remain
  the base; this page adds session-level policy above them.
- Using a live-render speedup as a quality or kernel-performance claim.

---

## 10. Open questions

1. **Which partial updates are safe by construction in our scene?** Spectral's
   channel split proves separate transport, not that our material/texture
   translation can be rebased onto retained geometry. LM5a must prove it with a
   pixel gate before LM5b.
2. **Does a camera move preserve or wipe Host's progressive counter?** The
   evidence establishes a reset trigger, not its event mapping. Our design
   resets film because the camera changes the estimator; this is a decision, not
   a recovered fact.
3. **What are the real low/high values?** The strings are real; the numbers are
   not. Start at 1/64, measure, and publish the chosen defaults with the gate
   numbers.
4. **Is `extended` a sample-target change or a feature change?** The evidence
   does not say. The design treats it as a profile derivation; measure both
   cost and convergence before claiming a match.
5. **How much does delivery-side discard save?** E11 says the product discards
   stale results at delivery. Measure whether teto's worker can safely continue
   a superseded generation or whether the plan/film split makes eager cancel
   cheaper.
6. **What is "Tableau"?** Host names it, but the mapping to our scene is not
   established. Do not invent a category; classify unknown tableau-like edits as
   force/full until a concrete subsystem is identified.
7. **Can a post-only change avoid a new generation entirely?** LM2 proposes
   `plan_scope=none, film_scope=keep`, with a new frame serial but no transport
   generation. Confirm that the display token and MCP `wait` grammar remain
   coherent when the generation is stable and the frame serial changes.
8. **Does full-res switch belong before region?** Yes in this plan: it is a
   mode transition with a known full-update reason, while region is a new
   sampling scope.
9. **Should settle continue the preview film or jump to full res?** Resolved
   2026-11-03 by LM7a: settle runs one preview-extent refinement at
   `preview_high_samples` (continuing the last camera preview when it matches)
   and then the full-extent render. `settle_preview = false` restores the direct
   jump. The final full-res transport is still a fresh render unless the preview
   extent equals the final extent, in which case LM4 continues 16→`spp`; both
   paths produce the same total-sample image.
10. **Is post or transport the live bottleneck at preview extent?** The LM0
   640x360 row recorded publish above GPU wait; a 2026-11-03 re-run of the same
   bench shows the opposite (see §5 LM0). Re-measure at the preview cap before
   spending on OV6's GPU post: at 640x360/12 ms the transport is the larger
   share, and at 1920x1080/12 ms it is 157 ms transport vs 102 ms post over
   3 publishes. Do not carry the 640x360 conclusion to full-res, or vice versa.
   **Resolved 2026-11-03 for the display tail:** OV6/R1 landed the
   `KernelSettings` handoff at the 1920x1080 target, where host post was the
   largest publish cost (0.59 s over 3 publishes). Host post layers, region
   blends, AOV resolve, and the convergence film copy are still open, and none
   is justified by the preview-extent cadence alone.

---

## 11. One-screen summary

The observational data says the reference does not have one live-refresh button.
It has **update categories** (Host) and **two channels** (Spectral): geometry
deltas are separate from the scene graph, and the film is work that can be
re-assigned rather than a render that must be cancelled.

Tetopath should therefore split two things it currently conflates:

1. **Plan residency** - geometry, placement, shading, lights, camera,
   resolution - each with its own key and rebuild counter.
2. **Film residency** - keep, reset, or continue - with `sample_offset` doing
   the continuation and the low/high ladder deciding when to stop.

Then layer the product behaviors in this order:

1. **LM0** measure; **LM1** classify in shadow mode.
2. **LM2** safe wins: post-only, output-only, camera-only, mouse gating.
3. **LM3** split plan/film residency; **LM4** retained film + low/high.
4. **LM5** shading/placement/light/geometry partial updates, each with a full
   fallback and pixel parity.
5. **LM6** wipe/work/blend tokens, reset scopes, server-side wait.
6. **LM7** priority/profiles/full-res; **LM8** region and progressive-load.

The invariant is simple: **never guess a partial update**. Unknown is full, every
partial path has a measured fallback, and no live speedup is allowed to change
the image at the same sample budget.
