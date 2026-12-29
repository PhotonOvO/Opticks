"""Measure first hit and pre/post-filter lighting on a planar direct-light-only fixture."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require
from frontier_quality_suite import read


def measure(viewer, fixture, output, name):
    output.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,output,size=(160,90),scenes=fixture/"scenes")
    patch = np.s_[41:49,76:84]
    def mean(a):
        return a[patch].mean(axis=(0,1),dtype=float)
    reference = np.mean([mean(read(fixture/name/f"cycles-{s}.exr")) for s in (4111,12345)],axis=0)
    data = dict(cycles=reference.tolist())
    failures = []
    for vb in (0,1):
        row = data[str(vb)] = {}
        for channel in ("Albedo","Roughness","F0","Normal","Direct","Raw","Beauty"):
            img, meta = lab.run(name,f"{vb}-{channel}",tvb2=vb,cycles_lights=1,
                                rt_samples=4,rt_frames=32,frontier_aov=channel)
            require(meta["tvb2_active"]==bool(vb) and meta["denoised"]==(channel=="Beauty"), "path")
            row[channel] = mean(img).tolist()
            if channel=="F0" and np.ptp(row[channel])>1e-4:
                failures.append([vb,"neutral F0"])
            if channel in ("Direct","Raw","Beauty"):
                bias = np.mean(row[channel])/np.mean(reference)-1
                row[channel+"_bias"] = float(bias)
                if abs(bias)>.15:
                    failures.append([vb,channel])
            save(output/"signals.json",data)
        require(np.allclose(row["Direct"],row["Raw"],atol=.001), "unexpected indirect")
    require(not failures,str(failures))


if __name__=="__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for arg in ("viewer","fixture","output"):
        cli.add_argument(arg,type=Path)
    cli.add_argument("--name",default="smooth")
    measure(**vars(cli.parse_args()))
