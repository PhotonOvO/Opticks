"""Cross-check GPU white furnace output against a separate CPU VNDF quadrature."""
import json
from pathlib import Path
import sys

import numpy as np
def eval_ggx(a,v,n=64):
    # sample GGX VNDF in stretched hemisphere
    x=np.sqrt(1-v*v)*a
    c=v/np.hypot(x,v)
    s=np.sqrt(1-c*c)
    phi=(np.arange(n)+.5)*(2*np.pi/n)
    r=np.sqrt((np.arange(n)[:,None]+.5)/n)
    t1=(r*np.cos(phi)).flatten()
    y=(r*np.sin(phi)).flatten()
    vals=[]
    for i in range(0,len(v),40):
        A,V,C,S=[x[i:i+40,None] for x in (a,v,c,s)]
        t2=.5*((1-C)*np.sqrt(1-t1*t1)+(1+C)*y)
        z=np.sqrt(np.maximum(0,1-t1*t1-t2*t2))
        hx=A*(S*z-C*t2)
        hz=C*z+S*t2
        d=np.sqrt(hx*hx+hz*hz+(t1*A)**2)
        vh=(np.sqrt(1-V*V)*hx+V*hz)/d
        nl=np.maximum(0,2*vh*hz/d-V)
        g=nl*(V+np.hypot(A,V*np.sqrt(1-A*A)))/np.maximum(1e-15,nl*np.hypot(A,V*np.sqrt(1-A*A))+V*np.hypot(A,nl*np.sqrt(1-A*A)))
        vals.extend(np.array([(g*(1-vh)**5).mean(1),g.mean(1)]).T)
    return np.array(vals).T


def transmittance(a, mu):
    tail = .30*a/(1+80*a*a)
    return 1-(1-mu)**5*(mu+a)/(mu+a+16*a*a)-tail*(1-mu*mu)


def white(a, mu):
    grazing, unit = eval_ggx(a, mu, 128)
    nodes, weights = np.polynomial.legendre.leggauss(48)
    cosines = .5*(nodes+1)
    average = transmittance(a[:, None], cosines) @ (weights*cosines)
    norm = 1-(a+1/7)/(21*(a+1/7+16*a*a))-.15*a/(1+80*a*a)
    return .04*unit+.96*(grazing+transmittance(a, mu)*average/norm)


def check(path):
    report = json.loads(path.read_text())
    if report["failures"] or len(set(report["seeds"])) != 8:
        raise ValueError("invalid GPU transport run")
    a, v = np.meshgrid(np.linspace(.045, 1, 29)**2, np.linspace(.01, 1, 37)**2)
    grid = white(a.ravel(), v.ravel())
    if not np.isfinite(grid).all() or grid.max() > 1.005:
        raise ValueError(f"white furnace overflow {grid.max()}")
    for family, cosine in (("white", 1.), ("grazing", .025)):
        rough = np.array([.045, .32, .7, 1.])
        predicted = white(rough**2, np.full(4, cosine))
        actual = np.array([report["variants"][f"{family}-{r}"]["furnace"]["mean"] for r in rough])
        print(family, actual, predicted)
        if not (np.all((.95 <= actual) & (actual <= 1.005)) and
                np.allclose(actual, predicted, rtol=0, atol=.012)):
            raise ValueError("white furnace deficit or integral mismatch")


if __name__ == "__main__":
    check(Path(sys.argv[1]))
