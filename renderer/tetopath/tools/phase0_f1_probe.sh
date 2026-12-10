#!/bin/sh
# Phase 0 F1 runtime probe (docs/design/39-phase0-audit.md §5.1, §5.2).
#
# Proves the dispatch rule behind finding F1 with the real editor rather than by
# reading the registry:
#   A. delete with Super (Cmd) held -> the any-modifier "Selection.delete"
#      binding fires, so Cmd+Delete reaches teto.
#   B. the same chord on a command bound with an explicit no-modifier mask
#      (Super+P -> Geometry.Separate.Selection) does nothing, so explicit masks
#      reject Super.
# The plain Delete control run shows the binding is live at all.
#
# Usage: tools/phase0_f1_probe.sh [build-dir]
set -e
cd "$(dirname "$0")/.."
REPO="$PWD"
BUILD="${1:-build/teto-metal}"
EDITOR="$REPO/$BUILD/bin/editor"
TETO="$REPO/third_party/tetogui"
OUT="$REPO/build/baseline"
MCP="$TETO/scripts/mcp_call.py"
PORT="${TETO_MCP_PORT:-3743}"

if [ ! -x "$EDITOR" ]; then
  echo "error: $EDITOR is missing; build it first" >&2
  exit 1
fi

mkdir -p "$OUT"
LOG="$OUT/teto-f1-probe.log"

( cd "$TETO" && "$EDITOR" >"$LOG" 2>&1 ) &
LAUNCH_PID=$!
trap 'kill "$LAUNCH_PID" 2>/dev/null || true' EXIT

i=0
while [ "$i" -lt 120 ]; do
  if curl -fsS "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; then
    break
  fi
  i=$((i + 1))
  sleep 0.5
done
if ! curl -fsS "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; then
  echo "error: the editor MCP server did not become ready; see $LOG" >&2
  exit 1
fi

call() {
  python3 "$MCP" "$@" --port "$PORT"
}

# Node names only, so a diff is readable.
names() {
  call get_scene_nodes '{"scene_name":"Default Scene"}' \
    | python3 -c 'import json,sys; d=json.load(sys.stdin); print("\n".join(sorted(n.get("name","?") for n in d.get("nodes",[]))))'
}

select_tetrahedron() {
  call select_items '{"scene_name":"Default Scene","paths":["tetrahedron"],"active":"tetrahedron"}' >/dev/null
}

{
  echo "== before"
  names

  echo "== A: select tetrahedron, Super+Delete (any-modifier binding)"
  select_tetrahedron
  call key_press '{"key":"delete","modifiers":["super"]}' >/dev/null
  sleep 1
  names

  echo "== A2: undo"
  call undo '{"count":1}' >/dev/null
  sleep 1
  names

  echo "== B: select tetrahedron, Super+P (explicit no-modifier binding)"
  select_tetrahedron
  call key_press '{"key":"p","modifiers":["super"]}' >/dev/null
  sleep 1
  names

  echo "== C: control, plain Delete"
  select_tetrahedron
  call key_press '{"key":"delete"}' >/dev/null
  sleep 1
  names
} > "$OUT/teto-f1-probe.txt" 2>&1

call request_exit '{}' > /dev/null || true
wait "$LAUNCH_PID" 2>/dev/null || true
trap - EXIT

cat "$OUT/teto-f1-probe.txt"
