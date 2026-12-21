#!/bin/sh
# Fetch the pinned OpenImageDenoise release for the optional denoiser
# (docs/design/37). The runtime is a build-time dependency only; it is not
# committed to this repository.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
PIN=2.5.1
OS=$(uname -s)
ARCH=$(uname -m)
case "$OS:$ARCH" in
  Darwin:arm64)
    SHA256=98e0aca8e7ab69e9f4f0191582a500fd8b0d9085d68662f18ab6469e934a6efd
    SUFFIX=arm64.macos
    ;;
  Darwin:x86_64)
    SHA256=a4341639005a33ce0d944bd7c771ce34de1465be7eb3189b7c3b5b0064429832
    SUFFIX=x86_64.macos
    ;;
  *)
    echo "error: no pinned OIDN $PIN release for $OS $ARCH (macOS arm64/x86_64 only)." >&2
    exit 1
    ;;
esac

NAME="oidn-$PIN.$SUFFIX"
DEST="$ROOT/third_party/$NAME"
URL="https://github.com/RenderKit/oidn/releases/download/v$PIN/$NAME.tar.gz"

if [ -f "$DEST/include/OpenImageDenoise/oidn.h" ] && \
   [ -f "$DEST/lib/libOpenImageDenoise.dylib" ]; then
  echo "OpenImageDenoise $PIN already present at $DEST"
  exit 0
fi

if ! command -v curl >/dev/null 2>&1; then
  echo "error: curl is required to fetch OpenImageDenoise." >&2
  exit 1
fi

TMP=$(mktemp -d "${TMPDIR:-/tmp}/oidn-fetch.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
echo "fetching OpenImageDenoise $PIN ($SUFFIX)…"
curl -fsSL --retry 3 "$URL" -o "$TMP/$NAME.tar.gz"
if command -v shasum >/dev/null 2>&1; then
  ACTUAL=$(shasum -a 256 "$TMP/$NAME.tar.gz" | awk '{print $1}')
elif command -v sha256sum >/dev/null 2>&1; then
  ACTUAL=$(sha256sum "$TMP/$NAME.tar.gz" | awk '{print $1}')
else
  ACTUAL=""
fi
if [ -n "$ACTUAL" ] && [ "$ACTUAL" != "$SHA256" ]; then
  echo "error: OpenImageDenoise tarball checksum mismatch" >&2
  echo "       expected $SHA256" >&2
  echo "       got      $ACTUAL" >&2
  exit 1
fi
mkdir -p "$ROOT/third_party"
tar -xzf "$TMP/$NAME.tar.gz" -C "$ROOT/third_party"
if [ ! -f "$DEST/include/OpenImageDenoise/oidn.h" ] || \
   [ ! -f "$DEST/lib/libOpenImageDenoise.dylib" ]; then
  echo "error: unpacked archive did not produce $DEST" >&2
  exit 1
fi
echo "OpenImageDenoise $PIN fetched into $DEST"
