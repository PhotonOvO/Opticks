"""Common helpers for the Frontier diagnostic scenes. No automatic image alignment."""
from contextlib import nullcontext
from pathlib import Path
import json
import os
import re
import signal
import subprocess
import time
import sys

import numpy as np
from PIL import Image

from frontier_fixtures import generate, save
from frontier_preview import assets, digest, difference, pixels


def require(ok, message):
    if not ok:
        raise ValueError(message)


def read(path):
    return json.loads(Path(path).read_text(encoding="utf8"))


def validation_errors(text, env):
    """An enabled validation environment alone does not prove the layers loaded."""
    issues = []
    if sys.platform == "darwin":
        for flag, label in (("MTL_DEBUG_LAYER", "API"), ("MTL_SHADER_VALIDATION", "GPU")):
            marker = "Metal " + label + " Validation Enabled"
            if env.get(flag) == "1" and marker not in text:
                issues.append("Missing " + marker)
    failure = re.compile(r"MTLDebug.*Error|(?:^|\s)error: |validation (?:error|failure)|assertion failed|"
                         r"Invalid Metal usage|Error detected in (?:dispatch|draw)|GPU abort|command buffer.*(?:failed|aborted|error)|Traceback \(most recent", re.I)
    issues.extend(line for line in text.splitlines() if failure.search(line))
    return issues


def run_viewer(invocation, root, env, timeout, *, combined=False):
    """Watch the child log without blocking if a failed GPU stops signalling."""
    log = root / "render.log"
    deadline = time.monotonic() + timeout
    # With /usr/bin/time the Viewer is a grandchild. Give the measurement
    # its own process group so an error cannot leave the GPU workload running.
    group = os.name == "posix" and invocation[0] == "/usr/bin/time"
    stdout = nullcontext() if combined else (root / "stdout.log").open("wb")
    with log.open("wb") as err, stdout as out, log.open("rb") as reader:
        with subprocess.Popen(invocation, stdout=err if combined else out, stderr=err,
                              env=env, start_new_session=group) as child:
            try:
                pending = b""
                while True:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        raise subprocess.TimeoutExpired(invocation, timeout)
                    try:
                        status = child.wait(timeout=min(1., remaining))
                    except subprocess.TimeoutExpired:
                        status = None
                    chunk = pending + reader.read()
                    if status is None:
                        chunk, _, pending = chunk.rpartition(b"\n")
                    elif status:
                        raise subprocess.CalledProcessError(status, invocation)
                    # The negative scene tests expect a nonzero return code.
                    # Watch for device failures even without validation layers.
                    for marker in (b"command buffer exited with error status",
                                   b"MTL4CommandQueueErrorDomain", b"GPU abort"):
                        if marker in chunk:
                            raise ValueError("Viewer diagnostics: " + marker.decode() + " in " + str(log))
                    if status is not None:
                        return
            finally:
                if child.poll() is None:
                    if group:
                        try:
                            os.killpg(child.pid, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                    else:
                        child.kill()


def compare_views(actual, expected, keys=()):
    for matrix in ("view_column_major", "projection_column_major"):
        require(np.allclose(actual[matrix], expected[matrix], rtol=0, atol=1e-6), "mismatched "+matrix)
    for key in ("backend", "width", "height", "camera", "environment_intensity", "environment_yaw_degrees", *keys):
        require(actual[key] == expected[key], "mismatched "+key)


def heatmap(root, name, a, b, gain=8):
    """Save absolute RGB difference and errors in fixed 8 x 4 regions."""
    result = difference(a, b)
    err = np.abs(a-b)
    Image.fromarray(np.clip(255*gain*err, 0, 255).astype("uint8")).save(root / (name+".png"))
    result["gain"] = gain
    result["tile_mae"] = [[float(c.mean()) for c in np.array_split(row, 8, axis=1)]
                          for row in np.array_split(err, 4)]
    return result


class Lab:
    def __init__(self, viewer, root, size=(193, 109), scenes=None):
        self.viewer = Path(viewer).resolve(strict=True)
        self.root = Path(root)
        self.root.mkdir(parents=True, exist_ok=True)
        self.scenes = Path(scenes) if scenes else self.root / "fixtures"
        if not scenes:
            generate(self.scenes)
        self.size = size
        self.env = dict(os.environ, MGIP_STRICT_HDR="1", MGIP_FRONTIER_STATS="1")
        self.env.pop("MGIP_VB2_SERIAL", None)
        save(self.root / "invocation.json", dict(argv=sys.argv, viewer=digest(self.viewer),
             size=size, env={k: v for k, v in self.env.items() if k.startswith(("MGIP_", "MTL_")) and
                             k in ("MGIP_STRICT_HDR", "MGIP_FRONTIER_STATS", "MGIP_FRONTIER_DENOISER",
                                   "MGIP_FRONTIER_STREAM_TRACE", "MTL_DEBUG_LAYER", "MTL_SHADER_VALIDATION", "MTL_SHADER_VALIDATION_REPORT_TO_STDERR",
                                   "MGIP_FRONTIER_UNIFIED_KERNEL","MGIP_FRONTIER_LEGACY_MDI")}))

    def run(self, scene, name, mode="HybridRT", sequence=None, geometry=None,
            geometry_cut="roots", page_order=0, raw_extent=None, **opts):
        folder = self.root / name
        folder.mkdir(parents=True, exist_ok=True)
        model = self.scenes / (scene + ".gltf") if geometry is None else geometry[0]
        inputs = dict(assets(model))
        if geometry is not None:
            inputs["geometry"] = digest(geometry[1])
        config = dict(pipeline="Frontier", frontier_mode=mode)
        if mode == "HybridRT":
            config.update(tvb2=1, rt_frames=2, rt_samples=2, rt_bounces=3, rt_motion=1)
        config.update(opts)
        cmd = [str(self.viewer), str(model), "--scene-camera", "--extent", "%dx%d" % self.size,
               "--output", str(folder / "image.png")]
        if geometry is not None:
            cmd += ["--geometry", str(geometry[1]), "--geometry-cut", geometry_cut, "--page-order", str(page_order)]
        raster_preview = mode == "DiagnosticRaster" and config.get("frontier_aov", "Beauty") == "Beauty"
        if not raster_preview:
            cmd += ["--hdr", str(folder / "image.pfm")]
        if sequence is not None:
            save(folder / "poses.json", sequence)
            cmd += ["--sequence", str(folder / "poses.json")]
        cmd.extend(f"{k}={v}" for k,v in config.items())
        if self.env.get("FRONTIER_MEASURE_PROCESS") and sys.platform=="darwin":
            cmd=["/usr/bin/time","-l"]+cmd
        save(folder / "request.json", dict(command=cmd, inputs=inputs))
        run_viewer(cmd, folder, self.env, 2400 if self.env.get("MTL_SHADER_VALIDATION")=="1" else 1200,
                   combined=True)
        log_text = (folder / "render.log").read_text()
        if self.env.get("MTL_DEBUG_LAYER") == "1" or self.env.get("MTL_SHADER_VALIDATION") == "1":
            issues = validation_errors(log_text, self.env)
            require(not issues, name + " validation " + str(issues[:3]))
        frames = [json.loads(line) for line in log_text.splitlines() if line.startswith('{"')]
        require(len(frames)==(len(sequence) if sequence is not None else 1), name + " lost frames")
        output = []
        size=self.size
        for i, info in enumerate(frames):
            if sequence is not None:
                size=sequence[i].get("viewport",size)
            prefix = "image" if sequence is None else f"image.{i}"
            require(info["mode"]==mode and info["pipeline"]=="Frontier", name + " pipeline")
            require(info["tvb2_active"]==bool(config.get("tvb2", 0)), name + " visibility fallback")
            require(info.get("vb_materials", False)==bool(config.get("vb_materials", 0)), name + " binning fallback")
            require(info["scene_uploads"]==1 and info["revision"]==i+1, name + " scene reloaded")
            if raster_preview:
                rgb = pixels(folder / (prefix+".png"))
            else:
                path = folder / (prefix+".pfm")
                info = read(str(path)+".json")
                rgb = pixels(path)
                if mode == "DiagnosticRaster":
                    require(info["channel"] == config["frontier_aov"] and not info["denoised"], name + " raster AOV")
                if mode=="PathTracing":
                    require(info["channel"]==config.get("pt_aov", "Beauty") and
                            info["seed"]==config.get("pt_seed", 0), name + " reference stream")
                if mode=="HybridRT":
                    expected_channel = config.get("rt_view", "Beauty")
                    if config.get("frontier_aov", "Beauty") != "Beauty":
                        require(expected_channel == "Beauty" and not info["denoised"] and
                                not info["rt_reconstruction_active"], name + " filtered or ambiguous AOV")
                        expected_channel = config["frontier_aov"]
                    require(info["channel"]==expected_channel and
                            info["rt_seed"]==config.get("rt_seed",0), name + " channel or stream")
                    require(info["rt_denoise"]==bool(config.get("rt_denoise",1)) and
                            (info["denoiser"]!="none")==info["rt_denoise"], name + " denoiser")
                    require(info["rt_wavefront"]==bool(config.get("rt_wavefront",0)) and
                            info["rt_adaptive"]==bool(config.get("rt_adaptive",0)) and
                            info["rt_compact"]==bool(config.get("rt_compact",1)), name + " scheduler")
                if sequence is not None:
                    expected = np.linalg.inv(np.array(sequence[i]["camera"]).reshape(4,4).T)
                    require(np.allclose(expected.T.flatten(),info["view_column_major"],rtol=0,atol=1e-5),
                            f"{name} frame {i} wrong camera")
            expected_size = size
            if raw_extent is not None:
                # Unfiltered readback is taken before spatial reconstruction.
                # Require the caller's independent dimensions for both targets.
                require(mode == "HybridRT" and not info["rt_denoise"] and not info["rt_upscale"] and
                        (info["render_width"], info["render_height"]) == tuple(raw_extent) and
                        (info["width"], info["height"]) == tuple(size) and
                        pixels(folder/(prefix+".png")).shape == (*size[::-1], 3),
                        name + " wrong raw readback extent")
                expected_size = raw_extent
            require(rgb.shape==(*expected_size[::-1],3) and np.isfinite(rgb).all(), name + " invalid output")
            output.append((rgb,info))
        return output if sequence is not None else output[0]
