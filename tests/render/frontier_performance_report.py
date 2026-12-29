"""Evaluate GPU graph samples by submitted frame ID. Keep nested timings separate."""
from collections import Counter, defaultdict
from types import SimpleNamespace
import re
import numpy as np

from frontier_budget import readings
from frontier_fixtures import save
from frontier_lab import compare_views, heatmap, pixels, read, require
from frontier_preview import difference
from frontier_wavefront import lines


def percentiles(values):
    return dict(zip(("p50","p95","p99","max"),map(float,np.percentile(values,[50,95,99,100]))))


def profile(root, warm):
    log=(root/"render.log").read_text()
    frames={int(t["frame"]):t for t in lines(log,"FrontierTimeline") if int(t["graph"])>warm}
    require(len(frames)==32 and not any(int(t["missing"]) for t in frames.values()),"stage timing gap")
    totals=defaultdict(Counter)
    for q in lines(log,"FrontierSpan"):
        frame=int(q["frame"])
        if frame not in frames or q["queue"]=="cpu":
            continue
        require(int(q["valid"]),"invalid stage timestamp")
        elapsed=(int(q["end"])-int(q["start"]))*float(frames[frame]["period_ns"])*1e-6
        totals[q["stage"]][frame]+=elapsed
    require("reuse.validate" in totals and "bounce.2" in totals,"missing work")
    return {stage:percentiles([per_frame[t] for t in frames]) for stage,per_frame in totals.items()}


def trial(root, name, spec):
    folder=root/name
    meta=read(folder/"image.pfm.json")
    dynamic=name.startswith("dynamic")
    warm=spec["warm"]
    target=spec["limits"]["suggested_graph_p95_ms"]
    end=warm+spec["frames"]
    require(meta["rt_frames"]==end+4 and meta["rt_seed"]==spec["seeds"][int(name[-1])],"sequence")
    require(meta["rt_reuse"]==2 and meta["rt_shift"]==2 and meta["max_bounces"]==3 and
            meta["rays_per_lobe"]==2 and meta["scene_uploads"]==1,"wrong configuration")
    for key in ("rt_cache","rt_guiding","rt_light_tree","rt_wavefront","rt_adaptive","vb_materials",
                "tvb2_active","rt_motion","rt_upscale","rt_denoise","denoised","rt_reuse_validate",
                "rt_reuse_temporal","rt_reuse_spatial"):
        require(meta[key],name+" disabled "+key)
    require(abs(meta["rt_frame_ms"]-(target if dynamic else 0))<.0001,"controller target")
    log=(folder/"render.log").read_text()
    full=readings(SimpleNamespace(root=root),name)
    if lines(log,"FrontierKernels"):
        require([r["graph"] for r in full]==list(range(1,end+5)),name+" missing warmup or trailing samples")
    indices=[i for i,x in enumerate(full) if warm<x["graph"]<=end]
    samples=[full[i] for i in indices]
    require([r["graph"] for r in samples]==list(range(warm+1,end+1)),name+" missing measurements")
    require(all(x["gpu_ms"]>0 and not x["missing"] and x["lighting_ms"]>0 for x in samples),"invalid timestamps")
    require(all((x["status"]!="disabled")==dynamic for x in samples),"unexpected feedback")
    sizes=lines(log,"FrontierRT","render")
    require(len(sizes)==end+4 and all(x["tree"]=="1" and x["output"]=="960x540" for x in sizes),"size or tree")
    stages={}
    for label,keys in [("FrontierPaths","guided_draws deep_selected traversal"),
                       ("FrontierCache","refresh stored"),("FrontierReuse","temporal spatial validated rays shadows"),
                       ("FrontierRays","first second third shadow")]:
        counts=lines(log,label)
        require(len(counts)==len(full),label+" incomplete accounting")
        stages[label]={key:sum(int(counts[i][key]) for i in indices) for key in keys.split()}
        require(min(stages[label].values())>0,name+" inactive "+label)
    require(not any(int(r["mismatch"]) for r in lines(log,"FrontierReuse")),"path mismatch")
    if "skipped_temporal" in samples[0]:
        stages["proposals"]={k:sum(r[k] for r in samples) for k in
                             ("skipped","skipped_temporal","replay","reconnect","deferred")}
        if dynamic and all(r["pressure"]==3 for r in samples):
            counts=stages["proposals"]
            require(min(counts.values())>0 and counts["replay"]+counts["reconnect"]==
                    stages["FrontierReuse"]["spatial"],name+" unaccounted donors")
        if not dynamic:
            require(not any(stages["proposals"].values()),name+" thinned fixed-quality samples")
    memory=max(row["allocated_bytes"] for row in full)
    rss=re.search(r"(\d+)\s+maximum resident set size",log)
    footprint=re.search(r"(\d+)\s+peak memory footprint",log)
    if meta["backend"]=="metal":
        require(meta["denoiser"]=="MTL4FXTemporalDenoisedScaler","MetalFX fallback")
        require(0<memory<=spec["limits"]["max_metal_sampled_bytes"] and rss,"peak memory")
    durations=np.array([x["gpu_ms"] for x in samples])
    p=percentiles(durations)
    resolution=Counter(sizes[x["graph"]-1]["render"] for x in samples)
    switches=[(i+1,s["render"]) for i,s in enumerate(sizes) if not i or sizes[i-1]["render"]!=s["render"]]
    if not dynamic:
        require(resolution=={"960x540":spec["frames"]} and len(switches)==1,"fixed scale changed")
    else:
        require(any(s["pressure"]>0 for s in full) and len(switches)>1,"no dynamic response")
    counts={key:np.sum([x[key] for x in samples],axis=0).tolist() for key in ("diffuse","specular")}
    total=sum(int(w)*int(h)*n for sz,n in resolution.items() for w,h in [sz.split("x")])
    require(all(sum(v)==total for v in counts.values()),"histogram lost pixels")
    return dict(graph_ms=p,lighting_ms=percentiles([x["lighting_ms"] for x in samples]),
                overrun=float(np.mean(durations>target)),gap_ms=max(0,p["p95"]-target),
                target_met=bool(p["p95"]<=target),steady_frames=len(samples),resolution=dict(resolution),
                pixels_by_sample_count_1_to_8=counts,counters=stages,
                startup_graph_ms=full[0]["gpu_ms"],session_ms=meta["frame_ms"],
                warmup=percentiles([s["gpu_ms"] for s in full if s["graph"]<=warm]),
                switches=switches,missing_warmup_graph_ids=sorted(set(range(1,warm+1))-{s["graph"] for s in full}),
                peak_sampled_device_bytes=memory or None,peak_process_rss_bytes=int(rss[1]) if rss else None,
                peak_footprint_bytes=int(footprint[1]) if footprint else None,
                status=dict(Counter(x["status"] for x in samples)))


def local_detail(images):
    # Fixed output-pixel rectangles. Report blur as well as global MAE.
    # Texture contrast includes residual noise; it is not a pass threshold.
    result={}
    for region,(l,t,r,b) in {
            "left_banner":(0,168,159,372),
            "back_wall":(438,226,526,311),
            "floor":(410,320,620,509),
            "blue_banner":(870,149,959,365)}.items():
        crops=[x[t:b,l:r] for x in images]
        gradient=[]
        for crop in crops:
            gray=crop@np.array([.2126,.7152,.0722])
            gradient.append(float(np.mean(np.hypot(*np.gradient(gray)))))
        result[region]=dict(bounds=[l,t,r,b],difference=difference(*crops),
                            fixed_gradient=gradient[0],dynamic_gradient=gradient[1],
                            gradient_ratio=gradient[1]/max(1e-12,gradient[0]))
    return result


def evaluate(root,spec):
    reference=[]
    inputs=read(root/"reference0/request.json")["inputs"]
    first=read(root/"reference0/image.pfm.json")
    for i in range(2):
        src=root/("reference"+str(i))
        require(read(src/"request.json")["inputs"]==inputs,"reference assets")
        m=read(src/"image.pfm.json")
        compare_views(m,first)
        require(m["spp"]==256 and m["seed"]==18531+1408*i and not m["denoised"] and
                m["max_bounces"]==4 and m["mode"]=="PathTracing","PT stream")
        reference.append(pixels(src/"image.pfm"))
    pt=np.mean(reference,axis=0)
    result=dict(limits=spec["limits"],pt_noise=difference(*reference),runs={},paired=[],profiles={})
    issues=[]
    for i in range(len(spec["seeds"])):
        hdr,display=[],[]
        for variant in ("fixed","dynamic"):
            name=variant+str(i)
            src=root/name
            require(read(src/"request.json")["inputs"]==inputs,"assets changed")
            m=read(src/"image.pfm.json")
            compare_views(m,first,("color_space","primitives","materials","textures"))
            row=trial(root,name,spec)
            hdr.append(pixels(src/"image.pfm"))
            display.append(pixels(src/"image.png"))
            row["vs_pt"]=heatmap(root,name+"-pt",hdr[-1],pt)
            row["mean_linear"]=float(hdr[-1].mean())
            result["runs"][name]=row
            print(name,row["graph_ms"],"target met",row["target_met"])
        cmp={k:heatmap(root,k+str(i),*images) for k,images in [("hdr",hdr),("display",display)]}
        result["paired"].append(cmp)
        result.setdefault("display_detail",[]).append(local_detail(display))
        for k,v in cmp.items():
            if v["mae"]>=spec["limits"]["max_fixed_dynamic_"+k+"_mae"]:
                issues.append(k+str(i))
    for i,variant in enumerate(("fixed","dynamic")):
        result["profiles"][variant]=profile(root/("trace"+str(i)),spec["warm"])
    result["quality_failures"]=issues
    save(root/"report.json",result)
    require(not issues,"quality regression "+str(issues))
