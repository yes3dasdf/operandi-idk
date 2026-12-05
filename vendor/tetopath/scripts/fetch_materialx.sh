#!/bin/sh
# Fetch the pinned MaterialX source used by the .mtlx importer.
#
# MaterialX is a build-time dependency only; it is not committed to this repo.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
DEST="$ROOT/third_party/MaterialX"
PIN=v1.39.5
URL=https://github.com/AcademySoftwareFoundation/MaterialX.git

if [ -f "$DEST/CMakeLists.txt" ]; then
  echo "MaterialX already present at $DEST"
  exit 0
fi

if ! command -v git >/dev/null 2>&1; then
  echo "error: git is required to fetch MaterialX." >&2
  exit 1
fi

mkdir -p "$ROOT/third_party"
git clone --depth 1 --branch "$PIN" "$URL" "$DEST"
echo "MaterialX $PIN fetched into $DEST"
