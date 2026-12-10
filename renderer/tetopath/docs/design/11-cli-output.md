# 11 — CLI on the supervisor + file stage

**Status:** implemented 2026-10-27 (Phase 5e).
**Sources:** `10-supervisor.md` §3 (publish/finish, now the result handoff) and
§6 (the resulting single-sink gap); `06-aov-pass-plan.md` (pass plan and file
rules); `05-kernel-post.md` (TGA is display-referred, EXR is raw linear);
`../architecture/01-standalone-shell.md` §2.2 (one lifecycle for app and CLI)
and §3 (module plan).

Before this slice the CLI performed its own backend selection, fallback
warning, render call, post resolution, and file writing. This slice removes
that second lifecycle: the CLI starts a `RenderSupervisor` generation and
writes files from a new portable file stage. The app path is unchanged.

## 1. Why

The supervisor was extracted in Phase 5b so the lifecycle would have one
implementation. Until now only the app used it; the CLI duplicated:

- Metal/CPU selection and the fallback warning;
- the synchronous `gpu_render` / `render_core` call;
- post resolution and `.tga` vs `.exr` beauty policy;
- AOV buffer allocation and data-pass writing.

Two copies of "which backend, which buffer, which file" drift. The supervisor
already owns the first two. This slice adds the missing handoff (final linear
frame + AOV buffers) and moves the output policy into one stage module that
both the CLI and future batch paths can call.

## 2. Supervisor extension

`RenderSupervisor` gains an optional third callback and two config/status
fields. Existing app code compiles unchanged.

### Result callback

```cpp
struct RenderResult {
  const float* linear;   // width*height*3 linear HDR, callback-only lifetime
  int width, height;
  const AovBuffers* aovs;  // null unless config.aov_mask is non-zero
  RenderStats stats;       // by value
  std::string backend;     // "metal" | "cpu"
};
using ResultFn = std::function<void(const RenderResult&)>;
```

- Called once per successful generation, on the worker thread, after the final
  frame is published and before the `kDone` status. A failed or cancelled
  generation calls it zero times.
- The frame/AOV pointers are valid only during the callback (same rule as the
  display frame). Copy or consume them synchronously.
- The display `FrameFn` remains unchanged and is still called per published
  frame. The CLI passes an empty frame callback; the app keeps its display
  callback.
- A result callback may block (the CLI writes files there); it must not call
  back into the supervisor.

### AOV request

`SupervisorConfig.aov_mask` (the `kAovBit*` bits) makes the supervisor pass an
`AovBuffers*` to the transport, which allocates and resolves it exactly as the
CLI did. The supervisor does not choose paths or write files.

### Fallback warning (test-only)

`SupervisorStatus.warning` is non-empty when `kAuto` found a Metal device but
`gpu_render` failed and the CPU fallback ran. It carries the transport error
(`metal: …`). The render still succeeds. The app and CLI never select `kAuto`
(docs/design/29 §0.3), so this path exists for the backend-selection test; the
oracle runner reports it, and `kMetal` failures remain `kFailed`, not warnings.

## 3. File stage

`include/tetopath/outstage.h`, `src/core/outstage.cpp`:

```cpp
struct RenderFrame {
  const float* linear;  // width*height*3
  int width, height;
  const AovBuffers* aovs;  // null when no data passes were requested
};

bool write_render_files(const Scene& scene, const AovPlan& plan,
                        const RenderFrame& frame, std::string* display,
                        std::string* err);
```

Rules:

| Output | Behavior |
|---|---|
| beauty `.exr` | raw linear HDR; post is not applied |
| beauty other suffix | resolve post from the scene, apply it, write 24-bit TGA (display-referred) |
| data pass | always linear float EXR, path from `AovPlan`; depth channel `Z`, material channel `material` |

The stage validates the frame (non-null, positive size), the AOV dimensions
and mask before each pass, and builds post settings only for the TGA branch. It
does not print, select backends, or own lifecycle. `display` receives
`"linear EXR"` or `"display <name>"` for the CLI summary.

On failure, files already written earlier in the plan remain. The CLI reports
the stage error and exits non-zero; `kDone` still describes the render, not the
files, so the two failures are never conflated.

## 4. CLI mapping

| CLI flag | Supervisor config |
|---|---|
| `--spp N` | `config.spp = N`; `0` inherits the scene budget, as before |
| `--res WxH` | `config.resolution` |
| `--cpu` | `SupervisorBackend::kCpu` (hidden test oracle; absent from usage) |
| `--gpu` | rejected: "Metal is the only render backend" |
| none | `SupervisorBackend::kMetal`; a missing device is an error |
| `--aovs/--aov-dir` | `AovPlan.mask` → `config.aov_mask`; paths stay in the plan |

The result callback calls `write_render_files` with the original CLI scene
(the same scene used to build the pass plan). After `wait()`, the CLI:

1. maps `kFailed` to `error: <status.error>`;
2. reports a stage error as `error: <stage error>` and exits 1;
3. prints the beauty line, then one line per data pass, with the same
   dimensions/samples/backend/display wording as before.

## 5. Gate

`tests/supervisor_smoke.cpp` grows the handoff checks (**67 checks**, was 46):
a CPU generation with `aov_mask` set and a result callback reports the final
linear frame, the resolved normal/depth/material buffers, mask/dimensions,
stats, and backend; the display frame still arrives; the result runs once,
before `kDone`; a beauty-only generation still delivers a result with
`aovs == null`; a cancelled generation calls it zero times; and a supervisor
constructed without a result callback stays valid.

`tests/outstage_smoke.cpp` (CPU-only, **45 checks**) gates the stage: TGA
beauty is display bytes (top-left descriptor, 24-bit, post applied), EXR beauty
is byte-identical to raw linear (magic, note, and no post resolution), data
passes are written from the plan, depth uses `Z` and material uses `material`,
a bad display name fails at post resolution without a file, empty/invalid
frames write nothing, missing/mismatched AOV buffers and a missing mask bit are
refused, and a hand-built plan with an unknown channel is rejected before any
shift.

`tests/meshio_smoke.cpp` (CPU-only, **136 checks**) adds the real-geometry
fixture used to exercise this path end to end: the Utah teapot loads through
the OBJ intake (`docs/design/12-mesh-intake.md`), renders on the CPU with
normal/depth passes, and the saved `build/teapot.mrx` runs through the CLI
(supervisor + stage) with a beauty TGA and a depth EXR.

`tests/aov_smoke.cpp` keeps its CLI end-to-end checks: the refactored CLI must
still write beauty TGA + data EXRs and a raw-linear EXR beauty. The CLI's own
`--gpu` refusal and `--cpu` oracle paths are manual (a Metal failure cannot be
forced without breaking the device).

Manual verification (backend demotion, 2026-10-28):

- default `demo` prints `metal — Apple M4`; `--cpu` prints `cpu oracle`;
- `--gpu` exits 2 with "Metal is the only render backend" and writes no file;
- the oracle image is unchanged; `gpu_parity` still compares it with Metal.

## 6. Gaps and open questions

- **Stage writes are not atomic.** A later pass failure leaves earlier files.
  A temp-file + rename policy is a separate, visible change.
- **Stage blocks the worker.** The CLI wants synchronous writes; a batch/app
  consumer that wants to keep rendering would need an async stage or a copy of
  the final frame.
- **One stage per generation.** The result callback is a single function, not a
  list of sinks; app preview + file output would need a fan-out.
- **No progress line.** The CLI remains quiet until completion; the supervisor
  already reports pass progress if a future `--progress` wants it.
- **Backend label.** The supervisor reports `metal`/`cpu`; the CLI re-queries
  the device name for the human-facing backend string.
