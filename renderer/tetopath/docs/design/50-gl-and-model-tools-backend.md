# 50 - GL viewport and model-tools backend

**Status:** backend landed 2026-10-31. No menu or panel is wired yet; this page
describes the portable half that a later shell milestone consumes.

**Sources:** the Host 17.1.1 analysis export kept outside this repository:

- `analysis-Host171/Host17.1v1/research/obs_advgl_topology_reflection_mesh_constraint.csv`
  for draw types/styles, AGL preferences, extension probes, draw-path stages,
  shader tokens, material-program evidence, mesh-bin invalidation, and
  procedural selection buffers.
- `analysis-Host171/Host17.1v1/research/obs_meshfusion_modeling_materials_topology.csv`
  for the 237-tool registry, the 43 named tools, the 40 mesh operators, the 12
  tool operators, the selection-operator families, falloffs, action centers,
  and action axes.
- `analysis-Host171/Host17.1v1/research/OBSERVATIONS.md` and
  `OBSERVATIONS_MESHFUSION_MODELING_MATERIALS_TOPOLOGY.md` for the narrative
  around the AGL stages and the modeling registry.

No vendor source, shader text, resource file, or config text is copied. The
observations supply **vocabulary and structure**; every stable id, policy, and
error rule below is Teto-owned.

---

## 1. Why these two backends

The shell work in `49-teto-host-app-shell.md` can draw the menus and rooms, but
two behaviors must exist before the panes become live:

1. **The viewport draw planner.** A viewport pane needs to know which draw
   path, primitive, buffers, and material program a frame uses. In the
   observed product this choice is split between `MeshDrawClient` /
   `MeshDrawAGL`, `MeshCacheClient` / `MeshCacheAGL`, the
   `MeshDrawFunctionTable`, and `HostMeshDrawing::DrawStyle_Impl`.
2. **The modeling operator backend.** The Model room's tool properties and
   Operations pane need a closed tool registry, the three operator families,
   and an ordered stack before any button can act.

Both are portable C++17 code in `include/tetopath/` and `src/core/`. Neither
makes a GL call, owns a window, or evaluates geometry.

---

## 2. Viewport draw backend (`gl_viewport`)

### 2.1 Draw types and styles

`ViewDrawType` preserves the observed `=view-drawtype` vocabulary:

| Token | Meaning |
|---|---|
| `wire`, `sket`, `vmap`, `shaded`, `texture` | component / shading viewport modes |
| `advgl` | the distinct legacy Advanced GL backend (not an alias for Gnz) |
| `gnzgl` | the Gnz viewport renderer |
| `shd1`, `shd2`, `shd3` | the three shader modes |

`ViewDrawStyle` keeps the ten AGL draw-style tokens exactly:
`advanced_gl`, `xRay`, `shade_flat`, `shade_smooth`, `shade_smooth_tex`,
`shade_vcolor`, `shade_flat_tex`, `shade_solid`, `textured_modulate`,
`textured_modulate_flat`. Unknown tokens are rejected; there is no "nearest
style" fallback.

### 2.2 Draw path decision

The observed AGL stage log shows a legacy path that binds a buffer and then
calls `glVertexPointer` / `glNormalPointer` / `glColorPointer` before
`glDrawElements`, with an instanced variant. The Gnz path uses a VAO,
`ShaderProgram::link()`, `DrawBuffers::draw()`, and `GPUModel::drawMesh`.

`plan_gl_draw()` therefore returns one of:

| Path | When | Evidence |
|---|---|---|
| `client_arrays` | legacy type, `vboMode` off or VBO unavailable | AGL stage log |
| `vbo_client_arrays` | legacy type, `vboMode` on and `GL_ARB_vertex_buffer_object` present | stages 34a/34b/35b/36b/38 |
| `vao` | `gnzgl` / `shd1`–`shd3` on an OpenGL 3.2+ context | Gnz `DrawBuffers` / `GPUModel::drawMesh` |

No modern draw type is silently downgraded on an old context: the plan fails
with "gnz/shd draw types require an OpenGL 3.2+ context". An empty index
buffer or a non-positive instance count also fails. Buffers are named as bits
(vertex, normal, color, texcoord); the shell binds them, this module does not.

The draw plan selects the primitive from the draw type (`wire`/`sket` → lines,
`vmap` → points, the rest → triangles), decides normal generation when lighting
needs normals that the snapshot lacks, and honors instancing with a second draw
call. The bounding-box fallback (`glBoundingBoxTheshold`,
`glBoundingBoxDrawingInAnimation`, `glMaxGLCount`) drops buffers, indices,
shader, and material and returns a single line draw.

### 2.3 Capabilities and preferences

`parse_gl_capabilities()` recognizes only the eight observed extension probes:

`GL_ARB_vertex_buffer_object`, `GL_ARB_texture_float`,
`GL_ATI_texture_float`, `GL_ARB_texture_non_power_of_two`,
`GL_ARB_texture_filter_anisotropic`, `GL_EXT_texture_filter_anisotropic`,
`GL_APPLE_fence`, `GL_ARB_framebuffer_object`.

`probe_gl_startup()` reports context readiness, VBO permission, framebuffer
creation, missing extensions, and human-readable reasons. The 15 observed
preferences are preserved by their exact ids, including the observed
`glBoundingBoxTheshold` spelling. `set_value()` clamps opacity to [0, 1],
rounds integer preferences, and refuses a non-positive point size or a
non-finite value.

### 2.4 Material integration — AGL as the guide

The material half follows the AGL evidence rather than inventing a second
material model. `plan_gl_material()` consumes the existing backend-neutral
`PlanMaterial` and returns a `GlMaterialPlan`:

- **Program token.** The program is named by the draw-style token. `advgl` /
  `advanced_gl` selects the generated material program; the other styles use
  their observed tokens.
- **Language.** The legacy client-array / VBO paths are ARB (`!!ARBvp1.0`,
  `!!ARBfp1.0` in the observations); the Gnz VAO path is GLSL
  (`ShaderProgram::link()`). A GLSL material plan refuses a pre-3.2 context.
- **Texture units.** Sampled textures are bound deterministically from unit 0:
  albedo, roughness, specular, bump, normal, coat bump, coat normal. The
  uniform names (`uAlbedo`, …) are Teto-owned. A constant texture is a uniform,
  not a sampler, so it binds no unit.
- **Texcoord refusal.** A surface with a sampled texture but no texcoords is a
  loud plan error, matching the observed
  `AGLShader with texture but no texCoords in surface` check. A textured style
  with only constant colors still requires UVs.
- **Channels.** Specular, emission, bump/normal, reflection, transparency, and
  OCIO correction are reported as booleans for the shell's uniform upload. A
  transmission material enters the transparent pass. Reflection is only
  planned when the caller has an environment/reflection source.
- **Unit limit.** A plan that needs more units than the caller allows fails
  with the requested limit instead of dropping a map.

This is a viewport previz contract, not a claim of pixel parity with AGL. The
scene renderer keeps using `PlanMaterial` directly.

### 2.5 Mesh bins and selection buffers

`MeshBinState` carries the five observed dirty flags
(`shading`, `texcoords`, `displacement`, `vertices`, `fur`).
`validate_mesh_bin()` refuses a bin before GL initialization, in the wrong GL
context, without draw layers, or while any layer is dirty, and names the dirty
layers. `selection_buffer_counts()` builds the procedural selection counts the
observed `proceduralSelectionPolyBuffers` path implies: welded vertices by
exact baked position, unique undirected edges, and baked triangle faces.

---

## 3. Model-tools backend (`model_tools`)

### 3.1 Tool registry

`modeling_tools()` lists the 43 tools named in `cmdhelptools.cfg` plus the
named primitive, UV, and sculpt/paint tools from the same observations: 63
rows. Each row has a stable `tool.<slug>` id, the observed label, an observed
group prefix (`poly`, `edge`, `vert`, `xfrm`, `prim`, `uv`, `paint`, `sculpt`,
`topology`, `retopo`, `solid`, `util`, `gen`), a `ModelToolKind`, and a
description. The observed registry total (237) is exposed separately as
`kObservedModelingToolRegistryCount`; the catalog does not invent the missing
rows.

### 3.2 Operator catalog

`mesh_operator_catalog()` contains the three observed families in one closed
catalog:

| Family | Count | Id prefix | Examples |
|---|---:|---|---|
| Mesh Operation | 40 | `meshop.` | Boolean, Detriangulate, Polygon Bevel, Freeze, Assign Selection Set |
| Tool Operation | 12 | `toolop.` | Edge Relax, Loop Slice, Unsubdivide, UV Unwrap, Push |
| Selection Operation | 5 | `selop.` | Border, Hard Edges, Index, Selection Set, Selection Stack |

The count is pinned: 57 rows. Mesh operators form an ordered per-mesh list and
are evaluated top-to-bottom, as the observations state; tool operators are the
persistent result of an interactive tool; selection operators feed downstream
operators and can stack.

### 3.3 Ordered operator stack

`MeshOperatorStack` owns the live list:

- `add(kind, type)` validates the type against the catalog and refuses a
  kind/type mismatch, so a stack cannot file a mesh operator in the tool
  family.
- `remove`, `move`, `set_enabled`, `set_attribute`, `erase_attribute`, and
  `clear` mutate the list; every accepted mutation bumps `revision()`.
- `evaluate()` skips disabled rows and returns ordered
  `MeshEvaluationStep`s. Selection steps carry `selection_source = true`. An
  empty, valid stack is a valid empty plan. Unknown or mismatched stored types
  fail the plan with the operator id and reason.
- `bake()` returns the enabled operators in order and clears the live stack.
  Geometry evaluation belongs to the modeling backend; `bake()` is the
  bookkeeping half of Freeze, not a second evaluator.

### 3.4 Tool protocol and transform state

`ToolProtocol` preserves the four observed tokens `tool.set`, `tool.attr`,
`tool.reset`, and `notifier.tool.attr`. The command formatting
(`tool.set <id>`, `tool.attr <name> <value>`, `notifier.tool.attr <name>`) is
Teto-owned and pinned by tests.

`ToolState` stores the active tool id, string attributes, action center, action
axis, and falloff:

- activating a different tool starts it at defaults; re-activating the same
  tool keeps its attributes;
- `set_attribute` requires an active tool and a non-empty name;
- `reset` clears attributes but keeps the tool active;
- `set_action_center`, `set_action_axis`, and `set_falloff` validate the enum
  range and bump the revision on change.

The closed sets are the observed ones:

| Set | Count | Members |
|---|---:|---|
| Falloff | 16 | linear, radial, cylinder, airbrush, element, noise, curvature, screen, vertex map, lasso, path, soft selection, coplanar, image, invert, selection |
| Action center | 9 | auto, selection, pivot, parent, origin, screen, element, local, border |
| Action axis | 8 | auto, selection, element, local, origin, pivot, parent, screen |

Teto ids replace spaces with underscores (`vertex_map`, `soft_selection`) while
labels keep the observed wording.

---

## 4. Policies owned by Teto

The observations do not specify these choices; they are deliberate and pinned:

1. **No silent downgrade.** An old context, an unknown style, an unknown tool,
   or an unknown operator type is an error with a reason.
2. **One operator catalog.** The three families share one closed lookup, so a
   shell cannot accept a type the evaluator does not know.
3. **Kind is part of identity.** A valid type in the wrong family is refused at
   `add`, not repaired later.
4. **Deterministic texture units and sampler names.** AGL does not expose a
   portable binding order; Teto fixes one so CPU previews and future shells
   agree.
5. **Constant color is a uniform.** A constant map does not consume a texture
   unit or require UVs.
6. **Bake finalizes bookkeeping only.** It never claims to have evaluated
   geometry.
7. **Observed typos and spellings are evidence.** `glBoundingBoxTheshold`,
   `advgl`, and `shade_smooth_tex` stay exact in the id tables.

---

## 5. Gates

`tests/gl_viewport_smoke.cpp` pins:

- draw type/style/quality id round-trips and unknown-token rejection;
- capability parsing, the eight extensions, GLSL/context checks, and startup
  failure reasons;
- all 15 preferences, including the observed typo, clamping, and rejection of
  non-finite values;
- client-array vs VBO vs VAO selection, modern-context refusal, empty and
  instanced draws, point sizing, topology/procedural flags, and the
  bounding-box fallback;
- material program tokens, ARB/GLSL language, seven deterministic texture
  units, constant-texture elision, unit overflow, texcoord refusal,
  transparency, reflection, OCIO, and the modern-material refusal;
- mesh-bin dirty reasons and validation failures;
- procedural selection vertex/edge/face counts on a two-triangle mesh.

`tests/model_tools_smoke.cpp` pins:

- 63 unique tools, all ten kinds, and the observed 237 registry count;
- 40 mesh / 12 tool / 5 selection operators, unique ids, and closed lookup;
- 16 falloffs, 9 action centers, 8 action axes, and all four protocol tokens;
- tool activation, attribute lifecycle, reset, re-activation policy, and
  invalid enum rejection;
- stack ordering, kind-mismatch refusal, enable/disable, move, attribute
  lifecycle, selection-source marking, removal, bake, and empty evaluation.

`./build.sh --test` runs both binaries. `tools/check_core_sources.py` keeps the
new sources listed in both `build.sh` and `tetopath_core.cmake`.

## 6. Open questions

- The material plan reports channels but does not yet define a GLSL source
  template or uniform block layout; that belongs to a viewport renderer
  milestone, not this backend.
- The 174 unnamed registry tools need their own observation pass before the
  catalog can claim full coverage.
- Selection-operator parameter schemas (index ranges, set names) are deferred
  until the selection backend exposes serialized sets.
- Whether the shell should expose `glMaxGLCount` as a draw-item cap or as a
  viewport quality tier is a product decision for the Model room milestone.
