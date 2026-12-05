#!/usr/bin/env python3
"""Generate build/shader_manifest.json from SPIR-V reflection + the entries contract.

The manifest is the host-side binding truth: entry names, descriptor sets and
bindings, the Metal buffer index SPIRV-Cross assigned to each binding, the
workgroup size, and every host/kernel struct size. It is generated from two
inputs only:

  src/gpu/spv/entries.json       declarative contract (roles, optionality, sizes)
  build/spv/<name>.reflect.json  SPIRV-Cross reflection of the compiled SPIR-V
  build/spv/<name>.msl           SPIRV-Cross MSL (for the [[buffer(n)]] map)

Native MSL entries (render_sample today) have no SPIR-V reflection; their
binding record is declarative and is guarded by the static_asserts in
src/gpu/device.mm plus tests/shader_contract.cpp.

Run with --check in tests: it regenerates the manifest, compares it byte for
byte with the committed/build artifact, and checks the C++ contract header's
numeric constants. Any drift is a hard failure.
"""

import argparse
import hashlib
import json
import os
import re
import sys

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK64 = (1 << 64) - 1


def die(msg):
    sys.stderr.write("gen_shader_manifest: error: %s\n" % msg)
    raise SystemExit(1)


def read_text(path):
    try:
        with open(path, "r", encoding="utf-8") as f:
            return f.read()
    except OSError as e:
        die("cannot read %s: %s" % (path, e))


def read_json(path):
    try:
        return json.loads(read_text(path))
    except json.JSONDecodeError as e:
        die("%s is not valid JSON: %s" % (path, e))


def file_info(path):
    with open(path, "rb") as f:
        data = f.read()
    return len(data), hashlib.sha256(data).hexdigest()


def fnv1a64(text):
    h = FNV_OFFSET
    for b in text.encode("utf-8"):
        h ^= b
        h = (h * FNV_PRIME) & MASK64
    return h


def find_kernel_buffers(msl_text, entry_name):
    """Return {parameter name: [[buffer(n)]] index} for the named kernel."""
    m = re.search(r"kernel\s+void\s+%s\s*\(" % re.escape(entry_name), msl_text)
    if not m:
        die("MSL does not contain kernel void %s(...)" % entry_name)
    start = m.end() - 1  # at '('
    depth = 0
    end = -1
    for i in range(start, len(msl_text)):
        c = msl_text[i]
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                end = i
                break
    if end < 0:
        die("unterminated parameter list for %s" % entry_name)
    params = msl_text[start + 1:end]
    parts = []
    depth = 0
    cur = []
    for c in params:
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        if c == "," and depth == 0:
            parts.append("".join(cur))
            cur = []
        else:
            cur.append(c)
    if cur:
        parts.append("".join(cur))

    out = {}
    for part in parts:
        bm = re.search(r"(\w+)\s*\[\[buffer\((\d+)\)\]\]", part)
        if not bm:
            continue
        name, index = bm.group(1), int(bm.group(2))
        if name in out:
            die("%s: duplicate MSL buffer parameter %s" % (entry_name, name))
        out[name] = index
    return out


def reflection_resources(reflect):
    resources = {}
    for kind in ("ubos", "ssbos"):
        for r in reflect.get(kind, []):
            key = (int(r["set"]), int(r["binding"]))
            if key in resources:
                die("reflection has duplicate set %d binding %d" % key)
            resources[key] = {
                "kind": "ubo" if kind == "ubos" else "ssbo",
                "name": r["name"],
                "type": r["type"],
                "set": int(r["set"]),
                "binding": int(r["binding"]),
                "block_size": int(r.get("block_size", 0)),
            }
    return resources


def validate_spirv_entry(entry, spv_dir):
    spv_name = entry.get("spv") or entry["name"]
    reflect_path = os.path.join(spv_dir, entry.get("reflect") or (spv_name + ".reflect.json"))
    msl_path = os.path.join(spv_dir, entry.get("msl") or (spv_name + ".msl"))
    reflect = read_json(reflect_path)
    msl_text = read_text(msl_path)

    stage = entry.get("stage", "comp")
    points = [p for p in reflect.get("entryPoints", []) if p.get("mode") == stage]
    if len(points) != 1:
        die("%s: expected one %s entry point in %s, found %d"
            % (entry["name"], stage, reflect_path, len(points)))
    workgroup = [int(x) for x in points[0].get("workgroup_size", [])]
    expected_wg = [int(x) for x in entry.get("workgroup_size", workgroup)]
    if workgroup != expected_wg:
        die("%s: reflection workgroup %s != contract %s"
            % (entry["name"], workgroup, expected_wg))

    resources = reflection_resources(reflect)
    declared = {}
    for b in entry["bindings"]:
        key = (int(b["set"]), int(b["binding"]))
        if key in declared:
            die("%s: duplicate declared set %d binding %d" % (entry["name"], key[0], key[1]))
        declared[key] = b

    extra = sorted(set(resources) - set(declared))
    if extra:
        die("%s: reflection has undeclared bindings %s" % (entry["name"], extra))
    missing = sorted(set(declared) - set(resources))
    if missing:
        die("%s: contract declares bindings absent from reflection: %s"
            % (entry["name"], missing))

    types = reflect.get("types", {})
    structs = dict(entry.get("structs", {}))
    for key, b in sorted(declared.items()):
        r = resources[key]
        if r["name"] != b["type"]:
            die("%s: set %d binding %d is %s in reflection, contract says %s"
                % (entry["name"], key[0], key[1], r["name"], b["type"]))
        if r["kind"] == "ubo":
            expected = structs.get(b["type"])
            if expected is not None and r["block_size"] != int(expected):
                die("%s: %s block_size %d != contract %d"
                    % (entry["name"], b["type"], r["block_size"], int(expected)))
            if r["type"] not in types:
                die("%s: reflected UBO type %s missing from types" % (entry["name"], r["type"]))

    buffers = find_kernel_buffers(msl_text, entry["name"])
    for key, b in sorted(declared.items()):
        msl_name = b.get("msl_name")
        if not msl_name:
            die("%s: binding %s has no msl_name" % (entry["name"], key))
        if msl_name not in buffers:
            die("%s: MSL has no [[buffer(n)]] parameter named %s" % (entry["name"], msl_name))
        if "msl_index" in b and int(b["msl_index"]) != buffers[msl_name]:
            die("%s: %s MSL index %d != contract %d"
                % (entry["name"], msl_name, buffers[msl_name], int(b["msl_index"])))
        b["msl_index"] = buffers[msl_name]

    indices = [int(b["msl_index"]) for b in declared.values()]
    if len(set(indices)) != len(indices):
        die("%s: MSL buffer indices are not unique: %s" % (entry["name"], indices))

    # Rebuild in declared order so the manifest is stable regardless of the
    # reflection array order.
    entry["bindings"] = [declared[k] for k in sorted(declared)]
    entry["workgroup_size"] = workgroup
    entry["structs"] = structs
    entry["reflection"] = {
        "path": os.path.basename(reflect_path),
        "spv": spv_name,
        "entry_point": points[0]["name"],
    }
    return entry


def validate_native_entry(entry):
    indices = [int(b["msl_index"]) for b in entry["bindings"]]
    if len(set(indices)) != len(indices):
        die("%s: MSL buffer indices are not unique: %s" % (entry["name"], indices))
    if sorted(indices) != list(range(len(indices))):
        die("%s: native MSL indices must cover 0..%d, got %s"
            % (entry["name"], len(indices) - 1, sorted(indices)))
    for b in entry["bindings"]:
        if "msl_name" in b:
            die("%s: native entry must use msl_index, not msl_name" % entry["name"])
    return entry


def canonical_contract(schema, version, entries):
    body = {
        "schema": schema,
        "contract_version": version,
        "entries": entries,
    }
    return json.dumps(body, sort_keys=True, separators=(",", ":"))


def parse_header_constants(path):
    text = read_text(path)
    out = {}
    pattern = re.compile(
        r"inline\s+constexpr\s+(?:uint32_t|const\s+char\s*\*)\s+(\w+)\s*=\s*([^;]+);")
    for name, value in pattern.findall(text):
        value = value.strip()
        if value.startswith('"') and value.endswith('"'):
            out[name] = value[1:-1]
        else:
            try:
                out[name] = int(value.rstrip("uUlL"), 0)
            except ValueError:
                continue
    return out


def check_header(header_path, manifest):
    if not os.path.exists(header_path):
        die("contract header not found: %s" % header_path)
    c = parse_header_constants(header_path)
    entries = {e["name"]: e for e in manifest["entries"]}

    def expect(name, want):
        if name not in c:
            die("contract header %s: missing %s" % (header_path, name))
        if c[name] != want:
            die("contract header %s: %s=%r != manifest %r"
                % (header_path, name, c[name], want))

    expect("kContractVersion", manifest["contract_version"])
    expect("kTransportEntry", "render_sample")
    expect("kFilmEntry", "resolve_film")
    expect("kWorkgroupX", 16)
    expect("kWorkgroupY", 16)

    transport = entries.get("render_sample")
    film = entries.get("resolve_film")
    if not transport or not film:
        die("contract header check: manifest is missing render_sample or resolve_film")
    expect("kTransportFrameBytes", transport["structs"]["Frame"])
    expect("kTriBytes", transport["structs"]["Tri"])
    expect("kMaterialBytes", transport["structs"]["Material"])
    expect("kFilmFrameBytes", film["structs"]["_FrameBlock"])

    for name, count in (("kTransportBindingCount", len(transport["bindings"])),
                        ("kFilmBindingCount", len(film["bindings"]))):
        expect(name, count)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--entries", default="src/gpu/spv/entries.json")
    ap.add_argument("--spv-dir", default="build/spv")
    ap.add_argument("--out", default="build/shader_manifest.json")
    ap.add_argument("--metallib", default="build/tetopath.metallib")
    ap.add_argument("--contract", default="include/tetopath/shader_contract.h")
    ap.add_argument("--check", action="store_true",
                    help="compare regenerated manifest with --out and check the header")
    args = ap.parse_args()

    doc = read_json(args.entries)
    schema = int(doc.get("schema", 1))
    version = int(doc.get("contract_version", 1))
    entries = []
    seen = set()
    for raw in doc.get("entries", []):
        name = raw.get("name")
        if not name or name in seen:
            die("entries.json: missing or duplicate entry name %r" % name)
        seen.add(name)
        origin = raw.get("origin", "spirv")
        if origin == "spirv":
            entry = validate_spirv_entry(raw, args.spv_dir)
        elif origin == "native-msl":
            entry = validate_native_entry(raw)
        else:
            die("%s: unknown origin %r" % (name, origin))
        entries.append(entry)

    entries.sort(key=lambda e: e["name"])
    manifest = {
        "schema": schema,
        "contract_version": version,
        "entries": entries,
    }
    if args.metallib and os.path.exists(args.metallib):
        size, digest = file_info(args.metallib)
        manifest["metallib"] = {
            "path": os.path.basename(args.metallib),
            "bytes": size,
            "sha256": digest,
        }
    manifest["contract_hash"] = "0x%016x" % fnv1a64(
        canonical_contract(schema, version, entries))

    text = json.dumps(manifest, indent=2, sort_keys=True) + "\n"

    if args.check:
        if not os.path.exists(args.out):
            die("--check: manifest not found: %s (run ./build.sh)" % args.out)
        current = read_text(args.out)
        if current != text:
            sys.stderr.write("gen_shader_manifest: error: %s is stale\n" % args.out)
            import difflib
            diff = list(difflib.unified_diff(
                current.splitlines(), text.splitlines(),
                fromfile=args.out, tofile="regenerated", lineterm=""))
            sys.stderr.write("\n".join(diff[:80]) + "\n")
            raise SystemExit(1)
        check_header(args.contract, manifest)
        print("shader manifest: %s matches contract" % args.out)
        return

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(text)
    print("shader manifest: %s (%d entries, %s)"
          % (args.out, len(entries), manifest["contract_hash"]))


if __name__ == "__main__":
    main()
