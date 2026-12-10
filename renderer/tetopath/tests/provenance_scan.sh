#!/bin/sh
# provenance_scan.sh — keep the TetoRender absorption clean.
#
# TetoRender is frozen (2026-12-02). Its Swift source, MSL text, ABI tables and
# examination-derived catalogs must not enter this repository. Docs may cite
# the archive by name; source and build inputs may not.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

if ! git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  echo "error: provenance_scan.sh needs a git work tree" >&2
  exit 1
fi

fail=0
note() {
  echo "FAIL: $*" >&2
  fail=1
}

# 1. No Swift or SwiftPM files.
swift=$(git ls-files '*.swift' 'Package.swift' 2>/dev/null || true)
[ -z "$swift" ] || note "Swift/SwiftPM files are tracked:"$'\n'"$swift"

# 2. No TetoRender tree or catalogs copied in.
nested=$(git ls-files 2>/dev/null | grep -E '^(TetoRender|catalogs)/' || true)
[ -z "$nested" ] || note "TetoRender/catalog paths are tracked:"$'\n'"$nested"

# 3. No examination-workspace paths in source or build inputs.
markers='ghidra_12\.2_PUBLIC|/Volumes/build/ghidra|examine/tetowork'
hits=$(git grep -lE "$markers" -- \
  '*.c' '*.cc' '*.cpp' '*.h' '*.hpp' '*.mm' '*.metal' \
  '*.sh' '*.py' '*.json' '*.mrx' \
  ':!tests/provenance_scan.sh' 2>/dev/null || true)
[ -z "$hits" ] || note "examination-workspace paths in source:"$'\n'"$hits"

# 4. No TetoRender implementation signatures in source.
signatures='pathtracePBR|oslSelfTest|OSLStdlib|KernelRegistry\.swift|MetalFXViewportDenoiser'
sig_hits=$(git grep -lE "$signatures" -- \
  '*.c' '*.cc' '*.cpp' '*.h' '*.hpp' '*.mm' '*.metal' '*.swift' \
  ':!tests/provenance_scan.sh' 2>/dev/null || true)
[ -z "$sig_hits" ] || note "TetoRender implementation signatures in source:"$'\n'"$sig_hits"

if [ "$fail" -ne 0 ]; then
  echo "PROVENANCE FAIL" >&2
  exit 1
fi

echo "PROVENANCE PASS"
