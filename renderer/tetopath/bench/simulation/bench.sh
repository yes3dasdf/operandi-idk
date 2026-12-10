#!/bin/sh
# bench.sh — reproducible validation + G1 benchmark matrix for the smoke lab.
#
#   ./bench.sh                        # full G1 matrix (3 grids x 3 budgets x 2 solvers x 2 samples)
#   QUICK=1 ./bench.sh                # one grid, two budgets, short validation
#   GRIDS="48,120,48" ITERS="30 60" ./bench.sh
#   SOLVERS="sor" SAMPLES="buffer" ./bench.sh
#   OMEGA=1.2 ./bench.sh              # override the per-solver default relaxation
#   SKIP_VALIDATE=1 SKIP_STAGES=1 ./bench.sh
#
# Axes:
#   GRIDS    cell dims, one per benchmark file       (default 32,80,32 48,120,48 64,160,64)
#   ITERS    pressure sweeps per frame               (default 10 30 60)
#   SOLVERS  sor jacobi                              (default both)
#   SAMPLES  buffer texture                          (default both; texture needs fp32 filtering)
#
# Outputs (default under results/):
#   bench_<NXxNYxNZ>.csv   benchmark rows (all solver/budget/sample combinations)
#   bench_<NXxNYxNZ>.jsonl the same rows as JSON
#   validation.csv         CPU-vs-Metal field parity, one row per solver/sample
#   stages.txt             per-stage CPU/Metal timings
#   summary.txt            compact matrix + parity verdict
#   build.txt              metallib/host compile timings
#
# Rows are appended by the harness; this script truncates its outputs first.
set -eu
cd "$(dirname "$0")"

GRIDS=${GRIDS:-"32,80,32 48,120,48 64,160,64"}
ITERS=${ITERS:-"10 30 60"}
SOLVERS=${SOLVERS:-"sor jacobi"}
SAMPLES=${SAMPLES:-"buffer texture"}
OMEGA=${OMEGA:-}
HASH_ARG=${HASH_ARG:-}
RUNS=${RUNS:-5}
WARMUP=${WARMUP:-2}
OUT=${OUT:-results}

# Validation runs at a fixed budget so parity rows stay comparable across
# benchmark matrices; benchmark rows still sweep ITERS.
VAL_FRAMES=${VAL_FRAMES:-24}
VAL_ITERS=${VAL_ITERS:-60}
STAGE_RUNS=${STAGE_RUNS:-5}
TOLERANCE=${TOLERANCE:-1e-4}
VEL_TOLERANCE=${VEL_TOLERANCE:-1e-4}
TEXTURE_TOLERANCE=${TEXTURE_TOLERANCE:-5e-3}
TEXTURE_VEL_TOLERANCE=${TEXTURE_VEL_TOLERANCE:-5e-4}

if [ "${QUICK:-0}" = "1" ]; then
  GRIDS="48,120,48"
  ITERS="10 60"
  RUNS=3; WARMUP=1; VAL_FRAMES=6; STAGE_RUNS=2
fi

MAIN_GRID=${MAIN_GRID:-48,120,48}

mkdir -p "$OUT" build

SIM_TIME=1 ./run.sh > build/build.log 2>&1
cat build/build.log
{ echo "date: $(date)"; grep '^build_ms:' build/build.log || true; } > "$OUT/build.txt"

BENCH_FILES=""
for grid in $GRIDS; do
  tag=$(echo "$grid" | tr ',' 'x')
  BENCH_FILES="$BENCH_FILES $OUT/bench_${tag}.csv"
  : > "$OUT/bench_${tag}.csv"
  : > "$OUT/bench_${tag}.jsonl"
done
VAL_CSV="$OUT/validation.csv"
STAGE_LOG="$OUT/stages.txt"
: > "$VAL_CSV"
: > "$STAGE_LOG"

# Texture sampling is an opt-in fast path; skip it on devices without fp32
# filtering instead of failing the whole matrix.
if echo "$SAMPLES" | grep -q texture; then
  if ! ./build/simbench --metallib build/sim.metallib --backend metal \
      --dims "$MAIN_GRID" --sample texture --runs 1 --warmup 0 \
      > /dev/null 2>&1; then
    echo "== texture sampling unavailable on this device; skipping texture rows"
    SAMPLES=$(echo "$SAMPLES" | tr ' ' '\n' | grep -vx texture | tr '\n' ' ')
    [ -n "$(echo "$SAMPLES" | tr -d ' ')" ] || SAMPLES=buffer
  fi
fi

# Leave the low-power GPU state before the first measured Metal row. This pass
# is unmeasured and deliberately not logged.
if [ "${SKIP_PREWARM:-0}" != "1" ]; then
  echo "== prewarm: ${PREWARM_RUNS:-20} unmeasured Metal frames"
  ./build/simbench --metallib build/sim.metallib --backend metal --dims "$MAIN_GRID" \
    --iterations 60 --runs "${PREWARM_RUNS:-20}" --warmup 0 > /dev/null
fi

omega_arg() {
  if [ -n "$OMEGA" ]; then
    echo "--omega $OMEGA"
  fi
}

run_bench() {
  backend=$1
  grid=$2
  solver=$3
  iters=$4
  sample=$5
  tag=$(echo "$grid" | tr ',' 'x')
  # shellcheck disable=SC2046
  ./build/simbench --metallib build/sim.metallib --backend "$backend" \
    --dims "$grid" --iterations "$iters" --solver "$solver" --sample "$sample" \
    $(omega_arg) --runs "$RUNS" --warmup "$WARMUP" ${HASH_ARG:-} \
    --csv "$OUT/bench_${tag}.csv" --json "$OUT/bench_${tag}.jsonl" \
    --threads "${THREADS:-0}"
}

echo "== benchmark matrix: grids=[$GRIDS] iterations=[$ITERS] solvers=[$SOLVERS] samples=[$SAMPLES]"
echo "-- cpu pass (the oracle always samples buffers)"
for grid in $GRIDS; do
  for solver in $SOLVERS; do
    for iters in $ITERS; do
      run_bench cpu "$grid" "$solver" "$iters" buffer
    done
  done
done

echo "-- metal pass"
for grid in $GRIDS; do
  for solver in $SOLVERS; do
    for iters in $ITERS; do
      for sample in $SAMPLES; do
        run_bench metal "$grid" "$solver" "$iters" "$sample"
      done
    done
  done
done

VALIDATION_FAILED=0
if [ "${SKIP_VALIDATE:-0}" != "1" ]; then
  echo "== validation: ${MAIN_GRID} frames=${VAL_FRAMES} iterations=${VAL_ITERS}"
  for solver in $SOLVERS; do
    for sample in $SAMPLES; do
      if [ "$sample" = texture ]; then
        tol=$TEXTURE_TOLERANCE
        vel_tol=$TEXTURE_VEL_TOLERANCE
      else
        tol=$TOLERANCE
        vel_tol=$VEL_TOLERANCE
      fi
      # shellcheck disable=SC2046
      if ! ./build/simbench --metallib build/sim.metallib --backend metal \
          --dims "$MAIN_GRID" --iterations "$VAL_ITERS" --solver "$solver" \
          --sample "$sample" $(omega_arg) --validate --frames "$VAL_FRAMES" \
          --tolerance "$tol" --vel-tolerance "$vel_tol" --vcsv "$VAL_CSV"; then
        VALIDATION_FAILED=1
      fi
    done
  done
  if [ "$VALIDATION_FAILED" -ne 0 ]; then
    echo "validation gate failed" >&2
  fi
fi

if [ "${SKIP_STAGES:-0}" != "1" ]; then
  echo "== stage profile: grids=[$GRIDS] (Metal stages serialized, GPU timestamps)"
  {
    for grid in $GRIDS; do
      configs="sor:buffer"
      if [ "$grid" = "$MAIN_GRID" ]; then
        configs="sor:buffer jacobi:buffer sor:texture"
      fi
      for config in $configs; do
        solver=${config%%:*}
        sample=${config##*:}
        case " $SAMPLES " in
          *" $sample "*) ;;
          *) continue ;;
        esac
        echo "grid=$grid solver=$solver sample=$sample iterations=${STAGE_ITERS:-60} frames=$STAGE_RUNS"
        # Metal first: a multi-frame CPU stage pass drops the GPU clock and
        # inflates the next serialized stage profile by 30-70%.
        # shellcheck disable=SC2046
        ./build/simbench --metallib build/sim.metallib --backend metal --dims "$grid" \
          --iterations "${STAGE_ITERS:-60}" --solver "$solver" --sample "$sample" \
          $(omega_arg) --stages --runs "$STAGE_RUNS" --warmup 3
        if [ "$sample" = buffer ]; then
          # shellcheck disable=SC2046
          ./build/simbench --metallib build/sim.metallib --backend cpu --dims "$grid" \
            --iterations "${STAGE_ITERS:-60}" --solver "$solver" $(omega_arg) \
            --stages --runs "$STAGE_RUNS" --warmup 2
        fi
        echo
      done
    done
  } > "$STAGE_LOG"
  cat "$STAGE_LOG"
fi

echo "ok: benchmark rows under $OUT/bench_*.csv"
echo "ok: $VAL_CSV"
echo "ok: $STAGE_LOG"

echo "== summary"
SUMMARY_STATUS=0
# shellcheck disable=SC2086
python3 summarize.py $BENCH_FILES "$VAL_CSV" > "$OUT/summary.txt" || SUMMARY_STATUS=$?
cat "$OUT/summary.txt"
if [ "$VALIDATION_FAILED" -ne 0 ] && [ "$SUMMARY_STATUS" -eq 0 ]; then
  SUMMARY_STATUS=1
fi
exit "$SUMMARY_STATUS"
