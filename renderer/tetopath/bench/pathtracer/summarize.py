#!/usr/bin/env python3
"""Summarize path-tracer benchmark CSV rows (stdlib only).

Usage: ./summarize.py results/bench_1280x720_spp4_b5.csv [validation.csv]

Prints a per-scene table, verifies that every architecture/backend pair that
must render the same image (same scene + backend + seed + spp + bounces + spd +
leaf + threads + tile) has the same image hash, and writes <bench>.summary.csv
with speedups relative to mega/sw.
"""
import csv
import os
import sys


def load(path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def fmt(v, digits=3):
    return f"{float(v):.{digits}f}"


def main():
    if len(sys.argv) < 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    bench_path = sys.argv[1]
    rows = load(bench_path)
    if not rows:
        print("no rows", file=sys.stderr)
        return 1

    scenes = []
    for r in rows:
        if r["scene"] not in scenes:
            scenes.append(r["scene"])

    print(f"device: {rows[0]['device']}")
    print(f"render: {rows[0]['width']}x{rows[0]['height']} "
          f"spp={rows[0]['spp']} bounces={rows[0]['bounces']} "
          f"seed={rows[0]['seed']} runs={rows[0]['runs']}")

    # Hash parity is only meaningful when the estimator and accumulation order
    # are the same. Every knob that changes either is part of the key.
    def image_key(r):
        # Defaults keep this reader compatible with CSVs written before the
        # tile/spd columns existed (for example the preserved baseline).
        return (r["scene"], r["backend"], r["seed"], r["spp"], r["bounces"],
                r.get("spd", "1"), r.get("leaf", ""), r.get("threads", ""),
                r.get("tilex", "0"), r.get("tiley", "0"))

    groups = {}
    for r in rows:
        groups.setdefault(image_key(r), set()).add(r["image_hash"])
    bad = {k: v for k, v in groups.items() if len(v) != 1}
    print("\nimage-hash parity (same scene/backend/seed/spp/bounces/spd/leaf/"
          "threads/tile, all archs):")
    for key, hashes in groups.items():
        scene, backend = key[0], key[1]
        status = "ok" if len(hashes) == 1 else "MISMATCH"
        print(f"  {scene:<10} {backend:<3} {status:<9} {sorted(hashes)[0]}")

    print("\nGPU time (median ms, speedup vs mega/sw):")
    baseline = {}
    for r in rows:
        if r["arch"] == "mega" and r["backend"] == "sw":
            baseline[r["scene"]] = float(r["gpu_ms_median"])

    summary = []
    for scene in scenes:
        base = baseline.get(scene, 0.0)
        print(f"  {scene}")
        for r in rows:
            if r["scene"] != scene:
                continue
            med = float(r["gpu_ms_median"])
            speed = base / med if med > 0 else 0.0
            label = f"{r['arch']}/{r['backend']}/{r['shadow']}"
            print(f"    {label:<24} {fmt(med):>10} ms  {speed:5.2f}x  "
                  f"sd={fmt(r['gpu_ms_sd']):>7}  "
                  f"{float(r['samples_per_s']) / 1e6:8.1f} Msamp/s")
            s = dict(r)
            s["speedup_vs_mega_sw"] = f"{speed:.3f}"
            s["hash_ok"] = "0" if image_key(r) in bad else "1"
            summary.append(s)
        print()

    out = os.path.splitext(bench_path)[0] + ".summary.csv"
    fields = list(summary[0].keys())
    with open(out, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields)
        w.writeheader()
        w.writerows(summary)
    print(f"wrote {out}")

    if len(sys.argv) > 2:
        vrows = load(sys.argv[2])
        if not vrows:
            print("\nvalidation: no rows")
        else:
            worst_cpu = min(float(r["psnr_cpu"]) for r in vrows)
            parity = [float(r["psnr_vs_mega"]) for r in vrows if r["psnr_vs_mega"]]
            worst_parity = min(parity) if parity else float("nan")
            print(f"\nvalidation: {len(vrows)} rows, worst CPU PSNR={worst_cpu:.2f} dB, "
                  f"worst arch parity vs mega-sw={worst_parity:.2f} dB")
    # The hash gate is the correctness contract; report it to the caller even
    # when no validation CSV was supplied.
    if bad:
        print(f"\nFAIL: {len(bad)} image-hash parity group(s) mismatched", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
