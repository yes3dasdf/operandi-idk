# Fireplay → Operandi → tetopath: which pipeline?

Status: **parked** (2026-12-03). Deferred to last: an idea, no work queued.
A workflow proposal, not a spec.

The question: is the pipeline

- **A.** Fireplay on its own → bake an asset → Operandi scene → tetopath, or
- **B.** Operandi scene → Fireplay → tetopath?

Short answer: **A is the base pipeline, with one piece of B — the bake
settings — exported from Operandi.** Fireplay should not own the render
scene. Operandi owns the scene; Fireplay owns the simulation; the bake is an
asset; tetopath renders Operandi's scene. "Operandi → Fireplay → tetopath"
is right only for a shot whose scene Fireplay owns (a fire plate), where the
scene does not need to come back.

## 1. Why not let the scene flow into Fireplay and out to tetopath

If the scene travels Operandi → Fireplay → tetopath, Fireplay becomes the
place where camera, lights, materials and props have to exist. It has its own
scene model and camera/light rig, and its Phase 08 plan is to feed tetopath
itself; tetopath would then render Fireplay's scene, not Operandi's. That
means:

- two copies of the camera, lights and materials, which drift;
- every scene edit has to be re-exported before a render;
- Operandi's materials, SDF items and shaders do not survive the trip;
- the fire's placement is baked into Fireplay instead of being editable.

The only part of the scene Fireplay actually needs is the **simulation
subset**: domain box, emitters, colliders/obstacles, wind, resolution, frame
range, seed. Camera, lights, materials and the final look are not simulation
inputs.

So the good version of B is a **spec hand-off**, not a scene hand-off:

```text
Operandi scene ──(sim spec: box, emitters, colliders, wind)──▶ Fireplay bake
       ▲                                                            │
       └────────────── volume payload (.tpvol) ◀────────────────────┘
       │
       └──▶ tetopath render (same scene, with the volume item)
```

Operandi stays the hub; Fireplay is a service that turns a spec into a cache;
tetopath renders the scene Operandi already knows how to send.

## 2. Why "independently" is still right

Fireplay is much better at being Fireplay: its viewport, node graph, presets,
solver settings, particles and its own camera make it the right place to
look-dev a plume. Do not drag Operandi into the look-dev loop.

- **Look-dev loop (Fireplay alone):** 64–96³, its own camera, emitters, wind,
  colliders; iterate with the viewport and PNG previews. Minutes per variant.
- **Bake loop (Fireplay alone):** final resolution, final frame range, write
  the cache. One long run, no scene needed.
- **Scene loop (Operandi + tetopath):** import the cache, place it, light it,
  render. No solver in the loop.
- **Re-bake:** go back to Fireplay, change the sim, overwrite the same cache;
  Operandi reloads it and the scene is untouched.

That is the classic VFX cache workflow (sim → cache → lighting scene), and it
is the least coupled one to build.

## 3. Who owns what

| Layer | Owner | Notes |
|---|---|---|
| Layout, props, camera, lights, materials, SDFs | Operandi | the render scene |
| Simulation box, emitters, colliders, wind, resolution, frames, seed | Operandi authors; Fireplay executes | the spec |
| Density/temperature/fuel/flames grids | Fireplay bake | immutable cache, never edited by hand |
| Volume placement and look (extinction, emission, ramp) | Operandi | the Volume item |
| Simulation preview | Fireplay | its camera, its exposure |
| Final render | tetopath (from Operandi) | Operandi's Cycles path reports the volume |
| A fire-only shot with no modeled set | Fireplay → tetopath bridge (planned, Phase 08) | no Operandi needed |

The last row matters: if the shot is just fire on a black background,
Fireplay's own tetopath bridge (once Phase 08 lands; today it exports a
`.tvox` bridge directory) is the shorter path. The moment there is a set, a
camera move or a material, Operandi owns the scene.

## 4. The asset contract

The bake must describe itself; never infer its box from the file name.

```json
{
  "schema": "operandi.simcache/1",
  "source": "fireplay 0.1.0",
  "space": "z-up",
  "origin": [0.0, 0.0, 0.0],
  "size": [1.0, 1.0, 1.0],
  "resolution": [192, 192, 192],
  "voxelSize": [0.0052083, 0.0052083, 0.0052083],
  "fields": ["density", "temperature", "flames"],
  "frames": { "start": 1, "end": 200, "fps": 24 },
  "seed": 0,
  "payload": "frame_%04d.tpvol"
}
```

- **Keep the cache in simulation space.** Do not bake the Operandi transform
  into it: the same candle bake can be placed twice, scaled, and reused.
  Placement lives on the Volume item. `origin` is the box's minimum corner in
  simulation space and `size` its extent; a cell-centre container such as
  `.tpvol` offsets its first sample by half a voxel from that corner.
- **The box is the anchor.** Operandi's Volume item transform maps the
  manifest's box into the scene; Fireplay's `[0,1]³` becomes that box. Both
  apps show the same corners, so alignment is a number, not eyeballing.
- **Z-up vs Y-up.** Fireplay's domain is Z-up; Operandi is Y-up. The manifest
  says `z-up` and the importer applies the turn; no per-file guessing.
- **Frames.** Record start, end and fps; keep 1:1 for the first version. Do
  not retime in two places.
- **Channels.** Write only the fields the shader reads (`density`,
  `temperature`, `flames` is enough for fire). Velocity is not a render
  field; drop it from the cache unless a later shader uses it.

### Cache size is a real constraint

| Resolution | Voxels | float16 4ch | float32 4ch |
|---|---|---|---|
| 96³ | 0.88 M | 7 MB/frame | 14 MB/frame |
| 128³ | 2.1 M | 17 MB/frame | 34 MB/frame |
| 192³ | 7.1 M | 57 MB/frame | 113 MB/frame |
| 256³ | 16.8 M | 134 MB/frame | 268 MB/frame |

A 200-frame 192³ bake is 11 GB in float16 and 22 GB in float32. Consequences:

- Look-dev and most set dressing at 96–128³; 192³ for the hero frames; 256³
  only when the camera gets close.
- Bake only the frames the shot uses, not the whole simulation.
- `.tpvol` is float32; either accept the size for final frames, add float16
  to the container, or zip the sequence (smooth grids compress well — measure
  before promising a ratio).
- Store bakes outside the repo (an ignored `development/` folder or an asset
  drive), with the manifest committed only if the scene needs to reference a
  public fixture.

## 5. The workflow step by step

1. **Block the shot in Operandi.** Props, camera, lights, materials. Add a
   Volume item as a placeholder; its **Simulation Box** (or transform) is the
   domain. Note its world corners.
2. **Look-dev in Fireplay.** Fireplay's domain is a normalized `[0,1]³` box;
   scale the emitters to the same proportions as the shot's box, and iterate
   at 64–96³. Its camera is only for judging the sim; it does not need to
   match the shot.
3. **Bake.** Final resolution and frame range. Write `.fpv` frames plus the
   manifest (ideally Fireplay writes `.tpvol` directly; until then a small
   converter does).
4. **Import.** Point the Volume item's Payload at `frame_%04d.tpvol`; set
   Frame, fields, extinction/albedo, emission mode (blackbody, T0/T1), flame
   gate, march quality.
5. **Place and light.** Use the Volume item's transform to align the box.
   Fire lighting: a point light linked to the volume's fire, or lights placed
   in Operandi; the emitter does not own the lighting unless we build that
   link.
6. **Render in tetopath.** Preview first (progressive), final frame later.
   Cycles renders the rest of the scene but reports the volume.
7. **Iterate.** Change the sim in Fireplay, re-bake to the same path, reload
   in Operandi; the scene is untouched. Change the box/emitters in Operandi
   only when the shot changes; then update the spec and re-bake.

## 6. Where the spec hand-off fits (the useful part of B)

Once the base loop works, export the simulation subset from Operandi so the
box, emitters and colliders do not have to be re-typed in Fireplay:

```json
{
  "domain": { "origin": [0.0, 0.0, 0.0], "size": [1.0, 1.0, 1.0] },
  "resolution": 192,
  "frames": { "start": 1, "end": 200, "fps": 24 },
  "seed": 0,
  "emitters": [
    { "shape": "sphere", "position": [0.5, 0.5, 0.06], "radius": 0.035,
      "fuel": 1.2, "temperature": 5000, "flames": 0.25,
      "direction": [0, 0, 1], "speed": 0, "swirl": 0, "expansion": 0 }
  ],
  "colliders": [ { "item": "table", "mesh": "table.obj" } ],
  "wind": [0, 0, 0]
}
```

- Operandi writes this from the Volume item's box and the Flame Emitter items;
  Fireplay reads it and runs headless. That needs a small Fireplay CLI entry
  (`run --spec FILE`); today `run` only takes built-in scenes and
  `make-project` writes a `.fireplay`.
- Keep the spec beside the bake. A bake without its spec is not reproducible.
- The spec is optional: a hand-authored Fireplay project is fine for
  look-dev, and the manifest still makes the result usable.
- Operandi's optional `fireplay.bake` button (S4 in
  [volume-and-flame-emitter.md](volume-and-flame-emitter.md)) is this loop
  automated: write the spec, run Fireplay, convert, point the Volume item at
  the result. The manual loop must work first.

## 7. Failure modes to design out

- **Two truths of the box.** If Fireplay's domain and Operandi's Volume box
  differ even slightly, the fire sits in the wrong place. Fix: the manifest
  carries the box; the importer sets it; the UI shows both.
- **Baked placement.** If someone bakes the world transform into the cache,
  reusing or moving the fire means re-baking. Fix: simulation space only.
- **Stale cache.** Re-baking to the same path is convenient but silent. Fix: a
  content hash and a "payload changed on disk, reload" prompt (or the
  timestamp in the report).
- **Huge sequences.** A 256³ float32 sequence fills a drive. Fix: resolution
  per shot, used frames only, float16 or compression later.
- **Exposure/colour drift.** Fireplay's preview tonemap is not tetopath's
  render; judge emission in tetopath, not from the preview. Fix: one
  calibration frame with a known emission scale.
- **Camera/lights sync.** Do not try to sync Fireplay's camera to Operandi's;
  they have different film backs and exposure. Only sync what the simulation
  needs.

## 8. First slice

1. Fireplay bakes a candle at 128³, 96 frames, to `.fpv` frames; a converter
   writes `frame_%04d.tpvol` plus the manifest (a Fireplay `--format tpvol`
   would remove the converter).
2. Operandi's Volume item loads frame 96 with the manifest's box, blackbody
   emission and the density extinction.
3. tetopath renders it in Operandi's scene with a key light; Cycles reports
   the volume but renders the rest.
4. Move and scale the Volume item: the fire follows, the cache is unchanged.
5. Re-bake a different seed to the same path: the scene updates, no undo
   churn, no re-placement.
6. A missing payload or frame is a named error; the scene keeps the old one.

Acceptance: the fire's position matches the manifest box to the centimetre;
the same bake placed twice at different transforms renders twice; a re-bake
does not touch the scene file; deleting the cache leaves a clear error.

## 9. Open questions

1. Should Fireplay write `.tpvol` directly (`export-tpvol`)? Recommended; it
   removes the converter and the format drift.
2. Does the Volume item own the simulation box (a row) or is the box the
   item's transform? The transform is more editable; the row is more explicit.
   Probably both: transform for placement, a read-only box display.
3. Which fields does the cache keep? `density`, `temperature`, `flames` are
   enough for fire; `fuel` only if a shader uses it.
4. float16 in `.tpvol`? The container is float32 today; sequences get large.
5. Do emitters live in Operandi (spec) or Fireplay (project) first? Start in
   Fireplay; add the export when the scene loop is stable.
6. Colliders: full meshes, simplified proxies, or bounds? Fireplay's collider
   set decides; mesh export is the honest first step.
7. A fire-only shot: skip Operandi entirely and use Fireplay's tetopath
   bridge (planned in Phase 08; the `.tvox` bridge exists today). Keep that
   path documented as legitimate, not a workaround.
