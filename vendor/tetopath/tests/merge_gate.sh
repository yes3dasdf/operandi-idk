#!/bin/sh
# merge_gate.sh — the full gate for the TetoRender absorption.
#
# Runs the default headless gates, the GPU parity gate and the provenance scan.
# It never compiles; build first with ./build.sh (or ./build.sh --test-merge,
# which builds and then runs this).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

if [ ! -x build/tetopath ]; then
  echo "error: build/tetopath is missing; run ./build.sh first" >&2
  exit 1
fi

./tests/run_gates.sh

echo "== provenance_scan.sh"
./tests/provenance_scan.sh

if [ ! -x build/gpu_parity ]; then
  echo "error: build/gpu_parity is missing; run ./build.sh first" >&2
  exit 1
fi
echo "== gpu_parity"
./build/gpu_parity

echo "MERGE GATE PASS"
