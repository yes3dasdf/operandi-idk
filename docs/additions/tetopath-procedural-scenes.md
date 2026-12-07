# tetopath procedural scenes: the mandelbulb SDF, and what Operandi represents

**Status:** Exploring, 2026-12-02; partly superseded 2026-12-05 (Route A
is built; see the notes below).
**Related:** [tetopath-live-renderer.md](tetopath-live-renderer.md),
[tetopath-mcp-plugin-dev.md](tetopath-mcp-plugin-dev.md).

tetopath's own test scene `tests/fixtures/mandelbulb.mrx` renders an
`OslSdf` item: a raymarched signed-distance field driven by a built-in OSL
program (`program: 0`, `kSdfMandelbulbProgram` in
[osl_sdf.h](../../development/tetopath/src/include/tetopath/osl_sdf.h)),
bounded, centred, scaled, with its own `Material`. The CPU reference and
the Metal kernel mirror the same formula, and tetopath gates both with
`tests/mandelbulb_smoke.cpp`. Since then tetopath has grown programs 1–10
(Menger sponge, quaternion Julia and Mandelbrot, Mandelbox, Sierpinski
tetrahedron, Mandelbulb Julia, Burning Ship, Mandelbar, Celtic and
bicomplex), all through the same CPU and Metal entry point.

## What this scene can and cannot be in the port

**It could not come from Operandi before 2026-12-03.** The live-renderer
plan fed tetopath `RenderMesh` + `Settings` (§4 of the live-renderer note).
An SDF surface is not a mesh; `RenderMesh` had no way to carry it, and
Operandi had no SDF or volume scene item. Its only volumetric feature then
was a light's visible beam (`VolumeBeam`, LP-40), which is a Cycles volume
scatter on a light, not a scene item.

**It can now.** Route A (maintainer decision 2026-12-03) added a
first-class `SdfItem` in core and a `RenderSdf` list on `Settings`; the
packet emits one `OslSdf` per item, with a per-tag `Material` since Phase F.
See [tetopath-breathing-fractals.md](tetopath-breathing-fractals.md).

**It can still be a port test without Operandi representation.** The
adapter passes scenes to tetopath as `.mrx` JSON, so an `OslSdf` item rides
along unchanged. That makes the fixture useful at three levels:

1. **Golden parity (M2/M3):** render `mandelbulb.mrx` through the `ot_*`
   library (CPU backend, fixed spp) and compare with the same scene through
   tetopath's CLI — the live-renderer note's "same `.mrx` through the
   library and the CLI" test. This proves the FFI boundary does not perturb
   the renderer. Built 2026-12-06 as
   `tetopath_cli_and_library_render_the_same_film` (opt-in; needs
   `TETOPATH_CLI=1 scripts/build-tetopath.sh`): the two FNV-1a film hashes
   match.
2. **Camera framing:** the fixture's camera (position, target, up, fov,
   fStop 0) is a second cycle-through target for the §5.2 mapping test,
   alongside the cube.
3. **Engine-difference probe:** the same framing camera through Cycles on a
   mesh stand-in (a polygonised bulb) checks exposure and framing tolerance,
   not geometry parity — say so in the test's comment.

## Operandi-side representation — deferred, with the options written down

**Superseded 2026-12-03:** the maintainer chose Route A (a first-class
Mandelbulb SDF item carried in the neutral packet) in
[tetopath-breathing-fractals.md](tetopath-breathing-fractals.md). The options
below are kept for the record; the third one is the route now being built.

**Built 2026-12-05:** Phases A–C of that note have landed (item, packet,
per-tag materials, breathing Preview), and S4 presentation has box picking
with the icon still a placeholder. The paragraphs below are history.

If the maintainer later wants fractal/SDF content as editable Operandi
scene content, the candidates are, in order of cost:

1. **Polygonise upstream** (marching cubes over the distance estimator into
   a mesh at a chosen resolution). Works with everything Operandi already
   has (mesh item, materials, Cycles and tetopath both render it); it is an
   approximation, and the tessellation level is a user choice. No new scene
   concepts.
2. **A volume scene item** (voxel grid, density from the field; Cycles
   volume render; tetopath side would need its own volume path — tetopath
   has `Volume.frame` channels already). A large new feature in core, the
   app, and both renderers.
3. **A first-class SDF item** (Operandi grows a parametric SDF object the
   way tetopath's `OslSdf` works). Largest change: new item type, viewport
   representation, picking, and a new `RenderMesh`-level concept so renderers
   can receive it.

Recommendation: nothing now. Do (1) only if a real scene needs it, treat it
as conversion (like Boolean results), and record it as a conversion, not as
SDF support. The capability report (§6.1 of the live-renderer note) is the
place where an Operandi-side SDF feature would one day announce itself to
the tetopath path. (Superseded 2026-12-03; see the note at the top of this
section.)

## Decision gates

1. Does any real user scene need fractal/SDF content in Operandi? If not,
   this note stays a test plan only.
2. If yes: polygonise-first (recommended) vs a volume/SDF item — a
   maintainer decision, and a spec request through the usual gap process.
