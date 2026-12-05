# phase.md — making tetopath the one renderer

**Status:** in progress 2026-12-02. **P0 landed, P1 landed, P2 landed except
`--subsample` (declined as a non-alias of `--film-scale`), P3a–P3d implemented,
P6 implemented (gates pending).**
**Scope:** absorb the landed behavior of `TetoRender` into `tetopath`, freeze
TetoRender, and make `sh build.sh --test` the only authority for "landed".

This page owns the **order**. The per-slice inventory, source table and
row-level acceptance criteria live in
[`docs/design/90-tetorender-merge.md`](docs/design/90-tetorender-merge.md)
(referred to below as **90**). Where the two disagree on sequencing, this page
wins; where they disagree on a row-level contract, 90 wins. Update both in the
same commit.

---

## 1. Can they be merged?

**Yes — but this is an absorption, not a code merge.** The two trees are not
peers:

| | tetopath | TetoRender |
|---|---|---|
| Language | C++20, ObjC++ shell, MSL | Swift 6, MSL |
| Size | ~93k lines under `src/` + `include/`; 564 tracked files | ~7k lines under `Sources/` + `Tests/`; 33 Swift/Metal files |
| Shape | standalone app + CLI + core library | CLI scaffold + CPU oracle + parity harness |
| Tests | 67 C++ test programs + shell gates; ~952-check GPU parity | 51 XCTest cases + `scripts/verify.sh` |
| Git | repository (one import commit) | not a git repository |
| License | GPL-3.0-only | none |

The asymmetry is the point. TetoRender's own README calls it a scaffold, and
most of what it landed (dispersion, adaptive sampling, CPU/Metal parity, AOVs,
PBR, OSL math) already exists in tetopath, usually deeper. What is genuinely
worth taking is:

1. a handful of missing CLI/device surfaces (`debug`, PPM, sampling aliases,
   device index/reserve);
2. the OSL conformance surface (66 stdlib + 26 context + 22 texture + 62
   procedural rows) as **tests for tetopath's existing OSL compiler**, not a
   second runtime;
3. the AOV guide set and the opt-in MetalFX temporal viewport;
4. the "one gate command" discipline.

Merging the code would mean adding a Swift↔C++ boundary for ~7k lines of
harness, while keeping two copies of the same rendering math. That is the wrong
trade. Porting behavior keeps one implementation and one gate.

---

## 2. Ground rules

These are not negotiable during this work.

1. **No Swift, no verbatim MSL, no ABI table, no catalog is copied.** Every
   port is re-authored in tetopath's vocabulary with its own test.
2. **tetopath's clean-room rule is stricter than TetoRender's.** TetoRender's
   `docs/CLEAN_ROOM.md` permits deriving from the examination workspace and
   carries `catalogs/*.csv` in-tree. tetopath's `docs/README.md` says vendor
   config text and observation evidence live in a **separate, non-distributed
   archive**. The catalogs therefore do **not** travel into this repo. Port the
   behavior, cite the row ID, keep the CSV out.
3. **One OSL implementation.** tetopath compiles OSL source to IR and MSL. Do
   not add TetoRender's `OSLFunctionRegistry`/`OSLStdlib` as a second evaluator.
   Use the rows as a coverage checklist and a self-test.
4. **One dispatch path.** tetopath already keys PSOs by `ShaderKey::hash()`
   against `build/shader_manifest.json`. Do not add a second hash dispatcher.
5. **Display-only denoise stays display-only.** MetalFX is opt-in, never the
   default, and never touches raw film/AOV/file output. `docs/design/37`'s
   no-history rule remains the default path.
6. **Defaults do not move silently.** A slice that changes a default image
   resets `tests/golden_software.json` in the same commit with a recorded
   reason; otherwise it is not landed.
7. **A slice is landed only when `sh build.sh --test` passes.** For transport
   changes, `tests/merge_gate.sh` (default gates + `gpu_parity` + provenance
   scan) must pass too (see P1).

---

## 3. What is actually missing (verified 2026-12-02)

| Area | TetoRender | tetopath today | Decision |
|---|---|---|---|
| Kernel-family registry | 17 enum cases, 13 catalog rows, FNV-1a hash dispatch, `kernels` verb | PSO registry keyed by `ShaderKey::hash()`; `entries.json` + `build/shader_manifest.json`; no family catalog | **P5, optional report only.** No second dispatch. |
| Sampling CLI + statistics | `--spp`, `--adaptive`, `--noise-threshold`, `--min-samples`, `--max-render-time`, `--subsample`; statistics block | `--spp`, `--adaptive`, `--adaptive-strength`, `--adaptive-min`; stats line from the supervisor | **P2.** Add aliases and a stable block; keep old flags. |
| Device configuration (AG2) | `DeviceConfig`, 18-byte `"AG2D"`, fingerprint, index + memory reserve | `gpu` prints device name and working set; no index/reserve | **P2.** Port host-only; no uniform change. |
| OSL stdlib | 66 rows, C++ + MSL self-test | OSL frontend → IR → MSL emitter, `msl_*_runtime.h`, corpus/compat/differential/closure gates | **P3.** Coverage + self-test, not a new stdlib. |
| OSL shading context | 26 keys, 208-byte context, `oslGetAttribute` | Part of the OSL/MSL surface; no 26-row conformance table | **P3.** Conformance shaders + parity. |
| OSL texture/UV | 22 rows, 6 address modes | `msl_texture_runtime.h` + texture smoke | **P3.** Conformance, fill gaps. |
| OSL procedural/noise | 62 rows, known-answer hash | `msl_noise_runtime.h` + noise smoke | **P3.** Conformance, fill gaps. |
| PBR metallic/roughness | `PBRMaterial` + `pbrEvaluate` + `pathtracePBR` | Full GGX microfacet, `color`/`roughness`/`metal`/`specular`, sheen, coat, textures; glTF importer reads material slots but not metallic/roughness | **P6, optional.** Map glTF `pbrMetallicRoughness`; do not port the integrator. |
| AOV guides | beauty, albedo, normal, depth, motion, denoise-strength | beauty, normal, depth, material, albedo, noise, volumeDepth, density, temperature, flame, **motion**; no denoise-strength | **P4 (partial).** Motion landed as a host-resolved pass; `denoise-strength` is still undefined (open question 6). |
| MetalFX temporal viewport | history reuse, `--frames`, `--no-history` | seam implemented (`gpu_denoise_encode`, two bridge entries), opt-in/display-only; no CLI/`viewport` verb yet | **P4 (partial).** Encoder + device resources + smoke gate landed; reset rules are parameters, not CLI. |
| `debug` CLI | per-sample radiance + RNG for one pixel | absent | **P2.** Port; useful for parity work. |
| PPM output | binary P6 writer | P3/P6 **loader** exists; writers are TGA/EXR/PNG | **P2.** Add a writer. |
| `info` | device + backend info | `gpu` verb | **P2.** Extend/alias. |

Everything else in TetoRender is either already present in tetopath
(dispersion, adaptive sampling, CPU/GPU parity, volumes, subdivision,
MaterialX, post stack) or planned-only there and therefore not portable.

---

## 4. Phases

Effort is for one focused engineer: **S** ≈ ½–1 day, **M** ≈ 2–5 days,
**L** ≈ 1–2 weeks. Treat P3 as the long pole.

### P0 — Freeze the source (S)

**Goal:** TetoRender stops moving before anything is ported.

1. Snapshot the tree outside the tetopath checkout (tar + `sha256`), and record
   the file count and digest in 90 §Source inventory.
2. If history matters, `git init` in TetoRender and make one commit
   `frozen reference; superseded by tetopath`. Do **not** add it as a
   submodule and do **not** merge its history into tetopath.
3. Make it read-only (`chmod -R a-w`) or move it to a cold archive folder.
4. Add a banner to its README: superseded by tetopath, date, tetopath commit.

**Acceptance:** no writes after the freeze date; digest recorded; the tetopath
tree contains none of its files.

**Progress:** landed 2026-12-02. Snapshot and digest are in
`../_frozen/TetoRender-frozen-2026-12-02.MANIFEST.txt`.

### P1 — Make one gate authoritative (S–M)

**Goal:** "landed" has exactly one meaning.

1. Confirm `sh build.sh --test` is the only status authority and say so in 90.
2. Decide `gpu_parity`'s place. It is currently **built but not run** by
   `build.sh --test`; either add it (or a `--test-gpu` tier) or record why it
   is manual. Transport slices must not land without it.
3. Add a merge gate (`tests/merge_gate.sh` or `build.sh --test-merge`) that
   runs `--test`, `gpu_parity`, `golden_smoke` and the P3 conformance probes.
4. Add a provenance scan: no `*.swift`, no `catalogs/`, no `examine/` paths, no
   vendor text under the tree. Fail the gate on a hit.

**Acceptance:** clean checkout, `sh build.sh && sh build.sh --test` green;
`gpu_parity` in the gate or documented; provenance scan green.

**Progress:** landed 2026-12-02. `tests/run_gates.sh` is the default list;
`tests/merge_gate.sh` adds `gpu_parity` and `tests/provenance_scan.sh`.
`texture_smoke` was built but never run and is now in the default list.

### P2 — CLI, sampling and device surface (M) — maps to 90 M1, M2, M9

**Goal:** close the cheap gaps without touching transport.

1. Sampling: accept `--noise-threshold`, `--min-samples`, `--max-render-time`,
   `--subsample 1|2|4` as aliases of the existing adaptive knobs. Keep
   `--adaptive-strength`/`--adaptive-min` working. `--max-render-time` is
   reported; an in-loop stop is a documented limitation (90 M1).
2. Print a stable statistics block after every render: spp, adaptive range,
   elapsed, samples/s, hash. Do not change the image.
3. Device: `--device-index` and `--gpu-memory-reserve` on `render`/`demo`/
   `materials` and `gpu`; encode the 18-byte descriptor with a strict decoder
   and FNV-1a fingerprint (90 M2). Enforce selection/budget before dispatch.
4. `debug --x X --y Y`: per-sample radiance and RNG state for one pixel.
5. PPM writer (binary P6) and a PPM round-trip test.
6. Extend `gpu`/add `info` for the device fields.

**Acceptance:** default render is byte-identical (`golden_smoke` unchanged);
invalid flags exit 2 with one `error:` line; `debug` is deterministic across
runs; device descriptor tests pin the bytes and reject malformed input.

**Progress:** landed 2026-12-02, except `--subsample`. Landed: `write_ppm` +
`texture_smoke` round-trip; `--noise-threshold`/`--min-samples` aliases;
`--max-render-time` parsed and reported as not enforced; stable `stats:` line;
AG2 host descriptor (`device_config.{h,cpp}` + 45-check smoke);
`--device-index`/`--gpu-memory-reserve` on `render`/`demo`/`materials` and
`gpu`/`info`; one `select_device_for()` used by every device-creating entry
point; a dispatch-time working-set budget check; and the `debug` verb
(per-sample radiance + RNG, deterministic, CPU oracle). `gpu`/`info` now print
the descriptor, recommended working set and budget. Three untracked device
config files appeared during this session from outside this work; they were
reviewed and kept, not discarded.

**`--subsample` decision:** not ported as an alias. TetoRender renders at
`W/N × H/N` and nearest-upsamples (a cost reduction); tetopath's `--film-scale`
renders at `N×W` and box-downsamples (a quality supersample). Treating them as
the same flag would silently invert the meaning, so the behavior stays
unimplemented and documented instead.

### P3 — OSL conformance surface (L) — maps to 90 M3–M6

**Goal:** prove tetopath's OSL compiler covers the surface TetoRender
implemented, and fill real gaps.

This is the substance of the merge and the biggest risk. The key decision:
**tetopath compiles OSL; it does not interpret it.** Do not port
`OSLFunctionRegistry`, `OSLStdlib` or the 66-vector self-test as a second
evaluator.

1. Build a coverage table with one row per TetoRender row: name, arity,
   tetopath frontend status, MSL emitter status, test shader. Record
   `supported | refused | missing`.
2. Add `tetopath osl --selftest` that compiles every row through the existing
   `compile_osl_source()` → `emit_msl()` path and prints the coverage report.
   It does not evaluate the shader and does not create a device; a refusal must
   be named, not a silent wrong value.
3. Fill gaps in the existing frontend/emitter/runtime headers. Prefer extending
   `msl_noise_runtime.h`, `msl_texture_runtime.h`, `msl_matrix_runtime.h`,
   `msl_spline_runtime.h` and `msl_color_runtime.h` over adding new files.
4. Gates: float self-tests at 2e-3; whole-image probes 0 LSB at 64×64 and
   ≤1 LSB at 256×256; the 128×128 procedural hash pinned.
5. Provenance: rows that can be sourced from the public OSL specification go
   in-tree with that citation. Rows that exist only in the examination archive
   stay out-of-tree and are referenced by ID.

Land one sub-slice at a time: **P3a stdlib (66) → P3b context (26) → P3c
texture (22) → P3d procedural (62)**. Each gets its own commit and gate run.

**Progress:** P3a implemented 2026-12-02; the full `sh build.sh --test` run that
makes it `landed` is still pending. `include/tetopath/osl_stdlib_table.h` +
`src/osl/osl_stdlib_table.cpp` carry the 66 reference rows in catalog order
(44 distinct names, 7 reference stubs). Each row owns a probe statement that
the selftest runs through the existing `compile_osl_source()` → `emit_msl()`
path; no second evaluator, no catalog file, no device. `tetopath osl --selftest`
prints the report (and exits 0, because a named refusal is a pass);
`tests/osl_stdlib_smoke.cpp` pins all 66 statuses plus the report contract, and
`tests/cli_smoke.sh` covers the verb. Current classification: **29 supported,
2 refused, 35 missing.** The refusals are signature gaps (`hypot` 3-arity,
`log(normal, float)`), not unknown names. The missing set is the candidate list
for P3b–P3d gap filling; it is not claimed as parity.

**P3b–P3d implemented 2026-12-02; gate pending.** `include/tetopath/
osl_conformance.h` + `src/osl/osl_conformance.cpp` add the three remaining
coverage tables and share the P3a probe runner (`src/osl/osl_probe_runner.h`,
which `osl_stdlib_table.cpp` now also uses). `tetopath osl --selftest` prints
all four tables; `--selftest=stdlib|context|texture|procedural` prints one.

- **P3b context (26 keys): 3 supported, 23 named refusals.** The emitter now
  answers `osl:version`, `shutter` (→ `OslHit.time`) and `hit:smooth-normal`
  (→ `OslHit.N`). The remaining `camera:*`, `hit:*`, `shutter_*`, `pixel:*`
  and `color:wavelengths` names are refused by name instead of falling through
  to OSL's "absent attribute" zero. Camera/pixel/object/spectral lanes need
  transport fields; that list is the gap, not a silent value.
- **P3c texture (22 rows): 22/22 map to a supported native sampler.** The OSL
  `wrap` set now accepts `mirror` and `black` alongside periodic/repeat and
  clamp, in both the front end (`lower.cpp`) and `msl_texture_runtime.h`
  (four modes; `address::mirrored_repeat` and `address::clamp_to_zero`). The
  reference renderer's internal `border`/`once` are texture-registry modes,
  not OSL tokens, so they stay out. The rows are flagged `reference_only`: the
  probe exercises the native `texture`/`texture3d` operation, not the
  reference wrapper name.
- **P3d procedural (62 rows): 62/62 map to a supported shared primitive.**
  Rows group onto noise/snoise/cellnoise, the atan2/sin/cos folds, floor/fract
  and the cosine palette, and are flagged `reference_only`. The reference's
  effect wrappers (`candleFlame`, `portal`, `sunSurface`, …) are a Swift effect
  library, not an OSL surface; porting them would be the second implementation
  the ground rules forbid. They are recorded as a primitive-coverage map and
  remain out of scope as OSL names.

`tests/osl_conformance_smoke.cpp` pins the 26/22/62 row sets, every status, the
reference-only flags and the report contract (686 checks);
`tests/cli_smoke.sh` covers the area forms. `osl_stdlib_smoke` still reports the
unchanged P3a line (29 supported, 2 refused, 35 missing). The full
`sh build.sh --test` run is the only thing between these slices and `landed`.

**Acceptance:** `osl --selftest` reports every row as supported or explicitly
refused; no silent fallbacks; every supported row lowers to IR and emits MSL;
no new second runtime. Runtime evaluation/parity for the supported rows stays
with the per-feature gates that already exist (this conformance table is not a
second evaluator).

### P4 — AOV guides and opt-in temporal denoise (M) — maps to 90 M8

**Goal:** add the visible viewport capability without moving the default.

1. Add `motion` and `denoise-strength` AOV channels (6-channel guide set).
   Guides use the un-jittered primary hit; sky is marked "leave alone".
2. Re-land the MetalFX temporal viewport as **opt-in and display-only**, with
   history reset on frame 0, camera cut, and `--no-history`. It never becomes
   the default denoiser and never changes file output.
3. `viewport` writes noisy and denoised frames plus guide PPMs.
4. Keep `docs/design/37`'s no-history path byte-identical; add a gate that the
   default path is unchanged.

**Acceptance:** default path and existing denoise gates byte-identical; the
opt-in path has a recorded history/lineage contract; `--no-history` equals a
fresh filter each frame.

Implementation notes from the P4 change map (2026-12-02):

- `denoise-strength` has **no numeric definition** in this plan or in 90.
  Define it before coding (open question below); do not invent it in a shader.
- All 31 Metal direct bindings are occupied. Add guide data by extending the
  stride of AOV binding 10/11 behind a new function constant, not by adding a
  32nd binding. Keep `Frame` at 496 B.
- Guides must come from an un-jittered primary hit with no RNG draws, so the
  default image stays bit-identical; sky needs an explicit "leave alone"
  sentinel.
- There is no `viewport` verb, `--no-history` or `--static-camera` yet.
  `FrameClock` already exists in the supervisor/live path and is the right
  frame-0/reset source; `src/core/viewport.cpp` is navigation only.
- `aov_smoke` and `outstage_smoke` were built but never run; they are now in
  `tests/run_gates.sh`.

**Progress (2026-12-02): motion guide landed.** `motion` is a host-resolved
AOV (`kAovMotion`, `kAovBitMotion`) that reconstructs the pixel-centre hit from
the averaged primary-ray depth plane and reprojects it against
`--previous-camera X,Y,Z` (translation-only, the TetoRender AOV motion
contract). It consumes no RNG, adds no `Frame` field and no binding, and is
exactly zero without a previous camera, so `kAovBitAll` and every existing
image/gate stay unchanged.
`denoise-strength` remains undefined (open question 6) and the MetalFX temporal
consumer was still out.

**Progress (2026-12-02): MetalFX seam implemented, gate pending.** The
opt-in display-stage seam from `docs/denoise-options.md` Appendix A now exists:
`gpu_denoiser_available()` and `gpu_denoise_encode()` in
`include/tetopath/gpu.h`, a cached `MTLFXTemporalDenoisedScaler` plus private
RGBA16F/R32F/RG16F textures in `src/gpu/device.mm`, and two native MSL entries
(`denoise_prepare` film+guides → textures, `denoise_resolve` texture → packed
float3). It is opt-in (`method == 0` allocates and dispatches nothing), keeps
history between calls, and resets through `reset_history`. Depth is the
provisional `1/(1+d)` mapping with `depthReversed = YES`; there is still no
`viewport` verb, `--no-history`, or strength mask, and `denoise-strength`
remains undefined rather than invented. `tests/denoise_metalfx_smoke.mm` covers
availability, named refusals, completion, finiteness, reset-twice determinism,
same extent and a measured speckle-variance drop; the full `--test` run is the
only thing between this slice and `landed`.

### P5 — Kernel catalog report (S, optional) — maps to 90 M0

Only if the family list is useful as a roadmap. Implement a **read-only**
`kernels` verb over `build/shader_manifest.json` + `entries.json`, listing
entry point → hash → feature variant → status. Do not add a 17-case enum that
implies unimplemented families, and do not change dispatch. If the 13-row
catalog is kept, every row must be labelled `implemented | planned` and checked
against the manifest.

**Acceptance:** the report cannot disagree with the manifest; default render
unchanged.

### P6 — Material path (S, optional) — maps to 90 M7

tetopath's material is already richer than TetoRender's. Port only the glTF
`pbrMetallicRoughness` → `PlanMaterial` mapping if glTF material import is
wanted. Do not port `PBRMaterial`, `pbrEvaluate`, `PBRIntegrator` or
`pathtracePBR`.

**Acceptance:** a glTF fixture with base colour/metallic/roughness maps to the
expected `PlanMaterial`; the existing material and parity gates are unchanged.

**Progress (2026-12-02): implemented, gate pending.** `GltfPbrMaterial` and the
extended `load_gltf(path, meshes, materials, err)` read
`materials[].pbrMetallicRoughness` with the glTF 2.0 defaults (white, metallic
1, roughness 1, OPAQUE, cutoff 0.5) and resolve a base-colour texture path
against the glTF directory. Meshes now carry `material_names` +
`tri_material`, so the existing per-face name → scene material slot resolution
binds a glTF material to an authored scene `Material` by name; the geometry-only
overload keeps that naming and discards the values. `plan_material_from_gltf_pbr`
(`src/core/gltf_material.cpp`) maps the record onto the shared integrator's
fields: `model = kMaterialSpecular`, `specular = 0.04`, albedo, `metalness`,
`roughness`, an sRGB UV base-colour image and the constant alpha test. Named
refusals: `alphaMode BLEND`, `MASK` + base-colour texture (per-texel alpha is
not carried), `data:` URI images, unknown `alphaMode`. `doubleSided` is
recorded but has no `PlanMaterial` field, so it is not invented. No
`PBRMaterial`/`pbrEvaluate`/`PBRIntegrator`/`pathtracePBR` was ported.
`tests/gltf_pbr_smoke.cpp` (57 checks) covers intake, defaults, name binding,
the mapping, clamping and every refusal; it is in `tests/run_gates.sh`. Out of
this slice: auto-creating scene `Material` items from a glTF (there is no glTF
scene importer in-tree), so the values are a library seam for an importer and
for the existing name binding, not a silent default change.

### P7 — Retire TetoRender (S)

1. Point TetoRender's README at tetopath and the freeze commit.
2. Add `phase.md` and 90 to `docs/README.md`; mark 90's status.
3. Run the full gate on a clean checkout and record the result in 90's
   implementation log.
4. Tag the absorption point if the repo uses tags. Keep the frozen snapshot for
   one release, then decide whether to delete it.

**Acceptance:** one build front end, one gate, one renderer; TetoRender is
frozen and points here.

---

## 5. Order and dependencies

```
P0 ──> P1 ──> P2 ──> P3 ──> P4 ──> P7
                    └──> P5 (optional)
                    └──> P6 (optional)
```

P2 and P3 can run in parallel if there are two people; otherwise serial. P4
depends on P2's AOV/CLI plumbing. P5/P6 are independent and can be dropped
without blocking P7.

**Stop rules**

- A slice that needs vendor text to proceed: stop, record the question in 90,
  do not import it.
- A slice that changes a default image without a deliberate golden reset:
  not landed.
- A slice that adds a second implementation of something tetopath already has:
  not landed.

---

## 6. Definition of done

- [ ] `sh build.sh && sh build.sh --test` green on a clean checkout.
- [ ] `gpu_parity` is in the gate or explicitly documented as manual.
- [ ] Every landed TetoRender feature is either covered by a tetopath gate or
      recorded in 90's out-of-scope section as declined, with the reason.
- [ ] No Swift source, MSL text, ABI table or catalog file exists in tetopath.
- [ ] One OSL implementation, one dispatch path, one default denoiser.
- [ ] `docs/README.md` indexes `phase.md` and 90; 90's implementation log is current.
- [ ] TetoRender is frozen and its README points at tetopath.

---

## 7. Risks

| Risk | Why it matters | Mitigation |
|---|---|---|
| Clean-room contamination | TetoRender carries CSVs derived from the examination workspace; tetopath's rule is stricter | Keep catalogs out; port behavior; cite row IDs; provenance scan in P1 |
| Scope creep to 290-row OSL parity | TetoRender's own roadmap leaves OSL5–6 planned | Conformance coverage, not parity; explicit refusals are a pass |
| Golden drift | Sampling/adaptive changes can alter images | New flags default off; `golden_smoke` byte-identical unless deliberately reset |
| MetalFX conflicts with `design/37` | It needs history; v1 is no-history | Opt-in, display-only, reset on frame 0/cut/`--no-history`; default gate unchanged |
| Two plans diverge | 90 and `phase.md` could disagree | `phase.md` owns order, 90 owns detail; update both in one commit |
| `gpu_parity` not in `--test` | Transport changes could land unverified | Decide in P1: add it or document the manual tier |
| TetoRender is not a git repo | No history to merge, easy to lose the frozen state | Snapshot + digest in P0 before any port |

---

## 8. What not to port (explicit)

- Swift source, `Package.swift`, XCTest files, `.metal` text, `Shaders.swift`.
- `Scene.swift` ABI structs (`Sphere` 48 B, `Uniforms` 112 B) and the
  `"AG2D"` byte layout as *code*; the descriptor behavior is fine, the bytes
  are re-authored.
- `PBR.swift`, `PBRIntegrator.swift`, `pathtracePBR` (tetopath's material path
  is already richer).
- `OSL/Stdlib.swift`, `OSL/FunctionRegistry.swift`, `OSL/SelfTest.swift`,
  `osl_stdlib.metal` (use the rows as a checklist; do not add a second
  evaluator).
- `catalogs/*.csv` and any `examine/` path.
- MetalFX as a default or file-output stage.
- The 13-family kernel enum as a dispatch mechanism.

---

## 9. Open questions

1. Does the frozen TetoRender snapshot stay on this machine, or move to the
   private evidence archive? If tetopath is published, the catalogs must not be
   in it either way.
2. Is the 13-family `kernels` report wanted at all (P5), or is it noise?
3. ~~Is glTF metallic/roughness import in scope (P6), or a separate feature?~~
   Decided 2026-12-02: the **value mapping** is P6 and implemented. Auto-creating
   scene `Material` items from a glTF (the step that would change a render with
   no authored material) is separate work — it needs a glTF scene importer — so
   P6 adds the seam and the name binding, not a silent default.
4. MetalFX needs macOS 26+; is opt-in enough, or should the temporal path stay
   out entirely?
5. Should `phase.md` stay at the repo root, or move to
   `docs/design/91-tetorender-absorption.md` and keep the root for the
   existing `PROJECT.md`?
6. What is `denoise-strength` numerically? Neither this plan nor 90 defines
   it. Until that is answered, P4 should land motion vectors and the reset
   contract only, and leave `denoise-strength` unimplemented rather than
   invent a value in the shader.
7. P3 is larger than the plan assumed (29/66 stdlib, 3/26 context, 0/22
   texture and 0/62 procedural by *reference name*; 22/22 texture and 62/62
   procedural rows map to supported native operations/primitives). The tables
   take the honest-coverage route (a): every row is supported or named, and
   the `reference_only` flag keeps a mapped primitive from being read as a
   ported wrapper. Choosing a small set of reference wrapper *names* to expose
   as OSL builtins is still open (b); adding all 290 rows is not the goal.
