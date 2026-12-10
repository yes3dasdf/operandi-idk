#!/bin/sh
# gpu_bench.sh — OV0 benchmark contract (docs/design/34 §4 OV0, §7).
#
# One command produces one immutable raw artifact: an interleaved, repeated
# matrix with an in-process prewarm and JSONL rows. Absolute GPU milliseconds
# move with clock state; only same-session ranges and ratios are claims.
#
# Usage:
#   tools/gpu_bench.sh [output-dir]
#
# Environment knobs (defaults are the baseline protocol):
#   BIN=build/tetopath          renderer binary
#   FIXTURES="demo materials runtime/imported1.mrx"
#   RES=640x360  SPP=2  DEPTH=3
#   REPEATS=3    RUNS=5 WARMUP=2
#   PREWARM_MS=1500 PREWARM_RES=1280x720 PREWARM_SPP=16
#   FORCE=1      overwrite an existing output directory
#
# The output directory is never reused silently: a later toolchain must not
# overwrite the pre-overhaul baseline. Copy it aside or pass a new path.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

BIN="${BIN:-$ROOT/build/tetopath}"
FIXTURES="${FIXTURES:-demo materials runtime/imported1.mrx}"
RES="${RES:-640x360}"
SPP="${SPP:-2}"
DEPTH="${DEPTH:-3}"
REPEATS="${REPEATS:-3}"
RUNS="${RUNS:-5}"
WARMUP="${WARMUP:-2}"
PREWARM_MS="${PREWARM_MS:-1500}"
PREWARM_RES="${PREWARM_RES:-1280x720}"
PREWARM_SPP="${PREWARM_SPP:-16}"
TRAVERSE_LIST="${TRAVERSE_LIST:-hw sw}"
FORCE="${FORCE:-0}"

if [ ! -x "$BIN" ]; then
  echo "error: $BIN is not executable (run ./build.sh first)" >&2
  exit 1
fi

OUT="${1:-$ROOT/bench/tetopath_results/$(date +%Y-%m-%d)}"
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
  echo "  \"commit\": \"$COMMIT\","
  echo "  \"dirty\": \"$DIRTY\","
  echo "  \"os\": \"$OS\","
  echo "  \"metal\": \"$(printf '%s' "$METAL" | sed 's/\\/\\\\/g; s/"/\\"/g')\","
  echo "  \"device\": \"$(printf '%s' "$GPU" | sed 's/\\/\\\\/g; s/"/\\"/g')\","
  echo "  \"fixtures\": \"$FIXTURES\","
  echo "  \"res\": \"$RES\","
  echo "  \"spp\": $SPP,"
  echo "  \"depth\": $DEPTH,"
  echo "  \"repeats\": $REPEATS,"
  echo "  \"runs\": $RUNS,"
  echo "  \"warmup\": $WARMUP,"
  echo "  \"prewarm_ms\": $PREWARM_MS,"
  echo "  \"prewarm_res\": \"$PREWARM_RES\","
  echo "  \"prewarm_spp\": $PREWARM_SPP,"
  echo "  \"traverse\": \"$TRAVERSE_LIST\""
  echo "}"
} >"$OUT/meta.json"

echo "gpu_bench: $OUT"
echo "  commit $COMMIT (dirty: $DIRTY), $RES, ${SPP}spp, depth $DEPTH"
echo "  prewarm ${PREWARM_MS}ms at $PREWARM_RES/${PREWARM_SPP}spp"
echo "  $REPEATS repeats x $RUNS runs, $WARMUP discard warmups, interleaved"

# One clock-state prewarm per fixture, before the measured matrix. The rows are
# written to /dev/null: this pass is not a measurement.
for fixture in $FIXTURES; do
  for traverse in $TRAVERSE_LIST; do
    echo "  prewarm $fixture ($traverse)"
    "$BIN" bench "$fixture" --res "$PREWARM_RES" --spp "$PREWARM_SPP" \
      --depth "$DEPTH" --prewarm-ms "$PREWARM_MS" --warmup 0 --runs 1 \
      --traverse "$traverse" --json /dev/null
  done
done

# Interleave configurations (hardware and software traversal by default). The
# whole matrix repeats so drift is visible per repeat.
repeat=0
while [ "$repeat" -lt "$REPEATS" ]; do
  for fixture in $FIXTURES; do
    for traverse in $TRAVERSE_LIST; do
      echo "  repeat $repeat: $fixture ($traverse)"
      "$BIN" bench "$fixture" --res "$RES" --spp "$SPP" --depth "$DEPTH" \
        --warmup "$WARMUP" --runs "$RUNS" --traverse "$traverse" \
        --repeat "$repeat" --json "$RAW"
    done
  done
  repeat=$((repeat + 1))
done

echo
python3 "$ROOT/tools/gpu_bench_summary.py" "$RAW"
echo "raw: $RAW"
