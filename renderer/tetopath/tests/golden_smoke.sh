#!/bin/sh
# golden_smoke.sh — golden software-film gate (OV0, docs/design/34 §4).
#
# The software oracle is the portable hash set: a rendering/estimator change is
# a deliberate baseline reset, not a silent drift. Hardware hashes are NOT
# golden (intersection order and ULP differ); hardware-vs-software is a
# statistical gate added with OV1.
#
# UPDATE=1 rewrites tests/golden_software.json. Only do that in the same change
# that records the reason for a visible image change.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN="${TETOPATH_BIN:-$ROOT/build/tetopath}"
GOLDEN="${GOLDEN:-$ROOT/tests/golden_software.json}"

if [ ! -x "$BIN" ]; then
  echo "FAIL: $BIN is not executable (run ./build.sh first)" >&2
  exit 1
fi

exec python3 - "$BIN" "$GOLDEN" "${UPDATE:-0}" <<'PY'
import datetime
import json
import os
import subprocess
import sys

binary, golden_path, update = sys.argv[1], sys.argv[2], sys.argv[3] == "1"
cases = [
    # Small and fast on purpose: the gate must run in the ordinary test loop.
    {"fixture": "demo", "res": "160x90", "spp": 2, "depth": 3},
    {"fixture": "materials", "res": "160x90", "spp": 2, "depth": 3},
    {"fixture": "runtime/imported1.mrx", "res": "160x90", "spp": 2, "depth": 3},
    # P7 layered fixture: masked diffuseColor, a multiply group, and a
    # texture-valued roughness layer on one sphere.
    {"fixture": "tests/fixtures/layered-tree.mrx", "res": "160x90", "spp": 2,
     "depth": 3},
]

if os.path.exists(golden_path):
    with open(golden_path, "r", encoding="utf-8") as f:
        saved = json.load(f)
    saved_by_case = {
        (c["fixture"], c["res"], c["spp"], c["depth"]): c["hash"]
        for c in saved.get("cases", [])
    }
else:
    saved_by_case = {}

rows = []
failures = 0
for case in cases:
    cmd = [
        binary,
        "bench",
        case["fixture"],
        "--cpu",
        "--res",
        case["res"],
        "--spp",
        str(case["spp"]),
        "--depth",
        str(case["depth"]),
        "--warmup",
        "0",
        "--runs",
        "1",
        "--json",
        "-",
    ]
    proc = subprocess.run(cmd, text=True, capture_output=True)
    if proc.returncode != 0:
        print(f"FAIL: {case['fixture']}: bench exited {proc.returncode}")
        print(proc.stderr.rstrip(), file=sys.stderr)
        failures += 1
        continue
    try:
        row = json.loads(proc.stdout.strip().splitlines()[-1])
    except (json.JSONDecodeError, IndexError) as exc:
        print(f"FAIL: {case['fixture']}: unreadable bench row: {exc}")
        failures += 1
        continue
    got = row["hash"]
    key = (case["fixture"], case["res"], case["spp"], case["depth"])
    want = saved_by_case.get(key)

    # Determinism: only the measured-run count changes. The image must not.
    repeat_cmd = list(cmd)
    repeat_cmd[repeat_cmd.index("--runs") + 1] = "3"
    repeat_cmd[repeat_cmd.index("--warmup") + 1] = "1"
    repeat = subprocess.run(repeat_cmd, text=True, capture_output=True)
    if repeat.returncode != 0:
        print(f"FAIL: {case['fixture']}: repeat bench exited {repeat.returncode}")
        failures += 1
    else:
        try:
            repeat_row = json.loads(repeat.stdout.strip().splitlines()[-1])
        except (json.JSONDecodeError, IndexError) as exc:
            print(f"FAIL: {case['fixture']}: unreadable repeat row: {exc}")
            failures += 1
        else:
            if repeat_row["hash"] != got:
                print(
                    f"FAIL: {case['fixture']}: run count changed the image "
                    f"({got} vs {repeat_row['hash']})"
                )
                failures += 1

    if update:
        rows.append(dict(case, hash=got))
        continue
    if want is None:
        print(f"FAIL: {case['fixture']}: missing golden hash (UPDATE=1 to add)")
        failures += 1
    elif got != want:
        print(
            f"FAIL: {case['fixture']}: software hash drifted "
            f"(want {want}, got {got})"
        )
        failures += 1
    else:
        print(f"PASS: {case['fixture']} {case['res']} {got}")

if update:
    doc = {
        "schema": 1,
        "estimator": datetime.date.today().isoformat(),
        "note": (
            "Software oracle hashes. A change here is a deliberate image/"
            "estimator reset; record the reason in PROJECT.md and keep the "
            "pre-change baseline. Never compare hardware hashes to this set."
        ),
        "cases": rows,
    }
    with open(golden_path, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=2)
        f.write("\n")
    print(f"wrote {golden_path} ({len(rows)} cases)")
    raise SystemExit(0)

if failures:
    print(f"FAIL: golden_smoke: {failures} case(s) failed", file=sys.stderr)
    raise SystemExit(1)
print(f"PASS: golden_smoke ({len(cases)} cases)")
PY
