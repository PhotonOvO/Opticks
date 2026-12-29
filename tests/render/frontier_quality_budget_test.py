"""Failure injection for fixed GPU timings, memory, and light decomposition."""
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

from frontier_quality_energy import closure
from frontier_quality_closure import audit as audit_closure
from frontier_quality_performance import audit, compare, SEEDS, verify_inputs, digest


class Budget(unittest.TestCase):
    def test_lobes(self):
        a = np.ones((2,4,3), dtype=np.float32)
        self.assertEqual(closure([a]*5,5*a),0.)
        for components, raw in (([a]*4,5*a), ([a]*5,6*a), ([a]*5,4.98*a),
                                ([-a]+[a]*4,3*a), ([a]*5,np.full_like(a,np.nan))):
            with self.assertRaises(ValueError):
                closure(components,raw)

    def test_clock(self):
        meta = dict(rt_seed=0, rt_frames=724, mode="HybridRT", tvb2_active=True,
                    cycles_lights=True, max_bounces=3, rays_per_lobe=4, rt_frame_ms=0,
                    rt_motion=False, denoised=True, denoiser="MTL4FXTemporalDenoisedScaler",
                    scene_uploads=1,width=960,height=540,render_width=960,render_height=540)
        log = "".join(f"[FrontierBudget] graph={i} allocated_bytes={100+i} "
                      f"status=disabled missing=0 scale=1 rays=4 gpu_ms={i}\n"
                      for i in range(1,725))
        log += "123 maximum resident set size\n456 peak memory footprint\n"
        result = audit(log, meta, 0)
        self.assertAlmostEqual(result["p95"],121+599*.95)
        self.assertEqual(result["device"],824)
        for key, value in (("graph=121 ", "graph=122 "),("scale=1","scale=0.5"),
                           ("rays=4","rays=3"),("missing=0","missing=1"),
                           ("peak memory footprint",""),("gpu_ms=42\n","gpu_ms=0\n")):
            with self.assertRaises(ValueError):
                audit(log.replace(key,value,1),meta,0)
        with self.assertRaises(ValueError):
            audit(log,dict(meta,render_width=480),0)

    def test_frozen_inputs(self):
        with TemporaryDirectory(dir="out") as directory:
            folder = Path(directory)
            scene = folder/"west.gltf"
            manifest = folder/"inputs.json"
            scene.write_text("original")
            manifest.write_text(json.dumps({scene.name: digest(scene)}))
            frozen = digest(manifest)
            verify_inputs(folder, frozen)
            scene.write_text("edited")
            with self.assertRaises(ValueError):
                verify_inputs(folder, frozen)
            manifest.write_text(json.dumps({scene.name: digest(scene)}))
            with self.assertRaises(ValueError):
                verify_inputs(folder, frozen)

    def test_same_dispatch(self):
        row = "[FrontierClosure] frame=0 hits=830 misses=170 terms=730,370,61,12,3 invalid=0 maximum=0.002"
        self.assertEqual(audit_closure(row,1,1000)["maximum"],.002)
        for bad in ("", row+"\n"+row, row.replace("170","171"), row.replace("730","831"),
                    row.replace("0.002","0.002001"),row.replace("0.002","nan"),
                    row.replace("invalid=0","invalid=1"),row.replace("frame=0","frame=1")):
            with self.assertRaises(ValueError):
                audit_closure(bad,1,1000)

    def test_pairs(self):
        baseline = [dict(seed=s,p95=10,device=100,rss=100,footprint=100) for s in SEEDS]
        results = [dict(row,p95=11) for row in baseline]
        self.assertLessEqual(compare(baseline,results)[0]["p95"],.10)
        results[1]["device"] = 111
        self.assertGreater(compare(baseline,results)[1]["device"],.10)
        with self.assertRaises(ValueError):
            compare(baseline,results[::-1])


if __name__=="__main__":
    unittest.main()
