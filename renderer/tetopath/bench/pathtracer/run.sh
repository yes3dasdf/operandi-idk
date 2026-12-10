#!/bin/sh
# run.sh — build the self-contained path-tracer lab.
#
#   ./run.sh                 # build
#   ./run.sh --bench ...     # build, then run ptbench with the given args
#   PT_FAST_MATH=0 ./run.sh  # disable MSL fast math (CPU-parity runs)
#   PT_TIME=1 ./run.sh       # print metallib and host-compile milliseconds
#
# Everything lands in bench/pathtracer/build/ (git-ignored).
set -e
cd "$(dirname "$0")"
mkdir -p build

now_ms() { python3 -c 'import time; print(int(time.time()*1000))'; }

METAL_FLAGS="-O3 -I."
if [ "${PT_FAST_MATH:-1}" = "1" ]; then
  METAL_FLAGS="$METAL_FLAGS -ffast-math"
else
  METAL_FLAGS="$METAL_FLAGS -fno-fast-math"
fi

T0=$(now_ms)
echo "metal: kernels.metal -> build/pt.metallib"
xcrun -sdk macosx metal $METAL_FLAGS -I"$(pwd)" -c kernels.metal -o build/kernels.air
xcrun -sdk macosx metallib build/kernels.air -o build/pt.metallib
T1=$(now_ms)

echo "clang: main.mm -> build/ptbench"
clang++ -std=c++17 -O3 -g -fobjc-arc -I. \
  main.mm pt_scene.cpp pt_cpu.cpp \
  -framework Metal -framework Foundation \
  -o build/ptbench
T2=$(now_ms)

if [ "${PT_TIME:-0}" = "1" ]; then
  echo "build_ms: metallib=$((T1 - T0)) host=$((T2 - T1)) total=$((T2 - T0))"
fi

if [ $# -gt 0 ]; then
  exec ./build/ptbench --metallib build/pt.metallib "$@"
fi
echo "ok: ./build/ptbench --metallib build/pt.metallib --help"
