"""Run the real Blender motion, deformation, reflection and feature regressions.

Use a fresh output directory. Each test runs in a factory session. The filter
check reads the native per-frame dispatch log, independently of the add-on UI.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import math
import time

from frontier_fixtures import save
from frontier_lab import validation_errors
from frontier_preview import digest
from frontier_wavefront import lines

SCRIPTS = Path(__file__).resolve().parents[2] / "tools" / "blender"
FILTERS = {"metalfx": "MTL4FXTemporalDenoisedScaler", "reblur": "REBLUR_DIFFUSE_SPECULAR"}
CASES = ("motion", "deformation", "reflection", "features")


def audit(text, case, expected, env):
    failures = validation_errors(text, env)
    success = ("MGIP features" if case == "features" else "Frontier " + case) + " passed"
    if success not in text:
        failures.append("Missing " + success)
    frames = re.findall(r"\[FrontierRT\] frame=\d+ extent=\S+ [^\n]*?denoiser=(\S+) dispatches=(\d+)", text)
    if not frames or any(f != expected or int(n) < 1 for f, n in frames):
        failures.append("Missing native " + expected + " dispatches or unexpected filter")
    if case == "motion" and len(frames) < 78:
        failures.append("Incomplete motion sequence")
    programs=lines(text,"FrontierPrograms")
    creation=lines(text,"FrontierProgramBuild")
    waits=[float(x["ms"]) for x in lines(text,"FrontierFrameWait")]
    if env.get("MGIP_TEST_FRONTIER_PROGRAMS")=="1":
        expected_stages=[(1,0,0)]
        if case=="features":
            expected_stages.extend([(3,0,1),(0,0,0),(2,1,0),
                                    (0,1,1),(0,0,1),(0,0,0),(0,1,1),(0,1,0)])
            if "Frontier program switches passed" not in text:
                failures.append("Missing mid-session program switches")
        if programs!=[dict(created=str(n),wave=str(w),reuse=str(r),unified="0")
                      for n,w,r in expected_stages]:
            failures.append("Unexpected program creation "+str(programs))
        ids=[int(v["id"]) for v in creation]
        stages=[0,3,4,5,1,2] if case=="features" else [0]
        if ids!=stages or any(not 0<=float(v["host_ms"])<math.inf for v in creation):
            failures.append("Unexpected shader builds "+str(creation))
        if case=="motion" and (not waits or any(not 0<=v<90000 for v in waits)):
            failures.append("Missing frame waits or motion timeout")
    return dict(frames=len(frames), programs=programs, creation=creation, waits_ms=waits, errors=failures,
                observations=[s for s in text.splitlines() if s.startswith(("Reflected pixels ", "Deform ", success))])


def run(args):
    args.output.mkdir(parents=True, exist_ok=False)
    env = dict(os.environ, MGIP_FRONTIER_STATS="1")
    env.pop("PYTHONOPTIMIZE", None)
    env.pop("MGIP_TEST_FRONTIER_PROGRAMS",None)
    if args.programs:
        env["MGIP_TEST_FRONTIER_PROGRAMS"]="1"
    if args.validation:
        env.update(MTL_DEBUG_LAYER="1", MTL_SHADER_VALIDATION="1", MTL_SHADER_VALIDATION_REPORT_TO_STDERR="1")
    settings = {k: v for k, v in env.items() if k.startswith(("MTL_", "MGIP_FRONTIER_", "MGIP_TEST_FRONTIER_"))}
    report = dict(library=digest(args.library), environment=digest(Path(env["MGIP_ENVIRONMENT_PATH"])),
                  settings=settings, runs={})
    for selected in args.filters:
        env["MGIP_FRONTIER_DENOISER"] = selected
        for case in args.cases:
            name = selected + "-" + case
            script = "features_test.py" if case == "features" else "frontier_" + case + "_test.py"
            command = [str(args.blender), "-b", "--factory-startup", "--python-exit-code", "1",
                       "-P", str(SCRIPTS / script), "--", str(args.library.resolve())]
            if case == "features":
                command.append("Frontier")
            path = args.output / (name + ".log")
            start=time.monotonic()
            with path.open("wb") as f:
                status = subprocess.run(command, env=env, stdout=f, stderr=subprocess.STDOUT).returncode
            row = audit(path.read_text(errors="replace"), case, FILTERS[selected], env)
            row.update(status=status, command=command, selector=selected, script=digest(SCRIPTS / script),
                       process_seconds=time.monotonic()-start)
            report["runs"][name] = row
            print(name, status, row["frames"], row["errors"][:1], flush=True)
            save(args.output / "blender.json", report)
    bad = [name for name, row in report["runs"].items() if row["status"] or row["errors"]]
    if bad:
        raise SystemExit("Failed Blender tests " + ", ".join(bad))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("library", type=Path)
    cli.add_argument("output", type=Path)
    cli.add_argument("--blender", type=Path, default=Path("/Applications/Blender.app/Contents/MacOS/Blender"))
    cli.add_argument("--cases", nargs="+", choices=CASES, default=CASES)
    cli.add_argument("--filters", nargs="+", choices=FILTERS, default=list(FILTERS))
    cli.add_argument("--validation", action="store_true")
    cli.add_argument("--programs", action="store_true",
                     help="verify cold pipeline counts and live reuse/wavefront toggles")
    run(cli.parse_args())
