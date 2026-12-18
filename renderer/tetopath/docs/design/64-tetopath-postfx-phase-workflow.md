# 64 — tetopath post-fx phase workflow (Spectral-modelled)

**Status:** plan 2026-11-08; PF0–PF8 landed 2026-11-08/09. Each phase lands as
its own slice with the gates it names — landed phases get a `§4.PFx Landed`
section as in `design/34`.

**Sources:**
- `design/63-spectral-postfx-lens-ca.md` — the evidence base (2026.6 decomp:
  device `postFx` chain order, kernel inventory, knob semantics + formulas,
  CPU-side launch observations). §-refs below point into it.
- `design/05-kernel-post.md §3` — the current canonical stack order
  (`… → Clamp → ChromaAberration → LensFlare → exposure × tonemap → Dither`)
  and the identity-gate method this plan amends.
- `design/34 §4.0h` — the landed OV6/R1 `display_film` GPU handoff that PF6
  rides on; `upgradesplan.md` R2 — the imager row this workflow completes.
- `src/core/post.cpp` — current CPU post stack (`apply_layers` L367, item
  parsing L458–545, workspace capacity accounting L568–586).
- `design/14 §5 (Phase C)` — the remaining imager layers (vignette, blur,
  sharpen, …); PF-phase layers are delivered as named slots in the same
  fixed-stack contract, not user-ordered.

## 1. Decision

Rebuild tetopath's post-fx as a **fixed chain of energy layers over one shared
image pyramid**, with the ordering, energy contracts, and knob semantics
modelled on the decomp evidence, and everything else (kernel math, defaults,
internal layouts) still **ours** and labeled as such. The canonical order
becomes:

```
linear beauty HDR
  → Denoise
  → HotPixels
  → Clamp
  → Bloom            (5-pass shape: prepare → blur-bloom → blur-glare → accumulate → finish, mip chain)
  → LensFlare        (ghost family off the same bright-source list)
  → Glare            (N streak rays off the same pyramid state)
  → ChromaAberration
  → exposure × tonemap(display)
  → Dither
```

This moves CA after the energy layers (the one clean ordering fact from the
decomp — doc 63 §2.3) and orders the energy family flare-before-glare (doc 63
§2.2). Relative placement of the *energy family* against `exposure` stays
tetopath's recorded decision: layers stay pre-exposure on linear light, but
their gates/thresholds are evaluated on **post-exposure luminance** (multiply
by `exposure` when testing `minBrightness`), which satisfies Spectral's
"measured after exposure" semantics without moving the exposure stage (doc 63
§2.4; the upgrade-plan row that claimed postFx runs post-tonemap is superseded
by the decomp-verified chain, noted in `upgradesplan.md` R2).

Invariants carried across every phase:

1. **Identity at defaults.** With no post items present, the pipeline remains
   exactly `exposure + display + quantize` (`post.cpp` header contract);
   `gpu_parity` stays byte-identical whenever every energy layer is disabled.
2. **CPU is the parity oracle.** Each layer ships as CPU first, any GPU
   version under PF6 must mirror ≤ 1 LSB (`display_hook_smoke` extension).
3. **Energy contracts are closed sentences.** Knob semantics come from the
   recorded tooltips (doc 63 §4) and must be stated as testable bounds (e.g.
   flare "100% = as strong as the original image"), not prose.
4. **Honesty labels.** "Structured after the observed pass shape; math ours"
   stays the template phrase for every new layer comment; nothing claims a
   vendor kernel body (doc 63 §7).

## 2. Phase overview

| phase | one-line | depends on | main gate | doc-63 anchor |
|---|---|---|---|---|
| PF0 | chain-order fix: CA after the energy family | — | goldens: no-fx scenes bit-identical; CA-only A/B | §2.3, §5 |
| PF1 | normalized knob contracts + post-exposure gates | PF0 | `post_smoke` scale-mapping cases | §4 |
| PF2 | `Bloom` layer (mip pyramid, 5-pass shape) | PF1 | `post_smoke`: pyramid cases + film-size parity | §3, §4, §6 G2 |
| PF3 | `Glare` layer (streak rays on the same pyramid) | PF2 | `post_smoke`: ray-spacing determinism | §4, §6 G3 |
| PF4 | `LensFlare` rebuild (energy-normalized ghosts) | PF2 | `post_smoke`: energy bound ≤ "as strong as original" | §4, §6 G4 |
| PF5 | CA normalization + `texture` pin | PF0 | `post_smoke`: radius-space cases | §6 G5 |
| PF6 | GPU residency on the OV6 `display_film` hook | PF2–PF4 | `display_hook_smoke` ≤ 1 LSB; byte-identical off | §2, §6 G6 |
| PF7 | completion extras (vignette, scaleWithFilmSize full formula) | PF2 | `post_smoke` | §6 G2/G5, doc 14 §5 |
| PF8 | GPU completion: Vignette + CA procedural mask on the device chain | PF5, PF6, PF7 | `display_hook_smoke` masked/vignette mirror | §2, §6 G6 |

PF5 is independent of the bloom family and can land any time after PF0. PF7
items may instead be absorbed by `design/14 §5` Phase C when that phase opens;
the pointer decides at slice time.

## 3. The standard slice loop (applies to every phase)

Every phase is landed as one slice with the following loop, independent of
what the phase changes (host-only work, kernel work, and contract bumps all
follow it):

1. **Contract text first.** Write the item/knob table and the closed energy
   sentence into `design/05` (new §section) *before* code; the §3 canonical
   order block gets amended with a dated note, never silently.
2. **Schema + parse.** Add the post item type to `post.cpp` parsing
   (`read_range`/`read_uint` style, duplicate detection as today, L458–545
   pattern) and the `PostSettings` fields. Defaults: effect off, intensity 0.
3. **CPU implementation** in `post.cpp` as a `*_layer` function, wired at the
   canonical slot in `apply_layers`, parameterized to be a no-op at default.
4. **Workspace accounting.** Extend the capacity checks at L568–586 and
   `resize`/reserve exactly like `flare_low`/`flare_scratch` today; total
   extra bytes per phase are recorded in the slice notes (byte-precision
   non-challenge: pyramid buffers are fp32 ×3 per mip level, quarter-res
   start).
5. **`post_smoke` cases.** At minimum: off-default identity, single-layer
   energy sanity, scale-map case for each documented knob formula, and the
   determinism case for anything with randomized angles (PF3: no randomness —
   even spacing; the smoke test pins golden angles anyway).
6. **Goldens.** One golden update per slice with an A/B note only for
   scenes the phase is expected to change; every unchanged scene must be
   byte-identical.
7. **(GPU phases only)** kernel + CPU mirror ≤ 1 LSB case in
   `display_hook_smoke`; four-file bump and `shader_contract_smoke` per
   `design/21` PG rules; `gpu_parity` byte-identity when the layer is off.
8. **Ledger sweep.** `docs/README.md` index line, `upgradesplan.md` row
   status, `TODO.md` item, honesty-list line in the doc's limits section, and
   a `Landed` block appended under §4 of this doc.

## 4. Phases

### PF0 — chain-order contract fix (opened from design 63 §5 G1)

**Goal.** Land the decomp-verified order: CA after the energy family. No new
pixels beyond the reorder itself.

**Changes.**
- `post.cpp` `apply_layers`: move `chroma_layer` to after `flare_layer`
  (and after `glare_layer`/`bloom_layer` slots as they arrive).
- `design/05 §3` order block: insert `Bloom → LensFlare → Glare` between
  Clamp and ChromaAberration as reserved slots (dashed entries until landed),
  with a dated "why" note pointing at doc 63 §2.3.
- `post_smoke`: CA-only scene changes as expected, recorded as A/B; scenes
  with no CA keep byte-identity (flare stays where it is relative to itself).

**Gates:** goldens no-fx byte-identical; CA-only A/B recorded; `gpu_parity`
byte-identity default.

**Status:** landed 2026-11-08.

**§4.PF0 Landed 2026-11-08.** `apply_layers` now runs `flare_layer` before
`chroma_layer`; `post.cpp`/`post.h` headers name the new chain and the reserved
Bloom/Glare slots. `design/05 §3` carries the revised order table with a dated
why-note. `post_smoke` gained a composition gate: with `Linear` display and
unit exposure, flare-then-CA built from two single-layer passes is bit-equal to
the combined run, and the old CA-then-flare order is asserted different on the
same fixture. The 8-bit identity case in `post_smoke` is unchanged, and
`gpu_parity` is unaffected because it renders with no post items. Golden
software hashes were checked after the change: no fixture enables CA, so all
four cases are byte-identical (no golden update). CA-only scenes are unchanged
because the absent flare layer is an identity; only combined flare+CA scenes
move, which is the intended A/B.

### PF1 — normalized knob contracts (design 63 §4)

**Goal.** All post knobs adopt the reference's normalized scales so the closed
energy sentences are expressible; every internal pixel-unit mapping is
documented as ours.

**Changes.**
- `ChromaAberration.amount`: property name kept, scale re-defined as 0–1
  with the map `shift_px = amount × √(cx² + cy²)` (corner distance — at
  `amount = 1` the R/B split reaches the frame edge, the "100% = exaggerated"
  sentence); the old raw-px 0–64 parser is replaced (breaking for authored
  items, recorded in the slice's golden A/B). Default re-recorded as ours
  (candidate 0.10).
- `LensFlare.intensity` becomes `strength` 0–1 with the closed sentence
  "100% adds energy equal to the bright-source energy feeding it (tints
  excluded)"; `flare_threshold` becomes `minBrightness` semantics:
  post-exposure luminance floor, default from the current threshold value
  mapped through exposure (recorded).
- Internal helpers from doc 63 §6 G2–G4 get the recorded formulas as constants:
  `spreadStart = 0.6·√2/len`, `spreadEnd = 614.4·√2/len`, spectral shift in
  `log2(len)` units — kept as *ours-only defaults until PF2 consumes them*,
  since the knob schema lands here and the math in PF2.

**Gates:** `post_smoke` cases pin each mapping (0.5/max-size half-pixel case,
corner-reach case at 1.0, threshold-vs-exposure case).

**Status:** landed 2026-11-08.

**§4.PF1 Landed 2026-11-08.** `ChromaAberration.amount` is now a normalized
`0..1` split (`chroma_shift_px(amount) = amount × corner_distance`, clamped);
the old `0..64 px` parser is gone and the default is `0.10`. `LensFlare` now
parses `strength` (`0..1`, replaces `intensity`) and `minBrightness` (replaces
`threshold`); the bright pass gates on `exposure × luminance` while keeping the
seed at linear image energy, so the two formulations agree at exposure 1 and
the eventual PF4 energy sentence stays meaningful. `post.h` documents both
normalized fields; `design/05 §3` carries the contract and the PF2 spread
constants are recorded in `post.cpp`. `post_smoke` adds: exact CA corner-reach
and half-corner cases (`chroma_shift_px`), monotonic split growth with amount,
and a post-exposure `minBrightness` A/B (passes at exposure 1, rejects the same
source at 0.25). The Rust side (`ItemKind::ChromaAberration` /
`ItemKind::LensFlare` channel schemas and the Post palette labels/ranges)
matches the same contract; a schema test pins defaults and ranges. No fixture
enables CA or flare, so the four golden software hashes are unchanged. The
change is intentionally breaking for authored `amount` px / `intensity` /
`threshold` channels; no scene in the repo uses them.

### PF2 — `Bloom` layer (mip pyramid, design 63 §3/§6 G2)

**Goal.** The first energy layer, structured after the observed 5-pass
split: `prepare` (bright pass) → `blurBloom` → `blurGlare` (separate
intermediate reserved for PF3) → `accumulate` → `finish`. Math ours; pass
shape observed.

**Changes.**
- New item `Bloom { power, spreadStart, spreadEnd, spectralIntensity,
  spectralShift, minBrightness, scaleWithFilmSize }`, default all off/0.
- Mip chain: quarter-res mip0 bright pass (`minBrightness` on post-exposure
  luminance), then `r(i) = spreadStart · 2^i` per-level blurs until
  `r ≥ spreadEnd · max(w,h)`; chain length `L = ceil(log2(spreadEnd/spreadStart))`.
- Accumulate: power-normalized weights across the chain (the "100% = max
  possible given the spread pair" sentence ⇒ `weight_i ∝ power` and a
  `Σ weight_i` normalize).
- Rainbow colorize: hue = `spectralShift + i/6` in log2 steps, strength =
  `spectralIntensity` (step size per mip ours, doc 63 §7).
- Finish: add accumulated bloom to the linear film before tonemap; the
  blur-glare intermediate stays allocated but empty (PF3 fills it).
- Workspace: mip chain arrays enter the capacity accounting
  (`(fw×fh×3)×Σ mip levels`, mip halving per level).

**Gates:** `post_smoke`: bloom-off identity; single-bright-source energy
sanity; spread 2× film-size parity case (`scaleWithFilmSize` on: radius span
scales with frame length; off: fixed); spectral colorize determinism.
`gpu_parity` byte-identity at default.

**Status:** landed 2026-11-08.

**§4.PF2 Landed 2026-11-08.** New `Bloom` item with `power`, `spreadStart`,
`spreadEnd`, `spectralIntensity`, `spectralShift`, `minBrightness` and
`scaleWithFilmSize`. The CPU layer is a quarter-res bright pass (post-exposure
luminance gate), a halving mip chain with a constant per-level box radius (the
mip halving supplies the recorded `r(i) = spreadStart·2^i` growth), a
power-normalized accumulate (`weight_i = power/levels`, so `power = 1` adds at
most the captured source energy), an optional rainbow tint (`spectralShift +
i/6` hue phase, step ours), and an add to the linear film before the flare
slot. Spreads are proportions of a reference length: `max(w,h)` when
`scaleWithFilmSize` is on, fixed 1000 px when off; the default pair is the
recorded `0.6·√2/1000 → 614.4·√2/1000` (ratio 1024, 11 levels). Chain length is
clamped to the frame's quarter-res halving depth. `bloom_spread_px`,
`bloom_level_count` and `bloom_mip_capacity` are exposed from `post.h` so the
knob contract is testable. Workspace gains a flat mip-chain buffer
(`(fw×fh×3)×Σ levels`), a level-sized blur scratch, and the PF3 glare
intermediates allocated but empty; all enter `reserve`/`sized_for`/
`capacity_floats`. Rust adds `ItemKind::Bloom` with the PF2 channels, the Post
palette authors them, `POST_LAYER_TYPES` and the live sidecar classification
include `Bloom`, and `mrx` exports the type. `post_smoke` pins: power-0
identity, single-source energy ≤ `power × seed`, deterministic spectral tint,
the 1024× default pair (11 levels), and the on/off spread parity at 2× frame
size. No fixture enables bloom, so golden hashes and `gpu_parity` stay
byte-identical.

### PF3 — `Glare` layer (streak rays, design 63 §4/§6 G3)

**Goal.** Streak family on the shared pyramid state, matching the observed
"separate intermediate combined at finish" split (the `BlurGlare/Finish`
pair, doc 63 §3).

**Changes.**
- New item `Glare { power, rayAmount: uint, angle, angleBlur, ...shared
  spread/colorize/minBrightness }` sharing the chain state with PF2.
- Kernel (ours): one anamorphic streak pass run `rayAmount` times with
  rotations `θ(k) = angle + 180°·k/rayAmount` (evenly spaced half circle,
  tooltip sentence first), each with fan width `angleBlur`; weights from the
  same power normalization; added at finish alongside bloom.
- The streak set reuses the PF2 mip ladder; the landed version keeps one
  dedicated quarter-res accumulator (`glare_low`) plus a seed slot
  (`glare_scratch`), both in the steady-state workspace reservation.

**Gates:** `post_smoke`: glare-off identity; ray-spacing golden test at
`rayAmount ∈ {1, 5, 11}`; angle-blur fan-width case; shared-power case.
Determinism: no RNG anywhere.

**Status:** landed 2026-11-08.

**§4.PF3 Landed 2026-11-08.** New `Glare` item with `power`, `rayAmount`,
`angle`, `angleBlur`, the shared `spreadStart`/`spreadEnd`,
`spectralIntensity`/`spectralShift`, `minBrightness` and
`scaleWithFilmSize`. Rays are spaced `angle + 180°·k/N` (wrapped), exactly the
recorded half-circle rule; the fan is `glare_fan_sample_count(angleBlur)`
sub-rays spread across `angleBlur` degrees. The CPU implementation reuses the
PF2 quarter-res bright seed and the shared `bloom_mips` ladder, keeps its own
accumulator in `glare_low`, and uses `glare_scratch`/`bloom_scratch` for the
seed and per-level fan. Each level is a directional box line blur (radius
8 level pixels, ours) that is fed into the next halving step, so the chain
supplies the long streak radii; the accumulated quarter-res streak is
upsampled once at finish. Contributions are weighted
`power / (levels · rayAmount)`, preserving the same "100% = source energy"
sentence as bloom regardless of ray count. Defaults are ours (`power = 0`,
5 rays, 0°, 4° fan, the shared 1024× spread pair); `power = 0` is the
identity. Rust adds `ItemKind::Glare` with the same channels, the Post palette
authors it, `POST_LAYER_TYPES`, the live sidecar classification and the `.mrx`
export include it, and `mrx`/item tests cover the schema. `post_smoke` pins:
power-0 identity, deterministic reruns, horizontal vs vertical single-ray
anisotropy, fan widening, the energy bound at 1 and 11 rays, the even
`180/11` spacing helper, and the shared film-size spread mapping. No fixture
enables glare, so golden hashes and `gpu_parity` stay byte-identical.

### PF4 — `LensFlare` rebuild (design 63 §4/§6 G4)

**Goal.** Replace the fixed-tint ghost set with the recorded contract:
energy-normalized ghosts driven by the bright-source list, single `extent`
scalar, blade-shaped primary from the camera aperture item.

**Changes.**
- `LensFlare { strength, extent }` replaces `flare_intensity`/
  `flare_threshold` (which become obsolete in favor of the shared
  `minBrightness`; a small breaking change in post items, recorded).
- Ghost model (ours): spacing/length both multiplicative in `extent`
  (tooltip: "controls the overall length and distances between highlights");
  ghost source = the bright-pass sample list from PF2 (uniform effective
  resolution with bloom); energy bound testable: `Σ ghosts + primary ≤
  strength × source energy`.
- Primary highlight is blade-shaped using the existing camera aperture
  blade fields (`aperture_blades/rotation/roundedness`, camera item already
  owns them) — cross-ref `design/25` for the aperture reading path.
- Workspace: the bright-source list (quarter-res-adjacent footprint, capped
  at ≤ 1/16 of the mip0 area) enters capacity accounting.

**Gates:** `post_smoke`: flare-off identity; energy-bound test (synthetic
single source, strength 0/0.5/1.0 — mean add ≤ bound at each); extent
monotonicity case (global thickness grows with extent); blade silhouette
golden for the aperture-primary.

**Status:** landed 2026-11-08.

**§4.PF4 Landed 2026-11-08.** `LensFlare` adds `extent` (0.25..4.0, default
1.0) and resolves the render camera's `apertureAspect/Blades/Rotation/
Roundedness` in `build_post_settings`. The CPU layer keeps the PF1
post-exposure bright pass, builds a bright-source list from 4×4 quarter-res
blocks capped at eight entries (well below the 1/16-mip0 footprint bound),
warps the bright field into four signed, extent-controlled ghosts, and draws a
blade-shaped, energy-normalized primary per listed source. Extent is ours: the
recorded tooltip fixes only "overall length and distances", so larger extent
lengthens the signed axis and its gaps; the `1/m²` warp amplitude keeps ghost
energy extent-independent. Energy is split 40% ghosts / 60% primaries, so
`Σ ghosts + primary ≤ strength × bright energy` at any strength or extent;
`strength = 0` is the identity. `flare_aperture_weight` is exposed for the
silhouette contract. Workspace adds the capped source list. Rust adds the
`extent` channel to `ItemKind::LensFlare`, the Post palette authors it, and the
`.mrx` export carries it. `post_smoke` pins the circle/polygon/rotation/
roundedness/aspect silhouette, the strength 0.5/1.0 energy bound, extent
monotonicity, circle-vs-blade primary difference, and the camera aperture
reaching the settings. No fixture enables flare, so golden hashes and
`gpu_parity` stay byte-identical.

### PF5 — CA normalization + `texture` pin (design 63 §6 G5)

**Goal.** Finish the CA item: normalized radius space (PF1 map) plus the
optional mask/texture input observed in the pin registry (`P_CHROMATIC_ABERRATION`
0xa28 in doc 63 §1).

**Changes.**
- Keep the two-tap bilinear split (contract: no claims on source kernel);
  drop the old raw-px parser (PF1 removes it; this slice removes the
  leftover compatibility shims).
- `texture` pin: when the post item carries a mask input, scale the radial
  split per-pixel by it (graph-input slot in the post item contract, see
  `design/05`'s post-item section). When absent: unchanged behavior.
- Position: after the energy family (PF0 slot), before tonemap — matches the
  decomp "CA is the last color-space op on linear device image" (doc 63 §2.3).

**Gates:** `post_smoke`: mask case (uniform 1.0 mask = no-mask bit identity
→ the pin cannot subtly change default scenes); edge-reach case at 1.0;
golden update with A/B note.

**Status:** landed 2026-11-08.

**§4.PF5 Landed 2026-11-08.** `ChromaAberration` gains the observed `texture`
pin as a `mask` graph input and keeps the PF1 normalized two-tap split.
`PostSettings` resolves the link through the layer-texture resolver into a
`PlanTexture`; the CPU samples procedural masks in screen UV (0..1 across the
frame) and scales the radial R/B split per pixel. An inline `mask` channel
(0..1, default 1.0) is the uniform fallback, so the Rust schema, Post palette
and `.mrx` export can author it without the node editor. `mask = 1.0`, a white
`TexConstant`, or no link are bit-identical; `mask = 0` removes the split.
Image masks and unsupported procedural kinds fail loudly at build time. The
nodegraph exposes `ChromaAberration.mask` as a texture input. `post_smoke`
pins inline identity/fractional cases, white/black constant masks, a spatially
varying checker mask, the image-mask error, and the existing corner-reach
mapping; `nodegraph_smoke` pins the new pin. No fixture enables a mask, so
golden hashes and `gpu_parity` stay byte-identical.

### PF6 — GPU residency on the OV6 `display_film` hook (design 63 §2/§6 G6)

**Goal.** Move the energy family + CA into the landed `display_film` shell
command buffer, before the exposure+transform tail — mirroring Spectral's
"postFx is a device pass" structure without changing the CPU parity contract.

**Changes.**
- `DisplayFrame`/`DisplayBinding` (contract v13+ per `design/21` PG rules,
  four-file bump) gains: pyramid mip count, per-level dims, chain slot
  offsets — the display pass allocates the chain in display memory the
  same way the carve allocates slots (pointer style of `design/60`).
- Kernel order inside the command buffer: `bloom(mips) → flare → glare(mips)
  → CA` then the existing exposure+transform — byte-for-byte the decomp
  chain of doc 63 §2.
- CPU fallback stays the PF2–PF5 implementations (headless + no-command-buffer
  path), extended to the CPU-mirror ≤ 1 LSB case.
- When no energy layer is present: the buffer emits exactly today's tail —
  the no-pyramid path must stay byte-identical (design 34 §4.0h contract).

**Gates:** `display_hook_smoke`: one bloom+flare+glare+CA chain GPU vs CPU
mirror ≤ 1 LSB; no-pyramid byte-identity; a device-chain finite-difference
case (chain vs tail-only); `shader_contract_smoke` per four-file bump.
`gpu_parity` keeps its unchanged default byte-identity clauses: the display
chain has no render-side entry, so the finite difference is owned by the hook
smoke that owns the command buffer.

**Status:** landed 2026-11-09 as PF6.

- **Contract:** `DisplayFrame` is 320 B with `kDisplayMaxMips = 12` level
  tables and chain-slot offsets; `DisplayBinding::Chain` is the optional
  fourth `display_film` binding; all ten `post_*` entries share
  `PostBinding { Frame = 0, Chain = 1 }` and the same 320 B frame. The
  four-file bump is `kernels.metal` + `entries.json` + generated manifest +
  `shader_contract.h`, checked by `shader_contract_smoke` (entry count,
  display size/bindings, and every post entry).
- **Device chain:** `device.mm` allocates one shared float chain buffer and
  encodes, in order, the bloom ladder + add, the flare bright pass/sources +
  add, the glare rays + accumulate + add, and the CA snapshot + radial split,
  then the existing `display_film` exposure/display/dither tail. The CPU
  PF2–PF5 layers remain the parity oracle and the fallback for headless work
  and host-only layers.
- **Eligibility:** `gpu_display_eligible` rejects only `denoise`,
  `hot_pixels`, `clamp`, and CA with a linked texture mask
  (`chroma_mask_texture.kind != kTextureNone`); bloom/flare/glare and the
  uniform `chroma_mask` stay on device. The linked-mask case keeps the host
  path because the chain has no texture binding yet.
- **Gates:** `display_hook_smoke` passes 133 checks, with
  `post-chain: max-delta=0 differing=0/9216`,
  `post-chain[finite-diff]: differing=1159/9216`, and the disabled-layer
  encode byte-identical to the historical tail. `shader_contract_smoke`
  passes 675 checks and `gpu_parity` passes 1305 checks unchanged.
- **Manifest:** 15 entries, contract check ok, 14 functions on the device,
  sha256 `4218cfe6148f44df4c19c18389cba8e375e24ce787aca7e1f9bb368210fd51c0`.

### PF7 — completion extras (design 63 §6 G2 tail + doc 14 §5 Phase C)

**Goal.** The smaller recorded-fidelity knobs that round out the family.

**Changes.**
- `scaleWithFilmSize` full behavior (the recorded default-on formula set:
  spread span frame-relative, `shift += log2(len)` hue compensation — doc 63
  §4 last row); PF2 ships half of it (spread span), this slice pins the shift
  compensation with a 2× render-size A/B pair.
- `Vignette` layer from doc 14 §5 joins the chain at the CA-adjacent slot
  (`addVignette(BufferHandle, float)` name evidence, doc 63 §3) — strength
  only as Phase C scopes it; never darkens below the display floor.
- Any open questions that surface along the way (e.g. media/`postFxMedia` analogs)
  get logged here or moved to doc 14's Phase C list rather than expanding
  slices mid-flight.

**Gates:** as each consumes. **Status:** landed 2026-11-09.

**§4.PF7 Landed 2026-11-09.** The recorded `scaleWithFilmSize` formula is now
complete. Bloom/glare `spectralShift` is interpreted in log2 mip units and
`spectral_phase_mips` adds `log2(max(width,height) / 1000)` to the phase while
the spread is film-relative, then the per-level `1/6` hue step is applied. A
2× film therefore adds exactly one mip step, so the hue of a matching physical
radius is preserved; turning `scaleWithFilmSize` off leaves the phase at the
fixed 1000 px reference. The device fill folds the same compensated phase into
the existing `DisplayFrame` hue field (no struct bump), keeping the PF6 GPU
mirror on the same contract. `post_smoke` pins the reference, 2× and off
cases plus the level-parity identity.

`Vignette` lands in the CA-adjacent slot with `enabled` and `strength`
(0..1, default 0 = identity). The radial smoothstep falloff is ours; the gain
is floored at `1/255` so strength (including values above 1 exercised by the
helper test) never quantizes a lit pixel to zero. PF7 shipped the item
host-only (`gpu_display_eligible` kept the CPU path); PF8 moves the same gain
into the device chain, superseding that note. Rust adds `ItemKind::Vignette`, the Post
palette authors it, `POST_LAYER_TYPES`, the live sidecar classification and
the `.mrx` export include it, and the item/mrx tests pin the schema and type
name. `post_smoke` pins strength-0 identity, centre/corner behaviour, the
symmetry and monotonicity of the falloff, the 1/255 floor, the 8-bit corner
case, duplicate/range rejection, and the workspace reuse path. No fixture
enables Vignette, so golden hashes and `gpu_parity` stay byte-identical.

### PF8 — GPU completion: Vignette + CA mask pin

**Goal.** Close the two host-only gaps PF6/PF7 left. The CA procedural `texture`
pin and the CA-adjacent `Vignette` gain now ride the same `display_film` command
buffer, so a full-frame publish with either layer stays on device.

**Changes.**
- `DisplayFrame` keeps its 320 B layout: the reserved `pad0` lane becomes
  `vignette_strength`; `stage_flags` bit 1 marks a procedural CA mask. No struct
  growth.
- Contract version 14 adds `post_vignette` and the optional `mask` binding
  (`PostBinding::Mask = 2`, one `Texture` record) shared by all eleven post
  entries. Four-file bump: `kernels.metal` + `entries.json` + generated
  manifest + `shader_contract.h`.
- `post_vignette` mirrors `vignette_gain`: smoothstep radial falloff, gain
  floored at `1/255`, applied after CA and before exposure/display.
- `post_chroma` samples the bound procedural mask in screen UV through the same
  constant/checker/noise/scratches evaluator as the CPU. Image masks remain a
  loud `build_post_settings` error and never reach the device.
- `gpu_display_eligible` now rejects only denoise, hot pixels and clamp.

**Gates:** `display_hook_smoke` adds Vignette to the full chain parity fixture
and a CA-mask case: constant and value-noise procedural masks mirror the CPU
within 1 LSB, the noise mask changes the frame, and the disabled-layer encode
stays byte-identical to the historical tail. `shader_contract_smoke` covers
`post_vignette` and the three shared bindings; `gpu_parity` is unchanged because
default scenes never enable these layers.

**Status:** landed 2026-11-09.

**§4.PF8 Landed 2026-11-09.** The device chain now owns every full-frame post
layer the CPU oracle can evaluate without guides. `DisplayFrame` stays 320 B:
the old reserved `pad0` lane carries `vignette_strength`, and `stage_flags` bit
1 tells `post_chroma` to read the bound mask record instead of the uniform
`chroma_mask` channel. Contract version 14 adds `post_vignette` (eleven
`post_*` entries) and the optional `PostBinding::Mask = 2` binding; all post
entries declare the same three-binding row, and `shader_contract_smoke` checks
it along with the generated manifest. `device.mm` factors the plan-texture
flattening into `plan_to_gtexture`, allocates a 160 B shared record only when
the CA mask pin is a procedural texture, and binds it for every post dispatch.
`post_vignette` mirrors `vignette_gain` in place after CA; `post_chroma` gains
the same procedural mask evaluator (constant/checker/noise/scratches) the CPU
uses in screen UV. `gpu_display_eligible` now keeps only denoise, hot pixels and
clamp on the host path, so Vignette and linked-mask CA take the command-buffer
path. `display_hook_smoke` extends the chain fixture with Vignette and adds a
mask case: a constant procedural mask and a value-noise mask both mirror the
CPU within 1 LSB, the noise mask changes the frame relative to the constant
mask, and the disabled-layer encode remains byte-identical. With no fixture
enabling Vignette or a CA mask, golden hashes and `gpu_parity` stay
byte-identical.

**Latent glare fix (found by PF8's stronger fixture).** The pre-PF8 chain gate
reused a high-energy fixture that clipped almost every channel to white, so a
PF3 ordering defect stayed hidden: `device.mm` assigned `glare_power` and the
glare tint/phase only *after* the ray/level accumulation loop, while
`post_glare_accumulate` had already multiplied every contribution by zero. Device
glare was therefore a silent no-op on inputs that did not saturate. PF8's
Vignette multiplies the chain down from the clip point, exposing the difference;
an impulse fixture confirmed the device added nothing. Moving the power/tint
assignment before the loop makes the full chain mirror the CPU at `max-delta 0`
on the existing high-dynamic-range fixture, and plain glare now matches on
impulse and smooth patterns too.

## 5. Gate matrix

| gate | who runs it | PFn |
|---|---|---|
| goldens byte-identity (no-fx scenes) | `post_smoke` + goldens | PF0, PF1, PF2, PF3, PF4, PF5 |
| energy-bound closed sentences | `post_smoke` | PF1, PF2, PF3, PF4 |
| determinism in stochastic knobs | `post_smoke` | PF2 (spectral), PF3 (rays) |
| CPU mirror ≤ 1 LSB | `display_hook_smoke` | PF6, PF8 |
| device chain finite difference | `display_hook_smoke` | PF6, PF8 |
| no-pyramid byte-identity | `display_hook_smoke` | PF6, PF8 |
| byte-identity default | `gpu_parity` | all phases (most: unchanged clauses) |
| four-file bump discipline | `shader_contract_smoke` | PF6, PF8 |

## 6. Non-goals

- **Ray-level camera CA** — the universal-camera `mChromaticAberration` /
  Seidel-linked ray model (doc 63 §6 G7 + §1) belongs to `design/25 §6g`, not
  this chain. Material dispersion (`mr_dispersion`) likewise stays
  material-side ("kernel-side").
- **User-reorderable stack** — `design/05 §9` keeps the fixed named slots;
  deferred there.
- **Media/Meta postfx (AOV media passes, `postFxMedia` family)** — not in any
  phase; the decomp treats it as per-AOV display prep, separate from the
  beauty chain (doc 63 §3).
- **Vendor math claims** — none, at any phase; pass shapes and formulas above
  cite decomp surfaces, kernel bodies/assertions stay ours.

## 7. Ledger map per landed slice

| artifact | update |
|---|---|
| this doc | new `§4.PFx Landed <date>` block (as design 34's pattern) |
| `design/05-kernel-post.md` | §3 order table revision + item schema additions (dated A/B notes) |
| `docs/README.md` | index line per slice |
| `upgradesplan.md` R2 | row status |
| `TODO.md` | planned → landed entries |
| code | `post.cpp` (+ `plan.h`/`post.h` settings when schema changes), `tests/post_smoke.cpp`, goldens; new layer items also update `crates/teto-core/src/item.rs`, `crates/teto-render/src/mrx.rs`, and the Post palette in `crates/teto-app/src/app.rs`/`state.rs` |

---

PF numbering is stable; new discovered work slots in as PF9+ (it must not
renumber landed phases). PF8 landed, closing the post-fx device completion;
the OV6 "GPU post layers" row in `design/34`'s remaining-items table is marked
done as a cross-reference only — this doc owns post-fx, doc 34 owns the GPU
workstreams themselves. PF9+ is reserved for newly discovered postfx work; the
rest of the imager (PC1 blur/sharpen, PC2 white balance/curve, and PC3 LUT are
landed; fog landed with PC4) stays with `design/14 §5`.
