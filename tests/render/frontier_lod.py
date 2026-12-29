"""Continuous cluster LOD, hardware/compute visibility, Hi-Z and shadow comparisons."""
import argparse
import hashlib
import math
import os
from pathlib import Path
import struct

import numpy as np

from frontier_fixtures import camera
from frontier_geometry import terrain, command
from frontier_lab import Lab, heatmap, read, require, save


def lit_patches(root):
    path=terrain(root)
    doc=read(path)
    lights="KHR_lights_punctual"
    doc.update(extensionsUsed=[lights],extensions={lights:dict(lights=[
        dict(type="directional",intensity=3.,color=[1,.93,.86])])})
    doc["scenes"][0]["nodes"].append(len(doc["nodes"]))
    doc["nodes"].append(dict(name="sun",rotation=[0,math.sin(.28),0,math.cos(.28)],
                             extensions={lights:dict(light=0)}))
    # Instances at the same depth. Lock one dimension of the third patch
    # to exercise the maximum singular scale instead of a uniform average.
    doc["nodes"][1]["scale"]=[.42]*3
    doc["nodes"][3]["scale"]=[.55,1,.55]
    save(path,doc)
    return path


class Directory:
    def __init__(self,path):
        data=path.read_bytes()
        self.sha=hashlib.sha256(data).hexdigest()
        m,n,p=struct.unpack_from("<III",data,24)
        start=64+m*40+n*12
        self.pages=[struct.unpack_from("<3Q9I7f",data,start+88*i) for i in range(p)]
        self.meshes=[struct.unpack_from("<Q8I",data,64+40*i) for i in range(m)]
        self.roots=[j for mesh in self.meshes for j in range(mesh[5],mesh[4])]
        self.leaves=[i for i,p in enumerate(self.pages) if not p[4]]
        self.verified=set()

    def coverage(self,s):
        ids=s["pages"]
        signature=tuple(ids)
        if signature in self.verified:return
        selected=set(ids)
        require(len(selected)==len(ids)==s["selected"],"duplicate cluster ID")
        # Top-down independence check. Every group is selected completely
        # or replaced completely. There must be no additional orphan draws.
        def visit(i):
            first,stop,child,end=self.pages[i][5:9]
            require(first==i,"entered partial group")
            if i in selected:
                for j in range(i,stop):
                    require(j in selected,"partially selected shared parent")
                    selected.remove(j)
            else:
                require(child<end,"leaf hole")
                while child<end:child=visit(child)
            return stop
        for mesh in self.meshes:
            i=mesh[5]
            while i<mesh[4]:i=visit(i)
        require(not selected,"ancestor and descendant drawn together")
        require(sum(self.pages[i][10]//3 for i in ids)==s["triangles"],"incorrect indirect coverage")
        self.verified.add(signature)

    def detail(self,indices,mesh):
        return sum(self.pages[i][10]//3 for i in indices if self.pages[i][3]==mesh)


def poses(patch,hold):
    stops=([(0,0,z) for z in (6,32,3,1.5,6)] if patch else
           [(9,1.7,0),(0,1.7,0),(-7,6,1),(9,1.7,0)])
    targets=([(0,0,0)]*len(stops) if patch else
             [(-7,1.7,0),(10,2,2),(4,3,-1),(-7,1.7,0)])
    result=[]
    indices=[]
    for i,(pos,target) in enumerate(zip(stops,targets)):
        # Continuous travel, a quick turn, then a static interval long
        # enough to resolve feedback and separate camera motion from noise.
        if i and patch:
            for t in np.linspace(0,1,8)[1:-1]:
                result.append(dict(camera=camera(np.add(np.multiply(stops[i-1],1-t),np.multiply(pos,t)),target)))
        result.extend([dict(camera=camera(pos,target))]*hold)
        indices.append(len(result)-1)
    return result,indices


def run(viewer,root,model):
    root.mkdir()
    data=root/"lod.fvg"
    meta=root/"lod.fscene"
    stats=command(viewer,model,"--build-geometry",data,"--scene-data",meta)
    layout=Directory(data)
    patch=model.stem=="terrain"
    path,stops=poses(patch,20)
    lab=Lab(viewer,root,(321,181),model.parent)
    output=dict(archive=stats,digest=layout.sha,stops=stops,runs={},diff={})
    def draw(name,tvb=1,pixels=10 if patch else 6,occlusion=1,shaded=False,source=False):
        config=dict(tvb2=tvb,debug_view="Shaded" if shaded else "Normal",atlas=1,frustum=1,
                    occlusion=occlusion,pt_sky=.3)
        if not source:
            config.update(geometry=(meta,data),geometry_cut="stream",vg_lod_px=pixels)
        result=lab.run(model.stem,name,"DiagnosticRaster",sequence=path,**config)
        for i,(rgb,info) in enumerate(result):
            require(info["compute_atlas"]==bool(tvb) and info["async_visibility"]==bool(tvb),
                    name+" fallback")
            if source:continue
            s=info["stream"]
            layout.coverage(s)
            require(info["geometry_cut"]=="stream" and s["frame"]==i+3 and s["failed"]==0 and
                    s["shadow_triangles"]==s["triangles"] and s["shadow_draws"]==s["selected"] and
                    s["resident"]>=s["selected"] and s["copies"]<=stats["pages"],name+" mapping")
        if not source:
            rows=[info["stream"] for _,info in result]
            for i in stops:
                s=rows[i]
                require(not s["pending"] and not s["last_misses"] and s["pages"]==rows[i-2]["pages"],
                        f"{name} did not settle at {i}, pending={s['pending']}, misses={s['last_misses']}")
                c=s["culling"]
                require(c["frame"]==s["frame"] and c["token"]>0 and c["input"]==s["selected"] and
                        c["visible"]+c["frustum"]+c["occlusion"]==c["input"],
                        name+" wrong active cluster count")
                if not pixels:require(s["pages"]==layout.leaves,name+" incomplete leaf cut")
            require(rows[-1]["retired_frames"]>0 and rows[-1]["copies"]>stats["roots"],"static scene")
            require(len({s["table"] for s in rows})==len(rows),"stale frame table")
            require(rows[stops[0]]["pages"]==rows[-1]["pages"],"wrong revisit")
            if pixels:
                require(len({tuple(s["levels"]) for s in rows})>=4 and
                        max(sum(x>0 for x in s["levels"]) for s in rows)>=2,"no multi-tier selection")
                if patch:
                    ids=rows[stops[0]]["pages"]
                    detail=[layout.detail(ids,j) for j in range(4)]
                    require(detail[0]<min(detail[1:]),"ignored instance scale")
                    output["scaled"]=detail
            if occlusion:
                require(max(s["culling"]["tested"] for s in rows if "culling" in s)>0,"no Hi-Z")
                if not patch:
                    require(max(s["culling"]["occlusion"] for s in rows if "culling" in s)>0,"occlusion inactive")
            require(max(s["culling"]["frustum"] for s in rows if "culling" in s)>0,"frustum inactive")
            output["runs"][name]=[{k:v for k,v in rows[i].items() if k!="pages"} for i in stops]
            print(name,[rows[i]["levels"] for i in stops],flush=True)
        save(root/"lod.json",output)
        return [result[i] for i in stops]

    def compare(name,a,b,threshold,compare_ids=True):
        values=[]
        for k,((x,s),(y,t)) in enumerate(zip(a,b,strict=True)):
            if compare_ids:require(s["stream"]["pages"]==t["stream"]["pages"],name+" inconsistent selection")
            diff=heatmap(root,name+"-"+str(k),x,y)
            values.append(diff)
            require(diff["mae"]<=threshold,f"{name} MAE {diff['mae']} at {k}")
            if name=="shadows":
                require(min(x.std(),y.std())>.02,"black shadow views")
                dark=np.mean((x.max(axis=-1)<.015)&(y.max(axis=-1)>.15))
                require(dark<=.002,name+" shadow holes")
                diff["lost"]=float(dark)
        output["diff"][name]=values
        print(name,max(x["mae"] for x in values),flush=True)
        save(root/"lod.json",output)

    normal=draw("compute")
    hardware=draw("hardware",tvb=0)
    compare("normals",normal,hardware,.003)
    compare("occlusion",normal,draw("no-occlusion",occlusion=0),.0001)
    full=draw("leaves",pixels=0,occlusion=0)
    compare("source",full,draw("original",source=True,occlusion=0),0,False)
    output["lod_error"]=[heatmap(root,"lod-"+str(i),x[0],y[0]) for i,(x,y) in enumerate(zip(normal,full))]
    lit=draw("lit",shaded=True)
    compare("shadows",lit,draw("lit-hardware",tvb=0,shaded=True),.03)
    output["unique_cuts"]=len(layout.verified)
    save(root/"lod.json",output)


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("--scene",type=Path)
    cli.add_argument("--scene-only",action="store_true")
    args=cli.parse_args()
    os.environ["MGIP_FRONTIER_STREAM_TRACE"]="1"
    scenes=[] if args.scene_only else [lit_patches(args.root/"fixtures")]
    if args.scene:scenes.append(args.scene)
    require(scenes,"no scenes")
    for scene in scenes:run(args.viewer,args.root/scene.stem,scene)
