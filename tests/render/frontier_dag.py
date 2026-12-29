"""Check hierarchy corruption, group coverage and traversal against the CPU reference."""
import argparse
from pathlib import Path
import struct

from frontier_geometry import terrain, command
from frontier_lab import require, save


def checks(viewer,root,scene,gpu):
    dest=root/(scene.stem+".fvg")
    stats=command(viewer,scene,"--build-geometry",dest)
    data=dest.read_bytes()
    m,n,p=struct.unpack_from("<III",data,24)
    start=64+m*40+n*12
    levels=[struct.unpack_from("<I",data,start+88*i+28)[0] for i in range(p)]
    k=next(i for i,level in enumerate(levels) if level)
    require(max(levels)>=2,"need a multi-level fixture")
    faults={}
    for label,reason in (("self","invalid dependency"),("gap","invalid dependency"),
                         ("negative","page metadata"),("zero","underestimated error")):
        bad=bytearray(data)
        if label=="zero":
            # Monotonic, finite, nonnegative, but not an error bound on this surface.
            for i in range(p):struct.pack_into("<f",bad,start+88*i+60,0.)
        elif label=="negative":
            struct.pack_into("<f",bad,start+88*k+60,-1.)
        else:
            struct.pack_into("<I",bad,start+88*k+40,k if label=="self" else struct.unpack_from("<I",bad,start+88*k+40)[0]+1)
        struct.pack_into("<Q",bad,40,0)
        h=14695981039346656037
        for b in bad[:start+88*p]:
            h=((h^b)*1099511628211)&((1<<64)-1)
        struct.pack_into("<Q",bad,40,h)
        file=root/(scene.stem+"-bad.fvg")
        file.write_bytes(bad)
        faults[label]=command(viewer,"--check-geometry",file,failure=reason)
    binary=viewer.with_name("frontier_dag_tests"+viewer.suffix)
    audit=command(binary,dest,*(["--gpu"] if gpu else []))
    require(audit["pages"]==p and audit["leaves"]>stats["roots"] and audit["shared"]>0 and
            audit["mixed"]>0 and audit["cuts"]>=128 and audit["maxError"]>0,"incomplete test")
    if gpu:
        require(audit.get("gpuCuts")==audit["cuts"] and audit["overflows"]>0 and audit["maxQueue"]>0 and
                audit["backend"] in ("Metal","D3D12"),"no GPU traversal or overflow test")
    print(scene.stem,audit,flush=True)
    return dict(build=stats,negative=faults,audit=audit)


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("--scene",type=Path)
    cli.add_argument("--gpu",action="store_true")
    args=cli.parse_args()
    scenes=[terrain(args.root/"fixtures")]
    if args.scene:scenes.append(args.scene)
    save(args.root/"dag.json",{s.stem:checks(args.viewer,args.root,s,args.gpu) for s in scenes})
