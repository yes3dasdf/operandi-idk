# 34 — Render-core overhaul phase plan

**Status:** OV0–OV3 landed and verified 2026-10-29 (see §4.0, §4.0a, and
§4.0b). OV4 landed in two slices on 2026-10-29: specialization (§4.0c) and
hardware image textures (§4.0d). OV3.5 landed in v1 on 2026-10-30 (§4.0e) and
was completed by OV3.5b on 2026-11-02 (§4.0f: environment photons, furnace
energy gate, direct-only de-dup, radius sweep) and OV3.5c (§4.0g: per-batch
caustic map lifetime). OV6/R1 landed 2026-11-03 (§4.0h: device display handoff
into the shell command buffer) and OV6/R2 landed 2026-11-09 (PF6 in
`design/64`: the energy family + uniform-mask CA on the same command buffer),
completed by PF8 (Vignette and the procedural CA mask pin on that chain);
the remaining OV6 items are region rendering and GPU AOV resolve. F3 internal
film resolution landed
2026-11-03 (§4.0i: `film_scale` 1/2/4 with output-extent display and AOVs). F4
output upsampling landed 2026-11-04 (§4.0j: `DisplayUpsampler` none/linear/
MetalFX, display-only). OV5 is deliberately deferred to last
(`36-refractive-caustics.md`).
**Sources:** `../../bench/README.md`, `../../bench/FINDINGS.md`,
`../../bench/RECOMMENDATIONS.md`, `../../bench/THINGS_TO_AVOID.md` (the
Apple-Silicon path-tracer lab and its audit); `30-gpu-compute-optimization.md`
(compute workstreams A–E); `21-kernel-shader-load.md` (K0–K4, manifest,
specialization); `22-pre-denoise-quality.md` (raw-film quality contract);
`23-progressive-publish.md` (landed publish cadence); `29-osl-gpu-compiler.md`
(OSL runtime); `07-parity-roadmap.md` (gate method); `src/gpu/device.mm`,
`src/gpu/kernels.metal`, `include/tetopath/shader_contract.h`.

**Decision:** the bench lab settles the architectural question this project has
been carrying: **one fused megakernel over hardware ray tracing, with inline
shadow rays, is the production shape.** tetopath already has the fused loop; it
does not have hardware traversal, compact geometry, or a light model that scales
past 16 lights. The overhaul is therefore a traversal-and-data-layout overhaul,
not a scheduling rewrite. Wavefront and split-shadow designs are explicitly not
production targets; they stay available only as measured experiments (and, for
OSL `trace()` programs, as a conditional escape hatch).

This page owns the **order**. `30-gpu-compute-optimization.md` remains the
detailed contract for the host/GPU boundary, memory, specialization, sampling,
and OSL; where the two disagree on sequencing, this page wins and doc 30 carries
a pointer here.

---

## 1. What the lab actually established

Measured on a Mac mini (M4, 10 cores, 16 GB), macOS 26.7.2, Metal 27.1, at
640×360, 2 spp, 3 bounces, seed 7, three interleaved repeats of the full matrix:

| Result | Evidence | Consequence for tetopath |
|---|---|---|
| Fused megakernel + hardware RT + inline shadows wins every lab scene | 0.815–1.199 ms; **2.45–6.33×** faster than the same kernel on software traversal | Keep the fused transport. Make hardware traversal the first structural change. |
| Wavefront is not competitive | 4.85–6.44 ms hardware; 0.32–1.07× of mega/sw | No production wavefront. Do not spend a phase "fixing" it. |
| Split shadows lose | Hybrid/hw split is 1.43–1.54× slower than hybrid/hw inline | Keep inline NEE shadows. No shadow pass, no shadow queue. |
| Adding stages costs a large gap | 36–57% of a hardware-RT frame was outside the timestamped kernels | Do not add dispatches/stages hoping for parallelism. Profile the fused kernel instead. |
| Per-hit memory dominates the traversal record | The lab's `Tri` is 48 B + 32 B metadata; its BVH node is 32 B | tetopath's 192 B `Tri` and 48 B `Node` are the next measurable cost after traversal. |
| Scheduling knobs are not free wins | `--spd` had no consistent win; tile shape helped at 320×180 and hurt at 640×360; 64 vs 128 threads was scene-dependent | Sweep interleaved per scene; keep defaults until a win repeats. |
| Absolute GPU time is not stable across sessions | Same binary/config: 1.01 ms vs 1.86–2.02 ms, no code change | Every claim needs a prewarm, interleaved repeats, and same-session ratios. |

What the lab does **not** prove:

- Absolute milliseconds for tetopath's scenes, materials, or OSL workloads.
- That hardware and software intersection are bit-identical. They are not:
  the lab matches them with PSNR (worst 95.88 dB GPU-vs-CPU, 95.40 dB
  architecture-vs-mega-sw, MAE ≤ 6×10⁻⁶), not hashes.
- That a lab-only fixture (analytic sphere/plane, Cornell room) predicts the
  cost of tetopath's mesh, texture, dispersion, and subdivision paths.
- That a single optimization is additive. The lab's speedup already includes
  its compact layout and hardware intersector; do not quote it as a target for
  one change.

Treat every number above as context, not a promise. tetopath targets are marked
`unverified` until measured on this tree.

---

## 2. Current gap

| Area | tetopath today | Lab evidence | Overhaul target |
|---|---|---|---|
| Traversal | Software Möller–Trumbore over a flattened BVH; no Metal acceleration structure | Hardware RT removes the dominant cost; fused + hardware wins every scene | One primitive acceleration structure, built from the same baked triangles; software BVH retained as the test oracle |
| Geometry record | `Tri` = 192 B, loaded whole per leaf test; `Node` = 48 B; `order[]` adds a dependent load | 48 B geometry + 32 B metadata; 32 B node | Split geometry/shading; remove the indirection; quantize/widen the node only after measuring |
| Scheduling | One fused `render_sample` thread per pixel, 4 spp per dispatch, 16×16 threadgroup | Fused loop wins; occupancy/tile are scene-dependent | Keep fused; measure state size, threads, tiles, spp batching; adopt only repeatable wins |
| Shadows | Inline in the fused loop for sun/analytic lights | Inline beats split by 1.43–1.54× | Keep inline; make hardware any-hit work without breaking fake-shadow/alpha semantics |
| Lights | `Light lights[16]` inside a 2432 B `Frame`; 16-light ceiling | Light records with CDF selection scale; many-light fixture is first-class | Device light buffer + count + CDF/BVH; no fixed array; MIS/NEE for area and environment |
| Bindings | 15 direct bindings; feature bits are runtime branches; one PSO | Specialization reduces branches/registers; the lab did not need argument buffers at this scale | Function-constant variants per validated `ShaderKey`; argument buffers only when counts demand it |
| Publish | Wall-clock cadence, in-flight cap, host film copy at boundaries (doc 23) | Lab measures kernel time, not publish | Leave the landed cadence alone; do not use publish wins to claim kernel wins |
| Measurement | `gpu_parity` + smoke suites; no repeatable performance matrix in-tree | Prewarm + interleave + repeat is the only trustworthy method | `tools/gpu_bench.sh` contract with raw JSONL and device/toolchain metadata |
| Correctness | CPU oracle, 908 `gpu_parity` checks, per-case mean limits | Both estimators were wrong together once; agreement is not correctness | Golden SW hashes, physical-invariant BSDF tests, CLI negative tests, BVH/AS audit |

The current CPU/Metal comparison is a **mean-absolute-channel** gate
(`07-parity-roadmap.md` §2–§3), not a PSNR gate. Keep that for semantics. Add a
separate hardware-vs-software intersection gate; do not reuse one number for
both jobs.

---

## 3. Scope and invariants

**Stays:** the scene document and graph, host plan resolution, material/texture
tables, AOV contract, post stack, supervisor lifecycle, CLI/output policy,
CPU-oracle semantics, and the docs-first gate rule.

**Changes:** the traversal backend, geometry and acceleration-structure layout,
frame/light layout, the hot kernel's state and specialization, and the binding
surface where it grows.

**Does not change:** the image unless a phase says so. Every phase that changes
pixels (MIS, filtering, hardware barycentrics) ships its own baseline reset and
a visible reason in `PROJECT.md`.

**Not adopted:** a production wavefront/hybrid scheduler, split shadow passes,
shadow maps, screen-space contact shadows, cached light-leak buffers, a
denoiser inside the quality gate, neural/AI sampling, or a second GPU backend.
These are already refused in doc 30 §9–§10 and doc 14 §13; this page keeps the
refusal.

---

## 4. Phases

| Phase | Outcome | Primary metric |
|---|---|---|
| OV0 | A trustworthy baseline and the correctness gates the lab proved are missing | reproducible JSONL |
| OV1 | Hardware traversal + compact geometry; software BVH becomes the oracle | ms per fixture, bytes/traversal |
| OV2 | Fused loop state/occupancy tuned from interleaved sweeps | registers/spills, ms |
| OV3 | Light buffer + NEE/MIS; no 16-light ceiling | ms vs light count, convergence |
| OV3.5 | Opt-in caustic photon map through the glass/Fresnel/Abbe state machine | caustic variance/bias, map build ms |
| OV4 | Function-constant variants, per-PSO threadgroup, hardware textures | compile ms, ms |
| OV6 | Publish handoff only where the host is still the bottleneck | publish ms |
| OV5 | OSL Stage A fused; Stage B wavefront only if measured (last) | compile/hit ms |

### 4.0 Landed 2026-10-28 (OV0 + OV1)

OV0 and OV1 shipped together because the compact geometry and the hardware
structure share the same flattening pass and the same golden set.

**Current position (verified 2026-10-30):**

| Phase | State | What that means in this tree |
|---|---|---|
| OV0 | landed | Benchmark harness, golden software hashes, CLI negative suite, BVH audit, and a dated immutable baseline. |
| OV1 | landed | Hardware traversal on a retained primitive acceleration structure, compact geometry, AS reuse, and HW-vs-SW + lifecycle gates. |
| OV2 | landed | Compact live `Hit` state (112 → 80 B), on-demand object-space/rounded-edge derivation, no 128 B `TriShade`/`Light` copies, and a measured scheduling sweep. No new dispatch default was adopted. |
| OV3 | landed | `Frame` no longer carries 16 lights (2432 → 384 B). A host-built CDF table of analytic and emissive-triangle lights feeds NEE/MIS in both backends; the 16-light ceiling is gone. |
| OV3.5 | landed | Opt-in caustic photon map on the CPU oracle and `trace_caustic_photons` on Metal, with explicit emitter de-duplication and CLI/app knobs. OV3.5b (§4.0f) adds environment photons, the white-furnace energy gate, the direct-only de-dup case, and the radius sweep. OV3.5c (§4.0g) rebuilds the Metal map per progressive batch with a batch-derived seed. |
| OV4 | landed | Per-key function-constant PSOs, a per-entry variant cap, compile-ms stats, per-PSO threadgroup shapes, and hardware `MTLTexture` sampling through an argument buffer. The CPU manual bilinear path is the oracle. |
| OV6 | handoff + post chain landed | `display_film` + the shell command-buffer tail (§4.0h) and the PF6 energy/CA chain (`design/64`). Denoise/hot pixels/clamp, region blends, and AOV resolve stay on the host; the doc 23 cadence is unchanged. |
| OV5 | deferred to last | `.oso` reader, typed IR, and MSL emitters landed (OSL `osl_<role>_<hash>`, node graph `tp_<role>_<hash>`); the linked runtime is deferred. `29-osl-gpu-compiler.md` is the contract, and no interpreter/opcode VM is part of it. Runs after the publish handoff. |

- `tools/gpu_bench.sh` + `tools/gpu_bench_summary.py`: prewarm, interleaved
  `hw`/`sw` repeats, immutable JSONL + `meta.json`, and an AS-reuse column.
  First in-tree baseline: `bench/tetopath_results/2026-10-28-ov1/`.
- Golden software hashes (`tests/golden_smoke.sh`,
  `tests/golden_software.json`) plus a determinism repeat that changes only
  `--runs` and requires the same image.
- CLI negative suite (`tests/cli_smoke.sh`), already present, kept in the gate.
- BVH audit (`tests/bvh_audit.cpp`, `audit_bvh`): child indices, parent/child
  bounds, leaf ranges, duplicates, escaped primitives, and leaf containment,
  with five corruption cases so the gate can fail.
- Hardware traversal (`TraversalMode::kHardware` / `kAuto`) on one retained
  primitive acceleration structure. `kSoftware` stays as the oracle;
  `TETOPATH_TRAVERSE` is the harness hook. A device without hardware RT errors
  on an explicit hardware request instead of falling back silently.
- Compact GPU geometry: `TriGeom` 48 B (positions only; the geometric normal is
  derived), `TriShade` 128 B, `Node` 32 B with 24-bit start / 8-bit count, and
  buffers emitted in BVH leaf order so `order[]` is gone.
- AS retention keyed by a position-stream hash: progressive publishes and
  benchmark runs reuse it; `RenderStats::as_reused` and `as_build_ms` report
  which happened.
- `gpu_parity` gained a hardware-vs-software traversal case and an AS-reuse
  case (second render must report `as_reused`, zero build time, bit-identical
  image) and an AS lifecycle case (a unique geometry must build, report a
  nonzero build time, then reuse with a zero build time and a bit-identical
  image). 672 checks.

**Correctness finding — BVH builder fix.** The audit found a pre-existing
defect: `Mesh::build_bvh()` resized the node array and then used `nodes.size()`
as the left-child index, so a split could point past the end and collide with
the next subtree. Some meshes still produced a reachable tree with orphan
nodes, which is why the existing golden fixtures did not change; others lost
or shared geometry. The builder now allocates both children contiguously
before recursing. This is a correctness fix, not an estimator change, and the
golden software hashes were **not** reset because the three golden fixtures
(`demo`, `materials`, `runtime/imported1.mrx`) were already reachable under the
old builder. The pre-change lab baseline and the new in-tree baseline are both
kept; no earlier artifact was overwritten.

### 4.0a Landed 2026-10-28 (OV2)

**Goal:** shrink the fused loop's live state and make scheduling a measured
choice rather than a guessed constant.

**State shrink (image-identical):**

- `Hit` is 80 B instead of 112 B. Position, object-space position, and the
  rounded-edge normal are derived from the hit triangle and barycentrics on
  demand instead of being carried (and re-initialized) every bounce. The
  analytic plane's exact `y` rides in the mesh-only barycentric slot with
  `tri = -2`, preserving the y = 0 checker parity.
- `set_mesh_hit`, `eval_shading_normal`, and `detail_tangent_frame` read
  `TriGeom`/`TriShade` through `device const &` instead of copying 48/128 B.
  The light loop reads `f.lights[li]` by `constant const &` instead of copying
  128 B per light per bounce.
- `make_hit()` initializes only `hit` and `t`; hit writers fill the rest. This
  is the OV2 change that keeps the golden software hashes and all 704
  `gpu_parity` checks unchanged (including the OV1 HW-vs-SW case).

**Measurement limitation.** The public Metal toolchain ships AIR in the
metallib and the driver allocates registers at PSO creation; there is no
`MTLComputePipelineState` or `xcrun metal` field that reports final register
count or spill bytes. We record what is verifiable: the AIR `Hit` type (80 B),
the struct sizes in `shader_contract.h`, and the PSO's
`maxTotalThreadsPerThreadgroup`/`threadExecutionWidth` as the occupancy proxy.
No register/spill number is invented.

**Scheduling sweep.** `tools/gpu_sweep.sh` adds `--tg WxH` and
`--spp-per-pass N` to `tetopath bench` and interleaves the whole matrix. The
artifact is `bench/tetopath_results/2026-10-28-ov2/` (90 rows, M4, 640×360,
4 spp, depth 3, 3 repeats × 3 runs, 1.5 s prewarm). Threadgroups 64×1, 128×1,
256×1, 8×8, 16×8, 32×8, 16×16 and `spp_per_pass` 1/2/4/8 were measured on
`demo`, `materials`, and `runtime/imported1.mrx`.

The sweep is too noisy at this workload (spread 20–90%, absolute times
1.7–3.4 ms) to promote a default: `128×1` looked best on the analytic fixtures
but not on the mesh fixture, and `16×16` was within the spread on every scene.
**The 16×16 threadgroup and 4 spp progressive batch stay the defaults.** The
sweep harness and overrides remain for OV4, where per-PSO sizes and heavier
fixtures can make the comparison stable. The 2 spp pre/post runs in the same
session showed no repeatable win (demo 1.171 → 1.179 ms, materials 1.271 →
1.351 ms, both within spread); OV2 is therefore recorded as a state-size
change, not a speedup claim.

**Gates:** golden software hashes unchanged; `gpu_parity` 704 checks (new
OV2 case: every threadgroup geometry is bit-identical, `spp_per_pass` 1/2/4
agree to `mean_abs < 1e-6`, oversized threadgroup rejected).

### 4.0b Landed 2026-10-29 (OV3)

**Goal:** remove the 16-light ceiling and give analytic, emissive-triangle, and
environment lights one validated direct-light estimator.

**Frame and table:**

- `kTransportFrameBytes` is 384 B (was 2432 B); `Frame.lights[16]` is gone.
  The transport binds a device `Light` buffer at index 16 and a triangle →
  light-table map at index 17.
- `include/tetopath/light_table.h` is the one host builder for both backends.
  Analytic lights come first in plan order, then emissive triangles in BVH leaf
  order. Selection is a float32 CDF so the CPU oracle and the Metal kernel make
  the same choice at a bin boundary; the all-dark case falls back to equal
  probability instead of dividing by zero.
- `Light` is 144 B (CDF upper bound, area, triangle id, kind). A light entry can
  be a delta analytic light, an area light, or an emissive triangle. Emissive
  triangles sample uniformly by area and carry `emissionTwoSided` explicitly.
- The power policy is a sampling weight, not a physical-watt claim: analytic
  delta lights use luminance, analytic area lights and emissive triangles
  multiply luminance by emitter area.

**Estimator:**

- `RenderOptions::direct_mode` selects 0 = BSDF-only, 1 = NEE-only, 2 = MIS
  (default). `tetopath bench --direct N` exposes it; the CLI render/demo path
  uses the default.
- NEE runs inline for the analytic lights, the emissive table, and the
  sky/ground or advanced environment. MIS uses the balance heuristic between
  the light sample and the BSDF sample. Delta lights divide by the discrete
  selection probability; area/emissive lights convert area density to solid
  angle.
- The final scheduled bounce is gather-only: no NEE and no BSDF sample. The
  primary hit is always directly lit, so `maxDepth = 1` remains a lit image.
- MIS is enabled only where the sampled density is validated. Lambert uses a
  cosine bounce with `through = albedo`. Oren-Nayar at roughness 0 is the
  Lambert fast path and takes the same path bit-for-bit; at nonzero roughness
  it stays on the legacy gather because its `f*cos/pdf` is not the albedo
  shortcut. Metal/glass/coat/sheen stay there too. Emissive-triangle NEE is
  skipped for non-MIS materials so the gather cannot double-count them.
- Light linking and blockers are CPU-only and keep the legacy per-light NEE;
  MIS is disabled when either is present rather than guessing a global
  selection probability.

**Gates:** `gpu_parity` grew to 811 checks. New cases:

- one emissive quad where BSDF-only, NEE-only, and MIS agree on the mean, on
  both CPU and GPU;
- the same three estimators over the environment;
- light-count parity at N = 1, 2, 4, 8, 16, 32 equal-power point lights (the
  32-light case proves the ceiling is gone; absolute brightness is not compared
  across N);
- the OV2 and existing material/glass/displacement cases still pass.

**Golden reset (recorded by design, not drift).** MIS changes every
direct-light image, which is the documented OV3 risk. `tests/golden_software.json`
was reset in this change. Previous hashes (kept here as the pre-MIS baseline):

| Fixture | Pre-OV3 | Post-OV3 (MIS) |
| --- | --- | --- |
| `demo` 160x90, 2 spp, depth 3 | `0x3ef2d614e175bbcf` | `0x7879afaa53edb3fd` |
| `materials` 160x90, 2 spp, depth 3 | `0x074402514e2d8b45` | `0xfe0b4abe0d2831c2` |
| `runtime/imported1.mrx` 160x90, 2 spp, depth 3 | `0x64b6529393735993` | `0x523e18ba984c03ad` |

**2026-11-03 fixture-baseline reset (recorded by design, not drift).**
`runtime/imported1.mrx` and its `.obj` are untracked local data regenerated by
the import pipeline; the present decode of `example1.lxo` renders a different
image than the one the MIS-era baseline was captured from. Attribution probes
(same fixture bytes, three code states — the golden-registration commit
`8e188eb`, later HEAD `52201c3`, and the 2026-11-03 uncommitted tree) all
produce the current hash, while `demo`/`materials` match their registered
hashes in every state, i.e. the estimator is unchanged: only the fixture
bytes moved. `tests/golden_software.json` reset
`runtime/imported1.mrx` `0x523e18ba984c03ad` → `0x018095201c7befc4`. The
pre-change baseline is kept here.

**Measurement limitation.** This landing records correctness and scale, not a
speedup. A light-count timing sweep is OV3's metric and was not run with the
same interleaved method as OV2; do not quote a performance number for OV3 until
one exists in `bench/tetopath_results/`.

---

### 4.0c Landed 2026-10-29 (OV4 specialization slice)

**Goal:** stop paying for every feature in every dispatch and make threadgroup
geometry a per-PSO choice. Hardware textures are the remaining OV4 item.

**Contract (version 3):**

- The manifest gains a per-entry `function_constants[]` table. Five booleans map
  1:1 to the five validated feature bits: `aov_geometry`, `aov_surface`,
  `adaptive`, `images`, `mesh_bvh`.
- `render_sample` declares all five; `resolve_film` declares `adaptive`; the
  caustic trace declares `images` + `mesh_bvh`. `gen_metal_manifest.py` and
  `device.mm` both reject any other set, a foreign index, a non-bool type, or a
  duplicate.
- `feature_mask_for_entry()` closes the key: a feature bit the entry does not
  consume is a loud validation error (`feature bit unused by entry`), not an
  ignored variant. Reserved bits keep their existing hard error.
- The PSO registry is keyed by `ShaderKey::hash()`; one valid key owns one PSO.
  The per-entry compile cap is `kShaderVariantCap` (32, the closed 5-bit
  transport space). Exceeding it names the entry, key, and cap and compiles
  nothing. `TETOPATH_SHADER_VARIANT_CAP` exists only to make the cap gate
  testable.

**Kernel:** each feature path is gated by its `np_fc_*` constant, and the data
reads keep the runtime check (`np_fc_images ? f.image_count : 0`, and the same
for mesh, AOV masks, and adaptive). A stale host/kernel pair therefore fails
closed instead of reading an unbound buffer; a matching pair lets the compiler
remove the shadow-ray mesh loop, image lookups, and AOV writes when the bit is
off. `resolve_film` only reads the adaptive count map when its constant is on.

**Dispatch:** `pso_threadgroup()` starts from the manifest workgroup
(16×16 transport/film, 64×1 caustic) and shrinks it until the PSO's
`maxTotalThreadsPerThreadgroup` accepts it. Transport and film dispatch with
their own shapes. `--tg` remains a transport-only bench override and is checked
against that PSO. `ShaderLoadStats` reports `variant_count`, `variant_cap`,
cumulative `compile_ms`, and `last_compile_ms`; `TETOPATH_SHADER_STATS=1` logs
every `shader.load: pso` compile and the first dispatch's two shapes.

**Gates:** `shader_contract` checks the function-constant table against the
header, the per-entry sets, and the unused-bit rejection; `shader_load` asserts
a rich key compiles a distinct PSO, a repeat reuses it, film and adaptive film
are separate lazy variants, and `--expect-cap` rejects a second variant without
compiling; `gpu_parity` adds an AOV-key case requiring the beauty image to stay
bit-identical across variants. Golden software hashes are unchanged (the CPU
oracle does not compile shaders). All smoke suites stay green.

**Measurement limitation:** compile milliseconds are now recorded, but no
interleaved before/after timing exists for the specialization slice. The OV4
1.3–1.5× target remains `unverified`. Variant count and compile cost are
reported, not hidden.

**Follow-up:** OV4 item 3 landed separately as OV4b (§4.0d). The manual
bilinear path stays the CPU oracle; the hardware path is the documented image
change.

---

### 4.0d Landed 2026-10-29 (OV4b hardware image textures)

**Goal:** stop walking a flattened `float4` pixel stream in the kernel and let
the GPU filter image textures, while keeping the CPU manual bilinear path as
the oracle and making the filtering delta an explicit, bounded image change.

**Contract (version 4):**

- `ImageDesc[]` stays at transport binding 13 / caustic 10 (`width`, `height`,
  and a now-reserved `offset`). The `float4[]` pixel stream is removed.
- `ImageTextures` is a tier-1 argument buffer at transport 14 / caustic 11:
  `texture2d<float> tex[TETOPATH_MAX_IMAGES]`, with
  `TETOPATH_MAX_IMAGES = 64` pinned to `shader_contract.h::kMaxImageTextures`
  by `shader_contract_smoke`. More images than the cap is a loud plan error.
- One encoded argument buffer serves both entries; the encoder comes from the
  base transport function, and both encoders call `useResource` for every
  bound texture.

**Kernel:** `sample_image` samples `textures.tex[idx]` with a compile-time
`constexpr sampler` (linear, `mip_filter::linear`, `repeat` or
`clamp_to_edge`) and an explicit `level(0.0f)`. Host sampler objects inside the
argument buffer were rejected: probing on the M4 showed a tier-1 argument
buffer indexes samplers flat by the texture-array count, so the host-side
sampler index depends on the array size. Implicit derivatives are undefined in
the divergent kernel, so the explicit level is required; the mip chain is
uploaded for a later ray-cone LOD slice, not selected today.

**Host:** each `PlanImage` becomes an `RGBA32Float`, `MTLResourceStorageModeShared`,
mipmapped texture. Level 0 receives the decoded floats directly (no sRGB
texture format), so the kernel's color-space decode still matches the CPU
oracle. Upload is gated on `supports32BitFloatFiltering`; a device without it
is a loud error, not a silent fallback. The retained chain is keyed by FNV-1a
over the decoded pixels, so edited pixels rebuild and unchanged pixels reuse
with zero upload time. `RenderStats`/the bench row report `image_upload_ms`,
`image_bytes`, and `images_reused`.

**Filtering delta (M4, 160×90, 2 spp):** manual CPU bilinear vs hardware
sampling is mean `0.000371`, max `0.068`, big `0.0000%`; the AOV albedo delta
is mean `0.000030`. The parity bound is mean `< 0.002`, max `< 0.15`, big
`< 0.5%`; the broken sampler this slice started with measured mean `0.0037`,
max `0.35`, big `0.71%`, so the bound separates a real regression from
filter-weight precision and silhouette flips. Upload is `0.21 ms` cold,
`0.00 ms` on reuse, and `0.46 ms` on a changed-pixel rebuild.

**Gates:** `gpu_parity` is 882 checks. It adds the manual-vs-hardware filtering
case and a retention case (changed pixels rebuild, unchanged pixels reuse,
restoring the original pixels rebuilds again). `shader_contract_smoke` checks
the MSL image cap. The golden software hash set is unchanged (the CPU oracle
did not change), and the image fixtures that do not use textures keep their
exact GPU hashes.

**Benchmark:** `bench/tetopath_results/2026-10-29-ov4b/` is the artifact
(`demo`, `materials`, `runtime/imported1.mrx`, `tests/fixtures/texture-lab.mrx`;
3 interleaved repeats). An interleaved A/B against the OV4a commit at the same
protocol produced bit-identical film hashes for all three no-image fixtures on
both traversals. GPU medians at 640×360/2 spp are noise-dominated (5-run
spread 5–27%, clock ramp between dispatches); no speed claim is made for this
slice. The texture fixture reports `image_bytes = 1024` (8×8 RGBA32F) and
`images_reused = true` after the first run.

**Measurement limitation:** only one small fixture exercises images. There is
no large-texture bandwidth, minification, or many-image-count sweep yet; those
belong to the ray-cone LOD follow-up.

---

### 4.0e Landed 2026-10-30 (OV3.5 v1 caustic photon map)

**Goal:** give the fused camera loop the one transport it cannot sample:
`light -> glass*/mirror* -> diffuse -> camera`, with the same glass/Fresnel/Abbe
state machine as the beauty pass and an explicit partition from OV3 MIS.

**Contract:** `36-refractive-caustics.md` §0–§3. The map is opt-in
(`caustics = 0`), rebuilt once per render generation, and gathered at Lambert
vertices in both backends. Emitters are the OV3 light table plus the legacy sun;
photons deposit only after at least one delta event. When the map runs, the
camera path suppresses the emitter gather it now owns
(`after_diffuse && delta_since_diffuse`), so the two estimators partition
transport instead of adding; the environment gather stays live until OV3.5b
emits sky photons.

**Host/GPU:** `CausticMap` in `src/core/render.cpp`; `trace_caustic_photons`
(64×1) in `src/gpu/kernels.metal` with transport bindings 18–21 and trace
bindings 0–16; `GCausticParams`/`GPhoton` in `src/gpu/device.mm`;
`CausticParams`/`Photon` asserts in the shader contract and manifest.
`RenderStats` reports state, requested photons, deposits, build ms, buckets, and
`caustic_reused`.

**v1 deviations (named, not silent):**

- Environment/sky photons are deferred to **OV3.5b**. The environment gather is
  therefore not suppressed; a diffuse → glass → sky path keeps its path
  estimate. The white-furnace energy gate and the glass+direct-only de-dup gate
  move with that work.
- One map per render generation, not per progressive batch; `caustic_reused` is
  false.
- The 32 B `CausticParams` is packed as `v0`/`v1`; the seed is derived from
  `Frame.sample_offset` rather than carried as a field.
- Lambert receivers only; fixed radius; no SPPM, exact Fresnel, or spectral
  absorption.

**Gates (2026-10-30, HEAD 267df43):** `gpu_parity` PASS, 908 checks — caustic
existence ratio `2.007`, CPU/Metal parity mean `0.000001` at 4096 photons,
no-glass and no-receiver cases bit-identical with zero deposits, Abbe red/blue
delta `-0.11041 → -0.13417`, software determinism exact. `golden_smoke` PASS
(3 cases, default-off hashes unchanged), `cli_smoke` PASS (49 checks),
`shader_contract_smoke` PASS (412), `shader_load_smoke` PASS (42 / 4 PSOs).
Bench artifact: `bench/tetopath_results/2026-10-29-ov35/` (1M photons,
320×180): off `0.79–1.14 ms`, on `2.76–3.09 ms` median, `111668` deposits,
`2.64–2.88 ms` build. No speedup claim.

**Follow-up (landed as OV3.5b, §4.0f):** environment photons + furnace/direct-only
gates and the radius sweep artifact. Per-batch or cached maps still require a
reported quality trade.

---

### 4.0f Landed 2026-11-02 (OV3.5b environment photons + energy gate)

**Goal:** close the two v1 deferrals without changing the default. The map now
emits the sky/HDRI transport it suppresses, and the energy split has its own
gate instead of an assumption.

**Contract:** `36-refractive-caustics.md` §0.1, §4.1, §5.3, §9.

- Emission splits the budget deterministically: `N_env = 0.25 · N` when the
  environment and the table both emit, the whole budget when the environment is
  the only emitter, and zero otherwise. `N_env + N_table = N`, so both flux
  denominators are exact.
- Environment photons are uniform-direction parallel beams starting on the
  scene-bounds square, with `flux = L_e(ω) · 4π · area / N_env`. That keeps the
  receiver irradiance at `π L_e`; a radial ray from the bounds sphere would be a
  point source at the centre.
- The camera path suppresses its environment gather only when the map actually
  emitted environment photons (`caustic_map_has_environment`), never merely
  because the plan has a sky. CPU and Metal use the same predicate.
- `RenderStats.caustic_environment_photons` is reported and printed by the CLI
  and app stats lines.

**Gates (2026-11-02):** `gpu_parity` PASS, 945 checks.

| Case | Result |
|---|---|
| White furnace | CPU off `0.50063`, on `0.50390`; floor off `0.50257`, on `0.50609` — the map replaces the suppressed environment transport, it does not add to it. |
| Furnace CPU/Metal | mean `0.000006`, max `0.0379`; both spend the whole budget on the sky and deposit > 0. |
| Direct-only de-dup | 0 environment photons, requested budget kept, `min diff = 0` / `neg = 0` (no pixel loses path light), sky rows unchanged, caustic gain `+0.078485`. |
| v1 regressions | existence ratio `2.128` at 65536 photons, CPU/Metal mean `0.000001`, no-glass/no-receiver bit-identical, Abbe dispersion, software determinism. |
| Golden policy | default off; default-off goldens unchanged. |

**Radius sweep:** `bench/tetopath_results/2026-11-02-ov35b/` (CPU, 96×72,
64 spp, 1M photons; 4M-photon reference). Relative band RMSE `0.2277 →
0.1193` from r=0.001 to r=0.008; band-mean bias within ±0.3%. The default stays
`0.004` because the band statistic does not expose hotspot blur.

**Not claimed:** a Metal variance row, 160×90/640×360 sweep, HDRI importance
sampling, SPPM, or a default change.

---

### 4.0g Landed 2026-11-02 (OV3.5c per-batch caustic map)

**Goal:** close the v1 lifetime deviation and shrink the hot photon record. The
map is now rebuilt for every progressive batch instead of being frozen for the
whole render, and the gather reads a compact 32 B record.

**Contract:** `36-refractive-caustics.md` §0.2, §7.2, §7.3, §9.

- Metal host (`src/gpu/device.mm`): the map build moved from a one-shot
  pre-loop block into `encode_caustic_map`, called by `encode_batch`. Each map
  is a short command buffer committed before its transport batch on the same
  in-order queue, so it writes after the previous batch's gather reads and
  before this batch's gather reads without a host wait.
- Kernel (`src/gpu/kernels.metal`): `trace_caustic_photons` seeds from
  `Frame.sample_offset + pass_index * spp_per_pass`. Pass 0 keeps the old
  `sample_offset` seed, so the CPU oracle (one batch, pass 0) remains the parity
  reference.
- Stats: `caustic_build_ms` is the last completed batch's map GPU time
  (`GPUStartTime`/`GPUEndTime`, `0` if unavailable); `caustic_deposited` is the
  last batch's shared counter. `caustic_reused` stays false.
- Record: `Photon` drops the unused incoming direction (48 B → 32 B) in the
  kernel, `GPhoton`, the CPU mirror, the manifest, and
  `kCausticPhotonBytes`; the gather output is unchanged.
- CPU `build_caustic_map` is unchanged by design; its comments now say it
  renders the single pass-0 batch.

**Gates (2026-11-02):** `gpu_parity` PASS, 952 checks. New case:
`spp_per_pass = 4` vs `1`, same camera stream, both finite and deposit > 0,
same bucket count, image mean-abs difference `0.10499574` (max `14.275972`).
All v1/OV3.5b cases (existence, CPU/Metal parity, furnace/direct-only energy,
no-glass/no-receiver bit identity, dispersion, determinism) are unchanged;
default-off goldens are bit-identical. `shader_contract_smoke` verifies the
32 B `Photon` against the generated manifest.

**Not claimed:** SPPM/radius reduction, a cached map mode, or a default change.
Follow-ups are ranked in `the external reference archive (photon-tracing-kernels)/` (compact
photon record, emitter CDF, stochastic gather, tiled/photon-AS gather).

---

### 4.0h Landed 2026-11-03 (OV6/R1 display handoff)

**Goal:** remove the per-publish host display tail and film copy where the
transport already owns the resolved film on device, without moving post layers
or changing a single published pixel.

**Decision (target resolution):** the handoff is justified at **1920x1080 at
the 12 ms preview cadence**, where host post was the largest publish cost. It
is not claimed as a preview-extent win; at 640x360 the transport already
dominates. This is the resolution split doc 59 §7.2/§10 asks any OV6 decision
to state.

**Contract:** `23-progressive-publish.md` §3.5, `59` §7.2, `21` K0.

- Kernel (`src/gpu/kernels.metal`): `display_film` applies exposure, the
  selected display transform (Linear / sRGB / ACES), optional Bayer8 dither,
  and quantization to packed RGBA8. It owns only the `KernelSettings` tail.
- Host (`src/gpu/device.mm`): at a publish boundary `gpu_render` resolves into
  a **fresh** shared `MTLBuffer` when a snapshot sink is installed (the
  historical single `film_buf` is reused when it is not). The snapshot carries
  an owner `shared_ptr` so the buffer outlives the callback. `gpu_display_encode`
  lazily builds the display PSO and encodes the kernel + a buffer-to-texture
  blit into the shell command buffer.
- Supervisor (`src/core/supervisor.cpp`): `set_gpu_frame_callback` installs the
  optional device sink. Eligibility is decided once per generation: no
  denoise/hot-pixels/clamp/chroma-aberration/lens-flare and a full-frame
  region. Region blends and any host post layer stay on `apply_post`.
  `RenderStats::gpu_display_frames` counts handoffs.
- Adapter (`src/render/pathtracer.mm`): `render()` encodes the display pass in
  the shell command buffer and marks the texture `ShaderWrite`. A headless
  caller with no command buffer runs the same tail on the host from the shared
  snapshot instead of dropping the frame. A failure disables the sink so later
  publishes fall back to the host RGB path. Convergence sampling and LM2/LM4
  retained-film state keep using the existing CPU film copy.
- Contract surface: `DisplayFrame` + `DisplayBinding` in
  `shader_contract.h` (`DisplayFrame` grew 32 → 40 B with the F4 film extent,
  §4.0j), `display_film` in `entries.json` and the generated manifest. It is no
  longer in the C1 `KNOWN_ABSENT` allowlist; only `nrc_train` remains allowed
  absent.

**Gates (2026-11-03):** `display_hook_smoke` PASS, 48 checks — host/kernel tail
agrees within 1 LSB for Linear/sRGB/ACES with dither on and off (ACES dither
observed 1 LSB on 2 of 9216 channels; every other case exact), the publish
snapshot matches the CPU result bit for bit and keeps its buffer alive, the
default tail routes to the GPU sink, a declined sink and a region publish stay
on the host path. `gpu_parity` PASS, 1037 checks; `supervisor_smoke` PASS, 155
checks; `shader_contract_smoke` PASS, 433 checks; root `ctest` 12/12.

**Measurement** (`supervisor_smoke --bench`, `materials`, 64 spp, Metal, 12 ms
cadence, 3 publishes, two runs each):

| Size | Tail | Wall | Wait | Publish | Post | Film copy | GPU frames |
|---|---|---:|---:|---:|---:|---:|---:|
| 640x360 | host | 0.108-0.114 s | 0.023-0.031 s | 0.067-0.068 s | 0.063-0.064 s | 0.0022-0.0029 s | 0 |
| 640x360 | GPU | 0.0338 s | 0.0224-0.0226 s | ~0 | ~0 | 0.0024 s | 3 |
| 1920x1080 | host | 0.967-0.969 s | 0.189-0.195 s | 0.620-0.624 s | 0.585-0.589 s | 0.025-0.027 s | 0 |
| 1920x1080 | GPU | 0.285-0.289 s | 0.183-0.184 s | ~0 | ~0 | 0.023-0.025 s | 3 |

The supervisor-side publish tail drops to timing noise; the shell encode runs
on the app command buffer and is not part of this split. Film copy remains
because convergence sampling and the CPU film read still use it; removing that
is a separate OV6 item, not this handoff.

**Not claimed:** GPU denoise/hot-pixels/clamp/chroma/flare, region rendering,
GPU AOV resolve, or removal of the convergence film copy. Those stay on the
host until each has its own measurement.

---

### 4.0i Landed 2026-11-03 (F3 internal film resolution)

**Goal:** separate the transport film extent from the output/display extent and
render the beauty film at 2×2 or 4×4 internal resolution, resolving down with a
box filter. This is supersampling, not the F4 output upsampler: the published
film, display texture, region rect, and readback all stay at the requested
output extent.

**Contract:** `RenderOptions::film_scale ∈ {1,2,4}` (`render.h`),
`SupervisorConfig::film_scale`, `RenderStats::internal_width/internal_height/
film_scale`, and the `FilmFrame` scale field. `spp` remains the
per-internal-pixel budget, so scale 2 traces 4× and scale 4 traces 16× the
scale-1 path count. Scale 1 is the historical path and is byte-identical.

- **CPU oracle (`src/core/render.cpp`):** the camera grid, per-pixel
  accumulation, adaptive counts, and AOV accumulation use `W*scale × H*scale`;
  the final resolve averages each `scale×scale` block to the output film. AOVs
  are resolved internally and box-downsampled by `downsample_aovs`
  (`src/core/aov.cpp`); material stays categorical (top-left internal sample).
- **Metal (`src/gpu/kernels.metal`, `src/gpu/device.mm`):** `Frame.width/height`
  and `inv_res` describe the internal grid; accumulation, adaptive, and AOV
  buffers are internal-sized. `resolve_film` dispatches at the output extent and
  averages the internal block. `film_buf`, the OV6 snapshot, the display
  texture, and `rgb_out` stay output-sized. Retained-plan reuse includes
  `film_scale`, so a scale change is a full rebuild.
- **Stats:** `width/height` stay the output extent; `internal_width/height`
  and `film_scale` report the transport film. `sample_counts` is reported per
  output pixel (the mean of the internal block) while `samples` is the real
  internal path count.

**Gates (2026-11-03):** `film_scale_smoke` PASS, 51 checks with
`TETOPATH_FILM_SCALE_BASELINE=1` — scale-1 byte identity, output extent, stats,
AOV downsample, invalid-scale rejection, and the canonical 640×360/16 spp 2×2
comparison (mean absolute difference 0.004018, threshold 0.06). `gpu_parity`
PASS, 1071 checks; the new scale-2/scale-4 beauty cases and the scale-2 AOV
case match CPU/Metal exactly in this run. `shader_contract_smoke` stays green
(`FilmFrame` remains 32 B).

**Measurement** (`bench/tetopath_results/2026-11-03-f3/raw.jsonl`, `materials`,
Metal, 640×360 output, 16 spp, 1 warmup + 3 runs):

| film_scale | internal film | paths | wall median | GPU wait median |
|---:|---|---:|---:|---:|
| 1 | 640×360 | 3,686,400 | 7.45 ms | 6.93 ms |
| 2 | 1280×720 | 14,745,600 | 21.57 ms | 20.52 ms |
| 4 | 2560×1440 | 58,982,400 | 81.86 ms | 79.01 ms |

**Not claimed:** a default change (scale 1 remains the default), F4 MetalFX,
region/transport subrect composition, or a reduced-spp heuristic. Those are
separate decisions; F6 (below) records the film/output split in status
metadata.

---

### 4.0j Landed 2026-11-04 (F4 output upsampler)

**Scope:** a display-stage upsampler, distinct from F3's internal film
resolution. The transport film stays at the rendered extent; only the
published display texture may be larger.

**Contract:** `DisplayUpsampler { none, linear, metalfx }` (`render.h`),
`SupervisorConfig::upsampler / display_resolution / upsample_on_completion /
min_upsampler_samples`, `RenderStats::display_width/display_height/upsampler/
upsampled_frames`, `SupervisorStatus::upsampler/display_width/display_height`,
and `PathTraceSettings::upsampler/display_resolution/upsample_on_completion/
min_upsampler_samples`. `display_resolution` is empty in the historical path;
the adapter defaults it to the authored output extent when an upsampler is
selected, so a scaled live preview upsamples to the viewport and a
full-resolution final is an identity pass.

**Implementation:** `display_film` (`kernels.metal`) carries both extents and
bilinearly samples the film for the output pixel centre; equal extents land
exactly on the source texel. `gpu_display_encode` takes an optional
`GpuDisplayInfo*` and supports two larger-extent paths:
- `linear`: the kernel samples the film at the display extent.
- `metalfx`: the tail runs at the film extent, blits into a private
  `MTLFXSpatialScaler` input, encodes the spatial scaler, and blits the private
  output into the shell texture. A scaler/extent/mode change recreates the
  scaler; a creation failure downgrades to linear and names the fallback.
- `none`: historical exact behavior; a MetalFX request on an extent-equal film
  is forced to `none` so full-resolution renders stay byte-identical.

The host path (`apply_post` stubs and the CPU fallback) uses
`resize_bilinear_rgb` with the same sample mapping, so it reports
`"linear (host)"` instead of claiming a GPU backend.

**Semantics:** `upsample_on_completion` limits upsampling to a generation's
terminal publish; `min_upsampler_samples` is an independent quality floor that
suppresses upsampling below the sample count. A display extent smaller than the
film is a named configuration error, not a silent downscale. Upsampling never
rewrites the film; the retained raw film and all AOVs keep their rendered
extent.

**Gates:** `display_hook_smoke` PASS, 108 checks — linear display equals
host resize + tail within 1 LSB; identity MetalFX is byte-identical to `none`;
the raw film is untouched; MetalFX reports the effective backend (or a named
linear fallback); `upsample_on_completion` upscales only the terminal frame;
`min_upsampler_samples` suppresses early frames and a terminal frame below the
floor; a region publish stays at the film extent; the CPU host fallback emits
the display extent and reports `"linear (host)"`; an asynchronous sink's
post-encode report updates the committed status and stats.

**Not claimed:** automatic per-device upsampler selection, a spatial/temporal
upscaler with motion vectors, or supersampling above the authored output
extent. The synchronous automation readback (`save_frame`) still reconstructs a
MetalFX frame with the host bilinear mapping because the shell command buffer
may not have completed; the live display texture itself is the real MetalFX
output. Those are separate decisions.

---

### 4.0k Landed 2026-11-04 (F6 film/output split metadata)

**Goal:** make the F3/F4 extent stack explicit in status and logs, so preview
scale, region, and output upsampling compose through named fields rather than
ad-hoc `film_scale` arithmetic at each caller.

**Contract:** `FilmExtent` and `RenderStats::internalFilmResolution()`
(`render.h`) report the transport accumulation extent as one value; a default
or pre-F3 stats object falls back to the output extent instead of `0x0`.
`SupervisorStatus::internal_width/internal_height/film_scale` and
`PathTraceStatus` carry the same split to the app and control socket. The
existing `width/height` and `display_width/display_height` keep their meanings
(output/publish and post-upsampler extents), and the `publish.stats` line gains
`internal=WxH scale=N`.

**Implementation:** the supervisor fills the fields from the finished
generation's `RenderStats`; a post-only republish retains them because the
retained film extent is unchanged. The app status JSON exposes
`render.internal_width`, `render.internal_height`, and `render.film_scale`, and
the live footer prints `film WxH` only when `film_scale > 1`.

**Gates:** `film_scale_smoke` checks the accessor at scale 1/2/4 and the empty
fallback; `supervisor_smoke` adds a scale-2 generation asserting status and
stats report `48x36` internal for a `24x18` output. No image or allocation
change.

---

### OV0 — Freeze the baseline and make the lab's method executable

**Goal:** every later phase is judged by one command and one raw artifact.

Work:

1. Add `tools/gpu_bench.sh` (the harness doc 30 §2.2 already calls for). It
   renders fixed fixtures at fixed seeds/resolution/spp/bounces, prewarms once,
   interleaves configurations, repeats the whole matrix at least three times,
   and writes JSONL with the repeat index.
   Fixtures: `demo` (analytic), `example1`/teapot (mesh + textures), a 32-light
   stress scene, and `mandelbulb` once OV5 lands.
2. Record per row: device/GPU family, macOS and Metal toolchain, build flags
   (strict vs fast math), commit, resolution, spp, bounces, seed, runs/warmup,
   prewarm, repeat index, `gpu_ms_min`, `gpu_ms_median`, `gpu_ms_max`,
   `gpu_ms_sd`. Report median-of-per-repeat-medians and min/max.
3. Add the correctness gates that are missing today:
   - Golden software hashes for a small fixed set, keyed by
     `(scene, estimator version, toolchain)`. Hardware hashes are not golden;
     hardware-vs-software is a statistical gate.
   - CLI negative tests: unknown scene/knob, non-numeric values, zero/negative
     dimensions, `--runs 0`, unsupported combinations. Every invalid case exits
     2 with a one-line message; none aborts.
   - A BVH audit equivalent to the lab's `--check-bvh`: child indices, bounds
     containment, primitive ranges, duplicates, escaped primitives.
   - A determinism repeat: same seed/config produces the same software hash;
     changing only the run count does not change the final image.
4. Record the pre-overhaul baseline in a dated directory (never overwrite it
   with a later run).

**Metric:** baseline table filled; no unexplained variance.

**Gates:** all existing suites stay green; `gpu_parity` unchanged; no image
change. A phase that cannot be reproduced from its committed JSONL is not done.

**Exit:** `tools/gpu_bench.sh` is the only accepted source for a performance
claim; the baseline is dated and immutable.

---

### OV1 — Hardware traversal and compact geometry

**Goal:** remove software traversal from the production path without losing the
CPU oracle or silently changing shadow semantics.

Work:

1. Build one `MTLAccelerationStructure` (primitive) from a compact position /
   index stream. tetopath already bakes mesh transforms into world space, so a
   primitive structure is sufficient today; revisit an instance structure only
   when animation/instancing lands (doc 30 §3.6).
2. Keep the software BVH compiled and selectable **for tests** (`TETOPATH_TRAVERSE=sw`
   or an equivalent test hook). It is the intersection oracle. A device without
   hardware RT gets a named compatibility path (the software BVH, reported in
   stats) or a start-up error — never a silent fallback that hides the missing
   capability.
3. Split the record:
   - `TriGeom`: positions/normal/area, target 48 B, read by traversal;
   - `TriShade`: smooth normals, UVs, material, rounded-edge data, target
     ≤128 B, read once per hit through `primitive_id`;
   - node record: target 32 B; widen/quantize only after the capture shows the
     current width is the cost;
   - remove `order[]` by storing geometry in leaf order or making a leaf a
     contiguous range.
4. Wire closest-hit and any-hit shadow queries. The shadow path must keep the
   documented `fakeShadows` semantics and alpha-tested geometry: either split
   opaque geometry into a separate structure/mask or advance-and-continue on a
   hit. Measure both; do not silently ignore a transmissive or alpha-tested
   shape.
5. Persist the acceleration structure across generations when the geometry hash
   is unchanged; rebuild/refit only on a geometry change. Report AS build/refit
   milliseconds separately from buffer upload in `setup_ms`.
6. Change the parity contract deliberately: CPU-vs-Metal semantics keep the
   existing mean/AOV gates; hardware-vs-software intersection adds a PSNR/MAE
   case per fixture (miss, closest hit, shadow hit, fake-shadow pass-through).
   The lab's worst observed 95.88 dB is a reference point, not a threshold
   copied into this tree.

**Metric:** milliseconds per fixture at 640×360; AS build ms; bytes touched per
traversal test.

**Gates:** all pre-existing `gpu_parity` cases remain green with the documented
tolerance; new HW-vs-SW cases; no NaNs; fake-shadow and alpha shadows visible
in both paths; deterministic software hash unchanged.

**Target:** `unverified` 2–4× on mesh fixtures. Do not quote the lab's
6.33×; that number includes its own layout and light work.

**Rollback:** the software path is already the oracle; a traversal regression
can ship with the structure builder disabled while the rest of the phase stays.

---

### OV2 — Megakernel state, occupancy, and scheduling

**Goal:** make the fused loop cheap enough that traversal gains are visible.

Work:

1. Shrink live path state. Keep the hot loop's state in registers; stop
   returning/copying large structs from the bounce step. Measure registers and
   spills before and after.
2. Keep material handling in the fused kernel. Specialize by scoped code paths
   only where the capture shows divergence; do not split minority materials
   into extra kernels without a measured win.
3. Sweep:
   - threadgroup 64 / 128 / 256 (16×16 is the current default);
   - 2-D tiles (1-D, 8×8, 16×8, 32×8) per scene and resolution;
   - `spp_per_pass` 1 / 2 / 4 / 8 and the in-flight cap.
   Adopt a new default only from interleaved repeats. A 320×180 win that
   reverses at 640×360 is not a default.
4. Check the BVH/AS stack and shading state for spills. Move the stack to
   threadgroup memory only if the capture shows a spill cost; keep the fused
   loop otherwise.
5. Keep the stage profiler diagnostic. Do not add a generate/intersect/shade
   pass to get a prettier profile.

**Metric:** registers/spills, occupancy proxy, ms, samples/s.

**Gates:** image unchanged at fixed `spp_per_pass`; hash/mean parity per the
documented rule; no fixture regresses more than 2% in the same session.

**Target:** `unverified` 1.2–1.5× from state/scheduling alone.

---

### OV3 — Lights, shadows, and MIS

**Goal:** remove the 16-light ceiling and make many-light cost scale without
adding stages.

Work:

1. Remove `Light lights[16]` from `Frame` (2432 B today). Bind a device light
   buffer with a count; keep a compact per-light record and a host-built CDF
   (or a small light BVH) for selection.
2. Include emissive triangles as area lights in the same table; sample by
   power/area and solid angle. Keep double-sided semantics explicit.
3. Add NEE + MIS for analytic lights, emissive geometry, and the environment.
   Keep shadow rays inline. Preserve the last-bounce gather-only rule: no NEE
   or BSDF sampling on the final scheduled bounce.
4. Add Russian roulette and depth-split knobs only with a documented bias
   trade-off; keep firefly clamp and GI clamp distinct.
5. Extend the fixture to N = 1, 2, 4, 8, 16, 32 lights, with an equal-power
   mode for timing comparisons. Do not compare absolute brightness across N.

**Metric:** ms vs light count; shadow rays/s; variance at fixed time; PSNR to a
converged reference.

**Gates:** a single-light MIS test where NEE-only, BSDF-only, and MIS converge
to the same mean; light-count parity for the CPU oracle; 32+ lights render; no
hash comparison across light counts; fake-shadow/alpha shadow cases stay
correct.

**Exit:** no 16-light fallback; MIS is the default for area/env direct light;
the new baseline replaces the old one with a recorded reason.

**Risk:** MIS changes every direct-light image by design. Reset the golden set
in the same commit, keep the pre-MIS baseline, and do not mix the two in one
performance table.

---

### OV4 — Specialization, bindings, and textures

**Goal:** stop paying for every feature in every dispatch, and keep the binding
surface from becoming the next ceiling.

Work:

1. **Landed 2026-10-29 (OV4a):** un-defer K4 for the five validated feature
   bits — AOV geometry/surface, adaptive, images, mesh traversal — as
   `[[function_constant]]` variants. Compile per key, cache by
   `ShaderKey::hash()`, cap per entry, and report compile milliseconds in
   `ShaderLoadStats`. The remaining families (transmission, sheen, coat,
   detail maps, analytic lights, OSL, light linking) stay runtime branches
   until each has a measured per-variant win and a parity case.
2. **Landed:** make threadgroup size a per-PSO choice, not a global constant.
   Keep strict math for parity builds; fast math stays a separate measured
   variant.
3. **Landed 2026-10-29 (OV4b):** upload image textures as `MTLTexture` with
   mipmaps and hardware filtering through an `ImageTextures` argument buffer.
   The manual bilinear path stays the oracle, and the filtering delta is a
   bounded parity case (`design/34` §4.0d, `13-image-textures.md` §6–§7); the
   image change is recorded, not silent.
4. **Landed narrowly (OV4b):** the texture binding surface is a tier-1
   argument buffer, because 64 image handles do not fit the direct-binding
   budget. Broader tier-2 argument-buffer adoption still waits for a measured
   need; do not convert the other bindings pre-emptively.
5. **Pending:** remove the unused host function and unused MSL parameters; make
   the host and Metal compile clean under `-Wall -Wextra`, then consider
   `-Werror`.

**Metric:** PSO/compile ms, registers, ms, texture bandwidth.

**Gates:** `shader_contract` manifest matches; every variant passes its parity
case; default-scene image unchanged except the documented texture-filtering
case; compile time is reported, not hidden.

**Target:** `unverified` 1.3–1.5× for the default scene once specialization
removes branches and shrinks live state.

**Risk:** variant explosion. Cap the key set, reject unused/unknown bits, and
measure compile cost before adding a variant family.

---

### OV5 — OSL runtime (conditional, deferred to last after OV6)

**Goal:** run authored OSL without turning the whole renderer into a wavefront.

**Sequencing:** OV5 is deliberately the last phase. It is the largest new
compiler/runtime surface and it allocates and diverges. The OV6 display
handoff has landed, so OV5 may be re-opened with the OSL workload and budget in
hand; it still runs after the remaining OV6 items (region rendering and AOV
resolve).

Work (contract in doc 29, performance requirements in doc 30 §7):

1. Per-program `MTLLibrary` compiled from generated MSL (never from an
   intermediate opcode stream), linked into the transport through
   `MTLLinkedFunctions` and a visible function table; cache by content hash.
2. Off-thread compile/prewarm, never on a sample dispatch.
3. Closure packet in device memory; argument buffer for program parameters.
4. SDF fast path: bound-box early out, `t > best.t` cutoff, reuse the last
   distance estimate.
5. Keep the fused loop for Stage A. Use a wavefront shade queue with
   compaction only for `trace()`/Stage B programs, and only if the measured
   divergence beats the fused loop. The lab's result is the prior: adding
   stages to a hardware-traversal frame is expensive.

**Metric:** compile ms, hit ms, closure divergence, rays/s.

**Gates:** doc 29 tiers; parity against the CPU OSL reference; deterministic
cache key; no runtime `oslc`; analytic-scene regression ≤2%.

**Exit:** the animated Mandelbulb renders through the OSL path without
regressing the analytic/mesh suites.

---

### OV6 — Publish, denoise, and quality handoff (last)

**Goal:** spend the traversal win on the user-visible path, not on a rewrite of
the landed publish contract.

Work:

1. Keep doc 23's wall-clock cadence, in-flight cap, and boundary resolve.
   **Landed** (unchanged).
2. If publish is still host-bound after OV1–OV4, move the remaining post/film
   work to GPU compute and drop the per-publish film copy (doc 30 A2–A4).
   **Landed for the display tail** (§4.0h) and the **PF6/PF8 post chain**
   (`design/64`): the kernel-settings block and the eleven `post_*` entries run
   in the shell command buffer from a device snapshot, including Vignette and
   the procedural CA mask pin. Denoise, hot pixels, clamp and the convergence
   film copy remain; dropping the copy is still open.
3. Add GPU AOV resolve only if the host scan is measurable at the target
   resolution. **Measured, not moved:** 0.073 s at 1920x1080/30 ms over 3
   publishes, so it stays a separate item.
4. Denoise stays outside the quality gate and behind doc 22's contract; no
   default image may depend on it. **Unchanged.**

**Metric:** publish ms, host wait, quality curves.

**Gates:** post identity when disabled; raw film unchanged; doc 22 curves
unchanged; no performance claim mixes kernel and publish time.

---

## 5. Order, dependencies, and rollback

| Phase | Depends on | Default state at exit | Rollback |
|---|---|---|---|
| OV0 | — | baseline harness + correctness gates | revert the harness only; no render path changed |
| OV1 | OV0 | hardware AS on the Metal path; software BVH is the oracle | disable AS build, keep the software path |
| OV2 | OV1 | measured fused-loop defaults | restore the previous constants; no data change |
| OV3 | OV1, OV2 | light buffer + MIS, no 16-light ceiling | switch light selection back to the fixed table for one baseline |
| OV3.5 | OV3 | opt-in caustic map; default off; environment photons and energy gates landed in OV3.5b | set `caustics = 0` and bind the dummy buffers; beauty path unchanged |
| OV4 | OV2, OV3 | per-key PSOs, hardware textures | run the default PSO; keep the old manifest |
| OV6 | OV2, OV4 | publish handoff only if measured | keep the doc 23 path |
| OV5 | OV4, OV6 | OSL Stage A fused; Stage B conditional | disable OSL entries; analytic/mesh paths unaffected |

Why this order:

- OV1 is the largest measured win and it changes the data record, so it comes
  before tuning.
- OV2 makes OV1 visible; a fast intersector behind a 192 B/record hot loop and
  a large live state will under-deliver.
- OV3 was the next correctness/scale frontier (16 lights was a real ceiling);
  it is now landed, so OV4 is the next implementation phase.
- OV3.5 is a correctness/optics slice layered on OV3's light table; it is
  default-off, so it does not disturb the OV4 specialization baseline.
- OV4 is only worth its compile cost after the hot path and light layout stop
  changing (OV3 closed the light layout).
- OV5 cannot be tuned before OV1–OV4, and it is now sequenced after OV6: the
  display handoff landed in §4.0h, but the remaining OV6 items are still the
  measured path, while OSL is a new runtime that allocates and diverges.
- OV6 follows OV4 so the publish decision is made with the final kernel
  bindings in place; it must not be used to explain a kernel result.

---

## 6. Gate matrix

| Gate | Proves | Owner phase |
|---|---|---|
| `gpu_parity` (existing mean/AOV/count checks) | CPU-oracle semantics, not hardware bit-parity | all |
| `gpu_parity` traversal case (HW-vs-SW mean, AS reuse) | hardware intersection agrees with the software oracle and the retained AS is reused | OV1+ |
| Golden software hash set | the software image did not drift | OV0+ |
| CLI negative suite | no abort, no silent fallback, exit 2 | OV0+ |
| BVH/AS audit | geometry integrity, no escaped/duplicate primitives | OV0/OV1 |
| Benchmark contract (`tools/gpu_bench.sh` + JSONL) | a performance claim is reproducible | OV0+ |
| Light convergence / MIS test | NEE, BSDF-only, MIS agree on a known scene | OV3 |
| Caustic existence/parity/de-dup/dispersion/determinism + furnace energy | the photon map adds the missing transport without double counting; the environment transport it suppresses is replaced, not added | OV3.5/OV3.5b |
| `shader_contract` + per-variant case | bindings and function constants match the manifest | OV4 |
| Texture filtering + retention case | the manual-vs-hardware delta stays bounded and a changed image rebuilds | OV4b |
| `display_hook_smoke` | kernel display tail within 1 LSB of `apply_post`, snapshot identity, GPU/host routing and fallback; PF6 chain ≤ 1 LSB, chain-vs-tail finite difference, and no-pyramid identity | OV6/R1, OV6/R2 |
| `film_scale_smoke` + `gpu_parity` film-scale cases | internal 2×2/4×4 resolves to the output extent, scale 1 is byte-identical, AOVs downsample, CPU/Metal agree | F3 |
| `display_hook_smoke` upsampler cases | display extent may exceed the film; identity is byte-identical; linear/host tails agree; MetalFX reports the real backend or a named fallback | F4 |
| OSL tier + cache test | compile/runtime contract holds | OV5 |
| Quality curve + post identity | the raw film is still the quality source | OV6 |

Rules for new gates:

1. A gate that can pass with the feature disabled is not a gate. Add a "did it
   actually change the output" assertion.
2. A hardware-vs-software tolerance is a documented case, not a global loosening
   of the CPU oracle gate.
3. A deliberate image change resets the golden hash set and the pre-change
   baseline together, in one commit.
4. Categorical outputs (material ID, sample counts) never get a mean tolerance.

---

## 7. Measurement protocol

A performance number is a claim with conditions. The minimum condition set,
copied from the lab:

1. Idle machine, static display; no browser animations, backups, or WindowServer
   churn.
2. One unmeasured prewarm long enough to leave the low-power clock state
   (the lab used 30–40 full runs at 1280×720/16 spp or equivalent).
3. Interleave configurations (A, B, C, A, B, C, …), not one config at a time.
4. Repeat the whole matrix at least three times, with 5 measured runs per cell
   and 2 discard warmups per invocation.
5. Report `gpu_ms_min`, median-of-per-repeat-medians, `gpu_ms_max`, and spread.
   Quote `min` for kernel/optimization comparisons and `median` for end-to-end
   latency; never mix them in one column.
6. Compare ratios measured in the same session. Absolute milliseconds move by
   ~2× with clock state and contention.
7. State device, OS/toolchain, build flags, resolution, spp, bounces, seed,
   runs/warmup, prewarm, interleaving, and the metric.

Do not:

- sum stage timestamps and call it frame time (the lab's hardware gap was
  36–57%);
- compare stage-profile totals with benchmark totals (the profiled encoding is
  not the production encoding);
- compare PSNR across scenes with different HDR peaks;
- compare hashes across `spd`, `leaf`, software/hardware, or different
  scene/seed/spp/bounces;
- promote a single-run delta to a recommendation.

---

## 8. Things the overhaul must not repeat

| Trap | Guard in this plan |
|---|---|
| Adding a wavefront/hybrid production path because it sounds more parallel | OV1–OV2 keep the fused loop; wavefront is only a measured OSL `trace()` option in OV5 |
| Adding split shadows or a shadow pass | Inline shadow rays; the lab measured split 1.43–1.54× slower |
| Adding stages to improve a profile | Stage profiler is diagnostic; no production stage may be added without an interleaved win |
| Copying a lab speedup as a target | Every target is `unverified` until measured on tetopath; the lab's 6.33× includes its own layout |
| Tuning `spd`, tile, or leaf from one ordered sweep | OV2/OV4 require interleaved repeats; leaf changes hashes and is a scene/build change |
| Comparing hashes across software and hardware | `hw_parity` is PSNR/MAE; SW hashes stay the portable golden set |
| Using image mean as the only correctness signal | Golden hashes, physical-invariant BSDF tests, and per-case parity |
| Tuning scene and renderer in one commit | Correctness fixes land first; baseline reset is a separate recorded step |
| Parsing CLI numbers with `stoi`/`stof` | OV0 negative suite requires whole-token parsing and exit 2 |
| Silently ignoring an unsupported flag | The CSV/JSON records what ran; unsupported combinations fail |
| Comparing absolute milliseconds across sessions | OV0 harness records same-session ratios and ranges |
| Assuming hardware RT always wins on every scene | The lab's own simple scene had software mega beat hardware hybrid; measure the complete configuration |
| Adding NEE/shadow work on the last scheduled bounce | Preserve the gather-only final bounce in both CPU and Metal |
| Mixing a stale metallib with a rebuilt host | Build both together; the contract manifest/layout checks stay mandatory |
| Using `timeout` in macOS shell scripts | Use a portable watchdog or bounded CLI ranges |
| Relying on zsh word splitting for config loops | Explicit arrays/colon fields; `set -e` in the harness |

---

## 9. Documentation and decision updates

This plan changes the *order* of the existing plan, not its contracts. The
index and sequencing updates land with this page; phase-specific changes land
with the phase that changes the contract:

| Document | Update |
|---|---|
| `30-gpu-compute-optimization.md` | Add a note that doc 34 owns sequencing; add hardware traversal ahead of memory/specialization; keep A–E as the detailed workstreams |
| `07-parity-roadmap.md` §4 | Replace "if tetopath adopts an intersection table" with the OV1 hardware gate; define the SW-oracle vs HW-PSNR split |
| `21-kernel-shader-load.md` | K4 landed in the OV4 specialization slice; record the five-constant key set, per-entry masks, and the 32-variant compile cap (done 2026-10-29) |
| `36-refractive-caustics.md` | OV3.5 contract: photon emission/trace/gather, de-duplication with the OV3 MIS path, bindings 18–21, CPU oracle, gates, golden policy |
| `29-osl-gpu-compiler.md` | Wavefront is conditional on the measured `trace()` case, not the default OSL shape |
| `PROJECT.md` | Record the fused-megakernel + hardware-RT decision and the new phase order |
| `docs/README.md` / `docs/TODO.md` | Index this page; make OV0 the next actionable item |

---

## Open questions

- Is a primitive acceleration structure enough until animation/instancing, or
  does the scene plan need an instance structure earlier?
- Can shadow any-hit use a separate opaque structure/mask, or does the
  advance-and-continue loop for fake-shadow/alpha surfaces erase the hardware
  win?
- Which supported Apple GPUs lack hardware RT, and is the honest behavior a
  reported software path or a start-up error? This is a product decision, not a
  kernel detail.
- Should the software BVH remain a permanent test oracle, or is a CPU
  intersection reference enough once the layouts are settled?
- What is the smallest HW-vs-SW gate that catches a real intersection bug
  without hiding it behind a PSNR threshold?
- Does OSL Stage B really need a wavefront queue, or can closure packets stay in
  the fused loop with compaction only on `trace()`?
- Is `spp_per_pass = 4` still the right default once traversal is cheap?
- Do argument buffers land before OSL, or only when texture/OSL counts exceed
  the direct-binding budget?
- Does the 16-light ceiling removal need a light BVH at N = 32, or is a CDF
  enough until N > 64?
- Where do the baseline JSONL and golden hashes live so a later toolchain change
  can regenerate them without overwriting history?
