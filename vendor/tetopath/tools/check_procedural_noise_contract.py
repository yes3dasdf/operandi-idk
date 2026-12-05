#!/usr/bin/env python3
"""Audit the procedural-noise contract table.

`include/tetopath/material.h` owns the authored-name -> (group, family, fitted)
table. This check is self-contained: the expected contract is recorded below,
so a renamed group, a moved family, or a changed fitted flag fails the build.
It is a source-level audit only; it never reads a vendor package.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HEADER = ROOT / "include/tetopath/material.h"
GROUP_COUNT = 9
FITTED = {"boxnoise3d", "cellnoise3d"}

# The shipped contract: authored name -> (contract group, fitted).
EXPECTED = {
    "value": ("kNoiseValue", True),
    "boxnoise3d": ("kNoiseProceduralCore3d", True),
    "cellnoise3d": ("kNoiseProceduralCore3d", True),
    "modnoise3d": ("kNoiseProceduralCore3d", False),
    "vlnoise3d": ("kNoiseProceduralCore3d", False),
    "boxnoise4d": ("kNoiseProceduralCore4d", False),
    "cellnoise4d": ("kNoiseProceduralCore4d", False),
    "modnoise4d": ("kNoiseProceduralCore4d", False),
    "vlnoise4d": ("kNoiseProceduralCore4d", False),
    "dentsnoise": ("kNoiseProceduralDents", False),
    "fbmnoise": ("kNoiseProceduralFbm", False),
    "buyanoise": ("kNoiseProceduralFbm", False),
    "ridgedmultifractalnoise": ("kNoiseProceduralFbm", False),
    "displacedvoronoi3d": ("kNoiseProceduralFbm", False),
    "displacedvoronoi4d": ("kNoiseProceduralFbm", False),
    "cellvoronoi": ("kNoiseProceduralBoolCore", False),
    "noisenoise": ("kNoiseProceduralBoolCore", False),
    "turbulencenoise": ("kNoiseProceduralBoolCore", False),
    "voronoi": ("kNoiseProceduralVoronoi", False),
    "blisteredturbulence": ("kNoiseProceduralRamp", False),
    "wavyturbulence": ("kNoiseProceduralRamp", False),
    "cranalnoise": ("kNoiseProceduralRamp", False),
    "firenoise": ("kNoiseProceduralRamp", False),
    "hamanoise": ("kNoiseProceduralRamp", False),
    "lukanoise": ("kNoiseProceduralRamp", False),
    "nakinoise": ("kNoiseProceduralRamp", False),
    "nutousnoise": ("kNoiseProceduralRamp", False),
    "pezonoise": ("kNoiseProceduralRamp", False),
    "poxonoise": ("kNoiseProceduralRamp", False),
    "semanoise": ("kNoiseProceduralRamp", False),
    "stuplnoise": ("kNoiseProceduralRamp", False),
    "displacedturbulence": ("kNoiseProceduralRamp", False),
    "obernoise": ("kNoiseProceduralRampExtra", False),
    "zadanoise": ("kNoiseProceduralRampExtra", False),
    "electricnoise": ("kNoiseProceduralRaw", False),
    "gaseousnoise": ("kNoiseProceduralRaw", False),
}


def die(msg):
    sys.stderr.write("check_procedural_noise_contract: error: %s\n" % msg)
    raise SystemExit(1)


def read_text(path):
    try:
        return path.read_text(encoding="utf-8")
    except OSError as exc:
        die("cannot read %s: %s" % (path, exc))


def group_tails(header):
    tails = {}
    for name, tail in re.findall(
            r"(kNoiseProcedural\w+)\s*=\s*\d+,\s*//\s*(\S+)", header):
        tails[name] = tail
    if len(tails) != GROUP_COUNT:
        die("expected %d procedural contract groups, found %d"
            % (GROUP_COUNT, len(tails)))
    return tails


def family_table(header):
    try:
        start = header.index("kNoiseFamilies[] = {")
        end = header.index("};", start)
    except ValueError:
        die("kNoiseFamilies[] table not found in material.h")
    block = header[start:end]
    rows = re.findall(
        r'\{\s*"([a-z0-9]+)"\s*,\s*(kNoise\w+)\s*,\s*'
        r'(kNoiseFamily\w+)\s*,\s*(true|false)\s*\}', block, re.S)
    if not rows:
        die("kNoiseFamilies[] table parsed empty")
    return rows


def main():
    header = read_text(HEADER)
    group_tails(header)
    rows = family_table(header)
    if len(rows) != len(EXPECTED):
        die("expected %d table entries, found %d" % (len(EXPECTED), len(rows)))

    names = [r[0] for r in rows]
    if len(set(names)) != len(names):
        die("duplicate authored name in kNoiseFamilies")
    families = [r[2] for r in rows]
    if len(set(families)) != len(families):
        die("duplicate family id in kNoiseFamilies")

    table = {name: (group, fitted == "true") for name, group, _family, fitted in rows}
    if table.get("value", (None,))[0] != "kNoiseValue":
        die("Value must map to kNoiseValue")

    missing = set(EXPECTED) - set(table)
    extra = set(table) - set(EXPECTED)
    if missing:
        die("table names missing from the contract: %s" % sorted(missing))
    if extra:
        die("contract names missing from the table: %s" % sorted(extra))

    for name, want in EXPECTED.items():
        if table[name] != want:
            die("%s: %r != expected %r" % (name, table[name], want))
        if name != "value" and table[name][1] != (name in FITTED):
            die("%s: fitted flag disagrees with FITTED" % name)

    print("procedural noise contract: PASS (%d names, %d groups, %d fitted)"
          % (len(rows), GROUP_COUNT, len(FITTED)))


if __name__ == "__main__":
    main()
