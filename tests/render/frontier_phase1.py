"""Run the native Phase 1 regression suite serially on a single GPU.

This runner records individual outcomes, not a release sign-off. The Sponza
long test, multi-view comparisons, default build, CTest and Blender checks
have separate entry points documented in frontier-goal.md.
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import time

from frontier_fixtures import save
from frontier_preview import digest

CASES = dict(
    replay=["fixtures","channels"], materials=[], normals=[], bsdf=[], media=[], modes=[],
    wavefront=["layout","bounces","queues","matrix","features"],
    cache=["records","motion","separated","quality","performance"],
    restir=["distribution","stages","shifts"], reuse_quality=[],
    guiding=["records","probability","movement"], guide_quality=["quality","performance"],
    timeline=["trace","present"], budget=["limits","pressure"], joint=[],
)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer",type=Path)
    parser.add_argument("root",type=Path)
    parser.add_argument("--only",nargs="+",choices=CASES)
    args=parser.parse_args()
    cases = {}
    for family in args.only or CASES:
        for test in CASES[family] or [None]:
            key=family+("-"+test if test else "")
            cases[key]=(family, ["--test",test] if test else [])
    run_suite(args, cases)


def run_suite(args, cases, *, separate_logs=False):
    args.root.mkdir(parents=True,exist_ok=True)
    script=Path(__file__).resolve().parent
    env=dict(os.environ,MGIP_STRICT_HDR="1")
    report=dict(viewer=digest(args.viewer),filters=env.get("MGIP_FRONTIER_DENOISER","default"),runs={})
    for key,(family,options) in cases.items():
        folder=args.root/key
        # Phase 2 tests may require a previously nonexistent output directory.
        log=args.root/(key+".log") if separate_logs else folder/"test.log"
        log.parent.mkdir(parents=True,exist_ok=True)
        command=[sys.executable,str(script/("frontier_"+family+".py")),str(args.viewer),str(folder),*options]
        start=time.monotonic()
        with log.open("w") as stream:
            status=subprocess.run(command,env=env,stdout=stream,stderr=subprocess.STDOUT).returncode
        report["runs"][key]=dict(command=command,status=status,seconds=time.monotonic()-start)
        save(args.root/"suite.json",report)
        print(key,"passed" if status==0 else "failed",flush=True)
        if status:
            print(log.read_text(errors="replace")[-420:],flush=True)
    failures=[key for key,r in report["runs"].items() if r["status"]]
    if failures:
        raise SystemExit("Failed cases: "+", ".join(failures))


if __name__=="__main__":
    main()
