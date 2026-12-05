#!/usr/bin/env python3
"""Translate tetosim `.tetov` frames to tetopath `.tpvol` payloads.

The two wire formats are deliberately the same after the header: named
fields, x-fastest float32 samples, MAC sampling codes. This adapter only
rewrites the magic and validates the payload; it never resamples or guesses
field roles. See docs/design/69 §5.2.
"""
import argparse
import pathlib
import struct
import sys

TETOV_MAGIC = b"TETOVOL1"
TPVOL_MAGIC = b"TETOPATHVOL1"
HEADER = struct.Struct("<II")  # version, field count after the magic
NAME_LENGTH = struct.Struct("<I")
VEC3D = struct.Struct("<3d")
DIMS = struct.Struct("<3i")


def translate(source: bytes) -> bytes:
    if not source.startswith(TETOV_MAGIC):
        raise ValueError("not a TETOVOL1 frame")
    offset = len(TETOV_MAGIC)
    version, count = HEADER.unpack_from(source, offset)
    offset += HEADER.size
    if version != 1:
        raise ValueError(f"unsupported .tetov version {version}")
    if count == 0 or count > 64:
        raise ValueError(f"invalid field count {count}")

    out = bytearray(TPVOL_MAGIC)
    out.extend(HEADER.pack(version, count))
    for _ in range(count):
        (name_length,) = NAME_LENGTH.unpack_from(source, offset)
        offset += NAME_LENGTH.size
        if name_length == 0 or name_length > 256:
            raise ValueError(f"invalid field name length {name_length}")
        name = source[offset:offset + name_length]
        offset += name_length
        if b"\0" in name:
            raise ValueError("field name contains NUL")
        (sampling,) = struct.unpack_from("<B", source, offset)
        offset += 1
        if sampling > 3:
            raise ValueError(f"invalid sampling code {sampling}")
        origin = VEC3D.unpack_from(source, offset)
        offset += VEC3D.size
        voxel = VEC3D.unpack_from(source, offset)
        offset += VEC3D.size
        dims = DIMS.unpack_from(source, offset)
        offset += DIMS.size
        if any(d <= 0 for d in dims) or any(v <= 0 for v in voxel):
            raise ValueError(f"invalid grid for field {name!r}")
        samples = dims[0] * dims[1] * dims[2]
        values = source[offset:offset + samples * 4]
        if len(values) != samples * 4:
            raise ValueError(f"truncated values for field {name!r}")
        offset += samples * 4

        out.extend(NAME_LENGTH.pack(name_length))
        out.extend(name)
        out.extend(struct.pack("<B", sampling))
        out.extend(VEC3D.pack(*origin))
        out.extend(VEC3D.pack(*voxel))
        out.extend(DIMS.pack(*dims))
        out.extend(values)

    if offset != len(source):
        raise ValueError(f"trailing bytes in .tetov frame ({len(source) - offset})")
    return bytes(out)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=pathlib.Path,
                        help="a .tetov frame or a directory of frame_*.tetov files")
    parser.add_argument("-o", "--output", type=pathlib.Path, required=True,
                        help="output .tpvol path, or directory when input is a directory")
    args = parser.parse_args()

    if args.input.is_dir():
        frames = sorted(args.input.glob("frame_*.tetov"))
        if not frames:
            print(f"no frame_*.tetov files in {args.input}", file=sys.stderr)
            return 2
        args.output.mkdir(parents=True, exist_ok=True)
    else:
        frames = [args.input]
        args.output.parent.mkdir(parents=True, exist_ok=True)

    for frame in frames:
        try:
            payload = translate(frame.read_bytes())
        except (OSError, ValueError) as error:
            print(f"{frame}: {error}", file=sys.stderr)
            return 1
        target = args.output / (frame.stem + ".tpvol") if args.input.is_dir() else args.output
        target.write_bytes(payload)
        print(f"{frame} -> {target}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
