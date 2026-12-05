#!/bin/sh
# run.sh — build the self-contained GPU smoke lab (G0).
#
#   ./run.sh                  # build
#   ./run.sh --backend cpu    # build, then run simbench with the given args
#   SIM_FAST_MATH=1 ./run.sh  # MSL fast math (off by default: parity first)
#   SIM_TIME=1 ./run.sh       # print metallib and host-compile milliseconds
#
# Everything lands in bench/simulation/build/ (git-ignored).
set -e
cd "$(dirname "$0")"
mkdir -p build

now_ms() { python3 -c 'import time; print(int(time.time()*1000))'; }

METAL_FLAGS="-O3 -I."
if [ "${SIM_FAST_MATH:-0}" = "1" ]; then
  METAL_FLAGS="$METAL_FLAGS -ffast-math"
else
  METAL_FLAGS="$METAL_FLAGS -fno-fast-math"
fi

T0=$(now_ms)
echo "metal: sim.metal -> build/sim.metallib"
xcrun -sdk macosx metal $METAL_FLAGS -I"$(pwd)" -c sim.metal -o build/sim.air
xcrun -sdk macosx metallib build/sim.air -o build/sim.metallib
T1=$(now_ms)

echo "clang: main.mm -> build/simbench"
clang++ -std=c++17 -O3 -g -fobjc-arc -pthread -I. \
  main.mm sim_cpu.cpp sim_metal.mm \
  -framework Metal -framework Foundation \
  -o build/simbench
T2=$(now_ms)

if [ "${SIM_TIME:-0}" = "1" ]; then
  echo "build_ms: metallib=$((T1 - T0)) host=$((T2 - T1)) total=$((T2 - T0))"
fi

if [ $# -gt 0 ]; then
  exec ./build/simbench --metallib build/sim.metallib "$@"
fi
echo "ok: ./build/simbench --metallib build/sim.metallib --help"
