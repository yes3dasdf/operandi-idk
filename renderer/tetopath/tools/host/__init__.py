"""Host-side import helpers for tetopath.

The package is deliberately small and dependency-free:

    lxob.py         LXOB container/chunk walk, decoding, geometry
    shader_tree.py  source IR (trees, roles, scopes, links, JSON)
    translate.py    source records -> native items, links, and report
    report.py       source-tree JSON + catalog coverage report
    catalog.py      strict source -> native mapping catalog
    cli.py          `python3 -m tools.host.cli` verbs

`import_lxo.py` stays the entry point used by the app bundle; it imports this
package after its own LXOB parsing. Structural evidence for the mapping lives
in the external shader-tree archive, not in this package.
"""
