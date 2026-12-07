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

- [x] **Q1. ABI v4 for AOVs.** (2026-12-05) `OtConfig.aov_mask` now
      delivers: `OtCallbacks.on_aov` is called once per requested data pass
      after `on_result`, carrying an `OtAov` (channel, extent, components,
      borrowed floats); beauty stays the linear film. tetopath's
      `AovBuffers` never crosses the boundary, and an empty plane (nothing
      for that channel) is skipped rather than sent. The Rust side mirrors
      the ten `AovChannel`s (raw number, mask bit, components, tetopath's
      name) and turns each plane into `Message::Aov`; the ABI check now also
      compares `OtAov`'s size and refuses a library from another version by
      name. Files: `native/ot.h`, `native/ot_ffi.cpp`, `native.rs`, `lib.rs`,
      `live.rs` (the mask is part of the restart key). Tests:
      `aov_channels_round_trip`, `an_older_abi_is_refused_by_version`,
      `requested_aovs_follow_the_film` (normal, depth, material and albedo
      all arrive after the 32×32 film), and
      `dropping_a_running_session_delivers_no_later_callbacks` (drop joins
      the worker while a 4096-spp AOV render runs).
      The Preview requests no passes yet; Q2 maps Render Outputs to the mask
      and consumes the planes. *Done 2026-12-05.*
- [x] **Q2. Render Outputs.** (2026-12-05) The Preview's tetopath settings
      now carry the scene's Render Outputs: `Request::tetopath_settings`
      fills `Settings.passes`/`Settings.values` from
      `shading_tree().render_outputs()`, and `packet.rs` turns the passes it
      can serve into `ScenePacket.aov_mask` (Depth → tetopath depth, Normal →
      normal, Diffuse Color → albedo). Passes with no channel (the direct and
      indirect light passes, AO, UV, cryptomatte, material groups, …) and
      material values are named in the packet's report, never written as
      black. Both render loops keep reading past the film until `Done` so
      every `Message::Aov` is collected; `attach_aovs` expands each plane to
      RGBA as a Cycles `Pass` on the final `Image`. Preview Save Image writes
      the supported outputs beside the picture through the existing
      `output_file`/`output_pictures_in`/`save_output` path (Depth,
      Shading/Geometric Normal, Diffuse Color), skips Final Color/Alpha (the
      saved picture already is them) and says in the status line when the
      picture has no AOVs yet. The capability panel lists the supported
      outputs and names the rest. Tests:
      `render_output_passes_become_the_aov_mask_and_report_the_rest`,
      `aovs_become_cycles_passes`, `render_outputs_come_back_as_passes`
      (native CPU oracle) and `tetopath_aovs_save_as_render_outputs`.
      *Done 2026-12-05.*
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
- [x] **Q4. Light groups.** (2026-12-05) A light's LP-22 group name
      (`LightSettings.lpe_label` → `SceneLight.lightgroup`) now reaches
      tetopath's `group` channel, where a Light Group item matches it to
      scale or switch the light. tetopath has no per-group AOV channel, so
      `Settings.light_groups` is still reported (never silently dropped) and
      the capability panel lists group passes as unsupported. Files:
      `packet.rs`. Tests: `light_groups_are_stated_not_dropped` checks the
      channel and the report.
      *Done 2026-12-05.*
- [x] **Q5. Light linking.** (2026-12-05) A linked light's receiver-set
      mask becomes tetopath's object-name `include`/`exclude` lists: meshes
      (`meshN`) and SDFs (`sdfN`, from the new `RenderSdf.light_set`) are
      the receivers, and the shorter list is written. A mask that lights
      nothing excludes every receiver. tetopath's Metal transport refuses
      linked lights, so a Metal preview switches that packet to the CPU and
      the report says so; per-object Receive Shadows has no channel and is
      reported. Files: `packet.rs`, `preview.rs`,
      `operandi-cycles/src/lib.rs`. Tests:
      `light_linking_becomes_include_and_exclude_names`,
      `an_sdf_can_be_named_by_a_linked_light`,
      `linked_lights_switch_a_metal_preview_to_the_cpu`,
      `scene_sdfs_carries_the_receiver_light_set`.
      *Done 2026-12-05.*
- [x] **Q6. Lamps only.** (2026-12-05) Decided as a plan filter:
      tetopath has no separate light-sampling switch, so `material_channels`
      zeroes the emission weight of every emissive surface when
      `Settings.lamps_only` and adds a report note (leaving it on would light
      the scene through NEE). The unshadowed helper render stays Cycles-only.
      Test: `lamps_only_switches_emissive_surfaces_off`.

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
- [x] **W5. Light extras.** `LightSettings` gains exposure (EV), shadow
      samples/softness/bias and two-sided area emission, plus a
      Key/Fill/Rim/Practical/Other role; the Light view edits them (shadow
      rows only while Shadow Type is Ray Traced, Two-Sided on Area lights)
      and `item.channel` names each one. The packet writes
      `shadowSamples`, `shadowSoftness`, `shadowBias`, `twoSided` (area
      only) and `role`; exposure is folded into the light's strength for
      both engines, and Cycles ignores the tetopath-only rows. A light that
      uses an extras row saves at native version 95;
      defaults keep the older number. Tests cover the edits and undo, range
      refusals, save/reopen, the channels and the packet. Bounce cards and
      tetopath's Sun role stay open. Source gap B. *Done 2026-12-04.*
- [x] **W6. Kernel rest.** The Render item now stores
      `path_termination_power`, `adaptive_min_samples` and
      `ray_cone_filtering`, the Kernel palette edits them, and the packet
      writes `pathTerminationPower`, `adaptiveMinSamples` and
      `rayConeFiltering`. Old scenes keep version 27/36; a non-default row
      saves at version 66. NRC still waits on Metal. *Done 2026-12-04.*
- [x] **W7. Post.** Dither landed 2026-12-05: an app-side ordered 8×8 Bayer
      offset in `display_pixels`, just before the 8-bit quantize, with
      `Saved.dither`/`Saved.dither_strength` and the Preview Settings rows.
      tetopath denoise is complete: the request arm, the status line in the
      Preview's status bar, the linear film that carries the result to the
      picture (Q3b), and the comparison probe (Q3). Source:
      `tetopath-render-gui.md` §Post control. *Size S.*

## P2 — SDF families and presentation

Source: [tetopath-breathing-fractals.md](tetopath-breathing-fractals.md)
§Phase G and [sdf-fractal-catalogue.md](sdf-fractal-catalogue.md).

- [ ] **S1. Warp stack and traps.** The short G2 warp stack (fold/offset/
      rotate rows) with a per-item stack; test add/remove/reorder/undo and the
      estimator's bounds. *Size L.*
- [x] **S2. Parameter budget.** (2026-12-05) `step_scale` is in `params2.w`
      (default 0.9, range 0.1..1): the plan reads `stepScale`, the CPU and
      Metal marches clamp and use it, `SdfItem` has the row/`SdfEdit` and the
      `stepScale` channel on every program, and `RenderSdf`/the packet carry
      it. Tests cover the plan default and refusal, the CPU march at 0.5, the
      channel on every program, undo/save/reopen and the packet channel.
      The 144-byte `OslSdf` bump (`params3`, `meta2`) landed with Kleinian
      (program 11), with the contract test and the Metal/CPU mirror.
      *Size M.*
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
- [x] **S3a3. Kleinian limit set.** Renderer-first program 11 with the
      catalogue's abs fold, sphere inversion and similarity, on the 144-byte
      `OslSdf` (`params3` inversion/similarity/clamp, `julia_c.xyz` offset);
      CPU and Metal DEs, plan acceptance, smoke coverage; Operandi item
      `sdf.kleinian`, rows (`InversionRadius`, `SimilarityScale`, `Offset`,
      `MinRadius`), channels, packet and tests. *Done 2026-12-05.*
- [x] **S3. Remaining new families.** (2026-12-06) Mandelbox `box_limit` and
      an optional per-iteration axis-angle rotation, and a `variant` row
      (Standard/Conjugate/Abs/Celtic) on the Julia (2) and Quaternion (4)
      programs, per the catalogue's wave 1. `box_limit` rides `params3.w`,
      `variant`/rotation `meta2.x/.y`, and the axis-angle `julia_c.xyz/.w`
      (radians; the plan reads the channel in degrees and converts); the
      rotation is off by default, so earlier scenes keep their shape.
      Non-standard variants cap the march step at 0.75 on CPU and Metal.
      Operandi adds the rows, edits, channels, Properties controls,
      `RenderSdf` fields and packet channels. Tests cover the plan defaults,
      each variant's DE and refusal, Mandelbox limit/rotation DE, item
      defaults/undo/save-reopen, channels and the packet; `gpu_parity` adds
      `mandelbox-rotated` and `quaternion-abs-variant` CPU/Metal image
      parity. Apollonian stays open after a renderer smoke gate.
      *Size L each.*
- [x] **S4. SDF presentation.** Icon (icon studio, rendered), box picking in
      the viewport, and the Phase G GUI check. Existing pending items from the
      G1 row. *Size M.* The icon is `Icon::TreeSdf` (slug `tree-sdf`),
      rendered from `tools/icon-studio/icons/tree-sdf.opscene` and wired into
      the Items list and the Add Item catalog (artwork awaits the maintainer's
      visual approval). Box picking is wired and tested
      (`viewport/pick_sdf.rs`); the guide page is
      `guide/reference/sdf-items.md`. The GUI check is item 18 of
      `docs/TETOPATH_PREVIEW_GUI_QA.md`: march box, picking, mesh-in-front,
      hidden no-pick, Show Label, tetopath preview and Step Scale pass there.
      The Preview currently offers tetopath only (`CYCLES_PREVIEW` off), so
      the Cycles caveat is covered by
      `cycles_capabilities_name_the_sdf_item_it_cannot_draw`. *Done
      2026-12-05.*

## P2 — product and polish (M3/M4)

- [x] **P1. Subdivision and normals/UV seams** on `RenderMesh`; confirmed:
      Operandi evaluates subdivision at the render level before building
      `RenderMesh`, the packet writes the final triangles with
      `subdivisionLevel` 0 (no double dicing), per-corner UV/normal indices
      keep seams, and normals go to world space by the inverse transpose.
      Tests: `a_subdivided_surface_is_sent_final_and_not_diced_again`,
      `a_uv_seam_keeps_one_uv_per_triangle_corner`,
      `normals_and_points_follow_a_non_uniform_transform`.
      *Done 2026-12-05.*
- [x] **P2. Performance and memory.** (2026-12-06) The P2 probes landed in
      `crates/operandi-tetopath/src/preview.rs`:
      `preview_performance_sweep` prints 1080p first-frame latency, frame
      cadence and the `film_to_image` handoff; the numbers are in
      [preview-performance-2026-12-06.md](preview-performance-2026-12-06.md).
      A warm Metal restart reaches its first frame in ~30 ms (77–113 ms cold)
      and refines every ~216 ms, which is tetopath's 32-spp publish batch at
      this size; the Rust handoff is ~3.4 ms (under 10 ms worst), so it is not
      the bottleneck and needs no v1 change.
      `preview_repeated_starts_do_not_grow_memory` runs 12 full-size starts
      after 4 warm-ups and keeps RSS within 176 kB, so the session, Metal
      objects and frame buffers are released. 4K (≈14 ms handoff if nothing
      else changes) remains a later profile, not a v1 IOSurface decision.
      *Done 2026-12-06.*
- [x] **P3. Preferences/engine selector, docs, feature flags, packaging, CI.**
      (2026-12-06) The Preview's Engine picker now falls back to Cycles when
      the build has no tetopath, so feature-off and release builds keep a
      working Preview instead of opening on an engine that isn't there;
      `Engine::available` also asks the Cycles feature rather than assuming
      it. Where tetopath is present it remains the default and only offered
      engine. Tests:
      `tetopath_is_the_default_and_only_offered_preview_engine` and
      `cycles_is_the_preview_fallback_when_tetopath_is_not_in_the_build`.
      A dedicated Preview page (`docs/guide/src/rendering/preview.md`) covers
      the window, toolbar, engine picker, status and capabilities; the
      feature-off fallback is stated there.
      Feature matrix checked with `cargo check -p operandi-app
      --no-default-features` and with `cycles`, `tetopath` and
      `cycles,tetopath`: all four compile, as does the release set
      `cycles,painting,python,tetopath` (USD is left out here; its libraries
      are built on the maintainer's Mac). The default workspace clippy/test
      (no engines) and `--features tetopath` clippy both pass, so feature-off
      builds are unchanged apart from the working fallback. A build with no
      engine at all now names the engine it is missing in the picker's
      tooltip instead of always blaming tetopath.
      Licence: because a release now links GPL-3.0-only tetopath, the About
      fine print no longer says "or later" in such a build; it names the
      GPL-3.0-only renderer instead, and a feature-off build keeps the old
      line (`files::about::licence_note`, tested by
      `the_licence_line_matches_whether_tetopath_is_in_the_build`;
      docs/DEPENDENCIES.md records the decision).
      Packaging: `scripts/release-macos.sh` now carries tetopath like the QA
      bundle (feature, dylib, Metal kernels, manifest, licence), and both
      scripts stage it through one block in `scripts/macos-app-bundle.sh`.
      The staged bundle was checked directly (dylib in Frameworks, kernels and
      manifest in Resources, licence present). `scripts/build-tetopath.sh`
      also installs the notices of what the dylib links statically —
      OpenSubdiv's LICENSE.txt/NOTICE.txt and MaterialX's LICENSE — and the
      bundle copies them beside tetopath's own licence. Not run here: a
      signed, notarized release, because this machine has no Developer ID
      identity; the release signing loop covers `Contents/Frameworks/*.dylib`,
      as it already does for Cycles and USD. Linux/Windows stay feature-off;
      default CI already builds and tests that case. The GUI QA checklist
      (`docs/TETOPATH_PREVIEW_GUI_QA.md`) now matches the tetopath-only picker
      and adds the feature-off run.
      *Done 2026-12-06.*
- [x] **P4. Golden images.** Both halves landed 2026-12-06. *CLI/library:*
      `TETOPATH_CLI=1 scripts/build-tetopath.sh` also installs
      `development/tetopath/install/bin/tetopath`, and the opt-in test
      `tetopath_cli_and_library_render_the_same_film` renders
      `vendor/tetopath/tests/fixtures/mandelbulb.mrx` through the CLI's
      `bench --cpu` and through the library's CPU backend, then compares the
      FNV-1a film hash byte for byte. *Cycles/tetopath:* the ignored test
      `cycles_and_tetopath_agree_on_framing_and_exposure` (in
      `crates/operandi-app/src/render/engine_parity_tests.rs`) renders one
      red box lit by the studio sun and world through both engines at
      160×120 and 32 spp, then checks the translation report (empty), the
      exposure ratio (measured 0.954; allowed 0.7–1.4), the object centroid
      (measured offset 0.001 of the frame; allowed 0.02) and its silhouette
      size (measured width ×0.986, height ×1.0, area ×0.994; allowed ±10 %
      width/height and ±20 % area). The object mask comes from the material's
      red chroma, so it does not depend on the engines' shading models
      matching; noise and sampling stay outside the tolerance on purpose.
      Run: `cargo test -p operandi-app --features cycles,tetopath
      cycles_and_tetopath_agree_on_framing_and_exposure -- --ignored`. The
      helper test `the_parity_metrics_see_a_shift_and_a_gain` runs in the
      normal suite, so a broken metric cannot hide behind `#[ignore]`.
      *Done 2026-12-06.*

## Decisions still open

1. **AOV delivery shape** — decided 2026-12-05: a callback
   (`OtCallbacks.on_aov`, ABI v4), not a snapshot, so the host copies each
   plane during the result callback like the film.
2. **Denoise stage**: tetopath display post or Operandi post.
3. **Light linking names** — decided 2026-12-05: packet object names
   (`meshN`/`sdfN`), because tetopath matches include/exclude against an
   object's name and its single `collection`; a group name per receiver
   would clash when an item is in several groups.
4. **Camera/light/kernel extras**: one shared struct per area (risk of false
   parity) or a tetopath-only subtree. The W1/W6 kernel rows went on the
   shared Render item, marked tetopath-only.
5. **Post/display ownership**: one owner per output, or Preview and final
   render diverge on purpose.
6. **Diffuse model**: add a roughness channel in tetopath, or keep the report.

## Suggested next three

1. **S1, then Apollonian**: the fold/offset/rotate warp stack, then the
   Apollonian family after a renderer smoke gate. Both are upstream renderer
   work.
2. **P3 release dry run**: build a signed, notarized release on the
   maintainer's Mac (this machine has no Developer ID identity) to confirm the
   tetopath dylib and kernels travel and load from the bundle.
3. **W3 / the decisions still open** (above) when tetopath's side is ready:
   the diffuse roughness channel and denoise/post ownership.

Phase F (F1–F9) is landed; its record stays above for context. D1–D3 (the M2
exit) landed 2026-12-04; W1, W2, W4, W5 and W6 landed the same day (film
scale, the adaptive gate, the camera lens shape, the light extras and the
rest of the kernel knobs). Q1 (AOV delivery, ABI v4), Q2 (Render Outputs),
Q3/Q3b (denoise), Q4/Q5 (light groups and linking) and W7 (dither) landed
2026-12-05. P2 (performance/memory), P3 (engine fallback, docs, feature
matrix, packaging) and P4 (golden images: CLI/library film hash and the
Cycles/tetopath framing and exposure check) landed 2026-12-06. The P0 and W
rows stay for context.

Not in this list: the parked Fireplay/volume idea
([volume-and-flame-emitter.md](volume-and-flame-emitter.md),
[fireplay-operandi-tetopath-workflow.md](fireplay-operandi-tetopath-workflow.md)).
