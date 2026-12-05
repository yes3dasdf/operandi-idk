# Driving Operandi from an agent: MCP, and what "plugin development" means here

**Status:** Exploring, 2026-12-02.
**Related:** [tetopath-live-renderer.md](tetopath-live-renderer.md),
[tetopath-procedural-scenes.md](tetopath-procedural-scenes.md).

## Operandi already has the MCP side

`crates/operandi-mcp` serves Operandi over MCP stdio, three ways
([main.rs](../../crates/operandi-mcp/src/main.rs)):

- `operandi-mcp` — a headless session: the agent builds and edits a scene
  with no window, then saves/exports it.
- `operandi-mcp --attach [SOCK]` — forwards the same MCP surface to the
  **running app** (Window > MCP Bridge), so the agent drives the scene on
  screen. Default socket `$TMPDIR/operandi-mcp.sock`,
  `OPERANDI_MCP_SOCKET` overrides.
- `operandi-mcp --recipe FILE` — batch a JSON array of tool calls and print
  one result line per step.

The editing surface is `TOOLS` (29 tools: primitives, mesh ops, transforms)
plus `command_run` over the command registry's headless entries
(`bridge.rs`, `command_registry.rs`). Non-editing tools (read scene, help,
save/export) live in `protocol.rs` `NON_EDITING_TOOLS`.

## Wiring it to OpenCode (done 2026-12-02)

```sh
cargo build --locked -p operandi-mcp
opencode mcp add operandi --global -- <repo>/target/debug/operandi-mcp
opencode mcp list          # verify: "operandi  connected"
```

Headless mode is the default because it needs no window; switch the command
to `operandi-mcp --attach` (and enable Window > MCP Bridge in the app) when
the work needs the on-screen scene. OpenCode reloads MCP config live.

The tools then reach the agent as one server (37 tools): `scene_info`,
`mesh_get`, `item_get`, `select`, `tool_run`, `command_run`, `camera_set`,
`render_settings_get`, `python_run`, `scene_import`, `preset_save`, and the
rest. Verified end to end: create a camera (`command_run item.create type
camera`), set it as the render camera (`camera_set`), add a cube
(`tool_run prim.cube`), read the scene back (`scene_info`).

### Gotchas the calls make plain

- `tool_run` takes `params`, not `args` (`command_run` takes `args`).
- `select` needs `mode` ("item" | "vertex" | "edge" | "polygon").
- Primitives need an **active mesh**: with a camera active, `prim.cube`
  answers "Cameras, lights and locators have no geometry". Select the mesh
  in item mode first.
- `camera_set` without `item` applies to the active item, so make the camera
  active (or pass its id).

For the tetopath work the useful loop is: agent builds a camera/scene
fixture with MCP (`prim.cube`, `Transform`, camera commands), saves it with
`scene.saveAs`, and the operandi-tetopath tests or the M1 preview consume
it — no manual scene wrangling.

## What a "plugin" is in Operandi

There is no dynamic plugin loader; extensibility is the **command
registry** (`operandi-core/src/command_registry.rs`): a command gets a
registry entry (`.headless(about, args)` makes it MCP-reachable), an
implementation, and a handler registration in the app. Every entry point —
menus, buttons, shortcuts, `command_run`, the MCP bridge — resolves through
`command_names.rs`. So "developing a plugin" means: add the command(s), and
the MCP bridge picks them up automatically (`commands()` filters
`flags.headless`). The C ABI renderers (Cycles, now tetopath) are the
one place that stays outside the registry, behind their feature crates.

## Open question

Whether the MCP surface should also expose the tetopath engine switch
(`preview.engine`) once M1 lands, or stay render-agnostic until M4's
preferences exist. Lean: expose it when the Preview panel has it — one
truth, same operations.
