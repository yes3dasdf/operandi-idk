# Volume and flame emitter in the scene — a brainstorm

Status: **parked** (2026-12-03). Deferred to last: an idea, no work queued.
Design space, not a spec and not a plan.
Assumes Operandi owns the scene, tetopath draws it and Fireplay can bake it;
the three layers below apply whichever app ends up owning which part.

## 1. Two different things called "flame"

Keep them apart from the start:

- **Baked fire** is data: a grid of density, temperature and flames from a
  solver (Fireplay `.fpv`, or an OpenVDB from elsewhere). Rendering it is a
  medium problem: extinction, scattering, blackbody emission.
- **A flame emitter** is a source: a shape that injects fuel, temperature,
  velocity and divergence into a solver, with rates, tightness, direction and
  swirl. Its output is a simulation, not a picture.

The interesting question is where the emitter is evaluated:

| | Emitter evaluated by | Result | Cost | Fits |
|---|---|---|---|---|
| A | Nobody; only baked data in the scene | static fire | free | set dressing from a bake |
| B | The renderer, analytically | stylised flame, no simulation | cheap | candles, jets, magic, looping FX |
| C | Fireplay (bake or live) | physically simulated fire | seconds–minutes | hero shots, anything with wind/collisions |

A and C are complementary (C produces A's data). B is a third, genuinely
useful thing that neither app has today. The design below covers A as the
base, B as the authoring layer, C as an export/bake path.

## 2. Scene model

Two new item kinds, both in core with saved settings, channels, Add Item
entries and Properties tabs, following the SDF items.

### 2.1 Volume

```
payload            .tpvol first; .vdb/.fpv readers later
frame              u32, substitutes %04d in the payload path
densityField       "density"
temperatureField   "temperature"
flamesField        "flames"
fuelField          "fuel" (unused by the first shader)
extinction         multiplier density -> sigma_t
scatteringAlbedo   0 = pure absorption (smoke default), >0 = scattering
anisotropy         HG g
emissionMode       none | blackbody | ramp
temperatureT0/T1   Kelvin at normalized 0 and 1
emissionScale      radiance multiplier
flameGate          multiply emission by flames (fire only where flames burn)
stepSizeVoxels     march step as a fraction of the smallest voxel
maxSteps           hard cap
shadowSteps        transmittance cap
seed               transport seed
transform          the item transform (see §3)
```

These are tetopath's `Volume` channel names deliberately: the packet then
copies values instead of translating a second vocabulary. A first slice can
drop `fuel`, `scatteringAlbedo` and `anisotropy` and still look right.

### 2.2 Flame emitter

```
shape              sphere | ellipsoid | box | capsule | cylinder | tube |
                   cone | hemisphere | torus | spiral | mesh | sdf item
size               local half-extents (or radius), from the item scale
rotation           direction axis; the item transform orients the shape
position           the item transform
falloff            soft-edge width, fraction of the size
fuel, smoke,
temperature,
flames             strength (target) and rate (additive) each
tightness          0 = additive rate, 1 = pull to target
divergence         extra divergence injected by the source
direction + speed  directional gas emission
velocityTransfer   fraction of the item's motion passed to the gas
swirl              tangential speed at the edge
expansion          radial speed (positive expands)
intensity          renderer-side emission strength
color / ramp       emission tint, or a temperature ramp
noiseScale/Speed   flicker; 0 = steady
enabled
volume             optional link; empty = the scene's only volume
light              optional link to a light the emitter drives
```

The solver fields are Fireplay's `EmitterSettings` one for one (position,
radius, shape, shapeExtents, shapeRotation, the four strengths and rates,
tightness, divergenceRate, direction/speed, velocityTransfer, swirl,
expansion). That is on purpose: an emitter authored in Operandi can be
exported to Fireplay without inventing a second meaning for each control.
The renderer-only fields (`intensity`, `color`, `falloff`, `noiseScale`,
`volume`) have no Fireplay meaning and must not leak into the export.

Why an item, not a Volume channel: emitters have their own transform, can be
several, can be keyed, should be pickable/gizmoed, and can exist without a
volume (Fireplay export). A list of emitters inside the Volume would hide all
of that.

## 3. Placement is the hard part

tetopath's `Volume` item today has no transform: "the payload's grid header is
authoritative", so origin, voxel size and dimensions live in the `.tpvol`. An
Operandi Volume item that can be moved, rotated or scaled needs one of:

1. **Bake the transform into the payload.** Translation and uniform scale are
   easy (origin and voxel size); rotation and non-uniform scale are not, and
   non-uniform means resampling, which loses detail and changes the cache.
2. **Add a placement transform to the Volume item** (`worldFromLocal`, a 4×4,
   as Fireplay's bridge `frame.json` already has). tetopath maps the payload
   bounds once; sample-space vs world-space emitters stay consistent. This is
   a small scene/plan change and the only clean answer.
3. **Uniform scale + translation only**, for v1: write them into the payload
   header at packet time and refuse rotation with a stated reason.

Recommendation: (2), with (3) as the fallback if the tetopath contract bump
is not wanted yet. Emitters are world-space items; when the volume has a
transform, the renderer evaluates emitters in the volume's local space. For a
Fireplay bake, world → normalized `[0,1]³` by the inverse volume transform.

That also fixes the scale story: an Operandi scene is metres, Fireplay's
domain is a normalized box. The Volume item's transform defines the box.

## 4. Renderer-side emitters (option B)

Inside the medium's march, after the fields are sampled:

```
emission = ramp(temperature) * emissionScale * (flameGate ? flames : 1)
for each emitter e (up to 8):
    m = shapeMask(e, p) * falloff(e, p) * flicker(e, p, frame)
    emission += e.color * e.intensity * m
```

- `shapeMask` is an analytic SDF for the primitive shapes (cheap, no grid).
  A mesh or SDF-item shape needs a BVH/SDF test per sample; defer it.
- `flicker` is one 4D value-noise fetch (position + frame) per emitter; 0
  turns it off. This is the whole "flame dances" effect.
- Emission only in the first slice: emitters glow but do not absorb or
  scatter. A second slice can add `sigma_t += e.absorption * m` for smoke
  plumes (black smoke from a flame).
- An emitter inside no volume draws nothing; its light comes from a linked
  light or from the volume it feeds. Do not hide an auto-created light.
- The emitter's `light` row is how a candle lights the room: point light,
  colour and intensity from the emitter, keyable together.

This is a stylised flame, not a simulation. Say so in the UI (tooltip or
report): "Emitter: renderer-only glow. Bake in Fireplay for smoke transport."

## 5. Fireplay bake (option C)

Pipeline: emitter items → Fireplay project → run → `.fpv` → `.tpvol` → the
Volume item's payload, cached.

- **Mapping.** Volume transform's box → Fireplay's `[0,1]³` Z-up domain;
  emitters mapped by the inverse; sizes by the box scale. Fireplay uses Z-up,
  Operandi Y-up, so the exporter rotates.
- **Dependency.** Fireplay's CLI does not yet run a supplied `.fireplay`
  project (`run` takes built-in scenes; `make-project` writes a project). The
  bake needs `fireplay-cli run --project FILE` (small) or a Fireplay-side
  emitter JSON importer. Flag this before promising a button.
- **Command.** `fireplay.bake` on the Volume item (a side-effect command):
  writes the project into a temp folder, runs the CLI with a timeout, converts
  `.fpv` to `.tpvol`, sets the payload, and reports frames, resolution and
  time. One undo step; a failure leaves the old payload.
- **Cache.** `<payload>.hash.tpvol` keyed on the emitter settings and
  resolution; the scene stores the hash, not the file. Do not commit bakes.
- **Frames.** Emitter channels are keyable; bake frame-by-frame into
  `frame_%04d.tpvol`; the Volume item's `frame` chooses one.
- **Determinism.** Fireplay's seed and step count belong in the bake settings
  and the hash. Same inputs should give the same file.

This is the "project" reading of the request: emitters stay editable in the
scene, the solver output is just a cache. It is also the largest slice.

## 6. Live link (later)

tetopath's live protocol already classifies a `Volume` change as a geometry
rebuild (`live.cpp`), so a per-frame `.tpvol` refresh fits. Fireplay's Phase
08 plan targets exactly this (`set_volume`, not `load_scene` per frame). The
missing piece is a sidecar that watches a Fireplay run directory and pushes
the newest frame; both apps are close, and neither needs Operandi in the
middle unless Operandi is driving the shot.

## 7. UI sketch

- **Add Item ▸ Volume**: no payload until one is chosen; a bounds box in the
  viewport (the SDF item's march box is the precedent); Properties rows as
  §2.1, with a "Choose Payload…" button and a frame field; a report line when
  Cycles is the engine ("Cycles does not draw volumes").
- **Add Item ▸ Flame Emitter**: a wire shape at the item origin; Move/Rotate/
  Scale act on it; Properties rows as §2.2; shape row is a choice list; the
  Size row is the local half-extents, so Scale can also drive it; a Bake
  button on the linked Volume, not on the emitter.
- **Viewport**: emitter gizmo (wire sphere/box + direction arrow), volume
  bounds box; pick both. A low-res density proxy can come later (a small
  point cloud or slice planes), not in the first slice.
- **Menu/toolbox**: "Volume" and "Flame Emitter" under Add Item; no toolbox
  icon until one is rendered in the icon studio (the rule for all icons).

## 8. Slices

**S1 — static volume (A).** Volume item, `.tpvol` payload, tetopath plan
path, emission from temperature/flames, bounds box, one volume per scene.
No emitters. This makes a Fireplay bake visible in Operandi.

**S2 — analytic emitters (B).** Flame emitter item with primitive shapes,
emission contribution, flicker, keyable intensity/transform, a gizmo, and a
CPU oracle test for mask/falloff/flicker. Still no solver.

**S3 — mesh/SDF emitter shapes.** A linked mesh or SDF item as the emitter
mask, with a cache per drag; only if S2's look is not enough.

**S4 — Fireplay bake (C).** `fireplay.bake`, project/emitter export, `.fpv`
conversion, cache, report; needs the Fireplay CLI entry point.

**S5 — sequences and live.** Frame-numbered payloads, playback cache, then the
live sidecar.

Acceptance criteria per slice (examples):

- S1: add/save/reopen; missing or malformed payload is a named error; one
  undo step; Cycles still renders the rest of the scene and reports the
  volume; tetopath draws it; `--features cycles` build stays green.
- S2: emitter add/undo/save/reopen; transform drives the mask; intensity and
  transform key; CPU/Metal images agree within tolerance; emitter without a
  volume is harmless (reported).
- S4: bake cancel leaves the scene unchanged; missing Fireplay is an error;
  same settings/hash reuse the cache; a bake report names frames, resolution
  and seconds.

## 9. Open questions

1. One volume per scene (tetopath's V1 rule) or many? Many needs overlap
   semantics; keep one until a real shot asks.
2. Does the volume own its placement, or is the payload always world-baked?
   (§3; I recommend the item owns it.)
3. Are emitters emission-only, or do they also add density/extinction?
   Emission-only is cheap and predictable; smoke needs the second.
4. Should an emitter exist with no volume? Yes for Fireplay export; in the
   renderer it is then a report.
5. Does an emitter auto-create a light, or link an existing one? Link only.
6. Colour: emitter `color` in linear scene units vs a temperature ramp; the
   blackbody path already exists, so prefer temperature plus a tint.
7. GPU parity: analytic masks and one noise fetch are cheap, but flicker
   needs the frame number in the kernel; decide the phase convention now.
8. Naming: "Flame Emitter" (the request) vs "Fire Source"; pick one before
   the command names are written.
9. Fireplay bake: which resolution, how many frames, and where do bakes live
   (ignored folder, not the scene)?

## 10. Recommendation

Build S1 and S2 in that order. S1 is a straightforward extension of the SDF
item pattern (item, channels, packet, Properties, tests) and unlocks Fireplay
bakes; S2 makes the scene feel alive without a solver, and its fields are a
subset of Fireplay's emitter settings, so S4 is mostly export plumbing. Do
not start with S4: it depends on a Fireplay CLI change and on S1 existing.

The shortest demo: a Fireplay candle baked to `.tpvol`, a Volume item for the
smoke, a Flame Emitter with a small sphere and flicker for the flame, and a
point light linked to the emitter. The smoke comes from the solver; the flame
is renderer-side; both are editable in the same scene.

The pipeline around those items (who owns the scene, what a bake carries, and
why Fireplay should not own the render scene) is in
[fireplay-operandi-tetopath-workflow.md](fireplay-operandi-tetopath-workflow.md).
