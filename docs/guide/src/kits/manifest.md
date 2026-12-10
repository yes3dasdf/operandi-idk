<!-- help-ids: ; template: concept ; since: 0.1.0 -->
# kit.toml reference

Every kit has a `kit.toml` at the top of its folder. This page lists every
table and field, which kit API version brought it, and the rules Operandi
checks when it reads the file. The code is
`crates/operandi-core/src/kits/kit_manifest.rs`.

## Kit API versions

`api_version` in `[kit]` says which version of this contract the kit was
written for. A newer Operandi keeps loading older kits unchanged.

| API | Adds | Operandi |
|---|---|---|
| 1 | `[kit]`, `[[importer]]`, helper protocol 1 | first kit release |
| 2 | `[[command]]` and `[[command.arg]]`; `[[menu]]`, `[[panel]]`, `[[panel.field]]`, `[[panel.button]]` | kit commands; the Kits menu and kit panels |
| 3 | `[[item]]` (December 2026) | kit item kinds |

- A kit for a **newer** API than the running Operandi is refused with
  "This kit needs kit API N; this Operandi has API M. Update Operandi to
  use it." It is never half-loaded.
- A table from a later API in an older kit is refused: `[[command]]` in an
  `api_version = 1` kit gives "commands need kit API 2".
- Write the **lowest** version that has every table you use, so the kit
  runs on as many Operandi versions as possible.
- The version a build speaks is `KIT_API_VERSION` in `kit_manifest.rs`.

### Which Operandi: `min_operandi`

The kit API only changes when a table's meaning changes, so a kit can
also need something that came in a later Operandi without a new API (a
command, a panel feature). Say so with `min_operandi` in `[kit]`:

```toml
[kit]
api_version = 2
min_operandi = "0.2.0"
```

- An older Operandi refuses the kit with "This kit needs Operandi 0.2.0
  or newer; this is Operandi 0.1.1. Update Operandi to use it." Nothing
  is installed or loaded.
- The install dialog shows "Works with Operandi 0.2.0 or newer".
- Leave it out and only `api_version` is checked.
- Operandi releases before this field existed don't know it and refuse
  the kit with `unknown field`. That's still a refusal, just a less
  helpful one.

## General rules

- **Unknown fields are errors**, in every table, so a typo shows up when
  the kit loads instead of a part that silently does nothing. The message
  starts `kit.toml: unknown field` and names the field and the ones
  allowed there.
- Every check failure names the field or part it's about.
- In TOML, a key written after a table header belongs to that table. Put
  each table's own keys before any sub-table (`[importer.helper]`,
  `[[command.arg]]`).

## [kit]

Required, once.

| Field | Type | API | Required | Notes |
|---|---|---|---|---|
| `id` | text | 1 | yes | 1 to 32 lower-case letters, digits or `_`, starting with a letter. Not one of Operandi's own command namespaces (`poly`, `item`, `operandi`, `kit` ...). The kit's folder must have this name. It is also the kit's command namespace, and scenes name it in kit items. |
| `name` | text | 1 | yes | Shown to people (`STEP Import`). |
| `version` | text | 1 | yes | Your own version, shown in `operandi.kit.list`; also part of the zip's name. Semantic versions (`1.2.0`) are recommended, not checked. |
| `api_version` | integer | 1 | yes | 1 or more; see above. |
| `licence` | text | 1 | yes | An SPDX expression (`GPL-3.0-or-later`, `MIT`, `LGPL-2.1-only`). See [licences](packaging.md#licences). |
| `authors` | list of text | 1 | no | `["Ada Lovelace <ada@example.org>"]`. |
| `description` | text | 1 | no | One or two sentences. |
| `homepage` | text | 1 | no | Where people find updates and report problems. |
| `notice` | text | any | no | A known issue people should read before they turn the kit on, in one or two sentences. The install and Turn On Kit dialogs show it as "Note: ...". Operandi releases before December 2026 refuse a kit with it (`unknown field`). |
| `min_operandi` | text | any | no | The oldest Operandi release the kit works with (`"0.2.0"`); see [Which Operandi](#which-operandi-min_operandi). |

## [[importer]]

API 1. One table per group of file types the kit reads. How the helper is
run is in [importers](importers.md).

| Field | Type | Required | Notes |
|---|---|---|---|
| `label` | text | yes | Shown in the Import dialog's file type list (`STEP files`). |
| `extensions` | list of text | yes | Lower-case letters and digits, no dot, up to 16 characters. Not a type Operandi reads itself (`obj`, `fbx`, `usd`, `lxo`, `opscene` ...): a kit adds file types, it can't take one over. An extension may appear in only one importer of the kit. |
| `output` | text | yes | What the helper writes: `glb`, `gltf`, `ply`, `fbx`, `usd`, `usda`, `usdc` or `usdz`. |
| `timeout_seconds` | integer | no | Default 600; 1 to 86400 (a day). A helper still running after this is stopped and the import fails. |
| `structure` | true/false | no | The helper also answers `structure`, and File > Import lets the person pick parts first ([Choosing parts](importers.md#choosing-parts)). API 2. |
| `[[importer.option]]` | tables | no | Values the Import dialog asks for ([Import options](importers.md#import-options)): `key`, `label`, `kind`, optional `default`, `hint`, `min`/`max` (count), `choices` (choice). API 2. |
| `[importer.helper]` | table | yes | The helper program per platform; see below. |

### [importer.helper]

Keys are platforms, values are paths inside the kit folder.

- Platform keys: `macos-aarch64`, `macos-x86_64`, `linux-x86_64`,
  `linux-aarch64`, `windows-x86_64`, `windows-aarch64`, or `any` for one
  helper that runs everywhere (a script with a `#!` line; not Windows).
  Operandi uses this machine's key, then `any`.
- Paths are relative, use `/` between folders, and stay inside the kit
  folder (no `..`, no absolute paths).
- A zip needs only the helper for its own platform. A platform listed
  here whose file is missing loads as "helper ... is missing"; a platform
  with no key reports "has no helper for ...".

```toml
[[importer]]
label = "STEP files"
extensions = ["step", "stp"]
output = "glb"
timeout_seconds = 600

[importer.helper]
macos-aarch64 = "bin/macos-aarch64/step-helper"
windows-x86_64 = "bin/windows-x86_64/step-helper.exe"
linux-x86_64 = "bin/linux-x86_64/step-helper"
```

## [[command]]

API 2. One table per command. The full behaviour (arguments, undo,
queries, names) is in [kit commands](commands.md).

| Field | Type | Required | Notes |
|---|---|---|---|
| `name` | text | yes | `space.rest`; see [names](commands.md#names). |
| `help` | text | yes | One line, shown by `help <name>` and in `command.list`. |
| `example` | text | no | A line that runs it; shown in help. |
| `undo` | boolean | no | Default `true`: the lines make one undo step. |
| `run` | list of text | yes | The command lines, in order. Each starts with a command name. |
| `[[command.arg]]` | tables | no | The arguments, in order (also the positional order). |

### [[command.arg]]

| Field | Type | Required | Notes |
|---|---|---|---|
| `name` | text | yes | Letters, digits or `_`, starting with a letter; unique in the command (ignoring case). |
| `type` | text | yes | `text`, `integer`, `float`, `percent`, `distance`, `angle`, `boolean` or `choice`. |
| `default` | text | no | Written as the user would type it (`"0.1mm"`, `"true"`). Checked against the type when the kit loads. No default means the argument is required. A default of `?` makes the bare command a query. |
| `label` | text | no | Shown in help. |
| `choices` | list of text | only for `choice` | The allowed values; any case when typed. Refused on other types. |

## [[menu]]

API 2. One entry in the Kits menu. Details: [kit menus and panels](ui.md).

| Field | Type | Required | Notes |
|---|---|---|---|
| `path` | text | yes | Submenus and the label, split by `/` (`Kits/Toy/Add Pair`; `Kits/` may be left out). At most 3 submenus; not one of Operandi's own menus. |
| `command` | text | yes | The line it runs: one of the kit's `[[command]]`s or an Operandi command. |
| `separator_before` | boolean | no | A separator above the entry. |
| `key` | text | no | Checked and kept, not used yet. |

## [[panel]]

API 2. A panel, a window listed under Layout > Windows/Palettes.

| Field | Type | Required | Notes |
|---|---|---|---|
| `id` | text | yes | Letters and digits, starting lower case; unique in the kit. |
| `label` | text | yes | The window's title. |
| `status` | text | no | A status line with this text until `operandi.kit.panelSet ... key:status` sets another. |
| `[[panel.field]]` | tables | no | `key`, `label`, `kind` (`distance`, `angle`, `percent`, `number`, `count`, `choice`, `check`, `text`), `default`, `min`/`max` (count), `choices` (choice). |
| `[[panel.button]]` | tables | no | `label` and `command` (as for `[[menu]]`); the panel's values fill the command's arguments of the same names. |

A panel needs a field, a button or a status.

## A full example

```toml
[kit]
id = "tri_import"
name = "Triangle Soup Import (tutorial)"
version = "1.0.0"
api_version = 2
licence = "GPL-3.0-or-later"
authors = ["The Operandi contributors"]
description = "Tutorial kit: reads .tri triangle lists and welds them."
homepage = "https://github.com/operandi3d/operandi/tree/main/examples/kits/tri_import"

[[importer]]
label = "Triangle lists"
extensions = ["tri"]
output = "ply"
timeout_seconds = 60

[importer.helper]
any = "helper/tri_to_ply.py"

[[command]]
name = "tri_import.weld"
help = "Merges points of the active mesh that are closer than a distance."
example = "tri_import.weld distance:0.001"
run = ["vert.merge range:fixed dist:{distance}"]

[[command.arg]]
name = "distance"
type = "distance"
default = "0.0001"
label = "Distance"
```

## A kit with both kit.toml and index.cfg

A kit written for the reference app has an `index.cfg` instead of (or as well as) a
`kit.toml`. With both, `kit.toml` gives the id, name, version, licence and
the Operandi parts, and `index.cfg` adds the reference-style parts. See
[porting a kit from the reference app](porting.md).
