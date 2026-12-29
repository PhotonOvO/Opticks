import unittest

from frontier_quality_soak import check_renewals, coverage


class TestAtlasTrace(unittest.TestCase):
    def setUp(self):
        self.trace = [
            f"[FrontierCommit] queue={q} generation=1 value={v} gpu_ms=2.500 code=0 domain=none"
            for q in [1, 2] for v in [1, 3, 2]]
        self.trace += [
            f"[FrontierBench] frames={120*i} resident_bytes={i*10} device_bytes=50"
            for i in range(1, 11)]

    def test_async_feedback(self):
        result = coverage(self.trace, 3600)
        self.assertEqual(result["queues"]["1/1"]["count"], 3)
        self.assertEqual(result["segments"][-1]["resident_bytes"]["last"], 100)
        self.assertEqual(result["segments"][2]["device_bytes"]["drift"], 0)

    def test_invalid_clock_retains_token_and_raw_value(self):
        self.trace[0] = self.trace[0].replace("2.500", "2183445075.831625")
        report = coverage(self.trace, 3600)
        self.assertEqual(report["queues"]["1/1"], dict(count=3, max_ms=2.5))
        self.assertEqual(report["impossible_timings"], [
            dict(queue="1", generation="1", value=1, raw_ms=2183445075.831625)])

    def test_timestamp_retirement(self):
        renew = "[FrontierTimestampRenew] writes=4120"
        check_renewals(coverage(self.trace + [renew]*2, 3600))
        for extra in [[], [renew], [renew, "[FrontierTimestampRenew] writes=9000"]]:
            with self.assertRaises(ValueError):
                check_renewals(coverage(self.trace + extra, 3600))

    def test_reject_incomplete_or_failed(self):
        for bad in [self.trace[1:], self.trace[:2]+self.trace[3:], self.trace[3:],
                    self.trace+[self.trace[0]], self.trace[:7]+self.trace[8:],
                    [self.trace[0].replace("code=0", "code=1")]+self.trace[1:]]:
            with self.assertRaises(ValueError):
                coverage(bad, 3600)
