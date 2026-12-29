"""X03. One sustained HybridRT session, without window presentation or frame generation."""
import argparse
import copy
import json
import platform
import os
from pathlib import Path
import re
import sys
import time

import numpy as np

from frontier_fixtures import save
from frontier_geometry import command
from frontier_lab import require, read, run_viewer, validation_errors
from frontier_performance import WARM, FIXED, LIMITS, GOAL
from frontier_performance_report import percentiles
from frontier_preview import assets, digest, pixels
from frontier_scene_performance import MODES
from frontier_wavefront import lines

MIB = 1 << 20
# Compare medians across the measured run; exclude startup from the drift
# estimate only. Peak checks and worst-frame reporting include startup.
MAX_DRIFT = dict(device_bytes=16*MIB,resident_bytes=64*MIB)
OPTIONS = dict(pipeline="Frontier",frontier_mode="HybridRT",**FIXED,rt_frame_ms=GOAL,rt_seed=4111,
               rt_frames=WARM,vt_stream=1,vt_storage="Atlas",frustum=1,occlusion=1,**MODES["limited"])


def memory_trend(values):
    v = np.asarray(values,dtype=np.int64)
    require(np.min(v)>0,"missing memory samples")
    part = max(1, len(v)//5)
    early = float(np.median(v[:part]))
    late = float(np.median(v[-part:]))
    return dict(first=int(v[0]),last=int(v[-1]),max=int(v.max()),min=int(v.min()),
                early=early,late=late,drift=late-early,blocks=len(v),
                growth_per_block=float(np.polyfit(np.arange(len(v)),v,1)[0]) if len(v)>1 else None)


def audit(log, meta, seconds, *, joint):
    bench = meta["benchmark"]
    total, warm = bench["frames"], bench["warmup"]
    blocks = lines(log,"FrontierBench")
    require(1 <= seconds <= 86400 and bench["seconds"] >= seconds and total >= 120 and
            total == len(blocks)*120 and len(bench["fps_per_120_frames"]) == len(blocks) and
            warm > 0 and abs(bench["fps"]*bench["seconds"]-total) < .001, "incomplete soak")
    require(warm == meta["rt_frames"] and meta["scene_uploads"] == 1 and meta["async_visibility"]
            and meta["tvb2_active"] and meta["mode"] == "HybridRT","unexpected route")
    require([int(x["frames"]) for x in blocks] == list(range(120,total+1,120)),
            "lost 120-frame block")
    rates = np.asarray(bench["fps_per_120_frames"])
    require(np.all(np.isfinite(rates)) and min(rates)>0 and min(rates) == bench["min_block_fps"] and
            np.allclose(rates,[float(b["fps"]) for b in blocks],rtol=0,atol=.0051) and
            abs((120/rates).sum()-bench["seconds"]) < .01,"invalid throughput samples")
    elapsed = np.cumsum(120/rates)
    recorded = np.array([float(b["worst_record_ms"]) for b in blocks])
    require(np.allclose(elapsed,[float(b["elapsed"]) for b in blocks],rtol=0,atol=.00051)
            and np.allclose(np.minimum.accumulate(rates), [float(b["min"]) for b in blocks],
                            rtol=0,atol=.0051)
            and np.allclose(120*np.arange(1,len(blocks)+1)/elapsed, [float(b["mean"]) for b in blocks],
                            rtol=0,atol=.0051), "inconsistent block timing")
    require(int(blocks[-1]["worst_record_frame"]) == bench["worst_record_frame"] and
            0 < bench["worst_record_frame"] <= total and bench["worst_record_ms"] > 0 and
            np.all(np.diff(recorded) >= 0) and abs(recorded[-1]-bench["worst_record_ms"]) <= .0000051,
            "missing worst recording time")
    trends = {key:memory_trend([int(r[key]) for r in blocks]) for key in MAX_DRIFT}
    for key,item in trends.items():
        require(item["max"] == bench["peak_block_"+key],"incorrect block peak")
    require(all(0 < int(r["worst_record_frame"]) <= int(r["frames"]) for r in blocks),
            "invalid block index")
    n = total+warm
    # The last in-flight slots retire at teardown. Verify completeness and
    # uniqueness by graph ID even if a resized graph retires out of order.
    samples = np.zeros((n,6))
    counters = dict(guided=0,cache_hits=0,reused=0)
    for line in log.splitlines():
        if not line.startswith("[FrontierSoak] "):
            continue
        r = dict(re.findall(r"(\w+)=([^\s]+)",line))
        i = int(r["graph"])-1
        require(0 <= i < n and not samples[i,0],"duplicate or unexpected graph ID")
        samples[i] = [float(r[k]) for k in ("gpu_ms","lighting_ms","allocated_bytes","scale","rays","paths")]
        require(not int(r["mismatches"]),"reprojection mismatch")
        if i>=warm:
            for key in counters:
                counters[key]+=int(r[key])
    require(np.isfinite(samples).all() and np.all(samples>0),"missing graph or device samples")
    worst = int(np.argmax(samples[:,0]))
    steady = samples[warm:]
    graph = percentiles(steady[:,0])
    failures = []
    for key,limit in MAX_DRIFT.items():
        if trends[key]["drift"] > limit:
            failures.append(key+" drift")
    require(meta["backend"] in ("metal","d3d12") and (meta["width"],meta["height"])==(960,540) and
            meta["pipeline"]=="Frontier" and meta["channel"]=="Beauty" and meta["denoised"] and
            meta["camera"]=="scene", "unexpected camera or output")
    if joint:
        expected = "MTL4FXTemporalDenoisedScaler" if meta["backend"]=="metal" else "REBLUR_DIFFUSE_SPECULAR"
        require(meta["denoiser"] == expected and warm == WARM and abs(meta["rt_frame_ms"]-GOAL)<.0001 and
                meta["rt_seed"]==OPTIONS["rt_seed"] and meta["rays_per_lobe"]==OPTIONS["rt_samples"] and
                meta["max_bounces"]==OPTIONS["rt_bounces"] and
                np.all((samples[:,3] >= .5) & (samples[:,3] <= 1)) and
                all(meta[k] for k in ("rt_wavefront","rt_cache","rt_guiding","rt_upscale","rt_light_tree",
                                      "vb_materials","rt_motion","rt_denoise","rt_adaptive")) and
                meta["rt_reuse"]==2 and min(counters.values())>0,"inactive joint lighting")
        s, q, v = meta["stream"],meta["residency"],meta["vt"]
        c = s["culling"]
        require(c["frame"] == n and c["token"]>0 and c["input"]==s["selected"] and
                c["visible"]+c["frustum"]+c["occlusion"]==c["input"], "stale final culling")
        require(s["frame"] == q["frames"] == n and s["ready"] and not s["pending_geometry"] and
                s["rt"]["pages"]==s["pages"] and s["rt"]["version"]==s["version"] and
                s["rt"]["builds"] and v["uploads"] and s["admission"]["denied"] and
                not (s["failed"] or s["rt"]["failures"] or q["over_frames"] or
                     meta["memory"]["failures"] or s["admission"]["conflicts"]) and
                q["status"]=="within" and q["peak"] <= q["budget"] and
                q["budget"] == OPTIONS["vg_resident_mb"]*MIB, "invalid joint residency")
        if meta["backend"]=="metal" and samples[:,2].max()>LIMITS["max_metal_sampled_bytes"]:
            failures.append("device peak")
    else:
        require(meta["backend"]=="d3d12" and meta["denoiser"]=="REBLUR_DIFFUSE_SPECULAR" and warm==32 and
                meta["rays_per_lobe"]==1 and meta["max_bounces"]==1 and meta["restir"] and
                meta["cycles_lights"] and meta["environment_intensity"]==0, "unexpected Bistro protocol")
        if min(rates)<60:
            failures.append("Bistro block below 60 FPS")
    return dict(backend=meta["backend"],errors=failures,complete_hour=seconds>=3600 and len(blocks)>=5,
                frames=total,warmup=warm,seconds=bench["seconds"],throughput=bench["fps"],
                min_block_fps=float(min(rates)),blocks_below_60=int(np.sum(rates<60)),
                gpu_ms=graph,lighting_ms=percentiles(steady[:,1]),overrun=float(np.mean(steady[:,0]>GOAL)),
                target_met=graph["p95"]<=GOAL,worst_gpu_graph=worst+1,worst_gpu_ms=float(samples[worst,0]),
                worst_record_frame=bench["worst_record_frame"],worst_record_ms=bench["worst_record_ms"],
                scale_range=[float(steady[:,3].min()),float(steady[:,3].max())],
                path_count=int(steady[:,5].sum()),peak_device_bytes=int(samples[:,2].max()),
                blocks=trends,counters=counters)



def record(args):
    for key in ("MTL_DEBUG_LAYER","MTL_SHADER_VALIDATION","MGIP_FRONTIER_TIMELINE","MGIP_VB2_SERIAL",
                "MGIP_FRONTIER_STATS","MGIP_FRONTIER_NO_FEEDBACK","MGIP_FRONTIER_TRACE_NO_TIMESTAMPS"):
        require(not os.getenv(key),"disable "+key+" before long runs")
    root = args.root
    root.mkdir(parents=True,exist_ok=True)
    require(not (root/"render.log").exists(), "use a fresh directory")
    model, pages = root/"sponza.fscene",root/"sponza.fvg"
    env = dict(os.environ,MGIP_STRICT_HDR="1",MGIP_FRONTIER_SOAK="1",MGIP_FRONTIER_STREAM_TRACE="1",
               MGIP_FRONTIER_DENOISER="metalfx" if sys.platform=="darwin" else "reblur")
    archive = command(args.viewer,args.scene,"--build-geometry",pages,"--scene-data",model)
    invocation = [str(args.viewer),str(model),"--scene-camera","--geometry",str(pages),
                  "--geometry-cut","stream","--extent","960x540","--benchmark-seconds",str(args.seconds),
                  "--output",str(root/"image.png"),"--hdr",str(root/"image.pfm")]
    invocation.extend(f"{k}={v}" for k,v in OPTIONS.items())
    save(root/"request.json",dict(command=invocation,settings=OPTIONS,seconds=args.seconds,
         os=platform.platform(),machine=platform.machine(),
         limits=dict(drift=MAX_DRIFT,**LIMITS),inputs=assets(args.scene),archive=archive,
         pages=digest(pages),model=digest(model),viewer=digest(args.viewer),
         environment={k:v for k,v in env.items() if k.startswith(("MGIP_FRONTIER_", "MTL_"))}))
    start = time.monotonic()
    try:
        run_viewer(invocation, root, env, args.seconds+600)
    finally:
        save(root/"wall_time.json",dict(seconds=time.monotonic()-start))


def evaluate(root):
    log = (root/"render.log").read_text(errors="replace")
    request = read(root/"request.json")
    require(request["settings"]==OPTIONS and request["limits"]==dict(drift=MAX_DRIFT,**LIMITS) and
            request["environment"]["MGIP_FRONTIER_SOAK"]=="1" and
            request["pages"]==digest(root/"sponza.fvg") and request["model"]==digest(root/"sponza.fscene"),
            "wrong protocol")
    errors = validation_errors(log,{})
    require(not errors, str(errors[:2]))
    meta = read(root/"image.pfm.json")
    stdout = json.loads(next(line for line in reversed((root/"stdout.log").read_text().splitlines())
                             if line.startswith('{"')))
    require(all(meta[k]==v for k,v in stdout.items()), "inconsistent output metadata")
    for file in ("image.pfm","image.png"):
        data = pixels(root/file)
        require(data.shape==(540,960,3) and np.isfinite(data).all() and data.std()>.01, "invalid final color")
    result = audit(log,meta,request["seconds"],joint=True)
    result["files"] = {name:digest(root/name) for name in ("request.json","stdout.log","render.log",
                                                          "image.png","image.pfm","image.pfm.json","wall_time.json")}
    result["wall_seconds"] = read(root/"wall_time.json")["seconds"]
    require(result["wall_seconds"] >= result["seconds"], "measurement longer than process lifetime")
    save(root/"soak.json",result)
    print(result["frames"],"frames",result["seconds"],"seconds",result["gpu_ms"],
          "complete hour",result["complete_hour"],flush=True)
    require(not result["errors"],str(result["errors"]))


def negative_tests(root):
    """Check the auditor with mutations of a genuine pilot. Never rewrite captures."""
    log = (root/"render.log").read_text(errors="replace")
    meta = read(root/"image.pfm.json")
    duration = read(root/"request.json")["seconds"]
    base = audit(log,meta,duration,joint=True)
    require(not base["errors"],"need a successful pilot")
    sample = next(s for s in log.splitlines() if s.startswith("[FrontierSoak] "))
    block = next(s for s in log.splitlines() if s.startswith("[FrontierBench] "))
    rejected = []
    def reject(label, changed_log=log, changed_meta=meta, seconds=duration):
        try:
            result = audit(changed_log,changed_meta,seconds,joint=True)
            if not result["errors"]:
                raise AssertionError("accepted "+label)
        except ValueError:
            pass
        rejected.append(label)
    reject("missing sample",log.replace(sample,"",1))
    reject("duplicate sample",log+"\n"+sample)
    reject("missing block",log.replace(block,"",1))
    reject("short run",seconds=int(base["seconds"])+1)
    reject("reprojection mismatch",log.replace(sample,sample.replace("mismatches=0","mismatches=1"),1))
    reject("absent timer",log.replace(sample,re.sub(r"gpu_ms=\S+", "gpu_ms=0",sample),1))
    reject("elapsed time",log.replace(block,re.sub(r"elapsed=\S+","elapsed=0",block),1))
    reject("different filter",changed_meta=dict(meta,denoiser="none"))
    reject("disabled reuse",changed_meta=dict(meta,rt_reuse=0))
    reject("stale culling",changed_meta=dict(meta,stream=dict(meta["stream"],culling=dict(
           meta["stream"]["culling"],frame=0))))
    reject("second upload",changed_meta=dict(meta,scene_uploads=2))
    lost = copy.deepcopy(meta)
    lost["benchmark"]["fps_per_120_frames"].pop()
    reject("missing rate",changed_meta=lost)
    for key,limit in MAX_DRIFT.items():
        require(memory_trend([MIB]*6+[MIB+limit+1]*2)["drift"] > limit, "undetected leak "+key)
        require(memory_trend([MIB,2*MIB,MIB,2*MIB,MIB])["drift"]==0, "false leak "+key)
    save(root/"rejections.json",dict(rejected=rejected,drift_limits=MAX_DRIFT))
    print(len(rejected),"invalid sessions rejected, memory trend checks passed")


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer",type=Path)
    parser.add_argument("root",type=Path)
    parser.add_argument("--seconds",type=int,default=3600)
    parser.add_argument("--scene",type=Path,default=Path("out/sponza/camera.gltf"))
    parser.add_argument("--report-only",action="store_true")
    parser.add_argument("--negative-tests",action="store_true",help="audit copies in memory after a pilot")
    options = parser.parse_args()
    if not 1 <= options.seconds <= 86400:
        parser.error("expected 1 to 86400 seconds")
    if not options.report_only:
        record(options)
    evaluate(options.root)
    if options.negative_tests:
        negative_tests(options.root)
