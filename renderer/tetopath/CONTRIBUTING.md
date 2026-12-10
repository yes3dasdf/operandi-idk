# Building and contributing

Thanks for taking a look at tetopath. It is a small, single-binary renderer and
the contribution workflow is deliberately plain.

## Building

```sh
sh scripts/fetch_materialx.sh   # only needed for .mtlx import
sh build.sh
sh build.sh --test
```

The test gates need macOS with the Xcode command-line tools. OpenSubdiv can be
replaced by the in-tree Catmull-Clark evaluator with `TETOPATH_SUBDIV=native`.

## What to send

- Keep changes focused. A bug fix should not also reshuffle the docs tree.
- Match the surrounding style. The C++ is C++20, two-space indentation, and the
  build has a single front end (`build.sh`); do not add a second build system.
- Add or update a gate when you change observable behaviour. Golden-image
  resets must explain why the image legitimately changed.
- Update the design page that owns the subsystem when a decision changes, not
  just the code.

## Naming and provenance

The project keeps vendor-derived vocabulary out of its own API:

- *Spectral* — the reference renderer family (formerly branded elsewhere).
- *Host* — the DCC host side (formerly branded elsewhere).
- *Procedural* — the procedural shader family (formerly branded elsewhere).

Legacy LXO file-format identifiers such as `cmOctaneUniversalmat`,
`material.octaneRenderer` and `oc_octaneSubd` are compatibility data read from
user scenes. They appear only in the importer and its fixtures; do not reuse
them for new internal types, channels or documents.

Do not add vendor binaries, carved shaders, configs, decompiled bodies or
proprietary assets. Behaviour may be described from observation, but the
implementation must be ours.

## License

By contributing you agree that your contribution is licensed under
GPL-3.0-only, the license in [LICENSE](LICENSE). Third-party components keep
their own licenses; see [THIRD_PARTY.md](THIRD_PARTY.md).
