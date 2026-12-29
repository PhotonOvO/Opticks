"""Force both tile overflow and alpha coverage in the Metal VB2 split."""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, compare_views, heatmap, require
from frontier_materials import panel, texture
from frontier_wavefront import lines

LAYERS = 1073
FRAMES = 4


def fixture(root, name, layers):
    f = Scene(root, name)
    behind = f.material((0, 0, 1))
    opaque = f.material((1, 0, 0))
    cutout = f.material((0, 1, 0), alphaMode="MASK", alphaCutoff=.5)
    alpha = np.full((128, 128, 4), 255, np.uint8)
    alpha[:, :64, 3] = 0
    f.doc["materials"][cutout]["pbrMetallicRoughness"]["baseColorTexture"] = texture(f, "cutout", alpha)

    def add(mat, z):
        index = panel(f, mat, 0, 0, z=z)
        f.doc["nodes"][index]["scale"] = [4, 4, 1]

    # Each central tile is covered by over 1,024 opaque triangles before
    # the masked pass, irrespective of draw compaction or thread order.
    for j in range(layers):
        add(behind, -.25-j/1024)
    add(opaque, 0)
    add(cutout, .75)
    f.finish("Green in front, red through its opening, no visible blue.")


def coplanar(lab, raster_only=False):
    # Exact ties across workgroups. Both paths must use a stable draw
    # identity, even when command compaction order changes. Transparent
    # geometry in front must stay outside the opaque/alpha GBuffer.
    f = Scene(lab.scenes, "coplanar")
    colors = (f.material((1, 0, 0)), f.material((0, 1, 0)))
    for i in range(530):
        panel(f, colors[i%2], 0, 0)
    transparent = f.material((0, 0, 1), alphaMode="BLEND")
    f.doc["materials"][transparent]["pbrMetallicRoughness"]["baseColorFactor"][3] = .3
    panel(f, transparent, 0, 0, z=1)
    f.finish("The last equal-depth opaque draw wins behind the blend.")
    lab.size = (97,81)
    seq = [dict(camera=camera((0, 0, 6)))]*12
    diagnostic(lab, seq)
    if raster_only:
        return
    shared = dict(sequence=seq, rt_frames=1, rt_view="Albedo", rt_motion=0, rt_denoise=0,
                  rt_samples=1, rt_bounces=1, frustum=1)
    result = {}
    ref = None
    for mode in ("hardware", "vb", "grouped"):
        for cull in (0,1):
            name = f"tie-{mode}-{cull}"
            frames = lab.run("coplanar", name, tvb2=int(mode!="hardware"),
                             vb_materials=int(mode=="grouped"), occlusion=cull, **shared)
            if ref is None:
                ref = frames[0][0]
                require(np.array_equal(ref[40,48], [0,1,0]), "wrong draw on equal depth")
            result[name] = [int(np.any(image != ref, axis=-1).sum()) for image,_ in frames]
            print(name, max(result[name]), flush=True)
            save(lab.root/"ties.json",result)
            require(not any(result[name]), name+" unstable equal-depth coverage")


def diagnostic(lab, seq):
    # DiagnosticRaster is a distinct raster path. A compacted draw stream
    # can change equal-depth winners even when HybridRT stays deterministic.
    result = {}
    for scene in ("coplanar", "few"):
        reference = None
        for vb in (1, 0):
            for cull in (0, 1):
                name = f"diagnostic-{scene}-{vb}-{cull}"
                frames = lab.run(scene, name, mode="DiagnosticRaster", sequence=seq, tvb2=vb,
                                 debug_view="Albedo", frustum=1, occlusion=cull, taa=0, bloom=0)
                rows = lines((lab.root/name/"render.log").read_text(), "FrontierSurface")
                route = "compute" if vb else "hardware"
                attributes = "triangle" if vb else "mdi"
                # The first raster capture renders two extra warm-up frames.
                require(len(rows)==len(seq)+2 and all(r["coverage"]==route and r["attributes"]==attributes
                        for r in rows), name+" draw path")
                require(all(info["tvb2_active"]==bool(vb) for _,info in frames), name+" wrong coverage")
                if reference is None:
                    reference = frames[0][0]
                center = np.rint(frames[0][0][40,48]*255).astype("int32").tolist()
                diff = [int(np.any(image!=reference,axis=2).sum()) for image,_ in frames]
                unstable = [int(np.any(image!=frames[0][0],axis=2).sum()) for image,_ in frames]
                result[name] = dict(center=center,different=diff,unstable=unstable)
                print(name, center, max(diff), max(unstable), flush=True)
                save(lab.root/"diagnostic.json",result)
                require(not any(unstable), name+" unstable equal-depth coverage")
                require(not any(diff), name+" differs from ordered VB2")
                if scene=="coplanar":
                    # The transparent blue draw blends over the green winner.
                    require(center[0]==0 and center[1]>center[2]>0, name+" wrong draw or blend")
                else:
                    left,right=reference[40,36],reference[40,60]
                    require(left[0]>0 and left[1]==left[2]==0 and right[1]==left[0]
                            and right[0]==right[2]==0, name+" mask discarded the wrong surface")


def test(viewer, root, raster_only=False):
    lab = Lab(viewer, root)
    fixture(lab.scenes, "few", 0)
    if raster_only:
        coplanar(lab, True)
        return
    fixture(lab.scenes, "dense", LAYERS)
    lab.env["MGIP_FRONTIER_TIMELINE"] = "1"
    report = {}
    for w,h in ((96, 80), (65, 49)):
        tiles = ((w+15)//16)*((h+15)//16)
        lab.size = (w,h)
        for view in ("Albedo", "Depth"):
            opts = dict(rt_view=view, rt_denoise=0, rt_samples=1, rt_bounces=1,
                        rt_frames=FRAMES, frustum=1, occlusion=0)
            prefix = str(w)+"-"+view
            ref, m = lab.run("few", prefix+"-ref", tvb2=0, **opts)
            key = ref[h//2, [w//2-w//8, w//2+w//8]]
            if view == "Albedo":
                require(np.array_equal(key, [[1,0,0], [0,1,0]]), "missing mask "+str(key))
            else:
                require(np.array_equal(key[:,0], [6, 5.25]), "wrong layers "+str(key))
            for grouped, serial in ((0, False), (1, False), (1, True)):
                name = prefix+"-"+("grouped" if grouped else "direct")+("-serial" if serial else "")
                if serial:
                    lab.env["MGIP_VB2_SERIAL"] = "1"
                result, info = lab.run("dense", name, tvb2=1, vb_materials=grouped, **opts)
                lab.env.pop("MGIP_VB2_SERIAL", None)
                compare_views(m, info, ("channel", "rt_frames", "materials", "denoiser"))
                require(info["async_visibility"] != serial, name+" wrong queue")
                text = (root/name/"render.log").read_text()
                rows = lines(text, "FrontierSurface")
                workspace = max(tiles*257*4, (1028+w*h*20) if grouped else 0)
                limit = min(1024, workspace//(4*tiles)-1)
                require(len(rows)==FRAMES and all(int(r["tile_ids"]) == limit < LAYERS
                        and int(r["draws"]) >= LAYERS+2 and int(r["scratch_bytes"]) == workspace
                        and r["coverage"] == "compute" for r in rows), name+" tile budget")
                stages = [r["stage"] for r in lines(text, "FrontierSpan") if r["queue"] != "cpu"]
                expected = ["VB2.TriangleFilter","VB2.BinRaster"]
                if info["backend"] == "metal":
                    expected.append("VB2.MaskedFilter")
                require(all(stages.count(tag)==FRAMES for tag in expected), name+" dispatch")
                row = heatmap(root, name, result, ref)
                row.update(limit=limit, scratch_bytes=workspace, draws=int(rows[0]["draws"]))
                report[name] = row
                save(root/"bins.json",report)
                print(name,limit,workspace,row["mae"],flush=True)
                require(np.array_equal(ref,result),name+" lost front surface")
    coplanar(lab)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--diagnostic", action="store_true", help="only run DiagnosticRaster coverage")
    opts = parser.parse_args()
    test(opts.viewer, opts.root, opts.diagnostic)
