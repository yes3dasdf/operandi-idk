#!/bin/sh
# osl_bench.sh — M0 fixed-image baseline and benchmark gate (docs/design/29
# §9/§10, docs/design/29-osl-gpu-compiler.md O0a).
#
# The CPU oracle hash is the portable target: it is the image M1's generated
# Metal kernel must reproduce on the same machine, and it is the regression
# anchor for the hand-written M0 kernel. Hardware hashes are recorded with the
# device/toolchain because they are machine-local (the golden_smoke policy);
# the ordinary loop checks Metal determinism but does not gate the image.
# OSL_BENCH_STRICT_METAL=1 enables the M0/M1 bit-exact comparison on the
# reference machine.
#
# UPDATE=1 rewrites tests/osl_baseline.json. Do that only in the change that
# records the reason for a visible image change.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN="${TETOPATH_BIN:-$ROOT/build/tetopath}"
BASELINE="${OSL_BASELINE:-$ROOT/tests/osl_baseline.json}"
FIXTURE="$ROOT/tests/fixtures/mandelbulb.mrx"
RES="${OSL_BENCH_RES:-640x360}"
SPP="${OSL_BENCH_SPP:-16}"
DEPTH="${OSL_BENCH_DEPTH:-2}"
CPU_RUNS="${OSL_BENCH_CPU_RUNS:-1}"
METAL_WARMUP="${OSL_BENCH_METAL_WARMUP:-1}"
METAL_RUNS="${OSL_BENCH_METAL_RUNS:-2}"

if [ ! -x "$BIN" ]; then
  echo "FAIL: $BIN is not executable (run ./build.sh first)" >&2
  exit 1
fi
if [ ! -f "$FIXTURE" ]; then
  echo "FAIL: fixture missing: $FIXTURE" >&2
  exit 1
fi

exec python3 - "$BIN" "$BASELINE" "$FIXTURE" "$RES" "$SPP" "$DEPTH" \
  "$CPU_RUNS" "$METAL_WARMUP" "$METAL_RUNS" "${UPDATE:-0}" \
  "${OSL_BENCH_STRICT_METAL:-0}" <<'PY'
import json
import os
import re
import subprocess
import sys

(binary, baseline_path, fixture, res, spp, depth, cpu_runs, metal_warmup,
 metal_runs, update, strict_metal) = sys.argv[1:12]
cpu_runs = int(cpu_runs)
metal_warmup = int(metal_warmup)
metal_runs = int(metal_runs)
update = update == "1"
strict_metal = strict_metal == "1"
spp = int(spp)
depth = int(depth)
width, height = (int(v) for v in res.split("x"))

HASH_RE = re.compile(r"^0x[0-9a-f]{16}$")


def run_bench(backend, warmup, runs):
    cmd = [
        binary, "bench", fixture,
        "--res", res, "--spp", str(spp), "--depth", str(depth),
        "--warmup", str(warmup), "--runs", str(runs),
        "--json", "-",
    ]
    if backend == "cpu":
        cmd.append("--cpu")
    proc = subprocess.run(cmd, text=True, capture_output=True)
    if proc.returncode != 0:
        return None, proc.stderr.strip() or f"exit {proc.returncode}"
    try:
        return json.loads(proc.stdout.strip().splitlines()[-1]), ""
    except (json.JSONDecodeError, IndexError) as exc:
        return None, f"unreadable bench row: {exc}"


def validate(row, backend):
    errors = []
    if row.get("backend") != backend:
        errors.append(f"backend {row.get('backend')!r} != {backend!r}")
    if row.get("width") != width or row.get("height") != height:
        errors.append(
            f"extent {row.get('width')}x{row.get('height')} != {res}")
    if row.get("spp") != spp:
        errors.append(f"spp {row.get('spp')} != {spp}")
    expected_samples = width * height * spp
    if row.get("samples") != expected_samples:
        errors.append(
            f"samples {row.get('samples')} != {expected_samples} "
            "(adaptive or a retained film changed the frame)")
    if not HASH_RE.match(str(row.get("hash", ""))):
        errors.append(f"unexpected hash {row.get('hash')!r}")
    return errors


saved = {}
if os.path.exists(baseline_path):
    with open(baseline_path, "r", encoding="utf-8") as f:
        saved = json.load(f)

failures = 0

# ── CPU oracle: the portable fixed image ──────────────────────────────────
cpu_row, cpu_err = run_bench("cpu", 0, cpu_runs)
if cpu_row is None:
    print(f"FAIL: cpu bench: {cpu_err}", file=sys.stderr)
    raise SystemExit(1)
for error in validate(cpu_row, "cpu"):
    print(f"FAIL: cpu {error}", file=sys.stderr)
    failures += 1
cpu_hash = cpu_row["hash"]
cpu_ms = float(cpu_row.get("ms_median", 0.0))

want_cpu = saved.get("cpu", {}).get("hash")
if update:
    pass
elif want_cpu is None:
    print("FAIL: cpu missing baseline hash (UPDATE=1 to add)", file=sys.stderr)
    failures += 1
elif cpu_hash != want_cpu:
    print(
        f"FAIL: cpu hash drifted (want {want_cpu}, got {cpu_hash})",
        file=sys.stderr,
    )
    failures += 1
else:
    print(f"PASS: cpu {res} {spp}spp hash={cpu_hash} median={cpu_ms:.1f} ms")

# ── Metal: the M0 image M1 must reproduce on this machine ────────────────
metal_row, metal_err = run_bench("metal", metal_warmup, metal_runs)
metal_doc = None
if metal_row is None:
    if "no Metal device" in metal_err:
        print("SKIP: metal (no device)")
    else:
        print(f"FAIL: metal bench: {metal_err}", file=sys.stderr)
        failures += 1
else:
    for error in validate(metal_row, "metal"):
        print(f"FAIL: metal {error}", file=sys.stderr)
        failures += 1
    metal_hash = metal_row["hash"]
    metal_ms = float(metal_row.get("ms_median", 0.0))
    metal_device = metal_row.get("device", "")

    # The benchmark row carries the last run only, so run the same config again
    # and require the hash to match. This catches a non-deterministic stream
    # without trusting a single row.
    repeat_row, repeat_err = run_bench("metal", metal_warmup, metal_runs)
    if repeat_row is None:
        print(f"FAIL: metal repeat: {repeat_err}", file=sys.stderr)
        failures += 1
    elif repeat_row.get("hash") != metal_hash:
        print(
            f"FAIL: metal image is not deterministic "
            f"({metal_hash} vs {repeat_row.get('hash')})",
            file=sys.stderr,
        )
        failures += 1

    metal_doc = {
        "hash": metal_hash,
        "device": metal_device,
        "ms_median": round(metal_ms, 3),
        "note": (
            "Machine-local M0 target for the M1 bit-exact comparison. "
            "Hardware hashes are not portable; compare only on the same "
            "device and toolchain."
        ),
    }

    want = saved.get("metal", {})
    if update:
        pass
    elif not want.get("hash"):
        print("PASS: metal hash recorded locally (no baseline yet)")
    elif want.get("device") and want["device"] != metal_device:
        print(
            f"SKIP: metal hash ({metal_device} != baseline {want['device']})")
    elif not strict_metal:
        # Hardware hashes are machine-local (the golden_smoke policy), so the
        # ordinary test loop checks determinism but does not gate the image.
        print(
            f"PASS: metal {res} {spp}spp hash={metal_hash} "
            f"median={metal_ms:.1f} ms device={metal_device} "
            "(set OSL_BENCH_STRICT_METAL=1 to gate)")
    elif metal_hash != want["hash"]:
        print(
            f"FAIL: metal hash drifted on {metal_device} "
            f"(want {want['hash']}, got {metal_hash})",
            file=sys.stderr,
        )
        failures += 1
    else:
        print(
            f"PASS: metal {res} {spp}spp hash={metal_hash} "
            f"median={metal_ms:.1f} ms device={metal_device} (strict)")

    if cpu_ms > 0.0 and metal_ms > 0.0:
        print(f"ratio: cpu/metal = {cpu_ms / metal_ms:.1f}x")

if update:
    doc = {
        "schema": 1,
        "case": {
            "fixture": "tests/fixtures/mandelbulb.mrx",
            "res": res,
            "spp": spp,
            "depth": depth,
        },
        "cpu": {
            "hash": cpu_hash,
            "note": (
                "Portable software-oracle image. A change here is a "
                "deliberate M0/M1 image reset; record the reason in "
                "PROJECT.md."
            ),
        },
    }
    if metal_doc is None and saved.get("metal", {}).get("hash"):
        doc["metal"] = saved["metal"]
    elif metal_doc is not None:
        doc["metal"] = metal_doc
    with open(baseline_path, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=2)
        f.write("\n")
    print(f"wrote {baseline_path}")

if failures:
    print(f"FAIL: osl_bench: {failures} check(s) failed", file=sys.stderr)
    raise SystemExit(1)
print("PASS: osl_bench")
PY
