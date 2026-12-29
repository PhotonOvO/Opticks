"""Check that a stalled Viewer cannot conceal an already reported queue failure."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from frontier_lab import run_viewer


class SoakTests(unittest.TestCase):
    def invoke(self, program, combined=False):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            try:
                run_viewer([sys.executable, "-c", program], root, os.environ.copy(), 10, combined=combined)
            finally:
                self.log = (root / "render.log").read_text()

    def test_queue_failure_without_process_exit(self):
        with self.assertRaisesRegex(ValueError, "command buffer exited"):
            self.invoke("""
import sys, time
print('Error: command buffer exited with error status.', file=sys.stderr)
print('MTL4CommandQueueErrorDomain error 1.', file=sys.stderr, flush=True)
time.sleep(60)
""")
        self.assertIn("MTL4CommandQueueErrorDomain error 1", self.log)

    def test_final_unterminated_error(self):
        with self.assertRaisesRegex(ValueError, "GPU abort"):
            self.invoke("import sys; sys.stderr.write('GPU abort')")

    def test_nonzero_status(self):
        with self.assertRaises(subprocess.CalledProcessError):
            self.invoke("raise SystemExit(7)")

    def test_replay_combined_log(self):
        with self.assertRaisesRegex(ValueError, "MTL4CommandQueueErrorDomain"):
            self.invoke("print('MTL4CommandQueueErrorDomain error 1.')", combined=True)

    def test_success(self):
        self.invoke("import sys; print('[FrontierSoak] graph=42', file=sys.stderr)")
        self.assertEqual(self.log.strip(), "[FrontierSoak] graph=42")


if __name__ == "__main__":
    unittest.main()
