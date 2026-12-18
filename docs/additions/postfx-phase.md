# Post FX controls and denoise A/B — phase plan

**Status:** PFX-0 through PFX-6 implemented 2026-12-16; PFX-7 docs, checklist item 43 and the full Rust tier plus tetopath post smokes are green. GUI QA pass pending (no Metal toolchain to build the QA app on this machine).
**Scope:** make the Post FX / Image Processing controls editable again, expose
more of tetopath's existing post layers, add Warp RGB, and make denoiser
methods switchable for live Preview comparison.
**Branch/worktree:** the current dirty worktree already contains the post-FX,
Preview, fog, document and tetopath work. Every phase below builds on those
changes; none replaces, resets or reformats unrelated uncommitted work.

This is a working plan, not a parity claim. New behaviour is provisional until
the relevant guide page and tests land with it (UIC-300).

## 1. What is wrong or missing today

1. **Greyed-out post controls.** `post_sections` in
   `crates/operandi-app/src/render/post_effects_ui.rs` wraps every section in
   `gated_ui(unless(self.editor.session.live.is_none(), TOOL_ACTIVE), …)`.
   Any live tool session therefore greys the whole Image Processing tab and the
   Preview's Post FX palette. Separate per-layer gates also grey child rows when
   a layer is off (`Bloom is off`, `Lens Flare is off`, `Glare is off`, blur
   sigma 0, sharpen amount 0, fog density 0, white-balance mode). Some of those
   are correct dependency gates (UIC-117), but they are indistinguishable from
   the accidental outer gate unless the reason is clear.
2. **Denoise toggles are too narrow.** Preview Settings and the Post FX palette
   only expose `Denoise` and `MetalFX Denoise`; there is no explicit OIDN or
   à-trous choice. `Preview::Saved` stores `denoise` and `denoise_metalfx`, and
   `Request::settings` only produces `auto` or `metalfx`. The packet sends only
   `Denoise.method`, although tetopath already accepts `strength`, `quality`,
   `device` and `guides` too.
3. **Scene post plumbing is incomplete.** The Preview manually copies
   `scene.render.post` into `operandi_render::Settings`; `final_settings`
   carries the scene's render values but not the post stack (to be confirmed
   with a failing test). New post fields would otherwise have to be copied in
   several places and would silently miss a render path.
4. **Warp RGB does not exist.** The user pointed to the parameter vocabulary
   of a Sapphire `Distort RGB`-style effect (`amount`, relative/per-channel
   warp, blur, rotation, filter, wrap) in the supplied effects CSV. Operandi
   has no Warp RGB model, tetopath post layer, packet translation or UI.
5. **tetopath has post layers and knobs not exposed in Operandi.**
   `renderer/tetopath/include/tetopath/post.h` and `post.cpp` already parse:
   - `HotPixels` (`threshold`), `Clamp` (`max`);
   - `Curve` control-point lists (master/R/G/B/hue) in addition to the current
     exposure/contrast/saturation/RGB-gamma rows;
   - `Lut` (`file` path and `amount`, 1D/3D `.cube`);
   - `Bloom`/`Glare` spread pair, spectral intensity/shift, min brightness,
     scale-with-film-size and glare angle blur;
   - `Denoise` strength/quality/device/guides.
   The host `PostEffects` model currently carries fewer fields. Bloom/Glare
   `tint` rows exist host-side but are not sent to tetopath, and Bloom/Glare
   intensity maps into tetopath's capped `power`, so some saved rows are
   misleading or silently ignored.

## 2. Fixed conventions for every phase

- Start with the tetopath contract or the spec text, then model/packet/engine,
  then UI, then guide/tests in the same slice.
- Use the existing `post_sections` / `apply_post_edit` undo-folding path for all
  scene post edits. Preview denoise settings remain user-saved Preview settings,
  separate from scene post edits.
- Keep UIC-117 gating: an inapplicable row stays visible, greyed, with one
  update-live reason. Layer enable toggles and controls that apply must not be
  disabled just because a tool is live.
- New scene fields are optional, versioned and default to exact old behaviour.
  Bump the native document version when the first persisted field lands, and add
  a loader guard plus older-file tests. `Preview::Saved` changes must read old
  JSON with serde defaults.
- Every model field that reaches the UI must reach the packet and tetopath, or
  be removed/greyed with a named reason. No silent no-ops.
- Record uncertainty in `docs/SPECIFICATION_QUESTIONS.md` and keep moving with
  the conservative reading.
- Update `docs/guide/src/rendering/image-processing.md` and the Preview pages
  for every user-visible control. No phase is done without its guide change.
- Run focused tests while working; run the full tier before calling the work
  done. Do not commit or touch `main` without the maintainer's OK.

## 3. Phase map

| Phase | Goal | Depends on | Main acceptance gate |
|---|---|---|---|
| PFX-0 | Un-grey post controls; audit every gate reason | — | Post toggles work with no live tool and with a live tool session; off-layer children still grey with reasons; UI tests |
| PFX-1 | One scene-post → render `Settings` path and versioned persistence | PFX-0 | Preview and final-render settings carry the same post/denoise data; old files load; save/reopen preserves defaults |
| PFX-2 | Denoise A/B: Auto / OIDN / À-trous / MetalFX toggles and knobs | PFX-1 | Old saved JSON loads; toggles are mutually exclusive; each method and knob reaches the packet/status line |
| PFX-3 | Warp RGB layer end to end | PFX-1 | Identity at off/zero; channel warp, rotation, wrap and filter tests; packet/UI/undo/save round-trip; guide |
| PFX-4 | Curve control-point curves and hue curve | PFX-1 | Valid point lists round-trip through packet; invalid lists rejected; editor rows gated/tested |
| PFX-5 | LUT post layer (`.cube` path + amount) | PFX-1 | Off is identity; path/amount reach packet; missing/invalid table reported, never silent; UI picker/gating tests |
| PFX-6 | HotPixels, Clamp, Bloom/Glare completion, ignored-field sweep | PFX-1 | Every `PostEffects` field maps to a channel; no ignored tint/knob; packet identity unchanged at defaults |
| PFX-7 | Docs, GUI QA pass and full-tier verification | PFX-0..PFX-6 | Guide pages complete; QA checklist; workspace clippy/tests and tetopath gates green |

## 4. Phase details

### PFX-0 — Un-grey post controls and audit dependency gates

**Goal:** the user can edit post effects whenever the Render/Preview settings
are editable; only genuinely inapplicable rows are greyed.

**Changes**
- Reproduce the grey-out in a UI test with `editor.session.live = Some(…)` and
  confirm `post_sections` is the cause.
- Remove the outer `unless(idle, TOOL_ACTIVE)` gate from `post_sections` if a
  scene render-settings change is safe while a live tool is open; route it
  through the normal `SetRenderSettings` command and verify the live session
  and undo history. If a live tool really owns a conflicting preview scene,
  narrow the lock to the specific unsafe period (e.g. a live drag) and name the
  reason; do not leave the broad `session.live.is_none()` gate.
- Keep the existing layer/mode gates, make every reason specific and tested:
  Bloom/Glare/Lens Flare off, blur sigma 0, sharpen amount 0, manual/auto white
  balance, fog density 0. Layer checkboxes remain clickable so a user can turn
  an effect on from its defaults.
- Add UI tests for: toggling a layer on while a tool is live, editing an
  enabled row while a tool is live, greyed child rows retaining their values,
  undo/redo of a post edit, and no change when only drawing the tab.

**Exit gate:** with all layers off, every layer enable row is interactive; with
a live tool open, post rows are interactive unless a documented conflict exists;
off-layer rows are greyed with the expected reason; `post_effects_ui_tests`
passes. Record the decision in `PROGRESS.md`; touch guide only if the documented
gating behaviour changes.

### PFX-1 — One scene-post settings path and versioned persistence

**Goal:** eliminate copy drift between Preview, final stills, packet and saved
scenes before adding many fields.

**Changes**
- Add a test that compares Preview settings and `final_settings` for a scene
  with every post field non-default; confirm and fix the missing final-render
  post copy.
- Extract one shared mapping (in `operandi-render` or a core conversion helper)
  from `scene.render.post` and denoise fields to `operandi_render::Settings`;
  call it from `Request::settings` and `final_settings`. Keep Preview-only
  overrides (samples, threshold, camera, adaptive min) applied separately.
- Define/extend `PostEffects` sub-structs with `deny_unknown_fields`, defaults
  and validation caps that mirror tetopath's reader. Add the next native
  document version guard when fields are persisted; skip default-valued rows
  when serialising so plain scenes keep their old packet/version.
- Add serde, validation-boundary, save/reopen and old-document tests.

**Exit gate:** Preview and final settings agree for all post/denoise fields; a
default scene writes no new fields; old scenes load with defaults; validation
errors match tetopath's accepted ranges; packet output for old defaults is
byte-identical.

### PFX-2 — Denoise A/B toggles (à-trous and OIDN)

**Goal:** compare denoisers live in the Preview without rebuilding or editing
JSON, and expose the denoise knobs tetopath already supports.

**Changes**
- Add a shared `DenoiseMethod` model with `Auto`, `Oidn`, `Atrous`, `MetalFx`
  and tetopath's exact names; add `DenoiseSettings`/fields for `strength`
  (0..1), `quality` (`fast|balanced|high`), `device` (`auto|cpu|metal`) and
  `guides` (`auto|on|off`) with validation and serde defaults.
- **Preview Saved:** keep `denoise` as the master switch. Add a persisted method
  (serde default `Auto`) and optional knobs. Keep old `denoise_metalfx` JSON
  readable (migrate it to `MetalFx` on load or keep a compatibility field) so
  existing Preview settings do not silently lose the opt-in. Validate the new
  values in `Saved::valid` and test old/new JSON.
- **Scene render:** add denoise method/knobs to the Render item's denoise
  settings as optional versioned fields (defaults preserve old renders), and
  surface them where Final Color's Denoising row lives. The master switch stays
  the existing `denoise`/Final Color row; child rows grey out when it is off.
- **Packet:** send the Denoise item's `method` as today, plus non-default
  `strength`, `quality`, `device` and `guides` channels. Keep the named report
  note when Denoise is off but a method was requested. Test every method and
  knob combination against the expected packet JSON and clamps.
- **UI (`denoise_rows` in `preview_ui.rs`):** keep master `Denoise`; provide
  method toggles/choice for `Auto`, `OIDN`, `À-trous` and `MetalFX`. Checking an
  explicit method turns the master on and switches the single method; checking
  the active method again returns to `Auto` (or document another obvious
  one-hot behaviour). Add rows for strength/quality/device/guides with proper
  UIC-117 gating (e.g. OIDN-only quality/device/guides as applicable). Use the
  existing Preview restart path and keep the status bar text naming what ran,
  including OIDN-unavailable/à-trous fallback text.
- **Status/tests:** cover `auto`, `oidn`, `atrous`, `metalfx`, master-off
  suppression, fallback status and old saved settings. Add guide text for each
  toggle and what the status line means.

**Exit gate:** a saved Preview JSON from before this phase loads; toggling
À-trous then OIDN changes the next Preview render's `denoise_method` and status;
master off leaves the scene undenoised; each method/knob reaches tetopath's
`Denoise` item; invalid values are rejected or clamped; docs pages updated.

### PFX-3 — Warp RGB

**Goal:** add a Warp RGB post layer shaped by the user's supplied example
parameter vocabulary, implemented as our own tetopath kernel with explicit
provisional semantics.

**Contract first**
- Write a dated contract section in
  `renderer/tetopath/docs/design/05-kernel-post.md` describing the layer, its
  fixed slot, identity condition, parameter ranges and sampling rules.
- Provisional slot: after `Clamp` and before `Blur`, so downstream energy and
  grading layers see the warped image. Record this and the field derivation in
  `docs/SPECIFICATION_QUESTIONS.md`; it is a decision, not a Modo parity claim.
- Provisional model: an image-derived warp field from the smoothed luminance
  gradient of the current linear film (no second lens input exists in
  Operandi's single-film post stack), with parameters:
  `enabled`, `amount` (overall warp scale), `warp_red`, `warp_green`,
  `warp_blue` (per-channel displacement multipliers), `direction` (degrees),
  `blur`/smoothing, and a wrap choice (`Clamp`, `Repeat`, `Reflect`), plus
  bilinear sampling. Exact defaults/caps go in the contract and core constants;
  `enabled = false`, `amount = 0` and all channel weights zero are exact
  identities. Use the supplied CSV only as a nickname/parameter reference; do
  not copy vendor code, formulas or assets.

**Changes**
- Core: add `WarpRgb` to `PostEffects` with validation and default-off
  serialisation; bump native version/persistence guard; tests for ranges,
  serde defaults and save/reopen.
- tetopath: add fields to `PostSettings`, parse a `WarpRgb` item with strict
  range checks and duplicate detection, add workspace scratch sized in
  `reserve`/capacity accounting, and implement the CPU layer in `post.cpp` with
  exposed helpers for deterministic tests. No per-frame allocations.
- Packet/Preview/final: emit the layer when enabled/non-zero through the shared
  scene-post mapping; tests for exact packet channels and omission at identity.
- UI: add a `Warp RGB` section to `post_effects_ui.rs` with enable toggle and
  child rows gated with reason when off; reset defaults; same undo gesture.
  Add UI tests for toggle/edit/undo and save round-trip.
- tetopath tests: `post_smoke` identity at off/zero, single-channel separation,
  channel scales, rotation, smoothing, wrap edges, filter sampling,
  determinism, workspace reuse and invalid-value rejection. Document CPU-only
  delivery unless a GPU mirror is explicitly added; if a device path can bypass
  the CPU layer, add a named status/refusal test rather than a silent no-op.
- Guide: new Warp RGB section in `image-processing.md` with provisional wording.

**Exit gate:** all Warp RGB tests pass; turning it on in the UI changes the
next render and undo removes it; old scenes/packets are unchanged; guide and
spec-question entries exist.

### PFX-4 — Curve control points and hue curve

**Goal:** expose the remaining tetopath `Curve` authoring surface already
parsed by `post.cpp`.

**Changes**
- Add master/R/G/B/hue point lists to the core curve model with caps and strict
  validation (increasing `x`, finite values, point count cap) matching tetopath;
  absent/empty lists are identity and skipped in serialisation/packet.
- Format the list as tetopath's `"x,y x,y …"` channels; test parser/round-trip
  and malformed point rejection in core and packet.
- Add compact rows under Curve (text entry or point-list editor following UI
  conventions) for master, red, green, blue and hue; reset rows; gate when the
  parent curve is off or a field is empty using UIC-117 reasons. Check the
  gesture-undo path.
- Add guide text and tests for save/reopen, undo, invalid text feedback and
  packet translation.

**Exit gate:** point curves and hue shift round-trip from UI to packet to
tetopath; empty lists are exact identities; invalid input cannot reach a packet
build; docs updated.

### PFX-5 — LUT post layer

**Goal:** wire tetopath's existing `Lut` layer (`.cube` 1D/3D, `amount`) into
Operandi with honest failure reporting.

**Changes**
- Core: add `Lut` settings (`enabled`, `amount` 0..1, `file` path) with
  validation; path stored in the scene is not silently rewritten; empty path
  while enabled is an error or a visibly disabled row with reason (decide and
  test).
- Packet: emit a `Lut` item with `amount` and `file`; test channel names and
  identity omission. Verify missing/malformed files surface tetopath's build
  error in the Preview/final render status rather than disabling silently.
- UI: add LUT section with enable, amount and a path field/browse control using
  an existing file-path pattern, dependency-gated when off; add UI tests for
  path/amount/edit/undo/save.
- Guide: document supported `.cube` forms, path behaviour, amount and error
  reporting.

**Exit gate:** a valid 1D/3D cube renders with the requested amount; invalid or
missing files report a named error; off is exact identity; tests cover core,
packet, UI and status/docs.

### PFX-6 — Hot pixels, Clamp, Bloom/Glare completion and ignored-field sweep

**Goal:** close the remaining gap between saved/UI post fields and tetopath,
with no silently dropped options.

**Changes**
- Add `HotPixels { enabled, threshold }` and `Clamp { enabled, max }` model,
  packet and UI sections (tetopath already parses them); defaults off/identity;
  validation matches tetopath; save/reopen, undo and packet tests.
- Expose missing Bloom/Glare knobs already parsed by tetopath: spread
  start/end (keep old Radius UX or migrate it with compatibility), spectral
  intensity/shift, min brightness, scale-with-film-size and glare angle blur.
  Align the UI ranges with packet caps (notably `power` capped at 1) and gate
  dependent rows with reasons.
- Resolve host `tint` fields in Bloom/Glare: either add a tetopath tint channel
  with tests or remove the misleading rows from model/UI and record the answer
  in `SPECIFICATION_QUESTIONS.md`. Do not leave accepted values that are not
  sent.
- Add a field-to-channel audit test/checklist covering every `PostEffects`
  field: model range → packet channel → tetopath parser field and default.
- Update guide sections and tests for each new section.

**Exit gate:** HotPixels/Clamp and all exposed Bloom/Glare fields work through
UI, save and packet; default scenes still produce the prior packet/render;
no field in `PostEffects` is silently ignored.

### PFX-7 — Documentation, GUI QA and full verification

**Goal:** finish the branch as one coherent, honest feature set.

**Changes**
- Review `docs/guide/src/rendering/image-processing.md`,
  `preview-settings.md`, `preview.md` (and the Preview/Post FX toolbar text)
  for every new/renamed control and every greyed-row reason; include the
  provisional Warp RGB wording and denoise method comparison notes.
- Add short `docs/PROGRESS.md` entries per landed phase and record open
  questions/decisions in `docs/SPECIFICATION_QUESTIONS.md`; update the additions
  tracker if the plan remains active.
- Do one GUI check pass in the QA app under `development/` with its own
  `OPERANDI_DEV_DATA` (post palette, live tool open, denoise toggles, Warp RGB,
  LUT, curve points, HotPixels/Clamp, undo/redo/save/reopen), recording the
  result in the milestone checklist.
- Run the full tier per `AGENTS.md`:
  `cargo fmt --check`,
  `cargo clippy --locked --workspace --all-targets -- -D warnings`,
  workspace tests; plus tetopath's own post/smoke gates for every changed
  C++/GPU layer. Run focused performance/workspace-reuse checks for Warp RGB
  and new layers.

**Exit gate:** all guide pages and phase statuses are updated; every test above
passes; QA notes exist; no unrelated worktree changes were overwritten.

## 5. Test matrix

| Area | Required focused tests |
|---|---|
| Core model | serde defaults/unknown fields, range caps, identity checks, save/reopen, native version guard |
| Packet | exact item types/channels/omissions, all denoise methods/knobs, Warp RGB/Curve/LUT/HotPixels/Clamp fields |
| Preview/app | old `Saved` JSON migration, toggle one-hot behaviour, restart trigger, status text, UI gating/undo tests |
| Render settings | Preview and final `Settings` parity; scene render round-trip; no stale field maps |
| tetopath C++ | `post_smoke`: identity/off, per-layer math bounds, edge/wrap/filter cases, determinism, workspace accounting, invalid input errors |
| Rendering paths | final stills carry post/denoise; Preview GPU/CPU delivery is tested or named; default packet unchanged |
| Docs/QA | guide page updates per phase; QA checklist once at PFX-7; no parity wording without evidence |

## 6. Provisional decisions for maintainer review

1. **PFX-0:** remove the broad `session.live` gate; only narrow to a real
   mid-drag conflict if tests show one. Any remaining gate must name its reason.
2. **PFX-2:** denoise methods are one-hot toggles with `Auto` as neutral; the
   master `Denoise` switch is separate. Old `denoise_metalfx` settings must
   keep working. Scene denoise defaults to `auto` for old files.
3. **PFX-3:** Warp RGB's provisional field is the smoothed luminance gradient of
   the current linear film and its provisional slot is after `Clamp` before
   `Blur`. This is our own clean-room kernel, not vendor parity; confirm or
   amend the contract when the user reviews its preview.
4. **PFX-6:** Bloom/Glare `tint`: implement a tetopath channel if it fits the
   existing spectral/energy contract; otherwise remove the rows and explain the
   gap. Do not leave silently ignored saved fields.
5. **PFX-5:** LUT paths are stored as authored in the scene; missing/invalid
   `.cube` files produce a named render error/status rather than a silent
   identity.
6. **Later (not in this plan):** exposing additional Preview display transforms
   (Filmic/AgX/Linear/sRGB709) and viewport white-point pickers; leave them as
   follow-ups unless the maintainer pulls them in.
