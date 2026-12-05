# Xcode project wrapper

A thin XcodeGen project that builds and stages Operandi's real `.app` so it
can be built, signed and debugged from Xcode. It does not replace the cargo
build path — it calls it.

## Files

| File | Purpose |
|---|---|
| `xcode/project.yml` | XcodeGen spec: one macOS application target `Operandi`, no sources, a post-build Run Script phase. |
| `xcode/Info.plist` | Minimal plist for Xcode's own (pre-script) product stage. The real bundle brings its own plist. |
| `xcode/build-app.sh` | Build-phase helper: runs `scripts/rebuild-app.sh`, stages the bundle as Xcode's product, copies it to `/Users/a/devel/Operandi.app`. |
| `xcode/Operandi.xcodeproj` | Generated project (regenerate with `xcodegen generate`, see below). |

## Regenerate the project

From the `xcode/` directory:

```sh
cd xcode
xcodegen generate
```

Do **not** pass `--project`: xcodegen 2.49.0 has a bug in that flag (it fails
with `The file "XcodeGen" doesn't exist` when the output path differs from
the spec's default). Running `xcodegen generate` from the spec's directory
works with both the Homebrew and official release binaries.

## Build

Open `xcode/Operandi.xcodeproj`, select the `Operandi` scheme, and press
Cmd+B / Cmd+R. From the command line:

```sh
cd xcode
xcodebuild -project Operandi.xcodeproj -scheme Operandi \
    -configuration Debug build
```

What happens:

1. Xcode creates an empty `Operandi.app` with `Info.plist`.
2. The post-build script runs `scripts/rebuild-app.sh` from the repo root —
   the same cargo + `bundle-dev.sh` path as a normal QA build (qa profile,
   painting on, USD/Cycles off by default).
3. The finished `.app` (from `~/Developer/Operandi-Builds/`) is copied over
   Xcode's product with `ditto`.
4. Xcode signs and validates the staged product with the target's signing
   settings (currently ad hoc, `CODE_SIGN_IDENTITY: "-"`).
5. A stable copy is placed at `/Users/a/devel/Operandi.app`.

The scheme's Run action launches the staged product. Its executable is
`operandi-app`, set via `EXECUTABLE_NAME`.

## Settings and overrides

Build settings passed to `xcodebuild` (or set in Xcode's scheme) become
environment variables for the Run Script phase:

- `OPERANDI_OFFLINE=1` — forbid Cargo network access. Use *after* a full
  `cargo fetch --locked` has succeeded; otherwise builds fail fast on the
  first uncached crate.
- `OPERANDI_DEV_NAME`, `OPERANDI_CYCLES`, `OPERANDI_PAINTING`,
  `OPERANDI_DEV_PROFILE`, `OPERANDI_DEV_DATA` — forwarded to `bundle-dev.sh`.
- `OPERANDI_XCODE_SKIP_BUILD=1` — stub build (no cargo), used to validate the
  Xcode project itself.

To sign with a real identity, change `CODE_SIGN_STYLE` / add a Team in the
target settings; Xcode signs the staged bundle with that identity instead of
ad hoc. Entitlements are not currently required.

## Debugging graphics with the wrapper

Yes — the wrapper is useful for GPU debugging, because wgpu draws through
**Metal** on macOS and Xcode can capture that work.

- **GPU Frame Debugger:** the scheme sets `enableGPUFrameCaptureMode: metal`
  and `enableGPUValidationMode: true`. Launch with Cmd+R (not from Finder),
  interact until the frame to inspect is on screen, then use Xcode's GPU Frame
  Debugger button / Product ▸ Debug GPU Frame. You get render passes, pipeline
  states, textures, buffers and the generated MSL.
- **Metal API validation** reports misuse through the scheme's Diagnostics
  settings; leave `enableGPUValidationMode: true` on while working on GPU code.
- **Instruments ▸ Metal System Trace** can attach to the running app for a
  CPU/GPU timeline (encoder cost, waits, utilisation).
- **CPU/LLDB debugging:** the scheme's LaunchAction uses LLDB and the staged
  `Operandi.app` is its runnable, so breakpoints in native/C++ code work.

Limits to be honest about:

- WGSL is compiled to MSL at runtime by wgpu/naga. Xcode shows the generated
  MSL, not the original WGSL, so you cannot step through WGSL source lines.
- Source-level Rust debugging needs symbols. The `qa` profile inherits
  release's `strip=debuginfo`; set `OPERANDI_XCODE_DEBUG_SYMBOLS=1` in the
  build (adds `CARGO_PROFILE_QA_DEBUG=true` and `CARGO_PROFILE_QA_STRIP=none`)
  or use `OPERANDI_DEV_PROFILE=debug` for a full debug build. Both rebuild with
  different settings and are slower.
- Capture works only when the app is launched from Xcode, and is clearest on
  a small scene — wgpu encodes many passes, so a large frame is noisy.
- On macOS the default wgpu backend is already Metal (`gpu_backend.rs`);
  `WGPU_BACKEND` can force it. Cycles' Metal path (when built with
  `OPERANDI_CYCLES=1`) is in a dylib and is capturable too.

## Verification done (2026-12-02)

- `xcodegen generate` from `xcode/` → project created.
- `xcodebuild -list` → target `Operandi`, schemes `Operandi`.
- Stub build with `OPERANDI_XCODE_SKIP_BUILD=1` → **BUILD SUCCEEDED**, product
  at `DerivedData/Build/Products/Debug/Operandi.app`.
- Real build with `OPERANDI_OFFLINE=1` → **BUILD SUCCEEDED** after
  `cargo fetch --locked` (971 cached crates). Artifacts:
  - `~/Developer/Operandi-Builds/Operandi Xcode unknown+.app` (QA build)
  - `/Users/a/devel/Operandi.app` (stable copy)
  - `DerivedData/Build/Products/Debug/Operandi.app` (Xcode product, ad-hoc
    signed by Xcode)
  - `operandi-app` is arm64; `codesign --verify --deep --strict` passes.

## Caveats

- The generated `Operandi.xcodeproj` is checked in but derived from
  `project.yml`; edit the spec, not the pbxproj.
- The wrapper depends on the paths `scripts/rebuild-app.sh` and
  `~/Developer/Operandi-Builds/` from `bundle-dev.sh`.
- This checkout's `.git` has no commits. `git rev-parse --abbrev-ref HEAD`
  then prints `HEAD` and fails, so `bundle-dev.sh`'s branch fallback contains
  a newline and produces an invalid bundle name. `build-app.sh` sets
  `OPERANDI_DEV_NAME=Operandi Xcode` by default to avoid that; override it if
  you want a different name. `rebuild-app.sh` also emits only the final bundle
  path on stdout (build chatter goes to stderr) so the path can be captured.
- It is a build/sign/debug wrapper only. There is no Xcode-native source
  compilation of the Rust code, and no Indexing/SourceKit support for Rust.
