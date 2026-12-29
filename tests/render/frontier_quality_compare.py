"""Compare linear captures. PYTHONPATH must include tools/blender and OpenEXR."""
import argparse
import json
from pathlib import Path

import numpy as np
import OpenEXR
from PIL import Image

from frontier_quality_suite import VIEWS, MODES, digest, require
from frontier_compare import display, read

# Half-open x0,y0,x1,y1. Used only for reporting, never sent to the renderer.
ROI = {
    "west": {"road_shadow": (180,390,610,520), "road_sun": (820,370,930,515),
             "cafe": (72,116,304,226), "arcade": (572,105,661,222),
             "facade": (801,56,908,210), "road_pools": (64,285,572,350)},
    "cafe": {"lit_window": (392,177,561,350), "awning": (160,96,320,139)},
    "lamps": {"bulb": (420,195,508,278), "glass": (370,300,760,494)},
    "interior": {"wall": (45,85,191,210), "bottles": (665,220,742,313)},
    "paving": {"reflection": (303,270,467,346), "road": (610,371,870,504)},
    "arcade": {"facade": (618,62,800,188), "shade": (222,361,310,415)},
}
SPECULAR = {"cafe", "road_pools", "lit_window", "bulb", "glass", "bottles", "reflection"}


def load(path):
    return json.loads(path.read_text())


def camera_pose(doc):
    node, = [n for n in doc["nodes"] if n.get("camera") == 0]
    x,y,z,w = node["rotation"]
    basis = np.array([[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
                      [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
                      [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]])
    expected = np.column_stack((basis, node["translation"]))[[0,2,1]]
    expected[1] *= -1
    return expected


def camera_check(doc, meta):
    expected = camera_pose(doc)
    require(np.allclose(expected, np.array(meta["camera"])[:3], atol=2e-5, rtol=0)
            and abs(doc["cameras"][0]["perspective"]["yfov"]-meta["yfov"]) < 1e-6, "camera mismatch")


def references(folder, scene):
    doc = load(scene)
    light_count = sum("KHR_lights_punctual" in node.get("extensions",{}) for node in doc["nodes"])
    arrays, sources = [], {}
    configs = []
    for seed in (4111,12345):
        path = folder/f"cycles-{seed}.exr"
        m = load(path.with_suffix(".json"))
        require(m.pop("seed")==seed and m.pop("exr_sha256")==digest(path)
                and m["sha256"]==digest(scene) and m["source"]==scene.name, "wrong reference")
        camera_check(doc, m)
        with OpenEXR.File(str(path)) as f:
            require(int(f.header()["cycles.ViewLayer.samples"])==m["samples"]>=1024
                    and f.channels()["RGB" if "RGB" in f.channels() else "RGBA"].pixels.dtype==np.float32,
                    "Cycles sample count or precision")
        require(not m["denoised"] and not m["adaptive"] and m["bounces"]==4
                and m["exposure"]==0 and m["world"]==[0,0,0] and m["lights"]==light_count
                and m["background"]==[0,0,0,1] and m["strength"]==1, "Cycles settings")
        configs.append(m)
        sources[path.name] = digest(path)
        arrays.append(read(path))
    require(configs[0]==configs[1] and arrays[0].shape==arrays[1].shape==(540,960,3)
            and not np.array_equal(*arrays), "invalid seed pair")
    return arrays, sources


def metrics(a, b, view):
    require(a.shape==b.shape and np.isfinite(a).all() and np.isfinite(b).all(), "bad pixels")
    diff = a.astype(float)-b
    error = abs(display(a)-display(b))
    result = dict(linear_mae=float(abs(diff).mean()), linear_rmse=float(np.sqrt((diff**2).mean())),
                  display_mae=float(error.mean()), display_p95=float(np.percentile(error,95)))
    y = np.stack([a,b]) @ np.array([.2126,.7152,.0722])
    regions = {}
    for name, (l,t,r,d) in dict(full=(0,0,960,540), **ROI[view]).items():
        test, ref = y[:,t:d,l:r].mean(axis=(1,2))
        require(ref>0, "empty reference region")
        limit = .05 if name=="full" else (.15 if name in SPECULAR else .10)
        regions[name] = dict(test=float(test), reference=float(ref), bias=float(test/ref-1), limit=limit)
    result["regions"] = regions
    return result


def capture(folder, mode, scene):
    path = folder/mode
    for field, name in dict(request="request.json", metadata="image.exr.json", image="image.exr").items():
        require(load(path/"verified.json")[field]==digest(path/name), "capture changed")
    request = load(path/"request.json")
    require(request["scene"]==digest(scene) and request["inputs"]==digest(scene.parent/"inputs.json")
            and request["command"][-len(MODES[mode]):]==MODES[mode], "capture protocol")
    meta = load(path/"image.exr.json")
    require(meta["color_space"]=="scene-linear sRGB" and meta["channel"]=="Beauty", "wrong colorspace")
    doc = load(scene)
    model = np.eye(4)
    model[:3] = camera_pose(doc)[[0,2,1]]
    model[2] *= -1
    spec = doc["cameras"][0]["perspective"]
    f = 1/np.tan(spec["yfov"]/2)
    n,z = spec["znear"],spec["zfar"]
    projection = [[f/spec["aspectRatio"],0,0,0],[0,f,0,0],
                  [0,0,-(z+n)/(z-n),-2*z*n/(z-n)],[0,0,-1,0]]
    require(np.allclose(np.linalg.inv(model),np.array(meta["view_column_major"]).reshape(4,4).T,
                        rtol=0,atol=2e-5)
            and np.allclose(projection,np.array(meta["projection_column_major"]).reshape(4,4).T,
                            rtol=0,atol=2e-6), "Viewer camera mismatch")
    require(meta["camera"]=="scene" and meta["exposure"]==1 and meta["environment_intensity"]==0
            and meta["cycles_lights"] and (meta["width"],meta["height"])==(960,540), "protocol mismatch")
    if mode=="hybrid":
        require(meta["mode"]=="HybridRT" and meta["tvb2_active"] and meta["rt_frames"]==32
                and meta["max_bounces"]==3 and meta["rays_per_lobe"]==4
                and (meta["render_width"],meta["render_height"])==(960,540)
                and meta["denoised"] and meta["denoiser"]=="MTL4FXTemporalDenoisedScaler", "Hybrid mismatch")
    else:
        require(meta["mode"]=="PathTracing" and meta["converged"] and meta["spp"]==256
                and meta["max_bounces"]==4 and not meta["denoised"], "PT mismatch")
    return read(path/"image.exr"), request["viewer"]


def png(path, rgb):
    Image.fromarray(np.rint(np.clip(rgb,0,1)*255).astype("uint8")).save(path)


def write_page(output, result):
    template = Path(__file__).with_name("frontier_quality_report.html").read_text()
    payload = json.dumps(result, allow_nan=False).replace("<", r"\u003c")
    (output/"index.html").write_text(template.replace("REPORT",payload))


def convergence(noise):
    # Raw pairwise differences are conservative compared with noise of the mean.
    return (noise["display_mae"] < .025 and noise["display_p95"] < .08
            and all(abs(r["bias"]) <= .2*r["limit"] for r in noise["regions"].values()))


def protocol():
    return dict(roi=ROI, specular=sorted(SPECULAR), modes=MODES, seed_pair=[4111,12345],
                display="frontier_compare.display", width=960, height=540, black_world=True,
                limits=dict(west_mae=.025,west_p95=.08,full=.05,diffuse=.10,specular=.15,
                            mean_ratio=.70))


def compare(root, captures, output, views, baseline=None, freeze=False, hybrid_only=None):
    # The historical freeze includes PT. New quality runs only require
    # HybridRT and the two independent Cycles references.
    if hybrid_only is None:
        hybrid_only = not freeze
    require(not (freeze and hybrid_only), 'baseline requires all original modes')
    require(not (baseline and freeze),"cannot freeze candidate")
    require(len(views)==len(set(views)) and views, "invalid view selection")
    output.mkdir(parents=True, exist_ok=False)
    folder = root/"Q03/scene"
    manifest = folder/"inputs.json"
    require(all(digest(folder/k)==v for k,v in load(manifest).items()), "inputs changed")
    report, viewers = {}, set()
    for view in views:
        scene = folder/(view+".gltf")
        (a,b), sources = references(root/"Q04"/view, scene)
        ref = .5*a+.5*b
        out = output/view
        out.mkdir()
        OpenEXR.File({}, {"RGB":ref}).write(str(out/"cycles.exr"))
        require(np.array_equal(read(out/"cycles.exr"),ref), "HDR serialization")
        png(out/"cycles.png", display(ref))
        row = report[view] = dict(noise=metrics(a,b,view), sources=sources)
        row["converged"] = convergence(row["noise"])
        for mode in (("hybrid",) if hybrid_only else MODES):
            m = load(captures/view/mode/"image.exr.json")
            require(abs(m["cycles_sun_radius"]*2-.009180432185530663)<1e-8
                    and m["light_edits"]==0 and not m["preview_sun_active"], "lighting changed")
            test, viewer = capture(captures/view,mode,scene)
            viewers.add(viewer)
            row[mode] = metrics(test,ref,view)
            OpenEXR.File({}, {"RGB":test}).write(str(out/(mode+".exr")))
            png(out/(mode+".png"),display(test))
            png(out/(mode+"-error.png"),4*abs(display(test)-display(ref)))
    require(len(viewers)==1, "mixed builds")
    result = dict(protocol=json.loads(json.dumps(protocol())), views=report, inputs=digest(manifest), viewer=viewers.pop(),
                  complete=set(report)==set(VIEWS),
                  mean_mae=float(np.mean([v["hybrid"]["display_mae"] for v in report.values()])))
    if baseline:
        frozen = load(baseline)
        require(frozen["protocol"]==result["protocol"] and
                baseline.with_suffix(".sha256").read_text().strip()==digest(baseline), "baseline modified")
        result["failures"] = gates(result, frozen)
    (output/"metrics.json").write_text(json.dumps(result,indent=2,allow_nan=False))
    write_page(output, result)
    if freeze:
        require(result["complete"] and result["viewer"]==digest(root/"Q02/MGIPViewer")
                and all(v["converged"] for v in report.values()), "incomplete or noisy baseline")
        (output/"metrics.sha256").write_text(digest(output/"metrics.json")+"\n")
    return result


def gates(result, base):
    require(result["inputs"]==base["inputs"] and set(result["views"])==set(base["views"])==set(VIEWS),
            "six matching cameras required")
    failures = []
    for view, row in result["views"].items():
        require(row["converged"] and base["views"][view]["converged"], "reference noise")
        require(row["sources"]==base["views"][view]["sources"], "references changed")
        m = row["hybrid"]
        if view=="west":
            for key, limit in [("display_mae",.025),("display_p95",.08)]:
                if m[key]>=limit:
                    failures.append(view+"/"+key)
        for name, region in m["regions"].items():
            if abs(region["bias"])>region["limit"]:
                failures.append(view+"/"+name)
    if result["mean_mae"]>.70*base["mean_mae"]:
        failures.append("mean_mae")
    return failures


if __name__=="__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for arg in ("root","captures","output"):
        cli.add_argument(arg,type=Path)
    cli.add_argument("--views", nargs="+", choices=VIEWS, default=list(VIEWS))
    cli.add_argument("--baseline",type=Path)
    cli.add_argument("--freeze",action="store_true")
    cli.add_argument("--hybrid-only",action="store_true",default=None,
                     help="compare only HybridRT (default outside the original freeze)")
    result = compare(**vars(cli.parse_args()))
    print(result["mean_mae"],result.get("failures"))
    if result.get("failures"):
        raise SystemExit(1)
