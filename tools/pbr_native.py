"""DYN1 offline native-size auxiliary container; no runtime consumer.

Each entry preserves exact normalized sprite path and SHA256 of decoded native
RGBA (hidden RGB canonicalized zero), native width/height and auxiliary width/
height (exactly 4x native), and 6-channel uint8 map bytes. No albedo is stored.
Limits are checked before slicing data. Framing is distinct from all VGP/VGF
formats; this is an offline artifact only, not runtime terrain admission.
"""
from dataclasses import dataclass
import re, struct

NAME_RE=re.compile(r'^(?:block|entity)/[a-z0-9_]+(?:/[a-z0-9_]+)*$')
MAX_ENTRIES=512;MAX_NAME=127;MAX_NATIVE=64;MAX_EDGE=4*MAX_NATIVE;MAX_BYTES=64*1024*1024
@dataclass(frozen=True)
class NativeRecord:
    name:str
    fingerprint:bytes
    width:int
    height:int
    aux_width:int
    aux_height:int
    maps:bytes


def check_dimensions(w,h,aw,ah):
    if any(type(v) is not int for v in (w,h,aw,ah)) or not (1<=w<=MAX_NATIVE and 1<=h<=MAX_NATIVE and aw==4*w and ah==4*h):raise ValueError('native dimensions')
    return aw*ah*6


def validate(e):
    if not isinstance(e.name,str) or not NAME_RE.fullmatch(e.name) or len(e.name)>MAX_NAME:raise ValueError('native name')
    if not isinstance(e.fingerprint,bytes) or len(e.fingerprint)!=32:raise ValueError('native fingerprint')
    if not isinstance(e.maps,bytes) or len(e.maps)!=check_dimensions(e.width,e.height,e.aux_width,e.aux_height):raise ValueError('native maps')


def encode_native(entries):
    if not 1<=len(entries)<=MAX_ENTRIES or len({e.name for e in entries})!=len(entries):raise ValueError('native count/duplicate')
    total=6
    for e in entries:
        validate(e);total+=1+len(e.name)+32+8+len(e.maps)
    if total>MAX_BYTES:raise ValueError('native total bytes')
    out=bytearray(b'DYN1'+struct.pack('>H',len(entries)))
    for e in entries:
        name=e.name.encode('ascii');out+=bytes([len(name)])+name+e.fingerprint+struct.pack('>HHHH',e.width,e.height,e.aux_width,e.aux_height)+e.maps
    return bytes(out)


def decode_native(data):
    if not isinstance(data,bytes) or len(data)>MAX_BYTES:raise ValueError('native bytes')
    p=0
    def get(n):
        nonlocal p
        if n<0 or p+n>len(data):raise ValueError('truncated native')
        v=data[p:p+n];p+=n;return v
    if get(4)!=b'DYN1':raise ValueError('native magic')
    count=struct.unpack('>H',get(2))[0]
    if not 1<=count<=MAX_ENTRIES:raise ValueError('native count')
    records=[];seen=set()
    for _ in range(count):
        n=get(1)[0]
        if not 1<=n<=MAX_NAME:raise ValueError('native name length')
        try:name=get(n).decode('ascii')
        except UnicodeDecodeError as e:raise ValueError('native name ascii') from e
        if not NAME_RE.fullmatch(name) or name in seen:raise ValueError('native name/duplicate')
        seen.add(name);fp=get(32);w,h,aw,ah=struct.unpack('>HHHH',get(8));maps=get(check_dimensions(w,h,aw,ah))
        records.append(NativeRecord(name,fp,w,h,aw,ah,maps))
    if p!=len(data):raise ValueError('native trailing bytes')
    return records
