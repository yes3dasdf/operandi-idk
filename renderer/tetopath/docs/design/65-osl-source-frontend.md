# 65 - OSL source front end for the teto MSL pipeline

**Status:** F0 and F1 landed 2026-11-12: `src/osl/frontend/` contract, source
manager, diagnostics, preprocessor (includes/macros/conditionals), lexer,
recursive-descent parser, stable AST dump, `osl_frontend_smoke`, and the
no-LLVM/no-`oslc` guard. F2 (semantic analysis and straight-line lowering to
`ir::Module`, plus pattern-role MSL emission for the fixtures) landed 2026-11-13
behind `CompileOptions::lower_to_ir`. F3a (structured control flow onto the same
module: `if`/`else`, `for`, `while`, `do`/`while`, `break`, `continue`,
`++`/`--`, constant triple component indexing, and the bare-global parameter
default `vector Vector = P`) landed 2026-11-13; `SAMandelbrot` and
`MRMandelbrot` lower and their MSL compiles with the Metal toolchain. F6
(`.osl` as a first-class `OslShader` input: source-kind routing, inline OSL,
include roots, version+include cache identity, manifest provenance,
file:line:column plan errors; the `.osl` Stage A fixture renders on Metal)
landed 2026-11-13. F3b (user-function inlining with valued `return` and
arity-based overloads, over top-level and nested declarations) landed
2026-11-13; `MABarbWire` and `MAChainLink` lower and their MSL compiles with
the Metal toolchain, and the emitter gained stdosl's `hypot` = `sqrt(x*x+y*y)`
(MSL has no `hypot`). An early F3c slice (constant-index component assignment
on triples) landed 2026-11-13 and unlocks `ElJuliaSets`; two correctness
fixes landed with it (the source path now emits the typed entry's terminating
`kEnd`, and loop guards re-evaluate per iteration via `cond_body`). The F3c
array slice landed 2026-11-13 (`osl_frontend_smoke`: 515 checks; front-end
version `0.7.0-f3c`): fixed-size array locals with initializer lists, array
input parameters with list defaults, fixed-size by-value array formals,
runtime indexing, element and whole-array assignment, all encoded as the
emitter's `aref`/`aassign` ops because MSL arrays are not assignable.
`MAChainmail` now lowers and its pattern MSL compiles with the Metal
toolchain. The F3c struct slice landed 2026-11-13 (struct locals, dotted
fields, whole-struct copies, struct constructor calls, and struct input
parameters, all in oslc's flattened encoding). F4a (the non-string noise
family, context-selected scalar/triple results, and OSL's scalar-to-triple
replication) landed 2026-11-14 (`osl_frontend_smoke`: 584 checks; front-end
version `0.9.0-f4a`). F4b (string-selected noise kinds and gabor's option
grammar) landed the same day (`osl_frontend_smoke`: 625 checks; front-end
version `0.10.0-f4b`), so the `MAGaborNoise.osl` reference shader now lowers to
gabor MSL. F4c began with the string-selected colour constructor
(`color("hsv", ...)`, front-end version `0.11.0-f4c`; 642 checks), which lowers
`TDcell_noise.osl` and brings the library matrix to 9/11. The spline slice then
landed (`spline`/`splineinverse` over fixed-size knot arrays, front-end version
`0.12.0-f4c`; 679 checks), so the `spline_probe.osl` fixture now lowers from
source as well as from `.oso`. The transform slice then landed
(`transform`/`transformv`/`transformn` matrix and named-space forms, plus
matrix literals and `matrix(f)` locals, front-end version `0.13.0-f4c`; 712
checks), so both projection fixtures lower from source. The attribute service
then landed (`getattribute`, `isconnected`, and `isconstant`, front-end version
`0.14.0-f4c`; 750 checks), so `attribute_probe.osl` lowers from source as well.
The ray-type predicate then landed (`raytype("camera")`, front-end version
`0.15.0-f4c`; 764 checks), so source shaders can branch on primary rays. The
texture surface then landed (`texture`, `texture3d`, `environment`, and
`gettextureinfo`, front-end version `0.16.0-f4c`; 841 checks), completing F4c:
`string_param_texture.osl` and `texture3d_surface_a.osl` lower from source, and
their emitted MSL compiles with Metal. F5 (closures, surfaces, and role
inference: `closure color` parameters/locals, the `Ci` global, the Stage B
packet constructors, closure arithmetic, and interface role inference with
authored-role agreement) landed 2026-11-15 (`osl_frontend_smoke`: 976 checks;
front-end version `0.17.0-f5`). `MAWoodGrain.osl` (already in the supported subset) now infers the pattern role
and its MSL compiles with Metal; at that point `ChPatterns.osl` refused by name
at output formals and `LGVeinedMarble.osl` at its closure default, so the
library matrix was 9/11. F7 hardening landed 2026-11-15: the 11-shader matrix is a closed
classification, truncation/mutation fuzzing is a gate, the library compile and
cache-identity report is recorded, the diagnostics catalogue is `design/68`,
and the parser's recursion limits and EOF location are fixed. An F3b follow-up
then landed the output formals (`void f(output float x)` aliases the caller's
writable lvalue), so `ChPatterns.osl` now reaches its string local and refuses
at `sema/unsupported-type` (`108:22`; front-end version `0.18.0-f5`,
`osl_frontend_smoke`: 1036 checks). The full pipeline default switch and the
remaining F8 consumers are still ahead.
**Owner:** `src/osl/` compiler. **Primary gate:** `osl_frontend_smoke`.
**Supersedes:** `design/29` decisions D1/D2 for *new authoring input*. `.oso`
stays an accepted legacy input; it is no longer the only way to reach the MSL
emitter.

This page is the phase plan for replacing the external `oslc` front end with
an in-repo OSL source front end. F0-F7 do **not** change the Metal backend, the
transport, the closure model, or the node/UI work. **F8** is the follow-on that
turns the front end into functional node graphs on the Metal GPU (section 5.1);
it is recorded here because it consumes the source front end, not because the
front end itself owns the graph model.

---

## 0. Decision

Build our own OSL front end in C++ under `src/osl/frontend/`:

```
.osl source
   -> preprocessor / lexer / parser / type checker
   -> existing osl::ir::Module
   -> existing msl_emitter
   -> Metal
```

The renderer, app, CLI, and `build.sh` link line must contain:

- no LLVM;
- no `liboslcomp`;
- no `liboslexec`;
- no OSL runtime;
- no `oslc` subprocess.

The existing `.oso` reader path remains for committed fixtures and imported
bytecode. It is a compatibility input, not a dependency on an external
compiler.

The front end is clean-room: behavior comes from the OSL 1.15.3 language
documentation and the declarations in `stdosl.h`; no `liboslcomp` source is
copied or translated.

---

## 1. Current pipeline and the new seam

Today:

```
.osl --(external oslc, LLVM-based)--> .oso
.oso --(our reader)--> flat Program --(our IR builder)--> ir::Module
ir::Module --(our MSL emitter)--> MSL --(Metal)--> GPU
```

After this plan:

```
.osl --(our front end)------------------------------------+
                                                          v
.oso --(existing reader)--> flat Program --> build_ir --> ir::Module
                                                          |
                                                          v
                                                  existing MSL emitter
```

Only the source-to-IR seam is new. The IR, MSL emitter, plan validation,
manifest, parameter packing, texture table, closure packet ABI, and GPU
transport stay unchanged. That is deliberate: the front end must prove itself
against the same gates the `.oso` path already passes.

---

## 2. Component layout

New files, kept small enough to test independently:

| File | Responsibility |
|---|---|
| `src/osl/frontend/source.h/.cpp` | Source text, file id, byte/line/column spans, include stack, stable diagnostics |
| `src/osl/frontend/preprocessor.h/.cpp` | `#include`, `#define`/`#undef`, object- and function-like macros, `#if`/`#ifdef`/`#elif`/`#else`/`#endif`, `#line`, `#pragma once`; built-in `stdosl.h` prelude |
| `src/osl/frontend/lexer.h/.cpp` | Tokens, literals, comments, operators, keyword table |
| `src/osl/frontend/ast.h` | Source AST: declarations, parameters, structs, functions, statements, expressions, types |
| `src/osl/frontend/parser.h/.cpp` | Recursive-descent parser with precedence climbing for expressions |
| `src/osl/frontend/types.h/.cpp` | Type representation, conversion ranks, builtin signatures, closure/struct/array rules |
| `src/osl/frontend/sema.h/.cpp` | Scopes, symbol resolution, overload resolution, shader parameter table, output/role checks |
| `src/osl/frontend/lower.h/.cpp` | AST -> `osl::ir::Module`, including value/temporary allocation and structured statements |
| `src/osl/frontend/frontend.h/.cpp` | Public entry point: `compile_osl_source(...)` |

`src/osl/frontend/frontend.h` is the only header `osl_program.cpp` needs to
include. The existing `oso_reader.{h,cpp}`, `ir.{h,cpp}`, `msl_emitter.{h,cpp}`,
and `osl_program.{h,cpp}` keep their current contracts.

---

## 3. Lowering contract

The front end targets the existing `ir::Module`, not a second IR. That keeps
the emitter, manifest, and GPU suites authoritative.

### 3.1 Values

- One `ir::Value` per input parameter, output parameter, global, named local,
  literal/constant, and expression temporary.
- Named locals stay mutable across loop iterations, matching OSL and the
  current `.oso`-derived IR.
- Expression results get fresh temporary indices in evaluation order.
- `is_input_param`, `is_output_param`, `is_global`, `is_constant`, and
  declaration order follow the shader signature exactly. Plan parameter
  packing depends on this order.

### 3.2 Statements

- `kOp` for straight-line operations.
- `kIf` with then/else bodies built directly from the AST.
- `kLoop` with `init`, `cond_body`, `body`, and `iter` vectors; `kFor`,
  `kWhile`, and `kDoWhile` map to the existing `LoopKind`.
- `kBreak`, `kContinue`, `kReturn`.
- `kInline` for user-function calls. Inlining is the current emitter/`.oso`
  contract; it avoids adding a function ABI before the language is proved.
  Recursive calls are a named error.

The front end does not need to emit `.oso` jump instructions. It builds the
structured form directly; the existing `build_ir` jump recovery remains for
imported `.oso` only.

### 3.3 Operations

The front end emits the same opcode strings the emitter already understands
(`add`, `sub`, `mul`, `div`, `neg`, `assign`, `compref`, `aref`, `aassign`,
`compassign`, `closure`, `texture`, `noise`, `transform`, ...). New opcode
strings are added only when the emitter gains a matching implementation in the
same slice.

### 3.4 Roles

Role is inferred from the declaration and verified against the authored
`role` channel:

- `surface` -> surface program (Stage A slot set).
- `displacement` -> named refusal until the displacement role exists.
- `shader`/`shader`-like with a closure output or `Ci` -> `closure` (Stage B).
- `shader` with one or more non-closure outputs and no closure -> `pattern`.

An authored role that disagrees with the declaration is an error, not a silent
override.

### 3.5 Diagnostics

Every error carries `file:line:column` and a stable message. Unsupported
constructs are refused by name. There is no approximate lowering and no
fallback to a default value.

---

## 4. Language coverage

Coverage is cumulative. A phase may refuse a construct that a later phase
adds; the refusal must be explicit and tested.

| Feature | Phase |
|---|---|
| Comments, literals, identifiers, operators, precedence | F1 |
| `#include`, `#define`, `#if*`, built-in `stdosl.h` prelude | F1 |
| Shader/surface declarations, parameters, defaults, metadata, `output` | F1 |
| Functions, structs, arrays, local declarations | F1 (parse) / F3 (sema+lower) |
| Scalar/vector/color arithmetic, constructors, component access, `.xyz`/`.rgb` | F2 (landed) |
| Matrix arithmetic and general swizzles | F3+ (named refusal in F2) |
| Assignment, compound assignment, ternary | F2 (landed) |
| `++`/`--` | F3a (landed; named refusal in F2) |
| `if`/`else`, `for`, `while`, `do`/`while`, `break`, `continue` | F3a (landed) |
| Valued `return`, user-function inlining with overloads, `output` formals | F3b (landed) |
| Array parameters/locals, indexing, assignment | F3c (landed) |
| Struct locals, dotted fields, whole-struct copy, struct input params | F3c (landed) |
| Struct arrays, matrix/string/closure struct fields, struct formals/returns | named refusal |
| Triple component indexing `v[0]` with a constant index | F3a (landed) |
| Component assignment `p[0] = x`, `p[0] += x` (constant index) | early F3c (landed) |
| Non-constant component index | named refusal; array indexing is F3c (landed) |
| Bare-global parameter default `vector Vector = P` | F3a (landed) |
| `mod`, `fmod`, `abs`, `min`/`max`, `clamp`, `mix`, `smoothstep`, `pow`, trig, `hypot`, `atan2` | F2/F3 |
| `noise` family: perlin/snoise/cell/hash and the periodic variants, string-selected kinds, gabor with options | F4a/F4b (landed) |
| Simplex and generic (non-constant-kind) noise | named refusal |
| `color("hsv", h, s, v)` string-selected colour constructor | F4c (landed) |
| `color("hsl"|"rgb"|...)`, colour-space names on non-`color` constructors | named refusal |
| `texture`/`texture3d`/`environment` with constant or string-parameter filenames, s/t (`texture`) or point/vector (`texture3d`/`environment`) coordinates, and `wrap`/`colorspace`/`alpha` | F4c (landed) |
| Dynamic texture names, explicit derivatives, point-coordinate `texture`, per-axis wrap, fill-policy wrap modes, unsupported color spaces/options, non-lvalue alpha | named refusal |
| `gettextureinfo` for `resolution`, `channels`, `exists`, `subimages`, `miplevels`, `datawindow`, `displaywindow` (plain and s/t forms) | F4c (landed) |
| Dynamic metadata names, unsupported datanames, and mismatched or non-writable destinations | named refusal |
| `transform`/`transformv`/`transformn`, matrix and object/world/camera named spaces | F4c (landed) |
| Unsupported (`screen`/`raster`/NDC/`shader`) or dynamic transform spaces, `transform` on a colour | named refusal |
| `matrix(f)` diagonal constructor, sixteen-component matrix literals, matrix locals | F4c (landed) |
| Matrix arrays, matrix struct fields, matrix formals/returns, wrong-arity matrix construction | named refusal |
| `spline`/`splineinverse` over a fixed-size float/color/point/vector/normal knot array | F4c (landed) |
| Dynamic spline basis/count, non-array/int/constant knots, short arrays, `splineinverse` over triples | named refusal |
| `getattribute(name, data)`, `isconnected(param)`, `isconstant(expr)` | F4c (landed) |
| `getattribute` keys `s`, `t`, `osl:version`, `shutter`, `hit:smooth-normal` (P3b) | supported |
| `getattribute` keys `camera:*`, other `hit:*`, `shutter_*`, `pixel:*`, `color:*`, `shader:*`, `geom:*`, `ray:*` | named refusal |
| Object/array-index `getattribute`, dynamic names, non-lvalue/array destinations | named refusal |
| `raytype("camera")` | F4c (landed) |
| Other OSL ray-type names (`shadow`, `reflection`, …) and unknown names | named refusal |
| Closures, `Ci`, `diffuse`, `oren_nayar_diffuse_bsdf`, `sheen_bsdf`, `dielectric_bsdf`, `reflection`, `refraction`, `transparent`, `emission`/`background`/`uniform_edf`, `holdout`, `microfacet`/`microfacet_ggx` | F5 (landed) |
| Closure `+`/`*`/`/` with scalar and colour weights; empty `0` closure | F5 (landed) |
| `surface`/`shader` outputs, `Ci`, and interface role inference with authored-role agreement | F5 (landed) |
| Closure arrays, non-`closure color` closure types, expression closure defaults, unsupported families (`microfacet_beckmann`, `phong`, `ward`, `ashikhmin_shirley`, `subsurface`, `bssrdf`), non-`ggx` distributions, non-zero dielectric transmission tint | named refusal |
| `printf`/`fprintf`, `setmessage`/`getmessage`, `trace` | Later / named refusal |
| Spectral `spectral-oslintrin.h` intrinsics | F1 shim + classification; F2/F4/F8 lowering or named refusal |
| Shader groups, `connect`, pattern-output consumption | F8 |
| Graph nodes (`Mapping`, `ColorRamp`, `Mix`, `Bump`, BSDFs, `MixShader`) | F8 |
| Functional Add Node / wiring / live graph evaluation on Metal | F8 |

Notes:

- `#include "node_texture.h"` (used by `ChPatterns.osl`) has no file in the
  library. F1 supplies a named built-in shim so the include is parsed, not
  dropped. F4 replaces the shim with compatibility declarations for the names
  that shader uses, or refuses the names by name.
- The user's external OSL repository corpus (22 `.osl` files, including Spectral
  and Cycles shaders) is a future material source, not a commit-time gate. F1
  parses all 22: the two files that include Spectral's proprietary
  `spectral-oslintrin.h` now resolve the named built-in shim, and each intrinsic
  they use is classified by `spectral_intrinsics.{h,cpp}` rather than dropped.
  `_evaluateDelayed` remains a named refusal until F8 supplies a node-graph
  texture input.
- The legacy `microfacet_beckmann` family used by one corpus shader remains a
  named refusal unless the emitter gains it.

---

## 5. Phase plan

Each phase ends with a green gate and updates this page's status line. No phase
starts before the previous gate is green.

### F0 - Contract, layout, and gate skeleton

**Status:** landed 2026-11-12 (`osl_frontend_smoke`, `osl_frontend_guard.sh`).

**Goal:** the front end exists as a build target with the public API and
diagnostic type, but parses nothing.

Deliverables:

- `src/osl/frontend/` layout and `compile_osl_source` signature.
- `SourceManager`, `Diagnostic`, `DiagnosticSink`, include-stack types.
- `build.sh` source list and a new `tests/osl_frontend_smoke.cpp` that links
  and asserts an empty/unsupported module is refused with a line number.
- A no-LLVM/no-`oslc` guard: build the frontend target without OSL/LLVM flags
  and check the final link line and `otool -L` output.

**Explicitly not in F0:** lexing, parsing, IR, or rendering.

**Gate:** `osl_frontend_smoke` builds and runs; every existing OSL suite stays
green; `build.sh` link line contains no LLVM/OSL library.

### F1 - Preprocessor, lexer, parser, and AST

**Status:** landed 2026-11-12 (`osl_frontend_smoke`: 336 checks; all 11
`library/osl` sources parse, and the Spectral shim fixture parses).

**Goal:** parse all 11 `library/osl` sources and emit a deterministic AST dump.

Deliverables:

- Preprocessor with directives and macro expansion.
- Built-in `stdosl.h` declaration prelude (hand-authored declarations, no
  external include path required).
- Tokenizer and recursive-descent parser for declarations, parameters,
  structs, functions, statements, expressions, constructors, casts, and
  metadata.
- `--dump-ast` style test hook (or a test-only API) with stable formatting.

Landed details:

- The `stdosl.h` prelude is injected implicitly at the start of every
  translation unit, so `ChPatterns.osl` can use `M_SQRT2` without naming the
  header; an explicit `#include <stdosl.h>` or `#include "stdosl.h"` is
  recognized and included once.
- `node_texture.h` is a named built-in shim, never silently dropped. F4
  replaces the shim with real declarations for the names `ChPatterns.osl`
  uses, or a named refusal.
- `spectral-oslintrin.h` and its `spectral-vector.h` dependency are named built-in
  shims. They declare Spectral's intrinsic names so real Spectral shaders parse;
  `src/osl/frontend/spectral_intrinsics.{h,cpp}` classifies every callable name
  as a lowering (`kLower`) or a named refusal (`kRefuse`) with a stable reason.
  The shim does not lower anything itself: F2 owns `_safediv`,
  F4 owns `_time`/`_loadattributef`/`_loadattributev` (the `getattribute`
  path), and F8 owns `_evaluateDelayed`/`_evaluateDelayedP`. Spectral, volume,
  SDF, baking, debug, and meshlet intrinsics stay named refusals.
- Nested function definitions inside a shader body are accepted (required by
  `ChPatterns.osl`).
- `input` is an ordinary identifier, not a parameter qualifier; Spectral OSL
  shaders use it as a parameter name. `surface` and the other shader-type
  keywords are soft keywords, so `output color surface` is legal.
- Every refusal carries a stable `file:line:column` and a `parse/*`,
  `preprocess/*`, or `lex/*` code.

**Explicit refusals:** preprocessor features beyond includes/macros/conditionals
(token pasting, stringizing, variadic macros, unknown pragmas), C++-only
declarations (`typedef`, `class`, `enum`, `union`, `template`, `namespace`,
`using`), multidimensional arrays, and unsupported declarations are named parse
errors.

**Gate:** AST goldens for a small fixture set; all 11 library sources either
parse or fail with a `file:line:column` diagnostic naming the construct. No MSL
or GPU work yet.

### F2 - Semantic analysis and straight-line lowering

**Status:** landed 2026-11-13 (`osl_frontend_smoke`: 373 checks; front-end
version `0.4.0-f2`). Lowering is opt-in through
`CompileOptions::lower_to_ir`; F1 callers stay parse-only until F6 flips the
default. `src/osl/frontend/types.{h,cpp}` owns the AST-to-`TypeSpec` mapping and
`lower.{h,cpp}` owns scopes, symbols, and straight-line lowering. No new
dependency: the output is the same `ir::Module` shape the `.oso` reader builds,
so the existing emitter, plan reflection, and transport are unchanged.

Landed:

- Scopes and a symbol table; AST type mapping (`bool` → `int`, the four triple
  kinds → `float3`); assignment/conversion compatibility.
- Shader parameter table with literal defaults, `output` flags, and the global
  inputs `P`, `N`, `Ng`, `I`, `dPdu`, `dPdv`, `u`, `v`, `time`.
- Locals, straight-line blocks, `return;`, assignments, compound assignment,
  `++`/`--` refusal, arithmetic, comparisons, `&&`/`||`, bitwise/shift, and
  ternaries lowered to `select`.
- Scalar/triple constructors, `.x`/`.y`/`.z` and `.r`/`.g`/`.b` component access
  (`compref`), identity `.xyz`/`.rgb`; other swizzles are named refusals.
- The scalar math builtins the emitter already names (`abs`, trig, `pow`,
  `min`/`max`, `clamp`, `mix`, `smoothstep`, `dot`, `cross`, `length`, …).
- Pattern-role MSL emission for the three fixtures, including output
  reflection through `MslArtifact::pattern_outputs`.

Not in this slice (named refusals, not silent rewrites): control flow and
`break`/`continue` (F3), user functions and inlining (F3), arrays/structs
(F3/F5), closures (F5), increments, matrix constructors/arithmetic, renderer
services (F4), and displacement/volume roles.

Fixtures: `frontend_math.osl`, `frontend_vector.osl`, `frontend_param.osl`.
They are compiled by the front end directly; unlike the other files in
`tests/osl/fixtures`, they have no committed `.oso` and do not need `oslc`.

**Gate:** `osl_frontend_smoke` checks IR shape (params/defaults, op selection,
operand wiring, `source_ops`), named refusals, and pattern-role MSL emission for
the fixtures. Rendering a lowered source through the plan/transport path is
deferred to F6, which is where `lower_to_ir` becomes the pipeline default.

### F3 - Control flow, functions, arrays, and structs

**Status:** F3a landed 2026-11-13 (`osl_frontend_smoke`: 416 checks; front-end
version `0.5.0-f3`). `lower.cpp` lowers structured control flow onto the
existing `ir::Stmt` kinds the emitter already consumes (`kIf`, `kLoop`,
`kBreak`, `kContinue`, `kReturn`), so no emitter change was needed. F3b landed
2026-11-13 (`osl_frontend_smoke`: 464 checks; front-end version `0.6.0-f3`).
An early F3c slice (constant-index component assignment) landed 2026-11-13
(`osl_frontend_smoke`: 478 checks). The F3c array slice landed 2026-11-13
(`osl_frontend_smoke`: 515 checks; front-end version `0.7.0-f3c`). The F3c
struct slice landed 2026-11-13 (front-end version `0.8.0-f3c`), closing the
F3c gate: struct declarations, dotted field access, whole-struct
assignment/copy, struct constructor calls, and struct input parameters lower
in oslc's flattened encoding with no emitter, plan, or transport change. The
F3b output-formal follow-up landed 2026-11-15 (front-end version `0.18.0-f5`):
`output` formals alias the caller's writable lvalue instead of copying in and
back.

Two correctness fixes landed with the component-assignment slice, both caught
by rendering a scene (a Mandelbulb shaded by an OSL Julia + ramp) rather than
by IR inspection:

- A source-lowered shader body now carries the terminating `kEnd` statement
  the emitter turns into the typed entry's `return result;`. The `.oso` path
  gets that terminator from the bytecode's `end` op; the frontend never
  appended one, so every `.osl` Stage A entry fell off the end and returned an
  unclaimed `OslSurface` (mask 0) — the material rendered as the authored
  fallback instead of the program's slots. `source_ops` counts the terminator,
  matching the `.oso` instruction count.
- Loop guards now lower into `cond_body` instead of eagerly into the enclosing
  body. The emitter re-emits `cond_body` inside the loop before the break
  test; an eager guard was computed once before the loop and never re-read, so
  any loop whose guard started true ran forever on the GPU (the render hung on
  an unfinishable command buffer). The stale smoke expectation ("a while loop
  has an empty header") pinned the bug and now asserts the per-iteration
  guard.

F3b landed:

- Every non-shader function declaration (top-level and nested) registers in a
  declaration-order table; OSL's declare-before-use rule holds because a
  nested definition registers when its `kFunction` statement lowers.
- A call selects an overload by arity (first body declared with a matching
  formal count) and inlines at the call site: the formals become fresh
  `kLocal` values assigned from the evaluated arguments, the body lowers into
  the existing `ir::Stmt::kInline` node the `.oso` reader already lifts oslc's
  `functioncall` bodies into, and no extra `ir::Function` is created.
- Valued `return` assigns the callee-named result local (`<name>_result`)
  before the `kReturn`; the emitter's existing inline machinery (`do { } while
  (0)` plus an `osl_fnret_N` flag, propagated through loops) exits the region
  early, so `return` inside an `if` or loop is exact. Bare `return` refuses in
  a valued function; a valued `return` refuses in the shader body and in a
  void function.
- Arguments type-check against the formals with `assignment_compatible`
  (int↔float and triple↔triple conversions included). Argument-count and
  argument/return type mismatches are `sema/` refusals; a void call is a
  statement but refuses in value position.
- The callee body sees only its formals and the shader globals: the caller's
  scope stack is swapped out for the inline, so a callee cannot read a caller
  local. Recursion refuses at an inlining depth of 64 (`lower/inline-too-deep`)
  instead of hanging. Struct/closure formals, valued returns of
  aggregate/closure/matrix/string type, and body-less prototypes refuse by name
  (F3c/F5 boundaries); fixed-size array formals arrive in the F3c array slice
  below.
- Output formals (the follow-up) alias the caller's lvalue: the callee name
  binds to the argument's value index, so there is no formal local and no copy
  back. Sequential writes, two formals bound to one lvalue, and a read before
  the first write all follow OSL's reference semantics. The argument must be a
  writable simple identifier with exactly the formal's type
  (`lower/output-argument-not-lvalue`, `sema/assignment-to-readonly`,
  `sema/type-mismatch`); fixed-size array and triple output formals lower, while
  output struct/string formals refuse by name. A nested output call keeps the
  alias through both inline regions.
- Targets `MABarbWire.osl` and `MAChainLink.osl` lower to `ir::Module`, and
  their emitted pattern-role MSL compiles with the Metal toolchain
  (`xcrun -sdk macosx metal`). `MAChainmail.osl` waited for the F3c array
  slice (below). The emitter gained stdosl's `hypot(x, y)` =
  `sqrt(x*x + y*y)` — MSL has no `hypot`, and no `.oso` corpus fixture had
  exercised the previous spelling.

Early F3c slice (constant-index component assignment on triples, 2026-11-13):

- `p[0] = x` and `p[0] += x` (also `-=`, `*=`, `/=`, `%=`) on a
  color/point/vector/normal lvalue lower to the emitter's existing `compassign`
  op; a compound assignment reads the current component with `compref` first
  (read-modify-write). This is the emitter's established `.oso` contract, so
  no emitter change was needed.
- Refusals are named: a non-constant index (`lower/index-not-constant`), an
  index outside 0..2 (`sema/index-out-of-range`), a non-triple lvalue or a
  non-numeric right side (`sema/type-mismatch`), a read-only base
  (`sema/assignment-to-readonly`), and unsupported operators
  (`lower/unsupported-assignment`).
- This unlocks `ElJuliaSets.osl` (`p[0] += CenterX` and friends), which lowers
  and emits pattern MSL that compiles with `xcrun -sdk macosx metal`.

F3c array slice (2026-11-13):

- A local fixed-size array (`float xs[3] = {1.0, 2.0};`) becomes an `ir::Value`
  with `array_len = 3`. The initializer list lowers to one `aassign` per
  element (oslc's encoding); omitted elements are explicit zero constants.
  Longer lists refuse (`sema/array-initializer-too-long`), and an unsized
  local refuses (`lower/unsized-array`).
- MSL arrays have no assignment operator, so every array copy is element-wise:
  a whole-array `a = b` and an array initializer from another array lower to
  `aref`/`aassign` pairs in source order. A compound whole-array assignment
  refuses (`lower/unsupported-assignment`).
- Indexing is runtime: `a[i]` reads through `aref`, `a[i] = x` writes through
  `aassign`, and compound element assignment is a read-modify-write. The index
  must be an int expression (`sema/type-mismatch`); constant triple component
  indexing keeps the F3a `compref`/`compassign` path.
- A fixed-size array input parameter keeps its extent and flattened
  initializer-list defaults (the list must match the extent; a shorter list
  refuses with `sema/array-initializer-length`). The emitter materializes the
  parameter block into a local array element-wise. Output array parameters
  refuse (`lower/output-array-not-in-f3c`), as does an array parameter
  defaulted to a bare global (`lower/array-default-not-in-f3c`).
- A fixed-size array formal is passed by value: the inlined callee gets a fresh
  array local and the argument is copied element-wise, so callee writes cannot
  alias the caller. Unsized formals refuse (`lower/unsized-array`); array
  returns, structs, and closures remain named refusals
  (`lower/return-type-not-in-f3c`, `lower/aggregate-not-in-f3c`).
- The emitter now spells zero initialization for array locals
  (`float xs[3] = {};`), matching OSL's rule that locals start zeroed; MSL
  otherwise leaves an uninitialized array member indeterminate.
- The `.osl` Stage A fixture gained a `float mix[2] = {0.5, 0.5};` array, so
  the F6 plan/render gate exercises the array path through the unchanged
  transport.
- A pre-existing nested-inlining bug surfaced with `MAChainmail`: a valued call
  inside another valued call clobbered `in_inline_`/`return_target_`/
  `return_type_`, so the outer return was lost. The inline state is now saved
  and restored around each callee body.

F3c struct slice (2026-11-13):

The encoding is oslc's own, verified against the pinned toolchain (`oslc`
reference only, never in gates): a struct instance is a *name for its dotted
leaf fields*, never a whole value. A struct local `color4 tint` becomes one
`local` value per leaf named `tint.rgb`/`tint.a`; a struct input parameter
`color4 Cin` becomes an aggregate container value (`param struct color4 Cin`,
no default, no storage lane) plus real field params `Cin.rgb`/`Cin.a` in
declaration order; a nested struct field emits its own container
(`param struct color4 B.inner`). The emitter, plan, and manifest already skip
containers by name prefix (`ir::is_struct_container`) and mangle dotted names
(`.` → `_`), so **no emitter, plan, or transport change was needed** — the
frontend only had to produce the shapes those paths already consume.

- Struct locals flatten to dotted `kLocal` values (zero-initialized by the
  emitter, matching OSL's "locals start zeroed"). An initializer list lowers
  to one `assign` per leaf in flattened order; a nested struct field takes a
  nested list or a nested constructor call. A struct constructor call
  (`color4(c, 0.5)`) is the second spelling of the same per-leaf assigns —
  both spellings lower identically. A whole-struct initializer from another
  instance (`color4 copy = tint;`) and a whole-struct assignment
  (`copy = tint;`) are element-wise copies, one `assign` per leaf.
- Dotted field access resolves against the instance's flattened leaves: a leaf
  read (`tint.a`) is the leaf value itself, a compound leaf assignment
  (`p.x += e`) is read-modify-write, and a nested field (`o.inner`) registers
  the sub-instance so chained reads (`o.inner.rgb`), whole-struct field
  copies (`o.inner = tint`), and leaf stores all resolve like top-level
  instances.
- Struct **input** parameters lower to the container plus nested containers
  and dotted field params with flattened defaults. An initializer-list
  default spreads across the leaves in declaration order; a parameter
  without an initializer gets zero field defaults (oslc refuses that case —
  "requires a default initializer" — the frontend lowers instead). The
  parameter name binds as a dotted struct instance, so the body reads
  `Cin.rgb` exactly like a struct local. Field params are read-only in the
  body, as input params are.
- Matrix, string, closure, and array struct fields refuse
  (`lower/struct-field-not-in-f3c`); a fieldless or self-referential struct
  refuses (`sema/unsupported-type`); output struct params refuse
  (`lower/output-struct-not-in-f3c`); struct arrays refuse
  (`lower/struct-array-not-in-f3c`); struct function formals and struct
  returns refuse (`lower/struct-formal-not-in-f3c`,
  `lower/struct-return-not-in-f3c`); a compound whole-struct assignment
  refuses (`lower/unsupported-assignment`); a wrong-length initializer
  refuses (`sema/struct-initializer-length`); a triple swizzle assignment
  (`c.r = e`) still refuses — use the F3a `[0]` indexing form.
- The F3b inline path now swaps struct bindings in parallel with the scalar
  scopes, so an inlined callee sees only its own formals.
- The F6 Stage A fixture gained a `Lens { float k; color tint; }` struct
  parameter with flattened dotted defaults plus a struct local with dotted
  field math, so the plan/render gate exercises the struct path through the
  unchanged transport, including an authored `param.lens.k` override.

F3a landed:

- `if`/`else`, `for` (declaration or expression init, optional condition and
  iteration), `while`, `do`/`while`, `break`, `continue`. The lowering keeps
  mutable locals across iterations, matching OSL and the `.oso`-derived IR; a
  `for` header shares one scope with its body and iteration expression so
  `for (int i = …)` stays visible in the condition.
- Conditions must be int scalars for the emitter's `if ((cond) != 0)` shape;
  comparisons and logicals already produce ints, and a float/bool condition is
  converted with an explicit int assign. An absent condition (`for (;;)`) is
  the constant true.
- `++`/`--` on an int or float lvalue: a prefix increment stores then reads the
  lvalue, a postfix increment reads the old value first. Increments on
  triples and on non-identifier targets are named refusals.
- Triple component indexing with a constant index (`Vector[0]`) lowers to the
  emitter's `compref` op, exactly like `.x`. A non-constant index is a named
  refusal (F3 owns array indexing).
- Bare-global parameter defaults. `vector Vector = P` is OSL's "use the shading
  point by default" idiom and every `library/osl` shader uses it. The front end
  records the exact `oslc` encoding: the parameter carries a zero default plus
  a `%initexpr`-equivalent, and the init `assign <param> <global>` becomes its
  own `ir::Function` named after the parameter, written before `___main___`
  (`.oso` `code Vector`). The value order matches `.oso` (params/oparams, then
  globals, then body values) and `source_ops` counts every code section.
  Known limit, identical to the landed `.oso` path: the emitter executes only
  `___main___`, so a parameter init section is not run and the value comes
  from the plan's parameter packing (authored `param.<name>` channel, else the
  packed default). The emitter declares input parameters `const`, so the init
  cannot be inlined into the body.
- Targets `SAMandelbrot.osl` and `MRMandelbrot.osl` lower to `ir::Module`, and
  their emitted pattern-role MSL compiles with the Metal toolchain
  (`xcrun -sdk macosx metal`).

**Goal for the rest of F3:** lower the struct-heavy library shaders (arrays
and structs are landed).

Deliverables (F3c):

- Array locals with initializer lists, array parameters, array indexing, and
  element/whole-array assignment — landed.
- Struct declarations, dotted field access, and struct parameters — landed
  (2026-11-13, front-end version `0.8.0-f3c`).

Remaining target: `ChPatterns` (its arrays now lower, but the shader still needs
output/reference formals beyond the by-value F3b slice, plus F4's `voronoi` and
generic noise); no library shader uses structs, so the struct slice has no
library promotion of its own — the struct coverage is the F3c gate cases plus
the F6 Stage A struct fixture.

**Gate:** those shaders lower to `ir::Module` and MSL; GPU parity cases for the
new fixtures; remaining library failures are only the features scheduled for
F4/F5, each with a named reason.

### F4 - Builtin renderer services

**Status:** F4a landed 2026-11-14 (`osl_frontend_smoke`: 584 checks; front-end
version `0.9.0-f4a`). The non-string noise family (`noise`, `snoise`,
`cellnoise`, `hashnoise`, and the `p*` periodic forms) lowers in 1D/2D/3D/4D
with the coordinate shape and periodicity folded at lowering time. The result
type is context-selected: a float destination gets the scalar overload and a
triple destination gets the vector/color one, matching oslc's float-first
ranking. The same slice admits OSL's scalar-to-triple replication (`vector v =
0`, a float argument to a triple formal) and the emitter now spells the MSL
splat.

F4b landed the same day (`osl_frontend_smoke`: 625 checks; front-end version
`0.10.0-f4b`). A leading string on `noise`/`pnoise` now selects the kind
(`"cell"`, `"hash"`, `"perlin"`, `"snoise"`, `"uperlin"`, and the other OSL
aliases), keeping the compile-time string as the first operand after the
destination so the source and `.oso` paths share one emitter contract. Gabor
(`noise("gabor", ...)`) parses the OSL coordinate shapes (1D/2D scalar, 3D
`P`, 4D `(P, t)`, and the matching periodic forms) and the `anisotropic`,
`direction`, `bandwidth`, `impulses`, and `do_filter` key/value options with
per-option type checking. `MAGaborNoise.osl` now lowers end to end to
`osl_gabor_f`. Simplex/generic noise, a kind string on `snoise` and friends,
unknown kind names, unknown gabor options, and malformed option pairs are all
located refusals, not misread coordinates or partial IR.

F4c began with `color("hsv", h, s, v)` (`osl_frontend_smoke`: 642 checks;
front-end version `0.11.0-f4c`). The colour-space name is a compile-time string
and stays the first operand after the destination, so the emitter's existing
five-operand `color` op spells `osl_hsv_to_rgb`. Only HSV is in the slice;
another space, a space name on a non-`color` constructor, a missing component,
and a triple component are all located refusals. `TDcell_noise.osl` now lowers
end to end (its `noise("cell", ...)` and `smoothstep` were already in place) and
its MSL compiles with the Metal toolchain, bringing the library matrix to 9/11.

The next F4c slice added `spline`/`splineinverse` (`osl_frontend_smoke`: 679
checks; front-end version `0.12.0-f4c`). The basis name and knot count fold to
compile-time constants, the result type follows the knot-array element type
(float or a triple), and the front end emits the emitter's five-operand
`spline` op `[dst, basis, x, count, knots]`, so the existing curve runtime does
the evaluation. `splineinverse` stays scalar-only. A dynamic basis or count, an
unsupported basis, a knot count below four, a short or non-array knot list, int
knots, a constant knot array, and triple knots on `splineinverse` are all
located refusals; there is no linear fallback. The `spline_probe.osl` fixture
now lowers from source (all six bases, float and color knots, both inverse
branches) and its MSL compiles with the Metal toolchain.

The transform slice followed (`osl_frontend_smoke`: 712 checks; front-end
version `0.13.0-f4c`). `transform`/`transformv`/`transformn` accept the matrix
form and the one- or two-string named-space form. The plain `transform` name
selects the point/vector/normal helper from its value type, matching oslc's
overload resolution; `transformv` and `transformn` keep their explicit
signatures. Space names fold to compile-time string operands, so the emitter's
existing three- or four-operand op and its object/world/camera composition do
the work. `object`, `world`, `camera`, `common`, and the empty name are
transported; any other space (`screen`, `raster`, NDC, `shader`) and a dynamic
space are located refusals, as is `transform` over a colour (that belongs to
`transformc`). The same slice admits matrix locals with the sixteen-component
literal and the `matrix(f)` diagonal constructor; matrix arrays, struct
fields, formals/returns, and wrong-arity construction stay named refusals.
`transform_probe.osl` and `space_transform_probe.osl` now lower from source as
well as from `.oso`, and both emitted MSL programs compile with the Metal
toolchain.

The attribute service followed (`osl_frontend_smoke`: 750 checks; front-end
version `0.14.0-f4c`). `getattribute(name, data)` folds the name to a
compile-time string and writes through a simple writable local or output
parameter; the emitter keeps the OSL found/miss protocol for `s`/`t`,
`osl:version`, `shutter` (the hit time) and `hit:smooth-normal` (the shading
normal), and reports a type-mismatched destination as "not found".
`camera:*`, `hit:*` (other than smooth-normal), `shutter_*`, `pixel:*`,
`color:*`, `shader:*`, `geom:*` and `ray:*` are named refusals because the
`OslHit` payload does not carry those lanes; an unknown user/renderer name is
the documented miss (0). `isconnected(parameter)` preserves the parameter
operand and reports zero
because shader groups are F8. `isconstant(expr)` evaluates its operand without
source-level constant propagation, so a literal is constant and a parameter or
local is not, exactly the emitter's documented answer. Object/array-index
`getattribute`, dynamic names, non-lvalue or array destinations, and
`isconnected` on a local are located refusals. `attribute_probe.osl` now lowers
from source, and its emitted MSL compiles with the Metal toolchain.

The ray-type predicate followed (`osl_frontend_smoke`: 764 checks; front-end
version `0.15.0-f4c`). `raytype(name)` folds the name to a compile-time string
and emits the emitter's two-operand op, which tests the hit payload's ray-type
mask. The transport sets the camera bit on primary rays and leaves it clear on
secondary rays, so `raytype("camera")` is the one answer the pipeline can
honestly provide. The remaining OSL ray types (`shadow`, `reflection`,
`refraction`, `diffuse`, `glossy`, `subsurface`, `displacement`) are known
names but located refusals until the transport carries those bits; an unknown
name, a dynamic name, and wrong arity are also located refusals. The emitted
`raytype("camera")` MSL compiles with the Metal toolchain.

The texture surface completed F4c (`osl_frontend_smoke`: 841 checks; front-end
version `0.16.0-f4c`). `texture(filename, s, t)`, `texture3d(filename, P)`, and
`environment(filename, R)` fold a compile-time filename or preserve a scalar
string input parameter for the plan to resolve, select the color or float
overload from the destination type, and carry the closed `wrap`/`colorspace`/
`alpha` option set to the emitter's existing sampler calls. The
`gettextureinfo(filename, dataname, data)` and s/t forms fold both names,
preserve the writable scalar/array destination, and validate the destination
shape against `resolution`, `channels`, `exists`, `subimages`, `miplevels`,
`datawindow`, and `displaywindow` before the emitter folds the plan-time
metadata. Texture derivatives, the point-coordinate `texture` form, dynamic
names, per-axis wrap, fill-policy wrap modes, unsupported color spaces or
options, non-lvalue alpha outputs, unsupported datanames, and mismatched or
non-writable destinations are located refusals. `string_param_texture.osl` and
`texture3d_surface_a.osl` now lower from source, and the emitted MSL for both
(plus an options/metadata probe) compiles with the Metal toolchain.

The F4a gate also closed three F3c struct holes the source path exposed: nested
struct fields now flatten with the correct dotted prefix (a leading empty
component no longer hid the leaves), struct **input** parameters register as
live dotted instances so `Cin.rgb` and `B.inner.rgb` resolve, and the stale
assign-count/default-spelling expectations in the struct cases were corrected.

**Goal:** cover the data-generating shaders.

Deliverables:

- Noise family, including gabor and string-option forms — landed (F4a/F4b).
- `color("hsv", ...)`, `smoothstep`, `mod`/`fmod` and the math tail — `color`
  space landed (F4c); the math tail was already in F2.
- `texture`/`texture3d`/`environment` bindings and `gettextureinfo` — landed
  (F4c).
- `transform`/`transformv`/`transformn` matrix and named spaces, with matrix
  literals and `matrix(f)` locals — landed (F4c).
- `spline`/`splineinverse` — landed (F4c).
- `getattribute`, `isconnected`, `isconstant` — landed (F4c).
- `raytype("camera")` — landed (F4c).

Targets: `MAGaborNoise` and `TDcell_noise` (landed), `ElJuliaSets` (landed),
and `ChPatterns` (string locals, generic noise, `voronoi`, `shader` space, or
a named refusal).

**Gate:** existing `osl_noise_smoke`, `osl_texture_smoke`, and the Stage A
surface cases pass with source-compiled fixtures; GPU parity covers each new
builtin; no builtin is admitted without an emitter implementation.

### F5 - Closures, surfaces, and role inference

**Status:** landed 2026-11-15 (`osl_frontend_smoke`: 976 checks; front-end
version `0.17.0-f5`).

Landed:

- `closure color` input parameters (one 400-byte packet), locals, temporaries,
  the `Ci` global, and the empty literal `0` closure.
- The Stage B packet constructor set: `diffuse`,
  `oren_nayar_diffuse_bsdf`, `sheen_bsdf`, `dielectric_bsdf` (constant-zero
  transmission tint, `ggx`), `reflection`/`refraction` (with the optional
  eta/ior forms), `transparent`/`transparent_bsdf`, `emission`/`background`/
  `uniform_edf`, `holdout`, and `microfacet`/`microfacet_ggx` (`ggx`).
  Closure `+`, `*`, and `/` accept scalar and colour weights, exactly the
  emitter's packet operations.
- Role inference follows the interface: any closure value or `Ci` selects the
  closure role; a non-empty output set drawn entirely from the Stage A slot
  names selects surface; any other non-empty output set selects pattern; an
  empty set selects pattern. `CompileOptions::role` (the scene's authored
  role) must agree, otherwise `lower/role-mismatch`; writing `Ci` alongside an
  output parameter is `lower/closure-output-ambiguous`.
- `MAWoodGrain.osl` (already in the supported F4 subset) now infers the pattern
  role from its value outputs and its emitted MSL compiles with Metal.
  `ChPatterns.osl` refuses by name at its string local
  (`sema/unsupported-type`) and `LGVeinedMarble.osl` at its closure default
  (`lower/closure-default-not-in-f5`), so the library matrix is 9/11.
- Named refusals: closure arrays, non-`closure color` closure types,
  non-literal-zero closure defaults, unsupported families
  (`microfacet_beckmann`, `phong`, `ward`, `ashikhmin_shirley`, `subsurface`,
  `bssrdf`), non-`ggx` microfacet distributions, a non-zero dielectric
  transmission tint, and displacement/volume declarations.
- Gate: `tests/osl/fixtures/closure_constructors.osl` covers every supported
  constructor plus weights/division and emits Metal-compiling MSL;
  `closure_global_ci.osl` and `closure_param.osl` now lower from source as well
  as from their `.oso` artefacts; the plan gate checks the closure record
  (`0.18.0-f5`, `Ci`, 400-byte packet and parameter block) and the
  role-mismatch refusal.

Deliverables:

- `closure color`, `Ci`, closure constructors, closure weights/flags.
- Surface/displacement declaration handling; surface output slots and closure
  packet lowering.
- Role inference and authored-role agreement checks.
- `MAWoodGrain` and `LGVeinedMarble` lowering.

**Gate:** `osl_closure_smoke` parity cases pass with source-compiled fixtures;
both shaders either lower or produce a named refusal tied to an unsupported
closure family.

### F6 - OslShader integration

**Status:** landed 2026-11-13 (`osl_shader_plan_smoke`). `.osl` is a
first-class `OslShader` input; everything below the front end (emitter,
reflection, packing, transport) is the `.oso` pipeline unchanged.

Landed:

- Source-kind routing in `build_osl_program` (`src/osl/osl_program.cpp`): a
  `.osl` source path goes through `compile_osl_source` with
  `lower_to_ir = true`; `.oso` keeps the committed bytecode reader; inline
  `sourceInline` text is OSL unless it starts with the oslc bytecode header;
  an unknown extension is a named plan error naming both supported kinds.
- Include roots: quote-includes resolve against the source file's directory
  (the plan passes the resolved path, so `base_dir`-relative scenes still
  find their headers), and the built-in `stdosl.h` prelude answers the
  standard declarations. There is no compiler process at any point. A
  scene-level extra include-root channel is deliberately absent until a
  shader needs it.
- Cache identity: the emitter ABI names (entry/link/result structs) carry the
  IR content hash for both source kinds. The plan record's `source_hash` —
  which the GPU library cache keys on — is that IR token for `.oso`; for
  `.osl` it mixes the IR hash, the front-end version, and every include
  file's content, so a front-end update or an edited header invalidates
  compiled programs even when the IR happens to match an older build. Plan
  identity checks bind the emitter names to the IR token, not the cache
  token, for exactly that reason.
- Provenance: `MslEmitOptions::source_kind`/`frontend_version` land in the
  manifest JSON (keys omitted when unset, so standalone emitter callers'
  manifests are unchanged), and `PlanOslProgram` carries
  `source_kind` (`"osl" | "oso"`) plus `frontend_version` (empty for
  `.oso`).
- Plan errors from the front end keep their stable `file:line:column` and
  `lower/*`/`sema/*` codes, prefixed with the `OslShader 'name'` owner.
- Gate coverage: `tests/osl/fixtures/frontend_stage_a.osl` (a Stage A surface
  authored in source, no committed `.oso`, including an F3c array local)
  builds a plan, packs its parameters at the same offsets as the `.oso`
  fixture, and renders through the Metal transport; inline OSL lowers; an
  edited include invalidates the cache token and restoring it restores the
  token;
  `library/osl/SAMandelbrot/SAMandelbrot.osl` compiles as a pattern plan
  record; `frontend_refusal.osl` fails with `file:line:column` and the
  refusal code.

**Gate:** a scene with an `.osl`-sourced `OslShader` builds a plan and renders;
changing the source invalidates the cache; the app/CLI never spawns a compiler
process; `node_catalog`/library smoke tests cover the new source kind.

Not yet in F6 (honest scope): the `library/osl` scan with role/status listing
in `Integrations` and pattern-output consumption are F8d/F8b; role inference
agreement checks landed with F5.

### F7 - Corpus hardening and docs

**Status:** hardening landed 2026-11-15 (`osl_frontend_smoke`,
`osl_frontend_fuzz`, `osl_frontend_bench --check`).

**Goal:** make the front end the supported authoring path.

Deliverables:

- All 11 library shaders classified: lower, or named refusal with the exact
  construct.
- Diagnostics catalogue; fuzz/robustness pass over truncated and malformed
  sources.
- Performance measurement on the library set; cache hit/miss report.
- Update `design/29`, `docs/design/29-osl-gpu-compiler.md` O-section, `TODO.md`, and the
  library README with the source path.
- A no-LLVM/no-`oslc` regression check in `build.sh --test`.

Landed:

- **Closed library matrix.** `osl_frontend_smoke` pins one outcome per shader:
  9 lower with an inferred `pattern` role and a named IR module
  (`ElJuliaSets`, `MABarbWire`, `MAChainLink`, `MAChainmail`, `MAGaborNoise`,
  `MAWoodGrain`, `MRMandelbrot`, `SAMandelbrot`, `TDcell_noise`); 2 refuse by
  exact code and location (`ChPatterns` at `sema/unsupported-type` `108:22`,
  `LGVeinedMarble` at `lower/closure-default-not-in-f5` `51:37`).
  `osl_frontend_bench --check` pins the same matrix independently.
- **Fuzz/robustness gate.** `tests/osl_frontend_fuzz.cpp` runs the 11 library
  sources whole and at every 61-byte truncation, 400 seeded deletions/
  insertions/replacements/duplications, 39 malformed snippets, and six
  pathological nesting shapes (4096-deep parentheses, blocks, unary operators,
  assignments, ternaries, and calls). Every case must compile or report at
  least one located error, and a replay must classify and locate identically.
  The first run found two real defects, now fixed: the preprocessor's EOF token
  used the caller's restored (invalid) file id, so "expected X, got <end of
  input>" at a truncation had no location; and the recursive-descent parser
  had no depth limit, so 4096 nested parentheses overflowed the stack. The
  parser now refuses at 512 expression/statement levels with
  `parse/expression-depth` / `parse/statement-depth`, and include/macro depth
  errors are located in the including file.
- **Compile/cache report.** `tests/osl_frontend_bench.cpp` cold-compiles each
  shader twice, prints source bytes, front-end ms, MSL-emit ms, MSL bytes, role,
  and status, and reports the F6 identity: 9/9 lowering tokens are stable on
  replay, 9 unique tokens, 0 collisions, so the existing downstream GPU cache
  would hit 9/9. There is no persistent front-end cache; every front-end
  compile is cold by design. The cache-token computation moved from
  `osl_program.cpp` to `frontend::source_cache_token()` so the plan and the
  report share one implementation.
- **Diagnostics catalogue.** `design/68-osl-frontend-diagnostics.md` records
  the contract and all 134 stable tags by family, with severity for the
  warning-only directives and the phase-boundary/validation split under
  `lower/`.
- **Guard.** `tests/osl_frontend_guard.sh` checks the fuzz and benchmark
  binaries too when present; `build.sh --test` runs both new gates.

**Gate:** `osl_frontend_smoke`, `osl_ir_smoke`, `osl_surface_smoke`,
`osl_shader_plan_smoke`, `osl_closure_smoke`, and the library/render smoke tests
all green; `otool -L` shows no OSL/LLVM library; source tree contains no
`oslc` process call.

---

## 5.1 F8 - Functional node graphs on the Metal GPU

**Status:** follow-on after F7. This is where the Host noodle references
(`*.noodle.jpg`) become real graphs: Script nodes feed native math, ramps,
mixers and BSDFs, and the whole graph evaluates on the Metal transport.

F8 is not a second renderer. It reuses:

- the source front end from F0-F7 for every `Script` node;
- the existing `ir::Module` + MSL emitter for pattern and surface programs;
- the existing closure packet and integrator for BSDF outputs;
- the existing plan/cache/transport and live-restart path.

No CPU shading fallback is introduced. The CPU oracle remains test-only.

### F8a - Graph vocabulary and plan lowering

Add the node kinds the reference graphs actually use, with real ports and plan
semantics:

| Group | Nodes | Notes |
|---|---|---|
| Coordinates | `TextureCoordinate`, `Mapping`, `DirectionInput` | Generated/Normal/UV/Object/Camera/Window/Reflection outputs; translation/rotation/scale and min/max mapping |
| Values | `Density`, `Value`, `Relay` | Scalar constants, named values, and typed pass-throughs used as graph inputs |
| Math | `Add`, `Subtract`, `Multiply`, `Divide`, `Maximum`, `Minimum`, `Mix` | Scalar/vector/colour, clamp/invert/fac where the reference uses them |
| Ramp | `ColorRamp` | Constant/linear/ease/B-spline interpolation, authored stops, alpha output |
| Bump | `Bump` | Strength/distance/height input, normal output; derivatives come from the hit payload |
| BSDF | `DiffuseBSDF`, `VelvetBSDF`, `GlossyBSDF` | Native closures feeding the existing closure packet (not a new integrator) |
| Combine | `MixShader`, `MaterialOutput` | Shader-tree/closure combination and the final surface/volume/displacement outputs |

Every node is honest: an unimplemented input, interpolation mode or output is
`enabled="false"` with a reason. No decorative controls.

**Status 2026-11-15:** the vocabulary is registered in the graph model
(`nodegraph::graph_vocabulary`, 20 kinds) with its group, layout family and the
phase that unlocks each one. The Values and Math slice has real plan semantics:
`Value`/`Density` are scalar sources, `Relay` is a typed pass-through, and
`Add`, `Subtract`, `Multiply`, `Divide`, `Maximum`, `Minimum`, `Mix` fold to a
number at plan time (`resolve_scalar_node`), so they are wireable and feed
scalar inputs such as `RoundEdges.radius`. The other 10 kinds stay out of the
closed port table, so no unimplemented kind is wireable; `osl_graph_smoke` pins
both the vocabulary and the implemented/refused split, including a loud refusal
when a pattern-valued node is wired into a scalar input. Coordinates and
Ramp/Bump are the next slice.

### F8b - Pattern outputs, shader groups, and connections

- Reflect `OslShader` pattern outputs at node-instantiation time so the graph
  exposes real output ports (name, type, component count, int flag).
- Wire pattern outputs into graph inputs with the same explicit conversion
  rules as OSL (`int`/`float`, `float`/`color`, `point`/`vector`/`normal`) and
  named refusals for unsafe combinations.
- Implement shader groups/`connect`: a graph is a typed DAG of pattern values
  feeding one or more BSDFs, then `MixShader`/`MaterialOutput`.
- Thread the pattern dispatch through the transport texture table, including
  textured pattern programs (today a probe-only refusal).
- Keep the plan deterministic and content-addressed: graph hash + program
  hashes + parameter values are the cache key.

### F8c - Metal GPU evaluation

- Add the pattern `osl_link_<hash>` call to the real transport path (not only
  the GPU probe), through the existing `MTLVisibleFunctionTable`.
- Compile the graph to MSL with one entry per material/group; keep the
  per-program visible functions rather than recompiling the transport.
- Bump/normal evaluation uses the existing `OslHit` differential lanes
  (`dPdx`/`dPdy`/`dPdu`/`dPdv`); no host-side texture fetch.
- BSDF outputs populate the existing closure packet; `MixShader` maps to the
  existing closure mixture rules and named refusals.
- Cache the compiled `MTLLibrary`/pipeline by graph+program hash; a parameter
  edit restarts the live render through the normal fingerprint path.
- `gpu_parity` covers the new graphs against the CPU oracle; image goldens run
  on Metal only.

### F8d - Node UI, Add Node, and library integration

- Add Node picker in the Teto node graph: searchable, categorised, vertical
  scrollbar; groups for native nodes, OSL library scripts, and material
  presets. Picking creates a real node through the command path (not a
  placeholder).
- Wire, disconnect, rewire, duplicate, delete, and edit parameters on the
  canvas; selection and undo follow the existing scene commands.
- `library/osl` entries become functional scripts with reflected parameters
  and outputs; `Integrations` lists them with honest role/status.
- The `.bcm`/`*.noodle.jpg` files are reference material for chain presets,
  not a runtime dependency. A preset may be authored from them, but the app
  never parses Host files to guess semantics.
- The node graph persists in the document; reopening a scene restores the
  graph and recompiles from the cached source/program hashes.

### F8 acceptance: the MAGaborCloth reference

The first end-to-end target is the attached noodle:

```
TextureCoordinate
  -> Mapping
  -> DirectionInput
  -> Script (MAGaborNoise, anisotropic, bandwidth, impulses)  x2
  -> Add / Maximum -> Density
  -> ColorRamp (B-spline) -> Mix
  -> Bump + DiffuseBSDF / VelvetBSDF / GlossyBSDF
  -> MixShader -> MaterialOutput
```

Acceptance means:

- the graph is buildable through Add Node and wireable on the canvas;
- both Script nodes compile from `.osl` with the front end;
- the ramp/mix/bump/BSDF chain evaluates per hit on the Metal GPU;
- the rendered result matches the reference graph's intent, with parameter
  edits visible in the live render;
- the same path works for the other library noodles (`SAMandelbrot`,
  `ElJuliaSets`, `MAChainmail`, ...);
- no CPU shading fallback and no `oslc`/LLVM.

**F8 gates:** `osl_graph_smoke` (graph model/lowering/type checks), extended
`nodegraph_smoke` (ports/connect/replace/cycle), `node_catalog_smoke`
(catalog and Integrations entries), `gpu_parity` new graph cases, `render_smoke`
goldens, and the existing OSL suites from F0-F7.

### F8 sequencing

| Slice | Depends on | Deliverable |
|---|---|---|
| F8a | F5, F6 | Native graph vocabulary and plan lowering |
| F8b | F5, F8a | Pattern outputs, shader groups, transport texture table |
| F8c | F8b | Metal transport evaluation, cache, parity |
| F8d | F8a, F8b | Add Node UI, wiring, persistence, library presets |
| F8 close | F8a-F8d | MAGaborCloth reference graph and full library matrix |

F8a can start once pattern outputs are reflected (F5/F6); F8d can proceed in
parallel with F8c once the graph model is stable.

---

## 6. Acceptance matrix for `library/osl`

The matrix is the honest completion target for F5/F7. "Lower" means the
front end produces IR and the existing emitter produces MSL; it does not mean a
material consumes a pattern output. Pattern consumption and the full noodle
graphs are F8, and each shader's F8 outcome is listed in section 5.1.

| Shader | Key language features | Phase | Expected outcome |
|---|---|---|---|
| `SAMandelbrot.osl` | `while`, int/float, `mod`, output float | F3a | Lower (landed) |
| `MRMandelbrot.osl` | `for`, bool, output float | F3a | Lower (landed) |
| `MABarbWire.osl` | user function, `if`, outputs | F3b | Lower (landed) |
| `MAChainLink.osl` | user function, `if`, outputs | F3b | Lower (landed) |
| `MAChainmail.osl` | functions, arrays, bool, outputs | F3 | Lowered (landed) |
| `ElJuliaSets.osl` | `do`/`while`, arrays, vector math, outputs | F3 | Lowered (landed) |
| `ChPatterns.osl` | `node_texture.h`, output formals, string locals, generic noise, `voronoi`, many outputs | F3/F4c | Lower or named include/builtin refusal (refuses at the string local, `sema/unsupported-type` `108:22`) |
| `MAGaborNoise.osl` | gabor noise, string options | F4b | Lowered (landed) |
| `TDcell_noise.osl` | string-selected cell noise, `color("hsv")`, `smoothstep` | F4b/F4c | Lowered (landed) |
| `LGVeinedMarble.osl` | closure output, noise, macro; its `transform("shader", ...)` is a named F4c space refusal | F5 | Lower or named closure/space refusal |
| `MAWoodGrain.osl` | `surface`, functions, vector math, noise, closure | F5 | Lower or named closure refusal |

F0-F7 make the script nodes themselves compilable. Pattern-output consumption,
`Mapping`, `ColorRamp`, shader groups, node creation, and the full Host noodle
chains are **F8** (section 5.1), not part of the front-end phases. F8 reuses the
same compiler and transport; it is not a second shading path.

### 6.1 User OSL repository corpus

The user maintains an external OSL shader repository (22 `.osl` files: Spectral,
Cycles, Mandelbrot/pattern shaders, diffraction-grating scripts). It is the
intended material source for teto, but it lives outside this repository and is
therefore not a commit-time gate. The F1 manual probe result is:

- 22 of 22 parse. `Obj-Color.osl` and
  `Spectral_OSL_Texture_Splatting_1.0.osl` include Spectral's
  `spectral-oslintrin.h`; the front end resolves a named built-in shim instead
  of dropping the include.
- Every callable name in that header is classified by
  `src/osl/frontend/spectral_intrinsics.{h,cpp}`, so no call can be dropped or
  approximated silently:
  - `_time` lowers to the OSL `time` global (F4);
  - `_safediv` lowers to guarded division (F2);
  - `_loadattributef`/`_loadattributev` lower to the `getattribute` path (F4);
  - `_evaluateDelayed`/`_evaluateDelayedP` stay named refusals until F8 adds a
    node-graph texture input; rewriting them to `texture()` is not
    semantically equivalent (delayed UV/projection state and subframe
    behaviour live in the Spectral node);
  - spectral, volume/SDF, baking, debug, meshlet, and Spectral render-state
    intrinsics stay named refusals, each with its reason in the table.
- `tests/osl/fixtures/frontend/spectral_probe.osl` pins the shim, `_SDFDEF`,
  `_construct_sdf`, and an `_evaluateDelayed` call reaching the AST by name.

Parsing is not lowering: the corpus is a future material source, and each file
still has to lower or fail with a named reason in F2-F8. It must never be
accepted by dropping includes, macros, or unsupported parameters.

---

## 7. Tests and gates

| Gate | What it pins |
|---|---|
| `osl_frontend_smoke` | Preprocessor/lexer/parser/sema diagnostics, IR shape, MSL output for source fixtures, and the closed 11-shader library matrix |
| `osl_frontend_fuzz` | Truncation/mutation/pathological-nesting totality: compile or a located code, deterministic on replay |
| `osl_frontend_bench --check` | Library compile/MSL timings, 9/2 classification, stable and collision-free F6 cache tokens |
| `osl_ir_smoke` | Existing IR contract and legacy `.oso` path unchanged |
| `osl_surface_smoke` | Surface lowering and GPU parity for source fixtures |
| `osl_noise_smoke` | Noise builtins from source |
| `osl_texture_smoke` | Texture/environment/texture3d bindings from source |
| `osl_stdlib_smoke` (P3a) | 66-row OSL stdlib conformance: every row compiles through source → IR → MSL or carries a pinned named refusal |
| `osl_conformance_smoke` (P3b–P3d) | 26-key shading context, 22-row texture/UV and 62-row procedural reference tables; statuses, reference-only flags and the `osl --selftest` report contract |
| `osl_closure_smoke` | Closure packet/A BI and transport parity from source |
| `osl_shader_plan_smoke` | `OslShader` plan reflection/parameter packing from `.osl` |
| `node_catalog_smoke` / library smoke | Library OSL entries and source-kind scanning |
| `osl_graph_smoke` (F8) | Graph vocabulary, pattern output ports, typed connections, cycles, shader groups, cache identity |
| `nodegraph_smoke` (F8) | New node ports, connect/replace/unlink, group/mix/material-output rules |
| `gpu_parity` (F8) | Pattern-output graphs, ramp/mix/bump/BSDF chains, closure mixture, Metal/CPU parity |
| `render_smoke` (F8) | MAGaborCloth reference graph and the library noodle goldens |
| no-LLVM guard | Link line, `otool -L`, and source scan for `oslc` process use |

Golden policy:

- New `.osl` fixtures get committed AST/IR/MSL snapshots.
- Existing `.oso` fixtures remain the regression baseline for the legacy path.
- No gate depends on `oslc` being installed.

---

## 8. Risks and mitigations

| Risk | Mitigation |
|---|---|
| OSL is a full C-like language; scope creep | Phase coverage table and explicit refusals; no construct without a gate |
| Semantic drift from OSL | Pin language version 11503; follow the 1.15.3 language documentation; maintain a behavior table in this doc as cases land |
| Preprocessor complexity | Support only includes, macros, and conditionals; refuse the rest by name |
| Emitter expects `.oso` conventions | Lowering contract in §3 plus IR-shape tests; reuse exact opcode strings |
| Arrays/structs/swizzles are error-prone | Land them with small focused fixtures before library shaders |
| Missing `node_texture.h`/legacy functions | Built-in declaration shim or named refusal; never drop an include silently |
| Closure role ambiguity | Infer from declaration, verify authored `role`, refuse disagreement |
| Cache collisions | Include front-end version, source hash, and include hashes in the key |
| Clean-room concern | Use only the language docs and `stdosl.h` declarations; no `liboslcomp` source |
| F8 graph semantic drift | Freeze graph rules in `osl_graph_smoke`; one lowering per node; no dual CPU/GPU paths |
| F8 pattern/BSDF type mismatches | Explicit conversion table, named refusals, and per-node tests before wiring the reference graph |
| F8 GPU divergence/latency | Pattern dispatch through the existing visible-function table; measure cache-hit and graph compile cost before claiming interactive |
| F8 UI scope creep | Add Node/wiring lands as a thin command surface over the tested graph model; presets are data, not special cases |

---

## 9. Boundaries

- No LLVM, OSL runtime, `liboslcomp`, `liboslexec`, or `oslc` process in the
  app, CLI, tests, or build.
- No `.oso` writer in this plan; the front end feeds the existing IR directly.
- No new Metal backend, closure model, or transport ABI.
- F0-F7: no shader groups, pattern-output consumption, `Mapping`, `ColorRamp`,
  or node creation UI. F8 owns those explicitly.
- F8: no second integrator, no CPU shading fallback, no Host-file parsing at
  runtime, no duplicated node semantics between the renderer and the app.
- No copy of OSL compiler implementation code.

---

## 10. Open decisions for confirmation

1. **Keep the `.oso` path?** Recommended: yes, for committed fixtures and
   imported bytecode. It is not a dependency on `oslc`.
2. **Front-end location?** Recommended: C++ under `src/osl/frontend/`, beside
   the existing compiler, because the emitter and plan live there.
3. **First milestone?** Recommended: F0-F2 (contract, parser, straight-line
   math), then review before starting F3.
4. **`node_texture.h` policy?** Recommended: built-in declaration shim for the
   names `ChPatterns.osl` uses, or a named refusal in F4; no silent include
   drop.
5. **Role source of truth?** Recommended: declaration inference, checked
   against the authored `role` channel.
6. **Is an optional author-time `oslc` differential test acceptable?**
   Recommended: no. Gates stay independent of `oslc`; snapshots and GPU parity
   are the oracle.
7. **F8 ownership?** Recommended: keep the graph model and node semantics in
   `design/65` (compiler-adjacent), and let `design/45`/`design/46` own the
   Add Node UI, catalog presentation, and shader-tree integration. One graph
   model, two views.
8. **F8 node creation scope?** Recommended: F8d includes real creation/wiring
   through commands (the earlier list-only picker is a stepping stone, not the
   destination). The first enabled reference chain is MAGaborCloth.
9. **Graph persistence?** Recommended: the graph is document data in the teto
   scene, with stable node ids and links; compiled programs remain cache, not
   document state.
