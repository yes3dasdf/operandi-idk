#!/bin/sh
# tetopath build — Metal kernels are compiled at build time so shader errors
# fail the build (contract-first, doc 05 §2). OpenSubdiv is statically linked
# for Catmull-Clark and can be opted out with TETOPATH_SUBDIV=native
# (docs/design/18-subdivision-backend.md). Intel OIDN is auto-detected under
# third_party/oidn and stays optional (docs/design/37).
set -e
# Standalone repository: the renderer root is this directory. There is no
# host workspace above it (previously teto/renderer/tetopath, ROOT was ../..).
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$(dirname "$0")"
mkdir -p build/obj
CXXFLAGS="-std=c++17 -O2 -Wno-unused-result"
CORE="src/core/json.cpp src/core/scene.cpp src/core/demo.cpp src/core/denoise.cpp src/core/denoise_film.cpp src/core/atrous.cpp src/core/aov.cpp src/core/exr.cpp src/core/render.cpp src/core/nrc.cpp src/core/layer.cpp src/core/material.cpp src/core/post.cpp src/core/mesh.cpp src/core/subdiv.cpp src/core/subdiv_native.cpp src/core/gltf.cpp src/core/gltf_material.cpp src/core/obj.cpp src/core/lxo.cpp src/core/meshio.cpp src/core/image.cpp src/core/volume.cpp src/core/outstage.cpp src/core/live.cpp src/core/film_layout.cpp src/core/settings.cpp src/core/camera.cpp src/core/device_config.cpp src/core/actionbar.cpp src/core/viewport.cpp src/core/modeling.cpp src/core/multires.cpp src/core/nodegraph.cpp src/core/node_catalog.cpp src/core/library.cpp src/core/lighting.cpp src/core/materialx.cpp src/core/shader_program.cpp src/core/shader_msl_emitter.cpp src/core/selection.cpp src/core/shader_report.cpp src/core/gl_viewport.cpp src/core/model_tools.cpp src/osl/oso_reader.cpp src/osl/ir.cpp src/osl/msl_emitter.cpp src/osl/osl_print.cpp src/osl/osl_program.cpp src/osl/osl_source_graph.cpp src/osl/osl_stdlib_table.cpp src/osl/osl_conformance.cpp src/osl/frontend/source.cpp src/osl/frontend/lexer.cpp src/osl/frontend/preprocessor.cpp src/osl/frontend/parser.cpp src/osl/frontend/ast_dump.cpp src/osl/frontend/spectral_intrinsics.cpp src/osl/frontend/types.cpp src/osl/frontend/lower.cpp src/osl/frontend/frontend.cpp"
# Supervisor orchestration depends on both backends (Metal + CPU); keep it out
# of $CORE so CPU-only test binaries do not need the Metal device object.
# The OSL source front end is a linkable subset: the F7 fuzz and benchmark
# gates do not need the renderer, MaterialX, or Metal. Keeping them on this
# short line also makes the no-LLVM/no-oslc boundary explicit.
OSL_FRONTEND="src/osl/frontend/source.cpp src/osl/frontend/lexer.cpp src/osl/frontend/preprocessor.cpp src/osl/frontend/parser.cpp src/osl/frontend/ast_dump.cpp src/osl/frontend/spectral_intrinsics.cpp src/osl/frontend/types.cpp src/osl/frontend/lower.cpp src/osl/frontend/frontend.cpp src/osl/ir.cpp src/osl/oso_reader.cpp src/osl/osl_print.cpp src/core/json.cpp"
SUPERVISOR="src/core/supervisor.cpp src/core/live_server.cpp"
METAL_FRAMEWORKS="-framework Metal -framework MetalFX -framework Foundation"

# ── optional OIDN denoiser (docs/design/37) ─────────────────────────────────
# Like the root CMake build, OIDN is auto-detected: present under
# third_party/oidn (scripts/fetch_oidn.sh) means TETOPATH_HAVE_OIDN. Without it
# post.cpp keeps the bilateral fallback and nothing links a third-party dylib.
#
# Official release tarballs unpack as `third_party/oidn-<version>.<arch>.<os>`,
# so accept either the canonical `oidn` directory or the first versioned
# `oidn-*` install. TETO_OIDN_ROOT always wins and may point at either layout.
oidn_ok() {
  [ -f "$1/include/OpenImageDenoise/oidn.h" ] && \
  [ -f "$1/lib/libOpenImageDenoise.dylib" ]
}
OIDN_PREFIX="${TETO_OIDN_ROOT:-$PWD/third_party/oidn}"
if [ -z "${TETO_OIDN_ROOT:-}" ] && ! oidn_ok "$OIDN_PREFIX"; then
  # Search both the renderer's own third_party (where fetch_oidn.sh installs)
  # and the repository root (the historical layout) for a versioned install.
  for candidate in "$PWD"/third_party/oidn-* "$ROOT"/third_party/oidn-*; do
    if [ -d "$candidate" ] && oidn_ok "$candidate"; then
      OIDN_PREFIX="$candidate"
      break
    fi
  done
fi
OIDN_LIBS=""
if [ "${TETOPATH_OIDN:-auto}" != "0" ] && oidn_ok "$OIDN_PREFIX"; then
  CXXFLAGS="$CXXFLAGS -DTETOPATH_HAVE_OIDN=1 -I$OIDN_PREFIX/include"
  OIDN_LIBS="-L$OIDN_PREFIX/lib -lOpenImageDenoise -Wl,-rpath,$OIDN_PREFIX/lib"
  echo "OIDN: $OIDN_PREFIX"
else
  echo "OIDN: not found (bilateral fallback only)"
fi

# ── subdivision backend ──────────────────────────────────────────────────────
# OpenSubdiv is the runtime Catmull-Clark evaluator. The in-tree evaluator is
# kept as `catmull_clark_native` for parity tests and as the explicit opt-out;
# it is never a silent fallback.
SUBDIV="${TETOPATH_SUBDIV:-opensubdiv}"
OSD_LIBS=""
if [ "$SUBDIV" = "native" ]; then
  CXXFLAGS="$CXXFLAGS -DTETOPATH_SUBDIV_NATIVE=1"
else
  OSD_PREFIX="${TETOPATH_OPENSUBDIV_PREFIX:-}"
  if [ -z "$OSD_PREFIX" ] && command -v brew >/dev/null 2>&1; then
    OSD_PREFIX="$(brew --prefix opensubdiv 2>/dev/null || true)"
  fi
  # Standalone: a non-login shell (CI, editor task, `sh build.sh`) does not have
  # Homebrew on PATH, so fall back to the standard Apple Silicon prefix.
  if [ -z "$OSD_PREFIX" ] && [ -d /opt/homebrew/opt/opensubdiv ]; then
    OSD_PREFIX=/opt/homebrew/opt/opensubdiv
  fi
  if [ -z "$OSD_PREFIX" ] || \
     [ ! -f "$OSD_PREFIX/include/opensubdiv/far/topologyRefiner.h" ] || \
     [ ! -f "$OSD_PREFIX/lib/libosdCPU.a" ]; then
    echo "error: OpenSubdiv not found (the Catmull-Clark backend)." >&2
    echo "       run: brew install opensubdiv" >&2
    echo "       or:  TETOPATH_SUBDIV=native ./build.sh  (in-tree evaluator)" >&2
    echo "       override the prefix with TETOPATH_OPENSUBDIV_PREFIX." >&2
    exit 1
  fi
  CXXFLAGS="$CXXFLAGS -I$OSD_PREFIX/include"
  OSD_LIBS="$OSD_PREFIX/lib/libosdCPU.a"
fi

# ── MaterialX (MaterialX document import) ───────────────────────────────────
# The pinned source tree (`third_party/MaterialX`, v1.39.5) is built as static
# libraries under build/materialx. Only Core + Format are needed to read .mtlx
# documents into the material catalog; the shader generators, renderer, viewer,
# Python bindings, and data library stay off. The generated
# `MaterialXCore/Generated.h` is part of the build tree, so both source and
# build include roots are required.
MX_SOURCE="$PWD/third_party/MaterialX"
MX_BUILD="$PWD/build/materialx"
MX_INCLUDES="-I$MX_SOURCE/source -I$MX_BUILD/source"
MX_LIBS="$MX_BUILD/lib/libMaterialXFormat.a $MX_BUILD/lib/libMaterialXCore.a"
if [ ! -f "$MX_SOURCE/CMakeLists.txt" ]; then
  echo "error: MaterialX source missing (the .mtlx importer)." >&2
  echo "       run: sh scripts/fetch_materialx.sh" >&2
  exit 1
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

# The Metal toolchain ships separately from the Command Line Tools. If the
# active developer directory is the CLT, retry through a full Xcode install
# before failing; `xcode-select -p` often points at the CLT even when Xcode and
# its Metal component are installed.
if ! xcrun -sdk macosx metal --version >/dev/null 2>&1; then
  XCODE_DEVELOPER="/Applications/Xcode.app/Contents/Developer"
  if [ -d "$XCODE_DEVELOPER" ] && \
     DEVELOPER_DIR="$XCODE_DEVELOPER" \
       xcrun -sdk macosx metal --version >/dev/null 2>&1; then
    export DEVELOPER_DIR="$XCODE_DEVELOPER"
  else
    echo "error: Metal toolchain missing." >&2
    echo "       run: xcodebuild -downloadComponent MetalToolchain" >&2
    exit 1
  fi
fi

if ! command -v python3 >/dev/null 2>&1; then
  echo "error: python3 is required to generate the shader manifest." >&2
  exit 1
fi

# Metal kernels → build/tetopath.metallib (also copied into the app bundle).
# One library, several entry points; every kernel is native MSL. The former
# GLSL → SPIR-V → MSL family is archived under archive/spv/.
xcrun -sdk macosx metal -c src/gpu/kernels.metal -o build/obj/tetopath_kernels.air
xcrun -sdk macosx metallib \
  build/obj/tetopath_kernels.air \
  -o build/tetopath.metallib

# Metal-native binding manifest + compile-time contract check.
python3 tools/gen_metal_manifest.py \
  --entries src/gpu/entries.json \
  --metallib build/tetopath.metallib \
  --contract include/tetopath/shader_contract.h \
  --out build/shader_manifest.json
python3 tools/gen_metal_manifest.py \
  --entries src/gpu/entries.json \
  --metallib build/tetopath.metallib \
  --contract include/tetopath/shader_contract.h \
  --out build/shader_manifest.json --check

# C1 gate (docs/TODO.md): verify the shipped artifact with Apple's own
# `metal-objdump`, same tool that validated the 2026.11 carve. Fails the build
# on searchable drift; declared-but-absent entries must be in the checker's
# KNOWN_ABSENT allowlist with the doc that owns the refusal.
python3 tools/check_metallib_objdump.py \
  --metallib build/tetopath.metallib \
  --manifest build/shader_manifest.json \
  --entries src/gpu/entries.json

# ObjC++ seams compiled separately with ARC; the C++ core stays portable.
xcrun clang++ $CXXFLAGS -fobjc-arc -Iinclude -c src/gpu/device.mm -o build/obj/device.o
xcrun clang++ $CXXFLAGS -fobjc-arc -Iinclude -c src/app/shell.mm -o build/obj/shell.o

# $OSD_LIBS and $MX_LIBS are link-only: never put them in CXXFLAGS, because
# the ObjC++ object compiles above use -c.
link() { clang++ $CXXFLAGS -Iinclude -Isrc "$@" $OSD_LIBS $MX_LIBS $OIDN_LIBS; }

# Core + CLI (Metal default, CPU fallback).
link $CORE $SUPERVISOR src/cli/main.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/tetopath

# Tests: round-trip, CPU render/material/post/AOV/adaptive/live/supervisor/
# settings/nodegraph/node-catalog/outstage/meshio gates, and GPU parity.
link $CORE tests/render_smoke.cpp -o build/render_smoke
link src/core/json.cpp src/core/scene.cpp src/core/demo.cpp tests/roundtrip_smoke.cpp -o build/roundtrip_smoke
link $CORE tests/material_smoke.cpp -o build/material_smoke
link $CORE tests/layer_smoke.cpp -o build/layer_smoke
link $CORE tests/material_override_smoke.cpp -o build/material_override_smoke
link $CORE tests/post_smoke.cpp -o build/post_smoke
link $CORE tests/post_linear_film_smoke.cpp -o build/post_linear_film_smoke
link $CORE tests/atrous_smoke.cpp -o build/atrous_smoke
link $CORE tests/denoise_smoke.cpp -o build/denoise_smoke
link $CORE tests/denoise_caustic_smoke.cpp -o build/denoise_caustic_smoke
link $CORE $SUPERVISOR tests/denoise_toggle_smoke.cpp \
  build/obj/device.o $METAL_FRAMEWORKS -o build/denoise_toggle_smoke
link $CORE $SUPERVISOR tests/denoise_metalfx_toggle_smoke.cpp \
  build/obj/device.o $METAL_FRAMEWORKS -o build/denoise_metalfx_toggle_smoke
link $CORE $SUPERVISOR tests/denoise_pacing_smoke.cpp \
  build/obj/device.o $METAL_FRAMEWORKS -o build/denoise_pacing_smoke
link $CORE tests/volume_smoke.cpp -o build/volume_smoke
link $CORE tests/aov_smoke.cpp -o build/aov_smoke
link $CORE tests/adaptive_smoke.cpp -o build/adaptive_smoke
link $CORE tests/live_smoke.cpp -o build/live_smoke
link $CORE tests/settings_smoke.cpp -o build/settings_smoke
link $CORE tests/film_layout_smoke.cpp -o build/film_layout_smoke
link $CORE tests/denoise_film_smoke.cpp -o build/denoise_film_smoke
link $CORE tests/film_scale_smoke.cpp -o build/film_scale_smoke
link $CORE tests/nrc_smoke.cpp -o build/nrc_smoke
link $CORE tests/camera_smoke.cpp -o build/camera_smoke
link $CORE tests/device_config_smoke.cpp -o build/device_config_smoke
link $CORE tests/mandelbulb_smoke.cpp -o build/mandelbulb_smoke
link $CORE tests/osl_oso_smoke.cpp -o build/osl_oso_smoke
link $CORE tests/osl_frontend_smoke.cpp -o build/osl_frontend_smoke
link $OSL_FRONTEND tests/osl_frontend_fuzz.cpp -o build/osl_frontend_fuzz
link $OSL_FRONTEND src/osl/msl_emitter.cpp tests/osl_frontend_bench.cpp \
  -o build/osl_frontend_bench
link $CORE tests/osl_source_graph_smoke.cpp -o build/osl_source_graph_smoke
link $CORE tests/osl_graph_smoke.cpp -o build/osl_graph_smoke
link src/core/json.cpp src/osl/oso_reader.cpp src/osl/ir.cpp \
  src/osl/msl_emitter.cpp tests/osl_ir_smoke.cpp -o build/osl_ir_smoke
link $OSL_FRONTEND src/osl/osl_stdlib_table.cpp src/osl/msl_emitter.cpp \
  tests/osl_stdlib_smoke.cpp -o build/osl_stdlib_smoke
link $OSL_FRONTEND src/osl/osl_stdlib_table.cpp src/osl/osl_conformance.cpp \
  src/osl/msl_emitter.cpp tests/osl_conformance_smoke.cpp \
  -o build/osl_conformance_smoke
link src/core/json.cpp src/osl/oso_reader.cpp src/osl/ir.cpp \
  src/osl/msl_emitter.cpp tests/osl_compile_probe.cpp \
  -o build/osl_compile_probe
link $CORE tests/viewport_smoke.cpp -o build/viewport_smoke
link $CORE tests/gl_viewport_smoke.cpp -o build/gl_viewport_smoke
link $CORE tests/modeling_smoke.cpp -o build/modeling_smoke
link $CORE tests/model_tools_smoke.cpp -o build/model_tools_smoke
link $CORE tests/multires_smoke.cpp -o build/multires_smoke
link $CORE tests/selection_smoke.cpp -o build/selection_smoke
link $CORE tests/actionbar_smoke.cpp -o build/actionbar_smoke
link $CORE tests/nodegraph_smoke.cpp -o build/nodegraph_smoke
link $CORE tests/node_catalog_smoke.cpp -o build/node_catalog_smoke
link $CORE tests/shader_report_smoke.cpp -o build/shader_report_smoke
link $CORE tests/library_smoke.cpp -o build/library_smoke
link $CORE tests/materialx_smoke.cpp -o build/materialx_smoke
link $CORE tests/shader_program_smoke.cpp -o build/shader_program_smoke
link $CORE tests/shader_msl_smoke.cpp -o build/shader_msl_smoke
link $CORE tests/shader_wave_smoke.cpp -o build/shader_wave_smoke
link $CORE tests/shader_gpu_smoke.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/shader_gpu_smoke
link $CORE tests/osl_surface_smoke.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/osl_surface_smoke
link $CORE tests/osl_shader_plan_smoke.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/osl_shader_plan_smoke
link $CORE tests/osl_noise_smoke.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/osl_noise_smoke
link $CORE tests/osl_texture_smoke.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/osl_texture_smoke
link $CORE tests/osl_differential_smoke.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/osl_differential_smoke
link $CORE tests/osl_closure_smoke.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/osl_closure_smoke
link $CORE tests/lighting_smoke.cpp -o build/lighting_smoke
link $CORE tests/environment_stack_smoke.cpp -o build/environment_stack_smoke
link $CORE tests/outstage_smoke.cpp -o build/outstage_smoke
link $CORE tests/meshio_smoke.cpp -o build/meshio_smoke
link src/core/json.cpp src/core/gltf.cpp src/core/gltf_material.cpp \
  src/core/mesh.cpp tests/gltf_pbr_smoke.cpp -o build/gltf_pbr_smoke
link $CORE tests/bvh_audit.cpp -o build/bvh_audit
link $CORE tests/texture_smoke.cpp -o build/texture_smoke
link $CORE $SUPERVISOR tests/supervisor_smoke.cpp \
  build/obj/device.o $METAL_FRAMEWORKS -o build/supervisor_smoke
link $CORE $SUPERVISOR tests/live_protocol_smoke.cpp \
  build/obj/device.o $METAL_FRAMEWORKS -o build/live_protocol_smoke
link $CORE $SUPERVISOR tests/region_smoke.cpp \
  build/obj/device.o $METAL_FRAMEWORKS -o build/region_smoke
link $CORE $SUPERVISOR tests/frame_clock_smoke.cpp \
  build/obj/device.o $METAL_FRAMEWORKS -o build/frame_clock_smoke
link $CORE tests/gpu_parity.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/gpu_parity
link $CORE $SUPERVISOR tests/display_hook_smoke.mm build/obj/device.o \
  $METAL_FRAMEWORKS -fobjc-arc -o build/display_hook_smoke
link $CORE tests/denoise_metalfx_smoke.mm build/obj/device.o \
  $METAL_FRAMEWORKS -fobjc-arc -o build/denoise_metalfx_smoke
link $CORE tests/progressive_quality.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/progressive_quality
link $CORE tests/caustic_quality.cpp -o build/caustic_quality
link $CORE tests/shader_contract.cpp -o build/shader_contract_smoke
link $CORE tests/shader_load.cpp build/obj/device.o \
  $METAL_FRAMEWORKS -o build/shader_load_smoke

# App bundle (AppKit seam + progressive Metal view).
mkdir -p build/tetopath.app/Contents/MacOS build/tetopath.app/Contents/Resources
xcrun clang++ $CXXFLAGS -Iinclude -Isrc $CORE $SUPERVISOR build/obj/shell.o build/obj/device.o \
  -framework Cocoa -framework UniformTypeIdentifiers $METAL_FRAMEWORKS \
  -Wl,-rpath,@executable_path/../Frameworks/oidn/lib \
  -o build/tetopath.app/Contents/MacOS/tetopath $OSD_LIBS $MX_LIBS $OIDN_LIBS
if [ -n "$OIDN_LIBS" ]; then
  mkdir -p build/tetopath.app/Contents/Frameworks/oidn/lib \
           build/tetopath.app/Contents/Resources/licenses/oidn
  cp -L "$OIDN_PREFIX"/lib/*.dylib build/tetopath.app/Contents/Frameworks/oidn/lib/
  rm -f build/tetopath.app/Contents/Resources/licenses/oidn/*
  for lease in "$OIDN_PREFIX"/doc/LICENSE* \
               "$OIDN_PREFIX"/doc/third-party-programs*.txt; do
    if [ -f "$lease" ]; then
      cp "$lease" build/tetopath.app/Contents/Resources/licenses/oidn/
    fi
  done
fi
cp Info.plist build/tetopath.app/Contents/
cp build/tetopath.metallib build/tetopath.app/Contents/Resources/
cp build/shader_manifest.json build/tetopath.app/Contents/Resources/
# File → Import runs the repository's translators from the bundle; keep one
# implementation (tools/*.py) by copying instead of duplicating in ObjC++.
cp tools/import_lxo.py tools/import_orbx.py tools/import_shader_library.py \
  build/tetopath.app/Contents/Resources/
# The shader-tree backend is a package, not a single script: the source IR,
# the strict catalog reader, and the CLI verbs must ship beside the importer or
# the bundled `.lxo` path silently drops `<stem>.tree.json` (design 46 §5-7).
rm -rf build/tetopath.app/Contents/Resources/host
cp -R tools/host build/tetopath.app/Contents/Resources/
# The committed catalog is the out-of-the-box material library (doc 26 §4.2).
cp library/example2.json build/tetopath.app/Contents/Resources/
cp library/host/shader_tree_map.json build/tetopath.app/Contents/Resources/

# Headless gates live in one place so `--test` and the merge gate cannot drift.
# `--test` runs the default list; `--test-merge` adds GPU parity and the
# provenance scan (tests/merge_gate.sh). Neither compiles.
if [ "$1" = "--test" ]; then
  ./tests/run_gates.sh
fi

if [ "$1" = "--test-merge" ]; then
  ./tests/merge_gate.sh
fi

echo "build/tetopath + build/tetopath.metallib + build/tetopath.app — ok"
