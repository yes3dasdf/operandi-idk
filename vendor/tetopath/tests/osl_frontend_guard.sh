#!/bin/sh
# osl_frontend_guard.sh — OSL front-end no-LLVM/no-oslc guard
# (docs/design/65 §5 F0, §9).
#
# The F0 gate builds `osl_frontend_smoke` with the ordinary engine link line;
# F7 adds the directly linked fuzz/benchmark binaries. This check pins the
# boundary that makes the front end portable: the binary
# must not depend on OSL/LLVM libraries, the frontend sources must not include
# OSL/LLVM headers, and nothing in the frontend may spawn a compiler process.
#
# Environment:
#   TETOPATH_OSL_FRONTEND_BIN   binary under test (default build/osl_frontend_smoke)
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN="${TETOPATH_OSL_FRONTEND_BIN:-$ROOT/build/osl_frontend_smoke}"
FRONTEND="$ROOT/src/osl/frontend"

fail() {
  echo "FAIL: $*" >&2
  exit 1
}

[ -x "$BIN" ] || fail "missing $BIN (build it with ./build.sh)"
command -v otool >/dev/null 2>&1 || fail "otool is required"

# 1. Dynamic dependencies. A static OSL/LLVM archive would not appear here, so
#    the link-line and source checks below cover that case.
if otool -L "$BIN" | grep -Eiq '(libosl|libLLVM|LLVM|OpenShadingLanguage|oslcomp|oslexec)'; then
  otool -L "$BIN" >&2
  fail "front-end binary depends on an OSL/LLVM library"
fi

# The F7 fuzz and benchmark binaries link the front-end subset directly. They
# are optional here so the guard still works before a full build, but when
# present they must satisfy the same boundary.
for extra in "$ROOT/build/osl_frontend_fuzz" "$ROOT/build/osl_frontend_bench"; do
  [ -x "$extra" ] || continue
  if otool -L "$extra" | grep -Eiq '(libosl|libLLVM|LLVM|OpenShadingLanguage|oslcomp|oslexec)'; then
    otool -L "$extra" >&2
    fail "$(basename "$extra") depends on an OSL/LLVM library"
  fi
done

# 2. No OSL/LLVM headers in the frontend. The front end reads the language
#    documentation and `stdosl.h` declarations; it never includes the OSL
#    compiler/runtime.
if grep -REn '#[[:space:]]*include[[:space:]]*[<"](OSL|oslexec|oslcomp|OpenImageIO/|llvm/)' "$FRONTEND" >&2; then
  fail "frontend includes an OSL/LLVM header"
fi

# 3. No compiler subprocess. The front end is in-process; `oslc` must never be
#    reachable from it.
if grep -REn '\b(system|popen|posix_spawn|execv|execve|execl|execlp|execvp|fork)[[:space:]]*\(' "$FRONTEND" >&2; then
  fail "frontend can spawn a process"
fi

# 4. The engine link line must not add OSL/LLVM libraries or query the LLVM
#    toolchain. Comments may mention the names; only flags are checked.
if grep -En -- '(-losl|-lLLVM|-lOSL|-loslcomp|-loslexec|llvm-config)' "$ROOT/build.sh" >&2; then
  fail "build.sh links an OSL/LLVM library"
fi

echo "osl_frontend_guard: no OSL/LLVM dependency, header, process, or link flag"
