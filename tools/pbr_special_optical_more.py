"""Static specialty surfaces: no transmission or liquid approximation."""
import hashlib
import numpy as np
NAMES=('daylight_detector_inverted_top','daylight_detector_side','daylight_detector_top',
       'powder_snow','redstone_dust_dot','redstone_dust_line0','redstone_dust_line1','tripwire')
NEUTRAL=np.array([128,128,0,255,0,255],np.uint8)
def bake(name,src):
    if name not in NAMES or src.shape!=(16,16,4) or src.dtype!=np.uint8:
        raise ValueError("invalid source")
    r,g,b,a=src.astype(float).transpose(2,0,1)
    valid=a>0
    if not valid.any():raise ValueError("no visible source")
    y,x=np.indices((16,16))
    def up(v):return np.broadcast_to(v,(16,16)).repeat(4,0).repeat(4,1)
    lum=.2126*r+.7152*g+.0722*b
    lo,hi=np.percentile(lum[valid],(5,95))
    tone=np.clip((lum-lo)/max(1,hi-lo),0,1)
    if name.startswith('daylight_detector'):
        # Detector top is a flat optical sensing panel separated by native
        # grid. Side is a wood/stone housing; emission and state remain live.
        if name.endswith('_side'):
            grain=(tone<.25)&valid
            rough=.73+.15*grain; pore=.50+.15*grain
        else:
            grid=((x%4==3)|(y%4==3))&valid
            rough=np.where(grid,.68,.27);pore=np.where(grid,.24,.025)
    elif name=='powder_snow':
        # Powder, not glossy solid ice. No normal slopes manufactured by
        # the interior/exterior snow volume; keep engine snow logic intact.
        rough=.94+.04*(1-tone);pore=.86+.09*(1-tone)
    elif name.startswith('redstone_dust'):
        # Mineral dust, not bright emissive paint or a bump shaped by signal.
        rough=.86+.10*(1-tone);pore=.56+.22*(1-tone)
    else:
        # Thin fibre: half-transparent thread is not a height depression.
        rough=.82+.09*(1-tone);pore=.48+.23*(1-tone)
    # Plane remains exactly neutral. Subtle roughness only, not POM/metal.
    out=np.rint(255*np.stack([up(.5),up(.5),up(pore),up(rough)**2,
       up(0.),up(1.)],axis=-1)).astype(np.uint8)
    out[~up(valid)]=NEUTRAL
    return out
