"""Compare first-hit material and geometry outputs across visibility paths."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require, compare_views
from frontier_quality_suite import VIEWS


def run(root, viewer, output, views):
    output.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,output,(960,540),scenes=root/"Q03/scene")
    report = {}
    failures = []
    for name in views:
        report[name] = {}
        for channel in ("ViewDepth","Albedo","Normal","Metallic","Roughness","F0","Transmission","Emission"):
            pair = [lab.run(name,f"{name}-{channel}-{vb}",tvb2=vb,rt_frames=1,rt_samples=4,
                            rt_motion=0,cycles_lights=1,rt_bounces=3,frontier_aov=channel)
                    for vb in (0,1)]
            (a,ma),(b,mb) = pair
            compare_views(ma,mb)
            require(not ma["tvb2_active"] and mb["tvb2_active"] and not ma["denoised"]
                    and not mb["denoised"] and ma["channel"]==mb["channel"]==channel,
                    "unexpected visibility or AOV")
            err = abs(a.astype(float)-b)
            if channel in ("ViewDepth","Emission"):
                err /= np.maximum(1.,np.maximum(abs(a),abs(b)))
            diff = err.max(axis=2)
            row = dict(mae=float(err.mean()),p99=float(np.percentile(diff,99)),
                       disagreement=float(np.mean(diff>.02)),maximum=float(diff.max()))
            report[name][channel] = row
            if row["mae"]>.002 or row["disagreement"]>.005:
                failures.append((name,channel))
            save(output/"visibility.json",report)
    require(not failures,str(failures))


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    for key in ("root","viewer","output"):
        cli.add_argument(key,type=Path)
    cli.add_argument("--views",nargs="+",choices=VIEWS,default=list(VIEWS))
    run(**vars(cli.parse_args()))
