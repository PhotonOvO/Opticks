"""Continuous skinned, rigid, deforming and emissive page updates vs separately baked glTF."""
import argparse
import math
import os
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, box, camera, save
from frontier_geometry import command
from frontier_materials import texture
from frontier_cache import cache_log
from frontier_wavefront import lines
from frontier_lab import Lab, require, heatmap, compare_views


def view(t):
    return camera((.7 + .55*t, .24 - .25*t, 6), (0, 0, .1))


def motion(t):
    return dict(camera=view(t),
                rotations=[dict(node=3, xyzw=[0, math.sin(.24*t), 0, math.cos(.24*t)]),
                           dict(node=4, xyzw=[0, 0, math.sin(.6*t), math.cos(.6*t)])],
                translations=[dict(node=3, xyz=[-1.83, .1+.38*t, 1]),
                              dict(node=5, xyz=[1.14+.42*t, 1.25-.5*t, .6])],
                deformations=[dict(node=6, stretch=[1+.46*t, 1-.35*t, 1+.31*t])])


def transform(x=0, y=0, z=0, yaw=0, roll=0):
    a, b = math.cos(yaw), math.sin(yaw)
    c, d = math.cos(roll), math.sin(roll)
    return np.array([[a*c, -a*d, b, x], [d, c, 0, y], [-b*c, b*d, a, z], [0, 0, 0, 1]])


def rig(root, name, baked=None, sun=False):
    """Node 2 has two skinned primitives. Parent 3 and child 4 have different bind frames."""
    s = Scene(root, name)
    s.add(s.material((.93,)*3, .045, 1), (0, 0, -.8), (10, 6, .08))
    rigged = s.node(name="arm", mesh=len(s.doc["meshes"]))
    prims = []
    s.doc["meshes"].append(dict(primitives=prims))
    t = 0 if baked is None else baked
    root_bind = transform(-1.83, .1, 1)
    tip_bind = transform(.72)
    parent = transform(-1.83, .1+.38*t, 1, yaw=.48*t)
    child = parent @ transform(.72, roll=1.2*t)
    inverse = np.linalg.inv(np.stack([root_bind, root_bind @ tip_bind]))
    if baked is None:
        # Deliberately store the child first in the palette, unlike traversal order.
        s.node(name="shoulder", translation=root_bind[:3, 3].tolist(), children=[4])
        s.node(name="wrist", translation=tip_bind[:3, 3].tolist())
        s.doc["scenes"][0]["nodes"].pop()
        accessor = s.accessor(inverse[::-1].transpose(0, 2, 1).reshape(-1, 16).astype("<f4"))
        s.doc["accessors"][accessor]["type"] = "MAT4"
        s.doc["skins"] = [dict(joints=[4, 3], skeleton=3, inverseBindMatrices=accessor)]
        s.doc["nodes"][rigged]["skin"] = 0
    normal_map = texture(s, "normal", [173, 181, 240, 255])
    for j, color in enumerate(((.05, .65, .96), (.95, .26, .07))):
        # Thin segmented bar with deliberately unequal weights shared over two sets.
        vertices, triangles = box()
        positions, normals, indices = [], [], []
        for segment in range(6):
            indices.extend(len(positions)+i for i in triangles)
            v = np.array(vertices)
            positions.extend(v[:, :3]*[.31, .31, .42] + [-2.01+.315*segment, -.11+.42*j, 1])
            normals.extend(v[:, 3:6])
        x = np.asarray(positions)
        n = np.asarray(normals)
        weight = np.clip(np.rint(255*(x[:, 0]+1.76)/1.22), 0, 255).astype(np.uint8)
        uv = np.tile(np.array(vertices, dtype="<f4")[:, 6:8], (6, 1))
        attrs = dict(TEXCOORD_0=s.accessor(uv))
        if baked is None:
            if j == 0:
                joints = np.zeros((len(x), 4), dtype="<u2")
                joints[:, 1] = 1
                weights = np.zeros((len(x), 4), dtype=np.uint8)
                weights[:, 0], weights[:, 1] = weight, 255-weight
                idx = attrs["JOINTS_0"] = s.accessor(joints)
                s.doc["accessors"][idx]["componentType"] = 5123
                idx = attrs["WEIGHTS_0"] = s.accessor(weights)
                s.doc["accessors"][idx].update(componentType=5121, normalized=True)
            else:
                for k, amount in enumerate((weight, 255-weight)):
                    joints = np.zeros((len(x), 4), dtype=np.uint8)
                    joints[:, 0] = k
                    weights = np.zeros((len(x), 4), dtype="<f4")
                    weights[:, 0] = amount/255
                    idx = attrs[f"JOINTS_{k}"] = s.accessor(joints)
                    s.doc["accessors"][idx]["componentType"] = 5121
                    attrs[f"WEIGHTS_{k}"] = s.accessor(weights)
        else:
            # Independent float64 bake. No rig, runtime edits or pages in the oracle.
            f = weight[:, None, None].astype(float)/255
            blend = f*(child @ inverse[1]) + (1-f)*(parent @ inverse[0])
            linear = blend[:, :3, :3]
            x = (linear @ x[:, :, None]).squeeze(2)+blend[:, :3, 3]
            n = (np.linalg.inv(linear).transpose(0, 2, 1) @ n[:, :, None]).squeeze(2)
            n /= np.linalg.norm(n, axis=1, keepdims=True)
        attrs.update(POSITION=s.accessor(x.astype("<f4")), NORMAL=s.accessor(n.astype("<f4")))
        prims.append(dict(attributes=attrs, indices=s.accessor(np.asarray(indices, dtype="<u4")),
                          material=s.material(color, .84, normalTexture=normal_map)))
    s.add(s.material((.55, .17, .85)), (1.14+.42*t, 1.25-.5*t, .6), (.89, .75, .4))
    s.add(s.material((.53, .85, .1), normalTexture=normal_map), (1.06, -.76, .84),
          np.array([.79, 1.08, .45])*[1+.46*t, 1-.35*t, 1+.31*t])
    s.add(s.material((.85, .08, .02), emit=(1, .5, .05)), (2.47, -.3, 1.6), (.52, .76, .44))
    s.add(s.material((.63,)*3, .92), (0, -2, .5), (10, .11, 6))
    matte = s.material((.55, .53, .44), .96)
    for sign in (-1, 1):
        s.add(matte, (sign*4.6, .5, 1.6), (.1, 5, 4.8))
    s.add(matte, (0, 2.85, 1.6), (9.2, .1, 4.8))
    if sun:
        lights = "KHR_lights_punctual"
        s.doc.update(extensionsUsed=[lights], extensions={lights: dict(lights=[
            dict(type="directional", intensity=4*683., color=[1, .93, .86])])})
        s.node(name="sun", rotation=[-math.sin(.28), 0, 0, math.cos(.28)],
               extensions={lights:dict(light=0)})
    s.finish("Skin, rigid and stretch silhouettes against a mirror")
    return root / (name+".gltf")


def trajectory():
    start = dict(camera=view(0))
    stop = dict(camera=view(1))
    seq = [start]*10 + [motion(i/8) for i in range(1, 9)] + [stop]*4
    # Only the reflected light moves from frame 22. Deforming the emitter
    # changes its projected extent without any change to the mirror.
    for i in range(6):
        seq.append(dict(stop, translations=[dict(node=7, xyz=[2.47-.23*i, -.5, 1.8])],
                        deformations=[dict(node=7, stretch=[1+.08*i, .9, 1])]))
    seq += [stop]*4
    for i in range(2):
        seq += [dict(stop, materials=[dict(material=5, emissive=[i, .7*i, .04*i])])] + [stop]*3
    # Two equally radiant boxes with independently changing area.
    seq += [dict(stop, materials=[dict(material=4, emissive=[1, .7, .04])])]
    for t in (.1, .5, .75, 1):
        seq.append(dict(stop, deformations=[dict(node=6, stretch=motion(t)["deformations"][0]["stretch"])]))
    return seq + [stop]*3


def check_scene(frames, trace):
    counters = []
    for i, (_, info) in enumerate(frames):
        s = info["stream"]
        expected = 2 if i == 0 or 10 <= i < 18 else 0
        require(info["skinned_primitives"] == expected, f"wrong skeleton update {i}")
        require(s["shadow_triangles"] == s["triangles"] and s["selected"] == 14 and
                s["promotions"] == 2+(i >= 10)+(i >= 22), f"incomplete cut at {i}")
        if not trace:
            continue
        r = s["rt"]
        require(s["pose"] == r["pose"] and r["pages"] == s["pages"] and
                r["triangles"] == s["triangles"] and r["failures"] == 0, f"torn pose at {i}")
        require(r["builds"] == 14+(i >= 10)+(i >= 22) and r["detached"] == r["publishes"]-1 and
                r["publishes"] == 1+(i >= 10)+(i >= 22), f"unexpected rebuild at {i}")
        if 10 <= i < 18:
            require(r["last_refit"] == 7 and r["last_affected"] == 8 and
                    r["blas_refits"] == (i-9)*7 and not r["emitter_changed"], "missing selective refit")
            # Include the old and new rigid box in the swept dirty volume.
            lo, hi = np.array(r["bounds"])
            for j in (i-1, i):
                center = np.array(motion((j-9)/8)["translations"][1]["xyz"])
                half = np.array([.89, .75, .4])*.5
                require(np.all(lo <= center-half+1e-5) and np.all(hi >= center+half-1e-5),
                        f"lost old or new receiver bounds {i}")
        require(r["emitters"] == (0 if 32 <= i < 36 else 2 if i >= 40 else 1), "stale emitters")
        if 41 <= i <= 44:
            t = (.1, .5, .75, 1)[i-41]
            def area(extent):
                x, y, z = extent
                return 2*(x*y+y*z+z*x)
            a = area(np.array([.79, 1.08, .45])*motion(t)["deformations"][0]["stretch"])
            b = area([.52*1.4, .76*.9, .44])
            lights = r["emitter_distribution"]
            require(lights[-1]["cdf"] == 1 and all(l["triangles"] == 12 for l in lights) and
                    abs(next(l["probability"] for l in lights if l["draw"] == 4) - a/(a+b)) < 1e-5,
                    f"stale emitter area distribution at {i}")
        counters.append({k: v for k, v in r.items() if k not in ("source_page", "pages", "build_counts")})
    if trace:
        require(r["retired"] == r["detached"] and r["material_patches"] == 3 and
                r["refits"] == 18 and s["settles"] == 7, "leaked version or redundant settle")
    return counters



def changing_cut(lab):
    from frontier_lod import Directory, lit_patches
    model = lit_patches(lab.scenes)
    data, meta = lab.root/"terrain.fvg", lab.root/"terrain.fscene"
    command(lab.viewer, model, "--build-geometry", data, "--scene-data", meta)
    layout = Directory(data)
    exact = [i for i in layout.leaves if layout.pages[i][3] == 0]
    seq = [dict(camera=camera((0, 0, 6)))]*25
    for j in range(72):
        t = math.sin((j+1)*math.pi/36)
        seq.append(dict(camera=camera((.3*t, 0, 6*(4**t))),
                        translations=[dict(node=2, xyz=[1+.4*t, -1, .1])],
                        deformations=[dict(node=1, stretch=[1.35+.6*t, 1, .9])]))
    seq += [seq[0]]*32
    result = {}
    for mode in ("PathTracing", "HybridRT"):
        params = dict(pt_aov="Albedo", pt_samples=1) if mode == "PathTracing" else dict(
            rt_view="Albedo", rt_frames=1, rt_denoise=0, rt_cache=1, rt_samples=1)
        frames = lab.run(model.stem, "travel-"+mode, mode, sequence=seq, geometry=(meta, data),
                         geometry_cut="stream", vg_lod_px=6, **params)
        changes = []
        for i, (image, info) in enumerate(frames):
            s = info["stream"]
            r = s["rt"]
            layout.coverage(s)
            require(s["pages"] == r["pages"] and s["pose"] == r["pose"] and not r["failures"]
                    and np.max(image) > .1, f"lost synchronized cut at {i}")
            if i < 25:
                continue
            require(layout.detail(s["pages"], 0) == 8192 and set(exact).issubset(s["pages"]),
                    "deforming cluster was simplified")
            if i < 97:
                require(r["refits"] == i-24 and r["last_refit"] == len(exact)
                        and 0 < r["last_affected"] < r["active"], f"refit coverage {i}")
                if s["version"] != frames[i-1][1]["stream"]["version"]:
                    changes.append(i)
            require(max(r["build_counts"][j] for j in exact) <= 2, "repeated dynamic BLAS builds")
        require(len(changes) >= 5 and not r["pending"] and r["refits"] == 72
                and r["retired"] == r["detached"] and s["settles"] == 1, "no concurrent LOD changes")
        require(all(np.array_equal(image, x) for x, _ in frames[-6:]), "moving scene not settled")
        result[mode] = dict(changes=changes, refits=r["refits"], blas_refits=r["blas_refits"],
                            frames=len(frames), builds=r["builds"], retired=r["retired"])
    return result


def run(viewer, root):
    os.environ["MGIP_FRONTIER_STREAM_TRACE"] = "1"
    fixtures = root/"fixtures"
    fixtures.mkdir(parents=True, exist_ok=True)
    lab = Lab(viewer, root, (241, 137), fixtures)
    scene = rig(fixtures, "arm")
    meta, data = root/"arm.fscene", root/"arm.fvg"
    report = dict(archive=command(lab.viewer, scene, "--build-geometry", data, "--scene-data", meta),
                  comparisons={}, counters={}, reflections={})
    lit = rig(fixtures, "arm-sun", sun=True)
    sun_meta, sun_data = root/"sun.fscene", root/"sun.fvg"
    command(lab.viewer, lit, "--build-geometry", sun_data, "--scene-data", sun_meta)
    seq = trajectory()
    # Bake identical absolute poses in separate source documents. Test in
    # flight and on the first settled frame, never only the end of a shot.
    stops = (9, 10, 13, 15, 17, 18)
    for i in stops:
        for sun in (False, True):
            rig(fixtures, f"static{i}-{int(sun)}", min(1, (i-9)/8), sun)

    def store():
        save(root/"motion.json", report)

    def render(mode, channel, name=None, **opts):
        name = name or mode+"-"+channel
        cfg = dict(tvb2=int(mode != "PathTracing"), atlas=1, frustum=1, occlusion=1, taa=0, pt_sky=0)
        if mode == "DiagnosticRaster":
            cfg.update(debug_view=channel)
        elif mode == "PathTracing":
            cfg.update(pt_aov=channel, pt_samples=1)
        else:
            cfg.update(rt_frames=1, rt_samples=1, rt_view=channel, rt_denoise=0, rt_restir=0)
        cfg.update(opts)
        sun = channel == "Shaded"
        pair = (sun_meta, sun_data) if sun else (meta, data)
        frames = lab.run("arm", name, mode, sequence=seq, geometry=pair,
                         geometry_cut="stream", vg_lod_px=6, **cfg)
        report["counters"][name] = check_scene(frames, mode != "DiagnosticRaster")
        store()
        if channel not in ("Albedo", "Normal", "Shaded", "Depth"):
            return frames
        metrics = report["comparisons"][name] = []
        for i in stops:
            (ref, info), = lab.run(f"static{i}-{int(sun)}", f"{name}-source{i}", mode,
                                   sequence=[dict(camera=seq[i]["camera"])], **cfg)
            image, live = frames[i]
            if mode != "DiagnosticRaster":
                compare_views(live, info)
            err = heatmap(root, name+f"-{i}", image, ref)
            mask = np.abs(ref-image).max(-1) > .1
            err.update(frame=i, above_point_one=int(mask.sum()),
                       worst=float(np.abs(ref-image).max()))
            metrics.append(err)
            store()
            require(image.std() > .01 and err["mae"] <= (.03 if channel == "Shaded" else .002)
                    and mask.mean() <= (.05 if channel == "Shaded" else .0005),
                    f"stale {name} frame {i} MAE {err['mae']}, {mask.sum()} bad pixels")
        if channel != "Shaded":
            require(np.array_equal(frames[17][0], frames[18][0]), name+" trailing motion")
        return frames

    hybrid, raster, pt = "HybridRT", "DiagnosticRaster", "PathTracing"
    albedo = render(hybrid, "Albedo")
    for mode in (hybrid, pt, raster):
        if mode != hybrid:
            render(mode, "Albedo")
        render(mode, "Normal")
    render(pt, "Depth")
    render(hybrid, "Depth")
    render(hybrid, "Normal", "hardware", tvb2=0)
    render(hybrid, "Normal", "bins", vb_materials=1)
    shaded = render(raster, "Shaded")
    hw = render(raster, "Shaded", "shadow-hw", tvb2=0, atlas=0)
    unshadowed = render(raster, "Shaded", "shadow-off", shadow=0)
    report["shadow_contribution"] = [int((np.abs(x[0]-y[0]).max(-1) > .025).sum())
                                    for x, y in zip(shaded, unshadowed)]
    store()
    require(min(report["shadow_contribution"][10:18]) >= 100, "weak or absent directional shadows")
    report["shadow_pair"] = [float(np.abs(x[0]-y[0]).mean()) for x, y in zip(shaded, hw)]
    require(max(report["shadow_pair"]) < .03, "stale shadow layer")
    emission = render(hybrid, "Emission")
    reference = render(pt, "Emission")
    for i, ((a, _), (b, _)) in enumerate(zip(emission, reference)):
        require(np.abs(a-b).mean() < .002 and (np.max(a) == 0) == (32 <= i < 36),
                f"emission visibility {i}")
    raw = render(hybrid, "Noisy", "cache", rt_samples=4, rt_cache=1, rt_cache_slots=32768)
    log = (root/"cache/render.log").read_text()
    updates = lines(log, "FrontierCacheUpdate")
    records = cache_log(lab, "cache")
    report["cache"] = dict(records=records, updates=updates)
    store()
    require(len(records) == len(seq) == len(updates), "missing cache records")
    for i in range(10, 18):
        require(updates[i]["mode"] == "local" and updates[i]["emitter"] == "0" and
                records[i]["dirty"] > 0 and records[i]["retained"] > 0, f"non-local edit {i}")
    require(sum(bool(records[i]["hits"]) for i in range(10, 18)) >= 6, "no live cache reuse")
    for i in [*range(22, 28), 32, 36, *range(40, 45)]:
        require(updates[i]["mode"] == "reset" and updates[i]["emitter"] == "1"
                and records[i]["hits"] == 0, f"stale light after edit {i}")
    require(all((np.max(image) == 0) == (32 <= i < 36) for i, (image, _) in enumerate(raw)),
            "light leak or missing illumination")

    for queue in (0, 1):
        name = "mirror"+str(queue)
        refl = render(hybrid, "ReflectionMotion", name, rt_wavefront=queue)
        metrics = report["reflections"][name] = []
        for i in range(23, 28):
            mask = np.linalg.norm(albedo[i][0]-.93, axis=2) < .01
            mv = refl[i][0][mask, :2]
            reflected = mv[np.abs(mv[:, 0]) > .001]
            # Project the center of the virtual emitter through the
            # previous camera. Its surface is behind the mirror at z=-.76.
            info = refl[i][1]
            projection = np.array(info["projection_column_major"]).reshape(4, 4).T
            matrix = projection @ np.linalg.inv(np.array(view(1)).reshape(4, 4).T)
            def projected(j):
                v = matrix @ [2.47-.23*(j-22), -.5, 2*(-.76)-1.8, 1]
                return .5*v[0]/v[3]
            expected = projected(i-1) - projected(i)
            require(len(reflected) >= 20, f"missing reflected motion {i}")
            median = np.median(reflected, axis=0)
            metrics.append(dict(frame=i, pixels=len(reflected), expected=expected, median=median.tolist()))
            store()
            require(np.max(np.abs(median-[expected, 0])) < .003 and (reflected[:, 0] > 0).mean() > .95,
                    f"mirror moved in the wrong direction {i}")
        for i in (9, 18, 21, 28, 31):
            require(np.abs(refl[i][0]).max() < .0001, f"motion did not settle {i}")
    store()
    report["travel"] = changing_cut(lab)
    store()
    print("motion", len(report["counters"])*len(seq), "stream frames", len(stops), "poses", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("root", type=Path)
    args = parser.parse_args()
    run(args.viewer, args.root)
