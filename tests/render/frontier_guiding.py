"""World-space guiding. No denoising, temporal upscaling or tone curve."""
import argparse
from pathlib import Path

import numpy as np

from frontier_bsdf import SEEDS, interval
from frontier_cache import dynamic_room, cache_room, cache_log
from frontier_fixtures import camera, save
from frontier_lab import Lab, require
from frontier_restir import settings
from frontier_wavefront import lines


def guide_log(lab,name):
    log=(lab.root/name/"render.log").read_text()
    rows=[{k:int(v) for k,v in row.items()} for row in lines(log,"FrontierGuide")]
    require(len(rows)>1,name+" guiding not executed")
    for i,g in enumerate(rows):
        require(g["frame"]==i and not g["errors"],name+" corrupt training")
        g["trials"]=sum(g["train"+str(k)] for k in range(4))
        g["active"]=sum(g["active"+str(k)] for k in range(4))
        g["draws"]=sum(g["draw"+str(k)] for k in range(4))
        require(g["trials"]==g["accepted"]+g["collisions"]<=65536 and g["stored"]<=g["accepted"]
                and g["stored"]+g["retained"]<=32768,name+" trial ownership")
        require(g["draws"]<=g["active"] and
                g["active"]+g["cold"]+g["missing"]+g["reset"]==g["queries"],name+" lookup accounting")
    require(rows[0]["reset"]==rows[0]["queries"] and rows[0]["stored"]>0,name+" stale proposal")
    return rows


def guiding(**changes):
    opts=settings(rt_frames=16,rt_reuse="Off",rt_guiding=1,rt_bounces=4,pt_sky=0)
    opts.update(changes)
    return opts


def records(lab):
    result={}
    values={}
    for view in ("GuideStats","GuideGrid","GuideDirection"):
        img,meta=lab.run("window",view,**guiding(rt_view=view))
        require(meta["rt_guiding"] and meta["rt_reuse"]==0 and not meta["rt_cache"],"training dependency")
        require(np.all(img.reshape(-1,3)[32768:]==0),"exposed unrelated history")
        values[view]=img.reshape(-1,3)[:32768]
        result[view]=guide_log(lab,view)
    stats,grid,direction=values.values()
    mass=stats[:,2]>0
    require(mass.sum()>100 and stats[:,0].max()<=256 and stats[:,1].max()<=32 and
            stats[:,1].max()>0 and np.all(stats>=0),"population, energy or age")
    require(np.all(grid==np.floor(grid)) and np.all(abs(grid)<=14) and np.any(grid<0),"world address")
    require(np.all(np.linalg.norm(direction[mass,:2],axis=1)<=1.001) and
            np.all((direction[:,2]>=0)&(direction[:,2]<=3)) and
            np.linalg.norm(direction[mass,:2],axis=1).max()>.5,"conditional distribution")
    rows=result["GuideStats"]
    require(all(sum(g["train"+str(i)] for g in rows)>0 and
                sum(g["draw"+str(i)] for g in rows)>0 for i in range(4)),"missing depth")
    require(sum(g["collisions"] for g in rows)>0,"hash conflict not exercised")
    # Multisample paths, replay evaluations and temporal history must never
    # change what the first, fresh path contributed to the guide.
    for name,extra in (("additional",dict(rt_samples=3)),("replay",dict(rt_reuse="PT")),
                       ("queue",dict(rt_wavefront=1,rt_queue_capacity=4096))):
        img,_=lab.run("window",name,**guiding(rt_view="GuideStats",**extra))
        result[name]=guide_log(lab,name)
        require(np.array_equal(img.reshape(-1,3)[:32768],stats),name+" self training or order dependence")
    cache_room(lab)
    lab.run("roughRoom","cache",**guiding(rt_cache=1,rt_reuse="PT"))
    result["cache"]=guide_log(lab,"cache")
    hits=cache_log(lab,"cache")
    require(sum(g["excluded_cached"] for g in result["cache"])>0 and
            all(t["excluded_cached"]<=c["hits"] for t,c in zip(result["cache"],hits)),
            "cache reads not excluded from training")
    result["lit_slots"]=int(mass.sum())
    return result


def movement(lab):
    shots=dynamic_room(lab.scenes)
    node=shots[27]["translations"][0]["node"]
    shots[4]["deformations"]=[dict(node=node,stretch=[1.8,1,1])]
    shots[6]["deformations"]=[dict(node=node,stretch=[1,1,1])]
    off=lab.run("cacheMotion","no-guide",sequence=shots,**guiding(rt_frames=1,rt_guiding=0))
    on=lab.run("cacheMotion","movement",sequence=shots,**guiding(rt_frames=1))
    rows=guide_log(lab,"movement")
    save(lab.root/"moving.json",rows)
    for i in (0,4,6,16,21,27,33,39):
        g=rows[i]
        require(g["reset"]==g["queries"]>0 and not g["active"] and np.array_equal(off[i][0],on[i][0]),
                f"stale record at edit {i}")
    require(all(np.max(on[i][0])==0 for i in range(16,21)),"dark frame")
    for i in (8,12):
        require(rows[i]["draws"]>0 and not rows[i]["reset"] and not np.array_equal(off[i][0],on[i][0]),
                "lost world distribution on camera cut")
    for i in (4,6):
        require(on[i][1]["deformed_nodes"]==1,"unchanged geometry")
    poses=[dict(camera=camera((0,0,6),target=(0,0,10) if 6<=i<40 else (0,0,0))) for i in range(45)]
    fresh=lab.run("cacheMotion","return",sequence=poses,**guiding(rt_frames=1))
    retired=guide_log(lab,"return")
    require(retired[5]["draws"]>0 and retired[6]["retained"]>0 and retired[6]["trials"]==0,
            "not looking away")
    require(sum(g["expired"] for g in retired)>0 and retired[39]["retained"]==0 and
            retired[40]["active"]==0 and retired[41]["active"]>0,"age policy")
    require(np.all(fresh[39][0]==0) and np.max(fresh[40][0])>0,"camera return")
    return dict(motion=rows,retirement=retired)



def probability(lab):
    weights=np.zeros(33)
    weights[[0,7,10,19,24,31]]=[1,2,5,8,12,4]
    mixture=.4
    a2=.7**4
    output=dict(seeds=SEEDS)
    samples=[]
    for seed in SEEDS:
        img,_=lab.run("balls","pdf-"+str(seed),**guiding(rt_view="GuideTest",rt_bounces=1,
                         rt_seed=seed,rt_guiding=0,rt_frames=1))
        samples.append(img.reshape(-1,6,lab.size[0],3).transpose(1,0,2,3).reshape(6,-1,3))
    samples=np.asarray(samples,dtype=np.float64)
    require(np.all(samples[:,4]==[0,1,0]),"density assigned to discrete mirror or guide on delta")
    require(not samples[:,5].any(),"empty guide must retain the original BSDF proposal")

    # At normal incidence reflection maps H.z^2 to (1+L.z)/2.
    # Analytic GGX CDF in H.z^2 includes absorption below the horizon.
    t=(1+np.sqrt(1-np.arange(5)/4))/2
    cdf=a2*t/(1+(a2-1)*t)
    ggx=np.r_[np.repeat(-np.diff(cdf)/8,8),cdf[-1]]
    for i,p in enumerate((0,.25)):
        obs=samples[:,2*i].reshape(-1,3)
        density,pdf,energy=samples[:,2*i+1].reshape(-1,3).T
        bins,branch,z=obs.T
        bins=bins.astype(int)
        base=np.r_[np.full(32,1/32),0]
        exact=(1-p)*((1-mixture)*base+mixture*weights/32)+p*ggx
        expected_branches=np.array([(1-p)*(1-mixture),(1-p)*mixture,p])
        counts=np.bincount(bins,minlength=33)/len(bins)
        events=np.bincount(branch.astype(int),minlength=3)/len(branch)
        cosine=np.maximum(0,z)/np.pi
        guided=weights[bins]*cosine
        gloss=np.where(z>0,a2/(4*np.pi*(1+(a2-1)*(1+z)*.5)**2),0.)
        mixed=(1-p)*((1-mixture)*cosine+mixture*guided)+p*gloss
        probability_error=float(np.max(abs(exact-counts)))
        branch_error=float(np.max(abs(expected_branches-events)))
        density_error=float(np.max(abs(guided-density)/(1+guided)))
        mixture_error=float(np.max(abs(mixed-pdf)/(1+mixed)))
        # Integrate BRDF*cos over solid angle, independently from the proposal.
        nl=(np.arange(262144)+.5)/262144
        vh=np.sqrt(.5*(1+nl))
        legacy_diffuse=.7*.96*(1-(1-nl)**5)*nl/np.pi
        # At normal incidence the reciprocal, normalized diffuse model
        # returns albedo times dielectric transmission. Integrate the
        # angular term separately and check its normalization too.
        from frontier_quality_furnace import transmittance
        alpha=np.sqrt(a2)
        norm=1-(alpha+1/7)/(21*(alpha+1/7+16*a2))-.15*alpha/(1+80*a2)
        diffuse=.7*.96*transmittance(alpha,nl)*nl/(np.pi*norm)
        require(abs(2*np.pi*diffuse.mean()-.7*.96)<.004,"diffuse normalization")
        d=a2/(np.pi*(1+(a2-1)*vh**2)**2)
        g=2*nl/(nl+np.sqrt(a2+(1-a2)*nl**2))
        f=.04+.96*(1-vh)**5
        expected_energy=float(2*np.pi*(diffuse+(d*g*f/4 if i else 0)).mean())
        legacy=float(2*np.pi*(legacy_diffuse+(d*g*f/4 if i else 0)).mean())
        estimates=energy.reshape(len(SEEDS),-1).mean(axis=1)
        ci=interval(estimates-expected_energy)
        output[("diffuse","mixed")[i]]=dict(samples=len(bins),frequency=counts.tolist(),exact=exact.tolist(),
           branch=events.tolist(),probability_error=probability_error,branch_error=branch_error,
           legacy_expected=legacy,legacy_bias=interval(estimates-legacy),
           density_error=density_error,mixture_error=mixture_error,expected_energy=expected_energy,energy_bias=ci)
        save(lab.root/"probability.json",output)
        require(probability_error<.002 and branch_error<.002,"angular mass or branch frequency")
        require(density_error<.002 and mixture_error<.002,"conditional or mixture density")
        require(max(map(abs,ci["ci95"]))<.004,"BSDF energy bias")
        require(not np.any((branch==1)&(weights[bins]==0)) and np.all(counts[:32]>0),"support")
        require(bool(counts[32])==bool(p) and not np.any(energy[bins==32]),"absorption event")
    return output



def main():
    tests=dict(records=records,movement=movement,probability=probability)
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root",type=Path)
    parser.add_argument("--test",choices=tests,default="records")
    args=parser.parse_args()
    size=(1024,768) if args.test=="probability" else (257,131) if args.test=="records" else (97,55)
    result=tests[args.test](Lab(args.viewer,args.root,size))
    save(args.root/(args.test+".json"),result)
    print(args.test,"passed")


if __name__=="__main__":
    main()
