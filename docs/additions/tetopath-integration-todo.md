# tetopath integration: code TODO

Status: **living list** (2026-12-03). Ordered work for the Operandi ↔ tetopath
integration. Each item is code + tests, not a spec; the behaviour specs stay
in the design notes linked per item. Work top to bottom, but the priority
bands are advisory.

**Rules that apply to every item:** full tier before calling it done
(`cargo fmt --check`, clippy `-D warnings`, workspace tests); new tools also
need the speed guard; no commits without the maintainer's OK; Cycles stays the
reference until `docs/RENDERING.md` says otherwise.

## Done (context, so it is not re-listed)

- SDF programs 0–5 (Mandelbulb, Menger, Julia, Mandelbox, Quaternion,
  Sierpinski): estimators, rows, channels, packet, Properties,
  add/undo/save/reopen tests; `mandelbulb_smoke` and
  `shader_contract_smoke` green.
- Live renderer M1 and the M2 slices: image textures, Checker/Noise
  procedurals, environment/HDRI layers, bump/normal, material constants,
  physical lights, capability panel.
- Backend wiring: ray depths, Maximum Radiance, World Lights Diffuse, lens
  distortion, film back, round edges, coat darkening, coat IOR, sheen tint,
  dispersion.
- Render GUI: EV/ACES for both engines, camera film width, kernel ray depths
  and GI clamp.

## P0 — finish the SDF integration (Phase F)

Source: [tetopath-breathing-fractals.md](tetopath-breathing-fractals.md)
§Phase F. This is the next slice of the work just landed, and it unblocks OSL
on SDFs.

- [x] **F1. SDF material tag.** `SdfItem.material: String` (serde default,
      empty = `Default`), `SdfEdit::Material`, `SdfRow::Material` in every
      program's row list, trim/normalise, validation. Files:
      `crates/operandi-core/src/sdf.rs`. Tests: tag default, edit, undo/redo,
      save/reopen in `crates/operandi-core/tests/sdf_items.rs`.
      *Size S.*
- [x] **F2. Channel.** `material` text channel in
      `crates/operandi-core/src/sdf_channels.rs`, getter and setter via
      `item.channel`; undo is the ordinary `EditSdf` step. Tests: get/set,
      round-trip, empty.
      *Size S.*
- [x] **F3. Properties.** Material row in
      `crates/operandi-app/src/sdf_ui.rs`: combo of
      `scene.material_names()` plus free text; show whether the tag has an
      OSL program and which tree material will shade it. Test:
      `changed_edits` emits one `Material` edit.
      *Size S.*
- [x] **F4. Carrier.** `RenderSdf.material: String` and
      `RenderSdf.shader: Option<RenderShader>` in
      `crates/operandi-cycles/src/lib.rs`, filled by `scene_sdfs`; the packet
      copies both. The shader is needed because the packet has no scene and
      must emit the tag's surface. Test: `scene_sdfs` carries the tag, the
      empty tag and the compiled shader.
      *Size S.*
- [x] **F5. One surface helper.** Extracted the per-tag surface evaluation
      into `SurfaceQuery` + `tagged_surface` in
      `crates/operandi-cycles/src/lib.rs`, used by `scene_meshes_of` and
      `scene_sdfs`. No behaviour change for meshes (packet tests guard it).
      *Size M.*
- [x] **F6. Packet.** SDFs grouped by tag; one `Material` per distinct tag
      (shared with the meshes' OSL map), each `OslSdf.material` points at it.
      `push_material` now builds Material + textures + OSL for meshes and
      SDFs. Tests: two SDFs sharing a tag give one Material and one OSL link;
      the untagged SDF keeps the scene clay; a tagged SDF's albedo comes from
      its compiled surface.
      *Size M.*
- [x] **F7. Reports.** The `pattern` role note in `push_material` (tetopath
      refuses it by name; `closure` binds, so the old note is gone), and an
      SDF note when its material needs UVs. The capability panel names the CPU
      oracle's no-OSL refusal and `pattern`. Files: `packet.rs`,
      `preview_ui.rs`. Tests: `a_pattern_osl_role_is_reported`,
      `a_closure_osl_role_binds_without_a_note`,
      `an_sdf_material_that_needs_uvs_is_reported_not_silently_mapped`.
      *Size S.*
- [x] **F8. tetopath plan + Metal test.** `osl_shader_plan_smoke` now has an
      `OslSdf` + `Material` + `OslShader` scene: the plan carries the SDF and
      one compiled program, the SDF material's `osl_program` is set and its
      `osl` is the plan program, the CPU oracle refuses it by name, and on a
      Metal device a constant OSL albedo changes the SDF picture from the
      no-OSL control. Built with `sh build.sh`; both smoke tests pass.
      *Size M.*
- [x] **F9. Docs.** Updated the Phase F section,
      `osl-shader-authoring.md` (SDF surfaces are a shading target),
      `docs/PROGRESS.md` and the tracker row; the old "OSL on an SDF is
      unsupported" claim is corrected.
      *Size S.*

**Done when:** acceptance 9–13 of Phase F pass; a tagged SDF renders that
tag's colour/roughness; two SDFs share one Material and one OSL program; an
OSL surface changes the Metal picture; the CPU oracle refuses it by name; the
capability panel says which engine draws what.

## P0 — M2 exit: displacement

Source: [tetopath-live-renderer.md](tetopath-live-renderer.md) §6.1, M2.

- [x] **D1. Procedural height.** Find the displacement layer's source type
      (image vs procedural) in the shader tree and, for a procedural height,
      write tetopath's `PlanMaterial.displacement_*`. Keep the current named
      refusal for image displacement (tetopath loads plan images after mesh
      construction). Files: `crates/operandi-tetopath/src/packet.rs` (the
      `shader.displacement != -1` note), `crates/operandi-cycles/src/lib.rs`
      (`RenderShader.displacement`), the shader tree layer. Tests: procedural
      writes the channels; image stays a note; a material without it is
      unchanged. *Size M.*
- [x] **D2. Capability row.** The panel names procedural height as supported
      and image displacement as not; no silent flatten. Files:
      `preview_ui.rs`. *Size S.*
- [x] **D3. Docs.** M2 exit marked done; `tetopath-backend-wiring.md` gap A
      updated. *Size S.*

## P1 — quality: AOVs, denoise, light groups (M3)

Source: [tetopath-backend-wiring.md](tetopath-backend-wiring.md) §A and
[tetopath-live-renderer.md](tetopath-live-renderer.md) M3.

- [ ] **Q1. ABI v3 for AOVs.** `OtConfig.aov_mask` exists but only beauty
      comes back. Add an AOV snapshot or callback (bump `OT_ABI_VERSION` to
      v4; v3 added the denoise status; never expose C++ types). Files: `crates/operandi-tetopath/native/ot.h`,
      `native.rs`, `lib.rs`, `live.rs`; tetopath `OtConfig`/AOV buffers.
      Tests: version mismatch refused; each requested pass returns a buffer;
      no callback after destroy. *Size L.*
- [ ] **Q2. Render Outputs.** Wire `Settings.passes`/`Settings.values` to the
      ABI mask, save EXR/PNG as the existing render outputs do, and report
      unsupported passes. Files: `render_outputs_save_tests.rs`,
      `render_item_ui.rs`, `packet.rs`. *Size M.*
- [x] **Q3. Denoise: request, status, sweep.** (2026-12-05) The Preview's
      Denoise checkbox emits one tetopath `Denoise` post layer; `auto`/`oidn`
      use OIDN when the build has it and the bilateral floor otherwise,
      `atrous` names the CPU oracle, and the opt-in MetalFX toggle requests
      the temporal filter falling back with a named status. The engine's
      `SupervisorStatus.denoise` now crosses the C ABI as `OtStatus.denoise`
      (ABI v3; every publish forwards a changed line, not only the terminal
      status) and the Preview's status bar shows the line ("denoise:
      metalfx", "denoise: bilateral fallback: …"), cleared when a render
      restarts. Tests: the packet emits every method by name and no longer
      reports denoise as unsupported; the live callback receives a non-empty
      status; the status-bar helper hides "off". The comparison probe
      `denoise_sweep` prints RMSE against a 256-spp reference and wall time
      for off/auto/metalfx at 1/4/16 spp, with the 2026-12-05 numbers in
      [denoise-sweep-2026-12-05.md](denoise-sweep-2026-12-05.md).
      *Done 2026-12-05.*
- [x] **Q3b. A denoised film the Preview can see.** Done 2026-12-05. The
      sweep first showed the `auto` arm was RMSE-identical to `off` because
      tetopath's bilateral/OIDN/atrous denoise is a display-stage post and the
      linear film snapshot was raw unless MetalFX ran. tetopath now keeps the
      post stack's linear output (after the linear-light layers, before
      exposure and the display encode) in `PostWorkspace::post_linear` when
      `SupervisorConfig::post_linear_film` is set, and the supervisor serves
      that film to snapshots and the result callback. Operandi's bridge sets
      the flag, so the Preview keeps its own EV/ACES/LUT and still sees the
      denoised film. An upscaled publish runs the stack at display extent, so
      it serves the raw film for that generation rather than a stale copy;
      AOVs are unaffected. Tests: tetopath's `post_linear_film_smoke` (the
      kept copy is pre-encode and filtered; the default path allocates
      nothing) and `auto_denoise_changes_the_preview_film` (CPU oracle).
      Sweep: `auto` now lowers RMSE at every sample count (0.0110 → 0.0093 at
      1 spp, 0.0068 → 0.0064 at 16 spp) at 2-5 ms. *Done 2026-12-05.*
- [ ] **Q4. Light groups.** `PlanLight.collection` plus group AOVs; blocked on
      Q1. *Size M.*
- [ ] **Q5. Light linking.** Sets-to-names mapping for
      `PlanLight.include`/`exclude` from `SceneLight.light_membership` and
      `RenderMesh.light_set`; report unmapped sets. *Size M.*
- [ ] **Q6. Lamps only.** Suppress emissive-mesh contributions when
      `Settings.lamps_only`; no direct tetopath channel, so decide how (a
      material flag or a plan filter) before coding. *Size S, decision
      needed.*

## P1 — remaining wiring and GUI

- [x] **W1. Film scale.** The Render item gains `film_scale` (1, 2 or 4; a
      tetopath-only row shown in the Kernel palette), `Settings` carries it,
      and the app sends it as `Config.film_scale`. The CPU-oracle test checks
      a 2× render still returns the picture's own size. *Done 2026-12-04.*
- [x] **W2. Adaptive gate.** Decided: Cycles' Noise Threshold and tetopath's
      `adaptiveStrength` are both a relative standard error of the pixel
      mean, so the Preview's threshold is sent 1:1; 0 turns the gate off and
      keeps tetopath's own valid default strength. The Render item's
      `adaptive_min_samples` goes to `adaptiveMinSamples`. Packet tests cover
      on, off and the minimum. *Done 2026-12-04.*
- [ ] **W3. Diffuse model.** Blocked on tetopath's Oren-Nayar having no
      roughness of its own (it reuses the glossy roughness, which would change
      reflections). Either add a tetopath roughness channel or keep reporting.
      *Size M, upstream.*
- [x] **W4. Camera shape fields.** Core `CameraSettings` gains aperture
      aspect/roundedness/edge, central obstruction, pixel aspect,
      perspective correction, optical vignette distance/scale and the
      Seidel gate plus four coefficients (Iris Blades/Rotation already
      existed); the Camera View and Lens Shape sections edit them, they save
      at native version 67 only when a row leaves its default, and the
      packet writes each channel when set. The packet reports and turns off
      the vignette/Seidel terms without Depth of Field and the obstruction
      on a bladed aperture, and clamps hand-edited out-of-range values. Tests
      cover the translation, the packet refusals and a CPU-oracle framing
      render where Pixel Aspect 2 halves the cube's width and keeps its
      height. Cycles ignores the lens shape. *Done 2026-12-04.*
- [ ] **W5. Light extras.** Core fields for exposure (EV), shadow
      samples/softness/bias, two-sided area emission and light role; UI,
      packet, tests. Source gap B. *Size L.*
- [x] **W6. Kernel rest.** The Render item now stores
      `path_termination_power`, `adaptive_min_samples` and
      `ray_cone_filtering`, the Kernel palette edits them, and the packet
      writes `pathTerminationPower`, `adaptiveMinSamples` and
      `rayConeFiltering`. Old scenes keep version 27/36; a non-default row
      saves at version 66. NRC still waits on Metal. *Done 2026-12-04.*
- [ ] **W7. Post.** Dither still open. tetopath denoise is complete: the
      request arm, the status line in the Preview's status bar, the linear
      film that carries the result to the picture (Q3b), and the comparison
      probe (Q3). Dither is the remaining post item. Source:
      `tetopath-render-gui.md` §Post control. *Size S.*

## P2 — SDF families and presentation

Source: [tetopath-breathing-fractals.md](tetopath-breathing-fractals.md)
§Phase G and [sdf-fractal-catalogue.md](sdf-fractal-catalogue.md).

- [ ] **S1. Warp stack and traps.** The short G2 warp stack (fold/offset/
      rotate rows) with a per-item stack; test add/remove/reorder/undo and the
      estimator's bounds. *Size L.*
- [ ] **S2. Parameter budget.** `step_scale` in `params2.w` first; one
      144-byte `OslSdf` bump (`params3`, `meta2`) when a family needs it,
      with the contract test and the Metal/CPU mirror. *Size M.*
- [x] **S3a. Sierpinski tetrahedron.** Renderer-first program 5 with the
      tetrahedral-mirror fold (no new `OslSdf` fields), CPU and Metal DEs,
      plan acceptance and smoke coverage; Operandi `sdf.sierpinski`.
      *Done 2026-12-03.*
- [x] **S3a2. Escape-time families.** Programs 6–10 (Mandelbulb Julia,
      Burning Ship, Mandelbar, Celtic, bicomplex), also without new
      `OslSdf` fields: CPU and Metal DEs, plan acceptance, smoke coverage,
      Operandi items `sdf.bulbJulia`, `sdf.burningShip`, `sdf.mandelbar`,
      `sdf.celtic`, `sdf.bicomplex`, rows, channels, packet and tests.
      *Done 2026-12-04.*
- [ ] **S3. Remaining new families.** Mandelbox `box_limit`/rotation and a
      quaternion `variant` row on programs 2/4, per the catalogue's wave 1;
      then Kleinian/Apollonian after a renderer smoke gate. *Size L each.*
- [ ] **S4. SDF presentation.** Icon (icon studio, rendered), box picking in
      the viewport, and the Phase G GUI check. Existing pending items from the
      G1 row. *Size M.*

## P2 — product and polish (M3/M4)

- [ ] **P1. Subdivision and normals/UV seams** on `RenderMesh`; confirm
      Operandi's CPU subdivision is enough and there is no double dicing.
- [ ] **P2. Performance and memory.** 1080p preview at interactive rates; no
      leaks over repeated starts; measure before changing the handoff. If 4K
      needs it, plan an IOSurface/shared texture path (not v1).
- [ ] **P3. Preferences/engine selector, docs, feature flags, packaging, CI.**
      `--features cycles`, `tetopath`, both/neither; feature-off builds
      unchanged; macOS signed build; Windows/Linux build with the feature off.
- [ ] **P4. Golden images.** Same `.mrx` through the CLI and the library is
      byte-identical; Cycles vs tetopath within a perceptual tolerance for
      framing/exposure.

## Decisions still open

1. **AOV delivery shape** (snapshot vs callback) and who owns the ABI v3
   change.
2. **Denoise stage**: tetopath display post or Operandi post.
3. **Light linking names**: object names, collection names, or both, and how
   Operandi sets map.
4. **Camera/light/kernel extras**: one shared struct per area (risk of false
   parity) or a tetopath-only subtree. The W1/W6 kernel rows went on the
   shared Render item, marked tetopath-only.
5. **Post/display ownership**: one owner per output, or Preview and final
   render diverge on purpose.
6. **Diffuse model**: add a roughness channel in tetopath, or keep the report.

## Suggested next three

1. **Q1–Q3**: AOVs (ABI v3), Render Outputs and denoise, the first P1 quality
   slices.
2. **W5**: the light extras from gap B (W4 camera shape landed 2026-12-04).
3. **S1/S3**: the warp stack or the remaining SDF families.

Phase F (F1–F9) is landed; its record stays above for context. D1–D3 (the M2
exit) landed 2026-12-04; W1, W2, W4 and W6 landed the same day (film scale,
the adaptive gate, the camera lens shape and the rest of the kernel knobs);
the P0 and W rows stay for context.

Not in this list: the parked Fireplay/volume idea
([volume-and-flame-emitter.md](volume-and-flame-emitter.md),
[fireplay-operandi-tetopath-workflow.md](fireplay-operandi-tetopath-workflow.md)).
