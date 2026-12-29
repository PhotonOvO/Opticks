"""Matched raster/RT scene versions. Compare raw pixels, identified regions and history."""
import argparse
import os
from pathlib import Path
import re

import numpy as np

from frontier_fixtures import camera, Scene, save
from frontier_geometry import command
from frontier_lab import Lab, require, heatmap, read
from frontier_lod import Directory


def versions(root, label, frames, layout):
    output = []
    for _,m in frames:
        s = m["stream"]
        layout.coverage(s)
        r = s.get("rt",{})
        if r:
            require(s["pages"] == r["pages"] and s["version"] == r["version"] and
                    s["triangles"] == r["triangles"] and r["failures"] == 0, label+" mismatched RT pages")
        if m["mode"] == "HybridRT":
            require(abs(m["ray_bias"]-.001) <= 1.e-9 and m["ray_distance"]==1000, "ray parameters changed")
        output.append((s["version"], r.get("serial"),s["triangles"],s["delta"]))
    if frames[0][1]["mode"] == "HybridRT":
        log = (root/label/"render.log").read_text()
        resets = [(int(i),reason) for i,reason in re.findall(
            r"\[FrontierRT\] frame=(\d+) extent=\S+ reset=1 reason=(\S+)", log)]
        require(resets and all(reason in ("camera-jump","new-view-or-size","camera-cut")
                               for i,reason in resets), label+" unrelated reset "+str(resets[:8]))
    return output


def pair(root, name, a, b, limits, report, regions=()):
    """Every pair comes from the same frame numbers, with independently submitted inputs."""
    metrics = []
    for j,(aa,bb) in enumerate(zip(a,b,strict=True)):
        x, v = aa
        y, w = bb
        if v and w:
            require(v["pages"] == w["pages"], name+" differing settled cuts")
        errors = heatmap(root,name+"-"+str(j),x,y)
        delta = np.abs(x-y).max(-1)
        black = (x.max(-1)<.001)&(y.max(-1)>.1)
        errors.update(different=int((delta>0).sum()), above_point_one=int((delta>.1).sum()),
                      fraction=float((delta>.1).mean()), lost=float(black.mean()),
                      pixels=int(black.size), peak=float(delta.max()),
                      versions=[(s["version"],s.get("rt",{}).get("serial")) if s else None for s in (v,w)])
        if regions:
            errors["regions"] = {}
            for key,rect in regions[j].items():
                crop = rect
                errors["regions"][key] = dict(lost=float(black[crop].mean()),
                    mae=float(np.abs(x[crop]-y[crop]).mean()),
                    changed=int((delta[crop]>.1).sum()), mean=float(x[crop].mean()),
                    reference=float(y[crop].mean()))
        metrics.append(errors)
    report["comparisons"][name] = metrics
    save(root/"alignment.json",report)
    print(name,"MAE",max(e["mae"] for e in metrics),"lost",max(e["lost"] for e in metrics),
          "pixels", [e["above_point_one"] for e in metrics],flush=True)
    for e in metrics:
        require(e["mae"] <= limits[0] and e["lost"] <= .002 and e["fraction"] <= limits[1],
                f"{name} mismatch at {e['versions']}, MAE {e['mae']}, lost {e['lost']}")
        for key,z in e.get("regions",{}).items():
            require(z["lost"] <= .002 and z["mae"] <= .01 and z["reference"] > .0001
                    and z["mean"]>0, name+" missing illumination in "+key)


def build(lab,model):
    data,meta = (lab.root/(model.stem+ext) for ext in (".fvg",".fscene"))
    stats = command(lab.viewer,model,"--build-geometry",data,"--scene-data",meta)
    return (meta,data),Directory(data),stats


def atrium(viewer,root,model):
    lab = Lab(viewer,root,(257,145),model.parent)
    geometry,layout,stats = build(lab,model)
    require(stats["triangles"]==262204 and sum(m.get("alphaMode")=="MASK"
            for m in read(model)["materials"])==2, "expected masked Sponza reference")
    seq,stops = [],[]
    # Camera 0, camera 3, the lion wall and a return to the original flags.
    for x,n in [(9,68),(3,48),(-3,48),(9,48)]:
        seq.extend([dict(camera=camera((x,1.7,0),(x-1,1.7,0)))]*n)
        stops.append(len(seq)-1)
    report = dict(archive=stats,stops=stops,versions={},comparisons={})
    flags = {"red":np.s_[37:112,4:46],"blue":np.s_[36:112,217:255]}
    regions = [flags,{"fabric":np.s_[40:107,17:65]},
               {"lion":np.s_[49:91,110:149],"green":np.s_[44:96,71:88],
                "red":np.s_[55:100,190:215]},flags]

    def run(label,view,mode="HybridRT",vb=1,source=False,**extra):
        cfg = dict(atlas=1,frustum=1,occlusion=1,pt_sky=.3,exposure=1)
        if not source:
            cfg.update(geometry=geometry,geometry_cut="stream",vg_lod_px=2)
        if mode=="HybridRT":
            cfg.update(tvb2=vb,rt_samples=1,rt_frames=1,rt_restir=0,rt_bounces=2,
                       rt_motion=0,rt_denoise=0,rt_view=view)
        elif mode=="PathTracing":
            cfg.update(pt_aov=view,pt_samples=1)
        else:
            cfg.update(tvb2=vb,debug_view=view)
        frames = lab.run(model.stem,label,mode,sequence=seq,**(cfg | extra))
        if not source:
            report["versions"][label] = versions(root,label,frames,layout)
        selected = []
        for i in stops:
            samples = frames[i-7:i+1]
            v = samples[-1][1]["stream"]
            if not source:
                require(stats["rootTriangles"] < v["triangles"] < stats["triangles"] and
                        all(m["stream"]["pages"] == v["pages"] and not m["stream"]["pending"] and
                            not m["stream"]["last_misses"] and m["stream"].get("ready",True)
                            for _,m in samples), label+" unsettled or disabled LOD at "+str(i))
            # Compare all eight terminal frames. Save the mean for the
            # identified regions separately from the per-frame maximum.
            selected.append((np.stack([im for im,_ in samples]),v))
        return selected

    def check(name,a,b,limits,roi=False):
        pairs = [[(x.mean(0),v) for x,v in src] for src in (a,b)]
        pair(root,name,*pairs,limits,report,regions if roi else ())
        per_frame = []
        for (x,v),(y,w) in zip(a,b):
            per_frame.append(dict(max_mae=float(np.abs(x-y).mean((1,2,3)).max()),
                  lost=float(((x.max(-1)<.001)&(y.max(-1)>.1)).mean((1,2)).max()),
                  max_mismatch=int((np.abs(x-y).max(-1)>.1).sum((1,2)).max())))
        report["comparisons"][name+"-frames"] = per_frame
        require(all(r["lost"]<=.002 and r["max_mae"]<=limits[0] for r in per_frame), name+" outlier")
        save(root/"alignment.json",report)

    for view in ("Depth","Albedo","Normal","DirectDiffuse","Noisy","IndirectSpecular","Visibility"):
        vb = run("vb"+view,view)
        hw = run("hw"+view,view,vb=0)
        check("hardware-"+view,vb,hw, (.003 if view=="Normal" else .01,.002))
        if view in ("Depth","Albedo","Normal"):
            pt = run("pt"+view,view,"PathTracing")
            check("reference-"+view,vb,pt,(.003 if view=="Normal" else .002,
                                              .0005 if view=="Depth" else .02))
        if view!="Depth":
            full = run("source"+view,view,source=True)
            check("lod-"+view,vb,full,(.003 if view in ("Normal","Albedo") else .01,.02),view=="Noisy")
    a,b = [run("raster"+str(i),"Shaded","DiagnosticRaster",i) for i in (1,0)]
    check("shadow-atlas",a,b,(.03,.05))
    for motion in (0,1):
        name = f"cache{motion}"
        run(name,"Noisy",rt_cache=1,rt_motion=motion,rt_restir=1)
        log = (root/name/"render.log").read_text()
        modes = re.findall(r"\[FrontierCacheUpdate\] frame=\d+ mode=(\w+) changed=1", log)
        require(len(modes)>4 and modes[0]=="reset" and set(modes[1:])=={"local"},
                name+" unexpected whole-world reset "+str(modes))
        report[name] = modes
    save(root/"alignment.json",report)


def thin_objects(viewer,root):
    """Both primary surfaces are two triangles with zero thickness. The
    curved object beside them is refined while their contributions are read."""
    from frontier_materials import panel
    from frontier_media import glass
    root.mkdir(exist_ok=True,parents=True)
    f = Scene(root,"panes")
    for i in [panel(f,f.material((.9,)*3,.045,1,doubleSided=True),-1.2,0),
              panel(f,glass(f,thick=0),1.2,0)]:
        f.doc["nodes"][i]["scale"]=[2.35,3.5,1]
    f.add(f.material((0,0,0),emit=(1,.02,.02)),(-3,0,7),(4,8,.02))
    f.add(f.material((0,0,0),emit=(.01,.05,1)),(1.3,0,-1),(3.8,5,.02))
    f.add(f.material((.4,.6,.2)),(-3.05,0,0),(.55,)*3,kind="sphere")
    f.finish("Only reflection sees the red light. The blue one is behind a thin sheet.")
    model = root/"panes.gltf"
    lab = Lab(viewer,root,(193,109),root)
    geometry,layout,stats = build(lab,model)
    seq = [dict(camera=camera((0,0,z))) for z in (6,7.5,6) for _ in range(32)]
    stops = (31,63,95)
    report = dict(archive=stats,versions={},comparisons={})
    for mode in ("PathTracing","HybridRT"):
        def draw(label,stream):
            path = mode=="PathTracing"
            cfg = dict(pt_sky=0)
            if path:
                cfg.update(pt_samples=8,pt_block=8,pt_seed=93,pt_bounces=4)
            else:
                cfg.update(rt_view="Noisy",rt_frames=1,rt_seed=93,rt_samples=8,
                           rt_bounces=4,rt_denoise=0,rt_restir=0)
            if stream:
                cfg.update(geometry=geometry,geometry_cut="stream",vg_lod_px=1.0)
            frames = lab.run("panes",label,mode,sequence=seq,**cfg)
            if stream:
                report["versions"][label] = versions(root,label,frames,layout)
                require(frames[-1][1]["stream"]["changes"]>0,"no LOD on adjacent surface")
            values=[]
            for i in stops:
                x = np.mean([im for im,_ in frames[i-7:i+1]],axis=0)
                v = frames[i][1]["stream"]
                red=x[43:66,66:78].mean((0,1))
                blue=x[43:66,116:128].mean((0,1))
                require(red[0]>.72 and red[0]>8*red[2] and blue[2]>.83 and blue[2]>8*blue[0],
                        f"{label} reflected {red} transmitted {blue}")
                values.append((x,v))
                report.setdefault(label+"-patches",[]).append([red.tolist(),blue.tolist()])
            return values
        actual = draw(mode,True)
        reference = draw(mode+"-source",False)
        pair(root,mode+"-thin",actual,reference,(.01,.02),report)
    save(root/"alignment.json",report)


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer",type=Path)
    parser.add_argument("root",type=Path)
    parser.add_argument("--masked",type=Path,default=Path("out/ddgi-check/frontier-masked.gltf"))
    args = parser.parse_args()
    os.environ["MGIP_FRONTIER_STREAM_TRACE"]="1"
    thin_objects(args.viewer,args.root/"panes")
    atrium(args.viewer,args.root/"atrium",args.masked)
