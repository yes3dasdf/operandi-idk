# tests/osl/fixtures — committed `.oso` fixtures

These are **golden inputs for the OSL gates** (`tests/osl_ir_smoke`,
`tests/osl_surface_smoke`, `tests/osl_texture_smoke`,
`tests/osl_differential_smoke`, `tests/osl_closure_smoke`), not the O0 corpus.
The corpus under `tests/osl/corpus` is recompiled on every author-time run;
these fixtures are committed so the IR and emitter tests are hermetic and do not
need `oslc`.

The F2/F3a source-lowering fixtures are the exception: `frontend_math.osl`,
`frontend_vector.osl`, and `frontend_param.osl` are compiled by the in-repo
front end (`compile_osl_file` with `CompileOptions::lower_to_ir`), exercised by
`tests/osl_frontend_smoke`, and deliberately have no committed `.oso`. They
cover parameters/defaults, straight-line arithmetic, constructors, component
access, `cross()`, ternary `select`, and a small pattern-role MSL emission.
The F3a control-flow gate lowers two committed `library/osl` sources the same
way (`SAMandelbrot.osl` and `MRMandelbrot.osl`, in place, no fixture copy) plus
inline source snippets for `do`/`while`, `break`, `continue`, `if`/`else` and
`for (;;)`; none of them gains a `.oso`.
Do not send them through `tests/osl_fixtures.sh`.

The F6 plan gate adds `frontend_stage_a.osl` (a Stage A surface in source,
including an F3c array local and, since F3c structs, a `Lens` struct input
parameter with flattened dotted defaults plus a struct local with dotted field
math; the `osl_shader_plan_smoke` plan/render path
consumes it through `build_osl_program`, so no `.oso` is ever generated) and
`frontend_refusal.osl` (the file:line:column refusal fixture). The include
fixtures `build/osl_f6_inc.h` / `build/osl_f6_include.osl` are written by the
gate at run time to prove include-hash cache invalidation and are not
committed.

The F5 closure gate adds `closure_constructors.osl`, authored directly in the
front end's constructor subset (no committed `.oso`): every closure family the
Stage B packet implements, closure addition, scalar/colour weights, division,
and the empty `0` initializer. `closure_global_ci.osl` and `closure_param.osl`
keep their committed `.oso` fixtures and now also lower from source.

## mandelbulb

| Field | Value |
|---|---|
| Source | `mandelbulb.osl`, the OSL form of `docs/design/29` §6.1 |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `mandelbulb.oso` (53 ops) |
| Why | The fixed O1 image target; it exercises `for`, a short-circuit `&&` lowered as an `if`, an inlined `clamp()` (`functioncall`), vector constructors, `compref`, and arithmetic. |

`mandelbulb.oso` is post-processed for portability: comment lines and
`%filename{...}` hints are stripped, because they embed the build machine's
paths. The opcodes, symbols, jumps, `%line` hints, `%argrw` hints, and
read/write ranges are untouched. `canonical_dump()` ignores `%filename`
anyway, so this is the same program the reader hashes.

Refresh the fixture after an intentional OSL or toolchain change:

```sh
cd renderer/tetopath
TETOPATH_OSL_TOOLS=1 ./tests/osl_fixtures.sh
./build/osl_ir_smoke
```

The script recompiles every `.osl` here with the pinned compiler and rewrites
the sibling `.oso` with the same stripping rule. It refuses to run when the
pin is absent rather than silently producing a fixture from a different
compiler. It compiles from this directory with a bare file name because
`oslc`'s `%line` hints are one higher for an absolute input path; the hints are
diagnostics, but the fixtures are committed, so regeneration must not depend on
where the checkout lives.

## param_init_if

| Field | Value |
|---|---|
| Source | `param_init_if.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `param_init_if.oso` (8 ops: 1 `Vector` init + 7 `___main___`) |
| Why | The O6 global-jump regression (`tests/osl_ir_smoke`): `.oso` jump targets index the whole program, so a parameter default (`vector Vector = P`) that emits a `code Vector` section before `___main___` offsets every branch in main. |

The shader is `float a = Vector[0]; if (a > 0.5) { x = 1; a = a - Width; }
x = a;`. The `if` target is `6`, which is global op 5 in `___main___`; a parser
that numbers each section from zero would read it as local op 6 (`end`) and
absorb `x = a` into the then block. The gate asserts the then block has two
ops and the following assignment stays outside. Regenerate it with
`tests/osl_fixtures.sh`.

## surface_stage_a

| Field | Value |
|---|---|
| Source | Hand-authored; no `oslc` was available when the fixture was written |
| Artifact | `surface_stage_a.oso` (17 ops) |
| Why | The O4 Stage A gate (`tests/osl_surface_smoke`): a `surface` shader that reads the hit globals (`P`, `N`, `u`, `v`) and writes the closed `Material` slot set. |

The program declares `gain` (float), `tint` (color) and `rough` (float), and
writes six outputs: `albedo`, `roughness`, `f0`, `transmission`,
`emissionColor` and `emissionWeight`. They map one-to-one onto the Stage A slot
set in `include/tetopath/osl_surface.h`; the emitter rejects any other output
name rather than ignoring it. Because the file is hand-authored it is not
regenerated by `tests/osl_fixtures.sh`; replace it with a real `oslc` artifact
once the pin is available, keeping the same slot coverage.

## texture_stage_a

| Field | Value |
|---|---|
| Source | Hand-authored; no `oslc` was available when the fixture was written |
| Artifact | `texture_stage_a.oso` (9 code instructions) |
| Why | The O2 texture gate (`tests/osl_texture_smoke`): a `surface` shader with one 2D `texture` (clamp + sRGB + `alpha`), one `texture3d`, and one `environment` lookup, composed into the Stage A `albedo`/`f0` slots. |

The program declares three unique image bindings (`grid.exr`, `volume.exr`,
`env.hdr`), so the emitted entry takes three typed sampler parameters and the
manifest wave tail is `At3`. Because the file is hand-authored it is not
regenerated by `tests/osl_fixtures.sh`; the pixel data lives in the test, and
the fixture pins binding order, kind, wrap, colorspace and alpha reflection.
The transport binds 2D/environment images through the nested `OslTextureTable`
argument buffer. This fixture is not plan-loadable as written: `volume.exr` and
`env.hdr` do not exist. A real `texture3d` binding resolves through the
documented `.tvox` volume path (see `texture3d_surface_a`).

## texture_surface_a

| Field | Value |
|---|---|
| Source | Hand-authored; no `oslc` was available when the fixture was written |
| Artifact | `texture_surface_a.oso` + `texture_grid.ppm` |
| Why | The plan/transport texture gate (`tests/osl_shader_plan_smoke`): a 2D `texture` lookup writes `albedo`, so a Metal render proves the nested argument table and sampler are live. |

`texture_grid.ppm` is a 4×4 authored-linear checker. The OSL source names it
relative to the repository's `renderer/tetopath` working directory. This is the
loadable-plan counterpart to `texture_stage_a`: it exercises image loading at
plan time and the `osl_link_<hash>` wrapper's `OslTextureTable` pointer, not the
3D-volume reflection path.

## texture3d_surface_a

| Field | Value |
|---|---|
| Source | `texture3d_surface_a.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `texture3d_surface_a.oso` (4 ops) |
| Why | The O2 3D-volume transport gate (`tests/osl_shader_plan_smoke`): a `surface` shader samples a `.tvox` volume with `texture3d("build/osl_texture3d_volume.tvox", P * 0.5 + 0.5)` into `albedo`. |

The test writes the volume itself, so the fixture is hermetic and the gate owns
the pixel table. The plan routes the `.tvox` path through `load_volume`
(`PlanImage.depth > 1`), the transport uploads an `MTLTextureType3D`, and the
readback must differ from the unlinked control. A 2D image in a `texture3d`
slot is a named plan refusal. The source path now lowers this `.osl` directly
(F4c) and its emitted MSL compiles with Metal. Regenerate with
`tests/osl_fixtures.sh`.

## string_param_texture

| Field | Value |
|---|---|
| Source | `string_param_texture.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `string_param_texture.oso` (2 ops) + `texture_grid.ppm` |
| Why | The O6 string-parameter gate (`tests/osl_texture_smoke`, `tests/osl_shader_plan_smoke`): a scalar `string filename` input is a plan-time constant, not a constant-block lane, and `texture(filename, u, v)` records a parameter-bound image binding. |

The emitter generates MSL that names only the sampler slot (`params.filename`
does not exist), so the source is value-independent and cache-stable. The plan
resolves the authored `param.filename` channel or the `.oso` default
(`texture_grid.ppm`), loads the image, and reflects the parameter as
`type: "string"` with zero offset/bytes. A resolved empty filename and every
non-filename use are named refusals. The source path now lowers this `.osl`
directly (F4c), keeping the parameter as the binding key, and its emitted MSL
compiles with Metal. Regenerate with `tests/osl_fixtures.sh`.

## texture_info_surface_a

| Field | Value |
|---|---|
| Source | Hand-authored; no `oslc` was available when the fixture was written |
| Artifact | `texture_info_surface_a.oso` (queries `texture_grid.ppm`) |
| Why | The O2 `gettextureinfo` gates (`tests/osl_texture_smoke` and `tests/osl_shader_plan_smoke`): a `surface` shader that folds an image's `resolution` and `channels` into `albedo` without sampling it. The generated `osl_texture_smoke` cases also cover `exists`, `subimages`, `miplevels` and the `datawindow`/`displaywindow` forms. |

The fixture declares an `int[2]` resolution destination and a scalar `int`
channels destination, then writes `albedo = (width, height, channels) * 0.1`.
It proves three things: the plan-time metadata resolver reads the committed PPM,
the emitter folds the query to literals, and a metadata-only program adds no
texture bindings while still linking through the uniform transport wrapper.
The coordinates form is exercised by the generated cases in
`tests/osl_texture_smoke`; this committed fixture pins the plan/render path.
Because the file is hand-authored it is not regenerated by
`tests/osl_fixtures.sh`.

## differential_surface_a

| Field | Value |
|---|---|
| Source | Hand-authored; no `oslc` was available when the fixture was written |
| Artifact | `differential_surface_a.oso` (18 ops) |
| Why | The O3 differential gate (`tests/osl_differential_smoke`): `Dx`/`Dy`/`filterwidth` over `P`, `u`, `v` and one straight-line expression (`u * 0.5`). |

The shader writes `albedo` from `Dx(P)`, `Dy(P)` and `filterwidth(P)`, and
`roughness` from the scalar differentials plus `Dx(u * 0.5)`. The test feeds
the O3 hit block (`dPdx`, `dPdy`, `dudx`, `dudy`, `dvdx`, `dvdy`) through the
GPU probe and compares against the OSL 1.15 derivative rules. `Dz`,
noise/texture derivatives and control-flow merges are named refusals in the
same gate, not silent zeros. Because the file is hand-authored it is not
regenerated by `tests/osl_fixtures.sh`; replace it with a real `oslc` artifact
once the pin is available.

## differential_normal_a

| Field | Value |
|---|---|
| Source | Hand-authored; no `oslc` was available when the fixture was written |
| Artifact | `differential_normal_a.oso` (12 ops) |
| Why | The O3b gate (`tests/osl_differential_smoke`): `calculatenormal(P)`, `area(P)` and the geometric tangents `dPdu`/`dPdv`. |

The shader writes `albedo` from `calculatenormal(P) * 0.5 + dPdu * 0.25 +
dPdv * 0.125`, and `roughness` from `clamp(area(P) * 0.25, 0, 1)`. The GPU
probe carries `dPdu`/`dPdv` and the O4 ray-type mask in the hit pack (32
floats total) and compares
against OSL 1.15's `cross(Dx, Dy)` normal/area rule. `displace`/`bump` remain
named refusals because the Stage A surface role cannot move geometry; the
`displacement` role is M5 work. Because the file is hand-authored it is not
regenerated by `tests/osl_fixtures.sh`.

## closure_packet_a

| Field | Value |
|---|---|
| Source | Hand-authored; no `oslc` was available when the fixture was written |
| Artifact | `closure_packet_a.oso` (19 ops) |
| Why | The Stage B1/B2a closure gate (`tests/osl_closure_smoke`): one `closure color` output built from every constructor in the packet slice, combined with `+` and scaled with scalar and colour `*`; the same file drives the plan `closure` role and the visible-function-table dispatch parity. |

The program emits eight lobes: `0.25 * diffuse(N)`, `0.5 * emission() *
color(1,2,3)`, `microfacet("ggx", ...)`, `sheen_bsdf(N, albedo, roughness)`,
`transparent()`, `holdout()`, `reflection(N, eta)` and `refraction(N, eta)`.
The test pins the 400-byte `ClosurePacket` (16-byte header + 8×48-byte slots),
each slot's type/flags/weight and `a`/`b` lanes, the ninth-lobe `overflow`
counter (built in the test, not this fixture), the Stage B `osl_link_<hash>`
wrapper and the named refusals. Because the file is hand-authored it is not
regenerated by `tests/osl_fixtures.sh`; replace it with a real `oslc` artifact
once the pin is available, keeping the same constructor coverage.

## closure_global_ci

| Field | Value |
|---|---|
| Source | `closure_global_ci.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `closure_global_ci.oso` (3 ops) |
| Why | The O6 promotion gate (`tests/osl_closure_smoke`): the standard OSL surface form writes the global `Ci` instead of declaring an `output closure color` parameter. |

The shader is `Ci = 0.25 * diffuse(N)`. It proves the closure role accepts the
implicit global output (`module.outputs` is empty, `closure_count` is nonzero),
emits a mutable `OslClosurePacket Ci = OslClosurePacket{};`, stores it with
`*osl_out = Ci;`, and reports `closure_output == "Ci"`. The GPU packet check
requires one diffuse slot at weight 0.25. Regenerate it with
`tests/osl_fixtures.sh`; MaterialX `constant_color.osl` uses the same form and
now lowers through this path.

## closure_param

| Field | Value |
|---|---|
| Source | `closure_param.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `closure_param.oso` (2 ops) |
| Why | The O6 closure-parameter gate (`tests/osl_closure_smoke`): a `closure color` input parameter is one 400-byte packet in the constant block, and `Ci = Cin` needs no constructor of its own. |

The closure role binds `const OslClosurePacket Cin = params.Cin`, copies it by
value and writes it through the usual device buffer. The artifact/manifest keep
`type: "closure color"`; the plan reflects a 400-byte parameter block and packs
an empty packet because shader-group `connect` is still Tier 2. Authoring
`param.Cin` is a named refusal rather than a silent empty connection. Regenerate
with `tests/osl_fixtures.sh`.

## closure_constructors

| Field | Value |
|---|---|
| Source | `closure_constructors.osl`, authored for the in-repo front end |
| Compiler | none; `tests/osl_frontend_smoke` lowers it with `CompileOptions::lower_to_ir` |
| Artifact | none (source-only fixture) |
| Why | The F5 gate (`tests/osl_frontend_smoke`): every closure family the Stage B packet implements, closure `+`/`*`/`/`, scalar and colour weights, and the empty `0` closure. |

The shader accumulates `diffuse`, Oren-Nayar diffuse, `sheen_bsdf`,
`dielectric_bsdf` (constant-zero transmission tint, `ggx`), `reflection`,
`refraction`, `transparent`, `emission`, `holdout`, `uniform_edf`,
`background`, and both `microfacet("ggx", …)` spellings into one
`output closure color BSDF`, then divides by a scalar. Its emitted MSL
(`role = closure`) compiles with `xcrun -sdk macosx metal`. Do not send it
through `tests/osl_fixtures.sh`; there is no `.oso`.

## background_env

| Field | Value |
|---|---|
| Source | `background_env.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `background_env.oso` (5 ops) |
| Why | The O6 envmap/background gate (`tests/osl_closure_smoke`): MaterialX `envmap.osl`'s shape — an `environment()` lookup whose filename is a string parameter, multiplied into `background()`. |

The Stage B packet has no separate background type, and a background shader's
visible radiance is emission, so `background()` maps to the emission closure
slot. The closure role writes `Ci`, the plan resolves the authored filename to
a texture binding, and the string parameter stays out of the constant block.
`tests/osl_closure_smoke` compiles the emitted MSL and checks the plan
reflection; the MaterialX `envmap.osl` corpus case lowers through the same
path. Regenerate with `tests/osl_fixtures.sh`.

## raytype_background

| Field | Value |
|---|---|
| Source | `raytype_background.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `raytype_background.oso` (8 ops) |
| Why | The O4 ray-type promotion gate (`tests/osl_closure_smoke`): MaterialX `raytype_background.osl`'s shape — `Cin` on camera rays, an `environment()` lookup on every secondary ray. |

`raytype(name)` lowers to the same bit test OSL emits against the hit payload's
`raytype` mask. The transport sets the camera bit on primary rays; secondary
rays carry an empty mask, so `!raytype("camera")` is true there. Every other ray
type name (`shadow`, `reflection`, …) is a named emitter refusal until the
transport carries those bits. The source path now folds `raytype("camera")` to
the same op (front-end F4c); this fixture itself still needs `environment()` and
closures, so it is exercised through its committed `.oso`. The closure program
writes `Ci`, and the string filename resolves through the same plan-time
environment binding as `background_env`. Regenerate with
`tests/osl_fixtures.sh`.

## struct_param

| Field | Value |
|---|---|
| Source | `struct_param.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `struct_param.oso` (2 ops) |
| Why | The O6 dotted-struct promotion gate (`tests/osl_ir_smoke`, `tests/osl_shader_plan_smoke`): a `color4` struct parameter arrives as a container (`param struct color4 Cin`) plus real field parameters (`param color Cin.rgb`, `param float Cin.a`). |

The emitter skips the aggregate, packs `Cin.rgb`/`Cin.a`/`Gain` in declaration
order, and binds them through mangled MSL members (`Cin_rgb`, `Cin_a`). The
plan gate authors `param.Cin.rgb`, `param.Cin.a` and `param.Gain` and checks
the packed block. A program that uses `Cin` as a whole value is a named
refusal: the aggregate would need a generated MSL struct type, which is outside
the dotted-field slice. Regenerate with `tests/osl_fixtures.sh`.

## closure_transport_*

| Field | Value |
|---|---|
| Source | Hand-authored; no `oslc` was available when the fixtures were written |
| Artifacts | `closure_transport_emission.oso`, `closure_transport_holdout.oso`, `closure_transport_diffuse.oso`, `closure_transport_microfacet.oso`, `closure_transport_reflection.oso`, `closure_transport_refraction.oso`, `closure_transport_dielectric.oso`, `closure_transport_sheen.oso`, `closure_transport_sheen_diffuse.oso`, `closure_transport_diffuse_microfacet.oso`, `closure_transport_coat.oso`, `closure_transport_count_branch.oso` |
| Why | The Stage B2b2a/B2b2b/B2b2c/B2b3/B2b4/B2b5/B2b6/B2b15/B2b17 transport gates (`tests/osl_closure_smoke`): each file emits one lobe set the integrator integrates. |

`closure_transport_emission` adds `emission() * color(0.2,0.4,0.8)` and
`transparent() * 0.5`; the render must show emission plus the transmitted sky.
`closure_transport_holdout` emits `holdout()`, which contributes black.
`closure_transport_diffuse` emits `diffuse(N) * color(0.5,0.6,0.7)`; the gate
requires its render to match a fixed Lambert material with the same albedo
bit-for-bit, proving sampling/PDF/NEE/MIS parity. `closure_transport_microfacet`
emits an isotropic `microfacet("ggx", N, 0.25, 1.5, 0)` reflection; the gate
requires its render to match a fixed Metal material whose albedo is
`schlick_f0(1.5)` and whose roughness is `sqrt(0.25)` bit-for-bit.
`closure_transport_reflection` emits `reflection(N, 1.5)`, a delta mirror; the
gate requires every pixel to equal the reflected sky times `schlick_f0(1.5)`,
a second additive mirror must double that value, and `reflection(N)` (eta 0,
OSL's ignore-fresnel mirror) must equal the sky unchanged.
`closure_transport_refraction` emits `refraction(N, 1.5)`, a standalone delta
transmission; the gate requires every pixel to equal the ground environment
times `1 - F`. `closure_transport_dielectric` emits
`reflection(N, 1.5) + refraction(N, 1.5)`, the two halves of one interface; the
gate requires the frame mean to equal `F*sky + (1-F)*ground`.
`closure_transport_sheen` emits `sheen_bsdf(N, (0.9,0.6,0.3), 0.8)`, and
`closure_transport_sheen_diffuse` adds a `diffuse(N) * (0.5,0.6,0.7)` base; the
gate requires both to match fixed materials with the same sheen layer
bit-for-bit. `closure_transport_diffuse_microfacet` emits
`diffuse(N) * (0.5,0.6,0.7) + microfacet("ggx", N, 0.25, 1.5, 0)`, the B2b6
two-lobe mixture; the gate checks that a zero-weight half falls back to the
fixed single-lobe path bit-for-bit, that sun-only NEE equals the summed
analytic BRDF, and that a constant-sky mean equals the summed-BRDF quadrature
(NEE + BSDF MIS). `closure_transport_coat` emits
`dielectric_bsdf(N, U, color(1), color(0), 0.5, 0.5, 1.5, "ggx")`, OSL's
reflection-only dielectric GGX lobe (the coat); the gate checks its sun NEE
against the analytic coat BRDF, requires an isotropic scalar-F0 packet to
match a fixed Metal material with `albedo = schlick_f0(1.5)` and roughness 0.5
bit-for-bit, checks a diffuse+coat mixture's NEE and sky quadrature, and
compares two orthogonal tangents to prove the anisotropic coat reaches the
B2b13 lobe. `closure_transport_count_branch` branches on `P.x` to emit
`diffuse(N) * (0.5,0.6,0.7)` alone on one half of the plane and that diffuse
plus `microfacet("ggx", N, 0.25, 1.5, 0)` on the other, so one SIMD group
carries two different per-lane packet counts; the gate requires each half to
be bit-identical to the matching uniform-count control and the packet probe to
report count 1 vs 2 per lane. Anisotropic, zero-alpha (without the delta flag) and
transmissive microfacet packets, a delta+diffuse, refraction+diffuse,
diffuse+microfacet+sheen, multi-microfacet or two-roughness sheen mixture,
delta lobes with inconsistent iors, and a `dielectric_bsdf` with a non-ggx
distribution, a nonzero transmission tint or a short signature are named
refusals. Because these files are
hand-authored they are not regenerated by `tests/osl_fixtures.sh`; replace them
with real `oslc` artifacts once the pin is available, keeping the same lobe
coverage.

## early_return_array

| Field | Value |
|---|---|
| Source | `early_return_array.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `early_return_array.oso` |
| Why | `aassign` array stores plus an early return from an inlined user function, in the Stage A role. |

`oslc` lowers a runtime-valued local array initializer to one `aassign` per
element and writes an inlined function's result local before `return`.
`tests/osl_ir_smoke` checks the `.oso` op inventory, the inlined `kReturn`
statements, the emitted array store and exit flag, and Metal compilation.
`tests/osl/fixtures/pattern_flow.{osl,oso}` adds GPU parity for the same
lowering in the pattern role. Regenerate with `tests/osl_fixtures.sh`.

## pattern_probe

| Field | Value |
|---|---|
| Source | `pattern_probe.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `pattern_probe.oso` (26 ops) |
| Why | The pattern-role gate (`tests/osl_surface_smoke`): arbitrary authored outputs rather than the closed Stage A Material slot set or a Stage B closure packet. |

The shader writes four output shapes the role reflects: `float Fac`, `color
Color`, `vector Transformed` and `int Count`. The emitter emits a per-program
result struct, records `pattern_outputs[]` (name, mangled field, OSL/MSL type,
component count, int flag) in the manifest, and keeps the shared `OslHit` hit
payload. The GPU probe packs one float lane per output component and compares
all four against the fixture arithmetic. `int(...)` lowers through the explicit
`assign` int/float cast. Arrays, matrices, strings, closures and structs are
named pattern-output refusals. A `surface` module with texture bindings also
lowers in the pattern role, proving the role shares the Stage A texture gate;
it now emits the uniform `osl_link_<hash>` wrapper too, while the textured
dispatch probe remains a named refusal until the transport texture-table
argument buffer is threaded.
Regenerate with `tests/osl_fixtures.sh`.

## pattern_flow

| Field | Value |
|---|---|
| Source | `pattern_flow.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `pattern_flow.oso` |
| Why | Pattern-role control flow used by the opt-in `MAChainmail` shader: inlined early returns and array element stores. |

`oslc` inlines user functions into `___main___` but keeps their `return` ops, and
array stores lower to `aassign`. The emitter turns an inlined return into a
named flag plus `break` out of the `do { … } while (0)` block (a loop inside the
inline body propagates the flag after its own iteration) and `aassign` into an
MSL array store. The gate checks the emitted flag/MSL shape, compiles the
artifact, and compares `classify()` and `pick(w, index)` against the fixture
arithmetic across both return thresholds and every array index.
Regenerate with `tests/osl_fixtures.sh`.

## attribute_probe

| Field | Value |
|---|---|
| Source | `attribute_probe.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `attribute_probe.oso` (49 ops) |
| Why | The O2 attribute gate (`tests/osl_surface_smoke`): `getattribute` for `osl:version` and the `s`/`t` userdata, a type-mismatched lookup, an absent renderer name, plus `isconnected` and `isconstant`. |

The pinned compiler keeps `getattribute`, `isconnected` and `isconstant` as
runtime ops at both `-O0` and `-O1`, so the committed artifact exercises the
emitter's answers rather than compiler folding. The shader writes
`albedo = (s, t, 0.5 * (ok_s + ok_t))`, folds every predicate into `roughness`
and the three lookup results into `f0`, which lets the GPU probe compute the
Stage A slots from the hit sample. The test also pins the type-exact miss
protocol (the mismatched destination stays at `0.25`) and the named refusals
for a dynamic name, the object/array-index form, and the `camera:`/`shader:`
namespaces. Regenerate with `tests/osl_fixtures.sh`.

## transform_probe

| Field | Value |
|---|---|
| Source | `transform_probe.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `transform_probe.oso` (27 ops) |
| Why | The O2 projection gate (`tests/osl_surface_smoke`): the matrix form of `transform`/`transformv`/`transformn`, the float diagonal `matrix(f)` constructor, and the homogeneous divide. |

The fixture builds a row-major matrix whose linear part is a shear and whose
last row carries the translation. `transform(M, P)` lowers to `transform`,
`transform(M, I)` to `transformv` and `transform(M, N)` to `transformn`; the
normal case therefore exercises the inverse transpose rather than reusing the
matrix. `matrix(2.0)` lowers to `assign` and becomes a diagonal `float4x4`,
so `transform(S, P)` also pins OSL's homogeneous divide (the scale cancels).
The shader writes the transformed point to `albedo`, folds the direction
length and normal `y` into `roughness`, and the scaled point into `f0`, which
lets the GPU probe compute the Stage A slots from the hit sample. The test
also pins the unsupported-space and dynamic-space refusals. Regenerate with
`tests/osl_fixtures.sh`.

## space_transform_probe

| Field | Value |
|---|---|
| Source | `space_transform_probe.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `space_transform_probe.oso` (50 ops) |
| Why | The O2 named-space projection gate (`tests/osl_surface_smoke`): object↔world and world↔camera transforms through the hit payload's affine rows. |

tetopath's `P`/`N`/`I` globals are object space, so OSL's `common` synonym
maps to `object` and `transform("world", P)` is object→world. The shader
covers the one-space form, the two-space `world→object` and `world→camera`
forms, the camera→world inverse, and the vector/normal rules. It also chains
object→camera and camera→object for both points and normals: the emitter
composes those two affine edges into one from→to matrix, because the inverse
transpose of a product is not the product of the per-edge inverse transposes.
The probe feeds non-diagonal `world_to_object` rows and a reflected camera
view, then checks that `world→object` recovers `P`, `camera→object` recovers
`P`, and the camera→object normal round trip recovers `N`. Regenerate with
`tests/osl_fixtures.sh`.

## spline_probe

| Field | Value |
|---|---|
| Source | `spline_probe.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `spline_probe.oso` (49 ops) |
| Why | The O2 spline gate (`tests/osl_surface_smoke`): `spline()` over all six reference bases with float and colour knots, plus both `splineinverse()` paths. |

The shader derives `x` and `s` from `u`/`v`, builds a five-knot float window
and a five-knot colour window, then evaluates the linear, catmullrom, bezier,
bspline, hermite and constant bases. A separate monotonic knot window drives
`splineinverse("linear")` through the regula-falsi/bisection branch and
`splineinverse("catmullrom")` through the clamped edge path. The Stage A outputs
combine the results so the GPU parity check covers each basis independently.
The test also pins the dynamic-basis, dynamic-count and mismatched-knot
refusals. Regenerate with `tests/osl_fixtures.sh`.

## printf_probe

| Field | Value |
|---|---|
| Source | `printf_probe.osl`, compiled by the pinned `oslc` |
| Compiler | `oslc 1.15.3.0` (the pin in `tools/osl_toolchain.sh`) |
| Artifact | `printf_probe.oso` |
| Why | The O2 `printf` debug-ring gate (`tests/osl_ir_smoke`, `tests/osl_surface_smoke`): emitter site metadata, named refusals, Metal compile and GPU ring readback/formatting. |

Three calls cover the supported argument shapes: a scalar `float` plus a
constant `int`, a `color` that expands to one conversion per component with a
compile-time string, and a format with `%%` and no arguments. The shader still
writes `albedo`, so the probe also checks that printing does not perturb the
Stage A result. Expected host lines are `gain=2.500000 int=7`,
`tint=1.000000 2.000000 3.000000 label=ok` and `plain % done` (each retains the
format's trailing newline), with zero ring overflow. Regenerate with
`tests/osl_fixtures.sh`.
