#!/usr/bin/env python3
"""Make tetopath's on-demand linear snapshot consumable (Operandi patch).

The pinned tetopath clone stays pristine. scripts/build-tetopath.sh compiles a
copy of supervisor.cpp produced by this script instead of the original.

`RenderSupervisor::snapshot_film` leaves `snapshot_ready_` set after it serves
a film. A caller that polls for progressive frames (Operandi's Preview) then
gets the *first* published film on every later request, because the worker
only copies a new film when `snapshot_requested_ && !snapshot_ready_`. Consume
the ready snapshot when it is handed out: the next request is filled at the
next publish boundary. The retained final film (`last_linear_`, used after
Done or at a pause point) is untouched.

The patch is deliberately tiny and keyed to exact text; it fails loudly if a
different tetopath revision no longer has that text.
"""

import sys

BLOCK = """  if (snapshot_ready_ && snapshot_generation_ == generation &&
      !snapshot_linear_.empty()) {
    *linear = snapshot_linear_;
    *width = snapshot_width_;
    *height = snapshot_height_;
    return true;
  }
"""

PATCHED = """  if (snapshot_ready_ && snapshot_generation_ == generation &&
      !snapshot_linear_.empty()) {
    *linear = snapshot_linear_;
    *width = snapshot_width_;
    *height = snapshot_height_;
    // OPERANDI PATCH: consume the served snapshot so a later request is
    // filled at the next publish boundary (progressive preview frames).
    snapshot_ready_ = false;
    return true;
  }
"""

MARKER = "OPERANDI PATCH: consume the served snapshot"


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: consume_snapshot.py <supervisor.cpp> <output.cpp>", file=sys.stderr)
        return 2
    source, output = sys.argv[1:]
    with open(source, encoding="utf-8") as f:
        text = f.read()
    if MARKER in text:
        patched = text
    else:
        count = text.count(BLOCK)
        if count != 2:
            print(
                f"expected 2 snapshot-serve blocks in {source}, found {count}; "
                "the tetopath revision changed, review the Operandi patch",
                file=sys.stderr,
            )
            return 1
        patched = text.replace(BLOCK, PATCHED)
    with open(output, "w", encoding="utf-8") as f:
        f.write(patched)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
