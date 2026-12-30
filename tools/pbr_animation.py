"""Offline VGF1 authored animated PBR material candidate, no runtime consumer.

Wire, all big endian: magic VGF1 + u16 entry count. Each entry is u8 ASCII
name length + name, SHA256(decoded source RGBA sheet), SHA256(raw mcmeta),
u16 width/height, u16 physical frame count, u16 sequence count, u8 interpolation,
then sequence index/duration u16 pairs, then one 64*64*6 tile per physical frame.
No original RGB or live emission is exported. VGF1 is NOT VGP2 compatible.
"""
import argparse
from dataclasses import dataclass
import hashlib
from io import BytesIO
import json
from pathlib import Path
import re
import struct
from zipfile import ZipFile
import numpy as np
from PIL import Image

NAMES=('crimson_stem','warped_stem','prismarine')
EDGE=64; TILE_BYTES=EDGE*EDGE*6
MAX_ENTRIES=128;MAX_FRAMES=256;MAX_SEQUENCE=4096;MAX_TICKS=65535
NAME_RE=re.compile(r'^[a-z0-9_]{1,127}$')
@dataclass(frozen=True)
class Entry:
    name:str
    sheet_sha:bytes
    meta_sha:bytes
    width:int
    height:int
    count:int
    sequence:tuple
    interpolate:bool
    maps:bytes


def _int(value,lo,hi,label):
    if type(value) is not int or not lo<=value<=hi:raise ValueError(label)
    return value

def _unique_pairs(pairs):
    result={}
    for k,v in pairs:
        if k in result:raise ValueError('duplicate metadata key '+k)
        result[k]=v
    return result

def parse_animation(meta, shape):
    """Exact dimensions, strict integer durations/indexes, ordered explicit sequence."""
    if len(meta)>256*1024: raise ValueError('oversized metadata')
    config=json.loads(meta,object_pairs_hook=_unique_pairs)
    if not isinstance(config,dict) or not isinstance(config.get('animation'),dict):raise ValueError('missing animation')
    a=config['animation']
    if set(a)-{'width','height','frametime','interpolate','frames'}:raise ValueError('unknown animation metadata')
    height,width,channels=shape
    if channels!=4 or width!=16 or height%16:raise ValueError('expected vertical RGBA 16px frames')
    if a.get('width',16)!=16 or a.get('height',16)!=16:raise ValueError('unsupported nonstandard animation dimensions')
    for key in ('width','height'):
        if key in a:_int(a[key],16,16,key)
    count=_int(height//16,2,MAX_FRAMES,'frame count')
    timing=_int(a.get('frametime',1),1,MAX_TICKS,'frametime')
    interpolate=a.get('interpolate',False)
    if type(interpolate) is not bool:raise ValueError('interpolate')
    frames=a.get('frames',list(range(count)))
    if not isinstance(frames,list) or not 1<=len(frames)<=MAX_SEQUENCE:raise ValueError('frames count')
    seq=[]
    for f in frames:
        if type(f) is int:index=f;duration=timing
        elif isinstance(f,dict) and set(f)<={'index','time'} and 'index' in f:
            index=f['index'];duration=f.get('time',timing)
        else:raise ValueError('bad frame')
        seq.append((_int(index,0,count-1,'frame index'),_int(duration,1,MAX_TICKS,'frame duration')))
    return count,tuple(seq),interpolate

def _seed(name):return np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:4],'big')).standard_normal((64,64))
def bake_maps(name,sheet):
    """All keyframes share fixed physical substrate geometry.

    Stems' moving colored veins are pigment, not moving bulges. Prismarine's
    color cycling is pigment over stable mineral crystal facets. Roughness and
    normals are authored once from substrate, then copied for every physical
    keyframe; no inferred emission and no flickering/phase alignment artifact.
    """
    from bake_vanilla_pbr import blur,facets,relief
    if name not in NAMES:raise ValueError('unsupported sprite '+name)
    if sheet.dtype!=np.uint8 or sheet.ndim!=3 or sheet.shape[1:]!=(16,4) or sheet.shape[0]%16 or (sheet[:,:,3]!=255).any():raise ValueError('expected opaque complete sheet')
    count=sheet.shape[0]//16
    frames=sheet.reshape(count,16,16,4).astype(float)
    dust=_seed(name);grain=np.clip(blur(dust,2)*3,-1,1);y,x=(np.indices((64,64))+.5)/4
    if name.endswith('_stem'):
        # Chromatic animated vein pigment deliberately excluded from macro relief.
        # Use the persistent median of the dark substrate only for bark ridges,
        # deriving spatial direction from its local pixel neighbors, not luma.
        r,g,b=frames[:,:,:,:3].transpose(3,0,1,2)
        colored=(r>g*1.55)&(r>b*1.12) if name=='crimson_stem' else (g>r*1.35)&(b>r*1.3)
        persistent=np.sum(colored,axis=0)==0
        # Uncolored native bark regions form the stable ridge support; transition
        # remains narrow and bounded; no animated brightness-derived height.
        support=persistent.repeat(4,0).repeat(4,1)
        direction=blur(dust,8,(0,));h=.085*support+.035*grain
        detail=.026*direction+.010*grain
        rough=.84-.13*support+.045*grain;pore=.67-.19*support+.06*grain;bevel=.22
    else:
        # Prismarine's persistent chromatic pattern has stable neighboring
        # crystal group boundaries despite the palette rotating. Compare the
        # RGB change vectors of each adjacent texel across the entire sequence.
        # Local boundaries, not per-frame value, identify faceted mineral seams.
        colors=frames[:,:,:,:3];deltas=colors-colors.mean(axis=(1,2),keepdims=True)
        signal=np.mean(np.linalg.norm(deltas-np.roll(deltas,1,axis=1),axis=3)+np.linalg.norm(deltas-np.roll(deltas,1,axis=2),axis=3),axis=0)
        seams=np.clip((signal-np.percentile(signal,60))/max(1,np.percentile(signal,92)-np.percentile(signal,60)),0,1).repeat(4,0).repeat(4,1)
        h=-.11*seams+.025*grain;detail=.009*grain
        rough=.71+.14*seams+.045*grain;pore=.48+.22*seams+.06*grain;bevel=.3
    dx,dy,cavity=relief(h,detail,bevel);norm=np.sqrt(1+dx*dx+dy*dy)
    tile=np.rint(255*np.stack(np.broadcast_arrays(.5+.5*dx/norm,.5+.5*dy/norm,np.clip(facets(pore),0,1),np.clip(rough,.08,1)**2,np.zeros_like(dx),np.clip(1-.9*cavity,.75,1)),axis=-1)).astype('u1')
    return tile.tobytes()*count

def load_entry(jar,name):
    if name not in NAMES:raise ValueError(name)
    path='assets/minecraft/textures/block/'+name+'.png';raw=jar.read(path+'.mcmeta')
    src=np.asarray(Image.open(BytesIO(jar.read(path))).convert('RGBA'))
    count,seq,interp=parse_animation(raw,src.shape)
    return Entry(name,hashlib.sha256(src.tobytes()).digest(),hashlib.sha256(raw).digest(),16,src.shape[0],count,seq,interp,bake_maps(name,src))

def _validate(e):
    if not NAME_RE.fullmatch(e.name) or not isinstance(e.sheet_sha,bytes) or len(e.sheet_sha)!=32 or not isinstance(e.meta_sha,bytes) or len(e.meta_sha)!=32:raise ValueError('entry name/hash')
    _int(e.count,2,MAX_FRAMES,'count');_int(e.width,16,16,'width');_int(e.height,e.count*16,e.count*16,'height')
    if not 1<=len(e.sequence)<=MAX_SEQUENCE or type(e.interpolate) is not bool:raise ValueError('sequence/interpolate')
    for index,ticks in e.sequence:_int(index,0,e.count-1,'index');_int(ticks,1,MAX_TICKS,'ticks')
    if len(e.maps)!=e.count*TILE_BYTES:raise ValueError('map bytes')

def encode(entries):
    if not 1<=len(entries)<=MAX_ENTRIES or len({e.name for e in entries})!=len(entries):raise ValueError('entry count/duplicate')
    out=bytearray(b'VGF1'+struct.pack('>H',len(entries)))
    for e in entries:
        _validate(e);name=e.name.encode('ascii');out+=bytes([len(name)])+name+e.sheet_sha+e.meta_sha+struct.pack('>HHHHB',e.width,e.height,e.count,len(e.sequence),int(e.interpolate))
        for index,ticks in e.sequence:out+=struct.pack('>HH',index,ticks)
        out+=e.maps
    return bytes(out)

def decode(blob):
    # Validate every length before allocation or interpretation; reject trailing bytes.
    if not isinstance(blob,bytes) or len(blob)>MAX_ENTRIES*(MAX_FRAMES*TILE_BYTES+4*MAX_SEQUENCE+256)+6:raise ValueError('blob type/limit')
    pos=0
    def read(n):
        nonlocal pos
        if n<0 or pos+n>len(blob):raise ValueError('truncated entry')
        result=blob[pos:pos+n];pos+=n;return result
    if read(4)!=b'VGF1':raise ValueError('not VGF1')
    count=_int(struct.unpack('>H',read(2))[0],1,MAX_ENTRIES,'entries');entries=[];seen=set()
    for _ in range(count):
        name=read(_int(read(1)[0],1,127,'name length')).decode('ascii')
        if not NAME_RE.fullmatch(name) or name in seen:raise ValueError('bad/duplicate name')
        seen.add(name);sheet=read(32);meta=read(32);width,height,frames,nseq,interp=struct.unpack('>HHHHB',read(9));_int(frames,2,MAX_FRAMES,'physical frames');_int(nseq,1,MAX_SEQUENCE,'sequence count');_int(interp,0,1,'interpolate')
        if width!=16 or height!=frames*16:raise ValueError('dimensions')
        seq=tuple(struct.unpack('>HH',read(4)) for _ in range(nseq));maps=read(frames*TILE_BYTES);e=Entry(name,sheet,meta,width,height,frames,seq,bool(interp),maps);_validate(e);entries.append(e)
    if pos!=len(blob):raise ValueError('trailing bytes')
    return entries

def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('client',type=Path);parser.add_argument('--output',type=Path,required=True);args=parser.parse_args()
    with ZipFile(args.client) as jar: entries=[load_entry(jar,n) for n in NAMES]
    data=encode(entries);assert decode(data)==entries;args.output.write_bytes(data)
    print(len(entries),'entries',sum(e.count for e in entries),'physical maps',sum(len(e.sequence) for e in entries),'sequence slots',len(data),'bytes')
if __name__=='__main__':main()
