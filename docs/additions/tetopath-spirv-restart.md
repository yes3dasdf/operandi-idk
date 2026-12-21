# Restarting SPIR-V for the NVIDIA port of tetopath

**Status:** Exploring — plan adopted 2026-12-21, no code. The renderer-side
plan of record is `renderer/tetopath/docs/design/71-nvidia-cuda-spirv-port.md`
(phases N0–N7); this entry tracks it from the additions side. The NVIDIA
development machine is expected soon; N0 (bring-up) starts on arrival, and N1
(Mac-only seam restore) may start before that.
**Decision owner:** maintainer.
**Related:** [tetopath-replaces-cycles.md](tetopath-replaces-cycles.md) (tetopath
is the only renderer in this fork), [tetopath-live-renderer.md](tetopath-live-renderer.md),
[postfx-phase.md](postfx-phase.md) (the denoise A/B this extends),
`renderer/tetopath/archive/spv/README.md` (the restore point this plan restarts),
`renderer/tetopath/docs/design/21-kernel-shader-load.md` §7 (original trade-off),
`renderer/tetopath/docs/design/03-kernelplan.md` (the reopen clause this plan invokes).

## The one-line premise

The archived GLSL → SPIR-V seam says it should come back "only with a real
second backend" (`docs/design/03-kernelplan.md`, open questions). A port to
NVIDIA hardware **is** that second backend: there is no Metal on NVIDIA GPUs
outside macOS, so the realistic target is a Vulkan backend, and Vulkan
consumes SPIR-V. Restarting the SPIR-V family is therefore not a revisit of a
rejected idea — it is the condition the rejection named.

## The two tracks (design 71)

1. **SPIR-V/Vulkan — the required, portable path.** Everything renders
   through it; it must stand alone on NVIDIA, AMD and Intel on Windows and
   Linux.
2. **CUDA 12 — an optional, removable accelerator, pinned at 12.9.2.** It
   never carries the render. First jobs: NRC's tiny-MLP training on tensor
   cores, and OIDN's CUDA denoise device (the A/B's `device` enum
   `auto|cpu|metal` gains `cuda`). The whole parity suite must pass with the
   CUDA layer compiled out.

## The CUDA 12 pin (why 12.9.2)

- **12.9.2 is the newest and final 12.x** (13.x exists — 13.0 Aug 2025 through
  13.5.1 Dec 2026 — but requires driver ≥ 580, widening the support floor for
  no renderer benefit).
- The 12.x family runs on **any driver ≥ 525** (minor-version compatibility);
  12.9 U2 pairs with ≥ 575.57.08 Linux / ≥ 576.57 Windows.
- **OIDN's CUDA device needs CUDA 12.8+ to build**, so the pin satisfies the
  denoiser too; current OIDN still compiles with CUDA 13, so the pin does not
  strand it later.
- The pin moves only by a recorded decision (like `rust-toolchain.toml`),
  never silently by a rebuild. Provisioning (fetched toolchain like
  `fetch_oidn.sh` vs system packages) is an N0 decision.

## What survives, ready to restart

`renderer/tetopath/archive/spv/` (archived 2026-10-28, not built since):

| Path | Restart role |
|---|---|
| `film.comp` | Proves the GLSL authoring style, struct layout and entry-point conventions |
| `entries.json` | The pre-native-Metal contract shape, including the `reflection` block fields |
| `gen_shader_manifest.py` | The reflection-driven manifest generator (spiritual twin of `tools/gen_metal_manifest.py`) |
| `generated/film.spv/.reflect.json/.msl` | Reproductions of the full pipeline output, useful as golden references |
| the README's "How to restore" | A five-step restore recipe, written to be followed verbatim |

The restore recipe rebuilds `resolve_film` through SPIR-V and cross-compiles
it back to MSL with `spirv-cross` — on macOS, with no NVIDIA hardware. That
matters: only the RT gate (N4) needs the NVIDIA machine, because mainline
MoltenVK exposes no `VK_KHR_ray_query` on macOS; Vulkan 1.3 and
`VK_KHR_robustness2` are there since MoltenVK 1.3.0, and experimental RT
(`MVK_CONFIG_ENABLE_EXPERIMENTAL_RAY_TRACING=1`, PR #2771) exists for
iteration only.

## What the seam does *not* cover — the honest scope

When archived, the family was two entries and only `resolve_film` was SPIR-V;
`render_sample` was native MSL even then. Since then the renderer grew into a
hard-fork production renderer. Today:

- **18 entries**, all `"origin": "native-msl"` (`render_sample`, `resolve_film`,
  `display_film`, 10 post-chain passes, `trace_caustic_photons`, `nrc_train`,
  `denoise_prepare`, `denoise_resolve`), schema 2, contract version 24.
- `src/gpu/kernels.metal` is ~7,800 lines; `src/gpu/device.mm` (the ObjC++
  Metal host) is ~8,000 lines; the OSL → MSL emitter is ~4,700 lines.
- `render_sample` and `trace_caustic_photons` use **Metal hardware ray
  tracing** (binding 15 `acceleration_structure`, function constant
  `mesh_bvh`).
- OSL resources arrive through a **Metal argument buffer** (binding 30
  `osl_resources`).
- The denoise A/B offers a **MetalFX** device (postfx-phase.md).

So "restart SPIR-V" means two different-sized things, and the plan does not
conflate them:

1. **Restart the seam** — restore the toolchain and the archived pipeline
   (small, one day of work, zero behaviour change).
2. **Port the family** — re-author or translate 18 kernels, the RT paths and
   the OSL emitter target against a Vulkan device (large; this is the port).

## Metal → Vulkan mapping

The contract-first structure already made the decisions a port needs:

| Today (Metal) | Vulkan/SPIR-V counterpart | Risk |
|---|---|---|
| `kernels.metal` → `metallib` at build time (contract-first, fails the build) | GLSL → `glslangValidator -V --target-env vulkan1.2` → `.spv`, `spirv-val` gate | Low — same gate shape |
| `entries.json` `set`/`binding` + `msl_index` | The same set/binding *becomes* the descriptor layout; `msl_index` retires to Mac metadata | Low |
| Function constants (`function_constants` in entries.json) | SPIR-V specialization constants — a 1:1 match, same variant keys | Low |
| `MTLBinaryArchive` (K3 warm launches, design 21 §7) | `VkPipelineCache` + driver disk cache | Low |
| `dummy_bytes: 16` for optional buffers | Always-bound dummy buffers or `VK_KHR_robustness2` `nullDescriptor` | Low |
| Metal argument buffers (`osl_resources`, binding 30) | Descriptor sets; large OSL texture sets → bindless (`VK_EXT_descriptor_indexing`) | **High** — biggest single mapping |
| Metal intersector + `MTLAccelerationStructure` | `VK_KHR_acceleration_structure` + `VK_KHR_ray_query`, GLSL `GL_EXT_ray_query` | **High** — BVH build and ray-queue code in `device.mm` moves to `vkAccel` |
| OSL → MSL emitter (design 29) | Second emission target: OSL → GLSL/SPIR-V; the stdlib table and `osl_conformance` gates carry over | High — a second full emitter target |
| MetalFX in the denoise A/B | Not portable; OIDN (CPU today, CUDA device in N6a) and À-trous carry the Vulkan path (MetalFX stays macOS-only) | Medium — already an A/B option, so nothing new to invent |
| NRC (`nrc_train`) | Self-contained Adam-trained tiny MLP kernel; no NVIDIA SDK anywhere in the tree — the Vulkan path keeps the compute kernel, CUDA accelerates it in N6b | Low |
| `shell.mm` + `CAMetalLayer` presentation | Vulkan swapchain inside a `device_vk` | Medium, tetopath-app-only |

## Authoring shape: single-source where possible, dual-source for RT

- **Non-RT kernels** (film, display, the 10 post passes, denoise, NRC, caustic
  trace minus its RT dependency): author GLSL once. On macOS, `spirv-cross
  --msl` produces the Metal side — exactly what the pre-archive pipeline did —
  so one source is validated in both directions on the maintainer's Mac.
- **RT kernels** (`render_sample`, `trace_caustic_photons`): dual-source. MSL
  `intersector` has no SPIR-V→MSL lowering from `rayQueryEXT` (and never did —
  this is why `render_sample` was native MSL before the archive). Keep MSL and
  GLSL side by side, held together by the contract (same entry names, same
  set/binding, same struct sizes) and the existing `gpu_parity` gates. Accept
  the cost; it is two files, not two renderers.

## Phases (full detail in design 71)

- **N0 — machine bring-up + toolchain pin**: CUDA 12.9.2, Vulkan SDK, driver
  floor; CPU-oracle gates pass on the dev machine; probe table filled in.
- **N1 — SPIR-V seam restore** (Mac, zero behaviour change): the archive
  README's five steps behind a build switch.
- **N2 — non-RT family to GLSL**: all non-RT entries through glslang with
  CPU-oracle parity; Metal output unchanged.
- **N3 — `device_vk.cpp`** on MoltenVK: full-scene parity vs Metal on the Mac,
  OSL descriptor strategy decided.
- **N4 — ray tracing**: `vkAccel` + `GL_EXT_ray_query`, dual-sourced; gate runs
  on the NVIDIA machine (MoltenVK RT is experimental, Mac iteration only).
- **N5 — OSL → SPIR-V emitter target**: conformance gates pass on Vulkan.
- **N6 — CUDA 12.9.2 layer** (opt-in, off by default): N6a OIDN CUDA device in
  the denoise A/B; N6b NRC training on tensor cores (cuBLASLt first, WMMA only
  if the measurement lab says so); the CUDA-less build stays fully green.
- **N7 — validation + packaging**: golden-parity CLI/library film test on
  NVIDIA, Nsight pass, Windows/Linux in `scripts/build-tetopath.sh`,
  `TETOPATH_METALLIB` env gains a Vulkan reading, `ot.h` untouched unless
  resource handoff changes (then both ABI numbers bump), nightly on the dev
  machine like the Mac launchd one.

## What stays true during the port

- **Metal stays primary on macOS** until N7 proves otherwise; the fork's
  maintainer machine is a Mac and every existing gate runs there.
- **No third backend, no CUDA render path, no parity loosening.** One
  renderer, two shader provenances, one contract. `gpu_parity` and the CPU
  oracle keep their tolerances; a Vulkan result that misses them is a bug to
  fix, not a tolerance to widen.
- **The contract gates move with it.** Entry names, manifest shape,
  set/binding identity, struct sizes and the `--check` gate are the port's
  acceptance criteria, inherited rather than reinvented.
- Operandi's macOS-first rules (AGENTS.md: Windows/Linux are design targets,
  not yet validated) are not violated by this work: the port lives inside the
  renderer's own tree until N7, and the Rust side sees at most a resource-path
  change.

## Open questions

1. **Which OS first** on the dev machine (Linux or Windows)? Both are N7
   targets; N0 records the answer.
2. **Fast-math parity** — glslang and the NVIDIA driver each have their own
   fast-math defaults. Re-measure the parity tolerances on the first NVIDIA
   run (design 03's standing question applies twice over).
3. **Bindless boundary** — `VK_EXT_descriptor_indexing` vs plain descriptor
   sets for OSL resources. Decided in N3 with real OSL scenes.
4. **NRC on cuBLASLt vs hand WMMA** — measured in N6b under design 70's lab
   discipline.
5. **OIDN prebuilt inventory** — do the official Linux/Windows tarballs carry
   the CUDA device, or does N6a build OIDN from source with
   `OIDN_DEVICE_CUDA=ON`? Answered by the N0 probe.
6. **MoltenVK RT route for Mac-side N4 iteration** — PR #2771's env var, the
   third-party 1.4.2 patches, or no Mac RT development at all. Decided in N3.
7. **OptiX probe** — deliberately out of the plan; revisit only if N4's
   ray-query performance disappoints on NVIDIA.
8. **`TETOPATH_METALLIB` naming** — alias or rename when the installed
   resources become SPIR-V + manifest (touches Operandi's env contract, not
   the `ot.h` ABI).
