# 60 — Film-slot model (F1)

**Status:** landed 2026-11-03. Pure host-side contract: no kernel binding
change, no four-file bump, `gpu_parity` must stay green.

**Q:** carved film allocation names every target in one call (`beautySize,
deepSize, deepBinsSize, deepCountsSize, cryptomatteSize, photonvoteSize` —
`the external observation archive (10)` §2; `WHAT-HAPPENS-TO-FILM.md` §1). teto currently
allocates the beauty film + optional AOV passes without a shared layout that
later slots (deep, cryptomatte, photon votes — TODO F2/F-file work) can
adopt without re-plumbing.

## Contract

1. **One layout function.** `compute_film_layout(width, height, aov_mask)`
   (`include/tetopath/film_layout.h`, pure portable C++) returns the
   generation's slot table in the carved order `beauty, aov:normal,
   aov:depth, aov:material, aov:albedo, deep, deep_bins, deep_counts,
   cryptomatte, photonvote`. Beauty is always present (3×fp32 per pixel);
   an AOV slot is present iff its `kAovBit*` is in the mask (components
   match `AovBuffers`: normal/albedo 3, depth/material 1, fp32).
2. **Declared-absent slots exist by name** with `bytes = 0` and
   `present = false`: `deep`, `deep_bins`, `deep_counts`, `cryptomatte`,
   `photonvote`. This is the honesty surface: F2 (photon votes into the film)
   and deep/cryptomatte work adopt these names; nothing invents new ones.
   Photon votes today live in the LT2 side ring (`docs/design/58` §2), not in
   the film; the slot stays empty until F2.
3. **Stats report.** `RenderStats` grows two additive fields:
   `film_slots` (the compact `name=bytes` summary string) and
   `film_present_bytes`. The supervisor fills them in `finalize_stats` from
   the generation's actual `stats.width/height` + `stats.aov_mask`, so the
   report describes what the transport really covered, and the
   `publish.stats` line gains `film-bytes=`. No image change.
4. **No allocation contract change.** The transport's film and AOV
   allocations are unchanged; the layout is a *model + report* of them. When
   a slot becomes real (F2, deep, cryptomatte), this design page is amended
   and the transport moves to allocating through the same function.
5. **Gates.** `film_layout_smoke` pins the slot order, the byte arithmetic,
   the lookup helper, and the summary format verbatim for the canonical
   640×360 mask-0/all cases; zero AOV rows and exact string equality. The
   `supervisor_smoke` stats rows still pass with the new additive fields and
   `gpu_parity`/golden images are untouched (host-only change).

**F3 amendment (2026-11-03):** the layout describes the **output/published
film**, not the transport accumulation buffer. With
`RenderOptions::film_scale ∈ {1,2,4}` the beauty and AOV accumulators live at
`width*scale × height*scale` and are box-resolved into the output extent before
this layout is reported. `RenderStats::internal_width/internal_height/
film_scale` name the internal extent; `film_slots`/`film_present_bytes` keep
using `width/height` (the output film the caller receives). F6 (2026-11-04)
reports both extents explicitly:
`RenderStats::internalFilmResolution()` plus
`SupervisorStatus::internal_width/internal_height/film_scale`.

**Known follow-ups riding on this layout:** F2 (per-pixel photon-vote film
slot replacing the 262,144-slot LT2 ring), the deep/EXR file contract
(TODO R9's deferred half), cryptomatte imaging. Each amends this page.

**F5 adoption (2026-11-04):** `denoise_film.h` walks this exact slot order to
build the denoiser's AOV-shaped `ChannelsOffset` table
(`beauty@0:3f`, then the present AOV rows). It is a second pure model over the
same layout, not a new allocation; `denoise_film_smoke` pins the offsets and
the `guides=auto/on/off` A/B policy. No slot or byte budget changes.
