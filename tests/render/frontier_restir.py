"""Path-space RIS checks against a finite CPU integral and independent render runs."""
import argparse
import itertools
from pathlib import Path
import numpy as np

from frontier_bsdf import SEEDS, interval
from frontier_fixtures import save
from frontier_lab import Lab, require
from frontier_wavefront import lines


def enumerate_paths():
    measure=np.array([1,2,3,2])/8
    probability=np.array([4,2,1,1])/8
    rgb=np.array([[0,0,0],[.25,.5,1],[1,2,.125],[2,.25,.5]])
    target=.02+rgb@np.array([.2126,.7152,.0722])
    raw=target*measure/probability
    result={"integral":measure@rgb}
    # Sum all source strings, including repeated identities. Marginalize
    # the reservoir replacement coins with their exact conditional masses.
    counts=np.zeros((2,4))
    sums=np.zeros(2)
    for seq in itertools.product(range(4),repeat=3):
        p=probability[list(seq)].prod()
        total=raw[list(seq)].sum()
        sums[0]+=p*total
        for x in seq:
            selected=p*raw[x]/total
            counts[0,x]+=selected
            dest=(x+2)%4
            w=total*target[dest]*measure[dest]/(target[x]*measure[x])
            for k,mass in enumerate(probability):
                pp=selected*mass
                sums[1]+=pp*(w+raw[k])
                counts[1,dest]+=pp*w/(w+raw[k])
                counts[1,k]+=pp*raw[k]/(w+raw[k])
    result["probabilities"]=counts
    result["sums"]=sums
    return result


def distribution(lab):
    exact=enumerate_paths()
    output=dict(cpu={k:v.tolist() for k,v in exact.items()},seeds=SEEDS)
    results=[]
    for seed in SEEDS:
        img,_=lab.run("balls",f"reservoir-{seed}",rt_frames=1,rt_samples=1,rt_bounces=1,
                      rt_view="ReservoirTest",rt_seed=seed,rt_denoise=0)
        results.append(img.reshape(-1,6,lab.size[0],3).transpose(1,0,2,3).reshape(6,-1,3))
    a=np.asarray(results,dtype=np.float64)
    require(np.all(a[:,4]==[1,0,0]),"zero PDF, singular transform or null weight")
    x=np.array([.1,.2,1.75])
    y=np.array([.6,.3,.9])
    jac=(y[2]/x[2])*(np.linalg.norm(x)/np.linalg.norm(y))**3
    require(np.allclose(a[:,5],[jac,1,1],atol=.002,rtol=0),"reciprocal shift or MIS")
    output["jacobian"]=dict(expected=jac,gpu=a[0,5,0].tolist())
    for i,stage in enumerate(("GI","PT")):
        row=a[:,2*i].reshape(-1,3)
        require(np.all(row[:,2]==3+i),"reservoir multiplicity")
        freq=np.bincount(row[:,0].astype(int),minlength=4)/len(row)
        require(len(freq)==4,"out-of-domain path")
        freq_error=float(abs(freq-exact["probabilities"][i]).max())
        sum_error=float(abs(row[:,1].mean()-exact["sums"][i]))
        value=a[:,2*i+1].mean(axis=1)
        err=float(abs(value.mean(axis=0)-exact["integral"]).max())
        output[stage]=dict(frequency=freq.tolist(),trials=len(row),frequency_error=freq_error,
                          weight_sum_error=sum_error,mean_error=err,
                          rgb=[interval(channel) for channel in value.T])
        save(lab.root/"distribution.json",output)
        require(freq_error<.005 and sum_error<.035 and err<.012,stage+" distribution or integral")
    return output


def reuse_stats(lab,name):
    log=(lab.root/name/"render.log").read_text()
    values=[{k:int(v) for k,v in row.items()} for row in lines(log,"FrontierReuse")]
    require(values,name+" missing reservoir counters")
    for i,r in enumerate(values):
        require(r["frame"]==i and r["initial"]==r["resolved"] and not r["mismatch"],
                f"{name} invalid replay at {i}")
        require(r["age"]<16 and (r["age"]==0 or i%16),name+" stale generation")
    return values


def settings(**changes):
    options=dict(rt_denoise=0,rt_restir=0,rt_view="Noisy",rt_adaptive=0,rt_cache=0,rt_guiding=0,
                 rt_samples=1,rt_frames=20,rt_bounces=3,rt_reuse="GI",rt_seed=71)
    options.update(changes)
    return options


def stages(lab):
    result={}
    base,_=lab.run("window","disabled",**settings(rt_reuse="Off"))
    images={}
    for a,b,c in itertools.product((0,1),repeat=3):
        name=f"t{a}s{b}v{c}"
        img,info=lab.run("window",name,**settings(rt_reuse_temporal=a,rt_reuse_spatial=b,rt_reuse_validate=c))
        for k,val in zip(("rt_reuse_temporal","rt_reuse_spatial","rt_reuse_validate"),(a,b,c)):
            require(info[k]==bool(val),"unexpected toggle "+k)
        stats=reuse_stats(lab,name)
        result[name]=stats
        images[a,b,c]=img
        require(bool(sum(r["temporal"] for r in stats))==bool(a),name+" temporal state")
        require(bool(sum(r["spatial"] for r in stats))==bool(b),name+" spatial state")
        require(bool(sum(r["validated"] for r in stats))==bool((a or b) and c),name+" validation state")
        require(not stats[0]["temporal"] and not stats[16]["temporal"] and stats[16]["age"]==0,
                name+" preceding generation leaked")
        if b:
            require(stats[0]["spatial"]>0 and sum(r["normal"] for r in stats)>0 and
                    sum(r["depth"]+r["instance"] for r in stats)>0,"current frame neighbors")
        if not a+b:
            require(np.array_equal(img,base),name+" fresh path changed")
        else:
            require(not np.array_equal(img,base),name+" no resampling")
        if c:
            require(np.array_equal(img,images[a,b,0]),name+" revalidation changed valid paths")
    from frontier_cache import dynamic_room
    shots=dynamic_room(lab.scenes)
    node=shots[27]["translations"][0]["node"]
    shots[4]["deformations"]=[dict(node=node,stretch=[2,1,.8])]
    shots[6]["deformations"]=[dict(node=node,stretch=[1,1,1])]
    opts=settings(rt_frames=1,pt_sky=0,rt_reuse_spatial=0)
    original=lab.run("cacheMotion","ordinary",sequence=shots,**dict(opts,rt_reuse="Off"))
    current=lab.run("cacheMotion","changes",sequence=shots,**opts)
    rows=reuse_stats(lab,"changes")
    # After the light change at 21, history remains valid until the next
    # cut at 33. Frame 32 must still discard the previous generation.
    require(rows[31]["temporal"] > 0 and rows[32]["temporal"] == 0 and rows[32]["age"] == 0,
            "camera or light reset moved the reservoir generation boundary")
    result["changes"]=rows
    save(lab.root/"stages.json",result)
    for i in (0,4,6,8,12,16,21,27,33,39):
        require(not rows[i]["temporal"] and np.array_equal(current[i][0],original[i][0]),
                f"accepted stale path at frame {i}")
    for i in (4,6):
        require(current[i][1]["deformed_nodes"]==1 and rows[i]["deformation"]+rows[i]["reset"]>0,
                "deformation history")
    require(rows[27]["motion"]>0 and rows[8]["reset"]>0 and rows[12]["reset"]>0,"motion or cut")
    require(rows[28]["temporal"]>0 and rows[29]["age"]>0,"disocclusion recovery")
    require(all(np.max(current[i][0])==0 for i in range(16,21)),"stale light")
    require(sum(r["deformation"] for r in rows)>0,"missing deformation rejection")
    return result




def shift_room(root):
    from frontier_fixtures import Scene
    from frontier_media import glass
    f=Scene(root,"shifts")
    f.add(f.material((.55,.5,.48),.84), (0,0,2), (11,6,10), "inside")
    f.add(f.material((.85,)*3,.045,1), (-1.86,0,.4), (2.8,3.6,.1))
    f.add(glass(f,tint=(.92,.95,1)), (1.86,0,.4), (2.8,3.6,.18))
    f.add(f.material((.35,.11,.06), .35), (0,-1.6,-1), (.73,)*3, "sphere")
    f.add(f.material((.03,)*3, .8,emit=(1,.85,.67)), (.6,2.91,4), (5,.05,4))
    f.add(f.material((.12,.22,.45),.75), (2.8,.12,-2.8), (1.9,4,.08))
    f.finish("Left mirror, right closed dielectric. Both see a diffuse room with a ceiling emitter.")
    f=Scene(root,"noAnchor")
    f.add(f.material((.8,)*3,.035,1),(0,0,0),(20,12,.1))
    f.finish("One sharp reflector, no invertible diffuse vertex.")


def shifts(lab):
    shift_room(lab.scenes)
    result={}
    def render(scene,name,mapping,**opts):
        img,info=lab.run(scene,name,**settings(rt_reuse="PT",rt_shift=mapping,rt_frames=10,**opts))
        require(info["rt_shift"]==["Replay","Reconnect","Hybrid"].index(mapping),"wrong mapping")
        raw=lines((lab.root/name/"render.log").read_text(),"FrontierShift")
        # Two additional submitted frames flush the delayed GPU slots.
        require([int(row["frame"]) for row in raw][:8]==list(range(8)),name+" lost counters")
        r={key:sum(int(x[key]) for x in raw) for key in raw[0] if key!="frame"}
        reuse=reuse_stats(lab,name)
        r["spatial"]=sum(t["spatial"] for t in reuse)
        result[name]=r
        save(lab.root/"shifts.json",result)
        require(r["spatial"]>0 and r["invalid"]==0 and
                r["pairs"]==r["spatial"]*(mapping!="Replay"),name+" pair accounting")
        require(r["forward"]+r["reverse"]==sum(r["depth"+str(i)] for i in range(4)) and
                2*r["pairs"]==sum(r["depth"+str(i)]+r["fallback"+str(i)] for i in range(4)),
                name+" depth counters")
        return img
    ref,_=lab.run("noAnchor","fresh",**settings(rt_reuse="Off",rt_bounces=1,rt_frames=10,pt_sky=1))
    fresh=render("noAnchor","unsupported","Reconnect",rt_bounces=1,rt_reuse_temporal=0,pt_sky=1)
    m=result["unsupported"]
    require(np.array_equal(fresh,ref) and np.max(ref)>0 and m["pairs"]==m["fresh"] and not m["selected"],
            "lost the full new contribution on non-invertible paths")
    for k in range(1,5):
        key=f"depth{k}"
        render("shifts",key,"Reconnect",rt_bounces=k,rt_reuse_temporal=0)
        r=result[key]
        for i in range(4):
            require(bool(r["depth"+str(i)])==(i<k) and bool(r["fallback"+str(i)])==(i<k),
                    key+" unsupported depth")
    images=[]
    for mode in ("Replay","Reconnect","Hybrid"):
        img=render("shifts",mode,mode,rt_bounces=4,rt_reuse_validate=1)
        wave=render("shifts",mode+"-wave",mode,rt_bounces=4,rt_reuse_validate=0,rt_wavefront=1,
                    rt_queue_capacity=256)
        require(np.array_equal(img,wave),mode+" changed with queue scheduling or final validation")
        require(all(not np.array_equal(img,other) for other in images),"identical mapping output")
        images.append(img)
        if mode!="Replay":
            for field in ("glass","sharp","emitter","glass_failed","sharp_failed","emitter_failed",
                          "blocked","unsupported","terminated","partial","changed_prefix","selected","forward","reverse"):
                require(result[mode][field]>0,mode+" untested "+field)
    return result



def main():
    tests=dict(distribution=distribution,stages=stages,shifts=shifts)
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--test",choices=tests,default="distribution")
    args=parser.parse_args()
    size=(2048,1536) if args.test=="distribution" else (97,55)
    output=tests[args.test](Lab(args.viewer,args.root,size))
    save(args.root/(args.test+".json"),output)
    print(args.test,"passed")


if __name__=="__main__":
    main()
