"""Construct a separate diagnostic copy that spells out implicit glTF defaults."""
import json
from pathlib import Path
import shutil
import sys

from frontier_fixtures import save
from frontier_lab import require
from frontier_preview import digest


def explicit(source, output):
    folder = source.parent
    manifest = json.loads((folder/"inputs.json").read_text())
    doc = json.loads(source.read_text())
    output.mkdir(parents=True,exist_ok=False)
    for key, sha in manifest.items():
        require(digest(folder/key)==sha, "changed diagnostic source")
        if key != source.name:
            (output/key).parent.mkdir(parents=True,exist_ok=True)
            shutil.copyfile(folder/key,output/key)
    materials = doc.setdefault("materials",[])
    count = 0
    for mesh in doc["meshes"]:
        for surface in mesh["primitives"]:
            if "material" not in surface:
                surface["material"] = len(materials)
                count += 1
    require(count>0, "no implicit material")
    materials.append({})
    save(output/source.name,doc)
    manifest[source.name] = digest(output/source.name)
    save(output/"inputs.json",manifest)
    save(output/"diagnostic.json",dict(source=digest(source),count=count))


if __name__=="__main__":
    explicit(*map(Path,sys.argv[1:]))
