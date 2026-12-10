# `render/`: rendering, preview, cameras, lights and environments (app)

The app's render side: Render Viewport (tetopath stills), the progressive
Preview window (F8), the Live Render strip, the Render Passes panel, render
outputs and EXR saves, Image Processing (Bloom, Glare), bake dialogs,
camera and light items in the view and Properties, environments and HDRIs,
backdrops and Constrain to Background.

Core data: [`render/`](../../../operandi-core/src/render/README.md). The
scene packet: `crates/operandi-render`. The renderer:
`crates/operandi-tetopath`.

## Start here

- `render_ui.rs`: Render > Render Viewport.
- `preview.rs`, `preview_ui.rs`: the Preview window.
- `live_strip.rs`: the Live Render strip.
- `render_passes_ui.rs`, `pass_group_tree_ui.rs`, `render_item_ui.rs`,
  `post_effects_ui.rs`, `exr_multilayer.rs`, `lpe_rows.rs`.
- `camera_light_ui.rs` (+ `camera_light_handles.rs`, `camera_props_ui.rs`,
  `light_tier2_ui.rs`, `light_tier3_ui.rs`): cameras and lights.
- `environment_ui.rs`, `environment_preset_ui.rs`, `backdrop_ui.rs`,
  `background_ui.rs`.
- `bake_dialogs.rs`: Atlas Unwrap, Bake Curvature, Bake Thickness, Pad
  Texture.

## Testing

`*_tests.rs` here. Some write pictures to compare by eye
(`picture_capture_tests.rs`, `usd_render_tests.rs`,
`viewport_transparency_capture_tests.rs`); read their headers for how
to run them. Renderer tests need the `tetopath` feature, which the Mac
merge check and the nightly build turn on.

## Gotchas

- tetopath is the source of truth for how a render looks (RENDERING.md).
