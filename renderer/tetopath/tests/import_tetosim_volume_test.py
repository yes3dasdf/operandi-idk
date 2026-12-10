#!/usr/bin/env python3
"""Adapter gate: `.tetov` -> `.tpvol` is a header rewrite, not a resample."""
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from import_tetosim_volume import translate  # noqa: E402


def frame(name, sampling, dims, values, origin=(0.0, 0.0, 0.0), voxel=(1.0, 1.0, 1.0)):
    out = struct.pack("<I", len(name)) + name.encode()
    out += struct.pack("<B", sampling)
    out += struct.pack("<3d", *origin) + struct.pack("<3d", *voxel)
    out += struct.pack("<3i", *dims)
    out += struct.pack("<%df" % len(values), *values)
    return out


def check(condition, message):
    if not condition:
        print("FAIL:", message, file=sys.stderr)
        sys.exit(1)


source = (b"TETOVOL1" + struct.pack("<II", 1, 3)
          + frame("density", 0, (2, 2, 1), [0.25, 0.5, 0.75, 1.0])
          + frame("temperature", 0, (2, 2, 1), [300.0, 400.0, 500.0, 600.0])
          + frame("vel.x", 1, (3, 2, 1), [-1.0, 0.0, 1.0, 2.0, 3.0, 4.0]))
payload = translate(source)

check(payload.startswith(b"TETOPATHVOL1"), "tpvol magic")
check(payload[len(b"TETOPATHVOL1"):len(b"TETOPATHVOL1") + 8] == struct.pack("<II", 1, 3),
      "version and field count preserved")

offset = len(b"TETOPATHVOL1") + 8
names = []
for expected in (("density", 0, 4, 0.25), ("temperature", 0, 4, 300.0),
                 ("vel.x", 1, 6, -1.0)):
    (length,) = struct.unpack_from("<I", payload, offset)
    offset += 4
    name = payload[offset:offset + length].decode()
    offset += length
    (sampling,) = struct.unpack_from("<B", payload, offset)
    offset += 1
    offset += 48  # origin + voxel size
    dims = struct.unpack_from("<3i", payload, offset)
    offset += 12
    values = struct.unpack_from("<%df" % (dims[0] * dims[1] * dims[2]), payload, offset)
    offset += 4 * len(values)
    names.append(name)
    check(name == expected[0] and sampling == expected[1], f"field role {name}")
    check(len(values) == expected[2] and values[0] == expected[3], f"values {name}")
check(offset == len(payload), "no trailing bytes")

for bad, label in ((b"NOPE" + source[4:], "bad magic"),
                   (source[:-2], "truncated"),
                   (source + b"xx", "trailing")):
    try:
        translate(bad)
    except ValueError:
        pass
    else:
        check(False, f"{label} must be rejected")

print("import_tetosim_volume: all checks passed")
