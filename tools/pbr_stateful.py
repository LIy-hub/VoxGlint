"""State-complete offline terrain auxiliary maps; no entity or emission claims.

Only binary-alpha or opaque static 16×16 source tiles with resolved terrain
model faces are admitted. Visible derivatives do not cross transparent texels.
"""
import hashlib
import numpy as np
from pbr_building import COLORS

CRAFTER = tuple('crafter_east_crafting crafter_east_triggered crafter_north_crafting crafter_south_triggered crafter_top_crafting crafter_top_triggered crafter_west_crafting crafter_west_triggered'.split())
BEDS = ('bed_head_north',)+tuple(f'{c}_bed_{part}_{face}' for c in COLORS for part,faces in [('foot',('east','south','west')),('head',('east','west'))] for face in faces)
SNIFFER = tuple(f'sniffer_egg_{stage}_{face}' for stage in ('not_cracked','slightly_cracked','very_cracked') for face in ('bottom','east','north','south','top','west'))
TURTLE=('turtle_egg','turtle_egg_slightly_cracked','turtle_egg_very_cracked')
NAMES=CRAFTER+BEDS+SNIFFER+TURTLE
HUE_ONLY=tuple(n for n in CRAFTER if n.endswith('_triggered') or n=='crafter_top_crafting')
NEUTRAL=np.array([128,128,0,255,0,255],dtype=np.uint8)

def _noise(tag):
    return np.random.default_rng(int.from_bytes(hashlib.sha256(tag.encode()).digest()[:4],'big')).standard_normal((64,64))

def _up(a):return a.repeat(4,axis=0).repeat(4,axis=1)

def masked_relief(h,detail,valid,bevel):
    """Tile derivatives on the native grid and microgrid without crossing alpha boundaries."""
    from bake_vanilla_pbr import facets
    h=facets(h)
    detail=np.where(valid,detail,0.0)
    # Normalized masked smoothing: invisible samples never influence neighbors.
    num=detail.copy();den=valid.astype(float)
    for axis in (0,1):
        num=(np.roll(num,1,axis)+2*num+np.roll(num,-1,axis))/4
        den=(np.roll(den,1,axis)+2*den+np.roll(den,-1,axis))/4
    fine=np.divide(num,den,out=np.zeros_like(num),where=den>0)
    slopes=[];sum_neighbors=np.zeros_like(h); count=np.zeros_like(h)
    for axis in (1,0):
        def neigh(a,dist):return np.where(np.roll(valid,dist,axis)&valid,np.roll(a,dist,axis),a)
        big=neigh(h,4)-neigh(h,-4);lip=neigh(h,1)-neigh(h,-1)
        micro=2*(neigh(fine,1)-neigh(fine,-1))
        slopes.append(np.where(valid,.87*((1-bevel)*big+4*bevel*lip)+micro,0))
        for step in (-4,4):
            ok=np.roll(valid,step,axis)&valid
            sum_neighbors+=np.where(ok,np.roll(h,step,axis),0);count+=ok
    cavity=np.maximum(0,np.divide(sum_neighbors,count,out=h.copy(),where=count>0)-h)
    return slopes[0],slopes[1],np.where(valid,cavity,0)


def bake(name,src,*,base_src=None):
    from bake_vanilla_pbr import blur, facets
    if name not in NAMES: raise ValueError(name)
    if src.shape!=(16,16,4) or src.dtype!=np.uint8 or not np.isin(src[:,:,3],(0,255)).all() or not (src[:,:,3]==255).any():raise ValueError(f'{name}: expected visible static binary-alpha 16x16 RGBA')
    if name in CRAFTER:
        # The existing base face's machine recipe preserves geometry and material
        # partition. The original family seed is deliberately reused across states.
        # For the state-specific 'crafting' opening, actual native pixels guide
        # changed relief; a color-only powered marker does not become emission.
        from pbr_metal_more import bake as machine
        base=name.removesuffix('_crafting').removesuffix('_triggered')
        if not (src[:,:,3]==255).all(): raise ValueError('crafter state alpha')
        if name in HUE_ONLY:
            if base_src is None or base_src.shape!=(16,16,4) or base_src.dtype!=np.uint8 or not (base_src[:,:,3]==255).all():
                raise ValueError(f'{name}: provide verified opaque base source for hue-only state')
            # Only the source-proven red indicator/grid palette may change.
            # Explicitly reject an unrecognized geometry or non-red state change.
            changed=np.any(src!=base_src,axis=-1)
            for tile in (src,base_src):
                r,g,b=tile[:,:,:3].astype(float).transpose(2,0,1)
                red=(r>=g+10)&(r>=b+10)
                if np.any(changed&~red):raise ValueError(f'{name}: unsupported hue-only state difference')
            return machine(base,base_src)
        return machine(base,src)
    valid=_up(src[:,:,3]==255)
    y,x=(np.indices((64,64))+.5)/4
    r,g,b=src[:,:,:3].astype(float).transpose(2,0,1)
    if name in BEDS:
        # Modern terrain mattress side faces share dye-independent coordinates.
        # Original native visible rows separate upholstery (upper 4), wooden
        # support lip (row 4) and legs (lower rows). Transparent margins are UV
        # padding, never manufactured relief edges. Bed front/back and side
        # seams are per-face, not color-driven geometry.
        side=name.split('_bed_',1)[-1] if '_bed_' in name else 'head_north'
        dust=_noise('bed_'+side);grain=np.clip(blur(dust,2)*3,-1,1)
        # Geometry uses actual nontransparent pixel bounding box. Rows within
        # rendered horizontal support and legs have the wood response.
        yy,xx=np.indices((16,16)); visible=src[:,:,3]==255
        row_ids=np.nonzero(visible.any(axis=1))[0]; first=int(row_ids.min())
        cloth=_up(visible & (yy<first+4)); wood=valid&~cloth.astype(bool)
        # Top fabric crease and thin board seam, along horizontal weave/grain.
        seam=_up(visible & np.isin(yy,(first+2,first+4)))
        h=.045*cloth-.045*seam+.012*grain
        detail=.026*blur(dust,4,(1,))+.007*np.cos(x*np.pi*2)*cloth
        rough=.89+.045*grain-.16*wood;pore=.84+.055*grain-.31*wood;bevel=.23
    elif name in SNIFFER:
        # Reuse a single material face's microtexture across all three crack
        # stages; green organic shell plates and red seams preserve native colors.
        face=name.rsplit('_',1)[1];dust=_noise('sniffer_egg_'+face)
        grain=np.clip(blur(dust,2)*3,-1,1)
        plates=_up((g>r*1.10)&(g>b*1.10)&(src[:,:,3]==255))
        cracks=_up((r>g*1.35)&(r>b*1.30)&(r<85)&(src[:,:,3]==255)) if '_not_cracked_' not in name else 0
        h=.075*plates-.085*cracks+.022*grain;detail=.015*grain
        rough=.81+.06*grain+.10*cracks-.07*plates;pore=.67+.08*grain+.16*cracks-.17*plates;bevel=.24
    elif name in TURTLE:
        dust=_noise('turtle_egg');grain=np.clip(blur(dust,2)*3,-1,1)
        # Egg markings are mottled color; only explicitly cracked stages can
        # have darker recessed shell fractures at the native texel positions.
        crack=_up((r<165)&(g<165)&(b<155)&(np.maximum.reduce([r,g,b])-np.minimum.reduce([r,g,b])<45)&(src[:,:,3]==255)) if name!='turtle_egg' else 0
        h=.031*grain-.085*crack;detail=.014*grain
        rough=.77+.065*grain+.10*crack;pore=.39+.09*grain+.15*crack;bevel=.24
    else: raise ValueError(name)
    dx,dy,cavity=masked_relief(h,detail,valid,bevel);norm=np.sqrt(1+dx*dx+dy*dy)
    channels=np.broadcast_arrays(.5+.5*dx/norm,.5+.5*dy/norm,np.clip(facets(np.broadcast_to(pore,x.shape)),0,1),np.clip(rough,.08,1)**2,np.zeros_like(dx),np.clip(1-.9*cavity,.74,1))
    out=np.rint(255*np.stack(channels,axis=-1)).astype(np.uint8)
    out[~valid]=NEUTRAL
    return out


def bake_from_client(jar,name):
    """Read both requested and baseline state source from the same local client.

    No albedo is repacked; caller remains responsible for exact original source
    fingerprint and alpha metadata of the requested state.
    """
    from PIL import Image
    from io import BytesIO
    def read(n):
        p=f'assets/minecraft/textures/block/{n}.png'
        if p+'.mcmeta' in jar.namelist():
            raise ValueError(f'{n}: metadata requires independent admission')
        return np.asarray(Image.open(BytesIO(jar.read(p))).convert('RGBA'))
    src=read(name)
    if name in HUE_ONLY:
        base=name.removesuffix('_crafting').removesuffix('_triggered')
        return bake(name,src,base_src=read(base))
    return bake(name,src)
