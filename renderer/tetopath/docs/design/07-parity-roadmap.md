# 07 — Parity roadmap

**Status:** living design note, Phase 4b/4c plus the Phase 3 image-texture and
Phase B1/B2 material addenda (2026-10-27).
**Sources:** `../architecture/05-render-core.md` (CPU-reference method),
`03-kernelplan.md` (GPU contract), `06-aov-pass-plan.md` (AOV contract),
`13-image-textures.md` (image/UV/transform contract),
`the external observation archive (01-kernel-archive.md)` and `the external observation archive (03-kernel-contract.md)`
(launch/mode structure); our own test suites under `tests/`.

This page is the plan for *how we prove* that the Metal transport, the CPU
reference, and the host output path agree. It is not a second kernel spec;
the buffer contract stays in `03-kernelplan.md`.

## 1. Why parity is the gate

tetopath has two implementations of one transport: the scalar CPU loop in
`src/core/render.cpp` and the MSL kernel in `src/gpu/kernels.metal`. The CPU
loop is the oracle. A GPU feature is not "done" when it renders; it is done
when it matches the oracle under a stated tolerance and the test fails when
the feature is silently dropped.

The rule follows from the observation that a kernel mode is a distinct launch
program, not a scalar knob (`the external observation archive (03-kernel-contract.md)` §1). A new
mode, a new pass, or a new buffer changes the contract; each change therefore
needs its own gate rather than inheriting confidence from the beauty image.

## 2. What parity means

Same seeds and same transport order:

- xoroshiro128+ stream seeded from pixel, sample index, and a fixed constant;
- the same camera ray, the same closest hit, the same material evaluation;
- the same bounce order and the same sun/sky sampling decisions.

Differences are therefore float-vs-double rounding and silhouette flips at
geometry edges. A difference in *which* branch was taken is a bug, not noise.
Categorical outputs (material ID) have no tolerance away from mixed edges.

The gates use three statistics:

| Statistic | Meaning | Gate |
|---|---|---|
| mean absolute channel difference | overall drift | scene-specific limit |
| fraction of channels over `0.15` | silhouette/edge flips | `< 2%` |
| non-finite count | NaN/Inf leaks | exactly `0` |

Material ID uses exact equality per pixel, with a mismatch-fraction budget for
mixed edges.

## 3. Current gates (verified 2026-10-29)

`tests/gpu_parity.cpp` — **882 checks**, run on the Metal device:

| Case | Scene | Mean limit |
|---|---|---:|
| `demo` | analytic sphere + GGX floor + sun/sky | `0.006` |
| `cube` | glTF cube → flat tri buffer → flattened BVH | `0.008` |
| `textured-cube` | UV albedo + Object checker roughness | `0.012` |
| `textured-cube-srgb` | same image with sRGB decode | `0.015` |
| `textured-cube-transformed` | baked placement + inverse object space | `0.015` |
| `ov4b` manual-vs-hardware | CPU bilinear oracle vs `MTLTexture` sampling | `0.002` mean / `0.15` max |
| `teapot-obj` | OBJ intake → 35,634 tris → same flattened BVH | `0.008` |
| `cube-smooth` | B2a interpolated shading normals | `0.01` |
| `oren-nayar` | B2a OrenNayar vs Lambert | `0.01` |
| `sheen` | B2b grazing sheen lobe | `0.01` |
| `coat` | B2b dielectric coat lobe | `0.01` |
| `coat-darkening` | B2b coat with full base attenuation | `0.01` |
| `detail-maps` | B3 base + coat bump/normal maps | `0.01` |
| `detail-maps-base-only` | B3 base maps without coat maps | `0.01` |
| `glass` | B1a Fresnel/Snell/Beer transmission | `0.02` |
| `glass-fakeshadows` | B1a binary shadow pass-through | `0.02` |
| `glass-dispersion` | B1b Abbe-mode wavelength bands | `0.02` |
| `materials` | linked Metal sphere + checker Diffuse floor | `0.01` |
| `scalar-textures` | checker roughness + noise F0 vs inline | `0.01` |
| `kernel-knobs` | one-bounce depth + tight GI clamp | `0.006` |
| `shadow-sphere` | sunlit floor vs sphere occluder | `0.01` |
| `shadow-mesh` | sunlit floor vs mesh occluder | `0.01` |
| `adaptive-demo` | demo at 32 spp, gate `strength=0.2`, `min=4` | `0.01` |
| `adaptive-mesh` | cube/BVH at 32 spp, gate `strength=0.2`, `min=4` | `0.01` |

Additional structural checks in the same suite:

- the GPU image is non-empty and contains lit pixels (guards a no-op kernel);
- progressive dispatch calls back once per sample and matches one-shot;
- AOV parity on `demo`, `cube`, `teapot-obj`, and `materials`: normal
  `< 0.01`, depth `< 0.03`, albedo `< 0.01`, material mismatch `< 3%`;
- progressive AOV buffers match one-shot within `1e-5`, and material IDs are
  exactly equal;
- shadowed floor points are darker than the control on both backends;
- scalar textures actually change both backends (guards a dropped texture
  table);
- B1a/B1b `fakeShadows` and dispersion each change both backends;
- B2a `smoothShading` and `OrenNayar` each change both backends;
- B2b sheen, coat, and coat darkening each change both backends and
  darkening lowers the base contribution;
- adaptive sampling on both the analytic demo and the mesh/BVH cube: the CPU
  and GPU **sample-count maps are exactly equal**; counts stay in `[min, spp]`,
  some pixels stop early, progressive counts and beauty match one-shot, and
  adaptive AOV resolve matches (normal `< 0.01`, depth `< 0.03`, albedo
  `< 0.01`, material mismatch `< 3%`);
- OV1 `traversal[cube]`: the hardware BVH traversal shader and the CPU
  reference agree within the cube gate (`0` big pixels, no non-finites);
- OV1 `as-lifecycle[cube]`: the acceleration structure is built once, reports
  its primitive count, and is reused across dispatches without a rebuild.

`tests/aov_smoke.cpp` — **100 checks**, CPU-only plus the CLI:

- closed pass vocabulary and deterministic naming;
- scene pass list, explicit pass paths, and legacy beauty-only behavior;
- loud errors for unknown/duplicate/empty passes, non-zero per-pass samples,
  non-EXR data paths, bad masks, missing buffers, and multiple outputs;
- resolve invariants (divide, normalize, categorical material, background);
- beauty identity with and without the AOV mask;
- data passes immune to exposure/display/dither;
- `KernelSettings.mode` spellings and reserved-mode rejection;
- float EXR signature/structure and CLI file writing.

Other gates: `render_smoke` (13), `roundtrip_smoke` (10), `material_smoke`
(174), `texture_smoke` (75), `post_smoke` (36), `adaptive_smoke` (50),
`live_smoke` (50), `supervisor_smoke` (67), `settings_smoke` (164),
`nodegraph_smoke` (206), `outstage_smoke` (45), `meshio_smoke` (111).

Phase 5a adds a non-parity gate: `live_smoke` folds/diffs the scene document
and exercises the `RenderControl` cancel/pause gate; `gpu_parity` checks that a
pre-cancelled gate aborts before dispatch and that a paused Metal render blocks
between passes then resumes. Contract: `09-live-pass.md`.

Phase 5b adds `supervisor_smoke` (linked against both backends): start →
done, restart/reuse, `start_paused` → resume, stop on a paused or active
render, backend auto-selection/fallback, failure reporting, token echo, and
frame/status ordering. Contract: `10-supervisor.md`.

Phase 5c adds `settings_smoke` (CPU-only): the knob catalog and documented
defaults, bound/unbound and read-only/linked refusal, typed storage, clamping
at both ends, enum canonicalization, one-pass reset, fingerprint integration,
and plan/post acceptance for every value the form can produce. It is a
model/form gate, not a parity gate; the app pane is a manual gate. Contract:
`01-ui.md`.

Phase 5d adds `nodegraph_smoke` (CPU-only): deterministic layout over the
material showcase, the closed port table, every valid link pair (including
replacement), every refusal, unlink cases, fingerprint integration, clone
safety, and plan resolution of an edited link. It is a model gate, not a
parity gate; the canvas is a manual gate. Contract: `02-node-editor.md`.

Phase 5e moves the CLI onto the supervisor and adds two CPU-only gates:
`outstage_smoke` (45 checks) covers the file-stage policy — TGA display bytes,
raw-linear EXR beauty, per-pass files, the `Z`/`material` channel names,
buffer/mask validation, empty frames, and post-resolution failure;
`supervisor_smoke` grows to 67 checks with the final linear frame + AOV result
handoff, its ordering before `kDone`, and the zero-call rule for cancelled
generations. The real-geometry intake gate `meshio_smoke` (136 checks) loads the
Utah teapot through the OBJ path and renders it through the CLI. Contracts:
`11-cli-output.md`, `12-mesh-intake.md`.

## 4. Gate sequence for future slices

Each slice adds its gate *with* the feature, not after it:

1. **Info-channel split.** When `render_info` lands, gate it against the
   fused path: same passes, same samples, same buffers. The split must be
   invisible to the output, or the difference must be explained as a
   deliberate per-pass sample budget.
2. **Per-pass sampling.** Add a case with different budgets per pass and a
   case with "run info after beauty" ordering. Beauty must remain unchanged
   when only data-pass budgets change.
3. **Coverage/alpha pass.** Gate background/edge encoding and confirm that
   adding coverage does not alter existing passes.
4. **Denoiser guidance.** Gate beauty-only denoise as the baseline, then gate
   the guided variant against a deterministic reference. A guidance change
   must be a visible, tested change, not a silent improvement.
5. **Adaptive sampling (landed Phase 4c).** The variance estimate and the
   sample-count map are gated; parity means the CPU and GPU choose the same
   pixels, not merely similar images. Contract:
   `08-adaptive-sampling.md`.
6. **Alternative sampling (QMC).** Any change to the sample stream breaks
   bit-level parity by design. It needs a new oracle and a recorded tolerance
   reset, not a quiet tolerance bump.
7. **Hardware intersection (landed: doc 34 OV1, 2026-10-28).** The Metal path
   now traces one primitive acceleration structure; the software BVH is the
   oracle and `TETOPATH_TRAVERSE=sw` (or `TraversalMode::kSoftware`) selects it
   for tests. `tests/gpu_parity.cpp` gates the two backends on the same mesh
   scene with the same seed and film, plus an AS-retention case: the second
   hardware render must report `as_reused`, a zero `as_build_ms`, the same
   primitive count, and a bit-identical image. Hardware and software
   intersection are not bit-identical, so the traversal case uses its own
   documented mean limit (`0.002`) rather than a global loosening of the CPU
   oracle gate. The SW hash remains the portable golden gate; the HW hash is
   recorded for drift detection only and is never compared with the SW hash.

## 5. Rules for tolerances

- A tolerance is per case and justified in the test output. Raising one
  requires a recorded reason in the suite or this page.
- Never widen a gate to hide a branch difference. If a scene flips a
  silhouette, say so; if the mean moves because a feature is wrong, fix the
  feature.
- Categorical data never gets a mean tolerance.
- A gate that can pass with the feature disabled is not a gate. Every new
  feature needs a "does it actually do something" assertion in addition to
  the parity comparison.
- CPU-only tests cover plan/schema/resolve rules; GPU tests cover transport.
  A rule that exists only on the host still needs a CPU test.

## 6. Current gaps

- AOV parity uses a relaxed depth limit (`0.03`) because the material scene
  has silhouette flips that move depth by a few scene units at edges. The
  limit is recorded, not hidden.
- Material-ID parity allows a small mismatch fraction at mixed edges; the
  first-sample rule is deterministic, but a pixel whose primary hit flips
  between backends necessarily changes category.
- Post parity is structural (same host code) rather than a CPU/GPU image
  comparison; there is no GPU post path to compare yet.
- Adaptive count parity is exact on the current fixture (`strength=0.2`,
  `min=4`, 32 spp). The fixture keeps converged and unconverged regions away
  from the threshold; a future sampling change that makes a boundary decision
  depend on float rounding must be exposed as a real count mismatch, not
  hidden behind a percentage budget.
- No gate yet covers the app's progressive publish path; it shares the CLI
  transport but has its own callback loop. Phase 5a's live restart (generation
  + cancel) is verified manually with System Events, not headlessly.

## Open questions

- Should the parity suite report a machine-readable summary for CI, or is the
  current `PASS (N checks)` line enough?
- Do we need a separate low-spp gate for interactive behavior, distinct from
  the converged-image gates?
- When the info-channel kernel lands, is the fused path kept as the oracle,
  or does the CPU reference become the only oracle for both GPU paths?
- How should tolerance resets be versioned when the sampling stream changes
  deliberately?
