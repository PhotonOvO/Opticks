"""Compare registered linear RGB EXRs. Requires OpenEXR, numpy and Pillow."""
from pathlib import Path
import json
import sys

import numpy as np
import OpenEXR
from PIL import Image, ImageDraw


def read(path):
    with OpenEXR.File(str(path), separate_channels=True) as f:
        rgb = np.stack([f.channels()[c].pixels for c in "RGB"], axis=-1).astype(np.float32)
    if not np.isfinite(rgb).all():
        raise ValueError(f"Invalid radiance in {path}")
    return rgb


def display(rgb):
    positive = np.maximum(rgb, 0)
    x = positive / (1 + positive)
    return np.where(x < .0031308, x * 12.92, 1.055 * x ** (1/2.4) - .055)


def compare(paths):
    reference = read(paths[0])
    h, w, _ = reference.shape
    sheet = Image.new("RGB", (w*2, (h+30)*len(paths)), "#171819")
    draw = ImageDraw.Draw(sheet)
    pair = Image.new("RGB", (w*2, h+30), "#171819")
    results = {}
    draw.text((8,7), paths[0].stem+"  /  reference", fill="white")
    draw.text((w+8,7), "Absolute RGB error, 4x  /  same display transform on all images", fill="white")
    sheet.paste(Image.fromarray(np.rint(display(reference)*255).astype("uint8")), (0,30))
    for i, path in enumerate(paths[1:], start=1):
        rgb = read(path)
        if rgb.shape != reference.shape:
            raise ValueError(f"Resolution differs for {path}")
        diff = rgb - reference
        delta = np.abs(display(rgb)-display(reference))
        results[path.name] = dict(linear_mae=float(np.mean(abs(diff))),
                                  linear_rmse=float(np.sqrt(np.mean(diff**2))),
                                  display_mae=float(delta.mean()),
                                  display_p95=float(np.percentile(delta, 95)),
                                  mean_rgb=rgb.mean(axis=(0,1),dtype=np.float64).tolist())
        m = results[path.name]
        draw.text((w+12, 40+24*i), f"{path.stem}   linear MAE {m['linear_mae']:.5f}   display MAE {m['display_mae']:.5f}", fill="white")
        y = i * (h+30)
        for x, label, value in [(0, path.stem, display(rgb)),
                                 (w, "4x absolute display difference vs "+paths[0].stem, delta*4)]:
            draw.text((x+8,y+7),label,fill="white")
            sheet.paste(Image.fromarray(np.rint(np.clip(value,0,1)*255).astype("uint8")), (x,y+30))
    out = paths[0].parent / ("comparison-"+paths[0].stem)
    pair.paste(sheet.crop((0,0,w,h+30)), (0,0))
    pair.paste(sheet.crop((0,h+30,w,2*(h+30))), (w,0))
    pair.save(out.with_name(out.name+"-pair.png"))
    sheet.save(out.with_suffix(".png"))
    report = json.dumps(dict(reference=paths[0].name,
                             reference_mean=reference.mean(axis=(0,1),dtype=np.float64).tolist(),
                             results=results), indent=2)
    out.with_suffix(".json").write_text(report, encoding="utf8")
    print(report)


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit("usage: frontier_compare.py reference.exr test.exr [test.exr ...]")
    compare([Path(p) for p in sys.argv[1:]])
