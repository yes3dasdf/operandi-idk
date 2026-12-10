# Breathing fractals: paths, phases and a smooth animation recipe

**Status:** In progress, 2026-12-04. Phases A and B are largely implemented:
the `SdfItem`, its channels and commands, the Properties tab and viewport box,
`RenderSdf`/`scene_sdfs`, the `OslSdf` packet items and the per-engine
capability notes. Program 1 (the Menger sponge) was added on the same path, then programs 2–4
(Julia, Mandelbox, Quaternion), program 5 (the Sierpinski tetrahedron) and
programs 6–10 (Mandelbulb Julia, Burning Ship, Mandelbar, Celtic, Bicomplex);
the tetopath smoke test covers 0–10. Phase F (SDF materials and tetopath
shaders, Section 5) is landed. Phase G still plans the warp stack and the
remaining public families (Kleinian, Apollonian, Section 5); none of those is
implemented. The rendered icon and box picking are in place, and the SDF
presentation check (item 18 of
[TETOPATH_PREVIEW_GUI_QA.md](../TETOPATH_PREVIEW_GUI_QA.md)) is recorded
there; the icon still needs the maintainer's visual approval. Phase C's
live playhead follow (C2) is implemented; its create/key/play/scrub GUI
checklist remains. Nothing is claimed as working that is still unchecked
below.

**Related:** [tetopath-procedural-scenes.md](tetopath-procedural-scenes.md),
[tetopath-live-renderer.md](tetopath-live-renderer.md),
[osl-shader-authoring.md](osl-shader-authoring.md),
[tetopath-render-gui.md](tetopath-render-gui.md).

A "breathing fractal" here is a Mandelbulb whose shape parameters move
smoothly with time, so the form appears to inhale and exhale. The effect is
not a shader trick: tetopath already carries the parameters per plan, and the
host changes them between frames.

This note answers three questions:

1. What can tetopath do today, and what does Operandi have to grow?
2. Which routes are honest, and what does each cost?
3. What is a concrete, smooth animation recipe — one that can be rendered
   today outside Operandi, and the same one expressed in Operandi once the
   item and channels exist?

---

## 1. What tetopath gives us

`OslSdf` is a first-class scene item in tetopath's `.mrx` format. Its
built-in programs are 0 (the Mandelbulb) and 1 (the Menger sponge), with the
CPU reference in
[`osl_sdf.h`](../../development/tetopath/src/include/tetopath/osl_sdf.h) and
the Metal mirror in `gpu/kernels.metal`. The plan record is `PlanSdf`
([`plan.h`](../../development/tetopath/src/include/tetopath/plan.h)):

| Channel | Type | Default | Validated range |
| --- | --- | --- | --- |
| `program` | int | 0 | 0 = Mandelbulb, 1 = Menger sponge |
| `boundsMin` / `boundsMax` | colour (vec3) | ±1.5 | min < max on every axis |
| `epsilon` | float | 0.001 | > 0 |
| `maxSteps` | int | 128 | 1..4096 |
| `maxDistance` | float | 100 | > 0 |
| `stepScale` | float | 0.9 | 0.1..1 (fraction of the distance estimate) |
| `power` | float | 8 | > 0; Mandelbulb only |
| `iterations` | int | 10 | 1..64; 5 for a Menger sponge in Operandi |
| `center` | colour (vec3) | 0,0,0 | scene-space centre |
| `scale` | float | 1 | > 0 (world size of the field) |
| `bailout` | float | 2 | > 0; Mandelbulb only |
| `material` | string | — | a `Material` item name |

Two facts matter for animation:

- `PlanSdf.power`, `center`, `scale` and `bailout` are described in the
  header as "animated without a recompile": the Metal kernel reads them from
  the `OslSdf` GPU record (`s.params.x` is power), so changing them rebuilds
  the **plan**, not the shader.
- There is no transform on an SDF item. Placement is `center` and `scale`
  only. The field is isotropic; rotation and non-uniform scale cannot be
  represented.

tetopath also has a `FrameClock` (`frame_clock.h`) that maps elapsed time to
frames and sample streams, but it is used by the supervisor for frame
discrete rendering, not to feed OSL `time`/`frame`. In the current render
path `ShaderEvalContext.time` and `.frame` are never assigned, so an OSL
shader cannot drive a breathing effect. The OSL roles `sdf`, `volume` and
`displacement` are also explicit refusals in `osl_program.h`. An OSL-only
fractal is therefore not a path today.

`OslSdf` works in tetopath's **live** scene too: `live.cpp` classifies it as
a shape, routes its field channels to the geometry domain, and a changed
`power` or `scale` starts a new plan. This is the mechanism a host uses to
breathe it.

---

## 2. What Operandi has, and the gap

Operandi's neutral render packet is `RenderMesh` + `Settings`
([`packet.rs`](../../crates/operandi-tetopath/src/packet.rs)). It has:

- meshes, cameras, lights, environments, materials, shader trees;
- animation of item transforms (`pos.X`, `rot.Y`, `scl.Z`) and material or
  layer channels;
- a mesh-operation stack (generators, deform, selection) but no SDF,
  isosurface or volume item;
- no marching-cubes/isosurface code; `operandi-remesh` is QuadriFlow
  retopology, not meshing from a field;
- a Preview that restarts when `renders_differently` sees a change, checked
  every 200 ms (`SCENE_CHECK` in `preview_ui.rs`).

So the gap is not the renderer. It is four things on the Operandi side:

1. a scene item that holds a fractal's parameters;
2. a neutral way to carry it to a renderer;
3. animation channels for those parameters;
4. a Preview that follows the playhead closely enough to look smooth.

---

## 3. The routes, honestly compared

### Route A — first-class SDF item through the neutral packet (recommended)

Add an `SdfItem` (Mandelbulb first) to `operandi-core`, carry it in the
neutral packet as a new `RenderSdf` value, and have the tetopath adapter emit
`OslSdf` items.

- **What breathes:** `power`, `scale`/item scale, `center`. All are real SDF
  plan values, so the renderer raymarches the animated shape, not a
  displacement of a mesh.
- **Engines:** tetopath renders it. Cycles cannot; it must say so (see
  Phase D), or use Route B as a conversion.
- **Cost:** the largest single item, but it is additive: a new optional
  item field, a new channel table, new commands, one packet item, viewport
  bounds, Properties rows. No tetopath changes.
- **Risk:** an SDF item is a new scene concept; selection, picking, transform
  semantics and save/reopen all need decisions (Section 6).

### Route B — polygonise the Mandelbulb into a mesh

Marching cubes over the same distance estimator, at a user-chosen
resolution, into an ordinary mesh item.

- **What breathes:** an item's scale (`scl.X/Y/Z`) — a uniform swell — is
  free and animates today. A true shape change needs the mesh regenerated
  per frame (topology churn, slow) or a baked sequence.
- **Engines:** Cycles and tetopath both render it. No scene-format or packet
  change.
- **Cost:** a correct watertight mesher, resolution/progress UI, normals,
  threading, tests. The mesher is the hard part; the rest reuses meshes.
- **Honesty:** it is a tessellated approximation, not SDF support. Record it
  as a conversion, like a Boolean result.

### Route C — tetopath-only demo scene (no Operandi content)

Keep the fractal in a `.mrx` fixture and breathe it with a small host loop
(rewrite `power`, render each frame). This is the recipe in Section 4. It
proves the renderer and the look, and it is the fastest way to see a smooth
result. It does not make the fractal authorable in Operandi.

### Route D — OSL shader "fractal look"

A pattern/surface shader with animated noise or a Mandelbulb-like pattern on
a mesh. Today this cannot work: OSL `time`/`frame` are not fed, the
`sdf`/`displacement`/`volume` roles are refused, and Cycles has no OSL
interpreter in our build. Not a path until tetopath grows those roles.

### Route E — volume item

tetopath v3 has `Volume` items with `.tpvol` payloads and a frame selector;
Cycles renders volumes. Operandi has no volume item or volume authoring.
This is a much larger feature than Route A and does not give a sharp
Mandelbulb surface. Not now.

### Recommendation

Do **Route A** for the real feature, in the phases below, and keep **Route
B** as an optional second deliverable if the maintainer wants fractal
geometry that also renders in Cycles. **Route C** is the acceptance scene
and the "does it look good?" test that can run before any Operandi code.

---

## 4. A smooth animation recipe scene

### 4.1 The shape of a smooth breath

Use a raised cosine, not linear keys:

```
u(f)      = 0.5 - 0.5 * cos(2*pi * f / N)     // 0 at f=0, 1 at f=N/2, 0 at f=N
power(f)  = 8.0 + 0.8 * u(f)                  // 8.0 .. 8.8
scale(f)  = 1.0 + 0.04 * u(f)                 // 1.00 .. 1.04 (world size)
```

- `u` has zero slope at both ends, so a loop seam is invisible and there is
  no overshoot.
- The breath pauses at the bottom and top, which reads as breathing rather
  than a mechanical pulse. If a continuous sine through the bottom is wanted,
  use four keys per cycle with `Auto` handles instead (Section 4.4).
- Keep `epsilon`, `maxSteps`, `maxDistance`, `iterations` and `bailout`
  constant during the shot. Changing quality settings mid-shot makes the
  surface and the noise move in steps.

Suggested timing: `N = 96` frames at 24 fps (4 s per breath), or `N = 120`
(5 s) for a calmer piece. Render frames `0..N-1`; frame `N` equals frame 0,
so do not render both when the result loops.

### 4.2 The scene

A minimal, complete `.mrx` (this renders with tetopath's CLI today). It uses
a dark sky, a warm key, a cool rim and a metal surface so the moving lobes
read in the highlights; the plane is optional grounding.

```json
{
  "format": "tetopath-scene",
  "version": 1,
  "items": [
    {
      "id": 1,
      "name": "camera",
      "type": "Camera",
      "channels": {
        "position": {"type": "color", "v": [0.0, 0.55, 3.9]},
        "target": {"type": "color", "v": [0.0, 0.05, 0.0]},
        "up": {"type": "color", "v": [0.0, 1.0, 0.0]},
        "fov": {"type": "float", "v": 38.0},
        "fStop": {"type": "float", "v": 0.0}
      }
    },
    {
      "id": 2,
      "name": "sky",
      "type": "SkyLight",
      "channels": {
        "skyColor": {"type": "color", "v": [0.015, 0.02, 0.035]},
        "groundColor": {"type": "color", "v": [0.006, 0.006, 0.008]},
        "intensity": {"type": "float", "v": 1.0}
      }
    },
    {
      "id": 3,
      "name": "key",
      "type": "SunLight",
      "channels": {
        "direction": {"type": "color", "v": [-0.45, -0.9, -0.55]},
        "color": {"type": "color", "v": [1.0, 0.93, 0.84]},
        "intensity": {"type": "float", "v": 4.0}
      }
    },
    {
      "id": 4,
      "name": "rim",
      "type": "SunLight",
      "channels": {
        "direction": {"type": "color", "v": [0.7, -0.2, 0.5]},
        "color": {"type": "color", "v": [0.35, 0.55, 1.0]},
        "intensity": {"type": "float", "v": 1.6}
      }
    },
    {
      "id": 5,
      "name": "kernel",
      "type": "KernelSettings",
      "channels": {
        "mode": {"type": "string", "v": "PathTracer"},
        "maxDepth": {"type": "int", "v": 4},
        "adaptive": {"type": "bool", "v": false},
        "resolution": {"type": "string", "v": "1280x720"}
      }
    },
    {
      "id": 6,
      "name": "bulbMat",
      "type": "Material",
      "channels": {
        "model": {"type": "string", "v": "Metal"},
        "albedo": {"type": "color", "v": [0.62, 0.66, 0.74]},
        "roughness": {"type": "float", "v": 0.32}
      }
    },
    {
      "id": 7,
      "name": "floorMat",
      "type": "Material",
      "channels": {
        "model": {"type": "string", "v": "Diffuse"},
        "albedo": {"type": "color", "v": [0.05, 0.055, 0.065]},
        "roughness": {"type": "float", "v": 0.9}
      }
    },
    {
      "id": 8,
      "name": "floor",
      "type": "Plane",
      "channels": {
        "y": {"type": "float", "v": -1.45},
        "material": {"type": "string", "v": "floorMat"}
      }
    },
    {
      "id": 9,
      "name": "mandelbulb",
      "type": "OslSdf",
      "channels": {
        "program": {"type": "int", "v": 0},
        "boundsMin": {"type": "color", "v": [-1.5, -1.5, -1.5]},
        "boundsMax": {"type": "color", "v": [1.5, 1.5, 1.5]},
        "epsilon": {"type": "float", "v": 0.001},
        "maxSteps": {"type": "int", "v": 256},
        "maxDistance": {"type": "float", "v": 20.0},
        "stepScale": {"type": "float", "v": 0.9},
        "power": {"type": "float", "v": 8.0},
        "iterations": {"type": "int", "v": 10},
        "center": {"type": "color", "v": [0.0, 0.0, 0.0]},
        "scale": {"type": "float", "v": 1.0},
        "bailout": {"type": "float", "v": 2.0},
        "material": {"type": "string", "v": "bulbMat"}
      }
    }
  ]
}
```

Notes on the choices:

- The camera is close enough that the fractal fills the frame at power 8,
  and the framing still holds at 8.8 because the bulb stays inside
  `boundsMin`/`boundsMax`.
- `fStop: 0` is a pinhole. Depth of field would blur the moving surface and
  add render time; leave it off for the first pass.
- The plane sits below the bound box. The SDF casts shadows in tetopath
  (`sdf` is in the occlusion path), so the bulb grounds itself.
- `Metal` uses `albedo` as its F0, so the two suns give a warm/cool split.
  For a matte sculpture, switch to `Diffuse` and roughness 0.7.

### 4.3 Rendering it today, outside Operandi

tetopath's CLI has no SDF animation flag, so rewrite the two parameters per
frame and render each scene. This is deterministic and needs no renderer
change:

```bash
mkdir -p frames
python3 - <<'PY'
import json, math, os, subprocess
N, FPS = 96, 24
base = json.load(open("breathing-mandelbulb.mrx"))
bulb = next(i for i in base["items"] if i["type"] == "OslSdf")
for f in range(N):
    u = 0.5 - 0.5 * math.cos(2 * math.pi * f / N)
    bulb["channels"]["power"]["v"] = 8.0 + 0.8 * u
    bulb["channels"]["scale"]["v"] = 1.0 + 0.04 * u
    path = f"frames/breathing-{f:04d}.mrx"
    with open(path, "w") as out:
        json.dump(base, out)
    subprocess.run([
        "tetopath", "render", path,
        "-o", f"frames/breathing-{f:04d}.tga",
        "--spp", "64",
        "--res", "1280x720",
        "--dither",
    ], check=True)
PY
ffmpeg -framerate 24 -i frames/breathing-%04d.tga \
       -c:v libx264 -pix_fmt yuv420p breathing.mp4
```

For a quick look, use `--spp 16` and `640x360`; for a final, raise the
samples. Keep `--adaptive` off (or the threshold fixed) and do not add
motion blur: tetopath's frame clock is frame-discrete, so smoothness comes
from small parameter steps plus identical sampling, not from a shutter.

### 4.4 The same recipe in Operandi, once Phase C lands

The animation is two channels on the SDF item: `power` (new) and `scl`
(existing item transform, uniform). Key the extremes with SmoothFlat and
turn Cycle on for a seamless loop:

```text
operandi.sdf.create type:mandelbulb          # id becomes, say, 12
operandi.key.add channel:12:power frame:0  value:8.0
operandi.key.add channel:12:power frame:48 value:8.8
operandi.key.add channel:12:power frame:96 value:8.0
operandi.curve.interpolation type:smoothFlat channels:12:power
operandi.curve.cycle channels:12:power on:true

operandi.key.add channel:12:scl.X frame:0  value:1.00
operandi.key.add channel:12:scl.X frame:48 value:1.04
operandi.key.add channel:12:scl.X frame:96 value:1.00
operandi.key.add channel:12:scl.Y frame:0  value:1.00
operandi.key.add channel:12:scl.Y frame:48 value:1.04
operandi.key.add channel:12:scl.Y frame:96 value:1.00
operandi.key.add channel:12:scl.Z frame:0  value:1.00
operandi.key.add channel:12:scl.Z frame:48 value:1.04
operandi.key.add channel:12:scl.Z frame:96 value:1.00
operandi.curve.interpolation type:smoothFlat channels:12:scl.X,12:scl.Y,12:scl.Z
operandi.curve.cycle channels:12:scl.X,12:scl.Y,12:scl.Z on:true

operandi.time.range start:0 end:96
operandi.time.set frame:0
```

SmoothFlat is Operandi's default slope and is the "ease in and out" shape:
zero slope at every key, no overshoot. For a more sine-like motion (maximum
speed as it passes the rest shape), put a second pair of keys at the bottom
crossings with `Auto` handles, or author the curve as a few more keys; do
not use `Stepped` or `Linear` for a breath.

Add a tiny vertical bob if wanted (`pos.Y`: 0 → 0.03 → 0), same curve. Keep
the amplitude small; the fractal changing shape is the effect, and too much
motion reads as noise.

### 4.5 Making the live Preview smooth

The ordinary path checks the scene every 200 ms and restarts after a 120 ms
settle, so the live view updates at roughly 5 Hz. That is fine for judging a
still, and it is what scrubbing and Automatic Updates still use. While the
timeline *plays*, Phase C2 follows the playhead instead:

- **Follow Playhead While Playing** (Options, on by default; needs
  Automatic Updates) makes the Preview start a new generation whenever the
  posed scene differs from the one on screen, without the 200 ms check or
  the settle wait.
- **Playback Samples** (Preview Settings, default 16) caps those
  generations. It is a ceiling: a lower **Samples** setting still wins, and
  the adaptive minimum cannot outlast it.
- At most one generation is in flight. A follow waits until the generation
  on screen has shown a frame, so a slow scene keeps the previous pose
  rather than a blank window, and cancels/restarts only then.
- Restarts are at least 80 ms apart (`PLAYBACK_INTERVAL`), so a fast UI
  frame rate cannot start generations in a busy loop. On this machine a
  changed Mandelbulb pose reaches its first frame in a median 56 ms
  (49–85 ms after the cold first pose; `playback_plan_rebuild_sweep`). The
  follow therefore reaches about 12 poses a second, which reads as a smooth
  slow breath.

Each pose is still a full live generation: tetopath classifies `OslSdf`
field changes as geometry, so the plan is rebuilt. The app's packet
translation (including the scene's meshes) also runs again; a scene with
heavy meshes should keep Follow Playhead off or expect a lower rate. The
frame-range render remains the way to get a clean final. With Automatic
Updates off, playback changes the scene but the Preview waits for Reset
Render, exactly as an ordinary edit does.

---

## 5. Phased plan

### Phase 0 — decisions (settled 2026-12-03)

| Question | Decision |
| --- | --- |
| Route | **Route A first**: a first-class Mandelbulb SDF item carried in the neutral packet to tetopath. Route B (polygonise) stays optional, Phase E. |
| Placement | **Reuse the item transform**: position and uniform scale move the SDF item with the ordinary tools and animation channels. Rotation and non-uniform scale are reported as unrepresentable, never silently dropped. |
| Cycles | **Report only** in this milestone: the capability panel and the scene note say Cycles does not draw the SDF item. The mesh conversion stays a later option. |
| Preview pacing | **Accept ~5 Hz** from the existing 200 ms scene check. Playhead-following live preview is optional Phase C2, not part of the first slice. |
| Programs | **Renderer first**: a program is added to tetopath, then exposed in Operandi. Program 0 was the first slice; program 1 (Menger sponge) was added 2026-12-03, then programs 2 (quaternion Julia) and 3 (Mandelbox) on the same path, then 4 (quaternion Mandelbrot), the Julia's fixed-constant sibling, then 5 (Sierpinski tetrahedron), the first fold family after the bulb/box pair, then 6–10 (Mandelbulb Julia, Burning Ship, Mandelbar, Celtic and bicomplex) on 2026-12-04 with no layout change. |

- [x] Route: Route A first, Route B optional later.
- [x] Placement: item transform, rotation/non-uniform scale reported.
- [x] Cycles: report-only.
- [x] Preview: accept ~5 Hz; C2 later if wanted.
- [x] Program: renderer first; Mandelbulb (0) in the first slice, Menger (1) added 2026-12-03.
- [x] Open questions in Section 7 remain for review, not blockers.

**Phase 0 is complete.** Phase A can start; no scene-format or packet code
was written before these answers.

### Phase A — the SDF item in `operandi-core` (no renderer)

- [x] New `SdfItem` data (Mandelbulb program, power, iterations, bailout,
      epsilon, max steps, max distance, base scale, bounds, material tag) as
      an optional field on `Item`, serde-defaulted and skipped when absent;
      bump the native scene version. (No material tag yet; the packet uses the
      scene's clay Material.)
- [x] Item kind and icon: a new `Icon` variant from the icon studio
      (rendered, contact-sheet review); no SVG. `Icon::TreeSdf` (slug
      `tree-sdf`) is rendered from
      `tools/icon-studio/icons/tree-sdf.opscene` and used by the Items list
      and the Add Item catalog. *Done 2026-12-05; the artwork waits for the
      maintainer's visual approval.*
- [x] Commands: create/delete/set program parameters, undoable (`AddItem`
      `Mandelbulb` and `Command::EditSdf` in `editor.rs`, one registry line
      each); `operandi.sdf.*` names stay provisional.
- [x] Channel table `sdf_channels.rs` for `power`, `iterations`, `bailout`,
      `epsilon`, `maxSteps`, `maxDistance`, `stepScale` and `scale`; registered in
      `channels.rs::TABLES` and keyed through the animation system.
- [x] Save/reopen and undo/redo coverage (`sdf_items.rs`). `EditSdf` is a
      UI-only command like `EditCamera`, so the registry contract test does
      not enumerate it; `AddItem` `Mandelbulb` is the registry path.
- [x] Viewport: draw the bound box and the item name; no raymarched preview
      in the viewport (cost); picking uses the box. (The solid march box
      draws, and the generic item label covers the name when Show Label is
      on. In Item mode a click inside the box selects the item; a mesh in
      front still wins, and hidden or Select No boxes are passed over. See
      `viewport/pick_sdf.rs` and `pick_sdf_tests.rs`.)
- [x] Properties rows with the same ranges and defaults as `PlanSdf`.
- [x] Transform semantics: move/scale the item (uniform) and report a
      rotated or non-uniformly scaled SDF item; do not silently drop it.

**Acceptance criteria**

1. A Mandelbulb item can be created, renamed, hidden, selected, deleted,
   undone, redone, saved and reopened; its id is stable.
2. Parameters default to tetopath's values and reject out-of-range input
   (iterations 1..64, maxSteps 1..4096, epsilon/scale/power/bailout > 0,
   bounds min < max).
3. `power` and the uniform scale are keyable; changing the playhead changes
   the item's posed values.
4. A rotated or non-uniformly scaled SDF item is reported, not silently
   rendered as a different shape.
5. The full tier passes; save/reopen and undo/redo tests cover the new item
   and its row edits.

### Phase B — the neutral packet and the tetopath adapter

- [x] Add `RenderSdf` (program and `PlanSdf`-shaped fields) to
      `operandi-cycles`, and a `scene_sdfs(scene)` reader next to
      `scene_meshes`. The list is on `Settings`; Cycles ignores it and the
      app reports it.
- [x] `packet::build_packet` emits one `OslSdf` item per SDF item, with the
      fixture's channel names, a default clay `Material` item and a name
      link. No OSL surface on an SDF item in this slice; there is no per-SDF
      material tag yet, so a tag has no OSL to report.
- [x] Map placement: `center` from the world translation, `scale` from the
      uniform item scale times the base scale, and `bounds` scaled around the
      centre. A rotated/non-uniform transform is a report entry.
- [x] `preview_ui::preview_request` / `Request::settings` fill the list from
      the filtered scene, so Only Selected / Only Visible behave.
- [x] `renders_differently` includes the SDF list, or the Preview will not
      restart when only `power` changes.
- [x] Capability report: the Cycles section names each SDF item it does not
      draw; tetopath's positive list gains the Mandelbulb SDF.
- [x] Packet unit tests: a one-mesh/one-SDF scene has both items, the SDF's
      channels match the fixture, the material link resolves, and an
      out-of-range value is an error naming the channel.

**Acceptance criteria**

6. The same `.mrx` a test builds from an Operandi scene renders through
   tetopath's CLI and through the live session (Metal, opt-in test), with the
   same framing and the same fractal.
7. The Preview's capability panel names the SDF item under tetopath and under
   Cycles, and no engine silently draws nothing.

**Program 1 — Menger sponge (added 2026-12-03)**

tetopath dispatches both programs through one CPU and one Metal entry point
(`sdf_program_distance`); `render.cpp` accepts programs 0 and 1. The smoke
test covers the plan, a corner hit, the centre through-hole miss, a shadow ray
and a CPU image. Operandi has `SdfProgram::MengerSponge` (number 1,
`mengerSponge` in JSON), a separate Add Item entry (`sdf.menger`), its own
defaults (fold depth 5), and hides Power/Bailout because the sponge has no
escape radius. Add, undo/redo and save/reopen are covered in `sdf_items.rs`.

### Phase C — breathing in the Preview

- [x] `preview_ui` restarts on the posed SDF value: `set_current_time`
      poses the document, `renders_differently` compares the SDF, and
      `a_keyed_sdf_value_restarts_the_preview` locks it. Playback is the
      same path, one posed frame at a time.
- [x] C2: the live Preview follows the playhead (Section 4.5). The Preview
      Settings' **Playback Samples** cap (default 16) and the Options'
      **Follow Playhead While Playing** switch (on by default, needs
      Automatic Updates) drive `preview_ui::follow_playhead`: at most one
      generation in flight, the previous pose kept until a frame arrives,
      and no restart closer than `PLAYBACK_INTERVAL` (80 ms). Tests:
      `playback_follows_the_playhead_at_the_playback_cap`,
      `playback_follow_waits_for_the_first_frame`,
      `playback_samples_is_a_cap_not_a_new_target`; the ignored
      `playback_plan_rebuild_sweep` measured median 56 ms to a new pose's
      first frame (49–85 ms warm) at 640×360/16 spp.
- [x] A focused test: a keyed `power` curve at frames 0/24/48 gives three
      different posed values (the ones `scene_sdfs` reads); frame 0 and frame
      96 match when Cycle is on (`sdf_items.rs`). A second test builds a
      packet at three powers and checks the emitted `OslSdf` follows
      (`packet.rs`); neither renders a frame.
- [ ] GUI checklist: create, key, play, scrub, render range; the SDF item
      under Only Selected and Only Visible.

**Acceptance criteria**

8. With Automatic Updates on, playing the range changes the rendered fractal
   over time; with it off, the picture waits for Reset Render (the Preview
   has no separate Apply). Scrubbing to a frame shows that frame's shape
   after the ordinary check and settle. A saved and reopened scene breathes
   the same. The follow and cap are covered by the tests above; the create,
   key, play and scrub gesture itself is still on the GUI checklist.

### Phase D — Cycles honesty and docs

- [x] With Cycles as the engine, the capability panel says the SDF item is
      not rendered (and why); the picture is not silently missing it.
      `cycles_capabilities_name_the_sdf_item_it_cannot_draw`.
- [ ] If the maintainer chooses conversion: a `Create Fractal Mesh` command
      (Route B) with a resolution control, progress, undo, and a note that it
      is a tessellation, not SDF support.
- [x] Update `tetopath-procedural-scenes.md` (the "deferred" section), the
      live-renderer status and `TRACKER.md`. (2026-12-05: Route A marked
      built, the SDF slice's clay-only limits superseded by Phase F, the
      tracker's pending list corrected.)

### Phase E — optional Route B (polygonise)

- [ ] A distance-estimator sampler and marching-cubes mesher in core, on a
      worker thread, with a triangle budget.
- [ ] Command and dialog: resolution, bounds, progress, cancel, undo.
- [ ] Tests: a sphere field meshes to a closed surface with outward normals;
      a Mandelbulb at low resolution is non-empty and watertight; cancel
      leaves the scene unchanged; save/reopen.
- [ ] Breathing by item scale works today; per-frame regeneration is an
      explicit bake, not a live effect.

### Phase F — SDF materials and tetopath shaders (landed 2026-12-03)

The SDF item currently gets a generated clay `Material` and has no tag of its
own. This phase gives each SDF item one material tag and reuses the mesh
material pipeline — the same `Scene::materials` entry, shader tree surface and
`Material.osl` program — so a fractal can be shaded like any other surface.
It adds no new material model.

**Status.** Landed 2026-12-03. Operandi carries the tag (`SdfItem.material`),
the channel, the Properties row, `RenderSdf.material`/`shader`, the shared
`tagged_surface` helper and the tag-grouped packet. tetopath needed no renderer
change: `osl_shader_plan_smoke` now covers `OslSdf` + `Material` + `OslShader`
(plan program set, CPU refusal by name, Metal image difference). The capability
panel names the CPU-oracle OSL refusal and `pattern` as unsupported, and
`closure` as bound. Implementation items below stay as the record.

**What tetopath already supports (verified in its source, 2026-12-03)**

- `PlanSdf.material` is a string naming a `Material` item. The packet already
  emits one (`sdfMat{index}`) and links it by that name; the material has only
  the render settings' clay values today.
- A `Material` may carry an OSL program (`material.osl_item`). `surface` and
  `closure` programs compile and bind; a closure is limited to the transport's
  supported lobe set. `pattern` is a named plan error
  (`compile_plan_osl_programs` in `src/core/render.cpp`).
- Metal shades *any* hit through its material: `ray_sdf` sets
  `best.material = s.meta.z`, and the transport dispatches that material's OSL
  program for the hit. `make_osl_hit` gives SDF hits `P` = the scene-space hit
  point, `N`/`Ng` from the field, `u = v = 0`, and an identity object matrix.
  There is no separate SDF shading path to extend.
- The CPU oracle has no OSL interpreter and refuses an OSL plan by name. So
  **OSL on an SDF is Metal-only** (live Preview / GPU render); the CPU/CLI path
  reports it. This is the same limitation as OSL on meshes, not a new one.
- Operandi's OSL roles are `surface`, `closure` and `pattern`; tetopath names
  `sdf`, `volume` and `displacement` as refusals. An OSL program cannot *be* the
  distance field in this plan — it can only shade the surface the field
  produces.

**Decisions**

1. **One tag per SDF item.** `SdfItem.material: String`, empty meaning
   `Default`, matching `Face::material`. There are no per-face materials on an
   SDF: the field is one surface.
2. **Reuse the stored material and shader tree.** The tag resolves through
   `Scene::materials` and `scene.shading_tree()` exactly like a mesh tag. The
   SDF has no part, selection sets or UVs, so those tree rows keep their
   defaults. Texture locators still apply if the tree reads them.
3. **One Material per tag, shared.** The packet emits one `Material` and one
   `OslShader` per distinct SDF tag however many SDF items use it, and links
   each SDF's `material` channel to the generated Material's name.
4. **OSL is reported honestly.** A tag with an OSL surface or closure shades
   the SDF on tetopath's Metal path; the Preview's capability panel says the
   CPU oracle and Cycles do not. A `pattern` role stays the existing named
   refusal.
5. **`P` is scene space.** Because an SDF item bakes its centre into the field,
   an OSL shader's `P` is the world/scene hit point, not an item-local point.
   Document this where the shader globals are described.
6. **No UVs.** Image textures that need `u`/`v` read 0 on an SDF. Report that,
   or leave the row at its constant, rather than silently sampling one texel.
   Planar/triplanar projection is a later projection feature, not part of this
   phase.

**Work items**

- [x] `SdfItem.material: String` (serde default, empty = `Default`), an
      `SdfEdit::Material` row, and validation/normalisation (trim; empty is
      allowed). Default stays empty, so existing scenes keep the clay render.
- [x] A `material` text channel in `sdf_channels.rs` and the `item.channel`
      getter/setter, so scripts can assign a tag. Undo is the ordinary
      `EditSdf` step.
- [x] Properties: a Material row with a combo of `scene.material_names()` and
      free text. Show whether the chosen tag has an OSL program, and the
      shader tree's material name, so the user can see what will shade it.
- [x] `RenderSdf.material: String` and `scene_sdfs` filling it from the item.
      This is a neutral packet field; Cycles still ignores the whole SDF list.
- [x] Extract the per-tag surface evaluation currently inlined in
      `scene_meshes_of` into one helper taking `(scene, item, tag, part, sets,
      has_uvs)`; meshes and SDFs call it. It returns the `Principled` surface,
      the `RenderShader` and the tag's `OslShader`, so the packet can emit the
      same Material channels and OSL link for both.
- [x] Packet: group SDFs by tag, emit one Material per tag with the helper's
      channels, link the tag's OSL, and point each `OslSdf.material` at that
      Material. Keep the current `sdfMat…` naming scheme to avoid colliding
      with mesh `mat{index}` names.
- [x] Tests: `sdf_items.rs` covers the tag default, edit, undo/redo and
      save/reopen; `sdf_channels` covers get/set; the packet covers one Material
      per tag (two SDFs sharing one tag produce one Material and one OSL link)
      and the empty-tag fallback; `scene_sdfs` carries the tag.
- [x] Report SDF material caveats: a `pattern` OSL role (tetopath refuses it
      by name), an image texture that needs UVs, and (when the selected engine
      is the CPU oracle) that the OSL program cannot run there. The stale
      "only `surface` binds" note is gone: `closure` binds, and only `pattern`
      is a named plan refusal.
- [x] tetopath: no renderer change was needed. `osl_shader_plan_smoke` has a
      plan smoke with `OslSdf` + `Material` + `OslShader` (the SDF material's
      `osl_program` is set and the program compiled, the CPU oracle refuses it
      by name) and an opt-in Metal image test (a constant OSL albedo on an SDF
      changes the picture from the no-OSL control).
- [x] Docs: this note, `osl-shader-authoring.md` (SDF surfaces are now a
      shading target) and the tracker row; the old claim that OSL on an SDF is
      unsupported is corrected.

**Acceptance criteria**

9. An SDF item assigned a stored material tag renders that tag's colour and
   roughness in tetopath, not the clay; two SDFs sharing a tag share one
   Material item and one OSL program.
10. An OSL `surface` on that tag changes the SDF's shading on Metal; the live
    Preview shows it, and the CPU oracle refuses it by name. The capability
    panel says which engine can draw it.
11. Changing the tag is one undo step, save/reopen keeps it, and an empty tag
    uses `Default` exactly as an untagged mesh does.
12. A `pattern` OSL role, a UV-requiring image texture, or a tag with no
    stored material is reported, never silently shaded as something else.
13. The existing placement checks (rotation, non-uniform scale) still apply;
    materials do not alter the field's shape or bounds.

**Not in this phase**

- An OSL `sdf` role that authors the distance field itself. tetopath refuses
  it; that would be a renderer feature first.
- Per-face materials on an SDF (the field is one surface).
- UV-mapped image textures on SDFs; planar/triplanar projection comes later.
- Cycles drawing SDFs (still report-only).

---

### Phase G — formula families: base programs, a warp stack and traps (planned 2026-12-03)

The two built-ins cover the classic bulb and sponge. The paid Vectron packs
(Machina Infinitum) sell a different thing: a handful of related SDF formulas,
presets, materials and tutorials. Their own pages describe 4–10 formulas per
pack and an "Uber Mandelbulb" with 25+ parameters. None of that is proprietary
geometry — the families are published, and the value is curation. This phase
extends Operandi's SDF family on the same renderer-first path without copying
the packs' OSL, names or presets.

**Clean-room note.** The packs are paid and their OSL is not licence-compatible
with this GPLv3 repository. Do not open or copy their formulas. Everything here
is derived from published mathematics (Mandelbulb: White and Nylander;
Mandelbox: Tom Lowe; Kleinian and Apollonian: Knighty; Koch and Sierpinski
folds: the standard IFS construction) and from Operandi/tetopath code. If a
specific pack look is wanted, use reference images only.

Judging by the packs' descriptions, the families map roughly as: "folding
brot" → a Mandelbox (box fold + sphere fold); "AmazingKoch" → an IFS Koch
fold; "Organica" → sphere folds plus smooth blends (the blend is a combine
feature this phase does not add, so we get the folds but not the blobs);
"Warp Box" → a box base with domain warps; "Uber Mandelbulb" → one heavily
parameterised bulb. These are the public families; the exact pack variants are
theirs.

**Three kinds of extension, and why not one VM**

1. **Base programs** — the distance field itself, with its own iteration loop
   and derivative tracking: Julia (quaternion), Mandelbox, Kleinian,
   Apollonian, Koch, Sierpinski. Hand-written on both sides, like programs 0
   and 1. This is where exactness and speed come from.
2. **A short warp stack** — domain deformations applied once to the query
   point before the base: mirror, rotate, scale, box fold, sphere fold, twist,
   bend, repeat. This turns a Menger into a twisted sponge or a box into a
   "Warp Box"-like hybrid, at one pass per distance evaluation.
3. **Orbit traps** — values gathered during the base's iteration (nearest
   approach, escape iteration) that a shader can use. This is where much of the
   packs' visual signature comes from; it belongs with Phase F materials, not
   with the field itself.

A generic SDF interpreter (an OSL `sdf` role or a bytecode VM) is deliberately
not the first move. The DE runs once per march step and four more times for the
normal; a branchy interpreter over an op list multiplies that cost, Metal has no
recursion, and the existing 80-byte `OslSdf` has no room for a variable program.
A fixed warp array plus hand-written bases is the version that stays fast and
testable.

**Decisions**

1. **Programs stay enum-numbered and renderer-first.** Every new family is
   accepted by tetopath's plan reader, CPU and Metal before Operandi exposes
   it, as Phase 0 decided.
2. **One row table per program.** `SdfProgram` gains a row table (the
   parameters that program actually uses), which replaced the
   `has_power_and_bailout` bool. The Properties tab, validation and the packet
   read the same table, so a row a program does not use is hidden and refused,
   as Menger's power and bailout are today.
3. **Program-specific parameters are explicit fields**, not a generic
   `p1..p4`: `julia_c` (four components), `fold_scale`, `min_radius`,
   `fixed_radius`, and the trap fields later. Each is serde-defaulted and
   refused when the program does not use it.
4. **Warps are a fixed, ordered list, at most 16.** Each entry is
   `(kind, axis, amount, amount2)`; order matters and is what the user sees.
   They are structural, not keyable, in v1: changing one rebuilds the plan.
   Breathing continues to animate `power`, `iterations` and scale.
5. **Exact versus approximate is stated per warp.** Mirror, rotate, scale, box
   fold and sphere fold are distance-preserving up to a scale factor the DE
   divides out. Twist, bend and repeat are approximate; they use the item's
   `step_scale` (default 0.9, the march's current factor) and are only shipped
   with a no-hole test at a lower value.
6. **The march box remains the authority.** Warps do not grow the bounds; the
   viewport's existing box shows what will be marched. A warp that leaves it
   clips, and the docs say so.
7. **No pack names or presets.** Shipped presets are Operandi data (program +
   warps + parameters) with our own names.
8. **Traps are a spike, not a promise.** Whether an OSL surface can read a
   per-hit trap value is unverified. If it cannot, trap colouring needs a
   renderer feature first and waits.

**v1 warp set**

| Warp | Parameters | Distance estimate |
| --- | --- | --- |
| Mirror | axis mask | exact (symmetry) |
| Rotate | axis, angle | exact |
| Scale | factor | exact; distance divided by factor |
| Box fold | limit | exact (piecewise isometry) |
| Sphere fold | min radius, fixed radius | exact; distance divided by fold factor |
| Twist | axis, rate | approximate; item step scale |
| Bend | axis, radius | approximate; item step scale |
| Repeat | spacing, axis mask | exact only when the shape fits the cell; provisional |

Koch and Sierpinski are *programs*, not warps: they are loops, and a warp is
applied once.

**What tetopath changes**

- `PlanSdf`: the new program numbers and parameter fields, plus
  `std::vector<PlanWarp> warps` (kind, axis, amount, amount2).
- `render.cpp`: accept the new programs and parse a versioned warp string
  (for example `v1;twist:y:1.57;bend:x:0.5`). A bad token is a named plan
  error naming the item and the token.
- `osl_sdf.h`: one `apply_warps(s, p, &de_scale)` before
  `sdf_program_distance`, and the new base DEs next to the existing two. Keep
  the arithmetic order for the CPU half and mirror it in `kernels.metal`.
- `OslSdf`: a fixed `float4 warp[16]`, `float4 params2` (fold scale, min
  radius, fixed radius, step scale), `float4 julia_c`, and `int4 meta2` (warp
  count, trap mode, reserved). That grew the struct to 400 bytes (`kSdfBytes`,
  the `static_assert` in `kernels.metal`, `GOslSdf` in `device.mm` and
  `entries.json` move together).
- Smoke and parity tests: one point-DE test per program and per warp kind, and
  an image parity test on a warped base.

**What Operandi changes**

- `SdfProgram` variants, numbers, labels and Add Item keys; `SdfItem` fields
  and defaults; `SdfItem::for_program`.
- `SdfWarp`/`WarpKind` and `SdfItem.warps`, validated (kind, axis, finite
  amounts, at most 16).
- `SdfEdit` rows for each new parameter and for warp add/remove/reorder/edit;
  one undo step each, and `SdfItem::validate` still refuses rows a program does
  not use.
- Properties: the program's rows from the row table, and a Warps list (add,
  remove, move up/down, edit) that shows the order the DE uses.
- `sdf_channels.rs`: `operandi.sdf/*` channels for the new rows; warp
  parameters stay out of channels in v1 because they are structural.
- Packet (`operandi-cycles`' `RenderSdf` and `operandi-tetopath/src/packet.rs`):
  carry the parameters and emit one `warps` string channel per SDF.
- Scene version bump when `warps` lands: an older build must refuse the file,
  not drop the list.

**Work items**

*G1 — Julia and Mandelbox (done 2026-12-03, renderer first)*

- [x] tetopath: quaternion Julia and Mandelbox DEs, dispatch and plan
      acceptance; defaults (Julia `c = (-0.2, 0.6, 0.2, 0.2)`, power 2;
      Mandelbox `fold_scale` -1.5 (the classic box; positive 2 is allowed
      but its orbit is periodic far out, so the estimate is noisy),
      `min_radius` 0.5, `fixed_radius` 1,
      iterations 10).
- [x] Smoke and parity for both; a hit and a miss each.
- [x] Operandi: variants, row table, defaults, Add Item keys (`sdf.julia`,
      `sdf.mandelbox`), Properties rows, tests (add/undo/save/reopen,
      out-of-range, unused-row refusal).
- [x] `SdfProgram` row-table refactor; Menger keeps hiding power and bailout.

**Status (2026-12-03).** G1 landed on the Menger path: tetopath accepts
programs 2 and 3, the CPU and Metal estimators share the same arithmetic, the
`OslSdf` record grew to 112 bytes (`params2` and `julia_c`; contract version
20), and the smoke binary covers plan defaults, a hit, a miss, a normal and a
shadow for both. Operandi exposes `SdfProgram::Julia`/`Mandelbox`, `sdf.julia`
and `sdf.mandelbox`, the per-program row table, Properties rows, channels and
packet fields. Metal image parity was not added to the smoke binary; the CPU
gate and the shared formula order are the current check.

*G1b — Quaternion Mandelbrot (done 2026-12-03)*

- [x] tetopath program 4: c is the query point, `juliaW` is the w slice, the
      derivative carries the +1 term; dispatch, plan acceptance, hit/miss,
      normal, shadow and CPU image in the smoke binary.
- [x] Operandi `SdfProgram::Quaternion`, `Slice W` row, `sdf.quaternion`, Add
      Item entry, `sliceW` channel, Properties row, add/undo/save/reopen test.

Program 4 (Quaternion, added 2026-12-03) completes the quaternion pair: it is
the Mandelbrot form (c is the query point, z starts at 0, `sliceW` picks the w
section), where program 2 keeps c fixed. It reuses `julia_c[3]` as the slice,
has its own `Slice W` row and `sliceW` channel, and defaults to slice 0. The
fold-based families (Menger, Mandelbox) have no quaternion form; they stay as
they are.

*G2 — the warp stack (landed 2026-12-07, renderer first)*

- [x] tetopath `PlanWarp`, the parser, CPU `apply_warps`, the Metal mirror, the
      layout bump (144 → 400 bytes: `warp[16]`, `meta2.z`) and the DE-scale
      factor.
- [x] Operandi `SdfWarp` model, validation, packet string and Properties list.
- [x] Tests: item → packet → parse round-trip; CPU/GPU point parity; no-hole
      image test at step scale 0.9 and 0.5; undo/save/reopen; old-scene
      loading and old-build refusal (the field is `deny_unknown_fields`).

*G3 — public families*

Candidate menu, formulas, defaults and a suggested order:
[sdf-fractal-catalogue.md](sdf-fractal-catalogue.md).

- [x] Sierpinski tetrahedron (program 5, 2026-12-03): tetrahedral-mirror
      fold, no new fields, CPU and Metal DEs, plan acceptance, smoke test,
      Operandi `SdfProgram::Sierpinski`, `sdf.sierpinski`, defaults
      (iterations 12, bounds ±2) and add/undo/save/reopen tests.
- [x] Escape-time families (programs 6–10, 2026-12-04): Mandelbulb Julia
      (fixed triplex constant), Burning Ship (`abs` before the step),
      Mandelbar (conjugated y/z), Celtic (`abs` of the power's x) and the
      bicomplex Mandelbrot. No layout change; CPU and Metal DEs, plan
      acceptance, smoke coverage, and Operandi items, rows, channels,
      packet and tests.
- [x] Kleinian (program 11, 2026-12-05), Apollonian (12) and Koch snowflake
      prism (13) landed 2026-12-07, each with defaults, CPU/Metal DEs, plan
      acceptance, parity/smoke coverage, Operandi rows/channels/`RenderSdf`
      and the packet.
- [x] Polyhedral KIFS (program 14, 2026-12-07): the four regular solids as a
      `Polyhedron` row (`meta2.w`), `fold_scale` as the scale step and
      `julia_c.xyz` as the offset; CPU and Metal DEs, per-mode default
      framing, smoke/parity coverage and the Operandi item/row/channel/
      `RenderSdf`/packet wiring.
- [x] True 3D Koch surface (program 15) and bicomplex Julia (program 16) landed
      2026-12-07: the tetrahedral half-scale IFS shell with its half-thickness
      in `julia_c[0]`, and the bicomplex square with a fixed four-part
      constant and its slice in the Fixed Radius slot; CPU and Metal DEs,
      smoke/parity coverage and the Operandi item/row/channel/`RenderSdf`/
      packet wiring.
- [x] Periodic surface (program 17, 2026-12-07): gyroid, Schwarz P and
      Schwarz D behind one `Surface` row, the kind in the `variant` lane, the
      frequency in `power` and the shell half-thickness in `julia_c[0]`;
      a capped 0.5 step, CPU and Metal DEs, smoke/parity coverage and the
      Operandi item/row/channel/`RenderSdf`/packet wiring.
- [x] Add Item entries and rows; no pack names.

*G4 — traps (spike first)*

- [ ] Verify whether `make_osl_hit` can expose a trap value to an OSL
      surface. If yes: trap minimum distance and escape iteration as hit
      attributes. If no: record the renderer gap and stop.
- [ ] If it lands: a trap → shader channel test on Metal, and the CPU oracle
      reports what it cannot do.

*G5 — presets*

- [ ] A small preset library (program + warps + parameters), chosen from Add
      Item; data only, no new renderer.

**Acceptance criteria**

14. Julia and Mandelbox items render in tetopath's CPU and Metal paths with
    matching images (within the parity tolerance), and each has a smoke test
    with a hit and a miss.
15. Every new program's defaults and ranges are validated; a row the program
    does not use is hidden and refused, exactly as Menger's power and bailout
    are.
16. A warp stack changes the shape deterministically: the same stack in the
    item, the packet and a reopened scene produces the same field, and CPU and
    Metal agree at sampled points.
17. Warps do not punch holes: on the test scenes, lowering the step scale does
    not change which pixels hit, and the estimate does not exceed a
    brute-force distance at sampled points.
18. Warp edits are bounded (at most 16), validated, one undo step each, and
    survive save/reopen; an older build refuses a scene containing warps.
19. Each new family has an Add Item entry, a Properties tab, a command/name key
    and tests; no paid-pack name or preset is shipped.
20. (G4 only) A trap value reaches a shader and changes the picture on Metal;
    if the renderer cannot expose it, the plan records that and the feature is
    not claimed.

**Not in this phase**

- A generic SDF VM or an OSL `sdf` role that authors the field itself.
- Smooth-min blobs or booleans between SDF items (a combine feature, not a
  warp).
- Animating warp parameters; v1 rebuilds the plan when one changes.
- Exact reproduction of a paid pack's presets or names.
- Rotation of the item transform (still unrepresentable; warps are the
  supported way to rotate the field itself).

**Rough cost** (for scheduling, not a promise): one base program with parity
tests is 2–4 days; the warp stack and its UI is 1–2 weeks; each later family is
1–3 days once the pattern is set; traps depend on the spike.

---

## 6. Data and plumbing sketch

```rust
/// One procedural surface: the built-in programs (Phase G adds more).
pub struct SdfItem {
    pub program: SdfProgram,          // Mandelbulb | MengerSponge | Julia | ...
    pub power: f64,                   // 8; Mandelbulb, Julia
    pub iterations: u32,              // 10 (bulb), 5 (sponge), 1..=64
    pub bailout: f64,                 // 2; programs with an escape radius
    pub epsilon: f64,                 // 1e-3
    pub max_steps: u32,               // 128, 1..=4096
    pub max_distance: f64,            // 100
    pub base_scale: f64,              // 1; multiplied by the item's uniform scale
    pub bounds_min: DVec3,            // -1.5 each
    pub bounds_max: DVec3,            //  1.5 each
    pub material: String,             // tag; empty = Default (Phase F)
    // Phase G: program-specific rows and the warp stack.
    pub julia_c: [f64; 4],            // quaternion Julia constant
    pub fold_scale: f64,              // Mandelbox scale
    pub min_radius: f64,              // Mandelbox sphere fold
    pub fixed_radius: f64,            // Mandelbox sphere fold
    pub step_scale: f64,              // 0.9; lower for approximate warps
    pub warps: Vec<SdfWarp>,          // <= 16, applied in order
}

/// One domain warp, applied to the point before the base program.
pub struct SdfWarp {
    pub kind: WarpKind,               // Mirror | Rotate | Scale | BoxFold | ...
    pub axis: Axis,                   // x | y | z (or a mask)
    pub amount: f64,
    pub amount2: f64,
}
```

Packet side (neutral, no tetopath types):

```rust
pub struct RenderSdf {
    pub program: u32,
    pub power: f64,
    pub iterations: u32,
    pub center: [f64; 3],
    pub scale: f64,
    pub bounds_min: [f64; 3],
    pub bounds_max: [f64; 3],
    pub epsilon: f64,
    pub max_steps: u32,
    pub max_distance: f64,
    pub bailout: f64,
    pub material: String,             // tag; empty = Default
    // Phase G
    pub julia_c: [f64; 4],
    pub fold_scale: f64,
    pub min_radius: f64,
    pub fixed_radius: f64,
    pub step_scale: f64,
    pub warps: Vec<RenderWarp>,
}
```

The item's transform maps to `center`/`scale`/`bounds` at packet time. Keep
this mapping in one function with unit tests; it is the only place a
transform can silently become a different shape.

---

## 7. Risks and open questions

1. **Item transform semantics.** Reusing `pos`/`scl` gives users the tools
   and the animation channels they know. Tetopath's SDF has no rotation; a
   rotated item must be reported. Is that acceptable, or should SDF items
   show no transform at all and use `center`/`scale` properties?
2. **Bounds and scale.** `boundsMin`/`boundsMax` are scene-space slabs. When
   the item scale changes, the packet must scale the bounds around `center`,
   or the animated fractal will be clipped. Confirm this against tetopath's
   slab test; add a test with scale 1 and 2.
3. **Materials.** Resolved as Phase F: one tag per SDF item, the mesh
   material pipeline and shader tree, and the tag's OSL program. tetopath's
   Metal path does shade SDF hits through their material (verified
   2026-12-03); the earlier note that OSL on an SDF is unsupported was wrong
   for Metal. The CPU oracle still has no OSL interpreter and reports it. Open
   detail: whether an SDF without a stored material tag should get a generated
   material entry when the tag is first assigned, as Set Material does for
   polygons.
4. **Preview pacing.** Resolved by C2: the live Preview follows the playhead
   at up to one pose per 80 ms, and `playback_plan_rebuild_sweep` measured a
   median 56 ms to a changed Mandelbulb pose's first frame (49–85 ms warm,
   640×360/16 spp). A heavy mesh scene still re-translates its packet per
   pose, so the follow is bounded by the sample cap and the one-generation
   rule rather than promised at 24 fps.
5. **Sample budget.** Each frame restarts the film. At 16 spp the preview
   is noisy; at 256 spp it will not keep up. **Playback Samples** is a saved
   Preview setting (default 16) and a ceiling under the normal Samples, so
   the user can trade noise for rate without touching the scene.
6. **Loops.** Operandi's Cycle option and the raised-cosine values must
   agree at the seam. Test frame 0 vs frame N, and do not render both.
7. **Scene format.** A new optional field on `Item` needs a native version
   bump and a save/reopen test; older builds should refuse the file rather
   than dropping the item.
8. **Cycles users.** An SDF item that only tetopath draws is a second-class
   scene object. Is that clear enough in the UI, or does Route B need to be
   part of the first release?
9. **Naming.** There is no reference command name for a Mandelbulb in the
   name map; `operandi.sdf.*` stays provisional until the maintainer names it.
10. **Clean room.** All of this comes from tetopath's own source in this
    repo and Operandi's own code; no Modo material is involved.
11. **DE validity with warps.** Twist, bend and repeat are not exact distance
    estimators. The step scale is a safety valve, not a proof; the no-hole
    tests are the evidence. If a warp cannot be made safe cheaply, it is
    removed rather than shipped with a warning.
12. **GPU layout.** `OslSdf` grows from 80 to 384 bytes; `kSdfBytes`, the MSL
    `static_assert` and `GOslSdf` must change together. Passing 384 bytes by
    value may cost registers; measure before keeping it.
13. **Parameter creep.** Every family adds rows only it uses. The row table is
    the guard; if it becomes a dumping ground, a per-program parameter block is
    the next step, not more flat fields.
14. **Pack licence.** The reference packs are paid and their OSL is not
    GPL-compatible. Reference images only; no source, names or presets.

---

## 8. What success looks like

- One object in the Items list, one Properties panel, one `power` channel,
  and a Preview that visibly breathes.
- The fractal can wear a stored material and, on tetopath's Metal path, an OSL
  surface or closure; the CPU oracle says plainly when it cannot.
- The same scene renders through tetopath's CLI from the packet the live
  preview uses; the fractal is identical.
- Cycles says plainly that it does not draw the SDF item, and offers the
  mesh conversion if and when that lands.
- More than two families, built from published math, share one warp stack and
  one material pipeline; no pack source or name is in the tree.
- A 4 s, 24 fps loop with no seam, no overshoot and no quality popping.
