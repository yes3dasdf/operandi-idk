#!/bin/sh
# build_osl_toolchain.sh — build the pinned author-time `oslc`/`oslinfo`
# (docs/design/29-osl-gpu-compiler.md O0/O6, docs/design/29 §2, docs/design/osomsl.md §8).
#
# The repository vendors the OSL 1.15.3.0 source under
# an OpenShadingLanguage 1.15.3 source checkout as reference. This script
# configures and builds only the compiler and query tools out-of-tree into
# `build/osl-toolchain`, so the vendored tree stays untouched and the renderer
# never links LLVM or liboslexec.
#
# Usage:
#   tools/build_osl_toolchain.sh [--clean]
#
#   TETOPATH_OSL_ROOT="$PWD/build/osl-toolchain" ./tests/osl_compat.sh
#
# Environment:
#   TETOPATH_OSL_SOURCE   OSL source tree (default: vendored 1.15.3.0)
#   TETOPATH_OSL_BUILD    build directory (default: build/osl-toolchain)
#   JOBS                  parallel build jobs (default: logical CPUs)
#   LLVM_ROOT             LLVM install prefix (auto-detected from llvm-config
#                         or Homebrew `llvm@NN`/`llvm` formulae)
#   OpenImageIO_ROOT      OpenImageIO prefix (auto-detected via Homebrew)
#   ROBINMAP_INCLUDE_DIR  robin-map include directory containing tsl/
#                         robin_map.h (auto-downloaded to the build dir)
#
# Dependencies (all author-time only): CMake >= 3.19, a C++17 compiler,
# Bison >= 3, Flex, LLVM, OpenImageIO, and robin-map headers. On macOS the
# Homebrew formula names are `bison`, `flex`, `llvm@21`/`llvm`,
# `openimageio`, and `robin-map`.
#
# The build deliberately disables OSL tests, plugins, shaders, Python bindings
# and LLVM bitcode. Only `oslc`, `oslinfo` and their support libraries are
# produced; `share/OSL/shaders` is populated from the source tree so
# `tools/osl_toolchain.sh` can resolve `stdosl.h`.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
# The OSL source tree is not vendored. Point TETOPATH_OSL_SOURCE at an
# OpenShadingLanguage 1.15.3 checkout.
REPO="$ROOT"
SRC="${TETOPATH_OSL_SOURCE:-$REPO/third_party/OpenShadingLanguage}"
BUILD="${TETOPATH_OSL_BUILD:-$ROOT/build/osl-toolchain}"
PIN=1.15.3

CLEAN=0
for arg in "$@"; do
  case "$arg" in
    --clean) CLEAN=1 ;;
    -h|--help)
      sed -n '2,34p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "build_osl_toolchain: unknown argument: $arg" >&2
      exit 2
      ;;
  esac
done

need() {
  command -v "$1" >/dev/null 2>&1 || {
    echo "build_osl_toolchain: missing '$1' on PATH" >&2
    echo "  $2" >&2
    exit 1
  }
}

need cmake "Install CMake 3.19 or newer (e.g. brew install cmake)."
need git "Install git (needed for the pinned robin-map download)."

if [ ! -f "$SRC/CMakeLists.txt" ]; then
  echo "build_osl_toolchain: OSL source not found: $SRC" >&2
  echo "  Set TETOPATH_OSL_SOURCE to the OSL 1.15.3.0 source tree." >&2
  exit 1
fi

# Bison: macOS ships 2.3, which OSL cannot use. Prefer Homebrew's keg.
_BISON_VER=$(bison --version 2>/dev/null | sed -n '1s/.* \([0-9][0-9.]*\).*/\1/p')
case "$_BISON_VER" in
  3.*|4.*|[5-9].*) ;;
  *)
    for candidate in /opt/homebrew/opt/bison/bin /usr/local/opt/bison/bin; do
      if [ -x "$candidate/bison" ]; then
        PATH="$candidate:$PATH"
        export PATH
        break
      fi
    done
    _BISON_VER=$(bison --version 2>/dev/null | sed -n '1s/.* \([0-9][0-9.]*\).*/\1/p')
    ;;
esac
case "$_BISON_VER" in
  3.*|4.*|[5-9].*) ;;
  *)
    echo "build_osl_toolchain: Bison >= 3 is required (found '${_BISON_VER:-none}')" >&2
    echo "  macOS: brew install bison, then re-run; the script adds its bin/" >&2
    exit 1
    ;;
esac
need flex "Install Flex (e.g. brew install flex); OSL needs it to build the lexer."

_generator="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then
  _generator=Ninja
fi

# LLVM: OSL's configure aborts without it. Prefer an explicit root, then the
# active llvm-config, then the usual Homebrew kegs.
_llvm_root=""
if [ -n "${LLVM_ROOT:-}" ] && [ -x "$LLVM_ROOT/bin/llvm-config" ]; then
  _llvm_root=$LLVM_ROOT
elif command -v llvm-config >/dev/null 2>&1; then
  _llvm_root=$(llvm-config --prefix)
else
  for candidate in /opt/homebrew/opt/llvm@21 /opt/homebrew/opt/llvm@22 \
                   /opt/homebrew/opt/llvm /usr/local/opt/llvm@21 \
                   /usr/local/opt/llvm; do
    if [ -x "$candidate/bin/llvm-config" ]; then
      _llvm_root=$candidate
      break
    fi
  done
fi
if [ -z "$_llvm_root" ]; then
  echo "build_osl_toolchain: LLVM not found" >&2
  echo "  Set LLVM_ROOT or install LLVM (e.g. brew install llvm@21)." >&2
  exit 1
fi
LLVM_ROOT=$_llvm_root
export LLVM_ROOT

# Collect dependency prefixes. Homebrew installs are keg-only, so OSL's CMake
# needs a hint for each one rather than relying on /usr/local.
_prefixes=$_llvm_root
_have_oiio=0
_add_prefix() {
  [ -n "$1" ] && [ -d "$1" ] || return 0
  case ":$_prefixes:" in
    *":$1:"*) ;;
    *) _prefixes="$_prefixes;$1" ;;
  esac
}

if [ -n "${OpenImageIO_ROOT:-}" ] && [ -d "$OpenImageIO_ROOT" ]; then
  _add_prefix "$OpenImageIO_ROOT"
  _have_oiio=1
fi
if command -v brew >/dev/null 2>&1; then
  for formula in openimageio imath openexr tbb pugixml bison opencolorio; do
    _add_prefix "$(brew --prefix "$formula" 2>/dev/null || true)"
  done
  if [ "$_have_oiio" = "0" ] && [ -d "$(brew --prefix openimageio 2>/dev/null || true)" ]; then
    _have_oiio=1
  fi
fi
for candidate in /opt/homebrew/opt/openimageio /usr/local/opt/openimageio; do
  _add_prefix "$candidate"
  [ -d "$candidate" ] && _have_oiio=1
done
if [ "$_have_oiio" = "0" ]; then
  echo "build_osl_toolchain: OpenImageIO not found" >&2
  echo "  Set OpenImageIO_ROOT or install it (e.g. brew install openimageio)." >&2
  exit 1
fi

# robin-map: OSL downloads a copy into the *source* tree when it cannot find
# one. Keep the vendored tree pristine by staging the pinned headers in the
# build directory and pinning ROBINMAP_INCLUDE_DIR.
_robin_include="${ROBINMAP_INCLUDE_DIR:-}"
if [ -z "$_robin_include" ] && [ -f "$BUILD/deps/robin-map/include/tsl/robin_map.h" ]; then
  _robin_include=$BUILD/deps/robin-map/include
fi
if [ -z "$_robin_include" ]; then
  echo "build_osl_toolchain: fetching robin-map v0.6.2 into $BUILD/deps"
  mkdir -p "$BUILD/deps"
  if ! git -c advice.detachedHead=false clone --quiet --branch v0.6.2 --depth 1 \
       https://github.com/Tessil/robin-map "$BUILD/deps/robin-map"; then
    echo "build_osl_toolchain: could not fetch robin-map" >&2
    echo "  Install robin-map, or set ROBINMAP_INCLUDE_DIR to a directory" >&2
    echo "  containing tsl/robin_map.h, then re-run." >&2
    exit 1
  fi
  _robin_include=$BUILD/deps/robin-map/include
fi
if [ ! -f "$_robin_include/tsl/robin_map.h" ]; then
  echo "build_osl_toolchain: ROBINMAP_INCLUDE_DIR lacks tsl/robin_map.h: $_robin_include" >&2
  exit 1
fi

if [ "$CLEAN" = "1" ]; then
  rm -rf "$BUILD/CMakeCache.txt" "$BUILD/CMakeFiles"
fi

_osl_version=$(sed -n 's/^set (OSL_VERSION "\([0-9][0-9.]*\)").*/\1/p' "$SRC/CMakeLists.txt" | head -n 1)
case "$_osl_version" in
  "$PIN"|"$PIN".*) ;;
  *)
    if [ "${TETOPATH_OSL_ALLOW_SOURCE_MISMATCH:-0}" != "1" ]; then
      echo "build_osl_toolchain: source version '${_osl_version:-unknown}' != pinned $PIN" >&2
      echo "  Set TETOPATH_OSL_ALLOW_SOURCE_MISMATCH=1 only for deliberate experiments." >&2
      exit 1
    fi
    ;;
esac

echo "build_osl_toolchain: OSL $_osl_version from $SRC"
echo "build_osl_toolchain: LLVM $("$_llvm_root/bin/llvm-config" --version)"
echo "build_osl_toolchain: robin-map $_robin_include"

cmake -S "$SRC" -B "$BUILD" -G "$_generator" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$BUILD/install" \
  -DCMAKE_PREFIX_PATH="$_prefixes" \
  -DOSL_BUILD_TESTS=OFF \
  -DOSL_BUILD_PLUGINS=OFF \
  -DOSL_BUILD_SHADERS=OFF \
  -DINSTALL_DOCS=OFF \
  -DUSE_LLVM_BITCODE=OFF \
  -DUSE_PYTHON=OFF \
  -DBUILD_MISSING_ROBINMAP=OFF \
  -DROBINMAP_INCLUDE_DIR="$_robin_include"

JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
cmake --build "$BUILD" --target oslc oslinfo --parallel "$JOBS"

# tools/osl_toolchain.sh expects <root>/share/OSL/shaders/stdosl.h. `oslc` can
# only parse sources once this header is resolvable.
mkdir -p "$BUILD/share/OSL/shaders"
cp "$SRC"/src/shaders/*.h "$BUILD/share/OSL/shaders/"

cat <<EOF

Built the pinned author-time toolchain:
  oslc:    $BUILD/bin/oslc
  oslinfo: $BUILD/bin/oslinfo
  shaders: $BUILD/share/OSL/shaders

Use it with:
  TETOPATH_OSL_ROOT="$BUILD" ./tests/osl_compat.sh
  TETOPATH_OSL_ROOT="$BUILD" ./tests/osl_corpus.sh
EOF
