"""Build, validate and render independently addressable Frontier geometry pages."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess

import numpy as np

from frontier_fixtures import Scene, save
from frontier_lab import Lab, compare_views, heatmap, read, require


def terrain(root, divisions=64):
    root.mkdir(parents=True, exist_ok=True)
    s=Scene(root,"terrain")
    n=divisions+1
    y,x=np.mgrid[0:n,0:n].astype(float)/divisions
    u=x*2-1
    v=y*2-1
    z=.21*np.sin(8*u)*np.cos(7*v)+.06*np.sin(17*u+12*v)
    dy,dx=np.gradient(z,2/divisions)
    normals=np.stack([-dx,-dy,np.ones_like(u)],axis=-1)
    normals/=np.linalg.norm(normals,axis=-1,keepdims=True)
    k=(np.arange(divisions)[:,None]*n+np.arange(divisions)[None,:]).reshape(-1)
    idx=np.column_stack([k,k+1,k+n,k+1,k+1+n,k+n]).astype("<u4").ravel()
    attr=dict(POSITION=s.accessor(np.column_stack([a.ravel() for a in (u,v,z)]).astype("<f4")),
              NORMAL=s.accessor(normals.reshape(-1,3).astype("<f4")),
              TEXCOORD_0=s.accessor(np.column_stack([x.ravel(),y.ravel()]).astype("<f4")))
    s.geometry["sheet"]=dict(attributes=attr,indices=s.accessor(idx))
    for j,color in enumerate(((.85,.16,.035),(.045,.35,.78))):
        mat=s.material(color,rough=.42,doubleSided=True)
        for i in range(2):
            s.add(mat,(2.25*(i-.5),2.25*(j-.5),0),kind="sheet",name=f"patch{i}{j}")
    s.add(s.material((.45,.42,.39)),(0,0,-.6),(7,6,.1))
    s.finish("Four separate curved patches on a flat background. Opposite rows have different materials.")
    return root/"terrain.gltf"


def command(viewer, *args, failure=None):
    run=subprocess.run([viewer,*args],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,
                       text=True,timeout=240)
    if failure:
        require(run.returncode!=0 and failure in run.stdout, f"expected {failure}: {run.stdout[-400:]}")
        return run.stdout.strip().splitlines()[-1]
    require(run.returncode==0,run.stdout[-400:])
    return json.loads(run.stdout.strip().splitlines()[-1])


def directory(data, stats):
    # Decode the wire format outside the renderer. In particular, do not
    # derive the record sizes or root coverage from the reader under test.
    head=struct.unpack_from("<4IQ4I2Q2I",data)
    magic,version,size,stride,source,meshes,instances,pages,materials,_,length,nodes,flags=head
    require((magic,version,size,stride,source,length,flags)==
            (0x50475646,2,64,48,stats["identity"],len(data),0),"header layout")
    pos=size+40*meshes
    start=pos+12*instances
    index=start+88*pages
    roots=[]
    cold=[]
    bids=set()
    seen=set()
    material_ids=[]
    for i,mesh in enumerate(struct.iter_unpack("<Q8I",data[size:pos])):
        key,vertices,indices,begin,end,root,base,count,mask=mesh
        require(key==i+1 and begin<=root<end<=pages and indices%3==0 and mask<=1,"mesh range")
        for j in range(base,base+count):
            primitive,node,material=struct.unpack_from("<IIi",data,pos+12*j)
            require(primitive not in bids and node<nodes and -1<=material<materials,"instance mapping")
            bids.add(primitive)
            material_ids.append(material)
        for p in range(begin,end):
            record=struct.unpack_from("<3Q9I7f",data,start+88*p)
            identity,address,checksum,owner,level,g,h,first,last,n,k,size_bytes,error,*bounds=record
            require(identity not in seen and identity==((i+1)<<32)|(p-begin+1) and owner==i,"page ID")
            seen.add(identity)
            require(0<n<=min(vertices,k) and 0<k<=372 and k%3==0 and checksum and size_bytes,"cluster size")
            require(0<=level<stats["levels"] and 0<=error and g<=p<h<=end and last<=p,"dependencies")
            require(np.isfinite([error,*bounds]).all() and all(a<=b for a,b in zip(bounds[:3],bounds[3:])),
                    "bounds")
            (roots if p>=root else cold).append((address,size_bytes,k//3))
    require(bids==set(range(instances)) and len(seen)==pages,"directory coverage")
    require(sum(p[1] for p in roots)==stats["resident"] and
            sum(p[2] for p in roots)==stats["rootTriangles"] and len(roots)==stats["roots"],"pinned set")
    for addr,n,_ in roots+cold:
        require(addr==index,"overlap or gap")
        index+=n
    require(index==len(data) and len(roots)+len(cold)==pages,"payload length")
    return material_ids


def build(viewer,root,scene):
    table=[]
    copies=[]
    for label in ("first","again"):
        dest=root/(scene.stem+"-"+label+".fvg")
        row=command(viewer,scene,"--build-geometry",dest)
        require(row==command(viewer,"--check-geometry",dest),"mismatched archive")
        require(0<row["roots"]<row["pages"] and row["rootTriangles"]<row["triangles"],"no coarse geometry")
        require(row["encoded"]<row["decoded"] and row["levels"]>=3,"no compression or hierarchy")
        table.append(row)
        copies.append(dest.read_bytes())
    require(copies[0]==copies[1] and table[0]==table[1],"non-reproducible pages")
    data=copies[0]
    bindings=directory(data,table[0])
    require(command(viewer,scene,"--build-geometry",root/(scene.stem+"-first.fvg"),
                    failure="already exists") and data==(root/(scene.stem+"-first.fvg")).read_bytes(),
            "overwrote existing archive")
    if scene.stem=="terrain":
        require(bindings==[0,0,1,1,2],"changed material order")
        require(table[0]["triangles"]==32780 and table[0]["instances"]==5,"wrong source coverage")
    result=dict(table[0],sha256=hashlib.sha256(data).hexdigest(),bindings=len(bindings))
    checked=root/"fault.fvg"
    result["faults"]={"absent":command(viewer,"--check-geometry",root/"absent.fvg",failure="open geometry")}
    for label,offset,why in [("signature",0,"magic"),("old",4,"version"),("directory",85,"checksum"),
                             ("payload",len(data)-1,"page checksum"),("truncated",-1,"size")]:
        bad=bytearray(data)
        if offset<0:bad.pop()
        elif label=="old":struct.pack_into("<I",bad,offset,1)
        else:bad[offset]^=1
        checked.write_bytes(bad)
        result["faults"][label]=command(viewer,"--check-geometry",checked,failure=why)
    print(scene.stem,result,flush=True)
    return result


def upload(viewer,base,scene):
    root=base/scene.stem
    root.mkdir()
    file=root/"map.fvg"
    meta=root/"map.fscene"
    record=command(viewer,scene,"--build-geometry",file,"--scene-data",meta)
    lab=Lab(viewer,root,(257,145),scene.parent)
    results=dict(archive=record,metadata=meta.stat().st_size,cases={})
    configs={"raster":dict(mode="DiagnosticRaster",tvb2=1,atlas=1),
             "albedo":dict(mode="PathTracing",pt_aov="Albedo",pt_samples=1),
             "pt":dict(mode="PathTracing",pt_bounces=4,pt_samples=8),
             "normal":dict(rt_view="Normal",tvb2=0),
             "noisy":dict(rt_view="Noisy",vb_materials=1),
             "beauty":dict(rt_frames=8,rt_samples=1)}
    poses=read(scene.with_suffix(".json"))[::4] if scene.stem=="terrain" else None
    if poses:
        configs["motion"]=dict(rt_view="Noisy",rt_denoise=0,rt_frames=1,sequence=poses)
    def capture(kind,tag,**opts):
        r=lab.run(scene.stem,tag+"-"+kind,pt_sky=.3,**configs[kind],**opts)
        return r if isinstance(r,list) else [r]
    reference={k:capture(k,"original") for k in configs}
    if scene.stem=="terrain":
        require(meta.stat().st_size<scene.with_suffix(".bin").stat().st_size/20,"embedded geometry")
        scene.rename(root/"saved-source")
        scene.with_suffix(".bin").rename(root/"saved-mesh")
    loaded=set()
    coarse={}
    for cut,seed in [("roots",0),("full",0),("full",4294967295),("full",9141)]:
        tag=cut+str(seed)
        ordered=set()
        rows={}
        for key in configs:
            images=capture(key,tag,geometry=(meta,file),geometry_cut=cut,page_order=seed)
            if cut=="roots":
                coarse[key]=images
            rows[key]=[]
            for i,((expected,src),(image,info)) in enumerate(zip(reference[key],images,strict=True)):
                require(image.std()>.001 and image.max()>.01,key+" unlit")
                if key!="raster":compare_views(info,src,("channel","materials","primitives","textures"))
                require(info["geometry_id"]==record["identity"] and info["geometry_cut"]==cut and
                        info["mesh_copies"]>=info["geometry_pages"] and info["mesh_upload_bytes"]>0 and
                        info["resident_base_triangles"]==record["rootTriangles" if cut=="roots" else "triangles"],
                        tag+" wrong submission")
                ordered.add(info["geometry_order"])
                if cut=="roots":
                    require(info["geometry_reads"]==info["geometry_pages"]==record["roots"] and
                            info["geometry_read_bytes"]==record["resident"] and
                            info["mesh_upload_bytes"]<src["mesh_upload_bytes"],"non-root work")
                else:
                    require(info["geometry_reads"]>record["roots"],"missing fine upload")
                error=heatmap(root,tag+"-"+key+"-"+str(i),image,expected)
                rows[key].append(error)
                if cut=="full":
                    require(np.array_equal(image,expected),f"{tag} {key} changed output {error['mae']}")
        require(len(ordered)==1,"page order changed for a fixed seed")
        loaded.update(ordered)
        results["cases"][tag]=dict(order=ordered.pop(),errors=rows,reads=info["geometry_reads"],
                                copies=info["mesh_copies"],bytes=info["mesh_upload_bytes"])
        save(root/"comparison.json",results)
        print(scene.stem,tag,"reads",info["geometry_reads"],"copies",info["mesh_copies"],"bytes",
              info["mesh_upload_bytes"],"maximum MAE",max(e["mae"] for r in rows.values() for e in r),flush=True)
    require(len(loaded)==4,"no order permutation")

    # Corrupt a vertex stream belonging only to the fine cut. A coarse
    # preview must still work, but the full cut must not silently fall back.
    data=bytearray(file.read_bytes())
    _,_,_,_,_,m,n,p,*_=struct.unpack_from("<4IQ4I2Q2I",data)
    start=64+m*40+n*12
    for i in range(p):
        _,off,_,mesh,level=struct.unpack_from("<3QII",data,start+88*i)
        meshroot=struct.unpack_from("<I",data,64+40*mesh+24)[0]
        if level==0 and i<meshroot:break
    else:raise AssertionError("no fine mesh")
    bad=root/"fine-damaged.fvg"
    data[off+4]^=1
    bad.write_bytes(data)
    dirty=capture("pt","damaged",geometry=(meta,bad))
    require(np.array_equal(dirty[0][0],coarse["pt"][0][0]),"fine fault visible to coarse geometry")
    results["fault"]=command(viewer,meta,"--geometry",bad,"--geometry-cut","full","--once",
                             "pipeline=Frontier",failure="page checksum")
    save(root/"comparison.json",results)


def main():
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("--scene",type=Path)
    cli.add_argument("--test",choices=["build","upload"],default="build")
    args=cli.parse_args()
    args.root.mkdir(parents=True,exist_ok=True)
    scenes=[terrain(args.root/"fixtures")]
    if args.scene:scenes.append(args.scene)
    if args.test=="upload":
        for f in scenes:upload(args.viewer,args.root,f)
        if len(scenes)>1:
            command(args.viewer,args.root/"terrain/map.fscene","--geometry",args.root/scenes[1].stem/"map.fvg",
                    "--once","pipeline=Frontier",failure="wrong geometry source")
    else:
        save(args.root/"build.json",{p.stem:build(args.viewer,args.root,p) for p in scenes})


if __name__=="__main__":
    main()
