#!/bin/sh
# run_gates.sh — the default headless gate list.
#
# This is the single source of truth for `./build.sh --test`. It assumes the
# build is current; it never compiles. `tests/merge_gate.sh` adds the GPU
# parity gate and the provenance scan on top.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

if [ ! -x build/tetopath ]; then
  echo "error: build/tetopath is missing; run ./build.sh first" >&2
  exit 1
fi

run() {
  echo "== $*"
  if ! "$@"; then
    echo "FAIL: $*" >&2
    exit 1
  fi
}

run python3 tools/check_core_sources.py
run python3 tools/check_procedural_noise_contract.py
run python3 tests/import_tetosim_volume_test.py
run python3 tests/shader_tree_smoke.py
run ./tests/cli_smoke.sh
run ./tests/golden_smoke.sh
run ./build/bvh_audit
run ./build/nrc_smoke
run ./build/film_layout_smoke
run ./build/denoise_film_smoke
run ./build/layer_smoke
run ./build/outstage_smoke
run ./build/denoise_metalfx_smoke
run ./build/film_scale_smoke
run ./build/camera_smoke
run ./build/device_config_smoke
run ./build/volume_smoke
run ./build/aov_smoke
run ./build/atrous_smoke
run ./build/denoise_smoke
run ./build/denoise_caustic_smoke
run ./build/denoise_toggle_smoke
run ./build/denoise_metalfx_toggle_smoke
run ./build/denoise_pacing_smoke
run ./build/post_linear_film_smoke
run ./build/shader_contract_smoke
run ./build/mandelbulb_smoke
run ./tests/osl_corpus.sh
run ./tests/osl_compat.sh
run ./build/osl_frontend_smoke
run ./build/osl_frontend_fuzz
run ./build/osl_frontend_bench --check
run ./build/osl_source_graph_smoke
run ./build/osl_graph_smoke
run ./tests/osl_frontend_guard.sh
run ./build/osl_ir_smoke --corpus build/osl_corpus
run ./build/osl_surface_smoke
run ./build/osl_shader_plan_smoke
run ./build/osl_noise_smoke
run ./build/osl_texture_smoke
run ./build/osl_stdlib_smoke
run ./build/osl_conformance_smoke
run ./build/texture_smoke
run ./build/osl_differential_smoke
run ./build/osl_closure_smoke
run ./tests/osl_bench.sh
run ./build/frame_clock_smoke
run ./build/region_smoke
run ./build/live_protocol_smoke
run ./build/node_catalog_smoke
run ./build/shader_report_smoke
run ./build/library_smoke
run ./build/materialx_smoke
run ./build/shader_program_smoke
run ./build/shader_msl_smoke
run ./build/shader_wave_smoke
run ./build/shader_gpu_smoke
run ./build/material_override_smoke
run ./build/environment_stack_smoke
run ./build/viewport_smoke
run ./build/gl_viewport_smoke
run ./build/modeling_smoke
run ./build/model_tools_smoke
run ./build/multires_smoke
run ./build/meshio_smoke
run ./build/gltf_pbr_smoke
run ./build/selection_smoke
run ./build/shader_load_smoke
run ./build/shader_load_smoke --expect-error manifest
run ./build/shader_load_smoke --expect-error metallib
run ./build/shader_load_smoke --expect-cap
run ./build/shader_load_smoke --archive

echo "== display_hook_smoke"
TETOPATH_METALLIB="$ROOT/build/tetopath.metallib" \
TETOPATH_SHADER_MANIFEST="$ROOT/build/shader_manifest.json" \
  ./build/display_hook_smoke

echo "GATES PASS"
