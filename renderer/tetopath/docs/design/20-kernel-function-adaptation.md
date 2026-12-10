# 20 — Adapting kernel functions from the CSV evidence

**Status:** working method landed through the first shader family seam,
2026-10-28. The adaptation table is the decision record; the implementation is
now a native-MSL metallib for both entries (`render_sample`, `resolve_film`),
and the transitional GLSL → SPIR-V → MSL seam is archived under `archive/spv/`
(see `21-kernel-shader-load.md`). No vendor kernel
bytes, names, or hashes enter `docs/` or `src/`.
**Sources:** `the analysis workspace/analysis/kernels/kernel_families.csv`,
`kernel_reflection.csv`, `kernel-catalog.csv`,
`kernel-ledger.csv`, `metallib-ledger.csv`;
`the analysis workspace/KERNELS.md`; `the external observation archive (01-kernel-archive.md)`;
`the external observation archive (03-kernel-contract.md)`; `../architecture/05-render-core.md`;
`03-kernelplan.md`. Subject build `extra/701/64`, archive `2.6.3.1`.
**Scope:** Metal families only. The CUDA ELF and its two CSVs are explicitly
**out of scope for now** and are not used by this method.

This page is the bridge between the kernel CSVs and the frozen GPU contract in
`03-kernelplan.md`. It answers one question per family: *what may tetopath
adapt, what must it refuse, and which test proves the adaptation?* It is
structure-level work only: counts, family/role metadata, reflection
vocabulary, and launch shape. Kernel bytes, disassembly, hashes, and vendor
identifier tables stay in `the analysis workspace` and never enter `docs/` or `src/`.

## 1. The CSV set and what each column means

All five files are generated from the same archive walk, so they agree with
each other. Join keys are shown in the last column.

| CSV | Grain | Columns | Join / use |
|---|---|---|---|
| `kernel_families.csv` | one row per build family | `family`, `kernel_names`, `metallib_instances`, `metallib_types`, `min_size`, `median_size`, `max_size` | start here; `family` is an opaque build label |
| `kernel_reflection.csv` | one representative kernel per family | `family`, `kernel`, `metallib_offset`, `size`, `type`, `reflection_strings` | `family` → token list; **one** row per family, not per variant |
| `kernel-catalog.csv` | one row per unique kernel name | `kernel_name`, `occurrences`, `metallib_types`, `versions`, `distinct_hashes`, `first_metallib_offset` | `kernel_name`; answers "how many variants?" |
| `kernel-ledger.csv` | one row per table-of-contents entry | `metallib_index`, `metallib_offset`, `metallib_size`, `type`, `kernel_index`, `kernel_name`, `hash`, `version_hex`, `version` | the full inventory (52,867 rows) |
| `metallib-ledger.csv` | one row per embedded metallib | `index`, `file_offset`, `size`, `type`, `kernel_count`, `kernels` | `index` → `metallib_index`; groups entry points by library |

Observed totals (all five files agree):

| Quantity | Count |
|---|---:|
| Embedded metallibs | 10,851 |
| `MH_GPU_EXECUTE` metallibs | 10,401 |
| `MH_GPU_DYLIB` metallibs | 450 |
| Kernel entries | 52,867 |
| `MH_GPU_EXECUTE` entries | 11,217 |
| `MH_GPU_DYLIB` entries | 41,650 |
| Unique kernel names | 317 |
| `MH_GPU_EXECUTE` names | 224 |
| `MH_GPU_DYLIB` names | 93 |
| Versions present | `2.6.3.1` only |

Variant multiplicity is not uniform. Counted from
`kernel-catalog.csv`:

| Names | Occurrences each | Total entries |
|---:|---:|---:|
| 207 | 50 | 10,350 |
| 91 | 450 | 40,950 |
| 17 | 51 | 867 |
| 2 | 350 | 700 |

The 17 names at 51 are the intersection library; the 91 at 450 are the
OSL/Procedural helper dylibs; two helper names occur 350 times. The 50-per-name
matrix covers the execute families. **No row carries a variant tag** — only a
distinct hash and a size.

## 2. Honesty limits of this evidence

Before adapting anything, accept what the CSV cannot tell us:

1. **No argument structs.** `reflection_strings` is a flat token list of
   reflected names and a few type spellings. It shows *that* a buffer exists
   and what it is called, not its layout, stride, or field order.
2. **No semantics.** Tokens like `mDistance` or `_SampleBuffer` name roles;
   they do not define coordinate space, units, or update order.
3. **No variant meaning.** The 50/51/350/450 multiplicity is a compile-cache
   fact. The archive does not map a hash to a feature set, camera type, or
   material topology.
4. **One representative reflection row per family.** Token counts describe
   that representative, not all 50 variants. A token absent from the CSV may
   still exist in an unparsed variant.
5. **Opaque labels.** The `family` column is a compilation-unit label. It is
   used only to join rows and is never adopted as a tetopath type, mode, or
   API name.
6. **Sizes are not performance data.** `min_size`/`median_size`/`max_size` in
   `kernel_families.csv` are byte bands from the archive, not timings.

Anything that fails one of these limits is marked `deferred` or `rejected`
below rather than guessed.

## 3. Family roles → tetopath seams

Families are keyed here by role plus the `kernel_names`/`metallib_instances`
pair, which uniquely locates the row without reproducing a vendor name table.

| Role | Names / instances | Size band | Reflection signature (paraphrased) | tetopath seam | Decision |
|---|---|---:|---|---|---|
| Transport / sampling | 36 / 1,800 | 79 KB – 2.3 MB | QMC sample, sample/film, Cryptomatte bins, descriptor sets, workgroup ids, optional NRC/light-resample state | `render_sample` (`03-kernelplan.md` §1–2) | **adopt shape**; QMC/NRC deferred |
| Shading / BSDF A | 86 / 4,300 | 6 KB – 321 KB | descriptor sets, instance-acceleration inputs | `Material` + BRDF path in `render_sample` | **adopt as dispatch enum**, not 86 kernels |
| Shading / utility B | 68 / 3,400 | 6.5 KB – 157 KB | read-write `uint` texture, workgroup dispatch | future compute helper | **deferred** |
| Setup / scene upload A | 1 / 50 | 27 KB – 53 KB | camera, shader, node, material, geometry params | host `build_engine_plan` flattening | **adopt as plan-time work** |
| Setup / emit B | 2 / 100 | 30 KB – 543 KB | TLAS, sky CDF, emit data, QMC scramble | plan flatten + `Frame` sky/sun | **adopt fields only** |
| Setup / film C | 2 / 100 | 28 KB – 61 KB | compacted samples, film params, TLAS, volume data | `accum` + `resolve_film` (native MSL) | **adopt film**, volume deferred |
| Workgroup helper | 1 / 50 | 7.6 KB – 29 KB | workgroup ids | none (our dispatch is fixed) | **reject** |
| Dispatch helper (kernel1) | 2 / 100 | 5.9 KB – 19 KB | global + local invocation ids, packed scalar state, descriptor set 0 | none (our workgroup dispatch is fixed) | **reject** |
| Image processing | 9 / 450 | 6 KB – 35 KB | `half` texture-array read/write, global id | host post + texture decode | **defer GPU split** |
| Intersection library | 17 / 867 | 376 KB – 683 KB | distance, barycentrics, primitive/object id, payload, visibility sets, alpha shadows, motion | `Hit` + own BVH | **adopt `Hit` shape**; table deferred |
| OSL/Procedural helpers | 93 / 41,650 | 203 KB – 401 KB | GPU OSL intrinsics, Procedural shader helpers | none | **reject** |

The eight numbered execute rows (`kernel0`–`kernel7`) plus `kernel99` in
`kernel_families.csv` are the same roles above; the CSV label is not a
tetopath concept. `kernel1` is the small dispatch helper that the earlier
five-row draft omitted; it has no tetopath consumer.

## 4. Adaptation workflow

For each family worth adapting, write one adapter record. The sequence is
fixed so a partial adaptation cannot look finished:

1. **Locate the row.** `kernel_families.csv` by role/count, then
   `kernel_catalog.csv` if the question is variant multiplicity.
2. **Read the reflection row.** Copy the token names into the record by role
   (`sample`, `film`, `hit`, `texture`, `dispatch`). Do not infer layout.
3. **Find the consumer.** Does `EnginePlan`/`PlanMaterial`/`Frame` already
   carry the data? If no consumer exists, the adaptation is `deferred` — the
   missing plan field is the blocker, not the kernel.
4. **Choose one of:** `adopt-shape` (same role, our own ABI), `adopt-field`
   (one value moves into an existing struct), `defer`, `reject`.
5. **Freeze both sides.** Update `include/tetopath/...`, the kernel source
   (`src/gpu/kernels.metal`, all entries native MSL), and
   `src/gpu/entries.json` together, with the size `static_assert`s and a
   manifest regeneration.
6. **Add the CPU mirror.** Same struct, same order, `src/core/render.cpp`.
7. **Gate it.** `gpu_parity` plus the owning smoke suite; a no-op or
   flat-input case must stay byte-identical.
8. **Record the decision** in this page's family table, the owning design
   doc, and `PROJECT.md` when the slice lands.

Adapter record template:

```
Family / role:        transport / sampling
CSV row:              36 names, 1,800 instances
Reflection roles:     sample, film, Cryptomatte, descriptor set, dispatch ids
tetopath seam:        render_sample bindings 0/7/10/11/12/13/14
Decision:             adopt-shape (sample/film/dispatch); defer QMC + NRC
Consumer:             EnginePlan.film, Frame, optional AOV buffers
Parity gate:          tests/gpu_parity.cpp, tests/render_smoke.cpp
Honesty note:         no Cryptomatte/NRC/deep buffer in v1
```

## 5. Reflection token → tetopath binding map

Token names are the only per-family contract the CSV exposes, so this table is
the core of the adaptation. It is a role map, not a layout spec.

| Reflection token (role) | Source family role | tetopath analog | Decision |
|---|---|---|---|
| `gl_GlobalInvocationID` | all compute | same idea as the CSV's builtin; `thread_position_in_grid` in MSL | adopt shape |
| `gl_LocalInvocationIndex` / `gl_LocalInvocationID` | transport, setup, workgroup | `thread_index_in_threadgroup` | adopt shape |
| `gl_WorkGroupID` / `gl_NumWorkGroups` | transport, image, workgroup | `threadgroup_position_in_grid`, `threadgroups_per_grid` | adopt shape |
| `_QmcSamples` | transport | future low-discrepancy stream | **defer** (xoroshiro is parity-stable) |
| `_SampleBuffer` / film buffers | transport, film | `accum` (transport binding 7); `samples` + `film` in `resolve_film` (MSL indices 3/2) | **adopt** |
| `_CryptomatteBinBuffer` | transport | none | reject for v1 |
| `spvDescriptorSet*` / `spvDescriptorSetBuffer*` | every execute family | direct `[[buffer(n)]]` indices; the manifest records `(set, binding, msl_index)` and the header is the compile-time copy (`resolve_film` uses set 0, binding == index) | adopt the explicit-binding contract, not the descriptor-set ABI |
| `_Train*`, `_Inference*`, `_NRCFilm*`, `_NRCState` | transport | none | reject (neural/AI) |
| `_LightResample*`, `_DoubleBufferIndices`, `_TraceSetsData` | transport | none | reject for v1 |
| `_LTCState` / `_gFuzzLtcData` | transport | GGX analytic lobe | reject the LTC path |
| `_MeshletVotes`, `_GaussianSplatCloudInstancesData` | transport | none | reject (geometry classes) |
| `_gRmip*`, `_gAtlas*`, `_gRuntimeTextures*` | shading/utility, image | `ImageDesc` (13/10) + tier-1 `ImageTextures` argument buffer (14/11, `texture2d<float>[64]`) | **adopted 2026-10-29 (OV4b)**; GPU mip atlas deferred (mip chain uploaded, LOD deferred) |
| `_gOcioInputLutTextures`, `_gLutSampler`, `_BasisSpectrumPeaksTexture` | shading/utility | host post LUT; no spectral basis | **defer** |
| `texture2d<uint, read_write>` / `texture2d_array<half, ...>` | shading/utility, image | none (no UAV texture path) | defer |
| `mDistance` | intersection | `Hit::t` | **adopt** |
| `mOutU`, `mOutV` | intersection | `Hit::bary` | **adopt** |
| `mOutPrimitiveId`, `mOutObjectId`, `primitiveIndex` | intersection | `Hit::tri` / mesh owner | **adopt** |
| `payload` / `mPayload`, `mAccept` | intersection | closest-hit test and early-out | **adopt shape** |
| `mVisibleTraceSets`, `mAlphaShadows`, `mShadowOpacity` | intersection | none (opaque shadows) | defer with opacity slice |
| `mProjectedTMin` / `mMax` / `mSum`, `mHitsInRange` | intersection | none | reject (motion/projected bounds) |
| `mPreviousGSCloudInstanceId`, `mLod`, `mMipTexObject` | intersection | none | reject (splats / texture-intersection) |

Reading rule: a token is adopted only when a tetopath struct already has a
field for it, or when this page names the slice that will add the field. A
token with neither is `defer`/`reject`, never "wire it and see".

## 6. Variant strategy

The CSV proves 50 specialisations per execute name and 51 per intersection
name, selected by a configuration hash with no readable tag
(`the external observation archive (03-kernel-contract.md)` §3). tetopath does **not** copy this
matrix:

- one metallib with several entry points, compiled by `build.sh` from a single
  native-MSL source;
- behavior differences via an explicit enum/flag (`KernelSettings.mode`,
  material model, feature masks);
- no hash, variant index, or archive offset is ever read at runtime;
- a build-time shader compile is the failure point, not a launch-time lookup.

The only adaptation is the *idea*: shading programs specialise per material
topology. In tetopath that is the `Material.model` enum plus branch-free
feature masks, measured before adding a second compiled variant. The 50/51
counts are the evidence for that decision, not a target. The reflection rows
also show that the reference's programs were SPIR-V-reflected; tetopath adopts
that *explicit binding surface* — named entries, a declared binding table, a
generated manifest, and a compile-time header — without copying the variant
matrix or the Vulkan descriptor-set ABI.

## 7. Worked adaptations

### 7.1 Transport / sampling → `render_sample`

Already the closest match. Adopt the buffer split the reflection row proves:
sample state (`Frame`), output state (`accum`), and optional AOV state
(bindings 10–12) stay separate. The CSV's QMC buffer stays a future sampling
slice; the current xoroshiro stream is what parity is built on. Cryptomatte
and NRC tokens are rejected, not stubbed.

**Gate:** `render_smoke`, `gpu_parity`; progressive vs one-shot equality.

### 7.2 Intersection library → `Hit` / BVH

The token list is the future hardware-RT seam: distance, barycentrics,
primitive/object id, payload, visibility, alpha shadow. tetopath's `Hit`
already carries the first three; the rest are deferred with the slices that
need them (opacity → alpha shadow, motion → motion time). The function-table
split is a performance seam, not a contract change.

**Gate:** `gpu_parity` mesh/BVH cases; a future table path must produce the
same `Hit` for the same ray.

### 7.3 Setup / film families → plan-time work

These are not runtime kernels in tetopath. Camera, material, geometry, sky
CDF, and film compaction all happen in `build_engine_plan` or in `Frame`
setup. The adaptation is to keep the fields explicit and resolved before
dispatch; there is no setup kernel to port.

**Gate:** plan tests (`plan_smoke`/`settings_smoke`) and the plan-hash test.

### 7.4 Image processing → host post

The `half` texture-array read/write signature describes a standalone compute
pass. tetopath's `post.cpp` and texture decode are host-side today. Keep it
that way until a measured need for a GPU image pass appears; do not add a
second GPU entry point for symmetry.

**Gate:** `post_smoke`, `texture_smoke`.

### 7.5 Shading / BSDF families → material model

Do not port 86+68 entry points. Map the *roles* (surface shade, utility
dispatch) onto the existing `Material` model and the landed slices (B3
bump/normal, `../architecture/13-bump-normal-maps.md`). A new shading family is
justified only by a measured cost, not by the archive's count.

**Gate:** `material_smoke`, `gpu_parity` material scenes.

### 7.6 Film resolve → `resolve_film` (native MSL)

The setup/film family's reflection tokens (`_SampleBuffer`, film buffers,
descriptor sets) describe a compacted sample stream plus a resolved film
output. tetopath already had the split — `accum` (transport binding 7) and the
host-side divide — but the divide was host code. The film adaptation makes the
resolve an explicit entry point:

- authored as `resolve_film` in `src/gpu/kernels.metal` (MSL);
- frame 0, `counts` 1, `film` 2, `samples` 3, direct `[[buffer(n)]]` indices;
- compiled into the same metallib as `render_sample`, with a manifest entry
  generated from `src/gpu/entries.json`;
- host dispatches transport then film in one command buffer and reads the
  resolved film instead of dividing `accum`;
- `counts` is a 16-byte dummy when adaptive sampling is off; the `adaptive`
  word in the film frame gates the read.

The entry was first authored in GLSL and cross-compiled from SPIR-V (the
`spvDescriptorSet*` shape the CSV proves); that path is archived under
`archive/spv/`, and the MSL version keeps the same entry name, indices,
workgroup, and 32-byte frame. `resolve_aovs` stays on the host for this slice.

**Gate:** `gpu_parity` (642 checks, including progressive and adaptive),
`shader_contract_smoke`, `adaptive_smoke`; the CPU and GPU film paths must
remain byte-identical at the same sample count.

## 8. Repo integration checklist

When an adaptation lands:

- [ ] add/refresh the adapter record in §3 and §5;
- [ ] update the owning design doc (`03-kernelplan.md` for ABI changes,
      `19-proposed-integrations.md` for material channels);
- [ ] if a new entry point is needed: add it to `src/gpu/kernels.metal`, one
      `entries` record in `src/gpu/entries.json`, and a `BindingSpec` table;
- [ ] update `include/tetopath/shader_contract.h` and the kernel declaration
      together, with matching `static_assert`s;
- [ ] regenerate `build/shader_manifest.json` and let `--check` verify the
      header;
- [ ] keep the CPU mirror (`src/core/render.cpp` or a reference file);
- [ ] extend `gpu_parity` plus the owning smoke suite;
- [ ] update this page's decision column and `PROJECT.md` when the slice is
      actually landed (status changes `deferred` → `adopted`);
- [ ] re-run the importer census if a material channel changes.

Nothing in this page authorises a silent fallback. A missing token, an
unsupported mode, or a variant that was not built is a loud error in
tetopath, exactly as the reference aborts a launch.

## Open questions

- Which transport tokens belong to the base path versus optional NRC/light
  resampling? The reflection row is one flat list with no grouping; the
  `_Train*`/`_NRC*` prefix is the only usable hint.
- Do the 68 utility-B names share one reflection layout, or is the single
  representative row hiding several contracts? Only one row exists.
- Is the 350-occurrence pair a platform split or a feature split? The catalog
  records counts and hashes, not causes.
- Can the intersection token set be expressed as tetopath's `Hit` without
  adding visibility/alpha fields before the opacity slice exists? Deferred
  until N3 (`19-proposed-integrations.md`).
- Should the image-processing family ever become a GPU pass, or is host post
  sufficient at the resolutions tetopath targets? Measurement first.
