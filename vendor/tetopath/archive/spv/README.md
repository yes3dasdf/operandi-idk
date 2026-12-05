# Archived SPIR-V shader family

**Status:** archived 2026-10-28. Not built, not linked, not loaded.
**Superseded by:** native MSL in `src/gpu/kernels.metal` (`resolve_film`) and
`tools/gen_metal_manifest.py` (manifest).
**History:** `docs/design/21-kernel-shader-load.md` described the transitional
GLSL → SPIR-V → MSL seam. The project is now Metal-native; this directory is
kept only as provenance and as a restore point.

## What is here

| Path | Was |
|---|---|
| `film.comp` | GLSL 450 source for the `resolve_film` compute kernel |
| `entries.json` | Declarative shader contract consumed by the generator |
| `gen_shader_manifest.py` | The SPIR-V reflection-driven manifest generator |
| `generated/film.spv` | `glslangValidator -V --target-env vulkan1.2` output |
| `generated/film.reflect.json` | `spirv-cross --reflect` output |
| `generated/film.msl` | `spirv-cross --msl` output |

The generated files were produced from the sources above by the pre-archive
`build.sh`; they are reproductions, not hand edits.

## Why it was archived

The renderer targets Metal only. Keeping a Vulkan/SPIR-V hop added three build
dependencies (`glslangValidator`, `spirv-val`, `spirv-cross`), a reflection
step, a cross-compiled source file, and a second authoring language for a
kernel that is 25 lines of MSL. The transport kernel was already native MSL,
so the seam served one small kernel.

The replacement keeps the same observable contract:

- the same entry names (`render_sample`, `resolve_film`);
- the same manifest JSON shape and `--check` gate;
- the same host binding indices (Frame 0, Counts 1, Film 2, Samples 3);
- the same 16×16 workgroup and the same 32-byte film frame.

Contract schema/version moved to 2 because the film entry no longer declares a
SPIR-V `reflection` block and its frame struct is `FilmFrame` rather than
`_FrameBlock`.

## How to restore

1. Copy `film.comp`, `entries.json`, and `gen_shader_manifest.py` back under
   `src/gpu/spv/` and `tools/`.
2. Restore the SPIR-V stage in `build.sh`:

   ```sh
   for tool in glslangValidator spirv-val spirv-cross; do
     command -v "$tool" >/dev/null || exit 1
   done
   glslangValidator -V --target-env vulkan1.2 -o build/spv/film.spv src/gpu/spv/film.comp
   spirv-val build/spv/film.spv
   spirv-cross build/spv/film.spv --reflect > build/spv/film.reflect.json
   spirv-cross build/spv/film.spv --msl --msl-version 20100 \
     --rename-entry-point main resolve_film comp > build/spv/film.msl
   xcrun -sdk macosx metal -x metal -c build/spv/film.msl -o build/obj/film.air
   ```

3. Add `build/obj/film.air` to the `metallib` inputs and point the manifest
   step at the restored generator and `entries.json`.
4. Remove the native `resolve_film` from `src/gpu/kernels.metal` (or rename it
   to avoid a duplicate symbol in the metallib).
5. Restore contract version 1 and the `_FrameBlock`/descriptor-set fields in
   `include/tetopath/shader_contract.h`, `src/gpu/device.mm`, and
   `tests/shader_contract.cpp`.

Restoring is only worth it if the project gains a real second backend
(SPIR-V/Vulkan) or a shader family large enough that reflection pays for the
toolchain. See `docs/design/21-kernel-shader-load.md` §7 for the original
trade-off analysis.
