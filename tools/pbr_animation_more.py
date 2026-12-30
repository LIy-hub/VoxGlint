"""VGF1 delta for animated terrain substrate and foliage; no emission/runtime.

Static geometric substrate maps are byte-identical per frame for indicator and
lamp color animations. Moving cutout leaf masks use frame-local visible-only
filtering. Source sheet/metadata fingerprints and exact animation sequence are
inherited from VGF1; original color samples are never serialized.
"""
from io import BytesIO
import hashlib
from pathlib import Path
from zipfile import ZipFile
import argparse
import numpy as np
from PIL import Image
from pbr_animation import Entry,parse_animation,encode,decode,TILE_BYTES
from pbr_stateful import masked_relief,NEUTRAL
COMMAND=tuple(prefix+'command_block_'+face for prefix in ('','chain_','repeating_') for face in ('back','conditional','front','side'))
LANTERNS=('lantern','soul_lantern','copper_lantern','exposed_copper_lantern','weathered_copper_lantern','oxidized_copper_lantern')
LIT_LOGS=('campfire_log_lit','soul_campfire_log_lit')
FURNACES=('blast_furnace_front_on','smoker_front_on')
FOLIAGE=('kelp','kelp_plant','seagrass','tall_seagrass_bottom','tall_seagrass_top')
NAMES=COMMAND+LANTERNS+('sea_lantern',)+LIT_LOGS+FURNACES+FOLIAGE

def _noise(seed):return np.random.default_rng(int.from_bytes(hashlib.sha256(seed.encode()).digest()[:4],'big')).standard_normal((64,64))
def _up(a):return np.asarray(a).repeat(4,axis=0).repeat(4,axis=1)

def _encode_fields(h,detail,rough,pore,metal,visible,bevel):
    from bake_vanilla_pbr import facets
    dx,dy,cavity=masked_relief(h,detail,visible,bevel);norm=np.sqrt(1+dx*dx+dy*dy)
    channels=np.broadcast_arrays(.5+.5*dx/norm,.5+.5*dy/norm,np.clip(facets(np.broadcast_to(pore,visible.shape)),0,1),np.clip(rough,.08,1)**2,np.clip(metal,0,1),np.clip(1-.8*cavity,.75,1))
    out=np.rint(255*np.stack(channels,axis=-1)).astype(np.uint8);out[~visible]=NEUTRAL;return out

def _static_tile(name,frames):
    from bake_vanilla_pbr import blur
    y,x=(np.indices((64,64))+.5)/4
    opaque=frames[0,:,:,3]==255
    if not np.all(frames[:,:,:,3]==frames[0,:,:,3]):raise ValueError(name+' stable alpha required')
    r,g,b=np.median(frames[:,:,:,:3],axis=0).transpose(2,0,1)
    r,g,b=(np.where(opaque,a,0) for a in (r,g,b))
    valid=_up(opaque);changed=_up(np.any(frames!=frames[0],axis=(0,3)))
    seed=name
    if name in COMMAND: seed='command_panel_'+name.split('_')[-1]
    elif name in LANTERNS:seed='lantern_copper' if 'copper_' in name else 'lantern_iron'
    elif name in LIT_LOGS:seed='campfire_charred_log'
    dust=_noise(seed);grain=np.clip(blur(dust,2)*3,-1,1);detail=.01*grain;metal=np.zeros_like(x)
    if name in COMMAND:
        # Gray inset panel shape is color-invariant across command block types;
        # changing center pixels are status dye/light, not moving bump.
        # Panel and perimeter are source-registered geometric material masks.
        gray=_up((np.maximum.reduce((r,g,b))-np.minimum.reduce((r,g,b))<30)&(r>95))
        center=(x>=4)&(x<12)&(y>=4)&(y<12)
        panel=gray&center
        panel=np.asarray(panel,float);panel=np.maximum(panel,changed*center)
        perimeter=(x<1)|(x>=15)|(y<1)|(y>=15)
        h=.085*panel-.06*perimeter+.018*grain;rough=.79-.22*panel+.05*grain;pore=.46-.24*panel+.05*grain;bevel=.23
    elif name in LANTERNS:
        # Stable lamp window/animated light is excluded from metal and relief.
        # Enclosure is conductor (non-oxidized) or mixed oxide coating.
        # Texture UV's second micro-island belongs to handle bars.
        metal_zone=valid&~changed
        # Original light region may include unchanged light pixels; bounding
        # native rectangle inferred from actual lantern window in source.
        light=((x>=1)&(x<5)&(y>=3)&(y<9))&valid
        metal_zone=metal_zone&~light
        oxide=name.startswith(('weathered','oxidized','exposed'))
        metal=np.where(metal_zone,.20 if oxide else .95,0.)
        h=.058*metal_zone-.08*light+.012*grain*metal_zone;detail=.009*grain*metal_zone
        rough=.40+.05*grain+.23*oxide*metal_zone+.12*light;pore=.025+.07*oxide*metal_zone+.03*grain;bevel=.26
    elif name=='sea_lantern':
        # Luminous central ceramic/crystal insert against sea-green frame.
        # Color changes in the entire sheet are illumination/pigment only.
        frame=(np.minimum.reduce((x,y,16-x,16-y))<1.5)
        h=.065*frame+.018*grain;rough=.40+.20*frame+.05*grain;pore=.06+.18*frame+.025*grain;bevel=.28
    elif name in LIT_LOGS:
        # Animated embers occupy only the actual temporally changing interior;
        # remaining charred wood is longitudinal grain, with no new emission.
        embers=changed
        h=-.07*embers+.025*grain*(1-embers);detail=.028*blur(dust,6,(0,))*(1-embers)+.004*grain
        rough=.90+.045*grain-.18*embers;pore=.72+.05*grain-.44*embers;bevel=.2
    elif name in FURNACES:
        # Fixed mechanical housing and dark combustion aperture. Animated
        # flame pixels share inset cavity; no inferred emission or metal glow.
        aperture=((x>=4)&(x<12)&(y>=6)&(y<11)) if name.startswith('blast') else ((x>=2)&(x<14)&(y>=7)&(y<13))
        aperture=aperture|changed
        frame=_up((np.maximum.reduce((r,g,b))-np.minimum.reduce((r,g,b))<10)&(r>=110))&~aperture
        h=.065*frame-.16*aperture+.018*grain;detail=.008*grain*~aperture
        metal=frame.astype(float) if name.startswith('blast') else np.zeros_like(x)
        rough=.78+.05*grain-.22*frame+.1*aperture;pore=.40+.05*grain-.35*frame+.14*aperture;bevel=.29
    else:raise ValueError(name)
    return _encode_fields(h,detail,rough,pore,metal,valid,bevel)

def _foliage_tile(name,frame):
    from bake_vanilla_pbr import blur
    # Thin vegetation remains thin; silhouette is not height. Fixed texture-grid
    # longitudinal fibro-microstructure plus a source-registered stem pigment
    # region. Derivatives and smoothing never sample an invisible texel.
    opaque=frame[:,:,3]==255;valid=_up(opaque)
    if not valid.any():raise ValueError(name+' empty frame')
    r,g,b=frame[:,:,:3].astype(float).transpose(2,0,1);r,g,b=(np.where(opaque,a,0) for a in (r,g,b))
    stem=_up((g>r*1.15)&(g>b*1.6)&(g<135))
    dust=_noise(name);grain=np.clip(blur(dust,2)*3,-1,1)
    h=.018*stem;detail=.021*blur(dust,5,(0,))+.012*grain
    rough=.75+.065*grain+.08*stem;pore=.30+.06*grain+.08*stem
    return _encode_fields(h,detail,rough,pore,np.zeros_like(valid,dtype=float),valid,.18)

def bake_maps(name,src):
    if name not in NAMES or src.dtype!=np.uint8 or src.ndim!=3 or src.shape[1:]!=(16,4) or src.shape[0]%16:raise ValueError('native vertical 16px animation required')
    frames=src.reshape(-1,16,16,4)
    if not np.isin(frames[:,:,:,3],(0,255)).all():raise ValueError('nonbinary animated alpha')
    if name in FOLIAGE:return b''.join(_foliage_tile(name,f).tobytes() for f in frames)
    return _static_tile(name,frames).tobytes()*len(frames)

def load_entry(jar,name):
    p=f'assets/minecraft/textures/block/{name}.png';meta=jar.read(p+'.mcmeta');src=np.array(Image.open(BytesIO(jar.read(p))).convert('RGBA'))
    count,seq,interp=parse_animation(meta,src.shape)
    if name in FOLIAGE and interp:raise ValueError('varying cutout alpha interpolation not qualified')
    # Existing VGF1 original-sheet fingerprint uses decoded entire RGBA. Keep
    # the exact bytes convention; hidden RGB is ignored only in material masks.
    return Entry(name,hashlib.sha256(src.tobytes()).digest(),hashlib.sha256(meta).digest(),16,src.shape[0],count,seq,interp,bake_maps(name,src))

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('client',type=Path);p.add_argument('--output',type=Path,required=True);a=p.parse_args()
    with ZipFile(a.client) as z:entries=[load_entry(z,n) for n in NAMES]
    data=encode(entries);assert decode(data)==entries;a.output.write_bytes(data)
    print(len(entries),sum(e.count for e in entries),sum(len(e.sequence) for e in entries),len(data))
if __name__=='__main__':main()
