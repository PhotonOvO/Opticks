"""Hold a projected threshold, fly through a doorway and resize without reloading."""
import argparse
import math
import os
from pathlib import Path

import numpy as np

from frontier_fixtures import camera
from frontier_geometry import command
from frontier_lab import Lab, read, save, require
from frontier_lod import Directory, lit_patches


def doorway(root):
    model=lit_patches(root)
    doc=read(model)
    # A different, saturated occluder makes a stale panel visible after
    # crossing the opening. The back wall and patches remain in the frustum.
    mat=len(doc["materials"])
    doc["materials"].append(dict(pbrMetallicRoughness=dict(baseColorFactor=[.05,.9,.1,1])))
    box=len(doc["meshes"])
    doc["meshes"].append(dict(primitives=[dict(doc["meshes"][2]["primitives"][0],material=mat)]))
    for name,x,y,w,h in [("left",-2.2,0,3.2,5),("right",2.2,0,3.2,5),("top",0,1.8,1.2,1)]:
        doc["scenes"][0]["nodes"].append(len(doc["nodes"]))
        doc["nodes"].append(dict(name=name,mesh=box,translation=[x,y,3],scale=[w,h,.2]))
    save(model,doc)
    return model


def path(layout,size):
    # Invert the projected error inequality independently. Camera at the
    # origin in XY, mesh 1 is unscaled and untranslated along the view axis.
    focal=.5*size[1]/math.tan(math.pi/8)
    group=layout.meshes[1][5]
    z=max(p[12]*focal/10+.5*(p[15]+p[18]+np.linalg.norm(np.subtract(p[16:],p[13:16])))
          for p in layout.pages if p[5]==group)
    seq=[]
    def pose(d,x=0,n=1,size=None,cut=False):
        for i in range(n):
            entry=dict(camera=camera([x,0,d],[x,0,0]))
            if not i and size:entry["viewport"]=size
            if not i and cut:entry["cut"]=True
            seq.append(entry)
    pose(z*.8,n=20)
    for i in range(32):pose(z*(1.01 if i%2 else .99))
    # Stop on the far side of the band. A motion-only hysteresis must not
    # change the final stationary result, regardless of approach.
    pose(z*1.01,n=16)
    pose(3.9,1.1,n=14)
    for d,x in [(3.5,.7),(3.25,.3),(3.05,.1),(2.95,0),(2.7,-.2),(1.4,-.3)]:
        pose(d,x)
    pose(1.4,-.3,n=19)
    pose(1.4,-.3,n=18,size=[129,73])
    pose(1.4,-.3,n=18,size=[441,249])
    pose(19,n=18,cut=True,size=list(size))
    pose(1.4,-.3,n=18)
    pose(z*.8,n=18)
    return group,z,seq


def mask(info,shape):
    h,w=shape
    y,x=np.mgrid[0:h,0:w]
    ids=((x+.5)*12/w).astype(int)+12*((h-y-.5)*6/h).astype(int)
    return ((np.array(info["invalid"])[ids//24]>>(ids%24))&1).astype(bool)


def run(viewer,root):
    os.environ["MGIP_FRONTIER_STREAM_TRACE"]="1"
    size=(321,181)
    model=doorway(root/"fixture")
    data,meta=root/"test.fvg",root/"test.fscene"
    build=command(viewer,model,"--build-geometry",data,"--scene-data",meta)
    layout=Directory(data)
    group,z,seq=path(layout,size)
    lab=Lab(viewer,root,size,model.parent)
    report=dict(group=group,z=z,archive=build,frames=len(seq),runs={})
    def draw(name,mode="Albedo",stable=True,taa=0,source=False):
        cfg=dict(tvb2=1,debug_view=mode,taa=taa,frustum=1,occlusion=1,atlas=1,pt_sky=.3)
        if not source:
            cfg.update(geometry=(meta,data),geometry_cut="stream",vg_lod_px=10,vg_transition=int(stable))
        images=lab.run(model.stem,name,"DiagnosticRaster",sequence=seq,**cfg)
        if source:return images
        rows=[info["stream"] for _,info in images]
        for i,s in enumerate(rows):
            layout.coverage(s)
            require(s["frame"]==i+3 and s["transition"]==stable and
                    s["shadow_triangles"]==s["triangles"] and s["failed"]==0,name+" invalid frame")
            if i:
                diff=len(set(s["pages"])^set(rows[i-1]["pages"]))
                require(s["delta"]==diff and (s["version"]!=rows[i-1]["version"])==bool(diff),
                        name+" incorrect history version")
                if not diff:require(not any(s["invalid"]),name+" history constantly rejected")
        changes=[i for i,s in enumerate(rows) if s["delta"]]
        toggles=[i for i in range(22,52) if (group in rows[i]["pages"])!=(group in rows[i-1]["pages"])]
        result=dict(toggles=toggles,changes=changes,limits=[rows[i]["triangles"] for i in (19,67,106,124,142,160,178,196)])
        report["runs"][name]=result
        save(root/"transition.json",report)
        print(name,result,flush=True)
        require(len(toggles)==0 if stable else len(toggles)>=22,name+" wrong threshold response")
        for i in (19,67,81,106,124,142,160,178,196):
            require(not any(s["delta"] or s["pending"] or s["last_misses"] for s in rows[i-2:i+1]),
                    f"{name} unstable frame {i}")
        require(rows[19]["pages"]==rows[-1]["pages"] and rows[106]["pages"]==rows[178]["pages"] and
                group not in rows[19]["pages"] and group in rows[67]["pages"],name+" stationary hysteresis")
        require(rows[124]["triangles"]<rows[106]["triangles"]<rows[142]["triangles"],name+" resize")
        if stable:
            require(sum(161<=i<=177 for i in changes)>=3,name+" hot cut did not transition")
        return images
    raw=draw("raw",stable=False)
    stable=draw("stable")
    velocity=draw("velocity","Velocity",taa=1)
    temporal=draw("taa",taa=1)
    full=draw("source",source=True)
    checks=dict(local=0,velocity_pixels=0,stale=0,lost=0,max_error=0.,cuts=len(layout.verified))
    for i,(a,b,v,t,ref) in enumerate(zip(raw,stable,velocity,temporal,full,strict=True)):
        # Every hot end point must have the identical geometry as stateless
        # selection. Check an independent full geometry render while moving.
        if i in (19,67,81,106,124,142,160,178,196):
            require(a[1]["stream"]["pages"]==b[1]["stream"]["pages"],"path-dependent LOD")
        err=float(np.abs(b[0]-ref[0]).mean())
        checks["max_error"]=max(checks["max_error"],err)
        checks["lost"]+=int(((b[0].max(-1)<.015)&(ref[0].max(-1)>.15)).sum())
        # Unchanged camera after the crossing. Compare every velocity
        # pixel against independently decoded NDC mask bits, including
        # odd sizes and tile edges, with zero tolerance.
        if i and seq[i]["camera"]==seq[i-1]["camera"] and "viewport" not in seq[i]:
            expected=mask(v[1]["stream"],v[0].shape[:2])
            require(np.all(v[0]==expected[...,None]),f"motion history mask at {i}")
            checks["local"]+=int(0<expected.sum()<expected.size)
            checks["velocity_pixels"]+=int(expected.sum())
        def green(x):
            return x[...,1]>1.4*np.maximum(x[...,0],x[...,2])
        if i==81:require(green(t[0]).mean()>.8,"door missing")
        if 83<=i<143:
            require(not green(ref[0]).any(),"door still visible in source")
            checks["stale"]+=int(green(t[0]).sum())
    report["checks"]=checks
    save(root/"transition.json",report)
    print(checks,flush=True)
    require(checks["local"]>=20 and checks["velocity_pixels"]>100000,"non-local rejection")
    require(checks["lost"]==checks["stale"]==0 and checks["max_error"]<=.0001,"stale or missing surface")


if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("viewer",type=Path)
    ap.add_argument("output",type=Path)
    args=ap.parse_args()
    args.output.mkdir(parents=True,exist_ok=True)
    run(args.viewer,args.output)
