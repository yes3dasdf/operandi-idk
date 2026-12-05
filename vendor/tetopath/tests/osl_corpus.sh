#!/bin/sh
# osl_corpus.sh — O0 author-time corpus + .oso reader gate
# (docs/design/29-osl-gpu-compiler.md O0, docs/design/29 §2).
#
# Compiles the six programs with the pinned oslc, then runs osl_oso_smoke
# against tests/osl/corpus/expected.json. The .oso files are generated cache
# artifacts under build/osl_corpus; only the .osl sources and the expected
# dump are committed.
#
# Environment:
#   TETOPATH_OSL_TOOLS=auto|1|0   auto (default) runs when a compiler is found;
#                                 1 requires it; 0 skips the gate.
#   UPDATE=1                      regenerate expected.json (use only when the
#                                 compiler version or corpus intentionally
#                                 changes).
#   TETOPATH_BIN                  osl_oso_smoke path (default build/osl_oso_smoke).
#   OSL_CORPUS_OUT                .oso output directory (default build/osl_corpus).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN="${TETOPATH_BIN:-$ROOT/build/osl_oso_smoke}"
# A toolchain built by tools/build_osl_toolchain.sh is the pinned one; prefer it
# over ambient tools unless the caller named another root explicitly.
if [ -z "${TETOPATH_OSL_ROOT:-}" ] && [ -x "$ROOT/build/osl-toolchain/bin/oslc" ]; then
  TETOPATH_OSL_ROOT="$ROOT/build/osl-toolchain"
  export TETOPATH_OSL_ROOT
fi
CORPUS="$ROOT/tests/osl/corpus"
OUT="${OSL_CORPUS_OUT:-$ROOT/build/osl_corpus}"
EXPECTED="$CORPUS/expected.json"

# shellcheck source=../tools/osl_toolchain.sh
. "$ROOT/tools/osl_toolchain.sh"

MODE="${TETOPATH_OSL_TOOLS:-auto}"
if [ "$MODE" = "0" ]; then
  echo "osl_corpus: skipped (TETOPATH_OSL_TOOLS=0)"
  exit 0
fi
if ! osl_toolchain_init; then
  if [ "$MODE" = "1" ]; then
    echo "$OSL_TOOLCHAIN_ERROR" >&2
    exit 1
  fi
  echo "$OSL_TOOLCHAIN_ERROR (skipping osl_corpus; set TETOPATH_OSL_TOOLS=1 to require it)" >&2
  exit 0
fi
if [ ! -x "$BIN" ]; then
  echo "FAIL: $BIN is not executable (run ./build.sh first)" >&2
  exit 1
fi
if [ ! -d "$CORPUS" ]; then
  echo "FAIL: corpus directory missing: $CORPUS" >&2
  exit 1
fi

mkdir -p "$OUT"
# The output directory is a cache, not a corpus: a stale `.oso` from another
# experiment must not leak into the summary or the expected table.
rm -f "$OUT"/*.oso "$OUT"/*.info "$OUT"/summary.txt
for source in "$CORPUS"/*.osl; do
  name=$(basename "$source" .osl)
  "$OSLC" -O1 -I"$OSL_INCLUDE_PATH" -o "$OUT/$name.oso" "$source"
done

if [ "${UPDATE:-0}" = "1" ]; then
  "$BIN" --summary "$OUT"/*.oso > "$OUT/summary.txt"
  # Run oslinfo from the shell: macOS strips DYLD_* variables when launching
  # Python, so a Python subprocess would not see the kit's library path.
  for oso in "$OUT"/*.oso; do
    "$OSLINFO" -v "$oso" > "${oso%.oso}.info"
  done
  python3 - "$OUT/summary.txt" "$EXPECTED" "$OUT" "$OSL_TOOLCHAIN_VERSION" <<'PY'
import json
import pathlib
import re
import sys

summary_path, expected_path, out_dir, version = sys.argv[1:5]

# Parse the reader's summary into per-program blocks.
programs = {}
current = None
for line in pathlib.Path(summary_path).read_text().splitlines():
    if line.startswith("file="):
        current = {"file": pathlib.Path(line[5:]).name, "params": []}
        programs[current["file"]] = current
    elif current is None:
        continue
    elif line.startswith("shader="):
        current["shader"] = line[len("shader="):]
    elif line.startswith("type="):
        current["type"] = line[len("type="):]
    elif line.startswith("ops="):
        current["ops"] = int(line[len("ops="):])
    elif line.startswith("hash="):
        current["hash"] = line[len("hash="):]
    elif line.startswith("param="):
        name, ptype, direction, defaults = line[len("param="):].split("|", 3)
        current["params"].append({
            "name": name,
            "type": ptype,
            "output": direction == "output",
            "defaults": json.loads(defaults),
        })

# Independent reflection check: oslinfo must agree on the parameter names,
# types, and output flags. This keeps the reader from agreeing only with
# itself.
param_re = re.compile(r'^\s+"([^"]+)" "([^"]+)"\s*$')
for file, program in programs.items():
    info_path = pathlib.Path(out_dir) / (pathlib.Path(file).stem + ".info")
    info_text = info_path.read_text()
    info = []
    for line in info_text.splitlines():
        m = param_re.match(line)
        if not m:
            continue
        name, ptype = m.groups()
        is_output = ptype.startswith("output ")
        if is_output:
            ptype = ptype[len("output "):]
        info.append({"name": name, "type": ptype, "output": is_output})
    if info != [{"name": p["name"], "type": p["type"], "output": p["output"]}
                for p in program["params"]]:
        raise SystemExit(f"oslinfo/reader parameter mismatch for {file}:\n"
                         f"  oslinfo: {info}\n"
                         f"  reader:  {program['params']}")

payload = {
    "compiler": f"oslc {version}",
    "format": "OpenShadingLanguage 1.00",
    "programs": [programs[name] for name in sorted(programs)],
}
pathlib.Path(expected_path).write_text(
    json.dumps(payload, indent=2) + "\n")
print(f"osl_corpus: updated {expected_path}")
PY
fi

"$BIN" --dir "$OUT" --expected "$EXPECTED"
