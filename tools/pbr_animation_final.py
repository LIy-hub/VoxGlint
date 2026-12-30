"""Final non-flame VGF1 animated terrain candidate delta, no runtime consumer.

Sculk and anchor emissive appearance remains entirely live: no emission authored.
Physically stationary substrates preserve identical maps. Tendrils and saw use
per-frame source silhouettes/material, not averaged frames.
"""
from io import BytesIO
import hashlib
from pathlib import Path
from zipfile import ZipFile
import argparse
import numpy as np
from PIL import Image
from pbr_animation import Entry,parse_animation,encode,decode
from pbr_animation_more import _encode_fields,_noise,_up

SCULK=('sculk','sculk_catalyst_side_bloom','sculk_catalyst_top_bloom','sculk_sensor_tendril_active','sculk_sensor_tendril_inactive','sculk_shrieker_can_summon_inner_top','sculk_shrieker_inner_top','sculk_vein')
TENDRILS=('sculk_sensor_tendril_active','sculk_sensor_tendril_inactive')
NAMES=SCULK+('respawn_anchor_top','stonecutter_saw')

def _static_tile(name,frames):
    from bake_vanilla_pbr import blur
    opaque=frames[0,:,:,3]==255
    if not np.all(frames[:,:,:,3]==frames[0,:,:,3]):raise ValueError(name+' stable alpha required')
    valid=_up(opaque);r,g,b=np.median(frames[:,:,:,:3],axis=0).transpose(2,0,1);r,g,b=(np.where(opaque,v,0) for v in (r,g,b))
    y,x=(np.indices((64,64))+.5)/4;dust=_noise('shrieker_inner_top' if name.startswith('sculk_shrieker') else name);grain=np.clip(blur(dust,2)*3,-1,1)
    changed=_up(np.any(frames!=frames[0],axis=(0,3)))
    metal=np.zeros_like(grain)
    if name=='sculk':
        # Stable dark cyan tissue patches, ignore animated light points.
        tissue=_up((g>r+8)&(b>r+8))&~changed
        h=.045*tissue+.018*grain;detail=.013*grain
        rough=.81+.055*grain-.085*tissue;pore=.66+.07*grain-.18*tissue;bevel=.2
    elif name=='sculk_catalyst_side_bloom':
        # Mineral-colored substrate below animated organic crown, established
        # by fixed native bright beige pigment and actual invariant locations.
        mineral=_up((r>80)&(g>70)&(r>=b*.92))&~changed
        h=.075*mineral+.016*grain;detail=.009*grain
        rough=.80+.05*grain-.10*mineral;pore=.63+.06*grain-.16*mineral;bevel=.26
    elif name=='sculk_catalyst_top_bloom':
        # Pulsing rings are emissive pigment, not moving mineral seams.
        tissue=_up((g>r+8)&(b>r+8))&~changed
        h=.035*tissue+.02*grain;detail=.012*grain
        rough=.82+.055*grain-.06*tissue;pore=.64+.08*grain-.14*tissue;bevel=.18
    elif name.startswith('sculk_shrieker'):
        # Fixed pale shell frame surrounds deep animated interior pigment.
        # Native perimeter determines border without converting moving cyan
        # glyphs to height. Both inner-top variants share geometric response.
        rim=(np.minimum.reduce((x,y,16-x,16-y))<2)
        h=.10*rim+.022*grain;detail=.010*grain
        rough=.81+.05*grain-.12*rim;pore=.62+.06*grain-.17*rim;bevel=.25
    elif name=='sculk_vein':
        # Thin vein nonconductive tissue. Preserve transparent voids; animated
        # points do not alter geometry. Use weak longitudinal microfibers.
        stem=_up((g>r+10)&(b>r+10))&~changed
        h=.018*stem;detail=.018*blur(dust,4,(0,))+.014*grain
        rough=.76+.065*grain-.06*stem;pore=.39+.08*grain+.1*stem;bevel=.15
    elif name=='respawn_anchor_top':
        # Stable square basalt/obsidian casing encloses a nonphysical, swirling
        # portal effect. Never manufacture material depth in effect interior.
        rim=(np.minimum.reduce((x,y,16-x,16-y))<2)
        h=.12*rim+.04*grain*rim;detail=.016*grain*rim
        rough=.42+.12*rim+.05*grain*rim;pore=.025+.19*rim+.05*grain*rim;bevel=.24
    else:raise ValueError(name)
    result=_encode_fields(h,detail,rough,pore,metal,valid,bevel)
    if name=='respawn_anchor_top':
        # Explicit neutral normal and no AO inside the swirling portal, rather
        # than forcing artificial surface roughness/normal on a volume effect.
        result[~rim]=np.array((128,128,0,255,0,255),dtype=np.uint8)
    return result

def _physical_tile(name,frame):
    from bake_vanilla_pbr import blur
    visible=frame[:,:,3]==255;valid=_up(visible)
    if not valid.any():raise ValueError(name+' empty physical frame')
    r,g,b=frame[:,:,:3].astype(float).transpose(2,0,1);r,g,b=(np.where(visible,v,0) for v in (r,g,b));y,x=(np.indices((64,64))+.5)/4
    dust=_noise('sculk_sensor_tendril' if name in TENDRILS else name);grain=np.clip(blur(dust,2)*3,-1,1)
    if name in TENDRILS:
        # Per-frame native silhouette represents motion. Active and inactive
        # corresponding shapes receive identical auxiliary response: active
        # lighting/tint must not create material pulsation. Thin tissue's
        # geometry is not its alpha boundary; use weak longitudinal ribs.
        weave=.012*np.cos(x*np.pi*2)
        h=.02*grain;detail=.019*blur(dust,4,(0,))+.012*grain+weave
        rough=.79+.075*grain;pore=.44+.09*grain;metal=np.zeros_like(x);bevel=.13
    else:
        # Actual saw gray metal tooth/bevel pattern changes despite unchanged
        # alpha silhouette. Neutral gray bands identify beveled steel face;
        # preserve each frame's source pattern and masked margins.
        bevel_band=_up((r<180)&(np.maximum.reduce((r,g,b))-np.minimum.reduce((r,g,b))<12)&visible)
        h=-.065*bevel_band+.014*grain;detail=.007*grain
        rough=.37+.14*bevel_band+.055*grain;pore=.022+.01*grain;metal=np.ones_like(x);bevel=.24
    return _encode_fields(h,detail,rough,pore,metal,valid,bevel)

def bake_maps(name,src):
    if name not in NAMES or src.dtype!=np.uint8 or src.ndim!=3 or src.shape[1:]!=(16,4) or src.shape[0]%16:raise ValueError('native vertical 16px sheet required')
    frames=src.reshape(-1,16,16,4)
    if not np.isin(frames[:,:,:,3],(0,255)).all():raise ValueError('nonbinary alpha')
    if name in TENDRILS or name=='stonecutter_saw':return b''.join(_physical_tile(name,f).tobytes() for f in frames)
    return _static_tile(name,frames).tobytes()*len(frames)

def load_entry(jar,name):
    p=f'assets/minecraft/textures/block/{name}.png';meta=jar.read(p+'.mcmeta');src=np.array(Image.open(BytesIO(jar.read(p))).convert('RGBA'))
    count,seq,interp=parse_animation(meta,src.shape)
    if name in TENDRILS and interp:raise ValueError('cutout motion interpolation unqualified')
    return Entry(name,hashlib.sha256(src.tobytes()).digest(),hashlib.sha256(meta).digest(),16,src.shape[0],count,seq,interp,bake_maps(name,src))

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('client',type=Path);p.add_argument('--output',type=Path,required=True);a=p.parse_args()
    with ZipFile(a.client) as z:entries=[load_entry(z,n) for n in NAMES]
    data=encode(entries);assert decode(data)==entries;a.output.write_bytes(data);print(len(entries),sum(e.count for e in entries),sum(len(e.sequence) for e in entries),len(data))
if __name__=='__main__':main()
