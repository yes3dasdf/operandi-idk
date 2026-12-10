#!/bin/sh
# caustic_bench.sh — OV3.5 caustic-lab row (docs/design/36 §8).
#
# Interleaves `caustics off` and `caustics on` for the same fixture with the
# OV0 protocol: idle machine, prewarm, repeats, discards. The output is a raw
# JSONL artifact, never a rewritten golden. OV3.5 makes no speedup claim; the
# row reports `caustic_build_ms`, `caustic_deposited`, and the off/on cost.
#
# Usage:
#   tools/caustic_bench.sh [output-dir]
#
# Environment knobs:
#   BIN=build/tetopath
#   FIXTURE=tests/fixtures/caustic-lab.mrx
#   RES=640x360 SPP=2 DEPTH=3
#   PHOTONS=1048576 RADIUS=0.004 BOUNCES=8
#   REPEATS=3 RUNS=5 WARMUP=2
#   PREWARM_MS=1500 PREWARM_RES=1280x720 PREWARM_SPP=16
#   FORCE=1      overwrite an existing output directory
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

BIN="${BIN:-$ROOT/build/tetopath}"
FIXTURE="${FIXTURE:-tests/fixtures/caustic-lab.mrx}"
RES="${RES:-640x360}"
SPP="${SPP:-2}"
DEPTH="${DEPTH:-3}"
PHOTONS="${PHOTONS:-1048576}"
RADIUS="${RADIUS:-0.004}"
BOUNCES="${BOUNCES:-8}"
REPEATS="${REPEATS:-3}"
RUNS="${RUNS:-5}"
WARMUP="${WARMUP:-2}"
PREWARM_MS="${PREWARM_MS:-1500}"
PREWARM_RES="${PREWARM_RES:-1280x720}"
PREWARM_SPP="${PREWARM_SPP:-16}"
FORCE="${FORCE:-0}"

if [ ! -x "$BIN" ]; then
  echo "error: $BIN is not executable (run ./build.sh first)" >&2
  exit 1
fi
if [ ! -f "$FIXTURE" ]; then
  echo "error: caustic fixture not found: $FIXTURE" >&2
  exit 1
fi

OUT="${1:-$ROOT/bench/tetopath_results/$(date +%Y-%m-%d)-ov35}"
if [ -e "$OUT/raw.jsonl" ] && [ "$FORCE" != "1" ]; then
  echo "error: $OUT/raw.jsonl already exists." >&2
  echo "       a baseline is immutable; pass FORCE=1 or choose another dir." >&2
  exit 1
fi
mkdir -p "$OUT"
RAW="$OUT/raw.jsonl"
: >"$RAW"

COMMIT=$(git rev-parse --short HEAD 2>/dev/null || echo "unknown")
DIRTY="no"
if [ -n "$(git status --porcelain 2>/dev/null || true)" ]; then DIRTY="yes"; fi
OS=$(sw_vers -productVersion 2>/dev/null || echo "unknown")
METAL=$(xcrun -sdk macosx metal --version 2>/dev/null | tr '\n' ' ' || true)
GPU=$("$BIN" gpu 2>/dev/null | tr '\n' ' ' || true)

{
  echo "{"
  echo "  \"schema\": 1,"
  echo "  \"phase\": \"OV3.5\","
  echo "  \"commit\": \"$COMMIT\","
  echo "  \"dirty\": \"$DIRTY\","
  echo "  \"os\": \"$OS\","
  echo "  \"metal\": \"$(printf '%s' "$METAL" | sed 's/\\/\\\\/g; s/"/\\"/g')\","
  echo "  \"device\": \"$(printf '%s' "$GPU" | sed 's/\\/\\\\/g; s/"/\\"/g')\","
  echo "  \"fixture\": \"$FIXTURE\","
  echo "  \"res\": \"$RES\","
  echo "  \"spp\": $SPP,"
  echo "  \"depth\": $DEPTH,"
  echo "  \"photons\": $PHOTONS,"
  echo "  \"radius_scale\": $RADIUS,"
  echo "  \"bounces\": $BOUNCES,"
  echo "  \"repeats\": $REPEATS,"
  echo "  \"runs\": $RUNS,"
  echo "  \"warmup\": $WARMUP,"
  echo "  \"prewarm_ms\": $PREWARM_MS,"
  echo "  \"prewarm_res\": \"$PREWARM_RES\","
  echo "  \"prewarm_spp\": $PREWARM_SPP"
  echo "}"
} >"$OUT/meta.json"

echo "caustic_bench: $OUT"
echo "  commit $COMMIT (dirty: $DIRTY), $RES, ${SPP}spp, depth $DEPTH"
echo "  $PHOTONS photons, radius $RADIUS, $BOUNCES bounces"
echo "  $REPEATS repeats x $RUNS runs, $WARMUP discard warmups, off/on interleaved"

# Clock-state prewarm before any measurement, for both modes.
for mode in off on; do
  extra=""
  if [ "$mode" = "on" ]; then extra="--caustics"; fi
  echo "  prewarm caustics $mode"
  "$BIN" bench "$FIXTURE" --res "$PREWARM_RES" --spp "$PREWARM_SPP" \
    --depth "$DEPTH" --prewarm-ms "$PREWARM_MS" --warmup 0 --runs 1 \
    $extra --caustic-photons "$PHOTONS" --caustic-radius "$RADIUS" \
    --caustic-bounces "$BOUNCES" --json /dev/null
done

repeat=0
while [ "$repeat" -lt "$REPEATS" ]; do
  for mode in off on; do
    extra=""
    if [ "$mode" = "on" ]; then extra="--caustics"; fi
    echo "  repeat $repeat: caustics $mode"
    "$BIN" bench "$FIXTURE" --res "$RES" --spp "$SPP" --depth "$DEPTH" \
      --warmup "$WARMUP" --runs "$RUNS" --repeat "$repeat" \
      $extra --caustic-photons "$PHOTONS" --caustic-radius "$RADIUS" \
      --caustic-bounces "$BOUNCES" --json "$RAW"
  done
  repeat=$((repeat + 1))
done

echo
python3 "$ROOT/tools/gpu_bench_summary.py" "$RAW"
echo "raw: $RAW"
