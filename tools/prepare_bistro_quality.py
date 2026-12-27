"""Bake the optional Bistro iOS quality scene. Run from the repository root."""
import json
from pathlib import Path

import numpy as np
import OpenEXR
from android.bake_mobile_lighting import capture, write_hdr
from android.prepare_dance import append_actor
from bistro_tour import tour, validate
from PIL import Image
from prepare_bistro_ml import prepare

root = Path('resources')
source = root / 'scene/GLTF_Bistro_ML'
target = Path('build/BistroQuality')
env = Path('build/QualityLighting')

# World-space outlets just below the opaque shades, in metres. Traversal
# order must match the baked shadow atlas. It has no priority in hardware GI.
# Each group specifies linear RGB, radiometric intensity, cutoff radius and XYZ.
CAFE = (
    ('Pendant', (1., .82, .62), 3.8, 5.6, (
        (-4.853, 2.90, 3.569), (-6.721, 3.04, 7.125), (-5.969, 3.04, 11.55), (-2.982, 3.04, 13.059))),
    ('Fan', (1., .78, .54), 2.6, 5.2, (
        (-7.568, 3.48, 11.08), (-4.575, 3.48, 12.94))),
    ('Bar', (1., .72, .44), 1.35, 3.8, (
        (-4.35, 2.46, 7.85), (-3.75, 2.46, 9.275),
        (-2.17, 2.46, 10.144), (-.597, 2.46, 11.005))),
    ('Sconce', (1., .65, .37), .36, 3.2, (
        (-10.467, 2.435, 6.55), (-10.556, 2.435, 12.611), (-11.915, 2.435, 9.22),
        (-7.609, 2.435, 14.003), (-4.795, 2.435, 15.109))),
)


def cafe_fixtures():
    for group, color, power, radius, positions in CAFE:
        for i, pos in enumerate(positions):
            yield {
                'name': f'Cafe {group} {i}', 'type': 'point', 'color': color,
                'intensity': power*683, 'range': radius,
                'extras': {
                    'photometricCorrection': 'local radiometric intensity * 683 lm/W / coordinateScale^2',
                    'targetCoordinateScale': 1.0,
                },
            }, pos


def add_cafe_lights(doc):
    lights = doc['extensions']['KHR_lights_punctual']['lights']
    if [light['type'] for light in lights] != ['point']*100 + ['spot']*31 + ['directional']:
        raise ValueError('Unexpected Bistro light order for the shadow atlas')
    roots = []
    for light, pos in cafe_fixtures():
        roots.append(len(doc['nodes']))
        doc['nodes'].append({
            'name': light['name'], 'translation': pos,
            'extensions': {'KHR_lights_punctual': {'light': len(lights)}},
        })
        lights.append(light)
    doc['scenes'][doc.get('scene', 0)]['nodes'][:0] = roots


def fixture_shadow(scene, pos, d):
    # Angular visibility of the housing and nearby fittings for an extended
    # source. Keep a second radial depth for occluders beyond the housing.
    # Uniform disk samples perpendicular to the outgoing direction.
    reach, radius = .68, .072
    axis = np.where((abs(d[:, 1:2]) < .9), [0., 1., 0.], [1., 0., 0.])
    u = np.cross(d, axis)
    u /= np.linalg.norm(u, axis=1, keepdims=True)
    v = np.cross(d, u)
    blocked = np.zeros(len(d), dtype='f')
    samples = 64
    for i in range(samples):
        angle = 2.39996323*i
        offset = (u*np.cos(angle) + v*np.sin(angle))*radius*np.sqrt((i+.5)/samples)
        origin = (pos + offset + d*.025).astype('f')
        hit = scene.run(origin, d, output=1)
        blocked += (hit['primID'] >= 0) & (hit['tfar'] < reach-.025)
    far = scene.run((pos + d*reach).astype('f'), d, output=1)
    return blocked/samples, np.where(far['primID'] >= 0, far['tfar']+reach, 128)


def shadows(scene, lights):
    validate(scene, tour())
    # Radial depth, octahedral mapping. Texel (0,0) stores the light position.
    # An 8.5 cm guard bias at close range prevents self-shadow on lamp housings.
    size = 128
    y, x = np.mgrid[:size, :size]
    x, y = (x+.5)*2/size-1, (y+.5)*2/size-1
    z = 1-abs(x)-abs(y)
    d = np.stack([np.where(z<0, np.sign(x)*(1-abs(y)), x),
                  np.where(z<0, np.sign(y)*(1-abs(x)), y), z], -1).reshape(-1,3)
    d = (d/np.linalg.norm(d,axis=1,keepdims=True)).astype('f')
    atlas = np.zeros((16*size,16*size,3),dtype='f')
    # Match runtime traversal, all points followed by spots. Skip the sun.
    fixtures = [pos for _, pos in cafe_fixtures()]
    positions = fixtures + [lights[i] for i in range(131)]
    if len(positions) > 16*16:
        raise ValueError('Too many local lights for the Bistro shadow atlas')
    for idx, pos in enumerate(positions):
        origin = np.broadcast_to(pos,d.shape).astype('f') + d*.085
        hit = scene.run(origin,d,output=1)
        depth = np.where(hit['primID']>=0, hit['tfar']+.085, 128)
        tile = atlas[idx//16*size:idx//16*size+size,idx%16*size:idx%16*size+size]
        tile[:,:,0] = depth.reshape(size,size)
        if idx < len(fixtures):
            occlusion, far = fixture_shadow(scene, pos, d)
            tile[:,:,1] = occlusion.reshape(size, size)
            tile[:,:,2] = far.reshape(size, size)
        tile[0,0] = pos
    write_hdr(env/'local_depth.ktx2',atlas,signed=True)


def main():
    env.mkdir(parents=True,exist_ok=True)
    prepare(source,target,True,1024)
    tour().tofile(target/'camera.bin')
    append_actor(root/'animation/stormtrooper',target,True)
    with OpenEXR.File(str(root/'texture/environment/lilienstein_4k.exr')) as exr:
        channels = exr.channels()
        sky = channels.get('RGB',channels.get('RGBA')).pixels[:,:,:3].astype('f')
    sky = np.ascontiguousarray(sky.reshape(512,4,1024,4,3).mean((1,3)))
    peak = np.maximum(sky.max(axis=2,keepdims=True),1e-6)
    sky *= np.minimum(1.,np.percentile(peak,99.9)/peak)
    probes=[]
    for i,center in enumerate([(-19.,2.5,8.),(-7.,2.5,-7.)]):
        hdr=capture(source/'bistro.gltf',center,sky,bake_depth=shadows if not i else None)
        write_hdr(env/f'street{i}.ktx2',hdr)
        probes.append(hdr)
    # Forward materials only see the material table. Put the two panoramas
    # into its own sRGB atlas with a reversible radiance compression curve.
    hdr=np.maximum(np.concatenate(probes),0)
    Image.fromarray(np.uint8(np.clip((hdr/(1+hdr))**(1/2.2)*255,0,255))).save(target/'glass.png')
    path=target/'bistro.gltf'
    doc=json.loads(path.read_bytes())
    add_cafe_lights(doc)
    doc['textures'].append({'source':len(doc['images'])})
    doc['images'].append({'uri':'glass.png','mimeType':'image/png'})
    for mat in doc['materials']:
        ext=mat.get('extensions',{}).pop('KHR_materials_transmission',None)
        if ext:
            mat['alphaMode']='BLEND'
            mat['pbrMetallicRoughness']={'baseColorTexture':{'index':len(doc['textures'])-1},
                'baseColorFactor':[1.,1.,1.,1.-ext['transmissionFactor']],
                'metallicFactor':0.,'roughnessFactor':.08}
    doc['extensionsUsed'].remove('KHR_materials_transmission')
    path.write_text(json.dumps(doc,allow_nan=False))


if __name__=='__main__':
    main()
