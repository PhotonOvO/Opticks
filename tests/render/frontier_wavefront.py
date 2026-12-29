"""Exercise the shared queue layout and compare both Hybrid integrators on the GPU."""
import argparse
from pathlib import Path
import re

import numpy as np

from frontier_fixtures import camera, save
from frontier_media import media
from frontier_performance import FIXED
from frontier_lab import Lab, compare_views, heatmap, read, require


def lines(text, tag, key=None):
    return [dict(re.findall(r'(\w+)=([^\s]+)', line)) for line in text.splitlines()
            if line.startswith("["+tag+"] ") and (key is None or key+"=" in line)]


def pair(lab, scene, name, **overrides):
    options = dict(rt_view="Noisy", rt_frames=8, rt_samples=3, rt_bounces=3,
                   rt_adaptive=0, rt_compact=0)
    options.update(overrides)
    a, src = lab.run(scene, name+"/inline", rt_wavefront=0, **options)
    b, dst = lab.run(scene, name+"/wave", rt_wavefront=1, **options)
    compare_views(dst, src, ("rt_seed", "rt_adaptive", "rt_compact", "channel"))
    diff = heatmap(lab.root / name, "error", a, b)
    require(np.array_equal(a, b), f"{name} changed raw HDR {diff['mae']}")
    log = (lab.root / name / "wave" / "render.log").read_text()
    frames = lines(log,"FrontierRT","extent")
    require(len(frames)==options["rt_frames"] and all(int(f[key])==options["rt_"+key]
            for f in frames for key in ("compact","adaptive")), name+" forced adaptive/compact")
    n = int(np.prod(lab.size))
    slots = min((n+63)//64, options.get("rt_queue_capacity",262144)//64)*64
    stride = 480  # Shared queue layout, including with ReSTIR GI or PT.
    layout = dict(slots=slots, stride=stride, bytes=64+slots*stride, batches=(n+slots-1)//slots)
    reports = lines(log,"FrontierWave")
    require(reports and all(int(r[k])==v for r in reports for k,v in layout.items()),name+" addressing")
    paths = lines(log,"FrontierPaths")
    require(paths and any(int(p["traversal"])>0 for p in paths),name+" no queued rays")
    require(not lines((lab.root / name / "inline" / "render.log").read_text(),"FrontierWave"),
            name+" wavefront enabled in scalar")
    for info in frames:
        enabled=options.get("rt_denoise",1)
        require((int(info["dispatches"])>0)==bool(enabled) and
                (info["denoiser"]!="none")==bool(enabled),name+" filter dispatch mismatch")
    stats = audit(log,options)
    return dict(diff=diff, options=options, layout=layout, queued=paths[-1], frames=len(reports), stats=stats)


def audit(log,options):
    levels = {}
    for row in lines(log, "FrontierBounce"):
        r = {k:int(v) for k,v in row.items()}
        key = (r["frame"],r["spec"],r["depth"])
        require(key not in levels, "duplicate bounce report")
        levels[key]=r
    reports = lines(log,"FrontierWave")
    traversal = lines(log,"FrontierPaths")
    require(len(reports)==len(traversal) and len(levels)==len(reports)*8, "incomplete bounce readback")
    for report,path in zip(reports,traversal):
        frame = int(report["frame"])
        count=0
        for spec in range(2):
            first = levels[frame,spec,0]
            require(first["generate"]==first["reduce"] and
                    first["pixels"]<=first["generate"]<=first["pixels"]*options["rt_samples"],"sample loss")
            if not options["rt_adaptive"]:
                require(first["generate"]==first["pixels"]*options["rt_samples"],"fixed sample count")
            require(first["pixels"]==levels[frame,0,0]["pixels"],"inconsistent lobe coverage")
            active=first["generate"]
            for depth in range(4):
                r=levels[frame,spec,depth]
                require(not (r["invalid"] or r["overflow"]), "corrupt visit or overflow")
                require(active==r["input"]==r["next"]+r["stop"]==r["null"]+r["intersect"], "path loss")
                require(r["intersect"]==r["hit"]+r["miss"] and r["shadow"]==r["lit"]<=r["hit"],
                        "unconsumed work")
                require(r["transmit"]+r["reflect"]<=r["intersect"], "bin overlap")
                require(depth<options["rt_bounces"] or not active, "bounce limit")
                for work,kind in (("intersect","trace"),("miss","miss"),("hit","hit"),("shadow","shadow")):
                    groups=r[kind+"_groups"]
                    require((r[work]+63)//64<=groups<=r[work],"indirect command "+kind)
                count+=r["intersect"]
                active=r["next"]
            require(not active,"unfinished paths")
        require(count==int(path["traversal"]),"inline bypass")
    return list(levels.values())


def bounces(lab):
    media(lab.scenes)
    result={}
    for scene in ("wall","balls","thin","nested","rough","window"):
        result[scene]=pair(lab,scene,scene,rt_samples=5,rt_bounces=4,rt_frames=6,rt_seed=17)
    for scene in ("thin","rough","nested"):
        require(any(r["transmit"] for r in result[scene]["stats"]),scene+" missing transmission")
    require(any(r["depth"]==3 and r["transmit"] for r in result["nested"]["stats"]),"nested glass chain")
    require(any(r["shadow"] for r in result["wall"]["stats"]),"no secondary visibility")
    for spec in range(2):
        require(any(r["spec"]==spec and r["depth"]==3 and r["intersect"]
                    for r in result["balls"]["stats"]), "missing deep paths")
    return result


def queues(lab):
    scenes=lab.scenes
    # One path per pixel per sample, 9 full batches plus a short tail.
    small=pair(lab,"wall","tail",rt_queue_capacity=64,rt_samples=3,rt_bounces=4,rt_frames=6)
    require(small["layout"]["batches"]==10,"missing tail")
    shots=read(scenes / "wall.json")
    for i in (1,2,7,12):
        shots[i]["camera"]=camera((0,0,6),(0,0,10))
    opts=dict(rt_view="Noisy",rt_adaptive=0,rt_frames=1,rt_samples=2,rt_bounces=3,rt_seed=5432)
    a=lab.run("wall","track/inline",sequence=shots,rt_wavefront=0,**opts)
    b=lab.run("wall","track/wave",sequence=shots,rt_wavefront=1,rt_queue_capacity=192,**opts)
    frames=[]
    for i,((x,p),(y,q)) in enumerate(zip(a,b)):
        compare_views(p,q,("rt_seed", "rt_adaptive","channel"))
        frames.append(heatmap(lab.root/"track",str(i),x,y))
        require(np.array_equal(x,y),f"stale lane at {i}")
    log=(lab.root/"track/wave/render.log").read_text()
    stats=audit(log,opts)
    active=[r["generate"] for r in stats if not r["spec"] and not r["depth"]]
    require(len(active)>=13 and active[1]==active[2]==active[7]==active[12]==0 and
            all(active[i]>0 for i in (0,3,6,8,11)),"nonempty, empty, nonempty reuse")
    require(all(int(r["batches"])==4 for r in lines(log,"FrontierWave")),"wrong capacity")
    return dict(tail=small,track=dict(active=active,frames=frames,stats=stats))


def matrix(lab):
    result={}
    for samples in range(1,9):
        for bounces in range(1,5):
            scene=("wall","glass","window","balls")[(samples+bounces)%4]
            key=f"{scene}-{samples}-{bounces}"
            result[key]=pair(lab,scene,key,rt_restir=0,rt_denoise=0,rt_frames=4,rt_seed=919,
                             rt_samples=samples,rt_bounces=bounces)
    return result


def features(lab):
    # A rough version of the dark room admits secondary cache entries.
    room=read(lab.scenes/"window.gltf")
    room["materials"][0]["pbrMetallicRoughness"]["roughnessFactor"]=.85
    save(lab.scenes/"cacheRoom.gltf",room)
    result={}
    for name,changes in [
        ("adaptive",dict(rt_adaptive=1)),("compact",dict(rt_adaptive=1,rt_compact=1)),
        ("denoise",dict(rt_denoise=1)),("di",dict(rt_restir=1)),
        ("gi",dict(rt_reuse="GI")),("pt",dict(rt_reuse="PT")),
        ("guide",dict(rt_guiding=1)),("cache",dict(rt_cache=1)),
        ("joint",dict(rt_cache=1,rt_guiding=1,rt_restir=1,rt_reuse="PT",rt_adaptive=1,
                      rt_compact=1,rt_denoise=1))]:
        opts=dict(rt_restir=0,rt_denoise=0,rt_frames=10,rt_seed=311,rt_samples=4,rt_bounces=4)
        opts.update(changes)
        result[name]=pair(lab,"cacheRoom",name,**opts)
        report=lines((lab.root / name / "wave/render.log").read_text(),"FrontierRT","cache_hits")
        paths=lines((lab.root / name / "wave/render.log").read_text(),"FrontierPaths")
        if opts.get("rt_cache"):
            require(any(int(r["cache_hits"]) for r in report),name+" cache unused")
        if opts.get("rt_adaptive"):
            require(any(int(r["reduced"]) for r in report),name+" adaptive unused")
        if opts.get("rt_reuse"):
            require(any(int(r["attempted"]) for r in paths),name+" no reuse attempted")
        if opts.get("rt_guiding"):
            require(any(int(r["guided_draws"]) for r in paths),name+" no guided draw")
    return result


def pressure(lab,scene):
    """Compare queue storage with inline paths while budgets defer cache and reuse work."""
    results={}
    for name,delta in [
        ("joint",{}),("temporal",dict(rt_reuse_spatial=0)),
        ("spatial",dict(rt_reuse_temporal=0)),("gi",dict(rt_reuse="GI")),
        ("motion",dict(rt_view="ReflectionMotion"))]:
        opts=dict(FIXED,rt_seed=732,rt_frames=34,rt_view="Noisy",rt_upscale=0,rt_denoise=0,
                  rt_frame_ms=.5,rt_samples=1,rt_adaptive=0,rt_compact=1)
        opts.pop("rt_wavefront")
        opts.update(delta)
        result=pair(lab,scene,name,**opts)
        schedule=[]
        for route in ("inline","wave"):
            log=(lab.root/name/route/"render.log").read_text()
            rows=lines(log,"FrontierBudget")
            require([int(r["graph"]) for r in rows]==list(range(1,opts["rt_frames"]+1)) and
                    all(int(r["missing"])==0 and float(r["gpu_ms"])>0 for r in rows),
                    name+" missing pressure samples")
            require(max(int(r["pressure"]) for r in rows)==3 and any(int(r["deferred"]) for r in rows),
                    name+" no cache deferral")
            reuse=lines(log,"FrontierReuse")
            paths=lines(log,"FrontierPaths")
            require(len(reuse)==len(paths)==len(rows) and any(int(r["guided_draws"]) for r in paths),
                    name+" missing paths or guiding")
            for family in ("spatial","temporal"):
                enabled=opts.get("rt_reuse_"+family,1)
                require(any(int(r[family]) for r in reuse)==bool(enabled),name+" "+family+" reuse")
            schedule.append([(r["pressure"],r["skipped"],r["skipped_temporal"],r["deferred"],
                              r["replay"],r["reconnect"]) for r in rows])
        require(schedule[0]==schedule[1],name+" queue changed work under pressure")
        result["schedule"]=schedule[1]
        results[name]=result
    return results


def layout(lab):
    return {name: pair(lab,"balls",name,**options) for name,options in [
        ("unlinked",{}), ("adaptive",dict(rt_compact=1,rt_adaptive=1,rt_queue_capacity=1000)),
        ("extended",dict(rt_reuse="PT",rt_queue_capacity=1024))]}


if __name__=="__main__":
    tests = dict(layout=layout,bounces=bounces,queues=queues,matrix=matrix,features=features)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--test",choices=(*tests,"pressure"),default="layout")
    parser.add_argument("--scene",type=Path,default=Path("out/sponza/camera.gltf"))
    args = parser.parse_args()
    if args.test=="pressure":
        result=pressure(Lab(args.viewer,args.root,(319,181),args.scene.parent),args.scene.stem)
    else:
        result=tests[args.test](Lab(args.viewer,args.root,(33,19) if args.test=="queues" else (97,55)))
    save(args.root / (args.test+".json"), result)
    print(args.test,len(result),"GPU comparisons passed")
