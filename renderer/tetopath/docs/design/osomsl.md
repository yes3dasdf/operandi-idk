# GPU-Accelerated OSL → OSO → MSL

## Revised implementation plan, audited against the tetov2 repository

Host application: **tetov2** (Rust workspace)
Renderer: **tetopath** (separate C++/Metal build, driven across a process boundary)
GPU API: Apple Metal (Metal-only; the CPU transport is a test oracle)
Shader language: Open Shading Language (OSL)
Input: compiled OSL bytecode (`.oso`) from a pinned `oslc`
Output: native Metal Shading Language (MSL)
Compiler strategy: own `.oso` reader → typed structured IR → MSL emitter; no LLVM and no runtime OSL link

> **Revision note (2026-11-09).** This document was audited against the actual
> `tetov2` tree and the landed OSL work described in
> `renderer/tetopath/docs/design/29-osl-gpu-compiler.md`. The original plan was
> directionally right but assumed three things that are not true of this repo:
>
> 1. that the OSO/IR/MSL compiler would be written in Rust (it is already C++ in
>    the renderer's portable core);
> 2. that a GPU OSL/IR **interpreter** was a target (it was explicitly removed in
>    favour of straight-line MSL);
> 3. that the Rust app and the renderer are one in-process program (they are a
>    Rust workspace plus a separately built C++ renderer joined by `.mrx`).
>
> The corrections are recorded in §0; the rest of the plan is re-baselined to the
> code that exists today.
>
> **Audit follow-up (2026-11-09).** The dangling execution-plan reference is
> restored at repository-root `docs/design/29-osl-gpu-compiler.md` (reconstructed from
> `design/29` and this page), `design/29` now states the C++/Rust ownership split
> and the current 224 B `Material` size, and the fixtures README path is fixed.
> The earlier claim that a 114-file corpus lives under
> `library/scene-mesh/osl-shaders-master` was stale: that directory does not
> exist. The in-tree corpus is the six-file author-time set plus the committed
> Mandelbulb fixture, with 100 upstream MaterialX `.osl` files available under
> `third_party/MaterialX` for classification.
>
> **Corpus follow-up (2026-11-12).** The MaterialX classification is now a
> committed, reproducible report: `tools/osl_compat.py` +
> `tests/osl_compat.sh` + `tests/osl/compat_baseline.json`, with the pinned
> `oslc`/`oslinfo` built from the vendored source by
> `tools/build_osl_toolchain.sh`. See §8 and §12 item 3 for the current
> supported/gap breakdown.
>
> **Promotion follow-up (2026-11-12).** Dotted struct parameter transport
> landed: `oslc` emits an aggregate `param struct ...` plus real dotted field
> params, and the emitter/plan now skip the aggregate and pack the fields.
> `constant_color4.osl`, `constant_vector2.osl` and `constant_vector4.osl`
> lower, taking the standalone corpus from 5/18 to 8/18. Whole-struct operands
> stay named refusals. Closure parameter transport then landed: a closure input
> is one 400-byte packet, and `closure_passthrough.osl` lowers (9/18); an
> unconnected parameter is an empty packet. String parameter transport then
> landed: a scalar string input is a plan-time constant used as a
> texture/environment filename, so `envmap.osl` lowers (10/18) once
> `background()` maps to the emission closure slot. Other string uses stay
> named refusals. Ray-type transport then landed: `raytype("camera")` lowers to
> a bit test on the hit pack's ray-type mask, the transport sets the
> camera bit on primary rays and leaves secondary rays empty, and
> `raytype_background.osl` lowers (11/18). Other ray-type names stay named
> refusals. The queue continues with the remaining renderer services.
>
> **Gabor follow-up (2026-11-12).** Unfiltered gabor noise landed:
> `noise("gabor", ...)`/`pnoise("gabor", ...)` and the legacy
> `gabornoise`/`gaborpnoise` opcodes lower in 1D–4D, scalar and triple
> results, with `anisotropic`, `direction`, `bandwidth` and `impulses` as
> runtime options. The runtime transcribes OSL 1.15.3.0's non-SIMD
> `gabornoise.cpp` path (`fast_rng`, Poisson impulses, 3×3×3 cell grid,
> empirical scale) and the gate compares against a CPU transcription at the
> existing 2e-5 relative tolerance. OSL's default `do_filter=1` needs P's
> screen derivatives and the 2D kernel-filter setup, so it is still a named
> refusal that tells the author to pass `"do_filter", 0`; filtered gabor is
> the remaining gabor gap. No corpus shader promotes on this slice alone
> (MaterialX has no gabor shader; `library/osl/MAGaborCloth/MAGaborNoise.osl` is a float
> utility shader with a runtime `Filter`, outside the Stage A/B roles).
>
> **Filtered gabor follow-up (2026-11-12).** OSL's default `do_filter=1` now
> lowers. The emitter derives `dPdx`/`dPdy` from the coordinate operands
> through the existing differential tree (`P`/`u`/`v` globals, or the scalar
> 1D/2D forms extended to 3D), and passes `do_filter` through as a constant or
> a runtime int. The runtime transcribes `gabor_setup_filter`,
> `slice_gabor_kernel_3d` and `filter_gabor_kernel_2d` (tangent frame,
> screen-space kernel covariance, Equation 10), including OSL's fallback when
> the derivative frame is degenerate or the filter determinant is tiny. The
> gate now covers filtered scalar/vector, 1D–4D, periodic and
> anisotropic/hybrid cases against the CPU transcription at the same 2e-5
> relative tolerance, and asserts that the filtered reference materially
> differs from the unfiltered one. The opt-in
> `library/osl/MAGaborCloth/MAGaborNoise.osl` now lowers as `sdf`, the first
> corpus promotion for gabor; the committed MaterialX corpus has no gabor
> shader.
>
> **Attribute follow-up (2026-11-12).** The O2 attribute slice landed:
> `getattribute(name, data)` answers the attributes this transport actually
> carries — `"osl:version"` (the pinned 1.15.3 language version `11503`) and
> the standard `"s"`/`"t"` userdata (the hit's `u`/`v`) — with OSL's
> type-exact lookup protocol: a mismatched destination type or an absent
> renderer name returns `0` and leaves the destination untouched. Names are
> compile-time string constants only; the object/array-index form and the
> standard `camera:`/`shader:`/`geom:`/`ray:` namespaces are named refusals
> because their state is not in the hit payload. `isconnected(...)` always
> answers `0` (shader groups are Tier 2) and `isconstant(...)` answers `1` only
> for `.oso` `const` symbols, since the straight-line emitter has no
> constant-propagation pass. `getattribute` therefore requires a hit-payload
> role (`surface`, `closure` or `pattern`). Gate: `tests/osl/fixtures/attribute_probe.{osl,oso}` in
> `osl_surface_smoke` (emitted MSL substrings, Metal compile and GPU parity)
> plus four named-refusal cases. No corpus shader promotes on this slice.
>
> **Projection follow-up (2026-11-12).** The O2 projection slice landed for
> the matrix form of `transform()`/`transformv()`/`transformn()`: the shader
> supplies a `matrix`, so no renderer space matrices are needed. The emitter
> builds MSL `float4x4` with the OSL row-major rows as columns
> (`M_msl = M_osl^T`), which makes `M_msl * float4(p, 1)` reproduce OSL's
> row-vector multiply. Points use the homogeneous divide (a zero `w` yields
> zero, matching OSL's `robust_multVecMatrix`); directions ignore translation;
> normals use the inverse transpose of the affine linear part. The slice also
> lands the float diagonal `matrix(f)` constructor (all four diagonal entries),
> `transpose()` and `determinant()`. Named-space `transform("object", …)`,
> `transformu`/`transformc`, and `spline`/`splineinverse` are named refusals
> because `OslHit` carried no object/world/camera matrices at that point.
> Gate: `tests/osl/fixtures/transform_probe.{osl,oso}` in
> `osl_surface_smoke` (helper lowering, diagonal construction, Metal compile
> and GPU parity over varied `P`/`N`/`I`) plus the colour/spline refusal cases.
> No corpus shader promotes on this slice.
>
> **Named-space projection follow-up (2026-11-12).** `OslHit` now carries
> `world_to_object` and `world_to_camera` as three OSL row-major affine rows
> each (24 floats; the pack is 56 floats). The transport fills the object rows
> from `MeshRef` (identity for analytic shapes) and the camera rows from the
> frame basis. `transform`/`transformv`/`transformn` accept the one-space and
> two-space forms: tetopath's `P`/`N`/`I` are object space, so OSL's `common`
> synonym maps to `object` and `transform("world", P)` is object→world.
> Object→world and camera→world use the affine inverse; object↔camera chains
> through world, and a two-edge chain is composed into one from→to matrix
> before the point/vector/normal rule (the inverse transpose of a product is
> not the product of the per-edge inverse transposes). Screen/raster/NDC/shader
> and dynamic space names are named refusals. Gate:
> `tests/osl/fixtures/space_transform_probe.{osl,oso}` in `osl_surface_smoke`
> (non-diagonal object rows, a reflected camera view, object↔world↔camera
> point and normal round trips, Metal compile and GPU parity). No corpus shader
> promotes on this slice.
>
> **Spline follow-up (2026-11-12).** `spline()`/`splineinverse()` landed in a
> dedicated `msl_spline_runtime.h` transcribed from OSL 1.15.3.0's
> `splineimpl.h`: the six bases (catmullrom, bezier, bspline, hermite, linear,
> constant), the [0,1] clamp, basis-step/skip-segment selection and Horner
> evaluation; `splineinverse` uses OIIO's per-segment regula-falsi/bisection
> search. Float and three-component (color/point/vector/normal) knot arrays
> lower. The basis name and knot count are compile-time constants and the knot
> array must be a matching fixed-size local or parameter array; a dynamic
> basis/count, mismatched knot type, constant knot array or matrix/int result is
> a named refusal rather than an implicit linear fallback. `transformu()`
> (unit conversion) and `transformc()` (colour-space conversion) remain named
> refusals. Gate: `tests/osl/fixtures/spline_probe.{osl,oso}` in
> `osl_surface_smoke` (all six bases, float and colour knots, both inverse
> paths, Metal compile and GPU parity) plus four named-refusal cases.
>
> **Metadata follow-up (2026-11-12).** `gettextureinfo` grew from
> `resolution`/`channels` to the remaining host-resolvable image metadata:
> `exists` (OSL/OIIO's special case — it always succeeds and stores 0 for an
> absent or unreadable file), `subimages`/`miplevels` (the single loaded
> subimage/level), and `datawindow`/`displaywindow` (`int[4]` or `int[6]`, with
> a zero z range for 2D images and the `.tvox` depth for volumes). Every query
> is still a compile-time filename/dataname that folds to literals and adds no
> texture binding; string, matrix and average-colour datanames remain named
> errors. Gate: the generated `osl_texture_smoke` metadata cases (values,
> missing-file `exists`, 3D windows and destination-type errors).
>
> **Pattern-role follow-up (2026-11-12).** The emitter gained a generic
> `pattern` role for shaders that are neither a Stage A Material slot set nor a
> Stage B closure. It accepts the same `OslHit` payload and texture bindings as
> Stage A, requires at least one output and `closure_count == 0`, and emits a
> per-program result struct. Supported output shapes are scalar `int`, `float`,
> `color`, `point`, `vector` and `normal`; arrays, matrices, strings, closures
> and structs are named refusals. The manifest/artifact expose
> `pattern_outputs[]` (authored name, mangled field, OSL/MSL type, component
> count and int flag), and `gpu_osl_pattern_eval` compiles and dispatches the
> entry over the shared hit corpus with one float lane per output component
> (int outputs are cast to float; pattern ints are counts/flags). This
> compiler/probe slice had no `osl_link_<hash>` wrapper; the plan/link
> follow-up below adds it.
> Promoting the corpus shaders also landed `compassign`, `aassign`, array
> locals, `smoothstep`, `color("hsv", h, s, v)` (via `osl_hsv_to_rgb`), int↔float
> `assign` casts, and early `return` inside an inlined OSL function body
> (lowered to a named flag plus `break` out of the `do { … } while (0)`
> block).
> Gate: `tests/osl/fixtures/pattern_probe.{osl,oso}` in `osl_surface_smoke`
> (MSL shape, manifest reflection, Metal compile and GPU parity for
> float/color/vector/int outputs), `pattern_flow.{osl,oso}` (inlined early
> returns and `aassign` parity), a textured pattern-role lowering case, and
> named refusals for matrix/array/no-output programs. Corpus effect: the opt-in
> `library/osl` pattern shaders `ElJuliaSets.osl`, `MAChainmail.osl`,
> `MAWoodGrain.osl` and `TDcell_noise.osl` now lower, taking the opt-in set
> from 12/18 to 16/18.
>
> **Pattern plan/link follow-up (2026-11-12).** The pattern role now emits the
> same uniform `osl_link_<hash>` wrapper as Stage A/B:
> `osl_result_<hash>(constant void*, OslHit, constant OslTextureTable*)`.
> `build_osl_program` accepts `role = pattern`, validates the per-program
> result struct, reflects `pattern_outputs[]` into the plan record, and packs
> parameters exactly like Stage A. `gpu_osl_pattern_dispatch_eval` drives the
> wrapper through a one-entry `MTLVisibleFunctionTable` and must match the
> typed entry bit-for-bit; textured pattern dispatch is a named refusal until
> the transport's nested texture-table argument buffer is threaded into the
> probe. No material consumes pattern outputs yet: that needs shader groups /
> connections (Tier 2), so the plan role is a contract seam rather than a
> rendering feature. Gates: `osl_surface_smoke` (link-wrapper shape, Metal
> compile, typed-vs-link parity) and `osl_shader_plan_smoke` (plan reflection,
> output layout, link naming, slot/closure absence, parameter packing).

---

## 0. Audit summary

| Original assumption | Repository reality (2026-11-09) | Handling in this revision |
|---|---|---|
| Host is a "custom Rust 3D application" with the C++ path tracer in-process. | `tetov2` is a Rust workspace (`teto-core`, `teto-app`, `teto-render`, …). `renderer/tetopath` is a **separate C++/Metal build**, not a Rust crate. `teto-render` bakes a `.mrx` scene and drives the vendored `tetopath` binary. | §2/§3 now show the process boundary explicitly. |
| OSO parsing, IR, and MSL generation belong to the Rust application. | Already implemented in C++ under `renderer/tetopath/src/osl/`: `oso_reader.{h,cpp}`, `ir.{h,cpp}`, `msl_emitter.{h,cpp}`. It has no OSL, LLVM, or Metal-device dependency. | Ownership moved to the renderer core; Rust owns authoring, scene/document, UI, and the bridge. |
| A GPU OSO/IR **interpreter** provides immediate execution (old Phase 5). | Removed by decision. `design/29 §2.4` and `docs/TODO.md` OV5: the shipped engine has **no shader interpreter and no opcode VM**; programs lower to straight-line MSL and link through visible function tables. | Phase 5 replaced by an optional GPU **compiler-analysis** slice; the interpreter is listed as a non-goal. |
| Compile OSL source to `.oso` at runtime. | `oslc` is author/build-time only, pinned to **1.15.3.0**, located by `tools/osl_toolchain.sh` (explicit env, PATH, a local `build/osl-toolchain` made by `tools/build_osl_toolchain.sh`, Homebrew, or a Blender kit). No runtime link to OSL/LLVM. | Phase 1 is scoped to toolchain discovery, diagnostics, and authoring integration. |
| Cache key is SHA-256 over OSO + versions. | Generated names use a **64-bit FNV-1a** content hash (`shader_name.h`): `osl_<role>_<hash>`. The binary cache adds MSL/toolchain identity separately. | §7 corrected. |
| "Build a small OSL shader corpus." | `tests/osl/corpus` has six hermetic programs; `tests/osl/fixtures` holds the committed Mandelbulb `.oso`. The cited 114-file `library/scene-mesh/osl-shaders-master` tree **does not exist**; 100 upstream MaterialX `.osl` files under `third_party/MaterialX` are a classification source, not a gate. | §8 keeps the hermetic fixtures and treats MaterialX as an opt-in classification corpus. |
| OSL closures/BSDF integration is one late phase. | `OslSdf` (Mandelbulb) and `OslShader` Stage A surfaces are the OSL transport consumers today. The O2 noise family is landed (`osl_noise_smoke`); O3a/O3b differentials are landed (`osl_differential_smoke`); the Stage B compiler and closure packet are landed (`osl_closure_smoke`), and the plan `closure` role plus the visible-function-table dispatch probe are landed (B2a), the closure type/flag set is reflected (B2b1/B2b2a), emission/holdout/thin-wall transmission run through the closure transport (B2b2a), diffuse reuses the fixed Lambert path with bit-identical sampling/PDF/MIS parity (B2b2b), and an isotropic ggx microfacet reflection reuses the fixed metal GGX path with the same bit-identical parity (B2b2c), the delta mirror (`reflection`) is sampled as a delta event with a Schlick Fresnel weight (B2b3), delta refraction (`refraction`) plus the reflection+refraction dielectric pair are sampled as a Fresnel branch (B2b4), the additive sheen layer reuses the fixed path with bit-identical parity (B2b5), one diffuse + one finite microfacet lobe is sampled as a per-lane two-lobe mixture with a summed-BRDF/density estimator (B2b6), a diffuse + scalar-F0 microfacet + sheen packet reuses the fixed `Specular` path with bit-identical parity (B2b7), and a coloured-F0 three-layer packet rides the two-lobe mixture with the additive sheen term folded into the summed BRDF (B2b8), and a closure program can sample images through the shared Stage A texture runtime (B2b9), any number of finite diffuse/microfacet/sheen lobes ride a pick-one estimator with summed BRDF and summed mixture density (B2b10), thin-wall transmission mixed with a finite lobe is a discrete/continuous pick-one estimator with a scaled continuous density (B2b11), delta reflection/refraction mixed with a finite lobe uses the same estimator (B2b12), anisotropic ggx microfacet reflection is sampled with OSL's height-correlated Smith model and the tangent azimuth encoded in `slot.a.w` (B2b13), and a rough transmissive ggx microfacet (`refract=1`, plus the reflection half of `refract=2`) is sampled as a lower-hemisphere finite lobe with OSL's VNDF micro-normal sampler, anisotropic D/Lambda, height-correlated Smith and dielectric Fresnel (B2b14), and the reflection-only dielectric coat (`dielectric_bsdf` with a zero transmission tint) reuses the fixed coat/metal lobe with bit-identical isotropic parity and the B2b13 anisotropic model (B2b15), closure transparency in shadow rays with binary `fakeShadows` semantics (B2b16), per-lane count masking for mixed-count SIMD lanes (B2b17), and thin-wall transmission sharing one discrete pick with a delta reflection/refraction (B2b18); the Stage A compiler, plan role, per-hit Metal dispatch (surface emitter, GPU probe, `apply_osl_surface`, `OslShader` item + `Material.osl` reflection/packing/dedupe, linked visible-function table), and 2D/environment/`.tvox` 3D texture transport are landed and gated by `osl_surface_smoke`, `osl_shader_plan_smoke` and `osl_texture_smoke`. | Phases 8–9 are kept, with the landed Stage A, O2/O3a/O3b, Stage B1 and texture-transport pieces cited; the named Stage B transport slices (B2b1–B2b18) are landed, and the measured divergence experiment (doc 30 E3) stays planned. |
| (No mention of a missing execution-plan doc.) | `design/29` points at repository-root `docs/design/29-osl-gpu-compiler.md` for O0–O7 / D0–D5. The file was absent; it is now restored there as a labelled reconstruction from `design/29` + this page. | References stay valid; the reconstruction does not claim to be the lost original. |

### 0.1 What already works (do not rebuild it)

- **`.oso` reader** — line-oriented OSL 1.15 grammar; symbol table, hints,
  sections, jumps; unknown opcodes are hard errors, not skipped; canonical dump
  and FNV-1a hash for golden tests.
- **Typed structured IR** — every operand typed, source-level `if`/`for`/
  `while`/inlined-call structure recovered (MSL has no `goto`), mutable named
  locals preserved ("SSA-ish", no phi nodes), unsupported constructs rejected by
  name.
- **MSL emitter** — emits one `[[visible]]` `osl_sdf_<hash>` entry plus manifest;
  deterministic source; `osl_wave_token` / `wave_key` for ABI-compatible groups.
  The Stage A surface entry also lowers `Dx`/`Dy`/`filterwidth` for
  straight-line values (O3a, `osl_differential_smoke`) and the O3b
  `dPdu`/`dPdv`, `calculatenormal` and `area` operations.
- **In-process Metal compile** — `newLibraryWithSource:` plus
  `MTLLinkedFunctions` self-link seam (landed first for node graphs;
  `shader_gpu_smoke`).
- **SDF consumer** — `PlanSdf`/`OslSdf` plan item, CPU oracle march/normal/shadow,
  Metal transport march, `mandelbulb_smoke`, `gpu_parity` Mandelbulb image case.
- **Texture runtime and transport** — `texture`/`texture3d`/`environment`
  lower to typed sampler parameters over `MTLTexture`, and textured Stage A
  programs link into the per-hit transport through a nested argument-buffer
  table (`OslTextureTable`). `osl_texture_smoke` covers the fixture, generated
  cases and named refusals; `osl_shader_plan_smoke` renders 2D and `.tvox`
  volume-textured materials and checks they change pixels. `texture3d` plan
  upload and Metal transport use the documented `.tvox` container.
- **Animation lifecycle** — `FrameClock`, frame-keyed sample stream, `osl_bench`
  baseline.
- **Author-time toolchain** — `tools/osl_toolchain.sh`,
  `tools/build_osl_toolchain.sh`, `tests/osl_corpus.sh` (O0),
  `tests/osl_fixtures.sh`, `tests/osl_compat.sh` (O6), `osl_oso_smoke`,
  `osl_ir_smoke`.

---

## 1. Project goals

Build an OSL compilation and execution system that fits the existing tetov2 +
tetopath split and executes generated programs on Metal.

The system should:

- Accept standard OSL source and compile it to `.oso` with a pinned external
  `oslc`.
- Parse `.oso` with the repo's own reader (no OSL/LLVM link).
- Lower to one typed, structured IR shared by validation, analysis, and codegen.
- Generate deterministic MSL from the IR.
- Compile MSL with Apple's Metal compiler, in-process or offline.
- Execute generated programs inside the existing tetopath transport.
- Keep parameters, textures, and scene data GPU-resident where that reduces
  total work.
- Support interactive editing without recompiling the transport per edit.
- Never introduce LLVM or `liboslexec` as a runtime dependency.

### Primary performance objective

Minimize CPU involvement, CPU/GPU transfers, synchronization, and redundant
compilation. Do not force work onto the GPU when CPU execution is faster. The
CPU transport remains the correctness oracle, not a user-selectable backend.

### Important toolchain boundary

The GPU can run compiler passes and shader code implemented as Metal compute
kernels. It cannot run Apple's MSL compiler through a supported Metal API.
Final MSL-to-native compilation and pipeline creation remain host-side Metal
operations.

---

## 2. Target architecture

The real split has two processes and one conversion boundary:

```
tetov2 Rust workspace
  ├── teto-core      items, channels, graphs, commands, undo, scene files
  ├── teto-app       desktop shell, editors, live classification
  ├── teto-render    scene bake → .mrx, drives the renderer binary
  └── teto-cli       headless command path
        │
        │  .mrx scene + command/live protocol
        ▼
renderer/tetopath (C++/Metal, separate build)
  ├── src/core       plan, CPU transport (oracle), scene, supervisor
  ├── src/gpu        device.mm, kernels.metal, manifest
  ├── src/app        ObjC++ shell
  └── src/osl        OSO reader → typed IR → MSL emitter
        │
        ▼
MTLLibrary (in-process newLibraryWithSource: or offline xcrun metal)
        │
        ▼
Metal transport (fused kernel; CPU oracle for parity)
```

The OSL pipeline inside tetopath:

```
shader.osl
   │  oslc (author/build time; pinned 1.15.3.0; external process)
   ▼
shader.oso                         serialized OSL IR + parameter table
   │  tetopath .oso reader          (src/osl/oso_reader)
   ▼
flat program                        symbols, hints, instructions, jumps
   │  IR builder                    (src/osl/ir)
   ▼
typed structured IR                 if/loop/inline, typed operands, line map
   │  shape/role checks → named plan errors
   │  MSL emitter                   (src/osl/msl_emitter)
   ▼
osl_<role>_<hash>.msl + manifest.json
   │  xcrun metal (offline)  or  newLibraryWithSource: (in-process)
   ▼
MTLLibrary → MTLLinkedFunctions → MTLVisibleFunctionTable
   ▼
transport calls `osl_sdf_<hash>` at a march step
   (later: `osl_shade_<hash>` at a surface hit)
```

The shipped design has **one execution target: MSL**. There is no second
shading backend and no SPIR-V/GLSL hop. The CPU transport stays compiled as the
oracle and is reachable only through the hidden `--cpu` flag and tests.

---

## 3. Component ownership

### Rust workspace (`crates/`)

Responsible for:

- Shader/material lifecycle in the document and editors.
- Scene persistence, commands, undo/redo, selection.
- Invoking authoring tools and surfacing diagnostics **if and when** the OSL UI
  is wired into the Rust app.
- Baked-scene export (`.mrx`) and the live/command protocol.
- Content-addressed cache metadata that belongs to the document/library layer.
- Never owning Metal objects.

Today the Rust app has **no OSL authoring surface** (no `OslShader`/`OslSdf`
`ItemKind`, no `oslc` invocation). The `OslSdf` plan item is currently authored
in the C++ scene/shell path. Closing that gap is an explicit action item (§12),
not an assumption.

### tetopath C++ core (`renderer/tetopath`)

Responsible for:

- `.oso` parsing, the typed IR, and MSL source generation.
- Plan-time validation: roles, tiers, ABI, unsupported constructs.
- Shader-content naming and manifest generation.
- Material/shader evaluation and the transport ABI.
- Renderer services: noise, textures, projections, trace, messages.
- Closure representation and BSDF evaluation/sampling.
- CPU oracle implementations for parity.

Do **not** rewrite the path tracer as part of this project.

### Objective-C++ Metal bridge (`src/gpu/device.mm`)

Responsible for:

- Metal device and command queue access.
- Runtime MSL compilation (`newLibraryWithSource:`).
- `MTLLibrary`, `MTLComputePipelineState`, linked-function tables.
- Buffers, textures, argument buffers, resource bindings.
- Compilation and pipeline diagnostics.
- Asynchronous compilation and safe pipeline replacement.
- Native Metal object lifetime.

The boundary between Rust and the renderer is the `.mrx`/live protocol, not a
C ABI to Metal. Keep one owner per Metal object: the C++/ObjC++ renderer.

### Execution plan document

`design/29` is the contract. The finer `O0–O7 / D0–D5` slice order now lives in
repository-root `docs/design/29-osl-gpu-compiler.md`, reconstructed on 2026-11-09 from
`design/29` and this page because the original file was missing. The source
headers, tools and tests that cite it are therefore valid again; treat the
reconstruction as the current plan, not as the lost original.

---

## 4. Current status by capability

Status is read from the tree, not from intent.

| Capability | Status | Where |
|---|---|---|
| `oslc` discovery / pin | Landed (author time) | `tools/osl_toolchain.sh` |
| Pinned `oslc`/`oslinfo` build | Landed (out-of-tree) | `tools/build_osl_toolchain.sh` |
| Corpus classification / lowering report | Landed | `tools/osl_compat.py`, `tests/osl_compat.sh` |
| `.oso` reader + golden hash | Landed | `src/osl/oso_reader` |
| Structured typed IR | Landed | `src/osl/ir` |
| MSL emitter, `sdf` role | Landed | `src/osl/msl_emitter` |
| MSL emitter, `surface` role, Stage A | Landed (compiler + GPU probe) | `msl_emitter.cpp`, `osl_surface_smoke` |
| MSL emitter, `pattern` role | Landed (compiler + plan + link wrapper + GPU dispatch probe; material consumption needs shader groups) | `msl_emitter.cpp`, `osl_program.cpp`, `shader_gpu.h`, `osl_surface_smoke`, `osl_shader_plan_smoke` |
| Deterministic names / wave key | Landed | `include/tetopath/shader_name.h` |
| In-process Metal compile + self-link | Landed (node graphs first) | `src/gpu/device.mm`, `shader_gpu_smoke` |
| `OslSdf` / Mandelbulb | Landed | `render.cpp`, `kernels.metal`, `mandelbulb_smoke` |
| Animation (`FrameClock`) | Landed | `include/tetopath/frame_clock.h` |
| Noise family in OSL | `noise`/`snoise`/`cellnoise`/`hashnoise` and periodic forms landed (O2); gabor noise landed in both unfiltered (`do_filter=0`) and OSL-default filtered (`do_filter=1`) forms, including legacy `gabornoise`/`gaborpnoise`; simplex/generic noise are named refusals | `msl_noise_runtime.h`, `msl_emitter.cpp`, `osl_noise_smoke` |
| Textures / projections in OSL | 2D/environment/`.tvox` 3D textures and `gettextureinfo` (`resolution`, `channels`, `exists`, `subimages`, `miplevels`, `datawindow`, `displaywindow`) landed through the Stage A compiler, probe, and transport; the matrix form of `transform()`/`transformv()`/`transformn()` plus `transpose`/`determinant` and the float diagonal `matrix(f)` landed (O2), named-space object/world/camera projections followed on the `OslHit` affine rows, and `spline`/`splineinverse` landed with the six reference bases and float/triple knots | `msl_texture_runtime.h`, `msl_matrix_runtime.h`, `msl_spline_runtime.h`, `msl_emitter.cpp`, `OslTextureTable`, `image.h`, `osl_texture_smoke`, `osl_surface_smoke` |
| Differentials / displacement | `Dx`/`Dy`/`filterwidth` landed for straight-line values (O3a); `dPdu`/`dPdv`, `calculatenormal` and `area` landed (O3b); `Dz`, `displace`/`bump`, noise/texture derivatives and control-flow merges are named errors; geometric displacement is deferred to the M5 displacement role | `msl_emitter.cpp`, `osl_differential_smoke` |
| Ray type (`raytype`) | `raytype("camera")` landed: `OslHit` carries the ray-type mask as its 32nd hit lane, primary rays set the camera bit, secondary rays are empty; other ray names are named refusals | `msl_emitter.cpp`, `kernels.metal`, `osl_closure_smoke` |
| `OslShader` item + `Material.osl` | Plan role + per-hit transport dispatch landed | `osl_program.h`, `osl_shader_plan_smoke` |
| Stage A parameter shaders | Compiler, plan role, slot apply, and Metal transport dispatch landed | `include/tetopath/osl_surface.h`, `design/29 §5.1` |
| Struct parameters | Dotted-field transport landed (`Cin.rgb`, `Cin.a`); aggregate containers own no storage, whole-struct values are named refusals | `src/osl/ir`, `msl_emitter.cpp`, `osl_program.cpp`, `osl_ir_smoke` |
| String parameters | Scalar string inputs are plan-time constants: `texture`/`environment` may name one, the plan resolves `param.<name>` or the `.oso` default, and no string lane enters the constant block; other uses are named refusals | `msl_emitter.cpp`, `osl_program.cpp`, `osl_texture_smoke`, `osl_shader_plan_smoke` |
| Stage B closures / closure packet | Compiler + 400 B packet + GPU probe landed (B1); plan role and function-table dispatch probe landed (B2a); type-set reflection landed (B2b1); emission/holdout/thin-wall transport landed (B2b2a); diffuse Lambert transport with bit-identical sampling/PDF/MIS parity landed (B2b2b); isotropic ggx microfacet reflection with bit-identical fixed-metal parity landed (B2b2c); delta mirror reflection transport landed (B2b3); delta refraction and the reflection+refraction dielectric pair landed (B2b4); the additive sheen layer with bit-identical fixed-path parity landed (B2b5); the diffuse+microfacet per-lane mixture landed (B2b6); the diffuse+scalar-F0 microfacet+sheen reduction to the fixed `Specular` path landed with bit-identical parity (B2b7); the coloured-F0 three-layer mixture landed with analytic NEE/quadrature parity (B2b8); textured closure transport through the shared Stage A runtime landed (B2b9); the multi-lobe finite mixture (any number of diffuse/microfacet/sheen lobes via a summed-BRDF pick-one estimator) landed (B2b10); thin-wall transmission mixed with a finite lobe landed as a discrete/continuous pick-one estimator (B2b11); delta reflection/refraction mixed with a finite lobe landed on the same estimator (B2b12); anisotropic ggx microfacet reflection with the tangent azimuth encoded in `slot.a.w` landed (B2b13); the rough transmissive ggx microfacet (`refract=1`, plus the reflection half of `refract=2`) landed as a lower-hemisphere finite lobe with OSL's VNDF micro-normal sampler, anisotropic D/Lambda, height-correlated Smith and dielectric Fresnel (B2b14); the reflection-only dielectric coat with bit-identical isotropic parity and the B2b13 anisotropic model (B2b15); closure transparency in shadow rays with binary `fakeShadows` semantics (B2b16); per-lane count masking with mixed-count packet and render parity (B2b17); thin-wall transmission and a delta reflection/refraction sharing one discrete pick with explicit continuous/thin/delta probabilities (B2b18) | `design/29 §5.2`, `osl_closure_smoke` |
| OSL authoring in Rust app | Not landed | `crates/` has no OSL types |
| GPU compiler-analysis passes | Not started (optional) | `design/30` workstream E |
| GPU OSL/IR interpreter | **Retired** | `design/29 §2.4`, TODO OV5 |

---

## 5. Revised phased plan

The original phase numbers are retained for continuity. Where a phase's premise
was wrong, the corrected slice is shown.

### Phase 0 — Repository audit (done)

Goal: establish the real integration constraints before adding anything.

Evidence the audit produced:

- The renderer is Metal-only; the CPU transport is an oracle.
- Material dispatch is a fused transport kernel with a fixed `Material` path.
- The OSL compiler layers already exist in C++ and are hermetic.
- The Rust app and renderer meet at `.mrx`, not at a linked ABI.
- The first OSL consumer is `OslSdf` (Mandelbulb), not a surface shader.

Acceptance: existing renderer builds and renders unchanged; the CPU/GPU baseline
is recorded by `osl_bench` and `gpu_parity`.

### Phase 1 — OSL compiler integration (partially landed)

Goal: produce standard `.oso` from real OSL source without adding a runtime OSL
dependency.

Landed: pinned toolchain discovery, include path, version check, corpus
compilation, fixture refresh.

Remaining:

1. Expose `oslc` invocation and diagnostics to the authoring surface that will
   own OSL shaders (Rust UI or the tetopath shell, whichever the item lives in).
2. Record compiler version + `.oso` format version in the cache/manifest.
3. Decide the authoring policy: source file in the scene/library vs inline
   source.
4. Keep the shell helper as the single discovery path; do not scatter `oslc`
   lookups.

Acceptance: representative shaders compile to `.oso`; failures surface with
file/line; the renderer still has no LLVM/OSL link.

### Phase 2 — OSO frontend (landed in C++)

Goal: parse the exact `.oso` emitted by the pinned compiler.

Landed scope:

- Line-oriented reader following OSL 1.15's grammar.
- Symbol table with params, outputs, globals, locals, temps, constants.
- Types: int, float, color, point, vector, normal, matrix, string, closure,
  struct, arrays.
- Hints (`%line`, `%argrw`, `%read`, `%write`, `%meta`, …), defaults, read/write
  ranges.
- Code sections, instruction operands, jump targets.
- Unknown opcodes and malformed input fail with a line-numbered diagnostic.
- Canonical dump + FNV-1a hash for the golden corpus.

Rules:

- Pin the compiler; a version bump is a deliberate corpus update.
- Do not assume all OSL releases emit identical `.oso`.
- Keep the reader independent of OSL, LLVM, and Metal.

Acceptance: the committed corpus and fixtures parse; canonical hashes are
stable; unsupported input is rejected loudly.

### Phase 3 — Compiler-independent IR (landed in C++)

Goal: one typed structured IR shared by validation, analysis, and codegen.

Landed scope:

- Typed operands and explicit value table.
- Recovered `if`/`for`/`while`/`do-while`/inlined-call structure.
- `break`/`continue`/`return`/`end`.
- Mutable named locals preserved across loop iterations (OSL execution model).
- Line mapping and stable `dump_ir` / `hash_ir`.
- Named rejection of unsupported constructs and closure types (O1).

Design note: this is deliberately **structured**, not a general CFG, because MSL
has no `goto`. Do not add phi nodes or SSA renaming unless a concrete
optimization needs them.

Acceptance: supported programs lower, dump, reload, and hash deterministically;
CPU reference execution matches known results.

### Phase 4 — MSL code generation (landed for `sdf` and surface Stage A; extend next)

Goal: translate IR into deterministic, compilable MSL.

Landed:

- Stable type mappings, variables, functions.
- Control-flow lowering.
- Globals/parameter binding for the `sdf` entry.
- Deterministic source and manifest.
- `[[visible]] osl_sdf_<hash>` entry and parameter/result structs.
- `[[visible]] osl_shade_<hash>` for surface Stage A, with fixed `OslHit` /
  `OslSurface` structs, a closed output-slot set, a compile-time `mask`, and
  manifest parameter offsets for host-side packing.
- Source-level diagnostics naming the opcode and slice.

Remaining roles and operations:

1. `surface` role transport: the `OslShader` item, plan-time compile/reflection,
   parameter packing, and per-hit Metal visible-function dispatch are landed.
   The CPU oracle still refuses an OSL material by name because it has no
   interpreter. Shadow queries and the photon-map kernel do not carry the
   dispatch yet, so OSL materials conservatively block shadow rays and disable
   caustics; `time` is 0 until a frame clock is threaded through.
2. Texture and sampler operations (O2, landed through the Stage A compiler,
   probe, and transport: `texture`, `texture3d` and `environment` with constant
   `wrap`/`colorspace` options, the `alpha` output, typed `MTLTexture` entry
   parameters, a `constexpr sampler`, and explicit level 0). Textured programs
   carry a nested `OslTextureTable` argument buffer and link through the same
   uniform wrapper as untextured programs; 2D and `environment` images load at
   plan time, and `texture3d` loads the documented `.tvox` volume format
   (`load_volume`, `PlanImage.depth`) and uploads it as a 3D `MTLTexture`.
   `gettextureinfo` landed for constant filenames: `resolution`
   (`int[2]`/`int[3]`), `channels`/`subimages`/`miplevels` (scalar `int`) and
   `datawindow`/`displaywindow` (`int[4]`/`int[6]`), folded from plan-time
   image metadata; `exists` always succeeds and reports 0 for an absent or
   unreadable image. Dynamic names, unsupported datanames and the coordinate
   form's UDIM case remain named errors. The matrix form of
   `transform`/`transformv`/`transformn` plus `transpose`, `determinant` and
   the float diagonal `matrix()` landed in O2, named-space object/world/camera
   projections followed on the hit payload's affine rows, and
   `spline`/`splineinverse` landed with the six reference bases.
3. Noise family shared with the existing CPU/GPU noise (O2, landed:
   `noise`/`snoise`/`cellnoise`/`hashnoise` and their periodic forms, 1D–4D;
   gabor in 1D–4D, scalar/triple, with runtime options, both unfiltered and
   OSL's filtered default; simplex/generic are named errors).
4. Derivatives (`Dx`, `Dy`, `filterwidth`) with an explicit differential block
   (`design/29 §3.1`). *(O3a landed: `OslHit` carries the six differential
   fields, the transport fills them from the triangle UV frame plus the primary
   ray cone, and the emitter differentiates straight-line values on demand.
   O3b landed: `OslHit` also carries `dPdu`/`dPdv`, and `calculatenormal`/
   `area` lower through the same straight-line tree. `Dz`, noise/texture
   derivatives, second derivatives and control-flow merges remain named
   errors. Gate: `osl_differential_smoke`.)*
5. Displacement role (later; maps to the existing displacement slice). *(The
   Stage A surface role cannot move geometry. `displace`/`bump` are refused by
   name; a `displacement` role is M5 work.)*
6. Closure construction/output (Stage B).

Rules:

- Reject unsupported constructs by name; never silently simplify.
- Generate individual program functions against a shared ABI first; add
  specialization/inlining only after parity is green.
- Keep emitted source cache-stable for identical IR + options.

Acceptance: generated MSL compiles with the pinned Metal toolchain, matches the
CPU oracle, and is deterministic.

### Phase 5 — GPU compiler analysis (optional; **not** an interpreter)

> **Correction.** The original Phase 5 (a generic GPU OSO/IR interpreter) is
> retired. The engine has no interpreter or opcode VM by design. Immediate
> execution comes from fast MSL compilation plus caching, not from a VM.

Goal: move data-parallel **compiler analysis** to Metal only when measured to
help.

Candidate workloads:

- Opcode classification/counting, instruction indexing.
- Independent basic-block and dependency analysis.
- Constant/uniformity analysis, dead-instruction and repeated-expression
  candidates.
- Material-graph reachability and usage statistics.

Implementation:

1. Define a compact GPU IR buffer layout.
2. Keep IR GPU-resident between compatible passes.
3. Avoid readback except for host codegen/diagnostics.
4. Compare every pass against a CPU reference.
5. Keep CPU fallbacks for small shaders and irregular control flow.

Acceptance: GPU results match CPU; dispatch/transfer/sync costs are measured;
only passes with end-to-end benefit use the GPU. This work belongs to `design/30`
workstream E and must not introduce a second execution backend.

### Phase 6 — Metal runtime JIT and hot reload (seam landed)

Goal: compile generated MSL and install new program pipelines without
interrupting rendering.

Landed:

- `newLibraryWithSource:` in-process compile.
- `MTLLinkedFunctions` self-link of a generated `[[visible]]` entry.
- Content-hash-keyed library/PSO cache for the process.
- `shader_gpu_smoke` parity and refusal cases.

Remaining for OSL roles:

1. ~~Compile OSL-generated MSL through the same seam.~~ **Landed** for the
   `surface` Stage A and closure roles: the GPU probe and the plan transport
   compile and link the generated `[[visible]]` entry in process.
2. Keep the previous valid program active during compilation.
3. Swap at a safe supervisor synchronization point.
4. Preserve the previous pipeline on failure.
5. Cancel/supersede obsolete requests.
6. Offline `xcrun metal` fallback and `MTLBinaryArchive` are caches, never
   shipped library content.

Acceptance: programs compile without restarting the renderer; failed compilation
does not destroy the last working program; the render loop is not stalled.

### Phase 7 — Renderer services and expanded OSL compatibility (planned)

Goal: grow from the arithmetic/control-flow wedge to a documented OSL subset.

Candidate services:

- Textures, filtering, projections, `gettextureinfo`. *(Textures/filtering and
  `gettextureinfo` landed in O2; the matrix form of `transform()`/
  `transformv()`/`transformn()`, named-space object/world/camera projections
  and `spline`/`splineinverse` landed in O2 as well.)*
- Noise family and fBm/pnoise. *(Noise family and both gabor modes landed in
  O2.)*
- Attribute access, messages, `printf` debug ring. *(Attribute access and the
  `printf` debug ring landed in O2: `getattribute` answers `osl:version` and
  `s`/`t`, plus `isconnected`/`isconstant`, while other namespaces are named
  refusals. `printf` appends a site id and raw scalar slots to a bounded device
  ring; the host formats them from emitted site metadata and never writes
  stdout. Messages (`setmessage`/`getmessage`) remain planned.)*
- Generic pattern programs with arbitrary outputs. *(Landed: the `pattern`
  role shares the `OslHit`/texture payload with Stage A, emits a per-program
  result struct, reflects `pattern_outputs[]`, exports the uniform
  `osl_link_<hash>` wrapper, has a plan role and a GPU parity probe. A
  material does not consume the outputs yet: that is the shader-group slice.)*
- `trace`, ray-type transport (`raytype` has the camera bit landed), ray
  attributes.
- Surface/volume globals.
- Shader groups/connections beyond parameter binding (currently a Tier 2
  refusal).
- Additional closure families.
- Volume shading.

Maintain a compatibility matrix with four states:

- Supported and tested.
- Partially supported.
- Unsupported.
- Requires renderer-specific implementation.

Do not claim full OSL compatibility before validating against the real corpus
(§8).

### Phase 8 — OSL closures and BSDF integration (Stage B compiler + dispatch landed)

Goal: preserve OSL material behaviour in the path tracer instead of reducing
shaders to a flat parameter set.

Stage A (land first): an OSL surface shader writes the existing `Material`
slots (albedo, roughness, F0, transmission, emission). No integrator change;
reuse every BRDF. The compiler, plan contracts, and per-hit Metal dispatch are
landed (`include/tetopath/osl_surface.h`, `osl_shade_<hash>`, `osl_surface_smoke`,
the `OslShader` item in `osl_program.h`, `osl_shader_plan_smoke`).

Stage B: the shader returns a closure list. The **compiler and packet probe**
landed on 2026-11-10 (`osl_closure_<hash>`, `gpu_osl_closure_eval`,
`osl_closure_smoke`). B2a followed: the plan accepts `role = closure` and
reflects `closure_output`/`closure_packet_bytes`, and
`gpu_osl_closure_dispatch_eval` drives the uniform `osl_link_<hash>` wrapper
through a one-entry `MTLVisibleFunctionTable`, proving the transport call
shape. B2b1 then reflected the compile-time closure type set
(`include/tetopath/osl_closure.h`, plan/manifest `closure_type_mask` plus the
`closure_types` names) so the runtime can refuse an unhandleable lobe set
before rendering. B2b2a added the first transport path: the plan also
reflects `closure_flag_mask`, accepts emission/holdout/thin-wall transmission
and refuses anything else by lobe name; the kernel runs the closure role
through its own visible-function table with one 400-byte packet per internal
pixel and a host-read status word that fails a dropped/unsupported lobe by
program name. B2b2b added the diffuse lobe: additive diffuse slots share the
cosine density, so the summed colour is a Lambert albedo and the transport
reuses the fixed cosine-sampled path (NEE/MIS weights included), which makes
sampling and PDF parity the same code; `osl_closure_smoke` requires a diffuse
closure to match a fixed Lambert material bit-for-bit. B2b2c added the
isotropic ggx microfacet reflection: with no transmission, equal
`xalpha`/`yalpha` and a positive ior it is a GGX conductor whose F0 is the
dielectric Fresnel term, so the transport reuses the fixed metal path with
`roughness = sqrt(alpha)` and the gate requires bit-identical parity with a
fixed metal material. B2b3 added the delta mirror: `reflection(N, eta)` is a
microfacet slot carrying the delta flag, so the transport reflects the ray in
the mirror direction and multiplies the throughput by a Schlick Fresnel weight
instead of sampling a finite-alpha lobe; `reflection(N)` (eta 0) is OSL's
ignore-fresnel perfect mirror. B2b4 added delta refraction: `refraction(N,
eta)` is a transmission slot carrying the delta flag; alone it refracts with
weight `1 - F`, and with a matching delta mirror the pair is sampled as one
Fresnel reflect/refract branch (TIR reflects). B2b5 added the additive sheen
layer: `sheen_bsdf(N, albedo, roughness)` maps onto the fixed sheen fields, so
a sheen-only, diffuse+sheen or metal+sheen packet reuses the fixed path's
sampling and NEE weights and the gate requires bit-identical parity with a
fixed material that has the same sheen layer. B2b6 added the one diffuse + one
finite microfacet mixture: it is sampled per lane (pick diffuse by luminance,
else GGX) with the summed BRDF divided by the two-lobe mixture density, and
that density is the NEE/emission MIS pdf; a zero-weight half falls back to the
fixed single-lobe path. B2b7 added the diffuse + scalar-F0 microfacet + sheen
reduction: when the microfacet F0 is untinted, the packet is exactly the fixed
`Specular` model (model 2 has a scalar specular F0), so the transport reuses
that path and the gate requires bit-identical pixels against a fixed Specular
material with the same albedo, specular, roughness and sheen layer. B2b8 added
the coloured-F0 three-layer case: with no fixed model, a diffuse +
coloured-F0 microfacet + sheen packet rides the B2b6 per-lane mixture and the
additive sheen term is folded into the summed BRDF; the diffuse+GGX density
already covers the hemisphere, so no third sampling strategy is needed. The
gate requires sun-only NEE to equal the summed analytic BRDF and a constant-sky
mean to equal the summed-BRDF quadrature. B2b9 extended the Stage A texture
runtime to the closure role: `texture`/`gettextureinfo` now bind through the
same nested `OslTextureTable` argument buffer and the plan records the same
`textures` entries, so a closure can be tinted by an image; the gate samples
`texture_grid.ppm` at constant texel centres and requires the frame to match a
fixed Lambert material tinted with that texel. B2b10 added the multi-lobe
finite mixture: any number of diffuse/microfacet/sheen lobes are sampled
pick-one with the summed BRDF divided by the summed mixture density, and that
density is the NEE/emission MIS pdf; the single-microfacet B2b7/B2b8 fast
paths stay in place, and the gate requires sun-NEE analytic parity plus a
constant-sky quadrature match within 1% at `spp = 8192`. B2b11 mixed
thin-wall transmission with a finite lobe as one discrete/continuous pick-one
estimator: the straight-through branch is taken with probability
`1 - cont_scale`, and the continuous density is scaled by `cont_scale` for
NEE and the emission gather; the gate requires sun-NEE diffuse parity and a
constant-sky mean equal to the diffuse quadrature plus the transmitted sky
within 1%. B2b12 extended that estimator to delta reflection/refraction: a
delta mirror, a delta transmission or a Fresnel reflection+refraction pair
mixed with a finite lobe takes the discrete branch with probability
`1 - cont_scale`, divides its Fresnel weight by that probability, and leaves
the continuous branch dividing by `cont_scale * pdf`; the delta selection
weight is the tint luminance. A mixed delta+finite packet is no longer a delta
event, so the continuous branch still runs NEE and environment MIS. The gate
requires `reflection`+diffuse and `refraction`+diffuse sun-NEE to equal the
diffuse analytic BRDF and a constant-sky mean (`spp = 8192`) to equal the
diffuse quadrature plus the delta branch's normal-incidence weight times the
sky within 1%. B2b13 added the anisotropic ggx microfacet: `xalpha != yalpha`
uses an anisotropic NDF with height-correlated Smith masking-shadowing and
joins the finite-lobe estimator, with the tangent azimuth stored in `slot.a.w`
relative to the hit's UV frame (Duff frame when the hit has no UV tangent).
The 4-arg isotropic form keeps the fixed metal path bit-for-bit. The gate
renders a plane at two orthogonal tangents and requires sun-NEE analytic
parity, a constant-sky quadrature match within 1% at `spp = 8192`, and
different images for the two tangents. B2b14 added the rough transmissive ggx
microfacet: `refract=1` is a transmission-only lobe and `refract=2` is that
lobe plus its reflection half. The transmission joins the finite-lobe
estimator as a lower-hemisphere branch sampled with OSL's VNDF micro-normal
routine, anisotropic D/Lambda, height-correlated Smith masking-shadowing and
the exact dielectric Fresnel transmission term; `osl_finite_pdf` splits the
finite density with `trans_scale`/`reflection_scale`. The packet stores the
material ior on entry and the transport inverts it when the ray exits the
tracked boundary; TIR on exit drops the transmission half (documented
limitation). The gate renders a transmission-only plane whose constant-sky
mean matches the analytic transmission quadrature within 1%, a `refract=2`
plane matching reflection+transmission, and an anisotropic transmission plane
at a tilted view whose two orthogonal tangents produce different images. A
closure material with an authored fixed transmission/sheen/coat/emission is a
named plan error; multi-sheen-roughness, thin-wall+
transmissive microfacet and sheen-only with thin-wall/delta/transmission are
named transport refusals; a zero-alpha microfacet (without the delta flag) is
a named transport refusal; and delta lobes with inconsistent iors are a named
refusal. B2b15 adds the reflection-only dielectric coat: `dielectric_bsdf`
with a compile-time-zero transmission tint is a type-5 coat slot with
`F0 = reflection_tint * schlick_f0(ior)`, reusing the fixed coat/metal lobe for
bit-identical isotropic parity and the B2b13 anisotropic model when
`roughness_x != roughness_y`. B2b16 propagates closure transparency into
shadow rays: a program whose compile-time type set is exactly thin-wall
transmission is fully transparent, so shadow rays pass it with the fixed
path's binary `fakeShadows` semantics (no tint attenuation yet), while a
partial mix still blocks. B2b17 completes per-lane count masking: the packet
`count` is per lane, so `integrate_osl_closure` loops each lane to its own
clamped count and the hardware masks the inactive lanes; a closure program
that branches still leaves zero-initialised temps, so a skipped lobe is an
empty packet, never stale scratch. B2b18 lets thin-wall transmission and a
delta reflection/refraction coexist: both are discrete, so the non-continuous
probability is split by luminance between them and one draw selects
continuous, thin-wall or delta. The thin branch divides its tint by its own
selection probability, the delta branch divides its Fresnel weight by the
delta share, and the continuous branch keeps the finite-lobe weights and
`cont_scale`-scaled density. A pure thin+delta packet is the degenerate
two-way split with zero continuous probability and zero NEE. The named Stage B
transport slices are complete; the fused loop stays default until the measured
divergence experiment (doc 30 E3).
Contracts from `design/29 §5.2`:

```c
struct ClosureSlot {          // 48 B, 16-byte aligned
  uint  type;                 // 0 diffuse, 1 microfacet, 2 transmission,
                              // 3 emission, 4 sheen, 5 coat, 6 holdout
  uint  flags;                // bit 0 thin-wall, 1 delta, 2 Oren-Nayar
  float weight;
  uint  pad;
  float4 a;                   // colour / F0
  float4 b;                   // roughness / ior / anisotropy
};
struct ClosurePacket {        // 8 slots max, 400 B per shaded point
  uint  count;
  uint  overflow;             // dropped lobes; zero means the packet is whole
  uint  pad[2];
  ClosureSlot slots[8];
};
```

The 2026-11-10 B1 slice corrected the packet size to **400 B**: the 16-byte
header (`count`, `overflow`, two pad words) plus `8 * 48 B`. The earlier
384 B figure counted only the slot array. `overflow` replaces one pad word so a
ninth lobe is recorded, never silently dropped.

Rules:

- `Material` stays on its fixed-function path and keeps its current 224 B layout
  (`shader_contract.h` `kMaterialBytes`, enforced by `sizeof(Material)` in
  `kernels.metal`); an OSL material gets a program index, not a new set of
  fields.
- The packet is written to a `device` buffer, not returned by value.
- The integrator loops to the maximum per-lane count and masks the rest.
- Divergence is measured before any wavefront split; the fused loop stays the
  default until data says otherwise.

Acceptance: supported closures participate correctly; sampling and PDF agree;
multiple lobes and mixtures work; reference scenes match.

### Phase 9 — Adaptive execution and promotion (revised)

> **Correction.** The original Tier 1 "interactive interpreter" tier is gone.
> Tiers are now about **MSL specialization and sharing**, with the CPU oracle
> kept for tests only.

Tiers:

| Tier | What | Use |
|---|---|---|
| A — CPU oracle | real OSL / CPU transport | parity and correctness gates only; never user-selectable |
| B — Shared generated program | one MSL program per content hash; ABI-compatible programs grouped by `wave_key` | default for edited and stable materials |
| C — Specialized MSL | constants folded, per-material specialization | only when measured savings repay compile cost |

Promotion inputs:

- Execution frequency.
- Compilation and pipeline cost.
- Shader complexity.
- Material reuse count.
- Parameter update frequency.
- Measured program time vs estimated native savings.
- Cache pressure and memory.

Acceptance: editing stays responsive; stable materials can be promoted;
compilation cost is justified by measured savings; cache churn is bounded.

---

## 6. GPU memory and data flow

Keep frequently accessed data GPU-resident and separate it by update frequency.

Suggested logical buffers:

```
ProgramParameterBuffer      // constant, per program, stable float4 block
ProgramGlobalBuffer         // scene-dependent globals
TextureDescriptorBuffer     // or argument buffer once the budget is exceeded
ClosureBuffer               // device buffer, per shaded point (Stage B)
MaterialResultBuffer        // parameter-shader output (Stage A)
```

Separate:

- Immutable program code (compiled MSL, not an instruction array).
- Mutable material parameters.
- Scene-dependent globals.
- Texture resources and descriptors.
- Per-intersection shading data.
- Per-dispatch temporary data.

Use suballocation or shared arenas where appropriate. Avoid copying complete
material graphs back to the CPU after each pass. Track bytes uploaded, bytes read
back, synchronization points, and dispatch count; GPU residency is only useful
when it reduces total work.

---

## 7. Compilation cache and invalidation

Generated names are content-addressed with a 64-bit FNV-1a hash
(`include/tetopath/shader_name.h`):

```
OSL      hash = ir::hash_ir(canonical IR dump; module name excluded)
graph    hash = shader_program_hash(schema, family, ops, image refs, ranges)

name = osl_<role>_<16-hex> | tp_<role>_<16-hex>
wave = osl@<role>@<param-tail>@<output-tail>
```

The content hash is the **function selector**. The **wave key** groups programs
that share a call ABI so they can ride one library and one visible-function
table. Authoring names are diagnostic only and must not invalidate code.

Native artifacts add their own key:

```
MTL cache key = source hash
              + MSL language version
              + Metal toolchain build
              + tier/feature flags
              + runtime-library version
              + renderer ABI version
```

Cache artifacts independently:

- Parsed `.oso`.
- Serialized IR.
- Optimized IR.
- Generated MSL.
- Compiled Metal libraries.
- Pipeline states where appropriate.

Separate code from parameters: ordinary parameter changes update buffers and
must not invalidate compiled code unless the parameter was deliberately
specialized. Corrupt or version-mismatched cache entries are recompiled, never
loaded.

---

## 8. Correctness and performance testing

Use one shared shader corpus across execution paths.

### Corpus layers

1. **Hermetic fixtures** — committed `.oso` under `tests/osl/fixtures/`, used by
   `osl_ir_smoke` without `oslc`.
2. **Author-time corpus** — `tests/osl/corpus/*.osl` recompiled by
   `tests/osl_corpus.sh` with the pinned compiler; `expected.json` pins dumps
   and op counts.
3. **Real-world corpus** — the tree cited by earlier revisions,
   `library/scene-mesh/osl-shaders-master` (114 `.osl` files), is **not in this
   repository**. The available large source is the 100 upstream `.osl` files
   under `third_party/MaterialX`; use them as an opt-in classification corpus.
   Add a per-shader compatibility matrix and promote passing shaders into the
   gate corpus incrementally.

   Classification landed 2026-11-12: `tools/osl_compat.py` always writes the
   source-feature inventory and, when the pinned `oslc` is present, also
   compiles standalone shaders and runs `osl_compile_probe` through the reader
   → IR → MSL emitter. `tests/osl_compat.sh` checks the inventory against
   `tests/osl/compat_baseline.json`. The pinned compiler itself is reproducible
   from the vendored source with `tools/build_osl_toolchain.sh` (out-of-tree
   into `build/osl-toolchain`; the reference tree is not modified). MaterialX
   contributes 7 standalone shaders plus 93 generator fragments; the opt-in
   `library/osl` root adds 11 real-world shaders (local/untracked, not required
   for the gate). Before the pattern role,
   lowering stood at 12/18 standalone shaders (4 `sdf` plus
   `constant_color.osl`, `constant_color4.osl`, `constant_vector2.osl`,
   `constant_vector4.osl`, `closure_passthrough.osl`, `envmap.osl`,
   `raytype_background.osl`, and `MAGaborNoise.osl` after filtered gabor). The
   first promotion
   landed: the closure role accepts the global `Ci` as the implicit Stage B
   output, so shaders that do not declare an `output closure color` parameter
   lower when their body is inside the closure-packet slice. The second
   promotion fixed `.oso` jump numbering: targets are global instruction
   indices, so parameter default sections before `___main___` shift every
   branch. Resolving targets against each section's base promotes `MABarbWire`
   and corrects three previously mis-lowered shaders whose then blocks had
   absorbed the following op. The third promotion transports dotted struct
   parameters: `oslc` emits an aggregate `param struct color4 Cin` plus real
   field params (`Cin.rgb`, `Cin.a`); the emitter and plan skip the container,
   pack the fields in declaration order and mangle them to `Cin_rgb`/`Cin_a`,
   while a whole-struct operand is a named refusal. The fourth transports
   closure parameters as a 400-byte packet in the same block: the closure role
   binds `Cin` by value, and the plan packs an empty packet until shader-group
   connections land. The fifth transports string input parameters as
   plan-time constants: a `texture`/`environment` filename may name a scalar
   string parameter, the emitter records a parameter-bound image binding (no
   constant-block lane), and the plan resolves the authored `param.<name>` or
   `.oso` default before loading pixels; other string uses are named refusals.
   `background()` maps to the emission closure slot, so `envmap.osl` lowers.
   The sixth transports the camera ray type: `raytype("camera")` is a bit test
   on the hit's ray-type mask, which rides the 32nd float of the Stage A/B hit
   pack; the transport sets the bit on primary rays and leaves secondary rays
   empty, so `raytype_background.osl` lowers. Other ray-type names are named
   refusals until those bits are carried. The seventh slice answers attribute
   access: `getattribute` for `osl:version` and `s`/`t`, plus `isconnected`
   and `isconstant`, with the remaining standard namespaces as named
   refusals. The eighth lowers the matrix form of
   `transform`/`transformv`/`transformn`, `transpose`, `determinant` and the
   float diagonal `matrix()`; the named-space object/world/camera forms then
   landed on the `OslHit` affine rows, with screen/raster/NDC/shader as named
   refusals.
   The ninth is the generic `pattern` role: arbitrary authored outputs, a
   per-program result struct, `pattern_outputs[]` reflection and a GPU probe;
   its plan role and uniform `osl_link_<hash>` wrapper followed. It promotes
   `ElJuliaSets.osl`, `MAChainmail.osl`, `MAWoodGrain.osl` and
   `TDcell_noise.osl`, taking the opt-in set to 16/18 (9 `pattern` + 7
   `closure`). The five shaders the earlier `sdf` catch-all reported
   (MABarbWire, MAChainLink, MAGaborNoise, MRMandelbrot, SAMandelbrot) are
   arbitrary-output patterns and are now classified as such. The queue
   continues with the remaining renderer services.

Do not make the MaterialX tree a hard gate on day one. Classify first, then
promote the shaders that exercise each newly supported feature.

### Test categories

1. Arithmetic and type conversion.
2. Procedural patterns.
3. Noise.
4. Texture lookup and filtering.
5. Derivatives.
6. Shader globals.
7. Shader groups and connections.
8. Diffuse closures.
9. Glossy closures.
10. Reflection and refraction.
11. Emission.
12. Mixed and layered closures.
13. Unsupported-feature diagnostics.
14. Role and ABI errors (`sdf` vs `surface`, wave-key mismatches).

### Execution paths to compare

- CPU oracle / reference OSL (tests only).
- Generated MSL through the device.
- Offline-compiled vs in-process-compiled MSL (both must agree).

There is no interpreter path to compare.

### Metrics

- `.oso` parse time.
- IR lowering time.
- CPU/GPU analysis time.
- MSL generation time.
- Metal library compilation latency.
- Pipeline creation latency.
- Program execution time.
- GPU dispatch and synchronization overhead.
- CPU/GPU transfer volume.
- Frame-time impact.
- Memory consumption.
- Image and numerical differences.

Use identical inputs and deterministic seeds. Define tolerances explicitly:
arithmetic/control flow bit-identical; transcendentals within a small relative
tolerance; noise targeted at bit-exactness, compared statistically until then.
`osl_noise_smoke` is the current reference step (CPU transcription at 2e-5
relative plus statistical/periodicity checks); it does not replace the
liboslexec oracle. Never widen a tolerance without a doc update.

### Existing gates to extend

- `osl_oso_smoke` — reader + corpus.
- `osl_ir_smoke` — IR + emitter + Metal compile.
- `osl_noise_smoke` — O2 noise family vs a CPU transcription of OSL's
  non-SIMD `oslnoise.h`, with statistical and periodicity invariants; also
  gabor (1D–4D, scalar/triple, periodic, anisotropic/hybrid direction, runtime
  bandwidth/impulses and `do_filter`, both unfiltered and OSL's filtered
  default) against a transcription of `gabornoise.cpp`, including the
  filter-setup/slice/2D-filter math and a check that filtering materially
  changes the result.
- `osl_texture_smoke` — O2 textures through the real pipeline: committed
  three-binding fixture plus generated 2D/3D/environment cases, wrap/colorspace/
  alpha reflection, texel-center exactness, doc 34 filtered bound, plan-time
  image loading, `.tvox` volume intake and transport, and the named 2D/3D
  mismatch refusals.
- `osl_differential_smoke` — O3a/O3b differentials: committed fixtures plus a
  GPU probe over `dPdx`/`dPdy`/`dudx`/`dudy`/`dvdx`/`dvdy` and the geometric
  tangents `dPdu`/`dPdv`, `Dx`/`Dy` of a straight-line expression, `filterwidth`,
  `calculatenormal` and `area` parity, and named refusals for `Dz`, `displace`/
  `bump`, wrong result types, missing globals, unsupported source ops and
  multiple definitions.
- `osl_shader_plan_smoke` — O4 plan + transport: untextured and textured
  materials render through the linked visible-function table and change pixels
  versus a fixed-path control.
- `osl_closure_smoke` — O4/O5 Stage B plan and transport: closure packets,
  every landed closure family, and the camera `raytype()` bit through the hit
  payload.
- `osl_corpus.sh` / `osl_fixtures.sh` — pinned toolchain.
- `osl_bench.sh` — image baseline.
- `mandelbulb_smoke` — SDF geometry/animation.
- `shader_gpu_smoke` — in-process compile/self-link.
- `shader_wave_smoke` — ABI grouping.
- `gpu_parity` — image parity including the Mandelbulb case.

---

## 9. Recommended implementation order

| Order | Milestone | Reason | Status |
|---:|---|---|---|
| 1 | Repository audit | Establish real integration constraints | Done |
| 2 | `oslc` integration | Obtain authentic `.oso` | Done (pinned out-of-tree build recipe + corpus) |
| 3 | `.oso` reader | Decode the actual format | Done |
| 4 | Typed structured IR | Stable compiler boundary | Done |
| 5 | MSL emitter, `sdf` role | Prove the native path early | Done |
| 6 | Runtime JIT + visible-function table | End-to-end program install | Landed for OSL surface dispatch |
| 7 | `surface` role (Stage A) | Make first materials useful in path tracing | Compiler + plan + transport dispatch landed |
| 8 | Textures/noise/projections | Real pattern shaders | Noise, 2D/environment Stage A textures (constant or string-parameter filenames), `.tvox` 3D volume upload, and constant-name `gettextureinfo` (resolution/channels/subimages/miplevels/datawindow/displaywindow plus `exists`) landed through the transport (O2/O6); the matrix form of `transform()`/`transformv()`/`transformn()` landed (O2), and the named-space object/world/camera forms followed on the hit payload's affine rows; the generic `pattern` role landed with a plan role, link wrapper, GPU probe and four corpus promotions |
| 9 | Differentials | Correct filtering/bump | O3a and O3b landed (`osl_differential_smoke`: `Dx`/`Dy`/`filterwidth`, `dPdu`/`dPdv`, `calculatenormal`, `area`); geometric displacement is the M5 displacement role |
| 10 | Closures + BSDF (Stage B) | Arbitrary OSL materials | Compiler + 400 B packet + probe landed (B1); plan role + function-table dispatch probe landed (B2a); closure type/flag-set reflection landed (B2b1/B2b2a); emission/holdout/thin-wall transport landed (B2b2a); diffuse Lambert transport with bit-identical sampling/PDF/MIS parity landed (B2b2b); isotropic ggx microfacet reflection with bit-identical fixed-metal parity landed (B2b2c); delta mirror reflection transport landed (B2b3); delta refraction and the reflection+refraction dielectric pair landed (B2b4); the additive sheen layer with bit-identical fixed-path parity landed (B2b5); the diffuse+microfacet per-lane mixture landed (B2b6); the diffuse+scalar-F0 microfacet+sheen reduction to the fixed `Specular` path landed with bit-identical parity (B2b7); the coloured-F0 three-layer mixture landed with analytic NEE/quadrature parity (B2b8); textured closure transport through the shared Stage A runtime landed (B2b9); the multi-lobe finite mixture landed (B2b10); thin-wall+finite discrete/continuous mixture landed (B2b11); delta+finite discrete/continuous mixture landed (B2b12); anisotropic ggx microfacet reflection landed (B2b13); the rough transmissive ggx microfacet with `refract=1`/`refract=2` landed on the finite-lobe estimator with OSL's VNDF sampler, anisotropic D/Lambda, height-correlated Smith and dielectric Fresnel (B2b14); the reflection-only dielectric coat (B2b15); closure transparency in shadow rays (B2b16); per-lane count masking (B2b17); thin-wall+delta sharing one discrete pick with the finite branch (B2b18) |
| 11 | Expanded services + corpus promotion | Grow compatibility honestly | In progress: classification landed (`tools/osl_compat.py`, `tests/osl_compat.sh`); the `Ci` closure global is accepted as the implicit Stage B output, global `.oso` control-flow region bounds are fixed, dotted struct parameters pack their fields, closure input parameters ride a 400-byte packet, string input parameters bind texture/environment filenames with `background()` mapped to emission, and the camera bit of `raytype()` rides the hit payload; the generic `pattern` role adds arbitrary outputs, a plan record, the uniform `osl_link_<hash>` wrapper and four more promoted shaders (16/18 standalone shaders lower, 9 `pattern` + 7 `closure`); gabor noise (unfiltered and OSL's filtered default) and the legacy gabor opcodes are supported, with `MAGaborNoise.osl` now lowering; attribute access (`getattribute` for `osl:version` and `s`/`t`, plus `isconnected`/`isconstant`) and the matrix form of `transform`/`transformv`/`transformn` (plus `transpose`/`determinant` and float diagonal `matrix()`) landed without promoting a corpus shader; named-space object/world/camera projections followed on the `OslHit` affine rows (screen/raster/NDC/shader are named refusals), with no corpus promotion; the remaining renderer services are next |
| 12 | Adaptive specialization | Native/specialized policy | Planned |
| — | GPU compiler analysis | Optional, measured only | Not started |

The first end-to-end usable surface material should arrive before investing
heavily in GPU compiler optimization.

---

## 10. Architectural constraints and non-goals

- Do not introduce LLVM or `liboslexec` as a renderer dependency.
- Do not rewrite the existing C++ path tracer.
- Do not make the Rust application the owner of Metal objects.
- Do not assume the GPU can execute Apple's MSL compiler.
- Do not reintroduce a GPU OSO/IR interpreter or opcode VM.
- Do not add a second shading backend or a SPIR-V/GLSL hop.
- Do not force every compiler pass onto the GPU.
- Do not introduce unnecessary GPU readbacks or global synchronization.
- Do not recompile program code for ordinary parameter changes.
- Do not sacrifice correctness merely to increase GPU utilization.
- Do not assume undocumented `.oso` encoding or semantics.
- Do not claim full OSL compatibility before testing.
- Preserve the CPU oracle for correctness and fallback-in-tests.
- Keep the IR independent of MSL and of execution policy.
- Keep authoring names out of content hashes.

Non-goals: OSL cameras, OSL baking, point clouds, `gather`/`surfacearea`,
recursion, unbounded loops, dynamic strings, and a user-selectable CPU renderer.

---

## 11. Final target workflow

```
Artist edits OSL
       │
       ▼
oslc (pinned, author/build time) → .oso
       │
       ▼
tetopath .oso reader → typed structured IR
       │
       ▼
role/tier/ABI checks → named plan errors
       │
       ▼
MSL emitter → osl_<role>_<hash>.msl + manifest
       │
       ├── offline: xcrun metal → .metallib
       └── live:    newLibraryWithSource: → MTLLibrary
       │
       ▼
MTLLinkedFunctions + MTLVisibleFunctionTable
       │
       ▼
tetopath transport (Metal)
       │
       ▼
interactive viewport / rendered image
```

### Definition of success

OSL materials can be edited, compiled, validated, cached, and executed inside the
existing application without restarting the renderer, with the CPU oracle
proving correctness and the Metal path doing the work.

The GPU performs rendering and any compiler analysis that is demonstrably
beneficial. Host-side work is limited to language compilation, orchestration,
source generation, Metal native compilation, and operations that require or
benefit from the CPU.

---

## 12. Repository action items produced by this audit

1. ~~**Restore or remove `docs/design/29-osl-gpu-compiler.md`.**~~ **Done (2026-11-09).**
   The O0–O7 / D0–D5 plan is restored at repository-root
   `docs/design/29-osl-gpu-compiler.md` as a labelled reconstruction; `design/29` and the
   source/tool/test references are valid again.
2. ~~**Clarify ownership in `design/29`.**~~ **Done (2026-11-09).** `design/29`
   now states that `src/osl` is the renderer's portable core and the Rust app
   owns authoring/persistence only.
3. ~~**Add the real-world corpus classification.**~~ **Done (2026-11-12).**
   `tools/osl_compat.py` + `tests/osl_compat.sh` classify the 100 MaterialX
   `.osl` files (7 standalone shaders, 93 generator fragments) against the
   supported/partial/unsupported/renderer feature table and, when the pinned
   `oslc` is available, lower each standalone shader through the reader → IR →
   MSL emitter. The source inventory is pinned by
   `tests/osl/compat_baseline.json`; extra roots such as `library/osl` are
   opt-in and never enter the baseline. `tools/build_osl_toolchain.sh` builds
   the pinned 1.15.3.0 compiler out-of-tree. **Remaining:** per-shader
   promotion, continuing with the remaining renderer services after the landed
   `Ci` closure-global output, global `.oso` control-flow bounds, dotted struct
   parameters, closure input packets, string texture-filename parameters,
   camera ray-type transport and gabor noise (unfiltered and filtered).
4. **Decide the OSL authoring surface.** Add `OslShader`/`OslSdf` to the Rust
   `ItemKind` registry and `.mrx` export, or state explicitly that OSL authoring
   stays in the tetopath shell.
5. **Land the `surface` role (Stage A).** It is the shortest path from the SDF
   wedge to materials that affect the existing transport.
6. **Document the `sdf`-only role gate** next to the `OslSdf` item so the
   current limitation is discoverable.
7. **Add a named diagnostic for the missing interpreter expectation.** If a user
   asks for "execute this OSO without compiling", the answer is the straight-line
   MSL path; record that in the error/help text rather than implying a VM exists.
8. ~~**Fix the stale `Material` size in `design/29 §5.3`.**~~ **Done
   (2026-11-09).** `design/29 §5.3` now says 224 B, matching `kMaterialBytes`
   and the `kernels.metal` static assert.
9. ~~**Fix the stale path in `tests/osl/fixtures/README.md`.**~~ **Done
   (2026-11-09).** The refresh instructions now say `cd renderer/tetopath`.
10. ~~**Land O3b tangents and normal/area differentials.**~~ **Done
    (2026-11-09).** `OslHit` carries `dPdu`/`dPdv`; the probe ABI grew to 31
    floats and is 56 after the O4 ray-type lane and the O2 named-space affine
    rows;
    `calculatenormal`/`area` lower through `cross(Dx, Dy)` and the gate covers
    both fixtures. **Remaining:** geometric displacement is not an O3b item —
    the Stage A surface role cannot move geometry. Add a `displacement` role
    mapped to the existing displacement slice in M5; `displace`/`bump` stay
    named refusals until then.

---

## 13. Open questions

- Does `.oso` alone carry enough type/param metadata, or is `oslinfo` needed at
  author time?
- Is `newLibraryWithSource:` fast enough for the OSL live-edit loop, or do OSL
  edits always take the offline path?
- Is `MTLLinkedFunctions` link cost low enough to keep one transport PSO, or does
  the OSL surface role need a standalone shade kernel?
- Closure cap 4 or 8 (memory vs worst-lane divergence)?
- Do SDF hits and mesh hits share the shade queue as OSL coverage grows?
- Should the library store a compiled `.metallib` for speed, accepting that it is
  device/OS specific and must be revalidated?
- Which subset of the in-tree MaterialX corpus becomes the first promotion
  target, and what is the promotion rule (feature coverage vs image parity)?
- Does the restored `docs/design/29-osl-gpu-compiler.md` O0–O7 order match the landed code,
  or does it need a renumbering pass? (It was reconstructed from `design/29` +
  this page, so treat its ordering as provisional until the source headers and
  tests are re-read against it.)
