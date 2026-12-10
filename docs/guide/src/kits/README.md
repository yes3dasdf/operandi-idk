<!-- help-ids: ; template: concept ; since: 0.1.0 -->
# Making kits

A kit is an add-on for Operandi: a folder with a `kit.toml` manifest and
the files it needs, installed from a zip and turned on by the user. These
pages are for people who make kits. To install and use one, see
[Kits and extensions](../scripting/kits.md).

## What a kit can do

| Kit API | A kit can | Page |
|---|---|---|
| 1 | add file types to **File > Import**, read by a helper program the kit ships | [Importers](importers.md) |
| 2 | add commands made of command lines Operandi already runs | [Kit commands](commands.md) |
| 3 | add item kinds with their own values, edited in Properties and listed in the scene snapshot | [Item kinds](items.md) |

Kits written for an older API keep working unchanged: an
`api_version = 1` or `2` kit loads and behaves exactly as it always did.

## The pages

1. **[Getting started](getting-started.md)**: build a kit end to end, an
   importer and a command, in about half an hour.
2. **[kit.toml reference](manifest.md)**: every table and field, which
   API brought it, and the checks.
3. **[Importers and helper protocol 1](importers.md)**: how Operandi runs
   a helper, output formats, writing and testing helpers.
4. **[Kit commands](commands.md)**: arguments, undo, queries, names, and
   the `operandi.kit.*` commands that manage kits.
5. **[Packaging, licences and shipping](packaging.md)**: the zip,
   signing, licences, a checklist before you publish.
6. **[Troubleshooting](troubleshooting.md)**: every error message, what
   causes it, how to fix it.
7. **[Porting a kit from the reference app](porting.md)**:
   `operandi.kit.check` and its port report, what works today, porting by
   hand.

Renderer kits (`[[renderer]]`, `[hydra]`) and kit materials belonged to
the pre-fork renderer path. This fork renders only with tetopath, so a kit
that declares one is refused.

## Examples

| Folder | Shows |
|---|---|
| [`examples/kits/tri_import`](https://github.com/operandi3d/operandi/tree/main/examples/kits/tri_import) | The tutorial's kit: a Python helper importer plus a command (API 2). |
| [`examples/kits/off_import`](https://github.com/operandi3d/operandi/tree/main/examples/kits/off_import) | An importer with a compiled Rust helper and a `build-kit.sh` (API 1). |
| [`examples/kits/command_macro`](https://github.com/operandi3d/operandi/tree/main/examples/kits/command_macro) | Commands only, no helper (API 2). |
| [`fixtures/kits/reference_demo`](https://github.com/operandi3d/operandi/tree/main/fixtures/kits/reference_demo) | A hand-written reference-style kit for `operandi.kit.check`. |

Contributors working on Operandi itself will find where kits live in the
code, and the rules kits are built on, in
[docs/KITS.md](https://github.com/operandi3d/operandi/blob/main/docs/KITS.md).

## Related

- [Kits and extensions](../scripting/kits.md)
- [Python scripting](../scripting/python.md)
