"""Energy closure for isolated neutral and colored emitters at several screen sizes."""
from pathlib import Path
import sys

import numpy as np

from frontier_lab import Lab, require
from frontier_fixtures import Scene, save


def measure(viewer, root):
    root.mkdir(parents=True,exist_ok=False)
    lab = Lab(viewer,root,size=(321,181))
    f = Scene(lab.scenes,"emitters")
    extension = "KHR_materials_emissive_strength"
    for i,side in enumerate((.085,.25,.75)):
        for j,energy in enumerate((1,16,64)):
            m = f.material((0,0,0),emit=(1,.7,.35),extensions={extension:dict(emissiveStrength=energy)})
            f.add(m,((i-1)*2.6,(j-1)*1.6,-.01),(side,side,.02))
    f.finish("Isolated glowing front faces, no background or analytic lighting")
    images = {}
    for channel in ("Emission","Raw","Beauty"):
        images[channel],meta = lab.run("emitters",channel,rt_frames=32,rt_samples=4,
                                       rt_motion=0,cycles_lights=1,frontier_aov=channel)
        require(meta["environment_intensity"]==0 and not meta["preview_sun_active"]
                and meta["denoised"]==(channel=="Beauty"), "signal path")
    data = {}
    y = np.array([.2126,.7152,.0722])
    for row in range(3):
        for col in range(3):
            box = np.s_[row*60:(row+1)*60,col*107:(col+1)*107]
            power = {k:float((v[box]@y).sum()) for k,v in images.items()}
            require(power["Emission"]>0, "missing light")
            data[str((row,col))]=dict(power,raw_bias=power["Raw"]/power["Emission"]-1,
                                     beauty_bias=power["Beauty"]/power["Emission"]-1)
    save(root/"power.json",data)
    require(all(abs(d["raw_bias"])<.01 and abs(d["beauty_bias"])<.15 for d in data.values()),"emission energy")


if __name__=="__main__":
    measure(Path(sys.argv[1]),Path(sys.argv[2]))
