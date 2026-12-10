#!/usr/bin/env python3
"""shader_tree_smoke — source IR, mapping catalog, report coverage, CLI (P1-P3).

Gate for docs/design/46-host-shader-tree-integration.md sections 5.3, 6.3, 7.
Run from the repository root: `python3 tests/shader_tree_smoke.py`.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "tools"
sys.path.insert(0, str(TOOLS))

import import_lxo  # noqa: E402
from host import catalog as catalog_mod  # noqa: E402
from host import shader_tree as tree_mod  # noqa: E402

FIXTURE = ROOT / "library" / "scene-mesh" / "imports" / "example1.lxo"

checks = 0


def ok(condition, what):
    global checks
    checks += 1
    if not condition:
        print("FAIL %d: %s" % (checks, what))
        sys.exit(1)


def main():
    ok(FIXTURE.is_file(), "example1.lxo fixture is present")
    _, items, layers = import_lxo.load_lxob(str(FIXTURE))
    ok(len(items) == 66, "fixture has 66 source items")

    # 1 — IR invariants and determinism.
    tree = tree_mod.build_source_tree(items, str(FIXTURE))
    counts = tree.counts()
    ok(counts["nodes"] == 66, "IR has one node per source item")
    ok(len(tree.roots) == counts["roots"], "root list matches the count")
    ok(not tree.warnings, "a clean fixture produces no IR warnings")
    ids = {node.id for node in tree.nodes}
    ok(len(ids) == len(tree.nodes), "IR ids are unique")
    for node in tree.nodes:
        ok(node.id.startswith("n"), "node id is stable and ordinal-shaped")
        ok(node.role in tree_mod.ROLES, "node role is in the closed set")
        ok(node.scope in tree_mod.SCOPES, "node scope is in the closed set")
        ok(node.parent is None or node.parent in ids,
           "every parent id resolves")
        for link in node.links:
            ok(link.from_id in ids, "every link source resolves")
    first = tree.dumps()
    ok(first == tree.dumps(), "IR dump is byte-deterministic")
    ok(first == tree_mod.build_source_tree(items, str(FIXTURE)).dumps(),
       "two builds from the same items are identical")
    reread = tree_mod.SourceTree.loads(first)
    ok(reread.dumps() == first, "IR JSON round-trips byte-identically")
    ok(tree_mod.diff_trees(tree, reread)["changed"] == [],
       "self diff has no changed nodes")

    # 2 — the material's incoming edges survive as source links (design 46 §5.1).
    material = next(node for node in tree.nodes
                    if node.type == "cmOctaneUniversalmat")
    to_channels = {link.to_channel for link in material.links}
    ok({"albedo", "roundEdges", "displacement"} <= to_channels,
       "Universal Material keeps its albedo/roundEdges/displacement edges")
    ok(any(link.from_id == "n57" for link in material.links),
       "albedo edge keeps its source item")

    # 3 — catalog parses strictly and cites real inventory rows.
    catalog = catalog_mod.load_default(ROOT)
    problems = catalog_mod.validate_catalog(
        catalog, catalog_mod.inventory_path(ROOT))
    ok(problems == [], "catalog validation is clean: %r" % problems)
    ok(len(catalog.entries) >= 40, "catalog covers the landed families")
    for source_type, entry in catalog.entries.items():
        ok(entry.status in catalog_mod.STATUSES,
           "catalog status is closed: %s" % source_type)
        ok(entry.slice in catalog_mod.SLICES,
           "catalog slice is closed: %s" % source_type)
        ok(entry.evidence, "catalog entry cites evidence: %s" % source_type)
    ok(catalog.get("cmOctaneUniversalmat").status == "native",
       "Universal Material is native")
    ok(catalog.get("cmOctaneTexScratches").status == "native",
       "Scratches is native")
    ok(catalog.get("cmShaderRaycast").status == "inert",
       "ray-type branches are inert")
    ok(catalog.get("cmOctaneTexGradient").status == "unverified",
       "gradient stacks stay unverified")

    # 4 — coverage over the fixture and the named-gap rule.
    coverage = catalog.coverage({node.type for node in tree.nodes})
    ok(coverage["unknown"] == [], "every fixture source type has an entry")
    total = sum(coverage["byStatus"].values())
    ok(total == len({node.type for node in tree.nodes}),
       "coverage counts every distinct source type once")
    ok(coverage["byStatus"]["native"] == 14,
       "fixture has 14 native source types")
    ok(coverage["byStatus"]["unsupported"] == 2,
       "fixture has 2 unsupported source types")
    trimmed = catalog_mod.Catalog(entries=dict(catalog.entries))
    del trimmed.entries["cmOctaneTexScratches"]
    gap = trimmed.coverage({"cmOctaneTexScratches"})
    ok(gap["unknown"] == ["cmOctaneTexScratches"],
       "removing an entry reports a named gap, not a crash")

    # 5 — importer writes the IR and maps the report, with a stable .mrx.
    with tempfile.TemporaryDirectory() as tmp:
        out_a = os.path.join(tmp, "scene", "out.mrx")
        out_b = os.path.join(tmp, "other", "out.mrx")
        os.makedirs(os.path.dirname(out_a))
        os.makedirs(os.path.dirname(out_b))
        rc = import_lxo.main(["import_lxo", str(FIXTURE), out_a])
        ok(rc == 0, "importer succeeds")
        rc = import_lxo.main(["import_lxo", str(FIXTURE), out_b])
        ok(rc == 0, "importer succeeds a second time")
        with open(out_a, "rb") as fa, open(out_b, "rb") as fb:
            ok(fa.read() == fb.read(), ".mrx is independent of the output path")
        tree_path = os.path.splitext(out_a)[0] + ".tree.json"
        report_path = os.path.splitext(out_a)[0] + ".import.json"
        ok(os.path.isfile(tree_path), "importer writes <stem>.tree.json")
        ok(os.path.isfile(report_path), "importer writes <stem>.import.json")
        report = json.load(open(report_path))
        ok(report["sourceTree"]["nodes"] == 66, "report has the source census")
        ok(sum(report["sourceTree"]["byStatus"].values()) > 0,
           "report has mapping statuses")
        ok(len(report["mapping"]) == len(coverage["mapping"]),
           "report mapping matches the catalog coverage")
        for entry in report["unsupported"]:
            ok("mappingStatus" in entry and "mappingSlice" in entry,
               "inert placeholders explain their mapping status")
        ok(not report["sourceTree"].get("unknown"),
           "the fixture report has no unmapped source type")

        # 6 — the app-bundle layout ships the package and the catalog beside
        # the importer; the bundled path must build the IR, not fall back to
        # "package is not available" (design 46 sections 5-7).
        bundle = os.path.join(tmp, "Resources")
        os.makedirs(bundle)
        shutil.copy(ROOT / "tools" / "import_lxo.py", bundle)
        shutil.copytree(ROOT / "tools" / "host", os.path.join(bundle, "host"))
        shutil.copy(ROOT / "library" / "host" / "shader_tree_map.json", bundle)
        shutil.copy(FIXTURE, bundle)
        bundle_env = dict(os.environ)
        bundle_env.pop("PYTHONPATH", None)
        bundled = subprocess.run(
            [sys.executable, "import_lxo.py", FIXTURE.name, "bundle.mrx"],
            cwd=bundle, capture_output=True, text=True, env=bundle_env)
        ok(bundled.returncode == 0,
           "the bundled importer exits 0: %s" % bundled.stderr)
        ok(os.path.isfile(os.path.join(bundle, "bundle.tree.json")),
           "the bundled importer writes <stem>.tree.json")
        bundle_report = json.load(
            open(os.path.join(bundle, "bundle.import.json")))
        ok(bundle_report["sourceTree"]["nodes"] == 66,
           "the bundled report has the source census")
        ok(bundle_report["sourceTree"]["byStatus"]["native"] == 14,
           "the bundled report maps the fixture through the catalog")
        ok(not any("package is not available" in warning.get("reason", "")
                   for warning in bundle_report["warnings"]),
           "the bundled importer finds the shader-tree package")

        # 7 — CLI verbs are deterministic and usable.
        env = dict(os.environ)
        catalog_out = subprocess.run(
            [sys.executable, "-m", "tools.host.cli", "catalog"],
            cwd=str(ROOT), capture_output=True, text=True, env=env)
        ok(catalog_out.returncode == 0, "cli catalog exits 0")
        ok(json.loads(catalog_out.stdout)["problems"] == [],
           "cli catalog reports no problems")
        inspect_out = subprocess.run(
            [sys.executable, "-m", "tools.host.cli", "inspect", tree_path],
            cwd=str(ROOT), capture_output=True, text=True, env=env)
        ok(inspect_out.returncode == 0, "cli inspect exits 0")
        ok(json.loads(inspect_out.stdout)["counts"]["nodes"] == 66,
           "cli inspect reports 66 nodes")
        coverage_out = subprocess.run(
            [sys.executable, "-m", "tools.host.cli", "coverage", str(FIXTURE)],
            cwd=str(ROOT), capture_output=True, text=True, env=env)
        ok(coverage_out.returncode == 0, "cli coverage exits 0")
        ok(json.loads(coverage_out.stdout)["unknown"] == [],
           "cli coverage has no unknown types")
        diff_out = subprocess.run(
            [sys.executable, "-m", "tools.host.cli", "diff", tree_path,
             tree_path],
            cwd=str(ROOT), capture_output=True, text=True, env=env)
        ok(diff_out.returncode == 0, "cli diff exits 0")
        ok(json.loads(diff_out.stdout)["changed"] == [],
           "cli diff of a tree with itself is empty")

        # 8 — geometry layer binding (translate.match_geometry_item).
        # A scene imported from OBJ saves the geometry in an unnamed LAYR
        # while the mesh item is named: neither the name nor the Spectral
        # layer id can match, and the mesh used to go inert (shaderBall.lxo
        # 2026-11-25, same class as test1.lxo 2026-11-16).
        from host import translate as translate_mod

        def layer(name, index=0):
            return {'name': name, 'index': index}

        def mesh(name, layer_id=None):
            channels = {}
            if layer_id is not None:
                channels['oc_layerId'] = ('int', layer_id)
            return {'type': 'mesh', 'name': name, 'channels': channels,
                    'ordinal': 0}

        item, adopted = translate_mod.match_geometry_item(
            [mesh('Mesh')], layer('Mesh'))
        ok(item is not None and not adopted,
           "a named layer binds by name")
        item, adopted = translate_mod.match_geometry_item(
            [mesh('Mesh')], layer(''))
        ok(item is not None and adopted,
           "a lone mesh item adopts an unnamed layer")
        item, adopted = translate_mod.match_geometry_item(
            [mesh('Mesh'), mesh('Mesh (2)')], layer(''))
        ok(item is None and not adopted,
           "an unnamed layer does not guess between two mesh items")
        item, adopted = translate_mod.match_geometry_item(
            [mesh('Attr'), mesh('Layer', layer_id=2)], layer('Other', 2))
        ok(item is not None and item['name'] == 'Layer' and not adopted,
           "the oc_layerId fallback still binds a renamed layer")
        item, adopted = translate_mod.match_geometry_item(
            [mesh('Mesh', layer_id=0)], layer('', 0))
        ok(item is not None and not adopted,
           "an unnamed layer binds by oc_layerId before the sole-item rule")
        item, adopted = translate_mod.match_geometry_item([], layer(''))
        ok(item is None and not adopted, "no mesh item binds nothing")

    print("shader_tree_smoke: %d checks" % checks)
    return 0


if __name__ == "__main__":
    sys.exit(main())
