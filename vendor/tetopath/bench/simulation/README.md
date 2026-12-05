# G1 — dense smoke step: solver and sampling variants

Self-contained lab for the questions in
[`docs/design/70-gpu-simulation-bench.md`](../../docs/design/70-gpu-simulation-bench.md):
how fast is the plume substep on the GPU, which stage dominates, and what does
each accuracy/speed trade cost? It builds without `tetosim` or `tetopath`; the
solver is a port of the S7 `SmokeSolver`/`PyroSolver` ordering, not a link
against them.

G0 established the CPU oracle and the dense Metal substep. G1 adds the three
things needed to make a decision:

1. **GPU stage timestamps.** Serialized stages now report
   `MTLCommandBuffer.GPUStartTime/GPUEndTime` instead of host encode+wait time.
2. **Solver variants.** Red-black SOR (`--solver sor`, the product default) and
   weighted Jacobi (`--solver jacobi`, ping-pong buffers; both solvers are now
   selectable in the product too).
3. **Sampling modes.** Manual trilinear over buffers (`--sample buffer`, the
   parity path) and hardware trilinear over `texture3d` (`--sample texture`,
   fp32 filtering, zero border).

The scene is the built-in `flame_plume` setup: `48×120×48`, voxel size `1`,
24 fps, open `+Y`, continuous flame/temperature set-source and velocity
add-source at `(23.5, 4.165, 23.5)` (radius `2.82`, falloff `0.5`, velocity
`(0, 2, 0)`), density dissipation `0.1`, cooling `0.15`, buoyancy `9.8`, and 60
red-black SOR sweeps by default.

## Build and run

```sh
./run.sh                       # build build/simbench + build/sim.metallib
./run.sh --backend cpu --hash  # build, then one default bench row
./bench.sh                     # full G1 matrix + validation + stage profiles
QUICK=1 ./bench.sh             # one grid, two budgets, short validation
GRIDS="64,160,64" ./bench.sh   # matrix on one grid
SOLVERS="jacobi" ITERS="30" SAMPLES="buffer" ./bench.sh
```

`sim.metal` is compiled with `-fno-fast-math` by default so the parity gate sees
the real arithmetic. `SIM_FAST_MATH=1 ./run.sh` switches it on for the future
speed row.

## Modes

| command | what it does |
|---|---|
| `--backend cpu\|metal\|both` | timed frames; one JSON/CSV row per backend |
| `--solver sor\|jacobi` | pressure relaxation variant (default `sor`) |
| `--sample buffer\|texture` | Metal sampling path (default `buffer`) |
| `--validate` | run CPU and Metal from zero for `--frames` and compare fields |
| `--stages` | per-stage timings; Metal stages are serialized, GPU-timestamped |
| `--hash` | print the final field checksum |
| `--dump FILE` | write the final state as a `.tetov` volume |

Defaults: `--dims 48,120,48`, `--runs 5 --warmup 2`, `--frames 8`,
`--iterations 60`, `--sample buffer`, `--solver sor`, `--fps 24`. Relaxation is
`1.7` for SOR and `0.8` for Jacobi unless `--omega` is given.

Bench mode runs `--warmup` unmeasured frames and then `--runs` measured frames.
The Metal path encodes the whole substep into **one** command buffer and waits
once per frame; readback is outside the timed loop. `--stages` deliberately
submits one command buffer per stage and waits between them, but reports the
command buffer's GPU window, so the stage sum (4.66 ms at 48×120×48) is close to
the batched frame instead of the old host-serialized 7.8 ms.

## Benchmark matrix

`bench.sh` sweeps three axes and writes one row per backend/configuration:

| axis | default values |
|---|---|
| grid | `32,80,32`  `48,120,48`  `64,160,64` |
| pressure sweeps | `10`  `30`  `60` |
| solver | `sor`  `jacobi` |
| sampling (Metal only) | `buffer`  `texture` |

The CPU oracle always samples buffers, so CPU rows are labelled `buffer` and are
the reference for both Metal sampling modes. `QUICK=1` reduces the matrix to
`48×120×48` with the `10`/`60` budgets and shorter runs.

Outputs under `results/`:

| file | content |
|---|---|
| `bench_<grid>.csv/.jsonl` | timed rows, all solver/budget/sample combinations |
| `validation.csv` | CPU-vs-Metal parity, one row per solver/sample |
| `stages.txt` | per-stage CPU wall clock and Metal GPU time |
| `summary.txt` | matrix table, best row per grid, parity verdict |
| `summary.csv` | all benchmark rows combined |
| `build.txt` | metallib/host compile timings |

## G1 results

Apple M4, macOS, `-O3`, `-fno-fast-math`, 5 measured frames + 2 warmup per row
unless noted. Frame times are medians.

### Solver and budget at 48×120×48

| solver | sweeps | CPU ms | Metal ms | Metal fps | pressure residual |
|---|---:|---:|---:|---:|---:|
| SOR | 10 | 13.7 | 2.11 | 474 | 0.551 |
| SOR | 30 | 16.4 | 3.16 | 316 | 0.400 |
| SOR | 60 | 22.0 | **4.97** | **201** | 0.342 |
| Jacobi | 10 | 14.6 | 1.36 | 735 | 0.507 |
| Jacobi | 30 | 20.3 | **2.08** | **481** | **0.298** |
| Jacobi | 60 | 30.9 | 2.95 | 339 | 0.226 |

The CPU column reproduces the product-scale numbers (G0: 21.8 ms at 60 SOR
sweeps). `pressure_residual` is the relative L2 residual of the seven-point
operator at the last solve (see below).

### Matched-error comparison

The interesting comparison is not "fewest milliseconds" but "same error, fewer
milliseconds". Jacobi at 30 sweeps already matches or beats SOR at 60 on the
residual, at roughly half the frame time, on all three grids:

| grid | SOR 60 | Jacobi 30 | speedup | residual SOR → Jacobi |
|---|---:|---:|---:|---:|
| 32×80×32 | 2.54 ms | 1.53 ms | 1.7× | 0.282 → 0.271 |
| 48×120×48 | 4.97 ms | **2.08 ms** | **2.4×** | 0.342 → 0.298 |
| 64×160×64 | 10.88 ms | **4.38 ms** | **2.5×** | 0.288 → 0.297 |

The 48 and 64 numbers are stable 9-run medians repeated three times (±1–3%).
Post-projection divergence is essentially unchanged between the two solvers
(`8.05e-3` vs `8.22e-3` at 48), so the difference is in the iteration cost, not
in the physical result. Jacobi at 60 sweeps is 1.5× faster than SOR 60 with a
34% lower residual, if a lower residual is wanted.

**Product parity pass (done).** `tetosim` now has the same selection:
`SmokeSettings::pressureSolver` (`Sor` default, `Jacobi` opt-in) and
`jacobiOmega = 0.8`, exposed as `--solver`/`--iterations` on `teto_graph` and
`teto_scenario` and persisted as `"pressureSolver"` in `GraphDocument`. Jacobi
has a ping-pong path with the same boundary stencil and residual proxy. All 17
product tests pass, native-vs-graph fields match for Jacobi, and a saved Jacobi
document reproduces a byte-identical `.tetov`. Release plume cooks went from
24.2 to 16.3 ms/frame at 48×120×48 and 49.2 to 37.5 ms/frame at 64×160×64.
The default remains SOR/60 pending product sign-off; the visual pass is done
and showed no perceptible difference. G2 runs **one solver on both backends** —
same-solver Jacobi buffer parity is `1.33e-6` scalar / `7.2e-8` velocity, well
inside the `1e-4` gates, so a cross-solver SOR↔Jacobi row would only quantify a
~2% divergence shift we have no reason to accept.

### Texture sampling

Under a stable A/B (9 runs + 3 warmup, repeated three times; the first matrix
run showed a spurious 10% "win") hardware trilinear is **neutral to slightly
slower** at the sizes that matter:

| grid | SOR 60 sweeps | buffer | texture | delta |
|---|---|---:|---:|---:|
| 48×120×48 | 60 | 4.94 ms | 5.00 ms | +1.5% |
| 64×160×64 | 60 | 10.88 ms | 11.10 ms | +2.2% |

The stage profile explains why: sampling gets cheaper, but the once-per-frame
`copy_buffer_to_texture` refresh eats the gain.

| stage (48×120×48, GPU ms) | SOR buffer | SOR texture | Jacobi buffer |
|---|---:|---:|---:|
| advect velocity | 0.254 | 0.171 | 0.287 |
| advect scalars | 0.138 | 0.143 | 0.152 |
| advect flame | 0.088 | 0.072 | 0.099 |
| `texture_sync` | — | 0.143 | — |
| solve (60 sweeps) | 3.881 | 3.883 | 2.240 |
| total (serialized stages) | 4.662 | 4.570 | 3.120 |

Texture is still useful as an opt-in experiment (and it is the path that needs
the looser precision gate below), but it should **not** replace the buffer path
as the default.

### Stage and grid scaling

Serialized stage totals (GPU timestamps) scale as expected: 3.05 ms at
32×80×32, 4.66 ms at 48×120×48, 10.51 ms at 64×160×64 for SOR/60. The solve is
~80–83% of the SOR stage sum at every grid; advection, divergence and boundary
are the rest.

## Parity gates

`--validate` runs both backends from zero for the same frames and compares
density, temperature, flame, and the three MAC velocity components. Each row
carries its own gates, so the buffer and texture paths are judged separately:

| path | scalar relative L2 | velocity absolute RMS | rationale |
|---|---:|---:|---|
| buffer (SOR or Jacobi) | ≤ `1e-4` | ≤ `1e-4` | same arithmetic, fp32 storage |
| texture | ≤ `5e-3` | ≤ `5e-4` | hardware linear filtering rounds differently |

Measured after 24 frames at 48×120×48:

| solver | sample | worst scalar | worst velocity RMS | divergence CPU / Metal | status |
|---|---|---:|---:|---:|---|
| SOR | buffer | 1.25e-6 | 8.9e-8 | 8.122e-3 / 8.122e-3 | ok |
| Jacobi | buffer | 1.33e-6 | 7.2e-8 | 8.083e-3 / 8.083e-3 | ok |
| SOR | texture | 2.01e-3 | 1.08e-4 | 8.122e-3 / 8.121e-3 | ok (texture gate) |
| Jacobi | texture | 1.77e-3 | 1.33e-4 | 8.083e-3 / 8.082e-3 | ok (texture gate) |

The texture path misses the strict `1e-4` gates by design: the error is
hardware filtering precision, not a missing jet or a wrong stencil. The looser
gate keeps it measurable without letting a genuinely broken kernel pass.

`bench.sh` exits non-zero when any validation row is not `ok`, so a wrong fast
kernel cannot turn the suite green.

## Why the pressure residual stalls after frame 1

`pressure_residual` converges cleanly on the first frame (`1.0` → `8e-3` after
60 SOR sweeps) and then stalls near `0.2–0.4` on later frames. That is real, not
a metric bug. Two checks pinned it down:

1. An independent single-threaded reference SOR on the dumped frame-3 RHS and
   pressure reproduces the stall to the digit (`3.396e-1` at the start).
2. Running the same system with **lexicographic** Gauss-Seidel in the reference
   drops the residual to `5.9e-2` in 50 sweeps, while red-black BF-SOR at
   `omega=1.7` barely moves it. The implementation is correct; ordering is what
   matters.

The cause is the open `+Y` boundary: it is a single Dirichlet layer, so the
near-constant pressure mode is only weakly anchored and red-black SOR damps it
very slowly. The mode carries almost no divergence, which is why the physical
divergence RMS (`8.1e-3`) barely changes between 10 and 240 sweeps. So the
residual is reported as a **solver comparison diagnostic**, not as an absolute
convergence gate; parity between CPU and Metal is still required, and the
velocity/divergence fields are the physical gate.

## Measurement notes

- **Two passes, not interleaved rows.** The CPU oracle takes 14–70 ms per frame
  and saturates all cores; running it between Metal rows drops the GPU clock and
  inflates the next Metal median by up to 50%. `bench.sh` runs the CPU pass,
  then the Metal pass, with a 20-frame GPU prewarm.
- **Serialized stages are quiet now.** GPU timestamps removed the submit/wait
  cost from the stage profile. Keep the one-command-buffer-per-frame rule for
  the headline number; use the stage profile for attribution, not for the total.
- **Run-to-run variance is real.** Short rows vary by ±10–20% with clock state.
  Texture claims in this README come from repeated 9-run A/B medians; matrix
  rows are good to ~±15%.

## Layout

| file | role |
|---|---|
| `sim_types.h` | grid/field/MAC types, settings, checksums, `.tetov` writer, shared pressure residual |
| `sim_cpu.cpp/.h` | CPU oracle; worker pool, SOR/Jacobi, fused stage order |
| `sim.metal` | one kernel per stage plus `project_jacobi` and the `_tex` sampling variants |
| `sim_metal.mm/.h` | Metal device, pipelines, buffers, textures, stage encoding, readback |
| `main.mm` | CLI, plume scene, bench/validate/stage modes, CSV/JSONL |
| `run.sh` | compile `sim.metallib` and `simbench` |
| `bench.sh` | G1 matrix + validation + stage profile + summary |
| `summarize.py` | tables, per-mode parity verdict (non-zero on a failed gate) |

`build/` is ignored by the repository `.gitignore`. `results/` keeps the last
matrix so a change can be compared without re-running everything.

## What this does not cover yet

- **One substep per frame.** The lab calls the solver once per 1/24 s, matching
  `Scenario`; CFL substepping is not modeled.
- **Dense grid only.** No active-tile mask, sparse VDB, shaping, or graph
  traversal; those are G3.
- **Product backend seam is G2.** `tetosim` now exposes `--backend cpu|metal`
  in `teto_graph`/`teto_scenario` and runs the same solver on both backends with
  `1e-4` field parity. This lab remains the reference implementation; the
  product path adds one upload/download per frame and keeps sources, burn and
  shaping on the CPU.
- **fp32 only.** Pressure is double on the CPU and float on the GPU; fp16 and
  fast-math rows are still open.
- **No preconditioned solve.** Jacobi vs SOR is measured; CG/multigrid are the
  next algorithmic step, not a tuning knob.

## Bug found on the way

The first pool implementation could return from a job while a worker was still
about to enter (or was inside) the job body. The next job then overwrote
`m_job`, and the straggler called a destroyed `std::function`; in practice it
deadlocked the CPU oracle roughly 70% of the time at 40 frames. The pool now
waits for a per-job acknowledgement from every worker before returning. The
same race was present in `tetosim/src/core/Parallel.cpp` and was fixed there
too.
