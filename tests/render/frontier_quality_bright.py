"""Check direct and secondary radiance of the same bright source."""
from pathlib import Path
import argparse
import numpy as np

from frontier_fixtures import Scene, save, camera
from frontier_lab import Lab, require
from frontier_quality_suite import read, digest


def fixtures(root):
    root.mkdir(parents=True, exist_ok=False)
    for name, color, strength in (("neutral",(1,1,1),60),("tint",(1,.4,.1),60),("low",(1,1,1),2)):
        scene = Scene(root,name)
        scene.doc["cameras"][0]["perspective"]["aspectRatio"] = 16/9
        scene.doc["extensionsUsed"] = ["KHR_materials_transmission","KHR_materials_emissive_strength"]
        glass = scene.material((1.,)*3,0.,doubleSided=True,extensions={
            "KHR_materials_transmission":dict(transmissionFactor=1.)})
        scene.add(glass,(-2,0,2),(4,6,.5))
        emitter = scene.material((0.,)*3,emit=color,extensions={
            "KHR_materials_emissive_strength":dict(emissiveStrength=strength)})
        scene.add(emitter,(0,0,0),(16,10,.01))
        scene.finish("Left half through two smooth dielectric interfaces, right half unobstructed")


def measure(root,viewer,output):
    import json
    report = {}
    lab = Lab(viewer,output,(160,90),scenes=root)
    failures = []
    for name in ("neutral","tint","low"):
        refs = []
        for seed in (4111,12345):
            path = root/name/f"cycles-{seed}.exr"
            m = json.loads(path.with_suffix(".json").read_text())
            require(m["seed"]==seed and m["sha256"]==digest(root/(name+".gltf"))
                    and m["exr_sha256"]==digest(path) and m["samples"]>=1024
                    and not m["denoised"],"reference mismatch")
            refs.append(read(path))
        for vb in (0,1):
            key = f"{name}-{vb}"
            frames = lab.run(name,key,rt_view="Noisy",tvb2=vb,rt_frames=1,rt_samples=4,
                             rt_motion=0,rt_bounces=3,cycles_lights=1,
                             sequence=[dict(camera=camera((0,0,6)))]*32)
            require(len(frames)==32 and all(not m["denoised"] and m["tvb2_active"]==bool(vb)
                    for _,m in frames),"wrong capture")
            for label,x in (("through",55),("direct",105)):
                signals = [a[36:54,x-8:x+8].mean(axis=(0,1),dtype=float)
                           for a in (*refs,np.mean([im for im,_ in frames],axis=0))]
                target = np.mean(signals[:2],axis=0)
                require(np.all(target>0) and np.all(abs(signals[0]-signals[1])<.02*target),"noise")
                report[key+label] = [v.tolist() for v in signals]
                if np.any(abs(signals[2]/target-1)>.1):
                    failures.append(key+label)
            save(output/"bright.json",report)
    require(not failures,str(failures))


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root",type=Path)
    parser.add_argument("--test",type=Path,nargs=2,metavar=("VIEWER","OUTPUT"))
    args = parser.parse_args()
    if args.test:
        measure(args.root,*args.test)
    else:
        fixtures(args.root)
