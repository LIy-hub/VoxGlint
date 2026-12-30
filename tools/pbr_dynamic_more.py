"""Offline stateful non-emissive auxiliary recipes, including native-size ghast.

16px sources produce 64px tiles only. Four ghast tentacle 32px sources use
128px tiles and an independent DYN1 offline format; no resizing or pretending
native 32px textures fit the current atlas admission contract.
"""
import hashlib
from io import BytesIO
from pbr_native import NativeRecord, encode_native, decode_native
import numpy as np
from PIL import Image

FACES=('bottom','east','north','south','top','west')
GHAST=tuple(f'dried_ghast_hydration_{i}_{f}' for i in range(4) for f in FACES)
NATIVE_NAMES=tuple(f'dried_ghast_hydration_{i}_tentacles' for i in range(4))
HEART=tuple('creaking_heart creaking_heart_awake creaking_heart_dormant creaking_heart_top creaking_heart_top_awake creaking_heart_top_dormant'.split())
TOPS=('piston_top','piston_top_sticky')
TABLE=('enchanting_table_side','enchanting_table_top')
PORTAL=('end_portal_frame_eye','end_portal_frame_side','end_portal_frame_top')
NAMES=GHAST+HEART+TOPS+TABLE+PORTAL
NEUTRAL=np.array([128,128,0,255,0,255],dtype=np.uint8)


def _noise(tag,edge=64):return np.random.default_rng(int.from_bytes(hashlib.sha256(tag.encode()).digest()[:4],'big')).standard_normal((edge,edge))
def _up(a):return a.repeat(4,axis=0).repeat(4,axis=1)

def _input(src,size=16):
    if src.shape!=(size,size,4) or src.dtype!=np.uint8 or not np.isin(src[:,:,3],(0,255)).all() or not (src[:,:,3]==255).any():raise ValueError('unsupported source: native binary RGBA required')


def _encoded(h,detail,rough,pore,metal,valid,bevel):
    # 16px special surfaces use existing alpha-masked filter contract; no
    # derivative from invisible pixels. Preserve same neutral alpha padding.
    from pbr_stateful import masked_relief
    from bake_vanilla_pbr import facets
    dx,dy,cavity=masked_relief(h,detail,valid,bevel);norm=np.sqrt(1+dx*dx+dy*dy)
    channels=np.broadcast_arrays(.5+.5*dx/norm,.5+.5*dy/norm,np.clip(facets(np.broadcast_to(pore,valid.shape)),0,1),np.clip(rough,.08,1)**2,metal,np.clip(1-.85*cavity,.76,1))
    out=np.rint(255*np.stack(channels,axis=-1)).astype(np.uint8);out[~valid]=NEUTRAL;return out


def _ghast_fields(face,stage,edge):
    # Shared face by hydration, not brightness-as-height. The source shows
    # body grooves aligned to the left 10x10 UV region, face markings at
    # fixed coordinates; 32px tentacle sheet has tiny limb strips. Do not
    # give facial pigment or changing red hydration tint moving geometry.
    from bake_vanilla_pbr import blur
    dust=_noise('ghast_'+face,edge);grain=np.clip(blur(dust,2)*3,-1,1);y,x=(np.indices((edge,edge))+.5)/4
    used=(x<10)&(y<10) if face!='tentacles' else (x<16)&(y<16)
    if face=='north':flutes=np.zeros_like(x,dtype=bool)
    elif face=='bottom':flutes=((x>=2)&(x<8)&(y>=1)&(y<7))
    elif face in ('south','top'):flutes=((x.astype(int)%2==1)&(x<7)&(y<6))
    elif face=='tentacles':flutes=((y.astype(int)%2==1)&(x<15)&(y<15))
    else:flutes=((y.astype(int)%2==1)&(y<7)&(x<8))
    h=.018*grain-.043*flutes;detail=.012*blur(dust,4,(0,))+.004*grain
    # Hydration alters response parameters only, not the shell/dried fiber geometry.
    rough=.88-.11*(stage/3)+.045*grain+.035*flutes
    pore=.74-.32*(stage/3)+.07*grain+.06*flutes
    return h,detail,rough,pore,used


def _heart(name,base_src):
    from bake_vanilla_pbr import blur
    # Pixel-native dark bark around orange heart and age rings. Awake/dormant
    # palette is not measured surface motion; use the uprooted source only.
    base='creaking_heart_top' if name.startswith('creaking_heart_top') else 'creaking_heart'
    if base_src is None:raise ValueError('heart requires verified uprooted face source')
    _input(base_src)
    if not (base_src[:,:,3]==255).all():raise ValueError('heart base alpha')
    y,x=(np.indices((64,64))+.5)/4
    r,g,b=base_src[:,:,:3].astype(float).transpose(2,0,1)
    bark=_up((r>=g*1.07)&(g>=b*1.07)&(r<125))
    dust=_noise(base);grain=np.clip(blur(dust,2)*3,-1,1)
    if base.endswith('top'):
        ring=np.maximum(abs(x-8),abs(y-8));seam=(ring.astype(int)%3==1)
    else:seam=((x.astype(int)%5==2)&bark.astype(bool))
    h=-.070*seam+.035*bark+.015*grain;detail=.023*blur(dust,5,(0,))
    rough=.83+.055*grain-.14*bark;pore=.65+.07*grain-.13*bark
    return _encoded(h,detail,rough,pore,np.zeros_like(x),np.ones_like(x,bool),.24)


def bake(name,src,*,base_src=None):
    from bake_vanilla_pbr import blur
    if name not in NAMES:raise ValueError(name)
    _input(src)
    valid=_up(src[:,:,3]==255)
    r,g,b=src[:,:,:3].astype(float).transpose(2,0,1);r,g,b=(np.where(src[:,:,3]==255,v,0) for v in (r,g,b))
    y,x=(np.indices((64,64))+.5)/4
    if name in HEART:
        if not valid.all():raise ValueError('heart alpha')
        return _heart(name,base_src)
    if name in GHAST:
        stage=int(name.split('_')[3]);face=name.rsplit('_',1)[1]
        if not valid.all():raise ValueError('ghast body alpha')
        h,detail,rough,pore,_=_ghast_fields(face,stage,64)
        return _encoded(h,detail,rough,pore,np.zeros_like(x),valid,.18)
    dust=_noise('piston_top' if name in TOPS else name);grain=np.clip(blur(dust,2)*3,-1,1)
    if name in TOPS:
        # Plank platform with actual horizontal joints. Sticky green patches
        # are nonconductive slime coating over the same slab, separately mapped.
        wood=_up((r>g*1.12)&(g>b*1.17));slime=_up((g>r*1.18)&(g>b*1.12)) if name.endswith('sticky') else np.zeros_like(x)
        rim=_up((np.maximum.reduce((r,g,b))-np.minimum.reduce((r,g,b))<12)&(r>105))
        joint=(y.astype(int)%4==3)&~rim.astype(bool)&~slime.astype(bool)
        h=.055*rim-.11*joint+.07*slime+.015*grain
        detail=.026*blur(dust,5,(1,))*(1-slime)
        rough=.72+.06*grain-.25*rim-.34*slime;pore=.52+.07*grain-.48*rim-.40*slime;metal=rim;bevel=.28
    elif name in TABLE:
        # Distinct turquoise minerals, red cloth and black stone. Diamond is
        # dielectric; cloth is porous, no false conductor or emission.
        jewel=_up((g>r*1.25)&(b>r*1.20));cloth=_up((r>g*1.5)&(r>b*1.15))
        obsidian=np.maximum(0,valid.astype(float)-jewel-cloth)
        h=.065*jewel+.035*cloth+.023*grain*obsidian;detail=.008*grain+.018*blur(dust,3,(1,))*cloth
        rough=.30*obsidian+.38*jewel+.88*cloth+.055*grain
        pore=.035*obsidian+.04*jewel+.78*cloth+.025*grain;metal=np.zeros_like(x);bevel=.24
    elif name in PORTAL:
        # Gold-colored inlaid sandstone is not conductive; teal stone casing
        # surrounds inset dark socket. Eye is a raised dielectric jewel.
        green=_up((g>r*1.15)&(g>b*.85));sand=_up((r>b*1.12)&(g>b*1.1))
        if name.endswith('_eye'):
            iris=_up((g>r*1.12)&(g>b*1.1));hole=_up((r<30)&(g<65)&(b<65))
        else:
            iris=np.zeros_like(x);hole=_up((r<35)&(g<55)&(b<55))
        h=.055*green+.032*sand+.065*iris-.12*hole+.012*grain;detail=.01*grain
        rough=.69+.06*grain-.23*green-.14*iris+.10*hole
        pore=.44+.13*sand-.27*green-.12*iris+.045*grain;metal=np.zeros_like(x);bevel=.3
    else:raise ValueError(name)
    return _encoded(h,detail,rough,pore,metal,valid,bevel)


def _read(jar,name):
    path=f'assets/minecraft/textures/block/{name}.png'
    if path+'.mcmeta' in jar.namelist():raise ValueError('metadata requires independent admission')
    return np.array(Image.open(BytesIO(jar.read(path))).convert('RGBA'))


def bake_from_client(jar,name):
    src=_read(jar,name)
    if name in HEART:
        base='creaking_heart_top' if name.startswith('creaking_heart_top') else 'creaking_heart'
        return bake(name,src,base_src=_read(jar,base))
    return bake(name,src)


def native_bake(name,src):
    """128×128 auxiliary data, native 32×32 source, no runtime format claim."""
    from bake_vanilla_pbr import blur
    if name not in NATIVE_NAMES:raise ValueError(name)
    _input(src,32)
    if not (src[:,:,3]==255).all():raise ValueError('unexpected native tentacle alpha')
    stage=int(name.split('_')[3]);h,detail,rough,pore,_=_ghast_fields('tentacles',stage,128)
    cells=h.reshape(32,4,32,4).mean(axis=(1,3)).repeat(4,0).repeat(4,1)
    # Native tentacle sheet is a UV layout, not a tileable world texture.
    # Edge replicate, never wrap across unrelated opposite atlas boundaries.
    def hold(a,step,axis):
        out=np.roll(a,step,axis);edge=[slice(None)]*2;edge[axis]=slice(None,step) if step>0 else slice(step,None);out[tuple(edge)]=a[tuple(edge)];return out
    slopes=[];fine=blur(detail,1)
    for axis in (1,0):slopes.append(.87*(.8*(hold(cells,4,axis)-hold(cells,-4,axis))+.8*(hold(cells,1,axis)-hold(cells,-1,axis)))+2*(hold(fine,1,axis)-hold(fine,-1,axis)))
    dx,dy=slopes;norm=np.sqrt(1+dx*dx+dy*dy)
    cavity=np.maximum(0,sum(hold(cells,k,axis) for k in (-4,4) for axis in (0,1))*.25-cells)
    out=np.rint(255*np.stack(np.broadcast_arrays(.5+.5*dx/norm,.5+.5*dy/norm,np.clip(pore,0,1),np.clip(rough,.08,1)**2,np.zeros_like(dx),np.clip(1-.85*cavity,.76,1)),axis=-1)).astype(np.uint8)
    return out


def native_from_client(jar):
    records=[]
    for name in NATIVE_NAMES:
        src=_read(jar,name);records.append(NativeRecord('block/'+name,hashlib.sha256(src.tobytes()).digest(),32,32,128,128,native_bake(name,src).tobytes()))
    return records
