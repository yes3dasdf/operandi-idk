"""LXOB container walk: IFF/chunk primitives, channel decoding, geometry.

This is the parser half of the Host importer (design 46 section 5, P1). It
reads the vendor binary's structure into plain Python records and does not
translate or know native type names.

`import_lxo.load_lxob()` stays as a compatibility re-export.
"""

from __future__ import annotations

import struct


class ImportError_(Exception):
    pass


# ── container / chunk primitives ───────────────────────────────────────────

CHUNK_TAGS = {
    b'LINK', b'CLNK', b'CHAN', b'CHNV', b'CHNS', b'SCHN', b'UNIQ', b'UIDX',
    b'VNAM', b'PAKG', b'LAYR', b'ITAG', b'GRAD', b'BBOX', b'ITEM',
}


def iff(buf, off, end):
    """Top-level IFF records: 4-byte tag + u32 BE size + payload."""
    while off + 8 <= end:
        tag = buf[off:off + 4]
        size = struct.unpack('>I', buf[off + 4:off + 8])[0]
        if off + 8 + size > end:
            break
        yield tag, off + 8, off + 8 + size
        off += 8 + size + (size & 1)


def chunk_end(buf, off, end):
    """Return the end offset if a valid chunk chain runs off..end, else None."""
    p = off
    saw = False
    while p + 6 <= end:
        tag = buf[p:p + 4]
        if tag not in CHUNK_TAGS:
            return None
        size = struct.unpack('>H', buf[p + 4:p + 6])[0]
        nxt = p + 6 + size + (size & 1)
        if nxt > end:
            return None
        p = nxt
        saw = True
    return p if saw and p == end else None


def find_chunk_start(buf, off, end):
    """The header is variable-length; the chunk run is the first offset that
    parses as a complete chunk chain through `end`."""
    for p in range(off, end):
        if buf[p:p + 4] in CHUNK_TAGS and chunk_end(buf, p, end) is not None:
            return p
    return None


def chunks(buf, off, end):
    while off + 6 <= end:
        tag = buf[off:off + 4]
        size = struct.unpack('>H', buf[off + 4:off + 6])[0]
        if tag not in CHUNK_TAGS or off + 6 + size > end:
            break
        yield tag, off + 6, off + 6 + size
        off += 6 + size + (size & 1)


def cstr(buf, p, end=None):
    limit = len(buf) if end is None else end
    q = buf.find(b'\x00', p, limit)
    if q < 0:
        raise ImportError_('unterminated string at %d' % p)
    return buf[p:q].decode('latin1'), q + 1


def pad_even(p):
    return p + (p & 1)


def first_printable(buf):
    start = None
    for i, b in enumerate(buf):
        if 0x20 <= b < 0x7f:
            if start is None:
                start = i
        elif start is not None:
            return buf[start:i].decode('latin1')
    if start is not None:
        return buf[start:].decode('latin1')
    return ''


# ── channel value decoding ─────────────────────────────────────────────────

def decode_chan(payload, chnm):
    if len(payload) < 4:
        return ('raw', payload.hex())
    cidx, typ = struct.unpack('>HH', payload[:4])
    name = chnm[cidx] if cidx < len(chnm) else 'chan%d' % cidx
    val = payload[4:]
    if typ == 0x21 and len(val) >= 4:
        return name, ('int', struct.unpack('>i', val[:4])[0])
    if typ in (0x22, 0x02) and len(val) >= 4:
        # 0x22 is the named-float form; 0x02 is the same value without the
        # CHAN wrapper (seen on focusDist and shape size).
        return name, ('float', struct.unpack('>f', val[:4])[0])
    if typ in (0x23, 0x03):
        return name, ('string', val.split(b'\x00', 1)[0].decode('latin1'))
    if typ == 0x00 and len(val) >= 3:
        # Compound value without a name: u8 subtype, u16 count, records.
        sub = val[0]
        count = struct.unpack('>H', val[1:3])[0]
        if sub == 0x22:
            comps = {}
            p = 3
            for _ in range(count):
                if p + 6 > len(val):
                    break
                comps[val[p]] = struct.unpack('>f', val[p + 2:p + 6])[0]
                p += 6
            rgb = [comps.get(t) for t in (0x52, 0x47, 0x42)]
            if all(v is not None for v in rgb):
                return name, ('color', rgb)
            xyz = [comps.get(t) for t in (0x58, 0x59, 0x5a)]
            if all(v is not None for v in xyz):
                return name, ('vec3', xyz)
    return name, ('type0x%x' % typ, val.hex())


def decode_chnv(payload):
    name, p = cstr(payload, 0)
    p = pad_even(p)
    if p + 4 > len(payload):
        return name, ('raw', payload[p:].hex())
    typ, count = struct.unpack('>HH', payload[p:p + 4])
    p += 4
    if typ == 0x21:
        vals = []
        for _ in range(count):
            if p + 4 > len(payload):
                break
            vals.append(struct.unpack('>i', payload[p:p + 4])[0])
            p += 4
        return name, ('int' if count == 1 else 'ints', vals[0] if count == 1 else vals)
    if typ == 0x22:
        comps = {}
        for _ in range(count):
            if p + 6 > len(payload):
                break
            tag = payload[p]
            value = struct.unpack('>f', payload[p + 2:p + 6])[0]
            comps[tag] = value
            p += 6
        if count == 1:
            return name, ('float', next(iter(comps.values()), 0.0))
        ordered = [comps.get(t) for t in (0x52, 0x47, 0x42)]
        if all(v is not None for v in ordered):
            return name, ('color', ordered)          # R G B
        ordered = [comps.get(t) for t in (0x58, 0x59, 0x5a)]
        if all(v is not None for v in ordered):
            return name, ('vec3', ordered)           # X Y Z
        return name, ('floats', [comps[k] for k in sorted(comps)])
    if typ == 0x23:
        return name, ('string', payload[p:].split(b'\x00', 1)[0].decode('latin1'))
    return name, ('type0x%x' % typ, payload[p:].hex())


def decode_link(payload):
    name, p = cstr(payload, 0)
    p = pad_even(p)
    target = struct.unpack('>I', payload[p:p + 4])[0] if p + 4 <= len(payload) else 0
    extra = struct.unpack('>I', payload[p + 4:p + 8])[0] if p + 8 <= len(payload) else 0
    return {'name': name, 'target': target, 'extra': extra}


def decode_clnk(payload):
    name, p = cstr(payload, 0)
    p = pad_even(p)
    source, p = cstr(payload, p)
    p = pad_even(p)
    target = struct.unpack('>I', payload[p:p + 4])[0] if p + 4 <= len(payload) else 0
    p += 4
    channel, _ = cstr(payload, p) if p < len(payload) else ('', p)
    return {'name': name, 'source': source, 'target': target, 'channel': channel}


# ── item parsing ───────────────────────────────────────────────────────────

# ── document-level geometry ────────────────────────────────────────────────
# The fixture keeps its mesh geometry outside `ITEM`, in the top-level IFF run
# between `CHNM` and the first `ITEM` (doc 15 §2.1, doc 17 §5.1). Records are
# big-endian. A `LAYR` record introduces a layer; the geometry records that
# follow belong to it.

def parse_layer(payload):
    """LAYR: u16 index + u16 flags + f32[3] pivot + name cstring + i16 legacy
    parent + f32 subdivision refinement level (the level Host freezes a PSUB
    cage at; the display level itself is a per-system setting and is not
    stored). Returns None when the fixed fields are missing."""
    if len(payload) < 24:
        return None
    index, flags = struct.unpack('>HH', payload[0:4])
    try:
        name, q = cstr(payload, 16, len(payload))
    except ImportError_:
        name, q = '', 16
    p = pad_even(q)
    refine = 0.0
    if p + 6 <= len(payload):
        refine = struct.unpack('>f', payload[p + 2:p + 6])[0]
    return {
        'index': index,
        'flags': flags,
        'name': name,
        'refineLevel': refine,
        'points': [],
        'polygons': [],
        'polyType': '',
        'uvs': {},
        'uvName': '',
        'vmad': {},
        'vmadName': '',
        'ptags': [],
        'bbox': None,
    }


def read_vx(payload, p):
    """LWO/LXOB variable-length index: U2 below 0xFF00, otherwise U4 whose high
    byte is discarded. Returns (value, next_offset) or (None, p) on truncation."""
    if p + 2 > len(payload):
        return None, p
    value = struct.unpack('>H', payload[p:p + 2])[0]
    if value < 0xFF00:
        return value, p + 2
    if p + 6 > len(payload):
        return None, p
    tail = struct.unpack('>I', payload[p + 2:p + 6])[0]
    return ((value & 0xFF) << 16) | tail, p + 6


def parse_points(payload):
    return [struct.unpack('>3f', payload[i:i + 12])
            for i in range(0, len(payload) - 11, 12)]


def parse_polys(payload):
    """POLS: 4-byte polygon type, then n-gon records of
    u16 corner count (with the six high flag bits masked) + VX point indices.

    `PSUB` is the Catmull-Clark/Pixar subdivision surface type; `FACE` is a
    regular polygon; other types (curves, patches, text) are not geometry this
    importer consumes."""
    if len(payload) < 6:
        return '', []
    poly_type = payload[:4].decode('latin1', 'replace')
    if poly_type not in ('FACE', 'PSUB', 'SUBD'):
        return poly_type, []
    out = []
    p = 4
    while p + 2 <= len(payload):
        count = struct.unpack('>H', payload[p:p + 2])[0] & 0x3FF
        p += 2
        if count < 3:
            break
        corners = []
        for _ in range(count):
            index, p = read_vx(payload, p)
            if index is None:
                return poly_type, out
            corners.append(index)
        out.append(corners)
    return poly_type, out


def parse_vmap(payload):
    """VMAP: 4-byte type + u16 dimension + name cstring, then records of
    u16 point index + `dimension` f32 values. Returns None for maps we do not
    consume (e.g. the empty BSPL spline map)."""
    if len(payload) < 6:
        return None
    dim = struct.unpack('>H', payload[4:6])[0]
    if dim != 2:
        return None
    try:
        name, p = cstr(payload, 6, len(payload))
    except ImportError_:
        return None
    p = pad_even(p)
    record = 2 + 4 * dim
    values = {}
    while p + record <= len(payload):
        index = struct.unpack('>H', payload[p:p + 2])[0]
        values[index] = list(struct.unpack('>2f', payload[p + 2:p + 10]))
        p += record
    return {'name': name, 'dim': dim, 'values': values,
            'trailing': len(payload) - p}


def parse_vmad(payload):
    """VMAD: type + u16 dimension + name cstring, then discontinuous
    (point index, polygon index, f32[dimension]) records. The importer applies
    these overrides per corner; VMAP remains the default per-point UV."""
    if len(payload) < 8:
        return None
    kind = payload[:4].decode('latin1', 'replace')
    dim = struct.unpack('>H', payload[4:6])[0]
    if dim != 2:
        return None
    try:
        name, p = cstr(payload, 6, len(payload))
    except ImportError_:
        return None
    p = pad_even(p)
    values = {}
    while p < len(payload):
        point, p = read_vx(payload, p)
        if point is None:
            break
        poly, p = read_vx(payload, p)
        if poly is None:
            break
        if p + 8 > len(payload):
            break
        values[(point, poly)] = list(struct.unpack('>2f', payload[p:p + 8]))
        p += 8
    return {'name': name, 'kind': kind, 'dim': dim, 'values': values}


def parse_ptag(payload):
    """PTAG: tag name, a small header, then (polygon index, tag value) pairs.
    Material/part assignment is recorded but not used: the graph's material
    link drives the native MeshRef (recorded simplification)."""
    if len(payload) < 8:
        return None
    kind = payload[:4].decode('latin1', 'replace')
    value = struct.unpack('>H', payload[6:8])[0]
    pairs = (len(payload) - 8) // 4
    return {'kind': kind, 'value': value, 'pairs': pairs}


def write_obj(layer, path):
    """Write one layer as Wavefront OBJ (positions, per-corner UVs, n-gons).

    UVs come from the per-point VMAP map, with VMAD per-corner overrides for
    seam vertices. Values are written with the source's v unchanged; the native
    OBJ loader converts OBJ's bottom-left origin to the top-left scene
    convention, which also matches Host's bottom-left UV origin. Material/part
    tags are omitted: the native MeshRef is shaded by the graph's material
    link. The polygons stay n-gons so the native plan can subdivide the cage.
    """
    points = layer['points']
    uvs = layer['uvs']
    overrides = (layer.get('vmad') or {}).get('values', {})

    uv_pool = []
    uv_lookup = {}

    def uv_index(value):
        key = (float(value[0]), float(value[1]))
        index = uv_lookup.get(key)
        if index is None:
            index = len(uv_pool) + 1
            uv_pool.append(key)
            uv_lookup[key] = index
        return index

    # Register the per-point map first so the OBJ keeps a stable vt order,
    # then the VMAD overrides that appear on seam corners.
    for pi in sorted(uvs):
        if 0 <= pi < len(points):
            uv_index(uvs[pi])

    corner_uvs = []
    for poly_index, poly in enumerate(layer['polygons']):
        row = []
        for pi in poly:
            value = overrides.get((pi, poly_index))
            if value is None:
                value = uvs.get(pi)
            row.append(None if value is None else uv_index(value))
        corner_uvs.append(row)

    lines = ['# tetopath LXOB geometry: layer %r (%d points, %d polygons, %s, '
             'refine %g)' % (layer['name'], len(points), len(layer['polygons']),
                             layer['polyType'] or 'FACE',
                             layer.get('refineLevel', 0.0))]
    for p in points:
        lines.append('v %.9g %.9g %.9g' % (p[0], p[1], p[2]))
    for u, v in uv_pool:
        lines.append('vt %.9g %.9g' % (u, v))
    for poly, row in zip(layer['polygons'], corner_uvs):
        tokens = []
        for pi, ti in zip(poly, row):
            if ti is not None:
                tokens.append('%d/%d' % (pi + 1, ti))
            else:
                tokens.append('%d' % (pi + 1))
        lines.append('f ' + ' '.join(tokens))
    with open(path, 'w') as f:
        f.write('\n'.join(lines))
        f.write('\n')


def geometry_layer(blocks):
    """The last layer that actually carries points and polygons. The earlier
    unnamed LAYR in the fixture is empty (an unused layer header)."""
    for layer in reversed(blocks or []):
        if layer['points'] and layer['polygons']:
            return layer
    return None


# ── item parsing ───────────────────────────────────────────────────────────

def parse_item(buf, off, end, chnm):
    typ, p = cstr(buf, off, end)
    if not typ or not typ[0].islower():
        raise ImportError_('bad item type at %d: %r' % (off, typ[:32]))
    start = find_chunk_start(buf, p, end)
    if start is None:
        raise ImportError_('no chunk run for item at %d (%s)' % (off, typ))

    header = buf[p:start]
    ordinal = struct.unpack('>H', buf[start - 2:start])[0] if start >= off + 2 else 0
    name = ''
    if len(header) > 2:
        name = first_printable(header[:-2])

    channels = {}
    links = []
    clinks = []
    chunk_tags = []
    package = None

    for tag, s, e in chunks(buf, start, end):
        payload = buf[s:e]
        chunk_tags.append(tag.decode('latin1', 'replace'))
        if tag == b'VNAM':
            name = payload.split(b'\x00', 1)[0].decode('latin1') or name
        elif tag == b'PAKG':
            package = payload.split(b'\x00', 1)[0].decode('latin1')
        elif tag == b'CHAN':
            cn, value = decode_chan(payload, chnm)
            if cn:
                channels[cn] = value
        elif tag == b'CHNV':
            cn, value = decode_chnv(payload)
            if cn:
                channels[cn] = value
        elif tag == b'LINK':
            links.append(decode_link(payload))
        elif tag == b'CLNK':
            clinks.append(decode_clnk(payload))

    return {
        'ordinal': ordinal,
        'type': typ,
        'name': name,
        'package': package,
        'channels': channels,
        'links': links,
        'clinks': clinks,
        'chunkTags': chunk_tags,
    }


def load_lxob(path):
    raw = open(path, 'rb').read()
    if len(raw) < 12 or raw[:4] != b'FORM' or raw[8:12] != b'LXOB':
        raise ImportError_('not an LXOB file: %s' % path)
    end = 8 + struct.unpack('>I', raw[4:8])[0]
    if end > len(raw):
        raise ImportError_('truncated FORM (declares %d bytes)' % end)
    body = raw[12:end]

    chnm = []
    items = []
    layers = []
    layer = None
    for tag, o, e in iff(body, 0, len(body)):
        o_abs, e_abs = o + 12, e + 12
        payload = raw[o_abs:e_abs]
        if tag == b'CHNM':
            count = struct.unpack('>I', raw[o_abs:o_abs + 4])[0]
            p = o_abs + 4
            while p < e_abs and len(chnm) < count:
                name, p = cstr(raw, p, e_abs)
                chnm.append(name)
                p = pad_even(p)
        elif tag == b'ITEM':
            items.append(parse_item(raw, o_abs, e_abs, chnm))
        elif tag == b'LAYR':
            layer = parse_layer(payload)
            if layer is not None:
                layers.append(layer)
        elif layer is not None and tag == b'PNTS':
            layer['points'] = parse_points(payload)
        elif layer is not None and tag == b'POLS':
            layer['polyType'], layer['polygons'] = parse_polys(payload)
        elif layer is not None and tag == b'VMAP':
            vmap = parse_vmap(payload)
            if vmap is not None:
                layer['uvs'] = vmap['values']
                layer['uvName'] = vmap['name']
        elif layer is not None and tag == b'VMAD':
            vmad = parse_vmad(payload)
            if vmad is not None:
                layer['vmad'] = vmad
                layer['vmadName'] = vmad['name']
        elif layer is not None and tag == b'PTAG':
            ptag = parse_ptag(payload)
            if ptag is not None:
                layer['ptags'].append(ptag)
        elif layer is not None and tag == b'BBOX' and len(payload) >= 24:
            layer['bbox'] = list(struct.unpack('>6f', payload[:24]))
    return chnm, items, layers
