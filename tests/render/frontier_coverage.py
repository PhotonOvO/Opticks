"""Check raster roughness and classify opposite first-hit normals.

Only for the opaque, double-sided Sponza camera in frontier_dark_regions.
Trace through the original glTF twice. One pass uses continuous pixel-center
rays. The other snaps projected endpoints on the Metal raster grid, preserving
the original depth plane. Both picks must agree with independent GPU depths.
"""
import argparse
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import compare_views, heatmap, read, require
from frontier_preview import assets, pixels


def triangles(scene):
    doc = read(scene)
    require(len(doc["buffers"]) == 1 and all(
        m.get("alphaMode", "OPAQUE") == "OPAQUE" and m.get("doubleSided") for m in doc["materials"]),
        "this test requires the opaque double-sided Sponza assets")
    blob = (scene.parent / doc["buffers"][0]["uri"]).read_bytes()

    def accessor(index):
        a = doc["accessors"][index]
        view = doc["bufferViews"][a["bufferView"]]
        require(not view["buffer"] and "sparse" not in a, "unsupported accessor")
        dtype = np.dtype({5121:"u1", 5123:"<u2", 5125:"<u4", 5126:"<f4"}[a["componentType"]])
        width = {"SCALAR":1, "VEC3":3}[a["type"]]
        stride = view.get("byteStride", width*dtype.itemsize)
        return np.ndarray((a["count"],width), dtype, blob,
                          view.get("byteOffset",0)+a.get("byteOffset",0), (stride,dtype.itemsize))

    output = []
    for index in doc["scenes"][doc.get("scene",0)]["nodes"]:
        node = doc["nodes"][index]
        require(not set(node).intersection(("children","matrix","skin")), "expected flat TRS scene")
        if "mesh" not in node:
            continue
        x,y,z,w = node.get("rotation", [0,0,0,1])
        rotation = np.array([[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
                             [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
                             [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]])
        model = rotation @ np.diag(node.get("scale",[1,1,1]))
        for primitive in doc["meshes"][node["mesh"]]["primitives"]:
            require(primitive.get("mode",4) == 4, "expected triangles")
            indices = accessor(primitive["indices"]).reshape(-1,3)
            vertices = accessor(primitive["attributes"]["POSITION"]) @ model.T
            output.append(vertices[indices] + node.get("translation",[0,0,0]))
    return np.concatenate(output)


def dot(a,b):
    return (a*b).sum(-1)


def grid_interior(xy):
    """Metal top-left rule, with the sample at the origin and +Y down."""
    end = np.roll(xy,-1,axis=1)
    edge = xy[:,:,0]*end[:,:,1] - xy[:,:,1]*end[:,:,0]
    dx,dy = (end-xy).transpose(2,0,1)
    inclusive = (dy>0) | ((dy==0) & (dx<0))
    negative = np.all((edge<0) | ((edge==0) & inclusive),axis=1)
    positive = np.all((edge>0) | ((edge==0) & ~inclusive),axis=1)
    return (negative | positive) & (edge.sum(axis=1)!=0)


def inspect(scene, meta, pt_z, vb_z, suspect):
    view = np.array(meta["view_column_major"]).reshape(4,4).T
    half = np.array([meta["width"],meta["height"]]) * .5
    scale = np.array(meta["projection_column_major"])[[0,5]] * half * np.array([1,-1])
    xyz = triangles(scene) @ view[:3,:3].T + view[:3,3]
    # Eye-plane crossings use homogeneous coverage in the GPU kernel.
    crossing = (xyz[:,:,2].max(-1)>=0) & (xyz[:,:,2].min(-1)<0)
    projectable = xyz[:,:,2].max(-1)<0
    screen = xyz[:,:,:2] / np.where(xyz[:,:,2:3]<0,-xyz[:,:,2:3],1) * scale + half
    rounded = np.rint(screen*256)/256
    low = np.minimum(screen,rounded).min(1)
    high = np.maximum(screen,rounded).max(1)
    output = []
    for y,x in np.argwhere(suspect):
        p = np.array([x+.5,y+.5])
        bounds = (low[:,0]<=p[0]) & (high[:,0]>=p[0]) & (low[:,1]<=p[1]) & (high[:,1]>=p[1])
        ids = np.flatnonzero((projectable & bounds) | crossing)
        a,b,c = xyz[ids].transpose(1,0,2)
        e,f = b-a,c-a
        direction = np.append((p-half)/scale,-1)
        h = np.cross(direction,f)
        t = np.cross(-a,e)
        det = dot(e,h)
        with np.errstate(divide="ignore",invalid="ignore"):
            u,v,z = dot(-a,h)/det, dot(direction,t)/det, dot(f,t)/det
            ray = (u>=0) & (v>=0) & (u+v<=1)
        grid = np.where(crossing[ids],ray,grid_interior(rounded[ids]-p))

        def closest(mask,depth):
            indices = np.flatnonzero(mask & (z>0) & np.isfinite(z))
            if not len(indices):
                return dict(triangle=None,depth=None,within_ulp=False)
            j = indices[np.argmin(z[indices])]
            return dict(triangle=int(ids[j]),depth=float(z[j]),
                        within_ulp=bool(abs(z[j]-depth)<=np.spacing(np.float16(depth))))

        exact = closest(ray,pt_z[y,x])
        raster = closest(grid,vb_z[y,x])
        different = exact["triangle"]!=raster["triangle"]
        output.append(dict(x=int(x),y=int(y),ray=exact,grid=raster,
                           explained=different and exact["within_ulp"] and raster["within_ulp"]))
    return output


def evaluate(root, scene):
    images = {}
    original = raster = None
    # The shared view transforms must not change when switching channels.
    expected = assets(scene)
    for kind in ("pt","vb","hw"):
        for channel in ("Depth","Normal","Roughness"):
            tag = kind+"-"+channel
            folder = root/"hits"/tag
            meta = read(folder/"image.pfm.json")
            require(read(folder/"request.json")["inputs"]==expected,tag+" asset mismatch")
            require(meta["backend"]=="metal" and meta["camera"]=="scene" and
                    not meta.get("pt_diagnostic_terms",0) and
                    meta["channel"]==channel and meta["mode"]==("PathTracing" if kind=="pt" else "HybridRT") and
                    meta["tvb2_active"]==(kind=="vb") and meta["vb_materials"]==(kind=="vb"),
                    tag+" execution path")
            if original is None:
                original = meta
            compare_views(meta,original)
            if kind!="pt":
                if raster is None:
                    raster=meta
                compare_views(meta,raster,("rt_seed","rt_frames","max_bounces","rays_per_lobe","denoiser"))
            images[tag] = pixels(folder/"image.pfm")
            require(np.isfinite(images[tag]).all(),tag+" non-finite pixel")
    pt_z,vb_z = (images[k+"-Depth"][:,:,0] for k in ("pt","vb"))
    pt,vb = images["pt-Normal"]*2-1, images["vb-Normal"]*2-1
    mask = (dot(pt,vb)<0) & (pt_z>0) & (vb_z>0)
    rows = inspect(scene,original,pt_z,vb_z,mask)
    failures = sum(not r["explained"] for r in rows)
    # PT gives the material roughness before specular antialiasing.
    # Compare the two filtered rasters directly, including all boundaries.
    a,b=images["hw-Roughness"],images["vb-Roughness"]
    require(a.shape==b.shape==images["pt-Roughness"].shape and
            np.ptp(a)>.1 and a.min()>=0 and a.max()<=1 and b.min()>=0 and b.max()<=1,
            "invalid roughness range")
    rough=heatmap(root,"roughness-vb-hardware",a,b)
    delta=np.abs(a-b).max(axis=2)
    rough.update(above_point_one=int((delta>.1).sum()),peak=float(delta.max()),
                 p99_pixel=float(np.percentile(delta,99)),mae_limit=.005)
    print("Binned vs hardware roughness", {k:v for k,v in rough.items() if k!="tile_mae"})
    save(root/"coverage.json",dict(opposite=len(rows),unexplained=failures,roughness=rough,
         coverage_misses=int(np.count_nonzero((pt_z>0)!=(vb_z>0))),samples=rows))
    print(len(rows),"opposite normals,",failures,"unexplained")
    require(not failures,"opposite normals on the same surface or incorrect depth")
    require(rough["mae"]<=rough["mae_limit"],"roughness discrepancy across raster paths")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture",type=Path,help="frontier_dark_regions capture")
    parser.add_argument("--scene",type=Path,default=Path("out/sponza/camera.gltf"))
    args=parser.parse_args()
    evaluate(args.capture,args.scene)
