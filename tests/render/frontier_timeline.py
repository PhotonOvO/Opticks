"""Audit delayed per-submission timestamps and real Viewer presentation calls."""
import argparse
from pathlib import Path
import subprocess
import sys
import numpy as np
from frontier_cache import dynamic_room
from frontier_lab import Lab, require
from frontier_fixtures import save
from frontier_wavefront import lines


def union(intervals):
    total=last=0
    for start,end in sorted(intervals):
        total+=max(end-max(last,start),0)
        last=max(last,end)
    return total


def verify_clocks(clocks,tasks,backend):
    by_queue={c["queue"]:c for c in clocks}
    require(len(clocks)==len(by_queue) and set(by_queue)=={t["queue"] for t in tasks},
            "missing or duplicate queue calibration")
    for row in tasks:
        lane=row["queue"]
        c=by_queue[lane]
        expected="calibrated" if backend=="d3d12" and lane!="graphics" else "shared"
        require(c["mode"]==expected,"wrong queue clock "+lane)
        for name in ("start","end"):
            tick,mapped=int(row["raw_"+name]),int(row[name])
            require(0<=tick<2**64 and 0<=mapped<2**64, "timestamp overflow")
            if expected=="shared":
                require(mapped==tick,"shared timestamp changed")
                continue
            # Compute the exact rational interval in graphics ticks. The
            # integer readout must be the nearest available graphics tick.
            src,dst,host=(int(c[k+"_hz"]) for k in ("source","graphics","host"))
            require(min(src,dst,host)>0,"invalid clock rate")
            delta=(tick-int(c["source_gpu"]))*host
            delta+=(int(c["source_host"])-int(c["graphics_host"]))*src
            units=src*host
            error=(mapped-int(c["graphics_gpu"]))*units-delta*dst
            require(abs(error)*2<=units,"uncalibrated GPU timestamp")


def test_clock_inputs():
    # Distinct scales, epochs beyond the exact integer range of double
    # and a sample on either side of the calibration point.
    epoch=1<<61
    c=dict(queue="compute",mode="calibrated",source_gpu=epoch,source_host=epoch-20,
           source_hz=250000000,graphics_gpu=epoch+103,graphics_host=epoch,
           graphics_hz=1000000000,host_hz=10000000)
    span=dict(queue="compute",raw_start=epoch-1,raw_end=epoch+1250,
              start=epoch+103-2004,end=epoch+103+3000)
    verify_clocks([c],[span],"d3d12")
    bad=[([],span),([c,c],span),([dict(c,mode="shared")],span),([dict(c,host_hz=0)],span),
         ([dict(c,source_hz=c["graphics_hz"])],span),([dict(c,source_host=epoch)],span),
         ([c],dict(span,end=span["end"]+1)),([c],dict(span,start=span["raw_start"]))]
    for clocks,row in bad:
        try:
            verify_clocks(clocks,[row],"d3d12")
        except ValueError:
            continue
        raise AssertionError("invalid queue calibration accepted")
    return len(bad)


def check(log,count,missing=False,serial=False,native=False,backend="metal"):
    all_rows=lines(log,"FrontierTimeline")
    spans=lines(log,"FrontierSpan")
    clocks=lines(log,"FrontierClock")
    require(all(0<=int(c["frame"])<count for c in clocks),"clock from another submission")
    require([int(r["frame"]) for r in all_rows]==list(range(count)),"late or missing submissions")
    require(len({r["token"] for r in all_rows})==count,"repeated token")
    values=[]
    for i,row in enumerate(all_rows):
        group=[s for s in spans if int(s["frame"])==i]
        tasks=[s for s in group if s["queue"]!="cpu"]
        lost=[s for s in tasks if int(s["valid"])==0]
        require(int(row["token"])>0 and int(row["graph"])==i+1 and int(row["hybrid"])==i and
                int(row["retired_at"])>i and int(row["present"])==int(native),"wrong frame association")
        require(len(tasks)==int(row["queries"])>0 and
                len(lost)==int(row["missing"])==(len(tasks) if missing else 0),"missing count")
        require(all(int(s["end"])>=int(s["start"]) for s in tasks) and
                all(int(s["cpu_ns"])>0 for s in group),"invalid timestamp")
        anchors=[c for c in clocks if int(c["frame"])==i]
        if missing:
            require(not anchors,"calibrated disabled queries")
        else:
            verify_clocks(anchors,tasks,backend)
        names=[s["stage"] for s in group]
        require(all(k in names for k in ("record","cpu.submit","graph","VB2.Clear","VB2.TriangleFilter",
                "VB2.BinRaster","FinalColor","Frontier.Composite")),"missing graph stages")
        if not i:
            require(all(k in names for k in ("upload","as.blas","as.tlas")),"missing upload or AS")
        to_ticks=lambda s:(int(s["start"]),int(s["end"]))
        if not missing:
            graphics=[to_ticks(s) for s in tasks if s["stage"]=="graph"]
            worker=[to_ticks(s) for s in tasks if s["queue"]=="compute"]
            require(len(graphics)==int(row["graphics"])==1 and
                    len(worker)==int(row["async"]) and bool(worker)!=serial,"queue association")
            times=graphics+worker
            period=float(row["period_ns"])*1e-6
            busy=union(times)
            overlap=union(graphics)+union(worker)-busy
            span=max(b for a,b in times)-min(a for a,b in times)
            for key,ticks in (("covered_ms",busy),("overlap_ms",overlap),("span_ms",span)):
                require(abs(float(row[key])-ticks*period)<2e-6,key+" duplicate interval")
            require(busy>0 and span>=busy,"invalid critical path")
        values.append(dict(**row,stages=names,clocks=anchors))
    return values


def trace(lab):
    save(lab.root/"calibration-tests.json",dict(rejected=test_clock_inputs()))
    config=dict(rt_samples=2,rt_bounces=4,rt_frames=12,rt_seed=11,vb_materials=1,rt_wavefront=1,
                rt_reuse="PT",rt_guiding=1,rt_cache=1,rt_upscale=1,scale=.7)
    unmeasured,_=lab.run("window","control",**config)
    lab.env["MGIP_FRONTIER_TIMELINE"]="1"
    result={}
    for name in ("async","serial","missing"):
        if name=="serial":lab.env["MGIP_VB2_SERIAL"]="1"
        if name=="missing":lab.env["MGIP_FRONTIER_TRACE_NO_TIMESTAMPS"]="1"
        image,meta=lab.run("window",name,**config)
        log=(lab.root/name/"render.log").read_text()
        require(np.array_equal(image,unmeasured),name+" measurement affected output")
        require(meta["timeline_frame"]==11 and meta["async_visibility"]==(name=="async"),"output identity")
        result[name]=check(log,12,missing=name=="missing",serial=name!="async",backend=meta["backend"])
        for row in result[name]:
            stages=row["stages"]
            require(all(stages.count("bounce."+str(i))==4 for i in range(1,5)),"unmeasured bounce")
            require(all(n in stages for n in ("cache.publish","guide.publish","VB2.ComputeMaterials",
                    "reuse.temporal","reuse.spatial","reuse.validate")),"missing timing")
            if meta["denoiser"]=="MTL4FXTemporalDenoisedScaler":
                require("denoise.reconstruct.metalfx" in stages,"native fused path not measured")
            else:
                require("reconstruct.temporal" in stages and
                        any(x in stages for x in ("denoise.temporal","denoise.reblur")),"filter not measured")
    lab.env.pop("MGIP_VB2_SERIAL")
    lab.env.pop("MGIP_FRONTIER_TRACE_NO_TIMESTAMPS")
    shots=dynamic_room(lab.scenes)
    blocker=shots[27]["translations"][0]["node"]
    shots[4]["deformations"]=[dict(node=blocker,stretch=[2,1,.8])]
    shots[6]["deformations"]=[dict(node=blocker,stretch=[1,1,1])]
    frames=lab.run("cacheMotion","refit",sequence=shots,rt_seed=4,rt_frames=1,rt_denoise=0)
    log=(lab.root/"refit/render.log").read_text()
    states=check(log,len(shots),backend=frames[0][1]["backend"])
    result["refit"]=states
    # Initial deformation promotes static geometry to updateable BLAS.
    # The next deformation and rigid-only changes must use the refit path.
    require(all(k in states[4]["stages"] for k in ("as.blas","as.tlas")),"first deformation rebuild")
    for index in (6,27,39):
        require("as.tlas_refit" in states[index]["stages"],f"TLAS event on wrong frame {index}")
    require("as.blas_refit" in states[6]["stages"],"missing BLAS refit")
    require("as.tlas_refit" not in states[1]["stages"],"static work counted twice")
    return result


def present(lab):
    path=lab.root/"present.log"
    cmd=[str(lab.viewer),str(lab.scenes/"window.gltf"),"--scene-camera","--present-frames","12",
         "pipeline=Frontier","frontier_mode=HybridRT","tvb2=1","rt_frames=1","rt_bounces=1"]
    lab.env["MGIP_FRONTIER_TIMELINE"]="1"
    save(lab.root/"command.json",cmd)
    with path.open("w") as stream:
        subprocess.run(cmd,stdout=stream,stderr=subprocess.STDOUT,env=lab.env,check=True,timeout=180)
    log=path.read_text()
    rows=lines(log,"FrontierPresent")
    present_ids=[int(r["frame"]) for r in rows]
    require(present_ids==list(range(12)) and all(int(r["update_ns"])>0 for r in rows)
            and all(int(r["interval_ns"])>0 for r in rows[1:]),"missing present timing")
    check(log,12,backend="d3d12" if sys.platform=="win32" else "metal")
    return rows


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--test",choices=("trace","present"),default="trace")
    args=parser.parse_args()
    lab=Lab(args.viewer,args.root,(97,55) if args.test=="trace" else (960,540))
    result=(trace if args.test=="trace" else present)(lab)
    save(lab.root/(args.test+".json"),result)
    print(args.test,"passed")
