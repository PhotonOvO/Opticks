"""Capture matching Frontier scene cameras and optionally compare a D3D12 capture directory."""
import argparse
import hashlib
import json
import os
from functools import lru_cache
from urllib.parse import unquote
from pathlib import Path
import subprocess

import numpy as np
from PIL import Image


def pixels(path):
    if path.suffix == ".png":
        with Image.open(path) as image:
            return np.asarray(image.convert("RGB"), dtype=np.float32) / 255
    with path.open("rb") as f:
        if f.readline().strip() != b"PF":
            raise ValueError(path)
        w, h = map(int, f.readline().split())
        scale = float(f.readline())
        data = np.fromfile(f, dtype="<f4" if scale < 0 else ">f4")
        return data.reshape(h, w, 3)[::-1] * abs(scale)


def difference(a, b):
    if a.shape != b.shape or not np.isfinite(b).all():
        raise ValueError("Invalid comparison image")
    delta = np.abs(a - b)
    return dict(mae=float(delta.mean()), p99=float(np.percentile(delta, 99)),
                rms=float(np.sqrt(np.mean(delta ** 2))))


def digest(path):
    # Evidence checks must observe in-place replacement of a binary, source
    # or capture. Never cache a verification digest solely by pathname.
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


@lru_cache(1024)
def _asset_digest(path, identity):
    return digest(path)


def asset_hash(path):
    # Repeated renders share large textures. Invalidate at a changed inode,
    # length or timestamp and enumerate scene dependencies on every request.
    s = path.stat()
    return _asset_digest(path, (s.st_dev, s.st_ino, s.st_size, s.st_mtime_ns, s.st_ctime_ns))


def assets(scene):
    files = {"scene": digest(scene)}
    if scene.suffix.lower() == ".gltf":
        model = json.loads(scene.read_text(encoding="utf-8"))
        for entry in model.get("buffers", []) + model.get("images", []):
            uri = entry.get("uri", "")
            if uri and not uri.startswith("data:"):
                files[uri] = asset_hash(scene.parent / unquote(uri))
    files["environment"] = asset_hash(Path(os.environ["MGIP_ENVIRONMENT_PATH"]))
    return files


def capture(args, scene, label, mode, *options, serial=False):
    name = f"{scene.stem}-{label}"
    png = args.output / (name + ".png")
    hdr = args.output / (name + ".pfm")
    params = ["pipeline=Frontier", f"frontier_mode={mode}", "pt_sky=0.3", "exposure=1", *options]
    cmd = [args.viewer, scene, "--scene-camera", "--output", png, *params]
    if mode != "DiagnosticRaster":
        cmd.extend(["--hdr", hdr])
    env = os.environ.copy()
    env["MGIP_STRICT_HDR"] = "1"
    env.pop("MGIP_VB2_SERIAL", None)
    if serial:
        env["MGIP_VB2_SERIAL"] = "1"
    result = subprocess.run(cmd, text=True, capture_output=True, timeout=240, env=env)
    png.with_suffix(".log").write_text(result.stdout + result.stderr)
    result.check_returncode()
    stats = next(json.loads(line) for line in reversed(result.stdout.splitlines()) if line.startswith('{"'))
    if stats["mode"] != mode or stats["pipeline"] != "Frontier" or stats["tvb2_active"] != ("tvb2=1" in options):
        raise RuntimeError(stats)
    vb = "tvb2=1" in options
    if stats["async_visibility"] != (vb and not serial) or stats["compute_atlas"] != (vb and "atlas=1" in options):
        raise RuntimeError(f"Unexpected VB2 execution path {stats}")
    if mode == "HybridRT":
        expected = args.denoiser if stats["backend"] == "metal" else "REBLUR_DIFFUSE_SPECULAR"
        if stats["denoiser"] != expected or stats["rt_frames"] != 8:
            raise RuntimeError(stats)
    if mode == "PathTracing" and (not stats["converged"] or stats["spp"] != 16):
        raise RuntimeError(stats)
    path = png if mode == "DiagnosticRaster" else hdr
    display = pixels(png)
    if display.shape != (stats["height"], stats["width"], 3) or display.max() <= 0:
        raise RuntimeError(f"Invalid or black display output {png}")
    data = display if path == png else pixels(path)
    if not np.isfinite(data).all() or data.max() <= 0:
        raise RuntimeError(f"Invalid or black frame {path}")
    record = dict(assets=assets(scene), params=params, serial=serial,
                  materials=stats["materials"], textures=stats["textures"], primitives=stats["primitives"])
    if path == hdr:
        info = json.loads(Path(str(hdr) + ".json").read_text())
        if info["backend"] != stats["backend"] or info["mode"] != mode or info["camera"] != "scene":
            raise RuntimeError(f"Unexpected HDR metadata {hdr}")
        keys = ("view_column_major", "projection_column_major", "camera", "channel", "color_space",
                "max_bounces", "environment_intensity", "environment_yaw_degrees", "cycles_lights",
                "width", "height", "denoised")
        if mode == "HybridRT":
            keys += ("ray_bias", "ray_distance", "rays_per_lobe", "rt_frames", "compact", "restir", "rt_seed")
        else:
            keys += ("seed", "samples_per_dispatch", "target_spp")
        record.update({key: info[key] for key in keys})
    manifest = png.with_suffix(".json")
    manifest.write_text(json.dumps(dict(backend=stats["backend"], settings=record), indent=2))
    summary = dict(name=name, backend=stats["backend"], denoiser=stats["denoiser"])
    if args.reference:
        ref = json.loads((args.reference / manifest.name).read_text())
        if ref["backend"] != "d3d12":
            raise ValueError("Expected D3D12 reference captures")
        for key, value in record.items():
            other = ref["settings"][key]
            if not (np.allclose(other, value, atol=1e-6) if key.endswith("major") else other == value):
                raise ValueError(f"{name} mismatched {key}")
        summary["d3d12_display_rgb"] = difference(display, pixels(args.reference / png.name))
        if path == hdr:
            summary["d3d12_pfm"] = difference(data, pixels(args.reference / hdr.name))
    print(json.dumps(summary), flush=True)
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("scenes", type=Path, nargs="+")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--denoiser", default="MTL4FXTemporalDenoisedScaler")
    args = parser.parse_args()
    if not os.environ.get("MGIP_ENVIRONMENT_PATH"):
        parser.error("Set MGIP_ENVIRONMENT_PATH to the shared environment texture")
    args.output.mkdir(parents=True, exist_ok=True)
    if args.reference and args.output.resolve() == args.reference.resolve():
        parser.error("Use a separate output directory")
    for scene in args.scenes:
        raster = capture(args, scene, "raster", "DiagnosticRaster", "tvb2=1", "atlas=1", "bloom=1")
        hardware = capture(args, scene, "raster-hw", "DiagnosticRaster", "tvb2=0", "atlas=1", "bloom=1")
        shadows = difference(raster, hardware)
        print(scene.stem, "display RGB atlas versus hardware", shadows, flush=True)
        if shadows["mae"] > .03 or hardware.std() < .02:
            raise RuntimeError("Inspect compute atlas and hardware shadows")
        capture(args, scene, "pt", "PathTracing", "pt_samples=16", "pt_bounces=4", "pt_seed=0")
        rays = ["rt_frames=8", "rt_samples=1", "rt_bounces=3"]
        hw = capture(args, scene, "hw", "HybridRT", *rays, "tvb2=0")
        tv = capture(args, scene, "hybrid", "HybridRT", *rays, "tvb2=1")
        print(scene.stem, "TVB2 versus hardware", difference(tv, hw), flush=True)
        # Detect large self-shadow patches from inaccurate reconstructed depth.
        if np.mean((tv.max(axis=2) < .001) & (hw.max(axis=2) > .1)) > .002:
            raise RuntimeError("Inspect TVB2 depth reconstruction")
        normal = capture(args, scene, "Normal", "HybridRT", *rays, "tvb2=1", "rt_view=Normal")
        serial = capture(args, scene, "serial", "HybridRT", *rays, "tvb2=1", "rt_view=Normal", serial=True)
        reference = capture(args, scene, "Normal-hw", "HybridRT", *rays, "tvb2=0", "rt_view=Normal")
        sync = difference(normal, serial)
        geometry = difference(normal, reference)
        print(scene.stem, "normal versus hardware", geometry, "serial", sync, flush=True)
        if sync["mae"] > .0001 or geometry["mae"] > .003:
            raise RuntimeError("Inspect VB2 normals or asynchronous synchronization")
        for channel in ("Visibility", "IndirectSpecular", "Noisy", "FilteredDiffuse", "FilteredSpecular"):
            capture(args, scene, channel, "HybridRT", *rays, "tvb2=1", "rt_view=" + channel)


if __name__ == "__main__":
    main()
