"""Compare world-space guiding at equal measured work and equal graph time."""
import argparse
from pathlib import Path
import numpy as np

from frontier_bsdf import SEEDS, interval
from frontier_cache import cache_room, distribution, work
from frontier_fixtures import camera, save
from frontier_guiding import guide_log, guiding
from frontier_lab import Lab, compare_views, heatmap, read, require
from frontier_wavefront import lines


def workload(lab,name,guided,joint):
    rows=work(lab,name,joint)
    log=(lab.root/name/"render.log").read_text()
    if guided:
        guide=guide_log(lab,name)
        require(any(r["draws"]>0 for r in guide),name+" no draws")
    else:
        require("[FrontierGuide]" not in log,name+" unexpected guiding")
    reuse=lines(log,"FrontierReuse")
    require(bool(reuse)==joint,name+" unexpected reuse state")
    if joint:
        require(any(r["hits"] for r in rows) and any(int(r["temporal"]) for r in reuse) and
                all(not int(r["mismatch"]) for r in reuse),name+" missing work or replay mismatch")
    for i,item in enumerate(rows):
        extra=sum(int(reuse[i][key]) for key in ("rays","shadows")) if joint else 0
        item["reuse"]=extra
        item["total"]=item["first"]+item["deep"]+item["shadow"]+extra
        if guided:item.update(guide[i])
    save(lab.root/name/"measured.json",rows)
    return rows


def config(seed,enabled,joint,frames=1):
    return guiding(rt_frames=frames,rt_seed=seed,rt_guiding=enabled,rt_cache=joint,
                   rt_cache_slots=32768,rt_reuse="PT" if joint else "Off")


def performance(lab):
    cache_room(lab)
    report=[]
    for i in range(3):
        trial={}
        for enabled in (i%2,1-i%2):
            name=f"trial-{i}-{enabled}"
            lab.run("roughRoom",name,**config(SEEDS[i],enabled,0,724))
            rows=workload(lab,name,enabled,False)
            require(len(rows)>=720,"insufficient GPU samples")
            trial[str(enabled)]=dict(cold=rows[0],samples=600,
                **{k:distribution([x[k] for x in rows[120:720]]) for k in ("gpu","lighting","total")})
        report.append(trial)
        save(lab.root/"trials.json",report)
        print(i,*(trial[k]["gpu"] for k in ("0","1")),flush=True)
    return report


# Each pose gets a disjoint cold frame, training, and a warm integration
# interval. Match prefixes by measured work only, never by image quality.
LENGTH=48
WARM=8
POSES=("aperture","side","return","blocked","reopened")
BUDGET_ERRORS={"total":.01,"gpu":.03}


def trajectory(lab):
    cache_room(lab)
    doc=read(lab.scenes/"roughRoom.gltf")
    blocker=len(doc["nodes"])
    doc["nodes"].append(dict(name="shutter",mesh=0,translation=[-6,0,1],scale=[.12,.57,1.7]))
    doc["scenes"][0]["nodes"].append(blocker)
    save(lab.scenes/"shutter.gltf",doc)
    states=[dict(camera=camera((1.7 if name=="side" else 0,0,6))) for name in POSES]
    states[3].update(translations=[dict(node=blocker,xyz=[-3.24,0,1])])
    states[4].update(translations=[dict(node=blocker,xyz=[-6,0,1])])
    poses=[]
    for state in states:
        poses.append(state)
        poses.extend(dict(camera=state["camera"]) for _ in range(LENGTH-1))
    poses.extend(poses[-1:] * 3)
    return states,poses


def pair_budgets(a,b,key):
    cost=[]
    for rows in (a,b):
        cost.append(np.cumsum([r[key] for r in rows[WARM:]]))
    # Choose the largest common prefix budget that allows at most a
    # predeclared mismatch. Only complete, unmodified frames contribute.
    x,y=cost[0][:,None],cost[1][None,:]
    minimum=np.minimum(x,y)
    gap=np.abs(x-y)/np.maximum(minimum,1e-8)
    feasible=(gap<BUDGET_ERRORS[key])&(np.arange(len(x))[:,None]>=7)&(np.arange(y.shape[1])[None,:]>=7)
    require(feasible.any(),key+" unmatchable, capture a longer integration")
    i,j=np.unravel_index(np.argmax(np.where(feasible,minimum,0)),gap.shape)
    return dict(frames=[int(i+1),int(j+1)],work=[float(cost[0][i]),float(cost[1][j])],gap=float(gap[i,j]))


def gather(lab):
    states,poses=trajectory(lab)
    reference=[]
    samples={}
    budgets={}
    for si,seed in enumerate(SEEDS):
        ref=lab.run("shutter",f"pt-{seed}","PathTracing",sequence=states,pt_samples=256,
                    pt_bounces=5,pt_block=16,pt_seed=seed+407,pt_sky=0)
        require(all(m["spp"]==256 and not m["denoised"] for _,m in ref),"reference accumulation")
        reference.append(np.stack([x for x,_ in ref]))
        for joint in (0,1):
            runs={}
            for guided in (si%2,1-si%2):
                name=f"s{seed}-c{joint}-g{guided}"
                frames=lab.run("shutter",name,sequence=poses,**config(seed,guided,joint))
                rows=workload(lab,name,guided,joint)
                require(len(rows)>=len(POSES)*LENGTH,"last timestamp lost")
                for k,pose in enumerate(POSES):
                    start=k*LENGTH
                    for img,meta in frames[start:start+LENGTH]:
                        compare_views(meta,ref[k][1])
                        require(not meta["denoised"] and meta["rt_guiding"]==bool(guided)
                                and meta["rt_cache"]==bool(joint),"implicit quality change")
                    if guided:
                        require(sum(r["draws"] for r in rows[start+WARM:start+LENGTH])>0,pose+" no guide")
                        if pose in ("blocked","reopened","aperture"):
                            require(rows[start]["reset"]>0 and not rows[start]["active"],"stale training")
                runs[guided]=(np.stack([rgb for rgb,_ in frames]),rows)
            for k,pose in enumerate(POSES):
                begin=k*LENGTH
                chunk=slice(begin,begin+LENGTH)
                a,b=[runs[i][0][chunk] for i in (0,1)]
                rx,ry=[runs[i][1][chunk] for i in (0,1)]
                # Initial cold draw is identical. Actual setup cost is reported.
                if not k:require(np.array_equal(a[0],b[0]),"cold path changed")
                key=f"{pose}-c{joint}"
                budget=dict(cold_ms=[rx[0]["gpu"],ry[0]["gpu"]],cold_rays=[rx[0]["total"],ry[0]["total"]])
                groups=dict(cold=np.stack([a[0],b[0]]),warm=np.stack([a[WARM:].mean(0),b[WARM:].mean(0)]))
                for unit in BUDGET_ERRORS:
                    budget[unit]=pair_budgets(rx,ry,unit)
                    x,y=budget[unit]["frames"]
                    groups[unit]=np.stack([a[WARM:WARM+x].mean(0),b[WARM:WARM+y].mean(0)])
                for scope,img in groups.items():
                    samples.setdefault(key+"-"+scope,[]).append(img)
                budgets.setdefault(key,[]).append(budget)
        save(lab.root/"budgets.json",budgets)
        print("matched",seed,flush=True)
    np.savez(lab.root/"measurements.npz",reference=np.stack(reference),**samples)


def assess(lab):
    raw=np.load(lab.root/"measurements.npz")
    budgets=read(lab.root/"budgets.json")
    outcome=dict(seeds=SEEDS,limits=BUDGET_ERRORS,frames=LENGTH,warmup=WARM,reference=[],comparisons={})
    refs=raw["reference"].astype(float)
    means=refs.mean(axis=(0,2,3,4))
    require(means[3]<.85*means[0] and abs(means[4]-means[0])<.001,"ineffective shutter movement")
    for k,pose in enumerate(POSES):
        pt=refs[:,k]
        ref=pt.mean(axis=0)
        outcome["reference"].append(dict(pose=pose,energy=interval(pt.mean(axis=(1,2,3))),
                                          variance=float(pt.var(axis=0,ddof=1).mean())))
        for joint in (0,1):
            key=f"{pose}-c{joint}"
            for metric in BUDGET_ERRORS:
                require(max(row[metric]["gap"] for row in budgets[key])<BUDGET_ERRORS[metric],
                        "measured budget mismatch")
            for scope in ("cold","warm","total","gpu"):
                label=key+"-"+scope
                src=raw[label].astype(float)
                paired=interval((src[:,1]-src[:,0]).mean(axis=(1,2,3)))
                report=dict(paired=paired)
                for idx,tag in enumerate(("baseline","guided")):
                    img=src[:,idx]
                    err=interval((img-pt).mean(axis=(1,2,3)))
                    report[tag]=dict(energy=interval(img.mean(axis=(1,2,3))),bias=err,
                                    mse=interval(((img-ref)**2).mean(axis=(1,2,3))),
                                    mae=float(np.mean(abs(img.mean(axis=0)-ref))),
                                    variance=float(img.var(axis=0,ddof=1).mean()))
                    if scope in BUDGET_ERRORS:
                        heatmap(lab.root,label+"-"+tag,img.mean(axis=0),ref,gain=32)
                outcome["comparisons"][label]=report
    save(lab.root/"quality.json",outcome)
    for name,row in outcome["comparisons"].items():
        if name.endswith("-cold"):continue
        for tag in ("baseline","guided"):
            require(max(map(abs,row[tag]["bias"]["ci95"]))<.0025,name+" reference energy")
        require(max(map(abs,row["paired"]["ci95"]))<.0015,name+" guide energy shift")
    return outcome


def quality(lab):
    gather(lab)
    return assess(lab)



def main():
    tests=dict(performance=performance,quality=quality)
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--test",choices=tests,default="performance")
    args=parser.parse_args()
    lab=Lab(args.viewer,args.root,(193,109) if args.test=="performance" else (97,55))
    for k in ("MTL_DEBUG_LAYER","MTL_SHADER_VALIDATION"):
        require(lab.env.get(k,"0")=="0","validation affects timings")
    report=tests[args.test](lab)
    save(args.root/(args.test+".json"),report)
    print(args.test,"passed")


if __name__=="__main__":
    main()
