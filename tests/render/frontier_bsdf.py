"""GPU probability, energy, and event checks with a separate CPU GGX integral."""
import argparse
import math
from pathlib import Path

import numpy as np

from frontier_fixtures import save
from frontier_lab import Lab, require

# Student 97.5th percentile for 7 d.f. Use exactly 8 independent seeds.
SEEDS = (31, 103, 241, 3307, 4819, 7673, 17731, 27823)
ROUGH = (.045, .32, .7, 1.)


def interval(a):
    a = np.asarray(a, float)
    d = 2.364625 * a.std(ddof=1) / np.sqrt(len(a))
    return dict(mean=float(a.mean()), stddev=float(a.std(ddof=1)),
                ci95=[float(a.mean()-d), float(a.mean()+d)])


def reflection_mass(alpha, nv):
    """Integrate the visible normal density over half vectors reflecting above the horizon.

    In isotropic GGX slope space, r^2 / (r^2 + alpha^2) has a uniform NDF CDF.
    Integrate azimuth analytically. This retains precision even at alpha ~ 0.002.
    """
    if nv == 1:
        return 1/(1+alpha**2)
    u = (np.arange(262144)+.5)/262144
    r = alpha*np.sqrt(u/(1-u))
    slope = math.sqrt(1-nv*nv)/nv
    phi = np.arccos(np.clip((r*r-1)/(2*r*slope),-1,1))
    g1 = 2/(1+math.sqrt(1+(alpha*slope)**2))
    return float(g1*np.mean(phi+r*slope*np.sin(phi))/math.pi)


def audit(images, root):
    report = {}
    failures = []
    def check(ok, kind):
        if not ok:
            failures.append((name,kind))
    for i in range(16):
        family, rough = i//4, ROUGH[i%4]
        name = ("white", "conductor", "grazing", "thin")[family]+"-"+str(rough)
        nv = (1,1,.025,.7)[family]
        transmission = .65 if family==3 else 0
        f = 1. if family==1 else .04+.96*(1-nv)**5
        p = 1. if family==1 else np.clip(f,.05,.95)
        mass = (1-p)*transmission
        acceptance = reflection_mass(rough*rough,nv)
        expected = [1-p-mass, p, mass, 1-p-mass+p*acceptance]
        rows = []
        for im in images:
            w, event, direction, query = [im[j+4*i::64].reshape(-1,3).astype(float) for j in range(4)]
            kind, log_pdf, probability = event.T
            pdf, response, p_gpu = query.T
            delta = kind==3
            check(np.max(np.abs(p_gpu-p)) < .001, "selection probability")
            check((w>=0).all() and (log_pdf>=0).all() and (response>=0).all(), "negative weight or density")
            check(np.max(np.abs(np.linalg.norm(direction,axis=1)-1)) < .001, "unit direction")
            check((probability[~delta]==0).all() and (log_pdf[delta]==0).all(), "measure mismatch")
            if mass:
                check(delta.any() and np.max(np.abs(probability[delta]-mass)) < .001, "discrete probability")
                check(np.max(np.abs(direction[delta]+[math.sqrt(1-nv*nv),0,nv]))<.001, "thin direction")
                check(np.max(np.abs(w[delta]-(1-f)/(1-p))) < .002, "thin throughput")
            nz = direction[:,2]
            check((w[(nz<0)&~delta]==0).all(), "invalid sample not absorbed")
            rows.append([np.mean(kind==1), np.mean(kind==2), np.mean(delta), np.mean((nz>0)&~delta),
                         w.mean(), pdf.mean(), response.mean()+transmission*(1-f)])
        rows = np.asarray(rows)
        stats = dict(zip(("diffuse","reflection","transmission","continuous","furnace","pdf","quadrature"),
                         [interval(a) for a in rows.T]))
        stats.update(expected=expected, conditional_specular_mass=acceptance)
        report[name] = stats
        # Errors are absolute. A rejected VNDF draw is a zero-contribution event,
        # so the integral over valid directions need not be one.
        check(np.max(np.abs(rows[:,:4].mean(axis=0)-expected))<.005, "selection or VNDF mass")
        check(.15 < stats["furnace"]["mean"] <= 1.005, "energy")
        if family==1 and rough==.045:
            check(abs(stats["furnace"]["mean"]-1)<.005, "mirror energy")
        if family==1 and rough==1:
            check(abs(stats["furnace"]["mean"]-(1-math.log(2)))<.005, "rough conductor energy")
        check(abs(stats["pdf"]["mean"]-expected[-1]) < .012, "PDF integral")
        check(abs(stats["quadrature"]["mean"]-stats["furnace"]["mean"]) < .012, "response integral")
    save(root / "transport.json", dict(seeds=SEEDS, variants=report, failures=failures))
    require(not failures, str(failures))
    print("Validated", len(report), "BSDFs over", len(images), "streams")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer")
    parser.add_argument("root", type=Path)
    args = parser.parse_args()
    lab = Lab(args.viewer, args.root, (1024, 1024))
    sources = []
    for seed in SEEDS:
        img, meta = lab.run("balls", "distribution-"+str(seed), mode="PathTracing",
                            pt_samples=1, pt_seed=seed, pt_aov="TransportTest")
        require(meta["seed"]==seed and meta["channel"]=="TransportTest", "wrong diagnostic stream")
        require(not sources or not np.array_equal(sources[0],img), "identical streams")
        sources.append(img)
    audit(sources, args.root)


if __name__=="__main__":
    main()
