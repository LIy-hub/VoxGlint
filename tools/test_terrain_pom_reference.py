"""Independent CPU reference for McTerrainPom.ush; no claim of shader compilation."""
import math
import unittest

import numpy as np


def smoothstep(lo, hi, value):
    t = min(max((value - lo)/(hi-lo), 0), 1)
    return t*t*(3-2*t)


def trace(source, uv, shape, rect, eye, dx=(0,0), dy=(0,0), *,
          eligible=True, strength=1, budget=20, mip_count=7):
    """Source sampler returns depth and receives independently clamped mip taps."""
    uv, size = np.array(uv, float), np.array(shape, float)
    rect, eye = np.array(rect, float), np.array(eye, float)
    extent = rect[2:] - rect[:2]
    taps = []
    if (not eligible or strength <= 0 or budget < 2 or np.any(size <= 0)
            or np.any(rect[:2] < 0) or np.any(rect[2:] > size)
            or np.any(extent < 4) or eye[2] <= .10):
        return uv, taps
    local = (uv*size-rect[:2])/extent
    if np.any(local <= 0) or np.any(local >= 1):
        return uv, taps
    span = max(np.linalg.norm(np.array(dx)*size), np.linalg.norm(np.array(dy)*size))
    weight = ((1-smoothstep(.75, 1.75, span*16/min(extent)))
              *smoothstep(.10, .30, eye[2])
              *smoothstep(0, 2/16, np.min(np.minimum(local,1-local))))
    if weight <= 1e-5:
        return uv, taps
    ray = -eye[:2]/max(eye[2], .25)*min(strength,2)/16
    ray *= min(1, (2/16)/max(np.linalg.norm(ray),1e-5))*weight
    if ray@ray <= 1e-10:
        return uv, taps
    limits = np.where(ray < 0, local, 1-local)
    ray *= min(1,np.min(limits/np.maximum(abs(ray),1e-5)))
    ray *= extent/size
    budget = min(max(math.floor(budget+.5),2),24)
    steps = min(max(math.ceil(4+(budget-4)*(1-np.clip(eye[2],0,1))),2),budget)
    last = min(mip_count-1,math.floor(math.log2(min(extent))))
    lod = min(max(math.log2(max(span,1)),0),last)

    def depth(t):
        level = math.floor(lod)
        frac = lod-level

        def tap(m):
            mip_size = np.maximum(1,np.floor(size*2**(-m)))
            edges = np.floor(rect*2**(-m))
            bounded = np.clip((uv+ray*t)*mip_size,edges[:2]+.5,edges[2:]-.5)/mip_size
            taps.append((bounded,m))
            return np.clip(source(bounded,m),0,1)
        a = tap(level)
        return a if frac <= 1e-5 else a*(1-frac)+tap(level+1)*frac

    prev_t, prev = 0, -depth(0)
    if prev >= -1e-5:
        return uv, taps
    for k in range(1,steps+1):
        t = k/steps
        residual = t-depth(t)
        if residual >= 0:
            fraction = np.clip(-prev/max(residual-prev,1e-5),0,1)
            return uv+ray*(prev_t+(t-prev_t)*fraction), taps
        prev_t,prev=t,residual
    return uv,taps


class TerrainPomReference(unittest.TestCase):
    shape = (256,256)
    rect = (64,64,128,128)
    center = (96/256,96/256)

    def test_zero_disabled_and_backface(self):
        for kw in ({"eligible":False},{"strength":0},{"budget":0}):
            out,taps=trace(lambda u,m: .5,self.center,self.shape,self.rect,(.6,0,.8),**kw)
            np.testing.assert_array_equal(out,self.center)
            self.assertFalse(taps)
        for eye in [(0,0,1),(.999,0,.05),(.6,0,-.8)]:
            out,taps=trace(lambda u,m: .5,self.center,self.shape,self.rect,eye)
            np.testing.assert_array_equal(out,self.center)
            self.assertFalse(taps)
        out,_=trace(lambda u,m: 0,self.center,self.shape,self.rect,(.6,0,.8))
        np.testing.assert_array_equal(out,self.center)

    def test_direction_constant_depth(self):
        # .75 slope * unit vanilla texel * .5 recess; atlas 64/256=1/4.
        out,_=trace(lambda u,m:.5,self.center,self.shape,self.rect,(.6,0,.8))
        self.assertAlmostEqual(out[0],self.center[0]-.75/16*.5/4,7)
        self.assertAlmostEqual(out[1],self.center[1],7)
        out,_=trace(lambda u,m:.5,self.center,self.shape,self.rect,(-.6,0,.8))
        self.assertGreater(out[0],self.center[0])

    def test_angle_cap_edge_fade_and_grazing(self):
        eye=(math.sqrt(1-.25**2),0,.25)
        center,_=trace(lambda u,m:1,self.center,self.shape,self.rect,eye,strength=8)
        self.assertLessEqual(np.linalg.norm((center-self.center)*4),2/16+1e-8)
        uv=(64.01/256,96/256)
        edge,_=trace(lambda u,m:1,uv,self.shape,self.rect,eye,strength=8)
        self.assertGreaterEqual(edge[0],64/256)
        self.assertLess(abs(edge[0]-uv[0]),abs(center[0]-self.center[0])/20)
        out,taps=trace(lambda u,m:.9,self.center,self.shape,self.rect,(1,0,.10),strength=8)
        np.testing.assert_array_equal(out,self.center)
        self.assertFalse(taps)

    def test_derivative_lod_and_far_fade(self):
        out,taps=trace(lambda u,m:.3,self.center,self.shape,self.rect,(.6,0,.8),dx=(2.5/256,0))
        self.assertTrue({1,2}.issubset({m for _,m in taps}))
        for u,m in taps:
            size=256//2**m
            np.testing.assert_array_less(np.floor(np.array(self.rect[0:2])*2**-m),u*size)
            np.testing.assert_array_less(u*size,np.floor(np.array(self.rect[2:])*2**-m))
        out,taps=trace(lambda u,m:1,self.center,self.shape,self.rect,(.6,0,.8),dx=(10/256,0))
        np.testing.assert_array_equal(out,self.center)
        self.assertFalse(taps)

    def test_first_crossing_bounded(self):
        # Two possible intersections; trace must stop at the near one.
        scale=.75/16/4
        def depth(u,m):
            t=(self.center[0]-u[0])/scale
            return .20 if t<.4 else .9
        out,taps=trace(depth,self.center,self.shape,self.rect,(.6,0,.8),budget=24)
        hit=(self.center[0]-out[0])/scale
        self.assertAlmostEqual(hit,.2,6)
        self.assertLess(len(taps),10)
        self.assertLessEqual(len(taps),25)


if __name__=="__main__":
    unittest.main()
