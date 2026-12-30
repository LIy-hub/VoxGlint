"""Last bounded static terrain subset: opaque beacon core and native game art.

The beacon's glass shell and beam remain separate optical renderer semantics.
No light or gameplay behavior is authored. TNT maps only represent the game's
decorative shell painting; no physical simulation or functional changes.
"""
import numpy as np
from pbr_special_machine import _pack

NAMES=('beacon','end_rod','tnt_bottom','tnt_side','tnt_top')

def bake(name,src):
    if name not in NAMES:raise ValueError(name)
    if src.shape!=(16,16,4) or src.dtype!=np.uint8:raise ValueError('native RGBA8 required')
    alpha=src[:,:,3];visible=alpha==255
    if not np.any(visible) or np.any((alpha!=0)&~visible):raise ValueError('binary alpha required')
    if name!='end_rod' and not np.all(visible):raise ValueError('opaque source required')
    r,g,b=np.where(visible[...,None],src[:,:,:3],0).astype(float).transpose(2,0,1)
    y,x=np.indices((16,16))
    metal=np.zeros((16,16))
    if name=='beacon':
        # The vanilla model uses a separate opaque inner cube, [3,2,13,13]
        # side UVs; treat luminous core and its pale native border as glassy
        # dielectric, with very weak relief on the visible mineral waves.
        # This is not refraction, transmission, the shell or a beam model.
        border=(r>=200)&(g>=230)&(b>=230)
        h=.015*border
        rough=np.where(border,.23,.32)
        pore=np.where(border,.018,.025)
        detail=.0015
    elif name=='end_rod':
        # Native UV: x0..1 luminous stalk and x2..5 base face. Base ceramic
        # recognizable by gray pigment. Do not make this cap conductor
        # solely because it is gray, or derive relief from lit white.
        base=(r<200)&(g<200)&(b<200)&visible
        h=.035*base
        rough=np.where(base,.68,.36)
        pore=np.where(base,.28,.045)
        detail=.002
    else:
        # Stylized in-game red painted decorative paper surface. Preserve
        # dark printed pixel lettering as a flat graphic, not embossing.
        if name=='tnt_side':
            band=(y>=6)&(y<=9)
            panel=~band & (r>=200)&(g<80)
            h=.020*panel
            rough=np.where(band,.67,.76)
            pore=np.where(band,.32,.46)
        else:
            # Native repeated red and graphite-gray facets: shallow relief
            # remains aligned to actual paint/texture cells.
            colored=(r>=140)&(g<80)
            h=.030*colored
            rough=np.where(colored,.77,.83)
            pore=np.where(colored,.43,.49)
        detail=.002
    return _pack(h,rough,metal,pore,name,visible,detail)
