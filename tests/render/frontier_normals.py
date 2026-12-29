"""Regress normal orientation, specular filtering and anisotropic cutout coverage."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, box, save
from frontier_lab import Lab, compare_views, heatmap, require
from frontier_materials import capture, sample, texture


def unit(x):
    return x / np.linalg.norm(x)


def panels(root, scene, inverted):
    # Test the sign before tangent-space perturbation. A mapped normal must
    # still tilt along the original tangent on the mirrored back side.
    model = Scene(root, scene)
    scale = .65
    tilt = dict(**texture(model, "tilt", [196, 148, 232, 255]), scale=scale)
    mapped = model.material(normalTexture=tilt, doubleSided=True)
    plain = model.material(doubleSided=True)
    targets = []
    for back, y in ((False, .95), (True, -.95)):
        sign = -1 if back else 1
        pos = np.array(box()[0][-4:], dtype="<f4")
        pos[:,2] = 0
        pos[:,3:6] = np.array([0, .6, .8]) * sign * (-1 if inverted else 1)
        tangent = np.tile(np.array([1, 0, 0, -sign], dtype="<f4"), (4,1))
        attrs = dict(POSITION=model.accessor(pos[:, :3]), NORMAL=model.accessor(pos[:, 3:6]),
                     TEXCOORD_0=model.accessor(pos[:, 6:]), TANGENT=model.accessor(tangent))
        idx = np.array([0, 1, 2, 0, 2, 3], dtype="<u4")
        key = "back" if back else "front"
        model.geometry[key] = dict(attributes=attrs, indices=model.accessor(idx[::-1] if back else idx))
        for i, x in enumerate((-2.4, -.8, .8, 2.4)):
            mirror = -1 if i%2 else 1
            model.add(plain if i<2 else mapped, (x,y,0), (1.4*mirror,1.4,.7), key)
            n = unit(np.array([0,.6/1.4,.8/.7]))*sign
            if i>=2:
                xy = (np.array([196.,148.])/255*2-1)*scale
                t = np.array([mirror,0,0])
                n = n*np.sqrt(1-xy@xy) + t*xy[0] - sign*mirror*np.cross(n,t)*xy[1]
            targets.append((x,y,(1+n*sign)*.5))
    model.finish("Both rows face the viewer. Columns alternate ordinary and mirrored frames.")
    return targets


def edge_fixture(lab, name, patterned):
    model=Scene(lab.scenes,name)
    props={}
    if patterned:
        # One material with actual normal gradients inside a primitive.
        rows,cols=np.indices((16,16))
        img=np.empty((16,16,4),np.uint8)
        img[:]=[128,128,255,255]
        img[:,:,0]=np.where((rows+cols)%2,191,65)
        props["normalTexture"]=texture(model,"checker-normal",img)
    mat=model.material(rough=.2,doubleSided=True,**props)
    # A single indexed draw spans two flat triangles. Their normals
    # differ but the filtered roughness of the plain surface is constant.
    v=np.array(box()[0][-4:],dtype="<f4")[[0,1,2,0,2,3]]
    v[:,2]=0
    v[:3,3:6]=[.6,0,.8]
    v[3:,3:6]=[-.6,0,.8]
    tangent=np.tile(np.array([0,1,0,1],dtype="<f4"),(6,1))
    attrs=dict(POSITION=model.accessor(v[:,:3]),NORMAL=model.accessor(v[:,3:6]),
               TEXCOORD_0=model.accessor(v[:,6:]),TANGENT=model.accessor(tangent))
    model.geometry["edge"]=dict(attributes=attrs,indices=model.accessor(np.arange(6,dtype="<u4")))
    model.add(mat,(0,0,0),(10,6,1),"edge")
    model.finish("Flat roughness across the diagonal, specular filtering only for actual detail.")


def roughness(lab):
    report={}
    failures=[]
    for patterned in (False,True):
        name="patterned" if patterned else "uniform"
        edge_fixture(lab,name,patterned)
        views=capture(lab,name,["Roughness"])
        control=views["hw"]["Roughness"]
        for path,data in views.items():
            image=data["Roughness"]
            match=control if patterned and path!="pt" else .2
            error=np.abs(image-match)
            tag=name+"-"+path
            if path!="pt":
                heatmap(lab.root,tag+"-hardware",control,image)
            report[tag]=dict(maximum=float(image.max()),minimum=float(image.min()),
                             error=float(error.max()),above_limit=int((error[:,:,0]>.005).sum()))
            if error.max()>.005:
                failures.append(tag)
            if patterned and path!="pt" and image.max()<=.3:
                failures.append(tag+" missing specular filtering")
        if not patterned:
            reference=None
            for grouped in (False,True):
                tag=name+"-diagnostic-"+str(int(grouped))
                img,_=lab.run(name,tag,mode="DiagnosticRaster",debug_view="Roughness",tvb2=1,
                                 vb_materials=int(grouped),taa=0,bloom=0)
                delta=int(np.any(img!=img[10,10],axis=-1).sum())
                report[tag]=dict(nonuniform=delta,first=img[10,10].tolist())
                if reference is None:
                    reference=img
                if delta or not img[10,10].any() or not np.array_equal(reference,img):
                    failures.append(tag)
        save(lab.root/"roughness.json",dict(results=report,failures=failures))
    require(not failures,str(failures))
    print(len(report),"roughness and helper lane checks passed")


def stripes(root, vertical):
    # The alpha varies along the narrow footprint. Averaging the long
    # footprint in both directions instead erases all the opaque stripes.
    name = "upright" if vertical else "horizontal"
    f = Scene(root, name)
    sheet = np.full((128,1024,4), 255, np.uint8)
    sheet[np.arange(128)%8 >= 4, :, 3] = 0
    if vertical:
        sheet = sheet.transpose(1,0,2)
    mat = f.material((.9,.2,.1), alphaMode="MASK", alphaCutoff=.625, doubleSided=True)
    f.doc["materials"][mat]["pbrMetallicRoughness"]["baseColorTexture"] = texture(f,"mask",sheet)
    quad = np.array(box()[0][-4:],dtype="<f4")
    quad[:,2] = 0
    attrs = dict(POSITION=f.accessor(quad[:,:3]), NORMAL=f.accessor(quad[:,3:6]),
                 TEXCOORD_0=f.accessor(quad[:,6:]))
    f.geometry["card"] = dict(attributes=attrs, indices=f.accessor(np.array([0,1,2,0,2,3],dtype="<u4")))
    f.add(mat,size=(3,4,1) if vertical else (4,3,1),kind="card")
    f.add(f.material((.05,.94,.2)),(0,0,-1),(20,20,.2))
    f.finish("Sixteen opaque stripes alternate with holes in front of a solid receiver.")
    return name


def check_stripes(lab):
    w,h = lab.size
    y,x = np.mgrid[0:h,0:w]
    pixel = 12*np.tan(np.pi/8)/h
    u = (x+.5-w*.5)*pixel
    v = (y+.5-h*.5)*pixel
    failures = []
    result = {}
    for vertical in (False,True):
        name = stripes(lab.scenes,vertical)
        images = capture(lab,name,["Depth"])
        axis,cross = (u,v) if vertical else (v,u)
        phase = ((axis/3+.5)*128)%8
        interior = (abs(axis)<1.48)&(abs(cross)<1.95)
        opaque = interior & (abs(phase-2)<.65)
        empty = interior & (abs(phase-6)<.65)
        require(min(opaque.sum(),empty.sum())>1000,"insufficient cutout samples")
        masks = {}
        for path,views in images.items():
            depth = views["Depth"][:,:,0]
            masks[path] = (depth>0)&(depth<6.5)
        # DiagnosticRaster exposes base color through its display output.
        # Use color identity, independent of the PT and HybridRT depth tests.
        for vb, grouped in ((0,0), (1,0), (1,1)):
            tag = f"raster-{vb}-{grouped}"
            image,_ = lab.run(name,name+"-"+tag,mode="DiagnosticRaster",debug_view="Albedo",
                              tvb2=vb,vb_materials=grouped,taa=0,bloom=0)
            masks[tag] = image[:,:,0] > image[:,:,1]
        for path,coverage in masks.items():
            key = name+"-"+path
            prior = coverage!=masks["hw"]
            stats = dict(foreground=int(coverage.sum()), solid=int(opaque.sum()), holes=int(empty.sum()),
                         missing=int((~coverage&opaque).sum()), leaks=int((coverage&empty).sum()),
                         different=int(prior.sum()))
            result[key] = stats
            if stats["missing"] or stats["leaks"] or stats["different"]:
                failures.append(key)
        save(lab.root/"cutouts.json",dict(results=result,failures=failures))
    require(not failures, "incorrect anisotropic alpha coverage "+str(failures))
    print(len(result),"anisotropic cutout checks passed")


def test(lab):
    control = None
    report = {}
    failures = []
    for inverted in (False,True):
        scene = "reversed" if inverted else "aligned"
        targets = panels(lab.scenes,scene,inverted)
        images = capture(lab,scene,["Normal"])
        meta = None
        for vb in (0,1):
            name = scene+"-raster-"+str(vb)
            img,info = lab.run(scene,name,mode="DiagnosticRaster",tvb2=vb,
                               debug_view="Normal",taa=0,bloom=0)
            if meta is not None:
                compare_views(info,meta)
            meta = info
            require(np.ptp(img)>.1 and np.max(np.abs(sample(img,-2.4,.95)-sample(img,.8,.95)))>.01,
                    name+" missing normal map")
            images["raster"+str(vb)] = {"Normal":img}
        if control is None:
            control=images
        for path,channels in images.items():
            tag=scene+"-"+path
            frame=channels["Normal"]
            err=heatmap(lab.root,tag+"-control",control[path]["Normal"],frame)
            if not path.startswith("raster"):
                err["max_patch_error"]=max(float(np.max(np.abs(sample(frame,x,y)-v))) for x,y,v in targets)
                if err["max_patch_error"]>.012:
                    failures.append(tag+" tangent frame")
            if not np.array_equal(frame,control[path]["Normal"]):
                failures.append(tag+" orientation")
            report[tag]=err
        save(lab.root/"orientation.json",dict(results=report,failures=failures))
    require(not failures,str(failures))
    print(len(report),"normal orientation comparisons agree")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    args=parser.parse_args()
    test(Lab(args.viewer,args.root,(257,145)))
    roughness(Lab(args.viewer,args.root/"edges",(159,91)))
    check_stripes(Lab(args.viewer,args.root/"coverage",(257,161)))
