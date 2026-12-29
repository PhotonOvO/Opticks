"""Compare identical surface points in reference PT, hardware, VB2 and compact VB2."""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image

from frontier_fixtures import Scene, box, save
from frontier_lab import Lab, compare_views, heatmap, require

CHANNELS = ("Depth", "Albedo", "Metallic", "Roughness", "Emission", "Normal", "Transmission", "F0")
PATHS = {"pt": {}, "hw": dict(tvb2=0), "vb": dict(tvb2=1), "bins": dict(tvb2=1, vb_materials=1)}


def texture(f, name, color):
    data = np.asarray(color, np.uint8)
    if data.ndim == 1:
        data = np.tile(data, (8, 8, 1))
    name = f.name + "_" + name + ".png"
    Image.fromarray(data).save(f.root / name)
    index = len(f.doc.setdefault("images", []))
    f.doc["images"].append(dict(uri=name))
    f.doc.setdefault("textures", []).append(dict(source=index))
    return dict(index=index)


def panel(f, mat, x, y, back=False, mirrored=False, z=0, repeat=1):
    geom = ("rear" if back else "front")+str(repeat)
    if geom not in f.geometry:
        vertices = np.array(box()[0][-4:], dtype="<f4")
        vertices[:, 2] = 0
        vertices[:, 5] = -1 if back else 1
        vertices[:, 6:] *= repeat
        tangent = np.tile(np.array([1, 0, 0, 1 if back else -1], dtype="<f4"), (4, 1))
        attrs = dict(POSITION=f.accessor(vertices[:, :3]), NORMAL=f.accessor(vertices[:, 3:6]),
                     TEXCOORD_0=f.accessor(vertices[:, 6:]), TANGENT=f.accessor(tangent))
        idx = np.array([0, 1, 2, 0, 2, 3], dtype="<u4")
        f.geometry[geom] = dict(attributes=attrs, indices=f.accessor(idx[::-1] if back else idx))
    return f.add(mat, (x, y, z), (-1.4 if mirrored else 1.4, 1.4, 1), geom)


def make(root):
    sg = "KHR_materials_pbrSpecularGlossiness"
    gloss = dict(diffuseFactor=[.25, .44, .64, 1], specularFactor=[.36, .16, .04], glossinessFactor=.75)
    f = Scene(root, "plain")
    panel(f, f.material(extensions={sg: gloss}), 0, 0)
    f.finish("SG factors without any bound texture")
    f = Scene(root, "degenerate")
    tilt = texture(f, "unusable", [172, 177, 244, 255])
    panel(f, f.material(normalTexture=tilt), 0, 0, repeat=0)
    del f.geometry["front0"]["attributes"]["TANGENT"]
    f.finish("Zero UV area. Keep the unperturbed normal.")
    f = Scene(root, "surfaces")
    def pbr(material, **maps):
        f.doc["materials"][material]["pbrMetallicRoughness"].update(maps)
        return material
    base = texture(f, "base", [128, 64, 198, 255])
    mr = texture(f, "mr", [255, 128, 64, 255])
    normal = dict(**texture(f, "tilt", [196, 148, 232, 255]), scale=.65)
    panel(f, pbr(f.material((.8, .8, .9), .8, .6), baseColorTexture=base, metallicRoughnessTexture=mr), -3.2, .95)
    gloss = dict(**gloss, specularGlossinessTexture=texture(f, "spec", [212, 135, 232, 160]))
    panel(f, f.material(extensions={sg: gloss}), -1.6, .95)
    panel(f, f.material(emit=(.4, .6, .3), emissiveTexture=base), 0, .95)
    panel(f, f.material(extensions={"KHR_materials_transmission": dict(transmissionFactor=.7)}), 1.6, .95)
    cutout = np.full((16, 16, 4), 255, np.uint8)
    cutout[:, :8, 3] = 0
    panel(f, pbr(f.material((.9, .2, .4), alphaMode="MASK", alphaCutoff=.5),
                 baseColorTexture=texture(f, "cutout", cutout)), 3.2, .95)
    m = f.material((.1, .3, .5), normalTexture=normal, doubleSided=True)
    panel(f, m, -3.2, -.95)
    panel(f, m, -1.6, -.95, back=True)
    panel(f, m, 0, -.95, mirrored=True)
    f.add(f.material(rough=.5, metal=.6), (1.6, -.95, 0), (.54, .74, .32), "sphere")
    y, x = np.indices((256, 256))
    check = np.repeat((((x+y) & 1)*255)[:, :, None], 3, axis=2)
    panel(f, pbr(f.material((1, 1, 1)), baseColorTexture=texture(f, "minification", check)), 3.2, -.95, repeat=2)
    f.finish("MR, SG, emission, transmission, mask, tangent frame variants, ellipsoid, minification")


def sample(a, x, y):
    h,w = a.shape[:2]
    k = h / (12*np.tan(np.pi/8))
    i, j = round((h-1)/2-k*y), round((w-1)/2+k*x)
    return np.median(a[i-2:i+3, j-2:j+3], axis=(0, 1))


def srgb(*values):
    return ((np.array(values)/255+.055)/1.055)**2.4


def capture(lab, scene, channels, paths=PATHS):
    report, outputs = {}, {}
    expected = None
    for path, opts in paths.items():
        images = outputs[path] = {}
        for channel in channels:
            name = "-".join((scene, path, channel))
            if path == "pt":
                frame = lab.run(scene, name, mode="PathTracing", pt_aov=channel, pt_samples=1)
            else:
                frame = lab.run(scene, name, rt_view=channel, rt_frames=1, rt_samples=1, **opts)
            images[channel], meta = frame
            if expected is None:
                expected = meta
            compare_views(meta, expected)
            if path != "pt":
                report[name] = heatmap(lab.root, name, images[channel], outputs["pt"][channel])
        save(lab.root / (scene+".json"), report)
    return outputs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root", type=Path)
    args = parser.parse_args()
    lab = Lab(args.viewer, args.root, (321, 181))
    make(lab.scenes)
    images = capture(lab, "surfaces", CHANNELS)
    # Both public interfaces must address the same unfiltered primary data.
    # Include rt_view 17..22, previously overlapping the Bistro AOV range.
    aliases = {}
    for path in ("hw", "vb", "bins"):
        for channel in CHANNELS:
            name = f"shared-{path}-{channel}"
            shared, meta = lab.run("surfaces", name, rt_frames=1, rt_samples=1,
                                   frontier_aov="ViewDepth" if channel == "Depth" else channel,
                                   rt_upscale=1, **PATHS[path])
            aliases[name] = bool(np.array_equal(shared, images[path][channel]))
            save(args.root / "channel-agreement.json", aliases)
            require(aliases[name], name + " disagrees with rt_view")
    no_maps = capture(lab, "plain", ["Roughness", "F0"])
    degenerate = capture(lab, "degenerate", ["Normal"])
    failures = []
    samples = {}
    def check(path, name, a, expected, tolerance):
        err = float(np.max(np.abs(a-expected)))
        samples[path+"-"+name] = dict(value=np.asarray(a).tolist(), max_error=err, limit=tolerance)
        if err > tolerance:
            failures.append((path, name, err))
    for path, img in images.items():
        def point(name, channel, x, y, expected, tol=.005):
            check(path, name, sample(img[channel], x, y), expected, tol)
        point("linear", "Albedo", -3.2, .95, srgb(128,64,198)*[.8,.8,.9])
        point("metal", "Metallic", -3.2, .95, .6*64/255)
        point("rough", "Roughness", -3.2, .95, .8*128/255)
        point("gloss", "Roughness", -1.6, .95, 1-.75*160/255)
        point("f0", "F0", -1.6, .95, srgb(212,135,232)*[.36,.16,.04], .022)
        point("emission", "Emission", 0, .95, srgb(128,64,198)*[.4,.6,.3])
        point("glass", "Transmission", 1.6, .95, .7)
        point("cut", "Depth", 2.9, .95, 0)
        point("keep", "Depth", 3.5, .95, 6, .015)
        xy = (np.array([196.,148.])/255*2-1)*.65
        n = np.array([xy[0], -xy[1], np.sqrt(1-xy@xy)])
        for i, sign in enumerate([[1,1,1],[-1,-1,1],[-1,1,1]]):
            point("frame"+str(i), "Normal", i*1.6-3.2, -.95, (1+n*sign)/2, .012)
        point("filtered", "Albedo", 3.2, -.95, .5, .015)
        check(path, "noTextures", sample(no_maps[path]["Roughness"], 0, 0), .25, .005)
        check(path, "noTexturesF0", sample(no_maps[path]["F0"], 0, 0), [.36,.16,.04], .022)
        check(path, "invalidUV", sample(degenerate[path]["Normal"], 0, 0), [.5,.5,1], .002)
        if path != "pt":
            ref = images["pt"]
            check(path, "coverage", np.mean((img["Depth"]>0)!=(ref["Depth"]>0)), 0, .0005)
            check(path, "normals", np.abs(img["Normal"]-ref["Normal"]).mean(), 0, .001)
    save(args.root / "assertions.json", dict(values=samples, failures=failures))
    require(not failures, str(failures))
    print("Passed", len(samples), "checks for", list(images))


if __name__=="__main__":
    main()
