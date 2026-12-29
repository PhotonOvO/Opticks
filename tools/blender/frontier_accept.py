"""Windows West acceptance and a separate Metal accuracy run using the same fixture."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

import numpy as np
from PIL import Image

from frontier_compare import compare, read


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("fixture", type=Path)
    parser.add_argument("--seconds", type=int, default=3600)
    parser.add_argument("--scale", type=float, default=1.0)
    parser.add_argument("--mac-views",choices=("metalfx","reblur"),
                        help="only compare views on a native Mac, never qualify a Windows soak")
    parser.add_argument("--output",type=Path,help="fresh result directory, required for Mac views")
    args = parser.parse_args()
    fixture = args.fixture.resolve()
    if args.mac_views and (not args.output or sys.platform!="darwin"):
        parser.error("--mac-views requires macOS and a separate --output")
    if not args.mac_views and sys.platform!="win32":
        parser.error("Windows D3D12 is required for West acceptance")
    if not 1 <= args.seconds <= 86400 or not .25 <= args.scale <= 1:
        parser.error("expected 1 to 86400 seconds and a scale between 0.25 and 1")
    if not args.mac_views:
        for key in ("MTL_DEBUG_LAYER","MTL_SHADER_VALIDATION","MGIP_FRONTIER_NO_FEEDBACK",
                    "MGIP_FRONTIER_TIMELINE","MGIP_FRONTIER_STATS","MGIP_FRONTIER_TRACE_NO_TIMESTAMPS"):
            if os.getenv(key):
                parser.error("disable "+key+" for timing")
    backend = "metal" if args.mac_views else "d3d12"
    filter_name = "MTL4FXTemporalDenoisedScaler" if args.mac_views=="metalfx" else "REBLUR_DIFFUSE_SPECULAR"
    folder = args.output.resolve() if args.output else fixture
    viewer = args.viewer.resolve(strict=True)
    root = Path(__file__).resolve().parents[2]
    scene = fixture / "west.gltf"
    if not scene.is_file() or not (fixture/"cycles.exr").is_file():
        parser.error("Generate west.gltf and cycles.exr before acceptance")

    if args.output:
        folder.mkdir(parents=True,exist_ok=False)
        shutil.copyfile(fixture/"cycles.exr", folder/"cycles.exr")
    sys.path.insert(0, str(root/"tests/render"))
    from frontier_lab import validation_errors, digest, save
    from urllib.parse import unquote
    model = json.loads(scene.read_text(encoding="utf8"))
    inputs = {f.name:digest(f) for f in (scene,folder/"cycles.exr")}
    for dep in model["buffers"]+model["images"]:
        inputs[dep["uri"]] = digest(scene.parent/unquote(dep["uri"]))
    if os.getenv("MGIP_ENVIRONMENT_PATH"):
        inputs["environment"] = digest(Path(os.environ["MGIP_ENVIRONMENT_PATH"]))
    protocol = dict(backend=backend, denoiser=filter_name, viewer=digest(viewer), inputs=inputs, captures={})
    save(folder/"west-protocol.json",protocol)
    expected_camera = None

    def capture(name, *options, mode="HybridRT", serial=False):
        nonlocal expected_camera
        env = dict(os.environ, MGIP_FRONTIER_DENOISER=args.mac_views or "reblur", MGIP_STRICT_HDR="1")
        env.pop("MGIP_VB2_SERIAL", None)
        if serial:
            env["MGIP_VB2_SERIAL"] = "1"
        if name == "sustained":
            env["MGIP_FRONTIER_SOAK"] = "1"
        log = folder / (name + ".log")
        cmd = [str(viewer), str(scene), "--scene-camera", "--output",
               str(folder / (name + ".png")), "pipeline=Frontier", "frontier_mode="+mode]
        if mode != "DiagnosticRaster":
            cmd.extend(["--hdr", str(folder / (name + ".exr"))])
        entry = dict(command=cmd+list(options), serial=serial)
        protocol["captures"][name] = entry
        save(folder/"west-protocol.json",protocol)
        print("Running", name, flush=True)
        with log.open("w", encoding="utf8") as stream:
            result = subprocess.run(cmd+list(options), cwd=root, env=env, stdout=subprocess.PIPE,
                                    stderr=stream, text=True, check=True,
                                    timeout=args.seconds+600 if name=="sustained" else 3600)
            stream.write(result.stdout)
        meta = json.loads(next(s for s in reversed(result.stdout.splitlines()) if s.startswith('{"')))
        issues = validation_errors(log.read_text(errors="replace"),env)
        if issues:
            raise RuntimeError(str(issues[:3]))
        if mode != "DiagnosticRaster":
            sidecar = json.loads((folder/(name+".exr.json")).read_text(encoding="utf8"))
            if not all(sidecar[k] == v for k,v in meta.items()):
                raise RuntimeError(f"{name} inconsistent readback metadata")
            meta = sidecar
        if (meta["backend"] != backend or meta["mode"] != mode or meta["camera"]!="scene"
                or meta["pipeline"]!="Frontier" or meta["scene_uploads"]!=1
                or (meta["width"],meta["height"])!=(960,540)):
            raise RuntimeError(f"{name} wrong backend, mode or fixture")
        if meta["environment_intensity"] != 0 or meta["cycles_lights"] != ("cycles_lights=1" in options):
            raise RuntimeError(f"{name} changed lighting")
        if mode=="HybridRT":
            normal = "rt_view=Normal" in options
            if meta["denoiser"] != filter_name:
                raise RuntimeError(f"{name} needs {filter_name}")
            if normal and (meta["channel"] != "Normal" or meta["denoised"]):
                raise RuntimeError(f"{name} needs the raw normal guide")
            if not normal and (meta["channel"] != "Beauty" or not meta["denoised"]):
                raise RuntimeError(f"{name} needs the filtered color")
        if mode=="PathTracing" and (meta["spp"]!=256 or meta["max_bounces"]!=4 or
                                    not meta["converged"] or meta["denoised"]):
            raise RuntimeError("missing independent 256 spp reference")
        camera = [meta["view_column_major"],meta["projection_column_major"]]
        if expected_camera is None:
            expected_camera=camera
        if not np.allclose(expected_camera,camera,atol=1e-6,rtol=0):
            raise RuntimeError(f"{name} camera mismatch")
        enabled = "tvb2=1" in options
        if meta["tvb2_active"] != enabled or meta["async_visibility"] != (enabled and not serial):
            raise RuntimeError(f"{name} did not execute the expected visibility path")
        if meta["compute_atlas"] != (enabled and "atlas=1" in options):
            raise RuntimeError(f"{name} unexpected shadow atlas path")
        entry["files"] = {p.name:digest(p) for p in sorted(folder.glob(name+".*")) if p.is_file()}
        save(folder/"west-protocol.json",protocol)
        return meta

    for name, options in [("atlas-hw", []), ("atlas-vb", ["tvb2=1"])]:
        capture(name, "atlas=1", *options, mode="DiagnosticRaster")
    def preview(name):
        with Image.open(folder / (name + ".png")) as image:
            return np.asarray(image.convert("RGB"), dtype=np.float32)/255

    hardware = preview("atlas-hw")
    shadow_error = float(abs(hardware - preview("atlas-vb")).mean())
    if hardware.std() < .02 or shadow_error > .03:
        raise RuntimeError(f"Shadow comparison failed, display MAE {shadow_error}")

    normals = ("rt_view=Normal", "rt_frames=3")
    capture("normals-hw", *normals)
    capture("normals-vb2", "tvb2=1", *normals)
    capture("normals-serial", "tvb2=1", *normals, serial=True)
    sync_error = float(abs(read(folder/"normals-vb2.exr")-read(folder/"normals-serial.exr")).mean())
    if sync_error > .0001:
        raise RuntimeError(f"Queue mismatch, normal MAE {sync_error}")

    common = ("tvb2=1", "cycles_lights=1", "rt_frames=32")
    capture("PathTracing", "pt_samples=256", "pt_bounces=4", "cycles_lights=1", mode="PathTracing")
    capture("Frontier32", *common, "rt_samples=4", "rt_bounces=3")
    capture("fast", *common, "rt_samples=1", "rt_bounces=1")
    compare([folder/(name+".exr") for name in ("cycles", "fast", "Frontier32", "PathTracing")])
    normal_error = float(abs(read(folder/"normals-vb2.exr")-read(folder/"normals-hw.exr")).mean())
    report = dict(backend=backend, denoiser=filter_name, shadow_display_mae=shadow_error,
                  serial_async_normal_mae=sync_error, hardware_normal_mae=normal_error,
                  cycles=json.loads((folder/"comparison-cycles.json").read_text(encoding="utf8")))
    save(folder/"quality.json",report)
    subprocess.run([sys.executable, str(root/"tests/render/frontier_bistro.py"), str(folder)], check=True)
    if args.mac_views:
        print("Mac quality checks passed. No Windows soak performed.")
        return
    report.update(scale=args.scale, duration_target=args.seconds)
    stats = capture("sustained", *common, "rt_samples=1", "rt_bounces=1",
                    f"scale={args.scale}", "--benchmark-seconds", str(args.seconds))
    from frontier_soak import audit
    text = (folder/"sustained.log").read_text(errors="replace")
    errors = validation_errors(text,{})
    if errors:
        raise RuntimeError(str(errors[:3]))
    report["soak"] = audit(text, stats, args.seconds, joint=False)
    bench = stats["benchmark"]
    report["west_hour"] = (report["soak"]["complete_hour"] and not report["soak"]["errors"] and
                           args.scale == .8 and (stats["render_width"],stats["render_height"]) == (768,432))
    report.update(bench)
    report["blocks_below_60"] = sum(x < 60 for x in bench["fps_per_120_frames"])
    (folder/"acceptance.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    print({k: v for k, v in report.items() if k != "fps_per_120_frames"})
    if report["soak"]["errors"]:
        raise SystemExit("Soak failed "+str(report["soak"]["errors"]))
    if bench["seconds"] < args.seconds or bench["min_block_fps"] < 60:
        raise SystemExit("Duration or sustained 60 FPS target missed")


if __name__ == "__main__":
    main()
