#!/bin/sh
# gpu_sweep.sh — OV2 scheduling sweep (docs/design/34 §4 OV2, §7).
#
# Interleaves dispatch configurations and repeats the whole matrix, so a
# threadgroup/tile/spp-batch claim comes from the same session. The sample
# stream is unchanged by these knobs: the JSONL `hash` column must stay equal
# for a fixed spp, which is the image-unchanged gate.
#
# Usage:
#   tools/gpu_sweep.sh [output-dir]
#
# Environment:
#   BIN=build/tetopath
#   FIXTURES="demo materials runtime/imported1.mrx"
#   CONFIGS="16x16:4 8x8:4 16x8:4 32x8:4 16x16:1 16x16:2 16x16:4 16x16:8"
#           each entry is THREADGROUP:SPP_PER_PASS
#   RES=640x360 SPP=4 DEPTH=3
#   REPEATS=3 RUNS=3 WARMUP=2
#   PREWARM_MS=1500 PREWARM_RES=1280x720 PREWARM_SPP=16
#   TRAVERSE=hw
#   FORCE=1 overwrite an existing output directory
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

BIN="${BIN:-$ROOT/build/tetopath}"
FIXTURES="${FIXTURES:-demo materials runtime/imported1.mrx}"
CONFIGS="${CONFIGS:-16x16:4 8x8:4 16x8:4 32x8:4 16x16:1 16x16:2 16x16:4 16x16:8}"
RES="${RES:-640x360}"
SPP="${SPP:-4}"
DEPTH="${DEPTH:-3}"
REPEATS="${REPEATS:-3}"
RUNS="${RUNS:-3}"
WARMUP="${WARMUP:-2}"
PREWARM_MS="${PREWARM_MS:-1500}"
PREWARM_RES="${PREWARM_RES:-1280x720}"
PREWARM_SPP="${PREWARM_SPP:-16}"
TRAVERSE="${TRAVERSE:-hw}"
FORCE="${FORCE:-0}"

if [ ! -x "$BIN" ]; then
  echo "error: $BIN is not executable (run ./build.sh first)" >&2
  exit 1
fi

OUT="${1:-$ROOT/bench/tetopath_results/$(date +%Y-%m-%d)-sweep}"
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
  echo "  \"phase\": \"OV2\","
  echo "  \"commit\": \"$COMMIT\","
  echo "  \"dirty\": \"$DIRTY\","
  echo "  \"os\": \"$OS\","
  echo "  \"metal\": \"$(printf '%s' "$METAL" | sed 's/\\/\\\\/g; s/"/\\"/g')\","
  echo "  \"device\": \"$(printf '%s' "$GPU" | sed 's/\\/\\\\/g; s/"/\\"/g')\","
  echo "  \"fixtures\": \"$FIXTURES\","
  echo "  \"configs\": \"$CONFIGS\","
  echo "  \"res\": \"$RES\","
  echo "  \"spp\": $SPP,"
  echo "  \"depth\": $DEPTH,"
  echo "  \"repeats\": $REPEATS,"
  echo "  \"runs\": $RUNS,"
  echo "  \"warmup\": $WARMUP,"
  echo "  \"prewarm_ms\": $PREWARM_MS,"
  echo "  \"prewarm_res\": \"$PREWARM_RES\","
  echo "  \"prewarm_spp\": $PREWARM_SPP,"
  echo "  \"traverse\": \"$TRAVERSE\""
  echo "}"
} >"$OUT/meta.json"

echo "gpu_sweep: $OUT"
echo "  commit $COMMIT (dirty: $DIRTY), $RES, ${SPP}spp, depth $DEPTH"
echo "  $REPEATS repeats x $RUNS runs, $WARMUP discard warmups, interleaved"
echo "  configs: $CONFIGS"

for fixture in $FIXTURES; do
  echo "  prewarm $fixture"
  "$BIN" bench "$fixture" --res "$PREWARM_RES" --spp "$PREWARM_SPP" \
    --depth "$DEPTH" --prewarm-ms "$PREWARM_MS" --warmup 0 --runs 1 \
    --traverse "$TRAVERSE" --json /dev/null
done

repeat=0
while [ "$repeat" -lt "$REPEATS" ]; do
  for fixture in $FIXTURES; do
    for config in $CONFIGS; do
      tg=${config%%:*}
      sppp=${config##*:}
      echo "  repeat $repeat: $fixture tg=$tg spp_per_pass=$sppp"
      "$BIN" bench "$fixture" --res "$RES" --spp "$SPP" --depth "$DEPTH" \
        --warmup "$WARMUP" --runs "$RUNS" --traverse "$TRAVERSE" \
        --tg "$tg" --spp-per-pass "$sppp" --repeat "$repeat" --json "$RAW"
    done
  done
  repeat=$((repeat + 1))
done

echo
python3 "$ROOT/tools/gpu_bench_summary.py" "$RAW"
echo "raw: $RAW"
