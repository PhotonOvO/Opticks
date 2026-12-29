"""Drive actual GPU page uploads, inject faults and compare every resident byte."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys

from frontier_geometry import command, terrain
from frontier_lab import require, save, validation_errors


def run(viewer,scene,root):
    file=root/(scene.stem+".fvg")
    table=command(viewer,scene,"--build-geometry",file)
    data=bytearray(file.read_bytes())
    digest=hashlib.sha256(data).hexdigest()
    m,n,p=struct.unpack_from("<III",data,24)
    page=struct.unpack_from("<I",data,64+24)[0]
    address=struct.unpack_from("<Q",data,64+m*40+n*12+88*page+8)[0]
    data[address+4]^=1
    bad=root/(scene.stem+"-bad.fvg")
    bad.write_bytes(data)
    test=viewer.with_name("frontier_residency_tests"+viewer.suffix)
    env=dict(os.environ,MTL_DEBUG_LAYER="1",MTL_SHADER_VALIDATION="1",
             MTL_SHADER_VALIDATION_REPORT_TO_STDERR="1")
    reports=[]
    for trial in range(3):
        proc=subprocess.run([test,file,bad],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,env=env,
                            timeout=120,text=True)
        log=proc.stdout
        (root/(scene.stem+str(trial)+".log")).write_text(log)
        require(proc.returncode==0 and "checksum rejection and retry passed" in log,log[-500:])
        require(not validation_errors(log,env),"validation layer diagnostics")
        require("Validation Error" not in log and "Execution error" not in log,"GPU validation failed")
        require("retired frames=3 held=3 pinned=1 waits=0" in log,"no multi-queue lifetime proof")
        if sys.platform=="darwin":
            require("Metal queue lifetime crossQueueWaits=6 staleRejections=6" in log,
                    "no Metal teardown / queue generation proof")
            require(all("Metal "+kind+" Validation Enabled" in log for kind in ("API","GPU")),
                    "validation not active")
        row=json.loads(log.strip().splitlines()[-1])
        require(row["pages"]==p and row["roots"]==table["roots"] and row["requests"]==p-row["roots"] and
                0<row["verified"]<=row["aligned"] and row["blas"]>0 and row["overflows"]>0 and
                row["batches"]<p and row["levels"]==table["levels"]-1,"missing GPU coverage")
        reports.append(row)
        print(scene.stem,trial,row,flush=True)
    require(all(len({x[k] for x in reports})==1 for k in reports[0] if k!="batches"),"unstable content")
    return dict(archive=table,sha256=digest,runs=reports)


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("--scene",type=Path)
    args=cli.parse_args()
    scenes=[terrain(args.root/"fixtures")]
    if args.scene:scenes.append(args.scene)
    save(args.root/"residency.json",{s.stem:run(args.viewer,s,args.root) for s in scenes})
