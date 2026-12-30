"""Offline native-size material candidates for actual atlas entity textures.

DYN1 stores exact source fingerprint, dimensions and neutralized masked
auxiliary data. It is not a runtime entity renderer or beam/emission module.
No color images are archived. Entity UV islands must be qualified in runtime.
"""
import hashlib
from io import BytesIO
from pathlib import Path
from zipfile import ZipFile
import numpy as np
from PIL import Image
from pbr_native import NativeRecord,encode_native
from pbr_cutout import NEUTRAL,masked_delta,masked_neighbor

NATIVE_NAMES={
 'entity/bell/bell_body':(32,32),
 'entity/conduit/base':(32,16),
 'entity/conduit/cage':(32,16),
 'entity/conduit/closed_eye':(16,16),
 'entity/conduit/open_eye':(16,16),
 'entity/enchantment/enchanting_table_book':(64,32),
}

# Deliberate exclusions: semantics, not missing material authoring.
EXCLUSIONS={
 'block/bell_bottom':'Only particle slot, no resolved terrain face.',
 'block/bell_side':'No blockstate model face or particle reference.',
 'block/bell_top':'No blockstate model face or particle reference.',
 'block/conduit':'Only particle slot, no resolved terrain face.',
 'entity/conduit/break_particle':'Particle art; not a physical entity surface.',
 'entity/conduit/wind':'Animated volumetric effect; not a physical surface.',
 'entity/conduit/wind_vertical':'Animated volumetric effect; not a physical surface.',
 'entity/beacon/beacon_beam':'Not in blocks atlas; procedural luminous beam, separate renderer.',
}

def _pack(name,h,rough,metal,pore,mask,detail):
    up=lambda f:np.broadcast_to(f,mask.shape).repeat(4,0).repeat(4,1)
    valid=up(mask); h=up(np.where(mask,h,0.))
    rng=np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:8],'big'))
    noise=rng.uniform(-1,1,h.shape)*detail
    dx=2.0*masked_delta(h,valid,1,1)+2*masked_delta(noise,valid,1,1)
    dy=2.0*masked_delta(h,valid,0,1)+2*masked_delta(noise,valid,0,1)
    inv=1/np.sqrt(1+dx*dx+dy*dy)
    adjacent=[masked_neighbor(h,valid,a,s) for a in (0,1) for s in (-1,1)]
    cavity=np.maximum(0,np.maximum.reduce(adjacent)-h)
    p=np.rint(255*np.stack([.5+.5*dx*inv,.5+.5*dy*inv,
       up(np.clip(pore,0,1)),up(np.clip(rough,.08,1))**2,up(metal),
       np.maximum(.78,1-.8*cavity)],axis=-1)).astype(np.uint8)
    p[~valid]=NEUTRAL
    return p

def bake(name,src):
    if name not in NATIVE_NAMES:raise ValueError(name)
    w,h=NATIVE_NAMES[name]
    if src.shape!=(h,w,4) or src.dtype!=np.uint8:raise ValueError('native RGBA8 size mismatch')
    a=src[:,:,3];mask=a==255
    if not np.any(mask) or np.any((a!=0)&~mask):raise ValueError('binary alpha required')
    r,g,b=np.where(mask[...,None],src[:,:,:3],0).astype(float).transpose(2,0,1)
    lum=.2126*r+.7152*g+.0722*b
    metal=np.zeros_like(lum)
    if name=='entity/bell/bell_body':
        # Cast metal, genuine golden body and dark inner flange. UV atlas
        # contains separately unwrapped shell parts, so do not emboss native
        # baked shading or join UV islands through fake continuous slopes.
        metal=np.ones_like(lum)
        flange=(r<175)&mask
        field=np.zeros_like(lum)
        rough=np.where(flange,.52,.37)
        pore=np.where(flange,.045,.02);detail=.003
    elif name.endswith('/base') or name.endswith('/cage'):
        # Pearl/shell-like mineral of the conduit structure, not bare metal.
        # Original gray/pale pink/brown facets delimit existing material.
        pale=(r>=176)&(g>=150)&mask
        dark=(r<=100)&mask
        field=.06*pale-.045*dark
        rough=np.where(pale,.48,np.where(dark,.71,.61))
        pore=np.where(pale,.15,np.where(dark,.39,.28));detail=.002
    elif name.endswith('_eye'):
        # Glossy dielectric animated-in-model eye panel. The source sprites
        # differ in color but share the exact same cutout; identical material
        # response prevents state changes recreating false geometric relief.
        field=np.zeros_like(lum)
        rough=.26;pore=.025;detail=.0015
        return _pack('conduit_eye',field,rough,metal,pore,mask,detail)
    else:
        # Opaque UV sheet has a large black reserved/padding region. Assign
        # geometry only where native book paper/leather pigments identify a
        # painted region; do not drive relief from pure black padding. Gold
        # decorative trim is part of the painted binding, not verified metal.
        painted=(r>10)&(g>10)&(b>10)&mask
        paper=(r>=190)&(g>=170)&(b>=125)&painted
        leather=painted&~paper
        field=np.zeros_like(lum)
        rough=np.where(paper,.85,.74)
        pore=np.where(paper,.72,.48);detail=.002
        return _pack(name,field,rough,metal,pore,painted,detail)
    return _pack(name,field,rough,metal,pore,mask,detail)

def record(jar,name):
    path='assets/minecraft/textures/'+name+'.png'
    if path+'.mcmeta' in jar.namelist():raise ValueError(f"{name}: texture metadata requires separate validation")
    src=np.array(Image.open(BytesIO(jar.read(path))).convert('RGBA'))
    out=bake(name,src)
    normalized=src.copy();normalized[normalized[:,:,3]==0]=0
    w,h=NATIVE_NAMES[name]
    return NativeRecord(name,hashlib.sha256(normalized.tobytes()).digest(),w,h,4*w,4*h,out.tobytes())

def build(client):
    with ZipFile(client) as z:return encode_native([record(z,n) for n in NATIVE_NAMES])

if __name__=='__main__':
    import argparse
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('client',type=Path)
    parser.add_argument('--output',type=Path,required=True)
    opt=parser.parse_args()
    opt.output.write_bytes(build(opt.client))
    print(len(NATIVE_NAMES),'native offline candidates',hashlib.sha256(opt.output.read_bytes()).hexdigest())
