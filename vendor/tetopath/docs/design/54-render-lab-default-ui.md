# 54 - Render Lab default interface

**Status:** landed 2026-11-01.

## 1. Goal

The fork boots into one workspace, `Render Lab`, instead of the stock
multi-workspace Blender UI. The previous interface is archived as the
`Classic` app template and is opened from **Preferences > Interface**. The
normal menus stay in place, and the splash screen is disabled by default.

## 2. What landed

| Piece | Change |
|---|---|
| Factory startup | `release/datafiles/startup.blend` contains only `Render Lab`, active on load, with `TETO_PATHTRACER_CPP` selected |
| Archived UI | `scripts/startup/bl_app_templates_system/Classic/startup.blend` holds the previous multi-workspace layout |
| Preferences | `USERPREF_PT_interface_display` shows the current interface mode and switches templates with `wm.read_homefile` |
| File > New | The `Classic` template is filtered out of the app-template list so the archive stays in Preferences |
| Render controls | `teto_pathtracer` treats both `Render Lab` and the LayerDev `Render` workspace as render workspaces |
| Render room | Live render on the left, a locked camera view on the right, and the shader node workstation spanning the column below both panes |
| Camera follow | Navigating the camera view moves the scene camera; the live session sees the depsgraph edit and publishes a new rendered frame |
| Live quality | The render toolbar's Live Quality popover drives Draft/Extended, low/high samples, and convergence; Final Render stops the preview and renders at full quality |
| Render display | Live and Final Render jobs publish into the room's `Render Result` pane; Blender's temporary `Blender Render` window is suppressed for the duration of the render operator, and the user's Render Display preference is restored afterwards |
| Startup defaults | `USER_SPLASH_DISABLE` is set in the factory user preferences |
| Engine default | `BLO_update_defaults_startup_blend` keeps the native Teto engine for the empty/default app template instead of resetting it to EEVEE |
| Generator | `tools/fork/generate_render_lab_startup.py` prunes a startup file to the single `Render Lab` workspace |

### 2.1 Render room

The construction in `tools/fork/ui_layout.py` splits the full-width viewport
into a bottom node workstation first, then splits the remaining top row into
the live render on the left and the camera view on the right:

```text
+-------------------+---------------------------+
| Render Result     | camera view               |
+-------------------+                           |
| Tetopath toolbar  |                           |
+-------------------+---------------------------+
| shader node workstation                       |
+-----------------------------------------------+
| outliner / properties rail                    |
+-----------------------------------------------+
```

The camera view is a `VIEW_3D` with `view_perspective = "CAMERA"`, material
shading, and `lock_camera` enabled. Navigation in that pane therefore moves the
scene camera instead of leaving camera view. The live session already watches
`depsgraph_update_post`, so the camera edit cancels/restarts refinement and the
left image follows the right pane. The node editor spans the main column below
both panes and keeps `ShaderNodeTree`/`OBJECT`.

The room's image pane is the only render display. Blender's default Render
Display preference is **New Window**, which would open a "Blender Render"
window on each render job started by the live session and re-activate it on
every refinement step. `live_render._start_render_job()` therefore sets
`preferences.view.render_display_type = "NONE"` for the duration of the render
operator call (the temporary window is created synchronously inside its invoke)
and restores the previous value in a `finally` block. Final Render from the room
does the same, while renders started from other workspaces keep the stock
preference.

Live refinement follows edits without flashing. Camera navigation, transforms
and slider drags are modal operators that emit one depsgraph update per mouse
move; restarting the session inside such a drag would cancel and restart the
preview for every step. `live_render` therefore holds restarts while a modal
operator is active and until the scene has been quiet for a short settle window
(`_EDIT_SETTLE_SECONDS`), then restarts once from the low sample milestone.
Updates that the session's own start-up produces (job creation, Render Result
binding) fall inside `_SELF_EDIT_GRACE_SECONDS` and do not postpone the first
frame of a restarted session.

## 3. Switching

- **Render Lab** is the default startup and the empty `app_template` mode.
- **Classic** is an app template. `wm.read_homefile(app_template="Classic")`
  loads the archived workspaces; `wm.read_homefile(app_template="")` returns
  to Render Lab.
- The LayerDev template is unchanged and remains available from the command
  line for the checks that drive its two-workspace layout.

## 4. Limits

- Opening an existing `.blend` with its own UI can still load that file's
  workspaces. The single-tab rule applies to the factory/default startup.
- The archive stores UI layout, not user preferences, themes, or add-ons.

## 5. Gates

| Gate | Proves |
|---|---|
| `tools/fork/check_render_lab_default.py` | one workspace, active, live render left of a locked camera view, nodes below both, native engine |
| `wm.read_homefile(app_template="Classic")` | archive loads; empty template returns to Render Lab |
| `tools/fork/check_teto_cpp_live.py` | live rendering still works in the default startup, with no temporary render window and the Render Display preference restored |
| `tools/fork/check_teto_cpp_live_camera.py` | a camera edit produces a new rendered frame |
| `tools/fork/check_teto_cpp_live_edit.py` | a camera drag starts no render job until it ends, then restarts exactly once |
| `tools/fork/check_teto_cpp_live_quality.py` | low/high samples, Draft/Extended, and the convergence gate |
| `tools/fork/check_teto_render_tab.py` | the Render workspace drives its controls and keeps the render/camera/node layout |
