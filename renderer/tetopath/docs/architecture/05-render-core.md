# 05 — Render core

**Sources (read-only spec):** `spectral-re/docs/spectral-map/03-kernels.md`,
`05-cpu-parity.md`; kernel inventory notes `spectral-re/docs/kernels/`;
`the external observation archive (01-kernel-archive.md)` (family/count and launch evidence).

## 1. What the reference teaches (observed structure)

1. **Renderer = a set of Metal families and slots**, not one monolith:
   per-family slots carrying different stages; each named kernel exists in
   many compiled variants (50 for most kernel programs, 51 for intersection
   entries), selected by a configuration hash rather than a readable tag.
   Family + slot + compiled variant is the unit, not one monolithic program.
2. **Family roles** (evidence: which OSL entry symbol each family imports):
   the big transport/sampling family carries primary ray + lens projection
   and film accumulation; tiny auxiliary passes; two major shade/branch
   families sized per material/light-topology variant (the count of variants
   is the lesson: *shading programs are specialized per material topology*);
   preview / compositor texture-eval families; a huge **intersection library**
   family (the ray-acceleration code, with a small "standard" mode and a
   giant motion-blur relative); and small blit/post/EXR glue passes at the
   end.
3. **Shader inputs enter via declared entry points** (texture / camera /
   SDF evaluation signatures), i.e. a fixed ABI of what the host hands each
   stage — descriptor blocks define the structs.
4. **The CPU-parity method** is: extract the *contract* (arg structs per
   slot) before any instruction work; mirror the input structs as CPU types;
   build a light-transport loop shape: camera pass → intersect → shade
   dispatch → small direct-light pass → post passes — and compare
   stage-by-stage with math, not output pixels.

### 1.1 Kernel-archive corroboration (2026-10-27)

The full `the reference kernel archive` walk adds hard counts behind the family lesson:

- 10,851 embedded metallibs, 52,867 kernel entries, 317 unique names, and
  **50 compiled variants per kernel-program name** (51 for intersection
  entries); every entry reports version `2.6.3.1`
  (`the external observation archive (01-kernel-archive.md)`).
- The families split into: a path-tracing/sampling entry (QMC sample, film,
  and Cryptomatte buffers), two shading/BSDF families, small setup/film
  kernels, a standalone image-processing kernel, a 17-function intersection
  library, and OSL/Procedural helper dylibs.
- Reflection metadata proves the contract is **buffers, not names**: the
  transport kernel receives explicit sample/film/AOV-bin buffers; the
  intersection library receives distance, barycentrics, primitive id,
  payload, visibility-set, alpha-shadow, and object/layer fields.
- The host dispatches per **kernel mode** (path tracing, direct lighting,
  PMC, info channel, wireframe/AOV). The info-channel mode loops over render
  pass channels; that is the AOV evidence behind `07-render-passes.md`.
- A launch aborts when the requested shader variant was not built. Variant
  selection is a hash of kernel configuration, not a readable tag.

Two consequences for tetopath: explicit AOV/sample buffers belong in the kernel
contract from the start, and a separate info-channel kernel is a legitimate
future split. The 50-variant matrix is a build-cache artefact, not a target;
tetopath keeps one metallib plus feature flags until measurement says otherwise.

## 2. tetopath render core design

```
per pass frame (progressive spp):
  gen_primary   (camera pixel → ray; thin-lens focus/aperture diffr)
  intersect     (Metal ray acceleration — Phase textbooks; Phase 2 analytic-first)
  shade         (BSDF: diffuse Lambert + GGX Smith/Schlick; per-topology dispatch)
  direct_light  (small kernel, analytic light sampling first)
  pass_output   (optional normal/depth/material/albedo at the primary hit)
  accumulate    (running HDR average; adaptive-sampling variance gate)
  resolve_film  (native MSL entry: accumulation / sample count → linear film)
  resolve_aovs  (host: normal normalize, depth/albedo divide, material first-hit)
  post          (post-lens stack order — 04; beauty only)
  emit          (SDR/EXR)
```

The first AOV slice fuses `pass_output` into the transport kernel; a
dedicated info-channel kernel is the split trigger, not the starting point.

- **Stage contract first** (adopted method): before each GPU kernel, freeze a
  documented arg-struct + entry signature in `../design/03-kernelplan.md`;
  the CPU mirror uses the same struct. The "read the contract, not the
  instructions" rule is the policy that prevents GPU-only debugging cycles.
- **Arch/family grid.** tetopath's kernel variants are compiled from our own
  `.metal` sources with function constants (fast/slow variants via
  `-ffunction-sections` analogs) rather than 50 pre-specialized instances;
  the reference's specialization-per-topology idea is kept as a dispatch
  enum rather than a compile matrix — unless measurement says otherwise.
  The observed 50-variant archive is a cache, not an API; no variant index or
  hash is adopted.
- **Kernel modes.** `KernelSettings.mode` is a closed enum. Phase 4b accepts
  only `PathTracing`; `DirectLighting` and `InfoChannel` are reserved slots
  that fail loudly until implemented. A mode selects transport behavior; an
  AOV selects what that transport writes.
- **AOV seam.** `beauty` is always written. `normal`, `depth`, `material`, and
  `albedo` are optional first-hit buffers (`07-render-passes.md`,
  `../design/06-aov-pass-plan.md`). `motion` (P4) and `position` (PC7) are
  host-resolved from the depth plane and enter the guide view, not the film
  slots. Only beauty enters the post stack.
- **CPU reference path.** Every GPU stage has a scalar CPU mirror in
  `src/core/reference/`; parity tests compare per-stage outputs against
  deterministic test scenes (self-contained suites, no vendor input used).
- **Denoise.** The host `Denoise` layer runs on beauty only, through optional
  OIDN with a bilateral fallback. Both guided backends consume the feature
  AOVs: OIDN takes the albedo/normal pair and à-trous uses normal/depth/
  material/albedo/noise. The supervisor requests those bits internally and
  resolves them per progressive publish; the user's file/AOV plan is untouched.
- **Out formats.** HDR accumulation internally; float data passes require a
  float writer (minimal EXR in Phase 4b), while TGA remains the
  display-referred beauty fallback. Multi-layer/deep EXR stays a Phase 6
  format feature.

## 3. Module plan

- `src/gpu/device.mm` — device, queue, buffers, pipeline cache, scene
  flattening, progressive dispatch, AOV resolve/readback. Implemented
  (Phase 2) for beauty; AOV bindings and resolve landed in Phase 4b.
- `src/gpu/kernels.metal` — `render_sample`: primary ray, analytic + BVH
  intersection, shading, sun/shadow, accumulation. Implemented (Phase 2);
  contract in `../design/03-kernelplan.md`. Phase 4b adds optional AOV writes
  (`aov_geometry`, `aov_surface`). `resolve_film` divides the accumulation
  buffer by the sample count into the linear film; it is native MSL in this
  same file (the GLSL/SPIR-V version is archived under `archive/spv/`).
  Reserved future: `render_info` for per-pass sampling.
- `src/gpu/entries.json` + `tools/gen_metal_manifest.py` — the declarative
  binding contract and its generator. The generator emits
  `build/shader_manifest.json` and checks it against
  `include/tetopath/shader_contract.h`; the host validates the manifest before
  dispatch.
- `src/core/reference/*.cpp` — CPU mirrors for tests. Phase 2 keeps the mirror
  in `src/core/render.cpp` (the Phase 1 reference loop) rather than a separate
  tree; `tests/gpu_parity.cpp` is the gate. AOVs and the Phase 4c adaptive
  variance gate extend the same inner loop.
- `tests/pbr_smoke.cpp`, `tests/parity_*.cpp` — parity landed as
  `tests/gpu_parity.cpp` (demo + mesh/BVH cases, progressive vs one-shot,
  AOV cases). `tests/aov_smoke.cpp` gates the pass set and resolve rules.

Build contract: `build.sh` compiles `src/gpu/kernels.metal` (both entries),
links it into one `build/tetopath.metallib`, and generates
`build/shader_manifest.json` before linking the binaries, so shader errors and
contract drift fail the build. `device.mm` loads the library and manifest next
to the executable (or from the app bundle's `Resources/`), with
`TETOPATH_METALLIB` / `TETOPATH_SHADER_MANIFEST` as overrides. The default
transport PSO is prewarmed asynchronously and joined before the first dispatch;
`shader::ShaderKey` (entry + closed feature bits) is validated before the
registry. `--shader-stats` / `TETOPATH_SHADER_STATS=1` report the load timings
(`../design/21-kernel-shader-load.md`).

## Open questions

- Metal ray acceleration path (MPS accelerated-intersect vs our own BVH).
  Phase 2 chose the flattened own-BVH path because the CPU reference already
  owns the structure; MPS and the reference's intersection-function table
  remain candidates for larger scenes.
- Sample-pattern policy (fixed-, adaptive-, Sobol-family / QMC). Phase 2 uses
  fixed xoroshiro128+ per pixel/sample; Phase 4c adds a per-pixel adaptive
  *stop* rule on top of that stream (`../design/08-adaptive-sampling.md`). The
  archive's QMC sample buffer is evidence for a future low-discrepancy path,
  not a requirement.
- Fiber/per-tile scheduling progress ordering on multi-GPU devices. Phase 2
  uses full-frame dispatch and one pass per progressive callback.
- AOV kernel split: keep the fused transport writes, or introduce
  `render_info` when per-pass budgets/ordering land (`07-render-passes.md`).
- Which AOV data is first-hit vs averaged at mixed edges; see
  `../design/06-aov-pass-plan.md`.
