#!/bin/sh
# Watch Operandi source and regenerate the .app on every code edit.
#
# Rebuilds incrementally (qa profile), so a small change recompiles in
# seconds rather than a minute. Runs rebuild-app.sh whenever any Rust source,
# Cargo manifest, asset, or form JSON under the watched paths changes.
#
# Usage:
#   ./scripts/watch-app.sh                  # watch defaults, rebuild on change
#   OPERANDI_DEV_NAME="My Build" ./scripts/watch-app.sh
#   OPERANDI_CYCLES=1 ./scripts/watch-app.sh
#
# Press Ctrl-C to stop.
#
# Prefers fswatch (event-driven, low CPU) if installed; otherwise falls back
# to a polling loop (no extra dependencies).
set -eu
cd "$(dirname "$0")/.."

: "${OPERANDI_DEV_PROFILE:=qa}"
: "${OPERANDI_CYCLES:=0}"
# USD off by default: enabling it needs scripts/build-cycles.sh's library
# pack + scripts/build-usd.sh first (see rebuild-app.sh).
: "${OPERANDI_USD:=0}"
: "${OPERANDI_PYTHON_BUILD:=0}"
: "${OPERANDI_PAINTING:=1}"
# OPERANDI_OFFLINE=1 sets CARGO_NET_OFFLINE=true (see rebuild-app.sh).
if [ "${OPERANDI_OFFLINE:-0}" = 1 ]; then
    export CARGO_NET_OFFLINE=true
fi

export OPERANDI_DEV_PROFILE OPERANDI_CYCLES OPERANDI_USD OPERANDI_PYTHON_BUILD OPERANDI_PAINTING

# Initial build so there's always an .app to look at.
echo "==> Initial build before watching..."
./scripts/rebuild-app.sh >&2

WATCH_DIRS="crates assets scripts Cargo.toml Cargo.lock rust-toolchain.toml"
EXT_FILTER='\.(rs|toml|lock|json|png|icns|plist|svg|wgsl|vert|frag|comp)$'

rebuild() {
    echo "==> Change detected at $(date '+%H:%M:%S') — rebuilding .app" >&2
    if ./scripts/rebuild-app.sh >&2; then
        echo "==> .app rebuilt: development/$(printf '%s' "${OPERANDI_DEV_NAME:-Operandi unknown}" | sed 's/ /-/g').app" >&2
    else
        echo "!! build failed, keeping previous .app" >&2
    fi
    echo "==> watching again..." >&2
}

if command -v fswatch >/dev/null 2>&1; then
    echo "==> Watching with fswatch (Ctrl-C to stop)..." >&2
    # -l 0.2 : settle latency (batch rapid edits into one rebuild)
    # -e : exclude regex, -i : include regex
    fswatch -l 0.2 -e '.*' -i "$EXT_FILTER" $WATCH_DIRS | while read -r _; do
        rebuild
    done
else
    echo "==> fswatch not found; watching with a 2-second poll (Ctrl-C to stop)..." >&2
    while true; do
        sleep 2
        # Rebuild if any watched file is newer than a sentinel we touch after each build.
        if [ ! -f .watch-sentinel ]; then
            touch .watch-sentinel
        fi
        changed=$(find $WATCH_DIRS -type f \( $EXT_FILTER \) -newer .watch-sentinel 2>/dev/null | head -1)
        if [ -n "$changed" ]; then
            rebuild
            touch .watch-sentinel
        fi
    done
fi
