"""Long, single-session GPU captures. No validation layers or concurrent profiling."""
import argparse
import os
from pathlib import Path
import sys

from frontier_lab import Lab, require, read
from frontier_fixtures import save

GOAL = 16.67
WARM, COUNT = 120, 600
SEEDS = (4111, 12345, 9957)
FIXED = dict(rt_samples=2, rt_bounces=3, rt_motion=1, rt_cache=1, rt_light_tree=1,
             rt_reuse="PT", rt_guiding=1, rt_wavefront=1, rt_adaptive=1, vb_materials=1,
             tvb2=1, rt_upscale=1, rt_denoise=1)
LIMITS = dict(max_fixed_dynamic_hdr_mae=.01, max_fixed_dynamic_display_mae=.03,
              max_metal_sampled_bytes=2*1024**3, suggested_graph_p95_ms=GOAL)


def capture(args):
    for key in ("MTL_DEBUG_LAYER","MTL_SHADER_VALIDATION","MGIP_FRONTIER_TIMELINE",
                "MGIP_FRONTIER_TRACE_NO_TIMESTAMPS","MGIP_FRONTIER_NO_FEEDBACK","MGIP_VB2_SERIAL"):
        require(not os.getenv(key),"remove "+key+" before profiling")
    lab=Lab(args.viewer,args.root,(960,540),args.scene.parent)
    lab.env["FRONTIER_MEASURE_PROCESS"]="1"
    spec=dict(warm=WARM,frames=COUNT,limits=LIMITS,seeds=list(SEEDS),fixed=FIXED)
    save(args.root/"protocol.json",spec)
    # Leave trailing submissions for delayed timestamp readback. Measure
    # graph identities, never a slice of available (possibly gapped) samples.
    for i,seed in enumerate(SEEDS):
        for dynamic in ((0,1) if i%2==0 else (1,0)):
            name=("dynamic" if dynamic else "fixed")+str(i)
            print("recording",name,flush=True)
            lab.run(args.scene.stem,name,**FIXED,rt_seed=seed,rt_frame_ms=GOAL if dynamic else 0,
                    rt_frames=WARM+COUNT+4)
    for i in range(2):
        lab.run(args.scene.stem,"reference"+str(i),mode="PathTracing",pt_seed=18531+1408*i,
                pt_bounces=4,pt_block=16,pt_samples=256)
    lab.env.pop("FRONTIER_MEASURE_PROCESS")
    lab.env["MGIP_FRONTIER_TIMELINE"]="1"
    for dynamic in (0,1):
        lab.run(args.scene.stem,"trace"+str(dynamic),**FIXED,rt_seed=SEEDS[0],
                rt_frame_ms=GOAL if dynamic else 0,rt_frames=WARM+32)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--scene",type=Path,default=Path("out/sponza/camera.gltf"))
    parser.add_argument("--report-only",action="store_true")
    args=parser.parse_args()
    if not args.report_only:
        capture(args)
    from frontier_performance_report import evaluate
    evaluate(args.root,read(args.root/"protocol.json"))


if __name__=="__main__":
    main()
