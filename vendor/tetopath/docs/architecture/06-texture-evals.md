# 06 — Texture evaluators

**Sources (read-only spec):** `spectral-re/docs/spectral-map/17-texture-evals.md`,
`16-node-surface.md`.

## 1. What the reference teaches (observed structure)

1. **Texture nodes = kinds keyed by an integer**, no string lookups at
   evaluation time. Kind ids, per-family channel slots, and dispatch
   (`supported` / `kind_of` / `params_of` → `eval_scalar/eval_color`).
2. **A hash core chosen for bit-identical CPU/GPU reproducibility** (integer
   permuted hash), so parity gates compare exact hashes: quintic interpolate,
   length-2 gradient trio, worley F₁/F₂, octave fractals, checker/2π-wave
   kernels. Procedural-noise defaults (octaves 5, lacunarity 2.1, gain 0.25,
   power 1.0) observed from a preset file.
3. **Honesty contract.** The evaluator enumerates exactly what it
   implements; unsupported variants report false — no silent fallback to a
   plausible constant. Enum-name ids already recorded stay the completion
   map, e.g. the Procedural 32-noise ledger and the 21 procedural-effect ops.
4. **Projections + transforms.** A per-node `projection` input plus
   `T·R·S` 3×4 transforms with rotation-order strings, feed every texture a
   uvw; polar projection maps φ/θ.

## 2. tetopath translation

- **Kind ids** `MTXKB_*` (own constants; not vendor ids), integer-only
  dispatch; one Metal `.metal` mirror + CPU twin (`src/core/textures.*`),
  and — like the reference's own house rule — **own metallib file** rather
  than growing any fixed one (`tetopath_textures.metallib`).
- **Hash core:** tetopath will use a documented integer hash mirroring the
  PCG-choice rationale (pure-u32 mix ⇒ identical results on CPU and GPU) —
  PCG pcg3d is public-domain and a fine fit; chosen already.
- **Honesty:** `m_supported()` is a closed list; unsupported noise types
  list false with an explicit "honesty list, no fake constant" contract,
  test-gated.
- **Procedural-noise defaults:** the corpus-deduced numbers (octaves 5 /
  lacunarity 2.1 / gain 0.25) were observed from example scenes — we'll pick
  our own lattice defaults *at the same scale* rather than claiming byte-
  exact Procedural equivalence (Box noise is a lattice approximation, per
  the reference's doc, and the same applies to anything we build without
  the original source).
- **Params-carrier note for future work:** per-node knobs ride a fixed
  layout buffer with `kind/seed/offset/time/4d/etc.`, shared by CPU and
  Metal; indexed by a generated channel-index (see
  `02-scene-and-graph.md`'s registry).
- **Procedural contract carrier (Phase 1, 2026-11-01):** the 35 authored names are
  two closed ids, not 35 node types. `NoiseType` is the contract group (nine
  distinct mangled tails; tetopath's `Value` is group 0), `NoiseFamily` is the
  authored shader inside the group, and both CPU `PlanTexture` and MSL
  `Texture` carry the group in `b.w`, the family in `noise_meta.x`, two
  `float4` parameter blocks (`noise_a`, `noise_b`) and the `b1` cyclic flag.
  The record is 160 B. The authoritative name→group+family table is
  `kNoiseFamilies` in `material.h`; `tools/check_procedural_noise_contract.py`
  cross-checks it against the mined inventory CSV and runs in `./build.sh
  --test`. Parameter component meanings stay unbound until the parity fit
  (deep-dive `plan.md` §2/§5); only `BoxNoise3d` and `CellNoise3d` are fitted,
  every other family fails the plan by name.

## 3. Deliverables phase 2

- `src/core/textures.cpp` — seed-slice library with the honesty list.
- `src/gpu/textures.metal` — formula-for-formula mirror.
- `tests/textures_smoke.cpp` — determinism, range/grid scans, offset slot,
  transform identity, honesty checks (the tests explained above).

## Open questions

- Color noise path (`rgbNoise`-style) — Phase 4 alongside AOVs.
- 4-D noise + time/4-D seed placement for animation.
