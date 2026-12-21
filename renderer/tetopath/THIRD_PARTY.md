# Third-party components

tetopath is licensed under GPL-3.0-only (see [LICENSE](LICENSE)). The
components below are either build-time dependencies, optional runtime
dependencies, or separately licensed data that ships with the renderer. Each
keeps its own license; nothing here changes the license of tetopath itself.

## Build-time dependencies (not committed)

| Component | Version | License | Notes |
|---|---|---|---|
| [MaterialX](https://github.com/AcademySoftwareFoundation/MaterialX) | v1.39.5 | Apache-2.0 | Fetched by `scripts/fetch_materialx.sh`; used by the `.mtlx` importer. |
| [OpenSubdiv](https://github.com/PixarAnimationStudios/OpenSubdiv) | 3.8 or newer | Pixar "Tomorrow Open Source Technology License 1.0" (Apache-2.0 based) | Optional; `TETOPATH_SUBDIV=native` removes the dependency. |
| [OpenImageDenoise](https://github.com/RenderKit/oidn) | 2.5.1 | Apache-2.0 | Optional post denoiser; fetched by `scripts/fetch_oidn.sh` under `third_party/oidn-2.5.1.<arch>.macos` (or place a release under `third_party/oidn`). Ships oneDNN and oneTBB notices from its `doc/`. |

## Runtime frameworks

Apple Metal, MetalKit, AppKit and Foundation are provided by macOS and are not
redistributed with this project.

## Bundled data

| Path | License | Notes |
|---|---|---|
| `library/osl/` | CC-BY-SA (per file; `SAMandelbrot` is BSD) | OSL acceptance shaders by their original authors, collected from [sambler/osl-shaders](https://github.com/sambler/osl-shaders). Each source file keeps its copyright and license header. |
| `tests/fixtures/utah_teapot.obj` | Public-domain-style test geometry | Standard Utah teapot fixture. |
| `library/scene-mesh/`, `tests/fixtures/` | Project-authored test assets | Screens and scenes used by the gates. |

If you redistribute tetopath, keep the license headers in `library/osl/` and
review the CC-BY-SA attribution requirements for those shader sources.
