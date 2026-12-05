#!/usr/bin/env python3
"""Summarize G1 smoke-lab benchmark rows (stdlib only).

Usage: ./summarize.py results/bench_*.csv [results/validation.csv]

Benchmark rows are grouped by (grid, solver, iterations, sample). The CPU oracle
always samples buffers, so every Metal row is compared against the CPU row with
the same grid/solver/budget. Validation rows carry their own scalar and velocity
gates, so buffer and texture rows can use different tolerances.

Exits non-zero when any validation row is not `ok` or exceeds its own gate, so
bench.sh keeps the suite green only when every intended mode met its tolerance.
"""
import csv
import glob
import os
import sys


def load(path):
    if not path or not os.path.exists(path):
        return []
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def fmt(value, digits=3):
    try:
        return f"{float(value):.{digits}f}"
    except (TypeError, ValueError):
        return "?"


def sci(value, digits=2):
    try:
        return f"{float(value):.{digits}e}"
    except (TypeError, ValueError):
        return "?"


def is_validation(path):
    return os.path.basename(path) == "validation.csv"


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    # Expand any globs the shell did not expand (direct invocation).
    paths = []
    for arg in args:
        paths.extend(sorted(glob.glob(arg)) or [arg])
    bench_paths = [p for p in paths if not is_validation(p)]
    validation_paths = [p for p in paths if is_validation(p)]

    rows = []
    for path in bench_paths:
        rows.extend(load(path))
    if not rows:
        print("no benchmark rows", file=sys.stderr)
        return 1

    grids = sorted({r["dims"] for r in rows},
                   key=lambda s: [int(v) for v in s.split("x")])
    first = rows[0]
    print(f"g1 bench: {len(rows)} row(s) over {len(grids)} grid(s)  "
          f"runs={first.get('runs', '?')} warmup={first.get('warmup', '?')}")
    print(f"grids: {', '.join(grids)}")

    cpu = {}
    for r in rows:
        if r.get("backend") != "cpu":
            continue
        key = (r["dims"], r.get("solver", "sor"), r.get("iterations", "?"))
        cpu[key] = r

    print("\nframe time (ms) and Metal speedup over the CPU oracle:")
    header = (f"  {'grid':<10} {'solver':<7} {'it':>3} {'sample':<8} "
              f"{'cpu':>8} {'metal':>8} {'speed':>7} {'metal fps':>9} "
              f"{'div_rms':>9} {'residual':>9}")
    print(header)
    printed_grid = None
    speedups = {}
    for r in rows:
        if r.get("backend") != "metal":
            continue
        dims = r["dims"]
        solver = r.get("solver", "sor")
        iters = r.get("iterations", "?")
        sample = r.get("sample", "buffer")
        ref = cpu.get((dims, solver, iters))
        cpu_ms = float(ref["frame_ms_median"]) if ref else 0.0
        metal_ms = float(r["frame_ms_median"])
        speed = cpu_ms / metal_ms if metal_ms > 0 else 0.0
        if printed_grid is not None and dims != printed_grid:
            print()
        printed_grid = dims
        speedups.setdefault(dims, []).append((speed, solver, iters, sample))
        print(f"  {dims:<10} {solver:<7} {iters:>3} {sample:<8} "
              f"{fmt(cpu_ms, 2):>8} {fmt(metal_ms, 2):>8} {speed:6.2f}x "
              f"{fmt(r.get('fps', 0), 1):>9} "
              f"{sci(r.get('divergence_rms', 0)):>9} "
              f"{sci(r.get('pressure_residual', 0)):>9}")

    print("\nbest Metal speedup per grid (vs the CPU row with the same solver/budget):")
    for dims in grids:
        best = max(speedups.get(dims, [(0, "", "", "")]))
        print(f"  {dims:<10} {best[0]:5.2f}x  solver={best[1]} "
              f"iterations={best[2]} sample={best[3]}")

    status = 0
    if validation_paths:
        vrows = []
        for path in validation_paths:
            vrows.extend(load(path))
        if not vrows:
            print("\nvalidation: no rows")
        else:
            print(f"\nvalidation: {len(vrows)} row(s) at "
                  f"{vrows[0].get('dims', '?')} "
                  f"frames={vrows[0].get('frames', '?')}")
            print(f"  {'solver':<7} {'sample':<8} {'scalar':>10} {'gate':>8} "
                  f"{'vel_rms':>10} {'gate':>8} {'residual':>10}  status")
            failures = 0
            for r in vrows:
                # Fall back to the maximum of the per-field columns for rows
                # written before the summary column existed.
                worst_scalar = float(r.get("worst_scalar") or
                                     max(float(r.get("density_rel") or 0.0),
                                         float(r.get("temperature_rel") or 0.0),
                                         float(r.get("flame_rel") or 0.0)))
                vel_rms = float(r.get("vel_rms") or 0.0)
                scalar_gate = float(r.get("tolerance") or 0.0)
                vel_gate = float(r.get("vel_tolerance") or 0.0)
                ok = (r.get("status") == "ok" and
                      worst_scalar <= scalar_gate and vel_rms <= vel_gate)
                if not ok:
                    failures += 1
                print(f"  {r.get('solver', '?'):<7} {r.get('sample', '?'):<8} "
                      f"{sci(worst_scalar):>10} {sci(scalar_gate, 0):>8} "
                      f"{sci(vel_rms):>10} {sci(vel_gate, 0):>8} "
                      f"{sci(r.get('metal_residual', 0)):>10}  "
                      f"{r.get('status', '?')}")
            if failures:
                print(f"\nFAIL: {failures} validation row(s) outside their gate",
                      file=sys.stderr)
                status = 1

    out = os.path.join(os.path.dirname(bench_paths[0]), "summary.csv")
    fieldnames = []
    for r in rows:
        for key in r:
            if key not in fieldnames:
                fieldnames.append(key)
    with open(out, "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fieldnames)
        writer.writeheader()
        writer.writerows(rows)
    print(f"\nwrote {out}")
    return status


if __name__ == "__main__":
    sys.exit(main())
