"""SourceTree IR for a parsed LXOB document (design 46 section 5, P1).

The IR is a *source model*: it keeps the item tree, role, scope, channels, and
channel links the importer sees before any native translation. It is written
beside the `.mrx` as `<stem>.tree.json` so the Teto Shader Tree view can show
the source structure even when most of it is inert.

Rules (design 46 section 5.2):

* parsing never invents a node or an edge;
* every link endpoint is reported when it is missing;
* ids are stable (`n<ordinal>`), order is deterministic, JSON keys are sorted.

This module does not read or write the vendor binary; it consumes the item
records produced by `import_lxo.load_lxob()`.
"""

from __future__ import annotations

import json
from dataclasses import dataclass, field
from typing import Any, Dict, Iterable, List, Optional

FORMAT = "tetopath-source-tree"
VERSION = 1

# Closed role set shared with the app columns (design 46 section 5.1).
ROLES = (
    "material",
    "texture",
    "group",
    "mask",
    "renderOutput",
    "light",
    "camera",
    "geometry",
    "other",
)

SCOPES = ("scene", "item", "local")

# Structural links that describe ownership rather than shading. `parent` is
# the tree edge; the others are transform/channel/schematic plumbing.
_PARENT_LINK = "parent"
_LOCAL_SHADER_LINK = "localShader"

_MATERIAL_TYPES = {
    "cmOctaneUniversalmat",
    "cmOctaneMatStandardSurface",
    "advancedMaterial",
    "material.octaneRenderer",
    "lightMaterial",
    "envMaterial",
}
_TEXTURE_TYPES = {
    "cmOctaneRgbSpectrum",
    "cmOctaneFloat",
    "cmOctaneTransformValue",
    "cmOctaneUvwProj",
    "cmOctaneTexScratches",
    "cmOctaneDisplacement",
    "cmOctaneRoundEdges",
    "cmOctaneTexImage",
    "cmOctaneTexGradient",
    "cmOctaneTexNoise",
    "cmOctaneTexChecker",
}
_GROUP_TYPES = {"group", "scene", "shaderFolder", "schmNode"}
_LIGHT_TYPES = {"areaLight", "environment"}
_CAMERA_TYPES = {"camera"}
_GEOMETRY_TYPES = {"mesh"}
_RENDER_OUTPUT_TYPES = {"renderOutput"}
_MASK_TYPES = {"mask"}


def role_for_type(source_type: str) -> str:
    if source_type in _MATERIAL_TYPES:
        return "material"
    if source_type in _TEXTURE_TYPES:
        return "texture"
    if source_type in _GROUP_TYPES:
        return "group"
    if source_type in _LIGHT_TYPES:
        return "light"
    if source_type in _CAMERA_TYPES:
        return "camera"
    if source_type in _GEOMETRY_TYPES:
        return "geometry"
    if source_type in _RENDER_OUTPUT_TYPES:
        return "renderOutput"
    if source_type in _MASK_TYPES:
        return "mask"
    return "other"


def _json_value(value: Any) -> Any:
    """Normalize a decoded CHAN/CHNV value to deterministic JSON.

    `import_lxo` decodes channels as `(type, value)` tuples. Unknown/raw
    payloads become `<type>:<hex>` strings instead of being dropped.
    """
    if isinstance(value, tuple) and len(value) == 2:
        kind, payload = value
        if isinstance(payload, (list, tuple)):
            return [float(v) if isinstance(v, (int, float)) else v
                    for v in payload]
        if isinstance(payload, bool):
            return payload
        if isinstance(payload, (int, float, str)):
            return payload
        return "%s:%s" % (kind, payload)
    if isinstance(value, (list, tuple)):
        return [float(v) if isinstance(v, (int, float)) else v for v in value]
    if isinstance(value, (bool, int, float, str)) or value is None:
        return value
    return str(value)


@dataclass
class SourceLink:
    from_id: str
    from_channel: str
    to_channel: str

    def to_json(self) -> Dict[str, str]:
        return {
            "from": self.from_id,
            "fromChannel": self.from_channel,
            "toChannel": self.to_channel,
        }

    @classmethod
    def from_json(cls, data: Dict[str, Any]) -> "SourceLink":
        return cls(
            from_id=str(data["from"]),
            from_channel=str(data.get("fromChannel", "output")),
            to_channel=str(data.get("toChannel", "")),
        )


@dataclass
class SourceNode:
    id: str
    type: str
    name: str
    ordinal: Optional[int]
    parent: Optional[str] = None
    order: int = 0
    scope: str = "scene"
    role: str = "other"
    channels: Dict[str, Any] = field(default_factory=dict)
    links: List[SourceLink] = field(default_factory=list)
    children: List[str] = field(default_factory=list)
    provenance: Dict[str, Any] = field(default_factory=dict)

    def to_json(self) -> Dict[str, Any]:
        out: Dict[str, Any] = {
            "id": self.id,
            "type": self.type,
            "name": self.name,
            "ordinal": self.ordinal,
            "parent": self.parent,
            "order": self.order,
            "scope": self.scope,
            "role": self.role,
            "channels": {k: _json_value(v) for k, v in sorted(self.channels.items())},
            "links": [link.to_json() for link in self.links],
            "children": list(self.children),
        }
        if self.provenance:
            out["provenance"] = dict(sorted(self.provenance.items()))
        return out

    @classmethod
    def from_json(cls, data: Dict[str, Any]) -> "SourceNode":
        node = cls(
            id=str(data["id"]),
            type=str(data["type"]),
            name=str(data.get("name", "")),
            ordinal=data.get("ordinal"),
            parent=data.get("parent"),
            order=int(data.get("order", 0)),
            scope=str(data.get("scope", "scene")),
            role=str(data.get("role", "other")),
            channels=dict(data.get("channels") or {}),
            provenance=dict(data.get("provenance") or {}),
        )
        node.links = [SourceLink.from_json(item) for item in data.get("links") or []]
        node.children = [str(item) for item in data.get("children") or []]
        return node


@dataclass
class SourceTree:
    source: Dict[str, Any] = field(default_factory=dict)
    roots: List[SourceNode] = field(default_factory=list)
    nodes: List[SourceNode] = field(default_factory=list)
    warnings: List[Dict[str, Any]] = field(default_factory=list)

    def find(self, node_id: str) -> Optional[SourceNode]:
        for node in self.nodes:
            if node.id == node_id:
                return node
        return None

    def to_json(self) -> Dict[str, Any]:
        return {
            "format": FORMAT,
            "version": VERSION,
            "source": dict(sorted(self.source.items())),
            "roots": [node.id for node in self.roots],
            "nodes": [node.to_json() for node in self.nodes],
            "warnings": list(self.warnings),
        }

    def dumps(self) -> str:
        return json.dumps(self.to_json(), indent=2, sort_keys=True) + "\n"

    def counts(self) -> Dict[str, int]:
        by_role: Dict[str, int] = {}
        scopes: Dict[str, int] = {}
        for node in self.nodes:
            by_role[node.role] = by_role.get(node.role, 0) + 1
            scopes[node.scope] = scopes.get(node.scope, 0) + 1
        return {
            "nodes": len(self.nodes),
            "roots": len(self.roots),
            "byRole": dict(sorted(by_role.items())),
            "byScope": dict(sorted(scopes.items())),
        }

    @classmethod
    def from_json(cls, data: Dict[str, Any]) -> "SourceTree":
        if data.get("format") != FORMAT:
            raise ValueError("not a %s document" % FORMAT)
        if int(data.get("version", 0)) != VERSION:
            raise ValueError("unsupported source-tree version %r"
                             % data.get("version"))
        nodes = [SourceNode.from_json(item) for item in data.get("nodes") or []]
        ids = {node.id: node for node in nodes}
        if len(ids) != len(nodes):
            raise ValueError("duplicate source node id")
        roots = []
        for root_id in data.get("roots") or []:
            node = ids.get(str(root_id))
            if node is None:
                raise ValueError("root %r is not in the node list" % root_id)
            roots.append(node)
        tree = cls(source=dict(data.get("source") or {}), roots=roots,
                   nodes=nodes, warnings=list(data.get("warnings") or []))
        tree._validate()
        return tree

    @classmethod
    def loads(cls, text: str) -> "SourceTree":
        return cls.from_json(json.loads(text))

    def _validate(self) -> None:
        ids = {node.id for node in self.nodes}
        for node in self.nodes:
            if node.role not in ROLES:
                raise ValueError("node %s has unknown role %r"
                                 % (node.id, node.role))
            if node.scope not in SCOPES:
                raise ValueError("node %s has unknown scope %r"
                                 % (node.id, node.scope))
            if node.parent is not None and node.parent not in ids:
                raise ValueError("node %s has unknown parent %r"
                                 % (node.id, node.parent))
            for link in node.links:
                if link.from_id not in ids:
                    raise ValueError("link source %r is not in the tree"
                                     % link.from_id)
        # Cycle guard: parent chains must terminate.
        for node in self.nodes:
            seen = set()
            cursor = node
            while cursor.parent is not None:
                if cursor.id in seen:
                    raise ValueError("parent cycle at %s" % node.id)
                seen.add(cursor.id)
                cursor = next((n for n in self.nodes if n.id == cursor.parent), None)
                if cursor is None:
                    break


def _link_target(item: Dict[str, Any], name: str) -> Optional[int]:
    for link in item.get("links") or []:
        if link.get("name") == name and link.get("target"):
            return int(link["target"])
    return None


def build_source_tree(items: Iterable[Dict[str, Any]],
                      source_file: str,
                      consumed: Optional[Iterable[int]] = None,
                      format_name: str = "lxob") -> SourceTree:
    """Build the IR from `import_lxo.load_lxob()` item records.

    `consumed` lists item ordinals that the translator folded into another
    item (transforms, renderer wrappers). They stay in the IR with a
    `provenance.consumedByTranslation` marker so the source view can explain
    why they have no native node.
    """
    items = list(items)
    consumed_set = set(consumed or ())
    by_ordinal = {int(item["ordinal"]): item for item in items}
    tree = SourceTree(source={
        "file": source_file,
        "format": format_name,
        "ordinalBase": 1,
    })

    # Local-shader ownership: a shader folder can own the shader of a light or
    # environment item. The target is item-scoped; v1 records the inference.
    local_targets = set()
    for item in items:
        target = _link_target(item, _LOCAL_SHADER_LINK)
        if target is not None:
            local_targets.add(target)

    sibling_order: Dict[Optional[int], int] = {}
    nodes: List[SourceNode] = []
    for item in items:
        ordinal = int(item["ordinal"])
        parent_ordinal = _link_target(item, _PARENT_LINK)
        parent_id = ("n%d" % parent_ordinal) if parent_ordinal in by_ordinal else None
        order = sibling_order.get(parent_ordinal, 0)
        sibling_order[parent_ordinal] = order + 1

        node = SourceNode(
            id="n%d" % ordinal,
            type=str(item["type"]),
            name=str(item.get("name") or ""),
            ordinal=ordinal,
            parent=parent_id,
            order=order,
            scope="local" if ordinal in local_targets else "scene",
            role=role_for_type(str(item["type"])),
            channels=dict(item.get("channels") or {}),
        )
        if parent_id is not None:
            parent_item = by_ordinal.get(parent_ordinal)
            if parent_item is not None and parent_item["type"] in (
                    "material.octaneRenderer", "lightMaterial", "envMaterial"):
                node.scope = "item"
        if ordinal in consumed_set:
            node.provenance["consumedByTranslation"] = True
        nodes.append(node)

    # Channel links are the shading edges; item links stay structural. A CLNK
    # is stored on the producer: `source` is its output channel name and
    # `target` is the consumer item ordinal. The IR lists each link on the
    # consumer (design 46 section 5.1), so gather them after the node pass.
    links_by_target: Dict[int, List[SourceLink]] = {}
    for item in items:
        ordinal = int(item["ordinal"])
        for clink in item.get("clinks") or []:
            if clink.get("name") != "chanLinks":
                continue
            target_ordinal = int(clink.get("target") or 0)
            if target_ordinal not in by_ordinal:
                tree.warnings.append({
                    "reason": "link target is not present",
                    "from": "n%d" % ordinal,
                    "target": target_ordinal,
                    "channel": str(clink.get("channel") or ""),
                })
                continue
            links_by_target.setdefault(target_ordinal, []).append(SourceLink(
                from_id="n%d" % ordinal,
                from_channel=str(clink.get("source") or "output"),
                to_channel=str(clink.get("channel") or ""),
            ))
    for node in nodes:
        node.links = links_by_target.get(int(node.ordinal), [])

    # Parent/children and roots. Every node appears exactly once.
    by_id = {node.id: node for node in nodes}
    tree.nodes = nodes
    for node in nodes:
        if node.parent is None:
            tree.roots.append(node)
        else:
            parent = by_id.get(node.parent)
            if parent is not None:
                parent.children.append(node.id)
            else:
                tree.warnings.append({
                    "reason": "parent item is not present",
                    "node": node.id,
                    "parent": node.parent,
                })
                tree.roots.append(node)

    if not nodes:
        tree.warnings.append({"reason": "no items in source"})
    tree._validate()
    return tree


def diff_trees(before: SourceTree, after: SourceTree) -> Dict[str, Any]:
    """Structural diff used by `shader-tree diff` and the app's coverage view."""
    before_nodes = {node.id: node for node in before.nodes}
    after_nodes = {node.id: node for node in after.nodes}
    added = sorted(set(after_nodes) - set(before_nodes))
    removed = sorted(set(before_nodes) - set(after_nodes))
    changed = []
    for node_id in sorted(set(before_nodes) & set(after_nodes)):
        a = before_nodes[node_id]
        b = after_nodes[node_id]
        fields = []
        for name in ("type", "name", "parent", "order", "scope", "role"):
            if getattr(a, name) != getattr(b, name):
                fields.append(name)
        if {k: _json_value(v) for k, v in a.channels.items()} != \
                {k: _json_value(v) for k, v in b.channels.items()}:
            fields.append("channels")
        if [link.to_json() for link in a.links] != \
                [link.to_json() for link in b.links]:
            fields.append("links")
        if fields:
            changed.append({"id": node_id, "fields": fields})
    return {
        "before": before.counts(),
        "after": after.counts(),
        "added": added,
        "removed": removed,
        "changed": changed,
    }
