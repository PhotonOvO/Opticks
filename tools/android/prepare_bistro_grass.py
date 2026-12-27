"""Bake a compact grass layer alongside the unmodified Bistro ML glTF."""
from pathlib import Path
import struct
import sys

import numpy as np
from PIL import Image, ImageDraw

from bake_mobile_lighting import scene_triangles, write_ktx2


PAVING = (
    "Cobblestone_Small_01", "Cobblestone_Big_01", "Pavement_Brick_01",
    "Pavement_Cobblestone_03", "Cobblestone_02_Wet", "Cobblestone_Wet_Leaves",
    "Cobble_01_Leaves", "Pavement_Cobblestone_01",
)
SEED = 72135
TILE = 4
PER_METRE = 4
SIZE = 512


def periodic_noise(rng, frequency):
    # Smooth value noise with wrapped neighbours, never a visible tile edge.
    lattice = rng.standard_normal((frequency, frequency))
    p = np.arange(SIZE) * (frequency/SIZE)
    i = p.astype(int)
    j = (i+1) % frequency
    t = p - i
    weight = t*t*(3-2*t)
    rows = lattice[:, i]*(1-weight) + lattice[:, j]*weight
    return rows[i, :]*(1-weight[:, None]) + rows[j, :]*weight[:, None]


def turf(rng):
    """Periodic ground cover, from broad changes in moisture down to individual leaves."""
    field = sum(periodic_noise(rng, f)*a for f, a in [(6, .20), (13, .26), (33, .37), (74, .31)])
    field += rng.normal(0, .23, field.shape)
    color = [61, 77, 43] + field[..., None] * [17, 14, 5]
    bed = Image.fromarray(np.clip(color, 0, 255).astype("u1"))
    draw = ImageDraw.Draw(bed)
    for i, j, length, tilt, light in rng.random((56000, 5)):
        px, py = int(i*SIZE), int(j*SIZE)
        dx = int((tilt - .5)*10 + field[py, px]*2)
        dy = int(2 + length*7)
        leaf = tuple(np.clip(color[py, px] * (.62 + .95*light) + [6, 3, 0], 0, 255).astype(int))
        xs = [px]
        if not 0 <= px + dx < SIZE:
            xs.append(px + SIZE if dx < 0 else px - SIZE)
        for u in xs:
            for v in ([py, py + SIZE] if py < dy else [py]):
                draw.line((u, v, u+dx, v-dy), fill=leaf)
    return np.asarray(bed.convert("RGBA"))


def blades(rng):
    """Sixteen curved, tapered clumps. Keep each silhouette inside its own atlas cell."""
    cell = SIZE // 2  # 2x supersampling
    atlas = Image.new("RGBA", (4*cell, 4*cell), (73, 98, 40, 0))
    draw = ImageDraw.Draw(atlas)
    for variant in range(16):
        x, y = variant % 4 * cell, variant // 4 * cell
        golden = (variant // 4)*7 + rng.uniform(0, 5)
        for _ in range(36):
            base = rng.uniform(.18, .82)
            bend = rng.uniform(-.26, .26) + (base-.5)*.4
            tip = np.clip(base + bend, .035, .965)
            length = rng.uniform(.43, .97) * (1. - .56*abs(base-.5))
            width = rng.uniform(.007, .019)
            leaf = np.array([76+golden, 105+golden*.23, 52]) * rng.uniform(.69, 1.21)
            if rng.random() < .07:
                leaf = np.array([139, 123, 74])
            last = None
            for step in range(9):
                t = step/8
                u = x + cell*(base + (tip-base)*t*t)
                v = y + cell*(.99 - length*t)
                w = cell*width*(1-t*t)
                edge = [(u-w, v), (u+w, v)]
                if last:
                    rgb = (leaf*(.38 + .79*t) + [11*t, 5*t, 0]).astype(int)
                    draw.polygon([*last, *reversed(edge)], fill=(*rgb, 255))
                last = edge
    return np.asarray(atlas.resize((SIZE, SIZE), Image.Resampling.LANCZOS))


def write_color(path, pixels):
    # RGBA8 sRGB KTX2. Average premultiplied linear light and store straight
    # alpha for the existing masked material pass. Avoid dark texture fringes.
    rgb = pixels[..., :3].astype("f") / 255
    rgb = np.where(rgb <= .04045, rgb/12.92, ((rgb+.055)/1.055)**2.4)
    alpha = pixels[..., 3:].astype("f") / 255
    image = np.concatenate([rgb*alpha, alpha], axis=2)
    mips = []
    while True:
        a = image[..., 3:]
        c = image[..., :3] / np.maximum(a, 1.e-6)
        c = np.where(a > 0, c, [.073, .122, .021])
        c = np.where(c <= .0031308, 12.92*c, 1.055*c**(1/2.4)-.055)
        rgba = np.concatenate([c, a], axis=2)
        mips.append(np.rint(np.clip(rgba, 0, 1)*255).astype("u1").tobytes())
        n = len(image) // 2
        if not n:
            break
        image = image.reshape(n, 2, n, 2, 4).mean(axis=(1, 3))
    dfd = struct.pack("<I2I4B4B8B", 92, 0, (88 << 16) | 2, 1, 1, 2, 0,
                      0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0)
    for i, channel in enumerate((0, 1, 2, 0x1f)):
        dfd += struct.pack("<HBBIII", i*8, 7, channel, 0, 0, 255)
    write_ktx2(path, len(pixels), len(pixels), 43, 1, dfd, mips)


def scatter(triangles, rng):
    """Jitter one sample per world XZ cell, then find the highest paving hit."""
    a, b, c = triangles.astype("d").transpose(1, 0, 2)
    normals = np.cross(b-a, c-a)
    area = np.linalg.norm(normals, axis=1) * .5
    if np.any(normals[:, 1] <= 1.7*area):
        raise ValueError("Paving includes non-walkable faces")
    uv = triangles[..., ::2].astype("d") * PER_METRE
    lo = np.floor(uv.min(axis=1)).astype(int)
    hi = np.ceil(uv.max(axis=1)).astype(int)
    origin = lo.min(axis=0)
    shape = tuple(hi.max(axis=0) - origin)
    grid = np.indices(shape).transpose(1, 2, 0) + origin + rng.uniform(.08, .92, (*shape, 2))
    height = np.full(shape, -np.inf)
    for i, (p, q, r) in enumerate(uv):
        x, z = lo[i] - origin
        u, v = hi[i] - origin
        delta = grid[x:u, z:v] - p
        bary = delta @ np.linalg.inv(np.array([q-p, r-p]))
        s, t = bary[..., 0], bary[..., 1]
        inside = (s >= 0) & (t >= 0) & (s+t <= 1)
        h = a[i, 1] + (b[i, 1]-a[i, 1])*s + (c[i, 1]-a[i, 1])*t
        patch = height[x:u, z:v]
        np.maximum(patch, h, where=inside, out=patch)
    valid = np.isfinite(height)
    x, z = grid[valid].T / PER_METRE
    return np.stack([x, height[valid], z], axis=1), area.sum()


def tufts(roots, rng):
    """World centers, half-width vectors, tip heights and 4x4 atlas indices."""
    n = len(roots)
    theta = rng.uniform(0, 2*np.pi, n)
    width = rng.uniform(.126, .18, n)
    x, z = roots[:, ::2].T
    moisture = .6*np.sin(x*1.31 + np.cos(z*1.57)) + .4*np.cos(.75*x + .68*z + np.sin(2*x))
    rise = rng.uniform(.125, .218, n) + moisture*.031
    column, row = rng.integers(0, 4, (2, n))
    row = np.clip(row - np.rint(moisture*2), 0, 3)
    data = np.empty(n, dtype=[("root", "<f4", 3), ("dx", "<f4"), ("dz", "<f4"),
                              ("height", "<f4"), ("cell", "<u4")])
    data["root"] = roots
    data["dx"], data["dz"] = np.cos(theta)*width, np.sin(theta)*width
    data["height"] = rise
    data["cell"] = row*4 + column
    return data


def bake(path):
    doc, _, triangles, _, mids = scene_triangles(path)
    paving = [i for i, m in enumerate(doc["materials"]) if m.get("name", "").endswith(PAVING)]
    selected = np.isin(mids, paving)
    if not selected.any():
        raise ValueError("No Bistro paving found")
    rng = np.random.default_rng(SEED)
    roots, area = scatter(triangles[selected], rng)
    del triangles
    if not len(roots):
        raise ValueError("No grass samples on paving")
    for name, generate in [("grass-bed.ktx2", turf), ("grass-tuft.ktx2", blades)]:
        write_color(path.parent / name, generate(rng))

    # Leave the original glTF and all its material/mesh IDs untouched.
    cells = np.floor(roots[:, ::2]/TILE).astype(int)
    patches, ids = np.unique(cells, axis=0, return_inverse=True)
    payload = bytearray(struct.pack("<4sIII", b"GRP1", len(paving), len(patches), len(roots)))
    payload.extend(np.asarray(paving, dtype="<u4").tobytes())
    for i in range(len(patches)):
        patch = tufts(roots[ids == i], rng)
        payload.extend(struct.pack("<I", len(patch)))
        payload.extend(patch.tobytes())
    (path.parent / "grass-patches.bin").write_bytes(payload)
    print(f"Grass: {len(paving)} materials, {selected.sum()} faces, {area:.2f} m2, "
          f"{len(roots)} tufts, {len(patches)} patches, {len(payload)} bytes")


if __name__ == "__main__":
    bake(Path(sys.argv[1]))
