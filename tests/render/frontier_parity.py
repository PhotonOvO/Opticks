"""X02. Capture fixed-size inputs and a separate adaptive controller run.

Use the frozen assets/ directory in the X01 bundle on both machines. Compare
two repeats on each backend before pairing the two different GPUs.
"""
import argparse
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import uuid

import numpy as np

from frontier_budget import readings
from frontier_fixtures import save
from frontier_lab import Lab, require, read, validation_errors
from frontier_performance import FIXED, GOAL
from frontier_performance_report import percentiles
from frontier_platform import ENV, VIEWS, collection_id, checked
from frontier_preview import assets, digest, pixels
from frontier_wavefront import lines

RASTER, PT, HYBRID = "DiagnosticRaster","PathTracing","HybridRT"
REBLUR, FX = "REBLUR_DIFFUSE_SPECULAR","MTL4FXTemporalDenoisedScaler"
SEEDS = (37,733,2089,3179,4111,7237,9283,12345)
SIZE = (320,180)
DISPLAY = (960,540)
# Absolute MAE in the exported units, before any exposure or clipping of
# linear values. Reuse the stricter same-input limits from the goal.
LIMITS = dict(serial=.0001,normal=.003,surface=.003,motion=.001,linear=.01,
              display=.03,lost_bright=.002,temporal=.02,matrix=1e-6,depth=.01)
ATTRIBUTES = ("Normal","Albedo","Depth","Roughness","Metallic","Emission","Transmission",
              "F0","Layers","Interface")
RAW = ("DirectDiffuse","DirectSpecular","IndirectDiffuse","IndirectSpecular","Noisy")
FILTERED = ("FilteredDiffuse","FilteredSpecular","Beauty")


def cases(native=False):
    result = {}
    common = dict(pt_sky=.3,exposure=1,tonemap="ACES")
    def add(scene, mode, view, label="", *, size=SIZE, serial=False, sequence=False,
            aggregate=None, controller=False, **settings):
        prefix = {RASTER:"raster",PT:"pt",HYBRID:"rt"}[mode]
        name = "-".join(filter(None,(scene,prefix,view,label)))
        args = dict(common)
        if mode==RASTER:
            args.update(debug_view=view,tvb2=1,atlas=1,bloom=1)
        elif mode==PT:
            args.update(pt_aov=view,pt_samples=64 if view=="Beauty" else 1,
                        pt_block=4,pt_bounces=4,pt_seed=SEEDS[0])
        else:
            args.update(tvb2=1,rt_view=view,rt_samples=2,rt_bounces=3,rt_seed=SEEDS[0],
                        rt_frames=1 if sequence else 8,rt_motion=1,rt_wavefront=1,
                        rt_denoise=int(view in FILTERED))
        args.update(settings)
        if native and (mode!=HYBRID or not args["rt_denoise"]):
            return
        require(name not in result,"duplicate case")
        result[name]=dict(scene=scene,mode=mode,view=view,settings=args,size=list(size),serial=serial,
                          sequence=sequence,aggregate=aggregate,controller=controller)
    for scene in VIEWS:
        for tag,serial,vb in (("async",False,1),("serial",True,1),("hw",False,0)):
            add(scene,RASTER,"Shaded",tag,serial=serial,tvb2=vb)
            add(scene,HYBRID,"Normal",tag,serial=serial,tvb2=vb)
        add(scene,PT,"Beauty")
        add(scene,HYBRID,"Visibility")
        add(scene,HYBRID,"Beauty")
    for channel in ATTRIBUTES:
        for mode in (PT,HYBRID):
            scene = "glass" if channel in ("Transmission","Interface","F0","Layers") else "camera0"
            add(scene,mode,channel,"hit")
    for channel in (*RAW,*FILTERED[:2]):
        add("frontier-masked",HYBRID,channel)
    for channel in ("Motion","ReflectionMotion","Noisy",*FILTERED):
        add("mirror",HYBRID,channel,"moving",sequence=True)
    # Eight independent streams. The report checks per-seed differences
    # and mean signed bias with a two-sided Student interval.
    for scene in ("window", "roughRoom"):
        for i,seed in enumerate(SEEDS):
            add(scene,PT,"Beauty",str(i),aggregate=scene+"-reference",pt_seed=seed)
            add(scene,HYBRID,"Noisy",str(i),aggregate=scene+"-raw",rt_seed=seed,
                rt_samples=4,rt_reuse="PT",rt_guiding=1,rt_cache=1)
    for scale in (.5,.75,1.):
        add("camera",HYBRID,"Beauty",f"fixed{int(100*scale)}",size=DISPLAY,
            **(FIXED | dict(scale=scale,rt_frames=16,rt_adaptive=0)))
    add("camera",HYBRID,"Beauty","controller",size=DISPLAY,controller=True,
        **(FIXED | dict(rt_frames=156,rt_frame_ms=GOAL)))
    return result


SOURCE_AREAS = ("src","third_party","shaders","cmake","tools/viewer","tools/metal","tools/blender","tests/render")
SOURCE_EXTENSIONS = (".cpp",".c",".h",".hpp",".mm",".slang",".hlsli",".metal",
                     ".hlsl",".inl",".cmake",".py",".txt",".in")


def source_id(root=None, inventory=None):
    root = root or Path(__file__).resolve().parents[2]
    paths = [root/"CMakeLists.txt"]
    for name in SOURCE_AREAS:
        paths.extend(f for f in (root/name).rglob("*") if f.is_file() and f.suffix in SOURCE_EXTENSIONS)
    files = {p.relative_to(root).as_posix():digest(p) for p in paths}
    if inventory is not None:
        expected = {k:v for k,v in inventory.items() if k=="CMakeLists.txt" or
                    (k.startswith(tuple(name+"/" for name in SOURCE_AREAS)) and
                     Path(k).suffix in SOURCE_EXTENSIONS)}
        require(files==expected, "source differs from frozen candidate "+str(sorted(
            k for k in set(expected)|set(files) if expected.get(k)!=files.get(k))[:5]))
    return collection_id(files)


def check_inputs(folder, expected):
    require(folder.name=="assets","pass the X01 assets directory")
    manifest=read(folder.parent/"manifest.json")
    inventory={checked(k[7:]):v for k,v in manifest["files"].items() if k.startswith("assets/")}
    require(collection_id(inventory)==manifest["assets"] and
            all(digest(folder/name)==value for name,value in inventory.items()),"changed assets")
    require(all(c["scene"]+".gltf" in inventory for c in expected.values()),"missing scenes")
    candidate={checked(k[10:]):v for k,v in manifest["files"].items() if k.startswith("candidate/")}
    require(collection_id(candidate)==manifest["content"]["candidate"],"candidate manifest changed")
    return manifest["assets"], candidate


def ensure_build(viewer, backend, inventory, output):
    # Build from the same reviewed source tree as the test scripts. The
    # binary digest alone would not detect a stale executable copied from
    # a different source tree. Both Ninja and Release/ layouts are valid.
    build = viewer.parent
    if build.name.lower()=="release" and not (build/"CMakeCache.txt").is_file():
        build = build.parent
    cache = build/"CMakeCache.txt"
    require(cache.is_file(), "use the MGIPViewer from the configured CMake build")
    fields = {line.split(":",1)[0]:line.split("=",1)[1] for line in
              cache.read_text(encoding="utf-8",errors="replace").splitlines()
              if "=" in line and ":" in line and not line.startswith(("/", "#"))}
    root = Path(fields["CMAKE_HOME_DIRECTORY"]).resolve(strict=True)
    build_source = source_id(root,inventory)
    require(build_source==source_id(inventory=inventory),"wrong build source")
    feature = "DEMO_ENABLE_METAL4" if backend=="metal" else "DEMO_ENABLE_D3D12"
    require(fields.get(feature) in ("ON","1","TRUE") and
            (fields.get("CMAKE_BUILD_TYPE")=="Release" or
             (viewer.parent.name=="Release" and "Release" in fields.get("CMAKE_CONFIGURATION_TYPES",""))),
            "expected Release "+backend)
    expected = "MGIPViewer.exe" if backend=="d3d12" else "MGIPViewer"
    require(viewer.name==expected,"unexpected executable")
    cmd = ["cmake","--build",str(build),"--config","Release","--target","MGIPViewer"]
    with (output/"build.log").open("wb") as log:
        subprocess.run(cmd,check=True,stdout=log,stderr=subprocess.STDOUT)
    require(source_id(root,inventory)==build_source,"changed source during build")
    keep = ("CMAKE_BUILD_TYPE","CMAKE_CONFIGURATION_TYPES","CMAKE_CXX_COMPILER","CMAKE_GENERATOR",
            "CMAKE_OSX_ARCHITECTURES","DEMO_ENABLE_METAL4","DEMO_ENABLE_D3D12","Slang_SLANGC_EXECUTABLE",
            "MGIP_METAL_NRD","MGIP_NRD_ROOT","CMAKE_HOME_DIRECTORY")
    info = dict(source=build_source, viewer=digest(viewer), cache=digest(cache), command=cmd,
                config={k:fields[k] for k in keep if k in fields}, log=digest(output/"build.log"))
    save(output/"build.json",info)
    return info


def controller_metrics(lab,name,*,record=True):
    rows=readings(lab,name,save_report=record)
    require([x["graph"] for x in rows]==list(range(1,157)), "missing feedback history")
    require(all(x["status"]!="disabled" and x["gpu_ms"]>0 and x["lighting_ms"]>0 and not x["missing"]
                for x in rows), "invalid control samples")
    return dict(target=GOAL,changes=[(r["graph"],r["scale"],r["rays"],r["pressure"])
                for i,r in enumerate(rows) if not i or any(rows[i-1][k]!=r[k]
                for k in ("scale","rays","pressure"))],steady_ms=percentiles([x["gpu_ms"] for x in rows[120:]]),
                exceeded=sum(r["gpu_ms"]>GOAL for r in rows[120:]),ms=[r["gpu_ms"] for r in rows])


def check_log(text, case, native):
    mode, args = case["mode"],case["settings"]
    failures=validation_errors(text,{})
    require(not failures,str(failures[:2]))
    route={}
    if mode==HYBRID:
        filters=lines(text,"FrontierRT","denoiser")
        expected=(FX if native else REBLUR) if args["rt_denoise"] else "none"
        require(len(filters)==(17 if case["sequence"] else args["rt_frames"]) and
                all(r["denoiser"]==expected and (int(r["dispatches"])>0)==bool(args["rt_denoise"])
                    for r in filters),"filter dispatch")
        route["filter"]=expected
        route["dispatches"]=sum(int(r["dispatches"]) for r in filters)
        paths=lines(text,"FrontierPaths")
        # Traversal counts secondary intersections. Attempted counts only
        # path reuse, which is intentionally off for the isolated channels.
        reuse = args.get("rt_reuse", "Off") != "Off"
        require(len(paths)==len(filters) and all(int(r["traversal"])>0 for r in paths)
                and (sum(int(r["attempted"]) for r in paths)>0)==reuse, "missing paths or wrong reuse")
        route["intersections"]=sum(int(r["traversal"]) for r in paths)
        if reuse:
            cells=lines(text,"FrontierCache")
            activity=lines(text,"FrontierRT","cache_queries")
            require(len(cells)==len(activity)==len(paths) and
                    all(int(c["slots"])>0 and not int(c["errors"]) for c in cells),
                    "missing or invalid cache")
            stored=sum(int(r["stored"]) for r in cells)
            hits=sum(int(r["cache_hits"]) for r in activity)
            queries=sum(int(r["cache_queries"]) for r in activity)
            # The 0.60 room is below the 0.65 cache admission threshold.
            # Its 0.85 counterpart must actually publish and reuse radiance.
            if case["scene"]=="window":
                require(stored==hits==queries==0,"glossy suffix cached")
            else:
                require(stored>0 and queries>=hits>0,"cache inactive")
            route.update(stored=stored,queries=queries,hits=hits)
            require(sum(int(r["validated"]) for r in lines(text,"FrontierReuse"))>0 and
                    sum(int(r["guided_draws"]) for r in paths)>0, "missing reuse or guide")
    if mode==RASTER:
        stages=sorted({r["stage"] for r in lines(text,"FrontierSpan") if r["queue"]!="cpu"})
        route["stages"]=stages
        require("FinalColor" in stages and "BloomPrefilter" in stages and
                "ShadowAtlas" in stages and "GBufferPass" in stages,"missing raster passes "+str(stages))
        if args["tvb2"]:
            require("VB2.BinRaster" in stages and "VB2.TriangleFilter" in stages,"missing VB2")
        else:
            require("VB2.BinRaster" not in stages,"unexpected VB2")
    return route



def check_meta(m, case, backend, native, index):
    mode, options, channel = case["mode"],case["settings"],case["view"]
    require(m["pipeline"]=="Frontier" and m["backend"]==backend and m["mode"]==mode and
            m["scene_uploads"]==1 and m["revision"]==index+1 and m["camera"]=="scene" and
            m["channel"]==channel and [m["width"],m["height"]]==case["size"],"backend, view or mode")
    vb = bool(options.get("tvb2"))
    require(m["tvb2_active"]==vb and m["async_visibility"]==(vb and not case["serial"]) and
            m["compute_atlas"]==bool(vb and options.get("atlas")),"visibility path or atlas")
    require(m["exposure"]==options["exposure"] and m["tonemap"]==options["tonemap"] and
            m["bloom_requested"]==bool(options.get("bloom")) and
            abs(m["environment_intensity"]-options["pt_sky"]) < 1e-6 and
            m["environment_yaw_degrees"]==0,"photometric settings")
    for key in ("view_column_major","projection_column_major"):
        matrix=np.array(m[key]).reshape(4,4)
        require(np.isfinite(matrix).all() and abs(np.linalg.det(matrix))>1e-8, "bad "+key)
    if not case["controller"]:
        internal=[int(n*options.get("scale",1)) for n in case["size"]]
        require([m["render_width"],m["render_height"]]==internal,"different internal extent")
    if mode==PT:
        # Primary-hit AOVs return before beauty accumulation. Recording
        # them as converged paths would overstate their sampling evidence.
        primary = channel!="Beauty"
        require(not m.get("pt_diagnostic_terms", 0), "reference diagnostic")
        require(m["max_bounces"]==options["pt_bounces"] and m["seed"]==options["pt_seed"] and
                not m["denoised"] and m["denoiser"]=="none" and m["ray_query"] and
                m["target_spp"]==options["pt_samples"] and bool(m["aov"])==primary and
                m["spp"]==(0 if primary else options["pt_samples"]) and m["converged"]!=primary,
                "reference route")
    if mode==HYBRID:
        filter_id = (FX if native else REBLUR) if options["rt_denoise"] else "none"
        require(m["rt_motion"] and m["rt_wavefront"] and m["ray_query"] and
                m["denoised"]==bool(options["rt_denoise"]) and m["denoiser"]==filter_id and
                m["rt_frames"]==options["rt_frames"] and m["rt_seed"]==options["rt_seed"] and
                m["max_bounces"]==options["rt_bounces"] and m["rays_per_lobe"]==options["rt_samples"],
                "ray path, stream or filter")
        require(m["rt_cache"]==bool(options.get("rt_cache")) and
                m["rt_guiding"]==bool(options.get("rt_guiding")) and
                m["rt_reuse"]==(2 if options.get("rt_reuse")=="PT" else 0) and
                m["rt_adaptive"]==bool(options.get("rt_adaptive")) and
                m["rt_light_tree"]==bool(options.get("rt_light_tree")) and
                m["vb_materials"]==bool(options.get("vb_materials")), "hybrid scheduling")


def inspect(folder, case, backend, native):
    log=(folder/"render.log").read_text(errors="replace")
    route=check_log(log,case,native)
    frames=[json.loads(line) for line in log.splitlines() if line.startswith('{"')]
    require(len(frames)==(17 if case["sequence"] else 1),"missing output")
    files = {"render.log":digest(folder/"render.log"),"request.json":digest(folder/"request.json")}
    poses = read(folder/"poses.json") if case["sequence"] else []
    if poses:
        files["poses.json"]=digest(folder/"poses.json")
    for i,output in enumerate(frames):
        base="image."+str(i) if poses else "image"
        formats = ["png"]
        if case["mode"]!=RASTER:
            formats.append("pfm")
            path=folder/(base+".pfm.json")
            files[path.name]=digest(path)
            meta=read(path)
            require(all(meta[k]==v for k,v in output.items()),"stdout/sidecar mismatch")
            frames[i]=meta
        check_meta(frames[i],case,backend,native,i)
        if poses:
            m=frames[i]
            expected=np.linalg.inv(np.asarray(poses[i]["camera"]).reshape(4,4).T)
            require(m["sequence_frame"]==i and np.allclose(np.asarray(m["view_column_major"]).reshape(4,4).T,
                    expected,atol=LIMITS["matrix"],rtol=0),"sequence changed")
        for fmt in formats:
            path=folder/(base+"."+fmt)
            files[path.name]=digest(path)
            data=pixels(path)
            require(np.isfinite(data).all() and list(data.shape[1::-1])==case["size"],"bad image")
    return frames,route,files


def capture(args):
    require(not args.native or args.backend=="metal","MetalFX requires Metal")
    require((args.backend=="metal" and sys.platform=="darwin") or
            (args.backend=="d3d12" and sys.platform=="win32"),"collect on the native system")
    for key in ("MTL_DEBUG_LAYER","MTL_SHADER_VALIDATION","MGIP_FRONTIER_TIMELINE",
                "MGIP_FRONTIER_NO_FEEDBACK","MGIP_FRONTIER_LEGACY_MDI","MGIP_FRONTIER_TRACE_NO_TIMESTAMPS",
                "MGIP_FRONTIER_UNIFIED_KERNEL","MGIP_FRONTIER_SOAK","MGIP_DISABLE_GPU_CULL","MGIP_LIGHT_SCRIPT",
                "MGIP_LIGHT_STATE","MGIP_LOCAL_LIGHTS_MASK","MGIP_NO_LOCAL_LIGHTS",
                "MGIP_REF_FORCE_DIFFUSE","MGIP_REF_BOUNCES","MGIP_REF_TERMS"):
        require(not os.getenv(key),"disable "+key)
    spec=cases(args.native)
    folder=args.assets.resolve()
    asset_id,inventory=check_inputs(folder,spec)
    os.environ["MGIP_ENVIRONMENT_PATH"]=str(folder/ENV)
    out=args.root.resolve()
    out.mkdir(parents=True,exist_ok=False)
    viewer=args.viewer.resolve(strict=True)
    build=ensure_build(viewer,args.backend,inventory,out)
    lab=Lab(viewer,out,SIZE,folder)
    lab.env["MGIP_FRONTIER_DENOISER"]="metalfx" if args.native else "reblur"
    protocol=dict(version=2,source=build["source"],assets=asset_id,limits=LIMITS,cases=spec)
    save(out/"protocol.json",protocol)
    run=dict(uuid=uuid.uuid4().hex,protocol=digest(out/"protocol.json"),backend=args.backend,native=args.native,
             os=platform.platform(),machine=platform.machine(),python=sys.version,viewer=build["viewer"],
             build=digest(out/"build.json"),cases={})
    device = (["system_profiler","SPDisplaysDataType","-json"] if args.backend=="metal" else
              ["powershell.exe","-NoProfile","-Command","Get-CimInstance Win32_VideoController | "
               "Select-Object Name,DriverVersion,PNPDeviceID | ConvertTo-Json"])
    (out/"device.json").write_bytes(subprocess.check_output(device))
    run["device"]=digest(out/"device.json")
    for name,case in spec.items():
        lab.size=tuple(case["size"])
        for key,enabled in (("MGIP_VB2_SERIAL",case["serial"]),
                            ("MGIP_FRONTIER_TIMELINE",case["mode"]==RASTER)):
            if enabled:
                lab.env[key]="1"
            else:
                lab.env.pop(key,None)
        scene=case["scene"]
        poses=read(folder/(scene+".json")) if case["sequence"] else None
        print("collect",name,flush=True)
        lab.run(scene,name,case["mode"],sequence=poses,**case["settings"])
        _,route,files=inspect(out/name,case,args.backend,args.native)
        record=dict(route=route,files=files,inputs=assets(folder/(scene+".gltf")))
        if case["controller"]:
            record["controller"]=controller_metrics(lab,name)
        run["cases"][name]=record
        save(out/"progress.json",run)
    require(digest(viewer)==run["viewer"] and source_id(inventory=inventory)==protocol["source"] and
            check_inputs(folder,spec)==(asset_id,inventory), "changed binary or input during capture")
    (out/"progress.json").replace(out/"capture.json")
    print(len(spec),args.backend,"MetalFX" if args.native else "matched","captures complete")



def validate_pair(a,b,mode):
    ra,pa=a
    rb,pb=b
    for record,protocol in (a,b):
        require(protocol["version"]==2 and protocol["limits"]==LIMITS and
                protocol["cases"]==cases(record["native"]) and
                set(record["cases"])==set(protocol["cases"]),"protocol, threshold or coverage changed")
        require(record["backend"] in ("metal","d3d12") and
                (not record["native"] or record["backend"]=="metal"),"invalid backend")
    require(ra["uuid"]!=rb["uuid"],"same run")
    require(mode in ("repeat", "cross", "filters"), "unknown comparison")
    for key in ("assets","source","limits"):
        require(pa[key]==pb[key],"different "+key)
    if mode=="cross":
        require(ra["backend"]=="d3d12" and rb["backend"]=="metal" and
                not (ra["native"] or rb["native"]),"need D3D12 and Metal REBLUR runs")
    else:
        require(ra["backend"]==rb["backend"] and ra["viewer"]==rb["viewer"]
                and ra["device"]==rb["device"] and ra["os"]==rb["os"] and
                ra["machine"]==rb["machine"],"different repeat environment")
        if mode=="filters":
            require(not ra["native"] and rb["native"],"need Metal REBLUR then native FX")
        else:
            require(ra["native"]==rb["native"],"repeat changed denoiser")


def load(folder):
    run=read(folder/"capture.json")
    require(digest(folder/"protocol.json")==run["protocol"] and
            digest(folder/"device.json")==run["device"],"changed manifest or device")
    protocol=read(folder/"protocol.json")
    build=read(folder/"build.json")
    require(digest(folder/"build.json")==run["build"] and build["log"]==digest(folder/"build.log") and
            build["viewer"]==run["viewer"] and build["source"]==protocol["source"],"changed build")
    return run,protocol


def verify_case(folder,name,run,case):
    record=run["cases"][name]
    dest=folder/name
    frames,route,files=inspect(dest,case,run["backend"],run["native"])
    require(files==record["files"] and record["route"]==route,"changed capture "+name)
    request=read(dest/"request.json")
    require(request["inputs"]==record["inputs"],"asset mismatch")
    require({k:v for k,v in (x.split("=",1) for x in request["command"] if "=" in x
                              and not x.startswith("-") and "/" not in x and "\\" not in x)} ==
            {k:str(v) for k,v in dict(pipeline="Frontier",frontier_mode=case["mode"],
                                      **case["settings"]).items()},"command changed "+name)
    if case["controller"]:
        from types import SimpleNamespace
        require(json.loads(json.dumps(controller_metrics(SimpleNamespace(root=folder),name,record=False))) ==
                record["controller"], "changed feedback report")
    return frames


def match_frame(a,b):
    common=("camera","projection_column_major","view_column_major","channel","width","height","color_space",
            "exposure","tonemap","bloom_requested","taa_requested","environment_intensity","environment_yaw_degrees",
            "materials","textures","primitives","nodes","sequence_frame","revision","camera_cut_serial","ray_bias",
            "ray_distance","max_bounces","rays_per_lobe","pt_seed","seed","rt_seed","spp","target_spp",
            "samples_per_dispatch","rt_frames","denoised","render_width","render_height")
    for key in common:
        if key.endswith("_column_major"):
            require(np.allclose(a[key],b[key],atol=LIMITS["matrix"],rtol=0),"different "+key)
        else:
            require(a.get(key)==b.get(key),"different "+key)


def metric(a,b):
    from frontier_preview import difference
    require(np.isfinite(a).all() and np.isfinite(b).all(),"nonfinite image")
    row=difference(a,b)
    row["signed_mean"]=float(np.mean(b-a,dtype=np.float64))
    row["lost_bright"]=float(np.mean((b.max(axis=2)<.001) & (a.max(axis=2)>.1)))
    row["new_bright"]=float(np.mean((a.max(axis=2)<.001) & (b.max(axis=2)>.1)))
    return row


def threshold(case,fmt):
    if fmt=="png":
        return "display"
    channel=case["view"]
    if channel=="Normal":
        return "normal"
    if channel in ("Motion","ReflectionMotion"):
        return "motion"
    if channel=="Depth":
        return "depth"
    if channel in ATTRIBUTES or channel=="Visibility":
        return "surface"
    return "linear"


def check_control(folder,run):
    if run["native"]:
        return {}
    checks={}
    for view in VIEWS:
        for name,route,fmt,limit in (("rt-Normal","serial","pfm","serial"),
                                      ("rt-Normal","hw","pfm","normal"),
                                      ("raster-Shaded","hw","png","display"),
                                      ("raster-Shaded","serial","png","serial")):
            base=view+"-"+name+"-"
            a,b=(pixels(folder/(base+s)/("image."+fmt)) for s in ("async",route))
            value=metric(a,b)
            require(value["mae"]<=LIMITS[limit] and value["lost_bright"]<=LIMITS["lost_bright"],
                    "local control "+base+route+" "+str(value))
            checks[base+route]=value
    return checks


def compare(args):
    paths=[args.left.resolve(),args.right.resolve()]
    runs=[load(p) for p in paths]
    validate_pair(*runs,args.mode)
    a,b=(item[0] for item in runs)
    out=args.output
    out.mkdir(parents=True,exist_ok=False)
    ids=[digest(p/"capture.json") for p in paths]
    issues=[]
    summary=dict(mode=args.mode,inputs=ids,backends=[a["backend"],b["backend"]],
                 limits=LIMITS,issues=issues,controls=[],images={},aggregates={},feedback=[])
    if args.mode=="cross":
        # Recompute both noise floors from their full captures. A detached
        # JSON "passed" flag cannot establish independent measurements.
        require(args.repeat and len(args.repeat)==2,"supply a second capture from each host")
        summary["repeat_reports"]=[]
        for i,other in enumerate(args.repeat):
            from types import SimpleNamespace
            directory=out/("repeat-"+summary["backends"][i])
            compare(SimpleNamespace(left=paths[i],right=other,output=directory,mode="repeat"))
            summary["repeat_reports"].append(digest(directory/"comparison.json"))
    summary["controls"]=[check_control(root,run) for root,run in zip(paths,(a,b))]
    groups={}
    for name,case in runs[1][1]["cases"].items():
        require(runs[0][1]["cases"][name]==case,"different case")
        frames=[verify_case(p,name,r,case) for p,r in zip(paths,(a,b))]
        one,two=(r["cases"][name] for r in (a,b))
        require(one["inputs"]==two["inputs"],"different scene inputs "+name)
        if case["sequence"]:
            require(read(paths[0]/name/"poses.json")==read(paths[1]/name/"poses.json"),"different motion")
        if case["controller"]:
            # Compare controller responses, never pair pixels across different
            # feedback histories, even if the two last extents happen to agree.
            summary["feedback"]=[x["controller"] for x in (one,two)]
            continue
        prior={}
        for i,(first,last) in enumerate(zip(*frames)):
            match_frame(first,last)
            prefix="image."+str(i) if case["sequence"] else "image"
            for kind in (["png"] if case["mode"]==RASTER else ["pfm","png"]):
                tag=f"{name}-{i}-{kind}"
                images=[pixels(root/name/(prefix+"."+kind)) for root in paths]
                row=metric(*images)
                rule=threshold(case,kind)
                row["units"]=rule
                if kind in prior:
                    delta=[img-old for img,old in zip(images,prior[kind])]
                    row["temporal_mae"]=metric(*delta)["mae"]
                prior[kind]=images
                summary["images"][tag]=row
                if case["aggregate"]:
                    key=case["aggregate"]+"-"+kind
                    group=groups.setdefault(key,dict(sums=np.zeros((2,*images[0].shape),np.float64),
                                                     means=[],rule=rule))
                    group["sums"]+=np.stack(images)
                    group["means"].append([float(np.mean(img,dtype=np.float64)) for img in images])
                if args.mode!="filters" and (row["mae"]>LIMITS[rule] or
                   row["lost_bright"]>LIMITS["lost_bright"] or row.get("temporal_mae",0)>LIMITS["temporal"]):
                    issues.append(tag)
                if i in (0,8,16) or tag in issues:
                    from frontier_lab import heatmap
                    heatmap(out,tag,*images)
    for key,g in groups.items():
        means=np.asarray(g["means"])
        require(means.shape==(8,2),"missing independent stream")
        bias=means[:,1]-means[:,0]
        half=2.364624252*float(bias.std(ddof=1))/np.sqrt(8)
        interval=[float(bias.mean()-half),float(bias.mean()+half)]
        row=metric(*(g["sums"]/8))
        row.update(mean_ci95=interval,variance=means.var(axis=0,ddof=1).tolist(),seeds=SEEDS)
        summary["aggregates"][key]=row
        if max(map(abs,interval))>LIMITS[g["rule"]] or row["mae"]>LIMITS[g["rule"]]:
            issues.append(key)
    # Only 'cross' can establish paired backend acceptance. Different
    # denoisers are reported as a separate measurement, never as parity.
    summary["passed"]=not issues and args.mode!="filters"
    summary["cross_backend_passed"]=args.mode=="cross" and summary["passed"]
    save(out/"comparison.json",summary)
    print(args.mode,len(summary["images"]),"images",len(issues),"issues")
    require(not issues,"out of bounds "+str(issues[:8]))



def rejection_tests():
    # Mutations of local synthetic manifests only. No case here represents
    # a remote capture or a successful cross-backend comparison.
    import copy
    p=dict(cases=cases(),source="a",assets="b",limits=LIMITS,version=2)
    r=dict(uuid="x",backend="metal",viewer="c",device="d",machine="arm64",os="OS",native=False,cases=p["cases"])
    other=copy.deepcopy(r)
    other["uuid"]="y"
    validate_pair((r,p),(other,p),"repeat")
    rejected=[]
    def fails(name,fn):
        try:
            fn()
        except ValueError:
            rejected.append(name)
        else:
            raise AssertionError("accepted "+name)
    fails("self",lambda:validate_pair((r,p),(r,p),"repeat"))
    fails("same-backend",lambda:validate_pair((r,p),(other,p),"cross"))
    for k,v in (("limits",dict(LIMITS,normal=.2)),("source","x"),("assets","x"),("cases",{})):
        fails(k,lambda:validate_pair((r,p),(other,dict(p,**{k:v})),"repeat"))
    for k,v in (("viewer","new"),("device","other"),("os","other"),("machine","other")):
        fails(k,lambda:validate_pair((r,p),(dict(other,**{k:v}),p),"repeat"))
    fails("different-filter",lambda:validate_pair((r,p),(other,p),"filters"))
    fails("wrong-version",lambda:validate_pair((r,p),(other,dict(p,version=1)),"repeat"))
    from tempfile import TemporaryDirectory
    with TemporaryDirectory() as temp:
        root=Path(temp)
        (root/"CMakeLists.txt").write_bytes(b"file")
        catalog={"CMakeLists.txt":digest(root/"CMakeLists.txt")}
        source_id(root,catalog)
        (root/"shaders").mkdir()
        extra=root/"shaders"/"other.slang"
        extra.write_bytes(b"source")
        fails("unexpected-shader",lambda:source_id(root,catalog))
        catalog["shaders/other.slang"]=digest(extra)
        source_id(root,catalog)
        extra.write_bytes(b"changed")
        fails("modified-shader",lambda:source_id(root,catalog))
        extra.unlink()
        fails("missing-shader",lambda:source_id(root,catalog))
    frame=dict(view_column_major=list(range(16)),projection_column_major=list(range(16)),
               seed=1,revision=2,exposure=1,render_width=320)
    for k in ("seed","revision","exposure","render_width","projection_column_major","view_column_major"):
        fails(k,lambda:match_frame(frame,dict(frame,**{k:np.ones(16) if k.endswith("_major") else 0})))
    print(len(rejected),"invalid inputs rejected",rejected)


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    sub=cli.add_subparsers(dest="action",required=True)
    c=sub.add_parser("capture")
    c.add_argument("viewer",type=Path)
    c.add_argument("assets",type=Path)
    c.add_argument("root",type=Path)
    c.add_argument("--backend",choices=("metal","d3d12"),required=True)
    c.add_argument("--native",action="store_true")
    p=sub.add_parser("compare")
    p.add_argument("left",type=Path)
    p.add_argument("right",type=Path)
    p.add_argument("output",type=Path)
    p.add_argument("--mode",choices=("cross","repeat","filters"),required=True)
    p.add_argument("--repeat",nargs=2,type=Path,metavar=("D3D12_SECOND_CAPTURE","METAL_SECOND_CAPTURE"),
                   help="the independent raw captures for cross-backend comparison")
    sub.add_parser("negative-tests")
    options=cli.parse_args()
    if options.action=="capture":
        capture(options)
    elif options.action=="compare":
        compare(options)
    else:
        rejection_tests()
