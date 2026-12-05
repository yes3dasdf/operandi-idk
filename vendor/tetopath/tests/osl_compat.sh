#!/bin/sh
# osl_compat.sh — O6 real-world corpus classification
# (docs/design/29-osl-gpu-compiler.md O6, docs/design/osomsl.md §8 and §12 item 3).
#
# Classifies the upstream MaterialX `.osl` corpus against the compiler surface
# the repository actually gates. The source inventory always runs and is
# checked against `tests/osl/compat_baseline.json`; when the pinned `oslc` is
# available the script also compiles each file and runs the lowering probe
# (`reader -> IR -> MSL emitter`) for the authoritative result.
#
# Environment:
#   TETOPATH_OSL_TOOLS=auto|1|0   auto (default) also runs the lowering stage
#                                 when a compiler is found; 1 requires it;
#                                 0 skips it and classifies sources only.
#   TETOPATH_OSL_ROOT             compiler root. When unset, a pinned
#                                 build/osl-toolchain produced by
#                                 tools/build_osl_toolchain.sh is used.
#   OSL_COMPAT_ROOTS              extra corpus roots, space-separated
#                                 (e.g. "library/osl"). Report-only; they do
#                                 not change the committed baseline.
#   UPDATE=1                      rewrite the committed inventory baseline.
#   TETOPATH_OSL_COMPAT_OUT       report directory (default build/osl_compat).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
# A toolchain built by tools/build_osl_toolchain.sh is the pinned one; prefer it
# over ambient tools unless the caller named another root explicitly.
if [ -z "${TETOPATH_OSL_ROOT:-}" ] && [ -x "$ROOT/build/osl-toolchain/bin/oslc" ]; then
  TETOPATH_OSL_ROOT="$ROOT/build/osl-toolchain"
  export TETOPATH_OSL_ROOT
fi
TOOL="$ROOT/tools/osl_compat.py"
OUT="${TETOPATH_OSL_COMPAT_OUT:-$ROOT/build/osl_compat}"
MX="$ROOT/third_party/MaterialX"

if ! command -v python3 >/dev/null 2>&1; then
  echo "FAIL: python3 is required for the corpus report" >&2
  exit 1
fi

# Arguments are rebuilt once so the baseline mode can be appended last.
set -- --out "$OUT"

set -- "$@" --root "$MX"
for extra in ${OSL_COMPAT_ROOTS:-}; do
  case "$extra" in
    /*) set -- "$@" --root "$extra" ;;
    *) set -- "$@" --root "$ROOT/$extra" ;;
  esac
done

# MaterialX generated OSL includes its own function headers by relative path
# (`lib/mx_microfacet.osl`, `vector2.h` in include/). Pass every genosl tree so
# a compile failure means the shader itself, not a missing include.
for dir in "$MX"/libraries/*/genosl "$MX"/libraries/*/genosl/include \
           "$MX"/libraries/*/genosl/lib; do
  if [ -d "$dir" ]; then
    set -- "$@" --include "$dir"
  fi
done

# shellcheck source=../tools/osl_toolchain.sh
. "$ROOT/tools/osl_toolchain.sh"
MODE="${TETOPATH_OSL_TOOLS:-auto}"
if [ "$MODE" = "0" ]; then
  echo "osl_compat: lowering stage skipped (TETOPATH_OSL_TOOLS=0)"
elif osl_toolchain_init; then
  if [ ! -x "$ROOT/build/osl_compile_probe" ]; then
    echo "FAIL: build/osl_compile_probe is missing (run ./build.sh first)" >&2
    exit 1
  fi
  set -- "$@" --oslc "$OSLC" --probe "$ROOT/build/osl_compile_probe"
  if [ -n "${OSL_INCLUDE_PATH:-}" ]; then
    set -- "$@" --include "$OSL_INCLUDE_PATH"
  fi
else
  if [ "$MODE" = "1" ]; then
    echo "$OSL_TOOLCHAIN_ERROR" >&2
    exit 1
  fi
  echo "$OSL_TOOLCHAIN_ERROR (lowering stage skipped; source inventory only)" >&2
fi

if [ "${UPDATE:-0}" = "1" ]; then
  set -- "$@" --update
else
  set -- "$@" --check
fi

exec python3 "$TOOL" "$@"
