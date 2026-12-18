# tetopath — actionable TODO

One-screen queue. Scope, contracts, and decisions live in the owning design
page (`design/32` for integration, `design/33` for import, `design/34` for the
render-core overhaul); this page only tracks order and status. Landed entries
stay as the record; **the open queue is this list, not the checkboxes below.**

## Open queue at a glance

Ordered; each line starts only when its scope/decision is written.

**Renderer polish (Phase C residual — resume here)**
1. **Viewport picker app wiring** — the PC8 core helper
   (`pick_white_point`) landed; clicking a render-view pixel to write the
   manual WhiteBalance `color` channel is the remaining piece.

**Then, in the existing queue order:** OV5
OSL runtime follow-ups → NV5+ app cutover → host-shader P6/P7 → polygon editor
P2–P7 → decision-gated I3/I5/I6/I7. Kernel/compiler landed logs are below.

## Kernel (top of queue)

OV0–OV3 and OV3.5 (v1, b, c) are verified; the remaining kernel work is the
overhaul. Do these in order, with interleaved measurements from
`tools/gpu_bench.sh`:

- [x] **OV2 — fused-loop state and scheduling** (2026-10-28): `Hit` 112 → 80 B
      with on-demand object-space/rounded-edge derivation, no 128 B
      `TriShade`/`Light` copies, scheduling overrides (`--tg`,
      `--spp-per-pass`), and an interleaved sweep artifact
      (`bench/tetopath_results/2026-10-28-ov2/`). No new dispatch default was
      adopted; images and golden software hashes unchanged. Detail: `design/34`
      §4.0a, §4 OV2.
- [x] **OV3 — light buffer + NEE/MIS** (2026-10-29): `Frame` 2432 → 384 B and
      `lights[16]` removed; device `Light` records (144 B) at binding 16 plus a
      triangle→table map at 17; host CDF over analytic + emissive-triangle
      lights; inline NEE/MIS for analytic, area, emissive, and environment
      light; last bounce gather-only. `direct_mode` 0/1/2 = BSDF-only /
      NEE-only / MIS, default MIS. N = 1, 2, 4, 8, 16, 32 equal-power fixture
      and emissive/env convergence cases in `gpu_parity` (811 checks). Golden
      software hashes reset on purpose; pre-OV3 baseline in `design/34` §4.0b.
      No timing claim yet.
- [x] **OV3.5 — dispersion and Fresnel refractive-index caustics**
      (2026-10-30, v1): opt-in caustic photon map on the CPU oracle and
      `trace_caustic_photons` on Metal; emitters from the OV3 table plus the
      legacy sun, deposits only after a delta event on a Lambert receiver,
      explicit emitter de-duplication, CLI/app knobs, and stats.
      `gpu_parity` is 908 checks (existence ratio 2.007, CPU/Metal mean
      0.000001 at 4096, no-glass/no-receiver bit-identical, Abbe dispersion,
      software determinism); golden hashes unchanged because the default is
      off. Bench: `bench/tetopath_results/2026-10-29-ov35/`. Environment/sky
      photons and the furnace energy gate are deferred to OV3.5b. Detail:
      `design/36-refractive-caustics.md` §0, `design/34` §4.0e.
- [x] **OV3.5b — environment photons + energy gate** (2026-11-02): the map
      emits from the sky/HDRI at the fixed 0.25 share (whole budget when it is
      the only emitter), suppresses the environment gather only when it stored
      that transport, and reports `caustic_environment_photons`. `gpu_parity`
      is 945 checks: white-furnace energy, CPU/Metal furnace parity
      (mean 0.000006), direct-only de-dup (no pixel loses light), plus the v1
      existence/parity/dispersion/determinism cases. The radius sweep is
      `bench/tetopath_results/2026-11-02-ov35b/`; the default stays `0.004`.
      Detail: `design/36` §0.1, `design/34` §4.0f.
- [x] **OV3.5c — per-batch caustic map lifetime** (2026-11-02): Metal rebuilds
      the map before every progressive batch on the in-order queue, seeded from
      `sample_offset + pass_index * spp_per_pass`; pass 0 keeps the CPU oracle's
      seed. Stats report the last batch's map GPU time and deposit count;
      `caustic_reused` stays false. The hot `Photon` record drops the unused
      incoming direction (48 → 32 B) across the kernel, host mirror, manifest,
      and `kCausticPhotonBytes`. `gpu_parity` is 952 checks, including the
      new `spp_per_pass = 4` vs `1` lifetime case (mean-abs diff
      `0.10499574`, both finite and deposit > 0, same bucket count). Default-off
      goldens are unchanged. Detail: `design/36` §0.2/§7.2, `design/34` §4.0g.
      Next photon follow-ups are ranked in
      `the external reference archive (photon-tracing-kernels)/` (emitter CDF, stochastic gather,
      tiled/photon-AS gather).
- [x] **OV4a — function-constant specialization** (2026-10-29): the five
      validated feature bits (AOV geometry/surface, adaptive, images, mesh BVH)
      are `[[function_constant]]` variants; the PSO registry is keyed by
      `ShaderKey::hash()`; per-entry variant cap (32), compile-ms stats, and
      per-PSO threadgroup shapes. Unused feature bits per entry are rejected.
      Contract version 3. Detail: `design/34` §4.0c, `design/21` K4.
- [x] **OV4b — hardware texture sampling** (2026-10-29): images upload as
      mipmapped `RGBA32Float` `MTLTexture`s behind a tier-1 `ImageTextures`
      argument buffer (transport 14 / caustic 11, cap 64); the CPU manual
      bilinear path stays the oracle and the filtering delta is a bounded
      parity case (mean `0.000371`, max `0.068`, big `0.0000%`). The decoded
      pixel hash retains the chain, and `image_upload_ms` / `image_bytes` /
      `images_reused` are reported. Contract version 4. Bench:
      `bench/tetopath_results/2026-10-29-ov4b/`. Detail: `design/34` §4.0d,
      `design/13` §6–§7.
- [x] **OV6 — display handoff** (`design/34` §4.0h, 2026-11-03): the
      `KernelSettings` tail runs in the shell command buffer from a device
      snapshot. GPU post layers landed with PF6/PF8 (`design/64`); remaining
      OV6 work is region rendering and GPU AOV resolve only if the publish path
      is still host-bound; denoise
      stays outside the gate until it is in scope.
- [x] **PF0 — post chain order** (2026-11-08, `design/64` §PF0): the
      decomp-verified device chain runs the energy family before chromatic
      aberration, so `ChromaAberration` moved after `LensFlare` (with reserved
      `Bloom`/`Glare` slots between `Clamp` and CA). No-CA and CA-only scenes
      are byte-identical; only a combined flare+CA scene changes, and
      `post_smoke` pins the flare-then-CA composition plus the old order as an
      observable A/B.
- [x] **PF1 — normalized knob contracts** (2026-11-08, `design/64` §PF1):
      `ChromaAberration.amount` is a normalized 0..1 corner-distance split
      (default 0.10), and `LensFlare` adopts `strength` (0..1) plus
      `minBrightness` (post-exposure luminance floor). The Rust channel
      schemas and Post palette follow. `post_smoke` pins the CA corner-reach
      mapping, split monotonicity, and the exposure-vs-threshold A/B.
- [x] **PF2 — bloom mip pyramid** (2026-11-08, `design/64` §PF2): a `Bloom`
      item with normalized `power`, the recorded spread pair, spectral tint,
      post-exposure `minBrightness`, and `scaleWithFilmSize`. The CPU chain is
      quarter-res bright pass → halving mips → power-normalized accumulate →
      add before flare. Workspace accounting covers the mip chain and reserves
      the PF3 glare intermediates. `post_smoke` pins identity, the
      `power × source` energy bound, spectral determinism, the 1024× default
      pair, and the on/off 2× spread parity.
- [x] **PF3 — glare streak rays** (2026-11-08, `design/64` §PF3): a `Glare`
      item with normalized `power`, `rayAmount`, `angle`, `angleBlur` and the
      shared bloom knobs. Rays are spaced `angle + 180°·k/N`; each level is a
      directional line blur fed through the shared mip ladder, accumulated at
      quarter res and added before CA. Contributions are
      `power / (levels · rayAmount)`, so the energy bound is ray-count
      independent. The Rust schema, Post palette, mrx export and live
      classification follow. `post_smoke` pins identity, determinism,
      horizontal/vertical anisotropy, fan widening, the energy bound at 1 and
      11 rays, and the 180/11 spacing helper.
- [x] **PF4 — lens-flare rebuild** (2026-11-08, `design/64` §PF4): `LensFlare`
      gains `extent` and reads the render camera's aperture. The CPU layer
      keeps the PF1 post-exposure bright pass, builds a capped bright-source
      list for a blade-shaped, energy-normalized primary, and warps the bright
      field into four signed extent-controlled ghosts. Energy is split 40%
      ghosts / 60% primaries, so `Σ ghosts + primary ≤ strength × source` at
      any extent. The Rust schema, Post palette and mrx export follow.
      `post_smoke` pins the aperture silhouette (circle, blades, rotation,
      roundedness, aspect), the energy bound, extent monotonicity, the
      circle-vs-blade primary, and aperture parse parity.
- [x] **PF5 — CA mask pin** (2026-11-08, `design/64` §PF5): `ChromaAberration`
      keeps the PF1 normalized two-tap split and adds the observed `texture`
      pin as a `mask` graph input. A link resolves a procedural texture sampled
      in screen UV and scales the split per pixel; the inline `mask` channel
      (0..1, default 1.0) is the uniform fallback. White/1.0 is bit-identical;
      image masks fail loudly. The nodegraph pin, Rust schema, Post palette and
      mrx export follow. `post_smoke` pins identity, fractional and black
      masks, the checker-mask spatial variation, and the image-mask error.
- [x] **PF6 — GPU residency on the display hook** (2026-11-09, `design/64`
      §PF6): `DisplayFrame` grows to 320 B with the 12-level chain table and
      effect knobs; ten `post_*` entries run bloom → flare → glare → CA on one
      shared chain buffer before the `display_film` exposure/display/dither
      tail. The CPU chain stays the oracle and fallback; denoise, hot pixels,
      clamp, and CA with a linked texture mask stay host-only. The four-file
      bump is checked by `shader_contract_smoke`; `display_hook_smoke` gates
      the ≤ 1 LSB mirror, the chain-vs-tail finite difference, and the
      byte-identical no-pyramid path. `gpu_parity` is unchanged and passes.
- [x] **PF7 — postfx completion extras** (2026-11-09, `design/64` §PF7): full
      `scaleWithFilmSize` shift compensation (spectral phase in log2 mip units,
      `log2(len/1000)` added while film-relative, mirrored in the device hue
      field) and the `Vignette` layer in the CA-adjacent slot with a 1/255 gain
      floor. Host-only for now; `post_smoke` gates the 2× A/B and the
      strength/floor cases.
- [x] **PF8 — GPU completion: vignette + CA mask pin** (2026-11-09,
      `design/64` §PF8): contract v14 adds `post_vignette` and the optional
      `PostBinding::Mask` Texture record to the shared post-chain bindings.
      `DisplayFrame` stays 320 B (the reserved lane becomes
      `vignette_strength`); the vignette gain runs in place after CA, and
      `post_chroma` evaluates constant/checker/noise/scratches masks in screen
      UV through the CPU-mirrored helper. `gpu_display_eligible` keeps only
      denoise, hot pixels and clamp on the host path. `display_hook_smoke` adds
      the Vignette chain case and constant/value-noise mask parity; the
      disabled-layer path stays byte-identical and `gpu_parity` is unchanged.
- [x] **PC1 — imager spatial filters: blur + sharpen** (2026-11-09,
      `design/14` §5): `Blur` sits after `Clamp` and before the energy family
      as a separable Gaussian on linear light (`sigma` 0..64, `maxRadius`
      0..128 with 0 = auto `ceil(3·sigma)`, clamped edges, additive identity at
      `sigma = 0`). `Sharpen` closes the linear chain after `Vignette` as an
      unsharp mask (`amount` 0..1, `sigma` 0.01..64, absolute `threshold` gate,
      non-negative result, identity at `amount = 0`). Both are host-only on
      `apply_post`; `gpu_display_eligible` rejects them so the PF8 device chain
      stays byte-identical when they are absent. Rust schemas, Post palette and
      mrx export follow; `post_smoke` pins the kernel contract
      (radius/truncation, symmetry, energy, constant-frame preservation, step
      contrast, threshold suppression) plus parse/default/duplicate/range
      gates. Residual Phase C work: white balance auto/picker and the
      control-point RGB/hue curves.
- [x] **PC2 — grading layers: white balance + curve** (2026-11-09,
      `design/14` §5): `WhiteBalance` follows `Sharpen` and takes the manual
      linear-light white point (`color`); the chosen color maps exactly to
      `(1,1,1)` and a white point is the identity. `Curve` follows it with
      exposure (stops), a linear-light contrast slope around middle grey,
      Rec.709 saturation, and a per-channel power curve (`rgbCurve`); every
      default is an exact identity and negative radiance is clamped per stage.
      Both layers are host-only on `apply_post`; `gpu_display_eligible`
      rejects them, so the PF8 device chain is byte-identical when they are
      absent. Rust schemas, Post palette and mrx Vec3 export follow;
      `post_smoke` pins the gain/stop/contrast/saturation/gamma helpers,
      parse/default/duplicate/range gates, bit-identical defaults, and the
      white-point/step-edge pixel cases. Residual Phase C work: white balance
      auto and viewport picker, and the control-point RGB/hue curves.
- [x] **PC3 — `.cube` LUT layer** (2026-11-09, `design/14` §5): `Lut` follows
      `Curve` and before exposure/tonemap. The host reader accepts the
      Resolve/Iridas text form (`TITLE`, `DOMAIN_MIN`/`DOMAIN_MAX`, and
      `LUT_1D_SIZE`/`LUT_3D_SIZE` with red-fastest 3D entries), interpolates
      linearly/trilinearly inside the declared domain, and rejects malformed
      files by path and line. Sizes are capped, entries must be finite, and
      `amount` blends the table with the source; `amount = 0` is a bit-exact
      identity. The file is parsed once per settings build and the layer is
      host-only (`gpu_display_eligible` rejects `lut`), so the PF8 device chain
      is byte-identical when absent. Rust schema, Post palette and mrx string
      export follow; `post_smoke` pins 1D/3D interpolation, domain mapping,
      reader rejections, duplicate/missing/range gates, amount-0 identity, and
      the 0/2 ramp pixel case.
- [x] **Phase C paused after PC3** (2026-11-09): paused to work on the OSL/MSL
      compiler (`design/osomsl.md`). **Resumed 2026-12-08 with PC4 (`Fog`),
      PC5 (display variants), PC6 (firefly clamp) and PC7 (fog height
      falloff)**; PC1–PC7 and their gates stay landed. Remaining at that
      point: white-balance auto/picker and the control-point RGB/hue curve
      (landed as PC8 below).
- [x] **PC5 — display variants** (2026-12-08, `design/14` §5): `sRGB709` (exact
      piecewise IEC), `Filmic` (Hable fit, W = 11.2) and `AgX` (published
      transform with Rec.2020 inset/outset and the default contrast curve) join
      `Linear`/`sRGB`/`ACES`. Host-only: `gpu_display_eligible` refuses the
      device `display_film` handoff so no transform is silently substituted;
      CLI, settings enum and the app display cycle accept all six names.
      `post_smoke` pins canonical parsing, per-transform anchors and
      monotonicity; `settings_smoke` pins the enum options; `supervisor_smoke`
      pins the host-only handoff gate. Device mirroring is a later slice.
- [x] **PC4 — depth-aware `Fog` v1** (2026-12-08, `design/14` §5): linear-light
      distance fog after `Lut`, reading the display stage's depth guide.
      `T = exp(-density · max(0, depth - start))`, film blended toward the
      in-scatter `color`; a depth-0 background pixel is unfogged. Disabled,
      `density = 0`, and a missing/mismatched guide are exact identities, with
      the last named in the post status. Host-only (`gpu_display_eligible`
      rejects it), and the supervisor requests the depth AOV for Fog even when
      denoise is off; the live file-save path refuses a Fog frame without a
      depth pass instead of shipping a no-op. `post_smoke` pins
      parse/default/duplicate/range gates, the background rule, distance
      monotonicity, the color blend and the named identities; `outstage_smoke`
      pins the depth requirement and the TGA output. Height falloff waits for a
      world-position plane.
- [x] **PC6 — transport firefly clamp** (2026-12-08, `design/14` §5,
      `design/22`): `KernelSettings.clampFirefly` is an absolute Rec.709
      luminance ceiling applied once per completed path sample, after the
      volume composite and before the finite guard; RGB is scaled by the same
      factor so hue is preserved. It is deliberately distinct from `giClamp`,
      which bounds each indirect per-channel contribution. The value rides the
      reserved `Frame.transport.w` lane, so the Frame layout and contract
      version are unchanged. `0` disables it and is bit-identical; the knob is
      opt-in until the doc-22 equal-time measurement lands. `settings_smoke`
      pins the catalog default/range/reset; `gpu_parity` pins the off identity,
      CPU/Metal parity, the threshold-bound mean envelope, and mean
      monotonicity in the threshold.
- [x] **PC7 — fog height falloff** (2026-12-08, `design/14` §5): a host-resolved
      `position` AOV (primary hit world position reconstructed from the depth
      plane and camera basis, exactly like `motion`) supplies the height that
      `Fog` was missing. `height` is the world-Y base and `heightFalloff > 0`
      scales the distance fog by `exp(-(hitY - height) / H)`; `0` is the exact
      PC4 distance identity and a missing position plane is a named identity,
      not a screen-space guess. The supervisor requests `position` whenever
      height falloff is on (depth is already requested), `outstage` refuses a
      height-fogged frame without it, and `gpu_display_eligible` still rejects
      Fog so the device chain stays byte-identical when absent. `post_smoke`
      pins parse/range/default gates, height monotonicity at equal depth, the
      falloff-0 identity and the missing-plane status; `aov_smoke` and
      `gpu_parity` pin the host-resolved plane and CPU/Metal parity.
- [x] **PC8 — imager authoring surface** (2026-12-09, `design/14` §5,
      `design/05` §2/§3): `WhiteBalance` gains `mode = manual|auto` (default
      manual = PC2 behaviour) and `strength` 0..1. Auto is a grey-world
      estimate over the film at the WhiteBalance slot: channel means map to
      their Rec.709 luma (brightness preserved), gains raised to `strength`;
      a neutral/zero frame is a named identity in
      `PostWorkspace::white_balance_status`. `pick_white_point` is the core
      picker seam (neighbourhood average → manual `color`); the viewport
      app wiring remains open. `Curve` gains control-point string channels
      `points` (master), `redPoints`/`greenPoints`/`bluePoints`, and
      `huePoints` (hue degrees → shift degrees): `"x,y x,y ..."` text, ≤32
      points, strictly increasing x, piecewise-linear with flat
      extrapolation, empty = identity, running after saturation and before
      the `rgbCurve` power; the hue shift uses a scale-free HSL walk so HDR
      scale and achromatic pixels are preserved. Both layers stay host-only
      (`gpu_display_eligible` already rejects them), so the device chain is
      byte-identical when absent. `post_smoke` pins auto gains/strength and
      named identities, picker clipping/degenerates, point parse/range/
      monotonicity/cap gates, curve evaluation, hue rotation/round-trip,
      and bit-identical defaults.
- [x] **LT1 — path-budget control** (2026-11-02): `maxDiffuseDepth`,
      `maxGlossyDepth`, `maxSpecularDepth` (`-1` inherits `maxDepth`) and
      `pathTerminationPower`. `Frame` grew 384 → 416 B through the four-file
      contract rule (`shader_contract.h`, `entries.json`, `kernels.metal`,
      `device.mm`) and the manifest was regenerated. The CPU oracle mirrors
      the kernel event classes and the RR draw position; terminating paths
      divide throughput by `p` so roulette redistributes variance instead of
      darkening. Gates: explicit defaults are bit-identical,
      `maxSpecularDepth = 0` removes the glass chain, and an RR-enabled glass
      case is CPU/GPU-parity checked with an energy envelope
      (`gpu_parity.cpp`, `settings_smoke.cpp`).
- [x] **LT2 — voted photon focus** (2026-11-02): the path kernel queues
      gather-miss post-delta Lambert receivers in a 262,144-slot vote ring
      (`TransportBinding::PhotonVotes/PhotonVoteCount = 26/27` appended;
      `CausticTraceBinding::PhotonVotes/PhotonVoteCount = 17/18`); the photon
      kernel aims sun/directional/environment beams at sampled votes with
      probability `min(voteStrength, voteCap)`, preserving flux normalization
      (documented importance-refocus bias). `CausticParams` grew 32 → 48 B
      (`v2`), the vote record is 32 B, and `Photon` stayed at its OV3.5c 32 B.
      Per-batch cursor plus lifetime attempt total are reported as
      `caustic_votes`/`caustic_votes_total`. Gates: default-off is
      bit-identical, enabled changes the caustic transport while holding the
      furnace energy envelope, `voteCap = 0` is stream-identical while the
      producer still counts, and the CPU oracle ignores votes
      bit-identically (`gpu_parity` 989 checks). The reference shell exposes
      Vote strength/cap and shows the lifetime total. Detail: `design/58` §2.
- [x] **LT3 — AI-light votes** (`design/43` S1, unchanged owner): per-light
      importance votes over gathered radiance; LT2's append-only binding
      discipline reused via the consolidated argument buffer (ids 71/72).
      2026-12-08: **S1a landed** — portable bounded `(light, qlum)` vote ring,
      float EMA + prefix-sum CDF (`include/tetopath/light_votes.h`), observed
      NEE-contribution metric, three knobs (`light.sampling` default `uniform`,
      `light.ai_update`, `light.ai_update_strength`), CPU oracle update between
      the 4-spp warm-up and the query phase, `RenderStats` counters, and the
      `lighting_smoke` unit/threshold/render gates. Default `uniform` is
      byte-identical and scenes below 16 lights are identical in both modes.
      2026-12-12: **S1b landed** — Metal transport ring writes after NEE, the
      host folds each batch's ring into the EMA and rebuilds the CDF between
      serialized batches (no separate update kernel: the resolve+wait per
      `ai` pass is the synchronization point; `design/43` §4.4 S1b note),
      repeated rebuilds each `kLightVoteBatchSpp` batch while
      `light.ai_update` is on and a freeze after the first rebuild with it
      off, CLI `bench`/`render` no longer force `ai` to the CPU oracle, and
      `gpu_parity` ai gates at 8 spp (one rebuild), 16 spp (three, both
      transports) and frozen. Detail: `design/43` §4.4.
- [ ] **OV5 — OSL runtime** (deferred to last, after OV6; `design/29`,
      `design/34` §4 OV5): linked MSL, closure packet, SDF fast path, fused
      Stage A; a wavefront shade queue only for a measured `trace()` case.
      2026-11-02 note: the 2026.6 kit examination (`the external observation archive (09)` §4)
      removes the LLVM question — the reference lowers serialized OSL to
      native GPU programs with stable symbols, so `design/29`'s
      serialize → own IR → MSL tier is evidence-backed. Our path generates
      straight-line MSL (no interpreter/opcode VM); see `design/58` §4 and
      `design/29` §2.4.
      Slice order and gates: repository-root `docs/design/29-osl-gpu-compiler.md`.
      2026-11-10 note: the Stage B **compiler** is no longer deferred — O5/B1
      landed `osl_closure_<hash>`, the 400 B `ClosurePacket` and the
      `osl_closure_smoke` GPU probe without touching the integrator. B2a then
      landed the plan `closure` role and the visible-function-table dispatch
      probe (`gpu_osl_closure_dispatch_eval`); a Material link is still a
      named refusal until the runtime dispatch is wired. B2b1 reflected the
      compile-time closure type set (`closure_type_mask`, `closure_types`) so
      the runtime can reject unhandleable lobe sets before rendering. B2b2a
      landed the first transport path: `closure_flag_mask` reflection, a
      closure-role visible-function table, one 400-byte packet per internal
      pixel, a host-read status word that fails a dropped/unsupported lobe by
      program name, and emission/holdout/thin-wall pass-through integration;
      the plan refuses the remaining lobe/flag sets by name. B2b2b added the
      diffuse lobe: summed diffuse slots are a Lambert albedo, so the transport
      reuses the fixed cosine path (sampling/PDF/NEE/MIS parity by
      construction) and `osl_closure_smoke` requires bit-identical pixels
      against a fixed Lambert control; mixed diffuse+thin-wall packets and
      closure materials with authored fixed layers are named refusals. B2b2c
      added the isotropic ggx microfacet reflection: it reuses the fixed metal
      path with `albedo = schlick_f0(eta)` and `roughness = sqrt(alpha)`, so the
      gate requires bit-identical pixels against a fixed metal control;
      anisotropic (superseded by B2b13), zero-alpha and transmissive
      microfacet slots and multi-sampled mixtures are named transport
      refusals at that stage. B2b3 added the delta
      mirror: `reflection(N, eta)` reflects the one possible direction and
      applies a Schlick Fresnel weight, gated against the analytic
      `sky * schlick_f0(eta)` result (including additive mirrors); a
      delta+diffuse packet is a mixture refusal. B2b4 added delta refraction:
      `refraction(N, eta)` alone refracts (Snell) with weight `1 - F`, and a
      `reflection`+`refraction` pair with one ior is sampled as a Fresnel
      reflect/refract branch, gated against `ground * (1 - F)` and the frame
      mean `F*sky + (1-F)*ground`; mixed iors are a named refusal (reason 9).
      B2b5 added the additive sheen layer: `sheen_bsdf` maps onto the fixed
      sheen fields, so sheen-only, diffuse+sheen and metal+sheen packets reuse
      the fixed sampling/NEE path, gated bit-for-bit against fixed materials
      with the same layer; two sheen roughnesses are a mixture refusal. B2b6
      added the diffuse+microfacet per-lane mixture: pick diffuse by
      luminance else GGX, divide the summed BRDF by the two-lobe density, and
      use that density for NEE/emission MIS; a zero-weight half falls back to
      the fixed single-lobe path, gated bit-for-bit, and sun-only NEE plus a
      constant-sky quadrature gate pin the estimator. B2b7 added the
      diffuse+scalar-F0 microfacet+sheen reduction: an untinted F0 makes the
      packet exactly the fixed `Specular` model (scalar specular F0, diffuse
      albedo, additive sheen), so the transport routes it there and the gate
      requires bit-identical pixels against a fixed Specular control. B2b8
      added the coloured-F0 three-layer case: with no fixed model, the packet
      rides the B2b6 mixture and the additive sheen term is folded into the
      summed BRDF (the diffuse+GGX density already covers the hemisphere), so
      no third strategy is needed; the gate pins sun-only NEE and a
      constant-sky quadrature with a tilted view. B2b9 extended the shared
      Stage A texture runtime to the closure role: `texture`/`gettextureinfo`
      now bind through the same nested `OslTextureTable` and the plan records
      the same `textures` entries, gated by a closure that samples
      `texture_grid.ppm` at constant texel centres and must match a fixed
      Lambert material tinted with that texel. B2b10 added the multi-lobe
      finite mixture: any number of diffuse/microfacet/sheen lobes are sampled
      pick-one, the summed BRDF is divided by the summed mixture density, and
      that density is the NEE/emission MIS pdf; the single-microfacet fast
      paths stay in place, and the gate pins sun-only NEE plus a constant-sky
      quadrature within 1% at `spp = 8192`. B2b11 added the thin-wall +
      finite-lobe discrete/continuous mixture: the straight-through branch is
      taken with probability `1 - cont_scale`, the continuous density is
      scaled by `cont_scale` for NEE and the emission gather, and the gate
      pins sun-NEE diffuse parity plus a constant-sky mean equal to the
      diffuse quadrature plus the transmitted sky within 1% (thin-wall +
      sheen-only stays a named refusal). B2b12 extended that estimator to
      delta reflection/refraction mixed with a finite lobe: the discrete
      branch is taken with probability `1 - cont_scale`, its Fresnel weight is
      divided by that probability, and the continuous branch keeps
      `cont_scale * pdf`; the delta selection weight is the tint luminance. A
      mixed delta+finite packet is no longer a delta event, so the continuous
      branch still runs NEE and environment MIS, and the gate pins
      `reflection`+diffuse and `refraction`+diffuse sun-NEE plus a
      constant-sky mean equal to the diffuse quadrature plus the delta weight
      within 1%. B2b13 added the anisotropic ggx microfacet: `xalpha !=
      yalpha` uses an anisotropic NDF with height-correlated Smith
      masking-shadowing and joins the finite-lobe estimator, with the tangent
      azimuth in `slot.a.w` relative to the hit's UV frame (Duff frame when
      there is none); the 4-arg isotropic form keeps the fixed metal path
      bit-for-bit. The gate pins sun-NEE analytic parity, a constant-sky
      quadrature within 1% at `spp = 8192`, and different images for two
      orthogonal tangents. B2b14 added the rough transmissive ggx microfacet:
      `refract=1` is a transmission-only lobe and `refract=2` adds its
      reflection half; the transmission joins the finite-lobe estimator as a
      lower-hemisphere branch sampled with OSL's VNDF micro-normal routine,
      anisotropic D/Lambda, height-correlated Smith masking-shadowing and the
      exact dielectric Fresnel transmission term, with `osl_finite_pdf`
      split by `trans_scale`/`reflection_scale`. The gate pins a
      transmission-only constant-sky quadrature within 1%, a `refract=2`
      reflection+transmission quadrature, and different horizon-lit images
      for two orthogonal tangents. B2b15 added the reflection-only dielectric
      coat: `dielectric_bsdf` with a compile-time-zero transmission tint is a
      type-5 coat slot with Schlick Fresnel and
      `F0 = reflection_tint * schlick_f0(ior)`, fed to the same
      `osl_add_reflection_lobe` as a `refract == 0` microfacet so an isotropic
      scalar-F0 coat keeps the fixed metal path bit-for-bit and a diffuse+coat
      packet rides the B2b6/B2b10 mixture; an anisotropic coat takes the B2b13
      model. The gate pins sun-NEE against the analytic coat BRDF,
      bit-identical fixed-metal parity, a diffuse+coat NEE plus constant-sky
      quadrature within 1%, and different images for two orthogonal tangents;
      a non-`ggx` distribution, a nonzero transmission tint or a short
      signature is a named refusal. B2b16 added closure transparency in shadow
      rays: a program whose compile-time type set is exactly thin-wall
      transmission is fully transparent, so `PlanMaterial::osl_shadow_transparent`
      makes `plan_material_blocks_shadow` return false and `Material.shader.w`
      carries the same bit to the Metal gate. Shadow rays pass with the fixed
      path's binary `fakeShadows` semantics (no tint attenuation yet); a
      partial mix still blocks. The gate requires a thin-wall-only occluder to
      leave the ground's sun shadow equal to the no-occluder render while an
      opaque or `diffuse+transparent` occluder shadows it to black. B2b17
      completed per-lane count masking: `ClosurePacket.count` is per lane, so
      `integrate_osl_closure` loops each lane to its own clamped count and the
      hardware masks the inactive lanes; the emitter zero-initialises every
      closure temp, so a skipped branch leaves an empty packet. The gate
      branches on `P.x` to emit diffuse alone on one half of a plane and
      diffuse+microfacet on the other, checks the packet probe reports count
      1 vs 2 per lane, and requires each half to be bit-identical to its
      uniform-count control. B2b18 lets thin-wall transmission and a delta
      reflection/refraction coexist: the non-continuous probability is split
      by luminance between the two discrete strategies and one draw selects
      continuous, thin-wall or delta; a pure thin+delta packet is the
      degenerate two-way split with zero NEE. The thin-wall+delta refusal is
      removed, while the thin+transmissive-microfacet and sheen-only
      combinations stay named refusals. That closes the named Stage B
      transport slices; the fused loop stays default until the measured
      divergence experiment (doc 30 E3). The compiler work is
      deliberately incremental and does not create a second shading backend:
      it emits MSL and links through the same visible-function table.
      2026-11-12 note (O6): the real-world corpus classification landed.
      `tools/osl_compat.py` writes the feature inventory plus a per-shader
      lowering result, `tests/osl_compat.sh` gates it against
      `tests/osl/compat_baseline.json`, and `tools/build_osl_toolchain.sh`
      reproduces the pinned 1.15.3.0 `oslc`/`oslinfo` out-of-tree from the
      vendored source. MaterialX contributes 7 standalone shaders + 93
      generator fragments; the opt-in `library/osl` root adds 11 shaders.
      Lowering before the pattern role stood at 12/18 standalone shaders (4
      `sdf` plus MaterialX
      `constant_color`, `constant_color4`, `constant_vector2`,
      `constant_vector4`, `closure_passthrough`, `envmap` and
      `raytype_background`, plus `library/osl/MAGaborCloth/MAGaborNoise`). Six
      promotions landed: the Stage B closure role accepts the global `Ci` as
      the implicit closure output; `.oso` jump targets are global instruction
      indices, so parameter default sections before `___main___` are offset
      correctly (this promotes `MABarbWire` and corrects `MAChainLink`,
      `MRMandelbrot` and `SAMandelbrot`, which had been accepted with the op
      after an `if` inside the then block); dotted struct parameter transport
      emits `Cin.rgb`/`Cin.a` fields in declaration order; closure input
      parameters ride one 400-byte packet in the constant block; string
      parameters bind texture/environment filenames (resolved by the plan,
      kept outside the value-independent program hash) with `background()`
      mapped to emission; and the camera `raytype()` bit rides the 32nd hit
      lane, with primary rays setting it and secondary rays empty. The queue
      continues with filtered gabor and the remaining renderer services.
      2026-11-12 note (O2 gabor): unfiltered gabor noise landed.
      `noise("gabor", …)`/`pnoise("gabor", …)` and the legacy
      `gabornoise`/`gaborpnoise` opcodes lower in 1D–4D, scalar and triple
      results, with runtime `anisotropic`, `direction`, `bandwidth` and
      `impulses`; the MSL runtime transcribes OSL 1.15.3.0's non-SIMD
      `gabornoise.cpp` (`fast_rng`, Poisson impulses, 3×3×3 cell grid,
      empirical scale). `osl_noise_smoke` grew from 8128 to 9128 checks with
      a scalar/vector generated matrix, periodic and anisotropic/hybrid
      cases, statistical invariants and the denser diagnostics. OSL's default
      `do_filter=1` still needs P's screen derivatives and the 2D
      kernel-filter setup, so it is a named refusal that asks for
      `"do_filter", 0`. MaterialX has no gabor shader; the opt-in
      `library/osl/MAGaborCloth/MAGaborNoise.osl` still needs filtered gabor
      at this point and lowers once the next note lands.
      2026-11-12 note (O2 filtered gabor): OSL's default `do_filter=1`
      landed. The emitter derives `dPdx`/`dPdy` from the coordinate operands
      through the O3 differential tree (`P`/`u`/`v` globals, or the scalar
      1D/2D forms extended to 3D) and accepts a constant or runtime
      `do_filter`; the MSL runtime transcribes `gabor_setup_filter`,
      `slice_gabor_kernel_3d` and `filter_gabor_kernel_2d`, including
      OSL's fallback when the derivative frame is degenerate or the filter
      determinant is tiny. `osl_noise_smoke` grew from 9128 to 9130 checks:
      the generated matrix now mixes filtered and unfiltered cases over
      1D-4D scalar/vector, periodic and anisotropic/hybrid options, and a
      delta guard asserts that filtering materially changes the result. The
      opt-in `library/osl/MAGaborCloth/MAGaborNoise.osl` now lowers as `sdf`,
      taking that root to 12/18; the committed MaterialX corpus has no gabor
      shader.
      2026-11-12 note (O2 texture3d): the `.tvox` volume container landed.
      `PlanImage.depth` and `load_volume` decode an explicit little-endian
      z-slice-major RGBA float table; `texture3d` plan resolution uploads a
      real `MTLTextureType3D` through the transport table (2D/environment stay
      on `load_image`). A 2D image in a `texture3d` slot and a volume in a 2D
      slot are named plan refusals. `osl_texture_smoke` covers volume intake,
      plan resolution and the 3D `gettextureinfo` extent;
      `osl_shader_plan_smoke` renders a 3D-textured material and checks it
      changes pixels. Detail: `design/13` §2.
      2026-11-12 note (O2 gettextureinfo): the metadata query grew beyond
      `resolution`/`channels`. `exists` follows OSL/OIIO's special case and
      always succeeds (0 for an absent or unreadable file); `subimages` and
      `miplevels` fold the single loaded subimage/level; `datawindow` and
      `displaywindow` fold `int[4]` (xmin, ymin, xmax, ymax) or `int[6]`
      (xmin, ymin, zmin, xmax, ymax, zmax), with a zero z range for 2D images
      and the volume depth for `.tvox`. Other datanames (string, matrix and
      average-colour forms) remain named errors. Every query stays
      compile-time, folds to literals and adds no texture binding;
      `osl_texture_smoke` covers the new values and their type errors.
      2026-11-12 note (O2 attributes): the closed attribute service landed.
      `getattribute(name, data)` answers `"osl:version"` (pinned 1.15.3 →
      `11503`) and the standard `"s"`/`"t"` userdata from the hit's `u`/`v`,
      with OSL's type-exact protocol: a mismatched destination or an absent
      renderer name returns `0` and leaves the destination untouched. Names
      must be compile-time strings; the object/array-index form and the
      `camera:`/`shader:`/`geom:`/`ray:` namespaces are named refusals because
      that state is not in the hit payload. `isconnected(...)` always answers
      `0` (shader groups are Tier 2); `isconstant(...)` answers `1` only for
      `.oso` `const` symbols because the emitter has no constant-propagation
      pass. The service requires a hit-payload role (`surface`, `closure` or
      `pattern`).
      `tests/osl/fixtures/attribute_probe.{osl,oso}` drives `osl_surface_smoke`
      through emitted-MSL checks, Metal compile and GPU parity, plus four
      named-refusal cases. No corpus shader promotes on this slice.
      2026-11-12 note (O2 projections): the matrix form of
      `transform()`/`transformv()`/`transformn()` landed with a dedicated
      `msl_matrix_runtime.h`: points use the homogeneous divide, directions
      ignore translation and normals use the inverse transpose of the affine
      linear part. The emitter builds MSL `float4x4` with OSL's row-major rows
      as columns so `M_msl * float4(p, 1)` matches OSL's row-vector multiply.
      The float diagonal `matrix(f)` constructor, `transpose()` and
      `determinant()` also lower. Named-space object/world/camera transforms
      then landed: `OslHit` carries `world_to_object` and `world_to_camera`
      affine rows (24 floats; the hit pack is 56 floats), the transport fills
      the object rows from `MeshRef` and the camera rows from the frame basis,
      and the emitter resolves both the one-space and two-space forms with
      object↔world/camera chaining, the affine inverse, and one composed
      from→to matrix for a two-edge chain (so the normal rule is applied once).
      `P`/`N`/`I` are object space here, so OSL's `common` synonym maps to
      `object`. Screen/raster/NDC/shader spaces and dynamic space names are
      named refusals.
      `tests/osl/fixtures/transform_probe.{osl,oso}` drives
      `osl_surface_smoke` through helper/diagonal lowering checks, Metal
      compile and GPU parity over varied `P`/`N`/`I`;
      `tests/osl/fixtures/space_transform_probe.{osl,oso}` covers
      object↔world↔camera point and normal round trips, non-diagonal object
      rows and a reflected camera view. No corpus shader promotes on this
      slice.
      2026-11-12 note (O2 spline): `spline()` and `splineinverse()` landed
      with a dedicated `msl_spline_runtime.h`, transcribed from OSL 1.15.3.0's
      `splineimpl.h`. The six bases (catmullrom, bezier, bspline, hermite,
      linear, constant) evaluate with the reference basis matrices, the [0,1]
      clamp and segment selection; float and three-component (color/point/
      vector/normal) knot arrays lower. The basis string and knot count must be
      compile-time constants, and the knot array must be a matching fixed-size
      local/parameter array; a dynamic basis, dynamic count, mismatched knot
      type or constant knot array is a named refusal. `splineinverse` is the
      scalar reference form with OIIO's regula-falsi/bisection segment search.
      `tests/osl/fixtures/spline_probe.{osl,oso}` drives `osl_surface_smoke`
      through emitted-MSL helper checks, Metal compile and GPU parity over all
      six bases, float and colour knots, and both the clamped and bisection
      inverse paths. `transformu()` (unit conversion) and `transformc()`
      (colour-space conversion) remain named refusals. No corpus shader
      promotes on this slice.
      2026-11-13 note (O2 printf): `printf` landed as a device debug ring, never
      stdout. The emitter reflects one `OslPrintSite` per call (constant format,
      aggregate arguments expanded to one conversion per component, string
      arguments as compile-time text) and the generated MSL appends a record of
      site id plus raw 32-bit scalar slots to a bounded 4096×80 B ring with an
      explicit overflow counter. The host formats records with libc
      `vsnprintf`, so flags/width/precision match the reference. The ring
      pointer is the trailing parameter of the surface, closure and pattern
      typed entries and `osl_link_<hash>` wrappers (one uniform signature per
      role table); `OslResources` binds it at id 70 and the transport resets it
      per dispatch, while the `sdf` role refuses `printf`. Dynamic formats,
      dynamic string arguments, `%c`/`%m`/`%n`/`%p`/`%v`, `*`
      width/precision, unsupported argument types, excess/missing arguments
      and a >16-slot expansion are named refusals. Contract version is 18.
      `tests/osl/fixtures/printf_probe.{osl,oso}` drives `osl_ir_smoke`
      (metadata/manifest/Metal/refusals) and `osl_surface_smoke` (GPU ring
      readback: `gain=2.500000 int=7`,
      `tint=1.000000 2.000000 3.000000 label=ok`, `plain % done`, zero
      overflow). No corpus shader promotes on this slice.
      2026-11-12 note (pattern role): the generic `pattern` role landed for
      shaders that are neither a Stage A Material slot set nor a Stage B
      closure. It shares the `OslHit` payload and texture bindings with Stage
      A, requires `closure_count == 0` plus at least one output, and emits a
      per-program result struct and `pattern_outputs[]` reflection (name,
      mangled field, OSL/MSL type, component count, int flag). Supported
      outputs are scalar `int`/`float`/`color`/`point`/`vector`/`normal`;
      arrays, matrices, strings, closures and structs are named refusals.
      `gpu_osl_pattern_eval` compiles the artifact and dispatches it over the
      shared hit corpus with one float lane per component (int outputs are
      cast to float). The pattern role also emits the uniform
      `osl_link_<hash>` wrapper, `build_osl_program` accepts
      `role = pattern` and reflects the outputs, and
      `gpu_osl_pattern_dispatch_eval` drives the wrapper through a one-entry
      visible-function table with bit-identical parity to the typed entry.
      Textured pattern dispatch still needs the transport texture-table
      argument buffer; no material consumes pattern outputs until shader
      groups land.
      `tests/osl/fixtures/pattern_probe.{osl,oso}` drives `osl_surface_smoke`
      through MSL/manifest checks, Metal compile, GPU parity for
      float/color/vector/int outputs, a textured pattern-role lowering case and
      matrix/array/no-output refusals; `pattern_flow.{osl,oso}` covers inlined
      early returns and `aassign` parity. Promoting the corpus shaders also
      landed `compassign`, `aassign`, array locals, `smoothstep`,
      `color("hsv", h, s, v)` and early `return` inside an inlined function.
      The opt-in `library/osl` pattern shaders
      `ElJuliaSets`, `MAChainmail`, `MAWoodGrain` and `TDcell_noise` now lower
      (12/18 → 16/18).
      2026-11-15 note (F7 hardening): the opt-in `library/osl` matrix is a
      closed classification — 9 shaders lower through the in-repo front end and
      emit MSL, while `ChPatterns` refuses at `lower/output-formal-not-in-f3b`
      (`105:37`) and `LGVeinedMarble` at `lower/closure-default-not-in-f5`
      (`51:37`). `tests/osl_frontend_fuzz.cpp` (wired into `build.sh --test`)
      runs whole sources, every 61-byte truncation, 400 seeded mutations, 36
      malformed snippets and six 4096-deep nesting shapes; every input must
      compile or produce a located code and replay identically. Its first run
      fixed two robustness defects: the preprocessor's EOF token carried the
      restored invalid file id (so truncated-input "expected X, got <end of
      input>" diagnostics had no location), and the parser had no recursion
      limit (4096 nested parentheses overflowed the stack; it now refuses at
      512 expression/statement levels with `parse/expression-depth` /
      `parse/statement-depth`). `tests/osl_frontend_bench.cpp --check` reports
      cold front-end and MSL-emit timings plus the F6 identity (9/9 tokens
      stable on replay, 9 unique, 0 collisions; no persistent front-end
      cache). The catalogue is `docs/design/68`; the cache-token computation
      moved to `frontend::source_cache_token()` so the plan and report share
      one implementation. `library/osl/README.md` carries the matrix.
      2026-11-15 note (F3b output formals): user functions may declare
      `output` formals. Inlining binds each output formal to the caller's
      writable lvalue instead of creating a copy-in local, so sequential
      writes, two formals aliased to one lvalue, a read before the first write,
      and nested output calls all follow OSL's reference semantics. The
      argument must be a writable simple identifier with exactly the formal's
      type; struct, closure and string output formals stay located refusals.
      `ChPatterns` now clears its output formals and refuses at its string
      local (`sema/unsupported-type`, `108:22`), so the library matrix remains
      9/11 with a later refusal. Front-end version `0.18.0-f5`;
      `osl_frontend_smoke`: 1036 checks; `design/68` is 134 tags.

## Now

- [x] **BL1 — native Blender engine, stage 1** (2026-11-01):
      `WITH_TETOPATH` builds `tetopath_core` into the fork, and
      `TETO_PATHTRACER_CPP` translates the evaluated depsgraph in-process
      (mesh/UV/material slots, camera/DOF, sun/point/spot/area, world) and
      publishes progressive frames through `Render Result`. Unsupported
      textures, alpha, panoramas, and non-mesh geometry are reported.
      Detail: `design/51`.
- [x] **BL2 — native Blender settings binding** (2026-11-01): the native
      engine reads `scene.teto_pathtracer` through RNA (spp, max depth,
      adaptive, GI clamp, caustics/photons, `use_cpu`, `keep_temp`) and maps
      it to the kernel, `RenderOptions`, and the CPU oracle. The existing
      Render Properties panel polls both engine ids; CLI rows and Live Render
      stay Python-engine-only. `check_teto_cpp_settings.py` covers the
      binding. Detail: `design/51` §2/§5.
- [x] **BL3 — native Blender image textures** (2026-11-01): the bridge exports
      `TexImage` items for base color, roughness (direct or `Separate Color`
      channel), and normal maps (`Normal Map` strength → `normalScale`), copies
      the pixels to per-render PPM files, writes UV `Mapping` transforms, and
      tags sRGB vs linear from the loaded buffer. Tiled/UDIM images, metallic
      and emissive maps, non-UV coordinates, and non-image chains are reported
      instead of approximated. `check_teto_cpp_textures.py` covers CPU and Metal
      sampling plus the emitted payloads. Detail: `design/51` §2–§3, §5.
- [x] **BL4 — native Teto material node** (2026-11-01): the bridge now
      translates `TETO_PN_Material` instead of reducing it to the material's
      diffuse color. The node linked to the active material output wins; an
      orphan node is used only when the tree has no Principled BSDF, matching
      the Python bridge. `model`, albedo, roughness, specular, IOR,
      transmission, transmission color, and emission map to the `Material`
      item; transmission promotes a non-Specular node and linked inputs keep
      their socket default with a note. `check_teto_cpp_materials.py` covers
      both node-discovery paths. Detail: `design/51` §2–§3, §5.
- [x] **BL5 — native engine in LayerDev + native live rendering**
      (2026-11-01): the LayerDev template now selects `TETO_PATHTRACER_CPP`;
      the Python engine stays in the selector as the reference. The Render
      workspace live session drives both engines: the native engine reads a
      hidden frame budget (`live_spp`) from the original scene, and a
      `render_post` hook covers frames that finish before job polling. Also
      fixes the target frame never being rendered, and restores the Material
      Preview path (EEVEE) and the Rendered fallback (Workbench) so a
      render-only internal engine no longer trips the draw-context assertion.
      `check_teto_cpp_live.py` runs the UI session and checks the accumulated
      target and resume. Detail: `design/51` §2, §4–§7.
- [x] **BL5b — native live session, Cycles live, world HDRI, and AOVs**
      (2026-11-02): the native engine now retains one accumulating film across
      jobs (`tetopath_live.{hh,cc}`): `live_spp` is the accumulated target,
      `live_reset` selects keep/film/partial/full, chunks render from an
      explicit `sample_offset`, and AOV requests render the remaining budget in
      one call so the passes cover the beauty samples. The Render workspace
      toolbar drives both live engines: the Teto tab keeps the sample settings,
      the engine menu (`TETO_MT_live_engine`) offers only native Teto and Cycles
      (Python Teto stays in the stock selector as the reference), and a Cycles
      popover exposes samples, adaptive sampling, denoise, device, seed, and
      persistent-data state. The bridge re-projects world HDRI images to the renderer's
      equirectangular layout and writes RGBE, and publishes normal/depth/
      material-index/diffuse-color AOVs. Checks: `check_teto_cpp_live.py`,
      `check_teto_cycles_live.py`, `check_teto_cpp_world.py`,
      `check_teto_cpp_aovs.py`, and the expanded `check_teto_render_tab.py`.
      Detail: `design/51` §2, §5.
- [x] **BL6 — live quality model and convergence** (2026-11-02): the live
      session refines from `live_low_samples` toward `live_high_samples`
      (0 = the scene `spp`) and reports the active Draft/Extended profile.
      Draft caps bounces at 2, raises adaptive sampling, and disables caustics
      for both Teto engines. The session computes a measured frame-to-frame
      convergence percentage and stops below the high cap when
      `live_convergence` is reached, never before the low floor. The Render
      Lab toolbar adds a Live Quality popover and a Final Render action that
      stops the preview and renders at full `spp` with Extended quality. Check:
      `check_teto_cpp_live_quality.py`. Detail: `design/53` §8, L3.
- [x] **BL7 — Render Lab camera view beside the live render** (2026-11-01):
      the single-tab Render Lab workspace keeps the live render on the left and
      a locked `VIEW_3D` camera view on the right, with the shader node
      workstation spanning the column below both panes. Navigating the camera
      view moves the scene camera and the live session restarts from it.
      `check_render_lab_default.py` and `check_teto_render_tab.py` assert the
      pane order, camera perspective/shading/lock, and node placement;
      `check_teto_cpp_live_camera.py` converges a frame, moves the camera, and
      requires a new rendered frame; `check_teto_cpp_live_edit.py` holds a
      camera drag for a second and requires no restart until it ends, then
      exactly one. Detail: `design/54` §2, §5.
- [x] **I1 — Drag a library material onto a model** (2026-10-28)
      Core `assign_library_entry_to_shape` + `library_smoke`; AppKit drag
      source/destination. Detail: `design/32` §3, `design/26` §3.1.
- [x] **I2 — Drop a scene file onto the viewport** (2026-10-28)
      `.mrx`/`.lxo`/`.orbx` route through `importURL:`; one file at a time.
      Detail: `design/32` §4.
- [x] **I0 — Trackball direction** (2026-10-28): only the horizontal screen
      component is inverted, so a right drag turns the model right; the
      vertical orbit and roll keep their established direction. Regression
      test pins both axes. Detail: `design/32` §2, `design/27` §4.
- [x] **MX0 — MaterialX document import** (2026-10-28): pinned MaterialX
      1.39.5 source tree, static Core + Format build, `.mtlx` → material
      catalog (`import_materialx_file`/`_text`), `File → Import Shader
      Library…`, `materialx_smoke`. Detail: `design/33`.
- [x] **MX1 — MaterialX surface families + reducible graphs** (2026-10-31):
      OpenPBR/glTF/Disney/UsdPreviewSurface mapping, constant graph folding,
      texture preservation through reducible wrappers, `tiledimage` and UV
      scale/offset, `fileprefix` flattening, the `UsdPreviewSurface` category
      alias, recursive `library/matx` scan. Detail: `design/33` §4–§5.
- [x] **MX2 — MaterialX detail channels + UV composition** (2026-10-31):
      constant emission for all four surface families (N2), `bump`/
      `heighttonormal` → native `bump`/`bumpHeight` (N1), exact constant
      `multiply`/`add`/`rotate2d`/pivot-free `place2d` UV chains, corrected
      `tiledimage` `uvoffset` sign, `materialx_smoke` 126 checks.
      Detail: `design/33` §4–§6, §8; `design/19` §3–§4.
- [x] **MX3 — Material-level slots + shipped-example sweep** (2026-10-31):
      `displacementshader`/`backsurfaceshader` report instead of disappearing,
      the pinned source tree's `Examples` library imports/instantiates/resolves
      as a gate, and the Shader Tree preset rows show the importer report.
      Detail: `design/33` §6, §8–§9; `design/46` §8.1.

## Overhaul (bench-lab plan)

- [x] **OV0 — Baseline harness + correctness gates** (2026-10-28):
      `tools/gpu_bench.sh` (prewarm, interleaved repeats, JSONL metadata),
      golden SW hashes + determinism repeat, CLI negative suite, BVH audit
      (`tests/bvh_audit.cpp`), first in-tree baseline
      `bench/tetopath_results/2026-10-28-ov1/`. The audit found and fixed a
      pre-existing `Mesh::build_bvh()` child-index collision; the golden
      fixtures were already reachable, so their hashes did not change.
      Detail: `design/34` §4.0, §4 OV0.
- [x] **OV1 — Hardware traversal + compact geometry** (2026-10-28): one
      retained primitive acceleration structure, `TriGeom` 48 B / `TriShade`
      128 B split, 32 B node with 24-bit start / 8-bit count, `order[]`
      removed by leaf-order emission, AS reuse keyed by a position hash,
      HW-vs-SW traversal + AS-reuse cases in `gpu_parity` (672 checks).
      Detail: `design/34` §4.0, §4 OV1.
- [ ] **OV4–OV6 residual** — see **Kernel (top of queue)** above for the
      ordered kernel work. OV6/R1 display handoff landed 2026-11-03 (`design/34`
      §4.0h) and GPU post layers landed with PF6/PF8 (`design/64`); only region
      rendering and GPU AOV resolve remain.
      Detail: `design/34` §4.

## Compiler (Metal-only)

- [x] **C1 — Objdump artifact gate** (TODO C1): verify the shipped
      `tetopath.metallib` layout with Apple's cryptex `metal-objdump
      --metallib` every build. Landed 2026-11-03 as
      `tools/check_metallib_objdump.py`, wired after the manifest gen in
      `build.sh`: byte-identity to the manifest (sha256/size), MTLB
      `METALLIB_EXECUTE` header offsets, and module/function surface coverage
      of every `entries.json` name, with a doc-cited `KNOWN_ABSENT` allowlist.
      **Finding from its first run:** `display_film` and `nrc_train` were
      contract entries with no kernel function in the shipped metallib.
      `display_film` landed with OV6/R1 on 2026-11-03 and is now enforced
      present; `nrc_train` remains the only `KNOWN_ABSENT` row
      (`design/43` §5.2 CPU-only). When NRC/Metal lands, remove that row and
      the checker enforces the kernel exists. Verified 2026-12-04 on the
      current artifact: header `MTLB/METALLIB_EXECUTE`, 17 modules / 68
      functions, `display_film` present, `nrc_train` the only allowlisted
      absence, verdict `ok`.

- [x] **B1 — Backend demotion** (2026-10-28): the app and CLI start `kMetal`;
      `--gpu` is rejected; `--cpu` is the hidden oracle; no CPU fallback.
      Detail: `design/29` §0.3.
- [x] **M0a — MSL Mandelbulb shape** (2026-11-03): `PlanSdf` + `OslSdf` plan
      item, contract v6 binding 28, CPU oracle march/normal/shadow, Metal
      transport march, and `mandelbulb_smoke`; `gpu_parity` adds the
      Mandelbulb image case. Detail: `design/29` §6/§10.
- [x] **M0b — animation lifecycle + baseline** (2026-11-03): `FrameClock`
      drives one fresh generation per frame with a frame-keyed sample stream
      (`stream_offset = frame * spp`), `frame_clock_smoke` pins the reset and
      determinism rules, and `osl_bench` records the 640×360/16 spp image
      (`tests/osl_baseline.json`; CPU oracle hash plus the machine-local Metal
      M0 target). Detail: `design/29` §6.6/§10.

## Next

- [x] **N2 — Emission** (`Material.emission` + weight/color): plan contract,
      CPU/Metal rendering, and emissive-triangle NEE landed 2026-10-29 with
      OV3. The importer folds emission inline for Universal and Standard
      Surface materials; `material_smoke` covers plan/refusal, `render_smoke`
      covers the first hit vs a zero-weight control, and `meshio_smoke` covers
      the imported fold. Graph pins stay inert until texture links land.
      Detail: `design/19` §4.
- [x] **N3 — Opacity v1** (2026-11-05): inline constant alpha-tested coverage.
      `PlanMaterial.opacity`/`opacity_threshold` + `plan_material_visible()`;
      the shared plan culls invisible sphere/plane/SDF/mesh geometry before
      the light table, BVH, and acceleration structures, so CPU and Metal keep
      one binary hit path with no contract-byte change. LXOB `opacity` maps to
      both material families and leaves the Standard Surface blocked list.
      Texture links into `opacity`/`opacityThreshold` are loud plan errors.
      Deferred: texture-valued opacity and blended transparency. Detail:
      `design/19` §5. Gates: `material_smoke`, `render_smoke`, `gpu_parity`,
      `meshio_smoke`.
- [x] **I4 — Denoiser display toggle** (display only; raw output stays raw).
      Landed 2026-11-02: optional Intel OIDN backend (with the albedo/normal
      feature pair requested per progressive publish and à-trous as the
      clean-room guided method),
      `scripts/fetch_oidn.sh` pins v2.5.1), bilateral fallback when it is not
      compiled in, `Denoise` scene item with strength/quality/device, and a
      kernel popover plus toolbar toggles. `denoise_strength` is the
      raw/denoised blend. Gates: `denoise_smoke`, `denoise_caustic_smoke`, and
      `denoise_toggle_smoke` (megakernel caustic photon map).
      F5 channel shape landed 2026-11-04: `denoise_film.h` is the AOV-shaped
      `ChannelsOffset` table over the F1 film layout, and the `Denoise` item
      accepts `guides = auto/on/off` for the feature-guided vs color-only A/B
      (`denoise_film_smoke`). Algorithm and v1/v2 decision in
      `design/37-denoise-algorithm.md`; evidence
      inventory in `the external reference archive (spectral-denoiser)/`. Detail: `design/32` §6.
- [x] **D1 — Displacement level contract (now slice)**: cage, authored level,
      render ceiling, per-material level, adaptive flag, sampling LOD, auto
      bump, mixer, and rest position stay separate. Landed 2026-10-29: UV-set
      identity in the chain, LOD/filter/quality/clamp as sampling fields,
      duplicate-link rejection, and vector-map refusal. Remaining: per-material
      level (needs face groups), auto bump, mixer, and rest position.
      `design/38-nested-displacement-levels.md`; evidence in
      `the external reference archive (spectral-subdivision-displacement)/` (includes the
      `example1.lxo` nested-UV-displacement case).

## Teto application

- [x] **NV0 — Migration phase 0 audit** (no code): baseline the current AppKit
      app, build the unmodified teto editor on Metal, produce the
      teto-versus-tetopath shortcut conflict table, and spike a static-frame
      render node. Landed 2026-10-29; the `Cmd+S` and `Cmd+Q`/`Cmd+W` decisions
      are recorded in the audit. Detail:
      `(removed)` §6 and
      `(removed)`.
- [x] **NV1 — Teto application base**: `TETO_APP` build seam, `Teto.app`
      bundle, branding, icon, first-launch config/res staging, and legacy
      preference preservation. Landed 2026-10-29; evidence in
      `(removed)`. The Phase 0 spike is off.
- [x] **NV2 — Tetopath engine service and render node**: `tetopath_core`
      linked into the editor, `Tetopath_engine_service` with the newest-frame
      mailbox and supervisor lifecycle, `Tetopath_render_node` publishing a
      persistent RGBA8 UNORM texture, and the docked `Teto Render` window with
      status, pause/resume, restart, spp, resolution, and Save Image. Landed
      2026-10-29; the app starts and displays a demo render and quits cleanly.
      Evidence in `(removed)`. Detail:
      `(removed)` §6.
- [x] **NV3 — Scene bridge: geometry and camera**: `Tetopath_scene_bridge`
      translates the active teto scene's visible content meshes (world
      transforms baked into OBJ files) and one camera into a tetopath snapshot;
      `Scene_created`, `Active_scene_changed`, `Scene_lighting_changed`,
      `Mesh_geometry_changed`, and `Scene_camera_changed` messages rebuild or
      update it without per-frame polling. Landed 2026-10-29; the render window
      reports the bridge result and every skipped mesh, and prunes old
      generation directories. Evidence and the viewport-versus-render audit in
      `(removed)`. The bridge now names the snapshot
      `Camera` after the teto camera and writes `KernelSettings.camera`; new
      scenes and the startup scene tag their render camera (`render_camera`),
      and the capture gate checks the selector/tag and the live/view FOV and
      pose match.
- [x] **NV4a — Materials, lights, and environment**: map the teto PBR material
      subset, the full light rig, and the scene environment onto tetopath;
      translate base-color, roughness, and normal textures through the content
      library's retained source streams; report every approximation and
      dropped feature. Landed 2026-10-29; the default scene now renders its
      seven materials and four lights, and the bridge report lists seven
      approximations. Evidence in `(removed)`.
- [x] **NV4b — Teto Render Settings**: a dedicated window for kernel depth,
      adaptive sampling, GI clamp, exposure/display/dither, and the five
      tetopath post layers. Edits apply on release and restart the current
      generation; resolution, samples, and camera stay in `Teto Render`. AOVs,
      info channel, photon mapping, caustics, and alternate denoisers are named
      as absent backends, not exposed as placeholders. Landed 2026-10-29;
      clicking Denoise restarted generation 2. (The native app later gained a
      real OIDN denoise layer and the megakernel/photon kernel selector; see
      I4.) Evidence in `(removed)`.
- [x] **NV5a - Material node editor in Render**: the scene bridge writes
      `Material.output -> MeshRef.material` links for `layout_graph()`, and the
      aniso debug scene (`config/editor/commands_aniso.json`) landed 2026-10-30:
      a static hedron row with one shared anisotropic material, one
      `render_camera`-tagged camera framed once on the row, and
      `render.start_live` so the debug scene opens with the live render already
      playing (normal sessions still wait for the play overlay). The `Teto
      Nodes` pane and its Render-workspace tab landed the same day: it projects
      the live snapshot through `layout_graph()` (keyed by the bridge
      generation), offers selection, inspection, pan/zoom, and link visibility,
      and the capture gate now asserts the pane is docked with `Texture Graph`
      and drawing its canvas. Evidence: `(removed)`
      section 5. Remaining for NV5+: node creation/undo and material round-trips.
- [x] **NV5b - TetoEditor / Render tabs** (2026-10-31): the root window has
      exactly two tabs, `TetoEditor` (modeling workspace with the teto
      perspective viewport) and `Render` (render-only). The Render tab's raster
      camera view is retired; the capture checker fails if a viewport window is
      visible there. Detail: `design/42-render-workspace-layout.md` section 5.8.
- [ ] **NV5+** — Viewport and shortcut router, feature parity, AppKit cutover.
      Detail: `(removed)` §6.
- [x] **LV1a — camera-only live restart** (2026-11-02): `Scene::content_hash`
      folds renderer content but not the camera; `PathTracer::set_preview_camera`
      reuses the translated engine scene and calls the new
      `RenderSupervisor::start_camera` (config swap, no second scene clone);
      `restart_scope` and `scene_reused` report the invalidation class in
      `status`. The reuse key also folds the bridged kernel options (spp,
      depth, exposure, denoise), which are embedded in the engine scene.
      Gates: `scene_smoke` (camera move does not change the hash;
      sun/material edits do) and `pathtracer_smoke` (camera restart publishes a
      different view with `camera`/`scene_reused`; content edit and settings
      change report `content`). Bridge step 0.25–0.32 ms → 0.000 ms on the
      default scene. Detail: `design/57` §4 LV1.
- [x] **LV1b — retained worker and GPU plan across camera restarts**
      (2026-11-02): `RenderSupervisor` keeps one worker thread alive across
      generations (job mailbox; only `stop()` joins), so a camera restart
      cancels the active control and posts the next job without a thread
      spawn/join. `RenderOptions::plan_key`/`retain_plan` and
      `SupervisorConfig` carry a content+options+resolution identity; the Metal
      backend retains the translated `EnginePlan`, flattened buffers,
      acceleration structure, image textures, AOV/accum storage, and caustic
      map buffers under that key, then rebinds them and resets
      accumulation/adaptive/AOV/caustic-counter state on a camera-only restart.
      `RenderStats::plan_reused`/`engine_build_ms` and
      `PathTraceStatus::plan_reused` report the path. Gates: `gpu_parity`,
      `supervisor_smoke`, and `pathtracer_smoke` (camera restart sets
      `plan_reused` while still publishing a different view). Detail:
      `design/57` §4 LV1.
- [x] **LM0 — live baseline and counters** (2026-11-02): `RenderStats` and
      `PathTraceStatus` carry the live-update observation table (plan/film
      scope, film reuse, domain rebuild times, `update_bits`,
      `full_update_reason`, avg/max samples, samples/sec, generation wall, and
      the mouse/convergence placeholders), surfaced under `status.live` and the
      extended `TETOPATH_PUBLISH_STATS` line. `tests/live_fixtures.cpp` renders
      eight deterministic CPU rows (baseline + camera, placement, shading,
      geometry, light, post, resolution) and asserts two byte-identical passes,
      one changed frame per edit, and the camera scope on the camera row. No
      policy or pixel change. Detail: `design/59` §5 LM0.
- [x] **LM1 — category classification in shadow mode** (2026-11-02):
      `LiveBit`/`PlanScope`/`FilmScope`, `classify_live_update`, per-domain
      folds on `SceneFingerprint` and the root `ContentHashes`, and
      `update_bits`/`full_update_reason` in `status`. The supervisor still
      executes the full/camera path, so pixels are unchanged; `live_smoke`
      proves every edit lands in exactly its domain and unknown types force a
      full update. Detail: `design/59` §4.2/§5.
- [x] **LM2 — safe fast paths** (2026-11-02): post-only republish from the
      supervisor's retained linear film (`RenderSupervisor::republish_post`,
      same generation, `plan_scope=none`, `film_scope=keep`, `film_reused`),
      output-only/no-op restarts suppressed in the adapter, camera/navigation
      routed through the classifier, and `mouse_update` gating (`settle` mode)
      with `mouse_updates`/`non_mouse_samples` counters. A failed post-only
      path falls back to a full generation with a named reason.
      Detail: `design/59` §5.
- [x] **LM3 — plan/film residency split** (2026-11-02): `RenderOptions` and
      `SupervisorConfig` carry `geometry_key`/`placement_key`/`shading_key`/
      `light_key`/`allow_partial_plan`; the root adapter derives them from
      `ContentHashes`, and only a classified shading-only or light-only edit
      enables domain reuse. The Metal device retains the previous `GpuSceneState`
      across a combined-key miss, rebinds the matching geometry/shading/light
      buffers (and the acceleration structure on geometry reuse), and rebuilds
      only the changed domain; film/accum/AOV storage is retained but reset. A
      shading edit reuses geometry and lights, a light edit reuses geometry and
      shading, and the flattened light stream guard covers emissive materials.
      Any key/count/extent/AOV/gate mismatch rebuilds fully and records
      `domain key mismatch (full rebuild)`; the emission fallback test proves a
      combined shading+light edit refuses the partial and matches a fresh
      tracer. `pathtracer_smoke` proves zero rebuild time for reused domains and
      byte-identical pixels against a fresh full tracer for both single-domain
      edits. Placement/geometry stay full until LM5.
      Detail: `design/59` §5/§6.
- [x] **LM4 — retained film and the low/high ladder** (2026-11-02, validated
      2026-11-03): `SupervisorConfig`/`RenderOptions` carry `continue_film`,
      `sample_offset`, `film_samples`, `preview_low_samples`,
      `preview_high_samples`, and `convergence_target`. The Metal backend seeds
      the retained film at `film_samples` and runs only `[film_samples, spp)`;
      a plan/extent/camera/content mismatch falls back to a full film and names
      the reason (`film continuation requires the Metal backend` when the CPU
      oracle is selected). The publish boundary computes
      `100 * sum|new - old| / sum|new|` and stops only after the low floor and
      at or below the target. `status.live` reports `film_reused`,
      `film_age_ms`, `samples_per_sec`, `avg_samples`, `max_samples`,
      `non_mouse_samples`, and `convergence_pct`. `pathtracer_smoke` proves a
      1→4 spp budget increase is byte-identical to a fresh 4-spp render;
      `supervisor_smoke` passes 132 checks with Metal continuation parity
      against a fresh 16-spp rebuild and the convergence floor. The Render
      popup and `set_preview` now apply a preview-budget change, so the ladder
      is reachable without `reset()`; a control-socket run of
      `set_preview` samples 4→8→16 at 337x200 reports `continue`/`film_reused`
      for both steps. The settle path now uses this continuation for an LM7a
      preview refinement before the full-extent render.
      Detail: `design/59` §5 LM4/§10.
- [x] **LM4c — progressive refinement signal and controls** (2026-11-03):
      the convergence stop is preview-only (the adapter passes target 0 for a
      final, so the final reaches `spp`; adaptive sampling remains its only
      early exit). The metric samples the film on a 32 px tile grid (2×2 points
      per tile) and stops on the 95th-percentile tile delta, with
      `convergence_pct` as the sampled global delta, `convergence_p95` and
      `stopped_converged` in stats/status, and only the sampled RGB retained
      (no full-film copy). The per-publish `read_counts()` copy was removed;
      counts are read once after the loop (the external observation archive (06) §1.1). A live pass
      stopped below its target can continue to the authored budget on the
      settle final (`spp >= engine_spp`; a completed film is excluded).
      `preview_low_samples` defaults to 1 and is exposed with
      `convergence_target` in the Render popup and `set_preview`
      (`low_samples`/`convergence`). Gates: `supervisor_smoke` 134 checks
      (bounded/measured p95), `pathtracer_smoke` (preview metric; final with
      target 100 completes 8/8 and reports no live metric), app check (a
      100-target settle stops at a 9-spp prefix and the final continues to 64).
      Detail: `design/59` §5 LM4.
- [x] **LM7a — settle preview before the final render** (2026-11-03):
      `PathTraceSettings::settle_preview` (default on) and
      `preview_high_samples` (default 16) make the 200 ms camera/document
      settle run one preview-extent refinement, then the full-extent render.
      A matching camera preview continues through LM4; a content change is a
      fresh preview. `set_preview_scene(scene, samples_override)` keeps the
      settle budget per-start so the interactive `preview_samples` is not
      mutated. The Render popup exposes Preview before final / Settle samples;
      `set_preview` accepts `settle_preview`/`settle_samples`; `status.live`
      reports `settle_phase`. Restart, resize, refine, preview-budget changes,
      and a new navigation preview all cancel the phase. Verified on the built
      app: orbit → 1 spp at 337x200 → 16 spp continue → 64 spp at 673x400 →
      idle; with settle off, orbit → 1 spp → full render. `pathtracer_smoke`
      covers the 4→8 override continuation. Remaining LM7: `renderPriority`.
      Detail: `design/59` §5 LM7.
- [x] **LM7b — Draft/Extended/Final profile mapping** (2026-11-03):
      `PathTraceSettings::QualityProfile` (`kDraft|kExtended|kFinal`) is one
      pipeline with an overlay: `settings.quality` stores the live profile,
      Draft caps `max_bounces` at 2 and forces the OV3.5 caustic map off, and
      the full-resolution pass always reports `kFinal` with the authored
      bounces/caustics. `PathTraceStatus::quality`/`bounces` are set before the
      first frame; the Render popup shows Live quality and the effective
      profile; `set_preview quality=draft|extended` selects it; `final_render`
      (alias of refine) and the Final render button cancel the settle and run
      the authored full render. Verified on the built app: a Draft orbit reports
      `draft`/2 bounces for both preview passes and `final`/6 for the full
      pass; `final_render` during a draft preview starts the full pass
      immediately. `pathtracer_smoke` covers the mapping and the final restore.
      Detail: `design/59` §5 LM7.

## Host shader tree (proposed)

Path: `design/46-host-shader-tree-integration.md`; evidence:
`the external observation archive (deep-dive)/host-shader-tree/`.

- [x] **P0 — Evidence inventory** (2026-10-30): the Host 17.1 Shader Tree
      writeup is distilled into a role/support/slice CSV and a README; no
      decompiled body or raw address table enters the repo.
- [x] **P1 — SourceTree IR extraction** (2026-10-30): `lxob`/`shader_tree`/
      `translate`/`report` live under `tools/host/`; `import_lxo.py` is the CLI
      wrapper, writes `<stem>.tree.json`, and keeps the fixture `.mrx`
      byte-identical.
- [x] **P2 — Mapping catalog** (2026-10-30): `library/host/shader_tree_map.json`
      plus a strict reader; the report reads the same status values, and both
      app bundles ship the package and catalog beside the importer. App badges
      consume the report in P4.
- [x] **P3 — CLI `shader-tree` verbs** (2026-10-30): `inspect`, `translate`,
      `diff`, `catalog`, and `coverage`; deterministic JSON, gated by
      `shader_tree_smoke` including the bundle-layout run.
- [x] **P4 — Read-only Tree/Source/Coverage in Teto** (2026-10-30): `Teto
      Nodes` has `Graph`, `Shader Tree`, `Source`, and `Coverage` tabs over the
      live snapshot. Source is the report-backed tree with status badges, a
      filterable inspector, and a "why?" popup; Coverage is the catalog/report
      table with an evidence pane. Status badges prefer the report, fall back
      to the shipped catalog, and say `unverified` when neither exists. Report
      discovery, `TETOPATH_SHADER_REPORT`/`TETOPATH_SHADER_MAP`, and the graph
      ordinal join are recorded in `design/46` section 17; the evidence drawer
      is the catalog/report text (the external CSV stays outside the bundle).
- [x] **Node-level overrides** (2026-10-30): `MaterialOverride` cog items sit on
      the material chain, replace only authored channels, inherit the rest,
      and render as cog rows in the Shader Tree; the Overrides tab lists them
      (`design/46` §16).
- [x] **P4b — Shader Tree render row** (design/61, landed 2026-11-04): the
      persistent top-of-stack `Render` row shows the live state/sample count,
      output extent, internal film extent when F3/F6 supersampling is active,
      and the denoise label. It opens the one existing `Render options` modal
      (`Kernel`/`Post`) through `open_render_options`; no second settings
      store or control path was added. `MaterialXEditorOptions::
      shader_tree_header` hosts the row in `##mx_tree`, the no-document
      fallback calls the same helper, and the popup gained read-only frame
      facts. UI-only; no engine gate change. An anchored (non-modal) popover
      remains a follow-up.
- [x] **P4c — Stacked environments** (design/62, S1-S3 landed 2026-11-04):
      ordered `EnvironmentLayer` stack with per-aspect `camera`/`indirect`/
      `reflection`/`refraction` override. S1 added the document model and
      camera/indirect split; S2 added the scatter-site ray-class tag for
      reflection/refraction; S3 added shader-tree rows, the row-anchored control
      popover, LXO stack save/load, and `status.environments`. Default one-layer
      scenes stay byte-identical. S4 (HDRI importance sampling, per-layer
      opacity, physical units, LPE AOV consumption) stays deferred.
- [x] **P5 — Native layer stack** (landed 2026-11-04, design/46 §9/§18):
      `ShaderTreeRoot`/`Group`/`Layer` items compile to `PlanMaterial`;
      explicit `order`, masks, `normal`/`multiply`/`add`/`screen` blends,
      opacity, group coverage; `diffuseColor`/`roughness`/`specular` evaluate
      per hit on the CPU and Metal transport, while transmission/emission/
      bump/normal/displacement/roundEdges flatten at plan time; scene format v2
      (v1 documents with layer items are rejected); closed graph ports; the
      Metal `LayerOp` buffer mirrors the CPU recursion (including caustic
      roughness). `layer_smoke` (112 checks), `nodegraph_smoke`, and
      `gpu_parity` (three isolated layer paths plus the combined
      `shader-tree-layers` case) are green. Remaining: the layer-editor UI, GL
      per-hit parity, and layered goldens (P7).
- [x] **Geometry-layer binding** (2026-11-25): `translate.match_geometry_item`
      binds a document geometry layer to its mesh item by name, then
      `oc_layerId`, then (lone mesh item only) an unnamed layer. Scenes saved
      from an imported OBJ keep their geometry in a blank `LAYR` while the mesh
      item is named, which used to leave the mesh inert (sky-only render);
      reported by the Host live pane. `shader_tree_smoke` covers name, layer id,
      adoption, the two-mesh refusal and the no-item case. Note `oc_layerId` is
      1-based vs the 0-based `LAYR` index; design/15 records the rule.
- [ ] **P6 — Scope, localize, render outputs, light groups**: `scene`/`item`/
      `local` scope, `Output` creation, `shader.lightGroup` mapping.
- [ ] **P7 — Parity/quality**: layered fixtures, reference images, CPU/Metal
      gates; no pixel-parity claim.

## Polygon editor queue (design 47)

- [x] **P0 - baseline and contract** (2026-10-31): `design/47` records the
      renderer/fork firewalls, the one-teto-document rule, the
      per-polygon primitive-group material model, the key map (`1/2/3/4` modes,
      `M` Set Material, `Ctrl+M` merge), and the phase table; `design/31` and
      `design/46` are amended so the AppKit triangle rule and the teto n-gon
      surface do not read as contradictory.
- [x] **P1 - mode keys and Polygon naming** (2026-10-31): `1/2/3/4` switch
      vertex / edge / polygon / item mode with the exact modifier mask 0;
      `polygon` is the display and MCP name (`face` is an alias).
      `mesh_modeling_verify.py` checks each mode key.
- [ ] **P2 - Action Center** in the `TetoEditor` workspace: active tool,
      options, axis/space, snap, apply/cancel, last-used tool, honest disabled
      reasons.
- [ ] **P3 - Set Material** (assignment path landed 2026-10-31): `M` opens the
      picker (search, recent, New Material); selected facets become primitive
      groups in one mesh via `Polygon_material_assign_operation`; item mode
      assigns every primitive of the selected mesh; one undo entry, selection
      remap, no-op refusal. `mesh_modeling_verify.py` covers assign, counts,
      undo/redo, no-op, item mode, vertex/edge refusal, and two materials in
      one mesh. The bridge now writes a `materialTag` and a
      `Material.output -> MeshRef.material` link per primitive, assigns the
      shared `Default Material` to unassigned primitives, and reports material
      item/link/tag/default counts; `material_smoke` covers tag resolution,
      unknown-tag refusal, default creation/idempotence, and multi-tag meshes.
      Remaining: per-polygon drag-drop.
- [ ] **P4 - Shader Tree authoring** (first slice).
- [ ] **P5 - Node graph authoring** over the closed port table.
- [ ] **P6 - Native layer stack** (design 46 P5; core landed 2026-11-04 —
      items, compiler, scene v2, per-hit CPU effects; the layer-editor
      authoring UI remains).
- [ ] **P7 - Polish and handoff**.

## Decision gates (do not start code first)

- [ ] **I3 — Shadows**: name the concrete failure (noise, hardness, contact,
      bias) and the scene that shows it. `design/32` §5.
- [ ] **I5 — Neural coprocessor**: needs a real accelerator; no placebo
      toggle. `design/32` §7.
- [ ] **I6 — Node algorithms**: provide node + scene + expected/actual per
      case. `design/32` §8.
- [ ] **I7 — NVApaint**: a program, not a slice. Start with P0 (projector
      light) after N2. `design/32` §9.

## Cross-cutting

- [ ] Keep `docs/README.md`, the owning design page, and `design/32` status in
      sync with every landed slice.
- [ ] No new UI control ships unless it changes output or reports honestly
      that no backend exists.
