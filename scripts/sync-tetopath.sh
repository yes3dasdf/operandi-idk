#!/bin/sh
# Refreshes renderer/tetopath from an external tetopath working checkout.
# The renderer is this repository's own source now (a hard fork; see
# docs/additions/tetopath-replaces-cycles.md), so edit it here. This script
# is only for bringing across work done in another checkout.
#
#   scripts/sync-tetopath.sh [tetopath checkout]
#
# The checkout defaults to OPERANDI_TETOPATH_SRC, or ../tetopath next to this
# repository. The working tree is copied, uncommitted changes included, so a
# work in progress can be tried in the app; PROVENANCE.txt records the
# commit, tag and how many paths were uncommitted at that moment. The copy
# uses --delete: anything in renderer/tetopath that the checkout does not
# have is removed. Build output and fetched dependencies (build/,
# third_party/MaterialX/, third_party/oidn*/) are never copied:
# scripts/build-tetopath.sh fetches and builds them in
# development/tetopath/src instead, so renderer/tetopath stays source-only.
set -eu
cd "$(dirname "$0")/.."
ROOT="$PWD"
SRC="${1:-${OPERANDI_TETOPATH_SRC:-$ROOT/../tetopath}}"
DEST="$ROOT/renderer/tetopath"
if [ ! -f "$SRC/build.sh" ]; then
    echo "error: tetopath source not found at $SRC" >&2
    echo "       usage: scripts/sync-tetopath.sh [tetopath checkout]" >&2
    exit 1
fi
SRC="$(cd "$SRC" && pwd -P)"
mkdir -p "$DEST"
rsync -a --delete \
    --exclude='.git/' \
    --exclude='build/' \
    --exclude='third_party/MaterialX/' \
    --exclude='third_party/oidn/' \
    --exclude='third_party/oidn-*/' \
    --exclude='*.o' \
    --exclude='*.a' \
    --exclude='*.dylib' \
    --exclude='*.metallib' \
    --exclude='*.dSYM/' \
    --exclude='*.app/' \
    --exclude='__pycache__/' \
    --exclude='*.py[cod]' \
    --exclude='.venv/' \
    --exclude='build_log.txt' \
    --exclude='.DS_Store' \
    "$SRC"/ "$DEST"/
COMMIT="$(git -C "$SRC" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)"
TAG="$(git -C "$SRC" describe --tags --always 2>/dev/null || echo unknown)"
DIRTY="$(git -C "$SRC" status --porcelain 2>/dev/null | wc -l | tr -d ' ')"
{
    echo "tetopath renderer source, maintained in this repository (hard fork)."
    echo "This file records the last refresh from an external working checkout"
    echo "by scripts/sync-tetopath.sh. The tree is the fork's source of truth;"
    echo "edit it in place rather than treating this as a read-only snapshot."
    echo "source: $SRC"
    echo "commit: $COMMIT"
    echo "tag:    $TAG"
    echo "dirty:  $DIRTY path(s) uncommitted in the source checkout when synced"
    echo "synced: $(date -u '+%Y-%m-%dT%H:%M:%SZ')"
} > "$DEST/PROVENANCE.txt"
echo "synced $SRC -> $DEST ($COMMIT, $DIRTY dirty)"
