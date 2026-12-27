"""Compare same-pose Android captures in the centered 16:9 scene viewport."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image


def blocks(path):
    with Image.open(path) as image:
        w, h = image.size
        width = min(w, h * 16 // 9) // 8 * 8
        height = min(h, w * 9 // 16) // 8 * 8
        if not width or not height:
            raise ValueError("Empty viewport")
        x, y = (w - width) // 2, (h - height) // 2
        pixels = np.asarray(image.crop((x, y, x + width, y + height)).convert("L"), dtype=np.float32)
    return pixels.reshape(height // 8, 8, width // 8, 8).transpose(0, 2, 1, 3), (w, h)


def compare(reference, candidate):
    a, size = blocks(reference)
    b, other = blocks(candidate)
    if size != other:
        raise ValueError("Different capture dimensions")
    if a.std() < 1 or b.std() < 1:
        raise ValueError("Uniform capture, check scene readiness")
    # A bollard or a thin railing can vanish without moving global SSIM.
    # Report the most different patch in original screenshot coordinates.
    error = np.abs(a - b).mean(axis=(2, 3))
    row, col = np.unravel_index(error.argmax(), error.shape)
    left = (size[0] - error.shape[1] * 8) // 2
    top = (size[1] - error.shape[0] * 8) // 2
    a, b = a.reshape(-1, 64), b.reshape(-1, 64)
    x, y = a.mean(axis=1), b.mean(axis=1)
    c1, c2 = (.01 * 255) ** 2, (.03 * 255) ** 2
    cov = ((a - x[:, None]) * (b - y[:, None])).mean(axis=1)
    luminance = (2 * x * y + c1) / (x*x + y*y + c1)
    structure = (2 * cov + c2) / (a.var(axis=1) + b.var(axis=1) + c2)
    return dict(ssim_8x8=float((luminance * structure).mean()), mae=float(error.mean()),
                max_block_mae=float(error[row, col]), worst_block_xy=[int(left+8*col), int(top+8*row)],
                mean_reference=float(x.mean()), mean_candidate=float(y.mean()))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--minimum", type=float, default=.98)
    parser.add_argument("--max-block-mae", type=float, help="Optional same-pose 8x8 luma error limit")
    args = parser.parse_args()
    result = compare(args.reference, args.candidate)
    print(json.dumps(result, indent=2))
    raise SystemExit(int(result["ssim_8x8"] < args.minimum or
                         (args.max_block_mae is not None and result["max_block_mae"] > args.max_block_mae)))
