#!/bin/sh
# cli_smoke.sh — CLI contract gate (OV0 in docs/design/34).
#
# The CLI is the only user-facing entry point, and a typo must not render a
# different configuration or abort with a signal. Every invalid invocation below
# must exit 2 with an "error:" line; the valid control must exit 0 and write a
# file. This is deliberately a shell test: it exercises the real process,
# argument parsing, and file output, not a linked C++ helper.
set -u

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN="${TETOPATH_BIN:-$ROOT/build/tetopath}"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/tetopath-cli.XXXXXX") || exit 1
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

if [ ! -x "$BIN" ]; then
  echo "FAIL: $BIN is not executable (run ./build.sh first)" >&2
  exit 1
fi

PASS=0
FAIL=0

fail() {
  echo "FAIL: $*" >&2
  FAIL=$((FAIL + 1))
}

# Invalid invocation: exactly exit 2, one error line, no crash.
check_invalid() {
  label=$1
  shift
  out="$TMP/invalid.out"
  "$BIN" "$@" >"$out" 2>&1
  status=$?
  if [ "$status" -ne 2 ]; then
    fail "$label: expected exit 2, got $status"
    sed 's/^/  /' "$out" >&2
    return
  fi
  if ! grep -q '^error:' "$out"; then
    fail "$label: missing 'error:' message"
    sed 's/^/  /' "$out" >&2
    return
  fi
  PASS=$((PASS + 1))
}

check_invalid "non-numeric spp"        demo --spp abc
check_invalid "fractional spp"         demo --spp 1.5
check_invalid "negative spp"           demo --spp -1
check_invalid "oversized spp"          demo --spp 65537
check_invalid "zero resolution"        demo --res 0x0
check_invalid "malformed resolution"   demo --res abc
check_invalid "oversized resolution"   demo --res 16384x16384
check_invalid "missing resolution"     demo --res
check_invalid "missing frame index"    demo --frame-index
check_invalid "negative frame index"   demo --frame-index -1
check_invalid "non-numeric frame index" demo --frame-index abc
check_invalid "oversized frame index"  demo --frame-index 1000001
check_invalid "zero depth"             demo --depth 0
check_invalid "oversized depth"        demo --depth 9
check_invalid "non-numeric depth"      demo --depth abc
check_invalid "non-numeric exposure"   demo --exposure nope
check_invalid "negative exposure"      demo --exposure -1
check_invalid "non-finite exposure"    demo --exposure inf
check_invalid "unknown display"        demo --display nope
check_invalid "caustic photons zero"   demo --caustic-photons 0
check_invalid "caustic photons negative" demo --caustic-photons -1
check_invalid "caustic photons text"   demo --caustic-photons abc
check_invalid "caustic radius negative" demo --caustic-radius -1
check_invalid "caustic radius text"    demo --caustic-radius abc
check_invalid "caustic bounces zero"   demo --caustic-bounces 0
check_invalid "caustic bounces large"  demo --caustic-bounces 33
check_invalid "zero adaptive strength" demo --adaptive-strength 0
check_invalid "large adaptive strength" demo --adaptive-strength 1.5
check_invalid "non-numeric adaptive strength" demo --adaptive-strength nan
check_invalid "small adaptive min"     demo --adaptive-min 1
check_invalid "non-numeric adaptive min" demo --adaptive-min abc
check_invalid "zero noise threshold"   demo --noise-threshold 0
check_invalid "large noise threshold"  demo --noise-threshold 1.5
check_invalid "non-numeric noise threshold" demo --noise-threshold nan
check_invalid "small min samples"      demo --min-samples 1
check_invalid "non-numeric min samples" demo --min-samples abc
check_invalid "negative max render time" demo --max-render-time -1
check_invalid "non-numeric max render time" demo --max-render-time abc
check_invalid "negative device index"  demo --device-index -1
check_invalid "non-numeric device index" demo --device-index abc
check_invalid "oversized device index" demo --device-index 4294967296
check_invalid "missing device index"   demo --device-index
check_invalid "negative memory reserve" demo --gpu-memory-reserve -1
check_invalid "fractional memory reserve" demo --gpu-memory-reserve 1.5
check_invalid "oversized memory reserve" demo --gpu-memory-reserve 18446744073709551615
check_invalid "rejected gpu flag"      demo --gpu
check_invalid "unknown option"         demo --bogus
check_invalid "render without scene"   render
check_invalid "render without scene, with options" render --spp 1
check_invalid "positional scene on demo" demo extra.mrx
check_invalid "missing output path"    demo -o
check_invalid "unknown verb"           nope
check_invalid "bench missing fixture"  bench
check_invalid "bench zero runs"        bench demo --runs 0
check_invalid "bench non-numeric runs" bench demo --runs abc
check_invalid "bench negative warmup"  bench demo --warmup -1
check_invalid "bench zero spp"         bench demo --spp 0
check_invalid "bench zero resolution"  bench demo --res 0x0
check_invalid "bench negative prewarm" bench demo --prewarm-ms -1
check_invalid "bench light cap"        bench demo --lights 257
check_invalid "bench rejected gpu"     bench demo --gpu
check_invalid "bench unknown option"   bench demo --bogus

# Valid control: the hidden CPU oracle keeps this independent of GPU state.
out="$TMP/valid.out"
"$BIN" demo --cpu --spp 1 --res 16x12 -o "$TMP/out.tga" >"$out" 2>&1
status=$?
if [ "$status" -ne 0 ]; then
  fail "valid control: expected exit 0, got $status"
  sed 's/^/  /' "$out" >&2
elif [ ! -s "$TMP/out.tga" ]; then
  fail "valid control: output image is missing or empty"
else
  PASS=$((PASS + 1))
fi

# --frame-index parses and forwards as view state. No volume in the demo, so
# frame 7 renders exactly like frame 1 (TV0 contract, docs/design/69 §10).
out="$TMP/frame.out"
"$BIN" demo --cpu --spp 1 --res 16x12 --frame-index 7 -o "$TMP/frame.tga" \
  >"$out" 2>&1
status=$?
if [ "$status" -ne 0 ] || [ ! -s "$TMP/frame.tga" ]; then
  fail "frame-index control: expected exit 0 and an output image"
  sed 's/^/  /' "$out" >&2
else
  PASS=$((PASS + 1))
fi

# TetoRender-compatible sampling aliases: the old knobs still work, and the
# stats line reports the requested time limit without claiming to enforce it.
out="$TMP/aliases.out"
"$BIN" demo --cpu --spp 1 --res 16x12 --noise-threshold 0.1 --min-samples 2 \
  --max-render-time 1 -o "$TMP/aliases.tga" >"$out" 2>&1
status=$?
if [ "$status" -ne 0 ] || [ ! -s "$TMP/aliases.tga" ]; then
  fail "sampling aliases: expected exit 0 and an output image"
  sed 's/^/  /' "$out" >&2
elif ! grep -q 'max-render-time 1s requested (not enforced' "$out"; then
  fail "sampling aliases: missing the documented time-limit note"
  sed 's/^/  /' "$out" >&2
else
  PASS=$((PASS + 1))
fi

# AG2 flags are accepted on the render path too. A reserve alone keeps the
# system-default selection and is reported on the stats line; the CPU oracle
# keeps this independent of GPU state.
out="$TMP/device.out"
"$BIN" demo --cpu --spp 1 --res 8x6 --gpu-memory-reserve 1 -o "$TMP/device.tga" \
  >"$out" 2>&1
status=$?
if [ "$status" -ne 0 ] || [ ! -s "$TMP/device.tga" ]; then
  fail "device reserve: expected exit 0 and an output image"
  sed 's/^/  /' "$out" >&2
elif ! grep -q 'device selection=systemDefault index=0 reserve=1MiB' "$out"; then
  fail "device reserve: missing the reported descriptor"
  sed 's/^/  /' "$out" >&2
else
  PASS=$((PASS + 1))
fi

# AG2 device config is reported by both `gpu` and `info`. The census may fail on
# a machine without Metal, but the descriptor line must still be present and the
# exit must be 0 or 1 (never the usage-error 2).
for device_verb in gpu info; do
  "$BIN" "$device_verb" >"$TMP/$device_verb.out" 2>&1
  status=$?
  if [ "$status" -eq 2 ] || ! grep -q \
    '^device config: selection=systemDefault index=0 reserve=0MiB fingerprint=0x' \
    "$TMP/$device_verb.out"; then
    fail "$device_verb: expected the default device config line"
    sed 's/^/  /' "$TMP/$device_verb.out" >&2
  else
    PASS=$((PASS + 1))
  fi
done

# `debug` traces one CPU pixel, is deterministic across runs, and writes no
# image (merge slice P2/M9).
"$BIN" debug demo --spp 2 --res 8x6 --x 3 --y 2 >"$TMP/debug1.out" 2>&1
debug1=$?
"$BIN" debug demo --spp 2 --res 8x6 --x 3 --y 2 >"$TMP/debug2.out" 2>&1
debug2=$?
if [ "$debug1" -ne 0 ] || [ "$debug2" -ne 0 ]; then
  fail "debug: expected exit 0, got $debug1 and $debug2"
  sed 's/^/  /' "$TMP/debug1.out" >&2
elif ! grep -q '^sample  0: rgb=' "$TMP/debug1.out"; then
  fail "debug: missing per-sample radiance"
  sed 's/^/  /' "$TMP/debug1.out" >&2
elif ! cmp -s "$TMP/debug1.out" "$TMP/debug2.out"; then
  fail "debug: output is not deterministic across runs"
else
  PASS=$((PASS + 1))
fi
check_invalid "debug out-of-range x"   debug demo --x 999999
check_invalid "debug negative y"       debug demo --y -1

# Caustic knobs parse and report on the CPU oracle. The demo scene has a sun,
# so the map is eligible; the run must exit 0 and print the caustic stats.
"$BIN" demo --cpu --spp 1 --res 16x12 --caustics --caustic-photons 1024 \
  --caustic-radius 0.01 --caustic-bounces 3 -o "$TMP/caustic.tga" \
  >"$TMP/caustic.out" 2>&1
if [ $? -ne 0 ]; then
  fail "caustic control: expected exit 0"
  sed 's/^/  /' "$TMP/caustic.out" >&2
elif ! grep -q '^caustics: on,' "$TMP/caustic.out"; then
  fail "caustic control: stats line missing"
  sed 's/^/  /' "$TMP/caustic.out" >&2
elif [ ! -s "$TMP/caustic.tga" ]; then
  fail "caustic control: output image is missing or empty"
else
  PASS=$((PASS + 1))
fi

# Bench is a machine-readable success path: one JSON row with a film hash.
"$BIN" bench demo --cpu --spp 1 --res 16x12 --warmup 0 --runs 1 \
  >"$TMP/bench.json" 2>"$TMP/bench.err"
if [ $? -ne 0 ]; then
  fail "bench control: expected exit 0"
  sed 's/^/  /' "$TMP/bench.err" >&2
elif ! grep -q '"hash":"0x' "$TMP/bench.json"; then
  fail "bench control: row has no film hash"
else
  PASS=$((PASS + 1))
fi

# Help is a success path, not an error.
"$BIN" --help >"$TMP/help.out" 2>&1
if [ $? -ne 0 ] || ! grep -q 'tetopath' "$TMP/help.out"; then
  fail "--help: expected exit 0 and usage text"
else
  PASS=$((PASS + 1))
fi

# osl-graph is the source-to-native-node verb (docs/design/67): a supported
# scalar body writes a scene, and an unsupported construct is a located error.
check_invalid "osl-graph missing source" osl-graph
check_invalid "osl-graph unknown option" osl-graph "$TMP/none.osl" --bogus

cat >"$TMP/mix.osl" <<'OSL'
shader cli_mix(float A = 0.0, float B = 10.0, float Factor = 0.25,
               output float Out = 0.0) {
    Out = mix(A, B, Factor);
}
OSL
"$BIN" osl-graph "$TMP/mix.osl" -o "$TMP/mix.mrx" >"$TMP/osl.out" 2>&1
status=$?
if [ "$status" -ne 0 ]; then
  fail "osl-graph control: expected exit 0, got $status"
  sed 's/^/  /' "$TMP/osl.out" >&2
elif ! grep -q 'Mix' "$TMP/osl.out" || [ ! -s "$TMP/mix.mrx" ]; then
  fail "osl-graph control: expected a Mix node and a scene file"
  sed 's/^/  /' "$TMP/osl.out" >&2
else
  PASS=$((PASS + 1))
fi

cat >"$TMP/unsupported.osl" <<'OSL'
shader cli_unsupported(float A = 1.0, output float Out = 0.0) {
    Out = sin(A);
}
OSL
"$BIN" osl-graph "$TMP/unsupported.osl" >"$TMP/osl_refuse.out" 2>&1
status=$?
if [ "$status" -ne 1 ] || ! grep -q "error: .*call 'sin'" "$TMP/osl_refuse.out"; then
  fail "osl-graph refusal: expected exit 1 with a located unsupported-call error"
  sed 's/^/  /' "$TMP/osl_refuse.out" >&2
else
  PASS=$((PASS + 1))
fi

# osl --selftest is the P3a conformance report (90 M3): it classifies every
# reference row through the front end and the MSL emitter. A named refusal is
# a pass, so the verb itself always exits 0.
check_invalid "osl missing option" osl
check_invalid "osl unknown option" osl --bogus
"$BIN" osl --selftest >"$TMP/osl_selftest.out" 2>&1
status=$?
if [ "$status" -ne 0 ]; then
  fail "osl --selftest: expected exit 0, got $status"
  sed 's/^/  /' "$TMP/osl_selftest.out" >&2
elif ! grep -q '66 rows' "$TMP/osl_selftest.out" ||
     ! grep -q '^osl stdlib: .* supported, .* refused, .* missing' \
       "$TMP/osl_selftest.out"; then
  fail "osl --selftest: expected the 66-row classification report"
  sed 's/^/  /' "$TMP/osl_selftest.out" >&2
else
  PASS=$((PASS + 1))
fi

# P3b–P3d: each area report can be requested on its own and names its row set.
for area in context texture procedural; do
  case "$area" in
    context) rows=26 ;;
    texture) rows=22 ;;
    procedural) rows=62 ;;
  esac
  "$BIN" osl "--selftest=$area" >"$TMP/osl_${area}.out" 2>&1
  status=$?
  if [ "$status" -ne 0 ]; then
    fail "osl --selftest=$area: expected exit 0, got $status"
    sed 's/^/  /' "$TMP/osl_${area}.out" >&2
  elif ! grep -q "osl $area conformance: $rows rows" \
       "$TMP/osl_${area}.out"; then
    fail "osl --selftest=$area: expected the $rows-row report"
    sed 's/^/  /' "$TMP/osl_${area}.out" >&2
  else
    PASS=$((PASS + 1))
  fi
done

if [ "$FAIL" -ne 0 ]; then
  echo "FAIL: cli_smoke: $PASS passed, $FAIL failed" >&2
  exit 1
fi
echo "PASS: cli_smoke ($PASS checks)"
