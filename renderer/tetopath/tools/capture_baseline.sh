#!/bin/sh
# Phase 0 baseline capture for the retired AppKit app (docs/design/39-phase0-audit.md §4).
#
# Requires Screen Recording permission for the terminal running this script.
# On macOS 15+ the first run prompts; if `screencapture` prints
# "could not create image from display", grant the permission in
# System Settings > Privacy & Security > Screen Recording and run again.
#
# Usage: tools/capture_baseline.sh [app-path]
set -e
cd "$(dirname "$0")/.."

APP="${1:-build/baseline/tetopath.app}"
OUT="build/baseline/shots"
mkdir -p "$OUT"

if [ ! -x "$APP/Contents/MacOS/tetopath" ]; then
  echo "error: $APP is missing. Build it with ./build.sh, then copy it:" >&2
  echo "       ditto build/tetopath.app build/baseline/tetopath.app" >&2
  exit 1
fi

open "$APP"
trap 'osascript -e "tell application \"tetopath\" to quit" >/dev/null 2>&1 || true' EXIT

# Let the window appear and the first progressive frame settle.
sleep 6

BOUNDS="$(osascript -e 'tell application "System Events" to tell process "tetopath" to get {position, size} of window 1' 2>/dev/null || true)"
if [ -z "$BOUNDS" ]; then
  echo "error: could not read the tetopath window bounds (Accessibility permission?)." >&2
  exit 1
fi

X="$(echo "$BOUNDS" | cut -d, -f1 | tr -d ' ')"
Y="$(echo "$BOUNDS" | cut -d, -f2 | tr -d ' ')"
W="$(echo "$BOUNDS" | cut -d, -f3 | tr -d ' ')"
H="$(echo "$BOUNDS" | cut -d, -f4 | tr -d ' ')"

# Full window, then the three workspace panes and the node graph.
screencapture -x -o -R"$X,$Y,$W,$H" "$OUT/01-main-window.png"
screencapture -x -o -R"$X,$Y,$((W * 2 / 3)),$H" "$OUT/02-viewport.png"
screencapture -x -o -R"$((X + W * 2 / 3)),$Y,$((W / 3)),$H" "$OUT/03-inspector.png"
screencapture -x -o -R"$X,$((Y + H * 2 / 3)),$W,$((H / 3))" "$OUT/04-node-editor-bottom-bar.png"

echo "wrote:"
ls -1 "$OUT"
