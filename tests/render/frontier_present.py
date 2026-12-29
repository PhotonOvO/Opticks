"""Native Metal presentation. Keep object lifetime, pixel and throughput runs separate."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import subprocess
import sys
import time

import numpy as np

from frontier_cache import dynamic_room
from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, assets, digest, heatmap, pixels, read, require, validation_errors
from frontier_performance import WARM, COUNT, SEEDS, FIXED, LIMITS
from frontier_performance_report import percentiles
from frontier_timeline import check
from frontier_wavefront import lines

SIZE = (960, 540)
SETTINGS = dict(FIXED, scale=.5, rt_frames=1, rt_upscale=1, rt_denoise=1, rt_view="Beauty")
FILTER = "MTL4FXTemporalDenoisedScaler"
MIN_BALANCE = .3
# The first two MetalFX encodes after a reset can repeat the current
# color. Count their callbacks, but never advertise them as extra images.
PRIMING = 2


def drawable_report(rows, count, paired, cuts, warm):
    """Match callbacks by frame + drawable, never their asynchronous arrival order."""
    # "timeout pending=N" is parsed as {"pending": ...}. A late callback
    # cannot turn a timeout into a successful run even if every ID arrives.
    require(not any("pending" in row for row in rows), "display callback timeout")
    require(len(rows) == (2 if paired else 1)*count, "incomplete presentation callbacks")
    by_id = sorted(rows, key=lambda r: int(r["id"]))
    first_id = int(by_id[0]["id"])
    previous, shown = 0., []
    dropped, repeated = [], []
    pairs = {}
    kinds = Counter()
    for i, row in enumerate(by_id):
        frame, kind, stamp = int(row["frame"]), row["kind"], float(row["seconds"])
        source = i//2 if paired else i
        expected = "rendered"
        if paired and i%2 == 0:
            expected = "duplicate" if source in cuts else "interpolated"
        require(int(row["id"]) == first_id+i and source == frame and kind == expected,
                f"wrong drawable association {source} {expected} {row}")
        require(np.isfinite(stamp) and stamp >= 0, "invalid display timestamp")
        if stamp == 0:
            dropped.append((frame,kind))
            continue
        require(stamp >= previous, "displayed out of order")
        if stamp == previous:
            repeated.append((frame,kind))
        previous = stamp
        if frame >= warm:
            kinds[kind] += 1
            pairs[frame,kind] = stamp
            shown.append(stamp)
    # Exclude dropped frames, same-refresh pairs, reset copies and unproven
    # startup interpolation. Timing trials separately exclude 120 warm frames.
    priming = {t+k for t in cuts for k in range(1,PRIMING+1)}
    ignored = sorted(frame for frame,kind in pairs if kind=="interpolated" and frame in priming)
    visible = sorted({stamp for (frame,kind),stamp in pairs.items() if kind=="rendered"
                      or (kind=="interpolated" and frame not in priming)})
    real = sorted({stamp for (_,kind),stamp in pairs.items() if kind == "rendered"})
    require(len(real) >= 2, "no measured display intervals")
    extras = set(visible)-set(real)
    require(not paired or extras, "no distinct interpolated frame reached the display")
    intervals = np.diff(visible)*1000
    result = dict(requests=len(rows), visible_by_kind=dict(kinds), dropped=dropped,
                  same_refresh=repeated, priming_excluded=ignored, measured_refreshes=len(set(shown)),
                  useful_updates=len(visible), additional_intervals=len(extras),
                  unique_fps=(len(visible)-1)/(visible[-1]-visible[0]),
                  rendered_fps=(len(real)-1)/(real[-1]-real[0]),
                  intervals_ms=percentiles(intervals),
                  slowest_end_seconds=visible[int(intervals.argmax())+1],
                  source_ms=percentiles(np.diff(real)*1000))
    if warm:
        require(len(real) >= COUNT*.95, "system did not display enough rendered frames")
        if paired:
            ratios = []
            for i in range(warm+1, count):
                a, b, c = (pairs.get(k,0) for k in ((i-1,"rendered"),(i,"interpolated"),(i,"rendered")))
                if i not in priming and a and b and c and c > a:
                    ratios.append((b-a)/(c-a))
            require(len(extras) >= COUNT*.9 and len(ratios) >= COUNT*.9, "missing displayed pairs")
            result["interpolation_fraction"] = percentiles(ratios)
            require(MIN_BALANCE <= np.median(ratios) <= 1-MIN_BALANCE, "bunched presentations")
    return result


def check_routes(log, meta, paired, cuts, trace, warm):
    count = len(meta)
    require(count and all(m["backend"] == "metal" and m["mode"] == "HybridRT" and
            m["revision"] == i+1 and m["scene_uploads"] == m["rt_frames"] == 1 and
            m["denoiser"] == FILTER and m["tvb2_active"] and m["async_visibility"] and
            m["rt_motion"] and m["rt_wavefront"] and m["rt_guiding"] and m["rt_reuse"] == 2 and
            (m["width"],m["height"]) == SIZE and (m["render_width"],m["render_height"]) == (480,270)
            for i,m in enumerate(meta)), "wrong submission route")
    filters = lines(log,"FrontierRT","denoiser")
    require(len(filters) == count and all(r["denoiser"] == FILTER and int(r["dispatches"]) > 0
                                        for r in filters), "lost denoiser")
    draws = lines(log,"FrontierDrawable")
    require("pacing wait failed" not in log, "display pacing failed")
    result = drawable_report(draws,count,paired,cuts,warm)
    if trace:
        stages = check(log,count,native=True)
        require(all("denoise.reconstruct.metalfx" in row["stages"] and
                    "present" in row["stages"] for row in stages), "missing GPU work or present")
        require([int(m["timeline_frame"]) for m in meta] == list(range(count)), "lost source frame")
        require("as.blas_refit" in stages[6]["stages"] and "as.tlas_refit" in stages[27]["stages"],
                "missing deformation or rigid updates")
    budget = lines(log,"FrontierBudget")
    require([int(r["graph"]) for r in budget] == list(range(1,count+1)), "missing GPU timings")
    require(all(int(r["missing"]) == 0 and float(r["gpu_ms"]) > 0 for r in budget), "missing GPU sample")
    result["gpu_ms"] = percentiles([float(r["gpu_ms"]) for r in budget[warm:]])
    result["worst_graph"] = max(budget, key=lambda r:float(r["gpu_ms"]))
    result["peak_device_bytes"] = max(int(r["allocated_bytes"]) for r in budget)
    require(0 < result["peak_device_bytes"] <= LIMITS["max_metal_sampled_bytes"], "memory")
    return result



def rendered_callback(row):
    require("pending" not in row, "display callback timeout pending="+row.get("pending", ""))
    return row["kind"] == "rendered" and float(row["seconds"]) > 0


def capture_windows(process, folder, timeout):
    """Read only the Viewer window number and capture only its content."""
    marks = [24,48,72,96]
    deadline = time.monotonic()+timeout
    number = None
    with (folder/"render.log").open() as stream:
        presented = 0
        while marks and process.poll() is None:
            require(time.monotonic() < deadline, "compositor capture timeout")
            line = stream.readline()
            if not line:
                time.sleep(.01)
                continue
            if line.startswith("[FrontierWindow] "):
                number = int(lines(line,"FrontierWindow")[0]["number"])
                require(number > 0, "missing Viewer window number")
            if not line.startswith("[FrontierDrawable] "):
                continue
            row = lines(line,"FrontierDrawable")[0]
            if rendered_callback(row):
                presented += 1
            if presented < marks[0]:
                continue
            require(number, "no capture target")
            subprocess.run(["/usr/sbin/screencapture","-x","-o","-l",str(number),
                            str(folder/f"window-{marks.pop(0)}.png")], timeout=15, check=True)
    require(not marks, "missed compositor captures")


def launch(lab, model, name, count, seed, paired, poses=None, captures=False, warm=0, readback=False):
    folder = lab.root/name
    folder.mkdir()
    env = dict(lab.env, MGIP_FRONTIER_DENOISER="metalfx")
    cmd = [str(lab.viewer),str(model),"--scene-camera","--extent","960x540","--native-present",str(count)]
    if paired:
        cmd += ["--interpolate"]
    cuts = {0}
    if readback:
        env["MGIP_FRONTIER_PAIR_CAPTURE"] = str(folder.resolve())
    if poses:
        if not readback:
            env["MGIP_FRONTIER_TIMELINE"] = "1"
        cuts.update(i for i,p in enumerate(poses) if p.get("cut"))
        save(folder/"poses.json",poses)
        cmd += ["--sequence",str(folder/"poses.json")]
    settings = dict(SETTINGS,pipeline="Frontier",frontier_mode="HybridRT",rt_seed=seed)
    if readback:
        settings.update(pt_sky=0)
    cmd += [f"{k}={v}" for k,v in settings.items()]
    save(folder/"request.json",dict(command=cmd,inputs=assets(model),cuts=sorted(cuts),warm=warm,
         environment={k:v for k,v in env.items() if k.startswith(("MGIP_FRONTIER_", "MTL_"))}))
    timeout = 2400 if env.get("MTL_SHADER_VALIDATION") == "1" else 480
    with (folder/"render.log").open("w") as log, (folder/"frames.jsonl").open("w") as stats:
        with subprocess.Popen(cmd,stdout=stats,stderr=log,env=env) as process:
            try:
                if captures:
                    capture_windows(process,folder,timeout)
                require(process.wait(timeout=timeout) == 0, name+" failed")
            finally:
                if process.poll() is None:
                    process.kill()
    text = (folder/"render.log").read_text()
    errors = validation_errors(text,env)
    require(not errors,name+" "+str(errors[:2]))
    meta = [json.loads(line) for line in (folder/"frames.jsonl").read_text().splitlines()
            if line.startswith("{")]
    require(len(meta)==count and all(r["rt_seed"]==seed for r in meta), name+" output count or seed")
    result = check_routes(text,meta,paired,cuts,bool(poses) and not readback,warm)
    save(folder/"display.json",result)
    print(name, "source", round(result["rendered_fps"],2), "visible", round(result["unique_fps"],2),
          "P95 ms", round(result["intervals_ms"]["p95"],3), "dropped",len(result["dropped"]),flush=True)
    return result


def negative_tests(rows, count, cuts):
    import copy
    changes = ("missing","timeout","wrong-frame","reused-id","fake-insert","not-presented","same-refresh")
    for change in changes:
        changed = sorted(copy.deepcopy(rows), key=lambda r:int(r["id"]))
        if change == "timeout":
            changed[-1]=lines("[FrontierDrawable] timeout pending=1", "FrontierDrawable")[0]
            try:
                rendered_callback(changed[-1])
            except ValueError as error:
                require("timeout pending=1" in str(error), "lost callback timeout detail")
            else:
                raise AssertionError("compositor capture ignored timeout")
        if change == "missing":
            changed.pop()
        if change == "wrong-frame":
            changed[-1]["frame"]="0"
        if change == "reused-id":
            changed[-1]["id"]=changed[0]["id"]
        if change == "fake-insert":
            changed[0]["kind"]="interpolated"
        if change in ("not-presented","same-refresh"):
            for item in changed:
                item["seconds"] = "0" if change == "not-presented" else str(10+int(item["frame"]))
        try:
            drawable_report(changed,count,True,cuts,0)
        except ValueError:
            continue
        raise AssertionError("accepted "+change)
    return list(changes)


def verify_pixels(lab, model):
    # A callback is insufficient. A stale UI overlay once made the
    # window solid magenta while all the timestamps were valid.
    result = {}
    for name,paired in (("normal",False),("paired",True)):
        result[name] = launch(lab,model,name,120,SEEDS[0],paired,captures=True)
    result["images"] = {}
    for mark in (24,48,72,96):
        images = []
        for name in ("normal","paired"):
            screen = pixels(lab.root/name/f"window-{mark}.png")
            require(screen.shape[1]==960 and 540<=screen.shape[0]<=620, "unexpected drawable size")
            # Remove only the OS title bar, keep the entire 960x540 scene.
            content = screen[-540:]
            require(float(content.std())>.03 and float(content.max())>.2, "empty window")
            require(float(((content[:,:,0]>.97)&(content[:,:,1]<.02)&(content[:,:,2]>.97)).mean())
                    <.002, "invalid overlay")
            images.append(content)
        metrics = heatmap(lab.root,"window-"+str(mark),*images)
        require(metrics["mae"] < .03, "presented content mismatch")
        result["images"][str(mark)] = metrics
    return result


def marker_position(rgb,minimum):
    # The center of a translating red rectangle is largely insensitive
    # to subpixel jitter, tonemapping or the sharpening kernel.
    r,g,b = np.moveaxis(rgb.astype(np.int16),-1,0)
    y,x = np.where(r-np.maximum(g,b) > 64)
    require(len(x) > minimum,"missing moving marker")
    return float(np.median(x))


def verify_pairs(lab):
    scene = Scene(lab.scenes,"interpolation")
    scene.add(scene.material((.01,)*3), (0,0,-2), (24,14,.1))
    red = scene.material((.9,.005,.005),emit=(1.,.001,.001))
    node = scene.add(red,(-1.4,0,0),(1,1.6,.2))
    scene.finish("An inserted frame moves halfway between the two source positions")
    steps = 21
    shots = [dict(camera=camera((0,0,6)),cut=i==steps,
                  translations=[dict(node=node,xyz=[-1.4+.14*(i%steps),0,0])])
             for i in range(steps*2)]
    settings = dict(cuts=[0,steps],frames=len(shots),step=.14,minimum_pixels=1000,
                    min_motion=5,min_fraction=MIN_BALANCE,required_proportion=.90)
    save(lab.root/"pair-protocol.json",settings)
    result = launch(lab,lab.scenes/"interpolation.gltf","motion",len(shots),4111,True,
                    poses=shots,readback=True)
    return audit_pairs(lab.root,result,settings)


def audit_pairs(root, result, settings):
    from PIL import Image
    folder = root/"motion"
    rows = lines((folder/"render.log").read_text(),"FrontierPair")
    require([int(r["frame"]) for r in rows]==list(range(settings["frames"])),"missing drawable readback")
    positions = []
    ratios = []
    w,h = SIZE
    for i,row in enumerate(rows):
        require((int(row["width"]),int(row["height"]))==SIZE and row["saved"]=="1",
                "pair capture failed")
        stride = int(row["stride"])
        raw = folder/f"pair-{i}.bgra"
        data = np.fromfile(raw,dtype=np.uint8)
        require(stride>=4*w and data.size==2*h*stride,"truncated drawable pair")
        pair = data.reshape(2,h,stride)[:,:,:4*w].reshape(2,h,w,4)
        inserted, current = pair[:,:,:,2::-1]
        left = marker_position(inserted,settings["minimum_pixels"])
        right = marker_position(current,settings["minimum_pixels"])
        item = dict(frame=i,inserted=left,current=right,sha256=digest(raw),
                    same_current=bool(np.array_equal(inserted,current)))
        if i in settings["cuts"]:
            require(np.array_equal(pair[0],pair[1]),"reset did not duplicate the source")
        else:
            delta = right - positions[-1]["current"]
            require(delta>settings["min_motion"],"source motion is absent")
            item["fraction"] = (left-positions[-1]["current"])/delta
            item["same_previous"] = bool(np.array_equal(inserted,previous))
            ratios.append(item["fraction"])
            if i-10 in settings["cuts"]:
                Image.fromarray(np.hstack([previous,inserted,current])).save(folder/f"motion-{i}.png")
        positions.append(item)
        previous = current.copy()
    copies = [p["frame"] for p in positions if p["frame"] not in settings["cuts"] and
              (p["same_current"] or p["same_previous"])]
    result.update(positions=positions,position_fraction=percentiles(ratios),copies=copies,
                  in_range=sum(MIN_BALANCE<=v<=1-MIN_BALANCE for v in ratios))
    save(root/"pair-results.json",result)
    require(all(0<=v<=1 for v in ratios),"marker extrapolated beyond the adjacent sources")
    require(all(any(0<i-t<=PRIMING for t in settings["cuts"]) for i in copies),
            "repeated source after interpolation priming")
    require(result["in_range"] >= settings["required_proportion"]*len(ratios),
            "interpolated positions do not separate the rendered frames")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer",type=Path)
    parser.add_argument("root",type=Path)
    parser.add_argument("--scene",type=Path,default=Path("out/sponza/camera.gltf"))
    parser.add_argument("--test",choices=("motion","startup","pixels","pairs","timing"),default="motion")
    args = parser.parse_args()
    require(sys.platform=="darwin", "requires macOS Metal 4 with a visible display")
    lab = Lab(args.viewer,args.root,SIZE)
    require(not os.getenv("MGIP_FRONTIER_TIMELINE") and not os.getenv("MGIP_FRONTIER_PAIR_CAPTURE"),
            "the script controls the trace and pair readback")
    lab.env["MGIP_FRONTIER_DENOISER"] = "metalfx"
    result = {}
    save(lab.root/"protocol.json",dict(extent=SIZE,settings=SETTINGS,seeds=SEEDS,test=args.test,
         warm=WARM, measured=COUNT,min_balance=MIN_BALANCE,priming=PRIMING,visible_fraction=.95,insert_fraction=.9,
         max_mae=.03,invalid_overlay=.002,limits=LIMITS))
    if args.test == "motion":
        shots = dynamic_room(lab.scenes)
        blocker = shots[27]["translations"][0]["node"]
        shots[4]["deformations"]=[dict(node=blocker,stretch=[2,1,.8])]
        shots[6]["deformations"]=[dict(node=blocker,stretch=[1,1,1])]
        for label,paired in (("normal",False),("paired",True)):
            result[label]=launch(lab,lab.scenes/"cacheMotion.gltf",label,len(shots),4111,paired,poses=shots)
        rows = lines((lab.root/"paired/render.log").read_text(),"FrontierDrawable")
        result["rejected"] = negative_tests(rows,len(shots),{0,8,12})
    elif args.test == "startup":
        # Recreate the SDL view and layer for each trial. The first reset
        # duplicate was sometimes only acknowledged after window teardown.
        dynamic_room(lab.scenes)
        for i in range(16):
            label = ("paired-" if i%2 else "normal-")+str(i)
            result[label]=launch(lab,lab.scenes/"cacheMotion.gltf",label,24,4111,bool(i%2))
            save(lab.root/"presentation.json",result)
    elif args.test == "pairs":
        result = verify_pairs(lab)
    elif args.test == "pixels":
        result = verify_pixels(lab,args.scene)
    else:
        for key in ("MTL_DEBUG_LAYER","MTL_SHADER_VALIDATION","MGIP_VB2_SERIAL","MGIP_FRONTIER_NO_FEEDBACK"):
            require(not os.getenv(key),"disable "+key)
        for i,seed in enumerate(SEEDS):
            for paired in ([False,True] if i%2==0 else [True,False]):
                label = ("paired-" if paired else "normal-")+str(i)
                result[label]=launch(lab,args.scene,label,WARM+COUNT,seed,paired,warm=WARM)
                save(lab.root/"presentation.json",result)
    save(lab.root/"presentation.json",result)
    print(args.test,"passed")


if __name__=="__main__":
    main()
