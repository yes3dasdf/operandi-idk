"""Import report assembly: source-tree census and catalog coverage (P2/P3).

The report is a pure function of the source tree plus the mapping catalog. It
is written beside the `.mrx` and is the single source for the CLI summary and
the Teto Shader Tree badges.
"""

from __future__ import annotations

import os
import sys

from host import catalog as host_catalog
from host import shader_tree as host_tree


def _catalog_candidates():
    """Where the catalog can live, in priority order.

    The package directory is `tools/host/` in the repository and `Resources/
    host/` in an app bundle; the catalog is `library/host/` in the repository
    and `Resources/` beside the bundled scripts. Checking both spellings keeps
    the same code working in both layouts.
    """
    here = os.path.dirname(os.path.abspath(__file__))
    parent = os.path.dirname(here)
    script = (os.path.dirname(os.path.abspath(sys.argv[0]))
              if sys.argv else here)
    return [
        os.path.join(parent, '..', 'library', 'host', 'shader_tree_map.json'),
        os.path.join(parent, 'shader_tree_map.json'),
        os.path.join(here, 'shader_tree_map.json'),
        os.path.join(script, 'shader_tree_map.json'),
    ]


def _load_mapping_catalog(report):
    """Best-effort catalog load; a missing catalog is a named report gap."""
    if host_catalog is None:
        report['warnings'].append({
            'reason': 'source-tree package is not available; mapping is empty',
        })
        return None
    for path in _catalog_candidates():
        if os.path.isfile(path):
            try:
                return host_catalog.load_catalog(path)
            except host_catalog.CatalogError as exc:
                report['warnings'].append({
                    'reason': 'mapping catalog is invalid: %s' % exc,
                })
                return None
    report['warnings'].append({
        'reason': 'mapping catalog not found beside the importer or the repo',
    })
    return None


def build_source_tree_report(items, source, report, consumed):
    """Build the source IR and add its coverage to the import report."""
    if host_tree is None:
        return None
    tree = host_tree.build_source_tree(items, source, consumed=consumed)
    report['sourceTree'] = {
        'file': source,
        'format': tree.source.get('format', 'lxob'),
        'nodes': tree.counts()['nodes'],
        'roots': tree.counts()['roots'],
        'byRole': tree.counts()['byRole'],
        'byScope': tree.counts()['byScope'],
    }
    if tree.warnings:
        report['sourceTree']['warnings'] = tree.warnings

    catalog = _load_mapping_catalog(report)
    if catalog is None:
        report['sourceTree']['byStatus'] = {}
        report['mapping'] = []
        return tree

    source_types = sorted({node.type for node in tree.nodes})
    coverage = catalog.coverage(source_types)
    report['sourceTree']['byStatus'] = coverage['byStatus']
    report['mapping'] = coverage['mapping']
    if coverage['unknown']:
        report['sourceTree']['unknown'] = coverage['unknown']
        report['warnings'].append({
            'reason': 'source types with no mapping entry: %s'
                      % ', '.join(coverage['unknown']),
        })
    for entry in report['unsupported']:
        status, slice_name, mapping = catalog.status(entry.get('lxoType', ''))
        entry['mappingStatus'] = status
        entry['mappingSlice'] = (mapping.slice if mapping is not None
                                 else slice_name)
        if mapping is not None and mapping.target_type:
            entry['mappingTarget'] = mapping.target_type
    if 'summary' in report:
        report['summary']['warnings'] = len(report['warnings'])
        report['summary']['sourceTreeNodes'] = tree.counts()['nodes']
        report['summary']['mappingStatuses'] = coverage['byStatus']
    return tree
