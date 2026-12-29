"""Compare Metal dispatch layouts on an odd extent with empty edge tiles."""
import re
from pathlib import Path
import sys

import numpy as np

from frontier_lab import Lab, require
from frontier_fixtures import save
from frontier_queue_trace import check


def compare(viewer, root):
    root.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,root,size=(385,217))
    lab.env.update(MGIP_FRONTIER_QUEUE_TRACE="1",MGIP_FRONTIER_DENOISER="metalfx")
    report = {}
    for compact in (0,1):
        records = []
        for split in (False,True):
            if not split:
                lab.env.pop("MGIP_FRONTIER_BANDS",None)
            else:
                lab.env["MGIP_FRONTIER_BANDS"]="1"
            name = f"compact-{compact}-split-{int(split)}"
            image,info = lab.run("balls",name,rt_frames=8,rt_samples=4,rt_compact=compact,
                                 rt_motion=0,rt_view="Noisy",pt_sky=.3)
            require(info["denoiser"]=="MTL4FXTemporalDenoisedScaler","backend")
            log = (root/name/"render.log").read_text()
            counters = re.findall(r"^\[FrontierRays\] frame=\d+ .+$",log,re.M)
            require(len(counters)==8 and image.max()>0, "missing frame")
            report[name] = dict(counters=counters,commits=check(log))
            records.append((image,counters))
        save(root/"bands.json",report)
        require(records[0][1]==records[1][1],"different ray counts")
        require(np.array_equal(records[0][0],records[1][0]),"different radiance")


if __name__=="__main__":
    compare(Path(sys.argv[1]),Path(sys.argv[2]))
