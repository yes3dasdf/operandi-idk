# Native libraries (USD, Hydra kit and tetopath renderer)

These C and C++ libraries come from the Blender project's precompiled
library pack (`scripts/fetch-library-pack.sh` downloads it) and are copied
into the app's `Contents/Frameworks/` folder, or built into one of those
libraries, when Operandi is built with USD (`scripts/build-usd.sh`) or the
Hydra renderer kit (`scripts/build-hydra-helper.sh`). The folder also holds
the published notices for tetopath's own native dependencies: OpenSubdiv,
MaterialX and the optional Intel OpenImageDenoise 2.5.1 fetched separately by
`renderer/tetopath/scripts/fetch_oidn.sh` (the pack's copy, 2.5.0, is kept
beside it). Each folder holds that project's licence text exactly as published
at the version shown. See `docs/DEPENDENCIES.md` for the full table.
