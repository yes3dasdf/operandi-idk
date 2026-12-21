# Warp RGB: psychedelic modifier brainstorm

Status: **First slice built** (2026-12-21); the rest is exploring / idea only.
The first implementation slice is `channelSpread`, `channelPhase` and the
radial ripple (`ripple`, `ripplePeriod`, `ripplePhase`, `rippleFalloff`),
documented in `renderer/tetopath/docs/design/05-kernel-post.md` §10 and
PFX-Q7. The remaining sections are a menu of knobs that could turn the
provisional Warp RGB layer from a lens-fringe tool into something more
playful without turning it into a grab-bag of unrelated effects.

Warp RGB itself stays provisional and clean-room
(`renderer/tetopath/docs/design/05-kernel-post.md` §10, PFX-Q1..PFX-Q3 in
`docs/SPECIFICATION_QUESTIONS.md`). Everything here is our own design, not a
port of another application's effect, preset or parameter list.

## Guardrails

- **Old scenes must not move.** Every new knob defaults to its neutral value,
  and the values that matter for identity stay exact: `enabled = false`,
  `amount = 0`, or all channel weights 0 still leaves the film bit-identical.
  Existing Warp RGB packets keep the same fields and bytes when the new knobs
  are neutral.
- **No temporal state in the layer.** It is one pass over one film. Trails,
  feedback, particle advection and previous-frame buffers are not Warp RGB;
  they would need a different retention model in the post stack.
- **Film-relative where it affects scale.** Existing displacement is a share
  of `max(w, h)`, so a picture behaves the same at draft and final sizes. New
  wavelengths, radii and noise scales should use the same units. Only pixel
  sizes (like `smoothing`) stay in pixels.
- **Still deterministic and headless.** Any noise or hash uses fixed integer
  hashing and an explicit `seed`; no time, OS randomness or GPU-only path.
- **Host-only is still true.** Warp RGB is currently CPU-only on the host
  film, so these ideas do not need a Metal mirror. Their cost is still real:
  the current layer does one bilinear sample per RGB channel per pixel.
- **Keep the stack contract.** A new defaulted field is appended to the Rust
  struct, `PostSettings`, validation, the MCP property table, the packet
  mapping and the §10 contract together. The packet should omit a new field
  while it holds its neutral value, just as the layer is omitted at identity.

## What exists today

`Warp RGB` displaces each channel along the smoothed luminance gradient:

- `amount` (default 0.25), `warpRed` / `warpGreen` / `warpBlue` (0.5 / 1 /
  1.5), shared `direction` (0°), `smoothing` (1 px) and `wrap`
  (`clamp`, `repeat`, `reflect`).
- All channels share the field direction and differ only in distance. The
  default preset is a subtle lens-style colour fringe.
- The layer is one item in the Image Processing tab; rows sit under the
  **Warp RGB** checkbox.

The ideas below mostly fall into three groups: **change the displacement
field**, **change how channels use the field**, and **change how many source
samples or what colour remap follows the warp**.

## 1. Displacement modifiers (cheap first steps)

These keep the gradient-derived direction and one sample per channel. They
add a little arithmetic per pixel, not another sampling pass.

### Ripple / bands

Multiply the displacement length by a periodic wave, so a flat-ish gradient
becomes concentric bands of stronger and weaker warping. Combined with a
per-channel phase offset this produces rainbow rings or oily interference
bands.

| Candidate channel | Range | Default | Meaning |
|---|---|---|---|
| `ripple` | 0..1 | 0 | Depth of the radial length modulation; 0 is off. |
| `ripplePeriod` | e.g. 0.01..0.5 of the long side | 0.08 | Distance between rings in film-relative units. |
| `ripplePhase` | 0..360° | 0° | Moves the rings relative to the film centre. |
| `rippleFalloff` | 0..4 | 0 | Optional radial decay; 0 means uniform across the film. |

Sketch: `dist *= 1 - ripple * 0.5 * (1 + sin(2π · r / ripplePeriod + ripplePhase))`,
then scale by channel weight. Keeping the factor in `[0, 1]` never flips the
warp direction. A `wave` variant uses parallel bands normal to `direction`
instead of rings, but it is probably a later choice than rings.

### Swirl / vortex

Rotate the displacement direction around a centre by an angle that falls off
with radius. This twists gradients into spirals and makes straight edges curl
without needing a second field lookup.

| Candidate channel | Range | Default | Meaning |
|---|---|---|---|
| `swirl` | -720..720° | 0 | Rotation at the centre; 0 is off. |
| `swirlRadius` | 0.05..1.0 of the long side | 0.5 | Falloff radius of the twist. |
| `centerX`, `centerY` | 0..1 | 0.5, 0.5 | Shared normalised centre for swirl, ripple and any future radial modes. |

The centre pair is also reused by kaleidoscope and hue rings later, so it
earns its keep as one shared "Focus" pair rather than per-modifier rows.

### Channel directions and phases

Right now channels can only move different distances in the same direction.
Two small knobs unlock a lot of the psychedelic look:

| Candidate channel | Range | Default | Meaning |
|---|---|---|---|
| `channelSpread` | -180..180° | 0 | Rotates channel directions apart: red by `-spread`, green `0`, blue `+spread` (or another fixed mapping; pick one and document it). 120° gives three evenly spaced push directions. |
| `channelPhase` | 0..1 cycle | 0 | Shifts the ripple/flow phase between channels by the same `-s / 0 / +s` pattern. |

Cheap to compute once per pixel, still one bilinear sample per channel, and
very visible in the Preview. This should probably be the first slice.

### Kaleidoscope / mirror fold

Change where the source is sampled, rather than how far. Fold the image into
wedge sectors around the centre, mirroring alternate sectors, then let the
existing warp eat across the sector seams.

| Candidate channel | Range | Default | Meaning |
|---|---|---|---|
| `segments` | 1..16 | 1 | Number of mirrored wedges; 1 is off. |
| `mirror` | bool | false | Alternate sectors are flipped; off repeats one sector rotationally. |
| `symmetryAngle` | -180..180° | 0° | Rotates the wedge pattern around the focus point. |

This is a bigger jump than ripple: seams are intentional, bilinear sampling
across a wedge boundary must be specified exactly, and the UI needs a clear
"1 = off" story. It is also the most obviously "psychedelic" knobs-only
addition, so it is worth designing properly rather than hiding it in a preset.

## 2. Sampling modifiers (more expensive)

### Echoes / trails

Instead of sampling once at the displaced coordinate, sample a few taps along
the same displacement vector and blend them with decaying weights. With
channel spread and ripple this gives rainbow ghosting inside one frame, with
no temporal buffer.

| Candidate channel | Range | Default | Meaning |
|---|---|---|---|
| `echoes` | 0..4 integer | 0 | Number of extra displaced taps; 0 is today's single tap. |
| `echoSpacing` | 0.25..1.0 | 0.5 | Distance between taps as a fraction of the warp vector. |
| `echoFalloff` | 0..1 | 0.5 | Blend weight decay per extra tap. |

Normalise by total weight so flat areas do not darken and `echoes = 0` is
exactly the old sample path. Cost grows by `echoes + 1` times the current
bilinear work; cap it low (4 or so) and expose the cost in the tooltip. This is
a "ghost/whoosh" look, not a true motion trail because it does not know
motion.

### Procedural flow / curl noise

Blend the gradient direction with a smooth deterministic noise field, giving
liquid marble, oil-slick and heat-haze motion on otherwise flat or boring
areas.

| Candidate channel | Range | Default | Meaning |
|---|---|---|---|
| `flow` | 0..1 | 0 | Weight of the procedural flow against the luminance gradient. |
| `flowScale` | 0.02..0.5 of the long side | 0.12 | Noise feature size, film-relative. |
| `flowPhase` | 0..360° | 0° | Offsets the noise domain (useful for stills and animation). |
| `flowSeed` | integer | 0 | Deterministic seed for the hash lattice. |

Implementation candidate: a small value-noise potential with four corner
hashes and a central-difference curl, so the added field is divergence-free
and swirls instead of pinching. It stays in the host `.cpp` file, needs no
dependencies, and is easy to smoke-test at fixed coordinates. A non-curl
value-noise angle is cheaper but can squeeze gradients into near-singular
pinches.

## 3. Colour play (decide whether this belongs here)

Warp RGB currently samples source colour; it never changes hue on its own.
A hue remap after the warp is cheap and very "psychedelic", but it steps
across the line from warp into grading. If included, keep it off by default
and clearly documented as a colour remap, not part of the displacement
contract.

| Candidate channel | Range | Default | Meaning |
|---|---|---|---|
| `hueWarp` | -360..360° | 0° | Rotate the output pixel's hue in proportion to how far it was displaced (relative to the maximum displacement). Fringes cycle through the colour wheel. |
| `hueRings` | -4..4 turns | 0 | Rotate hue with radial distance from the focus; concentric rainbow bands. |
| `huePhase` | 0..360° | 0° | Shifts the hue ramp. |

`hueWarp` and `hueRings` reuse the same assembled RGB pixel, so they add one
hue conversion per pixel, not extra texture samples. Alternatives: leave
spatial hue cycling to the existing Curve hue curve (already good at global
hue shifts) or add it as its own small post layer later. That scope question
is worth deciding before implementing any hue row.

## 4. Motion (later, and not a normal knob)

A moving ripple, drifting flow or spinning swirl is where "psychedelic"
usually goes next. Today `PostSettings` has no frame time, and the Preview
accumulates samples into a film before post. A time-varying post layer needs
a deliberate story for:

- where time comes from (playhead, frame index, explicit phase in settings);
- whether a moving post can stay out of the accumulated film and be applied
  at display time without re-rendering the scene;
- determinism for saved stills and frame ranges.

So the first version should ship `ripplePhase` / `flowPhase` as manual still
controls. If those prove useful, adding a frame-driven phase is a separate
design, not a hidden `animate` checkbox on day one.

## Candidate presets (starting points, not defaults)

These are for brainstorming in the Preview; nothing here changes the current
default preset (Amount 25 %, Red 0.5, Green 1, Blue 1.5).

| Preset idea | Rough settings | Look |
|---|---|---|
| Chromatic ripple | amount 0.35, weights 0.5 / 1 / 1.5, ripple 0.8, period 0.08, channelPhase ⅓ | Rainbow interference rings around edges. |
| Vortex fringe | amount 0.6, weights 0.5 / 1 / 1.5, swirl 240°, swirlRadius 0.6, channelSpread 120° | Spiralling tri-colour push. |
| Kaleido fringe | segments 6, mirror on, symmetryAngle 15°, amount 0.3, weights 0.5 / 1 / 1.5 | Symmetric wedges with a soft seam fringe. |
| Liquid marble | amount 0.45, weights 1 / 1 / 1, flow 0.8, flowScale 0.12, flowSeed 7, smoothing 2 | Oily noise-warped edges. |
| Ghost echo | amount 0.5, weights 0.5 / 1 / 1.5, echoes 3, echoSpacing 0.5, echoFalloff 0.6 | Single-frame rainbow trails. |

## Suggested order

1. **Channel spread + channel phase + ripple** — small, cheap, one sample per
   channel, immediately useful in stills. Most likely first slice.
2. **Swirl + shared focus point** — still one sample per channel; test that
   the centre is film-relative and that non-finite inputs stay identity.
3. **Kaleidoscope** — coordinate fold plus seam specification and UI; medium
   risk, high payoff.
4. **Echoes** — multi-tap cost and blend math; smoke-test cost and exact
   `echoes = 0` path.
5. **Flow noise** — deterministic procedural field, more math, better on flat
   pictures.
6. **Hue remap / motion** — decide scope and time model before touching them.

## Open questions for the maintainer

- How many rows is too many for the Warp RGB section? Should advanced knobs
  (flow, kaleidoscope, echoes, hue) live behind an "Advanced" disclosure, a
  second preset row, or stay visible only when their enabling value is
  nonzero?
- Should colour play (`hueWarp` / `hueRings`) live in Warp RGB, in Curve, or
  in a separate "Colour Cycle" layer?
- Is kaleidoscope a Warp RGB modifier or its own sampling layer? It changes
  coordinates rather than displacement, even though it composes well here.
- Do we want one shared focus point (`centerX`/`centerY`) for radial modes,
  and should it use normalised frame coordinates (0..1) or film-relative
  offsets?
- For ripples and waves, is the period in film-relative units (consistent
  across resolution) always worth the extra mental math in the UI? The
  existing tooltips already explain bloom spread this way.
- What is the per-frame budget ceiling for Warp RGB at 1080p? Ripple/swirl
  are negligible; echoes multiply sampling cost; curl noise adds several
  hash evaluations per pixel.
