# Operandi CLI writeup

Survey of the command-line surfaces (2026-12-02). Research notes; see
`docs/COMMAND_REGISTRY.md`, `docs/COMMAND_NAMES.md` and `docs/MCP_BRIDGE.md`
for the authoritative detail.

## Three different "command lines"

| Surface | What it is |
|---|---|
| **CLI binaries** | `operandi-app` (GUI binary with headless sub-modes), `operandi-mcp` (headless sidecar), `operandi-preset-convert` (converter). There is **no** binary named `operandi`. |
| **In-app command console** | A single-line "Command" field in the Command History dock that runs Operandi's scripting language. Not a process CLI. |
| **Scripts / tools** | ~40 POSIX shell scripts in `scripts/`, plus Python/Swift tools with their own arguments. |

No third-party argument parser is used anywhere — no `clap`, `argh`,
`structopt` or `pico-args`. All parsing is manual (`std::env::args` /
`args_os` plus `match`).

## 1. True CLI binaries

Only three `main.rs` files exist. No `src/bin/` directories.

### `operandi-app` — headless sub-modes

Dispatched in `main.rs:3826-3854` on the first argument (from
`std::env::args_os().skip(1)`, lossy on purpose). Each mode exits:

- `--rerender-thumbnails <folder>` — needs `--features cycles`
- `--write-starter-meshes <folder> [<previews folder>]` — needs Cycles
- `--render-matcap …`:
  ```
  operandi-app --render-matcap <preset.oppreset | look name> <out.png>
      --hdri <file> [--size 512] [--samples 128] [--rotate <deg>]
      [--exposure <stops>] [--transparent]
  operandi-app --render-matcap --batch <folder> --hdri <file> [...]
  ```
  `--hdri` required; size 16–8192; samples > 0. No window opens.
  (`matcap_render.rs:1-25`, parser `:63-134`.)
- `--icon-studio …`:
  ```
  operandi-app --icon-studio template <studio.opscene>
  operandi-app --icon-studio sample <slug> <icon.opscene>
  operandi-app --icon-studio render <files...> --out <folder>
      [--studio <studio.opscene>] [--samples <n>] [--no-outline]
  ```
  (`icon_studio_cli.rs:1-31`, parser `:60-125`; driven by `scripts/render-icons.sh`.)

`qa::offscreen_requested()` is env-driven (`OPERANDI_QA_OFFSCREEN`), not an
argument. A normal GUI launch accepts scene paths as trailing arguments
(`open_documents.rs:63-72`; anything starting with `-` is skipped).

### `operandi-preset-convert`

The only explicit `[[bin]]` in the workspace.

```
operandi-preset-convert <folder> --out <file.oppreset>
    [--graph <graph.json>] [--material <name>] [--set <name>]
    [--licence <name>] [--url <url>] [--credit <text>]
    [--copy-maps] [--no-thumbnail] [--no-mtlx]
operandi-preset-convert pack-manifest <pack folder> --name <name>
    --version <version> --checked <YYYY-MM-DD>
operandi-preset-convert pack-sizes <file.oppreset>...
```

Manual parser at `src/main.rs:54-81`, subcommands at `:314-323`, `pack.rs:25-74`.
Exit codes: 0 success, 2 refused (Node Material needed), 1 error; nothing
written on failure.

### `operandi-mcp`

```
operandi-mcp                       # MCP over stdin/stdout (headless scene)
operandi-mcp --attach [SOCKET]     # forward stdio MCP to the running app
operandi-mcp --recipe FILE         # run a JSON recipe, one result line per step
```

JSON-RPC 2.0, methods `initialize`/`ping`/`tools/list`/`tools/call`
(`protocol.rs:18-29`). Sidecar socket is `$TMPDIR/operandi-mcp.sock` or
`OPERANDI_MCP_SOCKET` (`server.rs:23-31`). Tools in `bridge.rs:19-84`.
See `docs/MCP_BRIDGE.md:32-62`.

### Examples (not shipped binaries)

`cargo run --example …`: `render_scene`, `render_preset`, `opm_t1`
(`operandi-cycles/examples/`, `--features cycles`), `drag_cost`
(`operandi-core`), `spike` (`operandi-layout`).

### `tools/` utilities

- `tools/blender-export/export.py` — headless Blender add-on:
  `blender -b file.blend -P export.py -- out.json [--licence …] [--url …] [--credit …]`
- `tools/operandi-icons/generate.py` — deprecated generator, `argparse` with
  `--output`, `--svg-only`, `--only`
- `tools/guide_shots.py` — `[--no-build] [--only NAME] [--binary PATH]`
- `tools/document-icon/make-document-icon.swift` — `<app-icon.png> <out.png>`

## 2. In-app command console

Widget: `workspace.rs:1183-1223` `command_entry()`, a single-line "Command"
field at the bottom of the Command History dock (`command_history_ui.rs:173`).
Enter runs it; Up/Down recall history. Guide: `docs/guide/src/interface/window.md:60-61`.

Dispatch chain:

1. `Operandi::execute` → `CommandHistory::execute_from`
   (`command_history.rs:137-189`) records the line.
2. `Operandi::execute_line` (`main.rs:3276+`):
   `command_names::rewrite` → `command_registry::parser_spelling` →
   `run_registered` (`command_handlers.rs:740-758`), then tool-specific parsers.
3. Headless-flagged commands go through `command_line::run_line`
   (`operandi-core/src/command_line.rs:160-176`).
4. `tokens()` (`command_line.rs:19-65`) splits whitespace with `"` quotes and
   nested `{…}`; `value()` (`:67-120`) parses JSON values, distances, angles,
   booleans; `json_args()` (`:122-142`) binds `name:value` and positional words.

Examples:
```
cmds.batch label:Both c1:poly.flip c2:"poly.setPart Road"
tool.attr poly.smshift shift {0.1m + 100mm}
item.transform translation:1,2,3
help top view
tool.set {Curve Slice} on
```

`cmds.batch` groups up to nine lines into one undo step — it is an in-app
command, not a shell batch facility.

### Names and arguments

- `command_names.rs` resolves all entry points (typed line, menus, pie, saved
  bindings, MCP); comparisons case-insensitive. `TOOL_RENAMES`,
  `COMMAND_RENAMES`, `COMMAND_EXPANSIONS`, `ARG_RENAMES`; `rewrite()` at `:247-362`.
  e.g. `item.add` → `item.create`, `edge.joinAverage` → `edge.join average:true`.
- Units: bare `0.5` = 50 % (`script_percent`); bare angle = radians, `30deg`
  accepted (`script_angle`); distances in metres, `50cm` accepted.
- `command_registry.rs` is the authoritative table: `ArgType` (`Bool`, `Int`,
  `Float`, `Text`, `Choice`, `Path`, `Json`), `Unit` (`Distance`, `Percent`,
  `Angle`, `Factor`), `Flags` (`undoable`, `query`, `ui_only`, `tool`,
  `headless`, …). ~338 entries at the time `COMMAND_REGISTRY.md` was written.
- Python's `operandi.run("…")` runs the same command language; MCP `command_run`
  exposes registry entries headlessly.

## 3. Environment variables (selected)

| Variable | Effect |
|---|---|
| `OPERANDI_DEV_DATA` / `OPERANDI_DEV_TITLE` | QA data folder / window title |
| `OPERANDI_LIBRARY_FOLDER` | library folder override |
| `OPERANDI_MCP`, `OPERANDI_MCP_SOCKET` | bridge on/off, socket path |
| `OPERANDI_PYTHON`, `OPERANDI_ANIMATION` | feature switches at launch |
| `OPERANDI_QA_OFFSCREEN` and ~70 `OPERANDI_QA_*` | headless capture harness |
| `OPERANDI_QA_PREVIEW=1` | open/autostart Preview |
| `OPERANDI_BENCH_ORBIT` | `"scene path|frames|report path"` then quit |
| `OPERANDI_SPECS` | private spec checkout for tests |
| `OPERANDI_CYCLES`, `OPERANDI_USD`, `OPERANDI_PAINTING`, `OPERANDI_PYTHON_BUILD`, `OPERANDI_DEV_*` | build scripts |

## 4. Shell scripts

All under `scripts/`: `check-fast.sh [<name>]`, `test-all.sh`,
`bundle-dev.sh`, `rebuild-app.sh`, `watch-app.sh`, `build-cycles.sh`,
`build-usd.sh`, `fetch-python.sh`, `render-icons.sh`, `build-starter-pack.sh`,
`build-library-pack.sh`, `new-worktree.sh <branch>`, `merge-check.sh`,
`nightly.sh`, `release.sh` / `release-macos.sh` / `build-release.sh`,
`guide-build.sh`, and `qa-*.py` capture scripts. See each script's header for
its flags and environment variables.

## Clarifications

- `icon_studio_cli.rs` and `matcap_render.rs` are modules inside
  `operandi-app`, not standalone binaries.
- `command_registry.rs`, `command_names.rs`, `command_handlers.rs`,
  `command_line.rs`, `command_args.rs` implement the in-app scripting
  language — unrelated to process arguments.
- The build scripts I added (`rebuild-app.sh`, `watch-app.sh`) are the local
  rebuild wrappers described above.
