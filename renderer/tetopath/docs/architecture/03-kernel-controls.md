# 03 — Kernel controls

**Sources (read-only spec):** `spectral-re/docs/spectral-map/08-kernel-controls.md`;
`the external observation archive (01-kernel-archive.md)` §5 (launch modes).
Knob *names* there are vendor channel labels — tetopath re-keys the *structure*
only, using our own channel names (see §3).

## 1. What the reference teaches (observed structure)

Render settings split into **two fundamentally different stacks**:

1. **Kernel knobs** — values-only settings living on one settings item per
   render mode: adaptive sampling (enable / strength / min samples /
   pixel-group / exposure), global-illumination clamp, and a per-mode block
   (the packet-tracing family: max depth, count multiplier, gather samples,
   exploration strength). Defaults are per-mode and persisted in a settings
   file; a command can save/reset per mode.
2. **Stackable render-feedback layers** — user-arrangeable items stacked
   under an output item, each its own item type with its own package:
   denoise, chromatic aberration, lens flare, dither, hot-pixel removal,
   clamp. Things that *look* like kernel features (dither, hot pixels) are
   actually layers.

Plus: the mode selector is its own command; a special "deep channel" mode
exists as a named variant.

The kernel-launch evidence adds the host-side shape of that selector
(`the external observation archive (01-kernel-archive.md)` §5): one dispatch path per
**kernel-mode node**, called once per sample batch. The observed modes are
path tracing, direct lighting, PMC, info channel, and wireframe/AOV. Every
launch binds the camera/sample/Cryptomatte/deep buffers; a missing shader
variant aborts the launch; a filter/denoise mode is gated by an enum. A mode
is a transport program, not a scalar knob on a shared program.

## 2. tetopath translation

- One `KernelSettings` item per scene: tetopath keeps the
  "settings item + per-mode knob block + mode enum" shape.
- **Modes are transport programs.** Phase 4b implements `PathTracing` only.
  `DirectLighting` and `InfoChannel` are reserved enum values that fail loudly
  until implemented; the info-channel mode is the future home of real
  per-pass sample budgets (`07-render-passes.md`). PMC, photon tracing, and
  deep/wireframe modes stay out of v1.
- Layer-blocking: dither/hot-pixels/clamp **live in the post-layer stack**
  (`04-post-lens.md`), never as kernel knobs — an intentionally sharp
  architectural rule adopted 1:1 because it ends the "post vs kernel"
  confusion.
- A per-mode defaults file saving every family; save/reset-to-default verbs.
- The special extra family (deep pass) is a mode enum slot, not a separate
  item type — tetopath chooses a simpler surface but keeps the capability slot.

## 3. tetopath channel table (our names; types follow the reference's types)

| tetopath channel | type / default | Reference counterpart (structural) |
|---|---|---|
| `mr_mode` | enum (mode list grows per phase) | mode select command |
| `mr_adaptive` | bool (realized default off; reference on) | adaptive-sampling enable |
| `mr_adaptiveStrength` | percent 0.33 | adaptive strength |
| `mr_adaptiveMinSamples` | int 16 | min adaptive samples |
| `mr_adaptivePixelGroup` | enum | pixel-group sizing (hint enum) |
| `mr_adaptiveExposure` | int | adaptive exposure |
| `mr_giClamp` | bool | GI clamp |
| `mr_packetMaxDepth` | int | per-mode depth head |
| `mr_packetCountMul` | percent | count multiplier |
| `mr_packetGather` | int 24 | gather samples |
| `mr_packetExplore` | percent | exploration strength |

Per-mode visibility (the packet block only shows in its mode) rides the UI
hints, not the data model.

Accepted Phase 4b `mr_mode` value: `PathTracing`. Reserved and rejected until
implemented: `DirectLighting`, `InfoChannel`. The mode name is tetopath's own; no
host node id or archive variant index is adopted.

**Phase 4 realization:** the first implemented knob set is deliberately
smaller and uses plain names on `KernelSettings`: `mode`, `maxDepth`, `spp`,
`adaptive`, `adaptiveStrength`, `adaptiveMinSamples`, `giClamp`,
`giClampValue`, `clampFirefly`, `exposure`, `display`, `dither`,
`ditherStrength`. `mode` is
the Phase 4b channel (default `PathTracing`). Phase 4c realizes the
adaptive-sampling family as a per-pixel luminance variance gate; the
pixel-group and adaptive-exposure knobs remain reserved. The packet-tracing
family stays planned. Realized channels, ranges, and post-layer kinds are
frozen in `../design/05-kernel-post.md`; the adaptive contract is in
`../design/08-adaptive-sampling.md`.

**Firefly clamp (PC6, `../design/14-quality-roadmap.md` §5):**
`clampFirefly` is a transport knob, not the post `Clamp` layer: it bounds each
completed path sample's Rec.709 luminance and scales RGB by the same factor,
which preserves hue. It is distinct from `giClamp`'s indirect per-channel
bound and is default-off (`0`), so it never changes an existing image.

**Neural radiance cache (S2a, `../design/43-neural-lights-ane.md` §5):**
`nrc.enabled` bool (default off), `nrc.warmup_spp` int (default 64), and
`nrc.online_training` bool (default off) are realized on the CPU oracle. The
three channels mirror the reference product's public knobs. The Metal backend
rejects an enabled cache with a named error rather than ignoring it, and the
default off value keeps every existing image unchanged.

**Light importance votes (S1, `../design/43-neural-lights-ane.md` §4):**
`light.sampling` (`uniform` default, `ai`), `light.ai_update` bool, and
`light.ai_update_strength` percent in `(0, 1]` are realized on both the CPU
oracle and the Metal transport (S1b: kernel ring writes through the
consolidated argument buffer, host fold between serialized batches).
The vote is the observed per-light NEE contribution luminance, not the emitted
luminance, so occlusion moves the CDF; scenes below 16 lights keep the power
CDF in both modes, and the default `uniform` keeps every existing image
unchanged.

## 4. Module plan

- `src/core/kernel_settings.*` — item + knobs + mode.
- `src/gpu/pass_plan.cpp` — knob set → Metal pass plan (the "settings item
  copies into a graph node" pattern, made native).

## Open questions

- Pixel-group enum values (reference's own hint table hasn't been decoded —
  we await `spectral-map/08` follow-up; ours can pick genuinely).
- Max spp / denoise-excepted sample budget placement (kernel vs supervisor).
- Direct-lighting mode: is it worth a second transport program once AOVs
  exist, or is it a test-only reference path?
- Info-channel mode and per-pass sampling: see `07-render-passes.md` and
  `../design/06-aov-pass-plan.md`.
- The launch report shows a filter/denoise mode enum in the kernel dispatcher,
  but tetopath intentionally keeps denoise in the host post stack. Does any
  kernel-side filtering remain necessary for interactive preview?
