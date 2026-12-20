#!/usr/bin/env python3
"""Pass boundary guard — A313/A314/A316/A319.

`src/render/features/*` must not read the frame's binding environment back off
`GPUDrivenRenderer`: that reverse dependency is what keeps a pass from moving
into its own module (A313), and per-feature getters are exactly the Service
Locator shape A319 forbids. Since AR-M02 the environment is published once per
frame in `src/render/graph/PassBindings.h` and reached through `PassContext::passBindings`.

Signals (counted over `src/render/features/*`):

  binding_getter   `m_renderer->get{Camera,Draw,GraphicsMaterial,LightingScene}ArgumentTable(`
                   `m_renderer->get{Scene,Display}Extent(`
                   `m_renderer->getTemporalFrameCounter(`
  renderer_deref   every `m_renderer->` site (A313 progress, ratchet only)
  renderer_include `#include "../GPUDrivenRenderer.h"` in a pass source (ratchet only);
                   a pass that no longer needs the renderer must not re-add it
  visibility_getter `m_renderer->getGPUCulling*(` sites: the remaining ring handles a pass
                   still asks the renderer for. They belong in VisibilityFrameData, so this
                   count is the migration target (ratchet only)

Ratchet model, same as `tools/check_rhi_boundary.py`:

  current_file_count <= baseline_file_count -> PASS
  new file (not in baseline) with count > 0  -> FAIL
  total > baseline total                     -> FAIL with the regression delta

`--update-baseline` refuses to increase any count, so a migration can only be
recorded after it actually removed call sites. Per-file counts are compared
unconditionally (a drop in one pass cannot pay for a new site in another), and a
missing baseline fails the check so deleting the file cannot disable the guard.

As of AR-M02-F the `binding_getter` signal is 0: the last exception
(`FlaxDDGIPass::plansFullOutputUpdate`, a predicate evaluated outside pass
execution) now takes the frame serial as an explicit argument. Any new
binding-environment read in `src/render/features` is therefore a hard failure, and a
per-file increase can never be paid for by a drop elsewhere.

Usage:
  python3 tools/check_pass_boundary.py --root .
  python3 tools/check_pass_boundary.py --root . --update-baseline
"""

import argparse
import json
import os
import re
import sys
from pathlib import Path

BASELINE_NAME = ".pass-boundary-baseline.json"
SCAN_DIRS = ["src/render/features"]

SIGNALS = {
    # Binding environment that PassBindings now owns.
    "binding_getter": re.compile(
        r"m_renderer->get(?:Camera|Draw|GraphicsMaterial|LightingScene)ArgumentTable\s*\("
        r"|m_renderer->get(?:Scene|Display)Extent\s*\("
        r"|m_renderer->getTemporalFrameCounter\s*\("
    ),
    # A313 progress metric: pass still holds/uses a GPUDrivenRenderer pointer.
    "renderer_deref": re.compile(r"m_renderer->"),
    # A313: once a pass is renderer-free it must not regain the dependency.
    "renderer_include": re.compile(r'#\s*include\s*[<"](?:[^">]*/)?(?:GPUDrivenRenderer|RenderPipelineRuntime|FrontierRenderer|HMobileRenderer|MobileRenderer)\.h[">]'),
    # A317 migration target: the culling handles a pass still reads off the renderer.
    "visibility_getter": re.compile(r"m_renderer->getGPUCulling[A-Za-z]*\s*\("),
}


def iter_sources(root):
    for scan_dir in SCAN_DIRS:
        base = root / scan_dir
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.suffix in (".h", ".cpp") and path.is_file():
                yield path


def scan(root):
    results = {name: {"total": 0, "files": {}} for name in SIGNALS}
    for path in iter_sources(root):
        rel = path.relative_to(root).as_posix()
        try:
            text = path.read_text(encoding="utf-8", errors="ignore")
        except OSError:
            continue
        for name, pattern in SIGNALS.items():
            counts = pattern.findall(text)
            if counts:
                results[name]["total"] += len(counts)
                results[name]["files"][rel] = len(counts)
    return results


def load_baseline(path):
    if not path.is_file():
        return {"version": 1, "signals": {}}
    return json.loads(path.read_text(encoding="utf-8"))


def compare(current, baseline):
    """Returns (failed, lines, regressions, new_signals).

    Per-file counts are compared unconditionally: a drop in one file must never pay
    for an increase in another (a compensating migration would otherwise keep the
    total flat while reintroducing the reverse dependency somewhere new).

    A signal that is absent from the baseline is a *new* signal. It fails the check
    because an unconstrained signal is not a guard, but `--update-baseline` may
    record it: extending the guard is an explicit action, not a silent one.
    """
    failed = False
    lines = []
    regressions = []
    new_signals = []
    signals = baseline.get("signals") or {}
    if not signals:
        return True, ["FAIL [baseline]: no baseline recorded; run --update-baseline "
                      "(a missing baseline must not disable the guard)"], [], []
    for name, data in current.items():
        if name not in signals:
            failed = True
            new_signals.append(name)
            lines.append(f"FAIL [{name}]: new signal with {data['total']} sites; "
                         "run --update-baseline to record it")
            continue
        base = signals[name]
        base_total = base.get("total", 0)
        base_files = base.get("files", {})
        increases = [(rel, base_files.get(rel, 0), count)
                     for rel, count in sorted(data["files"].items())
                     if count > base_files.get(rel, 0)]
        if data["total"] > base_total or increases:
            failed = True
            delta = data["total"] - base_total
            lines.append(f"FAIL [{name}]: {data['total']}/{base_total}"
                         + (f" (+{delta})" if delta > 0 else " (per-file increase)"))
            for rel, old, count in increases:
                lines.append(f"  REGRESSION {rel}: {count} (baseline {old})")
                regressions.append((name, rel, old, count))
        else:
            lines.append(f"PASS [{name}]: {data['total']}/{base_total}")
    return failed, lines, regressions, new_signals


RENDER_GROUPS = {
    "renderer", "pipelines", "features", "graph", "frame", "gpu_scene",
    "resources", "draw", "view", "raytracing", "diagnostics",
}
SOURCE_GROUPS = {"app", "animation", "core", "integration", "loader", "render", "rhi", "scene"}


def ownership_errors(root):
    src = root / "src"
    render = src / "render"
    features = render / "features"
    for folder in (*SOURCE_GROUPS, "common", "vulkan", "android"):
        if (root / folder).is_dir():
            yield f"{folder}: use src, platforms or third_party"
    for directory, allowed in ((src, SOURCE_GROUPS), (render, RENDER_GROUPS)):
        if directory.exists():
            for path in directory.iterdir():
                if path.is_dir() and path.name not in allowed:
                    yield f"{path.relative_to(root).as_posix()}: unowned directory"
    for directory in (src, root / "shaders"):
        for path in directory.rglob("*"):
            if path.suffix not in {".cpp", ".h", ".hpp", ".slang", ".mm", ".inl", ".c"}:
                continue
            name = path.relative_to(root).as_posix()
            if path.parent in (src, render, features):
                yield f"{name}: source must have an owner"
            if re.search(r"Phase\d+|Legacy|M60", path.stem, re.I) and path.is_relative_to(render):
                yield f"{name}: use a responsibility-specific name"
            code = path.read_text(encoding="utf-8", errors="replace")
            code = re.sub(r"//[^\n]*|/\*.*?\*/", "", code, flags=re.S)
            if re.search(r"\b(?:MGIP_M60_\w+|M60Trace|m60::)", code):
                yield f"{name}: sample configuration leaked into runtime"
            if path.is_relative_to(render):
                if not path.is_relative_to(features) and not path.is_relative_to(render / "graph"):
                    if re.search(r":\s*public\s+(?:ComputePassNode|RenderPassNode|LocalReadPhase|LocalSurfacePhase)\b", code):
                        yield f"{name}: concrete pass without feature owner"
                if path.is_relative_to(render / "pipelines") and re.search(r"\b\w+Feature\s*\.\s*\w+Pass\b", code):
                    yield f"{name}: pipeline accessed a feature's internal pass"
            for include in re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)', code, re.M):
                target = include.replace("\\", "/")
                base = root if target.startswith("src/") else src if target.split("/")[0] in SOURCE_GROUPS else path.parent
                resolved = (base / target).resolve()
                if path.is_relative_to(features) and resolved.is_relative_to(features):
                    if path.relative_to(features).parts[0] != resolved.relative_to(features).parts[0]:
                        yield f"{name}: cross-feature include {target}"
                if path.is_relative_to(src / "scene") and (resolved.is_relative_to(render) or resolved.is_relative_to(src / "rhi")):
                    yield f"{name}: CPU scene cannot depend on GPU code {target}"
                if path.is_relative_to(render) and any(resolved.is_relative_to(src / group) for group in ("app", "integration")):
                    yield f"{name}: renderer cannot depend on the host {target}"


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", default=".", help="project root (default: cwd)")
    parser.add_argument("--baseline", default=BASELINE_NAME,
                        help=f"baseline JSON path relative to --root (default: {BASELINE_NAME})")
    parser.add_argument("--update-baseline", action="store_true",
                        help="record the current counts, refusing any increase")
    args = parser.parse_args()

    root = Path(args.root).resolve()
    baseline_path = Path(args.baseline)
    if not baseline_path.is_absolute():
        baseline_path = root / baseline_path

    violations = sorted(ownership_errors(root))
    if violations:
        print("\n".join(violations))
        return 1
    current = scan(root)
    baseline = load_baseline(baseline_path)
    bootstrapping = not baseline.get("signals")
    failed, lines, regressions, new_signals = compare(current, baseline)
    for line in lines:
        print(line)
    if bootstrapping:
        print(f"WARNING: no baseline at {baseline_path}; "
              "this run fails until --update-baseline records the honest count")

    if args.update_baseline:
        # Bootstrapping writes the honest first snapshot and a new signal may be
        # recorded, but no existing count may ever increase.
        if regressions:
            print("\nERROR: --update-baseline refused: counts regressed.")
        else:
            out = {"version": 1,
                   "description": "Pass boundary ratchet (A313/A314/A316/A319). "
                                  "Counts may only decrease.",
                   "signals": {name: {"total": data["total"], "files": data["files"]}
                               for name, data in current.items()}}
            baseline_path.write_text(json.dumps(out, indent=2) + "\n", encoding="utf-8")
            print(f"\nBaseline updated: {baseline_path}")
            # The written snapshot is the new reference; the counts are no longer
            # a regression against themselves.
            failed = False

    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
