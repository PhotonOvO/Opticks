"""Verify physical GPU cache records and raw lighting on isolated scenes."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, read, require, heatmap
from frontier_wavefront import lines


def chambers(root, name="chambers", offset=0., distance=6.):
    # Opaque partitions, separately illuminated. Any non-local color is a leak.
    f=Scene(root,name)
    wall=f.material((.7,.7,.7),.9)
    f.doc["nodes"][0]["matrix"]=camera((offset,0,distance),(offset,0,0))
    for x in (-2.55,0,2.55):
        f.add(wall,(offset+x,0,.5),(.1,4.1,4))
    for y in (-2,2):
        f.add(wall,(offset,y,.5),(5.1,.1,4))
    f.add(wall,(offset,0,-1.5),(5.1,4.1,.1))
    for sign,color in ((-1,(1,0,0)),(1,(0,0,1))):
        lamp=f.material((0,0,0),1,emit=color)
        f.add(lamp,(offset+sign*1.25,1.86,0),(1.5,.1,2))
    f.finish("Red chamber on the left, blue on the right, no environment light")


def cache_log(lab,name):
    log=(lab.root/name/"render.log").read_text()
    records=[{k:int(v) for k,v in row.items()} for row in lines(log,"FrontierCache")]
    frames=lines(log,"FrontierRT","cache_hits")
    require(len(records)==len(frames) and records, name+" missing counters")
    for r,f in zip(records,frames):
        require(r["frame"]==int(f["frame"]) and not r["errors"],name+" invalid record")
        r.update(hits=int(f["cache_hits"]),queries=int(f["cache_queries"]),
                 rays=int(f["diffuse"])+int(f["spec"]))
        require(r["near"]+r["middle"]+r["far"]==r["hits"] and
                r["empty"]+r["bounds"]+r["refresh"]+r["collision"]+r["hits"]==r["queries"],
                name+" cache accounting")
        require(r["bytes"]==2*r["slots"]*64 and r["stored"]<=min(r["slots"],r["nominated"]),
                name+" capacity")
    return records


def options(**changes):
    values=dict(rt_cache=1,rt_cache_slots=4096,rt_view="Noisy",rt_restir=0,rt_denoise=0,
                rt_samples=2,rt_bounces=3,rt_frames=24,pt_sky=0)
    values.update(changes)
    return values


def records(lab):
    chambers(lab.scenes)
    chambers(lab.scenes,"far",distance=22.)
    chambers(lab.scenes,"outside",offset=2**21)
    result={}
    for slots in (4096,64):
        values={}
        for view in ("CacheStats","CacheGrid","CacheKey","CacheMean","CacheDirections"):
            name=f"slots-{slots}/{view}"
            image,info=lab.run("chambers",name,**options(rt_view=view,rt_cache_slots=slots))
            require(info["rt_cache_slots"]==slots and info["rt_cache"],"cache configuration")
            require(np.all(image.reshape(-1,3)[slots:]==0),"address outside table")
            values[view]=image.reshape(-1,3)[:slots]
        rows=cache_log(lab,name)
        stats,grid,keys,mean,direction=[values[v] for v in
                                        ("CacheStats","CacheGrid","CacheKey","CacheMean","CacheDirections")]
        active=stats[:,0]>0
        require(active.sum()>slots/2 and stats[:,0].max()>1 and stats[:,1].max()>0 and
                np.all(stats>=0) and stats[:,2].max()<=16 and stats[:,2].max()>0,"count, variance, age")
        require(rows[0]["hits"]==0 and rows[-1]["hits"]>0 and any(r["collision"] for r in rows)
                and any(r["evicted"] for r in rows),"unexercised collision or replacement")
        require(set(keys[active,0])==set(range(6)) and set(keys[active,1])=={0,1},"exit direction or LOD")
        require(np.all(mean[grid[:,0]<0,2]==0) and np.all(mean[grid[:,0]>=0,0]==0)
                and np.all(mean[:,1]==0),"hash collision mixed outgoing colors")
        y=mean @ np.array([.2126,.7152,.0722])
        # Only positive-X rays leave the inner face of the left wall. The
        # opposite wall accepts only negative-X rays. Account for half storage.
        shares=[]
        for instance in (0,2):
            mask=(keys[:,2]==instance)&(y>0)
            require(mask.any(),"no radiance from wall")
            shares.append(float(direction[mask,0].sum()/y[mask].sum()))
        require(abs(shares[0]-1)<.005 and shares[1]==0,"opposing incident hemispheres")
        result[slots]=dict(rows=rows,positive_x=shares,occupied=int(active.sum()),
                           max_stats=stats.max(0).tolist())
        np.savez(lab.root/f"slots-{slots}/cells.npz",**values)
        img,meta=lab.run("chambers",f"slots-{slots}/noisy",**options(rt_cache_slots=slots))
        reference,_=lab.run("chambers",f"slots-{slots}/off",**options(rt_cache=0))
        for actual in (img,reference):
            require(actual[:,:47,0].sum()>0 and actual[:,50:,2].sum()>0 and
                    np.all(actual[:,:47,1:]==0) and np.all(actual[:,50:,:2]==0),"color leak in image")
        result[slots]["error"]=heatmap(lab.root/f"slots-{slots}","error",img,reference)
    for scene in ("far","outside"):
        img,_=lab.run(scene,scene,**options())
        result[scene]=cache_log(lab,scene)
    require(result["far"][-1]["far"]>0 and result["far"][-1]["near"]==0,"distant level")
    require(result["outside"][-1]["bounds"]>0,"outside coordinates")
    require(result[4096]["rows"][-1]["near"]>0 and result[4096]["rows"][-1]["middle"]>0,
            "transition between near and middle")
    return result


def dynamic_room(root):
    f=Scene(root,"cacheMotion")
    ext="KHR_lights_punctual"
    f.doc.update(extensionsUsed=[ext],extensions={ext:dict(lights=[
        dict(type="directional",intensity=2049.,color=[1,1,1])])})
    lamp=f.node(name="sun",rotation=[0,float(np.sin(.18)),0,float(np.cos(.18))],
                extensions={ext:dict(light=0)})
    wall=f.material((.72,.72,.72),.9)
    f.add(wall,(0,0,-1),(8,5,.02))
    # Saturated panel remains behind a thin wall throughout the edits.
    f.add(f.material((0,1,0),1),(0,0,-1.05),(6,4,.02))
    for side in (-1,1):
        f.add(wall,(3.9*side,0,.8),(.1,5,4))
        f.add(wall,(0,2.45*side,.8),(8,.1,4))
    blocker=f.add(f.material((.9,.02,.02),.9),(0,0,.4),(1.2,2.8,.6))
    f.finish("No light on dark frames, camera cuts reuse world history, moving shadow clears")
    shots=[dict(camera=camera((.7 if 8<=i<12 else 0,0,6))) for i in range(46)]
    for i in (8,12):
        shots[i]["cut"]=True
    for i,v in ((16,0.),(21,1.)):
        shots[i]["lights"]=[dict(node=lamp,intensity_scale=v)]
    for i,v in ((27,[8,0,.4]),(39,[0,0,.4])):
        shots[i]["translations"]=[dict(node=blocker,xyz=v)]
    for i,color in ((33,[.05,.05,.8]),(39,[.72]*3)):
        shots[i]["materials"]=[dict(material=wall,base_color=color)]
    return shots


def motion(lab):
    shots=dynamic_room(lab.scenes)
    conf=options(rt_frames=1,rt_samples=3,rt_cache_slots=32768)
    off=lab.run("cacheMotion","off",sequence=shots,**dict(conf,rt_cache=0))
    on=lab.run("cacheMotion","on",sequence=shots,**conf)
    rows=cache_log(lab,"on")
    result=dict(rows=rows,frames=[])
    for i,((a,_),(b,m)) in enumerate(zip(off,on)):
        d=heatmap(lab.root,f"delta-{i}",a,b)
        d.update(energy=b.mean((0,1)).tolist(),center=b[20:35,43:54].mean((0,1)).tolist(),
                 dark=float(b.max()),cut=m["camera_cut_serial"])
        result["frames"].append(d)
    updates=lines((lab.root/"on/render.log").read_text(),"FrontierCacheUpdate")
    status=lines((lab.root/"on/render.log").read_text(),"FrontierRT","extent")
    result["updates"]=updates
    result["recovery"]={}
    for i,(b,m) in enumerate(on):
        require(m["camera_cut_serial"]==int(i>=8)+int(i>=12),"camera cut serial")
        require(m["material_edits"]==len(shots[i].get("materials",[])) and
                m["light_edits"]==len(shots[i].get("lights",[])),"lost shot edit")
        require(np.isfinite(b).all() and b.min()>=0 and result["frames"][i]["mae"]<.06,"raw temporal drift")
        # The only green material is behind the opaque partition. Elsewhere
        # the source is neutral or red, then the front wall is turned blue.
        require(np.max(b[:,:,1]-np.maximum(b[:,:,0],b[:,:,2]))<.001,"thin wall leak")
    for i in (8,12):
        require(status[i]["reason"]=="camera-cut" and updates[i]["mode"]=="keep" and
                rows[i]["hits"]>0,"cut incorrectly dropped the world cache")
    for i in (16,21):
        require(updates[i]["mode"]=="reset" and not rows[i]["hits"] and
                np.array_equal(on[i][0],off[i][0]),"lighting edit retained stale paths")
    require(all(np.all(on[i][0]==0) for i in range(16,21)),"residual after lights out")
    require(abs(float(on[21][0].mean()-on[15][0].mean()))<.01,"inconsistent relight energy")
    for i in (27,33,39):
        require(updates[i]["mode"]=="local" and rows[i]["dirty"]>0,"missing swept bounds")
    centers=[s["center"] for s in result["frames"]]
    require(centers[26][1]<.1 and min(centers[27])>.5 and centers[33][0]<.1 and
            centers[33][2]>.5 and centers[39][1]<.1,"occluder/material did not change")
    for i in (16,21,27,33,39):
        result["recovery"][i]=next(k-i for k in range(i,len(rows)) if rows[k]["hits"]>0)
        require(result["recovery"][i]<=1,"did not repopulate after edit")
    return result


def separated(lab):
    f=Scene(lab.scenes,"separate")
    eye=camera((0,0,13))
    f.doc["nodes"][0]["matrix"]=eye
    for sign,color in ((-1,(1,0,0)),(1,(0,0,1))):
        center=sign*5.5
        m=f.material((.75,)*3,.93)
        f.add(m,(center,0,-1.6),(4,4,.1))
        for t in (-1,1):
            f.add(m,(center+t*1.95,0,.4),(.1,4,4))
            f.add(m,(center,t*1.95,.4),(4,.1,4))
        lamp=f.material((0,0,0),1,emit=color)
        f.add(lamp,(center,1.86,0),(2,.1,1.8))
        if sign<0:
            red=lamp
            generic=f.material((.6,)*3,.9)
            blocker=f.add(generic,(center,0,0),(.6,2,.5))
    f.finish("Moving or tinting the left column must preserve the distant blue room")
    shots=[dict(camera=eye) for i in range(29)]
    shots[9]["translations"]=[dict(node=blocker,xyz=[-4.6,0,0])]
    shots[14]["materials"]=[dict(material=generic,base_color=[.1,.2,.7])]
    shots[20]["materials"]=[dict(material=red,emissive=[0,0,0])]
    shots[24]["materials"]=[dict(material=red,emissive=[1,0,0])]
    conf=options(rt_frames=1,rt_samples=4,rt_cache_slots=32768)
    frames=lab.run("separate","local",sequence=shots,**conf)
    rows=cache_log(lab,"local")
    updates=lines((lab.root/"local/render.log").read_text(),"FrontierCacheUpdate")
    stats=[]
    for image,_ in frames:
        stats.append(dict(left=float(image[:,:48,0].mean()),right=float(image[:,49:,2].mean()),
                          leak=float(max(image[:,:48,1:].max(),image[:,49:,:2].max()))))
    require(all(s["leak"]==0 and s["right"]>0 for s in stats),"cross-room leak")
    for i in (9,14):
        require(updates[i]["mode"]=="local" and min(rows[i][k] for k in ("hits","retained","dirty"))>0,
                "local edit did not preserve remote records")
    for i in (20,24):
        require(updates[i]["mode"]=="reset" and not rows[i]["hits"],"emitter invalidation")
    require(all((stat["left"]==0)==(20<=i<24) for i,stat in enumerate(stats)),"stale emitter")
    return dict(records=rows,changes=updates,energies=stats)



def cache_room(lab):
    doc=read(lab.scenes/"window.gltf")
    doc["materials"][0]["pbrMetallicRoughness"]["roughnessFactor"]=.85
    save(lab.scenes/"roughRoom.gltf",doc)


def work(lab,name,enabled):
    log=(lab.root/name/"render.log").read_text()
    ray=lines(log,"FrontierRays")
    rt=lines(log,"FrontierRT","visibility_diffuse")
    graph=lines(log,"FrontierGraph","gpu_ms")
    cache=cache_log(lab,name) if enabled else [{} for _ in ray]
    arrays=[ray,rt,graph]+([cache] if enabled else [])
    for array in arrays:
        require(len(array)==len(ray) and all(int(r["frame"])==i for i,r in enumerate(array)),
                name+" missing or displaced sample")
    result=[]
    for r,t,g,c in zip(ray,rt,graph,cache):
        item={k:int(v) for k,v in r.items()}
        item["deep"]=sum(item[k] for k in ("second","third","fourth"))
        item["gpu"]=float(g["gpu_ms"])
        item["lighting"]=sum(float(t[k]) for k in ("candidates","visibility_diffuse","ggx"))
        require(item["gpu"]>0 and item["lighting"]>0,"empty timestamp")
        if enabled:
            require(c["rays"]==item["first"]+item["deep"],"inconsistent work")
            item.update(c)
        result.append(item)
    return result


def distribution(x):
    return dict(zip(("p50","p95","p99"),np.percentile(x,(50,95,99)).tolist()))


def performance(lab):
    for k in ("MTL_DEBUG_LAYER","MTL_SHADER_VALIDATION"):
        require(lab.env.get(k,"0")=="0","turn off validation for timings")
    cache_room(lab)
    result=[]
    baseline=options(rt_frames=724,rt_bounces=4,rt_samples=1,rt_cache_slots=32768)
    for i in range(3):
        runs={}
        for enabled in ((0,1) if i%2==0 else (1,0)):
            name=f"trial-{i}-{enabled}"
            _,meta=lab.run("roughRoom",name,**dict(baseline,rt_seed=i,rt_cache=enabled))
            require(meta["rt_frames"]==724 and meta["rt_cache"]==bool(enabled),"wrong workload")
            rows=work(lab,name,enabled)
            require(len(rows)>=720,"insufficient warmup or samples")
            save(lab.root/name/"frames.json",rows)
            runs[enabled]=rows
        a,b=runs[0][120:720],runs[1][120:720]
        require(all(x["first"]==y["first"] for x,y in zip(a,b)),"different primary workload")
        require(runs[1][0]["hits"]==0 and runs[0][0]["deep"]==runs[1][0]["deep"],"cold start")
        summary=dict(cold=runs[1][0])
        for label,samples in (("off",a),("on",b)):
            summary[label]={k:distribution([r[k] for r in samples]) for k in
                            ("gpu","lighting","deep","first","shadow")}
        for k in ("queries","hits","collision","stored","refresh","invalidated","evicted","nominated"):
            summary[k]=sum(r[k] for r in b)
        summary["rejections"]=summary["queries"]-summary["hits"]
        summary["bytes"]=b[0]["bytes"]+max(0,b[0]["scratch"]-8192)
        summary["saved_rays"]=sum(x["deep"]-y["deep"] for x,y in zip(a,b))
        summary["fraction"]=summary["saved_rays"]/sum(r["deep"] for r in a)
        require(summary["hits"]>0 and summary["saved_rays"]>0,"no cache savings")
        result.append(summary)
        save(lab.root/"trials.json",result)
        print(i,summary["fraction"],summary["off"]["gpu"],summary["on"]["gpu"],flush=True)
    return result



def quality(lab):
    from frontier_bsdf import SEEDS
    cache_room(lab)
    result=dict(seeds=list(SEEDS))
    frames={k:[] for k in ("reference","off","warm","cold","first")}
    for seed in SEEDS:
        ref,_=lab.run("roughRoom",f"pt-{seed}","PathTracing",pt_seed=seed,pt_samples=128,pt_bounces=5,pt_sky=0)
        frames["reference"].append(ref)
        for label,age,cache in (("off",32,0),("warm",32,1),("cold",1,1),("first",1,0)):
            img,_=lab.run("roughRoom",f"{label}-{seed}",
                          **options(rt_frames=age,rt_seed=seed,rt_cache=cache,rt_cache_slots=32768,rt_bounces=4))
            frames[label].append(img)
        require(np.mean(np.abs(frames["first"][-1]-frames["cold"][-1]))<1.e-4,
                "cold cache changed first-frame throughput")
    reference=np.mean(frames["reference"],axis=0)
    require(reference.mean()>0,"unlit reference")
    for key,samples in frames.items():
        mean=np.mean(samples,axis=0)
        errors=np.array([(s-reference).mean() for s in samples])
        result[key]=dict(energy=float(mean.mean()),variance=float(np.var(samples,axis=0,ddof=1).mean()),
                         vs_pt=heatmap(lab.root,key+"-pt",reference,mean),mean_error=float(errors.mean()),
                         ci95=float(2.365*errors.std(ddof=1)/np.sqrt(len(errors))))
    # This is a bounded, approximate suffix. Test extra bias relative to
    # equal-sample tracing and report the independent PT error separately.
    diff=np.array([(a-b).mean() for a,b in zip(frames["warm"],frames["off"])])
    result["paired"]=dict(mean=float(diff.mean()),ci95=float(2.365*diff.std(ddof=1)/np.sqrt(len(diff))))
    save(lab.root/"static.json",result)
    require(abs(diff.mean())+result["paired"]["ci95"]<.015,"cache energy shift")
    for view in ("DirectDiffuse","DirectSpecular","Noisy"):
        imgs=[]
        for c in (0,1):
            img,_=lab.run("roughRoom",view+str(c),**options(rt_cache=c,rt_frames=16,rt_samples=1,
                          rt_bounces=1 if view=="Noisy" else 4,rt_view=view))
            imgs.append(img)
        require(np.array_equal(*imgs),view+" repeated direct lighting")
        result[view]=float(imgs[0].max())
    require(result["DirectDiffuse"]>0 and result["DirectSpecular"]>0,"untested direct lighting")
    shots=dynamic_room(lab.scenes)
    chosen=(0,8,12,16,21,27,33,39)
    seq=[shots[i] for i in chosen]
    pt=lab.run("cacheMotion","moving-reference","PathTracing",sequence=seq,pt_sky=0,pt_samples=128,pt_bounces=4)
    dynamic=[]
    for enabled in (0,1):
        name=f"moving-{enabled}"
        images=lab.run("cacheMotion",name,sequence=shots,**options(rt_frames=1,rt_cache=enabled,
                       rt_cache_slots=32768,rt_samples=3))
        rows=work(lab,name,enabled)
        dynamic.append([dict(frame=i,stats=rows[i],error=heatmap(lab.root,name+str(i),images[i][0],ref))
                        for i,(ref,meta) in zip(chosen,pt)])
    result["motion"]=dynamic
    require(all(x["error"]["mae"]==0 for run in dynamic for x in run if x["frame"]==16),
            "dark reference not black")
    return result



def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--test",choices=("records","motion","separated","performance","quality"),default="records")
    args=parser.parse_args()
    lab=Lab(args.viewer,args.root,(193,109) if args.test=="performance" else (97,55))
    result=dict(records=records,motion=motion,separated=separated,performance=performance,quality=quality)[args.test](lab)
    save(args.root/(args.test+".json"),result)
    print(args.test,"passed")


if __name__=="__main__":
    main()
