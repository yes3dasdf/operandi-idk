# 38 — Nested displacement levels

**Status:** proposed 2026-10-29; the "now" slice landed 2026-10-29. D2 (UV-set
identity), D3 (LOD/filter as sampling), D5 (duplicate-link rejection), and D8
(named system) are implemented in the plan, the bake, and the LXOB importer.
D4, D6, D7, and D9 remain reserved. The evidence this rests on is in
`the external reference archive (spectral-subdivision-displacement)/`.
**Sources:** `18-subdivision-backend.md` (OpenSubdiv is the evaluator; creases
and adaptive refinement are the next requirements), `../architecture/12-displacement-round-edges.md`
(plan-time bake, one UV set, one chain), `12-mesh-intake.md` §4 (control cages),
`15-lxo-node-import.md` §2.2–2.3 (LXO channel mapping), `the external reference archive (spectral-subdivision-displacement)/README.md`
(nine-level model, `example1.lxo`, adopt/leave table), `include/tetopath/material.h`,
`include/tetopath/plan.h`, `src/core/material.cpp`, `src/core/render.cpp`.

**Decision:** keep the nine levels separate in the plan model and in the
plan-time gates. Do **not** introduce a synthetic "nested displacement" node or
a second subdivision budget. Adopt four things now (UV-set identity in the
chain, LOD/filter as sampling fields, duplicate-link rejection, a named
displacement system); reserve four fields without behaviour (per-material level,
mixer inputs, auto bump, rest position); refuse two things explicitly (per-hit
displacement, vector/tangent maps).

**Non-goal:** matching reference output pixel-for-pixel. This doc defines what
teto can express honestly with plan-time baking.

---

## 1. Short answer

"Displacement with nested levels" is not one feature. It is **nine independent
budgets that happen to be authored in the same file**, and the scene only
renders correctly if they are resolved in order. `example1.lxo` substantively
exercises four of them (L0, L1, L5, L8) and touches two more only to disable
them (L2's ceiling, L4/L6 at zero). It uses none of the four that teto cannot
express (L3, L6, L7, L9) — which is why it renders today, and why it is a good
regression fixture but not a test of nesting:

| # | Level | `example1.lxo` | teto today |
|---|---|---|---|
| L0 | control cage (`PSUB`) | 8 points, 6 quads | consumed |
| L1 | authored refinement (`LAYR refineLevel`) | 2 | consumed (0–8) |
| L2 | render-time ceiling (`oc_MaxsubdLevel` + `oc_octaneSubd`) | 10, but not requested | consumed as ceiling + request |
| L3 | per-material level | absent | **not expressible** |
| L4 | adaptive flag | 0 | approximated (displacement-driven splits) |
| L5 | internal map LOD | `a4096x4096` | resolved as a detail bound |
| L6 | auto bump | 0 / absent | not implemented |
| L7 | displacement mixer | absent (one chain) | **not expressible** |
| L8 | map semantics | height / vertex normal | height, object space only |
| L9 | rest position | absent | not implemented |

Full table with evidence strings: `the external reference archive (spectral-subdivision-displacement)/spectral_subdivision_levels.csv`.

The one structural lesson: **"level" is overloaded four ways** — refinement
(L1/L3), a ceiling (L2), a sampling resolution (L5), and a fallback budget
(L6). Teto's naming must keep those words apart even where the code paths meet.

---

## 2. The contract

Each rule below is a decision with a gate. "Now" means it belongs in the next
displacement slice; "reserved" means the field exists in the plan struct but
nothing reads it yet; "refused" means a loud plan error.

### D1 — Fix the order, do not interleave

```text
cage (L0)
  -> authored level (L1)
  -> ceiling, only if the mesh requests it (L2)
  -> per-material level, only inside face groups (L3)
  -> adaptive refinement (L4)
  -> sample displacement at the final corner UV, with LOD + filter (L5)
  -> optional auto bump, shading only (L6)
  -> optional weighted composition (L7)
  -> map semantics (L8), rest target (L9)
  -> triangles -> BVH
```

**Now.** This order is already what the bake does for one chain; write it down
so the later rules cannot be slotted in the wrong place. Two consequences to
enforce: L5 runs **after** refinement (a 4096 map on a 192-triangle cube is not
a request for more triangles), and L6 never runs before L5 (auto bump is
residual detail after sampling, not an input to it).

### D2 — UV set identity is part of the displacement chain

The reference carries three complete face-varying UV sets (`A_UVWS`,
`A_UVWS_2`, `A_UVWS_3`, each with a per-corner index array) and selects one by
index in the projection node. Teto carries one set and already rejects a
different index:

```text
material.cpp, projection: "UV set N is not supported
(tetopath meshes carry one UV set)"
```

**Now.** Keep that error and make sure it fires from *every* place a UV set can
be selected — the texture projection node today, the displacement node and the
import path tomorrow. The gate is: a scene that displaces with set 2 must fail
at plan time with that message, never fall back to set 1.

**Reserved.** Add `uv_set` to the displacement/sampling fields so the eventual
meshio change is a data change rather than a contract change. Do not grow the
mesh format until a second set is needed by a real scene.

### D3 — LOD and filter are sampling, not geometry

`displacementLod` is an enum of internal map resolutions (`_256 … _16384`);
`Level of detail` is documented as "the resolution of the internal
displacement map". Filter type and radius are documented as properties of that
map. None of them change triangle count.

**Now.** `tools/import_lxo.py` already reports all three as one
`displacement.sampling` simplification ("source filter/level-of-detail/quality
attributes are not used; the native bake samples the procedural texture …").
Promote that report into the plan: parse `levelOfDetail` (`a4096x4096` → 4096),
`filterType`, and `filtersize` into explicit sampling fields, validate them
against the closed enums, and report the *resolved* values. Treat an
unrecognised LOD or filter as a plan error, matching the closed-family rule in
`../architecture/12` §intro.

**Now, the honest caveat.** Teto samples the procedural texture directly at
each baked corner; it does not build an internal displacement map. So a
non-zero filter radius is *approximated* by post-sampling smoothing over the
baked height field, and the LOD value only bounds the intended detail. Say
that in the diagnostics. Do not silently claim a 4096 map was built.

### D4 — A per-material level needs a material boundary in the mesh

The reference's `Subdivision level` "overrides the subdivision level set in the
geometry preferences" for "polygons using this material". That is per-face
policy on a shared cage — a vertex-level scalar cannot express it.

**Reserved, gated.** The field goes into the plan as a per-material level, and
the plan **rejects** it while the mesh has no face groups:

```text
"material Subdivision level requires per-face material groups;
 this mesh has one group"
```

When face groups land, the subdivider must receive the level per face before
evaluation, not adjust a cage vertex afterwards. A partial implementation that
raises the whole mesh to the maximum requested level is wrong and must not
ship.

### D5 — The mixer is weighted inputs, and until then duplicates are an error

The reference mixer has "the number of vertex displacements to mix", and each
input uses two pins: `PT_DISPLACEMENT` and a `PT_FLOAT` weight documented as
"0 indicates no mix and 1 indicates full mix".

**Now.** `Scene::link_into` returns the first matching link, so two chains wired
into one `displacement` channel today silently render the first. Make that a
plan error:

```text
<material>.displacement: more than one link; displacement mixing is not
implemented, wire exactly one chain
```

**Reserved.** Model composition as `N` inputs with one weight each, in plan
order, with the weights owned by the mixer node rather than by the material.
Do not implement normalisation rules until the reference's behaviour above and
below 1.0 is measured; the evidence only defines 0..1.

### D6 — Auto bump is not displacement, and must never be called that

"Enable to get fine details of the displacement map on a lower subdivision
level." It is residual detail applied at shading scale; it cannot move a
silhouette and it is explicitly unsupported for rest normals.

**Reserved.** It is a shading feature with its own switch, its own gate, and
its own name in the UI and the logs. If it ever lands, a render with auto bump
on and off must differ in shading but not in the BVH.

### D7 — Rest position is a second displacement target

`P_DISPLACE_REST_POSITION` displaces rest positions as well as the hit surface.
Those are different consumers: hit points drive intersection, rest positions
drive later shading and coordinate generation.

**Reserved.** Do not fold it into `displacement_amount`. When a shading feature
needs rest positions, it gets a separate displaced-rest buffer.

### D8 — Two systems, named

The reference has `displacementQuality` with "Normal" = legacy (image textures
only) and "High" = new (any texture, **requires mesh UVs**), backed by separate
intersection kernels (`metalIntersectOldDisplacement*` vs
`metalIntersectDisplacement*`).

**Now.** If teto keeps more than one displacement path, it is selectable and
named in the plan, diagnostics, and settings — not a silent fallback. Teto's
current single path is the honest subset: procedural height field, mesh UVs
required, object space. Import `quality=High` as that path and reject `Normal`
with the reason (image-only input unsupported) rather than pretending they are
the same.

---

## 3. Where the fields live

Add to the displacement block of `PlanMaterial` (names are proposals, not a
patch):

| Field | Rule | Read by |
|---|---|---|
| `displacement_uv_set` | D2, landed | plan validation; `UvwProj.uvSet` also feeds `PlanTexture.uv_set` |
| `displacement_lod` | D3, landed | sampling diagnostics + detail bound |
| `displacement_filter`, `displacement_filter_radius` | D3, landed | post-sampling Gaussian approximation |
| `displacement_system` | D8, landed | plan validation |
| `displacement_clamp` | D8, landed | UV clamp at the map edges |
| `inputs` (N × displacement + weight) | D5, reserved | mixer |
| `auto_bump` | D6, reserved | shading |
| `rest_position` | D7, reserved | rest buffer |

`PlanMesh` reports `displacement_levels`, `displacement_triangles_*`, the
budget/depth-limited flags, and the resolved sampling fields
(`displacement_uv_set`, `displacement_lod`, `displacement_filter`,
`displacement_filter_radius`, `displacement_system`, `displacement_clamp`) so a
scene dump shows what was actually used rather than what was authored.

`MeshRef` keeps one `subdivisionLevel` until D4's face-group prerequisite
exists. `KernelSettings.maxSubdivisionLevel` stays a ceiling; no path may turn
it into a request.

---

## 4. Gates

These are the tests that make the contract real. They are plan-level unless
noted.

1. **`example1` parity** — `Cube`: 192 triangles at authored level 2, `amount`
   0.281 m, mid level 0.5, direction vertex normal, LOD 4096, filter Gaussian
   12. Triangle count must not change when the kernel ceiling moves from 10 to
   4, because the mesh does not request refinement.
2. **Ceiling is not a request** — a mesh with `oc_MaxsubdLevel = 10` and
   `oc_octaneSubd = 0` bakes at its authored level. (Already true; lock it.)
3. **UV set identity** — a chain on UV set 2 of a one-set mesh fails with the
   §D2 message; a chain on set 1 is unaffected.
4. **LOD is sampling** — changing `levelOfDetail` from `a4096x4096` to
   `a256x256` changes neither triangle count nor subdivision level.
5. **Duplicate displacement link** — two chains into one material fails with
   the §D5 message.
6. **Per-material level** — requesting it on a single-group mesh fails with the
   §D4 message; it must never be silently promoted to a mesh-wide level.
7. **Auto bump isolation** — when D6 lands: on/off changes shading, not the BVH
   or the triangle count.
8. **No silent legacy path** — `quality` values other than the supported one
   fail loudly with the reason.

Gates 1, 3, 4, and 5 landed with the 2026-10-29 slice:
`tests/meshio_smoke.cpp` covers the imported `example1` chain and its resolved
sampling fields; `tests/material_smoke.cpp` covers UV-set identity, duplicate
links, the closed LOD/filter enums, the legacy-system refusal, vector-map
refusal, and the Gaussian height-field approximation. Gates 6 and 7 still block
on features that do not exist yet.

---

## 5. What this doc refuses

- **Per-hit displacement.** The reference resolves the displaced surface inside
  `metalIntersectDisplacement`; teto bakes at plan time. Detail finer than final
  triangle spacing is therefore unreachable, and no amount of LOD or filter
  closes that gap. Say so; do not imply the filter recovers it.
- **GPU subdivision.** The Metal archive has no subdivision kernel; the
  reference subdivides on the host and intersects triangles. There is nothing
  to copy and no reason to move teto's subdivider to the GPU for this work.
- **Vector / tangent-space displacement maps.** Height-field object-space is
  the current subset. A vector map needs a tangent basis and a defined space,
  and the evidence shows two independent options (`displacementTextureSpace`,
  `displacementTextureAxes`) that would both have to land.
- **A USD/Hydra subdivision bridge.** The `subdivisionTags`, `subdivTags`, and
  Hydra `subdivisionRefine*` evidence is importer-only context. Teto's cages
  come from OBJ/LXO today.
- **A new "nested displacement" graph node.** Graph nesting is already
  expressible: nodes feed nodes. What is missing is the *contract* above, not a
  container.

---

## 6. Reading order

1. `the external reference archive (spectral-subdivision-displacement)/spectral_subdivision_levels.csv`
2. `the external reference archive (spectral-subdivision-displacement)/example1_lxo_levels.csv`
3. `the external reference archive (spectral-subdivision-displacement)/README.md` §2–§5
4. this doc §2 (rules) and §4 (gates)
5. `18-subdivision-backend.md` for the evaluator, `../architecture/12` for the
   bake
