# 56 - Host shader tree + live render: full map

**Status:** written 2026-11-01. This page maps, end to end, how Host 17.1
stacks shaders in a tree and live-renders against that tree, how the Spectral
render plugin connects to the same machinery, and how each piece maps onto this
fork. It merges three evidence bases:

| Source | Scope |
|---|---|
| `the external observation archive (deep-dive)/host-shader-tree/` | Shader Tree structural inventory (57 rows, command/role vocabulary) |
| `host_live_rework` (this session; `<analysis-workspace>/ghidra_12.2_PUBLIC/examine/host_live_rework`) | Ghidra re-analysis of the Host 17.1 host preview path + the L2 implementation it informed |
| `the external observation archive (06-progressive-pipeline.md)`, `07-live-save.md` | decompiled Spectral-for-Host (`the reference renderer library`, plugin `.lx`) live-render contract |

The fork changes Blender itself, so the map must say for every block whether
the fork has it, has a different mechanism, or needs it.

---

## Part A - The shader tree

### A.1 The document model

Host does not evaluate materials as free node graphs the way Blender does. The
Shader Tree is the shading document: a **hierarchical tree of items** —
groups, shader layers, texture layers, light/material/locator scopes, and
render-output settings — ordered top-to-bottom. Evaluation collapses the tree
into an ordered shading stack. From the 57-row inventory:

- **Core**: the tree is a namespace with an *organize mode* (`shader.orgMode`),
  a per-viewport override (`view3d.useShaderTree`, `viewport.shader`), and a
  "no tree" fallback (legacy per-item channels) when no tree exists.
- **Commands** form the whole edit surface: create/rename/find/group,
  effect (`shader.setEffect`), opacity (`shader.setOpacity`), blend
  (`shader.setBlend`), visible, lock, select, localize (`item.addLocalShader`),
  camera/light-group scoping.
- **Texture layers**: `textureLayer`, `txtrLocator`, `projType`,
  `gradientLayers` — a texture layer is a locator-like item with projection
  and gradient stacking, not a node graph path.
- **Node families** exist at the bottom of the tree (`cmShaderSwitch`,
  `cmShaderEffects`, `cmShaderRaycast`, `cmShaderLighting`, `cmShaderRayType`)
  for ray-type/camera/light branches: the tree still wins; graphs are leaves.

Two properties matter for mental-model parity:

1. **Order is structure.** Blend/opacity effects are defined by tree order;
   there is no separate "stack" data structure — the tree is the stack.
2. **Scope is a tree position**, not a channel: a shader item sits under a
   material locator (local) or near the root (global), and its scope is its
   path. Shared-vs-local is a position and an inheritance rule, not a flag.

### A.2 Evaluation

The tree compiles lazily per change into what the renderer consumes. The
runtime metrics rows (`numShaderEvals`, `PassPathTraceShaderTime`, IPR
diagnostics) show the evaluation is counted per viewport update — the live
render re-evaluates the tree on change, not per frame. Group opacity, blend
modes, and mask math are still **unverified** semantically (the import IR keeps
them as inert nodes); only command vocabulary is proven.

### A.3 What the fork has

| Host piece | Fork today |
|---|---|
| Ordered stack | Nothing: Teto materials are node graphs (`PBR` / `TETO_PN` via Blender's node editor) |
| Tree edit surface | Blender's shader node editor; no stack pane |
| Texture-layer + projection | Blender texture slots / node chains by UV or object coords |
| Ray-type/camera branches | Kernel settings incl. caustics stay global (`scene.teto_pathtracer`) |
| Import contract | `source/tetopath/docs/design/46-host-shader-tree-integration.md` — three stages landed: source IR (`.tree.json`), catalog, and a read-only Tree view are planned; importer flattens today |

The fork adopts the *shape* (ordered layers, order-is-structure,
scope-by-position) in doc 46's later stages (P4-P6), not by copying Host's
evaluation math.

---

## Part B - The live render (VPR) architecture

Evidence: Ghidra decompilations under
`<analysis-workspace>/ghidra_12.2_PUBLIC/examine/host_live_rework/decomp`
(host) and the strings/call exports under `csv/`, plus the prior
`host_live_preview_progressive_analysis` notes which this pass re-verified.

### B.1 The preview owns four orthogonal tokens

| Token | Evidence | Meaning |
|---|---|---|
| Update flags | named Geometry, Tableau, Shading, Camera, Navigation, Light, Post Buffer, Force | which content category changed |
| Preview state | `FUN_100a2dd38` partial path copies view state into a live preview state without destroying it | the renderer context survives partial updates |
| Progressive counter | `AVPRenderingStart/Stop`, `AVPResetProgressive`, `ProgressiveRenderState::SetProgressiveCount(int)` | the sample counter is reset on content change while resources persist |
| Stats | non-mouse-update samples/sec, bins/passes/aborted-finished buckets | separate accounting for interactive (mouse-driven) refinement |

### B.2 The increment/rebuild decision

`FUN_100a2dd38` (decompiled): when the *eligible* update flags are set —
a change that does not touch export categories like geometry or resolution —
it enters a protected update section: marks an internal update state, copies a
block of view state into the current preview state, and calls function pointers
to update "related renderer data", **without destroying the preview state**.

For the *ineligible* cases it logs one of the full-update reasons and takes the
teardown/rebuild path (`FUN_100a02f28` → `FUN_100a03054` allocates a
renderer-class preview state, overwrites its 0x198-byte config block from the
view, registers it with the scene, and creates the renderer context; see
`host_live_preview_progressive_analysis.md` §“Preview-state construction”): geometry
changed, resolution changed, "Switch Full-Res Mode", "Load Progressive
Render", or "Preview Full Update: Failed Incremental Update".

### B.3 The mouse/navigation policy

`iview.mouseUpdate` is a per-view bit (`0x08000000` in the view flags) that
gates whether *navigation/pointer motion* triggers preview updates at all
(`FUN_100a2621c`, command registration in `FUN_100a1ddd0`). The input handler
(`FUN_100a086e8`) treats motion as an eased interactive transition — a
`powf(..., 0.2)` weight — while the stats keep "Average Non-Mouse Update
Samples Per Pixel" separate from ordinary refinement. There is no
cursor-centered sampling boost; the lowSamples/highSamples pair plus
`rayGL-quality` (`draft` / `extended`) define the refinement budget instead.

### B.4 What the fork now has (this session)

`source/blender/render/intern/tetopath_live.{hh,cc}` implements the
classified half of B.1/B.2:

- `TetopathSceneStamp`: per-category FNV-1a stamps folded from the export
  walk (MeshRef → geometry; Material/TexImage → shading; Camera + kernel
  camera channel → camera; lamp items + SkyLight → lights; KernelSettings →
  settings; width/height → resolution).
- `TetopathUpdateBits` named after the reference vocabulary; `classify_stamp()`
  produces them from two stamps.
- The keep path validates the retained export first and falls back to a full
  rebuild with the reference phrasing:
  `Teto live: incremental update failed (<reason>); doing a full update`.
- Reset reasons are category-named, verified by
  `tools/fork/check_teto_cpp_live_reset.py` (converge → `full (first export)`,
  idle → `kept`, camera edit → `camera`, shading edit → `shading`,
  resolution change → a new session key with `full (first export)`, exactly
  like the reference's full update on resolution change).

---

## Part C - How Spectral connects to Host's live render

Evidence: decompiled `.lx` plugin + `the reference renderer library` analyses recorded in
`the external observation archive (06-progressive-pipeline.md)` §2 and `07-live-save.{md,csv}`
(the analysis workspace; the raw CSVs live in the read-only analysis workspace).

### C.1 The plugin-driving-contract

The Spectral *plugin* is the mirror of Host's own VPR: it registers as an IPR
engine, and Spectral solves the accumulation for it. The contract the reference
implements is five pieces:

1. **Work assignment, not renders.** Every engagement — full render,
   interactive region, net render — is issued to the film as a *named work
   item* ("film '%s': assigning new work %s"). A re-assign supersedes the old
   work **without wiping**: re-issued work re-uses the same device buffers.
   This is the mechanism behind B.2/B.4's "preserve the preview state".
2. **Result staleness is checkable at delivery.** Results carry a work ID,
   a **wipe count** (incremented by any scene mutation; the update-bus message
   type `BTYPE_UPDATE_WIPE_COUNTS`), and a **blend key** for display ordering.
   Delivery-side checks ("discarding outdated interactive region render result
   for work %s") mean the host never has to cancel an in-flight render to stay
   current: it just discards what arrives after it changed its mind.
3. **Region rendering is first-class.** An interactive region has a feathered
   edge, is specified in pixels, and may carry its own `samplesPerPixel`. The
   denoiser contract is explicit: denoise only at the end of a render while an
   interactive region is active — mid-render denoise pauses during drags.
4. **Cadence is a user setting, priority is an enum.**
   `oc_viewportRefreshInterval`, `oc_renderPriority` (High/Medium/Low; "Invalid
   render priority: %d"), `oc_fitToViewport` — the cadence contract is
   wall-clock (interval between publishes, FPS/ms overlay), not sample counts.
   Live geometry is a separate per-mesh opt-in (`oc_live`); see C.4.
5. **Finished work parks.** A finished live render stays in a paused state;
   continuing keeps the film; restarting wipes it. Saving render state is an
   explicit command (never implicit during live) and the engine refuses
   `saveRenderState` while real-time mode is active.

### C.2 Connection summary in one line

**Plugin: translate scene → engine snapshot; host: never owns the film; engine:
re-assigns work to the same buffers; staleness is delivered, checked and
discarded after the fact.** The Host host contributes the update-category
flags, mouse gating, and quality ladder on top of that contract.

### C.3 What the fork has

| Contract piece | Fork today |
|---|---|
| Named work + re-assign | L1 session: chunked `advance()` with `sample_offset`, cancel-and-retry same offset |
| Delivery-side staleness | Publish checks `control.cancelled()` + generation before `RE_engine_begin_result`; doc 53 wants three explicit tokens (wipe/work/blend) — not yet split |
| Region render w/ feather | Not implemented (doc 53 L4; notes it as later) |
| Interactive-region denoiser pause | L3 partially: Draft profile disables heavy features; no mid-render denoise |
| Cadence/priority knobs | Python cadence is event-driven, not interval-based; no priority enum |
| Parked/paused film | The converged session stays retained and re-publishes |

### C.4 Plugin decompilation round (2026-11-01, project `SpectralPlugin`)

Decompiled `RenderManager`/`UiManager` in the plugin `.lx`
(`<analysis-workspace>/ghidra_12.2_PUBLIC/examine/host_live_rework/decomp_spectral/`).
Corrections to the
vocabulary above:

- **`oc_live` is the per-mesh Live Geometry Update opt-in.** Corrected
  2026-11-02 from the `SpectralMeshPackage` decompile: `pkg_SetupChannels` adds
  `oc_live` as a boolean on `mesh` items, defaulting to
  `GetLiveGeometryUpdateDefault()` → user value `oc_liveGeometry`; the UI
  label is "Live Geometry Update (Spectral)". `HostManager::IsLiveGeomtryMeshItem`
  returns true for a mesh with `oc_live == 1` (animation/alembic renders
  bypass the toggle). `StartRender` uses the same flag to read
  `oc_proxyFilename`; a non-empty proxy takes the `LoadMeshFromORBX` path, so
  LiveDb proxy loading is a sub-case of live geometry, not the flag's
  meaning. The cadence knob is the `spectral.refresh` command plus the viewport
  resolution/position user values.
- **Visibility is a two-level gate.** `HostManager::IsItemVisible` first
  honours the host `render` channel (`1` = visible, `2` = hidden); otherwise
  it tests `hVisible` against the bit set `0x230023`, i.e. values
  `{0,1,5,16,17,21}` are visible. Items whose `render` is off or whose
  `hVisible` is outside that set have their live-mesh pin deleted.
- **Live-mesh bookkeeping is not a type test.** `SceneGeometryGroup::IsLiveMesh`
  is membership in the item→pin map (`AddMeshToLiveMeshList` inserts pin
  `-1`), separate from the `oc_live` eligibility gate. The host accepts an
  add/change item when `IsLiveGeomtryMeshItem || IsLiveMesh`, so the map is a
  registration cache, not an eligibility rule.
- **Render cache create flags are a bitmask, not a mode enum.**
  `CreateRenderCache` requests `0x102`
  (`LXfRENDERCACHE_TRACK_CURRENT_SCENE | GEOCACHE_GENFUR`) by default and
  `0x103` (same `| GEOCACHE_DISPLACE`) when Kernel → Polygon Displacement is
  on. Only the displace bit varies; the host maps bit 0 to render-job option
  `0x80000` and bit 1 to `0x200000` (`rcache.cxx`, `0x100b191d0`). With the
  bit set, the cache contains Host's micropolygon-displaced geometry and the
  plugin skips Spectral displacement nodes.
- **Two update channels, not one.** Geometry deltas ride
  `ILxRenderCache`/`ILxGeoCacheSurface` listener callbacks
  (`GeoCacheSurfaceAdd/Remove/GeoUpdate/XformUpdate`). Materials, lights,
  camera, kernel, post, and outputs never ride that channel: `SceneListener`
  callbacks only set member flags or fill queues on `IdleVisitor`, and
  `IdleVisitor::vis_Evaluate` applies them once in a fixed order, ending in a
  single `RenderManager::UpdateChangeManager`. So the reference's own split is
  **geometry residency vs scene-graph evaluation**, and a shading edit cannot
  force a geometry rebuild. Evidence: `spectral-live-render-connection.md`
  Sessions 4-5. This is the shape doc 59's `PlanScope`/`FilmScope` split
  generalises.
- **Render priority is inverted between host and the API.**
  `UiManager::SetRenderPriority` maps host's `oc_renderPriority` user
  value (2 = High, per the priority command names) to the API value 0,
  and 0 → API 2; unset defaults to API 2 (Low). A fork priority enum
  should be 0-2, default lowest.
- **Non-restarting kernel pins.** `RenderManager::
  SetNonRestartingIntKernelPin` pushes a host channel value into the
  matching kernel pin on the render target and calls
  `UpdateChangeManager(false)`: renderer setting changes that do not
  rebuild the scene. This validates doc 53's settings-only keep path —
  the fork's stamp already classifies it as `settings` and keeps the
  film.
- **Progressive save during a live run.**
  `RenderManager::CheckForProgressiveSave` is an opt-in interval save
  (`oc_progressiveSaveEnabled`, `oc_progressiveSaveInterval`, PNG/EXR
  per `oc_progressiveSaveFormat`). It is a *different* contract from
  `saveRenderState` (saved kernel state), which the engine refuses
  during real-time mode.
- **Region math.** `SetFilmEffectRenderRegion` reads host's film-effect
  `region`/`regX0..regY1` channels, scales them by the host resolution
  when `IsUsingHostResolution`, and writes origin/size into the render
  target; the no-region default is explicit (origin 0, size
  0xffff0001-ish). Pixel-space, optional, hostile-to-fabricated-values.

---

## Part D - What to adopt next (the queue)

Ordered by leverage, mapped to doc 53 slices:

1. **L2 second half — export cache (borrow mode).** Host's partial update and
   Spectral's work re-assign both mean "re-issue the work against the same
   buffers, physically re-encoding only what changed". The fork now classifies
   *what* changed (this session) but still re-exports every payload. Add the
   session-owned `TetopathExportCache` (content-stamped, borrowable temp dir)
   so a camera/light edit re-encodes nothing. Docs 53 §7.3.
2. **Three explicit staleness tokens** (wipe count / work id / blend key)
   instead of one fingerprint check, so a stale frame can be dropped without
   cancelling the render behind it (C.1-2).
3. **Cadence as a user interval + priority enum** (Live refresh interval,
   render priority High/Medium/Low) — small Python + RNA work, big UX match to
   `oc_viewportRefreshInterval`.
4. **`live_full_res`** with the "Switch Full-Res Mode" full-update reason.
5. **P5/P6 of doc 46** if the stacked-shader-tree document model is wanted in
   the fork: source IR Tree view read-only first, then a native layer stack —
   this is the "Host way of stacking shaders" the fork currently flattens.
6. **L4 viewport + region** only after 1-3 (doc 53's ordering).

---

## Provenance contract

Per `00-provenance.md`: claims above trace to the named sources; the decompiled
bodies stay in the read-only workspaces
(`<analysis-workspace>/ghidra_12.2_PUBLIC/examine/host_live_rework/decomp`,
`decomp_spectral`, and the Ghidra projects `HostHeadless`/`SpectralPlugin`);
structural vocabulary
and behaviors are what entered this page. Unverified semantics are marked
(group/mask blend math; the numeric lowSamples/highSamples values — the
mapping from the reference's quality cluster to sample limits is still
data-recovery work in the Ghidra project).
