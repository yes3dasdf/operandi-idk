"""Source records -> native tetopath scene (design 46 section 7, P2).

This is the compiler half of the Host importer. It consumes the item records
from `lxob.load_lxob()` and emits native items, links, and the import report.

The source -> native catalogue is the reviewable status/provenance layer; the
translation tables here remain the executable mapping until P5's native layer
stack owns it.

`import_lxo.translate()` stays as a compatibility re-export.
"""

from __future__ import annotations

import math
import re


# ── value helpers ──────────────────────────────────────────────────────────

def chan_value(item, name, default=None):
    value = item['channels'].get(name)
    return default if value is None else value[1]


def chan_float(item, name, default):
    value = chan_value(item, name, default)
    if isinstance(value, (int, float)):
        return float(value)
    return float(default)


def chan_string(item, name, default):
    value = chan_value(item, name, default)
    return value if isinstance(value, str) else default


def chan_color(item, name, default):
    value = chan_value(item, name, None)
    if isinstance(value, (list, tuple)) and len(value) == 3:
        return [float(v) for v in value]
    if isinstance(value, (int, float)):
        return [float(value)] * 3
    return list(default)


def authored_color(item, name, default, tolerance=1e-3):
    """A color channel only when it differs from its kit default.

    Spectral's environment channels are authored on every Host environment item,
    including scenes that never touched Spectral: their defaults are a blue sky.
    Without this test an untouched default would always win over the user's
    actual Host environment material. An explicitly authored Spectral value wins.
    """
    if item is None or name not in item['channels']:
        return None
    color = chan_color(item, name, default)
    if all(abs(color[i] - float(default[i])) <= tolerance for i in range(3)):
        return None
    return color


def env_material_for(items, environment):
    """The envMaterial parented under the given environment item, if any."""
    for item in items:
        if item['type'] != 'envMaterial':
            continue
        for link in item.get('links', []):
            if link.get('name') == 'parent' and \
                    link.get('target') == environment['ordinal']:
                return item
    return None


def channel_number(item, name):
    value = chan_value(item, name, None)
    return float(value) if isinstance(value, (int, float)) else None


def chan_scalar(item, name, default):
    """The first component of a CHAN vec3, or a plain float/int value."""
    value = chan_value(item, name, None)
    if isinstance(value, (list, tuple)) and value:
        return float(value[0])
    if isinstance(value, (int, float)):
        return float(value)
    return float(default)


def chan_vec3(item, name, default):
    value = chan_value(item, name, None)
    if isinstance(value, (list, tuple)) and len(value) == 3:
        return [float(v) for v in value]
    if isinstance(value, (int, float)):
        return [float(value)] * 3
    return list(default)


def find_item(items, ordinal):
    for it in items:
        if it['ordinal'] == ordinal:
            return it
    return None


def links_from(item, link_name):
    return [c for c in item['clinks']
            if c['name'] == link_name and c['source'] == 'output']


def xfrm_item(items, kind, target_ordinal):
    """Find the translation/rotation/scale item whose xfrmCore link points at
    `target_ordinal`."""
    for it in items:
        if it['type'] != kind:
            continue
        for link in it['links']:
            if link['name'] == 'xfrmCore' and link['target'] == target_ordinal:
                return it
    return None


def euler_forward(rotation, order):
    """Host rotation item values are radians. The channel order string is the
    apply order (example1 uses zxy). Return the camera forward vector (the
    negative local Z axis)."""
    rx, ry, rz = rotation
    if order == 'zxy':
        matrix = mat_mul(mat_mul(rot_y(ry), rot_x(rx)), rot_z(rz))
    elif order == 'yxz':
        matrix = mat_mul(mat_mul(rot_z(rz), rot_x(rx)), rot_y(ry))
    elif order == 'zyx':
        matrix = mat_mul(mat_mul(rot_x(rx), rot_y(ry)), rot_z(rz))
    elif order == 'yzx':
        matrix = mat_mul(mat_mul(rot_x(rx), rot_z(rz)), rot_y(ry))
    elif order == 'xzy':
        matrix = mat_mul(mat_mul(rot_y(ry), rot_z(rz)), rot_x(rx))
    else:  # xyz
        matrix = mat_mul(mat_mul(rot_z(rz), rot_y(ry)), rot_x(rx))
    return mat_vec(matrix, [0.0, 0.0, -1.0])


def rot_x(a):
    c, s = math.cos(a), math.sin(a)
    return [[1, 0, 0], [0, c, -s], [0, s, c]]


def rot_y(a):
    c, s = math.cos(a), math.sin(a)
    return [[c, 0, s], [0, 1, 0], [-s, 0, c]]


def rot_z(a):
    c, s = math.cos(a), math.sin(a)
    return [[c, -s, 0], [s, c, 0], [0, 0, 1]]


def mat_mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)]
            for i in range(3)]


def mat_vec(m, v):
    return [sum(m[i][k] * v[k] for k in range(3)) for i in range(3)]


def add3(a, b):
    return [a[0] + b[0], a[1] + b[1], a[2] + b[2]]


def scale3(v, s):
    return [v[0] * s, v[1] * s, v[2] * s]


# ── native scene emission ──────────────────────────────────────────────────

def c_bool(v):
    return {'type': 'bool', 'v': bool(v)}


def c_int(v):
    return {'type': 'int', 'v': int(v)}


def c_float(v):
    return {'type': 'float', 'v': float(v)}


def c_string(v):
    return {'type': 'string', 'v': str(v)}


def c_color(v):
    return {'type': 'color', 'v': [float(v[0]), float(v[1]), float(v[2])]}


# ── native node translation ────────────────────────────────────────────────
# Only these source families have a native plan consumer. A family is
# translated with the channel table below; the input sets keep the importer
# from inventing links the plan would refuse.
NATIVE_NODE_TYPES = {
    'cmOctaneRgbSpectrum': 'TexConstant',
    'cmOctaneFloat': 'FloatValue',
    'cmOctaneTransformValue': 'TransformValue',
    'cmOctaneUvwProj': 'UvwProj',
    'cmOctaneTexScratches': 'TexScratches',
    'cmOctaneDisplacement': 'Displacement',
    'cmOctaneRoundEdges': 'RoundEdges',
}

NATIVE_NODE_INPUTS = {
    'cmOctaneTexScratches': {
        'texture', 'frequency', 'steps', 'transform', 'projection',
    },
    'cmOctaneDisplacement': {'texture', 'amount', 'zero'},
    'cmOctaneRoundEdges': {'radius', 'roundness'},
}

NATIVE_INPUT_CHANNELS = {
    'Material': {'albedo', 'roughness', 'specular', 'bump', 'normal',
                 'coatingBump', 'coatingNormal', 'displacement', 'roundEdges'},
    'TexScratches': {'texture', 'frequency', 'steps', 'transform',
                     'projection'},
    'Displacement': {'texture', 'amount', 'zero'},
    'RoundEdges': {'radius', 'roundness'},
}

# Material families that share the native `Material` consumer: Universal
# Material is the renderer-selected material; Standard Surface is the
# free-standing Spectral material graph that feeds ten RGB nodes. Both translate
# to `Material`; only the connected Universal Material is linked to the mesh
# (MATERIAL_LINK_CHANNELS holds the per-family channel map).

# Source channel -> native channel for material inputs. Universal Material
# spells its base color `albedo`; Standard Surface spells it `baseColor` and
# sends its other color inputs to the inert pins added for that family
# (docs/design/15 §3.2.1).
MATERIAL_LINK_CHANNELS = {
    'cmOctaneUniversalmat': {
        'albedo': 'albedo',
        'bump': 'bump',
        'normal': 'normal',
        'coatingBump': 'coatingBump',
        'coatingNormal': 'coatingNormal',
    },
    'cmOctaneMatStandardSurface': {
        'baseColor': 'albedo',
        'bump': 'bump',
        'normal': 'normal',
        'coatingBump': 'coatingBump',
        'coatingNormal': 'coatingNormal',
        'transmissionColor': 'sourceTransmissionColor',
        'sheenColor': 'sourceSheenColor',
        'coatingColor': 'coatingColor',
        'specularColor': 'specularColor',
        'scattering': 'scattering',
        'subsurfaceColor': 'subsurfaceColor',
        'radius': 'radius',
    },
}

# Native Material channels that are inline-only in this slice. The importer
# folds their linked values to the inline channel instead of emitting a link
# the plan would reject (docs/design/19 §4 N2).
MATERIAL_INLINE_ONLY_CHANNELS = {'emissionColor', 'emissionWeight'}

# Imported-only Material pins. Mirrors tetopath::is_inert_import_channel: the
# plan ignores them, the editor shows them read-only. The Standard Surface
# block covers its color inputs that have no native texture port.
MATERIAL_INERT_CHANNELS = {
    'filmwidth', 'filmIor', 'coatingColor',
    'transmissionType', 'metallicMode', 'sheenBrdf',
    'specularColor', 'emissionColor', 'emissionWeight', 'scattering',
    'subsurfaceColor', 'radius', 'sourceTransmissionColor',
    'sourceSheenColor',
}


def color_luminance(color):
    return 0.2126 * color[0] + 0.7152 * color[1] + 0.0722 * color[2]


def material_source_color(item, incoming, by_ordinal, channel, default):
    """Color for a material input, preferring a linked RGB over the inline val."""
    for source_ordinal in incoming.get((item['ordinal'], channel), []):
        source = by_ordinal.get(source_ordinal)
        if source is not None and source['type'] == 'cmOctaneRgbSpectrum':
            return chan_color(source, 'color', default)
    return chan_color(item, channel, default)


def standard_surface_channels(item, incoming, by_ordinal):
    """Map Spectral Standard Surface channels onto the native Material.

    Attribute meanings come from the Standard Surface block in
    `reference-renderer-symbols.csv` (base/Base weight, baseColor, roughness,
    specular/specularColor, transmission*, coating*, sheen*, emission*,
    subsurface*). The native Material has inline equivalents for the scalar
    surface weights and colors; the color links that have no native texture
    input are folded to those inline values and preserved as inert pins.
    """
    metallic = chan_float(item, 'metallic', 0.0)
    transmission = chan_float(item, 'transmission', 0.0)
    model = 'Metal' if metallic >= 0.5 else (
        'Specular' if transmission >= 0.5 else 'Diffuse')

    albedo = material_source_color(
        item, incoming, by_ordinal, 'baseColor', [1, 1, 1])
    transmission_color = material_source_color(
        item, incoming, by_ordinal, 'transmissionColor', [1, 1, 1])
    sheen_color = material_source_color(
        item, incoming, by_ordinal, 'sheenColor', [1, 1, 1])
    coating_color = material_source_color(
        item, incoming, by_ordinal, 'coatingColor', [1, 1, 1])
    coat_darkening = max(0.0, min(1.0, 1.0 - color_luminance(coating_color)))

    # Emission is inline-only in this slice (docs/design/19 §4 N2): fold a
    # linked RGB into the color channel and a linked float into the weight.
    # `emission` is the source's older weight spelling.
    emission_color = material_source_color(
        item, incoming, by_ordinal, 'emissionColor', [1, 1, 1])
    emission_weight = chan_float(
        item, 'emissionWeight', chan_float(item, 'emission', 0.0))

    # CSV: "Additional (positive or negative) roughness on top of specular
    # layer roughness." The native Material has one roughness scalar, so the
    # extra term is added and clamped to the plan's [0, 1] domain.
    roughness = chan_float(item, 'roughness',
                           chan_float(item, 'diffuseRoughness', 0.4))
    roughness = max(0.0, min(1.0, roughness +
                                chan_float(item, 'roughnessExtra', 0.0)))

    # CSV: "The dispersion coefficient, the meaning depends on the selected
    # dispersion mode." Abbe mode stores the Abbe number (V); Cauchy mode
    # stores B. A zero coefficient is "no dispersion", so the mode stays Off.
    dispersion_mode = chan_string(item, 'dispersionMode', 'Off').strip().lower()
    dispersion_coefficient = chan_float(item, 'dispersion_coefficient_B', 0.0)
    if dispersion_coefficient > 0.0 and dispersion_mode in ('abbenumber', 'abbe'):
        native_dispersion = ('Abbe', dispersion_coefficient)
    elif dispersion_coefficient > 0.0 and dispersion_mode in ('cauchy', 'cauchyb'):
        native_dispersion = ('Cauchy', dispersion_coefficient)
    else:
        native_dispersion = ('Off', 0.0)

    channels = {
        'model': c_string(model),
        'albedo': c_color(albedo),
        'roughness': c_float(roughness),
        'specular': c_float(chan_float(item, 'specular', 1.0)),
        'ior': c_float(chan_float(item, 'ior', 1.5)),
        'transmission': c_float(transmission),
        'transmissionColor': c_color(transmission_color),
        'transmissionDepth': c_float(chan_float(item, 'transmissionDepth', 0.0)),
        'fakeShadows': c_bool(chan_value(item, 'fake_shadows', 0)),
        'dispersionMode': c_string(native_dispersion[0]),
        'dispersion': c_float(native_dispersion[1]),
        'diffuseModel': c_string(
            'OrenNayar'
            if 'oren' in chan_string(item, 'diffuseBrdf', '').lower()
            else 'Lambert'),
        'sheen': c_float(chan_float(item, 'sheen', 0.0)),
        'sheenColor': c_color(sheen_color),
        'sheenRoughness': c_float(chan_float(item, 'sheenRoughness', 0.5)),
        'coat': c_float(chan_float(item, 'coating', 0.0)),
        'coatRoughness': c_float(chan_float(item, 'coatingRoughness', 0.0)),
        'coatIor': c_float(chan_float(item, 'coatingIor', 1.5)),
        'coatDarkening': c_float(coat_darkening),
        'bumpHeight': c_float(chan_float(item, 'bumpHeight', 0.0)),
        'emissionColor': c_color(emission_color),
        'emissionWeight': c_float(max(0.0, emission_weight)),
        # N3 opacity v1: constant coverage only. A linked opacity stays an
        # unsupported edge in the report; the native plan refuses it loudly.
        'opacity': c_float(max(0.0, min(1.0, chan_float(item, 'opacity', 1.0)))),
    }
    return channels


DISPLACEMENT_LODS = (256, 512, 1024, 2048, 4096, 8192, 16384)


def displacement_lod_value(value):
    """Parse the source's LOD token into the closed native enum.

    `example1.lxo` stores `a4096x4096`; the attribute contract also spells the
    enum `_4096`. Both collapse to the same integer. An unrecognised token
    returns None so the caller can report it instead of inventing a level.
    """
    if isinstance(value, (int, float)):
        lod = int(round(value))
        return lod if lod in DISPLACEMENT_LODS else None
    if not isinstance(value, str) or not value.strip():
        return None
    parts = re.findall(r'\d+', value)
    if not parts:
        return None
    lod = int(parts[0])
    return lod if lod in DISPLACEMENT_LODS else None


def native_node_channels(item):
    """Channels for a source node with a native consumer, or None.

    The names come from the fixture's LXOB channels (probed against
    `example1.lxo`) and the Spectral attribute evidence in
    `docs/design/15-lxo-node-import.md` §2.3: the source spells displacement's
    rest height `black_level`, round edges' radius/roundness with the
    `roundEdges` prefix, and scratches' layer count/rotation/seed as
    `layerCount`/`rotation`/`randomSeed`.
    """
    t = item['type']
    if t == 'cmOctaneRgbSpectrum':
        return {'value': c_color(chan_color(item, 'color', [0.8, 0.8, 0.8]))}
    if t == 'cmOctaneFloat':
        value = chan_value(item, 'float', None)
        if isinstance(value, (list, tuple)):
            value = value[0] if value else 0.0
        if not isinstance(value, (int, float)):
            value = chan_value(item, 'value', 0.0)
            if isinstance(value, (list, tuple)):
                value = value[0] if value else 0.0
        if not isinstance(value, (int, float)):
            value = 0.0
        return {'value': c_float(value)}
    if t == 'cmOctaneTransformValue':
        return {
            'scale': c_color(chan_vec3(item, 'scale', [1, 1, 1])),
            'translation': c_color(chan_vec3(item, 'translation', [0, 0, 0])),
            # Host stores this channel in degrees; the plan reads degrees.
            'rotation': c_color(chan_vec3(item, 'rotation', [0, 0, 0])),
            'order': c_string(chan_string(item, 'rotationOrder', 'XYZ').upper()),
        }
    if t == 'cmOctaneUvwProj':
        return {'uvSet': c_int(int(round(chan_float(item, 'uvSet', 1))))}
    if t == 'cmOctaneTexScratches':
        return {
            'layers': c_int(int(round(chan_float(item, 'layerCount', 4)))),
            'frequency': c_float(chan_float(item, 'frequency', 0.5)),
            'steps': c_float(chan_float(item, 'steps', 0.25)),
            'curvature': c_float(chan_float(item, 'curvature', 0.1)),
            'patternRotation': c_float(chan_float(item, 'rotation', 0.0)),
            'seed': c_int(int(round(chan_float(item, 'randomSeed', 0)))),
        }
    if t == 'cmOctaneDisplacement':
        channels = {
            'amount': c_float(chan_float(item, 'amount', 0.0)),
            'zero': c_float(chan_float(item, 'black_level', 0.5)),
            'direction': c_string(chan_string(
                item, 'displacementDirection', 'FollowVertexNormals')),
            # D3 — LOD/filter are sampling fields. Preserve the source filter
            # token and radius; the plan owns the closed-enum validation.
            'filter': c_string(chan_string(item, 'filterType', 'None') or 'None'),
            'filterRadius': c_float(chan_float(item, 'filtersize', 0.0)),
            # D8 — preserve the source system name. `High` is the only path
            # tetopath implements; `Normal` becomes a loud plan error.
            'system': c_string(chan_string(item, 'quality', 'High') or 'High'),
            'mapType': c_string(chan_string(
                item, 'displacementMapType', 'Height') or 'Height'),
            'clamp': c_bool(bool(chan_value(item, 'clamp', 0))),
        }
        lod = displacement_lod_value(chan_string(item, 'levelOfDetail', ''))
        if lod is not None:
            channels['lod'] = c_int(lod)
        return channels
    if t == 'cmOctaneRoundEdges':
        # The native node implements one shading-only mode. Preserve the
        # source mode on the node and record the simplification below.
        return {
            'radius': c_float(chan_float(item, 'roundEdgesRadius', 0.0)),
            'roundness': c_float(chan_float(
                item, 'roundEdgesCurvatureRoundness', 1.0)),
            'mode': c_string('Shading'),
            'sourceMode': c_string(chan_string(
                item, 'roundEdgesMode', 'Accurate')),
        }
    return None


class NativeScene:
    def __init__(self):
        self.items = []
        self.links = []
        self.next_id = 1
        self.item_ids = {}

    def add(self, lxo_ordinal, type_name, name, channels):
        item = {'id': self.next_id, 'name': name, 'type': type_name,
                'channels': channels}
        self.items.append(item)
        self.item_ids[lxo_ordinal] = self.next_id
        self.next_id += 1
        return item

    def link(self, source_ordinal, source_channel, target_ordinal, target_channel):
        if source_ordinal not in self.item_ids or target_ordinal not in self.item_ids:
            return False
        self.links.append({'from': {'node': self.item_ids[source_ordinal],
                                    'channel': source_channel},
                           'to': {'item': self.item_ids[target_ordinal],
                                  'channel': target_channel}})
        return True

    def to_json(self, source):
        return {
            'format': 'tetopath-scene',
            'version': 1,
            'source': {'file': source, 'importer': 'tetopath-import-lxo'},
            'items': self.items,
            'links': self.links,
        }


UNSUPPORTED_TYPES = {
    'mesh': 'mesh item has no matching document-level geometry layer',
    'areaLight': 'area lights are not implemented',
}

# Column the placeholder lands in on the native node canvas. Mirrors
# tetopath::family_name/column_for so the source graph keeps its flow.
PLACEHOLDER_ROLES = {
    'mesh': 'geometry',
    'areaLight': 'light',
    'environment': 'light',
    'camera': 'camera',
    'cmOctaneUniversalmat': 'material',
    'cmOctaneMatStandardSurface': 'material',
}


def placeholder_role(item):
    return PLACEHOLDER_ROLES.get(item['type'], 'texture')


def match_geometry_item(mesh_items, geometry):
    """Bind the document geometry layer to its mesh item.

    Order: item name == layer name, then the Spectral `oc_layerId` stamp. A
    scene imported from OBJ (or saved before the layer was renamed) stores
    the geometry in an unnamed LAYR: the mesh item carries the name ("Mesh")
    while the layer is '', so neither the name nor the layer id can match and
    the whole mesh went inert (test1.lxo 2026-11-16, shaderBall.lxo
    2026-11-25). The importer translates one document-level geometry layer by
    contract (`geometry_layer` picks it), so a lone mesh item adopts an
    unnamed layer. Returns (item or None, adopted_unnamed_layer)."""
    named = [it for it in mesh_items if it['name'] == geometry['name']]
    by_layer = [it for it in mesh_items
                if chan_value(it, 'oc_layerId') == geometry['index']]
    candidates = named or by_layer
    adopted = False
    if not candidates and not geometry['name'] and len(mesh_items) == 1:
        candidates = mesh_items
        adopted = True
    return (candidates[-1] if candidates else None), adopted


# LXO display names come from the authoring application and may carry vendor
# branding ("Octane Universal Material"). The importer keeps the file-format
# identifiers byte-for-byte (item types, package names, channel keys) but the
# native scene only shows the neutral product vocabulary.
DISPLAY_RENAMES = (
    ('Octane', 'Spectral'),
    ('Modo', 'Host'),
    ('C4D', 'Procedural'),
)


def sanitize_name(name):
    if not name:
        return name
    for vendor, neutral in DISPLAY_RENAMES:
        name = name.replace(vendor, neutral)
    return name


def translate(items, source, geometry=None, obj_name=None):
    # Names are presentation data, not compatibility identifiers: translate a
    # copy so links, report rows, and the native scene all agree on the clean
    # spelling without touching the source `.lxo`.
    items = [dict(it, name=sanitize_name(it.get('name'))) for it in items]
    if geometry is not None:
        geometry = dict(geometry, name=sanitize_name(geometry.get('name')))
    scene = NativeScene()
    report = {'translated': [], 'consumed': [], 'unsupported': [],
              'warnings': [], 'simplifications': []}
    # ordinal -> {item, reason, targets}; placeholders are created after every
    # active item so the translated document keeps its stable low ids.
    pending = {}

    def note_unsupported(ordinal, item, reason, target=None):
        entry = pending.get(ordinal)
        if entry is None:
            entry = {'item': item, 'reason': reason, 'targets': []}
            pending[ordinal] = entry
        if target and target not in entry['targets']:
            entry['targets'].append(target)

    by_ordinal = {it['ordinal']: it for it in items}

    # Node 61 is the connected Universal Material; item 44 is the renderer
    # wrapper that selects it (fdhf → Spectral Universal Material).
    material = None
    for it in items:
        if it['type'] == 'cmOctaneUniversalmat':
            material = it
            break

    # Build the incoming graph for the material by scanning every item's
    # chanLinks: source item → target item + target channel.
    incoming = {}
    for it in items:
        for cl in links_from(it, 'chanLinks'):
            incoming.setdefault((cl['target'], cl['channel']), []).append(it['ordinal'])

    material_channels = {}
    albedo_color = [0.8, 0.8, 0.8]
    if material is not None:
        m = material
        metallic = chan_float(m, 'metallic', 0.0)
        transmission = chan_float(m, 'transmission', 0.0)
        model = 'Metal' if metallic >= 0.5 else ('Specular' if transmission >= 0.5 else 'Diffuse')
        material_channels['model'] = c_string(model)
        material_channels['roughness'] = c_float(chan_float(m, 'roughness', 0.4))
        material_channels['specular'] = c_float(chan_float(m, 'specular', 1.0))
        material_channels['ior'] = c_float(chan_float(m, 'ior', 1.5))
        material_channels['transmission'] = c_float(transmission)
        material_channels['transmissionColor'] = c_color(chan_color(m, 'transmissionColor', [1, 1, 1]))
        material_channels['transmissionDepth'] = c_float(chan_float(m, 'transmissionDepth', 0.0))
        material_channels['fakeShadows'] = c_bool(chan_value(m, 'fake_shadows', 0))
        material_channels['dispersionMode'] = c_string('Off')
        diffuse = chan_string(m, 'diffuse', '').lower()
        material_channels['diffuseModel'] = c_string(
            'OrenNayar' if 'oren' in diffuse else 'Lambert')
        material_channels['sheen'] = c_float(chan_float(m, 'sheen', 0.0))
        material_channels['sheenColor'] = c_color(chan_color(m, 'sheenColor', [1, 1, 1]))
        material_channels['sheenRoughness'] = c_float(chan_float(m, 'sheenRoughness', 0.5))
        material_channels['coat'] = c_float(chan_float(m, 'coating', 0.0))
        material_channels['coatRoughness'] = c_float(chan_float(m, 'coatingRoughness', 0.0))
        material_channels['coatIor'] = c_float(chan_float(m, 'coatingIor', 1.5))
        material_channels['coatDarkening'] = c_float(0.0)
        material_channels['bumpHeight'] = c_float(
            chan_float(m, 'bumpHeight', 0.0))
        # N2 emission is inline-only in this slice (docs/design/19 §4):
        # fold a linked RGB to the color channel and the weight to a scalar.
        material_channels['emissionColor'] = c_color(material_source_color(
            m, incoming, by_ordinal, 'emissionColor', [1, 1, 1]))
        material_channels['emissionWeight'] = c_float(max(
            0.0, chan_float(m, 'emissionWeight', chan_float(m, 'emission', 0.0))))
        # N3 opacity v1: inline constant coverage (linked opacity is reported
        # as unsupported; the native plan refuses the link if it survives).
        material_channels['opacity'] = c_float(max(
            0.0, min(1.0, chan_float(m, 'opacity', 1.0))))

        # Inline albedo fallback: the linked RGB node supplies the real value,
        # but a native Material also needs a readable inline color.
        albedo_sources = incoming.get((m['ordinal'], 'albedo'), [])
        if albedo_sources:
            src = by_ordinal.get(albedo_sources[0])
            if src is not None and src['type'] == 'cmOctaneRgbSpectrum':
                albedo_color = chan_color(src, 'color', [0.8, 0.8, 0.8])
        else:
            albedo_color = chan_color(m, 'albedo', [0.8, 0.8, 0.8])
        material_channels['albedo'] = c_color(albedo_color)

        scene.add(m['ordinal'], 'Material', m['name'] or 'Spectral Universal Material',
                  material_channels)
        report['translated'].append({
            'lxoOrdinal': m['ordinal'], 'lxoType': m['type'],
            'name': m['name'], 'tetopathType': 'Material',
            'channels': sorted(material_channels),
        })

        # Supported texture link: RGB color → Material.albedo.
        for src_ordinal in albedo_sources:
            src = by_ordinal.get(src_ordinal)
            if src is None:
                continue
            if src['type'] == 'cmOctaneRgbSpectrum':
                value = chan_color(src, 'color', [0.8, 0.8, 0.8])
                scene.add(src['ordinal'], 'TexConstant',
                          src['name'] or 'RGB Color', {'value': c_color(value)})
                scene.link(src['ordinal'], 'output', m['ordinal'], 'albedo')
                report['translated'].append({
                    'lxoOrdinal': src['ordinal'], 'lxoType': src['type'],
                    'name': src['name'], 'tetopathType': 'TexConstant',
                    'channels': ['value'],
                })
            else:
                note_unsupported(src['ordinal'], src,
                                 'material.albedo source type is not translated',
                                 '%s.albedo' % m['name'])

        # Every other incoming material channel is either unsupported or has
        # no native consumer; report it instead of dropping it silently.
        supported_material_channels = {
            'albedo', 'roughness', 'specular', 'ior', 'transmission',
            'transmissionColor', 'transmissionDepth', 'fake_shadows',
            'sheen', 'sheenColor', 'sheenRoughness', 'coating',
            'coatingRoughness', 'coatingIor', 'diffuse', 'bumpHeight',
            'emission', 'emissionColor', 'emissionWeight',
        }
        for (target, channel), sources in sorted(incoming.items()):
            if target != m['ordinal'] or channel in (
                    'albedo', 'displacement', 'roundEdges', 'bump', 'normal',
                    'coatingBump', 'coatingNormal'):
                continue
            if channel in supported_material_channels:
                report['warnings'].append({
                    'lxoOrdinal': m['ordinal'],
                    'channel': channel,
                    'reason': 'native Material has no texture link for this channel '
                              '(inline value used)',
                })
            else:
                for src_ordinal in sources:
                    src = by_ordinal.get(src_ordinal)
                    note_unsupported(
                        src_ordinal, src,
                        UNSUPPORTED_TYPES.get(
                            src['type'] if src else '',
                            'material channel "%s" is not implemented' % channel),
                        '%s.%s' % (m['name'], channel))

    # ── kit-authored Tetopath materials ───────────────────────────────────
    # `material.tetopath` is this kit's own Shader Tree layer. Its channels
    # are already tetopath's native names, so they map 1:1. This runs beside
    # the Spectral Universal Material path above; a scene that has both keeps
    # the Spectral material as the active one (mesh binding happens later).
    tetopath_materials = []
    for m in items:
        if m['type'] != 'material.tetopath':
            continue
        authored_model = chan_string(m, 'materialModel', '')
        if authored_model not in ('Diffuse', 'Metal', 'Specular'):
            authored_model = (
                'Metal' if chan_float(m, 'metallic', 0.0) >= 0.5 else (
                    'Specular' if chan_float(m, 'transmission', 0.0) >= 0.5
                    else 'Diffuse'))
        tchannels = {
            'model': c_string(authored_model),
            'albedo': c_color(chan_color(m, 'albedo', [0.8, 0.8, 0.8])),
            'roughness': c_float(chan_float(m, 'roughness', 0.4)),
            'specular': c_float(chan_float(m, 'specular', 0.05)),
            'ior': c_float(chan_float(m, 'ior', 1.5)),
            'transmission': c_float(chan_float(m, 'transmission', 0.0)),
            'transmissionColor': c_color(
                chan_color(m, 'transmissionColor', [1, 1, 1])),
            'transmissionDepth': c_float(
                chan_float(m, 'transmissionDepth', 0.0)),
            'emissionColor': c_color(chan_color(m, 'emissionColor', [0, 0, 0])),
            'emissionWeight': c_float(chan_float(m, 'emissionWeight', 0.0)),
            'coat': c_float(chan_float(m, 'coat', 0.0)),
            'coatRoughness': c_float(chan_float(m, 'coatRoughness', 0.1)),
            'coatIor': c_float(chan_float(m, 'coatIOR', 1.5)),
            'coatDarkening': c_float(0.0),
            'sheen': c_float(chan_float(m, 'sheen', 0.0)),
            'sheenColor': c_color(chan_color(m, 'sheenColor', [1, 1, 1])),
            'sheenRoughness': c_float(chan_float(m, 'sheenRoughness', 0.5)),
            'dispersion': c_float(chan_float(m, 'dispersion', 0.0)),
            'dispersionMode': c_string(chan_string(m, 'dispersionMode', 'Off')),
            'dispersionScale': c_float(chan_float(m, 'dispersionScale', 1.0)),
            'opacity': c_float(max(0.0, min(1.0, chan_float(m, 'opacity', 1.0)))),
            'fakeShadows': c_bool(bool(chan_value(m, 'fakeShadows', 0))),
            'diffuseModel': c_string(
                'OrenNayar' if 'oren' in
                chan_string(m, 'diffuseModel', '').lower() else 'Lambert'),
        }
        scene.add(m['ordinal'], 'Material', m['name'] or 'Tetopath Material',
                  tchannels)
        tetopath_materials.append(m)
        report['translated'].append({
            'lxoOrdinal': m['ordinal'], 'lxoType': m['type'],
            'name': m['name'], 'tetopathType': 'Material',
            'channels': sorted(tchannels),
            'note': 'material.tetopath channels mapped to native Material 1:1',
        })

    # ── stock Host materials in a tagged scene ────────────────────────────
    # A scene with masks but no kit/Renderer material (shaderBall, stock Host
    # scenes) has its surface authored on `advancedMaterial` layers. Translate
    # their numeric channels; per-polygon tag coverage is still reported as a
    # binding simplification below.
    stock_materials = []
    if material is None and not tetopath_materials and any(
            it['type'] == 'mask' for it in items):
        for m in items:
            if m['type'] != 'advancedMaterial':
                continue
            diffuse = chan_color(m, 'diffCol', [0.8, 0.8, 0.8])
            amount = chan_float(m, 'diffAmt', 1.0)
            schannels = {
                'model': c_string('Diffuse'),
                'albedo': c_color([max(0.0, min(1.0, c * amount))
                                   for c in diffuse]),
                'roughness': c_float(chan_float(m, 'rough', 0.4)),
                'specular': c_float(chan_float(m, 'specAmt', 0.5)),
                'ior': c_float(chan_float(m, 'refIndex', 1.5)),
                'transmission': c_float(chan_float(m, 'tranAmt', 0.0)),
                'transmissionColor': c_color(
                    chan_color(m, 'tranCol', [1, 1, 1])),
                'emissionColor': c_color([0, 0, 0]),
                'emissionWeight': c_float(0.0),
                'opacity': c_float(1.0),
            }
            scene.add(m['ordinal'], 'Material',
                      m['name'] or 'Base Material', schannels)
            stock_materials.append(m)
            report['translated'].append({
                'lxoOrdinal': m['ordinal'], 'lxoType': m['type'],
                'name': m['name'], 'tetopathType': 'Material',
                'channels': sorted(schannels),
                'note': 'stock Host diffCol/diffAmt/rough/specAmt/refIndex/'
                        'tranAmt mapped to native Material',
            })
        if stock_materials:
            report['simplifications'].append({
                'lxoOrdinal': stock_materials[0]['ordinal'],
                'feature': 'advancedMaterial.tags',
                'reason': 'advancedMaterial numeric channels are translated; '
                          'per-polygon material-mask coverage is not decoded, '
                          'so one material binds the whole mesh',
            })

    # ── displacement / scratches / round-edges graph ──────────────────────
    # These nodes only become useful through a material channel. Translate the
    # source subtrees that actually feed Material.displacement / roundEdges,
    # then emit every edge whose two ends are native. Unsupported branches stay
    # placeholders for the census and the editor.
    native_types = {entry['lxoOrdinal']: entry['tetopathType']
                    for entry in report['translated']
                    if entry['lxoOrdinal'] is not None}

    def upstream_uv_set(ordinal, seen=None):
        """The UV set selected by a UvwProj anywhere in this node's upstream
        chain. The source carries the selection on the projection node, not on
        the displacement node; the native displacement node mirrors it so a
        chain that selects set 2 fails at plan time instead of silently using
        set 1."""
        if seen is None:
            seen = set()
        if ordinal in seen:
            return None
        seen.add(ordinal)
        for (target, _channel), sources in incoming.items():
            if target != ordinal:
                continue
            for source_ordinal in sources:
                source = by_ordinal.get(source_ordinal)
                if source is None:
                    continue
                if source['type'] == 'cmOctaneUvwProj':
                    return int(round(chan_float(source, 'uvSet', 1)))
                found = upstream_uv_set(source_ordinal, seen)
                if found is not None:
                    return found
        return None

    def add_native(item):
        ordinal = item['ordinal']
        if ordinal in scene.item_ids:
            return True
        node_type = NATIVE_NODE_TYPES.get(item['type'])
        channels = native_node_channels(item)
        if node_type is None or channels is None:
            return False
        if node_type == 'Displacement':
            uv_set = upstream_uv_set(ordinal)
            if uv_set is not None:
                channels['uvSet'] = c_int(uv_set)
        scene.add(ordinal, node_type, item['name'] or item['type'], channels)
        native_types[ordinal] = node_type
        report['translated'].append({
            'lxoOrdinal': ordinal, 'lxoType': item['type'],
            'name': item['name'], 'tetopathType': node_type,
            'channels': sorted(channels),
        })

        if node_type == 'TexScratches':
            report['simplifications'].append({
                'lxoOrdinal': ordinal,
                'feature': 'scratches',
                'reason': "TexScratches is tetopath's own layered-groove field; "
                          "it maps the source layer count, curl, rotation, "
                          "frequency, steps, seed, and scratch color, but it is "
                          "not a pixel-exact transcription of the Spectral pattern",
            })
        elif node_type == 'Displacement':
            # LOD/filter/quality are resolved sampling fields now. Keep the
            # honest caveat: tetopath samples the procedural texture directly
            # and does not build the source's internal displacement map.
            if any(chan_value(item, key) not in (None, 0, 0.0, '')
                   for key in ('filterType', 'levelOfDetail', 'filtersize')):
                report['simplifications'].append({
                    'lxoOrdinal': ordinal,
                    'feature': 'displacement.sampling',
                    'reason': 'source levelOfDetail/filterType/filtersize are '
                              'resolved as sampling fields (LOD bound plus a '
                              'post-sampling Gaussian approximation); the '
                              'native bake samples the procedural texture '
                              'directly and does not build an internal '
                              'displacement map',
                })
            lod_token = chan_string(item, 'levelOfDetail', '')
            if lod_token and 'lod' not in channels:
                report['warnings'].append({
                    'lxoOrdinal': ordinal,
                    'channel': 'levelOfDetail',
                    'reason': "source level of detail '%s' is not one of the "
                              "supported resolutions (256..16384); the native "
                              "plan will use direct sampling" % lod_token,
                })
            filter_token = chan_string(item, 'filterType', 'None')
            if filter_token.lower() not in ('', 'none', 'off', 'gaussian'):
                report['warnings'].append({
                    'lxoOrdinal': ordinal,
                    'channel': 'filterType',
                    'reason': "source filter '%s' is not implemented; the "
                              "native plan will reject it (None or Gaussian)"
                              % filter_token,
                })
            quality = chan_string(item, 'quality', 'High')
            if quality.lower() not in ('', 'high'):
                report['warnings'].append({
                    'lxoOrdinal': ordinal,
                    'channel': 'quality',
                    'reason': "source displacement quality '%s' is the legacy "
                              "image-only system; the native plan will reject "
                              "it and only accepts High" % quality,
                })
            map_type = chan_string(item, 'displacementMapType', 'Height')
            if map_type.lower() not in ('', 'height'):
                report['warnings'].append({
                    'lxoOrdinal': ordinal,
                    'channel': 'displacementMapType',
                    'reason': "source map type '%s' is not implemented; the "
                              "native plan will reject vector maps" % map_type,
                })
        elif node_type == 'RoundEdges':
            source_mode = chan_string(item, 'roundEdgesMode', 'Accurate')
            if source_mode.lower() != 'shading':
                report['simplifications'].append({
                    'lxoOrdinal': ordinal,
                    'feature': 'roundEdges.mode',
                    'reason': "source mode '%s' is approximated by tetopath's "
                              "shading-only edge rounding; positions and "
                              "silhouettes are unchanged" % source_mode,
                })
        elif node_type == 'TransformValue':
            order = chan_string(item, 'rotationOrder', 'XYZ').lower()
            rotation = chan_vec3(item, 'rotation', [0, 0, 0])
            if order != 'xyz' and any(abs(v) > 0.0 for v in rotation):
                report['warnings'].append({
                    'lxoOrdinal': ordinal,
                    'channel': 'rotationOrder',
                    'reason': "rotation order '%s' is not supported by the "
                              "native texture transform (XYZ only); the plan "
                              "will reject this node unless the rotation is "
                              "identity" % order.upper(),
                })
        elif node_type == 'UvwProj':
            uv_set = int(round(chan_float(item, 'uvSet', 1)))
            if uv_set != 1:
                report['warnings'].append({
                    'lxoOrdinal': ordinal,
                    'channel': 'uvSet',
                    'reason': 'UV set %d is not supported; tetopath meshes '
                              'carry one UV set' % uv_set,
                })
        return True

    translated_upstream = set()

    def translate_upstream(ordinal):
        item = by_ordinal.get(ordinal)
        if item is None or item['type'] not in NATIVE_NODE_TYPES:
            return
        if ordinal not in scene.item_ids and not add_native(item):
            return
        if ordinal in translated_upstream:
            return
        translated_upstream.add(ordinal)
        allowed = NATIVE_NODE_INPUTS.get(item['type'], set())
        for (target, channel), sources in incoming.items():
            if target != ordinal:
                continue
            if channel not in allowed:
                # The plan would reject this nested link; leave the source
                # node's story to the census instead of silently dropping it.
                for source_ordinal in sources:
                    source = by_ordinal.get(source_ordinal)
                    if source is not None:
                        note_unsupported(
                            source_ordinal, source,
                            'input "%s" has no native consumer' % channel,
                            '%s.%s' % (item['name'], channel))
                continue
            for source_ordinal in sources:
                translate_upstream(source_ordinal)

    material_channels_by_id = {}
    material_link_channels = {}
    if material is not None:
        material_channels_by_id[material['ordinal']] = material_channels
        material_link_channels[material['ordinal']] = \
            dict(MATERIAL_LINK_CHANNELS[material['type']])

    # ── Standard Surface material graph ───────────────────────────────────
    # The fixture carries a free-standing Spectral Standard Surface material
    # with ten RGB inputs. It is not the renderer-selected material (that is
    # the Universal Material linked to the mesh), but it is a real source
    # graph. Translate it to a native Material so its RGB nodes become native
    # too; the base-color link is evaluated, the other color links are folded
    # to inline values and preserved as inert pins (CSV evidence: Standard
    # Surface `baseColor`/`specularColor`/`transmissionColor`/... attributes).
    for m in items:
        if m['type'] != 'cmOctaneMatStandardSurface':
            continue
        channels = standard_surface_channels(m, incoming, by_ordinal)
        scene.add(m['ordinal'], 'Material',
                  m['name'] or 'Spectral Standard Surface Material', channels)
        native_types[m['ordinal']] = 'Material'
        material_channels_by_id[m['ordinal']] = channels
        material_link_channels[m['ordinal']] = \
            dict(MATERIAL_LINK_CHANNELS[m['type']])
        report['translated'].append({
            'lxoOrdinal': m['ordinal'], 'lxoType': m['type'],
            'name': m['name'], 'tetopathType': 'Material',
            'channels': sorted(channels),
            'note': 'free-standing material graph; baseColor -> albedo, '
                    'other color inputs folded to inline values',
        })

        # displacement/roundEdges and the bump/normal maps are native Material
        # inputs. Translate their subtrees like the Universal Material's chain
        # so an SS graph that uses them lands native instead of being reported
        # as blocked.
        for channel in ('displacement', 'roundEdges', 'bump', 'normal',
                        'coatingBump', 'coatingNormal'):
            for source_ordinal in incoming.get((m['ordinal'], channel), []):
                translate_upstream(source_ordinal)

        # Bring every direct RGB/Float input into the native graph. The
        # base-color link is the only one with a native texture consumer.
        for (target, channel), sources in sorted(incoming.items()):
            if target != m['ordinal']:
                continue
            for source_ordinal in sources:
                source = by_ordinal.get(source_ordinal)
                if source is None:
                    continue
                if source['type'] in NATIVE_NODE_TYPES:
                    add_native(source)
                else:
                    note_unsupported(
                        source_ordinal, source,
                        UNSUPPORTED_TYPES.get(
                            source['type'],
                            'material input "%s" is not implemented' % channel),
                        '%s.%s' % (m['name'], channel))
            if channel == 'baseColor':
                for source_ordinal in sources:
                    source = by_ordinal.get(source_ordinal)
                    if source is not None and \
                            source['type'] == 'cmOctaneRgbSpectrum':
                        scene.link(source_ordinal, 'output', m['ordinal'],
                                   'albedo')
            elif channel in MATERIAL_INERT_CHANNELS:
                channels.setdefault(channel, c_float(0.0))

        base_weight = chan_float(m, 'base', 1.0)
        # Source channels the mapping reads, plus the editor/UI channels that
        # carry no shading meaning. Everything else is named in the report so
        # a dropped source attribute is never invisible (doc 15 §3.2.1).
        consumed = {
            'base', 'baseColor', 'metallic', 'transmission', 'roughness',
            'roughnessExtra', 'diffuseRoughness', 'specular', 'ior',
            'transmissionDepth', 'fake_shadows', 'dispersionMode',
            'dispersion_coefficient_B', 'diffuseBrdf', 'sheen',
            'sheenRoughness', 'coating', 'coatingRoughness', 'coatingIor',
            'emission', 'emissionColor', 'emissionWeight', 'opacity',
            'displacement', 'roundEdges', 'bumpHeight',
            'draw', 'enable', 'output', 'priority', 'layer', 'medium',
            'scale', 'rotation', 'smooth', 'smoothShadowTerminator',
            'hasCaustics', 'refractionAlpha', 'customAov', 'customAovChannel',
            'anisotropyTexture',
        }
        consumed.update(MATERIAL_LINK_CHANNELS[m['type']])
        unmapped = sorted(set(m['channels']) - consumed)
        if (abs(base_weight - 1.0) > 1e-9 or
                any(target == m['ordinal'] and
                    channel not in ('baseColor', 'displacement', 'roundEdges',
                                    'bump', 'normal', 'coatingBump',
                                    'coatingNormal')
                    for (target, channel) in incoming)):
            reason = ('the native Material has no texture inputs for the '
                      'non-albedo Standard Surface color channels; their '
                      'linked RGB values are folded to the inline channels '
                      'where one exists and edges into the remaining inert '
                      'pins are preserved')
            if unmapped:
                reason += ('; source channels with no native consumer: %s'
                           % ', '.join(unmapped))
            report['simplifications'].append({
                'lxoOrdinal': m['ordinal'],
                'feature': 'standardSurface.inputs',
                'reason': reason,
            })
        elif unmapped:
            report['simplifications'].append({
                'lxoOrdinal': m['ordinal'],
                'feature': 'standardSurface.unmapped',
                'reason': 'source channels with no native consumer: %s'
                          % ', '.join(unmapped),
            })
        dispersion_mode_src = \
            chan_string(m, 'dispersionMode', 'Off').strip().lower()
        dispersion_coefficient = chan_float(m, 'dispersion_coefficient_B', 0.0)
        if dispersion_mode_src not in ('off', ''):
            if dispersion_coefficient <= 0.0:
                report['simplifications'].append({
                    'lxoOrdinal': m['ordinal'],
                    'feature': 'standardSurface.dispersion',
                    'reason': "source dispersion mode '%s' has no coefficient "
                              "in the fixture; native dispersion stays off"
                              % chan_string(m, 'dispersionMode', 'Off'),
                })
            elif dispersion_mode_src not in ('abbenumber', 'abbe',
                                             'cauchy', 'cauchyb'):
                report['simplifications'].append({
                    'lxoOrdinal': m['ordinal'],
                    'feature': 'standardSurface.dispersion',
                    'reason': "source dispersion mode '%s' is not mapped; "
                              "native dispersion stays off"
                              % chan_string(m, 'dispersionMode', 'Off'),
                })

    # Every RGB/Float constant is a native TexConstant/FloatValue, even when
    # the source graph does not route it into a translated material. Item 48
    # in the fixture is listed by the Standard Surface `channelItems` order
    # but has no `chanLink`, so it would otherwise stay a placeholder.
    for it in items:
        if it['type'] in ('cmOctaneRgbSpectrum', 'cmOctaneFloat'):
            add_native(it)

    if material is not None:
        for channel in ('displacement', 'roundEdges', 'bump', 'normal',
                        'coatingBump', 'coatingNormal'):
            for source_ordinal in incoming.get((material['ordinal'], channel), []):
                translate_upstream(source_ordinal)

    # Emit native-to-native edges. Channel names are identical on both sides
    # because the importer's channel tables above use the native names.
    def native_link_exists(source_id, target_id, channel):
        for link in scene.links:
            if (link['from']['node'] == source_id and
                    link['from']['channel'] == 'output' and
                    link['to']['item'] == target_id and
                    link['to']['channel'] == channel):
                return True
        return False

    for it in items:
        if it['ordinal'] not in scene.item_ids:
            continue
        for cl in links_from(it, 'chanLinks'):
            target_ordinal = cl['target']
            target_type = native_types.get(target_ordinal)
            if target_type is None:
                continue
            if cl['channel'] not in NATIVE_INPUT_CHANNELS.get(target_type, set()):
                continue
            source_id = scene.item_ids[it['ordinal']]
            target_id = scene.item_ids[target_ordinal]
            if not native_link_exists(source_id, target_id, cl['channel']):
                scene.link(it['ordinal'], 'output', target_ordinal, cl['channel'])

    # ── camera ────────────────────────────────────────────────────────────
    camera = next((it for it in items if it['type'] == 'camera'), None)
    if camera is not None:
        cam_ordinal = camera['ordinal']
        pos_item = xfrm_item(items, 'translation', cam_ordinal)
        rot_item = xfrm_item(items, 'rotation', cam_ordinal)
        scl_item = xfrm_item(items, 'scale', cam_ordinal)
        for consumed in (pos_item, rot_item, scl_item):
            if consumed is not None:
                report['consumed'].append({
                    'lxoOrdinal': consumed['ordinal'],
                    'lxoType': consumed['type'],
                    'name': consumed['name'],
                    'into': 'Camera',
                })
        position = chan_color(pos_item, 'pos', [0, 0, 0]) if pos_item else [0, 0, 0]
        rotation = chan_color(rot_item, 'rot', [0, 0, 0]) if rot_item else [0, 0, 0]
        order = chan_string(rot_item, 'rot', 'zxy') if rot_item else 'zxy'
        forward = euler_forward(rotation, order)
        focus = chan_float(camera, 'focusDist', 3.0)
        target = add3(position, scale3(forward, max(focus, 0.001)))

        focal_m = chan_float(camera, 'focalLen', 0.05)
        aperture_y = chan_float(camera, 'apertureY', 0.024)
        fov = 2.0 * math.atan(aperture_y / (2.0 * focal_m)) * 180.0 / math.pi
        dof = chan_value(camera, 'dof', 1)
        channels = {
            'position': c_color(position),
            'target': c_color(target),
            'fov': c_float(fov),
            'focalLength': c_float(focal_m * 1000.0),
            'filmWidth': c_float(chan_float(camera, 'apertureX', 0.036) * 1000.0),
            'fStop': c_float(chan_float(camera, 'fStop', 0.0) if dof else 0.0),
            'focusDistance': c_float(focus),
        }
        scene.add(cam_ordinal, 'Camera', camera['name'] or 'Camera', channels)
        report['translated'].append({
            'lxoOrdinal': cam_ordinal, 'lxoType': camera['type'],
            'name': camera['name'], 'tetopathType': 'Camera',
            'channels': sorted(channels),
            'note': 'target derived from the rotation item (order %s)' % order,
        })

    # ── environment ───────────────────────────────────────────────────────
    environment = next((it for it in items if it['type'] == 'environment'), None)
    if environment is not None:
        # Spectral's channels can be present even in a pure Host scene, at their
        # kit defaults. Values measured from a fresh Host 17.1 scene: the
        # ground default is the sRGB round-trip of (0.03, 0.13, 0.55), not the
        # round numbers.
        sky_default = [0.05, 0.3, 1.0]
        ground_default = [0.03192818, 0.1304338, 0.5572916]
        # The shader-tree map folds envMaterial into SkyLight, so the native
        # Host material is the source of truth whenever it is present. Spectral
        # channels only supply the sky when a scene has no envMaterial.
        env_mat = env_material_for(items, environment)
        sky = (None if env_mat is not None
               else authored_color(environment, 'oc_sky_color',
                                   sky_default))
        ground = (None if env_mat is not None
                  else authored_color(environment, 'oc_groundColor',
                                      ground_default))
        sky_source = 'oc_sky_color' if sky is not None else 'envMaterial.skyColor'
        ground_source = ('oc_groundColor' if ground is not None
                         else 'envMaterial.gndColor')

        if sky is None:
            # A grad4 material has sky/ground middle stops; older and simpler
            # fixtures only carry the zenith/nadir stops. Use whichever the
            # source actually authors, so the contract's zenColor->skyColor
            # case still maps while a real 4-stop gradient keeps its sky.
            sky_key = ('skyColor' if env_mat is not None and
                       'skyColor' in env_mat['channels'] else 'zenColor')
            sky = (chan_color(env_mat, sky_key, [0.2, 0.3, 0.5])
                   if env_mat is not None else list(sky_default))
            sky_source = ('envMaterial.' + sky_key if env_mat is not None
                          else 'oc_sky_color default')
        if ground is None:
            ground_key = ('gndColor' if env_mat is not None and
                          'gndColor' in env_mat['channels'] else 'nadColor')
            ground = (chan_color(env_mat, ground_key, [0.02, 0.02, 0.02])
                      if env_mat is not None else list(ground_default))
            ground_source = ('envMaterial.' + ground_key if env_mat is not None
                             else 'oc_groundColor default')

        intensity = chan_float(environment, 'radiance', 1.0)
        channels = {
            'skyColor': c_color(sky),
            'groundColor': c_color(ground),
            'intensity': c_float(intensity),
        }
        scene.add(environment['ordinal'], 'SkyLight',
                  environment['name'] or 'Environment', channels)
        report['translated'].append({
            'lxoOrdinal': environment['ordinal'], 'lxoType': environment['type'],
            'name': environment['name'], 'tetopathType': 'SkyLight',
            'channels': sorted(channels),
            'note': 'skyColor from %s, groundColor from %s; radiance is the '
                    'native Environment Intensity' % (sky_source, ground_source),
        })
        if env_mat is not None:
            report['consumed'].append({
                'lxoOrdinal': env_mat['ordinal'],
                'lxoType': env_mat['type'],
                'name': env_mat['name'],
                'into': 'SkyLight',
            })
            report['simplifications'].append({
                'lxoOrdinal': env_mat['ordinal'],
                'feature': 'envMaterial.gradient',
                'reason': 'Host grad4 zenith/nadir colors and skyExp/gndExp '
                          'have no SkyLight equivalent; the native skyColor '
                          'and gndColor stops drive the two sky lobes',
            })
        if any(key in environment['channels']
               for key in ('visCam', 'visInd', 'visRefl', 'visRefr')):
            report['simplifications'].append({
                'lxoOrdinal': environment['ordinal'],
                'feature': 'environment.visibility',
                'reason': 'Host Environment ray visibility flags are not '
                          'mapped; the translated environment illuminates '
                          'every ray class',
            })

    # ── geometry (document-level LXOB block → sidecar OBJ + MeshRef) ──────
    # The fixture's geometry is not in an ITEM chunk run. One layer named
    # "Cube" carries 8 points and 6 PSUB quads; the importer writes them as a
    # sidecar OBJ beside the .mrx and emits one native MeshRef. The second
    # Spectral mesh wrapper resolves to the same document layer, so it stays an
    # inert placeholder instead of drawing a coincident duplicate.
    geometry_item = None
    unnamed_layer_adopted = False
    if geometry is not None and geometry['points'] and geometry['polygons']:
        mesh_items = [it for it in items if it['type'] == 'mesh']
        geometry_item, unnamed_layer_adopted = match_geometry_item(
            mesh_items, geometry)
        if geometry_item is not None and obj_name:
            ordinal = geometry_item['ordinal']
            pos_item = xfrm_item(items, 'translation', ordinal)
            rot_item = xfrm_item(items, 'rotation', ordinal)
            scl_item = xfrm_item(items, 'scale', ordinal)
            for consumed in (pos_item, rot_item, scl_item):
                if consumed is not None:
                    report['consumed'].append({
                        'lxoOrdinal': consumed['ordinal'],
                        'lxoType': consumed['type'],
                        'name': consumed['name'],
                        'into': 'MeshRef',
                    })

            poly_type = geometry.get('polyType', '')
            refine = geometry.get('refineLevel', 0.0)
            # Two independent mesh-item switches decide how the bridge hands
            # the layer to the renderer (xrefs_lx.csv:2896/2898 and the UI
            # commands at 3172/3173):
            #   oc_loadCage   — send the control cage instead of the surface
            #   oc_octaneSubd — additionally subdivide inside Spectral
            # The fixture has both at 0, so the surface is the LAYR level.
            load_cage = bool(chan_value(geometry_item, 'oc_loadCage', 0))
            render_subd = bool(chan_value(geometry_item, 'oc_octaneSubd', 0))
            subdivision = 0
            level_source = 'none'
            if poly_type == 'PSUB':
                if load_cage:
                    # The item explicitly asks for the cage: level 0 matches
                    # the reference instead of evaluating the limit surface.
                    level_source = 'oc_loadCage (control cage)'
                else:
                    # LAYR stores the level Host freezes the cage at. The
                    # native plan caps it at 8; the fixture carries 2.0.
                    subdivision = max(0, min(8, int(round(refine))))
                    level_source = 'LAYR refinement %g' % refine
            elif poly_type == 'SUBD':
                report['warnings'].append({
                    'reason': 'layer "%s" uses SUBD, not the Catmull-Clark '
                              'PSUB variant; the control cage is emitted '
                              'without subdivision' % geometry['name'],
                })
            if render_subd:
                # Spectral's own subdivision is a render-time refinement. The
                # native channel asks the plan to refine to the kernel ceiling;
                # the bake evaluates it uniformly, not adaptively.
                report['simplifications'].append({
                    'lxoOrdinal': geometry_item['ordinal'],
                    'feature': 'subdivision.renderTime',
                    'reason': "mesh item enables Spectral render-time "
                              "subdivision (oc_octaneSubd); the native bake "
                              "evaluates a uniform Catmull-Clark refinement "
                              "to the kernel's maxSubdivisionLevel (at most "
                              "level 8), not the reference's adaptive "
                              "refinement",
                })

            channels = {
                'meshFile': c_string(obj_name),
                # A Catmull-Clark limit surface is smooth; the cage fallback
                # stays faceted.
                'smoothShading': c_bool(subdivision > 0),
            }
            if poly_type == 'PSUB':
                channels['subdivisionLevel'] = c_int(subdivision)
                if render_subd:
                    # The plan refines to KernelSettings.maxSubdivisionLevel.
                    channels['renderSubdivision'] = c_bool(True)
            if pos_item is not None:
                channels['position'] = c_color(
                    chan_color(pos_item, 'pos', [0, 0, 0]))
            if rot_item is not None:
                # LXOB stores radians; MeshRef stores degrees. The source order
                # ('zxy' here) is applied as the native fixed order — identity
                # in the fixture, recorded for non-identity placements.
                rotation = chan_color(rot_item, 'rot', [0, 0, 0])
                rotation_deg = [v * 180.0 / math.pi for v in rotation]
                if unnamed_layer_adopted:
                    # An unnamed LAYR carries no authored axis metadata, and
                    # the Host export writes its cage with the opposite Z
                    # facing compared with a named layer. A half turn about Y
                    # puts the authored front towards the camera while keeping
                    # Y up; named layers keep their authored rotation verbatim.
                    rotation_deg[1] += 180.0
                channels['rotation'] = c_color(rotation_deg)
            if scl_item is not None:
                channels['scale'] = c_color(
                    chan_color(scl_item, 'scl', [1, 1, 1]))

            scene.add(ordinal, 'MeshRef',
                      geometry_item['name'] or geometry['name'] or 'Mesh',
                      channels)
            report['translated'].append({
                'lxoOrdinal': ordinal, 'lxoType': geometry_item['type'],
                'name': geometry_item['name'], 'tetopathType': 'MeshRef',
                'channels': sorted(channels),
                'note': 'document-level geometry%s -> sidecar %s' % (
                    ' (unnamed layer adopted by the sole mesh item; '
                    '180 deg Y turn applied)' if unnamed_layer_adopted else '',
                    obj_name),
            })
            if material is not None:
                scene.link(material['ordinal'], 'output', ordinal, 'material')

            report['geometry'] = {
                'layer': geometry['name'],
                'layerIndex': geometry['index'],
                'points': len(geometry['points']),
                'polygons': len(geometry['polygons']),
                'polygonType': poly_type,
                'refineLevel': refine,
                'subdivisionLevel': subdivision,
                'renderSubdivision': render_subd,
                'loadCage': load_cage,
                'uvMap': geometry['uvName'],
                'vmadOverrides': len((geometry.get('vmad') or {}).get(
                    'values', {})),
                'obj': obj_name,
                'bbox': geometry['bbox'],
                'simplifications': [
                    'the native plan fan-triangulates the subdivided quads '
                    'for the BVH',
                    'crease/edge-weight maps (VMED/SUBV) are not decoded; the '
                    'standard Catmull-Clark boundary rule is used',
                    'PTAG material/part assignment is ignored; the graph '
                    'material link supplies the material',
                ],
            }
            if poly_type == 'PSUB':
                report['geometry']['subdivision'] = {
                    'algorithm': 'Catmull-Clark',
                    'level': subdivision,
                    'levelSource': level_source,
                    'loadCage': load_cage,
                    'renderTimeSubdivision': render_subd,
                    'renderSubdivision': render_subd,
                }
        else:
            report['warnings'].append({
                'reason': 'geometry layer "%s" has no matching mesh item'
                          % geometry['name'],
            })

    # ── kit override chains + kit material binding ───────────────────────
    # The Schematic stores the override chain as chanLinks edges on the
    # source item: Base.output -> Override.material -> ...
    chain_sources = {}
    for source_item in items:
        for cl in source_item['clinks']:
            if cl['name'] == 'chanLinks' and cl.get('source') == 'output':
                chain_sources[(cl['target'], cl['channel'])] = source_item['ordinal']

    override_items = [it for it in items if it['type'] == 'tetopath.override']
    material_pool = tetopath_materials or stock_materials
    if material_pool and material is None:
        # The exporter does not preserve the mask's ptag name, so the binding
        # is a documented shortcut: authored material order against authored
        # geometry-layer order. When only one geometry layer survived (the
        # importer emits one layer per scene), prefer the base of the authored
        # override chain so that the cog actually affects the visible mesh.
        mesh_refs = [row['lxoOrdinal'] for row in report['translated']
                     if row['tetopathType'] == 'MeshRef']
        override_ordinals = {ov['ordinal'] for ov in override_items}
        chain_bases = [source for (target, channel), source
                       in chain_sources.items()
                       if target in override_ordinals and channel == 'material']
        for index, ordinal in enumerate(mesh_refs):
            if len(mesh_refs) == 1 and chain_bases:
                base_ordinal = chain_bases[0]
            else:
                base = material_pool[min(index, len(material_pool) - 1)]
                base_ordinal = base['ordinal']
            target_id = scene.item_ids.get(ordinal)
            scene.links = [link for link in scene.links
                           if not (link['to']['item'] == target_id and
                                   link['to']['channel'] == 'material')]
            scene.link(base_ordinal, 'output', ordinal, 'material')
        report['simplifications'].append({
            'lxoOrdinal': material_pool[0]['ordinal'],
            'feature': 'materialTag.binding',
            'reason': 'exported masks do not carry the ptag name; kit '
                      'materials bind by authored order, or to the override '
                      'chain base when a single layer survived',
        })


    chain_links = []

    for override_item in override_items:
        ochannels = {'enabled': c_bool(bool(chan_value(
            override_item, 'enabled', 1)))}
        if bool(chan_value(override_item, 'authorAlbedo', 0)):
            ochannels['albedo'] = c_color(chan_color(
                override_item, 'albedo', [1, 1, 1]))
        if bool(chan_value(override_item, 'authorRoughness', 0)):
            ochannels['roughness'] = c_float(chan_float(
                override_item, 'roughness', 0.4))
        if bool(chan_value(override_item, 'authorSpecular', 0)):
            ochannels['specular'] = c_float(chan_float(
                override_item, 'specular', 0.05))
        if bool(chan_value(override_item, 'authorModel', 0)):
            ochannels['model'] = c_string(chan_string(
                override_item, 'model', 'Diffuse'))
        if bool(chan_value(override_item, 'authorFakeShadows', 0)):
            ochannels['fakeShadows'] = c_bool(bool(chan_value(
                override_item, 'fakeShadows', 0)))
        scene.add(override_item['ordinal'], 'MaterialOverride',
                  override_item['name'] or 'Tetopath Override', ochannels)
        report['translated'].append({
            'lxoOrdinal': override_item['ordinal'],
            'lxoType': override_item['type'],
            'name': override_item['name'],
            'tetopathType': 'MaterialOverride',
            'channels': sorted(ochannels),
            'note': 'only author-flagged channels replace the base',
        })
        base_ordinal = chain_sources.get((override_item['ordinal'], 'material'))
        if base_ordinal is None:
            report['warnings'].append({
                'lxoOrdinal': override_item['ordinal'],
                'reason': 'tetopath.override has no chain link; it is emitted '
                          'but left unlinked',
            })
            continue
        scene.link(base_ordinal, 'output', override_item['ordinal'], 'material')
        chain_links.append((base_ordinal, override_item['ordinal']))

    # Rewire surface links only. The chain edges above also target
    # `material`, so they must not be mistaken for MeshRef bindings.
    override_ids = {scene.item_ids.get(it['ordinal']) for it in override_items}
    for base_ordinal, terminal_ordinal in chain_links:
        base_id = scene.item_ids.get(base_ordinal)
        terminal_id = scene.item_ids.get(terminal_ordinal)
        for link in scene.links:
            if (link['to']['channel'] == 'material' and
                    link['from']['node'] == base_id and
                    link['to']['item'] not in override_ids):
                link['from']['node'] = terminal_id

    # ── kernel ────────────────────────────────────────────────────────────
    # polyRender is the Spectral render kernel. Its `oc_MaxsubdLevel` channel is
    # the authored render-time subdivision ceiling (Spectral `P_MAX_SUBD_LEVEL`;
    # xrefs_lx.csv also spells the Host channel `mesh.psubSubdiv`).
    render_item = next((it for it in items if it['type'] == 'polyRender'),
                       None)
    max_subd = 0
    if render_item is not None:
        max_subd = max(0, min(16, int(round(chan_float(
            render_item, 'oc_MaxsubdLevel', 0)))))
    kernel_channels = {
        'mode': c_string('PathTracer'),
        'resolution': c_string('0x0'),
        'maxDepth': c_int(2),
        'spp': c_int(0),
        'giClamp': c_bool(False),
    }
    if render_item is not None:
        kernel_channels['maxSubdivisionLevel'] = c_int(max_subd)
    scene.add(0, 'KernelSettings', 'kernelSettings', kernel_channels)
    report['translated'].append({
        'lxoOrdinal': None, 'lxoType': 'default',
        'name': 'kernelSettings', 'tetopathType': 'KernelSettings',
        'channels': sorted(kernel_channels),
        'note': 'transport defaults; maxSubdivisionLevel is the ceiling '
                'consumed by MeshRef.renderSubdivision',
    })

    # ── census / unsupported nodes ────────────────────────────────────────
    # Only renderer-relevant families are reported. Schematic nodes, folders,
    # render outputs, and transform items are UI/plumbing; their story is told
    # through the object or feature they belong to.
    translated_ordinals = {entry['lxoOrdinal'] for entry in report['translated']}
    consumed_ordinals = {entry['lxoOrdinal'] for entry in report['consumed']}
    ui_types = {
        'group', 'scene', 'schmNode', 'shaderFolder', 'advancedMaterial',
        'renderOutput', 'polyRender', 'lightMaterial', 'envMaterial',
        'material.octaneRenderer', 'defaultShader', 'mask', 'translation',
        'rotation', 'scale',
    }
    for it in items:
        ordinal = it['ordinal']
        if ordinal in translated_ordinals or ordinal in consumed_ordinals:
            continue
        if it['type'] in ui_types:
            continue
        reason = UNSUPPORTED_TYPES.get(it['type'])
        if (it['type'] == 'mesh' and geometry_item is not None
                and it['ordinal'] != geometry_item['ordinal']):
            reason = ('second Spectral mesh wrapper for document layer "%s"; '
                      'geometry is emitted once on "%s"'
                      % (geometry['name'], geometry_item['name']))
        if reason is None:
            if it['type'] in ('cmOctaneRgbSpectrum', 'cmOctaneFloat'):
                reason = 'not connected to a translated material channel'
            else:
                reason = 'node family is not translated'
        note_unsupported(ordinal, it, reason)

    # ── inert placeholders ────────────────────────────────────────────────
    # Every unsupported item becomes a real native graph node. `active` is
    # false, the renderer never looks at SourceNode, and the report keeps the
    # reason. This is deliberately not an approximation: no shading behaviour
    # is invented, only the source topology is preserved.
    placeholder_channels = {}
    placeholder_ids = {}
    for ordinal in sorted(pending):
        if ordinal in translated_ordinals:
            continue
        entry = pending[ordinal]
        it = entry['item']
        channels = {
            'sourceType': c_string(it['type']),
            'sourceOrdinal': c_int(ordinal),
            'sourceRole': c_string(placeholder_role(it)),
            'sourceChannelCount': c_int(len(it['channels'])),
            'active': c_bool(False),
        }
        if it.get('package'):
            channels['sourcePackage'] = c_string(it['package'])
        name = it['name'] or '%s #%d' % (it['type'], ordinal)
        node = scene.add(ordinal, 'SourceNode', name, channels)
        placeholder_channels[ordinal] = channels
        placeholder_ids[ordinal] = node['id']
        out_entry = {
            'lxoOrdinal': ordinal,
            'lxoType': it['type'],
            'name': it['name'],
            'reason': entry['reason'],
            'status': 'placeholder',
            'nativeItem': node['id'],
        }
        if entry['targets']:
            out_entry['target'] = ', '.join(entry['targets'])
        report['unsupported'].append(out_entry)

    # ── preserved graph edges ─────────────────────────────────────────────
    # Renderer edges (`chanLinks` from `output`) are kept whenever both ends
    # have a native node. A target channel the plan does not evaluate yet gets
    # a neutral inert channel so the link is legal and visible in the canvas.
    existing_edges = {
        (link['from']['node'], link['from']['channel'],
         link['to']['item'], link['to']['channel'])
        for link in scene.links
    }

    def preserve_link(source_ordinal, target_ordinal, channel):
        if not channel or source_ordinal == target_ordinal:
            return
        src_id = scene.item_ids.get(source_ordinal)
        dst_id = scene.item_ids.get(target_ordinal)
        if src_id is None or dst_id is None:
            return
        channels = material_channels_by_id.get(target_ordinal)
        if channels is not None:
            channel = material_link_channels.get(
                target_ordinal, {}).get(channel, channel)
            if channel in MATERIAL_INLINE_ONLY_CHANNELS:
                return
            if channel not in channels:
                if channel in MATERIAL_INERT_CHANNELS:
                    channels[channel] = c_float(0.0)
                else:
                    return
        elif target_ordinal in placeholder_channels:
            if channel not in placeholder_channels[target_ordinal]:
                placeholder_channels[target_ordinal][channel] = c_float(0.0)
        else:
            return
        key = (src_id, 'output', dst_id, channel)
        if key in existing_edges:
            return
        if scene.link(source_ordinal, 'output', target_ordinal, channel):
            existing_edges.add(key)

    for it in items:
        for cl in it['clinks']:
            if cl['name'] == 'chanLinks' and cl['source'] == 'output':
                preserve_link(it['ordinal'], cl['target'], cl['channel'])

    report['summary'] = {
        'itemsTotal': len(items),
        'translatedItems': len([e for e in report['translated'] if e['lxoOrdinal'] is not None]),
        'consumedItems': len(report['consumed']),
        'nativeItems': len(scene.items),
        'nativeLinks': len(scene.links),
        'placeholderItems': len(report['unsupported']),
        'unsupportedItems': len(report['unsupported']),
        'warnings': len(report['warnings']),
        'simplifications': len(report['simplifications']),
    }
    return scene.to_json(source), report
