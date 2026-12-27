"""Bake the 6-minute Bistro ML tour, in the iOS 60 Hz camera.bin format."""
from pathlib import Path

import numpy as np
from android.bake_camera import bake

FPS = 60
PERIOD = 360

# Seconds, world eye XYZ, yaw, pitch (degrees). Keep angles continuous
# through +/-180. The approach and closing frames use the same legacy arc.
KEYS = [
    # North high street, plaza at the end and the narrow cross street.
    (30,-6.6,2.4,-8.9,-51,4),
    (36,-3,2.2,-15,-43,1),
    (43,1,1.85,-22,-29,4),
    (49,3.5,2.1,-28,30,5),
    (54,3.1,3.5,-30.4,86,-6),
    (60,1,4.4,-28,103,-13),
    (66,1.2,3.3,-22,-245,-5),
    (73,-3.1,2.35,-14,-261,2),
    (78,-6.3,2.35,-10.8,-321,4),
    (81,-8.8,2.45,-12.8,-326,3),
    (84,-11,2.3,-14.8,-317,3),
    (88,-11.75,2.1,-15.55,-312,7),
    (93,-11,2.25,-14.9,-327,2),
    (96,-8.6,2.4,-12.8,-320,0),
    (99,-6.4,2.4,-10.5,-301,0),
    (103,-7,2.25,-6.6,-242,2),
    (111,-14,2.2,2.2,-231,0),
    # Cafe doorway, bar, dining room and terrace.
    (117,-16.5,1.8,8,-270,-3),
    (121,-15.1,1.85,11.25,-339,1),
    (124,-12.8,1.87,11.54,-364,-1),
    (127,-10.9,1.88,10.7,-396,-4),
    (131,-9.6,1.87,8.1,-404,0),
    (135,-7.7,1.9,6.8,-341,0),
    (139,-6.6,1.95,8.6,-280,-3),
    (143,-8.2,2,10.7,-230,-4),
    (147,-10.8,1.92,11,-190,0),
    (150,-12.8,1.85,11.54,-194,0),
    (153,-15.1,1.8,11.7,-230,-1),
    (157,-16,1.8,15.8,-303,1),
    # Covered passage.
    (162,-10.5,1.85,19.5,-377,4),
    (168,-4.3,1.75,21.5,-353,1),
    (175,3.5,1.95,24.6,-340,1),
    (182,11,1.8,27.3,-338,1),
    # Sweep around the square, facing inward at its perimeter.
    (190,20,2.1,30.25,-379,3),
    (198,27,2.5,27.55,-322,4),
    (206,36,3.4,25,-249,-7),
    (214,44,4,29.5,-213,-11),
    (223,45.5,3.5,39,-163,-6),
    (231,41.5,2.2,47.5,-123,2),
    (239,34.5,2,51.5,-94,6),
    (248,25.5,3.6,48,-56,-6),
    (255,20,4,42,-42,-10),
    (263,21,3.1,34,-131,-6),
    (269,15.5,2.2,31,-166,1),
    (277,6,1.95,27.5,-159,1),
    (284,-2,1.9,24.2,-152,2),
    (292,-11,2.1,20.5,-116,5),
    # West lane and return to the dancer.
    (299,-18.8,2.2,18.4,-128,-5),
    (307,-26.3,2.6,10,-78,1),
    (315,-31,3.2,0,22,1),
    (322,-35.3,2.3,-6,57,4),
    (328,-34.5,2.1,-10,82,5),
    (334,-30,2.4,-13.4,119,3),
    (340,-31.8,3.6,-9.2,114,-9),
    (346,-34,4.5,-3,60,-15),
    (351,-31.5,4.6,1,35,-17),
    (355,-27.5,3.8,2.7,43,-18),
]


def tour(keys=KEYS, period=PERIOD):
    old = np.array(list(bake(Path(__file__).parent / 'android/BistroML.camera')))
    # Solve the C2 interpolant between two unmodified pieces of the same
    # periodic track. Include dense guard samples to match both tangents.
    start, end = 25*FPS+24, (period-3)*FPS
    before, after = np.arange(start-30,start+1), np.arange(end,end+31)
    keys = np.vstack((np.column_stack((before/FPS, old[before])), keys,
                         np.column_stack((after/FPS, old[after-end-3*FPS]))))
    t, y = keys[:,0], keys[:,1:]
    y[:,3] = np.unwrap(y[:,3], period=360)
    h = np.diff(t)
    a = np.eye(len(t))
    i = np.arange(1,len(t)-1)
    a[i,i-1], a[i,i], a[i,i+1] = h[:-1], 2*(h[:-1]+h[1:]), h[1:]
    rhs = np.zeros_like(y)
    rhs[1:-1] = 6*np.diff(np.diff(y,axis=0)/h[:,None],axis=0)
    m = np.linalg.solve(a,rhs)
    s = np.arange(start,end)/FPS
    j = np.searchsorted(t,s,side='right')-1
    u = ((s-t[j])/h[j])[:,None]
    v = 1-u
    curve = (v*y[j]+u*y[j+1] + (h[j,None]**2/6) *
             ((v**3-v)*m[j]+(u**3-u)*m[j+1]))
    poses = np.concatenate((old[:start], curve, old[-3*FPS:]))
    poses[:,3] = (poses[:,3]+180)%360-180
    return poses.astype('<f4')


def validate(scene, poses, period=PERIOD):
    """Check the whole path including its wrap, against the lighting baker's BVH."""
    if poses.shape != (period*FPS, 5) or not np.isfinite(poses).all():
        raise ValueError("Invalid tour samples")
    eye = np.ascontiguousarray(poses[:,:3], dtype='f')
    step = np.roll(eye,-1,axis=0)-eye
    length = np.linalg.norm(step,axis=1)
    yaw, pitch = np.radians(poses[:,3:]).T
    forward = np.column_stack((np.cos(yaw)*np.cos(pitch), np.sin(pitch),
                               np.sin(yaw)*np.cos(pitch)))
    pan = np.degrees(np.linalg.norm(np.roll(forward,-1,axis=0)-forward,axis=1))*FPS

    def distance(v):
        rays = np.broadcast_to(v,eye.shape).astype('f',order='C')
        hit = scene.run(eye,rays,output=1)
        return np.where(hit['primID']>=0,hit['tfar'],np.inf)

    intersect = distance(step/np.maximum(length[:,None],1.e-8)) <= length
    directions = np.indices((3,3,3)).reshape(3,-1).T-1
    clearance = np.minimum.reduce([distance(v/np.linalg.norm(v))
                                   for v in directions if np.any(v)])
    sight = distance(forward)
    invalid = intersect | (clearance<.35) | (sight<2) | (pan>22) | (length*FPS>1.6)
    print(f"Tour {len(eye)} segments, {length.sum():.1f} m, {intersect.sum()} intersections, "
          f"sampled clearance {clearance.min():.3f} m, sight {sight.min():.3f} m, "
          f"peak {length.max()*FPS:.3f} m/s, {pan.max():.2f} deg/s")
    if np.any(invalid):
        raise ValueError(f"Inspect tour at {np.flatnonzero(invalid)[0]/FPS:.3f}s")


if __name__ == '__main__':
    import sys
    tour().tofile(sys.argv[1])
