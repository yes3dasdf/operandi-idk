# tetopath

A standalone, clean-room path-tracing renderer for macOS, written in C++20 and
Metal. tetopath owns its scene format, node graph, render settings, progressive
view, AOVs and post stack; it does not require a host application.

## Features

- Progressive Metal path tracer with a CPU parity oracle.
- Thin-lens camera, analytic and mesh/BVH intersection, smooth shading,
  transmission, dispersion, sheen and dielectric coat.
- Linked-wins material graph: constant, checker, procedural-noise and image
  textures over colour and scalar channels.
- Sun/sky lighting, mesh lights, a per-pixel adaptive sampler and accumulation.
- Render passes: beauty, normal, depth, material, albedo, noise, motion and
  world position.
- Host-side post stack: denoise, hot-pixel removal, clamp, bloom, glare, lens
  flare, chromatic aberration, vignette, depth-aware fog, exposure,
  Linear/sRGB/ACES plus host-only sRGB709/Filmic/AgX display and dither.
- OSL source front end, MaterialX import, glTF/GLB, OBJ and LXO intake.
- Portable `RenderSupervisor` shared by the app and the CLI.

## Build

Requires macOS with the Xcode command-line tools (Metal), `python3`, `cmake`,
and OpenSubdiv (`brew install opensubdiv`, or set
`TETOPATH_OPENSUBDIV_PREFIX`). `TETOPATH_SUBDIV=native` builds against the
in-tree Catmull-Clark evaluator and drops the OpenSubdiv dependency.

MaterialX is used only for the `.mtlx` importer and is fetched as a pinned
source tree, not committed:

```sh
sh scripts/fetch_materialx.sh     # v1.39.5 into third_party/MaterialX
sh build.sh
./build/tetopath
```

Run the gates with `sh build.sh --test`. Optional OIDN is picked up from
`third_party/oidn` or a fetched release (`sh scripts/fetch_oidn.sh`).

## Layout

```text
tetopath/
├── README.md          this overview
├── PROJECT.md         goals, phases and the decision log
├── build.sh           single build front end
├── include/tetopath/  public headers
├── src/               core, CLI, GPU, OSL front end and the AppKit shell
├── library/           node catalog, material library and sample scenes
├── tests/             smoke, parity and golden gates
├── tools/             importers, catalog tools and build gates
├── scripts/           dependency fetch helpers
└── docs/              architecture, design and reference notes
```

## Compatibility vocabulary

The importer accepts legacy LXO node names such as `cmOctaneUniversalmat` and
the `oc_octaneSubd` channel. Those are file-format identifiers read from user
scenes, not the project's own naming; every internal type, API and document
uses the neutral vocabulary (*Spectral* for the reference renderer family,
*Host* for the DCC host side, *Procedural* for the procedural shader family).

## License

GPL-3.0-only. See [LICENSE](LICENSE). Third-party components and their
licenses are listed in [THIRD_PARTY.md](THIRD_PARTY.md).

## Documentation

- [docs/README.md](docs/README.md) — documentation index and rules
- [docs/architecture/](docs/architecture/) — subsystem design
- [docs/design/](docs/design/) — formats, UI, kernel and tooling plans
- [PROJECT.md](PROJECT.md) — phases, decisions and the build log
