"""Full-resolution virtual surface regression across wraps, page seams, odd mips and MASK."""
import argparse
import math
from pathlib import Path

import numpy as np
from PIL import Image

from frontier_fixtures import Scene, box, camera
from frontier_lab import Lab, heatmap, read, require, save
from frontier_materials import texture


def fixture(root,name="surface",mask=False,w=385,h=193,repeat=1.5):
    root.mkdir(exist_ok=True,parents=True)
    f=Scene(root,name)
    y,x=np.mgrid[:h,:w]
    r=115+92*np.cos((x+2*y)*.15)
    g=125+93*np.sin((y-3*x)*.06)
    b=np.where(((x//23+2*(y//17))%3)==2,231,32)
    alpha=np.where((x+13*np.sin(y/9))%45<23,255,0) if mask else np.full_like(x,255)
    base=texture(f,"color",np.stack([r,g,b,alpha],axis=-1))
    metal=texture(f,"metal",np.stack([np.full_like(x,79),g,r],axis=-1))
    normal=texture(f,"normal",np.stack([128+48*np.sin(x*.15),128+40*np.cos(y*.2),np.full_like(x,250)],axis=-1))
    ao=texture(f,"ao",np.stack([90+g*.6,b,r],axis=-1))
    emissive=texture(f,"emit",np.stack([g,b,r],axis=-1))
    mat=f.material((1,1,1),rough=1,metal=1,emit=(1,1,1),normalTexture=normal,
                   occlusionTexture=ao,emissiveTexture=emissive,
                   alphaMode="MASK" if mask else "OPAQUE",alphaCutoff=.5)
    f.doc["materials"][mat]["pbrMetallicRoughness"].update(
        baseColorTexture=base,metallicRoughnessTexture=metal)
    vertices=np.array(box()[0][-4:],dtype="<f4")
    vertices[:,2]=0
    vertices[:,6:]=vertices[:,6:]*repeat-.24
    attrs=dict(POSITION=f.accessor(vertices[:,:3]),NORMAL=f.accessor(vertices[:,3:6]),
               TEXCOORD_0=f.accessor(vertices[:,6:]),TANGENT=f.accessor(
                   np.tile(np.array([1,0,0,-1],dtype="<f4"),(4,1))))
    f.geometry["page"]=dict(attributes=attrs,indices=f.accessor(np.array([0,1,2,0,2,3],dtype="<u4")))
    f.add(mat,size=(4*w/h,4,1),kind="page",name="surface")
    if mask:
        f.add(f.material((.05,.94,.2)),(0,0,-.65),(12,8,.1))
        key="KHR_lights_punctual"
        f.doc.update(extensionsUsed=[key],extensions={key:dict(lights=[
            dict(type="directional",intensity=2,color=[1,.93,.86])])})
        f.node(name="sun",rotation=[0,math.sin(.28),0,math.cos(.28)],extensions={key:dict(light=0)})
    f.finish("Negative and repeating UV, five independent maps in two color spaces.")
    return root/(name+".gltf")


def trajectory(height,h=193):
    f=.5*height/math.tan(math.pi/8)
    return [dict(camera=camera([0,0,rho*f*4/(h*1.5)])) for rho in (.78,1.0,1.5,2.8,6.,12.,24.)]


def mip_chain(image,srgb):
    a=np.asarray(image).astype(float)/255
    def decode(x):
        return np.where(x<.04045,x/12.92,((x+.055)/1.055)**2.4)
    def encode(x):
        return np.where(x<.0031308,x*12.92,1.055*x**(1/2.4)-.055)
    if srgb:a[...,:3]=decode(a[...,:3])
    yield a
    while max(a.shape[:2])>1:
        h,w=a.shape[:2]
        ny,nx=max(1,h//2),max(1,w//2)
        # Independent box integration including the odd edge.
        cy=np.arange(ny+1)*h//ny
        cx=np.arange(nx+1)*w//nx
        b=np.add.reduceat(np.add.reduceat(a,cy[:-1],axis=0),cx[:-1],axis=1)
        b/=np.outer(np.diff(cy),np.diff(cx))[...,None]
        if srgb:b[...,:3]=encode(np.round(b[...,:3]*4096)/4096)
        a=np.floor(255*b+.5)/255
        if srgb:a[...,:3]=decode(a[...,:3])
        yield a


def sample(level,uv):
    h,w=level.shape[:2]
    p=uv*np.array([w,h])-.5
    ij=np.floor(p).astype(int)
    t=p-ij
    x,y=ij[...,0],ij[...,1]
    a=level[y%h,x%w]*(1-t[...,0:1])+level[y%h,(x+1)%w]*t[...,0:1]
    b=level[(y+1)%h,x%w]*(1-t[...,0:1])+level[(y+1)%h,(x+1)%w]*t[...,0:1]
    return a*(1-t[...,1:2])+b*t[...,1:2]


def independent(path,seq,output,channel,coarse=False):
    token,srgb={"Albedo":("color",True),"Metallic":("metal",False),"Emission":("emit",True)}[channel]
    levels=list(mip_chain(Image.open(path.with_name("surface_"+token+".png")),srgb))
    result=[]
    for p,(actual,_) in zip(seq,output,strict=True):
        h,w=actual.shape[:2]
        d=p["camera"][14]
        y,x=np.mgrid[:h,:w]+.5
        rho=d*(193*1.5)/4*math.tan(math.pi/8)*2/h
        xy=np.stack([(x-w*.5)/385,(y-h*.5)/193],axis=-1)*rho/1.5
        uv=(xy+.5)*1.5-.24
        lod=max(4. if coarse else 0.,math.log2(rho))
        i=int(lod)
        value=sample(levels[i],uv)*(1-lod+i)+sample(levels[i+1],uv)*(lod-i)
        expected=value[...,:3] if channel!="Metallic" else value[...,2:3]
        valid=(np.abs(xy)<.5-1e-5).all(-1)
        err=np.abs(expected-actual).mean(-1)
        rem=np.mod(np.mod(uv,1.)*np.array(levels[i].shape[1::-1]),64.)
        seam=valid&((rem<1.25)|(rem>62.75)).any(-1)
        result.append(dict(rho=rho,count=int(valid.sum()),mae=float(err[valid].mean()),
                           peak=float(err[valid].max()),seams=int(seam.sum()),
                           seam_mae=float(err[seam].mean()) if seam.any() else 0.))
    return result

def run(viewer,root,short):
    model=fixture(root/"assets")
    fixture(model.parent,"mask",True)
    lab=Lab(viewer,root,(321,181),model.parent)
    seq=trajectory(lab.size[1])
    report={"cpu":{},"pairs":{}}
    failures=[]
    def check(ok,message):
        if not ok:failures.append(message)
    def pair(path,scene,channel):
        mode={"pt":"PathTracing","hybrid":"HybridRT"}.get(path,"DiagnosticRaster")
        cfg=dict(pt_sky=0)
        if path=="pt":cfg.update(pt_aov=channel,pt_samples=1)
        elif path=="hybrid":cfg.update(rt_view=channel,rt_denoise=0,rt_samples=1,rt_frames=1,vb_materials=1)
        else:cfg.update(tvb2=int(path=="vb"),atlas=1,debug_view=channel)
        key="-".join((path,scene,channel))
        full,plain=[lab.run(scene,key+suffix,mode,sequence=seq,vt_stream=v,**cfg)
                    for suffix,v in (("-vt",1),("-source",0))]
        diffs=[]
        for i,((a,m),(b,n)) in enumerate(zip(full,plain,strict=True)):
            vt=m["vt"]
            require(vt["images"]==5 and vt["resident"]==vt["pages"]==210 and
                    vt["pinned"]==25 and vt["logical"]==1977580 and
                    [p["tails"] for p in vt["atlases"]]==[3,2] and not n["vt"],"atlas residency")
            if i==0:
                require(a.std()>.02 and b.std()>.02,key+" constant")
                report["vt"]=vt
            delta=heatmap(root,key+"-"+str(i),a,b)
            if channel=="Depth":
                d=seq[i]["camera"][14]
                def visible(z):return (z[...,0]>0)&(np.abs(z[...,0]-d)<.1)
                delta["coverage"]=float(visible(a).mean())
                delta["mismatch"]=float(np.mean(visible(a)!=visible(b)))
                if i==0:require(.3<delta["coverage"]<.7,"missing alpha test")
                check(delta["mismatch"]<=.002,key+" coverage "+str(i))
            else:
                limit={"Normal":.003,"Shaded":.03}.get(channel,.01)
                check(delta["mae"]<limit,key+" difference "+str(i))
            diffs.append(delta)
        report["pairs"][key]=diffs
        if path=="pt" and scene=="surface" and channel in ("Albedo","Emission","Metallic"):
            cpu=independent(model,seq,full,channel)
            report["cpu"][channel]=cpu
            require(sum(q["seams"] for q in cpu)>1000,"too few seam samples")
            for q in cpu:
                check(max(q["mae"],q["seam_mae"])<.001 and q["peak"]<.005,key+" CPU "+str(q["rho"]))
        print(key,"MAE",max(d["mae"] for d in diffs),"alpha",max(d.get("mismatch",0) for d in diffs),flush=True)
        report["failures"]=failures
        save(root/"virtual.json",report)
    # Five pinned slots and their tables fit. No additional fine tile
    # does. Check that a missing child is resolved by the same UV at
    # the first resident level, even across an odd-size repeat boundary.
    fallback=lab.run("surface","tails","PathTracing",sequence=seq,pt_samples=1,pt_aov="Albedo",
                     vt_stream=1,vt_mb=.09,pt_sky=0)
    for _,info in fallback:
        vt=info["vt"]
        require(vt["resident"]==vt["pinned"]==25 and vt["allocated"]<=vt["budget"],"tail occupancy")
    report["tail"]=independent(model,seq,fallback,"Albedo",True)
    require(all(q["mae"]<.001 and q["peak"]<.005 for q in report["tail"]),"wrong mip fallback")
    print("tail",max(q["mae"] for q in report["tail"]),flush=True)
    for path in ("pt","vb","hw","hybrid"):
        if short and path in ("hw","hybrid"):continue
        for ch in ("Albedo","Normal","Metallic","Roughness"):
            pair(path,"surface",ch)
        if path in ("pt","hybrid"):
            pair(path,"surface","Emission")
            pair(path,"mask","Depth")
        else:
            pair(path,"surface","Occlusion")
            pair(path,"mask","Shaded")
        pair(path,"mask","Albedo")
    require(not failures,str(failures))


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("--short",action="store_true")
    args=cli.parse_args()
    run(args.viewer,args.root,args.short)
