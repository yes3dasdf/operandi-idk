#!/bin/sh
# bench.sh — reproducible validation + benchmark matrix for the path-tracer lab.
#
#   ./bench.sh                     # default: 1280x720, 4 spp, 5 bounces
#   QUICK=1 ./bench.sh             # 640x360, 2 spp, 3 bounces, 3 runs
#   SCENES="cornell complex" ./bench.sh
#   SKIP_VALIDATE=1 SKIP_STAGES=1 ./bench.sh
#   SKIP_PREWARM=1 ./bench.sh     # keep the GPU clock-ramp pass out of the log
#
# Outputs (default under results/):
#   bench_<W>x<H>_spp<S>_b<B>.csv   one row per measured run set
#   bench_<W>x<H>_spp<S>_b<B>.jsonl the same rows as JSON
#   validation.csv                  GPU-vs-CPU and arch-vs-mega parity
#   stages.txt                      per-stage GPU timestamps for the matrix
#   build.txt                       metallib/host compile timings
#
# Rows are appended in the harness; this script truncates its outputs first.
set -eu
cd "$(dirname "$0")"

SCENES=${SCENES:-"cornell simple complex lights"}
WIDTH=${WIDTH:-1280}
HEIGHT=${HEIGHT:-720}
SPP=${SPP:-4}
BOUNCES=${BOUNCES:-5}
RUNS=${RUNS:-5}
WARMUP=${WARMUP:-2}
VAL_WIDTH=${VAL_WIDTH:-160}
VAL_HEIGHT=${VAL_HEIGHT:-90}
VAL_SPP=${VAL_SPP:-16}
VAL_BOUNCES=${VAL_BOUNCES:-5}
OUT=${OUT:-results}

if [ "${QUICK:-0}" = "1" ]; then
  WIDTH=640; HEIGHT=360; SPP=2; BOUNCES=3; RUNS=3; WARMUP=1
fi

mkdir -p "$OUT" build

BENCH_CSV="$OUT/bench_${WIDTH}x${HEIGHT}_spp${SPP}_b${BOUNCES}.csv"
BENCH_JSONL="$OUT/bench_${WIDTH}x${HEIGHT}_spp${SPP}_b${BOUNCES}.jsonl"
VAL_CSV="$OUT/validation.csv"
STAGE_LOG="$OUT/stages.txt"

PT_TIME=1 ./run.sh > build/build.log 2>&1
cat build/build.log
{ echo "date: $(date)"; grep '^build_ms:' build/build.log || true; } > "$OUT/build.txt"

# Ramp the GPU clock before the first measured row. Without this, the first
# config can be 30-70% slower than the same config measured a second later,
# even with --warmup 2: two 640x360 simulations are far too short to leave the
# low-power DVFS state. This pass is unmeasured and deliberately not logged.
if [ "${SKIP_PREWARM:-0}" != "1" ]; then
  echo "== prewarm: ${PREWARM_RUNS:-40} unmeasured runs"
  ./build/ptbench --metallib build/pt.metallib --scene complex --arch mega --backend hw \
    --width "$WIDTH" --height "$HEIGHT" --spp 16 --bounces "$BOUNCES" \
    --runs "${PREWARM_RUNS:-40}" --warmup 0 --bench --no-save > /dev/null
fi

: > "$BENCH_CSV"
: > "$BENCH_JSONL"
: > "$VAL_CSV"
: > "$STAGE_LOG"

configs() {
  echo "mega sw inline"
  echo "mega hw inline"
  echo "wavefront sw split"
  echo "wavefront hw split"
  echo "hybrid sw inline"
  echo "hybrid hw inline"
  echo "hybrid sw split"
  echo "hybrid hw split"
}

run_bench() {
  scene=$1 arch=$2 backend=$3 shadow=$4
  ./build/ptbench --metallib build/pt.metallib --scene "$scene" --arch "$arch" \
    --backend "$backend" --shadow "$shadow" --width "$WIDTH" --height "$HEIGHT" \
    --spp "$SPP" --bounces "$BOUNCES" --runs "$RUNS" --warmup "$WARMUP" \
    --bench --no-save --csv "$BENCH_CSV" --json "$BENCH_JSONL" > /dev/null || exit 1
  # Read by column name, not position: the CSV gained columns over time and
  # positional awk fields silently print the wrong metric when that happens.
  python3 - "$BENCH_CSV" <<'PY'
import csv
import sys
r = list(csv.DictReader(open(sys.argv[1])))[-1]
print(f"  {r['scene']:<8} {r['arch']:<5} {r['backend']:<6} {r['shadow']:<9}"
      f"  median={float(r['gpu_ms_median']):8.3f} ms"
      f"  sd={float(r['gpu_ms_sd']):6.3f}"
      f"  min={float(r['gpu_ms_min']):8.3f}"
      f"  max={float(r['gpu_ms_max']):8.3f}"
      f"  Msamp/s={float(r['samples_per_s'])/1e6:7.1f}")
PY
}

echo "== benchmark: ${WIDTH}x${HEIGHT} spp=${SPP} bounces=${BOUNCES} runs=${RUNS} warmup=${WARMUP}"
for scene in $SCENES; do
  echo "-- scene: $scene"
  configs | while read -r arch backend shadow; do
    run_bench "$scene" "$arch" "$backend" "$shadow"
  done
done

if [ "${SKIP_VALIDATE:-0}" != "1" ]; then
  echo "== validation: ${VAL_WIDTH}x${VAL_HEIGHT} spp=${VAL_SPP} bounces=${VAL_BOUNCES} (CPU oracle + mega-sw parity)"
  for scene in $SCENES; do
    echo "-- scene: $scene"
    configs | while read -r arch backend shadow; do
      VAL_TMP="build/val_${scene}_${arch}_${backend}_${shadow}.log"
      if ! ./build/ptbench --metallib build/pt.metallib --scene "$scene" --arch "$arch" \
           --backend "$backend" --shadow "$shadow" --width "$VAL_WIDTH" --height "$VAL_HEIGHT" \
           --spp "$VAL_SPP" --bounces "$VAL_BOUNCES" --validate --no-save --vcsv "$VAL_CSV" \
           > "$VAL_TMP" 2>&1; then
        cat "$VAL_TMP"
        exit 1
      fi
      grep -E '^validate' "$VAL_TMP" | sed "s/^/  $arch\/$backend\/$shadow /"
      rm -f "$VAL_TMP"
    done
  done
fi

if [ "${SKIP_STAGES:-0}" != "1" ]; then
  echo "== stage profile: ${WIDTH}x${HEIGHT} spp=1 bounces=${BOUNCES} (one pass per stage)"
  for scene in $SCENES; do
    echo "scene=$scene width=$WIDTH height=$HEIGHT spp=1 bounces=$BOUNCES" >> "$STAGE_LOG"
    configs | while read -r arch backend shadow; do
      STAGE_TMP="build/stage_${scene}_${arch}_${backend}_${shadow}.log"
      echo "config=$arch/$backend/$shadow" >> "$STAGE_LOG"
      ./build/ptbench --metallib build/pt.metallib --scene "$scene" --arch "$arch" \
        --backend "$backend" --shadow "$shadow" --width "$WIDTH" --height "$HEIGHT" \
        --spp 1 --bounces "$BOUNCES" --stages --no-save > "$STAGE_TMP" 2>&1 || exit 1
      cat "$STAGE_TMP" >> "$STAGE_LOG"
      # Read this run's log only. Grepping the accumulated log used to relabel
      # the previous config's stages with the current config's name.
      grep -E 'stage timing|^  [a-z]' "$STAGE_TMP" | sed "s/^/  $arch\/$backend\/$shadow /"
      rm -f "$STAGE_TMP"
    done
    echo >> "$STAGE_LOG"
  done
fi

echo "ok: $BENCH_CSV"
echo "ok: $VAL_CSV"
echo "ok: $STAGE_LOG"
echo "== summary"
SUMMARY_STATUS=0
python3 summarize.py "$BENCH_CSV" "$VAL_CSV" > "$OUT/summary.txt" || SUMMARY_STATUS=$?
cat "$OUT/summary.txt"
# Keep the suite green only if the parity gate passed. (A plain `... | tee`
# masks the Python exit status because the shell reports tee's status.)
exit "$SUMMARY_STATUS"
