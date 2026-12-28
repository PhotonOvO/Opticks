"""Prepare an independently lit Bistro West glTF, sharing the original external assets."""
import argparse
from collections import Counter
import json
from pathlib import Path


# Metre-space fixtures from dev_hmobile 99735fd, tools/prepare_bistro_quality.py.
# Keep the original light indices so external animation and scene references survive.
FIXTURES = (
    ("Pendant", (1., .82, .62), 3.8, 5.6, (
        (-4.853, 2.90, 3.569), (-6.721, 3.04, 7.125), (-5.969, 3.04, 11.55), (-2.982, 3.04, 13.059))),
    ("Fan", (1., .78, .54), 2.6, 5.2, (
        (-7.568, 3.48, 11.08), (-4.575, 3.48, 12.94))),
    ("Bar", (1., .72, .44), 1.35, 3.8, (
        (-4.35, 2.46, 7.85), (-3.75, 2.46, 9.275), (-2.17, 2.46, 10.144), (-.597, 2.46, 11.005))),
    ("Sconce", (1., .65, .37), .36, 3.2, (
        (-10.467, 2.435, 6.55), (-10.556, 2.435, 12.611), (-11.915, 2.435, 9.22),
        (-7.609, 2.435, 14.003), (-4.795, 2.435, 15.109))),
)


def add_fixtures(doc):
    key = "KHR_lights_punctual"
    lights = doc["extensions"][key]["lights"]
    if Counter(light["type"] for light in lights) != Counter(point=100, spot=31, directional=1):
        raise ValueError("Expected the original Bistro West lighting rig")
    nodes = doc["nodes"]
    roots = doc["scenes"][doc.get("scene", 0)]["nodes"]
    for group, rgb, intensity, radius, positions in FIXTURES:
        for i, position in enumerate(positions):
            name = f"Cafe {group} {i}"
            roots.append(len(nodes))
            nodes.append(dict(name=name, translation=position, extensions={key: {"light": len(lights)}}))
            lights.append(dict(name=name, type="point", color=rgb, intensity=intensity * 683,
                               range=radius, extras={
                                   "photometricCorrection": "local radiometric intensity * 683 lm/W / coordinateScale^2",
                                   "targetCoordinateScale": 1.0,
                               }))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scene", type=Path)
    args = parser.parse_args()
    path = args.scene.resolve()
    target = path.with_name(path.stem + "-cafe.gltf")
    doc = json.loads(path.read_bytes())
    add_fixtures(doc)
    with target.open("x", encoding="utf-8") as output:
        json.dump(doc, output, ensure_ascii=False, separators=(",", ":"))
    print(target)


if __name__ == "__main__":
    main()
