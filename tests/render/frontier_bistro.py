"""Offline acceptance checks for the West fixture documented in docs/frontier-vb2.md."""
import json
from pathlib import Path
import sys

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "blender"))
from frontier_compare import read, display


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(folder):
    reference = read(folder / "cycles.exr")
    check(reference.shape == (540, 960, 3), "Wrong Cycles resolution")
    camera = None
    images = {}
    for stem, active in (("normals-hw", False), ("normals-vb2", True), ("Frontier32", True)):
        meta = json.loads((folder / f"{stem}.exr.json").read_text(encoding="utf8"))
        check(meta["mode"] == "HybridRT" and meta["camera"] == "scene", stem)
        check(meta["tvb2_active"] == active and meta["tvb2_requested"] == active,
              f"{stem} visibility path was not recorded")
        view = meta["view_column_major"], meta["projection_column_major"]
        if camera is None:
            camera = view
        check(camera == view, "Camera changed between renders")
        images[stem] = read(folder / f"{stem}.exr")
        if stem.startswith("normals"):
            check(meta["hybrid_view"] == 15, "Expected normal output")
        else:
            check(meta["hybrid_view"] == 0 and meta["cycles_lights"] and meta["rt_frames"] == 32,
                  "Expected 32-frame beauty with Cycles lights")
    check(images["normals-hw"].std() > .05, "Empty hardware GBuffer")
    normal = np.abs(images["normals-hw"] - images["normals-vb2"]).mean()
    linear = np.abs(images["Frontier32"] - reference).mean()
    mapped = np.abs(display(images["Frontier32"]) - display(reference)).mean()
    print(f"Normal MAE {normal:.6f}, linear MAE {linear:.6f}, display MAE {mapped:.6f}")
    # Regression limits for this scene and camera only.
    check(normal < .003, "Visibility mismatch")
    check(linear < .05 and mapped < .075, "Bistro appearance regression")


if __name__ == "__main__":
    run(Path(sys.argv[1]))
