"""Check specialized Metal programs against the shared entry on raw path outputs."""
import argparse
from pathlib import Path
import numpy as np

from frontier_bins import fixture
from frontier_cache import cache_room
from frontier_fixtures import Scene, camera, save
from frontier_texture_feedback import mirror
from frontier_lab import Lab, heatmap, require
from frontier_performance import FIXED
from frontier_wavefront import lines


def collect(folder,frames):
    text=(folder/"render.log").read_text()
    rows={}
    for tag,key in (("FrontierRT","cache_hits"),("FrontierPaths",None),("FrontierRays",None),
                    ("FrontierCache",None),("FrontierGuide",None),("FrontierReuse",None),
                    ("FrontierShift",None),("FrontierBounce",None)):
        data=lines(text,tag,key)
        if data:
            require(len(data)==frames*(8 if tag=="FrontierBounce" else 1),tag+" incomplete")
        rows[tag]=data
    return rows


def compare(lab,ref,scene,tag,simple=True,resident=True,**opts):
    name=tag+"/specialized"
    test,info=lab.run(scene,name,**opts)
    original,_=ref.run(scene,tag+"/unified",**opts)
    require(info["backend"]=="metal","these programs are Metal only")
    metrics=heatmap(lab.root,tag+"-heatmap",original,test)
    require(np.array_equal(test,original),tag+" HDR changed "+str(metrics["mae"]))
    text=(lab.root/name/"render.log").read_text()
    wave=int(opts.get("rt_wavefront",0))
    reuse=int(opts.get("rt_reuse","Off")!="Off")
    count=1+2*wave+3*reuse
    simple=bool(simple and (wave or reuse))
    require(lines(text,"FrontierKernels")==[{"programs":str(count)}],tag+" unexpected active programs")
    require(lines(text,"FrontierPrograms")==[dict(created=str(count),wave=str(wave),
            reuse=str(reuse),unified="0")],tag+" cold program creation")
    control=(lab.root/tag/"unified/render.log").read_text()
    require(lines(control,"FrontierKernels")==[{"programs":"1"}],"missing independent scheduling control")
    observed=lines(text,"FrontierTransport")
    require(observed==[{"simple_opaque":str(int(simple))}],tag+" wrong material path "+str(observed))
    resident=bool(resident and simple)
    require(lines(text,"FrontierLighting")==[{"resident_no_emitters":str(int(resident))}],
            tag+" wrong lighting specialization")
    if lab.viewer==ref.viewer:
        require(lines(control,"FrontierLighting")==[{"resident_no_emitters":"0"}],
                tag+" specialized lighting in unified control")
        require(lines(control,"FrontierPrograms")==[dict(created="1",wave="0",reuse="0",unified="1")],
                tag+" missing unified program")
    if lab.viewer==ref.viewer or lines(control,"FrontierTransport"):
        require(lines(control,"FrontierTransport")==[{"simple_opaque":"0"}],tag+" specialized control")
    a=collect(lab.root/name,opts["rt_frames"])
    b=collect(lab.root/tag/"unified",opts["rt_frames"])
    for key in a:
        require(a[key]==b[key],tag+" counters changed "+key)
    return dict(hdr=metrics,frames=opts["rt_frames"],simple_opaque=simple,resident_no_emitters=resident,programs=count,counts={k:len(v) for k,v in a.items()})


def transitions(lab,ref,tag,virtual):
    # The lamp is outside the camera frustum. Turn it off and back on
    # without rebuilding the scene. Alternatively, reflect a textured
    # panel behind the camera, lit by a point light and no mesh emitter.
    scene="mirror-lit" if virtual else "window"
    count=24 if virtual else 20
    poses=[dict(camera=camera((0,0,2 if virtual else 6))) for _ in range(count)]
    config=dict(FIXED,rt_frames=1,rt_samples=1,rt_adaptive=0,rt_seed=117,
                pt_sky=0,rt_denoise=0,rt_upscale=0,rt_view="Noisy")
    if virtual:
        config.update(vt_stream=1,vt_mb=4,vt_storage="Atlas",rt_view="IndirectSpecular")
    else:
        for i in range(4,count,4):
            color=[1.,.9,.7] if i%8==0 else [0.,0.,0.]
            poses[i]["materials"]=[dict(material=1,emissive=color)]
    actual=lab.run(scene,tag+"/specialized",sequence=poses,**config)
    control=ref.run(scene,tag+"/unified",sequence=poses,**config)
    path=lab.root/tag/"specialized"
    text=(path/"render.log").read_text()
    variants=[int(row["resident_no_emitters"]) for row in lines(text,"FrontierLighting")]
    created=[int(row["created"]) for row in lines(text,"FrontierPrograms")]
    require(variants==([0] if virtual else [0,1,0,1,0]), tag+" material transitions "+str(variants))
    # Only the wave, temporal, spatial and validation shaders change.
    # The surface and ray programs survive every lamp edit.
    require(created==([6] if virtual else [6,4,0,0,0]),tag+" recreated programs "+str(created))
    require(all(row["simple_opaque"]=="1" for row in lines(text,"FrontierTransport")),
            tag+" unexpectedly used layered transport")
    errors=[]
    means=[]
    for i,((a,m),(b,n)) in enumerate(zip(actual,control,strict=True)):
        errors.append(float(np.abs(a-b).max()))
        means.append(float(a.mean()))
        if errors[-1]:
            heatmap(lab.root,tag+"-frame-"+str(i),b,a)
        if virtual:
            for k in ("rays","uploads","last_misses"):
                require(m["vt"][k]==n["vt"][k],tag+" different texture demand")
    require(max(errors)==0,tag+" HDR changed "+str(errors))
    require(collect(path,count)==collect(lab.root/tag/"unified",count),tag+" different work")
    result=dict(frames=count,errors=errors,mean=means,variants=variants,created=created)
    if virtual:
        vt=actual[-1][1]["vt"]
        require(vt["rays"]>0 and vt["uploads"]>0 and vt["last_misses"]==0 and means[-1]>0,
                tag+" missing reflected page requests")
        result["ray_taps"]=vt["rays"]
        result["uploads"]=vt["uploads"]
    else:
        require(all((v>0)==((i//4)%2==0) for i,v in enumerate(means)),tag+" stale lamp "+str(means))
    return result


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--control")
    parser.add_argument("--scene",type=Path,default=Path("out/sponza/camera.gltf"))
    args=parser.parse_args()
    result={}
    def setup(dim,models=None):
        ref=Lab(args.control or args.viewer,args.root,dim,models)
        ref.env["MGIP_FRONTIER_UNIFIED_KERNEL"]="1"
        lab=Lab(args.viewer,args.root,dim,models)
        lab.env.pop("MGIP_FRONTIER_UNIFIED_KERNEL",None)
        return lab,ref
    lab,ref=setup((137,79))
    cache_room(lab)
    fixture(lab.scenes,"cutout",0)
    for key,layer in (("coat",dict(extensions={"KHR_materials_clearcoat":{"clearcoatFactor":.5}})),
                      ("ior",dict(extensions={"KHR_materials_ior":{"ior":1.33}})),
                      ("blend",dict(alphaMode="BLEND"))):
        model=Scene(lab.scenes,key)
        model.add(model.material(),(0,0,-1),(4,4,.1))
        # One off-screen layer is enough. Secondary rays and shadow
        # queries may visit materials that the raster pass culled.
        model.add(model.material(**layer),(11,0,1))
        model.finish("Plain center, non-default material off camera.")
    fallback={"glass","cutout","coat","ior","blend"}
    for scene,mode,changes in [
            ("cutout","mask",dict(rt_samples=1,rt_adaptive=0)),
            ("coat","coat",dict()),
            ("ior","ior",dict()),
            ("blend","blend",dict()),
            ("glass","glass",dict(rt_queue_capacity=4096,rt_adaptive=0)),
            ("roughRoom","room",dict(rt_bounces=4,rt_samples=4)),
            ("balls","mirror",dict(rt_reuse="GI")),
            ("roughRoom","inline",dict(rt_wavefront=0)),
            ("roughRoom","no-reuse",dict(rt_reuse="Off")),
            ("roughRoom","inline-only",dict(rt_wavefront=0,rt_reuse="Off")),
            ("wall","wall",dict(rt_shift="Replay")),
            ("window","reconnect",dict(rt_shift="Reconnect"))]:
        config=dict(FIXED,rt_seed=153,rt_view="Noisy",rt_frames=11,rt_upscale=0,rt_denoise=0)
        config.update(changes)
        result[mode]=compare(lab,ref,scene,mode,simple=scene not in fallback,
                             resident=scene in {"wall","balls"},**config)
    result["lamp-edits"]=transitions(lab,ref,"lamp-edits",False)
    mirror(lab.scenes)
    result["virtual-reflection"]=transitions(lab,ref,"virtual-reflection",True)
    lab,ref=setup((493,277),args.scene.parent)
    for view in ("Noisy","Normal","IndirectDiffuse","IndirectSpecular"):
        config=dict(FIXED,rt_seed=311,rt_frames=8,rt_view=view,rt_upscale=0,rt_denoise=0)
        result[view]=compare(lab,ref,args.scene.stem,view,**config)
    save(args.root/"comparisons.json",result)
    print(len(result),"specializations agree with original entry")


if __name__=="__main__":
    main()
