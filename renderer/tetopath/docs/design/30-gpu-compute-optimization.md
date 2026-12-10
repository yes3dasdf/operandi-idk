# 30 — GPU compute optimization plan

**Status:** proposed 2026-10-28; the OV4 function-constant subset and per-PSO
threadgroups landed 2026-10-29 (§5.1–§5.2). The texture and remaining
specialization items remain design only.
**Sources:** `03-kernelplan.md` (frozen transport contract),
`21-kernel-shader-load.md` (K0–K4 shader-load work, specialization landed),
`23-progressive-publish.md` (in-flight batches, publish gate),
`22-pre-denoise-quality.md` (raw-film quality contract),
`14-quality-roadmap.md` (phases A–I, non-goals),
`29-osl-gpu-compiler.md` (the OSL workload this plan must serve),
`src/gpu/device.mm`, `src/gpu/kernels.metal`, `src/core/post.cpp`,
`src/core/supervisor.cpp`, `include/tetopath/shader_contract.h`.

**Decision:** optimization is **measurement-first and structural-first**. The
first three workstreams change how the host and GPU talk, how memory is laid
out, and how many kernels exist — before any sampling or denoiser work. Every
workstream names one metric it must move and one parity gate it must not break.
No target in this page is a promise; the ones that are estimates are marked
`unverified`.

**Sequencing update (2026-10-28).** `34-overhaul-phase-plan.md` now owns the
order. The `bench/` path-tracer lab confirms the fused-megakernel decision and
adds one structural move this page predates: **hardware traversal comes before
memory layout and specialization.** Read doc 34 for the phase plan and gates;
the workstreams below remain the detailed contracts. Two consequences: §3.1's
"optimize the megakernel first" now starts with OV1's acceleration structure,
and §7's wavefront requirement (E3) is conditional on a measured OSL `trace()`
case, not a default OSL shape.

## 0. Scope: one backend, one target

This plan assumes the backend decision that follows from the lighting and OSL
work: **Metal is the only render backend.** The CPU transport is demoted to a
test oracle and the OSL reference implementation (doc 29 §9), not a
user-selectable fallback and not an `Auto` escape hatch. Doc 29 §0 is the
compiler-side record of that decision and lists the tree's remaining fallback
switches; the backend-demotion slice closes them.

Consequences for this page:

- "Parity" means *CPU oracle vs Metal*, not *CPU renderer vs Metal renderer*.
- A feature that only exists on one side is a bug, not a fallback reason.
- Work that only makes the CPU faster is out of scope except where it is the
  oracle for a gate.
- The renderer targets Apple silicon first (M4 baseline below), with the
  oldest supported Mac as the thermal/memory floor.

## 1. Where the time goes today

These are observations from the current tree, not benchmarks. Each is a
candidate, and each is cheap to confirm with the instrumentation in §2.

| # | Finding | Evidence | Consequence |
|---|---|---|---|
| 1 | Every publish drains the GPU | `device.mm:1294` `[cb waitUntilCompleted]` | the host cannot encode the next batch while the GPU works |
| 2 | Every publish copies the film to the host | `device.mm:1381` `memcpy(rgb_out…)` | full-frame readback per display frame |
| 3 | Post is a host scalar loop | `post.cpp:429-449` (float copy, layers, display, Bayer/quantize) | per-publish CPU cost grows with resolution |
| 4 | Adaptive state is scanned on the host per publish | `device.mm:1322-1332` (`read_counts`, `all_converged`) | two O(pixels) scalar passes, twice per publish |
| 5 | Film/accum live in shared storage | `device.mm:1125,1135` | fine on Apple silicon, but invites host reads; no storage-mode policy |
| 6 | Scene buffers are rebuilt per generation | `device.mm:1107-1120` | churn; blocks an animation frame loop (doc 29 §6.6) |
| 7 | Image sampling is manual bilinear over a `float4` buffer | `kernels.metal:622-640` | 4 dependent loads + lerps per fetch; no mips, no anisotropy, 16 B/texel |
| 8 | ~~`Tri` is 192 B and is loaded whole per leaf test~~ **landed OV1** | `TriGeom` 48 B is the traversal record; `TriShade` 128 B is read once per accepted hit | traversal touches 48 B, not 192 B |
| 9 | ~~Leaf order is an extra indirection~~ **landed OV1** | buffers are emitted in BVH leaf order; `order[]` is gone | no dependent load per primitive |
| 10 | ~~BVH node is 48 B~~ **landed OV1** | `Node` is 32 B: packed bounds + 24-bit start / 8-bit count | less traffic per node; a wider/quantized node is still a later option |
| 11 | One thread per pixel, 4 spp per dispatch | `device.mm:1310` (`per_pass = min(4, spp)`) | no load balancing; divergence has no compaction |
| 12 | ~~One transport PSO, no function constants~~ **landed OV4 for the five validated bits** | `shader_contract.h` `kFc*`; per-key PSO registry | remaining feature families (transmission, sheen, OSL) still share the un-specialized path |
| 13 | 16 direct bindings plus one tier-1 argument buffer for images (OV4b), no broader argument-buffer ABI | `TransportBinding` | binding limit and per-resource setup cost as OSL/texture counts grow |
| 14 | `Frame` is 2432 B via `setBytes` per pass | `device.mm:1245`, `shader_contract.h` | 16 inline `Light`s (2048 B) dominate; also the 16-light ceiling |

Items 1–4 are the highest ratio of win to risk, and none of them changes the
image. Item 7 changes the data contract and needs the parity gate; items 8–10
landed in OV1 and are covered by `gpu_parity`.

## 2. Measurement contract

Nothing in §3–§7 lands without a number.

### 2.1 Metrics

| Metric | Source | Used by |
|---|---|---|
| wall ms/frame, ms/pass, ms/publish | `MTLCommandBuffer.GPUStartTime/GPUEndTime`, host clocks | A, C |
| host wait ms | the existing `wait_seconds` counter (`device.mm`) | A |
| samples/s, rays/s | `RenderStats` / bench harness | C, D |
| bytes touched per traversal test | audit + counters | B |
| effective bandwidth (GB/s) | buffer bytes × accesses / GPU time | B |
| occupancy proxy | `MTLComputePipelineReflection` (`maxTotalThreadsPerThreadgroup`), Xcode GPU capture | C |
| registers/spills | `metal -frecord-sources` / Xcode capture | C |
| PSO compile ms | `ShaderLoadStats` | C, E |
| OSL compile ms, OSL hit ms | doc 29 §9 `osl_bench` | E |

### 2.2 Bench harness

`tools/gpu_bench.sh` (new) renders a fixed set at fixed seeds and prints the
table above as JSON:

| Fixture | Why |
|---|---|
| `demo` (analytic sphere/plane) | pure transport, no BVH |
| `example1` (mesh + textures) | BVH + texture path |
| `mandelbulb` (doc 29) | no BVH, no textures, extreme ALU |
| lighting stress (32+ lights) | light loop and shadow rays |

Rules: same seeds, same spp, same resolution (640×360 default; 1080p for
publish-path checks), three runs, report median. Baselines live in this page
and are updated only with a matching harness change.

### 2.3 Gate shape

Each workstream must (a) move its named metric by at least the stated target,
(b) keep `gpu_parity` green, and (c) not regress any other fixture by more than
2%. A win that only helps the analytic fixture is treated as no win.

## 3. Workstream A — the host/GPU boundary (highest ROI)

The steady-state publish path is fully synchronous; that is the first thing to
fix, and it does not touch shader math.

| Step | Change | Target |
|---|---|---|
| A1 | No `waitUntilCompleted` in the steady state. Publish from `addCompletedHandler` / `MTLSharedEvent`; keep ≤2 publishes in flight | host wait ≈ 0; `wait_seconds` reported, not incurred |
| A2 | Move the post stack to GPU compute (`apply_layers`/display/quantize as kernels over the film) | zero float→byte CPU work per publish |
| A3 | Present without a full readback: render into a `CAMetalLayer` drawable (or blit to a shared texture only on save) | no `memcpy` on the display path |
| A4 | Resolve film **and** AOVs on GPU; drop host `resolve_aovs` and the per-publish `read_counts` scans | one resolve dispatch, no host loop |
| A5 | Persistent scene buffers across generations; `MTLHeap` for transient accum/film | no per-frame allocation churn |
| A6 | Second queue for post/denoise with shared events | transport and post overlap |

A1–A4 are the difference between "GPU renders" and "GPU renders while the host
does bookkeeping". Target for the whole workstream: `unverified` ≥2× at the
app's 30 ms publish cadence, exact image parity.

Risk: dropping `waitUntilCompleted` removes the current error-checking
synchronisation point. A completed-handler error path and a bounded in-flight
cap must replace it before A1 lands.

## 4. Workstream B — memory layout

### 4.1 Split the triangle record (landed OV1, 2026-10-28)

`Tri` mixed intersection data (`v0,v1,v2`) with shading data (`sn0..2`,
`uv0..2`, `material`, rounded-edge fields). The leaf test touched the whole
struct. The GPU records are now:

```
TriGeom   48 B   v0, v1, v2                        — read by traversal
TriShade 128 B   sn0..2, uv0..2, material, e0..2   — read once per hit
```

The geometric normal is derived from `TriGeom`, so it does not need a stored
copy. The acceleration-structure primitive id is the `TriShade` index; shading
fetches it only on an accepted hit. `gpu_parity` stays exact (same triangles,
same leaf order).

### 4.2 Compact the BVH node (landed OV1)

`Node` is 32 B: packed 3-float bounds plus a 24-bit leaf start and 8-bit leaf
count (`start_count`). A 4-wide quantized node remains a later option if a
capture shows node traffic dominating; the current width is the smallest that
keeps a 2-wide tree and the full primitive range without a scale table.

### 4.3 Kill the leaf indirection (landed OV1)

`order[]` existed to reorder triangles without moving them. `device.mm` now
emits `TriGeom`/`TriShade` in BVH leaf order, so a leaf is one contiguous
range and the dependent `order[i]` load is gone. The CPU `tri_order` remains
the source of that ordering for the software oracle.

### 4.4 Hardware textures (landed OV4b)

Upload `TexImage` as a mipmapped `RGBA32Float` `MTLTexture`, and sample it with
a `constexpr sampler` through a tier-1 `ImageTextures` argument buffer. This
replaces manual bilinear over `float4` buffers and is the one documented
filtering change, so it ships with its own manual-vs-hardware parity case
(mean `0.000371`, max `0.068`, big `0.0000%` on the M4).

Two parts of the original sketch did not ship and must not be claimed:
sampling uses explicit `level(0)` because implicit derivatives are undefined in
the divergent kernel, so the mip chain is uploaded but not selected and
minification aliasing is unchanged; ray-cone LOD is the follow-up. `RGBA32Float`
keeps oracle parity, so the 4× memory win for 8-bit sources waits for a
half/8-bit format with its own quantization case.

### 4.5 Tables and bindings

- Keep `Material`/`Texture` as packed structs, but audit the hot fields into a
  SoA layout if the capture shows cache misses.
- The image surface uses a tier-1 argument buffer (`ImageTextures`, transport
  14 / caustic 11) because 64 texture handles do not fit direct bindings.
  Broader tier-2 adoption still waits for texture/OSL counts to make the other
  16 direct bindings a limit. Doc 21 §2 records the option.

Target: memory traffic per sample down; no image change. B4 is the only step
here that can change pixels (filtering), so it ships with its own parity case
and an explicit "manual vs hardware sampling" tolerance.

## 5. Workstream C — kernels and specialization

### 5.1 Un-defer K4 (function constants) — **landed subset**

Doc 21 deferred per-variant specialization behind a measured cost. OV4 landed
the five validated bits as `[[function_constant]]` gates:

```
aov_geometry, aov_surface, adaptive, images, mesh_bvh
```

Compile on demand per used key, cache by `ShaderKey::hash()`, cap variants per
entry, and report cumulative/last compile ms in `ShaderLoadStats`. The PSO
registry and per-entry `entries.json` subset are the contract (doc 21 §4.6).

The remaining families below are **not** function constants yet; they stay
runtime branches until each has a measured per-variant win and a parity case:

```
has_textures, transmission, sheen, coat, detail_maps,
has_analytic_lights, has_osl, light_linking, blockers
```

### 5.2 Threadgroup sizing

`kWorkgroupX/Y = 16×16` is the manifest default, not a global dispatch
constant. OV4 selects the manifest workgroup per PSO, clamped to
`maxTotalThreadsPerThreadgroup`, and `--tg` overrides transport only.
Measuring 8×8, 16×16, 128, and 64 against `threadExecutionWidth` is still the
next scheduling task; a register-heavy transport usually prefers fewer threads
per group.

### 5.3 Divergence and shadow batching

- Batch all shadow rays for a hit before shading (coherent direction per light).
- Sort shadow work by light where the harness shows divergence.
- Add `simd_ballot`-based compaction only after C1 lands; compaction on a
  fused loop often costs more than it saves.

### 5.4 Stack and locals

The 64-entry `int stack[64]` plus the shading state is a register-pressure
risk. Check spills on the M4 baseline; if spills appear, move the traversal
stack to threadgroup memory behind a measured flag.

Target: ≥1.5× at equal spp on the mesh fixture (`unverified`), with parity.

## 6. Workstream D — sampling and transport (after A–C)

These are the lighting and estimator fixes already identified, expressed as
compute work:

| Step | Change | Note |
|---|---|---|
| D1 | Remove the 16-light array; light buffer + count + importance sampling (CDF or BVH) | also removes the Metal fallback reason |
| D2 | Light sampling + MIS in indirect bounces | prerequisite for per-light indirect attribution |
| D3 | Russian roulette and path termination policy | doc 14 Phase D |
| D4 | Tile-based adaptive gate (per-tile convergence, fewer dispatches) | replaces per-pixel scans over the whole frame |
| D5 | Per-light attribution buffers | opt-in; memory ×N |
| D6 | GPU denoise | only after doc 22 allows it; never in the quality gate |

D1/D2 are the same work that removes two of the documented Metal fallbacks, so
they are scheduled by lighting need, not by this page.

## 7. Workstream E — what OSL needs from the compute layer

Doc 29 defines the language contract; this is the performance contract.

| Step | Requirement | Why |
|---|---|---|
| E1 | Per-program `MTLLibrary`, linked into the transport PSO through `MTLLinkedFunctions` + a visible function table, cached by program set | avoids recompiling the 1,500-line transport per shader; link + PSO creation is the measured cost, not source compilation |
| E2 | Off-thread compile + prewarm (K2 pattern), never on a sample dispatch | compile latency must not appear in frame time |
| E3 | Wavefront shade queue with compaction for Stage B / `trace()` programs | per-lane closure counts and rays destroy the fused loop |
| E4 | Closure packet in device memory; argument buffer for program params | bounded, aligned, no per-hit allocation |
| E5 | Cache keyed by (`.oso` hash, `oslc`, MSL version, feature constants) | deterministic reuse |
| E6 | SDF march fast path: bound-box early out, `t > best.t` cutoff, normal re-use of the last DE | the Mandelbulb's cost is ALU, not memory |

E3 is the one that can invalidate the current transport shape. It is gated on
the M4 measurement in doc 29 §5.4; if Stage A only is in use, the fused loop
stays.

## 8. Staged plan and targets

| Stage | Scope | Exit criteria |
|---|---|---|
| **O0 — baseline** | harness, counters, this page's table filled with real numbers | numbers recorded; no code path changed |
| **O1 — boundary** | A1–A4 | no host wait in steady state; publish cost `unverified` <2 ms at 640×360; image exact |
| **O1.5 — traversal** (landed OV1, 2026-10-28) | doc 34 OV1: hardware acceleration structure, compact geometry, HW-vs-SW gate | hardware path is the production path; software BVH is the oracle; mesh fixture measured 2.00× on min / 1.82× on median in `bench/tetopath_results/2026-10-28-ov1/` |
| **O2 — memory** | B1–B5 | ≤64 B/traversal test; hardware textures with mips; image exact except the documented sampling case |
| **O3 — specialization** | C1–C4 | per-key PSOs; no spills on the baseline; `unverified` ≥1.5× at equal spp |
| **O4 — transport** | D1–D3, C3 | 32+ lights at Metal parity; MIS green; rays/s up |
| **O5 — OSL** | E1–E6 (with doc 29 M2–M4) | compile budget met; OSL hit cost within `unverified` 8× of the analytic path |
| **O6 — publish path** | A2/A3 + D6 | zero CPU work per published frame; denoise optional and outside quality gates |

Ordering rationale: O1 is cheap, reversible, and unblocks everything else; O2
makes O3 measurable (register pressure is partly a memory problem); O4 is
scheduled with the lighting fixes; O5 cannot be tuned before O2/O3 because the
OSL runtime allocates and diverges.

## 9. Guardrails

1. **Parity first.** Every workstream ships with a CPU-oracle/Metal gate. A
   change that only improves one fixture is not a win (§2.3).
2. **No fast-math in gates.** `MTLCompileOptions.fastMathEnabled = NO` for
   parity builds; the fast path is a separate, measured variant.
3. **No new runtime dependencies.** The OSL compiler is an authoring tool
   (doc 29 §2.2). Denoise stays optional.
4. **No rasterization shortcuts.** No shadow maps, no cached light-leak
   buffers, no screen-space GI. Doc 28 §11 already refuses them; this page
   keeps that refusal.
5. **No vendor data.** No archive bytes, hashes, or identifiers in benchmarks
   or captures.
6. **Thermals and memory.** Bench on the oldest supported Mac as well as M4;
   a laptop result that only holds for 40 s is not a target.
7. **Capture discipline.** Every claim in this page links to a capture or a
   harness output once O0 lands; estimates stay marked `unverified`.

## 10. Not adopted

- Shadow maps, cached shadow atlases, screen-space contact shadows
  (path-traced occlusion instead; doc 28 §11).
- Mesh shaders, meshlets, splats, virtual textures (doc 14 §13).
- Neural denoise/NRC/AI light sampling.
- Multi-GPU and cross-vendor abstraction (the seam is doc 21's manifest, not a
  second backend).
- Micro-optimizing the CPU reference beyond its oracle role.

## Open questions

- Is argument-buffer tier 2 worth it before the OSL closure packet lands, or
  only when texture counts exceed the direct-binding budget?
- Should accum/film move to private storage with an explicit blit, or stay
  shared for the CLI's synchronous path?
- Does the wavefront rewrite (E3) need to land before Stage B, or can Stage B
  ship fused and be measured?
- Is a GPU denoiser a kernel we own (doc 22's rule) or an optional dependency?
- Where does the frame clock live for animated sequences — supervisor or app?
- Do we adopt `MTLBinaryArchive` for the fixed PSOs, given it is
  device/OS-specific and doc 21 §7 rejected a binary cache for cold start?
