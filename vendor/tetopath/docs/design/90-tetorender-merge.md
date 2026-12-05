# 90 — TetoRender → tetopath merge

Status: **in progress** (2026-12-02; P0/P1 landed, P2 landed except
`--subsample`, which is declined as a non-alias of `--film-scale`; P3a–P3d and
P6 implemented, gates pending; P4 `motion` landed and the opt-in MetalFX
temporal-denoise seam implemented, gate pending). The ordered
plan is [`phase.md`](../../phase.md); this page owns the row-level detail.
Source: `/Volumes/build/devel/projects/TetoRender` (Swift 6 / Metal, left untouched)
Target: this repository (C++20 / Metal)
Decision: **one renderer**. tetopath is the surviving codebase; TetoRender's
landed features are ported into it. No Swift code, `.metal` text, ABI table or
catalog is copied verbatim — each feature is re-authored in tetopath's own
vocabulary, with its own tests and gates.

This document is the authority for the merge. Each slice below records its
intent, acceptance criteria and status. A slice is only `landed` when its
tests pass under `sh build.sh --test`.

## Scope

### In scope

Only TetoRender features that are **landed and runnable** (per its
`docs/ROADMAP.md` dated headers and the corresponding code). Planned-only
slices have nothing to port and are recorded in §8.

1. Kernel-family registry with 64-bit hash keys and host dispatch by hash
   (`kernels` CLI listing).
2. Sampling surface: `SamplingConfig` / `RenderStatistics`, CLI flags
   (`--spp`, `--adaptive`, `--noise-threshold`, `--min-samples`,
   `--max-render-time`, `--subsample`), 12-bit luminance adaptive early stop.
3. AG2 device configuration: explicit device index and GPU-memory reserve,
   18-byte encoding, fingerprint, host-only (no uniform change).
4. OSL function surface: 66-row stdlib, 26-key shading context, 22 texture/UV
   rows, 62 procedural/noise rows — delivered as conformance coverage tables
   over the existing front end/emitter (supported or named refusal), not as a
   second C++/MSL evaluator library.
5. PBR material path: metallic/roughness material table, CPU and Metal
   integrators, scene preset and CLI flag.
6. AOV guide set (beauty, albedo, normal, depth, motion, denoise-strength) and
   the MetalFX temporal denoised viewport with history reuse.
7. `debug` CLI command: per-sample radiance and RNG state for one pixel.
8. PPM/PNG output parity helpers where tetopath has no equivalent.

### Out of scope (already present in tetopath)

Cauchy/Abbe dispersion (mode 2/1, `include/tetopath/material.h`,
`src/core/material.cpp`); AOV beauty/normal/depth/material/albedo; adaptive
sampling (`tests/adaptive_smoke.cpp`); CPU/GPU parity gates; volume
(`src/core/volume.cpp`); MaterialX; the OSL source front end and its MSL
runtime tables; subdivision; modeling and viewport navigation. These are not
re-implemented — a merge slice only adds what is genuinely missing, and reuses
tetopath's existing services where the semantics match.

### Deliberate conflicts

- **MetalFX temporal denoising** was withdrawn from tetopath in
  `docs/denoise-options.md` because it conflicts with the no-history rule in
  `docs/design/37`. This merge re-lands it as an *opt-in* path behind an
  explicit flag, with the recorded contract (history reset on camera/generation
  cut, motion-vector lineage). It never becomes the default denoiser.

## Source inventory (verified 2026-12-02)

The exact landed implementation in TetoRender, by subsystem:

| Subsystem | Source symbols | Behavior tables |
|---|---|---|
| ABI / scene | `Scene.swift`: `Sphere` 48 B, `DispersionModel`, `DispersionConfig`, `RenderParams`, `Uniforms` 112 B | spectral wavelengths 610/550/460 nm; Abbe F/C/d 0.48613/0.65627/0.58756 |
| Kernel registry | `KernelRegistry.swift`: `KernelFamily` 17 cases, `KernelDescriptor`, `hashBytes64` FNV-1a, 13 CSV rows + 4 diagnostics | `docs/kernel-flow.md` 13 rows |
| Sampling | `Sampling.swift`: `SamplingConfig`, `RenderStatistics`; `CPURenderer.renderCPU` adaptive test | `docs/spp-sampling.md` 28 rows |
| Device config | `DeviceConfig.swift`: `DeviceSelection`, `DeviceConfig`, 18-byte `"AG2D"` encoding, `fingerprint` | `docs/osl-context.md` style strict decoder |
| OSL stdlib | `OSL/Stdlib.swift` (`OSLStdlib`), `OSL/FunctionRegistry.swift` (`OSLFunctionRegistry.all` 66 rows), `OSL/SelfTest.swift` (66 vectors), `Shaders/osl_stdlib.metal` (`OSLStdlib`, `oslSelfTest`) | `docs/osl-stdlib.md` 66 rows / 44 names / 7 stubs |
| OSL context | `OSL/Context.swift`: `OSLAttributeKey` 26 codes, `OSLShadingContext` 208 B, `oslGetAttribute`, `OSLContextOps` | `docs/osl-context.md` 26 keys |
| OSL texture | `OSL/Texture.swift`: `OSLTextureDesc` 32 B, 6 address modes, 22 `OSLTextureOps` wrappers | `docs/osl-texture.md` 22 rows |
| OSL procedural | `OSL/Procedural.swift`: `OSLProcedural` primitives and 62 wrappers | `docs/osl-procedural.md` 62 rows; hash `0xcbd371b687c78cb7` |
| PBR | `PBR.swift` (`PBRMaterial` 48 B, `pbrEvaluate`), `PBRIntegrator.swift`, `Shaders/pathtrace.metal` `pathtracePBR` | `--pbr-scene` |
| AOV / viewport | `AOV.swift` (`AOVChannel` 6, `AOVUniforms` 128 B), `Shaders/pathtrace.metal` `pathtraceAOV`, `ViewportDenoise.swift` (`MetalFXViewportDenoiser`) | `--aov-dir`, `--frames`, `--static-camera`, `--no-history` |
| CLI | `main.swift`: `render`, `viewport`, `info`, `kernels`, `osl --selftest`, `debug` | 2 LSB parity gate |
| Image | `Image.swift`: sRGB `encodeByte`, binary P6 `writePPM`, `maxEncodedDiff` | PPM/PNG helper |

## Gap analysis (against this repository)

_Filled from the read-only comparison of both trees; see §10 for the method._

| Feature | tetopath state (verified 2026-12-02) | Merge action |
|---|---|---|
| Cauchy dispersion | present (`include/tetopath/material.h`, `src/core/material.cpp`; caustic dispersion gates) | none |
| CPU/Metal whole-image parity | present (`gpu_parity`, ~952 checks) | keep |
| `kernels` CLI + hash dispatch | no family catalog; PSOs keyed by `ShaderKey::hash()` + `build/shader_manifest.json` | P5 optional read-only report; no second dispatch |
| Sampling CLI surface + statistics | `--adaptive`, `--adaptive-strength`, `--adaptive-min`; per-render stats line | P2 aliases + stable block (landed) |
| Device index / memory reserve | `gpu` prints name and working set; no selection or reserve | P2 landed: descriptor, CLI flags, `gpu`/`info` report, dispatch-time budget check |
| OSL stdlib 66 rows | full OSL→IR→MSL compiler + `msl_*_runtime.h`; no 66-row conformance table | P3 coverage + self-test |
| OSL context 26 keys | part of the OSL/MSL surface; no 26-row table | P3 |
| OSL texture 22 rows | `msl_texture_runtime.h` + texture smoke | P3 |
| OSL procedural 62 rows | `msl_noise_runtime.h` + noise smoke | P3 |
| PBR metallic/roughness scene | full GGX + `metal`/`roughness` + sheen/coat; glTF stores material slots only | P6 optional glTF mapping; no integrator port |
| AOV guide set + 6 channels | 11 channels; `motion` landed as a host-resolved pass, `denoise-strength` still missing | P4 partial |
| MetalFX temporal denoise + history | re-landed as an opt-in display-stage seam: `gpu_denoise_encode` + `denoise_prepare`/`denoise_resolve` + cached `MTLFXTemporalDenoisedScaler`; no CLI/`viewport` wiring yet | P4 partial (gate pending) |
| `debug` CLI | absent | P2 landed (`debug` verb, CPU oracle, deterministic) |
| PPM output | P3/P6 loader only; writers are TGA/EXR/PNG | P2 landed (`write_ppm`) |

## Phase slices and acceptance criteria

### M0 — Kernel registry and hash dispatch

1. A C++ `KernelRegistry` mirrors the 13 family rows plus the four diagnostics,
   with FNV-1a 64-bit hashes and a `ready|planned` status.
2. Host dispatch selects a pipeline by hash, not by a hard-coded name.
3. `tetopath kernels` lists family → MSL function → hash → status → note.
4. Default render output is byte-identical to before the slice.
5. Unit test pins the 17 rows, hashes and FNV-1a vectors.

### M1 — Sampling surface and statistics

1. `SamplingConfig` and `RenderStatistics` carry the named CSV fields.
2. CLI accepts `--spp`, `--adaptive`, `--noise-threshold`, `--min-samples`,
   `--max-render-time`, `--subsample 1|2|4`; `--max-render-time` is reported
   but in-loop stop stays a documented limitation.
3. CPU and Metal share the 12-bit luminance adaptive early stop.
4. A statistics block is printed after every render.
5. Adaptive output remains identical to the pre-merge adaptive gate.

### M2 — AG2 device configuration

1. `DeviceConfig` encodes to 18 bytes (`"AG2D"`, version 1, selection, LE
   index, LE reserve) with a strict decoder and an FNV-1a fingerprint.
2. `--device-index` and `--gpu-memory-reserve` work on `render` and `info`.
3. Device selection and the working-set budget are enforced before dispatch.
4. The default (no flags) path is byte-identical.
5. Unit tests pin the encoding and reject malformed descriptors.

### M3 — OSL stdlib (66 rows)

1. C++ `OslStdlib` implements the 66 rows in catalog order, with the same
   signatures and known-answer vectors.
2. MSL `oslSelfTest` writes the same 66 `float4` vectors.
3. Host parity compares CPU and GPU with tolerance 2e-3.
4. `tetopath osl --selftest` lists the rows and reports parity.
5. Unit tests pin row count, distinct names and stub count; the seven stubs
   report named refusals rather than returning a value.

_Tetopath implementation (P3a, 2026-12-02):_ delivered as a conformance table,
not a second evaluator. `include/tetopath/osl_stdlib_table.h` +
`src/osl/osl_stdlib_table.cpp` hold the 66 rows; each row compiles through the
ordinary front end to MSL or carries a named refusal. Current classification:
29 supported, 2 refused (`hypot` 3-arity, `log(normal, float)`), 35 missing.
`tests/osl_stdlib_smoke.cpp` pins all 66 statuses. The reference `OslStdlib`
vector self-test and host-parity step are deliberately not ported (they would
be the second implementation phase.md forbids); the existing per-feature gates
cover runtime evaluation.

### M4 — OSL shading context (26 keys)

1. `OslAttributeKey` defines all 26 codes in ABI order; the 208-byte
   `OslShadingContext` has the pinned field offsets.
2. `oslGetAttribute` mirrors CPU and MSL; only literal keys are accepted.
3. `OSLContextOps` implements the closed operations (backfacing,
   iscameraray, raytype "camera" only, getmatrix identity/world/object) and
   named refusals for dz and array messages.
4. A whole-image probe reaches 0 LSB at 64×64 and ≤1 LSB at 256×256.
5. Unit tests pin the 26 keys and the context stride/offsets.

_Tetopath implementation (P3b, 2026-12-02):_ delivered as the 26-row context
table in `osl_conformance.cpp`, not as an `OslAttributeKey` ABI. The existing
`getattribute` emitter answers `osl:version`, `s`/`t`, `shutter` →
`OslHit.time` and `hit:smooth-normal` → `OslHit.N`; the other 23 names are
named refusals because the 272-byte `OslHit` payload carries no camera, pixel,
instance, path-length or spectral lanes. Extending the payload is a transport
change, not a table change. `tests/osl_conformance_smoke.cpp` pins 3 supported
/ 23 refused and the refusal text.

### M5 — OSL texture/UV (22 rows)

1. `OslTextureDesc` (32 B), six address modes and two filter types.
2. All 22 wrapper rows are implemented in C++ and mirrored in MSL.
3. A whole-image probe reaches 0 LSB at 64×64 and 256×256.
4. Unit tests pin the row count and the address-mode codes.

_Tetopath implementation (P3c, 2026-12-02):_ the 22 reference wrapper names are
renderer-internal, not OSL builtins, so no `OslTextureDesc` ABI or wrapper
library was ported. The 22 rows map onto the native `texture`/`texture3d` form;
the OSL `wrap` set was completed with `mirror` and `black` (front end and
`msl_texture_runtime.h`, using `mirrored_repeat`/`clamp_to_zero`) alongside
periodic/repeat and clamp; `osl_texture_smoke` dispatches 2D/3D mirror and
black through Metal against the CPU sampler. Rows are flagged `reference_only`;
the report never claims the wrapper name compiles.

### M6 — OSL procedural/noise (62 rows)

1. The shared primitives (hashes, random, fract, value/fBm/ridged/Worley,
   palette) are implemented in C++ and MSL.
2. All 62 catalog wrappers are available in C++.
3. The 128×128 encoded probe matches hash `0xcbd371b687c78cb7`.
4. Whole-image parity is 0 LSB at 128×128 and ≤1 LSB at 256×256.
5. Unit tests pin the hash and row count.

_Tetopath implementation (P3d, 2026-12-02):_ the 62 catalog wrappers are
TetoRender effect helpers, not OSL builtins. Porting them would create the
second effect library the ground rules forbid, so each row is mapped to the
shared primitive it is built from (noise/snoise/cellnoise, atan2/sin/cos folds,
floor/fract, cosine palette) and flagged `reference_only`. The native
primitives already live in `msl_noise_runtime.h` and the existing gates; the
reference encoded hash and wrapper library are not re-created.

### M7 — PBR material path

1. `PbrMaterial` (48 B) is shared by the CPU and Metal integrators and the
   AOV kernel; `pbrEvaluate` uses Schlick/GGX with occlusion.
2. `--pbr-scene` selects the metallic/roughness scene and path.
3. CPU/Metal whole-image parity holds at the same threshold as the legacy
   path.
4. Unit tests pin the struct stride and the material rows.

### M8 — AOV guides and MetalFX temporal viewport

1. Six AOV channels (beauty, albedo, normal, depth, motion,
   denoise-strength) with the 128-byte `AOVUniforms`.
2. Guides use the un-jittered primary hit; the sky is marked "leave alone".
3. The MetalFX temporal denoiser is opt-in, keeps history across frames and
   resets on frame 0 / camera cut / `--no-history`.
4. `viewport` writes noisy and denoised frames plus guide PPMs.
5. The default path and the existing denoising gates stay byte-identical.

### M9 — `debug` CLI and image helpers

1. `tetopath debug --x X --y Y` prints per-sample radiance and RNG state.
2. PPM (binary P6) output and the stdlib PNG converter are available.
3. Unit tests pin the sRGB encode vectors and PPM header/bytes.

## Implementation log

_(one line per landed slice: what works, what is provisional, open questions)_

- **2026-12-02 — P0 landed.** TetoRender frozen (README banner + `FROZEN.md`),
  source-only snapshot with SHA-256 in
  `../_frozen/TetoRender-frozen-2026-12-02.MANIFEST.txt`. The tetopath tree
  contains no Swift, MSL text or catalog (provenance scan).
- **2026-12-02 — P1 landed.** The gate list moved to `tests/run_gates.sh` (one
  source of truth for `build.sh --test`); `tests/merge_gate.sh` adds
  `gpu_parity` and `tests/provenance_scan.sh`. `texture_smoke` was built but
  never run and is now in the default list. The first baseline run found a
  stale prebuilt `shader_report_smoke` (it still carried the old
  `library/scene&mesh` path); a full rebuild is the fix, not a code change.
- **2026-12-02 — P2 partial.** `write_ppm` (binary P6) with a
  `texture_smoke` round-trip; `--noise-threshold` and `--min-samples` are
  aliases of the existing adaptive knobs; `--max-render-time` parses and is
  reported as not enforced; a stable `stats:` line prints spp, completed
  samples, adaptive range, seconds and samples/s. Remaining P2: `--subsample`
  (semantics vs `--film-scale` still open), device index/reserve, `debug`.
- **2026-12-02 — P2 landed (device + debug).** `--device-index` and
  `--gpu-memory-reserve` parse on `render`/`demo`/`materials` and `gpu`/`info`,
  install the AG2 descriptor before pipeline init, and report it on the stats
  line only when non-default. All device creation now goes through one
  `select_device_for()`; the working-set budget is checked before the two large
  film buffers are allocated. `tetopath debug --x X --y Y` traces one CPU pixel
  and prints per-sample linear radiance plus both RNG words; it disables NRC
  and adaptive stop and leaves every other pixel black, so it is deterministic.
  `gpu` and `info` report the descriptor, recommended working set and budget.
  `--subsample` is **not** aliased to `--film-scale`: TetoRender's subsample is
  a cost-reduction render-at-W/N then nearest-upsample, while `--film-scale`
  is a quality supersample at N×W. Porting it would need a new upsample stage,
  so it stays recorded here rather than silently changing semantics.

- **2026-12-02 — build fix (not a merge slice).** The full rebuild failed on a
  FOSS-import artifact in `tests/supervisor_smoke.cpp`: two `plan_key` hex
  literals contained the word `procedural`. Replaced with distinct valid hex
  (`0x4d913401ull` / `0x4d913402ull`); the LM4 retention test only needs stable,
  distinct keys. This is unrelated to TetoRender.
- **2026-12-02 — P2 device descriptor (core, provisional).** Three untracked
  files appeared during this session (not authored by me):
  `include/tetopath/device_config.h`, `src/core/device_config.cpp` and
  `tests/device_config_smoke.cpp`. Reviewed and kept: 18-byte `"AG2D"`
  descriptor, strict decoder, FNV-1a fingerprint and a half-cap working-set
  budget; both pinned fingerprints verified independently. Added to `build.sh`
  CORE and `tests/run_gates.sh`; 45 checks pass. CLI flags and actual Metal
  device selection are **not wired**, so M2 is not landed yet.
- **2026-12-02 — P3 audit (no code).** Read-only coverage: stdlib 38/66 rows
  reachable by name (28 missing; `hypot`/`log` narrower arity), context 1/26
  (`osl:version`), texture 0/22, procedural 0/62. No `osl --selftest` verb.
  P3 starts with a conformance table and compile-status report via the
  existing `compile_osl_source()` → `emit_msl()` path; a named refusal is a
  pass. No TetoRender code or catalog was copied.
- **2026-12-02 — P4 map (no code).** `denoise-strength` has no numeric
  definition (open question); all 31 Metal bindings are occupied, so new
  guides extend the AOV stride behind a function constant; `Frame` stays 496 B.
  `aov_smoke` and `outstage_smoke` were built but never run and are now in
  `tests/run_gates.sh`.

- **2026-12-02 — P4 motion guide (first slice).** Re-authored TetoRender's
  AOV motion behavior as a host-resolved `motion` AOV: the transport
  writes the existing primary-ray depth plane, and `resolve_motion_aov`
  reconstructs the pixel-centre hit from the averaged depth and reprojects it
  through a previous camera position (translation-only). `kAovBitMotion` is kept out of `kAovBitAll`, so
  the design/60 film-slot table, the existing AOV gates and the default image
  are unchanged. CLI `--previous-camera X,Y,Z`; no `Frame`/binding change, no
  RNG draw. `denoise-strength` is still undefined (open question 6), and the
  MetalFX temporal consumer is not part of this slice.

- **2026-12-02 — P4 MetalFX seam (opt-in, display-only); gate pending.**
  Re-authored the withdrawn Appendix A seam rather than copying TetoRender: a
  cached `MTLFXTemporalDenoisedScaler` and private guide/output textures in
  `src/gpu/device.mm`, `gpu_denoiser_available()` /
  `gpu_denoise_encode()` in `include/tetopath/gpu.h`, and two native MSL
  entries (`denoise_prepare`, `denoise_resolve`) in `kernels.metal` +
  `entries.json`. `method == 0` allocates and dispatches nothing; a requested
  but unavailable method returns a stable named reason. Depth uses the
  provisional `1/(1+d)` + `depthReversed = YES` mapping (A.2); history resets
  via `reset_history`. No `viewport` verb, `--no-history`, strength mask or
  `denoise-strength` semantics yet (open question 6). Contract version 19;
  `tests/denoise_metalfx_smoke.mm` is wired into `build.sh` and
  `tests/run_gates.sh`. The full `--test` run is the remaining gate.

- **2026-12-02 — P3a implemented (stdlib conformance); gate pending.** A 66-row
  table
  (`include/tetopath/osl_stdlib_table.h`, `src/osl/osl_stdlib_table.cpp`) fixes
  the reference surface in catalog order: 44 distinct names, 7 rows the source
  renderer only stubbed. Each row carries a probe statement, and
  `run_osl_stdlib_selftest()` runs it through the existing
  `compile_osl_source()` → `emit_msl()` path, so the status is measured from the
  compiler, not from a name grep. `tetopath osl --selftest` prints the report
  and exits 0 (a named refusal is a pass). `tests/osl_stdlib_smoke.cpp` pins all
  66 statuses, the 44/7 counts, the refusal prefixes, determinism and the report
  contract (470 checks); `tests/cli_smoke.sh` covers the verb and its two
  invalid forms. The smoke was built and run standalone against the same
  sources; the full `sh build.sh --test` has not been re-run since the change. Classification today: **29 supported, 2 refused, 35 missing**.
  Refused (signature gaps, not unknown names): `hypot` 3-arity, `log(normal,
  float)`. Missing: `aastep`, `backfacing`, `blackbody`, `determinant`, `erf`,
  `erfc`, `faceforward`, `fresnel`, `getmatrix`, `hash`, `iscameraray`,
  `isfinite`, `isinf`, `isnan`, `linearstep`, `luminance`, `name`, `rampup`,
  `reflect`, `rotate`, `select` (5 overloads), `smooth_linearstep`, `step` (5),
  `transformc`, `transformu`, `transpose`, `wavelength_color`. This is a
  coverage report, not parity; P3b–P3d (context/texture/procedural) are
  unstarted.

- **2026-12-02 — P6 implemented (glTF metallic/roughness mapping); gate
  pending.** `include/tetopath/gltf.h` gains `GltfPbrMaterial` and the extended
  `load_gltf(path, meshes, materials, err)`; the parse reads
  `materials[].pbrMetallicRoughness` with glTF defaults (white, metallic 1,
  roughness 1, OPAQUE, cutoff 0.5), resolves a base-colour texture URI against
  the glTF directory, and fills `Mesh::material_names`/`tri_material` so the
  existing per-face name → scene slot resolution can bind an authored `Material`.
  `src/core/gltf_material.cpp` maps the record onto the shared integrator:
  `model = kMaterialSpecular`, `specular = 0.04`, albedo, metalness, roughness,
  sRGB UV base-colour image, constant alpha test. Named refusals: BLEND,
  MASK + texture, `data:` images, unknown `alphaMode`. `tests/gltf_pbr_smoke.cpp`
  pins intake, defaults, name binding, mapping and refusals (57 checks) and is in
  `tests/run_gates.sh`. `src/core/gltf_material.cpp` is in `CORE`; the test
  target links `gltf.cpp` + `gltf_material.cpp` + `mesh.cpp` + `json.cpp`.
  Verified by building/running the smoke standalone; the full gate is pending.
  Not ported: `PBRMaterial`, `pbrEvaluate`, `PBRIntegrator`, `pathtracePBR`, the
  `--pbr-scene` preset. Auto-creating scene `Material` items from glTF stays out
  (no glTF scene importer); the mapping is a library seam.

- **2026-12-02 — P3b–P3d implemented (context/texture/procedural conformance);
  gate pending.** `include/tetopath/osl_conformance.h` +
  `src/osl/osl_conformance.cpp` add the 26-key context, 22-row texture and
  62-row procedural tables, sharing the P3a probe runner
  (`src/osl/osl_probe_runner.h`). `tetopath osl --selftest` prints all four;
  `--selftest=stdlib|context|texture|procedural` prints one. P3b: the emitter
  answers `osl:version`, `shutter` → `OslHit.time` and `hit:smooth-normal` →
  `OslHit.N`, and refuses the other `camera:*`, `hit:*`, `shutter_*`, `pixel:*`
  and `color:` names by name (3 supported, 23 refused). P3c: the OSL `wrap`
  set gains `mirror` and `black` in the front end and
  `msl_texture_runtime.h` (periodic/clamp/mirror/black via
  `mirrored_repeat`/`clamp_to_zero`); `osl_texture_smoke` adds 2D/3D mirror
  and black Metal dispatch cases against the CPU sampler, and all 22 rows map
  to a supported native sampler. P3d: all 62 reference effect wrappers map to a supported shared
  primitive (noise/snoise/cellnoise, trig folds, floor/fract, cosine palette)
  and are flagged `reference_only` — they are a Swift effect library, not an
  OSL surface, so the wrapper names are not ported (second implementation).
  `tests/osl_conformance_smoke.cpp` pins 26/22/62 rows, every status, the
  reference-only flags and the report contract (686 checks);
  `tests/cli_smoke.sh` covers the area forms. `osl_stdlib_smoke` remains
  29/2/35. Full gate still pending.

## 10 — Method

The inventory in §2 was produced by a read-only exploration of
`TetoRender/Sources`, `TetoRender/Tests` and `TetoRender/docs` only. The gap
column in §3 is produced by a read-only exploration of this repository. No
research or reverse-engineering folder was opened, and no vendor code, kernel,
header or asset was copied. Every ported behavior is re-authored from the
description and re-gated here.
