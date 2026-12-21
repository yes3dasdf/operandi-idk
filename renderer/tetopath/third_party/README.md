# third_party

This directory holds fetched dependency sources; nothing here is committed.

| Dependency | Fetch |
|---|---|
| MaterialX v1.39.5 (`.mtlx` importer) | `sh scripts/fetch_materialx.sh` |
| OpenImageDenoise 2.5.1 (optional denoiser) | `sh scripts/fetch_oidn.sh` (or unpack a release under `third_party/oidn`) |

OpenSubdiv is linked from the system/Homebrew prefix and is not copied here.
See [THIRD_PARTY.md](../THIRD_PARTY.md) for licenses.
