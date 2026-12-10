#!/usr/bin/env python3
"""Keep portable core sources listed in both build paths.

`build.sh` and `cmake/TetopathEngine.cmake` are intentionally separate build
front ends for the same engine. A new `src/core/*.cpp` that lands in only one
of them produces a binary that compiles differently depending on how it was
built, so this gate fails loudly instead of leaving the drift to a linker
error. The Metal device seam and the app shell are not portable core and stay
out of the check.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path


def main() -> int:
    engine = Path(__file__).resolve().parents[1]
    repo = engine.parent.parent

    build_text = (engine / "build.sh").read_text(encoding="utf-8")
    core_match = re.search(r'^CORE="([^"]*)"', build_text, re.MULTILINE)
    supervisor_match = re.search(
        r'^SUPERVISOR="([^"]*)"', build_text, re.MULTILINE
    )
    if not core_match or not supervisor_match:
        print("check_core_sources: build.sh is missing CORE/SUPERVISOR",
              file=sys.stderr)
        return 1
    build_sources = set(
        (core_match.group(1) + " " + supervisor_match.group(1)).split()
    )

    cmake_path = repo / "cmake" / "TetopathEngine.cmake"
    cmake_sources: set[str] | None = None
    if cmake_path.exists():
        cmake_text = cmake_path.read_text(encoding="utf-8")
        cmake_sources = set(
            re.findall(r'"\$\{TETO_ENGINE_ROOT\}/([^"]+\.cpp)"', cmake_text)
        )
    else:
        # This checkout has no CMake front end (the directory was never
        # imported); there is nothing to cross-check. Full trees still run the
        # guard below, so drift remains a hard failure there.
        print("check_core_sources: no cmake/TetopathEngine.cmake; "
              "skipping the CMake cross-check")

    core_sources = sorted(
        path.relative_to(engine).as_posix()
        for path in (engine / "src" / "core").glob("*.cpp")
    )
    if not core_sources:
        print("check_core_sources: no src/core/*.cpp found", file=sys.stderr)
        return 1

    failures = []
    for source in core_sources:
        if source not in build_sources:
            failures.append(f"{source}: missing from build.sh")
        if cmake_sources is not None and source not in cmake_sources:
            failures.append(f"{source}: missing from TetopathEngine.cmake")

    if failures:
        for failure in failures:
            print(f"check_core_sources: {failure}", file=sys.stderr)
        return 1

    if cmake_sources is None:
        print(f"core sources: {len(core_sources)} listed in build.sh "
              "(single build front end)")
    else:
        print(f"core sources: {len(core_sources)} listed in both build paths")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
