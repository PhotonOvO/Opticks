"""Verify HybridRT skinned and deforming silhouettes against baked absolute poses."""
from argparse import ArgumentParser
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_geometry import command
from frontier_lab import Lab, compare_views, require
from frontier_quality_suite import digest
from frontier_ray_motion import rig, trajectory, check_scene


def run(viewer, output):
    scenes = output/"scenes"
    scenes.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,output,(241,137),scenes)
    lab.env["MGIP_FRONTIER_STREAM_TRACE"]="1"
    model = rig(scenes,"arm")
    archive, pages = output/"arm.fscene", output/"arm.fvg"
    command(lab.viewer,model,"--build-geometry",pages,"--scene-data",archive)
    sequence = trajectory()
    poses = (9,10,13,15,17,18)
    for frame in poses:
        rig(scenes,f"pose{frame}",min(1,(frame-9)/8))
    report = dict(viewer=digest(viewer),frames=len(sequence),runs={},failures=[])
    for vb in (0,1):
        for channel in ("Normal","Albedo","Depth","Beauty"):
            name = f"{channel}-{vb}"
            options = dict(tvb2=vb,rt_frames=1,rt_view=channel,rt_samples=4,rt_bounces=3,
                           rt_motion=1,cycles_lights=1,frustum=1,occlusion=1,atlas=1)
            shots = lab.run("arm",name,sequence=sequence,geometry=(archive,pages),
                            geometry_cut="stream",vg_lod_px=6,**options)
            require(len(shots)==len(sequence) and all(m["tvb2_active"]==bool(vb) and
                    m["channel"]==channel and m["mode"]=="HybridRT" and m["rt_motion"] and
                    np.isfinite(im).all() for im,m in shots),"wrong geometry sequence")
            row = report["runs"][name] = dict(stream=check_scene(shots,True),poses=[])
            save(output/"rig.json",report)
            if channel=="Beauty":
                require(all(m["denoised"] and m["denoiser"]=="MTL4FXTemporalDenoisedScaler"
                            and im.min()>=0 for im,m in shots),"invalid reconstruction")
                continue
            for i in poses:
                (ref,meta), = lab.run(f"pose{i}",f"{name}-pose{i}",
                                      sequence=[dict(camera=sequence[i]["camera"])],**options)
                image,live = shots[i]
                compare_views(live,meta)
                err = abs(image-ref)
                mae = float(err.mean())
                outliers = float((err.max(axis=2)>.1).mean())
                row["poses"].append(dict(frame=i,mae=mae,outliers=outliers))
                if image.std()<=.01 or mae>.002 or outliers>.0005:
                    report["failures"].append([name,i])
            if not np.array_equal(shots[17][0],shots[18][0]):
                report["failures"].append([name,"settle"])
            save(output/"rig.json",report)
    require(not report["failures"],str(report["failures"]))


if __name__=="__main__":
    cli=ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("output",type=Path)
    run(**vars(cli.parse_args()))
