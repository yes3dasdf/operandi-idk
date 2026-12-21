#!/bin/sh
# Rebuild the Operandi .app after code edits.
#
# A thin wrapper around scripts/bundle-dev.sh that reuses the same QA profile
# and feature flags every time, so rebuilds are incremental and predictable.
#
# Usage:
#   ./scripts/rebuild-app.sh                 # rebuild with defaults
#   OPERANDI_DEV_NAME="My Build" ./scripts/rebuild-app.sh
#
# The app lands in ~/Developer/Operandi-Builds/ (OPERANDI_DEV_OUTPUT to
# override) and a symlink is kept at development/<name>.app. Set
# OPERANDI_DEV_DATA to point the app at a scratch data folder (recommended
# for QA, per AGENTS.md).
set -eu
cd "$(dirname "$0")/.."

# Defaults (override via environment before calling):
: "${OPERANDI_DEV_PROFILE:=qa}"
: "${OPERANDI_DEV_OUTPUT:=$HOME/Developer/Operandi-Builds}"
# The renderer (tetopath) is on by default in bundle-dev.sh.
# USD is off by default here: bundle-dev.sh's macOS default would try
# scripts/build-usd.sh, which needs Blender's library pack from
# scripts/fetch-library-pack.sh. Enable with OPERANDI_USD=1 once that exists.
: "${OPERANDI_USD:=0}"
: "${OPERANDI_PYTHON_BUILD:=0}"
: "${OPERANDI_PAINTING:=1}"
# Once every crate in Cargo.lock is cached, set OPERANDI_OFFLINE=1 to forbid
# Cargo from touching the network. It fails fast on any missing crate instead
# of retrying slow downloads. Leave it off until a full build succeeds once.
if [ "${OPERANDI_OFFLINE:-0}" = 1 ]; then
    export CARGO_NET_OFFLINE=true
fi
# Export so bundle-dev.sh sees the values (its own macOS default for USD
# would otherwise turn an unexported 0 back into 1).
export OPERANDI_DEV_PROFILE OPERANDI_DEV_OUTPUT OPERANDI_USD OPERANDI_PYTHON_BUILD OPERANDI_PAINTING

echo "==> Rebuilding Operandi .app (profile=$OPERANDI_DEV_PROFILE, usd=$OPERANDI_USD, python=$OPERANDI_PYTHON_BUILD)" >&2
# bundle-dev.sh's final stdout line is the bundle path. Keep build chatter on
# stderr and emit only that path on stdout, so callers can capture it safely.
OUT="$(mktemp)"
trap 'rm -f "$OUT"' EXIT
if scripts/bundle-dev.sh >"$OUT" 2>&1; then
    cat "$OUT" >&2
    grep -E '\.app$' "$OUT" | tail -1
else
    cat "$OUT" >&2
    exit 1
fi
