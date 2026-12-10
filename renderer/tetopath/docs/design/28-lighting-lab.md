# Lighting lab

Status: landed 2026-10-28 (analytic lights, environment, linking, rigs,
viewport gizmos).

The lighting lab is a direct-manipulation workspace over the document, not a
separate renderer state. Every control writes a normal scene channel through
the lighting catalog, so the standing live pass sees the change and restarts
the supervisor without a bake, an import, or a manual refresh.

Implementation:

- `include/tetopath/lighting.h`, `src/core/lighting.cpp` — portable lighting
  model, knob catalog, presets, rigs, link helpers, role ratios, diagnostics,
  lighting-only history.
- `src/app/shell.mm` — Light Explorer and properties panel, environment,
  shadows, rig library, linking, debug controls, viewport markers/drag, and
  the menu commands.
- `src/core/render.cpp`, `src/gpu/kernels.metal`, `src/gpu/device.mm` — the
  CPU and Metal transport already consume the same plan lights, environment,
  and blockers.

## 1. Document model

Lights, the environment, groups, and blockers are ordinary document items:

| Item | Role |
|---|---|
| `PointLight`, `SpotLight`, `DirectionalLight`, `AreaLight` | analytic transport lights |
| `EmissiveObject` | analytic rectangular emitter (a helper, not arbitrary mesh emission) |
| `SunLight` | directional sun/sky contributor |
| `SkyLight` | environment/HDRI term (one per scene) |
| `LightGroup` | named intensity/enabled multiplier for member lights |
| `LightBlocker` | shadow-only flag/negative-fill card |

`is_lighting_item` is the boundary: presets, rigs, and lighting history replace
exactly this set and never touch geometry, materials, the render camera, or
non-lighting links.

The panel never owns a copy of a light. It reads through `LightForm` /
`EnvironmentForm` and writes through the same forms, so linked channels,
catalog clamping, and per-light lock behave the same from the panel, the
viewport, a preset, or a menu command.

### Per-light channels

The catalog in `src/core/lighting.cpp` supplies the same definition to the UI
and the tests:

- Transform: `position`, `direction`, `parent`
- Emission: `color`, `temperature` (Kelvin), `intensity`, `exposure`
- Shape: `radius`, `sizeX`, `sizeY`, `coneAngle`, `penumbra`, `range`,
  `twoSided`
- Shadows: `shadows`, `shadowSamples`, `shadowSoftness`, `shadowBias`
- Contribution: `diffuse`, `specular`, `visible`, `bounceCard`
- Linking: `role`, `group`, `include`, `exclude`
- Workspace: `enabled`, `solo`, `locked`

A knob that does not apply to a light type is skipped during multi-edit rather
than silently turning into a channel the transport ignores.

### Locking

`LightForm::write` refuses every channel except `locked` while the item's
`locked` channel is true. The workspace toggle `Lock Lighting` is host state
(`AppState::lighting_frozen`): it freezes panel controls and viewport drags
without spending a history step or changing any light channel.

## 2. Light Explorer

The explorer lists the environment, every analytic light, groups, and blockers.
Rows carry:

- a type badge and role color;
- the item name;
- role text;
- enable/visibility, solo, and lock toggles.

Search matches name, type, role, and group. A click replaces the selection;
Command- or Shift-click toggles it. The selected set drives the property,
shadow, and linking sections. Multi-selection only exposes a knob when every
selected light accepts it.

## 3. Workspace controls

Header actions:

- **Add** — point, spot, directional, area, softbox (area named), emissive,
  sun, blocker, or group.
- **Undo / Redo** — lighting-only snapshots (`LightingHistory`). Camera,
  geometry, and material edits are never rewound.
- **Before / After** — submits a muted clone to the supervisor while the
  document stays untouched. Toggling off returns to the live document.
- **Compare A / B** — after a preset, toggles the captured pre-preset and
  post-preset lighting subsets. It is enabled only while both snapshots exist.
- **Solo Selected / Clear Solo** — sets `solo` on the selection or clears all
  solo flags.
- **All On / All Off** — writes `enabled` on every analytic light.
- **Reset** — restores catalog defaults on every lighting item and the
  environment.
- **Lock Lighting** — freezes the workspace.

Continuous slider drags are live immediately, but their history snapshot is
deferred by ~0.35 s so one gesture is one undo step. The timer records the
pending snapshot even when live rendering is paused.

## 4. Selected light properties

Sections follow the catalog: Transform, Emission, Shape, Contribution. Every
control shows the first selected light's value; a write is broadcast to the
selection. Numeric fields accept typed values; sliders are continuous. Color
wells convert between sRGB UI values and the linear `color` channel.

Groups expose enabled and intensity. Blockers expose center, normal, width,
height, and opacity. The environment row explains that the sky term is edited
in section 3 rather than treated as an analytic light.

## 5. Environment

The environment section edits the `SkyLight` item:

- procedural sky color, ground, horizon, and intensity;
- HDRI path, rotation, tint, and procedural-sky flag;
- background visibility, intensity, and color (independent of illumination);
- sun size metadata;
- an Add Sun action for a directional key with full-visibility shadows.

`Load…` opens a `.hdr` panel and writes the `environment` channel through
`EnvironmentForm::set_hdri`; `Clear` restores the procedural path. The scene's
base directory resolves relative paths, so a document can carry a local HDRI
without embedding it.

## 6. Shadows

Per-light controls: enable, ray-traced samples, softness, and bias. The
Soft/Hard actions target the selection, or every light when nothing is
selected.

This renderer is a progressive path tracer, not a shadow-map rasterizer. There
is no shadow-map resolution, contact-shadow pass, or cached light-leak buffer;
the panel says so instead of exposing inert controls. Shadow samples and
softness are real transport inputs.

## 7. Rigs and presets

Twelve editable presets ship in `light_presets()`: three-point studio,
cinematic, product, soft portrait, golden hour, overcast, night, interior
architectural, neon, rim-lit, high key, and low key. Applying one replaces only
the lighting subset and captures A/B snapshots for comparison.

Fill/rim ratio fields scale Fill and Rim lights against the strongest enabled
Key, with exposure folded in. If no light is labeled Key, the brightest enabled
light is the reference; the reference light is not rewritten. Locked lights
are skipped.

Rigs capture the current lighting subset as a `tetopath-light-rig` JSON
document. The library stores one file per rig under:

```
~/Library/Application Support/tetopath/rigs/*.json
```

Save, apply, rename, duplicate, delete, import, and export are implemented
against that library. Applying a rig remaps internal ids, preserves item names,
and never touches geometry or the camera.

## 8. Linking and groups

Selected lights expose role, group, include, and exclude. Include/exclude are
comma lists of object or collection names; `light_link_matches` is the same
predicate the CPU transport uses. For a single selection the panel adds
quick-select checkboxes for the scene's object/collection names.

`LightGroup` items scale member lights (channel `group` equals the group name)
by intensity and enabled. Blocker cards provide visibility-based negative fill;
there is no subtractive radiometric light.

## 9. Viewport gizmos

Light markers are drawn at the projected position (directional lights and the
sun anchor at the viewport pivot):

- plain drag — move position;
- Command-drag — aim direction;
- Shift-drag — rotate/yaw direction;
- Control-drag — scale source radius or area size.

Dragging writes the document channel and uses the same deferred history as a
slider. A marker click selects the light. Markers follow the navigation camera,
so they stay correct in perspective, orthographic, orbit, and standard views.
Navigation modifier drags keep priority over markers.

Overlays, persisted in `NSUserDefaults`:

- light positions and type badges;
- direction/aim arrows;
- spot cones and area rectangles;
- influence ranges;
- analytic shadow-coverage hints;
- overexposure mask and percentage from the displayed bytes;
- an unlit-scene banner when no analytic light is enabled;
- excluded-name banner for the selected light.

Direct/indirect and normal debug views remain the AOV/pass surface, not a
lighting overlay: per-light indirect attribution is not available from the path
tracer.

## 10. Menu and shortcuts

The Lighting menu mirrors the panel:

| Command | Shortcut |
|---|---|
| Show Lighting Lab | ⌘⌥L |
| Before / After | ⌥B |
| Solo Selected Lights | ⌥S |
| Lock Lighting | ⌥L |

Add Light and Apply Preset are submenus. The viewport hint adds the marker
gestures when the scene has lights.

## 11. Honesty limits

These are shown as unsupported rather than faked:

- Shadow-map resolution/quality and contact shadows do not exist in a
  path-traced transport.
- Per-light indirect attribution does not exist; global illumination is
  path-traced as a whole.
- Negative radiometric fill does not exist; blockers only attenuate visibility.
- Metal light linking and blockers are CPU-only today. Auto falls back to the
  CPU rather than rendering a different image.
- Metal has a 16-analytic-light ceiling. Larger scenes fail loudly on Metal and
  render on the CPU.
- `sunSize` is display metadata; the sun is a light item with direction and
  intensity.

## 12. Gates

`tests/lighting_smoke.cpp` covers the catalog, create/duplicate/delete, plan
hand-off, solo/enabled, environment, forms, presets, rigs, lighting history,
blockers, linking transport, per-light lock, group reuse, link-list toggling,
and role ratios. The app panel and viewport gizmos are manual gates in the
normal `build.sh` app target.

## Open questions

- Should the explorer expose per-light collection membership or a hierarchy?
- Should area-light roll (`up`) become a first-class catalog channel and a
  viewport rotate handle?
- Should the lighting history also record camera-side light rigs?
