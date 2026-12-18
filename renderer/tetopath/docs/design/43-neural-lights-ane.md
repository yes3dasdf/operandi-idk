# 43 -- Neural lights on the coprocessor (ANE) -- agent execution brief

**Status:** in progress 2026-12-12. The NRC knob contract and CPU-oracle MLP
(S2a) have landed with the cache off by default; the light-sampling vote
backend (S1, S1a+S1b) has landed with `uniform` still the default; the ANE
inference slice (S3) is not started.
**Owner of the feature:** light sampling and the indirect-radiance cache
(`the external observation archive (ai-lights)/README.md` section 2-section 5 is the evidence base).
**Sources:** `the external observation archive (ai-lights)/README.md` (+
`ai_light_evidence.csv`), `the external observation archive (apple-ai-stack)/README.md`
(platform findings F1-F17 and the experiment menu T1-T10), `the external observation archive (apple-silicon-kernel)/README.md`
(row 10), `the external observation archive (spectral-kernel-diff)/README.md` (rows
`light tree`, `neural radiosity cache`), `32-integration-todo.md` section 7 (I5),
`34-overhaul-phase-plan.md` (OV sequencing), `28-lighting-lab.md` (light model
and rigs), `37-denoise-algorithm.md` (the "accelerator, never a quality gate"
rule this page inherits), `../architecture/03-kernel-controls.md` (knob
registration), `include/tetopath/shader_contract.h`, `src/gpu/kernels.metal`,
`src/gpu/device.mm`, `src/core/render.cpp`, `src/core/settings.cpp`,
`src/core/lighting.cpp`, `build.sh`.

---

## 0. How to read this page

This page is written to be executed by a coding agent with no prior context.
It is not a wish list: every slice below names the files to touch, the change,
and a gate that decides whether the slice ships. **Do not skip a slice, and do
not start a slice whose predecessor's gate has not passed.** If a gate fails,
record the failure in this page (section 9) and stop; do not "fix" it by loosening a
test.

Read first, in this order: `../README.md` (docs rules), `PROJECT.md` section build,
`28-lighting-lab.md`, then the `ai-lights` deep dive. Everything in that deep
dive is structural evidence about a reference product; nothing in it may be
copied into `docs/` as vendor text, and no vendor model, weight file, or
disassembly enters this repository.

---

## 1. What "neural lights" actually means here

The name is misleading in the reference product and the plan must not repeat
the marketing:

| Piece | Is it a neural network? | Where it runs today (reference) | Where it runs in tetopath |
|---|---|---|---|
| **AI light** -- per-node light importance votes + double-buffered pick CDF | **No.** Accumulator + EMA + CDF rebuild. Statistics. | GPU compute passes + host rebuild | GPU (section 4) |
| **NRC** -- small MLP irradiance cache probed during path marching | **Yes** (~10-20 k params, fp16) | MPSGraph **on the GPU** | GPU first (section 5), **ANE second** (section 6) |
| **AI denoiser** | Yes | separate post module | out of scope, `37` v2 |

So the feature has two halves, and only the second is neural:

1. **Light importance sampling** -- the honest, cheap, high-value half. No NN,
   no accelerator, no colour-instability risk.
2. **NRC inference on the Neural Engine** -- the half that earns the phrase
   "using the coprocessor", and the only place the ANE has any business in a
   path tracer.

The reference's own on-device ML runs in MPSGraph on the GPU (its buffer
contract carries an MPSGraph-shaped zero-offset requirement), leaving the ANE
unused. That gap is the whole justification for section 6. It is also the reason section 6
is last: the differentiator is only worth having once the GPU path exists and
has numbers.

---

## 2. Non-goals (record them, do not negotiate them)

- **No placebo toggle.** `32-integration-todo.md` section 7 and `TODO.md`'s decision
  gate both forbid a persisted boolean that changes nothing. The "neural
  coprocessor (experimental)" switch appears only after section 6 passes its gate,
  and it selects between *real* arms (`gpu` | `ane`), not between "on" and
  "nothing".
- **No ANE in the transport hot loop.** Scatter writes, atomics, and the
  per-bounce light pick cannot move off the GPU. Transport stays Metal.
- **No training on the ANE.** Optimizer state and target assembly need GPU
  atomics. Inference only.
- **No learned denoiser** in this page. `37` ships optional OIDN in Stage 1 and
  needs no NN.
- **No new dependency on MPSGraph for our own path.** It is a *comparison
  arm* in section 7, never a link-time requirement.
- **No test anywhere in the repo may gate correctness on the cache or on the
  ANE arm.** Same rule as `37`: an accelerator is measured, never trusted.

---

## 3. Current state of the code (verify before changing anything)

| Concern | Where it lives now |
|---|---|
| Transport entry point | `render_sample` in `src/gpu/kernels.metal` (`kTransportEntry`, `shader_contract.h`) |
| Analytic + triangle light sampling | `sample_light_at()` (`kernels.metal`, ~L1391); `tri_light` bound at index 17, consumed ~L1620/L1887/L1973 |
| Light table -> buffers | `build_tri_light()` in `src/gpu/device.mm` (~L1587), bound ~L2196-L2197 |
| Binding contract + count | `enum class TransportBinding` and `kTransportBindingCount = 22` in `include/tetopath/shader_contract.h`; validated by `check_binding_table()` (`device.mm` ~L558) and `tests/shader_contract.cpp` |
| CPU oracle | `cpu_sample_light_at()` in `src/core/render.cpp` (~L1514); light-table build ~L2290 |
| Knob definitions + form I/O | `KnobDef::add(...)` table in `src/core/settings.cpp` (~L82-L110 region); `KernelForm::read/write` |
| Light scene model | `src/core/lighting.cpp`, `docs/design/28-lighting-lab.md` |
| Build/link | `build.sh` (`CORE`, `METAL_FRAMEWORKS`, per-test `link` lines, `TETO_APP` seam) |

Two pre-existing details worth fixing while you are in there, in separate
commits: `src/core/lighting.cpp` header comment cites `docs/design/27-lighting-lab.md`,
which does not exist (the page is `28-lighting-lab.md`); and
`kTransportBindingCount` is duplicated as a literal in `tests/shader_load.cpp`
and `tests/shader_contract.cpp` -- keep both in sync when section 4.1 adds bindings.

---

## 4. Slice S1 -- light importance votes (GPU, no NN)

This is the deliverable that would ship even if the ANE work never lands.

### 4.1 Data contract

Add three bindings, appended after `CausticNext` so no existing index moves:

```text
LightVotes   float[light_count]        // EMA of observed luminance per light
LightPickCdf float[light_count + 1]    // prefix sum, double-buffered
LightVoteObs uint/lum pairs, compact   // per-launch observations
```

Keep `kTransportBindingCount` a single source of truth and update the two test
expectations in the same commit.

### 4.2 Kernel work

- Transport: after the existing light pick, append `(light_id, luminance)` to
  the compact observation buffer for the current `fc`.
- New small kernel `light_update_votes` between transport and resolve:
  `vote[i] = mix(vote[i], obs[i], strength)`, then rebuild the prefix-sum CDF
  into the **write** buffer while transport keeps reading the **read** buffer.
  Swap after the pass. This is the same double-buffer discipline the photon
  bucket map already follows (`36-refractive-caustics.md`).
- Sampling: keep uniform picking as the default. Pick from the CDF only when
  the light count is above a threshold chosen once on the host (not a
  per-sample branch), so small scenes stay bit-identical to today.

### 4.3 Knobs (exact names, registered in `settings.cpp`)

```text
light.sampling            enum    uniform | ai        default uniform
light.ai_update           bool    on | off            default on
light.ai_update_strength  percent 0.25, range (0,1]    smaller = more stable
```

`uniform` must remain the default until S2's measurement says otherwise; a
knob that silently changes every golden image is not acceptable.

### 4.4 Gate S1

- `./build.sh` clean; `tests/lighting_smoke.cpp` extended with a vote-EMA unit
  test (deterministic, no GPU).
- `build/gpu_parity` passes with `light.sampling = uniform` **and** with `ai`
  on the same scene at equal spp, within the existing parity tolerance.
- Golden scenes with < 16 lights are byte-identical between the two modes.
- No change to any existing golden image with the default knob value.

> **2026-12-08 implementation note — binding ceiling.** This section predates
> O4: the transport's direct buffer table is now full (31 indices, 0..30),
> with `OslResources` at 30 already consolidating resources for the same
> reason. S1 therefore cannot append `LightVotes`/`LightPickCdf`/`LightVoteObs`
> as direct bindings without moving an existing index. The slice packs its
> state into the existing consolidated argument buffer (new ids 71+), keeping
> `kTransportBindingCount = 31`, and ships in two gates:
>
> - **S1a** — portable vote core (bounded integer-binned observation ring,
>   float EMA, prefix-sum CDF rebuild), the three knobs, the CPU oracle, and
>   the `lighting_smoke` unit gate. The Metal backend names `ai` as
>   unsupported in this stage rather than ignoring it.
> - **S1b** — the Metal transport path (ring writes after NEE, the small
>   `light_update_votes` kernel, CDF-based `select_light`) and the
>   `gpu_parity` ai gate above.
>
> Default `uniform` stays bit-identical in both stages. The observation ring
> is bounded; the CPU keeps exact per-light sums, and the Metal transport
> (S1b) records ring overflow in stats rather than hiding it.

#### S1a landed (2026-12-08)

`include/tetopath/light_votes.h` is the portable vote core: exact per-light
integer sums plus a bounded `(light id, qlum)` ring (capacity 65,536, counted
pressure), luminance quantized at 1/1024, a float EMA, and a normalized
prefix-sum CDF rebuild with a "keep the power CDF when every vote is dark"
fallback. The CPU transport votes on the
geometry/visibility-weighted NEE contribution before the pdf division, updates
after a four-sample warm-up batch, and reports `light.sampling`,
`light_vote_updates`, `light_vote_observations`, and `light_vote_dropped` in
`RenderStats`. `settings.cpp` registers the three knobs and `render.cpp`
validates them; `lighting_smoke` covers the deterministic EMA/CDF unit cases,
the 16-light threshold, a byte-identical <16-light render, and a 16-light
render that reports one update. `settings_smoke` grew to 24 knobs / 23 writable
/ 22 linked-aware. The Metal backend rejects `light.sampling = ai` by name
until S1b, and the CLI routes `ai` to the CPU oracle like `nrc.enabled`.
Default `uniform` changes no existing image.

#### S1b landed (2026-12-12)

The Metal transport fills the same bounded vote ring: after NEE the kernel
appends quantized `(light, qlum)` pairs through the consolidated argument
buffer (`OslResources` ids 71/72, because the direct binding table is full),
gated by `Frame.sdf.y`. The host folds each completed batch's ring into the
shared EMA (`light_votes.h`) and rebuilds the CDF in place in the resident
light buffer between batches. This replaces section 4.2's separate
`light_update_votes` kernel and double-buffered CDF: an `ai` render already
serializes every pass (commit + wait, so the ring is host-visible), which
makes the host fold the synchronization point — no dispatch can race the
rebuild, and no extra kernel launch is spent. If `ai` batches ever pipeline,
the fold moves into a kernel behind the same boundary. Repeated updates
landed with S1b: the first rebuild is the shared 4-spp warm-up boundary on
both transports, then each `kLightVoteBatchSpp` (4) batch rebuilds again
while `light.ai_update` is on; with it off the CDF freezes after the first
rebuild (collection stops, stats still name `ai`). The CLI `bench` and
`render` verbs no longer force `ai` onto the CPU oracle. Gates:
`gpu_parity` runs `ai` at 8 spp (one rebuild), at 16 spp (three rebuilds,
CPU/GPU agreement) and frozen (one rebuild), and `lighting_smoke` pins the
repeated-update count (3 at 16 spp) and the frozen semantics on the CPU
oracle. Default `uniform` changes no existing image.

---

## 5. Slice S2 -- NRC on the GPU (the baseline the ANE must beat)

### 5.1 Shape

Positional/multiresolution encoding of the probe point (+ normal, direction,
roughness, features) -> width-64 MLP -> (radiance RGB, direct L, confidence).
~10-20 k params, fp16. Implement as a **plain Metal kernel family**, not
MPSGraph: a 4x64 GEMM chain with `half4` FMA is already in budget for this GPU
and keeps the transport contract in one place.

### 5.2 Work items

1. Three knobs, matching the reference product's public settings exactly
   (`ai_light_evidence.csv` rows 7-8):
   `nrc.enabled` bool, default **off**; `nrc.warmup_spp` int, default 64;
   `nrc.online_training` bool, default **off**. The three states map to
   `nrc_mode`: off, warm-up (train then freeze), and online. Online training
   stays off by default and is labelled unstable in the UI string -- the
   reference's own guidance, and its behaviour is reproducible. `S2a` lands
   the knob contract and the CPU-oracle cache; the Metal backend rejects an
   enabled cache loudly until `S2b` ports the MLP to a compute kernel.
2. Transport: behind a function-constant `nrc_train`, record suffix radiance
   and throughput at the last diffuse bounce into the existing RNG discipline
   (no new RNG stream; reuse the pass LCG state exactly as the reference's
   `_TrainLcgStateBuffer` shape implies).
3. Training kernel: target assembly + Adam on GPU, weights in a named buffer
   (never baked into a PSO).
4. Inference kernel: probe -> features -> MLP eval -> `(direct L, end radiance)`,
   consumed by transport on the next pass only.
5. Film blend: a per-pixel factor between cache and converged radiance, so
   turning the cache off mid-render converges rather than popping.

### 5.3 Gate S2

- Cache off => every existing golden unchanged, bit-for-bit.
- Cache on, same spp budget: wall-clock improves, or the slice is reverted
  (record the number in section 9 either way).
- A dedicated `tests/nrc_smoke.cpp` checks the buffer contract and the
  encoder/target shapes **without** asserting image quality.
- Colour-instability check: rendered variance across seeds stays inside the
  existing quality gate from `22-pre-denoise-quality.md`; if it does not,
  online training stays default-off and the finding is written down here.

---

## 6. Slice S3 -- inference on the ANE (the actual coprocessor slice)

Only start after S2's gate passes and its latency numbers are recorded.

### 6.1 Why only inference

The ANE is good at dense fp16 matmuls, static shapes, big batches, no atomics.
The NRC *inference* is exactly that. Everything else in this pipeline (suffix
scatter, vote atomics, the light pick) is the opposite and stays on the GPU.

### 6.2 Work items

1. `src/gpu/nrc_ane.mm` -- an Objective-C++ wrapper exposing only:
   `bool available()`, `void configure(width, height, batch)`, `void eval(inBuf, outBuf)`.
   It builds an `MLProgram` (`MLModelConfiguration.computeUnits = .cpuAndNeuralEngine`,
   fp16, static batch), compiled once at first use, cached by shape.
2. Zero-copy: the wrapper must take the same `MTLBuffer` the Metal inference
   kernel reads (a `CVPixelBuffer`-free path via `MLMultiArray` over a shared
   allocation, or a copy -- measure which). The reference's zero-offset string
   documents the trap; do not trip it silently: if a copy is needed, the
   latency number in section 7 must include it.
3. Selection is an **environment variable, not a UI control** in this slice:
   `TETOPATH_NRC_BACKEND=gpu|ane`. Rationale: `32-integration-todo.md` section 7
   forbids a toggle without a backend, and this is the backend. The UI switch
   is S4, gated on section 7.
4. Fallback is loud, never silent: if the ANE is unavailable or the batch
   shape mismatches, log one line and use the GPU path.

### 6.3 Gate S3

- `TETOPATH_NRC_BACKEND=ane` and `=gpu` produce the same cache within fp16
  tolerance on the same probes (hash-compare the feature batch, tolerance on
  the MLP output).
- With the cache off, the binary links and renders identically **without**
  CoreML present at runtime (weak-link / availability check).
- No new link-time requirement for the CLI: the CoreML framework is linked in
  the app target only.

---

## 7. Slice S4 -- the measurement that decides everything

Three arms, same scene, same spp budget, same camera, three runs each:

| Arm | What it is |
|---|---|
| A | GPU MLP kernel (S2) -- the reference point |
| B | MPSGraph on GPU -- what the reference product does; **comparison only**, never shipped |
| C | `MLProgram` on ANE (S3) |

Record per arm: latency per pass, wall spp/s, **joules** (`powermetrics`),
cache PSNR vs a converged reference, and the seed-variance metric from S2.

**Decision gate.** Ship the ANE arm -- and only then add the
"neural coprocessor (experimental)" control -- if C wins the **progressive
interactive** tier (where pass cadence dominates) at equal visual tolerance.
If C wins only on the final-render tier, or only on power while losing wall
clock, the honest outcome is: keep `TETOPATH_NRC_BACKEND`, keep the knob
hidden, and say so in section 9. A power win with no interactive win is a footnote,
not a feature.

---

## 8. Rules for the executing agent

1. **Docs stay true.** Every landed slice updates this page's section 9, the
   `docs/README.md` index row, `32-integration-todo.md` section 7, and `TODO.md`.
   A slice that changes behaviour without updating these is not done.
2. **No new UI control** unless it changes the rendered image or reports
   honestly that no backend exists (`TODO.md`, cross-cutting rule).
3. **Style** per `41-teto-cpp-style.md`: Teto naming, `clang-format`, teto
   boundary rule. New files get the same header comment shape as their
   neighbours.
4. **Shaders fail the build, not the run.** MSL compiles at build time; a
   binding added to `kTransportBindings` without a matching `setBuffer:` is a
   build/test failure by design -- do not route around `check_binding_table()`.
5. **One slice per commit series**, gate output pasted into section 9. Never bundle
   S3 with S2: the whole point of the ordering is a comparable baseline.
6. **`third_party/` is read-only** except `MaterialX` build plumbing already
   handled by `build.sh`. No models or weights are added to the repo; the MLP
   weights are generated at runtime, not committed.
7. **No vendor identifiers.** Light-tree, NRC, and AI-light buffer names in
   this repo are ours; the observation set is the only place vendor vocabulary
   appears, and only as structure.

### Verification commands

```sh
./build.sh                                     # shader + core + tests
build/lighting_smoke                           # light model + vote EMA
build/nrc_smoke                                # NRC knob + MLP contract
build/gpu_parity                               # GPU vs CPU oracle
build/shader_contract_smoke build/shader_load  # binding contract
build/progressive_quality                      # quality gate (S2/S3)
./tests/golden_smoke.sh                        # goldens (cache off => unchanged)
TETOPATH_NRC_BACKEND=ane build/render_smoke    # S3 arm, must fall back loudly
```

---

## 9. Results log (append, never rewrite)

| Date | Slice | Scene / command | Numbers | Verdict |
|---|---|---|---|---|
| 2026-10-30 | S2a | `build/nrc_smoke`; demo scene 32x24, 2 spp, warm-up 1 | 27 checks passed; warm-up produced training samples, the post-warm-up sample queried the cache, every pixel finite | landed: knob contract + CPU-oracle MLP; Metal rejects an enabled cache loudly. Golden images and the S2 GPU baseline are still open. |
| 2026-10-30 | S2a+ | `build/nrc_smoke`; demo 4x4, 2 spp, warm-up 1; `tests/golden_smoke.sh` | 31 checks passed; a partial warm-up batch is flushed into one optimizer step, and the first post-warm-up probe queries the trained cache; goldens 3/3 unchanged with the cache off | global warm-up: every pixel's warm-up samples are traced and trained before any pixel queries (was per pixel). Cache-off images stay bit-identical. |

Keep failed gates here with their numbers. A failed gate that is deleted is a
lie; a failed gate that is recorded is a design decision with evidence.

---

## 10. Open questions

- **Light-tree vs flat votes.** `ai-lights` section 2 proposes a hierarchical tree;
  S1 as written ships flat per-light votes (simpler, no host tree builder).
  The tree earns its keep only above a few hundred lights -- measure the scene
  sizes Teto actually renders before building it.
- **Binding ceiling for S1 (resolved 2026-12-08).** The direct transport table
  is full, so the vote state rides the existing consolidated argument buffer
  (ids 71+) instead of three new bindings; see the note in §4.4. S1 is staged
  S1a (portable core + CPU) → S1b (Metal transport) because the kernel path
  cannot be gated without both.
- **Vote metric (S1a decision).** Votes are the per-light mean of the observed
  NEE contribution luminance (throughput × Le × geometry / pdf), not the
  light's emitted luminance. Emitted luminance would equal the existing power
  table and make the feature a placebo; the contribution mean reacts to
  occlusion and material response. Observations are quantized into a bounded
  `(light id, qlum)` ring so the EMA inputs are integer and the CPU/Metal
  vote inputs stay comparable.
- **Where the vote update runs** relative to the adaptive-sampling gate: one
  extra full dispatch per pass may be cheaper than folding it into resolve.
- **NRC warm-up ordering (resolved 2026-10-30).** The camera pass now runs two
  phases: every pixel traces its warm-up samples first (training the cache),
  the partial batch is flushed, and only then does the query phase start. This
  is the global prepass the S2a note asked for without a full sample-major
  rewrite, and it does not change the knob contract. With the cache off the
  first phase is empty, so the loop stays pixel-major and goldens are
  bit-identical.
- **Does the cache belong in the film or beside it?** S2 assumes a per-pixel
  blend factor; the alternative (cache contributes only to indirect probes,
  never to film) is simpler and matches the reference's inference contract more
  closely.
- **Batch shape on the ANE.** `widthxheight/4` probes per pass is a guess; the
  real number depends on progressive tile size and is a section 7 measurement.
- **fp16 vs fp32 on the GPU baseline.** The comparison is only fair if S2 runs
  the same precision as S3; confirm before recording arm A's numbers.
- **`28-lighting-lab.md` link drift** in `lighting.cpp` (cites `27-`) -- fix in
  a standalone commit so it does not ride along with a feature diff.
