#!/usr/bin/env python3
"""tetopath — OSL corpus compatibility inventory (docs/design/29-osl-gpu-compiler.md O6,
docs/design/osomsl.md §8 and §12 item 3).

The real-world corpus is the 100 upstream `.osl` files under
`third_party/MaterialX`. This tool classifies them without claiming more than
the tree proves:

  * **Source inventory (always available).** Scan each shader for the language
    features this repository names in its design docs and classify each feature
    as `supported`, `partial`, `unsupported` or `renderer` (renderer-specific).
    This is an upper bound: a `partial` feature may still be inside the
    supported subset for a given file.
  * **Lowering result (when the pinned `oslc` is available).** Compile each
    standalone shader (a file with a `surface`/`shader`/`displacement`/
    `volume` declaration) and run `build/osl_compile_probe`, which reports the
    reader → IR → MSL-emitter result and the role that lowers. This is
    authoritative and overrides the source guess for promotion. MaterialX
    `genosl` function fragments are counted separately and not compiled.

The report is written as JSON plus Markdown under `build/osl_compat`. The
source-inventory aggregate for the checked-in MaterialX tree is checked against
`tests/osl/compat_baseline.json` so corpus or classifier drift is caught; extra
roots are report-only. Use `UPDATE=1` (or `--update`) only when the corpus or
the feature table deliberately changes. The pinned compiler can be built with
`tools/build_osl_toolchain.sh`.

Usage:
  tools/osl_compat.py [--root DIR]... [--out DIR] [--check|--update]
                      [--oslc PATH] [--probe PATH] [--include DIR]...
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

ENGINE = Path(__file__).resolve().parents[1]
DEFAULT_ROOT = ENGINE / "third_party" / "MaterialX"
DEFAULT_OUT = ENGINE / "build" / "osl_compat"
BASELINE = ENGINE / "tests" / "osl" / "compat_baseline.json"

STATE_ORDER = ("supported", "partial", "unsupported", "renderer")


@dataclass(frozen=True)
class Feature:
    key: str
    label: str
    state: str
    note: str
    patterns: tuple[re.Pattern[str], ...]


def rx(*patterns: str) -> tuple[re.Pattern[str], ...]:
    return tuple(re.compile(p) for p in patterns)


# The table is deliberately small and auditable: it names the features whose
# support the compiler gates already pin. Anything not listed stays
# unclassified rather than being guessed.
FEATURES: tuple[Feature, ...] = (
    # Closures (Stage B). The supported set is the one in
    # include/tetopath/osl_closure.h and osl_closure_smoke.
    Feature("closure_diffuse", "diffuse()", "supported",
            "Lambert, reuses the fixed cosine path (B2b2b)", rx(r"\bdiffuse\s*\(")),
    Feature("closure_microfacet", "microfacet()", "supported",
            "ggx reflection, anisotropic included (B2b13)", rx(r"\bmicrofacet\s*\(")),
    Feature("closure_reflection", "reflection()", "supported",
            "delta mirror with Schlick Fresnel (B2b3)", rx(r"\breflection\s*\(")),
    Feature("closure_refraction", "refraction()", "supported",
            "delta refraction / dielectric pair (B2b4)", rx(r"\brefraction\s*\(")),
    Feature("closure_transparent", "transparent()", "supported",
            "thin-wall pass-through (B2b2a/B2b18)", rx(r"\btransparent\s*\(")),
    Feature("closure_emission", "emission()", "supported",
            "additive emission (B2b2a)", rx(r"\bemission\s*\(")),
    Feature("closure_holdout", "holdout()", "supported",
            "shadow/alpha holdout (B2b2a)", rx(r"\bholdout\s*\(")),
    Feature("closure_sheen", "sheen_bsdf()", "supported",
            "additive sheen layer (B2b5)", rx(r"\bsheen_bsdf\s*\(")),
    Feature("closure_dielectric", "dielectric_bsdf()", "partial",
            "reflection-only coat, zero transmission tint (B2b15)",
            rx(r"\bdielectric_bsdf\s*\(")),
    Feature("closure_other", "other closures", "unsupported",
            "not in the closure transport set",
            rx(r"\b(subsurface|translucent|oren_nayar|phong|ward|westin|"
               r"ashikhmin|blinn)\s*\(", r"\bmicrofacet_[a-z0-9_]+\s*\(")),

    # Noise (O2).
    Feature("noise_supported", "noise family", "supported",
            "noise/snoise/cellnoise/hashnoise and periodic forms 1D-4D (O2)",
            rx(r"\b(noise|snoise|cellnoise|hashnoise|pnoise|psnoise|"
               r"pcellnoise|phashnoise)\s*\(")),
    Feature("noise_gabor", "gabor noise", "supported",
            "gabor 1D-4D scalar/triple, unfiltered and OSL's filtered default "
            "(do_filter=1)",
            rx(r"\"gabor\"", r"\b(gabornoise|gaborpnoise)\s*\(")),
    Feature("noise_family", "simplex/generic noise", "unsupported",
            "named O2 refusals",
            rx(r"\b(simplexnoise|usimplexnoise|genericnoise|genericpnoise)\s*\(")),
    Feature("noise_string", "noise(string, ...)", "partial",
            "string-selected kind is constant-folded; simplex/generic are "
            "named refusals",
            rx(r"\b(noise|pnoise|snoise|psnoise)\s*\(\s*\"")),

    # Textures and samplers (O2).
    Feature("texture2d", "texture()", "supported",
            "2D image through the Stage A/closure texture table (O2)",
            rx(r"\btexture\s*\(")),
    Feature("texture3d", "texture3d()", "supported",
            "3D volume through the Stage A/closure texture table; plan upload "
            "uses the .tvox container (O2)",
            rx(r"\btexture3d\s*\(")),
    Feature("environment", "environment()", "supported",
            "environment image (O2)", rx(r"\benvironment\s*\(")),
    Feature("gettextureinfo", "gettextureinfo()", "partial",
            "constant filename only (O2); resolution/channels/exists/"
            "subimages/miplevels/datawindow/displaywindow fold at plan time, "
            "other datanames are named errors",
            rx(r"\bgettextureinfo\s*\(")),

    # Differentials (O3).
    Feature("differential", "Dx/Dy/filterwidth/tangents", "supported",
            "straight-line values, dPdu/dPdv, calculatenormal, area (O3a/O3b)",
            rx(r"\b(Dx|Dy|filterwidth|calculatenormal|area)\s*\(",
               r"\bdPdu\b", r"\bdPdv\b")),
    Feature("differential_missing", "Dz/displace/bump", "unsupported",
            "named O3 refusals; geometric displacement is M5",
            rx(r"\bDz\s*\(", r"\b(displace|bump)\s*\(")),

    # Renderer services (Phase 7).
    Feature("raytype", "raytype()", "partial",
            "camera bit through the O4 hit payload; other ray types are named "
            "refusals",
            rx(r"\braytype\s*\(")),
    Feature("trace", "trace()", "renderer",
            "needs a renderer ray query and is not in the O1 runtime",
            rx(r"\btrace\s*\(")),
    Feature("attributes", "getattribute()/isconnected()/isconstant()", "renderer",
            "closed O2 set: osl:version, s/t, isconnected, isconstant; other "
            "standard namespaces are named refusals, other names are lookup "
            "misses",
            rx(r"\b(getattribute|isconnected|isconstant)\s*\(")),
    Feature("messages", "printf()/warning()/messages", "unsupported",
            "no debug ring yet (O1 refusal)",
            rx(r"\b(printf|fprintf|warning|error|setmessage|getmessage|"
               r"format)\s*\(")),
    Feature("transform", "transform()/spline()", "partial",
            "matrix form of transform/transformv/transformn plus the "
            "object/world/camera named-space forms, transpose/determinant, and "
            "spline/splineinverse with the six reference bases; "
            "screen/raster/shader spaces and the transformu/transformc "
            "colour/unit conversions are named refusals",
            rx(r"\b(transform|transformu|transformc|spline|splineinverse)\s*\(")),
    Feature("non_goals", "gather/pointcloud/surfacearea", "unsupported",
            "explicit project non-goals",
            rx(r"\b(gather|pointcloud|surfacearea)\s*\(")),

    # Arithmetic/type gaps that block real shaders.
    Feature("math_supported", "mod()/fmod()", "supported",
            "integer remainder and float fmod lower directly",
            rx(r"\b(mod|fmod)\s*\(")),
    Feature("math_missing", "step()/rint()", "partial",
            "smoothstep lowers directly; step/rint/remainder are not in the "
            "emitter op set",
            rx(r"\b(smoothstep|step|rint|remainder)\s*\(")),
    Feature("matrix_constructor", "matrix()", "partial",
            "16-scalar and float-diagonal constructors, transpose/determinant, "
            "matrix and object/world/camera named-space transforms; unsupported "
            "spaces are refused",
            rx(r"\bmatrix\s*\(")),
    Feature("colour_string", "color(\"...\")", "partial",
            "the hsv constructor lowers through osl_hsv_to_rgb; other colour "
            "spaces are named refusals",
            rx(r"\bcolor\s*\(\s*\"")),

    # Language surface.
    Feature("struct", "struct declarations", "supported",
            "emitted as an MSL struct with a stable tag",
            rx(r"\bstruct\s+[A-Za-z_]\w*")),
    Feature("array", "arrays", "partial",
            "reader/IR support; closure arrays are refused",
            rx(r"\b[A-Za-z_]\w*\s+[A-Za-z_]\w*\s*\[")),
    Feature("closure_array", "closure arrays", "unsupported",
            "named Stage B refusal", rx(r"\bclosure\s+(color|struct)[^;\n]*\[")),
    Feature("displacement_shader", "displacement shader", "unsupported",
            "the displacement role is M5 work", rx(r"(?m)^\s*displacement\s+\w")),
)

COMMENT_BLOCK = re.compile(r"/\*.*?\*/", re.S)
COMMENT_LINE = re.compile(r"//[^\n]*")

# MaterialX's `genosl` tree contains two kinds of `.osl` file: standalone
# shader units (`surface foo(...)`, `shader foo(...)`) and function/header
# fragments (`mx_microfacet.osl`, `lib/mx_flake.osl`) that the generator wraps
# in a shader before compiling. Only the former can go through `oslc` directly,
# so the lowering stage classifies the latter as fragments instead of counting
# them as compiler failures.
UNIT_RE = re.compile(r"(?m)^\s*(?:surface|shader|displacement|volume)\b")


def strip_comments(text: str) -> str:
    text = COMMENT_BLOCK.sub(" ", text)
    return COMMENT_LINE.sub(" ", text)


def classify_source(text: str) -> dict[str, list[str]]:
    """Return feature key -> matched lines (1-based) for one source file."""
    hits: dict[str, list[str]] = {}
    lines = strip_comments(text).splitlines()
    for feature in FEATURES:
        matched: list[str] = []
        for number, line in enumerate(lines, 1):
            if any(pattern.search(line) for pattern in feature.patterns):
                matched.append(str(number))
        if matched:
            hits[feature.key] = matched
    return hits


def is_shader_unit(text: str) -> bool:
    """True when the file declares a shader, not just helper functions."""
    return bool(UNIT_RE.search(strip_comments(text)))


def gather_sources(roots: list[Path]) -> list[Path]:
    sources: set[Path] = set()
    for root in roots:
        if root.is_file() and root.suffix == ".osl":
            sources.add(root.resolve())
        elif root.is_dir():
            sources.update(path.resolve() for path in root.rglob("*.osl"))
        else:
            raise SystemExit(f"osl_compat: corpus root not found: {root}")
    return sorted(sources, key=lambda path: relative_key(path))


def relative_key(path: Path) -> str:
    try:
        return path.relative_to(ENGINE).as_posix()
    except ValueError:
        return path.as_posix()


def compile_and_probe(sources: list[Path], oslc: str, probe: str,
                      cache: Path,
                      includes: list[str]) -> dict[str, dict[str, str]]:
    cache.mkdir(parents=True, exist_ok=True)
    results: dict[str, dict[str, str]] = {}
    pending: list[tuple[str, str]] = []  # (source path, .oso path)
    for source in sources:
        digest = hashlib.sha1(str(source).encode("utf-8")).hexdigest()[:10]
        target = cache / f"{source.stem}-{digest}.oso"
        command = [oslc, "-O1"]
        for include in includes:
            command += ["-I", include]
        command += ["-o", str(target), str(source)]
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode != 0:
            message = (result.stderr or result.stdout).strip().splitlines()
            results[str(source)] = {
                "status": "oslc",
                "role": "-",
                "detail": message[0] if message else "compilation failed",
            }
        else:
            pending.append((str(source), str(target)))
    if not pending:
        return results
    result = subprocess.run([probe, *(target for _, target in pending)],
                            capture_output=True, text=True)
    if result.returncode != 0:
        raise SystemExit(f"osl_compat: probe failed: {result.stderr.strip()}")
    by_target = {target: source for source, target in pending}
    for line in result.stdout.splitlines():
        fields = line.split("\t")
        if len(fields) != 4:
            continue
        status, path, role, detail = fields
        source = by_target.get(path)
        if source is None:
            continue
        results[source] = {"status": status, "role": role, "detail": detail}
    return results


def aggregate(entries: list[dict]) -> dict:
    feature_counts = {feature.key: 0 for feature in FEATURES}
    state_files = {state: 0 for state in STATE_ORDER}
    candidates = 0
    for entry in entries:
        keys = entry["features"]
        for key in keys:
            feature_counts[key] += 1
        used = [feature for feature in FEATURES if feature.key in keys]
        states = {feature.state for feature in used}
        if "renderer" in states:
            state_files["renderer"] += 1
        elif "unsupported" in states:
            state_files["unsupported"] += 1
        elif "partial" in states:
            state_files["partial"] += 1
        else:
            state_files["supported"] += 1
            candidates += 1
    used_features = {
        feature.key: feature_counts[feature.key]
        for feature in FEATURES if feature_counts[feature.key]
    }
    return {
        "files": len(entries),
        "shader_units": sum(1 for entry in entries if entry.get("unit") == "shader"),
        "fragments": sum(1 for entry in entries if entry.get("unit") == "fragment"),
        "promotion_candidates": candidates,
        "files_by_state": state_files,
        "feature_files": used_features,
    }


def in_default_corpus(entry: dict) -> bool:
    """The committed baseline covers the checked-in MaterialX tree only.

    Extra roots (for example the opt-in `library/osl` shader library) improve
    the report but are not reproducible build inputs, so they must not make
    `--check` fail on a machine that does not have them.
    """
    prefix = relative_key(DEFAULT_ROOT.resolve()) + "/"
    return entry["file"].startswith(prefix)


def baseline_view(report: dict) -> dict:
    aggregate_data = aggregate(
        [entry for entry in report["entries"] if in_default_corpus(entry)])
    return {
        "files": aggregate_data["files"],
        "shader_units": aggregate_data["shader_units"],
        "fragments": aggregate_data["fragments"],
        "promotion_candidates": aggregate_data["promotion_candidates"],
        "files_by_state": aggregate_data["files_by_state"],
        "feature_files": aggregate_data["feature_files"],
    }


def render_markdown(report: dict) -> str:
    aggregate_data = report["aggregate"]
    lines = [
        "# OSL corpus compatibility report",
        "",
        "Generated by `tools/osl_compat.py`. Source-level classifications are "
        "upper bounds; the lowering column is authoritative when `oslc` was "
        "available.",
        "",
        f"- sources: **{aggregate_data['files']}** "
        f"(**{aggregate_data['shader_units']}** standalone, "
        f"**{aggregate_data['fragments']}** fragments)",
        f"- promotion candidates (no partial/unsupported feature): "
        f"**{aggregate_data['promotion_candidates']}**",
        "",
        "## Features",
        "",
        "| Feature | State | Files | Note |",
        "|---|---|---:|---|",
    ]
    counts = aggregate_data["feature_files"]
    for feature in FEATURES:
        if feature.key not in counts:
            continue
        lines.append(
            f"| `{feature.key}` | {feature.state} | {counts[feature.key]} | "
            f"{feature.note} |")
    lowered = report.get("lowering")
    if lowered:
        units = {path: value for path, value in lowered.items()
                 if value["status"] != "fragment"}
        ok = sum(1 for value in units.values() if value["status"] == "ok")
        status_counts: dict[str, int] = {}
        for value in units.values():
            status_counts[value["status"]] = status_counts.get(value["status"], 0) + 1
        summary = ", ".join(f"{status}={count}"
                            for status, count in sorted(status_counts.items()))
        lines += ["", "## Lowering (`oslc` + `osl_compile_probe`)", "",
                  f"- lowered: **{ok}** / {len(units)} standalone shaders",
                  f"- status: {summary or '—'}",
                  f"- fragments skipped: "
                  f"**{len(lowered) - len(units)}**", ""]
        for path in sorted(units):
            result = units[path]
            detail = result["detail"]
            lines.append(f"- `{relative_key(Path(path))}`: "
                         f"{result['status']} ({result['role']}) {detail}")
    else:
        lines += ["", "## Lowering (`oslc` + `osl_compile_probe`)", "",
                  "Not run: the pinned `oslc` was not available. "
                  "Source inventory only."]
    lines += ["", "## Files", "", "| Source | Unit | Features |",
              "|---|---|---|"]
    for entry in report["entries"]:
        keys = ", ".join(f"`{key}`" for key in entry["features"]) or "—"
        lines.append(f"| `{entry['file']}` | {entry.get('unit', '?')} | {keys} |")
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", action="append", type=Path,
                        help="corpus root (repeatable; default: MaterialX)")
    parser.add_argument("--out", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--oslc", help="path to oslc (enables lowering stage)")
    parser.add_argument("--probe", help="path to osl_compile_probe")
    parser.add_argument("--include", action="append", default=[],
                        help="extra oslc include directory (repeatable)")
    parser.add_argument("--check", action="store_true",
                        help="fail when the source inventory drifts from the "
                             "committed baseline")
    parser.add_argument("--update", action="store_true",
                        help="rewrite the committed baseline")
    args = parser.parse_args()

    if args.check and args.update:
        raise SystemExit("osl_compat: --check and --update are exclusive")
    roots = args.root or [DEFAULT_ROOT]
    sources = gather_sources(roots)
    if not sources:
        raise SystemExit(f"osl_compat: no .osl sources under {roots}")

    entries = []
    kinds: dict[Path, bool] = {}
    for source in sources:
        text = source.read_text(encoding="utf-8", errors="replace")
        unit = is_shader_unit(text)
        kinds[source] = unit
        entries.append({
            "file": relative_key(source),
            "unit": "shader" if unit else "fragment",
            "features": sorted(classify_source(text)),
        })

    report: dict = {
        "generated_by": "tools/osl_compat.py",
        "compiler": None,
        "aggregate": aggregate(entries),
        "entries": entries,
    }

    if args.oslc:
        probe = args.probe or str(ENGINE / "build" / "osl_compile_probe")
        if not Path(probe).exists():
            raise SystemExit(f"osl_compat: probe not found: {probe} "
                             "(run ./build.sh first)")
        lowering: dict[str, dict[str, str]] = {
            str(source): {
                "status": "fragment",
                "role": "-",
                "detail": "no shader declaration; header/function fragment",
            }
            for source, unit in kinds.items() if not unit
        }
        lowering.update(compile_and_probe(
            [source for source in sources if kinds[source]],
            args.oslc, probe, args.out / "oso", args.include))
        report["lowering"] = lowering
        report["compiler"] = Path(args.oslc).name

    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / "report.json").write_text(
        json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    (args.out / "report.md").write_text(render_markdown(report),
                                        encoding="utf-8")

    view = baseline_view(report)
    if args.update or os.environ.get("UPDATE") == "1":
        BASELINE.parent.mkdir(parents=True, exist_ok=True)
        BASELINE.write_text(json.dumps(view, indent=2, sort_keys=True) + "\n",
                            encoding="utf-8")
        print(f"osl_compat: wrote {BASELINE}")
        return 0
    if args.check:
        if not BASELINE.exists():
            raise SystemExit(f"osl_compat: baseline missing: {BASELINE}")
        expected = json.loads(BASELINE.read_text(encoding="utf-8"))
        if expected != view:
            print("FAIL: OSL corpus inventory drifted from "
                  f"{BASELINE.relative_to(ENGINE)}", file=sys.stderr)
            for key in sorted(set(expected) | set(view)):
                if expected.get(key) != view.get(key):
                    print(f"  {key}: expected {expected.get(key)!r}, "
                          f"got {view.get(key)!r}", file=sys.stderr)
            return 1
        print(f"osl_compat: {view['files']} sources "
              f"({view['shader_units']} shaders, {view['fragments']} fragments), "
              f"{view['promotion_candidates']} promotion candidates")
    else:
        counts = ", ".join(f"{key}={value}"
                           for key, value in sorted(view["files_by_state"].items()))
        print(f"osl_compat: {view['files']} sources "
              f"({view['shader_units']} shaders, {view['fragments']} fragments; "
              f"{counts}); report: {args.out / 'report.md'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
