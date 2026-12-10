#!/bin/sh
# osl_toolchain.sh — locate the author-time OSL compiler (docs/design/29 §2,
# docs/design/29-osl-gpu-compiler.md O0).
#
# OSL is a build/authoring dependency, never a runtime link. This helper finds
# `oslc`/`oslinfo`, exposes the standard shader include directory, and (on
# macOS) adds the prebuilt kit's sibling library directories to
# DYLD_FALLBACK_LIBRARY_PATH. It is safe to source from build.sh or a test
# script:
#
#   . "$ROOT/tools/osl_toolchain.sh"
#   if osl_toolchain_init; then ...; fi
#
# Search order:
#   1. $OSLC and $OSLINFO (explicit paths)
#   2. PATH
#   3. $TETOPATH_OSL_ROOT / $OSL_ROOT
#   4. Homebrew (`openshadinglanguage` or `osl`)
#   5. A Blender source checkout or app bundle:
#        $TETOPATH_BLENDER_ROOT / $BLENDER_ROOT / $HOME/devel/blender
#        /Applications/Blender.app/Contents/Resources
#
# A toolchain built by `tools/build_osl_toolchain.sh` under
# `build/osl-toolchain` is selected by the OSL test wrappers automatically
# (they set $TETOPATH_OSL_ROOT unless the caller already named a root).
#
# The pinned version is 1.15.3.0. A local build from the vendored source is the
# canonical way to obtain it (`tools/build_osl_toolchain.sh`); a Blender
# prebuilt kit or another compiler may parse the corpus, but the golden op
# counts/hashes are pinned to this version; set
# TETOPATH_OSL_ALLOW_VERSION_MISMATCH=1 to experiment.
#
# Executed directly (`tools/osl_toolchain.sh`) it prints the resolved paths and
# exits non-zero when the toolchain is absent.

OSL_TOOLCHAIN_PIN="${OSL_TOOLCHAIN_PIN:-1.15.3}"
OSL_TOOLCHAIN_VERSION=""
OSL_TOOLCHAIN_ERROR=""

_osl_toolchain_libdirs() {
  # Collect every `lib` directory under a Blender prebuilt root. OSL's dylibs
  # reference OpenImageIO, Imath, TBB, OpenEXR, and OpenColorIO by @rpath, and
  # the Blender kit keeps those in sibling package directories.
  find "$1" -type d -name lib -maxdepth 4 2>/dev/null | tr '\n' ':'
}

_osl_toolchain_accept_root() {
  # $1 = candidate root (the directory containing bin/oslc and share/OSL).
  root="$1"
  [ -n "$root" ] || return 1
  [ -x "$root/bin/oslc" ] || return 1
  [ -x "$root/bin/oslinfo" ] || return 1
  OSL_ROOT="$root"
  OSLC="$root/bin/oslc"
  OSLINFO="$root/bin/oslinfo"
  return 0
}

_osl_toolchain_accept_bin() {
  # $1 = candidate bin directory. Derive the root as its parent.
  [ -n "$1" ] || return 1
  [ -x "$1/oslc" ] || return 1
  [ -x "$1/oslinfo" ] || return 1
  OSL_ROOT=$(CDPATH= cd -- "$1/.." && pwd)
  OSLC="$1/oslc"
  OSLINFO="$1/oslinfo"
  return 0
}

osl_toolchain_init() {
  OSL_TOOLCHAIN_ERROR=""
  OSL_TOOLCHAIN_VERSION=""

  # 1. Explicit tool paths.
  if [ -n "${OSLC:-}" ] && [ -n "${OSLINFO:-}" ] && \
     [ -x "${OSLC}" ] && [ -x "${OSLINFO}" ]; then
    OSL_ROOT=$(CDPATH= cd -- "$(dirname -- "$OSLC")/.." && pwd)
  # 2. PATH.
  elif command -v oslc >/dev/null 2>&1 && \
       command -v oslinfo >/dev/null 2>&1; then
    _osl_toolchain_accept_bin "$(dirname -- "$(command -v oslc)")"
  # 3. Explicit roots.
  elif [ -n "${TETOPATH_OSL_ROOT:-}" ] && \
       _osl_toolchain_accept_root "$TETOPATH_OSL_ROOT"; then
    :
  elif [ -n "${OSL_ROOT:-}" ] && _osl_toolchain_accept_root "$OSL_ROOT"; then
    :
  # 4. Homebrew.
  elif command -v brew >/dev/null 2>&1 && \
       _osl_toolchain_accept_root "$(brew --prefix openshadinglanguage 2>/dev/null)/"; then
    :
  elif command -v brew >/dev/null 2>&1 && \
       _osl_toolchain_accept_root "$(brew --prefix osl 2>/dev/null)/"; then
    :
  # 5. Blender source checkout / app bundle.
  else
    for blender_root in \
      "${TETOPATH_BLENDER_ROOT:-}" \
      "${BLENDER_ROOT:-}" \
      "$HOME/devel/blender" \
      "/Applications/Blender.app/Contents/Resources"; do
      [ -n "$blender_root" ] || continue
      [ -d "$blender_root" ] || continue
      candidate=$(find "$blender_root" -maxdepth 5 -type d \
        \( -path '*/lib/*/osl' -o -path '*/osl/bin' \) 2>/dev/null | head -n 1)
      [ -n "$candidate" ] || continue
      case "$candidate" in
        */bin) _osl_toolchain_accept_bin "$candidate" && break ;;
        *) _osl_toolchain_accept_root "$candidate" && break ;;
      esac
    done
  fi

  if [ -z "${OSLC:-}" ] || [ ! -x "${OSLC:-/nonexistent}" ]; then
    OSL_TOOLCHAIN_ERROR="OSL: compiler 'oslc' not found"
    unset OSLC OSLINFO OSL_ROOT OSL_INCLUDE_PATH
    return 1
  fi

  # The include directory is part of the kit; oslc needs it for stdosl.h.
  if [ -d "$OSL_ROOT/share/OSL/shaders" ]; then
    OSL_INCLUDE_PATH="$OSL_ROOT/share/OSL/shaders"
  else
    OSL_INCLUDE_PATH=""
  fi

  # macOS: make the kit's sibling libraries resolvable without touching the
  # system loader path. Preserve any caller-provided search path.
  if [ "$(uname -s)" = "Darwin" ]; then
    kit_parent=$(dirname -- "$OSL_ROOT")
    libs=$(_osl_toolchain_libdirs "$kit_parent")
    libs="${OSL_ROOT}/lib:${libs}${DYLD_FALLBACK_LIBRARY_PATH:-}"
    DYLD_FALLBACK_LIBRARY_PATH="$libs"
    export DYLD_FALLBACK_LIBRARY_PATH
  fi
  export OSLC OSLINFO OSL_ROOT OSL_INCLUDE_PATH

  # `oslc --version` is not a supported flag; `-h` and oslinfo --help are.
  help=$("$OSLINFO" --help 2>&1 || true)
  OSL_TOOLCHAIN_VERSION=$(printf '%s\n' "$help" | \
    sed -n 's/.*Open Shading Language \([0-9][0-9.]*\).*/\1/p' | head -n 1)
  if [ -z "$OSL_TOOLCHAIN_VERSION" ]; then
    OSL_TOOLCHAIN_ERROR="OSL: compiler '$OSLC' is not runnable (missing dylibs?)"
    return 1
  fi
  case "$OSL_TOOLCHAIN_VERSION" in
    "$OSL_TOOLCHAIN_PIN"|"$OSL_TOOLCHAIN_PIN".*) ;;
    *)
      if [ "${TETOPATH_OSL_ALLOW_VERSION_MISMATCH:-0}" != "1" ]; then
        OSL_TOOLCHAIN_ERROR="OSL: compiler version $OSL_TOOLCHAIN_VERSION does not match pinned $OSL_TOOLCHAIN_PIN (set TETOPATH_OSL_ALLOW_VERSION_MISMATCH=1 to override)"
        return 1
      fi
      ;;
  esac
  return 0
}

# Direct execution: report the resolved toolchain. `return` succeeds only when
# this file is sourced, so the report is skipped by build.sh and test scripts.
_osl_toolchain_sourced=0
(return 0 2>/dev/null) && _osl_toolchain_sourced=1
if [ "$_osl_toolchain_sourced" = "0" ]; then
  if osl_toolchain_init; then
    printf 'OSLC=%s\n' "$OSLC"
    printf 'OSLINFO=%s\n' "$OSLINFO"
    printf 'OSL_ROOT=%s\n' "$OSL_ROOT"
    printf 'OSL_VERSION=%s\n' "$OSL_TOOLCHAIN_VERSION"
    printf 'OSL_INCLUDE_PATH=%s\n' "$OSL_INCLUDE_PATH"
    printf 'DYLD_FALLBACK_LIBRARY_PATH=%s\n' "${DYLD_FALLBACK_LIBRARY_PATH:-}"
  else
    printf '%s\n' "$OSL_TOOLCHAIN_ERROR" >&2
    exit 1
  fi
fi
