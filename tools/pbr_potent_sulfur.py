"""One native mineral face shared by all potent-sulfur block states.

Only intrinsic surface properties. The original geyser/gas particle logic,
light state, gameplay and resource alpha remain unchanged.
"""
import numpy as np
from pbr_special_machine import _pack

NAMES = ('potent_sulfur',)

def bake(name, src):
    if name not in NAMES:
        raise ValueError(name)
    if src.shape != (16,16,4) or src.dtype != np.uint8 or np.any(src[...,3] != 255):
        raise ValueError('expected opaque native RGBA8')
    # The saturated yellow pigment is not evidence of metal or emission.
    # Very shallow clustered native grain, without inventing channels or pores.
    rgb = src[...,:3].astype(float)
    lum = rgb @ np.array([.2126,.7152,.0722])
    tone = np.clip((lum-np.percentile(lum,5))/max(np.ptp(lum),1),0,1)
    local = sum(np.roll(tone,s,a) for s in (-1,1) for a in (0,1))/4
    recess = (tone<.32)&(tone<local-.075)
    grain = (tone>.57)&(tone>local+.075)
    h = -.028*recess+.012*grain
    rough = .77+.085*recess-.065*grain
    pore = .46+.10*recess-.04*grain
    return _pack(h,rough,np.zeros((16,16)),pore,name,src[...,3]==255,.0015)
