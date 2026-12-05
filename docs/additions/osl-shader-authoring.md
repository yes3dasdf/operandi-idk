# Inline OSL shaders on material tags

**Status:** Provisional (data path + Set Material editor, 2026-12-02; SDF
surfaces 2026-12-03).
**Related:** [tetopath-live-renderer.md](tetopath-live-renderer.md),
`docs/RENDERING.md`, `crates/operandi-core/src/osl.rs`.

This addition stores an OSL program per polygon material tag and sends it
through the existing neutral render packet, so tetopath's live preview can
compile it. Set Material edits the source and role; there is no node view or
parameter editor yet.

## Data path

```
face.material ("ball1")
  → Scene::materials["ball1"].osl        Material.osl: Option<OslShader>
  → RenderMesh.shader.osl                filled in scene_meshes from the tag
  → .mrx: one "OslShader" item + a link   packet.rs
  → tetopath plan                        Material.osl ← OslShader "output"
```

`OslShader` holds the inline source text, a role and a map of authored
parameters (`float`, `int`, `color`, `string`). It is saved with the scene,
so a file reopened later still has its programs. Set Material's **OSL Role**
and **OSL Source** rows edit the source and role in the same undoable step as
the rest of the material; clearing the source removes the program.

The packet writes one `OslShader` item per material tag, however many meshes
share the tag, and links it with:

```json
{"from": {"node": <oslId>, "channel": "output"},
 "to":   {"item": <materialId>, "channel": "osl"}}
```

## SDF surfaces

An SDF item has its own material tag (`SdfItem.material`, empty = `Default`),
so the same stored material, shader tree surface and OSL program shade a
fractal as shade a polygon. `scene_sdfs` evaluates the tag through the same
helper `scene_meshes_of` uses and carries the compiled shader on
`RenderSdf.shader`; the packet emits one `Material` per distinct SDF tag,
shared with meshes wearing that tag, and points `OslSdf.material` at it.

An SDF hit has no UVs and is already in scene space, so an OSL program's `P` is
the world hit point and `u = v = 0`. An image that samples UVs therefore reads
one texel; the packet reports that rather than silently applying it. On
tetopath's Metal path the tag's `surface`/`closure` program shades the field
exactly as it shades a mesh; the CPU oracle and Cycles do not run OSL, and the
Preview capability panel says so.

## What each engine does with it

- **tetopath** compiles the source at plan time, reflects its parameters and
  shades with it. Roles `surface` and `closure` both bind to a `Material`;
  `closure` is limited to the transport's supported lobe set, and `pattern` is
  a named plan error (it produces outputs, not a shading description). OSL in
  tetopath is Metal-only: the CPU oracle refuses an OSL plan by name.
- **Cycles** has no OSL interpreter in our build (`scripts/build-cycles.sh`
  turns OSL off), and `operandi-cycles` never looks at `RenderShader.osl`.
  It renders the tag's ordinary Principled surface. The OSL source is carried
  through, ignored and not reported — a deliberate fallback, not parity.

## Current limits (provisional)

- Inline source only (`sourceInline`). No `.oso` path, no texture/environment
  filename parameters, no parameter types beyond the four above.
- Set Material edits the source and role. The program's existing parameter
  values are preserved, but there are no rows to change them yet; editing the
  source to a different parameter list keeps the old map until a parameter
  editor lands.
- Operandi checks only that the source is non-empty and within the size
  limit; it does not parse OSL. A syntax error is reported when tetopath
  compiles the live preview, not when the dialog's OK is pressed.
- No `volume`, `displacement` or `sdf` roles; tetopath names those as
  refusals. (An OSL program shades an SDF's surface, but it cannot author the
  distance field itself.)
- Removing the last OSL surface means clearing the tag's source in Set
  Material (an all-whitespace source stores no program).
- A tag that has OSL still keeps its Principled values, which is what Cycles
  renders.

## Automated testing

Four layers, cheapest first:

1. **Document model** — `operandi-core` unit tests in `osl.rs`: role names
   match tetopath's channels, empty source and non-finite parameters are
   rejected, and the struct survives a JSON round trip.
2. **Packet translation** — `packet::osl_material_becomes_an_osl_shader_item_and_link`
   builds a one-mesh scene with an OSL material and checks the `OslShader`
   item's `role`, `sourceInline`, `param.*` channels and the link's two ids.
   Add a companion test that two meshes sharing one tag produce one item and
   two links.
3. **Transport to the packet** — `osl_render_tests` in `operandi-cycles`:
   the source reaches the `RenderMesh` of the tag that owns it, and a tag
   without OSL stays without one.
4. **Renderer** — tetopath's own `tests/osl_shader_plan_smoke.cpp` compiles
   items, links and parameters (run in tetopath's tree). It also covers an
   `OslSdf` whose material carries a program: the plan sets the SDF material's
   `osl_program`, the CPU oracle refuses it by name, and (on a Metal device) a
   constant OSL albedo changes the SDF picture from the no-OSL control. An
   end-to-end Operandi→tetopath test needs the dylib and Metal; load the built
   packet in a `LiveSession` and compare a small frame against a Knob/constant
   reference. It belongs with the M2 GUI checks, not the default suite.

Run the two cheap layers with:

```bash
cargo test --locked --workspace -- osl::
cargo test --locked --workspace -- packet::
scripts/check-fast.sh osl
```

The Set Material GUI path has two app tests: editing a stored program stores
the new source and role (then undo/redo puts each back), and an
all-whitespace source removes the program. Both go through the real dialog
and the `SetMaterial` command, so they cover the same undo step as a user's
click on OK.

The full tier before calling it done is the usual `cargo fmt --check`,
workspace clippy with `-D warnings`, and `cargo test --locked --workspace`.

## Open questions

- Should a tag's OSL replace the Principled tree for all outputs (roughness,
  emission, AOVs) or only the surface? Today it replaces the surface for
  tetopath and Cycles keeps using the tree.
- Which parameter types does the next editor need (textures, colour ramps)?
- The packet now reports a `pattern` role (tetopath's named refusal). Should
  the Preview instead offer to change the role, or leave the report as the
  explanation?
