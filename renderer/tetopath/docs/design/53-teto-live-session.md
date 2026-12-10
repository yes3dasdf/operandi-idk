# 53 - Teto live session: accumulation-first plan

> **Status note (2026-11-01).** The tetogui application migration this document was written for was abandoned and removed (see the 2026-11-01 decision in `PROJECT.md`). This page is retained because tetopath core code (`src/core/multires.cpp`, `src/core/selection.cpp`, the supervisor/live work) cites it as its specification. The standalone Teto app now lives at `<analysis-workspace>/project/idk/teto`.


**Status:** proposal, 2026-11-01. This page is the fork's implementation plan
for the live preview. It keeps `live_render_map.md` (doc 52) as the capability
reference and the Host evidence summary, but replaces its literal LP0-LP8
stage order with an accumulation-first sequence that fits the code already in
this tree.

**Implementation update (2026-11-01):** L1, L1b, and L3 are implemented. The
native session accumulates across jobs; low/high samples, Draft/Extended,
measured convergence, and Final Render are wired through
`scene.teto_pathtracer`, the Render Lab toolbar, and
`TetopathLiveSession`. L2 is partially landed: the session now folds a
per-category stamp while stamping the export walk, classifies changes into
`TetopathUpdateBits` (camera, lights, shading, geometry, settings,
resolution, force) with Host-style update categories, validates a retained
export before the keep path (`incremental update failed (<reason>)`
full-rebuild fallback), and names the changed category in the reset reason.
Still open in L2: `TetopathExportCache` with a borrow mode for
`TetopathSceneExport` so eligible updates avoid rewriting unchanged payloads,
and the residue `kPartial` full-rebuild fallback stays until then.

**Scope owner:** `source/blender/render/intern/tetopath_live.{hh,cc}` (new),
`source/blender/render/intern/tetopath_engine.cc`,
`source/blender/render/intern/tetopath_scene_bridge.{hh,cc}`,
`source/tetopath` (only where a stat or convergence value is missing), and
`scripts/addons_core/teto_pathtracer/live_render.py`.

**References:**

- `live_render_map.md` (doc 52): Host evidence, capability matrix, and the
  long-form stage descriptions this page narrows.
- `09-live-pass.md`: fingerprint/diff/restart contract in the standalone app.
- `10-supervisor.md`: render lifecycle and cancellation.
- `23-progressive-publish.md`: publish cadence and host-side display transform.
- `41-teto-cpp-style.md`: C++ naming and formatting.
- `42-render-workspace-layout.md`: Render room and toolbar vocabulary.
- `51-blender-native-engine.md`: current native engine and its deliberate
  limits.

The fork may change Blender itself. This plan changes `tetopath_engine.cc`,
the scene bridge, the render CMake list, and the add-on. It does not need a new
draw manager, a second renderer, or a renderer-core rewrite.

---

## 1. Decision

Build a **persistent C++ session** that owns the accumulated film, the scene
export, and the reset decision. Drive it with **one render job at a time**.
The Python layer only sets intent and starts or stops a job.

The order is:

1. **L1 - Session and host accumulation.** One persistent film, chunked
   `advance()`, one job with a cancel token. This is the largest visible
   improvement and needs no renderer-core change.
2. **L1b - Cycles live engine.** The Render workspace drives Cycles with a
   budget ladder and persistent data, so the live room works with a second
   engine and never depends on EEVEE.
3. **L2 - Scene stamp, reset scopes, export cache.** Classify edits, reuse
   everything that did not change, and fall back to a full rebuild on any
   validation failure.
4. **L3 - Quality model and honest stats.** Draft/Extended, low/high samples,
   convergence, final quality, full-res, auto/mouse update.
5. **L4 - Viewport draw, then progressive I/O.** Only after L1-L3 are stable.

The viewport is deliberately last. It is the largest Blender-internal surface
(`RE_USE_VIEWPORT_DRAW`, `draw_context.cc`, `view_draw`, GPU texture upload,
camera override) and it does not fix the current restart-from-scratch problem.

### 1.1 Changes from doc 52

| Doc 52 | This plan | Why |
|---|---|---|
| LP1a keeps the Python budget ladder and makes each job render the delta | One job runs the whole target; the engine loops chunks and stops on a hidden cancel token | Removes `_next_spp`, `job_seen`, `post_seen`, and the job-grace timer. An edit interrupts at the next 4-sample chunk instead of waiting for the job |
| LP0 is a separate instrumentation phase | Instrumentation ships with L1 | The stats are needed to validate L1 anyway |
| LP2 computes a full second-pass fingerprint | Stamp fields are folded during the existing export walk | One depsgraph walk, no duplicate traversal |
| LP1b adds a device-retained film before LP2 | Deferred until host publish cost is measured | `gpu_render` already retains AS and image textures; the host copy may not be the bottleneck |
| LP5 viewport comes before LP6 | Viewport comes after the session is stable | A viewport on top of an unstable session multiplies the failure modes |
| LP8 network preview is optional | Still optional, still last | No change |

---

## 2. Why this is the right fit

The renderer core already exposes almost everything the live session needs:

| Capability | Where it exists today |
|---|---|
| Independent sample streams | `RenderOptions::sample_offset` in `include/tetopath/render.h` |
| Per-pixel adaptive weights | `RenderStats::sample_counts` |
| Retained acceleration structure | `as_reused` / `as_build_ms`; keyed by geometry content in `src/gpu/device.mm` |
| Retained image textures | `images_reused` / `image_upload_ms`; keyed by image content |
| Cooperative cancellation | `RenderControl::checkpoint()` and `RE_engine_test_break()` |
| Progressive publish | `gpu_render` progress callback |
| Publish cadence | `RenderOptions::publish_interval_ms` |
| Stable scene key | `ID::session_uid` (`DNA_ID.h`) |

The missing piece is Blender-side state, not renderer capability:

1. There is no film that survives a `render()` call.
2. There is no classification of what changed, so every edit re-exports and
   restarts from zero.
3. The Python session is a job ladder with polling and grace timers, which is
   the most fragile part of the current live path.
4. There is no export cache, so every ladder step rewrites OBJ and PPM payloads
   even when the bytes are identical.
5. There is no live quality model or honest live stats surface.

`gpu_render` already reuses the AS and image textures when the content hash
matches, so L1 can re-export each job without forcing a GPU rebuild. L2 removes
the repeated file writes; it is an optimization on top of correct accumulation,
not a prerequisite for it.

---

## 3. Current state

| Piece | Today |
|---|---|
| Engine | `TETO_PATHTRACER_CPP`, `RE_INTERNAL \| RE_USE_EEVEE_VIEWPORT`, `render()` only |
| Scene bridge | Re-walks the evaluated depsgraph and writes OBJ/PPM payloads into a fresh temp dir on every `render()` |
| Renderer | Metal progressive passes within one `gpu_render()` call; CPU oracle publishes one frame; retained AS/images keyed by content |
| Live session | Native Teto accumulates across jobs; the Python engine and Cycles use a budget ladder (4, 8, 16, ... to the scene sample count) |
| Cycles | `live_render.py` runs a ladder and enables persistent data for the session; EEVEE and Workbench are not live engines |
| Viewport | Material Preview uses EEVEE; Rendered falls back to Workbench because the native engine has no `view_draw` |
| Settings | `scene.teto_pathtracer`: spp, depth, adaptive, clamp, caustics, `use_cpu`, `keep_temp`, hidden `live_spp` |
| Stats | Mesh/triangle/material/texture/light counts and the final sample count; no live samples/second or convergence |

The current live path is a **budget ladder**, not an accumulating render. A
4-sample frame and an 8-sample frame are independent images, not 4 + 4 samples
of one film.

---

## 4. Target architecture

```text
┌──────────────────────────────────────────────────────────────────────┐
│ Blender main thread                                                  │
│                                                                      │
│  live_render.py                                                      │
│    sets live_* intent on scene.teto_pathtracer                       │
│    starts one render job / stops the current job                     │
│      │                                                               │
│      ▼                                                               │
│  Render workspace (Render Result)                                    │
│      ▲ RE_engine_begin/end_result                                    │
└──────┼───────────────────────────────────────────────────────────────┘
       │
┌──────┴───────────────────────────────────────────────────────────────┐
│ Blender render thread                                                │
│                                                                      │
│  tetopath_engine.cc                                                  │
│      │                                                               │
│      ▼                                                               │
│  TetopathLiveRegistry                                                │
│      └─ TetopathLiveSession  (per scene/view-layer/resolution/backend)│
│           ├─ TetopathSceneExport + export cache                      │
│           ├─ TetopathSceneStamp + reset scope                        │
│           ├─ host film + per-pixel sample counts                     │
│           └─ publish sink                                            │
│      │                                                               │
│      ▼                                                               │
│  tetopath::gpu_render / render_core                                  │
│      ├─ retained AS + image textures (already content-keyed)         │
│      └─ RenderControl (cancel/pause/resume)                          │
└──────────────────────────────────────────────────────────────────────┘
```

Two boundaries:

- **Python never owns renderer state.** It sets intent and starts/stops jobs.
  It does not hold the film, the export, or the fingerprint.
- **The render thread never reads Python objects.** It reads hidden RNA ints
  from the original `Scene` at chunk boundaries, or a small C++ atomic status
  registry. It never calls `bpy`.

---

## 5. Naming

The repo already uses three layers. Keep them separate; do not copy Host names
or invent a second vocabulary.

| Layer | Convention | Examples |
|---|---|---|
| Renderer core | `tetopath::`, `tetopath_*` | `tetopath::RenderOptions`, `tetopath::RenderStats` |
| Blender integration C++ | `Tetopath*`, `tetopath_*` files | `TetopathLiveSession`, `TetopathSceneStamp`, `tetopath_live.cc` |
| Product / UI | `Teto`, `teto.*`, `TETO_*` | `Teto Path Tracer`, `teto.live_render`, `TETO_PT_render_toolbar_settings` |
| Hidden live state | `live_*` on `scene.teto_pathtracer` | `live_spp`, `live_reset`, `live_generation` |

Rules:

- Keep `TETO_PATHTRACER_CPP` and `TETO_PATHTRACER` as the engine ids. Do not
  rename them for this work.
- Do not introduce `Host*`, `LivePreview*`, or a `TetoRenderer2`.
- New C++ files follow `41-teto-cpp-style.md`: `lower_snake_case` functions,
  `PascalCase` types, trailing `_` on class members.
- User-visible strings say `Teto`, not `Tetopath`. Console diagnostics may say
  `Teto live:` for consistency with the existing `Teto bridge:` prefix.

---

## 6. Session contract

### 6.1 Types

```cpp
// source/blender/render/intern/tetopath_live.hh
namespace blender {

enum class TetopathResetScope { kKeep, kFilm, kPartial, kFull };

struct TetopathSessionKey {
  uint32_t scene_uid = 0;  // scene->id.session_uid, never Scene*
  std::string view_layer;
  int width = 0;
  int height = 0;
  bool cpu = false;
};

struct TetopathLiveStats {
  int accumulated = 0;
  int target = 0;
  int avg_samples = 0;
  int min_samples = 0;
  int max_samples = 0;
  long long total_samples = 0;
  long long non_mouse_samples = 0;
  double samples_per_second = 0;
  float convergence = 0.0f;
  bool converged = false;
  bool as_reused = false;
  bool images_reused = false;
  double translate_ms = 0;
  double as_build_ms = 0;
  double image_upload_ms = 0;
  double dispatch_ms = 0;
  double publish_ms = 0;
  std::string backend;
  std::string quality;
  std::string last_reset_reason;
};

struct TetopathLiveFrame {
  const float *linear_rgb = nullptr;
  int width = 0;
  int height = 0;
  TetopathLiveStats stats;
};

class TetopathLiveSession {
 public:
  bool sync(Depsgraph *depsgraph,
            const Scene *scene,
            int width,
            int height,
            const TetopathRenderSettings &settings,
            std::string *error);

  bool advance(int target,
               const std::function<void(const TetopathLiveFrame &)> &publish,
               const std::function<bool()> &cancel_requested,
               RenderControl *control,
               std::string *error);

  void reset(TetopathResetScope scope);
  const TetopathLiveStats &stats() const;
};

}  // namespace blender
```

The session owns:

- one `std::unique_ptr<TetopathSceneExport>`;
- one `std::vector<float>` host film (`width * height * 3`, linear RGB);
- one `std::vector<int>` per-pixel sample counts;
- the last `TetopathSceneStamp`;
- the last reset reason and the timing counters.

`tetopath::Scene` stores raw pointers into its own item vector, so the export
stays in a `unique_ptr` and is never copied or moved.

### 6.2 Registry and lifetime

```cpp
struct TetopathSessionKey { ... };

class TetopathLiveRegistry {
  TetopathLiveSession *acquire(const TetopathSessionKey &key,
                               uint32_t generation,
                               std::string *error);
  void release(TetopathLiveSession *session);  // manual render: do not retain
  void clear();                                // file load / explicit teardown
};
```

- Key on `scene->id.session_uid`, not the `Scene*`. A freed-and-reused `Scene*`
  must not inherit a stale film.
- Include the view layer name, width, height, and backend. A resolution or
  backend change is a new session, not an in-place film resize.
- Cap the registry at four sessions and evict least-recently-used. Temp dirs
  live under `BKE_tempdir_session()`, but retained films and GPU resources are
  not free.
- Evict on file load, scene free, and a `live_generation` change.
- A manual render (`live_spp == 0`) gets a fresh session and releases it when
  the job ends. Manual renders never seed the next live frame.

### 6.3 Engine flow

```text
render(engine, depsgraph):
  settings = read_render_settings(original scene)   // includes live_* intent
  key = {scene->id.session_uid, view_layer, width, height, settings.use_cpu}
  session = registry.acquire(key, settings.live_generation)

  if session is new or generation changed or live_reset == FULL:
      session.reset(kFull)
  elif live_reset == FILM:
      session.reset(kFilm)
  elif live_reset == PARTIAL:
      session.reset(kPartial)

  if not session.sync(depsgraph, scene, width, height, settings, &error):
      if this was a partial update:
          log("Teto live: incremental update failed (<reason>); doing a full update")
          session.reset(kFull)
          if not session.sync(...): fail the frame
      else:
          fail the frame

  target = settings.live_spp > 0 ? settings.live_spp : settings.spp
  session.advance(target, publish, cancel_requested, &control, &error)

  if cancel_requested():
      return normally          // keep the film; Python starts the next job
  if target reached:
      keep the session for the next edit
  if manual render:
      registry.release(session)
```

`sync()` runs once per job, not once per chunk. The evaluated depsgraph is a
snapshot owned by the render job, so the export and the `tetopath::Scene`
document stay valid for every chunk in that job.

`cancel_requested` is a callback, not a copied field. The main thread may set
`live_cancel` after the job has started, so the engine polls the original
scene at each chunk boundary. `live_spp`, `live_reset`, and `live_generation`
are snapshotted at job start; `live_cancel` is the one intent value that must
stay live.

### 6.4 Advance and merge

```text
advance(target, publish, cancel_requested, control):
  while accumulated < target:
      if control cancelled or cancel_requested(): return true   // keep the film
      delta = min(chunk_samples, target - accumulated)   // default chunk = 4

      options.spp = delta
      options.sample_offset = accumulated
      options.publish_interval_ms = 0                    // chunk boundary is the cadence

      render chunk with render_core or gpu_render
      if the chunk failed:
          if cancelled: return true                      // retry the same offset next job
          return false with error

      merge the chunk into the host film:
          if stats.sample_counts is non-empty:
              w_old = sample_counts_[p]
              w_new = stats.sample_counts[p]
          else:
              w_old = accumulated
              w_new = delta
          film[p] = (film[p] * w_old + chunk[p] * w_new) / (w_old + w_new)
          sample_counts_[p] += w_new

      accumulated += delta
      publish(frame)                                     // merged global film
```

Correctness notes:

- `sample_offset = accumulated` keeps every chunk independent. The final image
  equals a normal render at the target within Monte Carlo tolerance.
- A cancelled or failed chunk must **not** advance `accumulated`. The next job
  re-renders the same sample range, so no samples are lost or double-counted.
- `stats.sample_counts` is authoritative only at the chunk boundary. Do not try
  to merge inside the Metal progressive callback in L1.
- Adaptive sampling is chunk-local in the core: the variance gate resets each
  chunk. With a 4-sample chunk and the default `adaptive_min_samples = 16`, the
  gate effectively does not stop inside a chunk. That is acceptable for L1;
  L3 adds a session-level convergence gate.
- The CPU oracle has no progressive callback. A CPU live session publishes one
  merged frame per chunk; the UI must label `CPU` so it is not mistaken for a
  progressive Metal session.

### 6.5 Intent properties

Add to `scene.teto_pathtracer` in `engine.py`. Every property is hidden and has
**no update callback**, so setting it does not dirty the depsgraph watcher.

| Property | Type | Meaning |
|---|---|---|
| `live_spp` | int | Accumulated target for this session; `0` means a manual render |
| `live_reset` | int | `0 = auto`, `1 = film`, `2 = partial`, `3 = full` |
| `live_generation` | int | Bumped on file load, manual restart, or explicit teardown; a change invalidates the retained session |
| `live_cancel` | int | `1` asks the engine to stop at the next chunk boundary and keep the film |
| `live_reason` | int | `0 = scene edit`, `1 = navigation`, `2 = manual`, `3 = final` |
| `live_quality` | enum | `DRAFT` or `EXTENDED` |
| `live_low_samples` | int | First/refinement floor (default 4) |
| `live_high_samples` | int | Refinement cap (default = `spp`) |
| `live_convergence` | float | Session-level convergence target; `0` disables early stop |
| `live_final_quality` | bool | Run a clean `spp` render on Final Render |
| `live_full_res` | bool | Use scene resolution instead of region resolution |
| `live_auto_update` | bool | If false, edits do not restart until Refresh |
| `live_mouse_update` | bool | If false, navigation does not restart the viewport session |

`TetopathRenderSettings` gains the matching fields so `read_render_settings()`
can copy them out of RNA before translation. All of them are snapshotted at job
start except `live_cancel`, which is polled through `cancel_requested()`.

`live_reset = auto` is the default: Python says “something changed”; the C++
session decides whether that means keep, film reset, partial rebuild, or full
rebuild from the stamp diff. Python never classifies scene content.

### 6.6 Python session

`live_render.py` becomes a small intent and job scheduler:

```text
_on_depsgraph_update:
  if running and scene matches:
      settings.live_cancel = 1        // stop at the next chunk
      state.dirty = True

_tick:
  if rendering: wait for the job to finish
  elif dirty: settings.live_reset = AUTO; start one job
  elif target not reached: start one job
  else: idle

start:
  settings.live_generation unchanged
  settings.live_cancel = 0
  start one render job

stop:
  settings.live_cancel = 1
  optionally bpy.ops.render.view_cancel()
  running = False
```

Remove `_next_spp`, `_JOB_GRACE_SECONDS`, `job_seen`, and `post_seen` from the
normal path. Keep the `render_post` handler only as a fast path for jobs that
finish before the timer observes them.

The toolbar status can report `target`, `frames`, and the engine’s
`RE_engine_update_stats` line. Exact accumulated samples and convergence belong
in the C++ status registry and a later `bpy` accessor; do not write many RNA
fields from the render thread.

### 6.7 Cycles as a live engine

Cycles is the second live engine. It cannot accumulate across jobs from
Python, so the session drives it with the same budget ladder the Python engine
uses:

```text
start:   target = scene.cycles.samples
         budget = min(4, target)
         scene.render.use_persistent_data = True   // restored on stop

job:     scene.cycles.samples = budget
         render one job (Cycles publishes progressively inside it)

finish:  if budget >= target: converged
         else: budget = min(target, max(budget + 1, budget * 2)); next job
```

- A change restarts the ladder at `budget = 4`, so the next frame arrives
  quickly; refinement then grows back to the target.
- `scene.cycles.samples` is the scene's own target. The ladder writes the
  current budget into it and restores the target when the session stops. The
  property has no RNA update callback, so the writes do not dirty the
  depsgraph.
- Persistent data is the Cycles equivalent of the native engine's retained
  export: a ladder step re-syncs as little as possible. The previous value is
  restored on stop, including after a file load.
- A sample count the user changes during the session is adopted as the new
  target; the ladder restarts toward it.
- A save during the session writes the scene's own sample count and
  persistent-data setting, not the borrowed ladder values. The ladder resumes
  after the save.
- Cycles cannot be cancelled from Python. A change waits for the current
  short job instead of interrupting it; that is why the first budget stays
  small. The native engine keeps its chunk-boundary cancel token.
- EEVEE and Workbench are not live engines. `start()` refuses them with a
  diagnostic, and switching to one stops the session. Material Preview in the
  viewport is unaffected.

---

## 7. Reset classification

### 7.1 Scene stamp

Add `TetopathSceneStamp` to `tetopath_scene_bridge.hh`:

```cpp
struct TetopathSceneStamp {
  uint64_t geometry = 0;
  uint64_t shading = 0;
  uint64_t camera = 0;
  uint64_t lights = 0;
  uint64_t world = 0;
  uint64_t settings = 0;
  uint64_t resolution = 0;
  bool valid = false;
};
```

Fold the hashes during the existing export walk, not in a second pass. The
bridge already visits every mesh, material, texture, camera, light, and world
item; fold FNV-1a as it goes, using the `09-live-pass.md` pattern (tagged
bytes, exact float bits, string lengths). Include the environment HDR content
hash when the world uses an environment texture.

### 7.2 Update mask and policy

```cpp
enum TetopathUpdateBits : uint32_t {
  TETO_UPDATE_NONE       = 0,
  TETO_UPDATE_CAMERA     = 1u << 0,
  TETO_UPDATE_LIGHT      = 1u << 1,
  TETO_UPDATE_SHADING    = 1u << 2,
  TETO_UPDATE_GEOMETRY   = 1u << 3,
  TETO_UPDATE_SETTINGS   = 1u << 4,
  TETO_UPDATE_RESOLUTION = 1u << 5,
  TETO_UPDATE_FORCE      = 1u << 6,
};
```

`TETO_UPDATE_POST` is not a renderer field in this fork. The display transform
happens in Blender's image pipeline, so a post-only change never reaches the
renderer. The UI re-displays the last film without a reset. If tonemapping
moves into the renderer later, add the bit then.

| Change | Export reuse | GPU reuse | Film | Session |
|---|---|---|---|---|
| Post/display only | all | all | keep | keep |
| Camera | all | AS + images | reset | keep |
| Light/world | all | AS + images | reset | keep |
| Shading/material | changed payloads | AS | reset | keep |
| Geometry | changed meshes | images | reset | keep |
| Resolution | all | film realloc | reset | new key |
| Kernel settings | all | AS + images | reset | keep |
| Force/manual | full | full | reset | full reset |

`NAVIGATION` is not a stamp field. The viewport path supplies it from the
camera override and treats it as `CAMERA` plus a low-resolution/low-sample
policy.

### 7.3 Export cache

*Status: landed 2026-11-01 in `tetopath_scene_bridge.{hh,cc}` +
`tetopath_live.cc`.* The landed shape differs from the sketch below:

- `TetopathExportCache` is a class owned by `TetopathLiveSession` (a unique
  pointer, created lazily on the first `sync`), not a plain struct of maps.
- One cache dir per session under `BKE_tempdir_session()`
  (`teto_export_cache_<steady_clock>`), unique per session so registry-trimmed
  concurrent sessions cannot delete under each other; the cache dtor removes
  it.
- Payload names are content hashes (`mesh_<hash16>.obj`,
  `texture_<hash16>.ppm`, `environment_<hash16>.hdr`) — hashing the encoded
  payload body (mesh OBJ text; texture/environment pixel buffer + channel;
  environment additionally folds the baked rotation). One in-memory
  `(hash, ext)` set (`record`/`exists`) decides skip-vs-write; no per-kind
  maps.
- `TetopathSceneExport` gained `borrow_temp` (the mesh files belong to the
  cache) and `payload_hashes` (item id → payload content hash, for the later
  stamp-splitting work in §8/A-3).
- The direct (Python-bridge / manual) path keeps its fresh owned temp dir and
  unconditional writes: `cache = nullptr`.
- Validated by `tools/fork/check_teto_cpp_live_reset.py`, which snapshots the
  cache dir per stage and asserts the mesh payload mtime is unchanged across
  the camera, shading, and resolution stages (content-hash naming makes a
  shading edit keep the mesh files; serial naming preserved them only by
  luck).

Add `TetopathExportCache` owned by the session:

```cpp
struct TetopathExportCache {
  std::string temp_dir;
  std::unordered_map<uint64_t, std::string> mesh_files;
  std::unordered_map<uint64_t, std::string> image_files;
  std::unordered_map<uint64_t, std::string> environment_files;
};
```

- One temp dir for the session lifetime, not one per job.
- Key mesh payloads by object + material-slot geometry hash.
- Key PPM textures by pixel hash, HDR environments by the re-projected pixel
  hash.
- Write a payload only when its hash is absent.
- Change `TetopathSceneExport` so it can borrow a cache-owned temp dir instead
  of always owning and deleting one. This is the first structural refactor in
  L2; keep the existing owning mode for the Python bridge and manual renders.

### 7.4 Validation and fallback

Before reusing a partial export, validate:

- every `MeshRef` file exists and its hash matches;
- every material/texture referenced by a mesh exists;
- the camera item exists and resolves;
- the resolution and settings hashes match the film.

If validation fails, or the export/GPU rebuild returns an error:

```text
Teto live: incremental update failed (<reason>); doing a full update
```

Then `reset(kFull)` and export from scratch. Never silently keep stale
geometry. A failed partial update must either fall back to full or fail the
frame with an error.

---

## 8. Quality model

Add the controls from §6.5. The Host notes prove that a quality surface exists;
they do not prove its numeric mapping. This table is the fork's contract and
must be documented in the UI tooltip so it is not mistaken for a Host clone.

| Control | Effect |
|---|---|
| `live_low_samples` | First ladder target and the navigation/interactive budget |
| `live_high_samples` | Refinement cap; refinement stops here when idle |
| `live_convergence` | Session-level convergence target; `0` runs to `high_samples` |
| `live_quality = DRAFT` | Cap `max_depth` at 2, raise `adaptive_strength`, disable caustics, use 50% resolution when `live_full_res` is off; stats say `draft` |
| `live_quality = EXTENDED` | Use the scene's full settings, caustics, and resolution |
| `live_final_quality` | On stop or Final Render, run a fresh `spp` render with `EXTENDED` settings |
| `live_full_res` | Viewport session uses scene resolution instead of region resolution |
| `live_auto_update` | If false, scene edits do not restart; the user must press Refresh |
| `live_mouse_update` | If false, navigation does not restart the viewport session |

Convergence mapping:

- `live_convergence = 0` → never stop early; run to `high_samples`.
- `live_convergence > 0` → stop when the session-level convergence estimate is
  below the threshold, but never before `low_samples`.
- The core already computes a per-pixel variance gate; it does not expose a
  frame-level convergence value, so the session derives one from the merged
  film.

**Implemented metric.** The session computes convergence after each merged
chunk as the mean absolute change of the new film relative to its own
magnitude, in percent:

```text
convergence = 100 * sum(|film_new - film_old|) / sum(|film_new|)
```

The first chunk is therefore 100% and the value falls as the film settles. It
is a measured quantity, not a function of the sample count. `advance()` stops
at a chunk boundary when the value is at or below `live_convergence` and the
film holds at least `live_low_samples`. The engine publishes the measured value
and whether the gate stopped through the hidden `live_convergence_value` and
`live_converged` properties.

**Final quality.** `teto.final_render` stops the live session and starts a
normal render. Manual renders never receive the Draft profile, so they always
use the scene's full kernel settings and `spp`; this makes Final Render equal to
a normal render by construction rather than by a second settings path. Draft
caps `max_depth` at 2, enables adaptive sampling at 0.33 or stronger, and
disables caustics for both the native and Python engines.

Ladder inside one job:

```text
chunk = min(live_chunk_samples, target - accumulated)   // default 4
```

The doc 52 ladder (`budget_{n+1} = min(high, max(budget_n + 1, budget_n * 2))`)
belongs to the job-per-budget model. With one accumulating job it becomes a
chunk-size policy, not a target policy. Keep the fixed 4-sample chunk for
predictable interruption; revisit only if a measured frame-time problem
appears.

---

## 9. Implementation slices

### L1 - Session and host accumulation

Tasks:

1. Add `tetopath_live.{hh,cc}` and register both files in
   `source/blender/render/CMakeLists.txt`.
2. Implement `TetopathLiveSession::sync()` and `advance()` as in §6.
3. Add `TetopathLiveRegistry` keyed by `session_uid`, with a four-session cap.
4. Change `tetopath_engine.cc` to acquire the session, `sync()` once per job,
   and `advance()` to the target.
5. Publish the merged global film after each chunk.
6. Add `live_reset`, `live_generation`, `live_cancel`, and `live_reason` to
   `engine.py`; make `live_spp` the accumulated target.
7. Simplify `live_render.py` to the intent/job model in §6.6.
8. Add `TETOPATH_LIVE_TRACE=1` logging for reset decisions and per-publish
   stats.
9. Add `tools/fork/check_teto_cpp_live_accum.py`.

Acceptance:

- A 4 + 4 live session produces an 8-sample image whose mean differs from a
  single 8-sample render only within the documented Monte Carlo tolerance
  (CPU oracle, fixed seed/offset).
- The second frame does not restart from zero; the status reaches `8/8 spp`.
- Stopping and restarting preserves the film when the scene is unchanged.
- An edit interrupts within one chunk and does not lose the accumulated film.
- A cancelled chunk is retried at the same `sample_offset` and does not
  double-count.
- `check_teto_cpp_live.py` still passes after it is updated to assert
  accumulated progress rather than per-job budgets.

### L1b - Cycles live engine

Tasks:

1. Treat Cycles as a live engine in `live_render.py`: a budget ladder from 4
   to `scene.cycles.samples`, with the target restored on stop.
2. Enable `scene.render.use_persistent_data` for the session and restore the
   previous value on stop and file load.
3. Adopt a sample count the user changes during the session as the new target.
4. Report the ladder budget in `progress()` and `status_text()`.
5. Refuse EEVEE and Workbench with a diagnostic; stop the session if the
   engine switches to one.
6. Add `tools/fork/check_teto_cycles_live.py`.

Acceptance:

- Cycles refines through 4, 8, ... to the scene sample count, and a scene
  edit restarts at the first budget without stopping the session.
- Stopping restores `scene.cycles.samples` and
  `scene.render.use_persistent_data`.
- `start()` on EEVEE reports that live render needs Cycles or Teto, and the
  live button is unavailable.
- The check passes in UI mode and quits Blender itself.

### L2 - Scene stamp, reset scopes, export cache

Tasks:

1. Add `TetopathSceneStamp` and fold it during export.
2. Add `classify()` and the reset policy in §7.
3. Add `TetopathExportCache` and the borrow mode for
   `TetopathSceneExport`.
4. Add validation and the full-update fallback diagnostic.
5. Add `tools/fork/check_teto_cpp_live_reset.py`.

Acceptance:

- Camera edit reuses AS and images, resets the film, and rewrites no mesh files.
- Material edit reuses AS, updates only changed payloads, and resets the film.
- Vertex move rewrites only the affected mesh and rebuilds the AS.
- Resolution change reallocates the film and reports a full update.
- Post/display-only change keeps the film.
- A deliberately corrupted payload triggers the full-update fallback and the
  diagnostic.
- The final frame after a partial update matches a fresh full render within
  Monte Carlo tolerance.

### L3 - Quality model and live stats

Tasks:

1. Add the `live_*` quality properties and the mapping in §8.
2. Add `converged` / `convergence` to `RenderStats` if the core does not
   already expose a frame-level value.
3. Add a session-level convergence gate that never stops before
   `live_low_samples`.
4. Add the live stats line to `RE_engine_update_stats` and the Render workspace
   toolbar.
5. Add `tools/fork/check_teto_cpp_live_quality.py`.

Acceptance:

- Draft renders faster and visibly lower quality than Extended on the same
  scene; both report their mode.
- Lowering `live_convergence` stops the session earlier; raising it refines
  further.
- `live_high_samples` caps refinement; `live_low_samples` sets the first
  frame.
- `live_final_quality` produces a frame equal to a normal `spp` render.
- Every number shown is computed, not estimated.

### L4 - Viewport draw, then progressive I/O

Tasks (viewport):

1. Add `RE_USE_VIEWPORT_DRAW` to `RenderEngineTypeFlag` in `RE_engine.h`.
2. Route a render-only internal engine with `view_draw` to
   `view_data.external` in `draw_context.cc`.
3. Implement `view_update` and `view_draw` in `tetopath_engine.cc`.
4. Start with `GPU_texture_create_2d` + `GPU_texture_update` from the CPU
   film; add zero-copy Metal wrapping only if the copy dominates.
5. Key the viewport session by region size and `live_full_res`; keep it
   separate from the Render workspace session.

Tasks (progressive I/O, can come before or after the viewport):

1. Define a sidecar (OpenEXR multi-part `beauty` + `sample_counts` + metadata).
2. Compare the stored stamp on load; list changed categories and start fresh
   on a mismatch.
3. Add `Save Progressive` / `Load Progressive` to the Render menu.

Acceptance (viewport):

- Rendered shading shows a progressively refining Teto image.
- Navigating the viewport is responsive; a camera-only move does not re-export
  the scene or rebuild the AS.
- Material Preview still uses EEVEE.
- No draw-context assertion; Workbench remains the fallback only for engines
  with no `view_draw`.
- `check_teto_cpp_viewport.py` opens a window, switches to Rendered, waits for
  two refined frames, navigates, and quits cleanly.

Acceptance (progressive I/O):

- Save/load an unchanged scene resumes at the saved sample count.
- Save/load a changed scene reports the changed categories and starts fresh.
- Final Render matches a normal `spp` render.

---

## 10. Deferred and non-goals

- **Device-retained film (doc 52 LP1b).** Measure host publish cost first. The
  core already retains AS and image textures; the film copy may not dominate.
- **Full fingerprint of every field.** Start with the stamp fields that fall
  out of export. Over-restarting is safe; missing a change is not.
- **Network preview (doc 52 LP8).** The C API exists; it is not a prerequisite.
- **Hover-to-refine / cursor-centered sampling.** The Host evidence does not
  prove it, and there is no bucket scheduler that would make it cheap.
- **EEVEE as a live engine.** The Render workspace live session drives Teto
  and Cycles only. Material Preview shading in the 3D viewport stays EEVEE;
  that is a viewport mode, not the live render room.
- **A second renderer.** This plan adds a session layer, not a new renderer.
- **Host preference names or numeric defaults.** Copy the control shape; the
  fork defines its own names and mapping.

---

## 11. Robustness invariants

These are the rules that make the live path predictable. They matter more than
any single feature.

1. **One owner.** The C++ session owns the film, export, and stamp. Python only
   sets intent.
2. **Film changes only on success.** A cancelled or failed chunk leaves
   `accumulated` and the film untouched; the next job retries the same
   `sample_offset`.
3. **No stale publish.** Every publish checks `control.cancelled()` and the
   session generation before `RE_engine_begin_result`.
4. **No stale geometry.** A partial update either validates or falls back to a
   full rebuild with a diagnostic. It never silently reuses a mismatched
   payload.
5. **Stable keys.** Sessions key on `session_uid`, not `Scene*`. Resolution and
   backend changes create a new key.
6. **Bounded memory.** Cap the registry, evict on file load, and release manual
   render sessions.
7. **No RNA storms.** The render thread reads hidden ints at chunk boundaries
   only. Richer stats go through a C++ atomic registry and a later `bpy`
   accessor.
8. **Honest UI.** Always label `draft`/`extended` and `CPU`/`Metal`. Never show
   an estimated sample count as if it were computed.
9. **CPU parity.** A CPU live session publishes one merged frame per chunk and
   says so; it is not presented as progressive Metal.
10. **No blocking UI.** The toolbar never calls into the renderer
    synchronously; it sets RNA and starts or stops a job.

---

## 12. Gotchas in this tree

| Risk | Why it matters | Mitigation |
|---|---|---|
| `TetopathSceneExport` deletes its temp dir | The session needs the export to survive a job | Add a borrow mode or move ownership to `TetopathExportCache`; keep the owning mode for manual renders and the Python bridge |
| `tetopath::Scene` has raw item pointers | Copying or moving the export dangles `by_id` | Keep it in a `unique_ptr`; never copy or move |
| Adaptive is chunk-local | `stats.sample_counts` is per chunk; the variance gate resets | Merge per pixel; document the approximation; add a session-level gate in L3 |
| `sample_offset` on retry | A cancelled chunk must not advance the film | Keep `accumulated` unchanged on cancel; retry the same offset |
| Scene pointer reuse | A freed `Scene*` can be reused | Key on `session_uid`; evict on generation change and file load |
| Resolution/backend change | A film from another size is invalid | New session key, not an in-place resize |
| RNA read from render thread | The main thread may write intent mid-render | Hidden ints only, copied at chunk boundaries; no `bpy` from the render thread |
| Publish cost | `RE_engine_begin_result` allocates and merges per publish | Publish once per chunk in L1; add a persistent-result fast path only if measured |
| Temp dir growth | Sessions retain payloads and films | Four-session cap, LRU evict, release manual sessions, clear on file load |
| Draft surprise | A draft preview could be mistaken for the final image | Always label the mode; Final Render is explicit |
| Job cancel vs error | A user edit should not show a render failure | `live_cancel` returns normally and keeps the film; only real failures set an error |

---

## 13. Verification

### 13.1 Correctness

1. **Accumulation equivalence.** On the CPU oracle with a fixed scene and fixed
   sample offsets, `4 + 4` accumulated samples and one `8`-sample render agree
   within the documented Monte Carlo tolerance. Run at least three scenes
   (sphere/plane, mesh, textured material).
2. **Reset scope.** For each edit category, assert export reuse, GPU reuse,
   film reset or preservation, and the diagnostic text.
3. **Fallback.** Corrupt a mesh payload or force a validation failure; the
   session logs the incremental failure and produces a correct full rebuild.
4. **Final render.** A live session followed by Final Render equals a normal
   `spp` render within tolerance.
5. **Progressive I/O.** Save/load an unchanged scene resumes; save/load a
   changed scene reports the changed categories and starts fresh.
6. **Determinism.** The same session with the same edits and sample offsets
   produces the same film.

### 13.2 Performance

Record before/after in `source/tetopath/bench/`:

- scene translation ms per edit category;
- AS build vs reuse ms;
- image upload vs reuse ms;
- dispatch and publish ms;
- samples/second;
- memory (film + AS + images).

The L1 stats line is the comparison point. Do not claim a speedup without a
measured run.

### 13.3 Checks

| File | Purpose |
|---|---|
| `tools/fork/check_teto_cpp_live.py` | Existing ladder check; update to accumulated progress |
| `tools/fork/check_teto_cpp_live_accum.py` | 4 + 4 vs 8; stop/resume; cancel/retry |
| `tools/fork/check_teto_cycles_live.py` | Cycles ladder, edit restart, settings restored |
| `tools/fork/check_teto_cpp_live_reset.py` | Camera/shading/geometry/resolution/post scopes; reuse stats; fallback |
| `tools/fork/check_teto_cpp_live_quality.py` | Draft/Extended, low/high samples, convergence |
| `tools/fork/check_teto_cpp_viewport.py` | Viewport draw and navigation (L4) |
| `tools/fork/check_teto_cpp_progressive_io.py` | Save/load/resume and stamp mismatch (L4) |
| `source/tetopath/tests/live_session_smoke.cpp` | Headless CPU accumulation and classification |

All existing checks must keep passing: `check_teto_engine.py`,
`check_teto_cpp_render.py`, `check_teto_cpp_settings.py`,
`check_teto_cpp_textures.py`, `check_teto_cpp_materials.py`,
`check_teto_cpp_world.py`, `check_teto_cpp_aovs.py`,
`check_teto_render_tab.py`, and `generate_layerdev_startup.py`.

Update `tools/fork/build_blender.sh` to run the new checks in the same order as
the existing ones.

---

## 14. Risks

| Risk | Why it matters | Mitigation |
|---|---|---|
| Engine instance lifetime | `render()` is a free function; the engine object does not own the session | Registry keyed by `session_uid`, not the engine pointer |
| Session leak on file load | Old scenes keep films and temp dirs | Bump `live_generation`, evict on load, four-session cap |
| Partial-update staleness | A missed hash means stale geometry | Validate before reuse; fall back to full with a diagnostic |
| Adaptive weighting | Per-pixel counts differ; a uniform average is wrong | Use `stats.sample_counts` when present; merge at chunk boundaries |
| Long final job | A full `spp` job can be long | `live_cancel` stops at the next 4-sample chunk; Python starts the next job |
| Publish cost | Per-chunk begin/end can dominate at high resolution | Measure in L1; add a persistent-result fast path only if needed |
| Color management | Linear film vs display transform | Keep the film linear; the display transform stays in Blender |
| Viewport GPU interop | Metal texture sharing is nontrivial | Start with CPU upload to a GPU texture; zero-copy later |
| Over-restarting | A too-sensitive stamp restarts constantly | Start conservative; measure reset rate; over-restarting is safe |

---

## 15. Definition of done

The live preview is robust when:

1. A live session accumulates samples instead of restarting at each budget
   step (native Teto), or refines through the budget ladder and restores the
   scene's sample count on stop (Cycles), and the final frame matches a normal
   render.
2. Editing the camera, a light, a material, geometry, or resolution reuses the
   parts that did not change and resets only what must be reset, with a
   full-update fallback and a diagnostic.
3. Draft/Extended, low/high samples, convergence, final quality, full-res,
   auto-update, and mouse-update are real controls with documented effects.
4. Rendered shading in the 3D viewport shows the Teto path tracer and refines
   progressively; Material Preview stays EEVEE.
5. Live stats report accumulated/target samples, min/max, samples/second,
   convergence, reuse, and timings.
6. A progressive render can be saved, reloaded, and resumed, and a mismatch is
   reported instead of silently reused.
7. All existing checks and the new live checks pass in
   `tools/fork/build_blender.sh`.

---

## 16. Open questions

1. **Chunk size.** Is a fixed 4-sample chunk the right interruption granularity
   at 1080p/4K, or should the chunk grow with frame time? Measure in L1.
2. **Host vs device film.** Does host accumulation meet the publish cadence at
   target resolutions, or is doc 52 LP1b required before L4?
3. **Convergence formula.** Is mapping `live_convergence` to
   `adaptive_strength` monotonic enough, or does the core need a separate
   frame-level variance threshold?
4. **Camera policy.** Reset the film on a camera move (correct) or reproject
   the old film (fast but approximate)? This plan resets; reprojection is a
   later optimization.
5. **Session scope.** Should the viewport and the Render workspace share one
   film when their resolutions match, or always keep separate sessions? This
   plan keeps them separate to avoid surprising resets.
6. **Progressive file location.** Scene-relative sidecar or a user-chosen
   path? This plan uses a sidecar next to the blend by default.
7. **Multi-view-layer support.** One session per view layer or the active layer
   only? Start with the active layer, matching the current engine.
