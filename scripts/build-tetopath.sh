#!/bin/sh
# Builds liboperandi_tetopath (tetopath core + supervisor + Operandi's C
# bridge) into development/tetopath/install/lib, ready for
# `--features tetopath` on crates/operandi-tetopath.
#
#   scripts/build-tetopath.sh
#   TETOPATH_CLI=1 scripts/build-tetopath.sh
#
# TETOPATH_CLI=1 also builds the tetopath CLI into install/bin, which the
# golden-parity check needs (same .mrx through the CLI and the library). It
# compiles the core a second time, so it stays off by default.
#
# The source lives in renderer/tetopath, this repository's tetopath renderer
# (a hard fork; docs/additions/tetopath-replaces-cycles.md). OPERANDI_TETOPATH_SRC
# names another checkout explicitly; a symlink at development/tetopath/src is
# used as-is (the maintainer's setup points it at a live checkout). Otherwise
# renderer/tetopath is copied to development/tetopath/src and built there, so
# the renderer tree stays pristine: fetched MaterialX and build output land in
# the copy. scripts/sync-tetopath.sh refreshes the tree from an external
# working checkout when one is wanted; edit the renderer itself in
# renderer/tetopath. The bridge lives in
# crates/operandi-tetopath/native/; tetopath's source is not modified (the
# consume-snapshot patch is applied to a build copy). Metal kernels compile at build
# time (tetopath's contract), and the metallib + shader manifest install
# under share/tetopath, where the Rust side finds them through
# TETOPATH_METALLIB / TETOPATH_SHADER_MANIFEST.
set -eu
cd "$(dirname "$0")/.."
ROOT="$PWD"
INSTALL="$ROOT/development/tetopath/install"
LIVE_SRC="$ROOT/development/tetopath/src"
SOURCE_SRC="$ROOT/renderer/tetopath"
if [ -n "${OPERANDI_TETOPATH_SRC:-}" ]; then
    SRC="$OPERANDI_TETOPATH_SRC"
elif [ -L "$LIVE_SRC" ]; then
    SRC="$LIVE_SRC"
elif [ -f "$SOURCE_SRC/build.sh" ]; then
    mkdir -p "$LIVE_SRC"
    rsync -a --delete \
        --exclude='build/' \
        --exclude='third_party/MaterialX/' \
        --exclude='third_party/oidn/' \
        --exclude='third_party/oidn-*/' \
        "$SOURCE_SRC"/ "$LIVE_SRC"/
    SRC="$LIVE_SRC"
else
    SRC="$LIVE_SRC"
fi
if [ ! -f "$SRC/build.sh" ]; then
    echo "error: tetopath source not found at $SRC" >&2
    echo "       renderer/tetopath is missing; restore it from Git or set" >&2
    echo "       OPERANDI_TETOPATH_SRC to another checkout." >&2
    exit 1
fi
mkdir -p "$INSTALL/lib" "$INSTALL/share/tetopath"
cd "$SRC"
mkdir -p build/obj
CXXFLAGS="-std=c++17 -O2 -Wno-unused-result"
# Keep this source list in step with tetopath's own build.sh (2026-12-02
# refresh): device_config, gltf_material and the OSL table/conformance units
# are new since the 07246b3 pin.
CORE="src/core/json.cpp src/core/scene.cpp src/core/demo.cpp src/core/denoise.cpp src/core/denoise_film.cpp src/core/atrous.cpp src/core/aov.cpp src/core/exr.cpp src/core/render.cpp src/core/nrc.cpp src/core/layer.cpp src/core/material.cpp src/core/post.cpp src/core/mesh.cpp src/core/subdiv.cpp src/core/subdiv_native.cpp src/core/gltf.cpp src/core/gltf_material.cpp src/core/obj.cpp src/core/lxo.cpp src/core/meshio.cpp src/core/image.cpp src/core/volume.cpp src/core/outstage.cpp src/core/live.cpp src/core/film_layout.cpp src/core/settings.cpp src/core/camera.cpp src/core/device_config.cpp src/core/actionbar.cpp src/core/viewport.cpp src/core/modeling.cpp src/core/multires.cpp src/core/nodegraph.cpp src/core/node_catalog.cpp src/core/library.cpp src/core/lighting.cpp src/core/materialx.cpp src/core/shader_program.cpp src/core/shader_msl_emitter.cpp src/core/selection.cpp src/core/shader_report.cpp src/core/gl_viewport.cpp src/core/model_tools.cpp src/osl/oso_reader.cpp src/osl/ir.cpp src/osl/msl_emitter.cpp src/osl/osl_print.cpp src/osl/osl_program.cpp src/osl/osl_source_graph.cpp src/osl/osl_stdlib_table.cpp src/osl/osl_conformance.cpp src/osl/frontend/source.cpp src/osl/frontend/lexer.cpp src/osl/frontend/preprocessor.cpp src/osl/frontend/parser.cpp src/osl/frontend/ast_dump.cpp src/osl/frontend/spectral_intrinsics.cpp src/osl/frontend/types.cpp src/osl/frontend/lower.cpp src/osl/frontend/frontend.cpp"
# Operandi's snapshot-consumption patch is applied to a build copy, so the
# tetopath checkout stays pristine (docs/additions/tetopath-live-renderer.md
# §5.4).
mkdir -p build/operandi
python3 "$ROOT/crates/operandi-tetopath/native/consume_snapshot.py" \
  "$SRC/src/core/supervisor.cpp" build/operandi/supervisor.cpp
SUPERVISOR="build/operandi/supervisor.cpp src/core/live_server.cpp"
METAL_FRAMEWORKS="-framework Metal -framework MetalFX -framework Foundation"

# ── optional OIDN denoiser (tetopath's docs/design/37) ──────────────────────
# Present under third_party/oidn* (scripts/fetch_oidn.sh) means
# TETOPATH_HAVE_OIDN; without it post.cpp keeps the bilateral fallback and
# nothing links a third-party dylib. The source build tree excludes the fetched
# OIDN release, so search both the build copy and renderer/tetopath itself.
oidn_ok() {
  [ -f "$1/include/OpenImageDenoise/oidn.h" ] && \
  [ -f "$1/lib/libOpenImageDenoise.dylib" ]
}
OIDN_PREFIX="${TETO_OIDN_ROOT:-$SRC/third_party/oidn}"
if [ -z "${TETO_OIDN_ROOT:-}" ] && ! oidn_ok "$OIDN_PREFIX"; then
  for candidate in "$SRC"/third_party/oidn-* "$SOURCE_SRC"/third_party/oidn-* \
                   "$ROOT"/third_party/oidn-* "$ROOT"/third_party/oidn; do
    if [ -d "$candidate" ] && oidn_ok "$candidate"; then
      OIDN_PREFIX="$candidate"
      break
    fi
  done
fi
OIDN_LIBS=""
OIDN_RPATH="@loader_path/oidn/lib"
# Staged OIDN files are generated by this script; clear them first so a build
# with TETOPATH_OIDN=0 (or a different prefix) leaves no stale dylibs or
# licences behind for the app bundle to carry.
rm -rf "$INSTALL/lib/oidn" "$INSTALL/share/tetopath/licenses/oidn"
if [ "${TETOPATH_OIDN:-auto}" != "0" ] && oidn_ok "$OIDN_PREFIX"; then
  CXXFLAGS="$CXXFLAGS -DTETOPATH_HAVE_OIDN=1 -I$OIDN_PREFIX/include"
  OIDN_LIBS="-L$OIDN_PREFIX/lib -lOpenImageDenoise -Wl,-rpath,$OIDN_RPATH"
  mkdir -p "$INSTALL/lib/oidn/lib" "$INSTALL/share/tetopath/licenses/oidn"
  cp -R "$OIDN_PREFIX"/lib/libOpenImageDenoise*.dylib \
        "$OIDN_PREFIX"/lib/libtbb*.dylib "$INSTALL/lib/oidn/lib/"
  for lease in "$OIDN_PREFIX"/doc/LICENSE* \
               "$OIDN_PREFIX"/doc/third-party-programs*.txt; do
    [ -f "$lease" ] && cp "$lease" "$INSTALL/share/tetopath/licenses/oidn/"
  done
  echo "OIDN: $OIDN_PREFIX"
else
  echo "OIDN: not found (bilateral fallback only; run renderer/tetopath/scripts/fetch_oidn.sh)"
fi

# ── subdivision backend ──────────────────────────────────────────────────────
# OpenSubdiv is the runtime Catmull-Clark evaluator; TETOPATH_SUBDIV=native
# builds tetopath's in-tree evaluator instead (parity-only opt-out).
SUBDIV="${TETOPATH_SUBDIV:-opensubdiv}"
OSD_LIBS=""
if [ "$SUBDIV" = "native" ]; then
  CXXFLAGS="$CXXFLAGS -DTETOPATH_SUBDIV_NATIVE=1"
else
  OSD_PREFIX="${TETOPATH_OPENSUBDIV_PREFIX:-}"
  if [ -z "$OSD_PREFIX" ] && [ -d /opt/homebrew/opt/opensubdiv ]; then
    OSD_PREFIX=/opt/homebrew/opt/opensubdiv
  fi
  if [ -z "$OSD_PREFIX" ] || \
     [ ! -f "$OSD_PREFIX/include/opensubdiv/far/topologyRefiner.h" ] || \
     [ ! -f "$OSD_PREFIX/lib/libosdCPU.a" ]; then
    echo "error: OpenSubdiv not found (the Catmull-Clark backend)." >&2
    echo "       run: brew install opensubdiv" >&2
    echo "       or:  TETOPATH_SUBDIV=native scripts/build-tetopath.sh" >&2
    exit 1
  fi
  CXXFLAGS="$CXXFLAGS -I$OSD_PREFIX/include"
  OSD_LIBS="$OSD_PREFIX/lib/libosdCPU.a"
fi

# ── MaterialX (the .mtlx importer; tetopath builds it as static libraries) ──
MX_SOURCE="$SRC/third_party/MaterialX"
MX_BUILD="$SRC/build/materialx"
MX_INCLUDES="-I$MX_SOURCE/source -I$MX_BUILD/source"
MX_LIBS="$MX_BUILD/lib/libMaterialXFormat.a $MX_BUILD/lib/libMaterialXCore.a"
if [ ! -f "$MX_SOURCE/CMakeLists.txt" ]; then
  sh "$SRC/scripts/fetch_materialx.sh"
fi
if [ ! -f "$MX_BUILD/lib/libMaterialXCore.a" ] || \
   [ ! -f "$MX_BUILD/lib/libMaterialXFormat.a" ] || \
   [ ! -f "$MX_BUILD/source/MaterialXCore/Generated.h" ]; then
  if ! command -v cmake >/dev/null 2>&1; then
    echo "error: cmake is required to build MaterialX." >&2
    echo "       run: brew install cmake" >&2
    exit 1
  fi
  echo "building MaterialX (static Core + Format)…"
  cmake -S "$MX_SOURCE" -B "$MX_BUILD" \
    -DCMAKE_BUILD_TYPE=Release \
    -DMATERIALX_BUILD_SHARED_LIBS=OFF \
    -DMATERIALX_BUILD_TESTS=OFF \
    -DMATERIALX_BUILD_DOCS=OFF \
    -DMATERIALX_BUILD_PYTHON=OFF \
    -DMATERIALX_BUILD_VIEWER=OFF \
    -DMATERIALX_BUILD_GRAPH_EDITOR=OFF \
    -DMATERIALX_BUILD_RENDER=OFF \
    -DMATERIALX_BUILD_GEN_GLSL=OFF \
    -DMATERIALX_BUILD_GEN_OSL=OFF \
    -DMATERIALX_BUILD_GEN_MDL=OFF \
    -DMATERIALX_BUILD_GEN_MSL=OFF \
    -DMATERIALX_BUILD_GEN_SLANG=OFF \
    -DMATERIALX_BUILD_OSOS=OFF \
    -DMATERIALX_BUILD_DATA_LIBRARY=OFF \
    -DMATERIALX_BUILD_OCIO=OFF \
    -DMATERIALX_BUILD_OIIO=OFF >/dev/null
  cmake --build "$MX_BUILD" --target MaterialXCore MaterialXFormat \
    -j"$(sysctl -n hw.ncpu)" >/dev/null
fi
CXXFLAGS="$CXXFLAGS $MX_INCLUDES"

# ── Metal toolchain and kernels ──────────────────────────────────────────────
if ! xcrun -sdk macosx metal --version >/dev/null 2>&1; then
  echo "error: Metal toolchain missing." >&2
  echo "       run: xcodebuild -downloadComponent MetalToolchain" >&2
  exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
  echo "error: python3 is required to generate the shader manifest." >&2
  exit 1
fi
# One library, several entry points (tetopath compiles kernels at build time
# so shader errors fail the build).
xcrun -sdk macosx metal -c src/gpu/kernels.metal -o build/obj/tetopath_kernels.air
xcrun -sdk macosx metallib \
  build/obj/tetopath_kernels.air \
  -o "$INSTALL/share/tetopath/tetopath.metallib"
# The test binaries in this tree load `tetopath.metallib` from beside
# themselves first (device.mm's search), so keep the source build's copy in
# step with the installed one. Without this a stale metallib silently makes
# a CPU/Metal parity run test old kernels.
cp "$INSTALL/share/tetopath/tetopath.metallib" build/tetopath.metallib
python3 tools/gen_metal_manifest.py \
  --entries src/gpu/entries.json \
  --metallib "$INSTALL/share/tetopath/tetopath.metallib" \
  --contract include/tetopath/shader_contract.h \
  --out build/shader_manifest.json
python3 tools/gen_metal_manifest.py \
  --entries src/gpu/entries.json \
  --metallib "$INSTALL/share/tetopath/tetopath.metallib" \
  --contract include/tetopath/shader_contract.h \
  --out build/shader_manifest.json --check
python3 tools/check_metallib_objdump.py \
  --metallib "$INSTALL/share/tetopath/tetopath.metallib" \
  --manifest build/shader_manifest.json \
  --entries src/gpu/entries.json
cp build/shader_manifest.json "$INSTALL/share/tetopath/shader_manifest.json"

# Licence texts for what the dylib links statically, so a shipped bundle can
# carry them (docs/DEPENDENCIES.md, tetopath entry): OpenSubdiv from its
# prefix, MaterialX from the fetched source. A native-subdiv build links no
# OpenSubdiv and stages none.
mkdir -p "$INSTALL/share/tetopath/licenses/opensubdiv" \
         "$INSTALL/share/tetopath/licenses/materialx"
if [ -n "${OSD_PREFIX:-}" ] && [ -f "$OSD_PREFIX/LICENSE.txt" ]; then
  cp "$OSD_PREFIX/LICENSE.txt" "$INSTALL/share/tetopath/licenses/opensubdiv/"
  [ -f "$OSD_PREFIX/NOTICE.txt" ] &&
    cp "$OSD_PREFIX/NOTICE.txt" "$INSTALL/share/tetopath/licenses/opensubdiv/"
fi
[ -f "$MX_SOURCE/LICENSE" ] &&
  cp "$MX_SOURCE/LICENSE" "$INSTALL/share/tetopath/licenses/materialx/"

# ObjC++ seam compiled separately with ARC; the C++ core stays portable.
xcrun clang++ $CXXFLAGS -fobjc-arc -Iinclude -c src/gpu/device.mm \
  -o build/obj/device.o

# ── the dylib: tetopath core + supervisor + Operandi's ot_* bridge ──────────
BRIDGE="$ROOT/crates/operandi-tetopath/native/ot_ffi.cpp"
# $OSD_LIBS, $MX_LIBS and $OIDN_LIBS are link-only: never in CXXFLAGS.
xcrun clang++ $CXXFLAGS -Iinclude -Isrc \
  $CORE $SUPERVISOR "$BRIDGE" build/obj/device.o \
  -dynamiclib -install_name @rpath/liboperandi_tetopath.dylib \
  $METAL_FRAMEWORKS $OSD_LIBS $MX_LIBS $OIDN_LIBS \
  -o "$INSTALL/lib/liboperandi_tetopath.dylib"

# ── the CLI (P4 golden parity; opt-in) ─────────────────────────────────────
# The CLI links the same core and supervisor the dylib does. It compiles them
# again, which is why this is not part of the default build.
if [ "${TETOPATH_CLI:-0}" = "1" ]; then
  mkdir -p "$INSTALL/bin"
  # The CLI lives in install/bin, one level beside install/lib/oidn/lib.
  CLI_OIDN_LIBS=""
  if [ -n "$OIDN_LIBS" ]; then
    CLI_OIDN_LIBS="$OIDN_LIBS -Wl,-rpath,@loader_path/../lib/oidn/lib"
  fi
  xcrun clang++ $CXXFLAGS -Iinclude -Isrc \
    $CORE $SUPERVISOR src/cli/main.cpp build/obj/device.o \
    $METAL_FRAMEWORKS $OSD_LIBS $MX_LIBS $CLI_OIDN_LIBS \
    -o "$INSTALL/bin/tetopath"
fi

echo "installed:"
echo "  $INSTALL/lib/liboperandi_tetopath.dylib"
echo "  $INSTALL/share/tetopath/tetopath.metallib"
echo "  $INSTALL/share/tetopath/shader_manifest.json"
if [ "${TETOPATH_CLI:-0}" = "1" ]; then
  echo "  $INSTALL/bin/tetopath"
fi
