#!/bin/sh
# Copies the live tetopath checkout into vendor/tetopath, the source
# snapshot a fresh clone builds from. tetopath stays where it is while it is
# developed (its own Git repository); run this after improvements land, then
# commit vendor/tetopath with the change that needs them.
#
#   scripts/sync-tetopath-vendor.sh [tetopath checkout]
#
# The checkout defaults to OPERANDI_TETOPATH_SRC, or ../tetopath next to this
# repository. The working tree is copied, uncommitted changes included, so a
# work in progress can be tried in the app; VENDORED.txt records the commit,
# tag and how many paths were uncommitted at that moment. Build output and
# fetched dependencies (build/, third_party/MaterialX/, third_party/oidn*/)
# are never copied: scripts/build-tetopath.sh fetches and builds them in
# development/tetopath/src instead, so the vendor snapshot stays source-only.
set -eu
cd "$(dirname "$0")/.."
ROOT="$PWD"
SRC="${1:-${OPERANDI_TETOPATH_SRC:-$ROOT/../tetopath}}"
DEST="$ROOT/vendor/tetopath"
if [ ! -f "$SRC/build.sh" ]; then
    echo "error: tetopath source not found at $SRC" >&2
    echo "       usage: scripts/sync-tetopath-vendor.sh [tetopath checkout]" >&2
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
    echo "tetopath source snapshot, vendored by scripts/sync-tetopath-vendor.sh."
    echo "source: $SRC"
    echo "commit: $COMMIT"
    echo "tag:    $TAG"
    echo "dirty:  $DIRTY path(s) uncommitted in the source checkout when synced"
    echo "synced: $(date -u '+%Y-%m-%dT%H:%M:%SZ')"
} > "$DEST/VENDORED.txt"
echo "vendored $SRC -> $DEST ($COMMIT, $DIRTY dirty)"
