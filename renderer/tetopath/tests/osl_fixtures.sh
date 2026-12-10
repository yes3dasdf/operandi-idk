#!/bin/sh
# osl_fixtures.sh — refresh the committed O1 `.oso` fixtures
# (tests/osl/fixtures/README.md, docs/design/29-osl-gpu-compiler.md O1).
#
# The fixtures are golden inputs for tests/osl_ir_smoke, so regeneration is
# deliberate: it is a compiler-version change, not a cache miss. The output is
# the real oslc program with comment lines and `%filename{...}` hints removed;
# those embed absolute build-machine paths and are not part of the IR contract.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
FIXTURES="$ROOT/tests/osl/fixtures"
# A toolchain built by tools/build_osl_toolchain.sh is the pinned one; prefer it
# over ambient tools unless the caller named another root explicitly.
if [ -z "${TETOPATH_OSL_ROOT:-}" ] && [ -x "$ROOT/build/osl-toolchain/bin/oslc" ]; then
  TETOPATH_OSL_ROOT="$ROOT/build/osl-toolchain"
  export TETOPATH_OSL_ROOT
fi

# shellcheck source=../tools/osl_toolchain.sh
. "$ROOT/tools/osl_toolchain.sh"

MODE="${TETOPATH_OSL_TOOLS:-auto}"
if [ "$MODE" = "0" ]; then
  echo "osl_fixtures: skipped (TETOPATH_OSL_TOOLS=0)"
  exit 0
fi
if ! osl_toolchain_init; then
  if [ "$MODE" = "1" ]; then
    echo "$OSL_TOOLCHAIN_ERROR" >&2
    exit 1
  fi
  echo "$OSL_TOOLCHAIN_ERROR (skipping osl_fixtures; set TETOPATH_OSL_TOOLS=1 to require it)" >&2
  exit 0
fi

for source in "$FIXTURES"/*.osl; do
  [ -e "$source" ] || continue
  name=$(basename "$source" .osl)
  tmp="$FIXTURES/.$name.oso.tmp"
  # Compile from the fixture directory with a bare file name: oslc's `%line`
  # hints are one higher when the input is an absolute path, which would make
  # regeneration depend on where the checkout lives. The hints are diagnostics,
  # but the fixtures are committed, so keep them path-stable.
  (cd "$FIXTURES" && "$OSLC" -O1 -I"$OSL_INCLUDE_PATH" -o "$tmp" "$name.osl")
  sed -e '/^#/d' -e 's/%filename{[^}]*}//g' -e 's/[[:space:]]*$//' \
    "$tmp" > "$FIXTURES/$name.oso"
  rm -f "$tmp"
  echo "osl_fixtures: updated $FIXTURES/$name.oso"
done
