#!/bin/sh
# Xcode build-phase helper for the Operandi wrapper project.
#
# Runs scripts/rebuild-app.sh (the same cargo + bundle path as a normal QA
# build), then stages the finished .app as Xcode's build product so Xcode's
# signing and "Run" action operate on the real app. Also keeps a stable copy
# at /Users/a/devel/Operandi.app.
#
# Environment:
#   SRCROOT, TARGET_BUILD_DIR, PRODUCT_NAME, EXECUTABLE_NAME  (from Xcode)
#   OPERANDI_XCODE_SKIP_BUILD=1  stub build for validating the Xcode project
#   OPERANDI_OFFLINE=1           forbid Cargo network access (once cached)
#   OPERANDI_DEV_NAME / OPERANDI_TETOPATH / OPERANDI_PAINTING  (passed through)
set -eu
: "${SRCROOT:?must be run from Xcode}"
: "${TARGET_BUILD_DIR:?must be run from Xcode}"
: "${PRODUCT_NAME:=Operandi}"
: "${EXECUTABLE_NAME:=operandi-app}"

# The qa profile inherits release's strip=debuginfo. For LLDB source-level
# debugging, opt into debug info (slower, larger build) without changing the
# profile in Cargo.toml.
if [ "${OPERANDI_XCODE_DEBUG_SYMBOLS:-0}" = 1 ]; then
    export CARGO_PROFILE_QA_DEBUG=true
    export CARGO_PROFILE_QA_STRIP=none
fi

# The checkout's .git has no commits, so bundle-dev.sh's branch/commit
# fallback can contain a newline. A fixed dev name keeps the bundle path clean.
if [ -z "${OPERANDI_DEV_NAME:-}" ]; then
    OPERANDI_DEV_NAME="Operandi Xcode"
    export OPERANDI_DEV_NAME
fi

ROOT="$(cd "$SRCROOT/.." && pwd -P)"
cd "$ROOT"
PRODUCT="$TARGET_BUILD_DIR/$PRODUCT_NAME.app"

# Validation stub: make a minimal launchable bundle without a cargo build.
if [ "${OPERANDI_XCODE_SKIP_BUILD:-0}" = 1 ]; then
    mkdir -p "$PRODUCT/Contents/MacOS"
    cp "$SRCROOT/Info.plist" "$PRODUCT/Contents/Info.plist"
    printf '#!/bin/sh\nexit 0\n' > "$PRODUCT/Contents/MacOS/$EXECUTABLE_NAME"
    chmod +x "$PRODUCT/Contents/MacOS/$EXECUTABLE_NAME"
    echo "stubbed $PRODUCT"
    exit 0
fi

# rebuild-app.sh prints its one status line, then the bundle path on stdout.
APP="$(./scripts/rebuild-app.sh | tail -1)"
[ -d "$APP" ] || { echo "no app bundle at '$APP'" >&2; exit 1; }

rm -rf "$PRODUCT"
ditto --norsrc --noextattr "$APP" "$PRODUCT"

# User's requested destination: a stable, replaceable copy.
DEST="/Users/a/devel"
if [ -d "$DEST" ]; then
    rm -rf "$DEST/Operandi.app"
    ditto --norsrc --noextattr "$APP" "$DEST/Operandi.app"
    echo "copied $APP -> $DEST/Operandi.app"
fi
