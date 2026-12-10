#!/usr/bin/env python3
"""tetopath shader-library importer — Spectral ORBX/OCS2 material graphs.

An `.orbx` package carries a contiguous OCS2 XML graph. Besides the scene,
that graph usually contains a set of standalone material graphs (the shader
library). This tool extracts each graph that owns a `Material out` node and
translates the reachable nodes into a tetopath material subgraph:

  Universal / Diffuse / Specular material  → Material
  RGB / float / int / bool / enum          → inline channel value
  RGB image / greyscale image              → TexImage (or a constant fallback)
  Noise texture                            → TexNoise
  Turbulence texture                       → TexNoise (approximation)
  Gradient texture                         → its input texture, or a constant
  Multiply / Mix / Invert                  → first usable input, or a constant
  Falloff / Saw wave / Dirt / Emission     → constant fallback

The result is one JSON file per source package under `library/`. Entries keep
local item ids (root Material is id 1) plus a `report` that names every
approximation and unsupported source node. Nothing is dropped silently.

Asset policy: images embedded in an `.orbx` are not decoded here (the package
is a vendor binary archive). `--assets constant` (default) folds image
textures to representative constants so every entry is renderable; the
source path is recorded under `unresolvedAssets`. `--assets reference` keeps
`TexImage.file` pointing at the source path so a later asset-extraction layer
can resolve it.

Usage:
  tools/import_shader_library.py example2.orbx
  tools/import_shader_library.py example2.orbx --assets reference
  tools/import_shader_library.py example2.orbx --merge --list
  tools/import_shader_library.py --list library/example2.json
"""
import json
import os
import sys
from xml.etree import ElementTree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from import_orbx import carve_ocs2  # noqa: E402

LIBRARY_FORMAT = 'tetopath-material-library'
LIBRARY_VERSION = 1
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Descriptive names for the OCS2 numeric node types we encounter. These are
# tetopath labels, not vendor identifiers; unknown types stay numeric.
TYPE_NAMES = {
    '3': 'Group',
    '6': 'Float',
    '9': 'Int',
    '11': 'Bool',
    '12': 'Aspect',
    '13': 'Camera',
    '15': 'Imager',
    '16': 'UniversalMaterial',
    '17': 'DiffuseMaterial',
    '18': 'SpecularMaterial',
    '19': 'MixMaterial',
    '22': 'TurbulenceTexture',
    '24': 'Kernel',
    '25': 'PathTracingKernel',
    '31': 'FloatValue',
    '33': 'RGBColor',
    '34': 'RGBImage',
    '36': 'GreyImage',
    '37': 'TextureEnvironment',
    '38': 'MixTexture',
    '39': 'MultiplyTexture',
    '42': 'SawWaveTexture',
    '46': 'InvertTexture',
    '49': 'GradientTexture',
    '50': 'FalloffMap',
    '54': 'TextureEmission',
    '56': 'RenderTarget',
    '57': 'Enum',
    '59': 'ScatteringMedium',
    '60': 'PhaseFunction',
    '61': 'PostProcessing',
    '63': 'DirtTexture',
    '67': 'TransformValue',
    '70': 'ProjectSettings',
    '75': 'XYZToUVW',
    '78': 'UVProjection',
    '86': 'RenderPasses',
    '87': 'NoiseTexture',
    '90': 'Visibility',
    '99': 'Animation',
    '100': 'FilmSettings',
    '30005': 'TextureOut',
    '30007': 'MaterialOut',
    '30009': 'EnvironmentOut',
}

MATERIAL_TYPES = {'16', '17', '18'}
CONSTANT_TYPES = {'6', '9', '11', '31', '33', '57'}


def type_name(type_id):
    return TYPE_NAMES.get(type_id, 'Type' + str(type_id))


def ch_float(value):
    return {'type': 'float', 'v': float(value)}


def ch_color(value):
    return {'type': 'color', 'v': [float(value[0]), float(value[1]),
                                   float(value[2])]}


def ch_bool(value):
    return {'type': 'bool', 'v': bool(value)}


def ch_int(value):
    return {'type': 'int', 'v': int(value)}


def ch_string(value):
    return {'type': 'string', 'v': str(value)}


def luminance(color):
    return 0.2126 * color[0] + 0.7152 * color[1] + 0.0722 * color[2]


def saturation(color):
    return max(color) - min(color)


def as_color(value, default=(0.8, 0.8, 0.8)):
    """Coerce a scalar/color constant to an RGB triple."""
    if isinstance(value, (list, tuple)):
        if len(value) >= 3:
            return [float(value[0]), float(value[1]), float(value[2])]
        if len(value) == 1:
            return [float(value[0])] * 3
    if isinstance(value, (int, float)):
        return [float(value)] * 3
    return list(default)


def as_scalar(value, default=0.0):
    if isinstance(value, (list, tuple)):
        return float(value[0]) if value else float(default)
    if isinstance(value, (int, float)):
        return float(value)
    return float(default)


class Resolved:
    """One material/texture input: a constant, a native texture, or nothing."""

    __slots__ = ('kind', 'value', 'item')

    def __init__(self, kind, value=None, item=None):
        self.kind = kind  # color | scalar | bool | texture | unsupported
        self.value = value
        self.item = item


class Translator:
    """Translate one OCS2 material graph into a tetopath subgraph."""

    def __init__(self, graph, source_file, asset_mode='constant'):
        self.graph = graph
        self.graph_name = graph.get('name') or ('graph ' + str(graph.get('id')))
        self.source_file = source_file
        self.asset_mode = asset_mode
        self.by_id = {n.get('id'): n for n in graph.iter('node')}
        self.items = []
        self.links = []
        self.next_id = 1
        self.memo = {}
        self.report = {
            'translated': [],
            'approximations': [],
            'unsupported': [],
            'unresolvedAssets': [],
        }

    # ── graph primitives ───────────────────────────────────────────────────

    def pin_source(self, node, pin_name):
        """Resolve a pin to its inline child node or its `connect` target."""
        for pin in node.findall('pin'):
            if pin.get('name') != pin_name:
                continue
            connect = pin.get('connect')
            if connect:
                return self.by_id.get(connect)
            kids = pin.findall('node')
            if kids:
                return kids[0]
            return None
        return None

    def attr(self, node, name, default=None):
        if node is None:
            return default
        for a in node.findall('attr'):
            if a.get('name') != name:
                continue
            text = (a.text or '').strip()
            kind = a.get('type')
            try:
                if kind == '1':
                    return int(text) if text else 0
                if kind == '2':
                    return float(text) if text else 0.0
                if kind in ('3', '11'):
                    return text
                if kind == '4':
                    parts = [int(x) for x in text.split()]
                    return parts[0] if len(parts) == 1 else parts
                if kind == '6':
                    return float(text) if text else 0.0
                if kind == '8':
                    parts = [float(x) for x in text.split()]
                    return parts if len(parts) >= 3 else 0.0
            except ValueError:
                return default
            return text
        return default

    def node_value(self, node, default=0.0):
        return self.attr(node, 'value', default)

    def first_number(self, node, default=0.0):
        return as_scalar(self.node_value(node, default), default)

    def node_color(self, node, default=(1, 1, 1)):
        return as_color(self.node_value(node, list(default)), default)

    def note(self, bucket, node, feature, reason):
        entry = {
            'sourceNode': node.get('id') if node is not None else None,
            'sourceType': type_name(node.get('type')) if node is not None else '',
            'name': node.get('name') if node is not None else '',
            'feature': feature,
            'reason': reason,
        }
        self.report[bucket].append(entry)

    # ── native item helpers ────────────────────────────────────────────────

    def add_item(self, type_name_, name, channels):
        item = {
            'id': self.next_id,
            'name': name or type_name_,
            'type': type_name_,
            'channels': channels,
        }
        self.items.append(item)
        self.next_id += 1
        return item['id']

    def link(self, source_id, target_id, channel):
        self.links.append({
            'from': {'node': source_id, 'channel': 'output'},
            'to': {'item': target_id, 'channel': channel},
        })

    def mark_translated(self, node, native_type, channels):
        self.report['translated'].append({
            'sourceNode': node.get('id'),
            'sourceType': type_name(node.get('type')),
            'name': node.get('name') or '',
            'nativeType': native_type,
            'channels': sorted(channels),
        })

    # ── transforms / projection ────────────────────────────────────────────

    def transform(self, node):
        src = self.pin_source(node, 'transform')
        if src is not None and src.get('type') == '67':
            scale = self.attr(src, 'scale', [1, 1, 1])
            offset = self.attr(src, 'translation', [0, 0, 0])
            rotation = self.attr(src, 'rotation', [0, 0, 0])
            order = str(self.attr(src, 'rotationOrder', 2))
            if order not in ('0', '2', 'XYZ'):
                self.note('approximations', src, 'transform.rotationOrder',
                          'rotation order %s is applied as XYZ' % order)
            return {
                'scale': as_color(scale, (1, 1, 1)),
                'offset': as_color(offset, (0, 0, 0)),
                'rotation': as_color(rotation, (0, 0, 0)),
            }
        return {'scale': [1, 1, 1], 'offset': [0, 0, 0],
                'rotation': [0, 0, 0]}

    def projection(self, node, hint=''):
        # B3 detail maps are tangent-space and therefore must sample UVs. A
        # source node without a projection pin uses the source default, which
        # for detail maps is UV; an explicit object/XYZ projection is folded to
        # UV and reported (there is no native object-space detail path).
        src = self.pin_source(node, 'projection')
        force_uv = hint in ('bump', 'normal')
        if src is None:
            return 'UV' if force_uv else 'Object'
        if src.get('type') == '78':
            return 'UV'
        if src.get('type') == '75':
            if force_uv:
                self.note('approximations', src, 'projection',
                          'XYZ-to-UVW projection is folded to UV because '
                          'detail maps are tangent-space')
                return 'UV'
            return 'Object'
        self.note('approximations', src, 'projection',
                  'projection node %s is treated as %s' %
                  (type_name(src.get('type')), 'UV' if force_uv else 'Object'))
        return 'UV' if force_uv else 'Object'

    # ── texture resolution ─────────────────────────────────────────────────

    def constant(self, node):
        t = node.get('type')
        if t == '33':
            return Resolved('color', self.node_color(node))
        if t in ('31', '6'):
            return Resolved('scalar', self.first_number(node))
        if t in ('9', '57'):
            return Resolved('scalar', self.first_number(node))
        if t == '11':
            return Resolved('bool', bool(self.node_value(node, 0)))
        return Resolved('scalar', 0.5)

    def constant_scalar(self, value, node, reason, feature='texture'):
        if node is not None:
            self.note('approximations', node, feature, reason)
        return Resolved('scalar', value)

    def resolve_node(self, node, hint='', depth=0):
        if node is None:
            return None
        if depth > 32:
            self.note('unsupported', node, 'graph-depth',
                      'material graph exceeded the translation depth limit')
            return Resolved('scalar', 0.5)
        if node.get('type') in CONSTANT_TYPES:
            return self.constant(node)
        return self.translate_texture(node, hint, depth)

    def resolve_pin(self, node, pin_name, hint='', depth=0):
        return self.resolve_node(self.pin_source(node, pin_name), hint, depth)

    def translate_texture(self, node, hint='', depth=0):
        key = (node.get('id'), hint)
        if key in self.memo:
            return self.memo[key]
        # Guard against a self-referential graph: install a placeholder first.
        self.memo[key] = Resolved('scalar', 0.5)
        result = self._translate_texture(node, hint, depth)
        self.memo[key] = result
        return result

    def _translate_texture(self, node, hint, depth):
        t = node.get('type')
        if t == '34' or t == '36':
            return self.image_texture(node, hint)
        if t == '87':
            return self.noise_texture(node, hint)
        if t == '22':
            return self.turbulence_texture(node, hint)
        if t == '49':
            return self.gradient_texture(node, hint, depth)
        if t == '39':
            return self.multiply_texture(node, hint, depth)
        if t == '38':
            return self.mix_texture(node, hint, depth)
        if t == '46':
            return self.invert_texture(node, hint, depth)
        if t == '50':
            return self.constant_scalar(
                0.5, node, 'Fresnel falloff has no native node; using 0.5',
                'falloff')
        if t == '42':
            return self.constant_scalar(
                0.5, node, 'saw-wave texture has no native node; using 0.5',
                'sawWave')
        if t == '63':
            return self.constant_scalar(
                0.0, node, 'dirt texture has no native node; using 0.0', 'dirt')
        if t in ('54', '59', '60'):
            return self.constant_scalar(
                0.5, node, 'medium/emission node has no native consumer; '
                'using 0.5', 'medium')
        self.note('unsupported', node, 'texture',
                  'texture type %s is not translated' % type_name(t))
        return Resolved('scalar', 0.5)

    def record_unresolved(self, node, path, name):
        for asset in self.report['unresolvedAssets']:
            if asset['sourceNode'] == node.get('id'):
                return
        self.report['unresolvedAssets'].append({
            'sourceNode': node.get('id'),
            'sourceType': type_name(node.get('type')),
            'name': name,
            'path': path,
        })

    def image_texture(self, node, hint):
        path = str(self.attr(node, 'filename', '') or '')
        path = path.replace('\\', '/')
        name = node.get('name') or os.path.basename(path) or 'Image'
        if not path:
            self.note('unsupported', node, 'image',
                      'image node has no filename')
            return Resolved('scalar', 0.5)
        if self.asset_mode == 'reference':
            channels = {
                'file': ch_string(path),
                'projection': ch_string(self.projection(node, hint)),
                'wrap': ch_string('Repeat'),
                'colorSpace': ch_string(
                    'Linear' if hint == 'normal' or node.get('type') == '36'
                    else 'sRGB'),
            }
            channels.update({k: ch_color(v) for k, v in
                             self.transform(node).items()})
            item = self.add_item('TexImage', name, channels)
            self.mark_translated(node, 'TexImage', channels)
            self.note('approximations', node, 'image',
                      'asset is referenced from the package path; extract '
                      'the embedded image before rendering')
            return Resolved('texture', item=item)
        # Constant fallback: a neutral value keeps the material renderable.
        self.record_unresolved(node, path, name)
        self.note('approximations', node, 'image',
                  'embedded image is folded to a constant (use --assets '
                  'reference to keep the path)')
        return Resolved('scalar', 0.5)

    def noise_texture(self, node, hint=''):
        noise_type = int(round(self.first_number(
            self.pin_source(node, 'noiseType'), 0)))
        if noise_type not in (0, 1):
            self.note('approximations', node, 'noise.noiseType',
                      'noise type %d is approximated as Value noise' %
                      noise_type)
        octaves = int(round(self.first_number(
            self.pin_source(node, 'octaves'), 4)))
        octaves = max(1, min(8, octaves))
        gain = self.first_number(self.pin_source(node, 'omega'), 0.5)
        gain = max(0.0, min(1.0, gain))
        channels = {
            'noiseType': ch_string('Value'),
            'colorA': ch_color((0, 0, 0)),
            'colorB': ch_color((1, 1, 1)),
            'octaves': ch_int(octaves),
            'gain': ch_float(gain),
            'seed': ch_int(0),
            'projection': ch_string(self.projection(node, hint)),
        }
        channels.update({k: ch_color(v) for k, v in
                         self.transform(node).items()})
        item = self.add_item('TexNoise', node.get('name') or 'Noise', channels)
        self.mark_translated(node, 'TexNoise', channels)
        if self.first_number(self.pin_source(node, 'gamma'), 1.0) != 1.0:
            self.note('approximations', node, 'noise.gamma',
                      'gamma is folded into the native noise ramp')
        if self.first_number(self.pin_source(node, 'contrast'), 0.0) != 0.0:
            self.note('approximations', node, 'noise.contrast',
                      'contrast is folded into the native noise ramp')
        return Resolved('texture', item=item)

    def turbulence_texture(self, node, hint=''):
        octaves = int(round(self.first_number(
            self.pin_source(node, 'octaves'), 4)))
        octaves = max(1, min(8, octaves))
        gain = self.first_number(self.pin_source(node, 'omega'), 0.5)
        gain = max(0.0, min(1.0, gain))
        channels = {
            'noiseType': ch_string('Value'),
            'colorA': ch_color((0, 0, 0)),
            'colorB': ch_color((1, 1, 1)),
            'octaves': ch_int(octaves),
            'gain': ch_float(gain),
            'seed': ch_int(0),
            'projection': ch_string(self.projection(node, hint)),
        }
        channels.update({k: ch_color(v) for k, v in
                         self.transform(node).items()})
        item = self.add_item('TexNoise', node.get('name') or 'Turbulence',
                             channels)
        self.mark_translated(node, 'TexNoise', channels)
        self.note('approximations', node, 'turbulence',
                  'Spectral turbulence is approximated by native value-noise '
                  'fBm with the same octave/gain/transform settings')
        return Resolved('texture', item=item)

    def gradient_texture(self, node, hint, depth):
        source = self.pin_source(node, 'input')
        if source is not None and self.asset_mode == 'reference':
            resolved = self.resolve_node(source, hint, depth + 1)
            if resolved is not None and resolved.kind == 'texture':
                self.note('approximations', node, 'gradient.ramp',
                          'gradient ramp is folded; the input texture is '
                          'used directly')
                return resolved
        mid = self.gradient_midpoint(node)
        self.note('approximations', node, 'gradient.ramp',
                  'gradient is folded to its midpoint color %s' %
                  ('[%.4f, %.4f, %.4f]' % tuple(mid)))
        return Resolved('color', mid)

    def gradient_midpoint(self, node):
        lo = self.pin_source(node, 'min')
        hi = self.pin_source(node, 'max')
        if lo is not None and hi is not None:
            a = self.node_color(lo)
            b = self.node_color(hi)
            return [(a[i] + b[i]) * 0.5 for i in range(3)]
        values = []
        for i in range(1, 34):
            src = self.pin_source(node, 'Value %d' % i)
            if src is not None and src.get('type') == '33':
                values.append(self.node_color(src))
        if values:
            return [sum(c[i] for c in values) / len(values) for i in range(3)]
        return [0.5, 0.5, 0.5]

    def multiply_texture(self, node, hint, depth):
        a = self.resolve_pin(node, 'texture1', hint, depth + 1)
        b = self.resolve_pin(node, 'texture2', hint, depth + 1)
        if a is not None and a.kind == 'texture':
            self.note('approximations', node, 'multiply',
                      'second multiply input is folded away')
            return a
        if b is not None and b.kind == 'texture':
            self.note('approximations', node, 'multiply',
                      'first multiply input is folded away')
            return b
        av = a.value if a is not None else 1.0
        bv = b.value if b is not None else 1.0
        if a is not None and b is not None:
            if a.kind == 'color' or b.kind == 'color':
                ac = as_color(av)
                bc = as_color(bv)
                return Resolved('color', [ac[i] * bc[i] for i in range(3)])
            return Resolved('scalar', as_scalar(av) * as_scalar(bv))
        self.note('approximations', node, 'multiply',
                  'multiply inputs are missing; using the first value')
        return a if a is not None else (b if b is not None else
                                        Resolved('scalar', 0.5))

    def mix_texture(self, node, hint, depth):
        amount = self.resolve_pin(node, 'amount', 'scalar', depth + 1)
        a = self.resolve_pin(node, 'texture1', hint, depth + 1)
        b = self.resolve_pin(node, 'texture2', hint, depth + 1)
        if a is not None and a.kind == 'texture':
            self.note('approximations', node, 'mix',
                      'mix is folded to its first texture input')
            return a
        if b is not None and b.kind == 'texture':
            self.note('approximations', node, 'mix',
                      'mix is folded to its second texture input')
            return b
        av = a.value if a is not None else 0.0
        bv = b.value if b is not None else 1.0
        t = as_scalar(amount.value) if amount is not None else 0.5
        t = max(0.0, min(1.0, t))
        if (a is not None and a.kind == 'color') or (b is not None and
                                                     b.kind == 'color'):
            ac = as_color(av)
            bc = as_color(bv)
            return Resolved('color', [ac[i] + (bc[i] - ac[i]) * t
                                      for i in range(3)])
        return Resolved('scalar', as_scalar(av) +
                        (as_scalar(bv) - as_scalar(av)) * t)

    def invert_texture(self, node, hint, depth):
        src = self.pin_source(node, 'texture')
        if src is None:
            src = self.pin_source(node, 'input')
        resolved = self.resolve_node(src, hint, depth + 1)
        if resolved is None:
            return Resolved('scalar', 0.5)
        if resolved.kind == 'texture':
            self.note('approximations', node, 'invert',
                      'invert is folded away; the input texture is used '
                      'unchanged')
            return resolved
        if resolved.kind == 'color':
            c = as_color(resolved.value)
            return Resolved('color', [1.0 - c[i] for i in range(3)])
        return Resolved('scalar', 1.0 - as_scalar(resolved.value))

    # ── material translation ───────────────────────────────────────────────

    def translate(self):
        outs = [n for n in self.graph.findall('node')
                if n.get('type') == '30007']
        if not outs:
            return None
        root = None
        for pin in outs[0].findall('pin'):
            if pin.get('name') == 'input' and pin.get('connect'):
                root = self.by_id.get(pin.get('connect'))
        if root is None:
            return None
        root_type = root.get('type')
        if root_type not in MATERIAL_TYPES:
            self.note('unsupported', root, 'material',
                      'root material type %s is not translated' %
                      type_name(root_type))
            return None
        name = root.get('name') or self.graph_name
        if self.asset_mode == 'constant':
            # The package embeds its images; record every image the graph
            # mentions, including ones hidden behind a folded texture.
            for node in self.graph.iter('node'):
                if node.get('type') not in ('34', '36'):
                    continue
                path = str(self.attr(node, 'filename', '') or '')
                path = path.replace('\\', '/')
                self.record_unresolved(
                    node, path,
                    node.get('name') or os.path.basename(path) or 'Image')
        if root_type == '16':
            material = self.translate_universal(root, name)
        elif root_type == '18':
            material = self.translate_specular(root, name)
        else:
            material = self.translate_diffuse(root, name)
        if material is None:
            return None
        entry = {
            'id': self.entry_id(name),
            'name': name,
            'root': material,
            'source': {
                'file': self.source_file,
                'graph': self.graph.get('id'),
                'graphName': self.graph_name,
                'rootNode': root.get('id'),
                'rootType': type_name(root_type),
            },
            'items': self.items,
            'links': self.links,
            'preview': self.preview(material),
            'report': self.report,
        }
        return entry

    def entry_id(self, name):
        stem = os.path.splitext(os.path.basename(self.source_file))[0]
        return '%s/%s' % (stem, name)

    def preview(self, material_id):
        item = next((i for i in self.items if i['id'] == material_id), None)
        if item is None:
            return {}
        channels = item['channels']
        albedo = channels.get('albedo', {}).get('v', [0.8, 0.8, 0.8])
        return {
            'model': channels.get('model', {}).get('v', 'Diffuse'),
            'albedo': as_color(albedo),
            'roughness': float(channels.get('roughness', {}).get('v', 0.5)),
            'specular': float(channels.get('specular', {}).get('v', 0.05)),
            'transmission': float(channels.get('transmission', {}).get('v',
                                                                       0.0)),
        }

    def set_channel(self, channels, channel, resolved, target):
        """Apply a resolved input to a Material channel."""
        if resolved is None:
            return
        if resolved.kind == 'texture':
            channels['__links__'].append((resolved.item, channel))
            return
        if resolved.kind == 'bool':
            if target == 'bool':
                channels[channel] = ch_bool(resolved.value)
            return
        if target == 'color':
            channels[channel] = ch_color(as_color(resolved.value))
        elif target == 'scalar':
            value = (luminance(as_color(resolved.value))
                     if resolved.kind == 'color' else
                     as_scalar(resolved.value))
            channels[channel] = ch_float(value)
        elif target == 'int':
            channels[channel] = ch_int(int(round(as_scalar(resolved.value))))

    def new_material(self, name, model, albedo=(0.8, 0.8, 0.8),
                     roughness=0.5, specular=0.05, ior=1.5,
                     transmission=0.0):
        channels = {
            '__links__': [],
            'model': ch_string(model),
            'albedo': ch_color(albedo),
            'roughness': ch_float(roughness),
            'specular': ch_float(specular),
            'ior': ch_float(ior),
            'transmission': ch_float(transmission),
        }
        item = {
            'id': self.next_id,
            'name': name,
            'type': 'Material',
            'channels': channels,
        }
        self.items.append(item)
        self.next_id += 1
        return item

    def finish_material(self, item):
        links = item['channels'].pop('__links__', [])
        for source_id, channel in links:
            self.link(source_id, item['id'], channel)
        self.mark_translated(
            self.by_id.get(self.root_id), 'Material', item['channels'])
        return item['id']

    def translate_universal(self, node, name):
        diffuse = self.resolve_pin(node, 'diffuse')
        specular = self.resolve_pin(node, 'specular')
        roughness = self.resolve_pin(node, 'roughness')
        index = self.first_number(self.pin_source(node, 'index'), 1.5)
        diffuse_color = (as_color(diffuse.value) if diffuse is not None and
                         diffuse.kind in ('color', 'scalar') else None)
        spec_color = (as_color(specular.value) if specular is not None and
                      specular.kind in ('color', 'scalar') else None)
        metal = False
        if diffuse_color is not None and luminance(diffuse_color) <= 0.05:
            # Spectral Universal uses a black diffuse + non-white/textured
            # specular for metals; a white specular constant is the usual
            # dielectric setup (black plastic, paint, clear coat).
            if specular is not None and specular.kind == 'texture':
                metal = True
            elif spec_color is not None:
                metal = (luminance(spec_color) < 0.95 or
                         saturation(spec_color) > 0.05)
        if metal:
            albedo = specular
            model = 'Metal'
        else:
            albedo = diffuse
            model = 'Specular'
        base_albedo = (as_color(albedo.value) if albedo is not None and
                       albedo.kind in ('color', 'scalar') else (0.8, 0.8, 0.8))
        base_roughness = (as_scalar(roughness.value)
                          if roughness is not None and
                          roughness.kind in ('color', 'scalar') else 0.5)
        base_specular = (luminance(as_color(specular.value))
                         if specular is not None and
                         specular.kind in ('color', 'scalar') else
                         (1.0 if metal else 0.05))
        item = self.new_material(name, model, base_albedo, base_roughness,
                                 base_specular, max(1.0, index))
        self.root_id = node.get('id')
        self.set_channel(item['channels'], 'albedo', albedo, 'color')
        self.set_channel(item['channels'], 'roughness', roughness, 'scalar')
        if not metal:
            self.set_channel(item['channels'], 'specular', specular, 'scalar')
        else:
            item['channels']['specular'] = ch_float(1.0)
        self.translate_detail(node, item)
        self.translate_round_edges(node, item)
        self.translate_universal_extras(node, item)
        if metal:
            self.note('approximations', node, 'material.model',
                      'Universal material mapped to Metal because diffuse is '
                      'black and specular is textured or non-white')
        else:
            self.note('approximations', node, 'material.model',
                      'Universal material mapped to Specular (diffuse albedo + '
                      'specular weight)')
        return self.finish_material(item)

    def translate_specular(self, node, name):
        reflection = self.resolve_pin(node, 'reflection', 'scalar')
        transmission = self.resolve_pin(node, 'transmission', 'color')
        roughness = self.resolve_pin(node, 'roughness')
        index = self.first_number(self.pin_source(node, 'index'), 1.5)
        coefficient = self.first_number(
            self.pin_source(node, 'dispersion_coefficient_B'), 0.0)
        base_roughness = (as_scalar(roughness.value)
                          if roughness is not None and
                          roughness.kind in ('color', 'scalar') else 0.1)
        base_specular = (as_scalar(reflection.value)
                         if reflection is not None and
                         reflection.kind in ('color', 'scalar') else 1.0)
        item = self.new_material(name, 'Specular', (0, 0, 0), base_roughness,
                                 base_specular, max(1.0, index), 1.0)
        self.root_id = node.get('id')
        self.set_channel(item['channels'], 'specular', reflection, 'scalar')
        self.set_channel(item['channels'], 'roughness', roughness, 'scalar')
        self.set_channel(item['channels'], 'transmissionColor', transmission,
                         'color')
        if coefficient > 0.0:
            item['channels']['dispersionMode'] = ch_string('Cauchy')
            item['channels']['dispersion'] = ch_float(coefficient)
        self.translate_detail(node, item)
        self.translate_round_edges(node, item)
        medium = self.pin_source(node, 'medium')
        if medium is not None:
            # No native subsurface model: tint transmission with the
            # scattering color so the material keeps its hue. Absorption,
            # scale, and phase have no native consumer and stay reported.
            scattering = self.resolve_pin(medium, 'scattering', 'color')
            if (scattering is not None and scattering.kind == 'color' and
                    transmission is not None and
                    transmission.kind in ('color', 'scalar') and
                    luminance(as_color(transmission.value)) >= 0.95):
                item['channels']['transmissionColor'] = ch_color(
                    as_color(scattering.value))
            self.note('approximations', medium, 'subsurface',
                      'scattering medium is approximated by tinting the '
                      'transmission color with the scattering color; '
                      'absorption, scale, and phase have no native consumer')
        if self.first_number(self.pin_source(node, 'opacity'), 1.0) != 1.0:
            self.note('unsupported', node, 'opacity',
                      'opacity is not a native channel; the material stays '
                      'fully opaque')
        self.note('approximations', node, 'material.model',
                  'Specular material mapped to native Specular with '
                  'transmission = 1')
        return self.finish_material(item)

    def translate_diffuse(self, node, name):
        diffuse = self.resolve_pin(node, 'diffuse')
        roughness = self.resolve_pin(node, 'roughness')
        base_albedo = (as_color(diffuse.value) if diffuse is not None and
                       diffuse.kind in ('color', 'scalar') else (0.8, 0.8, 0.8))
        base_roughness = (as_scalar(roughness.value)
                          if roughness is not None and
                          roughness.kind in ('color', 'scalar') else 0.5)
        item = self.new_material(name, 'Diffuse', base_albedo, base_roughness,
                                 0.05, 1.5, 0.0)
        self.root_id = node.get('id')
        self.set_channel(item['channels'], 'albedo', diffuse, 'color')
        self.set_channel(item['channels'], 'roughness', roughness, 'scalar')
        self.translate_detail(node, item)
        self.translate_round_edges(node, item)
        if self.pin_source(node, 'transmission') is not None:
            self.note('unsupported', node, 'transmission',
                      'Diffuse material transmission has no native '
                      'equivalent; the material stays opaque')
        return self.finish_material(item)

    def translate_detail(self, node, item):
        bump = self.resolve_pin(node, 'bump', 'bump')
        normal = self.resolve_pin(node, 'normal', 'normal')
        if bump is not None and bump.kind == 'texture':
            item['channels']['__links__'].append((bump.item, 'bump'))
            item['channels']['bumpHeight'] = ch_float(0.01)
            self.note('approximations', node, 'bump',
                      'bump strength defaults to 0.01 (the source has no '
                      'height-strength channel)')
        elif bump is not None:
            self.note('approximations', node, 'bump',
                      'constant bump input is not a height field; ignored')
        if normal is not None and normal.kind == 'texture':
            item['channels']['__links__'].append((normal.item, 'normal'))
            item['channels']['normalScale'] = ch_float(1.0)
        elif normal is not None:
            self.note('approximations', node, 'normal',
                      'constant normal input is not a normal map; ignored')

    def translate_round_edges(self, node, item):
        src = self.pin_source(node, 'edgesRounding')
        if src is None:
            return
        radius = self.first_number(src, 0.0)
        if radius <= 0.0:
            return
        channels = {
            'radius': ch_float(radius),
            'roundness': ch_float(1.0),
            'mode': ch_string('Shading'),
            'sourceMode': ch_string('Accurate'),
        }
        round_id = self.add_item('RoundEdges', 'Round edges', channels)
        self.mark_translated(src, 'RoundEdges', channels)
        item['channels']['__links__'].append((round_id, 'roundEdges'))
        self.note('approximations', src, 'roundEdges',
                  'round edges use the shading-only native mode')

    def translate_universal_extras(self, node, item):
        if self.first_number(self.pin_source(node, 'opacity'), 1.0) != 1.0:
            self.note('unsupported', node, 'opacity',
                      'opacity is not a native channel; the material stays '
                      'fully opaque')
        film = self.first_number(self.pin_source(node, 'filmwidth'), 0.0)
        if film != 0.0:
            self.note('unsupported', node, 'thinFilm',
                      'thin-film width/index have no native consumer')
        if self.first_number(self.pin_source(node, 'smooth'), 1.0) == 0.0:
            self.note('unsupported', node, 'smooth',
                      'smooth-subdivision flag is a mesh property, not a '
                      'material channel')


def translate_graph(graph, source_file, asset_mode='constant'):
    return Translator(graph, source_file, asset_mode).translate()


def library_from_xml(xml_text, source_file, asset_mode='constant'):
    root = ElementTree.fromstring(xml_text)
    entries = []
    for graph in root.iter('graph'):
        # Only graphs whose *direct* children include a Material out. Nested
        # graphs (the scene's child material graphs) are visited separately.
        if not any(n.get('type') == '30007' for n in graph.findall('node')):
            continue
        entry = translate_graph(graph, source_file, asset_mode)
        if entry is not None:
            entries.append(entry)
    entries.sort(key=lambda e: e['name'].lower())
    return {
        'format': LIBRARY_FORMAT,
        'version': LIBRARY_VERSION,
        'source': {
            'file': source_file,
            'importer': 'tetopath-import-shader-library',
            'assetMode': asset_mode,
        },
        'entries': entries,
    }


def library_from_file(path, asset_mode='constant'):
    data = open(path, 'rb').read()
    xml = carve_ocs2(data)
    if not xml:
        raise ValueError('no OCS2 graph found in ' + path)
    return library_from_xml(xml, path, asset_mode)


def merge_libraries(existing, incoming):
    by_id = {e['id']: e for e in existing.get('entries', [])}
    for entry in incoming.get('entries', []):
        by_id[entry['id']] = entry
    sources = existing.get('sources', [])
    if 'source' in existing:
        sources.append(existing['source'])
    sources.append(incoming.get('source', {}))
    # Deduplicate by file + assetMode.
    seen = set()
    unique = []
    for src in sources:
        key = (src.get('file'), src.get('assetMode'))
        if key in seen:
            continue
        seen.add(key)
        unique.append(src)
    return {
        'format': LIBRARY_FORMAT,
        'version': LIBRARY_VERSION,
        'sources': unique,
        'entries': sorted(by_id.values(), key=lambda e: e['id'].lower()),
    }


def default_output(source):
    stem = os.path.splitext(os.path.basename(source))[0]
    return os.path.join(REPO_ROOT, 'library', stem + '.json')


def print_library(library, path=None):
    if path:
        print(path + ':')
    entries = library.get('entries', [])
    print('%d material entries' % len(entries))
    for entry in entries:
        report = entry.get('report', {})
        print('  %-42s %-8s %2d items  %d approximations  %d unsupported' % (
            entry.get('id', '?'),
            entry.get('preview', {}).get('model', '?'),
            len(entry.get('items', [])),
            len(report.get('approximations', [])),
            len(report.get('unsupported', []))))
    unresolved = sum(len(e.get('report', {}).get('unresolvedAssets', []))
                     for e in entries)
    if unresolved:
        print('  %d embedded image references are folded or unresolved'
              % unresolved)


def parse_args(argv):
    if len(argv) < 2:
        print(__doc__)
        return None
    args = {
        'source': None,
        'output': None,
        'merge': False,
        'list': False,
        'list_only': None,
        'assets': 'constant',
    }
    i = 1
    while i < len(argv):
        arg = argv[i]
        if arg in ('-o', '--output') and i + 1 < len(argv):
            args['output'] = argv[i + 1]
            i += 2
        elif arg == '--merge':
            args['merge'] = True
            i += 1
        elif arg == '--list':
            args['list'] = True
            i += 1
        elif arg == '--assets' and i + 1 < len(argv):
            mode = argv[i + 1]
            if mode not in ('constant', 'reference'):
                raise SystemExit('error: --assets must be constant or reference')
            args['assets'] = mode
            i += 2
        elif arg in ('-h', '--help'):
            print(__doc__)
            return None
        elif arg.startswith('-'):
            raise SystemExit('error: unknown option ' + arg)
        elif args['list_only'] is None and arg.endswith('.json'):
            args['list_only'] = arg
            i += 1
        elif args['source'] is None:
            args['source'] = arg
            i += 1
        else:
            raise SystemExit('error: unexpected argument ' + arg)
    return args


def main(argv):
    args = parse_args(argv)
    if args is None:
        return 0
    if args['list_only']:
        with open(args['list_only']) as f:
            print_library(json.load(f), args['list_only'])
        return 0
    if not args['source']:
        print(__doc__)
        return 2
    source = args['source']
    try:
        library = library_from_file(source, args['assets'])
    except (OSError, ValueError, ElementTree.ParseError) as exc:
        print('error: %s' % exc)
        return 1
    if not library['entries']:
        print('error: no material graphs found in ' + source)
        return 1
    output = args['output'] or default_output(source)
    if args['merge'] and os.path.exists(output):
        with open(output) as f:
            library = merge_libraries(json.load(f), library)
    os.makedirs(os.path.dirname(output) or '.', exist_ok=True)
    with open(output, 'w') as f:
        json.dump(library, f, indent=2, sort_keys=False)
        f.write('\n')
    print('%s -> %s' % (source, output))
    if args['list']:
        print_library(library)
    else:
        print('  %d material entries' % len(library['entries']))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
