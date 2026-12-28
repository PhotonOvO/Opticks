"""Diffuse transport and directional visibility for the Frontier static volume."""
import numpy as np
from PIL import Image


def normalize(v):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)


def dot(a, b):
    return np.einsum("ij,ij->i", a, b)


def sphere_directions(count):
    i = np.arange(count)
    y = (i + 0.5) * (2.0 / count) - 1
    r = np.sqrt(1 - y * y)
    phi = i * 2.399963229728653
    return np.stack([r * np.cos(phi), y, r * np.sin(phi)], axis=1).astype("f")


class DiffuseMaterials:
    def __init__(self, scene, *, emission=False):
        self.scene = scene
        self.factors, self.maps = [], {}
        for mid, mat in enumerate(scene.doc["materials"]):
            spec = mat.get("extensions", {}).get("KHR_materials_pbrSpecularGlossiness")
            pbr = mat.get("pbrMetallicRoughness", {})
            if emission:
                tex = mat.get("emissiveTexture")
                color = np.array(mat.get("emissiveFactor", [0] * 3), dtype="f")
                ext = mat.get("extensions", {}).get("KHR_materials_emissive_strength", {})
                color *= ext.get("emissiveStrength", 1.0)
            elif spec is not None:
                tex = spec.get("diffuseTexture")
                color = np.array(spec.get("diffuseFactor", [1] * 4)[:3], dtype="f")
                color *= 1.0 - np.max(spec.get("specularFactor", [1] * 3))
            else:
                tex = pbr.get("baseColorTexture")
                color = np.array(pbr.get("baseColorFactor", [1] * 4)[:3], dtype="f")
                color *= 0.96 * (1.0 - pbr.get("metallicFactor", 1))
            if not emission:
                glass = mat.get("extensions", {}).get("KHR_materials_transmission", {})
                color *= 1.0 - np.clip(glass.get("transmissionFactor", 0.0), 0.0, 1.0)
            self.factors.append(color)
            if tex is not None:
                index = scene.doc["textures"][tex["index"]]["source"]
                path = scene.external(scene.doc["images"][index]["uri"])
                with Image.open(path) as image:
                    # Low-frequency irradiance only needs a coarse material mip.
                    image.thumbnail((128, 128), resample=Image.Resampling.BOX)
                    encoded = np.asarray(image.convert("RGB"), dtype="f") / 255.0
                self.maps[mid] = np.where(encoded < 0.04045, encoded / 12.92,
                                          ((encoded + 0.055) / 1.055) ** 2.4)
        self.factors = np.asarray(self.factors, dtype="f")

    def albedo(self, ids, bary):
        mids = self.scene.materials[ids]
        result = self.factors[mids]
        a, b, c = self.scene.uvs[ids].transpose(1, 0, 2)
        uv = (a + (b - a) * bary[:, :1] + (c - a) * bary[:, 1:]) % 1.0
        order = np.argsort(mids, kind="stable")
        groups, starts = np.unique(mids[order], return_index=True)
        for mid, indices in zip(groups, np.split(order, starts[1:])):
            if mid in self.maps:
                tex = self.maps[mid]
                x, y = (uv[indices] * tex.shape[1::-1]).astype(int).T
                result[indices] *= tex[y % tex.shape[0], x % tex.shape[1]]
        return result


def local_radiance(scene, positions, normals):
    """Outgoing diffuse signal for unit albedo, using the West light units."""
    result = np.zeros_like(positions)
    for light, position, axis in scene.lights:
        radius = light["range"]
        delta = position - positions
        r2 = dot(delta, delta)
        cos = dot(normals, delta)
        indices = np.flatnonzero((r2 < radius * radius) & (cos > 0) & (r2 > 1e-5))
        if not len(indices):
            continue
        distance = np.sqrt(r2[indices])
        directions = delta[indices] / distance[:, None]
        power = light.get("intensity", 1.0)
        extras = light.get("extras", {})
        if (extras.get("photometricCorrection") == "local radiometric intensity * 683 lm/W / coordinateScale^2"
                and extras.get("targetCoordinateScale") == 1.0):
            power /= 683.0
        weight = power * cos[indices] / (np.pi * distance * np.maximum(r2[indices], 0.01))
        weight *= (1 - (distance / radius) ** 4) ** 2
        if light["type"] == "spot":
            spot = light.get("spot", {})
            low = np.cos(spot.get("outerConeAngle", np.pi / 4))
            high = np.cos(spot.get("innerConeAngle", 0))
            t = np.clip((-directions @ axis - low) / max(high - low, 1e-6), 0, 1)
            weight *= t * t * (3 - 2 * t)
        keep = weight > 1e-6
        if not keep.any():
            continue
        indices = indices[keep]
        hit = scene.trace(positions[indices], directions[keep])
        visible = hit >= distance[keep] - scene.light_endpoint
        result[indices[visible]] += (weight[keep][visible, None] *
                                     np.asarray(light.get("color", [1, 1, 1]), dtype="f"))
    return result


def integrate(scene, materials, origins, rays, rng, *, emitters=None):
    # The output is incident radiance. Cosine-hemisphere sampling cancels
    # the diffuse BRDF's cosine/pi at the second bounce.
    sky = np.zeros_like(rays)
    sun = np.zeros_like(rays)
    local = np.zeros_like(rays)
    active = np.arange(len(rays))
    weight = np.ones_like(rays)
    for bounce in range(3):
        depth, ids, bary = scene.trace(origins, rays, surface=True)
        if bounce == 0:
            distances = depth if emitters is not None else np.minimum(depth, 6.0)
            if emitters is not None:
                first = ids >= 0
                local[first] = emitters.albedo(ids[first], bary[first])
        hit = ids >= 0
        sky[active[~hit]] = weight[~hit]
        if bounce == 2 or not hit.any():
            break
        active = active[hit]
        a, b, c = scene.triangles[ids[hit]].transpose(1, 0, 2)
        normal = normalize(np.cross(b - a, c - a))
        normal[dot(normal, rays[hit]) > 0] *= -1
        origins = origins[hit] + rays[hit] * depth[hit, None] + normal * 0.004
        weight = weight[hit] * materials.albedo(ids[hit], bary[hit])
        cosine = normal @ scene.sun
        lit = cosine > 0
        if lit.any():
            to_sun = np.broadcast_to(scene.sun, (lit.sum(), 3))
            visible = scene.trace(origins[lit], to_sun) >= 128
            sun[active[lit]] += weight[lit] * (cosine[lit] * visible / np.pi)[:, None]
        local[active] += weight * local_radiance(scene, origins, normal)
        rays = normalize(normal + normalize(rng.standard_normal(normal.shape, dtype="f")))
    return distances, sky, sun, local


def bake(scene, origin, spacing, samples, depth_directions):
    if scene.sun is None or not np.isfinite(spacing) or spacing <= 0 or not np.isfinite(origin).all():
        raise ValueError("A sun, finite volume origin and positive spacing are required")
    # 32 x 16 x 32 probes. One 8 x 8 tile per probe, row-major (X fastest).
    origin = np.asarray(origin, dtype="f")
    z, y, x = np.mgrid[:32, :16, :32]
    centers = origin + np.stack([x, y, z], axis=-1).reshape(-1, 3).astype("f") * spacing
    tiles = np.zeros((len(centers), 64, 3), dtype="f")
    rng = np.random.default_rng(2026)
    rays = sphere_directions(samples)
    # Six hemispheres in +X +Y +Z -X -Y -Z order, normalized to E / pi.
    weight = np.maximum(np.concatenate([rays, -rays], axis=1).T, 0)
    weight /= weight.sum(axis=1, keepdims=True)
    moments = np.maximum(depth_directions @ rays.T, 0) ** 24
    moments /= moments.sum(axis=1, keepdims=True)
    materials = DiffuseMaterials(scene)
    batch = max(1, 65536 // samples)
    for start in range(0, len(centers), batch):
        points = centers[start:start + batch]
        out = tiles[start:start + len(points)]
        d, sky, sun, local = integrate(scene, materials, np.repeat(points, samples, axis=0),
                                       np.tile(rays, (len(points), 1)), rng)
        d = d.reshape(len(points), samples)
        out[:, :36, 0] = d @ moments.T
        out[:, :36, 1] = (d * d) @ moments.T
        for slot, signal in ((36, sky), (42, sun), (48, local)):
            out[:, slot:slot + 6] = weight @ signal.reshape(len(points), samples, 3)
        if start % 2048 == 0:
            print(f"Irradiance {start + len(points)}/{len(centers)}", flush=True)
    tiles[0, 60] = np.maximum(origin, 0)
    tiles[0, 61] = np.maximum(-origin, 0)
    tiles[0, 62] = scene.sun * 0.5 + 0.5
    tiles[0, 63] = (1, spacing, samples)
    return tiles.reshape(128, 128, 8, 8, 3).transpose(0, 2, 1, 3, 4).reshape(1024, 1024, 3)
