#!/usr/bin/env python3
"""tetopath importer — Host .lxo (LXOB) scene → native tetopath .mrx (scene.json).

This importer is deliberately narrow: it translates the node families tetopath
actually renders and writes an import report for everything else. It never
invents geometry or silently approximates a feature the renderer does not
implement.

LXOB layout (probe-verified against example1.lxo):

  FORM<u32 BE>LXOB
    CHNM  u32 name count, NUL-terminated names padded to even length
    ITEM  type cstring + header (name + u16 ordinal) + chunk run
          chunk = 4-byte tag + u16 BE payload size + payload + even padding
          CHAN  u16 CHNM index, u16 type, value
          CHNV  name cstring, pad, u16 type, u16 count, component records
          LINK  name cstring, pad, u32 target-item ordinal, u32 extra
          CLNK  name cstring, pad, source cstring, pad, u32 target ordinal,
                target-channel cstring, pad
          PAKG  package cstring (octaneMesh, octaneCamera, ...)
          VNAM  human item name
          UNIQ/UIDX/SCHN/CHNS/GRAD/BBOX/LAYR/ITAG: retained for the census

Supported translation:
  cmOctaneUniversalmat                             → Material (the connected
                                                     Standard Surface wrapper is
                                                     reported, not duplicated)
  cmOctaneRgbSpectrum                              → TexConstant
  cmOctaneFloat                                    → FloatValue
  cmOctaneTransformValue                           → TransformValue
  cmOctaneUvwProj                                  → UvwProj
  cmOctaneTexScratches                             → TexScratches
  cmOctaneDisplacement                             → Displacement
  cmOctaneRoundEdges                               → RoundEdges (source modes
                                                     map to the native
                                                     shading-only effect; the
                                                     simplification is
                                                     recorded in the report)
  camera + translation/rotation/scale              → Camera
  environment                                      → SkyLight
  document-level PNTS/POLS/VMAP/VMAD geometry      → sidecar OBJ + MeshRef
  renderer channel links                           → native links when both ends
                                                     are supported

The geometry block lives outside the `ITEM` records, between `CHNM` and the
first `ITEM`. The importer writes its points and polygons as a sidecar
Wavefront OBJ next to the `.mrx` and emits one native `MeshRef` whose
`meshFile` is that OBJ's basename. `PSUB` (Catmull-Clark) layers carry the
LAYR refinement level; when the mesh item asks for Spectral render-time
subdivision (`oc_octaneSubd`), the `MeshRef` also carries
`renderSubdivision`, which the plan evaluates uniformly up to the kernel's
`maxSubdivisionLevel`. The sidecar keeps n-gons instead of triangulating them.
VMAD per-corner UV overrides are decoded into the OBJ's `vt` pool, preserving
UV seams. PTAG material assignment is ignored (the graph supplies the
material).

Unsupported and preserved (never silently approximated):
  thin film, area lights, and every node outside the set above. Those items
  become inert native `SourceNode` placeholders that keep their name, source
  type/ordinal, and `chanLinks` edges, so the node editor shows the real source
  graph. The renderer never evaluates a SourceNode. Where a translated node
  changes semantics (for example Spectral's "Accurate" round-edges mode), the
  report records the simplification under `simplifications`.

The parser lives in `host/lxob.py`, the translator in `host/translate.py`, and
the source-tree/report assembly in `host/report.py`. This file is the stable
command-line entry point the app bundle invokes.
"""

from __future__ import annotations

import json
import os
import sys

# Re-exported for the CLI, the smoke gates, and older callers. The source IR
# and the mapping catalog are data/views over this parser, not a second
# importer (design 46 sections 5-7).
from host.lxob import *  # noqa: F401,F403
from host.lxob import ImportError_, geometry_layer, load_lxob, write_obj
from host.report import build_source_tree_report
from host.translate import translate


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    src, dst = argv[1], argv[2]
    obj_path = os.path.splitext(dst)[0] + '.obj'
    try:
        chnm, items, layers = load_lxob(src)
        geometry = geometry_layer(layers)
        scene, report = translate(items, src, geometry,
                                  os.path.basename(obj_path))
        # Write the sidecar before the scene so a failed OBJ write never leaves
        # a .mrx whose MeshRef points at a missing mesh.
        if report.get('geometry'):
            write_obj(geometry, obj_path)
    except (ImportError_, OSError) as exc:
        print('error: %s' % exc, file=sys.stderr)
        return 1

    consumed = {entry['lxoOrdinal'] for entry in report['consumed']}
    tree = build_source_tree_report(items, src, report, consumed)

    with open(dst, 'w') as f:
        json.dump(scene, f, indent=2, sort_keys=True)
        f.write('\n')

    report_path = os.path.splitext(dst)[0] + '.import.json'
    with open(report_path, 'w') as f:
        json.dump(report, f, indent=2, sort_keys=True)
        f.write('\n')

    if tree is not None:
        tree_path = os.path.splitext(dst)[0] + '.tree.json'
        with open(tree_path, 'w') as f:
            f.write(tree.dumps())
    else:
        tree_path = None

    s = report['summary']
    print('%s -> %s: %d items, %d translated, %d native items '
          '(%d inert placeholders), %d links'
          % (src, dst, s['itemsTotal'], s['translatedItems'], s['nativeItems'],
             s['placeholderItems'], s['nativeLinks']))
    print('import report: %s (%d preserved as inert, %d warnings)'
          % (report_path, s['placeholderItems'], s['warnings']))
    if tree_path is not None:
        source_tree = report.get('sourceTree', {})
        status = source_tree.get('byStatus') or {}
        counts = ', '.join('%s %d' % (name, status[name])
                           for name in ('native', 'folded', 'inert',
                                        'unsupported', 'unverified')
                           if status.get(name))
        print('source tree: %s (%d nodes, %s)'
              % (tree_path, source_tree.get('nodes', 0), counts or 'no mapping'))
        if source_tree.get('unknown'):
            print('  unmapped source types: %s'
                  % ', '.join(source_tree['unknown']))
    if 'geometry' in report:
        g = report['geometry']
        subdiv = ''
        if g.get('subdivisionLevel'):
            subdiv = ', Catmull-Clark level %d' % g['subdivisionLevel']
        elif g.get('polygonType') == 'PSUB':
            subdiv = ', Catmull-Clark level 0 (cage)'
        if g.get('renderTimeSubdivision'):
            subdiv += ' + render-time refinement'
        print('geometry: layer "%s", %s, %d points, %d polygons, %d VMAD '
              'overrides%s, UV map "%s" -> %s'
              % (g['layer'], g.get('polygonType') or 'FACE', g['points'],
                 g['polygons'], g.get('vmadOverrides', 0), subdiv,
                 g['uvMap'], g['obj']))
    for entry in report['unsupported']:
        print('  inert %-28s %-32s %s'
              % (entry['lxoType'], entry['name'], entry['reason']))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
