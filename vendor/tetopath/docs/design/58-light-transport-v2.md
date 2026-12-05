# 58 — Light transport v2: path-budget control + voted photon focus

**Status:** written 2026-11-02; **LT1 and LT2 landed 2026-11-02**. LT1 grew
`Frame` 384 → 416 B with CPU/GPU class counting and shaped roulette. LT2 added
the vote ring, aimed parallel beams, and its observability/gates. LT3 remains
owned by design 43 S1. Everything lands **default-off** so existing goldens,
`gpu_parity`, and the CLI/smoke suites keep their bit-identical behavior.
**Sources:** `the external observation archive (09-spectral-kit-examine.md)` (the 2026.6 kit
examination digest, phases 3–7 of `SRC-EXAMINE-2026.11`); `design/34`
(OV0–OV3.5c landed, OV6 next, OV5 deferred); `design/36` (caustic photon map:
state machine, hash-grid gather, per-batch lifetime); `design/43` (S1 light
votes still open — this page routes the light-vote slice there, not here);
`design/43` `the external reference archive (photon-tracing-kernels)/` (per-batch rebuild,
stochastic gather); `src/gpu/kernels.metal`, `src/gpu/device.mm`,
`include/tetopath/shader_contract.h`, `src/core/render.cpp`
(the CPU oracle), `src/core/settings.cpp` (knob catalog).

## 0. Decision record

1. **Follow the reference's shape, not its byte layout.** The examination gives
   the *behavioral* model (per-type budgets, shaped RR, a vote-refocus loop on
   parallel beams); our struct sizes, RNG order, and ABI names stay teto's own.
   Mangled vendor names from the examination workspace are working-session
   evidence; they appear in this page only as knob-name citations, never in
   `src/` or shipped UI labels.
2. **Both slices are parity-preserving.** The CPU oracle implements every buffer
   math change formula-for-formula at the same RNG draw position as
   `render_sample`. An spectral-informed feature that is GPU-only by nature
   (ray-cone filtering precedent, `design/13` §2) must be justified in the
   slice; LT1 has no such GPU-only component, LT2's beam aiming exists only in
   the GPU photon kernel (the CPU caustic oracle keeps its estimator, and the
   parity case covers it like the radius sweep does — see §2 gates).
3. **Votes are a bias, documented as a bias.** Steering photon emission toward
   voted targets changes the estimator on purpose (importance refocus of the
   same transport). Like the examination's own cast-side strength knob, it is
   exposed and default zero. A beam aimed at a voted target carries the same
   flux normalization as before, so no light is added and the total photon
   budget is unchanged; the *spatial* estimator is nevertheless biased because
   the aimed origins are no longer uniform over the start square. The furnace
   gate measures the bias instead of denying it: +2.5% mean at the default
   `voteCap = 0.25` and +7.8% at full strength with `voteCap = 1.0`
   (2026-11-02, 16k photons). The cap is therefore the bias bound, and the
   default-off path stays bit-identical.
4. **AI-light voting is not duplicated here.** Design 43 S1 already owns
   per-light importance votes; LT3 below only cross-points the shared storage.

## 1. LT1 — path-budget control (per-bounce-class budgets + termination power)

**Status:** landed 2026-11-02. The four knob channels, `EnginePlan` fields,
416 B `Frame`, CPU oracle, Metal kernel, manifest, and gates are in tree;
defaults are off and the existing parity/golden suites are unchanged.

**Goal:** give the path side the reference's explicit budget model: separate
diffuse/glossy/specular depth budgets and a shaped Russian-roulette kill
probability, both as first-class knobs.

### Knobs (settings.cpp catalog, "Transport" section; form ranges are subsets of the plan ranges)

| channel | type | default | meaning |
|---|---|---|---|
| `maxDiffuseDepth` | int | `-1` | extra diffuse-bounce budget; `-1` inherits `maxDepth` unchanged |
| `maxGlossyDepth` | int | `-1` | budget for rough non-delta mirror lobes; `-1` inherits |
| `maxSpecularDepth` | int | `-1` | budget for delta specular/refraction events (glass state machine); `-1` inherits |
| `pathTerminationPower` | float/percent | `0` | RR shaping; `0` = off = today's behavior exactly |

### Semantics (one sentence each, both backends identical)

- Every bounce records its class: `b == 0` camera, delta specular/refraction
  events (the glass/Fresnel state machine, including the interior same-boundary
  path), rough-gather lobes vs. MIS-eligible Lambert. A class budget counts its
  own events; when the count reaches the budget, the *continuation* is
  suppressed, not the current vertex's direct light — matching the existing
  "final indirect vertex is gather-only" rule so `maxDepth = 1` stays a lit
  image.
- Budgets compose with `maxDepth`: a bounce stops when either the global depth
  or its class budget is exhausted. `-1` never tightens, so default-off is
  bit-identical (the counting costs one branch per class).
- Termination power, when > 0, replaces the implicit kill logic with a
  luminance-driven continuation probability `p = clamp(l^power, min, 1)`
  (min 0.05), consuming one extra `rng.unit()` draw at a fixed position
  (after NEE and emission, before BSDF sampling — see §1.3). A surviving path
  divides throughput by `p`; without that compensation roulette would darken
  the image instead of redistributing variance. Off takes no draw: the RNG
  stream and parity hold.

### ABI and code map

- `EnginePlan` (plan.h): `bounce_diffuse`, `bounce_glossy`,
  `bounce_specular` (int, −1 inherit), `path_termination_power` (double, 0
  off). `render.cpp` parses the four channels at the `maxDepth` block
  (currently ~line 742) with loud range failures, same style as `maxDepth`.
- `Frame` grows 384 → 416 B: one `int4 budgets` (x diffuse, y glossy, z
  specular, w reserved) plus one `float4 transport` (x RR power, yzw
  reserved). Both static_asserts (kernels.metal + device.mm GFrame) move to
  416 together; `entries.json` "Frame": 384 → 416;
  `shader_contract.h::kTransportFrameBytes` likewise. This is the first Frame
  growth since the original OV3 shrink; the tripwire pattern is the
  documented procedure.
- CPU oracle (`render.cpp` render path loop): class counting mirrors the
  kernel events exactly (glass state machine = specular class, MIS/legacy
  split = diffuse/glossy); the RR draw sits after the NEE block and before
  the BSDF-sample block, and the kernel gets the draw at the identical
  position in `render_sample`.
- Kill rule: terminated paths keep their accumulated `path` (no radiance is
  removed), matching "clamp the estimate, not the path" philosophy in
  `the external observation archive (09)` §1.3.

### Gates (add to gpu_parity / smoke, mirroring the OV3.5b style)

1. Defaults off: all existing goldens and parity numbers unchanged; new checks
   assert the four knobs' defaults reproduce `maxDepth`-only images exactly.
2. Budget behavior: a glass-heavy fixture with `maxSpecularDepth = 0`
   produces the no-glass image class (existence ratio and mean checks like the
   caustics v1 negative case); diffuse budget 1 on a Cornell-style fixture
   keeps direct light (the lit-image invariant).
3. RR power: enabling at 1.0 keeps the mean within the existing spectral
   parity envelope while variance increases — plus a deterministic seed
   doubling check so the draw insertion is regression-locked.
4. Spec-form checks: `KernelSettings` range failures are loud (maxDepth
   pattern), knob help text cites the examination (no vendor labels).

## 2. LT2 — voted photon focus (map-side refocus loop)

**Status:** landed 2026-11-02. The contract growth, producer/consumer kernels,
host plumbing, shell fields, stats, and gates are in tree. The CPU oracle still
ignores votes by design, so the default path is bit-identical and enabling LT2
is a documented GPU-only refocus bias.

**Goal:** add the examined vote→cast loop in the smallest estimator-safe form:
the path kernel *votes* for caustic-relevant receiver positions it cannot
resolve (post-delta Lambert vertices), and the photon kernel *steers its
parallel beams* (sun/directional/environment only) to cross voted positions
with probability = vote strength. Point/spot/area emission is untouched, so
the diffuse-ish photon population the gather depends on is never starved.

### ABI and storage (landed shape)

- `CausticParams` grows 32 → 48 B: `v2 = {voteStrength, voteCap,
  voteCapacity, reserved}` with both static_asserts, `entries.json`, and
  `kCausticParamsBytes` moving together (doc 36's hot-record precedent went
  through the same four-file agreement).
- Append-only bindings on both sides (no renumbering):
  - `TransportBinding::PhotonVotes = 26` and `PhotonVoteCount = 27`
    (count 26 → 28), the vote ring and its two-word atomic cursor.
  - `CausticTraceBinding::PhotonVotes = 17` and `PhotonVoteCount = 18`
    (count 17 → 19), the same buffers seen by the photon kernel.
  Both `check_binding_table` assignments and `entries.json` mirror the header.
- Ring record = `float4 position + uint seq + 3 × uint pad` (32 B because MSL
  rounds the 24-byte payload to its 16-byte alignment). The seq names the map
  generation that may consume the vote, so a stale slot is skipped, reusing
  the per-batch lifetime discipline of doc 36 §7.2.
- Capacity is `kPhotonVoteCapacity = 262144` slots. Word 0 of the count buffer
  is the per-batch slot cursor (host-reset before each transport batch); word 1
  is a render-lifetime attempt total, so production stays observable after the
  last batch. Overflow is early-out, never a wrap.

### Producer (path kernel, `render_sample`)

At a vertex where `use_mis` (the gather-eligible Lambert set) *and*
`after_diffuse && delta_since_diffuse` (the map's own deposit partition from
doc 36 §5.3), the vertex is a caustic-relevant receiver: when the local
`caustic_gather` returns exactly zero photons at the current radius, the
position votes (slot cursor write, capacity-gated). Voting only where the
gather misses keeps the map's de-dup honesty (no double estimate) and ties the
vote count to actual unresolved caustics.

### Consumer (photon kernel, `trace_caustic_photons`)

For parallel beams only (legacy sun, directional analytic, environment split —
the three classes that already emit from a scene-bounds start square): the aim
test is gated on `voteStrength > 0` before any draw, so default-off consumes no
RNG draw and the historical map stream is bit-identical. When enabled the test
draws after the emitter's default store-position draws, so only the enabled
stream diverges. With probability `min(voteStrength, voteCap)`, pick a random
valid vote slot (`seq` matches this batch's map seed, else skip = no aim), and
aim the beam origin at
`target − dir·(margin + jitter)` with a small tangential jitter bounded by the
gather radius, so the vote is a focus, not a pinpoint. Flux normalization is
unchanged (the beam still carries the same `sun_area / count` scale), so total
flux is not added; concentration rises. `voteCap` caps the *expected* aimed
share rather than maintaining a hard per-batch counter.

### Gates (landed)

1. Defaults off: vote strength 0 queues no votes and both buffers are bound
   with a zero count, so every existing golden and parity number is unchanged.
2. Enabled on the white-furnace vote fixture: the producer records attempts
   (`caustic_votes_total > 0`), the consumer changes the caustic transport
   (`mean_abs > 0` against the off image), and the furnace mean stays within
   the documented bias envelope — measured `0.501874` off vs `0.514523` on at
   the default cap (2026-11-02, 96×72, 8 spp, 16k photons, one sample per
   batch); the gate asserts `|mean − 0.5| < 0.04`. The same fixture at
   `voteCap = 1.0` measures `0.541049` (+7.8%), which is why the cap is
   documented as the bias bound rather than a pure variance knob. Deposits are
   not asserted to rise monotonically: aiming moves the same photon budget
   between receivers.
3. Ring safety: `voteCap = 0` leaves the photon stream bit-identical while the
   producer still records attempts; the per-batch cursor clamps to capacity
   and the stats report both the clamped cursor and the unbounded total.
4. CPU-oracle honesty: the CPU caustic path ignores votes and reports zero
   votes; the two images are bit-identical (bounded GPU variance delta, like
   rayConeFiltering).
5. Shell surface: the reference app exposes Vote strength and Vote cap in the
   caustics panel, forwards both through `SupervisorConfig`, and shows the
   lifetime vote total in the caustics status line.

## 3. LT3 — AI-light votes → owned by design 43 S1

Per-light importance voting over gathered radiance, with a per-pass weight
rebuild, is `design/43` S1 (already scoped: select_light weight table,
`P_AI_LIGHT_STRENGTH`-shaped knob, GPU reject or mirror decision pending).
When S1 lands it should reuse LT2's ring-buffer binding discipline (append
only, dummy-bound when off), but the storage and knob belong to doc 43. No
work in this slice duplicates it.

## 4. LT4+ — roadmap from the remaining examination facts (no order implied)

Each item below is a pointer, not a commitment; sequencing belongs to the
`TODO.md` queue and doc 34:

- **OV5/OSL v2 (design 29):** the phase-7 examination removes the LLVM blocker
  question — the reference itself runs OSL as serialize → in-house lower →
  opcode programs whose builtins are native GPU functions. Doc 29's
  "`.oso` → own IR → MSL" tier is therefore evidence-backed: port a
  *closed subset* (the carved ~337-opcode table is an inventory, not an
  obligation) using our own typed IR. The same rule applies to the native
  node-graph path: `ShaderProgram` is lowered to straight-line MSL with
  content-addressed names (`tp_surface_<hash>`), not interpreted by an opcode
  loop in `kernels.metal`. The capability fence (`getattribute` whitelist,
  literal-keys, baking messages) is the whole contract to adopt.
- **Spectral upgrade path:** the examination places spectral samples as core
  kernel state (4-sample pipeline feeding user OSL too, `-D_SPECTRUM_ARRAY_SIZE=4`
  build flag). Our `kDispersionBands` CPU/K path is the same idea with fixed
  bands; a width change is an ABI-break like LT1's Frame growth and needs the
  same four-file agreement.
- **Photon map follow-ups (doc 36 + `reference/photon-tracing-kernels/`):**
  stochastic one-photon-per-cell gather and inverse-radius collect via the
  hardware AS remain the ranked estimator/architecture upgrades; LT2's ring
  does not preempt them (it changes *where* beams go, those change *how*
  gather reads).
- **NRC suffix-training check (design 43 S2):** verify our warm-up/observe
  model against the examined suffix-radiance shape; a task note, not a slice.
- **Analytic spread "hardness" falloff:** the examined spread descriptors
  expose a cutoff-hardness falloff our spot penumbra smoothstep approximates;
  candidate NEE refinement, measured before adopting.
- **PMC:** recorded as an unverified direction only (the external observation archive (09) open
  questions); no teto slice until the blob census answers what it is.

## 5. Contract-change checklist (the four-file rule, per slice)

For every ABI-touching slice above (LT1 Frame, LT2 CausticParams + bindings):

1. `include/tetopath/shader_contract.h` — struct bytes constant + appended
   binding spec.
2. `src/gpu/entries.json` — matching sizes + bindings.
3. `src/gpu/kernels.metal` — struct + static_assert + consumer math.
4. `src/gpu/device.mm` — mirror struct + static_assert + fill + bind.
5. `tools/gen_metal_manifest.py` rerun (manifest check), metallib rebuild
   (Xcode `metal`/`metallib` toolchain, `DEVELOPER_DIR` per
   `the external reference archive (tetopath-engine.md)`), then `ctest`.

## Open questions

- RR draw position: after-NEE/before-BSDF keeps the RNG stream contiguous at
  the kill point, but a mid-loop draw changes per-bounce stream alignment for
  *surviving* paths too. Choose the position that keeps default-off
  bit-identical (no draw when off) and document the enabled divergence; the
  seed-doubling gate locks it.
- LT2 vote-slot contention: a vote slot per gather-miss may thrash the ring on
  dense fixtures; consider a per-threadgroup two-phase commit
  (vote-counter flush) only if the cap gate shows thrash. Not in v1.
- Should LT1's specular budget also cover the doc 36 glass state machine's
  *interior* same-boundary exits, or only explicit `is_transmissive` events?
  Proposal: count both (they are the same class of delta event), confirm
  against the fixture images before landing.
