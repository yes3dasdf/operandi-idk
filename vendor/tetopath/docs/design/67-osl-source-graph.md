# 67 - OSL source to native node graph seed

**Status:** landed 2026-11-14; divide/relay/locals follow-ups landed
2026-11-15. `src/osl/osl_source_graph.cpp` parses a `.osl` file with the F1
front end and lowers a straight-line numeric scalar body to the native F8a
node families plus the `Divide` and `Relay` scalar families.
`tetopath osl-graph <shader.osl> [-o out.mrx]` exposes it, and
`osl_source_graph_smoke` is the gate.
**Owner:** `src/osl/`. **Consumes:** design/65 F1 (AST) and F8a (scalar nodes).
**Does not:** add a second OSL evaluator, a CPU shading path, or a new shading
model.

This is the first step of F8b that is honest without the pattern transport
table: it proves that the source front end can feed the graph model, using only
node kinds the plan already folds. The rest of F8b (pattern outputs, shader
groups, texture transport) still owns what this seed cannot do.

---

## 0. Chosen reference: appleseed `as_float_mix.osl`

The first shader is the MIT-licensed appleseed node:

```text
<shader-library>/permissive/johnhaddon-appleseed.shaders/float/as_float_mix.osl
```

```osl
shader as_float_mix
(
    float Float1 = 0,
    float Float2 = 0,
    float Factor = 0.5,
    output float FloatOut = 0
)
{
    FloatOut = mix(Float1, Float2, Factor);
}
```

It stands out because it is a real production-library node whose entire body is
exactly one existing F8a node: `mix(a, b, factor)`. There is no semantic guess
between the source and the graph. Its sibling nodes (`as_float_add.osl`,
`as_float_multiply.osl`) exercise the other arithmetic paths with the same
shape. The file is not copied into the repository; the gate authors equivalent
inline sources and the optional probe reads the external tree.

---

## 1. Pipeline

```text
.osl source
  -> existing F1 preprocessor / lexer / parser      (no lowering to IR)
  -> ast::Module + SourceManager
  -> native Scene items + links
  -> existing nodegraph layout / plan scalar resolver
```

The builder runs parse-only (`CompileOptions::lower_to_ir = false`). The MSL
path and `OslShader` plan record are untouched; a shader can be compiled as a
black-box program or reflected as native nodes, but the two representations do
not silently substitute for each other.

---

## 2. Supported slice

| OSL source | Native representation |
|---|---|
| numeric input parameter `float X = 2.0` | `Value` node named `X`, channel `value = 2.0` |
| output parameter assigned a literal | `Value` node named after the output |
| unassigned output parameter with a default | `Value` node carrying its declared default |
| `float x = expr;` | the expression's named node, or a `Value`/`Relay` for literals/aliases |
| `x = expr;` (local reassignment) | a new named node; later reads use the new binding |
| `out = a + b` / `a - b` / `a * b` / `a / b` | `Add` / `Subtract` / `Multiply` / `Divide` with inputs `a`, `b` |
| `out = min(a, b)` / `max(a, b)` | `Minimum` / `Maximum` with inputs `a`, `b` |
| `out = mix(a, b, f)` | `Mix` with inputs `a`, `b`, `factor` |
| `out = in` / `out = local` | `Relay` with input `input` (a real pass-through port, not a math node) |
| nested expressions and numeric casts | recursively lowered; casts are transparent |
| unary `-x` | literal negation, or `Subtract(0, x)` for a node |

The output expression's top node takes the output parameter's name, so
`FloatOut` is the `Mix` node and its `output` channel is the shader output.
Locals take over their created top node the same way (`float x = a + b` is an
`Add` named `x`); a local or output bound directly to another name becomes a
`Relay`, because renaming the source node would change another consumer.
Input parameters that are not used by the body still get a `Value` node; they
remain part of the reflected graph.

Every result is a normal scene document (`tetopath-scene`), so the existing
node editor, layout, dump/parse round-trip, and plan validation all apply
unchanged.

---

## 3. Named refusals

The builder never emits a partial graph. These refuse with
`path:line:column: message`:

- any control flow (`if`, loops, `return`);
- uninitialised locals (the value is undefined in OSL, so the builder will not
  invent zero);
- locals that shadow a parameter or an earlier local;
- compound assignment (`+=`, `-=`, `*=`, `/=`); only `=` is lowered;
- assignments to input parameters or names the body never declared;
- more than one shader declaration per file;
- `volume` and `displacement` shader declarations;
- colour, vector, normal, matrix, string, struct and array parameters or
  locals;
- non-literal parameter defaults (`P`, constructors, named values);
- parameters without an explicit default (the builder will not invent `0`);
- function calls other than `mix`, `min`, `max`;
- expression forms outside the slice (member/index/ternary/init-list).

The match against the existing `OslShader` path is deliberate: those constructs
can still compile through the F1 -> IR -> MSL route, but they are not claimed as
native nodes until each has a typed port and a plan consumer.

---

## 4. Surface

```sh
./build/tetopath osl-graph \
  <shader-library>/permissive/johnhaddon-appleseed.shaders/float/as_float_mix.osl \
  -o /tmp/as_float_mix.mrx
```

`osl_source_graph_smoke` pins:

- the `mix` reference: three `Value` nodes, one `Mix`, three links, defaults;
- arithmetic and nested expressions (`Add`, `Multiply`, `Divide`), `min`/`max`;
- locals (`float x = A + B`, `float x = A; x = B`) and their plan values;
- pass-through outputs and alias locals through `Relay`;
- literal and unassigned outputs;
- plan evaluation through a real material channel (`Mix(0, 10, 0.25) -> 2.5`,
  `Divide(8, 2) -> 4`, relayed local `-> 3`);
- scene dump/parse round-trip;
- every refusal above, with no partial graph left behind.

`cli_smoke` additionally exercises the verb itself: the success path writes a
scene, an unknown option is a usage error (exit 2), and an unsupported call is a
located refusal (exit 1).

Run the optional external probe with:

```sh
./build/osl_source_graph_smoke \
  <shader-library>/permissive/johnhaddon-appleseed.shaders/float/as_float_mix.osl
```

---

## 5. Follow-ups

1. ~~**Relay node:** represent `out = in` and alias assignments without
   inventing a math node.~~ Landed 2026-11-15 (`Relay`, input `input`).
2. ~~**Divide:** add a `Divide` scalar family (vocabulary + plan resolver +
   gate) before lowering `/`; do not fake it with a reciprocal.~~ Landed
   2026-11-15.
3. ~~**Locals:** bind `float x = expr;` to a named but non-parameter node, then
   allow reads.~~ Landed 2026-11-15 for straight-line numeric scalars,
   including simple reassignment; nested functions and block scoping are still
   outside the slice.
4. **Pattern outputs:** reflect `OslShader` pattern outputs onto graph ports and
   wire them with the F8b conversion rules.
5. **Colour/vector arithmetic:** the same expression shapes over `color`,
   `point`, `vector`, `normal`, with per-component links or a packed node port.
6. **Shader groups:** `Script`-style nodes that own a source hash, parameter
   values, and reflected outputs, feeding the F8b transport.

The matrix for the rest of the shader library stays the honest classification
in design/65 section 6: "lower" means F1 -> IR -> MSL, not native graph nodes.
