# 70 — GPU simulation bench: a Metal smoke lab under `bench/simulation`

**Status:** G0 and G1 implemented 2026-11-25 in
[`bench/simulation`](../../bench/simulation/README.md); the Jacobi product parity
pass is also complete, so both backends can use one solver. This page records the
lab design, the G0/G1 results, the product parity result, and the gates for
G2–G4.
**Sources:** `<analysis-workspace>/tetosim/docs/NODE-FLAME-PLUME.md` (S6/S7 and the
plume grid), `<analysis-workspace>/tetosim/docs/18-TETOPATH-RENDERER.md`,
`<analysis-workspace>/tetosim/src/sim/SmokeSolver.cpp`,
`<analysis-workspace>/tetosim/src/sim/PyroSolver.cpp`,
`<analysis-workspace>/tetosim/src/sim/Field.cpp`,
`<analysis-workspace>/tetosim/src/core/Parallel.cpp`, `bench/pathtracer/*`
(lab conventions), `docs/design/30-gpu-compute-optimization.md` (measurement
contract), `docs/design/34-overhaul-phase-plan.md` (phase/gate discipline),
`docs/design/69-tetosim-volume-overhaul.md` (why a plume exists at all).

---

## 0. Summary

Short answer to "can we involve the GPU more for simulations": **yes for the
solve, with conditions.** Advection, divergence, the pressure relaxation and the
gradient subtraction are regular, bandwidth-bound stencils over a dense float
grid — the same shape the renderer already runs well on Metal. What does *not*
move for free is the node graph, arbitrary VEX/shaping operators, sparse
invalidation, and small grids where launch latency dominates.

The right first move is **not** a GPU backend. It is a **measurement lab**, built
exactly like `bench/pathtracer`: a self-contained CPU reference plus a Metal
implementation of one tetosim plume substep, run under a fixed validation and
benchmark protocol. The lab answers three questions with numbers before any
product code changes:

1. How fast is the current CPU solve at 48 × 120 × 48 and larger grids?
2. How fast can a Metal dense solve be at the same grids, including dispatch and
   readback, with and without the pressure iteration budget?
3. What accuracy/compatibility cost (if any) does the Metal path pay against the
   CPU oracle?

If the Metal answer is not clearly faster at the *interactive* size, the lab
still pays for itself as the S7 CPU benchmark harness. If it is, the same code
becomes the reference for `G1` below.

**Decision:** add `bench/simulation/` with `simbench`, a CPU-vs-Metal smoke
bench, before proposing a `tetosim` GPU backend. Product GPU work is gated on
the lab's numbers (section 6).

---

## 1. What we know today

### 1.1 Workload

The `flame_plume` built-in graph is the target: 7 nodes, 8 substep children, one
substep per frame, `projectionIterations = 60`, open top face.

| item | value |
|---|---|
| cell grid | 48 × 120 × 48 = 276,480 cells |
| MAC velocity | (49 × 120 × 48), (48 × 121 × 48), (48 × 120 × 49) |
| fields per step | density, temperature, flame, goal divergence, vx/vy/vz, pressure, divergence |
| per-frame field storage | ~1.1 MB per scalar field (fp32) |
| projection budget | 60 SOR sweeps + residual, the dominant term |

### 1.2 Measured CPU cost (M4, 10 cores, this machine)

Measured with `teto_graph --builtin flame_plume --dims 48,120,48 --frames 4
--dump-every 0`; timings are wall clock.

| build | s/frame | notes |
|---|---:|---|
| pre-S7 baseline | 2.04 | single-threaded stencils, generic trilinear sample |
| after `Field::sample` fast path | 1.37 | same solver, in-bounds direct indexing |
| S7 parallel stencils (in flight) | *(to be measured)* | shared pool + red-black SOR |

Stage split at the baseline (4 frames, exclusive enable/disable runs):

| stage | s / 4 frames | share |
|---|---:|---:|
| advect velocity | 2.18 | ~27% |
| advect scalars + flame | 2.84 | ~35% |
| project (divergence + 60 SOR + gradient) | 3.29 | ~40% |
| buoyancy | 0.28 | ~3% |
| sources / empty graph | 0.10 | ~1% |

Advection and projection are ~75% of the frame and both are pure stencils. That
is the opening for the GPU.

### 1.3 Why a GPU is plausible

Apple silicon shares memory, so grids never have to be copied between CPU and
GPU. The dominant term is the pressure solve, which is bandwidth-bound.

Rough per-frame traffic at 48 × 120 × 48, counting the 7-point stencil as 7
reads + 1 write of 4 B per cell:

| pass | B / cell | MB / frame |
|---|---:|---:|
| 60 SOR sweeps | 60 × 32 = 1920 | 530 |
| velocity advection (3 components) | ~400 | 110 |
| scalar advection, fused (3 fields) | ~205 | 57 |
| flame advection | ~130 | 36 |
| divergence ×2 | ~56 | 15 |
| gradient + boundaries | ~50 | 14 |
| **total** | ~2760 | ~760 |

At M4-class ~120 GB/s and 60–70% achievable bandwidth, that is **~9–11 ms/frame**
for the whole step, or 90–110 fps, *before* any algorithmic reduction. Even with
conservative 50% efficiency it is ~15 ms/frame, comfortably inside the "≥10 fps"
S7 target. The CPU at 1.37 s/frame is ~10× slower than that; S7 parallel CPU may
land at 0.15–0.30 s/frame.

The estimate is deliberately optimistic in one place and pessimistic in another:

- **Optimistic:** it ignores dispatch latency, threadgroup barriers, host-side
  encoding and readback. At 276 k cells those can be 20–50% of a frame unless
  the whole substep is one command buffer with a handful of dispatches.
- **Pessimistic:** it assumes 60 sweeps. A multigrid or preconditioned CG solve
  on the GPU would cut the dominant term by 2–5×, which is a larger win than
  moving the same 60 sweeps to the GPU.

The honest expectation is **3–10× over a parallel CPU solve** for the stencil
part, not "100× because it is a GPU". Section 5 lists what would falsify this.

---

## 2. Shape of the lab

`bench/simulation/` mirrors `bench/pathtracer/` so the two labs feel the same to
run and to read.

```text
bench/simulation/
├── README.md           # how to build, run, read results (G0/G1 findings)
├── run.sh              # metal + clang build, then exec simbench
├── bench.sh            # G1 matrix + validation + stages, writes results/
├── summarize.py        # csv -> matrix tables + per-mode parity verdict
├── sim_types.h         # Grid, Field, MAC field, scene structs (no deps)
├── sim_cpu.cpp/.h      # CPU oracle: port of SmokeSolver's substep, SOR/Jacobi
├── sim.metal           # Metal kernels (advect, project, _tex variants, ...)
├── sim_metal.mm/.h     # device, pipelines, buffers/textures, readback
├── main.mm             # harness, backend dispatch, CSV/JSONL rows
└── results/            # git-ignored output
```

Design constraints, copied from the path-tracer lab on purpose:

- **Self-contained.** No `#include` from `tetosim` or `tetopath`; the CPU solver
  is a faithful port of `SmokeSolver::substep`, not a link against `teto_sim`.
  This keeps the lab buildable alone and makes divergences from the product
  solver visible instead of hidden behind a header change.
- **One binary.** `simbench` selects `--backend cpu` or `--backend metal` and
  emits the same JSONL schema for both.
- **CPU is the oracle.** Every Metal row carries a parity row computed against
  the CPU fields; a fast wrong kernel is a regression, not a win.
- **Deterministic inputs.** Fixed seed, fixed sources, fixed grid; no wall-clock
  or RNG in the solve. The flame source is the same analytic sphere used by the
  `flame_blob` scenario, so the CPU field can be compared to `teto_graph` output
  in the end-to-end check.

### 2.1 CLI

```sh
./build/simbench --backend metal --metallib build/sim.metallib \
  --dims 48,120,48 --iterations 60 --solver sor --sample buffer \
  --runs 5 --warmup 2 --stages --csv results/bench.csv --json results/bench.jsonl

./build/simbench --backend metal --metallib build/sim.metallib \
  --dims 48,120,48 --solver jacobi --iterations 30 --validate --frames 24 \
  --tolerance 1e-4 --vel-tolerance 1e-4 --vcsv results/validation.csv
```

Flags implemented today:

| flag | purpose |
|---|---|
| `--dims NX,NY,NZ` | repeat a grid; non-cubic is the real case |
| `--iterations N` | isolate the effect of the pressure budget |
| `--solver sor\|jacobi` | compare solver variants, not just backends |
| `--sample buffer\|texture` | manual trilinear vs hardware filtering |
| `--omega X` | override the per-solver relaxation (1.7 SOR, 0.8 Jacobi) |
| `--validate --frames N` | parity run from zero, per-mode gates |
| `--stages` | per-stage GPU timestamps / CPU clocks |
| `--hash` | field checksum to confirm determinism |
| `--dump FILE` | write the state as `.tetov` for the renderer |

Planned, not implemented: `--precision fp16`, `--sparse` (G3), threadgroup
sizing, and `--compare <cache>` against `teto_graph`.

### 2.2 Matrix

The default matrix is intentionally small enough to run on a laptop:

| axis | values |
|---|---|
| grid | 32×80×32, 48×120×48, 64×160×64 |
| pressure sweeps | 10, 30, 60 |
| backend | cpu (all threads), metal |
| solver | sor, jacobi |
| sampling | buffer, texture (metal rows only) |
| runs | 5 measured, 2 warmup; CPU and Metal in separate passes |

Threadgroup sizing and threadgroup-tiled sweeps are still future work; G1 found
the simple one-thread-per-cell kernels already close to bandwidth limits.

`QUICK=1` reduces to one grid, one projection count and three runs, matching the
path-tracer lab's habit.

### 2.3 Metrics

| metric | source |
|---|---|
| wall ms/frame, fps | host monotonic clock around `step()` |
| per-stage ms | `MTLCommandBuffer.GPUStartTime/GPUEndTime` and host clocks |
| bytes/frame, effective GB/s | counted accesses × 4 B / stage time |
| peak memory | resident field sizes + scratch |
| speedup | CPU-all-threads / Metal, medians over interleaved runs |
| parity | max abs, RMS, and relative RMS per field vs CPU oracle |
| determinism | per-field checksum across repeats |
| divergence | RMS of `divergence` after projection (correctness, not just speed) |

Rows are written to `results/<date>-<tag>/raw.jsonl` plus a `meta.json` (machine,
macOS, Metal toolchain, CPU core count, GPU family, build flags, git rev).
`summarize.py` produces `SUMMARY.md` with medians, min/max, and the parity table.

### 2.4 Method rules

Borrowed from `bench/THINGS_TO_AVOID.md`; they are the difference between a
number and a story:

1. **Clock ramp first.** Run one unmeasured warmup pass; the first Metal run is
   regularly 30–70% slower than the same run a second later.
2. **Separate CPU and Metal passes.** Do not interleave a 20–70 ms CPU frame
   between Metal rows: the all-core CPU load drops the GPU clock and inflates
   the next Metal median by up to 50%. Run the CPU pass, then the Metal pass,
   with one clock-ramp prewarm per pass.
3. **Medians, not means.** Report min, median, max, sd; a single fast run is noise.
4. **Fixed work.** Same grid, same `dt`, same projection budget, same sources.
   Changing the tolerance mid-sweep changes the comparison.
5. **No hidden syncs.** For Metal, encode the whole substep in one command
   buffer and wait once per frame; report both "GPU time" and "wall time".
6. **Readback is part of the cost.** A backend that is 2× faster but copies the
   grid twice per frame is not faster end to end.
7. **Record the toolchain.** macOS build, Metal version, Xcode, device family.
8. **Fail loudly.** A non-finite field or a parity miss aborts the row.

---

## 3. Validation plan

### 3.1 CPU vs Metal

Because the CPU oracle and Metal use different math (double vs float weights,
manual vs hardware trilinear, reduction order), bit equality is the wrong gate.
The gate is physical, not textual:

| gate | threshold (implemented) | rationale |
|---|---|---|
| density / temperature / flame relative L2 | ≤ `1e-4` after 24 frames (buffer path) | same integration, float32 storage |
| velocity absolute RMS | ≤ `1e-4` (buffer path) | relative L2 is meaningless while the projected field is near zero |
| texture path | scalar ≤ `5e-3`, velocity RMS ≤ `5e-4` | hardware linear filtering rounds differently |
| post-projection divergence RMS | printed, not gated | near-null pressure mode makes the residual a poor absolute gate |
| non-finite samples | 0 | hard fail |
| repeat checksum | identical within a backend | determinism |

If a gate is missed, the row is a failure and the lab prints the offending
field, frame and sample index. The first investigation is always the same:
manual trilinear vs hardware filtering, then fp32 vs fp16 storage, then the
pressure solver's stopping rule.

### 3.2 CPU bench vs `tetosim`

Once the CPU oracle is stable, `--compare <cache>` runs `teto_graph` on the same
scenario and diffs frame 1. This catches drift between the lab port and the
product solver; it is not a per-commit gate, just a periodic calibration.

### 3.3 Product parity (only after G1)

When a Metal backend exists in `tetosim`, the existing graph-vs-native tests
(`tests/graph_test.cpp`) are the wrong shape: both paths would use the same
backend. Add a backend axis:

- run the plume graph with CPU and with Metal for N frames;
- compare fields with the same physical gates as above;
- keep the *CPU* path as the test default so CI never requires a GPU.

This mirrors `tetopath`'s CPU-oracle discipline (`docs/design/30` §0): Metal is
the fast path, CPU is the reference, and a feature that exists on only one side
is a bug.

The product now exposes the same `PressureSolver` enum (`Sor` default, `Jacobi`
opt-in) and `jacobiOmega = 0.8` in `SmokeSettings`, with `sor`/`jacobi`
round-tripping through `ScenarioOptions`, `GraphDocument` and the
`teto_graph`/`teto_scenario` CLIs. **G2 must select the same solver on both
backends.** Do not mix CPU SOR with GPU Jacobi: the lab's cross-solver iterate
moves divergence by ~2%, while same-solver Jacobi buffer parity is already
`1.33e-6` scalar / `7.2e-8` velocity (inside the existing `1e-4` gates).

---

## 4. What the Metal implementation looks like

### 4.1 Data

- Structure of arrays, fp32, x-fastest, the same layout as `Field`.
- One `MTLBuffer` per field, allocated once per grid and reused across frames.
  Pressure and its RHS live in persistent buffers; nothing is reallocated per
  frame.
- MAC velocity keeps the three staggered grids with their own dimensions, as the
  CPU does. Do not "simplify" to a collocated grid; that changes the discrete
  operator and breaks parity.
- Optional fp16 storage for density/temperature/flame/goal; keep pressure and
  velocity fp32 initially, because the solve's accuracy is the test.

### 4.2 Kernels

One dispatch per stage, all encoded into a single `MTLComputeCommandEncoder` per
frame:

| kernel | work | notes |
|---|---|---|
| `advect_velocity` | 3 components, one thread per face | sample velocity + source; manual trilinear |
| `advect_scalars` | density, temperature, goal in one pass | one velocity sample, three reads (the CPU fusion in S7) |
| `advect_flame` | one field | folded into `advect_scalars` when the graph enables both |
| `buoyancy` | one thread per face | reads temperature, writes one component |
| `divergence` | one thread per cell | 6 reads + 1 write |
| `project_rb` | red or black half-grid per dispatch | two dispatches per sweep; ping-pong not needed (in-place, disjoint colours) |
| `pressure_residual` | optional diagnostic | only in `--stages`/debug builds |
| `subtract_gradient` | one thread per face | reads two pressure cells |
| `boundary` | face planes only | closed zero, open copy |

Two implementation choices to measure, not assume:

1. **Sampling.** Hardware `texture3d` linear filtering is fast but rounds
   differently and needs `supports32BitFloatFiltering`; manual trilinear in the
   kernel gives parity with the CPU. Ship the manual path for the parity gate,
   benchmark the texture path as an optimization.
2. **Pressure sweep.** A red-black SOR sweep with one thread per cell and no
   branch in the interior (the S7 CPU fast path, translated) versus a
   threadgroup-tiled sweep that stages a z-slab in shared memory. The tiled
   version reduces global traffic; it is only worth it if the simple one is
   bandwidth-bound in the capture.

### 4.3 Host / command-buffer shape

- One command buffer per frame, one wait per frame (`waitUntilCompleted` or a
  completion handler). Never wait inside the substep.
- Sources and graph-driven shaping are the boundary. Sources are cheap and
  regular; upload them as a small buffer before the frame. Shaping operators
  that come from VEX cannot be translated automatically; run them on the CPU and
  accept one sync, or keep the CPU backend for graphs that use them.
- Readback only what the UI needs: the slice plane, the flame/density AOVs for
  the volume render, and diagnostics. Do not copy all nine fields every frame.

### 4.4 Threadgroup sizing

Start at 64, 128, 256 threads with `threadsPerThreadgroup = (8, 8, 1)` over the
x/y plane and one cell per thread in z. Record occupancy proxies from
`MTLComputePipelineReflection` and Xcode captures. The 276 k-cell grid is small
enough that a 256-thread group is only ~1080 groups; there is no shortage of
parallelism, only a shortage of work per launch.

---

## 5. Risks, non-goals, and what would change the decision

| risk | why it matters | mitigation |
|---|---|---|
| launch latency at small grids | 48×120×48 is tiny; 9 dispatches can cost as much as the stencils | fused kernels, one command buffer, measure 32×80×32 too |
| bandwidth estimate is optimistic | 60 sweeps at 32 B/cell assumed perfect coalescing | instrument effective GB/s; treat the estimate as an upper bound |
| float32 filtering differs | texture path is fast but not the CPU arithmetic | manual trilinear for parity; texture path measured separately |
| pressure solver dominates | moving 60 sweeps is the least interesting win | prototype CG/multigrid in the lab (`--solver`) |
| sparse plume | most cells are zero; dense GPU work is wasted | G3 active-tile mask; measure before investing |
| graph/VEX boundary | arbitrary nodes cannot be auto-ported | CPU fallback, one sync per frame; document the cost |
| readback cost | a 3D slice + AOVs is small, a full grid is not | read only required fields; keep buffers resident |
| portability | Metal only; no CUDA/Vulkan in this tree | accepted: Apple silicon first, as doc 30 §0 |
| determinism | GPU reduction order changes sums | compare with physical gates, not hashes, across backends |

**Non-goals for the first lab:** sparse VDB, adaptive grids, moving obstacles,
two-way coupling, surface tension, combustion chemistry, multi-GPU, and a node
graph that evaluates arbitrary VEX on the GPU.

**What would falsify the GPU case:** if, at 48×120×48, one frame of Metal
(including encoding and the required readback) is not at least **1.5× faster**
than the best CPU configuration after warmup, then the GPU is not the right
default at the interactive size. The lab still ships as the CPU benchmark and
the answer becomes "GPU for bakes and large grids, CPU for interaction".

---

## 6. Staged plan and gates

| stage | work | gate to advance |
|---|---|---|
| ✅ **G0. Lab** | `bench/simulation` skeleton, full CPU oracle and full Metal substep, validation rows | CPU and Metal rows run; parity gates defined and reporting |
| ✅ **G1. Measure** | full default matrix; per-stage GPU timestamps; fp32 vs texture sampling; solver variants | ≥1.5× Metal-over-CPU at 48×120×48, or a written "no" with numbers |
| ✅ **G2. Product backend** | `teto_sim` backend seam; Metal dense solve behind `--backend metal` for `teto_graph`/`teto_scenario`; CPU oracle tests | ✅ graph and scenario outputs match CPU within the §3.1 gates |
| **G3. Sparse/fast solve** | active-tile mask; fused substep kernel; CG or multigrid pressure; fp16 storage where parity allows | ≥10 fps at 64×160×64 with parity; memory headroom on 16 GB |
| **G4. App integration** | `SimulationWorker` owns the GPU command queue; async snapshots; readback only slice/AOV fields; CPU fallback on unsupported devices | orbit + author while the plume cooks; no UI-thread wait; S6/S7 invariants hold |

G0–G1 are intentionally cheap and land in this bench directory. G2 is the first
change inside `tetosim` and should be a separate round with its own parity
tests. G4 is the only stage that touches the UI, and it must not regress the S6
responsiveness guarantees.

### 6.1 G0 result (2026-11-25)

Apple M4, macOS, `-O3`, 48×120×48 plume scene, 60 red-black sweeps, one substep
per 1/24 s:

| backend | median frame | fps | speedup |
|---|---:|---:|---:|
| CPU oracle (all cores) | 21.8 ms | 46 | 1× |
| Metal dense | **5.6 ms** | **182** | 3.9× |

At 64×160×64 the Metal row is 11.0 ms (90 fps) against 45.9 ms (22 fps) on the
CPU. The serialized stage profile puts `solve` at roughly half the stage sum
(4.5 ms of 7.8 ms), with advection and boundary next; the batched frame is
faster because the profile pays a submit/wait per stage.

Parity after 24 frames is well inside the §3.1 gates: worst scalar relative L2
`1.3e-6`, worst velocity RMS `8.9e-8`, and post-projection divergence RMS equal
to every printed digit (`8.122e-3` on both). The first run failed at ~15% of the
residual velocity because the Metal velocity-source kernel applied `value[0]`
on every axis; the `+Y` jet was missing. That is exactly the class of bug the
lab exists to find.

G0 also found a latent race in the shared worker pool: `run()` could return
while a worker was still about to enter (or was inside) the job body, letting the
next job overwrite the pointer before the straggler called a destroyed
`std::function`. It deadlocked the CPU oracle and was fixed in both
`bench/simulation/sim_cpu.cpp` and `tetosim/src/core/Parallel.cpp` with a
per-job worker acknowledgement.

The lab clears the G1 speed gate (≥1.5× Metal over CPU) before any texture or
solver work; G1 is now about texture filtering and solver variants, not about
whether the GPU is worth it.

### 6.2 G1 result (2026-11-25)

The full matrix is 3 grids × 3 pressure budgets × 2 solvers × 2 sampling modes
(`results/` in the lab). Headline rows are stable 9-run medians repeated three
times; the matrix uses 5 runs.

| config (48×120×48) | Metal ms | fps | pressure residual | note |
|---|---:|---:|---:|---|
| SOR 60 (product path) | 4.97 | 201 | 0.342 | buffer sampling |
| SOR 30 | 3.16 | 316 | 0.400 | |
| SOR 10 | 2.11 | 474 | 0.551 | |
| Jacobi 60 | 2.95 | 339 | 0.226 | |
| **Jacobi 30** | **2.08** | **481** | **0.298** | matched-error winner |
| Jacobi 10 | 1.36 | 735 | 0.507 | |

Matched on the pressure residual, **Jacobi at 30 sweeps is 2.4× faster than SOR
at 60** at 48×120×48 and 2.5× at 64×160×64 (4.38 ms vs 10.88 ms), with an equal
or lower residual. Post-projection divergence moves only from `8.05e-3` to
`8.22e-3` at 48, so the physical field is essentially the same. This is the
actionable G1 finding: a solver change, not a micro-optimization.

**Texture sampling is not a win.** Under repeated 9-run A/B medians hardware
trilinear is 1.5% slower at 48×120×48 (5.00 ms vs 4.94 ms) and 2.2% slower at
64×160×64 (11.10 ms vs 10.88 ms). The stage profile shows the reason: the
sampling kernels get cheaper (`advect_vel` 0.254 → 0.171 ms) but the once-per-
frame `copy_buffer_to_texture` refresh costs 0.143 ms. The path stays as an
opt-in experiment and needs the looser `5e-3`/`5e-4` gate; it does not replace
the buffer default.

**GPU stage timestamps** made the stage profile usable: the serialized 48×120×48
total is 4.66 ms (solve 3.88 ms) for SOR/60, close to the 4.97 ms batched frame,
instead of the host-serialized 7.8 ms reported in G0.

**The residual stalls after frame 1** (0.2–0.4 at 60 sweeps). An independent
reference solver reproduces it, and switching the reference to lexicographic
Gauss-Seidel converges normally: the open `+Y` boundary anchors the near-constant
pressure mode too weakly for red-black SOR, and that mode carries little
divergence. The residual is therefore a solver-comparison diagnostic, not an
absolute convergence gate.

Product defaults remain **buffer sampling + SOR + 60 sweeps + CPU backend**,
unchanged. The Jacobi/30 product parity pass (§6.3) and the G2 backend seam
(§6.4) are both complete; the solver default still needs a visual pass before it
flips.

### 6.3 Product Jacobi/30 parity pass (2026-11-25)

`SmokeSettings` gained `PressureSolver` (`Sor` default, `Jacobi` opt-in) and
`jacobiOmega = 0.8`. `SmokeSolver::solvePressure()` has a ping-pong Jacobi path
sharing the boundary stencil, interior fast path and delta-scaled residual proxy
with SOR. The selection round-trips through `ScenarioOptions`, `GraphDocument`
(`"pressureSolver": "sor" | "jacobi"`), the interactive controller and the
`teto_graph`/`teto_scenario` CLIs (`--solver`, `--iterations`).

Release plume-cook timings on this machine (Apple M4, 24 frames at 48×120×48,
12 frames at 64×160×64):

| grid | solver | ms / frame | fps |
|---|---|---:|---:|
| 48×120×48 | SOR / 60 | 24.2 | 41 |
| 48×120×48 | Jacobi / 30 | 16.3 | 61 |
| 64×160×64 | SOR / 60 | 49.2 | 20 |
| 64×160×64 | Jacobi / 30 | 37.5 | 27 |

All 17 tests pass, including new native-vs-graph equivalence checks for Jacobi;
a saved Jacobi document reproduces a byte-identical `.tetov`; `--smoke-test`
exits 0. SOR/60 and Jacobi/30 differ by 1.6e-2 max-abs in `vel.y` after 48
frames (RMS 5.6e-3) — the expected iterate difference, not a parity failure.
The smaller CPU speedup versus the lab's 2.4× is because only the solve changes;
the GPU path still gets the full lab win.

### 6.4 G2 product backend result (2026-11-25)

`ComputeBackend` (`Cpu` default, `Metal` opt-in) lives in `SmokeSettings`,
`ScenarioOptions` and `GraphDocument` (`"solver": {"backend": ...}`), and both
CLIs expose `--backend cpu|metal`. `sim/metal/MetalDenseSubstep.{h,mm}` vendors
the proven lab kernels (buffer path only) into a whole-substep backend: one
upload, all CFL substeps in one command buffer, one download. It includes flame
advection but leaves sources, burn and scalar shaping on the CPU. Fusion is
gated on a Metal device, no velocity stage, no velocity shaping and an exact
canonical `pyro.substep` child chain; anything else (including a failed command
buffer) falls back to the CPU with the *same* pressure solver.

Release plume-cook timings on this machine (Apple M4, 24 frames at 48×120×48,
12 at 64×160×64):

| grid | solver | CPU ms/frame | Metal ms/frame | Metal fps |
|---|---|---:|---:|---:|
| 48×120×48 | SOR / 60 | 23.94 | 9.58 | 104 |
| 48×120×48 | Jacobi / 30 | 15.68 | 6.68 | 150 |
| 64×160×64 | SOR / 60 | 48.85 | 21.25 | 47 |
| 64×160×64 | Jacobi / 30 | 36.82 | 15.37 | 65 |

Same-solver parity on 16³ flame and plume graphs is `3e-7` scalar / `1.2e-7`
velocity max-abs, inside the §3.1 `1e-4` gates; at 48×120×48 after 8 frames the
gaps are `2.2e-6` scalar and `2.8e-6` velocity. The new graph test skips when no
Metal device exists, so CI stays CPU-only; all 17 tests and `--smoke-test` still
pass. The product speedup is ~2.3–2.4× rather than the lab's ~4× because each
frame pays one field upload/download and the CPU-side burn/shaping is unchanged.

### 6.5 Jacobi visual pass (2026-11-25)

The visual gate is cleared. `tetopath/tools/import_tetosim_volume.py` translates
`.tetov` frames to `.tpvol` by header rewrite and validation only. Matching
48×120×48 SOR/60 and Jacobi/30 CPU caches were cooked for 120 frames and
rendered with tetopath's CPU transport at frames 31/61/91/120 using identical
camera and transfer settings. The plume column and cap are visually
indistinguishable; the largest 8-bit sRGB channel delta is `0.0157` (mean
`0.0006`) and the `density` AOV max-abs delta is `0.062` against a 5.4 range.
No visible drift appears as the run lengthens, so the ~2% divergence delta is
not a perceptual difference. Flipping the product solver default is now a
product decision; CPU backend and SOR/60 remain the defaults.

---

## 7. Open questions

1. Is the target interactive playback (≥10 fps at 48×120×48) or bake throughput
   (minutes matter, not milliseconds)? The lab measures both, but the default
   backend may differ.
2. Which graph nodes must run on the GPU for a useful demo? If the plume's
   shaping is VEX-driven, a per-frame CPU sync is acceptable; if it is all
   built-in stages, the whole substep can be one command buffer.
3. Is fp16 storage acceptable for density/temperature/flame? It halves traffic
   on the read-heavy advection passes; the parity gate decides.
4. Is a solver change to weighted Jacobi acceptable for the product? The
   parity pass is done: Jacobi/30 is now selectable and faster on CPU, and
   G1 showed it matches SOR/60's residual in the lab. The iterate changes
   (divergence `8.05e-3` → `8.22e-3` at 48), so the default still waits for a
   visual pass. G2 settled this by using **one solver on both backends**, not mixing SOR on
   CPU with Jacobi on GPU. The visual pass itself is done (§6.5): Jacobi/30 is
    perceptually identical to SOR/60 on the plume, so the remaining choice is a
    product default flip, not a correctness gate.
5. Do we want the lab to consume tetosim's `.tetov` cache directly, so the same
   frames can be rendered by `tetopath` and compared visually? That is a small
   adapter and a strong end-to-end check.
6. Is CG or multigrid worth prototyping next? The solve is still ~80% of the
   frame; a preconditioned solve is the only remaining step change, while
   sampling and dispatch fusion are now measured to be small.

---

## 8. Immediate next step

G0, G1, the Jacobi product parity pass, G2 and the Jacobi visual pass are
complete (§6.1–§6.5). The next step is **G3 — sparse/fast solve** (or the
one-line product default flip to Jacobi/30 if product signs off). Keep the
same-solver parity discipline: any new tile mask, CG/multigrid or fp16 row must
be measured on both backends before it changes a product default. The CPU
stays the test/CI default and SOR/60 stays the product solver default until
that sign-off.
