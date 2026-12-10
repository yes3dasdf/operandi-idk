#!/usr/bin/env python3
"""Summarize a tetopath gpu_bench JSONL artifact (OV0, docs/design/34 §7).

Rules:
  * group by fixture + backend + resolution + spp + bounces (plus `config`
    when a later phase adds a traversal variant, and the OV3.5 caustic
    configuration so off/on rows are never compared as one median);
  * require one row per repeat and identical film hashes inside a group;
  * report the median of per-repeat medians, min/max, and spread.
Never compare absolute milliseconds across sessions; use these rows only for
same-session ratios.
"""

import json
import math
import os
import sys
from collections import defaultdict


def median(values):
    values = sorted(values)
    n = len(values)
    if n == 0:
        return 0.0
    if n % 2:
        return values[n // 2]
    return 0.5 * (values[n // 2 - 1] + values[n // 2])


def main(path):
    rows = []
    with open(path, "r", encoding="utf-8") as f:
        for line_no, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            try:
                rows.append(json.loads(line))
            except json.JSONDecodeError as exc:
                print(f"FAIL: {path}:{line_no}: {exc}", file=sys.stderr)
                return 1
    if not rows:
        print(f"FAIL: {path}: no benchmark rows", file=sys.stderr)
        return 1

    groups = defaultdict(list)
    for row in rows:
        key = (
            row.get("fixture", "?"),
            row.get("backend", "?"),
            row.get("config", ""),
            bool(row.get("caustics", False)),
            row.get("caustic_photons", 0),
            row.get("caustic_radius", 0.0),
            row.get("caustic_bounces", 0),
            row.get("width", 0),
            row.get("height", 0),
            row.get("spp", 0),
            row.get("bounces", 0),
            row.get("threadgroup", "auto"),
            row.get("spp_per_pass", 0),
        )
        groups[key].append(row)

    hash_failures = 0
    as_failures = 0
    print(
        f"{'fixture':<24} {'backend':<7} {'config':<6} {'caust':<5} {'tg':<7} "
        f"{'batch':>5} {'res':<10} {'spp':>4} {'depth':>5} {'trav':<5} "
        f"{'median ms':>10} {'min':>8} {'max':>8} {'spread':>7} "
        f"{'c-phot':>8} {'c-radius':>8} {'c-dep':>8} {'c-build':>8} "
        f"{'as ms':>8} {'reuse':>6} {'reps':>4}"
    )
    for key in sorted(groups):
        (fixture, backend, config, caustics, caustic_photons, caustic_radius,
         caustic_bounces, width, height, spp, bounces, threadgroup,
         spp_per_pass) = key
        entries = groups[key]
        medians = [float(r.get("ms_median", 0.0)) for r in entries]
        mins = [float(r.get("ms_min", 0.0)) for r in entries]
        maxs = [float(r.get("ms_max", 0.0)) for r in entries]
        overall = median(medians)
        lo = min(mins)
        hi = max(maxs)
        spread = 100.0 * (hi - lo) / overall if overall > 0.0 else 0.0
        hashes = {r.get("hash", "") for r in entries}
        # OV3.5: report the caustic photon-map statistics honestly. Deposits and
        # build time are medians over repeats; off rows have no map at all, so
        # those cells stay blank rather than echoing the unused request count.
        deposit_values = sorted(
            {int(r.get("caustic_deposited", 0)) for r in entries}
        )
        deposits = int(median(deposit_values)) if caustics else "-"
        c_build_ms = (
            median([float(r.get("caustic_build_ms", 0.0)) for r in entries])
            if caustics else 0.0
        )
        c_build_text = f"{c_build_ms:>8.3f}" if caustics else f"{'-':>8}"
        photons_text = f"{caustic_photons:>8}" if caustics else f"{'-':>8}"
        radius_text = f"{caustic_radius:>8.4f}" if caustics else f"{'-':>8}"
        if len(hashes) > 1:
            if caustics:
                # doc 36 §5.5: the Metal linked-list insertion order is
                # nondeterministic, so a caustic-on film hash may differ at the
                # bit level. The map itself must still land the same deposits;
                # software is the determinism gate.
                if len(deposit_values) > 1:
                    hash_failures += 1
                    print(
                        f"FAIL: {fixture}/{backend}/"
                        f"caustics=on/{threadgroup}: caustic deposits vary "
                        f"across repeats: {deposit_values}",
                        file=sys.stderr,
                    )
                else:
                    print(
                        f"WARN: {fixture}/{backend}/caustics=on/{threadgroup}: "
                        f"{len(hashes)} film hashes across repeats "
                        f"(Metal insertion order); {deposit_values[0]} deposits "
                        f"match",
                        file=sys.stderr,
                    )
            else:
                hash_failures += 1
                print(
                    f"FAIL: {fixture}/{backend}/{config}/"
                    f"caustics={'on' if caustics else 'off'}/{threadgroup}/"
                    f"batch{spp_per_pass}: {len(hashes)} film hashes across "
                    f"repeats: {sorted(hashes)}",
                    file=sys.stderr,
                )
        # OV1: a group that actually traversed on hardware must report whether
        # the retained primitive acceleration structure was reused. The
        # benchmark protocol prewarms before measuring, so a steady-state row
        # is expected to be reused with a zero build time; a nonzero build in
        # every row means the cache key is unstable. Scenes without triangles
        # legitimately report traversal "sw" even when `--traverse hw` was
        # requested, because there is nothing to accelerate.
        as_ms = median([float(r.get("as_build_ms", 0.0)) for r in entries])
        reused = sum(1 for r in entries if r.get("as_reused"))
        reuse = f"{reused}/{len(entries)}"
        trav = ",".join(sorted({r.get("traversal", "?") for r in entries}))
        hw_group = backend == "metal" and any(
            r.get("traversal") == "hw" for r in entries
        )
        if hw_group:
            if reused == 0:
                as_failures += 1
                print(
                    f"FAIL: {fixture}/hw: acceleration structure was never "
                    f"reused across {len(entries)} repeats",
                    file=sys.stderr,
                )
            if as_ms > 0.0:
                print(
                    f"WARN: {fixture}/hw: median AS build {as_ms:.3f} ms "
                    f"(geometry changed between repeats?)",
                    file=sys.stderr,
                )
        print(
            f"{fixture:<24} {backend:<7} {config:<6} "
            f"{'on' if caustics else 'off':<5} {threadgroup:<7} "
            f"{spp_per_pass:>5} {str(width) + 'x' + str(height):<10} "
            f"{spp:>4} {bounces:>5} {trav:<5} {overall:>10.3f} {lo:>8.3f} "
            f"{hi:>8.3f} {spread:>6.1f}% {photons_text} {radius_text} "
            f"{deposits:>8} {c_build_text} "
            f"{as_ms:>8.3f} {reuse:>6} {len(entries):>4}"
        )

    if hash_failures:
        print(
            f"FAIL: {hash_failures} group(s) failed the hash check",
            file=sys.stderr,
        )
    if as_failures:
        print(
            f"FAIL: {as_failures} hardware group(s) never reused the AS",
            file=sys.stderr,
        )
    if hash_failures or as_failures:
        return 1
    # The harness runs one unmeasured clock-state prewarm pass per fixture
    # before the measured matrix, so the measured rows carry prewarm_runs=0 by
    # construction. Report the protocol from meta.json when it is present
    # instead of pretending the rows recorded it.
    in_process = sum(1 for r in rows if r.get("prewarm_runs", 0) > 0)
    prewarm = f"{in_process} rows with an in-process prewarm"
    meta_path = os.path.join(os.path.dirname(os.path.abspath(path)), "meta.json")
    try:
        with open(meta_path, "r", encoding="utf-8") as f:
            meta = json.load(f)
    except (OSError, json.JSONDecodeError):
        meta = None
    if meta:
        prewarm = (
            f"external prewarm {meta.get('prewarm_ms', '?')} ms at "
            f"{meta.get('prewarm_res', '?')}/{meta.get('prewarm_spp', '?')} spp"
        )
    print(f"\n{len(rows)} rows, {len(groups)} groups, {prewarm}")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("usage: gpu_bench_summary.py <raw.jsonl>", file=sys.stderr)
        raise SystemExit(2)
    raise SystemExit(main(sys.argv[1]))
