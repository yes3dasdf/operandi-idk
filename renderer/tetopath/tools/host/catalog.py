"""Strict source -> native mapping catalog (design 46 section 6, P2).

One JSON file under `library/host/` owns the mapping. Code reads the catalog;
it never grows another `if source_type == ...` ladder. Every entry cites an
inventory row and carries one support status:

    native       direct native consumer
    folded       value folded into an inline native channel
    inert        source node/edge preserved; plan never evaluates it
    unsupported  no native consumer and no useful placeholder
    unverified   behavior claimed by the source but not yet observed

The loader is strict: unknown keys, duplicate source types, unknown statuses,
missing evidence, and unresolved evidence ids all fail.
"""

from __future__ import annotations

import csv
import json
import os
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Tuple

FORMAT = "tetopath-host-shader-map"
VERSION = 1

STATUSES = ("native", "folded", "inert", "unsupported", "unverified")
SLICES = ("landed", "P1", "P2", "P3", "P4", "P5", "P6", "P7", "defer")

_ENTRY_KEYS = {
    "sourceType", "targetType", "status", "channels", "inputs", "evidence",
    "simplification", "slice", "notes",
}
_REQUIRED_KEYS = {"sourceType", "status", "evidence", "slice"}

DEFAULT_CATALOG = Path("library/host/shader_tree_map.json")
# The row-level inventory is research evidence and is not distributed with the
# renderer. Point TETOPATH_HOST_INVENTORY at a local copy to cross-check
# Category/Element evidence ids; the catalog validates without it.
INVENTORY = Path(os.environ.get(
    "TETOPATH_HOST_INVENTORY",
    "reference/host-shader-tree/host_shader_tree_inventory.csv"))


class CatalogError(ValueError):
    pass


@dataclass
class MappingEntry:
    source_type: str
    status: str
    slice: str
    evidence: List[str] = field(default_factory=list)
    target_type: Optional[str] = None
    channels: Dict[str, str] = field(default_factory=dict)
    inputs: List[str] = field(default_factory=list)
    simplification: str = ""
    notes: str = ""

    def to_json(self) -> Dict[str, Any]:
        out: Dict[str, Any] = {
            "sourceType": self.source_type,
            "status": self.status,
            "slice": self.slice,
            "evidence": list(self.evidence),
        }
        if self.target_type:
            out["targetType"] = self.target_type
        if self.channels:
            out["channels"] = dict(sorted(self.channels.items()))
        if self.inputs:
            out["inputs"] = list(self.inputs)
        if self.simplification:
            out["simplification"] = self.simplification
        if self.notes:
            out["notes"] = self.notes
        return out


@dataclass
class Catalog:
    entries: Dict[str, MappingEntry] = field(default_factory=dict)
    metadata: Dict[str, Any] = field(default_factory=dict)

    def get(self, source_type: str) -> Optional[MappingEntry]:
        return self.entries.get(source_type)

    def status(self, source_type: str) -> Tuple[str, str, Optional[MappingEntry]]:
        """Return (status, slice, entry) for a source type.

        Unknown source types are `unverified` with `defer`; they are reported,
        never skipped. The caller must turn that into a warning.
        """
        entry = self.entries.get(source_type)
        if entry is None:
            return ("unverified", "defer", None)
        return (entry.status, entry.slice, entry)

    def coverage(self, source_types: Iterable[str]) -> Dict[str, Any]:
        by_status = {name: 0 for name in STATUSES}
        unknown = []
        mapping = []
        for source_type in sorted(set(source_types)):
            status, slice_name, entry = self.status(source_type)
            by_status[status] = by_status.get(status, 0) + 1
            if entry is None:
                unknown.append(source_type)
                mapping.append({
                    "source": source_type,
                    "target": None,
                    "status": status,
                    "slice": slice_name,
                    "evidence": [],
                })
            else:
                mapping.append({
                    "source": source_type,
                    "target": entry.target_type,
                    "status": entry.status,
                    "slice": entry.slice,
                    "evidence": list(entry.evidence),
                })
        return {
            "byStatus": dict(sorted(by_status.items())),
            "unknown": unknown,
            "mapping": mapping,
        }


def inventory_rows(path: Path) -> List[Tuple[str, str]]:
    rows: List[Tuple[str, str]] = []
    with path.open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            rows.append(((row.get("category") or "").strip(),
                         (row.get("element") or "").strip()))
    return rows


def _entry_from_json(data: Dict[str, Any], where: str) -> MappingEntry:
    unknown = set(data) - _ENTRY_KEYS
    if unknown:
        raise CatalogError("%s: unknown key(s): %s"
                           % (where, ", ".join(sorted(unknown))))
    missing = _REQUIRED_KEYS - set(data)
    if missing:
        raise CatalogError("%s: missing key(s): %s"
                           % (where, ", ".join(sorted(missing))))

    source_type = data["sourceType"]
    if not isinstance(source_type, str) or not source_type.strip():
        raise CatalogError("%s: sourceType must be a non-empty string" % where)
    status = data["status"]
    if status not in STATUSES:
        raise CatalogError("%s: status %r is not one of %s"
                           % (where, status, ", ".join(STATUSES)))
    slice_name = data["slice"]
    if slice_name not in SLICES:
        raise CatalogError("%s: slice %r is not one of %s"
                           % (where, slice_name, ", ".join(SLICES)))
    target = data.get("targetType")
    if target is not None and not isinstance(target, str):
        raise CatalogError("%s: targetType must be a string" % where)
    if status in ("native", "folded") and not target:
        raise CatalogError("%s: %s entry needs a targetType" % (where, status))

    channels = data.get("channels") or {}
    if not isinstance(channels, dict) or not all(
            isinstance(k, str) and isinstance(v, str)
            for k, v in channels.items()):
        raise CatalogError("%s: channels must map strings to strings" % where)
    inputs = data.get("inputs") or []
    if not isinstance(inputs, list) or not all(isinstance(v, str) for v in inputs):
        raise CatalogError("%s: inputs must be a list of strings" % where)
    evidence = data["evidence"]
    if not isinstance(evidence, list) or not evidence or not all(
            isinstance(v, str) and v.strip() for v in evidence):
        raise CatalogError("%s: evidence must list non-empty ids" % where)

    return MappingEntry(
        source_type=source_type,
        status=status,
        slice=slice_name,
        evidence=list(evidence),
        target_type=target,
        channels=dict(channels),
        inputs=list(inputs),
        simplification=str(data.get("simplification") or ""),
        notes=str(data.get("notes") or ""),
    )


def load_catalog(path: Path) -> Catalog:
    path = Path(path)
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except OSError as exc:
        raise CatalogError("cannot read catalog %s: %s" % (path, exc))
    except json.JSONDecodeError as exc:
        raise CatalogError("catalog %s is not valid JSON: %s" % (path, exc))

    if data.get("format") != FORMAT:
        raise CatalogError("catalog format must be %s" % FORMAT)
    if data.get("version") != VERSION:
        raise CatalogError("catalog version must be %d" % VERSION)
    entries = data.get("entries")
    if not isinstance(entries, list):
        raise CatalogError("catalog entries must be a list")

    catalog = Catalog(metadata={"path": str(path)})
    for index, item in enumerate(entries):
        where = "entries[%d]" % index
        if not isinstance(item, dict):
            raise CatalogError("%s: entry must be an object" % where)
        entry = _entry_from_json(item, where)
        if entry.source_type in catalog.entries:
            raise CatalogError("%s: duplicate sourceType %r"
                               % (where, entry.source_type))
        catalog.entries[entry.source_type] = entry
    return catalog


def validate_catalog(catalog: Catalog,
                     inventory_path: Optional[Path] = None) -> List[str]:
    """Return a list of human-readable problems. Empty means valid."""
    problems: List[str] = []
    known = set()
    if inventory_path is not None and inventory_path.is_file():
        known = {"%s/%s" % (category, element)
                 for category, element in inventory_rows(inventory_path)}

    for source_type, entry in sorted(catalog.entries.items()):
        if entry.status in ("native", "folded") and not entry.target_type:
            problems.append("%s: %s entry has no targetType"
                            % (source_type, entry.status))
        if known:
            for evidence in entry.evidence:
                # Prose evidence (design notes, channel lists) is not an
                # inventory row; only Category/Element ids are cross-checked.
                if "/" in evidence and evidence not in known:
                    problems.append("%s: evidence %r is not an inventory row"
                                    % (source_type, evidence))
    return problems


def load_default(root: Path) -> Catalog:
    return load_catalog(root / DEFAULT_CATALOG)


def inventory_path(root: Path) -> Path:
    return root / INVENTORY
