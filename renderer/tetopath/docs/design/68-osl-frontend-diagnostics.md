# 68 - OSL source front-end diagnostics catalogue

**Status:** landed 2026-11-15 with the F7 hardening slice.
**Owner:** `src/osl/frontend/`.
**Gates:** `osl_frontend_smoke`, `osl_frontend_fuzz`, `osl_frontend_bench
--check`.

This page catalogues the stable diagnostic tags the in-repo OSL source front
end (`design/65`) emits. It is deliberately descriptive: the source files are
the authority, and this page must be updated in the same change that adds,
renames, or removes a tag.

---

## 1. Contract

Every refusal is one `Diagnostic`:

```text
path:line:column: error: message [code]
```

- `code` is the machine tag (`prefix/name`, ASCII lowercase). Tests and plan
  errors match on it, so spelling changes are breaking changes.
- `path:line:column` is the primary location. The source manager clamps offsets
  to the file, so an EOF diagnostic points at the byte just past the last
  character rather than `<unknown>`.
- Errors fail the compile (`CompileResult::ok == false`). Warnings are reported
  but do not fail it. Notes are reserved for follow-up detail.
- No unsupported construct is dropped or approximated. A construct either
  lowers to the existing `ir::Module` contract or stops the compile with one
  of these codes.
- A phase suffix (`-not-in-fNx`) is an honest gate, not a permanent refusal:
  when the phase lands, the code disappears (or becomes a narrower validation
  code) and its tests change with it.

The fuzz gate enforces the mechanical part of the contract: arbitrary source
text must either compile or report at least one error with a non-empty code and
a valid `file:line:column`; a refusal with no diagnostic, or a success that
also reports an error, fails the gate.

---

## 2. Families

| Prefix | Count | Owner | Meaning |
|---|---:|---|---|
| `frontend/` | 1 | `frontend.cpp` | Entry-point/file errors before preprocessing |
| `preprocess/` | 24 | `preprocessor.cpp` | Directives, includes, macros, conditionals |
| `lex/` | 4 | `lexer.cpp` | Tokenization and literal spelling |
| `parse/` | 10 | `parser.cpp` | Grammar, declarations, recursion limits |
| `sema/` | 17 | `lower.cpp` (semantic analysis) | Names, types, arity, storage, control placement |
| `lower/` | 77 | `lower.cpp` | Phase boundaries and unsupported IR constructs |

---

## 3. `frontend/`

| Code | Meaning |
|---|---|
| `frontend/file-not-found` | `compile_osl_file` could not read the path; reported at `1:1` of that path |

## 4. `preprocess/`

| Code | Severity | Meaning |
|---|---|---|
| `preprocess/error-directive` | error | `#error` was reached |
| `preprocess/include-cycle` | error | An include re-entered an active file |
| `preprocess/include-depth` | error | Include nesting exceeded the fixed limit |
| `preprocess/invalid-expression` | error | A conditional or macro expression did not parse |
| `preprocess/line-filename-ignored` | warning | `#line` filename remapping is not implemented; line adjustment still applies |
| `preprocess/macro-argument-count` | error | A function-like macro call has the wrong argument count |
| `preprocess/macro-depth` | error | Macro expansion exceeded the fixed recursion limit |
| `preprocess/malformed-conditional` | error | Malformed `#if`/`#ifdef`/`#ifndef`/`#elif` |
| `preprocess/malformed-define` | error | Malformed `#define` name or parameter list |
| `preprocess/malformed-include` | error | Malformed `#include` spelling |
| `preprocess/malformed-invocation` | error | Malformed macro invocation |
| `preprocess/malformed-line` | error | A directive has trailing or missing tokens |
| `preprocess/malformed-undef` | error | Malformed `#undef` |
| `preprocess/missing-include` | error | The requested include file was not found |
| `preprocess/missing-source` | error | Internal: a registered source file is absent |
| `preprocess/stringize` | error | `#` stringizing is outside the accepted macro subset |
| `preprocess/token-pasting` | error | `##` token pasting is outside the accepted macro subset |
| `preprocess/unknown-directive` | error | Unrecognised `#` directive |
| `preprocess/unmatched-conditional` | error | `#elif`/`#else`/`#endif` without a matching opener |
| `preprocess/unsupported-include` | error | `#include_next` or another unsupported include form |
| `preprocess/unsupported-pragma` | warning | The pragma has no front-end meaning and is ignored loudly |
| `preprocess/unterminated-conditional` | error | `#if` reached EOF without `#endif` |
| `preprocess/variadic-macro` | error | Variadic macro definitions are not accepted |
| `preprocess/warning-directive` | warning | `#warning` was reached |

## 5. `lex/`

| Code | Meaning |
|---|---|
| `lex/invalid-character` | A byte is not part of the OSL token set |
| `lex/invalid-number` | Malformed decimal/hex integer or float exponent |
| `lex/unterminated-comment` | Block comment reached EOF |
| `lex/unterminated-string` | String literal reached EOF or an invalid escape |

## 6. `parse/`

| Code | Meaning |
|---|---|
| `parse/array-size` | Missing, non-integer, or non-positive array size |
| `parse/empty-source` | No declaration at all (including whitespace-only input) |
| `parse/expected-expression` | An expression was required at this token |
| `parse/expected-identifier` | An identifier was required (declarator, member, label) |
| `parse/expected-token` | A specific punctuation token was required |
| `parse/expected-type` | A type was required (declaration, cast, parameter) |
| `parse/expression-depth` | Expression nesting exceeded the F7 recursion guard |
| `parse/multidimensional-array` | More than one `[]` on a declaration |
| `parse/statement-depth` | Statement/block nesting exceeded the F7 recursion guard |
| `parse/unsupported-declaration` | A declaration form outside the accepted grammar |

The two `*-depth` codes were added with F7 after a 4096-deep parenthesis or
block input exposed unbounded parser recursion. The limits are 512 for both
expressions and statements; real shaders, including every library shader, stay
far below them.

## 7. `sema/`

| Code | Meaning |
|---|---|
| `sema/arity-mismatch` | Call argument count does not match the declaration |
| `sema/array-initializer-length` | Initializer list is shorter than the array |
| `sema/array-initializer-too-long` | Initializer list is longer than the array |
| `sema/assignment-to-readonly` | Assignment to a parameter/const/non-writable value |
| `sema/break-outside-loop` | `break`/`continue` outside a loop |
| `sema/default-not-constant` | A parameter default is not a constant expression |
| `sema/index-out-of-range` | Constant array index outside the declared length |
| `sema/no-member` | Unknown struct field |
| `sema/return-missing-value` | Non-void `return` without a value |
| `sema/return-value-in-shader` | Shader body returns a value instead of writing outputs |
| `sema/return-value-in-void-function` | Void function returns a value |
| `sema/struct-initializer-length` | Struct constructor has the wrong field count |
| `sema/type-mismatch` | Assignment/argument/operand types disagree |
| `sema/unknown-function` | No declaration for the called name |
| `sema/unknown-identifier` | Name is not declared in this scope |
| `sema/unknown-type` | Named struct type is not declared |
| `sema/unsupported-type` | Type exists in OSL but is outside the accepted subset |

## 8. `lower/`

### 8.1 Phase boundaries

These codes say "the grammar knows this construct, but the named phase has not
implemented its lowering yet". They are the honest refusals that keep the front
end from silently skipping input.

| Phase | Codes |
|---|---|
| F2 (straight-line) | `lower/constructor-not-in-f2`, `lower/lvalue-not-in-f2`, `lower/member-not-in-f2` |
| F3a (control flow) | `lower/increment-not-in-f3a`, `lower/increment-lvalue-not-in-f3a` |
| F3b (functions) | `lower/function-prototype-not-in-f3b` |
| F3c (aggregates) | `lower/aggregate-not-in-f3c`, `lower/array-default-not-in-f3c`, `lower/formal-type-not-in-f3c`, `lower/output-array-not-in-f3c`, `lower/output-struct-not-in-f3c`, `lower/return-type-not-in-f3c`, `lower/struct-array-not-in-f3c`, `lower/struct-default-not-in-f3c`, `lower/struct-field-not-in-f3c`, `lower/struct-formal-not-in-f3c`, `lower/struct-return-not-in-f3c`, `lower/unsized-array` |
| F4b (noise) | `lower/gabor-option-not-in-f4b`, `lower/generic-noise-not-in-f4b`, `lower/noise-not-in-f4b` |
| F4c (services) | `lower/color-space-not-in-f4c`, `lower/getattribute-form-not-in-f4c`, `lower/getattribute-target-not-in-f4c`, `lower/gettextureinfo-dataname-not-in-f4c`, `lower/gettextureinfo-target-not-in-f4c`, `lower/isconstant-operand-not-in-f4c`, `lower/raytype-not-in-f4c`, `lower/spline-basis-not-in-f4c`, `lower/spline-count-not-in-f4c`, `lower/spline-knots-not-in-f4c`, `lower/spline-not-in-f4c`, `lower/splineinverse-not-in-f4c`, `lower/string-constructor-not-in-f4c`, `lower/texture-derivatives-not-in-f4c`, `lower/texture-filename-not-in-f4c`, `lower/texture-option-not-in-f4c`, `lower/transform-form-not-in-f4c`, `lower/transform-space-not-in-f4c`, `lower/transform-value-not-in-f4c` |
| F5 (closures/roles) | `lower/closure-array-not-in-f5`, `lower/closure-default-not-in-f5`, `lower/closure-distribution-not-in-f5`, `lower/closure-division-not-in-f5`, `lower/closure-not-in-f5`, `lower/closure-operator-not-in-f5`, `lower/closures-not-in-f5`, `lower/role-not-in-f5` |

### 8.2 Validation after the phase exists

| Code | Meaning |
|---|---|
| `lower/closure-dielectric-transmission-not-zero` | The Stage B packet has no transmission tint lane; only zero is transportable |
| `lower/closure-distribution-not-constant` | The microfacet distribution must be a compile-time string |
| `lower/closure-output-ambiguous` | More than one closure output has no precedence rule |
| `lower/gabor-option` | Malformed or ill-typed gabor option (generic form) |
| `lower/getattribute-name-not-constant` | Attribute name must be compile-time |
| `lower/gettextureinfo-dataname-not-constant` | Metadata key must be compile-time |
| `lower/gettextureinfo-name-not-constant` | Image path/name must be compile-time |
| `lower/index-not-constant` | A form that requires a constant index saw a runtime value |
| `lower/isconnected-argument-not-parameter` | `isconnected` only answers for parameters |
| `lower/output-argument-not-lvalue` | An `output` formal's argument is not a writable simple identifier |
| `lower/output-formal-not-in-f3b` | A string output formal has no writable value lane to alias |
| `lower/raytype-name-not-constant` | Ray-type name must be compile-time |
| `lower/raytype-not-an-osl-ray-type` | Name is not one of OSL's ray types |
| `lower/spline-count-not-constant` | Knot count must be compile-time |
| `lower/string-noise-name-not-allowed` | A string-selected noise kind is not valid on this builtin |
| `lower/transform-space-not-constant` | Named space must be compile-time |
| `lower/unknown-noise-type` | Unrecognised noise kind |
| `lower/inline-too-deep` | User-function inlining exceeded the fixed depth |

### 8.3 Shader/interface and structural errors

| Code | Meaning |
|---|---|
| `lower/function-without-body` | A declaration that needs a body has none |
| `lower/nested-shader` | Shader declarations cannot be nested |
| `lower/no-shader` | Translation unit declares no shader |
| `lower/no-shader-body` | Shader declaration has no body |
| `lower/role-mismatch` | Authored role disagrees with the interface inference |
| `lower/unsupported-assignment` | Assignment form outside the lowered set |
| `lower/unsupported-call` | Call form outside the builtin/inline set |
| `lower/unsupported-expression` | Expression kind outside the lowered set |
| `lower/unsupported-operator` | Operator not implemented for these operand types |
| `lower/unsupported-statement` | Statement kind outside the lowered set |
| `lower/init-list-outside-declaration` | Initializer list used as a value |
| `lower/void-call-as-value` | Void call used where a value is required |

---

## 9. Adding a code

1. Pick the narrowest existing family; do not invent a new prefix for one
   construct.
2. Use `-not-in-fNx` only for a real phase boundary. A post-phase validation
   gets a descriptive name instead.
3. Report the exact construct and, where useful, the accepted alternatives in
   the message.
4. Add the tag to this page and a test that pins the code and location.
5. If a code disappears because its phase landed, update `design/65`, this
   page, and every test that named it in the same change.
