# 71 — NVIDIA port: SPIR-V restart plus a pinned CUDA 12 acceleration layer

**Status:** Plan adopted 2026-12-21. No code. Implementation starts at N0 when
the NVIDIA development machine arrives.
**Decision owner:** maintainer.
**Sources:** `archive/spv/README.md` (the restore point),
`docs/design/21-kernel-shader-load.md` §7 (the original trade-off),
`docs/design/03-kernelplan.md` (the "reopen only with a real second backend"
clause this plan invokes), `docs/design/29-osl-gpu-compiler.md` §0.3 (the
second-backend refusal this plan supersedes for NVIDIA targets),
`docs/design/70-gpu-simulation-bench.md` (measure-before-productize
discipline), `docs/additions/tetopath-spirv-restart.md` (the additions-side
tracker entry), and the 2026-12-21 toolchain survey (CUDA 12.9.2 is the newest
12.x; MoltenVK ray-tracing status; OIDN's CUDA device).

---

## 0. Summary

The renderer is Metal-only. `docs/design/03-kernelplan.md` retired the
GLSL → SPIR-V seam on 2026-10-28 with an explicit reopen condition: *"Reopen
only with a real second backend."* A port to NVIDIA hardware is that backend:
there is no Metal on NVIDIA GPUs outside macOS, so the realistic target is a
Vulkan backend, and Vulkan consumes SPIR-V.

The plan has two tracks with different jobs:

1. **SPIR-V/Vulkan — the required, portable path.** Everything renders
   through it. It must stand completely alone on NVIDIA, AMD and Intel on
   Windows and Linux. Restarting `archive/spv/` is its phase one.
2. **CUDA 12 — an optional, removable accelerator, pinned at 12.9.2.** It
   never carries the render. Its first two jobs are the ones CUDA is
   measurably best at on this renderer's workload: NRC's tiny-MLP training on
   tensor cores, and OIDN's CUDA denoise device. A build with the CUDA layer
   compiled out must pass the whole parity suite.

**Decision:** adopt the phase plan N0–N7 below. Metal stays primary on macOS
throughout. The CUDA pin moves only by a recorded decision. No OptiX, no CUDA
render path, no third backend.

---

## 1. The two-track shape

```
                 ┌────────────────────────────┐
   .mrx packet →  │ tetopath core (portable C++)│
                 └──────────┬─────────────────┘
                            │  one device interface
        ┌───────────────────┼──────────────────────┐
        ▼                   ▼                      ▼
  device.mm (Metal)   device_vk.cpp (Vulkan)   CPU oracle
  macOS primary       SPIR-V family, required  test oracle only
        │                   │
        │             ┌─────┴──────────────────┐
        │             │ optional CUDA 12.9.2   │
        │             │ NRC training · OIDN    │
        │             └────────────────────────┘
        ▼
  gpu_parity gates (same tolerances, every backend)
```

The contract is the port's foundation, and it was built for this day:
`src/gpu/entries.json` records a `set`/`binding` pair for every binding
(deliberately kept "as a stable identity, not a Vulkan binding", design 21
§3), function-constant feature gates, workgroup sizes and struct sizes.
`gen_metal_manifest.py` and `include/tetopath/shader_contract.h` enforce them
at build time. On Vulkan the `set`/`binding` identity simply *becomes* the
descriptor layout; nothing about the contract's shape changes.

## 2. What the survey found (2026-12-21)

| Fact | Value | Source |
|---|---|---|
| Newest CUDA 12.x | **12.9.2** (the final 12.x; 13.x exists: 13.0 Aug 2025 → 13.5.1 Dec 2026) | NVIDIA toolkit archive |
| CUDA 12.x driver window | ≥ 525 (minor-version compatibility, within 12.x); 12.9 U2 pairs with ≥ 575.57.08 Linux / ≥ 576.57 Windows | CUDA release notes, tables 3–4 |
| CUDA 13 driver floor | ≥ 580 — a 13.x pin would strand older drivers for no renderer benefit | CUDA release notes |
| OIDN CUDA device | Since OIDN 2.0; building it needs CUDA Toolkit **12.8+**; current OIDN also compiles with CUDA 13, so the pin does not strand the denoiser. This repo pins OIDN **2.5.1** prebuilt, macOS-only today (`scripts/fetch_oidn.sh`) | OIDN changelog + downloads |
| MoltenVK baseline | 1.3.0 (2025-04-27) adds Vulkan 1.3, `VK_KHR_robustness2`, `VK_EXT_external_memory_metal`; current 1.4.2 exposes **no `VK_KHR_ray_query`** on macOS | MoltenVK What's New; Sept 2026 field report |
| MoltenVK ray tracing | Opt-in experimental: `VK_KHR_acceleration_structure` / `ray_query` / `ray_tracing_pipeline` behind `MVK_CONFIG_ENABLE_EXPERIMENTAL_RAY_TRACING=1` (PR #2771, WIP mid-2026; community-verified working on an M5 Max, Oct 2026; third-party 1.4.2 patches exist) | PR #2771; follow-up reports |

Conclusions: pin **CUDA 12.9.2** (largest driver window, final 12.x, satisfies
OIDN's 12.8 floor); develop the non-RT Vulkan path on mainline MoltenVK on the
Mac; treat MoltenVK ray tracing as an iteration convenience only — the RT gate
runs on real NVIDIA hardware.

## 3. What restarts, and what the seam does not cover

`archive/spv/` (archived 2026-10-28, unbuilt since) holds `film.comp` (GLSL
450), the pre-native contract `entries.json` with its `reflection` block, the
reflection-driven `gen_shader_manifest.py`, and generated `film.spv` /
`film.reflect.json` / `film.msl` reproductions. Its README carries a five-step
restore recipe ending in a SPIR-V → `spirv-cross --msl` → metal round trip —
which runs entirely on macOS.

The seam restarts small and then grows, and the plan must not conflate the
two:

- **Restart the seam** (N1): restore the toolchain and the archived pipeline.
  One day of work, zero behaviour change.
- **Port the family** (N2–N5): today the family is **18 native-MSL entries**
  (`render_sample`, `resolve_film`, `display_film`, ten post-chain passes,
  `trace_caustic_photons`, `nrc_train`, `denoise_prepare`, `denoise_resolve` —
  schema 2, contract version 24), ~7,800 lines of `kernels.metal`, an
  ~8,000-line ObjC++ host (`device.mm`), Metal hardware ray tracing (binding
  15 `acceleration_structure`), a Metal argument buffer for OSL resources
  (binding 30), and a ~4,700-line OSL → MSL emitter.

## 4. Metal → Vulkan mapping

| Today (Metal) | Vulkan/SPIR-V counterpart | Risk |
|---|---|---|
| `kernels.metal` → `metallib` at build time, contract-checked | GLSL → `glslangValidator -V --target-env vulkan1.2` → `.spv`, `spirv-val` gate | Low — same gate shape |
| `entries.json` `set`/`binding` + `msl_index` | The same set/binding *becomes* the descriptor layout; `msl_index` retires to Mac metadata | Low |
| Function constants (`function_constants`) | SPIR-V specialization constants — 1:1, same variant keys | Low |
| `MTLBinaryArchive` (K3 warm launches) | `VkPipelineCache` + driver disk cache | Low |
| `dummy_bytes: 16` optional buffers | Always-bound dummy buffers or `VK_KHR_robustness2` `nullDescriptor` (in MoltenVK 1.3.0+) | Low |
| Metal argument buffers (`osl_resources`, binding 30) | Descriptor sets; large OSL texture sets → bindless (`VK_EXT_descriptor_indexing`) | **High** — biggest single mapping; decided in N3 with real OSL scenes |
| Metal intersector + `MTLAccelerationStructure` | `VK_KHR_acceleration_structure` + `VK_KHR_ray_query`, GLSL `GL_EXT_ray_query` | **High** — BVH build/update in `device.mm` moves to `vkAccel` |
| OSL → MSL emitter (design 29) | Second emission target: OSL → GLSL/SPIR-V; the stdlib table, frontend and conformance gates carry over | High — a second full emitter target |
| MetalFX in the denoise A/B | Not portable; OIDN (CPU today, CUDA device in N6a) and À-trous carry the Vulkan path; MetalFX stays a macOS-only device option | Low — already an A/B option |
| NRC (`nrc_train`) | Self-contained Adam-trained tiny MLP; no NVIDIA SDK anywhere in the tree. CUDA accelerates it in N6b; the Vulkan path keeps the compute kernel | Low |
| `shell.mm` + `CAMetalLayer` presentation | Vulkan swapchain inside `device_vk` | Medium, tetopath-app only |

## 5. Authoring shape

- **Non-RT kernels** (film, display, the ten post passes, denoise, NRC, the
  caustic tracer's non-RT parts): author GLSL once. On macOS, `spirv-cross
  --msl` produces the Metal side — exactly what the pre-archive pipeline did —
  so one source is validated in both directions on the maintainer's Mac.
- **RT kernels** (`render_sample`, `trace_caustic_photons`): dual-source. MSL
  `intersector` has no SPIR-V→MSL lowering from `rayQueryEXT` (and never did —
  this is why `render_sample` was native MSL even before the archive). Keep
  MSL and GLSL side by side, held together by the contract (same entry names,
  same set/binding, same struct sizes) and the existing `gpu_parity` gates.
  The cost is two files, not two renderers.

## 6. Phases

Each phase names its done-when. Nothing starts before the machine exists
except N1, which is Mac-only.

- **N0 — dev-machine bring-up + toolchain pin.** Install CUDA **12.9.2**
  (provisioned like `fetch_oidn.sh` pins — decide fetched vs system in this
  phase and record it), the Vulkan SDK (validation layers, glslang, spirv-val,
  spirv-cross, Nsight Graphics), and the driver floor (≥ 575.57 Linux /
  ≥ 576.57 Windows for 12.9 U2; any 12.x-compatible driver ≥ 525 runs a
  12.9-built binary). Record the probe results in §8. Build the CPU oracle on
  the machine — the C++ core is portable and `device.mm` is Mac-only, so this
  proves the tree compiles non-Mac. *Done when:* the `--cpu` smoke gates pass
  on the dev machine and §8's probe table is filled in.
- **N1 — SPIR-V seam restore (Mac, zero behaviour change).** Follow the
  archive README's five steps behind a build switch: restore `film.comp` /
  `entries.json` / `gen_shader_manifest.py`, re-wire the SPIR-V stage in
  `build.sh`, restore the film entry's contract-version-1 fields for the
  SPIR-V variant. *Done when:* `build.sh` compiles, validates and reflects
  `film.spv`, and the round-tripped MSL passes the existing
  `shader_contract` and `gpu_parity` gates unchanged.
- **N2 — non-RT family to GLSL.** Film/display/post/denoise/NRC/caustic-trace
  GLSL; `entries.json` gains `origin: "glsl"`; `gen_metal_manifest.py` learns
  to validate a SPIR-V side-by-side. *Done when:* every non-RT entry renders
  through SPIR-V with CPU-oracle parity and Metal output unchanged.
- **N3 — `device_vk.cpp` on MoltenVK (Mac).** Vulkan 1.3 required (dynamic
  rendering, sync2, timelines) behind the same internal device interface
  `device.mm` implements today; `build.sh` already keeps the C++ core
  portable and the ObjC++ seams separate. Decide the OSL-resource descriptor
  strategy here. *Done when:* a full scene renders with parity vs Metal on
  the same Mac, including a real OSL scene.
- **N4 — ray tracing.** `vkAccel` build/update + `GL_EXT_ray_query` in the
  two RT kernels, dual-sourced per §5. Mac-side iteration may use MoltenVK's
  experimental RT (`MVK_CONFIG_ENABLE_EXPERIMENTAL_RAY_TRACING=1`) or the
  1.4.2 patches, but the gate runs on the NVIDIA machine. *Done when:* the
  caustic and BVH parity gates pass on both backends at today's tolerances.
- **N5 — OSL → SPIR-V emitter target.** The MSL emitter gains a GLSL/SPIR-V
  target; the stdlib table, source frontend and conformance gates are shared.
  *Done when:* an OSL conformance gate equivalent passes on Vulkan.
- **N6 — CUDA 12.9.2 acceleration layer (opt-in, off by default).**
  - *N6a denoiser:* the denoise A/B's `device` enum (`auto|cpu|metal`,
    postfx-phase) gains `cuda` — OIDN's CUDA device, falling back by the
    existing named-report rules. Where the platform allows, buffers import
    Vulkan memory instead of round-tripping through the host.
  - *N6b NRC training:* tensor-core training behind the same
    `NrcParams`/`NrcSample`/`NrcStats` structs and the same stats reporting.
    cuBLASLt first; a hand-written WMMA kernel only if the measurement lab
    says so (design 70's discipline: measure, then productize).
  - Gates: the **entire** parity suite must pass with the CUDA layer compiled
    out (`TETOPATH_CUDA=0` build). CUDA is never a silent fallback — the
    no-placebo rules apply, and `OtStatus.denoise` gains the CUDA name when
    it runs. *Done when:* on the dev machine, the A/B names the CUDA device,
    NRC training runs without regressing transport parity, and the
    CUDA-less build is fully green.
- **N7 — validation, packaging, nightly.** The golden-parity CLI/library film
  test (`TETOPATH_CLI=1`) on NVIDIA; an Nsight Graphics pass; Windows and
  Linux targets in `scripts/build-tetopath.sh` (and `fetch_oidn.sh` gains
  non-Mac pins); Operandi's `share/tetopath` resources carry SPIR-V + manifest
  (the `TETOPATH_METALLIB` / `TETOPATH_SHADER_MANIFEST` envs gain a Vulkan
  reading — naming decided then); `ot.h` changes only if resource handoff
  changes, and then both ABI numbers bump per the repo rule. A nightly runs on
  the dev machine, mirroring the Mac launchd nightly (docs/CI.md). *Done
  when:* golden parity and the Preview smoke pass on both Linux and Windows,
  and the nightly report lands like the Mac one.

## 7. What stays true during the port

- **Metal stays primary on macOS** until N7 proves otherwise; the maintainer's
  machine is a Mac and every existing gate runs there.
- **One renderer, two shader provenances, one contract.** No third backend, no
  CUDA render path, no OptiX in this plan. Entry names, manifest shape,
  set/binding identity, struct sizes and the `--check` gate are the port's
  acceptance criteria, inherited rather than reinvented.
- **No parity loosening.** Tolerances are re-measured on the first NVIDIA run
  and recorded; a Vulkan result that misses them is a bug to fix, never a
  tolerance to widen.
- **The pin moves only by decision.** CUDA 12.9.2 → a later 12.9.x patch or a
  13.x is a recorded decision in this doc, like `rust-toolchain.toml` at the
  repo root; it is never bumped silently by a rebuild.
- **CUDA is removable.** It is an accelerator on top of the required Vulkan
  path; the gates in N6 are what keep it honest.
- New build/runtime dependencies (Vulkan SDK tools, cuBLASLt when N6b lands)
  are recorded with their licences in `docs/DEPENDENCIES.md`. NVIDIA and
  Khronos SDK documentation is ordinary third-party material; the repo's
  clean-room rules are unaffected.

## 8. N0 probe record (fill in when the machine arrives)

| Probe | Result |
|---|---|
| OS + driver (`nvidia-smi`) | — |
| `vulkaninfo`: API version, `VK_KHR_ray_query`, `VK_KHR_acceleration_structure`, `VK_EXT_descriptor_indexing`, subgroup size | — |
| `glslangValidator --version`, `spirv-val`, `spirv-cross` | — |
| GPU (arch, VRAM, compute capability) | — |
| OIDN 2.5.1 (or newer) tarball device inventory for this OS (`OIDN_DEVICE_TYPE_CUDA` present?) | — |
| CPU-oracle gate run | — |

## 9. Open questions

1. **Which OS first** on the dev machine (Linux or Windows)? Both are N7
   targets; N0 records the answer.
2. **Fast-math parity** — design 03's standing question about MSL fast-math vs
   strict IEEE applies twice over: glslang and the NVIDIA driver each have
   their own. Re-measure the parity tolerances on the first NVIDIA run.
3. **Bindless boundary** — `VK_EXT_descriptor_indexing` bindless vs plain
   descriptor sets sized to the scene for OSL resources. Decided in N3 with
   real OSL scenes, not before.
4. **NRC on cuBLASLt vs hand WMMA** — measured in N6b under design 70's lab
   discipline; whichever wins must also win the parity stats gate.
5. **OIDN prebuilt inventory** — do the official Linux/Windows release
   tarballs carry the CUDA device, or does the CUDA path build OIDN from
   source with `OIDN_DEVICE_CUDA=ON` (toolkit 12.8+)? Answered by the N0
   probe.
6. **MoltenVK RT route for Mac-side N4 iteration** — PR #2771's env var, the
   third-party 1.4.2 patches, or no Mac RT development at all. Decide in N3
   from how the experimental build behaves on the maintainer's Mac.
7. **OptiX probe** — deliberately out of this plan. Revisit as its own
   decision only if N4's ray-query performance disappoints on NVIDIA.
8. **`TETOPATH_METALLIB` naming** — alias or rename when the installed
   resources become SPIR-V + manifest. Touches Operandi's env contract, not
   `ot.h`; keep the ABI out of it unless resource handoff changes.

## 10. Relation to other docs

- Invokes the reopen clause in `docs/design/03-kernelplan.md` (open questions)
  and the "real second backend" condition in `docs/design/21-kernel-shader-load.md`.
- Supersedes design 29's "Second backend: none; no Vulkan, no SPIR-V, no
  GLSL" for NVIDIA targets when N1 lands; that refusal remains the rule on
  macOS until N7.
- The additions-side entry is `docs/additions/tetopath-spirv-restart.md`;
  this doc is the plan of record for the renderer.
