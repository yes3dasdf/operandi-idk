#!/usr/bin/env python3
"""Verify the shipped Metal artifact layout with Apple's own Metal toolchain.

C1 gate (docs/TODO.md). The 2026.11.03 carve of `the reference kernel archive`
(the external observation archive (10) §1) validated its vendor bundle shape with
the cryptex `metal-objdump`. This checker applies the same tool to *our*
shipped `tetopath.metallib`:

  1. byte-identity: sha256 + size match the manifest the build just stamped
  2. header integrity: `metal-objdump --metallib --all-headers` must report a
     MTLB / METALLIB_EXECUTE / MACOS header with sane offset/size fields
  3. surface: `metal-objdump --metallib --disassemble` module+function names
     must cover every entry in `entries.json`. Metal may merge identical
     modules, so an entry is "present" when its name appears as a module
     `source_filename` or as a top-level `define @<name>` function. An absent
     entry fails the build unless it is in KNOWN_ABSENT with a documented
     reason (a declared plan entry whose kernel genuinely does not exist yet
     and whose runtime path refuses loudly by contract).

Exit codes: 0 = verified, 1 = verification failure, 2 = toolchain missing.
`--json` prints a machine-readable summary instead. `--skip-disassemble`
limits the check to steps 1–2 (fast import-time sanity).
"""

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys

# Entries declared by the plan contract whose kernel function is not in the
# fixed metallib. Each must name the doc that owns the refusal. Any name not
# listed here fails the build.
KNOWN_ABSENT = {
    # docs/design/43 §5.2: NRC is implemented by the CPU oracle in this slice;
    # device.mm refuses an enabled NRC on the Metal backend with a named error.
    "nrc_train": "docs/design/43 §5.2 (Metal NRC refused at runtime; CPU-oracle slice)",
}

HEADER_KEYS_RE = re.compile(r"^([A-Za-z][A-Za-z0-9_ ]*):\s*(.*)$")
MODULE_RE = re.compile(r'source_filename = "([^"]+)"')
DEFINE_RE = re.compile(r"^define [^@]*@([A-Za-z_][A-Za-z0-9_]*)\b", re.MULTILINE)


class Missing(Exception):
    pass


def find_xcrun():
    """Same probe policy as build.sh: plain xcrun, then the full Xcode dir."""
    probes = [
        ["xcrun", "-sdk", "macosx", "metal-objdump"],
        [],
    ]
    if os.path.exists("/Applications/Xcode.app/Contents/Developer"):
        probes.insert(
            1,
            ["/usr/bin/xcrun", "-sdk", "macosx", "metal-objdump"],
        )
        os.environ.setdefault(
            "DEVELOPER_DIR", "/Applications/Xcode.app/Contents/Developer"
        )
    last = None
    for p in probes:
        try:
            r = subprocess.run(
                p + ["--version"],
                capture_output=True,
                text=True,
                timeout=60,
            )
            if r.returncode == 0:
                return p
        except (OSError, subprocess.TimeoutExpired) as e:
            last = e
    raise Missing(last)


def run_objdump(tool, args, path):
    r = subprocess.run(
        tool + ["--metallib", *args, path],
        capture_output=True,
        text=True,
        timeout=300,
    )
    if r.returncode != 0:
        raise Missing(f"metal-objdump {args[0]} failed: {r.stderr.strip()}")
    return r.stdout


def parse_header(text):
    fields = {}
    for line in text.splitlines():
        m = HEADER_KEYS_RE.match(line.strip())
        if m:
            fields[m.group(1)] = m.group(2).strip()
    needed = ["MagicWord", "FileType", "Platform"]
    missing = [k for k in needed if k not in fields]
    if missing:
        raise Missing(f"metallib header fields missing: {missing}")
    if fields["MagicWord"] != "MTLB":
        raise Missing(f"MagicWord is {fields['MagicWord']!r}, want MTLB")
    if not fields["FileType"].startswith("METALLIB_"):
        raise Missing(f"FileType is {fields['FileType']!r}, want METALLIB_*")
    if fields["FileType"] != "METALLIB_EXECUTE":
        raise Missing(f"FileType is {fields['FileType']!r}, want METALLIB_EXECUTE")

    def as_int(name):
        v = fields.get(name, "")
        if not v.startswith("0x"):
            raise Missing(f"header {name} not an offset: {v!r}")
        return int(v, 16)

    sizes = {
        "FunctionListOffset": as_int("FunctionListOffset"),
        "FunctionListSize": as_int("FunctionListSize"),
        "ModuleListOffset": as_int("ModuleListOffset"),
        "ModuleListSize": as_int("ModuleListSize"),
        "FileSize": as_int("FileSize"),
    }
    # Offsets must point inside the stated size and start after the header.
    for off_key in ("FunctionListOffset", "ModuleListOffset"):
        if not 0x58 <= sizes[off_key] <= sizes["FileSize"]:
            raise Missing(
                f"header {off_key}={sizes[off_key]:#x} outside the payload "
                f"(FileSize={sizes['FileSize']:#x})"
            )
    for size_key in ("FunctionListSize", "ModuleListSize"):
        if sizes[size_key] <= 0:
            raise Missing(f"header {size_key}={sizes[size_key]:#x} empty")
    return fields, sizes


def collect_surface(text):
    modules = sorted(set(MODULE_RE.findall(text)))
    functions = sorted(set(DEFINE_RE.findall(text)))
    return modules, functions


def check(metallib, manifest, entries_path, skip_disassemble):
    findings = []
    errors = []

    if not os.path.exists(metallib):
        raise Missing(f"metallib not found: {metallib}")
    data = open(metallib, "rb").read()
    sha = hashlib.sha256(data).hexdigest()
    size = len(data)

    if manifest:
        if not os.path.exists(manifest):
            raise Missing(f"manifest not found: {manifest}")
        m = json.load(open(manifest))
        mlib = m.get("metallib", {})
        if mlib.get("sha256") and mlib["sha256"] != sha:
            raise Missing(
                f"manifest sha256 {mlib['sha256']} != artifact {sha} "
                "(stale artifact? re-run build.sh)"
            )
        if mlib.get("bytes") and int(mlib["bytes"]) != size:
            raise Missing(
                f"manifest bytes {mlib['bytes']} != artifact {size}"
            )
        entry_names = [e.get("name") for e in m.get("entries", [])]
        contract_version = m.get("contract_version")
    else:
        m = None
        entry_names = []
        contract_version = None

    if entries_path:
        ents = json.load(open(entries_path))
        ents = ents["entries"] if isinstance(ents, dict) else ents
        entry_names = [e.get("name") for e in ents] or entry_names
        if not entry_names:
            raise Missing(f"no entries in {entries_path}")

    tool = find_xcrun()
    header_text = run_objdump(tool, ["--all-headers"], metallib)
    fields, sizes = parse_header(header_text)
    findings.append(
        {
            "step": "header",
            "magic": fields["MagicWord"],
            "file_type": fields["FileType"],
            "platform": fields["Platform"],
            "version": f"{fields.get('FileMajorVersion')}.{fields.get('FileMinorVersion')}.{fields.get('FileBugFixVersion')}",
            "file_size": f"0x{sizes['FileSize']:x}",
            "function_list": f"0x{sizes['FunctionListOffset']:x}+0x{sizes['FunctionListSize']:x}",
            "module_list": f"0x{sizes['ModuleListOffset']:x}+0x{sizes['ModuleListSize']:x}",
        }
    )

    if skip_disassemble:
        result = {
            "findings": findings,
            "errors": errors,
            "sha256": sha,
            "bytes": size,
            "entry_names": entry_names,
            "contract_version": contract_version,
        }
        return 1 if errors else 0, result

    surface = run_objdump(
        tool, ["--disassemble", "--no-show-raw-insn"], metallib
    )
    modules, functions = collect_surface(surface)
    findings.append(
        {
            "step": "surface",
            "modules": modules,
            "module_count": len(modules),
            "top_level_functions": len(functions),
        }
    )

    present = set(modules) | set(functions)
    absent = [n for n in entry_names if n not in present]
    for name in absent:
        reason = KNOWN_ABSENT.get(name)
        if reason:
            findings.append(
                {"step": "absent", "entry": name, "reason": reason}
            )
        else:
            errors.append(
                f"entry {name!r} has no module or function in {os.path.basename(metallib)}"
            )
    extra_names = [
        f for f in functions
        if f not in set(entry_names) and not f.startswith("_") and not f.startswith("air")
    ]
    if extra_names and entry_names:
        findings.append(
            {
                "step": "extras",
                "note": "clean-name functions outside the entries table; "
                "informational, the rename surface is reviewed at contract bumps",
                "names": extra_names[:20],
            }
        )

    result = {
        "findings": findings,
        "errors": errors,
        "sha256": sha,
        "bytes": size,
        "modules": modules,
        "contract_version": contract_version,
    }
    return 1 if errors else 0, result


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--metallib", required=True)
    ap.add_argument("--manifest", default=None,
                    help="shader_manifest.json stamped by gen_metal_manifest")
    ap.add_argument("--entries", default=None,
                    help="src/gpu/entries.json (source of entry names)")
    ap.add_argument("--skip-disassemble", action="store_true")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    sys.tracebacklimit = 3
    try:
        code, result = check(
            args.metallib, args.manifest, args.entries,
            args.skip_disassemble,
        )
    except Missing as e:
        msg = f"metallib check: {e}"
        if args.json:
            print(json.dumps({"error": msg}))
        else:
            print(msg, file=sys.stderr)
        return 1
    except Exception as e:  # unexpected: fail loudly with context
        msg = f"metallib check: unexpected {type(e).__name__}: {e}"
        if args.json:
            print(json.dumps({"error": msg}))
        else:
            print(msg, file=sys.stderr)
        return 1

    if args.json:
        result["verdict"] = "ok" if code == 0 else "fail"
        print(json.dumps(result, indent=2))
        return code

    for f in result["findings"]:
        if f["step"] == "header":
            print(
                f"header: {f['magic']} {f['file_type']} {f['platform']} "
                f"v{f['version']} size {f['file_size']} "
                f"functions {f['function_list']} modules {f['module_list']}"
            )
        elif f["step"] == "surface":
            print(
                f"surface: {f['module_count']} modules "
                f"[{', '.join(f['modules'])}], {f['top_level_functions']} functions"
            )
        elif f["step"] == "absent":
            print(f"absent: {f['entry']} — {f['reason']}")
        elif f["step"] == "extras":
            print(f"extras: {', '.join(f['names'])}")
    print(f"sha256: {result['sha256']} ({result['bytes']} B)")
    for e in result["errors"]:
        print(e, file=sys.stderr)
    print("verdict:", "ok" if code == 0 else "FAIL")
    return code


if __name__ == "__main__":
    sys.exit(main())
