"""Additional opaque static terrain recipes, with conservative exclusions.

Textures known only as particle or special renderer materials are not admitted.
This intentionally excludes transparent/cutout azalea, pale moss carpet, powder
snow and dried-ghast model variants, plus chorus pending render-class checks.
"""
import hashlib
import numpy as np

NAMES = ('carved_pumpkin','dragon_egg','target_side','target_top','bed_down')

def _noise(tag):
    return np.random.default_rng(int.from_bytes(hashlib.sha256(tag.encode()).digest()[:4],'big')).standard_normal((64,64))

def _up(mask):
    return mask.repeat(4,axis=0).repeat(4,axis=1).astype(float)

def bake(name, src):
    from bake_vanilla_pbr import blur, facets, relief
    if name not in NAMES: raise ValueError(name)
    if src.shape!=(16,16,4) or src.dtype!=np.uint8 or (src[:,:,3]!=255).any():
        raise ValueError('expected opaque 16x16 RGBA uint8')
    r,g,b=src.astype(float).transpose(2,0,1)[:3]
    y,x=(np.indices((64,64))+.5)/4
    dust=_noise('target' if name.startswith('target_') else name)
    grain=np.clip(blur(dust,2)*3,-1,1)
    bulk=np.clip(blur(dust,5)*5,-1,1)
    if name=='carved_pumpkin':
        # Orange skin has ribbing; the dark, high-red/low-green carved cavities
        # are geometric dark openings, not a height-from-luminance channel.
        cavity=_up((r<110)&(g<55)&(r>g*1.2))
        stripes=_up((r>130)&(g<95)&(r>g*1.65))*(1-cavity)
        h=-.22*cavity-.05*stripes+.02*bulk*(1-cavity)
        detail=.015*blur(dust,5,(0,))*(1-cavity)
        rough=.74+.12*cavity+.05*grain; pore=.42+.30*cavity+.04*grain; bevel=.27
    elif name=='dragon_egg':
        # Isolate purple mineral-like shell specks by channel ratio. Never
        # turn the nearly-black body into a mirror or infer arbitrary pits.
        mineral=_up((r>b*.38)&(b>g*1.45)&(b>r*.85)&(b>10))
        h=.055*mineral+.024*bulk; detail=.007*grain
        rough=.73-.17*mineral+.07*grain; pore=.34-.18*mineral+.06*grain; bevel=.18
    elif name.startswith('target_'):
        # Straw target with printed concentric dye rings. Preserve the printed
        # flat markings: red is dye, not trenches. Fine braided fibers, sides
        # along x and top ends interleaved; no boundary-height steps from color.
        stitch=np.where(name=='target_side', np.cos(x*np.pi*2), np.cos((x+y)*np.pi))
        red=_up((r>g*1.25)&(r>b*1.15))
        h=.020*bulk; detail=.032*stitch+.016*blur(dust,4,(0,))
        rough=.87+.07*grain+.025*red; pore=.74+.06*red+.06*grain; bevel=.08
    elif name=='bed_down':
        # Mattress underside shows narrow horizontal stitches/strips over cloth.
        # Model base references this shared face rather than individual dye.
        # Use the 4-texel strip cadence, not RGB-to-height.
        seam=((y.astype(int)%4)==3)
        h=-.065*seam+.015*bulk; detail=.018*blur(dust,4,(1,))
        rough=.91+.055*grain; pore=.77+.08*grain; bevel=.28
    else: raise ValueError(name)
    dx,dy,cavity=relief(h,detail,bevel); norm=np.sqrt(1+dx*dx+dy*dy)
    channels=np.broadcast_arrays(.5+.5*dx/norm,.5+.5*dy/norm,
        np.clip(facets(np.broadcast_to(pore,x.shape)),0,1),np.clip(rough,.08,1)**2,
        np.zeros_like(dx),np.clip(1-.9*cavity,.74,1))
    return np.rint(255*np.stack(channels,axis=-1)).astype(np.uint8)
