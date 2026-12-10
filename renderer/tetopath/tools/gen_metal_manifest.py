#!/usr/bin/env python3
"""Generate build/shader_manifest.json from the Metal-native shader contract.

The manifest is the host-side binding truth: entry names, direct Metal buffer
indices, workgroup sizes, and every host/kernel struct size. After the SPIR-V
family was archived (archive/spv/), there is no reflection step: the entries
file is the contract, and the MSL source plus the static_asserts in
src/gpu/device.mm are the implementation.

Inputs:

  src/gpu/entries.json             declarative contract (roles, indices, sizes)
  include/tetopath/shader_contract.h  compile-time half of the same contract

Run with --check in the build and tests: it regenerates the manifest, compares
it byte for byte with the committed/build artifact, and checks the C++ header's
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

# The shared function-constant index space. Mirrors shader_contract.h kFc*;
# every entry may declare a subset, but never a different index for a name.
FUNCTION_CONSTANTS = {
    "aov_geometry": 0,
    "aov_surface": 1,
    "adaptive": 2,
    "images": 3,
    "mesh_bvh": 4,
}

# Which entry consumes which constants. The transport owns the full set; film
# reads the adaptive count map; the caustic trace consumes mesh/image data but
# has no AOV or adaptive state.
EXPECTED_FUNCTION_CONSTANTS = {
    "render_sample": set(FUNCTION_CONSTANTS.values()),
    "resolve_film": {FUNCTION_CONSTANTS["adaptive"]},
    "display_film": set(),
    "trace_caustic_photons": {FUNCTION_CONSTANTS["images"],
                              FUNCTION_CONSTANTS["mesh_bvh"]},
}


def fc_header_name(name):
    """aov_geometry -> kFcAovGeometry (the header scalar name)."""
    return "kFc" + "".join(part.capitalize() for part in name.split("_"))



def die(msg):
    sys.stderr.write("gen_metal_manifest: error: %s\n" % msg)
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


def validate_native_entry(entry):
    name = entry.get("name")
    if not name:
        die("entry with empty name")

    workgroup = [int(x) for x in entry.get("workgroup_size", [])]
    if len(workgroup) != 3:
        die("%s: workgroup_size must have three components" % name)

    structs = entry.get("structs", {})
    if not isinstance(structs, dict):
        die("%s: structs must be an object" % name)
    for key, size in structs.items():
        if int(size) <= 0:
            die("%s: struct %s has non-positive size" % (name, key))

    bindings = entry.get("bindings")
    if not isinstance(bindings, list) or not bindings:
        die("%s: bindings[] is missing or empty" % name)

    seen_keys = set()
    indices = []
    for b in bindings:
        key = (int(b.get("set", 0)), int(b.get("binding", 0)))
        if key in seen_keys:
            die("%s: duplicate set %d binding %d" % (name, key[0], key[1]))
        seen_keys.add(key)
        if "msl_index" not in b:
            die("%s: binding %s has no msl_index" % (name, key))
        if "msl_name" in b:
            die("%s: native entry must use msl_index, not msl_name" % name)
        indices.append(int(b["msl_index"]))
        if not b.get("type") or not b.get("role"):
            die("%s: binding %s is missing type or role" % (name, key))

    if len(set(indices)) != len(indices):
        die("%s: MSL buffer indices are not unique: %s" % (name, indices))
    if sorted(indices) != list(range(len(indices))):
        die("%s: native MSL indices must cover 0..%d, got %s"
            % (name, len(indices) - 1, sorted(indices)))

    fcs = entry.get("function_constants")
    if not isinstance(fcs, list):
        die("%s: function_constants[] is missing or not a list" % name)
    seen_indices = set()
    seen_names = set()
    normalized_fcs = []
    for fc in fcs:
        if not isinstance(fc, dict):
            die("%s: function_constants[] contains a non-object" % name)
        fname = fc.get("name")
        if not isinstance(fname, str) or not fname:
            die("%s: function constant with empty name" % name)
        if fname not in FUNCTION_CONSTANTS:
            die("%s: unknown function constant %r" % (name, fname))
        index = int(fc.get("index", -1))
        if index != FUNCTION_CONSTANTS[fname]:
            die("%s: function constant %s index %d != %d"
                % (name, fname, index, FUNCTION_CONSTANTS[fname]))
        if fc.get("type", "bool") != "bool":
            die("%s: function constant %s must be bool, got %r"
                % (name, fname, fc.get("type")))
        if index in seen_indices or fname in seen_names:
            die("%s: duplicate function constant %s" % (name, fname))
        seen_indices.add(index)
        seen_names.add(fname)
        normalized_fcs.append({"index": index, "name": fname, "type": "bool"})

    entry["workgroup_size"] = workgroup
    entry["structs"] = {k: int(v) for k, v in structs.items()}
    entry["bindings"] = sorted(bindings, key=lambda b: int(b["msl_index"]))
    entry["function_constants"] = sorted(normalized_fcs,
                                         key=lambda fc: fc["index"])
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
    expect("kContractSchema", manifest["schema"])
    expect("kTransportEntry", "render_sample")
    expect("kFilmEntry", "resolve_film")
    expect("kDisplayEntry", "display_film")
    expect("kWorkgroupX", 16)
    expect("kWorkgroupY", 16)
    expect("kFunctionConstantCount", len(FUNCTION_CONSTANTS))
    for fc_name, fc_index in FUNCTION_CONSTANTS.items():
        expect(fc_header_name(fc_name), fc_index)
        expect("kFcName" + fc_header_name(fc_name)[3:], fc_name)
    if c["kShaderVariantCap"] < 1:
        die("contract header %s: kShaderVariantCap must be >= 1"
            % header_path)

    transport = entries.get("render_sample")
    film = entries.get("resolve_film")
    if not transport or not film:
        die("contract header check: manifest is missing render_sample or resolve_film")

    for ename, want in EXPECTED_FUNCTION_CONSTANTS.items():
        entry = entries.get(ename)
        if not entry:
            continue
        got = {int(fc["index"]) for fc in entry.get("function_constants", [])}
        if got != want:
            die("contract header check: %s function constants %s != expected %s"
                % (ename, sorted(got), sorted(want)))
    for entry in entries.values():
        if (entry["name"] not in EXPECTED_FUNCTION_CONSTANTS and
                entry.get("function_constants")):
            die("contract header check: %s declares function constants but has "
                "no expected set" % entry["name"])

    for entry in (transport, film):
        wg = entry["workgroup_size"]
        if wg != [c["kWorkgroupX"], c["kWorkgroupY"], 1]:
            die("contract header check: %s workgroup %s != %dx%dx1"
                % (entry["name"], wg, c["kWorkgroupX"], c["kWorkgroupY"]))

    caustic_trace = entries.get(c.get("kCausticTraceEntry", ""))
    if caustic_trace:
        expect("kCausticWorkgroupX", caustic_trace["workgroup_size"][0])
        if caustic_trace["workgroup_size"] != [c["kCausticWorkgroupX"], 1, 1]:
            die("contract header check: %s workgroup %s != %dx1x1"
                % (caustic_trace["name"], caustic_trace["workgroup_size"],
                   c["kCausticWorkgroupX"]))
        expect("kCausticParamsBytes", caustic_trace["structs"]["CausticParams"])
        expect("kCausticPhotonBytes", caustic_trace["structs"]["Photon"])
        expect("kCausticTraceBindingCount", len(caustic_trace["bindings"]))

    expect("kTransportFrameBytes", transport["structs"]["Frame"])
    expect("kTriGeomBytes", transport["structs"]["TriGeom"])
    expect("kTriShadeBytes", transport["structs"]["TriShade"])
    expect("kNodeBytes", transport["structs"]["Node"])
    expect("kMaterialBytes", transport["structs"]["Material"])
    expect("kTextureBytes", transport["structs"]["Texture"])
    expect("kSdfBytes", transport["structs"]["OslSdf"])
    expect("kFilmFrameBytes", film["structs"]["FilmFrame"])

    for name, count in (("kTransportBindingCount", len(transport["bindings"])),
                        ("kFilmBindingCount", len(film["bindings"]))):
        expect(name, count)

    # The header's binding tables are the compile-time copy of these entries.
    text = read_text(header_path)
    tables = [(transport, "kTransportBindings"), (film, "kFilmBindings")]
    if caustic_trace:
        tables += [(caustic_trace, "kCausticTraceBindings")]
    for entry, table in tables:
        block = re.search(r"inline\s+constexpr\s+BindingSpec\s+%s\[\]\s*=\s*\{(.*?)\};"
                          % table, text, re.S)
        if not block:
            die("contract header %s: missing %s[]" % (header_path, table))
        rows = re.findall(r"\{\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*\"([^\"]+)\"\s*,"
                          r"\s*\"([^\"]+)\"\s*,\s*(true|false)\s*,\s*(\d+)\s*\}",
                          block.group(1))
        if len(rows) != len(entry["bindings"]):
            die("contract header %s: %s has %d rows, manifest has %d"
                % (header_path, table, len(rows), len(entry["bindings"])))
        for row, b in zip(rows, entry["bindings"]):
            want = (int(b["set"]), int(b["binding"]), int(b["msl_index"]),
                    b["type"], b["role"], bool(b["optional"]),
                    int(b.get("dummy_bytes", 0)))
            got = (int(row[0]), int(row[1]), int(row[2]), row[3], row[4],
                   row[5] == "true", int(row[6]))
            if got != want:
                die("contract header %s: %s row %r != manifest %r"
                    % (header_path, table, got, want))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--entries", default="src/gpu/entries.json")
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
        origin = raw.get("origin", "native-msl")
        if origin != "native-msl":
            die("%s: unknown origin %r (the SPIR-V family is archived)"
                % (name, origin))
        entries.append(validate_native_entry(raw))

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
            sys.stderr.write("gen_metal_manifest: error: %s is stale\n" % args.out)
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
