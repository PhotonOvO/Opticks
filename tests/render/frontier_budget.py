"""Live feedback tests. Keep sample, reuse and cache accounting separate."""
import argparse
from pathlib import Path
import numpy as np
from frontier_cache import cache_room
from frontier_fixtures import camera, save
from frontier_lab import Lab, require
from frontier_wavefront import lines


def configuration(**changes):
    opts=dict(rt_frames=1,rt_samples=4,rt_bounces=3,rt_seed=771,rt_frame_ms=20,rt_budget_ms=14,
              rt_adaptive=1,rt_cache=1,rt_cache_slots=32768,rt_reuse="PT",rt_guiding=1,
              rt_upscale=1,vb_materials=1)
    opts.update(changes)
    return opts


def readings(lab,name,*,save_report=True):
    log=(lab.root/name/"render.log").read_text()
    rows=lines(log,"FrontierBudget")
    result=[]
    for row in rows:
        r={}
        for k,v in row.items():
            if k in ("diffuse","specular"):r[k]=list(map(int,v.split(",")))
            elif k=="status":r[k]=v
            elif "." in v:r[k]=float(v)
            else:r[k]=int(v)
        require(1<=r["rays"]<=4 and 0<=r["pressure"]<=3 and .5<=r["scale"]<=1,
                "quality floor or cap")
        for family in ("diffuse","specular"):
            require(len(r[family])==8 and sum(r[family])>0 and sum(r[family][r["rays"]:])==0,
                    "sample cap not applied "+name)
        result.append(r)
    require(result and all(a["graph"]<b["graph"] for a,b in zip(result,result[1:])),"stale graph read")
    if save_report:
        save(lab.root/name/"budget.json",result)
    return result


def pressure(lab):
    cache_room(lab)
    poses=[]
    for i in range(560):
        state=dict(camera=camera((.6 if 54<=i<80 else 0,0,6)))
        if i in (54,80,182):state["cut"]=True
        if i in (0,112):state["viewport"]=[129,73]
        if i==24:state["viewport"]=[960,540]
        poses.append(state)
    outputs=lab.run("roughRoom","resize",sequence=poses,**configuration())
    rows=readings(lab,"resize")
    log=(lab.root/"resize/render.log").read_text()
    state=lines(log,"FrontierRT","reset")
    require(len(state)==len(poses),"lost frames")
    require([r["graph"] for r in rows]==list(range(1,len(poses)+1)),"dropped resize readings")
    require(sum(int(r["reset"]) for r in state)<18,"repeated history reset")
    for i,(pic,m) in enumerate(outputs):
        size=[960,540] if 24<=i<112 else [129,73]
        require([m["width"],m["height"]]==size and [m["render_width"],m["render_height"]]!=[0,0],
                "incorrect viewport")
        require(m["rt_cache"] and m["rt_guiding"] and m["rt_reuse"]==2 and m["rt_adaptive"]
                and m["denoised"] and np.max(pic)>0,"feature silently disabled")
    expensive=[r for r in rows if 24<r["graph"]<=112]
    recover=[r for r in rows if r["graph"]>112]
    require(min(r["rays"] for r in expensive)<4 and max(r["pressure"] for r in expensive)>0,
            "no response to load")
    require(any(r["status"]=="recover" for r in recover),"missing recovery")
    require(sum(r["skipped"] for r in expensive)>0 and sum(r["deferred"] for r in expensive)>0,
            "reuse and cache pressure had no effect")
    for key in ("scale","rays","pressure"):
        require(len(set(r[key] for r in recover[-32:]))==1,key+" did not settle")
    require(all((r["scale"],r["rays"],r["pressure"])==(1,4,0) for r in recover[-32:]),
            "did not return to the requested quality")
    require(all(int(r["reset"])==0 for r in state[-32:]),"unstable temporal history")
    return dict(measured=rows,states=state)


def limits(lab):
    cache_room(lab)
    opts=configuration(rt_frame_ms=.25,rt_budget_ms=.14,rt_frames=125)
    lab.run("roughRoom","over",**opts)
    over=readings(lab,"over")
    require(all((r["rays"],r["scale"],r["pressure"])==(1,.5,3) for r in over[-32:]),"floor")
    require(any(r["status"]=="floor" for r in over),"target miss unreported")
    log=(lab.root/"over/render.log").read_text()
    reuse=lines(log,"FrontierReuse")[-32:]
    require(len(reuse)==32 and all(int(s["spatial"])>0 for s in reuse),"disabled spatial")
    require(sum(int(s["temporal"])>0 for s in reuse)>=28,"disabled temporal")
    require(all(int(s["validated"])>0 and not int(s["mismatch"]) for s in reuse),
            "unvalidated donors")
    # At the quality floor one in four spatial blocks remains active.
    # Over a whole rotation every block is visited, including the edges.
    total=sum(int(s["initial"]) for s in reuse)
    for k in ("skipped","skipped_temporal"):
        require(abs(sum(s[k] for s in over[-32:])/total-.75)<.001,"unfair block rotation "+k)
    require(all(s["skipped"]==s["skipped_temporal"] for s in over[-32:]),"different cohorts")
    for a,b in zip(over[-32:],reuse):
        require(a["replay"] and a["reconnect"] and a["replay"]+a["reconnect"]==int(b["spatial"]),
                "candidate mapping accounting")
    fraction=sum(s["replay"] for s in over[-32:])/sum(int(r["spatial"]) for r in reuse)
    require(abs(fraction-.5)<.01,"unbalanced mapping choices")
    require(all(int(s["refresh"])>0 and int(s["cache_hits"])>0 for s in
                lines(log,"FrontierRT","cache_hits")[-32:]),"disabled refresh")
    lab.env["MGIP_FRONTIER_NO_FEEDBACK"]="1"
    img,_=lab.run("roughRoom","missing",**dict(opts,rt_frames=48))
    missing=readings(lab,"missing")
    require(all(r["missing"]==i+1 and r["status"]=="missing" and
                (r["rays"],r["pressure"],r["scale"])==(4,0,1) for i,r in enumerate(missing)),
            "absent timestamps treated as low cost")
    lab.env.pop("MGIP_FRONTIER_NO_FEEDBACK")
    fixed,_=lab.run("roughRoom","fixed",**dict(opts,rt_frame_ms=0,rt_budget_ms=0,rt_frames=48))
    require(np.array_equal(img,fixed),"missing-feedback output does not match fixed")
    result=readings(lab,"fixed")
    require(all(r["status"]=="disabled" and not r["skipped"] and not r["skipped_temporal"]
                for r in result),"feedback active in fixed mode")
    return dict(over=over,missing=missing,fixed=result)


def main():
    tests=dict(limits=limits,pressure=pressure)
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--test",choices=tests,default="limits")
    args=parser.parse_args()
    lab=Lab(args.viewer,args.root,(193,109))
    result=tests[args.test](lab)
    save(lab.root/(args.test+".json"),result)
    print(args.test,"passed")


if __name__=="__main__":
    main()
