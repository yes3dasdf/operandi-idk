#!/usr/bin/env python3
"""tetopath importer — Spectral ORBX → scene.mrx (JSON).

Clean-room translation of the observable ORBX container: the file carries a
binary geometry archive plus a contiguous OCS2 XML graph (plain text, plain
attributes) which we carve and translate. Geometry is pass-through (reported,
not decoded).
"""
import json
import re
import sys


def carve_ocs2(data):
    i = data.find(b'<?xml')
    if i < 0:
        return None
    j = data.find(b'</OCS2>', i)
    return data[i:j + len(b'</OCS2>')].decode('utf-8', 'replace') if j > 0 else None


def translate(xml_text):
    from xml.etree import ElementTree
    root = ElementTree.fromstring(xml_text)
    items, links = [], []
    nid = 1
    idmap = {}

    def translate_node(node, parent=None, via_pin=None):
        nonlocal nid
        oid = node.get('id')
        idmap[oid] = nid
        type_id = node.get('type')
        chs = {}
        for a in node.findall('attr'):
            t = a.get('type')
            name, txt = a.get('name'), (a.text or '')
            if t == '1':
                chs[name] = {'type': 'int', 'v': int(txt) if txt else 0}
            elif t == '2':
                chs[name] = {'type': 'float', 'v': float(txt) if txt else 0.0}
            elif t == '3':
                chs[name] = {'type': 'string', 'v': txt}
            elif t == '8':  # vec3 (space separated)
                parts = txt.split()
                chs[name] = {'type': 'vec3', 'v': [float(parts[0]), float(parts[1]), float(parts[2])] if len(parts) >= 3 else 0.0}
        # pin links: a pin with a child node feeds it into the parent's pin
        for pin in node.findall('pin'):
            for child in pin.findall('node'):
                translate_node(child, node, pin.get('name'))
        items.append({'id': nid, 'spectralRef': oid, 'type': 'Node@' + type_id,
                      'name': node.get('name'),
                      'pinnedToView': via_pin,
                      'channels': chs})
        idmap[oid] = nid
        nid += 1
        if parent is not None and via_pin:
            links.append({'from': {'node': idmap[oid], 'channel': 'output'},
                          'to': {'item': idmap[parent.get('id')], 'channel': via_pin}})

    for graph in root.findall('graph'):
        for node in graph.findall('node'):
            translate_node(node)
        # graph nesting: the nested graph census as well
    graphs = [{'id': g.get('id'), 'type': g.get('type'), 'name': g.get('name')}
              for g in root.iter('graph')]
    return items, links, graphs


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    src, dst = sys.argv[1], sys.argv[2]
    data = open(src, 'rb').read()
    xml = carve_ocs2(data)
    stats = {'carvedXml': xml is not None, 'geometry': 'pass-through (binary archive skipped)'}
    if not xml:
        print('error: no OCS2 graph found in', src)
        return 1
    items, links, graphs = translate(xml)
    out = {'format': 'tetopath-scene', 'version': 1,
           'source': {'file': src, 'importer': 'tetopath-import-orbx'},
           'importStats': {**stats, 'itemsTranslated': len(items), 'links': len(links),
                           'graphs': len(graphs)},
           'graphs': graphs,
           'items': items, 'links': links}
    with open(dst, 'w') as f:
        json.dump(out, f, indent=2, sort_keys=True)
    print(f'{src} -> {dst}: {len(items)} graph nodes, {len(links)} edges')
    return 0


if __name__ == '__main__':
    sys.exit(main())
