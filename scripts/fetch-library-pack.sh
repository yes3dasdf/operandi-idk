#!/bin/sh
# Fetches Blender's prebuilt library pack (OpenUSD, MaterialX, OpenImageIO,
# TBB, ...) into development/cycles/src/lib/<platform>, where
# scripts/build-usd.sh looks for it.
#
# The pack is published inside Blender's Cycles repository, so the checkout
# keeps that name; only the prebuilt libraries are downloaded (make_update.py
# --no-cycles), never the renderer. This fork renders with tetopath, which is
# macOS-only, and scripts/build-cycles.sh is gone.
#
#   scripts/fetch-library-pack.sh              # this platform's pack
#   OPERANDI_LIBRARY_PACK=<folder>             # already downloaded
#
# Prints the pack folder. Large (several GB) and downloaded once; later runs
# reuse it.
set -eu
cd "$(dirname "$0")/.."
HERE="$PWD"
# Git Bash on Windows: CMake needs C:/... paths, not /c/...
command -v cygpath >/dev/null 2>&1 && HERE="$(cygpath -m "$PWD")"
case "$(uname)" in
    Darwin) PLATFORM=macos_$(uname -m | sed 's/x86_64/x64/') ;;
    Linux)
        [ "$(uname -m)" = x86_64 ] || { echo "fetch-library-pack.sh: Linux needs x86_64 (Blender's pack)"; exit 1; }
        PLATFORM=linux_x64
        ;;
    MINGW* | MSYS* | CYGWIN*) PLATFORM=windows_x64 ;;
    *) echo "fetch-library-pack.sh supports macOS, Linux and Windows"; exit 1 ;;
esac

if [ -n "${OPERANDI_LIBRARY_PACK:-}" ]; then
    [ -d "$OPERANDI_LIBRARY_PACK/usd" ] || {
        echo "OPERANDI_LIBRARY_PACK has no usd folder: $OPERANDI_LIBRARY_PACK"
        exit 1
    }
    printf '%s\n' "$OPERANDI_LIBRARY_PACK"
    exit 0
fi

PACK="$HERE/development/cycles/src/lib/$PLATFORM"
if [ -d "$PACK/usd" ]; then
    printf '%s\n' "$PACK"
    exit 0
fi

CYCLES_URL="${CYCLES_URL:-https://projects.blender.org/blender/cycles.git}"
# The same pinned commit scripts/build-cycles.sh used, so every machine gets
# the same prebuilt libraries.
CYCLES_COMMIT=3eb35f85996baa6c1b2e19bf297b22745c85e321 # main, 2026-10-26
# python.org's Windows installer adds `python`, not `python3`, and Windows'
# own `python3` may be a Microsoft Store shortcut that doesn't run Python.
PYTHON=python3
"$PYTHON" -c "" >/dev/null 2>&1 || PYTHON=python
SRC="$HERE/development/cycles/src"

mkdir -p "$(dirname "$SRC")"
if [ ! -d "$SRC/.git" ]; then
    git clone --filter=blob:none "$CYCLES_URL" "$SRC" >&2
fi
git -C "$SRC" fetch --quiet origin "$CYCLES_COMMIT" 2>/dev/null || true
git -C "$SRC" -c advice.detachedHead=false checkout --quiet "$CYCLES_COMMIT"
git lfs version >/dev/null 2>&1 || { echo "git-lfs is required (brew install git-lfs)" >&2; exit 1; }
(cd "$SRC" && "$PYTHON" src/cmake/make_update.py --no-cycles) >&2

[ -d "$PACK/usd" ] || { echo "Blender's pack didn't appear at $PACK" >&2; exit 1; }
# Only the folder goes to stdout: callers capture it.
printf '%s\n' "$PACK"
