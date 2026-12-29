"""Exercise fixture generation, continuous motion, diagnostic exports and stream identity."""
import argparse
from pathlib import Path
import tempfile

import numpy as np

from frontier_lab import Lab, save, require, read, heatmap, compare_views, generate, digest


def check_fixtures(lab):
    with tempfile.TemporaryDirectory() as tmp:
        generate(Path(tmp))
        for path in Path(tmp).iterdir():
            require(digest(path)==digest(lab.scenes / path.name), path.name+" nondeterministic")
    report = {}
    for case in read(lab.scenes/"cases.json"):
        name = case["name"]
        poses = read(lab.scenes / (name+".json"))
        require(poses[0]==poses[-1] and poses[0]!=poses[4], name+" poses")
        opts = dict(pt_sky=0 if name in ("furnace","glass","window") else .3,preview_sun=0)
        ref, info = lab.run(name,name+"/pt","PathTracing",pt_samples=64,pt_bounces=4,**opts)
        require(info["converged"] and info["spp"]==64 and ref.max()>0, name+" reference")
        frames = lab.run(name,name+"/track",sequence=poses,rt_view="Albedo",**opts)
        initial = frames[0][0]
        end = frames[-1][0]
        change = float(np.abs(initial-frames[4][0]).mean())
        require(change>.0001 and np.array_equal(initial,end),name+" lost pose or incorrect return")
        center = ref[ref.shape[0]//2,ref.shape[1]//2]
        row = dict(change=change,mean=float(ref.mean()),center=center.tolist(),peak=float(ref.max()),
                   frames=len(frames),uploads=frames[-1][1]["scene_uploads"],backend=info["backend"])
        print(name, row, flush=True)
        if name=="wall":
            require(not (initial[:,:,1]>initial[:,:,0]+.1).any(), "hidden green panel leaked")
            static = [dict(camera=poses[0]["camera"],translations=q["translations"]) for q in poses[:5]]
            moving = lab.run(name,"occluder",sequence=static,rt_view="Albedo")
            require(np.abs(initial-moving[-1][0]).mean()>.002,"object motion ignored")
        if name=="glass":
            require(center[2]>center[1]>center[0]>0, "transmission lost emitter")
        if name=="furnace":
            # Beauty also includes specular reflection from the dielectric enclosure.
            # Measure its emission separately and test the exact Lambertian identity.
            emission,_ = lab.run(name,"furnace/emission","PathTracing",pt_samples=1,pt_aov="Emission")
            require(np.allclose(emission[0,0],1,atol=.005), "furnace wall is not unit radiance")
            lab.env["MGIP_RTGI_FURNACE"]="1"
            try:
                unit,_ = lab.run(name,"furnace/unit","PathTracing",pt_samples=1,pt_bounces=1)
            finally:
                del lab.env["MGIP_RTGI_FURNACE"]
            row["unit_error"] = float(np.max(np.abs(unit-1)))
            require(row["unit_error"] <= .005,"white furnace failed")
        if name=="instances":
            require(info["primitives"]==288, "instances missing")
        report[name] = row
    save(lab.root/"fixtures.json", report)


def check_outputs(lab):
    sequence = read(lab.scenes / "wall.json")[:5]
    rows = {}
    base = None
    for view in ("Noisy","DirectDiffuse","DirectSpecular","IndirectDiffuse","IndirectSpecular",
                 "Normal","Depth","Motion","Beauty"):
        frames = lab.run("wall",view,sequence=sequence,rt_seed=41,rt_view=view,pt_sky=.3)
        if base is None:
            base = frames
        for a,b in zip(base, frames):
            compare_views(a[1],b[1],("rt_seed","tvb2_active","rt_frames"))
        rows[view] = [dict(revision=f["revision"],mean=float(img.mean()),peak=float(np.abs(img).max()),
                           render_ms=f["frame_ms"]) for img,f in frames]
        require(max(r["peak"] for r in rows[view]) > 0,view+" empty")
    repeat = lab.run("wall","repeat",sequence=sequence,rt_seed=41,rt_view="Noisy",pt_sky=.3)
    other = lab.run("wall","other",sequence=sequence,rt_seed=42,rt_view="Noisy",pt_sky=.3)
    for i, ((a,info), (b,_), (c,_)) in enumerate(zip(base,repeat,other)):
        require(np.array_equal(a,b), f"unstable stream frame {i}")
        require(not np.array_equal(a,c), "seed ignored")
        rows["Noisy"][i]["delta"] = heatmap(lab.root,f"seed-delta-{i}",a,c)
    for key, expected in [("camera",base[1][1]), ("tvb2_active",dict(base[0][1],tvb2_active=False))]:
        try:
            compare_views(base[0][1],expected,("tvb2_active",))
        except ValueError as ex:
            rows[key+"-rejection"] = str(ex)
        else:
            raise ValueError(key+" accepted despite mismatch")
    save(lab.root/"channels.json", rows)
    print("Validated channels, seed repeatability, camera and visibility rejection", flush=True)


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer",type=Path)
    parser.add_argument("output",type=Path)
    parser.add_argument("--test",choices=("fixtures","channels","all"),default="all")
    args=parser.parse_args()
    lab=Lab(args.viewer,args.output)
    if args.test!="channels":
        check_fixtures(lab)
    if args.test!="fixtures":
        check_outputs(lab)
