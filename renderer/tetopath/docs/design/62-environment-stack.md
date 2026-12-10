# 62 — Stacked environment layers and per-aspect override

**Status:** S1/S2 landed 2026-11-04 (document model, per-aspect engine path,
Metal binding, LXO round-trip); S3 landed 2026-11-04 (shader-tree rows,
control popover, control-socket status). S4 remains deferred. Default
single-layer scenes stay byte-identical.

**Q:** The reference Shader Tree can hold more than one environment item. Each
environment exposes `Visible to Camera`, `Visible to Indirect`, `Visible to
Reflections`, and `Visible to Refractions`, so one environment can be the
backplate while another lights the scene. Can teto stack environments with
per-aspect override instead of the current single `SkyLight`?

**Sources:** the Host/Spectral environment reference screenshot supplied
2026-11-04 (behavior only; no vendor assets copied); design/28 §1 and §5
(lighting document model, `SkyLight`, background controls); design/36 §4.1 and
§5.3 (environment photons and gather suppression); design/56 Part A (tree order
is structure); design/59 §4 (light/shading invalidation domains); design/61
(shader-tree rows and shared popovers); current code anchors
`src/tetopath/include/tetopath/plan.h` (`PlanEnvironment`, `EnginePlan`),
`src/tetopath/src/core/render.cpp` (`SkyLight` walk, `environment_radiance`,
the camera path, `build_caustic_map`), `src/tetopath/src/gpu/kernels.metal`
(`environment_color`, `trace_caustic_photons`), `src/tetopath/src/gpu/device.mm`
(`Frame` environment upload), and `src/render/scene_bridge.cpp` (the app
currently emits one fixed `SkyLight`).

---

## 1. Current behavior and the gap

teto has exactly one environment term:

- The app scene owns a `Sun`; `src/render/scene_bridge.cpp` adds one fixed
  `SkyLight` (`skyColor`, `groundColor`, `intensity`) on every bridge build.
- The engine's `PlanEnvironment` carries one source: procedural sky, HDRI, or
  horizon/ground colors, plus intensity/tint/rotation. `environment_radiance`
  is the only environment lookup, and `kernels.metal` mirrors it in
  `environment_color`.
- The single environment already has `backgroundVisible`,
  `backgroundIntensity`, and `backgroundColor`, which hide or replace the
  camera-visible background without changing indirect light. That is a
  one-layer approximation of the requested behavior.
- `environment_has_radiance(plan)` is one global predicate. It gates
  environment NEE, the MIS gather, and environment photon emission together.

The gap is not an HDRI loader or a color control. It is **selection by ray
class**: a camera ray, an indirect bounce, a reflection, and a refraction can
need different environment radiance. Today all four read the same source.

### 1.1 What the current transport can already distinguish

This matters because the first slice should use state the path already carries:

- At a path miss, `b == 0` is the camera/background ray. Every later miss has
  `prev_specular` (last scatter was delta) and `prev_use_mis` (last scatter was
  the cosine-sampled diffuse lobe).
- Environment NEE runs only where `use_mis` is true, i.e. the Lambert receiver
  set. It samples a uniform sphere and calls `environment(wi, false)`.
- The caustic photon map emits environment photons from the same single record
  and uses one `map.has_environment` flag.
- Glass already distinguishes its Fresnel reflect and Snell refract branches
  inside the transmissive `Specular` path (`same_boundary` exit and the
  exterior lobe). Those branches are delta events and are the natural
  `reflection` / `refraction` prefix.
- Metal/chrome, coat, sheen, and rough Oren-Nayar bounces currently use the
  legacy non-delta gather. They have no validated BSDF density and therefore no
  environment NEE. In v1 they are **reflective lobes** for aspect selection but
  still use the existing gather estimator.

So `camera` and `indirect` are one transport slice. `reflection` and
`refraction` need a ray-class tag set at the scatter site; they do not need a
second scene walk.

## 2. Decision

Model environments as an **ordered stack of layers**, evaluated top-to-bottom
per **aspect**:

| Aspect | Bit | Used by |
|---|---|---|
| `camera` | `1 << 0` | primary camera ray, background/backplate |
| `indirect` | `1 << 1` | diffuse/glossy indirect misses and environment NEE |
| `reflection` | `1 << 2` | miss after a reflective lobe (metal/specular/glass Fresnel reflect) |
| `refraction` | `1 << 3` | miss after a transmission/refraction lobe (glass Snell) |

For each aspect independently, **the first enabled layer from the top that
claims that aspect wins**. The remaining aspects fall through to lower layers.
This is a replacement, not an addition: a claimed aspect never blends with the
layer below.

Two layers can therefore split the job:

```text
Environment A   camera                                  ← background only
Environment B   indirect + reflection + refraction      ← lighting only
```

The camera sees A; the lighting uses B. Reverse the rows and the result
changes. That order-is-structure rule matches the reference tree.

A layer that claims an aspect always masks the layers below for that aspect,
even when its source is black. A disabled layer is skipped entirely and masks
nothing. An aspect no layer claims is **black**, not a fall-through to the
bottom of the stack.

There is no opacity, blend mode, or additive accumulation in v1. Blending
environments without a defined energy policy would be a different feature.

## 3. Document model

Add an ordered environment stack to the app document, not to
`PathTraceSettings` (which is render configuration, not scene content):

```cpp
enum class EnvironmentAspect : unsigned {
  kCamera = 1u << 0,
  kIndirect = 1u << 1,
  kReflection = 1u << 2,
  kRefraction = 1u << 3,
};

struct EnvironmentLayer {
  std::string name = "Environment";
  bool enabled = true;
  unsigned aspects = 0xFu;  // all four by default

  // Source fields mirror the current SkyLight contract.
  Vec3 sky_color{0.18f, 0.28f, 0.45f};
  Vec3 ground_color{0.025f, 0.025f, 0.03f};
  Vec3 horizon_color;       // optional; used only when has_horizon is true
  bool has_horizon = false;
  float intensity = 0.7f;
  Vec3 tint{1.0f, 1.0f, 1.0f};
  float rotation_deg = 0.0f;
  std::string hdri_path;    // empty = procedural/constant sky
  bool procedural_sky = false;

  // Camera-aspect background override, matching the current single-env fields.
  bool background_visible = true;
  float background_intensity = 1.0f;
  Vec3 background_color{0.0f, 0.0f, 0.0f};

  // Metadata in this slice: stored and displayed, no LPE AOV consumer yet.
  std::string lpe_label;
};
```

The scene owns `std::vector<EnvironmentLayer> environments` in top-to-bottom
order. The default document contains **one** layer whose values match the
current bridge's fixed `SkyLight`; a pre-stack file loads that same default.
The bridge emits one ordered `SkyLight` per layer (with an aspect channel) or
builds the plan set directly; either way there is one translation path from the
document, not a second environment store.

### 3.1 Ownership and serialization

`core::Scene` is the app document. It currently owns `Camera`, `Sun`, and
instances; adding `environments` there is the smallest owner change and keeps
the stack saveable with the rest of the document. The tetopath engine scene is
item-based and can already hold several `SkyLight` items; its plan walk today
last-wins them. The bridge is the single place that turns the app stack into
those items.

If the bridge instead grows a direct app-scene-to-plan projection, the engine
scene stays the CLI/import surface and the app keeps its typed model. The
invariant is the same: **order and aspect bits live in one document field, and
the plan builder is the only interpreter of precedence.**

### 3.2 Hash domain

The stack folds into the `lights` content-hash domain (design/59 §4.2),
including:

- layer order,
- `enabled`,
- `aspects`,
- `sky_color`, `ground_color`, `horizon_color`, `has_horizon`,
- `intensity`, `tint`, `rotation_deg`, `hdri_path`, `procedural_sky`,
- `background_visible`, `background_intensity`, `background_color`.

`name` and `lpe_label` are document metadata and must **not** invalidate the
render. A reorder or an aspect toggle is a light-domain edit: it does not move
geometry, shading, or camera state. A camera move leaves the stack hash
untouched.

`Environment Use` in the reference is derived, not stored: `Lighting` when the
camera bit is off and a lighting bit is on, `Visible` when only the camera bit
is on, `Both` when camera and at least one lighting bit are on, `Inactive` when
no bit is on. The four bits remain the single source of truth.

The `Intensity` label uses teto's existing scene-unit multiplier. It must not
claim `W/sr/m²` until a physical-unit contract exists.

## 4. Plan model

Flatten the stack at plan-build time. The sample path never walks an ordered
host list:

```cpp
struct PlanEnvironment {
  bool selected = false;   // a layer claimed this aspect
  bool emits = false;      // the selected layer has non-zero radiance

  // Source resolved from the layer. sky/ground/intensity move here because
  // the current EnginePlan copies are only correct for one environment.
  bool advanced = false;
  bool hdri = false;
  std::string hdri_path;
  int image = -1;
  double rotation_deg = 0.0;
  Vec3 tint{1, 1, 1};
  bool background_visible = true;
  double background_intensity = 1.0;
  Vec3 background_color{0, 0, 0};
  bool procedural = false;
  bool has_horizon = false;
  Vec3 horizon{0, 0, 0};
  Vec3 sky{0, 0, 0};
  Vec3 ground{0, 0, 0};
  double intensity = 1.0;
  double sun_size_deg = 0.5;   // reserved display metadata
};

struct PlanEnvironmentSet {
  PlanEnvironment aspect[4];   // indexed by EnvironmentAspect
  unsigned selected_mask = 0;
  unsigned emit_mask = 0;
};
```

`selected` and `emits` are deliberately separate. A black layer that claims
`indirect` still masks the lower layers; it simply contributes no NEE and no
photons. The current `environment_has_radiance()` conflates the two, which is
correct for one layer but wrong for a stack.

The plan builder resolves the stack once:

```text
for layer in top_to_bottom:
  if !layer.enabled: continue
  for aspect in layer.aspects:
    if aspect slot is not selected:
      slot = layer
      slot.selected = true
      slot.emits = layer_has_radiance(layer)
```

`layer_has_radiance` is the per-layer form of the existing predicate: an
advanced layer emits when its source can produce radiance; a basic layer emits
when `luminance(sky) * intensity > 0` or `luminance(ground) * intensity > 0`.

`EnginePlan::environment` stays as a compatibility mirror of the legacy
single environment for host stats and existing callers. The transport reads
`PlanEnvironmentSet`. For the default single-layer document every aspect record
is identical, so the mirror and every slot agree.

### 4.1 Promoting `sky` / `ground` / `intensity`

Today `environment_radiance` reads `d.environment` plus the global `d.sky`,
`d.ground`, and `d.sky_intensity`. That is only correct while one environment
owns the sky. Each `PlanEnvironment` therefore carries its own `sky`, `ground`,
and `intensity`.

Identity detail: the CPU and GPU currently fold intensity at different times.

- CPU evaluates `d.sky * d.sky_intensity * up + d.ground * d.sky_intensity *
  (1 - up)` at lookup time.
- `device.mm` folds intensity into `f.sky`/`f.ground` on the host for the basic
  path, and carries `f.sky.w` for the advanced path.

The plan record keeps raw colors plus intensity. Each backend keeps its existing
fold point so the default image and RNG stream do not move. The Metal packer
must reproduce the current non-advanced fold (`sky * intensity` into the
record's packed color) rather than introducing a per-lookup multiply.

## 5. Transport

### 5.1 Ray-class state

Add one small piece of path state:

```cpp
enum class EnvAspect : int { kCamera = 0, kIndirect = 1,
                             kReflection = 2, kRefraction = 3 };
EnvAspect next_aspect = EnvAspect::kCamera;
```

At every miss:

```cpp
const EnvAspect aspect = (b == 0) ? EnvAspect::kCamera : next_aspect;
const Vec3 sky = environment(aspect, r.d, b == 0);
```

At every scatter, set `next_aspect` for the continuation:

| Scatter branch | `next_aspect` |
|---|---|
| Cosine-sampled diffuse (`use_mis`) | `kIndirect` |
| Legacy diffuse/glossy non-delta (Oren-Nayar, coat, sheen) | `kIndirect` |
| Metal / non-transmissive Specular reflective lobe | `kReflection` |
| Transmissive Specular exterior, Fresnel reflect | `kReflection` |
| Transmissive Specular exterior, Snell refract | `kRefraction` |
| `same_boundary` interior exit, Fresnel reflect / TIR | `kReflection` |
| `same_boundary` interior exit, Snell refract | `kRefraction` |

The tag is set where the branch is chosen, not inferred later. That matters for
the Fresnel exits, where the code currently sets `prev_specular = true` for
both reflect and refract.

### 5.2 Call-site mapping

| Call site | Aspect |
|---|---|
| Camera miss (`b == 0`) | `camera` |
| Path miss after a non-delta diffuse/glossy bounce | `indirect` |
| Path miss after a reflective lobe | `reflection` |
| Path miss after a transmission lobe | `refraction` |
| Environment NEE at a diffuse vertex | `indirect` |
| Caustic-map environment emission | `indirect` (the lighting layer) |

Environment NEE is always `indirect`. It is direct lighting, not a
continuation of the previous lobe, so `next_aspect` must not leak into it.
Reflection/refraction misses do not run environment NEE in v1: metal/specular
use the legacy gather (`prev_use_mis == false`), and glass is delta
(`prev_specular == true`), so neither has a MIS-eligible NEE sample.

### 5.3 Per-aspect emission flags

Replace the single `env_emits` with the set:

```cpp
const bool indirect_emits = set.aspect[kIndirect].emits;
```

- `direct_mode` gather at a diffuse miss uses `indirect_emits` for the
  `mis_gather` test and the balance weight.
- Environment NEE runs only when `use_mis && indirect_emits`.
- The camera, reflection, and refraction misses still evaluate their selected
  record; a black record contributes zero but is not a fall-through.
- Environment photons use `indirect_emits` and the `indirect` record. If the
  `indirect` slot is selected but black, the map emits no environment photons
  even when the camera or reflection layer has radiance.

This preserves the current default exactly: one layer claiming all aspects has
`indirect_emits == environment_has_radiance(plan)`.

### 5.4 Background override

The camera aspect owns the background `backgroundVisible` /
`backgroundIntensity` / `backgroundColor` fields.

```text
camera aspect not selected                    -> black background
camera selected, backgroundVisible == false   -> background_color * background_intensity
camera selected, backgroundVisible == true    -> camera record radiance
```

No lower layer shows through a camera mask. Reflections and refractions never
apply the background override; they evaluate the selected record's radiance.

One deliberate contract note: today the background override is honored only
when `environment.advanced` is true. The stack makes it a first-class camera
control, so v1 honors it for a basic layer too. The default (`backgroundVisible
= true`) is unchanged, so the identity gate is unaffected; a pre-stack scene
that set the flag on a basic layer is changing a value the current code
silently ignored.

### 5.5 Caustic map and MIS

`build_caustic_map` takes the set and reads only the `indirect` slot for both
the emitter test and `environment_radiance`. `map.has_environment` becomes
`indirect.selected && indirect.emits`. The Metal photon kernel binds the same
four-record set and uses the same slot, so CPU/Metal cannot disagree about
which environment lights the map.

NEE and importance sampling keep the existing uniform-sphere distribution. The
selected `indirect` radiance is evaluated at the sampled direction; no new
importance distribution is introduced. HDRI importance sampling remains a
separate follow-up.

## 6. Binding cost

The current kernel has one inline `env0..env5` record in `Frame`, and
`device.mm` uploads it from `plan.environment` plus `plan.sky`/`ground`.
Four aspect records need a contract change (four-file rule: plan header, Metal
mirror, kernel, device binding).

**Recommended:** always bind an indexed `EnvRecord` buffer of four entries and
have the kernel select by aspect. The default plan writes four identical
records. `Frame` keeps `env0.x` for the light-table count; `env0.y/.z/.w` carry
the set's selected/emit masks and a stack flag, and the old `env1..env5` fields
retire. This is one code path, costs about four small records per frame, and
removes the risk of a default path and a stack path drifting.

**Fallback:** keep the inline `env1..env5` default path and add the buffer only
when the stack is active. This preserves the old kernel body but creates two
environment evaluation paths; it is not preferred.

Either way, the default plan must produce the same radiance, the same NEE
decisions, the same photon split, and the same RNG stream as today. The parity
gate pins that, not a hand-wavy "looks the same".

## 7. Staged delivery

**S1 — document + `camera` / `indirect`.** **Landed 2026-11-04.** Add
`EnvironmentLayer` and the plan set; flatten for camera/indirect; honor
background override; route NEE, MIS gather, and caustic photons through the
indirect slot. This is the first shippable slice and already delivers the
backplate-plus-lighting split.

**S2 — `reflection` / `refraction`.** **Landed 2026-11-04.** Add `next_aspect`
and set it at the scatter branches in §5.1; map metal/non-transmissive specular
to `reflection`, glass Fresnel reflect to `reflection`, glass Snell to
`refraction`. This uses the existing sampling; only the environment record read
at the miss changes. The gate adds a chrome/metal fixture and a glass fixture.

**S3 — shader-tree surface.** **Landed 2026-11-04.** Add environment rows and
the row-anchored control popover below. Add/remove/duplicate/reorder, aspect
toggles, source and background controls, derived `Environment Use`,
metadata-only `LPE Label`, plus LXO stack save/load and `status.environments`
on the control socket. This depends on design/61's row grammar but not on its
render row being finished; the popover helper is shared when that row lands.

**S4 — later.** HDRI importance sampling, per-layer opacity, physical units,
LPE AOV consumption, grouping/linking.

## 8. Shader-tree surface

Environment rows are the second peer group in the shader tree, beside the
`Render` row from design/61:

```text
Environments
  ▾ Environment A          camera                  [enabled]
  ▾ Environment B          lighting                [enabled]
  + Add Environment
```

- The row order is the override order: top wins. Up/down commands move a layer
  and mark a light-domain edit.
- Each row shows a compact aspect summary (`camera`, `lighting`, `both`, or
  `inactive`) and an enabled toggle.
- Selecting a row opens a shared control popover in the same style as the
  render row. Fields mirror the reference where teto has a backend:
  - `Intensity`
  - `Visible to Camera`
  - `Visible to Indirect`
  - `Visible to Reflections`
  - `Visible to Refractions`
  - `LPE Label` (metadata-only tooltip)
  - `Environment Use` (derived read-only summary)
  - source: procedural sky colors / horizon / HDRI path / rotation / tint
  - background: visible, intensity, color
- Add/remove/duplicate/reorder are document edits. Toggling an aspect or an
  enabled state touches only the lights domain, so the live path can use the
  existing light-only reuse when the backend supports it.
- No second environment store: the UI edits `core::Scene` environment layers
  and the bridge projects them to ordered `SkyLight` items (or a direct plan
  input, whichever keeps one translation path).

## 9. Identity and gates

**Default-off identity.** One enabled layer with all four aspects set must
produce the same image and RNG stream as the current single `SkyLight`. The
existing `sun` and `SkyLight` defaults map exactly onto that layer. The default
plan's four aspect records are identical.

**CPU oracle gate: `environment_stack_smoke`.** (Landed 2026-11-04; the
content-hash rows also run in `scene_smoke`, the derived `Environment Use`
labels in `environment_editor_smoke`, and the LXO stack round-trip in
`scene_io_smoke`.)

1. One layer/all aspects is bit-identical to the pre-stack render, including
   the RNG stream and the existing golden hash.
2. Two layers split camera vs indirect: background pixels use the top camera
   layer, indirect transport uses the lower lighting layer.
3. Reflection split: a chrome/metal fixture and a glass Fresnel reflection each
   read the `reflection` layer.
4. Refraction split: a glass fixture seen through its Snell path reads the
   `refraction` layer.
5. Aspect fall-through: a lower layer supplies an aspect the top layer does not
   claim.
6. Order reversal changes the result in the expected direction.
7. Disabled layer is skipped; enabled black layer masks the layer below.
8. An unclaimed aspect is black, not a fall-through to the bottom layer.
9. A per-layer background color/intensity is selected with the camera aspect;
   `backgroundVisible = false` hides the camera record.
10. The content hash changes on order, aspect bits, source, enabled state, and
    background values; `lpe_label` and a camera move do not change it.
11. NEE/MIS: with two layers, `direct_mode = 1` and `2` both use the indirect
    layer; the gather/NEE balance does not double-count or change in the
    single-layer default.
12. Caustic gate: a black indirect layer emits zero environment photons even
    when the camera or reflection layer has radiance; an emitting indirect
    layer is the one the photon map samples.

**Metal parity.** Extend `gpu_parity` with the same two-layer split for camera,
indirect, reflection, and refraction. The single-layer default stays in the
existing golden/parity rows unchanged, and the RNG stream is unchanged.

**Contract gate.** The four-file rule is exercised: plan header, Metal mirror,
kernel, device binding. A `static_assert`/ABI check pins the `EnvRecord` and
`Frame` layout.

**Regression gate.** The existing post/F6 suites stay green:
`atrous_smoke`, `post_smoke`, `denoise_smoke`, `denoise_pacing_smoke`,
`denoise_toggle_smoke`, `film_scale_smoke`, and `supervisor_smoke`.

**UI gate.** An MCP/control-socket capture with two environment rows, one
camera-only and one lighting-only, plus the selected environment popover. This
is a UI capture gate, not a golden image.

## 10. Non-goals and open questions

**Non-goals**

- No blend/opacity or additive environment stack. Per-aspect replacement only.
- No physical `W/sr/m²` claim or exposure-unit conversion.
- No LPE AOV consumer. `LPE Label` is stored metadata in this slice; the UI
  must say so.
- No `Visible to Shadows` or separate diffuse/glossy/shadow aspect bits beyond
  the four in the reference. Add them only with a measured need.
- No HDRI importance sampling or a second sampling distribution.
- No environment grouping, light linking, or per-object environment scope.
- No render-output tree (`Alpha Output`, `Final Color Output`); that is P6 in
  design/46.

**Open questions**

1. Does `Visible to Reflections` mean delta specular only, or every reflective
   lobe? This design maps metal and non-transmissive Specular to `reflection`
   and keeps rough diffuse/coat/sheen on `indirect`. That gives the expected
   chrome behavior without a new estimator. If the reference means delta-only,
   change the mapping in §5.1.
2. For a glossy NEE lobe, should environment NEE use `indirect` or
   `reflection`? Proposed: `indirect` for all direct-light sampling;
   `reflection` only at the path-miss lookup. Env NEE is still Lambert-only in
   v1.
3. Should an unclaimed `camera` aspect be black or transparent? Proposed black
   (mask semantics). Some renderers treat a missing camera environment as
   transparent; that needs a film alpha contract, not a fall-through.
4. Should `Visible to Camera` also control what a camera sees in a mirror? No:
   the mirror path reads `reflection`. Confirm this matches the reference's
   label semantics.
5. Should the stack live in the app document (proposed) or remain an
   engine-scene-only surface? The document is required for save/load and the
   shader tree; the bridge should not be the only owner.
6. Does a layer with no aspects deserve a hard warning, an `inactive` badge, or
   automatic removal? Proposed: keep it, badge it, and let it mask nothing.
7. Should `EnginePlan::environment` be retired once every host caller reads the
   set? Proposed: keep it as a compatibility mirror for the default/topmost
   environment until then.
8. Should the stack support per-layer opacity later, and if so, is opacity a
   blend of radiance or a stochastic layer choice? That needs an energy gate;
   do not add a slider before the rule exists.
