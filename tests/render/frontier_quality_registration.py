"""Verify that every fixed view changes only the camera and that solar calibration reaches both paths."""
import argparse
from pathlib import Path

import numpy as np

from frontier_quality_compare import VIEWS, MODES, capture, digest, load, require
from frontier_fixtures import save


def verify_views(root):
    folder = root/"Q03/scene"
    inputs = load(folder/"inputs.json")
    original = None
    poses = {}
    for view, pose in VIEWS.items():
        scene = folder/(view+".gltf")
        require(digest(scene)==inputs[scene.name],"modified scene")
        doc = load(scene)
        node, = [n for n in doc["nodes"] if n.get("camera")==0]
        xyz = node.pop("translation")
        quat = node.pop("rotation")
        node.pop("name")
        require(abs(np.linalg.norm(quat)-1)<1e-5, "rotation")
        if original is None:
            original = doc
            require(all(digest(folder/p)==v for p,v in inputs.items()), "modified assets")
        else:
            require(doc==original, "non-camera change")
        x,y,z,w = quat
        forward = np.array([-2*(x*z+w*y),-2*(y*z-w*x),2*(x*x+y*y)-1])
        if pose:
            vec = np.subtract(pose[1],pose[0])
            require(np.allclose(xyz,pose[0]) and np.allclose(forward,vec/np.linalg.norm(vec)), "aim")
        poses[view] = dict(eye=xyz,forward=forward.tolist())
        for mode in MODES:
            rgb, viewer = capture(root/"Q01"/view,mode,scene)
            require(viewer==digest(root/"start/MGIPViewer") and rgb.std()>1e-5, "original build")
    require(len(set(tuple(p["eye"]) for p in poses.values()))==len(VIEWS)>=6, "duplicate")
    save(root/"Q03/registration.json",poses)


def verify_sun(root, folder, views):
    audit = load(root/"Q02/audit.json")
    require(not audit["errors"],"glTF import")
    diameter, = [l["angle"] for l in audit["lights"].values() if l["kind"]=="SUN"]
    changes = {}
    for view in views:
        scene = root/"Q03/scene"/(view+".gltf")
        for mode in MODES:
            before,_ = capture(root/"Q01"/view,mode,scene)
            after,_ = capture(folder/view,mode,scene)
            meta = load(folder/view/mode/"image.exr.json")
            require(abs(meta["cycles_sun_radius"]*2-diameter)<1e-8, "solar angular diameter")
            changes[view+"/"+mode] = float(np.mean(abs(after-before)))
    require(all(changes["west/"+m]>0 for m in MODES), "no response to solar radius")
    save(folder/"changes.json",changes)


if __name__=="__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("root",type=Path)
    cli.add_argument("--calibrated",type=Path)
    cli.add_argument("--views",nargs="+",default=list(VIEWS),choices=VIEWS)
    args = cli.parse_args()
    if args.calibrated:
        verify_sun(args.root,args.calibrated,args.views)
    else:
        verify_views(args.root)
