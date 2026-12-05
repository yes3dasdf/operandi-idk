# Rust + C++17 interop

Notes on mixing C++17 with Rust, and how Operandi already does it. Relevant to
any future renderer/viewport backend written in C++ (see
[custom-renderers-and-viewports.md](custom-renderers-and-viewports.md)).

## Short answer

Yes. Rust and C++17 interoperate through a **C ABI boundary** (FFI): C++17
compiles to a native library; Rust declares `extern "C"` functions and
`#[repr(C)]` structs matching its header, and links the library via a build
script. The C++ can use all of C++17 internally — the *interface* is C.

## How Operandi does it today

Three crates are working examples:

| Crate | Native code | Built by | Rust side |
|---|---|---|---|
| `operandi-cycles` | `cycles/operandi_cycles.cpp`, C++17 | `scripts/build-cycles.sh` → `development/cycles/install` | `src/lib.rs`, header `cycles/operandi_cycles.h` |
| `operandi-usd` | `bridge/` C++ bridge | `scripts/build-usd.sh` → `development/usd/install` | `src/` |
| `operandi-alembic` | C shim over vendored C++ Alembic | vendored library | `src/` |

### C++ side: a C-compatible interface

`operandi_cycles.h` exposes `extern "C"` functions, POD structs, opaque
handles and callbacks. The C++17 implementation lives behind that header —
classes, templates, STL and exceptions never cross it. `settings.gpu` is a
single bool (`lib.rs:2043-2046`); the C struct carries `use_gpu`, `denoise`,
`device[128]`, etc. (`operandi_cycles.h:568-574, 722-723`).

### Rust side: mirrored types and `unsafe` shim

`operandi-cycles/src/lib.rs` mirrors the header with `#[repr(C)]` structs
(lines 3888+, 3913+, 4235+) and `unsafe extern "C" fn` callbacks (4213–4256).
Calls into C++ are wrapped in small `unsafe` blocks; AGENTS.md requires a
written safety reason for each. The rest of the crate is safe Rust.

### Build and link

`crates/operandi-cycles/build.rs`:
- reads `CARGO_FEATURE_CYCLES` (feature-gated) and `OPERANDI_CYCLES_LIB_DIR`;
- emits `cargo:rustc-link-search=native=<dir>` and
  `cargo:rustc-link-lib=dylib=operandi_cycles`;
- emits `cargo:root=<dir>` so the app can find the dylib at runtime;
- sets an rpath on non-Windows.

`Cargo.toml` declares `links = "operandi_cycles"`. The C++ library is built by
a shell script, not by Cargo, so builds without the feature don't need it.

### Version the ABI

Changing the C interface (a struct, enum value or function) requires bumping
`OC_ABI_VERSION` in **both** `operandi_cycles.h` and `operandi-cycles/src/lib.rs`,
then rerunning `scripts/build-cycles.sh` (AGENTS.md). This is the main
discipline when two languages share a boundary.

## Rules of thumb

- Only C-compatible types cross: integers, floats, pointers, `#[repr(C)]`
  structs, `void*` opaque handles. No `std::string`, `std::vector`, classes,
  templates or exceptions across FFI.
- Catch exceptions inside C++; return error codes or out-params, never unwind
  into Rust.
- Make memory ownership explicit — matching `create_*` / `free_*` functions.
- Confine `unsafe` to the thin shim; document why each block is safe.
- Feature-gate the native library and build it in a separate script so other
  builds keep working.
- Record new native dependencies and their licences in `docs/DEPENDENCIES.md`;
  GPL-compatible code needs its notice and a provenance line (AGENTS.md).
- Keep thread and callback rules explicit; callbacks run on whichever thread
  the C++ calls them from (Cycles' progress/preview callbacks do this).

## Caveat for a new C++ renderer

The language mix is the easy part. The blocker is that the viewport has **no
renderer abstraction today** — wgpu is hard-coded through eframe
(`main.rs:3863-3869`). The only swap points are the `Renderer` /
`PreviewRenderer` function pointers in `render_ui.rs` / `preview_ui.rs`, which
are test seams, not a user API. Adding a C++17 viewport backend therefore means
first designing a renderer interface, then wiring a feature-gated crate behind
it. Write a spec/proposal before starting.
