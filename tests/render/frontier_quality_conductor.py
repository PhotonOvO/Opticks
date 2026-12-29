"""Integrate the Hybrid conductor lobe and render a unit-radiance enclosure."""
from argparse import ArgumentParser
from pathlib import Path
import re

import numpy as np
from numpy.polynomial.polynomial import polyval2d, polyvander2d

from frontier_fixtures import Scene, camera, save
from frontier_lab import Lab, require
from frontier_quality_furnace import eval_ggx, transmittance


def regenerate():
    # Fit unit-Fresnel scattering only, without scene data or rendered targets.
    a, v = np.meshgrid(np.geomspace(.002,1,57), np.geomspace(.0001,1,76))
    a, v = a.ravel(), v.ravel()
    deficit = 1-eval_ggx(a,v,112)[1]
    q = v/(a+v)
    basis = polyvander2d(2*a-1,2*q-1,[4,6])*(q*(1-q)**2)[:,None]
    # The angular model divides by the escaping fraction, so minimize
    # relative error in this integral, not absolute error in the deficit.
    weight=1/(1-deficit)
    return np.linalg.lstsq(basis*weight[:,None],deficit*weight,rcond=None)[0].reshape(5,7)


def integrate():
    code = (Path(__file__).resolve().parents[2]/"shaders/intro/frontier_transport.slang").read_text()
    rows = re.findall(r"float2 p[0-4]=([^;]+);",code)
    coeff = np.array([[float(f) for f in re.findall(r"(-?\d+\.\d+)f", row)] for row in rows])
    require(coeff.shape==(5,7) and np.allclose(coeff,regenerate(),rtol=1e-5,atol=1e-6),
            "stale GGX coefficients")
    a, v = np.meshgrid(np.geomspace(.002,1.,47),np.geomspace(.0001,1.,51))
    grazing, single = [x.reshape(a.shape) for x in eval_ggx(a.ravel(),v.ravel(),192)]

    def loss(a, u):
        q = u/(u+a)
        return np.clip(q*(1-q)**2*polyval2d(2*a-1,2*q-1,coeff),0,1)

    nodes, weights = np.polynomial.legendre.leggauss(96)
    u = .5*(nodes+1)
    A, U = np.meshgrid(a[0],u)
    integral = (u*weights)@loss(A,U)
    y = 2*a-1
    average = a*a*(1.19619009+y*(-.95234891+y*(.57123547+
                   y*(-.44064341+y*(.3225664-.10567418*y)))))
    # Also bound the dielectric flux at all view angles. The dielectric
    # response is affine in F0, so both endpoints enclose every IOR.
    norm=1-(a+1/7)/(21*(a+1/7+16*a*a))-.15*a/(1+80*a*a)
    base=transmittance(a,v)*((u*weights)@transmittance(A,U))/norm
    recovered=(np.minimum(loss(a,v)[:,:,None],loss(A,U).T[None,:,:])@(u*weights))
    for f0 in (0.,.04,1.):
        flux=(1-f0)*(base+grazing)+f0*(single+recovered)
        print("dielectric",f0,flux.min(),flux.max())
        require(flux.min()>=0 and flux.max()<=1.005,"dielectric energy")
    angular = single/(1-loss(a,v))
    print("directional compensation",angular.min(),angular.max())
    require(angular.min()>=.95 and angular.max()<=1.005,"directional white integral")
    total = single+loss(a,v)*integral/average
    print("single and multiple scattering",single.min(),total.min(),total.max())
    require(total.min()>=.95 and total.max()<=1.005, "white furnace integral")


def capture(viewer, output):
    scenes = output/"scenes"
    scenes.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,output,(160,90),scenes=scenes)
    report = {}
    for rough in (.045,.32,.7,1.):
        name = "white-"+str(rough)
        f = Scene(scenes,name)
        f.doc["cameras"][0]["perspective"]["aspectRatio"] = 16/9
        f.doc["nodes"][0]["matrix"] = camera((0,0,6))
        f.add(f.material((1.,)*3,rough,1.),(0,0,-.05),(32,32,.1))
        f.add(f.material((0.,)*3,emit=(1.,)*3,doubleSided=True),size=(20,20,20),kind="inside")
        f.finish("Perfect white conductor inside a unit radiance enclosure")
        for vb in (0,1):
            key = f"{name}-{vb}"
            frames = lab.run(name,key,rt_view="DirectSpecular",tvb2=vb,rt_samples=4,
                             rt_motion=0,rt_bounces=3,rt_frames=1,cycles_lights=1,
                             sequence=[dict(camera=camera((0,0,6)))]*32)
            require(len(frames)==32 and all(m["channel"]=="DirectSpecular"
                    and m["tvb2_active"]==bool(vb) and not m["denoised"] for _,m in frames),
                    "invalid furnace signal")
            report[key] = float(np.mean([im[21:69,40:120].mean(dtype=float) for im,_ in frames]))
            save(output/"furnace.json",report)
    require(all(.95<=v<=1.05 for v in report.values()),"white conductor energy")


if __name__=="__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--viewer",type=Path)
    parser.add_argument("--output",type=Path)
    args = parser.parse_args()
    if args.viewer:
        capture(args.viewer,args.output)
    else:
        integrate()
