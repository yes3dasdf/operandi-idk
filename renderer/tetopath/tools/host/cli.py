"""`shader-tree` verbs for the Host source model (design 46 P3).

    python3 -m tools.host.cli catalog   [--root DIR]
    python3 -m tools.host.cli inspect   <tree.json>
    python3 -m tools.host.cli coverage  <file.lxo>
    python3 -m tools.host.cli diff      <before.tree.json> <after.tree.json>
    python3 -m tools.host.cli translate <file.lxo> <out.mrx>

Output is deterministic JSON (sorted keys) except for `translate`, which runs
the importer and prints its normal summary. Exit codes: 0 ok, 1 gate failure,
2 usage error.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

# Running as a script (`python3 tools/host/cli.py`) puts tools/host on the path;
# running as a module puts the repo root there. Support both.
_THIS = Path(__file__).resolve()
_TOOLS = _THIS.parent.parent
_ROOT = _TOOLS.parent
if str(_TOOLS) not in sys.path:
    sys.path.insert(0, str(_TOOLS))
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from host import catalog as catalog_mod  # noqa: E402
from host import shader_tree as tree_mod  # noqa: E402


def _print(data) -> None:
    print(json.dumps(data, indent=2, sort_keys=True))


def _source_types(tree: tree_mod.SourceTree):
    return {node.type for node in tree.nodes}


def cmd_catalog(args) -> int:
    catalog = catalog_mod.load_default(args.root)
    problems = catalog_mod.validate_catalog(
        catalog, catalog_mod.inventory_path(args.root))
    payload = {
        "path": str(catalog_mod.DEFAULT_CATALOG),
        "entries": len(catalog.entries),
        "byStatus": _count_by(catalog.entries.values(), "status"),
        "bySlice": _count_by(catalog.entries.values(), "slice"),
        "problems": problems,
    }
    _print(payload)
    return 1 if problems else 0


def _count_by(entries, attribute: str):
    counts = {}
    for entry in entries:
        value = getattr(entry, attribute)
        counts[value] = counts.get(value, 0) + 1
    return dict(sorted(counts.items()))


def cmd_inspect(args) -> int:
    tree = tree_mod.SourceTree.loads(Path(args.tree).read_text(encoding="utf-8"))
    payload = {
        "source": tree.source,
        "counts": tree.counts(),
        "roots": [node.id for node in tree.roots],
        "warnings": tree.warnings,
        "nodes": [
            {
                "id": node.id,
                "type": node.type,
                "name": node.name,
                "parent": node.parent,
                "order": node.order,
                "scope": node.scope,
                "role": node.role,
                "channels": len(node.channels),
                "links": len(node.links),
            }
            for node in tree.nodes
        ],
    }
    _print(payload)
    return 0


def cmd_coverage(args) -> int:
    # Import the LXOB parser from the repository root without executing main().
    import import_lxo  # type: ignore

    _, items, _ = import_lxo.load_lxob(args.file)
    tree = tree_mod.build_source_tree(items, args.file)
    catalog = catalog_mod.load_default(args.root)
    coverage = catalog.coverage(_source_types(tree))
    payload = {
        "source": tree.source,
        "counts": tree.counts(),
        "byStatus": coverage["byStatus"],
        "unknown": coverage["unknown"],
        "mapping": coverage["mapping"],
    }
    _print(payload)
    return 1 if coverage["unknown"] else 0


def cmd_diff(args) -> int:
    before = tree_mod.SourceTree.loads(
        Path(args.before).read_text(encoding="utf-8"))
    after = tree_mod.SourceTree.loads(
        Path(args.after).read_text(encoding="utf-8"))
    _print(tree_mod.diff_trees(before, after))
    return 0


def cmd_translate(args) -> int:
    import import_lxo  # type: ignore

    return import_lxo.main(["import_lxo", args.file, args.out])


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(prog="shader-tree", description=__doc__)
    parser.add_argument("--root", type=Path, default=_ROOT,
                        help="repository root (default: detected)")
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("catalog", help="validate and summarize the mapping")
    p.set_defaults(func=cmd_catalog)

    p = sub.add_parser("inspect", help="summarize a .tree.json")
    p.add_argument("tree")
    p.set_defaults(func=cmd_inspect)

    p = sub.add_parser("coverage", help="map an .lxo's source types")
    p.add_argument("file")
    p.set_defaults(func=cmd_coverage)

    p = sub.add_parser("diff", help="structural diff of two .tree.json files")
    p.add_argument("before")
    p.add_argument("after")
    p.set_defaults(func=cmd_diff)

    p = sub.add_parser("translate", help="run the importer")
    p.add_argument("file")
    p.add_argument("out")
    p.set_defaults(func=cmd_translate)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
