"""Offline checks for the fixed comparison protocol."""
from copy import deepcopy
import unittest

import numpy as np

from frontier_quality_compare import ROI, VIEWS, camera_check, convergence, gates, metrics
from frontier_quality_suite import rotation


class QualityProtocol(unittest.TestCase):
    def test_linear_hdr_and_region_sign(self):
        ref = np.ones((540,960,3), np.float32)*4
        a = ref.copy()
        a[285:350,64:572] *= 1.5
        m = metrics(a,ref,"west")
        self.assertEqual(m["regions"]["road_pools"]["bias"],.5)
        self.assertEqual(m["regions"]["road_shadow"]["bias"],0.)
        self.assertAlmostEqual(m["linear_mae"],2*65*508/(540*960))
        a[0,0,0] = np.nan
        with self.assertRaises(ValueError):
            metrics(a,ref,"west")

    def test_camera(self):
        doc = dict(nodes=[dict(camera=0,rotation=rotation((1,2,3),(1,2,2)),translation=[1,2,3])],
                   cameras=[dict(perspective=dict(yfov=.9))])
        m = dict(camera=[[1,0,0,1],[0,0,-1,-3],[0,1,0,2],[0,0,0,1]],yfov=.9)
        camera_check(doc,m)
        m["camera"][1][3] += .001
        with self.assertRaises(ValueError):
            camera_check(doc,m)

    def test_noise_rejection(self):
        noise = dict(display_mae=.01,display_p95=.05,regions={"full":dict(limit=.05,bias=.009)})
        self.assertTrue(convergence(noise))
        noise["regions"]["full"]["bias"] = -.011
        self.assertFalse(convergence(noise))
        noise["regions"]["full"]["bias"] = 0.
        noise["display_mae"] = .03
        self.assertFalse(convergence(noise))

    def test_fail_closed(self):
        self.assertEqual(set(ROI),set(VIEWS))
        views = {view:dict(converged=True,sources={"a":"1","b":"2"}, hybrid=dict(display_mae=.024,
                 display_p95=.079,regions=dict(full=dict(bias=0.,limit=.05)))) for view in VIEWS}
        base = dict(inputs="one",views=views,mean_mae=.04)
        test = deepcopy(base)
        test["mean_mae"] = .024
        self.assertEqual(gates(test,base),[])
        west = test["views"]["west"]["hybrid"]
        west.update(display_mae=.025,display_p95=.08)
        west["regions"]["full"]["bias"] = -.051
        test["mean_mae"] = .029
        self.assertEqual(len(gates(test,base)),4)
        test["views"]["paving"]["sources"]["a"] = "other"
        with self.assertRaises(ValueError):
            gates(test,base)
        del test["views"]["paving"]
        with self.assertRaises(ValueError):
            gates(test,base)


if __name__=="__main__":
    unittest.main()
