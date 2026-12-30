"""Opaque terrain atlas recipes for organic, soil and decorative materials.

No albedo repack, emissive metadata, particles, custom renderers or new geometry.
Use the existing tangent normal convention and six-channel auxiliary contract.
"""
import hashlib
import numpy as np
from pbr_building import COLORS

POWDER = tuple(f'{c}_concrete_powder' for c in COLORS)
BEDS = tuple(f'{c}_bed_{p}_up' for c in COLORS for p in ('foot','head'))
SOILS = tuple('podzol_side podzol_top mycelium_side mycelium_top dirt_path_top farmland farmland_moist mud soul_sand soul_soil moss_block pale_moss_block crimson_nylium crimson_nylium_side warped_nylium warped_nylium_side grass_block_snow'.split())
FUNGI = tuple('red_mushroom_block brown_mushroom_block mushroom_block_inside mushroom_stem nether_wart_block warped_wart_block'.split())
CORAL = tuple(f'{prefix}{kind}_coral_block' for prefix in ('','dead_') for kind in ('brain','bubble','horn','fire','tube'))
ORGANIC = tuple('sponge wet_sponge hay_block_side hay_block_top bone_block_side bone_block_top honeycomb_block dried_kelp_bottom dried_kelp_side dried_kelp_top melon_side melon_top pumpkin_side pumpkin_top'.split())
CRYO = ('packed_ice','blue_ice')
NAMES = POWDER+BEDS+SOILS+FUNGI+CORAL+ORGANIC+CRYO


def _noise(name):
    return np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:4],'big')).standard_normal((64,64))


def _pixel_mask(mask):
    return mask.repeat(4,0).repeat(4,1).astype(float)


def bake(name, src):
    from bake_vanilla_pbr import blur, facets, relief
    if name not in NAMES: raise ValueError(name)
    if (src.shape != (16,16,4) or src.dtype != np.uint8 or (src[:,:,3]!=255).any()):
        raise ValueError('expected 16x16 opaque RGBA uint8')
    y,x=(np.indices((64,64))+.5)/4
    seed='concrete_powder' if name in POWDER else ('bed_'+name.rsplit('_',2)[1] if name in BEDS else name.removeprefix('dead_'))
    dust=_noise(seed); grain=np.clip(blur(dust,2)*3,-1,1); clump=np.clip(blur(dust,5)*6,-1,1)
    r,g,b=src.astype(float).transpose(2,0,1)[:3]
    pore=.70; rough=.85; bevel=.16
    detail=.010*grain
    if name in POWDER:
        # Loose rounded grains, not the compacted concrete family. Dye-independent.
        h=.075*clump; detail=.014*dust; rough=.96+.024*grain; pore=.94+.04*grain
    elif name in BEDS:
        # Textile surface and sewn cover margin; head pillow area identified by geometry.
        # Same strand structure per head/foot for every dye, no inferred color height.
        border=(np.minimum.reduce([x,y,16-x,16-y])<1)
        h=-.04*border+.014*clump
        if name.endswith('_head_up'):
            pillow=(y>=1)&(y<6)&(x>=2)&(x<14)
            h+=.075*pillow
        yarn=np.where(((x.astype(int)+y.astype(int))%2)==0,np.cos(x*np.pi*2),np.cos(y*np.pi*2))
        detail=.008*yarn+.008*grain; rough=.91+.04*grain; pore=.80+.08*grain
    elif name.startswith('farmland'):
        moist=name.endswith('moist');
        # Parallel tiled furrows from existing visible three-strip soil layout.
        groove=np.isin(x.astype(int),[0,5,10,15]); h=-.17*groove+.055*clump
        rough=(.87 if moist else .95)+.03*grain; pore=(.72 if moist else .9)+.06*grain; bevel=.28
    elif name in SOILS:
        if name=='grass_block_snow':
            snow=_pixel_mask((r>200)&(g>210)&(b>210)); h=.15*snow+.05*clump
            rough=.92+.03*grain;pore=.89-.15*snow+.05*grain
        elif name in ('moss_block','pale_moss_block') or name.endswith('nylium'):
            h=.13*clump+.018*grain; rough=.90+.05*grain;pore=.84+.07*clump
        elif name.endswith('nylium_side') or name in ('podzol_side','mycelium_side'):
            # Loose organic overlayer follows the supplied semantic tint boundary.
            if name.startswith('warped'): cap=(g>r*1.15)&(b>r*1.1)
            elif name.startswith('crimson'): cap=(r>g*2.4)&(r>b*1.2)
            elif name.startswith('mycelium'): cap=(b>r*.72)&(g>r*.62)
            else: cap=(g>r*.63)&(b<r*.63)&(np.indices((16,16))[0]<5)
            cap=_pixel_mask(cap); h=.12*cap+.065*clump; rough=.94-.08*cap+.03*grain;pore=.87-.12*cap
        elif name=='mud':
            h=.035*clump; rough=.78+.04*grain;pore=.48+.10*grain; detail=.005*grain
        elif name=='dirt_path_top':
            h=.040*clump; rough=.91+.04*grain;pore=.74+.09*grain
        else:
            h=(.14 if name=='soul_sand' else .09)*clump;rough=.91+.05*grain;pore=.85+.09*clump
    elif name in FUNGI:
        h=.085*clump
        if name=='red_mushroom_block':
            dots=_pixel_mask((r>130)&(g>r*.62)&(b>r*.62));h+=.08*dots
        if name=='mushroom_stem': detail=.016*blur(dust,5,(0,))
        rough=.85+.06*grain;pore=.74+.10*clump
    elif name in CORAL:
        # Shared procedural skeleton geometry between live/dead of species, no dye height.
        holes=np.clip((-.15-clump)/.85,0,1)
        h=-.11*holes+.035*grain;detail=.018*grain
        rough=(.89 if name.startswith('dead_') else .82)+.08*holes;pore=.77+.13*holes
    elif name in ('sponge','wet_sponge'):
        holes=np.clip((.03-clump)/.90,0,1);h=-.22*holes;rough=(.80 if name=='wet_sponge' else .92)+.06*holes
        pore=(.73 if name=='wet_sponge' else .91)+.06*holes;bevel=.24
    elif name.startswith('hay_block'):
        if name.endswith('side'):
            # Binding bands identified by red/orange color ratio; relief follows vertical straw grain.
            binding=_pixel_mask((r>g*1.2)&(b<r*.55)); h=.10*binding+.038*np.cos(x*np.pi)
            detail=.025*blur(dust,8,(0,))*(1-binding)
        else: h=.075*clump;detail=.02*grain
        rough=.92+.04*grain;pore=.83+.08*grain
    elif name.startswith('bone_block'):
        if name.endswith('top'):
            ring=np.maximum(abs(x-8),abs(y-8)); h=-.05*(ring<5)+.02*grain
        else: h=.025*clump;detail=.008*blur(dust,4,(0,))
        rough=.72+.055*grain;pore=.30+.12*grain
    elif name=='honeycomb_block':
        # Bright yellow structural septa separate orange wax recesses; not global luminance.
        wax_wall=_pixel_mask((g>r*.70)&(b<r*.58));h=.17*wax_wall+.02*grain
        rough=.65+.09*(1-wax_wall);pore=.31+.09*(1-wax_wall);bevel=.30
    elif name.startswith('dried_kelp_'):
        tie=_pixel_mask((np.maximum.reduce([r,g,b])-np.minimum.reduce([r,g,b])<40)&(r>80)&(g>80))
        h=.14*tie+.055*clump;detail=.027*blur(dust,6,(0,))*(1-tie)
        rough=.84+.08*tie;pore=.70+.15*tie
    elif name.startswith(('melon_','pumpkin_')):
        if name.endswith('side'):
            # Longitudinal ridges on a repeated skin; preserve original stripe/rib spacing.
            if name.startswith('melon'): stripes=_pixel_mask((g>r*1.12)&(r<100))
            else: stripes=_pixel_mask((r>g*1.65)&(g<95))
            h=-.065*stripes+.03*clump;detail=.010*blur(dust,5,(0,))
        else: h=.04*clump;detail=.006*grain
        rough=.72+.08*grain;pore=.45+.10*grain
    elif name in CRYO:
        # Opaque compact/blue ice: very weak frost, not transparent vanilla ice.
        h=.022*clump;detail=.002*grain;rough=(.26 if name=='packed_ice' else .19)+.05*grain;pore=.015+.01*grain
    else: raise ValueError(name)
    dx,dy,cavity=relief(h,detail,bevel);norm=np.sqrt(1+dx*dx+dy*dy)
    channels=np.broadcast_arrays(.5+.5*dx/norm,.5+.5*dy/norm,np.clip(facets(np.broadcast_to(pore,x.shape)),0,1),np.clip(rough,.08,1)**2,np.zeros_like(dx),np.clip(1-.9*cavity,.74,1))
    return np.rint(255*np.stack(channels,axis=-1)).astype(np.uint8)
