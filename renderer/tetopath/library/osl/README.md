# library/osl — opt-in OSL source acceptance matrix

These 11 shaders are the in-repo acceptance set for the source front end
(`docs/design/65`). They are authored OSL, not OSL bytecode: the front end
preprocesses, parses, and lowers them directly to `osl::ir::Module`, then the
existing MSL emitter/plan/transport path takes over. No `oslc`, LLVM, or
`libosl` is involved, and no sibling `.oso` is required.

The corpus is opt-in because it lives outside the default MaterialX/library
scan. The gates read the files in place, so changing a shader also updates the
matrix it is tested against.

## Classification (F7, 2026-11-15)

| Shader | Result | Exact outcome |
|---|---|---|
| `ChPatterns/ChPatterns.osl` | named refusal | `sema/unsupported-type` at `108:22` (string local) |
| `ElJuliaSets/ElJuliaSets.osl` | lowers | pattern role, MSL emitted |
| `LGVeinedMarble/LGVeinedMarble.osl` | named refusal | `lower/closure-default-not-in-f5` at `51:37` |
| `MABarbWire/MABarbWire.osl` | lowers | pattern role, MSL emitted |
| `MAChainLink/MAChainLink.osl` | lowers | pattern role, MSL emitted |
| `MAChainmail/MAChainmail.osl` | lowers | pattern role, MSL emitted |
| `MAGaborCloth/MAGaborNoise.osl` | lowers | pattern role, MSL emitted |
| `MAWoodGrain/MAWoodGrain.osl` | lowers | pattern role, MSL emitted |
| `MRMandelbrot/MRMandelbrot.osl` | lowers | pattern role, MSL emitted |
| `SAMandelbrot/SAMandelbrot.osl` | lowers | pattern role, MSL emitted |
| `TDcell_noise/TDcell_noise.osl` | lowers | pattern role, MSL emitted |

The matrix is **9 lowering / 2 named refusals**. The two refusals are honest
phase boundaries, not silent fallbacks:

- `ChPatterns` uses a `string` local (`nType`), then generic noise, `voronoi`,
  and `shader` space; string locals are outside the F3c subset, so the shader
  refuses at `108:22`. Its output formals themselves now lower (F3b follow-up).
- `LGVeinedMarble` has a closure-valued parameter default; closure defaults are
  refused by name (F5).

## Gates

```sh
./build.sh --test                       # smoke + fuzz + benchmark check
./build/osl_frontend_smoke              # closed matrix and all source features
./build/osl_frontend_fuzz               # truncation/mutation robustness
./build/osl_frontend_bench              # timings; --check gates identity
```

`osl_frontend_bench --check` prints cold front-end and MSL-emit timings and the
F6 cache identity for each shader: the same bytes must produce the same
16-hex `source_cache_token`, distinct shaders must not collide, and the 9
lowering programs must replay their token. There is no persistent front-end
cache; the report exists so the downstream GPU cache decision is explicit.

## Adding or promoting a shader

Add the file here and update, in the same change:

1. the classification table above;
2. `tests/osl_frontend_smoke.cpp` (`check_library_sources`);
3. `tests/osl_frontend_bench.cpp` (`kLibrary`);
4. the `design/65` F7 matrix and, if a refusal disappears, the diagnostics
   catalogue (`docs/design/68`).

A shader may only appear as `lowers` when it produces an `ir::Module`, emits
MSL, and passes the existing plan/transport gates. Otherwise it stays a named
refusal with the exact diagnostic code and location.

## License

These shaders are third-party works collected from
[sambler/osl-shaders](https://github.com/sambler/osl-shaders) and keep their
original copyright headers. Where a file states a license it is CC-BY-SA
(`SAMandelbrot` is BSD). They are not covered by tetopath's GPL-3.0 license;
see [THIRD_PARTY.md](../../THIRD_PARTY.md).
