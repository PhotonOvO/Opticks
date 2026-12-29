"""Phase 1 feature isolation. Observe GPU work as well as the requested switches."""
import argparse
from collections import Counter
from pathlib import Path
import numpy as np

from frontier_cache import cache_room
from frontier_fixtures import save
from frontier_lab import Lab, read, require, compare_views, heatmap
from frontier_wavefront import lines, audit

ON = dict(rt_wavefront=1,rt_cache=1,rt_reuse="PT",rt_guiding=1,rt_adaptive=1,
          rt_frame_ms=200,rt_light_tree=1,vb_materials=1,rt_restir=1,rt_denoise=1,
          rt_compact=1,rt_motion=1)
OFF = dict({k:0 for k in ON},rt_reuse="Off")
FRAMES=16


def scene(lab):
    cache_room(lab)
    doc=read(lab.scenes/"roughRoom.gltf")
    ext="KHR_lights_punctual"
    lights=[dict(type="point",color=[1,.3,.1],intensity=3000.),
            dict(type="point",color=[.1,.4,1],intensity=8700.)]
    doc.setdefault("extensionsUsed",[]).append(ext)
    doc.setdefault("extensions",{})[ext]=dict(lights=lights)
    for i,x in enumerate((-1.2,1.2)):
        doc["scenes"][0]["nodes"].append(len(doc["nodes"]))
        doc["nodes"].append(dict(translation=[x,.45,.7],extensions={ext:dict(light=i)}))
    save(lab.scenes/"joint.gltf",doc)


def count(rows,key):
    return sum(int(r[key]) for r in rows)


def check(lab,name,opts):
    config=dict(rt_seed=103,rt_samples=3,rt_bounces=3,rt_frames=FRAMES,tvb2=1,
                rt_cache_slots=32768,rt_view="Beauty")
    config.update(opts)
    image,info=lab.run("joint",name,**config)
    require(np.max(image)>0,name+" black image")
    text=(lab.root/name/"render.log").read_text()
    measurements=lines(text,"FrontierRT","cache_hits")
    stages=Counter(r["stage"] for r in lines(text,"FrontierSpan") if r["valid"]=="1")
    calls=lines(text,"FrontierRT","dispatches")
    timers=lines(text,"FrontierTimeline")
    paths=lines(text,"FrontierPaths")
    budget=lines(text,"FrontierBudget")
    reuse=lines(text,"FrontierReuse")
    wave=lines(text,"FrontierWave")
    require(all(len(rows)==FRAMES for rows in (measurements,calls,paths,budget,timers)),name+" dropped counter")
    require(not count(timers,"missing"),name+" timing missing")
    require(count(measurements,"diffuse")>0 and count(measurements,"spec")>0,name+" missing lobe")
    for k in ("rt_wavefront","rt_cache","rt_guiding","rt_adaptive","rt_light_tree",
              "vb_materials","rt_denoise","rt_compact","rt_motion"):
        require(bool(info[k])==bool(config[k]),name+" implicit switch "+k)
    observed=dict(wave=count(paths,"traversal"),hits=count(measurements,"cache_hits"),
                  temporal=count(reuse,"temporal"),spatial=count(reuse,"spatial"),
                  validation=count(reuse,"validated"),guide=count(paths,"guided_draws"),
                  adaptive=count(measurements,"reduced"),tree=stages["di.light_tree"],
                  bins=stages["VB2.ComputeMaterials"],di=count(measurements,"temporal"),
                  filter=count(calls,"dispatches"),tiles=count(measurements,"tiles"),
                  feedback=sum(r["status"]!="disabled" for r in budget))
    expect=dict(wave=config["rt_wavefront"],hits=config["rt_cache"],
                temporal=config["rt_reuse"]!="Off",spatial=config["rt_reuse"]!="Off",
                validation=config["rt_reuse"]!="Off",guide=config["rt_guiding"],
                adaptive=config["rt_adaptive"],tree=config["rt_light_tree"],
                bins=config["vb_materials"],di=config["rt_restir"],filter=config["rt_denoise"],
                tiles=config["rt_compact"] and not (config["rt_wavefront"] or config["rt_adaptive"]),
                feedback=config["rt_frame_ms"])
    for key,enabled in expect.items():
        require(bool(observed[key])==bool(enabled),f"{name} work mismatch {key} {observed[key]} vs {enabled}")
    require(info["rt_reuse"]==("Off","GI","PT").index(config["rt_reuse"]),"mode")
    require(len(wave)==FRAMES*int(config["rt_wavefront"]),name+" queue dispatch")
    require(stages["VB2.TriangleFilter"]==FRAMES*int(config["tvb2"]),name+" visibility scheduling")
    if info["backend"]=="metal":
        surface=lines(text,"FrontierSurface")
        require(len(surface)==FRAMES and all(int(s["draws"])>0 and
                s["coverage"]==("compute" if config["tvb2"] else "hardware") and
                s["attributes"]==("binned" if config["vb_materials"] else "triangle")
                for s in surface),name+" unexpected coverage or attribute source")
    require(not count(reuse,"mismatch") and not count(budget,"missing"),name+" invalid samples")
    require(all(float(r["scale"])==1 and int(r["pressure"])==0 and int(r["rays"])==3 for r in budget),
            name+" unexpected budget change")
    if config["rt_wavefront"]:
        audit(text,config)
    require(bool(lines(text,"FrontierCache"))==bool(config["rt_cache"]),name+" cache storage")
    require(bool(lines(text,"FrontierGuide"))==bool(config["rt_guiding"]),name+" guide storage")
    return image,info,dict(request=config,counts=observed,stages=dict(stages),filter=info["denoiser"])


def matrix(lab):
    scene(lab)
    lab.env["MGIP_FRONTIER_TIMELINE"]="1"
    # Hold VB2 fixed while isolating material bins. They require the primitive
    # IDs from VB2. Hardware visibility has its own controls below.
    cases=dict(off=OFF,all=ON)
    for key in ON:
        cases["only-"+key]=dict(OFF,**{key:ON[key]})
        cases["without-"+key]=dict(ON,**{key:OFF[key]})
    cases.update(gi=dict(OFF,rt_reuse="GI"),joint_gi=dict(ON,rt_reuse="GI"),
                 hardware=dict(OFF,tvb2=0),hardware_joint=dict(ON,tvb2=0,vb_materials=0))
    result={}
    images={}
    common=None
    for name,options in cases.items():
        image,info,row=check(lab,name,options)
        if common:
            compare_views(info,common,("primitives","materials","textures","rt_seed","rt_frames","max_bounces"))
        else:
            common=info
        result[name]=row
        images[name]=image
        save(lab.root/"matrix.json",result)
    for name in ("only-rt_wavefront","only-rt_compact","only-rt_frame_ms"):
        require(np.array_equal(images["off"],images[name]),name+" changed raw HDR")
    require(not np.array_equal(images["off"],images["only-rt_light_tree"]),"hierarchy proposal inactive")
    for src,dst in (("hardware","off"),("hardware_joint","without-vb_materials")):
        row=heatmap(lab.root,src,images[src],images[dst])
        require(row["mae"]<.01,src+" visibility error")
        result[src]["vs_vb2"]=row
        if common["backend"]=="metal":
            # At (8,37) and (10,37) the aperture's touching edges go
            # through pixel centers. One lost sample also perturbs future
            # guiding proposals in other pixels. Test the actual receivers.
            for view in ("Normal","Roughness","Depth","Noisy"):
                pair=[]
                for label in (src,dst):
                    options=dict(result[label]["request"],rt_view=view)
                    frame,meta=lab.run("joint",label+"-"+view,**options)
                    compare_views(meta,common)
                    pair.append(frame)
                result[src][view]=heatmap(lab.root,src+"-"+view,*pair)
                require(np.array_equal(*pair),src+" differs at "+view)
    return result


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    args=parser.parse_args()
    lab=Lab(args.viewer,args.root,(159,91))
    result=matrix(lab)
    save(lab.root/"matrix.json",result)
    print(len(result),"ablation cases passed")


if __name__=="__main__":
    main()
